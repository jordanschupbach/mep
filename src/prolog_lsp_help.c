#include "prolog_lsp_help.h"

#include "base/fs.h"
#include "base/sort.h"

static void append_entry(Str *out, Str entry) {
    if (out->len) str_append_cstr(out, "\n\n---\n\n");
    str_append(out, str_view(&entry));
    str_free(&entry);
}

static const PrologFile *find_module(const PrologLspDocument *doc, StrView module) {
    PrologFiles files = prolog_lsp_index_files(doc ? doc->decls : NULL);
    const PrologFile *match = NULL;
    for (size_t i = 0; i < files.len; ++i) {
        if (sv_eq(str_view(&files.items[i]->native.module), module)) {
            match = files.items[i];
            break;
        }
    }
    prolog_lsp_index_files_free(&files);
    return match;
}

static Str module_documentation(const PrologFile *file, StrView module) {
    Str quoted = prolog_lsp_quote_atom(module);
    Str markdown = str_printf("```prolog\n:- module(%s, ...).\n```", str_cstr(&quoted));
    str_free(&quoted);
    if (file->native.module_title.len)
        str_appendf(&markdown, "\n\n**%s**", str_cstr(&file->native.module_title));
    if (file->native.module_doc.len) {
        Str body = prolog_lsp_doc_markdown(str_view(&file->native.module_doc));
        str_append_cstr(&markdown, "\n\n");
        str_append(&markdown, str_view(&body));
        str_free(&body);
    }
    str_appendf(&markdown, "\n\n*%zu exported predicates, ", file->native.exports.len);
    str_append(&markdown, path_basename(str_view(&file->path)));
    str_push(&markdown, '*');
    return markdown;
}

Str prolog_lsp_module_help(const PrologLspDocument *doc, StrView module) {
    const PrologFile *file = find_module(doc, module);
    if (file) return module_documentation(file, module);
    const StrView builtin = prolog_lsp_builtin_library_module(module);
    Str markdown = {0};
    if (builtin.len) {
        str_append_cstr(&markdown, "```prolog\n:- use_module(library(");
        str_append(&markdown, module);
        str_append_cstr(&markdown, ")).\n```\n\n*SWI-Prolog library (module ");
        str_append(&markdown, builtin);
        str_appendf(&markdown, "), %zu predicates known to mep-prolog-lsp*",
                    prolog_lsp_builtins_by_module(builtin).len);
    }
    return markdown;
}

static void find_by_name(PrologResolved *resolved, const PrologLspDocument *doc, StrView name, StrView qualifier) {
    PrologFiles files = prolog_lsp_index_files(doc ? doc->decls : NULL);
    for (size_t i = 0; i < files.len; ++i) {
        const PrologFile *file = files.items[i];
        if (qualifier.len && !sv_eq(str_view(&file->native.module), qualifier)) continue;
        const PrologPredicateMatches matches = prolog_predicate_index_name(&file->native.lookup, name);
        for (size_t j = 0; j < matches.len; ++j)
            array_push(&resolved->refs, ((PrologResolvedRef){file, matches.items[j]}));
    }
    prolog_lsp_index_files_free(&files);
    if (resolved->refs.len) return;
    const PrologBuiltinList builtins = prolog_lsp_builtins_by_name(name);
    for (size_t i = 0; i < builtins.len; ++i) {
        const PrologBuiltin *entry = builtins.items[i];
        if (!qualifier.len || sv_eq_cstr(qualifier, entry->module)) array_push(&resolved->builtins, entry);
    }
}

static void find_private(PrologResolved *resolved, const PrologLspDocument *doc, StrView name, int arity) {
    PrologFiles files = prolog_lsp_index_files(doc ? doc->decls : NULL);
    Str key = str_from(name);
    str_appendf(&key, "/%d", arity);
    for (size_t i = 0; i < files.len; ++i) {
        const PrologFile *file = files.items[i];
        const int index = prolog_predicate_index_find(&file->native.lookup, str_view(&key));
        if (index >= 0) array_push(&resolved->refs, ((PrologResolvedRef){file, index}));
    }
    str_free(&key);
    prolog_lsp_index_files_free(&files);
}

static int compare_arity(const void *left, const void *right, void *context) {
    (void)context;
    const PrologResolvedRef *a = left, *b = right;
    const int arity_a = a->file->native.predicates.items[a->index].arity;
    const int arity_b = b->file->native.predicates.items[b->index].arity;
    return (arity_a > arity_b) - (arity_a < arity_b);
}

Str prolog_lsp_documentation(const PrologLspDocument *doc, StrView text, PrologModuleLoader load_module) {
    PrologDocQuery query;
    if (!prolog_lsp_parse_doc_query(text, &query)) return (Str){0};
    const StrView name = str_view(&query.name);
    if (query.arity < 0 && !query.qualifier.len) {
        const PrologFile *module = find_module(doc, name);
        if (module) {
            Str result = module_documentation(module, name);
            str_free(&query.name);
            return result;
        }
    }
    PrologResolved resolved = {0};
    if (query.arity >= 0) {
        resolved = prolog_lsp_resolve(doc, name, query.arity, query.qualifier, load_module);
        if (!resolved.refs.len && !resolved.builtins.len && !query.qualifier.len)
            find_private(&resolved, doc, name, query.arity);
    } else {
        find_by_name(&resolved, doc, name, query.qualifier);
    }

    Str result;
    if (query.arity < 0 && !resolved.refs.len && !resolved.builtins.len) {
        result = prolog_lsp_module_help(doc, name);
    } else {
        sort_stable(resolved.refs.items, resolved.refs.len, sizeof(PrologResolvedRef), compare_arity, NULL);
        result = prolog_lsp_resolved_help(&resolved, 12);
    }
    prolog_lsp_resolved_free(&resolved);
    str_free(&query.name);
    return result;
}

Str prolog_lsp_resolved_help(const PrologResolved *resolved, size_t limit) {
    Str markdown = {0};
    const size_t count = resolved->refs.len < limit ? resolved->refs.len : limit;
    for (size_t i = 0; i < count; ++i) {
        const PrologResolvedRef ref = resolved->refs.items[i];
        const PrologDeclarations *file = &ref.file->native;
        const PrologPredicateDoc predicate = prolog_lsp_predicate_doc(file, &file->predicates.items[ref.index]);
        append_entry(&markdown, prolog_lsp_predicate_markdown(&predicate));
    }
    const size_t remaining = limit - count;
    for (size_t i = 0; i < resolved->builtins.len && i < remaining; ++i)
        append_entry(&markdown, prolog_lsp_builtin_markdown(resolved->builtins.items[i]));
    return markdown;
}
