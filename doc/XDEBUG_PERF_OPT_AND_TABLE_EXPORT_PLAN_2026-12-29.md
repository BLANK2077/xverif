# xdebug 性能优化（点 1/2）与原生流式 `table.export`（点 4）实施方案

- **日期**：2026-12-29
- **选定方案**：方案 2（`signal.anomaly.inspect` 热点修复 + 大窗口 L1/L2 扫描升级 + 新增一等公民 `table.export` 原生流式 CSV/TSV 导出 + `list.export` 流式提速）
- **基线数据来源**：仓库最大真实波形 fixture `xdebug.axi_vip`（`axi_multi_id_test/waves.fsdb`，5.36 MiB，51,009 信号，3.0135 ms / 301,350 周期，6,464 笔 AXI 事务 / 51,632 次握手）
- **关联分析参考**：[doc/FSDBREPORT_PARAMETER_ANALYSIS_2026-12-06.md](FSDBREPORT_PARAMETER_ANALYSIS_2026-12-06.md)、[doc/agents/xdebug/action-development.md](agents/xdebug/action-development.md)、[doc/agents/xdebug/shared-components.md](agents/xdebug/shared-components.md)

---

## 1. 硬性约束与不可违背红线

本轮全部改动必须同时满足以下 4 条刚性要求：

1. **功能表现零变化（Zero Functional Regression）**
   - 所有既有 80 个公开 action 的请求 schema、响应结构、字段语义、截断标记（`scan_complete` / `analysis_complete` / `response_truncated` / `truncation_scopes`）、错误码与边界行为保持 **100% 兼容不变**。
   - 扫描加速路径（L2 区间驱动 vs L1 逐拍扫描）必须通过全组合对拍校验：`posedge / negedge / dual` × `before / after` × 同拍跳变 × 初始 X/Z × `reset` × `max_samples` 截断 × 门控非周期时钟 × `scan_isolation`（不污染同 session 后续窗口外查询）。
2. **性能只升不降（Monotonic Performance Guarantee）**
   - 不允许任何既有维度（冷启动、热启动、连续查询、取证、扩展性、批量导出、协议 cache 耗时与 RSS）出现衰退；所有目标项必须达成预设加速红线（详见第 5 节基线门禁表）。
3. **分批原子 Commit（Incremental Atomic Commits）**
   - 全程拆分为 6 个功能/优化批次 commit + 独立评审修复 commits；每批 commit 必须独立可编译、独立通过关联校验与回归套件、中文 commit message 写清动机/范围/验证，提交前核对 `git diff --cached --name-only` 仅包含本批白名单文件，不动仓库既有无关改动。
4. **完成后至少三轮独立评审并修复（3-Round Independent Review & Fix Loop）**
   - 全部 6 批实现完成后，必须严格执行 **Review R1 → Fix R1 → Review R2 → Fix R2 → Review R3 → Fix R3** 三轮不同视角的独立评审与闭环修复；每轮修复后重新编译并跑通全套回归与性能复测，直至 R3 结束零 P0/P1 遗留问题。

---

## 2. 源码 Review 与宿主机 Probe 实证摘要

在最大波形 `xdebug.axi_vip`（`waves.fsdb`）上的宿主机只读源码审阅与独立 C++ NPI 微基准 Probe 核实了以下关键事实（避免了多处直觉误判）：

| 编号 | 问题现象（基线 P50） | 实锤源码根因 | 宿主机 Probe 实测极限 | 关键架构发现 |
|---|---|---|---|---|
| **点 1** | `signal.anomaly.inspect`（8 信号全窗 `unknown_xz`）：**5,324 ms**（慢 `fsdbreport` 8.06×） | 单信号 `wdata`（1024-bit 宽总线，20,765 变化）独占 **5,082–5,227 ms**。<br/>1) `xdebug/src/waveform/server/service/context.cpp:69-72` 的 `contains_xz_value` 用 `'h'` 解析 1024-bit 二进制串，误展开成 4,096-bit 并在 `logic_value.cpp:372` 重复两次 `bits_to_hex`；<br/>2) `signal_inspect.cpp:716` 全量分配 `changes` vector；<br/>3) `add_finding` 超限后仍急切构造 `Json`。 | 8 信号原生 `VCT(Bin)` 流式扫：**59.9 ms**（`VCT(Hex)` 为 189.1 ms；`load_vc_by_range` 仅 0.01–0.07 ms） | **NPI 底层 `npiFsdbBinStrVal` 比 `npiFsdbHexStrVal` 快 3.15×**，且单信号 `VCT` 不修改全局 VC 窗口，零污染。 |
| **点 2** | `event.find` 全窗 AW 握手：**2,606 ms**；`signal.statistics` 全窗：**1,485 ms** | 1) `event_analyzer.cpp:194-243`、`signal_analysis.cpp:926,1132` 与 `expression.cpp:85` 在 301,350 拍循环中每拍构造 1–3 棵 `std::map` + 深拷贝字符串 + 每拍重解析字面量（占 **~95%** 耗时）；<br/>2) 高频 `clk`（602,700 跳变）与稀疏信号同进 `TimeBasedVcIter` 空转。 | 1) L1 零分配（仍含 `clk`）：**115.7 ms**（快 22.5×）；<br/>2) 构建全窗 `clk` posedge 数组（301,351 沿，2.30 MiB）：**127.4 ms**；<br/>3) L2 Clock-Free 区间归并 + 二分：`event.find` **1.57 ms**（精确 3,232 次）、`signal.statistics` **1.24 ms**。 | **`ClockEdgeCache` 必须独立于 `AnalysisRepository` canonical store**，避免触发 `test_analysis_cache_baseline.py` 中 `max_canonical_entries <= 1` 回归断言；且构建时用 `goto_next` + `edge_transition_matches(..., Strict)` 可 100% 保持严格沿语义（与 `goto_next_edge` 仅差 1.7 ms）。 |
| **点 4** | 无通用高性能 CSV/TSV 波形导出；`list.export(u64bin)` 29 信号全窗 **1,336 ms**（`fsdbreport -csv` **1,163 ms / 32.72 MiB/s**） | `waveform_exporter.cpp:191` 逐信号调 `read_signal_changes` 全量存 `std::vector<ExportRow>` 再落盘；缺少原生流式多信号宽表导出。 | 29 信号全窗（61,670 行 / 38.07 MiB）256 KiB 缓冲 `fwrite`：<br/>- 29× `VCT` min-heap：**514.2 ms（74.03 MiB/s，快 `fsdbreport` 2.26×）**<br/>- 单次 `TimeBasedVcIter`：**522.0 ms（72.93 MiB/s）** | `N <= 64` 信号用 VCT min-heap（零全局窗口污染），`N > 64` 自动切单次 `TimeBasedVcIterGuard`，兼顾高吞吐与低句柄开销。 |

---

## 3. 详细技术设计与 `table.export` 公共契约

### 3.1 点 1：基础值热点与 `signal.anomaly.inspect` 流式 VCT

1. **`contains_xz_value` 零分配重写**（`xdebug/src/waveform/server/service/context.cpp`）
   - 保留对标准 FSDB 原始串（裸 bin/hex、带 `<width>'[bBhHoOdD]` 前缀、带 `0x`/`0b` 前缀、以及 `'b{...}` packed struct aggregate 串）的精确 X/Z 判定：跳过前缀与空白/`_`，直接线性扫描 `'x'/'X'/'z'/'Z'`；若遇到非标准非法字符则回退 `logic_value_from_fsdb_raw` 保持 100% 边界一致。
   - 同时修复 `xdebug/src/core/value/logic_value.cpp:372`：当 `width <= 0` 时若 `finalize()` 已生成 `'h<hex>` 格式则不重复调用第二次 `bits_to_hex()`。
2. **新增共享流式 VCT 遍历原语**（`xdebug/src/waveform/io/vct_scanner.h/.cpp`）
   - 提供 `scan_signal_changes_vct(file, handle, begin, end, format, on_change, error)`：
     - 使用 `VctHandle`（RAII 释放）+ `npi_fsdb_goto_time(vct, begin)` + `npi_fsdb_goto_next(vct)`；
     - 保持 `npiFsdbBinStrVal`（比 hex 快 3.15×）并在回调中传递 `(npiFsdbTime time, const char* raw_str)` 零拷贝视图；
     - 每 4096 步触发 `xdebug_core::request_deadline_checkpoint()` 遵守超时预算；
     - 精确保持与原 `read_signal_changes` 相同的边界语义（含 `begin` 时刻及区间 `[begin, end]` 内所有变化点）。
3. **`ai_signal_anomaly_inspect` 流式化与惰性 JSON 构造**（`xdebug/src/waveform/server/service/signal_inspect.cpp`）
   - 单趟流式消费每个信号的 `(time, raw_str)`：仅维护最近 1 条 `prev_time` / `prev_val`（零全量 `changes` vector），实时完成 `unknown_xz` / `glitch` / `stuck` 及窗口尾部 `open_at_window_end` 判定。
   - 将 `add_finding` 改为接受懒构造回调（或先判断 `need_detail = (max_findings < 0 || findings.size() < max_findings)`），超限时仅计数、不调用 `format_time` 与 `wave_value_json`。

### 3.2 点 2：L1 编译期槽位求值 + L2 独立 `ClockEdgeCache` 区间驱动扫描

```mermaid
flowchart TB
    CALL["event.find / event.export /<br/>signal.statistics / window.verify"] --> ROUTE{"单信号时钟 &<br/>ClockEdgeCache 预算内?"}
    ROUTE -- "是（主路径）" --> CACHE["Session 级 ClockEdgeCache<br/>(FsdbIdentity 门禁, 64 MiB LRU 独立预算)"]
    CACHE --> INT["ClockIntervalScanner<br/>非时钟信号 VCT min-heap (N<=64) / TimeBasedVcIter (N>64)<br/>每段状态求值 1 次 + lower/upper_bound 精准沿切片"]
    ROUTE -- "否（表达式时钟 / 超缓存阈值）" --> L1["L1: ClockSampleScanner 零拷贝<br/>+ data_changed 脏标记跳过未变周期"]
    INT --> SLOT["CompiledExpression<br/>int slot_id 数组求值 + 预解析常量（零 std::map）"]
    L1 --> SLOT
```

1. **L1 层：编译期槽位表达式 + 零拷贝扫描回调**
   - 在 `xdebug/src/waveform/stream/stream_expr.h/.cpp` 与 `xdebug/src/waveform/common/expression.h/.cpp` 中：
     - `parse()` 阶段预解析所有 `NodeKind::Literal` 缓存为 `StreamValue`，消除运行期每拍重复 `parse_literal_value()`；
     - 新增 `bind_slots(const std::vector<std::string>& ordered_aliases)` / `evaluate_slots(const std::vector<StreamValue>& slots, ...)`：将每个 `NodeKind::Signal` 绑定到整型 `int slot_index`，运行时按数组下标 $O(1)$ 读取，零 `std::map` 构造与查找；
     - 保持原有 `evaluate(const std::map<...>&)` 兼容接口不变。
   - 在 `xdebug/src/waveform/common/clock_sampling.h/.cpp` 中：
     - 增强 `ClockSampleScanner::scan`：引入 `data_changed` 脏标记与零拷贝视图，避免 `event_analyzer`、`signal_analysis`（`window.verify` / `signal.statistics`）每拍重建 `std::map`。
2. **L2 层：独立 `ClockEdgeCache` + `ClockIntervalScanner`**
   - **独立 `ClockEdgeCache`**（`xdebug/src/waveform/io/clock_edge_cache.h/.cpp`）：
     - 挂载在 engine 全局会话上下文（与 `g_analysis_repository` 同生命周期，在 `session_exit` 与 FSDB 变更时清空，**不写入 `AnalysisRepository` 的 canonical store**，确保 `test_analysis_cache_baseline` 的 `max_canonical_entries <= 1` 与内存估算合同零受影响）。
     - 缓存键：`(FsdbIdentity, clock_path, ClockEdgeKind)`（统一 `Strict` 语义）；缓存值：`std::shared_ptr<const std::vector<npiFsdbTime>>`（支持 `Dual` 时同时保存 `std::vector<uint8_t>` 区分每沿是 `Posedge` 还是 `Negedge`）。
     - 构建方式：单信号 `VctHandle` + `npi_fsdb_goto_time(min_time)` + `npi_fsdb_goto_next`，严格复用 `edge_transition_matches(..., EdgeSemantics::Strict)`，并周期检查 `request_deadline_checkpoint()`。
     - 内存护栏：默认总预算 **64 MiB**（支持环境变量覆盖），超过单条目预算或总预算时 LRU 淘汰旧时钟，若单时钟本身超出上限则安全返回未缓存状态、自动平滑回退至 L1 零分配扫描（绝不 OOM、绝不报错）。
   - **统一 `ClockIntervalScanner`**（`xdebug/src/waveform/common/clock_interval_scanner.h/.cpp`）：
     - 仅扫描非时钟信号（`N <= 64` 用 VCT min-heap 归并，`N > 64` 用单次 `TimeBasedVcIterGuard`），把 `[begin, end]` 切分为若干信号值恒定区间 $[t_a, t_b)$。
     - 严格区间沿映射公式（保证与逐拍扫描 100% 逐位一致）：
       - 设信号初始态生效于 `init_time < begin`（或最早变化时刻 $t_0$），后续变化时刻序列为 $t_1 < t_2 < \dots < t_k \le \text{end}$：
       - **`sample_point == Before`**（`posedge` / `dual` 默认）：
         - 初始态区间覆盖 `[begin, t_1]` 中的时钟沿（`lower_bound(begin)` 到 `upper_bound(t_1)`，其中若 $t_1 == \text{begin}$ 且变化发生在 `begin`，`before` 语义在 `begin` 处仍看到 `init_time` 时的旧值！）；
         - 后续状态 $[t_i, t_{i+1})$ 覆盖 $(t_i, t_{i+1}]$ 中的时钟沿（`upper_bound(t_i)` 到 `upper_bound(t_{i+1})`）；
         - 末尾状态覆盖 $(t_k, \text{end}]$ 中的时钟沿（`upper_bound(t_k)` 到 `upper_bound(end)`）。
       - **`sample_point == After`** 或 **`edge == Negedge`**（current 语义）：
         - 初始态覆盖 `[begin, t_1)`（`lower_bound(begin)` 到 `lower_bound(t_1)`）；
         - 后续状态 $[t_i, t_{i+1})$ 覆盖 $[t_i, t_{i+1})$（`lower_bound(t_i)` 到 `lower_bound(t_{i+1})`）；
         - 末尾状态覆盖 $[t_k, \text{end}]$（`lower_bound(t_k)` 到 `upper_bound(end)`）。
       - **`max_samples` 截断**：窗口内总沿切片记为 `[win_lo, win_hi)`；若 `max_samples >= 0` 且 `(win_hi - win_lo) > max_samples`，直接将 `win_hi = win_lo + max_samples` 并标记 `truncated = true`（若在截断前触发 `limit` 或 `decisive_proof` 提前停止，则按实际停止位置精确回算 `sample_count` 且 `truncated = false`）。
     - 接入目标：`event.find`、`event.export`、`signal.statistics`（clock 模式）、`window.verify`（单信号时钟模式）。

### 3.3 点 4：底层 `StreamingTableExporter` 与新增一等公民 `table.export` Action

#### 3.3.1 底层流式导出核心（`xdebug/src/waveform/export/streaming_table_exporter.h/.cpp`）
- **自适应多路扫描**：
  - `raw` 采样模式：`N <= 64` 用 VCT min-heap k-way merge（Probe 实测 **514 ms / 74.0 MiB/s**，零全局窗口污染）；`N > 64` 用单次 `TimeBasedVcIterGuard`（**522 ms / 72.9 MiB/s**）。
  - `clock_edge` 采样模式：复用 L2 `ClockEdgeCache` + 变化点双指针推进（单趟线性合并，预计 301k 周期时钟采样导出仅 ~600 ms，比 `fsdbreport -strobe clk==1` 快 **35×+**）。
  - `period` 采样模式：按固定 `period` 步进 `[begin, end]`，推进各信号 VCT 游标流式写出（每步 $O(1)$ 均摊前移，无需每次重 seek）。
- **零拷贝 I/O**：256 KiB 手动输出缓冲 + `fwrite` + 快速无分配 `uint64_t` 时间戳格式化 + 经 `AtomicArtifactPublisher` 原子发布，防止中断留下半截损坏文件。
- **同步优化 `list.export(u64bin)`**（`xdebug/src/waveform/export/waveform_exporter.cpp`）：去掉 `std::vector<ExportRow>` 中间缓冲，改为逐信号 `VctHandle` 直接 64 KiB 缓冲流式写出 `.u64bin`（若首趟需确定最大位宽，先通过 `npi_fsdb_sig_property(npiFsdbSigRangeSize, ...)` 拿可靠位宽，仅在位宽不可靠时回退两趟，保证产出文件与既有 `u64bin.v1` 字节级一致）。

#### 3.3.2 新增公开 Action：`table.export` 合同草案（严格遵循 Schema 维护规范）

- **Action 元数据**（`xdebug/specs/actions/actions.yaml`）：
  - `name`: `table.export`
  - `category`: `waveform`
  - `status`: `stable`
  - `requires`: `waveform`
  - `handler_kind`: `engine_forward`
  - `purposes`: `["export"]`
- **Request Schema 要点**（由 `sync_runtime_request_schemas.py` 生成，保持 embedded Draft-7 可执行子集，顶层与嵌套对象均 `additionalProperties: false`）：
  ```json
  {
    "api_version": "xdebug.v1",
    "action": "table.export",
    "target": { "session_id": "s0" },
    "args": {
      "signals": ["top.u.awvalid", "top.u.awready", "top.u.awaddr"],
      "list": "axi29",
      "axi": "axi0",
      "time_range": { "begin": "0ns", "end": "100us" },
      "sample": {
        "kind": "raw | clock_edge | period",
        "clock": "top.clk",
        "edge": "posedge | negedge | dual",
        "sample_point": "before | after",
        "period": "10ns"
      },
      "value_format": "hex | bin | dec",
      "skip_no_transition": false,
      "time_unit": "tick | ps | ns | us",
      "max_rows": 1000000,
      "line_limit": 20,
      "output": {
        "path": "artifacts/axi_wave.csv",
        "file_format": "csv | tsv"
      }
    },
    "limits": { "timeout_ms": 60000 }
  }
  ```
  - **严格约束（禁止静默忽略）**：
    - 信号源选择五选一互斥且必选其一：`signals`（非空叶信号数组）、`list`、`axi`、`apb`、`ahb`（复用既有接口配置，自动展开已配置信号，拒绝 aggregate root 返回 `SIGNAL_NOT_LEAF`、不存在信号返回 `SIGNAL_NOT_FOUND`）；
    - `sample` 省略时默认 `kind="raw"`：`clock_edge` 必选 `clock` 且禁止 `period`；`period` 必选正时长 `period` 且禁止 `clock/edge/sample_point`；`raw` 禁止 `clock/edge/sample_point/period`；
    - `output.path` 省略时为 **in-response preview 模式**（`line_limit` 仅在此模式生效，默认 20）；提供 `output.path` 时为 **file export 模式**（拒绝 `line_limit`，必须写明或默认 `file_format="csv"`）；
    - `max_rows` 为扫描/写出预算，耗尽时显式标记 `scan_complete: false`、`analysis_complete: false`、`truncation_scopes: ["export_rows"]`，绝不静默截断；
    - CSV/TSV 表头格式确定且无 banner 噪声：首列 `time(<unit>)`（`time_unit=tick` 时为 `time(1ps)` 等 FSDB 精确刻度整数），后续列严格按请求信号顺序输出 canonical 信号路径；`skip_no_transition=true` 时未变化列留空（首行完整打印初始值）。
- **Response Schema 要点**（由 `sync_response_schemas.py` + `non_sampling_response_contracts.py` 生成）：
  - `summary`：`status`（`preview | written`）、`source_kind`、`signal_count`、`sample_kind`、`value_format`、`time_unit`、`begin`、`end`、`row_count`、`output_bytes`（written 模式）、`output`（`{path, file_format}`，仅 written 模式）、标准完整性字段（`scan_complete`、`analysis_complete`、`response_truncated`、`total_count`、`returned_count`、`truncation_scopes`）。
  - `data`：`columns[]`（信号元信息：index/path/width）；preview 模式附带 `rows[]`；written 模式不重复吐全量行，保持响应紧凑。

---

## 4. 分批原子 Commit 实施路线（6 批实现 + 3 轮评审修复）

每批独立编译、独立跑对应门禁测试、独立中文 commit（严格使用显式文件路径 `git add <files...>`，严禁 `git add .`）：

| 批次 | Commit 主题（中文示例） | 核心改动文件白名单 | 提交前必过验证门禁 |
|---|---|---|---|
| **Batch 1** | `perf(xdebug): 优化 contains_xz_value 与 signal.anomaly.inspect 流式 VCT 扫描` | `xdebug/src/core/value/logic_value.cpp`<br/>`xdebug/src/waveform/server/service/context.cpp`<br/>`xdebug/src/waveform/io/vct_scanner.{h,cpp}`<br/>`xdebug/src/waveform/server/service/signal_inspect.cpp`<br/>`xdebug/Makefile` + 新增 C++ 单测 | `xdebug.cpp_unit`、`xdebug.scan_isolation`、`xdebug.value_reader`、`xdebug.synthetic_existing` + Benchmark D4.5c 实测（目标 < 100 ms） |
| **Batch 2** | `perf(xdebug): 表达式编译期槽位求值与时钟扫描热循环零分配优化` | `xdebug/src/waveform/stream/stream_expr.{h,cpp}`<br/>`xdebug/src/waveform/common/expression.{h,cpp}`<br/>`xdebug/src/waveform/common/clock_sampling.{h,cpp}`<br/>`xdebug/src/waveform/event/event_analyzer.cpp`<br/>`xdebug/src/waveform/server/service/signal_analysis.cpp` + 新增 C++ 单测 | `xdebug.cpp_unit`、`xdebug.value_reader`、`xdebug.synthetic_existing`、`xdebug.xif_event`、`xdebug.stream` + Benchmark D4.3/D4.5a（目标 < 200 ms） |
| **Batch 3** | `perf(xdebug): 新增独立 ClockEdgeCache 与 ClockIntervalScanner 区间驱动扫描` | `xdebug/src/waveform/io/clock_edge_cache.{h,cpp}`<br/>`xdebug/src/waveform/common/clock_interval_scanner.{h,cpp}`<br/>`xdebug/src/engine/server.cpp`<br/>`xdebug/src/waveform/event/event_analyzer.cpp`<br/>`xdebug/src/waveform/server/service/signal_analysis.cpp`<br/>`xdebug/Makefile` + L2 vs L1 全组合对拍单测与 pytest | `xdebug.cpp_unit`、`xdebug.scan_isolation`、`xdebug.synthetic_existing`、`xdebug.xif_event`、`xdebug.analysis_cache_benchmark`、`xdebug.axi_vip` + Benchmark D4.3/D4.5a（热态引擎 < 15 ms） |
| **Batch 4** | `perf(xdebug): 实现 StreamingTableExporter 流式核心并优化 list.export 写入` | `xdebug/src/waveform/export/streaming_table_exporter.{h,cpp}`<br/>`xdebug/src/waveform/export/waveform_exporter.cpp`<br/>`xdebug/Makefile` + 新增 C++ 单测 | `xdebug.cpp_unit`、`xdebug.scan_isolation`、`xdebug.value_reader` + `list.export` 字节一致性与提速验收（目标 < 450 ms） |
| **Batch 5** | `feat(xdebug): 新增 table.export 原生高性能流式 CSV/TSV 导出 action` | `xdebug/specs/actions/actions.yaml`、`xdebug/specs/{action_contracts,non_sampling_response_contracts,action_error_rules}.py`<br/>`xdebug/tools/sync_*.py` 及生成的 schemas / `generated_*.inc`<br/>`xdebug/examples/{requests,responses}/table.export.*.json`<br/>`xdebug/src/engine/service/actions/waveform/table_export.cpp` 及注册/XOUT<br/>新增 `table.export` contract + real FSDB 对拍测试 | 全部 6 个 schema 校验脚本 + `xdebug.static` + `xdebug.action_runtime_catalog` + `xdebug.contract` + `xdebug.native_xout_report` + `table.export` 与 `fsdbreport -csv` 逐行一致性校验 + 吞吐实测（目标 ≥ 60 MiB/s） |
| **Batch 6** | `docs(xverif): 同步 table.export 至 MCP、skills 与 xdebug 架构文档` | `xverif_mcp/src/xverif_mcp/action_capabilities.py`、`xverif_mcp/tools/test_actions.py` 及 MCP 测试<br/>`xdebug/docs/action-inventory.md`、`doc/agents/xdebug/*.md`<br/>`skills/xverif/` 全套引用与 examples（并经 Makefile 同步安装目录 + `diff -qr`） | `skills.xverif`、`skills.public_docs`、`xverif_mcp.unit`、`xverif_mcp.action_smoke`、`xdebug.mcp_direct` |
| **Batch 7 (R1/R2/R3)** | `fix(xdebug): 第 1/2/3 轮独立评审问题修复`（每轮按实际修复单独 commit） | 按每轮独立评审清单精准收敛 | 每轮修复后全量跑回归门禁 + 前后 Benchmark 性能对拍确认零衰退 |

---

## 5. 性能不衰退门禁基线表（Zero-Regression Gate）

以下基线均来自 2026-12-29 宿主机在最大波形 `xdebug.axi_vip`（5.36 MiB / 51,009 信号 / 3.0135 ms）上的实测 P50，实现完成后将在同一宿主机串行重跑全套对比：

| 指标项 | 改造前基线 (P50) | 改造后硬性门禁（红线） | 预期达成目标 |
|---|---:|---:|---:|
| **点 1**：`signal.anomaly.inspect`（8 信号全窗 `unknown_xz`） | 5,324.1 ms | **≤ 200 ms**（提速 ≥ 26×，全面反超 `fsdbreport` 661 ms） | **~75–110 ms** |
| **点 2**：`event.find`（全窗 AW 握手，冷态含建沿缓存） | 2,606.2 ms | **≤ 400 ms**（提速 ≥ 6.5×） | **~160–220 ms** |
| **点 2**：`event.find`（全窗 AW 握手，热态 CLI / stdio） | 2,606.2 ms | **CLI ≤ 80 ms / stdio ≤ 25 ms**（提速 ≥ 32× / ≥ 100×） | **CLI ~45 ms / stdio ~10 ms** |
| **点 2**：`signal.statistics`（全窗 `awvalid` @ clk，冷 / 热 CLI） | 1,484.9 ms | **冷 ≤ 350 ms / 热 ≤ 80 ms** | **冷 ~170 ms / 热 ~40 ms** |
| **点 2**：`window.verify`（200us 窗口） | 169.4 ms | **≤ 120 ms**（热态 ≤ 60 ms） | **~40–60 ms** |
| **点 4**：`table.export`（29 信号全窗 CSV，raw） | N/A（`fsdbreport -csv`: 1,163.3 ms） | **≤ 700 ms（≥ 54 MiB/s，反超 `fsdbreport` ≥ 1.65×）** | **~520–580 ms（~68 MiB/s）** |
| **点 4**：`table.export`（29 信号全窗 CSV，clock_edge） | N/A（`fsdbreport -strobe`: 23,093.6 ms） | **≤ 2,000 ms（反超 `fsdbreport -strobe` ≥ 11×）** | **~700–1,200 ms** |
| **点 4**：`list.export`（29 信号全窗 `u64bin`） | 1,335.7 ms | **≤ 600 ms**（提速 ≥ 2.2×，文件格式 100% 兼容） | **~320–450 ms** |
| **不衰退保护**：`session.open(fsdb)` | 243.2 ms | **≤ 280 ms**（波动 ≤ +15%） | 持平 (~240 ms) |
| **不衰退保护**：`xdebug-session-cli` / `stdio` 8 信号热查 | 49.6 / 9.5 ms | **≤ 58 / 12 ms** | 持平或更优 |
| **不衰退保护**：W1 50 步连续查询（CLI / stdio） | 2,627.7 / 712.3 ms | **≤ 2,900 / 800 ms** | 持平或更优 |
| **不衰退保护**：AXI 首次冷扫 / 热查 / Cache RSS | 1,906 ms / 66 ms / 176 MiB | **≤ 2,100 ms / 75 ms / 195 MiB**，且 `xdebug.analysis_cache_benchmark` 全绿 | 持平或更优 |

---

## 6. 三轮独立评审与修复闭环设计（Review → Fix × 3）

全部 6 个实现批次合入分支并跑通单测后，强制执行三轮**独立视角、独立上下文**评审（每轮通过独立只读评审子 agent 对全量 `git diff` 与新增测试逐行审查，输出分级 Finding 列表 `P0 / P1 / P2`，全部修复后重跑验证）：

```mermaid
flowchart LR
    IMPL["Batch 1-6 实现完成<br/>全量初步回归绿灯"] --> R1["Round 1 独立评审<br/>正确性、语义等价性与边界安全"]
    R1 --> F1["Fix R1 + 独立 Commit<br/>补充边界单测 + 回归"]
    F1 --> R2["Round 2 独立评审<br/>性能、内存预算与零衰退审计"]
    R2 --> F2["Fix R2 + 独立 Commit<br/>重跑全维度 Benchmark 门禁"]
    F2 --> R3["Round 3 独立评审<br/>Schema/MCP/Skill/文档与代码质量终审"]
    R3 --> F3["Fix R3 + 独立 Commit<br/>全仓门禁 + 最终验收报告"]
```

### Round 1：正确性、语义等价性与边界条件深度评审
- **重点审查清单**：
  1. `contains_xz_value` 对所有边界输入（空串、前导空白、大小写、`0x`/`0b`、`8'h1z`、`'b{01,x0}` aggregate、非法字符、超宽 65536-bit）是否与原 `logic_value_from_fsdb_raw` 100% 等价；
  2. `signal.anomaly.inspect` 流式改造后，边界时刻（变化恰好发生在 `begin` 或 `end`、全窗 0 变化、全窗 1 变化、窗口尾部 `open_at_window_end`、`glitch` 最小 3 节点条件、`line_limit=0/1/超限`、`SIGNAL_NOT_LEAF` / 缺失信号部分失败）是否与原行为逐字段一致；
  3. `ClockIntervalScanner` 与 `ClockEdgeCache` 的最难边界：`before` vs `after` 在信号与时钟沿完全同拍跳变时、窗口起点恰好在时钟沿上、门控时钟/无时钟沿、初始 X/Z 态、`reset` 生效与释放沿、`max_samples` 与 `limit` / `decisive_proof` 同时存在时的截断计数、`FsdbIdentity` 变更后缓存失效、`VctHandle` 异常退出零泄漏。
- **准出标准**：R1 所有发现项修复完毕，新增针对性回归用例，提交 Fix R1 commit 并跑通全套功能 suites。

### Round 2：性能、复杂度、资源预算与零衰退专项评审
- **重点审查清单**：
  1. 逐行审查热循环是否残留隐式 `std::string` / `std::map` / `Json` 临时构造、冗余 `npi_fsdb_sig_by_name` 或 `fsdb_signal_width` 重复查询；
  2. 验证 `ClockEdgeCache` 64 MiB 预算限制、LRU 淘汰逻辑与超大时钟平滑退化回 L1 的行为，确认不会导致 `xdebug.analysis_cache_benchmark` 任何指标衰退；
  3. 审查 `StreamingTableExporter` 缓冲写入、错误路径临时文件清理（`AtomicArtifactPublisher`）、超大文件（>4 GiB 64-bit `ftello`/字节计数防 32-bit `long` 溢出）、高信号数（200 信号切换阈值）吞吐与 RSS；
  4. **宿主机实测复跑**全套 Benchmark（D1–D7）+ `xdebug.analysis_cache_benchmark`，对照第 5 节门禁表逐项核销，任何单项衰退必须定位根因并修复。
- **准出标准**：R2 所有性能与资源问题归零，全维度性能对拍表 100% 达标（只升不降），提交 Fix R2 commit。

### Round 3：契约、Schema、MCP、Skill、文档与可维护性终审
- **重点审查清单**：
  1. `table.export` 全链路契约一致性：`actions.yaml`、request/response schema（Draft-7 运行时兼容、零未生效参数、零未知字段、`description` 英文 / `x-description-zh` 中文双语规范）、examples、XOUT 渲染、错误返回结构化恢复字段；
  2. `xverif_mcp` 暴露与 `skills/xverif` 文档/示例/安装目录同步一致性（`diff -qr` 零差异）；
  3. `doc/agents/xdebug/` 架构说明同步与代码可维护性（无死代码、无冗余注释、无硬编码本机路径、所有 commit 历史干净清晰）。
- **准出标准**：R3 所有问题修复完毕，提交 Fix R3 commit；全部 6 个 schema 校验脚本 + 宿主机全套回归（`xdebug.*`、`skills.*`、`xverif_mcp.*`、`xdebug.analysis_cache_benchmark`）+ 最终 Benchmark 报告全部绿灯通过。

---

## 7. 完整回归验证命令清单（宿主机执行）

执行阶段将严格按仓库真实入口串行运行（使用仓库 `.conda-xverif/bin/python` 与 `.conda-xverif/bin/pytest`，宿主机设置 `XVERIF_TEST_EXECUTION_ENV=host`）：

1. **Schema 全链路 6 项检查**：
   - `.conda-xverif/bin/python xdebug/tools/sync_runtime_request_schemas.py --check`
   - `.conda-xverif/bin/python xdebug/tools/sync_response_schemas.py --check`
   - `.conda-xverif/bin/python xdebug/tools/sync_action_schema_hints.py --check`
   - `.conda-xverif/bin/python xdebug/tools/audit_runtime_schema_compatibility.py`
   - `.conda-xverif/bin/python xdebug/tools/validate_schema.py`
   - `.conda-xverif/bin/python xdebug/tools/validate_examples.py`
2. **Focused & 门禁 Suites（先用 `--xverif-plan` 核对 membership 后在宿主机串行执行）**：
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate fast`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.cpp_unit`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.scan_isolation`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.value_reader`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.contract`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.action_runtime_catalog`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.synthetic_existing`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.axi_vip`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.xif_event`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.analysis_cache_benchmark`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.native_xout_report`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xdebug.mcp_direct`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xverif_mcp.action_smoke`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate fast --xverif-suite skills.xverif`
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate fast --xverif-suite skills.public_docs`
3. **Skill 同步验收**：
   - 使用仓库 Makefile skill 安装目标同步到 `$HOME/.codex/skills`、`$HOME/.claude/skills` 与 `$HOME/.gemini/config/skills`，并逐 skill 执行 `diff -qr` 验证零差异。
4. **最终确定性全仓回归**：
   - `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression -n auto`（确认全仓确定性回归通过，零衰退）。
