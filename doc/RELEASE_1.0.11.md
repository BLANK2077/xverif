# xverif 1.0.11

发布日期：2026-12-27

## 主题

全仓库两轮深度代码审查与系统性加固：覆盖 `xdebug`、`xcov`、`xverif_mcp`/`xverif_loop`/
`mcp_ssh`、`xbit`、`xentry`、`xsva`、`xloc`、`xwaveform`、`testinfra` 与 `skills`
共 11 个模块，集中解决进程/信号/传输安全、内存与句柄生命周期、协议与波形分析正确性、
4-state 语义计算、Schema 合同同步以及测试与文档一致性问题；同步纳入 Antigravity CLI
(`agy`) skill 发现与安装适配。

## 主要变更

### xdebug 核心引擎、安全与传输

- **进程与信号安全**：禁止 TCP 会话认证令牌通过命令行参数传递，改由环境变量传入并在启动后
  清零与 `unsetenv`；移除 `SIGTERM`/`SIGINT` 处理器中的非异步安全清理操作，改为 `sig_atomic_t`
  标志位驱动正常收口；主入口与引擎忽略 `SIGPIPE`；子进程关闭继承 fd 优先使用 `close_range`。
- **服务与传输加固**：引擎 accept 循环改用 `poll` 避免 `FD_SET` 越界，请求读写设 30s 超时；
  TCP 鉴权前置至重 JSON 解析之前并采用常量时间比较，未鉴权连接不再刷新 idle 计时；UDS 校验
  `sun_path` 长度、使用 `umask` 原子创建 `0600` socket，长临时目录下回退至系统临时目录
  （POSIX `P_tmpdir`）内的用户私有 `0700` 子目录；补齐 `EINTR` 重试、`MSG_NOSIGNAL` 与
  `POLLHUP` 分类；file transport 保护 JSON 类型读取并以原子单调序号避免临时文件名碰撞。
- **崩溃防护与日志/子进程**：安全提取非字符串 `action` 并兜底捕获请求异常，防止畸形输入触发
  `SIGABRT`；修复 `collect_log_files` 的 `.ndjson` 后缀长度错误导致 `xdebug log` 无法匹配
  日志的问题，补齐 `auth_token`/`transport_auth_token` 脱敏并清理 `log bundle --redact`
  临时目录；`EngineAdapter::invoke` 优先解析 stdout 合法 JSON 错误；`Dispatcher::handle_batch`
  安全校验子项 `limits.timeout_ms` 并限制嵌套深度；`stdio-loop` 改为有界行读取；
  `process_runner` 在 `POLLERR`/`POLLHUP` 不再写已关闭 stdin，且超时覆盖孙进程排空阶段；
  `parse_user_logic_literal` 支持八进制、限制位宽上限并按 IEEE 1800 左扩展 4-state MSB。

### xdebug 波形采样、协议重建、流分析与 Schema

- **采样与窗口分析**：修复 `ClockSampleScanner` 重复信号路径覆盖 `value_pos` 导致初值冻结，
  `value_reader` 完整上报所有槽位；修复 `window.verify` 混用 `eventually` 与 `always`/`never`
  早退误判 pass；修复 `signal.statistics` 无 clock 模式完整展开 hex 判定非零电平及 `t=0` 哨兵；
  修复 `event_analyzer` 有序比较未对齐位宽导致的大小反转。
- **协议与统计**：修复 `protocol_statistics_filter` 漏处理 `security=all` 导致匹配归零；
  修正 AXI `AxPROT[0]` `privileged` 反转语义与 APB 默认 `security_bit=1`（`PPROT[1]`）并校验
  持久化 `security_bit` 类型范围；修复 `axi_protocol_facts` 4KB 跨界/非对齐/`AxSIZE=7`、
  负延迟无符号强转 UB、`outstanding` `first_nonzero_time` 方向过滤与 reset 归零快照；
  `axi.channel_stall` 纳入 reset 并在 `VALID != 1` 时清零；`protocol.handshake.inspect` 握手拍
  校验 `stall_data`；`signal.anomaly.inspect` 修复首拍误报 glitch 及 summary 完整性一致。
- **Stream、事件与设计跟踪**：同步修复 `StreamAnalyzer`、`stream_expr` 与对拍用 `analyze_legacy`
  的无 filter 通道过滤、>63-bit 任意位宽比较、reset 排除 stall 并截断在途包、窗口中段起始保留
  `partial_begin` 包及 `transfer_window` 截断计数；`event.export` 接入 `args.reset` 并统一
  返回计数；修复 `ControlDepTracer` 嵌套条件栈、`active_trace_service` alias 补边与子模块穿透、
  `scope.list` merged 单边容错与 design-only `queryable=false`。
- **Schema 工具链**：修复 `sync_runtime_request_schemas.py` 旧产物遮蔽源定义导致 10 个时钟采样
  action 丢失 `args.edge` 枚举约束的问题，移除 `expr.eval_at` 未消费的 `args.time_range`，修复
  `minimal_example.py` 忽略 `minItems>1`，并重新同步全部公开与内部请求 schema。

### xcov（C++ 引擎与 Python 后端）

- **C++ 引擎**：修复容器排除移除/回滚路径的 UCAPI 句柄 double-free/UAF 与 `UcapiLibrary`
  构造失败 `dlopen` 泄漏；相对路径补齐 `weakly_canonical`/symlink 校验与空字节检查，
  `exclude.csv.format` 写盘强制走 `resolve_artifact_path` 沙箱并区分 `current`/`needs_format`/
  `formatted` 状态；安全提取 `action`/`request_id` 避免非对象输入绕过错误合同；`run_manifest`
  校验普通文件与 16 MiB 上限；源码行缓存加 mtime/容量上限，`stdio_loop` 改为有界逐字符读取；
  修复 `set_toggle_edge` 路径段边界匹配、多边沿 toggle 注册、`assert_totals` 过滤已排除项、
  `exclude.remove` 原子回滚、EL `ANNOTATION` 转义与跨节串扰、CSV CRLF 兼容。
- **Python 后端**：修复 `_walk_functional_leaf` 读取未定义 `full_name`；修复 `exclude.csv.validate`
  行号错位、非 code 强查 `metric` 与 container 空 `source_file` 违约；`_canonical_branch_mask`
  允许全零掩码空列表对齐 schema；规范化 assertion/toggle 便携 CSV 往返字段；移除 `gap_export`
  硬编码 `top.`/`top::` 过滤；`_scope_matches` 强制 `.`/`::` 层级边界防兄弟 scope 串扰；
  URG XML 解析前置 expat prolog 校验拒绝 DTD/实体声明；用层级路径精确下钻
  `_lookup_instance_handle` 替代 `db.handle_by_name` 规避排除加载/卸载后查询不存在实例引发的
  `libNPI.so` SIGSEGV；所有 PyNPI 遍历循环及时释放句柄，`urg_runner` `Popen` 统一加
  `errors="replace"`，`snapshot` 子进程加 300s 超时；清理死代码与重复测试。

### MCP、Loop Wrapper、mcp_ssh 与工具脚本

- **信号与生命周期**：MCP server 改用 self-pipe + 专用 watcher 线程与 `_CLEANUP_EVENT` 消除
  信号处理器加锁死锁及 lifespan/SIGTERM 重入清理竞态；`close_all` 对失败活跃会话降级 `kill()`
  并覆盖启动中会话；`_run_bkill`/`_run_scancel` 识别作业已结束为幂等成功；`shutdown_budget_sec`
  计入 `scancel_timeout_sec`。
- **Loop Wrapper 与输出安全**：修复 `serve_forever` accept `OSError` 反转判断防止 100% CPU
  紧循环，加锁并配对回收 `_active_requests`，定期清理已结束线程，socket 目录 `0700` + `umask`
  原子创建 `0600` socket；`cov.session.close` 暴露并透传 `confirm_discard_reasons`；通用
  `xverif_output_path` 拒绝目标及父路径符号链接，改为同目录临时文件 `fsync` + `os.replace`
  原子覆盖写与 `O_NOFOLLOW` 追加写。
- **协议、SSH 与脚本**：`xverif_batch` 正确识别 JSON 合同错误与 XOUT 错误头/节；`xsva` adapter
  补齐超时错误字段白名单；`mcp_ssh` 引号保护远端参数、`ssh` 补齐 `--` 分隔符、`initialize()`
  增设 30s 超时、`aclose()` 取消任务组并捕获 `BrokenResourceError`、敏感变量按词元过滤；
  `JsonlProcess` 退出前排空 stdout 队列并加 `errors="replace"`；启动脚本改用 `exec` 并消除
  `PYTHONPATH`/`LD_LIBRARY_PATH` 末尾空冒号；`sync_agent_env.py` 默认过滤敏感变量与
  `BASH_FUNC_*`、`0600` 原子写盘并修复带引号 TOML key 解析；同步更新 `doc/agents/timeouts.md`
  与 `protocols.md`。

### 基础库（xbit / xentry / xsva / xloc / xwaveform）

- **xbit**：修正前缀/后缀优先级（如 `!a[i]`、`-b[15:8]`）；修复 `from_int` 无位宽有符号正数符号位、
  `to_hex_digits` 4-state 掩码、4-state 十进制与 IEEE 1800 MSB 左扩展、进制非法数字校验；实现
  `&&`/`||`/`?:` 短路求值、`repeat` 位宽上限与 `shift` O(1) 短路；修复 4-state `eval` 序列化、
  有符号按位运算及 `stdio`/`check` 异常清洗。
- **xentry**：`XentryError.message` 改为仅位置参数解决 `details.message` 冲突；清洗空/非字符串
  错误详情防止 `ResponseContractError`；`FieldConfig.bits` 规范化为 `[msb:lsb]`；修复手写 YAML
  子集解析边界、非 UTF-8 捕获与 XOUT 重复 `warnings:` 标题。
- **xsva**：修复 `disable iff`/形参解析 EOF 死循环与 `ClockIR` 动态属性；修正词法器 `$` 系统函数、
  双引号字符串、下划线/4-state 数字、`[*]`/`[+]` 与 `|=` 吞字符；跳过 immediate assertion、保留
  inline concurrent clock/disable；timeline 降级填充 `requirement` 并支持无 implication 属性，
  同步更新 14 份 golden `timeline_ir.json`。
- **xloc**：修复 SV `json_escape` 符号扩展非 ASCII 转义并在 `set_map_path` 清空静态缓存；修正
  XOUT annotate 摘要；Neovim/Vim 插件按光标列与词边界定位、按秒/纳秒比较 `mtime` 并钳位越界行号。
- **xwaveform**：修复 `row_count==0` 空信号 memmap 崩溃、`>=1024-bit` 均值 `Decimal` 溢出与高位
  掩码、窗口外右边界伪垂直沿；`render --json` 返回结构化错误；`compare` 支持 `_` 与 `?`。

### testinfra、skills、构建与 Agent 适配

- **testinfra**：重写 `affected_fixture_ids` 完整覆盖 `**/` 零级通配、probe 脚本与 registry/
  interpreters；修复 prepare 过期锁 PID+token 释放、builder/probe 进程组超时收口、`fixtures.v1.yaml`
  与 `catalog.v1.yaml` 缺漏、`optional` suite 误升级 `requires_host` 及 `changed_paths` 删除文件。
- **skills**：修复 `x-npi` 下降沿初值、科学计数法时间、covergroup scope 与句柄释放、URG symlink
  校验与可选产物、`container` 唯一临时文件与先编译后写盘及 `probe_functional.cpp` 越界；修复
  `xwiki` 隐藏目录/重复告警/CRLF/代码块链接与 `object_type`；对齐 `xverif` 文档/示例与现行合同。
- **构建与 Antigravity CLI 适配**：修正 `pyproject.toml` `pythonpath` 指向 `xsva`/`xloc` 并在根
  `Makefile` 补齐 `xsva` 构建与清理目标；新增 `.agents/skills.json` 适配 Antigravity CLI (`agy`)
  仓库 skill 发现与全局同步至 `~/.gemini/config/skills`，修复 setgid 目录下 `rsync` 跨组安装失败。

## 版本

- `xverif-testinfra`、`xverif-mcp`、`xcov`、`xsva`、`xbit`、`xwaveform`、`xentry`、
  `xloc`、`mcp_ssh` 以及 xdebug tool version 统一升级到 `1.0.11`。

## 验证

- 宿主机重建失效 fixture：`xloc.uvm`、`xdebug.apb_vip`、`xdebug.axi_vip`、
  `xdebug.stream_differential_tool` 全部通过。
- 全仓确定性回归（宿主机）：
  `XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression -n auto`
  **2093 passed, 56 subtests passed, 0 failed**（耗时约 644s）；`nightly/xloc.uvm` **1 passed**。
- 版本号升级与 `xcov` PyNPI 路径查找修复后重新构建 `xdebug`/`xcov`，并运行 `xdebug.static`、
  `xdebug.cpp_unit`、`xverif_mcp.unit`、`testinfra.unit` 及全部 6 个 `xcov` 套件
  （`xcov.unit`/`xcov.urg_backend`/`xcov.coverage_matrix`/`xcov.modinfo_complex`/
  `xcov.edge_cases`/`xcov.cpp_parity`，276 passed）验证全部通过。
- `make install-all-skill` 同步 5 个 skill 至 `~/.codex/skills`、`~/.claude/skills` 与
  `~/.gemini/config/skills`，逐 skill `diff -qr` 全部一致。
- 详细审查清单与逐项提交跟踪见 `doc/XVERIF_FULL_REPO_REVIEW_2026-12-26.md` 与
  `doc/XVERIF_AI_STATIC_REVIEW_2026-12-26.md`。
