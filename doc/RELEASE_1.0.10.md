# xverif 1.0.10

发布日期：2026-12-15

## 主题

收口 action 参数错误合同：统一 xdebug/xcov 的 schema 与 handler 错误字段、XOUT/JSON
投影、最小正确示例与路径/资源诊断，并让 MCP 层保留工具级结构化错误。

## 主要变更

### xdebug 错误合同

- schema 校验错误统一返回 `code/message/recoverable/error_layer`，按需附
  `invalid_arg/expected/received/received_type/available_values/did_you_mean/`
  `required_any_of/mutually_exclusive/requires/correct_example/validation_issues/`
  `issue_count/issues_truncated/next_actions/missing_name/missing_resource` 等字段；
  支持精确叶子路径、动态 key 转义、自然语言错误消息与条件约束规则。
- request parser 与 stdio-loop 对非字符串字段和异常路径提供结构化安全错误；
  session/transport 健康错误补齐 `cause_code/health_status/next_actions`。
- `session.open` 在进入 engine 前校验 `.daidir` 后缀/目录与 FSDB 资源；
  会话模式不匹配返回 `SESSION_MODE_MISMATCH` 及 `available_values/next_actions`，
  不再泄漏 internal helper schema 或 `routing.*` 字段。
- `trace.driver/trace.load` 的 `role` 明确为自由文本精确过滤，未匹配返回
  `NO_TRACE_MATCHES` warning；`waveform.cursor.*` 补齐名称 pattern 与
  `CURSOR_NOT_FOUND` 结构化字段。
- stream export/query/validate 共用时间区间校验；协议/APB/AHB/AXI 配置加载、
  stream.query、verify.conditions、cursor 等 handler 的语义错误补齐精确参数路径。
- 正确示例统一由 request schema 的 `x-correct-example` 生成最小合法请求骨架，
  避免在错误中重复大段默认配置；`schema_path` 仅保留在 JSON 调试响应，XOUT 不展示。

### XOUT、文档与 handler 收敛

- XOUT error 补齐 `received_redacted/mutually_exclusive/requires/issue_count/`
  `issues_truncated` 等字段；batch 失败子项展开结构化 error 与 validation_issues
  摘要，全成功 batch 保持紧凑表格。validation_issues 默认最多 5 条并保留总数与截断标记。
- 新增 `handler_error_normalization` 兼容层承接旧 message-only handler 的补充字段，
  将 `engine/server.cpp` 中的消息子串推断移出并对未知字段/旧分支加测试约束。
- 同步 xdebug/xcov README、action reference、schema-validation、coding-standards、
  action-development 与 capabilities skill 的错误字段合同。

### xcov

- `INVALID_JSON` 输出 `detail.line/detail.column/detail.cause`；
  未知 action 与 `schema` 查询未知目标返回 `did_you_mean/next_actions`。
- request schema 增加 `x-correct-example`，错误对象同时携带
  `correct_example` 与 `detail.correct_example`；schema 校验器支持受控
  `x-json-value` 节点。
- `session.open` 的 `args.name` 改为 schema 必填；
  `CONFIRMATION_REQUIRED`、`EXCLUSION_NOT_OWNED`、`IO_ERROR` 补齐
  `path/expected/owned_count/kind/cause/next_actions` 等细节。
- 重新导出 `schemas_data/v1` 下的 request/response schema 与 manifest。

### MCP

- `run_xout` / loop session 对 xdebug/xcov exit=1 的合法 error XOUT 保留结构化
  错误字段与原始 XOUT，不再归一为 `XVERIF_CLI_FAILED`；XOUT framing 允许 error header。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、
  `xloc`、`mcp_ssh` 以及 xdebug tool version 统一升级到 `1.0.10`。

## 验证

- xdebug/xcov 全部 schema 生成、兼容性、示例与错误合同检查通过。
- xdebug/xcov 原生程序构建通过；`xdebug.stream_differential_tool` fixture 重新准备通过。
- 最终全仓回归（host）：
  `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression -n auto`
  **2026 passed，0 failed**（约 538s）。
- 版本号变更提交前重新构建 xdebug/xcov，并运行 `xdebug.static`、`xcov.unit`、
  `xverif_mcp.unit` 验证。
- 本次发布未执行 nightly gate。
