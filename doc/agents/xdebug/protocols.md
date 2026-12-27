# xdebug 通信协议

xdebug 有多层通信协议：用户到 frontend 的 JSON request、frontend 的 stdio-loop、frontend 到 engine 的 transport、MCP/SDK-free wrapper 到 xdebug 的托管协议。修改协议时必须明确影响层级。

## JSON Request Envelope

基本形状：

```json
{
  "api_version": "xdebug.v1",
  "request_id": "optional",
  "action": "value.at",
  "target": {
    "session_id": "case_a"
  },
  "args": {},
  "limits": {}
}
```

规则：

- `api_version` 当前为 `xdebug.v1`。
- `action` 决定 action-specific schema。
- `target` 选择 daidir、fsdb 或 session。
- `args` 放 action 参数（含 action-specific `args.output` 等）。
- `limits` 放通用资源限制。
- 响应格式（XOUT 默认 vs JSON）由 CLI 标志（`-` vs `--json -`）或 MCP `output_format` 选择，顶层请求不包含 `output`。

禁止：

- 把 session 选择写成 `args.session_id` 作为公开合同。
- 在 docs 中提供 schema 不接受的字段。
- 把 action 参数放到多个同义位置。

## CLI 单请求协议

frontend CLI 接受单个 JSON request，输出 JSON 或 XOUT。

要求：

- 机器可读输出只能出现在 stdout。
- log、debug、daemon lifecycle 信息写入 log 或 stderr。
- JSON parse 失败先返回 `INVALID_JSON` 相关错误，不猜测波形或设计问题。
- MCP xdebug 不暴露原生 envelope raw request；需要完整 `xdebug.v1` envelope 时使用原生 CLI，或在无 MCP 且必须经 LSF/Slurm 时使用 `xdebug_lsf` / `xdebug_slurm`。

## Stdio-loop 协议

路径：

- `src/api/stdio_loop.*`
- `xdebug/tests/session/test_stdio_loop_lifecycle.py`

用途：

- 长生命周期进程复用。
- MCP 与 SDK-free LSF/Slurm CLI 的内部 manager 可通过 stdio-loop 发送多条请求。

要求：

- 每条 request/response 必须保持边界清晰。
- session lost、child exited、transport failed 后 wrapper 不能继续复用旧 session。
- stdout/stderr 必须隔离，避免破坏 protocol framing。

## Frontend 到 Engine 协议

路径：

- `src/backend/engine_adapter.*`
- `src/engine/server.*`
- `src/engine/engine_query.*`
- `src/engine/session/client.*`
- `src/engine/session/session_transport.*`

流程：

1. frontend 根据 target/action 判定需要 engine，并在输出格式为 JSON 且存在 `routing` 时附加 `routing.output_format="json"`，避免 engine 侧冗余构建 XOUT 文本。
2. 对已打开的 `target.session_id` 普通查询，`EngineAdapter` 通过进程内 UDS/TCP/file transport 快路径直接复用既有 session endpoint 与 `limits.timeout_ms` deadline，免去每次请求的 helper fork+exec；对 `session.*` 生命周期或无 `session_id` 的直连资源查询则通过 `xdebug-engine` 子进程执行。
3. transport 层等待或连接已 ready 的 engine。
4. frontend 发送 compact IPC JSON action query。
5. engine service dispatch handler。
6. response 返回 frontend，按请求输出格式渲染给用户。

要求：

- ready、ping、query、quit 都要有 timeout 和日志。
- 子进程 crash 必须写 lifecycle log。
- transport 失败必须保留 endpoint、phase、errno/exception。

## UDS/TCP/File Transport

默认 transport 是 UDS。

- UDS：本机同用户优先，低开销。
- TCP：跨 namespace/container 或显式远程可达时使用。
- file transport：显式例外路径，依赖共享 session 目录，不作为环境失败的静默 fallback。
- UDS socket 以 0700 父目录 + umask 原子创建为 0600；socket 路径生成保证小于 104 字节（长临时目录回退 `/tmp`），server 对超长路径失败拒绝而不是截断。
- TCP 认证令牌仅通过子进程私有环境传递，server 启动时立即擦除并 unsetenv，不进入 argv；
  TCP 请求在 schema 校验前完成常量时间鉴权。
- UDS/TCP 请求读取与响应写回硬编码 30s 超时；accept 循环使用 `poll`，不受 `FD_SETSIZE` 限制；
  信号处理器只置停止标志，由主循环进入正常清理。

file transport 状态目录：

- `requests/`：client 发布的 pending request。
- `claims/`：worker claim 后的运行中 request。
- `responses/`：未读 response。
- `done/`：已完成历史。
- `failed/`：client_timeout、expired、stale_claim、invalid_request 等失败。
- `tmp/`：atomic write 临时文件。
- `heartbeat/`：worker liveness。

要求：

- agent 不直接写这些目录。
- 用户未明确要求时，不从 UDS/TCP 自动切到 file transport。

## MCP 边界

路径：

- `xverif_mcp/src/`
- `xverif_mcp/tests/`
- `xdebug/mcp/`

MCP 是 xdebug 的外层工具暴露，不是替代 xdebug 原生 schema 的 source of truth。

规则：

- MCP debug session open 后，query 使用 `session_id`。
- MCP adapter 参数必须映射到原生 xdebug public contract。
- MCP 全部工具组及状态修改、文件写入能力始终可用；工具 group/mutation/artifact_write 仅为描述元数据。
- MCP 不改写 xdebug/xcov action 输出路径，不注入 allow_absolute_path；下游保持原生路径合同。
- MCP 自身通用响应文件和 batch 输出相对 MCP cwd 解析；通用响应文件拒绝符号链接路径并使用同目录临时文件原子覆盖（追加模式用 O_NOFOLLOW），batch 仍执行输入冻结、上限和 no-clobber 发布。
- MCP `xverif_tools` 必须请求 native `actions` 的 `output.view="guide"` 并原样返回
  `data.guide`；MCP 层不重新拼接 action 描述或实施另一套长度门禁。
- MCP tests 覆盖 direct、stdio-loop、fake/real LSF、fake/real Slurm 等层级。

## SDK-free Wrapper 边界

SDK-free wrapper 面向没有 MCP 且必须经 LSF 或 Slurm 的场景。公开入口为
`xdebug_lsf` / `xcov_lsf`（LSF）与 `xdebug_slurm` / `xcov_slurm`（Slurm），
请求 envelope 与对应原生 CLI 完全相同；内部 manager、
UDS 和 stdio-loop 不作为用户入口。

规则：

- wrapper 不重新定义 action schema。
- wrapper 透明转发 `actions` 的 `args.output.view="guide"`；不增加 guide 专用 flag、
  pseudo action 或二次格式化。
- wrapper 不公开 `method/params`、server/client、socket 参数或 `--stdio-loop`。
- wrapper 不手写 xdebug file transport 内部目录协议。
- wrapper failure 必须保留底层 xdebug error context。
- 入口同目录的 `xverif_lsf.env.json` 及其 `bsub -env all`、远端环境指纹、
  manager 配置指纹只属于 SDK-free LSF。Slurm SDK-free CLI 环境由 `salloc` 继承，
  不读取该配置；MCP direct/LSF/Slurm 也不读取配置，不改变
  bsub argv 或 ready envelope 要求。
