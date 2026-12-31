# MCP stateful sessions

MCP 的 xdebug/xcov stateful session 通过同一套 stdio-loop session manager 实现。

## xdebug

- `xverif_debug_session_open(name, fsdb=None, daidir=None, run_manifest=None, queue=None, resource=None, bsub_args=None, salloc_args=None, toolchain=None, npi_vc_cache_max_bytes=None, analysis_cache_max_bytes=None, analysis_cache_hard_max_bytes=None, clock_edge_cache_max_bytes=None)`
- `xverif_debug_query(session_id, action, args=None, limits=None, output_format="xout")`
- `xverif_debug_session_list(include_tombstones=False, verbose=False)`
- `xverif_debug_session_doctor(session_id, verbose=False)`
- `xverif_debug_session_close(session_id)`
- `xverif_debug_session_close(session_id, mode="force")`
- `xverif_debug_session_gc(verbose=False)`

## xcov

- `xverif_cov_session_open(name, vdb, run_manifest=None, queue=None, resource=None, bsub_args=None, salloc_args=None, toolchain=None)`
- `xverif_cov_query(session_id, action, args=None, output_format="xout")`
- `xverif_cov_session_list(include_tombstones=False, verbose=False)`
- `xverif_cov_session_doctor(session_id=..., verbose=False)`
- `xverif_cov_session_close(session_id=..., confirm_discard_reasons=False)`
- `xverif_cov_session_kill(session_id=...)`
- `xverif_cov_session_gc(verbose=False)`

## 规则

- xdebug/xcov open 的 `name` 是请求的 canonical `session_id`；backend 必须返回同一值，否则 open 失败并清理 backend。
- open 后只保存返回 record 的 `session_id`；query 参数名固定为 `session_id`，不接受 `session`/`name`。
- 同 session 请求串行；多 session 可并行。
- 每个 managed session 启动一个独立 stdio-loop 进程；xcov native loop 最多一个 live
  VDB session，多 VDB 并行依靠多个 manager-owned process/job。
- 默认 `output_format="xout"` 以减少 AI 上下文 token；稳定字段编程时使用
  `json`，`envelope` 用于定位 wrapper/stdio-loop。
- `xverif_cov_query(output_format="xout")` 原样返回 native 紧凑领域文本；首行使用
  `@xcov.v1 ... action=<action> ...`，不包含 `XOUT_BEGIN/XOUT_END`。stdio-loop
  外层 JSON envelope/sideband 单独负责机器 framing。
- single-session doctor/close/kill 只接受精确 `session_id`；`session`/`name` 都不是兼容字段，
  kill 不支持 `all`。
- list 默认只列 active，`include_tombstones=true` 查看终止/未解决记录。compact record 已
  包含 `scheduler.requested/effective/submitted/status`；LSF/Slurm 模式下 requested/effective 还带
  `wall_time_sec`，submitted 带 `wall_time_minutes`（真实 `-W`/`-t` 值），显式启用时同步发布
  `bsub_args`/`salloc_args`；`verbose=true` 再展开
  PID、兼容 LSF job 字段、完整资源路径和 cleanup 证据。
- `bsub_args` 仅用于 LSF 后端、`salloc_args` 仅用于 Slurm 后端（跨后端或 direct 模式返回
  `INVALID_SCHEDULER_OPTION`）；显式传入时会替换默认提交参数并锁定可执行前缀，支持直接覆盖
  队列/partition（`-q` / `-p`/`--partition`）及内存/CPU/节点选择。四个 `*_cache_max_bytes`
  仅支持 xdebug 会话（xcov 侧在 MCP 层由严格入参 schema 拒绝、UDS `cov.session.open` 返回 `INVALID_PARAMS`、
  manager/SDK-free 层返回 `INVALID_ARGUMENT`），上限 256 GiB，分别覆盖该会话子进程的
  `XDEBUG_NPI_VC_CACHE_MAX_BYTES`（默认 64 MiB，仅动作后 VC 卸载水线，不限制总 RSS）、
  `XDEBUG_ANALYSIS_CACHE_MAX_BYTES`（soft，默认 1 GiB）、`XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES`
  （hard，默认 2 GiB）和 `XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES`（默认 64 MiB）。
- doctor 只读，不会自动 reconnect/restart/reopen。
- 同一 managed session 的 query 由 request lane 串行，但 recovery lifecycle 不与阻塞 query 共用该锁。`kill` 会原子摘除 loop handle、终止进程，再按 backend 能力通过独立 fixed native admin path 做精确条件清理；已在途 query 的迟到异常不会把最终状态改回 dead。
- 普通 close 遇到 request lane 正忙时立即返回可重试的 `SESSION_BUSY`，并以 `session_preserved=true` 保留会话；调用方可在 query 完成后重试，或显式选择 kill。doctor 不等待 busy lane：xdebug 使用 fixed native admin path，缺少独立管理入口的 backend 明确返回 health unknown。
- xdebug detached engine 可能在 loop 死后存活，只使用固定 native admin path doctor/kill；无法确认清理时保留 `orphan_suspected` tombstone。
- loop 自行退出或 LSF `-W` / Slurm `-t` 到期后，调用 `xverif_debug_session_close(session_id, mode="force")` 会带上显式退役语义：native 侧仅在引擎完全不可达时退役该 generation 记录，响应 `cleanup.native_kill="retired_unreachable"`、`cleanup.engine_confirmation="unreachable"`（**不声称引擎进程已停止**），session 进入 `closed`。
- 名字可用性由终态决定：`closed` tombstone 不再阻止同名 `session_open`（旧记录仅作为证据保留在 list 中）；`cleanup_partial`/`orphan_suspected` 仍返回 `SESSION_TOMBSTONE_EXISTS`，错误里带 `next_actions` 指向 `xverif_debug_session_close`（`mode="force"`）。
- `xverif_debug_session_gc` 会对"loop 已确认退出"的未解决 tombstone 重试一次 kill；成功即转 `closed` 并移除，汇总发布 `retired_count`；仍不确定时保持 unresolved。
- graceful close 遇到 loop 已退出时不静默升级：返回 `SESSION_LOST` 并在 `next_actions` 指向 kill 车道。
- xcov backend 随 loop 进程退出；xcov kill 终止 loop/process/调度器 job（LSF bkill 或 Slurm scancel+squeue 核验），并明确标记 native kill 不支持。
- close/kill 分层返回 native backend、stdio loop、process、`scheduler_job`（LSF 另有 deprecated `lsf_job`）、manager record、tombstone 状态；部分失败为 `SESSION_CLEANUP_PARTIAL_FAILURE`，不得同名隐式 reopen。
- xcov reason revision 尚未通过 CSV export/compile/apply 持久化时，普通 close 返回
  `UNPERSISTED_EXCLUSION_REASON` 并保留 live loop；先导出 CSV，或仅在明确接受丢失时传
  `confirm_discard_reasons=true`。manager 不得把这种可恢复拒绝误判成 backend death。
- debug/cov query 都禁止 native lifecycle action；使用专用 tool，不做 transport/backend fallback。
- 两类 session-open 的 `run_manifest` 均为可选路径。提供时会在启动后端前校验
  `state:"published"`、相对资源路径、`size_bytes` 与 SHA-256；xdebug 使用
  `xdebug.run-manifest.v1`（`fsdb`/`daidir`），xcov 使用 `xcov.run-manifest.v2`（`vdb`）。
  xcov v2 使用 `sha256-entry-tree-v2`，要求 kind、regular-file 总字节数、
  file/directory/symlink 计数及无歧义 SHA-256；旧 v1 会 fail-closed。
- xdebug 的 JSON 响应 `tool` 元数据包含 `build_id`、`git_revision` 和
  `schema_revision`；会话列表中的 `resource_identity.manifest_sha256` 只是 wrapper
  对已提供 manifest 的摘要，实际 provenance 校验仍由 native session.open 完成。
