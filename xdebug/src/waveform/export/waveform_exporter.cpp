#include "waveform_exporter.h"

#include "core/npi/time_contract.h"
#include "core/session/request_deadline.h"

#include "../io/fsdb_value_reader.h"
#include "../io/value_reader.h"
#include "../io/fsdb_scan_utils.h"
#include "../server/server_internal.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace xdebug_waveform {

namespace {

constexpr std::size_t kExportWriteBufferBytes = 256U * 1024U;

struct ExportRow {
    npiFsdbTime time = 0;
    std::string bits;
    ExportRow() {}
    ExportRow(npiFsdbTime t, const std::string& b) : time(t), bits(b) {}
};

struct ScopedFile {
    FILE* fp = nullptr;
    std::string temp_path;
    bool committed = false;
    explicit ScopedFile(FILE* f = nullptr, std::string tmp = std::string())
        : fp(f), temp_path(std::move(tmp)) {}
    ~ScopedFile() {
        close();
        if (!committed && !temp_path.empty()) {
            std::remove(temp_path.c_str());
        }
    }
    ScopedFile(const ScopedFile&) = delete;
    ScopedFile& operator=(const ScopedFile&) = delete;

    bool close() {
        if (!fp) return true;
        const int rc = std::fclose(fp);
        fp = nullptr;
        return rc == 0;
    }

    bool publish_to(const std::string& target_path, std::string& error) {
        if (!close()) {
            error = "failed to write export file: " + target_path;
            return false;
        }
        if (std::rename(temp_path.c_str(), target_path.c_str()) != 0) {
            error = "failed to publish export file: " + target_path;
            return false;
        }
        committed = true;
        return true;
    }
};

bool open_temp_export_file(const std::string& target_path,
                           ScopedFile& out,
                           std::string& error) {
    std::string pattern = target_path + ".tmp.XXXXXX";
    std::vector<char> writable(pattern.begin(), pattern.end());
    writable.push_back('\0');
    const int fd = mkstemp(writable.data());
    if (fd < 0) {
        error = "failed to open export file: " + target_path;
        return false;
    }
    FILE* fp = fdopen(fd, "wb");
    if (!fp) {
        ::close(fd);
        std::remove(writable.data());
        error = "failed to open export file: " + target_path;
        return false;
    }
    out.fp = fp;
    out.temp_path = writable.data();
    out.committed = false;
    return true;
}

bool ensure_dir(const std::string& path) {
    if (path.empty()) return false;
    struct stat st;
    if (stat(path.c_str(), &st) == 0) return S_ISDIR(st.st_mode);
    size_t pos = 0;
    while (true) {
        pos = path.find('/', pos + 1);
        std::string part = pos == std::string::npos ? path : path.substr(0, pos);
        if (part.empty()) continue;
        if (mkdir(part.c_str(), 0700) != 0) {
            if (stat(part.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return false;
        }
        if (pos == std::string::npos) break;
    }
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string sanitize_name(const std::string& text, size_t index) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    if (out.empty()) out = "signal";
    if (out.size() > 96) out = out.substr(out.size() - 96);
    std::ostringstream oss;
    oss << std::setw(4) << std::setfill('0') << index << "_" << out;
    return oss.str();
}

void strip_bin_prefix(const char* raw, const char*& ptr, std::size_t& len) {
    if (!raw) {
        ptr = "";
        len = 0;
        return;
    }
    len = std::strlen(raw);
    if (len >= 2 && raw[0] == '\'' && (raw[1] == 'b' || raw[1] == 'B')) {
        ptr = raw + 2;
        len -= 2;
    } else {
        ptr = raw;
    }
}

std::string bits_only(std::string value) {
    if (value.size() >= 2 && value[0] == '\'' &&
        (value[1] == 'b' || value[1] == 'B')) {
        value = value.substr(2);
    }
    for (char& c : value) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return value;
}

uint64_t word_from_bits_raw(const char* bits, std::size_t width,
                            std::size_t word_index, bool known_mask) {
    uint64_t word = 0;
    const std::size_t base = word_index * 64;
    if (base >= width) return 0;
    const std::size_t n = std::min<std::size_t>(64, width - base);
    for (std::size_t bit = 0; bit < n; ++bit) {
        const char c = bits[width - 1 - (base + bit)];
        if (known_mask) {
            if (c == '0' || c == '1') word |= (1ULL << bit);
        } else if (c == '1') {
            word |= (1ULL << bit);
        }
    }
    return word;
}

void encode_words_from_bits_raw(const char* bits, std::size_t width,
                                std::size_t word_count,
                                std::vector<uint64_t>& value_words,
                                std::vector<uint64_t>& known_words) {
    if (value_words.size() != word_count) value_words.resize(word_count);
    if (known_words.size() != word_count) known_words.resize(word_count);
    const char* p = bits + width;
    std::size_t remaining = width;
    std::size_t w = 0;
    for (; w < word_count && remaining > 0; ++w) {
        const std::size_t n = remaining < 64U ? remaining : 64U;
        uint64_t val = 0ULL;
        uint64_t known = 0ULL;
        uint64_t mask = 1ULL;
        for (std::size_t bit = 0; bit < n; ++bit) {
            const char c = *(--p);
            if (c == '1') {
                val |= mask;
                known |= mask;
            } else if (c == '0') {
                known |= mask;
            }
            mask <<= 1;
        }
        value_words[w] = val;
        known_words[w] = known;
        remaining -= n;
    }
    for (; w < word_count; ++w) {
        value_words[w] = 0ULL;
        known_words[w] = 0ULL;
    }
}

inline void append_u64_le(std::vector<unsigned char>& buf, uint64_t value) {
    unsigned char le[8] = {
        static_cast<unsigned char>(value & 0xffU),
        static_cast<unsigned char>((value >> 8) & 0xffU),
        static_cast<unsigned char>((value >> 16) & 0xffU),
        static_cast<unsigned char>((value >> 24) & 0xffU),
        static_cast<unsigned char>((value >> 32) & 0xffU),
        static_cast<unsigned char>((value >> 40) & 0xffU),
        static_cast<unsigned char>((value >> 48) & 0xffU),
        static_cast<unsigned char>((value >> 56) & 0xffU),
    };
    const std::size_t old_size = buf.size();
    buf.resize(old_size + 8U);
    std::memcpy(&buf[old_size], le, 8U);
}

bool flush_bin_buf(FILE* fp, std::vector<unsigned char>& buf,
                   const std::string& path, std::string& error) {
    if (buf.empty()) return true;
    if (std::fwrite(buf.data(), 1, buf.size(), fp) != buf.size()) {
        error = "failed to write export file: " + path;
        return false;
    }
    buf.clear();
    return true;
}

bool flush_text_buf(FILE* fp, std::string& buf,
                    const std::string& path, std::string& error) {
    if (buf.empty()) return true;
    if (std::fwrite(buf.data(), 1, buf.size(), fp) != buf.size()) {
        error = "failed to write export file: " + path;
        return false;
    }
    buf.clear();
    return true;
}

void append_hex_from_words(std::string& dst, const char* bits,
                           std::size_t width, bool known_mask) {
    static const char kHexDigits[] = "0123456789abcdef";
    const std::size_t word_count = std::max<std::size_t>(1, (width + 63) / 64);
    dst.append("0x", 2);
    bool emitted = false;
    for (std::size_t i = word_count; i > 0; --i) {
        const uint64_t word = word_from_bits_raw(bits, width, i - 1, known_mask);
        if (!emitted) {
            if (word == 0 && i > 1) continue;
            char tmp[16];
            int pos = 0;
            uint64_t v = word;
            do {
                tmp[pos++] = kHexDigits[v & 0xfU];
                v >>= 4;
            } while (v != 0);
            for (int k = pos - 1; k >= 0; --k) dst.push_back(tmp[k]);
            emitted = true;
        } else {
            for (int shift = 60; shift >= 0; shift -= 4) {
                dst.push_back(kHexDigits[(word >> shift) & 0xfU]);
            }
        }
    }
    if (!emitted) dst.push_back('0');
}

// Legacy fallback used only if a signal's binary string width unexpectedly
// varies mid-waveform (not expected for standard FSDB leaf signals).
bool collect_and_write_fallback(npiFsdbFileHandle file,
                                const std::string& signal,
                                npiFsdbTime begin,
                                npiFsdbTime end,
                                const std::string& format,
                                const std::string& path,
                                std::size_t& out_row_count,
                                std::size_t& out_width,
                                std::size_t& out_word_count,
                                std::string& error) {
    std::vector<ExportRow> rows;
    std::size_t width = 0;
    SignalValueReader reader(file, npiFsdbBinStrVal);
    ReaderEntry begin_entry;
    begin_entry.key = signal;
    begin_entry.path = signal;
    ReaderCell begin_cell;
    std::string read_error;
    if (!reader.read_one(begin_entry, begin, ReadMode::Current, begin_cell,
                         read_error) ||
        begin_cell.status != CellStatus::Ok) {
        error = "failed to read begin value for signal: " + signal;
        return false;
    }
    rows.push_back(ExportRow(begin, bits_only(begin_cell.raw)));
    width = std::max(width, rows.back().bits.size());

    fsdbTimeValPairVec_t changes;
    if (!read_signal_changes(signal, begin, end, npiFsdbBinStrVal, changes, error, -1, nullptr)) {
        return false;
    }
    for (const auto& change : changes) {
        std::string bits = bits_only(change.second);
        if (!rows.empty() && rows.back().time == change.first) {
            rows.back().bits = bits;
        } else {
            rows.push_back(ExportRow(change.first, bits));
        }
        width = std::max(width, bits.size());
    }
    if (width == 0) width = 1;
    const std::size_t word_count = std::max<std::size_t>(1, (width + 63) / 64);

    ScopedFile out;
    if (!open_temp_export_file(path, out, error)) {
        return false;
    }
    if (format == "u64bin") {
        std::vector<unsigned char> buf;
        buf.reserve(kExportWriteBufferBytes + (1 + word_count * 2) * 8);
        std::size_t written_rows = 0;
        for (const auto& row : rows) {
            if ((++written_rows & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            append_u64_le(buf, static_cast<uint64_t>(row.time));
            for (std::size_t i = 0; i < word_count; ++i) {
                append_u64_le(buf, word_from_bits_raw(row.bits.data(), row.bits.size(), i, false));
            }
            for (std::size_t i = 0; i < word_count; ++i) {
                append_u64_le(buf, word_from_bits_raw(row.bits.data(), row.bits.size(), i, true));
            }
            if (buf.size() >= kExportWriteBufferBytes &&
                !flush_bin_buf(out.fp, buf, path, error)) {
                return false;
            }
        }
        if (!flush_bin_buf(out.fp, buf, path, error)) return false;
    } else {
        std::string buf;
        buf.reserve(kExportWriteBufferBytes + std::max<std::size_t>(256U, width));
        buf.append("time\tvalue_hex\tknown_hex\n");
        std::size_t written_rows = 0;
        for (const auto& row : rows) {
            if ((++written_rows & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            buf.append(format_time(row.time));
            buf.push_back('\t');
            append_hex_from_words(buf, row.bits.data(), row.bits.size(), false);
            buf.push_back('\t');
            append_hex_from_words(buf, row.bits.data(), row.bits.size(), true);
            buf.push_back('\n');
            if (buf.size() >= kExportWriteBufferBytes &&
                !flush_text_buf(out.fp, buf, path, error)) {
                return false;
            }
        }
        if (!flush_text_buf(out.fp, buf, path, error)) return false;
    }
    if (!out.publish_to(path, error)) {
        return false;
    }
    out_row_count = rows.size();
    out_width = width;
    out_word_count = word_count;
    return true;
}

// Single-pass streaming VCT exporter: zero in-memory ExportRow materialization,
// 1-row coalescing slot for exact same-timestamp overwrite parity, 256 KiB
// buffered fwrite. Falls back cleanly if a signal's width changes mid-stream.
bool stream_export_signal(npiFsdbFileHandle file,
                          const std::string& signal,
                          npiFsdbTime begin,
                          npiFsdbTime end,
                          const std::string& format,
                          const std::string& path,
                          std::size_t& out_row_count,
                          std::size_t& out_width,
                          std::size_t& out_word_count,
                          std::string& error) {
    npiFsdbSigHandle sig = npi_fsdb_sig_by_name(file, signal.c_str(), nullptr);
    if (!sig) {
        error = "failed to read begin value for signal: " + signal;
        return false;
    }
    if (fsdb_signal_is_aggregate_root(sig)) {
        error = aggregate_signal_error_message(signal);
        return false;
    }
    VctHandle vct(sig);
    if (!vct.get()) {
        error = "failed to read begin value for signal: " + signal;
        return false;
    }

    npiFsdbValue val;
    val.format = npiFsdbBinStrVal;
    npiFsdbTime t0 = 0;
    bool positioned = false;
    if (npi_fsdb_goto_time(vct.get(), begin)) {
        if (npi_fsdb_vct_time(vct.get(), &t0) && t0 <= begin &&
            npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
            positioned = true;
        }
    } else if (npi_fsdb_goto_first(vct.get())) {
        if (npi_fsdb_vct_time(vct.get(), &t0) && t0 <= begin &&
            npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
            positioned = true;
        }
    }
    if (!positioned) {
        error = "failed to read begin value for signal: " + signal;
        return false;
    }

    const char* raw_ptr = nullptr;
    std::size_t raw_len = 0;
    strip_bin_prefix(val.value.str, raw_ptr, raw_len);

    const std::size_t initial_width = raw_len > 0 ? raw_len : 1U;
    std::size_t max_width = initial_width;
    const std::size_t word_count = std::max<std::size_t>(1, (initial_width + 63) / 64);

    std::string pending_bits(raw_ptr, raw_len);
    npiFsdbTime pending_time = begin;

    // Advance VCT through all delta transitions at or before `begin` so the
    // settled value at `begin` matches SignalValueReader + collect_rows().
    npiFsdbTime next_t = 0;
    bool has_next = false;
    while (npi_fsdb_goto_next(vct.get())) {
        if (!npi_fsdb_vct_time(vct.get(), &next_t)) break;
        if (next_t <= begin) {
            if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
                strip_bin_prefix(val.value.str, raw_ptr, raw_len);
                if (raw_len > initial_width) {
                    return collect_and_write_fallback(
                        file, signal, begin, end, format, path,
                        out_row_count, out_width, out_word_count, error);
                }
                if (raw_len > max_width) max_width = raw_len;
                pending_bits.assign(raw_ptr, raw_len);
            }
            continue;
        }
        has_next = (next_t <= end);
        break;
    }

    const bool is_bin = (format == "u64bin");
    ScopedFile out;
    if (!open_temp_export_file(path, out, error)) {
        return false;
    }

    std::vector<unsigned char> bin_buf;
    std::string text_buf;
    if (is_bin) {
        bin_buf.reserve(kExportWriteBufferBytes + (1 + word_count * 2) * 8);
    } else {
        text_buf.reserve(kExportWriteBufferBytes +
                         std::max<std::size_t>(256U, initial_width));
        text_buf.append("time\tvalue_hex\tknown_hex\n");
    }

    std::size_t row_count = 0;
    std::vector<uint64_t> value_words;
    std::vector<uint64_t> known_words;
    if (is_bin) {
        value_words.resize(word_count, 0ULL);
        known_words.resize(word_count, 0ULL);
    }
    auto emit_pending = [&]() -> bool {
        ++row_count;
        if (is_bin) {
            encode_words_from_bits_raw(pending_bits.data(), pending_bits.size(),
                                       word_count, value_words, known_words);
            append_u64_le(bin_buf, static_cast<uint64_t>(pending_time));
            for (std::size_t i = 0; i < word_count; ++i) {
                append_u64_le(bin_buf, value_words[i]);
            }
            for (std::size_t i = 0; i < word_count; ++i) {
                append_u64_le(bin_buf, known_words[i]);
            }
            if (bin_buf.size() >= kExportWriteBufferBytes) {
                return flush_bin_buf(out.fp, bin_buf, path, error);
            }
        } else {
            text_buf.append(format_time(pending_time));
            text_buf.push_back('\t');
            append_hex_from_words(text_buf, pending_bits.data(),
                                  pending_bits.size(), false);
            text_buf.push_back('\t');
            append_hex_from_words(text_buf, pending_bits.data(),
                                  pending_bits.size(), true);
            text_buf.push_back('\n');
            if (text_buf.size() >= kExportWriteBufferBytes) {
                return flush_text_buf(out.fp, text_buf, path, error);
            }
        }
        return true;
    };

    std::size_t steps = 0;
    while (has_next) {
        if ((++steps & 16383U) == 0) {
            xdebug_core::request_deadline_checkpoint();
        }
        if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
            strip_bin_prefix(val.value.str, raw_ptr, raw_len);
            if (is_bin && raw_len > initial_width) {
                out.close();
                return collect_and_write_fallback(
                    file, signal, begin, end, format, path,
                    out_row_count, out_width, out_word_count, error);
            }
            if (raw_len > max_width) max_width = raw_len;
            if (next_t == pending_time) {
                pending_bits.assign(raw_ptr, raw_len);
            } else {
                if (!emit_pending()) return false;
                pending_time = next_t;
                pending_bits.assign(raw_ptr, raw_len);
            }
        }
        if (npi_fsdb_goto_next(vct.get()) && npi_fsdb_vct_time(vct.get(), &next_t) &&
            next_t <= end) {
            has_next = true;
        } else {
            has_next = false;
        }
    }

    if (!emit_pending()) return false;
    if (is_bin) {
        if (!flush_bin_buf(out.fp, bin_buf, path, error)) return false;
    } else {
        if (!flush_text_buf(out.fp, text_buf, path, error)) return false;
    }
    if (!out.publish_to(path, error)) {
        return false;
    }
    out_row_count = row_count;
    out_width = max_width;
    out_word_count = is_bin ? word_count : std::max<std::size_t>(1, (max_width + 63) / 64);
    return true;
}

} // namespace

bool export_signal_list(npiFsdbFileHandle file,
                        const SignalList& list,
                        const ListExportOptions& options,
                        ListExportResult& result,
                        std::string& error) {
    if (!file) {
        error = "FSDB file is not open";
        return false;
    }
    if (list.signals.empty()) {
        error = "List is empty: " + list.name;
        return false;
    }
    std::string format = options.format.empty() ? "u64bin" : options.format;
    if (format != "u64bin" && format != "hex_tsv") {
        error = "format must be u64bin or hex_tsv";
        return false;
    }
    if (!ensure_dir(options.output_dir)) {
        error = "failed to create export directory: " + options.output_dir;
        return false;
    }

    Json manifest;
    manifest["version"] = 1;
    manifest["format"] = format == "u64bin" ? "u64bin.v1" : "hex_tsv.v1";
    manifest["list"] = list.name;
    auto range = format_time_range(options.begin, options.end);
    manifest["begin"] = range.first;
    manifest["end"] = range.second;
    if (format == "u64bin") {
        npiFsdbTime integer_fs = 0;
        std::string decimal_fs;
        if (!xdebug_core::exact_tick_femtoseconds(file, integer_fs, decimal_fs)) {
            error = "failed to read FSDB tick duration in fs";
            return false;
        }
        manifest["begin_tick"] = options.begin;
        manifest["end_tick"] = options.end_tick;
        // Keep fractional or oversized scales exact across JSON readers using binary64.
        manifest["tick_fs"] = decimal_fs.empty() ? Json(integer_fs) : Json(decimal_fs);
    }
    manifest["row_layout"] = format == "u64bin"
        ? "uint64_le: time_tick, value_words, known_mask_words"
        : "tsv: time, value_hex, known_hex";
    manifest["signals"] = Json::array();

    size_t total_rows = 0;
    for (size_t i = 0; i < list.signals.size(); ++i) {
        xdebug_core::request_deadline_checkpoint();
        const std::string& signal = list.signals[i];
        std::string stem = sanitize_name(signal, i + 1);
        std::string filename = stem + (format == "u64bin" ? ".u64bin" : ".tsv");
        std::string path = options.output_dir + "/" + filename;

        std::size_t row_count = 0;
        std::size_t width = 0;
        std::size_t word_count = 0;
        if (!stream_export_signal(file, signal, options.begin, options.end,
                                  format, path, row_count, width, word_count,
                                  error)) {
            return false;
        }

        Json item;
        item["index"] = i;
        item["signal"] = signal;
        item["file"] = filename;
        item["row_count"] = row_count;
        item["width"] = width;
        item["word_count"] = word_count;
        item["columns"] = format == "u64bin" ? (1 + word_count * 2) : 3;
        manifest["signals"].push_back(item);
        total_rows += row_count;
    }

    manifest["signal_count"] = list.signals.size();
    manifest["row_count"] = total_rows;

    std::string manifest_file = options.output_dir + "/manifest.json";
    std::string manifest_payload = manifest.dump(2) + "\n";
    ScopedFile mf;
    if (!open_temp_export_file(manifest_file, mf, error)) {
        error = "failed to open manifest file: " + manifest_file;
        return false;
    }
    if (std::fwrite(manifest_payload.data(), 1, manifest_payload.size(), mf.fp) !=
        manifest_payload.size()) {
        error = "failed to write manifest file: " + manifest_file;
        return false;
    }
    if (!mf.publish_to(manifest_file, error)) {
        error = "failed to write manifest file: " + manifest_file;
        return false;
    }

    result.output_dir = options.output_dir;
    result.manifest_file = manifest_file;
    result.format = manifest["format"].get<std::string>();
    result.signal_count = list.signals.size();
    result.row_count = total_rows;
    result.signals = manifest["signals"];
    return true;
}

} // namespace xdebug_waveform
