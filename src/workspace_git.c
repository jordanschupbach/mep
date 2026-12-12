// See workspace_git.h.

#include "workspace_git.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/str.h"

void workspace_worktrees_free(WorkspaceWorktrees *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].path);
        str_free(&l->items[i].head);
        str_free(&l->items[i].branch);
    }
    array_free(l);
}

bool workspace_valid_name(StrView name) {
    if (name.len == 0) return false;
    if (name.ptr[0] == '.' || name.ptr[0] == '-') return false;
    if (sv_find(name, SV_LIT(".."), 0) != SV_NPOS) return false;
    if (sv_ends_with(name, SV_LIT(".lock"))) return false;
    for (size_t i = 0; i < name.len; i++) {
        const unsigned char uc = (unsigned char)name.ptr[i];
        if (isalnum(uc) || uc == '.' || uc == '_' || uc == '-') continue;
        return false;
    }
    return true;
}

// std::filesystem::path(p).filename() for a '/'-separated path: "" when p
// ends in a separator (or is empty).
static StrView path_filename(StrView p) {
    if (p.len == 0 || p.ptr[p.len - 1] == '/') return sv_make(p.ptr + p.len, 0);
    const size_t s = sv_rfind_char(p, '/');
    return s == SV_NPOS ? p : sv_tail(p, s + 1);
}

// std::filesystem::path(p).parent_path() (libstdc++, POSIX): `p` itself when
// it has no relative part ("/", "//", ""), otherwise the text of `p` up to
// the end of its next-to-last element -- where a root directory followed by
// names is the single-'/' element ("//x" -> "/", "//a/b" -> "//a").
static StrView path_parent(StrView p) {
    size_t root = 0;
    while (root < p.len && p.ptr[root] == '/') root++;
    if (root == p.len) return p;
    size_t end = p.len;
    if (p.ptr[end - 1] != '/') {
        while (end > 0 && p.ptr[end - 1] != '/') end--;  // drop the filename
    }
    while (end > root && p.ptr[end - 1] == '/') end--;  // and the separators before it
    if (end == root) return sv_make(p.ptr, root ? 1 : 0);
    return sv_make(p.ptr, end);
}

// The text libstdc++ keeps for a path's root-directory element, which
// lexically_normal() reproduces verbatim: a parsed "//x" has the root "/",
// but a root-only path ("//") is one element holding all of it -- and
// appending to it (operator/) keeps that element as it was.
static StrView parsed_root(StrView s) {
    size_t n = 0;
    while (n < s.len && s.ptr[n] == '/') n++;
    if (n == 0) return sv_make(s.ptr, 0);
    return n == s.len ? s : sv_make(s.ptr, 1);
}
static StrView appended_root(StrView lhs, StrView lhs_root, StrView rhs) {
    if (lhs.len == 0 || path_is_absolute(rhs)) return parsed_root(rhs);
    if (parsed_root(lhs).len == lhs.len) return lhs;  // root-only: one element, kept whole
    return lhs_root;
}

// std::filesystem::path::lexically_normal() as libstdc++ does it on POSIX
// (base's path_lexically_normal differs in two corners: it collapses a
// leading run of '/' that libstdc++ keeps verbatim as the root directory,
// and it keeps a trailing '/' after a final "..").
static Str lexically_normal(StrView p, StrView root) {
    Str ret = STR_INIT;
    if (p.len == 0) return ret;
    size_t i = 0;
    while (i < p.len && p.ptr[i] == '/') i++;
    StrList names = STRLIST_INIT;
    bool trail = false;  // an empty last filename: the path ends in a separator
    bool more = i < p.len;
    while (more) {
        // The next component: a filename, or the empty one a trailing
        // separator stands for.
        size_t j = i;
        while (j < p.len && p.ptr[j] != '/') j++;
        const StrView c = sv_make(p.ptr + i, j - i);
        size_t k = j;
        while (k < p.len && p.ptr[k] == '/') k++;
        if (c.len == 0) {
            more = false;
        } else {
            i = k;
            more = true;
            if (k >= p.len && k == j) more = false;  // no trailing separator
        }
        const bool has_filename = names.len && !trail;
        if (sv_eq_cstr(c, "..")) {
            if (has_filename) {
                if (!sv_eq_cstr(str_view(&names.items[names.len - 1]), "..")) {
                    str_free(&names.items[--names.len]);  // remove_filename() keeps the separator
                    trail = names.len != 0;
                } else {
                    strlist_push(&names, c);
                }
            } else if (names.len == 0) {
                if (root.len == 0) strlist_push(&names, c);  // ".." right after the root goes
            } else if (!sv_eq_cstr(str_view(&names.items[names.len - 1]), "..")) {
                str_free(&names.items[--names.len]);
                trail = names.len != 0;
            } else {
                strlist_push(&names, c);
                trail = false;
            }
        } else if (c.len == 0 || sv_eq_cstr(c, ".")) {
            if (has_filename) trail = true;  // ret /= path()
        } else {
            strlist_push(&names, c);
            trail = false;
        }
    }
    // A final ".." keeps no trailing separator.
    if (trail && names.len && sv_eq_cstr(str_view(&names.items[names.len - 1]), "..")) trail = false;
    str_append(&ret, root);
    for (size_t k = 0; k < names.len; k++) {
        if (k) str_push(&ret, '/');
        str_append(&ret, str_view(&names.items[k]));
    }
    if (trail) str_push(&ret, '/');
    if (ret.len == 0) str_push(&ret, '.');
    strlist_free(&names);
    return ret;
}

Str workspace_derive_worktree_dir(StrView project_root, StrView ws_name, StrView override_dir) {
    Str base;
    StrView base_root;
    if (override_dir.len) {
        base = path_join(project_root, override_dir);  // an absolute override replaces
        base_root = appended_root(project_root, parsed_root(project_root), override_dir);
    } else {
        StrView repo = path_filename(project_root);
        if (repo.len == 0) repo = SV_LIT("repo");  // root == "/" or trailing slash
        StrView parent = path_parent(project_root);
        if (parent.len == 0) parent = project_root;
        Str leaf = str_from(repo);
        str_append(&leaf, SV_LIT(".worktrees"));
        base = path_join(parent, str_view(&leaf));
        base_root = appended_root(parent, parsed_root(parent), str_view(&leaf));
        str_free(&leaf);
    }
    // (base_root points into project_root/override_dir/parent, not base.)
    const StrView root = appended_root(str_view(&base), base_root, ws_name);
    Str joined = path_join(str_view(&base), ws_name);
    Str out = lexically_normal(str_view(&joined), root);
    str_free(&joined);
    str_free(&base);
    return out;
}

static void entry_reset(WorkspaceWorktree *w) { memset(w, 0, sizeof *w); }

void workspace_parse_worktree_list(StrView text, WorkspaceWorktrees *out) {
    WorkspaceWorktree cur;
    entry_reset(&cur);
    bool have = false;
    size_t pos = 0;
    for (;;) {
        const size_t nl = sv_find_char(text, '\n', pos);
        StrView line = nl == SV_NPOS ? sv_tail(text, pos) : sv_make(text.ptr + pos, nl - pos);
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        bool flush = line.len == 0;
        StrView key = SV_LIT(""), val = SV_LIT("");
        if (!flush) {
            const size_t sp = sv_find_char(line, ' ', 0);
            key = sp == SV_NPOS ? line : sv_make(line.ptr, sp);
            val = sp == SV_NPOS ? SV_LIT("") : sv_tail(line, sp + 1);
            if (sv_eq_cstr(key, "worktree") && have) flush = true;  // tolerate a missing blank separator
        }
        if (flush) {
            if (have && cur.path.len) {
                array_push(out, cur);
            } else {
                str_free(&cur.path);
                str_free(&cur.head);
                str_free(&cur.branch);
            }
            entry_reset(&cur);
            have = false;
        }
        if (line.len) {
            if (sv_eq_cstr(key, "worktree")) {
                str_set(&cur.path, val);
                have = true;
            } else if (sv_eq_cstr(key, "HEAD")) {
                str_set(&cur.head, val);
            } else if (sv_eq_cstr(key, "branch")) {
                str_set(&cur.branch, sv_starts_with(val, SV_LIT("refs/heads/")) ? sv_tail(val, 11) : val);
            } else if (sv_eq_cstr(key, "bare")) {
                cur.bare = true;
            } else if (sv_eq_cstr(key, "detached")) {
                cur.detached = true;
            } else if (sv_eq_cstr(key, "prunable")) {
                cur.prunable = true;
            } else if (sv_eq_cstr(key, "locked")) {
                cur.locked = true;
            }
        }
        if (nl == SV_NPOS) break;
        pos = nl + 1;
    }
    if (have && cur.path.len) {
        array_push(out, cur);
    } else {
        str_free(&cur.path);
        str_free(&cur.head);
        str_free(&cur.branch);
    }
}

Str workspace_project_slug(StrView root) {
    StrView base = path_filename(root);
    if (base.len == 0) base = SV_LIT("root");
    Str out = STR_INIT;
    bool pending_dash = false;
    for (size_t i = 0; i < base.len; i++) {
        const unsigned char uc = (unsigned char)base.ptr[i];
        if (isalnum(uc) || uc == '_' || uc == '-') {
            if (pending_dash && out.len) str_push(&out, '-');
            pending_dash = false;
            str_push(&out, (char)tolower(uc));
        } else {
            pending_dash = true;
        }
    }
    if (out.len == 0) str_set(&out, SV_LIT("project"));
    return out;
}

Str workspace_project_hash(StrView root) {
    // FNV-1a 32-bit: tiny, deterministic, no dependency; collisions between
    // the handful of projects one user opens are astronomically unlikely and
    // the slug prefix disambiguates further anyway.
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < root.len; i++) {
        h ^= (unsigned char)root.ptr[i];
        h *= 16777619u;
    }
    return str_printf("%08x", (unsigned)h);
}

Str workspace_state_path(StrView data_dir, StrView root) {
    Str slug = workspace_project_slug(root), hash = workspace_project_hash(root);
    Str out = str_printf("%.*s/workspaces/%.*s-%.*s.json", (int)data_dir.len, data_dir.ptr, (int)slug.len, slug.ptr,
                         (int)hash.len, hash.ptr);
    str_free(&slug);
    str_free(&hash);
    return out;
}

static bool is_type(const JsonValue *v, JsonType t) { return v && v->type == t; }

// Json::get(key).as_string("") of an object.
static StrView string_field(const JsonValue *obj, const char *key) {
    const JsonValue *v = json_object_get(obj, sv_from_cstr(key));
    return is_type(v, JSON_STRING) ? str_view(&v->string) : SV_LIT("");
}

bool workspace_valid_state_tree(const JsonValue *node) {
    if (!is_type(node, JSON_OBJECT)) return false;
    const StrView dir = string_field(node, "dir");
    if (sv_eq_cstr(dir, "leaf")) {
        const JsonValue *pane = json_object_get(node, SV_LIT("pane"));
        if (!is_type(pane, JSON_OBJECT)) return false;
        // `kind` is what tells a file pane from a terminal from a scratch pane;
        // an unknown one means a newer mep wrote this file, which is exactly a
        // case for declining rather than guessing.
        const StrView kind = string_field(pane, "kind");
        if (!sv_eq_cstr(kind, "file") && !sv_eq_cstr(kind, "terminal") && !sv_eq_cstr(kind, "empty")) return false;
        // A file pane with no path would restore as an empty pane -- a silently
        // different layout, so treat it as malformed instead.
        if (sv_eq_cstr(kind, "file") && string_field(pane, "buffer").len == 0) return false;
        const JsonValue *tabs = json_object_get(pane, SV_LIT("buffer_tabs"));
        if (tabs && !is_type(tabs, JSON_ARRAY)) return false;
        return true;
    }
    if (!sv_eq_cstr(dir, "horizontal") && !sv_eq_cstr(dir, "vertical")) return false;
    const JsonValue *children = json_object_get(node, SV_LIT("children"));
    if (!is_type(children, JSON_ARRAY) || children->len == 0) return false;
    // `shares` is legitimately absent or empty (SplitNode::shares means "equal
    // shares" until something resizes the split), and legitimately
    // stale-sized in the saved file for the same reason -- only a wrong
    // *non-empty* size is treated as equal shares rather than a defect, so
    // this checks the type alone.
    const JsonValue *shares = json_object_get(node, SV_LIT("shares"));
    if (shares && !is_type(shares, JSON_ARRAY)) return false;
    for (size_t i = 0; i < children->len; i++)
        if (!workspace_valid_state_tree(&children->items[i])) return false;
    return true;
}

bool workspace_valid_state_tabs(const JsonValue *tabs) {
    if (!is_type(tabs, JSON_ARRAY) || tabs->len == 0) return false;
    for (size_t i = 0; i < tabs->len; i++) {
        const JsonValue *tab = &tabs->items[i];
        if (!is_type(tab, JSON_OBJECT)) return false;
        static const JsonValue kNull = {JSON_NULL, false, 0.0, STR_INIT, NULL, 0, 0, NULL, 0, 0};
        const JsonValue *root = json_object_get(tab, SV_LIT("root"));
        if (!workspace_valid_state_tree(root ? root : &kNull)) return false;
    }
    return true;
}
