# xcov ucapi 能力矩阵

> 状态：probe-first 初始版（2026-12-01）。
> 规则：历史 probe/文档结论只作为待复核假设；`confirmed` 必须有正例、反例和
> 两条独立运行证据。当前默认后端是 `ucapi`（2026-12-03 切换）；显式 `XVERIF_XCOV_BACKEND=urg` 保留 Python/URG 路径。

## 图例

- `confirmed`：当前 probe 已复现正反例，结论可用；
- `partial`：部分能力确认，仍有未覆盖分支；
- `pending`：尚未做当前版本 probe，不能作为实现依据；
- `gap`：已确认当前实现缺失，进入 Phase 1+。

## Action 矩阵

| Action | Python/urg | C++/ucapi 当前 | Probe/证据 | 状态 |
|---|---|---|---|---|
| `actions` | 30 action catalog | 同一 schema catalog | 未单独 probe | pending |
| `schema` | request/response schema | 同一 schema | 未单独 probe | pending |
| `session.open` | open/NPI/URG | open/UCAPI | backend probe 均可 open | confirmed |
| `session.status` | session 状态 | 状态 | 既有 suite；能力 probe 待补 | pending |
| `session.close` | dirty reason 合同 | dirty reason 合同 | 既有 suite | pending |
| `tests.list` | test 列表 | test 列表 | 待补 | pending |
| `metrics.list` | 7 metric rows | 7 metric rows（edge 多 functional） | backend probe：comprehensive 7/7；edge 6/7 | partial |
| `scope.summary` | scope 聚合 | scope 聚合 | 既有 suite | pending |
| `scope.children` | 层级枚举 | 层级枚举 | 既有 suite | pending |
| `scope.search` | query 过滤 | query 过滤 | 既有 suite | pending |
| `code_coverage.summary` | code 聚合 | code 聚合 | backend probe 均 ok | confirmed |
| `functional_coverage.summary` | covergroup/coverpoint/cross | covergroup/coverpoint/cross；instance weight 过滤 | zero_coverable 0/0、comprehensive 7/13 均对齐 | confirmed |
| `assert.summary` | assertion 行 | assertion 行 | backend probe 均 ok | confirmed |
| `export.code_coverage` | JSON/XOUT/raw URG；gap_id | JSON/XOUT/raw；gap 分组/身份有差异 | exports/probe：toggle/condition/FSM gap 组数不一致 | partial |
| `export.functional_coverage` | JSON/XOUT/raw + Markdown | JSON/XOUT/raw txt/Markdown；cross 字段已输出 | 多实例 summary 已对齐；cross gap 组合身份仍差 | partial |
| `export.assert` | JSON/XOUT/raw + Markdown | JSON/XOUT/raw txt/Markdown | 已补 `asserts.txt`/`assert.md` | partial |
| `exclude.load` | NPI EL load | UCAPI EL load | 双向 EL probe 均成功且 metrics 一致 | confirmed |
| `exclude.add` refs | 支持 | 支持 | 既有 suite | pending |
| `exclude.add` exports | 支持 | code/toggle/functional/assert artifact 双向可消费 | capability suite 覆盖四种 artifact 双向 | confirmed |
| `exclude.remove` | 支持 | 支持 | 既有 suite | pending |
| `exclude.instance.add` | XML exact scopes + NPI setter | instance bulk | ABI/backend probe：父 scope self-only，child 不变 | confirmed |
| `exclude.instance.remove` | 记录 ownership | baseline/delta | 既有 suite；probe 待补 | pending |
| `exclude.functional.add` | covergroup/coverpoint/cross | covergroup/coverpoint 已改 instance 级；cross 待完整验证 | traffic cp exclusion metrics 15/19→4/4 | partial |
| `exclude.functional.remove` | 同上 | 同上 | 待补 | partial |
| `export.exclude` | native EL | native EL | 双向 EL load 均成功 | confirmed |
| `exclude.unload_all` | 清空 | 清空 | 既有 suite | pending |
| `exclude.csv.validate` | 逐行完整校验 | 较弱 | 待补 CSV probe | gap |
| `exclude.csv.apply` | 两种方言 | code/toggle CSV 双向可应用；container 受 Python 自消费 schema 影响 | capability suite 覆盖 code toggle CSV 双向 | partial |
| `exclude.csv.compile` | 四类 artifact | C++ 按 kind 写 code/functional/container；assertion 空 | roundtrip + cpp_actions | confirmed |
| `exclude.csv.format` | 稳定顺序 | 稳定顺序 | 既有 suite | pending |
| `exclude.csv.export` | reason CSV | code/toggle 行已按 Python 方言输出 source_file/object/bin | code/toggle roundtrip probe | partial |

## 当前已知 P0/P1

### P0

1. export 已存在目录行为差异（C++ `OUTPUT_ALREADY_EXISTS`，Python 当前接受）。
2. `export.code_coverage` gap 分组/身份：functional cross 组合身份、
   condition 嵌套组、FSM state、toggle signal 分组仍有差异。

### P1

1. `csv.validate` 全量校验。
2. `per_instance=0` / 多 instance 的 weight 回归（当前单 instance + mixed 已对齐）。
3. loaded EL→CSV 已结构化导出 code/assert/functional/container，但 EL 文本无 Block 行号/URG full name，回灌仍为 best-effort。
4. strict parity 的未覆盖/混合场景矩阵（covered 场景已锁）。

## 已确认事实（当前 probe）

- `covdb_set_exclude_all_iter`：leaf 级。`value=1` 不改变 status；`value=64`
  （`covdbStatusExcludedAtReportTime`）使 status 8→72、get flag 0→1；`value=0`
  只清 get flag，status 仍 72；container 调用 rc=0 但不生效。证据：`abi-alliter-1/2`。
- instance-level `covdb_set(instance,NULL,test,kCovStatus,status|64)`：父 scope
  leaf 4/5 被排除，子 scope 0/5；清 status 后回 0/0；EL 写出。证据：`abi-instance-1/2`。
- strict：两个后端在同一 covered scope 上都返回 `EXCLUSION_APPLY_FAILED`，metrics
  不变。证据：`backend-1/2`。
- functional 层级：covergroup→variant→coverpoint→bins/cross 可通过
  `qualified_iterate`/`iterate(kObjects)` 到达；cross 类型为 `kCrossObj`。证据：`abi-functional-1/2`。
- C++ `functional_coverage.summary group_by=coverpoint|cross` 已实现，数值与 Python
  一致；`export.functional_coverage` 的 cross 字段已有值。
- functional EL：covergroup 级 status 后 EL 非空（`covergroup`/`coveritem`）；
  coverpoint-only 的 `exclude.functional.add` 返回 changed/target_count=3，但 EL 为空。
  covergroup 可用、coverpoint/cross EL 仍缺。
- C++ 后端 coverpoint/cross 分组当前返回 `ACTION_NOT_IMPLEMENTED`；Python 返回行。
- C++ code export 产物没有 raw；Python 有 `raw/modinfo.urg.txt`；Python
  functional/assert 有 raw 文本，C++ 没有。
- EL 双向 load 成功且 metrics 一致。CSV 的 Python 容器自消费也会
  `RESPONSE_SCHEMA_INVALID`，因此不能把容器失败直接归因于 C++ 方言。
- code/toggle CSV 双向应用已验证：C++→Python 请求成功，Python→C++
  toggle coverable 147→349。
- C++ export 已补 roots/`..`/symlink：roots 外和 `..` 均 `OUTPUT_PATH_UNSAFE`；
  已存在目录 C++ 返回 `OUTPUT_ALREADY_EXISTS`，Python 当前 probe 仍成功。
- C++ code export 已有稳定 `gap_id`（toggle `T0001`）、Python 兼容的
  toggle object/missing_edges/evidence 和 raw 文本；code/toggle/functional/
  assert artifact 均可双向消费。functional/assert export 也写 raw txt/Markdown。
- zero-weight 通过 `variant → covdbInstances → coverpoint` 的
  `covdbWeight` 过滤，zero fixture 已对齐 0/0；comprehensive 保持 7/13。
- coverpoint/cross EL 采用 C++ 合成 `covergroup`/`coveritem`，已通过
  export→load 测试；covergroup 仍走 UCAPI 原生 EL。
- `exclude.add/remove` 的 refs/exports 批次已改为原子：任一 ref 失败会恢复
  基线并返回 `EXCLUSION_APPLY_FAILED`。
- `xcov.exclusion` fixture：line/branch gap_count 与 coverage.missing 均为 1，
  C++ 与 Python 一致；已加入 capability suite。
- strict covered scope：C++/Python 均返回 `EXCLUSION_APPLY_FAILED`，已加入
  capability suite；未覆盖/混合场景仍待补。
- C++ edge `metrics.list` 7 行（含 functional 2/2），Python 6 行（无 functional 行）；
  这是 zero/empty 行语义差异，Phase 1 处理。

## 待办 probe

- functional EL：coverpoint/cross status 后 `save_exclude_file`。
- CSV 双向读写、compile 四类 artifact。
- EL 双向 load。
- export 路径 roots/`..`/symlink/已存在目录。
- line/branch container gap。
- zero-weight/0/0。
- loaded EL/EL→CSV。
- strict 的 covered/未 covered/混合 scope 完整矩阵。
