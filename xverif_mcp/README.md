# xverif MCP

`xverif_mcp` 是 `tools/xverif-mcp` 的 Python 实现，基于 FastMCP SDK。它是 xverif 工具体系统一 MCP 入口：

- **xdebug**：stateful backend，通过 `tools/xdebug --stdio-loop` 提供设计/波形查询能力，支持 direct/LSF/Slurm 模式。
- **xcov**：stateful backend，通过 `tools/xcov --stdio-loop` 提供 VCS/Verdi coverage database 查询能力，支持 direct/LSF/Slurm 模式。
- **xbit / xentry / xloc**：stateless in-process adapter，调用各工具公开 Python contract。
- **xsva**：stateless CLI adapter，只调用 `tools/xsva` 公开 CLI；JSON 按公开合同校验，command-specific XOUT 领域文本原样传递，不导入 private serializer。

xdebug/xcov direct、LSF 和 Slurm 共用 stdio-loop session manager，只在 `Launcher` 层分离。每 session 独立进程，同 session 的 query 通过独立 request lane 串行，多 session 可并行；生命周期状态锁不跨越阻塞的 backend request。

阻塞 query 不会阻塞 recovery lane：`kill` 会先原子摘除 loop handle，再终止进程，并按 backend 能力通过独立 fixed native admin path 完成条件清理；旧 query 的迟到异常不能覆盖最终 lifecycle 状态。普通 `close` 若 request lane 正忙，会立即返回可重试的 `SESSION_BUSY` 并保留 session；`doctor` 不等待 busy lane，xdebug 改走 fixed native admin path，无法独立探测的 backend 则明确报告 health unknown。

MCP 层保持轻量：它只负责启动/终止 `tools/xdebug --stdio-loop` 或
`tools/xcov --stdio-loop` 进程、维护单一 canonical `session_id` 索引、转发 JSON request、
处理 direct/LSF transport cleanup。设计/波形 session 状态由 xdebug 管理；
coverage database session、VDB/NPI handle、scope/cache/query 状态由 xcov 管理。

## Architecture

```text
                         +------------------------------+
                         |          MCP clients         |
                         | Claude Code / IDE / agents   |
                         +---------------+--------------+
                                         |
                                         | MCP stdio
                                         v
                         +------------------------------+
                         |       xverif_mcp server      |
                         | FastMCP tools / schemas      |
                         | output file handling         |
                         +---------------+--------------+
                                         |
             +---------------------------+---------------------------+
             |                           |                           |
             v                           v                           v
+-------------------------+  +-------------------------+  +-------------------------+
| xdebug tool adapter     |  | xcov tool adapter       |  | stateless adapters      |
| debug session/query     |  | cov session/query       |  | xbit/xentry/xloc/xsva   |
+------------+------------+  +------------+------------+  +------------+------------+
             |                            |                           |
             | stateful stdio-loop        | stateful stdio-loop       | in-process
             v                            v                           v
+-------------------------+  +-------------------------+  +-------------------------+
| McpSessionManager       |  | McpSessionManager       |  | Python APIs / CLIs      |
| alias/default mapping   |  | alias/default mapping   |  | no persistent session   |
| request_lock per sess   |  | request_lock per sess   |  +-------------------------+
+------------+------------+  +------------+------------+
             |                            |
             | direct/LSF/Slurm launcher  | direct/LSF/Slurm launcher
             v                            v
+-------------------------+  +-------------------------+
| tools/xdebug            |  | tools/xcov              |
| --stdio-loop frontend   |  | --stdio-loop frontend   |
+------------+------------+  +------------+------------+
             |                            |
             v                            v
+-------------------------+  +-------------------------+
| xdebug unified engine   |  | xcov backend            |
| daidir / FSDB sessions  |  | VDB coverage sessions   |
+-------------------------+  +-------------------------+
```

## 环境要求

| 组件 | 要求 |
|---|---|
| GCC | **5.0+** |
| Python | **3.11+**（`pip install "mcp[cli]"`） |
| Verdi | 当前基于 **V-2023.12-SP2** 开发与测试 |
| NPI | 随 Verdi 版本不同可能存在 API 参数差异 |

> 如果使用其他 Verdi 版本遇到编译或运行时 NPI 兼容性问题，可让 AI agent 根据编译错误和 NPI 头文件（`$VERDI_HOME/share/NPI/inc`）进行兼容性修复。

## 入口

运行时可作为独立包安装；测试门禁基础设施 `xverif-testinfra` 不再携带 MCP
运行时代码：

```bash
pip install ./xverif_mcp
xverif-mcp
```

仓库内运行时仍需设置 `XVERIF_HOME=<xverif 仓库根目录>`，使 stateless adapter
及 `tools/xdebug`、`tools/xcov` 能定位同一份工具源码和可执行入口。

```bash
tools/xverif-mcp
tools/xverif-lsf-doctor
tools/xverif-slurm-doctor
tools/xverif-toolchain-doctor
tools/build_toolchains.py
tools/xdebug_lsf
tools/xcov_lsf
tools/xdebug_slurm
tools/xcov_slurm
tools/xverif_lsf_env_capture
```

`tools/xdebug_lsf` / `tools/xcov_lsf` 是不依赖 MCP SDK 的单文件入口，只用于
“没有 MCP 且必须经 LSF”的场景。它们分别接受与原生 xdebug/xcov 完全相同的
request envelope，透明托管内部 UDS manager 与 LSF stdio-loop；用户不启动
server/client、不指定 socket，也不传 `--stdio-loop`。没有 LSF 限制时直接使用
`tools/xdebug` / `tools/xcov`，无需 Python wrapper。

两个 SDK-free 入口会默认检查入口同目录的 `xverif_lsf.env.json`。可先在已经
配置好 EDA、license 和 LSF 的终端运行 `tools/xverif_lsf_env_capture` 生成该
文件；随后 wrapper 用配置覆盖继承环境，并仅在 SDK-free 提交中加入
`bsub -env all`。计算节点会在启动 native stdio-loop 前校验环境指纹，避免
登录节点配置未完整传到 LSF job。MCP direct/LSF backend 不读取这个文件，
不启用 `-env all` 或环境指纹合同。

`tools/xdebug_slurm` / `tools/xcov_slurm` 是 Slurm 侧的平行入口，只用于
“没有 MCP 且必须经 Slurm”的场景。它们透明启动
`salloc -- … tools/xdebug|xcov --stdio-loop`，不读取 `xverif_lsf.env.json`，
也不做环境指纹；环境由 Slurm 继承。`tools/xverif-slurm-doctor --fake` 可做本地自检。

## MCP 配置

### Claude Code

在项目根目录创建 `.mcp.json`（与 `.git/` 同级，**不是** `.claude/` 目录下）。

**direct 模式：**

```json
{
  "mcpServers": {
    "xverif": {
      "type": "stdio",
      "command": "<conda-env>/bin/python",
      "args": ["-m", "xverif_mcp.server"],
      "env": {
        "PYTHONPATH": "<xverif>/xverif_mcp/src:<xverif>",
        "XVERIF_HOME": "<xverif>",
        "XVERIF_MCP_BACKEND": "direct",
        "VERDI_HOME": "<verdi-install>",
        "LD_LIBRARY_PATH": "<verdi-install>/share/NPI/lib/LINUX64"
      }
    }
  }
}
```

**LSF 模式：**

```json
{
  "mcpServers": {
    "xverif": {
      "type": "stdio",
      "command": "<conda-env>/bin/python",
      "args": ["-m", "xverif_mcp.server"],
      "env": {
        "PYTHONPATH": "<xverif>/xverif_mcp/src:<xverif>",
        "XVERIF_HOME": "<xverif>",
        "XVERIF_MCP_BACKEND": "lsf",
        "XVERIF_LSF_SESSION_QUEUE": "interactive",
        "VERDI_HOME": "<verdi-install>",
        "LD_LIBRARY_PATH": "<verdi-install>/share/NPI/lib/LINUX64",
        "LSF_ENVDIR": "<lsf-install>/conf",
        "LSF_BINDIR": "<lsf-install>/bin",
        "LSF_LIBDIR": "<lsf-install>/lib",
        "LSF_SERVERDIR": "<lsf-install>/etc",
        "PATH": "<你的完整 PATH>",
        "SNPSLMD_LICENSE_FILE": "<synopsys-license>",
        "LM_LICENSE_FILE": "<cadence-license>",
        "MGLS_LICENSE_FILE": "<mentor-license>",
        "CDS_LIC_FILE": "<cadence-license>",
        "CDS_LIC_ONLY": "1",
        "DW_WAIT_LICENSE": "1"
      }
    }
  }
}
```

**Slurm 模式：**

```json
{
  "mcpServers": {
    "xverif": {
      "type": "stdio",
      "command": "<conda-env>/bin/python",
      "args": ["-m", "xverif_mcp.server"],
      "env": {
        "PYTHONPATH": "<xverif>/xverif_mcp/src:<xverif>",
        "XVERIF_HOME": "<xverif>",
        "XVERIF_MCP_BACKEND": "slurm",
        "XVERIF_SLURM_SESSION_PARTITION": "debug",
        "VERDI_HOME": "<verdi-install>",
        "LD_LIBRARY_PATH": "<verdi-install>/share/NPI/lib/LINUX64",
        "PATH": "<你的完整 PATH>",
        "SNPSLMD_LICENSE_FILE": "<synopsys-license>",
        "LM_LICENSE_FILE": "<cadence-license>",
        "MGLS_LICENSE_FILE": "<mentor-license>",
        "CDS_LIC_FILE": "<cadence-license>",
        "CDS_LIC_ONLY": "1",
        "DW_WAIT_LICENSE": "1"
      }
    }
  }
}
```

> **环境继承**：由 IDE 或客户端启动的 MCP server 不一定继承当前交互 shell 的配置。请在客户端的 MCP `env` 中显式配置站点必需变量；server 启动工具子进程时使用自己实际获得的环境。LSF 作业还受站点提交策略影响，`PATH` 必须能找到 `bsub`、`bkill`；Slurm 作业需要 `salloc`、`scancel`、`squeue`。MCP 不读取 SDK-free 的 `xverif_lsf.env.json`，Slurm 后端也不使用该配置。

如果 FSDB/daidir 较大、LSF 排队或 Verdi/NPI 初始化较慢，配置 MCP 时也建议在
`.mcp.json` 的 `env` 中显式提高 timeout。MCP 层主要看
`XVERIF_MCP_STARTUP_TIMEOUT_SEC`、`XVERIF_MCP_REQUEST_TIMEOUT_SEC`；
xdebug backend session 启动等待主要看 `XDEBUG_SESSION_START_TIMEOUT_SEC`，
session 空闲最长存活时间看 `XDEBUG_SESSION_IDLE_TIMEOUT_SEC`（默认 86400s）。
这些变量必须写进 MCP server 的 `env`，只在外层 shell 里 `export` 通常不会生效。

```jsonc
"env": {
  "XVERIF_MCP_STARTUP_TIMEOUT_SEC": "300",
  "XVERIF_MCP_REQUEST_TIMEOUT_SEC": "900",
  "XDEBUG_SESSION_START_TIMEOUT_SEC": "300",
  "XDEBUG_SESSION_IDLE_TIMEOUT_SEC": "86400"
}
```

替换说明：
- `<conda-env>`：安装了 `mcp[cli]` 的 Python 3.11 环境路径
- `<xverif>`：xverif 仓库根目录
- `<verdi-install>`：Synopsys Verdi 安装根目录
- `<lsf-install>`：LSF 安装根目录

`XVERIF_MCP_BACKEND` 可选值：
- `direct`：本机启动 `tools/xdebug --stdio-loop` 或 `tools/xcov --stdio-loop`
- `lsf`：通过 `bsub -I tools/<backend> --stdio-loop` 提交到 LSF
- `slurm`：通过 `salloc -- ... tools/<backend> --stdio-loop` 提交到 Slurm

每个 managed xdebug/xcov session 对应一个独立 stdio-loop 进程；LSF 模式下也对应一个
独立 interactive job。xcov native loop 本身只允许一个 live VDB session，多 VDB 并发由
manager 启动多个 loop/job 实现。

LSF queue/resource/bsub_args 的解析优先级固定为 session open 显式参数（含 `bsub_args` 中的 `-q`/`-R`）、`XVERIF_LSF_SESSION_QUEUE`/`XVERIF_LSF_SESSION_RESOURCE`/`XVERIF_LSF_BSUB_ARGS`、最后 queue 默认 `interactive`（resource 默认省略）。Slurm 侧对称支持 `XVERIF_SLURM_SALLOC_ARGS` 与 `session.open` 的 `salloc_args`（含 `-p`/`--partition`、`--mem`、`-c`/`--cpus-per-task`、`--exclusive` 等安全白名单提交参数）。显式传 `bsub_args`/`salloc_args` 会替换默认提交参数并锁定可执行前缀，禁止替换 `bsub`/`salloc` 可执行文件或修改 xverif 托管的 `-J`/`-W`/`-env`/`-t`/`-N`/`-n`/`--`，且仅允许在对应后端使用（不匹配后端直接返回 `INVALID_SCHEDULER_OPTION`）。`xverif_debug_session_open`（以及原生/SDK-free `session.open`）还支持按会话覆盖四项 xdebug 内部缓存上限（上限 256 GiB）：`npi_vc_cache_max_bytes`（默认 64 MiB，仅动作后 NPI VC 卸载水线，**不是**进程总内存上限）、`analysis_cache_max_bytes`（soft，默认 1 GiB）、`analysis_cache_hard_max_bytes`（hard，默认 2 GiB）和 `clock_edge_cache_max_bytes`（默认 64 MiB）；为后仿大波形申请大内存机器请使用 `bsub_args`/`resource`（LSF）或 `salloc_args`（Slurm）。session record 始终包含 `scheduler`，分别发布 `requested/effective/submitted` queue/resource（以及启用时的 `bsub_args`/`salloc_args`）、job name/id 和 `submitted|ready|startup_timeout|startup_rejected|closed|cleanup_partial` 状态；这些核心调度事实不要求 `verbose=true`。已识别的 bsub job submission 与 interactive scheduler framing 不会进入 backend JSONL 队列，未知非 JSON stdout 仍 fail-closed。queue/resource 的环境值和 open 显式值都必须是无首尾空白的非空字符串，禁止记录了 effective 值却在 argv 中静默省略 `-q/-R`。

### 通用参数

所有 MCP tool 始终公开以下可选参数：

| 参数 | 类型 | 默认 | 说明 |
|---|---|---|---|
| `xverif_output_path` | `str \| None` | `None` | 指定文件路径时，tool 响应会额外写入该文件；相对路径基于 MCP 进程工作目录，绝对路径直接使用；父目录必须已存在；拒绝符号链接路径，覆盖写通过同目录临时文件 + 原子 `replace` 完成 |
| `xverif_output_append` | `bool` | `False` | True 为追加写入，False（默认）为覆盖写入 |

示例：
```python
# 文件写入 MCP server 工作目录；也可显式使用绝对路径
xverif_cov_query(session_id="uart0", action="code_coverage.summary", args={"group_by": "metric"},
                 xverif_output_path="cov_summary.json")

# 追加模式
xverif_debug_query(session_id="case_a", action="value.at", args={...},
                   xverif_output_path="wave.log",
                   xverif_output_append=True)
```

写文件是该调用的一部分；写入失败返回 `OUTPUT_WRITE_FAILED`，调用方不得把它当作完整成功；序列化失败返回 `OUTPUT_SERIALIZATION_FAILED`。

### 批量执行：`xverif_batch`

`xverif_batch` 允许 AI 将多个 tool 请求写入 NDJSON 文件，一次提交批量串行执行，
结果写入另一个 NDJSON 文件。适合需要按序执行 session.open → query → session.close
的场景。

每一条非空 NDJSON 行必须是带 string `tool` 和 object `args` 的 JSON object。格式错误行不会执行 tool，会在结果中写入带 `line_number` 的失败记录，然后继续处理后续行。

batch 在执行任何 tool 前冻结完整输入，并检查输入字节数和非空请求数。输入与输出若通过同一路径、
symlink 或 hardlink 指向同一 filesystem object，会返回 `BATCH_INPUT_OUTPUT_SAME_FILE`。输出使用
create-new 合同：目标必须不存在，所有结果先写入同目录 staging，检查输出字节预算并 fsync 后再
no-clobber 发布；超预算、写入失败或并发冲突都不会覆盖旧文件或发布部分 NDJSON。

**注意嵌套 args**：`xverif_debug_query` / `xverif_cov_query` 自身有 `args` 参数，
在 batch 行中需要再嵌套一层：
```jsonl
{"tool":"xverif_debug_query","args":{"session_id":"case_a","action":"value.at","args":{"signal":"top.clk","time":"10ns"}}}
```

`xverif_debug_query.session_id` 按 canonical action resource contract 条件提供：design/waveform/combined/any variant 必须提供；`requires:none` variant 禁止提供并走原生 one-shot。`expr.normalize` 的 `expr` 分支无 session，`signal` 分支要求 design session。

resource-free one-shot 支持 `xout` 和 `json`；`envelope` 只用于 managed stdio-loop。默认 `output_format:"xout"` 原样保留 native 工具的 token-efficient 领域文本，MCP adapter 不反解析、不重编码，也不添加 `XOUT_BEGIN/XOUT_END`。只有稳定字段编程、schema 校验、结构化持久化、确定性机器比较或用户明确要求时才选 JSON。

`xverif_cov_query` 的限制与 artifact 配置放在 action 内层 `args.limits` / `args.output`；`output_format` 只选择 MCP 返回格式，不写入 native `xcov.v1` request。

**1. 生成批量请求文件（bash inline）：**

```bash
cat > <repo>/tmp/batch_requests.ndjson << 'EOF'
{"tool": "xverif_cov_session_open", "args": {"name": "uart0", "vdb": "/path/to/merged.vdb"}}
{"tool": "xverif_cov_query", "args": {"session_id": "uart0", "action": "code_coverage.summary", "args": {"group_by": "metric", "metrics": ["line"]}, "output_format": "json"}}
{"tool": "xverif_cov_query", "args": {"session_id": "uart0", "action": "code_coverage.summary", "args": {"group_by": "scope", "metrics": ["toggle"]}, "output_format": "json"}}
{"tool": "xverif_cov_session_close", "args": {"session_id": "uart0"}}
EOF
```

或 Python inline：

```python
import json
requests = [
    {"tool": "xverif_cov_session_open", "args": {"name": "uart0", "vdb": "/path/to/merged.vdb"}},
    {"tool": "xverif_cov_query", "args": {"session_id": "uart0", "action": "code_coverage.summary",
        "args": {"group_by": "metric", "metrics": ["line"]}, "output_format": "json"}},
    {"tool": "xverif_cov_session_close", "args": {"session_id": "uart0"}},
]
with open("<repo>/tmp/batch_requests.ndjson", "w") as f:
    for req in requests:
        f.write(json.dumps(req) + "\n")
```

**2. 提交执行：**

```
xverif_batch(batch_file="<repo>/tmp/batch_requests.ndjson", output_file="<repo>/tmp/batch_results.ndjson")
```

**3. 查看结果：**

```python
import json
with open("<repo>/tmp/batch_results.ndjson") as f:
    for line in f:
        r = json.loads(line)
        status = "OK" if r["ok"] else f"FAIL: {r['error']}"
        print(f"[{status}] {r['tool']} ({r['elapsed_ms']}ms)")
```

输出格式：每行 `{"tool": "...", "ok": true/false, "elapsed_ms": 123, "error": null}`。
格式错误行 `tool` 为 `null`，`error` 包含错误原因。

### 通用 MCP client

```json
{
  "mcpServers": {
    "xverif": {
      "command": "<conda-env>/bin/python",
      "args": ["-m", "xverif_mcp.server"],
      "env": {
        "PYTHONPATH": "<xverif>/xverif_mcp/src:<xverif>",
        "XVERIF_HOME": "<xverif>"
      }
    }
  }
}
```

Claude Code 启动时自动加载项目根目录下的 `.mcp.json`，无需额外配置。

### Antigravity CLI (`agy`)

Antigravity CLI 在本仓库内会自动发现根目录 `AGENTS.md` 与 `.agents/skills.json` 指向的 `skills/`；如需在任意项目全局使用，可执行 `make install-all-skill` 将 skill 安装到 `~/.gemini/config/skills`。

MCP server 保存在 `~/.gemini/config/mcp_config.json`，可通过 `agy mcp add` 注册（例如 direct 模式）：

```bash
agy mcp add \
  --env PYTHONPATH=<xverif>/xverif_mcp/src:<xverif> \
  --env XVERIF_HOME=<xverif> \
  --env XVERIF_MCP_BACKEND=direct \
  --env VERDI_HOME=<verdi-install> \
  --env LD_LIBRARY_PATH=<verdi-install>/share/NPI/lib/LINUX64 \
  xverif <conda-env>/bin/python -- -m xverif_mcp.server
```

或直接编辑 `~/.gemini/config/mcp_config.json`：

```json
{
  "mcpServers": {
    "xverif": {
      "command": "<conda-env>/bin/python",
      "args": ["-m", "xverif_mcp.server"],
      "env": {
        "PYTHONPATH": "<xverif>/xverif_mcp/src:<xverif>",
        "XVERIF_HOME": "<xverif>",
        "XVERIF_MCP_BACKEND": "direct",
        "VERDI_HOME": "<verdi-install>",
        "LD_LIBRARY_PATH": "<verdi-install>/share/NPI/lib/LINUX64"
      }
    }
  }
}
```

如需 LSF、Slurm 或 `mcp_ssh` 远端模式，将上方 `env`（及 `args`）按本节对应模式补充即可。

### 通过 ssh 连接远端 xverif MCP

当 EDA 机器与本机不是同一台时，用 `mcp_ssh` 把远端的 xverif MCP server 通过 ssh 暴露成本地
stdio MCP server。对 MCP client 来说它和本地 server 没有区别：

```json
{
  "mcpServers": {
    "xverif-remote": {
      "command": "<conda-env>/bin/python",
      "args": ["-m", "mcp_ssh"],
      "env": {
        "PYTHONPATH": "<xverif>/xverif_mcp/src",
        "XVERIF_MCP_SSH_HOST": "user@eda-host",
        "XVERIF_MCP_SSH_REMOTE_ROOT": "/shared/xverif",
        "XVERIF_MCP_SSH_REMOTE_PYTHON": "/shared/xverif/.conda-xverif/bin/python",
        "XVERIF_MCP_LOG_DIR": "/shared/xverif/.xverif/mcp"
      }
    }
  }
}
```

配置项（全部放在 MCP client 的 `env` 中）：

| 变量 | 说明 |
| --- | --- |
| `XVERIF_MCP_SSH_HOST` | 必填，`ssh` 的目标，例如 `user@eda-host` |
| `XVERIF_MCP_SSH_REMOTE_ROOT` | 必填，远端 xverif 仓库根目录（两机共享路径，见下） |
| `XVERIF_MCP_SSH_REMOTE_PYTHON` | 远端解释器，默认 `python3`，要求 Python >= 3.11 |
| `XVERIF_MCP_SSH_REMOTE_COMMAND` | 远端命令 JSON 数组，默认 `["-m", "xverif_mcp.server"]` |
| `XVERIF_MCP_SSH_PORT` | `ssh -p` 端口 |
| `XVERIF_MCP_SSH_IDENTITY` | `ssh -i` 私钥**路径**；本程序不读取、不复制、不写入任何密钥内容 |
| `XVERIF_MCP_SSH_OPTIONS` | 追加 ssh 选项，按 shell 分词，例如 `-o StrictHostKeyChecking=accept-new` |
| `XVERIF_MCP_SSH_SSH_BIN` | 覆盖 `ssh` 可执行文件，默认 `ssh` |
| `XVERIF_MCP_SSH_ENV_DENY` | 逗号分隔的额外变量名，禁止转发到远端 |

它只做转发，不解释 xverif 语义：`tools/list` 的 schema 与 `tools/call` 的
`content`/`isError`/`structuredContent` 都原样透传，工具的语义始终由远端 server 决定。因此
每个 MCP 连接对应一个独立的远端 server 进程，远端的 session 生命周期与直连时完全一致。

`env` 中除本程序自身配置之外的变量都会转发给远端进程；凭据形状的名字、描述本机的变量
（`HOME`、`USER`、`SSH_AUTH_SOCK`、本机 ssh/shell 簿记）、本机 Python/conda 与测试路径会被
自动排除。**不需要共享 `$HOME`**：会话完全在远端，状态落在远端自己的 `$HOME/.xverif/xdebug`；跨机器
共享 `~/.xverif/xdebug` 只对 `xdebug` 的 cluster file transport 有意义。远端 server 的日志目录由
转发的 `XVERIF_MCP_LOG_DIR` 决定，不设置时落在远端 `$HOME/.xverif/mcp`。

配置自检：

```bash
python -m mcp_ssh --check          # 只打印变量名和工具数，不打印任何取值
```

远端已启动后的环境核对（在远端、经同一条链路执行）：

```bash
python -m mcp_ssh.report <remote-root>   # 打印远端解释器、变量名与仓库位置
```

注意：xdebug/xcov 的 session 状态按远端 `$HOME` 归属，跨机器复用时两台机器的 `$HOME`
必须指向同一份共享存储；否则请在原机器上直连，或让远端每次重新 open session。

## 运行链路

```text
AI MCP client
  -> xverif-mcp FastMCP server
  -> XverifDebugAdapter (xdebug)
       -> McpSessionManager
       -> DirectLauncher:  tools/xdebug --stdio-loop  (direct)
       -> LsfLauncher:     bsub -I tools/xdebug --stdio-loop  (LSF)
       -> SlurmLauncher:   salloc -- ... tools/xdebug --stdio-loop  (Slurm)
  -> XverifCoverageAdapter (xcov)
       -> McpSessionManager
       -> DirectLauncher:  tools/xcov --stdio-loop  (direct)
       -> LsfLauncher:     bsub -I tools/xcov --stdio-loop  (LSF)
       -> SlurmLauncher:   salloc -- ... tools/xcov --stdio-loop  (Slurm)
  -> In-process adapters (xbit/xentry/xloc)
       -> import corresponding public Python APIs in the MCP server process
  -> Stateless CLI adapter (xsva)
       -> tools/xsva public JSON / command-specific XOUT
```

SDK-free LSF CLI 链路：

```text
tools/xdebug_lsf / tools/xcov_lsf + native request envelope
  -> transparent local Unix domain socket manager
  -> LoopWrapperService (internal)
       -> McpSessionManager (xdebug)
       -> LsfLauncher:    bsub -I -env all <environment verifier> tools/xdebug --stdio-loop
       -> McpSessionManager (xcov)
       -> LsfLauncher:    bsub -I -env all <environment verifier> tools/xcov --stdio-loop
```

示例：

```bash
tools/xdebug_lsf --json - <<'EOF'
{"api_version":"xdebug.v1","request_id":"1","action":"session.open","target":{"fsdb":"waves.fsdb"},"args":{"name":"s0"}}
EOF

tools/xdebug_lsf --json - <<'EOF'
{"api_version":"xdebug.v1","request_id":"2","action":"value.at","target":{"session_id":"s0"},"args":{"signal":"top.clk","time":"10ns"}}
EOF
```

环境配置生成与检查：

```bash
tools/xverif_lsf_env_capture --dry-run
tools/xverif_lsf_env_capture
chmod 600 tools/xverif_lsf.env.json
tools/xdebug_lsf --json request.json
```

默认生成不覆盖已有文件；确认更新时显式加 `--force`。站点自定义变量用重复的
`--include NAME` 加入。变量名包含 `TOKEN`、`PASSWORD`、`SECRET` 或 `COOKIE`
时默认排除。JSON 只允许 `schema_version` 和 string-valued `variables`，并拒绝
symlink、非当前用户 owner 和非 `0600` 文件。

## 多版本 VCS/Verdi 工具链路由

当工作环境存在多套 VCS/Verdi 版本时，可将各版本编译产物统一输出到 `<dist_root>/<version_key>/{xdebug,libexec/xdebug-engine,xcov}`，并通过 `XVERIF_TOOLCHAINS_CONFIG`（推荐指向 JSON 文件路径，也支持 inline JSON）为 MCP（direct/LSF/Slurm/`mcp_ssh`）和 SDK-free CLI 启用自动版本探测与按 session 隔离路由：

```json
{
  "schema_version": "xverif-toolchains.v1",
  "dist_root": "<xverif-dist-root>",
  "default": "X-2025.06-SP1",
  "toolchains": {
    "X-2025.06-SP1": {
      "env": {
        "VCS_HOME": "<vcs-x2025-install>",
        "VERDI_HOME": "<verdi-x2025-install>"
      }
    },
    "V-2023.12-SP2+W-2024.09-SP1": {
      "vcs_version": "V-2023.12-SP2",
      "verdi_version": "W-2024.09-SP1",
      "env": {
        "VCS_HOME": "<vcs-v2023-install>",
        "VERDI_HOME": "<verdi-w2024-install>"
      },
      "build": {
        "cxx": "<gcc-compat-bin>",
        "cxxflags": "-DXDEBUG_LEGACY_COMPAT=1"
      }
    }
  }
}
```

- 批量或单版本编译：`python tools/build_toolchains.py --config /path/to/toolchains.json`（支持 `--only <key>`、`build.source_dir`、`build.patch` 经路径安全校验后隔离打补丁构建，并自动执行 `xcov/tools/check_ucapi_abi.py` 编译期 `static_assert` 预检；注意 `build.patch` 仅用于 C++/Makefile 编译适配，若需改动运行时 `xdebug/specs`/`schemas/` 请使用持久化 `build.source_dir`）。
- 现场预检与探测：`tools/xverif-toolchain-doctor --config /path/to/toolchains.json --check-abi --probe /path/to/simv.daidir --probe /path/to/waves.fsdb`。
- 路由与隔离规则：同时提供 `daidir` 与 `fsdb` 时冲突以 `daidir` 为准、缺失维度由 `fsdb` 补全；仅 `fsdb`/`.vf` 时直接读 FSDB 前 32KB 未压缩头；`.vdb` 读 `.vdb_version`/`vcmArguments.xml`；优先精确匹配 `(vcs, verdi)` 对，不在配置内时给出 warning 并尝试按 `vcs_version` 匹配打开；配置 **2 个及以上** toolchain 时，无资源请求（`xverif_tools`、`*_list_actions`、`*_get_schema`、`requires:none` query、`xdebug_lsf -h`、`xverif-lsf-doctor`/`xverif-slurm-doctor`）需配置顶层 `"default"`，否则返回 `TOOLCHAIN_DEFAULT_REQUIRED`；SDK-free CLI 将 warning 写日志并输出到 `stderr`（不污染 `stdout` JSON/XOUT）。
- 调度器与 `mcp_ssh` 边界：MCP LSF 仅传递清洗后的 per-session `child_env`，不启用 `-env all` 或 `remote_env` 指纹（仅已加载 `xverif_lsf.env.json` 的 SDK-free LSF 启用该指纹合同，且 `XVERIF_TOOLCHAINS_CONFIG`/`XVERIF_DIST_DIR` 不会被冻结进 `xverif_lsf.env.json`）；`mcp_ssh` 模式下推荐将 `XVERIF_TOOLCHAINS_CONFIG` 设为远端 `0600` JSON 文件路径（inline JSON 禁止含敏感变量名且受 120 KiB 单 `argv` 上限约束）。关闭多版本请 `unset XVERIF_TOOLCHAINS_CONFIG`（空串 `""` 直接 fail-closed 报错）。

## 环境变量

| 变量 | 说明 |
| --- | --- |
| `XVERIF_HOME` | 仓库根目录 |
| `XVERIF_TOOLCHAINS_CONFIG` | 多版本 VCS/Verdi 工具链配置（JSON 文件路径或 inline JSON）；未设置时 100% 走单版本默认路径（关闭请 `unset`，空串 `""` 会 fail-closed 报错） |
| `XVERIF_DIST_DIR` | 覆盖多版本统一编译输出根目录（默认 `<XVERIF_HOME>/dist`） |
| `XVERIF_MCP_BACKEND` | 只接受 `direct`（默认）、`lsf` 或 `slurm` |
| `XVERIF_MCP_TIMEOUT_SEC` | one-shot 请求超时（默认 360s） |
| `XVERIF_MCP_STARTUP_TIMEOUT_SEC` | session open 超时（默认 180s） |
| `XVERIF_MCP_REQUEST_TIMEOUT_SEC` | query 请求超时（默认 360s） |
| `XVERIF_MCP_CLOSE_TIMEOUT_SEC` | session close 超时（默认 30s） |
| `XVERIF_MCP_BKILL_TIMEOUT_SEC` | bkill 超时（默认 30s） |
| `XDEBUG_SESSION_START_TIMEOUT_SEC` | xdebug 统一 engine daemon 启动等待超时（默认 300s） |
| `XDEBUG_SESSION_IDLE_TIMEOUT_SEC` | xdebug 统一 engine session 空闲超时（默认 86400s） |
| `XVERIF_MCP_LOG_DIR` | MCP structured log 根目录，默认 `~/.xverif/mcp` |
| `XVERIF_MCP_BATCH_MAX_INPUT_BYTES` | batch 输入 hard limit，严格正整数，默认 16777216（16 MiB） |
| `XVERIF_MCP_BATCH_MAX_REQUESTS` | batch 非空请求行 hard limit，严格正整数，默认 10000 |
| `XVERIF_MCP_BATCH_MAX_OUTPUT_BYTES` | batch 输出 hard limit，严格正整数，默认 67108864（64 MiB） |
| `XVERIF_LSF_BSUB` | 覆盖 `bsub` 命令（默认 `bsub`） |
| `XVERIF_LSF_BSUB_ARGS` | 默认 LSF 提交参数（支持 `-q`/`-R`/`-M`/`-n`/`-m`/`-P`/`-G`/`-app`/`-sla`/`-x` 等安全白名单标志）；可在 `session.open` 用 `bsub_args` 按会话覆盖 |
| `XVERIF_LSF_SESSION_QUEUE` | session job 的 LSF 队列（默认 `interactive`） |
| `XVERIF_LSF_SESSION_RESOURCE` | session job 的 LSF resource string（默认省略） |
| `XVERIF_LSF_SESSION_WALL_TIME_SEC` | session job 的 LSF `-W` runtime limit，单位秒（默认 7200，即 `-W 120`）；MCP 与 SDK-free LSF CLI 共用 |
| `XVERIF_LSF_BKILL` | 覆盖 `bkill` 命令 |
| `XVERIF_SLURM_SALLOC` | 覆盖 `salloc` 命令（默认 `salloc`） |
| `XVERIF_SLURM_SALLOC_ARGS` | 默认 Slurm 提交参数（支持 `-p`/`--partition`/`--mem`/`--mem-per-cpu`/`-c`/`--cpus-per-task`/`-C`/`-w`/`-A`/`--qos`/`--exclusive` 等安全白名单标志）；可在 `session.open` 用 `salloc_args` 按会话覆盖 |
| `XVERIF_SLURM_SESSION_PARTITION` | session job 的 Slurm partition（默认空，使用集群默认） |
| `XVERIF_SLURM_SESSION_WALL_TIME_SEC` | session job 的 Slurm `-t` runtime limit，单位秒（默认 7200，即 `-t 120`） |
| `XVERIF_SLURM_SCANCEL` / `XVERIF_SLURM_SQUEUE` | 覆盖 `scancel` / `squeue` 命令 |
| `XVERIF_XCOV_BIN` | 覆盖 xcov 可执行文件路径，默认 `tools/xcov` |
| `XVERIF_XCOV_PYTHON` | 覆盖 xcov 使用的 Python runtime |
| `XVERIF_XCOV_VERDI_HOME` | 覆盖 xcov 使用的 Verdi 安装路径 |
| `XVERIF_XCOV_LOG_DIR` | 覆盖 xcov 日志目录，默认 `~/.xverif/xcov` |
| `XVERIF_XCOV_LOG=0` | 关闭 xcov 日志 |
| `XVERIF_XCOV_BRANCH_MASK_HINT` | 默认 `1`，提供 branch bin 的 branch_mask 解释；`0/false/no/off` 关闭 |
| `XVERIF_XCOV_URG_BACKEND` | xcov 内层 URG backend，只接受 `direct|lsf`，默认 `direct` |
| `XVERIF_XCOV_URG_QUEUE` | 内层 `bsub -K` URG queue；backend=lsf 时必填，不继承 session queue |
| `XVERIF_XCOV_URG_RESOURCE` | 可选内层 URG resource string |
| `XVERIF_XCOV_URG_STARTUP_TIMEOUT_SEC` | 内层 URG job PEND→running 超时，默认 120s |
| `XVERIF_XCOV_URG_RUN_TIMEOUT_SEC` | 内层 URG running 超时，默认 600s |
| `XVERIF_XCOV_URG_WALL_TIME_SEC` | 内层 `bsub -K` URG job 的 LSF `-W` runtime limit，单位秒（默认 7200，即 `-W 120`） |
| `XVERIF_MCP_FAKE_LSF` | 仅 MCP namespace 的显式 fake LSF，严格布尔 `0|1` |
| `XVERIF_LSF_CLI_SOCKET` | SDK-free LSF CLI 内部 socket 路径；不提供公开 `--socket` 参数 |
| `XVERIF_LSF_CLI_LOG_DIR` | SDK-free LSF CLI structured log 根目录，默认 `~/.xverif/lsf-cli` |
| `XVERIF_LSF_CLI_STARTUP_TIMEOUT_SEC` | SDK-free LSF session open 超时 |
| `XVERIF_LSF_CLI_REQUEST_TIMEOUT_SEC` | SDK-free LSF query 请求超时 |
| `XVERIF_LSF_CLI_CLOSE_TIMEOUT_SEC` | SDK-free LSF session close 超时 |
| `XVERIF_LSF_CLI_BKILL_TIMEOUT_SEC` | SDK-free LSF bkill 超时 |
| `XVERIF_LSF_CLI_IDLE_TIMEOUT_SEC` | 内部 manager 无活动 session/request 后退出等待，默认 5 秒 |
| `XVERIF_LSF_CLI_FAKE_LSF` | 仅 SDK-free LSF CLI namespace 的显式 fake LSF，严格布尔 `0|1` |
| `XVERIF_LSF_CLI_CONFIG` | 覆盖 SDK-free 环境配置路径；默认入口同目录 `xverif_lsf.env.json` |
| `VERDI_HOME` | Verdi 安装目录 |
| `LD_LIBRARY_PATH` | 需包含 `<verdi-install>/share/NPI/lib/LINUX64` |

所有 timeout 变量只接受无首尾空白的有限正数；布尔或 timeout 配置非法时立即返回明确错误。MCP 与 SDK-free LSF CLI 的 fake LSF 开关互不别名，也不会在启动、请求或 cleanup 失败时自动切换 backend。

`XVERIF_LSF_SESSION_WALL_TIME_SEC` 与 `XVERIF_XCOV_URG_WALL_TIME_SEC` 同样只接受无首尾空白的有限正数秒，上限 31536000（一年），向上取整到 LSF `-W` 的分钟粒度（7200 → `-W 120`）。它们不是客户端超时，而是提交给 LSF 的 runtime limit：客户端（agent/MCP server/CLI）被 SIGKILL 后本地清理链无法执行，只有 `-W` 能让 LSF 侧兜底回收 job。`XVERIF_LSF_BSUB` 里自带 `-W` 时，MCP session 提交与 xcov 内层 URG 都会直接报错，不产生 argv 与 `scheduler` 记录的静默漂移。

当外层 xcov session 和内层 URG 都使用 LSF 时，外层始终是一个长期
`bsub -I tools/xcov --stdio-loop`（带 `-W <session wall time>`），每个 cold URG 则是独立
`bsub -K -W <urg wall time>`。两个 queue/resource/wall-time 命名空间必须分别配置；warm summary
cache hit 不提交内层 job。所有 coverage 输入、EL、
cache、report 与临时 hier 必须位于登录节点和计算节点共同可见的绝对路径。

xdebug/xcov stateful session 会写结构化 MCP 日志：

- server：`~/.xverif/mcp/owners/<owner>/logs/server.ndjson`
- session lifecycle：`~/.xverif/mcp/sessions/<alias>/owners/<owner>/session.ndjson`
- stdio-loop protocol：`~/.xverif/mcp/sessions/<alias>/owners/<owner>/stdio.ndjson`
- LSF launcher / job / cleanup：`~/.xverif/mcp/sessions/<alias>/owners/<owner>/lsf.ndjson`

当 open/query 返回 `SESSION_LOST`、ready timeout、stdout pollution、fake/real LSF
启动失败或 cleanup 失败时，优先读这些日志；事件会包含 alias、backend、launcher、
pid、job_id/job_name、request_id、stderr_tail 和 cleanup 结果。
`owner` 是 fork-safe 的 `pid-start_nonce`，每个 runtime 进程实例只写自己的 shard。

SDK-free LSF CLI 会写结构化日志：

- manager：`~/.xverif/lsf-cli/owners/<owner>/logs/server.ndjson`
- UDS protocol：`~/.xverif/lsf-cli/owners/<owner>/logs/uds.ndjson`
- session lifecycle：`~/.xverif/lsf-cli/sessions/<alias>/owners/<owner>/session.ndjson`
- stdio-loop protocol：`~/.xverif/lsf-cli/sessions/<alias>/owners/<owner>/stdio.ndjson`
- LSF launcher / job / cleanup：`~/.xverif/lsf-cli/sessions/<alias>/owners/<owner>/lsf.ndjson`

配置日志只记录配置路径证据、变量名和整体指纹，不记录变量值。远端环境不一致
返回 `LSF_ENV_MISMATCH`；配置改变但旧 manager 仍有 live/unresolved session
返回 `CONFIG_MISMATCH`，不会杀掉旧 session 或切换 backend。

xdebug session 工具使用明确前缀：

```text
xverif_debug_session_open
xverif_debug_session_list
xverif_debug_session_doctor
xverif_debug_session_close
xverif_debug_session_gc
```

xcov session 工具使用 coverage 前缀：

```text
xverif_cov_session_open
xverif_cov_session_list
xverif_cov_session_doctor
xverif_cov_session_close
xverif_cov_session_kill
xverif_cov_session_gc
xverif_cov_query
```

两组生命周期工具遵循相同 managed contract：open 使用 `name` 请求 canonical `session_id`，且 backend 返回值必须与 `name` 完全一致；query/doctor/close/kill 只接受精确 `session_id`，不接受 `session` 或 `name`，kill 不接受 `all`。list 支持 `include_tombstones`/`verbose`，doctor 只读且不会 reopen。compact record 返回 session_id/ownership/backend/launcher/state、资源 basename/hash 和结构化 scheduler truth；verbose 再展开 PID、兼容 job 字段、完整路径和 cleanup 诊断。

xdebug detached backend 可能比 stdio-loop 活得更久，dead loop 只由固定 native admin path 精确 doctor/kill；xcov backend 由 loop 进程拥有，kill 只终止 loop/process/LSF job，并明确返回 native kill `not_supported`。任一 cleanup 阶段失败时返回 `SESSION_CLEANUP_PARTIAL_FAILURE`、`error_layer=session_manager` 并保留 unresolved tombstone。debug/cov query 均拒绝 native lifecycle action，不会 fallback 到其它 transport 或 backend。

session 自行退出（引擎崩溃、LSF `-W` 到期、stdin EOF）后：`refresh_state()` 把 `state` 从 `alive`
降级为 `dead`（证据含 `loop_returncode`/`job_id`/`wall_time_minutes`）；`kill` 只在这种"自有 loop
已退出"证据成立时，向 native `session.close mode=force` 附加 `retire_unreachable=true`——native 仅在
引擎完全不可达时退役该 generation（响应 `summary.retired_unreachable=true`，`cleanup.native_kill
="retired_unreachable"`、`cleanup.engine_confirmation="unreachable"`，**不声称引擎进程已停止**）。
退役后 session 进入 `closed`：`closed` tombstone 不再阻止同名 `session_open`；`cleanup_partial` /
`orphan_suspected` 仍返回 `SESSION_TOMBSTONE_EXISTS`（带 `next_actions` 指向
`xverif_debug_session_close(mode="force")`），`gc` 会对 loop
已确认退出的 unresolved 记录重试一次回收并在 summary 发布 `retired_count`。graceful close 遇到
loop 已退出不静默升级，返回 `SESSION_LOST` + `next_actions`。

`xverif_debug_session_open` 与 `xverif_cov_session_open` 都接受可选 `run_manifest`。
它们会在启动后端前严格校验已发布的资源清单：xdebug 使用
`xdebug.run-manifest.v1`（FSDB/daidir），xcov 使用 `xcov.run-manifest.v2`（VDB）。xcov v2
要求 `sha256-entry-tree-v2` 无歧义目录摘要、资源类型、regular-file 总字节数以及
file/directory/symlink 计数；不接受旧 v1 清单。
清单内资源路径相对 manifest 文件，且必须匹配路径、`size_bytes` 与 SHA-256；失败返回
`RESOURCE_PROVENANCE_MISMATCH`，不会自动重试、重开或切换后端。

xcov exclusion reason 只由 CSV sidecar 持久化。reason revision 尚未经
`exclude.csv.export/compile/apply` 成功持久化时，普通 cov session close 返回
`UNPERSISTED_EXCLUSION_REASON`，manager 保留原 stdio-loop 和 session；调用方应先导出 CSV，
或明确使用 `confirm_discard_reasons=true` 强制关闭。该确认值会原样传入 native
`session.close`，响应同时报告是否丢弃及丢弃计数。

## 工具与输出行为

common/debug/cov/bit/entry/loc/sva 全部注册；session 生命周期、配置/list/cursor、
coverage exclusion 和 batch 均可调用。工具目录的 group/mutation/artifact_write 是
描述性元数据，不是权限开关。工具帮助的 policy 只包含 batch_limits。MCP 层 JSON
输出统一使用紧凑单行序列化，session 生命周期响应与 `xverif_debug_list_actions` 均采用
精简扁平合同（省略 `meta`/`tool`/空 `warnings` 与重复 `modes`），`xcov --stdio-loop`
使用单路负载 IPC（不重复传 `xout` 与 `json`）。

MCP 自身的 batch 输出和通用响应文件相对 server 工作目录解析，不限制输出根目录。
batch 保留输入冻结、三项上限、同 inode 检查及原子 no-clobber 发布；通用响应文件
按 xverif_output_append 选择追加或覆盖。
xdebug/xcov action 的输出参数原样传递给 native backend：MCP 不改写路径，也不注入
allow_absolute_path。xcov 相对路径使用其原生导出目录；绝对路径必须显式允许并符合
XVERIF_XCOV_EXPORT_ROOTS，详见 [xcov README](../xcov/README.md)。

### 配置迁移

以下旧变量已停止读取，旧值（包括 0 或非法值）不会限制工具或阻止启动，请从部署配置删除：

- XVERIF_MCP_ENABLE_COMMON、XVERIF_MCP_ENABLE_DEBUG、XVERIF_MCP_ENABLE_COV、
  XVERIF_MCP_ENABLE_BIT、XVERIF_MCP_ENABLE_ENTRY、XVERIF_MCP_ENABLE_LOC、
  XVERIF_MCP_ENABLE_SVA。
- XVERIF_MCP_ENABLE_MUTATION、XVERIF_MCP_ENABLE_ARTIFACT_WRITE、XVERIF_MCP_ARTIFACT_ROOT。
- 无实际消费者的 XVERIF_LSF_CLI_TIMEOUT_SEC、XVERIF_LOOP_TIMEOUT_SEC；
  SDK-free 使用已有的 STARTUP/REQUEST/CLOSE/BKILL/IDLE 阶段超时。

旧 artifact root 下的相对输出不会继续映射到旧根目录。需要保持原输出位置时，显式提供
绝对路径；下游 coverage 导出同时遵守 native 的绝对路径许可合同。

### 配置归属与读取时机

XVERIF_MCP_* 属于 MCP；XVERIF_LSF_SESSION_* 和 BSUB/BKILL 是共享调度配置；
XVERIF_LSF_CLI_* 属于 SDK-free CLI，XVERIF_LOOP_* 属于内部 wrapper。
XVERIF_LSF_ENV_* 指纹和 CLI ENTRY_DIR/LOADED_CONFIG_PATH/CONFIG_FINGERPRINT
是 SDK-free 内部元数据；FAKE_BSUB_*、XVERIF_TEST_TMPDIR 用于测试。
XDEBUG_*、XVERIF_XCOV_* 由对应下游工具处理；PATH/PYTHON/PYTHONPATH、
VERDI_HOME/VCS_HOME、动态库和 license 变量属于启动环境。

MCP 的 session runtime 和 batch 上限在 server 初始化时形成快照；
XVERIF_MCP_TIMEOUT_SEC 在构造 one-shot runner 时读取，默认 360 秒。
下游 xcov 的部分日志、缓存和输出选项按操作读取，不能把所有环境变量都视为启动快照。
修改客户端部署环境后，需要重启 MCP server 才能让新环境进入该进程。

`xverif_tools` 是无参数的 xdebug action discovery 入口。它请求 native
`actions` 的 `args.output.view="guide"` 并原样返回 `data.guide`；每行只包含 action
名和精简英文 purpose，不含 status/`use_when`。native runtime 对完整 guide 执行
10,000 UTF-8 字节硬门禁，超限明确失败，不截断。选择 action 后再调用
`xverif_debug_get_schema(action)` 获取精确参数和使用指导，不要按 category/keyword
反复筛选。原生 CLI 与 SDK-free `xdebug_lsf` 可提交同一 `actions` envelope 获得该 guide。

## 测试

```bash
pytest --xverif-gate fast --xverif-suite xverif_mcp.unit
pytest --xverif-gate regression --xverif-suite xverif_mcp.process
pytest --xverif-gate regression --xverif-suite xverif_mcp.action_smoke
PYTHON=python3 XVERIF_MCP_FAKE_LSF=1 tools/xverif-lsf-doctor --fake
```

MCP stdio/UDS、NPI 和 fake/real LSF 测试必须在沙箱外运行。real LSF 由 nightly catalog optional capability 控制，不会切换到 fake backend。
