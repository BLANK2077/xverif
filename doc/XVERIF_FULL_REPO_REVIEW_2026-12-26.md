# xverif 全仓深度代码审查与实测复现报告（2026-12-26）

- **审查基线**：HEAD `a52b1908`（已包含 [XVERIF_AI_STATIC_REVIEW_2026-12-26.md](XVERIF_AI_STATIC_REVIEW_2026-12-26.md) 中 15 项外部静态 Review 问题的修复提交；本报告已排除已彻底修复项，并对近期修复提交做了边界复核）
- **审查范围**：全仓 11 个代码模块（`xdebug/`、`xcov/`、`xverif_mcp/`、`xbit/`、`xsva/`、`xentry/`、`xloc/`、`xwaveform/`、`skills/`、`testinfra/`、`tools/` 及顶层构建脚本），约 957 个源码文件
- **审查方式**：只读静态基线门禁 + 六路分模块源码深审 + 主线程源码复核与去重 + 隔离环境最小复现测试（沙箱内纯逻辑/Python/`xcov` 验证 + 宿主机隔离 `HOME` 消费只读缓存 fixture 的 `xdebug` 端到端验证；未修改任何业务源码与已有缓存）

---

## 一、基线健康项与总览

### 1. 基线静态检查结果（全通过）
- `xdebug` 6 项 Schema/示例校验（`sync_runtime_request_schemas.py --check`、`sync_response_schemas.py --check`、`sync_action_schema_hints.py --check`、`audit_runtime_schema_compatibility.py`、`validate_schema.py`、`validate_examples.py`）：全部返回 `exit 0`（校验 311 个 schema、249 个示例、8 个非法请求样本）。
- 全仓 Python 源码 AST 基础卫生扫描（不可达代码、重复函数/类定义、`bare except`、`shell=True`、`eval`/`exec`、无 `Loader` 的 `yaml.load`、`is` 字面量比较）：0 命中。
- `tools/` 下 15 个 shell wrapper 脚本与顶层 `Makefile`/`pyproject.toml` 复核：近期 `exec` 与 `${VAR:+:${VAR}}` 修复完整，未发现残留末尾冒号或目标遗漏。
- `xdebug` 核心 NPI 句柄生命周期抽查（`EdgeIndexSource`、`SignalValueReader`、`TraceEngine`、`AstExtractor`、`SignalFinder`、`RelationshipWalker`、`ScopeListHandler`）：均由 RAII 管理，未发现确定性 `npi_release_handle` 泄漏。

### 2. 新发现问题汇总统计

| 模块 | P0（致命/崩溃/静默错算/漏测） | P1（高危可靠性/安全/语义/合同） | P2（边界健壮性/漂移/清理） | 合计 |
| --- | :---: | :---: | :---: | :---: |
| `xdebug` 核心引擎与运行时 | 2 | 6 | 1（聚合项） | 9 |
| `xdebug` Actions / 协议 / Schema 工具 | 4 | 7 | 1（聚合项） | 12 |
| `xcov`（C++ & Python） | 6 | 3 | 1（聚合项） | 10 |
| `xverif_mcp` / `xverif_loop` / `mcp_ssh` / 工具 | 4 | 6 | 1（聚合项） | 11 |
| 五大基础库（`xbit`/`xsva`/`xentry`/`xloc`/`xwaveform`） | 8 | 5 | 1（聚合项） | 14 |
| `testinfra` 与 `skills` | 4 | 4 | 1（聚合项） | 9 |
| **总计** | **28** | **31** | **6（聚合项）** | **65** |

> 验证状态说明：
> - **已实测复现**：已在隔离环境中运行真实二进制/Python 接口并取得确定性失败、崩溃或错误输出证据。
> - **源码复核**：已逐行核实当前 `HEAD` 源码控制流与调用链，逻辑缺陷或竞态条件成立。

---

## 二、P0 级问题（确定性崩溃 / 静默错算 / 安全绕过 / 假绿漏测）

### A. `xdebug` 核心引擎与基础运行时

#### [P0-01] `xdebug-engine --server` 在 schema 校验失败路径裸调 `request.value("action", ...)`，畸形请求可直接 `SIGABRT` 崩溃守护进程
- **验证状态**：已实测复现（宿主机真实 UDS 会话）
- **位置**：`xdebug/src/engine/server.cpp:665-677`（`handle_client`）、`534-538`（`run_file_request_through_handler`）、`xdebug/src/engine/main.cpp:11-34`
- **根因**：`server.cpp:652-656` 仅保护了 `Json::parse(line)`。当 `validate_internal_request(request)` 失败返回 `ok == false` 后，L673-675 直接执行 `request.is_object() ? request.value("action", std::string()) : std::string()`。若 `"action"` 存在但非字符串（如 `123`、`null`、`[]`），`nlohmann::ordered_json::value()` 抛出 `nlohmann::json::type_error`；由于全路径无外层 `try/catch`，直接触发 `std::terminate()` 杀掉常驻引擎进程。
- **复现与实测结果**：
  - 打开真实只读 FSDB 会话后，向其 UDS socket 发送 `{"action":123}\n`。
  - 实测：`recv()` 立即返回 `b''`，`server_pid` 从存活变为退出（`pid_alive_after=False`），随后 `session.doctor` 返回 `SESSION_UNHEALTHY`（`health_status: "process_exited"`）。
- **修复建议**：提取 `action` 时先校验 `request.is_object() && request.contains("action") && request["action"].is_string()`，并在 `handle_client` / `worker` 顶层增加兜底异常捕获返回结构化错误。

#### [P0-02] `collect_log_files` 比较 `".ndjson"` 硬编码长度为 `8`（实际 `7`），导致所有 `.ndjson` 日志永久无法匹配
- **验证状态**：已实测复现（宿主机真实会话）
- **位置**：`xdebug/src/main.cpp:140-145`（`collect_log_files`）
- **根因**：源码写作 `name.size() >= 8 && name.compare(name.size() - 8, 8, ".ndjson") == 0`。`".ndjson"` 长度为 **7**，用 8 字节子串与 7 字节常量做精确比较在数学上恒不为 0，导致 `xdebug log tail`、`log doctor`、`log bundle --redact` 永久忽略全部 `actions.ndjson`/`lifecycle.ndjson`/`crash_marker.ndjson`。
- **复现与实测结果**：
  - 打开真实会话后磁盘存在 7 个 `.ndjson` 文件；执行 `tools/xdebug log tail --session review_probe`，实测输出仅包含 `npi_startup.log`，全部 7 个 `.ndjson` 文件被跳过。
- **修复建议**：使用 `constexpr std::string_view kNdjsonExt = ".ndjson";` 按 `kNdjsonExt.size()`（7）比较后缀，并补充 `log tail`/`log bundle` 单测断言 `.ndjson` 被纳入。

---

### B. `xdebug` 业务 Actions 与波形分析引擎

#### [P0-03] `ClockSampleScanner::scan` 在 `sample_point="before"` 下重复信号路径覆盖 `value_pos`，先声明角色的值永久冻结在初始值
- **验证状态**：已实测复现（宿主机真实 FSDB）
- **位置**：`xdebug/src/waveform/common/clock_sampling.cpp:260-287, 322-345`（`ClockSampleScanner::scan`）、`xdebug/src/waveform/io/value_reader.cpp:326`（`SignalValueReader::scan_changes`）
- **根因**：`entry_for(signal.path)` 按路径去重，多个角色共享同一路径时在 `value_indices` 中指向同一 `entry_idx`；但 `value_pos` 是一维数组，`value_pos[value_indices[pos]] = pos` 会覆盖前一个槽位，仅保留最后一个槽位。`sample_before_edge == true`（`posedge` 默认或 `dual` + `before`）时，仅更新最后一个槽位的 `previous_values`，先前槽位永远停留在 `begin - 1` 的初值。
- **复现与实测结果**：
  - 在 `ai_complex_wave` 缓存 FSDB 上对 `ai_complex_top.counter_inc`（`0..5`）执行 `counter.statistics`（`edge="posedge"`, `0ns..200ns`）：
    - `vld` 引用其他信号（`rst_n == 1`）：`valid_count=16`, `max_value=8'h05`, `average_value="3.75"`。
    - `vld` 引用**同一信号**（`c != 0`, `signals: {"c": "ai_complex_top.counter_inc"}`）：实测返回 **`valid_count=0`, `valid_false_count=20`, `returned_count=0`**（所有拍均冻结在初始值 `0`）。
- **修复建议**：将 `value_pos` 改为按 `entry_idx` 索引的一对多映射 `std::vector<std::vector<std::size_t>>`，并在 `scan_changes` 中同步通知所有映射槽位。

#### [P0-04] `window.verify` 混用 `eventually` 与 `always`/`never` 时提前终止扫描并误报 `verdict="pass"`
- **验证状态**：已实测复现（宿主机真实 FSDB）
- **位置**：`xdebug/src/waveform/server/service/signal_analysis.cpp:921-958`（`ai_window_verify`）
- **根因**：L954-957 仅判断 `if (has_eventually && all_eventually_seen) { decisive_proof = true; return false; }`，未检查是否同时存在 `always`/`never` 条件。一旦所有 `eventually` 在窗口前期命中，立即停止扫描剩余拍数并忽略后续 `always`/`never` 违规，对外宣称 `verdict="pass", all_passed=true, analysis_complete=true`。
- **复现与实测结果**：
  - 在 `ai_complex_wave` 上对 `ai_complex_top.counter_inc` 执行 `window.verify`：
    - 仅 `[{"expr": "s == 0", "mode": "always"}]`：`sample_count=6`, `scanned_range=10ns..60ns`, **`verdict="fail"`, `all_passed=False`**。
    - 混用 `[{"expr": "s == 0", "mode": "eventually"}, {"expr": "s == 0", "mode": "always"}]`：`sample_count=1`, `scanned_range=10ns..10ns`, **`verdict="pass"`, `all_passed=True`, `analysis_complete=True`**。
- **修复建议**：仅当**全部条件均为 `eventually`**（不存在 `always`/`never`）且 `all_eventually_seen` 为真时才允许提前早退。

#### [P0-05] `protocol_statistics_filter` 漏处理 `filter.security = "all"`，导致 `axi/apb/ahb.statistics` 匹配数恒为 `0`
- **验证状态**：已实测复现（宿主机真实 AXI VIP FSDB）
- **位置**：`xdebug/src/engine/service/actions/protocol/protocol_statistics_filter.cpp:67-89, 186-205`（`parse_statistics_filter`、`match_statistics_transaction`）
- **根因**：解析阶段接受 `"all"` 并置 `out.security = StatisticsSecurity::All; out.has_security = true;`，但匹配阶段 L186-205 缺少 `if (filter.security == StatisticsSecurity::All)` 分支，导致 `want_secure` 与 `want_nonsecure` 均为 `false`，所有已知事务均被判 `StatisticsMatch::No`。
- **复现与实测结果**：
  - 在 `axi_vip`（`axi_fixed_delay/waves.fsdb`）上执行 `axi.statistics`：
    - 不传 `security`：`scanned_transaction_count=80`, `matched_transaction_count=80`（38 secure + 42 non_secure）。
    - 传入 `filter: {"security": "all"}`：`scanned_transaction_count=80`, **`matched_transaction_count=0`**。
- **修复建议**：在 `if (filter.has_security)` 开头增加 `if (filter.security != StatisticsSecurity::All)` 守卫（与 `match_attribute` L209 对齐），并补单测覆盖 `"all"`。

#### [P0-06] `event.analyzer` 有序比较（`<`/`<=`/`>`/`>=`）按未对齐位宽二进制字符串做字典序比较，导致大小关系反转
- **验证状态**：已实测复现（宿主机真实 AXI VIP FSDB）
- **位置**：`xdebug/src/waveform/event/event_analyzer.cpp:140-159, 264-284`（`normalize_for_compare`、`ExprParser::compare_order`）
- **根因**：`compare_order` 先用 `width = std::max(bits_only(lhs).size(), bits_only(rhs).size())` 估算位宽，但 `bits_only()` 会过滤十进制/十六进制中非 `0/1/x/z` 字符（如 `"8"` 提取为空串，`"16"` 提取为 `"1"` 长度 1）。随后 `normalize_for_compare` 把 `"8"` 展开为 4 位 `"1000"`，而 3-bit 信号 `3'b101`（5）仍为 3 位 `"101"`，L277 直接调用不等长字符串的 `lhs_norm.compare(rhs_norm)`，导致 `"101" > "1000"`（`5 > 8` 为真，`5 < 8` 为假）。
- **复现与实测结果**：
  - 在 `axi_vip` 上对 3-bit 信号 `awprot`（值域 `0..7`）执行 `event.find`：
    - `expr: "p > 8"`：实测命中 **`total_count=1356`**，首条样本为 `p = 3'h5`（bits `"101"`）。
    - `expr: "p == 5"`：`total_count=1091`；而 `expr: "p == 5 && p < 8"`：实测 **`total_count=0`**。
- **修复建议**：先将左右两侧都规范化为纯二进制位串（去掉前导 `0`），再以**两者规范化后实际长度的最大值**进行左侧补零对齐后再比较（`compare` 同样应以此对齐）。

---

### C. `xcov` 覆盖率工具

#### [P0-07] C++ 容器排除移除与回滚路径存在 UCAPI 句柄 Double-Free / UAF
- **验证状态**：源码复核
- **位置**：`xcov/src/actions/dispatch.cpp:3825-3826, 3935-3952, 4041`、`xcov/src/coverage/ucapi_backend.cpp:2183-2208`、`xcov/src/session/session.cpp:24-28`
- **根因**：
  1. `UcapiBackend::clear_exclusion_keys`（`ucapi_backend.cpp:2198-2199`）已在内部释放每个 key 的 `object_handle`/`region_handle`；但 `dispatch.cpp:3936` 调用 `clear_exclusion_keys(delta_it->second)` 后，L3950 紧接着再次调用 `release_exclusion_keys(delta_it->second)`，触发确定性 double-free。
  2. `dispatch.cpp:3825` 对 `sess.instance_deltas` 做的 `baseline_deltas` 仅浅拷贝裸指针 `ucapi::Handle`；当 L3950 释放句柄后若 L3964 `reapply_exclusion_record` 抛异常，L4041 恢复的 `baseline_deltas` 全为悬空句柄，后续操作或 `~Session()` 二次释放。
  3. 附带：`merge_instance_delta`（`dispatch.cpp:1905-1914`）去重跳过重复项时未释放句柄。
- **修复建议**：将句柄所有权封装为 move-only RAII 类型；`clear_exclusion_keys` 仅清除排除状态不释放句柄（或清空 vector 避免二次释放）；在所有 reapply 成功后再释放旧 delta 句柄。

#### [P0-08] Python `_exclude_csv_validate` 存在三重确定性 Bug，导致多数合法 CSV 必败或违反响应 Schema
- **验证状态**：源码复核
- **位置**：`xcov/xcov/actions.py:1472, 1483, 1486-1497, 1508-1518, 1533-1590`、`xcov/xcov/schemas.py:918`
- **根因**：
  1. `resolved_map` 以物理文件行号 `r["csv_line"]`（来自 `row["_line_no"]`，含元数据头后至少第 5~6 行）作键，但非 `container` 分支 L1483/L1533 用组内 1-based 序号 `csv_line = i + 1` 查找，导致前几行必报 `OBJECT_NOT_FOUND`、后续行错位。
  2. L1508-1518 强查 `row.get("metric")`，但 `functional_exclusions.csv` 与 `assertion_exclusions.csv` 无 `metric` 列，所有合法行均报 `CSV_FORMAT: metric 列不能为空`。
  3. `container` 失败行写入 `"source_file": group.source_file`（恒为 `""`），违反 `schemas.py:918` 的 `min_length=1` 触发 `RESPONSE_SCHEMA_INVALID`；且 L1559-1577 构造的 `summary` 在 L1579 未传给 `ok_response` 被丢弃。
- **修复建议**：统一使用 `row["_line_no"]` 查 `resolved_map`；仅 `kind == "code"` 校验 `metric`；为 `container` 失败项提供非空 `source_file`（或放宽 schema）；将统计字段并入响应 `summary`。

#### [P0-09] Python `_branch_mask_hint` 对全零 branch mask 输出空 `one_positions: []`，触发 `NPI_CONTRACT_VIOLATION`
- **验证状态**：已实测复现（沙箱内 Python 接口）
- **位置**：`xcov/xcov/backend.py:2907-2923`、`xcov/xcov/coverage_contract.py:1385-1405`
- **根因**：全零 `branch_bin`（如 `"0"`/`"00"`，常见于 `else`/`default` 分支）落入 `backend.py:2920` 返回 `{"encoding": "multi_bit", "one_positions": []}`，而 `_canonical_branch_mask` 拒绝空列表。
- **复现与实测结果**：
  - 调用 `_canonical_branch_mask(_branch_mask_hint("00"), "NPI_CONTRACT_VIOLATION", "npi", 0)`，实测抛出 `XcovError: coverage backend returned a value outside the canonical fact contract`。
- **修复建议**：对全零掩码使用独立编码（如 `all_zero`）或在 `coverage_contract.py` 允许全零掩码的合法表示并保持与 C++ 后端一致。

#### [P0-10] Python 导出断言与 toggle 排除到 CSV 写入非法值，破坏 round-trip
- **验证状态**：已实测复现（沙箱内 Python 接口）
- **位置**：`xcov/xcov/backend.py:945, 963`（`_portable_csv_row`）、`xcov/xcov/actions.py:2035-2041`（`_gap_csv_rows`）、`xcov/xcov/exclusions_csv.py:59, 307, 331`
- **根因**：断言行写入 NPI 类型名 `"npiCovAssert"` 而非 `("assertion", "cover_property", "cover_sequence")`；toggle 行从 `row.get("value")` 取 `bin`（实为 `""`）而非 `toggle_transition`/`name`。
- **复现与实测结果**：
  - 实测 `_portable_csv_row` 对 `metric="assert"` 输出 `'assertion_kind': 'npiCovAssert'`，对 `metric="toggle"` 输出 `'bin': ''`，二者均违反 `exclusions_csv.py` 的合法值约束。
- **修复建议**：映射 `npiCov*` 至规范 `assertion_kind`，toggle `bin` 取 `toggle_transition or name`，并在 `exclude.csv.export` 落盘前通过 `_validate_row` 校验。

#### [P0-11] C++ `resolve_artifact_path` 相对路径跳过符号链接检查，且 `action_csv_format` 写盘完全绕过路径沙箱
- **验证状态**：已实测复现（`xcov/bin/xcov` 二进制）
- **位置**：`xcov/src/core/fs.cpp:117, 177-192`、`xcov/src/actions/dispatch.cpp:4418-4479`
- **根因**：
  1. `fs.cpp:179-191` 仅在 `raw.is_absolute()` 时检查 `path_has_symlink`，相对路径直接返回，若 `.xverif/xcov_exports/` 下存在符号链接可逃逸写入外部路径；另 L117 `path != std::string(path)` 为恒假式，未拒内嵌 `\0`。
  2. `action_csv_format` 在 `write=true` 时直接写 `directory + "/" + kind.file`，完全未调用 `resolve_artifact_path`。
- **复现与实测结果**：
  - 向 `xcov/bin/xcov --json -` 发送 `{"api_version":"xcov.v1","request_id":"r2","action":"exclude.csv.format","args":{"directory":"<tmp_abs_dir>","write":true}}`（不传 `allow_absolute_path`），实测直接返回 `rc=0`, `"ok": true`。
- **修复建议**：相对路径同样逐级校验 `path_has_symlink` 与 canonical 根边界；`fs.cpp:117` 改判 `path.find('\0') != std::string::npos`；`action_csv_format` 写盘前强制走 `resolve_artifact_path`。

#### [P0-12] Python `gap_export.py` 硬编码 `top.`/`top::` 前缀，非 `top` 顶层设计的 `export.assert` 静默丢失全部断言 gap
- **验证状态**：已实测复现（沙箱内 Python 接口）
- **位置**：`xcov/xcov/gap_export.py:80, 86`（`_parse_assert_gaps`）
- **根因**：L80 写死 `not fields[0].startswith(("top.", "top::"))`，非 `top` 顶层（如 `tb_top`、`soc_tb`）全被过滤；且纯 `top::foo` 在 L86 `rsplit(".", 1)` 会抛 `ValueError`。
- **复现与实测结果**：调用 `gap_export._parse_assert_gaps("tb_top.u_dut.a_fail 0 1 0 1\n")`，实测返回 `[]`。
- **修复建议**：按 URG 报告表格结构而非硬编码顶层名解析断言行，并对 `::` 与 `.` 分隔符分别安全拆分。

---

### D. `xverif_mcp` / `xverif_loop` / `mcp_ssh`

#### [P0-13] `_cleanup_stateful_sessions` 与 `SIGTERM` 清理竞态，标准 MCP 断连流程可提前 `os._exit` 腰斩 `close_all()` 泄漏作业
- **验证状态**：源码复核
- **位置**：`xverif_mcp/src/xverif_mcp/server.py:72-90, 102-119, 121-149, 214-219`
- **根因**：`_cleanup_stateful_sessions()` 在持 `_CLEANUP_LOCK` 置 `_CLEANUP_COMPLETED = True` 后立即释放锁再执行耗时的 `debug.close_all()`/`cov.close_all()`。标准 MCP 客户端断连时先关 stdin（触发 `_mcp_lifespan` `finally` 进入清理），短等待后发 `SIGTERM`（进入 `_bounded_cleanup_and_exit`）：后者见到 `_CLEANUP_COMPLETED == True` 立即返回并执行 L118 `os._exit(143)`，瞬间腰斩正在执行 `bkill`/`scancel`/`killpg` 的清理线程。
- **修复建议**：增加 `threading.Event`（`_CLEANUP_DONE`），重入线程若见已启动清理则等待 `_CLEANUP_DONE.wait(timeout=remaining_budget)` 后再退出。

#### [P0-14] `McpSessionManager.close_all()` 对在途查询、`xcov` 脏 reason 或启动中会话不终止子进程与调度作业
- **验证状态**：源码复核
- **位置**：`xverif_mcp/src/xverif_loop/sessions/session_manager.py:256-390, 850-894`、`xverif_mcp/src/xverif_loop/sessions/loop_session.py:65-93, 808-916`
- **根因**：
  1. `close_all()` 对 `alive` 会话仅调 `s.close()`（默认 `force=False`, `confirm_discard_reasons=False`），若返回 `ok=False`（如在途慢查询持 `_request_lock` 返回 `SESSION_BUSY`，或 `xcov` 脏 reason 返回 `UNPERSISTED_EXCLUSION_REASON`），不降级调用 `s.kill()` 就直接 `sessions.clear()` 退出。
  2. `close_all()` 只快照 `self.sessions` 与 `self.tombstones`，遗漏 `self._opening` 中仍在排队启动的 `bsub`/`salloc` 作业。
- **修复建议**：进程退出清理路径对 `s.close()` 失败（或超预算）强制降级 `s.kill()` / `abort()`，并跟踪取消 `self._opening` 中的在途 launcher 句柄。

#### [P0-15] `LoopWrapperServer.serve_forever` 接收连接 `OSError` 判断反转，触发 100% CPU 紧循环与日志打满磁盘
- **验证状态**：源码复核
- **位置**：`xverif_mcp/src/xverif_loop/wrapper.py:905-915`、`xverif_mcp/src/xverif_loop/logging.py:554-564`
- **根因**：`StructuredLogger.try_uds()` 成功时返回 `None`（falsy），失败才返回非空 `dict`。`wrapper.py:908-915` 写作 `if self.logger.try_uds(...): self._stop.set(); break; continue`，导致遇到持久 `OSError`（`EBADF`/`EINVAL`/`EMFILE`）时无退避死循环狂写 `uds.ndjson` 直至磁盘写满。
- **修复建议**：对致命监听 socket 错误（`EBADF`/`EINVAL`/`ENOTSOCK`）直接退出循环，对瞬态资源错误（`EMFILE`/`ENFILE`）加退避睡眠并设连续失败上限。

#### [P0-16] 真实 LSF 优雅关闭因先 `stdio.quit` 后无条件 `bkill` 必收非零退出码，且 `close()` 不清空 `self.handle` 引发竞态与二次失败
- **验证状态**：源码复核
- **位置**：`xverif_mcp/src/xverif_loop/sessions/loop_session.py:808-1002`、`xverif_mcp/src/xverif_loop/sessions/launchers.py:104-149, 407-456`
- **根因**：
  1. `close()` 先发 `stdio.quit` 使 `bsub -I` 作业干净退出（`DONE`），随后无条件调用 `launcher.terminate()` -> `_run_bkill`。真实 LSF 对已结束作业运行 `bkill` 返回非零退出码（常为 255，输出 `Job has already finished`），`_run_bkill` 仅接受 `returncode == 0` 而误抛 `LauncherTerminationError`，将健康关闭判为 `SESSION_CLEANUP_PARTIAL_FAILURE`。
  2. `close()` 不持 `_lifecycle_lock` 且 `terminate()` 后不置 `self.handle = None`，与并发 `kill()`/`abort()` 竞态并在部分失败恢复时重复 `bkill`。
- **修复建议**：`_run_bkill` / `scancel` 将明确的“作业已结束/不存在”识别为幂等成功（或先确认 `bsub -I` 已退出再决定是否 `bkill`）；`close()` 持 `_lifecycle_lock` 并在 `terminate()` 完成后清零 `self.handle`。

---

### E. 五大基础工具库（`xbit` / `xsva` / `xentry` / `xloc` / `xwaveform`）

#### [P0-17] `[xbit]` 一元运算符绑定紧于后缀切片/索引，`!a[i]` / `-a[msb:lsb]` 静默错算或崩溃
- **验证状态**：已实测复现（沙箱内）
- **位置**：`xbit/src/xbit/eval.py:127-129, 156-166`（`Parser.parse_expr`, `parse_prefix`）
- **根因**：`parse_prefix()` 遇到一元 `+`/`-`/`!`/`~` 直接递归 `parse_prefix()`，跳过后缀 `[...]` 解析，使 `!a[0]` 解析为 `(!a)[0]`。
- **复现与实测结果**：
  - `eval_expr("!a[0]", {"a": parse_value("4'b0010")})` 实测返回 `1'b0`（正确应为 `1'b1`）。
  - `eval_expr("!a[1]", {"a": parse_value("4'b0010")})` 实测抛 `WidthError: slice range is invalid for value width`。
  - `eval_expr("-b[15:8]", {"b": parse_value("16'h0101")})` 实测返回 `8'hfe`（正确应为 `8'hff`）。
- **修复建议**：将后缀解析放在原子解析之后、一元前缀解析之内（`parse_prefix` 递归调用自身，基底调用 `parse_postfix(parse_atom())`）。

#### [P0-18] `[xbit]` `BitVector.from_int` 未给无位宽有符号正整数留符号位，导致 `2^31..2^32-1` 等正数静默变负
- **验证状态**：已实测复现（沙箱内）
- **位置**：`xbit/src/xbit/bitvector.py:42-48`、`xbit/src/xbit/literal.py:85-89`
- **根因**：`from_int(value, signed=True)` 对非负数算 `width = max(32, value.bit_length() or 1)`，未在 `signed=True` 时预留符号位 `value.bit_length() + 1`。
- **复现与实测结果**：`parse_value("4294967295")` 实测得 `(width=32, signed=True, as_int=-1)`；`eval_expr("4294967295 < 0")` 实测返回 `1'b1`。
- **修复建议**：无显式位宽且 `signed=True, value >= 0` 时，宽度取 `max(32, value.bit_length() + 1)`（或严格按 IEEE 1800 32-bit 溢出语义给出文档化规则/告警）。

#### [P0-19] `[xbit]` 负重复次数 `{-1{...}}` 与超大左移 `<<`/`<<<` 可触发 OOM / 挂死
- **验证状态**：源码复核 + 部分实测（沙箱内验证 `-1` 的 `value == 4294967295`）
- **位置**：`xbit/src/xbit/eval.py:222-227`（`parse_brace_body`）、`xbit/src/xbit/ops.py:215-228`（`shift`）
- **根因**：`parse_brace_body` 将补码无符号值 `count.value`（`-1` 即 `4294967295`）传给 `repeat()` 绕过 `< 0` 校验；`ops.shift` 对 `<<`/`<<<` 未短路 `amount >= a.width`，极大 `amount` 先分配巨型 Python `int` 再掩码截断。
- **修复建议**：`repeat` 接收 `count.as_int()` 并设最大总位宽上限；`shift` 对 `amount >= a.width` 直接 O(1) 返回全 0（或算术右移符号位）。

#### [P0-20] `[xbit]` 4-state 十进制字面量抛 `KeyError`，高位扩展与非 4 倍数位宽 hex 序列化把 `x` 错变 `z`
- **验证状态**：已实测复现（沙箱内）
- **位置**：`xbit/src/xbit/literal.py:30-51`、`xbit/src/xbit/bitvector.py:133-150`
- **根因**：`_parse_based_digits` 查表缺 `"d"` 且高位全补 `0`（违背 IEEE 1800 §5.7.1 `x`/`z` 左扩展）；`to_hex_digits` 要求全 4 位为 `x` 才写 `'x'`，非 4 倍数最高 nibble 退化为 `'?'`（SV 等价于 `z`）。
- **复现与实测结果**：
  - `parse_value("8'dx", state="4state")` 实测抛 `KeyError: 'd'`。
  - `parse_value("8'bx", state="4state").to_bin()` 实测返回 `"0000_000x"`。
  - `1'bx` 经 `to_sv("h")` 再 `parse_value(..., state="4state")` 实测变为 `("1'h?", "z")`。
- **修复建议**：补齐 4-state 十进制支持与 MSB `x`/`z` 左扩展；`to_hex_digits` 按实际最高有效位掩码判断全 `x`/全 `z`，避免把 `x` 输出为 `?`。

#### [P0-21] `[xbit]` `agent/stdio` 请求字段类型错误时触发 `ResponseContractError` 导致守护进程崩溃
- **验证状态**：已实测复现（沙箱内）
- **位置**：`xbit/src/xbit/agent/stdio.py:39-41, 50-52, 148-150`、`xbit/src/xbit/format.py:148-154`
- **根因**：`_validate_request` 直接把非字符串 `method`/`state` 放入 `EvalError` 详情，随后 `validate_response()` 断言其必须为 `str` 抛出未捕获 `ResponseContractError`。
- **复现与实测结果**：向 `xbit.agent.stdio.serve()` 输入 `{"method": 123, "params": {}}\n`，实测直接抛出 `ResponseContractError: $.error.details.method: expected str`。
- **修复建议**：将非字符串输入序列化/格式化为字符串后再写入 `error.details`，并在 `serve()` 顶层兜底。

#### [P0-22] `[xsva]` 词法器将普通信号 `stable`/`rose`/`fell`/`past` 误判为系统函数，且不处理字符串字面量导致 `"/*"` 吞掉后续整份文件
- **验证状态**：已实测复现（沙箱内）
- **位置**：`xsva/xsva/parser/scanner.py:178-196, 208-218, 252-361`
- **根因**：`_scan_ident_or_keyword` 对不带 `$` 的普通标识符拼接 `"$" + text` 查 `_SYS_FUNCS`；`Scanner` 未识别 `"..."` 字符串字面量，字符串内 `/*` 进入块注释跳过逻辑吞掉文件剩余内容。
- **复现与实测结果**：
  - `Scanner("property p; @(posedge clk) stable |-> rose; endproperty")` 实测产出 `[('SYS_STABLE', '$stable'), ('SYS_ROSE', '$rose')]`。
  - 含 `initial $display("/* fake"); property p_real; @(posedge clk) a |-> b; endproperty` 的输入，实测 `parse_file()` 返回 `0` 个 property。
- **修复建议**：仅 `$` 开头标识符匹配系统函数；在 `Scanner` 中增加带转义处理的双引号字符串词法规则。

#### [P0-23] `[xentry]` 多处错误详情传入空字符串或非字符串，触发 `ResponseContractError` 使 CLI 崩溃
- **验证状态**：已实测复现（沙箱内）
- **位置**：`xentry/src/xentry/config.py:45, 78, 95, 97, 110`、`fragments.py:56`、`api.py:22`、`contracts.py:224-235`
- **根因**：`contracts.py` 要求 `error.details` 中所有字符串值非空，但多处直接透传用户输入（如缺 `name` 时传 `field=""`），导致 `error_response()` 内 `validate_response()` 抛出未捕获异常。
- **复现与实测结果**：向 `validate_entry` 传入缺 `name` 字段 `{"type": "u8"}` 并调用 `error_response()`，实测抛出 `ResponseContractError: $.error.details.field: expected non-empty string`。
- **修复建议**：错误详情构造前剔除空串或替换为占位符（如 `"<missing>"`），并对非 `str` 值统一做安全转换。

#### [P0-24] `[xloc]` SV `json_escape` 有符号 `byte`→`int` 判断导致 UTF-8 非 ASCII 路径写出非法 JSON `\uffffffXX`
- **验证状态**：源码复核
- **位置**：`xloc/sv/xloc_report_server.sv:12-35`（`json_escape`）
- **根因**：SV `string::getc(i)` 返回有符号 `byte`（`-128..127`），赋给 `int ch` 后非 ASCII 字节（`>= 0x80`）符号扩展为负数，命中 `if (ch < 8'h20)` 分支输出 `$sformatf("\\u%04x", ch)` -> `\uffffffXX`（违反 RFC 8259），导致 `mapfile.py` 报 `MAP_INVALID_JSON`。
- **修复建议**：将 `ch` 声明为 `byte unsigned` 或 `int unsigned ch = s.getc(i) & 8'hff;`。

---

### F. `testinfra` 与 `skills`

#### [P0-25] `FixtureStore.affected_fixture_ids()` 用 `fnmatch` 匹配 `**/` 并漏检 `probes`/注册表，导致 `--xverif-fixture-validation --xverif-changed` 静默假绿
- **验证状态**：已实测复现（沙箱内）
- **位置**：`testinfra/xverif_test/fixtures.py:275-292`（对比 `_source_files`: L294-311）
- **根因**：`_source_files` 用 `Path.glob` 支持 `**/` 匹配零级子目录并纳入 `spec.probes` 文件，而 `affected_fixture_ids` 用 `fnmatch`（零级子目录缺 `/` 返回 `False`）且忽略 `probes`、`fixtures.v1.yaml`、`interpreters.py`。
- **复现与实测结果**：对全仓 `_source_files(spec)` 返回的所有文件逐一调用 `store.affected_fixture_ids([rel])`，实测 **90 个**文件被漏报（含 29 个核心 RTL/TB/C++ 源文件及 `probe_fixture.py`）。
- **修复建议**：直接复用 `_source_files(spec)` 路径集合反查（或用 `PurePath.full_match` / `glob` 结果交集），并将 `fixtures.v1.yaml` 与 `interpreters.py` 纳入全局失效触发。

#### [P0-26] 多个 Fixture 指纹漏算关键构建源码与工具链环境变量，修改依赖后静默命中陈旧缓存
- **验证状态**：源码复核
- **位置**：`testinfra/fixtures.v1.yaml:303-316, 367-381, 405-435, 503-515, 562-575`
- **根因**：`xdebug.active_trace_phase4` 漏算 `composite/chain_dut.sv`；`active_trace_runner` 漏算 `mk/*.mk`、`compat.h`、`unique_resource.h`；`stream_differential_tool` 漏算 `mk/*.mk`、`check_npi_toolchain.py`；`apb_vip`/`axi_vip` 的 `tool_env` 漏算 `VCS_HOME`/`DESIGNWARE_HOME`/`SVT_AMBA_VIP_HOME`/`SVT_COMMON_HOME`。
- **修复建议**：补齐各 fixture 的 `extra_inputs` 与 `tool_env`，并增加静态校验比对 builder Makefile 依赖与 `fixtures.v1.yaml`。

#### [P0-27] `x-npi` 下降沿采样在窗口起点 `clock==1` 或恰为下降沿时静默丢失首个 negedge
- **验证状态**：源码复核
- **位置**：`skills/x-npi/scripts/x_npi/wave.py:132-164, 243-257`（`EdgeSampleScan._iter_negedge_bulk`）
- **根因**：`iter_signal_changes` 丢弃 `t < begin` 的初态且 `_iter_negedge_bulk` 将 `prev` 初始化为 `None`（对比 `_iter_posedge_grouped` L263 显式在 `begin - 1` 读取初态），导致起点已为 `1` 时首个 `1->0` 下降沿被静默吞掉。
- **修复建议**：在 `begin > 0` 时像 `_iter_posedge_grouped` 一样先读取 `begin - 1` 的时钟值初始化 `prev`。

#### [P0-28] `x-npi` `_walk_functional()` 为非 `::` 实例级 covergroup 下的 `coverpoint`/`cross` 算出空 `scope=""`，容器排除必报 `TARGET_MISSING`
- **验证状态**：已实测复现（沙箱内）
- **位置**：`skills/x-npi/scripts/x_npi/coverage.py:725-749, 775-783`（`_walk_functional`、`_functional_group_identity`）
- **根因**：遍历子级 `coverpoint`/`cross` 时把子节点 `full_name`（如 `top.u_dut.cg_bus.cp_mode`）传给 `_functional_group_identity("cg_bus", full_name)`，因不以 `.cg_bus` 结尾落入兜底返回 `("", "cg_bus")`。
- **复现与实测结果**：实测 `_functional_group_identity("cg_bus", "top.u_dut.cg_bus.cp_mode")` 返回 `('', 'cg_bus')`。
- **修复建议**：在遍历到 `npiCovCovergroup` 时将解析出的 `(scope, group)` 存入 `_WalkContext`，子级直接复用。

---

## 三、P1 级问题（高危可靠性、并发、安全与合同缺陷）

### A. `xdebug` 核心引擎与基础运行时

1. **[P1-01][已实测复现] `EngineAdapter::invoke` 在 `exit_code != 0 && !stderr_text.empty()` 时不解析 `stdout`，吞掉合法 JSON 错误响应**
   - 位置：`xdebug/src/backend/engine_adapter.cpp:158-171`
   - 实测：使日志目录只读触发 `action_log` 向 stderr 输出降级警告后，对正常应返回 `SIGNAL_NOT_FOUND`（`recoverable: True`）的 `value.at` 请求，实测被篡改为 `INTERNAL_ENGINE_FAILED`（`recoverable: False`）。
   - 建议：先尝试解析 `stdout_text` 为结构化 JSON 响应，仅在 `stdout` 无合法 JSON 响应时才按非零退出 + `stderr` 报 `INTERNAL_ENGINE_FAILED`。

2. **[P1-02][已实测复现] `Dispatcher::handle_batch` 未校验子请求 `limits.timeout_ms` 类型炸掉整批，且嵌套 `batch` 无深度限制**
   - 位置：`xdebug/src/api/dispatcher.cpp:1286-1330, 2216-2235`
   - 实测：发送带外层 `limits.timeout_ms: 5000`、`mode: "continue_on_error"` 与子请求 `limits.timeout_ms: "bad"` 的 `batch`，实测整批返回顶层 `INTERNAL_ERROR`（`request dispatch failed`）而非子项 `INVALID_REQUEST`。
   - 建议：校验 `child_limits["timeout_ms"].is_number_integer()` 与范围后再取用，并对嵌套 `batch` 加深度上限（如 4）。

3. **[P1-03][源码复核] `xdebug` 主进程与 `engine_query` 未忽略 `SIGPIPE`，`ProcessRunner` 在 `POLLERR` 仍写管道且子进程退出后禁用超时检测**
   - 位置：`xdebug/src/core/process/process_runner.cpp:115-141, 168-179`、`xdebug/src/main.cpp:345-447`、`xdebug/src/core/session/transport_common.h:103`
   - 根因：仅 `server.cpp` 忽略了 `SIGPIPE`，主程序/stdio-loop 向早退子进程写 stdin 或向断连引擎写大请求可被 `SIGPIPE` 直接击杀；直接子进程退出后若脱离进程组的孙进程仍持 stdout/stderr 管道，`if (!child_exited && ...)` 失效导致永久挂死。
   - 建议：进程入口统一 `signal(SIGPIPE, SIG_IGN)`，socket 写加 `MSG_NOSIGNAL`；`POLLERR`/`POLLHUP` 直接关闭 `stdin_pipe`；超时检查覆盖子进程退出后的管道排空阶段。

4. **[P1-04][源码复核] 近期 UDS 修复（`5a338d71`、`c18ab8d2`）残留 `/tmp` 占坑 DoS 与客户端 `sun_path` 静默截断**
   - 位置：`xdebug/src/core/common/path_utils.cpp:24-37`、`xdebug/src/core/session/transport_common.h:258-332`
   - 根因：回退 `/tmp` 时未建属主 `0700` 子目录（可被同机其他用户预占可预测 socket 路径导致 `EPERM`/`EADDRINUSE`）；客户端 `connect_uds` 仍用 `strncpy` 静默截断超长路径；非阻塞 `connect()` 缺 `EINTR` 处理。
   - 建议：回退路径置于 `$TMPDIR/xdebug-<uid>/`（校验属主与 `0700` 权限，防 symlink）；客户端补齐 `sun_path` 长度校验与 `EINTR` 等待 `POLLOUT`。

5. **[P1-05][源码复核] `parse_user_logic_literal` 无位宽上限（2 GiB OOM）、八进制静默变十六进制、4-state 高位填 0**
   - 位置：`xdebug/src/core/value/logic_value.cpp:137-146, 224-249, 349-365`
   - 根因：`std::atoi` 无上限（`"2147483647'h1"` 触发 ~2 GiB 字符串分配）；`from_body` `else` 分支把八进制 `"8'o10"` 与任意非法进制都当 hex 解析；`apply_width` 对 MSB `x`/`z` 填 `'0'`；空主体/非法前缀静默接受。
   - 建议：限制最大位宽、显式实现 `'o'` 并拒绝非法进制与非法位宽前缀、按 IEEE 1800 扩展 `x`/`z`。

6. **[P1-06][源码复核] `file_exchange.cpp` 未保护 JSON `type_error` 可崩溃 file-transport 引擎，且临时名微秒碰撞无重试**
   - 位置：`xdebug/src/core/transport/file_exchange.cpp:220-244, 329-335, 454-456, 590`
   - 根因：`validate_request_wrapper`/`file_exchange_scan_stale_claims`/`file_exchange_send_request` 直接 `.value("version"/"id", std::string())` 未检 `is_string()`；`atomic_write_json_file_ex` 仅用 `pid + 微秒` + `O_EXCL` 无单调计数器，同微秒连写必 `EEXIST`。
   - 建议：安全读取字段并捕获类型异常；临时名加入 `std::atomic<uint64_t>` 序列号。

### B. `xdebug` Actions、协议重建与 Schema 工具链

7. **[P1-07][已实测复现] AXI `AxPROT[0]` `privileged` 语义完全反转；APB 默认 `security_bit=0` 错读特权位而非安全位**
   - 位置：`xdebug/src/waveform/axi/axi_transaction_json.cpp:27-31`、`xdebug/src/waveform/apb/apb_config.h:24-26`、`apb_manager.cpp:106-107`、`xdebug/specs/action_contracts.py:179`
   - 实测：`axi_vip` 中 `awprot = 3'h5`（bit0=1，AMBA AXI4 为 Privileged）事务在 `axi.query` 中被输出为 `"privileged": "unprivileged"`；APB4/5 规范中 `PPROT[1]` 才是安全位（`PPROT[0]` 为特权位），默认值 `0` 读错位。
   - 建议：修正 `axi_transaction_json.cpp:29-30` 映射（`Yes -> "privileged"`, `No -> "unprivileged"`）；将 APB 默认 `security_bit` 修正为 `1`（若需兼容历史行为请显式迁移与公告）。

8. **[P1-08][已实测复现] `sync_runtime_request_schemas.py` 收集顺序导致旧 Schema 遮蔽源定义，10 个时钟采样 Action 丢失 `args.edge` 的 `enum`/`default`**
   - 位置：`xdebug/tools/sync_runtime_request_schemas.py:118, 1190-1225`
   - 实测：`value.at.request.schema.json` 中 `args.edge` 退化为裸 `{"type": "string"}`；向宿主机 `value.at` 传入 `"edge": "bogus"` 直接通过 schema 校验进入 handler。
   - 建议：反转为优先以 `ADDITIONAL_ARG_SCHEMAS` 等源码合同定义作为权威来源，禁止旧生成产物覆盖源定义。

9. **[P1-09][已实测复现] `signal.statistics` 无 clock 模式对默认 hex 值调用 `expr_bits_only`，将 `2..9`/`a..f` 误判为低电平**
   - 位置：`xdebug/src/waveform/server/service/signal_analysis.cpp:1035-1058`
   - 实测：对 `ai_complex_top.sig_a`（`0ns: 8'h00`, `55ns: 8'h11`, `65ns: 8'h22`）执行无 clock `signal.statistics`，`65ns` 变为非零 `8'h22` 却被误判为下降沿（`last_fall_time: "65ns"`）。
   - 建议：按二进制位展开（或解析完整 hex 字符是否含非 `'0'` 确定位）而非调用 `expr_bits_only`。

10. **[P1-10][已核实 Schema + 源码复核] `event.export` 静默忽略 `args.reset`、`expr.eval_at` 静默忽略 `args.time_range`**
    - 位置：`xdebug/src/engine/service/actions/waveform/event_export.cpp:39-42, 98-160, 376-388`、`xdebug/src/waveform/server/service/signal_analysis.cpp:681-817`
    - 根因：两处公开 request schema 均已暴露对应参数（已核实 `event.export` 含 `args.reset`、`expr.eval_at` 含 `args.time_range`），但 handler 从未读取，违反"公共参数不得接受后静默忽略"规则；`event_export.cpp` 另存在位宽丢失与 `returned_count` 自相矛盾。
    - 建议：`event.export` 补齐 `args.reset` 解析（对齐 `event_find.cpp`）；`expr.eval_at` 实现 `time_range` 约束或从公开 schema 删除。

11. **[P1-11][源码复核] `StreamAnalyzer` / `stream_expr` 多项语义缺陷：packet 漏过滤 `channel`、>63 bit 比较恒为 `x`、复位不截断 packet**
    - 位置：`xdebug/src/waveform/stream/stream_analyzer.cpp:529-545, 581-624, 755-790`、`xdebug/src/engine/service/actions/stream/stream_query.cpp:539-577`、`xdebug/src/waveform/stream/stream_expr.cpp:96-105, 196-207`
    - 根因：仅传 `args.channel` 无 `args.filter` 时 `finish_packet` 跳过 channel 过滤且 `transfer_window` 误报 `response_truncated: true`；`unsigned_value` 拒 `> 63 bit`（含 64-bit 总线）使比较静默返回 `x`；复位期仍计入 stall 且不截断在途包；窗口中段起始丢中间 beat。
    - 建议：解耦 `channel` 过滤与 `filter.enabled`；大位宽比较改为任意位宽逻辑向量比较；复位断言时清空在途 packet 并排除 stall。

12. **[P1-12][源码复核] `protocol.handshake.inspect` 漏检所有 1-cycle stall 握手拍数据篡改；`axi.channel_stall` 跨空闲期拼接虚假长停顿**
    - 位置：`xdebug/src/waveform/server/service/signal_inspect.cpp:491-516`、`xdebug/src/waveform/server/service/query_actions.cpp:448-490`
    - 根因：`handshake.inspect` 在 `valid && ready` 拍直接清 `in_stall = false` 未与 `stall_data` 对比；`axi.channel_stall` 忽略 `cfg.reset` 且 `VALID=0/X/Z` 时不清零 `stall_cycles`。
    - 建议：握手拍与 `stall_data` 比对后再清状态；`axi.channel_stall` 纳入 `cfg.reset` 并在 `VALID != 1` 时收口并清零当前 stall。

13. **[P1-13][源码复核] `axi.analysis` 负延迟转无符号 UB、`axi/apb_manager` `security_bit` 未校验类型、`ControlDepTracer` 嵌套丢失外层条件**
    - 位置：`xdebug/src/waveform/axi/axi_analyzer.cpp:879, 906`、`axi_analysis.cpp:42-47`、`axi_manager.cpp:196-197`、`apb_manager.cpp:106-107`、`xdebug/src/design/control_dep/control_dep.cpp:153-255, 464-550`
    - 建议：延迟计算下界钳位为 0 并用整数运算避免 `double` 精度丢失与 UB；`security_bit` 校验整型及合法范围并捕获解析异常；`ControlDepTracer` 改为维护控制条件栈。

### C. `xcov`

14. **[P1-14][已实测复现] C++ `validate_stdio_request` 类型异常绕过 & `run_manifest` 目录触发 `std::bad_alloc`**
    - 位置：`xcov/src/api/schema.cpp:523`、`xcov/src/core/run_manifest.cpp:31-48`
    - 实测：`xcov/bin/xcov --stdio-loop` 传 `{"api_version":"xcov.v1","action":"bogus.action","request_id":123}` 返 `INTERNAL_ERROR`（`type_error.302`）；`--json -` 传 `"run_manifest": "/tmp"` 返 `INTERNAL_ERROR`（`std::bad_alloc`）。
    - 建议：安全提取 `request_id`；读取文件前用 `fstat` 校验 `S_ISREG` 并限制最大字节数。

15. **[P1-15][已实测复现] Python `code_export.py` 遇 `ASSERT` 列报 `KeyError`，无源文件时 `_line_groups` 报 `IndexError`**
    - 位置：`xcov/xcov/code_export.py:51-57, 509-510`
    - 实测：传入含 `SCORE LINE ASSERT` 表的文本调用 `_instance_has_no_self_metric` 直接抛出 `KeyError: 'ASSERT'`。
    - 建议：`aliases.get(name)` 容忍未知/额外列（并补充 `ASSERT`/`GROUP`/`PATH`）；`_line_groups` 对 `gap["at"] is None` 走安全回退。

16. **[P1-16][源码复核] `xcov` 排除逻辑、UCAPI/PyNPI 句柄泄漏与 scope 串扰汇总**
    - 位置：`xcov/src/actions/dispatch.cpp:2306-2316, 2457, 2602-2604, 3589-3638`、`xcov/src/coverage/ucapi_backend.cpp:1515-1538, 1759, 2095-2097, 2265-2297, 2855-2981`、`xcov/xcov/backend.py:1298-1990, 2116, 2281-2284`、`xcov/xcov/actions.py:756-788, 1158-1198, 1680-1697, 1972-2015`
    - 关键点：C++ `exclude.add(exports=...)` 双边沿 toggle 漏排第二边沿；`set_toggle_edge` 子串匹配误排其他信号；`exclude_functional`/`find_leaf_by_locator` 异常或命中时泄漏 UCAPI 句柄、`set_exclusion` 未判空 release `region`；`exclude_line` 严格模式多语句半写入未回滚；EL `ANNOTATION` 未转义 `"`/`\`；`action_csv_compile` 漏 `"Fsm "`/`"State "`；Python `startswith(scope)` 缺 `.` 边界导致兄弟 scope 串扰、unpinned locator 缺 metric 层级与异常路径句柄泄漏、`actions.py` 临时目录泄漏与回滚状态不一致。

### D. `xverif_mcp` / `xverif_loop` / `mcp_ssh` / 工具

17. **[P1-17][已实测复现] `xsva` Adapter 超时错误字段白名单缺失 4 键，导致所有 `xsva` 超时被篡改为 `INVALID_TOOL_RESPONSE`**
    - 位置：`xverif_mcp/src/xverif_mcp/adapters/xsva.py:23, 36-38, 64-71`
    - 实测：`_validate_json_result(tool_timeout("xsva", 10.0), "list")` 返回 `{"ok": False, "error": {"code": "INVALID_TOOL_RESPONSE", ...}}`。
    - 建议：补齐 `stdout_present`/`stderr_present`/`stdout_length`/`stderr_length` 或共享统一常量定义。

18. **[P1-18][已实测复现] `xverif_batch` `_execute_one` 吞掉 JSON 合同错误且将默认 `xout` 工具报错误判为 `ok=True`**
    - 位置：`xverif_mcp/src/xverif_mcp/server.py:500-515`
    - 实测：`_execute_one("xverif_bit_convert", {"value": "NOT_VALID"})` 收到 `@xbit.error.v1\n\ncode: PARSE_ERROR...`，却返回 `ok=True, err=None`。
    - 建议：将 JSON 校验移出 `except json.JSONDecodeError` 范围，并对 XOUT 响应识别 `.error.` / `error:` 节头判定 `ok=False`。

19. **[P1-19][已实测部分+源码复核] `mcp_ssh` `_Upstream` 存在建连挂死无法取消与 `BrokenResourceError` 逃逸**
    - 位置：`xverif_mcp/src/mcp_ssh/bridge.py:96-156`
    - 实测：`anyio` 接收端关闭后 `await send.send(None)` 抛出 `BrokenResourceError`（非 `ClosedResourceError`），逃逸跳过 `self._error` 与远端 stderr 诊断；且 `aclose()` 未调用 `task_group.cancel_scope.cancel()`，卡在 `initialize()` 时永久挂死泄漏 `ssh`。
    - 建议：`suppress` 纳入 `anyio.BrokenResourceError`；`aclose()` 先取消 `task_group.cancel_scope`（带超时）并给 `initialize()` 加连接超时。

20. **[P1-20][源码复核] 近期信号修复（`95b031f3`）遗留 `LoopWrapperServer` 清理期信号盲区与 Watchdog 日志锁自死锁**
    - 位置：`xverif_mcp/src/xverif_loop/wrapper.py:762-808, 880-891, 938-941`
    - 根因：进入 `_shutdown_cleanup()` 后不再检查 `_signal_number`，卡死时收 `SIGTERM` 不启 watchdog；watchdog 线程在 `os._exit()` 前同步拿 `StructuredLogger._write_lock`，日志阻塞时永不到达 `os._exit()`。
    - 建议：清理期启动有界 watchdog，且 watchdog 日志写入放入独立 daemon 短超时线程（对齐 `server.py:136-148`）。

21. **[P1-21][源码复核] `JsonlProcess` 存在子进程退出丢尾部响应竞态与非 UTF-8 `stderr` 杀读线程死锁**
    - 位置：`xverif_mcp/src/xverif_loop/lsf/protocol.py:157-166, 293-332, 420-439`
    - 建议：先排空 `stdout_queue`（等待 `_stdout_thread` 短 join）再判定进程退出错误；打开管道统一设置 `errors="replace"`。

22. **[P1-22][源码复核] `sync_agent_env.py` 无过滤全量明文 `0644` 落盘 `os.environ` 凭据，且 TOML key 含 `=` 解析失败**
    - 位置：`sync_agent_env.py:46-47, 62-78, 193, 201-233`
    - 建议：复用敏感变量过滤表（排除 `KEY`/`TOKEN`/`SECRET`/`PASSWORD`/`AUTH`/`CRED`/`COOKIE`/`BASH_FUNC_*`），采用 `0600` 原子写，修正带引号 TOML key 切分逻辑。

### E. 五大基础工具库

23. **[P1-23][已实测复现] `[xbit]` `eval --state 4` 序列化必失败、有符号按位/重塑违背 SV 语义、非法数字抛裸 `ValueError`**
    - 位置：`xbit/src/xbit/format.py:160-162`、`ops.py:179-195`、`eval.py:261-271, 299-302`、`cli.py:45-51`、`literal.py:8-10, 48-58`
    - 实测：`success("eval", result=parse_value("4'bx", state="4state"))` 抛 `FourStateUnsupported`；`eval_expr("4'sb1111 & 8'sb11111111")` 得 `("8'hf", False, 15)`；`parse_input("4'shf", width=8, signed=None)` 得 `("8'shf", True, 15)`；`parse_value("8'b12")` 抛裸 `ValueError`；`parse_value("8'b_")` 静默返回 `0`。

24. **[P1-24][已实测复现] `[xsva]` `|=` 吞字符、数字下划线拆出伪信号、立即断言崩溃、`[*]` 变 `[*0]`、JSON 丢 `requirement`、空参数崩溃与 lowering 语义错误**
    - 位置：`xsva/xsva/parser/scanner.py:225-250, 276-294`、`property_parser.py:39-42, 135-238`、`sequence_parser.py:335-365`、`lower/sequence_to_timeline.py:57-88, 157-209, 351-428, 786-794`、`lint/local_var.py:13-27`、`cli.py:71-85, 274, 410-427, 500-519`
    - 实测：`a |= b` 变成 `a | b`；`32'hdead_beef` 拆出 `IDENT('_beef')`；`assert (x == 1);` 抛 `ValueError`；`b[*]` 解析为 `REPEAT(0, 0, unbounded=False)`；`xsva explain --json` 输出 `requirement: ""`；`--property ""` 抛 `ResponseContractError`。

25. **[P1-25][已实测复现] `[xentry]` `bits` 前导零/空白通过校验却在 `explain`/`decode` 崩溃；手写 YAML 解析器多处边界错误**
    - 位置：`xentry/src/xentry/config.py:40-50, 119-125, 157-236`、`contracts.py:62-69`
    - 实测：`bits: "[07:00]"` 时 `validate_entry` 返回 `ok: True`，而 `explain_config` 抛 `ResponseContractError: $.fields[0].bits: expected canonical [msb:lsb]`；`load_config_text('name: "\n')` 返回 `{'name': ''}`。

26. **[P1-26][已实测复现] `[xwaveform]` 空信号 `row_count==0` 调 `np.memmap` 崩溃，≥1024-bit 信号求均值抛 `OverflowError`，高位填充未掩码**
    - 位置：`xwaveform/src/xwaveform/loader.py:41-55`、`xwaveform/src/xwaveform/render.py:30-40, 58, 87-105`
    - 实测：`row_count=0` 抛 `ValueError: cannot mmap an empty file`；1088-bit 全 1 `SignalData` 调 `_stats_for` 抛 `OverflowError: int too large to convert to float`。

27. **[P1-27][源码复核] `[xloc]` `set_map_path` 切侧车不清空 `static loc_cache` 丢映射；Neovim `M.gf` 忽略光标列、越界崩溃与 `mtime` 丢精度**
    - 位置：`xloc/sv/xloc_report_server.sv:6-8, 37-65`、`xloc/nvim/lua/xloc/init.lua:15-33, 44-57, 214-216`

### F. `testinfra` 与 `skills`

28. **[P1-28][源码复核] `testinfra` 过期锁误删活跃锁、builder 超时泄漏子进程组、`catalog.v1.yaml` 漏声明 `fixtures`/`npi`、`requires_host` 误升级 `optional` suite**
    - 位置：`testinfra/xverif_test/fixtures.py:192-204, 268-269, 328-380`、`testinfra/catalog.v1.yaml:115-159, 657-681, 1035-1047`、`testinfra/xverif_test/plugin.py:215-223`

29. **[P1-29][已实测复现] `validate_xwiki.py` 未忽略 `.git/` 隐藏目录，任何 Git 托管的 xwiki 必然校验失败**
    - 位置：`skills/xwiki/scripts/validate_xwiki.py:26, 368-384, 427-448`
    - 实测：对 `init_xwiki.py` 初始化并 `git init` 后的目录运行 `validate_xwiki.py`，返回 `exit 1` 并报 6 条 `.git/*` 的 `DIR_INDEX_LOG_MISSING` 错误。

30. **[P1-30][已实测复现] `x_npi/urg.py` 先 `Path.resolve()` 再 `is_symlink()` 导致 symlink 防护失效，且 `REQUIRED_ARTIFACTS` 拒绝纯代码/纯功能 VDB**
    - 位置：`skills/x-npi/scripts/x_npi/urg.py:19-22, 133-141, 180-186`
    - 实测：symlink 经 `resolve(strict=True)` 后 `is_symlink()` 恒为 `False`；悬空 symlink 指向外部目标也可绕过 `report.exists() or report.is_symlink()`。

31. **[P1-31][已实测复现] `skills/xverif` 与 `skills/x-npi` 硬性 Schema/CLI 合同漂移**
    - 位置：`skills/xverif/references/xdebug/json-api.md:15`、`rc-generate.md:211, 214-215, 228`、`capabilities/xdebug.md:50-54`、`skills/x-npi/ucapi/SKILL.md:77-79`（及 `probe_functional.cpp:1911` 缺 `argc < 4` 检查 UB）、`skills/x-npi/references/protocol-patterns.md:49-50`
    - 实测：已核实 `nwave.rc.generate.request.schema.json` 中 `args.output` 仅允许 `["path"]` 且 `additionalProperties: false`（拒绝文档给出的 `verbose: true`），`response.schema.json` 中 `summary` 已无 `rc_path`/`expr_signal_count`/`marker_count`。

---

## 四、P2 级问题汇总（边界健壮性、次要漂移与工程清理）

1. **[P2-01] `xdebug` 基础设施次要隐患**
   - `xdebug/src/engine/session/session_registry.cpp:327`：`futimens(fd, times) == 0 && close(fd) == 0` 在 `futimens` 失败时短路泄漏 fd。
   - `xdebug/src/core/session/transport_common.h:58-79`：`wait_for_socket` 仅返 `POLLHUP` 时错报 `EIO` 而非 `EndOfFile`。
   - `xdebug/src/core/diagnostic_error.h:13-33`、`action_log.cpp:384-387`：敏感脱敏遗漏 `transport_auth_token`/`auth_token`。
   - `xdebug/src/api/stdio_loop.cpp:267`：仍用无界 `std::getline`（与 `xcov` 加固不一致）。
   - `xdebug/src/engine/server.cpp:1195, 1261-1269, 1278`：`g_srv_fd` 未设非阻塞、`AUTH_FAILED` 续命 `last_active`、TCP 路径误 `unlink(g_sock_path)`。
   - `unique_resource.h:18-43`（默认 `T()` 与移动赋值顺序风险）、`action_log.cpp:201-209`（`write` 缺 `EINTR`）、`env_config.cpp:206, 238`（`XDEBUG_LOG_MAX_FILES` 无上限 / `timeout_sec * 10` 有符号溢出）、`main.cpp:269-298`（`run_redacted_log_bundle` 临时目录未清理）。

2. **[P2-02] `xdebug` 协议与工具链次要边界**
   - `axi_attribute_facts.h:22-52`：`crosses_4kb` 未区分 `FIXED`/`WRAP` 与非对齐起始地址对齐，且拒 `AxSIZE=7` (128B)。
   - `axi_analyzer.cpp:125-141`、`apb_analyzer.cpp:48-54`：`parse_hex_value` 未检查 `strtoull` 尾部字符与 `ERANGE`，含 X/Z 或 >64-bit 地址错索引。
   - `signal_inspect.cpp:165, 179, 346-347`、`signal_analysis.cpp:1046-1231`：以 `t == 0` 作未初始化哨兵，丢失 `t=0` 首次高电平/跳变；`signal_inspect.cpp:628, 662, 729-736` 对合成 `changes[0]` 误报 glitch 且缺 `contains` 守卫；L303-336 `summary` 模式完整性字段自相矛盾。
   - `active_trace_service.cpp:636-656, 829-845`（`alias_node` 漏加父边、子模块输入误判）、`active_trace_chain.cpp:272-275`（空 `activeTime` 误计 `temporal_boundaries`）；`scope_list.cpp:204-218, 494-508`（`merged` 强求两边存在且 design-only 标 `queryable: true`）；`axi_analyzer.cpp:1018-1036, 1230-1236` & `axi_transaction_tracker.cpp:252-255`（截断偏置、`first_nonzero_time` 忽略方向、reset 未采样）。
   - `xdebug/tools/minimal_example.py:153-155`（已实测 `minItems=3` 仅生成 1 元素 `['example']`）；`config_support.cpp:275-290` 接受空切片 `"sig[:]"`.

3. **[P2-03] `xcov` 跨后端合同漂移与次要边界**
   - C++ 与 Python 后端在 `exclude.csv.validate`、`exclude.csv.format`、`exclude.remove` 原子回滚、未知 `scope` 错误码、`XVERIF_XCOV_EXPORT_ROOTS=""`、`action_csv_apply`/`export`、`action_export` 提前建目录等 8 处存在语义漂移。
   - `ucapi_backend.cpp:649-657, 514-520`：`assert_totals` 未过滤已排除断言；`refresh_functional_scope_metrics` 硬编码 `"top"`。
   - `csv_parser.cpp:110-162`（CRLF 数据行尾列残留 `\r`）、`el_parser.cpp:633-728`（跨 section 扫描）、`urg_runner.py:440, 562, 686`（缺 `errors="replace"`）、`backend.py:1871`（子进程无 timeout）、`logging.cpp:64-65`（`session_id` 未净化）。

4. **[P2-04] `xverif_mcp` / `xverif_loop` 次要配置与契约缺口**
   - Slurm 退出预算忽略 `scancel_timeout_sec`（`server.py:92-99`、`wrapper.py:749-760`）。
   - `LoopWrapperService` `cov.session.close` 未暴露也不透传 `confirm_discard_reasons`（已实测 `optional: {}`）。
   - `xverif_loop/env_config.py:38, 199-206` 敏感变量过滤滞后于 `mcp_ssh/config.py`（已实测 `XVERIF_API_KEY` 返回 `True`）。
   - `native_cli.py:246-257` 并发启动指纹不匹配关停后未重启且匹配分支未 `wait()`；`xdebug_errors.py:56-58` 生成非法顶层 `output`（已实测）；`xverif_mcp/tools/test_actions.py:471-497` `--level L3` 不可达。

5. **[P2-05] 五大基础工具库次要边界**
   - `xsva`：`list`/`scan` 漏内联断言并误计形参 `property`、多局部变量/初值解析缺陷、非法 delay/repeat 抛 `ValueError`。
   - `xbit`：`&&`/`||`/`?:` 未短路、`align` 有符号翻转、`check` 读畸形文件报 `INTERNAL_ERROR`。
   - `xentry`：CLI 未捕获非 UTF-8 请求、XOUT 多告警重复打印 `warnings:` 标题。
   - `xloc`：`xout.py` 引用不存在键 `resolved_location_count`、Vim/Neovim 行号提取缺词边界。
   - `xwaveform`：`render` CLI 无结构化错误输出、窗口外样本右边界画伪沿、`compare.py` 不支持 `_` 与 `?`。

6. **[P2-06] `skills` 与 `testinfra` 次要问题**
   - `x-npi`：`coverage.py:102-127` test handles 泄漏、`container.py:75-77` 固定临时名先覆写 CSV 再编译、`coverage_summary.py:63-85` `--output` 计数失真、`wave.py:47-66` `time_in("1e3ns")` 错解析。
   - `testinfra`：`plugin.py:430-436` 单 owner 跳过 marker 检查、`454-457` 空 `items` 无法挂 command suite、`gates.py:53` `changed_paths` 漏 `D`（删除文件）、`plugin.py:32-35, 508-520` 全局状态未重置与 `rerun-failed` 未捕获文件异常。
   - `xwiki`：`init_xwiki.py:95, 109` `de/log.md` 与 `dv/log.md` `object_type` 错标、`validate_xwiki.py` 代码块误报链接/标题与 CRLF frontmatter 失败。
   - `skills/xverif`：`xcov.md` 引用已不存在的 `xverif-mcp` 且 `export.assert` 描述自相矛盾、`workflows/waveform-render.md:8` 漏必填 `--output`、`generate_references.py:25-26` 未转义单引号。

---

## 五、建议分批修复优先级

1. **第一批（数据正确性与守护进程崩溃 — 最高优）**：
   - `xdebug`：`P0-01`（`server.cpp` 崩溃）、`P0-02`（`.ndjson` 长度 8→7）、`P0-03`（`ClockSampleScanner` 重复路径冻结）、`P0-04`（`window.verify` 提前早退）、`P0-05`（`security="all"` 匹配 0）、`P0-06`（`event.analyzer` 字典序反转）、`P1-07`（AXI `privileged` / APB `security_bit`）。
   - `xcov`：`P0-07`（UCAPI double-free）、`P0-08`（`_exclude_csv_validate`）、`P0-09`（全零 branch mask）、`P0-10`（CSV round-trip）、`P0-11`（相对路径 symlink 与 `csv.format` 沙箱绕过）、`P0-12`（`gap_export` 硬编码 `top.`）。
2. **第二批（MCP 进程/作业泄漏、核心库静默错算与测试假绿）**：
   - `xverif_mcp`：`P0-13`、`P0-14`、`P0-15`、`P0-16`、`P1-17`、`P1-18`、`P1-19`、`P1-20`。
   - 五大基础库：`P0-17`~`P0-24`（`xbit` 优先级/符号位/OOM/4-state/stdio、`xsva` 词法器、`xentry` 错误契约、`xloc` UTF-8 JSON 转义）。
   - `testinfra` & `skills`：`P0-25`（`affected_fixture_ids` 漏报 90 文件）、`P0-26`（fixture 指纹漏算）、`P0-27`/`P0-28`（`x-npi` negedge 与 covergroup scope）。
3. **第三批（其余 P1 合同对齐与 P2 纵深加固）**：
   - `P1-01`~`P1-06`、`P1-08`~`P1-16`、`P1-21`~`P1-31` 及第四节 P2 清理项。

---

## 六、分批修复与全量回归验收跟踪表

全部 65 项审查发现（28 项 P0、31 项 P1、6 项 P2 聚合项）已按 9 个批次落地修复并通过全仓确定性回归门禁；全部 5 个 repo skill 已同步安装到 `$HOME/.codex/skills`、`$HOME/.claude/skills` 与 `$HOME/.gemini/config/skills` 并逐项通过 `diff -qr` 校验。

### 1. 批次提交总览

| 批次 | 提交 ID | 模块范围 | 覆盖问题编号 |
| --- | --- | --- | --- |
| Batch 1 | `761c711d` | `xdebug` 核心引擎与基础设施 | `P0-01`、`P0-02`、`P1-01`~`P1-06`、`P2-01` |
| Batch 2 | `d763c9f5` | `xdebug` Actions / 协议重建 / 波形分析 / Schema 工具链 | `P0-03`~`P0-06`、`P1-07`~`P1-13`、`P2-02` |
| Batch 3 | `bc79bd1f` | `xcov` C++ 引擎 | `P0-07`、`P0-11`、`P1-14`、`P1-16`（C++）、`P2-03`（C++） |
| Batch 4 | `ba2c394f` | `xcov` Python 后端与导出/排除逻辑 | `P0-08`~`P0-10`、`P0-12`、`P1-15`、`P1-16`（Python）、`P2-03`（Python） |
| Batch 5 | `007b63e9` | `xverif_mcp` / `xverif_loop` / `mcp_ssh` / `sync_agent_env.py` / `doc/agents/timeouts.md` | `P0-13`~`P0-16`、`P1-17`~`P1-22`、`P2-04` |
| Batch 6 | `96d5bf49` | `xbit` / `xentry` | `P0-17`~`P0-21`、`P0-23`、`P1-23`、`P1-25`、`P2-05`（`xbit`/`xentry`） |
| Batch 7 | `8a596f30` | `xsva` / `xloc` / `xwaveform` | `P0-22`、`P0-24`、`P1-24`、`P1-26`、`P1-27`、`P2-05`（`xsva`/`xloc`/`xwaveform`） |
| Batch 8 | `643285d6` | `testinfra` / `skills`（`x-npi`/`xwiki`/`xverif`）与策略合规 | `P0-25`~`P0-28`、`P1-28`~`P1-31`、`P2-06` |
| Batch 9a | `35a3bbaa` | `xdebug` `stream_analyzer.cpp` `analyze_legacy` 对拍对齐 | `P1-11`（`stream_differential` 对拍引擎同步） |

### 2. 逐项核对明细

#### P0（28 / 28 已修复）

| 编号 | 状态 | 提交 ID | 备注 |
| --- | --- | --- | --- |
| `P0-01` | 已修复 | `761c711d` | 校验 `action` 类型并在 server/file 请求顶层捕获异常 |
| `P0-02` | 已修复 | `761c711d` | `.ndjson` 扩展名长度由 8 修正为 7 |
| `P0-03` | 已修复 | `d763c9f5` | `ClockSampleScanner` `value_pos` 改为一对多映射 |
| `P0-04` | 已修复 | `d763c9f5` | `window.verify` 仅在无 `always`/`never` 时允许早退 |
| `P0-05` | 已修复 | `d763c9f5` | `protocol_statistics_filter` 补齐 `security="all"` 分支 |
| `P0-06` | 已修复 | `d763c9f5` | `event.analyzer` 有序比较先规范化再对齐位宽 |
| `P0-07` | 已修复 | `bc79bd1f` | 消除 `clear_exclusion_keys`/回滚路径 UCAPI 句柄 double-free/UAF 与去重泄漏 |
| `P0-08` | 已修复 | `ba2c394f` | 修复 `_exclude_csv_validate` 行号索引、`metric` 条件校验、非空 `source_file` 与 summary 返回 |
| `P0-09` | 已修复 | `ba2c394f` | 全零 `branch_mask` 统一纳入合法合同表示 |
| `P0-10` | 已修复 | `ba2c394f` | 规范断言 `assertion_kind` 与 toggle `bin` 导出并过 `_validate_row` |
| `P0-11` | 已修复 | `bc79bd1f` | `resolve_artifact_path` 相对路径校验 symlink 与 `\0`，`action_csv_format` 走路径沙箱 |
| `P0-12` | 已修复 | `ba2c394f` | `gap_export` 去除硬编码 `top.`/`top::` 并安全拆分层次 |
| `P0-13` | 已修复 | `007b63e9` | `_cleanup_stateful_sessions` 增加完成事件等待，防止 `SIGTERM` 提前 `os._exit` |
| `P0-14` | 已修复 | `007b63e9` | `close_all()` 对失败/在途/脏 reason 会话强制降级终止并清理 `_opening` 作业 |
| `P0-15` | 已修复 | `007b63e9` | `LoopWrapperServer.serve_forever` 修正监听 `OSError` 处理与退避退出 |
| `P0-16` | 已修复 | `007b63e9` | `_run_bkill`/`scancel` 幂等处理已结束作业，`close()` 持锁并清零 `self.handle` |
| `P0-17` | 已修复 | `96d5bf49` | 修正 `xbit` 后缀索引/切片优先级高于一元前缀运算符 |
| `P0-18` | 已修复 | `96d5bf49` | `BitVector.from_int` 为无位宽有符号正数保留符号位并同步 `test_sv_oracle.py` |
| `P0-19` | 已修复 | `96d5bf49` | `repeat` 使用有符号次数并限制总位宽，`shift` 超宽短路 |
| `P0-20` | 已修复 | `96d5bf49` | 补齐 4-state 十进制、MSB `x`/`z` 左扩展与非 4 倍数位宽 hex 序列化 |
| `P0-21` | 已修复 | `96d5bf49` | `xbit/agent/stdio` 非字符串错误详情安全转换并顶层兜底 |
| `P0-22` | 已修复 | `8a596f30` | `xsva` 词法器仅 `$` 前缀匹配系统函数，新增双引号字符串扫描 |
| `P0-23` | 已修复 | `96d5bf49` | `xentry` 错误详情清理空串与非字符串值 |
| `P0-24` | 已修复 | `8a596f30` | `xloc_report_server.sv` `json_escape` 使用无符号字节避免 UTF-8 非法转义 |
| `P0-25` | 已修复 | `643285d6` | `affected_fixture_ids` 支持 `**/` 零级通配、probe 脚本与 registry/interpreters 触发（0 漏报） |
| `P0-26` | 已修复 | `643285d6` | 补齐 `fixtures.v1.yaml` 5 处缺失构建输入与 VIP `tool_env` |
| `P0-27` | 已修复 | `643285d6` | `x_npi.wave` 下降沿扫描在 `begin - 1` 初始化时钟前值 |
| `P0-28` | 已修复 | `643285d6` | `x_npi.coverage` `_WalkContext` 保留 covergroup `(scope, group)` 供子级复用 |

#### P1（31 / 31 已修复）

| 编号 | 状态 | 提交 ID | 备注 |
| --- | --- | --- | --- |
| `P1-01` | 已修复 | `761c711d` | `EngineAdapter::invoke` 优先解析合法 JSON 错误响应 |
| `P1-02` | 已修复 | `761c711d` | `Dispatcher::handle_batch` 校验子项 `limits.timeout_ms` 并限制嵌套深度 |
| `P1-03` | 已修复 | `761c711d` | 主入口忽略 `SIGPIPE`、`MSG_NOSIGNAL`、`POLLERR/HUP` 关管道且超时覆盖排空阶段 |
| `P1-04` | 已修复 | `761c711d`、`643285d6` | UDS 回退 `0700` 属主目录（使用 POSIX `P_tmpdir`）、校验 `sun_path` 与 `EINTR` |
| `P1-05` | 已修复 | `761c711d` | `parse_user_logic_literal` 限制位宽上限、支持八进制并扩展 4-state MSB |
| `P1-06` | 已修复 | `761c711d` | `file_exchange.cpp` 保护 JSON 类型读取并为临时文件加单调原子序号 |
| `P1-07` | 已修复 | `d763c9f5` | 修正 AXI `AxPROT[0]` `privileged` 映射与 APB 默认 `security_bit=1` |
| `P1-08` | 已修复 | `d763c9f5` | `sync_runtime_request_schemas.py` 以源合同优先并重生成全部公开/内部 schema |
| `P1-09` | 已修复 | `d763c9f5` | `signal.statistics` 无 clock 模式完整展开 hex 位判断非零电平 |
| `P1-10` | 已修复 | `d763c9f5` | `event.export` 接入 `args.reset` 与位宽/计数一致；`expr.eval_at` 移除未支持 `time_range` 声明并同步 schema |
| `P1-11` | 已修复 | `d763c9f5`、`35a3bbaa` | `StreamAnalyzer`/`stream_expr`/`analyze_legacy` 修复 channel 过滤、>63-bit 比较、reset 与窗口起始语义 |
| `P1-12` | 已修复 | `d763c9f5` | `handshake.inspect` 握手拍校验 `stall_data`；`axi.channel_stall` 纳入 reset 并在 `VALID != 1` 清零 |
| `P1-13` | 已修复 | `d763c9f5` | `axi.analysis` 延迟下界钳位、`security_bit` 类型校验、`ControlDepTracer` 条件栈 |
| `P1-14` | 已修复 | `bc79bd1f` | `validate_stdio_request` 安全读取 `request_id`；`run_manifest` 校验 `S_ISREG` 与体积上限 |
| `P1-15` | 已修复 | `ba2c394f` | `code_export.py` 容忍额外/未知列并保护 `gap["at"] is None` |
| `P1-16` | 已修复 | `bc79bd1f`、`ba2c394f` | C++ 与 Python 后端双边沿 toggle、段边界匹配、EL 转义、句柄即时释放与回滚状态修复 |
| `P1-17` | 已修复 | `007b63e9` | `xsva` adapter 补齐超时错误字段白名单 |
| `P1-18` | 已修复 | `007b63e9`、`643285d6` | `xverif_batch` `_execute_one` 正确识别 JSON 合同错误与 XOUT 错误响应 |
| `P1-19` | 已修复 | `007b63e9` | `mcp_ssh` 捕获 `BrokenResourceError`、`aclose()` 取消任务组并限制建连超时 |
| `P1-20` | 已修复 | `007b63e9` | `LoopWrapperServer` 清理期信号 watchdog 与非阻塞日志线程 |
| `P1-21` | 已修复 | `007b63e9` | `JsonlProcess` 退出前排空 stdout 队列并设置管道 `errors="replace"` |
| `P1-22` | 已修复 | `007b63e9` | `sync_agent_env.py` 过滤敏感凭据、`0600` 原子写与带引号 TOML key 解析 |
| `P1-23` | 已修复 | `96d5bf49` | `xbit` 4-state `eval` 序列化、有符号按位/重塑与非法数字错误类型修复 |
| `P1-24` | 已修复 | `8a596f30` | `xsva` `|=`/下划线数字/立即断言/`[*]`/`[+]`/`requirement`/空参数与无 implication 降级修复 |
| `P1-25` | 已修复 | `96d5bf49` | `xentry` 规范 `bits` 校验与手写 YAML 解析边界修复 |
| `P1-26` | 已修复 | `8a596f30` | `xwaveform` 空信号 `row_count==0`、>=1024-bit 均值 `Decimal` 与高位掩码修复 |
| `P1-27` | 已修复 | `8a596f30` | `xloc` `set_map_path` 清空静态缓存；Neovim 按光标列定位、秒/纳秒 `mtime` 比较与行号钳位 |
| `P1-28` | 已修复 | `643285d6` | `testinfra` 过期锁 PID+token、builder 进程组超时、`catalog.v1.yaml` 补齐与 `requires_host` 过滤 |
| `P1-29` | 已修复 | `643285d6` | `validate_xwiki.py` 忽略 `.git` 等隐藏目录并去重缺失目录报告 |
| `P1-30` | 已修复 | `643285d6` | `x_npi/urg.py` 解析前拒 symlink 并放宽纯代码/纯功能 VDB 可选产物 |
| `P1-31` | 已修复 | `643285d6` | `skills/xverif` 与 `skills/x-npi` 文档/示例/`probe_functional.cpp` 对齐现行合同 |

#### P2（6 / 6 聚合项已处理）

| 编号 | 状态 | 提交 ID | 备注 |
| --- | --- | --- | --- |
| `P2-01` | 已修复 | `761c711d` | fd 泄漏、`POLLHUP` 分类、token 脱敏、有界行读、非阻塞 accept、TCP unlink、EINTR 与临时目录清理 |
| `P2-02` | 已修复 | `d763c9f5` | `crosses_4kb`/AxSIZE=7、`parse_hex_value`、t=0 哨兵、glitch/summary 完整性、active_trace/scope_list/axi 边界与 `minimal_example.py` |
| `P2-03` | 已修复（1 项按合同保留） | `bc79bd1f`、`ba2c394f` | 修复跨后端导出/校验/CRLF/EL 跨段/超时/日志净化与 `assert_totals`；其中 `refresh_functional_scope_metrics` 仅按 `"top"` 归因经 `test_functional_scope_attribution_edge` 确认为有意保持的 URG 对齐合同，已保留 |
| `P2-04` | 已修复 | `007b63e9` | Slurm 退出预算、`cov.session.close` `confirm_discard_reasons`、敏感过滤对齐、`native_cli` 重启、`xdebug_errors` 顶层 `output` 与 `--level L3` |
| `P2-05` | 已修复 | `96d5bf49`、`8a596f30` | 覆盖 `xbit`/`xentry`/`xsva`/`xloc`/`xwaveform` 全部次要边界与测试 |
| `P2-06` | 已修复 | `643285d6` | 覆盖 `x-npi`/`testinfra`/`xwiki`/`skills/xverif` 全部次要问题与测试 |

### 3. 最终验收结果

- **重建失效 Fixture（宿主机）**：`xloc.uvm`（9.5s，且 `nightly/xloc.uvm` 1 passed）、`xdebug.apb_vip`（53.1s）、`xdebug.axi_vip`（410.6s）、`xdebug.stream_differential_tool`（246.0s），均通过输出与语义探针校验。
- **全仓确定性回归（宿主机）**：`XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression -n auto -q` —— **2093 passed, 56 subtests passed, 0 failed**（耗时 643.76s）。
- **Skills 同步安装验收**：`make install-all-skill` 将 `x-npi`、`xsimdebug`、`xverif-admin`、`xverif`、`xwiki` 同步至 `$HOME/.codex/skills`、`$HOME/.claude/skills` 与 `$HOME/.gemini/config/skills`，逐 skill `diff -qr` 全部通过。
