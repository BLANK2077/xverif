#include "waveform/export/streaming_table_exporter.h"

#include <cassert>
#include <cstring>
#include <iostream>
#include <string>

using namespace xdebug_waveform;

static std::string fmt_val(const char* raw, TableValueFormat fmt) {
    std::string out;
    format_table_bin_value(raw, std::strlen(raw), fmt, out);
    return out;
}

static std::string fmt_time(npiFsdbTime tick, const TableTimeScale& scale) {
    std::string out;
    format_table_time_fast(tick, scale, nullptr, out);
    return out;
}

static void test_hex_formatting() {
    assert(fmt_val("0", TableValueFormat::Hex) == "0");
    assert(fmt_val("1", TableValueFormat::Hex) == "1");
    assert(fmt_val("x", TableValueFormat::Hex) == "x");
    assert(fmt_val("X", TableValueFormat::Hex) == "x");
    assert(fmt_val("z", TableValueFormat::Hex) == "z");
    assert(fmt_val("Z", TableValueFormat::Hex) == "z");

    // Non-multiple-of-4 widths and partial top nibbles.
    assert(fmt_val("101", TableValueFormat::Hex) == "5");
    assert(fmt_val("zz", TableValueFormat::Hex) == "z");
    assert(fmt_val("zz0000", TableValueFormat::Hex) == "z0");
    assert(fmt_val("0z0000", TableValueFormat::Hex) == "x0");
    assert(fmt_val("1010111100001100", TableValueFormat::Hex) == "af0c");
    assert(fmt_val("'b1010_0101", TableValueFormat::Hex) == "a5");

    // Mixed x/z inside a nibble.
    assert(fmt_val("0000zzzz", TableValueFormat::Hex) == "0z");
    assert(fmt_val("0000zz0z", TableValueFormat::Hex) == "0x");
    assert(fmt_val("000000x0", TableValueFormat::Hex) == "0x");

    // 64-bit address matching fsdbreport -of h width.
    const std::string addr64 =
        "0000000000000000000000000000000000000000000000000000100011000000";
    assert(fmt_val(addr64.c_str(), TableValueFormat::Hex) == "00000000000008c0");

    // 1024-bit wide bus.
    std::string wide1024(1024, '0');
    wide1024[0] = '1';
    wide1024[1023] = '1';
    std::string wide_hex = fmt_val(wide1024.c_str(), TableValueFormat::Hex);
    assert(wide_hex.size() == 256);
    assert(wide_hex.front() == '8');
    assert(wide_hex.back() == '1');
}

static void test_bin_and_dec_formatting() {
    assert(fmt_val("'B10XZ", TableValueFormat::Bin) == "10xz");
    assert(fmt_val("1010_0011", TableValueFormat::Bin) == "10100011");

    // Round 1 regression (F-07): underscore-only input must return "" across
    // all three value formats (Bin, Hex, Dec).
    assert(fmt_val("___", TableValueFormat::Bin).empty());
    assert(fmt_val("___", TableValueFormat::Hex).empty());
    assert(fmt_val("___", TableValueFormat::Dec).empty());
    assert(fmt_val("'b___", TableValueFormat::Dec).empty());

    assert(fmt_val("0", TableValueFormat::Dec) == "0");
    assert(fmt_val("0000", TableValueFormat::Dec) == "0");
    assert(fmt_val("1010", TableValueFormat::Dec) == "10");
    assert(fmt_val("1111111111111111", TableValueFormat::Dec) == "65535");
    assert(fmt_val("zzzz", TableValueFormat::Dec) == "z");
    assert(fmt_val("zz0z", TableValueFormat::Dec) == "x");
    assert(fmt_val("01x0", TableValueFormat::Dec) == "x");

    // Exactly 64-bit max: 2^64 - 1 = 18446744073709551615.
    std::string max64(64, '1');
    assert(fmt_val(max64.c_str(), TableValueFormat::Dec) == "18446744073709551615");

    // 65-bit power of two: 2^64 = 18446744073709551616.
    std::string pow64 = "1" + std::string(64, '0');
    assert(fmt_val(pow64.c_str(), TableValueFormat::Dec) == "18446744073709551616");

    // 128-bit value: 2^100 = 1267650600228229401496703205376.
    std::string pow100 = "1" + std::string(100, '0');
    assert(fmt_val(pow100.c_str(), TableValueFormat::Dec) ==
           "1267650600228229401496703205376");

    // Round 2 regression (P1-6): 29-bit chunked big-int decimal accuracy across
    // chunk boundaries (128-bit max, 256-bit alternating, 1024-bit power + 1).
    std::string max128(128, '1');
    assert(fmt_val(max128.c_str(), TableValueFormat::Dec) ==
           "340282366920938463463374607431768211455");
    std::string pow128_plus1 = "1" + std::string(127, '0') + "1";
    assert(fmt_val(pow128_plus1.c_str(), TableValueFormat::Dec) ==
           "340282366920938463463374607431768211457");
    std::string with_underscores =
        "1_" + std::string(29, '0') + "_" + std::string(29, '0') + "_" +
        std::string(6, '0');
    assert(fmt_val(with_underscores.c_str(), TableValueFormat::Dec) ==
           "18446744073709551616");
    std::string pow256 = "1" + std::string(256, '0');
    assert(fmt_val(pow256.c_str(), TableValueFormat::Dec) ==
           "115792089237316195423570985008687907853269984665640564039457584007913129639936");
}

static void test_time_scale_formatting() {
    // 1ps tick = 1000 fs.
    TableTimeScale s_tick =
        build_table_time_scale_from_fs(1000ULL, true, TableTimeUnit::Tick);
    assert(s_tick.header_label == "time(1ps)");
    assert(fmt_time(505001ULL, s_tick) == "505001");

    TableTimeScale s_ps =
        build_table_time_scale_from_fs(1000ULL, true, TableTimeUnit::Ps);
    assert(s_ps.header_label == "time(ps)");
    assert(fmt_time(505001ULL, s_ps) == "505001");

    TableTimeScale s_ns =
        build_table_time_scale_from_fs(1000ULL, true, TableTimeUnit::Ns);
    assert(s_ns.header_label == "time(ns)");
    assert(fmt_time(0ULL, s_ns) == "0");
    assert(fmt_time(500000ULL, s_ns) == "500");
    assert(fmt_time(505001ULL, s_ns) == "505.001");
    assert(fmt_time(505100ULL, s_ns) == "505.1");

    TableTimeScale s_us =
        build_table_time_scale_from_fs(1000ULL, true, TableTimeUnit::Us);
    assert(s_us.header_label == "time(us)");
    assert(fmt_time(1000000ULL, s_us) == "1");
    assert(fmt_time(1500000ULL, s_us) == "1.5");

    // 1ns tick = 1,000,000 fs exported in ps -> multiplies by 1000.
    TableTimeScale s_ns_to_ps =
        build_table_time_scale_from_fs(1000000ULL, true, TableTimeUnit::Ps);
    assert(fmt_time(42ULL, s_ns_to_ps) == "42000");

    TableTimeScale s_ns_tick =
        build_table_time_scale_from_fs(1000000ULL, true, TableTimeUnit::Tick);
    assert(s_ns_tick.header_label == "time(1ns)");
}

static void test_csv_escaping() {
    std::string dst;
    csv_append_field(dst, "top.u.sig[0]", 12, ',');
    assert(dst == "top.u.sig[0]");

    dst.clear();
    csv_append_field(dst, "a,b\"c", 5, ',');
    assert(dst == "\"a,b\"\"c\"");

    dst.clear();
    csv_append_field(dst, "a,b", 3, '\t');
    assert(dst == "a,b");

    dst.clear();
    csv_append_field(dst, "a\tb", 3, '\t');
    assert(dst == "\"a\tb\"");

    // Round 1 & Round 4 regressions (F-03, P0-1): packed-struct aggregate binary
    // literals (both unsized 'b{...} and sized N'b{...}) must be preserved verbatim
    // across Bin, Hex, and Dec and RFC-4180 escaped in CSV.
    for (TableValueFormat fmt :
         {TableValueFormat::Bin, TableValueFormat::Hex, TableValueFormat::Dec}) {
        assert(fmt_val("'b{0101,0011}", fmt) == "{0101,0011}");
        assert(fmt_val("'b{01011010,0011}", fmt) == "{01011010,0011}");
        assert(fmt_val("16'b{0101,0011}", fmt) == "{0101,0011}");
        assert(fmt_val("8'B{01X0,00Z1}", fmt) == "{01x0,00z1}");
    }
    assert(fmt_val("8'b0101_1010", TableValueFormat::Hex) == "5a");
    assert(fmt_val("8'b0101_1010", TableValueFormat::Dec) == "90");
    std::string agg = fmt_val("16'b{0101,0011}", TableValueFormat::Hex);
    dst.clear();
    csv_append_field(dst, agg.data(), agg.size(), ',');
    assert(dst == "\"{0101,0011}\"");
    dst.clear();
    csv_append_field(dst, agg.data(), agg.size(), '\t');
    assert(dst == "{0101,0011}");
}

int main() {
    test_hex_formatting();
    test_bin_and_dec_formatting();
    test_time_scale_formatting();
    test_csv_escaping();
    std::cout << "test_streaming_table_exporter: ALL PASSED\n";
    return 0;
}
