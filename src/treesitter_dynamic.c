#include "treesitter_dynamic.h"

#if defined(__EMSCRIPTEN__)
const TSLanguage *mep_ts_load_dynamic_language(const char *canonical_name) {
    (void)canonical_name;
    return 0;
}
#else
#include "base/map.h"

#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

typedef const TSLanguage *(*LanguageFn)(void);

static LanguageFn load_file(const char *path, const char *symbol) {
#if defined(_WIN32)
    HMODULE handle = LoadLibraryA(path);
    if (!handle) return NULL;
    FARPROC address = GetProcAddress(handle, symbol);
#else
    void *handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!handle) return NULL;
    void *address = dlsym(handle, symbol);
#endif
    if (address) {
        // Both platform loaders return a callable export for this symbol.
        LanguageFn fn;
        _Static_assert(sizeof(fn) == sizeof(address), "loader address size");
        memcpy(&fn, &address, sizeof(fn));
        return fn;  // Keep the module loaded for the language's lifetime.
    }
#if defined(_WIN32)
    FreeLibrary(handle);
#else
    dlclose(handle);
#endif
    return NULL;
}

static const TSLanguage *search_directory(StrView dir, StrView name, const char *symbol) {
    static const char *const prefixes[] = {"", "lib", "libtree-sitter-", "tree-sitter-"};
#if defined(_WIN32)
    const char *extension = ".dll";
#else
    const char *extension = ".so";
#endif
    Str path = {0};
    LanguageFn fn = NULL;
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(*prefixes) && !fn; ++i) {
        str_set(&path, dir);
        str_append_cstr(&path, "/");
        str_append_cstr(&path, prefixes[i]);
        str_append(&path, name);
        str_append_cstr(&path, extension);
        fn = load_file(str_cstr(&path), symbol);
    }
    str_free(&path);
    return fn ? fn() : NULL;
}

static const TSLanguage *search_paths(StrView name, const char *symbol) {
    const char *entry = getenv("MEP_TS_PARSER_PATH");
    while (entry) {
        const char *end = strchr(entry, ':');
        size_t len = end ? (size_t)(end - entry) : strlen(entry);
        if (len) {
            const TSLanguage *language = search_directory(sv_make(entry, len), name, symbol);
            if (language) return language;
        }
        entry = end ? end + 1 : NULL;
    }

    // Tree-sitter CLI, Neovim, and mep, in lookup order.
    static const struct {
        const char *variable, *home_default, *subdir;
    } paths[] = {
        {"XDG_CACHE_HOME", "/.cache", "/tree-sitter/lib"},
        {"XDG_DATA_HOME", "/.local/share", "/nvim/site/parser"},
        {"XDG_CONFIG_HOME", "/.config", "/mep/parsers"},
    };
    const char *home = getenv("HOME");
    Str path = {0};
    const TSLanguage *language = NULL;
    for (size_t i = 0; i < sizeof(paths) / sizeof(*paths) && !language; ++i) {
        const char *root = getenv(paths[i].variable);
        if (root) {
            str_set(&path, sv_from_cstr(root));
        } else if (home && *home) {
            str_set(&path, sv_from_cstr(home));
            str_append_cstr(&path, paths[i].home_default);
        } else {
            continue;
        }
        str_append_cstr(&path, paths[i].subdir);
        language = search_directory(str_view(&path), name, symbol);
    }
    str_free(&path);
    return language;
}

const TSLanguage *mep_ts_load_dynamic_language(const char *canonical_name) {
    static StrMap cache;
    if (!cache.core.value_size) strmap_init(&cache, sizeof(const TSLanguage *));
    StrView name = sv_from_cstr(canonical_name);
    bool added;
    const TSLanguage **slot = strmap_put(&cache, name, &added);
    if (added) {
        Str symbol = {0};
        str_set(&symbol, SV_LIT("tree_sitter_"));
        str_append(&symbol, name);
        *slot = search_paths(name, str_cstr(&symbol));
        str_free(&symbol);
    }
    return *slot;
}
#endif
