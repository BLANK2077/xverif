# xverif 1.0.14

发布日期：2026-12-27

## 主题

面向 AI Agent 芯片验证场景的全仓 JSON/XOUT/Schema 输出瘦身与高信噪比重构，以及覆盖全部 110 个公开 Action（80 `xdebug` + 30 `xcov`）与 `xverif_mcp` 的全量实机 100% 不抽样三轮根因审计与 P0/P1 清零：在不牺牲任何调试事实、不回退性能的前提下大幅降低 AI Token 与线缆开销，统一错误恢复合同，并同步全仓 Skill、README 与增量并行构建体系。

## 体积与延迟优化实测（1.0.13 vs 1.0.14，同宿主机基准实测）

| 场景 / 载体 | 字节体积变化（相对 1.0.13） | 延迟变化（相对 1.0.13） |
| :--- | ---: | ---: |
| `stream.query` (`transfer_window` JSON / XOUT) | **-72.6% / -40.5%** | **-89.0% / -88.9%** |
| `stream.query` (`packet_window` JSON / XOUT) | **-65.2% / -20.4%** | **-92.1% / -92.4%** |
| `batch` 10× `value.at` (JSON / XOUT) | **-72.0% / -58.3%** | **-33.4%** |
| `value.at` 多时间点查询 (JSON) | **-47.5%** | **-68.3%**（28.9 → 9.2 ms） |
| `signal.changes` (JSON) | **-62.3%** | **-57.0%**（12.0 → 5.2 ms） |
| `axi.config.load` (JSON / XOUT) | **-60.6% / -49.9%** | **-65.6% / -56.2%** |
| `axi.query` 200 txns 大载荷 (JSON / XOUT) | **-6.8% / -14.1%** | **-28.1% / -9.2%** |
| `actions` 目录 / MCP `debug_list_actions` | **-51.0% / -65.2%** | — |
| `scope.roots` / `signal.statistics` / `trace.x_origin` (JSON) | **-61.8% / -63.2% / -34.6%** | — |
| MCP `stream.query` 响应线缆体积 | **-58.0%**（645 KB → 271 KB） | — |
| MCP `xcov` `code_coverage` 响应线缆体积 | **-60.6%**（42.8 KB → 16.9 KB） | — |
| `xcov` `export.code_coverage` IPC 载荷 | **-83.0%** | — |
| `xcov` `assert.summary` (JSON / XOUT) | **-45.2% / -72.8%** | **-32.1% / -30.5%** |

## 主要变更

### 1. 全仓 JSON / XOUT / Schema 瘦身与协议语义统一（批次 1–6）

- **紧凑序列化与单路 IPC**：`xverif_mcp` 为 dict 返回值注入紧凑 JSON 序列化；`xcov` `--stdio-loop` 启用单路 `payload_format`（`xout`/`json`/`envelope`）；统一 `@xdebug.<action>.v1` / `@xcov.<action>.v1` 与 `@*.error.v1` 帧头。
- **逻辑值标量化与异常稀疏化**：已知且位宽可靠的 `LogicValue` 直接序列化为定宽 SV 字面量（如 `8'h22`），含 X/Z、位宽不可靠、不透明聚合或非法值保留完整诊断对象；`scan_complete`/`analysis_complete`/`response_truncated`/`truncation_scopes` 仅在异常或截断时输出；扁平化 `clock_sampling` 与错误顶层字段并清理各动作常量样板文案。
- **跨协议字段统一与高行数瘦身**：APB/AHB/AXI 全系列统一 `direction: "read"|"write"`（退役 `is_write` 与 `type: WR|RD`），稀疏化每行常值/false 字段；`xcov` 精简 `assert.summary`/`scope.*` 行列，`export.code_coverage` 升级为 `xcov.code_coverage.<metric>.v2` 单一分组表示并消除 `gaps` 与 `*_groups` 双存。
- **Schema 瘦身与静态守卫**：修复 `xdebug` 80 处 `begin`/`end` 描述误抄、裁剪全部死 `$defs` 并压缩 `batch` 默认投影；`xcov` 拆分共享 `internal/error.response.schema.json`；加固 `audit_json_responses.py`、`audit_agent_schema_quality.py` 与 `xcov` schema 体积预算门禁。

### 2. 全量 110 Action 实机 100% 不抽样审计与三轮根因 P0/P1 清零

历经 Round 0 → Round 1（430 文件）→ Round 2（447 文件）→ Round 3 终轮收尾，从架构根因层清零全部暴露出的 P0 与 P1 缺陷：

- **`xcov`（C++ UCAPI 与 Python URG 双端一致）**：
  - 修复新会话直接调用 `export.code_coverage` 导致 `navigation.{json,xout}` 指标为空的 P0 缺陷（按需水合 `ensure_code_and_assert_metrics`）。
  - 修复 `exclude.instance.remove` 在会话共存 CSV toggle 排除时触发 `EXCLUSION_REAPPLY_FAILED` 的 P0 缺陷。
  - 通过 UCAPI `kCrossObj` 的 `kObjects` 解码每条 branch arm 的真实 `decision_values` 与 `branch_condition`，彻底消除单行 `ternary`/`if` 多分支方向歧义；`fsm` 区分 `npiCovStateBin`/`npiCovTransBin` 并给出 `state_gap_count`/`transition_gap_count`；`toggle` 双边合并累加 `coverable`、清理 `name`/`full_name` 并区分 `port`/`signal`。
  - `exclude.csv.apply` 基于真实解析节点生成与 `export` 逐字节一致的 canonical `coverage_ref` 并注册 locator/toggle_ref，实现 `exclude.remove` 完整闭环；`exclude.functional.*`/`instance.*` 输出完整 `container:` 标识；`exclude.csv.compile` 按 EL 类别精确上报 `record_count`；`functional.xout` 对齐 6 列定宽表格。
  - C++ `protocol.cpp` 改用 `value.dump()` 最短浮点往返序列化并建立语义列序优先级；C++ 与 Python URG 双端统一补齐 `UNKNOWN_ACTION`、`SCOPE_NOT_FOUND`、`SESSION_NOT_FOUND` 与 `OUTPUT_PATH_UNSAFE` 的 `invalid_arg`/`received`/`expected`/`next_actions`/`correct_example` 恢复字段。

- **`xdebug`（核心解析、XOUT 渲染内核与协议导出）**：
  - 修复 APB/AHB 写文件导出访问稀疏省略键触发 `SIGABRT`、`window.verify` 0-edge 崩溃、`is_value_object()` 误折叠 `verify.conditions` 行对象，以及 `find_top_level_op` 倒序扫描漏计右括号导致深层嵌套括号表达式 AST 损毁（`expr.normalize`）等 P0 缺陷。
  - `compact_hex_body` 严格遵循 IEEE 1800 四态左扩展语义，保护混合 0/X/Z 字面量前导零；`xout_renderer` 统一结构化渲染 `advisories`；`render_tabular_xout` 两遍隔离顶层标量并复用标准尾部段；动态键映射（如 `event.export` 分组表）采用 2 列表格避免键名破坏。
  - APB/AHB/AXI TSV 导出器改为配置驱动动态补齐 sideband/安全列；AXI `meta.json` 按真实 `id_width`/`burst_width` 输出定宽 SV hex，并基于 `canonical.outstanding_samples`（含 `begin` 处 carry-in）计算真实窗口 `[begin, end]` 内的 outstanding 峰值。
  - `stream.query` 在非 summary 模式下保留非零 `partial_packet_count` 并在 summary 模式下补齐 7 个核心时序/握手字段；`trace.active_driver_chain` 优先读取 `before/after.value_time` 恢复 `before_time` 列；`value.at` 补齐非 clamp `origin_time`、未命中时钟沿 `clock_context` note、`xbit_hints` 与 `missing_dependencies`；`schema` XOUT 保留 `oneOf` 的 `required`/discriminator/description，展开 `entries[]`/`samples[].values[]`/`clock_context` 并消除空壳与重复分支；修复截断态 `finding_count` 有符号整数判定问题。

- **`xverif_mcp`（MCP 适配与错误边界）**：
  - `_parse_native_error_xout` 支持解析 `validation_issues:` 前置 `issue_count`/`issues_truncated` 元数据，并按 `received_type` 通过 `strict_json_loads` 还原非字符串 `received` 的真实 JSON 类型。
  - `xverif_cov_query` 与 `xverif_debug_query` 在 wrapper 层拦截未知 action 并返回包含 `invalid_arg`/`received`/`did_you_mean`/`next_actions`/`correct_example` 的标准 MCP 错误（零原生 CLI 泄露）；`INVALID_RESOURCE_VARIANT` 补齐恢复指引；one-shot XOUT 错误统一解包为干净错误 JSON、翻译 `correct_example` 为 MCP 工具调用并去重 `error.action`；修复无状态 `xcov` 查询误传 `target.session_id` 问题。

### 3. 测试基建、Skill 与文档同步

- **增量并行构建**：将 `xdebug.stream_differential` 从 ~10 分钟单核全量冷编迁出，改为复用主 `build/` 公共目标文件的增量并行构建（~15s 冷编 / ~1s 增量）。
- **全仓文档同步**：同步更新全部 `skills/*`、双语 `README.md` / `README.zh-CN.md`、`xdebug` / `xcov` / `xverif_mcp` 文档与 `doc/agents/xdebug/*` 说明书。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、`xloc`、`mcp_ssh` 以及 `xdebug` tool version 共 13 处版本号统一升级至 `1.0.14`。

## 验证

- 前置提交 `b80cc1f9` 已于宿主机（`XVERIF_TEST_EXECUTION_ENV=host`）完成：
  - 全仓 `regression` 门禁（56 套套件）：**2,115 passed, 0 failed**（3 个 fixture 条件跳过）。
  - 静态与 Schema 一致性检查：`xdebug` 全部 7 项 schema/internal/hints/Draft-7/example 校验与 `xcov/tools/export_schemas.py --check`（64 files）全通过。
  - Nightly 关键实机套件：5 套协议 VIP（`apb`/`ahb`/`apb_xamba`/`axi`/`axi_xamba`）、`xdebug.native_xout_all`（`XDEBUG_XOUT_PHASE=final`）、`xcov.mcp_integration`、`xverif_mcp.real_fullchain` 全绿。
- 本次发布提交仅升级版本号与发布说明（按用户指令不再重复回归）。
