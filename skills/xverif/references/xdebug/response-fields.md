# xdebug response 字段约定

精确 response 字段以选定 action 的 checked-in response schema 为唯一合同。不要把
另一个 action 的 summary/data 形状投射过来，也不要从 XOUT 排版反推 JSON。

## 公共 envelope

- `api_version` 固定为 `xdebug.v1`。
- `ok` 表示 action 是否成功。
- `action` 必须与请求 action 相同。
- 顶层已退役 `meta`、`tool` 与空默认数组；`request_id` 仅在请求显式传入时回显。
- 成功响应按 action schema 提供 `summary` 与 `data`（以及有 session 时的 `session`），省略 `error`；
  错误响应省略 `summary`/`data`/`session`，直接在扁平 `error` 对象上提供 `code`、`message`、
  `recoverable`、`error_layer` 及按需提升的可恢复诊断字段（无嵌套 `error.details`）。所有对象默认关闭未知字段。

## 完整性字段

产生扫描、分析或有界 collection 的 action，采用稀疏完整性合同：完整且未截断时省略布尔标记和空
`truncation_scopes`，仅在未完成或裁剪时显式输出：

- `scan_complete`：仅未到达数据源终点时输出 `false`（缺省即完整）；
- `analysis_complete`：仅未完成合同定义的分析时输出 `false`（缺省即完整）；
- `response_truncated`：仅返回只携带 collection 子集时输出 `true`（缺省即未截断）；
- `total_count`：完整 collection 的 item 数；
- `returned_count`：实际返回 item 数；
- `truncation_scopes`：仅未完成或裁剪时输出，列出受影响的业务范围。

不得重新引入裸 `truncated` 或单字符串 `truncation_scope`。业务
`status:partial`、`missing`、`unknown` 不替代上述完整性事实。

## LogicValue

JSON 对已知值（无 X/Z 且有效）直接标量化为带真实位宽的紧凑 SystemVerilog literal 字符串
（例如 `"8'h8f"`）；仅当值含 X/Z 或采样无效时才返回 `LogicValue` 对象（`{"value":..., "known":false, ...}`）。
XOUT 同样使用按真实位宽渲染的紧凑 literal，并在十六进制含 X/Z 时附 `bits=...`。
默认 hex，显式 `value_format=bin|dec` 时服从请求；decimal 遇逐 bit X/Z 时 effective
format 为 binary。不要从 literal 字符长度猜测原始信号宽度。

`value.at` 的 `signal/list/apb/stream/axi` selector 恰好一个；`time` 或 `times`
恰好一种。XOUT 只投影 action header、必要采样上下文和 values 矩阵，完整
summary/entries/samples 留在 JSON。时钟采样上下文（`clock_context` / `sampling`）已扁平化，
不再输出冗余 `sample_time_semantics` / `time_semantics` 样板说明。

## 时间偏移字段

点查类 action（`value.at`、`verify.conditions`、`expr.eval_at`、
`trace.active_driver`、`trace.active_driver_chain`、`trace.x_origin`）可带
`args.offset`；`value.at`/`verify.conditions`/`expr.eval_at` 还可带
`args.entry_offsets`（键为返回 entry 的 alias 或信号路径）。

- `unit:"cycle"`（推荐）按 `clock` + `edge` 的沿 rank 计数，`|cycles|<=512`；
  `unit:"time"` 用 `duration` 绝对时间并夹取到 FSDB 范围。
- 偏移只改实际读取时刻 `origin_time`，不改响应 `time` 锚点。
- 仅当 δ≠0 时出现：ok cell 的 `origin_time`、表达式条目的 `origin_times`
  （alias→r）、`clamped:true`、`summary.offset`。默认响应字段不变。
- `summary.offset.discouraged=true` 表示 `unit=time` 且请求带 clock 上下文；
  应改用 cycle 偏移。
- 区间扫描（`signal.statistics` clock 模式、`counter.statistics`、协议、`event.*`、
  `stream.*`、`window.verify`）也使用 strict 判沿，与点查一致：x/z 时钟上的
  `x→1` 不计 posedge。
- cycle 偏移越界返回 `OFFSET_OUT_OF_RANGE`，不会静默 clamp；`before_first`
  表示读取时刻早于该信号首个值变。

## expr.normalize

expr-only 分支的 `summary.source` 为 `deterministic_syntax_parser`，
`summary.confidence` 为 `syntax_validated`。它只证明表达式已由确定性 parser 验证，
不代表结合 design resource 验证了信号存在性或赋值语义。

## Trace、协议与高行数动作稀疏合同

- `trace.active_driver` / `trace.active_driver_chain` 必须区分 resolved、control-only、
  unresolved 和 ambiguity evidence。
- `trace.x_origin` 区分 query time、连续 X onset 和 active-driver time；深度或预算停止
  时保留 frontier 与完整性证据。`x_mask` 保留在 `data.query` 与 `depth_frontiers`，
  省略 `chain.current` 与 `hops[]` 中的重复 `x_mask` 及单元素 `hop.signal_path`，
  `chain.origin` 精简为 `{kind, reason, evidence_status}`。
- APB / AHB / AXI 事务统一使用 `direction: "read"|"write"`（已退役 `is_write` 与 `type: "WR"|"RD"`）。
  异常/非默认标记稀疏化：APB/AHB `has_error`、AHB `wait_cycles`（>0）与非单拍 `beat_index`/`burst_length`、
  AXI `response_dependency_violation`/`crosses_4kb`/`is_unaligned`/`is_narrow`（仅 `true` 时输出）、
  AXI `expected_beat_count`（仅 `!= beat_count` 时输出）与 beat `last`（仅异常时输出）；
  未知的 `security`/`privileged`/`instruction` 省略；AXI `address`/`data`/`response` 不再重复常量 `channel`。
  `axi.analysis` 省略 `definitions` 样板并按 `direction` 省略冗余单向分解；`axi.request_response_pair` 省略
  `pairing_rule`；`axi.outstanding_timeline` 省略可由 delta 推导的 `read_event`/`write_event`；
  `{apb,ahb,axi}.statistics` 仅在 `unresolved_transaction_count > 0` 时输出 `data.notes`。
- Stream 事务行省略常量 `vld`/`rdy`/`bp` 与默认值（`transfer: true`、`sop: false`、`eop: false`、
  `stall: false`、非 packet `beat_index`）；Stream packet 省略重复 `first_fields`/`last_fields` 及空的
  `tail`/`packet_stable_fields`/`packet_stable_mismatches`。
- 非协议去重：`scope.roots` 省略重复 `wave_roots`/`design_roots`；`scope.list` 省略空桶数组与空
  `include_patterns`/`exclude_patterns`；`list.load` 省略重复 `lists` 与常量 `status:"ok"`；`actions` JSON
  省略重复 `modes` 与空 `filters`（XOUT 仍按类别分组）；`expr.normalize` 从 `assignment` 移除重复
  `rhs`/`rhs_signals`；`signal.statistics` 时钟模式仅对 1-bit 信号输出 `low_cycles`/`high_cycles`/`high_ratio`/`activity`。
- Stream、AXI、AHB、APB response 的其余字段仍按各自 schema 解读；不能将一种协议的 count、time 或 status 名称套到另一种协议。

## XOUT

XOUT 是 token-efficient、action-specific 的核心证据投影。adapter 原样透传 native
正文，不反解析、不重排、不重编码，也不添加 `XOUT_BEGIN` / `XOUT_END`。
需要稳定字段编程、schema validation 或未投影嵌套字段时请求 JSON。
