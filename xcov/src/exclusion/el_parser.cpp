#include "exclusion/el_parser.h"

#include "core/errors.h"
#include "core/fs.h"

#include <cctype>
#include <sstream>

namespace xcov {

namespace {

std::string trim(const std::string& text) {
    std::size_t start = 0;
    std::size_t end = text.size();
    while (start < end && std::isspace(static_cast<unsigned char>(text[start]))) ++start;
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return text.substr(start, end - start);
}

bool parse_quoted(const std::string& text, std::size_t pos, std::string* out,
                  std::size_t* next) {
    if (pos >= text.size() || text[pos] != '"') return false;
    std::string value;
    std::size_t index = pos + 1;
    while (index < text.size()) {
        const char ch = text[index];
        if (ch == '\\' && index + 1 < text.size()) {
            const char escaped = text[index + 1];
            switch (escaped) {
                case 'n': value.push_back('\n'); break;
                case 't': value.push_back('\t'); break;
                case 'r': value.push_back('\r'); break;
                default: value.push_back(escaped); break;
            }
            index += 2;
            continue;
        }
        if (ch == '"') {
            *out = value;
            *next = index + 1;
            return true;
        }
        value.push_back(ch);
        ++index;
    }
    return false;
}

std::string first_token(const std::string& text) {
    std::size_t end = 0;
    while (end < text.size() && std::isspace(static_cast<unsigned char>(text[end]))) {
        ++end;
    }
    const std::size_t start = end;
    while (end < text.size() && !std::isspace(static_cast<unsigned char>(text[end]))) {
        ++end;
    }
    return text.substr(start, end - start);
}

std::vector<std::string> split_tokens(const std::string& text) {
    std::vector<std::string> out;
    std::size_t index = 0;
    while (index < text.size()) {
        while (index < text.size() &&
               std::isspace(static_cast<unsigned char>(text[index]))) {
            ++index;
        }
        if (index >= text.size()) break;
        if (text[index] == '"') {
            const std::size_t start = index;
            std::string value;
            std::size_t next = 0;
            if (parse_quoted(text, index, &value, &next)) {
                // Keep the original token (including escapes); unquote()
                // decodes exactly once so signatures containing quotes
                // survive tokenization.
                out.push_back(text.substr(start, next - start));
                index = next;
                continue;
            }
        }
        const std::size_t start = index;
        while (index < text.size() &&
               !std::isspace(static_cast<unsigned char>(text[index]))) {
            ++index;
        }
        out.push_back(text.substr(start, index - start));
    }
    return out;
}

std::string unquote(const std::string& token) {
    if (token.size() >= 2 && token.front() == '"' && token.back() == '"') {
        std::string value;
        std::size_t next = 0;
        if (parse_quoted(token, 0, &value, &next)) return value;
    }
    return token;
}

bool is_quoted(const std::string& token) {
    return token.size() >= 2 && token.front() == '"' && token.back() == '"';
}

// Read an ANNOTATION value, allowing the quoted string to span lines.
std::string read_annotation(const std::vector<std::string>& lines,
                            std::size_t start_line, std::size_t quote_pos,
                            std::size_t* end_line) {
    std::string buffer = lines[start_line].substr(quote_pos);
    std::size_t line = start_line;
    while (true) {
        std::string value;
        std::size_t next = 0;
        if (parse_quoted(buffer, 0, &value, &next)) {
            *end_line = line;
            return value;
        }
        ++line;
        if (line >= lines.size()) {
            throw Error("EL_PARSE_FAILED", "unterminated ANNOTATION string");
        }
        buffer.push_back('\n');
        buffer += lines[line];
    }
}

std::string take_annotation(std::string* pending, const std::string& block) {
    std::string value = *pending;
    pending->clear();
    if (value.empty()) value = block;
    return value;
}

std::string join_annotation(const std::string& existing,
                            const std::string& value) {
    if (existing.empty()) return value;
    return existing + "\n" + value;
}

bool numeric_checksum(const std::string& text) {
    if (text.empty()) return false;
    for (char ch : text) {
        if (!std::isdigit(static_cast<unsigned char>(ch)) && ch != ' ') {
            return false;
        }
    }
    return true;
}

} // namespace

std::string escape_el_text(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        if (ch == '"' || ch == '\\') out.push_back('\\');
        out.push_back(ch);
    }
    return out;
}

ElDocument parse_el(const std::string& path) {
    const std::string text = read_file(path);
    std::vector<std::string> lines;
    {
        std::istringstream stream(text);
        std::string line;
        while (std::getline(stream, line)) lines.push_back(line);
    }

    ElDocument document;
    std::string pending_annotation;
    std::string block_annotation;
    std::string section_kind;
    std::string section_name;
    std::string section_annotation;
    std::string checksum;
    std::size_t section_object_count = 0;

    // Code context.
    std::string last_block_annotation;
    std::string last_block_checksum;
    std::string last_block_section_kind;
    std::string last_block_section_name;
    bool last_object_was_block = false;

    // FSM context.
    std::string fsm_name;
    std::string fsm_annotation;

    // Functional context.
    std::string cg_def;
    std::string cg_instance;
    std::string item_name;
    std::string item_annotation;
    std::string header_annotation;
    bool definition_level = false;

    auto flush_section = [&]() {
        if (section_kind == "INSTANCE" && !section_name.empty() &&
            section_object_count == 0) {
            ElEntry entry;
            entry.section_kind = section_kind;
            entry.section_name = section_name;
            entry.object_kind = "container";
            entry.metric = "container";
            entry.target_kind = "instance";
            entry.scope = section_name;
            entry.expansion_root = section_name;
            entry.annotation = section_annotation;
            entry.checksum = checksum;
            entry.reason_required = true;
            document.entries.push_back(entry);
        }
        section_annotation.clear();
    };

    auto reset_metric_context = [&]() {
        last_block_annotation.clear();
        last_block_checksum.clear();
        last_block_section_kind.clear();
        last_block_section_name.clear();
        last_object_was_block = false;
        fsm_name.clear();
        fsm_annotation.clear();
        cg_def.clear();
        cg_instance.clear();
        item_name.clear();
        item_annotation.clear();
        header_annotation.clear();
        definition_level = false;
    };

    std::size_t index = 0;
    while (index < lines.size()) {
        const std::string& raw = lines[index];
        const std::string stripped = trim(raw);
        const int line_number = static_cast<int>(index) + 1;
        if (stripped.empty()) {
            ++index;
            continue;
        }
        if (stripped.rfind("//", 0) == 0) {
            ++index;
            continue;
        }
        if (stripped.rfind("ANNOTATION_BEGIN:", 0) == 0) {
            const std::size_t quote = raw.find('"');
            if (quote == std::string::npos) {
                throw Error("EL_PARSE_FAILED", "malformed ANNOTATION_BEGIN line",
                            {{"path", path}, {"line", line_number}});
            }
            std::size_t end_line = 0;
            try {
                block_annotation =
                    read_annotation(lines, index, quote, &end_line);
            } catch (const Error&) {
                throw Error("EL_PARSE_FAILED",
                            "unterminated ANNOTATION_BEGIN string",
                            {{"path", path}, {"line", line_number}});
            }
            index = end_line + 1;
            continue;
        }
        if (stripped == "ANNOTATION_END") {
            block_annotation.clear();
            ++index;
            continue;
        }
        if (stripped.rfind("ANNOTATION:", 0) == 0) {
            const std::size_t quote = raw.find('"');
            if (quote == std::string::npos) {
                throw Error("EL_PARSE_FAILED", "malformed ANNOTATION line",
                            {{"path", path}, {"line", line_number}});
            }
            std::size_t end_line = 0;
            std::string value;
            try {
                value = read_annotation(lines, index, quote, &end_line);
            } catch (const Error&) {
                throw Error("EL_PARSE_FAILED", "unterminated ANNOTATION string",
                            {{"path", path}, {"line", line_number}});
            }
            pending_annotation = join_annotation(pending_annotation, value);
            index = end_line + 1;
            continue;
        }
        if (stripped.rfind("CHECKSUM:", 0) == 0) {
            flush_section();
            const std::size_t quote = stripped.find('"');
            if (quote != std::string::npos) {
                std::string value;
                std::size_t next = 0;
                if (parse_quoted(stripped, quote, &value, &next)) {
                    checksum = value;
                }
            }
            section_kind.clear();
            section_name.clear();
            pending_annotation.clear();
            section_object_count = 0;
            reset_metric_context();
            ++index;
            continue;
        }
        if (stripped.rfind("INSTANCE:", 0) == 0 ||
            stripped.rfind("MODULE:", 0) == 0) {
            flush_section();
            const bool instance = stripped.rfind("INSTANCE:", 0) == 0;
            section_kind = instance ? "INSTANCE" : "MODULE";
            const std::string rest = trim(stripped.substr(instance ? 9 : 7));
            section_name = unquote(rest);
            section_annotation = pending_annotation;
            pending_annotation.clear();
            section_object_count = 0;
            reset_metric_context();
            ++index;
            continue;
        }

        const std::string kind = first_token(stripped);
        const std::string rest = trim(stripped.substr(kind.size()));
        if (kind == "covergroup" || kind == "covergroup_instance") {
            const std::vector<std::string> tokens = split_tokens(rest);
            const std::string name = tokens.empty() ? std::string() : unquote(tokens[0]);
            header_annotation = take_annotation(&pending_annotation, block_annotation);
            if (kind == "covergroup") {
                cg_def = name;
                cg_instance.clear();
                definition_level = true;
            } else {
                cg_instance = name;
                cg_def.clear();
                definition_level = false;
            }
            item_name.clear();
            item_annotation.clear();
            ElEntry entry;
            entry.section_kind = section_kind.empty() ? "TEST" : section_kind;
            entry.section_name = section_name;
            entry.object_kind = kind;
            entry.object_line = stripped;
            entry.metric = "functional";
            entry.annotation = header_annotation;
            entry.checksum = checksum;
            entry.line_number = line_number;
            entry.covergroup = name;
            entry.definition_level = definition_level;
            entry.structural_header = true;
            entry.reason_required = false;
            document.entries.push_back(entry);
            ++index;
            continue;
        }
        if (kind == "coveritem") {
            const std::vector<std::string> tokens = split_tokens(rest);
            item_name = tokens.empty() ? std::string() : unquote(tokens[0]);
            const std::string own =
                take_annotation(&pending_annotation, block_annotation);
            item_annotation = own.empty() ? header_annotation : own;
            ElEntry entry;
            entry.section_kind = section_kind.empty() ? "TEST" : section_kind;
            entry.section_name = section_name;
            entry.object_kind = "coveritem";
            entry.object_line = stripped;
            entry.metric = "functional";
            entry.annotation = item_annotation;
            entry.checksum = checksum;
            entry.line_number = line_number;
            entry.covergroup = cg_def.empty() ? cg_instance : cg_def;
            entry.item = item_name;
            entry.definition_level = definition_level;
            entry.reason_required = item_annotation.empty();
            document.entries.push_back(entry);
            ++section_object_count;
            last_object_was_block = false;
            ++index;
            continue;
        }
        if (kind == "bins") {
            std::string bin_value = rest;
            if (!rest.empty() && rest.front() == '"') {
                std::vector<std::string> tokens = split_tokens(rest);
                if (!tokens.empty()) bin_value = unquote(tokens[0]);
            }
            const std::string own =
                take_annotation(&pending_annotation, block_annotation);
            const bool covered_by_item = !item_annotation.empty();
            ElEntry entry;
            entry.section_kind = section_kind.empty() ? "TEST" : section_kind;
            entry.section_name = section_name;
            entry.object_kind = "bins";
            entry.object_line = stripped;
            entry.metric = "functional";
            entry.annotation = own;
            entry.checksum = checksum;
            entry.line_number = line_number;
            entry.covergroup = cg_def.empty() ? cg_instance : cg_def;
            entry.item = item_name;
            entry.bin = bin_value;
            entry.definition_level = definition_level;
            entry.reason_required = own.empty() && !covered_by_item;
            entry.structural_header = own.empty() && covered_by_item;
            document.entries.push_back(entry);
            ++section_object_count;
            last_object_was_block = false;
            ++index;
            continue;
        }
        if (kind == "Fsm") {
            const std::vector<std::string> tokens = split_tokens(rest);
            fsm_name = tokens.empty() ? std::string() : unquote(tokens[0]);
            fsm_annotation = take_annotation(&pending_annotation, block_annotation);
            ElEntry entry;
            entry.section_kind = section_kind.empty() ? "TEST" : section_kind;
            entry.section_name = section_name;
            entry.object_kind = "Fsm";
            entry.object_line = stripped;
            entry.metric = "fsm";
            entry.object = fsm_name;
            entry.annotation = fsm_annotation;
            entry.checksum = checksum;
            entry.line_number = line_number;
            entry.reason_required = true;
            document.entries.push_back(entry);
            ++section_object_count;
            last_object_was_block = false;
            ++index;
            continue;
        }
        if (kind == "State" || kind == "Transition") {
            const std::vector<std::string> tokens = split_tokens(rest);
            const std::string name = tokens.empty() ? std::string() : unquote(tokens[0]);
            std::string value;
            if (tokens.size() > 1) value = unquote(tokens[1]);
            const std::string own =
                take_annotation(&pending_annotation, block_annotation);
            ElEntry entry;
            entry.section_kind = section_kind.empty() ? "TEST" : section_kind;
            entry.section_name = section_name;
            entry.object_kind = kind;
            entry.object_line = stripped;
            entry.metric = "fsm";
            entry.object = kind == "State"
                               ? (fsm_name.empty() ? name : fsm_name + ".states." + name)
                               : (fsm_name.empty() ? name : fsm_name + ".transition." + name);
            entry.bin = value;
            entry.annotation = own;
            entry.checksum = checksum;
            entry.line_number = line_number;
            entry.structural_header = own.empty() && !fsm_annotation.empty();
            entry.reason_required = own.empty() && fsm_annotation.empty();
            document.entries.push_back(entry);
            ++section_object_count;
            last_object_was_block = false;
            ++index;
            continue;
        }
        if (kind == "Assert") {
            const std::string own =
                take_annotation(&pending_annotation, block_annotation);
            std::string name = rest;
            std::string assertion_kind = "assertion";
            const std::size_t close = rest.rfind('"');
            if (close != std::string::npos && close > 0) {
                const std::size_t open = rest.rfind('"', close - 1);
                if (open != std::string::npos) {
                    std::string value;
                    std::size_t next = 0;
                    if (parse_quoted(rest, open, &value, &next)) {
                        assertion_kind = value;
                        name = trim(rest.substr(0, open));
                    }
                }
            }
            if (name.size() >= 2 && name.front() == '"' && name.back() == '"') {
                name = unquote(name);
            }
            ElEntry entry;
            entry.section_kind = section_kind.empty() ? "TEST" : section_kind;
            entry.section_name = section_name;
            entry.object_kind = "Assert";
            entry.object_line = stripped;
            entry.metric = "assert";
            entry.assertion_name = name;
            entry.assertion_kind = assertion_kind;
            entry.annotation = own;
            entry.checksum = checksum;
            entry.line_number = line_number;
            document.entries.push_back(entry);
            ++section_object_count;
            last_object_was_block = false;
            ++index;
            continue;
        }
        if (kind == "Block" || kind == "Toggle" || kind == "Branch" ||
            kind == "Condition") {
            const std::vector<std::string> tokens = split_tokens(rest);
            const std::string own =
                take_annotation(&pending_annotation, block_annotation);
            ElEntry entry;
            entry.section_kind = section_kind.empty() ? "TEST" : section_kind;
            entry.section_name = section_name;
            entry.object_kind = kind;
            entry.object_line = stripped;
            entry.checksum = checksum;
            entry.line_number = line_number;
            entry.annotation = own;

            if (kind == "Block") {
                const std::string id = tokens.empty() ? std::string() : tokens[0];
                const std::string block_checksum =
                    tokens.size() > 1 ? unquote(tokens[1]) : std::string();
                const std::string signature =
                    tokens.size() > 2 ? unquote(tokens[2]) : std::string();
                entry.metric = "line";
                entry.object = "Block " + id;
                if (!signature.empty()) entry.object += " " + signature;
                if (entry.annotation.empty() && last_object_was_block &&
                    last_block_section_kind == entry.section_kind &&
                    last_block_section_name == entry.section_name &&
                    last_block_checksum == checksum &&
                    !last_block_annotation.empty()) {
                    entry.annotation = last_block_annotation;
                }
                if (!entry.annotation.empty()) {
                    last_block_annotation = entry.annotation;
                    last_block_checksum = checksum;
                    last_block_section_kind = entry.section_kind;
                    last_block_section_name = entry.section_name;
                }
                last_object_was_block = true;
            } else if (kind == "Toggle") {
                std::size_t pos = 0;
                std::string direction;
                if (!tokens.empty() &&
                    (tokens[0] == "0to1" || tokens[0] == "1to0" ||
                     tokens[0] == "0->1" || tokens[0] == "1->0")) {
                    direction = tokens[0];
                    pos = 1;
                }
                std::string signal;
                std::string bit;
                if (pos < tokens.size()) signal = unquote(tokens[pos++]);
                if (pos < tokens.size() && tokens[pos].front() == '[') {
                    bit = tokens[pos++];
                }
                entry.metric = "toggle";
                entry.object = signal + bit;
                if (direction == "0to1" || direction == "0->1") {
                    entry.bin = "0 -> 1";
                } else if (direction == "1to0" || direction == "1->0") {
                    entry.bin = "1 -> 0";
                }
                last_object_was_block = false;
            } else if (kind == "Branch") {
                std::size_t pos = 0;
                const std::string id = tokens.empty() ? std::string() : tokens[pos++];
                if (pos < tokens.size() && is_quoted(tokens[pos]) &&
                    numeric_checksum(unquote(tokens[pos]))) {
                    ++pos;
                }
                if (pos < tokens.size() && tokens[pos].front() == '(') {
                    ++pos;  // legacy vector id before the signature
                }
                const std::string signature =
                    pos < tokens.size() ? unquote(tokens[pos++]) : std::string();
                std::string tail;
                while (pos < tokens.size()) {
                    if (!tail.empty()) tail += " ";
                    tail += unquote(tokens[pos++]);
                }
                entry.metric = "branch";
                entry.object = "Branch " + id;
                if (!signature.empty()) entry.object += " " + signature;
                if (!tail.empty()) entry.object += " " + tail;
                last_object_was_block = false;
            } else {  // Condition
                std::size_t pos = 0;
                const std::string id = tokens.empty() ? std::string() : tokens[pos++];
                if (pos < tokens.size() && is_quoted(tokens[pos]) &&
                    numeric_checksum(unquote(tokens[pos]))) {
                    ++pos;
                }
                const std::string expression =
                    pos < tokens.size() ? unquote(tokens[pos++]) : std::string();
                std::string tail;
                while (pos < tokens.size()) {
                    if (!tail.empty()) tail += " ";
                    tail += unquote(tokens[pos++]);
                }
                entry.metric = "condition";
                entry.object = "Condition " + id;
                if (!expression.empty()) entry.object += " " + expression;
                if (!tail.empty()) entry.object += " " + tail;
                last_object_was_block = false;
            }
            document.entries.push_back(entry);
            ++section_object_count;
            ++index;
            continue;
        }

        // Unknown line: retain it as a raw structural entry so diagnostics can
        // see what the parser skipped, but it cannot become a CSV row.
        ElEntry entry;
        entry.section_kind = section_kind.empty() ? "TEST" : section_kind;
        entry.section_name = section_name;
        entry.object_kind = kind;
        entry.object_line = stripped;
        entry.annotation = take_annotation(&pending_annotation, block_annotation);
        entry.checksum = checksum;
        entry.line_number = line_number;
        entry.reason_required = false;
        entry.structural_header = true;
        document.entries.push_back(entry);
        last_object_was_block = false;
        ++index;
    }
    flush_section();

    // Resolve structural relationships after all entries are known.
    auto is_functional_header = [](const ElEntry& entry) {
        return entry.object_kind == "covergroup" ||
               entry.object_kind == "covergroup_instance";
    };
    for (std::size_t i = 0; i < document.entries.size(); ++i) {
        ElEntry& entry = document.entries[i];
        if (is_functional_header(entry)) {
            bool has_child = false;
            for (std::size_t j = i + 1; j < document.entries.size(); ++j) {
                const ElEntry& next = document.entries[j];
                if (next.section_kind != entry.section_kind ||
                    next.section_name != entry.section_name) break;
                if (is_functional_header(next)) break;
                if (next.object_kind == "coveritem" || next.object_kind == "bins") {
                    has_child = true;
                    break;
                }
            }
            if (!has_child && !entry.annotation.empty()) {
                entry.object_kind = "container";
                entry.metric = "container";
                entry.target_kind = "covergroup";
                entry.structural_header = false;
                entry.reason_required = true;
            } else {
                entry.structural_header = true;
                entry.reason_required = false;
            }
            continue;
        }
        if (entry.object_kind == "coveritem") {
            bool has_annotated_bin = false;
            bool has_bin = false;
            for (std::size_t j = i + 1; j < document.entries.size(); ++j) {
                const ElEntry& next = document.entries[j];
                if (next.section_kind != entry.section_kind ||
                    next.section_name != entry.section_name) break;
                if (next.object_kind == "coveritem" || is_functional_header(next)) break;
                if (next.object_kind == "bins") {
                    has_bin = true;
                    if (!next.annotation.empty()) has_annotated_bin = true;
                }
            }
            if (entry.annotation.empty() && has_annotated_bin) {
                entry.structural_header = true;
                entry.reason_required = false;
            } else if (!entry.annotation.empty()) {
                entry.structural_header = false;
                entry.reason_required = false;
            } else {
                entry.structural_header = false;
                entry.reason_required = true;
            }
            (void)has_bin;
            continue;
        }
        if (entry.object_kind == "bins") {
            bool covered_by_item = false;
            for (std::size_t j = i; j > 0; --j) {
                const ElEntry& prev = document.entries[j - 1];
                if (prev.section_kind != entry.section_kind ||
                    prev.section_name != entry.section_name) break;
                if (prev.object_kind == "coveritem") {
                    covered_by_item = !prev.annotation.empty();
                    break;
                }
                if (is_functional_header(prev)) break;
            }
            if (entry.annotation.empty() && covered_by_item) {
                entry.structural_header = true;
                entry.reason_required = false;
            }
            continue;
        }
        if (entry.object_kind == "Fsm") {
            bool has_child = false;
            for (std::size_t j = i + 1; j < document.entries.size(); ++j) {
                const ElEntry& next = document.entries[j];
                if (next.section_kind != entry.section_kind ||
                    next.section_name != entry.section_name) break;
                if (next.object_kind == "Fsm" || is_functional_header(next)) break;
                if (next.object_kind == "State" || next.object_kind == "Transition") {
                    has_child = true;
                }
            }
            if (has_child) {
                if (entry.annotation.empty()) {
                    entry.structural_header = true;
                    entry.reason_required = false;
                } else {
                    entry.structural_header = false;
                    entry.reason_required = true;
                }
            }
            continue;
        }
        if (entry.object_kind == "State" || entry.object_kind == "Transition") {
            bool covered_by_fsm = false;
            for (std::size_t j = i; j > 0; --j) {
                const ElEntry& prev = document.entries[j - 1];
                if (prev.section_kind != entry.section_kind ||
                    prev.section_name != entry.section_name) break;
                if (prev.object_kind == "Fsm") {
                    covered_by_fsm = !prev.annotation.empty();
                    break;
                }
                if (is_functional_header(prev)) break;
            }
            if (entry.annotation.empty() && covered_by_fsm) {
                entry.structural_header = true;
                entry.reason_required = false;
            }
            continue;
        }
    }
    return document;
}

} // namespace xcov
