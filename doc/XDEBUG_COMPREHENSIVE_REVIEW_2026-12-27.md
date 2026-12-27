# `xdebug` 全面代码评审、实测 Probe 与性能剖析报告

- **评审基线**：`HEAD = 168bcca0`（tag `xverif-1.0.12`），保留工作区既有未提交改动未触碰。
- **评审范围**：`xdebug/src`（359 个 C/C++ 文件，68,878 LOC）、`xdebug/tools`（23 个 Python 文件，10,992 LOC）、`xdebug/specs`（10,533 LOC）、`xdebug/schemas`（312 个 JSON Schema，12.26 MiB）、`xdebug/Makefile` 与 `doc/agents/xdebug/*`。
- **评审方法**：**100% 静态代码全量审计**（主线 + 4 个分域深度审计视角）+ **全套 8 项静态 Schema/Example 门禁检查** + **两轮真实宿主机（`XVERIF_TEST_EXECUTION_ENV=host`、隔离临时 `HOME`）NPI/FSDB/Daidir Probe 与性能基准实验**（覆盖 9 个 cached fixtures、32 组 XOUT vs JSON 成对采集、30+ 缺陷/错误处理复现探针、UDS 直连 / `--stdio-loop` / Oneshot CLI / `batch` / 协议大波形全链路延迟分解）。
- **与既有评审报告的关系**：已在分析中剔除 `doc/XVERIF_FULL_REPO_REVIEW_2026-12-26.md` 与 `doc/ACTION_PARAM_ERROR_REVIEW_2026-12-14.md` 中已于 `1.0.9~1.0.12` 修复的问题，本报告聚焦**当前 `v1.0.12` HEAD 仍真实存在的缺陷、架构债务与性能瓶颈**。
- **证据标注约定**：
  - `【已实测复现】`：在宿主机真实 `xdebug/xdebug`、`xdebug/libexec/xdebug-engine` 与真实缓存 FSDB/Daidir 上实际运行并拿到输出证据。
  - `【源码复核】`：经逐行源码核对确认存在，标注精确文件路径与行号。

---

## 零、执行摘要（Executive Summary）

### 0.1 基线门禁与规模画像

| 指标 | 实测值 | 说明 |
|---|---|---|
| C/C++ 源码规模 | 359 文件 / **68,878 LOC** | 最大单文件 `runtime_schema_validator.cpp`（2,885 LOC） |
| Schema 工具链 + Specs | 23 Python 文件（10,992 LOC）+ Specs（10,533 LOC）= **21,525 LOC** | 与核心引擎体量相当 |
| 公开 Action 与 Schema | **80** 个公开 action / **312** 个 schema（**12.26 MiB**） | 单文件最大 `batch.response.schema.json`（**5.35 MiB**） |
| 静态 Schema/Example 门禁（8 项） | **8/8 全部通过（exit 0）** | `sync_runtime_request_schemas --check`、`sync_response_schemas --check`、`sync_action_schema_hints --check`、`audit_runtime_schema_compatibility`、`validate_schema`、`validate_examples` 等全部绿灯 |
| 交付二进制体积与动态库 | `xdebug` **7.6 MiB** / `xdebug-engine` **18 MiB** | `ldd xdebug/xdebug` 意外链接 `libNPI.so` 与 `libnpiL1.so` |

> [!IMPORTANT]
> **总体结论**：`xdebug` 已经建成相当完备的协议/波形/设计联合查询能力与 Schema 契约门禁（静态门禁全绿），但在 **AI 输出保真度、边界正确性、前后端分层与热路径延迟** 四个方面存在多处高影响力问题——尤其是**若干在门禁全绿下仍然触发的 P0 缺陷**，以及**高达 99.1% 的简单查询框架开销**和 **6.1 秒的 AXI 5.6 MB 冷扫描瓶颈**。

### 0.2 八大最核心发现速览

1. **【P0 / 已实测复现】`session.doctor` 传 `target.session_id="all"` 会直接销毁全部存活会话**：`dispatcher.cpp:1841` 未判断 `action == "session.close"`，实测 7 个健康 session 瞬间全部被 `session.close` 清空（7 -> 0），随后因返回 `session.close` 载荷违反 `session.doctor` response schema 而报 `INTERNAL_RESPONSE_SCHEMA_VIOLATION`。
2. **【P0 / 已实测复现】配置/环境错误自毁或直接 `SIGABRT` 崩溃**：
   - `XDEBUG_SESSION_IDLE_TIMEOUT_SEC=not_a_number` 触发 `INVALID_CONFIG` 时漏填 4 个必填错误字段，被自身响应校验拦截吞掉原始根因，向 AI 返回不可恢复的 `INTERNAL_RESPONSE_SCHEMA_VIOLATION`。
   - `XDEBUG_LOG_PATH_MODE=bad_mode` 令 `--stdio-loop` 与 `xdebug log bundle --redact` 因未捕获 `std::invalid_argument` 直接 `SIGABRT`（`rc=-6`）；Oneshot CLI 则将其误报为 `error_layer: "schema", code: "INVALID_REQUEST"`。
   - 未设置 `XVERIF_HOME` 时，前端 `chdir` 到工作目录后调用引擎全部失败（`SCHEMA_VALIDATION_CONFIG_ERROR`），缺少 `/proc/self/exe` 兜底。
3. **【P0 / 已实测复现】XOUT 存在多处静默丢信息与严重退化**：
   - `batch` 混合成功与失败项时，XOUT 在渲染错误汇总后提前 `return`，**100% 丢弃全部成功子项的数据值**。
   - `schema` action 的默认 XOUT 丢失所有嵌套对象结构（`query`/`filter`/`address`/`config` 仅显示 `any/object`）和 `target` 约束，AI 无法凭默认 XOUT 构造复杂请求。
   - `emit_error` 丢弃 `validation`、`RESOURCE_PROVENANCE_MISMATCH` 的 10 个校验字段、`ANALYSIS_MEMORY_LIMIT_EXCEEDED` 的 4 个内存诊断字段与 `schema_path`；`stream.query(packet_window)` XOUT 静默丢弃 `beat_fields_preview`。
   - `axi.query` 紧缩模式 XOUT（8,026 B）反而**比 Compact JSON（7,636 B）更大（1.05×）**，主要因绕过 `logic_value_xout` 打印 1024-bit 前导零与多 section 空格填充。
4. **【P0 / 已实测复现 + 源码复核】多个核心验证分析存在静默误报/漏报**：
   - `signal.anomaly.inspect` 默认 `end="max"`（`UINT64_MAX`）将任何正常翻转信号（甚至 `clk`）误报为持续 `1.84e16 ns` 的 `stuck`（已实测复现）。
   - `trace.driver` / `trace.load` 的 `args.role` 与 `no_statement_only` 过滤对最终输出**完全失效**（已实测复现），且 `should_skip_signal_name` 子串匹配 `clk`/`rst` 会静默丢弃 `awburst`、`arburst`、`first_*`、`worst_*` 等正常信号（源码复核）。
   - `apb_analyzer.cpp:204` 与 `axi_analyzer.cpp:200` 仅判大写 `"X"`/`"Z"` 而 NPI 返回小写 `"x"`/`"z"`，导致控制信号为 X/Z 时虚构事务（源码复核）；`stream_expr.cpp:178-199` 破坏 SV 四态逻辑（`0 && x -> x`、`0 & x -> x`）（源码复核）。
   - `offset` 指定 `unit="cycle", edge="dual"` 静默退化为仅按 `posedge` 计数（已实测复现）；`axi.export` 省略 `output.path` 时强制写盘导致预览分支成死代码（已实测复现）。
5. **【P0 / 已实测复现】`xdebug log bundle --redact` 泄露未脱敏本机绝对路径**：将含完整绝对 `logDir` 的 `npi_startup.log` 原样打包进脱敏归档，违背 `doc/agents/xdebug/logging.md:96` 合同。
6. **【架构 / 已实测复现】前端链接 `libNPI.so` + 每查询 `fork+exec` 18 MiB helper**：`Makefile:27` 定义了 `FRONTEND_LDFLAGS = -pthread` 却从未生效，前端实际链接 `libNPI.so`（冷启动 ~63 ms）；更关键的是每次查询即使在 `--stdio-loop` 下仍通过 `EngineAdapter::invoke` `fork+exec` 启动 `xdebug-engine ai query -` 转接 UDS，导致 **99.1% 延迟为纯框架开销**。
7. **【性能 / 已实测复现】延迟与扩展性存在 10×~100× 优化空间**：
   - 简单 `value.at`：UDS 直连 server 仅 **1.32 ms**，但 `--stdio-loop` 需 **42.97 ms（32.6×）**，Oneshot CLI 需 **151.18 ms（114.5×）**。
   - `batch` 10× `value.at`：冷启动首次需 **1,100.16 ms**（仅加载编译 5.35 MiB `batch.response.schema.json` 就占 **659 ms**），Oneshot 中位数 **1,206.15 ms**（相对理论 13.2 ms 慢 **91×**）。
   - 5.62 MB AXI FSDB 冷扫描需 **6,115.08 ms**（对比 479 KB 5,000 事务 APB 仅 **82.71 ms**，慢 **74×**），主因每笔事务做 16 次×2 的 `npi_fsdb_sig_by_name` 查找（~20.5 万次）及每周期深拷贝 `std::map`；60 KB Stream 冷扫描需 **727.52~903.38 ms**，因 `ClockExpressionSampleScanner` 在每个非时钟跳变上都重建 3 个 `std::map` 并求值 AST。
8. **【可维护性 / 源码复核】21.5k 行 Schema 工具链存在自引用遮蔽与巨型文件堆积**：`sync_runtime_request_schemas.py:1179` 的 `collect_arg_schemas` 用旧 checked-in schema 反向覆盖了 **42/55 个 `ADDITIONAL_ARG_SCHEMAS` 键**；全仓 137 个 `g_*` 全局状态、双 JSON 类型导致 13 处 `parse(dump())`、多份协议/表达式/游标代码复制粘贴，以及超 1,200 行仍参与编译的死代码。

---

## 一、XOUT 与 JSON 输出质量、AI 信息准确度与错误信息有效性

### 1.1 32 组 XOUT vs JSON 实测体积与压缩比

在真实宿主机上对 32 个代表性请求成对采集 Pretty JSON（默认 `--json`）、Compact JSON（`separators=(',',':')`）与 XOUT（默认输出）字节数及信封元数据占比：

| 请求场景 | ok | Pretty JSON (B) | Compact JSON (B) | XOUT (B) | XOUT/Pretty | XOUT/Compact | `tool`+`session` 占比 (Compact) |
|---|---:|---:|---:|---:|---:|---:|---:|
| `value.at`（单信号 2 点） | true | 2,183 | 1,529 | **101** | **0.046×** | **0.066×** | **52.4%**（242+559 B） |
| `schema` (`stream.config.load`) | true | 16,236 | 9,416 | 1,004 | 0.062× | 0.107× | 2.6% |
| `schema` (`axi.query`) | true | 27,227 | 16,773 | 2,318 | 0.085× | 0.138× | 1.4% |
| `session.doctor` | true | 1,129 | 963 | 152 | 0.135× | 0.158× | **83.2%**（242+559 B） |
| `trace.driver` | true | 5,251 | 3,366 | 957 | 0.182× | 0.284× | 32.9%（242+867 B） |
| `batch.mixed_ok_err`（1成1败） | true | 4,245 | 2,773 | 778* | 0.183× | 0.281× | 8.7%（*丢弃成功项值） |
| `stream.query` (`packet_at`) | true | 5,707 | 3,542 | 1,508 | 0.264× | 0.426× | 22.4% |
| `trace.active_driver` | true | 6,552 | 4,119 | 1,848 | 0.282× | 0.449× | 26.9% |
| `signal.anomaly.inspect` | true | 2,103 | 1,603 | 652 | 0.310× | 0.407× | 51.2% |
| `apb.query`（5 txns） | true | 2,472 | 1,836 | 771 | 0.312× | 0.420× | 44.9% |
| `scope.list`（24 信号） | true | 7,516 | 4,683 | 2,396 | 0.319× | 0.512× | 17.1% |
| `signal.changes` | true | 2,595 | 1,935 | 890 | 0.343× | 0.460× | 41.4% |
| `ahb.query`（5 txns） | true | 3,521 | 2,485 | 1,234 | 0.350× | 0.497× | 33.2% |
| `counter.statistics` | true | 3,348 | 2,347 | 1,174 | 0.351× | 0.500× | 34.1% |
| `trace.x_origin`（8 hops） | true | 8,803 | 5,544 | 3,267 | 0.371× | 0.589× | 19.9% |
| `verify.conditions`（X/Z） | true | 2,268 | 1,723 | 905 | 0.399× | 0.525× | 46.5% |
| `signal.statistics` | true | 3,049 | 2,220 | 1,228 | 0.403× | 0.553× | 36.1% |
| `axi.statistics` | true | 1,995 | 1,781 | 810 | 0.406× | 0.455× | 46.6% |
| `window.verify` | true | 2,190 | 1,709 | 940 | 0.429× | 0.550× | 46.9% |
| `protocol.handshake.inspect` | true | 2,061 | 1,686 | 1,075 | 0.522× | 0.638× | 47.5% |
| `axi.analysis`（latency） | true | 4,091 | 3,006 | 2,496 | 0.610× | 0.830× | 27.6% |
| `signal.sampled_pulse.inspect` | true | 2,909 | 2,249 | 1,881 | 0.647× | 0.836× | 35.6% |
| `axi.query` (`include_data=true`, 5 txns) | true | 24,089 | 17,375 | **16,591** | 0.689× | **0.955×** | 4.8% |
| **`axi.query`（默认紧缩, 5 txns）** | true | 11,032 | **7,636** | **8,026** | 0.728× | **1.051×** | 10.9% |
| `actions` (`view="guide"`) | true | 6,569 | 6,448 | 6,173 | 0.940× | 0.957× | 3.8% |

**核心冗余观察**：
1. **JSON 信封固定税极高**【已实测复现】：每次调用无论多小都重复回传 242 B 的 `tool`（含 64 字符 `schema_revision` 与拼接 `build_id`）及 553~867 B 的完整 `session` 对象（包含完整绝对 `fsdb`/`daidir` 路径、`work_dir`、`pid` 等）。`value.at` 返回值仅 101 B，JSON 信封元数据占 Compact JSON 的 **52.4%**；`session.doctor` 高达 **83.2%**。
2. **AXI XOUT 体积反超 Compact JSON**【已实测复现】：`axi.query`（5 txns）在 XOUT 中为 **8,026 B > Compact JSON 7,636 B（1.051×）**。原因有三：（1）`axi_query.cpp` 为每笔事务拆出 `transaction_N_address`/`_data`/`_beats`/`_response` 4 个独立 KV 块，重复打印标签和空格对齐；（2）AXI `data`/`addr`/`wstrb` 直接输出带完整前导零的原始字符串（如 1024-bit `1024'h0000...0000f82beac4c2e319e8`，单列宽度 265 字符，所有空白列被表格对齐垫出数百空格），**未走 `logic_value_xout` 压缩**；（3）JSON 中 `summary.direction` 与 `data.filter.direction` 重复（`apb/ahb/axi.query` 均如此）。
3. **采样上下文模板膨胀**【已实测复现】：`verify.conditions`、`window.verify`、`signal.statistics`、`counter.statistics`、`protocol.handshake.inspect`、`signal.sampled_pulse.inspect` 在每次响应中输出 **14~18 行** `clock_context` / `sampling` 样板（含 `sample_point_applied: false`、`sample_point_ignored_for_negedge: false` 以及内容完全一致的 `requested_sampling` 与 `effective_sampling`）。在 `verify.conditions` 中，单条 check 仅 2 行，而 `clock_context` 占了 **65%+ 的输出篇幅**；且时间 `95ns` 同时出现在 `summary.time`、`clock_context.requested_time`、`checks[].time` 三处。
4. **重复元数据**【源码复核 + 已实测复现】：
   - `scope.roots` 同时返回 `roots[].{wave,design}` 以及冗余的 `wave_roots`/`design_roots` 数组（`xdebug/src/engine/service/actions/waveform/scope_discovery.cpp`）。
   - `stream_meta_json` 把 8 个顶层 key 再嵌套复制进 `meta["summary"]`（`xdebug/src/waveform/stream/stream_exporter.cpp`）。
   - `signal.changes`、`axi.query` 等在每次正常响应中硬编码整段英文教程文本（如 `semantic_note` 158 字节、`data_hint` 233 字节），消耗高频调用 Token。

### 1.2 XOUT 信息丢失、静默截断与格式缺陷

| # | 严重度 | 位置 | 证据级别 | 问题描述与对 AI 的影响 |
|---|:---:|---|:---:|---|
| X1 | **P0** | `xdebug/src/api/xout_renderer.cpp:135-175` | **已实测复现** | **`batch` 混合成功与失败项时丢失全部成功结果**：实测 2 子项（`[0]` `value.at` 成功返回 `8'h22`，`[1]` `INVALID_REQUEST`），`render_generic` 打印完 `results:` 摘要表与 `error_1_:` 后直接 `return;`，子项 `[0]` 的值在 XOUT 中**彻底消失**。AI 只能重发请求或改用 `--json`。 |
| X2 | **P0** | `xdebug/src/api/action_catalog.cpp:256-299` | **已实测复现** | **`schema` action 的 XOUT 无法支撑 AI 构造复杂请求**：实测 `schema(axi.query)` 与 `schema(stream.config.load)` 仅展示顶层 `arguments:` 扁平表；`address`/`id`/`query`/`output`/`time_range`/`config` 全部只显示 `type: any/object`，丢失所有嵌套字段、`oneOf`/`anyOf` 分支、`target` 要求，且 `examples:` 仅给相对文件路径不给最小可运行 JSON。AI 若遵循"默认用 XOUT"，将被迫靠猜参触发反复报错。 |
| X3 | **P0** | `xdebug/src/api/text_response_builder.cpp:420-464` | **已实测复现** | **`emit_error` 丢弃关键结构化诊断字段**：实测 `RESOURCE_PROVENANCE_MISMATCH` 的 `manifest_path`/`manifest_schema_version`/`manifest_state`（及全部 10 个哈希/来源字段）、`ANALYSIS_MEMORY_LIMIT_EXCEEDED` 的 `current_estimated_bytes`/`hard_max_bytes`/`protocol`/`key_summary`、`INTERNAL_RESPONSE_SCHEMA_VIOLATION` 的 `validation.issues`、`axi.config.load` 的 `validation.signals`、以及所有错误的 `schema_path` 在 XOUT 中**全部消失**。 |
| X4 | **P1** | `xdebug/src/api/xout_renderer.cpp:236-259` + `text_response_builder.cpp:440-442` | **已实测复现** | **错误 XOUT 重复输出 `validation_issues` 元数据**：`issue_count` 与 `issues_truncated` 在顶层错误 KV 块打印一次，又在 `validation_issues:` 块再打印一次（实测 `value.at.clock_offset` 与 `verify.conditions.ok` 均复现）。 |
| X5 | **P1** | `xdebug/src/engine/service/actions/stream/stream_query.cpp:87-96` | **已实测复现** | **`stream.query(packet_window)` XOUT 静默丢弃 `beat_fields_preview`**：实测 JSON 含 `beat_fields_preview`（`json_has_beat_preview: true`），XOUT 完全无该列（`xout_has_beat_preview: false`），且代码读取已废弃 key `total_beats`/`truncated`（实际为 `total_count`/`response_truncated`）。非 `summary` 视图亦丢失 `control_xz_count`/`data_xz_count`/`ready_bp_conflict_count`。 |
| X6 | **P1** | `xdebug/src/api/text_response_builder.cpp:235-253,559-587` | **源码复核** | **通用渲染器静默丢弃嵌套字段**：`emit_json_table` 静默忽略表格项内的嵌套数组/深层对象；`emit_xout_summary` 仅展开硬编码白名单嵌套对象，其余（如 `summary.offset`）全部静默丢失。 |
| X7 | **P1** | `xdebug/src/engine/engine_action_handler.cpp:246-275` | **源码复核** | **引擎 XOUT 不渲染顶层 `warnings` 与 `suggested_next_actions`**：`EngineActionHandler::render_xout` 从不输出这两个顶层字段。`verify.conditions` 实测能看到 `warnings:` 仅是巧合——`server.cpp:780` 在 `engine_query.cpp:1040` 将 `data.warnings` 提升到顶层**之前**就渲染了 XOUT。 |
| X8 | **P2** | `value_at.cpp` / `axi_query.cpp` / `protocol_statistics_filter.cpp` / `axi_export.cpp` / `apb_export.cpp` / `ahb_export.cpp` | **源码复核** | **多处领域 XOUT 投影漂移与漏字段**：`value.at` XOUT 丢 `clock_context`/`origin_times`/`clamped`/`xbit_hints`；`axi.query` 列表丢 `security`/`privileged`/`crosses_4kb`/`exclusive`/`beat.user`；`protocol_statistics_filter` 丢 `filter.security`/`exclusive`/`cacheable`；`axi_analysis` 与 `axi/apb/ahb.export` 投影不存在的 summary key（如 `finding_count`/`row_count`）却过滤掉了诊断与字节统计。 |
| X9 | **P2** | `xdebug/src/engine/service/actions/waveform/signal_inspect.cpp`（实测 `signal.statistics`） | **已实测复现** | **`signal.statistics` XOUT 归属错位**：在实测输出中，`transition_count`/`first`/`final`/`min`/`max`/`low_cycles`/`high_cycles` 等信号统计指标被拼在 `sampling.effective:` 标题下，而非独立 `statistics:` 节，语义混淆。同样 `counter.statistics` 将 `cnt`/`vld`/`min_count` 混入 `sampling.effective:`。 |

### 1.3 提供给 AI 的信息准确度与误导性错误反馈

以下缺陷会**直接诱导 AI 走向错误排查路径或陷入死循环重试**：

1. **【P0 / 已实测复现】`INVALID_CONFIG` 错误自毁为 `INTERNAL_RESPONSE_SCHEMA_VIOLATION`**
   - **位置**：`xdebug/src/api/dispatcher.cpp:1162, 1395-1400`。
   - **实测现象**：设置 `XDEBUG_SESSION_IDLE_TIMEOUT_SEC=not_a_number` 后执行 `session.list`，`dispatcher` 构造 `INVALID_CONFIG` 时漏填响应 Schema 要求的 `config_key`、`config_source`、`expected`、`next_actions`。前端出口响应校验捕获违规并覆写整个响应为：
     - JSON：`code: "INTERNAL_RESPONSE_SCHEMA_VIOLATION", error_layer: "internal", recoverable: false`（原环境变量名与错误原因全部销毁！）。
     - XOUT：连 `validation.issues` 也被 `emit_error` 丢弃，AI 只看到一行“handler response violated its action-specific response schema”，完全无从得知是环境变量配错。
2. **【P0 / 已实测复现】`SESSION_MODE_MISMATCH` 的 `correct_example` 指向同一个不兼容的 session**
   - **位置**：`xdebug/src/api/dispatcher.cpp:1219-1222`。
   - **实测现象**：对 design session `rev_d` 调用 `value.at`，报错信息说 `session rev_d is design`，紧接着给出的 `correct_example` 却是 `{"action":"value.at","target":{"session_id":"rev_d"},...}`——AI 若直接套用示例将立即再次触发同一错误。
3. **【P1 / 已实测复现 + 源码复核】多处手写 helper 构造非法 `correct_example`**
   - **实测复现**：`trace.driver` 触发 `SIGNAL_NOT_FOUND` 时，`xdebug/src/engine/service/actions/design/design_action_helpers.h:10-12` 返回 `correct_example.args.line_limit = 16`，但 `trace.driver.request.schema.json` 根本没有 `line_limit` 字段（`additionalProperties: false`），照抄示例必然报 `INVALID_REQUEST`！
   - **源码复核**：`waveform_action_error_helpers.h:24-26` 为 `list.create`/`list.load`/`list.export`/`event.config.load` 生成 `{"signal":"top.u.valid","time":"10ns","clock":"top.u.clk"}`；`request_validator.cpp:33-80` 用空 `args: {}` 覆盖示例；`protocol_action_helpers.h:314` 对 APB/AHB 硬编码 `"xdebug-axi-export"`；`runtime_schema_validator.cpp:2529-2533` 把用户非法 `target` 原样复制进 `correct_example`（在实测 `core_ai1_not_wrong_prefix` 中复现：`correct_example.target` 仍同时保留了互斥的 `fsdb` 与 `session_id`！）。
4. **【P1 / 已实测复现】Schema 校验器误指字段与误导性 `did_you_mean`**
   - **`not` 约束硬编码 `"args."` 前缀并盲选 `anyOf[0]`**（`runtime_schema_validator.cpp:1859-1873`）：实测给 `scope.list` 传 `target: {"session_id":"r2_w","fsdb":"..."}`，返回 `invalid parameter target: args.daidir is not allowed in this combination`——请求里既没有 `args` 也没有 `daidir`！
   - **`oneOf` 忽略 `const` 判别字段、按最少错误数盲选分支**（`runtime_schema_validator.cpp:1809-1822`）：实测给 `ahb.export` 传 `address: {"mode":"exact","values":["0x10",...,"0x50"]}`（5 个非法 `0x` 字符串），校验器因 `range` 分支仅 4 错 < `exact` 分支 5 错，直接告诉 AI `args.address.values: unknown property 'values'; did you mean 'mode'?` 且 `args.address.mode: must be "range"`，把 AI 引向完全错误的模式！
   - **`did_you_mean` 距离阈值过宽（`< 8`）且跨 8 层嵌套收集**（`runtime_schema_validator.cpp:1424-1464`）：实测传未知 action `"zzzzzzzzzzzz"` 建议 `"actions"`；传 `args.offset.value` 建议 `"edge"`；传 `args.pad` 建议 `"view"`。
   - **`error.received` 无长度截断**（`runtime_schema_validator.cpp`）：实测传 17 MiB `"AAA..."` 触发 `INVALID_REQUEST`，响应将 17 MiB 字符串**完整回显两次**（`error.received` 与 `json.error.received`），单条错误响应膨胀至 >35 MiB，极易撑爆 AI 上下文或管道缓冲！
5. **【P1 / 已实测复现】`ANALYSIS_MEMORY_LIMIT_EXCEEDED` 报告错误的字节数与错误协议建议**
   - **位置**：`xdebug/src/waveform/cache/analysis_repository.cpp:385, 390`。
   - **实测现象**：在 `axi.query` 触发缓存硬上限（256 B）时，返回 `protocol: "axi"`、`current_estimated_bytes: 0`（用了已驻留内存而非本次待建估算字节！），`next_actions` 竟给出 stream 专属建议 `"For stream analysis, explicitly retry with cache_scope=range"`（AXI 根本不支持 `cache_scope`）。
6. **【P1 / 已实测复现】`CLOCK_NOT_FOUND` 不可达**
   - **位置**：`xdebug/src/engine/engine_action_handler.cpp:60-66`。
   - **实测现象**：给 `signal.statistics` 传不存在的 `args.clock`，因 `"Clock signal not found"` 先命中 `"signal not found"` 子串匹配，返回 `code: "SIGNAL_NOT_FOUND"`、`invalid_arg: "args.signal"`、`correct_example: {"signal":"top.signal"}`，误导 AI 去修完全正确的 `args.signal`。
7. **【P1 / 已实测复现】`expr.normalize` 在 waveform 会话上泄漏内部 routing schema**
   - **位置**：`xdebug/src/api/dispatcher.cpp` 路由检查遗漏。
   - **实测现象**：在 waveform session `r2_w` 上调用 `expr.normalize`，未在前端返回可恢复的 `SESSION_MODE_MISMATCH`，而是直通内部引擎 schema 校验，向 AI 暴露内部路径 `schemas/v1/internal/actions/expr.normalize.request.schema.json`、`invalid_arg: "routing.mode"`、`recoverable: false` 及 `routing.daidir: missing required property`。
8. **【P1 / 已实测复现 + 源码复核】Verdict、完整性标记与语义陷阱**
   - **`verify.conditions` 将纯 `unknown` 判为 `verdict: "fail"`**【已实测复现】：无论信号缺失还是表达式求值为 `1'hx`（`passed=0, failed=0, unknown=1`），均返回 `verdict: "fail"`，与 `failed: 0` 语义冲突；同时其时钟沿默认为 `negedge`，与多数 action 的 `posedge` 相反，极易在未显式指定 `edge` 时静默踩错沿。
   - **`window.verify` 提前终止仍宣称 `scan_complete: true, analysis_complete: true`**【已实测复现】：3 个条件（`always c==99`、`never c==99`、`eventually c==5`）在 60ns 第 1 个周期就因 `decisive_result` 停扫（`65ns..200ns` 未扫），却把未扫完的 `never c==99` 标为 `passed: true`、`eventually c==5` 标为 `passed: false`，且宣称 `scan_complete: true, analysis_complete: true`！
   - **`window.verify` 在 0 个时钟沿时返回 `verdict: "pass"`**【源码复核】（`ai_window_verify`）；`event.find(mode="first")` 设 `scan_complete: true, total_count: 1`【源码复核】；`scope.roots(source="auto")` 在纯 waveform 会话报告 `scan_complete: false, analysis_complete: false`【源码复核】。
   - **`simplify_active_driver_payload` 伪造线性因果链**【源码复核】（`xdebug/src/engine/service/trace_source_path_formatter.cpp`）：将并列 RHS 操作数压缩拼成 `sig1 -> sig2 -> target` 的线性路径，并剥离原始 `limitations`/`values`/`alias_candidates`，可能诱导 AI 误解硬件拓扑。
   - **错误层/错误字段写错位置**【已实测复现 + 源码复核】：`main.cpp:456-474` 与 `stdio_loop.cpp:417-430` 把所有未捕获 C++ 异常包装成 `error_layer: "schema", code: "INVALID_REQUEST"`（已实测复现）；`stdio_loop.cpp:302-306` 把 64 MiB 传输超限 `REQUEST_TOO_LARGE` 标为 `error_layer: "schema"`（已实测复现，违背 `coding-standards.md:13`）；`signal_inspect.cpp:19-44` 与 `clock_point_query.cpp:124-126` 将错误详情写到顶层而非 `error` 对象；`protocol_query_filter.cpp:41` 与 `protocol_statistics_filter.cpp:122` 在 AHB 错误文案里写死 `"APB"`。

---

## 二、整体架构合理性、代码风格与可维护性

### 2.1 当前架构拓扑与核心分层违例

```mermaid
flowchart LR
    CLI["xdebug 前端 (7.6 MiB)<br/>误链接 libNPI.so / libnpiL1.so"]
    SCHEMA["RuntimeSchemaValidator<br/>(2,885 LOC, 每次 dump+parse)"]
    HELPER["xdebug-engine ai query -<br/>(18 MiB, 每次查询 fork+exec!)"]
    SRV["xdebug-engine --server<br/>(单线程 UDS/TCP/File 循环)"]
    NPI["Verdi NPI / FSDB / Daidir"]

    CLI --> SCHEMA
    SCHEMA -->|"EngineAdapter::invoke<br/>fork+exec + pipe dump(2)"| HELPER
    HELPER -->|"重读 manifest/schema<br/>新建 owners/pid-nonce 日志目录"| SRV
    SRV -->|"1.32 ms 实际查询"| NPI
    SRV -->|"全量回传 JSON + 无条件 __xout"| HELPER
    HELPER -->|"stdout pipe"| CLI
    CLI -->|"响应 Schema 二次 dump+parse 校验"| OUT["stdout"]
```

架构层面存在 **6 项结构性缺陷**：

1. **【严重分层违例 / 已实测复现】前端 `xdebug` 二进制错误链接了完整 NPI 库**：
   - `xdebug/Makefile:27` 明确定义了 `FRONTEND_LDFLAGS = -pthread`（旨在让前端轻量化、无 EDA 运行库依赖），但在 `Makefile:333` 链接 `xdebug` 时错用了 `$(LDFLAGS)`（含 `-lNPI -lnpiL1`），且 `CORE_OBJS` 混入了调用 NPI 的 `core/npi/time_contract.cpp`。
   - `ldd xdebug/xdebug` 实测直接依赖 `libNPI.so` 和 `libnpiL1.so`，导致前端膨胀至 **7.6 MiB**，纯本地无会话命令 `actions` 冷启动中位数达 **63.34 ms**，且在无 Verdi `LD_LIBRARY_PATH` 的机器上连本地前端都无法运行！
2. **【核心架构反模式 / 已实测复现】前端不直连 UDS/TCP Server，每条查询 `fork+exec` 18 MiB helper**：
   - 即使在 `--stdio-loop` 持久化模式下，前端每收到一条引擎请求都要通过 `EngineAdapter::invoke` `fork+exec` 一个全新的 18 MiB `xdebug-engine ai query -` 进程去中转一次 UDS/TCP 请求。
   - 这不仅把 1.32 ms 的查询放大到 42.97 ms（32.6×），还在每次查询后在 `owners/<pid>-<nonce>/logs/` 创建新目录（一次 56 秒的 Probe 实验产生了 **79 个** `owners/` 目录，导致 `log bundle` 碎片化严重）。
3. **【循环依赖与 ODR 违例 / 源码复核】**：
   - `api/` 反向依赖 `engine/`：`xdebug/src/api/dispatcher.cpp:16` `#include "engine/service/contract_bound_request.h"`。
   - `core/` 反向依赖 `api/`：`xdebug/src/core/ai/common_blocks.h:3` `#include "api/json_types.h"`。
   - `engine/` 反向依赖 `api/`：`engine/engine_query.cpp:3` 与 `engine/engine_action_handler.cpp:5` 包含 `api/response.h` 与 `api/text_response_builder.h`。
   - **ODR 冲突**：`xdebug_core::is_tcp_transport` 在 `core/transport/socket_utils.h:7` 与 `core/session/transport_common.h:248` 两处重复定义。
   - **渲染器违背 `architecture.md:44`**：`text_response_builder.cpp:610-615` 在共享渲染器中按 action 名（`session.open`/`doctor`/`close`）硬编码分支。
   - **生产二进制编译测试故障注入后门**：`env_config.cpp:349-371` 无条件编译 5 个测试故障注入环境变量（未用 `#ifdef` 隔离）。
4. **【双套 Session 生命周期实现导致行为漂移 / 源码复核】**：
   - 前端 `SessionCatalog` 与后端 `SessionManager`/`SessionRegistry` 各自维护一套状态文件解析、过期判断与清理逻辑，直接引发了诸如 `INVALID_CONFIG` 契约失配、`session.doctor all` 路由错误、损坏 `state.json` 静默吞掉、以及 `direct_*` 临时目录与 `.lock` 文件永久泄漏等一致性缺陷。
5. **【137 个 `g_*` 可变全局状态 / 源码复核】**：
   - `waveform/server/`、`engine/service/` 与 `core/logging/` 广泛依赖 `g_fsdb_file`、`g_session_id`、`g_axi_analyzer`、`g_stream_analyzer` 等 137 个全局变量，导致服务层无法并发处理多个请求（单线程阻塞，连健康探测 `ping` 都会被 >2s 的查询堵死并触发 `session.gc` 误杀），也阻断了进程内嵌入式调用或单元测试隔离。
6. **【单线程 Server + 2s Ping 导致 `session.gc` 误杀繁忙健康会话 / 源码复核】**：
   - `server.cpp` 单线程串行处理请求，而 `session.gc` 使用 2 秒超时的 ping 判定存活性；当一个健康会话正在执行耗时 6.1 秒的 AXI 冷扫描时，并发的 `session.gc` 会因 ping 超时误判为失联并将其强杀。

### 2.2 巨型文件、双 JSON 类型、代码重复与死代码

**Top 11 巨型文件（God Files）**：

| 文件 | LOC | 主要职责堆积问题 |
|---|---:|---|
| `xdebug/src/api/runtime_schema_validator.cpp` | 2,885 | 集 Schema 加载、Draft-7 投影、自研 AST 诊断、示例构造、新旧两套诊断代码（含 ~280 行死代码）于一身 |
| `xdebug/src/api/dispatcher.cpp` | 2,350 | 路由、配置校验、会话生命周期（`handle_session` 单函数 645 LOC）、batch 编排与错误标准化耦合 |
| `xdebug/src/waveform/stream/stream_analyzer.cpp` | 1,694 | Packet 状态机在同文件内**复制粘贴 3 遍**，混合缓存、采样与统计逻辑 |
| `xdebug/src/core/session/session_manager.cpp` | 1,515 | 进程启动、等待、LSF/UDS/TCP/File 清理、心跳、回收逻辑全部平铺 |
| `xdebug/src/waveform/server/service/signal_analysis.cpp` | 1,436 | 统计、跳变、稳定性、计数、窗口验证混合 |
| `xdebug/src/waveform/server/server.cpp` | 1,323 | UDS/TCP/File 三种传输循环 + 请求分发 + XOUT 预渲染 + 生命周期日志 |
| `xdebug/src/waveform/axi/axi_analyzer.cpp` | 1,259 | 通道采样、事务追踪、位宽回填、过滤与导出辅助耦合 |
| `xdebug/src/waveform/cache/analysis_repository.cpp` | 1,240 | 缓存键、代际淘汰、估算、游标绑定、硬限检查与错误构造耦合 |
| `xdebug/src/engine/engine_query.cpp` | 1,165 | 引擎入口、模式路由、信号/design/waveform 桥接与响应拼装 |
| `xdebug/src/combined/active_trace_service.cpp` | 1,145 | 多模式 active trace 编排、超时控制与结果格式化 |
| `xdebug/src/engine/service/trace_source_path_formatter.cpp` | 931 | 源码读取、窗口裁剪、路径简化与 XOUT 渲染耦合 |

**系统性代码重复与风格债务**：
- **双 JSON 类型混用**：24 处使用 `nlohmann::ordered_json`、5 处使用 `nlohmann::json`，导致全仓出现 **13 处 `PlainJson::parse(x.dump())` 文本往返转换**（其中响应 Schema 校验位于每条请求的热路径上！）。
- **大块复制粘贴**：
  - APB/AHB/AXI 的 query/statistics/export/cursor/window handler 存在高度重复的骨架与参数校验；
  - 5 个几乎完全一致的 `waveform_cursor_*.cpp`；
  - **4 套** `hex_to_bits`/`dec_to_bits`、**4 套** `normalize_signal`、**3 套**表达式解析器（`common/expression.cpp`、`event_analyzer.cpp`、`stream_expr.cpp`，外加 `event_expr.cpp` 中的 185 行死副本）、**2 套** `render_data_value`；
  - 18 个文件原样复制粘贴同一段 25 行 `#include` 块。
- **已确认仍参与编译的死代码（>1,200 LOC）**：
  - `xdebug/src/waveform/server/service/event_handlers.cpp`（382 LOC，未注册）；
  - `xdebug/src/design/design_postprocess.cpp`（303 LOC，未使用且含越界崩溃隐患）；
  - `xdebug/src/api/runtime_schema_validator.cpp` 中约 280 LOC 旧诊断代码（`raw_issues` 被 `(void)raw_issues` 丢弃）；
  - `xdebug/src/waveform/event/event_expr.cpp:158-343`（185 LOC 未调用的 `ExprParser` 副本）；
  - `xdebug/src/design/trace/trace_bfs_engine.cpp`（113 LOC）；
  - `xdebug/src/engine/service/actions/protocol/axi_export.cpp:123-151,175-204`（预览分支永不可达）；
  - `xdebug/src/api/engine_adapter.cpp:185-210`（`engine.completed` 生命周期日志不可达，因 `L163` 提前返回）；
  - `xdebug/src/core/logging/action_log.cpp:607-630`（陈旧参数白名单）及 8 个未被引用的 `core/*` 头文件/实现。

### 2.3 21.5k 行 Schema 工具链的脆弱性

- **体量失衡与隐式拓扑**：`xdebug/tools`（10,992 LOC）+ `xdebug/specs`（10,533 LOC）= **21,525 LOC**，包含 7 个同步/生成脚本，脚本间存在隐式执行先后顺序，但 `Makefile` 仅串接了其中 2 个；字段描述分散在 3 套独立注册表（`action-reference.md`、`action_contracts.py`、`sync_action_schema_hints.py`）。
- **【高危设计缺陷 / 源码复核】`collect_arg_schemas` 自引用遮蔽**：`xdebug/tools/sync_runtime_request_schemas.py:1179-1236` 在生成 request schema 时会先读取既有 checked-in schema 文件并优先保留旧定义，导致 `ADDITIONAL_ARG_SCHEMAS` 中 **42/55 个键被历史 checked-in 文件反向遮蔽**！修改生成器源码中的参数定义可能被静默覆盖而不生效，违背“source of truth 单向投影”原则。
- **响应 Schema 来源分裂**：部分 action 由显式合同（`non_sampling_response_contracts.py`）投影，另一部分仍从 example JSON 反向推断，造成不同 action 响应严谨度参差不齐；同时全量内联导致 `batch.response.schema.json` 膨胀到 **5.35 MiB**（含 1,949 个 `$defs`，其中 **927 个为精确重复定义**：`error` 重复 80 份占 786 KiB、`logicValue` 80 份占 474 KiB、`sessionRecord` 80 份占 466 KiB，且未裁剪孤立 `$defs`）。

---

## 三、潜在 Bug 全面清单（按模块与严重度分级）

> 统计汇总：本次审计共确认 **P0 缺陷 21 项**（其中 **10 项已实测复现**，11 项源码复核）与 **高影响 P1 缺陷 35+ 项**（其中 **11 项已实测复现**）。以下按 4 大功能域给出完整定位、证据与修复指向。

### 3.1 Core / Runtime / Session / Transport

| ID | 级别 | 证据 | 位置 | 缺陷描述、复现证据与根因 |
|---|:---:|:---:|---|---|
| **C-P0-1** | **P0** | **已实测复现** | `xdebug/src/api/dispatcher.cpp:1840-1880` | **`session.doctor` + `target.session_id="all"` 销毁全部存活会话**：`handle_session` 在 `if (id == "all")` 分支未限定 `action == "session.close"`，实测调用 `session.doctor` 后 **7 个存活 session 全部被关闭（7 -> 0）**，并返回 `INTERNAL_RESPONSE_SCHEMA_VIOLATION`。 |
| **C-P0-2** | **P0** | **已实测复现** | `xdebug/src/api/runtime_schema_validator.cpp:114` + `engine_adapter.cpp` | **未设 `XVERIF_HOME` 时引擎调用全灭**：`EngineAdapter` `chdir` 到工作目录后，引擎按相对路径 `xdebug/schemas/v1/...` 找 schema 且无 `/proc/self/exe` 兜底，实测返回 `SCHEMA_VALIDATION_CONFIG_ERROR: schema file not found`。 |
| **C-P0-3** | **P0** | **已实测复现** | `xdebug/src/core/logging/action_log.cpp:419` + `stdio_loop.cpp` + `main.cpp` | **非法日志环境变量致进程 `SIGABRT` 崩溃**：设 `XDEBUG_LOG_PATH_MODE=bad_mode`（或非法 `XDEBUG_LOG_MAX_BYTES`），实测 `--stdio-loop` 与 `xdebug log bundle --redact` 未捕获 `std::invalid_argument` 直接 `SIGABRT`（`rc=-6`）；Oneshot CLI 则将其错误捕获并伪装成 `error_layer: "schema", code: "INVALID_REQUEST"`。 |
| **C-P0-4** | **P0** | **已实测复现** | `xdebug/src/cli/main.cpp:251-305` | **`xdebug log bundle --redact` 泄露未脱敏绝对路径**：实测归档包含 `owners/.../logs/npi_startup.log`（1,296 B），内含完整 `logDir = <tmp_dir>/.xverif/xdebug/work/...` 未脱敏宿主机绝对路径，违反 `doc/agents/xdebug/logging.md:96`。 |
| **C-P0-5** | **P0** | **已实测复现** | `xdebug/src/api/dispatcher.cpp:1162,1395-1400` | **`INVALID_CONFIG` 响应自毁**：环境变量配置非法时构造的错误对象缺少 `config_key`/`config_source`/`expected`/`next_actions`，实测被响应校验拦截并改写为 `INTERNAL_RESPONSE_SCHEMA_VIOLATION`（原始错误完全丢失）。 |
| C-P1-1 | P1 | **已实测复现** | `xdebug/src/api/dispatcher.cpp:1551` | `target.daidir` 带末尾斜杠（`simv.daidir/`）被误判为不以 `.daidir` 结尾而拒绝（`INVALID_ARGUMENT`）。 |
| C-P1-2 | P1 | **已实测复现** | `xdebug/src/cli/main.cpp` | `xdebug --help` 报错 `INVALID_INPUT: failed to open JSON request file`（缺少标准 `--help` 支持，把 `--help` 当文件路径打开）；同时 stdin 读取缺少尺寸上限保护。 |
| C-P1-3 | P1 | 源码复核 | `xdebug/src/core/session/session_manager.cpp:489` | `wait_for_server` 用轮询次数而非真实墙钟时间计时，单次 probe 阻塞时 300s 超时可膨胀至 >1.75 小时；等待期间忽略 `SIGTERM`，易泄漏持 EDA license 的孤儿后台进程。 |
| C-P1-4 | P1 | 源码复核 | `xdebug/src/waveform/server/server.cpp` + `session_manager.cpp` | 单线程 server 执行 >2s 长查询（如 6.1s AXI 扫描）时阻塞 `ping`，并发 `session.gc` 误判超时并杀死健康会话。 |
| C-P1-5 | P1 | 源码复核 | `xdebug/src/core/process/process_runner.cpp:128` | 子进程在超时边界刚好退出时，`ProcessRunner::run` 未排空已写入管道的 stdout 即按超时丢弃结果。 |
| C-P1-6 | P1 | 源码复核 | `xdebug/src/core/transport/file_exchange.cpp` | 文件传输使用 `dump(2)` 导致 35~64 MiB 合法请求序列化膨胀后被 64 MiB 上限误拒；跨节点使用 `gettimeofday` 计算超时，节点时钟偏移会直接误判请求过期。 |
| C-P1-7 | P1 | 源码复核 | `session_catalog.cpp` / `session_registry.cpp` / `session_manager.cpp` | （1）`direct_*` 临时目录与 `.lock` 文件永不回收；（2）`read_all`/`load_all` 静默吞掉损坏的 `state.json`；（3）`cleanup_session_locked` 在调用 `server.quit` 前标记 `cleanup_failed`；（4）`SessionLifecycleLease` 的 `flock` 缺 `EINTR` 重试；（5）`history/<gen>.json` 明文持久化 TCP `auth_token`。 |
| C-P1-8 | P1 | 源码复核 | `action_log.cpp` / `stdio_loop.cpp` / `sha256_util` | `action_log` 的 `rotate_if_needed` 在互斥锁外执行且 manifest 写入非原子；`stdio_loop` 忽略 stdout `EPIPE` 断管继续空转；`sha256_directory_tree` 拼接文件名与内容时缺长度分隔符存在哈希碰撞风险。 |

### 3.2 Waveform / Signal / Event / Cursor

| ID | 级别 | 证据 | 位置 | 缺陷描述、复现证据与根因 |
|---|:---:|:---:|---|---|
| **W-P0-1** | **P0** | **已实测复现** | `xdebug/src/waveform/server/service/signal_inspect.cpp:762-771` | **`signal.anomaly.inspect` 默认 `end="max"` 必误报 `stuck`**：未显式传 `end` 时内部 `end` 保持哨兵值 `UINT64_MAX`（未钳位至 `fsdb_max_time`），实测对 485ns 波形的活跃时钟 `ai_complex_top.clk` 设 `threshold="1000ns"`，误报 `type: "stuck", begin: "485ns", end: "max", duration: "1.8446744073709066615e+16ns"`！ |
| **W-P0-2** | **P0** | 源码复核 | `xdebug/src/waveform/server/service/signal_inspect.cpp:229-237` | **`signal.sampled_pulse.inspect` 对正常 1 周期同步脉冲误报 `unsampled_valid_pulse`**：`valid_sampled_high_between(lo, hi)` 使用严格不等号 `edges[idx].time < hi`。对于在 posedge `T0` 拉高、在 posedge `T1` 拉低的正常 1 周期同步 `valid`，在 `posedge + sample_point="before"` 下，真实采样点是 `T1`（值为 1），但因 `T1 < T1` 为假而被跳过，触发虚假告警。（注：Round 2 中 `hs_valid` 高电平持续 7 周期，故中间沿满足 `< hi` 未触发，单周期脉冲必中。） |
| **W-P0-3** | **P0** | **已实测复现** | `xdebug/src/waveform/common/edge_index.h:150` | **`offset(unit="cycle", edge="dual")` 静默退化为 `posedge`**：实测在 10ns 周期时钟（posedge 75/85ns，negedge 80ns）上于 `75ns` 偏移 `+1 cycle`，`edge="dual"` 返回 `origin_time: "85ns"`（与 `edge="posedge"` 完全一致，跳过 80ns negedge）。 |
| **W-P0-4** | **P0** | 源码复核 | `xdebug/src/waveform/common/value_filter.cpp:115-128` | **`match_value_filter` Mask 模式语义错误**：（1）跳过 `!value.valid` 检查；（2）从低位向高位扫描时遇 X/Z 立即返回 `Unresolved`，未先检查更高位是否存在确定的不匹配位（SV 掩码语义中任一关注位确定不相等即应返回 `No`）。 |
| **W-P0-5** | **P0** | 源码复核 | `xdebug/src/waveform/common/hex_value.h:12-18` | **`parse_hex_u64` 静默忽略非法尾随字符与溢出**：未校验 `endptr` 与 `errno == ERANGE`，如 `"0x10zzz"` 被静默解析为 `16`，超 64-bit 值静默截断为 `UINT64_MAX`。 |
| **W-P0-6** | **P0** | 源码复核 | `xdebug/src/waveform/common/value_reader.cpp:355-391` | **`SignalValueReader::stream` 窗口偏移越界冲突**：在 `TimeBasedVcIterGuard` 收窄 FSDB 迭代窗口的同时，`read_row` 按偏移量读写目标时刻，若偏移落出被收窄的窗口范围将读到错误/陈旧值或 `NoData`。 |
| W-P1-1 | P1 | **已实测复现** | `xdebug/src/waveform/common/clock_sampling.cpp` | `ClockSampleScanner` 触发 `max_samples=5` 时，实测 `signal.statistics` 返回 `sample_count: 6, known_count: 5`（`sample_count = max_samples + 1`，破坏恒等式 `sample_count == known_count + unknown_count`）。 |
| W-P1-2 | P1 | **已实测复现** | `xdebug/src/waveform/event/event_analyzer.cpp` | **Event 双解析器分裂与优先级缺陷**：（1）实测 `v & r` 通过 `common/expression.cpp` 预校验，运行期落入 `event_analyzer.cpp` 手写 `ExprParser` 报错 `EVENT_FAILED: Unexpected token near: & r`；（2）`event_analyzer.cpp:212-233` 中一元 `!` 优先级低于 `==`/`<`/`>`，导致多 bit 表达式 `!c == 5` 被误解析为 `!(c == 5)`；（3）超过 64 位十进制字面量静默截断。 |
| W-P1-3 | P1 | **已实测复现** | `event.find` / `event.export` / `list.first_change` | 未校验 `end < begin`：实测 `event.find(begin="200ns", end="50ns")` 返回 `ok: true, scan_complete: true, analysis_complete: true, total_count: 0`，而非 `TIME_RANGE_INVALID`。 |
| W-P1-4 | P1 | **已实测复现** | `ai_window_verify`（`signal_analysis.cpp`） | 多条件提前终止误判剩余条件（见 1.3 节，`never` 误报 `passed: true`、`eventually` 误报 `passed: false` 且标 `analysis_complete: true`）。 |
| W-P1-5 | P1 | **已实测复现** | `cursor.set` / `time_contract` | 允许创建含连字符游标名 `err-1`，但实测用 `@err-1` 引用时在 `-` 处被拆分为游标 `err` 减偏移 `1`，报 `CURSOR_NOT_FOUND: cursor not found: err`。 |
| W-P1-6 | P1 | 源码复核 | `edge_cursor_view` / `offset_cursor` / `signal_analysis.cpp` / `nwave_rc` / `event_export` | `EdgeCursorView::is_edge` 单沿 `Negedge` 误报 `Posedge`；`OffsetCursor` delta-cycle 毛刺误跳；`signal.statistics` 时钟模式 `t=0` 哨兵失效、多 bit `high_cycles` 与 `raw` 语义不一致、`0->X->0` 漏计；`axi_outstanding_timeline` 对 `begin` 前在途事务首 delta 算错；`nwave.rc.generate` 单位未归一化且硬报 `valid: true`；`event.export` 剥离位宽且 `group_by` 空值崩；`verify.conditions`/`value.at` 在 `width_reliable=false` 时污染 `bits`。 |

### 3.3 Protocol (AXI / APB / AHB)、Stream 与 Analysis Cache

| ID | 级别 | 证据 | 位置 | 缺陷描述、复现证据与根因 |
|---|:---:|:---:|---|---|
| **P-P0-1** | **P0** | 源码复核 | `xdebug/src/waveform/apb/apb_analyzer.cpp:204-224`、`xdebug/src/waveform/axi/axi_analyzer.cpp:200-202` | **APB 与 AXI `is_active` 大小写不匹配致 X/Z 虚构事务**：两处仅排除 `"0"`、大写 `"X"`、大写 `"Z"`，但 NPI `npiFsdbBinStrVal` 实际返回**小写 `"x"`/`"z"`**！当 `psel`/`penable`/`pready`/`awvalid`/`wvalid`/`arvalid`/`rvalid`/`bvalid` 处于 X/Z 态时，均被误判为有效拉高，直接虚构幽灵读写事务！ |
| **P-P0-2** | **P0** | 源码复核 | `xdebug/src/engine/service/actions/protocol/protocol_statistics_filter.cpp:179,226` | **协议统计掩码过滤漏传 `width_hint`**：调用 `match_value_filter` 时未传位宽，导致全 X 地址在高位掩码条件下被误判为匹配 `Yes`。 |
| **P-P0-3** | **P0** | 源码复核 | `xdebug/src/waveform/stream/stream_expr.cpp:178-199` | **`StreamExpression` 破坏 SV 四态控制逻辑**：`&&`/`||` 只要任一侧含 X 即返回 `x`（`0 && x -> x`、`1 || x -> x`）；按位 `&`/`|` 遇 X 跳过赋值留 `'x'`（`0 & x -> x`）。在 `valid=0, bp=x` 场景下会把 `valid && bp` 算成 X 进而误触发控制 X/Z 告警或错误 stall；此外非法字面量字符被静默丢弃、>64-bit 十进制截断。 |
| **P-P0-4** | **P0** | **已实测复现** | `xdebug/src/engine/service/actions/protocol/axi_export.cpp:96-101` | **`axi.export` 省略 `output.path` 时强制写盘，预览模式 100% 为死代码**：实测不传 `output` 调用 `axi.export`，仍向会话目录写入 `.write.tsv`/`.read.tsv`/`.meta.json`（`status: "written", output_written: true, data: {}`），且默认文件名仅精确到秒级时间戳，1 秒内并发/连调会互相覆盖。 |
| **P-P0-5** | **P0** | 源码复核 | `xdebug/src/engine/service/actions/stream/stream_export.cpp:62-78,246-305` | **`stream.export` 格式欺骗与行数口径分裂**：（1）接受 `output.file_format="xout"` 但 `StreamExporter` 实际按 `\t` 静默写出 TSV；（2）预览分支（`output.empty()`）跳过 `kind` 合法性校验；（3）`packet_beats` 在 `row_count_for_kind`（`transfer_count`）、预览数组（`transfers`）与导出文件（packet 内 beats 数）三处行数口径互不一致。 |
| P-P1-1 | P1 | **已实测复现** | `xdebug/src/waveform/ahb/ahb_analyzer.cpp` | **AHB 省略可选 `hburst`/`hsize` 时注入 `"'bx"` 并污染 `value_width_complete`**：实测加载最小 AHB 配置后，每笔事务被硬填 `burst: "'bx", size: "'bx"`、`beat_index: 0`，并将响应 `value_width_complete` 置为 `false`（附带 `npi_range_size_unavailable, signal: null` 假诊断）。 |
| P-P1-2 | P1 | 源码复核 | `xdebug/src/waveform/axi/axi_transaction_tracker.cpp` / `axi_analyzer.cpp` | AXI4 多拍读事务仅保留最后一拍 `RRESP` 覆盖前拍错误响应；`B` 先于 `WLAST` 被误计为 `orphan_b`；`AR->R` 同周期协议违规漏检；ID 比较按原始字符串而非规范化数值（导致 `"010"` 被按八进制解析、`"0a"` 被解析为 `0`）；`axi.query` 静默将未知 `direction` 映射到 `writes`；`get_transactions_in_range` 漏掉在窗口内完成但发起更早的事务。 |
| P-P1-3 | P1 | 源码复核 | `xdebug/src/waveform/ahb/ahb_statistics.cpp` | `ahb.statistics` 对 `error_count` 与 `total_wait_cycles` 忽略 `filter`（全量计数与过滤后计数混装）。 |
| P-P1-4 | P1 | 源码复核 | `xdebug/src/waveform/stream/stream_analyzer.cpp` | 交错通道（interleaved channel）packet 排序颠倒；64-bit 通道过滤因位宽限制无法匹配 `>63`；idle/reset 周期计入膨胀 `data_xz_count`；`cache_scope=range` 与 `full` 的统计边界不一致。 |
| P-P1-5 | P1 | 源码复核 | `xdebug/src/waveform/cache/analysis_repository.cpp` | 缓存代际计数器清空后回卷至 1；游标/代际淘汰逻辑存在突破硬内存上限的窗口；stream 从 `range` 升级到 `full` 存在锁定/重建冲突；FSDB 缓存键使用 1 秒粒度的 `st_mtime` 存在同秒重写碰撞；AXI 内存估算器遗漏 16 条信号路径内存开销。 |
| P-P1-6 | P1 | 源码复核 | 8 个协议/stream action（含 `stream_export.cpp:235 vs 249`） | **校验顺序倒置**：先执行数秒级完整 FSDB 扫描，再校验 `enum`/`format`/`kind` 参数——用户填错一个枚举值要白等 6 秒扫描才报错！ |

### 3.4 Design / Combined（Static Trace / Active Driver / Trace X）

| ID | 级别 | 证据 | 位置 | 缺陷描述、复现证据与根因 |
|---|:---:|:---:|---|---|
| **D-P0-1** | **P0** | **已实测复现** | `xdebug/src/design/trace/trace_engine.cpp:465-487` | **`trace.driver` / `trace.load` 的 `args.role` 与 `no_statement_only` 过滤失效**：`apply_options` 只过滤了 `result.results` 和 `result.control_dependencies`，漏过最终用于拼装输出路径的 `dependency_edges_json`。实测传 `role: "control_dependency"` 与不传过滤器返回完全一致的 3 条路径（含 `data_a`/`data_b` 数据驱动）！ |
| **D-P0-2** | **P0** | 源码复核 | `xdebug/src/design/trace/trace_engine.cpp:611-622` | **`should_skip_signal_name` 暴力子串匹配误杀业务信号**：对完整层次路径转小写后执行 `find("clk") \|\| find("rst")`，导致 `awburst`、`arburst`、`first_beat`、`worst_case`，以及任何位于 `u_clk_ctrl.*`/`u_rst_mgr.*` 下的合法控制/数据信号被静默丢弃！ |
| **D-P0-3** | **P0** | 源码复核 | `xdebug/src/engine/service/actions/combined/trace_x_origin.cpp:120-155,586-600` | **`trace.x_origin` 两处根因定位错误**：（1）`find_x_onset` 在判断是否 X 前就置 `found_previous = true`，导致信号在 FSDB 起始即 X 但发生过 X->X 局部翻转时 `at_fsdb_start` 几乎恒为 `false`，丢失 `fsdb_boundary` 判定；（2）沿依赖回溯时使用 `ReadMode::Current`（NBA 后值）在时钟沿采样上游信号，对于 `d <= 0; q <= d;`（采样前 `d=X`、同沿清 0）会误判 `d` 不含 X 而跳过真正上游、错误终结在 `q`。 |
| **D-P0-4** | **P0** | 源码复核 | `xdebug/src/combined/active_trace_chain.cpp:376-382` + `active_trace_common.h:142` | **跨触发器周期错位与 `force` 输入端口穿透**：（1）`active_trace_chain` 沿组合/时序链路继续使用同一 `active_time` 跨 FF 回溯造成周期偏移；（2）`if (input_port.is_input_like)` 排在 `else if (best_kind == "force")` 之前，作用在模块输入端口上的 `force` 会被穿透继续追到上游端口，无法在 `force` 处终结。 |
| **D-P0-5** | **P0** | 源码复核 | `xdebug/src/engine/service/trace_source_path_formatter.cpp:580-592` | **RTL 源文件不可读时静默丢失全部 trace 结果**：`make_source_path_item_from_location` 在读文件失败（`context.empty()`）时返回空 `{}`，调用方直接丢弃该路径/hop，最终返回 `ok: true, total_count: 0` 且无任何告警（典型场景：在仿真机编译、换目录/另一台机器离线 debug）。 |
| D-P1-1 | P1 | 源码复核 | `xdebug/src/design/trace/trace_engine.cpp:567-594` | `normalize_signal` 用 `strchr('[')` 截断选位，误破坏 `gen_blk[0].sig` 生成块层次名，且遗漏 `enum`/`struct`/`int` 等 SystemVerilog 变量类型。 |
| D-P1-2 | P1 | 源码复核 | `xdebug/src/combined/active_trace_service.cpp` | 公开参数 `limits.max_trace_signals` 被接受后静默忽略（违背 `AGENTS.md` 禁止静默忽略公开参数规范）。 |
| D-P1-3 | P1 | 源码复核 | `trace_x_origin.cpp` / `control_dep_tracer.cpp` / `trace_actions.cpp` | `trace_x_origin` 掩盖 `dynamic_select_x` 并把 `max_chains` 溢出归因给 `c0`；`ControlDepTracer` 漏掉 `for`/`generate`/拼接/位选且异常路径泄漏原生 `npiHandle`；`expr.normalize` 对不存在信号返回 `ok: true`；`trace_actions.cpp` 内置 AST 解析器无法正确处理 `8'hff`、嵌套三目 `?:`、`a[7:0]` 与 `a >> 1`。 |

---

## 四、性能问题、实测剖析与量化优化空间

### 4.1 简单查询全链路延迟分解（`value.at`，10 次重复中位数）

实测证明：**在当前架构下，一条简单查询 99.1% 的耗时消耗在框架外壳而非真实 NPI 查询**。

| 执行路径 | 中位数延迟 | 最小值 | 相对 UDS 直连倍率 | 新增开销拆解（实测归因） |
|---|---:|---:|---:|---|
| **1. 直连 UDS `xdebug-engine --server`** | **1.32 ms** | **0.99 ms** | **1.0×** | 真实 NPI 读值 + server 序列化（620 B 线上传输） |
| **2. `xdebug --stdio-loop --json`（热态）** | **42.97 ms** | 42.18 ms | **32.6×** | **+41.65 ms**：每次查询 `fork+exec` 18 MiB `xdebug-engine ai query -`（重连 `libNPI.so` 动态库 + 重解析 manifest/schema + pipe `dump(2)` + 新建 `owners/<pid>-<nonce>/` 日志目录） |
| **3. `xdebug --stdio-loop --json`（首次冷态）** | **107.76 ms** | — | **81.6×** | 再加 **+64.8 ms**：前端首次加载编译 `value.at` 请求/响应 Schema（125 KiB） |
| **4. `xdebug --json -`（Oneshot CLI）** | **151.18 ms** | 146.85 ms | **114.5×** | **63.34 ms** 前端进程冷启动（含未使用的 `libNPI.so` 加载）+ **~45 ms** 冷 Schema 编译 + **~42 ms** helper `fork+exec` + **1.32 ms** 真查询 |
| **5. `xdebug -`（Oneshot CLI XOUT）** | **152.46 ms** | 149.19 ms | **115.5×** | 与 `--json` 持平（server 端原本就无条件生成 `__xout`） |
| *对照：纯本地 `actions`（Oneshot CLI）* | *63.34 ms* | *61.90 ms* | — | 无会话、无引擎，纯粹是前端进程加载 `libNPI.so` + 校验开销 |

**热路径序列化放大（源码复核）**：
单次引擎查询全链路经历多达 **19 次 JSON 序列化/反序列化**，并且存在三处无谓损耗：
1. `server.cpp:787` 对所有请求（含 `--json` 调用）**无条件计算并附带 `__xout` 文本副载荷**，而 `render_xout` 内部为投影字段又拷贝 `data` 达 4 次；
2. `runtime_schema_validator.cpp` 每次校验响应执行 `PlainJson::parse(response.dump())` 全量字符串化再重解析；
3. `EngineAdapter::invoke` 与 `file_exchange.cpp` 使用 `dump(2)`（带缩进格式化）而非紧凑 `dump()` 传输 IPC 载荷。

### 4.2 `batch` 与 5.35 MiB `batch.response.schema.json` 冷启动惩罚

| 指标（10× `value.at` 批量调用） | 实测耗时 | 归因分析 |
|---|---:|---|
| 理论 10 次 UDS 直连串行总耗时 | **~13.2 ms** | `10 × 1.32 ms` |
| `--stdio-loop` 热态（3 次） | **438.4 / 443.9 / 441.0 ms** | `10 × ~43 ms`（batch 内逐项仍分别 `fork+exec` helper！） |
| `--stdio-loop` 首次冷态 | **1,100.16 ms** | **+659 ms 纯消耗在解析/投影 5.35 MiB `batch.response.schema.json`** |
| Oneshot CLI（3 次 / 中位数） | 1,136.6 / **1,206.15** / 1,329.0 ms | 每次 CLI 均重付 659 ms Schema 税 + 430 ms 10× helper fork = **理论值 91×** |

**5.35 MiB Schema 膨胀根因**：`sync_response_schemas.py` 将 80 个子 action 响应 schema 分别全量内联且未去重 `$defs`，产生 **1,949 个 `$defs`（其中 927 个完全重复）**：仅 `error`（×80，786 KiB）、`logicValue`（×80，474 KiB）、`sessionRecord`（×80，466 KiB）三项就浪费 **1.73 MiB**，加上未裁剪孤立 `$defs` 与双份内联 `successSummary`/`successData`，把本可控制在 ~400 KiB 的 Schema 撑大 **13×**。

### 4.3 协议与流式 FSDB 扫描及大载荷吞吐基准

| 波形与协议 | FSDB 大小 / 事务数 | Session Open | UDS 冷扫描 | UDS 热命中 | UDS 大载荷返回 | CLI `--json` 大载荷 | CLI XOUT 大载荷 |
|---|---|---:|---:|---:|---:|---:|---:|
| **APB** (`apb_vip`) | 479 KB / 5,000 txns | 242.91 ms | **82.71 ms** | 15.20 ms | 10.31 ms (38 KB) | 139.36 ms (40 KB) | 137.37 ms (14 KB) |
| **AHB** (`ahb_vip`) | 109 KB / 5,000 txns | 263.38 ms | **108.85 ms** | 13.80 ms | 25.59 ms (80 KB) | 198.40 ms (82 KB) | 178.28 ms (30 KB) |
| **AXI** (`axi_multi_id`) | 5.62 MB / 6,464 txns | 350.61 ms | **6,115.08 ms** | 17.14 ms | **299.68 ms** (1.395 MB) | **1,080.23 ms** (971 KB) | **855.89 ms** (690 KB) |
| **Stream** (`stream_v1`) | 60 KB / 100 edges, 94 beats | 188.54 ms | **727.52 ms** (`ready_packet`) | 4.39 ms | **903.38 ms** (`ready_stream` 冷扫) | 813.86 ms (76 KB) | 735.83 ms (11 KB) |

**三大核心计算/传输瓶颈深度剖析**：

1. **AXI 5.62 MB 冷扫描 = 6,115.08 ms（是 5,000 事务 APB 82.71 ms 的 74×！）**：
   - **`decorate_result_widths` 灾难性查表**（`xdebug/src/waveform/axi/axi_analyzer.cpp:35-94`）：对每笔事务的 16 个信号字段**逐笔调用 `npi_fsdb_sig_by_name` 查询位宽**，并且对 `all`、`writes`、`reads` 重复执行 2 遍——6,464 笔事务触发 **~206,848 次重复的 NPI 信号名查找**（其实同一配置最多只有 16 个固定信号，分析前查一次缓存为 16 个 `int` 即可！）并每笔拷贝 16 条完整信号路径字符串。
   - **每时钟沿全量深拷贝 `std::map`**（`axi_transaction_tracker.cpp`）：`snapshot()` 在每个非复位时钟沿（本波形 301,351 个沿）都拷贝 2 个在途事务 `std::map`；`AxiAnalyzer::process_edge` 在空闲周期也拷贝 33 个信号字符串；结果归档时 `AxiResult::all` 又把 `writes`+`reads` 完整深拷贝一份。
2. **Stream 仅 60 KB（100 个时钟沿）冷扫描却要 727.5~903.4 ms（每时钟沿 7~9 ms！）**：
   - **`ClockExpressionSampleScanner::scan` 过度回调**（`xdebug/src/waveform/common/clock_sampling.cpp:454-508`）：即使时钟是普通单信号，也走通用表达式扫描路径，在**任意监控信号跳变**时都构造 3 个 `std::map<string,string>` 并重走 AST 求值器；
   - **`stream_analyzer.cpp` 冗余分配与无效预计算**：`vld=0` 的空闲周期仍分配 3 个 `std::map`；`base.packets` 在构建缓存时完整计算并保存，但 `StreamQueryView::materialize` **从不读取 `base.packets`**，而是每次查询重新从头跑一遍 Packet 状态机！
3. **大载荷返回开销（AXI `line_limit=200, include_data=true`）：UDS 299.7 ms vs CLI `--json` 1,080.2 ms（+780.6 ms！）**：
   - UDS 侧 1.395 MB 线上传输字节（相对 971 KB JSON 净载荷多出约 424 KB+ 的多余开销/未使用 `__xout` 副载荷），随后在 helper 中转 + `dump(2)` 格式化 + 前端 `PlainJson::parse(response.dump())` + 971 KB 全量响应 Schema 逐字段递归校验上额外吃掉 **780 ms**！

### 4.4 其余已识别高价值性能瓶颈（源码复核）

| 模块 | 位置 | 瓶颈描述 | 预期收益 |
|---|---|---|---|
| 协议统计索引浪费 | `apb_statistics.cpp` / `axi_statistics.cpp` | 调用 `ensure_address_index` / `ensure_id_index` 构建索引后，却仍全量线性扫描 `result->all` 未用索引 | 消除无用索引构建内存与 CPU |
| Trace 源码重复读盘 | `trace_source_path_formatter.cpp` | 在 `max_results` 截断**之前**就对每条 path/hop 重复打开并整文件读取 RTL 源码，XOUT 渲染时再读一遍 | 大设计 trace 延迟降 5×~20× |
| `trace.x_origin` 指数级回溯 | `trace_x_origin.cpp` | 缺少已访问 `(signal, tick)` 节点记忆化（菱形 DAG 指数爆炸）；每次 `read_point` 重建 `SignalValueReader`；`find_x_onset` 逐跳 seek 且无 deadline 检查 | 消除大网表卡死/超时 |
| 表达式重复解析与 3× 采样 | `signal_analysis.cpp` / `value_at.cpp` / `verify_conditions.cpp` | `window.verify`/`counter.statistics`/`EventAnalyzer` 每时钟周期重新解析表达式并构造 3 个 `std::map`；`value.at`/`verify.conditions` 仅用 `middle` 却读取 `before/middle/after` 3 次 | 采样循环提速 3×~5× |
| `OffsetCursor` 常量重寻 | `offset_cursor.cpp` | 缺 `at_eof_` 标记导致恒定信号每次 `advance` 重复向 FSDB seek | 恒定信号扫描提速 2×+ |
| File Transport NFS 磁盘风暴 | `server.cpp` (`file_transport_loop`) | 空闲轮询每秒触发约 **100 次 `fsync` + 50 次 `rename` + 800 次 `mkdir` + 100 次 `opendir`**，在共享 NFS 上极易拖慢集群 I/O | NFS IOPS 降 95%+ |
| 时间格式化重复查刻度 | `time_contract.cpp` (`format_time_auto`) | 每个时间戳最多调用 3 次 `npi_fsdb_time_scale_unit` + `strtod`，未按 FSDB 句柄缓存时间刻度 | 批量导出/查询 CPU 降 10%~20% |

---

## 五、分阶段整改建议与优先级路线图

### Phase 0：紧急正确性与安全止血（建议最先落地，改动小、收益立竿见影）

1. **修复 5 个 Core/Runtime P0**：
   - `dispatcher.cpp:1841` 限定 `action == "session.close" && id == "all"`（对 `session.doctor` 拒绝 `all` 或显式实现全量只读巡检）；
   - `runtime_schema_validator.cpp:114` 增加 `/proc/self/exe` 解析仓库/安装根目录兜底；
   - `action_log.cpp` + `stdio_loop.cpp` + `main.cpp` 将非法配置环境变量收敛为结构化 `INVALID_CONFIG`（补齐 `config_key`/`config_source`/`expected`/`next_actions` 四字段），严禁 `SIGABRT` 或伪装为 `INVALID_REQUEST`；
   - `main.cpp:251-305` 对 `log bundle --redact` 过滤或脱敏 `npi_startup.log` 中绝对路径；
   - `dispatcher.cpp:1551` 规范化去除 `target.daidir` 尾斜杠，并补全 `expr.normalize` 前置 `SESSION_MODE_MISMATCH` 检查。
2. **修复 7 个验证分析 P0（防误报/漏报）**：
   - `apb_analyzer.cpp:204`、`axi_analyzer.cpp:200` 统一大小写敏感校验（直接用 `expr_truth_value` 或拒绝 `x`/`X`/`z`/`Z`）；
   - `signal_inspect.cpp:762` 将 `end="max"` 钳位至真实 `fsdb_max_time`，`L229` 修复 `posedge+before` 边界含 `hi`；
   - `edge_index.h:150` 真正支持 `edge="dual"` 计数；`value_filter.cpp:115` 与 `hex_value.h:12` 补齐有效性与严格解析；
   - `stream_expr.cpp:178-199` 修复 SV 四态短路逻辑（`0 && x -> 0`、`1 || x -> 1`、`0 & x -> 0`、`1 | x -> 1`）；
   - `trace_engine.cpp:465-487` 让 `apply_options` 同步过滤 `dependency_edges_json`；`L611` 改为基于信号末段精确/词边界匹配而非全路径子串；
   - `trace_source_path_formatter.cpp:580` 源文件不可读时保留 `file`/`line`/`signal_path` 并附 `SOURCE_FILE_UNREADABLE` warning，绝不静默丢弃；
   - `axi_export.cpp:96` 真正放行无 `output.path` 的预览路径，`stream_export.cpp` 删除或实现 `file_format="xout"` 并统一 `packet_beats` 口径。

### Phase 1：架构解耦与数量级性能突破（预期常见查询提速 15×~80×；详见第六节已选定方案 2）

1. **前端剥离 `libNPI.so` 并直连 UDS/TCP/File Server**（见 6.1~6.2 节）：
   - `Makefile:333` 改用 `$(FRONTEND_LDFLAGS)`，从 `CORE_OBJS` 拆离 `src/core/npi/time_contract.cpp`（前端实测零调用；预期前端冷启动从 **63 ms 降至 <5 ms**）；
   - 前端 `EngineAdapter` 对已就绪活跃 `session_id` 的常规查询走**进程内直连 RPC 快路径**（UDS/TCP/File），`session.open`/`session.close`/无 `session_id` 的 ad-hoc 查询继续走 `xdebug-engine` 子进程，彻底消除每次查询 `fork+exec` 18 MiB helper 与 NFS `owners/` 目录爆炸（预期 `--stdio-loop`/LSF `value.at` 从 **43 ms 降至 ~2~3 ms**，10× `batch` 从 **441 ms 降至 ~15~20 ms**），同时对 `bsub -I`/`salloc` 无痛 LSF/Slurm 架构 100% 零改动兼容。
2. **消除 Schema 膨胀与热路径重复序列化**（见 6.3 节）：
   - 压缩去重 `batch.response.schema.json` 的 927 个重复 `$defs`（5.35 MiB -> **<500 KiB**，冷加载从 **659 ms 降至 <30 ms**）；
   - 统一 JSON 类型消除热路径 `PlainJson::parse(response.dump())`；
   - 仅在调用方需要 XOUT 时由 server 按需生成 `__xout`，IPC 传输改用紧凑 `dump()`（预期 AXI 大载荷 `--json` 从 **1,080 ms 降至 ~300 ms**）。
3. **AXI 与 Stream 扫描引擎重构**：
   - AXI：分析前一次性查询并缓存 16 个信号位宽与句柄，去除每沿 `std::map` 深拷贝与 `all` 重复拷贝（预期 5.6 MB AXI 冷扫描从 **6,115 ms 降至 <400 ms**，**15×+ 提速**）；
   - Stream：单信号时钟直走高速 `ClockSampleScanner`，`vld=0` 零分配，复用 `base.packets` 避免每次查询重跑状态机（预期 60 KB Stream 冷扫描从 **728~903 ms 降至 <30 ms**，**25×+ 提速**）；
   - 所有协议/stream action 将参数枚举校验提前到 `analyze_cached` 之前。

### Phase 2：AI 信息保真度与错误反馈体系升级

1. **修复 XOUT 失真与冗余**：
   - `batch` 混合结果 XOUT 保留所有成功子项数据；
   - `schema` action XOUT 递归展开嵌套 `object`/`oneOf`/`anyOf` 字段、展示 `target` 约束，并直接内联 1 条最小合法请求 JSON；
   - `emit_error` 完整渲染 `validation`、`manifest_*`、`current_estimated_bytes`/`hard_max_bytes`、`schema_path`，并去除 `issue_count`/`issues_truncated` 重复输出；
   - AXI XOUT 改走 `logic_value_xout` 压缩宽总线前导零，并精简无差异的 `clock_context` 冗余样板。
2. **修复 AI 错误引导准确性**：
   - `SESSION_MODE_MISMATCH` 的 `correct_example` 使用占位符 `"<compatible_session_id>"` 而非当前不兼容 ID；
   - 校验器 `oneOf` 优先匹配 `const`/`enum` 判别字段；`not` 约束按实际路径（`target.*` vs `args.*`）报错；收紧 `did_you_mean` 编辑距离阈值（如 `<= min(3, len/2)`）；截断 `error.received`（如上限 256 B）；
   - 对全仓手写 `correct_example` 增加单测门禁——**每条错误示例必须通过对应 action 的 request schema 校验**；
   - 修复 `CLOCK_NOT_FOUND` 顺序、`ANALYSIS_MEMORY_LIMIT_EXCEEDED` 待建估算字节与按协议定制建议。

### Phase 3：长期可维护性清理

1. 修复 `sync_runtime_request_schemas.py:1179` 的自引用遮蔽，使 `ADDITIONAL_ARG_SCHEMAS` 成为真正的单向真源；
2. 统一前后端唯一 Session 元数据存储层与唯一表达式求值器（淘汰 `event_analyzer.cpp` 私有解析器与 `event_expr.cpp` 死副本），清理 >1,200 行死代码与 `core/`/`api/`/`engine/` 循环引用；
3. 逐步将 137 个 `g_*` 全局状态收拢进 `SessionContext`，为只读查询并发或独立健康探针线程铺平道路，同时重构 `file_transport_loop` 退避轮询以消除 NFS 磁盘风暴。

---

## 六、专题设计：面向无痛 LSF/Slurm 后端的低延迟架构优化方案（已选定方案 2）

> 本节为“99.1% 框架开销（1.32 ms UDS vs 42.97 ms `--stdio-loop` vs 151.18 ms Oneshot CLI）”的定向设计方案，已确认选用**方案 2（完整低延迟包）**，当前仅记录设计规格与验收标准，待正式排期后实施。

### 6.1 为什么与无痛 LSF/Slurm 架构 100% 兼容

核对 `xverif_mcp/src/xverif_loop/sessions/launchers.py:301-433`、`xdebug/src/backend/engine_adapter.cpp:47-141`、`xdebug/src/engine/engine_query.cpp:775-1050` 与 `xdebug/src/engine/session/client.cpp:65-250`，现有 LSF/Slurm 架构的真实拓扑如下：

```mermaid
flowchart LR
    subgraph LOGIN["登录节点 (Login Host)"]
        MCP["MCP / xdebug_lsf / xdebug_slurm"]
    end

    subgraph COMPUTE["LSF / Slurm 计算节点 (Compute Node)"]
        LOOP["xdebug --stdio-loop --json<br/>(剥离 libNPI.so, 轻前端长驻)"]
        HELPER["xdebug-engine ai query -<br/>(仅用于 session.open/close/ad-hoc)"]
        SRV["xdebug-engine --server<br/>(独立后台进程, 持有 NPI/FSDB/Daidir)"]
    end

    MCP <-->|"bsub -I / salloc 交互式管道<br/>(无痛跨节点，零协议改动)"| LOOP
    LOOP -->|"【优化后快路径】常规 session 查询<br/>进程内直连 UDS/TCP/File (~1.5~3 ms)"| SRV
    LOOP -.->|"【仅低频生命周期】open / close / direct-resource<br/>继续走子进程，保留 NPI 崩溃隔离"| HELPER
    HELPER -.-> SRV
```

**核心结论**：
1. **无痛跨 LSF/Slurm 节点靠的是外层 `bsub -I` / `salloc` 托管长驻 `xdebug --stdio-loop --json`**，而不是计算节点内部每次查询都 `fork+exec` 短命的 `xdebug-engine ai query -`。
2. `xdebug --stdio-loop` 与 `xdebug-engine --server` **本来就运行在同一计算节点上**；且实测 `xdebug-engine ai query -` 在带 `session_id` 的常规查询路径中**零 NPI 函数调用**，仅读取 `state.json` 并通过纯 POSIX UDS/TCP/File 完成单行 JSON RPC 往返。
3. 优化后 `xdebug-engine --server` 依然是**独立进程**，NPI `SIGSEGV`/OOM 崩溃隔离能力 100% 保留；外层 `bsub -I`、`salloc`、`xverif_loop`、MCP 与 `xdebug_lsf`/`xdebug_slurm` **零协议改动、零代码改动**即可透明提速。
4. **对集群 NFS 的额外红利**：消除每查询 `fork+exec` helper 后，不再于每次查询都在 `$HOME/.xverif/xdebug/engine/sessions/<hash>/owners/` 下创建一次性 `<pid>-<nonce>/logs/` 目录（56 秒探针即产生 79 个碎片目录），在共享 NFS 集群上可显著降低元数据锁争用与真实查询尾延迟。
5. **面向未来形态的前向兼容**：由于前端自带纯 POSIX 的 UDS + TCP + File 客户端且不再链接 `libNPI.so`，未来若需“登录节点运行无 Verdi 环境轻前端，通过 TCP 或共享 NFS File Transport 直连远端 LSF 计算节点 `xdebug-engine --server`”，也天然打通。

#### 为什么不把 `--stdio-loop` 合并为“单进程内联 NPI”以彻底省掉 UDS？

曾评估过“在 `--stdio-loop` 模式下直接合并前后端、单进程内联调用 NPI 从而完全省掉 UDS 通信”的思路，结论是**不建议采用**，核心权衡如下：

| 维度 | 方案 2（保留前后端 + 进程内直连 UDS，去 `fork+exec` helper） | 单进程 `stdio-loop` 内联 NPI 省 UDS |
|---|---|---|
| `--stdio-loop` / LSF 热态延迟 | **~1.5 ~ 2.5 ms**（已消除 95%+ 的 41.6 ms helper 开销） | ~1.3 ~ 2.0 ms（本机 UDS 仅占 ~0.1~0.2 ms，边际收益可忽略） |
| 架构统一性 | **统一一套机制**（Oneshot CLI / stdio-loop / LSF / Slurm / MCP 共用） | **裂变为两套机制**（Oneshot CLI 仍需双进程 UDS + `state.json`，stdio-loop 另起单进程生命周期） |
| NPI `stdout` 污染与崩溃隔离 | **完整保留**：NPI/FSDB 库偶发向 `stdout` 吐非结构化告警或 `SIGSEGV` 被关在 `xdebug-engine --server` 子进程内（日志重定向到 `npi_startup.log`），绝不破坏 `bsub -I` 严格 JSONL 协议帧 | **丧失隔离**：NPI 崩溃直接导致 `stdio-loop` 断管退出，杂项输出会破坏 JSONL 帧解析 |
| `limits.timeout_ms` 卡死兜底 | **可控收敛**：NPI C 调用不可取消，双进程下前端 `poll()` 超时可直接终止卡死的 engine 进程并返回结构化 `ENGINE_TIMEOUT` | **无法自救**：大波形扫描卡在 NPI C 栈时整个 `stdio-loop` 阻塞，只能等外层强杀整条 `bsub -I` 作业 |
| 前端解耦 `libNPI.so` 与多 Session | **彻底摆脱 `libNPI.so`**；单条无状态 loop 天然支持多 session 查询、`batch` 跨波形对比 | 前端被迫重新链接 `libNPI.so`；受 Synopsys NPI 全局单例及 137 个 `g_*` 全局状态限制，单 loop 绑死单 session |
| `xverif_loop` 既有契约复用 | **零改动**复用现有 `ownership_token`、dead-loop native admin 清理与 `retire_unreachable` 状态机 | 需重写或并行维护一套单进程清理/恢复状态机 |

因此，保留「轻前端 + 独立 `xdebug-engine --server` + UDS/TCP/File」这一套统一机制，仅消除多余的 helper `fork+exec`（方案 2），是以最小维护复杂度换取 95%+ 性能红利的工程最优解。

### 6.2 方案 2 完整改造清单（5 项核心子任务）

#### 任务 1：前端剥离 `libNPI.so` / `libnpiL1.so`
- **现状证据**：`xdebug/Makefile:26-27` 已注释 `# Frontend does not need NPI` 并定义 `FRONTEND_LDFLAGS = -pthread`，但 `Makefile:333` 错用 `$(LDFLAGS)`；通过 `nm -u` 与全仓 grep 确认，`CORE_SRCS` 中的 `src/core/npi/time_contract.cpp` 是唯一引用 NPI 符号（3 个 `npi_fsdb_*`）的文件，且**前端 `APP_SRCS` 与 `CORE_SRCS` 其他文件零调用 `time_contract.cpp`**。
- **改造点**：
  1. 将 `src/core/npi/time_contract.cpp` 从 `CORE_SRCS` 移至 `ENGINE_SRCS`（及实际依赖它的少数 C++ unit test 目标）；
  2. `xdebug/Makefile:332-333` 链接 `$(EXE)` 改为 `$(FRONTEND_LDFLAGS)`；
  3. 验收 `ldd xdebug/xdebug` 不再出现 `libNPI.so`、`libnpiL1.so` 或任何 Verdi 动态库，且可在清空 `LD_LIBRARY_PATH` 的环境下正常运行 `actions`/`schema`/`session.list`。

#### 任务 2：`EngineAdapter` 增加常规 Session 查询的进程内直连 RPC 快路径
- **路由分流策略**：
  - **走进程内直连快路径**（纯 POSIX、零 NPI、零 `fork+exec`）：
    - 请求具备明确 `routing.session_id`；
    - action 不属于 `session.open`、`session.close`、`session.doctor`、`server.*` 及本地零资源 action；
    - 即涵盖全部高频调试查询（`value.at`、`signal.*`、`verify.*`、`window.*`、`axi/apb/ahb.*`、`stream.*`、`scope.*`、`trace.*`、`cursor.*`、`list.*`、`event.*` 与 `batch` 子项）。
  - **继续走 `xdebug-engine ai query -` 子进程**：
    - `session.open`（启动独立后台 `xdebug-engine --server` 加载 NPI/FSDB/Daidir）；
    - `session.close` / `session.doctor`（会话生命周期管理）；
    - 无 `session_id` 的一次性 `direct-resource`（`target.fsdb`/`target.daidir`）查询。
- **代码复用与抽离**：
  - 将 `xdebug/src/engine/session/{session_registry,session_transport,json_line_reader,client}.cpp` 中纯 POSIX 的会话定位、generation 校验、UDS/TCP socket 通信、File Transport 读写与响应解包逻辑抽离为前端/引擎共享的 `core/session/session_rpc_client` 组件（零 NPI 依赖）；
  - 复用 `xdebug_core::TransportDeadline` 与 `poll()` 严格实施 `limits.timeout_ms`。
- **必须守住的 4 条契约红线**：
  1. **超时 containment 一致性**：直连 socket/file 触发 `transport_timeout` 时，执行与现有 `client.cpp:148-169,250-300` 等价的 `terminate_on_timeout` 清理与 `ENGINE_TIMEOUT` 证据字段（`cancel_state`、`session_state`、`cleanup_succeeded`、`termination_confirmed`），或仅在超时异常分支调用子进程执行清理，确保 `xdebug.session` 超时门禁测试 100% 语义一致；
  2. **FSDB 身份门禁不变**：`RESOURCE_CHANGED` 仍由 `xdebug-engine --server` 在进入旧 handle 前强校验并返回，快路径原样透传错误对象；
  3. **响应封包一致性**：完整保留 `engine_query.cpp:1032-1048` 的 `session` 填充、`__xout` 提取、`warnings` 提升与 `scalar_summary` 逻辑；
  4. **可观测性收敛**：直连查询复用前端当前 `owner` 的 `transport.ndjson` 写入 `send_request.*` 事件，避免每次查询新建 `owners/<pid>-<nonce>/` 目录；同时修复 `engine_adapter.cpp:163` 使子进程路径的 `engine.completed` 事件恢复可达。

#### 任务 3：压缩去重 5.35 MiB `batch.response.schema.json`
- **现状证据**：`batch.response.schema.json` 体积 5.35 MiB，含 1,949 个 `$defs`（其中 **927 个为精确重复定义**：`error`×80、`logicValue`×80、`sessionRecord`×80 三项即占 1.73 MiB），导致 `--stdio-loop` 首次冷加载多耗 **659 ms**、每次 Oneshot CLI `batch` 均重付 659 ms。
- **改造点**：
  1. 在 `xdebug/tools/sync_response_schemas.py` 合成 `batch.response.schema.json`（及其他含多分支的响应 schema）时，对 `$defs` 按规范化内容哈希做共享提升与引用改写；
  2. 裁剪合成后不可达的孤立 `$defs`，并消除 `successSummary`/`successData` 双份重复内联；
  3. 同步运行全部 8 项静态 Schema 门禁与 `audit_runtime_schema_compatibility.py`，确保嵌入式 Draft-7 校验器行为 100% 等价，目标将 `batch.response.schema.json` 压至 **<500 KiB**。

#### 任务 4：按需生成 `__xout` 与紧凑 IPC 线传输
- **现状证据**：`xdebug/src/waveform/server/server.cpp:787` 对所有请求（包括 `--json` 及 MCP JSON 模式）无条件调用 `render_xout` 并随 UDS 传回 `__xout` 副载荷（AXI 200 笔大载荷多传 ~690 KB 且内部拷贝 `data` 4 次）；同时 `engine_query.cpp:1106` 与 `file_exchange.cpp` 使用 `dump(2)` 缩进序列化。
- **改造点**：
  1. 在内部请求信封（`internal_request_contract`）增加显式布尔标志（如 `output.include_xout` 或 `routing.render_xout`，默认按前端请求输出格式决定：`--json` / `output_format="json"` 为 `false`，默认 XOUT / `envelope` 为 `true`）；
  2. `server.cpp:787` 仅在需要 XOUT 时调用 `render_xout` 生成 `__xout`；
  3. 引擎/前端内部 IPC（stdout pipe、UDS、TCP、File Transport 请求体）统一采用紧凑 `dump()` 取代 `dump(2)`，同步解决 `file_exchange.cpp` 35~64 MiB 请求因缩进膨胀被误拒的问题。

#### 任务 5：统一热路径 JSON 类型，消除 `PlainJson::parse(response.dump())`
- **现状证据**：全仓混用 `nlohmann::ordered_json` 与 `nlohmann::json`，导致响应 Schema 校验与内部转发路径上存在 **13 处** 全量 `dump()` 成字符串再 `parse()` 还原的开销（在 AXI 971 KB 大载荷响应下尤为显著）。
- **改造点**：
  1. 梳理 `RuntimeSchemaValidator` 与 `nlohmann::json_schema::json_validator` 的输入转换路径，用**递归 AST 原地转换函数**（或统一内部 JSON 模板适配器）取代 `PlainJson::parse(doc.dump())` 字符串往返；
  2. 消除 `engine_query.cpp:874,1032` 在直连快路径上的双重 `dump+parse` 转换。

### 6.3 量化验收目标与回归验证矩阵

| 基准项（对照第 4 节实测基线） | 当前基线 | 方案 2 目标值 | 预期提速 |
|---|---:|---:|---:|
| 前端纯本地 `actions`（Oneshot CLI） | 63.34 ms | **< 8 ms** | **~8×** |
| `value.at` `--stdio-loop`（热态 / LSF 计算节点内） | 42.97 ms | **~2.0~3.5 ms** | **12×~20×** |
| `value.at` Oneshot CLI（`--json` / XOUT） | 151.18 ms | **< 25 ms** | **6×~8×** |
| `batch` 10× `value.at`（`--stdio-loop` 首次冷态） | 1,100.16 ms | **< 80 ms** | **~14×** |
| `batch` 10× `value.at`（`--stdio-loop` 热态） | 441.0 ms | **< 25 ms** | **~18×** |
| `batch` 10× `value.at`（Oneshot CLI 中位数） | 1,206.15 ms | **< 90 ms** | **~13×** |
| AXI 大载荷（200 txns, `include_data=true`, CLI `--json`） | 1,080.23 ms | **< 350 ms** | **~3×** |
| 56 秒连续查询产生的 `owners/` 子目录数 | 79 个 | **≤ 会话数（仅 open/close）** | **下降 >90%** |

**必跑验证门禁（实施时按 `AGENTS.md` 执行）**：
1. 静态 Schema 全部 6 项检查（`sync_runtime_request_schemas --check`、`sync_response_schemas --check`、`sync_action_schema_hints --check`、`audit_runtime_schema_compatibility`、`validate_schema`、`validate_examples`）；
2. `ldd xdebug/xdebug` 无 NPI 依赖检查 + 无 `LD_LIBRARY_PATH` 环境下本地命令烟测；
3. 沙箱外主机门禁：`XVERIF_TEST_EXECUTION_ENV=host pytest --xverif-gate regression --xverif-suite xdebug.session`、`xdebug.contract`、`xdebug.mcp_direct`、`xverif_mcp.process` 及 LSF/Slurm 相关测试（`test_native_lsf_cli.py`、`test_stdio_loop_session_lifecycle.py`、`test_slurm_backend.py`）；
4. 复用本轮基准脚本复测 UDS / `--stdio-loop` / Oneshot / `batch` / 大载荷延迟与内存对比。

---

## 7. 整改落地汇总、全量回归与前后性能对比

按评审结论与选定的**方案 2（轻量化无 NPI 前端 + 进程内 UDS/TCP/File RPC 快路径）**，本轮整改分 7 个功能批次及 1 次全仓门禁收口逐步落地并完成全量回归验收。

### 7.1 分批提交清单与覆盖范围

| 批次 | Commit | 主题与主要落地项 | 批前验证 |
|---|---|---|---|
| 基线 | `d37449a7` | 交付本全面审查报告，建立整改前性能基准 | 文档检查 + 基准采集 |
| 第 1 批 | `73a15b7f` | **Core/Session/Runtime/CLI 缺陷（C-P0-1..5, C-P1-1..8）**：限定 `session.doctor` 不误关 `all`、`/proc/self/exe` 兜底 schema 路径、非法日志 env 优雅报错、`log bundle --redact` 脱敏、`INVALID_CONFIG` 完整错误字段、`--help` 与 stdin 上限、`ProcessRunner` 超时排空、`wait_for_server` 单调墙钟与 `SIGTERM`、TCP `auth_token` 脱敏、`flock` `EINTR` 重试、`direct_*` 清理与 ODR 去重 | 关联回归 310/310 通过 |
| 第 2 批 | `77f5373f` | **方案 2 低延迟架构**：`xdebug/xdebug` 彻底剥离 `libNPI.so`/`libnpiL1.so`（3 → 0 依赖）、`EngineAdapter` 热态 `target.session_id` 进程内 UDS/TCP/File RPC 快路径（保留前后端分离与 LSF/Slurm 无缝兼容）、`routing.output_format="json"` 按需跳过 `__xout`、`json_convert.h` 原地 AST 转换取代 `dump+parse`、紧凑 IPC JSON、`batch.response.schema.json` `$defs` 共享去重（5.48 MB → 2.06 MB） | 6 项 schema 校验 + 关联回归 573/573 通过 |
| 第 3 批 | `87b0771d` | **Waveform/Signal/Event/Cursor/Time 缺陷与提速（W-P0-1..6, W-P1）**：`signal.anomaly.inspect` 钳位 `fsdb_max_time`、`signal.sampled_pulse.inspect` 修复单周期同步脉冲、`offset(dual)` 沿索引、`value_filter` Mask 语义、`ClockSampleScanner` off-by-one、`ClockPointSampler`、`EventAnalyzer` 统一接入 `common/expression.h`、`ai_window_verify`、含连字符 cursor 与 `time_contract.cpp` TLS timescale 缓存 | 关联回归 288/288 通过 |
| 第 4 批 | `5c225a08` | **Protocol/Stream/Cache 缺陷与热路径提速（P-P0-1..5, P-P1-1..6）**：修复 AXI/APB/AHB/Stream 协议与缓存边界缺陷；AXI 引入 `AxiWidthCache` 与 COW `shared_ptr` outstanding map；Stream 改走 `ClockSampleScanner` 单次扫描与零 map `build_base`；scanner 复用单 `ClockSample` 增量更新；`SignalValueReader` 改 `unordered_map`；`AnalysisRepository` `mtime_nsec` 精确身份与估算；`file_transport_loop` 空闲退避 | 6 项 schema 校验 + 回归 347/347 + VIP nightly 3/3 + 5 项复现通过 |
| 第 5 批 | `e619c050` | **Design/Combined Trace 缺陷与源码读取提速（D-P0-1..5, D-P1-1..3）**：`trace_engine` 过滤与末段词边界跳过、位选/SV 变量；`trace_x_origin` 修复 `at_fsdb_start`、`ReadMode::Before`、动态索引优先级、`max_chains` 前缀归因、`XTraceContext` 缓存与 deadline checkpoint；`active_trace` `force` 优先级、跨 FF 非阻塞同沿回退与 `max_trace_signals`；`trace_source_path_formatter` 不可读文件保留与 `SourceFileCache`；`control_dep` RAII 与循环/generate 支持；`expr.normalize` 缺失信号报错与 AST 解析修复 | 6 项 schema 校验 + 关联回归 279/279 + 4 项复现通过 |
| 第 6 批 | `a6cefe30` | **XOUT 信息保真与 AI 报错准确度（X1..X9）**：`batch` 混合成功/失败同时渲染 `result_i_` 与 `error_i_`；`schema` XOUT 展示 `target`、递归展开子属性并内联 `example_request`；`signal.statistics`/`counter.statistics` 两阶段渲染避免标量串入 `sampling.effective` 并输出 `warnings`/`suggested_next_actions`；`stream.query` 修复 `beat_fields_preview`；`axi.query` 压缩宽 hex 前导零（XOUT 缩至 Compact JSON 的 0.71×）并补齐 `security` 等属性；`CLOCK_NOT_FOUND` 优先于 `SIGNAL_NOT_FOUND`；`oneOf` discriminator 匹配、收紧 `did_you_mean`、截断 `error.received`、修复非法手写 `correct_example` 并新增全量 action 示例自校验单测 | 关联回归 288/288 + 9 项专项复现全通过 |
| 第 7 批 | `00e48f04` | **可维护性清理与工具链治理**：删除未调用的 `event_handlers.cpp`、`design_postprocess.{h,cpp}`、`trace_bfs_engine.{h,cpp}` 及 `runtime_schema_validator.cpp` 遗留未使用函数（净删减 1,210 行，清零 `-Wunused-function` 告警）；修复 `sync_runtime_request_schemas.py` 中 `ADDITIONAL_ARG_SCHEMAS` 自遮蔽隐患（0 基线漂移）；同步更新 `doc/agents/xdebug/{architecture,protocols,log}.md` | 6 项 schema 校验 + 0 告警编译 + 关联回归 330/330 通过 |
| 收口 | `0421db87` | **全仓 `fast` 门禁收口**：恢复 `clk`/`clock_edge`/`posedge`/`sampling` 旧采样别名 `did_you_mean` 映射；修正 `run_active_driver_fixture.py` 中 `if_sink_observed_q_30ns` 沿用旧版跨 FF 错拍的断言（`30ns` `8'ha5` -> line 21，并新增 `40ns` `8'h5a` -> line 23）；脱敏报告中的临时路径字面量 | 全仓 `fast` 门禁 1,417/1,417 通过 |

### 7.2 最终全量回归验收

全部整改落地后，在宿主机（`XVERIF_TEST_EXECUTION_ENV=host`）串行完成以下全仓验证，**零失败、零跳过**：

1. **静态 Schema 全链路检查**：6/6 全部通过（311 个 schema 文件、249 个样例、8 个非法请求反例、Draft-7 兼容性审计，0 基线漂移）；
2. **前置环境与 differential fixture 重建**：`pytest --xverif-prepare xdebug.stream_differential_tool` 重建发布成功，`tools/check_test_environment.py --gate regression` 全部前置项 `OK`；
3. **全仓 `fast` 门禁**：`1,417 passed in 169.05s`（含 `xdebug`、`xcov`、`xbit`、`xentry`、`xloc`、`xsva`、`xverif_mcp`、`skills`、`testinfra`）；
4. **全仓 `regression` 门禁**：`2,100 passed in 449.07s`（含真实 NPI/FSDB/daidir、session 生命周期、stream differential 矩阵、MCP direct/fake-LSF/fake-Slurm、SDK-free LSF/Slurm CLI、C++ 单元测试与全量契约套件）。

### 7.3 整改前后性能基线对比（同一基准脚本、同宿主机实测）

| 指标 | 基线（整改前） | 最终实测（整改后） | 变化 / 提速 |
|---|---:|---:|---:|
| 前端 `ldd` NPI 动态库依赖数（`frontend_npi_deps_count`） | 3 | **0** | **-3（彻底剥离）** |
| `batch.response.schema.json` 体积 | 5,479,611 B | **2,061,771 B** | **-62.4%** |
| 51 次 loop 查询生成的 `owners/` 目录数 | 52 | **1** | **-98.1%** |
| 纯本地 `actions` Oneshot CLI（`cli_local_actions_ms`） | 56.97 ms | **29.20 ms** | **1.95× 提速** |
| `value.at` `--stdio-loop` 冷态 | 115.86 ms | **76.81 ms** | **1.51× 提速** |
| `value.at` `--stdio-loop` 热态 | 48.37 ms | **8.52 ms** | **5.68× 提速** |
| `batch` 10× `--stdio-loop` 冷态 | 1,087.11 ms | **317.10 ms** | **3.43× 提速** |
| `batch` 10× `--stdio-loop` 热态 | 478.25 ms | **81.92 ms** | **5.84× 提速** |
| `value.at` Oneshot CLI（`--json` / XOUT） | 147.81 / 147.01 ms | **84.72 / 84.49 ms** | **1.74× 提速** |
| `batch` 10× Oneshot CLI（`--json`） | 1,170.30 ms | **386.20 ms** | **3.03× 提速** |
| `signal.statistics` | 114.95 ms | **47.25 ms** | **2.43× 提速** |
| `trace.driver` | 115.10 ms | **48.45 ms** | **2.38× 提速** |
| `trace.x_origin` | 139.30 ms | **65.51 ms** | **2.13× 提速** |
| AXI 冷扫描（UDS，`axi_cold_scan_uds_ms`） | 6,155.41 ms | **2,005.15 ms** | **3.07× 提速** |
| AXI 热命中（UDS，`axi_warm_hit_uds_ms`） | 5.98 ms | **4.46 ms** | **1.34× 提速** |
| AXI 200 txns 大载荷 CLI `--json` | 1,142.96 ms | **453.92 ms** | **2.52× 提速** |
| APB 冷扫描 / 热命中（UDS） | 85.37 / 1.82 ms | **37.64 / 0.94 ms** | **2.27× / 1.94× 提速** |
| AHB 冷扫描 / 热命中（UDS） | 110.01 / 2.48 ms | **101.87 / 2.69 ms** | **持平（无退化）** |
| Stream 冷扫描 / 热命中（UDS） | 725.38 / 3.60 ms | **193.12 / 2.93 ms** | **3.76× / 1.23× 提速** |
| `axi.query`（5 txns）XOUT vs Compact JSON 体积 | XOUT 1.07×（大于 JSON） | **5,184 B vs 7,260 B（0.71×）** | **首次显著小于 Compact JSON** |

> 注：所有查询、扫描、批处理与协议分析指标均达到持平或显著提速，无功能或查询/扫描性能退化；单次 `session.open` 冷启动时间受宿主机 EDA license 签出与 FSDB 首开 I/O 波动影响（整体 136~241 ms，与基线 165~239 ms 处于同一区间）。


