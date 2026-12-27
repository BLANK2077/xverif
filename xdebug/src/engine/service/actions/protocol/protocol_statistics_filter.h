#pragma once

#include "json.hpp"
#include "waveform/common/security_state.h"
#include "waveform/filter/value_filter.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace xdebug_design {

using Json = nlohmann::ordered_json;

enum class StatisticsDirection { All, Read, Write };
enum class StatisticsSecurity { All, Secure, NonSecure };
enum class StatisticsAttribute { All, Yes, No };
enum class StatisticsAddressMode { None, Exact, Range, Mask };
enum class StatisticsMatch { No, Yes, Unresolved };

struct StatisticsFilterError {
    std::string invalid_arg;
    std::string message;
    std::string expected;
};

struct StatisticsFilter {
    StatisticsDirection direction = StatisticsDirection::All;
    StatisticsSecurity security = StatisticsSecurity::All;
    StatisticsAttribute exclusive = StatisticsAttribute::All;
    StatisticsAttribute cacheable = StatisticsAttribute::All;
    StatisticsAddressMode address_mode = StatisticsAddressMode::None;
    std::vector<uint64_t> ids;
    std::vector<uint64_t> address_values;
    uint64_t address_begin = 0;
    uint64_t address_end = 0;
    uint64_t address_value = 0;
    uint64_t address_mask = 0;
    bool has_ids = false;
    bool has_security = false;
    bool has_exclusive = false;
    bool has_cacheable = false;
    bool filter_applied = false;
    xdebug_waveform::ValueFilter id_filter;
    xdebug_waveform::ValueFilter address_filter;
};

struct StatisticsTransactionView {
    bool is_write = false;
    std::string address;
    std::string id;
    xdebug_waveform::SecurityState security =
        xdebug_waveform::SecurityState::Unknown;
    xdebug_waveform::AttributeState exclusive =
        xdebug_waveform::AttributeState::Unknown;
    xdebug_waveform::AttributeState cacheable =
        xdebug_waveform::AttributeState::Unknown;
    int address_width = 0;
    int id_width = 0;
    StatisticsTransactionView(
        bool write, std::string transaction_address, std::string transaction_id,
        xdebug_waveform::SecurityState transaction_security =
            xdebug_waveform::SecurityState::Unknown,
        xdebug_waveform::AttributeState transaction_exclusive =
            xdebug_waveform::AttributeState::Unknown,
        xdebug_waveform::AttributeState transaction_cacheable =
            xdebug_waveform::AttributeState::Unknown,
        int transaction_address_width = 0,
        int transaction_id_width = 0)
        : is_write(write), address(std::move(transaction_address)),
          id(std::move(transaction_id)), security(transaction_security),
          exclusive(transaction_exclusive), cacheable(transaction_cacheable),
          address_width(transaction_address_width),
          id_width(transaction_id_width) {}
};

bool parse_statistics_filter(const Json& args, bool allow_ids,
                             StatisticsFilter& out,
                             StatisticsFilterError& error,
                             bool allow_security = false,
                             bool allow_axi_attributes = false);
StatisticsMatch match_statistics_transaction(
    const StatisticsFilter& filter,
    const StatisticsTransactionView& transaction);
Json statistics_filter_json(const StatisticsFilter& filter, bool include_ids,
                            int address_width, int id_width = 0);
std::string statistics_ids_xout(const Json& ids);
const char* statistics_unresolved_note();
std::string render_statistics_xout(const std::string& action,
                                   const Json& response);

}  // namespace xdebug_design
