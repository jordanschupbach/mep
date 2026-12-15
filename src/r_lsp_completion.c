#include "r_lsp_completion.h"

#include "base/sort.h"
#include "r_lsp_analyze.h"
#include "r_lsp_cursor.h"
#include "r_lsp_signature.h"

#include <ctype.h>

enum {
    COMPLETE_FUNCTION = 3, COMPLETE_FIELD = 5, COMPLETE_VARIABLE = 6,
    COMPLETE_MODULE = 9, COMPLETE_KEYWORD = 14, COMPLETE_CONSTANT = 21, MAX_ITEMS = 200,
};

typedef struct {
    RCompletions items;
    StrMap seen;
    StrView prefix;
    int start, end;
} Collector;

static const RAstNode *node_at(const RAst *ast, int index) {
    static const RAstNode empty = {0};
    return index >= 0 && (size_t)index < ast->nodes.len ? &ast->nodes.items[index] : &empty;
}

static bool matches(StrView name, StrView prefix) {
    if (prefix.len > name.len) return false;
    for (size_t i = 0; i < prefix.len; ++i) {
        if (tolower((unsigned char)name.ptr[i]) != tolower((unsigned char)prefix.ptr[i])) return false;
    }
    return true;
}

static void offer(Collector *out, StrView name, StrView suffix, int kind, StrView detail, StrView doc) {
    if (out->items.len >= MAX_ITEMS || !matches(name, out->prefix)) return;
    bool added;
    strmap_put(&out->seen, name, &added);
    if (!added) return;
    RCompletion item = {
        .label = str_from(name), .insert_text = str_from(name), .detail = str_from(detail),
        .documentation = str_from(doc), .kind = kind, .replace_start = out->start, .replace_end = out->end,
    };
    str_append(&item.insert_text, suffix);
    array_push(&out->items, item);
}

static void offer_vocab(Collector *out, const RLspVocabEntry *entries, size_t count, int kind) {
    for (size_t i = 0; i < count; ++i) {
        const RLspVocabEntry *entry = &entries[i];
        StrView name = sv_from_cstr(entry->name);
        if (kind == COMPLETE_CONSTANT && (sv_eq_cstr(name, "T") || sv_eq_cstr(name, "F")) &&
            !sv_eq(out->prefix, name)) continue;
        offer(out, name, (StrView){0}, kind, sv_from_cstr(entry->detail), sv_from_cstr(entry->doc));
    }
}

static void offer_functions(Collector *out, StrView package) {
    size_t count;
    const RLspFunctionEntry *entries = r_lsp_function_vocab(&count);
    for (size_t i = 0; i < count && out->items.len < MAX_ITEMS; ++i) {
        const RLspFunctionEntry *entry = &entries[i];
        StrView name = sv_from_cstr(entry->name);
        if ((package.len && !sv_eq_cstr(package, entry->package)) || !matches(name, out->prefix)) continue;
        Str detail = r_lsp_builtin_signature(entry);
        str_append(&detail, SV_LIT("  "));
        str_append_cstr(&detail, entry->package);
        offer(out, name, (StrView){0}, COMPLETE_FUNCTION, str_view(&detail), sv_from_cstr(entry->doc));
        str_free(&detail);
    }
}

static void offer_field(Collector *out, StrView object, StrView field, StrView doc) {
    if (!matches(field, out->prefix)) return;
    Str detail = str_from(object);
    str_push(&detail, '$');
    str_append(&detail, field);
    offer(out, field, (StrView){0}, COMPLETE_FIELD, str_view(&detail), doc);
    str_free(&detail);
}

static void offer_fields(Collector *out, const RAst *ast, StrView object, int line, int col) {
    Str doc = str_from(SV_LIT("A field of "));
    str_append(&doc, object);
    str_append(&doc, SV_LIT(" used in this file."));
    StrView documentation = str_view(&doc);
    for (size_t i = 0; i < ast->nodes.len && out->items.len < MAX_ITEMS; ++i) {
        const RAstNode *node = &ast->nodes.items[i];
        if (node->kind != R_AST_BINARY || node->kids.len != 2) continue;
        const RAstNode *lhs = node_at(ast, node->kids.items[0]);
        const RAstNode *rhs = node_at(ast, node->kids.items[1]);
        if (lhs->kind != R_AST_IDENT || !sv_eq(str_view(&lhs->text), object)) continue;
        StrView op = str_view(&node->text);
        if (sv_eq_cstr(op, "$") || sv_eq_cstr(op, "@")) {
            if (rhs->kind == R_AST_IDENT && !r_lsp_range_contains(rhs->range, line, col) && rhs->range.end_col != col) {
                offer_field(out, object, str_view(&rhs->text), documentation);
            }
            continue;
        }
        if (!(sv_eq_cstr(op, "<-") || sv_eq_cstr(op, "=") || sv_eq_cstr(op, ":=")) ||
            rhs->kind != R_AST_CALL || !rhs->kids.len) continue;
        const RAstNode *callee = node_at(ast, rhs->kids.items[0]);
        if (callee->kind != R_AST_IDENT) continue;
        StrView name = str_view(&callee->text);
        if (!(sv_eq_cstr(name, "list") || sv_eq_cstr(name, "data.frame") || sv_eq_cstr(name, "c") ||
              sv_eq_cstr(name, "setNames") || sv_eq_cstr(name, "tibble"))) continue;
        for (size_t j = 0; j < rhs->args.len; ++j) {
            StrView field = str_view(&rhs->args.items[j].name);
            if (field.len) offer_field(out, object, field, documentation);
        }
    }
    str_free(&doc);
}

static StrView parameter_name(StrView text) {
    text = sv_sub(text, 0, sv_find_char(text, '=', 0));
    while (text.len && isspace((unsigned char)text.ptr[0])) text = sv_tail(text, 1);
    while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) --text.len;
    return text;
}

static void offer_parameters(Collector *out, const RAst *ast, const RScopeTable *table, StrView callee, int scope) {
    Str doc = str_from(SV_LIT("An argument of "));
    str_append(&doc, callee);
    str_append(&doc, SV_LIT("()."));
    const RLspFunctionEntry *entry = r_lsp_find_function(callee);
    if (entry) {
        StrList params = r_lsp_split_params(sv_from_cstr(entry->params));
        for (size_t i = 0; i < params.len; ++i) {
            StrView formal = str_view(&params.items[i]);
            StrView name = parameter_name(formal);
            if (!sv_eq_cstr(name, "...")) {
                offer(out, name, SV_LIT(" = "), COMPLETE_FIELD, formal, str_view(&doc));
            }
        }
        strlist_free(&params);
    } else {
        int index = r_lsp_lookup(table, callee, scope);
        if (index >= 0) {
            const RAstNode *value = node_at(ast, table->bindings.items[index].value_node);
            if (value->kind == R_AST_FUNCTION) {
                for (size_t i = 0; i < value->args.len; ++i) {
                    StrView name = str_view(&value->args.items[i].name);
                    if (name.len && !sv_eq_cstr(name, "...")) {
                        offer(out, name, SV_LIT(" = "), COMPLETE_FIELD, name, str_view(&doc));
                    }
                }
            }
        }
    }
    str_free(&doc);
}

static void offer_bindings(Collector *out, const RAst *ast, const RScopeTable *table, int scope) {
    for (int index = scope; index >= 0 && out->items.len < MAX_ITEMS; index = table->scopes.items[index].parent) {
        RAstIndices sorted = r_lsp_scope_sorted_bindings(table, index);
        for (size_t i = 0; i < sorted.len && out->items.len < MAX_ITEMS; ++i) {
            const RBinding *binding = &table->bindings.items[sorted.items[i]];
            StrView name = str_view(&binding->name);
            if (!matches(name, out->prefix)) continue;
            bool function = binding->kind == R_BIND_FUNCTION;
            Str detail;
            if (function) {
                const RAstNode *fn = node_at(ast, binding->value_node);
                detail = str_from(name);
                str_push(&detail, '(');
                bool any = false;
                for (size_t j = 0; j < fn->args.len; ++j) {
                    StrView arg = str_view(&fn->args.items[j].name);
                    if (any) str_append(&detail, SV_LIT(", "));
                    str_append(&detail, arg);
                    any = any || arg.len;
                }
                str_push(&detail, ')');
            } else if (binding->kind == R_BIND_PARAMETER) {
                detail = str_from(SV_LIT("argument"));
            } else {
                detail = str_printf("defined at line %d", binding->range.line + 1);
            }
            offer(out, name, (StrView){0}, function ? COMPLETE_FUNCTION : COMPLETE_VARIABLE, str_view(&detail),
                  function ? SV_LIT("Defined in this file.") : SV_LIT("Bound in this file."));
            str_free(&detail);
        }
        array_free(&sorted);
    }
}

static int completion_order(const void *left, const void *right, void *context) {
    (void)context;
    const RCompletion *a = left, *b = right;
    if (a->label.len != b->label.len) return a->label.len < b->label.len ? -1 : 1;
    return sv_cmp(str_view(&a->label), str_view(&b->label));
}

static void offer_base(Collector *out) {
    size_t start = out->items.len, count;
    const RLspVocabEntry *vocab = r_lsp_keyword_vocab(&count);
    offer_vocab(out, vocab, count, COMPLETE_KEYWORD);
    vocab = r_lsp_constant_vocab(&count);
    offer_vocab(out, vocab, count, COMPLETE_CONSTANT);
    offer_functions(out, (StrView){0});
    const char *const *names = r_lsp_base_names(&count);
    for (size_t i = 0; i < count && out->items.len < MAX_ITEMS; ++i) {
        offer(out, sv_from_cstr(names[i]), (StrView){0}, COMPLETE_FUNCTION, SV_LIT("base R"), (StrView){0});
    }
    if (start < out->items.len) {
        sort_stable(out->items.items + start, out->items.len - start, sizeof(*out->items.items), completion_order, NULL);
    }
}

RCompletions r_lsp_completions(const StrView *lines, size_t count, int line, int col,
                              StrView directory, bool check_files) {
    RCursorContext cursor = r_lsp_cursor_context(lines, count, line, col);
    Collector out = {.prefix = cursor.word, .start = cursor.word_start, .end = col};
    strmap_init(&out.seen, sizeof(bool));
    StrView callee = str_view(&cursor.callee);
    if (cursor.in_comment) {
        if (cursor.after_at) {
            size_t tags;
            const RLspVocabEntry *entries = r_lsp_roxygen_vocab(&tags);
            offer_vocab(&out, entries, tags, COMPLETE_KEYWORD);
        }
    } else if (cursor.in_string) {
        // No code completion inside a literal.
    } else if (cursor.namespace_package.len) {
        offer_functions(&out, cursor.namespace_package);
    } else if (cursor.dollar_object.len) {
        RAst ast = r_lsp_parse(lines, count);
        offer_fields(&out, &ast, cursor.dollar_object, line, col);
        r_lsp_parse_free(&ast);
    } else if (cursor.arg_index == 0 &&
               (sv_eq_cstr(callee, "library") || sv_eq_cstr(callee, "require") ||
                sv_eq_cstr(callee, "requireNamespace") || sv_eq_cstr(callee, "loadNamespace"))) {
        size_t packages;
        const RLspVocabEntry *entries = r_lsp_package_vocab(&packages);
        offer_vocab(&out, entries, packages, COMPLETE_MODULE);
    } else {
        RAst ast = r_lsp_parse(lines, count);
        RScopeTable table = {0};
        RAnalysisDiagnostics diagnostics = {0};
        r_lsp_analyze(&ast, lines, count, directory, check_files, &table, &diagnostics);
        int scope = r_lsp_scope_at(&table, line, col);
        if (callee.len && !cursor.named_arg) offer_parameters(&out, &ast, &table, callee, scope);
        offer_bindings(&out, &ast, &table, scope);
        offer_base(&out);
        r_lsp_analysis_diagnostics_free(&diagnostics);
        r_lsp_scope_table_free(&table);
        r_lsp_parse_free(&ast);
    }
    strmap_free(&out.seen);
    r_lsp_cursor_context_free(&cursor);
    return out.items;
}

void r_lsp_completions_free(RCompletions *items) {
    for (size_t i = 0; i < items->len; ++i) {
        RCompletion *item = &items->items[i];
        str_free(&item->label);
        str_free(&item->insert_text);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(items);
}
