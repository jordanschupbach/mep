#include "dart_lsp_internal.h"
#include "base/fs.h"
#include "json.h"
#ifndef _WIN32
#include <unistd.h>
#endif
Str dart_exe(void) {
#ifndef _WIN32
    const char *env = getenv("MEP_DART");
    if (env && *env && !access(env, X_OK)) return str_from_cstr(env);
    const char *path = getenv("PATH");
    StrView dirs = sv_from_cstr(path ? path : ""), dir;
    while (sv_split_next(&dirs, ':', &dir)) {
        if (!dir.len) continue;
        Str exe = path_join(dir, SV_LIT("dart"));
        if (!access(str_cstr(&exe), X_OK)) return exe;
        str_free(&exe);
    }
#endif
    return (Str){0};
}
static Str check_sdk(Str lib) {
    Str core = path_join(str_view(&lib), SV_LIT("core/core.dart"));
    if (!fs_exists(str_cstr(&core))) str_free(&lib);
    str_free(&core);
    return lib;
}
Str dart_sdk(void) {
    const char *env = getenv("MEP_DART_SDK");
    if (env) {
        Str lib = check_sdk(path_join(sv_from_cstr(env), SV_LIT("lib")));
        if (lib.len) return lib;
    }
    Str exe = dart_exe(), real = {0}, lib = {0};
    if (exe.len && fs_realpath(str_cstr(&exe), &real)) {
        StrView bin = path_dirname(str_view(&real));
        lib = check_sdk(path_join(path_dirname(bin), SV_LIT("lib")));
        if (!lib.len) lib = check_sdk(path_join(bin, SV_LIT("cache/dart-sdk/lib")));
    }
    str_free(&real);
    str_free(&exe);
    return lib;
}
static StrView field(const JsonValue *v, const char *key, const char *fallback) {
    const JsonValue *item = json_object_get(v, sv_from_cstr(key));
    return item && item->type == JSON_STRING ? str_view(&item->string) : sv_from_cstr(fallback);
}
static void put_package(StrMap *m, StrView name, Str path) {
    Str *slot = strmap_put(m, name, NULL);
    str_free(slot);
    path_lexically_normal(&path);
    *slot = path;
}
static void package_config(StrMap *m, StrView dir, StrView text) {
    JsonValue json = {0};
    if (!json_parse(text, &json)) return;
    const JsonValue *pkgs = json_object_get(&json, SV_LIT("packages"));
    if (pkgs && pkgs->type == JSON_ARRAY)
        for (size_t i = 0; i < pkgs->len; i++) {
            const JsonValue *p = &pkgs->items[i];
            StrView root = field(p, "rootUri", "");
            Str base = sv_starts_with(root, SV_LIT("file://")) ? str_from(sv_tail(root, 7)) : path_join(dir, root);
            put_package(m, field(p, "name", ""), path_join(str_view(&base), field(p, "packageUri", "lib/")));
            str_free(&base);
        }
    json_free(&json);
}
// Without pub get, use the package itself and local path dependencies.
static void pubspec(StrMap *m, StrView dir, StrView text) {
    bool deps = false;
    StrView line, dep = {0};
    while (sv_split_next(&text, '\n', &line)) {
        StrView t = sv_trim(line);
        if (!t.len) continue;
        size_t indent = 0;
        while (indent < line.len && line.ptr[indent] == ' ')
            indent++;
        if (sv_starts_with(line, SV_LIT("name:")))
            put_package(m, sv_trim(sv_tail(line, 5)), path_join(dir, SV_LIT("lib")));
        if (!indent)
            deps = sv_starts_with(t, SV_LIT("dependencies:")) || sv_starts_with(t, SV_LIT("dev_dependencies:"));
        if (!deps) continue;
        if (indent == 2 && t.ptr[t.len - 1] == ':') dep = sv_sub(t, 0, t.len - 1);
        if (indent > 2 && sv_starts_with(t, SV_LIT("path:")) && dep.len) {
            StrView path = sv_trim(sv_tail(t, 5));
            if (path.len >= 2 && (path.ptr[0] == '\'' || path.ptr[0] == '"')) path = sv_sub(path, 1, path.len - 2);
            Str root = path_join(dir, path);
            put_package(m, dep, path_join(str_view(&root), SV_LIT("lib")));
            str_free(&root);
        }
    }
}
static StrMap *packages(IndexedWorkspace *w, StrView dir) {
    bool added;
    StrMap *m = strmap_put(&w->packages, dir, &added);
    if (!added) return m;
    strmap_init(m, sizeof(Str));
    for (int up = 0; up < 40 && dir.len; up++) {
        Str cfg = path_join(dir, SV_LIT(".dart_tool/package_config.json")), text = {0};
        bool found = fs_exists(str_cstr(&cfg));
        if (found && fs_read_file(str_cstr(&cfg), &text))
            package_config(m, path_dirname(str_view(&cfg)), str_view(&text));
        str_free(&cfg);
        if (!found) {
            Str spec = path_join(dir, SV_LIT("pubspec.yaml"));
            found = fs_exists(str_cstr(&spec));
            if (found && fs_read_file(str_cstr(&spec), &text)) pubspec(m, dir, str_view(&text));
            str_free(&spec);
        }
        str_free(&text);
        StrView parent = path_dirname(dir);
        if (found || sv_eq(dir, parent)) break;
        dir = parent;
    }
    return m;
}
void dart_packages_free(IndexedWorkspace *w) {
    for (size_t i = 0; i < strmap_len(&w->packages); i++) {
        StrMap *m = strmap_value_at(&w->packages, i);
        for (size_t j = 0; j < strmap_len(m); j++)
            str_free(strmap_value_at(m, j));
        strmap_free(m);
    }
    strmap_free(&w->packages);
}
Str dart_resolve_uri(IndexedWorkspace *w, StrView uri, StrView dir) {
    Str file = {0};
    if (sv_starts_with(uri, SV_LIT("dart:"))) {
        if (!w->sdk.len) return file;
        StrView name = sv_tail(uri, 5);
        Str root = path_join(str_view(&w->sdk), name);
        file = path_join(str_view(&root), name);
        str_append_cstr(&file, ".dart");
        str_free(&root);
    } else if (sv_starts_with(uri, SV_LIT("package:"))) {
        StrView rest = sv_tail(uri, 8);
        size_t slash = sv_find_char(rest, '/', 0);
        if (slash == SV_NPOS || !dir.len) return file;
        Str *base = strmap_get(packages(w, dir), sv_sub(rest, 0, slash));
        if (!base) return file;
        file = path_join(str_view(base), sv_tail(rest, slash + 1));
    } else {
        if (sv_find_char(uri, ':', 0) != SV_NPOS || !dir.len) return file;
        file = path_join(dir, uri);
    }
    path_lexically_normal(&file);
    if (!fs_exists(str_cstr(&file))) str_free(&file);
    return file;
}
