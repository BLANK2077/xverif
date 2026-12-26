#include "waveform/axi/axi_attribute_facts.h"
#include "waveform/common/security_state.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

int failures = 0;

void expect(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

void test_attribute_bits() {
    using xdebug_waveform::AttributeState;
    using xdebug_waveform::attribute_from_bit;
    expect(attribute_from_bit("5", true, 0) == AttributeState::Yes,
           "PROT[0] privileged bit");
    expect(attribute_from_bit("5", true, 1) == AttributeState::No,
           "PROT[1] secure bit");
    expect(attribute_from_bit("0", true, 2) == AttributeState::No,
           "PROT[2] data bit");
    expect(attribute_from_bit("4", true, 2) == AttributeState::Yes,
           "PROT[2] instruction bit");
    expect(attribute_from_bit("1", true, 3) == AttributeState::No,
           "unset high bit reads as zero");
    expect(attribute_from_bit("f", true, 3) == AttributeState::Yes,
           "set high bit reads as one");
    expect(attribute_from_bit("x", true, 0) == AttributeState::Unknown,
           "X value is unknown");
    expect(attribute_from_bit("0", false, 0) == AttributeState::Unknown,
           "absent signal is unknown");
    expect(attribute_from_bit("", true, 0) == AttributeState::Unknown,
           "empty value is unknown");
    expect(std::string(xdebug_waveform::attribute_state_text(
               AttributeState::Yes)) == "true",
           "true text");
}

void test_security_from_bit() {
    using xdebug_waveform::SecurityState;
    using xdebug_waveform::security_from_bit;
    expect(security_from_bit("2", true, 1) == SecurityState::NonSecure,
           "AXI PROT[1]=1 is non-secure");
    expect(security_from_bit("0", true, 1) == SecurityState::Secure,
           "AXI PROT[1]=0 is secure");
    expect(security_from_bit("z", true, 1) == SecurityState::Unknown,
           "Z is unknown");
    expect(security_from_bit("0", false, 1) == SecurityState::Unknown,
           "absent signal is unknown");
}

void test_protocol_facts() {
    using xdebug_waveform::axi_protocol_facts;
    auto aligned = axi_protocol_facts("1000", "0", "3", 64);
    expect(aligned.has_crosses_4kb && !aligned.crosses_4kb,
           "8-byte burst inside one 4KB page");
    expect(aligned.has_is_narrow && !aligned.is_narrow,
           "64-bit transfer on a 64-bit bus is not narrow");
    expect(aligned.has_is_unaligned && !aligned.is_unaligned,
           "aligned address");

    auto crossing = axi_protocol_facts("1ff8", "1", "3", 64);
    expect(crossing.has_crosses_4kb && crossing.crosses_4kb,
           "two beats over a 4KB boundary cross");

    auto unaligned = axi_protocol_facts("1004", "0", "3", 64);
    expect(unaligned.has_is_unaligned && unaligned.is_unaligned,
           "8-byte transfer at +4 is unaligned");

    auto narrow = axi_protocol_facts("1000", "0", "0", 128);
    expect(narrow.has_is_narrow && narrow.is_narrow,
           "1-byte transfer on a 128-bit bus is narrow");

    auto unknown_addr = axi_protocol_facts("x", "0", "3", 64);
    expect(!unknown_addr.has_crosses_4kb && !unknown_addr.has_is_unaligned &&
               !unknown_addr.has_is_narrow,
           "X address publishes no facts");

    auto unknown_len = axi_protocol_facts("1000", "z", "3", 64);
    expect(!unknown_len.has_crosses_4kb, "X length publishes no facts");

    auto wide_size_128 = axi_protocol_facts("1000", "0", "7", 1024);
    expect(wide_size_128.has_crosses_4kb && !wide_size_128.crosses_4kb,
           "AxSIZE=7 (128B) is valid in AXI4");

    auto wide_size = axi_protocol_facts("1000", "0", "8", 64);
    expect(!wide_size.has_crosses_4kb, "AxSIZE above 128B is rejected");

    auto unaligned_single = axi_protocol_facts("ffe", "0", "2", 32, "1");
    expect(unaligned_single.has_crosses_4kb && !unaligned_single.crosses_4kb,
           "unaligned single 4B beat at 0xffe stays within 4KB page");

    auto fixed_burst = axi_protocol_facts("ffc", "3", "2", 32, "0");
    expect(fixed_burst.has_crosses_4kb && !fixed_burst.crosses_4kb,
           "FIXED burst never crosses 4KB");

    auto wrap_burst = axi_protocol_facts("ffc", "3", "2", 32, "2");
    expect(wrap_burst.has_crosses_4kb && !wrap_burst.crosses_4kb,
           "WRAP burst stays inside aligned wrap boundary");
}

}  // namespace

int main() {
    test_attribute_bits();
    test_security_from_bit();
    test_protocol_facts();
    if (failures != 0) {
        std::fprintf(stderr, "%d assertion(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    std::printf("test_axi_attributes: all checks passed\n");
    return EXIT_SUCCESS;
}
