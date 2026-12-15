#include "pascal_lsp_syntax.h"

#include <ctype.h>
#include <string.h>
#include <tree_sitter/api.h>

#include "base/sort.h"
#include "pascal_format.h"
#include "pascal_lexer.h"

static void missing_diagnostic(TSNode node, PascalSyntaxDiagnostics *out) {
    const TSPoint point = ts_node_start_point(node);
    const int row = (int)point.row, col = (int)point.column;
    const StrView type = sv_from_cstr(ts_node_type(node));
    PascalSyntaxDiagnostic diagnostic = {
        .range = {row, col, row, col},
        .code = "missing",
        .message = STR_INIT,
    };
    str_append_cstr(&diagnostic.message, "syntax error: missing '");
    if (type.len > 1 && type.ptr[0] == 'k' && isupper((unsigned char)type.ptr[1])) {
        Str keyword = STR_INIT;
        pascal_lower(sv_sub(type, 1, SV_NPOS), &keyword);
        str_append(&diagnostic.message, str_view(&keyword));
        str_free(&keyword);
    } else {
        str_append(&diagnostic.message, type);
    }
    str_push(&diagnostic.message, '\'');
    array_push(out, diagnostic);
}

static void error_diagnostic(TSPoint start, TSPoint end, StrView line, PascalSyntaxDiagnostics *out) {
    PascalSyntaxDiagnostic diagnostic = {
        .range = {(int)start.row, (int)start.column, (int)end.row, (int)end.column},
        .code = "syntax-error",
        .message = str_from_cstr("syntax error"),
    };
    if (end.row > start.row) {
        diagnostic.range.end_line = diagnostic.range.line;
        diagnostic.range.end_col = (int)line.len;
    }
    const StrView near = sv_trim(sv_sub(line, start.column, 30));
    if (near.len) {
        str_append_cstr(&diagnostic.message, " near `");
        str_append(&diagnostic.message, near);
        str_push(&diagnostic.message, '`');
    }
    array_push(out, diagnostic);
}

static bool has_error_child(TSNode node) {
    const uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_child(node, i);
        if (ts_node_is_error(child) || ts_node_is_missing(child) || ts_node_has_error(child)) return true;
    }
    return false;
}

static void collect_diagnostics(TSNode node, const StrView *lines, size_t count, int depth,
                                PascalSyntaxDiagnostics *out) {
    if (out->len >= 100 || depth > 500) return;
    if (ts_node_is_missing(node)) {
        missing_diagnostic(node, out);
        return;
    }
    if (ts_node_is_error(node)) {
        const TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
        // A multiline recovery node can wrap the unit. Report its more specific children.
        if (end.row <= start.row || !has_error_child(node)) {
            const size_t row = start.row < count ? start.row : count ? count - 1 : 0;
            error_diagnostic(start, end, count ? lines[row] : SV_LIT(""), out);
            return;
        }
    } else if (!ts_node_has_error(node)) {
        return;
    }
    const uint32_t children = ts_node_child_count(node);
    for (uint32_t i = 0; i < children; ++i) {
        collect_diagnostics(ts_node_child(node, i), lines, count, depth + 1, out);
    }
}

PascalSyntaxDiagnostics pascal_lsp_syntax_diagnostics(const TSTree *tree, const StrView *lines, size_t count) {
    PascalSyntaxDiagnostics out = {0};
    if (tree) collect_diagnostics(ts_tree_root_node(tree), lines, count, 0, &out);
    return out;
}

void pascal_lsp_syntax_diagnostics_free(PascalSyntaxDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

static void trim_trailing_lines(PascalFormatEdits *edits, const StrView *lines, size_t count, size_t from) {
    if (from == count || (count == from + 1 && !lines[count - 1].len)) return;
    for (size_t i = from; i < count; ++i) {
        if (sv_trim(lines[i]).len) return;
    }
    const int row = from ? (int)(from - 1) : 0;
    const int col = from ? (int)lines[from - 1].len : 0;
    const PascalFormatEdit edit = {
        .range = {row, col, (int)(count - 1), (int)lines[count - 1].len},
        .text = STR_INIT,
    };
    array_push(edits, edit);
}

PascalFormatEdits pascal_lsp_format_edits(const StrView *lines, size_t count, int indent, int first, int last,
                                         Str *error) {
    str_clear(error);
    Str source = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&source, '\n');
        str_append(&source, lines[i]);
    }
    if (source.len && source.ptr[source.len - 1] != '\n') str_push(&source, '\n');
    const PascalFormatOptions options = {.width = 100, .indent = indent > 0 && indent <= 16 ? indent : 2};
    PascalFormatResult result;
    pascal_format(str_view(&source), &options, &result);
    str_free(&source);
    PascalFormatEdits edits = {0};
    if (!result.ok) {
        if (result.error_line > 0) str_appendf(error, "line %d: ", result.error_line);
        str_append(error, str_view(&result.error));
    } else {
        const StrView formatted = str_view(&result.text);
        size_t row = 0;
        for (size_t at = 0; row < count && at < formatted.len; ++row) {
            const size_t end = sv_find_char(formatted, '\n', at);
            const StrView line = sv_sub(formatted, at, end == SV_NPOS ? SV_NPOS : end - at);
            at = end == SV_NPOS ? formatted.len : end + 1;
            if (first >= 0 && ((int)row < first || (int)row > last)) continue;
            if (!sv_eq(lines[row], line)) {
                const PascalFormatEdit edit = {
                    .range = {(int)row, 0, (int)row, (int)lines[row].len},
                    .text = str_from(line),
                };
                array_push(&edits, edit);
            }
        }
        if (first < 0) trim_trailing_lines(&edits, lines, count, row);
    }
    pascal_format_result_free(&result);
    return edits;
}

void pascal_lsp_format_edits_free(PascalFormatEdits *edits) {
    for (size_t i = 0; i < edits->len; ++i) str_free(&edits->items[i].text);
    array_free(edits);
}

static bool fold_type(const char *type) {
    static const char *const names[] = {
        "interface", "implementation", "initialization", "finalization", "defProc", "block", "asm",
        "declClass", "declIntf", "declHelper", "declTypes", "declVars", "declConsts", "declEnum", "case",
        "try", "if", "ifElse", "for", "foreach", "while", "repeat", "with", "arrInitializer", "recInitializer",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (strcmp(type, names[i]) == 0) return true;
    }
    return false;
}

static void collect_tree_folds(TSNode node, int depth, StrMap *seen, PascalSyntaxFolds *out) {
    if (depth > 200) return;
    const TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
    if (end.row > start.row && fold_type(ts_node_type(node))) {
        const uint32_t last = end.row - (end.column == 0 ? 1u : 0u);
        if (last > start.row) {
            const uint32_t span[] = {start.row, last};
            const StrView key = sv_make((const char *)span, sizeof(span));
            bool added;
            strmap_put(seen, key, &added);
            if (added) {
                const PascalSyntaxFold fold = {(int)start.row, (int)last, ""};
                array_push(out, fold);
            }
        }
    }
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        collect_tree_folds(ts_node_named_child(node, i), depth + 1, seen, out);
    }
}

static void comment_fold(PascalSyntaxFolds *out, int start, int end) {
    if (start >= 0 && end > start) {
        const PascalSyntaxFold fold = {start, end, "comment"};
        array_push(out, fold);
    }
}

static int compare_folds(const void *left, const void *right, void *ctx) {
    (void)ctx;
    const PascalSyntaxFold *a = left, *b = right;
    if (a->start_line != b->start_line) return a->start_line < b->start_line ? -1 : 1;
    return (a->end_line < b->end_line) - (a->end_line > b->end_line);
}

PascalSyntaxFolds pascal_lsp_syntax_folds(const TSTree *tree, const PascalTokens *tokens) {
    PascalSyntaxFolds out = {0};
    if (tree) {
        StrMap seen;
        strmap_init(&seen, 1);
        collect_tree_folds(ts_tree_root_node(tree), 0, &seen, &out);
        strmap_free(&seen);
    }
    int run_start = -1, run_end = -1;
    for (size_t i = 0; i < tokens->len; ++i) {
        const PascalToken *token = &tokens->items[i];
        if (token->kind != PASCAL_COMMENT && token->kind != PASCAL_DOC_COMMENT) continue;
        comment_fold(&out, token->line, token->end_line);
        const bool alone = i == 0 || tokens->items[i - 1].kind == PASCAL_NEWLINE;
        if (!alone || token->end_line > token->line) continue;
        if (run_end == token->line - 1) {
            run_end = token->line;
        } else {
            comment_fold(&out, run_start, run_end);
            run_start = run_end = token->line;
        }
    }
    comment_fold(&out, run_start, run_end);
    sort_like_std(out.items, out.len, sizeof(*out.items), compare_folds, NULL);
    return out;
}

void pascal_lsp_index_lines(const PascalTokens *tokens, size_t *first_tokens, size_t line_count) {
    size_t token = 0;
    for (size_t line = 0; line < line_count; ++line) {
        while (token < tokens->len &&
               (tokens->items[token].line < 0 || (size_t)tokens->items[token].line < line)) {
            ++token;
        }
        first_tokens[line] = token;
    }
}

int pascal_lsp_token_at(const PascalTokens *tokens, size_t first_token, int line, int col, bool *inside) {
    *inside = false;
    int best = -1;
    for (size_t i = first_token; i < tokens->len; ++i) {
        const PascalToken *token = &tokens->items[i];
        if (token->line != line || token->kind == PASCAL_NEWLINE) break;
        const int end = token->col + (int)token->text.len;
        if (col >= token->col && col < end) {
            *inside = true;
            return (int)i;
        }
        if (col == end && token->kind == PASCAL_IDENTIFIER) best = (int)i;
    }
    if (best < 0) {
        for (size_t i = first_token; i-- > 0;) {
            const PascalToken *token = &tokens->items[i];
            if (token->end_line < line) break;
            if (token->kind == PASCAL_COMMENT || token->kind == PASCAL_DOC_COMMENT) {
                *inside = true;
                return (int)i;
            }
        }
    }
    return best;
}

PascalTokenIndices pascal_lsp_index_code_tokens(const PascalTokens *tokens, int *reverse) {
    PascalTokenIndices code = {0};
    for (size_t i = 0; i < tokens->len; ++i) {
        const PascalTokenKind kind = tokens->items[i].kind;
        const bool significant = kind != PASCAL_NEWLINE && kind != PASCAL_COMMENT &&
                                 kind != PASCAL_DOC_COMMENT && kind != PASCAL_DIRECTIVE;
        if (reverse) reverse[i] = significant ? (int)code.len : -1;
        if (significant) array_push(&code, i);
    }
    return code;
}

static StrView significant_text(const PascalTokens *tokens, const PascalTokenIndices *code, int i) {
    return i >= 0 && (size_t)i < code->len ? tokens->items[code->items[i]].text : SV_LIT("");
}

int pascal_lsp_match_open(const PascalTokens *tokens, const PascalTokenIndices *code, int close) {
    const StrView closer = significant_text(tokens, code, close);
    if (close < 0 || (size_t)close >= code->len) return -1;
    const StrView opener = sv_eq_cstr(closer, ")") ? SV_LIT("(") : SV_LIT("[");
    int depth = 0;
    for (int i = close; i >= 0 && close - i < 4000; --i) {
        const StrView text = significant_text(tokens, code, i);
        if (sv_eq(text, closer)) ++depth;
        if (sv_eq(text, opener) && --depth == 0) return i;
    }
    return -1;
}

static int match_close(const PascalTokens *tokens, const PascalTokenIndices *code, int open) {
    if (open < 0 || (size_t)open >= code->len) return -1;
    const StrView opener = significant_text(tokens, code, open);
    const StrView closer = sv_eq_cstr(opener, "(") ? SV_LIT(")") : SV_LIT("]");
    int depth = 0;
    for (int i = open; (size_t)i < code->len && i - open < 4000; ++i) {
        const StrView text = significant_text(tokens, code, i);
        if (sv_eq(text, opener)) ++depth;
        if (sv_eq(text, closer) && --depth == 0) return i;
    }
    return -1;
}

int pascal_lsp_arg_count(const PascalTokens *tokens, const PascalTokenIndices *code, int open) {
    const int close = match_close(tokens, code, open);
    if (close < 0) return -1;
    if (close == open + 1) return 0;
    int count = 1, depth = 0;
    for (int i = open + 1; i < close; ++i) {
        const StrView text = significant_text(tokens, code, i);
        if (sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[")) ++depth;
        if (sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]")) --depth;
        if (!depth && sv_eq_cstr(text, ",")) ++count;
    }
    return count;
}

static bool is_call_boundary(const PascalToken *token) {
    StrView word = token->text;
    if (sv_eq_cstr(word, ";")) return true;
    if (token->kind != PASCAL_IDENTIFIER) return false;
    if (word.len && word.ptr[0] == '&') word = sv_tail(word, 1);
    return sv_eq_ignore_ascii_case(word, SV_LIT("begin")) || sv_eq_ignore_ascii_case(word, SV_LIT("then")) ||
           sv_eq_ignore_ascii_case(word, SV_LIT("do"));
}

PascalCallSite pascal_lsp_call_site(const PascalTokens *tokens, const PascalTokenIndices *code, int line, int col) {
    size_t lo = 0, hi = code->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const PascalToken *token = &tokens->items[code->items[mid]];
        if (token->line < line || (token->line == line && token->col < col)) lo = mid + 1;
        else hi = mid;
    }
    PascalCallSite result = {.open = -1};
    int depth = 0;
    for (size_t i = lo; i && lo - i < 3000;) {
        const PascalToken *token = &tokens->items[code->items[--i]];
        const StrView text = token->text;
        if (sv_eq_cstr(text, ")") || sv_eq_cstr(text, "]")) ++depth;
        if (sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[")) {
            if (!depth) {
                if (sv_eq_cstr(text, "(")) result.open = (int)i;
                break;
            }
            --depth;
        }
        if (!depth && sv_eq_cstr(text, ",")) ++result.commas;
        if (!depth && is_call_boundary(token)) break;
    }
    return result;
}

static bool ident_char(unsigned char c) {
    return isalnum(c) || c == '_' || c >= 0x80;
}

bool pascal_lsp_valid_rename(StrView name) {
    if (!name.len || (!isalpha((unsigned char)name.ptr[0]) && name.ptr[0] != '_')) return false;
    for (size_t i = 0; i < name.len; ++i) {
        if (!ident_char((unsigned char)name.ptr[i])) return false;
    }
    return !pascal_is_reserved(name);
}

PascalCompletionCursor pascal_lsp_completion_cursor(const PascalTokens *tokens, size_t first_token, StrView text,
                                                     int line, int col) {
    if (col < 0) col = 0;
    if ((size_t)col > text.len) col = (int)text.len;
    int start = col;
    while (start > 0 && ident_char((unsigned char)text.ptr[start - 1])) --start;
    PascalCompletionCursor cursor = {
        .prefix = sv_sub(text, (size_t)start, (size_t)(col - start)),
        .token = first_token,
        .replace_start = start,
        .replace_end = col,
        .dot_token = -1,
    };
    bool inside = false;
    const int at = pascal_lsp_token_at(tokens, first_token, line, col > 0 ? col - 1 : 0, &inside);
    if (at >= 0 && inside) {
        const PascalToken *token = &tokens->items[at];
        const PascalTokenKind kind = token->kind;
        const bool closed = kind == PASCAL_STRING && token->line == line && token->text.len > 1 &&
                            token->col + (int)token->text.len == col && token->text.ptr[token->text.len - 1] == '\'';
        cursor.suppressed = !closed && (kind == PASCAL_STRING || kind == PASCAL_COMMENT ||
                                        kind == PASCAL_DOC_COMMENT || kind == PASCAL_DIRECTIVE);
        if (cursor.suppressed) return cursor;
    }
    while (cursor.token < tokens->len) {
        const PascalToken *token = &tokens->items[cursor.token];
        if (token->line != line || token->col >= col || token->kind == PASCAL_NEWLINE) break;
        ++cursor.token;
    }
    int dot = start - 1;
    while (dot >= 0 && (text.ptr[dot] == ' ' || text.ptr[dot] == '\t')) --dot;
    cursor.member_access = dot >= 0 && text.ptr[dot] == '.' && (dot == 0 || text.ptr[dot - 1] != '.');
    if (cursor.member_access) cursor.dot_token = pascal_lsp_token_at(tokens, first_token, line, dot, &inside);
    return cursor;
}

bool pascal_lsp_completion_candidate(StrMap *seen, StrView prefix, StrView label, StrView detail) {
    if (label.len < prefix.len) return false;
    for (size_t i = 0; i < prefix.len; ++i) {
        if (tolower((unsigned char)label.ptr[i]) != tolower((unsigned char)prefix.ptr[i])) return false;
    }
    Str key = STR_INIT;
    pascal_lower(label, &key);
    str_push(&key, '\x01');
    str_append(&key, detail);
    bool added;
    strmap_put(seen, str_view(&key), &added);
    str_free(&key);
    return added;
}
