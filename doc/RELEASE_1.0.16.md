# xverif 1.0.16

发布日期：2026-12-30

## 主题

面向芯片验证高频大窗口波形分析与批量表格导出的**全面性能优化与原生流式 `table.export`**：在严格保持既有 80 个公开 action 功能语义零变化与零衰退的前提下，系统攻克 `signal.anomaly.inspect`、`event.find`/`signal.statistics`/`window.verify` 大窗口时钟扫描、`list.export` 与原生 CSV/TSV 表格导出性能瓶颈，并历经 5 轮独立全维度评审（收敛至 **0 P0 / 0 P1**）全量加固。实测在 Session 模式下对 Synopsys `fsdbreport` 实现 D1–D6 速度与吞吐维度全面领先。

## 主要变更

### 1. `signal.anomaly.inspect` 流式 VCT 扫描与零分配 X/Z 检测（`ed00ba36`）

- **零分配 X/Z 判定**：`xdebug/src/core/value/logic_value.{h,cpp}` 新增 `fsdb_raw_has_xz` / `fsdb_raw_has_xz_span`，对纯二进制串采用单遍早退路径，覆盖标量、宽总线、位宽前缀与 packed-struct 聚合字面量，与 `logic_value_from_fsdb_raw` 逐项等价。
- **单遍流式扫描器 `VctScanner`**：新增 `xdebug/src/waveform/io/vct_scanner.{h,cpp}`，`signal.anomaly.inspect` 改为按信号直接流式遍历 `npiFsdbBinStrVal` 跳变并合并同拍 delta VC，消除全量跳变物化与重复 `LogicValue` 构造；8 信号 3.01ms 全波形 `unknown_xz` 扫描从 **5,324 ms 降至 139.5 ms（CLI）/ 96.7 ms（stdio）**，提速 **38×–55×**（快于 `fsdbreport -csv` + Python 4.5×–6.5×）。

### 2. 编译期槽位表达式求值、独立 `ClockEdgeCache` 与区间驱动扫描（`637efa9e`、`2c26aedd`）

- **表达式热循环零分配**：`Expression` 与 `StreamExpr` 新增编译期 `bind_slots()` / `evaluate_slots()` 槽位求值与零分配三态判断；`EventAnalyzer` 仅解包表达式实际引用的信号与字段（首非复位周期一次性校验未使用字段保持错误语义不变）。
- **独立会话级 `ClockEdgeCache`**：新增 `xdebug/src/waveform/io/clock_edge_cache.{h,cpp}`（独立于 `AnalysisRepository` canonical store，不影响协议缓存配额与契约），支持 `FsdbIdentity` 失效、默认 64 MiB / 硬上限 1 GiB 的 O(1) LRU 驱逐、严格 `XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES` 环境变量解析、有界负缓存（`oversized_limits_` ≤ 256 / `cold_skips_` ≤ 1024）以及多位宽非零时钟边沿与 L1 `edge_index` 100% 等价分类。
- **变化点区间驱动扫描 `ClockIntervalScanner`**：新增 `xdebug/src/waveform/common/clock_interval_scanner.{h,cpp}`，将 `event.find`、`signal.statistics`、`window.verify` 升级为仅在非时钟信号跳变处求值并按区间批量推进（缓存不可用或导出列含时钟本身时无缝回落 L1 `ClockSampleScanner`）：
  - `event.find`（全窗 301k 周期 AW 握手）：2,606 ms → **冷 101.4 ms / 热 CLI 51.4 ms / 热 stdio 20.9 ms**（快于 `fsdbreport -exp` 28.5×–138.4×，且 100% 精确匹配 Oracle 3,232 次）；
  - `signal.statistics`（全窗 301k 周期）：1,485 ms → **冷 131.8 ms / 热 CLI 65.7 ms / 热 stdio 31.6 ms**（快于 `fsdbreport` 11.5×–48.1×）；
  - `window.verify`（200us）：169.4 ms → **冷 82.2 ms / 热 CLI 38.3 ms / 热 stdio 8.6 ms**；
  - `event.export`（全窗 AW JSON）：3,624 ms → **203.3 ms**（提速 17.8×）。

### 3. 原生高性能流式 `table.export` 与 `list.export` 写入加速（`b30de5e3`、`ae6288dc`、`2d3148ce`）

- **流式核心 `StreamingTableExporter`**：新增 `xdebug/src/waveform/export/streaming_table_exporter.{h,cpp}`，支持 `raw`、`clock_edge`（复用 `ClockEdgeCache` 稳态行批量直写）与固定 `period` 三种采样模式，`N<=60` 采用 VCT 最小堆单次初始化、`N>60` 切换 `TimeBasedVcIterGuard`，配合 256 KiB 写缓冲、`AtomicArtifactPublisher` 原子临时文件发布、29-bit 分块大位宽十进制、packed-struct 聚合字面量三进制保留与 RFC 4180 CSV/TSV 转义、16 MiB preview 内存硬上限与满行 O(1) 提前终止扫描。
- **第 81 个公开 action `table.export`**：完整打通 `actions.yaml`、`action_contracts.py`、`non_sampling_response_contracts.py`、Draft-7 运行时兼容 request/response/internal schema、XOUT `@xdebug.table.export.v1` 协议渲染、`xverif_mcp` 自动投影与 `INSTRUCTIONS`、`skills/xverif`（含三端本地 skill 同步）及 `doc/agents/xdebug/` 架构文档。
  - 29 信号全窗 raw CSV（61,670 行 / 38.07 MiB）：**462.9 ms（82.2 MiB/s）**，快于 `fsdbreport -csv`（1,134.5 ms）**2.45×**，逐行 100% 精确一致；
  - 29 信号全窗 `clock_edge` CSV（301,351 行 / 186.12 MiB）：**冷 936.6 ms / 热 769.9 ms（241.8 MiB/s）**，快于 `fsdbreport -strobe`（22,960 ms）**24.5×–29.8×**；
  - 29 信号全窗 `period=10ns` CSV：**506.9 ms（367.2 MiB/s）**，快于 `fsdbreport -strobe` **45.3×**。
- **`list.export` 流式 VCT 写入优化**：`u64bin`（8 字节 memcpy 编码）与 `hex_tsv` 改用单遍流式写入与 `ScopedFile` 原子发布 `manifest.json`，29 信号全窗 `u64bin` 从 **1,335.7 ms 降至 295.5 ms（提速 4.52×，快于 `fsdbreport -csv` 3.84×）**，100/200 信号 200us 窗口提速 **10.7×–13.3×**（快于 `fsdbreport -csv` 15.9×–18.2×）。

### 4. 五轮独立全维度评审收敛加固（`9c2220eb`、`359b23b3`、`65e4efea`、`e5e3d9a0`、`eda46855`）

- 连续执行 5 轮独立只读全维度审计（覆盖正确性与边界、内存/RSS/OOM 安全、性能与 `request_deadline_checkpoint()` 超时响应、Schema/Contract/XOUT/MCP/Skill/文档卫生），发现收敛路径：`4/6/5` → `4/6/3` → `2/5/5` → `1/4/4` → **`0 P0 / 0 P1 / 3 P2`**，所有 P0/P1/P2 问题均已完成修复并补齐单元与契约回归测试。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、`xloc`、`mcp_ssh` 以及 `xdebug` tool version 共 13 处版本号统一升级至 `1.0.16`。

## 验证

- 前置提交 `eda46855` 已于宿主机（`XVERIF_TEST_EXECUTION_ENV=host`）串行完成全量验收：
  - 全仓 `fast` 门禁（全部 33 个套件）：**1,468 passed + 56 subtests passed（0 failed）**；
  - MCP 端到端套件（`xdebug.mcp_direct`、`xverif_mcp.action_smoke`）：**5/5 passed**；
  - 全部 11 项 schema / example / reference 同步与 Draft-7 审计通过，三处已安装 `skills/xverif` 目录 `diff -qr` 零内容差异；
  - 等价性对拍（16/16 L2/L1、61,670 行 `table.export` vs `fsdbreport`、`N>60` `TimeBasedVcIterGuard` 全模式对拍）、19/19 零衰退门禁及全维度 D1–D6 `fsdbreport` 对比实测全部通过。
- 按用户指令，本次发布提交仅升级版本号与发布说明，不重复执行回归。
