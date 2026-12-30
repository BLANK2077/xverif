# xverif 1.1.0

发布日期：2026-12-31

## 主题

面向 `xdebug` 轻量波形查询与长会话运行的**系统性内存优化与延迟提速**：在严格保持全部公开 action 功能语义零变化的前提下，通过纯波形初始化瘦身、引擎后置匿名内存水线与按需 NPI VC 卸载（配迟滞堆修剪）、`scope.list` 有界 Top-K 流式收集、`signal.changes` / 无时钟 `signal.statistics` 有界流式扫描，以及 `EdgeIndexSource` 远距离时钟边沿直接重锚，大幅压降长会话、大波形、多信号层级与大跨度时钟采样场景下的常驻/峰值内存占用并显著提速；全量改动历经 5 轮独立对抗评审（收敛至 **0 P0 / 0 P1 / 0 P2**）并完成全仓验证。

## 主要变更

### 1. 引擎后置匿名内存水线与按需 NPI VC 卸载（`1c41d946`、`7487e95c`、`5b87ddd8`、`4962438e`、`cbfbdd5d`）

- **新增 `EngineMemoryController`（`xdebug/src/engine/engine_memory_guard.{h,cpp}`）与环境变量 `XDEBUG_NPI_VC_CACHE_MAX_BYTES`**：
  - 默认水线 `64 MiB`（`67108864` 字节，上限 `16 GiB`，设为 `0` 表示每次波形/组合 action 后立即调用 `npi_fsdb_unload_vc` 释放 NPI VC 缓存）；在 `SessionManager::ensure_session` 与 `server_main` 双端启动严格解析（拒绝空串、空白、正负号、越界与溢出，失败返回结构化 `INVALID_CONFIG`）。
  - 在全部传输路径（UDS/TCP `handle_client` 与 `file` transport `file_transport_loop`）完全析构 `ActionResourceScope` 与所有请求/响应/claim 缓冲区后，于 `g_npi_request_mutex` 保护与 `try/catch(...)` 兜底中执行维护；大响应（`>= 4 MiB`）发包后优先执行 `malloc_trim(0)`。
  - 通过零堆分配流式 POSIX 读取 `/proc/self/status` 的 `RssAnon`（支持 EDA 多补充组超长 `Groups:` 行且严格校验 `kB` 单位），扣除 `AnalysisRepository` 与 `ClockEdgeCache` 常驻估算以隔离受管 C++ 缓存；采用迟滞修剪水线（`min(16 MiB, XDEBUG_NPI_VC_CACHE_MAX_BYTES)`）避免常驻 VC 低于预算时逐请求重复扫描 glibc 堆，超过预算时先尝试修剪再执行 `npi_fsdb_unload_vc` 并刷新基线。
- **实测效果（225 MiB 波形 `vc_200m` 长会话纯 `value.at`：64 总线 × 20 点 + 1024-bit 宽总线 × 20 点）**：
  - 最终 RSS：**602.30 MiB → 90.93 MiB（-511.37 MiB / -84.9%）**；
  - 峰值 HWM：**602.30 MiB → 193.55 MiB（-408.75 MiB / -67.9%）**，64 总线阶段峰值稳定压在 **158.83 MiB**（基线 526.62 MiB，**-69.8%**）；
  - 标准 `vc_200m` 混合会话最终 RSS **171.36 → 92.04 MiB（-46.3%）**、峰值 HWM **350.68 → 167.69 MiB（-52.2%）**。

### 2. 纯波形初始化瘦身与真实 VCS FSDB VCT 预热约束固化（`a4e800b6`、`9a655f4f`）

- 纯波形 session（仅 `fsdb` 无 `daidir`）初始化 `npi_init` 不再重复透传 `-ssf`（仅在 `has_daidir && has_fsdb` 组合模式下透传），减少启动阶段冗余固定匿名内存。
- 实测真实 VCS 导出的多块 AXI VIP FSDB（`real_axi_5m_51ksigs`，5.36 MiB / 51k 信号）发现对未预热宽信号 VCT 直接 `npi_fsdb_goto_time` 会触发 `libNPI` 2.6× 大块 mmap VC 分配；明确保留 `OffsetCursor::read_at()` 的 `file_min` 预热并在代码注释中固化该实测约束，同时加固回滚失败时 `has_position_` 复位。
- 实测 4 个真实项目 VCS 波形（`real_time_scale_8k`、`real_stream_60k`、`real_apb_479k`、`real_axi_5m_51ksigs`）内存全部下降，其中 `real_axi_5m_51ksigs` 最终 RSS **115.10 → 112.18 MiB（-2.5%）**、总耗时 **1,715.8 → 1,621.4 ms（-5.5%）**。

### 3. `scope.list` 有界 Top-K 流式收集与按作用域局部去重（`baa8b2e0`、`7487e95c`、`5b87ddd8`、`43d10db8`、`4962438e`）

- 新增局部 RAII 信号迭代器守卫 `FsdbSigIterGuard`（`xdebug/src/core/npi/resource_guard.h`），同一时刻最多持有一个活跃 NPI 信号迭代器。
- `scope.list` 以紧凑非 JSON 记录 `CompactScopeRecord` + 有界最大堆 `BoundedScopeCollector(max_rows)` 替代全量 `nlohmann::json` 物化与全局 `std::map` 排序，仅对最终保留的 `<= max_rows` 行构造 JSON；采用同 `scope_path` 分组、透明同路径子作用域拍平、DFS 祖先栈 `active_scope_seen` 局部去重与非单调层级无损两轮全局去重回退（正常单调 FSDB 保持单轮 `O(depth)` 额外内存，零精度损失）。
- **实测效果（`scope.list(level=1, max_rows=50)`）**：
  - 50k 信号：最终 RSS **152.09 → 107.49 MiB（-29.3%）**，耗时 **1,352.5 → 206.7 ms（6.5× 提速）**；
  - 200k 信号：最终 RSS **321.98 → 144.98 MiB（-55.0%）**，耗时 **5,677.5 → 787.9 ms（7.2× 提速）**；
  - 500k 信号：最终 RSS **655.93 → 222.21 MiB（-66.1% / -433.7 MiB）**，峰值 HWM **695.43 → 223.08 MiB（-67.9% / -472.4 MiB）**，`[heap]` **559.28 → 114.32 MiB（-79.6%）**，耗时 **13,467.5 → 1,843.8 ms（7.3× 提速）**。

### 4. `signal.changes` 与无时钟 `signal.statistics` 有界流式扫描（`c3cce0b0`）

- 在 `xdebug/src/waveform/server/service/signal_analysis.cpp` 抽取共享流式 `scan_signal_changes()`，统一服务 `read_signal_changes()`、`ai_signal_changes()` 与无时钟 `ai_signal_statistics()`，消除全量跳变向量物化与二次深拷贝，在 O(1) 额外缓冲下精确维护总行数、有效跳变数、首末值、首末时间与活跃突发统计。
- `vc_200m` 全窗 `signal.changes(line_limit=20)` 峰值 HWM **350.68 → 167.69 MiB（-52.2%）**，最终 RSS **171.36 → 92.04 MiB（-46.3%）**，耗时持平略快（4,817.2 → 4,791.4 ms）。

### 5. `EdgeIndexSource` 远距离时钟边沿直接重锚（`7c71f435`、`7487e95c`）

- `xdebug/src/waveform/io/edge_index.{h,cpp}` 新增 `EdgeIndex::clear()` 与 `EdgeIndexSource::anchor_at()`，`ensure_forward_until()` / `ensure_backward_until()` 线性扩展超过 64 步时直接通过 `npi_fsdb_goto_time` / `npi_fsdb_goto_time_edge` 重锚定位并释放旧窗口缓冲，避免跨数十万周期把整条时钟边沿表线性物化进内存。
- **实测效果（`vc_200m` 30 万周期跨度双点时钟采样 `value.at`）**：耗时 **471.5 → 47.2 ms（-90.0% / 10.0× 提速）**，`[heap]` **8.27 → 3.05 MiB（-63.1%）**，最终 RSS **103.11 → 91.05 MiB（-11.7%）**。

### 6. 五轮独立评审收敛加固、回归测试与文档同步（`8896aa8b`、`7487e95c`、`5b87ddd8`、`43d10db8`、`4962438e`、`cbfbdd5d`）

- 连续执行 5 轮独立只读对抗评审，收敛轨迹：`0/3/3/3` → `0/1/2/3` → `0/0/1/2` → `0/0/0/2` → **`0 P0 / 0 P1 / 0 P2`**（第 4/5 轮 P3 卫生项亦全部收口）。
- 新增 C++ 单元测试 `test_engine_memory_guard`（并同步注册到 `xdebug/Makefile` 与 `testinfra/leaf/run_xdebug_cpp_units.py`）、扩展 `test_env_config` 与 `test_value_reader`，并在 `test_value_reader.py`、`test_scan_isolation.py` 补齐 `XDEBUG_NPI_VC_CACHE_MAX_BYTES` 启动严格校验、`=0` UDS/file 传输及组合查询稳定性、>64 步正/逆向 `strict`/`level1` 与 `cycle-offset` 重锚、`scope.list` Top-K 与 pattern 过滤、以及 `signal.changes` / 无时钟 `signal.statistics` 流式截断等价性回归。
- 同步更新 `xdebug/README.md`、`xdebug/help.txt`、`xdebug/src/api/generated_help_text.inc`、`doc/agents/xdebug/{architecture,shared-components,log}.md` 与 `skills/xverif/references/surfaces/cli.md`（并完成三端本地 skill 安装与 `diff -qr` 验收）。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、`xloc`、`mcp_ssh` 以及 `xdebug` tool version 共 13 处版本号统一升级至 `1.1.0`。

## 验证

- 前置提交 `4962438e` 与 `cbfbdd5d` 已于宿主机（`XVERIF_TEST_EXECUTION_ENV=host`）串行完成验证：
  - `make -C xdebug -j4 all cpp-unit-binaries` 编译 0 warning；
  - 全仓 `fast` 门禁（1,474 项）全量通过（修复单测硬编码 `/tmp` 路径后复跑 `testinfra.unit`、`xdebug.cpp_unit`、`skills.xverif` **84/84 passed**）；
  - `skills/xverif` 已通过 `make install-xverif-skill` 同步至 `~/.codex/skills/xverif`、`~/.claude/skills/xverif`、`~/.gemini/config/skills/xverif` 并完成 `diff -qr` 验收；
  - 覆盖 5 个 VC 规模波形、5 个信号规模波形、4 个真实项目 VCS 波形以及长会话/远距离时钟采样专项的全量内存与延迟基准对比全部验收通过。
- 按用户指令，本次发布提交仅升级版本号与发布说明，不重复执行回归。
