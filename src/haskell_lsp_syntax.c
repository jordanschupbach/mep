#include "haskell_lsp_syntax.h"

#include <ctype.h>
#include <tree_sitter/api.h>

#include "base/map.h"
#include "base/sort.h"

const TSLanguage *tree_sitter_haskell(void);

HaskellSyntax haskell_syntax_parse(StrView source) {
    HaskellSyntax out = {.tokens = haskell_lex(source)};
    TSParser *parser = ts_parser_new();
    if (!parser) return out;
    if (ts_parser_set_language(parser, tree_sitter_haskell())) {
        out.tree = ts_parser_parse_string(parser, NULL, source.ptr ? source.ptr : "", (uint32_t)source.len);
    }
    ts_parser_delete(parser);
    return out;
}

void haskell_syntax_free(HaskellSyntax *syntax) {
    if (syntax->tree) ts_tree_delete(syntax->tree);
    syntax->tree = NULL;
    haskell_tokens_free(&syntax->tokens);
}

static bool token_is_name(const HaskellToken *token) {
    switch (token->kind) {
    case HS_TOK_VAR_ID: case HS_TOK_CON_ID: case HS_TOK_VAR_SYM: case HS_TOK_CON_SYM: return true;
    default: return false;
    }
}

int haskell_token_at(const HaskellTokens *tokens, int line, int col) {
    size_t low = 0, high = tokens->len;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        if (tokens->items[mid].end_line < line) low = mid + 1;
        else high = mid;
    }
    int best = -1;
    for (size_t i = low; i < tokens->len && tokens->items[i].line <= line; i++) {
        const HaskellToken *token = &tokens->items[i];
        if ((token->line == line && token->col > col) || (token->end_line == line && token->end_col < col)) continue;
        bool name = token_is_name(token);
        if (best < 0 || (name && !token_is_name(&tokens->items[best])) ||
            (col < token->end_col && name == token_is_name(&tokens->items[best]))) best = (int)i;
    }
    return best;
}

typedef struct Diagnostics {
    HaskellSyntaxDiags out;
    const StrView *lines;
    size_t count;
} Diagnostics;

static StrView trim(StrView line) {
    while (line.len && isspace((unsigned char)line.ptr[0])) line = sv_tail(line, 1);
    while (line.len && isspace((unsigned char)line.ptr[line.len - 1])) line.len--;
    return line;
}

static HaskellSyntaxDiag missing(TSNode node, TSPoint start) {
    StrView what = sv_from_cstr(ts_node_type(node));
    Str message = str_from_cstr("syntax error: missing ");
    if (!what.len || sv_find(what, SV_LIT("layout"), 0) != SV_NPOS || sv_eq_cstr(what, "_cond_layout_semicolon")) {
        str_append_cstr(&message, "end of block");
    } else {
        str_push(&message, '\'');
        str_append(&message, what);
        str_push(&message, '\'');
    }
    return (HaskellSyntaxDiag){(int)start.row, (int)start.column, (int)start.row, (int)start.column, "missing", message};
}

static HaskellSyntaxDiag syntax_error(const Diagnostics *diagnostics, TSPoint start, TSPoint end) {
    size_t line = diagnostics->count && start.row >= diagnostics->count ? diagnostics->count - 1 : start.row;
    StrView text = line < diagnostics->count ? diagnostics->lines[line] : (StrView){0};
    HaskellSyntaxDiag out = {(int)start.row, (int)start.column, (int)end.row, (int)end.column, "syntax-error", STR_INIT};
    if (end.row > start.row) {
        out.end_line = out.line;
        out.end_col = (int)text.len;
    }
    StrView near = trim(sv_sub(text, start.column, 30));
    str_append_cstr(&out.message, "syntax error");
    if (near.len) {
        str_append_cstr(&out.message, " near `");
        str_append(&out.message, near);
        str_push(&out.message, '`');
    }
    return out;
}

static bool nested_error(TSNode node) {
    uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; i++) {
        TSNode child = ts_node_child(node, i);
        if (ts_node_is_error(child) || ts_node_is_missing(child) || ts_node_has_error(child)) return true;
    }
    return false;
}

static void collect_diagnostics(Diagnostics *diag, TSNode node, int depth) {
    if (diag->out.len >= 100 || depth > 500) return;
    if (ts_node_is_missing(node)) {
        array_push(&diag->out, missing(node, ts_node_start_point(node)));
        return;
    }
    if (ts_node_is_error(node)) {
        TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
        if (start.row == end.row || !nested_error(node)) {
            array_push(&diag->out, syntax_error(diag, start, end));
            return;
        }
    } else if (!ts_node_has_error(node)) {
        return;
    }
    uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; i++) collect_diagnostics(diag, ts_node_child(node, i), depth + 1);
}

HaskellSyntaxDiags haskell_syntax_diagnostics(const HaskellSyntax *syntax, const StrView *lines, size_t count) {
    Diagnostics diagnostics = {.lines = lines, .count = count};
    if (syntax->tree) collect_diagnostics(&diagnostics, ts_tree_root_node(syntax->tree), 0);
    return diagnostics.out;
}

void haskell_syntax_diagnostics_free(HaskellSyntaxDiags *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; i++) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

typedef struct Folds {
    HaskellSyntaxFolds out;
    IntMap seen;
} Folds;

static void fold(Folds *folds, int start, int end, const char *kind) {
    if (end <= start) return;
    uint64_t key = ((uint64_t)(uint32_t)start << 32) | (uint32_t)end;
    bool added;
    intmap_put(&folds->seen, key, &added);
    if (added) {
        HaskellSyntaxFold range = {start, end, kind};
        array_push(&folds->out, range);
    }
}

static bool fold_kind(StrView kind) {
    static const char *const types[] = {
        "exports", "import_list", "data_type", "newtype", "type_family", "data_family", "class", "instance",
        "function", "bind", "signature", "local_binds", "do", "alternatives", "record", "fields", "list",
        "tuple", "class_declarations", "instance_declarations",
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); i++) {
        if (sv_eq_cstr(kind, types[i])) return true;
    }
    return false;
}

static void collect_folds(Folds *folds, TSNode node, int depth) {
    if (depth > 400) return;
    if (fold_kind(sv_from_cstr(ts_node_type(node)))) {
        TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
        if (!end.column && end.row > start.row) end.row--;
        fold(folds, (int)start.row, (int)end.row, "");
    }
    uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; i++) collect_folds(folds, ts_node_child(node, i), depth + 1);
}

static void comment_folds(Folds *folds, const HaskellTokens *tokens) {
    int start = -1, end = -1;
    for (size_t i = 0; i < tokens->len; i++) {
        const HaskellToken *token = &tokens->items[i];
        if (token->kind != HS_TOK_COMMENT) continue;
        if (sv_starts_with(token->text, SV_LIT("{-"))) {
            fold(folds, token->line, token->end_line, "comment");
        } else if (start >= 0 && token->line == end + 1) {
            end = token->line;
        } else {
            if (start >= 0) fold(folds, start, end, "comment");
            start = end = token->line;
        }
    }
    if (start >= 0) fold(folds, start, end, "comment");
}

static int compare_folds(const void *a, const void *b, void *context) {
    (void)context;
    const HaskellSyntaxFold *left = a, *right = b;
    if (left->start_line != right->start_line) return (left->start_line > right->start_line) - (left->start_line < right->start_line);
    return (left->end_line < right->end_line) - (left->end_line > right->end_line);
}

HaskellSyntaxFolds haskell_syntax_folds(const HaskellSyntax *syntax, int first_import, int last_import) {
    Folds folds = {0};
    intmap_init(&folds.seen, 1);
    if (syntax->tree) collect_folds(&folds, ts_tree_root_node(syntax->tree), 0);
    if (first_import >= 0) fold(&folds, first_import, last_import, "imports");
    comment_folds(&folds, &syntax->tokens);
    intmap_free(&folds.seen);
    sort_stable(folds.out.items, folds.out.len, sizeof(*folds.out.items), compare_folds, NULL);
    return folds.out;
}

void haskell_syntax_folds_free(HaskellSyntaxFolds *folds) {
    array_free(folds);
}
