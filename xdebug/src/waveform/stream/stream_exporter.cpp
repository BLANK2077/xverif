#include "stream_exporter.h"
#include "waveform/common/atomic_artifact_publisher.h"

#include <algorithm>
#include <vector>

namespace xdebug_waveform {

std::string format_time(npiFsdbTime t);

namespace {

char sep_for(const std::string& format) {
    return format == "csv" ? ',' : '\t';
}

std::string cell(const StreamValue& value) {
    return stream_value_hex(value);
}

std::size_t export_row_count(const StreamAnalysis& analysis,
                             const std::string& kind) {
    if (kind == "packet") return analysis.packets.size();
    if (kind == "packet_beats") {
        std::size_t total = 0;
        for (const auto& packet : analysis.packets) total += packet.beats.size();
        return total;
    }
    return analysis.transfers.size();
}

void write_table(std::ostream& out,
                 const std::string& format,
                 const StreamConfig& config,
                 const StreamAnalysis& analysis,
                 const std::string& kind,
                 const std::string& section,
                 const std::vector<std::string>& headers,
                 const std::vector<std::vector<std::string>>& rows) {
    if (format == "xout") {
        out << "@xdebug.stream.export.v1\n\n";
        out << "summary:\n";
        out << "  stream    : " << config.name << "\n";
        out << "  kind      : " << kind << "\n";
        out << "  clock     : " << config.clock_sample.clock << "\n";
        out << "  edge      : " << clock_edge_kind_text(config.clock_sample.edge) << "\n";
        out << "  row_count : " << rows.size() << "\n";
        out << "  transfers : " << analysis.transfer_count << "\n";
        out << "\n" << section << ":\n";
        if (rows.empty()) {
            out << "  [empty]\n";
            return;
        }
        std::vector<std::size_t> widths(headers.size(), 0);
        for (std::size_t c = 0; c < headers.size(); ++c) {
            widths[c] = headers[c].size();
        }
        for (const auto& row : rows) {
            for (std::size_t c = 0; c < row.size() && c < widths.size(); ++c) {
                widths[c] = std::max(widths[c], row[c].size());
            }
        }
        auto emit_row = [&](const std::vector<std::string>& cols) {
            out << "  ";
            for (std::size_t c = 0; c < widths.size(); ++c) {
                const std::string val = c < cols.size() ? cols[c] : std::string();
                if (c > 0) out << "  ";
                out << val;
                if (c + 1 < widths.size() && val.size() < widths[c]) {
                    out << std::string(widths[c] - val.size(), ' ');
                }
            }
            out << "\n";
        };
        emit_row(headers);
        for (const auto& row : rows) emit_row(row);
        return;
    }
    const char sep = sep_for(format);
    for (std::size_t c = 0; c < headers.size(); ++c) {
        if (c > 0) out << sep;
        out << headers[c];
    }
    out << "\n";
    for (const auto& row : rows) {
        for (std::size_t c = 0; c < headers.size(); ++c) {
            if (c > 0) out << sep;
            if (c < row.size()) out << row[c];
        }
        out << "\n";
    }
}

Json stream_meta_json(const StreamConfig& config,
                      const StreamAnalysis& analysis,
                      const std::string& kind) {
    Json meta;
    meta["stream"] = config.name;
    meta["kind"] = kind;
    meta["sampling_mode"] = "clock_edge";
    meta["clock"] = config.clock_sample.clock;
    meta["edge"] = clock_edge_kind_text(config.clock_sample.edge);
    if (config.clock_sample.edge != ClockEdgeKind::Negedge)
        meta["sample_point"] = clock_sample_point_text(config.clock_sample.sample_point);
    meta["sample_time_semantics"] = "time is sample_time";
    meta["handshake"] = stream_handshake_text(config);
    meta["packet_enabled"] = stream_packet_enabled(config);
    meta["row_count"] = export_row_count(analysis, kind);
    meta["summary"] = stream_summary_json(config, analysis);
    meta["fields"] = Json::array();
    if (!config.data.empty()) meta["fields"].push_back(Json{{"name", "data"}, {"expr", config.data}});
    for (const auto& kv : config.beat_fields) {
        meta["fields"].push_back(Json{{"name", kv.first}, {"expr", kv.second}, {"scope", "beat"}});
    }
    for (const auto& kv : config.packet_stable_fields) {
        meta["fields"].push_back(Json{{"name", kv.first}, {"expr", kv.second}, {"scope", "packet_stable"}});
    }
    return meta;
}

bool publish_stream_files(const std::string& output_file,
                          const StreamConfig& config,
                          const StreamAnalysis& analysis,
                          const std::string& kind,
                          const AtomicArtifact::Writer& data_writer,
                          std::string& meta_file,
                          std::string& error) {
    meta_file = output_file + ".meta.json";
    std::vector<AtomicArtifact> artifacts;
    artifacts.emplace_back(output_file, data_writer);
    artifacts.emplace_back(meta_file, [&](std::ostream& out, std::string&) {
        out << stream_meta_json(config, analysis, kind).dump(2) << "\n";
        return true;
    });
    return publish_atomic_artifact_set(artifacts, error);
}

} // namespace

bool StreamExporter::export_transfer_file(const std::string& output_file,
                                          const std::string& format,
                                          const StreamConfig& config,
                                          const StreamAnalysis& analysis,
                                          std::string& meta_file,
                                          std::string& error) {
    return publish_stream_files(
        output_file, config, analysis, "transfer",
        [&](std::ostream& out, std::string&) {
            std::vector<std::string> headers = {
                "cycle", "time", "transfer", "stall",
                "vld", "rdy", "bp", "sop", "eop"
            };
            if (!config.channel_id.empty()) headers.push_back("channel_id");
            if (!config.data.empty()) headers.push_back("data");
            for (const auto& kv : config.beat_fields) headers.push_back(kv.first);
            for (const auto& kv : config.packet_stable_fields)
                headers.push_back("packet_stable_" + kv.first);

            std::vector<std::vector<std::string>> rows;
            rows.reserve(analysis.transfers.size());
            for (const auto& row : analysis.transfers) {
                std::vector<std::string> cols;
                cols.reserve(headers.size());
                cols.push_back(std::to_string(row.cycle));
                cols.push_back(format_time(row.time));
                cols.push_back(row.transfer ? "1" : "0");
                cols.push_back(row.stall ? "1" : "0");
                cols.push_back(row.vld ? "1" : "0");
                cols.push_back(row.rdy ? "1" : "0");
                cols.push_back(row.bp ? "1" : "0");
                cols.push_back(row.sop ? "1" : "0");
                cols.push_back(row.eop ? "1" : "0");
                if (!config.channel_id.empty()) cols.push_back(cell(row.channel));
                if (!config.data.empty()) {
                    auto it = row.fields.find("data");
                    cols.push_back(it == row.fields.end() ? "" : cell(it->second));
                }
                for (const auto& kv : config.beat_fields) {
                    auto it = row.fields.find(kv.first);
                    cols.push_back(it == row.fields.end() ? "" : cell(it->second));
                }
                for (const auto& kv : config.packet_stable_fields) {
                    auto it = row.packet_stable_fields.find(kv.first);
                    cols.push_back(it == row.packet_stable_fields.end() ? "" : cell(it->second));
                }
                rows.push_back(std::move(cols));
            }
            write_table(out, format, config, analysis, "transfer", "transfers",
                        headers, rows);
            return true;
        },
        meta_file, error);
}

bool StreamExporter::export_packet_file(const std::string& output_file,
                                        const std::string& format,
                                        const StreamConfig& config,
                                        const StreamAnalysis& analysis,
                                        std::string& meta_file,
                                        std::string& error) {
    return publish_stream_files(
        output_file, config, analysis, "packet",
        [&](std::ostream& out, std::string&) {
            std::vector<std::string> headers = {
                "packet_index", "channel_id", "start_time", "end_time",
                "start_cycle", "end_cycle", "beat_count", "partial",
                "packet_stable_mismatch_count"
            };
            for (const auto& kv : config.packet_stable_fields)
                headers.push_back("packet_stable_" + kv.first);
            for (const auto& kv : config.beat_fields) {
                headers.push_back("first_" + kv.first);
                headers.push_back("last_" + kv.first);
            }
            if (!config.data.empty()) {
                headers.push_back("first_data");
                headers.push_back("last_data");
            }

            std::vector<std::vector<std::string>> rows;
            rows.reserve(analysis.packets.size());
            for (const auto& packet : analysis.packets) {
                std::vector<std::string> cols;
                cols.reserve(headers.size());
                cols.push_back(std::to_string(packet.packet_index));
                cols.push_back(packet.channel.bits.empty() ? "" : cell(packet.channel));
                cols.push_back(format_time(packet.start_time));
                cols.push_back(format_time(packet.end_time));
                cols.push_back(std::to_string(packet.start_cycle));
                cols.push_back(std::to_string(packet.end_cycle));
                cols.push_back(std::to_string(packet.beat_count));
                cols.push_back((packet.partial_begin || packet.partial_end) ? "true" : "false");
                cols.push_back(std::to_string(packet.packet_stable_mismatches.size()));
                for (const auto& kv : config.packet_stable_fields) {
                    auto it = packet.packet_stable_fields.find(kv.first);
                    cols.push_back(it == packet.packet_stable_fields.end() ? "" : cell(it->second));
                }
                for (const auto& kv : config.beat_fields) {
                    auto f = packet.first_fields.find(kv.first);
                    auto l = packet.last_fields.find(kv.first);
                    cols.push_back(f == packet.first_fields.end() ? "" : cell(f->second));
                    cols.push_back(l == packet.last_fields.end() ? "" : cell(l->second));
                }
                if (!config.data.empty()) {
                    auto f = packet.first_fields.find("data");
                    auto l = packet.last_fields.find("data");
                    cols.push_back(f == packet.first_fields.end() ? "" : cell(f->second));
                    cols.push_back(l == packet.last_fields.end() ? "" : cell(l->second));
                }
                rows.push_back(std::move(cols));
            }
            write_table(out, format, config, analysis, "packet", "packets",
                        headers, rows);
            return true;
        },
        meta_file, error);
}

bool StreamExporter::export_packet_beats_file(const std::string& output_file,
                                              const std::string& format,
                                              const StreamConfig& config,
                                              const StreamAnalysis& analysis,
                                              std::string& meta_file,
                                              std::string& error) {
    return publish_stream_files(
        output_file, config, analysis, "packet_beats",
        [&](std::ostream& out, std::string&) {
            std::vector<std::string> headers = {
                "packet_index", "channel_id", "beat_index", "cycle", "time"
            };
            if (!config.data.empty()) headers.push_back("data");
            for (const auto& kv : config.beat_fields) headers.push_back(kv.first);
            for (const auto& kv : config.packet_stable_fields)
                headers.push_back("packet_stable_" + kv.first);

            std::vector<std::vector<std::string>> rows;
            rows.reserve(export_row_count(analysis, "packet_beats"));
            for (const auto& packet : analysis.packets) {
                for (const auto& beat : packet.beats) {
                    std::vector<std::string> cols;
                    cols.reserve(headers.size());
                    cols.push_back(std::to_string(packet.packet_index));
                    cols.push_back(packet.channel.bits.empty() ? "" : cell(packet.channel));
                    cols.push_back(std::to_string(beat.beat_index));
                    cols.push_back(std::to_string(beat.cycle));
                    cols.push_back(format_time(beat.time));
                    if (!config.data.empty()) {
                        auto it = beat.fields.find("data");
                        cols.push_back(it == beat.fields.end() ? "" : cell(it->second));
                    }
                    for (const auto& kv : config.beat_fields) {
                        auto it = beat.fields.find(kv.first);
                        cols.push_back(it == beat.fields.end() ? "" : cell(it->second));
                    }
                    for (const auto& kv : config.packet_stable_fields) {
                        auto it = packet.packet_stable_fields.find(kv.first);
                        cols.push_back(it == packet.packet_stable_fields.end() ? "" : cell(it->second));
                    }
                    rows.push_back(std::move(cols));
                }
            }
            write_table(out, format, config, analysis, "packet_beats",
                        "packet_beats", headers, rows);
            return true;
        },
        meta_file, error);
}

} // namespace xdebug_waveform
