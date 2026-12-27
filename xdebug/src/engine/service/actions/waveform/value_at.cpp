#include "service/engine_action_handler.h"
#include "api/text_response_builder.h"
#include "service/engine_action_registry.h"
#include "service/engine_globals.h"
#include "service/config_store_error.h"
#include "service/offset_args.h"
#include "clock_point_query.h"
#include "waveform_action_error_helpers.h"

#include "waveform/apb/apb_manager.h"
#include "waveform/axi/axi_manager.h"
#include "waveform/list/list_manager.h"
#include "waveform/stream/stream_expr.h"
#include "waveform/stream/stream_manager.h"
#include "waveform/value/value_collection.h"
#include "waveform/io/fsdb_value_reader.h"
#include "waveform/io/value_reader.h"
#include "core/value/logic_value.h"
#include "core/npi/time_contract.h"

#include "npi_fsdb.h"
#include "npi_L1.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <memory>
#include <numeric>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace xdebug_design {
namespace {

using xdebug_waveform::ValueCollectionDependency;
using xdebug_waveform::ValueCollectionEntry;
using xdebug_waveform::ValueCollectionEntryKind;
using xdebug_waveform::ValueCollectionProvider;

constexpr char kLookupSeparator = '\x1f';

struct SliceHintOptions {
    bool present = false;
    long long chunk_width = 0;
    long long count = 1;
};

struct RequestedTime {
    RequestedTime(
        std::string requested_arg_path,
        npiFsdbTime requested_value,
        std::string requested_formatted)
        : arg_path(std::move(requested_arg_path)),
          value(requested_value),
          formatted(std::move(requested_formatted)) {}

    std::string arg_path;
    npiFsdbTime value;
    std::string formatted;
};

struct ObservedValue {
    std::string status;
    Json value;
    xdebug_waveform::StreamValue expression_value;
    Json origin_time;
    bool clamped = false;
};

struct OffsetPlan {
    bool has_offset = false;
    xdebug_waveform::Offset default_offset;
    bool has_entry_offsets = false;
    std::map<std::string, xdebug_waveform::Offset> entry_offsets;
    std::set<std::string> valid_keys;

    xdebug_waveform::Offset offset_for(const std::string& key) const {
        auto found = entry_offsets.find(key);
        if (found != entry_offsets.end()) return found->second;
        return default_offset;
    }
};

struct ReadTarget {
    std::string lookup;
    std::string path;
    xdebug_waveform::Offset offset;
};

std::string lookup_key(const std::string& path,
                       const xdebug_waveform::Offset& offset) {
    std::string key = path;
    key.push_back(kLookupSeparator);
    key += xdebug_waveform::offset_key(offset);
    return key;
}

std::string trim_copy(const std::string& text) {
    size_t begin = 0;
    while (begin < text.size() &&
           std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    size_t end = text.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

SliceHintOptions parse_slice_hint(const ContractJsonView& args) {
    SliceHintOptions options;
    ContractJsonView hint = args["slice_hint"];
    if (!hint.exists()) return options;
    options.present = true;
    options.chunk_width = hint.value("chunk_width", 0LL);
    options.count = hint.value("count", 1LL);
    return options;
}

Json point_clock_args_json(const ContractJsonView& args) {
    Json clock_args = Json::object();
    for (const char* key :
         {"clock", "edge", "sample_point", "edge_semantics"}) {
        ContractJsonView value = args[key];
        if (value.exists()) {
            clock_args[key] = value.get<std::string>();
        }
    }
    return clock_args;
}

Json make_xbit_hints(
    const SliceHintOptions& hint,
    const std::string& signal,
    const std::string& raw) {
    if (!hint.present) return Json();
    Json slices = Json::array();
    Json commands = Json::array();
    for (long long index = 0; index < hint.count; ++index) {
        const long long lo = index * hint.chunk_width;
        const long long hi = lo + hint.chunk_width - 1;
        slices.push_back({
            {"index", index},
            {"range",
             "[" + std::to_string(hi) + ":" +
                 std::to_string(lo) + "]"},
        });
        commands.push_back(
            "tools/xbit slice \"" + trim_copy(raw) + "\" " +
            std::to_string(hi) + " " + std::to_string(lo) +
            " --json");
    }
    return Json{
        {"status", "ready"},
        {"signal", signal},
        {"raw_value", trim_copy(raw)},
        {"chunk_width", hint.chunk_width},
        {"count", hint.count},
        {"slices", slices},
        {"commands", commands},
    };
}

Json source_not_found_error(
    const std::string& kind,
    const std::string& name) {
    return make_handler_error(
        "CONFIG_NOT_FOUND",
        kind + " config not found: " + name,
        {
            {"invalid_arg", "args." + kind},
            {"expected", "name of a loaded " + kind + " config"},
            {"missing_name", name},
            {"missing_resource", kind + " config"},
        });
}

bool load_collection(
    const std::string& kind,
    const std::string& name,
    std::unique_ptr<ValueCollectionProvider>& collection,
    Json& error) {
    if (kind == "signal") {
        collection =
            xdebug_waveform::make_signal_value_collection(name);
        return true;
    }
    if (kind == "list") {
        xdebug_waveform::SignalList list;
        xdebug_waveform::ListManager manager;
        xdebug_waveform::StoreResult loaded =
            manager.get_list(xdebug_waveform::g_session_id, name, list);
        if (loaded.status == xdebug_waveform::StoreStatus::NotFound) {
            error = source_not_found_error(kind, name);
            return false;
        }
        if (!loaded.ok()) {
            error = make_config_store_error(loaded);
            return false;
        }
        collection =
            xdebug_waveform::make_list_value_collection(list);
        return true;
    }
    if (kind == "apb") {
        xdebug_waveform::ApbConfig config;
        xdebug_waveform::ApbManager manager;
        xdebug_waveform::StoreResult loaded =
            manager.get_apb(xdebug_waveform::g_session_id, name, config);
        if (loaded.status == xdebug_waveform::StoreStatus::NotFound) {
            error = source_not_found_error(kind, name);
            return false;
        }
        if (!loaded.ok()) {
            error = make_config_store_error(loaded);
            return false;
        }
        collection =
            xdebug_waveform::make_apb_value_collection(config);
        return true;
    }
    if (kind == "axi") {
        xdebug_waveform::AxiConfig config;
        xdebug_waveform::AxiManager manager;
        xdebug_waveform::StoreResult loaded =
            manager.get_axi(xdebug_waveform::g_session_id, name, config);
        if (loaded.status == xdebug_waveform::StoreStatus::NotFound) {
            error = source_not_found_error(kind, name);
            return false;
        }
        if (!loaded.ok()) {
            error = make_config_store_error(loaded);
            return false;
        }
        collection =
            xdebug_waveform::make_axi_value_collection(config);
        return true;
    }
    xdebug_waveform::StreamConfig config;
    xdebug_waveform::StreamManager manager;
    xdebug_waveform::StoreResult loaded =
        manager.get_stream(xdebug_waveform::g_session_id, name, config);
    if (loaded.status == xdebug_waveform::StoreStatus::NotFound) {
        error = source_not_found_error(kind, name);
        return false;
    }
    if (!loaded.ok()) {
        error = make_config_store_error(loaded);
        return false;
    }
    std::string compile_error;
    collection = xdebug_waveform::make_stream_value_collection(
        config, compile_error);
    if (!collection) {
        error = make_handler_error(
            "CONFIG_STORE_INVALID",
            "stored stream config cannot materialize value entries",
            {
                {"invalid_arg", "args.stream"},
                {"stream", name},
                {"cause", compile_error},
            });
        return false;
    }
    return true;
}

bool parse_times(
    const ContractJsonView& args,
    std::vector<RequestedTime>& times,
    Json& error) {
    Json requested = Json::array();
    std::vector<std::string> arg_paths;
    if (args["time"].exists()) {
        requested.push_back(args["time"].get<std::string>());
        arg_paths.push_back("args.time");
    } else {
        requested = args["times"].consume_subtree(
            "value_at_times_parser");
        for (size_t index = 0; index < requested.size(); ++index) {
            arg_paths.push_back(
                "args.times[" + std::to_string(index) + "]");
        }
    }
    std::set<std::string> canonical_times;
    for (size_t index = 0; index < requested.size(); ++index) {
        const std::string text = requested[index].get<std::string>();
        npiFsdbTime parsed = 0;
        std::string time_error;
        if (!xdebug_waveform::parse_user_time(
                text.c_str(), false, parsed, time_error)) {
            error = waveform_time_error(
                "value.at",
                arg_paths[index],
                time_error.empty()
                    ? "failed to parse time: " + text
                    : time_error);
            return false;
        }
        const std::string formatted =
            xdebug_core::format_time(
                xdebug_waveform::g_fsdb_file, parsed);
        if (!canonical_times.insert(formatted).second) {
            error = waveform_invalid_arg_error(
                "value.at",
                arg_paths[index],
                "times must resolve to unique canonical waveform points",
                "remove duplicate or equivalent time values");
            return false;
        }
        times.push_back({arg_paths[index], parsed, formatted});
    }
    return true;
}

bool parse_value_at_offsets(
    ContractJsonView& args,
    const ValueCollectionProvider& collection,
    OffsetPlan& plan,
    Json& error) {
    for (const ValueCollectionEntry& entry : collection.entries()) {
        if (entry.kind == ValueCollectionEntryKind::Signal) {
            plan.valid_keys.insert(entry.key);
        }
        for (const ValueCollectionDependency& dependency :
             entry.dependencies) {
            plan.valid_keys.insert(dependency.alias);
        }
    }

    ContractJsonView offset_view = args["offset"];
    if (offset_view.exists()) {
        Json raw = offset_view.consume_subtree("value_at_offset_parser");
        if (!parse_offset_object(xdebug_waveform::g_fsdb_file, raw,
                                 "args.offset", plan.default_offset, error)) {
            return false;
        }
        plan.has_offset = true;
    }

    ContractJsonView entries_view = args["entry_offsets"];
    if (entries_view.exists()) {
        Json raw =
            entries_view.consume_subtree("value_at_entry_offsets_parser");
        if (!raw.is_object() || raw.empty()) {
            error = waveform_invalid_arg_error(
                "value.at", "args.entry_offsets",
                "entry_offsets must be a non-empty object",
                "map entry key to a structured offset object");
            return false;
        }
        for (auto it = raw.begin(); it != raw.end(); ++it) {
            if (plan.valid_keys.count(it.key()) == 0) {
                Json known = Json::array();
                for (const std::string& key : plan.valid_keys) {
                    known.push_back(key);
                }
                error = make_handler_error(
                    "INVALID_ARGUMENT",
                    "unknown entry_offsets key: " + it.key(),
                    {{"invalid_arg", "args.entry_offsets." + it.key()},
                     {"expected", "one of the returned entry keys"},
                     {"available_values", known}});
                return false;
            }
            xdebug_waveform::Offset parsed;
            if (!parse_offset_object(
                    xdebug_waveform::g_fsdb_file, it.value(),
                    "args.entry_offsets." + it.key(), parsed, error)) {
                return false;
            }
            plan.entry_offsets[it.key()] = parsed;
        }
        plan.has_entry_offsets = true;
    }
    return true;
}

std::vector<ReadTarget> build_targets(
    const ValueCollectionProvider& collection,
    const OffsetPlan& plan) {
    std::vector<ReadTarget> targets;
    std::set<std::string> seen;
    auto add = [&](const std::string& key, const std::string& path) {
        xdebug_waveform::Offset offset = plan.offset_for(key);
        std::string lookup = lookup_key(path, offset);
        if (!seen.insert(lookup).second) return;
        ReadTarget target;
        target.lookup = lookup;
        target.path = path;
        target.offset = offset;
        targets.push_back(target);
    };
    for (const ValueCollectionEntry& entry : collection.entries()) {
        if (entry.kind == ValueCollectionEntryKind::Signal) {
            add(entry.key, entry.path);
        }
        for (const ValueCollectionDependency& dependency :
             entry.dependencies) {
            add(dependency.alias, dependency.path);
        }
    }
    return targets;
}

ObservedValue observed_from_logic(
    npiFsdbSigHandle handle,
    const std::string& raw,
    char radix,
    const Json& origin_time,
    bool clamped) {
    const xdebug_core::LogicValue logic =
        xdebug_waveform::logic_value_from_fsdb_signal(
            handle, raw, radix);
    ObservedValue observed;
    if (!logic.valid) {
        // A value that cannot be parsed is not real X/Z data.  Report the
        // sampling point as invalid instead of publishing a logicValue object
        // that downstream callers would interpret as an X sample.
        observed.status = "invalid_value";
        return observed;
    }
    observed.status = "ok";
    observed.value = xdebug_core::logic_value_json(logic);
    observed.expression_value = xdebug_waveform::StreamValue(
        logic.bits.empty() ? "x" : logic.bits,
        !xdebug_core::logic_value_has_xz(logic),
        logic.width_reliable);
    observed.origin_time = origin_time;
    observed.clamped = clamped;
    return observed;
}

ObservedValue observed_from_json(const Json& cell) {
    ObservedValue observed;
    observed.status =
        cell.value("status", std::string("missing_value"));
    if (observed.status != "ok") return observed;
    observed.value = cell.value("value", Json());
    if (cell.contains("origin_time") && cell["origin_time"].is_string()) {
        observed.origin_time = cell["origin_time"];
    }
    observed.clamped = cell.value("clamped", false);
    std::string bits;
    bool known = false;
    bool width_reliable = true;
    if (observed.value.is_string()) {
        xdebug_core::LogicValue parsed =
            xdebug_core::parse_user_logic_literal(
                observed.value.get<std::string>());
        if (parsed.valid && !parsed.bits.empty()) {
            bits = parsed.bits;
            known = parsed.known;
            width_reliable = parsed.width_reliable;
        }
    } else if (observed.value.is_object()) {
        known = observed.value.value("known", false);
        width_reliable =
            observed.value.contains("width") &&
            observed.value["width"].is_number_integer() &&
            observed.value["width"].get<int>() > 0;
        if (observed.value.contains("bits") &&
            observed.value["bits"].is_string()) {
            bits = observed.value["bits"].get<std::string>();
        } else if (observed.value.contains("value") &&
                   observed.value["value"].is_string()) {
            xdebug_core::LogicValue parsed =
                xdebug_core::parse_user_logic_literal(
                    observed.value["value"].get<std::string>());
            if (parsed.valid && !parsed.bits.empty()) {
                bits = parsed.bits;
                known = parsed.known;
            }
        }
    }
    observed.expression_value = xdebug_waveform::StreamValue(
        bits.empty() ? "x" : bits,
        known,
        width_reliable);
    return observed;
}

bool sample_dependencies(
    const std::vector<ReadTarget>& targets,
    const RequestedTime& requested,
    bool clock_sampled,
    const xdebug_waveform::ClockSampleSpec& clock_spec,
    xdebug_waveform::SignalValueReader* reader,
    const std::string& source_arg,
    std::map<std::string, ObservedValue>& observed,
    Json& clock_context,
    Json& error) {
    observed.clear();
    if (clock_sampled) {
        std::vector<PointSignalSpec> specs;
        specs.reserve(targets.size());
        for (const ReadTarget& target : targets) {
            specs.push_back({target.lookup, target.path, target.offset});
        }
        ClockPointQueryResult point;
        if (!build_clock_point_query(
                xdebug_waveform::g_fsdb_file,
                clock_spec,
                requested.value,
                requested.formatted,
                specs,
                npiFsdbBinStrVal,
                'b',
                "value.at",
                source_arg,
                reader,
                point,
                error,
                false)) {
            return false;
        }
        for (size_t index = 0; index < targets.size(); ++index) {
            Json middle =
                index < point.rows.size()
                    ? point.rows[index].value(
                          "middle", Json::object())
                    : Json{{"status", "missing_value"}};
            observed[targets[index].lookup] = observed_from_json(middle);
        }
        clock_context = point.clock_context;
        return true;
    }

    for (const ReadTarget& target : targets) {
        const xdebug_waveform::SignalHandleInfo& info =
            reader->handles().get(target.path);
        if (!info.handle) {
            observed[target.lookup].status = "signal_not_found";
            continue;
        }
        if (info.aggregate_root) {
            error = waveform_aggregate_signal_error(
                "value.at", source_arg, target.path);
            return false;
        }
        xdebug_waveform::ReaderEntry entry;
        entry.key = target.lookup;
        entry.path = target.path;
        entry.offset = target.offset;
        xdebug_waveform::ReaderCell cell;
        std::string read_error;
        if (!reader->read_one(entry, requested.value,
                              xdebug_waveform::ReadMode::Current, cell,
                              read_error)) {
            error = make_handler_error(
                "ACTION_FAILED", read_error,
                {{"entry", target.lookup}, {"signal", target.path}});
            return false;
        }
        switch (cell.status) {
        case xdebug_waveform::CellStatus::Ok: {
            Json origin =
                !xdebug_waveform::offset_is_identity(target.offset)
                    ? Json(xdebug_core::format_time(
                          xdebug_waveform::g_fsdb_file, cell.origin_time))
                    : Json();
            observed[target.lookup] = observed_from_logic(
                info.handle, cell.raw, cell.radix, origin,
                cell.clamped);
            break;
        }
        case xdebug_waveform::CellStatus::SignalNotFound:
            observed[target.lookup].status = "signal_not_found";
            break;
        case xdebug_waveform::CellStatus::AggregateRoot:
            error = waveform_aggregate_signal_error(
                "value.at", source_arg, target.path);
            return false;
        case xdebug_waveform::CellStatus::CycleOutOfRange:
            error = make_handler_error(
                "OFFSET_OUT_OF_RANGE",
                "cycle offset resolves beyond the clock edge range",
                {{"invalid_arg", source_arg},
                 {"received", target.lookup},
                 {"expected", "cycle offset inside the waveform clock edge range"}});
            return false;
        default:
            observed[target.lookup].status = "missing_value";
            break;
        }
    }
    return true;
}

Json entry_cell(
    const ValueCollectionEntry& entry,
    const std::map<std::string, ObservedValue>& observed,
    const OffsetPlan& plan,
    const SliceHintOptions& slice_hint,
    bool direct_signal,
    Json& error) {
    Json cell = {{"key", entry.key}};
    if (entry.kind == ValueCollectionEntryKind::Signal) {
        const std::string lookup =
            lookup_key(entry.path, plan.offset_for(entry.key));
        const auto found = observed.find(lookup);
        const std::string status =
            found == observed.end()
                ? "missing_value" : found->second.status;
        cell["status"] = status;
        if (status == "ok") {
            cell["value"] = found->second.value;
            if (!found->second.origin_time.is_null()) {
                cell["origin_time"] = found->second.origin_time;
            }
            if (found->second.clamped) cell["clamped"] = true;
            if (direct_signal) {
                std::string raw_literal;
                if (found->second.value.is_string()) {
                    raw_literal = found->second.value.get<std::string>();
                } else if (found->second.value.is_object() &&
                           found->second.value.contains("value") &&
                           found->second.value["value"].is_string()) {
                    raw_literal = found->second.value["value"].get<std::string>();
                }
                if (!raw_literal.empty()) {
                    Json hints = make_xbit_hints(
                        slice_hint,
                        entry.path,
                        raw_literal);
                    if (!hints.is_null()) cell["xbit_hints"] = hints;
                }
            }
        }
        return cell;
    }

    std::map<std::string, xdebug_waveform::StreamValue> operands;
    Json missing = Json::array();
    Json origin_times = Json::object();
    for (const ValueCollectionDependency& dependency :
         entry.dependencies) {
        const xdebug_waveform::Offset offset =
            plan.offset_for(dependency.alias);
        const std::string lookup =
            lookup_key(dependency.path, offset);
        const auto found = observed.find(lookup);
        if (found == observed.end() ||
            found->second.status != "ok") {
            missing.push_back(dependency.alias);
            continue;
        }
        operands[dependency.alias] =
            found->second.expression_value;
        if (!xdebug_waveform::offset_is_identity(offset) &&
            !found->second.origin_time.is_null()) {
            origin_times[dependency.alias] =
                found->second.origin_time;
        }
    }
    if (!missing.empty()) {
        cell["status"] = "missing_dependency";
        cell["missing_dependencies"] = missing;
        return cell;
    }
    xdebug_waveform::StreamValue value;
    std::string evaluate_error;
    if (!entry.compiled_expression->evaluate(
            operands, value, evaluate_error)) {
        error = make_handler_error(
            "EXPRESSION_EVALUATION_FAILED",
            "failed to evaluate configured stream expression",
            {
                {"entry", entry.key},
                {"expression", entry.expression},
                {"cause", evaluate_error},
            });
        return Json();
    }
    cell["status"] = "ok";
    cell["value"] = xdebug_waveform::stream_value_json(value);
    if (!origin_times.empty()) cell["origin_times"] = origin_times;
    return cell;
}

class ValueAtHandler final : public EngineActionHandler {
public:
    const char* action_name() const override { return "value.at"; }
    bool needs_design() const override { return false; }
    bool needs_waveform() const override { return true; }

    Json run(
        ContractBoundRequest& request,
        EngineActionContext&) const override {
        ContractJsonView args = request.args();
        std::string source_kind;
        std::string source_name;
        for (const char* selector :
             {"signal", "list", "apb", "stream", "axi"}) {
            ContractJsonView value = args[selector];
            if (!value.exists()) continue;
            source_kind = selector;
            source_name = value.get<std::string>();
            break;
        }

        std::unique_ptr<ValueCollectionProvider> collection;
        Json error;
        if (!load_collection(
                source_kind, source_name, collection, error)) {
            return error;
        }
        if (source_kind == "signal") {
            npiFsdbSigHandle handle =
                npi_fsdb_sig_by_name(
                    xdebug_waveform::g_fsdb_file,
                    source_name.c_str(),
                    nullptr);
            if (!handle) {
                return waveform_signal_not_found_error(
                    action_name(), source_name);
            }
            if (xdebug_waveform::fsdb_signal_is_aggregate_root(handle)) {
                return waveform_aggregate_signal_error(
                    action_name(), "args.signal", source_name);
            }
        }

        std::vector<RequestedTime> times;
        if (!parse_times(args, times, error)) return error;

        const bool clock_sampled = args.contains("clock");
        if (!clock_sampled &&
            (args.contains("edge") ||
             args.contains("sample_point") ||
             args.contains("edge_semantics"))) {
            return waveform_invalid_arg_error(
                action_name(),
                args.contains("edge")
                    ? "args.edge"
                    : (args.contains("sample_point")
                           ? "args.sample_point"
                           : "args.edge_semantics"),
                "edge, sample_point, and edge_semantics require args.clock",
                "omit them for raw-time reads, or provide args.clock");
        }
        xdebug_waveform::ClockSampleSpec clock_spec;
        if (clock_sampled) {
            Json clock_args = point_clock_args_json(args);
            if (!parse_point_clock_args(
                    clock_args, clock_spec, error)) {
                return error;
            }
        }

        OffsetPlan plan;
        if (!parse_value_at_offsets(args, *collection, plan, error)) {
            return error;
        }

        const SliceHintOptions slice_hint =
            parse_slice_hint(args);
        const std::vector<ReadTarget> targets =
            build_targets(*collection, plan);
        Json entries = Json::array();
        for (const ValueCollectionEntry& entry :
             collection->entries()) {
            entries.push_back(
                xdebug_waveform::value_collection_entry_json(entry));
        }

        xdebug_waveform::SignalValueReader value_reader(
            xdebug_waveform::g_fsdb_file, npiFsdbBinStrVal);
        std::vector<size_t> order(times.size());
        std::iota(order.begin(), order.end(), static_cast<size_t>(0));
        std::stable_sort(
            order.begin(), order.end(),
            [&times](size_t left, size_t right) {
                return times[left].value < times[right].value;
            });
        std::vector<Json> sample_slots(times.size());
        for (size_t slot : order) {
            const RequestedTime& time = times[slot];
            std::map<std::string, ObservedValue> observed;
            Json clock_context;
            if (!sample_dependencies(
                    targets,
                    time,
                    clock_sampled,
                    clock_spec,
                    &value_reader,
                    "args." + source_kind,
                    observed,
                    clock_context,
                    error)) {
                return error;
            }
            Json values = Json::array();
            for (const ValueCollectionEntry& entry :
                 collection->entries()) {
                Json cell = entry_cell(
                    entry,
                    observed,
                    plan,
                    slice_hint,
                    source_kind == "signal",
                    error);
                if (!error.is_null()) return error;
                values.push_back(cell);
            }
            Json sample = {
                {"time", time.formatted},
                {"values", values},
            };
            if (clock_sampled) {
                sample["clock_context"] = clock_context;
            }
            sample_slots[slot] = sample;
        }
        Json samples = Json::array();
        for (const Json& sample : sample_slots) samples.push_back(sample);

        Json summary = {
            {"source_kind", collection->kind()},
            {"source_name", collection->name()},
            {"sampling_mode",
             clock_sampled ? "clock_sampled" : "raw_time"},
            {"time_count", static_cast<int>(times.size())},
            {"entry_count",
             static_cast<int>(collection->entries().size())},
        };
        if (plan.has_offset) {
            summary["offset"] = offset_echo_json(
                plan.default_offset, clock_sampled);
        }
        if (plan.has_entry_offsets) {
            summary["entry_offset_count"] =
                static_cast<int>(plan.entry_offsets.size());
        }

        return Json{
            {"summary", summary},
            {"entries", entries},
            {"samples", samples},
        };
    }

    std::string render_xout(const Json& response) const override {
        const Json data = response.value("data", Json::object());
        const Json entries = data.value("entries", Json::array());
        const Json samples = data.value("samples", Json::array());
        xdebug::TextResponseBuilder out("xdebug");
        out.emit_header(action_name());
        std::vector<std::string> columns{"name"};
        for (const auto& sample : samples)
            columns.push_back(sample.value("time", std::string()));
        std::vector<std::vector<std::string>> rows;
        for (size_t entry_index = 0; entry_index < entries.size(); ++entry_index) {
            const Json& entry = entries[entry_index];
            std::vector<std::string> row{
                entry.value("key", entry.value("path", std::string()))};
            for (const auto& sample : samples) {
                const Json values = sample.value("values", Json::array());
                if (entry_index >= values.size()) { row.push_back("missing_value"); continue; }
                const Json& cell = values[entry_index];
                const std::string status = cell.value("status", std::string("missing_value"));
                row.push_back(status == "ok" && cell.contains("value")
                    ? xdebug::json_to_xout_value(cell["value"]) : status);
            }
            rows.push_back(std::move(row));
        }
        out.emit_section("values");
        out.emit_table(columns, rows);
        std::vector<std::string> notes;
        std::vector<std::vector<std::string>> xbit_hint_rows;
        const Json& summary_obj =
            (response.contains("summary") && response["summary"].is_object())
                ? response["summary"] : Json::object();
        if (summary_obj.contains("value_width_complete") &&
            summary_obj["value_width_complete"].is_boolean() &&
            !summary_obj["value_width_complete"].get<bool>()) {
            notes.push_back(
                "value_width_complete=false (one or more signal widths could not be resolved)");
        }
        for (const auto& sample : samples) {
            if (!sample.is_object()) continue;
            const std::string t = sample.value("time", std::string());
            bool sample_has_miss = false;
            bool sample_had_cell_clamp = false;
            if (sample.contains("values") && sample["values"].is_array()) {
                const Json& vals = sample["values"];
                for (size_t idx = 0; idx < vals.size(); ++idx) {
                    const Json& cell = vals[idx];
                    if (!cell.is_object()) continue;
                    std::string label = cell.value("key", std::string());
                    if (label.empty() && idx < entries.size() && entries[idx].is_object()) {
                        label = entries[idx].value("key", entries[idx].value("path", std::string()));
                    }
                    const std::string status = cell.value("status", std::string("missing_value"));
                    if (status != "ok") sample_has_miss = true;
                    if (cell.value("clamped", false)) {
                        sample_had_cell_clamp = true;
                        const std::string orig =
                            (cell.contains("origin_time") && cell["origin_time"].is_string())
                                ? cell["origin_time"].get<std::string>()
                                : std::string();
                        std::string note = label.empty()
                            ? ("time " + t + " clamped to waveform boundary")
                            : (label + " at " + t + " clamped to waveform boundary");
                        if (!orig.empty()) note += " (origin_time=" + orig + ")";
                        notes.push_back(std::move(note));
                    } else if (cell.contains("origin_time") && cell["origin_time"].is_string()) {
                        const std::string orig = cell["origin_time"].get<std::string>();
                        if (!orig.empty() && orig != t) {
                            notes.push_back(
                                (label.empty() ? ("time " + t) : (label + " at " + t)) +
                                " sampled at origin_time=" + orig);
                        }
                    }
                    if (cell.contains("origin_times") && cell["origin_times"].is_object() &&
                        !cell["origin_times"].empty()) {
                        std::string joined;
                        for (auto it = cell["origin_times"].begin();
                             it != cell["origin_times"].end(); ++it) {
                            if (!joined.empty()) joined += ", ";
                            joined += it.key() + "=" + xdebug::json_to_xout_value(it.value());
                        }
                        notes.push_back(
                            (label.empty() ? ("time " + t) : (label + " at " + t)) +
                            " origin_times={" + joined + "}");
                    }
                    if (cell.contains("missing_dependencies") &&
                        cell["missing_dependencies"].is_array() &&
                        !cell["missing_dependencies"].empty()) {
                        std::string deps;
                        for (const auto& dep : cell["missing_dependencies"]) {
                            if (!deps.empty()) deps += ",";
                            deps += xdebug::json_to_xout_value(dep);
                        }
                        notes.push_back(
                            (label.empty() ? ("time " + t) : (label + " at " + t)) +
                            " missing_dependencies=" + deps);
                    }
                    if (cell.contains("xbit_hints") && !cell["xbit_hints"].is_null()) {
                        xbit_hint_rows.push_back({
                            label,
                            t,
                            xdebug::json_to_xout_value(cell["xbit_hints"]),
                        });
                    }
                }
            }
            if (!sample_had_cell_clamp && sample.value("clamped", false)) {
                notes.push_back("time " + t + " clamped to waveform boundary");
            }
            if (sample.contains("clock_context") && sample["clock_context"].is_object()) {
                const Json& cc = sample["clock_context"];
                if (cc.value("sample_point_ignored_for_negedge", false)) {
                    notes.push_back("time " + t + ": sample_point ignored for negedge");
                }
                if (sample_has_miss || !cc.value("requested_target_edge_hit", true)) {
                    std::string ctx_summary;
                    for (auto it = cc.begin(); it != cc.end(); ++it) {
                        if (!xdebug::is_xout_scalar_json(it.value())) continue;
                        if (!ctx_summary.empty()) ctx_summary += " ";
                        ctx_summary += it.key() + "=" + xdebug::json_to_xout_value(it.value());
                    }
                    if (!ctx_summary.empty()) {
                        notes.push_back("time " + t + " clock_context: " + ctx_summary);
                    }
                }
            }
        }
        if (!xbit_hint_rows.empty()) {
            out.emit_section("xbit_hints");
            out.emit_table({"name", "time", "hints"}, xbit_hint_rows);
        }
        if (!notes.empty()) {
            out.emit_section("notes");
            for (const auto& note : notes) out.emit_row({note});
        }
        const Json* warnings_ptr = nullptr;
        if (response.contains("warnings") && response["warnings"].is_array() &&
            !response["warnings"].empty()) {
            warnings_ptr = &response["warnings"];
        } else if (data.is_object() && data.contains("warnings") &&
                   data["warnings"].is_array() && !data["warnings"].empty()) {
            warnings_ptr = &data["warnings"];
        }
        if (warnings_ptr != nullptr) {
            out.emit_section("warnings");
            std::vector<std::vector<std::string>> wrows;
            for (const auto& w : *warnings_ptr) {
                if (w.is_object()) {
                    wrows.push_back({w.value("code", std::string("warning")),
                                     w.value("message", w.dump())});
                } else {
                    wrows.push_back({"warning", xdebug::json_to_xout_value(w)});
                }
            }
            out.emit_table({"code", "message"}, wrows);
        }
        return out.str();
    }
};

} // namespace

std::unique_ptr<EngineActionHandler> make_value_at_handler() {
    return std::unique_ptr<EngineActionHandler>(
        new ValueAtHandler);
}

} // namespace xdebug_design
