#include "c_lsp_diagnostics.h"

#include "base/sort.h"

#include <ctype.h>

void c_lsp_diag_take(CLspDiags *list, CPos start, int end, CLspDiagSeverity severity, const char *code, Str message) {
    array_push(list, ((CLspDiag){start.line, start.col, end > start.col ? end : start.col + 1,
                               severity, code, message}));
}

void c_lsp_diag_add(CLspDiags *list, CPos start, int end, CLspDiagSeverity severity, const char *code, StrView message) {
    c_lsp_diag_take(list, start, end, severity, code, str_from(message));
}

static int compare(const void *a, const void *b, void *context) {
    (void)context;
    const CLspDiag *left = a, *right = b;
    if (left->line != right->line) return (left->line > right->line) - (left->line < right->line);
    return (left->start > right->start) - (left->start < right->start);
}

void c_lsp_diags_sort(CLspDiags *list) {
    sort_stable(list->items, list->len, sizeof(CLspDiag), compare, NULL);
}

void c_lsp_diags_free(CLspDiags *list) {
    for (size_t i = 0; i < list->len; ++i) str_free(&list->items[i].message);
    array_free(list);
}

void c_lsp_report_parse_errors(CLspDiags *list, const CAstFrontend *frontend) {
    for (size_t i = 0; i < frontend->errors.len; ++i) {
        const CAstFrontendError *error = &frontend->errors.items[i];
        CAstLexSpan span = error->span;
        int end = span.start.line == span.end.line ? span.end.col : span.start.col + 1;
        c_lsp_diag_add(list, span.start, end, C_LSP_DIAG_ERROR, error->code, str_view(&error->message));
    }
}

void c_lsp_report_directives(CLspDiags *list, const CAstFrontend *frontend, const CLspIncludes *includes) {
    StrMap seen;
    strmap_init(&seen, sizeof(const CAstFrontendDirective *));
    for (size_t i = 0; i < frontend->directives.len; ++i) {
        const CAstFrontendDirective *record = &frontend->directives.items[i];
        const CAstDirective *d = &record->parsed;
        const int line = record->span.start.line;
        if (d->kind == C_AST_PP_UNDEF && d->name.len) strmap_remove(&seen, d->name, NULL);
        if (d->kind == C_AST_PP_DEFINE && d->name.len) {
            const CAstFrontendDirective **slot = strmap_put(&seen, d->name, NULL);
            const CAstFrontendDirective *previous = *slot;
            if (record->active && previous && previous->active && !sv_eq(d->body, previous->parsed.body)) {
                Str message = str_from_cstr("`");
                str_append(&message, d->name);
                str_appendf(&message, "` was already defined differently on line %d", previous->span.start.line + 1);
                c_lsp_diag_take(list, (CPos){line, d->name_col}, d->name_end_col, C_LSP_DIAG_WARNING, "macro-redefined", message);
            }
            *slot = record;
        }
        // Report a missing local header only when some include actually resolved.
        if (d->kind == C_AST_PP_INCLUDE && record->active && !d->angled && d->header.len &&
            strmap_len(&includes->resolved) && !c_lsp_resolved_include(includes, d->header).len) {
            Str message = str_from_cstr("No file named `");
            str_append(&message, d->header);
            str_append_cstr(&message, "` in this file's directory or its project's `include`");
            c_lsp_diag_take(list, (CPos){line, d->header_col}, d->header_end_col, C_LSP_DIAG_HINT, "include-not-found", message);
        }
    }
    strmap_free(&seen);
}

void c_lsp_report_line_lengths(CLspDiags *list, const StrView *lines, size_t count, int limit) {
    if (limit <= 0) return;
    for (size_t i = 0; i < count; ++i) {
        int length = (int)lines[i].len;
        if (length <= limit) continue;
        c_lsp_diag_take(list, (CPos){(int)i, limit}, length, C_LSP_DIAG_HINT, "line-too-long",
            str_printf("This line is %d columns wide; the limit here is %d", length, limit));
    }
}

static void check_duplicates(CLspDiags *list, const CNode *record, bool enumeration) {
    StrMap seen;
    strmap_init(&seen, sizeof(int));
    for (size_t i = 0; i < record->body.len; ++i) {
        const CNode *member = record->body.items[i];
        if (!enumeration) {
            for (size_t j = 0; j < member->kids.len; ++j) {
                const CNode *child = member->kids.items[j];
                if (child->kind == C_AST_NODE_RecordDecl) check_duplicates(list, child, false);
            }
        }
        const CNodeKind kind = enumeration ? C_AST_NODE_Enumerator : C_AST_NODE_Field;
        if (member->kind != kind || !member->name.len) continue;
        bool added;
        int *line = strmap_put(&seen, str_view(&member->name), &added);
        if (added) {
            *line = member->name_pos.line;
        } else {
            Str message = str_from_cstr("`");
            str_append(&message, str_view(&member->name));
            const char *role = enumeration ? "constant of this enum" : "member";
            str_appendf(&message, "` is already a %s, on line %d", role, *line + 1);
            c_lsp_diag_take(list, member->name_pos, member->name_end_col, C_LSP_DIAG_ERROR,
                enumeration ? "duplicate-enumerator" : "duplicate-member", message);
        }
    }
    strmap_free(&seen);
}

void c_lsp_check_record_definitions(CLspDiags *list, const CNode *declaration) {
    for (size_t i = 0; i < declaration->kids.len; ++i) {
        const CNode *child = declaration->kids.items[i];
        if (child->kind == C_AST_NODE_RecordDecl || child->kind == C_AST_NODE_EnumDecl)
            check_duplicates(list, child, child->kind == C_AST_NODE_EnumDecl);
    }
}

void c_lsp_check_condition(CLspDiags *list, const CNode *condition, const char *keyword) {
    if (!condition || condition->kind != C_AST_NODE_Assign || !sv_eq_cstr(str_view(&condition->name), "=")) return;
    c_lsp_diag_take(list, condition->name_pos, condition->name_pos.col + 1, C_LSP_DIAG_WARNING, "assign-in-condition",
        str_printf("This `%s` condition assigns, it does not compare. Write `==` to compare, "
                   "or wrap it in another pair of parentheses to say the assignment is deliberate", keyword));
}

void c_lsp_check_empty_if(CLspDiags *list, const CNode *statement) {
    if (!statement->body.len) return;
    const CNode *body = statement->body.items[0];
    if (!body || body->kind != C_AST_NODE_EmptyStmt) return;
    c_lsp_diag_add(list, body->start, body->start.col + 1, C_LSP_DIAG_WARNING, "empty-if-body",
                   SV_LIT("This `if` does nothing: the `;` right after the condition is its whole body"));
}

void c_lsp_check_bitwise_precedence(CLspDiags *list, const CNode *expression) {
    StrView op = str_view(&expression->name);
    if (op.len != 1 || (op.ptr[0] != '&' && op.ptr[0] != '|' && op.ptr[0] != '^') || expression->kids.len < 2)
        return;
    const CNode *rhs = expression->kids.items[1];
    if (rhs->kind != C_AST_NODE_Binary) return;
    StrView comparison = str_view(&rhs->name);
    if (!sv_eq_cstr(comparison, "==") && !sv_eq_cstr(comparison, "!=") && !sv_eq_cstr(comparison, "<") &&
        !sv_eq_cstr(comparison, ">") && !sv_eq_cstr(comparison, "<=") && !sv_eq_cstr(comparison, ">=")) return;
    c_lsp_diag_take(list, expression->name_pos, expression->name_end_col, C_LSP_DIAG_WARNING, "bitwise-precedence",
        str_printf("`%c` binds looser than `%s`, so this reads as `a %c (b %s c)`. "
                   "Parenthesize the `%c` if that is not what you meant",
                   op.ptr[0], str_cstr(&rhs->name), op.ptr[0], str_cstr(&rhs->name), op.ptr[0]));
}

static bool append_lvalue(Str *out, const CNode *node) {
    if (!node) return false;
    if (node->kind == C_AST_NODE_Ident) {
        str_append(out, str_view(&node->name));
        return node->name.len != 0;
    }
    if (!node->kids.len) return false;
    if (node->kind == C_AST_NODE_Paren) return append_lvalue(out, node->kids.items[0]);
    if ((node->kind == C_AST_NODE_Member || node->kind == C_AST_NODE_Arrow) && node->name.len &&
        append_lvalue(out, node->kids.items[0])) {
        str_append_cstr(out, node->kind == C_AST_NODE_Arrow ? "->" : ".");
        str_append(out, str_view(&node->name));
        return true;
    }
    return false;
}

void c_lsp_check_self_assignment(CLspDiags *list, const CNode *expression) {
    if (!sv_eq_cstr(str_view(&expression->name), "=") || expression->kids.len < 2) return;
    Str left = {0}, right = {0};
    if (append_lvalue(&left, expression->kids.items[0]) && append_lvalue(&right, expression->kids.items[1]) &&
        sv_eq(str_view(&left), str_view(&right))) {
        c_lsp_diag_take(list, expression->name_pos, expression->name_pos.col + 1, C_LSP_DIAG_WARNING, "self-assignment",
            str_printf("`%s` is assigned to itself, which does nothing", str_cstr(&left)));
    }
    str_free(&left);
    str_free(&right);
}

void c_lsp_check_character_literal(CLspDiags *list, const CNode *expression) {
    StrView raw = str_view(&expression->name);
    size_t open = sv_find_char(raw, '\'', 0);
    if (open == SV_NPOS) return;
    size_t count = 0;
    for (size_t i = open + 1; i < raw.len && raw.ptr[i] != '\''; ++i) {
        ++count;
        if (raw.ptr[i] != '\\') continue;
        if (++i >= raw.len) break;
        char kind = raw.ptr[i];
        if (kind == 'x') {
            while (i + 1 < raw.len && isxdigit((unsigned char)raw.ptr[i + 1])) ++i;
        } else if (kind == 'u' || kind == 'U') {
            size_t want = kind == 'u' ? 4 : 8;
            for (size_t k = 0; k < want && i + 1 < raw.len && isxdigit((unsigned char)raw.ptr[i + 1]); ++k) ++i;
        } else if (kind >= '0' && kind <= '7') {
            for (size_t k = 0; k < 2 && i + 1 < raw.len && raw.ptr[i + 1] >= '0' && raw.ptr[i + 1] <= '7'; ++k) ++i;
        }
    }
    if (count > 1)
        c_lsp_diag_take(list, expression->start, expression->end.col, C_LSP_DIAG_WARNING, "multi-character-constant",
            str_printf("A character constant with %zu characters in it has an implementation-defined value. "
                       "Did you mean double quotes?", count));
}
