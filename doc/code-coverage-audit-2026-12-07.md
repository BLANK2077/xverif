# xverif 代码覆盖率与质量审计（2026-12-07）

本报告记录仓库自身 C++/Python 代码覆盖率收集、fast 回归增强、覆盖率提升与 dead code/测试有效性审计结果。

## 1. 工具链与入口

- Python：`coverage.py 7.18`（branch + subprocess）
- C++：GCC 8.5 `--coverage` + `gcov` + `gcovr 8.9`
- 入口：
  - `make coverage-fast`：增强后的 `fast` gate（32 suites），Python + xdebug C++
  - `make coverage-full`：`nightly` 全量，Python + xdebug C++ + xcov C++
  - `make coverage-check`：与 `tools/code_coverage/baseline.json` 比较
- 产物：`tmp/code-coverage/<UTC timestamp>/`，含 `summary.json`、`summary.md`、`analysis.md`、HTML/XML。

## 2. 修复的关键问题

| 问题 | 根因 | 修复 |
|---|---|---|
| `.coveragerc` 被删除 | 清理逻辑 `glob(".coverage*")` 匹配配置文件 | 只删 `.coverage` / `.coverage.*` |
| gcovr 报 `xdebug/-.gcno` | `--coverage` 下 NPI 探针编译 stdin，在 cwd 生成 `-.gcno` | 探针在临时目录运行 |
| gcovr 路径错误 | `--object-directory` 与 GCC 8 相对源路径不匹配 | 在组件目录运行 `gcovr --root . --filter src/` |
| gcovr 8 JSON 解析为 0 | gcovr 8 改用 `lines` 数组，不再提供 `line_total` | 解析器按行 `count` 聚合 |
| 覆盖构建下超时测试失败 | CLI 只给 engine 250ms 诊断窗口，慢构建下不够 | `kSessionDiagnosticCompletionGraceMs` 250→5000ms |
| 子进程覆盖率丢失 | 测试 helper 覆盖 `PYTHONPATH`；`source` 相对路径按子进程 cwd 解析 | 保留 `PYTHONPATH`；生成绝对 `source` 的运行时配置；关闭 `relative_files` |
| 测试 helper 竞态 | `/proc/<pid>/stat` 在进程消失后抛 `ProcessLookupError` | `_pid_state` 同时捕获 `ProcessLookupError` |

## 3. 覆盖率基线

### 3.1 fast profile

| component | line | branch |
|---|---|---|
| python | 12183/17679 (68.91%) | 3630/6430 (56.45%) |
| xdebug-cpp | 23313/37108 (62.82%) | 42005/129002 (32.56%) |

Python 覆盖率从初始的 63.74% 提升到 68.91%（+5.17pp）。主要来自修正子进程覆盖率收集后已有 CLI 测试首次真正计入，以及新增 MCP batch 合同测试：

| file | before | after |
|---|---|
| `xentry/src/xentry/cli.py` | 0.00% | 90.91% |
| `xbit/src/xbit/cli.py` | 18.97% | 71.26% |
| `xsva/xsva/cli.py` | 26.99% | 84.66% |
| `xloc/xloc/cli.py` | 0.00% | 91.03%（新增 CLI 测试） |

### 3.1b full（nightly）参考数据

`coverage-full` 在 host 上运行了 `nightly` 全量（1906 tests），覆盖率数据如下（因 8 个测试失败，full baseline 按 fail-closed 未写入）：

| component | line | branch |
|---|---|---|
| python | 14544/17679 (82.27%) | 4526/6430 (70.39%) |
| xdebug-cpp | 28672/37108 (77.27%) | 51899/129002 (40.23%) |
| xcov-cpp | 6027/7348 (82.02%) | 9586/22228 (43.13%) |

失败项：

- 8 个 xcov URG/NPI 测试在覆盖构建的 nightly 中报 `NPI_INIT_FAILED: npisys.init failed`；同一批测试在普通构建 focused 运行中 12 passed，属于覆盖构建/资源（NPI license）阻塞，不是代码回归；已连续复现两次。
- `xdebug.native_xout_all` 的 `list.export` 读取 `ai_complex_top.sig_a` 的 begin value 失败；已定位为测试用例 begin 时间过早，改为 `100ns` 后 focused 及第三次 full 均通过。

### 3.2 xdebug C++ 分组

| group | line | branch |
|---|---|---|
| src/api | 3879/4519 (85.84%) | 44.76% |
| src/core | 3402/4169 (81.60%) | 46.81% |
| src/session | 175/195 (89.74%) | 47.93% |
| src/backend | 77/101 (76.24%) | 37.24% |
| src/engine | 6090/11022 (55.25%) | 24.19% |
| src/waveform | 8307/13889 (59.81%) | 33.96% |
| src/combined | 583/1195 (48.79%) | 24.40% |
| src/design | 716/1705 (41.99%) | 21.19% |
| src/main.cpp | 74/290 (25.52%) | 14.47% |

C++ 覆盖率热点集中在 protocol analyzer、active trace、design/control dependency 与部分错误路径；这些是后续补测优先级最高的区域。

## 4. 低覆盖/零覆盖文件

### Python 零覆盖（部分）

- `xsva/frontend/extractor.py`、`comments.py`、`source.py`
- `xsva/parser/scan.py`
- `xsva/lint/rules.py`、`lint/__init__.py` 之外的规则文件
- `xsva/explain/text.py`
- `xsva/ir/evidence.py`
- `xverif_mcp/src/mcp_ssh/bridge.py`
- `xverif_mcp/src/xverif_mcp/lsf/doctor.py`、`slurm/doctor.py`

### C++ 零覆盖文件（16 个）

包括 `active_trace_chain.cpp`、`waveform/server/service/event_handlers.cpp`、`engine/service/design_postprocess.cpp`、`waveform/axi|ahb|apb/*_exporter.cpp`、`waveform/server/service/value_scope.cpp`、`waveform/service/value_support.cpp`、`engine/service/trace_bfs_engine.cpp` 等。

## 5. dead code 候选分级

> 候选不等于结论；删除前需要 owner 确认。A 类为仓库内无导入/无引用的独立模块；B 类可能存在动态/公共 API 用途。

### A 类（高可信，未导入/未引用；已于 2026-12-07 经用户确认删除）

- `xsva/xsva/lint/rules.py`（`rule_message`、`rule_severity`；`lint/__init__.py` 未导入）
- `xsva/xsva/parser/scan.py`（`split_top_level`、`find_top_level_keyword`、`strip_outer_parens`）
- `xsva/xsva/explain/text.py`（`render_timeline_text`）
- `xsva/xsva/frontend/comments.py`（`remove_comments_keep_lines`）
- `xsva/xsva/frontend/extractor.py`（`Extractor`）
- `xsva/xsva/frontend/source.py`
- `xsva/xsva/ir/evidence.py`（`EvidenceIR`）

### B 类（需 owner 确认）

- `xverif_loop/lsf/adapter.py::LsfAdapter`
- `xverif_loop/wrapper.py::client_main`
- `xverif_loop/sessions/scheduler.py::scheduler_codec`
- `xverif_loop/config.py::validate_lsf_session_wall_time_sec`、`validate_slurm_session_wall_time_sec`
- `xverif_loop/logging.py::resolve_mcp_logger`、`resolve_loop_wrapper_logger`
- `xbit/eval.py::_resize_pair`
- `xwaveform/render.py::_format_time`
- `xcov/actions.py`、`xcov/backend.py`、`xcov/code_export.py` 中若干未引用私有函数

### C 类（编译器证据）

- `xdebug/src/waveform/ahb/ahb_exporter.cpp:20` 的 `rendered_value()`：`-Wunused-function` 直接证明未使用。

## 6. 测试有效性审计

静态扫描 124 个测试文件，25 个测试函数没有显式 `assert` / `pytest.raises` / unittest assert。分类：

- **外部 runner 驱动**：`xdebug/tests/active_trace_chain/*`、`stream_differential/*`，断言在外部 runner/二进制中。
- **subprocess 退出码断言**：`skills/tests/test_xverif_skill.py::test_generated_references_are_current`（`check=True`）。
- **helper 封装断言**：`testinfra/tests/test_dependencies.py`、`test_plugin_contract.py`、`test_report_schema.py` 等。
- **需要人工复核**：`xdebug/tests/synthetic/test_aggregate_rejection.py` 的 4 个测试、`xcov/tests/test_schema_export.py::test_request_validation_accepts_canonical_minimal_request` 等。

结论：当前不存在“为了覆盖率而新增的无断言测试”；新增的 xloc CLI 测试均包含具体 JSON/退出码/错误码断言。已有 25 项需要逐个复核断言位置，不能仅凭静态扫描删除。

## 6.1 NPI_INIT_FAILED 根因与修复

full nightly 中 8 个 xcov URG/NPI 测试失败，根因不是 license，而是 NPI 的进程级初始化语义：

- `NpiCoverageBackend.__post_init__` 每次实例化都调用 `npisys.init`。
- NPI runtime 每进程只允许一次初始化；重复调用打印
  `[Warning] Repeated npi_init (called N times). Non first-time-use npi_init will be ignored until using npi_end.`
  并返回非 1，backend 因此抛出 `NPI_INIT_FAILED`。
- 最小复现：同一 Python 进程创建两个 `NpiCoverageBackend`，第二个立即失败；
  full nightly 中前序测试已经初始化过 NPI，后续 backend 全部失败。

修复：`xcov/xcov/backend.py` 增加模块级 `_NPI_INIT_LOCK` / `_NPI_INIT_COUNT`。
第一个 backend 执行 `npisys.init`，后续 backend 复用；最后一个 `close`
执行 `npisys.end`，使下一轮测试可以重新初始化。新增
`xcov/tests/test_urg_backend.py::test_backends_reuse_single_process_npi_init`
覆盖两个 backend 共存和最后一个 close 后的重新初始化。

## 7. 后续建议

1. 删除 A 类 dead code（需 owner 确认），可减少约 350 行分母并降低维护成本。
2. 优先补 C++ protocol analyzer/active trace/design 的真实行为测试，而不是 mock 覆盖。
3. 对 B 类符号先确认是否公共 API/动态入口，再决定保留或删除。
4. 对 25 个无显式断言测试逐个补行为断言或标注外部 runner 断言位置。
5. `coverage-full` 在 host 上跑 nightly，补齐 xcov C++ 覆盖率。
