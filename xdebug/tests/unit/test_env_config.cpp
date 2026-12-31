#include "common/env_config.h"
#include "session/transport_timeout.h"

#include <cassert>
#include <cstdlib>
#include <string>

namespace {

void reset_env() {
    unsetenv("XDEBUG_TRACE_SOURCE_CONTEXT_LINES");
    unsetenv("XDEBUG_TRACE_SOURCE_MERGE_THRESHOLD_LINES");
    unsetenv("XDEBUG_DEBUG");
    unsetenv("XDEBUG_SESSION_START_TIMEOUT_SEC");
    unsetenv("XDEBUG_FILE_TRANSPORT_TIMEOUT_MS");
    unsetenv("XDEBUG_NPI_VC_CACHE_MAX_BYTES");
    unsetenv("XDEBUG_ANALYSIS_CACHE_MAX_BYTES");
    unsetenv("XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES");
    unsetenv("XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES");
}

} // namespace

int main() {
    reset_env();

    assert(xdebug_core::xdebug_trace_source_context_lines() == 3);
    assert(xdebug_core::xdebug_trace_source_merge_threshold_lines() == 10);
    assert(!xdebug_core::xdebug_debug_enabled());

    assert(setenv("XDEBUG_TRACE_SOURCE_CONTEXT_LINES", "2", 1) == 0);
    assert(setenv("XDEBUG_TRACE_SOURCE_MERGE_THRESHOLD_LINES", "6", 1) == 0);
    assert(xdebug_core::xdebug_trace_source_context_lines() == 2);
    assert(xdebug_core::xdebug_trace_source_merge_threshold_lines() == 6);

    assert(setenv("XDEBUG_DEBUG", "on", 1) == 0);
    assert(xdebug_core::xdebug_debug_enabled());
    assert(setenv("XDEBUG_DEBUG", "off", 1) == 0);
    assert(!xdebug_core::xdebug_debug_enabled());

    int value = 0;
    std::string error;
    assert(setenv("XDEBUG_SESSION_START_TIMEOUT_SEC", "11", 1) == 0);
    assert(xdebug_core::env_int("XDEBUG_SESSION_START_TIMEOUT_SEC", 300, 1, 1000, value, error));
    assert(value == 11);

    assert(setenv("XDEBUG_SESSION_START_TIMEOUT_SEC", "0", 1) == 0);
    error.clear();
    assert(!xdebug_core::env_int("XDEBUG_SESSION_START_TIMEOUT_SEC", 300, 1, 1000, value, error));
    assert(error.find("XDEBUG_SESSION_START_TIMEOUT_SEC") != std::string::npos);

    assert(setenv("XDEBUG_SESSION_START_TIMEOUT_SEC", "abc", 1) == 0);
    error.clear();
    assert(!xdebug_core::env_int("XDEBUG_SESSION_START_TIMEOUT_SEC", 300, 1, 1000, value, error));
    assert(error.find("XDEBUG_SESSION_START_TIMEOUT_SEC") != std::string::npos);

    assert(xdebug_core::file_transport_request_timeout_ms() == 300000);
    assert(xdebug_core::effective_file_transport_request_timeout_ms(
               xdebug_core::TransportTimeoutOverrideMs()) == 300000);
    assert(setenv("XDEBUG_FILE_TRANSPORT_TIMEOUT_MS", "42000", 1) == 0);
    assert(xdebug_core::file_transport_request_timeout_ms() == 42000);
    assert(xdebug_core::effective_file_transport_request_timeout_ms(
               xdebug_core::TransportTimeoutOverrideMs()) == 42000);
    assert(xdebug_core::effective_file_transport_request_timeout_ms(
               xdebug_core::TransportTimeoutOverrideMs(17)) == 17);

    long long vc_max_bytes = -1;
    error.clear();
    assert(xdebug_core::xdebug_npi_vc_cache_max_bytes(vc_max_bytes, error));
    assert(vc_max_bytes == 64LL * 1024LL * 1024LL);
    assert(setenv("XDEBUG_NPI_VC_CACHE_MAX_BYTES", "0", 1) == 0);
    assert(xdebug_core::xdebug_npi_vc_cache_max_bytes(vc_max_bytes, error));
    assert(vc_max_bytes == 0LL);
    assert(setenv("XDEBUG_NPI_VC_CACHE_MAX_BYTES", "134217728", 1) == 0);
    assert(xdebug_core::xdebug_npi_vc_cache_max_bytes(vc_max_bytes, error));
    assert(vc_max_bytes == 134217728LL);
    assert(setenv("XDEBUG_NPI_VC_CACHE_MAX_BYTES", "274877906944", 1) == 0);
    assert(xdebug_core::xdebug_npi_vc_cache_max_bytes(vc_max_bytes, error));
    assert(vc_max_bytes == 256LL * 1024LL * 1024LL * 1024LL);
    const char* invalid_vc_values[] = {
        "",
        " ",
        " 64",
        "\t0",
        "64 ",
        "+64",
        "-1",
        "abc",
        "64MB",
        "274877906945",
        "99999999999999999999999999",
    };
    for (const char* invalid : invalid_vc_values) {
        assert(setenv("XDEBUG_NPI_VC_CACHE_MAX_BYTES", invalid, 1) == 0);
        error.clear();
        assert(!xdebug_core::xdebug_npi_vc_cache_max_bytes(vc_max_bytes, error));
        assert(error.find("XDEBUG_NPI_VC_CACHE_MAX_BYTES") != std::string::npos);
    }

    long long analysis_soft = -1;
    long long analysis_hard = -1;
    long long clock_edge_max = -1;
    unsetenv("XDEBUG_ANALYSIS_CACHE_MAX_BYTES");
    unsetenv("XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES");
    unsetenv("XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES");
    assert(xdebug_core::xdebug_analysis_cache_max_bytes(analysis_soft, error));
    assert(analysis_soft == 1024LL * 1024LL * 1024LL);
    assert(xdebug_core::xdebug_analysis_cache_hard_max_bytes(analysis_hard, error));
    assert(analysis_hard == 2LL * 1024LL * 1024LL * 1024LL);
    assert(xdebug_core::xdebug_clock_edge_cache_max_bytes(clock_edge_max, error));
    assert(clock_edge_max == 64LL * 1024LL * 1024LL);

    assert(setenv("XDEBUG_ANALYSIS_CACHE_MAX_BYTES", "274877906944", 1) == 0);
    assert(xdebug_core::xdebug_analysis_cache_max_bytes(analysis_soft, error));
    assert(analysis_soft == 256LL * 1024LL * 1024LL * 1024LL);
    assert(setenv("XDEBUG_ANALYSIS_CACHE_MAX_BYTES", "274877906945", 1) == 0);
    assert(!xdebug_core::xdebug_analysis_cache_max_bytes(analysis_soft, error));

    assert(setenv("XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES", "0", 1) == 0);
    assert(!xdebug_core::xdebug_analysis_cache_hard_max_bytes(analysis_hard, error));
    assert(setenv("XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES", "274877906944", 1) == 0);
    assert(xdebug_core::xdebug_analysis_cache_hard_max_bytes(analysis_hard, error));
    assert(analysis_hard == 256LL * 1024LL * 1024LL * 1024LL);
    assert(setenv("XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES", "274877906945", 1) == 0);
    assert(!xdebug_core::xdebug_analysis_cache_hard_max_bytes(analysis_hard, error));

    assert(setenv("XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES", "0", 1) == 0);
    assert(xdebug_core::xdebug_clock_edge_cache_max_bytes(clock_edge_max, error));
    assert(clock_edge_max == 0LL);
    assert(setenv("XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES", "274877906944", 1) == 0);
    assert(xdebug_core::xdebug_clock_edge_cache_max_bytes(clock_edge_max, error));
    assert(clock_edge_max == 256LL * 1024LL * 1024LL * 1024LL);
    assert(setenv("XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES", "274877906945", 1) == 0);
    assert(!xdebug_core::xdebug_clock_edge_cache_max_bytes(clock_edge_max, error));

    reset_env();
    return 0;
}
