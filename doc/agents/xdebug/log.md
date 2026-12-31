# xdebug 架构说明书维护日志

## 2026-12-31 `session.open` 调度器提交参数与四类缓存按会话覆盖

- **四类引擎缓存统一 256 GiB 上限与按会话隔离覆盖**：`XDEBUG_NPI_VC_CACHE_MAX_BYTES`（默认保持 64 MiB）、`XDEBUG_ANALYSIS_CACHE_MAX_BYTES`（默认 1 GiB）、`XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES`（默认 2 GiB）与 `XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES`（默认 64 MiB）统一上限提升至 256 GiB（`274877906944` 字节），并在 `session.open` 新增同名可选 `args` 参数。`SessionManager` 对参数与环境变量做严格校验（区分 `INVALID_ARGUMENT` 与 `INVALID_CONFIG`、`soft <= hard`、`hard >= 1`），仅在 `spawn_server` 的 `execve` 子进程环境中注入该会话覆盖值，不污染父进程或其他会话；`server_main` 启动时同样对 `XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES` 做严格校验并记录 `npi_vc_cache.initialized` / `clock_edge_cache.initialized` 生命周期事件。
- **LSF `bsub_args` 与 Slurm `salloc_args` 对称按会话覆盖**：`xverif_loop` 与 `xverif_mcp` 新增 `XVERIF_LSF_BSUB_ARGS` / `XVERIF_SLURM_SALLOC_ARGS` 环境变量，并在 `xverif_debug_session_open`、`xverif_cov_session_open`、UDS loop wrapper 与 SDK-free `xdebug_lsf`/`xcov_lsf`/`xdebug_slurm`/`xcov_slurm` 支持按会话传 `bsub_args` / `salloc_args`（含 `-q` / `-p/--partition` 队列覆盖、`-M`/`--mem`、`-n`/`-c`、多 `-R` 等安全白名单参数）。锁定可执行前缀（禁止通过参数改写 `bsub`/`salloc` 可执行文件或注入位置命令）、禁止覆盖 xverif 托管的 `-J`/`-W`/`-env`/`-t`/`-N`/`-n`/`--` 及破坏 stdio-loop 的 IO 参数、按后端 fail-closed（非目标后端立即拒绝）、在 `scheduler.requested/effective/submitted` 发布真实提交证据；明确区分“节点机器内存（`bsub_args`/`salloc_args`）”与“xdebug 内部缓存预算（四个 `*_cache_max_bytes`，其中 `npi_vc_cache_max_bytes` 仅为动作后 VC 卸载水线，不限制进程总 RSS）”。

## 2026-12-30 轻量波形查询与长会话内存优化（方案 1）

- **纯波形初始化瘦身与实测约束**：纯波形 session（仅 `fsdb` 无 `daidir`）初始化 `npi_init` 不再重复透传 `-ssf`，降低 session 打开阶段固定匿名内存；经真实 VCS AXI VIP 多块 FSDB 实测验证，`OffsetCursor::read_at` 保留 `file_min` 预热以避免未预热宽信号 VCT 触发 libNPI 2.6× 大块 mmap VC 分配。
- **引擎后置匿名内存水线与按需 VC 卸载**：新增 `src/engine/engine_memory_guard.{h,cpp}` 与严格启动校验环境变量 `XDEBUG_NPI_VC_CACHE_MAX_BYTES`（默认 64 MiB，`0` 表示每次波形 action 后立即卸载，上限 16 GiB）。在 `g_npi_request_mutex` 保护下、请求 `ActionResourceScope` 析构后基于 `RssAnon` 扣除 `AnalysisRepository` 与 `ClockEdgeCache` 估算跟踪未受控 NPI VC 增长，按阈值触发 `malloc_trim(0)` 与 `npi_fsdb_unload_vc`，并对 `>= 4 MiB` 大响应发包后追加一次堆收缩；长会话纯 `value.at`（225 MiB 波形、64 总线 + 1024-bit 宽总线）最终 RSS 下降 85%、峰值 HWM 下降 68%。
- **`scope.list` 有界 Top-K 流式重构**：`src/engine/service/actions/waveform/scope_list.cpp` 与 `FsdbSigIterGuard` 改为紧凑记录 + 有界最大堆 Top-K + 按作用域局部去重 + 局部 RAII 迭代器，延迟到最终 `<= max_rows` 行构造 JSON，50 万信号波形 `scope.list(level=1, max_rows=50)` 峰值 HWM 降幅 68%、耗时提速 7×。
- **`signal.changes` / 无时钟 `signal.statistics` 有界流式化**：`src/waveform/server/service/signal_analysis.cpp` 抽取共享流式 `scan_signal_changes()`，消除全量 `changes` 向量物化与二次深拷贝，在 O(1) 额外内存下保持全部统计、首末值与证据行完全一致。
- **`EdgeIndexSource` 远距离直接重锚**：`src/waveform/io/edge_index.{h,cpp}` 在超过 64 步线性扫描时直接重锚定位并释放旧窗口缓冲，225 MiB 波形 30 万周期跨度双点时钟采样 `value.at` 耗时缩短 94.5%（18× 提速）、堆内存降幅 63.5%。

## 2026-12-29 波形热路径性能优化与原生流式 `table.export` Action

- **异常检测与四态快速路径**：`xdebug_core::fsdb_raw_has_xz` 与 `contains_xz_value` 改为零分配快速扫描（修复宽总线 1024-bit 走 `hex` 反复展开问题）；新增 `src/waveform/io/vct_scanner.{h,cpp}`，`signal.anomaly.inspect` 改用 `npiFsdbBinStrVal` 单遍流式 VCT 扫描（5,324 ms → ~129 ms，提速 41×，保持 findings/counts 逐项等价）。
- **大窗口时钟扫描 L1/L2 双层升级**：`Expression` 与 `StreamExpression` 新增编译期槽位索引（`bind_slots` / `evaluate_slots`）消除每拍 `std::map` 查找；新增独立会话级 `ClockEdgeCache`（`src/waveform/io/clock_edge_cache.{h,cpp}`，默认 64 MiB LRU，与 `AnalysisRepository` 完全隔离，小窗首次跳过冷建并于第 2 次自动预热）与 `ClockIntervalScanner`（`src/waveform/common/clock_interval_scanner.{h,cpp}`，按非时钟变化推进并二分切分时钟沿区间），接入 `event.find`（含 `record_cap` 有界记录构造）、`signal.statistics` 与 `window.verify`，大窗口热态延迟降幅 20–100×。
- **流式表格导出与 `list.export` 提速**：`waveform_exporter.cpp` 改为单 VCT 流式扫描 + 单遍 `value/known_mask` 编码 + 256 KiB 缓冲写入（`list.export(u64bin)` 1,330 ms → 400 ms，输出 100% 逐字节一致）；新增 `StreamingTableExporter` 与一等公开 action `table.export`（支持 `signals`/`list`/`axi`/`apb`/`ahb`、`raw`/`clock_edge`/`period`、`csv`/`tsv`、`hex`/`bin`/`dec`、`tick`/`ps`/`ns`/`us`、`skip_no_transition`、`max_rows`、原子落盘与有界预览），全窗 29 信号 raw CSV 达 ~102 MiB/s（3.3× 快于 `fsdbreport -csv`），`clock_edge` 达 ~249 MiB/s（31× 快于 `fsdbreport -strobe`）。

## 2026-12-29 多版本 VCS/Verdi 统一编译目录与 MCP / SDK-free CLI 路由

- **统一分版本产物目录与构建隔离**：根 `Makefile` 新增 `XVERIF_DIST_DIR`（默认 `dist/`，统一 `abspath` 规范化）、`TOOLCHAIN_ID` 与 `dist` / `dist-xdebug` / `dist-xcov` / `dist-clean` 目标；`xdebug/Makefile` 与 `xcov/Makefile` 支持按 `TOOLCHAIN_ID` 隔离 `build/toolchains/<key>` 中间目录（含并发隔离的 `$(BUILD)/api/generated_*.inc`）并支持版本级 `CXX`/`EXTRA_CXXFLAGS`/`EXTRA_LDFLAGS`；`mk/npi.mk` 自动探测 `LINUX64`/`linux64`。默认单版本 `make` 保持原路径零破坏，`make clean` 不删除 `dist/`（注意无 `TOOLCHAIN_ID` 的 `make clean` 会连带删除 `build/toolchains/` 中间缓存）。
- **跨版本源码适配与 ABI 预检**：新增 `tools/build_toolchains.py` 与 `xverif_loop/toolchains/staging.py`（支持每版本配置 `build.cxx`/`cxxflags`/`ldflags`/`source_dir`/`patch`，补丁经路径穿越/绝对路径/符号链接校验后在独立临时 git 边界内安全应用，不污染主工作树）与 `xcov/tools/check_ucapi_abi.py`（编译期 `static_assert` 对照 `$VCS_HOME/linux64/include/covdb_user.h` 校验 98 项 UCAPI 常量，免疫 `noexec /tmp`）；`build_manifest.json` 记录构建溯源并合并 targets，运行时容忍跨分支/补丁产物。
- **共享路由层（MCP + SDK-free CLI）**：新增 `xverif_loop/toolchains/`（`config.py`、`detector.py`、`resolver.py`、`env_builder.py`、`doctor.py`、`staging.py`）与 `tools/xverif-toolchain-doctor`。未配置 `XVERIF_TOOLCHAINS_CONFIG` 时 100% 保持原单版本行为；配置后纯 Python 零 EDA 依赖探测 `daidir`/`fsdb`/`.vf`/`.vdb` 版本，遵循 `daidir` 优先且缺失维度由 `fsdb` 补全、精确 `(vcs, verdi)` 对匹配、未命中时带 warning 回退按 VCS 版本匹配、按 `normpath`/`realpath` 剥离旧 EDA/Python 变量与 `LD_LIBRARY_PATH`/`PATH`/`PYTHONPATH` 段防污染；`xdebug-engine` session daemon 切换到每 session 专属 `sessions/<session_dir>/work` 防止并发多版本争抢共享 CWD；严格遵守 MCP LSF 不启用 `-env all`/指纹合同（仅已加载 `xverif_lsf.env.json` 的 SDK-free LSF 更新 per-session `remote_env` 指纹），并在 `mcp_ssh` 下递归拦截含敏感变量名、畸形或超 120 KiB 的 inline 配置。

## 2026-12-28 Verdi 2022~2025 跨版本运行时适配

- **链接标签改为 `DT_RUNPATH`**：`xdebug/Makefile` 的 `LDFLAGS` 增加 `-Xlinker --enable-new-dtags`，使 `xdebug/libexec/xdebug-engine` 生成 `DT_RUNPATH` 而非 `DT_RPATH`，运行时可通过 `LD_LIBRARY_PATH` 切换 `VERDI_HOME` 对应的 NPI 库，编译期路径仅作兜底。
- **wrapper 环境对齐与 Qt5/SSL 路径补齐**：`tools/xdebug` 保持严格要求显式设置 `VERDI_HOME`（不做静默回退），统一将 `NOVAS_HOME` 对齐为 `VERDI_HOME`，并在目录存在时将 `$VERDI_HOME/platform/linux64/lib/Qt5/lib` 与 `.../depends/ssl` 前置到 `LD_LIBRARY_PATH`。
- **防回归守卫**：`xdebug/tests/static/test_npi_toolchain_contract.py` 固化 `DT_RUNPATH`、`AstExtractor::decompile` 3 参数调用以及不依赖真实 Verdi 的 `tools/xdebug` 环境拼接单元测试。

## 2026-12-27 全仓全面审查与分层整改落地

- **架构低延迟化（方案 2）**：`xdebug/xdebug` 前端彻底剥离 `libNPI.so`/`libnpiL1.so` 动态依赖，`EngineAdapter` 为热态 `target.session_id` 查询增加进程内 UDS/TCP/file RPC 快路径（保留完整前后端分离与 LSF/Slurm 兼容），增加 `routing.output_format="json"` 跳过 JSON 模式冗余 XOUT 构建，消除 `json_convert.h` 序列化往返并改用 compact IPC JSON，压缩 `batch.response.schema.json`（5.48 MB → 2.06 MB）。
- **核心/波形/协议/Stream/设计追踪缺陷修复与性能提速**：修复 session 生命周期/flock/auth_token/`ProcessRunner` 超时与多处波形/时间/光标/表达式/APB/AHB/AXI/Stream/Design/Combined Trace 缺陷；AXI 引入位宽缓存与 COW outstanding map、Stream 改走 `ClockSampleScanner` 单次扫描与零 map 构造、scanner 复用单 `ClockSample` 增量更新、`trace.x_origin` 复用 `SignalValueReader` 与缓存并补齐 deadline checkpoint。
- **XOUT 保真与 AI 报错准确度**：修复 `batch` 混合结果、`schema` 嵌套展开、`signal.statistics`/`stream.query`/`axi.query` XOUT 投影及 `CLOCK_NOT_FOUND`、`oneOf` discriminator、严格 `did_you_mean`、`correct_example` 合法性校验。
- **可维护性清理**：删除死文件 `event_handlers.cpp`、`design_postprocess.*`、`trace_bfs_engine.*` 及 `runtime_schema_validator.cpp` 遗留未使用函数；修复 `sync_runtime_request_schemas.py` 中 `ADDITIONAL_ARG_SCHEMAS` 被历史 schema 覆盖的自遮蔽问题。

## 2026-12-06 取值中间件 S5：区间扫描与 trace/list 收口

- `ClockSampleScanner`/`ClockExpressionSampleScanner` 改为
  `SignalValueReader::scan_changes` 单次变更流；点查、游标、扫描共用
  `edge_transition_matches` 的 strict 判沿，x/z 时钟上 `x→1` 在扫描类 action 中
  也不再计沿（与点查一致）。
- `signal.changes`/`signal.statistics(raw)`/`signal.stability`/`signal.xz_verify`
  改用 reader 变更流；combined trace 值读取与 X onset 回溯改走 reader，删除
  `SignalChangeCursor`。
- `list.first_change`/`list.export`/sampled pulse 初值改走 reader；删除无调用者的
  `value_scope` handler、`stream_signal_values.cpp` 与 `read_sig_*` 遗留 helper。
- 性能修复：`scan_changes` 改为零拷贝回调（`time, values, changed_indices`），
  scanner 只维护上一 group 的 clock raw 与按 changed 增量更新的字符串快照；
  消除长波形首扫的每-group `ReaderCell` 向量拷贝（AXI VIP 6.1s→19.1s 退化恢复为 6.2s）。

## 2026-12-06 取值中间件与点查时间偏移

- 新增 `src/waveform/io/` 取值中间件（Offset/EdgeIndex/CursorPool/SignalHandles/
  SignalValueReader）；FSDB 取值原语迁移到该层，删除死代码 `SampleCache`，
  点查三列共用同一边沿索引。
- `value.at`/`verify.conditions`/`expr.eval_at` 与 trace 点查支持
  `offset`/`entry_offsets`；δ≠0 才输出 `origin_time`/`origin_times`/`clamped`，
  δ=0 响应逐字节不变；cycle 偏移按 clock+edge 的沿 rank 计数，strict 为默认沿语义。
- `@name±Kcycle(clock)` 游标偏移共用 EdgeIndex 单次定位；5 处 clock sample 解析
  统一到 `clock_sample_parse.*`。

## 2026-09-07 MCP 环境配置清理

- MCP 始终注册全部工具并提供状态修改、通用输出和 batch；移除工具权限判断与输出根目录限制。
- 下游 action 输出参数原样传递，保留原生路径校验及 managed session guard。
- SDK-free 删除无效通用超时；MCP one-shot 默认 360 秒独立读取，阶段超时继续严格校验。

## 2026-09-04

- 统一 XOUT 第一段的 summary 投影：补齐 canonical output path、session identity、范围与
  完整性证据，并按字段语义和值关系删除同义字段；投影只作用于 XOUT 副本，不改变 JSON。
- 允许 config/stream 领域段在 summary 完全重复时直接成为第一段；73 个公开 action 均由
  native XOUT 合同声明首段必要字段，专用 renderer 继续保持既有后续段落与视觉风格。

## 2026-08-16

- 新增公共 atomic artifact publisher，APB、AXI、stream exporter 统一使用同目录暂存、
  文件 `fsync`、create-new 发布、整组失败回滚和目录 `fsync`；同 prefix 重试或并发导出
  不覆盖既有结果，普通失败返回后不遗留部分 artifact set 或临时文件。
- 新增独立 C++ publisher 测试，覆盖已有目标、stream 写失败、重复目标和双进程并发发布；
  APB/AXI/stream 的公开文件名、meta 内容与 response 合同保持不变。

## 2026-08-12

- 新增 `apb.export` 公开合同：完整 time range、顶层 direction/address、固定 8 行 preview
  或单 TSV/CSV data artifact + meta；响应分别发布扫描/范围内/匹配/预览/artifact bytes
  与 canonical completeness，不提供 query/stream fallback。
- logging 降级改为进程内累计并仅首次向 stderr 输出无敏感上下文的稳定告警；公开
  session manifest 解析失败时保留原文件。`trace.driver/load` 内部 evidence JSON 解码
  失败改为聚合 diagnostic，并以 `analysis_complete:false` 和
  `analysis_internal_json` 完整性范围显式发布，JSON/XOUT 均透传。

## 2026-07-28

- `rc.generate` 删除 group 配置中的 `expanded` 输入；保留 subgroup 递归，生成的
  `addGroup` / `addSubGroup` 固定不带 `-e`，旧 `expanded` 配置明确报错。
- `trace.x` 以非 port 的 RHS/control 语义前缀归并 module port、
  interface/modport/ref alias 路线，只返回最终有效链，并在归并后应用
  `limits.max_chains`。
- `trace.active_driver_chain` 将 runtime/schema 的 `max_depth` 默认值统一为 8，并从
  公共 limits 合同删除未消费的 `max_alias_candidates`。

## 2026-07-20

- 清理运行时本机路径绑定：统一临时目录解析，ProcessRunner 支持通过 `PATH` 查找系统工具，日志打包不再固定工具或临时目录绝对路径。
- 删除未消费的旧 AXI/VIP 默认根与真实波形脚本死默认值；真实 VIP 环境只由 suite 依赖和环境变量提供。

## 2026-07-18

- `trace.x` 升级为受 `max_chains` 约束的多分支 DFS：RHS/control 同等按 X 可见性
  追踪，每个分支逐跳重新定位 X onset；XOUT 复用 source grouping 并在末尾列出 chain。
- `trace.x` 与 `trace.active_driver_chain` 在 max-depth frontier 返回 signal/time/value
  和可直接调用的续查/增深建议；含 X 的值统一使用带宽与 `'h`/`'b`/`'d` 前缀。

- 新增 experimental combined action `trace.x`：查询点含 X 时复用 active-trace 图穿过
  assignment、module port、interface/modport 和更早 active time；控制 X、动态 select
  等候选原因保持 `best_effort` 证据等级。
- `value.at` / `value.batch_at` 的 clock 改为可选：无 clock 直接点读精确 FSDB time，
  有 clock 保持原采样上下文；默认 hex，公开值统一使用 `'h` / `'b` / `'d` 前缀。
- 新增正式 VCS `-xprop=tmerge` fixture 与 regression suite，覆盖跨 always/module/
  interface、控制 X、直接 driver X、越界 bit-select 和 temporal active trace。

## 2026-07-16

- 建立分析缓存 Phase 0 test-only probe、APB/AXI/stream size estimator 与 nightly
  `xdebug.analysis_cache_benchmark`，固化独立 engine 的 cold/hot、scanner、RSS、
  estimated bytes 和 stream compact JSON/XOUT golden。
- 基于 AXI stress 与 20,000-transfer stream 实测冻结 estimator safety factor 2.0、
  soft 1 GiB、hard 2 GiB，以及后续 repository/columnar/cache 阶段的性能和内存门槛。
- Phase 0 不改变 public action、schema、扫描范围、排序或输出；AnalysisRepository
  仍按独立计划后续实施。
- 完成 Phase 1 engine-owned `AnalysisRepository`：strict soft/hard 环境合同、2.0
  safety-factor accounting、typed canonical store、独立 lazy index、index-first 纯 LRU、
  building/ready 回滚、oversize、hard-limit/bad_alloc 和 generation cursor。
- stream config replace 改为同目录 temp + fsync + atomic rename，并仅在成功后以忽略
  name/description 的语义 fingerprint 通知 repository；同语义复用，差异语义失效。
- 完成 Phase 2 AXI repository 迁移：保留既有 `AxiTransactionTracker`/`AxiResult` 和
  输出顺序，所有 AXI action 复用单次 canonical scan；address、ID、handshake index
  独立 lazy build，cursor 按 generation 在 soft LRU 重建后续用。
- AXI 扫描与 index 构建纳入 working-set/hard-limit accounting，best-effort bad_alloc
  转换为结构化内存错误；由 AXI response schema 生成器统一发布预算错误字段。
- 完成 Phase 3 APB repository 迁移：APB query/statistics/transfer_window/cursor 复用单次
  canonical scan；扫描期冻结既有地址解析语义，AddressIndex 独立 lazy build 和记账。
- APB canonical/index 构建纳入 working-set/hard-limit accounting，soft LRU 后 generation
  cursor 按原 position 续用；APB VIP 与 nightly benchmark 固化单扫描、逐出和硬上限合同。
- 完成 Phase 4A Stream 列式 base 与单请求 QueryView：所有 sample 保留 summary/stall/XZ
  最小元数据，完整 beat/stable fields 仅按 transfer column 保存，packet 仅保存 transfer
  引用、边界、channel 与 stable mismatch。
- 三个动态 stream action 默认使用新 analyzer；test-only legacy adapter 在正式 stream
  suite 中逐字段比较 summary、transfer/stall、query packet projection 与 filter evidence，
  不提供 public bypass。nightly benchmark 固化 cold P95、RSS 上限和至少 25% RSS 降幅。
- Phase 4A 尚不启用跨请求 cache；stream full/range scope、repository 复用、预算/LRU 与
  schema/skill 合同留在独立 Phase 4B 实施。
- 完成 Phase 4B Stream repository 迁移：`stream.query`、`stream.export` 与动态
  `stream.validate` 共享版本化语义 base，`cache_scope` 默认 `full` 并支持显式 `range`；
  静态 validate 不创建 cache entry。
- range 优先复用同语义 full；full 成功发布后事务性清除同语义 ranges，失败保持旧
  ranges；不同 ranges 不合并或自动提升。soft LRU、hard-limit 预扫描拒绝和 config
  replace 语义失效均由正式 stream/unit/benchmark 回归固化。
- 同步 native schema、request examples、MCP schema projection 与 xverif skill 决策指导；
  hard-limit 后只允许调用方显式发起新的 range 请求，engine 不缩小范围或切换 backend。

## 2026-07-14

- 新增 `apb.statistics` / `axi.statistics`，基于 canonical 协议缓存按方向、AXI ID 与
  exact/range/mask 地址过滤统计 completed transaction；补齐 APB scan diagnostics，
  XOUT 固定解释 `unresolved_transaction_count`，避免 AI 猜测字段语义。
- 删除 Stream `data_fields` 配置和 runtime 兼容路径，命名逐拍字段统一使用
  `beat_fields`；inline schema 与 config file parser 均明确拒绝旧字段。
- 为 `stream.query` 增加扫描期多字段 exact/range/mask 过滤，data、beat 和
  packet-stable 字段在过滤视图内统一；packet 按 SOP/EOP 边界匹配并返回整包。
- 抽取通用任意位宽 value filter helper，Stream、APB statistics 和 AXI
  statistics 共用 literal 解析、三态 AND 与 mask/XZ 判断。

## 2026-07-07

- 初始化 `doc/agents/xdebug/` 说明书目录。
- 建立入口页、架构分层、action 开发、统一组件、通信协议、log、session、schema 校验、编码要求和测试矩阵。
- 根目录 `AGENTS.md` 引用本说明书，要求 xdebug 架构和 action 相关变更同步维护。

## 2026-07-09

- xverif skill 拆分为 `xverif-cli` 和 `xverif-mcp` 后，更新 `action-development.md` 的 skill 同步清单。
- 新增/修改 xdebug action 时，需要同时检查 CLI JSON envelope 文档和 MCP tool 参数壳文档是否需要同步。

## 2026-07-09

- 执行 xdebug 错误反馈、输出合同与表达式统一计划后，同步更新说明书中的 public 参数词典和错误提示要求。
- `schema-validation.md`、`coding-standards.md`、`action-development.md` 改为使用 `line_limit`、`args.output.verbose` 和 export action 描述大结果控制，移除旧 public `include_*` / 裸 `limit` 说法。
- skill 文档同步强调 `INVALID_TIME`、`correct_example`、`next_actions` 等结构化错误字段优先用于修复下一次请求。

## 2026-07-10

- xdebug/xcov MCP SDK 与 SDK-free wrapper 统一为 managed open/list/doctor/close/kill/gc 生命周期，backend 差异由 capability 表描述。
- 增加 tombstone、compact/verbose public record、固定 xdebug native admin path、xcov loop-owned cleanup 和 coverage native lifecycle guard。
- `actions` 默认返回 compact names，verbose 返回 descriptors；batch 汇总 failed indexes/codes/layers，unknown action 返回相近候选。
- 2026-07-14：收紧 P2 合同：`apb.query` 默认读写混合时间序列；Stream 使用
  `packet_stable_fields` 和 complete/partial packet 计数；`actions` catalog 增加
  category/requires/purposes/双语 keyword 过滤并移除 status 过滤；action 双语描述与
  purposes 统一由 `actions.yaml` 生成。

## 2026-07-20

- engine 在 `npi_init`、`npi_load_design`、`npi_fsdb_open` 启动窗口捕获原始
  stdout/stderr 到权限为 `0600` 的 `npi_startup.log`，成功与失败 session 均保留。
- `session.open` 按 NPI 启动阶段返回稳定错误码、`failure_phase` 和 diagnostic log
  标识；常见 license 变量均缺失时只给 advisory，不提前 hard fail。
- `env.snapshot` 增加 license environment presence，明确禁止记录 license value；
  log doctor/tail、schema、xdebug/xverif-admin 文档和回归测试同步更新。

## 2026-08-25

- 将精简 action guide 下沉到 native `actions` 的 `args.output.view="guide"`：每行仅
  `name: description_en`，不含 status/`use_when`，并由 runtime 执行 10,000 UTF-8
  byte hard limit。
- MCP `xverif_tools` 改为原样返回 native guide；SDK-free LSF/Slurm CLI 透明转发相同
  envelope，不新增 wrapper 参数或格式化逻辑。

## 2026-12-27：xdebug/xcov/MCP 输出与 Schema 全面瘦身（批次 1–6）

- 批次 1：修复 XOUT 渲染保真与冗余、MCP 改为紧凑 JSON 序列化、`xcov --stdio-loop` 升级为按 `payload_format` 单路负载传输。
- 批次 2：消除 `xdebug`/`xcov` schema 重复定义与死 `$defs`，精简 MCP action 发现与 session 生命周期输出。
- 批次 3：统一 `xdebug`/`xcov` 扁平提升错误合同（退役嵌套 `error.details`/`detail.*`），精简顶层响应信封（退役 `meta`/`tool`/空默认数组）。
- 批次 4：已知 `logicValue` 标量化为 SV literal 字符串，完整性标记稀疏化，时钟采样扁平化，精简样板字段。
- 批次 5：统一 APB/AHB/AXI `direction: read|write` 与稀疏异常标记，精简 Stream 行/包、非协议动作及 `xcov` 行级/v2 导出产物。
- 批次 6：升级 `audit_json_responses.py`、`audit_agent_schema_quality.py` 与 `xcov` schema 回归守卫，同步全部 `skills/*`、`README` 与 `doc/agents/xdebug/*`。
