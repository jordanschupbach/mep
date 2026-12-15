#include "apl_lsp_bindings.h"

#include <ctype.h>

static StrView trim(StrView text) {
    size_t start = 0, end = text.len;
    while (start < end && isspace((unsigned char)text.ptr[start])) start++;
    while (end > start && isspace((unsigned char)text.ptr[end - 1])) end--;
    return sv_sub(text, start, end - start);
}

AplAssignment apl_lsp_assignment(const AplTokens *lines, size_t count, size_t row, StrView source, size_t name_index,
                                 StrView namespace_name, bool inside_function, AplBindingExists exists,
                                 const void *context) {
    AplAssignment assignment = {0};
    if (row >= count) return assignment;
    const AplTokens *line = &lines[row];
    size_t code_count = line->len;
    const AplToken *comment = NULL;
    if (code_count && line->items[code_count - 1].kind == APL_TOK_COMMENT) comment = &line->items[--code_count];
    if (name_index >= code_count || code_count - name_index < 2 ||
        line->items[name_index + 1].kind != APL_TOK_ASSIGN) return assignment;
    const bool dfn = name_index + 2 < code_count && line->items[name_index + 2].kind == APL_TOK_LBRACE;
    if (!dfn && inside_function) return assignment;

    const AplToken *name = &line->items[name_index];
    assignment.name = name->text;
    if (name->kind == APL_TOK_QUAL_NAME) {
        const size_t dot = sv_rfind_char(name->text, '.');
        if (dot != SV_NPOS) assignment.name = sv_tail(name->text, dot + 1);
        assignment.qualified = str_from(name->text);
    } else {
        if (namespace_name.ptr) {
            str_append(&assignment.qualified, namespace_name);
            str_push(&assignment.qualified, '.');
        }
        str_append(&assignment.qualified, assignment.name);
    }
    if (!dfn && exists && exists(str_view(&assignment.qualified), context)) {
        str_free(&assignment.qualified);
        return assignment;
    }

    assignment.defines = true;
    assignment.kind = dfn ? APL_DEF_DFN : APL_DEF_VARIABLE;
    StrView header = sv_tail(source, (size_t)name->col);
    if (dfn) {
        const size_t lamp = sv_find(header, SV_LIT("⍝"), 0);
        if (lamp != SV_NPOS) header.len = lamp;
        if (name_index + 3 == code_count) assignment.doc = apl_lsp_comment_doc(lines, count, row, false);
        if (!assignment.doc.len) {
            str_free(&assignment.doc);
            assignment.doc = apl_lsp_comment_doc(lines, count, row, true);
        }
    } else if (comment) {
        assignment.doc = str_from(apl_lsp_comment_text(comment->text));
        header.len = (size_t)(comment->col - name->col);
    } else {
        assignment.doc = apl_lsp_comment_doc(lines, count, row, true);
    }
    assignment.header = trim(header);
    return assignment;
}

void apl_lsp_assignment_free(AplAssignment *assignment) {
    str_free(&assignment->qualified);
    str_free(&assignment->doc);
    *assignment = (AplAssignment){0};
}

AplDfnUse apl_lsp_dfn_use(const AplBracketStack *stack, const AplToken *token, const AplToken *next) {
    if (!stack->brace_count) return (AplDfnUse){APL_DFN_USE_NONE, -1};
    if (sv_eq(token->text, SV_LIT("⍺"))) {
        if (next && next->kind == APL_TOK_ASSIGN)
            return (AplDfnUse){APL_DFN_USE_DEFAULT_LEFT, apl_lsp_bracket_top(stack)->dfn_def};
        return (AplDfnUse){APL_DFN_USE_LEFT, apl_lsp_bracket_dfn(stack)};
    }
    if (sv_eq(token->text, SV_LIT("⍺⍺")))
        return (AplDfnUse){APL_DFN_USE_LEFT_OPERAND, apl_lsp_bracket_dfn(stack)};
    if (sv_eq(token->text, SV_LIT("⍵⍵")))
        return (AplDfnUse){APL_DFN_USE_RIGHT_OPERAND, apl_lsp_bracket_dfn(stack)};
    return (AplDfnUse){APL_DFN_USE_NONE, -1};
}
