# xcov ucapi probe results

> 2026-12-01，固定 host：VCS/UCAPI `X-2025.06-SP1`。
> 结论只来自本目录新增 probe；历史 `tmp/ucapi-probe` 只作为待复核假设。

## 环境

- 仓库：`$REPO`（仓库根）
- VDB fixture：`xcov.comprehensive`、
  `xcov.modinfo_edge_layouts`（路径/hash 见各 probe 输出）
- 运行：`XVERIF_TEST_EXECUTION_ENV=host`
- probe 结果目录：`xcov/tests/capability_probes/results/<timestamp>/`
  （ignored，不提交大产物；本文件记录关键输出）

## 命令

```bash
xcov/tests/capability_probes/run_probes.sh
```

该脚本构建 `probe_ucapi_abi`，运行 ABI probe 两次、backend probe 两次，并写
`SHA256SUMS`。ABI alliter 输出含结果路径，哈希会因时间/路径不同；关键语义
逐行比较，不要求文件 hash 相同。

## 1. `set_exclude_all_iter`

输入：`top.u_core0.g_pipe.u_proc.u_reg_a` 的 line leaf，test/region 有效。

```text
before            status=8  get_all=0
set value=1       status=8  get_all=0
set value=64      status=72 get_all=1
set value=64 again status=72 get_all=1
set value=0       status=72 get_all=0
container set value=64 rc=0, get 0->0, leaf status unchanged
after clear       status=8  get_all=0
```

结论：

- `value` 是 status 位掩码，必须包含 `64`（`covdbStatusExcludedAtReportTime`）；
- 只对 leaf 生效；container 返回 0 但不递归；
- `get_exclude_all_iter` 是 “excluded by all” 标志，不是 `covdbCovStatus`；
- `value=0` 只清标志，不清 status；恢复需 `covdb_set(... status & ~64)`。

两次运行语义一致（`abi-alliter-1/2`）。

## 2. instance-level bulk

输入：`top.u_core0.g_pipe.u_proc` 与子 scope `...u_reg_a`，line leaves。

```text
parent_leaves=5 child_leaves=5
before  parent_ex=0 child_ex=0
set parent status|64 rc=0 parent_status=64
after   parent_ex=4 child_ex=0
clear   parent_ex=0 child_ex=0
```

结论：

- instance-level status 覆盖该 instance 自身 metric leaves；
- 子 instance 不受影响；
- 清除 instance status 后全部恢复；
- EL 写出（`abi-instance-1/2`）。

## 3. functional 层级

`xcov.comprehensive` 的 `top::top_cg`：

```text
group type=8 top::top_cg
variant type=8 top::top_cg
  coverpoint cp_op
    bins auto[0], auto[1]
  coverpoint cp_data
    bins hi, lo, z
  coverpoint cp_valid
    bins [auto[1]], auto[0]
  cross cr_result
    cross bins auto, auto, missing, missing
```

结论：C++ 能遍历 covergroup/coverpoint/cross/bin；当前 summary 只实现 covergroup
是 C++ 实现缺口，不是 UCAPI 无法提供对象。

functional EL 测试：

```text
covergroup 级 status 后 EL 353 bytes:
  covergroup top::top_cg
  coveritem "cp_data"
  coveritem "cr_result"

coverpoint-only exclude.functional.add:
  status changed / target_count=3，但 export.exclude EL 0 bytes
```

结论：covergroup EL 可用；coverpoint-only 原生 EL 为空，已改为 C++ 合成
`covergroup`/`coveritem` 并通过 export→load 测试。

## 4. backend capability probe

`probe_backend.py` 对两个后端发送同一组请求。

### 读/functional

| 请求 | urg | ucapi |
|---|---|---|
| `metrics.list` comprehensive | ok, 7 rows | ok, 7 rows |
| `functional group_by=covergroup` | ok, 1 row | ok, 1 row |
| `functional group_by=coverpoint` | ok, 2 rows | `ACTION_NOT_IMPLEMENTED` |
| `functional group_by=cross` | ok, 1 row | `ACTION_NOT_IMPLEMENTED` |
| `metrics.list` edge | ok, 6 rows | ok, 7 rows（多 functional 2/2） |

### export 产物

`export.code_coverage` 两后端均成功。产物对比：

- `urg`：`raw/modinfo.urg.txt`、instance JSON/XOUT；
- `ucapi`：instance JSON/XOUT，没有 raw 文件；
- `urg` functional/assert：有 `grpinfo.txt`/`asserts.txt` 等 raw 文本；
- `ucapi` functional/assert：只有 JSON/XOUT。

### line/branch gaps

`xcov.exclusion` fixture（scope `top`）两个后端导出：

```text
urg:   line 1/1, branch 1/1 (gap_count/missing)
ucapi: line 1/1, branch 1/1
```

结论：line/branch gap 身份和计数在该 fixture 上一致，已加入
`xcov.cpp_capability`。

### 独立 UCAPI 遍历审计（2026-12-02）

已修并验证：

- functional scope 归属改为 testbench `top`；edge fixture 不再把 functional
  挂到 `route_matrix`（C++/Python metrics、scope pct 一致）。
- functional level rows 按 coverpoint/cross 名称聚合，不再按 3000 个实例
  拆成 9000/3000 行；large_summary 与 URG 的 3/1 行一致。

仍未关闭（均有真实 fixture 对照）：

- functional cross gap 身份：large_summary 一个 scope C++ 2 行（两个
  `missing`）vs URG 1 行具体组合；
- condition 嵌套组：edge `u_leaf` C++ 4 组 vs URG 17 组；
- FSM state gap：edge C++ 4 vs URG 5（缺 `ERROR` state gap）；
- toggle gap 分组：edge `u_leaf` 7 vs URG 6，`u_bare` 40 vs URG 9（URG
  按 signal 一行 + missing_edges 数组）；
- 部分 scope pct 末位小数差异（C++ 重算 vs URG XML 3 位）。

这些是代码 coverage gap 事实差异，不是 zero-weight 同类 API 认知问题；
需要按实例/子树修正遍历，不能只改输出格式。

### 独立遍历审计修复记录（2026-12-02）

- `set_toggle_edge` 不再把 `data_i[3]` 截成 `data_i`；保留完整 bit
  selector，避免误排 `data_i[0]`。
- `exclude_functional` coverpoint/cross 改为
  `variant -> covdbInstances -> instance cp/cross`，coverpoint 排除后
  traffic_cg 的 metrics 从 15/19 变为 4/4，已加入 capability suite。
- `functional_level_rows` 保留 per-scope key，dispatch 先 scope filter
  再按名称聚合，修复 `scope=top.u_leaf_0000` 返回 0 行。
- `functional_groups` counts 保留首 instance，但 score 改为所有 Coverage
  Instance 的 group score 平均；synth cg_same 50.0，与 Python 一致。

仍未关闭的审计项：

- functional_pct 合同已定为计数比（与官方 gettop 一致）；Python 参考
  同步改为 `round(100*covered/coverable,4)`，C++ 扩展到所有 scope；
  modinfo top 66.6667、worker 30.303，C++/Python 一致；
- `functional_gaps` 改为原生 variant→cross bin→components 遍历；
  large 2 行覆盖 3 个 missing 组合，comprehensive 4，modinfo 138；
  URG JSON parser 会丢 `--` 行，因此不再用 parser 数量当唯一真值；
- condition 嵌套组已按 `covdb_get_object_type` + `covdbObjects` 原生树修复：
  edge 17 groups / 23 gaps / 0 unattributed；terms 来自 `covdbComponents`；
- line groups 已按 always 块聚合（edge 1 vs1，context 10/14，4 gaps）；
- strict 已改用 `covdb_qualified_configure(design, covdbExcludeMode,"strict")`，
  EL header 实测 `// ExclMode: strict`；
- strict 导出检测 attempted 文件；若主 EL 会携带 attempted covered 对象则
  拒绝导出（`STRICT_ATTEMPTED_EXCLUSION`），堵住 strict→EL→default 旁路；
- functional coverpoint/cross 改为 instance 容器直接 status set；
- toggle signal 分组已修：edge u_leaf 6 vs 6，保留 bit 级对象和
  missing_edges；
- FSM state gap 已修（edge u_leaf 5，包含 ERROR state），并加入 capability suite；
- line groups 块边界、assert_totals 死代码、pct rounding。

### loaded EL→CSV 结构化实现（2026-12-02）

- `ElEntry` 扩展 checksum/metric/object/bin/assertion/functional/container/
  definition 字段；解析跨行 ANNOTATION、ANNOTATION_BEGIN、Block reason 继承、
  Fsm state/transition、covergroup/coveritem/bins。
- `exclude.csv.export` 不再要求 session 无 records，四类 CSV 并行输出；
  `el_reason_unknown` 改为 missing reason 计数。
- 新增 3 个 loaded EL CSV 用例（cpp_actions 99）。
- 仍不能从 EL 文本恢复 Block 源码行号/URG full name；functional bin 回灌
  仍按 coverpoint 处理，CSV 无 instance 列，属于受限 best-effort。

### P0 实测修复批次（2026-12-02）

- functional group counts 改 weighted union；large top functional 回退到
  test-level 69000/78000；complex 保持 56/84。
- cross level rows 读 cross 容器自身计数，排除后行消失。
- functional gaps 跳过 excluded/zero-weight；zero 0 gaps。
- toggle signal ref 携带全部 missing_edges；同一 session 多 edge 全部排除。
- condition ref 加入 evidence line，23/23 唯一。
- strict functional covered 目标明确 `EXCLUSION_APPLY_FAILED`。
- functional bin CSV apply/compile 限定 coverpoint/cross；移除 coverpoint
  时清理 bin child record。
- 新增 `xcov.functional_multi_instance` fixture（0/2 + 2/2 => 2/2，
  score 50）。

外部 loaded EL 的 CSV 行保留 `source_file=<EL path>`；apply 在该 EL
仍存在时重新加载，因此 Block/Branch/Condition 可回灌；EL 被删除/移动时
明确 `EXCLUSION_RESOLVE_FAILED`。
compile 的 functional EL 改为从原生 EL section 提取
`covergroup_instance`，不再手写 definition；assertion EL 由 records 生成。
新增 `xcov.strict_policy` fixture：u_dead 0/0 strict 可排，u_mixed
covered/mixed strict 拒绝。

### UCAPI weight API 审计（2026-12-02）

**关键结论：权重不读 variant/definition，而是读
`variant → covdbInstances → coverpoint/cross instance`。** 官方示例
`$VCS_HOME/doc/examples/coverage/UCAPI/covergroupDumper/binvis.cc:89` 使用
`covdb_get(cont, reghdl, test, covdbWeight)`，其中 `reghdl` 是 instance
covergroup；本次独立 probe 复现：

| 对象 | `covdb_get(..., covdbWeight=4)` |
|---|---|
| variant / definition cp | `1`（默认值，不是有效 weight） |
| instance coverpoint `cp_zero_weight` | **`0`** |
| instance cross | `0`（临时 cross-zero fixture） |
| instance bin container | `0`（zero）/ `1`（normal） |
| bin leaf | `-1`，UCAPI-CVGB 明确报 unsupported |
| `covdb_get_integer_annotation(obj, "weight")` | 与 get 一致（instance cp 0/1） |
| `covdb_get_real(..., weight)` | cp/group `-1.0`；normal/zero bin 都是 `0.0`，不可用 |

bin 自身不能读 weight；必须沿 `covdbParent` 找到 instance coverpoint/cross。
`covdb_get_qualified_annotation` / `qualified_integer_annotation` 的
weight 查询返回 null/-1；`covdbAttributes` 没有 weight 对象。

实测 `xcov.zero_coverable`：

- shape `zero_weight_cg`：1/2，weight=1；
- instance `cg_zero`：1/2，weight=1；
- instance `cp_zero_weight`：weight=0；
- instance bin `high/low`：weight=-1，parent cp weight=0；
- C++ 修正后 group summary 为 0/0，coverpoint summary 为空，metrics 不再
  出现 functional 行；Python 同结果；
- `export.functional_coverage` 两个后端都仍报 1 个 gap（`high`），符合
  URG 的 gap 语义，不能据此推断 summary 权重。

### zero-weight / 0-coverable

修正后：

- `xcov.zero_coverable`：Python/C++ covergroup 三行都是 `0/0`、pct null；
  coverpoint summary 都是空；scope `functional_pct` 都是 null。
- `xcov.comprehensive` control：`top::top_cg` 仍为 7/13、62.5%，
  coverpoint 仍为 cp_op/cp_data/cp_valid。
- 临时 mixed fixture：跳过 instance cp weight=0 后为 2/2，与 URG
  Coverage Instance 语义一致。

`per_instance=0` 时 VDB 可能不记录 instance weight；当前实现保留 variant
回退路径，需真实 fixture 再核。

### CSV / EL round trip

同一实例排除分别由每个后端产生 CSV/EL，再由另一后端消费：

| 场景 | 结果 |
|---|---|
| C++ CSV → Python `exclude.csv.apply` | 成功（容器补 coverage_ref 后） |
| Python CSV → Python `exclude.csv.apply`（control） | 成功 |
| Python CSV → C++ `exclude.csv.apply` | 成功，metrics 与源一致 |
| C++ EL → Python `exclude.load` | 成功，metrics 与源一致 |
| Python EL → C++ `exclude.load` | 成功，metrics 与源一致 |

`csv.compile` 四个文件都存在，但内容分布不同：

- `urg`：`container.el` 296 bytes，`code.el` 0；其余 0；
- `ucapi`：code.el 仅保留 header（无 container 记录）、container.el 215 bytes、
  functional.el 170 bytes、assertion.el 0。

C++ 已按 kind 分离 code/container/functional；assertion 无记录时为空。
Python 容器自消费 schema 问题已单独修复。

### export path policy

同一请求（绝对路径 + `allow_absolute_path=true`）：

| 场景 | urg | ucapi |
|---|---|---|
| 输出在 `XVERIF_XCOV_EXPORT_ROOTS` 外 | `OUTPUT_PATH_UNSAFE` | `OUTPUT_PATH_UNSAFE` |
| 路径含 `..` | `OUTPUT_PATH_UNSAFE` | `OUTPUT_PATH_UNSAFE` |
| 已存在目录 | 成功（probe 未形成拒绝） | `OUTPUT_ALREADY_EXISTS` |

C++ 已补 roots/`..`/symlink 策略；已存在目录行为仍与 Python 不同，作为输出差异记录。

### exports

用 Python 生成的 `toggle.gap_id=T0001`：

- Python `exclude.add exports`：成功，toggle 排除 1 个对象；
- C++ 消费自己的 code artifact：成功，toggle 排除 1 个对象；
- C++ 消费 Python artifact：请求 ok 但 item 为 `invalid`，未改变 metrics；
- Python 消费 C++ toggle artifact：成功（需要 C++ 输出 Python 兼容的
  `object`/`missing_edges`/`evidence`）。
- C++ 消费 Python toggle artifact：成功；C++ 新增 signal+transition 的
  toggle edge 定位。
- functional artifact 双向消费也成功（FC0001）。
- assert artifact 在 `xcov.exclusion` fixture 上双向消费成功（A0001）。

### code/toggle CSV cross-backend

- C++ code CSV -> Python `exclude.csv.apply`：请求成功（source_file 分组和
  toggle object/bin 采用 Python 方言）。
- Python code CSV -> C++ `exclude.csv.apply`：成功，toggle coverable
  147→349。
- container CSV 仍受 Python 容器自消费 schema 问题影响。

### strict

两个后端对 `top.u_core0` covered scope 的 strict `exclude.instance.add` 都返回
`EXCLUSION_APPLY_FAILED`，metrics 不变。该 covered 场景已加入
`xcov.cpp_capability`；未覆盖/混合场景仍未补。

### instance

edge `route_matrix` recursive：

- `urg` add/remove 成功，31 个 exact items；
- `ucapi` add/remove 成功，1 个请求 item（输出形状不同，metrics 语义需继续对比）；
- C++ 端 EL 为 native `INSTANCE:`，Python 端为 NPI EL。

### 重复性

backend probe 两次的语义归一化结果一致（action/ok/error/items 数/total）；时间、
临时路径、EL 文本允许不同。

## 5. 待补 probe

- functional status → EL save（coverpoint/cross/annotation）。
- CSV 双向读写和 compile 四类 artifact。
- EL 双向 load。
- export roots/`..`/symlink/已存在目录的正反例。
- line/branch container gap。
- zero-weight / 0/0。
- loaded EL / EL→CSV。
- strict covered/未 covered/混合完整矩阵。
- `exclude.add exports` 的真实 artifact 解析。

在这些 probe 完成前，能力矩阵中对应行保持 `pending`/`gap`，不能进入实现验收。

## 6. 2026-12-27 独立复测与性能/API 语义纠偏

> 2026-12-27，独立重测全部 9 个缓存 fixture VDB（含 3,001 scope / 1,186 万 leaf 的
> `xcov.large_summary`），固定 host：VCS/UCAPI `X-2025.06-SP1`，直接核对
> `$VCS_HOME/include/covdb_user.h` 与 `libucapi.so` 符号。

### 6.1 推翻 / 修正的历史假设

1. **Instance 级 bulk 排除已 100% 覆盖全部 `coverable > 0` leaves 与所属 assertions（含 generate block 断言）**：
   - 第 2 节历史输出 `parent_leaves=5, after parent_ex=4` 曾被误判为“部分 leaf 不继承 instance bit 64”。
   - 复测 5 个真实 VDB（`comprehensive` 522 leaves、`complex` 3,664、`edge_cases` 5,422、`exclusion` 122、`large_summary/u_leaf_0000` 3,958）确认：**`missed(coverable > 0) == 0`**；未带 bit 64 的唯一对象是 `st=4`（`covdbStatusExcludedAtCompileTime`，`0/0`）。
   - `complex.vdb` 实测确认：`covdb_set(inst, NULL, test, covdbCovStatus, st | 64)` 会同步排除该 instance 拥有（含子 generate block 如 `g_deep_check.*`）的全部 assertions；`strict_policy.vdb` 未覆盖 scope `top.u_dead` 亦支持 instance 级排除且 `attempted` 为空。
   - 纯 instance 级 bulk 排除 `large_summary` 全部 3,000 个 leaf 仅需 **3.62 ms（+0.68 MB RSS）**，恢复需 17.57 ms；不再需要 leaf 遍历或持久化 `ExclusionKey` handle。
   - 历史 `restore_scope` 仅清 leaf bit 未清 `inst` bit 64，实测清除后 `inst` 仍残留 `status=64`；已修正为优先清 `inst` bit 64。
2. **Coverpoint / Cross / Bin 原生 EL 写出实际有效**：
   - 第 3 节历史结论“coverpoint-only 原生 EL 为 0 bytes”已证伪。实测无论在 variant 还是 instance coverpoint/cross/bin 上置 bit 64，调用 `covdb_save_exclude_file` 均稳定写出 357–382 bytes 含 `CHECKSUM`、`coveritem` 与 `ANNOTATION` 的合法 EL，且 unload→reload 计数完整复现（如 `7/13 -> 5/11`）。
   - `export.exclude` 改为先检查原生 EL 是否已含目标 `coveritem`，避免重复拼接。
3. **`covdb_set_error_callback` 实际携带可提取的错误码与错误文本，且必须由调用方释放 `errHdl`**：
   - 依据 `covdb_user.h:796` 与实测：`covdb_get(err, NULL, NULL, covdbValue)` 返回真实 `covdbStatusT` 错误码，`covdb_get_str(err, covdbName)` 返回完整错误文本；回调内必须调用 `covdb_release_handle(err)`，否则每次内部错误均泄漏 handle。
4. **属性/关系非法调用矩阵（`UCAPI-CVG` / `UCAPI-CIR` 零报错验证）**：
   - `covdbLineNo` 仅对以下 `(metric, excludeObjectType)` 合法：
     - `Line`（全部 `ot=0,11,12`）、`Branch`（`ot=2,3`）；
     - `Toggle`：仅 `ot=13..16`（`TglNode/Vector/Array/RangeObject`），对 `ot=0` bit 容器与 `ty=16` edge leaf 调用 100% 抛 `Error-[UCAPI-CVG]`；
     - `Condition`：仅 `ot=4..7`，对 `ot=0` 顶层容器调用抛 `Error-[UCAPI-CVG]`；
     - `Fsm`：仅 `ot=8..10`，对 `ot=0` 包装容器调用抛 `Error-[UCAPI-CVG]`。
   - 第 4 节历史记录“`Condition` terms 来自 `covdbComponents`”已证伪：对 `ot=4`（`CondCovContainerImplObject`）调用 `covdb_iterate(kid, covdbComponents)` 100% 抛 `Error-[UCAPI-CIR]` 并返回 `NULL`，实际 `arm.expression` 一直来自 `covdb_get_str(kid, covdbFullName)`。
   - 修正 `scan_code` 守卫并删除无效 `covdbComponents` 后，全 5 项 code metrics 导出均为 **0 条 UCAPI 内部错误**。
5. **非持久化 `scan()` handle 上的 `set_annotation` + `set_durable` 会静默丢失 `ANNOTATION:`**：
   - 实测 `set_annotation` + `set_durable` 对 `covdb_scan` 返回的非持久化 handle 虽然 `rc=0`，但 `covdb_save_exclude_file` 不会写出 `ANNOTATION:`；必须先 `covdb_make_persistent_handle` 再写 annotation/durable 并释放。

### 6.2 Region 聚合与 UCAPI 配置项实测结论

- **Direct Region `covdbCovered` / `covdbCoverable`**：
  - `Line`、`Toggle`、`Branch`、`Condition`、`Assert`（含 generate block 断言）：在全部测试 VDB 的每个 scope 上与手动 leaf/assertion 遍历 **0 mismatch**。
  - `Fsm`：region 级计数包含 `states + transitions`，与 URG/xcov “仅计 transitions”合同不同；需先读 region `coverable==0` 做 O(1) 剪枝，再仅遍历 `transitions` 子容器（无需 `make_persistent`）。
- **`covdbDeepCovered` / `covdbDeepCoverable` 无内部缓存**：
  - 连续查询 `top` 两次耗时几乎相等（~50 ms/次），对全树逐 scope 调 `deep` 需 ~129 ms；最优策略为一次全树 `self` 直读（~49 ms）+ C++ 预计算 `bottom_up_order_` O(S) 向上汇总，以及小规模变更（`<= 64` scope）O(depth) 增量更新（~0.4 ms）。
- **UCAPI 配置项核查**：
  - `covdbLazyLoading="1"`、`covdbFastAssertShapeCheck="true"`、`covdbLoadMetricData="false"` 均不降低 `large_summary.vdb` 打开耗时（~1.33s 集中在 `covdb_load(test)`），不启用。
  - `covdb_configure(covdbExcludeMode, "strict")` 在 load 前无效，仍必须保留 load 后的 `covdb_qualified_configure(design, covdbExcludeMode, "strict")`。
  - `covdbShowGroupsInDesign="1"` 会导致 covergroup 重复挂接，不启用。
