#include "gap_lsp_workspace.h"

#include "base/fs.h"
#include "base/mem.h"
#include "gap_lsp_names.h"

typedef struct RootScan {
    StrMap files;
    bool kernel;
} RootScan;

struct GapWorkspace { StrMap roots; };

struct GapPackageContext {
    StrMap names;
    bool opaque;
};

GapWorkspace *gap_workspace_new(void) {
    GapWorkspace *workspace = xcalloc(1, sizeof(*workspace));
    strmap_init(&workspace->roots, sizeof(RootScan));
    return workspace;
}

void gap_workspace_free(GapWorkspace *workspace) {
    for (size_t i = 0; i < strmap_len(&workspace->roots); i++) {
        RootScan *scan = strmap_value_at(&workspace->roots, i);
        for (size_t j = 0; j < strmap_len(&scan->files); j++) strlist_free(strmap_value_at(&scan->files, j));
        strmap_free(&scan->files);
    }
    strmap_free(&workspace->roots);
    free(workspace);
}

static bool gap_extension(StrView path) {
    StrView ext = path_extension(path);
    return sv_eq(ext, SV_LIT("g")) || sv_eq(ext, SV_LIT("gd")) || sv_eq(ext, SV_LIT("gi")) || sv_eq(ext, SV_LIT("gap"));
}

static void scan_file(RootScan *scan, const Str *path) {
    const size_t limit = 4u * 1024u * 1024u;
    Str text = {0};
    if (!fs_read_file_limit(str_cstr(path), &text, limit)) {
        str_free(&text);
        return;
    }
    Str canonical = {0};
    if (!fs_weakly_canonical(str_cstr(path), &canonical)) str_set(&canonical, str_view(path));
    StrList *names = strmap_put(&scan->files, str_view(&canonical), NULL);
    strlist_free(names);
    *names = gap_lsp_top_level_names(str_view(&text));
    if (sv_find(str_view(&text), SV_LIT("LoadKernelExtension"), 0) != SV_NPOS ||
        sv_find(str_view(&text), SV_LIT("LoadDynamicModule"), 0) != SV_NPOS) scan->kernel = true;
    str_free(&canonical);
    str_free(&text);
}

static void scan_directory(RootScan *scan, StrView root, int depth, int max_depth, size_t *count) {
    Str dir = str_from(root);
    StrList entries = {0};
    fs_list_dir_native_order(str_cstr(&dir), &entries, SIZE_MAX);
    for (size_t i = 0; i < entries.len && *count < 3000; i++) {
        Str path = path_join(root, str_view(&entries.items[i]));
        FsKind kind = fs_kind(str_cstr(&path), false);
        if (kind == FS_DIR && depth < max_depth) {
            scan_directory(scan, str_view(&path), depth + 1, max_depth, count);
        } else if (gap_extension(str_view(&path)) && (kind == FS_FILE || (kind == FS_SYMLINK && fs_is_file(str_cstr(&path))))) {
            scan_file(scan, &path);
            ++*count;
        }
        str_free(&path);
    }
    strlist_free(&entries);
    str_free(&dir);
}

static const RootScan *scan_root(GapWorkspace *workspace, StrView root, bool recursive) {
    Str key = str_from(root);
    str_append(&key, recursive ? SV_LIT("/**") : SV_LIT("/*"));
    bool added;
    RootScan *scan = strmap_put(&workspace->roots, str_view(&key), &added);
    str_free(&key);
    if (added) {
        strmap_init(&scan->files, sizeof(StrList));
        size_t count = 0;
        scan_directory(scan, root, 0, recursive ? 4 : 0, &count);
    }
    return scan;
}

static void copy_names(GapPackageContext *context, const RootScan *scan, StrView exclude) {
    for (size_t i = 0; i < strmap_len(&scan->files); i++) {
        if (exclude.len && sv_eq(exclude, strmap_key_at(&scan->files, i))) continue;
        const StrList *names = strmap_value_at(&scan->files, i);
        for (size_t j = 0; j < names->len; j++) strmap_put(&context->names, str_view(&names->items[j]), NULL);
    }
}

static bool has_package_info(StrView root) {
    Str path = path_join(root, SV_LIT("PackageInfo.g"));
    bool found = fs_exists(str_cstr(&path));
    str_free(&path);
    return found;
}

static StrList dependencies(StrView root) {
    Str path = path_join(root, SV_LIT("PackageInfo.g"));
    Str source = {0};
    bool ok = fs_read_file(str_cstr(&path), &source);
    str_free(&path);
    StrList names = {0};
    if (ok) {
        StrView text = str_view(&source);
        const StrView keys[] = {SV_LIT("NeededOtherPackages"), SV_LIT("SuggestedOtherPackages")};
        for (size_t k = 0; k < sizeof keys / sizeof keys[0]; k++) {
            size_t at = sv_find(text, keys[k], 0);
            if (at == SV_NPOS) continue;
            at = sv_find_char(text, '[', at);
            if (at == SV_NPOS) continue;
            int depth = 0;
            bool want = false;
            for (size_t i = at; i < text.len; i++) {
                char c = text.ptr[i];
                if (c == '#') {
                    while (i < text.len && text.ptr[i] != '\n') i++;
                } else if (c == '[') {
                    want = ++depth == 2;
                } else if (c == ']') {
                    if (--depth == 0) break;
                } else if (c == '"') {
                    size_t end = sv_find_char(text, '"', i + 1);
                    if (end == SV_NPOS) break;
                    if (want) strlist_push(&names, sv_sub(text, i + 1, end - i - 1));
                    want = false;
                    i = end;
                }
            }
        }
    }
    str_free(&source);
    return names;
}

static Str find_package(StrView pkgdir, StrView lower_name) {
    Str dir = str_from(pkgdir);
    StrList entries = {0};
    fs_list_dir_native_order(str_cstr(&dir), &entries, SIZE_MAX);
    Str result = {0};
    for (size_t i = 0; i < entries.len; i++) {
        StrView basename = str_view(&entries.items[i]);
        Str lower = str_from(basename);
        str_ascii_lower(&lower);
        bool matches = sv_eq(str_view(&lower), lower_name) ||
                       (lower.len > lower_name.len && lower.ptr[lower_name.len] == '-' &&
                        sv_starts_with(str_view(&lower), lower_name));
        str_free(&lower);
        if (!matches) continue;
        Str path = path_join(pkgdir, basename);
        if (fs_is_dir(str_cstr(&path)) && has_package_info(str_view(&path))) {
            result = path;
            break;
        }
        str_free(&path);
    }
    strlist_free(&entries);
    str_free(&dir);
    return result;
}

static bool has_kernel_sources(GapWorkspace *workspace, StrView root) {
    if (scan_root(workspace, root, true)->kernel) return true;
    Str path = path_join(root, SV_LIT("src"));
    StrList entries = {0};
    fs_list_dir_native_order(str_cstr(&path), &entries, SIZE_MAX);
    bool found = false;
    for (size_t i = 0; i < entries.len && !found; i++) {
        StrView ext = path_extension(str_view(&entries.items[i]));
        found = sv_eq(ext, SV_LIT("c")) || sv_eq(ext, SV_LIT("cc")) || sv_eq(ext, SV_LIT("cpp"));
    }
    strlist_free(&entries);
    str_free(&path);
    return found;
}

typedef struct PackageTodo { Str dir; int level; } PackageTodo;

static void add_dependencies(GapWorkspace *workspace, StrView root, GapPackageContext *context) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    ARRAY(PackageTodo) todo = ARRAY_INIT;
    PackageTodo initial = {str_from(root), 0};
    array_push(&todo, initial);
    StrView pkgdir = path_dirname(root);
    while (todo.len) {
        PackageTodo item = array_pop(&todo);
        if (item.level < 3) {
            StrList deps = dependencies(str_view(&item.dir));
            for (size_t i = 0; i < deps.len; i++) {
                str_ascii_lower(&deps.items[i]);
                StrView name = str_view(&deps.items[i]);
                bool added;
                strmap_put(&seen, name, &added);
                if (!added || sv_eq(name, SV_LIT("gap"))) continue;
                Str found = find_package(pkgdir, name);
                if (!found.len) {
                    str_free(&found);
                    continue;
                }
                copy_names(context, scan_root(workspace, str_view(&found), true), (StrView){0});
                if (has_kernel_sources(workspace, str_view(&found))) context->opaque = true;
                PackageTodo next = {found, item.level + 1};
                array_push(&todo, next);
            }
            strlist_free(&deps);
        }
        str_free(&item.dir);
    }
    array_free(&todo);
    strmap_free(&seen);
}

GapPackageContext *gap_workspace_context(GapWorkspace *workspace, StrView path) {
    if (!path.len || sv_eq(path, SV_LIT("-"))) return NULL;
    Str input = str_from(path), file = {0};
    bool ok = fs_weakly_canonical(str_cstr(&input), &file);
    str_free(&input);
    if (!ok) {
        str_free(&file);
        return NULL;
    }
    StrView root = path_dirname(str_view(&file)), up = root;
    bool package = false;
    for (int i = 0; i < 5 && up.len; i++) {
        if (has_package_info(up)) {
            root = up;
            package = true;
            break;
        }
        StrView parent = path_dirname(up);
        if (sv_eq(parent, up)) break;
        up = parent;
    }
    GapPackageContext *context = xcalloc(1, sizeof(*context));
    strmap_init(&context->names, sizeof(bool));
    copy_names(context, scan_root(workspace, root, package), str_view(&file));
    if (package) {
        context->opaque = has_kernel_sources(workspace, root);
        add_dependencies(workspace, root, context);
    }
    str_free(&file);
    return context;
}

void gap_package_context_free(GapPackageContext *context) {
    if (!context) return;
    strmap_free(&context->names);
    free(context);
}

static bool context_contains(const void *data, StrView name) {
    const GapPackageContext *context = data;
    return strmap_has(&context->names, name);
}

GapDocumentOptions gap_package_options(const GapPackageContext *context) {
    if (!context) return (GapDocumentOptions){0};
    return (GapDocumentOptions){context->opaque, context_contains, context};
}

static int hex_value(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

Str gap_workspace_path_of_uri(StrView uri) {
    Str path = {0};
    if (!sv_starts_with(uri, SV_LIT("file://"))) return path;
    for (size_t i = 7; i < uri.len; i++) {
        if (uri.ptr[i] == '%' && i + 2 < uri.len) {
            int hi = hex_value((unsigned char)uri.ptr[i + 1]);
            int lo = hex_value((unsigned char)uri.ptr[i + 2]);
            if (hi >= 0 && lo >= 0) {
                str_push(&path, (char)(hi * 16 + lo));
                i += 2;
                continue;
            }
        }
        str_push(&path, uri.ptr[i]);
    }
    return path;
}

Str gap_document_normalize_lines(StrView text) {
    Str out = {0};
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\r' && (i + 1 == text.len || text.ptr[i + 1] == '\n')) continue;
        str_push(&out, text.ptr[i]);
    }
    return out;
}
