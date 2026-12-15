#include "r_lsp_flow.h"

#include "r_lsp_vocab.h"
#include "r_lsp_signature.h"

static const RAstNode *node_at(const RAst *ast, int index) {
    static const RAstNode empty = {0};
    return index >= 0 && (size_t)index < ast->nodes.len ? &ast->nodes.items[index] : &empty;
}

bool r_lsp_check_condition(RDiagnostics *out, const RAst *ast, int index, const char *keyword) {
    const RAstNode *node = node_at(ast, index);
    if (node->kind != R_AST_BINARY) return false;
    StrView op = str_view(&node->text);
    if (sv_eq_cstr(op, "=")) {
        r_lsp_diagnostic_add(out, node->range, R_DIAG_ERROR, "assignment-in-condition",
                             str_printf("'=' assigns, it does not compare. Write '==' to test equality in a '%s' condition.",
                                        keyword));
        return true;
    }
    if (sv_eq_cstr(op, "<-") || sv_eq_cstr(op, "<<-")) {
        r_lsp_diagnostic_add(out, node->range, R_DIAG_WARNING, "assignment-in-condition",
                             str_printf("This '%s' condition assigns rather than compares. Write '==' if a test was meant.",
                                        keyword));
    } else if (sv_eq_cstr(op, "&") || sv_eq_cstr(op, "|")) {
        r_lsp_diagnostic_add(out, node->range, R_DIAG_WARNING, "vector-logic-in-condition",
                             str_printf("'%c' works elementwise over whole vectors. In an '%s' condition write '%c%c'.",
                                        op.ptr[0], keyword, op.ptr[0], op.ptr[0]));
    }
    return false;
}

int r_lsp_check_block_step(RDiagnostics *out, const RAst *ast, int statement, int previous_stop_line) {
    const RAstNode *node = node_at(ast, statement);
    if (previous_stop_line >= 0) {
        r_lsp_diagnostic_add(out, node->range, R_DIAG_HINT, "unreachable-code",
                             str_printf("This never runs: the statement at line %d always leaves the function.",
                                        previous_stop_line + 1));
    }
    if (node->kind == R_AST_CALL && node->kids.len) {
        const RAstNode *callee = node_at(ast, node->kids.items[0]);
        StrView name = str_view(&callee->text);
        if (callee->kind == R_AST_IDENT && (sv_eq_cstr(name, "return") || sv_eq_cstr(name, "stop"))) {
            return node->range.line;
        }
    }
    return -1;
}

void r_lsp_check_namespace(RDiagnostics *out, const RAst *ast, int index) {
    const RAstNode *node = node_at(ast, index);
    if (node->kids.len < 2) return;
    const RAstNode *package = node_at(ast, node->kids.items[0]);
    const RAstNode *name = node_at(ast, node->kids.items[1]);
    if (package->kind != R_AST_IDENT || name->kind != R_AST_IDENT) return;
    StrView pkg = str_view(&package->text);
    if (!r_lsp_is_base_package(pkg)) return;
    const RLspFunctionEntry *entry = r_lsp_find_function(str_view(&name->text));
    if (entry && !sv_eq_cstr(pkg, entry->package)) {
        Str message = str_from(SV_LIT("'"));
        str_append(&message, str_view(&name->text));
        str_append(&message, SV_LIT("' is exported by "));
        str_append_cstr(&message, entry->package);
        str_append(&message, SV_LIT(", not by "));
        str_append(&message, pkg);
        str_push(&message, '.');
        r_lsp_diagnostic_add(out, name->range, R_DIAG_WARNING, "wrong-package", message);
    }
}

void r_lsp_check_comparison(RDiagnostics *out, const RAst *ast, int index) {
    const RAstNode *node = node_at(ast, index);
    for (size_t i = 0; i < node->kids.len; ++i) {
        RAstKind kind = node_at(ast, node->kids.items[i])->kind;
        if (kind == R_AST_NA) {
            r_lsp_diagnostic_add(out, node->range, R_DIAG_WARNING, "na-comparison",
                                 str_from(SV_LIT("Comparing with NA always gives NA. Use is.na(x) instead.")));
            return;
        }
        if (kind == R_AST_NULL) {
            r_lsp_diagnostic_add(out, node->range, R_DIAG_WARNING, "null-comparison",
                                 str_from(SV_LIT("Comparing with NULL gives a zero-length result. Use is.null(x) instead.")));
            return;
        }
    }
}

void r_lsp_check_sequence(RDiagnostics *out, const RAst *ast, const StrView *lines, size_t count, int index) {
    const RAstNode *node = node_at(ast, index);
    if (node->kids.len < 2) return;
    const RAstNode *from = node_at(ast, node->kids.items[0]);
    const RAstNode *to = node_at(ast, node->kids.items[1]);
    if (from->kind != R_AST_NUM || !sv_eq_cstr(str_view(&from->text), "1") ||
        to->kind != R_AST_CALL || !to->kids.len) return;
    const RAstNode *callee = node_at(ast, to->kids.items[0]);
    if (callee->kind != R_AST_IDENT) return;

    StrView name = str_view(&callee->text);
    StrView upper = r_lsp_first_line(lines, count, to->range);
    StrView argument = upper, replacement;
    if (sv_eq_cstr(name, "length")) {
        replacement = SV_LIT("seq_along(");
        if (to->args.len) argument = r_lsp_first_line(lines, count, node_at(ast, to->args.items[0].value)->range);
    } else if (sv_eq_cstr(name, "nrow") || sv_eq_cstr(name, "ncol") ||
               sv_eq_cstr(name, "NROW") || sv_eq_cstr(name, "NCOL")) {
        replacement = SV_LIT("seq_len(");
    } else {
        return;
    }
    Str message = str_from(SV_LIT("1:"));
    str_append(&message, upper);
    str_append(&message, SV_LIT(" counts down to 1 when it is zero. Use "));
    str_append(&message, replacement);
    str_append(&message, argument);
    str_append(&message, SV_LIT(")."));
    r_lsp_diagnostic_add(out, node->range, R_DIAG_WARNING, "seq-length", message);
}

void r_lsp_check_shadow(RDiagnostics *out, StrView name, RLexRange range, RAstKind value_kind) {
    if (value_kind == R_AST_FUNCTION) return;
    bool logical = sv_eq_cstr(name, "T") || sv_eq_cstr(name, "F");
    if (!logical && !sv_eq_cstr(name, "c") && !sv_eq_cstr(name, "t") && !sv_eq_cstr(name, "pi")) return;

    Str message = str_from(SV_LIT("'"));
    str_append(&message, name);
    str_append(&message, SV_LIT("' is also a base R name; assigning to it shadows "));
    str_append(&message, logical ? SV_LIT("the logical constant") : SV_LIT("base::"));
    if (!logical) str_append(&message, name);
    str_append(&message, SV_LIT(" for the rest of this scope."));
    r_lsp_diagnostic_add(out, range, R_DIAG_HINT, "shadow-base", message);
}
