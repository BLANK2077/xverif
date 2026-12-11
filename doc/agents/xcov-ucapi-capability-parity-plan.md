# xcov ucapi 全面能力补全计划（probe-first）

> 状态：已批准（2026-12-01）。
> 关联文档：`doc/agents/xcov-ucapi-handoff.md`、`doc/agents/xcov-ucapi-plan-v2.md`、
> `doc/agents/xcov-ucapi-rewrite.md`。
> Probe 证据：`doc/agents/xcov-ucapi-capability-matrix.md`、
> `doc/agents/xcov-ucapi-probe-results.md`。
> 默认后端现为 `ucapi`（2026-12-03 切换）；显式 `urg` 保留。本计划不发布 release。

## 0. 批准后的第一批动作

1. 本文件落盘，并作为后续工作的唯一执行计划。
2. 在 `doc/agents/xcov-ucapi-plan-v2.md` 和 `doc/agents/xcov-ucapi-handoff.md` 顶部链接到本文件。
3. 建立 goal，objective 明确要求：严格按照本文件执行；任何计划变更必须先更新本文件并经用户确认。
4. 提交本计划文件（文档-only，中文 commit）。
5. 用 `todo_write` 建立 Phase 0–4 跟踪列表；后续不得绕过 probe 门禁或擅自扩大/缩小 Phase 范围。

Goal 验收标准：

- 本计划文件已提交；
- probe 矩阵每项有正例、反例和两条独立运行证据；
- 30 个 action 无 `ACTION_NOT_IMPLEMENTED`/静默忽略；
- `xcov.cpp_capability` 无未解释 skip/xfail；
- CSV/EL 双向后端互操作；
- 三个核心 suite、`xcov.cpp_capability`、`skills.xverif`、全量 host regression 全绿；
- `git status --short` 只含本任务文件，中文 commit，推送 master；
- 默认后端为 `ucapi`，显式 `urg` 保留；不发布 release。

## 1. 可信度原则

历史 probe 已出现过错误结论：`covdb_set_exclude_all_iter` 曾因 `value=1` 和选错
scope 被误判为“UCAPI 不可用”。因此：

- 所有旧 probe、plan、handoff 中的能力结论只作为**待复核假设**；
- 每个能力判断必须先进入 probe 矩阵，记录正例、反例、两条独立运行结果和环境版本；
- 新 probe 推翻旧结论时，先更新本文件/能力矩阵，再改代码；
- 不能把未复核的 UCAPI 限制写进代码注释或“剩余已知限制”；
- 只有 probe 证明原生能力不存在、且等价 synthesizer 也不能满足语义时，才允许记录
  “不可实现”，并附证据和用户确认。

## 2. 能力对齐定义

目标：让 `ucapi` 覆盖 `urg` 全部公开能力，30 个 `xcov.v1` action 在相同场景下都能完成
同类操作。

- action、请求字段、schema、错误码合同一致；
- coverage scope/metric 集合、covered/coverable/missing、gap 身份、exclusion 目标集合
  语义等价；
- 允许不同 ID、顺序、路径、CSV/EL/Markdown/raw 格式；
- CSV/EL 必须能被另一后端消费，或提供等价的结构化证据；
- 不要求逐字节一致，不修改 Python 参考实现。

## 3. Phase 0：probe 基座与能力矩阵（阻塞门禁）

### 3.1 新增文件

- `doc/agents/xcov-ucapi-capability-matrix.md`：每 action 一行，字段为 Python 行为、
  C++ 现状、历史结论（标记待复核）、新 probe ID/结果、目标、状态。
- `doc/agents/xcov-ucapi-probe-results.md`：命令、VCS/UCAPI 版本、fixture hash、
  关键输出、结论。
- `xcov/tests/capability_probes/`：
  - `README.md`：固定 host 环境、fixture、命令；
  - `probe_ucapi_abi.cpp`：直接 `covdb_*`，覆盖 `set_exclude_all_iter`、instance bulk、
    functional 层级、EL save/load、annotation/durable；
  - `probe_backend.py`：通过 `tools/xcov --stdio-loop` 对比 `urg`/`ucapi`；
  - `run_probes.sh`：结果目录、stdout/stderr/EL/CSV 摘要和 hash。

### 3.2 Probe 规则

每项必须有：

1. 正例：正确 handle/参数，产生预期 status/EL/metrics 变化；
2. 反例：错误 handle/参数，返回错误或无效果；
3. 两条独立运行结果一致；
4. 前后状态：status bit、get flag、metrics、EL/CSV；
5. 版本与 fixture 记录。

### 3.3 Probe 矩阵

| 能力 | 正例 | 反例/边界 | 用途 |
|---|---|---|---|
| `set_exclude_all_iter` | leaf + `value=64`，检查 status/get/EL | value=1、container/region、null | 确认 leaf-only 语义 |
| instance bulk | instance + `covdbCovStatus\|64`，父/子 scope、全部 metric | 子 instance、assert/functional、clear | 递归/性能路径 |
| functional 层级 | covergroup/coverpoint/cross/bin 对象与计数 | 零权重/无对象 | group_by、gap |
| functional EL | functional status 后 save EL | coverpoint/cross/annotation | 是否需要 EL synthesizer |
| code gap/raw | container/leaf gap、raw 文本可用性 | 空 scope/全排除 | gap_id、line/branch |
| export 路径/atomic | roots/`..`/symlink/已存在目录 | 越界路径 | 路径策略 |
| CSV 方言 | Python/C++ 双向读写 | 缺列/多行 reason | CSV 能力 |
| EL load | Python EL→C++、C++ EL→Python | instance-only/functional EL | 互操作 |
| strict | covered/未 covered/混合 | 非法 policy | strict parity |

### 3.4 门禁

任何 Phase 1+ 生产实现开始前，对应矩阵行必须有 `confirmed` 证据。probe 推翻旧结论时
先改文档；证明没有原生能力时，优先实现等价 synthesizer，不能静默降级。

## 4. Phase 1：读/摘要能力

文件：`xcov/src/coverage/ucapi_backend.cpp/.h`、`xcov/src/actions/dispatch.cpp`

1. `functional_coverage.summary` 实现 `group_by=coverpoint|cross`；不实现 schema 外
   `bin` 分组。
2. `FunctionalGap` 增加 `cross`，导出填实际值。
3. zero-weight / 0/0 行按 Python 语义归一化；若 probe 证明无法完全一致，capability
   test 使用归一化行集合并记录差异。
4. line/branch gap 按 probe 确认的 container/leaf 语义补全，保证 gap 身份集合和
   `gap_count` 与 Python 归一化一致。
5. 测试：coverpoint/cross、cross 字段、zero_coverable、0/0、line/branch。

## 5. Phase 2：Export 与 `exports`

文件：`dispatch.cpp`、`core/fs.*`、`ucapi_backend.*`

1. code export：稳定 `gap_id`；raw artifact 真实落盘；`raw` 字段不再指向不存在文件。
2. functional/assert export：生成 raw 文本 + Markdown 证据（格式可不同），cross 字段完整。
3. 路径/发布：C++ 实现 `resolve_artifact_path` 等价策略（绝对路径开关、`..`、
   `XVERIF_XCOV_EXPORT_ROOTS`、symlink）；`export.*` 拒绝已存在目录，stage+rename，
   失败清理；`export.exclude`/CSV 共用。
4. `exclude.add exports`：解析 path/items、校验 VDB/scope/format/gap_id；与 refs 共用
   事务、reason/CSV/EL；refs/exports 互斥；preflight 失败整批回滚。
5. 测试：gap_id/raw/Markdown/exports/path/已存在目录。

## 6. Phase 3：CSV / EL / exclusion 生命周期

文件：`dispatch.cpp`、`exclusion/*`、`session/*`

1. CSV 同时读取 ref 方言和 Python URG 方言，输出一种双方可消费的 canonical 方言；
   保持 header/字段/编码/多行 reason 校验。
2. `csv.validate` 补 enum、空 reason、引号完整性、selector 互斥；`csv.compile` 输出
   四类 EL，失败不发布部分 artifact。
3. coverpoint/cross EL：优先 UCAPI 原生；不产出则实现 C++ EL synthesizer；C++/Python
   双向 `exclude.load` 验证。
4. `exclude.add/remove` 多 ref/export item 共用 baseline；失败恢复
   DB/records/removed_refs/EL。
5. loaded EL / EL→CSV：按 probe 确认 Python 同等能力；扩展 EL section metadata；
   双向 load 测试。

## 7. Phase 4：strict、性能、文档与收尾

1. strict 两后端 covered/未 covered/混合对照；C++ 保持当前 bulk + strict 预检，
   如行为不一致先对齐。
2. 性能：保持 instance bulk；记录 open/metrics/export/exclusion，确认无 URG 依赖回退。
3. 文档：更新 capability matrix、probe results、plan-v2、handoff、README/skill；
   旧错误结论必须按新 probe 修正。
4. 每 Phase 中文 commit、全量回归、推送 master；默认 `ucapi`（显式 urg 保留），不发布 release。

## 8. 测试与验收

新增 `xcov/tests/test_cpp_capability.py` 和 `xcov.cpp_capability` suite：

- 30 action 能力矩阵；
- 归一化 read/functional/export 对比；
- exports/gap_id/raw/Markdown；
- path policy；
- CSV 双向互操作；
- coverpoint/cross EL；
- batch transaction；
- loaded EL；
- strict；
- 性能 smoke。

验收命令：

```bash
.conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xcov.unit
.conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xcov.cpp_parity
.conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xcov.cpp_actions
.conda-xverif/bin/pytest --xverif-gate regression --xverif-suite xcov.cpp_capability
.conda-xverif/bin/pytest --xverif-gate regression --xverif-suite skills.xverif
XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression -n auto
```

- 所有 P0/P1 行有 probe 证据；
- capability suite 无未解释 skip/xfail；
- CSV/EL 双向互操作；
- 显式 `urg` 行为保留；
- `git status --short` 只含本任务文件。

## 9. 风险与回滚

| 风险 | 处理 |
|---|---|
| 旧 probe 结论错误 | 新 probe 矩阵为准，推翻时先改文档再改代码 |
| UCAPI 无原生 coverpoint/cross EL | 先 probe 原生 save，再 C++ synthesizer，Python load 验证 |
| UCAPI 无 raw URG 文本 | 生成等价 C++ raw 文本，不承诺字节一致 |
| CSV 方言改动破坏往返 | 读写双方言，canonical 输出一种，完整回归 |
| 0/0/zero-weight 改动影响测试 | 用 Python 语义逐项更新 |
| 路径收紧破坏旧调用 | 文档说明 `XVERIF_XCOV_EXPORT_ROOTS`，测试覆盖 |
| 范围过大 | 按 Phase 提交/回归，单 Phase 可回滚；计划变更先更新本文件并请用户确认 |

## 11. 执行进度（2026-12-02）

已完成并验证：

- Phase 0 probe 基座、能力矩阵、正反例和重复运行；
- functional coverpoint/cross、cross 字段；
- line/branch gap；
- code/toggle/functional/assert artifact 双向 `exclude.add exports`；
- code/toggle CSV 双向；
- export path/gap_id/raw/Markdown；
- coverpoint/cross EL 合成；
- refs/exports 批次原子回滚；
- strict covered scope；
- 全量 host regression 1723 passed（P0 批次完成后），
  `xcov.cpp_capability` 13 passed；
- zero-weight 已通过 instance coverpoint 的 `covdbWeight` 对齐；
- container CSV 的 Python 响应 schema 已修复（用户批准修改 Python 参考实现）；
- `csv.compile` 四类 EL 已按 kind 分离。

仍待补：

- strict 未覆盖/混合场景；
- loaded EL / EL→CSV 最终矩阵；
- `per_instance=0` / 多 instance 的 weight 回归。

在这些项关闭或经用户确认降级前，本计划不能标记为完成。

## 10. 假设

- Python `urg` 是能力参考；本轮经用户明确批准，只修复了 Python 容器 CSV
  响应 schema，不改变 coverage 语义。
- UCAPI 版本以当前 host 的 X-2025.06-SP1 为准；其他版本差异通过 probe 显式处理。
- 默认后端和 release 策略不变；本次不发布 release。


## P0 实测修复批次（2026-12-02）

已修复：functional group weighted union / large top fallback、cross level
exclusion、functional gaps status/weight、toggle signal ref 全 edge、
condition ref line 去重、strict functional covered 拒绝、functional bin
CSV/compile 限定、multi-instance fixture。

验证：xcov.cpp_capability 32、xcov.cpp_actions 99、全量 1723 passed。

剩余：外部 loaded EL 回灌依赖 source EL 仍存在；compile functional EL
已切原生 section；strict uncovered/mixed fixture 已加入。
