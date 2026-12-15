#include "ruby_format_tokens.h"

#include "base/array.h"
#include "base/mem.h"

#include <stdlib.h>
#include <string.h>

static bool eq(const char *a, const char *b) { return strcmp(a, b) == 0; }

static bool in_types(const char *type, const char *const *types, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (eq(type, types[i])) return true;
    }
    return false;
}

static const char *node_type(TSNode node) {
    return ts_node_is_null(node) ? "" : ts_node_type(node);
}

static bool is_type(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

bool ruby_format_protected(TSNode n) {
    static const char *const types[] = {"string",       "heredoc_body",    "regex",      "comment",
                                            "string_array", "symbol_array",    "subshell",   "character",
                                            "uninterpreted", "heredoc_beginning", "delimited_symbol", "simple_symbol",
                                            "bare_string",  "bare_symbol",     "chained_string"};
    return !ts_node_is_null(n) && in_types(ts_node_type(n), types, sizeof(types) / sizeof(types[0]));
}

typedef struct {
    TSNode node;
    uint32_t start, end, row, end_row;
    const char *type;
    bool named;
} Token;

typedef ARRAY(Token) Tokens;

static void collect_tokens(TSNode node, Tokens *tokens) {
    uint32_t count = ts_node_child_count(node);
    bool opaque = ruby_format_protected(node);
    if (!count || opaque) {
        uint32_t start = ts_node_start_byte(node);
        uint32_t end = ts_node_end_byte(node);
        if (end == start && !opaque) return;
        Token token = {node, start, end, ts_node_start_point(node).row,
                       ts_node_end_point(node).row, node_type(node), ts_node_is_named(node)};
        array_push(tokens, token);
        return;
    }
    for (uint32_t i = 0; i < count; ++i) collect_tokens(ts_node_child(node, i), tokens);
}

static bool only_blanks(StrView source, uint32_t start, uint32_t end) {
    for (uint32_t i = start; i < end; ++i) {
        if (source.ptr[i] != ' ' && source.ptr[i] != '\t') return false;
    }
    return true;
}

static bool operator_spelling(const char *type) {
    static const char *const types[] = {"=",   "+=", "-=",  "*=", "/=", "%=", "||=", "&&=", "|=", "&=",
                                            "^=",  "<<=", ">>=", "==", "!=", "===", "=~", "!~", "<", ">",
                                            "<=",  ">=", "<=>", "+",  "-",  "*",  "/",  "%",  "|", "&",
                                            "^",   "<<", ">>",  "&&", "||", "=>"};
    return in_types(type, types, sizeof(types) / sizeof(types[0]));
}

static bool operator_token(const Token *t) {
    if (t->named || !operator_spelling(t->type)) return false;
    TSNode p = ts_node_parent(t->node);
    const char *pt = node_type(p);
    if (eq(pt, "binary")) return ts_node_eq(ts_node_child_by_field_name(p, "operator", 8), t->node);
    if (eq(pt, "assignment") || eq(pt, "operator_assignment")) return true;
    if (eq(pt, "optional_parameter") && eq(t->type, "=")) return true;
    if (eq(pt, "superclass") && eq(t->type, "<")) return true;
    if ((eq(pt, "pair") || eq(pt, "exception_variable") || eq(pt, "rescue")) && eq(t->type, "=>")) return true;
    return false;
}

static bool bracket_parent(TSNode open) {
    const char *pt = node_type(ts_node_parent(open));
    return eq(pt, "argument_list") || eq(pt, "parenthesized_statements") || eq(pt, "method_parameters") || eq(pt, "array") ||
           eq(pt, "element_reference") || eq(pt, "lambda_parameters") || eq(pt, "parenthesized_pattern") ||
           eq(pt, "array_pattern") || eq(pt, "destructured_parameter") || eq(pt, "destructured_left_assignment");
}

typedef enum { GAP_UNCHANGED, GAP_EMPTY, GAP_SPACE } Gap;

static bool same_row_gap(StrView source, const Tokens *tokens, size_t index) {
    const Token *left = &tokens->items[index];
    const Token *right = left + 1;
    return index + 1 < tokens->len && left->end_row == right->row &&
           only_blanks(source, left->end, right->start);
}

static void set_gap(const Tokens *tokens, Gap *gaps, size_t index, Gap replacement) {
    if (gaps[index] != GAP_UNCHANGED) return;  // The first edit wins.
    if (replacement == GAP_EMPTY && tokens->items[index].end == tokens->items[index + 1].start) return;
    gaps[index] = replacement;
}

Str ruby_format_spacing(StrView source, TSNode root) {
    Tokens tokens = {0};
    collect_tokens(root, &tokens);
    Gap *replacements = xcalloc(tokens.len, sizeof(*replacements));
    for (size_t i = 0; i + 1 < tokens.len; i++) {
        if (!same_row_gap(source, &tokens, i)) continue;
        const Token *a = &tokens.items[i], *b = &tokens.items[i + 1];
        bool empty = a->end == b->start;
        if (eq(b->type, "comment")) continue;  // trailing comments keep their alignment
        // No space before a comma.
        if (!b->named && eq(b->type, ",")) {
            if (!(eq(a->type, "(") || eq(a->type, "["))) set_gap(&tokens, replacements, i, GAP_EMPTY);
            continue;
        }
        // One space after a comma (unless a closer or a block's `|` follows).
        if (!a->named && eq(a->type, ",")) {
            if (eq(b->type, ")") || eq(b->type, "]") || eq(b->type, "}") || eq(b->type, "|")) continue;
            if (empty) set_gap(&tokens, replacements, i, GAP_SPACE);
            continue;
        }
        // Nothing inside parentheses and brackets.
        if (!a->named && (eq(a->type, "(") || eq(a->type, "[")) && bracket_parent(a->node)) {
            set_gap(&tokens, replacements, i, GAP_EMPTY);
            continue;
        }
        if (!b->named && (eq(b->type, ")") || eq(b->type, "]")) && bracket_parent(b->node) && !(eq(a->type, ",") && empty)) {
            set_gap(&tokens, replacements, i, GAP_EMPTY);
            continue;
        }
        // `x.each { |y| ... }`: a space before a block's brace.
        if (!b->named && eq(b->type, "{") && is_type(ts_node_parent(b->node), "block") && empty &&
            !eq(a->type, "(") && !eq(a->type, "[")) {
            set_gap(&tokens, replacements, i, GAP_SPACE);
            continue;
        }
        // `{ |x| x }`: spaces inside block braces and after the parameters.
        if (!a->named && eq(a->type, "{") && is_type(ts_node_parent(a->node), "block") && !eq(b->type, "}")) {
            if (empty) set_gap(&tokens, replacements, i, GAP_SPACE);
            continue;
        }
        if (!b->named && eq(b->type, "}") && is_type(ts_node_parent(b->node), "block") && !eq(a->type, "{")) {
            if (empty) set_gap(&tokens, replacements, i, GAP_SPACE);
            continue;
        }
        if (!a->named && eq(a->type, "|") && is_type(ts_node_parent(a->node), "block_parameters") &&
            ts_node_eq(ts_node_child(ts_node_parent(a->node), ts_node_child_count(ts_node_parent(a->node)) - 1), a->node)) {
            if (empty && !eq(b->type, "}")) set_gap(&tokens, replacements, i, GAP_SPACE);
            continue;
        }
        // `key: value`.
        if (!a->named && eq(a->type, ":") && (is_type(ts_node_parent(a->node), "pair") || is_type(ts_node_parent(a->node), "keyword_parameter"))) {
            if (empty) set_gap(&tokens, replacements, i, GAP_SPACE);
            continue;
        }
    }
    // Operators: both sides, decided together.
    for (size_t i = 1; i + 1 < tokens.len; i++) {
        const Token *op = &tokens.items[i];
        if (!operator_token(op)) continue;
        if (tokens.items[i - 1].end_row != op->row || !only_blanks(source, tokens.items[i - 1].end, op->start)) continue;  // leading operator
        bool before_empty = tokens.items[i - 1].end == op->start;
        const bool after_same_row = same_row_gap(source, &tokens, i);
        bool after_empty = after_same_row && op->end == tokens.items[i + 1].start;
        // `a -b`, `a *b`, `a <<B`, `a %w`, `a /b/`: Ruby may read the operator as starting an
        // argument, so the line is left as written.
        static const char *const prefixy[] = {"-", "+", "*", "&", "/", "<<", "%", "**", "::"};
        if (!before_empty && after_empty && in_types(op->type, prefixy, sizeof(prefixy) / sizeof(prefixy[0]))) continue;
        if (before_empty) set_gap(&tokens, replacements, i - 1, GAP_SPACE);
        if (after_empty) set_gap(&tokens, replacements, i, GAP_SPACE);
    }
    Str result = {0};
    size_t cursor = 0;
    for (size_t i = 0; i + 1 < tokens.len; ++i) {
        if (replacements[i] == GAP_UNCHANGED) continue;
        size_t end = tokens.items[i].end;
        str_append(&result, sv_sub(source, cursor, end - cursor));
        if (replacements[i] == GAP_SPACE) str_push(&result, ' ');
        cursor = tokens.items[i + 1].start;
    }
    str_append(&result, sv_sub(source, cursor, source.len - cursor));
    free(replacements);
    array_free(&tokens);
    return result;
}

static Str fingerprint(TSNode root, StrView source) {
    char *sexp = ts_node_string(root);
    Str result = str_from(sv_from_cstr(sexp ? sexp : ""));
    free(sexp);
    Tokens tokens = {0};
    collect_tokens(root, &tokens);
    for (size_t i = 0; i < tokens.len; ++i) {
        const Token *token = &tokens.items[i];
        if (!ruby_format_protected(token->node)) continue;
        str_push(&result, '\x01');
        str_append(&result, sv_sub(source, token->start, token->end - token->start));
    }
    array_free(&tokens);
    return result;
}

bool ruby_format_same_tree(TSNode left, StrView left_source, TSNode right, StrView right_source) {
    Str a = fingerprint(left, left_source);
    Str b = fingerprint(right, right_source);
    bool same = sv_eq(str_view(&a), str_view(&b));
    str_free(&a);
    str_free(&b);
    return same;
}

static bool whitespace(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
}

bool ruby_format_same_nonblank(StrView left, StrView right) {
    size_t a = 0, b = 0;
    for (;;) {
        while (a < left.len && whitespace(left.ptr[a])) ++a;
        while (b < right.len && whitespace(right.ptr[b])) ++b;
        if (a == left.len || b == right.len) return a == left.len && b == right.len;
        if (left.ptr[a++] != right.ptr[b++]) return false;
    }
}
