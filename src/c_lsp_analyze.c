#include "c_lsp_diagnostics.h"

#include "c_lsp_flow_diagnostics.h"
#include "c_lsp_macros.h"
#include "c_lsp_query.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct Analyzer {
    CLspQuery query;
    CLspDiags *diags;
    StrMap mentioned;
    CLspUndeclared pending;
    CLspLabelFlow labels;
    int suppress_undeclared;
} Analyzer;

static void walk_statement(Analyzer *analyzer, const CNode *stmt);
static void walk_expression(Analyzer *analyzer, const CNode *expr);

static const CNode *first(const CAstNodeList *nodes) {
    return nodes->len ? nodes->items[0] : NULL;
}

static void walk_statements(Analyzer *analyzer, const CAstNodeList *nodes) {
    for (size_t i = 0; i < nodes->len; ++i) walk_statement(analyzer, nodes->items[i]);
}

static void walk_expressions(Analyzer *analyzer, const CAstNodeList *nodes) {
    for (size_t i = 0; i < nodes->len; ++i) walk_expression(analyzer, nodes->items[i]);
}

static CLspBinding *lookup(Analyzer *analyzer, StrView name) {
    size_t index = c_lsp_scope_lookup(&analyzer->query.scopes, name);
    return index == SIZE_MAX ? NULL : &analyzer->query.bindings.items[index];
}

static void push_scope(Analyzer *analyzer) {
    c_lsp_scope_push(&analyzer->query.scopes);
}

static void pop_scope(Analyzer *analyzer) {
    CLspScopes *scopes = &analyzer->query.scopes;
    const StrMap *frame = &scopes->stack.items[scopes->stack.len - 1];
    size_t *order = c_lsp_binding_order(frame);
    c_lsp_report_unused_locals(analyzer->diags, &analyzer->query.bindings, frame, &analyzer->mentioned, order);
    free(order);
    c_lsp_scope_pop(scopes);
}

static bool is_jump(const CNode *stmt) {
    return stmt->kind == C_AST_NODE_ReturnStmt || stmt->kind == C_AST_NODE_BreakStmt ||
           stmt->kind == C_AST_NODE_ContinueStmt || stmt->kind == C_AST_NODE_GotoStmt;
}

static bool is_label(const CNode *stmt) {
    return stmt->kind == C_AST_NODE_LabelStmt || stmt->kind == C_AST_NODE_CaseStmt ||
           stmt->kind == C_AST_NODE_DefaultStmt;
}

static void walk_block(Analyzer *analyzer, const CAstNodeList *body, bool new_scope) {
    if (new_scope) push_scope(analyzer);
    bool jumped = false, reported = false;
    for (size_t i = 0; i < body->len; ++i) {
        const CNode *stmt = body->items[i];
        if (!stmt) continue;
        if (is_label(stmt)) jumped = false;
        if (jumped && !reported && stmt->kind != C_AST_NODE_DeclStmt && stmt->kind != C_AST_NODE_EmptyStmt) {
            c_lsp_diag_add(analyzer->diags, stmt->start, stmt->start.col + 1, C_LSP_DIAG_WARNING,
                           "unreachable-code", SV_LIT("Nothing can reach this: the block already returned or jumped"));
            reported = true;
        }
        walk_statement(analyzer, stmt);
        if (is_jump(stmt)) jumped = true;
    }
    if (new_scope) pop_scope(analyzer);
}

static void walk_declaration(Analyzer *analyzer, const CNode *decl) {
    if (!decl) return;
    CLspQuery *query = &analyzer->query;
    c_lsp_check_record_definitions(analyzer->diags, decl);
    c_lsp_query_register_local_tags(query, decl);
    for (size_t i = 0; i < decl->kids.len; ++i) {
        const CNode *entry = decl->kids.items[i];
        if (entry->kind != C_AST_NODE_Declarator || !entry->name.len) continue;
        CLspBindingKind kind = C_LSP_BIND_VARIABLE;
        if (decl->flags & C_AST_FLAG_Typedef) {
            kind = C_LSP_BIND_TYPEDEF;
            c_lsp_register_typedef(&query->types, entry, true);
        } else if (entry->type.fields.is_function) {
            kind = C_LSP_BIND_FUNCTION;
        }
        const CLspBinding *outer = lookup(analyzer, str_view(&entry->name));
        if (outer && outer->scope > 0 && outer->kind == C_LSP_BIND_VARIABLE && kind == C_LSP_BIND_VARIABLE)
            c_lsp_diag_take(analyzer->diags, entry->name_pos, entry->name_end_col, C_LSP_DIAG_HINT, "shadowed-variable",
                str_printf("`%s` hides the one declared on line %d", str_cstr(&entry->name), outer->pos.line + 1));
        CLspBinding binding;
        c_lsp_binding_make(&binding, entry, kind, decl->flags | entry->flags, SV_LIT(""));
        binding.is_definition = true;
        binding.used = kind == C_LSP_BIND_FUNCTION || (binding.flags & C_AST_FLAG_Extern);
        c_lsp_binding_declare(&query->bindings, &query->scopes, binding);
        // The name is already in scope when its initializer is walked.
        walk_expressions(analyzer, &entry->kids);
    }
}

static void walk_statement(Analyzer *analyzer, const CNode *stmt) {
    if (!stmt) return;
    CLspDiags *diags = analyzer->diags;
    const CNode *head = first(&stmt->kids);
    const CNode *body = first(&stmt->body);
    switch (stmt->kind) {
        case C_AST_NODE_CompoundStmt:
            walk_block(analyzer, &stmt->body, true);
            break;
        case C_AST_NODE_DeclStmt:
            walk_declaration(analyzer, head);
            break;
        case C_AST_NODE_IfStmt:
            c_lsp_check_condition(diags, head, "if");
            walk_expression(analyzer, head);
            c_lsp_check_empty_if(diags, stmt);
            walk_statement(analyzer, body);
            walk_statement(analyzer, first(&stmt->orelse));
            break;
        case C_AST_NODE_WhileStmt:
            c_lsp_check_condition(diags, head, "while");
            walk_expression(analyzer, head);
            walk_statement(analyzer, body);
            break;
        case C_AST_NODE_DoStmt:
            walk_statement(analyzer, body);
            c_lsp_check_condition(diags, head, "while");
            walk_expression(analyzer, head);
            break;
        case C_AST_NODE_ForStmt:
            push_scope(analyzer);
            if (head && head->kind == C_AST_NODE_DeclStmt) walk_declaration(analyzer, first(&head->kids));
            else walk_statement(analyzer, head);
            for (size_t i = 1; i < stmt->kids.len; ++i) walk_expression(analyzer, stmt->kids.items[i]);
            walk_statement(analyzer, body);
            pop_scope(analyzer);
            break;
        case C_AST_NODE_SwitchStmt:
            walk_expression(analyzer, head);
            c_lsp_check_switch(diags, stmt);
            walk_statement(analyzer, body);
            break;
        case C_AST_NODE_CaseStmt:
        case C_AST_NODE_DefaultStmt:
            walk_expressions(analyzer, &stmt->kids);
            walk_statement(analyzer, body);
            break;
        case C_AST_NODE_LabelStmt:
            walk_statement(analyzer, body);
            break;
        case C_AST_NODE_GotoStmt:
            c_lsp_labels_goto(&analyzer->labels, stmt);
            walk_expressions(analyzer, &stmt->kids);
            break;
        case C_AST_NODE_ExprStmt:
            c_lsp_check_discarded_expression(diags, head, &analyzer->query.scopes);
            walk_expression(analyzer, head);
            walk_statements(analyzer, &stmt->body);
            break;
        case C_AST_NODE_ReturnStmt:
        case C_AST_NODE_StaticAssert:
            walk_expressions(analyzer, &stmt->kids);
            break;
        default:
            walk_expressions(analyzer, &stmt->kids);
            walk_statements(analyzer, &stmt->body);
            break;
    }
}

static bool can_report_undeclared(const Analyzer *analyzer) {
    return !analyzer->query.includes.opaque && !analyzer->query.frontend.errors.len && !analyzer->suppress_undeclared;
}

static void resolve_use(Analyzer *analyzer, const CNode *node) {
    if (!node->name.len) return;
    StrView name = str_view(&node->name);
    CLspBinding *binding = lookup(analyzer, name);
    if (binding) binding->used = true;
    else if (can_report_undeclared(analyzer) && !strmap_has(&analyzer->query.macros, name))
        c_lsp_undeclared_add(&analyzer->pending, &analyzer->mentioned, node);
}

// Type strings are borrowed from the AST. The walker changes only the copied flags.
static CType expression_type(Analyzer *analyzer, const CNode *expr) {
    if (!expr) return (CType){0};
    const CNode *head = first(&expr->kids);
    StrView name = str_view(&expr->name);
    switch (expr->kind) {
        case C_AST_NODE_Ident:
        case C_AST_NODE_Call: {
            const CLspBinding *binding = name.len ? lookup(analyzer, name) : NULL;
            CType type = binding && binding->type ? *binding->type : (CType){0};
            if (expr->kind == C_AST_NODE_Call) type.fields.is_function = false;
            return type;
        }
        case C_AST_NODE_Paren:
            return expression_type(analyzer, head);
        case C_AST_NODE_Cast:
        case C_AST_NODE_CompoundLiteral:
            return head ? head->type : (CType){0};
        case C_AST_NODE_Member:
        case C_AST_NODE_Arrow: {
            if (!head) return (CType){0};
            CType type = expression_type(analyzer, head);
            const CNode *field = c_lsp_find_field(c_lsp_find_record(&analyzer->query.types, &type), name);
            return field ? field->type : (CType){0};
        }
        case C_AST_NODE_Index: {
            CType type = expression_type(analyzer, head);
            if (type.fields.array_dims > 0) --type.fields.array_dims;
            else if (type.fields.pointers > 0) --type.fields.pointers;
            return type;
        }
        case C_AST_NODE_Unary: {
            if (!head) return (CType){0};
            CType type = expression_type(analyzer, head);
            if (sv_eq_cstr(name, "*")) {
                if (type.fields.pointers > 0) --type.fields.pointers;
                if (type.fields.pointers == 0 && type.fields.array_dims > 0) --type.fields.array_dims;
            } else if (sv_eq_cstr(name, "&")) {
                ++type.fields.pointers;
            }
            return type;
        }
        default:
            return (CType){0};
    }
}

static void check_member(Analyzer *analyzer, const CNode *expr) {
    if (!expr->name.len || !expr->kids.len || !can_report_undeclared(analyzer)) return;
    CType type = expression_type(analyzer, first(&expr->kids));
    if (!type.base.len) return;
    const CLspTypes *types = &analyzer->query.types;
    const CNode *record = c_lsp_find_record(types, &type);
    if (!record || !record->body.len || c_lsp_find_field(record, str_view(&expr->name))) return;
    // Anonymous members can put fields in this record by promotion.
    for (size_t i = 0; i < record->body.len; ++i) {
        const CNode *field = record->body.items[i];
        if ((field->kind == C_AST_NODE_Field && !field->name.len) || field->kind == C_AST_NODE_RecordDecl) return;
    }
    CType resolved = {0};
    c_lsp_resolve_typedef(types, &type, &resolved);
    c_lsp_diag_take(analyzer->diags, expr->name_pos, expr->name_end_col, C_LSP_DIAG_ERROR, "no-such-member",
        str_printf("`%s` has no member named `%s`", str_cstr(&resolved.base), str_cstr(&expr->name)));
    c_ast_type_clear(&resolved);
}

static bool count_conversions(StrView format, bool scanning, int *out) {
    int count = 0;
    for (size_t i = 0; i < format.len; i++) {
        if (format.ptr[i] != '%') continue;
        i++;
        if (i >= format.len) return false;  // a trailing `%` is its own problem
        if (format.ptr[i] == '%') continue;
        // In the scanf family a `*` right after the `%` suppresses
        // the assignment, so the conversion takes no argument at
        // all; in the printf family the same character asks for one
        // more. Getting this backwards makes every `%*[^\n]` a
        // false report.
        bool suppressed = false;
        if (scanning && format.ptr[i] == '*') {
            suppressed = true;
            i++;
        }
        // Flags.
        while (i < format.len && strchr("-+ #0'", format.ptr[i]) != NULL) i++;
        // Width, which in the printf family may itself be an argument.
        if (!scanning && i < format.len && format.ptr[i] == '*') {
            count++;
            i++;
        } else {
            const size_t digits_at = i;
            while (i < format.len && isdigit((unsigned char)format.ptr[i]) != 0) i++;
            // A positional `%2$s`: the count is no longer the number
            // of conversions, so this check has nothing to say.
            if (i < format.len && format.ptr[i] == '$' && i > digits_at) return false;
        }
        // Precision.
        if (i < format.len && format.ptr[i] == '.') {
            i++;
            if (i < format.len && format.ptr[i] == '*') {
                count++;
                i++;
            } else {
                while (i < format.len && isdigit((unsigned char)format.ptr[i]) != 0) i++;
            }
        }
        // Length modifier. `m` is one in the scanf family (allocate
        // the result) and a whole conversion in the printf family
        // (the text of errno), so it belongs on different sides of
        // this line depending on which we are reading.
        while (i < format.len && strchr("hlLqjzt", format.ptr[i]) != NULL) i++;
        if (scanning) {
            while (i < format.len && (format.ptr[i] == 'm' || format.ptr[i] == 'a')) i++;
        }
        if (i >= format.len) return false;
        // A scanset: `%[^\n]`, `%[]abc]`. Everything up to the
        // closing bracket is the conversion, `%` included.
        if (format.ptr[i] == '[') {
            i++;
            if (i < format.len && format.ptr[i] == '^') i++;
            if (i < format.len && format.ptr[i] == ']') i++;
            while (i < format.len && format.ptr[i] != ']') i++;
            if (i >= format.len) return false;  // an unclosed scanset
            if (!suppressed) count++;
            continue;
        }
        if (!scanning && format.ptr[i] == 'm') continue;  // glibc's `%m`, which takes no argument
        if (!suppressed) count++;
    }
    *out = count;
    return true;
}

static int format_arg(StrView name) {
    static const char *const functions[][9] = {
        {"printf", "scanf", "wprintf", "wscanf", NULL},
        {"fprintf", "sprintf", "dprintf", "fscanf", "sscanf", "asprintf", "fwprintf", "swscanf", "syslog"},
        {"snprintf", "swprintf", NULL},
    };
    for (size_t i = 0; i < sizeof functions / sizeof functions[0]; ++i)
        for (size_t j = 0; j < 9 && functions[i][j]; ++j)
            if (sv_eq_cstr(name, functions[i][j])) return (int)i;
    return -1;
}

static void check_call(CLspDiags *diags, const CNode *call) {
    StrView name = str_view(&call->name);
    int index = format_arg(name);
    if (index < 0) return;
    size_t at = (size_t)index + 1;  // child zero is the callee
    if (call->kids.len <= at) return;
    const CNode *format = call->kids.items[at];
    if (format->kind != C_AST_NODE_StrLit || (format->flags & C_AST_FLAG_AttrUnused)) return;
    int expected;
    bool scanning = sv_find(name, SV_LIT("scanf"), 0) != SV_NPOS;
    if (!count_conversions(str_view(&format->str_value), scanning, &expected)) return;
    int given = (int)(call->kids.len - at - 1);
    if (given == expected) return;
    c_lsp_diag_take(diags, format->start, format->end.col, C_LSP_DIAG_WARNING, "format-argument-count",
        str_printf("This format asks for %d argument%s, but %d %s passed", expected, expected == 1 ? "" : "s",
                   given, given == 1 ? "was" : "were"));
}

static void walk_expression(Analyzer *analyzer, const CNode *expr) {
    if (!expr) return;
    CLspDiags *diags = analyzer->diags;
    switch (expr->kind) {
        case C_AST_NODE_Ident:
            resolve_use(analyzer, expr);
            break;
        case C_AST_NODE_Member:
        case C_AST_NODE_Arrow:
            walk_expression(analyzer, first(&expr->kids));
            check_member(analyzer, expr);
            break;
        case C_AST_NODE_Call: {
            check_call(diags, expr);
            const CLspMacro *macro = strmap_get(&analyzer->query.macros, str_view(&expr->name));
            // Function-like macro arguments are text, not necessarily expressions.
            bool text_arguments = macro && macro->function_like;
            analyzer->suppress_undeclared += text_arguments;
            walk_expressions(analyzer, &expr->kids);
            analyzer->suppress_undeclared -= text_arguments;
            break;
        }
        case C_AST_NODE_Assign:
            c_lsp_check_self_assignment(diags, expr);
            walk_expressions(analyzer, &expr->kids);
            break;
        case C_AST_NODE_Binary:
            c_lsp_check_bitwise_precedence(diags, expr);
            walk_expressions(analyzer, &expr->kids);
            break;
        case C_AST_NODE_CharLit:
            c_lsp_check_character_literal(diags, expr);
            break;
        case C_AST_NODE_TypeName:
        case C_AST_NODE_Number:
        case C_AST_NODE_StrLit:
            break;
        case C_AST_NODE_StmtExpr:
            walk_block(analyzer, &expr->body, true);
            break;
        case C_AST_NODE_Designator:
            if (expr->kids.len) walk_expression(analyzer, expr->kids.items[expr->kids.len - 1]);
            break;
        default:
            walk_expressions(analyzer, &expr->kids);
            walk_statements(analyzer, &expr->body);
            break;
    }
}

static void walk_function(Analyzer *analyzer, const CNode *function) {
    CLspQuery *query = &analyzer->query;
    push_scope(analyzer);
    const StrMap *params = &query->scopes.stack.items[query->scopes.stack.len - 1];
    for (size_t i = 0; i < function->params.len; ++i) {
        const CNode *param = function->params.items[i];
        StrView name = str_view(&param->name);
        if (!name.len || sv_eq_cstr(name, "...")) continue;
        if (strmap_has(params, name))
            c_lsp_diag_take(analyzer->diags, param->name_pos, param->name_end_col, C_LSP_DIAG_ERROR,
                            "duplicate-parameter",
                            str_printf("`%s` is already a parameter of this function", str_cstr(&param->name)));
        CLspBinding binding;
        c_lsp_binding_make(&binding, param, C_LSP_BIND_PARAMETER, param->flags, SV_LIT(""));
        binding.used = true;
        c_lsp_binding_declare(&query->bindings, &query->scopes, binding);
    }
    c_lsp_labels_begin(&analyzer->labels, function);
    walk_block(analyzer, &function->body, false);
    c_lsp_check_returns(analyzer->diags, function, &query->types, &query->scopes, &query->bindings);
    c_lsp_labels_report(analyzer->diags, &analyzer->labels, &analyzer->mentioned);
    pop_scope(analyzer);
}

static void walk_file(Analyzer *analyzer) {
    const CAstNodeList *body = &analyzer->query.unit->body;
    for (size_t i = 0; i < body->len; ++i) {
        const CNode *node = body->items[i];
        if (node->kind == C_AST_NODE_FunctionDef) {
            walk_function(analyzer, node);
        } else if (node->kind == C_AST_NODE_MacroDecl) {
            // Mark identifiers in the macro's arguments before entering its body.
            for (size_t j = 0; j < node->kids.len; ++j) {
                const CNode *arg = node->kids.items[j];
                if (arg->kind != C_AST_NODE_Ident) continue;
                CLspBinding *binding = lookup(analyzer, str_view(&arg->name));
                if (binding) binding->used = true;
            }
            ++analyzer->suppress_undeclared;
            push_scope(analyzer);
            walk_statements(analyzer, &node->body);
            pop_scope(analyzer);
            --analyzer->suppress_undeclared;
        } else if (node->kind == C_AST_NODE_Declaration) {
            c_lsp_check_record_definitions(analyzer->diags, node);
            for (size_t j = 0; j < node->kids.len; ++j) {
                const CNode *entry = node->kids.items[j];
                if (entry->kind == C_AST_NODE_Declarator) walk_expressions(analyzer, &entry->kids);
            }
        } else if (node->kind == C_AST_NODE_StaticAssert) {
            walk_expressions(analyzer, &node->kids);
        }
    }
}

void c_lsp_analyze_diagnostics(const StrView *lines, size_t count, StrView directory, StrView filename,
                               int max_line_length, CLspDiags *out) {
    *out = (CLspDiags){0};
    Analyzer analyzer = {.diags = out};
    c_lsp_query_init_with_diagnostics(&analyzer.query, lines, count, directory, out);
    analyzer.mentioned = c_lsp_unanalyzed_names(&analyzer.query.frontend);
    c_lsp_undeclared_init(&analyzer.pending);
    c_lsp_report_parse_errors(out, &analyzer.query.frontend);
    c_lsp_report_directives(out, &analyzer.query.frontend, &analyzer.query.includes);
    walk_file(&analyzer);
    c_lsp_undeclared_flush(out, &analyzer.pending);
    if (filename.len <= 2 || !sv_ends_with(filename, SV_LIT(".h")))
        c_lsp_report_unused_file_scope(out, &analyzer.query.bindings, &analyzer.mentioned);
    c_lsp_report_line_lengths(out, lines, count, max_line_length);
    c_lsp_diags_sort(out);

    c_lsp_labels_free(&analyzer.labels);
    c_lsp_undeclared_free(&analyzer.pending);
    strmap_free(&analyzer.mentioned);
    c_lsp_query_free(&analyzer.query);
}
