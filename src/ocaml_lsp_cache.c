#include "ocaml_lsp_cache.h"

#include <stdlib.h>

#include "base/fs.h"
#include "base/mem.h"
#include "base/map.h"
#include "ocaml_lsp_vocab.h"

typedef struct FileEntry {
    OcamlFileStamp stamp;
    OcamlIndexedModule *module;
} FileEntry;

static StrMap files;
static StrMap builtins;

static OcamlIndexedModule *parse_source(StrView source, bool interface) {
    TSTree *tree = ocaml_lsp_parse_tree(source, interface);
    OcamlIndexedModule *module = ocaml_index_node(ts_tree_root_node(tree), source, interface);
    ts_tree_delete(tree);
    return module;
}

OcamlIndexedModule *ocaml_module_cache_file(StrView path) {
    Str filename = str_from(path);
    OcamlFileStamp stamp;
    if (!ocaml_loadpath_file_stamp(str_cstr(&filename), &stamp)) {
        str_free(&filename);
        return NULL;
    }
    if (!files.core.value_size) strmap_init(&files, sizeof(FileEntry *));
    FileEntry **slot = strmap_get(&files, path);
    FileEntry *entry = slot ? *slot : NULL;
    if (entry && entry->stamp.mtime == stamp.mtime && entry->stamp.size == stamp.size) {
        str_free(&filename);
        return entry->module;
    }
    Str source = STR_INIT;
    if (!fs_read_file(str_cstr(&filename), &source)) {
        str_free(&source);
        str_free(&filename);
        return NULL;
    }
    OcamlIndexedModule *module =
        parse_source(sv_make(str_cstr(&source), source.len), ocaml_loadpath_is_interface(path));
    Str name = ocaml_loadpath_module_name(path);
    ocaml_index_set_file(module, str_view(&filename), str_view(&name));
    str_free(&name);
    str_free(&filename);
    str_free(&source);
    if (!entry) {
        entry = xmalloc(sizeof *entry);
        slot = strmap_put(&files, path, NULL);
        *slot = entry;
    } else {
        ocaml_index_free(entry->module);
    }
    *entry = (FileEntry){stamp, module};
    return entry->module;
}

OcamlIndexedModule *ocaml_module_cache_builtin(StrView name) {
    if (sv_starts_with(name, SV_LIT("Stdlib__"))) name = sv_tail(name, 8);
    if (!builtins.core.value_size) strmap_init(&builtins, sizeof(OcamlIndexedModule *));
    bool added;
    OcamlIndexedModule **slot = strmap_put(&builtins, name, &added);
    if (added) {
        const char *source = ocaml_lsp_fallback_module(name);
        if (source) {
            OcamlIndexedModule *module = parse_source(sv_from_cstr(source), true);
            ocaml_index_set_file(module, (StrView){0}, name);
            *slot = module;
        }
    }
    return *slot;
}

OcamlIndexedModule *ocaml_module_cache_stdlib(void) {
    Str dir = ocaml_loadpath_stdlib();
    OcamlIndexedModule *stdlib = NULL;
    if (dir.len) {
        Str path = path_join(str_view(&dir), SV_LIT("stdlib.mli"));
        stdlib = ocaml_module_cache_file(str_view(&path));
        str_free(&path);
    }
    str_free(&dir);
    return stdlib ? stdlib : ocaml_module_cache_builtin(SV_LIT("Stdlib"));
}

OcamlIndexedModule *ocaml_module_cache_load(StrView name, const OcamlSearchEnv *env) {
    if (sv_eq_cstr(name, "Stdlib")) return ocaml_module_cache_stdlib();
    OcamlModuleFiles candidates = ocaml_loadpath_find(name, env);
    const StrView path = str_view(candidates.mli.len ? &candidates.mli : &candidates.ml);
    OcamlIndexedModule *module = path.len ? ocaml_module_cache_file(path) : NULL;
    str_free(&candidates.mli);
    str_free(&candidates.ml);
    if (module) return module;
    Str stdlib = ocaml_loadpath_stdlib();
    const bool fallback = stdlib.len == 0;
    str_free(&stdlib);
    return fallback ? ocaml_module_cache_builtin(name) : NULL;
}

static void add_name(StrMap *seen, StrList *names, StrView name) {
    bool added;
    strmap_put(seen, name, &added);
    if (added) strlist_push(names, name);
}

StrList ocaml_module_cache_names(const OcamlSearchEnv *env) {
    StrList workspace = ocaml_loadpath_modules(env), names = STRLIST_INIT;
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < workspace.len; ++i) add_name(&seen, &names, str_view(&workspace.items[i]));
    strlist_free(&workspace);
    const OcamlIndexedModule *stdlib = ocaml_module_cache_stdlib();
    if (stdlib) {
        const OcamlIndexedModule *index = stdlib;
        for (size_t i = 0; i < index->items.len; ++i) {
            const OcamlIndexedItem *item = &index->items.items[i];
            if (item->kind == OCAML_INDEX_MODULE) add_name(&seen, &names, str_view(&item->name));
        }
    }
    add_name(&seen, &names, SV_LIT("Stdlib"));
    strmap_free(&seen);
    strlist_sort(&names);
    return names;
}

void ocaml_module_cache_reset(void) {
    ocaml_loadpath_reset();
    for (size_t i = 0; i < strmap_len(&files); ++i) {
        FileEntry *entry = *(FileEntry **)strmap_value_at(&files, i);
        ocaml_index_free(entry->module);
        free(entry);
    }
    strmap_free(&files);
    // Builtin modules are immutable and survive workspace resets.
}
