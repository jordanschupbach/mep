// Go AST printer layout rules. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_print_layout.h"

#include "go_lines.h"
#include "go_scan.h"

bool go_print_combines_with_name(const GoAstNode *expr) {
    switch (go_ast_node_kind(expr)) {
        case GO_AST_StarExpr:
            return !go_ast_is_type_element(((const GoAstStarExpr *)expr)->X);
        case GO_AST_BinaryExpr: {
            const GoAstBinaryExpr *binary = expr;
            return go_print_combines_with_name(binary->X) && !go_ast_is_type_element(binary->Y);
        }
        case GO_AST_ParenExpr:
            return !go_ast_is_type_element(((const GoAstParenExpr *)expr)->X);
        default:
            return false;
    }
}

typedef struct BinaryLayout {
    bool has4, has5;
    int max_problem;
} BinaryLayout;

static void inspect_binary(const GoAstBinaryExpr *expr, BinaryLayout *layout) {
    int precedence = go_token_precedence(expr->Op);
    if (precedence == 4) layout->has4 = true;
    if (precedence == 5) layout->has5 = true;
    if (go_ast_node_kind(expr->X) == GO_AST_BinaryExpr) {
        const GoAstBinaryExpr *left = expr->X;
        if (go_token_precedence(left->Op) >= precedence) inspect_binary(left, layout);
    }
    switch (go_ast_node_kind(expr->Y)) {
        case GO_AST_BinaryExpr: {
            const GoAstBinaryExpr *right = expr->Y;
            if (go_token_precedence(right->Op) > precedence) inspect_binary(right, layout);
            break;
        }
        case GO_AST_StarExpr:
            if (expr->Op == GO_TOK_QUO) layout->max_problem = 5;
            break;
        case GO_AST_UnaryExpr: {
            GoAstToken right = ((const GoAstUnaryExpr *)expr->Y)->Op;
            if ((expr->Op == GO_TOK_QUO && right == GO_TOK_MUL) ||
                (expr->Op == GO_TOK_AND && (right == GO_TOK_AND || right == GO_TOK_XOR))) {
                layout->max_problem = 5;
            } else if (((expr->Op == GO_TOK_ADD && right == GO_TOK_ADD) ||
                        (expr->Op == GO_TOK_SUB && right == GO_TOK_SUB)) && layout->max_problem < 4) {
                layout->max_problem = 4;
            }
            break;
        }
        default:
            break;
    }
}

int go_print_binary_cutoff(const GoAstBinaryExpr *expr, int depth) {
    BinaryLayout layout = {0};
    inspect_binary(expr, &layout);
    if (layout.max_problem > 0) return layout.max_problem + 1;
    if (layout.has4 && layout.has5) return depth == 1 ? 5 : 4;
    return depth == 1 ? 6 : 4;
}

int go_print_precedence_delta(const GoAstNode *expr, int precedence) {
    if (go_ast_node_kind(expr) != GO_AST_BinaryExpr) return 1;
    return go_token_precedence(((const GoAstBinaryExpr *)expr)->Op) != precedence;
}

static bool type_name(const GoAstNode *expr) {
    while (go_ast_node_kind(expr) == GO_AST_SelectorExpr) expr = ((const GoAstSelectorExpr *)expr)->X;
    return go_ast_node_kind(expr) == GO_AST_Ident;
}

static bool named_composite(GoAstNode *expr) {
    GoAstNodeKind kind = go_ast_node_kind(expr);
    if (kind == GO_AST_ParenExpr) return false;
    if (kind == GO_AST_CompositeLit) return type_name(((const GoAstCompositeLit *)expr)->Type);
    GoAstChildCursor cursor = go_ast_child_cursor(expr, kind, go_ast_read_child_field);
    for (GoAstNode *child = go_ast_child_next(&cursor); child; child = go_ast_child_next(&cursor)) {
        if (named_composite(child)) return true;
    }
    return false;
}

GoAstNode *go_print_strip_parens(GoAstNode *expr) {
    while (go_ast_node_kind(expr) == GO_AST_ParenExpr) {
        GoAstNode *inner = ((const GoAstParenExpr *)expr)->X;
        if (named_composite(inner)) break;
        expr = inner;
    }
    return expr;
}

bool go_print_type_column_run(const GoAstNodeArray *specs, size_t first, size_t *end) {
    GoAstNode *const *items = specs->list_.items;
    bool keep = false;
    size_t i = first;
    while (i < specs->list_.len) {
        const GoAstValueSpec *spec = items[i];
        if (!spec->Values.list_.len) break;
        if (spec->Type) keep = true;
        ++i;
    }
    *end = i == first && i < specs->list_.len ? i + 1 : i;
    return keep;
}

GoToken go_print_decl_token(const GoAstNode *decl) {
    switch (go_ast_node_kind(decl)) {
        case GO_AST_GenDecl:
            return ((const GoAstGenDecl *)decl)->Tok_;
        case GO_AST_FuncDecl:
            return GO_TOK_FUNC;
        default:
            return GO_TOK_ILLEGAL;
    }
}

bool go_print_decl_has_doc(const GoAstNode *decl) {
    switch (go_ast_node_kind(decl)) {
        case GO_AST_Field:
            return ((const GoAstField *)decl)->Doc != NULL;
        case GO_AST_ImportSpec:
            return ((const GoAstImportSpec *)decl)->Doc != NULL;
        case GO_AST_ValueSpec:
            return ((const GoAstValueSpec *)decl)->Doc != NULL;
        case GO_AST_TypeSpec:
            return ((const GoAstTypeSpec *)decl)->Doc != NULL;
        case GO_AST_File:
            return ((const GoAstFile *)decl)->Doc != NULL;
        case GO_AST_GenDecl:
            return ((const GoAstGenDecl *)decl)->Doc != NULL;
        case GO_AST_FuncDecl:
            return ((const GoAstFuncDecl *)decl)->Doc != NULL;
        default:
            return false;
    }
}

static int source_line(const int *lines, size_t count, int size, GoAstPos pos) {
    return go_line_position_bounded(lines, count, size, pos).line;
}

bool go_print_indent_list(const GoAstNodeArray *list, const int *lines, size_t count, int source_size) {
    size_t len = list->list_.len;
    if (len < 2) return false;
    GoAstNode *const *items = list->list_.items;
    int line = source_line(lines, count, source_size, go_ast_node_start(items[0]));
    int end = source_line(lines, count, source_size, go_ast_node_end(items[len - 1]));
    if (line <= 0 || line >= end) return false;

    int multiline = 0;
    for (size_t i = 0; i < len; ++i) {
        int from = source_line(lines, count, source_size, go_ast_node_start(items[i]));
        int to = source_line(lines, count, source_size, go_ast_node_end(items[i]));
        if (line < from) return true;
        if (from < to) ++multiline;
        line = to;
    }
    return multiline > 1;
}

static bool import_path_allowed(StrView path) {
    if (!path.len) return false;
    for (size_t i = 0; i < path.len;) {
        uint32_t rune;
        size_t width = utf8_decode(path.ptr + i, path.len - i, &rune);
        if (!go_unicode_is_print(rune) || go_unicode_is_space(rune) || rune == UTF8_REPLACEMENT) return false;
        if (rune < 128 && sv_find_char(SV_LIT("!\"#$%&'()*,:;<=>?[\\]^{|}`"), (char)rune, 0) != SV_NPOS) return false;
        i += width;
    }
    return true;
}

GoAstBasicLit *go_print_sanitize_import(GoAstStorage **scratch, GoAstBasicLit *literal) {
    if (literal->Kind != GO_TOK_STRING) return literal;
    StrView original = str_view(&literal->Value.value_);
    Str path = {0};
    if (!go_unquote(original, &path) || !import_path_allowed(str_view(&path))) {
        str_free(&path);
        return literal;
    }

    Str quoted = str_from(SV_LIT("\""));
    str_append(&quoted, str_view(&path));
    str_push(&quoted, '"');
    str_free(&path);
    if (sv_eq(str_view(&quoted), original)) {
        str_free(&quoted);
        return literal;
    }
    if (!*scratch) *scratch = go_ast_storage_new();
    GoAstBasicLit *canonical = go_ast_new_node(*scratch, GO_AST_BasicLit);
    canonical->ValuePos = literal->ValuePos;
    canonical->Kind = GO_TOK_STRING;
    canonical->Value.value_ = quoted;
    return canonical;
}

static uint64_t node_key(const GoAstNode *node) {
    return (uint64_t)(uintptr_t)node;
}

void go_print_size_cache_init(GoPrintSizeCache *cache) {
    intmap_init(&cache->sizes, sizeof(int));
}

void go_print_size_cache_free(GoPrintSizeCache *cache) {
    intmap_free(&cache->sizes);
}

bool go_print_cached_size(const GoPrintSizeCache *cache, const GoAstNode *node, int *size) {
    const int *cached = intmap_get(&cache->sizes, node_key(node));
    if (!cached) return false;
    *size = *cached;
    return true;
}

void go_print_store_size(GoPrintSizeCache *cache, const GoAstNode *node, int size) {
    int *slot = intmap_put(&cache->sizes, node_key(node), NULL);
    *slot = size;
}

int go_print_measure_size(StrView text, int max_size) {
    if (max_size < 0 || text.len > (size_t)max_size ||
        sv_find_char(text, '\n', 0) != SV_NPOS || sv_find_char(text, '\f', 0) != SV_NPOS) {
        return max_size + 1;
    }
    return (int)text.len;
}
