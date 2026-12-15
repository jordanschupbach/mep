#include "prolog_lsp_builtin_index.h"

#include "base/array.h"
#include "base/map.h"
#include "base/thread.h"
#include "prolog_lsp_text.h"

typedef ARRAY(const PrologBuiltin *) Builtins;

static Once initialized = ONCE_INIT;
static StrMap by_key, by_name, by_module;
static size_t *module_order;

int prolog_lsp_builtin_arity(const PrologBuiltin *builtin) {
    return builtin->arity + (builtin->dcg ? 2 : 0);
}

static void index_builtins(void) {
    strmap_init(&by_key, sizeof(Builtins));
    strmap_init(&by_name, sizeof(Builtins));
    strmap_init(&by_module, sizeof(Builtins));
    for (size_t i = 0; i < kPrologBuiltinCount; ++i) {
        const PrologBuiltin *entry = &kPrologBuiltins[i];
        Str key = str_printf("%s/%d", entry->name, prolog_lsp_builtin_arity(entry));
        Builtins *predicates = strmap_put(&by_key, str_view(&key), NULL);
        array_push(predicates, entry);
        str_free(&key);
        predicates = strmap_put(&by_name, sv_from_cstr(entry->name), NULL);
        array_push(predicates, entry);
        predicates = strmap_put(&by_module, sv_from_cstr(entry->module), NULL);
        array_push(predicates, entry);
    }
    module_order = strmap_sorted_order(&by_module);
}

static PrologBuiltinList lookup(const StrMap *index, StrView key) {
    once_run(&initialized, index_builtins);
    const Builtins *entries = strmap_get(index, key);
    return entries ? (PrologBuiltinList){entries->items, entries->len} : (PrologBuiltinList){0};
}

PrologBuiltinList prolog_lsp_builtins_by_key(StrView key) { return lookup(&by_key, key); }
PrologBuiltinList prolog_lsp_builtins_by_name(StrView name) { return lookup(&by_name, name); }
PrologBuiltinList prolog_lsp_builtins_by_module(StrView module) { return lookup(&by_module, module); }

size_t prolog_lsp_builtin_module_count(void) {
    once_run(&initialized, index_builtins);
    return strmap_len(&by_module);
}

StrView prolog_lsp_builtin_module_at(size_t index) {
    if (index >= prolog_lsp_builtin_module_count()) return SV_LIT("");
    return strmap_key_at(&by_module, module_order[index]);
}

static bool library_matches(StrView library, StrView module) {
    if (sv_eq(library, module)) return true;
    if (library.len == module.len) {
        size_t i = 0;
        while (i < library.len && (library.ptr[i] == '/' ? '_' : library.ptr[i]) == module.ptr[i]) ++i;
        if (i == library.len) return true;
    }
    const size_t slash = sv_rfind_char(library, '/');
    if (slash != SV_NPOS && sv_eq(sv_tail(library, slash + 1), module)) return true;
    static const struct { const char *library, *module; } aliases[] = {
        {"readutil", "read_util"}, {"option", "swi_option"}, {"main", "prolog_main"},
        {"debug", "prolog_debug"}, {"filesex", "files_ex"}, {"statistics", "prolog_statistics"},
        {"listing", "prolog_listing"}, {"pprint", "prolog_pretty_print"},
    };
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i) {
        if (sv_eq_cstr(library, aliases[i].library) && sv_eq_cstr(module, aliases[i].module)) return true;
    }
    return false;
}

StrView prolog_lsp_builtin_library_module(StrView library) {
    const size_t count = prolog_lsp_builtin_module_count();
    for (size_t i = 0; i < count; ++i) {
        const StrView module = strmap_key_at(&by_module, module_order[i]);
        if (!sv_eq_cstr(module, "system") && library_matches(library, module)) return module;
    }
    return SV_LIT("");
}

Str prolog_lsp_builtin_markdown(const PrologBuiltin *builtin) {
    Str indicator = prolog_lsp_indicator(sv_from_cstr(builtin->name), prolog_lsp_builtin_arity(builtin), builtin->dcg);
    Str markdown = str_from_cstr("```prolog\n");
    str_append_cstr(&markdown, *builtin->head ? builtin->head : str_cstr(&indicator));
    str_append_cstr(&markdown, "\n```");
    if (*builtin->summary) {
        str_append_cstr(&markdown, "\n\n");
        str_append_cstr(&markdown, builtin->summary);
    }
    str_append_cstr(&markdown, "\n\n*");
    str_append(&markdown, str_view(&indicator));
    if (sv_eq_cstr(sv_from_cstr(builtin->module), "system")) {
        str_append_cstr(&markdown, ", SWI-Prolog built-in*");
    } else {
        str_appendf(&markdown, ", SWI-Prolog library(%s)*", builtin->module);
    }
    str_free(&indicator);
    return markdown;
}
