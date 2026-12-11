# xverif 1.0.7

发布日期：2026-12-06

## 主题

修复 1.0.6 引入的区间扫描性能回归，恢复长波形协议/事件/stream 的首扫性能。

## 背景

1.0.6 的 S5 收口把区间扫描改为 `SignalValueReader::scan_changes`，但其实现每个
FSDB time-group 会复制 3 次 `std::vector<ReaderCell>`（每个 cell 含多个 string）：
group-start 快照、callback 的 before 列、after 列。AXI VIP 5.6MB 波形首次全扫因此
从 6.1s 退化到 19.1s（约 3.1×），无缓存的 `axi.channel_stall` 从约 600ms 退化到
约 1.9s；缓存命中的 query/statistics/analysis warm 路径不变。

## 修复

- `scan_changes` 改为零拷贝回调：`(time, const std::vector<ReaderCell>& values,
  const std::vector<std::size_t>& changed_indices)`；删除 `ReaderScanRow` 与
  group-start 向量缓冲。
- `ClockSampleScanner` 自行维护上一 group 的 clock raw 与按 `changed_indices`
  增量更新的字符串快照；其余 change/stability/xz/list 调用方直接读取 `values`。
- clean 0/1 时钟的公开 JSON/XOUT 语义不变；S4 与修复后在 clean 波形上的 16 条
  golden 响应 diff=0。

## 性能复测（AXI VIP 5.6MB，常驻 stdio-loop）

| 场景 | 1.0.5/S4 | 1.0.6 | 1.0.7 |
|---|---:|---:|---:|
| `axi.query` cold | 6.13s | 19.1s | **6.18s** |
| `axi.analysis` cold | 7.21s | 20.5s | **6.84s** |
| `axi.statistics` cold | 6.08s | 16.7s | **6.86s** |
| `axi.channel_stall` warm | 603ms | 1859ms | **636ms** |
| `axi.request_response_pair` warm | 220ms | 216ms | **206ms** |

40 个 value-path action × 三套二进制（pre-S0 / post-S4 / post-S5）的 cold/warm/RSS
对比见发布说明附件；修复后所有 warm 比值回到噪声带（0.90–1.08），RSS 相比 1.0.6
平均下降 2.3MB，无新增缓存增长。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、
  `xloc`、`mcp_ssh` 以及 xdebug tool version 统一升级到 `1.0.7`。

## 验证

- `XVERIF_TEST_EXECUTION_ENV=host pytest --xverif-gate regression -n auto`：
  **1770 passed, 0 failed, 39 subtests passed**。
- 聚焦 suite：`xdebug.value_reader` 17、`xdebug.contract` 117、`xdebug.static` 123、
  `xdebug.session` 41、`xdebug.cpp_unit`、`synthetic_existing` 2、`stream` 2、
  `counter.statistics` 1、active/trace 系列、`apb/axi/ahb_vip`、`xif_event` 2 全绿。
- schema 生成/校验命令全部退出 0。
