#include "prolog_lsp_completion.h"

#include <ctype.h>

#include "base/fs.h"

enum { COMPLETION_METHOD = 2, COMPLETION_FUNCTION = 3, COMPLETION_VARIABLE = 6, COMPLETION_MODULE = 9 };
enum { COMPLETION_LIMIT = 600 };

typedef struct {
    PrologCompletions out;
    PrologCompletionContext context;
    StrMap seen;
} CompletionQuery;

static bool matches(const CompletionQuery *query, StrView name) {
    return prolog_lsp_completion_matches(name, query->context.prefix);
}

static PrologCompletion *add_item(CompletionQuery *query, Str label, int kind) {
    bool added = false;
    if (query->out.len < COMPLETION_LIMIT) strmap_put(&query->seen, str_view(&label), &added);
    if (!added) {
        str_free(&label);
        return NULL;
    }
    const PrologCompletion item = {
        .label = label, .kind = kind, .replace_start = query->context.start, .replace_end = query->context.end,
    };
    array_push(&query->out, item);
    return &query->out.items[query->out.len - 1];
}

static void add_predicate(CompletionQuery *query, const PrologDeclarations *file, const PrologPredicate *p) {
    const StrView name = str_view(&p->name);
    Str label = prolog_lsp_indicator(name, p->arity, p->dcg);
    PrologCompletion *item = add_item(query, label, p->dcg ? COMPLETION_METHOD : COMPLETION_FUNCTION);
    if (!item) return;
    const PrologPredicateDoc predicate = prolog_lsp_predicate_doc(file, p);
    item->insert_text = prolog_lsp_quote_atom(name);
    item->detail = prolog_lsp_predicate_signature(&predicate);
    item->documentation = prolog_lsp_predicate_markdown(&predicate);
}

static void add_builtin(CompletionQuery *query, const PrologBuiltin *builtin) {
    const StrView name = sv_from_cstr(builtin->name);
    if (!matches(query, name)) return;
    Str label = prolog_lsp_indicator(name, prolog_lsp_builtin_arity(builtin), builtin->dcg);
    PrologCompletion *item = add_item(query, label, builtin->dcg ? COMPLETION_METHOD : COMPLETION_FUNCTION);
    if (!item) return;
    item->insert_text = prolog_lsp_quote_atom(name);
    item->detail = *builtin->head ? str_from_cstr(builtin->head) : str_from(str_view(&item->label));
    item->documentation = prolog_lsp_builtin_markdown(builtin);
}

static StrView file_stem(StrView path) {
    const StrView base = path_basename(path);
    const size_t dot = sv_rfind_char(base, '.');
    return dot && dot != SV_NPOS && !sv_eq_cstr(base, "..") ? sv_sub(base, 0, dot) : base;
}

static bool complete_libraries(CompletionQuery *query, PrologLibraryNames library_names) {
    StrList modules = {0};
    PrologFiles files = prolog_lsp_index_files(NULL);
    for (size_t i = 0; i < files.len; ++i) {
        const PrologFile *file = files.items[i];
        if (file->native.module.len) strlist_push(&modules, file_stem(str_view(&file->path)));
    }
    prolog_lsp_index_files_free(&files);
    if (library_names) library_names(&modules);
    const size_t count = prolog_lsp_builtin_module_count();
    for (size_t i = 0; i < count; ++i) {
        const StrView name = prolog_lsp_builtin_module_at(i);
        if (!sv_eq_cstr(name, "system")) strlist_push(&modules, name);
    }
    strlist_sort(&modules);
    for (size_t i = 0; i < modules.len; ++i) {
        const StrView name = str_view(&modules.items[i]);
        if (!matches(query, name)) continue;
        PrologCompletion *item = add_item(query, str_from(name), COMPLETION_MODULE);
        if (!item) continue;
        item->insert_text = str_from(name);
        item->detail = str_printf("library(%s)", str_cstr(&modules.items[i]));
    }
    strlist_free(&modules);
    return query->context.library_path.len || query->out.len;
}

static void complete_exports(CompletionQuery *query, const PrologFile *file) {
    const PrologDeclarations *decls = &file->native;
    for (size_t i = 0; i < decls->exports.len; ++i) {
        const int index = prolog_predicate_index_find(&decls->lookup, str_view(&decls->exports.items[i]));
        if (index < 0) continue;
        const PrologPredicate *p = &decls->predicates.items[index];
        if (matches(query, str_view(&p->name))) add_predicate(query, decls, p);
    }
}

static bool complete_module(CompletionQuery *query, const PrologLspDocument *doc, PrologModuleLoader load_module) {
    const StrView name = query->context.qualifier;
    bool any = false;
    PrologFiles files = prolog_lsp_index_files(doc->decls);
    for (size_t i = 0; i < files.len; ++i) {
        const PrologFile *file = files.items[i];
        if (!sv_eq(str_view(&file->native.module), name)) continue;
        any = true;
        complete_exports(query, file);
    }
    prolog_lsp_index_files_free(&files);
    if (!any && load_module) {
        const PrologFile *file = load_module(name);
        if (file) {
            any = true;
            complete_exports(query, file);
        }
    }
    const PrologBuiltinList builtins = prolog_lsp_builtins_by_module(name);
    for (size_t i = 0; i < builtins.len; ++i) add_builtin(query, builtins.items[i]);
    return any || builtins.len;
}

static void complete_variables(CompletionQuery *query, const PrologSource *source, int line) {
    StrList names = prolog_lsp_completion_variables(source, line, &query->context);
    for (size_t i = 0; i < names.len; ++i) {
        const StrView name = str_view(&names.items[i]);
        PrologCompletion *item = add_item(query, str_from(name), COMPLETION_VARIABLE);
        if (!item) continue;
        item->insert_text = str_from(name);
        item->detail = str_from_cstr("variable");
    }
    strlist_free(&names);
}

static void complete_file(CompletionQuery *query, const PrologDeclarations *file, const PrologImport *import) {
    for (size_t i = 0; i < file->predicates.len && query->out.len < COMPLETION_LIMIT; ++i) {
        const PrologPredicate *p = &file->predicates.items[i];
        const StrView name = str_view(&p->name);
        if (p->qualifier.len || !matches(query, name)) continue;
        if (import) {
            if (file->module.len && !p->exported) continue;
            if (import->selective) {
                Str key = str_from(name);
                str_appendf(&key, "/%d", p->arity);
                const bool included = prolog_lsp_import_brings(import, str_view(&key));
                str_free(&key);
                if (!included) continue;
            }
        }
        add_predicate(query, file, p);
    }
}

static void complete_predicates(CompletionQuery *query, const PrologLspDocument *doc) {
    const PrologDeclarations *local = &doc->decls->native;
    complete_file(query, local, NULL);
    for (size_t i = 0; i < local->imports.len && query->out.len < COMPLETION_LIMIT; ++i) {
        const PrologImport *import = &local->imports.items[i];
        PrologFiles files = prolog_lsp_import_files(doc, import, SV_LIT(""));
        for (size_t j = 0; j < files.len; ++j) complete_file(query, &files.items[j]->native, import);
        prolog_lsp_index_files_free(&files);
    }
    PrologFiles files = prolog_lsp_index_files(doc->decls);
    for (size_t i = 1; i < files.len && query->out.len < COMPLETION_LIMIT; ++i) {
        if (files.items[i]->native.module.len) complete_exports(query, files.items[i]);
    }
    prolog_lsp_index_files_free(&files);
    for (size_t i = 0; i < kPrologBuiltinCount && query->out.len < COMPLETION_LIMIT; ++i) {
        const PrologBuiltin *entry = &kPrologBuiltins[i];
        if (isalpha((unsigned char)entry->name[0])) add_builtin(query, entry);
    }
}

PrologCompletions prolog_lsp_complete(const PrologLspDocument *doc, int line, int col,
                                      PrologModuleLoader load_module, PrologLibraryNames library_names) {
    CompletionQuery query = {0};
    if (!prolog_lsp_completion_context(&doc->source, line, col, &query.context)) return query.out;
    strmap_init(&query.seen, sizeof(bool));
    const bool library = query.context.library && complete_libraries(&query, library_names);
    const bool module = !library && query.context.qualifier.len && complete_module(&query, doc, load_module);
    if (!library && !module) {
        if (query.context.variable) complete_variables(&query, &doc->source, line);
        else complete_predicates(&query, doc);
    }
    strmap_free(&query.seen);
    return query.out;
}

void prolog_lsp_completions_free(PrologCompletions *items) {
    for (size_t i = 0; i < items->len; ++i) {
        PrologCompletion *item = &items->items[i];
        str_free(&item->label);
        str_free(&item->insert_text);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(items);
}
