#pragma once

#include <string>
#include <vector>

namespace xcov {

/// One object entry parsed from a VCS exclusion file (Format Version 2).
///
/// `object_line`/`object_kind` remain the raw EL locator for diagnostics.
/// The structured fields below are what the CSV exporter consumes, because
/// EL v2 does not expose an annotation/reason query API.
struct ElEntry {
    std::string section_kind;   // "INSTANCE", "MODULE", or "TEST"
    std::string section_name;   // instance path, module name, or empty
    std::string object_line;    // raw object line, e.g. `Block 18 "cs" "src"`
    std::string object_kind;    // Block/Toggle/.../coveritem/bins/container
    std::string annotation;     // ANNOTATION attached to this entry
    int line_number = 0;
    std::string source_path;    // EL file this entry was loaded from
    std::string checksum;       // CHECKSUM section owning this entry

    // Structured CSV locator. `line` is deliberately not stored here: EL v2
    // does not carry source line numbers for Block entries, and putting the
    // raw object line into the CSV `line` column is the bug this replaces.
    std::string metric;         // line/toggle/branch/condition/fsm/assert/
                                // functional/container
    std::string object;         // code object locator
    std::string bin;            // code transition or functional bin
    std::string assertion_name;
    std::string assertion_kind;

    // Functional / container identity. `covergroup` may initially hold a
    // covergroup_instance path and is resolved to the definition by the
    // exporter when a synthetic `covergroup` section is present.
    std::string scope;
    std::string covergroup;
    std::string item;           // coverpoint/cross name
    std::string target_kind;    // instance/covergroup/coverpoint/cross
    std::string expansion_root;

    bool definition_level = false;   // synthetic `covergroup` section
    bool structural_header = false;  // not a CSV row (e.g. Fsm/coveritem)
    bool reason_required = true;     // participates in el_reason_unknown
};

struct ElDocument {
    std::vector<ElEntry> entries;
    std::string checksum;       // last CHECKSUM line
};

/// Parse an exclusion file; throws Error("EL_PARSE_FAILED") with line context.
ElDocument parse_el(const std::string& path);

/// Render one raw annotation value with the EL escaping rules.
std::string escape_el_text(const std::string& value);

} // namespace xcov
