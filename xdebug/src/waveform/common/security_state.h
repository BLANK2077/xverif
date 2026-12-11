#pragma once

#include <cstdint>
#include <string>

namespace xdebug_waveform {

// Secure/non-secure state derived from a protocol attribute bit.
//
// APB uses PPROT[0] and AHB uses HNONSEC; both encode 0 = secure and
// 1 = non-secure. An unavailable or X/Z bit is reported as Unknown instead of
// being guessed, so statistics can surface it as unresolved.
enum class SecurityState {
    Secure,
    NonSecure,
    Unknown,
};

inline int hex_digit_value(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

inline SecurityState security_from_lsb(const std::string& raw, bool present) {
    if (!present || raw.empty()) return SecurityState::Unknown;
    const int value = hex_digit_value(raw.back());
    if (value < 0) return SecurityState::Unknown;
    return (value & 1) != 0 ? SecurityState::NonSecure
                            : SecurityState::Secure;
}

// Derive the security state from an explicit bit of a raw FSDB hex value.
// Some VIP interfaces expose the secure/non-secure attribute on a bit other
// than bit 0, so the bit index is part of the protocol configuration.
inline SecurityState security_from_bit(const std::string& raw, bool present,
                                       int bit) {
    if (!present || raw.empty() || bit < 0 || bit > 63) {
        return SecurityState::Unknown;
    }
    unsigned long long value = 0;
    bool unknown = false;
    for (char ch : raw) {
        const int digit = hex_digit_value(ch);
        if (digit < 0) {
            unknown = true;
            break;
        }
        value = (value << 4) | static_cast<unsigned long long>(digit);
    }
    if (unknown) return SecurityState::Unknown;
    return ((value >> bit) & 1ULL) != 0 ? SecurityState::NonSecure
                                       : SecurityState::Secure;
}

// Three-valued attribute answer. Unknown means the attribute could not be
// determined (signal absent, X/Z, or an out-of-range bit).
enum class AttributeState { Unknown, No, Yes };

inline std::string raw_hex_to_value(const std::string& raw) {
    // Normalise an FSDB raw hex string to a lowercase hex digit string without
    // leading zeros, or return an empty string when it contains X/Z.
    std::string digits;
    for (char ch : raw) {
        if (hex_digit_value(ch) < 0) return std::string();
        digits.push_back(ch);
    }
    while (digits.size() > 1 && digits.front() == '0') digits.erase(digits.begin());
    return digits;
}

inline AttributeState attribute_from_bit(const std::string& raw, bool present,
                                         int bit) {
    if (!present || bit < 0) return AttributeState::Unknown;
    const std::string digits = raw_hex_to_value(raw);
    if (digits.empty()) return AttributeState::Unknown;
    const int last_index = static_cast<int>(digits.size()) - 1;
    const int nibble_index = last_index - bit / 4;
    if (nibble_index < 0) return AttributeState::No;
    const int value = hex_digit_value(digits[static_cast<size_t>(nibble_index)]);
    if (value < 0) return AttributeState::Unknown;
    return ((value >> (bit % 4)) & 1) != 0 ? AttributeState::Yes
                                           : AttributeState::No;
}

// Parse a hex raw string into an unsigned value. Returns false on X/Z or
// overflow beyond 64 bits.
inline bool raw_hex_to_uint64(const std::string& raw, uint64_t& out) {
    const std::string digits = raw_hex_to_value(raw);
    if (digits.empty()) return false;
    uint64_t value = 0;
    for (char ch : digits) {
        const int digit = hex_digit_value(ch);
        if (digit < 0) return false;
        if (value > (UINT64_MAX >> 4)) return false;
        value = (value << 4) | static_cast<uint64_t>(digit);
    }
    out = value;
    return true;
}

inline const char* attribute_state_text(AttributeState state) {
    switch (state) {
        case AttributeState::No:
            return "false";
        case AttributeState::Yes:
            return "true";
        default:
            return "unknown";
    }
}

inline const char* security_state_text(SecurityState state) {
    switch (state) {
        case SecurityState::Secure:
            return "secure";
        case SecurityState::NonSecure:
            return "non_secure";
        default:
            return "unknown";
    }
}

}  // namespace xdebug_waveform
