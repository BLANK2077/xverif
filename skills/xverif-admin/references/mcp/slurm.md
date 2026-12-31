# MCP Slurm backend

MCP 使用 Slurm 时设置：

```bash
XVERIF_MCP_BACKEND=slurm
```

链路：

```text
MCP client -> xverif-mcp -> SlurmLauncher -> salloc -- xdebug --stdio-loop
```

xcov 同理启动 `tools/xcov --stdio-loop`。每个 managed session 启动一个独立 stdio-loop，
Slurm 模式下对应一个独立 `salloc` job；xcov native loop 只允许一个 live VDB session，
多 session 由 manager 启动多个 loop。

## 环境变量

- `XVERIF_MCP_BACKEND=slurm`（只接受 `direct|lsf|slurm`）
- `XVERIF_SLURM_SALLOC`，默认 `salloc`
- `XVERIF_SLURM_SALLOC_ARGS`：默认 Slurm 提交参数（如 `--partition=bigmem --mem=256G -c 8`）；可由 `session.open` 的 `salloc_args` 按会话覆盖
- `XVERIF_SLURM_SCANCEL`，默认 `scancel`
- `XVERIF_SLURM_SQUEUE`，默认 `squeue`（清理核验）
- `XVERIF_SLURM_SESSION_PARTITION`，默认空（使用集群默认 partition）
- `XVERIF_SLURM_SESSION_WALL_TIME_SEC`，默认 `7200`，提交为 `-t <分钟>`
- `XVERIF_MCP_STARTUP_TIMEOUT_SEC`
- `XVERIF_MCP_REQUEST_TIMEOUT_SEC`
- `XVERIF_MCP_SCANCEL_TIMEOUT_SEC`，默认 30s
- `XVERIF_MCP_FAKE_SLURM=0|1`：只属于 MCP namespace 的显式 fake Slurm

启用 fake Slurm 后，runtime 成对使用 `xverif_loop.slurm.fake_salloc`、
`fake_scancel`、`fake_squeue`。显式设置 `XVERIF_SLURM_*` 命令时以对应设置为准。

## 参数语义

- `queue` 在 Slurm 下表示 **partition**，对应 `salloc --partition`。
- `salloc_args` 为 Slurm 侧与 LSF `bsub_args` 对称的按会话提交参数覆盖入口：显式传入时会替换默认
  提交参数（包括 `XVERIF_SLURM_SALLOC` 的默认标志与整个 `XVERIF_SLURM_SALLOC_ARGS`）但锁定可执行前缀；
  支持安全白名单标志（`-p`/`--partition`、`--mem`、`--mem-per-cpu`、`-c`/`--cpus-per-task`、
  `-C`/`--constraint`、`-w`/`--nodelist`、`-x`/`--exclude`、`-A`/`--account`、`--qos`、`--reservation`、
  `--gres`、`--tmp`、`--nice`/`--nice=<整数>`（禁止空格分隔）、`--licenses`、`--wckey`、`--exclusive`、`--contiguous`，兼容
  `--flag=val` 与 `--flag val`），拒绝位置命令、`-J/-t/-N/-n/--` 及 IO/环境/prolog 标志；与同次
  调用的 `queue` 冲突时返回 `INVALID_SCHEDULER_OPTION`。
- `resource` 与 `bsub_args` 只属于 LSF；Slurm 下显式传入会在提交前返回 `INVALID_SCHEDULER_OPTION`，
  不静默忽略。
- 未指定 partition 时不传 `--partition`，使用集群默认；session record 的
  `scheduler.requested/effective/submitted` 发布实际 queue（及启用时的 `salloc_args`）/job name/job id。

## 清理与核验

关闭/失败清理顺序固定为：进程组 SIGTERM→SIGKILL → `scancel <id>`
（无 id 时 `scancel --name=<job_name>`）→ `squeue -h -j <id> -o %i` 有界核验。
`scancel` 对不存在 job 也可能返回 0，因此不能只靠退出码；核验仍发现 id 时
`ok=false`、`scheduler.status=still_present`，`squeue` 不可用时发布
`verified_gone=null`，不谎报已确认清除。

`XVERIF_SLURM_SESSION_WALL_TIME_SEC` 是提交给 Slurm 的 runtime limit，不是客户端
超时：秒值向上取整到分钟（7200 → `-t 120`），上限 31536000。调停者被 SIGKILL 后
只有它能让 Slurm 侧回收 job；`XVERIF_SLURM_SALLOC` 自带 `-t/-p/-J/-N/-n/--` 时直接报错。

Slurm 继承登录节点环境（`salloc` 默认行为），因此 **不读取** SDK-free LSF 的
`xverif_lsf.env.json`，也不启用 `LSF_ENV_MISMATCH` 指纹校验。计算节点仍必须能看到
Verdi、NPI、license、PATH 和 Python 环境。

如果必须 Slurm 但不能使用 MCP SDK，或要脚本化驱动 session，改用
[../sdk-free-loop/slurm.md](../sdk-free-loop/slurm.md)。
