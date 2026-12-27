# xverif 1.0.12

发布日期：2026-12-27

## 主题

面向大规模覆盖率数据库的 `xcov` 全链路性能重构与正确性修复：基于 Synopsys UCAPI 与 Verdi PyNPI 独立能力复测，彻底消除 C++/UCAPI 与 Python/NPI 双后端的全局覆盖率遍历、无效 UCAPI 内部调用及句柄泄漏，并系统性修复跨后端自动交叉分箱（cross auto bin）的身份碰撞、排除、级联状态与 CSV/EL 往返缺陷。

## 性能提升实测（`large_summary.vdb`：3,001 scopes / 11.87M leaves）

| 操作场景 | 1.0.11（优化前） | 1.0.12（优化后） | 提升幅度 |
| :--- | ---: | ---: | ---: |
| `metrics.list`（排除 1 个 leaf 后刷新） | 268.5 ms | **0.43–0.59 ms** | **~500×** |
| `metrics.list`（排除 50 个 leaf 后刷新） | ~270 ms | **0.80–0.84 ms** | **~330×** |
| `exclude.instance.add`（全树 3,001 scopes / 11.87M leaves 递归） | ~31,000 ms（~1 GB RSS 估算） | **55.99–56.76 ms（+1.8 MB RSS）** | **~550×** |
| `exclude.instance.remove`（全树 3,001 scopes 递归） | — | **39.67–41.70 ms** | — |
| `exclude.instance.add`（50 个 leaf） | 517.1 ms（+16 MB） | **3.18–3.75 ms（+0 MB）** | **~140–160×** |
| `exclude.instance.remove`（50 个 leaf） | 931.4 ms | **17.54 ms** | **~53×** |
| `functional_coverage.summary`（coverpoint 全局） | 78.4 ms | **1.18–1.32 ms** | **~60–66×** |
| `functional_coverage.summary`（cross 全局） | ~76 ms | **0.67–0.74 ms** | **~103–113×** |
| `functional_coverage.summary`（单 leaf coverpoint） | 25.1 ms | **0.66–0.67 ms** | **~37–38×** |
| `export.functional_coverage`（单 leaf） | 136.3 ms | **7.85–11.44 ms** | **~12–17×** |
| `scope.children`（top 非递归 / 递归） | 27.5 / 26.8 ms | **2.45–2.87 / 2.29–2.97 ms** | **~10–11×** |
| `code_coverage.summary`（单 scope） | 23.9 ms | **3.80–5.72 ms** | **~4–6×** |
| `assert.summary`（全局） | 99.1 ms | **19.84–23.02 ms** | **~4.5–5×** |
| `session.open`（`covdb_load` 底层下限约 1.33s） | 1723.9 ms | **1449–1570 ms** | **~1.1–1.2×** |
| `export.code_coverage`（单 leaf / 10 leaves） | 68.4 / 710.9 ms（>6,700 次内部报错/leaf） | **58.91 / 508–545 ms（0 次 UCAPI 报错）** | **报错清零 + ~1.3×** |

## 主要变更

### xcov C++/UCAPI 后端性能重构与 API 纠错

- **UCAPI ABI 绑定与错误回调修复**：补齐 `excludeObjectType` 全量枚举、`covdbCovStatusE` 位标志以及 `covdb_get_handle` / `covdb_get_error` / `isBranchMetric` / `isCondMetric` / `isFsmMetric` 绑定；修复 `UcapiLibrary::error_callback` 透传 `this`、提取真实错误码与消息、统计错误次数（支持 `XVERIF_XCOV_TRACE_UCAPI_ERRORS=1` 追踪）并释放 `err` handle 消除泄漏。
- **Metric Handle 缓存与惰性拓扑建树**：`open()` 阶段缓存全部 7 个持久 metric handle，消除原有 26 处重复 `covdb_iterate(test_, covdbMetrics)` 遍历；仅做拓扑建树并预计算父子与自底向上顺序。
- **Region 直读与增量缓存刷新**：Line / Toggle / Branch / Condition / Assert 改为 region 直读（`covdbCovered`/`covdbCoverable`），FSM 仅在存在 transitions 且经 O(1) 剪枝后遍历且不持久化临时句柄；引入细粒度缓存与脏 scope 增量刷新（`<= 64` 脏 scope 时按 $O(\text{dirty} \times \text{depth})$ 增量回溯），支持单 scope 冷路径。
- **纯 Instance 级批量排除与 O(6) 覆盖探测**：`exclude_scope` 直接设置实例级 `covdbExcludedAtReportTime`（不再递归遍历叶子或持有 `ExclusionKey` 句柄），`scope_has_covered_objects` 降为 6 个 metric region 的 O(6) 探测；修复 `restore_scope` 优先清除 `scope.handle` 自身状态位。
- **单趟零报错 `scan_code` 与单趟 Functional Summary**：单次遍历同步产出 `gaps`、`line_leaves`、`condition_groups`、`branch_groups`，增加容器剪枝与对象类型守卫，移除对 Condition arm（`ot=4`）无效的 `covdb_iterate(kid, covdbComponents)` 调用，使全指标 `export.code_coverage` 内部 `UCAPI-CVG` / `UCAPI-CIR` 报错彻底清零；单趟 `ensure_functional_summary` 按项过滤 `weight <= 0` 修复混合零权重缺陷，`functional_gaps_for_scope` 引入 scope 剪枝与 $O(M \cdot K)$ 索引。
- **持久化 Annotation 与 Dispatch / Schema 优化**：在 `set_toggle_edge` / `set_direct_exclusion` / `exclude_leaf_node` 写入前对句柄 `make_persistent` 彻底修复原生 EL 丢 `ANNOTATION` 问题并移除冗余 toggle mirror hack；移除入口无差别 `refresh_metrics()`；前置过滤/排序/切片；单次 `save_exclusions` 快照；$O(R)$ 容器冲突检测与 $O(K)$ 批量 `exclude.instance.remove` 单次重放；原生 `covergroup_instance` EL 解析；Schema 增加有界 `std::regex` 缓存；清理所有死代码。

### xcov Python/NPI 后端消除全局遍历

- **定向单目标 `set_exclusion`**：重构 `NpiCoverageBackend.set_exclusion`，仅定位目标 `(scope, metric, covergroup)` 单趟查找并修改（带 `finally` 临时句柄释放），消除全局 `database.instance_handles` 扫描与二次遍历。
- **Gap 解析剪枝**：为 `gap_items`、`resolve_gap_payload`、`resolve_container_records` 与 `UrgCoverageBackend.gap_items` 增加 `covergroups` / `scopes` 剪枝，空缺口时直接跳过叶子枚举。

### Cross Auto Bin 全链路彻底修复（PyNPI + UCAPI + Dispatch）

- **PyNPI 兄弟撞名消歧**：解决 Verdi X-2025.06-SP1 `libNPI.so` 对已覆盖自动 cross bin 统一返回字面量 `"auto"` 导致的身份碰撞问题——在 `_walk_functional_leaf` 仅对同一 `npiCovCross` 下重复撞名的兄弟 `npiCovCoverBin` 做确定性顺序消歧（`auto#0`, `auto#1`...），未撞名 bin 及原生名称唯一的 Verdi 版本零改动，同时 `_exclude_targets` 保留原生 NPI 名称确保 `set_exclusion_locator` 与 `set_exclusion` 全链路精确命中。
- **UCAPI Cross Auto Bin 匹配与排除**：抽取共享 `cross_bin_label()`、`canonical_cross_bin_key()` 与 `functional_bin_matches()`，统一支持 UCAPI（`"[other] [auto[0] - auto[1]]"`、`"[lo , z] [auto[1]]"`、`"one auto[0]"`）、EL/CSV（`'{{"other"},{auto[0]-auto[1]}}'`）与 PyNPI（`"[modes_1|active_LOAD]"`）等价拼写，并严守边界防止单 bin 误匹配多 bin range；修复 `exclude_functional` 与 `functional_target_exists` 对 coverpoint bin 和 cross auto bin 的完整支持。
- **Exports 记录、级联排除与 Remove 修复**：修复通过 `exports` 排除 functional bin 时 `ExclusionRecord.kind` 错写为 `"code"` 及 CSV 导出丢 `coverpoint`/`cross` 列的问题；修复 `exclude.remove` 传入字符串 `coverage_ref` 回查 functional 记录；利用 `matched_out` 区分「目标不存在」与「因 coverpoint 级联而已处于排除状态」，避免原子批次误判 `invalid` 回滚；移除 `cross` 时同步清理子 bin records。

### 能力探针、文档与新增回归测试

- 更新 `xcov/tests/capability_probes/probe_ucapi_abi.cpp`、`run_probes.sh` 与 `doc/agents/xcov-ucapi-probe-results.md`（新增第 6 节记录 2026-12-27 独立复测与纠偏结论）。
- 新增多项自动化回归用例覆盖：零 UCAPI 报错导出、toggle 单边 annotation 持久化、3,001 scope / 11.87M leaves 全树批量递归排除与增量刷新、PyNPI 定向排除与 gap 剪枝、PyNPI 重复 auto cross bin 消歧以及 UCAPI cross auto bin 导出/排除/移除/级联/EL-CSV 往返。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、`xloc`、`mcp_ssh` 以及 xdebug tool version 统一升级到 `1.0.12`。

## 验证

- `make -C xcov`、`make -C xdebug` 重新构建通过，运行时工具与包版本均核验为 `1.0.12`；`probe_ucapi_abi` 编译与真实 VDB 运行 `ucapi_error_count=0`。
- 宿主机 `regression` gate 下全部 9 个 `xcov.*` 套件 **426 / 426 全部通过**（`xcov.unit` 208/208、`xcov.cpp_actions` 108/108、`xcov.cpp_parity` 4/4、`xcov.cpp_capability` 36/36、`xcov.coverage_matrix` 37/37、`xcov.large_summary` 3/3、`xcov.edge_cases` 8/8、`xcov.modinfo_complex` 9/9、`xcov.urg_backend` 13/13）。
- 宿主机 `nightly` gate 下 `xcov.exclusion_npi` **1 / 1 通过**。
- 发布前门禁 `xdebug.static`（127/127）、`xdebug.cpp_unit`、`xverif_mcp.unit`、`testinfra.unit`（63/63，含 No-Fake-Behavior 与路径策略校验）全部通过。
