#include "r_lsp_diagnostics.h"

#include "base/map.h"
#include "base/mem.h"
#include "r_lsp_vocab.h"

#include <ctype.h>

StrView r_lsp_roxygen_tag(StrView text, size_t *column) {
    size_t start = 0;
    while (start < text.len && (text.ptr[start] == '#' || text.ptr[start] == '\'')) ++start;
    while (start < text.len && (text.ptr[start] == ' ' || text.ptr[start] == '\t')) ++start;
    if (start == text.len || text.ptr[start] != '@') return (StrView){0};
    if (column) *column = start;
    size_t end = ++start;
    while (end < text.len && (isalnum((unsigned char)text.ptr[end]) || text.ptr[end] == '.')) ++end;
    return sv_sub(text, start, end - start);
}

void r_lsp_diagnostic_add(RDiagnostics *out, RLexRange range, RDiagnosticSeverity severity, const char *code, Str message) {
    RDiagnostic diagnostic = {range, severity, code, message};
    array_push(out, diagnostic);
}

static bool blank_or_comment(StrView line) {
    for (size_t i = 0; i < line.len; ++i) {
        if (line.ptr[i] == '#') return true;
        if (!isspace((unsigned char)line.ptr[i])) return false;
    }
    return true;
}

static void check_semicolons(const StrView *lines, size_t count, RDiagnostics *out) {
    RLexResult lex = r_lsp_tokenize(lines, count, false);
    ARRAY(RLexRange) trailing = {0};
    for (size_t i = 0; i < lex.tokens.len; ++i) {
        const RLexToken *token = &lex.tokens.items[i];
        if (token->kind != R_TOKEN_SEMI || (size_t)token->range.line >= count) continue;
        if (blank_or_comment(sv_tail(lines[token->range.line], (size_t)token->range.end_col))) {
            array_push(&trailing, token->range);
        }
    }
    r_lsp_lex_free(&lex);
    size_t code_lines = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!blank_or_comment(lines[i])) ++code_lines;
    }
    // A style used on more than a quarter of the document is deliberate.
    if (trailing.len <= code_lines / 4) {
        for (size_t i = 0; i < trailing.len; ++i) {
            r_lsp_diagnostic_add(out, trailing.items[i], R_DIAG_HINT, "trailing-semicolon",
                   str_from(SV_LIT("R does not need a ';' at the end of a line.")));
        }
    }
    array_free(&trailing);
}

static const RAstNode *node_at(const RAst *ast, int index) {
    static const RAstNode empty = {0};
    return index >= 0 && (size_t)index < ast->nodes.len ? &ast->nodes.items[index] : &empty;
}

static const RAstNode *documented_function(const RAst *ast, int line, StrView *name) {
    for (size_t i = 0; i < ast->roots.len; ++i) {
        const RAstNode *node = node_at(ast, ast->roots.items[i]);
        if (node->range.line != line) continue;
        StrView op = str_view(&node->text);
        if (node->kind != R_AST_BINARY || node->kids.len < 2 ||
            !(sv_eq_cstr(op, "<-") || sv_eq_cstr(op, "=") || sv_eq_cstr(op, ":="))) return NULL;
        const RAstNode *value = node_at(ast, node->kids.items[1]);
        if (value->kind != R_AST_FUNCTION) return NULL;
        *name = str_view(&node_at(ast, node->kids.items[0])->text);
        return value;
    }
    return NULL;
}

static bool known_tag(StrView tag) {
    size_t count;
    const RLspVocabEntry *entries = r_lsp_roxygen_vocab(&count);
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(tag, entries[i].name)) return true;
    }
    return false;
}

static bool known_formal(const RAstArgs *args, StrView name) {
    for (size_t i = 0; i < args->len; ++i) {
        if (sv_eq(str_view(&args->items[i].name), name)) return true;
    }
    return false;
}

static void check_word(RDiagnostics *out, const RLexComment *comment, StrMap *documented,
                       const RAstArgs *formals, StrView function, StrView word) {
    if (!known_formal(formals, word)) {
        Str message = str_from(SV_LIT("@param documents '"));
        str_append(&message, word);
        str_append(&message, SV_LIT("', which is not an argument of "));
        str_append(&message, function);
        str_append(&message, SV_LIT("()."));
        r_lsp_diagnostic_add(out, comment->range, R_DIAG_WARNING, "roxygen-unknown-param", message);
        return;
    }
    bool added;
    strmap_put(documented, word, &added);
    if (!added) {
        Str message = str_from(SV_LIT("'"));
        str_append(&message, word);
        str_append(&message, SV_LIT("' is documented more than once."));
        r_lsp_diagnostic_add(out, comment->range, R_DIAG_WARNING, "roxygen-duplicate-param", message);
    }
}

static void check_params(RDiagnostics *out, const RLexComment *comment, StrView text,
                         const RAstArgs *formals, StrView function, StrMap *documented) {
    size_t start = 0;
    for (size_t i = 0; i <= text.len; ++i) {
        char ch = i < text.len ? text.ptr[i] : ' ';
        if (ch != ',' && !isspace((unsigned char)ch)) continue;
        if (i > start) {
            check_word(out, comment, documented, formals, function, sv_sub(text, start, i - start));
            if (ch != ',') {
                size_t next = i;
                while (next < text.len && (text.ptr[next] == ' ' || text.ptr[next] == '\t')) ++next;
                if (next == text.len || text.ptr[next] != ',') break;
            }
        }
        start = i + 1;
    }
}

static void check_roxygen(const RAst *ast, RDiagnostics *out) {
    StrMap documented;
    strmap_init(&documented, sizeof(bool));
    size_t first = 0;
    while (first < ast->comments.len) {
        if (!ast->comments.items[first].roxygen) {
            ++first;
            continue;
        }
        size_t end = first + 1;
        while (end < ast->comments.len && ast->comments.items[end].roxygen &&
               ast->comments.items[end].range.line == ast->comments.items[end - 1].range.line + 1) ++end;
        StrView function = {0};
        const RAstNode *fn = documented_function(ast, ast->comments.items[end - 1].range.line + 1, &function);
        strmap_clear(&documented);
        for (size_t i = first; i < end; ++i) {
            const RLexComment *comment = &ast->comments.items[i];
            StrView text = str_view(&comment->text);
            size_t col;
            StrView tag = r_lsp_roxygen_tag(text, &col);
            if (!tag.len) continue;
            if (!known_tag(tag)) {
                RLexRange range = comment->range;
                range.col = (int)col;
                range.end_col = (int)(col + tag.len + 1);
                Str message = str_from(SV_LIT("roxygen2 does not define a '@"));
                str_append(&message, tag);
                str_append(&message, SV_LIT("' tag."));
                r_lsp_diagnostic_add(out, range, R_DIAG_HINT, "roxygen-unknown-tag", message);
            } else if (fn && sv_eq_cstr(tag, "param")) {
                check_params(out, comment, sv_tail(text, col + tag.len + 1), &fn->args, function, &documented);
            }
        }
        first = end;
    }
    strmap_free(&documented);
}

RDiagnostics r_lsp_local_diagnostics(const RAst *ast, const StrView *lines, size_t count) {
    RDiagnostics result = {0};
    check_semicolons(lines, count, &result);
    check_roxygen(ast, &result);
    return result;
}

void r_lsp_diagnostics_free(RDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

int r_lsp_edit_distance(StrView a, StrView b, int limit) {
    size_t difference = a.len > b.len ? a.len - b.len : b.len - a.len;
    if (difference > (size_t)limit) return limit + 1;
    enum { STACK_COLUMNS = 64 };
    int stack[2 * STACK_COLUMNS];
    size_t stride = b.len + 1;
    int *rows = stride <= STACK_COLUMNS ? stack : xcalloc(stride, 2 * sizeof(*rows));
    int *prev = rows, *current = rows + stride;
    for (size_t j = 0; j <= b.len; ++j) prev[j] = (int)j;
    int result = limit + 1;
    for (size_t i = 1; i <= a.len; ++i) {
        current[0] = (int)i;
        int row_min = current[0];
        for (size_t j = 1; j <= b.len; ++j) {
            int replace = prev[j - 1] + (a.ptr[i - 1] != b.ptr[j - 1]);
            int insert = current[j - 1] + 1, remove = prev[j] + 1;
            int shift = insert < remove ? insert : remove;
            current[j] = shift < replace ? shift : replace;
            if (current[j] < row_min) row_min = current[j];
        }
        if (row_min > limit) goto done;
        int *swap = prev;
        prev = current;
        current = swap;
    }
    result = prev[b.len];

done:
    if (rows != stack) free(rows);
    return result;
}

void r_lsp_unresolved_name(RAnalysisDiagnostics *state, StrView name, RLexRange range, bool call, bool valid_parse) {
    if (name.len == 1 && (name.ptr[0] == 'T' || name.ptr[0] == 'F')) {
        Str message = str_printf("'%c' is a rebindable variable, not a constant. Write '%s'.",
                                 name.ptr[0], name.ptr[0] == 'T' ? "TRUE" : "FALSE");
        r_lsp_diagnostic_add(&state->items, range, R_DIAG_WARNING, "true-false-abbrev", message);
        return;
    }
    if (!valid_parse || state->opaque_environment || !name.len || name.ptr[0] == '.' ||
        r_lsp_is_base_name(name) || r_lsp_find_function(name)) return;
    size_t count;
    const RLspVocabEntry *constants = r_lsp_constant_vocab(&count);
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(name, constants[i].name)) return;
    }
    RUnknownName unknown = {str_from(name), range, call};
    array_push(&state->unknown, unknown);
}

void r_lsp_assignment_hint(RAnalysisDiagnostics *state, StrView op, RLexRange range, bool in_condition) {
    if (sv_eq_cstr(op, "<-") || sv_eq_cstr(op, "<<-")) ++state->arrow_assignments;
    if (sv_eq_cstr(op, "=") && !in_condition) {
        r_lsp_diagnostic_add(&state->equals, range, R_DIAG_HINT, "equals-assignment",
                             str_from(SV_LIT("'=' assigns here. R's ordinary assignment operator is '<-'.")));
    }
}

static void consider_name(StrView name, StrView candidate, int limit, int *distance, StrView *best) {
    if (candidate.len < 3) return;
    int score = r_lsp_edit_distance(name, candidate, limit);
    if (score > 0 && score < *distance) {
        *distance = score;
        *best = candidate;
    }
}

static StrView suggest(StrView name, const RScopeTable *table) {
    StrView best = {0};
    if (name.len < 3) return best;
    int limit = name.len <= 4 ? 1 : 2, distance = limit + 1;
    for (size_t i = 0; i < table->bindings.len; ++i) {
        consider_name(name, str_view(&table->bindings.items[i].name), limit, &distance, &best);
    }
    size_t count;
    const char *const *names = r_lsp_base_names(&count);
    for (size_t i = 0; i < count; ++i) consider_name(name, sv_from_cstr(names[i]), limit, &distance, &best);
    return best;
}

static void report_unknown_names(RAnalysisDiagnostics *state, const RScopeTable *table) {
    enum { UNKNOWN_LIMIT = 6 };
    StrMap distinct;
    strmap_init(&distinct, sizeof(bool));
    for (size_t i = 0; i < state->unknown.len && strmap_len(&distinct) < UNKNOWN_LIMIT; ++i) {
        strmap_put(&distinct, str_view(&state->unknown.items[i].name), NULL);
    }
    bool ambiguous = strmap_len(&distinct) >= UNKNOWN_LIMIT;
    strmap_free(&distinct);
    if (ambiguous) {
        state->opaque_environment = true;
        return;
    }

    for (size_t i = 0; i < state->unknown.len; ++i) {
        const RUnknownName *unknown = &state->unknown.items[i];
        StrView name = str_view(&unknown->name);
        Str message = str_from(unknown->call ? SV_LIT("No function named '") : SV_LIT("'"));
        str_append(&message, name);
        str_append(&message, unknown->call ? SV_LIT("' is defined in this file or in base R.")
                                           : SV_LIT("' is not defined in this file or in base R."));
        StrView suggestion = suggest(name, table);
        if (suggestion.len) {
            str_append(&message, SV_LIT(" Did you mean '"));
            str_append(&message, suggestion);
            str_append(&message, SV_LIT("'?"));
        }
        r_lsp_diagnostic_add(&state->items, unknown->range, R_DIAG_WARNING,
                             unknown->call ? "undefined-function" : "undefined-variable", message);
    }
}

void r_lsp_analysis_diagnostics_finish(RAnalysisDiagnostics *state, const RScopeTable *table, bool valid_parse) {
    report_unknown_names(state, table);
    if (state->equals.len < state->arrow_assignments) {
        for (size_t i = 0; i < state->equals.len; ++i) array_push(&state->items, state->equals.items[i]);
        state->equals.len = 0;  // ownership moved to the result
    }
    if (!valid_parse || state->opaque_environment) return;
    for (size_t i = 0; i < table->bindings.len; ++i) {
        const RBinding *binding = &table->bindings.items[i];
        StrView name = str_view(&binding->name);
        if (binding->used || !binding->scope || binding->kind != R_BIND_VARIABLE || !name.len || name.ptr[0] == '.') {
            continue;
        }
        Str message = str_from(SV_LIT("'"));
        str_append(&message, name);
        str_append(&message, SV_LIT("' is assigned here and never used."));
        r_lsp_diagnostic_add(&state->items, binding->range, R_DIAG_HINT, "unused-variable", message);
    }
}

void r_lsp_analysis_diagnostics_free(RAnalysisDiagnostics *state) {
    for (size_t i = 0; i < state->unknown.len; ++i) str_free(&state->unknown.items[i].name);
    array_free(&state->unknown);
    r_lsp_diagnostics_free(&state->equals);
    r_lsp_diagnostics_free(&state->items);
}
