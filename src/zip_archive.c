#include "zip_archive.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "deflate.h"

void zip_entries_free(ZipEntries *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].name);
        str_free(&l->items[i].data);
    }
    free(l->items);
    l->items = NULL;
    l->len = l->cap = 0;
}

void zip_entries_push(ZipEntries *l, StrView name, StrView data, bool store) {
    l->items = (ZipEntry *)array_grow_(l->items, &l->cap, l->len + 1, sizeof *l->items);
    ZipEntry *e = &l->items[l->len++];
    e->name = str_from(name);
    e->data = str_from(data);
    e->store = store;
}

static void append_le16(Str *s, uint16_t v) {
    str_push(s, (char)(v & 0xff));
    str_push(s, (char)((v >> 8) & 0xff));
}

static void append_le32(Str *s, uint32_t v) {
    str_push(s, (char)(v & 0xff));
    str_push(s, (char)((v >> 8) & 0xff));
    str_push(s, (char)((v >> 16) & 0xff));
    str_push(s, (char)((v >> 24) & 0xff));
}

static uint16_t read_le16(const unsigned char *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static uint32_t read_le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

typedef struct CdRecord {
    uint32_t crc, comp_size, uncomp_size, local_offset;
    uint16_t method;
} CdRecord;

void zip_build_archive(const ZipEntry *entries, size_t n, Str *out) {
    CdRecord *cd = (CdRecord *)xmalloc((n ? n : 1) * sizeof *cd);
    const size_t base = out->len;  // offsets are relative to the archive's own start
    for (size_t i = 0; i < n; i++) {
        const ZipEntry *e = &entries[i];
        const unsigned char *bytes = (const unsigned char *)str_cstr(&e->data);
        const uint32_t crc = deflate_crc32(0, bytes, e->data.len);
        Str compressed = STR_INIT;
        StrView comp_data = str_view(&e->data);
        uint16_t method = 0;
        if (!e->store && e->data.len > 0) {
            deflate_raw(bytes, e->data.len, &compressed);
            if (compressed.len > 0 && compressed.len < e->data.len) {
                comp_data = str_view(&compressed);
                method = 8;
            }  // else incompressible/tiny -- store rather than grow
        }
        const uint32_t local_offset = (uint32_t)(out->len - base);
        str_append(out, SV_LIT("PK\x03\x04"));
        append_le16(out, 20);    // version needed
        append_le16(out, 0);     // general purpose flag -- always 0: no data descriptor, no UTF-8 flag needed (ASCII names only)
        append_le16(out, method);
        append_le16(out, 0);     // mod time
        append_le16(out, 0x21);  // mod date: 1980-01-01, the standard "no real timestamp" zip placeholder
        append_le32(out, crc);
        append_le32(out, (uint32_t)comp_data.len);
        append_le32(out, (uint32_t)e->data.len);
        append_le16(out, (uint16_t)e->name.len);
        append_le16(out, 0);  // extra field length
        str_append(out, str_view(&e->name));
        str_append(out, comp_data);
        const CdRecord r = {crc, (uint32_t)comp_data.len, (uint32_t)e->data.len, local_offset, method};
        cd[i] = r;
        str_free(&compressed);
    }
    const uint32_t cd_offset = (uint32_t)(out->len - base);
    for (size_t i = 0; i < n; i++) {
        const CdRecord *r = &cd[i];
        str_append(out, SV_LIT("PK\x01\x02"));
        append_le16(out, 20);  // version made by
        append_le16(out, 20);  // version needed
        append_le16(out, 0);   // general purpose flag
        append_le16(out, r->method);
        append_le16(out, 0);     // mod time
        append_le16(out, 0x21);  // mod date
        append_le32(out, r->crc);
        append_le32(out, r->comp_size);
        append_le32(out, r->uncomp_size);
        append_le16(out, (uint16_t)entries[i].name.len);
        append_le16(out, 0);  // extra field length
        append_le16(out, 0);  // comment length
        append_le16(out, 0);  // disk number start
        append_le16(out, 0);  // internal file attributes
        append_le32(out, 0);  // external file attributes
        append_le32(out, r->local_offset);
        str_append(out, str_view(&entries[i].name));
    }
    const uint32_t cd_size = (uint32_t)(out->len - base) - cd_offset;
    str_append(out, SV_LIT("PK\x05\x06"));
    append_le16(out, 0);              // this disk number
    append_le16(out, 0);              // disk with start of central directory
    append_le16(out, (uint16_t)n);    // entries on this disk
    append_le16(out, (uint16_t)n);    // total entries
    append_le32(out, cd_size);
    append_le32(out, cd_offset);
    append_le16(out, 0);  // comment length
    free(cd);
}

typedef struct CentralEntry {
    StrView name;  // into the archive bytes
    uint32_t crc, comp_size, uncomp_size, local_offset;
    uint16_t method;
} CentralEntry;

typedef struct CentralEntries {
    CentralEntry *items;
    size_t len, cap;
} CentralEntries;

static bool find_eocd(const unsigned char *data, size_t len, size_t *eocd_pos) {
    if (len < 22) return false;
    const size_t search_start = len > 65557 ? len - 65557 : 0;
    for (size_t pos = len - 22 + 1; pos-- > search_start;) {
        if (data[pos] == 'P' && data[pos + 1] == 'K' && data[pos + 2] == 0x05 && data[pos + 3] == 0x06) {
            *eocd_pos = pos;
            return true;
        }
        if (pos == search_start) break;
    }
    return false;
}

static bool parse_central_directory(const unsigned char *data, size_t len, CentralEntries *entries, Str *error) {
    size_t eocd_pos = 0;
    if (!find_eocd(data, len, &eocd_pos)) {
        str_set(error, SV_LIT("not a valid zip archive (no end-of-central-directory record)"));
        return false;
    }
    if (eocd_pos + 22 > len) {
        str_set(error, SV_LIT("truncated end-of-central-directory record"));
        return false;
    }
    const unsigned char *eocd = data + eocd_pos;
    const uint16_t total_entries = read_le16(eocd + 10);
    const uint32_t cd_size = read_le32(eocd + 12);
    const uint32_t cd_offset = read_le32(eocd + 16);
    if (cd_offset > len || (uint64_t)cd_offset + cd_size > len) {
        str_set(error, SV_LIT("central directory out of range"));
        return false;
    }
    size_t pos = cd_offset;
    for (uint16_t i = 0; i < total_entries; i++) {
        if (pos + 46 > len || memcmp(data + pos, "PK\x01\x02", 4) != 0) {
            str_set(error, SV_LIT("malformed central directory entry"));
            return false;
        }
        const unsigned char *rec = data + pos;
        CentralEntry e;
        e.method = read_le16(rec + 10);
        e.crc = read_le32(rec + 16);
        e.comp_size = read_le32(rec + 20);
        e.uncomp_size = read_le32(rec + 24);
        const uint16_t name_len = read_le16(rec + 28);
        const uint16_t extra_len = read_le16(rec + 30);
        const uint16_t comment_len = read_le16(rec + 32);
        e.local_offset = read_le32(rec + 42);
        pos += 46;
        if (pos + name_len > len) {
            str_set(error, SV_LIT("malformed central directory entry name"));
            return false;
        }
        e.name = sv_make((const char *)data + pos, name_len);
        pos += (size_t)name_len + extra_len + comment_len;
        entries->items = (CentralEntry *)array_grow_(entries->items, &entries->cap, entries->len + 1, sizeof *entries->items);
        entries->items[entries->len++] = e;
    }
    return true;
}

static bool extract_entry(const unsigned char *data, size_t len, const CentralEntry *e, Str *out) {
    // 32-bit arithmetic, as the C++ did (uint32_t + int stays unsigned int).
    if (e->local_offset + 30u > len || memcmp(data + e->local_offset, "PK\x03\x04", 4) != 0) return false;
    const unsigned char *local = data + e->local_offset;
    const uint16_t name_len = read_le16(local + 26);
    const uint16_t extra_len = read_le16(local + 28);
    const size_t data_start = (uint32_t)(e->local_offset + 30u + name_len + extra_len);
    if (data_start + e->comp_size > len) return false;
    if (e->method == 0) {
        str_set(out, sv_make((const char *)data + data_start, e->comp_size));
    } else if (e->method == 8) {
        if (!deflate_inflate_raw(data + data_start, e->comp_size, out, NULL)) return false;
    } else {
        return false;  // unsupported method -- see MINIZ_REMOVAL_PLAN.md's Scoping decision 1: DEFLATE/STORED only
    }
    if (out->len != e->uncomp_size) return false;
    const uint32_t actual_crc = deflate_crc32(0, (const unsigned char *)str_cstr(out), out->len);
    return actual_crc == e->crc;
}

bool zip_extract(const unsigned char *zip_bytes, size_t zip_len, const char *entry_name, Str *out) {
    CentralEntries entries = {NULL, 0, 0};
    Str error = STR_INIT;
    bool ok = false;
    if (parse_central_directory(zip_bytes, zip_len, &entries, &error)) {
        const StrView want = sv_from_cstr(entry_name);
        for (size_t i = 0; i < entries.len; i++) {
            if (sv_eq(entries.items[i].name, want)) {
                ok = extract_entry(zip_bytes, zip_len, &entries.items[i], out);
                break;
            }
        }
    }
    str_free(&error);
    free(entries.items);
    return ok;
}

bool zip_list_all(const unsigned char *zip_bytes, size_t zip_len, ZipEntries *out, Str *error) {
    CentralEntries entries = {NULL, 0, 0};
    if (!parse_central_directory(zip_bytes, zip_len, &entries, error)) {
        free(entries.items);
        return false;
    }
    zip_entries_free(out);
    bool ok = true;
    Str content = STR_INIT;
    for (size_t i = 0; i < entries.len; i++) {
        const CentralEntry *e = &entries.items[i];
        if (!extract_entry(zip_bytes, zip_len, e, &content)) {
            str_set(error, SV_LIT("failed to extract entry '"));
            str_append(error, e->name);
            str_push(error, '\'');
            ok = false;
            break;
        }
        zip_entries_push(out, e->name, str_view(&content), e->method == 0);
    }
    str_free(&content);
    free(entries.items);
    return ok;
}
