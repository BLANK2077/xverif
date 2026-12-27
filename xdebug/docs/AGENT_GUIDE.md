# xdebug Agent 使用指南

xdebug 用于从设计数据库、波形数据库，或两者联合视图中获取确定性事实。默认输出面向 AI token 效率优化的 XOUT；仅在需要稳定字段编程、schema 校验或读取未投影嵌套字段时显式请求 JSON（`tools/xdebug --json -` 或 MCP `output_format="json"`）。

## 第一原则

1. 先完整读取一次 action guide（MCP 调无参数 `xverif_tools`，CLI 调 `actions` 且 `args.output.view="guide"`），再按需查询选定 action 的 schema，不凭记忆猜字段。
2. 遵循最小受限查询：先查 summary / 受限 `line_limit`，再按 schema 明确支持的范围、预算或 export 参数扩展。
3. 完整性采用稀疏合同：`scan_complete=false`、`analysis_complete=false` 或 `response_truncated=true` 仅在未完成或截断时出现（伴随 `truncation_scopes`）；出现时不得作全量结论。

## Target 选择

- `target.daidir`：设计因果关系，如 `trace.driver`/`trace.load`、`signal.resolve`/`canonicalize`、`expr.normalize(signal)`。
- `target.fsdb`：波形事实，如 `value.at`、`signal.*`、`event.*`、`list.*`、`window.verify`、`protocol.handshake.inspect`、`stream.*`、`apb.*`、`ahb.*`、`axi.*`。
- 两者同时提供：combined 会话，通过 `trace.active_driver`、`trace.active_driver_chain`、`trace.x_origin` 把波形现象连接到设计因果。
- 持久会话用 `session.open` 创建，后续在 CLI 通过 `target.session_id`（或在 MCP 通过顶层 `session_id`）引用。

## 信号发现

xdebug 负责 exact resolve 和事实查询。先用 `scope.roots` / `scope.list` 或外部 grep 在 RTL/日志中确认精确 leaf signal path，再传给 `value.at` 或协议/流配置。聚合根（packed/unpacked array 或 struct）会返回 `SIGNAL_NOT_LEAF`，需展开到常量元素或成员路径。

## 推荐调试流程

1. 先用 `signal.statistics`、`counter.statistics`、`signal.changes`、`event.find` 或 `window.verify` 定位异常时间窗口。
2. 多信号/多时间点现场通过 `list.load` + 一次 `value.at(list, times)` 获取（需要采样沿上下文时传 `clock`，相对拍数偏移用 `offset`）。
3. 查静态驱动/负载用 `trace.driver` / `trace.load`；combined 会话下查当前生效驱动用 `trace.active_driver` / `trace.active_driver_chain`；查 X 来源用 `trace.x_origin`。
4. 协议与数据流优先加载命名配置（`stream.config.load`、`apb.config.load`、`ahb.config.load`、`axi.config.load`），再用对应 query/statistics/analysis/export 复用单次全扫描缓存。

## 报错与恢复

错误响应省略 `summary`/`data`/`session`，直接在扁平 `error` 对象上提供 `code`、`message`、`recoverable`、`error_layer` 及按需提升的 `invalid_arg`、`expected`、`available_values`、`did_you_mean`、`required_any_of`、`mutually_exclusive`、`requires`、`correct_example`、`validation_issues` 与 `next_actions`。参数写错时直接按这些字段修正并重试。

## 工具问题排障

xdebug 会静默写结构化日志，不会污染 stdout 输出。遇到工具自身问题时按这个顺序看日志：

1. public action log：`~/.xverif/xdebug/sessions/<session_id>/owners/<owner>/logs/actions.ndjson`
2. 无 session 或 JSON parse/validate 失败：`~/.xverif/xdebug/sessions/adhoc/owners/<owner>/logs/actions.ndjson`
3. 后端生命周期：`~/.xverif/xdebug/engine/sessions/<hashed-session>/owners/<owner>/logs/lifecycle.ndjson`
4. 后端连接请求：`~/.xverif/xdebug/engine/sessions/<hashed-session>/owners/<owner>/logs/transport.ndjson`
5. NPI 启动诊断：`~/.xverif/xdebug/engine/sessions/<hashed-session>/owners/<owner>/logs/npi_startup.log`

重点看 `phase` 字段。启动服务、NPI 初始化、FSDB 打开、wait ready、connect/ping、timeout 与 gc/kill 都会形成 lifecycle 或 transport event。
