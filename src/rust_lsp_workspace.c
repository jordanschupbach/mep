#include "rust_lsp_workspace.h"

#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "rust_lsp_cargo.h"
#include "base/thread.h"

RustWorkspaceBudget rust_workspace_budget(void) {
    return (RustWorkspaceBudget){200000, time_monotonic_ns() + INT64_C(3000000000)};
}

static bool skip_directory(StrView name) {
    static const char* const skip[] = {
        "target", "build", "node_modules", "venv", "_deps", "__pycache__", "CMakeFiles", "result",
    };
    for (size_t i = 0; i < sizeof(skip) / sizeof(*skip); ++i)
        if (sv_eq_cstr(name, skip[i])) return true;
    return false;
}

static void scan_directory(const Str* dir, StrList* files, RustWorkspaceBudget* budget, unsigned depth) {
    if (depth > 16 || files->len > 20000 || budget->entries == 0 ||
        time_monotonic_ns() > budget->deadline_ns) return;
    if (depth != 0) {
        Str cache = path_join(str_view(dir), SV_LIT("CMakeCache.txt"));
        bool generated = fs_exists(cache.ptr);
        str_free(&cache);
        if (generated) return;
    }
    StrList names = STRLIST_INIT;
    fs_list_dir_limit(dir->ptr, &names, budget->entries);
    budget->entries -= names.len;
    for (size_t i = 0; i < names.len; ++i) {
        StrView name = str_view(&names.items[i]);
        if (name.len == 0 || name.ptr[0] == '.') continue;
        Str path = path_join(str_view(dir), name);
        FsKind kind = fs_kind(path.ptr, false);
        bool rust = sv_eq_cstr(path_extension(name), "rs");
        if (kind == FS_SYMLINK) {
            if (rust && fs_is_file(path.ptr)) strlist_push(files, str_view(&path));
        } else if (kind == FS_DIR) {
            if (!skip_directory(name)) scan_directory(&path, files, budget, depth + 1);
        } else if (rust) {
            strlist_push(files, str_view(&path));
        }
        str_free(&path);
    }
    strlist_free(&names);
}

void rust_workspace_scan(StrView root, StrList* files, RustWorkspaceBudget* budget) {
    Str path = str_from(root);
    scan_directory(&path, files, budget, 0);
    str_free(&path);
}

Str rust_workspace_absolute(StrView path) {
    Str result = STR_INIT;
    if (path.len == 0) return result;
#ifdef _WIN32
    Str input = str_from(path);
    if (!fs_windows_full_path(input.ptr, &result)) result = str_from(path);
    str_free(&input);
#else
    if (path_is_absolute(path)) {
        result = str_from(path);
    } else {
        Str cwd = STR_INIT;
        if (!fs_cwd(&cwd)) return str_from(path);
        result = path_join(str_view(&cwd), path);
        str_free(&cwd);
    }
    path_lexically_normal(&result);
    while (result.len > 1 && result.ptr[result.len - 1] == '/') str_truncate(&result, result.len - 1);
#endif
    return result;
}

static StrView parent_path(StrView path) {
    StrView parent, name;
    path_split_parent(path, &parent, &name);
    return parent;
}

Str rust_workspace_find_manifest(StrView directory) {
    Str path = rust_workspace_absolute(directory);
    StrView current = str_view(&path);
    for (unsigned i = 0; i < 64; ++i) {
        Str candidate = path_join(current, SV_LIT("Cargo.toml"));
        if (fs_exists(candidate.ptr)) {
            str_free(&path);
            return candidate;
        }
        str_free(&candidate);
        StrView parent = parent_path(current);
        if (parent.len == 0 || sv_eq(parent, current)) break;
        current = parent;
    }
    str_free(&path);
    return (Str)STR_INIT;
}

static RustCargoManifest read_package(const char* manifest_path) {
    Str text = STR_INIT;
    fs_read_file(manifest_path, &text);
    RustCargoManifest manifest = rust_cargo_read_manifest(str_view(&text));
    str_free(&text);
    return manifest;
}

Str rust_workspace_outer_manifest_dir(StrView directory) {
    Str nearest = rust_workspace_find_manifest(directory);
    if (nearest.len == 0) return nearest;
    StrView nearest_dir = parent_path(str_view(&nearest));
    Str best = str_from(nearest_dir);
    StrView current = parent_path(nearest_dir);
    for (unsigned i = 0; i < 32 && current.len != 0; ++i) {
        Str candidate = path_join(current, SV_LIT("Cargo.toml"));
        if (fs_exists(candidate.ptr)) {
            RustCargoManifest manifest = read_package(candidate.ptr);
            if (rust_cargo_find_table(&manifest, SV_LIT("workspace"))) {
                str_clear(&best);
                str_append(&best, current);
            }
            rust_cargo_free_manifest(&manifest);
        }
        str_free(&candidate);
        StrView parent = parent_path(current);
        if (sv_eq(parent, current)) break;
        current = parent;
    }
    str_free(&nearest);
    return best;
}

static void collect(StrView directory, StrMap* visited, StrList* packages, unsigned depth);

static void collect_if_manifest(StrView directory, StrMap* visited, StrList* packages, unsigned depth) {
    Str manifest = path_join(directory, SV_LIT("Cargo.toml"));
    if (fs_exists(manifest.ptr)) collect(directory, visited, packages, depth);
    str_free(&manifest);
}

static void collect_members(StrView directory, const RustCargoTable* workspace, StrMap* visited,
                            StrList* packages, unsigned depth) {
    StrView value = rust_cargo_value(workspace, SV_LIT("members"));
    size_t cursor = 0;
    StrView member;
    while (rust_cargo_next_string(value, &cursor, &member)) {
        bool glob = member.len != 0 && member.ptr[member.len - 1] == '*';
        if (glob) --member.len;
        Str path = path_join(directory, member);
        if (glob) {
            StrList names = STRLIST_INIT;
            if (path.len != 0) fs_list_dir_native_order(path.ptr, &names, SIZE_MAX);
            for (size_t i = 0; i < names.len; ++i) {
                Str child = path_join(str_view(&path), str_view(&names.items[i]));
                collect_if_manifest(str_view(&child), visited, packages, depth);
                str_free(&child);
            }
            strlist_free(&names);
        } else {
            collect_if_manifest(str_view(&path), visited, packages, depth);
        }
        str_free(&path);
    }
}

static void collect(StrView directory, StrMap* visited, StrList* packages, unsigned depth) {
    if (depth > 8) return;
    Str key = rust_workspace_absolute(directory);
    bool added;
    strmap_put(visited, str_view(&key), &added);
    if (!added) {
        str_free(&key);
        return;
    }
    Str path = path_join(directory, SV_LIT("Cargo.toml"));
    RustCargoManifest manifest = read_package(path.ptr);
    str_free(&path);
    const RustCargoTable* workspace = rust_cargo_find_table(&manifest, SV_LIT("workspace"));
    if (!workspace || rust_cargo_find_table(&manifest, SV_LIT("package")))
        strlist_push(packages, str_view(&key));
    if (workspace) collect_members(directory, workspace, visited, packages, depth + 1);
    for (size_t i = 0; i < manifest.len; ++i) {
        const RustCargoTable* table = &manifest.items[i];
        if (sv_find(str_view(&table->name), SV_LIT("dependencies"), 0) == SV_NPOS) continue;
        for (size_t j = 0; j < table->entries.len; ++j) {
            StrView dependency = rust_cargo_dependency_path(&table->entries.items[j]);
            if (dependency.len == 0) continue;
            Str child = path_join(directory, dependency);
            collect_if_manifest(str_view(&child), visited, packages, depth + 1);
            str_free(&child);
        }
    }
    rust_cargo_free_manifest(&manifest);
    str_free(&key);
}

StrList rust_workspace_collect_packages(StrView manifest_directory) {
    StrMap visited;
    strmap_init(&visited, sizeof(bool));
    StrList result = STRLIST_INIT;
    collect(manifest_directory, &visited, &result, 0);
    strmap_free(&visited);
    strlist_sort(&result);
    return result;
}

struct RustWorkspaceIndex {
    StrMap packages;
    StrMap files;
    unsigned generation;
};

RustWorkspaceIndex* rust_workspace_index_create(void) {
    RustWorkspaceIndex* index = xmalloc(sizeof(*index));
    strmap_init(&index->packages, sizeof(bool));
    strmap_init(&index->files, sizeof(RustIndexedFile));
    index->generation = 1;
    return index;
}

static void clear_files(RustWorkspaceIndex* index) {
    for (size_t i = 0; i < strmap_len(&index->files); ++i)
        rust_index_file_free(strmap_value_at(&index->files, i));
    strmap_clear(&index->files);
}

void rust_workspace_index_free(RustWorkspaceIndex* index) {
    clear_files(index);
    strmap_free(&index->files);
    strmap_free(&index->packages);
    free(index);
}

void rust_workspace_index_changed(RustWorkspaceIndex* index) { ++index->generation; }

unsigned rust_workspace_index_generation(const RustWorkspaceIndex* index) { return index->generation; }

static bool emit_folder(StrView directory, const StrMap* package_set, RustWorkspaceBudget* budget,
                        RustWorkspaceFileSink sink, void* context) {
    StrList files = STRLIST_INIT;
    rust_workspace_scan(directory, &files, budget);
    bool ok = true;
    for (size_t i = 0; i < files.len; ++i) {
        StrView file = str_view(&files.items[i]);
        if (package_set) {
            Str manifest = rust_workspace_find_manifest(parent_path(file));
            Str found = manifest.len ? rust_workspace_absolute(parent_path(str_view(&manifest))) : (Str)STR_INIT;
            bool nested = found.len && !sv_eq(str_view(&found), directory) && strmap_has(package_set, str_view(&found));
            str_free(&found);
            str_free(&manifest);
            if (nested) continue;
        }
        if (!sink(context, file)) {
            ok = false;
            break;
        }
    }
    strlist_free(&files);
    return ok;
}

static bool index_packages(RustWorkspaceIndex* index, StrView workspace, RustWorkspaceBudget* budget,
                           RustWorkspaceFileSink sink, void* context, StrView extra_package,
                           bool* has_extra_package) {
    StrList packages = rust_workspace_collect_packages(workspace);
    StrMap package_set;
    strmap_init(&package_set, sizeof(bool));
    for (size_t i = 0; i < packages.len; ++i)
        strmap_put(&package_set, str_view(&packages.items[i]), NULL);
    bool ok = true;
    for (size_t i = 0; i < packages.len; ++i) {
        StrView package = str_view(&packages.items[i]);
        bool added;
        strmap_put(&index->packages, package, &added);
        if (added && !emit_folder(package, &package_set, budget, sink, context)) {
            ok = false;
            break;
        }
    }
    if (has_extra_package) *has_extra_package = strmap_has(&package_set, extra_package);
    strmap_free(&package_set);
    strlist_free(&packages);
    return ok;
}

bool rust_workspace_index_reset(RustWorkspaceIndex* index, const StrView* roots, size_t count,
                               RustWorkspaceFileSink sink, void* context) {
    clear_files(index);
    strmap_clear(&index->packages);
    StrList all = STRLIST_INIT;
    for (size_t i = 0; i < count; ++i) strlist_push(&all, roots[i]);
    const char* extra = getenv("MEP_RUST_PATH");
    if (extra) strlist_split(&all, sv_from_cstr(extra), ':');

    RustWorkspaceBudget budget = rust_workspace_budget();
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    bool ok = true;
    for (size_t i = 0; i < all.len && ok; ++i) {
        if (all.items[i].len == 0) continue;
        Str root = rust_workspace_absolute(str_view(&all.items[i]));
        StrView path = str_view(&root);
        bool added;
        strmap_put(&seen, path, &added);
        if (added) {
            switch (fs_kind(root.ptr, true)) {
            case FS_FILE:
                ok = sink(context, path);
                break;
            case FS_DIR: {
                Str manifest = path_join(path, SV_LIT("Cargo.toml"));
                bool cargo = fs_exists(manifest.ptr);
                str_free(&manifest);
                ok = cargo ? index_packages(index, path, &budget, sink, context, (StrView){0}, NULL)
                           : emit_folder(path, NULL, &budget, sink, context);
                if (ok) strmap_put(&index->packages, path, NULL);
                break;
            }
            default: break;
            }
        }
        str_free(&root);
    }
    strmap_free(&seen);
    strlist_free(&all);
    if (ok) rust_workspace_index_changed(index);
    return ok;
}

bool rust_workspace_index_ensure(RustWorkspaceIndex* index, StrView file,
                                RustWorkspaceFileSink sink, void* context) {
    Str canonical = rust_workspace_absolute(file);
    StrView path = str_view(&canonical);
    Str workspace = rust_workspace_outer_manifest_dir(parent_path(path));
    bool ok = true;
    if (workspace.len && !strmap_has(&index->packages, str_view(&workspace))) {
        Str nearest = rust_workspace_find_manifest(parent_path(path));
        Str package = rust_workspace_absolute(parent_path(str_view(&nearest)));
        if (!strmap_has(&index->packages, str_view(&package))) {
            RustWorkspaceBudget budget = rust_workspace_budget();
            bool covered;
            ok = index_packages(index, str_view(&workspace), &budget, sink, context, str_view(&package), &covered);
            if (ok) {
                strmap_put(&index->packages, str_view(&workspace), NULL);
                ok = covered || sink(context, path);
                if (ok) rust_workspace_index_changed(index);
            }
        }
        str_free(&package);
        str_free(&nearest);
    }
    str_free(&workspace);
    str_free(&canonical);
    return ok;
}

bool rust_workspace_has_file(const RustWorkspaceIndex* index, StrView path) {
    return strmap_has(&index->files, path);
}

bool rust_workspace_index_file(RustWorkspaceIndex* index, StrView path, StrView crate, StrView module) {
    Str name = str_from(path);
    Str text = STR_INIT;
    if (!fs_read_file(name.ptr ? name.ptr : "", &text)) str_clear(&text);
    RustIndexedFile file;
    bool ok = rust_index_extract_file(str_view(&text), path, crate, module, &file);
    str_free(&text);
    str_free(&name);
    if (!ok) return false;
    RustIndexedFile* slot = strmap_put(&index->files, path, NULL);
    rust_index_file_free(slot);
    *slot = file;
    return true;
}

RustWorkspaceIndexedFiles rust_workspace_indexed_files(const RustWorkspaceIndex* index) {
    RustWorkspaceIndexedFiles result = ARRAY_INIT;
    size_t count = strmap_len(&index->files);
    if (count == 0) return result;
    size_t* order = strmap_sorted_order(&index->files);
    array_reserve(&result, count);
    for (size_t i = 0; i < count; ++i)
        array_push(&result, strmap_value_at(&index->files, order[i]));
    free(order);
    return result;
}
