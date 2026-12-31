# xverif

[English](README.md) | **简体中文**

> [!IMPORTANT]
> **开源范围与 Synopsys proprietary dependencies**
>
> 本仓库以 MIT License 发布的范围仅包括仓库中由本项目独立开发的 source code 和 documentation。仓库不包含、也不授权 Synopsys Verdi NPI、**UCAPI**、FSDB Reader、coverage runtime、headers、libraries、source 或 documentation。xcov 的**默认 `ucapi` 后端**需要用户自行构建 C++ 二进制并安装 Verdi/UCAPI；旧 Python/URG 路径保留为显式 `XVERIF_XCOV_BACKEND=urg`。UCAPI 的源码和库不属于本仓库开源范围。
>
> `xdebug` 和 `xcov` 的部分能力需要用户在本地另行取得合法授权并安装相应 Synopsys software；设置 `VERDI_HOME` 或能够访问相关文件本身不代表已经获得 NPI/FSDB API 的使用权或 redistribution 权。不得把 `libNPI.so`、`libnpiL1.so`、`libnffr.so`、Synopsys headers/documentation，或包含这些内容的 binary、package、container image 随本仓库分发。具体边界见 [`THIRD_PARTY.md`](THIRD_PARTY.md)。

`xverif` 是面向芯片验证 debug agent 的本地工具仓库，提供确定性的设计/波形调试、coverage、bit 计算、entry 解析、日志位置还原、SVA 语义、验证知识持续记忆能力，以及统一的 MCP 入口：

- [`xdebug`](xdebug/README.md)：查询设计数据库和波形数据库里的事实。
- [`xbit`](xbit/README.md)：确定性计算 bit、literal、slice、表达式和 expected value。
- [`xentry`](xentry/README.md)：按配置解析多拍 byte fragments，输出 raw entry 域段。
- [`xloc`](xloc/README.md)：UVM 日志位置压缩与恢复，降低 LLM token 噪声。
- [`xwiki`](skills/xwiki/SKILL.md)：维护验证项目 LLM wiki 的持续记忆 skill，避免 agent 每次 session 从 0 理解项目。
- [`xsimdebug`](skills/xsimdebug/SKILL.md)：通过终端 PTY 实时操作 VCS UCLI 或 Xcelium Tcl 调试仿真。
- [`xsva`](xsva/README.md)：把 SystemVerilog Assertion 编译为结构化 IR，并生成确定性解释和可视化。
- [`xcov`](xcov/README.md)：查询 VCS/Verdi coverage database，输出 compact coverage evidence。
- [`xwaveform`](xwaveform/README.md)：把 xdebug `list.export` 的波形数据渲染成 JPG 和 stats 文件，供宏观观察。
- [`xverif-mcp`](xverif_mcp/README.md)：统一 MCP server，xdebug/xcov 作为 stateful backend，其他工具以 stateless CLI adapter 接入。

简单说：`xdebug` 负责“事实从哪里来、某时刻发生了什么”，`xbit` 负责“这些值按 SystemVerilog 规则算出来到底是多少”，`xentry` 负责“这个 entry 的 bit 域段按配置切出来是什么”，`xloc` 负责“这条 log 在哪个文件的哪一行，但只在需要时才查”，`xwiki` 负责“把验证环境、DUT 功能、workflow、debug 入口等知识编译进持续 LLM wiki”，`xsimdebug` 负责“直接操作正在运行的 VCS 或 Xcelium 仿真”，`xsva` 负责”assertion 的 temporal 语义先降成 IR，再解释给人和 agent”，`xcov` 负责“coverage database 里哪些 scope/object/bin 已覆盖或未覆盖，并给出源码 evidence”，`xwaveform` 负责“把导出的波形数据渲染成图，用于宏观观察，但不替代确定性证据”，`xverif-mcp` 负责”把确定性工具统一暴露给 AI agent 的 MCP 协议入口”。

## 工具概览

下面先说明所有工具共用的输出格式，再逐个说明每个工具的用途和入口。

### 默认输出格式：XOUT

除显式机器协议外，xverif 用户命令默认输出 `xout` 结构化文本，第一行形如：

```text
@xdebug.trace.driver.v1
```

`xout` 使用领域化紧凑区块（例如 header、矩阵、表格与源码窗口）与稀疏完整性标记，目的是让 AI 少读无用 JSON envelope 与样板字段。需要脚本解析、schema 校验或完整字段时，显式加 `--json`（已知逻辑值标量化、完整性稀疏化、错误扁平提升）；内部 agent stdio/hook 协议仍保持紧凑 JSON（MCP 与 `xcov --stdio-loop` 采用单路负载传输）。

### xdebug

`xdebug` 是 xtrace 与 xwave 合并后的统一调试工具。它通过 JSON API 查询 Verdi/VCS `daidir` 设计事实、FSDB 波形事实，或在两者同时存在时做 combined/debug join。

适合的问题：

- 查信号 driver、load、依赖图、路径和源码 evidence。
- 查波形值、事件、窗口验证、signal changes、handshake 异常。
- 查 APB/AXI 协议异常、latency、outstanding、error response。
- 在具体波形时间点定位当前生效 RTL driver：`trace.active_driver`。

入口示例：

```bash
tools/xdebug -h
printf '%s\n' '{"api_version":"xdebug.v1","action":"actions"}' | tools/xdebug -
printf '%s\n' '{"api_version":"xdebug.v1","action":"actions"}' | tools/xdebug --json -
tools/xverif-mcp
```

NPI engine 是 source-only wrapper：用户需要自行在已合法授权的 Synopsys 安装上编译并运行。见 [`xdebug/README.md`](xdebug/README.md) 与 [`THIRD_PARTY.md`](THIRD_PARTY.md)。

### xbit

`xbit` 是确定性 bit/value/expression 计算器。它不读取 RTL、不分析层次结构，只负责把输入值按明确规则算对，避免 agent 靠心算处理位宽、符号位和表达式。

适合的问题：

- SV literal、hex/bin/decimal 转换。
- signed/unsigned 解释。
- bit slice/index、concat、repeat、mask、popcount、onehot。
- 常量表达式、valid-ready 条件、expected value 比较。
- 对 `xdebug` 返回的 compact values 做二次计算。

入口示例：

```bash
tools/xbit conv "8'shff"
tools/xbit eval "data[15:8] == 8'hbe" --var data=32'hdead_beef
```

完整说明见 [`xbit/README.md`](xbit/README.md)。

### xentry

`xentry` 是 JSON-first 的多拍 entry 域段解析器。它接收 canonical byte fragments，由外部 config 定义字段布局，只输出 raw field slices 和 provenance，不做协议理解或字段类型语义解码。

适合的问题：

- 解析 descriptor、metadata、table entry、WQE、CQE 或 header field。
- 把多拍 byte fragments 按有效 bit 拼成 entry。
- 按配置切出 field raw hex/bin。
- 查看跨拍 field 来自哪一拍、哪些 bit。

入口示例：

```bash
printf '%s\n' '{"api_version":"xentry.v1","action":"decode","config_path":"xentry/examples/entry.yaml","input_path":"xentry/examples/fragments.jsonl"}' | tools/xentry -
tools/xentry '{"api_version":"xentry.v1","action":"explain","config_path":"xentry/examples/entry.yaml"}'
tools/xentry --json '{"api_version":"xentry.v1","action":"explain","config_path":"xentry/examples/entry.yaml"}'
```

完整说明见 [`xentry/README.md`](xentry/README.md)。

### xloc

`xloc` 是 LLM-friendly 的 UVM 日志位置压缩与恢复工具。它将 UVM 仿真日志中冗长的文件路径替换为简短 `L_XXXXXXXX` ID，通过 sidecar JSONL 映射文件支持按需恢复源码上下文，降低 LLM 处理 log 的 token 噪声。

适合的问题：

- 解析仿真日志中 `L_XXXXXXXX` 对应的源码位置。
- 统计日志中高频报错的热点位置。
- 查看 loc_id 对应的源码上下文。
- 给带 loc_id 的日志添加可读注释。

入口示例：

```bash
tools/xloc resolve L_00000001 --map out/sim.log.xloc.jsonl
tools/xloc stats out/sim.log
```

完整说明见 [`xloc/README.md`](xloc/README.md)。

### xwiki

`xwiki` 是芯片验证持续记忆 skill。它要求 agent 通过 `XWIKI_DIR` 找到当前 session 的 LLM wiki，从 `index.md`、concept 页面、反向索引和 `rg` 逐步查询验证环境、DUT 功能、接口、testbench、workflow、debug 入口等信息，并把新的稳定发现编译回 wiki。

适合的问题：

- 给新 agent 复用验证项目持续记忆，避免每次从 0 阅读仓库。
- 查询 DUT、验证环境、接口、sequence、checker、scoreboard、coverage、workflow 和 debug 入口。
- 将源码、README、spec、test、wave/debug 报告或用户说明编译成 wiki concept。
- 用 hook/validator 检查 wiki frontmatter、相对链接、log、deprecated 页面和 backlinks。

入口示例：

```bash
export XWIKI_DIR=/path/to/project/wiki
python skills/xwiki/scripts/validate_xwiki.py
```

完整说明见 [`skills/xwiki/SKILL.md`](skills/xwiki/SKILL.md)。

### xsva

`xsva` 是 SystemVerilog Assertion 语义编译工具。它不替代 VCS/Formal，也不让 LLM 直接自由解释 SVA 原文；它把 property/assertion 从文本 lowering 成 Surface IR、Sequence IR、Timeline IR，再从 IR 生成文本、Markdown 或 JSON 输出。

适合的问题：

- 列出 `.sva/.sv` 文件中的 property/assert/assume/cover。
- 检查 `|->`、`|=>`、`##N`、`##[m:n]`、range suffix path expansion 等 temporal 语义。
- 查看 local variable capture、per-attempt binding 和后续 `depends_on_captures`。
- 对 `first_match`、`intersect` 等高级 sequence 输出语义摘要，内部保留保守状态但不在用户解释中暴露。
- 为 SVA review、agent debug 和 golden regression 生成确定性 IR/解释。

入口示例：

```bash
tools/xsva list --file xsva/tests/golden_ir/simple_impl/input.sva
tools/xsva parse --file xsva/tests/golden_ir/ranged_delay/input.sva --property p_ranged --emit timeline-ir
tools/xsva explain --file xsva/tests/golden_ir/path_expand/input.sva --property p_path
```

完整说明见 [`xsva/README.md`](xsva/README.md)。

### xcov

`xcov` 是面向 AI/MCP 的 VCS/Verdi coverage database 查询引擎。它用 `xcov.v1` JSON request 查询 `simv.vdb` / `merged.vdb`，默认输出 `xout`，支持 code coverage、functional coverage、scope summary、coverage holes、source file/line 映射和大结果导出。默认后端是 C++/UCAPI（`XVERIF_XCOV_BACKEND=ucapi`），先执行 `make -C xcov` 构建 `xcov/bin/xcov`；只有显式需要 Python/URG 路径时才设置 `XVERIF_XCOV_BACKEND=urg`。

适合的问题：

- 打开大型 coverage database，并通过 session 复用打开成本。
- 查询 line/toggle/branch/condition/fsm/assert/functional coverage。
- 按 hierarchy scope 查看 summary、children 排名和 scope search。
- 查 coverage holes，并保留 `file/line` evidence。
- 根据源码 `file/line/window` 反查 coverage item。
- 导出 code/functional/assert 缺口为结构化 JSON/XOUT/raw URG bundle，以及可持久化的 CSV/EL exclusion。

入口示例：

```bash
printf '%s\n' '{"api_version":"xcov.v1","action":"session.open","target":{"vdb":"merged.vdb"},"args":{"name":"cov0"}}' | tools/xcov --json -
tools/xcov --stdio-loop
```

MCP 工具入口使用对称的 `xverif_cov_session_open/list/doctor/close/kill/gc` 和 `xverif_cov_query`。coverage query 禁止绕过 manager 直接调用 native lifecycle action；真实 NPI coverage 查询需要可访问 Synopsys license server，环境不满足时直接报告，不自动切换 Python 或 backend。

完整说明见 [`xcov/README.md`](xcov/README.md)，agent 能力说明见 [`skills/xverif/references/xcov.md`](skills/xverif/references/xcov.md)，MCP 运行环境问题见 [`skills/xverif-admin/SKILL.md`](skills/xverif-admin/SKILL.md)。

## Agent 与 MCP 接入

Codex、Claude Code、Antigravity CLI 和 OpenCode 可按[插件安装指南](doc/plugin.md)接入。默认使用插件自带的源码。需要共享运行时，可将 `XVERIF_HOME` 指向已有部署的绝对路径。同一宿主只选一种注册方式，避免重复加载。

`tools/xverif-mcp` 是统一 stdio MCP server（`python -m xverif_mcp.server`），xdebug 作为设计/波形 stateful backend，xcov 作为 coverage stateful backend，xbit/xentry/xloc/xsva 以 stateless CLI adapter 接入。
如果 AI 客户端在登录机、NPI/FSDB 查询需要跑到 LSF 或 Slurm 计算节点，可以设置 `XVERIF_MCP_BACKEND=lsf`（经 `bsub -I`）或 `XVERIF_MCP_BACKEND=slurm`（经 `salloc`），让 MCP wrapper 启动集群内 per-session stdio-loop 进程。不同 session 并行，同一 session 串行。
MCP 始终提供全部工具组、状态修改和文件输出能力；配置项与旧版本迁移见 [MCP README](xverif_mcp/README.md)。
如果不走 MCP 且本机无法直连计算节点 TCP 端口，xdebug 原生支持 `transport:"file"`，通过共享文件系统在 session 目录下交换 request/response。

所有 MCP tool 通用支持 `xverif_output_path` / `xverif_output_append` 参数，可将响应同时写入文件；文件写入失败会返回 `OUTPUT_WRITE_FAILED`，不能把原 action 成功当作完整成功。

使用 Antigravity CLI（`agy`）时，在本仓库内会自动发现根目录 `AGENTS.md` 与 `.agents/skills.json` 指向的 `skills/`；如需跨项目全局使用，运行 `make install-all-skill`（同步至 `~/.codex/skills`、`~/.claude/skills` 与 `~/.gemini/config/skills`），并通过 `agy mcp add` 或 `~/.gemini/config/mcp_config.json` 注册 MCP server（详见 [`xverif_mcp/README.md`](xverif_mcp/README.md)）。

## 推荐 Shell 入口

为了在任意目录和非交互 shell 中稳定调用，建议把统一 wrapper 目录加入 `PATH`。示例中的 `<xverif-root>` 表示本仓库根目录，请按本机实际路径替换。

Bash / Zsh：

```bash
export XVERIF_HOME=<xverif-root>
export PATH="$XVERIF_HOME/tools:$PATH"
```

Tcsh：

```tcsh
setenv XVERIF_HOME <xverif-root>
setenv PATH "$XVERIF_HOME/tools:$PATH"
```

配置后：

```bash
xdebug -h
xbit conv "8'shff" --json
xentry '{"api_version":"xentry.v1","action":"explain","config_path":"xentry/examples/entry.yaml"}'
xloc resolve L_00000001 --map out/sim.log.xloc.jsonl
xsva list --file xsva/tests/golden_ir/simple_impl/input.sva
xcov --stdio-loop
```

所有工具入口统一放在 `tools/` 目录下。

## 同步 Agent 环境变量

Claude Code、Codex 等 AI agent 通常由 IDE、插件或独立进程启动，不一定继承当前交互 shell 里已经 `source` 过的 Verdi、license、LSF、Python、`PATH` 等环境。这样会出现命令行里 `xdebug`/`xcov`/MCP 能跑，但 agent 里找不到工具、license 或动态库的问题。

根目录脚本 [`sync_agent_env.py`](sync_agent_env.py) 用来把当前 `env` 增量写入项目级 agent 配置。脚本零第三方依赖，兼容 Python 3.8+：

```bash
./sync_agent_env.py --target claude       # 写入 .claude/settings.json 的 env
./sync_agent_env.py --target claude-local # 写入 .claude/settings.local.json 的 env
./sync_agent_env.py --target codex        # 写入 .codex/config.toml 的 shell_environment_policy.set
./sync_agent_env.py --target codex --dry-run
```

同步规则是“当前环境中存在的变量覆盖配置里的同名变量；当前环境中没有的旧变量保持不变”。脚本不做敏感变量过滤，运行前请确认当前 shell 里允许落盘的 token、key、password 等变量。

## 通过 ssh 使用 EDA 机器

NPI、FSDB 和 coverage 查询需要一台装有 Verdi 且有 license 的机器。当 agent 跑在另一台机器上时——
例如 AI 服务器能上外网、EDA 服务器不能——把 EDA 机器的 MCP server 通过 ssh 暴露出来，而不是
搬运数据：

```json
{
  "mcpServers": {
    "xverif-remote": {
      "command": "<本地-conda-env>/bin/python",
      "args": ["-m", "mcp_ssh"],
      "env": {
        "PYTHONPATH": "<本地-xverif>/xverif_mcp/src",
        "XVERIF_MCP_SSH_HOST": "user@eda-host",
        "XVERIF_MCP_SSH_REMOTE_ROOT": "<EDA机器上的-xverif-路径>",
        "XVERIF_MCP_SSH_REMOTE_PYTHON": "<EDA机器上的-python-3.11+>"
      }
    }
  }
}
```

`command` 由 MCP client 在 **agent 所在的本机**启动，所以 `command` 和 `PYTHONPATH` 填本地路径；
`XVERIF_MCP_SSH_*` 全部描述 EDA 机器，只在 `ssh` 连上之后才用到，填远端仓库路径和远端解释器。
两台机器只需都能访问同一份仓库（NAS 共享挂载是常见做法），**不需要共享 `$HOME`**：会话完全在
EDA 机器上，状态落在它自己的 `$HOME` 下。

`mcp_ssh` 只做转发：工具 schema 与调用结果原样透传，所有 xverif 语义仍由远端 server 决定，
每个 MCP 连接对应一个独立的远端进程。MCP client `env` 中的变量（例如 `VERDI_HOME` 和 license
设置）会转发给远端进程；凭据形状的变量永不转发，描述本机的变量（如 `HOME`、`SSH_AUTH_SOCK`）
也不转发。可用 `python -m mcp_ssh --check` 自检配置，它只打印变量名和远端工具数，不打印任何
取值。跨机器共享 `~/.xverif/xdebug` 只对 [`xdebug/README.md`](xdebug/README.md) 里的 cluster file
transport 有意义，那是另一套机制。完整配置项与排障顺序见 [`xverif_mcp/README.md`](xverif_mcp/README.md)。

## 环境要求

| 组件 | 要求 |
|---|---|
| GCC | **5.0+** |
| Python | 3.11+（`xverif-mcp` 及显式 `xcov` `urg`/pynpi 路径）；`xbit`/`xentry`/`xloc`/`xsva`/`xwaveform`/`xcov` 为 3.10+（`xloc` 已启用延迟注解，亦可在 Python 3.9 下正常导入） |
| Verdi | 基于 **V-2023.12-SP2** 与 **X-2025.06-SP1** 开发与测试；引擎以 `DT_RUNPATH` 链接，`tools/xdebug` 自动适配 `VERDI_HOME`/`NOVAS_HOME` 与 Qt5/SSL 运行库路径 |

> 使用较旧版本 Verdi 头文件编译并通过 `DT_RUNPATH` 与 `tools/xdebug` 启动时，单份 `xdebug` 二进制可在运行时通过切换 `VERDI_HOME` 兼容更新版本的 Verdi NPI 库（社区已验证 Verdi 2022–2025）：`tools/xdebug` 要求显式设置 `VERDI_HOME`，统一将 `NOVAS_HOME` 对齐到 `VERDI_HOME`，并在目录存在时将 `platform/linux64/lib/Qt5/lib` 与 `platform/linux64/lib/Qt5/lib/depends/ssl` 前置到 `LD_LIBRARY_PATH`。FSDB 文件本身仍受对应版本 Verdi reader 限制——高版本 Verdi/VCS 生成的 FSDB 不能保证被低版本 Verdi reader 打开，跨版本运行时应将 `VERDI_HOME` 设为与 FSDB 版本匹配或更新的 Verdi。如果使用其他 Verdi 版本遇到编译或运行时 NPI 兼容性问题，可让 AI agent 根据编译错误和 NPI 头文件进行兼容性修复。

> **编译环境的适用范围。** `xdebug` 和 `xcov` 需要链接外部商业 EDA 软件（Verdi
> NPI/FSDB、coverage runtime），并且依赖站点的 C++ 工具链、libstdc++ ABI、zlib 位置和
> license 配置。因此本项目不保证、也无法保证在所有环境下都能编译通过，也不承诺覆盖所有
> OS/编译器/Verdi 版本组合。由本地工具链或本项目未针对其开发的 Verdi 安装导致的编译、链接
> 失败不在本项目范围内，请自行在你们的环境里解决，例如改用 libstdc++ ABI 与已安装
> `libnpiL1.so` 匹配的编译器，或在本地适配 wrapper。反过来说，能证明是仓库自身缺陷、并且
> 能在文档化的受支持组合上复现的问题，仍然属于本项目范围。

对 `xdebug` 来说，仅满足 GCC 版本要求还不够：编译器的 libstdc++ dual ABI 必须与本地
`libnpiL1.so` 一致。`make -C xdebug` 会在构建 NPI engine 前，先编译并链接一个最小的
`npi_fsdb_sig_value_at(std::string&)` 探针；也可以用
`make -C xdebug npi-toolchain-check` 单独执行。该探针不会初始化 NPI，也不会占用 license。
若探针报告 L1 string symbol 未定义，应选择 C++ 标准库 ABI 与当前 Verdi library 匹配的
编译器，不能假定命令行设置 `_GLIBCXX_USE_CXX11_ABI` 一定能覆盖编译器的 `c++config.h`。

## 构建与测试

构建仍由 Makefile 负责；测试只有根级 catalog-driven pytest plugin 一个公开入口。首次使用可用 Miniconda 一键建立仓库本地 Python 环境；`requirements-test.txt` 是 pip 安装入口。普通 gate 只消费 `.xverif-test-cache/` 中已经发布的数据库，不会隐式运行 VCS/simv。

```bash
python3 tools/create_python_environment.py
conda activate ./.conda-xverif

# fast 已包含真实 NPI 集成套件，必须先进入带 license 的 host。
export XVERIF_TEST_EXECUTION_ENV=host
python3 tools/check_test_environment.py --gate fast
make -C xdebug
pytest --xverif-gate fast

python3 tools/check_test_environment.py --gate regression
pytest --xverif-gate regression -n auto
pytest --xverif-gate nightly -n auto
```

代码覆盖率：

```bash
# 两个 profile 都需要 host；full 跑 nightly gate。
make coverage-fast
make coverage-full
make coverage-check
```

显式准备或校验数据库 Fixture：

```bash
pytest --xverif-prepare all-generated
pytest --xverif-fixture-validation --xverif-all-fixtures
pytest --xverif-fixture-clean
pytest --xverif-results-clean
```

### 多版本 VCS/Verdi 工具链

工作环境存在多套 VCS/Verdi 版本时，可用 `make dist TOOLCHAIN_ID=<ver> XVERIF_DIST_DIR=<dir>` 或 `tools/build_toolchains.py` 将各版本 `xdebug`/`libexec/xdebug-engine`/`xcov` 隔离构建到统一目录 `<dist_root>/<ver>/`（支持按版本配置 `cxx`/`cxxflags`/`source_dir`/`patch` 与 `xcov` UCAPI 头文件校验），并通过 `XVERIF_TOOLCHAINS_CONFIG` 让 MCP 与 SDK-free CLI 自动探测 `daidir`/`.fsdb`/`.vf`/`.vdb` 版本并隔离环境启动；未配置该环境变量时 100% 保持原单版本行为。详见 [`xverif_mcp/README.md`](xverif_mcp/README.md) 与 `tools/xverif-toolchain-doctor`。

正式 gate、fixture prepare 和 fixture validation 默认每 30 秒打印一条 `[xverif-progress]` 心跳，展示累计
时长、完成数以及当前 test/fixture/phase；可用 `--xverif-progress-interval <seconds>` 调整。每次运行在
`.xverif-test-results/<run>/` 持续写入 `progress.jsonl`，结束时生成按耗时降序的 `timing.json`；gate 的
`report.json` 还记录 wall-clock 与 suite 聚合时长。终端汇总列出最慢 5 项，fixture 项同时标出最慢的
builder/probe phase。

依赖检查按 suite 隔离：focused suite 不会检查其它 suite 的 Vim/Neovim、NPI、VIP、VCS 或 LSF 依赖。普通 gate 只检查运行依赖和已发布 Fixture；VCS/VIP/XIF 构建依赖只在对应 prepare/validation 前检查。`xloc.nvim` 要求 `nvim` 在 `PATH` 中；本机安装在 `~/.local/bin` 时应确保 Conda 激活后仍保留该目录。

`fast` 是本地 host 门禁：包含真实 NPI 集成套件、C++ 单测和 CLI smoke，因此需要 `VERDI_HOME`、NPI license、已缓存 Fixture 和已构建的 xdebug；它不启动 VCS/simv。`regression`、`nightly`、fixture prepare/validation 涉及 NPI、MCP 进程或 VCS 时同样必须在沙箱外执行。`XVERIF_TEST_EXECUTION_ENV=host` 只记录执行证据，不会提升权限或切换环境。cache miss 对 required suite 是 ERROR，并给出精确 prepare 命令；不会自动 prepare、SKIP 或切换 backend。裸 `pytest` 是 usage error。完整合同见 [`doc/agents/xdebug/tests.md`](doc/agents/xdebug/tests.md) 和 [`doc/agents/code-coverage.md`](doc/agents/code-coverage.md)。

## 文档入口

- xdebug 用户文档：[`xdebug/README.md`](xdebug/README.md)
- xverif 能力路由 skill：[`skills/xverif/SKILL.md`](skills/xverif/SKILL.md)
- xverif 运维 skill：[`skills/xverif-admin/SKILL.md`](skills/xverif-admin/SKILL.md)
- x-npi agent skill：[`skills/x-npi/SKILL.md`](skills/x-npi/SKILL.md)，用于 AI 编写 Python `pynpi` 批量波形统计、APB/AXI/stream 离线分析和静态 driver/load 脚本；UCAPI/C++ probe 子技能见 [`skills/x-npi/ucapi/SKILL.md`](skills/x-npi/ucapi/SKILL.md)；实时 active-driver 因果追踪仍用 xdebug。
- xsimdebug 实时 VCS/Xcelium skill：[`skills/xsimdebug/SKILL.md`](skills/xsimdebug/SKILL.md)
- xdebug CLI reference：[`skills/xverif/references/xdebug/overview.md`](skills/xverif/references/xdebug/overview.md)
- xdebug JSON API 速查：[`skills/xverif/references/xdebug/json-api.md`](skills/xverif/references/xdebug/json-api.md)
- SDK-free loop wrapper：[`skills/xverif-admin/references/sdk-free-loop/overview.md`](skills/xverif-admin/references/sdk-free-loop/overview.md)
- MCP reference：[`skills/xverif-admin/references/mcp/overview.md`](skills/xverif-admin/references/mcp/overview.md)
- xbit 用户文档：[`xbit/README.md`](xbit/README.md)
- xbit agent reference：[`skills/xverif/references/xbit.md`](skills/xverif/references/xbit.md)
- xentry 用户文档：[`xentry/README.md`](xentry/README.md)
- xentry agent reference：[`skills/xverif/references/xentry.md`](skills/xverif/references/xentry.md)
- xloc 用户文档：[`xloc/README.md`](xloc/README.md)
- xloc agent reference：[`skills/xverif/references/xloc.md`](skills/xverif/references/xloc.md)
- xwiki 持续记忆 skill：[`skills/xwiki/SKILL.md`](skills/xwiki/SKILL.md)
- xsva 用户文档：[`xsva/README.md`](xsva/README.md)
- xsva agent reference：[`skills/xverif/references/xsva.md`](skills/xverif/references/xsva.md)
- xcov 用户文档：[`xcov/README.md`](xcov/README.md)
- xcov agent reference：[`skills/xverif/references/xcov.md`](skills/xverif/references/xcov.md)
- xverif-mcp 用户文档：[`xverif_mcp/README.md`](xverif_mcp/README.md)

## Star History

<a href="https://www.star-history.com/?repos=blank2077%2Fxverif&type=date&legend=bottom-right">
 <picture>
   <source media="(prefers-color-scheme: dark)" srcset="https://api.star-history.com/chart?repos=blank2077/xverif&type=timeline&theme=dark&legend=bottom-right" />
   <source media="(prefers-color-scheme: light)" srcset="https://api.star-history.com/chart?repos=blank2077/xverif&type=timeline&legend=bottom-right" />
   <img alt="Star History Chart" src="https://api.star-history.com/chart?repos=blank2077/xverif&type=timeline&legend=bottom-right" />
 </picture>
</a>
