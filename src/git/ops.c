// Write-side git commands for mep's git UI. See ops.h.

// symlink/umask/access/rmdir under -std=c17; must precede every system header.
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "git/ops.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/sort.h"
#include "base/thread.h"
#include "git/log.h"
#include "git/util.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

// "%.*s" arguments for a StrView.
#define SVF(v) (int)(v).len, (v).ptr

static StrView S(const Str *s) { return str_view(s); }

static bool head_commit(GitRepo *repo, GitOid *out) { return git_repo_resolve(repo, SV_LIT("HEAD"), out, NULL); }

// Replaces `out` with the flattened tree of a commit (or tree); a null id is
// the empty tree.
static bool commit_tree_map(GitRepo *repo, const GitOid *commit_or_tree, GitTreeEntries *out) {
    git_tree_entries_free(out);
    if (git_oid_is_null(commit_or_tree)) return true;
    GitOid tree;
    if (!git_repo_peel_to_tree(repo, commit_or_tree, &tree)) return false;
    return git_repo_flatten_tree_map(repo, &tree, out);
}

static void branch_short(GitRepo *repo, Str *out) {
    Str h = STR_INIT;
    git_repo_head_ref(repo, &h);
    str_clear(out);
    if (sv_starts_with(S(&h), SV_LIT("refs/heads/"))) str_append(out, sv_tail(S(&h), 11));
    str_free(&h);
}

static void oneline_of(GitRepo *repo, const GitOid *oid, Str *out) {
    GitCommit c;
    git_commit_init(&c);
    git_repo_abbrev(repo, out, oid, -1);
    if (git_repo_read_commit(repo, oid, &c)) {
        str_push(out, ' ');
        git_commit_subject(out, S(&c.message));
    }
    git_commit_free(&c);
}

static bool same(const GitTreeEntry *a, const GitTreeEntry *b) {
    if (!a || !b) return a == b;
    return a->mode == b->mode && git_oid_eq(&a->oid, &b->oid);
}

#if !defined(_WIN32)
static mode_t g_umask;
static void umask_init(void) {
    const mode_t u = umask(022);
    umask(u);
    g_umask = u;
}
static mode_t current_umask(void) {
    static Once once = ONCE_INIT;
    once_run(&once, umask_init);
    return g_umask;
}
#endif

static bool dir_is_empty(const char *abs) {
    GitDirEntries ents = {NULL, 0, 0};
    const bool ok = git_list_dir(abs, &ents) && ents.len == 0;
    git_dir_entries_free(&ents);
    return ok;
}

static bool remove_dir_if_empty(const char *abs) {
    if (!dir_is_empty(abs)) return false;
#if !defined(_WIN32)
    return rmdir(abs) == 0;
#else
    return git_remove_all(abs);
#endif
}

static Str wt_path(GitRepo *repo, StrView rel) { return git_join_path(S(&repo->work_tree), rel); }

static Str path_plus(StrView a, const char *b) {
    Str s = str_from(a);
    str_append_cstr(&s, b);
    return s;
}

static Str path_plus_sv(StrView a, StrView b) {
    Str s = str_from(a);
    str_append(&s, b);
    return s;
}

// Writes a blob to the worktree at `rel` (replacing whatever is there).
static bool write_to_worktree(GitRepo *repo, StrView rel, uint32_t mode, const GitOid *oid, Str *err) {
    Str abs = wt_path(repo, rel);
    Str data = STR_INIT;
    bool ok = false;
    if ((mode & 0170000) == 0160000) {
        git_make_dirs(str_cstr(&abs));  // submodule: just the (empty) directory, like git
        ok = true;
        goto done;
    }
    if (!git_repo_read_blob(repo, oid, &data)) {
        if (err) {
            str_clear(err);
            char hex[41];
            git_oid_hex(oid, hex);
            str_appendf(err, "error: unable to read sha1 file of %.*s (%s)", SVF(rel), hex);
        }
        goto done;
    }
    {
        Str dir = git_dir_name(S(&abs));
        git_make_dirs(str_cstr(&dir));
        str_free(&dir);
    }
    GitFileStat st;
    if (git_lstat(str_cstr(&abs), &st)) {
        if (st.is_dir) {
            // Only an empty directory may give way to a file; anything in
            // it is untracked work (switch_trees refuses before we get here).
            if (!remove_dir_if_empty(str_cstr(&abs))) {
                if (err) {
                    str_clear(err);
                    str_appendf(err, "error: Updating '%.*s' would lose untracked files in it", SVF(rel));
                }
                goto done;
            }
        } else {
            git_remove_file(str_cstr(&abs));
        }
    }
#if !defined(_WIN32)
    if ((mode & 0170000) == 0120000) {
        if (symlink(str_cstr(&data), str_cstr(&abs)) != 0) {
            if (err) {
                str_clear(err);
                str_appendf(err, "error: unable to create symlink %.*s: %s", SVF(rel), strerror(errno));
            }
            goto done;
        }
        ok = true;
        goto done;
    }
#endif
    {
        const bool exec = (mode & 0111) != 0;
        if (!git_write_file(str_cstr(&abs), S(&data), exec)) {
            if (err) {
                str_clear(err);
                str_appendf(err, "error: unable to write file %.*s", SVF(rel));
            }
            goto done;
        }
#if !defined(_WIN32)
        chmod(str_cstr(&abs), (exec ? 0777u : 0666u) & ~current_umask());
#endif
    }
    ok = true;
done:
    str_free(&abs);
    str_free(&data);
    return ok;
}

// Fills `out` (an initialized entry) for the worktree file at `rel` (writes
// its blob when `write`).
static bool entry_from_worktree(GitRepo *repo, StrView rel, const GitIndexEntry *existing, GitIndexEntry *out,
                                bool write, Str *err) {
    Str abs = wt_path(repo, rel);
    GitFileStat st;
    bool ok = false;
    Str data = STR_INIT;
    if (!git_lstat(str_cstr(&abs), &st)) goto done;
    if (existing) {
        git_index_entry_copy(out, existing);
    } else {
        Str keep = out->path;
        memset(out, 0, sizeof *out);
        out->path = keep;
    }
    str_set(&out->path, rel);
    out->flags = 0;
    out->flags_ext = 0;
    if (st.is_dir) {
        // An embedded repository: record its HEAD as a gitlink.
        Str e = STR_INIT;
        GitRepo *sub = git_repo_discover(S(&abs), &e);
        const bool has = sub && git_repo_resolve(sub, SV_LIT("HEAD"), &out->oid, NULL);
        git_repo_free(sub);
        str_free(&e);
        if (!has) {
            if (err) {
                str_clear(err);
                str_appendf(err, "error: '%.*s' does not have a commit checked out", SVF(rel));
            }
            goto done;
        }
        out->mode = 0160000;
        git_fill_stat(out, &st);
        out->size = 0;
        ok = true;
        goto done;
    }
    if (!git_read_worktree_file(str_cstr(&abs), &st, &data)) goto done;
    out->mode = git_mode_from_stat(&st, &repo->config, existing ? existing->mode : 0);
    if (write) {
        if (!git_repo_write(repo, GIT_OBJ_BLOB, S(&data), &out->oid, err)) goto done;
    } else {
        out->oid = git_hash_object(GIT_OBJ_BLOB, S(&data));
    }
    git_fill_stat(out, &st);
    ok = true;
done:
    str_free(&abs);
    str_free(&data);
    return ok;
}

// git's verify_uptodate: is the worktree file still what the index says?
static bool worktree_up_to_date(GitRepo *repo, const GitIndex *idx, const GitIndexEntry *e) {
    if ((e->mode & 0170000) == 0160000) return true;
    Str abs = wt_path(repo, S(&e->path));
    GitFileStat st;
    bool result;
    if (!git_lstat(str_cstr(&abs), &st)) {
        result = true;  // missing is fine
    } else if (st.is_dir) {
        result = false;
    } else if (git_mode_from_stat(&st, &repo->config, e->mode) != e->mode) {
        result = false;
    } else {
        const bool racy = !idx->loaded_from_file || e->mtime_s >= (uint32_t)idx->file_mtime_s;
        if (git_stat_matches(e, &st, &repo->config) && !racy) {
            result = true;
        } else {
            GitOid h;
            result = git_hash_worktree_file(str_cstr(&abs), &st, &h, NULL) && git_oid_eq(&h, &e->oid);
        }
    }
    str_free(&abs);
    return result;
}

static void remove_from_worktree(GitRepo *repo, StrView rel) {
    Str abs = wt_path(repo, rel);
    GitFileStat st;
    if (git_lstat(str_cstr(&abs), &st)) {
        // A gitlink's directory goes only if empty: like git, never delete
        // a checked-out submodule (or anything else) recursively here.
        if (st.is_dir) remove_dir_if_empty(str_cstr(&abs));
        else git_remove_file(str_cstr(&abs));
    }
    git_remove_empty_parents(S(&abs), S(&repo->work_tree));
    str_free(&abs);
}

static void refresh_entry_stat(GitRepo *repo, GitIndexEntry *e) {
    GitFileStat st;
    Str abs = wt_path(repo, S(&e->path));
    if (git_lstat(str_cstr(&abs), &st)) {
        git_fill_stat(e, &st);
        if ((e->mode & 0170000) == 0160000) e->size = 0;
    }
    str_free(&abs);
}

// A fresh entry (caller frees its path, or hands it to git_index_put).
static GitIndexEntry entry_from_tree(const GitTreeEntry *t, StrView path) {
    GitIndexEntry e;
    memset(&e, 0, sizeof e);
    e.path = str_from(path);
    e.mode = t->mode;
    e.oid = t->oid;
    return e;
}

static void index_copy(GitIndex *dst, const GitIndex *src) {
    git_index_init(dst);
    dst->version = src->version;
    dst->file_mtime_s = src->file_mtime_s;
    dst->file_mtime_ns = src->file_mtime_ns;
    dst->loaded_from_file = src->loaded_from_file;
    array_reserve(dst, src->len);
    for (size_t i = 0; i < src->len; i++) {
        GitIndexEntry e;
        memset(&e, 0, sizeof e);
        git_index_entry_copy(&e, &src->items[i]);
        array_push(dst, e);
    }
}

static void strset_finish(StrList *l) {
    strlist_sort(l);
    size_t keep = 0;
    for (size_t i = 0; i < l->len; i++) {
        if (keep && sv_eq(S(&l->items[keep - 1]), S(&l->items[i]))) {
            str_free(&l->items[i]);
            continue;
        }
        l->items[keep++] = l->items[i];
    }
    l->len = keep;
}

static bool match_one(StrView ps, StrView path) {
    Str item = str_from(ps);
    StrList one = {&item, 1, 1};
    const bool m = git_pathspec_match(&one, path, false);
    str_free(&item);
    return m;
}

// Worktree-relative pathspecs from command-line paths ("." -> "").
static void normalize_paths(GitRepo *repo, const StrList *in, StrList *out) {
    for (size_t i = 0; in && i < in->len; i++) {
        Str j = path_plus_sv(S(&repo->prefix), S(&in->items[i]));
        Str n = git_normalize_path(S(&j));
        strlist_push(out, sv_eq_cstr(S(&n), ".") ? SV_LIT("") : S(&n));
        str_free(&j);
        str_free(&n);
    }
}

static void fatal_err(GitOut *o, const Str *err) { str_appendf(&o->err, "fatal: %.*s\n", SVF(*err)); }

// ------------------------------------------------------------ switch trees

typedef enum ActionKind { ACT_UPDATE, ACT_DELETE } ActionKind;
typedef struct Action {
    ActionKind kind;
    Str path;
    GitTreeEntry entry;  // (name unused)
} Action;
typedef struct Actions {
    Action *items;
    size_t len, cap;
} Actions;

static void push_action(Actions *a, ActionKind kind, StrView path, const GitTreeEntry *e) {
    Action x;
    memset(&x, 0, sizeof x);
    x.kind = kind;
    x.path = str_from(path);
    if (e) {
        x.entry.mode = e->mode;
        x.entry.oid = e->oid;
    }
    array_push(a, x);
}

typedef struct OnlyDeletions {
    GitRepo *repo;
    StrMap deleting;
} OnlyDeletions;

static bool only_deletions(OnlyDeletions *od, StrView rel) {
    GitDirEntries ents = {NULL, 0, 0};
    Str abs = wt_path(od->repo, rel);
    git_list_dir(str_cstr(&abs), &ents);
    str_free(&abs);
    bool ok = true;
    for (size_t i = 0; ok && i < ents.len; i++) {
        Str c = str_from(rel);
        str_push(&c, '/');
        str_append(&c, S(&ents.items[i].name));
        if (ents.items[i].kind == GIT_DIRENT_DIR) {
            if (!only_deletions(od, S(&c))) ok = false;
        } else if (!strmap_has(&od->deleting, S(&c))) {
            ok = false;
        }
        str_free(&c);
    }
    git_dir_entries_free(&ents);
    return ok;
}

// unpack_trees' two-way merge, as git checkout / merge --ff use it: moves the
// index and worktree from `old_tree` to `new_tree`, keeping local changes
// that don't collide, refusing (with git's messages) when they would be lost.
static bool switch_trees(GitRepo *repo, GitIndex *idx, const GitTreeEntries *old_tree, const GitTreeEntries *new_tree,
                         const char *op, GitOut *o) {
    if (git_index_has_conflicts(idx)) {
        str_append(&o->err, SV_LIT("error: you need to resolve your current index first\n"));
        for (size_t i = 0; i < idx->len; i++) {
            const GitIndexEntry *e = &idx->items[i];
            const int s = git_index_entry_stage(e);
            const StrView p = S(&e->path);
            if (s == 2 || (s == 1 && git_index_find(idx, p, 2) < 0 && git_index_find(idx, p, 3) < 0) ||
                (s == 3 && git_index_find(idx, p, 2) < 0))
                str_appendf(&o->err, "%.*s: needs merge\n", SVF(p));
        }
        return false;
    }
    StrList paths = STRLIST_INIT;
    for (size_t i = 0; i < idx->len; i++) strlist_push(&paths, S(&idx->items[i].path));
    for (size_t i = 0; i < old_tree->len; i++) strlist_push(&paths, S(&old_tree->items[i].name));
    for (size_t i = 0; i < new_tree->len; i++) strlist_push(&paths, S(&new_tree->items[i].name));
    strset_finish(&paths);

    Actions actions = {NULL, 0, 0};
    StrList dirty = STRLIST_INIT, untracked = STRLIST_INIT;
    GitIgnoreMatcher *ign = git_ignore_new(repo);
    for (size_t pi = 0; pi < paths.len; pi++) {
        const StrView p = S(&paths.items[pi]);
        const long ci = git_index_find(idx, p, 0);
        const GitIndexEntry *cur = ci >= 0 ? &idx->items[ci] : NULL;
        const GitTreeEntry *oldt = git_tree_map_find(old_tree, p);
        const GitTreeEntry *newt = git_tree_map_find(new_tree, p);
        GitTreeEntry curt;
        memset(&curt, 0, sizeof curt);
        if (cur) {
            curt.mode = cur->mode;
            curt.oid = cur->oid;
        }
        const GitTreeEntry *curp = cur ? &curt : NULL;
        if (cur && git_index_entry_skip_worktree(cur)) continue;
        if (cur) {
            if ((!oldt && !newt) || (!oldt && newt && same(curp, newt)) || (oldt && newt && same(oldt, newt)) ||
                (oldt && newt && !same(oldt, newt) && same(curp, newt))) {
                continue;  // keep
            } else if (oldt && !newt && same(curp, oldt)) {
                if (!worktree_up_to_date(repo, idx, cur)) strlist_push(&dirty, p);
                else push_action(&actions, ACT_DELETE, p, NULL);
            } else if (oldt && newt && same(curp, oldt) && !same(curp, newt)) {
                if (!worktree_up_to_date(repo, idx, cur)) strlist_push(&dirty, p);
                else push_action(&actions, ACT_UPDATE, p, newt);
            } else {
                strlist_push(&dirty, p);
            }
        } else if (newt) {
            if (oldt) {
                if (same(oldt, newt)) continue;
                strlist_push(&dirty, p);
                continue;
            }
            // New path: must not clobber an untracked (non-ignored) file.
            GitFileStat st;
            Str abs = wt_path(repo, p);
            bool clobber = false;
            if (git_lstat(str_cstr(&abs), &st) && !st.is_dir && !git_ignore_is_ignored(ign, p, false)) {
                GitOid h;
                if (!git_hash_worktree_file(str_cstr(&abs), &st, &h, NULL) || !git_oid_eq(&h, &newt->oid)) clobber = true;
            }
            str_free(&abs);
            if (clobber) {
                strlist_push(&untracked, p);
                continue;
            }
            push_action(&actions, ACT_UPDATE, p, newt);
        }
        // else: index lacks it and so does new: nothing to do.
    }
    // Directory/file conflicts: a file about to be written where the
    // worktree has a directory, or under a path that is a file, may only
    // replace what this same switch deletes -- never untracked work.
    {
        OnlyDeletions od;
        od.repo = repo;
        strmap_init(&od.deleting, 1);
        for (size_t i = 0; i < actions.len; i++)
            if (actions.items[i].kind == ACT_DELETE) strmap_put(&od.deleting, S(&actions.items[i].path), NULL);
        for (size_t i = 0; i < actions.len; i++) {
            const Action *a = &actions.items[i];
            if (a->kind != ACT_UPDATE) continue;
            GitFileStat st;
            Str abs = wt_path(repo, S(&a->path));
            const bool blocked = (a->entry.mode & 0170000) != 0160000 && git_lstat(str_cstr(&abs), &st) && st.is_dir &&
                                 !only_deletions(&od, S(&a->path));
            str_free(&abs);
            if (blocked) {
                strlist_push(&untracked, S(&a->path));
                continue;
            }
            size_t slash = 0;
            while ((slash = sv_find_char(S(&a->path), '/', slash)) != SV_NPOS) {
                const StrView parent = sv_make(a->path.ptr, slash);
                slash++;
                GitFileStat ps;
                Str pabs = wt_path(repo, parent);
                const bool file = git_lstat(str_cstr(&pabs), &ps) && !ps.is_dir && !strmap_has(&od.deleting, parent);
                str_free(&pabs);
                if (file) {
                    strlist_push(&untracked, parent);
                    break;
                }
            }
        }
        strmap_free(&od.deleting);
        strset_finish(&untracked);
    }
    bool ok = true;
    if (dirty.len || untracked.len) {
        const bool checkout = strcmp(op, "checkout") == 0;
        if (dirty.len) {
            str_appendf(&o->err, "error: Your local changes to the following files would be overwritten by %s:\n", op);
            for (size_t i = 0; i < dirty.len; i++) str_appendf(&o->err, "\t%.*s\n", SVF(dirty.items[i]));
            str_append_cstr(&o->err, checkout ? "Please commit your changes or stash them before you switch branches.\n"
                                              : "Please commit your changes or stash them before you merge.\n");
        }
        if (untracked.len) {
            str_appendf(&o->err, "error: The following untracked working tree files would be overwritten by %s:\n", op);
            for (size_t i = 0; i < untracked.len; i++) str_appendf(&o->err, "\t%.*s\n", SVF(untracked.items[i]));
            str_append_cstr(&o->err, checkout ? "Please move or remove them before you switch branches.\n"
                                              : "Please move or remove them before you merge.\n");
        }
        str_append(&o->err, SV_LIT("Aborting\n"));
        ok = false;
    }
    // Deletions first (a file may become a directory), then updates.
    for (size_t i = 0; ok && i < actions.len; i++) {
        const Action *a = &actions.items[i];
        if (a->kind != ACT_DELETE) continue;
        remove_from_worktree(repo, S(&a->path));
        git_index_remove(idx, S(&a->path));
    }
    for (size_t i = 0; ok && i < actions.len; i++) {
        const Action *a = &actions.items[i];
        if (a->kind != ACT_UPDATE) continue;
        Str werr = STR_INIT;
        if (!write_to_worktree(repo, S(&a->path), a->entry.mode, &a->entry.oid, &werr)) {
            str_appendf(&o->err, "%.*s\n", SVF(werr));
            str_free(&werr);
            ok = false;
            break;
        }
        str_free(&werr);
        GitIndexEntry e = entry_from_tree(&a->entry, S(&a->path));
        refresh_entry_stat(repo, &e);
        git_index_put(idx, &e);
        str_free(&e.path);
    }
    for (size_t i = 0; i < actions.len; i++) str_free(&actions.items[i].path);
    array_free(&actions);
    git_ignore_free(ign);
    strlist_free(&paths);
    strlist_free(&dirty);
    strlist_free(&untracked);
    return ok;
}

// ------------------------------------------------------------ hooks

static int run_hook(GitRepo *repo, const char *name, const StrView *args, size_t nargs, GitOut *o) {
    Str dir = STR_INIT;
    const Str *hp = git_config_get(&repo->config, SV_LIT("core.hookspath"));
    if (hp) {
        str_set(&dir, S(hp));
        if (sv_starts_with(S(&dir), SV_LIT("~/"))) {
            const char *home = getenv("HOME");
            if (home) {
                Str d = str_from_cstr(home);
                str_append(&d, sv_tail(S(&dir), 1));
                str_free(&dir);
                dir = d;
            }
        }
        Str a = git_absolute_path(S(&dir), git_repo_is_bare(repo) ? S(&repo->git_dir) : S(&repo->work_tree));
        str_free(&dir);
        dir = a;
    } else {
        dir = path_plus(S(&repo->common_dir), "/hooks");
    }
    Str hook = path_plus(S(&dir), "/");
    str_append_cstr(&hook, name);
    str_free(&dir);
    int code = 0;
#if !defined(_WIN32)
    if (access(str_cstr(&hook), X_OK) != 0 || git_is_directory(str_cstr(&hook))) goto done;
#else
    if (!git_file_exists(str_cstr(&hook))) goto done;
#endif
    {
        StrView *argv = (StrView *)malloc((nargs + 2) * sizeof *argv);
        argv[0] = S(&hook);
        for (size_t i = 0; i < nargs; i++) argv[i + 1] = args[i];
        Str ifile = git_repo_index_file(repo);
        const StrView env[4] = {SV_LIT("GIT_INDEX_FILE"), S(&ifile), SV_LIT("GIT_EDITOR"), SV_LIT(":")};
        Str out = STR_INIT, err = STR_INIT;
        Str cwd = str_from(git_repo_is_bare(repo) ? S(&repo->git_dir) : S(&repo->work_tree));
        code = git_run_process(argv, nargs + 1, str_cstr(&cwd), env, 2, &out, &err, NULL);
        if (code == -1) {
            // No shebang (ENOEXEC): run it through the shell, as git does.
            StrView *sh = (StrView *)malloc((nargs + 3) * sizeof *sh);
            sh[0] = SV_LIT("/bin/sh");
            sh[1] = S(&hook);
            for (size_t i = 0; i < nargs; i++) sh[i + 2] = args[i];
            code = git_run_process(sh, nargs + 2, str_cstr(&cwd), env, 2, &out, &err, NULL);
            free(sh);
        }
        str_append(&o->err, S(&out));
        str_append(&o->err, S(&err));
        str_free(&out);
        str_free(&err);
        str_free(&cwd);
        str_free(&ifile);
        free(argv);
    }
done:
    str_free(&hook);
    return code;
}

// Appends the cleaned-up message.
static void cleanup_message(Str *out, StrView msg, StrView mode, char comment) {
    if (sv_eq_cstr(mode, "verbatim")) {
        str_append(out, msg);
        return;
    }
    const bool skip_comments = sv_eq_cstr(mode, "strip");
    const size_t start = out->len;
    int empties = 0;
    size_t pos = 0;
    while (pos < msg.len) {
        const size_t nl = sv_find_char(msg, '\n', pos);
        StrView line = nl == SV_NPOS ? sv_tail(msg, pos) : sv_make(msg.ptr + pos, nl - pos);
        pos = nl == SV_NPOS ? msg.len : nl + 1;
        if (skip_comments && line.len && line.ptr[0] == comment) continue;
        while (line.len && isspace((unsigned char)line.ptr[line.len - 1])) line.len--;
        if (line.len) {
            if (empties > 0 && out->len > start) str_push(out, '\n');
            empties = 0;
            str_append(out, line);
            str_push(out, '\n');
        } else {
            empties++;
        }
    }
}

static void stat_summary(GitRepo *repo, const GitOid *from_tree, const GitOid *to_tree, Str *out) {
    GitDiffPairs pairs = {NULL, 0, 0};
    git_diff_trees(repo, from_tree, to_tree, NULL, &pairs);
    if (git_config_get_bool(&repo->config, SV_LIT("diff.renames"), true)) git_detect_renames(repo, &pairs, 50);
    GitDiffOptions dopt;
    git_diff_options_init(&dopt);
    Str stat = STR_INIT;
    git_format_stat(repo, &pairs, &dopt, &stat);
    // last line is the summary
    if (stat.len) {
        const StrView s = sv_make(stat.ptr, stat.len - 1);
        const size_t nl = sv_rfind_char(s, '\n');
        str_append(out, nl == SV_NPOS ? s : sv_tail(s, nl + 1));
        str_push(out, '\n');
    }
    for (size_t i = 0; i < pairs.len; i++) {
        const GitDiffPair *p = &pairs.items[i];
        if (p->status == 'A') str_appendf(out, " create mode %06o %.*s\n", p->b.mode, SVF(p->b.path));
        else if (p->status == 'D') str_appendf(out, " delete mode %06o %.*s\n", p->a.mode, SVF(p->a.path));
        else if (p->status == 'R')
            str_appendf(out, " rename %.*s => %.*s (%d%%)\n", SVF(p->a.path), SVF(p->b.path), p->score);
        else if (p->a.mode != p->b.mode)
            str_appendf(out, " mode change %06o => %06o %.*s\n", p->a.mode, p->b.mode, SVF(p->b.path));
    }
    str_free(&stat);
    git_diff_pairs_free(&pairs);
}

// ------------------------------------------------------------ status text

static const char *status_label(char c) {
    switch (c) {
        case 'A': return "new file:   ";
        case 'M': return "modified:   ";
        case 'D': return "deleted:    ";
        case 'R': return "renamed:    ";
        case 'T': return "typechange: ";
        case 'C': return "copied:     ";
        default: return "unknown:    ";
    }
}

static void quoted(Str *out, StrView p) { git_quote_path(out, p, true, false); }

void git_long_status(GitRepo *repo, const GitStatusResult *st, Str *out) {
    const GitBranchInfo *b = &st->branch;
    if (b->detached) {
        str_append(out, SV_LIT("HEAD detached at "));
        git_repo_abbrev(repo, out, &b->head, -1);
        str_push(out, '\n');
    } else {
        str_appendf(out, "On branch %.*s\n", SVF(b->branch));
        if (b->unborn) {
            str_append(out, SV_LIT("\nNo commits yet\n\n"));
        } else if (b->has_upstream) {
            const StrView up = S(&b->upstream);
            if (b->gone) {
                str_appendf(out, "Your branch is based on '%.*s', but the upstream is gone.\n", SVF(up));
                str_append(out, SV_LIT("  (use \"git branch --unset-upstream\" to fixup)\n"));
            } else if (!b->ahead && !b->behind) {
                str_appendf(out, "Your branch is up to date with '%.*s'.\n", SVF(up));
            } else if (b->ahead && !b->behind) {
                str_appendf(out, "Your branch is ahead of '%.*s' by %d%s", SVF(up), b->ahead,
                            b->ahead == 1 ? " commit.\n" : " commits.\n");
                str_append(out, SV_LIT("  (use \"git push\" to publish your local commits)\n"));
            } else if (b->behind && !b->ahead) {
                str_appendf(out, "Your branch is behind '%.*s' by %d%s", SVF(up), b->behind,
                            b->behind == 1 ? " commit, and can be fast-forwarded.\n"
                                           : " commits, and can be fast-forwarded.\n");
                str_append(out, SV_LIT("  (use \"git pull\" to update your local branch)\n"));
            } else {
                str_appendf(out,
                            "Your branch and '%.*s' have diverged,\nand have %d and %d different commits each, "
                            "respectively.\n",
                            SVF(up), b->ahead, b->behind);
                str_append(out, SV_LIT("  (use \"git pull\" if you want to integrate the remote branch with yours)\n"));
            }
            str_push(out, '\n');
        }
    }
    const size_t n = st->changes.len;
    const GitStatusEntry **staged = (const GitStatusEntry **)malloc((n + 1) * sizeof *staged);
    const GitStatusEntry **unstaged = (const GitStatusEntry **)malloc((n + 1) * sizeof *unstaged);
    const GitStatusEntry **unmerged = (const GitStatusEntry **)malloc((n + 1) * sizeof *unmerged);
    size_t ns = 0, nu = 0, nm = 0;
    for (size_t i = 0; i < n; i++) {
        const GitStatusEntry *e = &st->changes.items[i];
        const bool um = (e->x == 'U' || e->y == 'U' || (e->x == 'A' && e->y == 'A') || (e->x == 'D' && e->y == 'D'));
        if (um) {
            unmerged[nm++] = e;
            continue;
        }
        if (e->x != ' ' && e->x != '?') staged[ns++] = e;
        if (e->y != ' ' && e->y != '?') unstaged[nu++] = e;
    }
    {
        Str mh = path_plus(S(&repo->git_dir), "/MERGE_HEAD");
        if (git_file_exists(str_cstr(&mh))) {
            if (nm)
                str_append(out, SV_LIT("You have unmerged paths.\n  (fix conflicts and run \"git commit\")\n"
                                       "  (use \"git merge --abort\" to abort the merge)\n\n"));
            else
                str_append(out, SV_LIT("All conflicts fixed but you are still merging.\n  (use \"git commit\" to conclude "
                                       "merge)\n\n"));
        }
        str_free(&mh);
    }
    if (ns) {
        str_append(out, SV_LIT("Changes to be committed:\n"));
        str_append_cstr(out, b->unborn ? "  (use \"git rm --cached <file>...\" to unstage)\n"
                                       : "  (use \"git restore --staged <file>...\" to unstage)\n");
        for (size_t i = 0; i < ns; i++) {
            const GitStatusEntry *e = staged[i];
            str_push(out, '\t');
            str_append_cstr(out, status_label(e->x));
            if (e->x == 'R') {
                quoted(out, S(&e->orig_path));
                str_append(out, SV_LIT(" -> "));
            }
            quoted(out, S(&e->path));
            str_push(out, '\n');
        }
        str_push(out, '\n');
    }
    if (nm) {
        bool del = false;
        for (size_t i = 0; i < nm; i++)
            if (unmerged[i]->x == 'D' || unmerged[i]->y == 'D') del = true;
        str_append_cstr(out, del ? "Unmerged paths:\n  (use \"git add/rm <file>...\" as appropriate to mark resolution)\n"
                                 : "Unmerged paths:\n  (use \"git add <file>...\" to mark resolution)\n");
        for (size_t i = 0; i < nm; i++) {
            const GitStatusEntry *e = unmerged[i];
            const char x = e->x, y = e->y;
            const char *how = (x == 'D' && y == 'D')   ? "both deleted:    "
                              : (x == 'A' && y == 'U') ? "added by us:     "
                              : (x == 'U' && y == 'D') ? "deleted by them: "
                              : (x == 'U' && y == 'A') ? "added by them:   "
                              : (x == 'D' && y == 'U') ? "deleted by us:   "
                              : (x == 'A' && y == 'A') ? "both added:      "
                                                       : "both modified:   ";
            str_push(out, '\t');
            str_append_cstr(out, how);
            quoted(out, S(&e->path));
            str_push(out, '\n');
        }
        str_push(out, '\n');
    }
    if (nu) {
        bool has_del = false, dirty_sub = false;
        for (size_t i = 0; i < nu; i++) {
            const GitStatusEntry *e = unstaged[i];
            if (e->y == 'D') has_del = true;
            if (e->submodule && e->sub_state.len == 4 && (e->sub_state.ptr[2] == 'M' || e->sub_state.ptr[3] == 'U'))
                dirty_sub = true;
        }
        str_append(out, SV_LIT("Changes not staged for commit:\n"));
        str_append_cstr(out, has_del ? "  (use \"git add/rm <file>...\" to update what will be committed)\n"
                                     : "  (use \"git add <file>...\" to update what will be committed)\n");
        str_append(out, SV_LIT("  (use \"git restore <file>...\" to discard changes in working directory)\n"));
        if (dirty_sub) str_append(out, SV_LIT("  (commit or discard the untracked or modified content in submodules)\n"));
        for (size_t i = 0; i < nu; i++) {
            const GitStatusEntry *e = unstaged[i];
            str_push(out, '\t');
            str_append_cstr(out, status_label(e->y));
            quoted(out, S(&e->path));
            if (e->submodule && e->sub_state.len == 4) {
                const char *what[3];
                size_t nw = 0;
                if (e->sub_state.ptr[1] == 'C') what[nw++] = "new commits";
                if (e->sub_state.ptr[2] == 'M') what[nw++] = "modified content";
                if (e->sub_state.ptr[3] == 'U') what[nw++] = "untracked content";
                if (nw) {
                    str_append(out, SV_LIT(" ("));
                    for (size_t k = 0; k < nw; k++) {
                        if (k) str_append(out, SV_LIT(", "));
                        str_append_cstr(out, what[k]);
                    }
                    str_push(out, ')');
                }
            }
            str_push(out, '\n');
        }
        str_push(out, '\n');
    }
    if (st->untracked.len) {
        str_append(out, SV_LIT("Untracked files:\n  (use \"git add <file>...\" to include in what will be committed)\n"));
        for (size_t i = 0; i < st->untracked.len; i++) {
            str_push(out, '\t');
            quoted(out, S(&st->untracked.items[i]));
            str_push(out, '\n');
        }
        str_push(out, '\n');
    }
    if (!ns) {
        if (nu || nm) str_append(out, SV_LIT("no changes added to commit (use \"git add\" and/or \"git commit -a\")\n"));
        else if (st->untracked.len)
            str_append(out, SV_LIT("nothing added to commit but untracked files present (use \"git add\" to track)\n"));
        else if (b->unborn) str_append(out, SV_LIT("nothing to commit (create/copy files and use \"git add\" to track)\n"));
        else str_append(out, SV_LIT("nothing to commit, working tree clean\n"));
    }
    free(staged);
    free(unstaged);
    free(unmerged);
}

// ------------------------------------------------------------ add / rm / reset

static bool load_index_or_fatal(GitRepo *repo, GitIndex *idx, GitOut *o) {
    Str ifile = git_repo_index_file(repo), err = STR_INIT;
    const bool ok = git_index_load(idx, str_cstr(&ifile), &err);
    if (!ok) fatal_err(o, &err);
    str_free(&ifile);
    str_free(&err);
    return ok;
}

static bool save_index_or_fatal(GitRepo *repo, GitIndex *idx, GitOut *o) {
    Str ifile = git_repo_index_file(repo), err = STR_INIT;
    const bool ok = git_index_save(idx, str_cstr(&ifile), &err);
    if (!ok) fatal_err(o, &err);
    str_free(&ifile);
    str_free(&err);
    return ok;
}

// Puts a copy of `e` (the index takes the copy).
static void put_copy(GitIndex *idx, const GitIndexEntry *e) {
    GitIndexEntry c;
    memset(&c, 0, sizeof c);
    git_index_entry_copy(&c, e);
    git_index_put(idx, &c);
    str_free(&c.path);
}

typedef struct IndexEntries {
    GitIndexEntry *items;
    size_t len, cap;
} IndexEntries;

static void entries_free(IndexEntries *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].path);
    array_free(l);
}

int git_op_add(GitRepo *repo, bool all, const StrList *paths_in, bool force, GitOut *o) {
    if (git_repo_is_bare(repo)) {
        str_append(&o->err, SV_LIT("fatal: this operation must be run in a work tree\n"));
        return 128;
    }
    StrList paths = STRLIST_INIT;
    normalize_paths(repo, paths_in, &paths);
    if (paths.len == 0 && !all) {
        str_append(&o->err, SV_LIT("Nothing specified, nothing added.\n"));
        strlist_free(&paths);
        return 0;
    }
    const StrList *spec = &paths;  // (all with no paths: the empty spec)
    GitIndex idx;
    git_index_init(&idx);
    Str err = STR_INIT;
    GitIgnoreMatcher *ign = NULL;
    StrList ignored_named = STRLIST_INIT, removed = STRLIST_INIT, conflicted = STRLIST_INIT, untracked = STRLIST_INIT;
    IndexEntries updated = {NULL, 0, 0};
    int rc = 0;
    if (!load_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    ign = git_ignore_new(repo);
    // Explicitly named paths: must exist (on disk or in the index); ignored ones need -f.
    for (size_t pi = 0; pi < paths.len; pi++) {
        const StrView p = S(&paths.items[pi]);
        if (p.len == 0) continue;
        Str abs = wt_path(repo, p);
        GitFileStat st;
        const bool on_disk = git_lstat(str_cstr(&abs), &st);
        str_free(&abs);
        bool in_index = false;
        const size_t i = git_index_lower_bound(&idx, p);
        if (i < idx.len) {
            const StrView ip = S(&idx.items[i].path);
            if (sv_eq(ip, p) || (ip.len > p.len && sv_starts_with(ip, p) && ip.ptr[p.len] == '/')) in_index = true;
        }
        if (!on_disk && !in_index) {
            str_appendf(&o->err, "fatal: pathspec '%.*s' did not match any files\n", SVF(p));
            rc = 128;
            goto done;
        }
        if (on_disk && !in_index && !force && git_ignore_is_ignored(ign, p, st.is_dir)) strlist_push(&ignored_named, p);
    }
    if (ignored_named.len) {
        str_append(&o->err, SV_LIT("The following paths are ignored by one of your .gitignore files:\n"));
        for (size_t i = 0; i < ignored_named.len; i++) str_appendf(&o->err, "%.*s\n", SVF(ignored_named.items[i]));
        str_append(&o->err, SV_LIT("hint: Use -f if you really want to add them.\n"
                                   "hint: Disable this message with \"git config set advice.addIgnoredFile false\"\n"));
        rc = 1;
        goto done;
    }
    // Tracked: update modified, drop deleted, resolve conflicts.
    for (size_t k = 0; k < idx.len; k++) {
        const GitIndexEntry *e = &idx.items[k];
        if (!git_pathspec_match(spec, S(&e->path), false)) continue;
        if (git_index_entry_skip_worktree(e) || git_index_entry_assume_valid(e)) continue;
        if (git_index_entry_stage(e)) {
            strlist_push(&conflicted, S(&e->path));
            continue;
        }
        Str abs = wt_path(repo, S(&e->path));
        GitFileStat st;
        const bool exists = git_lstat(str_cstr(&abs), &st);
        str_free(&abs);
        if (!exists || (st.is_dir && (e->mode & 0170000) != 0160000)) {
            strlist_push(&removed, S(&e->path));
            continue;
        }
        const bool racy = !idx.loaded_from_file || e->mtime_s >= (uint32_t)idx.file_mtime_s;
        if ((e->mode & 0170000) != 0160000 && git_stat_matches(e, &st, &repo->config) && !racy &&
            git_mode_from_stat(&st, &repo->config, e->mode) == e->mode && !git_index_entry_intent_to_add(e))
            continue;
        GitIndexEntry ne;
        memset(&ne, 0, sizeof ne);
        if (!entry_from_worktree(repo, S(&e->path), e, &ne, true, &err)) {
            str_free(&ne.path);
            str_appendf(&o->err, "%.*s\n", SVF(err));
            rc = 128;
            goto done;
        }
        array_push(&updated, ne);
    }
    strset_finish(&conflicted);
    for (size_t k = 0; k < conflicted.len; k++) {
        const StrView p = S(&conflicted.items[k]);
        Str abs = wt_path(repo, p);
        GitFileStat st;
        const bool exists = git_lstat(str_cstr(&abs), &st);
        str_free(&abs);
        if (!exists) {
            strlist_push(&removed, p);
            continue;
        }
        GitIndexEntry ne;
        memset(&ne, 0, sizeof ne);
        if (!entry_from_worktree(repo, p, NULL, &ne, true, &err)) {
            str_free(&ne.path);
            str_appendf(&o->err, "%.*s\n", SVF(err));
            rc = 128;
            goto done;
        }
        array_push(&updated, ne);
    }
    for (size_t k = 0; k < removed.len; k++) git_index_remove(&idx, S(&removed.items[k]));
    for (size_t k = 0; k < updated.len; k++) put_copy(&idx, &updated.items[k]);
    // Untracked files.
    git_list_untracked(repo, &idx, true, false, spec, &untracked, NULL, NULL);
    if (force) {
        // -f also adds ignored files under the named paths.
        StrList ign_list = STRLIST_INIT, dummy = STRLIST_INIT;
        git_list_untracked(repo, &idx, true, true, spec, &dummy, &ign_list, NULL);
        for (size_t k = 0; k < ign_list.len; k++) strlist_push(&untracked, S(&ign_list.items[k]));
        strlist_free(&ign_list);
        strlist_free(&dummy);
    }
    for (size_t k = 0; k < untracked.len; k++) {
        StrView p = S(&untracked.items[k]);
        const bool dir = p.len && p.ptr[p.len - 1] == '/';
        if (dir) p.len--;
        if (dir && force) {
            // An ignored directory named with -f: add everything inside.
            StrList stack = STRLIST_INIT;
            strlist_push(&stack, p);
            while (stack.len) {
                Str d = stack.items[--stack.len];
                GitDirEntries ents = {NULL, 0, 0};
                Str dabs = wt_path(repo, S(&d));
                git_list_dir(str_cstr(&dabs), &ents);
                str_free(&dabs);
                for (size_t q = 0; q < ents.len; q++) {
                    const GitDirEntry *de = &ents.items[q];
                    Str rel = str_from(S(&d));
                    str_push(&rel, '/');
                    str_append(&rel, S(&de->name));
                    if (de->kind == GIT_DIRENT_DIR) {
                        if (!sv_eq_cstr(S(&de->name), ".git")) strlist_push(&stack, S(&rel));
                    } else {
                        GitIndexEntry ne;
                        memset(&ne, 0, sizeof ne);
                        if (entry_from_worktree(repo, S(&rel), NULL, &ne, true, &err)) git_index_put(&idx, &ne);
                        str_free(&ne.path);
                    }
                    str_free(&rel);
                }
                git_dir_entries_free(&ents);
                str_free(&d);
            }
            strlist_free(&stack);
            continue;
        }
        GitIndexEntry ne;
        memset(&ne, 0, sizeof ne);
        if (!entry_from_worktree(repo, p, NULL, &ne, true, &err)) {
            str_free(&ne.path);
            str_appendf(&o->err, "%.*s\n", SVF(err));
            rc = 128;
            goto done;
        }
        if (dir) str_appendf(&o->err, "warning: adding embedded git repository: %.*s\n", SVF(p));
        git_index_put(&idx, &ne);
        str_free(&ne.path);
    }
    if (!save_index_or_fatal(repo, &idx, o)) rc = 128;
done:
    git_ignore_free(ign);
    entries_free(&updated);
    strlist_free(&paths);
    strlist_free(&ignored_named);
    strlist_free(&removed);
    strlist_free(&conflicted);
    strlist_free(&untracked);
    git_index_free(&idx);
    str_free(&err);
    return rc;
}

int git_op_rm(GitRepo *repo, bool cached, bool recursive, bool force, const StrList *paths_in, GitOut *o) {
    GitIndex idx;
    git_index_init(&idx);
    StrList targets = STRLIST_INIT;
    int rc = 0;
    if (!load_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    for (size_t pi = 0; paths_in && pi < paths_in->len; pi++) {
        Str j = path_plus_sv(S(&repo->prefix), S(&paths_in->items[pi]));
        Str p = git_normalize_path(S(&j));
        str_free(&j);
        bool matched = false;
        for (size_t k = 0; k < idx.len; k++) {
            const StrView ep = S(&idx.items[k].path);
            if (sv_eq(ep, S(&p))) {
                matched = true;
                strlist_push(&targets, ep);
            } else if (ep.len > p.len && sv_starts_with(ep, S(&p)) && ep.ptr[p.len] == '/') {
                if (!recursive) {
                    str_appendf(&o->err, "fatal: not removing '%.*s' recursively without -r\n", SVF(p));
                    str_free(&p);
                    rc = 128;
                    goto done;
                }
                matched = true;
                strlist_push(&targets, ep);
            }
        }
        if (!matched) {
            str_appendf(&o->err, "fatal: pathspec '%.*s' did not match any files\n", SVF(p));
            str_free(&p);
            rc = 128;
            goto done;
        }
        str_free(&p);
    }
    if (!force && !cached) {
        for (size_t k = 0; k < targets.len; k++) {
            const long i = git_index_find(&idx, S(&targets.items[k]), 0);
            if (i < 0) continue;
            if (!worktree_up_to_date(repo, &idx, &idx.items[i])) {
                str_appendf(&o->err,
                            "error: the following file has local modifications:\n    %.*s\n(use --cached to keep the "
                            "file, or -f to force removal)\n",
                            SVF(targets.items[k]));
                rc = 1;
                goto done;
            }
        }
    }
    strset_finish(&targets);
    for (size_t k = 0; k < targets.len; k++) {
        const StrView p = S(&targets.items[k]);
        git_index_remove(&idx, p);
        str_appendf(&o->out, "rm '%.*s'\n", SVF(p));
        if (!cached) remove_from_worktree(repo, p);
    }
    if (!save_index_or_fatal(repo, &idx, o)) rc = 128;
done:
    strlist_free(&targets);
    git_index_free(&idx);
    return rc;
}

static void unstaged_after_reset(GitRepo *repo, const GitIndex *idx, GitOut *o) {
    GitDiffPairs wt = {NULL, 0, 0};
    git_diff_index_worktree(repo, idx, NULL, &wt);
    if (wt.len) {
        str_append(&o->out, SV_LIT("Unstaged changes after reset:\n"));
        for (size_t i = 0; i < wt.len; i++) str_appendf(&o->out, "%c\t%.*s\n", wt.items[i].status, SVF(wt.items[i].a.path));
    }
    git_diff_pairs_free(&wt);
}

int git_op_reset(GitRepo *repo, StrView rev, const StrList *paths_in, bool hard, GitOut *o) {
    GitIndex idx;
    git_index_init(&idx);
    Str err = STR_INIT;
    GitTreeEntries tree = {NULL, 0, 0};
    StrList paths = STRLIST_INIT;
    int rc = 0;
    if (!load_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    GitOid target;
    memset(&target, 0, sizeof target);
    bool have_target = true;
    if (!git_repo_rev_parse(repo, rev.len == 0 ? SV_LIT("HEAD") : rev, &target, &err)) {
        if (rev.len == 0 || sv_eq_cstr(rev, "HEAD")) {
            have_target = false;  // unborn: reset to the empty tree
        } else {
            str_appendf(&o->err, "%.*s\n", SVF(err));
            rc = 128;
            goto done;
        }
    }
    if (have_target && !commit_tree_map(repo, &target, &tree)) {
        str_appendf(&o->err, "fatal: Could not parse object '%.*s'.\n", SVF(rev));
        rc = 128;
        goto done;
    }
    normalize_paths(repo, paths_in, &paths);
    if (paths.len == 0) {
        GitIndex old;
        index_copy(&old, &idx);
        IndexEntries fresh = {NULL, 0, 0};
        for (size_t k = 0; k < tree.len; k++) {
            const GitTreeEntry *t = &tree.items[k];
            const StrView path = S(&t->name);
            GitIndexEntry e = entry_from_tree(t, path);
            const long i = git_index_find(&old, path, 0);
            if (i >= 0 && git_oid_eq(&old.items[i].oid, &t->oid) && old.items[i].mode == t->mode) {
                git_index_entry_copy(&e, &old.items[i]);  // keep the stat data
                e.flags &= (uint16_t)~0x3000;
            }
            array_push(&fresh, e);
        }
        if (hard) {
            for (size_t k = 0; k < old.len; k++)
                if (!git_tree_map_find(&tree, S(&old.items[k].path))) remove_from_worktree(repo, S(&old.items[k].path));
            for (size_t k = 0; k < fresh.len; k++) {
                GitIndexEntry *e = &fresh.items[k];
                const long i = git_index_find(&old, S(&e->path), 0);
                bool clean = i >= 0 && git_oid_eq(&old.items[i].oid, &e->oid) &&
                             worktree_up_to_date(repo, &old, &old.items[i]);
                if (clean) {
                    Str abs = wt_path(repo, S(&e->path));
                    clean = git_file_exists(str_cstr(&abs));
                    str_free(&abs);
                }
                if (!clean) {
                    if (!write_to_worktree(repo, S(&e->path), e->mode, &e->oid, &err)) {
                        str_appendf(&o->err, "%.*s\n", SVF(err));
                        entries_free(&fresh);
                        git_index_free(&old);
                        rc = 128;
                        goto done;
                    }
                    refresh_entry_stat(repo, e);
                }
            }
        }
        // idx.entries = fresh
        for (size_t k = 0; k < idx.len; k++) str_free(&idx.items[k].path);
        array_free(&idx);
        idx.items = fresh.items;
        idx.len = fresh.len;
        idx.cap = fresh.cap;
        git_index_free(&old);
        if (!save_index_or_fatal(repo, &idx, o)) {
            rc = 128;
            goto done;
        }
        if (hard) {
            if (have_target) {
                str_append(&o->out, SV_LIT("HEAD is now at "));
                oneline_of(repo, &target, &o->out);
                str_push(&o->out, '\n');
            }
        } else {
            // "Unstaged changes after reset:" listing, like git.
            unstaged_after_reset(repo, &idx, o);
        }
        goto done;
    }
    {
        // Path-limited: index entries under the paths follow the target tree.
        StrList drop = STRLIST_INIT;
        for (size_t k = 0; k < idx.len; k++) {
            const StrView p = S(&idx.items[k].path);
            if (git_pathspec_match(&paths, p, false) && !git_tree_map_find(&tree, p)) strlist_push(&drop, p);
        }
        for (size_t k = 0; k < drop.len; k++) git_index_remove(&idx, S(&drop.items[k]));
        strlist_free(&drop);
    }
    for (size_t k = 0; k < tree.len; k++) {
        const GitTreeEntry *t = &tree.items[k];
        const StrView path = S(&t->name);
        if (!git_pathspec_match(&paths, path, false)) continue;
        const long i = git_index_find(&idx, path, 0);
        if (i >= 0 && git_oid_eq(&idx.items[i].oid, &t->oid) && idx.items[i].mode == t->mode) continue;
        GitIndexEntry e = entry_from_tree(t, path);
        git_index_put(&idx, &e);
        str_free(&e.path);
    }
    if (!save_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    unstaged_after_reset(repo, &idx, o);
done:
    strlist_free(&paths);
    git_tree_entries_free(&tree);
    git_index_free(&idx);
    str_free(&err);
    return rc;
}

// ------------------------------------------------------------ commit

void git_commit_options_init(GitCommitOptions *co) {
    memset(co, 0, sizeof *co);
    co->cleanup = str_from_cstr("default");
}

void git_commit_options_free(GitCommitOptions *co) {
    str_free(&co->message);
    str_free(&co->message_file);
    str_free(&co->cleanup);
}

int git_op_commit(GitRepo *repo, const GitCommitOptions *co, GitOut *o) {
    Str err = STR_INIT, msg = STR_INIT, editmsg = STR_INIT, subject = STR_INIT, reflog = STR_INIT, branch = STR_INIT;
    GitIndex idx;
    git_index_init(&idx);
    GitSignature author, committer;
    memset(&author, 0, sizeof author);
    memset(&committer, 0, sizeof committer);
    GitCommit hcommit, c;
    git_commit_init(&hcommit);
    git_commit_init(&c);
    int rc = 0;
    const StrView cleanup_opt = S(&co->cleanup);
    if (co->all) {
        // -a: stage modifications and deletions of tracked files only.
        GitIndex aidx;
        git_index_init(&aidx);
        Str ifile = git_repo_index_file(repo);
        git_index_load(&aidx, str_cstr(&ifile), NULL);
        GitDiffPairs wt = {NULL, 0, 0};
        git_diff_index_worktree(repo, &aidx, NULL, &wt);
        for (size_t k = 0; k < wt.len; k++) {
            const GitDiffPair *p = &wt.items[k];
            if (p->status == 'D') {
                git_index_remove(&aidx, S(&p->a.path));
            } else {
                const long i = git_index_find(&aidx, S(&p->a.path), 0);
                GitIndexEntry ne;
                memset(&ne, 0, sizeof ne);
                GitIndexEntry existing;
                memset(&existing, 0, sizeof existing);
                if (i >= 0) git_index_entry_copy(&existing, &aidx.items[i]);
                if (entry_from_worktree(repo, S(&p->a.path), i >= 0 ? &existing : NULL, &ne, true, &err))
                    git_index_put(&aidx, &ne);
                str_free(&ne.path);
                str_free(&existing.path);
            }
        }
        git_diff_pairs_free(&wt);
        const bool saved = git_index_save(&aidx, str_cstr(&ifile), &err);
        git_index_free(&aidx);
        str_free(&ifile);
        if (!saved) {
            fatal_err(o, &err);
            rc = 128;
            goto done;
        }
    }
    if (!load_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    if (git_index_has_conflicts(&idx)) {
        str_append(&o->err, SV_LIT("error: Committing is not possible because you have unmerged files.\n"
                                   "hint: Fix them up in the work tree, and then use 'git add/rm <file>'\n"
                                   "hint: as appropriate to mark resolution and make a commit.\n"
                                   "fatal: Exiting because of an unresolved conflict.\n"));
        rc = 128;
        goto done;
    }
    if (!git_repo_ident(repo, false, &author, &err) || !git_repo_ident(repo, true, &committer, &err)) {
        str_appendf(&o->err, "%.*s\n", SVF(err));
        rc = 128;
        goto done;
    }
    GitOid head;
    memset(&head, 0, sizeof head);
    const bool has_head = head_commit(repo, &head);
    if (has_head && !git_repo_read_commit(repo, &head, &hcommit)) {
        str_append(&o->err, SV_LIT("fatal: could not parse HEAD commit\n"));
        rc = 128;
        goto done;
    }
    if (co->amend && !has_head) {
        str_append(&o->err, SV_LIT("fatal: You have nothing to amend.\n"));
        rc = 128;
        goto done;
    }
    GitOid tree;
    if (!git_write_tree_from_index(repo, &idx, &tree, &err)) {
        str_appendf(&o->err, "%.*s\nfatal: Error building trees\n", SVF(err));
        rc = 128;
        goto done;
    }
    if (!co->amend && !co->allow_empty) {
        const GitOid head_tree = has_head ? hcommit.tree : git_hash_object(GIT_OBJ_TREE, SV_LIT(""));
        if (git_oid_eq(&tree, &head_tree)) {
            GitStatusOptions so;
            git_status_options_init(&so);
            GitStatusResult sr;
            git_status_result_init(&sr);
            git_status(repo, &so, &sr, &err, NULL);
            git_long_status(repo, &sr, &o->out);
            git_status_result_free(&sr);
            git_status_options_free(&so);
            rc = 1;
            goto done;
        }
    }
    if (!co->no_verify) {
        if (run_hook(repo, "pre-commit", NULL, 0, o) != 0) {
            rc = 1;
            goto done;
        }
        // The hook may have changed the index.
        if (!load_index_or_fatal(repo, &idx, o)) {
            rc = 128;
            goto done;
        }
        if (!git_write_tree_from_index(repo, &idx, &tree, &err)) {
            str_appendf(&o->err, "%.*s\nfatal: Error building trees\n", SVF(err));
            rc = 128;
            goto done;
        }
    }
    Str base = git_join_path(S(&repo->work_tree), S(&repo->prefix));
    if (co->have_message) {
        str_set(&msg, S(&co->message));
        if (msg.len && msg.ptr[msg.len - 1] != '\n') str_push(&msg, '\n');
    } else if (co->message_file.len) {
        Str path = sv_eq_cstr(S(&co->message_file), "-") ? str_from(SV_LIT("")) : git_absolute_path(S(&co->message_file), S(&base));
        const bool read = path.len && git_read_file(str_cstr(&path), &msg);
        str_free(&path);
        if (!read) {
            str_appendf(&o->err, "fatal: could not read log file '%.*s'\n", SVF(co->message_file));
            str_free(&base);
            rc = 128;
            goto done;
        }
    } else {
        str_append(&o->err, SV_LIT("error: no commit message given (mep's in-house commit needs -m or -F)\n"));
        str_free(&base);
        rc = 1;
        goto done;
    }
    editmsg = path_plus(S(&repo->git_dir), "/COMMIT_EDITMSG");
    {
        Str mf = git_absolute_path(S(&co->message_file), S(&base));
        const bool verbatim = sv_eq_cstr(cleanup_opt, "verbatim");
        if (!sv_eq(S(&mf), S(&editmsg)) || co->have_message) {
            Str text = STR_INIT;
            if (verbatim) str_append(&text, S(&msg));
            else cleanup_message(&text, S(&msg), SV_LIT("whitespace"), '#');
            git_write_file(str_cstr(&editmsg), S(&text), false);
            str_free(&text);
        } else if (!verbatim) {
            Str text = STR_INIT;
            cleanup_message(&text, S(&msg), SV_LIT("whitespace"), '#');
            git_write_file(str_cstr(&editmsg), S(&text), false);
            str_free(&text);
        }
        str_free(&mf);
    }
    str_free(&base);
    {
        const StrView pargs[2] = {S(&editmsg), SV_LIT("message")};
        if (run_hook(repo, "prepare-commit-msg", pargs, 2, o) != 0) {
            rc = 1;
            goto done;
        }
        const StrView cargs[1] = {S(&editmsg)};
        if (!co->no_verify && run_hook(repo, "commit-msg", cargs, 1, o) != 0) {
            rc = 1;
            goto done;
        }
    }
    git_read_file(str_cstr(&editmsg), &msg);
    {
        StrView cleanup = cleanup_opt;
        if (sv_eq_cstr(cleanup, "default")) cleanup = SV_LIT("whitespace");
        char comment = '#';
        const Str *cc = git_config_get(&repo->config, SV_LIT("core.commentchar"));
        if (cc && cc->len == 1) comment = cc->ptr[0];
        Str cleaned = STR_INIT;
        cleanup_message(&cleaned, S(&msg), cleanup, comment);
        str_free(&msg);
        msg = cleaned;
    }
    if (git_trim(S(&msg)).len == 0) {
        str_append(&o->err, SV_LIT("Aborting commit due to empty commit message.\n"));
        rc = 1;
        goto done;
    }
    c.tree = tree;
    if (co->amend) {
        for (size_t k = 0; k < hcommit.parents.len; k++) array_push(&c.parents, hcommit.parents.items[k]);
        git_signature_copy(&c.author, &hcommit.author);
    } else {
        if (has_head) array_push(&c.parents, head);
        git_signature_copy(&c.author, &author);
    }
    git_signature_copy(&c.committer, &committer);
    str_set(&c.message, S(&msg));
    GitOid new_oid;
    {
        Str data = STR_INIT;
        git_serialize_commit(&data, &c);
        const bool wrote = git_repo_write(repo, GIT_OBJ_COMMIT, S(&data), &new_oid, &err);
        str_free(&data);
        if (!wrote) {
            str_appendf(&o->err, "error: %.*s\n", SVF(err));
            rc = 128;
            goto done;
        }
    }
    git_commit_subject(&subject, S(&msg));
    str_append_cstr(&reflog, co->amend ? "commit (amend): " : (has_head ? "commit: " : "commit (initial): "));
    str_append(&reflog, S(&subject));
    {
        GitOid expected;
        memset(&expected, 0, sizeof expected);
        if (has_head) expected = head;
        if (!git_repo_update_ref(repo, SV_LIT("HEAD"), &new_oid, S(&reflog), &err, &expected, false)) {
            fatal_err(o, &err);
            rc = 128;
            goto done;
        }
    }
    run_hook(repo, "post-commit", NULL, 0, o);
    branch_short(repo, &branch);
    if (branch.len == 0) str_set(&branch, SV_LIT("detached HEAD"));
    str_appendf(&o->out, "[%.*s%s ", SVF(branch), c.parents.len == 0 ? " (root-commit)" : "");
    git_repo_abbrev(repo, &o->out, &new_oid, -1);
    str_appendf(&o->out, "] %.*s\n", SVF(subject));
    {
        GitOid parent_tree;
        memset(&parent_tree, 0, sizeof parent_tree);
        if (c.parents.len) {
            GitCommit pc;
            git_commit_init(&pc);
            if (git_repo_read_commit(repo, &c.parents.items[0], &pc)) parent_tree = pc.tree;
            git_commit_free(&pc);
        }
        stat_summary(repo, &parent_tree, &tree, &o->out);
    }
done:
    git_commit_free(&hcommit);
    git_commit_free(&c);
    git_signature_free(&author);
    git_signature_free(&committer);
    git_index_free(&idx);
    str_free(&err);
    str_free(&msg);
    str_free(&editmsg);
    str_free(&subject);
    str_free(&reflog);
    str_free(&branch);
    return rc;
}

// ------------------------------------------------------------ branches

static bool valid_branch_name(StrView n) {
    if (n.len == 0 || n.ptr[0] == '-' || sv_eq_cstr(n, "HEAD") || sv_find(n, SV_LIT(".."), 0) != SV_NPOS ||
        sv_ends_with(n, SV_LIT(".lock")) || sv_ends_with(n, SV_LIT("/")) || sv_ends_with(n, SV_LIT(".")) ||
        sv_find(n, SV_LIT("@{"), 0) != SV_NPOS || sv_find(n, SV_LIT("//"), 0) != SV_NPOS)
        return false;
    for (size_t i = 0; i < n.len; i++) {
        const unsigned char c = (unsigned char)n.ptr[i];
        if (c < 0x20 || c == 0x7f || c == ' ' || c == '~' || c == '^' || c == ':' || c == '?' || c == '*' || c == '[' ||
            c == '\\')
            return false;
    }
    if (n.ptr[0] == '/' || sv_find(n, SV_LIT("/."), 0) != SV_NPOS || n.ptr[0] == '.') return false;
    return true;
}

// The ref a HEAD file names ("" for a detached or missing one); replaces `out`.
static void head_of(const char *file, Str *out) {
    Str t = STR_INIT;
    str_clear(out);
    if (git_read_file(file, &t)) {
        const StrView v = git_trim(S(&t));
        if (sv_starts_with(v, SV_LIT("ref: "))) str_set(out, sv_tail(v, 5));
    }
    str_free(&t);
}

// Every worktree's checked-out branch: refs[i] is checked out at paths[i].
static void checked_out_branches(GitRepo *repo, StrList *refs, StrList *paths) {
    Str r = STR_INIT;
    {
        Str f = path_plus(S(&repo->common_dir), "/HEAD");
        head_of(str_cstr(&f), &r);
        str_free(&f);
        if (r.len) {
            Str main = git_repo_main_work_tree(repo);
            strlist_push(refs, S(&r));
            strlist_push(paths, S(&main));
            str_free(&main);
        }
    }
    GitDirEntries ents = {NULL, 0, 0};
    Str wdir = path_plus(S(&repo->common_dir), "/worktrees");
    git_list_dir(str_cstr(&wdir), &ents);
    for (size_t i = 0; i < ents.len; i++) {
        Str admin = path_plus(S(&wdir), "/");
        str_append(&admin, S(&ents.items[i].name));
        Str hf = path_plus(S(&admin), "/HEAD"), gf = path_plus(S(&admin), "/gitdir"), gd = STR_INIT;
        head_of(str_cstr(&hf), &r);
        git_read_file(str_cstr(&gf), &gd);
        if (r.len) {
            Str dn = git_dir_name(git_trim(S(&gd)));
            strlist_push(refs, S(&r));
            strlist_push(paths, S(&dn));
            str_free(&dn);
        }
        str_free(&admin);
        str_free(&hf);
        str_free(&gf);
        str_free(&gd);
    }
    git_dir_entries_free(&ents);
    str_free(&wdir);
    str_free(&r);
}

int git_op_branch_create(GitRepo *repo, StrView name, StrView start, bool force, GitOut *o) {
    if (!valid_branch_name(name)) {
        str_appendf(&o->err, "fatal: '%.*s' is not a valid branch name\n", SVF(name));
        return 128;
    }
    Str ref = path_plus_sv(SV_LIT("refs/heads/"), name), err = STR_INIT, msg = STR_INIT;
    int rc = 0;
    if (git_repo_ref_exists(repo, S(&ref)) && !force) {
        str_appendf(&o->err, "fatal: a branch named '%.*s' already exists\n", SVF(name));
        rc = 128;
        goto done;
    }
    GitOid at, commit;
    const StrView from = start.len == 0 ? SV_LIT("HEAD") : start;
    if (!git_repo_rev_parse(repo, from, &at, &err) || !git_repo_peel_to_commit(repo, &at, &commit)) {
        str_appendf(&o->err, "fatal: not a valid object name: '%.*s'\n", SVF(from));
        rc = 128;
        goto done;
    }
    msg = path_plus_sv(SV_LIT("branch: Created from "), from);
    if (!git_repo_update_ref(repo, S(&ref), &commit, S(&msg), &err, NULL, false)) {
        fatal_err(o, &err);
        rc = 128;
    }
done:
    str_free(&ref);
    str_free(&err);
    str_free(&msg);
    return rc;
}

int git_op_branch_delete(GitRepo *repo, const StrList *names, bool force, GitOut *o) {
    (void)force;  // -D: no merged check
    int code = 0;
    for (size_t ni = 0; names && ni < names->len; ni++) {
        const StrView name = S(&names->items[ni]);
        Str ref = path_plus_sv(SV_LIT("refs/heads/"), name);
        GitOid oid;
        if (!git_repo_resolve(repo, S(&ref), &oid, NULL)) {
            str_appendf(&o->err, "error: branch '%.*s' not found\n", SVF(name));
            code = 1;
            str_free(&ref);
            continue;
        }
        bool used = false;
        StrList refs = STRLIST_INIT, paths = STRLIST_INIT;
        checked_out_branches(repo, &refs, &paths);
        for (size_t k = 0; k < refs.len; k++) {
            if (sv_eq(S(&refs.items[k]), S(&ref))) {
                str_appendf(&o->err, "error: cannot delete branch '%.*s' used by worktree at '%.*s'\n", SVF(name),
                            SVF(paths.items[k]));
                used = true;
                break;
            }
        }
        strlist_free(&refs);
        strlist_free(&paths);
        if (used) {
            code = 1;
            str_free(&ref);
            continue;
        }
        Str err = STR_INIT;
        if (!git_repo_delete_ref(repo, S(&ref), &err)) {
            str_appendf(&o->err, "error: %.*s\n", SVF(err));
            code = 1;
            str_free(&err);
            str_free(&ref);
            continue;
        }
        str_free(&err);
        Str cfg = path_plus(S(&repo->common_dir), "/config");
        git_config_remove_section(str_cstr(&cfg), SV_LIT("branch"), name);
        str_free(&cfg);
        str_appendf(&o->out, "Deleted branch %.*s (was ", SVF(name));
        git_repo_abbrev(repo, &o->out, &oid, -1);
        str_append(&o->out, SV_LIT(").\n"));
        str_free(&ref);
    }
    return code;
}

// ------------------------------------------------------------ checkout

static int switch_to(GitRepo *repo, const GitOid *commit, StrView new_head_ref, StrView reflog_target, const char *op,
                     GitOut *o) {
    GitIndex idx;
    git_index_init(&idx);
    Str err = STR_INIT, old_desc = STR_INIT, msg = STR_INIT;
    GitTreeEntries old_tree = {NULL, 0, 0}, new_tree = {NULL, 0, 0};
    int rc = 0;
    if (!load_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    GitOid head;
    memset(&head, 0, sizeof head);
    const bool has_head = head_commit(repo, &head);
    if (has_head) commit_tree_map(repo, &head, &old_tree);
    if (!commit_tree_map(repo, commit, &new_tree)) {
        str_append(&o->err, SV_LIT("fatal: reference is not a tree\n"));
        rc = 128;
        goto done;
    }
    if (!switch_trees(repo, &idx, &old_tree, &new_tree, op, o)) {
        rc = 1;
        goto done;
    }
    if (!save_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    branch_short(repo, &old_desc);
    if (old_desc.len == 0) {
        if (has_head) git_oid_append_hex(&old_desc, &head);
        else str_set(&old_desc, SV_LIT("(invalid)"));
    }
    str_appendf(&msg, "checkout: moving from %.*s to %.*s", SVF(old_desc), SVF(reflog_target));
    if (new_head_ref.len) {
        if (!git_repo_set_symbolic_ref(repo, SV_LIT("HEAD"), new_head_ref, S(&msg), &err)) {
            fatal_err(o, &err);
            rc = 128;
            goto done;
        }
    } else {
        // Detach: HEAD holds the commit itself.
        Str head_file = git_repo_ref_file(repo, SV_LIT("HEAD"));
        Str text = STR_INIT;
        git_oid_append_hex(&text, commit);
        str_push(&text, '\n');
        const bool wrote = git_write_file_atomic(str_cstr(&head_file), S(&text), &err, NULL);
        str_free(&text);
        str_free(&head_file);
        if (!wrote) {
            fatal_err(o, &err);
            rc = 128;
            goto done;
        }
        GitOid old;
        memset(&old, 0, sizeof old);
        if (has_head) old = head;
        git_repo_append_reflog(repo, SV_LIT("HEAD"), &old, commit, S(&msg), false);
    }
done:
    git_tree_entries_free(&old_tree);
    git_tree_entries_free(&new_tree);
    git_index_free(&idx);
    str_free(&err);
    str_free(&old_desc);
    str_free(&msg);
    return rc;
}

int git_op_checkout(GitRepo *repo, StrView target, bool detach, GitOut *o) {
    Str err = STR_INIT, ref = path_plus_sv(SV_LIT("refs/heads/"), target);
    int rc = 0;
    GitOid oid;
    if (!detach && git_repo_resolve(repo, S(&ref), &oid, NULL)) {
        Str hr = STR_INIT;
        git_repo_head_ref(repo, &hr);
        const bool already = sv_eq(S(&hr), S(&ref));
        str_free(&hr);
        if (already) {
            str_appendf(&o->err, "Already on '%.*s'\n", SVF(target));
            goto done;
        }
        {
            StrList refs = STRLIST_INIT, paths = STRLIST_INIT;
            checked_out_branches(repo, &refs, &paths);
            bool used = false;
            for (size_t k = 0; k < refs.len && !used; k++) {
                if (!sv_eq(S(&refs.items[k]), S(&ref))) continue;
                Str real = git_real_path(S(&paths.items[k]));
                if (!sv_eq(S(&real), S(&repo->work_tree))) {
                    str_appendf(&o->err, "fatal: '%.*s' is already used by worktree at '%.*s'\n", SVF(target),
                                SVF(paths.items[k]));
                    used = true;
                }
                str_free(&real);
            }
            strlist_free(&refs);
            strlist_free(&paths);
            if (used) {
                rc = 128;
                goto done;
            }
        }
        rc = switch_to(repo, &oid, S(&ref), target, "checkout", o);
        if (rc == 0) {
            str_appendf(&o->err, "Switched to branch '%.*s'\n", SVF(target));
            GitBranchInfo bi;
            git_branch_info_init(&bi);
            git_get_branch_info(repo, &bi, true);
            if (bi.has_upstream && !bi.gone) {
                const StrView up = S(&bi.upstream);
                if (!bi.ahead && !bi.behind) {
                    str_appendf(&o->out, "Your branch is up to date with '%.*s'.\n", SVF(up));
                } else if (bi.ahead && !bi.behind) {
                    str_appendf(&o->out, "Your branch is ahead of '%.*s' by %d%s  (use \"git push\" to publish your local commits)\n",
                                SVF(up), bi.ahead, bi.ahead == 1 ? " commit.\n" : " commits.\n");
                } else if (bi.behind && !bi.ahead) {
                    str_appendf(&o->out,
                                "Your branch is behind '%.*s' by %d%s, and can be fast-forwarded.\n  (use \"git pull\" to "
                                "update your local branch)\n",
                                SVF(up), bi.behind, bi.behind == 1 ? " commit" : " commits");
                }
            }
            git_branch_info_free(&bi);
        }
        goto done;
    }
    // DWIM: a remote-tracking branch of that name in exactly one remote.
    if (!detach && sv_find_char(target, '/', 0) == SV_NPOS) {
        StrList matches = STRLIST_INIT;
        GitRefEntries refs = {NULL, 0, 0};
        git_repo_list_refs(repo, SV_LIT("refs/remotes/"), &refs);
        for (size_t k = 0; k < refs.len; k++) {
            const GitRefEntry *r = &refs.items[k];
            const StrView rest = sv_tail(S(&r->name), 13);
            const size_t slash = sv_find_char(rest, '/', 0);
            if (slash != SV_NPOS && sv_eq(sv_tail(rest, slash + 1), target) && r->symref.len == 0)
                strlist_push(&matches, S(&r->name));
        }
        git_ref_entries_free(&refs);
        if (matches.len == 1) {
            GitOid at;
            memset(&at, 0, sizeof at);
            git_repo_resolve(repo, S(&matches.items[0]), &at, NULL);
            const StrView remote_short = sv_tail(S(&matches.items[0]), 13);
            const size_t slash = sv_find_char(remote_short, '/', 0);
            const StrView remote = slash == SV_NPOS ? remote_short : sv_make(remote_short.ptr, slash);
            // Create the tracking branch, then switch to it (git checkout's DWIM).
            Str msg = path_plus_sv(SV_LIT("branch: Created from "), remote_short);
            const bool made = git_repo_update_ref(repo, S(&ref), &at, S(&msg), &err, NULL, false);
            str_free(&msg);
            if (!made) {
                fatal_err(o, &err);
                strlist_free(&matches);
                rc = 128;
                goto done;
            }
            rc = switch_to(repo, &at, S(&ref), target, "checkout", o);
            if (rc != 0) {
                git_repo_delete_ref(repo, S(&ref), NULL);
                strlist_free(&matches);
                goto done;
            }
            Str cfg = path_plus(S(&repo->common_dir), "/config");
            Str key = str_printf("branch.%.*s.remote", SVF(target));
            git_config_set(str_cstr(&cfg), S(&key), remote, &err);
            str_free(&key);
            key = str_printf("branch.%.*s.merge", SVF(target));
            Str val = path_plus_sv(SV_LIT("refs/heads/"), target);
            git_config_set(str_cstr(&cfg), S(&key), S(&val), &err);
            str_free(&key);
            str_free(&val);
            str_free(&cfg);
            git_repo_reload_config(repo);
            str_appendf(&o->out, "branch '%.*s' set up to track '%.*s'.\n", SVF(target), SVF(remote_short));
            str_appendf(&o->err, "Switched to a new branch '%.*s'\n", SVF(target));
            strlist_free(&matches);
            goto done;
        }
        strlist_free(&matches);
    }
    {
        GitOid at, commit;
        if (!git_repo_rev_parse(repo, target, &at, &err) || !git_repo_peel_to_commit(repo, &at, &commit)) {
            str_appendf(&o->err, "error: pathspec '%.*s' did not match any file(s) known to git\n", SVF(target));
            rc = 1;
            goto done;
        }
        rc = switch_to(repo, &commit, SV_LIT(""), target, "checkout", o);
        if (rc == 0) {
            str_appendf(&o->err, "Note: switching to '%.*s'.\n\nYou are in 'detached HEAD' state.\n", SVF(target));
            str_append(&o->err, SV_LIT("HEAD is now at "));
            oneline_of(repo, &commit, &o->err);
            str_push(&o->err, '\n');
        }
    }
done:
    str_free(&err);
    str_free(&ref);
    return rc;
}

int git_op_checkout_new_branch(GitRepo *repo, StrView name, StrView start, GitOut *o) {
    if (!valid_branch_name(name)) {
        str_appendf(&o->err, "fatal: '%.*s' is not a valid branch name\n", SVF(name));
        return 128;
    }
    Str ref = path_plus_sv(SV_LIT("refs/heads/"), name), err = STR_INIT, msg = STR_INIT, old_desc = STR_INIT;
    int rc = 0;
    if (git_repo_ref_exists(repo, S(&ref))) {
        str_appendf(&o->err, "fatal: a branch named '%.*s' already exists\n", SVF(name));
        rc = 128;
        goto done;
    }
    GitOid head;
    memset(&head, 0, sizeof head);
    const bool has_head = head_commit(repo, &head);
    if (start.len == 0 && !has_head) {
        // Unborn HEAD: just point HEAD at the new (still unborn) branch.
        git_repo_set_symbolic_ref(repo, SV_LIT("HEAD"), S(&ref), SV_LIT(""), &err);
        str_appendf(&o->err, "Switched to a new branch '%.*s'\n", SVF(name));
        goto done;
    }
    GitOid at = head;
    if (start.len) {
        GitOid o2;
        if (!git_repo_rev_parse(repo, start, &o2, &err) || !git_repo_peel_to_commit(repo, &o2, &at)) {
            str_appendf(&o->err, "fatal: '%.*s' is not a commit and a branch '%.*s' cannot be created from it\n",
                        SVF(start), SVF(name));
            rc = 128;
            goto done;
        }
        if (!git_oid_eq(&at, &head)) {
            rc = switch_to(repo, &at, SV_LIT(""), SV_LIT(""), "checkout", o);
            if (rc) goto done;
        }
    }
    msg = path_plus_sv(SV_LIT("branch: Created from "), start.len == 0 ? SV_LIT("HEAD") : start);
    if (!git_repo_update_ref(repo, S(&ref), &at, S(&msg), &err, NULL, false)) {
        fatal_err(o, &err);
        rc = 128;
        goto done;
    }
    branch_short(repo, &old_desc);
    if (old_desc.len == 0) git_oid_append_hex(&old_desc, &head);
    str_clear(&msg);
    str_appendf(&msg, "checkout: moving from %.*s to %.*s", SVF(old_desc), SVF(name));
    if (!git_repo_set_symbolic_ref(repo, SV_LIT("HEAD"), S(&ref), S(&msg), &err)) {
        fatal_err(o, &err);
        rc = 128;
        goto done;
    }
    str_appendf(&o->err, "Switched to a new branch '%.*s'\n", SVF(name));
done:
    str_free(&ref);
    str_free(&err);
    str_free(&msg);
    str_free(&old_desc);
    return rc;
}

int git_op_checkout_paths(GitRepo *repo, StrView tree_ish, const StrList *paths_in, GitOut *o) {
    Str err = STR_INIT;
    GitIndex idx;
    git_index_init(&idx);
    StrList paths = STRLIST_INIT;
    GitTreeEntries tree = {NULL, 0, 0};
    int rc = 0;
    if (!load_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    normalize_paths(repo, paths_in, &paths);
    if (tree_ish.len == 0) {
        // checkout -- path: from the index.
        bool any = false;
        for (size_t k = 0; k < idx.len; k++) {
            const GitIndexEntry *e = &idx.items[k];
            if (git_index_entry_stage(e) || !git_pathspec_match(&paths, S(&e->path), false)) continue;
            any = true;
        }
        for (size_t pi = 0; pi < paths.len; pi++) {
            bool m = false;
            for (size_t k = 0; k < idx.len; k++)
                if (match_one(S(&paths.items[pi]), S(&idx.items[k].path))) m = true;
            if (!m) {
                str_appendf(&o->err, "error: pathspec '%.*s' did not match any file(s) known to git\n", SVF(paths.items[pi]));
                rc = 1;
                goto done;
            }
        }
        if (!any) goto done;
        for (size_t k = 0; k < idx.len; k++) {
            GitIndexEntry *e = &idx.items[k];
            if (git_index_entry_stage(e) || !git_pathspec_match(&paths, S(&e->path), false)) continue;
            if (worktree_up_to_date(repo, &idx, e)) {
                Str abs = wt_path(repo, S(&e->path));
                const bool exists = git_file_exists(str_cstr(&abs));
                str_free(&abs);
                if (exists) continue;
            }
            if (!write_to_worktree(repo, S(&e->path), e->mode, &e->oid, &err)) {
                str_appendf(&o->err, "%.*s\n", SVF(err));
                rc = 1;
                goto done;
            }
            refresh_entry_stat(repo, e);
        }
        if (!save_index_or_fatal(repo, &idx, o)) rc = 128;
        goto done;
    }
    GitOid at;
    if (!git_repo_rev_parse(repo, tree_ish, &at, &err)) {
        str_appendf(&o->err, "fatal: invalid reference: %.*s\n", SVF(tree_ish));
        rc = 128;
        goto done;
    }
    if (!commit_tree_map(repo, &at, &tree)) {
        str_appendf(&o->err, "fatal: reference is not a tree: %.*s\n", SVF(tree_ish));
        rc = 128;
        goto done;
    }
    for (size_t pi = 0; pi < paths.len; pi++) {
        bool m = false;
        for (size_t k = 0; k < tree.len && !m; k++)
            if (match_one(S(&paths.items[pi]), S(&tree.items[k].name))) m = true;
        if (!m) {
            str_appendf(&o->err, "error: pathspec '%.*s' did not match any file(s) known to git\n", SVF(paths.items[pi]));
            rc = 1;
            goto done;
        }
    }
    int n = 0;
    for (size_t k = 0; k < tree.len; k++) {
        const GitTreeEntry *t = &tree.items[k];
        const StrView path = S(&t->name);
        if (!git_pathspec_match(&paths, path, false)) continue;
        if (!write_to_worktree(repo, path, t->mode, &t->oid, &err)) {
            str_appendf(&o->err, "%.*s\n", SVF(err));
            rc = 1;
            goto done;
        }
        GitIndexEntry e = entry_from_tree(t, path);
        refresh_entry_stat(repo, &e);
        git_index_put(&idx, &e);
        str_free(&e.path);
        n++;
    }
    if (!save_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    str_appendf(&o->err, "Updated %d%s from ", n, n == 1 ? " path" : " paths");
    if (sv_eq_cstr(tree_ish, "HEAD")) str_append(&o->err, SV_LIT("the index"));
    else git_repo_abbrev(repo, &o->err, &at, -1);
    str_push(&o->err, '\n');
done:
    git_tree_entries_free(&tree);
    strlist_free(&paths);
    git_index_free(&idx);
    str_free(&err);
    return rc;
}

// ------------------------------------------------------------ clean

typedef struct CleanCtx {
    GitRepo *repo;
    GitIgnoreMatcher *ign;
    int force_count;
} CleanCtx;

// Removes an untracked directory tree -- but like `git clean -d` without -x,
// never the *ignored* files in it (a .env, build output), and never a nested
// repository unless -ff.
static bool clean_remove_dir(CleanCtx *cx, StrView abs) {
    {
        Str dg = path_plus(abs, "/.git");
        const bool nested = cx->force_count < 2 && git_file_exists(str_cstr(&dg));
        str_free(&dg);
        if (nested) return false;
    }
    GitDirEntries ents = {NULL, 0, 0};
    Str a = str_from(abs);
    git_list_dir(str_cstr(&a), &ents);
    bool all_gone = true;
    const StrView rel_dir = sv_tail(abs, cx->repo->work_tree.len + 1);
    for (size_t i = 0; i < ents.len; i++) {
        const GitDirEntry *e = &ents.items[i];
        Str c = path_plus(abs, "/");
        str_append(&c, S(&e->name));
        Str rel = path_plus(rel_dir, "/");
        str_append(&rel, S(&e->name));
        const bool is_dir = e->kind == GIT_DIRENT_DIR;
        if (git_ignore_is_ignored(cx->ign, S(&rel), is_dir)) {
            all_gone = false;
        } else if (is_dir) {
            if (!clean_remove_dir(cx, S(&c))) all_gone = false;
        } else if (!git_remove_file(str_cstr(&c))) {
            all_gone = false;
        }
        str_free(&c);
        str_free(&rel);
    }
    if (all_gone) {
#if !defined(_WIN32)
        rmdir(str_cstr(&a));
#else
        git_remove_all(str_cstr(&a));
#endif
    }
    git_dir_entries_free(&ents);
    str_free(&a);
    return all_gone;
}

int git_op_clean(GitRepo *repo, bool force, bool dirs, bool dry_run, int force_count, const StrList *paths_in,
                 GitOut *o) {
    if (!force && !dry_run && git_config_get_bool(&repo->config, SV_LIT("clean.requireforce"), true)) {
        str_append(&o->err, SV_LIT("fatal: clean.requireForce is true and -f not given: refusing to clean\n"));
        return 128;
    }
    GitIndex idx;
    git_index_init(&idx);
    Str err = STR_INIT;
    {
        Str ifile = git_repo_index_file(repo);
        git_index_load(&idx, str_cstr(&ifile), &err);
        str_free(&ifile);
    }
    StrList paths = STRLIST_INIT, untracked = STRLIST_INIT;
    normalize_paths(repo, paths_in, &paths);
    git_list_untracked(repo, &idx, !dirs, false, &paths, &untracked, NULL, NULL);
    CleanCtx cx = {repo, git_ignore_new(repo), force_count};
    for (size_t k = 0; k < untracked.len; k++) {
        const StrView u = S(&untracked.items[k]);
        const bool is_dir = u.len && u.ptr[u.len - 1] == '/';
        Str abs = wt_path(repo, is_dir ? sv_make(u.ptr, u.len - 1) : u);
        if (is_dir) {
            if (!dirs) {
                str_free(&abs);
                continue;
            }
            Str dg = path_plus(S(&abs), "/.git");
            const bool nested = force_count < 2 && git_file_exists(str_cstr(&dg));
            str_free(&dg);
            if (nested) {
                str_appendf(&o->out, "Skipping repository %.*s\n", SVF(u));
                str_free(&abs);
                continue;
            }
            str_appendf(&o->out, "%s%.*s\n", dry_run ? "Would remove " : "Removing ", SVF(u));
            if (!dry_run) clean_remove_dir(&cx, S(&abs));
        } else {
            str_appendf(&o->out, "%s%.*s\n", dry_run ? "Would remove " : "Removing ", SVF(u));
            if (!dry_run) git_remove_file(str_cstr(&abs));
        }
        str_free(&abs);
    }
    git_ignore_free(cx.ign);
    strlist_free(&paths);
    strlist_free(&untracked);
    git_index_free(&idx);
    str_free(&err);
    return 0;
}

// ------------------------------------------------------------ stash

static bool all_digits(StrView s) {
    for (size_t i = 0; i < s.len; i++)
        if (!isdigit((unsigned char)s.ptr[i])) return false;
    return true;
}

// std::string::substr(pos, count) with its clamping.
static StrView substr_clamped(StrView s, size_t pos, size_t count) {
    if (pos > s.len) pos = s.len;
    if (count > s.len - pos) count = s.len - pos;
    return sv_make(s.ptr + pos, count);
}

static bool resolve_stash(GitRepo *repo, StrView ref_in, GitOid *w, GitCommit *wc, size_t *index, Str *err) {
    Str ref = str_from(ref_in.len == 0 ? SV_LIT("stash@{0}") : ref_in);
    bool ok = false;
    // Bare numbers mean stash@{n}.
    if (ref.len && all_digits(S(&ref))) {
        Str r = str_printf("stash@{%.*s}", SVF(ref));
        str_free(&ref);
        ref = r;
    }
    GitReflogEntries log = {NULL, 0, 0};
    git_repo_read_reflog(repo, SV_LIT("refs/stash"), &log);
    if (log.len == 0) {
        str_set(err, SV_LIT("error: No stash entries found."));
        goto done;
    }
    const size_t open = sv_find(S(&ref), SV_LIT("@{"), 0);
    *index = 0;
    if (open != SV_NPOS) {
        Str n = str_from(substr_clamped(S(&ref), open + 2, ref.len - open - 3));
        *index = (size_t)strtoul(str_cstr(&n), NULL, 10);
        str_free(&n);
        if (*index >= log.len) {
            str_clear(err);
            str_appendf(err, "error: %.*s is not a valid reference", SVF(ref));
            goto done;
        }
        *w = log.items[log.len - 1 - *index].new_oid;
    } else if (!git_repo_rev_parse(repo, S(&ref), w, err)) {
        str_clear(err);
        str_appendf(err, "error: %.*s is not a valid reference", SVF(ref));
        goto done;
    }
    if (!git_repo_read_commit(repo, w, wc) || wc->parents.len < 2) {
        str_clear(err);
        str_appendf(err, "error: '%.*s' is not a stash-like commit", SVF(ref));
        goto done;
    }
    ok = true;
done:
    git_reflog_entries_free(&log);
    str_free(&ref);
    return ok;
}

static bool write_commit(GitRepo *repo, const GitCommit *c, GitOid *out, Str *err) {
    Str data = STR_INIT;
    git_serialize_commit(&data, c);
    const bool ok = git_repo_write(repo, GIT_OBJ_COMMIT, S(&data), out, err);
    str_free(&data);
    return ok;
}

static bool has_trailing_slash(const Str *s) { return s->len && s->ptr[s->len - 1] == '/'; }

int git_op_stash_push(GitRepo *repo, bool include_untracked, StrView message, GitOut *o) {
    Str err = STR_INIT, branch = STR_INIT, base_desc = STR_INIT, stash_msg = STR_INIT;
    GitIndex idx, widx, fresh;
    git_index_init(&idx);
    git_index_init(&widx);
    git_index_init(&fresh);
    GitSignature who;
    memset(&who, 0, sizeof who);
    GitCommit hc, ic, uc, wc;
    git_commit_init(&hc);
    git_commit_init(&ic);
    git_commit_init(&uc);
    git_commit_init(&wc);
    GitDiffPairs wt = {NULL, 0, 0};
    StrList untracked = STRLIST_INIT;
    GitTreeEntries head_tree = {NULL, 0, 0};
    int rc = 0;
    GitOid head;
    if (!head_commit(repo, &head)) {
        str_append(&o->err, SV_LIT("You do not have the initial commit yet\n"));
        rc = 1;
        goto done;
    }
    if (!git_repo_ident(repo, true, &who, &err)) {
        str_appendf(&o->err, "%.*s\n", SVF(err));
        rc = 128;
        goto done;
    }
    if (!load_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    git_repo_read_commit(repo, &head, &hc);
    GitOid i_tree;
    if (!git_write_tree_from_index(repo, &idx, &i_tree, &err)) {
        str_append(&o->err, SV_LIT("error: could not write index\n"));
        rc = 1;
        goto done;
    }
    git_diff_index_worktree(repo, &idx, NULL, &wt);
    if (include_untracked) {
        StrList all = STRLIST_INIT;
        git_list_untracked(repo, &idx, true, false, NULL, &all, NULL, NULL);
        for (size_t k = 0; k < all.len; k++)
            if (!has_trailing_slash(&all.items[k])) strlist_push(&untracked, S(&all.items[k]));
        strlist_free(&all);
    }
    if (git_oid_eq(&i_tree, &hc.tree) && wt.len == 0 && untracked.len == 0) {
        str_append(&o->out, SV_LIT("No local changes to save\n"));
        goto done;
    }
    branch_short(repo, &branch);
    if (branch.len == 0) str_set(&branch, SV_LIT("(no branch)"));
    str_appendf(&base_desc, "%.*s: ", SVF(branch));
    oneline_of(repo, &head, &base_desc);
    // index commit
    ic.tree = i_tree;
    array_push(&ic.parents, head);
    git_signature_copy(&ic.author, &who);
    git_signature_copy(&ic.committer, &who);
    str_appendf(&ic.message, "index on %.*s\n", SVF(base_desc));
    GitOid i_commit;
    if (!write_commit(repo, &ic, &i_commit, &err)) {
        str_appendf(&o->err, "%.*s\n", SVF(err));
        rc = 1;
        goto done;
    }
    // untracked commit
    GitOid u_commit;
    memset(&u_commit, 0, sizeof u_commit);
    if (untracked.len) {
        GitIndex uidx;
        git_index_init(&uidx);
        for (size_t k = 0; k < untracked.len; k++) {
            GitIndexEntry e;
            memset(&e, 0, sizeof e);
            if (entry_from_worktree(repo, S(&untracked.items[k]), NULL, &e, true, &err)) git_index_put(&uidx, &e);
            str_free(&e.path);
        }
        GitOid u_tree;
        const bool built = git_write_tree_from_index(repo, &uidx, &u_tree, &err);
        git_index_free(&uidx);
        if (!built) {
            str_appendf(&o->err, "%.*s\n", SVF(err));
            rc = 1;
            goto done;
        }
        uc.tree = u_tree;
        git_signature_copy(&uc.author, &who);
        git_signature_copy(&uc.committer, &who);
        str_appendf(&uc.message, "untracked files on %.*s\n", SVF(base_desc));
        if (!write_commit(repo, &uc, &u_commit, &err)) {
            str_appendf(&o->err, "%.*s\n", SVF(err));
            rc = 1;
            goto done;
        }
    }
    // worktree commit: index + worktree changes of tracked files
    git_index_free(&widx);
    index_copy(&widx, &idx);
    for (size_t k = 0; k < wt.len; k++) {
        const GitDiffPair *p = &wt.items[k];
        if (p->status == 'D') {
            git_index_remove(&widx, S(&p->a.path));
            continue;
        }
        const long i = git_index_find(&widx, S(&p->a.path), 0);
        GitIndexEntry existing, e;
        memset(&existing, 0, sizeof existing);
        memset(&e, 0, sizeof e);
        if (i >= 0) git_index_entry_copy(&existing, &widx.items[i]);
        if (entry_from_worktree(repo, S(&p->a.path), i >= 0 ? &existing : NULL, &e, true, &err)) git_index_put(&widx, &e);
        str_free(&e.path);
        str_free(&existing.path);
    }
    GitOid w_tree;
    if (!git_write_tree_from_index(repo, &widx, &w_tree, &err)) {
        str_appendf(&o->err, "%.*s\n", SVF(err));
        rc = 1;
        goto done;
    }
    if (message.len == 0) str_appendf(&stash_msg, "WIP on %.*s", SVF(base_desc));
    else str_appendf(&stash_msg, "On %.*s: %.*s", SVF(branch), SVF(message));
    wc.tree = w_tree;
    array_push(&wc.parents, head);
    array_push(&wc.parents, i_commit);
    if (!git_oid_is_null(&u_commit)) array_push(&wc.parents, u_commit);
    git_signature_copy(&wc.author, &who);
    git_signature_copy(&wc.committer, &who);
    str_appendf(&wc.message, "%.*s\n", SVF(stash_msg));
    GitOid w_commit;
    if (!write_commit(repo, &wc, &w_commit, &err)) {
        str_appendf(&o->err, "%.*s\n", SVF(err));
        rc = 1;
        goto done;
    }
    if (!git_repo_update_ref(repo, SV_LIT("refs/stash"), &w_commit, S(&stash_msg), &err, NULL, true)) {
        fatal_err(o, &err);
        rc = 1;
        goto done;
    }
    // Reset index and worktree to HEAD, remove the stashed untracked files.
    commit_tree_map(repo, &head, &head_tree);
    for (size_t k = 0; k < head_tree.len; k++) {
        const GitTreeEntry *t = &head_tree.items[k];
        const StrView path = S(&t->name);
        const long i = git_index_find(&idx, path, 0);
        GitIndexEntry e = entry_from_tree(t, path);
        const bool same_index = i >= 0 && git_oid_eq(&idx.items[i].oid, &t->oid) && idx.items[i].mode == t->mode;
        bool wt_changed = false;
        for (size_t q = 0; q < wt.len; q++)
            if (sv_eq(S(&wt.items[q].a.path), path)) wt_changed = true;
        if (same_index && !wt_changed) {
            git_index_entry_copy(&e, &idx.items[i]);
        } else {
            if (!write_to_worktree(repo, path, t->mode, &t->oid, &err)) {
                str_appendf(&o->err, "%.*s\n", SVF(err));
                str_free(&e.path);
                rc = 1;
                goto done;
            }
            refresh_entry_stat(repo, &e);
        }
        array_push(&fresh, e);
    }
    for (size_t k = 0; k < idx.len; k++)
        if (!git_tree_map_find(&head_tree, S(&idx.items[k].path))) remove_from_worktree(repo, S(&idx.items[k].path));
    fresh.version = idx.version;
    {
        Str ifile = git_repo_index_file(repo);
        const bool saved = git_index_save(&fresh, str_cstr(&ifile), &err);
        str_free(&ifile);
        if (!saved) {
            fatal_err(o, &err);
            rc = 1;
            goto done;
        }
    }
    for (size_t k = 0; k < untracked.len; k++) remove_from_worktree(repo, S(&untracked.items[k]));
    str_appendf(&o->out, "Saved working directory and index state %.*s\n", SVF(stash_msg));
done:
    git_tree_entries_free(&head_tree);
    strlist_free(&untracked);
    git_diff_pairs_free(&wt);
    git_commit_free(&hc);
    git_commit_free(&ic);
    git_commit_free(&uc);
    git_commit_free(&wc);
    git_signature_free(&who);
    git_index_free(&idx);
    git_index_free(&widx);
    git_index_free(&fresh);
    str_free(&err);
    str_free(&branch);
    str_free(&base_desc);
    str_free(&stash_msg);
    return rc;
}

typedef struct StashChange {
    StrView path;
    const GitTreeEntry *t;  // NULL: delete
} StashChange;
typedef struct StashChanges {
    StashChange *items;
    size_t len, cap;
} StashChanges;

int git_op_stash_apply(GitRepo *repo, StrView ref, bool pop, GitOut *o, bool *need_cli) {
    *need_cli = false;
    Str err = STR_INIT;
    GitOid w;
    GitCommit wc, bc;
    git_commit_init(&wc);
    git_commit_init(&bc);
    size_t index = 0;
    GitIndex idx;
    git_index_init(&idx);
    GitTreeEntries base = {NULL, 0, 0}, ours = {NULL, 0, 0}, theirs = {NULL, 0, 0}, untracked = {NULL, 0, 0};
    StrList paths = STRLIST_INIT, dirty = STRLIST_INIT, exists = STRLIST_INIT;
    StashChanges changes = {NULL, 0, 0};
    int rc = 0;
    if (!resolve_stash(repo, ref, &w, &wc, &index, &err)) {
        str_appendf(&o->err, "%.*s\n", SVF(err));
        rc = 1;
        goto done;
    }
    if (!load_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    if (git_index_has_conflicts(&idx)) {
        str_append(&o->err, SV_LIT("error: cannot apply a stash in the middle of a merge\n"));
        rc = 1;
        goto done;
    }
    if (!git_repo_read_commit(repo, &wc.parents.items[0], &bc)) {
        str_append(&o->err, SV_LIT("error: bad stash base\n"));
        rc = 1;
        goto done;
    }
    GitOid c_tree;
    if (!git_write_tree_from_index(repo, &idx, &c_tree, &err)) {
        str_append(&o->err, SV_LIT("error: cannot apply a stash in the middle of a merge\n"));
        rc = 1;
        goto done;
    }
    commit_tree_map(repo, &bc.tree, &base);
    commit_tree_map(repo, &c_tree, &ours);
    commit_tree_map(repo, &wc.tree, &theirs);
    if (wc.parents.len >= 3) commit_tree_map(repo, &wc.parents.items[2], &untracked);
    // Decide every path; anything needing a content merge goes to the CLI.
    for (size_t k = 0; k < base.len; k++) strlist_push(&paths, S(&base.items[k].name));
    for (size_t k = 0; k < ours.len; k++) strlist_push(&paths, S(&ours.items[k].name));
    for (size_t k = 0; k < theirs.len; k++) strlist_push(&paths, S(&theirs.items[k].name));
    strset_finish(&paths);
    for (size_t k = 0; k < paths.len; k++) {
        const StrView p = S(&paths.items[k]);
        const GitTreeEntry *B = git_tree_map_find(&base, p);
        const GitTreeEntry *C = git_tree_map_find(&ours, p);
        const GitTreeEntry *T = git_tree_map_find(&theirs, p);
        if (same(T, B) || same(C, T)) continue;
        if (!same(C, B)) {
            *need_cli = true;  // both sides changed: a real three-way merge
            goto done;
        }
        const long i = git_index_find(&idx, p, 0);
        if (i >= 0 && !worktree_up_to_date(repo, &idx, &idx.items[i])) strlist_push(&dirty, p);
        if (i < 0 && T) {
            Str abs = wt_path(repo, p);
            if (git_file_exists(str_cstr(&abs))) strlist_push(&exists, p);
            str_free(&abs);
        }
        const StashChange ch = {p, T};
        array_push(&changes, ch);
    }
    for (size_t k = 0; k < untracked.len; k++) {
        Str abs = wt_path(repo, S(&untracked.items[k].name));
        if (git_file_exists(str_cstr(&abs))) strlist_push(&exists, S(&untracked.items[k].name));
        str_free(&abs);
    }
    if (dirty.len) {
        str_append(&o->err, SV_LIT("error: Your local changes to the following files would be overwritten by merge:\n"));
        for (size_t k = 0; k < dirty.len; k++) str_appendf(&o->err, "\t%.*s\n", SVF(dirty.items[k]));
        str_append(&o->err, SV_LIT("Please commit your changes or stash them before you merge.\nAborting\n"));
        rc = 1;
        goto done;
    }
    if (exists.len) {
        for (size_t k = 0; k < exists.len; k++) str_appendf(&o->err, "%.*s already exists, no checkout\n", SVF(exists.items[k]));
        str_append(&o->err, SV_LIT("error: could not restore untracked files from stash\n"));
        rc = 1;
        goto done;
    }
    for (size_t k = 0; k < untracked.len; k++) {
        const GitTreeEntry *t = &untracked.items[k];
        if (!write_to_worktree(repo, S(&t->name), t->mode, &t->oid, &err)) {
            str_appendf(&o->err, "%.*s\n", SVF(err));
            rc = 1;
            goto done;
        }
    }
    for (size_t k = 0; k < changes.len; k++) {
        const StashChange *ch = &changes.items[k];
        if (!ch->t) {
            remove_from_worktree(repo, ch->path);
            continue;  // index keeps the entry: an unstaged deletion
        }
        if (!write_to_worktree(repo, ch->path, ch->t->mode, &ch->t->oid, &err)) {
            str_appendf(&o->err, "%.*s\n", SVF(err));
            rc = 1;
            goto done;
        }
        if (git_index_find(&idx, ch->path, 0) < 0) {
            // New in the stash: staged as added, like git.
            GitIndexEntry e = entry_from_tree(ch->t, ch->path);
            refresh_entry_stat(repo, &e);
            git_index_put(&idx, &e);
            str_free(&e.path);
        }
    }
    if (!save_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    {
        GitStatusOptions so;
        git_status_options_init(&so);
        GitStatusResult sr;
        git_status_result_init(&sr);
        if (git_status(repo, &so, &sr, &err, NULL)) git_long_status(repo, &sr, &o->out);
        git_status_result_free(&sr);
        git_status_options_free(&so);
    }
    if (pop) {
        GitOut d = {STR_INIT, STR_INIT};
        Str sref = str_printf("stash@{%zu}", index);
        rc = git_op_stash_drop(repo, S(&sref), &d);
        str_free(&sref);
        str_append(&o->out, S(&d.out));
        str_append(&o->err, S(&d.err));
        str_free(&d.out);
        str_free(&d.err);
    }
done:
    array_free(&changes);
    strlist_free(&paths);
    strlist_free(&dirty);
    strlist_free(&exists);
    git_tree_entries_free(&base);
    git_tree_entries_free(&ours);
    git_tree_entries_free(&theirs);
    git_tree_entries_free(&untracked);
    git_index_free(&idx);
    git_commit_free(&wc);
    git_commit_free(&bc);
    str_free(&err);
    return rc;
}

int git_op_stash_drop(GitRepo *repo, StrView ref, GitOut *o) {
    Str err = STR_INIT;
    GitOid w;
    GitCommit wc;
    git_commit_init(&wc);
    size_t index = 0;
    GitReflogEntries log = {NULL, 0, 0};
    int rc = 0;
    if (!resolve_stash(repo, ref, &w, &wc, &index, &err)) {
        str_appendf(&o->err, "%.*s\n", SVF(err));
        rc = 1;
        goto done;
    }
    git_repo_read_reflog(repo, SV_LIT("refs/stash"), &log);
    {
        const size_t pos = log.len - 1 - index;
        git_signature_free(&log.items[pos].who);
        str_free(&log.items[pos].message);
        array_remove_n(&log, pos, 1);
        // --rewrite: the entry after the dropped one now follows its predecessor.
        if (pos < log.len) {
            if (pos > 0) log.items[pos].old_oid = log.items[pos - 1].new_oid;
            else memset(&log.items[pos].old_oid, 0, sizeof log.items[pos].old_oid);
        }
    }
    if (log.len == 0) {
        git_repo_delete_ref(repo, SV_LIT("refs/stash"), &err);
    } else {
        Str path = git_repo_ref_file(repo, SV_LIT("refs/stash"));
        Str text = STR_INIT;
        git_oid_append_hex(&text, &log.items[log.len - 1].new_oid);
        str_push(&text, '\n');
        const bool ok = git_write_file_atomic(str_cstr(&path), S(&text), &err, NULL) &&
                        git_repo_write_reflog(repo, SV_LIT("refs/stash"), &log);
        str_free(&text);
        str_free(&path);
        if (!ok) {
            str_appendf(&o->err, "error: %.*s\n", SVF(err));
            rc = 1;
            goto done;
        }
    }
    {
        char hex[41];
        git_oid_hex(&w, hex);
        str_appendf(&o->out, "Dropped stash@{%zu} (%s)\n", index, hex);
    }
done:
    git_reflog_entries_free(&log);
    git_commit_free(&wc);
    str_free(&err);
    return rc;
}

int git_op_stash_show(GitRepo *repo, StrView ref, bool patch, bool stat, GitOut *o) {
    Str err = STR_INIT;
    GitOid w;
    GitCommit wc, bc;
    git_commit_init(&wc);
    git_commit_init(&bc);
    size_t index = 0;
    int rc = 0;
    if (!resolve_stash(repo, ref, &w, &wc, &index, &err)) {
        str_appendf(&o->err, "%.*s\n", SVF(err));
        rc = 1;
        goto done;
    }
    git_repo_read_commit(repo, &wc.parents.items[0], &bc);
    {
        GitDiffPairs pairs = {NULL, 0, 0};
        git_diff_trees(repo, &bc.tree, &wc.tree, NULL, &pairs);
        if (git_config_get_bool(&repo->config, SV_LIT("diff.renames"), true)) git_detect_renames(repo, &pairs, 50);
        GitDiffOptions dopt;
        git_diff_options_init(&dopt);
        if (!patch && !stat) stat = true;
        if (stat) git_format_stat(repo, &pairs, &dopt, &o->out);
        if (patch) {
            if (stat && pairs.len) str_push(&o->out, '\n');
            git_format_patch(repo, &pairs, &dopt, &o->out);
        }
        git_diff_pairs_free(&pairs);
    }
done:
    git_commit_free(&wc);
    git_commit_free(&bc);
    str_free(&err);
    return rc;
}

int git_op_stash_list(GitRepo *repo, StrView format, GitOut *o) {
    GitLogOptions lo;
    git_log_options_init(&lo);
    lo.reflog_walk = true;
    str_set(&lo.reflog_ref, SV_LIT("refs/stash"));
    lo.format = GIT_LOG_FORMAT_USER;
    str_set(&lo.user_format, format.len ? format : SV_LIT("%gd: %gs"));
    const int rc = git_run_log(repo, &lo, &o->out, &o->err);
    git_log_options_free(&lo);
    return rc;
}

// ------------------------------------------------------------ worktrees

typedef struct WorktreeInfo {
    Str path, admin;  // admin empty for the main worktree
    GitOid head;
    Str branch;  // full ref
    bool bare, detached, locked, prunable;
    Str lock_reason;
} WorktreeInfo;
typedef struct WorktreeInfos {
    WorktreeInfo *items;
    size_t len, cap;
} WorktreeInfos;

static void worktree_infos_free(WorktreeInfos *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].path);
        str_free(&l->items[i].admin);
        str_free(&l->items[i].branch);
        str_free(&l->items[i].lock_reason);
    }
    array_free(l);
}

static void read_wt_head(GitRepo *repo, const char *file, WorktreeInfo *w) {
    Str t = STR_INIT;
    if (git_read_file(file, &t)) {
        const StrView v = git_trim(S(&t));
        if (sv_starts_with(v, SV_LIT("ref: "))) {
            str_set(&w->branch, sv_tail(v, 5));
            git_repo_resolve(repo, S(&w->branch), &w->head, NULL);
        } else {
            w->detached = true;
            git_oid_from_hex(v, &w->head);
        }
    }
    str_free(&t);
}

static int wt_path_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(S(&((const WorktreeInfo *)a)->path), S(&((const WorktreeInfo *)b)->path));
}

static void list_worktrees(GitRepo *repo, WorktreeInfos *out) {
    WorktreeInfo main;
    memset(&main, 0, sizeof main);
    const bool bare = git_config_get_bool(&repo->config, SV_LIT("core.bare"), false) ||
                      (git_repo_is_bare(repo) && sv_eq(S(&repo->common_dir), S(&repo->git_dir)));
    main.path = bare ? str_from(S(&repo->common_dir)) : git_repo_main_work_tree(repo);
    main.bare = bare;
    {
        Str f = path_plus(S(&repo->common_dir), "/HEAD");
        read_wt_head(repo, str_cstr(&f), &main);
        str_free(&f);
    }
    array_push(out, main);
    GitDirEntries ents = {NULL, 0, 0};
    Str wdir = path_plus(S(&repo->common_dir), "/worktrees");
    git_list_dir(str_cstr(&wdir), &ents);
    WorktreeInfos linked = {NULL, 0, 0};
    for (size_t i = 0; i < ents.len; i++) {
        const GitDirEntry *e = &ents.items[i];
        if (e->kind != GIT_DIRENT_DIR) continue;
        WorktreeInfo w;
        memset(&w, 0, sizeof w);
        w.admin = path_plus(S(&wdir), "/");
        str_append(&w.admin, S(&e->name));
        Str f = path_plus(S(&w.admin), "/gitdir"), gd = STR_INIT;
        if (git_read_file(str_cstr(&f), &gd)) {
            Str g = str_from(git_trim(S(&gd)));
            if (g.len && g.ptr[0] != '/') {
                Str a = git_absolute_path(S(&g), S(&w.admin));
                str_free(&g);
                g = a;
            }
            w.path = git_dir_name(S(&g));
            if (!git_file_exists(str_cstr(&g))) w.prunable = true;
            str_free(&g);
        } else {
            w.prunable = true;
            w.path = str_from(S(&w.admin));
        }
        str_free(&f);
        str_free(&gd);
        f = path_plus(S(&w.admin), "/HEAD");
        read_wt_head(repo, str_cstr(&f), &w);
        str_free(&f);
        f = path_plus(S(&w.admin), "/locked");
        Str lock = STR_INIT;
        if (git_read_file(str_cstr(&f), &lock)) {
            w.locked = true;
            w.lock_reason = str_from(git_trim(S(&lock)));
        }
        str_free(&lock);
        str_free(&f);
        array_push(&linked, w);
    }
    sort_stable(linked.items, linked.len, sizeof *linked.items, wt_path_cmp, NULL);
    for (size_t i = 0; i < linked.len; i++) array_push(out, linked.items[i]);
    array_free(&linked);
    git_dir_entries_free(&ents);
    str_free(&wdir);
}

// Populates a fresh worktree directory and its index from `commit`.
static bool populate_worktree(GitRepo *repo, StrView dir, const char *index_file, const GitOid *commit, Str *err) {
    GitTreeEntries tree = {NULL, 0, 0};
    if (!commit_tree_map(repo, commit, &tree)) {
        str_set(err, SV_LIT("fatal: reference is not a tree"));
        return false;
    }
    GitIndex idx;
    git_index_init(&idx);
    Str data = STR_INIT;
    bool ok = true;
    for (size_t k = 0; ok && k < tree.len; k++) {
        const GitTreeEntry *t = &tree.items[k];
        const StrView path = S(&t->name);
        Str abs = git_join_path(dir, path);
        GitIndexEntry e = entry_from_tree(t, path);
        if ((t->mode & 0170000) == 0160000) {
            git_make_dirs(str_cstr(&abs));
        } else if (!git_repo_read_blob(repo, &t->oid, &data)) {
            str_clear(err);
            str_appendf(err, "error: unable to read %.*s", SVF(path));
            ok = false;
        } else {
            Str d = git_dir_name(S(&abs));
            git_make_dirs(str_cstr(&d));
            str_free(&d);
#if !defined(_WIN32)
            if ((t->mode & 0170000) == 0120000) {
                if (symlink(str_cstr(&data), str_cstr(&abs)) != 0) {
                    str_clear(err);
                    str_appendf(err, "error: unable to create symlink %.*s", SVF(path));
                    ok = false;
                }
            } else
#endif
            {
                const bool exec = (t->mode & 0111) != 0;
                if (!git_write_file(str_cstr(&abs), S(&data), exec)) {
                    str_clear(err);
                    str_appendf(err, "error: unable to write %.*s", SVF(path));
                    ok = false;
                }
#if !defined(_WIN32)
                else {
                    chmod(str_cstr(&abs), (exec ? 0777u : 0666u) & ~current_umask());
                }
#endif
            }
        }
        if (ok) {
            GitFileStat st;
            if (git_lstat(str_cstr(&abs), &st)) {
                git_fill_stat(&e, &st);
                if ((t->mode & 0170000) == 0160000) e.size = 0;
            }
            array_push(&idx, e);
        } else {
            str_free(&e.path);
        }
        str_free(&abs);
    }
    if (ok) ok = git_index_save(&idx, index_file, err);
    git_index_free(&idx);
    git_tree_entries_free(&tree);
    str_free(&data);
    return ok;
}

static void write_text(StrView dir, const char *name, StrView text) {
    Str f = path_plus(dir, name);
    git_write_file(str_cstr(&f), text, false);
    str_free(&f);
}

int git_op_worktree_add(GitRepo *repo, StrView path_in, StrView commitish, StrView new_branch, bool detach, bool force,
                        GitOut *o) {
    Str err = STR_INIT, branch_ref = STR_INIT, name = STR_INIT, admin = STR_INIT, admin_root = STR_INIT, msg = STR_INIT;
    Str base = git_repo_is_bare(repo) ? str_from(S(&repo->git_dir)) : git_join_path(S(&repo->work_tree), S(&repo->prefix));
    Str path = git_absolute_path(path_in, S(&base));
    int rc = 0;
    GitOid commit;
    memset(&commit, 0, sizeof commit);
    const StrView from = commitish.len == 0 ? SV_LIT("HEAD") : commitish;
    if (git_file_exists(str_cstr(&path))) {
        GitDirEntries ents = {NULL, 0, 0};
        const bool empty_dir = git_is_directory(str_cstr(&path)) && git_list_dir(str_cstr(&path), &ents) && ents.len == 0;
        git_dir_entries_free(&ents);
        if (!empty_dir) {
            str_appendf(&o->err, "fatal: '%.*s' already exists\n", SVF(path_in));
            rc = 128;
            goto done;
        }
    }
    if (new_branch.len) {
        if (!valid_branch_name(new_branch)) {
            str_appendf(&o->err, "fatal: '%.*s' is not a valid branch name\n", SVF(new_branch));
            rc = 128;
            goto done;
        }
        Str r = path_plus_sv(SV_LIT("refs/heads/"), new_branch);
        const bool exists = git_repo_ref_exists(repo, S(&r));
        str_free(&r);
        if (exists && !force) {
            str_appendf(&o->err, "fatal: a branch named '%.*s' already exists\n", SVF(new_branch));
            rc = 128;
            goto done;
        }
        GitOid at;
        if (!git_repo_rev_parse(repo, from, &at, &err) || !git_repo_peel_to_commit(repo, &at, &commit)) {
            str_appendf(&o->err, "fatal: invalid reference: %.*s\n", SVF(from));
            rc = 128;
            goto done;
        }
        branch_ref = path_plus_sv(SV_LIT("refs/heads/"), new_branch);
    } else {
        Str r = path_plus_sv(SV_LIT("refs/heads/"), from);
        if (!detach && git_repo_ref_exists(repo, S(&r))) {
            str_free(&branch_ref);
            branch_ref = r;
            git_repo_resolve(repo, S(&branch_ref), &commit, NULL);
            if (!force) {
                StrList refs = STRLIST_INIT, paths = STRLIST_INIT;
                checked_out_branches(repo, &refs, &paths);
                bool used = false;
                for (size_t k = 0; k < refs.len && !used; k++) {
                    if (sv_eq(S(&refs.items[k]), S(&branch_ref))) {
                        str_appendf(&o->err, "fatal: '%.*s' is already used by worktree at '%.*s'\n", SVF(from),
                                    SVF(paths.items[k]));
                        used = true;
                    }
                }
                strlist_free(&refs);
                strlist_free(&paths);
                if (used) {
                    rc = 128;
                    goto done;
                }
            }
        } else {
            str_free(&r);
            GitOid at;
            if (!git_repo_rev_parse(repo, from, &at, &err) || !git_repo_peel_to_commit(repo, &at, &commit)) {
                str_appendf(&o->err, "fatal: invalid reference: %.*s\n", SVF(from));
                rc = 128;
                goto done;
            }
        }
    }
    // Admin directory name: the basename, made unique.
    name = git_base_name(S(&path));
    for (size_t i = 0; i < name.len; i++)
        if (name.ptr[i] == ' ' || name.ptr[i] == ':' || name.ptr[i] == '\\') name.ptr[i] = '-';
    if (name.len == 0 || name.ptr[0] == '.') str_insert(&name, 0, SV_LIT("wt"));
    admin_root = path_plus(S(&repo->common_dir), "/worktrees");
    admin = path_plus(S(&admin_root), "/");
    str_append(&admin, S(&name));
    for (int counter = 1; git_file_exists(str_cstr(&admin)); counter++) {
        str_clear(&admin);
        str_appendf(&admin, "%.*s/%.*s%d", SVF(admin_root), SVF(name), counter);
    }
    if (!git_make_dirs(str_cstr(&admin)) || !git_make_dirs(str_cstr(&path))) {
        str_appendf(&o->err, "fatal: could not create directory of '%.*s'\n", SVF(admin));
        rc = 128;
        goto done;
    }
    write_text(S(&admin), "/locked", SV_LIT("initializing\n"));
    {
        Str real = git_real_path(S(&path));
        str_append(&real, SV_LIT("/.git\n"));
        write_text(S(&admin), "/gitdir", S(&real));
        str_free(&real);
    }
    write_text(S(&admin), "/commondir", SV_LIT("../..\n"));
    {
        Str real = git_real_path(S(&admin));
        Str text = path_plus_sv(SV_LIT("gitdir: "), S(&real));
        str_push(&text, '\n');
        write_text(S(&path), "/.git", S(&text));
        str_free(&text);
        str_free(&real);
    }
    // HEAD is the commit first (git does the same), then the branch.
    {
        Str text = STR_INIT;
        git_oid_append_hex(&text, &commit);
        str_push(&text, '\n');
        write_text(S(&admin), "/HEAD", S(&text));
        str_free(&text);
    }
    if (new_branch.len) {
        str_appendf(&o->err, "Preparing worktree (new branch '%.*s')\n", SVF(new_branch));
        msg = path_plus_sv(SV_LIT("branch: Created from "), from);
        if (!git_repo_update_ref(repo, S(&branch_ref), &commit, S(&msg), &err, NULL, false)) {
            fatal_err(o, &err);
            rc = 128;
            goto done;
        }
    } else if (branch_ref.len) {
        str_appendf(&o->err, "Preparing worktree (checking out '%.*s')\n", SVF(from));
    } else {
        str_append(&o->err, SV_LIT("Preparing worktree (detached HEAD "));
        git_repo_abbrev(repo, &o->err, &commit, -1);
        str_append(&o->err, SV_LIT(")\n"));
    }
    {
        Str ifile = path_plus(S(&admin), "/index");
        const bool populated = populate_worktree(repo, S(&path), str_cstr(&ifile), &commit, &err);
        str_free(&ifile);
        if (!populated) {
            str_appendf(&o->err, "%.*s\n", SVF(err));
            rc = 128;
            goto done;
        }
    }
    if (branch_ref.len) {
        Str text = path_plus_sv(SV_LIT("ref: "), S(&branch_ref));
        str_push(&text, '\n');
        write_text(S(&admin), "/HEAD", S(&text));
        str_free(&text);
    }
    {
        Str f = path_plus(S(&admin), "/locked");
        git_remove_file(str_cstr(&f));
        str_free(&f);
    }
    str_append(&o->out, SV_LIT("HEAD is now at "));
    oneline_of(repo, &commit, &o->out);
    str_push(&o->out, '\n');
done:
    str_free(&err);
    str_free(&branch_ref);
    str_free(&name);
    str_free(&admin);
    str_free(&admin_root);
    str_free(&msg);
    str_free(&base);
    str_free(&path);
    return rc;
}

int git_op_worktree_list(GitRepo *repo, bool porcelain, GitOut *o) {
    WorktreeInfos list = {NULL, 0, 0};
    list_worktrees(repo, &list);
    if (porcelain) {
        for (size_t i = 0; i < list.len; i++) {
            const WorktreeInfo *w = &list.items[i];
            str_appendf(&o->out, "worktree %.*s\n", SVF(w->path));
            if (w->bare) {
                str_append(&o->out, SV_LIT("bare\n\n"));
                continue;
            }
            str_append(&o->out, SV_LIT("HEAD "));
            git_oid_append_hex(&o->out, &w->head);
            str_push(&o->out, '\n');
            if (w->detached) str_append(&o->out, SV_LIT("detached\n"));
            else str_appendf(&o->out, "branch %.*s\n", SVF(w->branch));
            if (w->locked) {
                if (w->lock_reason.len == 0) str_append(&o->out, SV_LIT("locked\n"));
                else str_appendf(&o->out, "locked %.*s\n", SVF(w->lock_reason));
            }
            if (w->prunable) str_append(&o->out, SV_LIT("prunable gitdir file points to non-existent location\n"));
            str_push(&o->out, '\n');
        }
        worktree_infos_free(&list);
        return 0;
    }
    size_t width = 0;
    for (size_t i = 0; i < list.len; i++)
        if (list.items[i].path.len > width) width = list.items[i].path.len;
    for (size_t i = 0; i < list.len; i++) {
        const WorktreeInfo *w = &list.items[i];
        str_append(&o->out, S(&w->path));
        for (size_t k = w->path.len; k < width + 1; k++) str_push(&o->out, ' ');
        if (w->bare) {
            str_append(&o->out, SV_LIT("(bare)"));
        } else {
            git_repo_abbrev(repo, &o->out, &w->head, -1);
            str_push(&o->out, ' ');
            if (w->detached) {
                str_append(&o->out, SV_LIT("(detached HEAD)"));
            } else {
                const StrView b = S(&w->branch);
                str_appendf(&o->out, "[%.*s]", SVF(sv_starts_with(b, SV_LIT("refs/heads/")) ? sv_tail(b, 11) : b));
            }
            if (w->locked) str_append(&o->out, SV_LIT(" locked"));
            if (w->prunable) str_append(&o->out, SV_LIT(" prunable"));
        }
        str_push(&o->out, '\n');
    }
    worktree_infos_free(&list);
    return 0;
}

static void remove_empty_worktrees_dir(GitRepo *repo) {
    GitDirEntries rest = {NULL, 0, 0};
    Str wdir = path_plus(S(&repo->common_dir), "/worktrees");
    if (git_list_dir(str_cstr(&wdir), &rest) && rest.len == 0) git_remove_all(str_cstr(&wdir));
    git_dir_entries_free(&rest);
    str_free(&wdir);
}

int git_op_worktree_remove(GitRepo *repo, StrView path_in, int force, GitOut *o) {
    Str base = git_repo_is_bare(repo) ? str_from(S(&repo->git_dir)) : git_join_path(S(&repo->work_tree), S(&repo->prefix));
    Str abs = git_absolute_path(path_in, S(&base));
    Str want = git_real_path(S(&abs));
    WorktreeInfos list = {NULL, 0, 0};
    list_worktrees(repo, &list);
    int rc = 0;
    const WorktreeInfo *found = NULL;
    for (size_t i = 0; i < list.len && !found; i++) {
        const WorktreeInfo *w = &list.items[i];
        Str real = git_real_path(S(&w->path));
        bool hit = sv_eq(S(&real), S(&want));
        str_free(&real);
        if (!hit && w->admin.len) {
            Str bn = git_base_name(S(&w->admin));
            hit = sv_eq(S(&bn), path_in);
            str_free(&bn);
        }
        if (hit) found = w;
    }
    if (!found) {
        str_appendf(&o->err, "fatal: '%.*s' is not a working tree\n", SVF(path_in));
        rc = 128;
        goto done;
    }
    if (found->admin.len == 0) {
        str_appendf(&o->err, "fatal: '%.*s' is a main working tree\n", SVF(path_in));
        rc = 128;
        goto done;
    }
    if (found->locked && force < 2) {
        str_appendf(&o->err,
                    "fatal: cannot remove a locked working tree, lock reason: %.*s\nuse 'remove -f -f' to override or "
                    "unlock first\n",
                    SVF(found->lock_reason));
        rc = 128;
        goto done;
    }
    if (!force && git_is_directory(str_cstr(&found->path))) {
        Str err = STR_INIT;
        GitRepo *wt = git_repo_discover(S(&found->path), &err);
        if (wt) {
            GitStatusOptions so;
            git_status_options_init(&so);
            so.untracked_set = true;
            so.untracked = GIT_UNTRACKED_ALL;
            GitStatusResult sr;
            git_status_result_init(&sr);
            if (!git_status(wt, &so, &sr, &err, NULL)) {
                str_appendf(&o->err, "fatal: failed to run 'git status' on '%.*s'\n", SVF(path_in));
                rc = 128;
            } else if (sr.changes.len || sr.untracked.len) {
                str_appendf(&o->err, "fatal: '%.*s' contains modified or untracked files, use --force to delete it\n",
                            SVF(path_in));
                rc = 128;
            }
            git_status_result_free(&sr);
            git_status_options_free(&so);
            git_repo_free(wt);
        }
        str_free(&err);
        if (rc) goto done;
    }
    if (git_is_directory(str_cstr(&found->path)) && !git_remove_all(str_cstr(&found->path))) {
        str_appendf(&o->err, "error: failed to delete '%.*s'\n", SVF(found->path));
        rc = 128;
        goto done;
    }
    git_remove_all(str_cstr(&found->admin));
    remove_empty_worktrees_dir(repo);
done:
    worktree_infos_free(&list);
    str_free(&base);
    str_free(&abs);
    str_free(&want);
    return rc;
}

int git_op_worktree_prune(GitRepo *repo, GitOut *o) {
    (void)o;
    WorktreeInfos list = {NULL, 0, 0};
    list_worktrees(repo, &list);
    for (size_t i = 0; i < list.len; i++) {
        const WorktreeInfo *w = &list.items[i];
        if (w->admin.len == 0 || w->locked || !w->prunable) continue;
        git_remove_all(str_cstr(&w->admin));
    }
    worktree_infos_free(&list);
    remove_empty_worktrees_dir(repo);
    return 0;
}

// ------------------------------------------------------------ merge --ff

int git_op_merge_fast_forward(GitRepo *repo, StrView target, bool ff_only, GitOut *o, bool *need_cli) {
    *need_cli = false;
    Str err = STR_INIT, msg = STR_INIT;
    GitIndex idx;
    git_index_init(&idx);
    GitTreeEntries old_tree = {NULL, 0, 0}, new_tree = {NULL, 0, 0};
    int rc = 0;
    GitOid at, theirs;
    if (!git_repo_rev_parse(repo, target, &at, &err) || !git_repo_peel_to_commit(repo, &at, &theirs)) {
        str_appendf(&o->err, "merge: %.*s - not something we can merge\n", SVF(target));
        rc = 1;
        goto done;
    }
    GitOid head;
    memset(&head, 0, sizeof head);
    const bool has_head = head_commit(repo, &head);
    if (has_head && git_repo_is_ancestor(repo, &theirs, &head)) {
        str_append(&o->out, SV_LIT("Already up to date.\n"));
        goto done;
    }
    if (has_head && !git_repo_is_ancestor(repo, &head, &theirs)) {
        if (ff_only) {
            str_append(&o->err, SV_LIT("fatal: Not possible to fast-forward, aborting.\n"));
            rc = 128;
            goto done;
        }
        *need_cli = true;  // a real merge: still the git CLI (see git.h)
        goto done;
    }
    {
        const Str *ff = git_config_get(&repo->config, SV_LIT("merge.ff"));
        if (ff && sv_eq_cstr(S(ff), "false")) {
            *need_cli = true;
            goto done;
        }
    }
    if (!load_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    if (has_head) commit_tree_map(repo, &head, &old_tree);
    commit_tree_map(repo, &theirs, &new_tree);
    if (!switch_trees(repo, &idx, &old_tree, &new_tree, "merge", o)) {
        rc = 1;
        goto done;
    }
    if (!save_index_or_fatal(repo, &idx, o)) {
        rc = 128;
        goto done;
    }
    str_appendf(&msg, "merge %.*s: Fast-forward", SVF(target));
    {
        GitOid expected;
        memset(&expected, 0, sizeof expected);
        if (has_head) expected = head;
        if (!git_repo_update_ref(repo, SV_LIT("HEAD"), &theirs, S(&msg), &err, &expected, false)) {
            fatal_err(o, &err);
            rc = 128;
            goto done;
        }
    }
    {
        Str text = STR_INIT;
        git_oid_append_hex(&text, has_head ? &head : &theirs);
        str_push(&text, '\n');
        write_text(S(&repo->git_dir), "/ORIG_HEAD", S(&text));
        str_free(&text);
    }
    str_append(&o->out, SV_LIT("Updating "));
    if (has_head) git_repo_abbrev(repo, &o->out, &head, -1);
    else str_append(&o->out, SV_LIT("0000000"));
    str_append(&o->out, SV_LIT(".."));
    git_repo_abbrev(repo, &o->out, &theirs, -1);
    str_append(&o->out, SV_LIT("\nFast-forward\n"));
    {
        GitCommit hc, tc;
        git_commit_init(&hc);
        git_commit_init(&tc);
        GitOid from_tree;
        memset(&from_tree, 0, sizeof from_tree);
        if (has_head && git_repo_read_commit(repo, &head, &hc)) from_tree = hc.tree;
        if (git_repo_read_commit(repo, &theirs, &tc)) {
            GitDiffPairs pairs = {NULL, 0, 0};
            git_diff_trees(repo, &from_tree, &tc.tree, NULL, &pairs);
            git_detect_renames(repo, &pairs, 50);
            GitDiffOptions dopt;
            git_diff_options_init(&dopt);
            git_format_stat(repo, &pairs, &dopt, &o->out);
            git_diff_pairs_free(&pairs);
        }
        git_commit_free(&hc);
        git_commit_free(&tc);
    }
done:
    git_tree_entries_free(&old_tree);
    git_tree_entries_free(&new_tree);
    git_index_free(&idx);
    str_free(&err);
    str_free(&msg);
    return rc;
}
