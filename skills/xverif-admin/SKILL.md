---
name: xverif-admin
description: >
  用于 xverif 的安装配置、多版本 VCS/Verdi 工具链构建与路由、MCP direct/LSF/Slurm backend、
  ssh 远端 MCP（mcp_ssh）、SDK-free LSF/Slurm CLI、UDS/TCP/file transport、session tombstone/gc、
  timeout、环境变量、license 和 server 启动排障。普通波形、coverage、bit 或协议查询使用 xverif。
---

# xverif Admin

**异常时先尝试清理状态目录**：xdebug 状态位于 `~/.xverif/xdebug`，xcov 状态位于
`~/.xverif/xcov`；出现异常时，先停止仍存活的 xverif/xdebug/xcov 会话或进程，再尝试删除
`~/.xverif`（当前工作目录下如有 `.xverif` 也一并删除；旧版遗留的 `~/.xdebug` 可手工清理，
不会被自动迁移）后重试；清理会清除 session、日志和缓存。`mcp_ssh` 远端场景需在 EDA 机器上
清理。本 skill 只处理运行环境和托管生命周期，不承载 xdebug/xcov 业务语义。

## 路由

| 任务 | 读取 |
| --- | --- |
| MCP 工具定位与配置 | [MCP overview](references/mcp/overview.md) |
| 多版本 VCS/Verdi 工具链构建与路由 | [多版本工具链](references/toolchains.md) |
| ssh 远端 MCP（`mcp_ssh`）配置与排障 | [远端 ssh backend](references/mcp/overview.md) |
| stateful session 生命周期 | [stateful sessions](references/mcp/stateful-sessions.md) |
| MCP LSF backend | [MCP LSF](references/mcp/lsf.md) |
| MCP Slurm backend | [MCP Slurm](references/mcp/slurm.md) |
| MCP 排障 | [MCP troubleshooting](references/mcp/troubleshooting.md) |
| SDK-free LSF CLI | [SDK-free overview](references/sdk-free-loop/overview.md) |
| UDS JSONL | [UDS JSONL](references/sdk-free-loop/uds-jsonl.md) |
| SDK-free LSF | [SDK-free LSF](references/sdk-free-loop/lsf.md) |
| SDK-free Slurm | [SDK-free Slurm](references/sdk-free-loop/slurm.md) |
| xdebug transport | [transport](references/xdebug-transport.md) |
| engine/session 排障 | [xdebug troubleshooting](references/xdebug-troubleshooting.md) |
| xcov backend/runtime | [xcov backend](#xcov-backend) |

## xcov backend

- 默认 `XVERIF_XCOV_BACKEND=ucapi`：`tools/xcov` 执行 `xcov/bin/xcov`，需要先
  `make -C xcov`，并安装 Verdi UCAPI runtime/license；C++ 二进制不存在时直接报错，
  不自动切 Python。
- 显式 `XVERIF_XCOV_BACKEND=urg` 才走 Python/URG + pynpi；URG cache、URG LSF、
  `XVERIF_XCOV_URG_*` 只在该显式路径生效。
- `VERDI_HOME`/UCAPI runtime 是默认后端的运行依赖；`VCS_HOME` 的 URG 只属于显式 urg。
- 默认 ucapi 的 coverage 读取/exclusion 不启动 URG、不 import pynpi；不要按 URG
  cache/LSF 规则配置它。
- loaded EL 的外部 locator 回灌依赖 source EL 仍存在；session 内先持久化 CSV/EL 再关闭。

## 规则

- 常规验证查询回到 `xverif`。
- 不自动 retry、reopen 或切换 direct/LSF/Slurm、UDS/TCP/file。
- SESSION_LOST 先检查 terminal source、tombstone 和 doctor，再由用户决定 cleanup/reopen。
- NPI、真实 FSDB/VDB、LSF、license、MCP stdio-loop 和 transport 实机动作在沙箱外执行。
- 路由的唯一权威是 `skills/xverif/references/core/execution-model.md`；本 skill 只补充运维侧约束：
  已注入 MCP 时使用 MCP；MCP 为 `mcp_ssh` 远端注入时语义与 session 都在 EDA 机器；无 MCP 且
  必须 LSF 时使用 `xdebug_lsf` / `xcov_lsf`（固定 LSF，不提供 direct）；不需要 LSF 时使用原生工具。
- 远端 ssh 形态下，站点 `VERDI_HOME`/license 变量写在 MCP client 的 `env` 里并转发，`HOME`
  等本机身份变量不转发；session 状态在远端本机 `$HOME`，不需要共享 `$HOME`。
- 终端环境捕获、入口同目录配置、`-env all` 和远端环境指纹只属于 SDK-free
  LSF；不得把这些行为扩展到 MCP direct/LSF/Slurm、Slurm SDK-free CLI 或 `mcp_ssh`。
