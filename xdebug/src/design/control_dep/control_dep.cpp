#include "control_dep.h"
#include "core/npi/compat.h"
#include "core/npi/resource_guard.h"
#include <cstdio>
#include <cstring>
#include "npi_util_basic.h"

namespace xdebug_design {

namespace {

bool is_ctrl_dep_signal_type(int type) {
    return type == npiNet || type == npiReg || type == npiBitVar ||
           type == npiPort || type == npiIntegerVar ||
           type == npiIntVar || type == npiShortIntVar ||
           type == npiLongIntVar || type == npiByteVar ||
           type == npiEnumVar || type == npiStructVar ||
           type == npiUnionVar || type == npiPackedArrayVar ||
           type == npiEnumNet || type == npiStructNet ||
           type == npiPackedArrayNet;
}

bool is_ctrl_dep_select_type(int type) {
    return type == npiPartSelect || type == npiBitSelect ||
           type == npiIndexedPartSelect || type == npiVarSelect ||
           type == npiNetSelect || type == npiNetBit || type == npiRegBit;
}

bool is_ctrl_dep_constant_type(int type) {
    return type == npiConstant || type == npiParameter ||
           type == npiEnumConst || type == npiGenVar;
}

struct ConditionStackGuard {
    std::vector<std::pair<npiHandle, npiHandle>>& stack;
    bool pushed = false;
    ConditionStackGuard(std::vector<std::pair<npiHandle, npiHandle>>& s,
                        npiHandle cond, npiHandle stmt)
        : stack(s) {
        if (cond) {
            stack.emplace_back(cond, stmt);
            pushed = true;
        }
    }
    ~ConditionStackGuard() {
        if (pushed && !stack.empty()) {
            stack.pop_back();
        }
    }
    ConditionStackGuard(const ConditionStackGuard&) = delete;
    ConditionStackGuard& operator=(const ConditionStackGuard&) = delete;
};

}  // namespace

ControlDepTracer::ControlDepTracer() {}

ControlDepTracer::~ControlDepTracer() {}

const char* ControlDepTracer::get_type_str(int type) {
    // Map common NPI types to strings for debugging
    switch (type) {
        case npiAlways: return "npiAlways";
        case npiInitial: return "npiInitial";
        case npiModule: return "npiModule";
        case npiProcess: return "npiProcess";
        case npiIf: return "npiIf";
        case npiIfElse: return "npiIfElse";
        case npiAssignment: return "npiAssignment";
        case npiNamedBegin: return "npiNamedBegin";
        case npiBegin: return "npiBegin";
        case npiWhile: return "npiWhile";
        case npiDoWhile: return "npiDoWhile";
        case npiWait: return "npiWait";
        case npiCase: return "npiCase";
        case npiOperation: return "npiOperation";
        case npiNet: return "npiNet";
        case npiReg: return "npiReg";
        case npiBitVar: return "npiBitVar";
        case npiPartSelect: return "npiPartSelect";
        case npiPort: return "npiPort";
        default: {
            static char buf[32];
            snprintf(buf, sizeof(buf), "type_%d", type);
            return buf;
        }
    }
}

bool ControlDepTracer::expr_matches_signal(npiHandle expr, const char* signal_name) {
    if (!expr || !signal_name) return false;

    int type = npi_get(npiType, expr);

    // Direct signal match
    if (is_ctrl_dep_signal_type(type)) {
        const char* name = npi_get_str(npiFullName, expr);
        if (name && strcmp(name, signal_name) == 0) {
            return true;
        }
    }
    // Bit/part/indexed select (e.g., a[3:0], a[0], arr[i])
    else if (is_ctrl_dep_select_type(type)) {
        xdebug::NpiHandleGuard parent(npi_handle(npiParent, expr));
        if (parent) {
            return expr_matches_signal(parent.get(), signal_name);
        }
    }
    // Operation (interface member references or LHS concatenation {a, b})
    else if (type == npiOperation) {
        const char* name = npi_get_str(npiFullName, expr);
        if (name && strcmp(name, signal_name) == 0) {
            return true;
        }
        xdebug::NpiIteratorGuard operand_iter(npi_iterate(npiOperand, expr));
        if (operand_iter) {
            while (npiHandle raw_operand = npi_scan(operand_iter.get())) {
                xdebug::NpiHandleGuard operand(raw_operand);
                if (expr_matches_signal(operand.get(), signal_name)) {
                    return true;
                }
            }
        }
    }

    return false;
}

void ControlDepTracer::extract_signals_from_expr(npiHandle expr_handle,
                                                  std::set<std::string>& signals) {
    if (!expr_handle) return;

    int type = npi_get(npiType, expr_handle);
    if (is_ctrl_dep_constant_type(type)) return;

    // Simple signal reference
    if (is_ctrl_dep_signal_type(type)) {
        const char* name = npi_get_str(npiFullName, expr_handle);
        if (name) {
            signals.insert(name);
        }
        return;
    }

    // Bit/part/indexed select (e.g., a[3:0], a[i]) - get parent signal (and index operands if dynamic)
    if (is_ctrl_dep_select_type(type)) {
        xdebug::NpiHandleGuard parent(npi_handle(npiParent, expr_handle));
        if (parent) {
            extract_signals_from_expr(parent.get(), signals);
        }
        xdebug::NpiHandleGuard idx(npi_handle(npiIndex, expr_handle));
        if (idx) {
            extract_signals_from_expr(idx.get(), signals);
        }
        return;
    }

    // Operation (e.g., ==, &&, ||, +, concat, interface member references)
    if (type == npiOperation) {
        const char* name = npi_get_str(npiFullName, expr_handle);
        if (name) {
            signals.insert(name);
            return;
        }
        xdebug::NpiIteratorGuard operand_iter(npi_iterate(npiOperand, expr_handle));
        if (operand_iter) {
            while (npiHandle raw_operand = npi_scan(operand_iter.get())) {
                xdebug::NpiHandleGuard operand(raw_operand);
                extract_signals_from_expr(operand.get(), signals);
            }
        }
        return;
    }

    // Other expression types - try to get name if available
    const char* name = npi_get_str(npiFullName, expr_handle);
    if (name) {
        signals.insert(name);
    }
}

void ControlDepTracer::analyze_stmt(npiHandle stmt, const char* target_signal,
                                    npiHandle current_condition,
                                    std::set<std::string>& results) {
    if (!stmt) return;

    int stmt_type = npi_get(npiType, stmt);

    switch (stmt_type) {
        case npiAssignment:
        case npiContAssign: {
            xdebug::NpiHandleGuard lhs(npi_handle(npiLhs, stmt));
            if (lhs) {
                bool is_target = expr_matches_signal(lhs.get(), target_signal);
                if (is_target) {
                    if (!condition_stack_.empty()) {
                        for (const auto& entry : condition_stack_) {
                            if (entry.first) {
                                extract_signals_from_expr(entry.first, results);
                            }
                        }
                    } else if (current_condition) {
                        extract_signals_from_expr(current_condition, results);
                    }
                }
            }
            break;
        }

        case npiIf:
        case npiIfElse: {
            xdebug::NpiHandleGuard condition(npi_handle(npiCondition, stmt));
            ConditionStackGuard stack_guard(condition_stack_, condition.get(), stmt);

            xdebug::NpiHandleGuard then_stmt(npi_handle(npiStmt, stmt));
            if (then_stmt) {
                analyze_stmt(then_stmt.get(), target_signal, condition.get(), results);
            }

            if (stmt_type == npiIfElse) {
                xdebug::NpiHandleGuard else_stmt(npi_handle(npiElseStmt, stmt));
                if (else_stmt) {
                    analyze_stmt(else_stmt.get(), target_signal, condition.get(), results);
                }
            }
            break;
        }

        case npiNamedBegin:
        case npiBegin:
        case npiFork: {
            analyze_scope(stmt, target_signal, current_condition, results);
            break;
        }

        case npiWhile:
        case npiDoWhile:
        case npiFor:
        case npiRepeat:
        case npiWait: {
            xdebug::NpiHandleGuard condition(npi_handle(npiCondition, stmt));
            ConditionStackGuard stack_guard(condition_stack_, condition.get(), stmt);
            xdebug::NpiHandleGuard body_stmt(npi_handle(npiStmt, stmt));
            if (body_stmt) {
                analyze_stmt(body_stmt.get(), target_signal,
                             condition.get() ? condition.get() : current_condition,
                             results);
            }
            break;
        }

        case npiForeachStmt:
        case npiForever:
        case npiEventControl: {
            xdebug::NpiHandleGuard body_stmt(npi_handle(npiStmt, stmt));
            if (body_stmt) {
                analyze_stmt(body_stmt.get(), target_signal, current_condition, results);
            }
            break;
        }

        case npiCase: {
            xdebug::NpiHandleGuard case_expr(npi_handle(npiCondition, stmt));
            ConditionStackGuard stack_guard(condition_stack_, case_expr.get(), stmt);

            xdebug::NpiIteratorGuard item_iter(npi_iterate(npiCaseItem, stmt));
            if (item_iter) {
                while (npiHandle raw_item = npi_scan(item_iter.get())) {
                    xdebug::NpiHandleGuard item(raw_item);
                    xdebug::NpiHandleGuard item_stmt(npi_handle(npiStmt, item.get()));
                    if (item_stmt) {
                        analyze_stmt(item_stmt.get(), target_signal, case_expr.get(), results);
                    }
                }
            }
            break;
        }

        default:
            break;
    }
}

void ControlDepTracer::analyze_scope(npiHandle scope, const char* target_signal,
                                     npiHandle current_condition,
                                     std::set<std::string>& results) {
    if (!scope) return;

    int scope_type = npi_get(npiType, scope);

    if (scope_type == npiAlways || scope_type == npiInitial) {
        xdebug::NpiHandleGuard stmt(npi_handle(npiStmt, scope));
        if (stmt) {
            int stmt_type = npi_get(npiType, stmt.get());
            if (stmt_type == npiEventControl) {
                xdebug::NpiHandleGuard body_stmt(npi_handle(npiStmt, stmt.get()));
                if (body_stmt) {
                    analyze_stmt(body_stmt.get(), target_signal, current_condition, results);
                }
            } else {
                analyze_stmt(stmt.get(), target_signal, current_condition, results);
            }
        }
        return;
    }

    if (scope_type == npiNamedBegin) {
        xdebug::NpiHandleGuard internal_scope(npi_handle(npiInternalScope, scope));
        if (internal_scope) {
            analyze_scope(internal_scope.get(), target_signal, current_condition, results);
            return;
        }
    }

    xdebug::NpiIteratorGuard stmt_iter(npi_iterate(npiStmt, scope));
    if (stmt_iter) {
        while (npiHandle raw_stmt = npi_scan(stmt_iter.get())) {
            xdebug::NpiHandleGuard stmt(raw_stmt);
            analyze_stmt(stmt.get(), target_signal, current_condition, results);
        }
    }
}

std::set<std::string> ControlDepTracer::trace_control_deps(const char* signal_name) {
    std::set<std::string> results;

    if (!signal_name || strlen(signal_name) == 0) {
        return results;
    }

    xdebug::NpiHandleGuard signal(npi_handle_by_name(signal_name, NULL));
    if (!signal) {
        return results;
    }

    std::vector<xdebug::NpiHandleGuard> pending_scopes;
    pending_scopes.emplace_back(npi_handle(npiScope, signal.get()));
    if (!pending_scopes.back()) {
        return results;
    }

    for (size_t idx = 0; idx < pending_scopes.size(); ++idx) {
        npiHandle scope = pending_scopes[idx].get();
        if (!scope) continue;
        xdebug::NpiIteratorGuard process_iter(npi_iterate(npiProcess, scope));
        if (process_iter) {
            while (npiHandle raw_process = npi_scan(process_iter.get())) {
                xdebug::NpiHandleGuard process(raw_process);
                analyze_scope(process.get(), signal_name, NULL, results);
            }
        }
        xdebug::NpiIteratorGuard sub_iter(npi_iterate(npiInternalScope, scope));
        if (sub_iter) {
            while (npiHandle raw_sub = npi_scan(sub_iter.get())) {
                xdebug::NpiHandleGuard sub(raw_sub);
                if (npi_get(npiType, sub.get()) == npiGenScope) {
                    pending_scopes.push_back(std::move(sub));
                }
            }
        }
    }

    return results;
}

ControlDepInfo ControlDepTracer::make_control_dep_info(npiHandle control_stmt,
                                                       int signal_type,
                                                       const char* signal_name) {
    ControlDepInfo info;
    info.signal_name = signal_name ? signal_name : "";
    if (!control_stmt) {
        return info;
    }

    info.line_no = npi_get(npiLineNo, control_stmt);
    const char* file = npi_get_str(npiFile, control_stmt);
    if (file) {
        info.file_name = file;
    }
    if (info.file_name.empty() || info.line_no <= 0) {
        return info;
    }

    if (!xdebug_core::read_source_file_line(
            info.file_name, info.line_no, info.source_line)) {
        return info;
    }
    while (!info.source_line.empty() &&
           (info.source_line.back() == '\n' || info.source_line.back() == '\r' ||
            info.source_line.back() == ' ' || info.source_line.back() == '\t')) {
        info.source_line.pop_back();
    }
    info.evidence_complete = true;

    char buf[512];
    snprintf(buf, sizeof(buf), "%s, %s, {%s : %d}",
             get_type_str(signal_type),
             info.signal_name.c_str(),
             info.file_name.c_str(),
             info.line_no);
    info.display_info = buf;
    return info;
}

void ControlDepTracer::extract_signals_from_expr_with_info(npiHandle expr_handle,
                                                            npiHandle control_stmt,
                                                            std::vector<ControlDepInfo>& results) {
    if (!expr_handle) return;

    int type = npi_get(npiType, expr_handle);
    if (is_ctrl_dep_constant_type(type)) return;

    // Simple signal reference
    if (is_ctrl_dep_signal_type(type)) {
        const char* name = npi_get_str(npiFullName, expr_handle);
        if (name) {
            results.push_back(make_control_dep_info(control_stmt, type, name));
        }
        return;
    }

    // Bit/part/indexed select (e.g., a[3:0], a[i])
    if (is_ctrl_dep_select_type(type)) {
        xdebug::NpiHandleGuard parent(npi_handle(npiParent, expr_handle));
        if (parent) {
            extract_signals_from_expr_with_info(parent.get(), control_stmt, results);
        }
        xdebug::NpiHandleGuard idx(npi_handle(npiIndex, expr_handle));
        if (idx) {
            extract_signals_from_expr_with_info(idx.get(), control_stmt, results);
        }
        return;
    }

    // Operation (e.g., ==, &&, ||, +, concat, interface member references)
    if (type == npiOperation) {
        const char* name = npi_get_str(npiFullName, expr_handle);
        if (name) {
            results.push_back(make_control_dep_info(control_stmt, type, name));
            return;
        }
        xdebug::NpiIteratorGuard operand_iter(npi_iterate(npiOperand, expr_handle));
        if (operand_iter) {
            while (npiHandle raw_operand = npi_scan(operand_iter.get())) {
                xdebug::NpiHandleGuard operand(raw_operand);
                extract_signals_from_expr_with_info(operand.get(), control_stmt, results);
            }
        }
        return;
    }

    const char* name = npi_get_str(npiFullName, expr_handle);
    if (name) {
        results.push_back(make_control_dep_info(control_stmt, type, name));
    }
}

void ControlDepTracer::analyze_stmt_with_info(npiHandle stmt, const char* target_signal,
                                               npiHandle current_condition, npiHandle control_stmt,
                                               std::vector<ControlDepInfo>& results) {
    if (!stmt) return;

    int stmt_type = npi_get(npiType, stmt);

    switch (stmt_type) {
        case npiAssignment:
        case npiContAssign: {
            xdebug::NpiHandleGuard lhs(npi_handle(npiLhs, stmt));
            if (lhs) {
                bool is_target = expr_matches_signal(lhs.get(), target_signal);
                if (is_target) {
                    if (!condition_stack_.empty()) {
                        for (const auto& entry : condition_stack_) {
                            if (entry.first) {
                                extract_signals_from_expr_with_info(entry.first, entry.second, results);
                            }
                        }
                    } else if (current_condition) {
                        extract_signals_from_expr_with_info(current_condition, control_stmt, results);
                    }
                }
            }
            break;
        }

        case npiIf:
        case npiIfElse: {
            xdebug::NpiHandleGuard condition(npi_handle(npiCondition, stmt));
            ConditionStackGuard stack_guard(condition_stack_, condition.get(), stmt);
            xdebug::NpiHandleGuard then_stmt(npi_handle(npiStmt, stmt));
            if (then_stmt) {
                analyze_stmt_with_info(then_stmt.get(), target_signal, condition.get(), stmt, results);
            }

            if (stmt_type == npiIfElse) {
                xdebug::NpiHandleGuard else_stmt(npi_handle(npiElseStmt, stmt));
                if (else_stmt) {
                    analyze_stmt_with_info(else_stmt.get(), target_signal, condition.get(), stmt, results);
                }
            }
            break;
        }

        case npiNamedBegin:
        case npiBegin:
        case npiFork: {
            analyze_scope_with_info(stmt, target_signal, current_condition, control_stmt, results);
            break;
        }

        case npiWhile:
        case npiDoWhile:
        case npiFor:
        case npiRepeat:
        case npiWait: {
            xdebug::NpiHandleGuard condition(npi_handle(npiCondition, stmt));
            ConditionStackGuard stack_guard(condition_stack_, condition.get(), stmt);
            xdebug::NpiHandleGuard body_stmt(npi_handle(npiStmt, stmt));
            if (body_stmt) {
                analyze_stmt_with_info(body_stmt.get(), target_signal,
                                       condition.get() ? condition.get() : current_condition,
                                       condition.get() ? stmt : control_stmt, results);
            }
            break;
        }

        case npiForeachStmt:
        case npiForever:
        case npiEventControl: {
            xdebug::NpiHandleGuard body_stmt(npi_handle(npiStmt, stmt));
            if (body_stmt) {
                analyze_stmt_with_info(body_stmt.get(), target_signal, current_condition, control_stmt, results);
            }
            break;
        }

        case npiCase: {
            xdebug::NpiHandleGuard case_expr(npi_handle(npiCondition, stmt));
            ConditionStackGuard stack_guard(condition_stack_, case_expr.get(), stmt);
            xdebug::NpiIteratorGuard item_iter(npi_iterate(npiCaseItem, stmt));
            if (item_iter) {
                while (npiHandle raw_item = npi_scan(item_iter.get())) {
                    xdebug::NpiHandleGuard item(raw_item);
                    xdebug::NpiHandleGuard item_stmt(npi_handle(npiStmt, item.get()));
                    if (item_stmt) {
                        analyze_stmt_with_info(item_stmt.get(), target_signal, case_expr.get(), stmt, results);
                    }
                }
            }
            break;
        }

        default:
            break;
    }
}

void ControlDepTracer::analyze_scope_with_info(npiHandle scope, const char* target_signal,
                                                npiHandle current_condition, npiHandle control_stmt,
                                                std::vector<ControlDepInfo>& results) {
    if (!scope) return;

    int scope_type = npi_get(npiType, scope);

    if (scope_type == npiAlways || scope_type == npiInitial) {
        xdebug::NpiHandleGuard stmt(npi_handle(npiStmt, scope));
        if (stmt) {
            int stmt_type = npi_get(npiType, stmt.get());
            if (stmt_type == npiEventControl) {
                xdebug::NpiHandleGuard body_stmt(npi_handle(npiStmt, stmt.get()));
                if (body_stmt) {
                    analyze_stmt_with_info(body_stmt.get(), target_signal, current_condition, control_stmt, results);
                }
            } else {
                analyze_stmt_with_info(stmt.get(), target_signal, current_condition, control_stmt, results);
            }
        }
        return;
    }

    if (scope_type == npiNamedBegin) {
        xdebug::NpiHandleGuard internal_scope(npi_handle(npiInternalScope, scope));
        if (internal_scope) {
            analyze_scope_with_info(internal_scope.get(), target_signal, current_condition, control_stmt, results);
            return;
        }
    }

    xdebug::NpiIteratorGuard stmt_iter(npi_iterate(npiStmt, scope));
    if (stmt_iter) {
        while (npiHandle raw_stmt = npi_scan(stmt_iter.get())) {
            xdebug::NpiHandleGuard stmt(raw_stmt);
            analyze_stmt_with_info(stmt.get(), target_signal, current_condition, control_stmt, results);
        }
    }
}

std::vector<ControlDepInfo> ControlDepTracer::trace_control_deps_with_info(const char* signal_name) {
    std::vector<ControlDepInfo> results;

    if (!signal_name || strlen(signal_name) == 0) {
        return results;
    }

    xdebug::NpiHandleGuard signal(npi_handle_by_name(signal_name, NULL));
    if (!signal) {
        return results;
    }

    std::vector<xdebug::NpiHandleGuard> pending_scopes;
    pending_scopes.emplace_back(npi_handle(npiScope, signal.get()));
    if (!pending_scopes.back()) {
        return results;
    }

    for (size_t idx = 0; idx < pending_scopes.size(); ++idx) {
        npiHandle scope = pending_scopes[idx].get();
        if (!scope) continue;
        xdebug::NpiIteratorGuard process_iter(npi_iterate(npiProcess, scope));
        if (process_iter) {
            while (npiHandle raw_process = npi_scan(process_iter.get())) {
                xdebug::NpiHandleGuard process(raw_process);
                analyze_scope_with_info(process.get(), signal_name, NULL, NULL, results);
            }
        }
        xdebug::NpiIteratorGuard sub_iter(npi_iterate(npiInternalScope, scope));
        if (sub_iter) {
            while (npiHandle raw_sub = npi_scan(sub_iter.get())) {
                xdebug::NpiHandleGuard sub(raw_sub);
                if (npi_get(npiType, sub.get()) == npiGenScope) {
                    pending_scopes.push_back(std::move(sub));
                }
            }
        }
    }

    // Remove duplicates based on signal_name + line_no
    std::vector<ControlDepInfo> unique_results;
    std::set<std::pair<std::string, int>> seen;
    for (const auto& dep : results) {
        auto key = std::make_pair(dep.signal_name, dep.line_no);
        if (seen.insert(key).second) {
            unique_results.push_back(dep);
        }
    }

    return unique_results;
}

} // namespace xdebug_design
