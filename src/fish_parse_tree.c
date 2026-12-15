#include "fish_parse_tree.h"

int fish_parse_tree_add_node(FishParseTree *tree, FishCheckKind kind, FishCheckRole role, int parent) {
    int index = (int)tree->nodes.len;
    FishParseNode node = {.kind = kind, .role = role, .parent = parent};
    array_push(&tree->nodes, node);
    if (parent >= 0) array_push(&tree->nodes.items[parent].kids, index);
    return index;
}

int fish_parse_tree_field(const FishParseTree *tree, int index, FishCheckRole role) {
    const FishParseNode *node = &tree->nodes.items[index];
    for (size_t i = 0; i < node->kids.len; i++) {
        int child = node->kids.items[i];
        if (tree->nodes.items[child].role == role) return child;
    }
    return -1;
}

void fish_parse_add_range(FishParseRanges *ranges, size_t start, size_t len) {
    FishCheckRange range = {start, len};
    array_push(ranges, range);
}

void fish_parse_add_error(FishParseTree *tree, size_t start, size_t len, StrView text) {
    FishParseError error = {start, len, str_from(text)};
    array_push(&tree->parse_errors, error);
}

void fish_parse_tree_free(FishParseTree *tree) {
    for (size_t i = 0; i < tree->nodes.len; i++) array_free(&tree->nodes.items[i].kids);
    for (size_t i = 0; i < tree->parse_errors.len; i++) str_free(&tree->parse_errors.items[i].text);
    array_free(&tree->nodes);
    array_free(&tree->comments);
    array_free(&tree->semis);
    array_free(&tree->errors);
    array_free(&tree->parse_errors);
    tree->any_error = false;
}

bool fish_parse_is_leaf(FishCheckKind kind) {
    return kind == FISH_KIND_Argument || kind == FISH_KIND_VariableAssignment ||
           kind == FISH_KIND_MaybeNewlines || kind == FISH_KIND_Keyword || kind == FISH_KIND_Token;
}

static bool combine_range(const FishParseTree *tree, int index, FishCheckRange *total) {
    const FishParseNode *node = &tree->nodes.items[index];
    if (fish_parse_is_leaf(node->kind)) {
        if (!node->sourced) return false;
        if (!node->len) return true;
        if (!total->len) {
            *total = (FishCheckRange){node->start, node->len};
        } else {
            size_t start = total->start < node->start ? total->start : node->start;
            size_t total_end = total->start + total->len;
            size_t node_end = node->start + node->len;
            size_t end = total_end > node_end ? total_end : node_end;
            *total = (FishCheckRange){start, end - start};
        }
        return true;
    }
    for (size_t i = 0; i < node->kids.len; i++) {
        if (!combine_range(tree, node->kids.items[i], total)) return false;
    }
    return true;
}

bool fish_parse_tree_range(const FishParseTree *tree, int index, FishCheckRange *out) {
    *out = (FishCheckRange){0};
    if (combine_range(tree, index, out)) return true;
    *out = (FishCheckRange){0};
    return false;
}

bool fish_parse_is_builtin(const char32_t *text, size_t len) {
    if (!len) return false;
    static const char32_t *const builtins[] = {
        U"!", U".", U":", U"[", U"_", U"abbr", U"and", U"argparse", U"begin", U"bg", U"bind", U"block",
        U"break", U"breakpoint", U"builtin", U"case", U"cd", U"command", U"commandline", U"complete",
        U"contains", U"continue", U"count", U"disown", U"echo", U"else", U"emit", U"end", U"eval", U"exec",
        U"exit", U"false", U"fg", U"fish_indent", U"fish_key_reader", U"for", U"function", U"functions",
        U"history", U"if", U"jobs", U"math", U"not", U"or", U"path", U"printf", U"pwd", U"random", U"read",
        U"realpath", U"return", U"set", U"set_color", U"source", U"status", U"string", U"switch", U"test",
        U"time", U"true", U"type", U"ulimit", U"wait", U"while",
    };
    for (size_t i = 0; i < sizeof builtins / sizeof *builtins; i++) {
        const char32_t *name = builtins[i];
        size_t j = 0;
        while (j < len && name[j] && name[j] == text[j]) j++;
        if (j == len && !name[j]) return true;
    }
    return false;
}
