# xverif 代码覆盖率

本页说明如何统计 xverif **仓库自身**的 C++/Python 代码在测试中的覆盖率（不是被测芯片设计的 functional/code coverage）。

## 工具链

- Python：`coverage.py`（branch + parallel + 子进程 `process_startup`）
- C++：GCC `--coverage` + `gcov` + `gcovr`
- 环境：`.conda-xverif` 中安装 `coverage`、`pytest-cov`、`gcovr`

```bash
.conda-xverif/bin/python -m pip install coverage pytest-cov gcovr
```

## 前置条件

两个 profile 都在 host 上运行，因为增强后的 `fast` gate 已包含真实 NPI 集成套件：

- `XVERIF_TEST_EXECUTION_ENV=host`
- `VERDI_HOME` 与可用的 NPI license
- `make`、`g++`、`gcov`
- P1 套件所需的 Fixture 已在 `.xverif-test-cache/` 中
- 运行期间独占工作树，不同时启动其他 gate 或构建

覆盖构建会替换 `xdebug/xdebug`、`xdebug/libexec/xdebug-engine`、`xcov/bin/xcov`；脚本默认在结束后恢复普通构建。

## 命令

```bash
# fast：增强后的 fast gate（Python unit + CLI smoke + C++ 单测 + 真实 NPI 集成）
make coverage-fast

# full：nightly 全量，额外收集 xcov C++ 覆盖率
make coverage-full

# 与 tools/code_coverage/baseline.json 比较
make coverage-check
```

直接调用脚本可以获得更多控制：

```bash
.conda-xverif/bin/python tools/code_coverage/run_code_coverage.py \
  --profile fast \
  --write-baseline \
  --pytest-arg=--xverif-suite \
  --pytest-arg=xdebug.static
```

常用参数：

| 参数 | 说明 |
|---|---|
| `--profile fast\|full` | 选择 gate 与默认组件 |
| `--components python,xdebug-cpp,xcov-cpp` | 覆盖组件子集 |
| `--no-cpp` | 只收集 Python |
| `--no-restore-build` | 不恢复普通构建（CI 干净环境使用） |
| `--write-baseline` | 测试成功时更新对应 profile 的 baseline |
| `--fail-fast` | 测试失败后不再收集报告 |
| `--output DIR` | 指定输出目录（默认 `tmp/code-coverage/<UTC timestamp>`） |

## 输出

```text
tmp/code-coverage/<timestamp>/
  summary.json           # 机器可读的组件/包覆盖率
  summary.md             # 人读汇总与 missing hotspots
  run.log                # 构建/测试/收集完整日志
  pytest.log             # pytest 输出
  python/
    coverage.json/.xml
    html/index.html
  cpp/
    xdebug.json/.xml
    xdebug/index.html
    xcov.json/.xml       # 仅 full
    xcov/index.html
```

`tmp/code-coverage/latest.json` 始终指向最近一次成功的 summary，`make coverage-check` 默认读取它。

## baseline 与门禁

- `tools/code_coverage/baseline.json` 按 `fast` / `full` 分区保存组件 line/branch 百分比。
- `make coverage-fast` 配合 `--write-baseline` 生成 fast 分区；`make coverage-full` 生成 full 分区。
- baseline 只能人工运行 `run_code_coverage.py --write-baseline` 后提交，CI 不自动更新。
- `check_thresholds.py` 规则：
  - required 组件缺失或低于 baseline（默认 `--max-drop 0.0`）→ 退出 1；
  - optional 组件缺失只警告；
  - baseline 缺少对应 profile → 退出 1。

## CI 接入

仓库不绑定具体 CI 平台，任何 CI 都可以调用：

```bash
# 带 NPI license 的 host runner
export XVERIF_TEST_EXECUTION_ENV=host
make coverage-fast
make coverage-check
```

- fast 门禁约 6–8 分钟测试 + 一次 xdebug 覆盖构建/恢复；CI 容器可用 `--no-restore-build` 省去恢复。
- full 门禁跑 `nightly`，只能在有 license 的 host runner 上执行。
- 建议 fast 每次提交运行，full 放在 nightly 或每日任务。
- 覆盖率运行串行，不使用 `-n auto`。

## 限制与失败语义

- 不做 diff coverage；门禁比较整体/分组件基线。
- Python 子进程通过 `sitecustomize` + `COVERAGE_PROCESS_START` 收集；未安装 coverage 的系统 `python3` 会被跳过。
- C++ 只统计 `xdebug/src` 与 `xcov/src`，排除 `third_party`、`tests`、`build`。
- 构建失败退出 4；测试失败仍收集已产生数据并退出 1；锁冲突退出 3；报告失败退出 5；恢复普通构建失败退出 6。
- nightly 依赖缺失（VCS/VIP/UCAPI/license）时如实失败，不 fallback、不跳过 required suite。
