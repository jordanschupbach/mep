// The index (dircache): v2/v3/v4 read and write, stat comparison, worktree
// hashing, and building trees from it.

// lstat/readlink under -std=c17; must precede every system header.
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "git/git.h"
#include "git/sha1.h"
#include "git/util.h"

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

static uint32_t be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static uint16_t be16(const unsigned char *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static void put32(Str *s, uint32_t v) {
    str_push(s, (char)(v >> 24));
    str_push(s, (char)(v >> 16));
    str_push(s, (char)(v >> 8));
    str_push(s, (char)v);
}
static void put16(Str *s, uint16_t v) {
    str_push(s, (char)(v >> 8));
    str_push(s, (char)v);
}

int git_index_entry_stage(const GitIndexEntry *e) { return (e->flags >> 12) & 3; }
void git_index_entry_set_stage(GitIndexEntry *e, int s) { e->flags = (uint16_t)((e->flags & ~0x3000) | ((s & 3) << 12)); }
bool git_index_entry_intent_to_add(const GitIndexEntry *e) { return (e->flags_ext & 0x2000) != 0; }
bool git_index_entry_skip_worktree(const GitIndexEntry *e) { return (e->flags_ext & 0x4000) != 0; }
bool git_index_entry_assume_valid(const GitIndexEntry *e) { return (e->flags & 0x8000) != 0; }

void git_index_entry_copy(GitIndexEntry *dst, const GitIndexEntry *src) {
    Str path = dst->path;
    *dst = *src;
    dst->path = path;
    str_set(&dst->path, str_view(&src->path));
}

static int compare_entry(StrView a_path, int a_stage, StrView b_path, int b_stage) {
    const int c = sv_cmp(a_path, b_path);
    if (c) return c;
    return a_stage - b_stage;
}

void git_index_init(GitIndex *idx) {
    memset(idx, 0, sizeof *idx);
    idx->version = 2;
}

static void entries_clear(GitIndex *idx) {
    for (size_t i = 0; i < idx->len; i++) str_free(&idx->items[i].path);
    idx->len = 0;
}

void git_index_free(GitIndex *idx) {
    entries_clear(idx);
    array_free(idx);
    git_index_init(idx);
}

static bool load_fail(Str *err, const char *msg) {
    if (err) str_set(err, sv_from_cstr(msg));
    return false;
}

bool git_index_load(GitIndex *idx, const char *path, Str *err) {
    entries_clear(idx);
    idx->version = 2;
    idx->loaded_from_file = false;
    Str data = STR_INIT, prev = STR_INIT;
    bool ok = false;
    if (!git_read_file(path, &data)) {
        ok = true;  // no index yet
        goto done;
    }
    {
        GitFileStat st;
        if (git_lstat(path, &st)) {
            idx->file_mtime_s = st.mtime_s;
            idx->file_mtime_ns = st.mtime_ns;
        }
    }
    const unsigned char *d = (const unsigned char *)data.ptr;
    const size_t n = data.len;
    if (n < 12 + 20 || memcmp(d, "DIRC", 4) != 0) {
        load_fail(err, "index file corrupt");
        goto done;
    }
    idx->version = be32(d + 4);
    if (idx->version < 2 || idx->version > 4) {
        if (err) {
            str_clear(err);
            str_appendf(err, "index file has unsupported version %u", idx->version);
        }
        goto done;
    }
    {
        uint8_t sum[20];
        git_sha1_hash(d, n - 20, sum);
        bool zero = true;
        for (size_t i = 0; i < 20; i++)
            if (d[n - 20 + i]) zero = false;
        if (!zero && memcmp(sum, d + n - 20, 20) != 0) {
            load_fail(err, "index file corrupt (bad checksum)");
            goto done;
        }
    }
    {
        const uint32_t count = be32(d + 8);
        size_t pos = 12;
        const size_t end = n - 20;
        for (uint32_t k = 0; k < count; k++) {
            if (pos + 62 > end) {
                load_fail(err, "index file corrupt (truncated)");
                goto done;
            }
            GitIndexEntry e;
            memset(&e, 0, sizeof e);
            const unsigned char *p = d + pos;
            e.ctime_s = be32(p);
            e.ctime_ns = be32(p + 4);
            e.mtime_s = be32(p + 8);
            e.mtime_ns = be32(p + 12);
            e.dev = be32(p + 16);
            e.ino = be32(p + 20);
            e.mode = be32(p + 24);
            e.uid = be32(p + 28);
            e.gid = be32(p + 32);
            e.size = be32(p + 36);
            memcpy(e.oid.b, p + 40, 20);
            e.flags = be16(p + 60);
            size_t hdr = 62;
            if (e.flags & 0x4000) {
                if (idx->version < 3) {
                    load_fail(err, "index file corrupt (extended flag in v2)");
                    goto done;
                }
                e.flags_ext = be16(p + 62);
                hdr = 64;
            }
            const size_t name_start = pos + hdr;
            if (idx->version == 4) {
                size_t i = name_start;
                // (Bounds-checked: the C++ read past a truncated varint.)
                if (i >= end) {
                    load_fail(err, "index file corrupt (name)");
                    goto done;
                }
                unsigned char c = d[i++];
                uint64_t strip = c & 127;
                bool bad = false;
                while (c & 128) {
                    if (i >= end) {
                        bad = true;
                        break;
                    }
                    strip += 1;
                    c = d[i++];
                    strip = (strip << 7) + (c & 127);
                }
                const void *nul = bad ? NULL : memchr(d + i, 0, end - i);
                if (!nul || strip > prev.len) {
                    load_fail(err, "index file corrupt (name)");
                    goto done;
                }
                const size_t len = (size_t)((const unsigned char *)nul - (d + i));
                e.path = str_from(sv_make(prev.ptr, prev.len - (size_t)strip));
                str_append_n(&e.path, (const char *)(d + i), len);
                pos = i + len + 1;
            } else {
                const void *nul = name_start <= end ? memchr(d + name_start, 0, end - name_start) : NULL;
                if (!nul) {
                    load_fail(err, "index file corrupt (name)");
                    goto done;
                }
                const size_t len = (size_t)((const unsigned char *)nul - (d + name_start));
                e.path = str_from(sv_make((const char *)(d + name_start), len));
                const size_t entry_len = (hdr + len + 8) & ~(size_t)7;
                pos += entry_len;
            }
            str_set(&prev, str_view(&e.path));
            array_push(idx, e);
        }
        // Extensions: optional ones (uppercase signature) are dropped on
        // write; mandatory ones (split index "link", sparse "sdir") we can't
        // honour.
        while (pos + 8 <= end) {
            const unsigned char *sig = d + pos;
            const uint32_t sz = be32(d + pos + 4);
            if (sig[0] < 'A' || sig[0] > 'Z') {
                if (err) {
                    str_set(err, SV_LIT("index uses unsupported extension '"));
                    str_append_n(err, (const char *)sig, 4);
                    str_push(err, '\'');
                }
                goto done;
            }
            pos += 8 + sz;
        }
    }
    idx->loaded_from_file = true;
    ok = true;
done:
    str_free(&data);
    str_free(&prev);
    return ok;
}

bool git_index_save(GitIndex *idx, const char *path, Str *err) {
    // Racy-git is handled on the read side, as git does: an entry whose
    // mtime is not older than the index file itself is content-checked
    // (status), never trusted on stat data alone.
    bool need_v3 = false;
    for (size_t i = 0; i < idx->len; i++)
        if (idx->items[i].flags_ext) need_v3 = true;
    uint32_t ver = idx->version;
    if (ver < 3 && need_v3) ver = 3;
    if (ver == 3 && !need_v3) ver = 2;
    Str out = str_from_cstr("DIRC");
    put32(&out, ver);
    put32(&out, (uint32_t)idx->len);
    StrView prev = SV_LIT("");
    for (size_t k = 0; k < idx->len; k++) {
        const GitIndexEntry *e = &idx->items[k];
        const size_t start = out.len;
        put32(&out, e->ctime_s);
        put32(&out, e->ctime_ns);
        put32(&out, e->mtime_s);
        put32(&out, e->mtime_ns);
        put32(&out, e->dev);
        put32(&out, e->ino);
        put32(&out, e->mode);
        put32(&out, e->uid);
        put32(&out, e->gid);
        put32(&out, e->size);
        str_append_n(&out, (const char *)e->oid.b, 20);
        uint16_t flags = (uint16_t)(e->flags & 0xb000);  // assume-valid, stage
        if (e->flags_ext && ver >= 3) flags |= 0x4000;
        flags |= (uint16_t)(e->path.len < 0xfff ? e->path.len : 0xfff);
        put16(&out, flags);
        if (flags & 0x4000) put16(&out, e->flags_ext);
        if (ver == 4) {
            size_t common = 0;
            while (common < prev.len && common < e->path.len && prev.ptr[common] == e->path.ptr[common]) common++;
            uint64_t strip = prev.len - common;
            // git's encode_varint
            unsigned char varint[16];
            int vp = 15;
            varint[vp] = (unsigned char)(strip & 127);
            while (strip >>= 7) varint[--vp] = (unsigned char)(128 | (--strip & 127));
            str_append_n(&out, (const char *)(varint + vp), (size_t)(16 - vp));
            str_append(&out, sv_tail(str_view(&e->path), common));
            str_push(&out, '\0');
        } else {
            str_append(&out, str_view(&e->path));
            const size_t len = out.len - start;
            const size_t padded = (len + 8) & ~(size_t)7;
            for (size_t z = len; z < padded; z++) str_push(&out, '\0');
        }
        prev = str_view(&e->path);
    }
    uint8_t sum[20];
    git_sha1_hash(out.ptr, out.len, sum);
    str_append_n(&out, (const char *)sum, 20);
    const bool ok = git_write_file_atomic(path, str_view(&out), err, NULL);
    str_free(&out);
    if (!ok) return false;
    idx->version = ver;
    GitFileStat st;
    if (git_lstat(path, &st)) {
        idx->file_mtime_s = st.mtime_s;
        idx->file_mtime_ns = st.mtime_ns;
    }
    return true;
}

size_t git_index_lower_bound(const GitIndex *idx, StrView path) {
    size_t lo = 0, hi = idx->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (compare_entry(str_view(&idx->items[mid].path), git_index_entry_stage(&idx->items[mid]), path, 0) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

long git_index_find(const GitIndex *idx, StrView path, int stage) {
    size_t i = git_index_lower_bound(idx, path);
    for (; i < idx->len && sv_eq(str_view(&idx->items[i].path), path); i++)
        if (git_index_entry_stage(&idx->items[i]) == stage) return (long)i;
    return -1;
}

static void remove_range(GitIndex *idx, size_t i, size_t j) {
    for (size_t k = i; k < j; k++) str_free(&idx->items[k].path);
    array_remove_n(idx, i, j - i);
}

void git_index_put(GitIndex *idx, GitIndexEntry *e) {
    git_index_entry_set_stage(e, 0);
    const size_t i = git_index_lower_bound(idx, str_view(&e->path));
    size_t j = i;
    while (j < idx->len && sv_eq(str_view(&idx->items[j].path), str_view(&e->path))) j++;
    if (j > i) remove_range(idx, i, j);
    array_insert(idx, i, *e);
    e->path = (Str)STR_INIT;
}

bool git_index_remove(GitIndex *idx, StrView path) {
    const size_t i = git_index_lower_bound(idx, path);
    size_t j = i;
    while (j < idx->len && sv_eq(str_view(&idx->items[j].path), path)) j++;
    if (j == i) return false;
    remove_range(idx, i, j);
    return true;
}

bool git_index_has_conflicts(const GitIndex *idx) {
    for (size_t i = 0; i < idx->len; i++)
        if (git_index_entry_stage(&idx->items[i])) return true;
    return false;
}

// ------------------------------------------------------------ stat

bool git_lstat(const char *path, GitFileStat *st) {
    memset(st, 0, sizeof *st);
#if !defined(_WIN32)
    struct stat s;
    if (lstat(path, &s) != 0) return false;
    st->exists = true;
    st->is_dir = S_ISDIR(s.st_mode);
    st->is_reg = S_ISREG(s.st_mode);
    st->is_link = S_ISLNK(s.st_mode);
    st->exec = (s.st_mode & S_IXUSR) != 0;
#if defined(__APPLE__)
    st->ctime_s = (uint32_t)s.st_ctimespec.tv_sec;
    st->ctime_ns = (uint32_t)s.st_ctimespec.tv_nsec;
    st->mtime_s = (uint32_t)s.st_mtimespec.tv_sec;
    st->mtime_ns = (uint32_t)s.st_mtimespec.tv_nsec;
#else
    st->ctime_s = (uint32_t)s.st_ctim.tv_sec;
    st->ctime_ns = (uint32_t)s.st_ctim.tv_nsec;
    st->mtime_s = (uint32_t)s.st_mtim.tv_sec;
    st->mtime_ns = (uint32_t)s.st_mtim.tv_nsec;
#endif
    st->dev = (uint32_t)s.st_dev;
    st->ino = (uint32_t)s.st_ino;
    st->uid = (uint32_t)s.st_uid;
    st->gid = (uint32_t)s.st_gid;
    st->full_size = (uint64_t)s.st_size;
    st->size = (uint32_t)s.st_size;
    return true;
#else
    const FsKind k = fs_kind(path, false);
    if (k == FS_NONE) return false;
    st->exists = true;
    st->is_dir = k == FS_DIR;
    st->is_reg = k == FS_FILE;
    st->is_link = k == FS_SYMLINK;
    if (st->is_reg) {
        uint64_t size = 0;
        int64_t ns = 0;
        fs_file_size(path, &size);
        st->full_size = size;
        st->size = (uint32_t)size;
        if (fs_mtime_ns(path, &ns)) {
            st->mtime_s = (uint32_t)(ns / 1000000000);
            st->mtime_ns = (uint32_t)(ns % 1000000000);
        }
    }
    return true;
#endif
}

uint32_t git_mode_from_stat(const GitFileStat *st, const GitConfig *cfg, uint32_t existing_mode) {
    if (st->is_link) return 0120000;
    if (st->is_dir) return 0160000;
    if (!git_config_get_bool(cfg, SV_LIT("core.filemode"), true)) {
        if ((existing_mode & 0170000) == 0100000) return existing_mode;
        return 0100644;
    }
    return st->exec ? 0100755 : 0100644;
}

void git_fill_stat(GitIndexEntry *e, const GitFileStat *st) {
    e->ctime_s = st->ctime_s;
    e->ctime_ns = st->ctime_ns;
    e->mtime_s = st->mtime_s;
    e->mtime_ns = st->mtime_ns;
    e->dev = st->dev;
    e->ino = st->ino;
    e->uid = st->uid;
    e->gid = st->gid;
    e->size = st->size;
}

bool git_stat_matches(const GitIndexEntry *e, const GitFileStat *st, const GitConfig *cfg) {
    const uint32_t type = e->mode & 0170000;
    if (type == 0100000 && !st->is_reg) return false;
    if (type == 0120000 && !st->is_link) return false;
    if (type == 0100000 && git_config_get_bool(cfg, SV_LIT("core.filemode"), true)) {
        const bool exec = (e->mode & 0111) != 0;
        if (exec != st->exec) return false;
    }
    if (e->mtime_s != st->mtime_s) return false;
    if (e->mtime_ns && e->mtime_ns != st->mtime_ns) return false;
    const Str *cs = git_config_get(cfg, SV_LIT("core.checkstat"));
    const bool minimal = cs && sv_eq_cstr(str_view(cs), "minimal");
    if (git_config_get_bool(cfg, SV_LIT("core.trustctime"), true) && !minimal) {
        if (e->ctime_s != st->ctime_s) return false;
        if (e->ctime_ns && e->ctime_ns != st->ctime_ns) return false;
    }
    if (!minimal) {
        if (e->ino != st->ino || e->uid != st->uid || e->gid != st->gid) return false;
    }
    if (e->size != st->size) return false;
    return true;
}

bool git_read_worktree_file(const char *abs, const GitFileStat *st, Str *out) {
#if !defined(_WIN32)
    if (st->is_link) {
        char buf[4096];
        const ssize_t n = readlink(abs, buf, sizeof buf);
        if (n < 0) return false;
        str_set(out, sv_make(buf, (size_t)n));
        return true;
    }
#endif
    (void)st;
    return git_read_file(abs, out);
}

bool git_hash_worktree_file(const char *abs, const GitFileStat *st, GitOid *out, Str *content) {
    Str data = STR_INIT;
    if (!git_read_worktree_file(abs, st, &data)) {
        str_free(&data);
        return false;
    }
    *out = git_hash_object(GIT_OBJ_BLOB, str_view(&data));
    if (content) {
        str_free(content);
        *content = data;
    } else {
        str_free(&data);
    }
    return true;
}

// ------------------------------------------------------------ trees

static bool build_tree(GitRepo *repo, const GitIndexEntry *const *ents, size_t lo, size_t hi, size_t prefix_len,
                       GitOid *out, Str *err) {
    GitTreeEntries tree = {NULL, 0, 0};
    size_t i = lo;
    bool ok = true;
    while (ok && i < hi) {
        const GitIndexEntry *e = ents[i];
        const StrView rest = sv_tail(str_view(&e->path), prefix_len);
        const size_t slash = sv_find_char(rest, '/', 0);
        if (slash == SV_NPOS) {
            git_tree_entries_push(&tree, e->mode, rest, &e->oid);
            i++;
            continue;
        }
        const StrView dir_prefix = sv_make(e->path.ptr, prefix_len + slash + 1);
        size_t j = i;
        while (j < hi && sv_starts_with(str_view(&ents[j]->path), dir_prefix)) j++;
        GitOid sub;
        ok = build_tree(repo, ents, i, j, dir_prefix.len, &sub, err);
        if (ok) git_tree_entries_push(&tree, 040000, sv_make(rest.ptr, slash), &sub);
        i = j;
    }
    if (ok) {
        Str data = STR_INIT;
        git_serialize_tree(&data, &tree);
        ok = git_repo_write(repo, GIT_OBJ_TREE, str_view(&data), out, err);
        str_free(&data);
    }
    git_tree_entries_free(&tree);
    return ok;
}

bool git_write_tree_from_index(GitRepo *repo, const GitIndex *idx, GitOid *out, Str *err) {
    const GitIndexEntry **ents = (const GitIndexEntry **)malloc((idx->len ? idx->len : 1) * sizeof *ents);
    size_t n = 0;
    for (size_t i = 0; i < idx->len; i++) {
        const GitIndexEntry *e = &idx->items[i];
        if (git_index_entry_stage(e) != 0) {
            if (err) {
                str_set(err, SV_LIT("error: '"));
                str_append(err, str_view(&e->path));
                str_append(err, SV_LIT("' is unmerged"));
            }
            free(ents);
            return false;
        }
        if (git_index_entry_intent_to_add(e)) continue;
        ents[n++] = e;
    }
    const bool ok = build_tree(repo, ents, 0, n, 0, out, err);
    free(ents);
    return ok;
}

bool git_stage_content(GitRepo *repo, StrView rel, StrView content, Str *err) {
    GitIndex idx;
    git_index_init(&idx);
    Str ifile = git_repo_index_file(repo);
    bool ok = false;
    GitIndexEntry e;
    memset(&e, 0, sizeof e);
    if (!git_index_load(&idx, str_cstr(&ifile), err)) goto done;
    {
        const long i = git_index_find(&idx, rel, 0);
        if (i >= 0) {
            git_index_entry_copy(&e, &idx.items[i]);
        } else {
            str_set(&e.path, rel);
            e.mode = 0100644;
        }
    }
    GitOid blob;
    if (!git_repo_write(repo, GIT_OBJ_BLOB, content, &blob, err)) goto done;
    e.oid = blob;
    // No stat data: the worktree file differs from this content, so the
    // next status must hash it rather than trust a stat match.
    e.ctime_s = e.ctime_ns = e.mtime_s = e.mtime_ns = e.dev = e.ino = e.uid = e.gid = 0;
    e.size = (uint32_t)content.len;
    git_index_put(&idx, &e);
    ok = git_index_save(&idx, str_cstr(&ifile), err);
done:
    str_free(&e.path);
    git_index_free(&idx);
    str_free(&ifile);
    return ok;
}
