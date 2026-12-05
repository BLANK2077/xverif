#pragma once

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
