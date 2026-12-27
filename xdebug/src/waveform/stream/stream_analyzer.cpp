#include "stream_analyzer.h"
#include "core/output/completeness.h"

#include "../cache/analysis_probe.h"
#include "../cache/analysis_size_estimator.h"
#include "../io/fsdb_scan_utils.h"
#include "../io/fsdb_value_reader.h"
#include "core/value/logic_value.h"

#include "npi_fsdb.h"
#include "npi_L1.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <set>

namespace xdebug_waveform {

std::string format_time(npiFsdbTime t);

namespace {

constexpr std::uint32_t kStreamFingerprintVersion = 1;
const char* kStreamBaseTypeTag = "stream_base_analysis.v1";

void issue(std::vector<StreamValidationIssue>& issues,
           const std::string& severity,
           const std::string& code,
           const std::string& message) {
    issues.push_back(StreamValidationIssue{severity, code, message});
}

std::vector<std::string> sorted_signals(const std::set<std::string>& signals) {
    return std::vector<std::string>(signals.begin(), signals.end());
}

#ifdef XDEBUG_STREAM_DIFFERENTIAL_TEST_BUILD
StreamValue x_value() {
    return StreamValue{"x", false};
}
#endif

unsigned long long parse_user_u64(const std::string& text, bool& ok, std::string& error) {
    xdebug_core::LogicValue literal =
        xdebug_core::parse_user_logic_literal(text);
    if (!literal.valid) {
        ok = false;
        error = literal.error;
        return 0;
    }
    if (xdebug_core::logic_value_has_xz(literal) ||
        literal.bits.size() > 64) {
        ok = false;
        error = "match value must be a known literal up to 64 bits: " + text;
        return 0;
    }
    unsigned long long out = 0;
    for (char c : literal.bits) {
        out <<= 1ULL;
        if (c == '1') out |= 1ULL;
    }
    ok = true;
    return out;
}

bool value_u64(const StreamValue& value, unsigned long long& out) {
    if (!value.known || value.bits.size() > 64) return false;
    out = 0;
    for (char c : value.bits) {
        out <<= 1ULL;
        if (c == '1') out |= 1ULL;
        else if (c != '0') return false;
    }
    return true;
}

bool stream_value_equal(const StreamValue& a, const StreamValue& b) {
    return a.known == b.known && a.bits == b.bits;
}

#ifdef XDEBUG_STREAM_DIFFERENTIAL_TEST_BUILD
ValueFilterMatch match_filter_fields(const std::map<std::string, StreamValue>& fields,
                                     const StreamFilter& filter) {
    ValueFilterMatch combined = ValueFilterMatch::Yes;
    for (const auto& item : filter.fields) {
        auto value = fields.find(item.first);
        if (value == fields.end()) {
            combined = value_filter_and(combined, ValueFilterMatch::Unresolved);
            continue;
        }
        xdebug_core::LogicValue logic =
            xdebug_core::logic_value_from_bits(
                value->second.bits,
                static_cast<int>(value->second.bits.size()));
        const ValueFilterMatch result = match_value_filter(item.second, logic);
        combined = value_filter_and(combined, result);
        if (combined == ValueFilterMatch::No) return combined;
    }
    return combined;
}

std::map<std::string, StreamValue> filter_view(const StreamRow& row) {
    std::map<std::string, StreamValue> fields = row.fields;
    fields.insert(row.packet_stable_fields.begin(), row.packet_stable_fields.end());
    return fields;
}
#endif

std::string stream_value_key(const StreamValue& value) {
    return value.bits.empty() ? "<none>" : value.bits;
}

void parse_sample_value(const std::string& raw, StreamValue& out) {
    std::size_t start = 0;
    if (raw.size() >= 2 && raw[0] == '\'' &&
        (raw[1] == 'b' || raw[1] == 'B' || raw[1] == 'h' || raw[1] == 'H' ||
         raw[1] == 'd' || raw[1] == 'D')) {
        start = 2;
    }
    out.bits.clear();
    out.bits.reserve(raw.size() - start);
    bool known = true;
    for (std::size_t i = start; i < raw.size(); ++i) {
        const char c = raw[i];
        if (c == '0' || c == '1') {
            out.bits.push_back(c);
        } else if (c == 'x' || c == 'X' || c == 'z' || c == 'Z') {
            out.bits.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            known = false;
        }
    }
    if (out.bits.empty()) {
        out.bits = "x";
        known = false;
    }
    out.known = known;
    out.width_reliable = true;
}

#ifdef XDEBUG_STREAM_DIFFERENTIAL_TEST_BUILD
std::string sample_bits_from_raw(std::string text) {
    StreamValue value;
    parse_sample_value(text, value);
    return std::move(value.bits);
}
#endif

Json fields_json(const std::map<std::string, StreamValue>& fields) {
    Json out = Json::object();
    for (const auto& kv : fields) out[kv.first] = stream_value_json(kv.second);
    return out;
}

Json packet_stable_mismatches_json(const std::vector<StreamPacketStableMismatch>& mismatches) {
    Json arr = Json::array();
    for (const auto& mismatch : mismatches) {
        arr.push_back({{"field", mismatch.field},
                       {"cycle", mismatch.cycle},
                       {"time", format_time(mismatch.time)},
                       {"expected", stream_value_json(mismatch.expected)},
                       {"actual", stream_value_json(mismatch.actual)}});
    }
    return arr;
}

Json beat_json(const StreamBeat& beat) {
    return Json{{"cycle", beat.cycle},
                {"time", format_time(beat.time)},
                {"beat_index", beat.beat_index},
                {"fields", fields_json(beat.fields)}};
}

Json beat_preview_json(const std::vector<StreamBeat>& beats) {
    Json head = Json::array();
    Json tail = Json::array();
    size_t n = beats.size();
    size_t head_count = std::min<size_t>(5, n);
    for (size_t i = 0; i < head_count; ++i) head.push_back(beat_json(beats[i]));
    if (n > 5) {
        size_t tail_start = n > 10 ? n - 5 : 5;
        for (size_t i = tail_start; i < n; ++i) tail.push_back(beat_json(beats[i]));
    }
    Json preview = {{"head", head}, {"tail", tail}};
    xdebug_core::set_completeness(
        preview,
        true,
        true,
        n > 10,
        n,
        head.size() + tail.size(),
        n > 10
            ? std::vector<std::string>{"response_beats"}
            : std::vector<std::string>{});
    return preview;
}

} // namespace

struct StreamAnalyzer::Compiled {
    StreamExpression clock;
    StreamExpression vld;
    StreamExpression rdy;
    StreamExpression bp;
    StreamExpression sop;
    StreamExpression eop;
    StreamExpression data;
    StreamExpression channel;
    std::map<std::string, StreamExpression> packet_stable_fields;
    std::map<std::string, StreamExpression> beat_fields;
    std::set<std::string> deps;
    std::map<std::string, std::string> dep_paths;
};

constexpr const char* kResetDependency = "__xdebug_reset";

bool StreamAnalyzer::compile(npiFsdbFileHandle file, const StreamConfig& config, Compiled& c,
                             std::vector<StreamValidationIssue>* issues, std::string& error) {
    auto parse_one = [&](const std::string& label, const std::string& text, StreamExpression& expr) -> bool {
        if (text.empty()) return true;
        std::string parse_error;
        if (!expr.parse(text, parse_error)) {
            error = label + " expression parse failed: " + parse_error;
            return false;
        }
        for (const auto& sig : expr.signals()) c.deps.insert(sig);
        return true;
    };

    if (!parse_one("clock", config.clock_sample.clock, c.clock)) return false;
    if (!c.clock.is_plain_signal()) {
        if (issues) issue(*issues, "WARNING", "CLOCK_COMPLEX",
            "clock expression is not a plain signal; edge detection uses expression dependency changes");
    }
    if (config.has_reset) {
        c.deps.insert(kResetDependency);
        c.dep_paths[kResetDependency] = config.reset.signal;
    }
    if (!parse_one("vld", config.vld, c.vld)) return false;
    if (!parse_one("rdy", config.rdy, c.rdy)) return false;
    if (!parse_one("bp", config.bp, c.bp)) return false;
    if (!parse_one("sop", config.sop, c.sop)) return false;
    if (!parse_one("eop", config.eop, c.eop)) return false;
    if (!parse_one("data", config.data, c.data)) return false;
    if (!parse_one("channel_id", config.channel_id, c.channel)) return false;
    for (const auto& kv : config.packet_stable_fields) {
        StreamExpression expr;
        if (!parse_one("packet_stable_fields." + kv.first, kv.second, expr)) return false;
        c.packet_stable_fields[kv.first] = std::move(expr);
    }
    for (const auto& kv : config.beat_fields) {
        StreamExpression expr;
        if (!parse_one("beat_fields." + kv.first, kv.second, expr)) return false;
        c.beat_fields[kv.first] = std::move(expr);
    }

    for (const auto& sig : c.deps) {
        if (sig == kResetDependency) {
            npiFsdbSigHandle reset = npi_fsdb_sig_by_name(file, config.reset.signal.c_str(), NULL);
            NPI_INT32 reset_width = 0;
            if (!reset) {
                error = "reset signal not found: " + config.reset.signal;
                return false;
            }
            if (!npi_fsdb_sig_property(npiFsdbSigRangeSize, reset, &reset_width) || reset_width != 1) {
                error = "reset signal must resolve to exactly one bit: " + config.reset.signal;
                return false;
            }
            continue;
        }
        auto alias = config.signals.find(sig);
        if (alias == config.signals.end()) {
            error = "stream " + config.name + " expression references unknown signal alias: " + sig;
            return false;
        }
        c.dep_paths[sig] = alias->second;
        if (!npi_fsdb_sig_by_name(file, alias->second.c_str(), NULL)) {
            error = "signal not found for alias " + sig + ": " + alias->second;
            return false;
        }
    }
    return true;
}

bool StreamAnalyzer::validate_static(npiFsdbFileHandle file, const StreamConfig& config,
                                     std::vector<StreamValidationIssue>& issues,
                                     std::string& error) {
    issues.clear();
    if (!stream_name_valid(config.name)) issue(issues, "ERROR", "INVALID_NAME", "invalid stream name");
    if (config.data.empty() && config.beat_fields.empty() && config.packet_stable_fields.empty())
        issue(issues, "ERROR", "MISSING_DATA", "stream requires data, packet_stable_fields, or beat_fields");
    if ((config.sop.empty()) != (config.eop.empty()))
        issue(issues, "ERROR", "PACKET_PAIR", "sop/eop must be configured together");
    if ((config.channel_id_valid == "sop" || config.channel_id_valid == "eop") && !stream_packet_enabled(config))
        issue(issues, "ERROR", "CHANNEL_VALID_REQUIRES_PACKET", "channel_id_valid=sop/eop requires sop/eop");
    if ((config.channel_id_valid == "sop" || config.channel_id_valid == "eop") && config.channel_id.empty())
        issue(issues, "ERROR", "CHANNEL_VALID_REQUIRES_CHANNEL", "channel_id_valid=sop/eop requires channel_id");
    if (config.allow_interleaving) {
        if (!stream_packet_enabled(config))
            issue(issues, "ERROR", "INTERLEAVING_REQUIRES_PACKET", "allow_interleaving requires sop/eop");
        if (config.channel_id.empty())
            issue(issues, "ERROR", "INTERLEAVING_REQUIRES_CHANNEL", "allow_interleaving requires channel_id");
        if (config.channel_id_valid != "every_beat")
            issue(issues, "ERROR", "INTERLEAVING_REQUIRES_EVERY_BEAT_CHANNEL", "allow_interleaving requires channel_id_valid=every_beat");
    }

    Compiled compiled;
    if (!compile(file, config, compiled, &issues, error)) {
        issue(issues, "ERROR", "COMPILE_FAILED", error);
        return false;
    }
    return true;
}

void StreamAnalyzer::configure_repository(
    AnalysisRepository* repository, const std::string& session_id,
    const FsdbIdentity& fsdb_identity) {
    repository_ = repository;
    session_id_ = session_id;
    fsdb_identity_ = fsdb_identity;
    last_cache_error_ = AnalysisCacheError();
}

AnalysisCacheKey StreamAnalyzer::cache_key(
    const StreamConfig& config, AnalysisCacheScope scope,
    npiFsdbTime begin, npiFsdbTime end) const {
    return make_analysis_cache_key(
        "stream", session_id_, fsdb_identity_, kStreamFingerprintVersion,
        normalized_stream_config_semantics(config), scope, begin, end);
}

bool StreamAnalyzer::build_base(npiFsdbFileHandle file,
                                const StreamConfig& config,
                                const StreamQueryOptions& options,
                                StreamBaseAnalysis& base,
                                std::string& error,
                                const AnalysisCacheKey* build_key) {
    base = StreamBaseAnalysis();
    base.requested_begin = options.begin;
    base.requested_end = options.end;
    ClockSampleSpec clock_sample = config.clock_sample;
    if (!normalize_clock_sample_spec(file, clock_sample, error)) return false;
    Compiled compiled;
    if (!compile(file, config, compiled, nullptr, error)) return false;

    if (!config.data.empty()) base.field_schema.push_back("data");
    for (const auto& item : config.beat_fields) {
        if (std::find(base.field_schema.begin(), base.field_schema.end(),
                      item.first) == base.field_schema.end())
            base.field_schema.push_back(item.first);
    }
    for (const auto& item : config.packet_stable_fields)
        base.packet_stable_field_schema.push_back(item.first);
    for (const auto& name : base.field_schema)
        base.field_columns[name] = std::vector<StreamValue>();
    for (const auto& name : base.packet_stable_field_schema)
        base.packet_stable_field_columns[name] = std::vector<StreamValue>();

    std::vector<std::string> deps = sorted_signals(compiled.deps);
    std::vector<std::string> clock_deps = sorted_signals(compiled.clock.signals());
    if (clock_deps.empty()) {
        error = "clock expression has no signal dependency";
        return false;
    }
    std::vector<ClockSampleSignal> clock_signals;
    for (const auto& sig_name : clock_deps) {
        auto path_it = compiled.dep_paths.find(sig_name);
        if (path_it == compiled.dep_paths.end()) {
            error = "clock dependency alias missing from stream signals: " + sig_name;
            return false;
        }
        npiFsdbSigHandle sig = npi_fsdb_sig_by_name(
            file, path_it->second.c_str(), NULL);
        if (!sig) {
            error = "signal not found for alias " + sig_name + ": " +
                path_it->second;
            return false;
        }
        clock_signals.push_back({sig_name, path_it->second, sig});
    }
    std::vector<ClockSampleSignal> sample_signals;
    for (const auto& sig_name : deps) {
        auto path_it = compiled.dep_paths.find(sig_name);
        if (path_it == compiled.dep_paths.end()) {
            error = "sample dependency alias missing from stream signals: " + sig_name;
            return false;
        }
        npiFsdbSigHandle sig = npi_fsdb_sig_by_name(
            file, path_it->second.c_str(), NULL);
        if (!sig) {
            error = "signal not found for alias " + sig_name + ": " +
                path_it->second;
            return false;
        }
        sample_signals.push_back({sig_name, path_it->second, sig});
    }

    struct PacketBuildState {
        bool active = false;
        std::size_t packet_index = 0;
        std::vector<StreamValue> stable_fields;
        std::vector<bool> has_stable_field;
    };
    const std::size_t stable_count = base.packet_stable_field_schema.size();
    PacketBuildState single_packet;
    std::map<std::string, PacketBuildState> channel_packets;
    auto finish_packet = [&](PacketBuildState& state, bool partial_end) {
        if (!state.active) return;
        base.packets[state.packet_index].partial_end = partial_end;
        state.active = false;
        state.packet_index = 0;
        state.stable_fields.clear();
        state.has_stable_field.clear();
    };
    auto start_packet = [&](PacketBuildState& state,
                            const std::vector<StreamValue>& stable,
                            const StreamValue& channel,
                            bool partial_begin) {
        if (state.active) finish_packet(state, true);
        state.active = true;
        state.packet_index = base.packets.size();
        state.stable_fields = stable;
        state.has_stable_field.assign(stable_count, true);
        StreamBasePacket packet;
        packet.partial_begin = partial_begin;
        if (config.channel_id_valid == "sop" ||
            config.channel_id_valid == "every_beat") {
            packet.channel = channel;
        }
        base.packets.push_back(std::move(packet));
    };
    auto append_packet = [&](PacketBuildState& state,
                             std::size_t transfer_ordinal,
                             bool eop,
                             const StreamValue& channel,
                             const std::vector<StreamValue>& stable) {
        StreamBasePacket& packet = base.packets[state.packet_index];
        packet.transfer_ordinals.push_back(transfer_ordinal);
        if (config.channel_id_valid == "eop" && eop)
            packet.channel = channel;
        if (config.channel_id_valid == "every_beat" &&
            packet.channel.bits.empty()) packet.channel = channel;
        for (std::size_t i = 0; i < stable_count; ++i) {
            if (!state.has_stable_field[i]) {
                state.stable_fields[i] = stable[i];
                state.has_stable_field[i] = true;
                continue;
            }
            if (!stream_value_equal(state.stable_fields[i], stable[i])) {
                StreamBaseStableMismatch mismatch;
                mismatch.transfer_ordinal = transfer_ordinal;
                mismatch.field = base.packet_stable_field_schema[i];
                mismatch.expected = state.stable_fields[i];
                mismatch.actual = stable[i];
                packet.stable_mismatches.push_back(std::move(mismatch));
            }
        }
    };

    std::map<std::string, int> dep_index;
    for (std::size_t i = 0; i < deps.size(); ++i) {
        dep_index[deps[i]] = static_cast<int>(i);
    }
    auto plain_dep_index = [&](const StreamExpression& expr) -> int {
        if (!expr.is_plain_signal() || expr.signals().size() != 1) return -1;
        auto it = dep_index.find(*expr.signals().begin());
        return it == dep_index.end() ? -1 : it->second;
    };
    const int reset_dep_idx = config.has_reset ? dep_index[kResetDependency] : -1;
    const int vld_dep_idx = plain_dep_index(compiled.vld);
    const int rdy_dep_idx = config.rdy.empty() ? -1 : plain_dep_index(compiled.rdy);
    const int bp_dep_idx = config.bp.empty() ? -1 : plain_dep_index(compiled.bp);
    const int sop_dep_idx = config.sop.empty() ? -1 : plain_dep_index(compiled.sop);
    const int eop_dep_idx = config.eop.empty() ? -1 : plain_dep_index(compiled.eop);
    const int channel_dep_idx =
        config.channel_id.empty() ? -1 : plain_dep_index(compiled.channel);

    struct BoundFieldExpr {
        std::string label;
        const StreamExpression* expr = nullptr;
        int plain_idx = -1;
        std::vector<StreamValue>* column = nullptr;
    };
    std::vector<BoundFieldExpr> bound_fields;
    bound_fields.reserve(base.field_schema.size());
    bool any_complex_expr =
        (vld_dep_idx < 0) ||
        (!config.rdy.empty() && rdy_dep_idx < 0) ||
        (!config.bp.empty() && bp_dep_idx < 0) ||
        (!config.sop.empty() && sop_dep_idx < 0) ||
        (!config.eop.empty() && eop_dep_idx < 0) ||
        (!config.channel_id.empty() && channel_dep_idx < 0);
    for (const auto& name : base.field_schema) {
        BoundFieldExpr item;
        item.column = &base.field_columns[name];
        auto beat_it = compiled.beat_fields.find(name);
        if (name == "data" && beat_it == compiled.beat_fields.end()) {
            item.label = "data";
            item.expr = &compiled.data;
        } else {
            item.label = "beat_fields." + name;
            item.expr = &beat_it->second;
        }
        item.plain_idx = plain_dep_index(*item.expr);
        if (item.plain_idx < 0) any_complex_expr = true;
        bound_fields.push_back(std::move(item));
    }
    std::vector<BoundFieldExpr> bound_stable_fields;
    bound_stable_fields.reserve(stable_count);
    for (const auto& name : base.packet_stable_field_schema) {
        BoundFieldExpr item;
        item.label = "packet_stable_fields." + name;
        item.expr = &compiled.packet_stable_fields.at(name);
        item.plain_idx = plain_dep_index(*item.expr);
        item.column = &base.packet_stable_field_columns[name];
        if (item.plain_idx < 0) any_complex_expr = true;
        bound_stable_fields.push_back(std::move(item));
    }

    std::vector<StreamValue> dep_values(deps.size());
    std::map<std::string, StreamValue> eval_values;
    std::vector<StreamValue*> eval_value_ptrs;
    if (any_complex_expr) {
        eval_value_ptrs.reserve(deps.size());
        for (const auto& dep_name : deps) {
            eval_value_ptrs.push_back(&eval_values[dep_name]);
        }
    }
    std::vector<StreamValue> edge_fields(bound_fields.size());
    std::vector<StreamValue> edge_stable_fields(bound_stable_fields.size());
    const StreamValue zero_val{"0", true};
    const StreamValue one_val{"1", true};
    const bool packet_enabled = stream_packet_enabled(config);

    int sample_count = 0;
    bool sample_truncated = false;
    bool budget_failed = false;
    const AnalysisRepositoryStats repository_stats = repository_ == nullptr
        ? AnalysisRepositoryStats() : repository_->stats();
    analysis_probe().record(
        "scan", "stream", config.name,
        AnalysisProbeMetrics{repository_stats.canonical_entry_count,
                             repository_stats.index_count,
                             repository_stats.resident_estimated_bytes,
                             repository_stats.build_estimated_bytes, 1});
    auto on_sample = [&](const ClockSample& sample) -> bool {
        for (size_t i = 0; i < deps.size(); ++i) {
            if (i < sample.values.size()) {
                parse_sample_value(sample.values[i], dep_values[i]);
            } else {
                dep_values[i] = StreamValue{"x", false};
            }
            if (any_complex_expr) *eval_value_ptrs[i] = dep_values[i];
        }
        auto eval_bound = [&](const StreamExpression& expr, int plain_idx,
                              const std::string& label,
                              StreamValue& out) -> bool {
            if (plain_idx >= 0) {
                out = dep_values[static_cast<std::size_t>(plain_idx)];
                return true;
            }
            if (expr.text().empty()) {
                out = zero_val;
                return true;
            }
            std::string eval_error;
            if (!expr.evaluate(eval_values, out, eval_error)) {
                error = label + " evaluate failed: " + eval_error;
                return false;
            }
            return true;
        };

        const StreamValue& reset_v =
            reset_dep_idx >= 0 ? dep_values[static_cast<std::size_t>(reset_dep_idx)]
                               : zero_val;
        StreamValue vld_v;
        if (!eval_bound(compiled.vld, vld_dep_idx, "vld", vld_v)) return false;
        StreamValue rdy_v = one_val;
        if (!config.rdy.empty() &&
            !eval_bound(compiled.rdy, rdy_dep_idx, "rdy", rdy_v))
            return false;
        StreamValue bp_v = zero_val;
        if (!config.bp.empty() &&
            !eval_bound(compiled.bp, bp_dep_idx, "bp", bp_v))
            return false;
        StreamValue sop_v = zero_val;
        if (!config.sop.empty() &&
            !eval_bound(compiled.sop, sop_dep_idx, "sop", sop_v))
            return false;
        StreamValue eop_v = zero_val;
        if (!config.eop.empty() &&
            !eval_bound(compiled.eop, eop_dep_idx, "eop", eop_v))
            return false;

        StreamSampleMetadata metadata;
        metadata.time = sample.time;
        metadata.reset = config.has_reset &&
            reset_is_active(config.reset, reset_v.bits);
        metadata.vld = stream_value_truthy(vld_v, false);
        metadata.rdy = stream_value_truthy(rdy_v, false);
        metadata.bp = stream_value_truthy(bp_v, true);
        metadata.sop = stream_value_truthy(sop_v, false);
        metadata.eop = stream_value_truthy(eop_v, false);
        metadata.control_xz_count =
            (stream_value_has_xz(reset_v) ? 1 : 0) +
            (stream_value_has_xz(vld_v) ? 1 : 0) +
            (stream_value_has_xz(rdy_v) ? 1 : 0) +
            (stream_value_has_xz(bp_v) ? 1 : 0) +
            (stream_value_has_xz(sop_v) ? 1 : 0) +
            (stream_value_has_xz(eop_v) ? 1 : 0);
        bool flow = true;
        if (!config.rdy.empty()) flow = flow && metadata.rdy;
        if (!config.bp.empty()) flow = flow && !metadata.bp;
        metadata.transfer = metadata.vld && flow && !metadata.reset;
        if (!metadata.reset) {
            if (!config.rdy.empty() && !config.bp.empty()) {
                metadata.stall = metadata.vld &&
                    (!metadata.rdy || metadata.bp);
                if (!metadata.rdy && metadata.bp)
                    metadata.stall_reason = "rdy_low_and_bp_high";
                else if (!metadata.rdy)
                    metadata.stall_reason = "rdy_low";
                else if (metadata.bp)
                    metadata.stall_reason = "bp_high";
            } else if (!config.rdy.empty()) {
                metadata.stall = metadata.vld && !metadata.rdy;
                if (metadata.stall) metadata.stall_reason = "rdy_low";
            } else if (!config.bp.empty()) {
                metadata.stall = metadata.vld && metadata.bp;
                if (metadata.stall) metadata.stall_reason = "bp_high";
            }
        }
        if (metadata.reset && packet_enabled) {
            finish_packet(single_packet, true);
            for (auto& kv : channel_packets) {
                finish_packet(kv.second, true);
            }
        }

        for (std::size_t i = 0; i < bound_fields.size(); ++i) {
            const BoundFieldExpr& field = bound_fields[i];
            if (field.plain_idx >= 0) {
                const StreamValue& v =
                    dep_values[static_cast<std::size_t>(field.plain_idx)];
                if (!v.known) ++metadata.data_xz_count;
                if (metadata.transfer) edge_fields[i] = v;
            } else {
                if (!eval_bound(*field.expr, -1, field.label, edge_fields[i]))
                    return false;
                if (stream_value_has_xz(edge_fields[i])) ++metadata.data_xz_count;
            }
        }
        for (std::size_t i = 0; i < bound_stable_fields.size(); ++i) {
            const BoundFieldExpr& field = bound_stable_fields[i];
            if (field.plain_idx >= 0) {
                const StreamValue& v =
                    dep_values[static_cast<std::size_t>(field.plain_idx)];
                if (!v.known) ++metadata.data_xz_count;
                if (metadata.transfer) edge_stable_fields[i] = v;
            } else {
                if (!eval_bound(*field.expr, -1, field.label, edge_stable_fields[i]))
                    return false;
                if (stream_value_has_xz(edge_stable_fields[i])) ++metadata.data_xz_count;
            }
        }
        StreamValue channel;
        if (!config.channel_id.empty()) {
            if (channel_dep_idx >= 0) {
                if (metadata.transfer)
                    channel = dep_values[static_cast<std::size_t>(channel_dep_idx)];
            } else {
                if (!eval_bound(compiled.channel, -1, "channel_id", channel))
                    return false;
            }
        }

        if (!base.has_scanned_samples) {
            base.scanned_begin = sample.time;
            base.has_scanned_samples = true;
        }
        base.scanned_end = sample.time;
        const std::size_t sample_id = base.samples.size();
        if (metadata.transfer) {
            const std::size_t ordinal = base.transfer_sample_ids.size();
            metadata.transfer_ordinal = static_cast<int>(ordinal);
            base.transfer_sample_ids.push_back(sample_id);
            for (std::size_t i = 0; i < bound_fields.size(); ++i) {
                bound_fields[i].column->push_back(edge_fields[i]);
            }
            for (std::size_t i = 0; i < bound_stable_fields.size(); ++i) {
                bound_stable_fields[i].column->push_back(edge_stable_fields[i]);
            }
            base.channels.push_back(channel);

            if (packet_enabled) {
                PacketBuildState* state = &single_packet;
                if (config.allow_interleaving) {
                    if (channel.bits.empty() ||
                        stream_value_has_xz(channel)) {
                        error = "interleaved packet stream requires known "
                                "channel_id on every transfer";
                        return false;
                    }
                    state = &channel_packets[stream_value_key(channel)];
                } else if (config.channel_id_valid == "every_beat" &&
                           single_packet.active &&
                           !base.packets[single_packet.packet_index]
                                .channel.bits.empty() &&
                           !stream_value_equal(
                                base.packets[single_packet.packet_index]
                                    .channel,
                                channel)) {
                    error = "non-interleaved packet channel_id changed "
                            "within a packet";
                    return false;
                }
                if (metadata.sop)
                    start_packet(*state, edge_stable_fields, channel, false);
                else if (!state->active)
                    start_packet(*state, edge_stable_fields, channel, true);
                if (state->active) {
                    append_packet(*state, ordinal, metadata.eop,
                                  channel, edge_stable_fields);
                    if (metadata.eop) finish_packet(*state, false);
                }
            }
        }
        base.samples.push_back(std::move(metadata));
        const std::size_t observed_samples = base.samples.size();
        if (build_key != nullptr &&
            (observed_samples & (observed_samples - 1)) == 0 &&
            !repository_->update_canonical_build_bytes(
                *build_key,
                estimate_stream_base_analysis_bytes(base),
                last_cache_error_)) {
            budget_failed = true;
            error = last_cache_error_.message;
            return false;
        }
        return true;
    };

    bool scan_ok = false;
    const bool use_plain_clock_scanner =
        compiled.clock.is_plain_signal() &&
        clock_signals.size() == 1 &&
        fsdb_signal_width(clock_signals[0].handle).width == 1;
    if (use_plain_clock_scanner) {
        ClockSampleSpec plain_spec = clock_sample;
        plain_spec.clock = clock_signals[0].path;
        ClockSampleScanner scanner(file, plain_spec);
        scan_ok = scanner.scan(
            sample_signals, options.begin, options.end,
            npiFsdbBinStrVal, '\0', -1, on_sample,
            error, sample_count, sample_truncated);
    } else {
        ClockExpressionSampleScanner scanner(
            file, clock_sample.edge, clock_sample.sample_point);
        scan_ok = scanner.scan(
            clock_signals, sample_signals, options.begin, options.end,
            npiFsdbBinStrVal, '\0', -1,
            [&](const std::map<std::string, std::string>& raw_values,
                bool& known, bool& one, std::string& eval_error) -> bool {
                std::map<std::string, StreamValue> clock_values;
                for (const auto& sig_name : clock_deps) {
                    auto it = raw_values.find(sig_name);
                    if (it == raw_values.end()) {
                        eval_error = "clock dependency missing: " + sig_name;
                        return false;
                    }
                    StreamValue cv;
                    parse_sample_value(it->second, cv);
                    clock_values[sig_name] = std::move(cv);
                }
                StreamValue clock_value;
                std::string expr_error;
                if (!compiled.clock.evaluate(
                        clock_values, clock_value, expr_error)) {
                    eval_error = "clock evaluate failed: " + expr_error;
                    return false;
                }
                known = clock_value.known;
                one = stream_value_truthy(clock_value, false);
                return true;
            },
            on_sample, error, sample_count, sample_truncated);
    }
    if (budget_failed) return false;
    if (!scan_ok) {
        if (build_key == nullptr) {
            analysis_probe().record(
                "build_failed", "stream", config.name,
                AnalysisProbeMetrics{0, 0, 0, 0, 0});
        }
        return false;
    }
    finish_packet(single_packet, true);
    for (auto& item : channel_packets) finish_packet(item.second, true);
    base.analysis_complete = !sample_truncated;
    return true;
}

StreamQueryView::StreamQueryView(const StreamBaseAnalysis& base,
                                 const StreamConfig& config,
                                 const StreamQueryOptions& options)
    : base_(base), config_(config), options_(options) {}

StreamRow StreamQueryView::transfer_row(std::size_t sample_id, int cycle) const {
    StreamRow row;
    if (sample_id >= base_.samples.size()) return row;
    const StreamSampleMetadata& sample = base_.samples[sample_id];
    row.cycle = cycle;
    row.time = sample.time;
    row.reset = sample.reset;
    row.vld = sample.vld;
    row.rdy = sample.rdy;
    row.bp = sample.bp;
    row.sop = sample.sop;
    row.eop = sample.eop;
    row.transfer = sample.transfer;
    row.stall = sample.stall;
    row.stall_reason = sample.stall_reason;
    row.control_xz_count = sample.control_xz_count;
    row.data_xz_count = sample.data_xz_count;
    if (sample.transfer_ordinal < 0) return row;
    const std::size_t ordinal =
        static_cast<std::size_t>(sample.transfer_ordinal);
    for (const auto& name : base_.field_schema) {
        auto column = base_.field_columns.find(name);
        if (column != base_.field_columns.end() &&
            ordinal < column->second.size())
            row.fields[name] = column->second[ordinal];
    }
    for (const auto& name : base_.packet_stable_field_schema) {
        auto column = base_.packet_stable_field_columns.find(name);
        if (column != base_.packet_stable_field_columns.end() &&
            ordinal < column->second.size())
            row.packet_stable_fields[name] = column->second[ordinal];
    }
    if (ordinal < base_.channels.size()) row.channel = base_.channels[ordinal];
    return row;
}

bool StreamQueryView::materialize(StreamAnalysis& analysis,
                                  std::string& error) const {
    analysis = StreamAnalysis();
    analysis.requested_begin = options_.begin;
    analysis.requested_end = options_.end;
    analysis.analysis_complete = base_.analysis_complete;
    const bool has_channel_filter = !options_.channel_filter.empty();
    unsigned long long channel_filter_value = 0;
    if (has_channel_filter) {
        bool ok = false;
        channel_filter_value = parse_user_u64(
            options_.channel_filter, ok, error);
        if (!ok) {
            if (error.empty())
                error = "invalid channel filter: " + options_.channel_filter;
            return false;
        }
    }

    auto begin_it = std::lower_bound(
        base_.samples.begin(), base_.samples.end(), options_.begin,
        [](const StreamSampleMetadata& sample, npiFsdbTime time) {
            return sample.time < time;
        });
    auto end_it = std::upper_bound(
        base_.samples.begin(), base_.samples.end(), options_.end,
        [](npiFsdbTime time, const StreamSampleMetadata& sample) {
            return time < sample.time;
        });
    const std::size_t begin_index =
        static_cast<std::size_t>(begin_it - base_.samples.begin());
    const std::size_t end_index =
        static_cast<std::size_t>(end_it - base_.samples.begin());

    const bool packet_enabled = stream_packet_enabled(config_);
    const int retain_limit = options_.retain_limit == 0
        ? options_.limit : options_.retain_limit;
    const bool query_returns_packets =
        packet_enabled &&
        (options_.query_kind.empty() ||
         options_.query_kind == "first_packet" ||
         options_.query_kind == "last_packet" ||
         options_.query_kind == "packet_at" ||
         options_.query_kind == "packet_window");
    const bool need_packet_payload =
        query_returns_packets || (packet_enabled && options_.filter.enabled);

    std::vector<const std::vector<StreamValue>*> field_col_ptrs;
    field_col_ptrs.reserve(base_.field_schema.size());
    for (const auto& name : base_.field_schema) {
        auto it = base_.field_columns.find(name);
        field_col_ptrs.push_back(it == base_.field_columns.end() ? nullptr : &it->second);
    }
    std::vector<const std::vector<StreamValue>*> stable_col_ptrs;
    stable_col_ptrs.reserve(base_.packet_stable_field_schema.size());
    for (const auto& name : base_.packet_stable_field_schema) {
        auto it = base_.packet_stable_field_columns.find(name);
        stable_col_ptrs.push_back(
            it == base_.packet_stable_field_columns.end() ? nullptr : &it->second);
    }

    struct FilterColBinding {
        const std::vector<StreamValue>* col;
        const ValueFilter* filter;
    };
    std::vector<FilterColBinding> filter_bindings;
    if (options_.filter.enabled) {
        filter_bindings.reserve(options_.filter.fields.size());
        for (const auto& item : options_.filter.fields) {
            const std::vector<StreamValue>* col = nullptr;
            auto fit = base_.field_columns.find(item.first);
            if (fit != base_.field_columns.end()) {
                col = &fit->second;
            } else {
                auto sit = base_.packet_stable_field_columns.find(item.first);
                if (sit != base_.packet_stable_field_columns.end()) col = &sit->second;
            }
            FilterColBinding binding;
            binding.col = col;
            binding.filter = &item.second;
            filter_bindings.push_back(binding);
        }
    }
    auto match_ordinal_filter = [&](std::size_t ordinal) -> ValueFilterMatch {
        ValueFilterMatch combined = ValueFilterMatch::Yes;
        for (const auto& b : filter_bindings) {
            if (!b.col || ordinal >= b.col->size()) {
                combined = value_filter_and(combined, ValueFilterMatch::Unresolved);
                continue;
            }
            const StreamValue& val = (*b.col)[ordinal];
            const xdebug_core::LogicValue logic =
                xdebug_core::logic_value_from_bits(
                    val.bits, static_cast<int>(val.bits.size()));
            const ValueFilterMatch res = match_value_filter(*b.filter, logic);
            combined = value_filter_and(combined, res);
            if (combined == ValueFilterMatch::No) return combined;
        }
        return combined;
    };

    auto populate_fields_map = [&](std::size_t ordinal,
                                   std::map<std::string, StreamValue>& dst) {
        for (std::size_t i = 0; i < base_.field_schema.size(); ++i) {
            if (field_col_ptrs[i] && ordinal < field_col_ptrs[i]->size()) {
                dst[base_.field_schema[i]] = (*field_col_ptrs[i])[ordinal];
            }
        }
    };
    auto packet_before = [](const StreamPacket& a, const StreamPacket& b) {
        if (a.start_time != b.start_time) return a.start_time < b.start_time;
        return a.packet_index < b.packet_index;
    };

    int packet_index = 0;
    StreamStallWindow current_stall;
    bool in_stall = false;
    struct PacketState {
        bool active = false;
        bool capture_payload = false;
        std::size_t first_ordinal = 0;
        std::size_t last_ordinal = 0;
        std::vector<StreamValue> expected_stable;
        std::vector<bool> has_expected_stable;
        StreamPacket packet;
    };
    PacketState single_packet;
    std::map<std::string, PacketState> channel_packets;
    const std::size_t stable_count = base_.packet_stable_field_schema.size();
    auto finish_stall = [&](npiFsdbTime end_time, int end_cycle) {
        if (!in_stall) return;
        current_stall.end_time = end_time;
        current_stall.end_cycle = end_cycle;
        analysis.stalls.push_back(current_stall);
        in_stall = false;
    };
    auto finalize_packet_maps = [&](PacketState& state) {
        if (!state.capture_payload || state.packet.beat_count <= 0) return;
        if (state.packet.first_fields.empty())
            populate_fields_map(state.first_ordinal, state.packet.first_fields);
        if (state.packet.last_fields.empty())
            populate_fields_map(state.last_ordinal, state.packet.last_fields);
        if (state.packet.packet_stable_fields.empty()) {
            for (std::size_t i = 0; i < stable_count; ++i) {
                if (state.has_expected_stable[i]) {
                    state.packet.packet_stable_fields[base_.packet_stable_field_schema[i]] =
                        state.expected_stable[i];
                }
            }
        }
    };
    auto finish_packet = [&](PacketState& state, bool partial_end) {
        if (!state.active) return;
        state.packet.partial_end = partial_end;
        analysis.packet_stable_mismatch_count +=
            static_cast<int>(state.packet.packet_stable_mismatches.size());
        if (state.packet.partial_begin || state.packet.partial_end)
            ++analysis.partial_packet_count;
        else
            ++analysis.complete_packet_count;
        bool channel_ok = true;
        if (has_channel_filter) {
            unsigned long long got = 0;
            channel_ok = value_u64(state.packet.channel, got) &&
                got == channel_filter_value;
        }
        bool retain = channel_ok;
        if (options_.filter.enabled) {
            ValueFilterMatch result = ValueFilterMatch::No;
            const bool missing_boundary =
                (options_.filter.position == "sop" &&
                 state.packet.partial_begin) ||
                (options_.filter.position == "eop" &&
                 state.packet.partial_end);
            if (channel_ok) {
                if (missing_boundary) {
                    result = ValueFilterMatch::Unresolved;
                } else {
                    const std::size_t target_ord =
                        options_.filter.position == "sop"
                            ? state.first_ordinal : state.last_ordinal;
                    result = match_ordinal_filter(target_ord);
                }
            }
            retain = result == ValueFilterMatch::Yes;
            if (result == ValueFilterMatch::Unresolved)
                ++analysis.unresolved_filter_count;
        }
        if (retain && (options_.filter.enabled || has_channel_filter)) {
            ++analysis.matched_packet_count;
            if (state.capture_payload) finalize_packet_maps(state);
            if (!analysis.has_matched_packet_evidence) {
                analysis.first_matched_packet = state.packet;
                analysis.has_matched_packet_evidence = true;
            }
            analysis.last_matched_packet = state.packet;
        }
        if (retain && query_returns_packets) {
            if (state.capture_payload) finalize_packet_maps(state);
            if (options_.filter.enabled) {
                if (retain_limit <= 0 ||
                    static_cast<int>(analysis.packets.size()) < retain_limit) {
                    analysis.packets.push_back(std::move(state.packet));
                } else {
                    analysis.response_truncated = true;
                }
            } else if (options_.query_kind.empty()) {
                analysis.packets.push_back(std::move(state.packet));
            } else if (options_.query_kind == "first_packet") {
                if (analysis.packets.empty()) {
                    analysis.packets.push_back(std::move(state.packet));
                } else if (packet_before(state.packet, analysis.packets.front())) {
                    analysis.packets.front() = std::move(state.packet);
                }
            } else if (options_.query_kind == "last_packet") {
                if (analysis.packets.empty()) {
                    analysis.packets.push_back(std::move(state.packet));
                } else if (!packet_before(state.packet, analysis.packets.front())) {
                    analysis.packets.front() = std::move(state.packet);
                }
            } else if (options_.query_kind == "packet_at") {
                if (state.packet.packet_index == options_.packet_index)
                    analysis.packets.push_back(std::move(state.packet));
            } else if (options_.query_kind == "packet_window") {
                if (retain_limit <= 0 ||
                    static_cast<int>(analysis.packets.size()) < retain_limit) {
                    analysis.packets.push_back(std::move(state.packet));
                } else if (config_.allow_interleaving) {
                    auto worst = std::max_element(
                        analysis.packets.begin(), analysis.packets.end(),
                        packet_before);
                    if (worst != analysis.packets.end() &&
                        packet_before(state.packet, *worst)) {
                        *worst = std::move(state.packet);
                    }
                }
            }
        }
        state.active = false;
        state.capture_payload = false;
        state.packet = StreamPacket();
        state.expected_stable.clear();
        state.has_expected_stable.clear();
    };
    auto should_capture_packet = [&](int pkt_idx) -> bool {
        if (!need_packet_payload) return false;
        if (options_.filter.enabled) return true;
        if (options_.query_kind == "packet_at")
            return pkt_idx == options_.packet_index;
        if (!has_channel_filter && !config_.allow_interleaving) {
            if (options_.query_kind == "first_packet" &&
                !analysis.packets.empty())
                return false;
            if (options_.query_kind == "packet_window" &&
                retain_limit > 0 &&
                static_cast<int>(analysis.packets.size()) >= retain_limit)
                return false;
        }
        return true;
    };
    auto start_packet = [&](PacketState& state, int cycle_num,
                            npiFsdbTime time, std::size_t ordinal,
                            const StreamValue& ch, bool partial_begin) {
        if (state.active) finish_packet(state, true);
        state.active = true;
        state.packet = StreamPacket();
        state.packet.packet_index = packet_index++;
        state.capture_payload = should_capture_packet(state.packet.packet_index);
        state.first_ordinal = ordinal;
        state.last_ordinal = ordinal;
        state.packet.start_cycle = cycle_num;
        state.packet.end_cycle = cycle_num;
        state.packet.start_time = time;
        state.packet.end_time = time;
        state.packet.partial_begin = partial_begin;
        state.expected_stable.resize(stable_count);
        state.has_expected_stable.assign(stable_count, false);
        for (std::size_t i = 0; i < stable_count; ++i) {
            if (stable_col_ptrs[i] && ordinal < stable_col_ptrs[i]->size()) {
                state.expected_stable[i] = (*stable_col_ptrs[i])[ordinal];
                state.has_expected_stable[i] = true;
            }
        }
        if (config_.channel_id_valid == "sop" ||
            config_.channel_id_valid == "every_beat")
            state.packet.channel = ch;
    };
    auto append_packet_beat = [&](PacketState& state, int cycle_num,
                                  npiFsdbTime time, std::size_t ordinal,
                                  bool is_eop, const StreamValue& ch,
                                  int& out_pkt_idx, int& out_beat_idx) {
        out_pkt_idx = state.packet.packet_index;
        out_beat_idx = state.packet.beat_count;
        state.last_ordinal = ordinal;
        state.packet.end_cycle = cycle_num;
        state.packet.end_time = time;
        ++state.packet.beat_count;
        if (config_.channel_id_valid == "eop" && is_eop)
            state.packet.channel = ch;
        if (config_.channel_id_valid == "every_beat" &&
            state.packet.channel.bits.empty())
            state.packet.channel = ch;
        for (std::size_t i = 0; i < stable_count; ++i) {
            if (!stable_col_ptrs[i] || ordinal >= stable_col_ptrs[i]->size())
                continue;
            const StreamValue& actual = (*stable_col_ptrs[i])[ordinal];
            if (!state.has_expected_stable[i]) {
                state.expected_stable[i] = actual;
                state.has_expected_stable[i] = true;
                continue;
            }
            if (!stream_value_equal(state.expected_stable[i], actual)) {
                StreamPacketStableMismatch mismatch;
                mismatch.field = base_.packet_stable_field_schema[i];
                mismatch.cycle = cycle_num;
                mismatch.time = time;
                mismatch.expected = state.expected_stable[i];
                mismatch.actual = actual;
                state.packet.packet_stable_mismatches.push_back(
                    std::move(mismatch));
            }
        }
        if (state.capture_payload) {
            StreamBeat beat;
            beat.cycle = cycle_num;
            beat.time = time;
            beat.beat_index = out_beat_idx;
            populate_fields_map(ordinal, beat.fields);
            state.packet.beats.push_back(std::move(beat));
        }
    };

    bool have_transfer_evidence = false;
    std::size_t first_tr_sample_id = 0;
    int first_tr_cycle = 0;
    int first_tr_pkt_idx = -1;
    int first_tr_beat_idx = 0;
    std::size_t last_tr_sample_id = 0;
    int last_tr_cycle = 0;
    int last_tr_pkt_idx = -1;
    int last_tr_beat_idx = 0;

    int cycle = 0;
    for (std::size_t sample_id = begin_index;
         sample_id < end_index; ++sample_id, ++cycle) {
        const StreamSampleMetadata& sample = base_.samples[sample_id];
        if (!analysis.has_scanned_samples) {
            analysis.scanned_begin = sample.time;
            analysis.has_scanned_samples = true;
        }
        analysis.scanned_end = sample.time;
        ++analysis.clock_edges;
        if (sample.vld) ++analysis.vld_cycles;
        if (sample.stall) ++analysis.stall_cycles;
        if (sample.vld && sample.rdy && sample.bp &&
            !config_.rdy.empty() && !config_.bp.empty())
            ++analysis.ready_bp_conflict_count;
        analysis.control_xz_count += sample.control_xz_count;
        analysis.data_xz_count += sample.data_xz_count;

        if (sample.stall) {
            if (!in_stall) {
                in_stall = true;
                current_stall = StreamStallWindow();
                current_stall.start_cycle = cycle;
                current_stall.start_time = sample.time;
                current_stall.reason = sample.stall_reason;
            }
            ++current_stall.cycles;
        } else {
            finish_stall(sample.time, cycle);
        }

        if (sample.reset && packet_enabled) {
            finish_packet(single_packet, true);
            for (auto& kv : channel_packets) {
                finish_packet(kv.second, true);
            }
        }

        if (!sample.transfer) continue;
        ++analysis.transfer_count;
        const std::size_t ordinal = sample.transfer_ordinal >= 0
            ? static_cast<std::size_t>(sample.transfer_ordinal) : 0;
        const StreamValue empty_channel;
        const StreamValue& ch =
            (sample.transfer_ordinal >= 0 && ordinal < base_.channels.size())
                ? base_.channels[ordinal] : empty_channel;
        bool channel_ok = !has_channel_filter;
        if (has_channel_filter) {
            unsigned long long got = 0;
            channel_ok = value_u64(ch, got) &&
                got == channel_filter_value;
        }
        int row_pkt_idx = -1;
        int row_beat_idx = 0;
        if (packet_enabled) {
            PacketState* state = &single_packet;
            if (config_.allow_interleaving) {
                if (ch.bits.empty() || stream_value_has_xz(ch)) {
                    error = "interleaved packet stream requires known "
                            "channel_id on every transfer";
                    return false;
                }
                state = &channel_packets[stream_value_key(ch)];
            } else if (config_.channel_id_valid == "every_beat" &&
                       single_packet.active &&
                       !single_packet.packet.channel.bits.empty() &&
                       !stream_value_equal(single_packet.packet.channel, ch)) {
                error = "non-interleaved packet channel_id changed within a packet";
                return false;
            }
            if (sample.sop) start_packet(*state, cycle, sample.time, ordinal, ch, false);
            else if (!state->active)
                start_packet(*state, cycle, sample.time, ordinal, ch, true);
            if (state->active) {
                append_packet_beat(*state, cycle, sample.time, ordinal,
                                   sample.eop, ch, row_pkt_idx, row_beat_idx);
                if (sample.eop) finish_packet(*state, false);
            }
        }
        bool selected = channel_ok;
        if (options_.filter.enabled && !packet_enabled) {
            const ValueFilterMatch result = channel_ok
                ? match_ordinal_filter(ordinal)
                : ValueFilterMatch::No;
            if (result == ValueFilterMatch::Unresolved)
                ++analysis.unresolved_filter_count;
            selected = result == ValueFilterMatch::Yes;
            if (selected) ++analysis.matched_transfer_count;
        } else if (has_channel_filter && selected) {
            ++analysis.matched_transfer_count;
        }
        if (selected && (!options_.filter.enabled || !packet_enabled)) {
            if (!have_transfer_evidence) {
                have_transfer_evidence = true;
                first_tr_sample_id = sample_id;
                first_tr_cycle = cycle;
                first_tr_pkt_idx = row_pkt_idx;
                first_tr_beat_idx = row_beat_idx;
            }
            last_tr_sample_id = sample_id;
            last_tr_cycle = cycle;
            last_tr_pkt_idx = row_pkt_idx;
            last_tr_beat_idx = row_beat_idx;
            if (retain_limit <= 0 ||
                static_cast<int>(analysis.transfers.size()) < retain_limit) {
                StreamRow row = transfer_row(sample_id, cycle);
                row.packet_index = row_pkt_idx;
                row.beat_index = row_beat_idx;
                analysis.transfers.push_back(std::move(row));
            } else {
                analysis.response_truncated = true;
            }
        }
    }
    if (have_transfer_evidence) {
        analysis.has_transfer_evidence = true;
        analysis.first_transfer = transfer_row(first_tr_sample_id, first_tr_cycle);
        analysis.first_transfer.packet_index = first_tr_pkt_idx;
        analysis.first_transfer.beat_index = first_tr_beat_idx;
        if (last_tr_sample_id == first_tr_sample_id) {
            analysis.last_transfer = analysis.first_transfer;
        } else {
            analysis.last_transfer = transfer_row(last_tr_sample_id, last_tr_cycle);
            analysis.last_transfer.packet_index = last_tr_pkt_idx;
            analysis.last_transfer.beat_index = last_tr_beat_idx;
        }
    }
    const npiFsdbTime finish_time = begin_index == end_index
        ? options_.end : base_.samples[end_index - 1].time;
    finish_stall(finish_time, cycle);
    finish_packet(single_packet, true);
    for (auto& item : channel_packets) finish_packet(item.second, true);
    std::sort(analysis.packets.begin(), analysis.packets.end(), packet_before);
    return true;
}

bool StreamAnalyzer::analyze(npiFsdbFileHandle file,
                             const StreamConfig& config,
                             const StreamQueryOptions& options,
                             StreamAnalysis& analysis,
                             std::string& error) {
    analysis_probe().record(
        "miss", "stream", config.name,
        AnalysisProbeMetrics{0, 0, 0, 0, 0});
    StreamBaseAnalysis base;
    if (!build_base(file, config, options, base, error)) return false;
    StreamQueryView view(base, config, options);
    if (!view.materialize(analysis, error)) {
        analysis_probe().record(
            "build_failed", "stream", config.name,
            AnalysisProbeMetrics{0, 0, 0, 0, 0});
        return false;
    }
    analysis_probe().record(
        "build", "stream", config.name,
        AnalysisProbeMetrics{0, 0, 0,
            estimate_stream_base_analysis_bytes(base), 0});
    return true;
}

bool StreamAnalyzer::analyze_cached(
    npiFsdbFileHandle file, const StreamConfig& config,
    const StreamQueryOptions& options, AnalysisCacheScope cache_scope,
    StreamAnalysis& analysis, std::string& error) {
    last_cache_error_ = AnalysisCacheError();
    if (repository_ == nullptr) {
        last_cache_error_.code = "ANALYSIS_REPOSITORY_UNAVAILABLE";
        last_cache_error_.message =
            "stream analysis repository is not configured";
        error = last_cache_error_.message;
        return false;
    }

    npiFsdbTime minimum = 0;
    npiFsdbTime maximum = 0;
    npi_fsdb_min_time(file, &minimum);
    npi_fsdb_max_time(file, &maximum);
    const AnalysisCacheKey full_key = cache_key(
        config, AnalysisCacheScope::Full, minimum, maximum);
    AnalysisCacheKey selected_key = cache_scope == AnalysisCacheScope::Full
        ? full_key
        : cache_key(config, AnalysisCacheScope::Range,
                    options.begin, options.end);
    std::shared_ptr<const StreamBaseAnalysis> base;
    {
        const AnalysisAcquireStatus acquire = repository_->begin_canonical(
            selected_key, kStreamBaseTypeTag, sizeof(StreamBaseAnalysis),
            last_cache_error_);
        if (acquire == AnalysisAcquireStatus::Hit) {
            base = repository_->peek_canonical<StreamBaseAnalysis>(
                selected_key, kStreamBaseTypeTag);
        } else if (acquire == AnalysisAcquireStatus::BuildStarted) {
            try {
                std::shared_ptr<StreamBaseAnalysis> building(
                    new StreamBaseAnalysis());
                StreamQueryOptions build_options = options;
                if (selected_key.scope == AnalysisCacheScope::Full) {
                    build_options.begin = minimum;
                    build_options.end = maximum;
                } else {
                    build_options.begin = selected_key.range_begin;
                    build_options.end = selected_key.range_end;
                }
                if (!build_base(file, config, build_options, *building,
                                error, &selected_key)) {
                    repository_->fail_canonical(selected_key, "scan_failed");
                    return false;
                }
                const std::uint64_t resident_bytes =
                    estimate_stream_base_analysis_bytes(*building);
                if (!repository_->update_canonical_build_bytes(
                        selected_key, resident_bytes, last_cache_error_)) {
                    error = last_cache_error_.message;
                    return false;
                }
                if (!repository_->publish_canonical<StreamBaseAnalysis>(
                        selected_key, kStreamBaseTypeTag,
                        std::static_pointer_cast<const StreamBaseAnalysis>(
                            building),
                        resident_bytes, last_cache_error_)) {
                    error = last_cache_error_.message;
                    return false;
                }
                base = repository_->peek_canonical<StreamBaseAnalysis>(
                    selected_key, kStreamBaseTypeTag);
            } catch (const std::bad_alloc&) {
                repository_->fail_canonical_bad_alloc(
                    selected_key, last_cache_error_);
                error = last_cache_error_.message;
                return false;
            }
        } else {
            error = last_cache_error_.message;
            return false;
        }
    }
    if (!base) {
        error = "stream analysis cache entry is unavailable after build";
        return false;
    }
    StreamQueryView view(*base, config, options);
    return view.materialize(analysis, error);
}

#ifdef XDEBUG_STREAM_DIFFERENTIAL_TEST_BUILD
bool StreamAnalyzer::analyze_legacy(npiFsdbFileHandle file,
                                    const StreamConfig& config,
                                    const StreamQueryOptions& options,
                                    StreamAnalysis& analysis,
                                    std::string& error,
                                    bool record_probe) {
    if (record_probe) {
        analysis_probe().record(
            "miss", "stream", config.name,
            AnalysisProbeMetrics{0, 0, 0, 0, 0});
    }
    analysis = StreamAnalysis();
    analysis.requested_begin = options.begin;
    analysis.requested_end = options.end;
    ClockSampleSpec clock_sample = config.clock_sample;
    if (!normalize_clock_sample_spec(file, clock_sample, error)) return false;
    Compiled compiled;
    if (!compile(file, config, compiled, nullptr, error)) return false;
    bool has_channel_filter = !options.channel_filter.empty();
    unsigned long long channel_filter_value = 0;
    if (has_channel_filter) {
        bool ok = false;
        channel_filter_value = parse_user_u64(options.channel_filter, ok, error);
        if (!ok) {
            if (error.empty()) error = "invalid channel filter: " + options.channel_filter;
            return false;
        }
    }
    std::vector<std::string> deps = sorted_signals(compiled.deps);
    std::vector<std::string> clock_deps = sorted_signals(compiled.clock.signals());
    if (clock_deps.empty()) {
        error = "clock expression has no signal dependency";
        return false;
    }
    std::vector<ClockSampleSignal> clock_signals;
    for (const auto& sig_name : clock_deps) {
        auto path_it = compiled.dep_paths.find(sig_name);
        if (path_it == compiled.dep_paths.end()) {
            error = "clock dependency alias missing from stream signals: " + sig_name;
            return false;
        }
        npiFsdbSigHandle sig = npi_fsdb_sig_by_name(file, path_it->second.c_str(), NULL);
        if (!sig) {
            error = "signal not found for alias " + sig_name + ": " + path_it->second;
            return false;
        }
        clock_signals.push_back({sig_name, path_it->second, sig});
    }
    std::vector<ClockSampleSignal> sample_signals;
    for (const auto& sig_name : deps) {
        auto path_it = compiled.dep_paths.find(sig_name);
        if (path_it == compiled.dep_paths.end()) {
            error = "sample dependency alias missing from stream signals: " + sig_name;
            return false;
        }
        npiFsdbSigHandle sig = npi_fsdb_sig_by_name(file, path_it->second.c_str(), NULL);
        if (!sig) {
            error = "signal not found for alias " + sig_name + ": " + path_it->second;
            return false;
        }
        sample_signals.push_back({sig_name, path_it->second, sig});
    }
    std::vector<ClockSample> sampled_edges;
    int sample_count = 0;
    bool sample_truncated = false;
    if (record_probe) {
        analysis_probe().record(
            "scan", "stream", config.name,
            AnalysisProbeMetrics{0, 0, 0, 0, 1});
    }
    const bool use_plain_clock_scanner =
        compiled.clock.is_plain_signal() &&
        clock_signals.size() == 1 &&
        fsdb_signal_width(clock_signals[0].handle).width == 1;
    bool legacy_scan_ok = false;
    if (use_plain_clock_scanner) {
        ClockSampleSpec plain_spec = clock_sample;
        plain_spec.clock = clock_signals[0].path;
        ClockSampleScanner scanner(file, plain_spec);
        legacy_scan_ok = scanner.scan(
            sample_signals, options.begin, options.end,
            npiFsdbBinStrVal, '\0', -1,
            [&](const ClockSample& sample) -> bool {
                sampled_edges.push_back(sample);
                return true;
            }, error, sample_count, sample_truncated);
    } else {
        ClockExpressionSampleScanner scanner(file, clock_sample.edge, clock_sample.sample_point);
        legacy_scan_ok = scanner.scan(clock_signals, sample_signals, options.begin, options.end,
            npiFsdbBinStrVal, '\0', -1,
            [&](const std::map<std::string, std::string>& raw_values,
                bool& known,
                bool& one,
                std::string& eval_error) -> bool {
                std::map<std::string, StreamValue> clock_values;
                for (const auto& sig_name : clock_deps) {
                    auto it = raw_values.find(sig_name);
                    if (it == raw_values.end()) {
                        eval_error = "clock dependency missing: " + sig_name;
                        return false;
                    }
                    StreamValue cv;
                    parse_sample_value(it->second, cv);
                    clock_values[sig_name] = std::move(cv);
                }
                StreamValue clock_value;
                std::string expr_error;
                if (!compiled.clock.evaluate(clock_values, clock_value, expr_error)) {
                    eval_error = "clock evaluate failed: " + expr_error;
                    return false;
                }
                known = clock_value.known;
                one = stream_value_truthy(clock_value, false);
                return true;
            },
            [&](const ClockSample& sample) -> bool {
                sampled_edges.push_back(sample);
                return true;
            }, error, sample_count, sample_truncated);
    }
    if (!legacy_scan_ok) {
        if (record_probe) {
            analysis_probe().record(
                "build_failed", "stream", config.name,
                AnalysisProbeMetrics{0, 0, 0, 0, 0});
        }
        return false;
    }

    int packet_index = 0;
    StreamStallWindow current_stall;
    bool in_stall = false;
    struct PacketState {
        bool active = false;
        StreamPacket packet;
    };
    PacketState single_packet;
    std::map<std::string, PacketState> channel_packets;

    auto finish_stall = [&](npiFsdbTime end_time, int end_cycle) {
        if (!in_stall) return;
        current_stall.end_time = end_time;
        current_stall.end_cycle = end_cycle;
        analysis.stalls.push_back(current_stall);
        in_stall = false;
    };

    auto finish_packet = [&](PacketState& state, bool partial_end) {
        if (!state.active) return;
        state.packet.partial_end = partial_end;
        analysis.packet_stable_mismatch_count += static_cast<int>(state.packet.packet_stable_mismatches.size());
        if (state.packet.partial_begin || state.packet.partial_end)
            analysis.partial_packet_count++;
        else
            analysis.complete_packet_count++;
        bool channel_ok = true;
        if (has_channel_filter) {
            unsigned long long got = 0;
            channel_ok = value_u64(state.packet.channel, got) &&
                         got == channel_filter_value;
        }
        bool retain = channel_ok;
        if (options.filter.enabled) {
            ValueFilterMatch result = ValueFilterMatch::No;
            const bool missing_boundary =
                (options.filter.position == "sop" && state.packet.partial_begin) ||
                (options.filter.position == "eop" && state.packet.partial_end);
            if (channel_ok) {
                if (missing_boundary) {
                    result = ValueFilterMatch::Unresolved;
                } else {
                    const auto& fields = options.filter.position == "sop"
                        ? state.packet.first_filter_fields
                        : state.packet.last_filter_fields;
                    result = match_filter_fields(fields, options.filter);
                }
            }
            retain = result == ValueFilterMatch::Yes;
            if (result == ValueFilterMatch::Unresolved)
                analysis.unresolved_filter_count++;
        }
        if (retain && (options.filter.enabled || has_channel_filter)) {
            analysis.matched_packet_count++;
            if (!analysis.has_matched_packet_evidence) {
                analysis.first_matched_packet = state.packet;
                analysis.has_matched_packet_evidence = true;
            }
            analysis.last_matched_packet = state.packet;
        }
        if (retain) {
            const int retain_limit = options.retain_limit == 0
                ? options.limit : options.retain_limit;
            if (!options.filter.enabled || retain_limit <= 0 ||
                static_cast<int>(analysis.packets.size()) < retain_limit) {
                analysis.packets.push_back(state.packet);
            } else {
                analysis.response_truncated = true;
            }
        }
        state.active = false;
        state.packet = StreamPacket();
    };

    auto start_packet = [&](PacketState& state, const StreamRow& row, bool partial_begin) {
        if (state.active) finish_packet(state, true);
        state.active = true;
        state.packet = StreamPacket();
        state.packet.packet_index = packet_index++;
        state.packet.start_cycle = row.cycle;
        state.packet.end_cycle = row.cycle;
        state.packet.start_time = row.time;
        state.packet.end_time = row.time;
        state.packet.partial_begin = partial_begin;
        state.packet.packet_stable_fields = row.packet_stable_fields;
        if (config.channel_id_valid == "sop" || config.channel_id_valid == "every_beat") {
            state.packet.channel = row.channel;
        }
    };

    auto append_packet_beat = [&](PacketState& state, StreamRow& row) {
        row.packet_index = state.packet.packet_index;
        row.beat_index = state.packet.beat_count;
        state.packet.end_cycle = row.cycle;
        state.packet.end_time = row.time;
        state.packet.beat_count++;
        if (state.packet.first_fields.empty()) state.packet.first_fields = row.fields;
        state.packet.last_fields = row.fields;
        const auto fields = filter_view(row);
        if (state.packet.first_filter_fields.empty())
            state.packet.first_filter_fields = fields;
        state.packet.last_filter_fields = fields;
        if (config.channel_id_valid == "eop" && row.eop) state.packet.channel = row.channel;
        if (config.channel_id_valid == "every_beat" && state.packet.channel.bits.empty()) {
            state.packet.channel = row.channel;
        }
        for (const auto& kv : row.packet_stable_fields) {
            auto it = state.packet.packet_stable_fields.find(kv.first);
            if (it == state.packet.packet_stable_fields.end()) {
                state.packet.packet_stable_fields[kv.first] = kv.second;
                continue;
            }
            if (!stream_value_equal(it->second, kv.second)) {
                StreamPacketStableMismatch mismatch;
                mismatch.field = kv.first;
                mismatch.cycle = row.cycle;
                mismatch.time = row.time;
                mismatch.expected = it->second;
                mismatch.actual = kv.second;
                state.packet.packet_stable_mismatches.push_back(mismatch);
            }
        }
        StreamBeat beat;
        beat.cycle = row.cycle;
        beat.time = row.time;
        beat.beat_index = row.beat_index;
        beat.fields = row.fields;
        state.packet.beats.push_back(beat);
    };

    int cycle = 0;
    for (const auto& sample : sampled_edges) {
        npiFsdbTime t = sample.time;
        if (!analysis.has_scanned_samples) {
            analysis.scanned_begin = t;
            analysis.has_scanned_samples = true;
        }
        analysis.scanned_end = t;
        analysis.clock_edges++;
        std::map<std::string, StreamValue> values;
        for (size_t i = 0; i < deps.size(); ++i) {
            std::string raw = i < sample.values.size() ? sample.values[i] : "'bx";
            std::string bits = sample_bits_from_raw(raw);
            values[deps[i]] = StreamValue{bits, bits.find_first_of("xz") == std::string::npos};
        }

        auto eval = [&](StreamExpression& expr, const std::string& label) -> StreamValue {
            if (expr.text().empty()) return StreamValue{"0", true};
            StreamValue out;
            std::string eval_error;
            if (!expr.evaluate(values, out, eval_error)) {
                error = label + " evaluate failed: " + eval_error;
                return x_value();
            }
            return out;
        };

        StreamValue reset_v{"0", true};
        if (config.has_reset) reset_v = values[kResetDependency];
        StreamValue vld_v = eval(compiled.vld, "vld");
        if (!error.empty()) return false;
        StreamValue rdy_v = config.rdy.empty() ? StreamValue{"1", true} : eval(compiled.rdy, "rdy");
        if (!error.empty()) return false;
        StreamValue bp_v = config.bp.empty() ? StreamValue{"0", true} : eval(compiled.bp, "bp");
        if (!error.empty()) return false;
        StreamValue sop_v = config.sop.empty() ? StreamValue{"0", true} : eval(compiled.sop, "sop");
        if (!error.empty()) return false;
        StreamValue eop_v = config.eop.empty() ? StreamValue{"0", true} : eval(compiled.eop, "eop");
        if (!error.empty()) return false;

        StreamRow row;
        row.cycle = cycle;
        row.time = t;
        row.reset = config.has_reset && reset_is_active(config.reset, reset_v.bits);
        row.vld = stream_value_truthy(vld_v, false);
        row.rdy = stream_value_truthy(rdy_v, false);
        row.bp = stream_value_truthy(bp_v, true);
        row.sop = stream_value_truthy(sop_v, false);
        row.eop = stream_value_truthy(eop_v, false);
        row.control_xz_count = (stream_value_has_xz(reset_v) ? 1 : 0) +
                               (stream_value_has_xz(vld_v) ? 1 : 0) +
                               (stream_value_has_xz(rdy_v) ? 1 : 0) +
                               (stream_value_has_xz(bp_v) ? 1 : 0) +
                               (stream_value_has_xz(sop_v) ? 1 : 0) +
                               (stream_value_has_xz(eop_v) ? 1 : 0);

        bool flow = true;
        if (!config.rdy.empty()) flow = flow && row.rdy;
        if (!config.bp.empty()) flow = flow && !row.bp;
        row.transfer = row.vld && flow && !row.reset;
        if (!row.reset) {
            if (!config.rdy.empty() && !config.bp.empty()) {
                row.stall = row.vld && (!row.rdy || row.bp);
                if (!row.rdy && row.bp) row.stall_reason = "rdy_low_and_bp_high";
                else if (!row.rdy) row.stall_reason = "rdy_low";
                else if (row.bp) row.stall_reason = "bp_high";
            } else if (!config.rdy.empty()) {
                row.stall = row.vld && !row.rdy;
                if (row.stall) row.stall_reason = "rdy_low";
            } else if (!config.bp.empty()) {
                row.stall = row.vld && row.bp;
                if (row.stall) row.stall_reason = "bp_high";
            }
        }
        if (row.vld) analysis.vld_cycles++;
        if (row.stall) analysis.stall_cycles++;
        if (row.vld && row.rdy && row.bp && !config.rdy.empty() && !config.bp.empty())
            analysis.ready_bp_conflict_count++;
        analysis.control_xz_count += row.control_xz_count;

        if (!config.data.empty()) {
            row.fields["data"] = eval(compiled.data, "data");
            if (!error.empty()) return false;
        }
        for (auto& kv : compiled.beat_fields) {
            row.fields[kv.first] = eval(kv.second, "beat_fields." + kv.first);
            if (!error.empty()) return false;
        }
        for (auto& kv : compiled.packet_stable_fields) {
            row.packet_stable_fields[kv.first] = eval(kv.second, "packet_stable_fields." + kv.first);
            if (!error.empty()) return false;
        }
        if (!config.channel_id.empty()) {
            row.channel = eval(compiled.channel, "channel_id");
            if (!error.empty()) return false;
        }
        for (const auto& kv : row.fields) {
            if (stream_value_has_xz(kv.second)) row.data_xz_count++;
        }
        for (const auto& kv : row.packet_stable_fields) {
            if (stream_value_has_xz(kv.second)) row.data_xz_count++;
        }
        analysis.data_xz_count += row.data_xz_count;

        bool channel_ok = !has_channel_filter;
        if (has_channel_filter) {
            unsigned long long got = 0;
            channel_ok = value_u64(row.channel, got) && got == channel_filter_value;
        }

        if (row.stall) {
            if (!in_stall) {
                in_stall = true;
                current_stall = StreamStallWindow();
                current_stall.start_cycle = cycle;
                current_stall.start_time = t;
                current_stall.reason = row.stall_reason;
            }
            current_stall.cycles++;
        } else {
            finish_stall(t, cycle);
        }

        if (row.reset && stream_packet_enabled(config)) {
            finish_packet(single_packet, true);
            for (auto& kv : channel_packets) {
                finish_packet(kv.second, true);
            }
        }

        if (row.transfer) {
            analysis.transfer_count++;
            if (stream_packet_enabled(config)) {
                PacketState* state = &single_packet;
                if (config.allow_interleaving) {
                    if (row.channel.bits.empty() || stream_value_has_xz(row.channel)) {
                        error = "interleaved packet stream requires known channel_id on every transfer";
                        return false;
                    }
                    state = &channel_packets[stream_value_key(row.channel)];
                } else if (config.channel_id_valid == "every_beat" && single_packet.active &&
                           !single_packet.packet.channel.bits.empty() &&
                           !stream_value_equal(single_packet.packet.channel, row.channel)) {
                    error = "non-interleaved packet channel_id changed within a packet";
                    return false;
                }

                if (row.sop) start_packet(*state, row, false);
                else if (!state->active) start_packet(*state, row, true);

                if (state->active) {
                    append_packet_beat(*state, row);
                    if (row.eop) finish_packet(*state, false);
                }
            }
            bool selected = channel_ok;
            if (options.filter.enabled && !stream_packet_enabled(config)) {
                const ValueFilterMatch result = channel_ok
                    ? match_filter_fields(filter_view(row), options.filter)
                    : ValueFilterMatch::No;
                if (result == ValueFilterMatch::Unresolved)
                    analysis.unresolved_filter_count++;
                selected = result == ValueFilterMatch::Yes;
                if (selected) analysis.matched_transfer_count++;
            } else if (has_channel_filter && selected) {
                analysis.matched_transfer_count++;
            }
            if (selected && (!options.filter.enabled || !stream_packet_enabled(config))) {
                if (!analysis.has_transfer_evidence) {
                    analysis.first_transfer = row;
                    analysis.has_transfer_evidence = true;
                }
                analysis.last_transfer = row;
                const int retain_limit = options.retain_limit == 0
                    ? options.limit : options.retain_limit;
                if (retain_limit <= 0 || static_cast<int>(analysis.transfers.size()) < retain_limit)
                    analysis.transfers.push_back(row);
                else
                    analysis.response_truncated = true;
            }
        }

        cycle++;
    }
    if (sample_truncated) analysis.analysis_complete = false;
    finish_stall(sampled_edges.empty() ? options.end : sampled_edges.back().time, cycle);
    finish_packet(single_packet, true);
    for (auto& kv : channel_packets) finish_packet(kv.second, true);
    std::sort(analysis.packets.begin(), analysis.packets.end(),
              [](const StreamPacket& a, const StreamPacket& b) {
                  if (a.start_time != b.start_time) return a.start_time < b.start_time;
                  return a.packet_index < b.packet_index;
              });
    if (record_probe) {
        analysis_probe().record(
            "build", "stream", config.name,
            AnalysisProbeMetrics{0, 0, 0,
                                 estimate_stream_analysis_bytes(analysis), 0});
    }
    return true;
}
#endif

Json stream_row_json(const StreamRow& row) {
    Json j;
    j["cycle"] = row.cycle;
    j["time"] = format_time(row.time);
    j["vld"] = row.vld;
    j["rdy"] = row.rdy;
    j["bp"] = row.bp;
    j["sop"] = row.sop;
    j["eop"] = row.eop;
    j["transfer"] = row.transfer;
    j["stall"] = row.stall;
    if (!row.stall_reason.empty()) j["stall_reason"] = row.stall_reason;
    if (row.packet_index >= 0) j["packet_index"] = row.packet_index;
    j["beat_index"] = row.beat_index;
    j["fields"] = fields_json(row.fields);
    if (!row.packet_stable_fields.empty()) j["packet_stable_fields"] = fields_json(row.packet_stable_fields);
    if (!row.channel.bits.empty()) j["channel_id"] = stream_value_json(row.channel);
    return j;
}

Json stream_stall_json(const StreamStallWindow& stall) {
    return Json{{"start_cycle", stall.start_cycle}, {"end_cycle", stall.end_cycle},
                {"start_time", format_time(stall.start_time)}, {"end_time", format_time(stall.end_time)},
                {"cycles", stall.cycles}, {"reason", stall.reason}};
}

Json stream_packet_json(const StreamPacket& packet) {
    Json j{{"packet_index", packet.packet_index},
           {"start_cycle", packet.start_cycle}, {"end_cycle", packet.end_cycle},
           {"start_time", format_time(packet.start_time)}, {"end_time", format_time(packet.end_time)},
           {"beat_count", packet.beat_count},
           {"partial_begin", packet.partial_begin}, {"partial_end", packet.partial_end},
           {"packet_stable_fields", fields_json(packet.packet_stable_fields)},
           {"packet_stable_mismatches", packet_stable_mismatches_json(packet.packet_stable_mismatches)},
           {"beat_fields_preview", beat_preview_json(packet.beats)},
           {"first_fields", fields_json(packet.first_fields)},
           {"last_fields", fields_json(packet.last_fields)}};
    if (!packet.channel.bits.empty()) j["channel_id"] = stream_value_json(packet.channel);
    return j;
}

Json stream_summary_json(const StreamConfig& config, const StreamAnalysis& analysis) {
    Json j;
    j["stream"] = config.name;
    j["sampling_mode"] = "clock_edge";
    j["clock"] = config.clock_sample.clock;
    j["edge"] = clock_edge_kind_text(config.clock_sample.edge);
    if (config.clock_sample.edge != ClockEdgeKind::Negedge)
        j["sample_point"] = clock_sample_point_text(config.clock_sample.sample_point);
    j["sample_time_semantics"] = "time is sample_time";
    j["handshake"] = stream_handshake_text(config);
    j["packet_enabled"] = stream_packet_enabled(config);
    j["clock_edges"] = analysis.clock_edges;
    j["vld_cycles"] = analysis.vld_cycles;
    j["transfer_count"] = analysis.transfer_count;
    j["stall_cycles"] = analysis.stall_cycles;
    j["stall_windows"] = analysis.stalls.size();
    j["complete_packet_count"] = analysis.complete_packet_count;
    j["partial_packet_count"] = analysis.partial_packet_count;
    if (!stream_packet_enabled(config))
        j["packet_count_status"] = "not_configured";
    else if (analysis.partial_packet_count > 0 || !analysis.analysis_complete)
        j["packet_count_status"] = "ambiguous";
    else
        j["packet_count_status"] = "exact";
    j["control_xz_count"] = analysis.control_xz_count;
    j["data_xz_count"] = analysis.data_xz_count;
    j["ready_bp_conflict_count"] = analysis.ready_bp_conflict_count;
    j["packet_stable_mismatch_count"] = analysis.packet_stable_mismatch_count;
    std::vector<std::string> truncation_scopes;
    if (!analysis.analysis_complete)
        truncation_scopes.push_back("analysis_samples");
    if (analysis.response_truncated)
        truncation_scopes.push_back("response_transfers");
    xdebug_core::set_completeness(
        j,
        analysis.analysis_complete,
        analysis.analysis_complete,
        analysis.response_truncated,
        static_cast<std::size_t>(analysis.transfer_count),
        analysis.transfers.size(),
        truncation_scopes);
    j["requested_range"] = {{"begin", format_time(analysis.requested_begin)},
                             {"end", format_time(analysis.requested_end)}};
    j["scanned_range"] = {{"begin", analysis.has_scanned_samples
        ? Json(format_time(analysis.scanned_begin)) : Json(nullptr)},
                           {"end", analysis.has_scanned_samples
        ? Json(format_time(analysis.scanned_end)) : Json(nullptr)}};
    if (analysis.has_transfer_evidence) {
        j["first_transfer_time"] = format_time(analysis.first_transfer.time);
        j["last_transfer_time"] = format_time(analysis.last_transfer.time);
    }
    if (!analysis.stalls.empty()) {
        j["first_stall_time"] = format_time(analysis.stalls.front().start_time);
        j["last_stall_time"] = format_time(analysis.stalls.back().start_time);
    }
    return j;
}

Json stream_static_validation_json(npiFsdbFileHandle file,
                                   const StreamConfig& config) {
    Json validation;
    validation["status"] = "ok";
    validation["signals"] = Json::array();
    for (const auto& item : config.signals) {
        Json signal = {{"alias", item.first}, {"requested_path", item.second}};
        npiFsdbSigHandle handle = npi_fsdb_sig_by_name(file, item.second.c_str(), nullptr);
        if (!handle) {
            signal["status"] = "signal_not_found";
            validation["status"] = "error";
        } else {
            NPI_INT32 width = 0;
            const NPI_BYTE8* full_name =
                npi_fsdb_sig_property_str(npiFsdbSigFullName, handle);
            npi_fsdb_sig_property(npiFsdbSigRangeSize, handle, &width);
            signal["resolved_path"] = full_name
                ? reinterpret_cast<const char*>(full_name) : item.second;
            signal["width"] = width > 0 ? static_cast<int>(width) : 0;
            signal["status"] = "ok";
        }
        validation["signals"].push_back(signal);
    }
    validation["sampling"] = {
        {"clock", config.clock_sample.clock},
        {"edge", clock_edge_kind_text(config.clock_sample.edge)},
        {"sample_point", config.clock_sample.edge == ClockEdgeKind::Negedge
            ? Json(nullptr)
            : Json(clock_sample_point_text(config.clock_sample.sample_point))}
    };
    validation["packet_rules"] = {
        {"packet_enabled", stream_packet_enabled(config)},
        {"channel_id_valid", config.channel_id_valid},
        {"allow_interleaving", config.allow_interleaving}
    };
    return validation;
}

} // namespace xdebug_waveform
