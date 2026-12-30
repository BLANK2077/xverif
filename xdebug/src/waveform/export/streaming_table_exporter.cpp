#include "streaming_table_exporter.h"

#include "core/npi/time_contract.h"
#include "core/session/request_deadline.h"
#include "waveform/common/atomic_artifact_publisher.h"
#include "waveform/common/clock_interval_scanner.h"
#include "waveform/io/clock_edge_cache.h"
#include "waveform/io/fsdb_scan_utils.h"
#include "waveform/io/value_reader.h"

#include "npi_L1.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <ostream>
#include <queue>
#include <unordered_map>
#include <utility>

namespace xdebug_waveform {

namespace {

constexpr std::size_t kTableVctMergeThreshold = 60;
constexpr std::size_t kTableWriteBufferBytes = 256U * 1024U;
constexpr std::size_t kMaxPreviewBytes = 16U * 1024U * 1024U;

inline void append_u64_dec(std::string& out, std::uint64_t value) {
    char buf[24];
    int pos = 0;
    do {
        buf[pos++] = static_cast<char>('0' + (value % 10ULL));
        value /= 10ULL;
    } while (value != 0ULL);
    while (pos > 0) {
        out.push_back(buf[--pos]);
    }
}

inline void append_u128_dec(std::string& out, unsigned __int128 value) {
    char buf[44];
    int pos = 0;
    do {
        buf[pos++] = static_cast<char>('0' + static_cast<unsigned>(value % 10U));
        value /= 10U;
    } while (value != 0U);
    while (pos > 0) {
        out.push_back(buf[--pos]);
    }
}

void strip_bin_raw_prefix(const char* raw, const char*& ptr, std::size_t& len) {
    if (!raw || len == 0) {
        ptr = "";
        len = 0;
        return;
    }
    if (len >= 2 && raw[0] == '\'' && (raw[1] == 'b' || raw[1] == 'B')) {
        ptr = raw + 2;
        len -= 2;
        return;
    }
    // Also strip sized binary prefixes such as "16'b{0101,0011}" or "8'b0101".
    std::size_t digits = 0;
    while (digits < len && raw[digits] >= '0' && raw[digits] <= '9') {
        ++digits;
    }
    if (digits > 0 && digits + 2 <= len && raw[digits] == '\'' &&
        (raw[digits + 1] == 'b' || raw[digits + 1] == 'B')) {
        ptr = raw + digits + 2;
        len -= digits + 2;
        return;
    }
    ptr = raw;
}

void format_big_bin_to_dec(const char* bits, std::size_t len, std::string& out) {
    static constexpr std::uint32_t kBase = 1000000000U;
    std::vector<std::uint32_t> limbs;
    limbs.reserve(len / 28 + 2);
    limbs.push_back(0);

    // Ingest up to 29 bits per pass: limbs[j] * 2^29 + carry < 10^9 * 2^29 + 2^29 < 2^64.
    std::uint64_t chunk_val = 0;
    unsigned chunk_bits = 0;
    auto flush_chunk = [&]() {
        if (chunk_bits == 0) return;
        const std::uint64_t mult = 1ULL << chunk_bits;
        std::uint64_t carry = chunk_val;
        for (std::size_t j = 0; j < limbs.size(); ++j) {
            const std::uint64_t cur =
                static_cast<std::uint64_t>(limbs[j]) * mult + carry;
            limbs[j] = static_cast<std::uint32_t>(cur % kBase);
            carry = cur / kBase;
        }
        while (carry != 0ULL) {
            limbs.push_back(static_cast<std::uint32_t>(carry % kBase));
            carry /= kBase;
        }
        chunk_val = 0;
        chunk_bits = 0;
    };

    for (std::size_t i = 0; i < len; ++i) {
        const char c = bits[i];
        if (c == '_') continue;
        chunk_val = (chunk_val << 1) | ((c == '1') ? 1ULL : 0ULL);
        if (++chunk_bits == 29U) {
            flush_chunk();
        }
    }
    flush_chunk();

    out.clear();
    append_u64_dec(out, limbs.back());
    for (std::size_t i = limbs.size() - 1; i > 0; --i) {
        char chunk[9];
        std::uint32_t v = limbs[i - 1];
        for (int k = 8; k >= 0; --k) {
            chunk[k] = static_cast<char>('0' + (v % 10U));
            v /= 10U;
        }
        out.append(chunk, 9);
    }
}

struct TableVctCursor {
    npiFsdbVctHandle vct = nullptr;
    npiFsdbTime cur_time = 0;
    bool active = false;

    TableVctCursor() = default;
    ~TableVctCursor() {
        if (vct) {
            npi_fsdb_release_vct(vct);
            vct = nullptr;
        }
    }
    TableVctCursor(const TableVctCursor&) = delete;
    TableVctCursor& operator=(const TableVctCursor&) = delete;

    // Initialize VCT for `raw` or `period` mode:
    // Reads the effective value at `begin` (absorbing any delta transitions at
    // `begin`) into `initial_value`, then positions cursor at the first change
    // strictly greater than `begin` and `<= end`.
    bool init_at_begin(npiFsdbSigHandle sig,
                       npiFsdbTime begin,
                       npiFsdbTime end,
                       TableValueFormat val_fmt,
                       std::string& initial_value) {
        vct = npi_fsdb_create_vct(sig);
        if (!vct) return false;
        npiFsdbValue val;
        val.format = npiFsdbBinStrVal;
        npiFsdbTime t = 0;

        initial_value.clear();

        if (npi_fsdb_goto_time(vct, begin)) {
            if (npi_fsdb_vct_time(vct, &t)) {
                if (t <= begin) {
                    if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                        format_table_bin_value(val.value.str, std::strlen(val.value.str),
                                               val_fmt, initial_value);
                    }
                    // Absorb all delta transitions at or before `begin` and
                    // locate the first transition strictly after `begin`.
                    while (npi_fsdb_goto_next(vct) && npi_fsdb_vct_time(vct, &t)) {
                        if (t <= begin) {
                            if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                                format_table_bin_value(
                                    val.value.str, std::strlen(val.value.str),
                                    val_fmt, initial_value);
                            }
                            continue;
                        }
                        if (t <= end) {
                            cur_time = t;
                            active = true;
                        }
                        return true;
                    }
                    return true;
                }
                // t > begin: signal starts strictly after begin.
                if (t <= end) {
                    cur_time = t;
                    active = true;
                }
                return true;
            }
        } else if (npi_fsdb_goto_first(vct) && npi_fsdb_vct_time(vct, &t)) {
            if (t <= begin) {
                if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                    format_table_bin_value(val.value.str, std::strlen(val.value.str),
                                           val_fmt, initial_value);
                }
                while (npi_fsdb_goto_next(vct) && npi_fsdb_vct_time(vct, &t)) {
                    if (t <= begin) {
                        if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                            format_table_bin_value(
                                val.value.str, std::strlen(val.value.str),
                                val_fmt, initial_value);
                        }
                        continue;
                    }
                    if (t <= end) {
                        cur_time = t;
                        active = true;
                    }
                    return true;
                }
                return true;
            }
            if (t <= end) {
                cur_time = t;
                active = true;
            }
        }
        return true;
    }

    // Single-VCT initialization for clock_edge mode: reads formatted initial value
    // settled at `init_time` (begin > 0 ? begin - 1 : begin) and positions the
    // same VCT at the first change in [begin, end] (or > 0 when begin == 0).
    bool init_with_initial_formatted(npiFsdbSigHandle sig,
                                     npiFsdbTime init_time,
                                     npiFsdbTime begin,
                                     npiFsdbTime end,
                                     TableValueFormat val_fmt,
                                     std::string& initial_value) {
        vct = npi_fsdb_create_vct(sig);
        if (!vct) return false;
        npiFsdbValue val;
        val.format = npiFsdbBinStrVal;
        npiFsdbTime t = 0;
        initial_value.clear();

        auto absorb_and_advance = [&]() {
            if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                format_table_bin_value(val.value.str, std::strlen(val.value.str),
                                       val_fmt, initial_value);
            }
            while (npi_fsdb_goto_next(vct) && npi_fsdb_vct_time(vct, &t)) {
                if (t <= init_time) {
                    if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                        format_table_bin_value(
                            val.value.str, std::strlen(val.value.str),
                            val_fmt, initial_value);
                    }
                    continue;
                }
                if (t < begin) continue;
                if (t <= end) {
                    cur_time = t;
                    active = true;
                }
                return;
            }
        };

        if (npi_fsdb_goto_time(vct, init_time)) {
            if (!npi_fsdb_vct_time(vct, &t)) return true;
            if (t <= init_time) {
                absorb_and_advance();
                return true;
            }
            while (t < begin && npi_fsdb_goto_next(vct)) {
                if (!npi_fsdb_vct_time(vct, &t)) return true;
            }
            if (t >= begin && t <= end) {
                cur_time = t;
                active = true;
            }
            return true;
        }
        if (npi_fsdb_goto_first(vct) && npi_fsdb_vct_time(vct, &t)) {
            if (t <= init_time) {
                absorb_and_advance();
                return true;
            }
            while (t < begin && npi_fsdb_goto_next(vct)) {
                if (!npi_fsdb_vct_time(vct, &t)) return true;
            }
            if (t >= begin && t <= end) {
                cur_time = t;
                active = true;
            }
        }
        return true;
    }

    bool read_formatted(TableValueFormat val_fmt, std::string& out) const {
        npiFsdbValue val;
        val.format = npiFsdbBinStrVal;
        if (!npi_fsdb_vct_value(vct, &val) || !val.value.str) return false;
        format_table_bin_value(val.value.str, std::strlen(val.value.str),
                               val_fmt, out);
        return true;
    }

    void advance(npiFsdbTime end) {
        npiFsdbTime t = 0;
        if (npi_fsdb_goto_next(vct) && npi_fsdb_vct_time(vct, &t) && t <= end) {
            cur_time = t;
            active = true;
        } else {
            active = false;
        }
    }
};

struct TableHeapNode {
    npiFsdbTime time = 0;
    std::size_t unique_idx = 0;
    bool operator>(const TableHeapNode& other) const {
        if (time != other.time) return time > other.time;
        return unique_idx > other.unique_idx;
    }
};

// Buffered output sink supporting both atomic file writing (256 KiB buffer)
// and in-memory preview capture with unified max_rows / line_limit tracking.
class TableRowSink {
public:
    TableRowSink(std::ostream* out_stream,
                 char sep,
                 const TableTimeScale& scale,
                 npiFsdbFileHandle fsdb,
                 const StreamingTableOptions& opts,
                 StreamingTableResult& result)
        : out_(out_stream),
          sep_(sep),
          scale_(scale),
          fsdb_(fsdb),
          opts_(opts),
          result_(result),
          preview_full_(!out_stream && opts.line_limit == 0) {
        if (out_) {
            buf_.reserve(kTableWriteBufferBytes + 4096);
        }
        empty_tail_.reserve(opts_.signals.size() + 1);
        for (std::size_t i = 0; i < opts_.signals.size(); ++i) {
            empty_tail_.push_back(sep_);
        }
        empty_tail_.push_back('\n');
        empty_preview_cells_.assign(opts_.signals.size() + 1, std::string());
    }

    bool write_header(std::string& error) {
        if (!out_) return true;
        csv_append_field(buf_, scale_.header_label.data(),
                         scale_.header_label.size(), sep_);
        for (const auto& col : opts_.signals) {
            buf_.push_back(sep_);
            csv_append_field(buf_, col.path.data(), col.path.size(), sep_);
        }
        buf_.push_back('\n');
        return maybe_flush(error);
    }

    bool can_emit_more() const {
        if (opts_.max_rows <= 0) return true;
        return result_.row_count < static_cast<std::uint64_t>(opts_.max_rows);
    }

    bool check_budget_before_row() {
        if (!can_emit_more()) {
            result_.truncated_by_max_rows = true;
            return false;
        }
        return true;
    }

    // Fast-path for preview mode once preview_rows is full: advances row_count
    // for `count` steady rows in O(1) without formatting per-row timestamps.
    bool try_fast_skip_preview_run(std::uint64_t count, bool& budget_exhausted) {
        budget_exhausted = false;
        if (out_ || !preview_full_ || count == 0) return false;
        if (opts_.max_rows > 0) {
            const std::uint64_t limit = static_cast<std::uint64_t>(opts_.max_rows);
            if (result_.row_count >= limit) {
                result_.truncated_by_max_rows = true;
                budget_exhausted = true;
                return true;
            }
            const std::uint64_t rem = limit - result_.row_count;
            if (count > rem) {
                result_.row_count = limit;
                result_.truncated_by_max_rows = true;
                result_.response_truncated = true;
                budget_exhausted = true;
                return true;
            }
        }
        result_.row_count += count;
        result_.response_truncated = true;
        return true;
    }

    bool is_file_output() const { return out_ != nullptr; }
    bool preview_full() const { return preview_full_; }

    // Build pre-formatted tail ",v0,v1,...,v_{N-1}\n" for repeated rows.
    // Scalar Hex/Dec values only contain [0-9a-fxz]; Bin values and packed-
    // struct aggregate literals such as {0101,0011} (preserved across all
    // radices) must pass through RFC 4180 CSV/TSV escaping.
    void build_full_tail(const std::vector<std::string>& vals,
                         std::string& tail) const {
        tail.clear();
        const bool bin_mode = (opts_.value_format == TableValueFormat::Bin);
        for (std::size_t i = 0; i < vals.size(); ++i) {
            tail.push_back(sep_);
            if (bin_mode || (!vals[i].empty() && vals[i][0] == '{')) {
                csv_append_field(tail, vals[i].data(), vals[i].size(), sep_);
            } else {
                tail.append(vals[i]);
            }
        }
        tail.push_back('\n');
    }

    // Emit one row using pre-formatted tail string (fast path for steady runs).
    bool emit_row_with_tail(npiFsdbTime tick,
                            const std::string& tail,
                            const std::vector<std::string>& preview_vals,
                            bool all_empty_preview,
                            std::string& error) {
        if (!check_budget_before_row()) return false;
        ++result_.row_count;
        if (out_) {
            format_table_time_fast(tick, scale_, fsdb_, time_tmp_);
            buf_.append(time_tmp_);
            buf_.append(tail);
            return maybe_flush(error);
        }
        if (preview_full_) {
            result_.response_truncated = true;
            return true;
        }
        format_table_time_fast(tick, scale_, fsdb_, time_tmp_);
        // Account for std::string SSO/header plus downstream JSON materialization.
        constexpr std::size_t kPreviewCellOverhead = sizeof(std::string) * 2U;
        std::size_t row_bytes =
            time_tmp_.size() + (preview_vals.size() + 1U) * kPreviewCellOverhead;
        if (!all_empty_preview) {
            for (const auto& v : preview_vals) row_bytes += v.size();
        }
        if (!result_.preview_rows.empty() &&
            preview_bytes_ + row_bytes > kMaxPreviewBytes) {
            preview_full_ = true;
            result_.response_truncated = true;
            return true;
        }
        if (all_empty_preview) {
            std::vector<std::string> row = empty_preview_cells_;
            row[0] = time_tmp_;
            result_.preview_rows.push_back(std::move(row));
        } else {
            std::vector<std::string> row;
            row.reserve(preview_vals.size() + 1);
            row.push_back(time_tmp_);
            for (const auto& v : preview_vals) row.push_back(v);
            result_.preview_rows.push_back(std::move(row));
        }
        preview_bytes_ += row_bytes;
        if (opts_.line_limit >= 0 &&
            result_.preview_rows.size() >= static_cast<std::size_t>(opts_.line_limit)) {
            preview_full_ = true;
        }
        return true;
    }

    // Emit one row with optional skip_no_transition column mask.
    // `changed_flags` may be nullptr to emit all columns.
    bool emit_row(npiFsdbTime tick,
                  const std::vector<std::string>& vals,
                  const std::vector<std::uint8_t>* changed_flags,
                  std::string& error) {
        if (!check_budget_before_row()) return false;
        ++result_.row_count;
        const bool sparse = (changed_flags != nullptr);
        if (out_) {
            format_table_time_fast(tick, scale_, fsdb_, time_tmp_);
            buf_.append(time_tmp_);
            const bool bin_mode = (opts_.value_format == TableValueFormat::Bin);
            for (std::size_t i = 0; i < vals.size(); ++i) {
                buf_.push_back(sep_);
                if (!sparse || (*changed_flags)[i]) {
                    if (bin_mode || (!vals[i].empty() && vals[i][0] == '{')) {
                        csv_append_field(buf_, vals[i].data(), vals[i].size(), sep_);
                    } else {
                        buf_.append(vals[i]);
                    }
                }
            }
            buf_.push_back('\n');
            return maybe_flush(error);
        }
        if (preview_full_) {
            result_.response_truncated = true;
            return true;
        }
        format_table_time_fast(tick, scale_, fsdb_, time_tmp_);
        constexpr std::size_t kPreviewCellOverhead = sizeof(std::string) * 2U;
        std::size_t row_bytes =
            time_tmp_.size() + (vals.size() + 1U) * kPreviewCellOverhead;
        for (std::size_t i = 0; i < vals.size(); ++i) {
            if (!sparse || (*changed_flags)[i]) row_bytes += vals[i].size();
        }
        if (!result_.preview_rows.empty() &&
            preview_bytes_ + row_bytes > kMaxPreviewBytes) {
            preview_full_ = true;
            result_.response_truncated = true;
            return true;
        }
        std::vector<std::string> row;
        row.reserve(vals.size() + 1);
        row.push_back(time_tmp_);
        for (std::size_t i = 0; i < vals.size(); ++i) {
            if (!sparse || (*changed_flags)[i]) {
                row.push_back(vals[i]);
            } else {
                row.push_back(std::string());
            }
        }
        result_.preview_rows.push_back(std::move(row));
        preview_bytes_ += row_bytes;
        if (opts_.line_limit >= 0 &&
            result_.preview_rows.size() >= static_cast<std::size_t>(opts_.line_limit)) {
            preview_full_ = true;
        }
        return true;
    }

    const std::string& empty_tail() const { return empty_tail_; }

    bool flush_final(std::string& error) {
        if (!out_ || buf_.empty()) return true;
        out_->write(buf_.data(), static_cast<std::streamsize>(buf_.size()));
        if (!(*out_)) {
            error = "failed to write streaming table output";
            return false;
        }
        buf_.clear();
        return true;
    }

private:
    bool maybe_flush(std::string& error) {
        if (!out_ || buf_.size() < kTableWriteBufferBytes) return true;
        xdebug_core::request_deadline_checkpoint();
        out_->write(buf_.data(), static_cast<std::streamsize>(buf_.size()));
        if (!(*out_)) {
            error = "failed to write streaming table output";
            return false;
        }
        buf_.clear();
        return true;
    }

    std::ostream* out_ = nullptr;
    char sep_ = ',';
    const TableTimeScale& scale_;
    npiFsdbFileHandle fsdb_ = nullptr;
    const StreamingTableOptions& opts_;
    StreamingTableResult& result_;
    bool preview_full_ = false;
    std::size_t preview_bytes_ = 0;
    std::string buf_;
    std::string time_tmp_;
    std::string empty_tail_;
    std::vector<std::string> empty_preview_cells_;
};

// Direct handle-based initial value reader for N > 64 paths (eliminates
// redundant SignalValueReader name-resolution roundtrips).
bool read_initial_formatted_by_handles(
    const std::vector<npiFsdbSigHandle>& handles,
    const std::vector<std::vector<std::size_t> >& output_positions,
    npiFsdbTime init_time,
    TableValueFormat val_fmt,
    std::vector<std::string>& cur_vals,
    std::string& error) {
    std::string fmt_tmp;
    npiFsdbValue val;
    val.format = npiFsdbBinStrVal;
    for (std::size_t u = 0; u < handles.size(); ++u) {
        if ((u & 63U) == 0) {
            xdebug_core::request_deadline_checkpoint();
        }
        VctHandle vct(handles[u]);
        if (!vct.get()) {
            error = "failed to create VCT handle for table.export";
            return false;
        }
        npiFsdbTime t = 0;
        fmt_tmp.clear();
        bool have_val = false;
        if (npi_fsdb_goto_time(vct.get(), init_time) &&
            npi_fsdb_vct_time(vct.get(), &t) && t <= init_time) {
            if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
                format_table_bin_value(val.value.str, std::strlen(val.value.str),
                                       val_fmt, fmt_tmp);
                have_val = true;
            }
            while (npi_fsdb_goto_next(vct.get()) &&
                   npi_fsdb_vct_time(vct.get(), &t) && t <= init_time) {
                if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
                    format_table_bin_value(val.value.str, std::strlen(val.value.str),
                                           val_fmt, fmt_tmp);
                    have_val = true;
                }
            }
        } else if (npi_fsdb_goto_first(vct.get()) &&
                   npi_fsdb_vct_time(vct.get(), &t) && t <= init_time) {
            if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
                format_table_bin_value(val.value.str, std::strlen(val.value.str),
                                       val_fmt, fmt_tmp);
                have_val = true;
            }
            while (npi_fsdb_goto_next(vct.get()) &&
                   npi_fsdb_vct_time(vct.get(), &t) && t <= init_time) {
                if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
                    format_table_bin_value(val.value.str, std::strlen(val.value.str),
                                           val_fmt, fmt_tmp);
                    have_val = true;
                }
            }
        }
        if (have_val) {
            for (std::size_t pos : output_positions[u]) {
                cur_vals[pos] = fmt_tmp;
            }
        }
    }
    return true;
}

struct UniqueSignalMap {
    std::vector<npiFsdbSigHandle> handles;
    std::vector<ReaderEntry> reader_entries;
    std::vector<std::vector<std::size_t> > output_positions;
    std::unordered_map<npiFsdbSigHandle, std::size_t> handle_to_unique;

    bool build(npiFsdbFileHandle fsdb,
               const std::vector<TableSignalColumn>& cols,
               std::string& error) {
        handles.clear();
        reader_entries.clear();
        output_positions.clear();
        handle_to_unique.clear();
        handle_to_unique.reserve(cols.size() * 2 + 1);

        for (std::size_t pos = 0; pos < cols.size(); ++pos) {
            npiFsdbSigHandle h =
                cols[pos].handle
                    ? cols[pos].handle
                    : npi_fsdb_sig_by_name(fsdb, cols[pos].path.c_str(), nullptr);
            if (!h) {
                error = "Signal not found: " + cols[pos].path;
                return false;
            }
            auto it = handle_to_unique.find(h);
            if (it == handle_to_unique.end()) {
                const std::size_t uidx = handles.size();
                handle_to_unique[h] = uidx;
                handles.push_back(h);
                ReaderEntry e;
                e.key = cols[pos].path;
                e.path = cols[pos].path;
                reader_entries.push_back(e);
                output_positions.push_back(std::vector<std::size_t>(1, pos));
            } else {
                output_positions[it->second].push_back(pos);
            }
        }
        return true;
    }
};

bool run_raw_export(npiFsdbFileHandle fsdb,
                    const StreamingTableOptions& opts,
                    TableRowSink& sink,
                    StreamingTableResult& result,
                    std::string& error) {
    if (opts.begin > opts.end) {
        result.scan_engine = "vct_heap";
        return true;
    }

    UniqueSignalMap umap;
    if (!umap.build(fsdb, opts.signals, error)) return false;
    const std::size_t n_cols = opts.signals.size();
    const std::size_t n_uniq = umap.handles.size();

    std::vector<std::string> cur_vals(n_cols);
    std::vector<std::uint8_t> changed_flags(n_cols, 0);

    if (n_uniq <= kTableVctMergeThreshold) {
        result.scan_engine = "vct_heap";
        std::vector<std::unique_ptr<TableVctCursor> > cursors;
        cursors.reserve(n_uniq);
        std::priority_queue<TableHeapNode, std::vector<TableHeapNode>,
                            std::greater<TableHeapNode> >
            pq;

        std::string init_tmp;
        for (std::size_t u = 0; u < n_uniq; ++u) {
            std::unique_ptr<TableVctCursor> c(new TableVctCursor());
            if (!c->init_at_begin(umap.handles[u], opts.begin, opts.end,
                                  opts.value_format, init_tmp)) {
                error = "Failed to initialize VCT cursor for table export";
                return false;
            }
            for (std::size_t pos : umap.output_positions[u]) {
                cur_vals[pos] = init_tmp;
            }
            if (c->active) {
                TableHeapNode node;
                node.time = c->cur_time;
                node.unique_idx = u;
                pq.push(node);
            }
            cursors.push_back(std::move(c));
        }

        // First row at `begin` always emits full initial values.
        if (!sink.emit_row(opts.begin, cur_vals, nullptr, error)) {
            return error.empty();
        }
        std::vector<std::string> last_emitted;
        if (opts.skip_no_transition) {
            last_emitted = cur_vals;
        }

        std::size_t steps = 0;
        std::string val_tmp;
        std::vector<std::size_t> touched_cols;
        std::vector<std::uint8_t> touched_mark(n_cols, 0);
        touched_cols.reserve(n_cols);

        while (!pq.empty()) {
            if ((++steps & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            const npiFsdbTime t = pq.top().time;
            if (sink.preview_full()) {
                while (!pq.empty() && pq.top().time == t) {
                    const std::size_t u = pq.top().unique_idx;
                    pq.pop();
                    cursors[u]->advance(opts.end);
                    if (cursors[u]->active) {
                        TableHeapNode next_node;
                        next_node.time = cursors[u]->cur_time;
                        next_node.unique_idx = u;
                        pq.push(next_node);
                    }
                }
                bool exhausted = false;
                sink.try_fast_skip_preview_run(1, exhausted);
                if (exhausted) return true;
                continue;
            }
            touched_cols.clear();

            while (!pq.empty() && pq.top().time == t) {
                const std::size_t u = pq.top().unique_idx;
                pq.pop();
                if (cursors[u]->read_formatted(opts.value_format, val_tmp)) {
                    for (std::size_t pos : umap.output_positions[u]) {
                        cur_vals[pos] = val_tmp;
                        if (opts.skip_no_transition && !touched_mark[pos]) {
                            touched_mark[pos] = 1;
                            touched_cols.push_back(pos);
                        }
                    }
                }
                cursors[u]->advance(opts.end);
                if (cursors[u]->active) {
                    TableHeapNode next_node;
                    next_node.time = cursors[u]->cur_time;
                    next_node.unique_idx = u;
                    pq.push(next_node);
                }
            }

            if (opts.skip_no_transition) {
                for (std::size_t pos : touched_cols) {
                    touched_mark[pos] = 0;
                    if (cur_vals[pos] != last_emitted[pos]) {
                        changed_flags[pos] = 1;
                    }
                }
            }

            if (!sink.emit_row(t, cur_vals,
                               opts.skip_no_transition ? &changed_flags : nullptr,
                               error)) {
                return error.empty();
            }
            if (opts.skip_no_transition) {
                for (std::size_t pos : touched_cols) {
                    if (changed_flags[pos]) {
                        last_emitted[pos] = cur_vals[pos];
                        changed_flags[pos] = 0;
                    }
                }
            }
        }
        return true;
    }

    // Large signal count (N > 64): TimeBasedVcIterGuard path.
    result.scan_engine = "time_based_vc_iter";
    if (!read_initial_formatted_by_handles(
            umap.handles, umap.output_positions, opts.begin, opts.value_format,
            cur_vals, error)) {
        return false;
    }

    if (!sink.emit_row(opts.begin, cur_vals, nullptr, error)) {
        return error.empty();
    }
    std::vector<std::string> last_emitted;
    if (opts.skip_no_transition) {
        last_emitted = cur_vals;
    }

    TimeBasedVcIterGuard guard(fsdb);
    npiFsdbTimeBasedVcIter& iter = guard.iter();
    for (auto h : umap.handles) iter.add(h);
    guard.start(opts.begin, opts.end);

    bool have_group = false;
    npiFsdbTime group_time = 0;
    npiFsdbTime curr_time = 0;
    npiFsdbSigHandle changed = nullptr;
    std::string fmt_tmp;
    std::vector<std::size_t> touched_cols;
    std::vector<std::uint8_t> touched_mark(n_cols, 0);
    touched_cols.reserve(n_cols);
    std::size_t steps = 0;
    bool keep = true;

    auto flush_group = [&]() -> bool {
        if (sink.preview_full()) {
            touched_cols.clear();
            bool exhausted = false;
            sink.try_fast_skip_preview_run(1, exhausted);
            if (exhausted) {
                keep = false;
                return false;
            }
            return true;
        }
        if (opts.skip_no_transition) {
            for (std::size_t pos : touched_cols) {
                touched_mark[pos] = 0;
                if (cur_vals[pos] != last_emitted[pos]) {
                    changed_flags[pos] = 1;
                }
            }
        }
        const bool ok = sink.emit_row(
            group_time, cur_vals,
            opts.skip_no_transition ? &changed_flags : nullptr,
            error);
        if (opts.skip_no_transition) {
            for (std::size_t pos : touched_cols) {
                if (changed_flags[pos]) {
                    last_emitted[pos] = cur_vals[pos];
                    changed_flags[pos] = 0;
                }
            }
        }
        touched_cols.clear();
        if (!ok) {
            keep = false;
            return false;
        }
        return true;
    };

    while (keep && iter.iter_next(curr_time, changed) > 0) {
        if ((++steps & 4095U) == 0) {
            xdebug_core::request_deadline_checkpoint();
        }
        if (curr_time <= opts.begin) continue;
        if (!have_group) {
            have_group = true;
            group_time = curr_time;
        } else if (curr_time != group_time) {
            if (!flush_group()) break;
            group_time = curr_time;
        }
        if (sink.preview_full()) continue;
        npiFsdbValue val;
        val.format = npiFsdbBinStrVal;
        if (!iter.get_value(val) || !val.value.str) continue;
        auto it = umap.handle_to_unique.find(changed);
        if (it == umap.handle_to_unique.end()) continue;
        format_table_bin_value(val.value.str, std::strlen(val.value.str),
                               opts.value_format, fmt_tmp);
        for (std::size_t pos : umap.output_positions[it->second]) {
            cur_vals[pos] = fmt_tmp;
            if (opts.skip_no_transition && !touched_mark[pos]) {
                touched_mark[pos] = 1;
                touched_cols.push_back(pos);
            }
        }
    }
    if (keep && have_group) {
        flush_group();
    }
    if (!guard.stop()) {
        error = "failed to restore the FSDB value-change window after table export";
        return false;
    }
    return error.empty();
}

bool run_clock_edge_export(npiFsdbFileHandle fsdb,
                           const StreamingTableOptions& opts,
                           TableRowSink& sink,
                           StreamingTableResult& result,
                           std::string& error) {
    ClockSampleSpec spec = opts.clock_spec;
    if (!normalize_clock_sample_spec(fsdb, spec, error)) return false;
    if (opts.begin > opts.end) {
        result.scan_engine = "clock_edge_cache";
        return true;
    }

    npiFsdbSigHandle clock_handle =
        npi_fsdb_sig_by_name(fsdb, spec.clock.c_str(), nullptr);
    if (!clock_handle) {
        error = "Clock signal not found: " + spec.clock;
        return false;
    }

    UniqueSignalMap umap;
    if (!umap.build(fsdb, opts.signals, error)) return false;
    const std::size_t n_cols = opts.signals.size();
    const std::size_t n_uniq = umap.handles.size();

    bool includes_clock =
        (umap.handle_to_unique.find(clock_handle) != umap.handle_to_unique.end());

    std::shared_ptr<const CachedClockEdges> cached;
    if (!includes_clock) {
        cached = global_clock_edge_cache().get_or_build_for_window(
            fsdb, clock_handle, spec.clock, spec.edge, opts.begin, opts.end,
            opts.max_rows);
    }

    // L1 fallback when cache is disabled/over-budget or clock itself is exported.
    if (!cached) {
        result.scan_engine = "clock_edge_l1";
        std::vector<ClockSampleSignal> sample_signals;
        sample_signals.reserve(n_cols);
        for (const auto& col : opts.signals) {
            ClockSampleSignal s;
            s.alias = col.path;
            s.path = col.path;
            s.handle = col.handle;
            sample_signals.push_back(s);
        }
        ClockSampleScanner scanner(fsdb, spec);
        std::vector<std::string> cur_fmt(n_cols);
        std::vector<std::string> prev_emitted(n_cols);
        std::vector<std::uint8_t> changed_flags(n_cols, 0);
        std::string cached_tail;
        bool has_emitted = false;
        bool tail_dirty = true;
        int sample_count = 0;
        bool truncated_l1 = false;
        const bool ok = scanner.scan(
            sample_signals, opts.begin, opts.end, npiFsdbBinStrVal, '\0', -1,
            [&](const ClockSample& sample) -> bool {
                if (sink.preview_full()) {
                    bool exhausted = false;
                    sink.try_fast_skip_preview_run(1, exhausted);
                    return !exhausted;
                }
                if (sample.values_changed || !has_emitted) {
                    for (std::size_t i = 0; i < n_cols; ++i) {
                        if (i < sample.values.size()) {
                            format_table_bin_value(sample.values[i].data(),
                                                   sample.values[i].size(),
                                                   opts.value_format,
                                                   cur_fmt[i]);
                        } else {
                            cur_fmt[i].clear();
                        }
                    }
                    tail_dirty = true;
                }
                if (!opts.skip_no_transition) {
                    if (tail_dirty && sink.is_file_output()) {
                        sink.build_full_tail(cur_fmt, cached_tail);
                        tail_dirty = false;
                    }
                    has_emitted = true;
                    return sink.emit_row_with_tail(
                        sample.time, cached_tail, cur_fmt, false, error);
                }
                if (!has_emitted) {
                    has_emitted = true;
                    prev_emitted = cur_fmt;
                    return sink.emit_row(sample.time, cur_fmt, nullptr, error);
                }
                if (!sample.values_changed) {
                    return sink.emit_row_with_tail(
                        sample.time, sink.empty_tail(), cur_fmt, true, error);
                }
                for (std::size_t i = 0; i < n_cols; ++i) {
                    if (cur_fmt[i] != prev_emitted[i]) {
                        changed_flags[i] = 1;
                        prev_emitted[i] = cur_fmt[i];
                    } else {
                        changed_flags[i] = 0;
                    }
                }
                return sink.emit_row(sample.time, cur_fmt, &changed_flags, error);
            },
            error, sample_count, truncated_l1);
        (void)sample_count;
        (void)truncated_l1;
        return ok && error.empty();
    }

    // L2 fast path: ClockEdgeCache + change-driven steady-interval batch emission.
    result.scan_engine = "clock_edge_cache";
    const std::vector<npiFsdbTime>& edges = cached->times;
    const std::size_t win_lo = static_cast<std::size_t>(
        std::lower_bound(edges.begin(), edges.end(), opts.begin) - edges.begin());
    const std::size_t win_hi = static_cast<std::size_t>(
        std::upper_bound(edges.begin(), edges.end(), opts.end) - edges.begin());
    if (win_lo >= win_hi) {
        return true;
    }

    std::vector<std::string> cur_vals(n_cols);
    const npiFsdbTime init_time = opts.begin > 0 ? opts.begin - 1 : opts.begin;

    const bool sample_before_edge =
        spec.edge != ClockEdgeKind::Negedge &&
        spec.sample_point == ClockSamplePointKind::Before;

    std::size_t cursor = win_lo;
    bool keep = true;
    bool has_emitted = false;
    std::string cached_tail;
    std::vector<std::string> last_emitted(n_cols);
    std::vector<std::uint8_t> changed_flags(n_cols, 0);
    std::vector<std::uint8_t> dirty_mark(n_cols, 0);
    std::vector<std::size_t> dirty_cols;
    dirty_cols.reserve(n_cols);

    auto mark_dirty = [&](std::size_t pos) {
        if (opts.skip_no_transition && !dirty_mark[pos]) {
            dirty_mark[pos] = 1;
            dirty_cols.push_back(pos);
        }
    };

    auto emit_interval = [&](std::size_t seg_hi) -> bool {
        if (seg_hi <= cursor) return true;
        const std::size_t run_len = seg_hi - cursor;
        bool budget_exhausted = false;
        if (sink.try_fast_skip_preview_run(
                static_cast<std::uint64_t>(run_len), budget_exhausted)) {
            has_emitted = true;
            cursor = seg_hi;
            if (opts.skip_no_transition) {
                for (std::size_t pos : dirty_cols) dirty_mark[pos] = 0;
                dirty_cols.clear();
            }
            if (budget_exhausted) {
                keep = false;
                return false;
            }
            return true;
        }
        if (!opts.skip_no_transition) {
            if (run_len == 1) {
                if (!sink.emit_row(edges[cursor], cur_vals, nullptr, error)) {
                    keep = false;
                    return false;
                }
                has_emitted = true;
                cursor = seg_hi;
                return true;
            }
            if (sink.is_file_output()) {
                sink.build_full_tail(cur_vals, cached_tail);
            }
            for (std::size_t k = cursor; k < seg_hi; ++k) {
                if ((k & 4095U) == 0) {
                    xdebug_core::request_deadline_checkpoint();
                }
                if (sink.try_fast_skip_preview_run(
                        static_cast<std::uint64_t>(seg_hi - k),
                        budget_exhausted)) {
                    if (budget_exhausted) {
                        keep = false;
                        return false;
                    }
                    break;
                }
                if (!sink.emit_row_with_tail(
                        edges[k], cached_tail, cur_vals, false, error)) {
                    keep = false;
                    return false;
                }
            }
            has_emitted = true;
            cursor = seg_hi;
            return true;
        }

        // skip_no_transition == true:
        // Emit the first edge in the steady run with changed columns (or all
        // columns on row 0), then emit remaining edges in the run with empty tail.
        if (!has_emitted) {
            if (!sink.emit_row(edges[cursor], cur_vals, nullptr, error)) {
                keep = false;
                return false;
            }
            last_emitted = cur_vals;
            for (std::size_t pos : dirty_cols) dirty_mark[pos] = 0;
            dirty_cols.clear();
            has_emitted = true;
        } else {
            for (std::size_t pos : dirty_cols) {
                dirty_mark[pos] = 0;
                if (cur_vals[pos] != last_emitted[pos]) {
                    changed_flags[pos] = 1;
                }
            }
            const bool ok_first =
                sink.emit_row(edges[cursor], cur_vals, &changed_flags, error);
            for (std::size_t pos : dirty_cols) {
                if (changed_flags[pos]) {
                    last_emitted[pos] = cur_vals[pos];
                    changed_flags[pos] = 0;
                }
            }
            dirty_cols.clear();
            if (!ok_first) {
                keep = false;
                return false;
            }
        }
        for (std::size_t k = cursor + 1; k < seg_hi; ++k) {
            if ((k & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            if (sink.try_fast_skip_preview_run(
                    static_cast<std::uint64_t>(seg_hi - k),
                    budget_exhausted)) {
                if (budget_exhausted) {
                    keep = false;
                    return false;
                }
                break;
            }
            if (!sink.emit_row_with_tail(
                    edges[k], sink.empty_tail(), cur_vals, true, error)) {
                keep = false;
                return false;
            }
        }
        cursor = seg_hi;
        return true;
    };

    const npiFsdbTime scan_end = std::min(opts.end, edges[win_hi - 1]);

    if (sink.preview_full()) {
        emit_interval(win_hi);
        return error.empty();
    }

    if (n_uniq <= kTableVctMergeThreshold) {
        std::vector<std::unique_ptr<TableVctCursor> > cursors;
        cursors.reserve(n_uniq);
        std::priority_queue<TableHeapNode, std::vector<TableHeapNode>,
                            std::greater<TableHeapNode> >
            pq;
        std::string init_tmp;
        for (std::size_t u = 0; u < n_uniq; ++u) {
            std::unique_ptr<TableVctCursor> c(new TableVctCursor());
            if (!c->init_with_initial_formatted(umap.handles[u], init_time,
                                                opts.begin, scan_end,
                                                opts.value_format, init_tmp)) {
                error = "Failed to initialize VCT cursor for clock_edge export";
                return false;
            }
            for (std::size_t pos : umap.output_positions[u]) {
                cur_vals[pos] = init_tmp;
            }
            if (c->active) {
                TableHeapNode node;
                node.time = c->cur_time;
                node.unique_idx = u;
                pq.push(node);
            }
            cursors.push_back(std::move(c));
        }

        std::size_t steps = 0;
        std::string val_tmp;
        while (keep && !sink.preview_full() && cursor < win_hi && !pq.empty()) {
            if ((++steps & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            const npiFsdbTime t = pq.top().time;
            const std::size_t seg_hi = clock_interval_slice_end(
                edges, cursor, win_hi, t, sample_before_edge);
            if (!emit_interval(seg_hi)) break;
            if (sink.preview_full()) break;

            while (!pq.empty() && pq.top().time == t) {
                const std::size_t u = pq.top().unique_idx;
                pq.pop();
                if (cursors[u]->read_formatted(opts.value_format, val_tmp)) {
                    for (std::size_t pos : umap.output_positions[u]) {
                        cur_vals[pos] = val_tmp;
                        mark_dirty(pos);
                    }
                }
                cursors[u]->advance(scan_end);
                if (cursors[u]->active) {
                    TableHeapNode next_node;
                    next_node.time = cursors[u]->cur_time;
                    next_node.unique_idx = u;
                    pq.push(next_node);
                }
            }
        }
    } else {
        if (!read_initial_formatted_by_handles(
                umap.handles, umap.output_positions, init_time, opts.value_format,
                cur_vals, error)) {
            return false;
        }

        TimeBasedVcIterGuard guard(fsdb);
        npiFsdbTimeBasedVcIter& iter = guard.iter();
        for (auto h : umap.handles) iter.add(h);
        const npiFsdbTime guard_end =
            opts.end >= cached->file_max ? opts.end : scan_end;
        guard.start(opts.begin, guard_end);

        bool have_group = false;
        npiFsdbTime group_time = 0;
        npiFsdbTime curr_time = 0;
        npiFsdbSigHandle changed = nullptr;
        std::vector<std::string> pending_vals(n_uniq);
        std::vector<std::uint8_t> pending_dirty(n_uniq, 0);
        std::vector<std::size_t> pending_indices;
        pending_indices.reserve(n_uniq);
        std::size_t steps = 0;

        auto flush_group = [&]() -> bool {
            const std::size_t seg_hi = clock_interval_slice_end(
                edges, cursor, win_hi, group_time, sample_before_edge);
            if (!emit_interval(seg_hi)) {
                for (std::size_t u : pending_indices) pending_dirty[u] = 0;
                pending_indices.clear();
                return false;
            }
            for (std::size_t u : pending_indices) {
                const auto& positions = umap.output_positions[u];
                if (positions.size() == 1) {
                    cur_vals[positions[0]].swap(pending_vals[u]);
                    mark_dirty(positions[0]);
                } else {
                    for (std::size_t pos : positions) {
                        cur_vals[pos] = pending_vals[u];
                        mark_dirty(pos);
                    }
                }
                pending_dirty[u] = 0;
            }
            pending_indices.clear();
            return keep && !sink.preview_full() && cursor < win_hi;
        };

        while (keep && !sink.preview_full() && cursor < win_hi &&
               iter.iter_next(curr_time, changed) > 0) {
            if ((++steps & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            if (curr_time > scan_end) break;
            if (!have_group) {
                have_group = true;
                group_time = curr_time;
            } else if (curr_time != group_time) {
                if (!flush_group()) break;
                group_time = curr_time;
            }
            npiFsdbValue val;
            val.format = npiFsdbBinStrVal;
            if (!iter.get_value(val) || !val.value.str) continue;
            auto it = umap.handle_to_unique.find(changed);
            if (it == umap.handle_to_unique.end()) continue;
            const std::size_t u = it->second;
            format_table_bin_value(val.value.str, std::strlen(val.value.str),
                                   opts.value_format, pending_vals[u]);
            if (!pending_dirty[u]) {
                pending_dirty[u] = 1;
                pending_indices.push_back(u);
            }
        }
        if (keep && !sink.preview_full() && cursor < win_hi && have_group) {
            flush_group();
        }
        if (!guard.stop()) {
            error = "failed to restore the FSDB value-change window after clock_edge export";
            return false;
        }
    }

    if (keep && cursor < win_hi) {
        emit_interval(win_hi);
    }
    return error.empty();
}

bool run_period_export(npiFsdbFileHandle fsdb,
                       const StreamingTableOptions& opts,
                       TableRowSink& sink,
                       StreamingTableResult& result,
                       std::string& error) {
    if (opts.period_ticks == 0) {
        error = "period sampling requires a positive period";
        return false;
    }
    if (opts.begin > opts.end) {
        result.scan_engine = "period_vct";
        return true;
    }

    UniqueSignalMap umap;
    if (!umap.build(fsdb, opts.signals, error)) return false;
    const std::size_t n_cols = opts.signals.size();
    const std::size_t n_uniq = umap.handles.size();

    std::vector<std::string> cur_vals(n_cols);
    std::vector<std::string> last_emitted(n_cols);
    std::vector<std::uint8_t> changed_flags(n_cols, 0);
    std::vector<std::uint8_t> dirty_mark(n_cols, 0);
    std::vector<std::size_t> dirty_cols;
    dirty_cols.reserve(n_cols);
    std::string cached_tail;
    bool has_emitted = false;
    bool keep = true;
    npiFsdbTime sample_t = opts.begin;
    bool done_samples = false;

    auto mark_dirty = [&](std::size_t pos) {
        if (opts.skip_no_transition && !dirty_mark[pos]) {
            dirty_mark[pos] = 1;
            dirty_cols.push_back(pos);
        }
    };

    auto advance_sample_time = [&]() {
        if (opts.end - sample_t < opts.period_ticks) {
            done_samples = true;
        } else {
            sample_t += opts.period_ticks;
        }
    };

    auto remaining_samples_in = [&](npiFsdbTime limit_t, bool inclusive_end) -> std::uint64_t {
        if (done_samples) return 0;
        npiFsdbTime cap = 0;
        if (inclusive_end) {
            if (sample_t > limit_t) return 0;
            cap = std::min(limit_t, opts.end);
        } else {
            if (sample_t >= limit_t) return 0;
            cap = std::min(limit_t - 1, opts.end);
            if (sample_t > cap) return 0;
        }
        const std::uint64_t quot =
            static_cast<std::uint64_t>((cap - sample_t) / opts.period_ticks);
        if (quot == std::numeric_limits<std::uint64_t>::max()) return quot;
        return quot + 1ULL;
    };

    auto advance_sample_by = [&](std::uint64_t steps) {
        if (steps == 0 || done_samples) return;
        const std::uint64_t max_steps =
            static_cast<std::uint64_t>((opts.end - sample_t) / opts.period_ticks);
        if (steps > max_steps) {
            done_samples = true;
        } else {
            sample_t += static_cast<npiFsdbTime>(steps) * opts.period_ticks;
        }
    };

    // Emit all period timestamps strictly before `limit_t` (or `<= end` when
    // `inclusive_end == true`).
    auto emit_until = [&](npiFsdbTime limit_t, bool inclusive_end) -> bool {
        if (done_samples) return true;
        auto in_range = [&](npiFsdbTime t) -> bool {
            return inclusive_end ? (t <= limit_t) : (t < limit_t);
        };
        if (!in_range(sample_t)) return true;

        const std::uint64_t run_count = remaining_samples_in(limit_t, inclusive_end);
        bool budget_exhausted = false;
        if (sink.try_fast_skip_preview_run(run_count, budget_exhausted)) {
            has_emitted = true;
            advance_sample_by(run_count);
            if (opts.skip_no_transition) {
                for (std::size_t pos : dirty_cols) dirty_mark[pos] = 0;
                dirty_cols.clear();
            }
            if (budget_exhausted) {
                keep = false;
                return false;
            }
            return true;
        }

        if (!opts.skip_no_transition) {
            if (run_count == 1ULL) {
                if (!sink.emit_row(sample_t, cur_vals, nullptr, error)) {
                    keep = false;
                    return false;
                }
                advance_sample_time();
                has_emitted = true;
                return true;
            }
            if (sink.is_file_output()) {
                sink.build_full_tail(cur_vals, cached_tail);
            }
            std::size_t emitted_in_run = 0;
            while (!done_samples && in_range(sample_t)) {
                if ((++emitted_in_run & 4095U) == 0) {
                    xdebug_core::request_deadline_checkpoint();
                }
                const std::uint64_t rem = remaining_samples_in(limit_t, inclusive_end);
                if (sink.try_fast_skip_preview_run(rem, budget_exhausted)) {
                    advance_sample_by(rem);
                    if (budget_exhausted) {
                        keep = false;
                        return false;
                    }
                    break;
                }
                if (!sink.emit_row_with_tail(
                        sample_t, cached_tail, cur_vals, false, error)) {
                    keep = false;
                    return false;
                }
                advance_sample_time();
            }
            has_emitted = true;
            return true;
        }

        if (!has_emitted) {
            if (!sink.emit_row(sample_t, cur_vals, nullptr, error)) {
                keep = false;
                return false;
            }
            last_emitted = cur_vals;
            for (std::size_t pos : dirty_cols) dirty_mark[pos] = 0;
            dirty_cols.clear();
            has_emitted = true;
            advance_sample_time();
        } else {
            for (std::size_t pos : dirty_cols) {
                dirty_mark[pos] = 0;
                if (cur_vals[pos] != last_emitted[pos]) {
                    changed_flags[pos] = 1;
                }
            }
            const bool ok_first =
                sink.emit_row(sample_t, cur_vals, &changed_flags, error);
            for (std::size_t pos : dirty_cols) {
                if (changed_flags[pos]) {
                    last_emitted[pos] = cur_vals[pos];
                    changed_flags[pos] = 0;
                }
            }
            dirty_cols.clear();
            if (!ok_first) {
                keep = false;
                return false;
            }
            advance_sample_time();
        }

        std::size_t emitted_in_run = 0;
        while (!done_samples && in_range(sample_t)) {
            if ((++emitted_in_run & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            const std::uint64_t rem = remaining_samples_in(limit_t, inclusive_end);
            if (sink.try_fast_skip_preview_run(rem, budget_exhausted)) {
                advance_sample_by(rem);
                if (budget_exhausted) {
                    keep = false;
                    return false;
                }
                break;
            }
            if (!sink.emit_row_with_tail(
                    sample_t, sink.empty_tail(), cur_vals, true, error)) {
                keep = false;
                return false;
            }
            advance_sample_time();
        }
        return true;
    };

    if (sink.preview_full()) {
        result.scan_engine = "period_vct";
        emit_until(opts.end, true);
        return error.empty();
    }

    if (n_uniq <= kTableVctMergeThreshold) {
        result.scan_engine = "period_vct";
        std::vector<std::unique_ptr<TableVctCursor> > cursors;
        cursors.reserve(n_uniq);
        std::priority_queue<TableHeapNode, std::vector<TableHeapNode>,
                            std::greater<TableHeapNode> >
            pq;
        std::string init_tmp;
        for (std::size_t u = 0; u < n_uniq; ++u) {
            std::unique_ptr<TableVctCursor> c(new TableVctCursor());
            if (!c->init_at_begin(umap.handles[u], opts.begin, opts.end,
                                  opts.value_format, init_tmp)) {
                error = "Failed to initialize VCT cursor for period export";
                return false;
            }
            for (std::size_t pos : umap.output_positions[u]) {
                cur_vals[pos] = init_tmp;
            }
            if (c->active) {
                TableHeapNode node;
                node.time = c->cur_time;
                node.unique_idx = u;
                pq.push(node);
            }
            cursors.push_back(std::move(c));
        }

        std::size_t steps = 0;
        std::string val_tmp;
        while (keep && !sink.preview_full() && !done_samples && !pq.empty()) {
            if ((++steps & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            const npiFsdbTime t = pq.top().time;
            if (!emit_until(t, false)) break;
            if (sink.preview_full()) break;

            while (!pq.empty() && pq.top().time == t) {
                const std::size_t u = pq.top().unique_idx;
                pq.pop();
                if (cursors[u]->read_formatted(opts.value_format, val_tmp)) {
                    for (std::size_t pos : umap.output_positions[u]) {
                        cur_vals[pos] = val_tmp;
                        mark_dirty(pos);
                    }
                }
                cursors[u]->advance(opts.end);
                if (cursors[u]->active) {
                    TableHeapNode next_node;
                    next_node.time = cursors[u]->cur_time;
                    next_node.unique_idx = u;
                    pq.push(next_node);
                }
            }
        }
    } else {
        result.scan_engine = "period_vc_iter";
        if (!read_initial_formatted_by_handles(
                umap.handles, umap.output_positions, opts.begin, opts.value_format,
                cur_vals, error)) {
            return false;
        }

        TimeBasedVcIterGuard guard(fsdb);
        npiFsdbTimeBasedVcIter& iter = guard.iter();
        for (auto h : umap.handles) iter.add(h);
        guard.start(opts.begin, opts.end);

        bool have_group = false;
        npiFsdbTime group_time = 0;
        npiFsdbTime curr_time = 0;
        npiFsdbSigHandle changed = nullptr;
        std::vector<std::string> pending_vals(n_uniq);
        std::vector<std::uint8_t> pending_dirty(n_uniq, 0);
        std::vector<std::size_t> pending_indices;
        pending_indices.reserve(n_uniq);
        std::size_t steps = 0;

        auto flush_group = [&]() -> bool {
            if (!emit_until(group_time, false)) {
                for (std::size_t u : pending_indices) pending_dirty[u] = 0;
                pending_indices.clear();
                return false;
            }
            for (std::size_t u : pending_indices) {
                const auto& positions = umap.output_positions[u];
                if (positions.size() == 1) {
                    cur_vals[positions[0]].swap(pending_vals[u]);
                    mark_dirty(positions[0]);
                } else {
                    for (std::size_t pos : positions) {
                        cur_vals[pos] = pending_vals[u];
                        mark_dirty(pos);
                    }
                }
                pending_dirty[u] = 0;
            }
            pending_indices.clear();
            return keep && !sink.preview_full() && !done_samples;
        };

        while (keep && !sink.preview_full() && !done_samples &&
               iter.iter_next(curr_time, changed) > 0) {
            if ((++steps & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            if (curr_time <= opts.begin) continue;
            if (!have_group) {
                have_group = true;
                group_time = curr_time;
            } else if (curr_time != group_time) {
                if (!flush_group()) break;
                group_time = curr_time;
            }
            npiFsdbValue val;
            val.format = npiFsdbBinStrVal;
            if (!iter.get_value(val) || !val.value.str) continue;
            auto it = umap.handle_to_unique.find(changed);
            if (it == umap.handle_to_unique.end()) continue;
            const std::size_t u = it->second;
            format_table_bin_value(val.value.str, std::strlen(val.value.str),
                                   opts.value_format, pending_vals[u]);
            if (!pending_dirty[u]) {
                pending_dirty[u] = 1;
                pending_indices.push_back(u);
            }
        }
        if (keep && !sink.preview_full() && !done_samples && have_group) {
            flush_group();
        }
        if (!guard.stop()) {
            error = "failed to restore the FSDB value-change window after period export";
            return false;
        }
    }

    if (keep && !done_samples) {
        emit_until(opts.end, true);
    }
    return error.empty();
}

} // namespace

void format_table_bin_value(const char* raw,
                            std::size_t len,
                            TableValueFormat format,
                            std::string& out) {
    out.clear();
    const char* ptr = nullptr;
    strip_bin_raw_prefix(raw, ptr, len);
    if (len == 0) return;

    // Packed-struct aggregate literals (e.g. 'b{0101,0011} or 16'b{0101,0011})
    // have no scalar radix conversion: preserve verbatim (lowercased, without
    // underscores) across Bin, Hex, and Dec to match logic_value.cpp semantics.
    const bool is_aggregate =
        (len >= 2 && ptr[0] == '{' && ptr[len - 1] == '}');
    if (format == TableValueFormat::Bin || is_aggregate) {
        out.reserve(len);
        for (std::size_t i = 0; i < len; ++i) {
            const char c = ptr[i];
            if (c == '_') continue;
            out.push_back((c >= 'A' && c <= 'Z')
                              ? static_cast<char>(c - 'A' + 'a')
                              : c);
        }
        return;
    }

    if (format == TableValueFormat::Hex) {
        static const char kHex[] = "0123456789abcdef";
        // Fast path: FSDB npiFsdbBinStrVal strings contain no underscores.
        const bool has_underscore = (std::memchr(ptr, '_', len) != nullptr);
        std::size_t nbits = len;
        if (has_underscore) {
            for (std::size_t i = 0; i < len; ++i) {
                if (ptr[i] == '_') --nbits;
            }
        }
        if (nbits == 0) return;
        const std::size_t hex_len = (nbits + 3U) / 4U;
        out.resize(hex_len);
        char* dst = &out[0];

        const std::size_t first_bits = nbits - (hex_len - 1U) * 4U;
        if (!has_underscore) {
            const char* p = ptr;
            std::size_t nibble = 0;
            if (first_bits != 4U) {
                unsigned v = 0;
                bool has_x = false;
                bool has_z = false;
                bool all_z = true;
                for (std::size_t b = 0; b < first_bits; ++b) {
                    const char c = *p++;
                    if (c == '0') { v <<= 1; all_z = false; }
                    else if (c == '1') { v = (v << 1) | 1U; all_z = false; }
                    else if (c == 'z' || c == 'Z') { has_z = true; }
                    else { has_x = true; all_z = false; }
                }
                dst[nibble++] = has_x ? 'x' : (all_z && has_z ? 'z' : (has_z ? 'x' : kHex[v]));
            }
            for (; nibble < hex_len; ++nibble) {
                const char c0 = p[0], c1 = p[1], c2 = p[2], c3 = p[3];
                p += 4;
                if (((((c0 ^ '0') | (c1 ^ '0') | (c2 ^ '0') | (c3 ^ '0')) & ~1) == 0)) {
                    dst[nibble] = kHex[((c0 & 1) << 3) | ((c1 & 1) << 2) |
                                       ((c2 & 1) << 1) | (c3 & 1)];
                } else {
                    const char cs[4] = {c0, c1, c2, c3};
                    bool has_x = false;
                    bool has_z = false;
                    bool all_z = true;
                    for (int b = 0; b < 4; ++b) {
                        const char c = cs[b];
                        if (c == '0' || c == '1') { all_z = false; }
                        else if (c == 'z' || c == 'Z') { has_z = true; }
                        else { has_x = true; all_z = false; }
                    }
                    dst[nibble] = has_x ? 'x' : (all_z && has_z ? 'z' : 'x');
                }
            }
            return;
        }

        std::size_t idx = 0;
        auto next_bit = [&]() -> char {
            while (idx < len && ptr[idx] == '_') ++idx;
            return idx < len ? ptr[idx++] : '0';
        };
        for (std::size_t nibble = 0; nibble < hex_len; ++nibble) {
            const std::size_t take = (nibble == 0) ? first_bits : 4U;
            unsigned v = 0;
            bool has_x = false;
            bool has_z = false;
            bool all_z = true;
            for (std::size_t b = 0; b < take; ++b) {
                const char c = next_bit();
                if (c == '0') {
                    v <<= 1;
                    all_z = false;
                } else if (c == '1') {
                    v = (v << 1) | 1U;
                    all_z = false;
                } else if (c == 'z' || c == 'Z') {
                    has_z = true;
                } else {
                    has_x = true;
                    all_z = false;
                }
            }
            if (has_x) {
                dst[nibble] = 'x';
            } else if (all_z && has_z) {
                dst[nibble] = 'z';
            } else if (has_z) {
                dst[nibble] = 'x';
            } else {
                dst[nibble] = kHex[v];
            }
        }
        return;
    }

    // TableValueFormat::Dec
    bool any_bit = false;
    bool has_x = false;
    bool has_z = false;
    bool all_z = true;
    std::size_t first_one = len;
    std::size_t sig_bits = 0;
    for (std::size_t i = 0; i < len; ++i) {
        const char c = ptr[i];
        if (c == '_') continue;
        any_bit = true;
        if (c == '0') {
            all_z = false;
            if (first_one != len) ++sig_bits;
        } else if (c == '1') {
            all_z = false;
            if (first_one == len) first_one = i;
            ++sig_bits;
        } else if (c == 'z' || c == 'Z') {
            has_z = true;
        } else {
            has_x = true;
            all_z = false;
        }
    }
    if (!any_bit) {
        return;
    }
    if (has_x) {
        out.assign("x", 1);
        return;
    }
    if (has_z) {
        out.assign(all_z ? "z" : "x", 1);
        return;
    }
    if (first_one == len) {
        out.assign("0", 1);
        return;
    }
    if (sig_bits <= 64U) {
        std::uint64_t val = 0;
        for (std::size_t i = first_one; i < len; ++i) {
            const char c = ptr[i];
            if (c == '_') continue;
            val = (val << 1) | (c == '1' ? 1ULL : 0ULL);
        }
        append_u64_dec(out, val);
        return;
    }
    format_big_bin_to_dec(ptr + first_one, len - first_one, out);
}

TableTimeScale build_table_time_scale_from_fs(npiFsdbTime tick_fs,
                                              bool exact_integer_fs,
                                              TableTimeUnit unit) {
    TableTimeScale s;
    s.unit = unit;
    s.tick_fs = tick_fs;
    s.exact_integer_fs = exact_integer_fs && tick_fs > 0;

    if (unit == TableTimeUnit::Tick) {
        s.mul = 1;
        s.div = 1;
        s.frac_digits = 0;
        if (s.exact_integer_fs) {
            static const struct {
                std::uint64_t fs;
                const char* suffix;
            } kUnits[] = {
                {1000000000000000ULL, "s"},
                {1000000000000ULL, "ms"},
                {1000000000ULL, "us"},
                {1000000ULL, "ns"},
                {1000ULL, "ps"},
                {1ULL, "fs"},
            };
            for (std::size_t i = 0; i < sizeof(kUnits) / sizeof(kUnits[0]); ++i) {
                if (tick_fs >= kUnits[i].fs && (tick_fs % kUnits[i].fs) == 0) {
                    std::string label = "time(";
                    append_u64_dec(label, tick_fs / kUnits[i].fs);
                    label.append(kUnits[i].suffix);
                    label.push_back(')');
                    s.header_label = label;
                    break;
                }
            }
        } else {
            s.header_label = "time(tick)";
        }
        return s;
    }

    std::uint64_t target_fs = 1000ULL;
    if (unit == TableTimeUnit::Ps) {
        target_fs = 1000ULL;
        s.header_label = "time(ps)";
        s.unit_suffix = "ps";
    } else if (unit == TableTimeUnit::Ns) {
        target_fs = 1000000ULL;
        s.header_label = "time(ns)";
        s.unit_suffix = "ns";
    } else {
        target_fs = 1000000000ULL;
        s.header_label = "time(us)";
        s.unit_suffix = "us";
    }

    if (s.exact_integer_fs) {
        if ((tick_fs % target_fs) == 0) {
            s.mul = tick_fs / target_fs;
            s.div = 1;
            s.frac_digits = 0;
        } else if ((target_fs % tick_fs) == 0) {
            s.mul = 1;
            s.div = target_fs / tick_fs;
            std::uint64_t d = s.div;
            int digits = 0;
            while (d > 1 && (d % 10ULL) == 0) {
                d /= 10ULL;
                ++digits;
            }
            if (d == 1) {
                s.frac_digits = digits;
            } else {
                // Non-power-of-10 divisor: use general fallback formatter.
                s.exact_integer_fs = false;
            }
        } else {
            s.exact_integer_fs = false;
        }
    }
    return s;
}

void format_table_time_fast(npiFsdbTime tick,
                            const TableTimeScale& scale,
                            npiFsdbFileHandle fsdb_fallback,
                            std::string& out) {
    out.clear();
    if (scale.unit == TableTimeUnit::Tick) {
        append_u64_dec(out, static_cast<std::uint64_t>(tick));
        return;
    }
    if (scale.exact_integer_fs) {
        if (scale.div == 1) {
            const unsigned __int128 v =
                static_cast<unsigned __int128>(tick) *
                static_cast<unsigned __int128>(scale.mul);
            append_u128_dec(out, v);
            return;
        }
        const std::uint64_t whole = static_cast<std::uint64_t>(tick) / scale.div;
        std::uint64_t rem = static_cast<std::uint64_t>(tick) % scale.div;
        append_u64_dec(out, whole);
        if (rem != 0 && scale.frac_digits > 0) {
            char frac[24];
            for (int i = scale.frac_digits - 1; i >= 0; --i) {
                frac[i] = static_cast<char>('0' + (rem % 10ULL));
                rem /= 10ULL;
            }
            int end = scale.frac_digits;
            while (end > 0 && frac[end - 1] == '0') --end;
            if (end > 0) {
                out.push_back('.');
                out.append(frac, static_cast<std::size_t>(end));
            }
        }
        return;
    }
    std::string formatted;
    std::string err;
    if (fsdb_fallback &&
        xdebug_core::format_time_in_unit(fsdb_fallback, tick,
                                         scale.unit_suffix, formatted, err)) {
        if (formatted.size() > scale.unit_suffix.size() &&
            formatted.compare(formatted.size() - scale.unit_suffix.size(),
                              scale.unit_suffix.size(),
                              scale.unit_suffix) == 0) {
            formatted.resize(formatted.size() - scale.unit_suffix.size());
        }
        out = std::move(formatted);
        return;
    }
    append_u64_dec(out, static_cast<std::uint64_t>(tick));
}

void csv_append_field(std::string& dst,
                      const char* data,
                      std::size_t len,
                      char sep) {
    bool needs_quote = false;
    for (std::size_t i = 0; i < len; ++i) {
        const char c = data[i];
        if (c == sep || c == '"' || c == '\n' || c == '\r') {
            needs_quote = true;
            break;
        }
    }
    if (!needs_quote) {
        dst.append(data, len);
        return;
    }
    dst.push_back('"');
    for (std::size_t i = 0; i < len; ++i) {
        const char c = data[i];
        if (c == '"') dst.push_back('"');
        dst.push_back(c);
    }
    dst.push_back('"');
}

bool export_streaming_table(npiFsdbFileHandle fsdb,
                            const StreamingTableOptions& options,
                            StreamingTableResult& result,
                            std::string& error) {
    result = StreamingTableResult();
    error.clear();

    if (!fsdb) {
        error = "FSDB file is not open";
        return false;
    }
    if (options.signals.empty()) {
        error = "table export requires at least one signal";
        return false;
    }
    if (!options.preview_mode && options.output_path.empty()) {
        error = "table file export requires non-empty output_path";
        return false;
    }

    npiFsdbTime tick_fs = 0;
    std::string decimal_fs;
    const bool has_scale =
        xdebug_core::exact_tick_femtoseconds(fsdb, tick_fs, decimal_fs);
    const TableTimeScale scale = build_table_time_scale_from_fs(
        tick_fs, has_scale && decimal_fs.empty(), options.time_unit);
    result.time_column_header = scale.header_label;

    const char sep = (options.file_format == TableFileFormat::Tsv) ? '\t' : ',';

    auto run_body = [&](std::ostream* out_stream, std::string& body_error) -> bool {
        TableRowSink sink(out_stream, sep, scale, fsdb, options, result);
        if (!sink.write_header(body_error)) return false;

        bool ok = false;
        if (options.sample_kind == TableSampleKind::Raw) {
            ok = run_raw_export(fsdb, options, sink, result, body_error);
        } else if (options.sample_kind == TableSampleKind::ClockEdge) {
            ok = run_clock_edge_export(fsdb, options, sink, result, body_error);
        } else {
            ok = run_period_export(fsdb, options, sink, result, body_error);
        }
        if (!ok) return false;
        return sink.flush_final(body_error);
    };

    if (options.preview_mode) {
        return run_body(nullptr, error);
    }

    std::vector<AtomicArtifact> artifacts;
    artifacts.emplace_back(
        options.output_path,
        [&](std::ostream& out, std::string& write_error) -> bool {
            return run_body(&out, write_error);
        });
    if (!publish_atomic_artifact_set(artifacts, error)) {
        return false;
    }
    result.output_bytes = artifacts.front().bytes;
    return true;
}

} // namespace xdebug_waveform
