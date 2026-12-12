// mmap & co under -std=c17; must precede every system header.
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "git/odb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"
#include "deflate.h"
#include "git/util.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

static uint32_t be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

#define CACHE_LIMIT ((size_t)64 << 20)

// ------------------------------------------------------------ mapped files

typedef struct MappedFile {
    const unsigned char *data;
    size_t size;
    bool mapped;
    Str fallback;
} MappedFile;

static void mapped_close(MappedFile *m) {
#if !defined(_WIN32)
    if (m->mapped && m->data) munmap((void *)(uintptr_t)m->data, m->size);
#endif
    str_free(&m->fallback);
    memset(m, 0, sizeof *m);
}

static bool mapped_open(MappedFile *m, const char *path) {
#if !defined(_WIN32)
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return false;
    }
    m->size = (size_t)st.st_size;
    if (m->size == 0) {
        close(fd);
        m->data = (const unsigned char *)"";
        return true;
    }
    void *p = mmap(NULL, m->size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return false;
    m->data = (const unsigned char *)p;
    m->mapped = true;
    return true;
#else
    if (!git_read_file(path, &m->fallback)) return false;
    m->data = (const unsigned char *)str_cstr(&m->fallback);
    m->size = m->fallback.len;
    return true;
#endif
}

// ------------------------------------------------------------ packs

typedef struct Cached {
    GitObjType type;
    Str data;
} Cached;

typedef struct Pack {
    Str pack_path;
    MappedFile idx;
    MappedFile pack;
    bool pack_open, pack_failed;
    int version;
    uint32_t count;
    const unsigned char *fanout, *names, *offsets32, *offsets64;
    IntMap cache;  // offset -> Cached (delta-base cache)
    size_t cache_bytes;
} Pack;

struct GitOdb {
    StrList dirs;  // objects dir + alternates
    Pack **packs;
    size_t npacks, packs_cap;
    StrMap loose_names;  // "<dir>/xx" -> GitOids (abbrev checks)
    bool loaded;
};

static void cache_clear(Pack *p) {
    for (size_t i = 0; i < intmap_len(&p->cache); i++) str_free(&((Cached *)intmap_value_at(&p->cache, i))->data);
    intmap_clear(&p->cache);
    p->cache_bytes = 0;
}

static void pack_free(Pack *p) {
    cache_clear(p);
    intmap_free(&p->cache);
    mapped_close(&p->idx);
    mapped_close(&p->pack);
    str_free(&p->pack_path);
    free(p);
}

static bool pack_open_idx(Pack *p, StrView idx_path) {
    Str ip = str_from(idx_path);
    const bool opened = mapped_open(&p->idx, str_cstr(&ip));
    str_free(&ip);
    if (!opened) return false;
    const unsigned char *d = p->idx.data;
    const size_t n = p->idx.size;
    if (n < 8 + 256 * 4) return false;
    str_set(&p->pack_path, sv_make(idx_path.ptr, idx_path.len - 4));
    str_append(&p->pack_path, SV_LIT(".pack"));
    if (d[0] == 0xff && d[1] == 't' && d[2] == 'O' && d[3] == 'c') {
        if (be32(d + 4) != 2) return false;
        p->version = 2;
        p->fanout = d + 8;
        p->count = be32(p->fanout + 255 * 4);
        p->names = p->fanout + 256 * 4;
        const size_t need = 8 + 256 * 4 + (size_t)p->count * (20 + 4 + 4);
        if (n < need) return false;
        p->offsets32 = p->names + (size_t)p->count * 24;
        p->offsets64 = p->offsets32 + (size_t)p->count * 4;
    } else {
        p->version = 1;
        p->fanout = d;
        p->count = be32(p->fanout + 255 * 4);
        if (n < 256 * 4 + (size_t)p->count * 24) return false;
        p->names = d + 256 * 4;  // entries of (4-byte offset, 20-byte name)
    }
    return true;
}

static const unsigned char *name_ptr(const Pack *p, uint32_t i) {
    return p->version == 2 ? p->names + (size_t)i * 20 : p->names + (size_t)i * 24 + 4;
}

static GitOid pack_name_at(const Pack *p, uint32_t i) {
    GitOid o;
    memcpy(o.b, name_ptr(p, i), 20);
    return o;
}

static uint64_t pack_offset_at(const Pack *p, uint32_t i) {
    if (p->version == 1) return be32(p->names + (size_t)i * 24);
    const uint32_t off = be32(p->offsets32 + (size_t)i * 4);
    if (!(off & 0x80000000u)) return off;
    const unsigned char *q = p->offsets64 + (size_t)(off & 0x7fffffffu) * 8;
    return ((uint64_t)be32(q) << 32) | be32(q + 4);
}

static uint32_t pack_lower_bound(const Pack *p, const uint8_t *prefix, size_t nbytes) {
    uint32_t lo = prefix[0] ? be32(p->fanout + ((size_t)prefix[0] - 1) * 4) : 0;
    uint32_t hi = be32(p->fanout + (size_t)prefix[0] * 4);
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if (memcmp(name_ptr(p, mid), prefix, nbytes) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static long pack_find(const Pack *p, const GitOid *oid) {
    const uint32_t i = pack_lower_bound(p, oid->b, 20);
    if (i < p->count && memcmp(name_ptr(p, i), oid->b, 20) == 0) return (long)i;
    return -1;
}

static bool pack_ensure(Pack *p) {
    if (p->pack_open) return true;
    if (p->pack_failed) return false;
    if (!mapped_open(&p->pack, str_cstr(&p->pack_path)) || p->pack.size < 12 || memcmp(p->pack.data, "PACK", 4) != 0) {
        mapped_close(&p->pack);
        p->pack_failed = true;
        return false;
    }
    p->pack_open = true;
    return true;
}

static bool read_varint(const unsigned char *delta, size_t len, size_t *i, uint64_t *v) {
    *v = 0;
    int shift = 0;
    while (*i < len) {
        const unsigned char c = delta[(*i)++];
        *v |= (uint64_t)(c & 0x7f) << shift;
        shift += 7;
        if (!(c & 0x80)) return true;
    }
    return false;
}

static bool apply_delta(StrView base, const unsigned char *delta, size_t len, Str *out) {
    size_t i = 0;
    uint64_t src_size, dst_size;
    if (!read_varint(delta, len, &i, &src_size) || !read_varint(delta, len, &i, &dst_size)) return false;
    if (src_size != base.len) return false;
    str_clear(out);
    str_reserve(out, (size_t)dst_size);
    while (i < len) {
        const unsigned char op = delta[i++];
        if (op & 0x80) {
            uint64_t off = 0, size = 0;
            for (int b = 0; b < 4; b++)
                if (op & (1 << b)) {
                    if (i >= len) return false;
                    off |= (uint64_t)delta[i++] << (8 * b);
                }
            for (int b = 0; b < 3; b++)
                if (op & (0x10 << b)) {
                    if (i >= len) return false;
                    size |= (uint64_t)delta[i++] << (8 * b);
                }
            if (size == 0) size = 0x10000;
            if (off + size > base.len) return false;
            str_append_n(out, base.ptr + off, (size_t)size);
        } else if (op) {
            if (i + op > len) return false;
            str_append_n(out, (const char *)(delta + i), op);
            i += op;
        } else {
            return false;
        }
    }
    return out->len == dst_size;
}

static bool pack_read_at(Pack *p, uint64_t offset, GitObjType *type, Str *data, GitOdb *odb, int depth) {
    if (depth > 10000 || !pack_ensure(p)) return false;
    if (p->cache.core.cap) {
        const Cached *c = (const Cached *)intmap_get(&p->cache, offset);
        if (c) {
            *type = c->type;
            str_set(data, str_view(&c->data));
            return true;
        }
    }
    const unsigned char *d = p->pack.data;
    const size_t n = p->pack.size;
    if (offset >= n) return false;
    size_t i = (size_t)offset;
    unsigned char c = d[i++];
    const int t = (c >> 4) & 7;
    uint64_t size = c & 15;
    int shift = 4;
    while (c & 0x80) {
        if (i >= n) return false;
        c = d[i++];
        size |= (uint64_t)(c & 0x7f) << shift;
        shift += 7;
    }
    Str inflated = STR_INIT, base = STR_INIT;
    bool ok = false;
    if (t >= 1 && t <= 4) {
        if (!deflate_inflate_zlib(d + i, n - i, &inflated) || inflated.len != size) goto done;
        *type = (GitObjType)t;
        str_free(data);
        *data = inflated;
        inflated = (Str)STR_INIT;
    } else if (t == 6 || t == 7) {
        GitObjType base_type = GIT_OBJ_NONE;
        if (t == 6) {
            if (i >= n) goto done;
            c = d[i++];
            uint64_t off = c & 127;
            while (c & 128) {
                if (i >= n) goto done;
                off += 1;
                c = d[i++];
                off = (off << 7) + (c & 127);
            }
            if (off > offset) goto done;
            if (!pack_read_at(p, offset - off, &base_type, &base, odb, depth + 1)) goto done;
        } else {
            if (i + 20 > n) goto done;
            GitOid base_oid;
            memcpy(base_oid.b, d + i, 20);
            i += 20;
            const long pos = pack_find(p, &base_oid);
            if (pos >= 0) {
                if (!pack_read_at(p, pack_offset_at(p, (uint32_t)pos), &base_type, &base, odb, depth + 1)) goto done;
            } else if (!git_odb_read(odb, &base_oid, &base_type, &base)) {
                goto done;
            }
        }
        if (!deflate_inflate_zlib(d + i, n - i, &inflated) || inflated.len != size) goto done;
        if (!apply_delta(str_view(&base), (const unsigned char *)inflated.ptr, inflated.len, data)) goto done;
        *type = base_type;
    } else {
        goto done;
    }
    // Cache trees and commits (and small blobs): delta chains revisit them.
    if (*type != GIT_OBJ_BLOB || data->len < 64 * 1024) {
        if (p->cache.core.cap == 0) intmap_init(&p->cache, sizeof(Cached));
        if (p->cache_bytes + data->len > CACHE_LIMIT) cache_clear(p);
        p->cache_bytes += data->len;
        bool added = false;
        Cached *slot = (Cached *)intmap_put(&p->cache, offset, &added);
        slot->type = *type;
        str_set(&slot->data, str_view(data));
    }
    ok = true;
done:
    str_free(&inflated);
    str_free(&base);
    return ok;
}

// ------------------------------------------------------------ odb

GitOdb *git_odb_new(StrView objects_dir) {
    GitOdb *o = (GitOdb *)xcalloc(1, sizeof *o);
    strlist_push(&o->dirs, objects_dir);
    strmap_init(&o->loose_names, sizeof(GitOids));
    return o;
}

static void loose_names_clear(GitOdb *o) {
    for (size_t i = 0; i < strmap_len(&o->loose_names); i++) array_free((GitOids *)strmap_value_at(&o->loose_names, i));
    strmap_clear(&o->loose_names);
}

void git_odb_reload(GitOdb *o) {
    o->loaded = false;
    for (size_t i = 0; i < o->npacks; i++) pack_free(o->packs[i]);
    o->npacks = 0;
    loose_names_clear(o);
    while (o->dirs.len > 1) str_free(&o->dirs.items[--o->dirs.len]);
}

void git_odb_free(GitOdb *o) {
    if (!o) return;
    git_odb_reload(o);
    free(o->packs);
    strmap_free(&o->loose_names);
    strlist_free(&o->dirs);
    free(o);
}

static int str_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view((const Str *)a), str_view((const Str *)b));
}

static void ensure_loaded(GitOdb *o) {
    if (o->loaded) return;
    o->loaded = true;
    // Alternates (one level is plenty in practice; git allows nesting).
    Str alt = STR_INIT, path = str_from(str_view(&o->dirs.items[0]));
    str_append(&path, SV_LIT("/info/alternates"));
    if (git_read_file(str_cstr(&path), &alt)) {
        size_t pos = 0;
        while (pos < alt.len) {
            size_t nl = sv_find_char(str_view(&alt), '\n', pos);
            if (nl == SV_NPOS) nl = alt.len;
            const StrView line = git_trim(sv_make(alt.ptr + pos, nl - pos));
            pos = nl + 1;
            if (line.len == 0 || line.ptr[0] == '#') continue;
            Str abs = git_absolute_path(line, str_view(&o->dirs.items[0]));
            strlist_push(&o->dirs, str_view(&abs));
            str_free(&abs);
        }
    }
    str_free(&alt);
    str_free(&path);
    for (size_t di = 0; di < o->dirs.len; di++) {
        GitDirEntries ents = {NULL, 0, 0};
        Str packdir = str_from(str_view(&o->dirs.items[di]));
        str_append(&packdir, SV_LIT("/pack"));
        git_list_dir(str_cstr(&packdir), &ents);
        StrList names = STRLIST_INIT;
        for (size_t i = 0; i < ents.len; i++)
            if (sv_ends_with(str_view(&ents.items[i].name), SV_LIT(".idx"))) strlist_push(&names, str_view(&ents.items[i].name));
        sort_stable(names.items, names.len, sizeof *names.items, str_cmp, NULL);
        for (size_t i = 0; i < names.len; i++) {
            Pack *p = (Pack *)xcalloc(1, sizeof *p);
            Str ip = str_from(str_view(&packdir));
            str_push(&ip, '/');
            str_append(&ip, str_view(&names.items[i]));
            if (pack_open_idx(p, str_view(&ip)) && git_file_exists(str_cstr(&p->pack_path))) {
                o->packs = (Pack **)array_grow_(o->packs, &o->packs_cap, o->npacks + 1, sizeof *o->packs);
                o->packs[o->npacks++] = p;
            } else {
                pack_free(p);
            }
            str_free(&ip);
        }
        strlist_free(&names);
        git_dir_entries_free(&ents);
        str_free(&packdir);
    }
}

// "<dir>/xx/yyyy..." for an oid.
static Str loose_path(StrView dir, const GitOid *oid) {
    char hex[41];
    git_oid_hex(oid, hex);
    Str s = str_from(dir);
    str_push(&s, '/');
    str_append_n(&s, hex, 2);
    str_push(&s, '/');
    str_append_n(&s, hex + 2, 38);
    return s;
}

static bool read_loose(StrView dir, const GitOid *oid, GitObjType *type, Str *data) {
    Str path = loose_path(dir, oid), raw = STR_INIT, inflated = STR_INIT;
    bool ok = false;
    if (git_read_file(str_cstr(&path), &raw) &&
        deflate_inflate_zlib((const unsigned char *)raw.ptr, raw.len, &inflated)) {
        const size_t sp = sv_find_char(str_view(&inflated), ' ', 0);
        const size_t nul = sv_find_char(str_view(&inflated), '\0', 0);
        if (sp != SV_NPOS && nul != SV_NPOS && sp <= nul) {
            const GitObjType t = git_type_from_name(sv_make(inflated.ptr, sp));
            if (t != GIT_OBJ_NONE) {
                *type = t;
                str_set(data, sv_tail(str_view(&inflated), nul + 1));
                ok = true;
            }
        }
    }
    str_free(&path);
    str_free(&raw);
    str_free(&inflated);
    return ok;
}

static bool read_from_packs(GitOdb *o, const GitOid *oid, GitObjType *type, Str *data) {
    for (size_t k = 0; k < o->npacks; k++) {
        Pack *p = o->packs[k];
        const long i = pack_find(p, oid);
        if (i >= 0 && pack_read_at(p, pack_offset_at(p, (uint32_t)i), type, data, o, 0)) return true;
    }
    return false;
}

bool git_odb_read(GitOdb *o, const GitOid *oid, GitObjType *type, Str *data) {
    ensure_loaded(o);
    if (read_from_packs(o, oid, type, data)) return true;
    for (size_t i = 0; i < o->dirs.len; i++)
        if (read_loose(str_view(&o->dirs.items[i]), oid, type, data)) return true;
    // A pack may have appeared since (a concurrent gc/repack).
    const size_t before = o->npacks;
    git_odb_reload(o);
    ensure_loaded(o);
    if (o->npacks != before && read_from_packs(o, oid, type, data)) return true;
    return false;
}

bool git_odb_has(GitOdb *o, const GitOid *oid) {
    ensure_loaded(o);
    for (size_t k = 0; k < o->npacks; k++)
        if (pack_find(o->packs[k], oid) >= 0) return true;
    for (size_t i = 0; i < o->dirs.len; i++) {
        Str path = loose_path(str_view(&o->dirs.items[i]), oid);
        const bool e = git_file_exists(str_cstr(&path));
        str_free(&path);
        if (e) return true;
    }
    return false;
}

static AtomicInt g_tmp_counter;

bool git_odb_write_loose(GitOdb *o, GitObjType type, StrView data, GitOid *out, Str *err) {
    *out = git_hash_object(type, data);
    if (git_odb_has(o, out)) return true;
    char hex[41];
    git_oid_hex(out, hex);
    Str dir = str_from(str_view(&o->dirs.items[0]));
    str_push(&dir, '/');
    str_append_n(&dir, hex, 2);
    {
        StrMap *m = &o->loose_names;
        GitOids old;
        if (strmap_remove(m, str_view(&dir), &old)) array_free(&old);
    }
    git_make_dirs(str_cstr(&dir));
    Str raw = STR_INIT, z = STR_INIT, tmp = STR_INIT, final_path = STR_INIT;
    str_appendf(&raw, "%s %zu", git_type_name(type), data.len);
    str_push(&raw, '\0');
    str_append(&raw, data);
    deflate_zlib((const unsigned char *)raw.ptr, raw.len, &z);
    const int64_t n = atomic_int_add(&g_tmp_counter, 1);
    str_appendf(&tmp, "%s/tmp_obj_mep_%u_%.8s", str_cstr(&dir), (unsigned)n, hex + 2);
    str_appendf(&final_path, "%s/%s", str_cstr(&dir), hex + 2);
    bool ok = true;
    if (!git_write_file(str_cstr(&tmp), str_view(&z), false)) {
        if (err) {
            str_set(err, SV_LIT("unable to write object "));
            str_append_cstr(err, hex);
        }
        ok = false;
    } else {
#if !defined(_WIN32)
        chmod(str_cstr(&tmp), 0444);
        if (rename(str_cstr(&tmp), str_cstr(&final_path)) != 0) {
            unlink(str_cstr(&tmp));
            if (!git_odb_has(o, out)) {
                if (err) {
                    str_set(err, SV_LIT("unable to write object "));
                    str_append_cstr(err, hex);
                }
                ok = false;
            }
        }
#else
        if (!fs_rename(str_cstr(&tmp), str_cstr(&final_path))) remove(str_cstr(&tmp));
#endif
    }
    str_free(&dir);
    str_free(&raw);
    str_free(&z);
    str_free(&tmp);
    str_free(&final_path);
    return ok;
}

uint64_t git_odb_approx_count(GitOdb *o) {
    ensure_loaded(o);
    uint64_t n = 0;
    for (size_t k = 0; k < o->npacks; k++) n += o->packs[k]->count;
    return n;
}

static bool hex_starts_with(const GitOid *o, StrView prefix) {
    char hex[41];
    git_oid_hex(o, hex);
    return sv_starts_with(sv_from_cstr(hex), prefix);
}

static void add_unique(GitOids *out, const GitOid *o) {
    for (size_t i = 0; i < out->len; i++)
        if (git_oid_eq(&out->items[i], o)) return;
    array_push(out, *o);
}

void git_odb_find_prefix(GitOdb *o, StrView hex, GitOids *out, size_t limit) {
    ensure_loaded(o);
    out->len = 0;
    if (hex.len < 2) return;
    uint8_t prefix[20] = {0};
    const size_t nbytes = hex.len / 2;
    for (size_t i = 0; i < nbytes && i < 20; i++) {
        char byte[3] = {hex.ptr[2 * i], hex.ptr[2 * i + 1], 0};
        prefix[i] = (uint8_t)strtoul(byte, NULL, 16);
    }
    const StrView byte_prefix = sv_make(hex.ptr, nbytes * 2);
    for (size_t k = 0; k < o->npacks; k++) {
        Pack *p = o->packs[k];
        for (uint32_t i = pack_lower_bound(p, prefix, nbytes); i < p->count && out->len < limit; i++) {
            const GitOid oid = pack_name_at(p, i);
            if (!hex_starts_with(&oid, byte_prefix)) break;
            if (hex_starts_with(&oid, hex)) add_unique(out, &oid);
        }
    }
    for (size_t di = 0; di < o->dirs.len; di++) {
        GitDirEntries ents = {NULL, 0, 0};
        Str dir = str_from(str_view(&o->dirs.items[di]));
        str_push(&dir, '/');
        str_append(&dir, sv_make(hex.ptr, 2));
        git_list_dir(str_cstr(&dir), &ents);
        for (size_t i = 0; i < ents.len; i++) {
            if (ents.items[i].name.len != 38) continue;
            Str full = str_from(sv_make(hex.ptr, 2));
            str_append(&full, str_view(&ents.items[i].name));
            GitOid oid;
            if (git_oid_from_hex(str_view(&full), &oid) && hex_starts_with(&oid, hex)) add_unique(out, &oid);
            str_free(&full);
        }
        git_dir_entries_free(&ents);
        str_free(&dir);
    }
}

static void common_with(const GitOid *oid, const char *hex, const GitOid *other, int *best) {
    if (git_oid_eq(other, oid)) return;
    char h[41];
    git_oid_hex(other, h);
    int k = 0;
    while (k < 40 && h[k] == hex[k]) k++;
    if (k > *best) *best = k;
}

int git_odb_max_common_prefix(GitOdb *o, const GitOid *oid) {
    ensure_loaded(o);
    char hex[41];
    git_oid_hex(oid, hex);
    int best = 0;
    for (size_t k = 0; k < o->npacks; k++) {
        const Pack *p = o->packs[k];
        const uint32_t i = pack_lower_bound(p, oid->b, 20);
        GitOid other;
        if (i < p->count) {
            other = pack_name_at(p, i);
            common_with(oid, hex, &other, &best);
        }
        if (i + 1 < p->count) {
            other = pack_name_at(p, i + 1);
            common_with(oid, hex, &other, &best);
        }
        if (i > 0) {
            other = pack_name_at(p, i - 1);
            common_with(oid, hex, &other, &best);
        }
    }
    for (size_t di = 0; di < o->dirs.len; di++) {
        Str key = str_from(str_view(&o->dirs.items[di]));
        str_push(&key, '/');
        str_append_n(&key, hex, 2);
        GitOids *names = (GitOids *)strmap_get(&o->loose_names, str_view(&key));
        if (!names) {
            GitDirEntries ents = {NULL, 0, 0};
            git_list_dir(str_cstr(&key), &ents);
            GitOids found = {NULL, 0, 0};
            for (size_t i = 0; i < ents.len; i++) {
                if (ents.items[i].name.len != 38) continue;
                Str full = str_from(sv_make(hex, 2));
                str_append(&full, str_view(&ents.items[i].name));
                GitOid g;
                if (git_oid_from_hex(str_view(&full), &g)) array_push(&found, g);
                str_free(&full);
            }
            git_dir_entries_free(&ents);
            names = (GitOids *)strmap_put(&o->loose_names, str_view(&key), NULL);
            *names = found;
        }
        for (size_t i = 0; i < names->len; i++) common_with(oid, hex, &names->items[i], &best);
        str_free(&key);
    }
    return best;
}
