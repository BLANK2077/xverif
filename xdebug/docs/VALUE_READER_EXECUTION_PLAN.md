# 取值中间件 SignalValueReader 实施计划（S0–S4 一次落地，分阶段验收）

> 依据：`xdebug/docs/VALUE_READER_MIDDLEWARE_PLAN.md`（评审稿 v5，机制已冻结）。
> 本文件是执行与验收基线。
> 执行方式：在当前工作树内按阶段顺序实施，每阶段先构建、再跑该阶段验收；任一阶段验收不过即停止并报告，不带病进入下一阶段。全部阶段通过后统一回报证据与提交结果。
> 执行状态：S0–S4 已完成并按阶段提交（C4–C8）；后续 S5 扫描/变更流收口由 C9–C12 完成，1.0.7 修复扫描性能回归。以下为当时的验收基线。

## 1. 目标与成功标准

把 xdebug 所有"读一个值"的点查路径收敛到 `xdebug/src/waveform/io/` 下的 `SignalValueReader`，支持请求级与逐条目时间偏移，**无值缓存**，默认（δ=0）行为逐字节不变。

成功标准：

1. **S0**：全量构建通过；42 个 C++ 单测全绿；搬迁前后目标 `.o` 哈希一致；旧 `waveform/server/fsdb_*` include 残留为 0。
2. **S1**：io 层纯逻辑单测 + 边沿语义 fixture 用例全绿；`strict`/`level1` 语义、边界状态、乱序访问全部有测试固化。
3. **S2**：6 个点查 action 支持 `args.offset` / `args.entry_offsets`；δ=0 响应与变更前 golden 逐字节一致；δ≠0 输出 `origin_time`。
4. **S3**：`@±Kcycle` 改为一次 `EdgeIndex` 定位 + rank 运算；现有 cursor 用例全绿；`x/z` 时钟上的语义变更（level1→strict）有显式基线。
5. **S4**：5 处 `ClockSampleSpec` 解析收敛为 1 套；相关配置/action 用例全绿；所有生成一致性检查 `--check` 退出 0。
6. **提交**：先提交规划文档；每个阶段一个中文提交，独立可构建、可回滚；不把无关脏改动混入。

## 2. 仓库现状核查（实测，作为计划基线）

| 项 | 实测结果 |
|---|---|
| 搬迁面 | `fsdb_scan_utils.h/.cpp`、`fsdb_value_reader.h/.cpp` 现位于 `xdebug/src/waveform/server/`；**49 行 include / 41 文件**（含 `../server/` 相对形式；设计文档写 46/39，是影子树口径）；`Makefile` **7 行 / 12 处**对象引用 |
| 目标目录 | `xdebug/src/waveform/io/` 不存在 |
| 语言标准 | 仓库为 `-std=c++11`（`mk/common_flags.mk`），**设计文档里的 `std::span`/C++17 写法不可用** |
| 单测 | `tests/unit/*.cpp` 42 个；`testinfra/leaf/run_xdebug_cpp_units.py` 硬编码 42 个二进制名，且须与 Makefile 同步 |
| 工具链 | Verdi/NPI `X-2025.06-SP1`、VCS 可用；实测 `session.open` + `value.at`（raw 与 clock_sampled）在本机成功 |
| Fixture | `xdebug.ai_complex_wave`、`stream_v1`、`active_driver`、`npi_fsdb_sva`、`apb_vip`、`axi_vip` 已有缓存；`xdebug.edge_semantics` 尚不存在，需新建 |
| 构建状态 | 现有产物 build_id 早于当前 HEAD，S0 前必须先做一次完整基线构建 |
| 门禁基线 | `pytest --xverif-gate fast`：734 passed / 1 failed；失败项为 `test_repository_has_no_machine_specific_local_paths`，由未跟踪文件 `doc/FSDBREPORT_PARAMETER_ANALYSIS_2026-12-06.md` 触发，与本次无关，不修改该文件 |
| 工作树已有改动 | VF（`+fsdb_vf`）功能：`testinfra/catalog.v1.yaml`、`testinfra/fixtures.v1.yaml`、`ai_complex_wave`/`axi_vip_real` 的 Makefile 与 TB、`tests/synthetic/test_vf_switch.py`、`doc/agents/xdebug/tests.md`；游标修复：5 个 `waveform_cursor_*.cpp` + `tests/contract/test_action_contract.py`；另有公众号/fsdbreport 文档 |

## 3. 关键决策与对冻结文档的修正（批准本计划即批准以下条目）

| # | 决策 | 理由 |
|---|---|---|
| G1 | C++11 接口：用 `const std::vector<Entry>&` / 指针+长度替代 `std::span`，不用 `std::optional`/`string_view` | 仓库标准为 C++11 |
| G2 | 读取策略：`r ≥ 上次位置` 时最多前进 **8 个 value change** 后回退到 `goto_time` seek；否则直接 seek；`stream()` 单调推进 | 与设计文档 F1 的 k≈4–5 拐点等价（seek≈0.7 µs，单步≈0.09 µs），无调用者可见策略开关 |
| G3 | `io/` 只依赖 `core/` 与 NPI；JSON 解析不放进 `io/`，统一解析器留在 `waveform/common/clock_sampling`（S4） | 遵守层约束，避免 io 依赖 `json.hpp`/动作层 |
| G4 | **不实现** `XDEBUG_VALUE_READER=legacy\|new` 运行时双路径；改用"变更前 golden 响应基线 + δ=0 逐字节 diff"证明等价 | 双路径长期维护成本高且易漂移；等价性由基线 diff + 现有测试共同证明 |
| G5 | `list.export` **不支持** `offset`（schema 不公开，传入即报未知参数）；`list.first_change` 同样不支持 | 两者是"扫描锚点/批量时间序列"语义：offset 会改变锚点集合而非仅移动读取时刻，设计文档未定义、实现会让行集失真；点读由 `value.at --list` 覆盖 |
| G6 | `entry_offsets`（对象：条目 key → offset）作为 `args.offset` 的逐条目覆盖；key 为返回条目 key（协议/stream 为 alias，signal/list 为信号路径），未列出的条目继承 `args.offset` | 设计文档要求"每个信号独立偏移"，而 D2 只给单对象、R4 禁止入存储；这是不破坏 R4 的输入形式 |
| G7 | `clamped` 用 `status:"ok"` + 可选 `clamped:true` 表达；`before_first` 用非 ok status；cycle 偏移越界是 **handler 错误** `OFFSET_OUT_OF_RANGE`，不是 cell status | 保持既有"ok 必带 value"消费习惯；越界是请求级错误，fail-fast 更可诊断 |
| G8 | `edge_semantics` 只对 point-query（`value.at`、`verify.conditions`）公开（`strict` 默认 / `level1` 兼容）；扫描类 action 固定 strict，不公开该参数 | 只有 `ClockPointSampler` 受其影响；公开对扫描类无效的参数违反"参数必须生效"规则 |
| G9 | 设计文档 D3 中的 **event / 协议事务 `origin_times` 本批不交付**，也不添加不可达 schema 字段 | S0–S4 没有"分析器取值路径 + 逐信号偏移"输入合同；先加字段会形成死合同。留待后续分析器迁移阶段 |
| G10 | 同刻多 VC：`goto_time` 取最后一条；`Before` 模式保持现有的单步 `goto_prev`（不额外循环），与 legacy 逐字节一致 | 现网语义即如此；改动会破坏 δ=0 一致性 |
| G11 | 数值信号取值固定 `npiFsdbBinStrVal`，仅对 String/Real 等 BinStr 不可读的自然格式使用 `vct_value_format` 结果；radix 随 cell 返回 | 保留 F5 对 string 信号的修复，同时保证数值信号与 legacy 逐字节一致 |
| G12 | `negedge` 忽略 `sample_point` 保持现状并写进文档为冻结语义 | 现有代码注释已声明是有意设计 |

## 4. 分阶段实施

### 第 0 阶段｜提交整理（先提交规划）

1. 新增 `xdebug/docs/VALUE_READER_EXECUTION_PLAN.md`（本计划正文）。
2. 提交 **C1**：`xdebug/docs/VALUE_READER_MIDDLEWARE_PLAN.md` + 上述执行计划，提交信息 `docs(xdebug): 提交取值中间件设计与分阶段实施计划`。
3. 整理工作树既有改动并提交（不改内容，只分组；先跑验证再提交）：
   - **C2** VF 功能：`testinfra/catalog.v1.yaml`、`testinfra/fixtures.v1.yaml`、`xdebug/testdata/waveform/ai_complex_wave/{Makefile,tb/ai_complex_top.sv}`、`xdebug/testdata/waveform/axi_vip_real/{Makefile,manifest.json,tb/axi_vip_fixture_top.sv}`、`xdebug/tests/synthetic/test_vf_switch.py`、`doc/agents/xdebug/tests.md`；先 `XVERIF_TEST_EXECUTION_ENV=host pytest --xverif-prepare xdebug.ai_complex_wave_vf` 并跑 `--xverif-suite xdebug.vf_switch`，失败则不提交并报告。
   - **C3** 游标修复：5 个 `xdebug/src/engine/service/actions/waveform/waveform_cursor_*.cpp` + `xdebug/tests/contract/test_action_contract.py`；跑 `--xverif-suite xdebug.contract` 后提交。
   - 提交信息分别为 `feat(xdebug): 支持 +fsdb_vf 分段波形与 fixture/suite 契约`、`fix(xdebug): waveform.cursor.* 省略可选参数时按空对象执行`。
   - `doc/wechat_*`、`doc/FSDBREPORT_PARAMETER_ANALYSIS_2026-12-06.md` 保持未提交（最后一个会触发静态检查失败，是否处理由用户决定）。
4. 之后工作树干净部分才允许进入 S0；S0 会修改 C3 涉及的 5 个文件（仅 include 行），所以 C3 必须先落地。

### S0｜搬迁与断环

**新增**
- `xdebug/src/waveform/io/fsdb_scan_utils.{h,cpp}`（内容平移，符号名不变；删除无调用者的 `SampleCache`）
- `xdebug/src/waveform/io/fsdb_value_reader.{h,cpp}`（内容平移，`logic_value.h` 保持 `core/value/logic_value.h` 形式）

**删除**
- `xdebug/src/waveform/server/fsdb_scan_utils.{h,cpp}`、`fsdb_value_reader.{h,cpp}`

**修改**
- 41 个文件的 include：`waveform/server/fsdb_*` → `waveform/io/fsdb_*`；`../server/fsdb_*` → `../io/fsdb_*`；同目录 `"fsdb_*.h"` 不变
- `xdebug/Makefile`：2 行源文件路径 + 5 条单测链接行的 10 处 `.o` 路径（共 7 行 / 12 处）
- `doc/agents/xdebug/architecture.md`：层图加入 `waveform/io/`（只依赖 `core/`），说明 `common` 可依赖 `io`

**验收**
- `make -C xdebug -j8 all` 退出 0
- 基线构建后快照 4 个目标 `.o` 的 sha256；搬迁重建后逐个相等（无 `-g`，代码生成不变）
- `grep -rn 'waveform/server/fsdb_\|\.\./server/fsdb_' xdebug/src` 为 0
- `XVERIF_TEST_EXECUTION_ENV=host ... pytest --xverif-gate regression --xverif-suite xdebug.cpp_unit` 42/42
- `pytest --xverif-gate fast --xverif-suite xdebug.static` 全绿

**提交 C4**：`refactor(xdebug): 搬迁 FSDB 取值原语到 waveform/io 并删除死代码 SampleCache`

### S1｜读取中间件、游标池与边沿索引

**新增**
- `xdebug/src/waveform/io/offset.{h,cpp}`：`Offset`（`unit/cycles/ticks/clock/edge`）、`offset_key`、`offset_is_identity`、`offset_discouraged`
- `xdebug/src/waveform/io/edge_index.{h,cpp}`：`WaveEdge`、`EdgeSemantics{Strict,Level1}`、`EdgeIndex`（增量双向物化，`std::deque` + 二分，测试可用时间数组直接构造）、`EdgeIndexCache`
- `xdebug/src/waveform/io/cursor_pool.{h,cpp}`：`(path, offset_key) → OffsetCursor`（`VctHandle`、自然格式、`prime()`、`seek/advance`、`read` 立即拷贝）
- `xdebug/src/waveform/io/signal_handles.{h,cpp}`：`path → handle/宽度/聚合根/first-last change` 缓存（F7）
- `xdebug/src/waveform/io/value_reader.{h,cpp}`：`Entry/Cell/Row/ReadMode/CellStatus`、`read_one/read_row/stream`、`warm_up`、`ReaderStats`
- `xdebug/tests/unit/test_value_reader.cpp`
- `xdebug/testdata/waveform/edge_semantics/{Makefile,tb/edge_semantics_tb.sv}`：`clk`（0 起）、`clk_gated`（含长 gap）、`clk_x`（0→1→x→1→0）、`clk_high0`（t0 即 1）、数据信号
- `xdebug/tests/synthetic/test_value_reader.py`

**修改**
- `xdebug/src/waveform/common/clock_sampling.{h,cpp}`：新增 `EdgeSemantics`、`ClockSampleSpec.edge_semantics + has_edge_semantics`；`ClockPointSampler`/`ClockSampleTimeResolver` 三列共用同一 `EdgeIndex(semantics)`；`ClockValueReader::read_current/read_before` 内部改走 reader（顺带消除单元素 `vec_value_at` 的 8.5× 慢路径）
- `xdebug/src/waveform/common/clock_sampling_response.cpp`：`edge_semantics` 仅在显式提供时出现在 clock_context
- `xdebug/src/engine/service/actions/waveform/clock_point_query.{h,cpp}`、`value_at.cpp`、`verify_conditions.cpp`、`waveform/server/service/signal_analysis.cpp`：请求级复用同一个 `SignalValueReader`（避免每个时间点重建）
- `xdebug/Makefile`：新增 io 源文件与 `test_value_reader` 单测目标
- `testinfra/leaf/run_xdebug_cpp_units.py`：加入 `test_value_reader`
- `testinfra/fixtures.v1.yaml`：新增 `xdebug.edge_semantics`（builder `make run RUN_DIR={resources}/out`，输出 fsdb + daidir，probe 同现有模式）
- `testinfra/catalog.v1.yaml`：新增 suite `xdebug.value_reader`（pytest，fixtures `[xdebug.ai_complex_wave, xdebug.edge_semantics, xdebug.active_driver]`，capabilities `[child_process, npi, fsdb, daidir]`）

**实现要点（F2–F8）**
- 严格按有符号 64 位计算 `r`；负偏移先做范围判断，禁止无符号回绕
- `before_first` 用 `vc_time > r` 判定；不打返回码主意
- 推进终止于"最后一个 ≤ r"的 VC；同刻取最后一条
- `vct_value` 立即拷贝；`vct_value_format` 只用于 string/real（G11）
- EdgeIndex 按沿 rank 计数，gap 不影响 rank；越界显式失败
- `prime()` 首次定位后读一次，承接 F8 的惰性解压
- 每个推进循环、`seek` 前后、每行回调前调用 `xdebug_core::request_deadline_checkpoint()`

**验收**
- `xdebug.cpp_unit` 全绿（含新单测：offset key/符号/边界、EdgeIndex strict vs level1、gated rank、乱序回退、自适应策略回退、`before_first`）
- `XVERIF_TEST_EXECUTION_ENV=host pytest --xverif-prepare xdebug.edge_semantics` 成功
- `--xverif-suite xdebug.value_reader`：`clk`/`clk_gated`/`clk_x`/`clk_high0` 上的 strict/level1 沿集合与硬编码期望一致；`value.at --clock --edge posedge --sample_point before` 的 before/middle/after 锚点来自同一边沿集合（`x→1` 时 `requested_target_edge_hit=false` 且 before 锚点不再是该时刻）
- `--xverif-suite xdebug.contract` 全绿（δ=0 行为不变）

**提交 C5**：`feat(xdebug): 新增 SignalValueReader 中间件与统一边沿索引`

### S2｜点查类 action 接线与 offset 合同

**范围**：`value.at`、`verify.conditions`、`expr.eval_at`、`trace.active_driver`、`trace.active_driver_chain`、`trace.x_origin`（`list.export`/`list.first_change` 按 G5 不支持 offset）。

**C++ 修改**
- `clock_point_query.{h,cpp}`：新增 offset 解析（结构化对象 + 逐条目覆盖），与 `ClockSampleSpec` 解析共用校验
- `value_at.cpp`：`observed` 键改为 `(path, offset_key)`；`parse_times` 内部按 `t` 排序、按原序回填；每 cell 输出 `origin_time`（δ≠0），表达式 cell 输出 `origin_times`（依赖 alias → r，仅偏移依赖）；`summary.offset` 回显
- `verify_conditions.cpp`：`signals` 逐 alias 套用 offset；`summary.origin_time` + `summary.offset`
- `signal_analysis.cpp`（`ai_expr_eval_at`）：offset + `origin_time`
- `combined/active_trace_{common.h,service.cpp,chain.cpp}` 与 `engine/service/actions/combined/trace_*.cpp`：读取时刻用 `r`，锚点/`active_time` 不变；值证据对象新增可选 `origin_time`；`summary.offset`
- 所有读取改走 `SignalValueReader`（`ClockValueReader` 继续作为薄封装保留，供尚未迁移的旧路径使用）

**合同/生成器/示例**
- `tools/sync_runtime_request_schemas.py`：新增 `offset`、`entry_offsets`、`edge_semantics` 三个 arg schema 与 6 个 action 的 consumer contract
- `tools/sync_response_schemas.py`：`value.at` ok/expression cell、`verify.conditions`、`expr.eval_at` 的 `origin_time(s)`/`clamped`/`offset`；`clockContext.edge_semantics`
- `specs/non_sampling_response_contracts.py`：`trace.*` 证据对象的 `origin_time`
- `tools/sync_action_schema_hints.py`：三个参数的中文说明
- `specs/actions/actions.yaml`：6 个 action 的 description/use_when/arg notes（schema_revision 随之更新）
- 重生成并提交所有 checked-in schema、`engine.request.manifest.json`、`generated_action_metadata.inc`、`generated_help_text.inc`
- `examples/requests|responses`：`value.at.offset`、`value.at.entry_offsets`、`verify.conditions.offset`、`expr.eval_at.offset`、`trace.active_driver.offset` 成对示例

**行为规则**
- 偏移只改读取时刻 `r = R(t, δ)`，不改锚点 `t`、边沿时间、事务时间、`events[].time`
- `unit=cycle`：`r = edge[index_of(t) + K]`，`|K| ≤ 512`，越界 `OFFSET_OUT_OF_RANGE`
- `unit=time`：`r = t + ticks`，夹取到 `[file_min, file_max]` 并置 `clamped`；`unit=time` 且请求含 `args.clock` 时回显 `discouraged/suggestion`
- `offset` 缺省为无偏移；`entry_offsets` 的未知 key 报 `INVALID_ARGUMENT` 并列出可用 key
- 表达式条目引用的依赖沿用该依赖自身 offset；同一依赖被两种 offset 引用时，各 cursor 独立

**δ=0 等价证明**
- 在 S1 之前采集 golden：对 6 个 action × 4 个 fixture 的固定请求集输出 JSON，剥离 `tool/build_id`、`session`、`request_id` 后存 `tmp/value_reader_baseline/`；S2 完成后重放并 diff，要求 0 差异（`clk` 类 fixture 上 S1 的 before 列语义不变）

**验收**
- 上述 golden diff = 0
- 新 suite 用例：cycle ±、time ±、clamp、同信号两次请求两种偏移、list 逐条目偏移、`before_first`、同刻多 VC、乱序 `times`、deadline 取消、非法组合（cycle 缺 clock、`|K|>512`、time 偏移带 cycles、`entry_offsets` 未知 key）
- `xdebug.contract`、`xdebug.static`、`xdebug.synthetic_existing`、`xdebug.stream`、`xdebug.active_semantics`、`xdebug.trace_x_xprop`、`xdebug.active_zero_evidence` 全绿
- 6 条生成/校验命令全部退出 0（见 §6）

**提交 C6**：`feat(xdebug): 点查 action 支持时间偏移与 origin_time 证据`

### S3｜游标书签 `@±Kcycle`

**修改**
- `xdebug/src/waveform/io/offset.{h,cpp}`：新增纯函数 `resolve_cycle_rank(EdgeIndex&, base, K, out)`（一次 `index_of` + rank，越界返回明确错误）
- `xdebug/src/waveform/server/service/context.cpp`：`resolve_cycle_offset` 改为取 clock handle → `EdgeIndexCache` → `resolve_cycle_rank`；保留现有 `TIME_OUT_OF_RANGE` 错误语义
- `clock_sampling.{h,cpp}`：删除已被 EdgeIndex 取代的 `ClockEdgeCursor` 使用；若全仓无引用则在 S3 删除该类

**行为变更**：`@±Kcycle` 由 level1 改为 strict（设计文档 R10/D9 的唯一有意变更）；在 `clk_x`/`clk_high0` fixture 上显式断言前后差异。

**验收**
- `xdebug.contract` + `xdebug.session` 中 cursor 用例全绿
- 新用例：`@c0`、`@c±1cycle`、`@c±100cycle`（gated clock 上按沿 rank，不按时间换算）、越界错误
- 单测用注入的 `EdgeIndex` 断言：定位调用 1 次、向后步进 ≤ |K| 且不再逐点 `goto_time`

**提交 C7**：`perf(xdebug): 游标 cycle 偏移改用边沿索引单次定位`

### S4｜采样参数解析统一

**修改**
- `xdebug/src/waveform/common/clock_sampling.{h,cpp}`：新增 `parse_clock_sample_fields(const Json&, owner, SamplePointPolicy, require_clock, ClockSampleSpec&, error)`，统一 legacy 字段拒绝、`edge` 默认、`sample_point` 校验与策略（`RejectForNegedge` / `Allow`）
- 5 处改为委托：`engine/.../clock_point_query.cpp`、`waveform/service/config_support.cpp`、`waveform/stream/stream_config.cpp`、`engine/.../event_export.cpp`、`waveform/server/service/signal_analysis.cpp`
- `edge_semantics` 解析并入统一函数（仅 point-query 允许）

**约束**：只统一"解析与校验"，不改编排、分组、判沿；各 action 的错误码/错误消息前缀保持可读且一致，若 contract 测试断言了具体文案则同步修正测试。

**验收**
- `xdebug.contract`、`xdebug.static`、`xdebug.stream`、`xdebug.counter_statistics`、`xdebug.xif_event`、`xdebug.ahb_vip`、`xdebug.apb_vip`、`xdebug.axi_vip` 全绿
- 5 处入口的非法输入矩阵（legacy 字段、非法 edge、negedge+sample_point）行为与 S3 前一致（新增字段除外）

**提交 C8**：`refactor(xdebug): 统一 clock sample spec 解析与校验`

## 5. 公共 API / 数据流变更（汇总）

- 请求新增（均为可选，默认不出现）：`args.offset`、`args.entry_offsets`（value.at / verify.conditions / expr.eval_at）、`args.offset`（trace.*）、`args.edge_semantics`（value.at / verify.conditions）
- 响应新增（仅在提供偏移时出现）：`origin_time`（cell / summary / trace 证据）、`origin_times`（表达式条目依赖）、`clamped`、`summary.offset`、`clock_context.edge_semantics`
- 时间三层语义固定为：`time`=锚点逻辑时间；`origin_time`=`r`；`value_time`=值变化时刻 `c`（既有字段，仅 trace 使用）
- 不新增任何值缓存；cursor 按 `(path, offset_key)` 每请求一份

## 6. 测试与验收矩阵

| # | 项 | 落点 |
|---|---|---|
| V1 | `goto_time` floor/饱和/恒返回语义 | S0/S1 单测 + fixture 边界用例 |
| V2 | 多游标独立性 | S1 单测（256/1024/4096 句柄） |
| V3 | δ=0 逐字节一致 | golden diff（6 action × 4 fixture） |
| V4 | 同信号两偏移 | S2 用例（两次请求 + `entry_offsets` 多条目） |
| V5 | 乱序 times | S2 用例 + `ReaderStats` 单测 |
| V6 | 负向 cycle | S3 用例 + 单测定位次数 |
| V7 | 负偏移不饱和 | S2 clamp/`OFFSET_OUT_OF_RANGE` 用例 |
| V8 | schema 一致 | 6 条生成/校验命令 |
| V9 | 门禁 | `xdebug.cpp_unit`、`xdebug.static`、`xdebug.contract`、`xdebug.value_reader` |
| V10 | 协议基线 | `xdebug.stream`、`xdebug.ahb_vip`、`xdebug.apb_vip`、`xdebug.axi_vip` + golden |
| V11 | 边沿语义基线 | `xdebug.edge_semantics` 上的 strict/level1 计数与三列锚点一致性 |
| V12 | active trace 基线 | `xdebug.active_semantics`、`xdebug.trace_x_xprop`、`xdebug.active_zero_evidence` + golden |

固定命令（仓库根执行；EDA 相关均带 host 环境）：

```
make -C xdebug -j8 all
.conda-xverif/bin/python -m pytest --xverif-gate regression --xverif-suite xdebug.cpp_unit
.conda-xverif/bin/python -m pytest --xverif-gate fast --xverif-suite xdebug.static
XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/python -m pytest --xverif-gate regression --xverif-suite xdebug.contract
XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/python -m pytest --xverif-gate regression --xverif-suite xdebug.value_reader
XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/python -m pytest --xverif-prepare xdebug.edge_semantics
.conda-xverif/bin/python xdebug/tools/sync_runtime_request_schemas.py --check
.conda-xverif/bin/python xdebug/tools/sync_response_schemas.py --check
.conda-xverif/bin/python xdebug/tools/sync_action_schema_hints.py --check
.conda-xverif/bin/python xdebug/tools/sync_action_metadata.py --check
.conda-xverif/bin/python xdebug/tools/sync_help_text.py --check
.conda-xverif/bin/python xdebug/tools/audit_runtime_schema_compatibility.py
.conda-xverif/bin/python xdebug/tools/validate_schema.py
.conda-xverif/bin/python xdebug/tools/validate_examples.py
```

说明：`pytest --xverif-gate fast` 全量当前有 1 个与本次无关的失败（见 §2），最终报告会单列，不修改他人未跟踪文档。

## 7. 文档与 Skill 同步（S2 提交内）

- `xdebug/help.txt`、`xdebug/README.md`、`xdebug/docs/JSON_API.md`、`xdebug/docs/XDEBUG_TIME_HANDLING_REVIEW_AND_TEST_MATRIX.md`
- `doc/agents/xdebug/architecture.md`（S0 已加 io 层）、`doc/agents/xdebug/tests.md`（新增 suite/fixture 说明）
- `skills/xverif/references/xdebug/action-reference.md`（offset/entry_offsets/edge_semantics、优先 cycle 的建议）
- `skills/xverif/references/xdebug/response-fields.md`（origin_time/clamped 语义）
- `skills/xverif/references/capabilities/xdebug.md`（何时读 origin）
- `skills/xverif/references/core/evidence-contract.md`（证据保留 origin）
- 统一提示文案：绝对时间偏移不可移植、无法保证落在采样点，推荐 cycle+clock+edge
- 验收：`--xverif-suite skills.xverif`

## 8. 提交清单（按序）

| 提交 | 内容 | 信息 |
|---|---|---|
| C1 | 设计文档 + 执行计划 | `docs(xdebug): 提交取值中间件设计与分阶段实施计划` |
| C2 | VF 既有改动（验证后） | `feat(xdebug): 支持 +fsdb_vf 分段波形与 fixture/suite 契约` |
| C3 | 游标空参数修复（验证后） | `fix(xdebug): waveform.cursor.* 省略可选参数时按空对象执行` |
| C4 | S0 文件 | `refactor(xdebug): 搬迁 FSDB 取值原语到 waveform/io 并删除死代码 SampleCache` |
| C5 | S1 文件 | `feat(xdebug): 新增 SignalValueReader 中间件与统一边沿索引` |
| C6 | S2 文件 | `feat(xdebug): 点查 action 支持时间偏移与 origin_time 证据` |
| C7 | S3 文件 | `perf(xdebug): 游标 cycle 偏移改用边沿索引单次定位` |
| C8 | S4 文件 | `refactor(xdebug): 统一 clock sample spec 解析与校验` |

每个提交前：`git status --short` 确认范围、`git diff --cached --name-only` 精确等于白名单；不使用 `git add .`；无关的 wechat/fsdbreport 文档不进入任何提交。

## 9. 风险与缓解

| # | 风险 | 缓解 |
|---|---|---|
| R1 | `value.at` observed 键改 `(path,δ)` 影响表达式求值 | 依赖 alias 保持 path 语义；golden diff |
| R2 | 三列语义统一导致 x/z 时钟行为变化 | 新 fixture 显式基线，S1 单独提交可回滚 |
| R3 | `@±Kcycle` strict 变更影响既有 cursor 用户 | 文档标注 + x/z baseline，S3 独立提交 |
| R4 | 预存脏改动与 S0 同文件 | 先 C2/C3 清场；否则停止并报告 |
| R5 | 搬迁遗漏 include | 全量构建 + 残留 grep 清零 |
| R6 | schema/batch 未重生成 | 6 条 `--check` 命令强制 |
| R7 | golden diff 因环境噪声不稳 | 仅比较确定性字段，剥离 tool/session/build；同机同 fixture |
| R8 | 新 fixture 构建失败 | 先单独 prepare；失败则停在 S1 并报告（不使用无 x/z 的替代 fixture） |
| R9 | 边沿物化在超大 FSDB 上偏慢 | 只物化用到的时间范围 + 双向增量；`ReaderStats` 可观测 |
| R10 | 单会话时间超限 | 阶段间提交、每阶段可中断；S0+S1+S2 是可用的最小交付核心 |

## 10. 明确不做

- 不处理 `server ↔ export` 环（设计文档 §3.6 超范围）
- 不修 §11 的既有缺陷（`read_current` 慢路径、`prev_before` 重复定位、`value_at` 不排序等）：其中排序与 `read_current` 慢路径会因接线自然消失，但不作为独立目标
- 不处理 §12 未验证项（0 VC、dump-off/gap、fs/亚 ps、real/analog、NPI 线程安全等）
- 不迁移 APB/AHB/AXI/stream/event 分析器到 reader；不交付 event/事务 `origin_times`
- 不给 `list.export`/`list.first_change` 加 offset
- 不做 `XDEBUG_VALUE_READER` 运行时双路径开关

## 11. 假设与需批准项

1. 批准 §3 的 G4（无运行时开关）、G5（list.* 不支持 offset）、G9（event/事务 origin 延后）、G6（新增 `entry_offsets`）四项偏离/扩展。
2. C2/C3 按原样提交用户既有改动；若验证失败则暂停提交并在报告中说明。
3. `doc/FSDBREPORT_PARAMETER_ANALYSIS_2026-12-06.md` 与 `doc/wechat_*` 不进入任何提交，fast 门禁的既有失败按此归因报告。
4. 所有 EDA/NPI 验收在当前 host 环境执行（实测可用），不使用沙箱结论替代。
