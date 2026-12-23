# test_gap 补测计划（2026-12-08）

总计 **269** 项 test_gap。

| 模块 | high | medium | low | 合计 |
|---|---:|---:|---:|---:|
| python-core-cli | 13 | 17 | 0 | 30 |
| python-xwaveform | 8 | 0 | 0 | 8 |
| python-xsva | 24 | 13 | 2 | 39 |
| python-xcov | 5 | 12 | 0 | 17 |
| python-xverif-mcp | 15 | 2 | 0 | 17 |
| python-xverif-loop | 16 | 5 | 0 | 21 |
| cpp-xdebug-infra | 4 | 4 | 7 | 15 |
| cpp-xdebug-core | 4 | 6 | 0 | 10 |
| cpp-xdebug-engine | 22 | 12 | 1 | 35 |
| cpp-xdebug-waveform | 18 | 5 | 0 | 23 |
| cpp-xdebug-combined-design | 1 | 29 | 0 | 30 |
| cpp-xcov | 16 | 8 | 0 | 24 |

## 明细

### python-core-cli

- [ ] `xbit/src/xbit/ops.py:77-79, 83-85, 89-91` (high) — 在 xbit/tests 用 python -m xbit.cli trunc/zext/sext（或直接调用 ops.*）断言结果宽度、signed 位与截断/扩展值，并各补一条越界负例。
- [ ] `xbit/src/xbit/ops.py:95-106` (high) — 增加 xbit reverse 的 xout/--json 用例，断言 8'h96 反转后的 bin/hex 以及 4-state 输入时 x/z mask 位置同步翻转。
- [ ] `xbit/src/xbit/ops.py:110-112, 116-121` (high) — 补 xbit mask --width 4 --lsb 2 与 xbit align 5'h1f --to 4 用例，断言值/宽度；再补 width<=0、to<=0 的 WIDTH_OUT_OF_RANGE 负例。
- [ ] `xbit/src/xbit/ops.py:125-127, 131-132, 136-137, 141-142, 146-152` (high) — 对每个算子各加一条 CLI 用例断言结果与宽度规则（如 8'h0f 的 popcount=4、onehot/onehot0 的 1bit 结果），并用 agent serve 覆盖 xbit.popcount 的 4-state 拒绝语义。
- [ ] `xbit/src/xbit/ops.py:64` (medium) — 增加 --state 4 的 concat 用例（如 {4'b1x0z, 4'hf}），断言 state、x_mask、z_mask 的合并结果。
- [ ] `xbit/src/xbit/cli.py:37-39, 41-42, 46-51, 55, 65-66, 70-71, 75-76, 80, 84-86, 90, 94, 98, 102-103, 110-111, 115-116, 219-221` (high) — 以 tools/xbit 或 python -m xbit.cli 为入口，为每个子命令补 xout 与 --json 两条用例，断言 result.sv/width/unsigned 与退出码，并补一条错误用例断言 error.code；同时启用已存在的 run_cli 助手。
- [ ] `xbit/src/xbit/agent/stdio.py:81, 85-97, 102` (high) — 为每个 method 发一条成功请求，断言 result 字段与 id/jsonrpc 回显；xbit.check 额外断言 matched/evaluated，并覆盖 state=4state 的路径。
- [ ] `xbit/src/xbit/eval.py:135, 300, 302` (medium) — 增加 xbit eval --width 8 --signed 的用例断言宽度与 signed_value，以及 '-1 ? a : b' 这类前缀运算符与三元优先级组合。
- [ ] `xbit/src/xbit/bitvector.py:45, 91, 103, 105, 143, 145, 155` (high) — 补 conv --signed/--unsigned、eval --width、sext 的 4-state 输入断言，以及 4'bxxxx/4'bzzzz 的 hex/bin 渲染断言，并随 check 成功用例覆盖 to_sv('b')。
- [ ] `xbit/src/xbit/check.py:15-16, 42` (medium) — 增加 xbit check --expr ... --values vals.json 用例，断言 evaluated/matched；同时覆盖文件不存在与非法 JSON 的错误语义。
- [ ] `xbit/src/xbit/check.py:45-49` (high) — 补两条成功用例（--var 一条、values_payload 一条），断言 matched 与 result.value，以及 evaluated 中每个变量的 SV hex 字符串。
- [ ] `xbit/src/xbit/format.py:187-188, 195-196, 206` (high) — 随 CLI 用例覆盖 --json 输出（校验 schema/排序）与失败输出（首行 @xbit.error.v1、code/message 行），并断言 check 的 summary 中出现 matched。
- [ ] `xbit/src/xbit/literal.py:29, 57, 83` (medium) — 增加 parse_value('8'h-1')、'8'h+f' 的用例，断言 signed 与值；同时确认该写法是否符合期望的 SV 语义，若不应支持则改为解析错误。
- [ ] `xbit/src/xbit/literal.py:63, 65, 67` (medium) — 至少补 int 直通（--values '{"a": 5}'）；BitVector/bool 分支若无对外契约应删除，否则在 xbit/__init__.py 的公开 API 说明下补单测。
- [ ] `xentry/src/xentry/config.py:58-64` (medium) — 增加一个 JSON 配置文件经 config_path 走 decode 的用例（并覆盖非法 JSON 的 INVALID_CONFIG），确认该格式是否为支持的对外契约。
- [ ] `xentry/src/xentry/config.py:176-177, 179, 211, 227` (medium) — 扩展 test_yaml_subset：description 留空、行内注释、fields 后接顶层键、块内空行，断言解析出的字段与 description=='')。
- [ ] `xentry/src/xentry/format.py:75-76, 108-110` (high) — 增加 to_xout(error_response(...)) 用例，断言首行 @xentry.error.v1、action 行与 code/message 行。
- [ ] `xentry/src/xentry/format.py:138-141` (medium) — 增加 xentry validate 默认 xout 的 CLI 用例，断言 @xentry.validate.v1 与 summary 字段。
- [ ] `xentry/src/xentry/format.py:166` (medium) — 增加一条带 request_id 的失败请求（CLI 与 MCP 各一）断言 error 响应回显同一 request_id。
- [ ] `xentry/src/xentry/fragments.py:136, 140` (medium) — 增加 entry_id/time/line/source/tag 合法组合的 decode 用例，断言 field.source 项带出这些 metadata，且跨拍合并时的 contiguous 判断不受影响。
- [ ] `xentry/src/xentry/api.py:43` (medium) — 在 CLI（decode 与 explain 各一）与 MCP adapter 链路各加一条带 request_id 的请求，断言 payload.request_id 一致。
- [ ] `xentry/src/xentry/decode.py:36, 54-55` (medium) — 增加带 description 的 config 断言 decode/explain 输出含 description，以及 validate + fragments（或 input_path）用例断言构建成功且 total_bits 校验生效。
- [ ] `xloc/xloc/xout.py:20-22` (high) — 增加 xloc resolve L_xxxxxxxx --map ...（默认 xout）用例，断言 @xloc.resolve.v1 与 target 三行内容。
- [ ] `xloc/xloc/xout.py:66` (medium) — 增加「无 map / 部分未解析」的 stats XOUT 用例，断言未解析行只输出 loc_id/count/unresolved 三列且不留空洞。
- [ ] `xloc/xloc/annotate.py:18, 57` (high) — 增加 annotate_payload(log)（不给 map）用例，断言 status=partial、analysis_complete=false、diagnostics[0].code=MAP_UNAVAILABLE、且不给未解析 loc_id 编造文件名。
- [ ] `xloc/xloc/annotate.py:47-48, 50` (medium) — 增加 CR-only 日志与无结尾换行日志的 annotate 用例，断言注入的 [loc] 行与原文行尾一致。
- [ ] `xloc/xloc/annotate.py:99, 112, 115-116` (high) — 增加「完全解析 + --format raw」用例断言输出等于注入 loc 行后的日志，以及默认（xout）annotate 断言 @xloc.annotate.v1 与 data 段。
- [ ] `xloc/xloc/resolver.py:56, 59` (medium) — 增加 CRLF 与无尾行源码的 context 用例，断言 context[].text 不含行尾字符且行号/hit 正确。
- [ ] `xloc/xloc/stats.py:85-87` (medium) — 增加 xloc stats <log>（默认 xout）用例，断言 @xloc.stats.v1 与 locations 行；与 cli.py:76 的分支一并覆盖。
- [ ] `xloc/xloc/cli.py:70, 76` (medium) — 随 stats 默认 XOUT 用例一并补 context 默认 XOUT 的 CLI 用例：xloc context L_x --map ... --line N。

### python-xwaveform

- [ ] `xwaveform/src/xwaveform/render.py:44` (high) — 在 xwaveform/tests 增加同值 3 行 u64bin（如 5,5,5），断言 _value_y_positions 全部为 mid、stats min_hex==max_hex=='0x5' 且 mean 正确。
- [ ] `xwaveform/src/xwaveform/render.py:59,70` (high) — 增加已知/未知交替的 u64bin fixture，断言未知点 y 保持上一点、known_sample_count/unknown_sample_count 正确；再加全未知 fixture 覆盖 line 59。
- [ ] `xwaveform/src/xwaveform/render.py:92,93` (high) — 增加 [5,1,3] 用例，断言 stats.min_hex=='0x1'、max_hex=='0x5'，同时验证 mean。
- [ ] `xwaveform/src/xwaveform/render.py:105` (high) — 用全 unknown fixture 调用 render_waveform，断言 stats 的 min_hex/max_hex/mean/mean_decimal 为 None 且 known_sample_count==0、unknown_sample_count==row_count。
- [ ] `xwaveform/src/xwaveform/render.py:224` (high) — 在 CLI 测试中跑 `render --cursor-count 1 --json`，断言返回 cursor_count==2 且 stats JSON 同为 2。
- [ ] `xwaveform/src/xwaveform/cli.py:38-39` (high) — 在 test_xwaveform_cli_smoke.py 用临时 manifest 执行默认模式，断言 stdout 两行前缀与 returncode==0。
- [ ] `xwaveform/src/xwaveform/loader.py:38` (high) — 增加双信号 manifest：load_signal(manifest, 'top.second') 断言命中第二条；load_signal(manifest, 'nope') 断言 KeyError 且消息含信号名。
- [ ] `xwaveform/src/xwaveform/loader.py:45` (high) — 用 format='hex_tsv.v1' 与 'u64bin.v2' 的 manifest 断言 ValueError，且消息包含实际 format。

### python-xsva

- [ ] `xsva/xsva/lower/sequence_to_timeline.py:97, 105` (high) — 在 semantics 测试中补 `assert property (a ##1 b |-> c);` 与 `assert property (a ##1 (b, v = x) |-> c);`，断言 timeline.trigger.expr 为拼接结果（并借此记录该语义近似），覆盖 97/105。
- [ ] `xsva/xsva/lower/sequence_to_timeline.py:128-129, 171, 175` (high) — 新增 `property p; req |-> ##[1:$] ack; endproperty`，经 parse/explain 断言 obligation.window.unbounded=true、描述含 'from cycle +1 onward'、诊断含 XSVA-L002 且 lowering_status=partial。
- [ ] `xsva/xsva/lower/sequence_to_timeline.py:207-209` (medium) — 补 `req |-> ##[1:3] (ack, v = id);` 用例（无后续 EXPR），断言 capture 的 relative_cycle 取 min_delay、lowering 不崩溃且状态为 exact/partial 符合预期。
- [ ] `xsva/xsva/lower/sequence_to_timeline.py:299` (medium) — 补 `property p; 0 |-> ack; endproperty`，直接断言 timeline.vacuity_checks 含 XSVA-W002（该字段目前不进入 serialized timeline，需要走库级断言或后续补充输出字段）。
- [ ] `xsva/xsva/lower/sequence_to_timeline.py:359, 366, 380-381, 387-388, 394-395, 401-402, 408-409` (high) — 在 semantics 测试中逐个补后件用例 `req |-> $rose(a)`、`$fell(a)`、`$changed(a)`、`$isunknown(a)`、`$onehot(a)`、`$onehot0(a)`、`$countones(a)`，断言 obligation.kind 分别为 rose/fell/point 与 description 文本。
- [ ] `xsva/xsva/lower/sequence_to_timeline.py:507, 770` (high) — 补 `req |-> ack[*2:4];` 与 `req |-> ack[->12];`，断言 semantic note 含 '2 to 4 clk cycles' 与 '12th occurrence of ack'。
- [ ] `xsva/xsva/lower/sequence_to_timeline.py:524-525, 527-529, 536, 547, 551-552, 557, 561, 566` (high) — 补四个用例：`first_match(a ##1 b)`、`first_match(##[1:4] ack)`、`first_match(##[1:4] ack) ##1`、`first_match(a ##1 b) ##[1:3] c`，断言 semantic note 分别出现 earliest-match 通用文案、'first match at cycle +1 to +4'、'following sequence is checked'、不出现误导性固定 cycle。
- [ ] `xsva/xsva/lower/sequence_to_timeline.py:633, 636, 643-649` (low) — 补 `req |-> (a[*2]) within (c ##[1:3] d);`、`req |-> (first_match(a ##1 b)) within (c ##1 d);`、`req |-> ((a throughout (b ##1 c))) within (d ##1 e);` 等嵌套形态，断言 Sequence 1/2 的摘要文本。
- [ ] `xsva/xsva/lower/sequence_to_timeline.py:640, 698, 704, 725` (medium) — 补 `req |-> (ack, v = v + 1) ##1 done;`（update）、`req |-> (ack, v = id) ##1 done == v;`（无前导 delay 的 capture）、`req |-> (v = data);`（仅 capture）与 `req |-> ##1 (v = data);`（无表达式摘要），断言 note 文本含 'updating'/'capturing' 且不崩溃。
- [ ] `xsva/xsva/lower/sequence_to_timeline.py:679, 736-738` (medium) — 补 `req |-> (##1 a ##1 b) within (c ##1 d);` 与 `req |-> (##[1:3] a ##1 b) within (c ##1 d);`，断言两个 Sequence 1 文本分别含 'a must be true 1 clk later' 与 'a must be true 1 to 3 clk later'。
- [ ] `xsva/xsva/parser/property_parser.py:40-42, 190-191, 195-218, 220, 222, 224-225, 227, 256-257, 259-266, 268-276, 278-280` (high) — 补两条 fixture：`assert property (req |-> ack);` 用 `xsva parse --property __inline__ --emit surface-ir` 断言 is_inline_property=True；`assert property (p);` 用 `xsva list` 断言 assertions 含 {type:'assert',name:'p'}，两者同时覆盖 parse/list 两处分支。
- [ ] `xsva/xsva/parser/property_parser.py:53-54, 56` (medium) — 新增一个用 `module top; ... property ... endproperty ... endmodule` 包裹的文件，断言 parse_file 仍能返回属性且不丢 token/不死循环；覆盖 53-54/56。
- [ ] `xsva/xsva/parser/property_parser.py:71-78` (high) — 补 `property p_check(signal sig); sig |-> ack; endproperty`，经 `xsva list` 断言 property 名仍为 p_check（当前 formal_args 被收集后丢弃，可借测试固化该行为或作为后续修复依据）。
- [ ] `xsva/xsva/parser/property_parser.py:140-141, 143` (high) — 补 `assume property (p);` 与 `cover property (p);` 两条 fixture，经 `xsva list`/`parse --emit surface-ir` 断言 kind 分别为 assume/cover 且 contract 接受。
- [ ] `xsva/xsva/parser/property_parser.py:383` (high) — 补 `@(posedge clk) disable iff (!rst_n && (a || b))`，断言 timeline.disable_expr 原文完整（含嵌套括号）且未提前截断。
- [ ] `xsva/xsva/parser/property_parser.py:439` (medium) — 补 `property p_simple_seq; a ##1 b; endproperty`，断言 surface.implication==''、consequent_raw==''、antecedent_raw 完整，并覆盖 parse/list/explain 至少一条命令。
- [ ] `xsva/xsva/explain/markdown.py:13, 15-16, 19-22, 27, 30-32, 35-37, 40-47, 49-56, 59, 61-76, 78-79, 81, 85-89, 93-97` (high) — 新增 CLI 用例 `xsva explain --file ... --property p_req_ack --markdown`，断言包含 '# Property:'、'**Kind:**'、semantic note 文本；再用 p_many 或 local_capture 变体覆盖 failure conditions/diagnostics 段落；61-76 的 obligations 兜底分支需用不含 semantic_notes 的合成 TimelineIR 单测（正常 lowering 有 obligation 时总会有摘要 note）。
- [ ] `xsva/xsva/parser/sequence_parser.py:122-125, 209-210` (high) — 补 `req |-> (ack && rsp);`（也可加 `(ack || rsp)`），断言 consequent 为一个 expr 节点、raw 含括号，且 timeline obligation 的 expr 为 `( ack && rsp )` 形式。
- [ ] `xsva/xsva/parser/sequence_parser.py:299-301, 314-316, 354-361` (high) — 分别补 `req |-> ##[1:$] ack`、`req |-> ##[3] ack`、`req |-> ack[*2:4]`、`req |-> ack[*2:$]`，断言 SeqNode 的 min/max/unbounded 字段（可直接单测 SequenceParser）。
- [ ] `xsva/xsva/parser/sequence_parser.py:150, 181, 201, 239, 241, 257, 259` (medium) — 补 `req |-> (ack && (rsp || err), v = data);`、`req |-> (v = data);`、`req |-> (a ##1 (b ##1 c));`、`req |-> (data[3:0], v = id);` 四个解析用例，断言 guard/actions 与 raw 重建结果。
- [ ] `xsva/xsva/cli.py:81-84` (high) — 补两条 CLI 用例：`xsva explain --file /nonexistent.sva --property p` 断言 exit 4、xout 文本 'xsva error: file not found'；`--json` 断言 error.code=FILE_NOT_FOUND 且 details.file 存在；再用目录路径覆盖 FILE_ERROR/OSError。
- [ ] `xsva/xsva/cli.py:301-306` (high) — 补 `xsva lint --file ... --property p_req_ack --json`，断言 lowering_status、issue_count==len(diagnostics)、path_total_count 与 analyze 结果一致；再补不存在属性名的 exit 3 用例。
- [ ] `xsva/xsva/cli.py:325-326, 356-359, 570-571, 583` (high) — 补三条 CLI 用例：无参数 `xsva` 断言 exit 0 且输出含 usage；`property p; @(posedge clk; ...` 之类畸形输入断言 exit 1 且 error.code=PARSE_ERROR；`explain --markdown` 断言 stdout 以 '# Property:' 开头并覆盖 583。
- [ ] `xsva/xsva/parser/scanner.py:245-249` (high) — 在 test_scanner.py 补 `Scanner("1'b0 8'hff 4'd9 3'o7").advance()` 断言 NUMBER 文本原样保留，并补一个 `0 |-> ...` 属性经 parse 确认前件表达式 raw 不丢字面量。
- [ ] `xsva/xsva/parser/scanner.py:269, 287, 360-361` (medium) — 补 Scanner 单测：`$foo` -> IDENT、`a | b` -> PIPE、含反引号宏行时可正常产出后续 token；并用 `xsva list` 处理含 `` `define`` 的文件断言不崩溃（当前不会触发 XSVA-W009，见 macros.py 项）。
- [ ] `xsva/xsva/contracts.py:268, 273-275, 326` (high) — 新增 CLI 用例 `xsva parse --file golden local_capture --property p_local_capture --emit surface-ir --json`，断言 result.local_vars[0] 含 name=v、var_type='logic [ 31 : 0 ]'，从而执行 268/273-275/326 的契约校验。
- [ ] `xsva/xsva/contracts.py:365-368, 376-377, 382-385, 388, 457-461` (high) — 补两条 CLI 用例：对 `req |-> ack[*2:4]` 与 `req |-> (a ##1 b) within (c ##1 d)` 执行 `--emit sequence-ir --json`；对 local_capture 属性执行 `--emit timeline-ir --json`，断言 actions/repeat/children/trigger.captures 被契约接受。
- [ ] `xsva/xsva/xout.py:44, 100-101` (high) — 补 `xsva lint`（无 disable iff 的属性）断言 stdout 含 '[warning] XSVA-W001:'；补 `xsva explain --file p_many --property p_many`（xout）断言出现 'Diagnostics:' 与 XSVA-L001 文案。
- [ ] `xsva/xsva/xout.py:75, 84-97` (medium) — 补 `xsva explain` 对 `(req, v = data) |-> ack` 断言输出含 'captures: v = data'；再用直接构造/仅 capture 的 timeline 或用例覆盖 obligations 分派（断言 'Obligations:' 与 path 描述）。
- [ ] `xsva/xsva/lower/path_expand.py:134, 145-151, 153, 156-157, 159, 161-162, 164-166, 168` (high) — 在 test_path_expand.py 直接调用 expand_first_match([]) 断言空列表；再构造包含 FIRST_MATCH(children 为 CONCAT: ##[1:4] ack) 的路径，断言展开为固定最短延迟路径（总路径数保持），并补 first_match 无 children 时保留原节点的分支。
- [ ] `xsva/xsva/parser/expr_parser.py:35, 47` (medium) — 补 `_parse("")` 与 `_parse("0")`/`_parse("1")` 单测，断言 raw 为空/为 '0'、signals==[]、kind==RAW；与 vacuity W002/W003 用例复用同一 fixture。
- [ ] `xsva/xsva/parser/expr_parser.py:159-161, 174, 298` (high) — 补 `$past(ack` 与 `$past(ack, 0)`、`$past(ack, -1)` 解析用例，断言 dependency_complete=False、诊断 XSVA-W011、不会抛未捕获异常；并断言 CLI parse 对该属性返回 partial 而非 exit 5。
- [ ] `xsva/xsva/parser/expr_parser.py:274, 276` (medium) — 补 `$past({a, b}, 2)` 解析用例，断言 argument 未被逗号切成两段、sample_dependencies[0].expr 含完整 `{ a , b }`，signals 含 a/b。
- [ ] `xsva/xsva/frontend/macros.py:30-32, 39` (medium) — 修 lint/__init__.py 传入原始源码文本（或在 macros 中去除 token 间空格），再补 `xsva lint` 含 `` `define`` 的 fixture，断言输出 XSVA-W009；否则 32/39 仍不可达。
- [ ] `xsva/xsva/lint/temporal.py:25, 34` (high) — 补 `xsva lint` 用例：`req |-> ##[1:100] ack`（无后缀，保留 window，断言 W004）与 `req |-> ##[1:$] ack`（断言 W005 且 lowering partial）。
- [ ] `xsva/xsva/lint/vacuity.py:19, 28, 36` (high) — 补三条 `xsva lint --json` 用例：无 disable iff 的属性（W001）、`0 |-> ack`（W002）、`1 |-> ack`（W003），断言 diagnostics code 与 issue_count。
- [ ] `xsva/xsva/lint/local_var.py:19-20` (high) — 补 `xsva lint` 用例 `property p; logic [7:0] v; (v = v + 1) |-> ack; endproperty`，断言 diagnostics 含 XSVA-W007（该规则文案称 repetition，实际按 meaning 判断，可用例固化现状）。
- [ ] `xsva/xsva/lower/surface_to_sequence.py:29` (low) — 补一个不传 diag 的直接 API 用例，断言返回 SequenceIR.diagnostics==[] 且不抛异常；或删除默认参数以简化接口。
- [ ] `xsva/xsva/util/json.py:26` (medium) — 在 test_json_util.py 补 `to_jsonable(SourceSpan())` 或 `to_jsonable(LocalVarIR(...))`，断言递归转成 dict 且嵌套 Enum 变 value；这是公开工具函数文档化的行为。

### python-xcov

- [ ] `xcov/xcov/actions.py:502-503, 545-546, 595-597, 602, 618, 625` (medium) — 用 xcov.comprehensive fixture 跑 `code_coverage.summary`/`assert.summary` 带 `scope=top.u_core0`，断言只返回该子树；`export.functional_coverage` 带 scope 时断言 URG 报告只含该 scope 且 data 中行均匹配。
- [ ] `xcov/xcov/actions.py:986-987, 994-995, 997-1000, 1004` (high) — 在 xcov.unit 或 xcov.exclusion_npi 增加 exclude.functional.add(target_kind=covergroup/coverpoint/cross) 后再 remove 的往返用例，断言 exclusion_records 增删、summary.changed_count 与 remove 后清空。
- [ ] `xcov/xcov/actions.py:1436-1438, 1440-1441, 1448, 1453-1455, 1471, 1478-1480, 1495-1496, 1498-1499, 1506, 1527` (medium) — 为 csv.validate 增加参数化坏 CSV：metric 非法、字段缺失、scope/line 不存在、覆盖组容器不匹配，断言 total_errors/csv_format_errors/selector_format_errors/object_not_found_errors 与 items 只返回前 10 条。
- [ ] `xcov/xcov/actions.py:1683, 1744, 1747-1751, 1754, 1758` (high) — 为 exclude.csv.format 增加 Python 用例：write=false 时返回 needs_format 且文件字节不变；write=true 时规范化换行/排序并返回 formatted；再补 export 已存在身份与 EL-only exclusion 的 warning 断言。
- [ ] `xcov/xcov/actions.py:2096, 2107, 2116-2119, 2131` (high) — 新增 `scope.summary`/`scope.children`/`scope.search` 不传 scope 的 Python 用例，断言返回顶层/子树行；再断言 scope.summary(scope='missing') 返回 SCOPE_NOT_FOUND。
- [ ] `xcov/xcov/actions.py:2349, 2352-2357, 2359` (medium) — 用真实 URG/NPI functional 行分别按 coverpoint/cross 调用 functional_coverage.summary，断言每行含分组键且 covered/coverable 为聚合值；另加 include/exclude 查询组合。
- [ ] `xcov/xcov/backend.py:1213-1215, 1236-1238, 1255-1260, 1285-1290, 1299, 1321, 1325, 1655-1657` (medium) — 用 xcov.comprehensive fixture 直接以 NpiCoverageBackend 调 tests()/top_scopes()/expand_xml_instances('top', True)，断言返回 URG 索引内容；再跑一次 tests.list 与 scope.summary 的 NPI 端到端。
- [ ] `xcov/xcov/backend.py:1606-1628, 1633-1640, 1709, 1722, 2301, 2323, 2332, 2336` (medium) — 补 exclude.functional.add 容器（见 actions 986 项）即可覆盖 resolve_container_records；再对已关闭/过期 coverage_ref 调 exclude.add，断言 status=failed 且 rollback 后状态不变。
- [ ] `xcov/xcov/backend.py:2187, 2440, 2455, 2488, 2500-2502, 2520-2530` (medium) — 在 xcov.exclusion_npi 或 xcov.urg_backend 中用 comprehensive fixture 跑 `exclude.add` 引用 branch/condition/toggle 的 coverage_ref，断言返回项含 condition_terms/branch_terms/toggle_transition/value。
- [ ] `xcov/xcov/exclusions_csv.py:497-503, 508-510, 513-522, 525-540, 542-550, 552-555, 559` (high) — 增加 Python 用例：write=false 断言 needs_format 且文件字节不变；write=true 断言 CRLF/字段顺序被规范化、status=formatted、二次调用 status=current；再构造只读子目录验证回滚后原文件仍在。
- [ ] `xcov/xcov/query.py:68, 85, 90, 96, 98, 100, 137-144` (medium) — 增加 `scope.summary`/`code_coverage.summary` 的成功排序用例（by=coverage_pct, order=desc/asc），以及 query.include_patterns/exclude_patterns 和 match_field=file 的过滤断言。
- [ ] `xcov/xcov/protocol.py:149-160, 169, 245-255` (medium) — 构造含 evidence_source/branch_mask/toggle_0_to_1 的 toggle 行与 scope.summary 多行响应，直接调 render_xout 断言展平列名、coverage 段含 full_name。
- [ ] `xcov/xcov/cli.py:22-25, 37-41, 44-58, 159-179` (high) — 用 subprocess 跑 `python -m xcov.cli --json -`（stdin 请求）与 `--request <file>`、非法 JSON stdin，断言返回码 0/1、stdout 为单行 JSON、xout 默认输出含 `@xcov.v1`。
- [ ] `xcov/xcov/__main__.py:1` (medium) — 在 CLI 测试中加一条 subprocess `$PYTHON -m xcov --json -` 的 actions 请求，断言 outputs 与 exit code。
- [ ] `xcov/xcov/code_export.py:599-605, 673, 810-817, 854-855, 903-904, 948-949, 988-989, 1029-1030` (medium) — 为 parse_metric_report('fsm') 增加含 Sequences 段与非 FSM 标题的文本；为 5 个 metric 各加一段 Excluded/Unreachable 行，断言 non_actionable_count 与 xout 中 status 行。
- [ ] `xcov/xcov/gap_export.py:19, 21, 62, 84, 120, 144` (medium) — 直接对 build_gap_payload 传入含 covergroup/bin/已覆盖行的混合 rows，断言只保留缺失 bin；再用删减 heading 的 URG 文本调 parse_urg_gap_report，断言返回空/部分结果而不抛错。
- [ ] `xcov/xcov/urg_cache.py:46` (medium) — 新增单测在 monkeypatch.delenv('XVERIF_XCOV_CACHE_DIR') 后调用 default_cache_root()，断言等于 Path.cwd()/'.xverif'/'xcov'/'cache'/'urg-summary'（或对 cwd 使用 tmp_path/chdir），完成后恢复 env。

### python-xverif-mcp

- [ ] `xverif_mcp/src/mcp_ssh/bridge.py:14-49,61-132,141-229,239-258` (high) — 在 `_spawn_bridge`/loopback 的 child env 中透传 COVERAGE_PROCESS_START、COVERAGE_FILE 和 sitecustomize boot 目录；同时为 `_read_tail`、`parser`、`_Upstream` 状态机补 in-process 单测（不启动 ssh）。
- [ ] `xverif_mcp/src/mcp_ssh/report.py:14-48` (high) — 为 `report(argv, environ)` 补 in-process 单测（纯打印，可用 capsys 断言“只打印变量名、不打印值”）。
- [ ] `xverif_mcp/src/mcp_ssh/__main__.py:3,5,7` (high) — 无需单独测试；随 bridge 子进程覆盖采集一起解决，或断言 `mcp_ssh.bridge.main` 被 `__main__` 引用（import 检查）。
- [ ] `xverif_mcp/src/mcp_ssh/bootstrap.py:48-54` (high) — 用 monkeypatch 替换 os.execvp 后直接调用 `main([])`/`main(["a","b"])` 断言返回码 2 与 argv 透传。
- [ ] `xverif_mcp/src/xverif_mcp/lsf/doctor.py:3-135` (medium) — 补 `tools/xverif-lsf-doctor --fake` 的子进程 smoke（断言 exit 0、输出含 mode/actions_ok），并对 `_check_mcp_sdk`/`_check_xdebug_bin`/`main` 做单测。
- [ ] `xverif_mcp/src/xverif_mcp/slurm/doctor.py:3-129` (medium) — 与 lsf doctor 同样补 `--fake` smoke 与 `_command_status`/`main` 单测；真实 salloc 路径保持环境受限、不纳入 hermetic gate。
- [ ] `xverif_mcp/src/xverif_mcp/server.py:93,101-103,116,129-130,136-138,144` (high) — 补 in-process 单测：monkeypatch `os._exit`、`threading.Thread` 与 `_cleanup_stateful_sessions`，直接调用 `_bounded_cleanup_and_exit(signal.SIGTERM)`/`_on_sigterm(...)` 断言日志与退出码。
- [ ] `xverif_mcp/src/xverif_mcp/server.py:187` (high) — 用 xverif_sva_explain_property(output_format='markdown') 或 xverif_loc_annotate 配 xverif_output_path，断言文件内容与返回值逐字节相同、append 语义正确。
- [ ] `xverif_mcp/src/xverif_mcp/server.py:806,823,1008,1062,1068` (high) — 复用 test_xcov_mcp_integration.py 的 server 夹具，对 doctor/gc 走真实 manager（或 monkeypatch _sessions 断言转发参数），对 cov_get_schema 断言 kind=request/response 都能返回 schema。
- [ ] `xverif_mcp/src/xverif_mcp/server.py:1122,1159,1176,1205,1222,1245,1269,1291,1310,1327,1346,1359,1376,1392` (high) — 加一组参数化 smoke：对每个工具调用 `server.mcp.call_tool(name, 最小合法参数)`，断言 ok=true 且参数原样到达适配器（monkeypatch 适配器函数记录 kwargs）。
- [ ] `xverif_mcp/src/xverif_mcp/adapters/xsva.py:71,99-103,107,111,138-141` (high) — 用真实 xsva CLI + examples（如 xsva/examples 下的 .sva）跑 list/scan/parse/explain 的 xout/json/markdown 三种格式，断言 header 与 action 一致。
- [ ] `xverif_mcp/src/xverif_mcp/adapters/xbit.py:113-119,132` (high) — 补 bit_slice 的 json/xout 成功用例与 msb=bool/lsb='3' 校验用例，以及 bit_check 成功用例（expr+values 与 expr+vars 两种）。
- [ ] `xverif_mcp/src/xverif_mcp/adapters/xcov.py:49,104,107` (high) — 用 DummyRunner 断言 schema 请求体为 {action:schema,args:{action,kind}}；kill/gc 用 monkeypatch `_sessions` 断言转发参数与返回值。
- [ ] `xverif_mcp/src/xverif_mcp/adapters/xdebug.py:55-66,85,124-127,146,150,153` (high) — 用 DummyRunner 断言 actions(verbose/filters) 生成的 request JSON，schema(batch,...,child_action) 的 native_args，query_one_shot(output_format='xout') 的返回值；session 管理方法用 fake manager 断言转发。
- [ ] `xverif_mcp/src/xverif_mcp/adapters/xentry.py:27,29,39` (high) — 补 (config+fragments) 的 inline 用例断言 request 字段，以及 output_format='xout' 的头部/字段断言。
- [ ] `xverif_mcp/src/xverif_mcp/adapters/xloc.py:26,28` (high) — 对三个入口用默认 xout 断言渲染文本包含 action 头与关键字段（与 CLI 输出对齐），避免默认路径长期无测。
- [ ] `xverif_mcp/src/xverif_mcp/xdebug_contracts.py:52,87,128,136` (high) — 补直接单测：action_spec('no.such') is None、session_contract('no.such') is None、select_resource_variant 对 expr.normalize 的 0 变体/2 变体输入均返回 None。

### python-xverif-loop

- [ ] `xverif_mcp/src/xverif_loop/wrapper.py:161,195,398,404,477,509,520` (high) — 补 dispatch 级参数用例：debug.session.open 仅给 name 断言 INVALID_PARAMS + 'provide one of'；debug.session.close 传 'all' 与 mode='yaml' 断言 INVALID_ARGUMENT；native.request tool='xdbg'/output_format='yaml' 断言 INVALID_PARAMS；native.request 传 action='session.open' 无 name 断言走 transient 而非 SESSION_OPEN_FAILED。
- [ ] `xverif_mcp/src/xverif_loop/wrapper.py:358,365` (high) — 在 test_loop_wrapper_uds 用 params={} 发 server.shutdown 断言 {"ok":True,"shutdown":True} 且连接被关闭；server.shutdown_if_idle 用 sdk_free_scheduler_manager=True 且无 session 的 service 断言成功关闭。
- [ ] `xverif_mcp/src/xverif_loop/wrapper.py:386,391,414,429,437,442,447,449-451,455,457,464` (high) — 用 fake tool（如 `false`/测试内 fixtool）建 LoopWrapperService(mode='direct') 后逐个调用 cov.session.open/list/doctor/close/kill/gc 与 debug.session.list/doctor/gc，断言返回结构（session/summary 字段）与错误语义。
- [ ] `xverif_mcp/src/xverif_loop/wrapper.py:513` (medium) — 在 UDS 层发 native.request（tool=xdebug、request 无 action、output_format=json），用 fake 工具断言返回 transport 信封或 LSF_STDIO_LOOP_FAILED，并验证临时 loop 被 terminate。
- [ ] `xverif_mcp/src/xverif_loop/wrapper.py:1018,1023-1024,1029,1048-1050` (high) — 与 #358 同一用例即可覆盖：断言进程/连接在 server.shutdown 后被关闭、uds.ndjson 含 shutdown.begin/end、以及 server 端 _stop 被置位。
- [ ] `xverif_mcp/src/xverif_loop/wrapper.py:1155,1159-1160` (medium) — 若确认该入口保留，则补 `server_main(['--socket',p,'--backend','lsf'])` 用例；否则连同 client_main 一起删除（见 #client_main）。
- [ ] `xverif_mcp/src/xverif_loop/native_cli.py:128` (high) — 用指向尚不存在的多级目录的 --socket 启动 manager，断言父目录 mode 为 0700。
- [ ] `xverif_mcp/src/xverif_loop/native_cli.py:325,494,498,547-548,553,557` (high) — 补 CLI 级用例：`xdebug_lsf --json a b` 断言 stderr usage + rc=2；`xcov_lsf --request` 断言 rc=2；stdin 传 `[1]` 断言 INVALID_REQUEST。
- [ ] `xverif_mcp/src/xverif_loop/native_cli.py:351-353,355,490,543` (high) — 补三条 CLI 用例：xdebug_lsf --xout -（断言按 xout 输出）、xcov_lsf --once --json -（断言 --once 被接受且不影响结果）、用假 backend 返回只有 json 的 transport 断言回落 JSON。
- [ ] `xverif_mcp/src/xverif_loop/sessions/loop_session.py:1346,1603` (high) — 补两条 manager 级用例：xcov 会话 query(limits={...}) 断言 INVALID_ARGUMENT/error_layer=wrapper；query(output_format='yaml') 断言 INVALID_OUTPUT_FORMAT。
- [ ] `xverif_mcp/src/xverif_loop/sessions/loop_session.py:499` (medium) — 用一个 open 时返回 ok=false 的假 xcov 工具（或在 open_args 注入非法参数让后端拒绝）断言 error.code=SESSION_OPEN_REJECTED 且 cleanup.backend_cleanup='not_applicable'。
- [ ] `xverif_mcp/src/xverif_loop/sessions/loop_session.py:616,630,1683-1684,1689` (high) — 补两条用例：open_session(name, fsdb, run_manifest=<可读 json>) 断言 backend 收到 target.run_manifest 且 public_json().resource_identity.content_identity=='manifest_declared'、manifest_sha256 与本地 sha256 一致；open_session(native_open_args={'foo':'bar'}) 断言透传（可用假工具回显请求）。
- [ ] `xverif_mcp/src/xverif_loop/sessions/loop_session.py:1554-1556,1560,1564-1568` (high) — 补 manager 级用例：让 fake xdebug 返回 error，再分别用 retrieve(output_format='envelope') 与 retain_transport_envelope=True + output_format='xout' 调用，断言 out['json'] 被替换为 shaped、out['error'] 与 shaped.error 一致。
- [ ] `xverif_mcp/src/xverif_loop/sessions/session_manager.py:189,197,436,445,455,464,555,563,715,728` (high) — 补 manager 级用例：open_session(name='1bad') 断言 INVALID_SESSION_NAME；query(session_id=None) 断言 SESSION_REQUIRED；对 unknown id 调 query/close/doctor/kill 断言 SESSION_NOT_FOUND 且响应可序列化。
- [ ] `xverif_mcp/src/xverif_loop/sessions/session_manager.py:584,650-652` (high) — 补用例：xcov 会话进入 dead 后 close 断言走 kill 分支并返回 cleanup；manager.list_sessions(include_tombstones=True) 断言 tombstones 数组元素含 tombstone=True 与 summary.tombstone_count。
- [ ] `xverif_mcp/src/xverif_loop/env_config.py:115,119,121,125,179,205,216,218,220,227,230` (high) — 按错误码补 parametrize 用例（load_environment_config(tmp 配置) 与 capture_variables(..., includes=[...]) 各一组），断言 EnvironmentConfigError 文案。
- [ ] `xverif_mcp/src/xverif_loop/env_config.py:141-142` (medium) — 补单测：observed_environment_fingerprint(['A','B'], {'A':'1'}) 与 environment_fingerprint({'A':'1'}) 不相等，且缺失变量导致 fingerprint 变化。
- [ ] `xverif_mcp/src/xverif_loop/env_config.py:265-283` (high) — 用 capsys+tmp_path 跑 capture_main(['--dry-run']) 与 capture_main(['--output', path, '--force']) 断言输出、0600 权限与返回码；并补一条非法 --include 返回 2。
- [ ] `xverif_mcp/src/xverif_loop/config.py:254,303` (medium) — 补两条用例：resolve_mcp_runtime_config({'XVERIF_MCP_FAKE_LSF':'0'}) 断言 fake_lsf=False；{'XVERIF_LSF_SESSION_QUEUE':'gpu'} 断言 runtime.session_queue=='gpu'。
- [ ] `xverif_mcp/src/xverif_loop/remote_env.py:52-54` (high) — 加一条不 exec 的进程内单测：monkeypatch os.execvpe 记录 (cmd, argv, env)，调用 main(['--','/bin/true'])，断言 VERIFIED_FINGERPRINT_ENV 被写入且 exec 参数正确；54 行可作为不可达兜底保留。
- [ ] `xverif_mcp/src/xverif_loop/xdebug_errors.py:20,30,42,58` (high) — 直接对 forbidden_native_session_error('session.kill', backend='cov') 与 (None) 断言 correct_example.tool；对 translate_native_example_for_query 传入含 limits/output 的 error 断言 args 合并结果。

### cpp-xdebug-infra

- [ ] `xdebug/src/api/xout_renderer.cpp:33-66,109,131-134,168-181` (medium) — 在 native_xout 用例中补齐：带 warnings 的响应、带 suggested_next_actions 的响应、带 data.findings 的响应、带 summary 差异的错误响应，断言段落标题与行内容。
- [ ] `xdebug/src/api/text_response_builder.cpp:131,516-524,576` (low) — 在 text_response_builder 单测中直接构造含 CR/TAB/超长字符串与 min_value 对象的响应，断言转义与截断结果。
- [ ] `xdebug/src/api/help_text.cpp:12-13` (low) — 二选一：删除 C++ -h 分支与 help_text() 收敛到 wrapper；或增加直接执行 xdebug/xdebug -h 的测试并断言与 help.txt 一致。
- [ ] `xdebug/src/api/action_catalog.cpp:265-268` (low) — 在 native_xout 中增加 schema/batch/child_action 用例，断言 selected_child 与 schema_path 行。
- [ ] `xdebug/src/api/dispatcher.cpp:201-279,417-692,924,1517-1519` (high) — 新增 contract 用例：publish 后用 target.run_manifest 打开 session（正例）；再覆盖 manifest 缺失/非 JSON/字段多余/state 非 published/size 或 sha256 不符等反例，断言 RESOURCE_PROVENANCE_MISMATCH 及 manifest_path/resource/actual_sha256 字段。
- [ ] `xdebug/src/api/dispatcher.cpp:1162-1191` (high) — 补 session 用例：写入 last_active 过期且 engine 不可达的记录，设置 XDEBUG_SESSION_IDLE_TIMEOUT_SEC=1 调 session.gc，断言 removed[0].reason=idle_timeout 及 registry 被移除。
- [ ] `xdebug/src/api/dispatcher.cpp:1282-1336,2041` (medium) — 新增 batch 用例：给一个慢 child（引擎 forward）设置极小 limits.timeout_ms，断言 BATCH_TIMEOUT、失败 index 与后续 child 未执行；并断言 child 收到的 limits.timeout_ms 被裁剪。
- [ ] `xdebug/src/api/dispatcher.cpp:910-913,967-979` (low) — 补两条用例：target 使用相对 daidir 打开并断言 JSON 中路径为绝对路径；同一 combined 资源重复 session.open 并断言 advisories.match_kind=same_combined_resource。
- [ ] `xdebug/src/session/session_catalog.cpp:155-164` (medium) — 在 test_session_catalog.cpp 中对 tcp_transport 记录调用 session_list_record_json，断言 host/bind_host/port 输出；或补 session.open transport=tcp 的集成用例。
- [ ] `xdebug/src/api/stdio_loop.cpp:100-109,157-165,206-220,341-343` (medium) — 补两条 loop 用例：请求带 payload_format="xout"/"json" 断言 envelope 的 payload_format 与 xout/json 字段；另一条关闭 stdin 断言进程 0 退出并写出 loop.stdin_eof 审计。
- [ ] `xdebug/src/api/resource_resolver.cpp:12-16` (low) — 在 action registry/resolver 单测中用数字型 required arg 触发 variant 匹配，断言选中对应 variant。
- [ ] `xdebug/src/main.cpp:62-262,265-306` (high) — 新增 CLI 用例：构造带 hashed 日志目录的 session 后依次断言 log doctor --json 的 rows、log tail --lines N 的截断、log bundle --out 的 tar 内容，以及 --redact 不包含原始明文。
- [ ] `xdebug/src/main.cpp:299-340,355-357` (high) — 与 log 用例合并覆盖：至少断言 doctor/tail/bundle 三个子命令与 unknown log argument、missing --session、missing --out 三种错误退出码。
- [ ] `xdebug/src/main.cpp:344-350` (low) — 如需保留 C++ 分支，增加直接执行 xdebug/xdebug -h 的用例并与 help.txt 对齐；否则删除该分支减少重复。
- [ ] `xdebug/src/main.cpp:48,366` (low) — 补 CLI 用例：xdebug --text / xdebug --xout 处理故意非法的请求（开文件失败、坏 JSON），断言退出码与 xout 文本包含 code/message。

### cpp-xdebug-core

- [ ] `xdebug/src/core/schema/runtime_schema_validator.cpp:1204,1208,1210` (high) — 在 contract 测试里分别发送缺 args 的 axi.export（缺 time_range）、list.delete（缺 signal/index）、apb.config.load（缺 config/config_path），断言 error.required_any_of 精确等于对应数组。
- [ ] `xdebug/src/core/transport/file_exchange.cpp:274,592` (medium) — 单测：①写入 done/*.json 并把 mtime 改为很旧（utimes），设 XDEBUG_FILE_DONE_TTL_SEC=1，调用 file_exchange_gc，断言文件被删；②先用 file_exchange_claim_one 产生带 claimed_at_us 的 claim，再以 claim_timeout_ms=0 调 file_exchange_scan_stale_claims，断言返回 failed/<id>.stale_claim.json。
- [ ] `xdebug/src/core/logging/action_log.cpp:329` (medium) — 单测：构造 context 超过 kMaxLine 但不含这两个键的事件，调用 log_action_event，断言 payload_sidecars.context 存在且 context 只剩 sidecar 引用。
- [ ] `xdebug/src/core/logging/action_log.cpp:436` (medium) — 单测：设 XDEBUG_LOG_PATH_MODE=full 后调用 request_summary_for_log，断言 target.daidir 保持原始路径（不带 <path:sha256:> 前缀）。
- [ ] `xdebug/src/core/session/transport_common.h:288-328` (high) — 补 session 级集成测试：session.open args.transport=tcp, bind_host=127.0.0.1, port=0，随后 value.at 走该 session，断言响应 ok 且 endpoint.json/registry 记录 host/port/auth_token；该用例同时覆盖 connect_tcp 与 TCP 握手。
- [ ] `xdebug/src/core/npi/time_contract.cpp:30-31,105-114,130-131,138-140,321-324,327` (medium) — 补三个用例：①value.at time="10fs" 断言 ps 级结果；②event.find/list.export 带 render_time_unit=auto 的时间范围，断言 us/ns 选择与 is_integral_in_unit 生效；③auto 下 1000ns→"1us"、1500ps→"1500ps" 的量级断言。
- [ ] `xdebug/src/core/common/env_config.cpp:333-338` (medium) — 补 CLI 用例：`xdebug log bundle --session <id> --out <tgz> --redact`，断言 tar 包生成、包内路径为 hash 模式、且原路径未出现；同时覆盖 xdebug_log_path_mode 与 redact_path_for_log。
- [ ] `xdebug/src/core/common/path_utils.cpp:119-120` (medium) — 补一个设置 XDEBUG_DEBUG=1 的会话用例：session.open 后执行一次 value.at，断言 ~/.xverif/xdebug/.../debug.log 存在且含 "=== xdebug engine server debug"；该用例同时覆盖 debug_log_path 与调试日志链路。
- [ ] `xdebug/src/core/common/sha256.cpp:102-104` (high) — 单测：在 tree/ 下建子目录与文件，调用 sha256_directory_tree，断言两次运行 digest 稳定、加入子目录后 digest 改变、且与扁平目录 digest 不同。
- [ ] `xdebug/src/core/diagnostic_error.h:183-185` (high) — 补 contract 用例：{"action":"schema","args":{"action":"value.at","kind":"bogus"}}，断言 error.code=INVALID_ENUM、error.invalid_arg=args.kind、error.example_note 存在且 error.correct_example 为 schema 形态。

### cpp-xdebug-engine

- [ ] `xdebug/src/engine/server.cpp:109,113,164,166-171,178-182,1097-1098,1271-1272` (medium) — 加一条 session 测试以 XDEBUG_DEBUG=1 启动引擎，断言 session 目录下 debug log 内含 server.start/transport 行。
- [ ] `xdebug/src/engine/server.cpp:711-715,730-736` (high) — 加契约用例：waveform-only session 调用 trace.driver 断言 DESIGN_NOT_LOADED；value.at 传 render_time_unit=ms 断言 TIME_UNIT_INVALID。
- [ ] `xdebug/src/engine/server.cpp:1109-1158` (high) — 增加 tcp loopback 会话测试（transport=tcp、无 auth 失败），断言 session.port>0、endpoint 文件 host/port 与查询可用，顺带覆盖 auth token 生成。
- [ ] `xdebug/src/engine/server.cpp:615-618,1241-1244` (medium) — 加一条短超时（1s）session.open 后不查询、等待引擎退出的测试，断言 lifecycle 含 server.idle_timeout 且 socket 消失。
- [ ] `xdebug/src/engine/engine_query.cpp:121-125,1060-1147` (low) — 低优先级；可加 C++/shell 单测直接调用内部 binary 的 ai 子命令覆盖文件输入与错误分支。
- [ ] `xdebug/src/engine/service/actions/waveform/value_at.cpp:168-269` (high) — 加 value.at 用 apb/axi/stream 选择器的成功用例（先 config.load），以及不存在的 config 名断言 CONFIG_NOT_FOUND。
- [ ] `xdebug/src/engine/service/actions/waveform/value_at.cpp:308-374,481,499-539,591-636,664,692-705` (high) — 为这些错误语义各加一条契约用例（重复 times、伪造 entry_offsets key、聚合信号、无 clock 的 edge），断言 code/invalid_arg。
- [ ] `xdebug/src/engine/service/actions/waveform/scope_list.cpp:150,158,160,171-172,184,186,207,217,256-366,434-483,580-588` (medium) — 补 design 层的 interface/interface_array/modport fixture 与 source=merged 用例，并测非法 source/kind/正则/路径。
- [ ] `xdebug/src/engine/service/actions/combined/trace_x_origin.cpp:107,144,213,217,349-355,370-371,408-451,468-470,508-530,565-583,597-622,660,713-745,825-826,853-855` (medium) — 按 limit/offset/loop/动态 select 各加 combined fixture 用例，断言 termination/limitations/chain 选择。
- [ ] `xdebug/src/engine/service/actions/protocol/axi_export.cpp:70-150,176-203,212,231` (high) — 使用 AXI VIP fixture 增加 axi.export 成功用例（tsv/csv 各一），断言 preview 行、total/returned/truncation 与导出文件内容。
- [ ] `xdebug/src/engine/service/actions/stream/stream_export.cpp:34-104,139-307` (high) — 补 stream.export 参数负例（非法 file_format、cache_scope、kind、time_range，及 not-found stream），断言 code/invalid_arg/correct_example。
- [ ] `xdebug/src/engine/service/actions/stream/stream_validate.cpp:36-86,134-148,175-208,220,239-242,263,279` (high) — 补 stream.validate 负例：不存在 stream、dynamic+line_limit、非法 cache_scope、非法 time_range。
- [ ] `xdebug/src/engine/service/actions/stream/stream_query.cpp:89-93,218-224,267-326,360-361,400-415,462,491,551-643` (high) — 补 stream.query 的 first_stall/last_stall/packet_at/packet_window 正向用例与 filter/time_range 负例。
- [ ] `xdebug/src/engine/service/actions/waveform/event_export.cpp:44-45,52,59-60,96,105-166,189-239,276-310,323-394` (high) — 补 event.export 成功用例（json + 文件输出）与事件配置负例，至少覆盖 mode/line_limit/output.file_format。
- [ ] `xdebug/src/engine/service/actions/waveform/event_find.cpp:54,105,107,192-323,374` (high) — 补 event.find 负例（缺 clock、非法 edge/sample_point/reset、非法 mode/line_limit）并断言错误 code 与 invalid_arg。
- [ ] `xdebug/src/engine/service/actions/waveform/verify_conditions.cpp:72-135,142-212,257-262,311-312` (high) — 补 verify.conditions 参数负例与含 unknown 求值的正向用例，断言 summary.unknown_count 与错误 code。
- [ ] `xdebug/src/engine/service/actions/protocol/protocol_statistics_filter.cpp:71-138,190-277` (high) — 补 axi/apb/ahb.statistics 的 filter 组合用例（secure/exclusive/cacheable/ids）与非法枚举负例。
- [ ] `xdebug/src/engine/service/actions/protocol/axi_query.cpp:172-208,219,245-298,341-350,362,382-443` (high) — 补 axi.query 的 time_range、id filter、query=last/last_stall 等用例与负例。
- [ ] `xdebug/src/engine/service/actions/protocol/axi_analysis.cpp:33-91,125-147,226-248` (high) — 补 axi.analysis 的 latency/osd/pending 与空窗口用例、非法 analysis 负例，并补 axi.statistics filter 负例。
- [ ] `xdebug/src/engine/service/actions/protocol/axi_config_load.cpp:54-58,77,82-84,94-96,103-105,116-118,147-148,152,154,159,162,168,170` (high) — 补 AXI config.load 负例（缺失信号、宽度不匹配、多 bit 控制信号），断言 INVALID_ARGUMENT 与 signals[].status。
- [ ] `xdebug/src/engine/service/actions/protocol/ahb_export.cpp:38-130,174,196,205` (high) — 补 AHB/APB export 的非法 direction、地址过滤错误、time_range 倒序、非法 file_format 负例。
- [ ] `xdebug/src/engine/service/actions/protocol/ahb_query.cpp:26,51,58-59,68-74,79-80` (high) — 补协议 cursor/query 的空时间窗、非法 op、缺失 config 与分析失败（破坏信号路径）用例。
- [ ] `xdebug/src/engine/service/actions/waveform/list_export.cpp:57,61,70,78,80,88,91,98,105-106,117,124-125,131,133-139,141-143,152,154-157,164,166-167,179` (high) — 补 list.export 运行期用例（正常 tsv + line_limit 截断 + 缺失 name/time/output 负例）。
- [ ] `xdebug/src/engine/service/actions/waveform/list_load.cpp:44-49,64-79,90-104,169-172` (high) — 补 list 系列参数负例与边界（空 list、重复 signal、非法 index 0/负数/超界、first_change 无变化）用例。
- [ ] `xdebug/src/engine/service/actions/waveform/scope_roots.cpp:92,97,107,109-110,115-116,155-167,259-316` (medium) — 补 design session 的 scope.roots 与 source=wave 未加载的错误用例，并覆盖 multiple/mismatch reason。
- [ ] `xdebug/src/engine/service/actions/design/expr_normalize.cpp:25-115` (high) — 补 expr.normalize 传 signal+line_limit 的 design session 用例，断言 summary/expr/assignment/rhs_signals 与 line_limit 冲突错误。
- [ ] `xdebug/src/engine/service/actions/design/signal_canonicalize.cpp:42,48-55,62-63,65-66,70-71,76` (medium) — 补多候选与 limits.max_results=1 的正向用例，断言 candidates/truncated/analysis_complete。
- [ ] `xdebug/src/engine/service/actions/design/design_action_helpers.h:8-53` (high) — 补 design action 的 missing/unknown signal 负例，断言 code、invalid_arg、correct_example.action。
- [ ] `xdebug/src/engine/service/trace_source_path_formatter.cpp:573-603,687-695` (medium) — 用带 line/file 的 design fixture 跑 trace.driver，断言 source_path/source window；或为这两个函数加 C++ 单测（可 mock handle）。
- [ ] `xdebug/src/engine/service/engine_action_handler.cpp:141-157,230-231,259-260` (medium) — 补 xout 输出用例，构造带 common_blocks/findings 数组的 response（或选择会产生它们的 action），断言文本行。
- [ ] `xdebug/src/engine/service/actions/waveform/clock_point_query.cpp:17,20,29,99-100,111-126,130,166-167,190-204` (medium) — 补 clock/point 查询与 trace.active_driver 的非法 offset/time、边界时间与空结果用例。
- [ ] `xdebug/src/engine/service/actions/protocol/apb_config_load.cpp:45-67` (high) — 补各协议/stream/event config.load 的缺字段与非法路径负例，以及 config.list 的 store 失败/空列表断言。
- [ ] `xdebug/src/engine/service/actions/waveform/waveform_cursor_delete.cpp:49` (medium) — 补 waveform.cursor 的非法 name/index/position 负例，断言错误 code 与 invalid_arg。
- [ ] `xdebug/src/engine/service/actions/waveform/nwave_rc_generate.cpp:47-115` (medium) — 补 nwave.rc.generate 的缺参/坏配置/未知信号用例，以及 typed adapter 的非法 end time 用例。
- [ ] `xdebug/src/engine/service/offset_args.cpp:22-24,42-43,47,55-56,64-65,68-69,74-75,78-79,85-88,90,94-95,101-102,107-108,112-113,118-119,127-128,135-136,141-142,146` (medium) — 补 offset 非法形态（unit=time 无 duration、cycles 越界、duration 非有限）与 --debug 启动用例。

### cpp-xdebug-waveform

- [ ] `xdebug/src/waveform/axi/axi_analyzer.cpp:791-805,951-976` (high) — 在 xdebug/tests/contract 或 synthetic AXI VIP 用例补 cursor op=prev 与 axi.analysis analysis=osd，断言 index/at_begin/at_end 及 osd.read/write 的 max/min/avg/samples。
- [ ] `xdebug/src/waveform/apb/apb_analyzer.cpp:590-594,607-621,630,651-656` (high) — 补 apb.transaction.cursor op=prev 及“先 begin/next 再 prev、重复查询”用例，断言 found/index/at_begin/at_end。
- [ ] `xdebug/src/waveform/server/service/context.cpp:165-279,319-333,353-373,394-395` (high) — 补一个 time_range 使用 {"around":"100ns","before":"10ns","after":"20ns"} 的 signal.changes 用例，断言 resolve 后 begin/end 与返回的 time 范围。
- [ ] `xdebug/src/waveform/server/service/signal_analysis.cpp:27-46,89-403,411-416,437,474-570,629-636,672-860,1008-1015,1123-1136,1230-1365` (high) — 在 xdebug/tests/contract 增加各 action 的反向用例（缺字段/非法枚举/别名冲突/offset 非法），断言 error.code、invalid_arg 与 message 片段；无需改实现。
- [ ] `xdebug/src/waveform/server/service/signal_inspect.cpp:9-43,104-155,359-413,518-524,565-718` (high) — 补三类 action 的非法参数用例（checks 非数组、check.type 未知、payloads 空、handshake data 空），断言 INVALID_REQUEST 与 invalid_arg/expected/allowed_types 字段。
- [ ] `xdebug/src/waveform/server/service/query_actions.cpp:21-56,64-330,401-488,550-670` (high) — 新增 axi.channel.stall 运行用例（aw/w/b/ar/r 各一次，断言 stall 计数与 reason），并补 transfer_window/latency_outlier 的缺 name、非法 threshold、非法 channel 反向用例。
- [ ] `xdebug/src/waveform/service/config_support.cpp:26-370` (high) — 在 contract 测试补 apb/axi/ahb/event config.load 的反向用例（未知字段、缺 signal、negedge+sample_point、security_bit=3），断言 config 错误码与 args 路径；这是当前最大的可测缺口之一。
- [ ] `xdebug/src/waveform/event/event_manager.cpp:58-248` (high) — 补 event.config.load 的反向用例（缺 clock、signals 为空、sample_point 非法、field alias 不存在），断言 INVALID_REQUEST/字段名。
- [ ] `xdebug/src/waveform/cache/analysis_size_estimator.cpp:67-68,82-84,160` (medium) — 补 stream.query/stream.export 使用 sop/eop + beat_fields 的 packet 用例，断言 analysis cache bytes 估算与 est 字段；顺带核对 160 行减去 sizeof(packet) 的语义。
- [ ] `xdebug/src/waveform/common/clock_sampling.cpp:42,50,67-68,83-84,120-121,178-187,243-244,271-272,379-380,411-412,444,460-461,472-473,555-560,573-575,636-645,683-684,691,742-769` (high) — 补 clock_sample 用 dual 边沿、非法 edge/sample_point、超出 max 时间的 point query/statistics 用例，断言错误码与 sample_point 语义。
- [ ] `xdebug/src/waveform/io/edge_index.cpp:38-52,74,93-94,224-366,462-528,541-545` (medium) — 用 test_value_reader/test_clock_sampling 增加空 clock、单边沿、cycle 偏移越界、level1/strict 语义用例；断言 found/out_of_range 与错误码。
- [ ] `xdebug/src/waveform/io/value_reader.cpp:21-27,60-61,82-127,147-164,181-191,231-240,269-280` (medium) — 补 signal.changes/value.at 对不存在信号、聚合信号、offset 越界的反向用例，断言 status_text 与错误码；这些同时能覆盖 status_text 的 4 个 case。
- [ ] `xdebug/src/waveform/list/list_manager.cpp:30-68,157-224,263-323` (high) — 补 list.create/list.load/list.add/list.delete 的反向用例（空 name、重复 signal、不存在 list），断言 StoreStatus 与错误码。
- [ ] `xdebug/src/waveform/cursor/cursor_manager.cpp:24-122,157-170,190-302` (high) — 补 cursor action 的反向用例（非法 name 字符、未知字段、重复 name、不存在 cursor），断言错误码。
- [ ] `xdebug/src/waveform/stream/stream_analyzer.cpp:39-984,1019-1091,1600-1638` (high) — 补 stream.validate/describe 的反向配置用例（缺 data、sop/eop 不成对、interleaving 缺 channel_id），以及 stream.query 的 x/z 数据与 stall 场景；防御分支用注入。
- [ ] `xdebug/src/waveform/service/rc_generator.cpp:66-634` (high) — 补 nwave.rc.generate 用例：udec/oct/asc/ieee754、2comp/1comp/magn、analog point/pwl、raw_expr、非法 radix/空心 signal，断言生成的 .rc 选项与错误。
- [ ] `xdebug/src/waveform/event/event_analyzer.cpp:18-552` (high) — 补 event.find 的表达式用例（十进制/十六进制 literal、&&/||/!/比较、括号错误、未知 alias）与 event.config.load 的缺 clock/reset 反向用例；这些同时覆盖 event_expr.h 委托路径。
- [ ] `xdebug/src/waveform/common/offset_args.cpp; xdebug/src/waveform/common/time_spec.cpp; xdebug/src/waveform/common/clock_sample_parse.cpp:offset_args.cpp:22-146; time_spec.cpp:34-129; clock_sample_parse.cpp:25-115` (high) — 补 signal/axi/apb 查询的 offset/time_range/clock 非法参数用例，断言错误码与 args 路径；可与 config 反向用例共用参数化表。
- [ ] `xdebug/src/waveform/stream/stream_config.cpp; xdebug/src/waveform/stream/stream_manager.cpp:stream_config.cpp:44-274; stream_manager.cpp:37-115,142-157` (high) — 补 stream.config.load 反向用例（缺 vld、sop 无 eop、interleaving 缺 channel_id、stable_fields 旧字段、坏 JSON、空 streams），断言错误码与字段路径。
- [ ] `xdebug/src/waveform/stream/stream_expr.cpp; xdebug/src/waveform/stream/stream_exporter.cpp:stream_expr.cpp:35-93,163-194,306-390,475-476; stream_exporter.cpp:95-96,139-142,172-173` (medium) — 补 stream 表达式用例（0x/0b literal、位宽不一致的 &|^、select、concat、括号错误）与含/不含 packet_stable_fields 的导出用例。
- [ ] `xdebug/src/waveform/axi/axi_transaction_tracker.cpp; xdebug/src/waveform/axi/axi_exporter.cpp; xdebug/src/waveform/axi/axi_transaction_json.cpp; xdebug/src/waveform/ahb/ahb_phase_decoder.cpp; xdebug/src/waveform/io/offset.cpp; xdebug/src/waveform/common/reset_config.cpp; xdebug/src/waveform/common/security_state.h:tracker 145,182,232,369,375-376; exporter 21-22; transaction_json 103; phase_decoder 64-65,71; offset 11,13,28-29,32-33; reset_config 27-28,33-34; security_state 105-106,109-110` (medium) — 在现有 AXI VIP/单测中补 reset 中途、beat 数不匹配、多 beat、hburst=6/7、dual/negedge offset、缺 reset 字段用例；这些用例小且可直接断言输出字段。
- [ ] `xdebug/src/waveform/apb/apb_exporter.cpp; xdebug/src/waveform/ahb/ahb_exporter.cpp:apb_exporter.cpp:26-31,95-126; ahb_exporter.cpp:95-126` (high) — 补 apb.export/ahb.export 成功用例（含逗号/引号字段、宽度不一致信号），断言 tsv/csv 列、unresolved_filter_count 与 width_diagnostics。
- [ ] `xdebug/src/waveform/value/value_collection.cpp; xdebug/src/waveform/filter/value_filter.cpp:value_collection.cpp:54-67,167-231; value_filter.cpp:25-32,63-64,91-92,109-110,154` (high) — 补 stream/axi/apb query 的非法 literal、非法 range、match_mode 非法、未声明 alias 用例，断言错误码与字段。

### cpp-xdebug-combined-design

- [ ] `xdebug/src/combined/active_trace_service.cpp:71-73,97` (medium) — 在 active_semantics 或 interface_port_root 中增加 x[3]/x[3:0] 作为 active_driver 查询信号，并断言 node.signal 归一化为 parent、值读取与 driver 关系正确。
- [ ] `xdebug/src/combined/active_trace_service.cpp:197-204,253-256,462-486,502-513,922-923,951-953,1099` (medium) — 用 interface_port_root 增加 active_driver 对 interface/modport 端口及其成员查询，断言 alias_kind=interface_modport/module_port、alias_candidates 与 termination=ambiguous 的分支。
- [ ] `xdebug/src/combined/active_trace_service.cpp:264,270,273` (medium) — 在 active_driver 测试中补 limits.max_time_steps=1/0、max_trace_signals=1，断言 summary.truncation_scopes 与 limitations 文本。
- [ ] `xdebug/src/combined/active_trace_service.cpp:1027` (medium) — 改用 make_handler_error/make_error 统一错误合同，并在 native_xout 或 combined 测试中断言 error.code= SIGNAL_NOT_FOUND 与 missing_name。
- [ ] `xdebug/src/combined/active_trace_service.cpp:616-618` (medium) — 对 active_semantics_tb.u_dut.multiple_driver_out 增加 trace.active_driver 查询，断言 termination=ambiguous、termination_detail=multiple_active_candidates。
- [ ] `xdebug/src/combined/active_trace_service.cpp:628-701,730-741,783` (medium) — 构造“二级 hop 的输入端口连接但 FSDB 无 active 证据”的 fixture（或在 zero-evidence DUT 中加一级端口），断言 alias/port 节点、edge、root_driver=primary_input 和 termination。
- [ ] `xdebug/src/combined/active_trace_chain.cpp:250-254` (medium) — 补一个 alias/端口目标不存在或动态下标导致 hop 缺失的用例，断言 termination=signal_not_found 及 detail。
- [ ] `xdebug/src/combined/active_trace_chain.cpp:314-332` (medium) — 在 zero-evidence DUT 上查询“无 active 证据的模块输入端口”并断言 hop 继续到 parent_src；同时用自环端口或 max_depth=0 覆盖 loop/depth frontier。
- [ ] `xdebug/src/combined/active_trace_chain.cpp:379-382` (medium) — 增加含 assign/force 的 fixture，查询被 force 驱动的信号，断言 termination=force、driver_kind=force。
- [ ] `xdebug/src/combined/active_trace_chain.cpp:563` (medium) — 在 native_xout 或 combined 测试中补不存在信号用例，断言错误码与 missing_name。
- [ ] `xdebug/src/combined/active_trace_common.h:45,50,55` (medium) — 增加 control-only（if/case 控制、无直接赋值）与 release 的设计用例；或确认 NPI 不返回 control 语句后删除这些映射。
- [ ] `xdebug/src/combined/active_trace_common.h:252-253,268,291` (medium) — 用 if_root_tb.u_sink.bus.data 这类“端口连到 interface 成员再带子段”的路径断言 target_signal 重建正确。
- [ ] `xdebug/src/combined/trace_x_origin_chain_identity.h:89` (high) — 在单测中交换实参（through_module_and_modport 作为 lhs）或构造左侧含 port hop 的用例，断言前缀计数对称。
- [ ] `xdebug/src/design/control_dep/control_dep.cpp:16-38` (medium) — 用含 always/initial/if/while/case/reg/bitvar 等控制信号的 DUT 查询 trace.driver，断言 display_info 类型名；或简化该映射。
- [ ] `xdebug/src/design/control_dep/control_dep.cpp:56-68` (medium) — 在 control_dep 单测/DUT 中用 if (bus.ready)、if (data[3]) 作为控制条件，断言 trace.driver 的 control_dependencies 包含对应信号。
- [ ] `xdebug/src/design/control_dep/control_dep.cpp:409-422,435-437` (medium) — 构造组合条件（如 (a & b) == 1、data[3:0] > 0）并查询被条件赋值的信号，断言 control_dependencies 中提取出所有 operand 信号。
- [ ] `xdebug/src/design/control_dep/control_dep.cpp:495-528,546,553-554,586-590` (medium) — 在 design fixture 中增加 while、wait、case 和命名 begin 的 always 块，查询被控信号并断言 control_dependencies 的 file/line/evidence_complete。
- [ ] `xdebug/src/design/ast/ast_extractor.cpp:44-64` (medium) — 在 design fixture 中查询 rhs 含 data[3:0]、interface 引用成员的信号，断言 trace.driver 返回的 expr/signal 归一化到基础信号。
- [ ] `xdebug/src/design/ast/ast_extractor.cpp:69-102` (medium) — 增加包含 + - * == != && || ~ & | ^ ?: {} 和 cast 的 RHS fixture，断言 assignments[].rhs.op 语义名；可同时覆盖 select_to_json。
- [ ] `xdebug/src/design/ast/ast_extractor.cpp:131-163` (medium) — 用带 data[3:0]、data[i]、+:/ -: 位选的 fixture 查询 trace.driver/trace.load，断言 rhs.kind=part_select/bit_select/indexed_part_select 及 base_signal。
- [ ] `xdebug/src/design/ast/ast_extractor.cpp:174,177-179,192-200,222-228` (medium) — 补含 parameter 比较、ref_obj、无法识别的 NPI 表达式节点的 fixture；并构造 collector 返回空但 AST 含 signal 的表达式触发 222-228。
- [ ] `xdebug/src/design/signal/signal_finder.cpp:17-20` (medium) — 补 signal.resolve / trace.driver 对不存在信号的运行时用例（native_xout 已有 error_family=signal 的框架），断言 error.code 与 missing_name。
- [ ] `xdebug/src/design/signal/signal_finder.cpp:37,44,51-63` (medium) — 用 uart/p3 design fixture 查询 port、enum、struct、ref_obj 信号，断言 matches[].type 与 file/line 回退结果。
- [ ] `xdebug/src/design/common/xdebug_design_paths.cpp:148-149` (medium) — 加一个设置 XDEBUG_DEBUG=1 的 session 用例（或 C++ 单测直接调用路径 helper），断言 debug.log 路径创建与 0600 权限。
- [ ] `xdebug/src/design/protocol/protocol.h:30-32` (medium) — 与 xdebug_design_debug_log_path 一起用一个 XDEBUG_DEBUG=1 的运行时用例覆盖；否则删除该 wrapper 直接调用路径函数。
- [ ] `xdebug/src/design/hierarchy/relationship_walker.cpp:39,55-62` (medium) — 补 scope.list 不带 path 的 design 用例，断言返回多个 root 且 root_found=true；并覆盖 generate/其它 scope 类型的 internal_scope 名称。
- [ ] `xdebug/src/design/trace/trace_engine.cpp:271-279,294` (medium) — 增加 always_ff/always_comb 中带 if 条件的赋值与纯常量赋值，查询 trace.load 断言 condition_use/statement_only 记录。
- [ ] `xdebug/src/design/trace/trace_engine.cpp:205,312,431-455` (medium) — 补充无源文件位置的控制依赖、表达式 RHS、无结果查询等用例，断言 confidence/confidence_reason 与 has_incomplete_evidence。
- [ ] `xdebug/src/design/trace/trace_engine.cpp:469,472,477-478` (medium) — 为 trace.driver/trace.load 增加 role=driver/load 与 no_statement_only=true 用例；为 expr.normalize signal 变体增加 line_limit=1，断言过滤/截断。
- [ ] `xdebug/src/design/trace/trace_engine.cpp:577-592` (medium) — 与 ast_extractor 的位选用例合并：查询 rhs 含 data[3:0]/interface 成员的信号，断言 driver/load 结果信号名归一化。

### cpp-xcov

- [ ] `xcov/src/actions/catalog.cpp:52` (high) — 在 stdio-loop 测试中发送 action=no.such.action，断言 error.code=UNKNOWN_ACTION 且 request_id 回显。
- [ ] `xcov/src/api/protocol.cpp:54-56,225,244-245` (medium) — 增加 xout 断言：导出含 evidence 的行、多 scope scope.summary、非对象 item 列表。
- [ ] `xcov/src/core/fs.cpp:49-50,58,143,157,181` (high) — 用子进程环境补 env 覆盖与相对输出路径测试。
- [ ] `xcov/src/core/run_manifest.cpp:396-400,403-408` (medium) — 构造单文件资源或 file-kind 负例覆盖该契约分支。
- [ ] `xcov/src/coverage/ucapi_loader.cpp:24,36,42` (medium) — 用子进程 env -u 覆盖两种解析路径（可在 dlopen 前失败即可）。
- [ ] `xcov/src/coverage/ucapi_backend.cpp:2150-2171,2183-2207,2610-2656` (high) — 增加“先排除真实 leaf/instance family 再 remove/restore”的 C++ round-trip 测试。
- [ ] `xcov/src/coverage/ucapi_backend.cpp:63,72-73,90-93,1340-1343,1365-1368,1422,1426-1428,1508-1509,1528,1534-1535,1624-1626` (medium) — 增加 limit=0/小 hint 上限与 assert/functional metric 的测试。
- [ ] `xcov/src/coverage/ucapi_backend.cpp:1784,1900-1904,1981-1984,1997-2015,2040-2044,2102,2269-2273,2666-2667,2691-2692` (high) — 为 assertion/leaf/toggle 各加 strict 拒绝已覆盖目标的回归，并覆盖 instance add 时 assertion delta 生成。
- [ ] `xcov/src/coverage/ucapi_backend.cpp:339-342,392,1113-1114,2244-2246,2306-2308,2364-2394,2430-2436,2707-2717,2813,2817,3117-3123` (medium) — 需要针对性夹具/手工 EL 覆盖；不要当作 dead code。
- [ ] `xcov/src/exclusion/el_parser.cpp:29-37,139,242-243,258-259,262,264-265,268-270` (high) — 增加带转义、块注释、空行的 EL 载入测试。
- [ ] `xcov/src/exclusion/el_parser.cpp:103-104,142-146,149,413-459,479,522-523,525-526,540,548,553,558-598,642-646,671-672,688-689,694-727` (high) — 用 Python 参考实现导出含 FSM/Branch/Condition/Toggle/Assert 的 EL 再 load，覆盖这些分支。
- [ ] `xcov/src/exclusion/csv_parser.cpp:163-166,168-169` (high) — 导出带逗号/引号 reason 的 CSV 并断言内容。
- [ ] `xcov/src/session/session.cpp:13,15,18-19,89,92,94,96` (high) — 增加 cache_dir 不存在/只读目录的成功与失败用例。
- [ ] `xcov/src/main.cpp:65,77,79,83,87-91,204-209,212-213` (high) — 补超长行、文件输入与指纹 env 三个传输用例。
- [ ] `xcov/src/actions/dispatch.cpp:173-189` (high) — 在 Loop 中调用 schema（request/response 各一次）并断言 schema 对象与非法 kind 的 SCHEMA_INVALID。
- [ ] `xcov/src/actions/dispatch.cpp:377-379,381-384,386-387,393-397,440-444,451,472-473,490-491,510-511,513-514,516,529-534,577` (high) — 增加 query 参数矩阵（exclude/case/evidence file/line）与按 name 升序排序的用例。
- [ ] `xcov/src/actions/dispatch.cpp:760-762,769-773` (high) — 补 scope.children 空 scope 与 scope.search 带 scope 的用例。
- [ ] `xcov/src/actions/dispatch.cpp:667-668,826,854-856,870,873,884,900,927-929` (high) — 增加 metrics/scope 组合与零 coverable 夹具。
- [ ] `xcov/src/actions/dispatch.cpp:970,991,1025,1053,1115,1139-1141,1364,1436,1560,1562,1564,1566-1567` (high) — 用 comprehensive fixture 构造 excluded/零 coverable/无 :: 的 covergroup。
- [ ] `xcov/src/actions/dispatch.cpp:1194,1197-1198,1726-1727,1740-1744,1751,1840,1856-1862,1880,2262-2263,2281,2288,2311-2312,2326-2328,2331,2574-2579` (high) — 增加 assertion/toggle/functional remove 与 EL+CSV 混合记录回归。
- [ ] `xcov/src/actions/dispatch.cpp:2651-2652,2666,2669-2682,2715-2720,2737-2738,2760-2761` (medium) — 用手工/参考实现导出的无 scope 前缀 EL 再 load。
- [ ] `xcov/src/actions/dispatch.cpp:3219-3220,3225-3230,3289-3290,3315,3320-3341,3349-3350,3389,3685,3746-3753,3779-3780,3813,4030-4043,4048-4053,4068-4071,4088,4098,4105,4124-4125,4260-4261` (high) — 增加 assertion/toggle/functional CSV apply/format 与 instance remove 回归。
- [ ] `xcov/src/actions/dispatch.cpp:3489-3496,3549-3551` (medium) — 增加 assertion 排除后导出 EL 并再 load 的 round-trip。
- [ ] `xcov/src/actions/dispatch.cpp:49,1945` (medium) — 补 CRLF 源文件与设置 TMPDIR 的两个小用例。

## 进度

- 2026-12-08 batch 1：xbit CLI（conv/slice/index/concat/repeat/trunc/zext/sext/reverse/mask/align/popcount/onehot/onehot0/gray2bin/bin2gray/check、signed/4-state）6 个测试、21 个 subtest；`xbit.unit` 16 passed。
- 2026-12-08 batch 1：xloc resolve/context/stats/annotate 的 xout、annotate 无 map、raw 成功、CRLF/无行尾；7 个测试；`xloc.unit` 46 passed。
- 局部覆盖率：xbit.unit-only 77%（cli.py 94%、ops.py 66%、check.py 91%）；xloc.unit 84%（resolver 95%、stats 96%、xout 83%）。
- 2026-12-08 batch 2：xentry JSON config、YAML 注释/空行/空标量、error/validate xout、request_id、description/fragment metadata、validate+fragments；6 个测试；`xentry.unit` 27 passed。
- 2026-12-08 batch 2：xwaveform 常量信号、unknown 采样、min 更新、全 unknown null stats、cursor_count 下限、loader KeyError、CLI 默认文本输出；6 个测试；`xwaveform.unit` 10 passed。
- 2026-12-08 batch 3：xsva unbounded delay、$rose/$fell/$stable/$changed/$isunknown/$onehot/$onehot0/$countones、explain --markdown、lint --property、assume/cover/inline assert；5 个测试；`xsva.core` 140 passed、`xsva.cli` 17 passed。
- 2026-12-08 batch 4：xverif_mcp stateless adapter 成功路径（bit conv/slice/check、entry inline config/fragments/xout、loc resolve/context/stats xout、xsva list/scan/parse/explain）；5 个测试；`xverif_mcp.unit` 312 passed。
- 2026-12-08 batch 5：xverif_loop env_config 变量/文档/指纹/capture_main、runtime config、xdebug_errors 示例翻译、remote_env exec 校验；loop wrapper session.open/close/native.request/shutdown 参数契约；`xverif_mcp.unit` 322 passed、`xverif_mcp.process` 242 passed（regression）。
- 2026-12-08 batch 6：session manager invalid name/SESSION_REQUIRED/SESSION_NOT_FOUND、close 后 tombstone 列表；native LSF 位置参数/--request 缺文件、--xout、--once、非对象 JSON；`xverif_mcp.process` 247 passed（regression）。
- 2026-12-08 batch 7：xcov `format_directory` check/write/idempotent、CLI stdin/--request/--json/xout、query sort/filter、default_cache_root、gap payload 过滤/URG 文本、scope.summary/children 默认顶层与 SCOPE_NOT_FOUND；`xcov.unit` 188 passed。
- 2026-12-08 batch 8：C++ `sha256_directory_tree` 增加嵌套子目录 digest 变化用例；`xdebug.cpp_unit` 通过。
- 2026-12-08 batch 9：xcov NPI backend `tests()`/`top_scopes()`/`expand_xml_instances()`，functional exclusion coverage_ref add/remove 往返；`xcov.urg_backend` 10 passed（regression）。
- 2026-12-08 batch 10：xdebug `session.gc` 空闲且 engine 不可达的 idle_timeout 清理；`xdebug.session` 42 passed（regression）。
- 2026-12-08 batch 11：xdebug `log doctor`/`log tail`/`log bundle` 成功路径，以及 missing --session / missing --out / unknown subcommand / unknown arg 错误退出码；`xdebug.session` 43 passed（regression）。
- 2026-12-08 batch 12：APB VIP `apb.transaction.cursor` begin/next/prev 往返，断言 index 1→2→1；`xdebug.apb_vip` 1 passed（nightly）。
- 2026-12-08 batch 13：`stream.export` 非法 kind 与非法 file_format 反向用例，断言 INVALID_ARGUMENT/INVALID_REQUEST/SCHEMA_INVALID 及 invalid_arg；`xdebug.stream` 2 passed（fast）。
- 2026-12-08 batch 14：`exclude.csv.validate` 超过 10 条错误时的 total/returned/truncation_scopes 计数修正，并增加 12 条 object-not-found 行的截断测试；`xcov.unit` 189 passed（fast）。
- 2026-12-08 batch 15：xdebug `log bundle --redact` 路径，校验 redacted tar 生成与成员；`xdebug.session` 43 passed（regression）。
- 2026-12-08 batch 16：批次 1-15 后重跑 `coverage-fast`，1246 passed；Python 71.88% line / 60.02% branch（较起点 68.91/56.44 提升 2.97pp/3.58pp），xdebug C++ 63.40% / 32.86%；`coverage-check` PASS。
- 2026-12-08 batch 17：xdebug `session.open` + `target.run_manifest` 正例（发布 manifest、校验 content identity/sha256）与篡改 sha256 的 `RESOURCE_PROVENANCE_MISMATCH` 反例；`xdebug.session` 44 passed（regression）。
- 2026-12-08 batch 18：EL 文件前导/尾随 `//` 注释与空行加载，经 `exclude.load` + CSV 导出仍保留 annotation；`xcov.cpp_actions` 99 passed（regression，真实 UCAPI VDB）。
- 2026-12-08 batch 19：批次 1-18 后重跑 `coverage-full`：1968 passed / 3 skipped / 0 failed；Python 84.93% line / 74.10% branch，xdebug C++ 78.25% / 40.75%，xcov C++ 82.05% / 43.14%；full baseline 已更新，fast/full `coverage-check` 均 PASS。
- 2026-12-08 batch 20：`export.functional_coverage` 显式 scope；先从全量导出选一个有 gap 的 scope，再断言 scoped URG 导出只含该 scope/子 scope；`xcov.modinfo_complex` 6 passed（nightly）。
- 2026-12-08 batch 21：AXI VIP `axi.transaction.cursor` begin→next→prev，断言 index 1→2→1；`xdebug.axi_vip` 1 passed（nightly）。
- 2026-12-08 batch 22：`value.at` 等价 canonical time（75ns 与 0.075us）重复拒绝，断言 INVALID_ARGUMENT/args.times[1]/unique canonical waveform points；`xdebug.session` 45 passed（regression）。
- 2026-12-08 batch 23：`value.at` 不存在的 signal 返回 `SIGNAL_NOT_FOUND`（invalid_arg=args.signal）；`xdebug.session` 46 passed（regression）。
- 2026-12-08 batch 24：`value.at` `entry_offsets` 未知 key，断言 INVALID_ARGUMENT、invalid_arg 与 available_values（sig_a/sig_b）；`xdebug.value_reader` 18 passed（fast）。
- 2026-12-08 batch 25：`list.create` + 1-based `list.delete` 成功删除，越界 index 断言 `PRECONDITION_FAILED`；`xdebug.session` 47 passed（regression）。
- 2026-12-08 batch 26：`list.create` 后补 `list.show` 与 `list.validate` 成功断言，再执行 1-based `list.delete`；`xdebug.session` 47 passed（regression）。
- 2026-12-08 batch 27：`list.add` 成功、重复添加（CONFIG_ALREADY_EXISTS）、未知 signal（SIGNAL_NOT_FOUND），与 list.show/validate/delete 组合；`xdebug.session` 47 passed。
- 2026-12-08 batch 28：waveform-only session 调 `trace.driver` 断言 `INVALID_REQUEST`（设计动作不接受纯波形会话）；`xdebug.session` 48 passed（regression）。
- 2026-12-08 batch 29：`session.list` 活跃 session 可见、force close 后同名不再出现；`xdebug.session` 49 passed（regression）。
- 2026-12-08 batch 30：`list.export` 实际写出 artifact（文件或目录非空），list.create→export 端到端；`xdebug.session` 50 passed（regression）。
- 2026-12-08 batch 31：批次 1-30 后再次 `coverage-full`：1976 passed / 3 skipped / 0 failed；Python 84.95% line / 74.11% branch，xdebug C++ 78.40% / 40.86%，xcov C++ 82.05% / 43.14%；fast/full coverage-check 均 PASS。
- 2026-12-08 batch 32：未知 session id 的 `session.close`/`session.doctor` 断言 `SESSION_NOT_FOUND`，已移除的 `session.kill` 断言 `UNKNOWN_ACTION`；`xdebug.session` 51 passed（regression）。
- 2026-12-08 batch 33：`signal.changes` 反向 time_range（begin>end）断言错误码；`xdebug.session` 52 passed（regression）。
- 2026-12-08 batch 34：`exclude.add` 过期 coverage_ref 返回 `EXCLUSION_APPLY_FAILED`，断言 `detail.atomic_result=none_applied`、`rollback_performed`、`successful_count=0`；`xcov.unit` 190 passed（fast）。
- 2026-12-08 batch 35：`session.open` run_manifest 负数：missing file、invalid JSON、draft state、unknown root field，均断言 RESOURCE_PROVENANCE_MISMATCH 与 manifest_path；`xdebug.session` 52 passed（regression）。
- 2026-12-08 batch 36：run_manifest 的 `size_bytes` 不匹配与 resource unknown field，均断言 RESOURCE_PROVENANCE_MISMATCH；focused `xdebug.session -k run_manifest_provenance` passed。
- 2026-12-08 batch 37：`list.first_change` 在 list.create/add 后成功执行；focused `xdebug.session -k list_delete_removes` passed。
- 2026-12-08 batch 38：`signal.changes` 正常 time_range 成功（data.changes 为 list），并保留反向 time_range 错误断言；`xdebug.session` 52 passed（regression）。
- 2026-12-08 batch 39：`list.export` 非法 `file_format=bogus` 断言 INVALID_ARGUMENT/UNSUPPORTED_FORMAT/INVALID_REQUEST；focused `xdebug.session -k list_export_writes` passed。
- 2026-12-08 batch 40：`signal.changes` 不存在的 signal 断言 `SIGNAL_NOT_FOUND`；focused `xdebug.session -k inverted_time_range` passed。
- 2026-12-08 batch 41：`signal.statistics` 正常 clock/time_range 成功，断言 summary.signal、transition_count、evidence；`xdebug.session` 53 passed（regression）。
- 2026-12-08 batch 42：`signal.statistics` 不存在的 signal 断言 `SIGNAL_NOT_FOUND`；focused `xdebug.session -k signal_statistics_success` passed。
- 2026-12-08 batch 43：`list.load` replace 与 append 模式，加载后 list.show 可见；`xdebug.session` 54 passed（regression）。
- 2026-12-08 batch 44：`list.show`/`list.delete` 不存在的 list 分别断言 `LIST_NOT_FOUND`/`CONFIG_NOT_FOUND`；`xdebug.session` 54 passed（regression）。
- 2026-12-08 checkpoint：批次 1-44 后全仓 `pytest --xverif-gate fast` 1259 passed（721 deselected）。
- 2026-12-08 batch 45：批次 1-44 后重跑 `coverage-fast`：1259 passed；Python 71.88% line / 60.04% branch，xdebug C++ 64.03% / 33.28%（较上次 63.40/32.86 提升 0.63pp/0.42pp）；fast/full coverage-check 均 PASS。
- 2026-12-08 batch 46：批次 1-45 后 `coverage-full`：1981 passed / 3 skipped / 0 failed；Python 84.96% line / 74.15% branch，xdebug C++ 78.51% / 40.96%，xcov C++ 82.05% / 43.14%；fast/full coverage-check 均 PASS。
- 2026-12-08 batch 47：EL annotation 含转义引号/反斜杠，导出 EL 后新 session load + CSV export 保留内容；`xcov.cpp_actions` 100 passed（regression）。
- 2026-12-08 batch 48：`scope.children` 叶子 scope 返回空 items，`scope.search` 带 scope 时结果均在 top 子树；`xcov.cpp_actions` 101 passed（regression）。
- 2026-12-08 batch 49：`scope.children` direct（recursive=False）与 recursive=True 行数关系及 scoped search 边界；`xcov.cpp_actions` 101 passed（regression）。
- 2026-12-08 batch 50：AXI VIP 增加 `axi.analysis` 非法 analysis/direction 与缺失 config 的负数断言（INVALID_REQUEST/CONFIG_NOT_FOUND）；`xdebug.axi_vip` 1 passed（nightly）。
- 2026-12-08 batch 51：修复 Python `resolve_container_records` 使用 `items()` 时 `_exclude_targets` 已被剥离、导致 functional covergroup 容器永远 `EXCLUSION_RESOLVE_FAILED` 的缺陷；改用 `gap_items("functional")` 保留 locator，新增 URG 容器 add/remove 测试；`xcov.modinfo_complex` 7、`xcov.unit` 190、`xcov.urg_backend` 10 passed。
- 2026-12-08 batch 52：修复 functional container resolver 后最终 `coverage-full`：1984 passed / 3 skipped / 0 failed；Python 85.14% line / 74.53% branch，xdebug C++ 78.52% / 40.98%，xcov C++ 82.19% / 43.21%；fast 1259 passed；fast/full coverage-check 均 PASS。
- 2026-12-08 batch 53：`SessionManager.open` 的 cache_dir 不存在时断言 `CACHE_DIR_NOT_FOUND` 与明确提示；`xcov.modinfo_complex` 8 passed（nightly）。
- 2026-12-08 batch 54：`SessionManager.open` 已存在的 cache_dir 成功打开并返回 session id；`xcov.modinfo_complex` 9 passed（nightly）。
- 2026-12-08 batch 55：xcov stdio-loop 超过 1MiB 的请求行返回 `REQUEST_BUDGET_EXCEEDED`（含 max_request_bytes 证据）；`xcov.cpp_actions` 102 passed（regression）。
- 2026-12-08 batch 56：xcov stdio-loop ready 回显 `XVERIF_LSF_ENV_VERIFIED_FINGERPRINT`；`xcov.cpp_actions` 103 passed（regression）。
- 2026-12-08 batch 57：修复 functional resolver 后最终 `coverage-fast`：1259 passed；Python 71.88% line / 60.02% branch，xdebug C++ 64.03% / 33.29%；fast/full coverage-check 均 PASS。
- 2026-12-08 batch 58：`list.validate` 缺失 list 断言 `LIST_NOT_FOUND`，补齐 show/delete/validate 三种缺失错误码；focused `xdebug.session -k list_load_config` passed。
- 2026-12-08 batch 59：批次 1-58 后 `xdebug.session` 全量 54 passed，确认 list.show/delete/validate 与 session/list 变更无回归。
- 待办：xentry、xwaveform、xsva、xcov、xverif_mcp、xverif_loop、C++ 各模块；最终重跑 coverage-fast/full。
- 2026-12-08 checkpoint：批次 1-4 后全仓 `pytest --xverif-gate fast` 1228 passed（709 deselected）；剩余 xcov、xverif_loop、C++ 各模块与部分 medium/low test_gap。
- 2026-12-08 覆盖率 checkpoint：批次 1-6 后 Python fast 覆盖率 71.01%（17694 行中 12565 覆盖，分支 59.09%），较 batch 前 68.91% 提升 2.10pp；该次运行仅 no-fake policy 失败，已调整 session manager 测试 fixture 后通过。
- 2026-12-08 checkpoint：批次 1-6 后全仓 `pytest --xverif-gate fast` 1238 passed（718 deselected）。
- 2026-12-08 checkpoint：批次 1-7 后全仓 `pytest --xverif-gate fast` 1243 passed（718 deselected）。
- 2026-12-08 checkpoint：批次 1-14 后全仓 `pytest --xverif-gate fast` 1246 passed（720 deselected）。

## 已确认阻塞/不可构造缺口

- 暂无。此前的 xcov functional container 问题已定位为产品缺陷并修复（batch 51）；xdebug aggregate root 已由 `xdebug.aggregate_rejection` 覆盖。
