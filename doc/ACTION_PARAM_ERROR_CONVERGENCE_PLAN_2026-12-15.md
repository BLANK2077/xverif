# Action 参数错误 P1 收尾与 P2 全部收敛计划

- 日期：2026-12-15（Asia/Shanghai）
- 依据：[ACTION_PARAM_ERROR_REVIEW_2026-12-14.md](ACTION_PARAM_ERROR_REVIEW_2026-12-14.md)
- 当前基线：P0-1/P0-2/P0-3 与 P1-1 至 P1-6 主体已完成；全仓 regression 2013 passed（2026-12-15）。
- 本计划目标：完成报告中全部 **P1 遗留项** 与 **P2 体验/体积/清理/文档/跨工具细节**，形成可分批提交、可回归验收的闭环。

## 1. 当前状态与剩余清单

### 1.1 本轮继续收口的 P1 遗留

| 项 | 剩余内容 |
|---|---|
| 公开会话模式错误 | waveform/design/combined 不匹配时当前仍透出内部 helper schema（如 `invalid_arg=routing.mode`、`schemas/v1/internal/helper-actions/...`、`recoverable=false`）；需在公开边界返回 `SESSION_MODE_MISMATCH` 语义错误。 |
| session.open 资源前置校验 | 坏 `target.daidir`（不存在或后缀错误）当前透出 engine `Usage: open ...`；需在 frontend 返回 `RESOURCE_NOT_FOUND`/`INVALID_ARGUMENT` 并补齐字段。 |
| trace role | `trace.driver/load` 的 `role` 仍为自由文本，schema/文档未明确 free-form；未知 role 静默空结果；需明确合同并返回显式 warning。 |
| waveform cursor name | `valid_cursor_name` 规则未写入 schema `pattern`；非法名称只在 handler 拒绝；需 schema 与文档对齐。 |
| session/资源错误字段 | `SESSION_NOT_FOUND`/`SESSION_ID_EXISTS` 等公开 session 错误字段完整度需统一补齐 `invalid_arg/expected/next_actions/correct_example`。 |

### 1.2 报告 5.3 的 P2 剩余

- **P2-1 XOUT 投影 parity**：
  - xdebug XOUT error 未输出 `received_redacted`、`mutually_exclusive`、`requires`、`issue_count`、`issues_truncated` 等新字段；
  - batch 子错误 XOUT 摘要丢字段（`available_values/correct_example/validation_issues/next_actions`）；
  - 明确 JSON/XOUT 字段选集与 batch 子错误显示规则并做对照回归。
- **P2-2 体积/示例/消息**：
  - handler 层/部分 action 的 `correct_example` 仍可能来自完整示例文件（config/streams 大对象），未统一优先使用 schema 最小示例 `x-correct-example`；
  - `schema_path` 仍出现在所有公开 JSON schema 错误与部分 XOUT 中，需收敛为 XOUT 不展示、JSON 仅作为文档化调试字段（或仅在显式 debug/verbose 出现）；
  - 补错误体积回归上限断言（常规≤2 KB，复杂示例按约定）与最小示例 schema-valid 回归；
  - 检查 message 不重复 expected、长 enum/oneOf 不在 message 重复展开。
- **P2-3 文档/SKILL/测试合同一致**：
  - 补齐 `xdebug/README.md`、`xcov/README.md`、`skills/xverif/references/capabilities/xdebug.md`、`doc/agents/xdebug/action-development.md` 等字段清单与错误码映射表；
  - 增加“文档字段集合 vs 实际错误输出字段集合”的合同测试；
  - 清理残留旧断言/旧示例，确保 `did_you_mean`、`available_values`、`required_any_of`、`mutually_exclusive`、`requires`、`correct_example`、`validation_issues` 承诺与实现一致。
- **P2-4 handler helper 收敛/死分支清理**：
  - 抽取统一 `DiagnosticErrorBuilder` handler 工厂/参数错误 helper，统一 `invalid_arg/expected/missing_name/missing_resource/next_actions/example_note/received/received_type/correct_example` 策略；
  - 迁移 `engine/server.cpp` message substring enrich、`engine_action_handler.cpp` message 推断及 `stream_query.cpp`、waveform/event/list/design helpers；
  - 清理 schema 已前置拦截的重复/不可达 handler 分支（`action_catalog.cpp`、`dispatcher.cpp`、`engine_query.cpp`、`stream_query.cpp` 等）；
  - 增加禁止新增 message substring 推断补字段的静态检查。
- **P2-5 xcov 细节/路径/解析一致性**：
  - CSV/EL 路径错误统一：展示用户输入路径 + 可选 `resolved_path`，不泄漏宿主内部根路径；
  - `INVALID_JSON` 结构化：code/message + line/column/cause，Python/C++ parity；
  - `CONFIRMATION_REQUIRED`、`EXCLUSION_NOT_OWNED`、`IO_ERROR` 补 detail/next_actions/具体文件类型/cause；
  - xcov `schema` 未知 action 提供相近候选/did_you_mean；各 action 长 enum 通过 `available_values` 输出；
  - xcov `correct_example` 字段落地（通过受控 JSON-value schema 节点支持对象示例），并保持 JSON/XOUT parity；
  - 补齐 xcov `detail.column`、`detail.resolved_path`、`detail.owned_count` 等 schema 字段与导出。
- **逐 action P2 剩余**：
  - xdebug：`window.verify` 复用共享时间区间校验；`stream.*` invalid_arg 精确到 `.begin/.end`；`trace.*` / `value.at` target mode 公开错误；batch 响应嵌套 tool 块/体积优化；`waveform.cursor.*` missing_name/next_actions/CE 补齐；`trace.driver/load role` 文档+warning；`signal.anomaly.inspect` checks 判别错误（当前已按 `type` 字段报路径，继续补齐可用属性说明）。
  - xcov：`scope.summary/children` 长 enum 使用 available_values；`exclude.instance/functional` SCOPE_NOT_FOUND/EXCLUSION_NOT_OWNED 排障 detail；`exclude.csv.*` OUTPUT_PATH_UNSAFE 参数位置与路径一致；`session.open` name schema required；`session.status/close` 通用字段与拼写建议。

## 2. 关键决策（实现期不再变更）

1. **错误字段合同**：
   - 顶层错误字段维持 `code/message/recoverable/error_layer`；结构化字段维持当前集合；新增字段只做向后兼容扩展。
   - `schema_path`：JSON 保留（作为文档化 debug/诊断字段），XOUT 默认不展示；不再作为 AI 修复主字段。
   - `validation_issues`：默认最多 5 条，保留 `issue_count/issues_truncated`；batch 子错误 XOUT 至少递归展示 `code/invalid_arg/expected/available_values/mutually_exclusive/requires/required_any_of/did_you_mean/next_actions` 摘要。
2. **XOUT parity**：
   - xdebug error XOUT 输出除 `schema_path` 外的所有修复字段；`validation_issues` 保留 table 但默认最多 5 条并显示 count/truncated；
   - batch 子错误在 XOUT 中递归输出摘要字段，若超长按统一规则截断并标记；
   - xcov XOUT 继续遍历 error 对象全部字段，补 JSON/XOUT 对照测试。
3. **正确示例**：
   - schema 错误与 handler 错误均优先使用 request schema 的 `x-correct-example`（最小骨架），并叠加当前合法 target；
   - handler 自定义示例必须 schema-valid、action 匹配且大对象压缩为最小骨架/示例文件引用；
   - 为所有公开 action 加最小示例校验测试。
4. **会话模式与资源**：
   - 在 `handle_engine_forward` 调用 engine 前，按 `ActionSpec` 资源需求与会话实际 mode 校验不匹配：`design` 需求接受 design/combined，`waveform` 需求接受 waveform/combined，`combined` 需求只接受 combined；不匹配返回 `SESSION_MODE_MISMATCH`（公开 `invalid_arg=target.session_id`、`expected`、`available_values`、`next_actions`、`recoverable=true`、`error_layer=handler`）。
   - `session.open` frontend 校验 `daidir` 后缀/存在性与 `fsdb` 存在性；失败返回结构化 `INVALID_ARGUMENT`/`RESOURCE_NOT_FOUND`，不透出 engine Usage。
5. **trace role 与 cursor name**：
   - `role` 保持 free-form 过滤语义，schema description、docs、skill 明确；非空 role 未匹配时返回 `warnings=[{code:"NO_TRACE_MATCHES",...}]`，不静默；
   - cursor name schema 增加 pattern `^[A-Za-z0-9_.-]+$` 与描述，与 `valid_cursor_name` 一致。
6. **handler 错误构造**：
   - 统一 helper 负责字段默认值与校验；迁移后 `engine/server.cpp` 不再依赖 message 子串推断；无法一次迁移的分支先保留兼容路径但加注释和静态白名单，最终删除。
   - 清理只删除语义已由 schema/规则层覆盖且回归证明无影响的重复分支；删除前逐项运行对应 contract/session/synthetic 测试。
7. **xcov 路径/解析**：
   - 路径 detail 采用 `path`（用户输入原样）+ `resolved_path`（解析后绝对/归一化路径，用 schema 允许字段），不默认暴露宿主根；`allow_absolute_path` 相关错误明确参数位置。
   - xcov JSON 解析错误包含 `detail.line`、`detail.column`、`detail.cause`；C++/Python 输出一致。
   - xcov `correct_example` 使用最小请求结构；为支持对象示例，在 xcov schema validator 增加受控 `x-json-value: true` 节点（Python/C++ 双方实现并校验），response error schema 新增 `correct_example` 与 `detail.correct_example` 字段。
8. **兼容与不回退**：
   - 不改变已验证的错误码（除公开新语义错误 `SESSION_MODE_MISMATCH` 等新增码）；保留 xdebug/xcov 现有错误码映射文档。
   - 不触碰用户已有无关工作树修改；提交前逐次检查 `git status --short` 与 staged 白名单。

## 3. 实施批次与 Commit 计划

### Commit 0（计划落档）
- 新增本文件 `doc/ACTION_PARAM_ERROR_CONVERGENCE_PLAN_2026-12-15.md`。
- 中文 commit：`docs: 补充 action 参数错误 P1 收尾与 P2 收敛计划`。
- 本文件可先独立提交，后续批次按实现范围提交。

### Commit 1：xdebug P1 遗留 + P2-1/P2-2
改动范围：
- `xdebug/src/api/dispatcher.cpp`：`SESSION_MODE_MISMATCH` 前置校验；`session.open` daidir/fsdb 校验；session 错误补字段。
- `xdebug/src/api/text_response_builder.cpp`、`xout_renderer.cpp`：error XOUT 补字段、batch 子错误摘要、schema_path 不进 XOUT。
- `xdebug/src/core/schema/runtime_schema_validator.cpp`：schema 错误 `schema_path` 保留 JSON 但 XOUT 不展示所需契约、最小示例/消息收敛、issue 截断展示一致。
- `xdebug/src/engine/server.cpp`：handler CE 优先最小示例/压缩大对象（配合后续 helper 迁移先完成本批范围）。
- `xdebug/src/waveform/server/service/context.cpp`、新建/调整共享时间区间 helper：`window.verify` 复用共享 `TIME_RANGE_INVALID` 逻辑；`stream.*` invalid_arg 精确到 begin/end。
- `xdebug/src/engine/service/actions/design/trace_driver.cpp`、`trace_load.cpp`、相关 helper：role 无匹配 warning；`xdebug/tools/sync_action_schema_hints.py`、`xdebug/tools/sync_runtime_request_schemas.py`：role 文档、cursor name pattern、示例约束。
- `xdebug/src/waveform/server/service/query_actions.cpp` / waveform helpers：cursor 错误补字段。
- `xdebug/tools/check_error_contract_consolidation.py` 或静态测试：禁止 XOUT/字段合同回退；补体积/示例合同测试。
- 生成物：`xdebug/schemas/v1/actions/*`、`xdebug/schemas/v1/internal/*`、examples 按生成器刷新。
- 测试：`xdebug/tests/contract/`、`xdebug/tests/unit/`、`xdebug/tests/static/` 新增/更新；执行生成检查与 xdebug.* 相关 suite。
- 中文 commit：`fix(xdebug): 收口会话模式与错误展示及参数修复合同`。

### Commit 2：P2-3 文档/SKILL 对齐 + P2-4 handler 收敛
改动范围：
- 文档：`xdebug/README.md`、`xcov/README.md`、`doc/agents/xdebug/{schema-validation,coding-standards,action-development}.md`、`skills/xverif/references/xdebug/action-reference.md`、`skills/xverif/references/capabilities/xdebug.md`；写清错误字段全集、xdebug/xcov 字段映射、正确示例规则、`schema_path` JSON-only 约定。
- 新增/更新文档合同测试：字段清单与输出一致性、Markdown 链接/示例、skill catalog。
- handler 收敛：`xdebug/src/engine/service/engine_action_handler.cpp` 统一 helper 工厂；迁移 `engine/server.cpp`、`stream_query.cpp`、waveform/event/list/design/protocol helpers 的显式错误字段；删除已证明重复/不可达分支；扩展静态检查禁止新增 message substring 推断。
- 测试：`xdebug.contract`、`xdebug.static`、`xdebug.cpp_unit`、`skills.xverif`、`skills.public_docs`。
- 中文 commit：`docs: 对齐参数错误字段合同并收敛 handler 错误构造`。

### Commit 3：P2-5 xcov 细节 + 最终合同
改动范围：
- `xcov/xcov/errors.py`、`xcov/xcov/schemas.py`、`xcov/src/core/errors.cpp`、`xcov/src/api/{schema,protocol}.cpp`、`xcov/xcov/{protocol,cli}.py`、`xcov/src/actions/dispatch.cpp`、`xcov/src/coverage/ucapi_backend.cpp`：
  - `INVALID_JSON` line/column/cause 结构化（Py/C++ parity）；
  - 路径错误 path/resolved_path、CSV/EL 统一、`OUTPUT_PATH_UNSAFE` 参数定位；
  - `CONFIRMATION_REQUIRED`/`EXCLUSION_NOT_OWNED`/`IO_ERROR` detail/next_actions；
  - `schema` 未知 action 候选、长 enum available_values；
  - `correct_example` 最小示例及 `x-json-value` validator 支持；
  - `session.open` name schema required、session 错误字段补齐。
- 重新导出 `xcov/xcov/schemas_data/v1`；更新 `xcov/tests/` 合同/parity/精确路径测试。
- 测试：`xcov.unit`、`xcov.cpp_parity`、`xcov.cpp_actions`、`xcov.cpp_capability`、`xcov.mcp_integration`。
- 中文 commit：`fix(xcov): 收敛解析路径与错误细节合同`。

### Commit 4（如需）：测试与文档收尾
- 仅当批次中出现测试/示例同步遗漏时提交；内容限定为相关合同测试、examples、文档链接校验；不打包无关文件。
- 中文 commit：`test: 补齐参数错误收敛回归与文档校验`。

## 4. 验证与验收计划

- 每批提交前：
  - `git status --short` 检查，显式 `git add` 本次白名单文件，不用 `git add .`；
  - schema 生成一致性：`sync_runtime_request_schemas.py --check`、`sync_response_schemas.py --check`、`sync_action_schema_hints.py --check`、`sync_internal_request_schema.py --check`、`audit_runtime_schema_compatibility.py`、`validate_schema.py`、`validate_examples.py`、`xcov/tools/export_schemas.py --check`、`check_error_contract_consolidation.py`；
  - C++ 改动后重建 `make -C xdebug -j4 all`、`make -C xcov -j4 all`；
  - 逐批运行相关 catalog suite（串行，真实 EDA/NPI/FSDB/VDB 用例在沙箱外 `XVERIF_TEST_EXECUTION_ENV=host`），并使用目标 gate `--xverif-plan` 先核对成员与环境。
- 最终验收：
  1. 全部批次提交完成，工作树仅剩无关既有修改；
  2. 重新准备受影响 fixture：若 xdebug/src 或 specs 变更导致缓存失效，先处理陈旧 `.prepare.claim`（确认 owner pid 已退出后移走），再 `XVERIF_TEST_EXECUTION_ENV=host MAKEFLAGS=-j8 pytest --xverif-prepare xdebug.stream_differential_tool`；
  3. 全仓回归：`XVERIF_TEST_EXECUTION_ENV=host .conda-xverif/bin/pytest --xverif-gate regression -n auto`，要求全部通过并记录日志与结果目录；若失败则修复、补测试并重新提交对应批次，再次执行全仓回归。
- 验收指标：
  - P1 遗留项：mode mismatch 不再出现 `routing.*`/internal helper schema；坏 daidir 不再出现 engine `Usage`；role 未匹配有显式 warning；cursor 非法名称在 schema 层拒绝；
  - P2-1：error XOUT 与 JSON 字段差异有明确合同测试，batch 子错误 XOUT 不丢关键修复字段；
  - P2-2：所有公开 action 最小示例 schema-valid；常规错误体积回归通过；schema_path 不出现在 XOUT；
  - P2-3：文档字段清单与真实错误输出合同测试通过，skill catalog 通过；
  - P2-4：`engine/server.cpp` 不再依赖 message substring 推断路径（或只保留经白名单验证的兼容层并文档化），静态检查防止回退；
  - P2-5：xcov INVALID_JSON/路径/确认/未拥有/IO 错误字段与 Py/C++ parity 全部通过，宿主内部路径不出现在默认错误；
  - 全仓 regression 0 failed。

## 5. 风险与约束

- xdebug 源码/spec 变更会使 `xdebug.stream_differential_tool` fixture 指纹失效，准备构建约 4 分钟；在最终回归前统一准备一次，期间冻结 xdebug 源码构建。
- 同一工作树正式 pytest gate/suite 串行启动；避免与 fixture 构建/二进制链接并发。
- P2-4 大规模 handler 迁移风险较高：按文件小步迁移，每步跑对应 focused suite，删除分支前保留回归证据；无法安全的兼容分支保留并加静态白名单，不静默回退。
- xcov `x-json-value` schema 扩展需同时更新 Python/C++ validator、schema 导出与校验测试，防止 Draft-7/容器合同漂移。
- 不修改用户既有无关文件（`doc/wechat_*`、`xdebug/src/runtime/work_dir.cpp` 等），不在无关文件上执行 reset。
