// Ignore rules, the untracked walk, worktree-vs-index comparison, status.

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "git/git.h"
#include "git/util.h"

// ------------------------------------------------------------ ignore

typedef struct IgnRule {
    Str pattern;
    Str base;  // directory of the .gitignore, "" or "dir/"
    bool negate, dir_only, no_slash;
} IgnRule;

typedef struct IgnRules {
    IgnRule *items;
    size_t len, cap;
} IgnRules;

struct GitIgnoreMatcher {
    GitRepo *repo;
    IgnRules global;  // info/exclude + core.excludesFile (lowest precedence)
    StrMap dirs;      // dir -> IgnRules
    bool ignore_case;
};

static void rules_free(IgnRules *r) {
    for (size_t i = 0; i < r->len; i++) {
        str_free(&r->items[i].pattern);
        str_free(&r->items[i].base);
    }
    array_free(r);
}

static void parse_ignore_file(const char *path, StrView base, IgnRules *out) {
    Str text = STR_INIT;
    if (!git_read_file(path, &text)) {
        str_free(&text);
        return;
    }
    size_t pos = 0;
    while (pos < text.len) {
        size_t nl = sv_find_char(str_view(&text), '\n', pos);
        if (nl == SV_NPOS) nl = text.len;
        StrView line = sv_make(text.ptr + pos, nl - pos);
        pos = nl + 1;
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        // Trailing spaces are ignored unless escaped.
        while (line.len && line.ptr[line.len - 1] == ' ' && !(line.len >= 2 && line.ptr[line.len - 2] == '\\')) line.len--;
        if (line.len == 0 || line.ptr[0] == '#') continue;
        IgnRule r;
        memset(&r, 0, sizeof r);
        if (line.ptr[0] == '!') {
            r.negate = true;
            line = sv_tail(line, 1);
        } else if (sv_starts_with(line, SV_LIT("\\!")) || sv_starts_with(line, SV_LIT("\\#"))) {
            line = sv_tail(line, 1);
        }
        if (line.len == 0) continue;
        if (line.ptr[line.len - 1] == '/') {
            r.dir_only = true;
            line.len--;
            if (line.len == 0) continue;
        }
        r.no_slash = sv_find_char(line, '/', 0) == SV_NPOS;
        if (line.ptr[0] == '/') line = sv_tail(line, 1);
        r.pattern = str_from(line);
        r.base = str_from(base);
        array_push(out, r);
    }
    str_free(&text);
}

static void parse_joined(StrView dir, const char *rest, StrView base, IgnRules *out) {
    Str p = str_from(dir);
    str_append_cstr(&p, rest);
    parse_ignore_file(str_cstr(&p), base, out);
    str_free(&p);
}

GitIgnoreMatcher *git_ignore_new(GitRepo *repo) {
    GitIgnoreMatcher *m = (GitIgnoreMatcher *)xcalloc(1, sizeof *m);
    m->repo = repo;
    strmap_init(&m->dirs, sizeof(IgnRules));
    m->ignore_case = git_config_get_bool(&repo->config, SV_LIT("core.ignorecase"), false);
    parse_joined(str_view(&repo->git_dir), "/info/exclude", SV_LIT(""), &m->global);
    if (!sv_eq(str_view(&repo->common_dir), str_view(&repo->git_dir)))
        parse_joined(str_view(&repo->common_dir), "/info/exclude", SV_LIT(""), &m->global);
    Str excludes = STR_INIT;
    const Str *v = git_config_get(&repo->config, SV_LIT("core.excludesfile"));
    if (v) {
        str_set(&excludes, str_view(v));
        if (sv_starts_with(str_view(&excludes), SV_LIT("~/"))) {
            const char *home = getenv("HOME");
            if (home) {
                Str e = str_from_cstr(home);
                str_append(&e, sv_tail(str_view(&excludes), 1));
                str_free(&excludes);
                excludes = e;
            }
        }
    } else {
        const char *xdg = getenv("XDG_CONFIG_HOME");
        const char *home = getenv("HOME");
        if (xdg && *xdg) {
            str_set(&excludes, sv_from_cstr(xdg));
            str_append(&excludes, SV_LIT("/git/ignore"));
        } else if (home) {
            str_set(&excludes, sv_from_cstr(home));
            str_append(&excludes, SV_LIT("/.config/git/ignore"));
        }
    }
    // Lowest precedence first in global: info/exclude beats excludesFile, so
    // excludesFile rules go in front (match_list takes the last match).
    IgnRules ex = {NULL, 0, 0};
    if (excludes.len) parse_ignore_file(str_cstr(&excludes), SV_LIT(""), &ex);
    if (ex.len) {
        array_reserve(&m->global, m->global.len + ex.len);
        memmove(m->global.items + ex.len, m->global.items, m->global.len * sizeof *m->global.items);
        memcpy(m->global.items, ex.items, ex.len * sizeof *ex.items);
        m->global.len += ex.len;
    }
    array_free(&ex);
    str_free(&excludes);
    return m;
}

void git_ignore_free(GitIgnoreMatcher *m) {
    if (!m) return;
    rules_free(&m->global);
    for (size_t i = 0; i < strmap_len(&m->dirs); i++) rules_free((IgnRules *)strmap_value_at(&m->dirs, i));
    strmap_free(&m->dirs);
    free(m);
}

static const IgnRules *dir_rules(GitIgnoreMatcher *m, StrView dir) {
    const IgnRules *r = (const IgnRules *)strmap_get(&m->dirs, dir);
    if (r) return r;
    IgnRules d = {NULL, 0, 0};
    Str rel = str_from(dir);
    str_append(&rel, SV_LIT(".gitignore"));
    Str path = git_join_path(str_view(&m->repo->work_tree), str_view(&rel));
    parse_ignore_file(str_cstr(&path), dir, &d);
    str_free(&rel);
    str_free(&path);
    IgnRules *slot = (IgnRules *)strmap_put(&m->dirs, dir, NULL);
    *slot = d;
    return slot;
}

// 1 ignored, 0 explicitly not ignored (negated), -1 no rule matched.
static int match_list(const GitIgnoreMatcher *m, const IgnRules *rules, StrView rel, StrView name, bool is_dir) {
    for (size_t i = rules->len; i-- > 0;) {
        const IgnRule *r = &rules->items[i];
        if (r->dir_only && !is_dir) continue;
        bool hit;
        if (r->no_slash) {
            hit = git_wild_match(str_view(&r->pattern), name, false, m->ignore_case);
        } else {
            if (!sv_starts_with(rel, str_view(&r->base))) continue;
            hit = git_wild_match(str_view(&r->pattern), sv_tail(rel, r->base.len), true, m->ignore_case);
        }
        if (hit) return r->negate ? 0 : 1;
    }
    return -1;
}

static bool ignored_self(GitIgnoreMatcher *m, StrView p, bool d) {
    Str name = git_base_name(p);
    const size_t last_slash = sv_rfind_char(p, '/');
    // deepest .gitignore first
    StrView dir = last_slash == SV_NPOS ? SV_LIT("") : sv_make(p.ptr, last_slash + 1);
    bool result = false, decided = false;
    for (;;) {
        const int r = match_list(m, dir_rules(m, dir), p, str_view(&name), d);
        if (r >= 0) {
            result = r == 1;
            decided = true;
            break;
        }
        if (dir.len == 0) break;
        const StrView trimmed = sv_make(dir.ptr, dir.len - 1);
        const size_t s = sv_rfind_char(trimmed, '/');
        dir = s == SV_NPOS ? SV_LIT("") : sv_make(trimmed.ptr, s + 1);
    }
    if (!decided) result = match_list(m, &m->global, p, str_view(&name), d) == 1;
    str_free(&name);
    return result;
}

bool git_ignore_is_ignored(GitIgnoreMatcher *m, StrView rel, bool is_dir) {
    // A path under an ignored directory is ignored, whatever its own rules say.
    size_t slash = 0;
    while ((slash = sv_find_char(rel, '/', slash)) != SV_NPOS) {
        if (ignored_self(m, sv_make(rel.ptr, slash), true)) return true;
        slash++;
    }
    return ignored_self(m, rel, is_dir);
}

// ------------------------------------------------------------ pathspec

bool git_pathspec_match(const StrList *pathspec, StrView path, bool is_dir) {
    if (!pathspec || pathspec->len == 0) return true;
    for (size_t i = 0; i < pathspec->len; i++) {
        StrView ps = str_view(&pathspec->items[i]);
        while (ps.len && ps.ptr[ps.len - 1] == '/') ps.len--;
        if (ps.len == 0 || sv_eq_cstr(ps, ".")) return true;
        if (sv_eq(path, ps)) return true;
        if (path.len > ps.len && sv_starts_with(path, ps) && path.ptr[ps.len] == '/') return true;
        // A directory on the way down to the pathspec.
        if (is_dir && ps.len > path.len && sv_starts_with(ps, path) && ps.ptr[path.len] == '/') return true;
        if (sv_find_any(ps, "*?[", 0) != SV_NPOS && git_wild_match(ps, path, false, false)) return true;
    }
    return false;
}

// ------------------------------------------------------------ untracked

typedef struct UntrackedWalk {
    GitRepo *repo;
    GitIgnoreMatcher *ign;
    bool all, want_ignored;
    const StrList *pathspec;
    StrList *untracked;
    StrList *ignored;
    const GitCancel *cancel;
    StrMap tracked_dirs;  // "a/b" for every dir holding an index entry
    StrMap tracked_files;
    StrMap gitlinks;
} UntrackedWalk;

static bool walk_cancelled(const UntrackedWalk *w) { return git_cancelled(w->cancel); }

static bool is_nested_repo(StrView abs) {
    Str dg = str_from(abs);
    str_append(&dg, SV_LIT("/.git"));
    bool yes = false;
    if (git_is_directory(str_cstr(&dg))) {
        Str head = str_from(str_view(&dg));
        str_append(&head, SV_LIT("/HEAD"));
        yes = git_file_exists(str_cstr(&head));
        str_free(&head);
    } else {
        Str text = STR_INIT;
        if (git_read_file(str_cstr(&dg), &text)) yes = sv_starts_with(git_trim(str_view(&text)), SV_LIT("gitdir:"));
        str_free(&text);
    }
    str_free(&dg);
    return yes;
}

static int dirent_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view(&((const GitDirEntry *)a)->name), str_view(&((const GitDirEntry *)b)->name));
}

typedef enum Need { NEED_ANY_FILE, NEED_ANY_UNTRACKED, NEED_EVERYTHING } Need;

static Str slash_join(StrView a, StrView b) {
    Str s = str_from(a);
    str_push(&s, '/');
    str_append(&s, b);
    return s;
}

static void push_dir(StrList *l, StrView path) {
    Str s = str_from(path);
    str_push(&s, '/');
    strlist_push(l, str_view(&s));
    str_free(&s);
}

// Classifies an untracked directory's contents without listing them:
// has_untracked (a non-ignored file somewhere), has_any (any file at all).
// Collects ignored entries (top-most ignored path) into `ign_out` when
// given; stops as soon as the answer can't change for `need`.
static void scan_impl(UntrackedWalk *w, StrView rel_dir, bool *has_untracked, bool *has_any, StrList *ign_out, Need need) {
    GitDirEntries ents = {NULL, 0, 0};
    Str dir = git_join_path(str_view(&w->repo->work_tree), rel_dir);
    const bool listed = git_list_dir(str_cstr(&dir), &ents);
    str_free(&dir);
    if (listed) sort_stable(ents.items, ents.len, sizeof *ents.items, dirent_cmp, NULL);
    for (size_t i = 0; listed && i < ents.len; i++) {
        if (walk_cancelled(w)) break;
        const GitDirEntry *e = &ents.items[i];
        if (sv_eq_cstr(str_view(&e->name), ".git")) continue;
        Str path = slash_join(rel_dir, str_view(&e->name));
        if (e->kind == GIT_DIRENT_DIR) {
            Str abs = git_join_path(str_view(&w->repo->work_tree), str_view(&path));
            const bool excluded = need == NEED_ANY_FILE ? false : git_ignore_is_ignored(w->ign, str_view(&path), true);
            if (is_nested_repo(str_view(&abs))) {
                *has_any = true;
                if (excluded) {
                    if (ign_out) push_dir(ign_out, str_view(&path));
                } else {
                    *has_untracked = true;
                }
            } else if (excluded) {
                bool u = false, any = false;
                scan_impl(w, str_view(&path), &u, &any, NULL, NEED_ANY_FILE);
                if (any) {
                    *has_any = true;
                    if (ign_out) push_dir(ign_out, str_view(&path));
                }
            } else {
                scan_impl(w, str_view(&path), has_untracked, has_any, ign_out, need);
            }
            str_free(&abs);
        } else {
            *has_any = true;
            if (need != NEED_ANY_FILE) {
                if (git_ignore_is_ignored(w->ign, str_view(&path), false)) {
                    if (ign_out) strlist_push(ign_out, str_view(&path));
                } else {
                    *has_untracked = true;
                }
            }
        }
        str_free(&path);
        if ((need == NEED_ANY_FILE && *has_any) || (need == NEED_ANY_UNTRACKED && *has_untracked)) break;
    }
    git_dir_entries_free(&ents);
}

static void list_all_ignored(UntrackedWalk *w, StrView rel_dir) {
    GitDirEntries ents = {NULL, 0, 0};
    Str dir = git_join_path(str_view(&w->repo->work_tree), rel_dir);
    const bool listed = git_list_dir(str_cstr(&dir), &ents);
    str_free(&dir);
    for (size_t i = 0; listed && i < ents.len; i++) {
        if (walk_cancelled(w)) break;
        const GitDirEntry *e = &ents.items[i];
        if (sv_eq_cstr(str_view(&e->name), ".git")) continue;
        Str path = slash_join(rel_dir, str_view(&e->name));
        if (e->kind == GIT_DIRENT_DIR) {
            Str abs = git_join_path(str_view(&w->repo->work_tree), str_view(&path));
            if (is_nested_repo(str_view(&abs))) push_dir(w->ignored, str_view(&path));
            else list_all_ignored(w, str_view(&path));
            str_free(&abs);
        } else {
            strlist_push(w->ignored, str_view(&path));
        }
        str_free(&path);
    }
    git_dir_entries_free(&ents);
}

static void walk_dir(UntrackedWalk *w, StrView rel_dir) {
    GitDirEntries ents = {NULL, 0, 0};
    Str dir = rel_dir.len ? git_join_path(str_view(&w->repo->work_tree), rel_dir) : str_from(str_view(&w->repo->work_tree));
    const bool listed = git_list_dir(str_cstr(&dir), &ents);
    str_free(&dir);
    for (size_t i = 0; listed && i < ents.len; i++) {
        if (walk_cancelled(w)) break;
        const GitDirEntry *e = &ents.items[i];
        if (sv_eq_cstr(str_view(&e->name), ".git")) continue;
        Str path = rel_dir.len ? slash_join(rel_dir, str_view(&e->name)) : str_from(str_view(&e->name));
        const StrView pv = str_view(&path);
        const bool is_dir = e->kind == GIT_DIRENT_DIR;
        if (!git_pathspec_match(w->pathspec, pv, is_dir)) {
            str_free(&path);
            continue;
        }
        if (is_dir) {
            if (strmap_get(&w->gitlinks, pv) || strmap_get(&w->tracked_files, pv)) {
            } else if (strmap_get(&w->tracked_dirs, pv)) {
                walk_dir(w, pv);
            } else {
                Str abs = git_join_path(str_view(&w->repo->work_tree), pv);
                const bool excluded = git_ignore_is_ignored(w->ign, pv, true);
                if (is_nested_repo(str_view(&abs))) {
                    if (excluded) {
                        if (w->want_ignored && w->ignored) push_dir(w->ignored, pv);
                    } else {
                        push_dir(w->untracked, pv);
                    }
                } else if (excluded) {
                    if (w->want_ignored && w->ignored) {
                        if (w->all) {
                            // -uall lists what an ignored directory holds, file by file.
                            list_all_ignored(w, pv);
                        } else {
                            bool u = false, any = false;
                            scan_impl(w, pv, &u, &any, NULL, NEED_ANY_FILE);
                            if (any) push_dir(w->ignored, pv);
                        }
                    }
                } else if (w->all) {
                    walk_dir(w, pv);
                } else {
                    bool has_u = false, any = false;
                    StrList inner_ignored = STRLIST_INIT;
                    scan_impl(w, pv, &has_u, &any, w->want_ignored ? &inner_ignored : NULL,
                              w->want_ignored ? NEED_EVERYTHING : NEED_ANY_UNTRACKED);
                    if (has_u) {
                        push_dir(w->untracked, pv);
                        if (w->want_ignored && w->ignored)
                            for (size_t k = 0; k < inner_ignored.len; k++) strlist_push(w->ignored, str_view(&inner_ignored.items[k]));
                    } else if (any && w->want_ignored && w->ignored) {
                        push_dir(w->ignored, pv);
                    }
                    strlist_free(&inner_ignored);
                }
                str_free(&abs);
            }
        } else if (!strmap_get(&w->tracked_files, pv)) {
            if (git_ignore_is_ignored(w->ign, pv, false)) {
                if (w->want_ignored && w->ignored) strlist_push(w->ignored, pv);
            } else {
                strlist_push(w->untracked, pv);
            }
        }
        str_free(&path);
    }
    git_dir_entries_free(&ents);
}

static int str_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view((const Str *)a), str_view((const Str *)b));
}

static void strlist_sort_bytes(StrList *l) { sort_stable(l->items, l->len, sizeof *l->items, str_cmp, NULL); }

void git_list_untracked(GitRepo *repo, const GitIndex *idx, bool all, bool want_ignored, const StrList *pathspec,
                        StrList *untracked, StrList *ignored, const GitCancel *cancel) {
    UntrackedWalk w;
    memset(&w, 0, sizeof w);
    w.repo = repo;
    w.ign = git_ignore_new(repo);
    w.all = all;
    w.want_ignored = want_ignored;
    w.pathspec = pathspec;
    w.untracked = untracked;
    w.ignored = ignored;
    w.cancel = cancel;
    strmap_init(&w.tracked_dirs, 1);
    strmap_init(&w.tracked_files, 1);
    strmap_init(&w.gitlinks, 1);
    for (size_t i = 0; i < idx->len; i++) {
        const GitIndexEntry *e = &idx->items[i];
        strmap_put(&w.tracked_files, str_view(&e->path), NULL);
        if ((e->mode & 0170000) == 0160000) strmap_put(&w.gitlinks, str_view(&e->path), NULL);
        size_t s = 0;
        while ((s = sv_find_char(str_view(&e->path), '/', s)) != SV_NPOS) {
            strmap_put(&w.tracked_dirs, sv_make(e->path.ptr, s), NULL);
            s++;
        }
    }
    walk_dir(&w, SV_LIT(""));
    strlist_sort_bytes(untracked);
    if (ignored) strlist_sort_bytes(ignored);
    git_ignore_free(w.ign);
    strmap_free(&w.tracked_dirs);
    strmap_free(&w.tracked_files);
    strmap_free(&w.gitlinks);
}

// ------------------------------------------------------------ worktree diff

// Does the submodule at `abs` differ from `recorded` (HEAD moved, or dirty)?
typedef struct SubmoduleState {
    bool checked_out, commit_changed, modified, untracked;
    GitOid head;
} SubmoduleState;

static SubmoduleState get_submodule_state(StrView abs, const GitOid *recorded) {
    SubmoduleState s;
    memset(&s, 0, sizeof s);
    Str a = str_from(abs), dg = str_from(abs);
    str_append(&dg, SV_LIT("/.git"));
    if (!git_is_directory(str_cstr(&a)) || !git_file_exists(str_cstr(&dg))) {
        str_free(&a);
        str_free(&dg);
        return s;
    }
    Str err = STR_INIT, real = git_real_path(abs);
    GitRepo *sub = git_repo_discover(abs, &err);
    if (sub && sv_eq(str_view(&sub->work_tree), str_view(&real))) {
        s.checked_out = true;
        if (!git_repo_resolve(sub, SV_LIT("HEAD"), &s.head, NULL) || !git_oid_eq(&s.head, recorded)) s.commit_changed = true;
        GitStatusOptions o;
        git_status_options_init(&o);
        o.untracked_set = true;
        o.untracked = GIT_UNTRACKED_NORMAL;
        o.ahead_behind = false;
        GitStatusResult r;
        git_status_result_init(&r);
        if (git_status(sub, &o, &r, &err, NULL)) {
            s.modified = r.changes.len != 0;
            s.untracked = r.untracked.len != 0;
        }
        git_status_result_free(&r);
        git_status_options_free(&o);
    }
    git_repo_free(sub);
    str_free(&err);
    str_free(&real);
    str_free(&a);
    str_free(&dg);
    return s;
}

bool git_diff_index_worktree(GitRepo *repo, const GitIndex *idx, const StrList *pathspec, GitDiffPairs *out) {
    const GitConfig *cfg = &repo->config;
    for (size_t k = 0; k < idx->len; k++) {
        const GitIndexEntry *e = &idx->items[k];
        if (!git_pathspec_match(pathspec, str_view(&e->path), false)) continue;
        // git diff shows unmerged paths as "* Unmerged path"; skip here.
        if (git_index_entry_stage(e) != 0) continue;
        if (git_index_entry_skip_worktree(e) || git_index_entry_assume_valid(e)) continue;
        Str abs = git_join_path(str_view(&repo->work_tree), str_view(&e->path));
        GitFileStat st;
        GitDiffPair p;
        git_diff_pair_init(&p);
        str_set(&p.a.path, str_view(&e->path));
        str_set(&p.b.path, str_view(&e->path));
        p.a.mode = e->mode;
        p.a.oid = e->oid;
        bool keep = false;
        if ((e->mode & 0170000) == 0160000) {
            const SubmoduleState ss = get_submodule_state(str_view(&abs), &e->oid);
            if (ss.commit_changed || ss.modified || ss.untracked) {
                p.status = 'M';
                p.b.mode = e->mode;
                p.b.oid = ss.head;
                p.b.dirty = ss.modified || ss.untracked;
                str_set(&p.sub_state, SV_LIT("S"));
                str_push(&p.sub_state, ss.commit_changed ? 'C' : '.');
                str_push(&p.sub_state, ss.modified ? 'M' : '.');
                str_push(&p.sub_state, ss.untracked ? 'U' : '.');
                keep = true;
            }
        } else if (!git_lstat(str_cstr(&abs), &st) || st.is_dir) {
            if (!git_index_entry_intent_to_add(e)) {
                p.status = 'D';
                p.b.mode = 0;
                keep = true;
            }
        } else if (git_index_entry_intent_to_add(e)) {
            p.status = 'A';
            p.a.mode = 0;
            memset(&p.a.oid, 0, sizeof p.a.oid);
            p.b.mode = git_mode_from_stat(&st, cfg, e->mode);
            str_set(&p.b.abs, str_view(&abs));
            keep = true;
        } else {
            const uint32_t wt_mode = git_mode_from_stat(&st, cfg, e->mode);
            const bool type_changed = (wt_mode & 0170000) != (e->mode & 0170000);
            const bool racy = !idx->loaded_from_file || e->mtime_s > (uint32_t)idx->file_mtime_s ||
                              (e->mtime_s == (uint32_t)idx->file_mtime_s && e->mtime_ns >= (uint32_t)idx->file_mtime_ns);
            if (!type_changed && git_stat_matches(e, &st, cfg) && !racy) {
            } else if (type_changed) {
                p.status = 'T';
                p.b.mode = wt_mode;
                str_set(&p.b.abs, str_view(&abs));
                keep = true;
            } else {
                GitOid h;
                Str content = STR_INIT;
                if (git_hash_worktree_file(str_cstr(&abs), &st, &h, &content) &&
                    !(git_oid_eq(&h, &e->oid) && wt_mode == e->mode)) {
                    p.status = 'M';
                    p.b.mode = wt_mode;
                    p.b.oid = h;
                    str_set(&p.b.abs, str_view(&abs));
                    str_free(&p.b.data);
                    p.b.data = content;
                    content = (Str)STR_INIT;
                    p.b.loaded = true;
                    keep = true;
                }
                str_free(&content);
            }
        }
        if (keep) array_push(out, p);
        else git_diff_pair_free(&p);
        str_free(&abs);
    }
    return true;
}

static void filter_map(GitTreeEntries *m, const StrList *pathspec) {
    size_t keep = 0;
    for (size_t i = 0; i < m->len; i++) {
        if (git_pathspec_match(pathspec, str_view(&m->items[i].name), false)) m->items[keep++] = m->items[i];
        else str_free(&m->items[i].name);
    }
    m->len = keep;
}

bool git_diff_tree_index(GitRepo *repo, const GitOid *tree, const GitIndex *idx, const StrList *pathspec,
                         GitDiffPairs *out) {
    GitTreeEntries head = {NULL, 0, 0}, index = {NULL, 0, 0};
    bool ok = true;
    if (!git_oid_is_null(tree) && !git_repo_flatten_tree_map(repo, tree, &head)) ok = false;
    if (ok) {
        for (size_t i = 0; i < idx->len; i++) {
            const GitIndexEntry *e = &idx->items[i];
            if (git_index_entry_stage(e) != 0 || git_index_entry_intent_to_add(e)) continue;
            git_tree_entries_push(&index, e->mode, str_view(&e->path), &e->oid);
        }
        git_tree_map_sort(&index);
        if (pathspec && pathspec->len) {
            filter_map(&head, pathspec);
            filter_map(&index, pathspec);
        }
        git_diff_pairs_free(out);
        git_diff_maps(&head, &index, out);
    }
    git_tree_entries_free(&head);
    git_tree_entries_free(&index);
    return ok;
}

// ------------------------------------------------------------ status

void git_status_entry_init(GitStatusEntry *e) {
    memset(e, 0, sizeof *e);
    e->x = e->y = ' ';
    str_set(&e->sub_state, SV_LIT("N..."));
}

void git_status_entry_free(GitStatusEntry *e) {
    str_free(&e->path);
    str_free(&e->orig_path);
    str_free(&e->sub_state);
}

void git_status_options_init(GitStatusOptions *o) {
    memset(o, 0, sizeof *o);
    o->untracked = GIT_UNTRACKED_NORMAL;
    o->renames = true;
    o->ahead_behind = true;
}

void git_status_options_free(GitStatusOptions *o) { strlist_free(&o->pathspec); }

void git_branch_info_init(GitBranchInfo *b) { memset(b, 0, sizeof *b); }

void git_branch_info_free(GitBranchInfo *b) {
    str_free(&b->head_ref);
    str_free(&b->branch);
    str_free(&b->upstream);
    git_branch_info_init(b);
}

void git_status_result_init(GitStatusResult *r) { memset(r, 0, sizeof *r); }

void git_status_result_free(GitStatusResult *r) {
    for (size_t i = 0; i < r->changes.len; i++) git_status_entry_free(&r->changes.items[i]);
    array_free(&r->changes);
    strlist_free(&r->untracked);
    strlist_free(&r->ignored);
    git_branch_info_free(&r->branch);
}

bool git_get_branch_info(GitRepo *repo, GitBranchInfo *out, bool with_ab) {
    git_branch_info_free(out);
    git_repo_head_ref(repo, &out->head_ref);
    if (out->head_ref.len == 0) {
        out->detached = true;
        git_repo_resolve(repo, SV_LIT("HEAD"), &out->head, NULL);
        return true;
    }
    str_set(&out->branch, sv_starts_with(str_view(&out->head_ref), SV_LIT("refs/heads/")) ? sv_tail(str_view(&out->head_ref), 11)
                                                                                        : str_view(&out->head_ref));
    if (!git_repo_resolve(repo, str_view(&out->head_ref), &out->head, NULL)) out->unborn = true;
    Str up = STR_INIT;
    git_repo_upstream_of(repo, str_view(&out->head_ref), &up);
    if (up.len) {
        out->has_upstream = true;
        git_repo_shorten_ref(repo, str_view(&up), &out->upstream);
        GitOid up_oid;
        if (!git_repo_resolve(repo, str_view(&up), &up_oid, NULL)) out->gone = true;
        else if (with_ab && !out->unborn) git_repo_ahead_behind(repo, &out->head, &up_oid, &out->ahead, &out->behind);
    }
    str_free(&up);
    return true;
}

static GitStatusEntry *entry_for(StrMap *by_path, StrView path) {
    bool added = false;
    GitStatusEntry *e = (GitStatusEntry *)strmap_put(by_path, path, &added);
    if (added) git_status_entry_init(e);
    return e;
}

bool git_status(GitRepo *repo, const GitStatusOptions *opts, GitStatusResult *out, Str *err, const GitCancel *cancel) {
    git_status_result_free(out);
    if (git_repo_is_bare(repo)) {
        if (err) str_set(err, SV_LIT("fatal: this operation must be run in a work tree"));
        return false;
    }
    git_get_branch_info(repo, &out->branch, opts->ahead_behind);
    GitIndex idx;
    git_index_init(&idx);
    Str ifile = git_repo_index_file(repo);
    GitDiffPairs staged = {NULL, 0, 0}, unstaged = {NULL, 0, 0};
    StrMap by_path;
    strmap_init(&by_path, sizeof(GitStatusEntry));
    bool ok = false;
    if (!git_index_load(&idx, str_cstr(&ifile), err)) goto done;
    GitOid head_tree;
    memset(&head_tree, 0, sizeof head_tree);
    if (!out->branch.unborn) {
        const GitOid head = out->branch.head;
        if (!git_oid_is_null(&head) && !git_repo_peel_to_tree(repo, &head, &head_tree)) {
            if (err) str_set(err, SV_LIT("fatal: bad HEAD"));
            goto done;
        }
    }
    // Staged.
    git_diff_tree_index(repo, &head_tree, &idx, &opts->pathspec, &staged);
    if (opts->renames &&
        git_config_get_bool(&repo->config, SV_LIT("status.renames"), git_config_get_bool(&repo->config, SV_LIT("diff.renames"), true)))
        git_detect_renames(repo, &staged, 50);
    // Unstaged.
    git_diff_index_worktree(repo, &idx, &opts->pathspec, &unstaged);
    if (git_cancelled(cancel)) goto done;

    for (size_t i = 0; i < staged.len; i++) {
        const GitDiffPair *p = &staged.items[i];
        const StrView path = p->b.mode ? str_view(&p->b.path) : str_view(&p->a.path);
        GitStatusEntry *e = entry_for(&by_path, path);
        str_set(&e->path, path);
        e->x = p->status;
        if (p->status == 'R') {
            str_set(&e->orig_path, str_view(&p->a.path));
            e->score = p->score;
        }
        e->mode_head = p->a.mode;
        e->oid_head = p->a.oid;
        e->mode_index = p->b.mode;
        e->oid_index = p->b.oid;
        if ((p->a.mode & 0170000) == 0160000 || (p->b.mode & 0170000) == 0160000) {
            e->submodule = true;
            str_set(&e->sub_state, SV_LIT("S..."));
        }
    }
    for (size_t i = 0; i < unstaged.len; i++) {
        const GitDiffPair *p = &unstaged.items[i];
        GitStatusEntry *e = entry_for(&by_path, str_view(&p->a.path));
        if (e->path.len == 0) {
            str_set(&e->path, str_view(&p->a.path));
            const long k = git_index_find(&idx, str_view(&p->a.path), 0);
            if (k >= 0 && !git_index_entry_intent_to_add(&idx.items[k])) {
                e->mode_index = idx.items[k].mode;
                e->oid_index = idx.items[k].oid;
                e->mode_head = e->mode_index;
                e->oid_head = e->oid_index;
            }
        }
        e->y = p->status;
        e->mode_wt = p->b.mode;
        if ((p->a.mode & 0170000) == 0160000) e->submodule = true;
        if (p->sub_state.len) str_set(&e->sub_state, str_view(&p->sub_state));
    }
    // Unmerged paths.
    {
        StrMap stages;
        strmap_init(&stages, sizeof(int));
        for (size_t i = 0; i < idx.len; i++) {
            const GitIndexEntry *ie = &idx.items[i];
            const int st = git_index_entry_stage(ie);
            if (st && git_pathspec_match(&opts->pathspec, str_view(&ie->path), false))
                *(int *)strmap_put(&stages, str_view(&ie->path), NULL) |= 1 << st;
        }
        size_t *order = strmap_sorted_order(&stages);
        for (size_t oi = 0; oi < strmap_len(&stages); oi++) {
            const StrView path = strmap_key_at(&stages, order[oi]);
            const int mask = *(const int *)strmap_value_at(&stages, order[oi]);
            GitStatusEntry *e = entry_for(&by_path, path);
            str_set(&e->path, path);
            // git's stagemask: 1 = base, 2 = ours, 4 = theirs
            static const char *const kCodes[8] = {"??", "DD", "AU", "UD", "UA", "DU", "AA", "UU"};
            const int m = ((mask & 2) ? 1 : 0) | ((mask & 4) ? 2 : 0) | ((mask & 8) ? 4 : 0);
            e->x = kCodes[m][0];
            e->y = kCodes[m][1];
            for (int s = 1; s <= 3; s++) {
                const long si = git_index_find(&idx, path, s);
                if (si < 0) continue;
                e->stage_mode[s] = idx.items[si].mode;
                e->stage_oid[s] = idx.items[si].oid;
            }
            GitFileStat wst;
            Str wp = git_join_path(str_view(&repo->work_tree), path);
            if (git_lstat(str_cstr(&wp), &wst))
                e->mode_wt = git_mode_from_stat(&wst, &repo->config, e->stage_mode[2] ? e->stage_mode[2] : 0100644);
            str_free(&wp);
        }
        free(order);
        strmap_free(&stages);
    }
    {
        size_t *order = strmap_sorted_order(&by_path);
        for (size_t i = 0; i < strmap_len(&by_path); i++) {
            GitStatusEntry *e = (GitStatusEntry *)strmap_value_at(&by_path, order[i]);
            array_push(&out->changes, *e);
            memset(e, 0, sizeof *e);  // moved
        }
        free(order);
    }
    {
        GitUntracked mode = opts->untracked;
        if (!opts->untracked_set) {
            const Str *v = git_config_get(&repo->config, SV_LIT("status.showuntrackedfiles"));
            const StrView vv = v ? str_view(v) : SV_LIT("normal");
            if (sv_eq_cstr(vv, "no") || sv_eq_cstr(vv, "false")) mode = GIT_UNTRACKED_NO;
            else if (sv_eq_cstr(vv, "all")) mode = GIT_UNTRACKED_ALL;
            else mode = GIT_UNTRACKED_NORMAL;
        }
        if (mode != GIT_UNTRACKED_NO || opts->ignored) {
            StrList untracked = STRLIST_INIT;
            git_list_untracked(repo, &idx, mode == GIT_UNTRACKED_ALL, opts->ignored, &opts->pathspec, &untracked,
                               opts->ignored ? &out->ignored : NULL, cancel);
            if (mode != GIT_UNTRACKED_NO) {
                strlist_free(&out->untracked);
                out->untracked = untracked;
            } else {
                strlist_free(&untracked);
            }
        }
    }
    ok = true;
done:
    for (size_t i = 0; i < strmap_len(&by_path); i++) git_status_entry_free((GitStatusEntry *)strmap_value_at(&by_path, i));
    strmap_free(&by_path);
    git_diff_pairs_free(&staged);
    git_diff_pairs_free(&unstaged);
    git_index_free(&idx);
    str_free(&ifile);
    return ok;
}
