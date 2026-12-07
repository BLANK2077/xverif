# 未覆盖代码分类审计（2026-12-08）

## 结论摘要

基于 2026-12-07 full nightly coverage（`tmp/code-coverage/20261207T145237Z`，1907 tests / 1904 passed），由 12 个并发审查 agent 按模块逐项分析，共 **649 个审查项**：

| 分类 | 数量 | 占比 |
|---|---:|---:|
| dead_code | 105 | 16.2% |
| defensive | 253 | 39.0% |
| test_gap | 269 | 41.4% |
| generated_or_external | 7 | 1.1% |
| unknown | 15 | 2.3% |
| **合计** | **649** | 100% |

置信度：high 461、medium 170、low 18。

关键结论：

1. **未覆盖主体不是 dead code。** 测试不完备 269 项（41.4%）、防御性代码 253 项（39.0%）；dead code 105 项（16.2%），且集中在 C++ 遗留实现（v1 waveform 文本 daemon、旧 control_dep/enrich 链、旧 session API、旧 UCAPI/schema 接口）和少量 Python 遗留模块。
2. **防御性代码不应为了覆盖率删除。** 主体是契约校验、错误码/异常路径、参数与平台兼容、清理/回滚、fork/exec 防御；很多是 fail-closed 的核心价值。应通过负例测试覆盖，而不是删除。
3. **15 个 unknown 多数是采集伪影，不是死代码。** 典型：fork/exec、`_exit`、SIGABRT 使 gcov 计数不落盘；`mcp_ssh` 子进程使用白名单 env，丢失 `COVERAGE_PROCESS_START`，导致 bridge/report/bootstrap 整文件 0 覆盖（测试实际通过）。这些必须先修采集，才能判断真实未覆盖。
4. **跨模块重复判定需要去重。** `design_postprocess.cpp` / `trace_bfs_engine.cpp` 同时被 engine 与 combined-design 两个 agent 判为 dead；`control_dep` 旧链、`trace_actions` enrich 层也相互引用。删除前需按合并后的调用链确认。
5. **删除 dead code 需用户/owner 确认。** 本审计只读，未修改源码；附录 A 给出全部 105 项，完整证据在 JSON。

## 数据与口径

- 覆盖率数据：full nightly `tmp/code-coverage/20261207T145237Z`（Python 82.67%，xdebug C++ 77.27%，xcov C++ 82.02%）。
- 提取：`tools/code_coverage/extract_uncovered.py` 从 `python/coverage.json` 与 `cpp/{xdebug,xcov}.json` 生成未覆盖行范围、0 调用函数和分模块清单。
- 规模：Python 3067 missing lines；xdebug C++ 8436 missing lines / 392 个 0 调用函数；xcov C++ 1321 missing lines / 45 个 0 调用函数。
- 分类：由 12 个并发 agent 按模块读取清单与源码，用 grep 查调用方/动态入口后逐项判定；分类是**审查项**，不等同于按行数加权。
- 方法限制：仓库内 grep 不能证明仓库外无消费者；C++ 0-call 统计受模板实例化、inline、gcov 行归属影响；agent 结论需 owner 复核。

## 分模块统计

| 模块 | dead_code | defensive | test_gap | generated | unknown | 合计 |
|---|---:|---:|---:|---:|---:|---:|
| python-core-cli | 3 | 26 | 30 | 0 | 0 | 59 |
| python-xwaveform | 2 | 7 | 8 | 0 | 0 | 17 |
| python-xsva | 9 | 10 | 39 | 0 | 0 | 58 |
| python-xcov | 9 | 23 | 17 | 2 | 2 | 53 |
| python-xverif-mcp | 3 | 28 | 17 | 0 | 0 | 48 |
| python-xverif-loop | 9 | 29 | 21 | 0 | 0 | 59 |
| cpp-xdebug-infra | 6 | 35 | 15 | 2 | 1 | 59 |
| cpp-xdebug-core | 10 | 33 | 10 | 1 | 5 | 59 |
| cpp-xdebug-engine | 6 | 17 | 35 | 0 | 2 | 60 |
| cpp-xdebug-waveform | 25 | 9 | 23 | 2 | 1 | 60 |
| cpp-xdebug-combined-design | 8 | 16 | 30 | 0 | 3 | 57 |
| cpp-xcov | 15 | 20 | 24 | 0 | 1 | 60 |

## dead code 重点

105 项 dead code 中，high 置信度 89 项、medium 16 项；完整清单见附录 A。优先候选是整文件/整链遗留，而不是单个错误分支：

- **cpp-xdebug-waveform**：v1 waveform 文本 daemon 整文件（event_handlers.cpp、context.cpp/value_scope.cpp 的旧 socket 包装、value_support.cpp）、Axi/Apb/Ahb 旧逐查询 getter、event_expr 旧解析器、旧 TSV/路径 API。
- **cpp-xdebug-engine**：design_postprocess.cpp 整文件、trace_bfs_engine.cpp 整文件、SessionManager 旧会话 API、SessionRegistry::get_latest。
- **cpp-xdebug-combined-design**：control_dep 旧 std::set 链与 trace_control_deps、trace_actions enrich/summary、SignalFinder/TraceEngine 文本渲染、design_paths 旧 helper。
- **cpp-xdebug-core**：session_registry_document_to_json、file_exchange_keep_history、5 个 env 访问器、internal_observability、value_render_format_text、Fingerprint/DatabaseRef。
- **cpp-xcov**：core/logging.cpp 整文件、ucapi_backend 旧 assert_totals/code_gaps/line_leaves/items 接口、schema/protocol/logging 未接线分支、main --once。
- **python-xsva**：FIRST_MATCH 跳过、CONCAT/‘then ’ 拼接、SignalRef.from_string、strong/weak/opaque、DiagnosticBag 便捷方法、_print_diagnostics、W006、parse_expr_until。
- **python-xcov**：_assert_report_rows 旧聚合、_md/_yes_no_covered 旧报表、_filter_functional_levels、旧 selector/_scope helpers、remove_exclusion_record、data.sections 渲染、_logical_terms。
- **python-xverif-loop**：wrapper.client_main、McpSessionManager 六个委派、protocol._log_lsf/_signal_group、resolve_mcp_logger、validate_*_wall_time、BsubRunner.start、scheduler_codec、LsfAdapter/SlurmAdapter。
- **python-xverif-mcp**：xbit._format 不可达 raise、XverifCoverageAdapter.request 旧 one-shot、runner.extra_env。
- **python-core-cli**：xbit.eval._resize_pair、to_sv("d")、__str__、xloc xout else 兜底。
- **python-xwaveform**：_format_time、cli.py return 1 不可达。

## 测试不完备重点

269 项 test_gap 中，优先补“公开 CLI/action + 正常错误语义”，而不是为覆盖率硬凑内部防御分支。各模块 high 置信度 test_gap 数量与代表项：

### python-core-cli（13 项 high）
- `xbit/src/xbit/ops.py:77-79, 83-85, 89-91` — 在 xbit/tests 用 python -m xbit.cli trunc/zext/sext（或直接调用 ops.*）断言结果宽度、signed 位与截断/扩展值，并各补一条越界负例。
- `xbit/src/xbit/ops.py:95-106` — 增加 xbit reverse 的 xout/--json 用例，断言 8'h96 反转后的 bin/hex 以及 4-state 输入时 x/z mask 位置同步翻转。
- `xbit/src/xbit/ops.py:110-112, 116-121` — 补 xbit mask --width 4 --lsb 2 与 xbit align 5'h1f --to 4 用例，断言值/宽度；再补 width<=0、to<=0 的 WIDTH_OUT_OF_RANGE 负例。

### python-xwaveform（8 项 high）
- `xwaveform/src/xwaveform/render.py:44` — 在 xwaveform/tests 增加同值 3 行 u64bin（如 5,5,5），断言 _value_y_positions 全部为 mid、stats min_hex==max_hex=='0x5' 且 mean 正确。
- `xwaveform/src/xwaveform/render.py:59,70` — 增加已知/未知交替的 u64bin fixture，断言未知点 y 保持上一点、known_sample_count/unknown_sample_count 正确；再加全未知 fixture 覆盖 line 59。
- `xwaveform/src/xwaveform/render.py:92,93` — 增加 [5,1,3] 用例，断言 stats.min_hex=='0x1'、max_hex=='0x5'，同时验证 mean。

### python-xsva（24 项 high）
- `xsva/xsva/lower/sequence_to_timeline.py:97, 105` — 在 semantics 测试中补 `assert property (a ##1 b |-> c);` 与 `assert property (a ##1 (b, v = x) |-> c);`，断言 timeline.trigger.expr 为拼接结果（并借此记录该语义近似），覆盖 97/105。
- `xsva/xsva/lower/sequence_to_timeline.py:128-129, 171, 175` — 新增 `property p; req |-> ##[1:$] ack; endproperty`，经 parse/explain 断言 obligation.window.unbounded=true、描述含 'from cycle +1 onward'、诊断含 XSVA-L002 且 lowering_status=partial。
- `xsva/xsva/lower/sequence_to_timeline.py:359, 366, 380-381, 387-388, 394-395, 401-402, 408-409` — 在 semantics 测试中逐个补后件用例 `req |-> $rose(a)`、`$fell(a)`、`$changed(a)`、`$isunknown(a)`、`$onehot(a)`、`$onehot0(a)`、`$countones(a)`，断言 obligation.kind 分别为 rose/fell/point 与 description 文…

### python-xcov（5 项 high）
- `xcov/xcov/actions.py:986-987, 994-995, 997-1000, 1004` — 在 xcov.unit 或 xcov.exclusion_npi 增加 exclude.functional.add(target_kind=covergroup/coverpoint/cross) 后再 remove 的往返用例，断言 exclusion_records 增删、summary.changed_count 与 remove 后清空。
- `xcov/xcov/actions.py:1683, 1744, 1747-1751, 1754, 1758` — 为 exclude.csv.format 增加 Python 用例：write=false 时返回 needs_format 且文件字节不变；write=true 时规范化换行/排序并返回 formatted；再补 export 已存在身份与 EL-only exclusion 的 warning 断言。
- `xcov/xcov/actions.py:2096, 2107, 2116-2119, 2131` — 新增 `scope.summary`/`scope.children`/`scope.search` 不传 scope 的 Python 用例，断言返回顶层/子树行；再断言 scope.summary(scope='missing') 返回 SCOPE_NOT_FOUND。

### python-xverif-mcp（15 项 high）
- `xverif_mcp/src/mcp_ssh/bridge.py:14-49,61-132,141-229,239-258` — 在 `_spawn_bridge`/loopback 的 child env 中透传 COVERAGE_PROCESS_START、COVERAGE_FILE 和 sitecustomize boot 目录；同时为 `_read_tail`、`parser`、`_Upstream` 状态机补 in-process 单测（不启动 ssh）。
- `xverif_mcp/src/mcp_ssh/report.py:14-48` — 为 `report(argv, environ)` 补 in-process 单测（纯打印，可用 capsys 断言“只打印变量名、不打印值”）。
- `xverif_mcp/src/mcp_ssh/__main__.py:3,5,7` — 无需单独测试；随 bridge 子进程覆盖采集一起解决，或断言 `mcp_ssh.bridge.main` 被 `__main__` 引用（import 检查）。

### python-xverif-loop（16 项 high）
- `xverif_mcp/src/xverif_loop/wrapper.py:161,195,398,404,477,509,520` — 补 dispatch 级参数用例：debug.session.open 仅给 name 断言 INVALID_PARAMS + 'provide one of'；debug.session.close 传 'all' 与 mode='yaml' 断言 INVALID_ARGUMENT；native.request tool='xdbg'/output_for…
- `xverif_mcp/src/xverif_loop/wrapper.py:358,365` — 在 test_loop_wrapper_uds 用 params={} 发 server.shutdown 断言 {"ok":True,"shutdown":True} 且连接被关闭；server.shutdown_if_idle 用 sdk_free_scheduler_manager=True 且无 session 的 service 断言成功关闭。
- `xverif_mcp/src/xverif_loop/wrapper.py:386,391,414,429,437,442,447,449-451,455,457,464` — 用 fake tool（如 `false`/测试内 fixtool）建 LoopWrapperService(mode='direct') 后逐个调用 cov.session.open/list/doctor/close/kill/gc 与 debug.session.list/doctor/gc，断言返回结构（session/summary 字段）与错误语…

### cpp-xdebug-infra（4 项 high）
- `xdebug/src/api/dispatcher.cpp:201-279,417-692,924,1517-1519` — 新增 contract 用例：publish 后用 target.run_manifest 打开 session（正例）；再覆盖 manifest 缺失/非 JSON/字段多余/state 非 published/size 或 sha256 不符等反例，断言 RESOURCE_PROVENANCE_MISMATCH 及 manifest_path/resou…
- `xdebug/src/api/dispatcher.cpp:1162-1191` — 补 session 用例：写入 last_active 过期且 engine 不可达的记录，设置 XDEBUG_SESSION_IDLE_TIMEOUT_SEC=1 调 session.gc，断言 removed[0].reason=idle_timeout 及 registry 被移除。
- `xdebug/src/main.cpp:62-262,265-306` — 新增 CLI 用例：构造带 hashed 日志目录的 session 后依次断言 log doctor --json 的 rows、log tail --lines N 的截断、log bundle --out 的 tar 内容，以及 --redact 不包含原始明文。

### cpp-xdebug-core（4 项 high）
- `xdebug/src/core/schema/runtime_schema_validator.cpp:1204,1208,1210` — 在 contract 测试里分别发送缺 args 的 axi.export（缺 time_range）、list.delete（缺 signal/index）、apb.config.load（缺 config/config_path），断言 error.required_any_of 精确等于对应数组。
- `xdebug/src/core/session/transport_common.h:288-328` — 补 session 级集成测试：session.open args.transport=tcp, bind_host=127.0.0.1, port=0，随后 value.at 走该 session，断言响应 ok 且 endpoint.json/registry 记录 host/port/auth_token；该用例同时覆盖 connect_tcp 与 T…
- `xdebug/src/core/common/sha256.cpp:102-104` — 单测：在 tree/ 下建子目录与文件，调用 sha256_directory_tree，断言两次运行 digest 稳定、加入子目录后 digest 改变、且与扁平目录 digest 不同。

### cpp-xdebug-engine（22 项 high）
- `xdebug/src/engine/server.cpp:711-715,730-736` — 加契约用例：waveform-only session 调用 trace.driver 断言 DESIGN_NOT_LOADED；value.at 传 render_time_unit=ms 断言 TIME_UNIT_INVALID。
- `xdebug/src/engine/server.cpp:1109-1158` — 增加 tcp loopback 会话测试（transport=tcp、无 auth 失败），断言 session.port>0、endpoint 文件 host/port 与查询可用，顺带覆盖 auth token 生成。
- `xdebug/src/engine/service/actions/waveform/value_at.cpp:168-269` — 加 value.at 用 apb/axi/stream 选择器的成功用例（先 config.load），以及不存在的 config 名断言 CONFIG_NOT_FOUND。

### cpp-xdebug-waveform（18 项 high）
- `xdebug/src/waveform/axi/axi_analyzer.cpp:791-805,951-976` — 在 xdebug/tests/contract 或 synthetic AXI VIP 用例补 cursor op=prev 与 axi.analysis analysis=osd，断言 index/at_begin/at_end 及 osd.read/write 的 max/min/avg/samples。
- `xdebug/src/waveform/apb/apb_analyzer.cpp:590-594,607-621,630,651-656` — 补 apb.transaction.cursor op=prev 及“先 begin/next 再 prev、重复查询”用例，断言 found/index/at_begin/at_end。
- `xdebug/src/waveform/server/service/context.cpp:165-279,319-333,353-373,394-395` — 补一个 time_range 使用 {"around":"100ns","before":"10ns","after":"20ns"} 的 signal.changes 用例，断言 resolve 后 begin/end 与返回的 time 范围。

### cpp-xdebug-combined-design（1 项 high）
- `xdebug/src/combined/trace_x_origin_chain_identity.h:89` — 在单测中交换实参（through_module_and_modport 作为 lhs）或构造左侧含 port hop 的用例，断言前缀计数对称。

### cpp-xcov（16 项 high）
- `xcov/src/actions/catalog.cpp:52` — 在 stdio-loop 测试中发送 action=no.such.action，断言 error.code=UNKNOWN_ACTION 且 request_id 回显。
- `xcov/src/core/fs.cpp:49-50,58,143,157,181` — 用子进程环境补 env 覆盖与相对输出路径测试。
- `xcov/src/coverage/ucapi_backend.cpp:2150-2171,2183-2207,2610-2656` — 增加“先排除真实 leaf/instance family 再 remove/restore”的 C++ round-trip 测试。

完整 test_gap 清单（含 medium/low）见 `doc/uncovered-analysis-2026-12-08.json`。

## 防御性代码

253 项 defensive 的主体：

- 请求/配置契约校验（xdebug dispatcher、xentry config/api/fragments、xcov coverage_contract、xloc contracts）。
- 错误码/异常路径、IO/TOCTOU、路径安全、schema fail-closed、rollback/cleanup。
- 平台/版本兼容、编译期条件、日志/诊断降级。
- fork/exec、信号处理、`_exit` 等进程边界（gcov 常无法落盘）。

这些分支应保留；如要提升覆盖率，用参数化负例测试固定错误码，不要删除校验。

## unknown 与采集伪影

15 项 unknown 中多数有明确采集原因；不能据此判 dead code：

- **cpp-xcov** `xcov/src/session/session.cpp:63`（low）：exclusion_record_key 的最终兜底 `kind:scope|name` 未被覆盖；现有记录 kind 为 assertion/code/functional/container，functional/container 一般带 target_kind，无法从代码确认该分支是否可达。
- **cpp-xdebug-combined-design** `xdebug/src/combined/active_trace_service.cpp:1080-1081,1087`（low）：scan_complete/analysis_complete/truncation_scopes 的空数组分支显示 0，但同一 summary 的相邻行（1058-1096 其余行）均已覆盖，疑似 gcov 把多行 initializer/三元表达式归属到邻行，无法据此判断真实未覆盖路径。
- **cpp-xdebug-combined-design** `xdebug/src/combined/active_trace_chain.cpp:588-589,595`（low）：scan_complete/analysis_complete 与 truncation_scopes 空数组行显示 0，而 591-594 同段有计数，疑似 gcov 多行 initializer/三元归属伪缺失。
- **cpp-xdebug-combined-design** `xdebug/src/design/service/trace_actions.cpp:27,105-168`（low）：validate_expr_syntax/parse_expr_ast/parse_atom 是 expr.normalize 的直接表达式解析链，源码与测试都指向可达，但 nightly 记录整段为 0；同时 engine_query.cpp:466/485 显示相同调用点有 10/6 次计数，覆盖归属自相矛盾。
- **cpp-xdebug-core** `xdebug/src/core/session/session_registry_contract.cpp:221-222`（medium）：这两行与相邻行同属一个 return 的 braced-init-list，无任何条件分支，却在 gcov 中被标为未覆盖；同文件同函数 218-220、223-230 均为 877 次覆盖，判断为覆盖行归属异常而非真实缺口。
- **cpp-xdebug-core** `xdebug/src/core/logging/action_log.cpp:663-676`（medium）：logging_health_snapshot 在本次覆盖率中为零调用，但唯一调用点位于 test_action_log.cpp 的 fork 子进程里，子进程用 _exit(0) 结束，gcov 计数器不会落盘，因此这是测量伪影而非未测试代码。
- **cpp-xdebug-core** `xdebug/src/core/logging/action_log.cpp:802`（low）：MANIFEST_PARSE_FAILED 的 append_health_event 调用的字符串实参行被标未覆盖，但紧邻的 mark_logging_degraded 两行（796-797）已覆盖 1 次，且 test_action_log 用 corrupt manifest 明确走该 catch，疑为多行调用的 gcov 行归属问题。
- **cpp-xdebug-core** `xdebug/src/core/common/env_config.cpp:353-354,357-358`（medium）：xdebug_engine_test_crash_action / _request_id 的唯一调用点在引擎 crash hook 内，测试 test_engine_crash_marker_is_written_by_signal_handler 确实设置并断言了这两个值，但引擎以 SIGABRT 终止，gcov 计数不会落盘，覆盖率不可见。
- **cpp-xdebug-core** `xdebug/src/core/process/process_runner.cpp:59-95`（medium）：fork 子进程分支（setpgid/dup2/chdir/argv 组装/execvp/execv/失败 _exit(127)）在 gcov 中整段未覆盖，但测试确实执行了它：子进程 exec 后原镜像被替换、失败路径用 _exit 退出，两种情况都不会 flush gcov 计数器。
- **cpp-xdebug-engine** `xdebug/src/engine/session/session_manager.cpp:219,221-222,224,229-231,234-236`（medium）：这是 fork 后、execv 前的子进程分支（setsid/SIGHUP/关闭继承 fd/execv 失败信息）。nightly 中 session.open 正常执行说明该分支实际运行，但 gcov 计数在 exec 时被重置，无法由本覆盖率数据判断其是否执行。
- **cpp-xdebug-engine** `xdebug/src/engine/service/contract_bound_request.h:47,54-57`（medium）：清单把模板 value<bool>(key, default) 标为 zero-call，但该内联访问器实际被大量 handler 以 args.value("...", false) 调用（如 trace_driver.cpp:31 的 no_statement_only、value_at/scope_list 的多处布尔参数）。头文件模板的 function-level 统计受每个 TU 的 comdat 副本与内联归因影响，无法据此判断是否执行。
- **cpp-xdebug-infra** `xdebug/src/api/dispatcher.cpp:53`（low）：append_recommended_actions 在 ok 且 spec 有 recommended_actions 但 data 不是对象时抛异常；无法仅凭静态分析确认所有带推荐动作的 action 成功响应是否总是携带对象 data，因此无法判定该抛错是防御式不变量还是不可达残留。
- **cpp-xdebug-waveform** `xdebug/src/waveform/io/cursor_pool.cpp:20-21,40-41,51,66-76,105-111,158-159,179`（low）：这些是 OffsetCursor 的格式回退、position/first_time 复位、before_first 与 prime 失败分支；未在源码/测试中找到明确触发入口，也未见专门调用，证据不足以判定是死代码、防御还是可测业务路径。
- **python-xcov** `xcov/xcov/backend.py:1985`（medium）：_walk_functional_leaf 中 `if group_filter is not None and name not in group_filter and full_name not in group_filter: return` 的 return 行从未执行；且该条件在 full_name 赋值（1992）之前引用 full_name，一旦前两项为真会抛 UnboundLocalError，因此该行按现状不可达，无法判定是死代码还是待修复缺陷。
- **python-xcov** `xcov/xcov/backend.py:784, 818, 850`（medium）：CanonicalCoverageBackend 的 gap_items/attach_gap_locators/_npi_items 三个委托方法在 Python 路径下从未被调用：缺口流程直接走 delegate 的 resolve_gap_payload/内部方法。无法判断是为满足抽象接口保留还是已废弃委托。

重点修复：

- `mcp_ssh` 测试子进程的 env 是白名单，未传 `COVERAGE_PROCESS_START`/`COVERAGE_FILE`；bridge/report/bootstrap 整文件 0 行，但 22+3 个测试实际通过。
- `xdebug` 引擎 fork/exec、`_exit`、SIGABRT 路径的 gcov 计数不落盘；进程边界的覆盖需要在父进程断言或显式 `__gcov_dump`，不能把 0 当未测试。
- `xdebug` 部分多行 initializer/三元行归属异常（combined/design、core/session_registry），需要复核 gcov 行映射。

## generated_or_external

- **cpp-xdebug-core** `xdebug/src/core/value/logic_value.cpp:319-320,322-323`：logic_value_from_fsdb_raw 对 0x/0b 前缀文本的兼容分支：处理的是外部 FSDB 工具可能输出的 C 风格字面量形态，当前 fixture/真实 FSDB 输出均为 SystemVerilog 或裸数字，环境内无法构造。
- **cpp-xdebug-infra** `xdebug/src/api/generated_action_metadata.inc:3`：manifest 的 zero-call 项落在生成文件上，该文件由 tools/sync_action_metadata.py 从 actions.yaml 生成，不应手工改动或用覆盖率行号定位缺陷。
- **cpp-xdebug-infra** `xdebug/src/api/action_catalog.cpp:109-119`：schema_root()/repo_root() 在 XVERIF_HOME 未设置时回退到相对路径 "xdebug/schemas/v1/actions/"、"xdebug/"，这是依赖部署/环境变量的配置分支，正常测试环境总是设置 XVERIF_HOME 因而不可构造。
- **cpp-xdebug-waveform** `xdebug/src/waveform/cache/analysis_repository.h:206-236`：这些行是模板 ensure_canonical 的一份 FakeEntry 实例化，仅由单元测试 tests/unit/test_analysis_repository.cpp 引入；生产实例（AxiResult/ApbResult/StreamBaseAnalysis）走同一模板且已被覆盖，这里 0 命中属于测试 TU 的模板实例化/归属计量产物，不是独立实现。
- **cpp-xdebug-waveform** `xdebug/src/waveform/ahb/ahb_analyzer.h; xdebug/src/waveform/common/clock_sampling.h; xdebug/src/waveform/stream/stream_expr.h:ahb_analyzer.h:53-54; clock_sampling.h:46; stream_expr.h:44`：这三处是头文件内 inline/隐式函数的独立 out-of-line 副本：AhbAnalyzer::last_cache_error 在 engine 多处内联调用（覆盖），ClockSampleSignal()/StreamExpression(StreamExpression&&) 是编译器生成的平凡函数；0 命中是 gcov 对内联/弱符号副本的归属产物，不是未使用 API。
- **python-xcov** `xcov/xcov/urg_runner.py:567-573, 651-656, 876-892`：LSF 后端依赖真实 bsub/bkill：提交进程启动失败、取消（BaseException 路径）与 bkill 清理失败/进程残留。当前环境没有 bsub/bjobs/bkill，nightly 的 real_lsf 依赖用例被跳过，因此这些路径不可构造。
- **python-xcov** `xcov/xcov/urg_runner.py:691-697, 742-748, 754-758, 783-788, 808-845`：SLURM 后端依赖真实 salloc/squeue/scancel：salloc 启动失败、startup_timeout、提交被拒、取消异常、scancel/squeue 清理与 verified_gone 判定。当前环境无 salloc/squeue/scancel，nightly 的 real_slurm 用例被跳过。

## 建议路线

1. **先修采集失真**：mcp_ssh 子进程 coverage、xdebug fork/exec 的 gcov flush、复核多行归属。否则 0 覆盖数字会持续误导 dead code 判断。
2. **再确认 dead code**：按附录 A 由 owner 逐项确认；优先删除整文件/整链遗留，避免只删单个分支造成半死代码。删除前确认仓库外消费者与历史兼容需求。
3. **补 test_gap**：优先公开 CLI/action 成功路径与正常错误语义；xbit CLI、xsva CLI/semantics、xcov xout/CSV、xdebug run_manifest/log CLI、xverif_mcp 转发函数是最高性价比。
4. **保留 defensive**：用负例测试固定错误码/契约，不为了数字删除 fail-closed 校验。
5. **重新收集**：修采集后重跑 full，比较分类变化；不要把本轮“0 行”直接写进删除清单。

## 复现

```bash
# 1. 从 full coverage 提取未覆盖清单
.conda-xverif/bin/python tools/code_coverage/extract_uncovered.py \
  --coverage-dir tmp/code-coverage/20261207T145237Z \
  --output tmp/uncovered-analysis

# 2. 并发审查（本报告使用 12 个模块 agent；结果落盘到 tmp/uncovered-analysis/results）
# 3. 汇总数据：doc/uncovered-analysis-2026-12-08.json
```

## 附录 A：dead code 全量（105 项）

### python-core-cli（3 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xbit/src/xbit/eval.py:88-89` | high | _resize_pair 是私有辅助函数，除定义外全仓没有任何调用点，属遗留死代码。 |
| `xbit/src/xbit/bitvector.py:157-159, 179` | medium | to_sv(base='d') 的十进制分支与 __str__ 在全仓没有调用点，所有 to_sv 调用只传 'b'/'h'。 |
| `xloc/xloc/xout.py:48-55` | medium | to_xout 的 else 兜底渲染分支不可达：action 已被 validate_response 限定为 4 个，且 if/elif 已穷举这四个 action，同时没有任何调用方传 action 关键字覆盖 resolved_action。 |

### python-xwaveform（2 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xwaveform/src/xwaveform/render.py:110-116` | high | _format_time 已被 _format_time_ns 取代后遗留的重复实现，全仓库无任何调用方（含测试与动态入口），整函数 0 覆盖。 |
| `xwaveform/src/xwaveform/cli.py:41` | high | 唯一子命令 render 且 add_subparsers(required=True) 时 args.command 必为 'render'；缺子命令会由 argparse 直接 SystemExit，return 1 不可达。 |

### python-xsva（9 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xsva/xsva/lower/sequence_to_timeline.py:249-251` | medium | 路径构建循环里的 FIRST_MATCH 跳过分支不可达：lowering 一旦在摘要节点里发现 first_match（不论在 obligation 顶层还是被 CONCAT 包裹），就把 expansion 强制成 paths=[[]]（第80-82行），因此 paths 里的节点序列不会出现 FIRST_MATCH；嵌套在 repeat/within/intersect 子节点里的 first_match 也不会被展开成顶层路径元… |
| `xsva/xsva/lower/sequence_to_timeline.py:631, 752` | high | 两个永远不会成立的文本分支：631 的 '单节点是 CONCAT 时递归' 不可能发生，因为上一行刚用 _flatten_concat 把 CONCAT 全部展开；752 的 `part.startswith("then ")` 永远为假，整个仓库没有任何代码生成以 'then ' 开头的摘要片段。 |
| `xsva/xsva/cli.py:493-497` | high | _print_diagnostics 是遗留函数，函数体（打印 No issues found 或逐条诊断）没有任何调用方；lint 现在改由 xout.to_xout 统一渲染诊断。 |
| `xsva/xsva/parser/scanner.py:217, 230-239` | high | 两处结构性不可达：_scan_ident_or_keyword 只会在首字符是 ident 起始符时被调用，因此 "$"+text 永远不可能命中系统函数表（$ 开头的 token 由 _scan_token 单独处理）；_scan_number 只在 ch.isdigit() 时被调用，因此其开头 `if self._current() == "'":` 恒为假，整个无尺寸字面量（'h/'b 开头）分支永不进入。 |
| `xsva/xsva/parser/expr_parser.py:63, 135-136` | high | parse_expr_until 无任何调用方；local variable 引用合并分支（135-136）永远不执行，因为 _analyze_tokens 从不产生 local_refs，merge 的 nested_locals 恒为空，整个 local var 引用提取功能实际未实现。 |
| `xsva/xsva/ir/expr.py:39-47, 49-50, 53-55` | high | SignalRef.from_string 整个方法没有任何调用方；parser 直接构造 SignalRef（expr_parser._parse_signal_reference），该方法属于遗留/未接线的字符串解析实现，且对非法位选直接 int() 会抛未捕获 ValueError。 |
| `xsva/xsva/ir/sequence.py:149, 153, 157` | high | SeqNode.strong/weak/opaque 三个工厂方法没有任何调用方，parser 与 lowering 都不会产生 STRONG/WEAK/OPAQUE 节点（opaque 语义在 lowering 用 LoweringStatus.OPAQUE 表达），属于预留但未接线的 API。 |
| `xsva/xsva/ir/diagnostics.py:18, 27, 30, 36` | high | DiagnosticBag 的 info/has_errors/has_warnings/warnings 四个便捷方法没有任何调用方；测试与 CLI 直接读 diag.diagnostics 或调用 errors()。 |
| `xsva/xsva/lint/temporal.py:44, 50` | high | W006 规则遍历 match_paths 查找 ObligationKind.SEQUENCE_PATH，但 lowering 从不产生该 kind（只产生 EVENTUALLY/COMPARE_PAST/ROSE/FELL/STABLE/POINT），因此该分支永远不触发；高级构造的 XSVA-W006 实际由 sequence_to_timeline.py:125-126 直接发出，属于重复实现。 |

### python-xcov（9 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xcov/xcov/actions.py:2387-2397, 2410-2413, 2420, 2424, 2431-2437, 2439-2440, 2444-2450, 2454-2455, 2469-2473` | high | _assert_report_rows 及其专用辅助 _assert_counts/_count_by/_kind_summary/_first_evidence 已无调用方：assert.summary 在 commit 13878f2e 改为读取 session.xml 的 Asserts 缓存，删除了这里唯一调用，留下整套旧的 NPI 行聚合实现。 |
| `xcov/xcov/actions.py:2572-2581, 2585-2595, 2600, 2605-2612` | high | _export_output_path 的 return 之后有 5 行不可达代码（引用未定义局部变量 file_name），其后的 _md/_yes_no_covered/_code_item_label 也因旧报表渲染器删除而无调用方。 |
| `xcov/xcov/actions.py:2679-2682, 2687-2688` | high | _filter_functional_levels 无调用方：它只服务于已删除的 code_coverage.holes/functional_coverage.holes action，属于遗留实现。 |
| `xcov/xcov/backend.py:126-137` | high | _namespaced_coverage_ref 无任何调用方，是删除 FakeCoverageBackend 后遗留的旧 coverage_ref 生成器；当前 coverage_ref 由 _coverage_ref_from_path 生成。 |
| `xcov/xcov/backend.py:966-1022, 1026-1028, 1034-1047` | high | _selector_matches/_field_match/_normalize_transition 已无调用方：resolve_selector 在 commit dcd1eb3a 改为 db.handle_by_name(scope) + metric 子节点直接按 file/line 匹配，这一整套按行匹配 selector 的实现被废弃。 |
| `xcov/xcov/backend.py:2652-2655, 2659, 2663, 2673-2678` | high | _scope_parent/_scope_depth/_scope_row/_scope_closure 已无调用方：它们只被 commit fa4219ef 删除的 FakeCoverageBackend.scopes() 使用；NpiCoverageBackend 使用 NURG 索引行，不需要这些拼接 helper。 |
| `xcov/xcov/session.py:156-159` | high | XcovSession.remove_exclusion_record 无调用方：排除记录删除都由 actions.py 直接操作 staged_metadata/exclusion_records 字典完成，未使用该封装。 |
| `xcov/xcov/protocol.py:202-212` | high | xout 渲染中的 data.sections 分支已无生产者：当前所有 action 只返回 data.items/structured，sections 渲染代码是旧 assert 报表格式遗留，无法被任何正常响应触发。 |
| `xcov/xcov/code_export.py:171-176` | high | _logical_terms 无调用方：condition 分组已改用 _condition_terms/_strip_balanced_outer_parens，这个用 re.split 拆 &&/|| 的旧实现被遗留。 |

### python-xverif-mcp（3 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xverif_mcp/src/xverif_mcp/adapters/xbit.py:61` | high | `_format` 末尾的 `raise EvalError("output_format must be json or xout")` 不可达：两个调用点都已提前保证格式合法——`_call` 在 :72-73 对非法格式直接返回，`_argument_failure` 只在格式属于 {json,xout} 时调用 `_format`。因此该分支是遗留的重复校验。 |
| `xverif_mcp/src/xverif_mcp/adapters/xcov.py:62-72` | medium | `XverifCoverageAdapter.request` 的 json 分支与 envelope 拒绝分支。该方法在生产路径没有调用方：server 只用 cov.query/session_*；唯一调用方是 test_backend_wiring.py 的 xout 断言。属遗留的 one-shot 入口（xcov 已统一走 session query）。 |
| `xverif_mcp/src/xverif_mcp/runner.py:149-150` | medium | `extra_env` 覆盖分支无可达调用方：run_json/run_text/run_xout/`_run_raw` 都声明了该参数，但全仓没有任何调用点传 extra_env（现有调用只传 tool/argv/input_text）。属未接线的遗留能力。 |

### python-xverif-loop（9 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xverif_mcp/src/xverif_loop/wrapper.py:1165-1171,1173,1178-1179,1186` | high | client_main 是已删除的 xverif-loop-client 双入口遗留函数，全仓库零调用、零 import、无 entry point，进程内不可达。 |
| `xverif_mcp/src/xverif_loop/sessions/session_manager.py:824,827,835,841,844,847` | high | McpSessionManager 的 session_open/session_list/session_close/session_doctor/session_kill/session_gc 六个委派方法是早期 MCP 适配层残留，现无任何调用方（server.py 的 debug/cov 是 XverifDebugAdapter/XverifCoverageAdapter，适配器直接调 open_session/list_ses… |
| `xverif_mcp/src/xverif_loop/lsf/protocol.py:213-215,497,546` | high | JsonlProcess._log_lsf（3 行）、_signal_group（2 行）、stderr_text（属性，2 行）无任何调用方：terminate 走模块级 terminate_process_group，日志统一走 _try_log_lsf/_try_log_scheduler，stderr 由 xverif_mcp/lsf|slurm/doctor.py 自己 join stderr_tail。 |
| `xverif_mcp/src/xverif_loop/logging.py:581,583,589,591` | high | resolve_mcp_logger 与 resolve_loop_wrapper_logger 两个“独立组合根”包装函数无调用方：生产路径用 resolve_logger(runtime)（xverif_mcp/server.py:21、wrapper.py:269），二者仅是加一层的便捷包装。 |
| `xverif_mcp/src/xverif_loop/config.py:169,179` | high | validate_lsf_session_wall_time_sec / validate_slurm_session_wall_time_sec 两个公开校验器零调用：真正的分钟换算走 lsf_wall_time_minutes/slurm_wall_time_minutes → _scheduler_wall_time_minutes → _validate_wall_time_sec。 |
| `xverif_mcp/src/xverif_loop/lsf/bsub.py:89-92,96,102-106` | high | BsubRunner.start 是旧的“构建 argv + 启动 JsonlProcess + 记录 LSF 字段”组合方法，已被 launchers.LsfLauncher（自行 build 后调 JsonlProcess.start 并写 submitted_* 字段）取代，无调用方。 |
| `xverif_mcp/src/xverif_loop/slurm/salloc.py:154,161` | high | SlurmAdapter 与 lsf/adapter.LsfAdapter 同构的 scheduler 适配器残留：只有 __init__/submit_argv，无实例化点。 |
| `xverif_mcp/src/xverif_loop/sessions/scheduler.py:37-38,40-42,44-45` | high | sessions.scheduler.scheduler_codec 工厂零调用：launchers 直接 `codec = LSF_CODEC` / `codec = SLURM_CODEC` 并作为 JsonlProcess.scheduler 传入。 |
| `xverif_mcp/src/xverif_loop/lsf/adapter.py:29,36` | high | lsf/adapter.LsfAdapter 类无实例化点，只有 LSF_CODEC 常量在用。 |

### cpp-xdebug-infra（6 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xdebug/src/runtime/work_dir.cpp:33-50` | high | ScopedRuntimeWorkDir 的构造/析构/ok()/path() 四个成员在全仓从未被实例化，属于未接入调用链的遗留 RAII 包装。 |
| `xdebug/src/api/action_catalog.cpp:23-30,377-385` | high | design_actions()/waveform_actions() 是无人调用的公开 helper，actions_for_category() 只被二者调用，因此三者都从未执行。 |
| `xdebug/src/api/text_response_builder.cpp:315-317,414-418,547-549` | high | emit_kv(long long)、emit_raw、is_xout_field_map_json 在全仓没有任何调用方，是无人使用的重载/辅助函数。 |
| `xdebug/src/api/response_builder.cpp:17-25` | high | ResponseBuilder::error 全仓无调用方；该类的 success 只被 C++ 单测使用，说明整个类已从生产 dispatch 路径退化为测试夹具。 |
| `xdebug/src/api/action_spec.cpp:72-75` | high | spec.args.allowed_values 从未被写入任何元素，因此遍历它并写 descriptor["allowed_values"][...] 的循环体不可达。 |
| `xdebug/src/api/xout_renderer.cpp:199-207,229-231` | medium | 错误渲染分支读取的 error.candidates / error.suggested_actions 在仓库内没有任何生产者；单参 render_xout_transport_payload 也没有调用方。 |

### cpp-xdebug-core（10 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xdebug/src/core/session/session_registry_contract.cpp:366-383` | medium | session_registry_document_to_json 全仓无调用方：既没有生产调用，也没有测试引用，属于随 v3 改为按 session 分文件写入后遗留的旧文档序列化 API。 |
| `xdebug/src/core/transport/file_exchange.cpp:300-301` | high | file_exchange_keep_history 全仓无调用方；它唯一用途是转调 xdebug_file_keep_history，而 send_request 实际直接读 env_config.keep_history。 |
| `xdebug/src/core/logging/action_log.cpp:854` | medium | log_action_event 中 layer != "public" 的组件日志分支不可达：全仓 4 个调用点全部硬编码 "public"。 |
| `xdebug/src/core/session/transport_common.h:82` | medium | set_nonblocking 的 enabled=false（清除 O_NONBLOCK）分支不可达：4 个调用点全部传字面量 true，恢复原 flags 走的是直接 fcntl(F_SETFL, original_flags)。 |
| `xdebug/src/core/common/env_config.cpp:140-146,289-294,317-330,341-346` | high | 五个环境变量访问器全仓无调用方：env_ll_or_default、xdebug_file_keep_history、xdebug_log_max_bytes、xdebug_log_max_files、xdebug_log_redact_enabled。相关功能均由 xdebug_log_env_config / xdebug_file_transport_env_config 直接读取。 |
| `xdebug/src/core/schema/internal_request_contract.cpp:232-247,249,252-254` | high | internal_observability 与 internal_observability_value 无外部调用方：internal_observability_value 全仓零调用，internal_observability 只被 internal_observability_value 调用，构成死链。 |
| `xdebug/src/core/value/logic_value.cpp:261-267` | high | value_render_format_text 全仓无调用方，是 render format 枚举的"反向文案"访问器，实际渲染走 render_logic_value/logic_value_json。 |
| `xdebug/src/core/common/path_utils.cpp:103-104` | medium | registry_lock_path 只能经 design/waveform 的 registry_lock 包装到达，而这些包装仅被 protocol.h 里无人调用的 inline get_registry_lock_path 使用，实际会话互斥已改用 session_lifecycle_lock_path + flock。 |
| `xdebug/src/core/common/path_utils.cpp:123-124` | medium | session_json_path 仅被 design/waveform 的 session_json_path 包装调用，而这两个包装全仓无调用方（v3 起改为按 session 分文件 session_state.json），属遗留路径 helper。 |
| `xdebug/src/core/session/session_types.cpp:5,9,11,12` | high | Fingerprint 与 DatabaseRef 的默认构造函数零调用，两个 struct 在全仓没有任何使用点，属于废弃数据模型。 |

### cpp-xdebug-engine（6 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xdebug/src/engine/session/session_manager.cpp:861-869,1162-1187,1199-1220,1396-1404,1406-1479` | high | SessionManager 的 create_session 两个重载、kill_all_sessions、get_latest_session、touch_session、list_sessions、is_session_alive、get_socket_path 以及 cleanup() 在全仓没有任何调用方，属于遗留的旧会话 API；session.gc/close all 已改由 api/dispatcher.cpp 与 en… |
| `xdebug/src/engine/session/client.cpp:314-325` | high | session_ping 是未被任何代码调用的独立 API；实际 PING 走 session_transport.cpp 的 ping_session_endpoint。 |
| `xdebug/src/engine/service/design_postprocess.cpp:15-299` | high | 整个设计后处理模块（graph_from_trace、edge 聚合/去重、条件与 clock/reset 推断、enclosing block 推断）在当前树中没有任何调用方；engine 设计动作已改为直接使用 design/trace 的 TraceEngine 渲染，本文件是从旧 design/service 抽取但未接入的重复实现。 |
| `xdebug/src/engine/service/trace_bfs_engine.cpp:9-109` | high | run_trace_bfs 及内部 normalize_trace_error 没有任何调用方；trace.driver/trace.load/signal.resolve 等 engine 动作没有使用该 BFS 引擎，属于未接入的抽取代码。 |
| `xdebug/src/engine/session/session_registry.cpp:372-384` | high | SessionRegistry::get_latest 的唯一调用方是同样无人调用的 SessionManager::get_latest_session，链路上没有活调用点。 |
| `xdebug/src/engine/session/session_transport.cpp:186-189` | high | protocol_version_matches_endpoint 在源码中没有任何调用方，是未接入的版本协商 helper。 |

### cpp-xdebug-waveform（25 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xdebug/src/waveform/axi/axi_analyzer.cpp:135-140,431-438,524-747` | high | AxiAnalyzer 的 v1 逐查询 getter（get_write/read_count、get_write/read_by_addr(_num/_last)、get_write/read_by_num、get_write/read_last、带 id 过滤的整套重载以及 id_matches）只在已废弃的文本协议 handler 中被调用；新的 axi.query/axi.export/axi.analysis 直接遍历 Ax… |
| `xdebug/src/waveform/axi/axi_analyzer.cpp:865-891,1182-1198` | high | 5 参数版 get_latency_stats（name,is_write,max_txn,min_txn,avg）与 get_outstanding_samples_in_range 都没有任何调用点；统计 action 走 4 参数 get_latency_stats/get_outstanding_stats，outstanding timeline 走 summarize_outstanding_in_range。 |
| `xdebug/src/waveform/apb/apb_analyzer.cpp:343-369,460-562` | high | APB 的 v1 getter（get_write/read_count、get_count、get_by_addr(_num/_last)、get_by_num、get_last、get_write_*/get_read_* 全套）没有任何生产或测试调用；APB action 使用 get_result、cursor_begin/next/last/state、ensure_address_index、get_transactions… |
| `xdebug/src/waveform/ahb/ahb_analyzer.cpp:278-290` | high | AhbAnalyzer::get_write_count/get_read_count/get_count 没有任何调用方；AHB action 使用 get_result 与 cursor_*。 |
| `xdebug/src/waveform/server/service/event_handlers.cpp:5-382` | high | 整个文件是 v1 文本协议 waveform daemon 的 handler（AXI/EVENT 命令分派与文本/JSON 回包），0/258 行、0/16 函数覆盖。该 daemon 已被统一 engine 的 action 注册表取代，文件内所有函数都只写 client_fd 或互相调用，没有外部入口。 |
| `xdebug/src/waveform/server/service/context.cpp:32-140,142-158,80-83` | high | context.cpp 中的 socket/旧会话辅助函数（send_all、read_command_line、trim_command、json_response、2 参数 wave_value_json、stat_fsdb、fsdb_changed、send_error、require_store_result、fsdb_time_scale、convert_duration_to_time）只被已死的 event_handler… |
| `xdebug/src/waveform/server/service/value_scope.cpp:33-47,95-156` | high | value_scope.cpp 中的文本/JSON 兼容包装（format_apb_txn、format_apb_txn_with_type、format_apb_count_json、format_apb_txn_json(_with_type)、ensure_axi_analyzed(int fd)、json_array_hex、format_axi_txn、format_axi_txn_json）只被已死的 event_handl… |
| `xdebug/src/waveform/service/value_support.cpp:13-120` | high | 0/72 行、0/9 函数覆盖。compact_expr_ws/contains_xz/normalize_numeric/make_value_object/make_value_map/simplify_event_value_objects/event_group_value/aggregate_events 全部无调用方；活代码使用 server/service 下的 server_compact_expr_ws、contain… |
| `xdebug/src/waveform/service/action_support.cpp:31-73` | high | slurp_stream/load_text_file/trim/string_or/int_or/bool_or 无外部调用方：load_text_file 只被已死的 config_support::load_config_json_arg 调用，string_or 只被已死的 fmt_char 调用，trim/int_or/bool_or 零引用。文件因此只有 5/29 行被覆盖。 |
| `xdebug/src/waveform/service/config_support.cpp:399-441` | high | load_config_json_arg（config_path 读文件路径）、fmt_char（旧 format 参数）与 arg_text 均无调用方；engine action 的 config 读取统一走 args.config 与 JSON schema，不再读 config_path。 |
| `xdebug/src/waveform/event/event_expr.cpp:15-155,158-343` | high | event_expr.cpp 内的表达式求值实现已整体废弃：公开入口 eval_event_expression 只有一行 `return expression_evaluate_tri(...)`，文件内的 ExprParser、expr_tri_not/and/or、hex_to_bits/dec_to_bits/literal_to_bits/is_decimal_literal_text、expr_normalize_for_c… |
| `xdebug/src/waveform/event/event_manager.cpp:273-353` | high | EventManager::delete_event（两个重载）与 get_latest_event 无调用方；event action 只有 event.config.list/load、event.find、event.export，分别使用 list_events/get_event/create_event。 |
| `xdebug/src/waveform/cache/analysis_repository.cpp:376-377` | high | current_build_estimated_bytes() 只在头文件声明与实现存在，没有任何调用点；stats().build_estimated_bytes 已由其他访问器提供。 |
| `xdebug/src/waveform/common/xdebug_waveform_paths.cpp:46-172` | high | v1 按 int session_id 的路径重载，以及 v1 daemon 专用的 socket/registry/registry-lock/endpoint/session_json/debug_log 路径与 list/stream 导出目录都无调用方；engine 全部用 std::string session_id 的 session_dir/lists/apb/ahb/axi/events/streams/cursors。 |
| `xdebug/src/waveform/common/clock_sampling.cpp:126-148,509-510,772-792` | high | resolve_clock_sample_signals、2 参数 ClockPointSampler(fsdb,spec) 构造、ClockSampleTimeResolver::for_each_sample_time 都没有调用方；活代码用 3 参数构造（clock_point_query.cpp:163、signal_analysis.cpp:732）与 find_previous/find_next_sample。 |
| `xdebug/src/waveform/common/expression.cpp:72-78,112-113` | medium | Expression::operator=(Expression&&) 与 Expression::text() 没有调用方：仓库内对 Expression 只使用构造/parse/evaluate，没有任何 text() 调用（stream_analyzer 的 expr.text() 是 StreamExpression），也没有 move 赋值。 |
| `xdebug/src/waveform/common/protocol_config_store.h:80-99,116-127,129-131,149-154` | high | ProtocolConfigStore::erase/get_latest 的 ApbConfig 实例无人调用（ApbManager::delete_apb/get_latest_apb 本身无调用方）；只有 AHB/AXI 的单测触发过同名模板。list 的 ApbConfig 实例也没被运行覆盖，因为 apb.config.list 只测了带 name 的路径。 |
| `xdebug/src/waveform/io/edge_index.cpp:553-607` | high | EdgeCursorView::previous/next/is_edge 三个公共方法没有任何调用方；所有边沿查询都通过 view->single() 取 EdgeIndexSource 后调用（clock_sampling.cpp:693-704），Dual 视图的合并逻辑因此也从未执行。 |
| `xdebug/src/waveform/io/value_reader.cpp:44-53,205-218,335-384` | high | SignalValueReader 的 warm_up、read_row、stream 三个公共方法无调用方；活代码使用 read_at/read_one/read_initial_values/scan_changes/edge_view（Waveform 各 action 与 exporter）。 |
| `xdebug/src/waveform/io/cursor_pool.cpp:90-97` | high | OffsetCursor::first_change_time 无调用方；游标定位统一走 edge index/read_at，first_change 语义由 action 层实现。 |
| `xdebug/src/waveform/export/waveform_exporter.cpp:92-108,143-161` | high | hex_from_words 与 write_tsv_file 是未使用的旧 TSV 导出实现：list.export 只调用 export_signal_list 的 u64bin/vcd 路径，write_tsv_file 无任何调用，hex_from_words 只被 write_tsv_file 使用。 |
| `xdebug/src/waveform/list/list_manager.cpp:236-254,366-382` | high | ListManager::delete_list、get_latest_list、list_all 无调用方；list.delete action 只删 list 内的 signal（delete_signal_by_path/by_one_based_index），没有“删除整个 list”或 list 列表 API。 |
| `xdebug/src/waveform/stream/stream_analyzer.cpp:989-1010` | high | StreamAnalyzer::analyze（非缓存入口）无调用方；所有 action 与 differential oracle 走 analyze_cached，legacy 路径是 analyze_legacy（仅测试构建定义）。 |
| `xdebug/src/waveform/apb/apb_manager.cpp; xdebug/src/waveform/ahb/ahb_manager.cpp; xdebug/src/waveform/axi/axi_manager.cpp:apb_manager.cpp:166-195; ahb_manager.cpp:176-178; axi_manager.cpp:257-260` | high | 三个 Manager 的 load_session（以及 ApbManager::delete_apb/get_latest_apb）无调用方；list_all 直接调用 ProtocolConfigStore::list，不再经过 load_session。 |
| `xdebug/src/waveform/ahb/ahb_exporter.cpp:20-22` | high | ahb_exporter.cpp 的 rendered_value 是无调用方的旧 helper；同文件所有 addr/data 列直接用 csv_field 输出（apb_exporter 才使用自己的 rendered_value）。 |

### cpp-xdebug-combined-design（8 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xdebug/src/design/control_dep/control_dep.cpp:75-126,128-309` | high | 这套基于 std::set 的旧 control dependency 实现（extract_signals_from_expr/analyze_stmt/analyze_scope）只被自身和旧入口 trace_control_deps 递归调用；生产路径 trace_engine 只用 *_with_info 版本。 |
| `xdebug/src/design/control_dep/control_dep.cpp:311-348` | high | ControlDepTracer::trace_control_deps（返回 std::set<std::string>）在全仓无调用方，是已被 trace_control_deps_with_info 取代的遗留公开入口。 |
| `xdebug/src/design/control_dep/control_dep.cpp:540-544` | medium | case item 的 if (item_expr) 与 else 两个分支调用完全相同的 analyze_stmt_with_info(...case_expr...)；item_expr 分支（541）从未执行，是重复实现，item_expr 实际未被使用。 |
| `xdebug/src/design/service/trace_actions.cpp:48-96,188-208,210-270` | high | collect_ast_signals/rhs_from_source/assignment_kind_from_source/confidence_for_trace/enrich_trace_payload/make_trace_summary 组成旧 JSON 后处理层，只被彼此或 design_postprocess.cpp 使用；后者与 trace_bfs_engine 均无任何调用方，生产 trace.driver/load… |
| `xdebug/src/design/signal/signal_finder.cpp:68-109` | high | SignalFinder::render_text/render_json 在全仓无调用方；signal.resolve 由 handler 自行构造 matches/summary，未使用这两个渲染器。 |
| `xdebug/src/design/service/action_support.cpp:18-52` | medium | starts_with/leaf_name/lower_copy/contains_word_like/next_token_after 没有活调用点：调用者仅为未接入生产路径的 design_postprocess.cpp 和 trace_actions 内已死的 enrich/expr_mentions 函数；trim 则仍被 expr.normalize 使用，故不在本条目。 |
| `xdebug/src/design/common/xdebug_design_paths.cpp:97-98,109-110,123-124,152-153` | high | session_dir_name/registry_lock_path/session_json_path/npi_startup_log_path 四个路径 helper 无人调用：设计会话实际使用 xdebug_design_session_dir/state/activity/generation 等；npi_startup.log 由 server.cpp 直接拼接。 |
| `xdebug/src/design/trace/trace_engine.cpp:637-684` | high | TraceEngine::render_text 在全仓无调用方；xdebug CLI 的 xout 由 text_response_builder/render_xout 生成，trace 动作使用 render_ai_json。 |

### cpp-xcov（15 项）

| file:lines | 置信度 | 原因 |
|---|---|---|
| `xcov/src/actions/catalog.cpp:41-43` | high | ActionCatalog::has() 无任何调用方；dispatch 走 ActionCatalog::get()（抛 UNKNOWN_ACTION）和 SchemaCatalog::has_action()，该函数是遗留 API。 |
| `xcov/src/api/schema.cpp:50-54,136-139,243-244,301-307,362-363,401-403` | high | 通用 validator 的联合类型分支（type 数组、type_list 多值）在 canonical schema 下不可达；is_schema_node/action_names/SchemaCatalog::validate_run_manifest 无调用方；request_id 从不进入 required，故 362-363 的命中分支死。 |
| `xcov/src/api/protocol.cpp:61-63,66,171-190,252-257` | medium | flatten_item 的 evidence_source/branch_mask/toggle_* 嵌套展开、annotations/bits 计数、xout 的 sections 段、非空 warnings 段，在 C++ 后端均无生产者，属未接线的渲染能力。 |
| `xcov/src/core/fs.cpp:33,35-40,42-44` | high | executable_dir() 无调用方，可执行目录解析已不再被 schema/导出路径使用。 |
| `xcov/src/core/logging.cpp:18-21,24-26,29-34,37-38,42-43,46-52,55,61,63-68,70,77-80` | high | 整个 logging.cpp 翻译单元无任何调用方：main.cpp、dispatch.cpp、ucapi_backend.cpp 都未 include core/logging.h，日志实际由 Python 侧实现，该文件属重复实现遗留。 |
| `xcov/src/core/run_manifest.cpp:72-74` | high | StrictJsonSax::binary() 在 nlohmann 文本 JSON 的 sax_parse 中不会被回调，属不可达的接口 override。 |
| `xcov/src/coverage/ucapi_loader.cpp:121-124,139` | high | UcapiLibrary::version() 与 clear_error() 无调用方；version_fn 绑定后从未使用。 |
| `xcov/src/coverage/ucapi_backend.cpp:649-656,3040-3041,3525-3527` | high | UcapiBackend::assert_totals()、excluded_count()、scope_metrics() 无任何调用方；excluded_count 甚至直接 return 0，属旧接口遗留。 |
| `xcov/src/coverage/ucapi_backend.cpp:1146-1176,1198-1227,3462-3505` | high | 旧的全树 gap/leaf 扫描实现无调用方：collect_leaf_gaps 仅被 code_gaps 调用，match_leaf_recursive 只自递归，code_gaps() 无任何外部调用。 |
| `xcov/src/coverage/ucapi_backend.cpp:3046-3070,3354-3382,3542-3610` | high | line_leaves()/collect_line_leaves/collect_leaf_rows()/items() 无调用方；dispatch.cpp:1401 使用的是局部结构体的 scan.line_leaves 字段，不是该成员函数。 |
| `xcov/src/exclusion/el_parser.cpp:53,154-161` | high | escape_el_text() 无调用方；first_token 的唯一调用点传入 trim 后的 stripped，前导空白跳过循环不可达。 |
| `xcov/src/session/session.cpp:130-131` | high | SessionManager::contains() 无调用方。 |
| `xcov/src/main.cpp:178` | high | --once 标志只被赋值、从未读取（编译器已给出 set but not used 警告），是遗留 CLI 参数。 |
| `xcov/src/actions/dispatch.cpp:309-320,323-326,328-329` | high | glob_match 的字符类 [...] 分支不可达：所有 pattern 都先经 validate_glob_pattern，后者显式拒绝 []。 |
| `xcov/src/actions/dispatch.cpp:2555` | medium | field_index 的 header.size() 兜底不可达：spec.header 就是查找用的同一固定列表，查找必然命中。 |

## 附录 B：数据文件

- 完整逐项结果：`doc/uncovered-analysis-2026-12-08.json`（649 项，含 reason/evidence/recommendation）。
- 分模块未覆盖清单：`tmp/uncovered-analysis/modules/*.md`（由 `extract_uncovered.py` 生成，tmp 不提交）。

