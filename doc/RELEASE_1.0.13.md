# xverif 1.0.13

发布日期：2026-12-27

## 主题

面向芯片验证 AI Agent 与 LSF/Slurm 远端场景的 `xdebug` 低延迟架构重构（方案 2）、全模块缺陷清零与 XOUT/报错准确度升级：彻底剥离前端 `libNPI.so` 依赖并引入进程内 UDS/TCP/File RPC 快路径（完整保留前后端分离与无痛 LSF/Slurm 后端兼容），优化 AXI/APB/Stream 扫描与设计/联合追踪热路径，全面修复全面代码审查中确认的 Core/Session、Waveform、Protocol/Stream、Design/Combined Trace 及 XOUT/AI 报错缺陷。

## 性能提升实测（1.0.12 vs 1.0.13，同宿主机基准实测）

| 操作场景 | 1.0.12（优化前） | 1.0.13（优化后） | 提升幅度 / 变化 |
| :--- | ---: | ---: | ---: |
| `batch` 10× `--stdio-loop`（热态） | 478.25 ms | **81.92 ms** | **5.84× 提速** |
| `value.at` `--stdio-loop`（热态） | 48.37 ms | **8.52 ms** | **5.68× 提速** |
| Stream 冷扫描（UDS，`stream_cold_scan_uds_ms`） | 725.38 ms | **193.12 ms** | **3.76× 提速** |
| `batch` 10× `--stdio-loop`（冷态） | 1,087.11 ms | **317.10 ms** | **3.43× 提速** |
| AXI 冷扫描（UDS，`axi_cold_scan_uds_ms`） | 6,155.41 ms | **2,005.15 ms** | **3.07× 提速** |
| `batch` 10× Oneshot CLI（`--json`） | 1,170.30 ms | **386.20 ms** | **3.03× 提速** |
| AXI 200 txns 大载荷 Oneshot CLI（`--json`） | 1,142.96 ms | **453.92 ms** | **2.52× 提速** |
| `signal.statistics` | 114.95 ms | **47.25 ms** | **2.43× 提速** |
| `trace.driver` | 115.10 ms | **48.45 ms** | **2.38× 提速** |
| APB 冷扫描（UDS） | 85.37 ms | **37.64 ms** | **2.27× 提速** |
| `trace.x_origin` | 139.30 ms | **65.51 ms** | **2.13× 提速** |
| 纯本地 `actions` Oneshot CLI | 56.97 ms | **29.20 ms** | **1.95× 提速** |
| APB 热命中（UDS） | 1.82 ms | **0.94 ms** | **1.94× 提速** |
| `value.at` Oneshot CLI（`--json` / XOUT） | 147.81 / 147.01 ms | **84.72 / 84.49 ms** | **1.74× 提速** |
| `value.at` `--stdio-loop`（冷态） | 115.86 ms | **76.81 ms** | **1.51× 提速** |
| AXI 热命中（UDS） | 5.98 ms | **4.46 ms** | **1.34× 提速** |
| Stream 热命中（UDS） | 3.60 ms | **2.93 ms** | **1.23× 提速** |
| AHB 冷扫描 / 热命中（UDS） | 110.01 / 2.48 ms | **101.87 / 2.69 ms** | **持平（无退化）** |
| 前端 `ldd` NPI 动态库依赖数 | 3 | **0** | **彻底剥离** |
| `batch.response.schema.json` 体积 | 5.48 MB | **2.06 MB** | **-62.4%** |
| 51 次 loop 查询生成的 `owners/` 目录数 | 52 | **1** | **-98.1%** |
| `axi.query`（5 txns）XOUT 相对 Compact JSON 体积 | 1.07×（大于 JSON） | **0.71×（5,184 B vs 7,260 B）** | **首次小于 Compact JSON** |

## 主要变更

### 架构低延迟重构（方案 2，无缝兼容 LSF/Slurm）

- **前端零 NPI 依赖**：`xdebug/xdebug` 彻底移除 `libNPI.so` / `libnpiL1.so` 链接依赖，所有 NPI/FSDB/Daidir 重逻辑收敛在 `xdebug/libexec/xdebug-engine` 中，消除前端每次进程启动的动态库加载开销。
- **进程内热态 Session RPC 快路径**：`EngineAdapter` 对已打开 `target.session_id` 的常规查询改为进程内直连 UDS/TCP/File Transport（复用既有超时 containment 与 LSF/Slurm 远端会话机制），避免每次查询 `fork+exec` 短命 `xdebug-engine` helper 与重复创建 `owners/` 目录。
- **按需 XOUT、原地 JSON 转换与 Schema 压缩**：引入 `routing.output_format="json"` 跳过 JSON 模式的冗余 `__xout` 构建；以 `json_convert.h` 原地递归转换取代热路径 `PlainJson::parse(doc.dump())`；IPC 统一采用紧凑 JSON；对 `batch.response.schema.json` 执行 `$defs` 共享去重（体积下降 62.4%）。

### Core / Session / Runtime / CLI 稳定性修复

- 修复 `session.doctor` 传入 `target.session_id="all"` 误关闭全部存活会话的 P0 缺陷。
- 为引擎 Schema 查找增加 `/proc/self/exe` 路径兜底，解决未设置 `XVERIF_HOME` 时引擎调用全失败问题。
- 捕获非法日志环境变量（如 `XDEBUG_LOG_PATH_MODE`、`XDEBUG_LOG_MAX_BYTES`）异常避免 `--stdio-loop` / `log bundle` `SIGABRT`；修复 `xdebug log bundle --redact` 泄露 `npi_startup.log` 绝对路径以及 `INVALID_CONFIG` 响应自毁问题。
- 补齐 `--help` 支持与 stdin 尺寸保护；修复 `ProcessRunner` 超时边界 stdout 排空、`wait_for_server` 单调墙钟与 `SIGTERM` 处理、`flock` `EINTR` 重试、TCP `auth_token` 脱敏与 `direct_*` 临时目录清理。

### Waveform / Protocol / Stream / Cache 正确性与热路径提速

- **波形与信号**：修复 `signal.anomaly.inspect` 默认 `end="max"` 误报 `stuck`、`signal.sampled_pulse.inspect` 单周期同步脉冲误报、`offset(unit="cycle", edge="dual")` 退化为 `posedge`、`value_filter` Mask 语义、`ClockSampleScanner` 边界 off-by-one、含连字符 cursor 与表达式解析统一，并增加 `time_contract` TLS timescale 缓存。
- **协议与 Stream**：修复 APB/AHB/AXI/Stream 边界缺陷；AXI 引入位宽缓存 `AxiWidthCache` 与 COW `shared_ptr` outstanding map；Stream 迁移至 `ClockSampleScanner` 单次扫描与零 map `build_base`；`ClockSampleScanner` 复用单 `ClockSample` 增量更新；`SignalValueReader` 改用 `unordered_map`；`AnalysisRepository` 增加 `mtime_nsec` 精确身份校验与准确估算；`file_transport_loop` 增加空闲退避。

### Design & Combined Trace 精确性与提速

- 修复 `trace_engine` 选项同步过滤、末段词边界跳过（不再误杀 `awburst`/`arburst`/`first_*`）与 `gen_blk[0].sig` 位选识别；`control_dep` 全面改用 RAII 句柄守卫并补全循环/generate 支持。
- 修复 `trace_x_origin` 的 `at_fsdb_start`、同步非阻塞赋值 `ReadMode::Before` 采样、动态索引优先级与 `max_chains` 前缀归因，引入 `XTraceContext` 复用单 `SignalValueReader` 与缓存并补齐 deadline checkpoint。
- 修复 `active_trace` 的 `force` 优先级与跨 FF 非阻塞同沿回退（消除 1 周期错拍），正式落地 `limits.max_trace_signals`；`trace_source_path_formatter` 在源码不可读时保留位置与警告并引入 `SourceFileCache`；修复 `expr.normalize` 缺失信号报错与 SV 字面量/切片/三目 AST 解析。

### XOUT 信息保真、AI 报错准确度与可维护性清理

- **XOUT 保真**：修复 `batch` 混合成功/失败丢失成功载荷、`schema` XOUT 补全 `target`/递归子属性与内联 `example_request`、`signal.statistics`/`counter.statistics` 两阶段渲染避免标量串入 `sampling.effective` 并输出 `warnings`/`suggested_next_actions`、`stream.query` 修复 `beat_fields_preview`、`axi.query` 压缩宽 hex 前导零并补齐 `security`/`privileged`/`exclusive`/`crosses_4kb`/`beat.user`。
- **AI 报错准确性**：`CLOCK_NOT_FOUND` 优先于 `SIGNAL_NOT_FOUND`；改进 `oneOf` discriminator 匹配、收紧未知 action/参数 `did_you_mean` 并保留旧采样别名映射、截断超长 `error.received`、修复全部非法手写 `correct_example` 并新增全量 action 示例自校验单测。
- **可维护性**：删除未调用死代码 `event_handlers.cpp`、`design_postprocess.{h,cpp}`、`trace_bfs_engine.{h,cpp}` 与 `runtime_schema_validator.cpp` 遗留函数（净删减 1,210 行，清零 `-Wunused-function` 告警）；修复 `sync_runtime_request_schemas.py` 自遮蔽问题；同步更新架构说明书与全面审查报告第 7 节。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、`xloc`、`mcp_ssh` 以及 xdebug tool version 统一升级到 `1.0.13`。

## 验证

- 静态 Schema 全链路 6 项检查全部通过（311 个 schema 文件、249 个样例、8 个反例、Draft-7 兼容性审计，0 基线漂移）。
- 宿主机全仓 `fast` 门禁 **1,417 / 1,417 全部通过**（169.05s）。
- 宿主机全仓 `regression` 门禁 **2,100 / 2,100 全部通过**（449.07s，含真实 NPI/FSDB/daidir、session、stream differential、MCP direct/fake-LSF/fake-Slurm、SDK-free LSF/Slurm CLI、C++ 单元测试与全量契约套件）。
- 性能基线实测对比确认所有查询、扫描、批处理与协议分析指标均持平或显著提速，无功能或性能退化。
