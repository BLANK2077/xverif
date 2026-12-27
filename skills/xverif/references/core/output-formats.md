# XOUT 与 JSON 选择策略

XOUT 是 xverif 面向 AI/LLM 上下文效率设计的默认响应格式。它用领域化摘要、
证据行、源码窗口和紧凑表格减少 JSON 键名、引号、括号和重复层级带来的 token
开销。便于人读只是附带收益，不是 XOUT 的首要设计目标。

## 默认选择

- AI agent、MCP 查询和交互式 CLI 默认使用 XOUT。MCP 层 JSON 输出默认使用紧凑
  单行序列化；`xcov --stdio-loop` 采用单路负载传输（按请求 `payload_format` 仅返回
  `xout` 或 `json`，不重复同时传输两份）。
- XOUT 保留 action 定义的核心证据、错误和公开完整性状态，但不承担 JSON 的
  可逆编码或逐字段复制合同。
- transport sideband 可单独承载 request id、状态和 framing；不得向 native XOUT
  添加 `XOUT_BEGIN` / `XOUT_END`，也不得在 adapter 中反解析、重排或重编码正文。
- adapter 必须原样透传 native XOUT：不反解析、不重编码，禁止加入
  `XOUT_BEGIN/XOUT_END` transport markers。

仅在以下场景显式请求 JSON：

- 程序需要稳定字段编程，按字段名解析、排序、比较或持久化完整结构；
- 需要 action response schema 校验或 JSON round-trip；
- 需要读取 XOUT 未承诺投影的精确嵌套字段；
- 用户明确要求 JSON。

不要从 XOUT 的缩进或表格反解析 JSON，也不要把“不可逆”解释成“AI 应优先
JSON”。需要更多证据时，先按 action schema 调整查询范围、line limit、verbose
或 export 参数；不要仅为避免阅读 XOUT 而切换格式。

## LogicValue 紧凑规则

- 无论是 XOUT 还是 JSON，已知值（不含 X/Z 且有效）均直接输出真实位宽的紧凑
  SystemVerilog literal 字符串，例如 `"8'h8f"`、`"8'h0"`；不重复包装
  `{"value":...,"known":true}`，也不重复输出可由 literal 推导的 `width` 或 `bits`。
- 显式指定 `bin` 或 `dec` 时服从请求。十进制无法表达逐 bit X/Z 时改用二进制
  literal，并在异常对象中附简短的 requested/effective 说明。
- 只有含 X/Z 或无效采样时，JSON 才使用对象形态（`{"value":...,"known":false,"has_x":...,"has_z":...}`
  等）；XOUT 对十六进制含 X/Z 值补充逐 bit 诊断，例如 `8'hx bits=x01x_x10x`，不再重复
  `has_x`、`has_z` 或 `width`。
- 无法解析的采样不是真实 X/Z：点级 action（`value.at`、`signal.changes`）返回
  `status="invalid_value"` 且不带 `value`；必须携带值对象的路径用
  `valid:false` + `error` 标记，`has_x`、`has_z` 保持 false。
- 成功的 `value.at` XOUT 使用 action header 和 `values` 矩阵；完整
  `summary`、`entries`、`samples` 保留在 JSON response 中。

## 第一段读取规则

- action header 后的第一个 section 是首段，但首段不强制命名为 `summary`。当 summary
  只重复下一段的完整领域对象时，可以省略 summary，由 `config`、`stream`、`values`
  等领域 section 直接成为首段。
- 首段只承诺当前结论所需的对象身份、直接结果、继续操作入口、查询语义和完整性证据；
  不逐字段复制 JSON summary，也不重复可由保留字段直接推导的同义值。
- export 类 action 的首段应给出 response 已发布的 canonical output path；session
  open/doctor/close 应给出目标 session identity。不要从 request 猜测路径或 session。
- `requested_range`、`scanned_range` 在首段紧凑显示为 `begin..end`；嵌套 output 字段
  使用 `output.path`、`output.meta_path` 等点号名称。这些只是 XOUT 投影，不改变 JSON。
- 不要依赖固定的首段字段全集或固定的 `summary:` 标题解析 XOUT；需要稳定字段编程时
  显式请求 JSON。

## 完整性

完整性字段采用稀疏语义：当扫描与分析完整且未截断时，省略 `scan_complete`、
`analysis_complete`、`response_truncated` 和 `truncation_scopes`，仅保留
`total_count` 与 `returned_count`；只要存在未完成或截断，就必须显式输出
`scan_complete=false`、`analysis_complete=false` 或 `response_truncated=true` 及非空
`truncation_scopes`。无论选择 XOUT 还是 JSON，都必须读取这些完整性状态。XOUT
renderer 不得私自隐藏 action 已返回的行；action 自身通过公开合同决定分析和响应边界。
首段可以省略重复计数，但不能省略会改变结论可信度的 incomplete/truncated 状态及其 scope。
