// .blend container, header, file-block and SDNA parsing. See blend_file.h.

#include "blend_file.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "deflate.h"
#include "zstd_decode.h"

static bool IsDigit(char c) { return c >= '0' && c <= '9'; }

static int ParseDigits(const Str *s, size_t pos, size_t n) {
    int v = 0;
    for (size_t i = 0; i < n; i++) {
        if (pos + i >= s->len || !IsDigit(s->ptr[pos + i])) return -1;
        v = v * 10 + (s->ptr[pos + i] - '0');
    }
    return v;
}

static bool Fail(Str *error, const char *msg) {
    if (error) str_set(error, sv_from_cstr(msg));
    return false;
}

// gzip (RFC 1952), possibly several members back to back.
static bool Gunzip(StrView in, Str *out, Str *error) {
    const unsigned char *p = (const unsigned char *)in.ptr;
    const size_t len = in.len;
    size_t pos = 0;
    str_clear(out);
    while (pos + 18 <= len && p[pos] == 0x1f && p[pos + 1] == 0x8b) {
        if (p[pos + 2] != 8) return Fail(error, "gzip: unsupported compression method");
        const unsigned flags = p[pos + 3];
        size_t q = pos + 10;
        if (flags & 4) {  // FEXTRA
            if (q + 2 > len) break;
            const size_t xlen = (size_t)p[q] | ((size_t)p[q + 1] << 8);
            q += 2 + xlen;
        }
        if (flags & 8) {  // FNAME
            while (q < len && p[q] != 0) q++;
            q++;
        }
        if (flags & 16) {  // FCOMMENT
            while (q < len && p[q] != 0) q++;
            q++;
        }
        if (flags & 2) q += 2;  // FHCRC
        if (q >= len) break;
        Str member = STR_INIT;
        size_t used = 0;
        if (!deflate_inflate_raw(p + q, len - q, &member, &used)) {
            str_free(&member);
            return Fail(error, "gzip: corrupt deflate stream");
        }
        str_append(out, str_view(&member));
        str_free(&member);
        pos = q + used + 8;  // CRC32 + ISIZE
    }
    if (out->len == 0) return Fail(error, "gzip: no data");
    return true;
}

const BlendField *blend_struct_find(const BlendStruct *s, StrView field) {
    const size_t *i = (const size_t *)strmap_get(&s->index, field);
    return i ? &s->fields[*i] : NULL;
}

bool blend_block_is(const BlendBlock *b, const char *c) {
    const size_t n = strlen(c);
    for (size_t i = 0; i < 4; i++) {
        const char want = i < n ? c[i] : '\0';
        if (b->code[i] != want) return false;
    }
    return true;
}

static void FreeStructs(BlendFile *f) {
    for (size_t s = 0; s < f->nstructs; s++) {
        BlendStruct *st = &f->structs[s];
        str_free(&st->name);
        for (size_t k = 0; k < st->nfields; k++) {
            str_free(&st->fields[k].type);
            str_free(&st->fields[k].name);
            str_free(&st->fields[k].decl);
        }
        free(st->fields);
        strmap_free(&st->index);
    }
    free(f->structs);
    f->structs = NULL;
    f->nstructs = 0;
    strmap_clear(&f->struct_index);
}

static void FreeLookups(BlendFile *f) {
    free(f->by_group_address);
    free(f->by_id_address);
    free(f->by_address);
    f->by_group_address = f->by_id_address = f->by_address = NULL;
    f->n_by_group_address = f->n_by_id_address = f->n_by_address = 0;
}

void blend_file_init(BlendFile *f) {
    memset(f, 0, sizeof *f);
    f->ptr_size = 8;
    f->compression = "";
    strmap_init(&f->struct_index, sizeof(size_t));
}

void blend_file_free(BlendFile *f) {
    str_free(&f->bytes);
    free(f->blocks);
    FreeStructs(f);
    strmap_free(&f->struct_index);
    FreeLookups(f);
    memset(f, 0, sizeof *f);
}

uint64_t blend_read_unsigned(const BlendFile *f, size_t offset, size_t bytes) {
    if (bytes == 0 || bytes > 8 || offset > f->bytes.len || bytes > f->bytes.len - offset) return 0;
    const unsigned char *p = (const unsigned char *)f->bytes.ptr + offset;
    uint64_t v = 0;
    if (f->big_endian) {
        for (size_t i = 0; i < bytes; i++) v = (v << 8) | p[i];
    } else {
        for (size_t i = bytes; i-- > 0;) v = (v << 8) | p[i];
    }
    return v;
}

int64_t blend_read_signed(const BlendFile *f, size_t offset, size_t bytes) {
    uint64_t v = blend_read_unsigned(f, offset, bytes);
    if (bytes > 0 && bytes < 8) {
        const uint64_t sign = (uint64_t)1 << (bytes * 8 - 1);
        if (v & sign) v |= ~((sign << 1) - 1);
    }
    return (int64_t)v;
}

float blend_read_float(const BlendFile *f, size_t offset) {
    const uint32_t u = (uint32_t)blend_read_unsigned(f, offset, 4);
    float x;
    memcpy(&x, &u, 4);
    return x;
}

double blend_read_double(const BlendFile *f, size_t offset) {
    const uint64_t u = blend_read_unsigned(f, offset, 8);
    double d;
    memcpy(&d, &u, 8);
    return d;
}

uint64_t blend_read_pointer(const BlendFile *f, size_t offset) { return blend_read_unsigned(f, offset, f->ptr_size); }

void blend_read_string(const BlendFile *f, size_t offset, size_t max, Str *out) {
    if (offset >= f->bytes.len) return;
    const size_t n = max < f->bytes.len - offset ? max : f->bytes.len - offset;
    const char *p = f->bytes.ptr + offset;
    size_t len = 0;
    while (len < n && p[len] != '\0') len++;
    str_append_n(out, p, len);
}

// --- old-address lookup tiers -------------------------------------------------

static int CompareAddress(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const BlendAddress *x = (const BlendAddress *)a, *y = (const BlendAddress *)b;
    if (x->group != y->group) return x->group < y->group ? -1 : 1;
    if (x->old != y->old) return x->old < y->old ? -1 : 1;
    return 0;
}

// Sorts a tier by key and keeps the first-added entry of each key (what
// std::map::emplace kept).
static size_t SortTier(BlendAddress *a, size_t n) {
    if (n == 0) return 0;
    sort_stable(a, n, sizeof *a, CompareAddress, NULL);
    size_t out = 1;
    for (size_t i = 1; i < n; i++)
        if (CompareAddress(&a[i], &a[out - 1], NULL) != 0) a[out++] = a[i];
    return out;
}

// The last entry whose key is <= (group, ptr), or NULL (std::map's
// upper_bound, then one step back).
static const BlendAddress *Floor(const BlendAddress *a, size_t n, size_t group, uint64_t ptr) {
    size_t lo = 0, hi = n;  // first index with key > (group, ptr)
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const bool le = a[mid].group < group || (a[mid].group == group && a[mid].old <= ptr);
        if (le) lo = mid + 1;
        else hi = mid;
    }
    return lo == 0 ? NULL : &a[lo - 1];
}

static bool ParseSdna(BlendFile *f, const BlendBlock *b, Str *error);

static bool ParseHeaderAndBlocks(BlendFile *f, Str *error) {
    const Str *bytes = &f->bytes;
    if (bytes->len < 12 || memcmp(bytes->ptr, "BLENDER", 7) != 0) return Fail(error, "not a .blend file (bad header)");
    size_t header_size;
    if (IsDigit(bytes->ptr[7])) {
        // "BLENDER17-01v0500": header size, '-', file-format version,
        // endianness, 4-digit Blender version.
        const int hs = ParseDigits(bytes, 7, 2);
        if (hs < 17 || bytes->len < (size_t)hs || bytes->ptr[9] != '-') return Fail(error, "bad .blend header");
        header_size = (size_t)hs;
        f->format = ParseDigits(bytes, 10, 2);
        if (f->format != 1) {
            if (error) {
                str_clear(error);
                str_appendf(error, "unsupported .blend file-format version %d", f->format);
            }
            return false;
        }
        const char endian = bytes->ptr[12];
        if (endian != 'v' && endian != 'V') return Fail(error, "bad .blend header");
        f->big_endian = endian == 'V';
        f->version = ParseDigits(bytes, 13, 4);
        f->ptr_size = 8;
    } else {
        header_size = 12;
        f->format = 0;
        if (bytes->ptr[7] == '_') {
            f->ptr_size = 4;
        } else if (bytes->ptr[7] == '-') {
            f->ptr_size = 8;
        } else {
            return Fail(error, "bad .blend header");
        }
        if (bytes->ptr[8] != 'v' && bytes->ptr[8] != 'V') return Fail(error, "bad .blend header");
        f->big_endian = bytes->ptr[8] == 'V';
        f->version = ParseDigits(bytes, 9, 3);
    }
    if (f->version < 0) return Fail(error, "bad .blend version");

    size_t pos = header_size;
    f->nblocks = 0;
    FreeLookups(f);
    for (;;) {
        BlendBlock b;
        memset(&b, 0, sizeof b);
        const size_t bhead_size = f->format == 1 ? 32 : (f->ptr_size == 8 ? 24 : 20);
        if (pos + bhead_size > bytes->len) {
            // Some writers omit ENDB; accept a clean end of blocks.
            if (pos == bytes->len) break;
            return Fail(error, "truncated .blend block header");
        }
        memcpy(b.code, bytes->ptr + pos, 4);
        if (f->format == 1) {
            b.sdna = (uint32_t)blend_read_unsigned(f, pos + 4, 4);
            b.old = blend_read_unsigned(f, pos + 8, 8);
            const int64_t len = blend_read_signed(f, pos + 16, 8);
            const int64_t nr = blend_read_signed(f, pos + 24, 8);
            if (len < 0 || nr < 0) return Fail(error, "corrupt .blend block header");
            b.len = (size_t)len;
            b.nr = (size_t)nr;
        } else {
            const int64_t len = blend_read_signed(f, pos + 4, 4);
            b.old = blend_read_pointer(f, pos + 8);
            b.sdna = (uint32_t)blend_read_unsigned(f, pos + 8 + f->ptr_size, 4);
            const int64_t nr = blend_read_signed(f, pos + 12 + f->ptr_size, 4);
            if (len < 0 || nr < 0) return Fail(error, "corrupt .blend block header");
            b.len = (size_t)len;
            b.nr = (size_t)nr;
        }
        pos += bhead_size;
        b.offset = pos;
        if (blend_block_is(&b, "ENDB")) break;
        if (b.len > bytes->len - pos) return Fail(error, "truncated .blend block");
        pos += b.len;
        if (f->nblocks == f->blocks_cap) {
            f->blocks_cap = f->blocks_cap ? f->blocks_cap * 2 : 64;
            f->blocks = (BlendBlock *)xrealloc(f->blocks, xmul(f->blocks_cap, sizeof *f->blocks));
        }
        f->blocks[f->nblocks++] = b;
    }
    const size_t n = f->nblocks;
    f->by_group_address = (BlendAddress *)xmalloc(xmul(n + 1, sizeof(BlendAddress)));
    f->by_id_address = (BlendAddress *)xmalloc(xmul(n + 1, sizeof(BlendAddress)));
    f->by_address = (BlendAddress *)xmalloc(xmul(n + 1, sizeof(BlendAddress)));
    const BlendBlock *dna = NULL;
    size_t owner = 0;
    for (size_t i = 0; i < n; i++) {
        BlendBlock *b = &f->blocks[i];
        if (blend_block_is(b, "DNA1")) dna = b;
        const bool is_data = blend_block_is(b, "DATA");
        if (!is_data) owner = i;
        b->group = owner;
        if (b->old == 0) continue;
        const BlendAddress grouped = {owner, b->old, i};
        const BlendAddress plain = {0, b->old, i};
        f->by_group_address[f->n_by_group_address++] = grouped;
        if (!is_data) f->by_id_address[f->n_by_id_address++] = plain;
        f->by_address[f->n_by_address++] = plain;
    }
    f->n_by_group_address = SortTier(f->by_group_address, f->n_by_group_address);
    f->n_by_id_address = SortTier(f->by_id_address, f->n_by_id_address);
    f->n_by_address = SortTier(f->by_address, f->n_by_address);
    if (!dna) return Fail(error, ".blend file has no DNA1 (SDNA) block");
    return ParseSdna(f, dna, error);
}

// --- SDNA -------------------------------------------------------------------

typedef ARRAY(StrView) ViewList;

typedef struct SdnaReader {
    const BlendFile *f;
    size_t base, end, pos, block_len;
} SdnaReader;

static bool Expect(SdnaReader *r, const char *tag) {
    if (r->pos + 4 > r->end || memcmp(r->f->bytes.ptr + r->pos, tag, 4) != 0) return false;
    r->pos += 4;
    return true;
}

static void Align4(SdnaReader *r) { r->pos = r->base + ((r->pos - r->base + 3) & ~(size_t)3); }

static bool ReadStrings(SdnaReader *r, ViewList *out) {
    if (r->pos + 4 > r->end) return false;
    const int64_t n = blend_read_signed(r->f, r->pos, 4);
    r->pos += 4;
    if (n < 0 || (uint64_t)n > r->block_len) return false;
    array_reserve(out, (size_t)n);
    const char *bytes = r->f->bytes.ptr;
    for (int64_t i = 0; i < n; i++) {
        size_t e = r->pos;
        while (e < r->end && bytes[e] != '\0') e++;
        if (e >= r->end) return false;
        array_push(out, sv_make(bytes + r->pos, e - r->pos));
        r->pos = e + 1;
    }
    Align4(r);
    return true;
}

typedef struct RawField {
    size_t type, name;
} RawField;

typedef struct RawStruct {
    size_t type;
    RawField *fields;
    size_t nfields;
} RawStruct;

static bool SdnaFail(Str *error, const char *msg) {
    if (error) {
        str_clear(error);
        str_appendf(error, "SDNA: %s", msg);
    }
    return false;
}

static void ParseFieldDecl(BlendField *fld) {
    const StrView d = str_view(&fld->decl);
    const bool func = d.len > 1 && d.ptr[0] == '(' && d.ptr[1] == '*';
    size_t count = 1;
    for (size_t i = 0; i < d.len; i++) {
        const char c = d.ptr[i];
        if (c == '*') {
            fld->pointer_depth++;
        } else if (c == '[') {
            const size_t close = sv_find_char(d, ']', i);
            if (close == SV_NPOS) break;
            size_t n = 0;
            for (size_t k = i + 1; k < close; k++) {
                if (IsDigit(d.ptr[k])) n = n * 10 + (size_t)(d.ptr[k] - '0');
            }
            count *= n;
            i = close;
        } else if (c == '(' || c == ')') {
            if (func && c == ')' && fld->name.len > 0) {
                // "(*func)()": the name ends at the first ')'.
                break;
            }
        } else {
            str_push(&fld->name, c);
        }
    }
    if (func && fld->pointer_depth == 0) fld->pointer_depth = 1;
    fld->count = count;
}

static bool ParseSdna(BlendFile *f, const BlendBlock *b, Str *error) {
    SdnaReader r = {f, b->offset, b->offset + b->len, b->offset, b->len};
    ViewList names = ARRAY_INIT, types = ARRAY_INIT;
    size_t *tlen = NULL;
    RawStruct *raw = NULL;
    size_t nraw = 0;
    IntMap type_to_struct;
    intmap_init(&type_to_struct, sizeof(size_t));
    bool ok = false;
    if (!Expect(&r, "SDNA") || !Expect(&r, "NAME") || !ReadStrings(&r, &names)) {
        SdnaFail(error, "bad NAME section");
        goto done;
    }
    if (!Expect(&r, "TYPE") || !ReadStrings(&r, &types)) {
        SdnaFail(error, "bad TYPE section");
        goto done;
    }
    if (!Expect(&r, "TLEN")) {
        SdnaFail(error, "bad TLEN section");
        goto done;
    }
    tlen = (size_t *)xcalloc(types.len + 1, sizeof *tlen);
    if (r.pos + 2 * types.len > r.end) {
        SdnaFail(error, "bad TLEN section");
        goto done;
    }
    for (size_t i = 0; i < types.len; i++) tlen[i] = (size_t)blend_read_unsigned(f, r.pos + 2 * i, 2);
    r.pos += 2 * types.len;
    Align4(&r);
    if (!Expect(&r, "STRC") || r.pos + 4 > r.end) {
        SdnaFail(error, "bad STRC section");
        goto done;
    }
    const int64_t nstructs = blend_read_signed(f, r.pos, 4);
    r.pos += 4;
    if (nstructs < 0) {
        SdnaFail(error, "bad STRC section");
        goto done;
    }

    // Struct names first, so field types can be resolved to struct indices.
    // (Grown as entries are read: the count is the file's word, and a
    // corrupt one must not size an allocation.)
    size_t raw_cap = 0;
    for (int64_t s = 0; s < nstructs; s++) {
        if (r.pos + 4 > r.end) {
            SdnaFail(error, "truncated STRC section");
            goto done;
        }
        if (nraw == raw_cap) {
            raw_cap = raw_cap ? raw_cap * 2 : 64;
            raw = (RawStruct *)xrealloc(raw, xmul(raw_cap, sizeof *raw));
        }
        RawStruct *rs = &raw[nraw++];
        memset(rs, 0, sizeof *rs);
        rs->type = (size_t)blend_read_unsigned(f, r.pos, 2);
        const size_t nf = (size_t)blend_read_unsigned(f, r.pos + 2, 2);
        r.pos += 4;
        if (rs->type >= types.len || r.pos + 4 * nf > r.end) {
            SdnaFail(error, "corrupt STRC entry");
            goto done;
        }
        rs->fields = (RawField *)xcalloc(nf + 1, sizeof *rs->fields);
        for (size_t k = 0; k < nf; k++) {
            const size_t ft = (size_t)blend_read_unsigned(f, r.pos, 2);
            const size_t fn = (size_t)blend_read_unsigned(f, r.pos + 2, 2);
            r.pos += 4;
            if (ft >= types.len || fn >= names.len) {
                SdnaFail(error, "corrupt STRC field");
                goto done;
            }
            rs->fields[rs->nfields].type = ft;
            rs->fields[rs->nfields].name = fn;
            rs->nfields++;
        }
    }
    FreeStructs(f);
    f->structs = (BlendStruct *)xcalloc(nraw + 1, sizeof *f->structs);
    f->nstructs = nraw;
    for (size_t s = 0; s < nraw; s++) {
        BlendStruct *st = &f->structs[s];
        strmap_init(&st->index, sizeof(size_t));
        st->name = str_from(types.items[raw[s].type]);
        st->size = tlen[raw[s].type];
        bool added = false;
        size_t *slot = (size_t *)strmap_put(&f->struct_index, str_view(&st->name), &added);
        if (added) *slot = s;
        size_t *ts = (size_t *)intmap_put(&type_to_struct, raw[s].type, &added);
        if (added) *ts = s;
    }
    for (size_t s = 0; s < nraw; s++) {
        BlendStruct *st = &f->structs[s];
        st->fields = (BlendField *)xcalloc(raw[s].nfields + 1, sizeof *st->fields);
        st->fields_cap = raw[s].nfields;
        size_t offset = 0;
        for (size_t k = 0; k < raw[s].nfields; k++) {
            const size_t ft = raw[s].fields[k].type, fn = raw[s].fields[k].name;
            BlendField *fld = &st->fields[st->nfields];
            fld->type = str_from(types.items[ft]);
            fld->decl = str_from(names.items[fn]);
            fld->struct_index = -1;
            ParseFieldDecl(fld);
            if (fld->pointer_depth > 0) {
                fld->elem_size = f->ptr_size;
            } else {
                fld->elem_size = tlen[ft];
                fld->is_float = sv_eq_cstr(str_view(&fld->type), "float") || sv_eq_cstr(str_view(&fld->type), "double");
                const size_t *si = (const size_t *)intmap_get(&type_to_struct, ft);
                if (si) fld->struct_index = (int)*si;
            }
            fld->size = fld->elem_size * fld->count;
            fld->offset = offset;
            offset += fld->size;
            if (st->nfields == 0)
                st->is_id = sv_eq_cstr(str_view(&fld->type), "ID") && sv_eq_cstr(str_view(&fld->name), "id") && fld->pointer_depth == 0;
            bool added = false;
            size_t *slot = (size_t *)strmap_put(&st->index, str_view(&fld->name), &added);
            if (added) *slot = st->nfields;
            st->nfields++;
        }
    }
    ok = true;
done:
    for (size_t s = 0; s < nraw; s++) free(raw[s].fields);
    free(raw);
    free(tlen);
    array_free(&names);
    array_free(&types);
    intmap_free(&type_to_struct);
    return ok;
}

bool blend_file_parse(BlendFile *f, StrView bytes, Str *error) {
    f->compression = "";
    const unsigned char *p = (const unsigned char *)bytes.ptr;
    if (bytes.len >= 2 && p[0] == 0x1f && p[1] == 0x8b) {
        Str raw = STR_INIT;
        if (!Gunzip(bytes, &raw, error)) {
            str_free(&raw);
            return false;
        }
        str_free(&f->bytes);
        f->bytes = raw;
        f->compression = "gzip";
    } else if (zstd_looks_like(p, bytes.len)) {
        Str raw = STR_INIT, err = STR_INIT;
        if (!zstd_decompress(p, bytes.len, &raw, error ? &err : NULL, 0)) {
            if (error) str_set(error, str_view(&err));
            str_free(&raw);
            str_free(&err);
            return false;
        }
        str_free(&err);
        str_free(&f->bytes);
        f->bytes = raw;
        f->compression = "zstd";
    } else {
        str_set(&f->bytes, bytes);
    }
    return ParseHeaderAndBlocks(f, error);
}

bool blend_file_load(BlendFile *f, const char *path, Str *error) {
    FILE *in = fopen(path, "rb");
    if (!in) {
        if (error) {
            str_clear(error);
            str_appendf(error, "cannot open %s", path);
        }
        return false;
    }
    // (A directory opens and reads as empty, as std::ifstream had it.)
    Str bytes = STR_INIT;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) str_append_n(&bytes, buf, n);
    fclose(in);
    const bool ok = blend_file_parse(f, str_view(&bytes), error);
    str_free(&bytes);
    return ok;
}

const BlendStruct *blend_file_find_struct(const BlendFile *f, StrView name) {
    const size_t *i = (const size_t *)strmap_get(&f->struct_index, name);
    return i ? &f->structs[*i] : NULL;
}

const BlendStruct *blend_file_struct_of(const BlendFile *f, const BlendBlock *b) {
    return b->sdna < f->nstructs ? &f->structs[b->sdna] : NULL;
}

static const BlendBlock *Contains(const BlendFile *f, size_t index, uint64_t ptr, size_t *inner) {
    const BlendBlock *b = &f->blocks[index];
    if (ptr < b->old) return NULL;
    const uint64_t delta = ptr - b->old;
    if (delta != 0 && delta >= b->len) return NULL;
    if (inner) *inner = (size_t)delta;
    return b;
}

static const BlendBlock *InTier(const BlendFile *f, const BlendAddress *tier, size_t n, uint64_t ptr, size_t *inner) {
    const BlendAddress *a = Floor(tier, n, 0, ptr);
    return a ? Contains(f, a->block, ptr, inner) : NULL;
}

const BlendBlock *blend_file_block_for(const BlendFile *f, uint64_t ptr, size_t group, size_t *inner, bool want_id) {
    if (ptr == 0) return NULL;
    if (want_id) {
        const BlendBlock *b = InTier(f, f->by_id_address, f->n_by_id_address, ptr, inner);
        if (b) return b;
    }
    const BlendAddress *a = Floor(f->by_group_address, f->n_by_group_address, group, ptr);
    if (a && a->group == group) {
        const BlendBlock *b = Contains(f, a->block, ptr, inner);
        if (b) return b;
    }
    const BlendBlock *b = InTier(f, f->by_id_address, f->n_by_id_address, ptr, inner);
    if (b) return b;
    return InTier(f, f->by_address, f->n_by_address, ptr, inner);
}

// --- views ------------------------------------------------------------------

BlendView blend_view(const BlendFile *f, const BlendStruct *s, size_t offset, size_t group) {
    BlendView v = {f, s, offset, group};
    return v;
}

static BlendView NoView(void) {
    BlendView v = {NULL, NULL, 0, 0};
    return v;
}

bool blend_view_valid(BlendView v) { return v.file != NULL && v.type != NULL; }

static const BlendField *FindField(BlendView v, const char *field) { return blend_struct_find(v.type, sv_from_cstr(field)); }

bool blend_view_has(BlendView v, const char *field) { return blend_view_valid(v) && FindField(v, field) != NULL; }

// double -> int64_t as x86's cvttsd2si does it: out of range (or NaN)
// gives INT64_MIN, where the C++ cast was undefined.
static int64_t DoubleToI64(double d) {
    if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) return INT64_MIN;
    return (int64_t)d;
}

static bool IsUnsignedType(const Str *t) {
    static const char *const k[] = {"char", "uchar", "ushort", "uint", "uint8_t", "uint16_t", "uint32_t", "uint64_t", "ulong"};
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (sv_eq_cstr(str_view(t), k[i])) return true;
    return false;
}

int64_t blend_view_int(BlendView v, const char *field, int64_t def, size_t index) {
    if (!blend_view_valid(v)) return def;
    const BlendField *f = FindField(v, field);
    if (!f || index >= f->count || f->pointer_depth > 0) return def;
    const size_t at = v.offset + f->offset + index * f->elem_size;
    if (f->is_float) return DoubleToI64(f->elem_size == 8 ? blend_read_double(v.file, at) : (double)blend_read_float(v.file, at));
    if (f->elem_size == 0 || f->elem_size > 8) return def;
    if (IsUnsignedType(&f->type)) return (int64_t)blend_read_unsigned(v.file, at, f->elem_size);
    return blend_read_signed(v.file, at, f->elem_size);
}

double blend_view_float(BlendView v, const char *field, double def, size_t index) {
    if (!blend_view_valid(v)) return def;
    const BlendField *f = FindField(v, field);
    if (!f || index >= f->count || f->pointer_depth > 0) return def;
    if (!f->is_float) return (double)blend_view_int(v, field, DoubleToI64(def), index);
    const size_t at = v.offset + f->offset + index * f->elem_size;
    return f->elem_size == 8 ? blend_read_double(v.file, at) : (double)blend_read_float(v.file, at);
}

uint64_t blend_view_ptr(BlendView v, const char *field, size_t index) {
    if (!blend_view_valid(v)) return 0;
    const BlendField *f = FindField(v, field);
    if (!f || f->pointer_depth == 0 || index >= f->count) return 0;
    return blend_read_pointer(v.file, v.offset + f->offset + index * f->elem_size);
}

void blend_view_str(BlendView v, const char *field, Str *out) {
    if (!blend_view_valid(v)) return;
    const BlendField *f = FindField(v, field);
    if (!f || f->pointer_depth > 0) return;
    blend_read_string(v.file, v.offset + f->offset, f->size, out);
}

BlendView blend_view_sub(BlendView v, const char *field) {
    if (!blend_view_valid(v)) return NoView();
    const BlendField *f = FindField(v, field);
    if (!f || f->pointer_depth > 0 || f->struct_index < 0) return NoView();
    return blend_view(v.file, &v.file->structs[(size_t)f->struct_index], v.offset + f->offset, v.group);
}

static BlendView ViewAtTyped(const BlendFile *f, uint64_t ptr, size_t group, const BlendStruct *want, bool typed) {
    size_t inner = 0;
    if (typed && !want) return NoView();
    const BlendBlock *b = blend_file_block_for(f, ptr, group, &inner, want && want->is_id);
    if (!b) return NoView();
    const BlendStruct *s = want ? want : blend_file_struct_of(f, b);
    if (!s) return NoView();
    if (inner + s->size > b->len) return NoView();
    return blend_view(f, s, b->offset + inner, b->group);
}

BlendView blend_view_deref(BlendView v, const char *field, size_t index) {
    if (!blend_view_valid(v)) return NoView();
    const BlendField *f = FindField(v, field);
    if (!f || f->pointer_depth == 0) return NoView();
    const uint64_t ptr = blend_view_ptr(v, field, index);
    if (f->pointer_depth == 1 && f->type.len > 0) {
        const BlendStruct *t = blend_file_find_struct(v.file, str_view(&f->type));
        if (t) return ViewAtTyped(v.file, ptr, v.group, t, true);
    }
    return ViewAtTyped(v.file, ptr, v.group, NULL, false);
}

BlendView blend_view_at(BlendView v, size_t n) {
    if (!blend_view_valid(v)) return NoView();
    const size_t at = v.offset + n * v.type->size;
    if (at + v.type->size > v.file->bytes.len) return NoView();
    return blend_view(v.file, v.type, at, v.group);
}

BlendView blend_view_at_address(const BlendFile *f, uint64_t ptr, size_t group, const char *type) {
    const bool typed = type && *type;
    const BlendStruct *want = typed ? blend_file_find_struct(f, sv_from_cstr(type)) : NULL;
    return ViewAtTyped(f, ptr, group, want, typed);
}

BlendView blend_view_of_block(const BlendFile *f, size_t index) {
    if (index >= f->nblocks) return NoView();
    const BlendBlock *b = &f->blocks[index];
    const BlendStruct *s = blend_file_struct_of(f, b);
    if (!s || s->size > b->len) return NoView();
    return blend_view(f, s, b->offset, b->group);
}
