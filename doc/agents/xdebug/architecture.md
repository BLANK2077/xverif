# xdebug 架构分层

xdebug 是统一 JSON request 入口。它把设计数据库能力、波形数据库能力和 combined active-trace 能力整合为 action-based API，并用 session、schema、log、transport 和测试体系约束 public contract。

## 顶层构建形态

`xdebug/Makefile` 构建两个主要产物：

- `xdebug/xdebug`：frontend CLI/API 进程。
- `xdebug/libexec/xdebug-engine`：内部 unified engine 进程，包含 design、waveform、combined service handler。

frontend 不链接也不加载 `libNPI.so` / `libnpiL1.so`；所有 NPI/FSDB/engine 能力集中在 `xdebug/libexec/xdebug-engine` 中。`src/core/` 中的通用组件同时被 frontend 和 engine 复用。对热态 `target.session_id` 的只读/查询转发，frontend 的 `EngineAdapter` 在进程内通过 UDS/TCP/file transport 直连 session engine（复用既有 session/transport/timeout 合同并保持 LSF/Slurm 无缝兼容），仅在 `session.*` 生命周期动作和无 `session_id` 的直连资源查询时拉起短命 `xdebug-engine` helper 子进程。

## CLI/API 层

主要路径：

- `src/main.cpp`
- `src/api/request_parser.*`
- `src/api/request_envelope.*`
- `src/api/request_validator.*`
- `src/api/dispatcher.*`
- `src/api/response.*`
- `src/api/response_builder.*`
- `src/api/text_response_builder.*`
- `src/api/xout_renderer.*`
- `src/api/stdio_loop.*`

职责：

- 接收 stdin、文件或 CLI JSON request。
- 解析 `api_version/request_id/action/target/args/limits/output` envelope。
- 做 action-specific schema 校验和资源解析。
- 分发本地 action、session action、engine_forward action 或 combined action。
- 输出 JSON 或 XOUT，保证 stdout 可被机器解析，诊断信息进入 log/stderr。

修改要求：

- 不要在 CLI 层手写 action-specific 参数规则；参数合同应来自 schema。
- 不要让日志污染 JSON stdout。
- 新增公共输出字段时同时考虑 JSON 和 XOUT。
- XOUT 第一段由 `text_response_builder` 的共享 summary 投影和 handler 的局部投影共同
  负责：共享层处理 canonical 完整性、嵌套 output/range 和可证明的同义去重；领域层只
  选择本 action 的必要首段字段，不在公共 renderer 中建立 action-name switch。
- 第一段不是强制 `summary`。若 summary 只重复紧随其后的完整 config/stream 等领域
  section，handler 可通过 `include_xout_summary()` 省略整段，但不得丢失 session identity、
  output path、verdict、finding 总览或 incomplete/truncated 证据。
- `project_xout_summary()` 只生成 XOUT 渲染副本，不得修改原 response；JSON、schema 和
  examples 不因展示精简而变化。第二段及以后继续沿用现有领域 renderer 和顺序。
- `session.open.target.run_manifest` 是可选的 provenance gate：提供时必须在 engine
  启动前完成 published state、canonical path、size 和 SHA-256 校验；不得通过自动
  reopen、固定 sleep 或其他 transport 绕过失败。

## Schema 与 Validator 层

主要路径：

- `specs/actions/actions.yaml`
- `schemas/v1/actions/*.request.schema.json`
- `schemas/v1/actions/*.response.schema.json`
- `examples/requests/*.json`
- `examples/responses/*.json`
- `schemas/v1/internal/engine.request.manifest.json`
- `schemas/v1/internal/actions/*.request.schema.json`
- `schemas/v1/internal/helper-actions/*.request.schema.json`
- `src/core/schema/runtime_schema_validator.*`
- `src/api/request_validator.*`
- `tools/validate_schema.py`
- `tools/validate_examples.py`
- `tools/sync_runtime_request_schemas.py`
- `tools/sync_internal_request_schema.py`
- `tools/sync_action_schema_hints.py`
- `tools/sync_action_metadata.py`
- `tools/audit_action_schema_coverage.py`
- `tools/check_action_contract.py`

职责：

- `actions.yaml` 描述 action inventory、category、requires、handler_kind、schema/example
  路径、required args，以及双语描述、purposes、适用/禁用范围和推荐替代；编译期
  action metadata 由此生成。
- action-specific schema 是 public request/response contract。
- runtime validator 在执行前拦截非法 envelope 和非法 action 参数。
- internal runtime validator 由 generated manifest 选择单 action schema；纯
  server-forward helper 只校验严格转发 envelope，engine server 仍执行完整 action
  校验，避免 aggregate union 的重复解析和编译。
- examples 是可执行合同样例，必须被 schema 校验。

修改要求：

- schema 是 source of truth；docs、skill、runtime 不能声明 schema 不接受的字段。
- `required`、`anyOf`、enum、`additionalProperties:false` 必须和 runtime 行为一致。
- 修改 spec 后运行同步脚本和 schema/contract 校验。

## Session Manager 层

主要路径：

- `src/session/session_catalog.*`
- `src/engine/session/session_registry.*`
- `src/engine/session/session_manager.*`
- `src/engine/session/session_transport.*`
- `src/engine/session/client.*`
- `src/core/session/session_types.*`

职责：

- 管理 `session.open/list/close/kill/gc/doctor`。
- 绑定 session name/session_id 与 daidir、fsdb、transport、engine 资源。
- 管理 frontend 到 backend session 的映射和生命周期。
- 在 engine crash、transport failure、timeout 时给出稳定错误码和日志证据。

公开合同：

- 原生 request 使用 `target.session_id` 选择已打开 session。
- MCP debug query 使用 `session_id` 参数。
- session 失效后不能继续复用，需要重新 open。
- session transport 使用 public `limits.timeout_ms` 作为 socket deadline；发生
  `EAGAIN/EWOULDBLOCK` 时记录一次 `send_request.exchange_failed` 并返回
  `ENGINE_TIMEOUT`。frontend 只可给短命 helper 一个固定的诊断序列化收尾窗口，
  不得在该窗口重试、切换 transport 或扩大传给 session server 的执行预算；公开错误
  仍报告原始 `timeout_ms`。

## Backend Engine Adapter 层

主要路径：

- `src/backend/engine_adapter.*`
- `src/core/process/process_runner.*`
- `src/runtime/work_dir.*`
- `src/engine/main.cpp`
- `src/engine/server.*`
- `src/engine/engine_memory_guard.*`
- `src/engine/engine_query.*`

职责：

- frontend 按需启动或连接 `xdebug-engine`。
- 管理 engine 子进程、工作目录、transport endpoint、ready/ping/query/quit。
- 将 action request 转发给 engine service，并把 response 返回 frontend。
- 纯波形 session（仅 `fsdb` 无 `daidir`）初始化 `npi_init` 时不传 `-ssf`，避免 vendor 在 `npi_fsdb_open` 之前额外构建重复上下文；仅在同时具备 `daidir` 与 `fsdb` 时透传 `-ssf`。
- `EngineMemoryController` 在所有传输路径（UDS/TCP 的 `handle_client` 与 `file` transport 的 `file_transport_loop`）的请求/响应/claim 缓冲区与 `ActionResourceScope` 全部析构后运行后置内存水线维护：若发包体积 `>= 4 MiB` 先做一次 `malloc_trim(0)`，随后在 `g_npi_request_mutex` 保护下通过零堆分配流式 POSIX 读取 `/proc/self/status` 的 `RssAnon` 扣除 `AnalysisRepository` 与 `ClockEdgeCache` 常驻估算，按 `min(16 MiB, XDEBUG_NPI_VC_CACHE_MAX_BYTES)` 带迟滞水线推进触发 `malloc_trim(0)`（避免常驻 VC 低于预算时逐请求重复修剪），超出 `XDEBUG_NPI_VC_CACHE_MAX_BYTES`（默认 64 MiB，`0` 表示每次波形 action 后立即卸载，上限 256 GiB，支持 `session.open` `args.npi_vc_cache_max_bytes` 按会话覆盖；启动前由 `SessionManager` 与 `server_main` 严格校验）前先尝试一次修剪，仍超预算则触发 `npi_fsdb_unload_vc` 并回刷基线。

修改要求：

- 子进程生命周期、timeout、stderr/stdout 隔离是 public behavior 的一部分。
- transport 失败必须可诊断，不能吞掉 endpoint、phase、error code。

## Engine Service 层

主要路径：

- `src/engine/service/engine_action_registry.*`
- `src/engine/service/engine_action_handler.*`
- `src/engine/service/actions/**`

职责：

- engine 内部 action registry 注册 design、waveform、protocol、stream、combined handlers。
- action handler 读取已校验 args，调用 design/waveform/combined helper。
- 返回稳定 JSON summary/data/errors。

其中 15 个 waveform 查询/分析 action 通过
`actions/waveform/typed_waveform_action_adapter.*` 直接绑定
`waveform/service/typed_query_actions.h` 声明的具体 `ai_*` 函数。adapter 只负责
tracked `args`/`limits` 合并、结构化 cache error、历史 `end` 归一化和表达式别名
错误转换；action 选择不得再进入按字符串二次分发的 waveform dispatcher。

修改要求：

### AXI canonical transaction reconstruction

- `src/waveform/axi/axi_transaction_tracker.*` 是 AXI AW/W/B/AR/R 配对的唯一状态机；
  handler 和 exporter 不得复制配对逻辑。
- AXI4 W burst 按 AW acceptance order 绑定，允许整个 W burst 在 AW 前完成；BID 绑定
  同 ID 最老的 data-complete write，RID 绑定同 ID 最老的 AR。
- `AxiAnalyzer` 每个 session/config 只做一次完整 FSDB clock scan，query、analysis、
  pair、timeline、outlier、cursor 和 export 复用 `AxiResult`。
- `AxiResult` 由 engine-owned `AnalysisRepository` 按 FSDB identity 和规范化 AXI
  语义持有；address、ID 与各 channel handshake index 独立按需构建、记账和淘汰，
  不改变 tracker 的 canonical transaction 与排序。
- AXI cursor 只保存 key、generation、direction 和 position，不 pin canonical entry；
  soft LRU 后同 key 重建时恢复 position，显式 config/session 失效则清除。
- 新增 AXI action 或输出时必须保留 `full_scan_count=1` 回归，并用独立 pin/VIP oracle
  验证，不能以另一个 xdebug action 作为期望值。

- 新 action 应进入对应 `actions/<domain>/` 子目录，并在对应 `register_*_handlers.cpp` 注册。
- handler 不应重新发明 schema 校验；只做业务语义检查。
- 新增 typed waveform action 时，wrapper 必须把 public action 名直接绑定到唯一
  `ai_*` 实现，并同步静态映射测试；不得恢复通用 JSON envelope dispatcher。

### APB canonical transaction reconstruction

- `ApbAnalyzer` 按规范化 APB 语义和 FSDB identity 将 completed transfer 发布到
  engine-owned `AnalysisRepository`；query、statistics、transfer_window 和 cursor
  复用同一份 canonical result，不重复扫描 FSDB。
- scan 时一次性冻结既有十六进制地址解析结果，保留原始 `addr` 字符串；按地址查询
  使用独立 lazy `AddressIndex`，index 只保存 canonical position，不复制 transaction。
- APB cursor 与 AXI cursor 一样只保存 key、generation、direction 和 position；soft
  LRU 后同 key 重建时恢复位置，显式 config/session 失效则清除。
- APB canonical 与 AddressIndex 的 build working set 都受 hard limit 约束；失败返回统一
  结构化 cache error，不缩小扫描范围、不切换 backend。

### AHB canonical transaction reconstruction

- `AhbPhaseDecoder` 是 AHB 地址相位/数据相位配对的唯一状态机，且**不调用 NPI**，因此
  pipelining、wait state、BUSY、ERROR、reset 丢弃等语义可以在 `test_ahb_phase_decoder`
  里脱离 FSDB 单测。analyzer 只负责逐拍喂信号值。
- 配对规则：地址相位在 `HREADY == 1` 且 `HTRANS ∈ {NONSEQ, SEQ}` 的拍被接受；数据相位在
  其后第一个 `HREADY == 1` 的拍完成，`time` 是完成拍，`addr_time` 是接受拍，两者都发布。
  `HREADY` 为 X/Z 时保守地不推进，不产生半笔 transfer。
- `AhbAnalyzer` 按 `time` 排序并合并 writes/reads，将 `AhbResult` 发布到 engine-owned
  `AnalysisRepository`；query、statistics、cursor、export 与 transfer_window 复用同一份
  canonical result。AHB 不发布 lazy address index：所有 AHB handler 都线性扫描 canonical
  result，建立索引只增加内存而不减少扫描。
- AHB 只使用 `Full` scope 缓存键；`normalized_ahb_config_semantics` 覆盖全部必选与可选
  信号、clock edge、sample point 与 reset，接口映射变化即换键。
- `diagnostics.dropped_pending` 记录被 reset 丢弃的 pending 地址相位，用于区分
  reset 截断的 burst 与干净扫描。

## Design Engine 能力层

主要路径：

- `src/design/service/action_support.*`
- `src/design/service/trace_actions.*`
- `src/design/ast/`
- `src/design/control_dep/`
- `src/design/signal/`
- `src/design/trace/`
- `src/design/common/`

职责：

- 设计数据库解析、signal resolve/canonicalize、driver/load/source/context、AST/control dependency/trace 分析。
- 面向 `trace.*`、`signal.*`、`source.*`、`expr.*` 等 design action 提供底层能力。

修改要求：

- 保持 signal path、file:line、driver evidence 可追踪。
- 不要把波形时间语义混入纯 design helper。

## Waveform Engine 能力层

主要路径：

- `src/waveform/io/`
- `src/waveform/server/service/`
- `src/waveform/common/`
- `src/waveform/value/`
- `src/waveform/event/`
- `src/waveform/list/`
- `src/waveform/cursor/`
- `src/waveform/apb/`
- `src/waveform/axi/`
- `src/waveform/stream/`
- `src/waveform/export/`

职责：

- FSDB value read、time parsing、clock sampling、event expression、signal statistics、changes、window verify。
- 管理 list/cursor/event/APB/AXI/stream 配置。
- 导出 waveform、AXI、stream、RC 等外部材料。

修改要求：

- `src/waveform/io/` 是 FSDB 取值原语层（VCT/边沿/游标/句柄/取值中间件），只允许依赖
  `core/` 与 NPI；`waveform/common/`、`waveform/server/`、协议分析器与 action handler
  可以依赖它，反向 include 禁止。该层不解析 JSON，也不接受 action 层对象。
- clock/time/sample_point 语义必须集中复用统一 helper。
- value/logic 四态处理必须复用 `LogicValue` 相关组件。
- signal value 显示使用 `args.value_format`（`hex`、`bin`、`dec`）；decimal 遇 X/Z
  必须明确给出 binary effective format，不能丢失逐位信息。
- raw signal 的实际位宽只从 NPI range size 取得；派生表达式仅在宽度可证明时定宽，
  不得从 FSDB 值文本长度或前导零推断。所有 value-bearing action 在 summary 发布
  `value_width_complete` 与 `width_diagnostics`。
- `edge:"negedge"` 可以携带 `sample_point` 以统一请求形状，但它不改变既有 negedge
  current-value 采样；响应必须给出 requested/effective sampling。
- 大 payload 默认 compact；只使用 schema 声明的 action-specific 输出参数、`line_limit` 或 export action 返回细节。AXI transaction 的逐 beat payload 统一由 `args.output.include_data` 控制。

### AnalysisRepository 与测量边界

- `src/waveform/cache/analysis_probe.*` 是 test-only 内部 JSONL probe，仅在 engine
  启动时显式设置 `XDEBUG_TEST_ANALYSIS_PROBE_PATH` 才启用；不注册 public action，
  不进入 schema、MCP、JSON response 或 XOUT。
- `src/waveform/cache/analysis_size_estimator.*` 对当前 APB/AXI canonical result 和
  stream analysis 的动态容器容量做确定性估算。估算不是 allocator/RSS 的替代；
  safety factor 与预算默认值以 nightly benchmark 的 RSS 对照冻结。
- `src/waveform/cache/analysis_repository.*` 由每个 engine 唯一持有，统一管理带
  FSDB identity、版本化语义 fingerprint 和 scope/range 的 key、typed ensure 入口、
  canonical/index 独立对象、building/ready、generation cursor 及跨协议确定性 LRU。
- soft/hard 分别由 `XDEBUG_ANALYSIS_CACHE_MAX_BYTES`（默认 1 GiB，0 关闭主动 soft
  LRU，上限 256 GiB）和 `XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES`（默认 2 GiB，必须大于 0，
  上限 256 GiB）控制，且均支持通过 `session.open` 的同名 `args.*` 按会话覆盖（仅注入该
  `xdebug-engine` 子进程 `execve` 环境，不污染父进程或其他会话）；启动时严格解析一次，
  非法值、越界或 `soft > hard` 直接失败，不使用默认值兜底。
- 预算按 estimator bytes 乘冻结 safety factor 2.0 计费；index 先于 canonical 淘汰，
  单一 oversize entry 或 owner+index 可越过 soft 但不能越过 hard。失败构建不发布对象。
- Phase 2 已迁移 AXI canonical、address/ID/handshake lazy index 与 cursor；Phase 3
  已迁移 APB canonical、AddressIndex 与 cursor。Phase 4A 已把 stream 单次分析拆为
  `StreamBaseAnalysis` 与请求级 `StreamQueryView`：所有 sample 只保留时间、控制、
  stall 和 X/Z 统计元数据，完整 field column 只与 transfer ordinal 对齐；packet 只保存
  transfer 引用、边界、channel 和 stable mismatch。Phase 4B 已把 `stream.query`、
  `stream.export` 和动态 `stream.validate` 接入 repository：`cache_scope` 默认 `full`，
  显式 `range` 只构建规范化请求窗口；静态 validate 不创建 base。
- 同语义 full 已存在时，range 请求直接从 full 构建 QueryView，不新增 range entry；
  full 构建成功后事务性清除同语义 ranges，构建或 hard-limit 失败则保留旧 ranges。
  不同 range 不合并、不自动提升为 full，达到 hard limit 时返回结构化错误。
- `StreamQueryView` 从 base 重建窗口局部 cycle、packet index、stall 边界、partial 标记、
  filter evidence 与完整 summary；base sample/transfer ID 不进入 public response。
  query-specific projection 只限制 packet body materialize，不改变完整计数、首末 evidence
  或 truncation 语义。所有 public APB/AXI/stream response 与排序保持不变，hard limit
  通过统一 handler error 返回，不切换 scope/backend。

## Combined Active Trace 层

主要路径：

- `src/combined/active_trace_service.*`
- `src/combined/active_trace_chain.*`
- `src/combined/active_trace_common.h`
- `src/engine/service/actions/combined/`

职责：

- 同时使用 daidir 和 fsdb，把波形时间点的现象连接到当前生效 RTL driver。
- 支持 active driver、active driver chain 和 `trace.x` 等 combined action。

修改要求：

- combined action 必须保留 design evidence 和 waveform time evidence。
- 对未解析、control-only、zero evidence 等状态要稳定表达，不要假装 resolved。
- active driver chain 只在 `npiRhs` 明确给出直接 signal 时继续追踪。多个 active
  assignments 或多个 RHS sources 必须停止为 ambiguous，并按 statement 返回 RHS
  在精确 `active_time` 严格之前和该时刻最终值；该证据不得参与根因猜测。
- active chain 不接受 `clk_period`，也不得重新引入半周期窗口、邻近时钟沿或其它
  waveform heuristic/fallback。RHS evidence 截断必须通过 `limits.max_trace_signals`
  的完整性字段显式表达。
- active chain 因 `max_depth` 停止时必须点读尚未处理的下一信号，并通过
  `depth_frontiers` 与 `suggested_next_actions` 发布可直接续查的 signal/time/value。
  `limits.max_depth` 的 runtime 与 schema 默认值都为 8；本 action 只接受
  `max_depth`、`max_nodes`、`max_trace_signals`，不得公开未消费的
  `max_alias_candidates`。
- `trace.x` 必须先确认查询点任一 bit 为 X，再按 DFS 同等处理含 X 的 RHS/control，
  穿过 port/interface，并为每一跳重新定位连续 X 区间起点；Z 不等同于 X。
  仅由 port/interface/modport/ref alias 跳转不同造成的路径必须按非 port 语义前缀
  归并，`data.chains` 只返回最终有效链。`limits.max_chains` 默认 8，并在归并后
  应用；超额的真实 RHS/control 语义分支保留 pending 现场。控制 X、动态 select 等
  无法严格证明的原因只能标为 `best_effort`；所有 limit 必须明确保留 chain 当前状态。

## Runtime/Work Dir 层

主要路径：

- `src/runtime/work_dir.*`
- `src/core/common/env_config.*`
- `src/core/common/tool_config.*`
- `src/core/common/path_utils.*`

职责：

- 统一工作目录、session/log 路径、环境变量读取和路径处理。
- 避免 action handler 自行拼接不一致的临时路径。

修改要求：

- 新增环境变量时必须写清默认值、优先级和日志可见性。
- 不要把本机绝对路径泄漏到用户可见文档，除非是执行证据必需。
