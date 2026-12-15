#include "c_lsp_references.h"

#include "base/sort.h"
#include "c_ast_parse_unit.h"
#include "c_lsp_cursor.h"
#include "c_lsp_vocab.h"
#include "c_lsp_macros.h"

static bool assignment_target(StrView line, int col) {
    size_t at = (size_t)col;
    while (at < line.len && (line.ptr[at] == ' ' || line.ptr[at] == '\t')) ++at;
    return at < line.len && line.ptr[at] == '=' && (at + 1 == line.len || line.ptr[at + 1] != '=');
}

static int compare_occurrences(const void *a, const void *b, void *context) {
    (void)context;
    const CLspOccurrence *left = a, *right = b;
    if (left->line != right->line) return (left->line > right->line) - (left->line < right->line);
    return (left->start > right->start) - (left->start < right->start);
}

void c_lsp_references(const StrView *lines, size_t count, CPos cursor, CLspOccurrences *out) {
    *out = (CLspOccurrences){0};
    if (cursor.line < 0 || (size_t)cursor.line >= count) return;
    StrView line = lines[cursor.line];
    CLspCursorWord word = c_lsp_cursor_word(line, cursor.col, true);
    if (word.start == word.end) return;

    CAstFrontend frontend;
    c_ast_frontend_read(&frontend, lines, count);
    CLspCursorRegions regions = c_lsp_cursor_regions(&frontend);
    bool hidden = c_lsp_cursor_in_region(&regions, cursor);
    c_lsp_cursor_regions_free(&regions);
    if (hidden) {
        c_ast_frontend_free(&frontend);
        return;
    }

    out->name = sv_sub(line, (size_t)word.start, (size_t)(word.end - word.start));
    CNode *unit = c_ast_parse_unit(&frontend, NULL);
    const CNode *function = c_lsp_enclosing_function(unit, cursor.line);
    CLspBindingTarget target = c_lsp_binding_target(unit, function, cursor, out->name);
    const char *blocked = NULL;
    if (c_ast_keyword(out->name)) {
        blocked = "` is a keyword";
    } else if (!target.node && !c_lsp_last_macro(&frontend, out->name) &&
               c_lsp_is_standard_name(out->name)) {
        blocked = "` comes from the standard library";
    }
    if (blocked) {
        out->rename_blocked = str_from_cstr("`");
        str_append(&out->rename_blocked, out->name);
        str_append_cstr(&out->rename_blocked, blocked);
    }

    // Match tokens by spelling across the document, or only through the
    // enclosing function for locals. Directives and inactive arms count.
    for (size_t i = 0; i < frontend.tokens.len; ++i) {
        const CAstLexToken *token = &frontend.tokens.items[i].token;
        CPos start = token->span.start;
        if (token->kind != C_AST_IDENT || !sv_eq(token->text, out->name) ||
            start.line < 0 || (size_t)start.line >= count) continue;
        if (target.local && (start.line < function->start.line || start.line > function->end.line)) continue;
        bool declaration = target.node &&
                           start.line == target.node->name_pos.line && start.col == target.node->name_pos.col;
        int end = token->span.end.col;
        array_push(&out->spans, ((CLspOccurrence){
            start.line, start.col, end, declaration || assignment_target(lines[start.line], end),
        }));
    }
    sort_stable(out->spans.items, out->spans.len, sizeof(CLspOccurrence), compare_occurrences, NULL);
    c_ast_node_free(unit);
    c_ast_frontend_free(&frontend);
}

void c_lsp_occurrences_free(CLspOccurrences *occurrences) {
    str_free(&occurrences->rename_blocked);
    array_free(&occurrences->spans);
}
