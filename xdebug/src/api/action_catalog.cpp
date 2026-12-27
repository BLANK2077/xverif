#include "api/action_catalog.h"
#include "api/action_registry_init.h"
#include "api/text_response_builder.h"
#include "core/diagnostic_error.h"
#include "core/schema/runtime_schema_validator.h"
#include "api/response.h"
#include "common/env_config.h"

#include <fstream>
#include <algorithm>
#include <cctype>
#include <limits>
#include <sstream>
#include <vector>

namespace xdebug {

using xdebug_core::DiagnosticErrorBuilder;

namespace {

const std::size_t kActionGuideMaxBytes = 10000;

std::set<std::string> actions_for_category(const std::string& category) {
    std::set<std::string> out;
    std::vector<ActionSpec> specs = default_action_registry().list_specs();
    for (size_t i = 0; i < specs.size(); ++i) {
        if (specs[i].category == category) out.insert(specs[i].name);
    }
    return out;
}

std::string lower_ascii(std::string value) {
    for (char& ch : value) {
        unsigned char uch = static_cast<unsigned char>(ch);
        if (uch < 128) ch = static_cast<char>(std::tolower(uch));
    }
    return value;
}

bool string_array_contains(const Json& values, const std::string& candidate) {
    if (!values.is_array()) return true;
    for (const auto& value : values)
        if (value.is_string() && value.get<std::string>() == candidate) return true;
    return false;
}

bool purpose_matches(const Json& requested, const std::vector<std::string>& actual) {
    if (!requested.is_array()) return true;
    for (const auto& value : requested) {
        if (!value.is_string()) continue;
        if (std::find(actual.begin(), actual.end(), value.get<std::string>()) != actual.end())
            return true;
    }
    return false;
}

bool action_matches_filter(const ActionSpec& spec, const Json& filter) {
    if (!filter.is_object() || filter.empty()) return true;
    if (filter.contains("category") &&
        !string_array_contains(filter["category"], spec.category)) return false;
    if (filter.contains("requires") &&
        !string_array_contains(filter["requires"], to_string(spec.resource))) return false;
    if (filter.contains("purposes") &&
        !purpose_matches(filter["purposes"], spec.purposes)) return false;
    if (filter.contains("keyword")) {
        std::string keyword = lower_ascii(filter.value("keyword", std::string()));
        std::string name = lower_ascii(spec.name);
        std::string en = lower_ascii(spec.description_en);
        std::string zh = lower_ascii(spec.description_zh);
        if (name.find(keyword) == std::string::npos &&
            en.find(keyword) == std::string::npos &&
            zh.find(keyword) == std::string::npos) return false;
    }
    return true;
}

std::vector<ActionSpec> filtered_specs(const Json& filter) {
    std::vector<ActionSpec> out;
    for (const auto& spec : default_action_registry().list_specs())
        if (action_matches_filter(spec, filter)) out.push_back(spec);
    return out;
}

Json filtered_action_payload(const std::vector<ActionSpec>& specs, bool verbose) {
    Json out = Json::array();
    for (const auto& spec : specs)
        out.push_back(verbose ? action_spec_descriptor(spec) : Json(spec.name));
    return out;
}

Json filtered_modes(const std::vector<ActionSpec>& specs) {
    Json modes = {{"design", Json::array()}, {"waveform", Json::array()},
                  {"combined", Json::array()}, {"builtin", Json::array()},
                  {"session", Json::array()}};
    for (const auto& spec : specs) modes[spec.category].push_back(spec.name);
    return modes;
}

std::string concise_action_guide(const std::vector<ActionSpec>& specs) {
    std::ostringstream out;
    out << "xdebug actions: " << specs.size()
        << ". Select one, then query its schema.";
    for (const auto& spec : specs) {
        out << "\n" << spec.name << ": " << spec.description_en;
    }
    return out.str();
}

std::string schema_root() {
    std::string home = xdebug_core::env_raw_string("XVERIF_HOME");
    if (!home.empty()) return home + "/xdebug/schemas/v1/actions/";
    return "xdebug/schemas/v1/actions/";
}

std::string repo_root() {
    std::string home = xdebug_core::env_raw_string("XVERIF_HOME");
    if (!home.empty()) return home + "/xdebug/";
    return "xdebug/";
}

Json compact_batch_response_schema(const std::vector<ActionSpec>& specs) {
    Json child_actions = Json::array();
    for (const auto& spec : specs) {
        if (spec.name != "batch") child_actions.push_back(spec.name);
    }
    std::sort(child_actions.begin(), child_actions.end());
    return {
        {"$schema", "https://json-schema.org/draft/2020-12/schema"},
        {"$id", "xdebug.batch.response.summary.v1"},
        {"title", "batch response compact selector contract"},
        {"description",
         "Token-efficient batch outer-envelope contract. Child payloads are "
         "action-discriminated and require response_detail=child for exact "
         "validation; request response_detail=full only when the complete "
         "recursive union is required."},
        {"type", "object"},
        {"required", Json::array({"api_version", "ok", "action"})},
        {"properties",
         {
             {"api_version", {{"const", "xdebug.v1"}}},
             {"request_id", {{"type", "string"}, {"minLength", 1}}},
             {"ok", {{"type", "boolean"}}},
             {"action", {{"const", "batch"}}},
             {"summary",
              {{"type", "object"},
               {"required", Json::array(
                    {"count", "all_ok", "failed_count", "failed_indexes",
                     "failed_codes", "failed_layers"})},
               {"properties",
                {
                    {"count", {{"type", "integer"}, {"minimum", 0}}},
                    {"all_ok", {{"type", "boolean"}}},
                    {"failed_count", {{"type", "integer"}, {"minimum", 0}}},
                    {"failed_indexes", {{"type", "array"},
                                        {"items", {{"type", "integer"},
                                                   {"minimum", 0}}}}},
                    {"failed_codes", {{"type", "array"},
                                      {"items", {{"type", "string"}}}}},
                    {"failed_layers", {{"type", "array"},
                                       {"items", {{"type", "string"}}}}},
                }},
               {"additionalProperties", false}}},
             {"data",
              {{"type", "object"},
               {"required", Json::array({"results"})},
               {"properties",
                {{"results",
                  {{"type", "array"},
                   {"items",
                    {{"type", "object"},
                     {"required", Json::array({"ok", "action"})},
                     {"properties",
                      {{"ok", {{"type", "boolean"}}},
                       {"action", {{"type", "string"}}}}},
                     {"additionalProperties", true},
                     {"x-exact-child-schema",
                      "schema(action=batch, kind=response, "
                      "response_detail=child, child_action=<result.action>)"}}}}}}},
               {"additionalProperties", false}}},
             {"error", {{"type", "object"}}},
         }},
        {"additionalProperties", false},
        {"x-contract-completeness", "outer-envelope-only"},
        {"x-child-action-count", child_actions.size()},
        {"x-child-actions", child_actions},
        {"x-selector",
         {{"summary", "response_detail=summary"},
          {"child", "response_detail=child + child_action"},
          {"full", "response_detail=full"}}},
    };
}

const Json& resolve_local_schema_ref(const Json& node, const Json& root_schema, int depth = 0) {
    if (depth > 8 || !node.is_object() || !node.contains("$ref") || !node["$ref"].is_string()) {
        return node;
    }
    const std::string ref = node["$ref"].get<std::string>();
    const std::string defs_prefix = "#/$defs/";
    if (ref.compare(0, defs_prefix.size(), defs_prefix) != 0) return node;
    const std::string key = ref.substr(defs_prefix.size());
    if (root_schema.is_object() && root_schema.contains("$defs") &&
        root_schema["$defs"].is_object() && root_schema["$defs"].contains(key)) {
        return resolve_local_schema_ref(root_schema["$defs"][key], root_schema, depth + 1);
    }
    return node;
}

std::string schema_type_text(const Json& raw_property, const Json& root_schema) {
    const Json& property = resolve_local_schema_ref(raw_property, root_schema);
    if (!property.is_object()) return "any";
    if (property.contains("type")) {
        const Json& type = property["type"];
        if (type.is_string()) return type.get<std::string>();
        if (type.is_array()) {
            std::string out;
            for (const auto& item : type) {
                if (!item.is_string()) continue;
                if (!out.empty()) out += "|";
                out += item.get<std::string>();
            }
            if (!out.empty()) return out;
        }
    }
    if (property.contains("const")) return "const";
    if (property.contains("oneOf") && property["oneOf"].is_array()) return "oneOf";
    if (property.contains("anyOf") && property["anyOf"].is_array()) return "anyOf";
    if (property.contains("properties") && property["properties"].is_object()) return "object";
    return "any";
}

std::string schema_property_notes(const Json& raw_property, const Json& root_schema) {
    const Json& property = resolve_local_schema_ref(raw_property, root_schema);
    if (!property.is_object()) return std::string();
    std::string notes = raw_property.value("description", property.value("description", std::string()));
    if (property.contains("const") && property["const"].is_primitive()) {
        if (!notes.empty()) notes += " ";
        notes += "const=" + xdebug::json_to_xout_value(property["const"]);
    }
    if (property.contains("enum") && property["enum"].is_array()) {
        std::string values;
        for (const auto& item : property["enum"]) {
            if (!item.is_string()) continue;
            if (!values.empty()) values += "|";
            values += item.get<std::string>();
        }
        if (!values.empty()) {
            if (!notes.empty()) notes += " ";
            notes += "values=" + values;
        }
    }
    if (property.contains("default") && property["default"].is_primitive()) {
        if (!notes.empty()) notes += " ";
        notes += "default=" + xdebug::json_to_xout_value(property["default"]);
    }
    if ((!property.contains("properties") || !property["properties"].is_object() ||
         property["properties"].empty()) &&
        property.contains("additionalProperties") &&
        property["additionalProperties"].is_object()) {
        const std::string val_type =
            schema_type_text(property["additionalProperties"], root_schema);
        if (!notes.empty()) notes += " ";
        notes += "map<string," + val_type + ">";
    }
    return notes;
}

void emit_schema_properties(xdebug::TextResponseBuilder& out,
                            const std::string& section,
                            const Json& raw_object_schema,
                            const Json& root_schema,
                            int depth,
                            std::set<std::string>& seen_refs) {
    if (depth > 6) return;
    if (raw_object_schema.is_object() && raw_object_schema.contains("$ref") &&
        raw_object_schema["$ref"].is_string()) {
        const std::string ref_key = raw_object_schema["$ref"].get<std::string>();
        if (!seen_refs.insert(ref_key).second) return;
    }
    const Json& object_schema = resolve_local_schema_ref(raw_object_schema, root_schema);
    if (!object_schema.is_object()) return;

    const bool is_data_branch =
        section == "fields.data" || section.rfind("fields.data.", 0) == 0 ||
        section.rfind("fields.alt_", 0) == 0;
    const int max_nested_depth = is_data_branch ? 5 : 2;
    const Json properties = object_schema.value("properties", Json::object());
    if (properties.is_object() && !properties.empty()) {
        std::set<std::string> required;
        const Json required_json = object_schema.value("required", Json::array());
        if (required_json.is_array()) {
            for (const auto& item : required_json) {
                if (item.is_string()) required.insert(item.get<std::string>());
            }
        }
        std::vector<std::vector<std::string> > rows;
        std::vector<std::pair<std::string, Json> > nested;
        for (auto it = properties.begin(); it != properties.end(); ++it) {
            rows.push_back({it.key(), schema_type_text(it.value(), root_schema),
                            required.count(it.key()) ? "yes" : "no",
                            schema_property_notes(it.value(), root_schema)});
            const Json& resolved = resolve_local_schema_ref(it.value(), root_schema);
            if (depth < max_nested_depth && resolved.is_object()) {
                // Avoid emitting duplicate error sub-schema when already emitted
                // at top-level or inside a prior response oneOf branch.
                if (it.key() == "error" && !seen_refs.insert("__section_error__").second) {
                    continue;
                }
                if ((resolved.contains("properties") && resolved["properties"].is_object() &&
                     !resolved["properties"].empty()) ||
                    (resolved.contains("oneOf") && resolved["oneOf"].is_array()) ||
                    (resolved.contains("anyOf") && resolved["anyOf"].is_array())) {
                    nested.push_back({section + "." + it.key(), it.value()});
                } else if (resolved.contains("items") && resolved["items"].is_object()) {
                    const Json& item_schema = resolve_local_schema_ref(resolved["items"], root_schema);
                    if (item_schema.is_object() &&
                        ((item_schema.contains("properties") &&
                          item_schema["properties"].is_object() &&
                          !item_schema["properties"].empty()) ||
                         (item_schema.contains("oneOf") && item_schema["oneOf"].is_array()) ||
                         (item_schema.contains("anyOf") && item_schema["anyOf"].is_array()))) {
                        nested.push_back({section + "." + it.key() + "[]", resolved["items"]});
                    }
                }
            }
        }
        out.emit_section(section);
        out.emit_table({"name", "type", "required", "description"}, rows);
        for (const auto& sub : nested) {
            emit_schema_properties(out, sub.first, sub.second, root_schema,
                                   depth + 1, seen_refs);
        }
    }

    const bool has_parent_properties = properties.is_object() && !properties.empty();
    for (const char* comb : {"oneOf", "anyOf"}) {
        if (!object_schema.contains(comb) || !object_schema[comb].is_array()) continue;
        const Json& branches = object_schema[comb];
        if (branches.size() > 8) continue;
        std::vector<std::vector<std::string> > constraint_rows;
        std::set<std::string> seen_branch_dumps;
        size_t branch_idx = 0;
        for (const auto& raw_branch : branches) {
            const Json& branch = resolve_local_schema_ref(raw_branch, root_schema);
            if (!branch.is_object()) {
                ++branch_idx;
                continue;
            }
            if (!seen_branch_dumps.insert(branch.dump()).second) {
                ++branch_idx;
                continue;
            }
            const bool branch_has_props =
                branch.contains("properties") && branch["properties"].is_object() &&
                !branch["properties"].empty();
            bool introduces_new_props = !has_parent_properties;
            std::string discriminator_note;
            if (branch_has_props && has_parent_properties) {
                for (auto pit = branch["properties"].begin();
                     pit != branch["properties"].end(); ++pit) {
                    if (!properties.contains(pit.key())) {
                        introduces_new_props = true;
                        break;
                    }
                    const Json& pval = resolve_local_schema_ref(pit.value(), root_schema);
                    if (pval.is_object()) {
                        if (pval.contains("const")) {
                            if (!discriminator_note.empty()) discriminator_note += ", ";
                            discriminator_note +=
                                pit.key() + "=" + xdebug::json_to_xout_value(pval["const"]);
                        } else if (pval.contains("enum") && pval["enum"].is_array() &&
                                   !pval["enum"].empty()) {
                            std::string ev;
                            for (const auto& item : pval["enum"]) {
                                if (!ev.empty()) ev += "|";
                                ev += xdebug::json_to_xout_value(item);
                            }
                            if (!discriminator_note.empty()) discriminator_note += ", ";
                            discriminator_note += pit.key() + "=" + ev;
                        } else if ((pval.contains("properties") && pval["properties"].is_object() &&
                                    !pval["properties"].empty()) &&
                                   !(pit.value().is_object() && pit.value().contains("$ref") &&
                                     pit.value()["$ref"].is_string() &&
                                     seen_refs.count(pit.value()["$ref"].get<std::string>()) > 0)) {
                            // Only treat as new structure if the parent property did not already
                            // declare its own properties/ref.
                            const Json& parent_pval =
                                resolve_local_schema_ref(properties[pit.key()], root_schema);
                            if (!parent_pval.is_object() ||
                                (!parent_pval.contains("properties") &&
                                 !parent_pval.contains("oneOf") &&
                                 !parent_pval.contains("anyOf"))) {
                                introduces_new_props = true;
                                break;
                            }
                        }
                    }
                }
            }
            if (branch_has_props && introduces_new_props) {
                // Skip pure error response alternative if top-level error was already emitted.
                const bool is_error_only_alt =
                    branch["properties"].contains("error") &&
                    branch["properties"].contains("ok") &&
                    branch["properties"]["ok"].is_object() &&
                    branch["properties"]["ok"].contains("const") &&
                    branch["properties"]["ok"]["const"].is_boolean() &&
                    !branch["properties"]["ok"]["const"].get<bool>() &&
                    seen_refs.count("__section_error__") > 0;
                if (is_error_only_alt) {
                    ++branch_idx;
                    continue;
                }
                std::string label = section + ".alt_" + std::to_string(branch_idx);
                for (const char* disc_key : {"mode", "kind", "status"}) {
                    if (branch["properties"].contains(disc_key) &&
                        branch["properties"][disc_key].is_object() &&
                        branch["properties"][disc_key].contains("const") &&
                        branch["properties"][disc_key]["const"].is_string()) {
                        label = section + "." +
                                branch["properties"][disc_key]["const"].get<std::string>();
                        break;
                    }
                }
                emit_schema_properties(out, label, raw_branch, root_schema,
                                       depth + 1, seen_refs);
            } else if (branch.contains("required") || branch.contains("description") ||
                       !discriminator_note.empty()) {
                std::string req_list;
                if (branch.contains("required") && branch["required"].is_array()) {
                    for (const auto& req : branch["required"]) {
                        if (!req.is_string()) continue;
                        if (!req_list.empty()) req_list += ",";
                        req_list += req.get<std::string>();
                    }
                }
                std::string desc = branch.value("description", std::string());
                if (!discriminator_note.empty()) {
                    desc = desc.empty() ? discriminator_note
                                        : (discriminator_note + "; " + desc);
                }
                constraint_rows.push_back({
                    std::string(comb) + "[" + std::to_string(branch_idx) + "]",
                    req_list,
                    desc,
                });
            }
            ++branch_idx;
        }
        if (!constraint_rows.empty()) {
            out.emit_section(section + "." + std::string(comb));
            out.emit_table({"variant", "required", "description"}, constraint_rows);
        }
    }
}

std::string render_catalog_schema_xout(const Json& response) {
    xdebug::TextResponseBuilder out("xdebug");
    out.emit_header("schema");
    const Json summary = response.value("summary", Json::object());
    const Json data = response.value("data", Json::object());
    const Json schema = data.value("schema", Json::object());
    out.emit_section("summary");
    if (summary.contains("action")) out.emit_kv("action", summary["action"]);
    if (summary.contains("kind")) out.emit_kv("kind", summary["kind"]);
    if (summary.contains("response_detail"))
        out.emit_kv("response_detail", summary["response_detail"]);
    if (summary.contains("selected_child") && !summary["selected_child"].is_null())
        out.emit_kv("selected_child", summary["selected_child"]);
    if (data.contains("schema_path")) out.emit_kv("schema_path", data["schema_path"]);
    for (const char* key : {"x-purpose", "x-how_it_works", "x-when_to_use", "x-output_notes"}) {
        if (!schema.contains(key)) continue;
        if (schema[key].is_string()) {
            out.emit_kv(key, schema[key]);
        } else if (schema[key].is_array() && !schema[key].empty()) {
            std::string joined;
            for (const auto& note : schema[key]) {
                if (!joined.empty()) joined += "; ";
                joined += xdebug::json_to_xout_value(note);
            }
            if (!joined.empty()) out.emit_kv(key, joined);
        }
    }
    std::set<std::string> seen_refs;
    const Json top_properties = schema.value("properties", Json::object());
    if (top_properties.is_object() && top_properties.contains("target"))
        emit_schema_properties(out, "target", top_properties["target"], schema, 0, seen_refs);
    if (top_properties.is_object() && top_properties.contains("args"))
        emit_schema_properties(out, "arguments", top_properties["args"], schema, 0, seen_refs);
    else
        emit_schema_properties(out, "fields", schema, schema, 0, seen_refs);
    if (top_properties.is_object() && top_properties.contains("limits"))
        emit_schema_properties(out, "limits", top_properties["limits"], schema, 0, seen_refs);
    const Json constraints = data.value("constraints", Json::array());
    if (constraints.is_array() && !constraints.empty()) {
        out.emit_section("constraints");
        for (const auto& item : constraints) {
            if (item.is_string()) out.emit_row({item.get<std::string>()});
        }
    }
    const Json examples = data.value("examples", Json::array());
    if (examples.is_array() && !examples.empty()) {
        out.emit_section("examples");
        for (const auto& example : examples) {
            if (example.is_object() && example.contains("path") &&
                example["path"].is_string()) {
                out.emit_row({example["path"].get<std::string>()});
            }
        }
    }
    if (summary.value("kind", std::string()) == "request" &&
        summary.contains("action") && summary["action"].is_string()) {
        Json inline_ex = xdebug_core::valid_request_example(
            summary["action"].get<std::string>());
        if (inline_ex.is_object() && !inline_ex.empty()) {
            out.emit_section("example_request");
            out.emit_kv("json", inline_ex);
        }
    }
    return out.str();
}

std::string render_catalog_actions_xout(const Json& response,
                                        const Json* modes_override = nullptr) {
    xdebug::TextResponseBuilder out("xdebug");
    out.emit_header("actions");
    const Json summary = response.value("summary", Json::object());
    const Json data = response.value("data", Json::object());
    out.emit_section("summary");
    if (summary.contains("action_count")) out.emit_kv("action_count", summary["action_count"]);
    if (summary.value("verbose", false)) out.emit_kv("verbose", true);
    if (summary.value("filtered", false)) out.emit_kv("filtered", true);
    for (const char* key : {"view", "guide_bytes", "guide_limit_bytes"})
        if (summary.contains(key)) out.emit_kv(key, summary[key]);
    if (summary.value("filtered", false) && summary.contains("total_action_count"))
        out.emit_kv("total_action_count", summary["total_action_count"]);
    if (summary.value("view", std::string()) == "guide") {
        const std::string guide = data.value("guide", std::string());
        out.emit_section("guide");
        std::istringstream lines(guide);
        std::string line;
        while (std::getline(lines, line)) out.emit_row({line});
        return out.str();
    }
    const bool verbose = summary.value("verbose", false);
    const Json actions = data.value("actions", Json::array());
    if (verbose && actions.is_array()) {
        std::vector<std::vector<std::string> > rows;
        for (const auto& action : actions) {
            if (!action.is_object()) continue;
            rows.push_back({action.value("name", std::string()),
                            action.value("category", std::string()),
                            action.value("requires", std::string()),
                            action.value("description_zh", std::string())});
        }
        out.emit_section("actions");
        out.emit_table({"name", "category", "requires", "description"}, rows);
    } else {
        const Json modes = modes_override
            ? *modes_override
            : data.value("modes", Json::object());
        for (const char* category : {"builtin", "session", "design", "waveform", "combined"}) {
            if (!modes.contains(category) || !modes[category].is_array() ||
                modes[category].empty()) continue;
            out.emit_section(category);
            for (const auto& action : modes[category]) {
                if (action.is_string()) out.emit_row({action.get<std::string>()});
            }
        }
    }
    return out.str();
}

bool read_json_file(const std::string& path, Json& out) {
    std::ifstream input(path.c_str());
    if (!input.good()) return false;
    try {
        input >> out;
    } catch (...) {
        return false;
    }
    return true;
}

size_t edit_distance(const std::string& lhs, const std::string& rhs) {
    std::vector<size_t> previous(rhs.size() + 1);
    std::vector<size_t> current(rhs.size() + 1);
    for (size_t j = 0; j <= rhs.size(); ++j) previous[j] = j;
    for (size_t i = 1; i <= lhs.size(); ++i) {
        current[0] = i;
        for (size_t j = 1; j <= rhs.size(); ++j) {
            const size_t substitution = previous[j - 1] + (lhs[i - 1] == rhs[j - 1] ? 0 : 1);
            current[j] = std::min(std::min(previous[j] + 1, current[j - 1] + 1), substitution);
        }
        previous.swap(current);
    }
    return previous[rhs.size()];
}

} // namespace

const std::set<std::string>& design_actions() {
    static const std::set<std::string> actions = actions_for_category("design");
    return actions;
}

const std::set<std::string>& waveform_actions() {
    static const std::set<std::string> actions = actions_for_category("waveform");
    return actions;
}

Json suggested_action_names(const std::string& action, size_t limit) {
    const size_t max_distance =
        std::min<size_t>(4, std::max<size_t>(1, action.size() / 2));
    std::vector<std::pair<size_t, std::string> > ranked;
    for (const auto& spec : default_action_registry().list_specs()) {
        size_t raw_dist = edit_distance(action, spec.name);
        size_t score = raw_dist;
        const size_t dot = action.find('.');
        const bool same_ns =
            dot != std::string::npos &&
            spec.name.compare(0, dot + 1, action, 0, dot + 1) == 0;
        if (same_ns) {
            score = score > 2 ? score - 2 : 0;
        }
        if (score <= max_distance && (same_ns || raw_dist <= max_distance)) {
            ranked.push_back(std::make_pair(score, spec.name));
        }
    }
    std::sort(ranked.begin(), ranked.end());
    Json out = Json::array();
    for (size_t i = 0; i < ranked.size() && i < limit; ++i) out.push_back(ranked[i].second);
    return out;
}

Json catalog_schema_response(const Json& request) {
    Json response = make_response(request, "schema");
    Json args = request.value("args", Json::object());
    std::string action = args.value("action", std::string());
    std::string kind = args.value("kind", std::string());
    if (kind.empty()) kind = "request";
    const bool has_response_detail = args.contains("response_detail");
    const bool has_child_action = args.contains("child_action");
    const std::string default_detail =
        (action == "batch" && kind == "response") ? "summary" : "full";
    const std::string response_detail =
        args.value("response_detail", default_detail);
    const std::string child_action =
        args.value("child_action", std::string());
    const ActionSpec* spec = default_action_registry().find_spec(action);
    if (!spec) {
        Json suggestions = suggested_action_names(action);
        Json error = DiagnosticErrorBuilder::handler(
                         "UNKNOWN_ACTION", "unknown action: " + action)
                         .invalid_arg("args.action")
                         .received(action)
                         .to_json();
        if (suggestions.is_array() && !suggestions.empty()) {
            error["did_you_mean"] = suggestions[0];
            error["message"] = "unknown action: " + action +
                               "; did you mean " + suggestions[0].get<std::string>() + "?";
        }
        error["next_actions"] = Json::array(
            {"Call actions to list all supported action names."});
        return make_error(request, "schema", error);
    }
    std::string rel;
    if (kind == "request") rel = spec->request_schema;
    else if (kind == "response") rel = spec->response_schema;
    else {
        Json example = {
            {"api_version", "xdebug.v1"},
            {"action", "schema"},
            {"args", {{"action", action}, {"kind", "request"}}}
        };
        Json error = DiagnosticErrorBuilder::handler("INVALID_ENUM",
                                           "schema args.kind must be request or response")
                         .invalid_arg("args.kind")
                         .expected("one of request, response")
                         .received(kind)
                         .available_values(Json::array({"request", "response"}))
                         .correct_example(example)
                         .to_json();
        return make_error(request, "schema", error);
    }
    if ((has_response_detail || has_child_action) &&
        (action != "batch" || kind != "response")) {
        return make_error(
            request, "schema",
            DiagnosticErrorBuilder::handler(
                "INVALID_ARGUMENT",
                "response_detail and child_action are only valid for "
                "action=batch with kind=response")
                .invalid_arg(has_child_action ? "args.child_action"
                                              : "args.response_detail")
                .expected("action=batch and kind=response")
                .to_json());
    }
    if (response_detail != "summary" && response_detail != "child" &&
        response_detail != "full") {
        return make_error(
            request, "schema",
            DiagnosticErrorBuilder::handler(
                "INVALID_ENUM",
                "schema args.response_detail must be summary, child, or full")
                .invalid_arg("args.response_detail")
                .expected("one of summary, child, full")
                .received(response_detail)
                .available_values(
                    Json::array({"summary", "child", "full"}))
                .to_json());
    }
    if (action == "batch" && kind == "response" &&
        ((response_detail == "child") != has_child_action)) {
        return make_error(
            request, "schema",
            DiagnosticErrorBuilder::handler(
                "INVALID_ARGUMENT",
                response_detail == "child"
                    ? "args.child_action is required when response_detail=child"
                    : "args.child_action is forbidden unless response_detail=child")
                .invalid_arg("args.child_action")
                .expected(response_detail == "child"
                              ? "one exact public non-batch action"
                              : "omit child_action")
                .to_json());
    }
    const std::string prefix = "schemas/v1/actions/";
    std::string path = rel;
    if (path.compare(0, prefix.size(), prefix) == 0) path = schema_root() + path.substr(prefix.size());
    Json schema;
    std::string selected_schema_path = rel;
    if (action == "batch" && kind == "response" &&
        response_detail == "summary") {
        schema = compact_batch_response_schema(
            default_action_registry().list_specs());
        selected_schema_path.clear();
    } else if (action == "batch" && kind == "response" &&
               response_detail == "child") {
        const ActionSpec* child_spec =
            default_action_registry().find_spec(child_action);
        if (!child_spec || child_action == "batch") {
            Json suggestions = suggested_action_names(child_action);
            Json error = DiagnosticErrorBuilder::handler(
                             "UNKNOWN_ACTION",
                             "unknown or recursive batch child action: " + child_action)
                             .invalid_arg("args.child_action")
                             .received(child_action)
                             .to_json();
            if (suggestions.is_array() && !suggestions.empty()) {
                error["did_you_mean"] = suggestions[0];
            }
            error["next_actions"] = Json::array(
                {"Call actions to list all supported action names."});
            return make_error(request, "schema", error);
        }
        selected_schema_path = child_spec->response_schema;
        std::string child_path = selected_schema_path;
        if (child_path.compare(0, prefix.size(), prefix) == 0)
            child_path = schema_root() + child_path.substr(prefix.size());
        if (selected_schema_path.empty() ||
            !read_json_file(child_path, schema)) {
            return make_error(
                request, "schema", "ACTION_SCHEMA_NOT_FOUND",
                "schema not found for batch child " + child_action +
                    " response");
        }
    } else if (rel.empty() || !read_json_file(path, schema)) {
        return make_error(request, "schema", "ACTION_SCHEMA_NOT_FOUND", "schema not found for " + action + " " + kind);
    }
    Json examples = Json::array();
    const ActionSpec* example_spec = spec;
    if (action == "batch" && kind == "response" &&
        response_detail == "child")
        example_spec = default_action_registry().find_spec(child_action);
    const std::vector<std::string>& example_paths = kind == "request"
        ? example_spec->request_examples : example_spec->response_examples;
    for (const auto& example_rel : example_paths) {
        Json example;
        if (read_json_file(repo_root() + example_rel, example)) {
            examples.push_back({{"path", example_rel}, {"value", example}});
        }
    }
    Json constraints = schema.value("x-agent", Json::object()).value("constraints", Json::array());
    Json summary_obj = {{"action", action}, {"kind", kind}};
    if (action == "batch" && kind == "response") {
        summary_obj["response_detail"] = response_detail;
        if (has_child_action) {
            summary_obj["selected_child"] = child_action;
        }
    }
    response["summary"] = std::move(summary_obj);
    Json data_obj = {{"schema", schema},
                     {"schema_path", selected_schema_path},
                     {"examples", examples},
                     {"constraints", constraints}};
    if (action == "batch" && kind == "response") {
        data_obj["relation"] = {
            {"full_schema_path", spec->response_schema},
            {"completeness", response_detail == "full"
                ? "complete-recursive-union"
                : response_detail == "child"
                    ? "selected-child-response"
                    : "outer-envelope-only"},
            {"child_selector", "args.child_action"},
        };
    }
    response["data"] = std::move(data_obj);
    response["__xout"] = render_catalog_schema_xout(response);
    return response;
}

Json catalog_actions_response(const Json& request) {
    Json response = make_response(request, "actions");
    Json args = request.value("args", Json::object());
    Json output = args.value("output", Json::object());
    const std::string view = output.value("view", std::string());
    const bool verbose = output.value("verbose", false);
    Json filter = args.value("filter", Json::object());
    std::vector<ActionSpec> specs = filtered_specs(filter);
    if (view == "guide") {
        const std::string guide = concise_action_guide(specs);
        if (guide.size() > kActionGuideMaxBytes) {
            return make_error(
                request,
                "actions",
                "ACTION_GUIDE_TOO_LARGE",
                "action guide exceeds the 10000-byte limit",
                false);
        }
        response["summary"] = {
            {"action_count", specs.size()},
            {"total_action_count", default_action_registry().list_specs().size()},
            {"filtered", !filter.empty()},
            {"view", "guide"},
            {"guide_bytes", guide.size()},
            {"guide_limit_bytes", kActionGuideMaxBytes}
        };
        response["data"] = {
            {"guide", guide}
        };
        if (!filter.empty()) response["data"]["filters"] = filter;
        response["__xout"] = render_catalog_actions_xout(response);
        return response;
    }
    Json actions = filtered_action_payload(specs, verbose);
    response["summary"] = {
        {"action_count", actions.size()},
        {"total_action_count", default_action_registry().list_specs().size()},
        {"verbose", verbose},
        {"filtered", !filter.empty()}
    };
    response["data"] = {
        {"actions", actions}
    };
    if (!filter.empty()) response["data"]["filters"] = filter;
    const Json modes = filtered_modes(specs);
    response["__xout"] = render_catalog_actions_xout(response, &modes);
    return response;
}

} // namespace xdebug
