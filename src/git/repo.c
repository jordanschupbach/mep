// Repository discovery, refs (loose, packed, symbolic), reflogs, revision
// parsing, identities, upstream tracking.

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "git/git.h"
#include "git/odb.h"
#include "git/util.h"

static Str cat2(StrView a, const char *b) {
    Str s = str_from(a);
    str_append_cstr(&s, b);
    return s;
}

static bool exists_join(StrView dir, const char *name) {
    Str p = cat2(dir, name);
    const bool e = git_file_exists(str_cstr(&p));
    str_free(&p);
    return e;
}

static bool isdir_join(StrView dir, const char *name) {
    Str p = cat2(dir, name);
    const bool e = git_is_directory(str_cstr(&p));
    str_free(&p);
    return e;
}

static bool looks_like_git_dir(StrView dir) {
    if (!exists_join(dir, "/HEAD")) return false;
    if (exists_join(dir, "/commondir")) return true;
    return isdir_join(dir, "/objects") && isdir_join(dir, "/refs");
}

// Resolves a `.git` file ("gitdir: <path>") to the directory it names.
static bool read_git_file(StrView file, Str *out) {
    Str f = str_from(file), text = STR_INIT;
    bool ok = false;
    if (git_read_file(str_cstr(&f), &text)) {
        const StrView t = git_trim(str_view(&text));
        if (sv_starts_with(t, SV_LIT("gitdir:"))) {
            const StrView p = git_trim(sv_tail(t, 7));
            Str dir = git_dir_name(file);
            Str abs = git_absolute_path(p, str_view(&dir));
            str_free(out);
            *out = abs;
            str_free(&dir);
            ok = true;
        }
    }
    str_free(&f);
    str_free(&text);
    return ok;
}

static void repo_init_struct(GitRepo *r) {
    memset(r, 0, sizeof *r);
    git_config_init(&r->config);
    strmap_init(&r->packed, sizeof(GitOid));
    strmap_init(&r->packed_peeled, sizeof(GitOid));
    r->default_abbrev = -1;
}

void git_repo_free(GitRepo *r) {
    if (!r) return;
    str_free(&r->git_dir);
    str_free(&r->common_dir);
    str_free(&r->work_tree);
    str_free(&r->prefix);
    git_config_free(&r->config);
    git_odb_free(r->odb);
    strmap_free(&r->packed);
    strmap_free(&r->packed_peeled);
    free(r);
}

static void set_err(Str *err, const char *msg) {
    if (err) str_set(err, sv_from_cstr(msg));
}

static bool repo_init(GitRepo *r, StrView git_dir, StrView work_tree, StrView prefix, Str *err) {
    r->git_dir = git_real_path(git_dir);
    Str cd = STR_INIT, cdp = cat2(str_view(&r->git_dir), "/commondir");
    if (git_read_file(str_cstr(&cdp), &cd)) {
        Str abs = git_absolute_path(git_trim(str_view(&cd)), str_view(&r->git_dir));
        r->common_dir = git_real_path(str_view(&abs));
        str_free(&abs);
    } else {
        r->common_dir = str_from(str_view(&r->git_dir));
    }
    str_free(&cd);
    str_free(&cdp);
    r->work_tree = work_tree.len ? git_real_path(work_tree) : (Str)STR_INIT;
    r->prefix = str_from(prefix);
    git_config_load_standard(&r->config, str_view(&r->common_dir), str_view(&r->git_dir));
    if (r->work_tree.len && sv_eq(str_view(&r->common_dir), str_view(&r->git_dir))) {
        const Str *wt = git_config_get(&r->config, SV_LIT("core.worktree"));
        if (wt) {
            Str abs = git_absolute_path(str_view(wt), str_view(&r->git_dir));
            str_free(&r->work_tree);
            r->work_tree = git_real_path(str_view(&abs));
            str_free(&abs);
        }
    }
    const int64_t ver = git_config_get_int(&r->config, SV_LIT("core.repositoryformatversion"), 0);
    if (ver > 1) {
        if (err) {
            str_clear(err);
            str_appendf(err, "fatal: unknown repository format version %lld", (long long)ver);
        }
        return false;
    }
    const Str *fmt = git_config_get(&r->config, SV_LIT("extensions.objectformat"));
    if (fmt && !sv_eq_cstr(str_view(fmt), "sha1")) {
        if (err) {
            str_set(err, SV_LIT("fatal: unsupported object format "));
            str_append(err, str_view(fmt));
        }
        return false;
    }
    const Str *rs = git_config_get(&r->config, SV_LIT("extensions.refstorage"));
    if (rs && !sv_eq_cstr(str_view(rs), "files")) {
        set_err(err, "fatal: unsupported ref storage");
        return false;
    }
    Str od = cat2(str_view(&r->common_dir), "/objects");
    r->odb = git_odb_new(str_view(&od));
    str_free(&od);
    const char *env_od = getenv("GIT_OBJECT_DIRECTORY");
    if (env_od && *env_od) {
        git_odb_free(r->odb);
        r->odb = git_odb_new(sv_from_cstr(env_od));
    }
    return true;
}

static GitRepo *discover_done(GitRepo *r, bool ok) {
    if (ok) return r;
    git_repo_free(r);
    return NULL;
}

GitRepo *git_repo_discover(StrView start_in, Str *err) {
    Str start = git_real_path(start_in.len ? start_in : SV_LIT("."));
    GitRepo *repo = (GitRepo *)xmalloc(sizeof *repo);
    repo_init_struct(repo);
    GitRepo *result = NULL;
    StrList ceilings = STRLIST_INIT;
    Str dir = STR_INIT, dotgit = STR_INIT, gd = STR_INIT, prefix = STR_INIT;
    const char *env_dir = getenv("GIT_DIR");
    if (env_dir && *env_dir) {
        Str gdir = git_absolute_path(sv_from_cstr(env_dir), str_view(&start));
        Str wt = STR_INIT;
        const char *ewt = getenv("GIT_WORK_TREE");
        if (ewt && *ewt) {
            Str abs = git_absolute_path(sv_from_cstr(ewt), str_view(&start));
            wt = git_real_path(str_view(&abs));
            str_free(&abs);
        } else {
            wt = str_from(str_view(&start));
        }
        Str s1 = cat2(str_view(&start), "/"), w1 = cat2(str_view(&wt), "/");
        if (sv_starts_with(str_view(&s1), str_view(&w1)) && start.len > wt.len) {
            str_set(&prefix, sv_tail(str_view(&start), wt.len + 1));
            str_push(&prefix, '/');
        }
        str_free(&s1);
        str_free(&w1);
        result = discover_done(repo, repo_init(repo, str_view(&gdir), str_view(&wt), str_view(&prefix), err));
        repo = NULL;
        str_free(&gdir);
        str_free(&wt);
        goto done;
    }
    {
        const char *c = getenv("GIT_CEILING_DIRECTORIES");
        if (c) {
            const StrView s = sv_from_cstr(c);
            size_t pos = 0;
            while (pos <= s.len) {
                size_t colon = sv_find_char(s, ':', pos);
                if (colon == SV_NPOS) colon = s.len;
                const StrView d = sv_make(s.ptr + pos, colon - pos);
                if (d.len) {
                    Str rp = git_real_path(d);
                    strlist_push(&ceilings, str_view(&rp));
                    str_free(&rp);
                }
                pos = colon + 1;
            }
        }
    }
    dir = str_from(str_view(&start));
    for (;;) {
        str_free(&dotgit);
        dotgit = git_join_path(str_view(&dir), SV_LIT(".git"));
        str_clear(&gd);
        if (git_is_directory(str_cstr(&dotgit)) && looks_like_git_dir(str_view(&dotgit))) {
            str_set(&gd, str_view(&dotgit));
        } else if (git_file_exists(str_cstr(&dotgit)) && !git_is_directory(str_cstr(&dotgit)) &&
                   read_git_file(str_view(&dotgit), &gd) && looks_like_git_dir(str_view(&gd))) {
        } else {
            str_clear(&gd);
        }
        if (gd.len) {
            if (start.len > dir.len) {
                str_set(&prefix, sv_tail(str_view(&start), sv_eq_cstr(str_view(&dir), "/") ? 1 : dir.len + 1));
                str_push(&prefix, '/');
            }
            result = discover_done(repo, repo_init(repo, str_view(&gd), str_view(&dir), str_view(&prefix), err));
            repo = NULL;
            goto done;
        }
        if (looks_like_git_dir(str_view(&dir))) {
            // A bare repository (or we are inside a .git directory).
            GitConfig c;
            git_config_init(&c);
            Str cp = cat2(str_view(&dir), "/config");
            git_config_load_file(&c, str_cstr(&cp), 0);
            str_free(&cp);
            Str base = git_base_name(str_view(&dir));
            const bool bare = git_config_get_bool(&c, SV_LIT("core.bare"), false) || sv_eq_cstr(str_view(&base), ".git");
            str_free(&base);
            git_config_free(&c);
            if (bare) {
                result = discover_done(repo, repo_init(repo, str_view(&dir), SV_LIT(""), SV_LIT(""), err));
                repo = NULL;
                goto done;
            }
        }
        if (sv_eq_cstr(str_view(&dir), "/") || dir.len == 0) break;
        Str parent = git_dir_name(str_view(&dir));
        bool stop = sv_eq(str_view(&parent), str_view(&dir));
        for (size_t i = 0; !stop && i < ceilings.len; i++) stop = sv_eq(str_view(&ceilings.items[i]), str_view(&parent));
        if (stop) {
            str_free(&parent);
            break;
        }
        str_free(&dir);
        dir = parent;
    }
    set_err(err, "fatal: not a git repository (or any of the parent directories): .git");
done:
    if (repo) git_repo_free(repo);
    strlist_free(&ceilings);
    str_free(&start);
    str_free(&dir);
    str_free(&dotgit);
    str_free(&gd);
    str_free(&prefix);
    return result;
}

bool git_repo_is_bare(const GitRepo *r) { return r->work_tree.len == 0; }

void git_repo_reload_config(GitRepo *r) {
    git_config_load_standard(&r->config, str_view(&r->common_dir), str_view(&r->git_dir));
}

Str git_repo_index_file(const GitRepo *r) {
    const char *f = getenv("GIT_INDEX_FILE");
    if (f && *f) return git_absolute_path(sv_from_cstr(f), r->work_tree.len ? str_view(&r->work_tree) : str_view(&r->git_dir));
    return cat2(str_view(&r->git_dir), "/index");
}

Str git_repo_main_work_tree(const GitRepo *r) {
    if (sv_ends_with(str_view(&r->common_dir), SV_LIT("/.git"))) return str_from(sv_make(r->common_dir.ptr, r->common_dir.len - 5));
    if (sv_eq(str_view(&r->common_dir), str_view(&r->git_dir)) && r->work_tree.len) return str_from(str_view(&r->work_tree));
    return str_from(str_view(&r->common_dir));
}

// ------------------------------------------------------------ objects

bool git_repo_read(GitRepo *r, const GitOid *oid, GitObjType *type, Str *data) { return git_odb_read(r->odb, oid, type, data); }

bool git_repo_read_type(GitRepo *r, const GitOid *oid, GitObjType *type) {
    Str d = STR_INIT;
    const bool ok = git_odb_read(r->odb, oid, type, &d);
    str_free(&d);
    return ok;
}

bool git_repo_has(GitRepo *r, const GitOid *oid) { return git_odb_has(r->odb, oid); }

bool git_repo_write(GitRepo *r, GitObjType type, StrView data, GitOid *out, Str *err) {
    return git_odb_write_loose(r->odb, type, data, out, err);
}

bool git_repo_read_commit(GitRepo *r, const GitOid *oid, GitCommit *out) {
    GitObjType t = GIT_OBJ_NONE;
    Str d = STR_INIT;
    const bool ok = git_repo_read(r, oid, &t, &d) && t == GIT_OBJ_COMMIT && git_parse_commit(str_view(&d), out);
    str_free(&d);
    return ok;
}

bool git_repo_read_tree(GitRepo *r, const GitOid *oid, GitTreeEntries *out) {
    GitObjType t = GIT_OBJ_NONE;
    Str d = STR_INIT;
    const bool ok = git_repo_read(r, oid, &t, &d) && t == GIT_OBJ_TREE && git_parse_tree(str_view(&d), out);
    str_free(&d);
    return ok;
}

bool git_repo_read_blob(GitRepo *r, const GitOid *oid, Str *out) {
    GitObjType t = GIT_OBJ_NONE;
    return git_repo_read(r, oid, &t, out) && t == GIT_OBJ_BLOB;
}

bool git_repo_peel_to_commit(GitRepo *r, const GitOid *oid, GitOid *commit) {
    GitOid cur = *oid;
    Str d = STR_INIT;
    GitTag tag;
    memset(&tag, 0, sizeof tag);
    bool ok = false;
    for (int i = 0; i < 20; i++) {
        GitObjType t = GIT_OBJ_NONE;
        if (!git_repo_read(r, &cur, &t, &d)) break;
        if (t == GIT_OBJ_COMMIT) {
            *commit = cur;
            ok = true;
            break;
        }
        if (t != GIT_OBJ_TAG || !git_parse_tag(str_view(&d), &tag)) break;
        cur = tag.object;
    }
    str_free(&d);
    git_tag_free(&tag);
    return ok;
}

bool git_repo_peel_to_tree(GitRepo *r, const GitOid *oid, GitOid *tree) {
    GitOid cur = *oid;
    Str d = STR_INIT;
    GitTag tag;
    memset(&tag, 0, sizeof tag);
    GitCommit c;
    git_commit_init(&c);
    bool ok = false;
    for (int i = 0; i < 20; i++) {
        GitObjType t = GIT_OBJ_NONE;
        if (!git_repo_read(r, &cur, &t, &d)) break;
        if (t == GIT_OBJ_TREE) {
            *tree = cur;
            ok = true;
            break;
        }
        if (t == GIT_OBJ_COMMIT) {
            if (git_parse_commit(str_view(&d), &c)) {
                *tree = c.tree;
                ok = true;
            }
            break;
        }
        if (t != GIT_OBJ_TAG || !git_parse_tag(str_view(&d), &tag)) break;
        cur = tag.object;
    }
    str_free(&d);
    git_tag_free(&tag);
    git_commit_free(&c);
    return ok;
}

bool git_repo_flatten_tree(GitRepo *r, const GitOid *tree, GitTreeEntries *out, StrView prefix) {
    GitTreeEntries ents = {NULL, 0, 0};
    bool ok = git_repo_read_tree(r, tree, &ents);
    for (size_t i = 0; ok && i < ents.len; i++) {
        GitTreeEntry *e = &ents.items[i];
        Str path = str_from(prefix);
        str_append(&path, str_view(&e->name));
        if (git_tree_entry_is_tree(e)) {
            str_push(&path, '/');
            ok = git_repo_flatten_tree(r, &e->oid, out, str_view(&path));
        } else {
            git_tree_entries_push(out, e->mode, str_view(&path), &e->oid);
        }
        str_free(&path);
    }
    git_tree_entries_free(&ents);
    return ok;
}

bool git_repo_flatten_tree_map(GitRepo *r, const GitOid *tree, GitTreeEntries *out) {
    git_tree_entries_clear(out);
    const bool ok = git_repo_flatten_tree(r, tree, out, SV_LIT(""));
    git_tree_map_sort(out);
    return ok;
}

int git_repo_default_abbrev(GitRepo *r) {
    if (r->default_abbrev > 0) return r->default_abbrev;
    int len = -1;
    const Str *v = git_config_get(&r->config, SV_LIT("core.abbrev"));
    if (v) {
        if (sv_eq_cstr(str_view(v), "no")) {
            len = 40;
        } else if (!sv_eq_cstr(str_view(v), "auto")) {
            const int n = atoi(str_cstr(v));
            len = n < 4 ? 4 : n > 40 ? 40 : n;
        }
    }
    if (len < 0) {
        const uint64_t count = git_odb_approx_count(r->odb);
        int msb = 0;
        for (uint64_t c = count; c > 1; c >>= 1) msb++;
        len = msb + 1;
        len = (len + 1) / 2;
        if (len < 7) len = 7;
    }
    r->default_abbrev = len;
    return len;
}

void git_repo_abbrev(GitRepo *r, Str *out, const GitOid *oid, int len) {
    if (len < 0) len = git_repo_default_abbrev(r);
    char hex[41];
    git_oid_hex(oid, hex);
    if (len >= 40) {
        str_append_n(out, hex, 40);
        return;
    }
    int need = git_odb_max_common_prefix(r->odb, oid) + 1;
    if (need > 40) need = 40;
    str_append_n(out, hex, (size_t)(len > need ? len : need));
}

bool git_repo_resolve_prefix(GitRepo *r, StrView hex, GitOid *out, bool *ambiguous) {
    if (ambiguous) *ambiguous = false;
    if (hex.len < 4 || hex.len > 40) return false;
    for (size_t i = 0; i < hex.len; i++)
        if (!isxdigit((unsigned char)hex.ptr[i])) return false;
    Str lower = str_from(hex);
    for (size_t i = 0; i < lower.len; i++) lower.ptr[i] = (char)tolower((unsigned char)lower.ptr[i]);
    bool ok = false;
    if (lower.len == 40) {
        ok = git_oid_from_hex(str_view(&lower), out) && git_repo_has(r, out);
    } else {
        GitOids found = {NULL, 0, 0};
        git_odb_find_prefix(r->odb, str_view(&lower), &found, 2);
        if (found.len == 1) {
            *out = found.items[0];
            ok = true;
        } else if (found.len > 1 && ambiguous) {
            *ambiguous = true;
        }
        array_free(&found);
    }
    str_free(&lower);
    return ok;
}

// ------------------------------------------------------------ refs

static bool is_per_worktree_ref(StrView name) {
    if (!sv_starts_with(name, SV_LIT("refs/"))) return true;  // HEAD, ORIG_HEAD, MERGE_HEAD, ...
    return sv_starts_with(name, SV_LIT("refs/bisect/")) || sv_starts_with(name, SV_LIT("refs/worktree/")) ||
           sv_starts_with(name, SV_LIT("refs/rewritten/"));
}

static StrView ref_base(const GitRepo *r, StrView name) {
    return is_per_worktree_ref(name) ? str_view(&r->git_dir) : str_view(&r->common_dir);
}

Str git_repo_ref_file(const GitRepo *r, StrView name) {
    Str s = str_from(ref_base(r, name));
    str_push(&s, '/');
    str_append(&s, name);
    return s;
}

Str git_repo_log_file(const GitRepo *r, StrView name) {
    Str s = str_from(ref_base(r, name));
    str_append(&s, SV_LIT("/logs/"));
    str_append(&s, name);
    return s;
}

static void load_packed_refs(GitRepo *r) {
    if (r->packed_loaded) return;
    r->packed_loaded = true;
    strmap_clear(&r->packed);
    strmap_clear(&r->packed_peeled);
    Str text = STR_INIT, path = cat2(str_view(&r->common_dir), "/packed-refs"), last = STR_INIT;
    if (git_read_file(str_cstr(&path), &text)) {
        size_t pos = 0;
        while (pos < text.len) {
            size_t nl = sv_find_char(str_view(&text), '\n', pos);
            if (nl == SV_NPOS) nl = text.len;
            const StrView line = sv_make(text.ptr + pos, nl - pos);
            pos = nl + 1;
            if (line.len == 0 || line.ptr[0] == '#') continue;
            if (line.ptr[0] == '^') {
                GitOid o;
                StrView hex = sv_tail(line, 1);
                if (hex.len > 40) hex.len = 40;
                if (last.len && git_oid_from_hex(hex, &o)) *(GitOid *)strmap_put(&r->packed_peeled, str_view(&last), NULL) = o;
                continue;
            }
            if (line.len < 42) continue;
            GitOid o;
            if (!git_oid_from_hex(sv_make(line.ptr, 40), &o)) continue;
            str_set(&last, sv_tail(line, 41));
            while (last.len && (last.ptr[last.len - 1] == '\r' || last.ptr[last.len - 1] == ' ')) str_truncate(&last, last.len - 1);
            *(GitOid *)strmap_put(&r->packed, str_view(&last), NULL) = o;
        }
    }
    str_free(&text);
    str_free(&path);
    str_free(&last);
}

bool git_repo_read_ref_raw(GitRepo *r, StrView name, GitOid *oid, Str *symref) {
    str_clear(symref);
    Str path = git_repo_ref_file(r, name), text = STR_INIT;
    bool ok = false;
    if (git_read_file(str_cstr(&path), &text)) {
        const StrView t = git_trim(str_view(&text));
        if (sv_starts_with(t, SV_LIT("ref:"))) {
            str_set(symref, git_trim(sv_tail(t, 4)));
            ok = true;
        } else {
            ok = t.len >= 40 && git_oid_from_hex(sv_make(t.ptr, 40), oid);
        }
    } else if (sv_starts_with(name, SV_LIT("refs/"))) {
        load_packed_refs(r);
        const GitOid *o = (const GitOid *)strmap_get(&r->packed, name);
        if (o) {
            *oid = *o;
            ok = true;
        }
    }
    str_free(&path);
    str_free(&text);
    return ok;
}

bool git_repo_resolve(GitRepo *r, StrView name, GitOid *out, Str *final_ref) {
    Str cur = str_from(name), sym = STR_INIT;
    bool ok = false;
    for (int depth = 0; depth < 6; depth++) {
        GitOid o;
        memset(&o, 0, sizeof o);
        if (!git_repo_read_ref_raw(r, str_view(&cur), &o, &sym)) break;
        if (sym.len == 0) {
            *out = o;
            if (final_ref) str_set(final_ref, str_view(&cur));
            ok = true;
            break;
        }
        str_set(&cur, str_view(&sym));
    }
    str_free(&cur);
    str_free(&sym);
    return ok;
}

bool git_repo_ref_exists(GitRepo *r, StrView name) {
    GitOid o;
    Str s = STR_INIT;
    const bool ok = git_repo_read_ref_raw(r, name, &o, &s);
    str_free(&s);
    return ok;
}

void git_repo_head_ref(GitRepo *r, Str *out) {
    GitOid o;
    // An unborn HEAD still has a symref file; read_ref_raw handles it.
    if (!git_repo_read_ref_raw(r, SV_LIT("HEAD"), &o, out)) str_clear(out);
}

void git_ref_entries_free(GitRefEntries *r) {
    for (size_t i = 0; i < r->len; i++) {
        str_free(&r->items[i].name);
        str_free(&r->items[i].symref);
    }
    array_free(r);
}

// The (name -> RefEntry) map being collected by list_refs.
typedef struct RefMap {
    StrMap m;  // name -> GitRefEntry (name/symref owned)
} RefMap;

static void refmap_put(RefMap *rm, StrView name, const GitOid *oid, StrView symref) {
    bool added = false;
    GitRefEntry *e = (GitRefEntry *)strmap_put(&rm->m, name, &added);
    str_set(&e->name, name);
    e->oid = *oid;
    str_set(&e->symref, symref);
}

static void list_refs_walk(GitRepo *r, StrView dir, StrView rel, StrView prefix, RefMap *all) {
    GitDirEntries ents = {NULL, 0, 0};
    Str d = str_from(dir);
    const bool listed = git_list_dir(str_cstr(&d), &ents);
    str_free(&d);
    for (size_t i = 0; listed && i < ents.len; i++) {
        const GitDirEntry *e = &ents.items[i];
        Str name = str_from(rel), path = str_from(dir);
        str_append(&name, str_view(&e->name));
        str_push(&path, '/');
        str_append(&path, str_view(&e->name));
        if (e->kind == GIT_DIRENT_DIR) {
            str_push(&name, '/');
            list_refs_walk(r, str_view(&path), str_view(&name), prefix, all);
        } else if (!sv_ends_with(str_view(&e->name), SV_LIT(".lock")) && sv_starts_with(str_view(&name), prefix)) {
            Str text = STR_INIT;
            if (git_read_file(str_cstr(&path), &text)) {
                const StrView t = git_trim(str_view(&text));
                GitOid oid;
                memset(&oid, 0, sizeof oid);
                if (sv_starts_with(t, SV_LIT("ref:"))) {
                    const StrView sym = git_trim(sv_tail(t, 4));
                    if (git_repo_resolve(r, sym, &oid, NULL)) refmap_put(all, str_view(&name), &oid, sym);
                } else if (t.len >= 40 && git_oid_from_hex(sv_make(t.ptr, 40), &oid)) {
                    refmap_put(all, str_view(&name), &oid, SV_LIT(""));
                }
            }
            str_free(&text);
        }
        str_free(&name);
        str_free(&path);
    }
    git_dir_entries_free(&ents);
}

void git_repo_list_refs(GitRepo *r, StrView prefix, GitRefEntries *out) {
    git_ref_entries_free(out);
    RefMap all;
    strmap_init(&all.m, sizeof(GitRefEntry));
    load_packed_refs(r);
    for (size_t i = 0; i < strmap_len(&r->packed); i++) {
        const StrView name = strmap_key_at(&r->packed, i);
        if (!sv_starts_with(name, prefix)) continue;
        refmap_put(&all, name, (const GitOid *)strmap_value_at(&r->packed, i), SV_LIT(""));
    }
    Str refs = cat2(str_view(&r->common_dir), "/refs");
    list_refs_walk(r, str_view(&refs), SV_LIT("refs/"), prefix, &all);
    str_free(&refs);
    size_t *order = strmap_sorted_order(&all.m);
    for (size_t i = 0; i < strmap_len(&all.m); i++) array_push(out, *(GitRefEntry *)strmap_value_at(&all.m, order[i]));
    free(order);
    strmap_free(&all.m);
}

void git_reflog_entries_free(GitReflogEntries *r) {
    for (size_t i = 0; i < r->len; i++) {
        git_signature_free(&r->items[i].who);
        str_free(&r->items[i].message);
    }
    array_free(r);
}

static void append_reflog_line(Str *out, const GitOid *old_oid, const GitOid *new_oid, const GitSignature *who,
                               StrView msg) {
    git_oid_append_hex(out, old_oid);
    str_push(out, ' ');
    git_oid_append_hex(out, new_oid);
    str_push(out, ' ');
    git_format_signature(out, who);
    if (msg.len) {
        str_push(out, '\t');
        str_append(out, msg);
    }
    str_push(out, '\n');
}

void git_repo_append_reflog(GitRepo *r, StrView name, const GitOid *old_oid, const GitOid *new_oid, StrView msg, bool force) {
    Str path = git_repo_log_file(r, name);
    const bool log_all = git_config_get_bool(&r->config, SV_LIT("core.logallrefupdates"), !git_repo_is_bare(r));
    const bool should =
        force || git_file_exists(str_cstr(&path)) ||
        (log_all && (sv_eq_cstr(name, "HEAD") || sv_starts_with(name, SV_LIT("refs/heads/")) ||
                     sv_starts_with(name, SV_LIT("refs/remotes/")) || sv_starts_with(name, SV_LIT("refs/notes/"))));
    if (!should) {
        str_free(&path);
        return;
    }
    GitSignature who;
    memset(&who, 0, sizeof who);
    if (!git_repo_ident(r, true, &who, NULL)) {
        str_set(&who.name, SV_LIT("mep"));
        str_set(&who.email, SV_LIT("mep@localhost"));
        who.time = git_now_seconds();
        who.tz = git_local_tz_minutes(who.time);
        str_clear(&who.tz_str);
        git_format_tz(&who.tz_str, who.tz);
    }
    // git's copy_reflog_msg: whitespace runs become one space, trailing stripped.
    Str m = STR_INIT;
    bool wasspace = true;
    for (size_t i = 0; i < msg.len; i++) {
        const char c = msg.ptr[i];
        const bool sp = isspace((unsigned char)c) != 0;
        if (wasspace && sp) continue;
        wasspace = sp;
        str_push(&m, sp ? ' ' : c);
    }
    while (m.len && m.ptr[m.len - 1] == ' ') str_truncate(&m, m.len - 1);
    Str line = STR_INIT, existing = STR_INIT, dir = git_dir_name(str_view(&path));
    append_reflog_line(&line, old_oid, new_oid, &who, str_view(&m));
    git_make_dirs(str_cstr(&dir));
    git_read_file(str_cstr(&path), &existing);
    str_append(&existing, str_view(&line));
    git_write_file(str_cstr(&path), str_view(&existing), false);
    git_signature_free(&who);
    str_free(&m);
    str_free(&line);
    str_free(&existing);
    str_free(&dir);
    str_free(&path);
}

bool git_repo_update_ref(GitRepo *r, StrView name_in, const GitOid *new_oid, StrView msg, Str *err,
                         const GitOid *expected_old, bool force_reflog) {
    Str name = str_from(name_in), sym = STR_INIT, head = STR_INIT;
    bool via_head = false, ok = false;
    if (sv_eq_cstr(name_in, "HEAD")) {
        git_repo_head_ref(r, &head);
        if (head.len) {
            str_set(&name, str_view(&head));
            via_head = true;
        }
    }
    GitOid old_oid;
    memset(&old_oid, 0, sizeof old_oid);
    const bool existed = git_repo_read_ref_raw(r, str_view(&name), &old_oid, &sym) && sym.len == 0;
    if (!existed) memset(&old_oid, 0, sizeof old_oid);
    if (expected_old && !git_oid_eq(expected_old, &old_oid)) {
        if (err) {
            str_set(err, SV_LIT("cannot lock ref '"));
            str_append(err, str_view(&name));
            str_append(err, SV_LIT("': is at "));
            git_oid_append_hex(err, &old_oid);
            str_append(err, SV_LIT(" but expected "));
            git_oid_append_hex(err, expected_old);
        }
        goto done;
    }
    {
        Str path = git_repo_ref_file(r, str_view(&name)), dir = git_dir_name(str_view(&path)), content = STR_INIT;
        git_make_dirs(str_cstr(&dir));
        git_oid_append_hex(&content, new_oid);
        str_push(&content, '\n');
        ok = git_write_file_atomic(str_cstr(&path), str_view(&content), err, NULL);
        str_free(&path);
        str_free(&dir);
        str_free(&content);
    }
    if (!ok) goto done;
    git_repo_append_reflog(r, str_view(&name), &old_oid, new_oid, msg, force_reflog);
    if (!via_head && !sv_eq_cstr(str_view(&name), "HEAD")) {
        git_repo_head_ref(r, &head);
        if (sv_eq(str_view(&head), str_view(&name))) via_head = true;
    }
    if (via_head) git_repo_append_reflog(r, SV_LIT("HEAD"), &old_oid, new_oid, msg, false);
done:
    str_free(&name);
    str_free(&sym);
    str_free(&head);
    return ok;
}

bool git_repo_set_symbolic_ref(GitRepo *r, StrView name, StrView target, StrView msg, Str *err) {
    GitOid old_oid, new_oid;
    memset(&old_oid, 0, sizeof old_oid);
    memset(&new_oid, 0, sizeof new_oid);
    git_repo_resolve(r, name, &old_oid, NULL);
    git_repo_resolve(r, target, &new_oid, NULL);
    Str path = git_repo_ref_file(r, name), dir = git_dir_name(str_view(&path)), content = str_from_cstr("ref: ");
    git_make_dirs(str_cstr(&dir));
    str_append(&content, target);
    str_push(&content, '\n');
    const bool ok = git_write_file_atomic(str_cstr(&path), str_view(&content), err, NULL);
    if (ok && msg.len) git_repo_append_reflog(r, name, &old_oid, &new_oid, msg, false);
    str_free(&path);
    str_free(&dir);
    str_free(&content);
    return ok;
}

bool git_repo_delete_ref(GitRepo *r, StrView name, Str *err) {
    Str path = git_repo_ref_file(r, name);
    bool removed = false, ok = true;
    if (git_file_exists(str_cstr(&path))) {
        removed = git_remove_file(str_cstr(&path));
        Str stop = cat2(ref_base(r, name), "/refs");
        git_remove_empty_parents(str_view(&path), str_view(&stop));
        str_free(&stop);
    }
    load_packed_refs(r);
    if (strmap_get(&r->packed, name)) {
        Str text = STR_INIT, out = STR_INIT, pr = cat2(str_view(&r->common_dir), "/packed-refs");
        git_read_file(str_cstr(&pr), &text);
        size_t pos = 0;
        bool skip_peel = false;
        while (pos < text.len) {
            size_t nl = sv_find_char(str_view(&text), '\n', pos);
            if (nl == SV_NPOS) nl = text.len;
            const StrView line = sv_make(text.ptr + pos, nl - pos);
            pos = nl + 1;
            if (line.len && line.ptr[0] == '^') {
                if (!skip_peel) {
                    str_append(&out, line);
                    str_push(&out, '\n');
                }
                continue;
            }
            skip_peel = false;
            if (line.len > 41 && line.ptr[0] != '#' && sv_eq(sv_tail(line, 41), name)) {
                skip_peel = true;
                continue;
            }
            str_append(&out, line);
            str_push(&out, '\n');
        }
        ok = git_write_file_atomic(str_cstr(&pr), str_view(&out), err, NULL);
        if (ok) {
            r->packed_loaded = false;
            removed = true;
        }
        str_free(&text);
        str_free(&out);
        str_free(&pr);
    }
    if (ok) {
        Str log = git_repo_log_file(r, name);
        if (git_file_exists(str_cstr(&log))) {
            git_remove_file(str_cstr(&log));
            Str stop = cat2(ref_base(r, name), "/logs");
            git_remove_empty_parents(str_view(&log), str_view(&stop));
            str_free(&stop);
        }
        str_free(&log);
        if (!removed && err) {
            str_set(err, SV_LIT("ref "));
            str_append(err, name);
            str_append(err, SV_LIT(" not found"));
        }
    }
    str_free(&path);
    return ok && removed;
}

void git_repo_read_reflog(GitRepo *r, StrView name, GitReflogEntries *out) {
    git_reflog_entries_free(out);
    Str path = git_repo_log_file(r, name), text = STR_INIT;
    if (git_read_file(str_cstr(&path), &text)) {
        size_t pos = 0;
        while (pos < text.len) {
            size_t nl = sv_find_char(str_view(&text), '\n', pos);
            if (nl == SV_NPOS) nl = text.len;
            const StrView line = sv_make(text.ptr + pos, nl - pos);
            pos = nl + 1;
            if (line.len < 83) continue;
            GitReflogEntry e;
            memset(&e, 0, sizeof e);
            if (!git_oid_from_hex(sv_make(line.ptr, 40), &e.old_oid) || !git_oid_from_hex(sv_make(line.ptr + 41, 40), &e.new_oid))
                continue;
            const StrView rest = sv_tail(line, 82);
            const size_t tab = sv_find_char(rest, '\t', 0);
            git_parse_signature(tab == SV_NPOS ? rest : sv_make(rest.ptr, tab), &e.who);
            if (tab != SV_NPOS) str_set(&e.message, sv_tail(rest, tab + 1));
            array_push(out, e);
        }
    }
    str_free(&path);
    str_free(&text);
}

bool git_repo_write_reflog(GitRepo *r, StrView name, const GitReflogEntries *entries) {
    Str text = STR_INIT;
    for (size_t i = 0; i < entries->len; i++) {
        const GitReflogEntry *e = &entries->items[i];
        append_reflog_line(&text, &e->old_oid, &e->new_oid, &e->who, str_view(&e->message));
    }
    Str path = git_repo_log_file(r, name), dir = git_dir_name(str_view(&path));
    git_make_dirs(str_cstr(&dir));
    const bool ok = git_write_file_atomic(str_cstr(&path), str_view(&text), NULL, NULL);
    str_free(&text);
    str_free(&path);
    str_free(&dir);
    return ok;
}

static const char *const kRevParseRules[] = {"%s", "refs/%s", "refs/tags/%s", "refs/heads/%s", "refs/remotes/%s",
                                             "refs/remotes/%s/HEAD"};

static Str apply_rule(const char *rule, StrView s) {
    const char *p = strstr(rule, "%s");
    Str out = str_from(sv_make(rule, (size_t)(p - rule)));
    str_append(&out, s);
    str_append_cstr(&out, p + 2);
    return out;
}

// If `ref` matches `rule`, sets the short part.
static bool match_rule(const char *rule, StrView ref, Str *short_name) {
    const char *p = strstr(rule, "%s");
    const StrView pre = sv_make(rule, (size_t)(p - rule)), post = sv_from_cstr(p + 2);
    if (ref.len <= pre.len + post.len) return false;
    if (!sv_starts_with(ref, pre) || !sv_ends_with(ref, post)) return false;
    str_set(short_name, sv_make(ref.ptr + pre.len, ref.len - pre.len - post.len));
    return true;
}

void git_repo_shorten_ref(GitRepo *r, StrView full, Str *out) {
    const int nr = 6;
    Str short_name = STR_INIT;
    for (int i = nr - 1; i > 0; --i) {
        if (!match_rule(kRevParseRules[i], full, &short_name)) continue;
        int j;
        for (j = 0; j < i; j++) {
            Str cand = apply_rule(kRevParseRules[j], str_view(&short_name));
            const bool e = git_repo_ref_exists(r, str_view(&cand));
            str_free(&cand);
            if (e) break;
        }
        if (j == i) {
            str_set(out, str_view(&short_name));
            str_free(&short_name);
            return;
        }
    }
    str_set(out, full);
    str_free(&short_name);
}

static bool is_pseudo_ref(StrView n) {
    if (n.len == 0) return false;
    for (size_t i = 0; i < n.len; i++)
        if (!(isupper((unsigned char)n.ptr[i]) || n.ptr[i] == '_')) return false;
    return sv_ends_with(n, SV_LIT("HEAD")) || sv_eq_cstr(n, "AUTO_MERGE");
}

void git_repo_dwim_ref(GitRepo *r, StrView name, Str *out) {
    if (sv_eq_cstr(name, "HEAD") || sv_eq_cstr(name, "@")) {
        str_set(out, SV_LIT("HEAD"));
        return;
    }
    for (size_t i = 0; i < sizeof kRevParseRules / sizeof kRevParseRules[0]; i++) {
        Str full = apply_rule(kRevParseRules[i], name);
        if (sv_starts_with(str_view(&full), SV_LIT("refs/")) || is_pseudo_ref(str_view(&full))) {
            GitOid o;
            if (git_repo_resolve(r, str_view(&full), &o, NULL)) {
                str_free(out);
                *out = full;
                return;
            }
        }
        str_free(&full);
    }
    str_clear(out);
}

// ------------------------------------------------------------ revisions

bool git_repo_rev_parse(GitRepo *r, StrView spec, GitOid *out, Str *err) {
    return git_repo_rev_parse_mode(r, spec, out, NULL, err);
}

static bool rp_fail(Str *err, Str *msg) {
    if (err) str_set(err, str_view(msg));
    str_free(msg);
    return false;
}

static bool rp_fail3(Str *err, const char *a, StrView b, const char *c) {
    Str m = str_from_cstr(a);
    str_append(&m, b);
    str_append_cstr(&m, c);
    return rp_fail(err, &m);
}

// ./ and ../ are relative to the current directory, anything else to the top.
static Str resolve_path(const GitRepo *r, StrView p) {
    if (sv_starts_with(p, SV_LIT("./")) || sv_starts_with(p, SV_LIT("../")) || sv_eq_cstr(p, ".") || sv_eq_cstr(p, "..")) {
        Str j = str_from(str_view(&r->prefix));
        str_append(&j, p);
        Str n = git_normalize_path(str_view(&j));
        str_free(&j);
        if (sv_eq_cstr(str_view(&n), ".")) str_clear(&n);
        return n;
    }
    return str_from(p);
}

static bool all_digits(StrView s) {
    if (s.len == 0) return false;
    for (size_t i = 0; i < s.len; i++)
        if (!isdigit((unsigned char)s.ptr[i])) return false;
    return true;
}

static bool rp_index_path(GitRepo *r, StrView spec, GitOid *out, uint32_t *mode, Str *err) {
    int stage = 0;
    StrView p = sv_tail(spec, 1);
    if (p.len >= 2 && p.ptr[0] >= '0' && p.ptr[0] <= '3' && p.ptr[1] == ':') {
        stage = p.ptr[0] - '0';
        p = sv_tail(p, 2);
    }
    Str path = resolve_path(r, p), ifile = git_repo_index_file(r);
    GitIndex idx;
    git_index_init(&idx);
    git_index_load(&idx, str_cstr(&ifile), NULL);
    const long i = git_index_find(&idx, str_view(&path), stage);
    bool ok = false;
    if (i < 0) {
        Str wp = STR_INIT;
        if (r->work_tree.len) {
            wp = str_from(str_view(&r->work_tree));
            str_push(&wp, '/');
            str_append(&wp, str_view(&path));
        }
        if (r->work_tree.len && git_file_exists(str_cstr(&wp)))
            rp_fail3(err, "fatal: path '", str_view(&path), "' exists on disk, but not in the index");
        else
            rp_fail3(err, "fatal: path '", str_view(&path), "' does not exist (neither on disk nor in the index)");
        str_free(&wp);
    } else {
        *out = idx.items[i].oid;
        if (mode) *mode = idx.items[i].mode;
        ok = true;
    }
    git_index_free(&idx);
    str_free(&path);
    str_free(&ifile);
    return ok;
}

static bool rp_tree_path(GitRepo *r, StrView spec, size_t colon, GitOid *out, uint32_t *mode, Str *err) {
    const StrView rev = sv_make(spec.ptr, colon);
    Str path = resolve_path(r, sv_tail(spec, colon + 1));
    GitOid base, tree;
    bool ok = false;
    GitTreeEntries ents = {NULL, 0, 0};
    if (!git_repo_rev_parse_mode(r, rev, &base, NULL, err)) goto done;
    if (!git_repo_peel_to_tree(r, &base, &tree)) {
        rp_fail3(err, "fatal: invalid object name '", rev, "'.");
        goto done;
    }
    if (path.len == 0) {
        *out = tree;
        if (mode) *mode = 040000;
        ok = true;
        goto done;
    }
    {
        GitOid cur = tree;
        uint32_t cur_mode = 040000;
        size_t pos = 0;
        while (pos <= path.len) {
            size_t slash = sv_find_char(str_view(&path), '/', pos);
            if (slash == SV_NPOS) slash = path.len;
            const StrView comp = sv_make(path.ptr + pos, slash - pos);
            pos = slash + 1;
            if (comp.len == 0) continue;
            if (!git_repo_read_tree(r, &cur, &ents)) {
                memset(&cur, 0, sizeof cur);
                break;
            }
            bool found = false;
            for (size_t k = 0; k < ents.len; k++) {
                if (sv_eq(str_view(&ents.items[k].name), comp)) {
                    cur = ents.items[k].oid;
                    cur_mode = ents.items[k].mode;
                    found = true;
                    break;
                }
            }
            if (!found) {
                Str wp = STR_INIT, m = STR_INIT;
                if (r->work_tree.len) {
                    wp = str_from(str_view(&r->work_tree));
                    str_push(&wp, '/');
                    str_append(&wp, str_view(&path));
                }
                str_append(&m, SV_LIT("fatal: path '"));
                str_append(&m, str_view(&path));
                if (r->work_tree.len && git_file_exists(str_cstr(&wp))) str_append(&m, SV_LIT("' exists on disk, but not in '"));
                else str_append(&m, SV_LIT("' does not exist in '"));
                str_append(&m, rev);
                str_push(&m, '\'');
                rp_fail(err, &m);
                str_free(&wp);
                goto done;
            }
        }
        *out = cur;
        if (mode) *mode = cur_mode;
        ok = true;
    }
done:
    git_tree_entries_free(&ents);
    str_free(&path);
    return ok;
}

static size_t read_count(StrView spec, size_t *i) {
    size_t n = 1;
    if (*i < spec.len && isdigit((unsigned char)spec.ptr[*i])) {
        n = 0;
        while (*i < spec.len && isdigit((unsigned char)spec.ptr[*i])) n = n * 10 + (size_t)(spec.ptr[(*i)++] - '0');
    }
    return n;
}

bool git_repo_rev_parse_mode(GitRepo *r, StrView spec, GitOid *out, uint32_t *mode, Str *err) {
    // :path, :N:path -- the index
    if (spec.len > 1 && spec.ptr[0] == ':' && spec.ptr[1] != '/') return rp_index_path(r, spec, out, mode, err);
    // rev:path
    {
        int depth = 0;
        for (size_t i = 0; i < spec.len; i++) {
            if (spec.ptr[i] == '{') depth++;
            else if (spec.ptr[i] == '}') depth--;
            else if (spec.ptr[i] == ':' && depth == 0) return rp_tree_path(r, spec, i, out, mode, err);
        }
    }
    // base + suffixes: the base name ends at the first ~ or ^ (or @{ that isn't the whole thing).
    size_t end = spec.len;
    for (size_t k = 0; k < spec.len; k++) {
        if (spec.ptr[k] == '~' || spec.ptr[k] == '^') {
            end = k;
            break;
        }
        if (spec.ptr[k] == '@' && k + 1 < spec.len && spec.ptr[k + 1] == '{') {
            end = k;
            break;
        }
    }
    Str base = str_from(sv_make(spec.ptr, end)), ref = STR_INIT;
    size_t i = end;
    GitOid cur;
    memset(&cur, 0, sizeof cur);
    bool ok = false;
    GitCommit cm;
    git_commit_init(&cm);
    if (base.len == 0 || sv_eq_cstr(str_view(&base), "@")) str_set(&base, SV_LIT("HEAD"));
    if (i < spec.len && spec.ptr[i] == '@' && i + 1 < spec.len && spec.ptr[i + 1] == '{') {
        // reflog / upstream selector right after the name
        const size_t close = sv_find_char(spec, '}', i);
        if (close == SV_NPOS) {
            rp_fail3(err, "fatal: bad revision '", spec, "'");
            goto done;
        }
        const StrView sel = sv_make(spec.ptr + i + 2, close - i - 2);
        i = close + 1;
        git_repo_dwim_ref(r, str_view(&base), &ref);
        if (sv_eq_cstr(sel, "u") || sv_eq_cstr(sel, "upstream") || sv_eq_cstr(sel, "push")) {
            if (sv_eq_cstr(str_view(&ref), "HEAD")) git_repo_head_ref(r, &ref);
            Str up = STR_INIT;
            git_repo_upstream_of(r, str_view(&ref), &up);
            const bool found = up.len && git_repo_resolve(r, str_view(&up), &cur, NULL);
            str_free(&up);
            if (!found) {
                rp_fail3(err, "fatal: no upstream configured for branch '", str_view(&base), "'");
                goto done;
            }
        } else {
            if (!all_digits(sel)) {
                rp_fail3(err, "fatal: unsupported reflog selector '", sel, "'");
                goto done;
            }
            if (ref.len == 0) {
                // stash@{0} where refs/stash exists, etc.
                rp_fail3(err, "fatal: ambiguous argument '", spec, "': unknown revision or path not in the working tree.");
                goto done;
            }
            GitReflogEntries log = {NULL, 0, 0};
            git_repo_read_reflog(r, str_view(&ref), &log);
            Str sel_s = str_from(sel);
            const size_t n = (size_t)strtoul(str_cstr(&sel_s), NULL, 10);
            str_free(&sel_s);
            bool bad = false;
            if (n == 0 && log.len == 0) {
                if (!git_repo_resolve(r, str_view(&ref), &cur, NULL)) {
                    rp_fail3(err, "fatal: bad revision '", spec, "'");
                    bad = true;
                }
            } else if (n >= log.len) {
                if (err) {
                    str_set(err, SV_LIT("fatal: log for '"));
                    str_append(err, str_view(&base));
                    str_appendf(err, "' only has %zu entries", log.len);
                }
                bad = true;
            } else {
                cur = log.items[log.len - 1 - n].new_oid;
            }
            git_reflog_entries_free(&log);
            if (bad) goto done;
        }
    } else {
        git_repo_dwim_ref(r, str_view(&base), &ref);
        if (ref.len) {
            git_repo_resolve(r, str_view(&ref), &cur, NULL);
        } else {
            bool amb = false;
            if (!git_repo_resolve_prefix(r, str_view(&base), &cur, &amb)) {
                if (amb) {
                    rp_fail3(err, "error: short object ID ", str_view(&base), " is ambiguous");
                } else {
                    rp_fail3(err, "fatal: ambiguous argument '", spec,
                             "': unknown revision or path not in the working tree.\nUse '--' to separate paths from "
                             "revisions, like this:\n'git <command> [<revision>...] -- [<file>...]'");
                }
                goto done;
            }
        }
    }
    while (i < spec.len) {
        const char c = spec.ptr[i++];
        if (c == '~') {
            const size_t n = read_count(spec, &i);
            for (size_t k = 0; k < n; k++) {
                GitOid commit;
                if (!git_repo_peel_to_commit(r, &cur, &commit) || !git_repo_read_commit(r, &commit, &cm) || cm.parents.len == 0) {
                    rp_fail3(err, "fatal: ambiguous argument '", spec, "': unknown revision or path not in the working tree.");
                    goto done;
                }
                cur = cm.parents.items[0];
            }
        } else if (c == '^') {
            if (i < spec.len && spec.ptr[i] == '{') {
                const size_t close = sv_find_char(spec, '}', i);
                if (close == SV_NPOS) {
                    rp_fail3(err, "fatal: bad revision '", spec, "'");
                    goto done;
                }
                const StrView what = sv_make(spec.ptr + i + 1, close - i - 1);
                i = close + 1;
                GitOid o;
                if (sv_eq_cstr(what, "commit")) {
                    if (!git_repo_peel_to_commit(r, &cur, &o)) {
                        rp_fail3(err, "fatal: bad revision '", spec, "'");
                        goto done;
                    }
                } else if (sv_eq_cstr(what, "tree")) {
                    if (!git_repo_peel_to_tree(r, &cur, &o)) {
                        rp_fail3(err, "fatal: bad revision '", spec, "'");
                        goto done;
                    }
                } else if (what.len == 0 || sv_eq_cstr(what, "object")) {
                    o = cur;
                    GitObjType t = GIT_OBJ_NONE;
                    Str d = STR_INIT;
                    GitTag tg;
                    memset(&tg, 0, sizeof tg);
                    while (git_repo_read(r, &o, &t, &d) && t == GIT_OBJ_TAG) {
                        if (!git_parse_tag(str_view(&d), &tg)) break;
                        o = tg.object;
                    }
                    str_free(&d);
                    git_tag_free(&tg);
                } else {
                    rp_fail3(err, "fatal: bad revision '", spec, "'");
                    goto done;
                }
                cur = o;
                continue;
            }
            const size_t n = read_count(spec, &i);
            GitOid commit;
            if (!git_repo_peel_to_commit(r, &cur, &commit)) {
                rp_fail3(err, "fatal: bad revision '", spec, "'");
                goto done;
            }
            if (n == 0) {
                cur = commit;
                continue;
            }
            if (!git_repo_read_commit(r, &commit, &cm) || cm.parents.len < n) {
                rp_fail3(err, "fatal: ambiguous argument '", spec, "': unknown revision or path not in the working tree.");
                goto done;
            }
            cur = cm.parents.items[n - 1];
        } else {
            rp_fail3(err, "fatal: bad revision '", spec, "'");
            goto done;
        }
    }
    *out = cur;
    if (mode) *mode = 0;
    ok = true;
done:
    git_commit_free(&cm);
    str_free(&base);
    str_free(&ref);
    return ok;
}

// ------------------------------------------------------------ identity

static const char *env_or_empty(const char *name) {
    const char *v = getenv(name);
    return v ? v : "";
}

bool git_repo_ident(const GitRepo *r, bool committer, GitSignature *out, Str *err) {
    const char *kind = committer ? "COMMITTER" : "AUTHOR";
    char buf[64];
    snprintf(buf, sizeof buf, "GIT_%s_NAME", kind);
    Str name = str_from_cstr(env_or_empty(buf));
    snprintf(buf, sizeof buf, "GIT_%s_EMAIL", kind);
    Str email = str_from_cstr(env_or_empty(buf));
    if (name.len == 0) {
        const Str *v = git_config_get(&r->config, committer ? SV_LIT("committer.name") : SV_LIT("author.name"));
        if (!v) v = git_config_get(&r->config, SV_LIT("user.name"));
        if (v) str_set(&name, str_view(v));
    }
    if (email.len == 0) {
        const Str *v = git_config_get(&r->config, committer ? SV_LIT("committer.email") : SV_LIT("author.email"));
        if (!v) v = git_config_get(&r->config, SV_LIT("user.email"));
        if (v) str_set(&email, str_view(v));
        else if (*env_or_empty("EMAIL")) str_set(&email, sv_from_cstr(env_or_empty("EMAIL")));
    }
    if (name.len == 0 || email.len == 0) {
        if (err) {
            str_set(err, sv_from_cstr(committer ? "Committer" : "Author"));
            str_append(err, SV_LIT(" identity unknown\n\n*** Please tell me who you are.\n\nRun\n\n"
                                   "  git config --global user.email \"you@example.com\"\n"
                                   "  git config --global user.name \"Your Name\"\n\n"
                                   "to set your account's default identity.\n"
                                   "Omit --global to set the identity only in this repository.\n\n"
                                   "fatal: unable to auto-detect email address"));
        }
        str_free(&name);
        str_free(&email);
        return false;
    }
    str_free(&out->name);
    str_free(&out->email);
    out->name = name;
    out->email = email;
    snprintf(buf, sizeof buf, "GIT_%s_DATE", kind);
    const char *date = env_or_empty(buf);
    int64_t t;
    int tz;
    if (*date && git_parse_date(sv_from_cstr(date), &t, &tz)) {
        out->time = t;
        out->tz = tz;
    } else {
        out->time = git_now_seconds();
        out->tz = git_local_tz_minutes(out->time);
    }
    str_clear(&out->tz_str);
    git_format_tz(&out->tz_str, out->tz);
    return true;
}

// ------------------------------------------------------------ tracking

void git_repo_upstream_of(GitRepo *r, StrView branch_ref, Str *out) {
    str_clear(out);
    if (!sv_starts_with(branch_ref, SV_LIT("refs/heads/"))) return;
    const StrView br = sv_tail(branch_ref, 11);
    Str key = str_from_cstr("branch.");
    str_append(&key, br);
    str_append(&key, SV_LIT(".remote"));
    const Str *remote = git_config_get(&r->config, str_view(&key));
    str_set(&key, SV_LIT("branch."));
    str_append(&key, br);
    str_append(&key, SV_LIT(".merge"));
    const Str *merge = git_config_get(&r->config, str_view(&key));
    if (!remote || !merge || merge->len == 0) {
        str_free(&key);
        return;
    }
    if (sv_eq_cstr(str_view(remote), ".")) {
        str_set(out, str_view(merge));
        str_free(&key);
        return;
    }
    str_set(&key, SV_LIT("remote."));
    str_append(&key, str_view(remote));
    str_append(&key, SV_LIT(".fetch"));
    StrList specs = STRLIST_INIT;
    git_config_get_all(&r->config, str_view(&key), &specs);
    const StrView m = str_view(merge);
    for (size_t k = 0; k < specs.len; k++) {
        StrView spec = str_view(&specs.items[k]);
        if (spec.len && spec.ptr[0] == '+') spec = sv_tail(spec, 1);
        const size_t colon = sv_find_char(spec, ':', 0);
        if (colon == SV_NPOS) continue;
        const StrView src = sv_make(spec.ptr, colon), dst = sv_tail(spec, colon + 1);
        const size_t star = sv_find_char(src, '*', 0);
        if (star == SV_NPOS) {
            if (sv_eq(src, m)) {
                str_set(out, dst);
                break;
            }
            continue;
        }
        const StrView pre = sv_make(src.ptr, star), post = sv_tail(src, star + 1);
        if (sv_starts_with(m, pre) && sv_ends_with(m, post) && m.len >= pre.len + post.len) {
            const StrView mid = sv_make(m.ptr + pre.len, m.len - pre.len - post.len);
            const size_t dstar = sv_find_char(dst, '*', 0);
            if (dstar == SV_NPOS) {
                str_set(out, dst);
            } else {
                str_set(out, sv_make(dst.ptr, dstar));
                str_append(out, mid);
                str_append(out, sv_tail(dst, dstar + 1));
            }
            break;
        }
    }
    strlist_free(&specs);
    str_free(&key);
}

// Commit dates and parents, loaded on demand.
typedef struct WalkInfo {
    int64_t date;
    GitOids parents;
} WalkInfo;

static WalkInfo *walk_load(GitRepo *r, StrMap *infos, const GitOid *o) {
    WalkInfo *w = (WalkInfo *)strmap_get(infos, git_oid_key(o));
    if (w) return w;
    GitCommit c;
    git_commit_init(&c);
    if (!git_repo_read_commit(r, o, &c)) {
        git_commit_free(&c);
        return NULL;
    }
    w = (WalkInfo *)strmap_put(infos, git_oid_key(o), NULL);
    w->date = c.committer.time;
    w->parents = c.parents;
    c.parents = (GitOids){NULL, 0, 0};
    git_commit_free(&c);
    return w;
}

typedef struct HeapItem {
    int64_t date;
    GitOid oid;
} HeapItem;

typedef struct Heap {
    HeapItem *items;
    size_t len, cap;
} Heap;

// libstdc++'s std::push_heap / pop_heap with `x.date < y.date`, step for
// step, so ties come off the queue in the same order as the C++ did.
static void heap_sift_up(HeapItem *first, size_t hole, size_t top, HeapItem value) {
    size_t parent = hole ? (hole - 1) / 2 : 0;
    while (hole > top && first[parent].date < value.date) {
        first[hole] = first[parent];
        hole = parent;
        parent = hole ? (hole - 1) / 2 : 0;
    }
    first[hole] = value;
}

static void heap_push(Heap *h, int64_t date, const GitOid *oid) {
    HeapItem it = {date, *oid};
    array_push(h, it);
    heap_sift_up(h->items, h->len - 1, 0, it);
}

static void heap_adjust(HeapItem *first, size_t hole, size_t len, HeapItem value) {
    const size_t top = hole;
    size_t second = hole;
    while (len >= 2 && second < (len - 1) / 2) {
        second = 2 * (second + 1);
        if (first[second].date < first[second - 1].date) second--;
        first[hole] = first[second];
        hole = second;
    }
    if ((len & 1) == 0 && len >= 2 && second == (len - 2) / 2) {
        second = 2 * (second + 1);
        first[hole] = first[second - 1];
        hole = second - 1;
    }
    heap_sift_up(first, hole, top, value);
}

static HeapItem heap_pop(Heap *h) {
    const HeapItem top = h->items[0];
    if (h->len > 1) {
        const HeapItem value = h->items[h->len - 1];
        h->items[h->len - 1] = h->items[0];
        heap_adjust(h->items, 0, h->len - 1, value);
    }
    h->len--;
    return top;
}

static int *flag_of(StrMap *flags, const GitOid *o) {
    return (int *)strmap_put(flags, git_oid_key(o), NULL);
}

bool git_repo_ahead_behind(GitRepo *r, const GitOid *a, const GitOid *b, int *ahead, int *behind) {
    *ahead = *behind = 0;
    if (git_oid_eq(a, b)) return true;
    enum { kA = 1, kB = 2, kStale = 4 };
    StrMap infos, flags;
    strmap_init(&infos, sizeof(WalkInfo));
    strmap_init(&flags, sizeof(int));
    Heap q = {NULL, 0, 0};
    bool ok = false;
    WalkInfo *wa = walk_load(r, &infos, a);
    const int64_t da = wa ? wa->date : 0;
    WalkInfo *wb = wa ? walk_load(r, &infos, b) : NULL;
    if (!wa || !wb) goto done;
    *flag_of(&flags, a) |= kA;
    *flag_of(&flags, b) |= kB;
    heap_push(&q, da, a);
    heap_push(&q, wb->date, b);
    size_t iter = 0;
    while (q.len) {
        if ((++iter & 63) == 0) {
            // Cheap check: the queue holds at least one entry that isn't stale.
            bool live = false;
            for (size_t k = 0; !live && k < q.len; k++) live = !(*flag_of(&flags, &q.items[k].oid) & kStale);
            if (!live) break;
        }
        const HeapItem it = heap_pop(&q);
        int *fp = flag_of(&flags, &it.oid);
        const int f = *fp;
        int prop = f & (kA | kB | kStale);
        if ((f & (kA | kB)) == (kA | kB)) prop |= kStale;
        *fp = f | (prop & kStale);
        WalkInfo *wc = (WalkInfo *)strmap_get(&infos, git_oid_key(&it.oid));
        const GitOids parents = wc ? wc->parents : (GitOids){NULL, 0, 0};
        for (size_t k = 0; k < parents.len; k++) {
            const GitOid p = parents.items[k];
            WalkInfo *wp = walk_load(r, &infos, &p);
            if (!wp) continue;
            const int64_t pdate = wp->date;
            int *pf = flag_of(&flags, &p);
            if ((*pf & prop) != prop) {
                *pf |= prop;
                heap_push(&q, pdate, &p);
            }
        }
    }
    for (size_t k = 0; k < strmap_len(&flags); k++) {
        const int f = *(const int *)strmap_value_at(&flags, k);
        if ((f & kA) && !(f & kB)) (*ahead)++;
        else if ((f & kB) && !(f & kA)) (*behind)++;
    }
    ok = true;
done:
    for (size_t k = 0; k < strmap_len(&infos); k++) array_free(&((WalkInfo *)strmap_value_at(&infos, k))->parents);
    strmap_free(&infos);
    strmap_free(&flags);
    array_free(&q);
    return ok;
}

bool git_repo_is_ancestor(GitRepo *r, const GitOid *ancestor, const GitOid *descendant) {
    if (git_oid_eq(ancestor, descendant)) return true;
    GitCommit anc, cm;
    git_commit_init(&anc);
    git_commit_init(&cm);
    bool found = false;
    StrMap seen;
    strmap_init(&seen, 1);
    GitOids q = {NULL, 0, 0};
    size_t head = 0;
    if (!git_repo_read_commit(r, ancestor, &anc)) goto done;
    array_push(&q, *descendant);
    while (head < q.len) {
        const GitOid c = q.items[head++];
        bool added = false;
        strmap_put(&seen, git_oid_key(&c), &added);
        if (!added) continue;
        if (git_oid_eq(&c, ancestor)) {
            found = true;
            break;
        }
        if (!git_repo_read_commit(r, &c, &cm)) continue;
        // A day of clock-skew slop, like git's own date-based cutoffs.
        if (cm.committer.time + 86400 < anc.committer.time) continue;
        for (size_t k = 0; k < cm.parents.len; k++) array_push(&q, cm.parents.items[k]);
    }
done:
    git_commit_free(&anc);
    git_commit_free(&cm);
    strmap_free(&seen);
    array_free(&q);
    return found;
}
