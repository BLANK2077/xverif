# SDK-free xdebug/xcov Slurm

当没有可用 MCP 且必须经 Slurm 时，直接使用原生兼容入口：

```bash
tools/xdebug_slurm --json request.json
tools/xcov_slurm --json request.json
```

入口透明启动：

```text
salloc --job-name <name> --nodes 1 --ntasks 1 [--partition <p>] --time <分钟> -- \
       tools/xdebug --stdio-loop
```

与 LSF 入口不同，Slurm 入口不读取 `xverif_lsf.env.json`，也不做环境指纹校验；
`salloc` 默认继承调用方环境，计算节点必须能直接看到 Verdi/NPI/license/PATH/Python。

## 环境变量

- `XVERIF_SLURM_SALLOC`、`XVERIF_SLURM_SALLOC_ARGS`、`XVERIF_SLURM_SCANCEL`、`XVERIF_SLURM_SQUEUE`
- `XVERIF_SLURM_SESSION_PARTITION`，默认空
- `session.open` 同样支持 `args.salloc_args`（按会话覆盖 partition 与内存/CPU 标志，锁定可执行前缀）以及 xdebug 的四项 `args.*_cache_max_bytes`（上限 256 GiB，透传给该会话 `xdebug-engine`）
- `XVERIF_SLURM_SESSION_WALL_TIME_SEC`，默认 `7200`，提交为 `-t <分钟>`
- `XVERIF_SLURM_CLI_SOCKET`、`XVERIF_SLURM_CLI_LOG_DIR`
- `XVERIF_SLURM_CLI_STARTUP_TIMEOUT_SEC`
- `XVERIF_SLURM_CLI_REQUEST_TIMEOUT_SEC`
- `XVERIF_SLURM_CLI_CLOSE_TIMEOUT_SEC`
- `XVERIF_SLURM_CLI_SCANCEL_TIMEOUT_SEC`
- `XVERIF_SLURM_CLI_IDLE_TIMEOUT_SEC`，默认 5 秒
- `XVERIF_SLURM_CLI_FAKE_SLURM=0|1`，仅用于测试

`XVERIF_SLURM_SESSION_WALL_TIME_SEC` 是提交给 Slurm 的 runtime limit，不是客户端超时：
秒值向上取整到分钟，上限 31536000。客户端/manager 被 SIGKILL 后本地清理链无法执行，
只有它能让 Slurm 侧兜底回收 job。

布尔值只接受精确 `0|1`，timeout 只接受无首尾空白的有限正数。无效配置、Slurm 失败、
stdio-loop 失败或 cleanup 失败都不转 direct/MCP/其它 transport。

Slurm 没有 LSF 的 `-env all` 合同；环境继承失败属于站点配置问题，不通过
`xverif_slurm_env_capture` 猜测或补写。manager socket 默认位于
`~/.xverif/slurm-cli/`，与 LSF manager 完全隔离。
