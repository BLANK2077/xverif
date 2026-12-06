#include "clock_sample_parse.h"

namespace xdebug_waveform {
namespace {

bool legacy_field_name(const std::string& key) {
    return key == "clk" || key == "sampling" || key == "clock_edge" ||
           key == "posedge" || key == "sample_offset";
}

std::string owner_prefix(const ClockSampleParseOptions& options) {
    return options.owner.empty() ? std::string() : options.owner + ": ";
}

} // namespace

bool parse_clock_sample_fields(const ClockSampleJson& object,
                               const ClockSampleParseOptions& options,
                               ClockSampleSpec& spec,
                               std::string& failed_field,
                               std::string& error) {
    failed_field.clear();
    spec = ClockSampleSpec();
    if (!object.is_object()) {
        error = owner_prefix(options) + "clock sampling fields must be an object";
        return false;
    }

    for (auto it = object.begin(); it != object.end(); ++it) {
        if (!legacy_field_name(it.key())) continue;
        failed_field = it.key();
        error = owner_prefix(options) + "uses legacy clock sampling field: " +
                it.key() + "; use clock, edge, and sample_point";
        return false;
    }

    if (object.contains("clock")) {
        if (!object["clock"].is_string() ||
            object["clock"].get<std::string>().empty()) {
            failed_field = "clock";
            error = owner_prefix(options) +
                    "requires a non-empty clock string";
            return false;
        }
        spec.clock = object["clock"].get<std::string>();
    } else if (options.require_clock) {
        failed_field = "clock";
        error = owner_prefix(options) + "requires a non-empty clock string";
        return false;
    }

    std::string edge_text = "negedge";
    if (object.contains("edge")) {
        if (!object["edge"].is_string() ||
            object["edge"].get<std::string>().empty()) {
            failed_field = "edge";
            error = owner_prefix(options) +
                    "edge must be a non-empty string when present";
            return false;
        }
        edge_text = object["edge"].get<std::string>();
    }
    std::string edge_error;
    if (!parse_clock_edge_kind(edge_text, spec.edge, edge_error)) {
        failed_field = "edge";
        error = owner_prefix(options) + edge_error;
        return false;
    }

    if (object.contains("sample_point")) {
        if (!object["sample_point"].is_string()) {
            failed_field = "sample_point";
            error = owner_prefix(options) +
                    "sample_point must be before or after";
            return false;
        }
        spec.has_sample_point = true;
        std::string point_error;
        if (!parse_clock_sample_point_kind(
                object["sample_point"].get<std::string>(),
                spec.sample_point, point_error)) {
            failed_field = "sample_point";
            error = owner_prefix(options) + point_error;
            return false;
        }
    }
    if (options.reject_sample_point_for_negedge &&
        spec.edge == ClockEdgeKind::Negedge && spec.has_sample_point) {
        failed_field = "sample_point";
        error = owner_prefix(options) +
                "sample_point is only valid with edge:posedge or edge:dual";
        return false;
    }

    if (object.contains("edge_semantics")) {
        if (!options.allow_edge_semantics) {
            failed_field = "edge_semantics";
            error = owner_prefix(options) +
                    "edge_semantics is only supported by point-query actions";
            return false;
        }
        if (!object["edge_semantics"].is_string()) {
            failed_field = "edge_semantics";
            error = owner_prefix(options) +
                    "edge_semantics must be strict or level1";
            return false;
        }
        spec.has_edge_semantics = true;
        std::string semantics_error;
        if (!parse_edge_semantics(
                object["edge_semantics"].get<std::string>(),
                spec.edge_semantics, semantics_error)) {
            failed_field = "edge_semantics";
            error = owner_prefix(options) + semantics_error;
            return false;
        }
    }
    return true;
}

} // namespace xdebug_waveform
