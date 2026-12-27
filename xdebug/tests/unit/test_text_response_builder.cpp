#include "api/text_response_builder.h"
#include "api/xout_renderer.h"

#include <cassert>
#include <string>

using namespace xdebug;

int main() {
    TextResponseBuilder out("xdebug");
    out.emit_header("trace.driver");
    out.emit_section("summary");
    out.emit_kv("signal", "top.u.valid");
    out.emit_kv("known", true);
    out.emit_kv("count", 2);
    out.emit_kv("empty", Json::array());
    out.emit_section("rows");
    out.emit_row({"n0", "top.u.valid", "reg with spaces"});
    out.emit_warning("W", "line1\nline2");
    std::string text = out.str();
    assert(text.find("@xdebug.trace.driver.v1") == 0);
    assert(text.find("summary:\n  signal: top.u.valid\n  known : true\n  count : 2") != std::string::npos);
    assert(text.find("rows:\n  n0 top.u.valid reg with spaces") != std::string::npos);
    assert(text.find("warnings:\n  code  message\n  W     line1\\nline2") != std::string::npos);
    assert(text.find("empty") == std::string::npos);

    Json response = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "value.at"},
        {"data", {
            {"signal", "top.clk"},
            {"time", "10ns"},
            {"value", Json{{"value", "'h1"}, {"known", true}}},
            {"known", true}
        }}
    };
    text = render_xout_response(response);
    assert(text.find("@xdebug.value.at.v1") == 0);
    assert(text.find("data:\n  signal: top.clk\n  time  : 10ns") != std::string::npos);
    assert(text.find("value : 'h1") != std::string::npos);

    Json compact_summary_response = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "demo.summary"},
        {"summary", {
            {"status", "written"},
            {"output_written", true},
            {"row_count", 2},
            {"total_count", 2},
            {"returned_count", 2},
            {"scan_complete", true},
            {"analysis_complete", true},
            {"response_truncated", true},
            {"truncation_scopes", Json::array({"response_rows"})},
            {"requested_range", {{"begin", "0ns"}, {"end", "20ns"}}},
            {"output", {{"path", "artifacts/out"},
                        {"meta_path", "artifacts/out.meta.json"},
                        {"file_format", "tsv"}}}
        }},
        {"data", Json::object()}
    };
    text = render_xout_response(compact_summary_response);
    assert(text.find("status            : written") != std::string::npos);
    assert(text.find("output_written") == std::string::npos);
    assert(text.find("row_count") == std::string::npos);
    assert(text.find("total_count       : 2") != std::string::npos);
    assert(text.find("returned_count    : 2") != std::string::npos);
    assert(text.find("truncation_scopes : response_rows") != std::string::npos);
    assert(text.find("requested_range   : 0ns..20ns") != std::string::npos);
    assert(text.find("output.path       : artifacts/out") != std::string::npos);
    assert(text.find("output.meta_path  : artifacts/out.meta.json") != std::string::npos);
    assert(text.find("output.file_format: tsv") != std::string::npos);

    Json session_open_response = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "session.open"},
        {"session", {{"session_id", "wave0"}, {"mode", "waveform"},
                     {"transport", "uds"}, {"fsdb", "waves.fsdb"},
                     {"socket_path", "private.sock"}}},
        {"summary", {{"status", "opened"}}},
        {"data", Json::object()}
    };
    text = render_xout_response(session_open_response);
    assert(text.find("status    : opened") != std::string::npos);
    assert(text.find("session_id: wave0") != std::string::npos);
    assert(text.find("mode      : waveform") != std::string::npos);
    assert(text.find("transport : uds") != std::string::npos);
    assert(text.find("fsdb      : waves.fsdb") != std::string::npos);
    assert(text.find("socket_path") == std::string::npos);

    Json sized_value = {
        {"value", "32'h4000000c"},
        {"bits", "01000000000000000000000000001100"},
        {"known", true},
        {"width", 32}
    };
    assert(json_to_xout_value(sized_value) == "32'h4000000c");

    Json unsized_hex = {{"value", "'h22"}, {"known", true}};
    assert(json_to_xout_value(unsized_hex) == "'h22 width_unknown");

    Json binary_value = {{"value", "'b1010"}, {"known", true}};
    assert(json_to_xout_value(binary_value) == "'b1010 width_unknown");

    Json decimal_value = {
        {"value", "8'd143"}, {"known", true}, {"width", 8}};
    assert(json_to_xout_value(decimal_value) == "8'd143");

    Json unknown_value = {
        {"value", "4'hx"},
        {"bits", "10xz"},
        {"known", false},
        {"width", 4}
    };
    assert(json_to_xout_value(unknown_value) == "4'hx bits=10xz");

    Json z_value = {
        {"value", "8'hzz"},
        {"bits", "zzzzzzzz"},
        {"known", false},
        {"width", 8}
    };
    assert(json_to_xout_value(z_value) == "8'hz bits=zzzz_zzzz");

    Json decimal_xz_value = {
        {"value", "8'bx01xx10x"},
        {"bits", "x01xx10x"},
        {"known", false},
        {"width", 8},
        {"requested_value_format", "dec"},
        {"effective_value_format", "bin"},
        {"value_format_reason", "decimal cannot preserve per-bit X/Z"}
    };
    assert(json_to_xout_value(decimal_xz_value) ==
           "8'bx01xx10x requested=dec reason=X/Z");

    Json field_map = {
        {"data", sized_value},
        {"seq", Json{{"value", "16'h000c"}, {"bits", "0000000000001100"}, {"known", true}, {"width", 16}}}
    };
    assert(json_to_xout_value(field_map) == "data=32'h4000000c seq=16'hc");

    Json table_response = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "stream.query"},
        {"data", {
            {"rows", Json::array({
                Json{{"cycle", 18}, {"time", "185ns"}, {"fields", field_map}}
            })}
        }}
    };
    text = render_xout_response(table_response);
    assert(text.find("cycle  time   fields\n  18     185ns  data=32'h4000000c seq=16'hc") != std::string::npos);
    assert(text.find("bits:") == std::string::npos);
    assert(text.find("known: true") == std::string::npos);

    Json events_response = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "event.export"},
        {"data", {
            {"events", Json::array({
                Json{{"time", "10469.5ns"}, {"signals", Json{{"ready", "1'h0"}, {"valid", "1'h1"}}}},
                Json{{"time", "10470.5ns"}, {"signals", Json{{"ready", "1'h0"}, {"valid", "1'h1"}, {"last", "1'h0"}}}}
            })}
        }}
    };
    text = render_xout_response(events_response);
    assert(text.find("events:\n  time       ready  valid  last\n  10469.5ns  1'h0   1'h1") != std::string::npos);
    assert(text.find("10470.5ns  1'h0   1'h1   1'h0") != std::string::npos);

    Json common_block_response = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "trace.load"},
        {"data", {
            {"rows", Json::array({Json{{"file", "rtl/top.sv"}, {"line", 7}}})},
            {"common_blocks", Json::array({
                Json{{"message", "This is a verified common block."},
                     {"file", "rtl/common/fifo.sv"},
                     {"card", "docs/common/fifo.md"}}
            })}
        }}
    };
    text = render_xout_response(common_block_response);
    size_t rows_pos = text.find("rows:");
    size_t common_pos = text.find("common_blocks:");
    assert(rows_pos != std::string::npos);
    assert(common_pos != std::string::npos);
    assert(common_pos > rows_pos);
    assert(text.find("message file card") == std::string::npos);
    assert(text.find("This is a verified common block.\n  file: rtl/common/fifo.sv\n  card: docs/common/fifo.md") != std::string::npos);

    Json schema_response = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "schema"},
        {"summary", Json{{"action", "trace.driver"}, {"kind", "response"}}},
        {"data", Json{
            {"schema_path", "schemas/v1/actions/trace.driver.response.schema.json"},
            {"schema", Json{
                {"title", "trace.driver response"},
                {"required", Json::array({"api_version", "ok", "action", "summary", "data"})},
                {"properties", Json{{"data", Json{{"type", "object"}}}}}
            }}
        }}
    };
    text = render_xout_response(schema_response);
    assert(text.find("@xdebug.schema.v1") == 0);
    assert(text.find("summary:\n") != std::string::npos);
    assert(text.find("schema_path: schemas/v1/actions/trace.driver.response.schema.json") != std::string::npos);
    assert(text.find("ai_hint") == std::string::npos);
    assert(text.find("\nschema:\n") != std::string::npos);
    assert(text.find("\nschema.required:\n") != std::string::npos);

    Json nested_response = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "demo.nested"},
        {"data", Json{{"validation", Json{
            {"status", "ok"},
            {"clock", Json{{"status", "ok"}, {"edge", "posedge"}}}
        }}}}
    };
    text = render_xout_response(nested_response);
    assert(text.find("\nvalidation:\n  status: ok") != std::string::npos);
    const size_t clock_section = text.find("\nvalidation.clock:\n");
    assert(clock_section != std::string::npos);
    assert(text.find("edge  : posedge", clock_section) != std::string::npos);
    assert(text.find("status: ok", clock_section) != std::string::npos);
    const size_t first_status = text.find("status: ok");
    assert(first_status != std::string::npos);
    const size_t second_status = text.find("status: ok", first_status + 1);
    assert(second_status != std::string::npos);
    assert(text.find("status: ok", second_status + 1) == std::string::npos);

    Json complete_array_response = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "batch"},
        {"data", Json{{"results", Json::array()}}},
    };
    for (int i = 0; i < 25; ++i) {
        complete_array_response["data"]["results"].push_back(
            Json{{"request_index", i}, {"ok", true}});
    }
    text = render_xout_response(complete_array_response);
    assert(text.find("request_index") != std::string::npos);
    assert(text.find("  24             true") != std::string::npos);
    assert(text.find("(+ 5 more)") == std::string::npos);

    Json axi_response = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "axi.query"},
        {"summary", Json{{"name", "axi0"}, {"query_mode", "handshake"}, {"found", true}}},
        {"data", Json{{"transaction", Json{
            {"direction", "write"},
            {"latency", "40ns"},
            {"response_dependency_violation", false},
            {"address", Json{
                {"channel", "aw"},
                {"valid_begin_time", "90ns"},
                {"handshake_time", "100ns"},
                {"addr", 240},
            }},
            {"response", Json{
                {"channel", "b"},
                {"handshake_time", "140ns"},
                {"resp", 0},
            }},
        }}}}
    };
    text = render_xout_response(axi_response);
    assert(text.find("@xdebug.axi.query.v1") == 0);
    assert(text.find("summary:\n  name      : axi0\n  query_mode: handshake\n  found     : true") != std::string::npos);
    assert(text.find("address:\n  channel         : aw\n  valid_begin_time: 90ns\n  handshake_time  : 100ns\n  addr            : 240") != std::string::npos);
    assert(text.find("response:\n  channel       : b\n  handshake_time: 140ns\n  resp          : 0") != std::string::npos);

    Json axi_detailed = axi_response;
    axi_detailed["data"]["transaction"]["data"] = Json{
        {"channel", "w"},
        {"valid_begin_time", "105ns"},
        {"first_handshake_time", "110ns"},
        {"last_handshake_time", "130ns"},
        {"beat_count", 2},
        {"expected_beat_count", 2},
        {"beats", Json::array({
            Json{{"index", 1}, {"handshake_time", "110ns"}, {"data", "11223344"}, {"wstrb", "f"}, {"last", false}},
            Json{{"index", 2}, {"handshake_time", "130ns"}, {"data", "55667788"}, {"wstrb", "f"}, {"last", true}},
        })},
    };
    text = render_xout_response(axi_detailed);
    assert(text.find("data:\n  channel             : w\n  valid_begin_time    : 105ns\n  first_handshake_time: 110ns") != std::string::npos);
    assert(text.find("beats:\n  index  handshake_time  data      wstrb  last\n  1      110ns           11223344  f      false\n  2      130ns           55667788  f      true") != std::string::npos);

    Json axi_not_found = {
        {"api_version", "xdebug.v1"}, {"ok", true}, {"action", "axi.query"},
        {"summary", Json{{"name", "axi0"}, {"query_mode", "handshake"}, {"found", false}}},
        {"data", Json{{"match", Json{{"channel", "aw"}, {"handshake_time", "1ps"}}}}},
    };
    text = render_xout_response(axi_not_found);
    assert(text.find("summary:\n  name      : axi0\n  query_mode: handshake\n  found     : false") != std::string::npos);
    assert(text.find("transaction:") == std::string::npos);

    Json axi_pending = {
        {"api_version", "xdebug.v1"}, {"ok", true}, {"action", "axi.analysis"},
        {"summary", Json{
            {"name", "axi0"}, {"analysis", "pending"},
            {"pending_count", 0}, {"returned_pending_count", 0}, {"truncated", false},
        }},
        {"data", Json{{"pending_transactions", Json::array()}}},
    };
    text = render_xout_response(axi_pending);
    assert(text.find("pending_count         : 0\n  returned_pending_count: 0") != std::string::npos);
    assert(text.find("pending_transactions: [empty]") != std::string::npos);

    Json axi_read = axi_response;
    axi_read["data"]["transaction"]["direction"] = "read";
    axi_read["data"]["transaction"]["address"]["channel"] = "ar";
    axi_read["data"]["transaction"]["response"]["channel"] = "r";
    text = render_xout_response(axi_read);
    assert(text.find("direction                    : read") != std::string::npos ||
           text.find("direction: read") != std::string::npos);
    assert(text.find("response:\n  channel       : r") != std::string::npos);

    Json axi_read_detailed = axi_read;
    axi_read_detailed["data"]["transaction"]["data"] = Json{
        {"channel", "r"},
        {"valid_begin_time", "105ns"},
        {"first_handshake_time", "110ns"},
        {"last_handshake_time", "130ns"},
        {"beat_count", 2},
        {"expected_beat_count", 2},
        {"beats", Json::array({
            Json{{"index", 1}, {"handshake_time", "110ns"}, {"data", "11223344"}, {"resp", "0"}, {"last", false}},
            Json{{"index", 2}, {"handshake_time", "130ns"}, {"data", "55667788"}, {"resp", "0"}, {"last", true}},
        })},
    };
    text = render_xout_response(axi_read_detailed);
    assert(text.find("data:\n  channel             : r\n  valid_begin_time    : 105ns") != std::string::npos);
    assert(text.find("beats:\n  index  handshake_time  data      resp  last\n  1      110ns           11223344  0     false\n  2      130ns           55667788  0     true") != std::string::npos);

    Json axi_error = {
        {"ok", false}, {"action", "axi.query"},
        {"error", Json{
            {"code", "INVALID_ARGUMENT"},
            {"message", "channel and handshake_time must appear together"},
            {"recoverable", true},
            {"error_layer", "handler"},
            {"invalid_arg", "args.query"},
        }},
    };
    text = render_xout_response(axi_error);
    assert(text.find("@xdebug.error.v1") == 0);
    assert(text.find("action     : axi.query") != std::string::npos);
    assert(text.find("invalid_arg: args.query") != std::string::npos);

    Json validation_error = {
        {"ok", false},
        {"action", "value.at"},
        {"error", Json{
            {"code", "INVALID_REQUEST"},
            {"message", "request schema validation failed"},
            {"validation_issues", Json::array()},
        }},
    };
    for (int i = 0; i < 22; ++i) {
        validation_error["error"]["validation_issues"].push_back(
            Json{{"path", "args.field_" + std::to_string(i)},
                 {"message", "is invalid"}});
    }
    text = render_xout_response(validation_error);
    assert(text.find("validation_issues:") != std::string::npos);
    assert(text.find("args.field_4") != std::string::npos);
    assert(text.find("args.field_5") == std::string::npos);
    assert(text.find("issue_count     : 22") != std::string::npos);
    assert(text.find("issues_truncated: true") != std::string::npos);

    Json handler_text = {
        {"ok", true},
        {"action", "any.action"},
        {"text", "@xdebug.any.action.v1\nsummary:\n  ok: true\n"}
    };
    text = render_xout_response(handler_text);
    assert(text == "@xdebug.any.action.v1\nsummary:\n  ok: true\n");

    Json handler_response = {
        {"ok", true},
        {"action", "trace.active_driver_chain"},
        {"summary", {{"termination", "ambiguous"}}},
    };
    const std::string handler_xout =
        "@xdebug.trace.active_driver_chain.v1\n"
        "ambiguous_rhs_samples:\n"
        "  signal time before after\n"
        "  top.rhs 10ns 1'b0 1'b1\n\n";
    text = render_xout_response(handler_response, handler_xout);
    assert(text ==
           "@xdebug.trace.active_driver_chain.v1\n"
           "ambiguous_rhs_samples:\n"
           "  signal time before after\n"
           "  top.rhs 10ns 1'b0 1'b1\n");
    assert(text.find("termination") == std::string::npos);
    assert(text.find("XOUT_BEGIN") == std::string::npos);
    assert(text.find("XOUT_END") == std::string::npos);
    assert(render_xout_transport_payload(handler_response, handler_xout) == text);

    Json error = {
        {"ok", false},
        {"action", "trace.driver"},
        {"error", {
            {"code", "SIGNAL_NOT_FOUND"},
            {"message", "missing\nsignal"},
            {"recoverable", true},
            {"error_layer", "handler"},
            {"example_note", "示例仅说明当前入口参数形态。"},
            {"next_actions", Json::array({"scope.roots", "scope.list"})}
        }}
    };
    text = render_xout_response(error);
    assert(text.find("@xdebug.error.v1") == 0);
    assert(text.find("action      : trace.driver") != std::string::npos);
    assert(text.find("code        : SIGNAL_NOT_FOUND") != std::string::npos);
    assert(text.find("message     : missing\\nsignal") != std::string::npos);
    assert(text.find("error_layer : handler") != std::string::npos);
    assert(text.find("example_note:") != std::string::npos ||
           text.find("example_note :") != std::string::npos);
    assert(text.find("next_actions:") != std::string::npos);
    const std::string ignored_handler_xout = "@xdebug.should.not.pass.v1\n";
    assert(render_xout_response(error, ignored_handler_xout) == text);
    assert(render_xout_transport_payload(error, ignored_handler_xout) == text);

    // X1: Mixed ok+err batch must render BOTH successful child payloads and error details.
    Json mixed_batch = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "batch"},
        {"summary", {{"count", 2}, {"all_ok", false}, {"failed_count", 1}}},
        {"data", {{"results", Json::array({
            Json{{"ok", true}, {"action", "value.at"},
                 {"summary", {{"sampling_mode", "raw_time"}}},
                 {"data", {{"samples", Json::array({
                     Json{{"time", "10ns"}, {"value", Json{{"value", "8'h22"}, {"known", true}, {"width", 8}}}}
                 })}}}},
            Json{{"ok", false}, {"action", "value.at"},
                 {"error", {{"code", "INVALID_REQUEST"}, {"message", "bad arg"},
                            {"invalid_arg", "args.bad"}}}}
        })}}}
    };
    text = render_xout_response(mixed_batch);
    assert(text.find("result_0_:") != std::string::npos);
    assert(text.find("8'h22") != std::string::npos);
    assert(text.find("error_1_:") != std::string::npos);
    assert(text.find("INVALID_REQUEST") != std::string::npos);

    // X3 & X4: Structured diagnostics rendered in emit_error; issue_count not duplicated.
    Json diag_error = {
        {"ok", false},
        {"action", "axi.query"},
        {"error", {
            {"code", "ANALYSIS_MEMORY_LIMIT_EXCEEDED"},
            {"message", "memory limit exceeded"},
            {"recoverable", true},
            {"error_layer", "handler"},
            {"current_estimated_bytes", 123456},
            {"hard_max_bytes", 65536},
            {"protocol", "axi"},
            {"key_summary", "axi:axi0"},
            {"validation", {
                {"status", "invalid"},
                {"issues", Json::array({Json{{"path", "data.x"}, {"message", "bad field"}}})}
            }}
        }}
    };
    text = render_xout_response(diag_error);
    assert(text.find("current_estimated_bytes: 123456") != std::string::npos);
    assert(text.find("hard_max_bytes") != std::string::npos);
    assert(text.find("protocol") != std::string::npos);
    assert(text.find("validation.issues:") != std::string::npos);
    assert(text.find("bad field") != std::string::npos);

    Json dup_check_error = {
        {"ok", false},
        {"action", "value.at"},
        {"error", {
            {"code", "INVALID_REQUEST"},
            {"message", "bad"},
            {"issue_count", 2},
            {"issues_truncated", false},
            {"validation_issues", Json::array({
                Json{{"path", "args.a"}, {"message", "m1"}},
                Json{{"path", "args.b"}, {"message", "m2"}}
            })}
        }}
    };
    text = render_xout_response(dup_check_error);
    const size_t first_ic = text.find("issue_count");
    assert(first_ic != std::string::npos);
    assert(text.find("issue_count", first_ic + 1) == std::string::npos);

    // X6: summary.offset rendered in emit_xout_summary.
    Json offset_summary = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "value.at"},
        {"summary", {
            {"sampling_mode", "raw_time"},
            {"offset", {{"value", 2}, {"unit", "cycle"}, {"edge", "posedge"}}}
        }},
        {"data", Json::object()}
    };
    text = render_xout_response(offset_summary);
    assert(text.find("offset.value") != std::string::npos);
    assert(text.find("offset.unit") != std::string::npos);

    // Regression P0-3: verify.conditions check object with scalarized value + known=true
    // must NOT be misclassified as a logicValue object and must render as a full table.
    Json verify_cond_rsp = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "verify.conditions"},
        {"summary", {{"verdict", "fail"}, {"condition_count", 1}}},
        {"data", {
            {"checks", Json::array({
                Json{{"expr", "a == 8'hff"}, {"known", true}, {"pass", false},
                     {"status", "fail"}, {"time", "95ns"}, {"value", "1'h0"}}
            })}
        }}
    };
    text = render_xout_response(verify_cond_rsp);
    assert(text.find("checks:\n") != std::string::npos);
    assert(text.find("expr") != std::string::npos);
    assert(text.find("a == 8'hff") != std::string::npos);
    assert(text.find("fail") != std::string::npos);
    assert(text.find("95ns") != std::string::npos);
    assert(text.find("1'h0") != std::string::npos);

    // Regression P0-5: null scanned_range (e.g. window.verify zero clock edges) must not throw.
    Json null_range_rsp = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "window.verify"},
        {"summary", {
            {"verdict", "inconclusive"},
            {"scanned_range", {{"begin", nullptr}, {"end", nullptr}}},
        }},
        {"data", Json::object()}
    };
    text = render_xout_response(null_range_rsp);
    assert(text.find("verdict: inconclusive") != std::string::npos);

    // Regression P1-1 & P1-6: batch XOUT keeps child non-scalar summary (output.*,
    // truncation_scopes, requested_range), warnings, common_blocks, and child error candidates.
    Json batch_rich_rsp = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "batch"},
        {"summary", {{"count", 2}, {"all_ok", false}, {"failed_count", 1}}},
        {"data", {
            {"results", Json::array({
                Json{
                    {"ok", true},
                    {"action", "apb.export"},
                    {"summary", {
                        {"status", "written"},
                        {"truncation_scopes", Json::array({"response_preview"})},
                        {"requested_range", {{"begin", "0ns"}, {"end", "100ns"}}},
                        {"output", {{"path", "out/apb"}, {"data_path", "out/apb.tsv"}, {"file_format", "tsv"}}},
                    }},
                    {"data", {
                        {"nested", {{"known", true}, {"name", "item0"}}},
                        {"common_blocks", Json::array({Json{{"file", "rtl/cb.sv"}, {"message", "cb hint"}}})},
                    }},
                    {"warnings", Json::array({Json{{"code", "W1"}, {"message", "child warn"}}})},
                },
                Json{
                    {"ok", false},
                    {"action", "signal.canonicalize"},
                    {"error", {
                        {"code", "AMBIGUOUS_SIGNAL"},
                        {"message", "ambiguous"},
                        {"candidates", Json::array({"top.a", "top.b"})},
                        {"suggested_actions", Json::array({"signal.resolve"})},
                    }},
                },
            })}
        }}
    };
    text = render_xout_response(batch_rich_rsp);
    assert(text.find("output.data_path") != std::string::npos);
    assert(text.find("out/apb.tsv") != std::string::npos);
    assert(text.find("truncation_scopes") != std::string::npos);
    assert(text.find("response_preview") != std::string::npos);
    assert(text.find("0ns..100ns") != std::string::npos);
    assert(text.find("child warn") != std::string::npos);
    assert(text.find("cb hint") != std::string::npos);
    assert(text.find("top.a") != std::string::npos);
    assert(text.find("signal.resolve") != std::string::npos);
    // Regression P1-10: nested object with known=true must NOT leak "<prefix>.known : true".
    assert(text.find(".known") == std::string::npos);

    // Regression P1-4: valid=false and opaque_aggregate logicValue objects.
    Json invalid_lv = {{"value", "'bx"}, {"known", false}, {"has_x", false},
                       {"has_z", false}, {"valid", false}, {"error", "empty raw"}};
    assert(is_xout_scalar_json(invalid_lv));
    assert(json_to_xout_value(invalid_lv).find("invalid(empty raw)") != std::string::npos);

    Json opaque_agg = {{"value", "'b{0101,00xx}"}, {"known", false},
                       {"has_x", true}, {"has_z", false}, {"opaque_aggregate", true}};
    assert(is_xout_scalar_json(opaque_agg));
    assert(json_to_xout_value(opaque_agg) == "'b{0101,00xx}");

    // Regression P1-6: emit_error renders received_bytes, manifest expected_path/actual_path, session_id.
    Json prov_error = {
        {"ok", false},
        {"action", "session.open"},
        {"error", {
            {"code", "RESOURCE_PROVENANCE_MISMATCH"},
            {"message", "mismatch"},
            {"resource", "fsdb"},
            {"expected_path", "/a/waves.fsdb"},
            {"actual_path", "/b/waves.fsdb"},
            {"received_bytes", 999999},
            {"session_id", "s0"},
        }}
    };
    text = render_xout_response(prov_error);
    assert(text.find("expected_path") != std::string::npos);
    assert(text.find("actual_path") != std::string::npos);
    assert(text.find("received_bytes") != std::string::npos);
    assert(text.find("session_id") != std::string::npos);

    // Regression P1-B13: mixed 0 + X/Z hex literals must preserve leading 0s.
    Json mixed_xz = {{"value", "8'h0x"}, {"known", false}, {"width", 8},
                     {"bits", "0000xxxx"}, {"has_x", true}, {"has_z", false}};
    const std::string mixed_rendered = json_to_xout_value(mixed_xz);
    assert(mixed_rendered.rfind("8'h0x ", 0) == 0);
    Json mixed_16 = {{"value", "16'h00xx"}, {"known", false}, {"width", 16},
                     {"bits", "00000000xxxxxxxx"}, {"has_x", true}, {"has_z", false}};
    assert(json_to_xout_value(mixed_16).rfind("16'h00xx ", 0) == 0);
    Json all_x = {{"value", "8'hxx"}, {"known", false}, {"width", 8},
                  {"bits", "xxxxxxxx"}, {"has_x", true}, {"has_z", false}};
    assert(json_to_xout_value(all_x).rfind("8'hx ", 0) == 0);

    // Regression P1-A1: advisories preserve structured fields (existing_session_id, etc.).
    Json adv_rsp = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "session.open"},
        {"summary", {{"status", "opened"}}},
        {"session", {{"session_id", "s2"}, {"mode", "waveform"}}},
        {"advisories", Json::array({
            Json{{"severity", "warning"},
                 {"code", "DUPLICATE_RESOURCE_SESSION"},
                 {"existing_session_id", "s1"},
                 {"existing_mode", "waveform"},
                 {"match_kind", "same_fsdb"},
                 {"message", "Another open session already covers the same FSDB."}},
        })},
    };
    text = render_xout_response(adv_rsp);
    assert(text.find("DUPLICATE_RESOURCE_SESSION") != std::string::npos);
    assert(text.find("existing_session_id") != std::string::npos);
    assert(text.find("s1") != std::string::npos);
    assert(text.find("same_fsdb") != std::string::npos);

    // Regression P1-B11: dynamic-key maps (aggregate.groups) render verbatim in a 2-col table.
    Json agg_rsp = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "event.export"},
        {"summary", {{"status", "preview"}, {"total_count", 6}, {"returned_count", 6}}},
        {"data", {
            {"aggregate", {
                {"count", 6},
                {"group_count", 2},
                {"groups", {{"vld=1'h1", 4}, {"a=1'h1|b=1'h0", 2}}},
            }},
        }},
    };
    text = render_xout_response(agg_rsp);
    assert(text.find("vld=1'h1") != std::string::npos);
    assert(text.find("a=1'h1|b=1'h0") != std::string::npos);
    assert(text.find("vld_1_h1") == std::string::npos);

    // Regression P1-B16: truncated findings must not contradict summary.total_count,
    // and summary.checks array renders compactly.
    Json check_rsp = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "verify.conditions"},
        {"summary", {
            {"verdict", "fail"},
            {"total_count", 5},
            {"returned_count", 1},
            {"response_truncated", true},
            {"checks", Json::array({Json{{"name", "c0"}, {"passed", false}}})},
        }},
        {"data", {
            {"findings", Json::array({Json{{"severity", "error"}, {"message", "fail 1"}}})},
        }},
    };
    text = render_xout_response(check_rsp);
    {
        size_t pos = text.find("finding_count");
        assert(pos != std::string::npos);
        size_t eol = text.find('\n', pos);
        std::string line = text.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        assert(line.size() >= 3 && line.substr(line.size() - 3) == ": 5");
    }
    assert(text.find("checks") != std::string::npos);
    assert(text.find("name=c0") != std::string::npos);

    // Regression P1-B17: deep nested AST objects in arrays preserve depth >= 3 children.
    Json ast_rsp = {
        {"api_version", "xdebug.v1"},
        {"ok", true},
        {"action", "expr.normalize"},
        {"summary", {{"status", "ok"}}},
        {"data", {
            {"ast", {
                {"op", "&&"},
                {"args", Json::array({
                    Json{{"op", "=="}, {"args", Json::array({
                        Json{{"alias", "a"}}, Json{{"literal", "1'h1"}}
                    })}},
                    Json{{"alias", "b"}},
                })},
            }},
        }},
    };
    text = render_xout_response(ast_rsp);
    assert(text.find("alias=a") != std::string::npos);
    assert(text.find("literal=1'h1") != std::string::npos);

    return 0;
}
