#include "clock_sampling.h"

#include "core/session/request_deadline.h"

#include "core/npi/time_contract.h"
#include "waveform/io/fsdb_scan_utils.h"
#include "waveform/io/value_reader.h"

#include "npi_L1.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <set>

namespace xdebug_waveform {
namespace {

std::string trim_copy(const std::string& text) {
    size_t begin = 0;
    while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
    size_t end = text.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return text.substr(begin, end - begin);
}

std::string lower_copy(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

} // namespace

const char* clock_edge_kind_text(ClockEdgeKind edge) {
    switch (edge) {
    case ClockEdgeKind::Posedge: return "posedge";
    case ClockEdgeKind::Negedge: return "negedge";
    case ClockEdgeKind::Dual: return "dual";
    }
    return "negedge";
}

const char* clock_sample_point_text(ClockSamplePointKind point) {
    switch (point) {
    case ClockSamplePointKind::Before: return "before";
    case ClockSamplePointKind::After: return "after";
    }
    return "before";
}

bool parse_clock_edge_kind(const std::string& text, ClockEdgeKind& edge, std::string& error) {
    std::string value = lower_copy(trim_copy(text));
    if (value.empty() || value == "negedge") {
        edge = ClockEdgeKind::Negedge;
        return true;
    }
    if (value == "posedge") {
        edge = ClockEdgeKind::Posedge;
        return true;
    }
    if (value == "dual") {
        edge = ClockEdgeKind::Dual;
        return true;
    }
    error = "invalid edge: " + text + "; expected posedge, negedge, or dual";
    return false;
}

bool parse_clock_sample_point_kind(const std::string& text,
                                   ClockSamplePointKind& point,
                                   std::string& error) {
    std::string value = lower_copy(trim_copy(text));
    if (value.empty() || value == "before") {
        point = ClockSamplePointKind::Before;
        return true;
    }
    if (value == "after") {
        point = ClockSamplePointKind::After;
        return true;
    }
    error = "invalid sample_point: " + text + "; expected before or after";
    return false;
}

bool clock_edge_transition_matches(ClockEdgeKind requested,
                                   bool old_one,
                                   bool new_one,
                                   ClockEdgeKind* actual) {
    if (!old_one && new_one) {
        if (actual) *actual = ClockEdgeKind::Posedge;
        return requested == ClockEdgeKind::Posedge || requested == ClockEdgeKind::Dual;
    }
    if (old_one && !new_one) {
        if (actual) *actual = ClockEdgeKind::Negedge;
        return requested == ClockEdgeKind::Negedge || requested == ClockEdgeKind::Dual;
    }
    return false;
}

bool normalize_clock_sample_spec(npiFsdbFileHandle fsdb,
                                 ClockSampleSpec& spec,
                                 std::string& error) {
    (void)fsdb;
    // Negedge keeps its established current-value semantics.  A supplied
    // sample_point is accepted for uniform public requests but is not applied.
    return true;
}

bool find_first_clock_sample(npiFsdbFileHandle fsdb,
                             const ClockSampleSpec& spec,
                             npiFsdbTime begin,
                             npiFsdbTime end,
                             ClockSamplePoint& point,
                             std::string& error) {
    ClockSampleTimeResolver resolver(fsdb, spec);
    if (!resolver.find_next_sample(begin, point, error)) return false;
    if (point.sample_time > end) {
        error = "no requested clock edge found in FSDB range";
        return false;
    }
    return true;
}

bool resolve_clock_sample_signals(npiFsdbFileHandle fsdb,
                                  const std::vector<std::string>& aliases,
                                  const std::vector<std::string>& paths,
                                  std::vector<ClockSampleSignal>& signals,
                                  std::string& error) {
    signals.clear();
    if (aliases.size() != paths.size()) {
        error = "clock sample aliases and paths size mismatch";
        return false;
    }
    for (size_t i = 0; i < paths.size(); ++i) {
        npiFsdbSigHandle handle = npi_fsdb_sig_by_name(fsdb, paths[i].c_str(), nullptr);
        if (!handle) {
            error = "Signal not found: " + paths[i];
            return false;
        }
        ClockSampleSignal signal;
        signal.alias = aliases[i];
        signal.path = paths[i];
        signal.handle = handle;
        signals.push_back(signal);
    }
    return true;
}

std::map<std::string, std::string> clock_sample_value_map(
    const std::vector<ClockSampleSignal>& signals,
    const std::vector<std::string>& values) {
    std::map<std::string, std::string> out;
    const size_t count = std::min(signals.size(), values.size());
    for (size_t i = 0; i < count; ++i) out[signals[i].alias] = values[i];
    return out;
}

namespace {

bool read_signal_cell(npiFsdbFileHandle fsdb, npiFsdbSigHandle handle,
                      const std::string& path, npiFsdbTime time,
                      ReadMode mode, char prefix, ClockPointCell& cell) {
    if (!handle) handle = npi_fsdb_sig_by_name(fsdb, path.c_str(), nullptr);
    if (!handle) {
        cell.status = "signal_not_found";
        cell.raw_value.clear();
        return false;
    }
    SignalValueReader reader(fsdb, npiFsdbBinStrVal);
    ReaderEntry entry;
    entry.key = path;
    entry.path = path;
    ReaderCell value_cell;
    std::string error;
    if (!reader.read_one(entry, time, mode, value_cell, error)) {
        cell.status = "missing_value";
        cell.raw_value.clear();
        return false;
    }
    if (value_cell.status != CellStatus::Ok) {
        cell.status = value_cell.status == CellStatus::SignalNotFound
                          ? "signal_not_found"
                          : "missing_value";
        cell.raw_value.clear();
        return false;
    }
    cell.status = "ok";
    cell.raw_value = value_with_prefix(value_cell.raw, prefix);
    cell.value_time = mode == ReadMode::Before ? value_cell.value_time : time;
    cell.has_value_time = mode == ReadMode::Before;
    return true;
}

} // namespace

bool ClockValueReader::read_current(npiFsdbFileHandle fsdb,
                                    npiFsdbSigHandle handle,
                                    const std::string& path,
                                    npiFsdbTime time,
                                    npiFsdbValType format,
                                    char prefix,
                                    ClockPointCell& cell) {
    (void)format;
    return read_signal_cell(fsdb, handle, path, time, ReadMode::Current,
                            prefix, cell);
}

bool ClockValueReader::read_before(npiFsdbFileHandle fsdb,
                                   npiFsdbSigHandle handle,
                                   const std::string& path,
                                   npiFsdbTime time,
                                   npiFsdbValType format,
                                   char prefix,
                                   ClockPointCell& cell) {
    (void)format;
    return read_signal_cell(fsdb, handle, path, time, ReadMode::Before, prefix,
                            cell);
}

ClockSampleScanner::ClockSampleScanner(npiFsdbFileHandle fsdb, const ClockSampleSpec& spec)
    : fsdb_(fsdb), spec_(spec) {}

bool ClockSampleScanner::scan(const std::vector<ClockSampleSignal>& signals,
                              npiFsdbTime begin,
                              npiFsdbTime end,
                              npiFsdbValType format,
                              char prefix,
                              int max_samples,
                              const std::function<bool(const ClockSample&)>& callback,
                              std::string& error,
                              int& sample_count,
                              bool& truncated) const {
    xdebug_core::request_deadline_checkpoint();
    sample_count = 0;
    truncated = false;
    ClockSampleSpec spec = spec_;
    if (!normalize_clock_sample_spec(fsdb_, spec, error)) return false;

    SignalValueReader reader(fsdb_, format);
    if (!reader.handles().get(spec.clock).handle) {
        error = "Clock signal not found: " + spec.clock;
        return false;
    }

    std::vector<ReaderEntry> entries;
    std::map<std::string, std::size_t> entry_by_path;
    auto entry_for = [&](const std::string& path) {
        auto it = entry_by_path.find(path);
        if (it != entry_by_path.end()) return it->second;
        ReaderEntry entry;
        entry.key = path;
        entry.path = path;
        const std::size_t index = entries.size();
        entries.push_back(entry);
        entry_by_path[path] = index;
        return index;
    };
    const std::size_t clock_index = entry_for(spec.clock);
    std::vector<std::size_t> value_indices;
    value_indices.reserve(signals.size());
    for (const auto& signal : signals) {
        value_indices.push_back(entry_for(signal.path));
    }

    std::vector<ReaderCell> initial;
    const npiFsdbTime init_time = begin > 0 ? begin - 1 : begin;
    if (!reader.read_initial_values(entries, init_time, format, initial,
                                    error)) {
        error = "Failed to read initial sampled values";
        return false;
    }

    const bool sample_before_edge =
        spec.edge != ClockEdgeKind::Negedge &&
        spec.sample_point == ClockSamplePointKind::Before;
    const WaveEdge requested =
        spec.edge == ClockEdgeKind::Dual
            ? WaveEdge::Dual
            : (spec.edge == ClockEdgeKind::Posedge ? WaveEdge::Posedge
                                                   : WaveEdge::Negedge);

    std::vector<std::vector<std::size_t>> value_positions(entries.size());
    for (std::size_t pos = 0; pos < value_indices.size(); ++pos) {
        value_positions[value_indices[pos]].push_back(pos);
    }
    std::string previous_clock_raw = initial[clock_index].raw;
    ClockSample reusable_sample;
    reusable_sample.values.resize(value_indices.size());
    for (std::size_t pos = 0; pos < value_indices.size(); ++pos) {
        const ReaderCell& cell = initial[value_indices[pos]];
        if (cell.status == CellStatus::Ok) {
            reusable_sample.values[pos] =
                prefix == '\0' ? cell.raw : value_with_prefix(cell.raw, prefix);
        }
    }
    bool values_dirty = true;
    auto apply_changed_values = [&](const std::vector<ReaderCell>& values,
                                    const std::vector<std::size_t>& changed) {
        for (std::size_t index : changed) {
            if (index >= value_positions.size()) continue;
            const auto& positions = value_positions[index];
            if (positions.empty()) continue;
            const ReaderCell& cell = values[index];
            if (cell.status == CellStatus::Ok) {
                if (prefix == '\0') {
                    for (std::size_t pos : positions) {
                        if (reusable_sample.values[pos] != cell.raw) {
                            reusable_sample.values[pos] = cell.raw;
                            values_dirty = true;
                        }
                    }
                } else {
                    const std::string formatted =
                        value_with_prefix(cell.raw, prefix);
                    for (std::size_t pos : positions) {
                        if (reusable_sample.values[pos] != formatted) {
                            reusable_sample.values[pos] = formatted;
                            values_dirty = true;
                        }
                    }
                }
            } else {
                for (std::size_t pos : positions) {
                    if (!reusable_sample.values[pos].empty()) {
                        reusable_sample.values[pos].clear();
                        values_dirty = true;
                    }
                }
            }
        }
    };

    const bool ok = reader.scan_changes(
        entries, begin, end, format,
        [&](npiFsdbTime time, const std::vector<ReaderCell>& values,
            const std::vector<std::size_t>& changed) -> bool {
            if (!sample_before_edge) {
                apply_changed_values(values, changed);
            }
            const ReaderCell& current = values[clock_index];
            if (current.status != CellStatus::Ok) {
                if (sample_before_edge) apply_changed_values(values, changed);
                return true;
            }
            WaveEdge actual_kind = WaveEdge::Posedge;
            if (edge_transition_matches(previous_clock_raw, current.raw,
                                        requested, EdgeSemantics::Strict,
                                        &actual_kind)) {
                if (max_samples >= 0 && sample_count >= max_samples) {
                    truncated = true;
                    return false;
                }
                ++sample_count;
                reusable_sample.time = time;
                reusable_sample.edge_kind = actual_kind == WaveEdge::Posedge
                                                ? ClockEdgeKind::Posedge
                                                : ClockEdgeKind::Negedge;
                reusable_sample.values_changed = values_dirty;
                values_dirty = false;
                if (!callback(reusable_sample)) return false;
            }
            if (sample_before_edge) {
                apply_changed_values(values, changed);
            }
            if (std::find(changed.begin(), changed.end(), clock_index) != changed.end()) {
                previous_clock_raw = current.raw;
            }
            return true;
        },
        error, &initial);
    return ok;
}

ClockExpressionSampleScanner::ClockExpressionSampleScanner(
    npiFsdbFileHandle fsdb,
    ClockEdgeKind edge,
    ClockSamplePointKind sample_point)
    : fsdb_(fsdb), edge_(edge), sample_point_(sample_point) {}

bool ClockExpressionSampleScanner::scan(
    const std::vector<ClockSampleSignal>& clock_signals,
    const std::vector<ClockSampleSignal>& sample_signals,
    npiFsdbTime begin,
    npiFsdbTime end,
    npiFsdbValType format,
    char prefix,
    int max_samples,
    const std::function<bool(const std::map<std::string, std::string>&,
                             bool& known,
                             bool& one,
                             std::string& error)>& clock_eval,
    const std::function<bool(const ClockSample&)>& callback,
    std::string& error,
    int& sample_count,
    bool& truncated) const {
    xdebug_core::request_deadline_checkpoint();
    sample_count = 0;
    truncated = false;
    if (clock_signals.empty()) {
        error = "clock expression has no signal dependency";
        return false;
    }

    SignalValueReader reader(fsdb_, format);
    std::vector<ReaderEntry> entries;
    std::map<std::string, std::size_t> entry_by_path;
    auto entry_for = [&](const std::string& path) {
        auto it = entry_by_path.find(path);
        if (it != entry_by_path.end()) return it->second;
        ReaderEntry entry;
        entry.key = path;
        entry.path = path;
        const std::size_t index = entries.size();
        entries.push_back(entry);
        entry_by_path[path] = index;
        return index;
    };
    std::vector<std::pair<std::string, std::size_t>> clock_aliases;
    for (const auto& signal : clock_signals) {
        clock_aliases.emplace_back(signal.alias, entry_for(signal.path));
    }
    std::vector<std::pair<std::string, std::size_t>> sample_aliases;
    sample_aliases.reserve(sample_signals.size());
    for (const auto& signal : sample_signals) {
        sample_aliases.emplace_back(signal.alias, entry_for(signal.path));
    }

    std::vector<ReaderCell> initial;
    const npiFsdbTime init_time = begin > 0 ? begin - 1 : begin;
    if (!reader.read_initial_values(entries, init_time, format, initial,
                                    error)) {
        error = "Failed to read initial expression clock values";
        return false;
    }

    const bool sample_before_edge =
        edge_ != ClockEdgeKind::Negedge &&
        sample_point_ == ClockSamplePointKind::Before;

    auto build_values = [&](const std::vector<ReaderCell>& cells,
                            std::map<std::string, std::string>& aliases,
                            std::map<std::string, std::string>& clocks) {
        aliases.clear();
        clocks.clear();
        for (const auto& item : sample_aliases) {
            const ReaderCell& cell = cells[item.second];
            aliases[item.first] = cell.status == CellStatus::Ok
                                      ? value_with_prefix(cell.raw, prefix)
                                      : std::string();
        }
        for (const auto& item : clock_aliases) {
            const ReaderCell& cell = cells[item.second];
            clocks[item.first] = cell.status == CellStatus::Ok
                                     ? value_with_prefix(cell.raw, prefix)
                                     : std::string();
        }
    };

    std::map<std::string, std::string> previous_aliases;
    std::map<std::string, std::string> previous_clocks;
    build_values(initial, previous_aliases, previous_clocks);
    bool previous_known = false;
    bool previous_one = false;
    if (!clock_eval(previous_clocks, previous_known, previous_one, error)) {
        return false;
    }

    bool eval_failed = false;
    const bool ok = reader.scan_changes(
        entries, begin, end, format,
        [&](npiFsdbTime time, const std::vector<ReaderCell>& values,
            const std::vector<std::size_t>& changed) -> bool {
            std::map<std::string, std::string> current_aliases;
            std::map<std::string, std::string> current_clocks;
            build_values(values, current_aliases, current_clocks);

            bool current_known = false;
            bool current_one = false;
            if (!clock_eval(current_clocks, current_known, current_one,
                            error)) {
                eval_failed = true;
                return false;
            }
            bool matched = false;
            ClockEdgeKind actual_kind = ClockEdgeKind::Negedge;
            if (previous_known && current_known) {
                matched = clock_edge_transition_matches(
                    edge_, previous_one, current_one, &actual_kind);
            }
            if (matched) {
                if (max_samples >= 0 && sample_count >= max_samples) {
                    truncated = true;
                    return false;
                }
                ++sample_count;
                ClockSample sample;
                sample.time = time;
                sample.edge_kind = actual_kind;
                const auto& source =
                    sample_before_edge ? previous_aliases : current_aliases;
                sample.values.reserve(sample_signals.size());
                for (const auto& signal : sample_signals) {
                    auto it = source.find(signal.alias);
                    sample.values.push_back(
                        it == source.end() ? std::string() : it->second);
                }
                if (!callback(sample)) return false;
            }
            for (std::size_t index : changed) {
                const std::string value =
                    values[index].status == CellStatus::Ok
                        ? value_with_prefix(values[index].raw, prefix)
                        : std::string();
                for (const auto& item : sample_aliases) {
                    if (item.second == index) previous_aliases[item.first] = value;
                }
                for (const auto& item : clock_aliases) {
                    if (item.second == index) previous_clocks[item.first] = value;
                }
            }
            previous_known = current_known;
            previous_one = current_one;
            return true;
        },
        error, &initial);
    if (!ok && !eval_failed) return false;
    return !eval_failed && error.empty();
}

ClockPointSampler::ClockPointSampler(npiFsdbFileHandle fsdb, const ClockSampleSpec& spec)
    : fsdb_(fsdb), spec_(spec) {}

ClockPointSampler::ClockPointSampler(npiFsdbFileHandle fsdb,
                                     const ClockSampleSpec& spec,
                                     SignalValueReader* reader)
    : fsdb_(fsdb), spec_(spec), reader_(reader) {}

bool ClockPointSampler::sample(npiFsdbTime requested_time,
                               const std::vector<ClockPointSignal>& signals,
                               npiFsdbValType format,
                               char prefix,
                               ClockPointResult& result,
                               std::string& error,
                               bool sample_brackets) const {
    result = ClockPointResult();
    result.signals = signals;
    ClockSampleTimeResolver resolver(fsdb_, spec_, reader_);
    if (!resolver.valid(error)) return false;

    ClockEdgeKind actual_edge = ClockEdgeKind::Negedge;
    bool clock_edge_hit = resolver.is_clock_edge_at(requested_time, &actual_edge);
    ClockEdgeKind target_edge = ClockEdgeKind::Negedge;
    bool target_edge_hit = resolver.is_target_edge_at(requested_time, &target_edge);
    ClockSamplePoint prev_point;
    ClockSamplePoint next_point;
    std::string resolver_error;
    bool have_prev = resolver.find_previous_sample(requested_time, prev_point, resolver_error);
    bool have_next = resolver.find_next_sample(requested_time + 1, next_point, resolver_error);
    bool edge_sample_before =
        spec_.edge != ClockEdgeKind::Negedge &&
        spec_.sample_point == ClockSamplePointKind::Before;

    result.context.requested_time = requested_time;
    result.context.clock_edge_hit = clock_edge_hit;
    result.context.clock_edge_kind = actual_edge;
    result.context.has_clock_edge_kind = clock_edge_hit;
    result.context.target_edge_hit = target_edge_hit;
    result.context.previous_sample_time = prev_point.sample_time;
    result.context.has_previous_sample_time = have_prev;
    result.context.next_sample_time = next_point.sample_time;
    result.context.has_next_sample_time = have_next;
    result.context.bracket_complete = have_prev && have_next;

    auto read_cell = [&](const ClockPointSignal& signal, npiFsdbTime time,
                         bool before, ClockPointCell& cell) {
        if (!reader_) {
            if (before) {
                ClockValueReader::read_before(fsdb_, signal.handle, signal.path,
                                              time, format, prefix, cell);
            } else {
                ClockValueReader::read_current(fsdb_, signal.handle, signal.path,
                                               time, format, prefix, cell);
            }
            return;
        }
        ReaderEntry entry;
        entry.key = signal.label;
        entry.path = signal.path;
        entry.offset = signal.offset;
        ReaderCell value;
        std::string error;
        if (!reader_->read_one(
                entry, time,
                before ? ReadMode::Before : ReadMode::Current, value, error)) {
            cell.status = "missing_value";
            cell.raw_value.clear();
            return;
        }
        if (value.status != CellStatus::Ok) {
            cell.status = value.status == CellStatus::SignalNotFound
                              ? "signal_not_found"
                              : "missing_value";
            cell.raw_value.clear();
            return;
        }
        cell.status = "ok";
        cell.raw_value = value_with_prefix(value.raw, prefix);
        cell.value_time = before ? value.value_time : time;
        cell.has_value_time = before;
        cell.origin_time = value.origin_time;
        cell.has_origin_time = !offset_is_identity(signal.offset);
        cell.clamped = value.clamped;
    };

    for (const auto& signal : signals) {
        ClockPointRow row;
        row.label = signal.label.empty() ? signal.path : signal.label;
        row.path = signal.path;
        if (sample_brackets) {
            if (have_prev) {
                read_cell(signal, prev_point.sample_time, edge_sample_before,
                          row.before);
            } else {
                row.before.status = "missing_edge";
            }
        } else {
            row.before.status = have_prev ? "missing_value" : "missing_edge";
        }

        bool middle_before = target_edge_hit && edge_sample_before;
        read_cell(signal, requested_time, middle_before, row.middle);

        if (sample_brackets) {
            if (have_next) {
                read_cell(signal, next_point.sample_time, edge_sample_before,
                          row.after);
            } else {
                row.after.status = "missing_edge";
            }
        } else {
            row.after.status = have_next ? "missing_value" : "missing_edge";
        }
        result.rows.push_back(row);
    }
    return true;
}

ClockSampleTimeResolver::ClockSampleTimeResolver(npiFsdbFileHandle fsdb, const ClockSampleSpec& spec)
    : ClockSampleTimeResolver(fsdb, spec, nullptr) {}

ClockSampleTimeResolver::ClockSampleTimeResolver(npiFsdbFileHandle fsdb,
                                                 const ClockSampleSpec& spec,
                                                 SignalValueReader* reader)
    : fsdb_(fsdb), spec_(spec), reader_(reader) {
    if (fsdb_ && !spec_.clock.empty()) {
        clock_handle_ = npi_fsdb_sig_by_name(fsdb_, spec_.clock.c_str(), nullptr);
    }
    if (!reader_) {
        owned_reader_.reset(new SignalValueReader(fsdb_, npiFsdbBinStrVal));
        reader_ = owned_reader_.get();
    }
}

bool ClockSampleTimeResolver::valid(std::string& error) const {
    if (!fsdb_) {
        error = "FSDB handle is not available";
        return false;
    }
    if (spec_.clock.empty()) {
        error = "clock is required";
        return false;
    }
    if (!clock_handle_) {
        error = "Clock signal not found: " + spec_.clock;
        return false;
    }
    return true;
}

bool ClockSampleTimeResolver::is_clock_edge_at(npiFsdbTime time, ClockEdgeKind* edge_kind) const {
    if (!clock_handle_) return false;
    std::string error;
    EdgeIndexSource* pos = edge_source(ClockEdgeKind::Posedge, error);
    EdgeIndexSource* neg = edge_source(ClockEdgeKind::Negedge, error);
    if (!pos || !neg) return false;
    bool pos_edge = false;
    bool neg_edge = false;
    if (!pos->is_edge(time, pos_edge, error)) return false;
    if (!neg->is_edge(time, neg_edge, error)) return false;
    if (pos_edge) {
        if (edge_kind) *edge_kind = ClockEdgeKind::Posedge;
        return true;
    }
    if (neg_edge) {
        if (edge_kind) *edge_kind = ClockEdgeKind::Negedge;
        return true;
    }
    return false;
}

bool ClockSampleTimeResolver::is_target_edge_at(npiFsdbTime time, ClockEdgeKind* edge_kind) const {
    ClockEdgeKind actual = ClockEdgeKind::Negedge;
    bool have_edge = is_clock_edge_at(time, &actual);
    bool matched = have_edge &&
        (spec_.edge == ClockEdgeKind::Dual || spec_.edge == actual);
    if (matched && edge_kind) *edge_kind = actual;
    return matched;
}

EdgeIndexSource* ClockSampleTimeResolver::edge_source(ClockEdgeKind edge,
                                                     std::string& error) const {
    if (!reader_) {
        error = "clock edge index is not available";
        return nullptr;
    }
    EdgeCursorView* view = nullptr;
    if (!reader_->edge_view(spec_.clock,
                            edge == ClockEdgeKind::Posedge ? WaveEdge::Posedge
                                                           : WaveEdge::Negedge,
                            spec_.edge_semantics, view, error)) {
        return nullptr;
    }
    return view ? view->single() : nullptr;
}

bool ClockSampleTimeResolver::previous_single_edge_sample(ClockEdgeKind edge,
                                                          npiFsdbTime anchor_time,
                                                          ClockSamplePoint& point,
                                                          std::string& error) const {
    EdgeIndexSource* source = edge_source(edge, error);
    if (!source) return false;
    bool found = false;
    npiFsdbTime time = 0;
    if (!source->previous(anchor_time, time, found, error)) return false;
    if (!found) return false;
    point.edge_time = time;
    point.sample_time = time;
    point.edge_kind = edge;
    return true;
}

bool ClockSampleTimeResolver::next_single_edge_sample(ClockEdgeKind edge,
                                                       npiFsdbTime anchor_time,
                                                       ClockSamplePoint& point,
                                                       std::string& error) const {
    EdgeIndexSource* source = edge_source(edge, error);
    if (!source) return false;
    bool found = false;
    npiFsdbTime time = 0;
    if (!source->next(anchor_time, time, found, error)) return false;
    if (!found) return false;
    point.edge_time = time;
    point.sample_time = time;
    point.edge_kind = edge;
    return true;
}

bool ClockSampleTimeResolver::find_next_sample(npiFsdbTime anchor_time,
                                                ClockSamplePoint& point,
                                                std::string& error) const {
    if (!valid(error)) return false;
    if (spec_.edge != ClockEdgeKind::Dual) {
        return next_single_edge_sample(spec_.edge, anchor_time, point, error);
    }
    ClockSamplePoint pos;
    ClockSamplePoint neg;
    std::string pos_error;
    std::string neg_error;
    bool have_pos = next_single_edge_sample(ClockEdgeKind::Posedge, anchor_time, pos, pos_error);
    bool have_neg = next_single_edge_sample(ClockEdgeKind::Negedge, anchor_time, neg, neg_error);
    if (!have_pos && !have_neg) {
        error = pos_error.empty() ? neg_error : pos_error;
        return false;
    }
    if (!have_neg || (have_pos && pos.sample_time <= neg.sample_time)) point = pos;
    else point = neg;
    return true;
}

bool ClockSampleTimeResolver::find_previous_sample(npiFsdbTime anchor_time,
                                                   ClockSamplePoint& point,
                                                   std::string& error) const {
    if (!valid(error)) return false;
    if (spec_.edge != ClockEdgeKind::Dual) {
        return previous_single_edge_sample(spec_.edge, anchor_time, point, error);
    }
    ClockSamplePoint pos;
    ClockSamplePoint neg;
    std::string pos_error;
    std::string neg_error;
    bool have_pos = previous_single_edge_sample(ClockEdgeKind::Posedge, anchor_time, pos, pos_error);
    bool have_neg = previous_single_edge_sample(ClockEdgeKind::Negedge, anchor_time, neg, neg_error);
    if (!have_pos && !have_neg) {
        error = pos_error.empty() ? neg_error : pos_error;
        return false;
    }
    if (!have_neg || (have_pos && pos.sample_time >= neg.sample_time)) point = pos;
    else point = neg;
    return true;
}

bool ClockSampleTimeResolver::for_each_sample_time(
    npiFsdbTime begin,
    npiFsdbTime end,
    const std::function<bool(const ClockSamplePoint&)>& callback,
    std::string& error) const {
    if (!valid(error)) return false;
    npiFsdbTime anchor = begin;
    while (true) {
        xdebug_core::request_deadline_checkpoint();
        ClockSamplePoint point;
        if (!find_next_sample(anchor, point, error)) return true;
        if (point.sample_time > end) return true;
        if (!callback(point)) return false;
        if (point.edge_time == std::numeric_limits<npiFsdbTime>::max() ||
            point.sample_time == std::numeric_limits<npiFsdbTime>::max()) {
            return true;
        }
        npiFsdbTime next_edge_anchor = point.edge_time + 1;
        npiFsdbTime next_sample_anchor = point.sample_time + 1;
        anchor = std::max(next_edge_anchor, next_sample_anchor);
    }
}

} // namespace xdebug_waveform
