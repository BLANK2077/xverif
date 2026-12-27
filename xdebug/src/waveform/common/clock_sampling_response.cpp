#include "clock_sampling_response.h"

#include "core/npi/time_contract.h"

namespace xdebug_waveform {
namespace {

constexpr const char* kNegedgeSamplePointIgnoredReason =
    "negedge keeps the established current-value sampling semantics";

void append_sampling_fields(
    const ClockSampleSpec& spec,
    ClockSamplingJson& output) {
    output["edge"] = clock_edge_kind_text(spec.edge);
    if (spec.edge != ClockEdgeKind::Negedge) {
        output["sample_point"] = clock_sample_point_text(spec.sample_point);
        return;
    }
    if (spec.has_sample_point) {
        output["sample_point_ignored_for_negedge"] = true;
        output["requested_sample_point"] =
            clock_sample_point_text(spec.sample_point);
        output["sample_point_not_applied_reason"] =
            kNegedgeSamplePointIgnoredReason;
    }
}

} // namespace

ClockSamplingJson clock_sampling_contract_json(
    const ClockSampleSpec& spec) {
    ClockSamplingJson output = ClockSamplingJson::object();
    append_sampling_fields(spec, output);
    return output;
}

ClockSamplingJson clock_point_context_json(
    npiFsdbFileHandle fsdb,
    const ClockSampleSpec& spec,
    const ClockPointContext& context) {
    ClockSamplingJson output = {
        {"clock", spec.clock}
    };
    append_sampling_fields(spec, output);
    output["requested_time"] =
        xdebug_core::format_time(fsdb, context.requested_time);
    output["requested_any_edge_hit"] = context.clock_edge_hit;
    output["clock_edge_kind"] = context.has_clock_edge_kind
        ? ClockSamplingJson(clock_edge_kind_text(context.clock_edge_kind))
        : ClockSamplingJson(nullptr);
    output["requested_target_edge_hit"] = context.target_edge_hit;
    output["previous_sample_time"] = context.has_previous_sample_time
        ? ClockSamplingJson(
            xdebug_core::format_time(fsdb, context.previous_sample_time))
        : ClockSamplingJson(nullptr);
    output["next_sample_time"] = context.has_next_sample_time
        ? ClockSamplingJson(
            xdebug_core::format_time(fsdb, context.next_sample_time))
        : ClockSamplingJson(nullptr);
    output["bracket_complete"] = context.bracket_complete;
    if (spec.has_edge_semantics) {
        output["edge_semantics"] =
            edge_semantics_text(spec.edge_semantics);
    }
    return output;
}

} // namespace xdebug_waveform
