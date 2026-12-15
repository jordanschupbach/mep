#include "go_pkg_resolve.h"

#include "base/fs.h"

static StrView env(const char *name) {
    return sv_from_cstr(getenv(name));
}

static StrView flag(StrView name) {
    return go_module_flag(env("GOFLAGS"), name);
}

static Str absolute(StrView path) {
    Str cwd = STR_INIT;
    if (path_is_absolute(path)) return str_from(path);
    if (!fs_cwd(&cwd)) return cwd;
    Str result = path_join(str_view(&cwd), path);
    str_free(&cwd);
    return result;
}

static Str find_module_file(StrView dir) {
    StrView override = flag(SV_LIT("modfile"));
    if (override.len) return str_from(override);
    Str path = absolute(dir.len ? dir : SV_LIT("."));
    StrView parent = str_view(&path);
    while (parent.len) {
        Str candidate = path_join(parent, SV_LIT("go.mod"));
        if (fs_is_file(str_cstr(&candidate))) {
            str_free(&path);
            return candidate;
        }
        str_free(&candidate);
        StrView next = path_dirname(parent);
        if (next.len >= parent.len) break;
        parent = next;
    }
    str_free(&path);
    return (Str){0};
}

GoPkgModule go_pkg_find_module(StrView dir) {
    GoPkgModule out = {0};
    Str path = find_module_file(dir);
    if (path.len && fs_read_file(str_cstr(&path), &out.source)) {
        out.module = go_module_parse(str_view(&out.source));
        Str full = absolute(str_view(&path));
        out.root = str_from(path_dirname(str_view(&full)));
        str_free(&full);
    } else {
        str_free(&out.source);
    }
    str_free(&path);
    return out;
}

void go_pkg_module_free(GoPkgModule *module) {
    go_module_free(&module->module);
    str_free(&module->source);
    str_free(&module->root);
}

static Str append(StrView prefix, StrView suffix) {
    Str out = str_from(prefix);
    str_append(&out, suffix);
    return out;
}

static Str goroot(void) {
    StrView root = env("GOROOT");
    Str probe = append(root, SV_LIT("/src"));
    bool found = fs_is_dir(str_cstr(&probe));
    str_free(&probe);
    if (found) return str_from(root);
    StrView path = env("PATH"), dir;
    while (sv_split_next(&path, ':', &dir)) {
        if (!dir.len) continue;
        Str executable = append(dir, SV_LIT("/go")), real = STR_INIT;
        if (fs_is_file(str_cstr(&executable)) && fs_realpath(str_cstr(&executable), &real)) {
            StrView base = path_dirname(path_dirname(str_view(&real)));
            probe = append(base, SV_LIT("/src/fmt"));
            if (fs_is_dir(str_cstr(&probe))) {
                Str result = str_from(base);
                str_free(&probe);
                str_free(&real);
                str_free(&executable);
                return result;
            }
            str_free(&probe);
            probe = append(base, SV_LIT("/share/go/src/fmt"));
            if (fs_is_dir(str_cstr(&probe))) {
                Str result = append(base, SV_LIT("/share/go"));
                str_free(&probe);
                str_free(&real);
                str_free(&executable);
                return result;
            }
            str_free(&probe);
        }
        str_free(&real);
        str_free(&executable);
    }
    return (Str){0};
}

static StrList gopaths(void) {
    StrList out = STRLIST_INIT;
    StrView paths = env("GOPATH"), path;
    while (sv_split_next(&paths, ':', &path)) if (path.len) strlist_push(&out, path);
    StrView home = env("HOME");
    if (!out.len && home.len) {
        Str fallback = append(home, SV_LIT("/go"));
        strlist_push(&out, str_view(&fallback));
        str_free(&fallback);
    }
    return out;
}

static Str module_cache(void) {
    StrView env_path = env("GOMODCACHE");
    if (env_path.len) return str_from(env_path);
    StrList paths = gopaths();
    Str out = paths.len ? append(str_view(&paths.items[0]), SV_LIT("/pkg/mod")) : (Str){0};
    strlist_free(&paths);
    return out;
}

static Str cache_path(StrView path, StrView version, StrView suffix) {
    Str escaped = STR_INIT, out = module_cache();
    go_module_escape_path(path, &escaped);
    str_push(&out, '/');
    str_append(&out, str_view(&escaped));
    str_push(&out, '@');
    str_append(&out, version);
    str_append(&out, suffix);
    str_free(&escaped);
    return out;
}

static bool check_dir(Str *candidate, Str *why, StrView reason) {
    if (fs_is_dir(str_cstr(candidate))) {
        if (why) str_set(why, reason);
        return true;
    }
    str_free(candidate);
    return false;
}

static Str replace_path(StrView root, const GoModuleReplacement *replacement, StrView suffix) {
    StrView path = replacement->new_path;
    if (sv_starts_with(path, SV_LIT("./")) || sv_starts_with(path, SV_LIT("../")) || sv_starts_with(path, SV_LIT("/"))) {
        Str candidate = path_join(root, path), canonical = STR_INIT;
        if (fs_weakly_canonical(str_cstr(&candidate), &canonical)) str_append(&canonical, suffix);
        else str_free(&canonical);
        str_free(&candidate);
        return canonical;
    }
    return replacement->new_version.len ? cache_path(path, replacement->new_version, suffix) : (Str){0};
}

static Str in_module(const GoPkgModule *state, StrView path, Str *why) {
    const GoModule *module = &state->module;
    StrView root = str_view(&state->root), suffix;
    if (go_module_import_suffix(path, module->path, &suffix)) {
        Str candidate = append(root, suffix);
        if (check_dir(&candidate, why, SV_LIT("main module"))) return candidate;
    }
    for (size_t i = 0; i < module->replacements.len; i++) {
        const GoModuleReplacement *replacement = &module->replacements.items[i];
        if (!go_module_import_suffix(path, replacement->old_path, &suffix)) continue;
        Str candidate = replace_path(root, replacement, suffix);
        if (candidate.len && fs_is_dir(str_cstr(&candidate))) {
            if (why) {
                str_set(why, SV_LIT("replace "));
                str_append(why, replacement->old_path);
                str_append_cstr(why, " => ");
                str_append(why, replacement->new_path);
                if (!sv_starts_with(replacement->new_path, SV_LIT("./")) &&
                    !sv_starts_with(replacement->new_path, SV_LIT("../")) &&
                    !sv_starts_with(replacement->new_path, SV_LIT("/")) && replacement->new_version.len) {
                    str_push(why, ' ');
                    str_append(why, replacement->new_version);
                }
            }
            return candidate;
        }
        str_free(&candidate);
    }

    Str vendor = append(root, SV_LIT("/vendor/"));
    str_append(&vendor, path);
    if (sv_eq_cstr(flag(SV_LIT("mod")), "vendor") && fs_is_dir(str_cstr(&vendor))) {
        if (why) str_set(why, SV_LIT("vendor"));
        return vendor;
    }
    const GoModuleRequirement *best = NULL;
    StrView best_suffix = {0};
    for (size_t i = 0; i < module->requirements.len; i++) {
        const GoModuleRequirement *req = &module->requirements.items[i];
        if ((!best || req->path.len > best->path.len) && go_module_import_suffix(path, req->path, &suffix)) {
            best = req;
            best_suffix = suffix;
        }
    }
    if (best) {
        Str candidate = cache_path(best->path, best->version, best_suffix);
        if (check_dir(&candidate, why, SV_LIT("module cache"))) {
            str_free(&vendor);
            return candidate;
        }
    }
    if (check_dir(&vendor, why, SV_LIT("vendor"))) return vendor;
    return (Str){0};
}

Str go_pkg_resolve_import(StrView path, StrView dir, Str *why) {
    if (!path.len) return (Str){0};
    GoPkgModule module = go_pkg_find_module(dir);
    Str found = module.module.ok ? in_module(&module, path, why) : (Str){0};
    go_pkg_module_free(&module);
    if (found.len) return found;

    Str root = goroot();
    if (root.len) {
        Str candidate = append(str_view(&root), SV_LIT("/src/"));
        str_append(&candidate, path);
        if (check_dir(&candidate, why, SV_LIT("GOROOT"))) {
            str_free(&root);
            return candidate;
        }
    }
    str_free(&root);
    StrList paths = gopaths();
    for (size_t i = 0; i < paths.len; i++) {
        Str candidate = append(str_view(&paths.items[i]), SV_LIT("/src/"));
        str_append(&candidate, path);
        if (check_dir(&candidate, why, SV_LIT("GOPATH"))) {
            found = candidate;
            break;
        }
    }
    strlist_free(&paths);
    return found;
}
