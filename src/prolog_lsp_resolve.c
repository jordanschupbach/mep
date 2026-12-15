#include "prolog_lsp_resolve.h"

#include "base/fs.h"
#include "prolog_lsp_workspace.h"

PrologFiles prolog_lsp_import_files(const PrologLspDocument *doc, const PrologImport *import, StrView library_root) {
    PrologFiles out = ARRAY_INIT;
    if (import->library.len) {
        PrologFiles index = prolog_lsp_index_files(NULL);
        for (size_t i = 0; i < index.len; ++i) {
            const PrologFile *file = index.items[i];
            if (prolog_lsp_library_matches(str_view(&file->path), str_view(&file->native.module),
                                           str_view(&import->library))) array_push(&out, file);
        }
        prolog_lsp_index_files_free(&index);
        if (!out.len && library_root.len) {
            Str path = path_join(library_root, str_view(&import->library));
            str_append_cstr(&path, ".pl");
            if (fs_is_file(str_cstr(&path))) {
                const PrologFile *file = prolog_lsp_library_file(str_view(&path));
                if (file) array_push(&out, file);
            }
            str_free(&path);
        }
    } else if (import->path.len && doc) {
        StrList candidates = prolog_lsp_import_candidates(str_view(&doc->decls->path), str_view(&import->path));
        for (size_t i = 0; i < candidates.len; ++i) {
            const Str *candidate = &candidates.items[i];
            const StrView path = str_view(candidate);
            const PrologFile *file = prolog_lsp_index_find(path);
            if (!file && fs_is_file(str_cstr(candidate))) {
                prolog_lsp_index_file(path);
                file = prolog_lsp_index_find(path);
                if (!file) break;
            }
            if (file) {
                array_push(&out, file);
                break;
            }
        }
        strlist_free(&candidates);
    }
    return out;
}

bool prolog_lsp_import_brings(const PrologImport *import, StrView key) {
    if (!import->selective) return true;
    for (size_t i = 0; i < import->only.len; ++i) {
        if (sv_eq(str_view(&import->only.items[i]), key)) return true;
    }
    return false;
}

static void add_predicate(PrologResolved *target, const PrologFile *file, StrView key, bool exported_only) {
    const int index = prolog_predicate_index_find(&file->native.lookup, key);
    if (index < 0) return;
    if (exported_only && file->native.module.len && !strmap_has(&file->native.lookup.exports, key)) return;
    for (size_t i = 0; i < target->refs.len; ++i) {
        const PrologResolvedRef ref = target->refs.items[i];
        if (ref.file == file && ref.index == index) return;
    }
    array_push(&target->refs, ((PrologResolvedRef){file, index}));
}

static void resolve_qualified(PrologResolved *out, const PrologLspDocument *doc, StrView name, int arity,
                               StrView key, StrView qualifier, PrologModuleLoader load_module) {
    PrologFiles files = prolog_lsp_index_files(doc ? doc->decls : NULL);
    for (size_t i = 0; i < files.len; ++i) {
        const PrologFile *f = files.items[i];
        if (sv_eq(str_view(&f->native.module), qualifier)) add_predicate(out, f, key, false);
    }
    for (size_t i = 0; i < files.len; ++i) {
        const PrologFile *f = files.items[i];
        for (size_t j = 0; j < f->native.predicates.len; ++j) {
            const PrologPredicate *p = &f->native.predicates.items[j];
            if (p->arity == arity && sv_eq(str_view(&p->qualifier), qualifier) && sv_eq(str_view(&p->name), name))
                array_push(&out->refs, ((PrologResolvedRef){f, (int)j}));
        }
    }
    prolog_lsp_index_files_free(&files);
    if (!out->refs.len && load_module) {
        const PrologFile *file = load_module(qualifier);
        if (file) add_predicate(out, file, key, false);
    }
    const bool all = sv_eq_cstr(qualifier, "system") || sv_eq_cstr(qualifier, "user");
    const PrologBuiltinList builtins = prolog_lsp_builtins_by_key(key);
    for (size_t i = 0; i < builtins.len; ++i) {
        const PrologBuiltin *entry = builtins.items[i];
        if (all || sv_eq_cstr(qualifier, entry->module)) array_push(&out->builtins, entry);
    }
}

static void resolve_unqualified(PrologResolved *out, const PrologLspDocument *doc, StrView key) {
    if (doc) {
        add_predicate(out, doc->decls, key, false);
        if (out->refs.len) return;
        const PrologDeclarations *file = &doc->decls->native;
        for (size_t i = 0; i < file->imports.len; ++i) {
            const PrologImport *import = &file->imports.items[i];
            if (!prolog_lsp_import_brings(import, key)) continue;
            const StrView kind = str_view(&import->kind);
            const bool exports = sv_eq_cstr(kind, "use_module") || sv_eq_cstr(kind, "autoload") ||
                                 sv_eq_cstr(kind, "reexport");
            PrologFiles files = prolog_lsp_import_files(doc, import, SV_LIT(""));
            for (size_t j = 0; j < files.len; ++j) add_predicate(out, files.items[j], key, exports);
            prolog_lsp_index_files_free(&files);
        }
        if (out->refs.len) return;
    }
    const PrologBuiltinList builtins = prolog_lsp_builtins_by_key(key);
    for (size_t i = 0; i < builtins.len; ++i) array_push(&out->builtins, builtins.items[i]);
    if (out->builtins.len) return;
    PrologFiles files = prolog_lsp_index_files(doc ? doc->decls : NULL);
    for (size_t i = 0; i < files.len && out->refs.len < 8; ++i) {
        if (!doc || files.items[i] != doc->decls) add_predicate(out, files.items[i], key, true);
    }
    prolog_lsp_index_files_free(&files);
}

PrologResolved prolog_lsp_resolve(const PrologLspDocument *doc, StrView name, int arity, StrView qualifier,
                                 PrologModuleLoader load_module) {
    PrologResolved out = {0};
    Str key = str_from(name);
    str_appendf(&key, "/%d", arity);
    if (qualifier.len) resolve_qualified(&out, doc, name, arity, str_view(&key), qualifier, load_module);
    else resolve_unqualified(&out, doc, str_view(&key));
    str_free(&key);
    return out;
}

void prolog_lsp_resolved_free(PrologResolved *resolved) {
    array_free(&resolved->refs);
    array_free(&resolved->builtins);
}
