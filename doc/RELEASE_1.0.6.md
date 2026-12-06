# xverif 1.0.6

发布日期：2026-12-06

## 主题

xdebug 取值中间件（SignalValueReader）与点查时间偏移。

## xdebug 取值中间件

- 新增 `src/waveform/io/` 层：`Offset`、`EdgeIndex`、`CursorPool`、
  `SignalHandles`、`SignalValueReader`；FSDB 取值原语从 `waveform/server/` 迁移，
  删除已无使用者的 `SampleCache`。
- 点查 before/middle/after 三列共用同一份 clock 边沿索引；扫描、导出和 combined
  trace 的取值统一走 `SignalValueReader`，按请求/会话复用句柄与缓存。
- 默认沿语义为 strict：只有 `0→1` / `1→0` 算沿，x/z 过渡不算；显式
  `edge_semantics:"level1"` 可在 point-query 恢复旧 NPI 电平语义。

## 点查时间偏移

- `value.at`、`verify.conditions`、`expr.eval_at`、`trace.active_driver`、
  `trace.active_driver_chain`、`trace.x_origin` 支持 `args.offset`；
  `value.at`/`verify.conditions`/`expr.eval_at` 还支持按条目覆盖的
  `entry_offsets`。
- `unit:"cycle"` 按 `clock` + `edge` 的**沿 rank** 计数（推荐，`|cycles|<=512`）；
  `unit:"time"` 按 FSDB tick 有符号相加并夹取到波形范围，越界置 `clamped:true`；
  cycle 越界返回 `OFFSET_OUT_OF_RANGE`。
- 偏移只改变实际读取时刻：δ≠0 时 ok cell 增加 `origin_time`，表达式依赖增加
  `origin_times`，summary 回显 `offset`；δ=0 响应逐字节不变（旧二进制 16 条
  golden 响应 diff=0）。
- 游标书签 `@name±Kcycle(clock)` 改用同一份 EdgeIndex 单次定位。strict 语义使
  x/z 时钟上的 `x→1` 不再计为 posedge，这是本版唯一有意的行为变更；普通 0/1
  时钟结果与旧实现一致。

## 采样解析与游标

- `clock`/`edge`/`sample_point`/`edge_semantics` 的 5 处解析统一到
  `waveform/common/clock_sample_parse.*`；config 类入口显式拒绝 `edge_semantics`。
- `waveform.cursor.*` 省略可选参数时按空对象执行，不再产生参数错误。

## 波形资源

- 支持 `+fsdb_vf` 分段波形；新增 `xdebug.vf_switch` suite 与
  `xdebug.ai_complex_wave_vf` fixture 契约。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、
  `xloc`、`mcp_ssh` 以及 xdebug tool version 统一升级到 `1.0.6`。

## 验证

- `XVERIF_TEST_EXECUTION_ENV=host pytest --xverif-gate regression -n auto`：
  1769 项，**1768 passed / 1 failed**。唯一失败为工作树中未跟踪分析文档
  `doc/FSDBREPORT_PARAMETER_ANALYSIS_2026-12-06.md` 触发的既有本机路径检查，
  与本次改动无关；该文档已在发布前脱敏，按发布流程未再重跑。
- `pytest --xverif-gate fast`：734 passed，同一既有失败。
- 相关 suite：`xdebug.value_reader` 16、`xdebug.contract` 117、`xdebug.session` 41、
  `xdebug.static` 123、`xdebug.cpp_unit` 通过；`xdebug.stream_differential`、
  `xdebug.xif_event`、`xdebug.ahb_vip`、`xdebug.apb_vip`、`xdebug.axi_vip`、
  `xdebug.vf_switch` 均通过。
- schema 生成/校验：5 条 `--check`、runtime compatibility audit、
  `validate_schema`（311 文件）、`validate_examples`（249 例）全部退出 0。
