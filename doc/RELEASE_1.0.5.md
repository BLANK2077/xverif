# xverif 1.0.5

发布日期：2026-12-06

## 主题

新增与 LSF 平行的 Slurm 调度后端。

## 运行时

- `XVERIF_MCP_BACKEND=slurm`：MCP managed session 通过
  `salloc --job-name … --nodes 1 --ntasks 1 [--partition …] --time … -- <stdio-loop>`
  提交，使用 `scancel` 回收并用 `squeue` 核验。
- 新增 `SlurmLauncher` 与调度器无关的 `SchedulerCodec`；LSF 路径的 argv、
  `lsf.ndjson`、`bkill` 事件、`cleanup.lsf_job` 保持兼容。
- 新增 Slurm 清理阶段 `cleanup.scheduler_job`；`lsf_job` 在 LSF 下继续发布并标记
  deprecated。
- `queue` 参数在 Slurm 下表示 partition；`resource` 为 LSF-only，Slurm 显式请求
  会在提交前返回 `INVALID_SCHEDULER_OPTION`。
- 新增 `XVERIF_SLURM_SALLOC`、`XVERIF_SLURM_SCANCEL`、`XVERIF_SLURM_SQUEUE`、
  `XVERIF_SLURM_SESSION_PARTITION`、`XVERIF_SLURM_SESSION_WALL_TIME_SEC`、
  `XVERIF_MCP_SCANCEL_TIMEOUT_SEC` 及对应 `XVERIF_LOOP_*` / fake 开关。
- Slurm 不引入环境 JSON/指纹；`salloc` 默认继承环境，`LSF_ENV_MISMATCH` 仍为 LSF-only。

## 入口

- 新增 `tools/xdebug_slurm`、`tools/xcov_slurm`、`tools/xverif-slurm-doctor`，以及
  wheel entry `xdebug_slurm` / `xcov_slurm`。
- 新增 `xverif_mcp.sdk_free_slurm_real_data` fake-Slurm 系统套件与
  `xverif_mcp.real_slurm_jobid` optional 真实冒烟套件。

## xcov

- `XVERIF_XCOV_URG_BACKEND=slurm`：URG 通过 `salloc` 提交；超时/取消执行
  `scancel` + 进程组终止 + `squeue` 核验。
- `XVERIF_XCOV_URG_QUEUE` 在 Slurm 下表示 partition，可空；`XVERIF_XCOV_URG_RESOURCE`
  在 Slurm 下显式报配置错误。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、
  `xloc`、`mcp_ssh` 统一升级到 `1.0.5`。

## 验证

- 干净 release 工作树（`b3f4d4f4` + 本测试修复）：
  `XVERIF_TEST_EXECUTION_ENV=host pytest --xverif-gate regression -n auto`
  → **1751 passed, 0 failed, 0 skipped**。
- `pytest --xverif-gate fast`：734 passed；唯一失败为工作树中未跟踪文档触发的既有本地路径检查。
- `xverif_mcp.process`：238 passed；`xcov.unit`：183 passed。
- `xverif_mcp.sdk_free_lsf_real_data`、`xverif_mcp.sdk_free_slurm_real_data`：通过。
- 真实 Slurm 26.05.6 单节点：`xdebug_slurm` 的 `actions`、
  `session.open → value.at → session.close` 通过，`squeue` 清空且
  `slurm.ndjson` 记录 `confirmed_gone`。
