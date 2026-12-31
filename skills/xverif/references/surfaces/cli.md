# CLI Surface

- xdebug 使用 `tools/xdebug --json -` 和完整 `xdebug.v1` envelope。
- xcov 使用 `tools/xcov --json -` 和完整 `xcov.v1` envelope。
- session 选择位于原生 `target.session_id`；不要使用 MCP query 的顶层 `session_id` 参数壳。
- AI、MCP 和交互查询默认使用 token-efficient XOUT；稳定字段编程、schema 校验、
  结构化持久化、读取未投影嵌套字段或用户明确要求时使用 JSON。
- XOUT 是 action-specific 领域文本，不是 JSON 的可逆编码；不解析其缩进或表格，
  不添加 `XOUT_BEGIN/XOUT_END`。
- 精确 target、args、limits 和 output 字段查询 action-specific schema。
- 进入具体 xdebug action 前可用同一 native envelope 获取完整精简 guide：
  `{"api_version":"xdebug.v1","action":"actions","args":{"output":{"view":"guide"}}}`。
  guide 不含 status/`use_when`，完整文本受 10,000 UTF-8 字节硬门禁约束。
- xdebug 四项内部缓存预算均支持环境变量或 `session.open` 同名 `args.*` 按会话覆盖（上限统一
  256 GiB = `274877906944` 字节，仅影响该新启动的 `xdebug-engine` 子进程）：
  - `XDEBUG_NPI_VC_CACHE_MAX_BYTES` / `args.npi_vc_cache_max_bytes`：默认 64 MiB（`0` 每次波形
    action 后立即卸载 NPI VC）。**仅为动作后 VC 卸载水线，不是进程总 RSS 上限**；打开大波形或
    申请大内存节点请用 LSF `bsub_args`/`resource` 或 Slurm `salloc_args`。
  - `XDEBUG_ANALYSIS_CACHE_MAX_BYTES` / `args.analysis_cache_max_bytes`：protocol `AnalysisRepository`
    soft LRU 预算，默认 1 GiB（`0` 关闭主动 soft LRU，且必须 `<= hard`）。
  - `XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES` / `args.analysis_cache_hard_max_bytes`：protocol
    `AnalysisRepository` hard limit，默认 2 GiB（必须 `>= 1` 且 `>= soft`）；后仿/大窗口协议分析
    触发 `ANALYSIS_MEMORY_LIMIT_EXCEEDED` 时按需提高。
  - `XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES` / `args.clock_edge_cache_max_bytes`：会话级 `ClockEdgeCache`
    LRU 预算，默认 64 MiB（`0` 关闭缓存并回落流式扫描）。
  以上四项均在 `SessionManager` 与 engine 启动时严格解析；非法值、超 256 GiB、hard=0 或
  soft>hard 会直接启动失败，不会回退默认值。SDK-free `xdebug_lsf` / `xdebug_slurm` 还在
  `session.open` 支持 `args.bsub_args` / `args.salloc_args` 覆盖默认队列与机器资源参数。

## 运行前提：解释器

python-based wrapper 需要 **Python >= 3.11**；用旧解释器会直接失败而不是降级：

- `tools/xbit`、`tools/xentry`、`tools/xloc`、`tools/xsva`、`tools/xwaveform`、
  `tools/xverif-mcp` 默认取 `PATH` 上的 `python3`，可用 `PYTHON=<path>` 覆盖。
- `tools/xcov` 默认回落到 `${XVERIF_HOME}/.conda-xverif/bin/python`，同样可用 `PYTHON` 或
  `XVERIF_XCOV_PYTHON` 覆盖——与其它 wrapper 的默认值不同，别假设两者一致。
- `tools/xdebug` 是编译产物，不依赖 Python 解释器；它的 NPI engine 构建要求见
  `xdebug/README.md`。

若未激活仓库 conda 环境（`conda activate ./.conda-xverif`）而 `PATH` 上的 `python3` 是
3.6/3.7，症状是 `SyntaxError: future feature annotations is not defined`。此时应激活环境或
显式传 `PYTHON`，不要改脚本、也不要因此判定工具损坏。
