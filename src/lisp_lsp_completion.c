#include "lisp_lsp_completion.h"

#include <stdlib.h>

#include "lisp_lsp_hover.h"
#include "lisp_lsp_library_doc.h"
#include "lisp_lsp_signature.h"
#include "lisp_lsp_vocab.h"
#include "lisp_reader.h"

typedef struct Completion {
    LispDocumentCompletions items;
    StrMap seen;
    Str pkg, prefix;
    int line, start, end;
    bool upper, keyword, internal;
} Completion;

static bool symbol_char(char c) {
    switch (c) {
        case ' ': case '\t': case '(': case ')': case '\'': case '`':
        case ',': case '"': case ';': case '#': return false;
        default: return true;
    }
}

static bool all_upper(StrView word) {
    bool upper = false;
    for (size_t i = 0; i < word.len; ++i) {
        char c = word.ptr[i];
        if (c >= 'a' && c <= 'z') return false;
        if (c >= 'A' && c <= 'Z') upper = true;
    }
    return upper;
}

static Completion completion_context(StrView text, int line, int col) {
    Completion out = {.line = line, .end = (size_t)col < text.len ? col : (int)text.len};
    out.start = out.end;
    while (out.start > 0 && symbol_char(text.ptr[out.start - 1])) --out.start;
    StrView word = sv_sub(text, (size_t)out.start, (size_t)(out.end - out.start));
    size_t colon = sv_rfind_char(word, ':');
    if (colon != SV_NPOS) {
        out.internal = colon > 0 && word.ptr[colon - 1] == ':';
        size_t end = colon;
        while (end && word.ptr[end - 1] == ':') --end;
        out.pkg = str_from(sv_sub(word, 0, end));
        str_ascii_upper(&out.pkg);
        out.keyword = !out.pkg.len;
        out.start += (int)colon + 1;
        word = sv_tail(word, colon + 1);
    }
    out.upper = all_upper(word);
    out.prefix = str_from(word);
    str_ascii_upper(&out.prefix);
    strmap_init(&out.seen, 1);
    return out;
}

static bool match(const Completion *out, StrView name) {
    return sv_starts_with(name, sv_from_cstr(str_cstr(&out->prefix)));
}

static void add(Completion *out, StrView name, LispCompletionKind kind, Str detail, Str doc) {
    Str label = str_from(name);
    str_ascii_lower(&label);
    bool added;
    strmap_put(&out->seen, str_view(&label), &added);
    if (!added) {
        str_free(&label);
        str_free(&detail);
        str_free(&doc);
        return;
    }
    Str insert = str_from(str_view(&label));
    if (out->upper) str_ascii_upper(&insert);
    LispDocumentCompletion item = {label, insert, detail, doc, kind, out->start, out->end};
    array_push(&out->items, item);
}

static Str call_detail(StrView name, StrView lambda) {
    Str detail = str_from(name);
    str_ascii_lower(&detail);
    Str out = str_from_cstr("(");
    str_append(&out, str_view(&detail));
    str_free(&detail);
    if (lambda.len) {
        str_push(&out, ' ');
        str_append(&out, lambda);
    }
    str_push(&out, ')');
    return out;
}

static LispCompletionKind binding_kind(const LispBinding *b) {
    switch (b->kind) {
        case LISP_BIND_FUNCTION: case LISP_BIND_MACRO: case LISP_BIND_LOCAL_FUNCTION: case LISP_BIND_LOCAL_MACRO:
        case LISP_BIND_SETF_FN: case LISP_BIND_STRUCT_FN: return LISP_COMPLETION_FUNCTION;
        case LISP_BIND_GENERIC: case LISP_BIND_ACCESSOR: return LISP_COMPLETION_METHOD;
        case LISP_BIND_CONSTANT: return LISP_COMPLETION_CONSTANT;
        case LISP_BIND_TYPE_NAME: return LISP_COMPLETION_CLASS;
        default: return LISP_COMPLETION_VARIABLE;
    }
}

static LispCompletionKind cl_kind(const LispClDecl *d) {
    if (lisp_lsp_cl_has_kind(d, SV_LIT("special-operator")) || lisp_lsp_cl_has_kind(d, SV_LIT("macro")))
        return LISP_COMPLETION_KEYWORD;
    if (lisp_lsp_cl_has_kind(d, SV_LIT("generic-function"))) return LISP_COMPLETION_METHOD;
    if (lisp_lsp_cl_has_kind(d, SV_LIT("function"))) return LISP_COMPLETION_FUNCTION;
    if (lisp_lsp_cl_has_kind(d, SV_LIT("constant"))) return LISP_COMPLETION_CONSTANT;
    if (lisp_lsp_cl_has_kind(d, SV_LIT("variable"))) return LISP_COMPLETION_VARIABLE;
    if (lisp_lsp_cl_has_kind(d, SV_LIT("class")) || lisp_lsp_cl_has_kind(d, SV_LIT("type"))) return LISP_COMPLETION_CLASS;
    return LISP_COMPLETION_TEXT;
}

static void add_cl(Completion *out) {
    for (size_t i = 0; i < kLispClDeclCount; ++i) {
        const LispClDecl *d = &kLispClDecls[i];
        StrView name = sv_from_cstr(d->name);
        if (!match(out, name)) continue;
        StrView lambda = sv_from_cstr(d->lambda_list);
        Str detail = lisp_lsp_cl_is_operator(d) && lambda.len ? call_detail(name, lambda) : str_from_cstr(d->kinds);
        const LispLspVocabEntry *v = lisp_lsp_find_vocab(name);
        add(out, name, cl_kind(d), detail, str_from_cstr(v ? v->doc : d->doc));
    }
}

static void add_library_symbol(Completion *out, const LispLibView *view, StrView pkg, StrView name) {
    LispLibViewDefs defs = lisp_lib_view_defs(view, pkg, name);
    size_t methods = 0;
    const LispLibSourceDef *generic = NULL, *first_method = NULL;
    for (size_t i = 0; i < defs.count; ++i) {
        const LispLibSourceDef *d = defs.items[i];
        StrView doc = str_view(&d->doc);
        switch (d->kind) {
            case LISP_LIB_FUNCTION:
            case LISP_LIB_MACRO: {
                Str lower = str_from(name);
                str_ascii_lower(&lower);
                StrList signatures = lisp_lib_doc_signatures(doc, str_view(&lower));
                StrView lambda = signatures.len ? str_view(&signatures.items[0]) : str_view(&d->lambda_list);
                add(out, name, d->kind == LISP_LIB_MACRO ? LISP_COMPLETION_KEYWORD : LISP_COMPLETION_FUNCTION,
                    call_detail(name, lambda), lisp_lsp_first_paragraph(doc));
                strlist_free(&signatures);
                str_free(&lower);
                return;
            }
            case LISP_LIB_GENERIC: generic = d; break;
            case LISP_LIB_METHOD:
            case LISP_LIB_ACCESSOR:
                ++methods;
                if (!first_method) first_method = d;
                break;
            case LISP_LIB_CLASS:
            case LISP_LIB_CONDITION:
            case LISP_LIB_STRUCT:
                add(out, name, LISP_COMPLETION_CLASS, str_from_cstr("class"), lisp_lsp_first_paragraph(doc));
                return;
            case LISP_LIB_TYPE:
                add(out, name, LISP_COMPLETION_TYPE_PARAMETER, str_from_cstr("type"), lisp_lsp_first_paragraph(doc));
                return;
            case LISP_LIB_CONSTANT:
            case LISP_LIB_VARIABLE:
                add(out, name, d->kind == LISP_LIB_CONSTANT ? LISP_COMPLETION_CONSTANT : LISP_COMPLETION_VARIABLE,
                    str_from_cstr(d->kind == LISP_LIB_CONSTANT ? "constant" : "variable"), lisp_lsp_first_paragraph(doc));
                return;
        }
    }
    if (generic || methods) {
        const LispLibSourceDef *documented = first_method && first_method->doc.len ? first_method : generic;
        Str detail = methods ? str_printf("generic function (%zu methods)", methods) : str_from_cstr("generic function");
        Str doc = documented ? lisp_lsp_first_paragraph(str_view(&documented->doc)) : (Str){0};
        add(out, name, LISP_COMPLETION_METHOD, detail, doc);
    } else {
        Str detail = str_from_cstr("exported from ");
        str_append(&detail, pkg);
        add(out, name, LISP_COMPLETION_TEXT, detail, (Str){0});
    }
}

static void add_package(Completion *out, const LispLibQuery *query, StrView prefix, bool internal) {
    const LispLibSourcePackage *pkg = lisp_lib_resolve_prefix(query->view, &query->refs, prefix);
    if (!pkg) return;
    StrView package = str_view(&pkg->name);
    StrMap names = {0};
    const StrMap *candidates = &pkg->exports;
    if (internal) {
        strmap_init(&names, 1);
        for (size_t i = 0; i < strmap_len(candidates); ++i) strmap_put(&names, strmap_key_at(candidates, i), NULL);
        StrList symbols = lisp_lib_view_symbols(query->view, package);
        for (size_t i = 0; i < symbols.len; ++i) {
            StrView symbol = str_view(&symbols.items[i]);
            if (sv_find_char(symbol, '(', 0) == SV_NPOS) strmap_put(&names, symbol, NULL);
        }
        strlist_free(&symbols);
        candidates = &names;
    }
    size_t *order = strmap_sorted_order(candidates);
    for (size_t i = 0; i < strmap_len(candidates); ++i) {
        StrView name = strmap_key_at(candidates, order[i]);
        if (match(out, name)) add_library_symbol(out, query->view, package, name);
    }
    free(order);
    strmap_free(&names);
}

static void add_keywords(Completion *out, const LispReaderTree *tree, const LispBindingIndex *index,
                         const LispLibQuery *query) {
    int op = lisp_lsp_enclosing_operator(tree, out->line, out->start - 1, NULL);
    if (op >= 0) {
        LispOperatorSignature sig = lisp_lsp_operator_signature(tree, index, query->view, &query->refs, op, 0);
        if (sig.found) {
            LispLspLambdaShape shape = lisp_lsp_lambda_text(str_view(&sig.lambda));
            Str name = str_from(str_view(&tree->nodes.items[op].name));
            str_ascii_lower(&name);
            for (size_t i = 0; i < shape.keys.len; ++i) {
                StrView key = str_view(&shape.keys.items[i]);
                if (!match(out, key)) continue;
                Str detail = str_from_cstr("keyword argument of ");
                str_append(&detail, str_view(&name));
                add(out, key, LISP_COMPLETION_KEYWORD, detail, (Str){0});
            }
            str_free(&name);
            strlist_free(&shape.keys);
        }
        str_free(&sig.lambda);
        str_free(&sig.documentation);
    }
    for (size_t i = 0; i < tree->nodes.len; ++i) {
        const LispReaderNode *n = &tree->nodes.items[i];
        StrView name = str_view(&n->name);
        if (n->kind != LISP_READER_SYMBOL || !sv_eq_cstr(str_view(&n->package), "KEYWORD") ||
            !match(out, name) || sv_eq(name, str_view(&out->prefix))) continue;
        add(out, name, LISP_COMPLETION_KEYWORD, str_from_cstr("keyword"), (Str){0});
    }
}

static void add_binding(Completion *out, const LispBinding *b, bool global) {
    StrView name = str_view(&b->name);
    if (global ? sv_find_char(name, '(', 0) != SV_NPOS : b->ns != LISP_SCOPE_VAR && b->ns != LISP_SCOPE_FUNC)
        return;
    if (!match(out, name)) return;
    if (b->range.line == out->line && b->range.col <= out->end && out->end <= b->range.end_col) return;
    Str doc = global ? lisp_lsp_first_paragraph(str_view(&b->doc)) : (Str){0};
    add(out, name, binding_kind(b), lisp_lsp_binding_title(b), doc);
}

static void add_visible_bindings(Completion *out, const LispBindingIndex *index) {
    const LispScopeIndex *graph = &index->scopes;
    for (size_t i = 1; i < graph->scopes.len; ++i) {
        const LispLexicalScope *scope = &graph->scopes.items[i];
        LispReaderRange range = scope->range;
        bool inside = lisp_reader_range_contains(range, out->line, out->end) ||
                      (range.end_line == out->line && range.end_col == out->end &&
                       (out->line > range.line || (out->line == range.line && out->end >= range.col)));
        if (!inside) continue;
        for (size_t j = 0; j < scope->bindings.len; ++j)
            add_binding(out, &index->bindings.items[scope->bindings.items[j]], false);
    }
    const LispReaderIndices *global = &graph->scopes.items[0].bindings;
    for (size_t i = 0; i < global->len; ++i) add_binding(out, &index->bindings.items[global->items[i]], true);
}

static void collect(Completion *out, const StrView *lines, size_t count, StrView path) {
    LispReaderTree tree = lisp_reader_read(lines, count);
    LispLibQuery query = {0};
    if (!out->keyword || path.len) query = lisp_lib_query(&tree, path);
    StrView pkg = str_view(&out->pkg);
    if (pkg.len && !sv_eq_cstr(pkg, "CL") && !sv_eq_cstr(pkg, "COMMON-LISP")) {
        add_package(out, &query, pkg, out->internal);
    } else if (out->keyword || !pkg.len) {
        LispBindingIndex index = lisp_lsp_binding_index(&tree, lines, count);
        if (out->keyword) {
            add_keywords(out, &tree, &index, &query);
        } else {
            add_visible_bindings(out, &index);
            if (query.view && out->prefix.len) {
                for (size_t i = 0; i < query.refs.uses.len; ++i)
                    add_package(out, &query, str_view(&query.refs.uses.items[i]), false);
            }
            if (out->prefix.len || (out->start > 0 && lines[out->line].ptr[out->start - 1] == '(')) add_cl(out);
        }
        lisp_lsp_binding_index_free(&index);
    } else {
        add_cl(out);
    }
    lisp_lib_query_free(&query);
    lisp_reader_tree_free(&tree);
}

LispDocumentCompletions lisp_lsp_completions(const StrView *lines, size_t count, int line, int col, StrView path) {
    if (line < 0 || (size_t)line >= count || col < 0) return (LispDocumentCompletions){0};
    Completion out = completion_context(lines[line], line, col);
    collect(&out, lines, count, path);
    strmap_free(&out.seen);
    str_free(&out.prefix);
    str_free(&out.pkg);
    return out.items;
}

void lisp_lsp_completions_free(LispDocumentCompletions *completions) {
    for (size_t i = 0; i < completions->len; ++i) {
        LispDocumentCompletion *item = &completions->items[i];
        str_free(&item->label);
        str_free(&item->insert_text);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(completions);
}
