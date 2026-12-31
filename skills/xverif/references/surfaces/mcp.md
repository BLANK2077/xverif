# MCP Surface

- xdebug resource action：`xverif_debug_session_open(name, fsdb=None, daidir=None, run_manifest=None, queue=None, resource=None, bsub_args=None, salloc_args=None, toolchain=None, npi_vc_cache_max_bytes=None, analysis_cache_max_bytes=None, analysis_cache_hard_max_bytes=None, clock_edge_cache_max_bytes=None)` → `xverif_debug_query(action, session_id, args, limits, output_format)` → `xverif_debug_session_close`。
- xdebug `requires:none` variant：直接调用 `xverif_debug_query(action, args, limits, output_format)`，禁止传 `session_id`。
- xcov：`xverif_cov_session_open(name, vdb, run_manifest=None, queue=None, resource=None, bsub_args=None, salloc_args=None, toolchain=None)` → `xverif_cov_query(session_id, action, args, output_format)` → `xverif_cov_session_close(session_id, confirm_discard_reasons=False)`。coverage limits 与 export output 只放 action 内层 `args`。dirty exclusion reason 会拒绝普通 close 并保留 session；先持久化 CSV，或明确确认丢弃。
- **节点大内存 vs xdebug 内部缓存（勿混用）**：后仿/超大波形需要大内存节点或指定队列时，在 LSF 传 `bsub_args`（如 `-q bigmem -M 262144 -R "rusage[mem=262144]"`）或 `queue`/`resource`，在 Slurm 传 `salloc_args`（如 `--partition=bigmem --mem=256G -c 8`）或 `queue`；`bsub_args`/`salloc_args` 仅允许对应后端且锁定可执行前缀。四个 `*_cache_max_bytes`（上限均 256 GiB）仅调 xdebug 内部缓存，其中 `npi_vc_cache_max_bytes`（默认 64 MiB）只是动作后 NPI VC 卸载水线、**不是**进程总内存上限；协议分析报 `ANALYSIS_MEMORY_LIMIT_EXCEEDED` 时应提高 `analysis_cache_hard_max_bytes`（及按需提高 `analysis_cache_max_bytes`），不要误以为调 `npi_vc_cache_max_bytes` 能限制或申请机器内存。
- 配置 `XVERIF_TOOLCHAINS_CONFIG` 时，`session_open` 自动按输入版本路由（`daidir` 优先于 `fsdb`/`.vf`；`.vdb` 读取版本），并在响应与 `doctor` 中返回 `toolchain` 摘要及可能的版本回退 `warnings`；未配置时省略且 100% 保持单版本行为。
- action 参数只放内层 `args`；不传原生 `api_version/target/output` envelope。
- 任何 xdebug 任务先调用一次无参数 `xverif_tools`，完整读取它返回的全部 action
  名称和精简 purpose。该 tool 原样返回 native `actions` guide，每行仅
  `name: description_en`，不含 status/`use_when`，并受 10,000 UTF-8 字节硬门禁约束。
  不要按 category/keyword 反复调用；该 tool 故意不提供过滤参数。
- 选定 action 后调用 `xverif_debug_get_schema` 获取精确参数和使用指导。对关键普通信号、Stream、AXI、
  APB 接口，先按 schema 生成 JSON，分别经 `list.load`、
  `stream.config.load`、`axi.config.load`、`apb.config.load` 加载，再用
  list/show/validate、config.list/get、describe 或 query 确认。
- `xverif_batch` 只用于异构 MCP tool/action 的严格串行编排。多个信号或时间点
  使用 `list.load` + `value.at(list="<name>", times=[...])`，不要用 batch 重复点读。
- MCP/AI 查询默认使用 token-efficient XOUT。adapter 原样传递 native XOUT，不反
  解析、不重编码、不添加 `XOUT_BEGIN/XOUT_END`；稳定字段编程、schema 校验、
  结构化持久化、读取未投影字段或用户明确要求时才使用 JSON。MCP 层 JSON 输出默认使用紧凑
  单行序列化；session 生命周期响应（open/list/doctor/close）与 `xverif_debug_list_actions`
  均采用精简扁平合同（省略 `meta`/`tool`/空 `warnings` 与重复 `modes`），错误对象与 native 统一。

## Schema discovery

`xverif_debug_get_schema(action, kind="request", view="mcp")` 默认返回可直接用于 MCP
query 的投影：中英文 action 总览 `purpose_en`/`purpose_zh`、作为唯一字段合同的
`args_schema`/`limits_schema`、业务 `constraints`、`minimal_call`、无效调用 examples、
`session_contract`、适用/禁用边界与替代 action。`session_contract` 直接投影
canonical resource variant：`required` 必须传 managed session，`forbidden` 必须
省略，`conditional` 按 args 分支选择。不要把返回的 schema 再套入
`xverif_debug_query.args`，也不需要为 primary response fields 再查询一次 schema。

`expr.normalize` 的 `expr` 分支是 `requires:none`，禁止 session；`signal` 分支要求
design session。两者同时提供或都不提供都会失败。
expr-only 成功响应的 `summary.source` 固定为
`deterministic_syntax_parser`，`summary.confidence` 固定为
`syntax_validated`；这表示语法已经由确定性 parser 验证，
不代表已经结合 design resource 证明信号或赋值语义。

- `view="mcp"`：默认；用于构造 query tool 的内层 args/limits。
- `kind="response", view="response"`：查看 response schema。普通 action 省略
  `response_detail` 时返回完整 schema。`batch` 默认返回 token-efficient
  `response_detail="summary"`，只包含 outer envelope、selector 与完整性关系；
  用 `response_detail="child", child_action="<action>"` 精确读取一个 non-batch
  child response schema；只有确实需要完整 recursive union 时才显式使用
  `response_detail="full"`。不得把 summary 当作 child payload 的完整合同。
- session/transport/LSF/Slurm/timeout 排障转 `xverif-admin`，不自动 reopen 或 fallback。
- `run_manifest` 可选；xdebug 提供时使用已发布的 `xdebug.run-manifest.v1`；xcov 使用
  `xcov.run-manifest.v2`，要求 `sha256-entry-tree-v2`、资源 kind、regular-file 总字节数和
  file/directory/symlink 计数。资源路径相对 manifest 文件，校验不匹配会返回
  `RESOURCE_PROVENANCE_MISMATCH`，不会启动后端；xcov 不接受旧 v1。
- xdebug 完成仿真后可用 `xdebug/tools/publish_run_manifest.py --fsdb waves.fsdb
  --output run-manifest.json` 原子发布 manifest；MCP session 元数据中的
  `resource_identity` 同时报告路径摘要、stat 快照和声明的 manifest 摘要，不能把路径摘要当作内容摘要。

## 远端 MCP（`mcp_ssh` 注入）

MCP tool 面可能来自本机 `xverif_mcp.server`，也可能由 `mcp_ssh` 通过 ssh 注入 EDA 机器上的
server。两者对 agent 呈现同一份工具面（`mcp_ssh` 只转发 schema 与结果），但执行位置不同，
调用前必须先确认：

- **语义与 session 都在远端。** xdebug/xcov 的 session 由远端 server 持有，`session_id` 只在
  远端有效；NPI/FSDB/coverage 都在 EDA 机器上执行。
- **远端解释器需 >= 3.11**，远端仓库路径必须存在且可导入；远端 shell 非交互，不加载 `~/.bashrc`。
- **站点变量要显式传入。** `VERDI_HOME` 与 license 变量写在 MCP client 的 `env` 里并转发给远端；
  `HOME`、`USER`、`SSH_AUTH_SOCK`、凭据形状的名字不转发。
- **state 在远端本机 `$HOME/.xverif/xdebug`**，不需要共享 `$HOME`；本机不持有该 session 状态，因此本机
  的 `~/.xverif/xdebug` 与远端 session 无关。
- **自检**：`python -m mcp_ssh --check` 打印 host、转发变量**名称**与上游工具数，不打印取值；
  远端不可达时首个 `tools/list` 返回 `-32603`，工具调用失败返回 `isError=true`，都不伪装成功。
- **不得静默换路**：远端不可达时报错并交用户决定，不自动改走本地 CLI、本地 MCP 或 SDK-free。

细则与排障顺序见 `xverif-admin` 的 `references/mcp/overview.md`。
