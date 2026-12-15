// Dependency and precedence rules for Common Lisp project libraries.
#include "lisp_lsp_library_select.h"

#include "base/fs.h"
#include "base/map.h"
#include "lisp_lsp_library_scan.h"

enum { MAX_INDEXED_FILES = 64 };

typedef struct Candidate {
    LispAsdSystem system;
    Str asd;
} Candidate;

typedef struct Selection {
    const LispLibSelectionOps *ops;
    ARRAY(Candidate) candidates;
    LispLibSelectedFiles files;
    StrMap seen_files;
    StrMap known_packages;
    StrMap loaded_names;
    StrMap loaded_keys;
} Selection;

static bool ignored_package(StrView name) {
    static const char *const ignored[] = {
        "COMMON-LISP", "CL", "KEYWORD", "COMMON-LISP-USER", "CL-USER", "ASDF", "UIOP", "QL", "QUICKLISP", "CCL",
        "EXT", "SI", "SYS", "SYSTEM", "EXCL", "LW", "MOP", "CLOSER-MOP", "C2MOP", "ASDF/USER", "UIOP/PACKAGE",
    };
    if (sv_starts_with(name, SV_LIT("SB-"))) return true;
    for (size_t i = 0; i < sizeof ignored / sizeof ignored[0]; ++i)
        if (sv_eq_cstr(name, ignored[i])) return true;
    return false;
}

static void add_file(Selection *selection, StrView path, StrView system) {
    if (selection->files.len >= MAX_INDEXED_FILES) return;
    bool added;
    strmap_put(&selection->seen_files, path, &added);
    if (!added) return;
    LispLibSelectedFile file = selection->ops->file(path, system);
    if (file.value) {
        for (size_t i = 0; i < file.packages.len; ++i)
            strmap_put(&selection->known_packages, str_view(&file.packages.items[i]), NULL);
        array_push(&selection->files, file.value);
    }
    strlist_free(&file.packages);
}

static void add_system(Selection *selection, const Candidate *candidate) {
    const LispAsdSystem *system = &candidate->system;
    bool added;
    strmap_put(&selection->loaded_names, str_view(&system->name), &added);
    if (!added) return;

    Str key = str_from(str_view(&system->name));
    str_push(&key, '|');
    str_append(&key, str_view(&candidate->asd));
    strmap_put(&selection->loaded_keys, str_view(&key), NULL);
    str_free(&key);

    for (size_t d = 0; d < system->depends_on.len; ++d) {
        StrView dependency = str_view(&system->depends_on.items[d]);
        for (size_t i = 0; i < selection->candidates.len; ++i) {
            const Candidate *other = &selection->candidates.items[i];
            if (sv_eq(str_view(&other->system.name), dependency)) add_system(selection, other);
        }
    }
    for (size_t i = 0; i < system->files.len; ++i)
        add_file(selection, str_view(&system->files.items[i]), str_view(&system->name));
}

static void append_candidates(Selection *selection, StrView asd, const StrMap *requested) {
    LispAsdSystems systems = selection->ops->systems(asd);
    for (size_t i = 0; i < systems.len; ++i) {
        const Candidate entry = {systems.items[i], str_from(asd)};
        array_push(&selection->candidates, entry);
        if (requested && strmap_has(requested, str_view(&entry.system.name)))
            add_system(selection, &selection->candidates.items[selection->candidates.len - 1]);
    }
    array_free(&systems);
}

static void add_lower_name(StrMap *names, StrView name) {
    Str lower = str_from(name);
    str_ascii_lower(&lower);
    strmap_put(names, str_view(&lower), NULL);
    str_free(&lower);
}

static StrMap missing_packages(const Selection *selection, const StrMap *wanted) {
    StrMap result;
    strmap_init(&result, 1);
    for (size_t i = 0; i < strmap_len(wanted); ++i) {
        StrView name = strmap_key_at(wanted, i);
        if (!strmap_has(&selection->known_packages, name)) add_lower_name(&result, name);
    }
    return result;
}

static bool has_missing_packages(const Selection *selection, const StrMap *wanted) {
    for (size_t i = 0; i < strmap_len(wanted); ++i)
        if (!strmap_has(&selection->known_packages, strmap_key_at(wanted, i))) return true;
    return false;
}

static bool system_loaded(const Selection *selection, StrView name) {
    Str prefix = str_from(name);
    str_push(&prefix, '|');
    bool found = false;
    for (size_t i = 0; i < strmap_len(&selection->loaded_keys); ++i) {
        if (sv_starts_with(strmap_key_at(&selection->loaded_keys, i), str_view(&prefix))) {
            found = true;
            break;
        }
    }
    str_free(&prefix);
    return found;
}

static StrMap missing_names(const Selection *selection, const StrMap *wanted, const StrView *systems, size_t count) {
    StrMap result = missing_packages(selection, wanted);
    for (size_t i = 0; i < count; ++i)
        if (!system_loaded(selection, systems[i])) strmap_put(&result, systems[i], NULL);
    return result;
}

static StrList registry_candidates(const Selection *selection, const StrMap *wanted) {
    size_t count = strmap_len(wanted);
    if (!count) return (StrList){0};
    size_t *order = strmap_sorted_order(wanted);
    ARRAY(StrView) names = {0};
    array_reserve(&names, count);
    for (size_t i = 0; i < count; ++i) array_push(&names, strmap_key_at(wanted, order[i]));
    free(order);
    StrList paths = lisp_lib_discover_registry(names.items, names.len, selection->ops->walk);
    array_free(&names);
    return paths;
}

static void append_asd_paths(Selection *selection, StrList asds, const StrMap *wanted) {
    for (size_t i = 0; i < asds.len; ++i) append_candidates(selection, str_view(&asds.items[i]), wanted);
    strlist_free(&asds);
}

LispLibSelectedFiles lisp_lib_select_files(StrView document, const StrView *packages, size_t package_count,
                                          const StrView *systems, size_t system_count,
                                          const LispLibSelectionOps *ops) {
    StrMap wanted;
    strmap_init(&wanted, 1);
    for (size_t i = 0; i < package_count; ++i)
        if (!ignored_package(packages[i])) strmap_put(&wanted, packages[i], NULL);
    if (!strmap_len(&wanted) && !system_count) {
        strmap_free(&wanted);
        return (LispLibSelectedFiles){0};
    }

    Selection selection = {.ops = ops};
    strmap_init(&selection.seen_files, 1);
    strmap_init(&selection.known_packages, 1);
    strmap_init(&selection.loaded_names, 1);
    strmap_init(&selection.loaded_keys, 1);
    append_asd_paths(&selection, lisp_lib_discover_asds(document, ops->walk, ops->normalize), NULL);

    StrList configured = lisp_lib_env_paths("MEP_LISP_LIBRARY");
    for (size_t i = 0; i < configured.len; ++i) {
        StrView path = str_view(&configured.items[i]);
        if (sv_eq_cstr(path_extension(path), "lisp")) {
            Str normalized = ops->normalize(path);
            add_file(&selection, str_view(&normalized), SV_LIT(""));
            str_free(&normalized);
        }
    }
    strlist_free(&configured);

    StrMap names;
    strmap_init(&names, 1);
    for (size_t i = 0; i < system_count; ++i) strmap_put(&names, systems[i], NULL);
    for (size_t i = 0; i < strmap_len(&wanted); ++i) add_lower_name(&names, strmap_key_at(&wanted, i));
    for (size_t i = 0; i < selection.candidates.len; ++i) {
        const Candidate *candidate = &selection.candidates.items[i];
        if (strmap_has(&names, str_view(&candidate->system.name))) add_system(&selection, candidate);
    }
    strmap_free(&names);

    StrMap missing = missing_names(&selection, &wanted, systems, system_count);
    append_asd_paths(&selection, registry_candidates(&selection, &missing), &missing);
    strmap_free(&missing);
    missing = missing_names(&selection, &wanted, systems, system_count);
    if (strmap_len(&missing))
        append_asd_paths(&selection, lisp_lib_discover_build_asds(document, ops->walk), &missing);
    strmap_free(&missing);

    for (size_t i = 0; i < selection.candidates.len; ++i) {
        if (!has_missing_packages(&selection, &wanted)) break;
        add_system(&selection, &selection.candidates.items[i]);
    }

    strmap_free(&wanted);
    strmap_free(&selection.seen_files);
    strmap_free(&selection.known_packages);
    strmap_free(&selection.loaded_names);
    strmap_free(&selection.loaded_keys);
    for (size_t i = 0; i < selection.candidates.len; ++i) {
        Candidate *candidate = &selection.candidates.items[i];
        str_free(&candidate->asd);
        str_free(&candidate->system.name);
        strlist_free(&candidate->system.files);
        strlist_free(&candidate->system.depends_on);
    }
    array_free(&selection.candidates);
    return selection.files;
}

void lisp_lib_selected_files_free(LispLibSelectedFiles *files, const LispLibSelectionOps *ops) {
    for (size_t i = 0; i < files->len; ++i) ops->free_file(files->items[i]);
    array_free(files);
}
