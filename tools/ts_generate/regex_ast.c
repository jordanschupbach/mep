#include "regex_ast.h"

#include "base/mem.h"

void ts_regex_query_free(TsRegexQuery *query) {
    str_free(&query->name);
    str_free(&query->value);
    *query = (TsRegexQuery){0};
}

void ts_regex_query_parse(TsRegexQuery *query, StrView text) {
    str_clear(&query->name);
    str_clear(&query->value);
    size_t separator = sv_find(text, SV_LIT("!="), 0);
    query->not_equal = separator != SV_NPOS;
    if (separator == SV_NPOS) separator = sv_find_char(text, ':', 0);
    if (separator == SV_NPOS) separator = sv_find_char(text, '=', 0);
    query->has_value = separator != SV_NPOS;
    if (!query->has_value) {
        str_append_n(&query->name, text.ptr, text.len);
        return;
    }
    const size_t start = separator + (query->not_equal ? 2u : 1u);
    str_append_n(&query->name, text.ptr, separator);
    str_append_n(&query->value, text.ptr + start, text.len - start);
}

void ts_regex_class_item_free(TsRegexClassItem *item) {
    ts_regex_query_free(&item->unicode);
    ts_regex_class_set_free(item->bracketed);
    for (size_t i = 0; i < item->items.len; ++i) ts_regex_class_item_free(&item->items.items[i]);
    array_free(&item->items);
    *item = (TsRegexClassItem){0};
}

void ts_regex_class_set_free(TsRegexClassSet *set) {
    if (!set) return;
    ts_regex_class_item_free(&set->item);
    ts_regex_class_set_free(set->lhs);
    ts_regex_class_set_free(set->rhs);
    free(set);
}

void ts_regex_ast_free(TsRegexAst *ast) {
    array_free(&ast->flags);
    ts_regex_query_free(&ast->unicode);
    ts_regex_class_set_free(ast->set);
    str_free(&ast->capture_name);
    for (size_t i = 0; i < ast->asts.len; ++i) ts_regex_ast_free(&ast->asts.items[i]);
    array_free(&ast->asts);
    *ast = (TsRegexAst){.greedy = true};
}

void ts_regex_ast_set_flags(TsRegexAst *ast, const TsRegexFlag *flags, size_t count) {
    array_resize(&ast->flags, count);
    if (count) memcpy(ast->flags.items, flags, count * sizeof(*flags));
}

void ts_regex_ast_push(TsRegexAst *parent, TsRegexAst child) { array_push(&parent->asts, child); }
void ts_regex_class_item_push(TsRegexClassItem *parent, TsRegexClassItem child) { array_push(&parent->items, child); }

TsRegexClassSet *ts_regex_class_set_item(TsRegexClassItem item) {
    TsRegexClassSet *set = xmalloc(sizeof(*set));
    *set = (TsRegexClassSet){.item = item};
    return set;
}

TsRegexClassSet *ts_regex_class_set_binary(TsRegexClassOp op, TsRegexClassSet *lhs, TsRegexClassSet *rhs) {
    TsRegexClassSet *set = xmalloc(sizeof(*set));
    *set = (TsRegexClassSet){.binary = true, .op = op, .lhs = lhs, .rhs = rhs};
    return set;
}
