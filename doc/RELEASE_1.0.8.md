# xverif 1.0.8

发布日期：2026-12-08

## 主题

修复区间扫描污染同 session 后续读取：扫描窗口之外的 `value.at` 与 clock 采样读取会
静默返回窗口边界旧值。

## 问题

同一个 xdebug session 内：

1. `value.at clk @136ns` 返回 `1'h1`，与波形一致。
2. 执行 `protocol.handshake.inspect`，扫描 `20ns..130ns`。
3. 再读 `value.at clk @136ns` 返回 **`1'h0`**（波形实际为 1），且 `status=ok`，
   没有任何错误或告警。

`signal.changes`、`signal.statistics`、`signal.stability`、`window.verify`、
`counter.statistics` 等所有走区间扫描的 action 都会触发。窗口起点之前的读取变成
`before_first`；窗口终点之后的读取整段落到窗口边界值。污染在同一 session 内持续，
直到进程退出或下一次扫描改变窗口。

## 根因

NPI FSDB 的 `npiFsdbTimeBasedVcIter::iter_start(begin, end)` 会把整个 FSDB 文件的
可读 VC 窗口收窄到 `[begin, end]`，`iter_stop()` 只释放迭代器、不恢复窗口。之后
`npi_fsdb_goto_time()` 对窗口外时间仍返回成功，但落到边界 change；
`npi_fsdb_vct_value()` 返回该边界值。由于“落到最后一个 change”本身是正常读取语义，
读取侧无法区分这是正常落点还是被裁剪，因此既不报错也无法自检。

NPI 级 probe 证据（ai_complex_wave，读取 `clk@136ns`）：

| 阶段 | `goto_time(136ns)` 落点 | 值 |
|---|---|---:|
| 扫描前 | 135000 ps | `1` |
| `iter_start(20,130)` + `iter_stop()` 后 | 130000 ps | `0` |
| `npi_fsdb_unload_vc(file)` 后 | 130000 ps | `0` |
| `npi_fsdb_load_vc_by_range(file, min, max)` 后 | 135000 ps | `1` |

## 修复

- `TimeBasedVcIterGuard` 记录 fsdb handle、文件时间范围与本次扫描窗口；在
  `iter_stop()` 后调用 `npi_fsdb_load_vc_by_range(file, min, max)` 恢复全量 VC 窗口。
- 扫描窗口已覆盖整个文件时跳过恢复；恢复失败时 action 返回错误，不再继续静默读取。
- 不改变任何 action 的请求/响应合同，扫描结果本体的采样语义不变。

## 影响面

所有使用 `SignalValueReader::scan_changes/stream` 的区间扫描 action 之后的同 session
读取，包括协议（protocol/stream/apb/axi/ahb）、事件、计数器、`signal.changes`、
`signal.statistics`、`signal.stability`、`window.verify` 与相关 export。窗口内读取
不受影响。

## 恢复成本

`npi_fsdb_load_vc_by_range(file, min, max)` 实测：

| FSDB | restore 平均耗时 | RSS 增长 |
|---|---:|---:|
| ai_complex_wave 9 KB | 0.001 ms | +4 KB |
| stream_v1 60 KB（200 ms 范围） | 0.001 ms | +4 KB |
| AXI VIP 5.6 MB（3 s 范围） | 0.003 ms | +4 KB |

全文件范围扫描不产生该调用。

## 回归测试

新增 `xdebug.scan_isolation` suite（`xdebug/tests/synthetic/test_scan_isolation.py`）：

- 6 类扫描 action 各自执行后，立即比对 120/136/146ns 的 clk/hs_data/hs_valid 快照；
- 单 session 内扫描、clock-sampled `value.at`、`expr.eval_at`、`verify.conditions`
  连续交错 24 步，每步后重新比对；
- 窄窗口扫描后再做全范围扫描，结果与全新 session 完全一致；
- 同一全范围扫描连续 3 次，`summary`/`data` 一致；
- 扫描后 clock-sampled 读取保持 `bracket_complete=true` 且 `next_sample_time` 非空。

## 自查

对其它可能污染后续查询的全局状态做了探针排查：

- `npi_fsdb_sig_hdl_vec_value_at`、`npi_fsdb_goto_time_edge`/`goto_next_edge`、
  VCT `goto_time`/`goto_next`/`goto_prev` 均无窗口收窄副作用；
- `npi_fsdb_vct_value` 的进程全局缓冲在所有调用点立即拷贝；
- analysis cache key 含 session、FSDB 身份、语义、scope 与 range，不会跨窗口复用；
- engine 串行处理 client，file transport worker 线程 join 后才返回，同 session 内
  没有并发 NPI 调用。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、
  `xloc`、`mcp_ssh` 以及 xdebug tool version 统一升级到 `1.0.8`。

## 验证

- 新增 `xdebug.scan_isolation`：**11 passed**；同一套用例在原实现上 **8 failed**。
- 关联 fast suites（testinfra、cpp_unit、contract、session、synthetic_existing、
  counter_statistics、stream、value_reader、scan_isolation）：**265 passed**。
- `xdebug.static` + `xdebug.action_runtime_catalog`：**124 passed**。
- 回归全程不使用覆盖率构建（`COVERAGE=0`，无 `--coverage`）。
