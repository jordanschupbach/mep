#include "pdf_xref.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"
#include "pdf_filters.h"

struct PdfObjStmCache {
    Mutex mtx;
    IntMap map;  // stream number -> PdfDecodedObjStm *
};

// See pdf_xref_resolve_object: how deep a chain of indirect /Length
// lookups may nest before it is treated as unresolvable.
#define MAX_LENGTH_DEPTH 100

static bool match_keyword(const unsigned char *data, size_t len, size_t pos, const char *keyword) {
    size_t klen = strlen(keyword);
    if (pos + klen > len) return false;
    for (size_t i = 0; i < klen; ++i) {
        if (data[pos + i] != (unsigned char)keyword[i]) return false;
    }
    return true;
}

// Searches backward from the end of the buffer for the last occurrence
// of `needle` -- used for "startxref" (a file can contain more than one,
// across incremental updates; only the last is authoritative) and, in
// recovery mode, the last "trailer" keyword.
static bool find_last(const unsigned char *data, size_t len, const char *needle, size_t *out_pos) {
    size_t nlen = strlen(needle);
    if (nlen > len) return false;
    for (size_t i = len - nlen;; --i) {
        if (match_keyword(data, len, i, needle)) {
            *out_pos = i;
            return true;
        }
        if (i == 0) break;
    }
    return false;
}

static bool read_uint(const unsigned char *data, size_t len, size_t *pos, long long *out) {
    size_t start = *pos;
    long long value = 0;
    while (*pos < len && isdigit(data[*pos])) {
        // Wraps like the signed arithmetic it stands for, without the overflow.
        value = (long long)((unsigned long long)value * 10u + (unsigned long long)(data[*pos] - '0'));
        ++*pos;
    }
    if (*pos == start) return false;
    *out = value;
    return true;
}

static long long read_big_endian_field(const unsigned char *data, size_t width) {
    unsigned long long value = 0;
    for (size_t i = 0; i < width; ++i) value = (value << 8) | data[i];
    return (long long)value;
}

static uint64_t entry_key(int num) { return (uint64_t)(int64_t)num; }

const PdfXrefEntry *pdf_xref_find(const PdfXref *x, int num) {
    return (const PdfXrefEntry *)intmap_get(&x->entries, entry_key(num));
}

size_t pdf_xref_count(const PdfXref *x) { return intmap_len(&x->entries); }

static int int_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y;
}

int *pdf_xref_sorted_nums(const PdfXref *x) {
    size_t n = intmap_len(&x->entries);
    int *nums = (int *)xmalloc((n + 1) * sizeof *nums);
    for (size_t i = 0; i < n; ++i) nums[i] = (int)(int64_t)intmap_key_at(&x->entries, i);
    sort_stable(nums, n, sizeof *nums, int_cmp, NULL);
    return nums;
}

// Inserts `e` for `num` unless the number is already present (first wins).
static void entries_emplace(PdfXref *x, int num, const PdfXrefEntry *e) {
    bool added = false;
    PdfXrefEntry *slot = (PdfXrefEntry *)intmap_put(&x->entries, entry_key(num), &added);
    if (added) *slot = *e;
}

static void free_objstm_cache(PdfObjStmCache *cache) {
    for (size_t i = 0; i < intmap_len(&cache->map); ++i) {
        PdfDecodedObjStm *stm = *(PdfDecodedObjStm **)intmap_value_at(&cache->map, i);
        str_free(&stm->body);
        intmap_free(&stm->offset);
        free(stm);
    }
    intmap_free(&cache->map);
    mutex_destroy(&cache->mtx);
    free(cache);
}

void pdf_xref_init(PdfXref *x) {
    intmap_init(&x->entries, sizeof(PdfXrefEntry));
    pdf_obj_init(&x->trailer);
    x->is_encrypted = false;
    x->encryption = NULL;
    x->objstm_cache = (PdfObjStmCache *)xmalloc(sizeof *x->objstm_cache);
    mutex_init(&x->objstm_cache->mtx);
    intmap_init(&x->objstm_cache->map, sizeof(PdfDecodedObjStm *));
}

static void clear_encryption(PdfXref *x) {
    if (x->encryption) {
        pdfcrypt_state_free(x->encryption);
        free(x->encryption);
        x->encryption = NULL;
    }
}

void pdf_xref_free(PdfXref *x) {
    intmap_free(&x->entries);
    pdf_obj_free(&x->trailer);
    clear_encryption(x);
    if (x->objstm_cache) free_objstm_cache(x->objstm_cache);
    x->objstm_cache = NULL;
    x->is_encrypted = false;
}

bool pdf_xref_is_encrypted(const PdfXref *x) { return x->is_encrypted; }

const PdfEncryptionState *pdf_xref_encryption(const PdfXref *x) { return x->encryption; }

// Reads /Encrypt (if any) off the trailer and, if present, attempts to
// authenticate an empty user password against it -- called at the tail
// of both pdf_xref_load and pdf_xref_recover_by_scanning (the latter
// both as pdf_xref_load's own fallback and as a standalone entry point
// in its own right, per its own public doc comment) so the encryption
// state is always populated from whatever trailer each of them actually
// ends up with; deliberately not guarded against being called twice for
// the same document (pdf_xref_load falling back to recovery still calls
// this a second time at its own tail) -- a few dozen bytes' worth of
// MD5, re-run once more, is not worth threading extra state around to
// avoid.
static void setup_encryption(PdfXref *x, const unsigned char *data, size_t len) {
    x->is_encrypted = false;
    clear_encryption(x);

    const PdfObj *encrypt_ref = pdf_obj_find(&x->trailer, "Encrypt");
    if (!encrypt_ref || pdf_obj_is_null(encrypt_ref)) return;
    x->is_encrypted = true;

    // The /Encrypt dict's own object number, if it's an indirect
    // reference (the overwhelmingly common real-world case) -- -1 if
    // embedded directly in the trailer, matching PdfEncryptionState's
    // own "no object number to exclude from decryption" convention (see
    // pdf_crypt.h). Resolved via pdf_xref_resolve_object with the
    // encryption state still NULL (just cleared above), so this lookup
    // itself is never decrypted -- correct either way, since spec 7.6.1
    // says the Encrypt dict's own strings are never encrypted in the
    // first place.
    PdfObj encrypt_dict = PDF_OBJ_INIT;
    int encrypt_obj_num = -1;
    if (pdf_obj_is_reference(encrypt_ref)) {
        encrypt_obj_num = encrypt_ref->ref_val.num;
        pdf_xref_resolve_object(data, len, x, encrypt_ref->ref_val.num, encrypt_ref->ref_val.gen, &encrypt_dict);
    } else {
        pdf_obj_copy(&encrypt_dict, encrypt_ref);
    }
    if (!pdf_obj_is_dict(&encrypt_dict)) {
        pdf_obj_free(&encrypt_dict);
        return;
    }

    // Trailer's own /ID array, first element -- required by Algorithm 2
    // and never itself encrypted (it's a direct trailer entry, never
    // reached through pdf_xref_resolve_object's decryption path at all).
    StrView id0 = SV_LIT("");
    const PdfObj *id = pdf_obj_find(&x->trailer, "ID");
    if (id && pdf_obj_is_array(id) && id->array_val.len > 0 && pdf_obj_is_string(&id->array_val.items[0]))
        id0 = str_view(&id->array_val.items[0].str_val);

    PdfEncryptionState *state = (PdfEncryptionState *)xmalloc(sizeof *state);
    pdfcrypt_state_init(state);
    if (pdfcrypt_setup_standard_security_handler(&encrypt_dict, id0, encrypt_obj_num, state)) {
        x->encryption = state;
    } else {
        pdfcrypt_state_free(state);
        free(state);
    }
    pdf_obj_free(&encrypt_dict);
    // Else: a real (non-empty) user password is required, or this uses
    // an unsupported /Filter//V/R/CFM combination -- the encryption
    // state stays NULL, is_encrypted stays true; see
    // pdf_xref_is_encrypted's own doc comment in pdf_xref.h for how a
    // caller is meant to tell those apart from "not encrypted at all".
}

static void merge_trailer(PdfXref *x, const PdfObj *section_trailer) {
    if (!pdf_obj_is_dict(section_trailer)) return;
    for (size_t i = 0; i < section_trailer->dict_val.len; ++i) {
        const PdfDictEntry *kv = &section_trailer->dict_val.items[i];
        x->trailer.type = PDF_DICT;
        pdf_dict_emplace(&x->trailer, str_view(&kv->key), &kv->value);  // first-wins: no-op if key already present
    }
}

// Parses one xref section (classic table or stream) at `offset`,
// merging its entries into the table (existing object numbers are NOT
// overwritten -- the first section merged in, which pdf_xref_load always
// starts from the most recent, wins per spec) and its trailer keys into
// the trailer (same first-wins rule). Returns the section's /Prev offset
// via *out_prev (and *out_has_prev), and whether the section itself was
// parseable at all.
static bool load_classic_table(PdfXref *x, const unsigned char *data, size_t len, size_t pos, long long *out_prev,
                               bool *out_has_prev) {
    *out_has_prev = false;
    if (!match_keyword(data, len, pos, "xref")) return false;
    pos += 4;

    while (true) {
        pdf_skip_ws(data, len, &pos);
        if (match_keyword(data, len, pos, "trailer")) {
            pos += 7;
            break;
        }
        long long start = 0, count = 0;
        size_t save = pos;
        if (!read_uint(data, len, &pos, &start)) return pos != save;  // no subsections at all: malformed, else tolerate what we got
        pdf_skip_ws(data, len, &pos);
        if (!read_uint(data, len, &pos, &count)) break;
        for (long long i = 0; i < count; ++i) {
            pdf_skip_ws(data, len, &pos);
            long long offset = 0, gen = 0;
            if (!read_uint(data, len, &pos, &offset)) break;
            pdf_skip_ws(data, len, &pos);
            if (!read_uint(data, len, &pos, &gen)) break;
            pdf_skip_ws(data, len, &pos);
            if (pos >= len) break;
            unsigned char kind_char = data[pos];
            ++pos;
            // start + i as the signed add wraps, without the overflow.
            int obj_num = (int)(long long)((unsigned long long)start + (unsigned long long)i);
            PdfXrefEntry entry = {PDF_XREF_FREE, 0, 0, 0, 0};
            if (kind_char == 'n') {
                entry.kind = PDF_XREF_IN_USE;
                entry.offset = offset;
                entry.gen = (int)gen;
            }
            entries_emplace(x, obj_num, &entry);
        }
    }

    pdf_skip_ws(data, len, &pos);
    PdfObj trailer_dict = PDF_OBJ_INIT;
    if (!pdf_parse_object(data, len, &pos, &trailer_dict) || !pdf_obj_is_dict(&trailer_dict)) {
        pdf_obj_free(&trailer_dict);
        return true;  // tolerate a missing/malformed trailer dict
    }
    merge_trailer(x, &trailer_dict);
    const PdfObj *prev = pdf_obj_find(&trailer_dict, "Prev");
    if (prev) {
        *out_prev = pdf_obj_as_int(prev, 0);
        *out_has_prev = true;
    }
    pdf_obj_free(&trailer_dict);
    return true;
}

typedef struct IndexRange {
    long long first, count;
} IndexRange;

static bool load_xref_stream(PdfXref *x, const unsigned char *data, size_t len, size_t pos, long long *out_prev,
                             bool *out_has_prev) {
    *out_has_prev = false;
    PdfIndirectObject ind = PDF_INDIRECT_OBJECT_INIT;
    bool ok = false;
    Str decoded = STR_INIT;
    ARRAY(IndexRange) index_ranges = ARRAY_INIT;
    if (!pdf_parse_indirect_object(data, len, pos, &ind, NULL, NULL) || !pdf_obj_is_dict(&ind.value) ||
        !ind.has_stream)
        goto done;

    const PdfObj *w = pdf_obj_find(&ind.value, "W");
    if (!w || !pdf_obj_is_array(w) || w->array_val.len != 3) goto done;
    int widths[3] = {(int)pdf_obj_as_int(&w->array_val.items[0], 0), (int)pdf_obj_as_int(&w->array_val.items[1], 0),
                     (int)pdf_obj_as_int(&w->array_val.items[2], 0)};
    // The sum as the int adds wrap, without the overflow.
    int record_width = (int)((unsigned)widths[0] + (unsigned)widths[1] + (unsigned)widths[2]);
    if (record_width <= 0) goto done;

    if (!pdffilter_flate_decode(sv_make((const char *)data + ind.stream_offset, ind.stream_length),
                                pdf_obj_find(&ind.value, "DecodeParms"), &decoded))
        goto done;

    const PdfObj *index = pdf_obj_find(&ind.value, "Index");
    if (index) {
        for (size_t i = 0; i + 1 < index->array_val.len; i += 2) {
            IndexRange r = {pdf_obj_as_int(&index->array_val.items[i], 0),
                            pdf_obj_as_int(&index->array_val.items[i + 1], 0)};
            array_push(&index_ranges, r);
        }
    }
    if (index_ranges.len == 0) {
        long long size = 0;
        const PdfObj *sz = pdf_obj_find(&ind.value, "Size");
        if (sz) size = pdf_obj_as_int(sz, 0);
        IndexRange r = {0, size};
        array_push(&index_ranges, r);
    }

    const unsigned char *rec = (const unsigned char *)decoded.ptr;
    size_t rec_pos = 0;
    for (size_t ri = 0; ri < index_ranges.len; ++ri) {
        const IndexRange range = index_ranges.items[ri];
        for (long long i = 0; i < range.count; ++i) {
            if (rec_pos + (size_t)record_width > decoded.len) break;
            int obj_num = (int)(long long)((unsigned long long)range.first + (unsigned long long)i);
            long long type = widths[0] == 0 ? 1 : read_big_endian_field(rec + rec_pos, (size_t)widths[0]);
            long long f2 =
                widths[1] == 0 ? 0 : read_big_endian_field(rec + rec_pos + (size_t)widths[0], (size_t)widths[1]);
            long long f3 = widths[2] == 0 ? 0
                                          : read_big_endian_field(rec + rec_pos + (size_t)(widths[0] + widths[1]),
                                                                  (size_t)widths[2]);
            rec_pos += (size_t)record_width;

            PdfXrefEntry entry = {PDF_XREF_FREE, 0, 0, 0, 0};
            if (type == 0) {
                entry.kind = PDF_XREF_FREE;
            } else if (type == 1) {
                entry.kind = PDF_XREF_IN_USE;
                entry.offset = f2;
                entry.gen = (int)f3;
            } else if (type == 2) {
                entry.kind = PDF_XREF_COMPRESSED;
                entry.stream_num = f2;
                entry.index_in_stream = f3;
            } else {
                continue;  // unrecognized type: skip this record, tolerant of malformed content
            }
            entries_emplace(x, obj_num, &entry);
        }
    }

    merge_trailer(x, &ind.value);
    const PdfObj *prev = pdf_obj_find(&ind.value, "Prev");
    if (prev) {
        *out_prev = pdf_obj_as_int(prev, 0);
        *out_has_prev = true;
    }
    ok = true;
done:
    array_free(&index_ranges);
    str_free(&decoded);
    pdf_indirect_object_free(&ind);
    return ok;
}

static bool load_section(PdfXref *x, const unsigned char *data, size_t len, long long offset, long long *out_prev,
                         bool *out_has_prev) {
    if (offset < 0 || (size_t)offset >= len) return false;
    size_t pos = (size_t)offset;
    pdf_skip_ws(data, len, &pos);
    if (match_keyword(data, len, pos, "xref")) return load_classic_table(x, data, len, pos, out_prev, out_has_prev);
    return load_xref_stream(x, data, len, pos, out_prev, out_has_prev);
}

void pdf_xref_load(PdfXref *x, const unsigned char *data, size_t len) {
    size_t startxref_pos = 0;
    if (!find_last(data, len, "startxref", &startxref_pos)) {
        pdf_xref_recover_by_scanning(x, data, len);
        return;
    }
    size_t pos = startxref_pos + strlen("startxref");
    pdf_skip_ws(data, len, &pos);
    long long offset = 0;
    if (!read_uint(data, len, &pos, &offset)) {
        pdf_xref_recover_by_scanning(x, data, len);
        return;
    }

    ARRAY(long long) visited = ARRAY_INIT;
    bool first = true;
    while (true) {
        bool seen = false;
        for (size_t i = 0; i < visited.len; ++i)
            if (visited.items[i] == offset) seen = true;
        if (seen) break;  // cyclic /Prev: stop
        array_push(&visited, offset);
        long long prev = 0;
        bool has_prev = false;
        bool ok = load_section(x, data, len, offset, &prev, &has_prev);
        if (!ok) {
            if (first) {
                array_free(&visited);
                pdf_xref_recover_by_scanning(x, data, len);
                return;
            }
            break;  // a broken /Prev section past the first: tolerate, keep what's already merged
        }
        first = false;
        if (!has_prev) break;
        offset = prev;
    }
    array_free(&visited);

    if (intmap_len(&x->entries) == 0 && pdf_obj_find(&x->trailer, "Root") == NULL) {
        pdf_xref_recover_by_scanning(x, data, len);
        return;
    }
    setup_encryption(x, data, len);
}

void pdf_xref_recover_by_scanning(PdfXref *x, const unsigned char *data, size_t len) {
    intmap_clear(&x->entries);
    pdf_obj_free(&x->trailer);

    // Forward scan for "N G obj" (a later occurrence of the same object
    // number overwrites an earlier one -- last revision wins, matching
    // incremental-update semantics, the opposite merge direction from
    // the normal /Prev-chain-newest-first walk above since this scans
    // physical file order instead).
    size_t pos = 0;
    while (pos + 3 <= len) {
        if (!isdigit(data[pos]) || (pos > 0 && isdigit(data[pos - 1]))) {
            ++pos;
            continue;
        }
        size_t p = pos;
        long long num = 0;
        if (!read_uint(data, len, &p, &num)) {
            ++pos;
            continue;
        }
        size_t after_num = p;
        pdf_skip_ws(data, len, &p);
        if (p == after_num) {  // "obj" must be whitespace-separated from the object number
            ++pos;
            continue;
        }
        long long gen = 0;
        if (!read_uint(data, len, &p, &gen)) {
            ++pos;
            continue;
        }
        size_t after_gen = p;
        pdf_skip_ws(data, len, &p);
        if (p == after_gen || !match_keyword(data, len, p, "obj")) {
            ++pos;
            continue;
        }
        p += 3;
        PdfXrefEntry entry = {PDF_XREF_IN_USE, (long long)pos, (int)gen, 0, 0};
        *(PdfXrefEntry *)intmap_put(&x->entries, entry_key((int)num), NULL) = entry;  // forward overwrite: last one in the file wins
        pos = p;
    }

    size_t trailer_pos = 0;
    if (find_last(data, len, "trailer", &trailer_pos)) {
        size_t p = trailer_pos + strlen("trailer");
        pdf_skip_ws(data, len, &p);
        PdfObj trailer_dict = PDF_OBJ_INIT;
        if (pdf_parse_object(data, len, &p, &trailer_dict) && pdf_obj_is_dict(&trailer_dict))
            merge_trailer(x, &trailer_dict);
        pdf_obj_free(&trailer_dict);
    }

    int *nums = pdf_xref_sorted_nums(x);
    size_t n = intmap_len(&x->entries);
    if (pdf_obj_find(&x->trailer, "Root") == NULL) {
        for (size_t i = 0; i < n; ++i) {
            const PdfXrefEntry *e = pdf_xref_find(x, nums[i]);
            if (e->kind != PDF_XREF_IN_USE) continue;
            PdfIndirectObject ind = PDF_INDIRECT_OBJECT_INIT;
            bool is_catalog = pdf_parse_indirect_object(data, len, (size_t)e->offset, &ind, NULL, NULL) &&
                              pdf_obj_is_dict(&ind.value);
            if (is_catalog) {
                const PdfObj *type = pdf_obj_find(&ind.value, "Type");
                is_catalog = type && pdf_obj_text_is(type, "Catalog");
            }
            pdf_indirect_object_free(&ind);
            if (is_catalog) {
                x->trailer.type = PDF_DICT;
                PdfObj *root = pdf_dict_put(&x->trailer, SV_LIT("Root"));
                pdf_obj_free(root);
                root->type = PDF_REFERENCE;
                root->ref_val.num = nums[i];
                root->ref_val.gen = e->gen;
                break;
            }
        }
    }
    if (pdf_obj_find(&x->trailer, "Size") == NULL && n > 0) {
        int max_num = nums[n - 1];
        x->trailer.type = PDF_DICT;
        PdfObj *size = pdf_dict_put(&x->trailer, SV_LIT("Size"));
        pdf_obj_free(size);
        size->type = PDF_INT;
        // max_num + 1 as the int add wraps, without the overflow.
        size->int_val = (int)((unsigned)max_num + 1u);
    }
    free(nums);
    setup_encryption(x, data, len);
}

typedef struct ResolveCtx {
    const unsigned char *data;
    size_t len;
    const PdfXref *table;
    int depth;  // indirect /Length lookups already in progress below this one
} ResolveCtx;

static void resolve_object_at(const unsigned char *data, size_t len, const PdfXref *table, int num, int depth,
                              PdfObj *out);
static const PdfDecodedObjStm *decoded_objstm_at(const PdfXref *x, const unsigned char *data, size_t len,
                                                 int stream_num, int depth);

// PdfLengthResolver: an indirect /Length, resolved through the table.
static bool resolve_length(void *ctx, int num, int gen, long long *out_length) {
    (void)gen;
    const ResolveCtx *c = (const ResolveCtx *)ctx;
    if (c->depth >= MAX_LENGTH_DEPTH) return false;
    PdfObj length_obj = PDF_OBJ_INIT;
    resolve_object_at(c->data, c->len, c->table, num, c->depth + 1, &length_obj);
    bool ok = pdf_obj_is_number(&length_obj);
    if (ok) *out_length = pdf_obj_as_int(&length_obj, 0);
    pdf_obj_free(&length_obj);
    return ok;
}

static void resolve_object_at(const unsigned char *data, size_t len, const PdfXref *table, int num, int depth,
                              PdfObj *out) {
    pdf_obj_free(out);
    const PdfXrefEntry *entry = pdf_xref_find(table, num);
    if (!entry) return;

    if (entry->kind == PDF_XREF_IN_USE) {
        if (entry->offset < 0 || (size_t)entry->offset >= len) return;
        PdfIndirectObject ind = PDF_INDIRECT_OBJECT_INIT;
        ResolveCtx ctx = {data, len, table, depth};
        if (!pdf_parse_indirect_object(data, len, (size_t)entry->offset, &ind, resolve_length, &ctx)) {
            pdf_indirect_object_free(&ind);
            return;
        }
        // PDFIUM_REMOVAL_PLAN.md Phase 12: decrypt every String value
        // nested in the parsed object, using ITS OWN recorded (num, gen)
        // -- ind.num/ind.gen, as actually parsed from this object's own
        // "N G obj" header, rather than the caller-supplied `gen`
        // parameter (which this function already documents as not
        // authoritative -- see its own doc comment in pdf_xref.h). A
        // no-op when the document isn't encrypted (no encryption state)
        // or this is the /Encrypt dict's own object number.
        pdfcrypt_decrypt_object_strings(table->encryption, ind.num, ind.gen, &ind.value);
        pdf_obj_move(out, &ind.value);
        pdf_indirect_object_free(&ind);
        return;
    }

    if (entry->kind == PDF_XREF_COMPRESSED) {
        // The whole ObjStm is decoded and indexed once
        // (pdf_xref_decoded_objstm), then every object it contains is a
        // hash lookup + a single pdf_parse_object -- the pre-cache
        // version re-inflated and re-scanned the entire stream on every
        // one of these calls, which is what made opening a large
        // object-stream PDF (hundreds of page dicts sharing one ObjStm)
        // freeze for ~20s.
        const PdfDecodedObjStm *stm = decoded_objstm_at(table, data, len, (int)entry->stream_num, depth);
        if (!stm) return;  // cannot happen (see contract), but keep the resolve total
        const size_t *at = (const size_t *)intmap_get(&stm->offset, entry_key(num));
        if (!at) return;
        size_t value_pos = *at;
        if (value_pos >= stm->body.len) return;
        pdf_parse_object((const unsigned char *)stm->body.ptr, stm->body.len, &value_pos, out);
    }
}

void pdf_xref_resolve_object(const unsigned char *data, size_t len, const PdfXref *table, int num, int gen,
                             PdfObj *out) {
    (void)gen;
    resolve_object_at(data, len, table, num, 0, out);
}

const PdfDecodedObjStm *pdf_xref_decoded_objstm(const PdfXref *x, const unsigned char *data, size_t len,
                                                int stream_num) {
    return decoded_objstm_at(x, data, len, stream_num, 0);
}

static const PdfDecodedObjStm *decoded_objstm_at(const PdfXref *x, const unsigned char *data, size_t len,
                                                 int stream_num, int depth) {
    PdfObjStmCache *cache = x->objstm_cache;
    // Fast path: already decoded. Cached streams live for the table's
    // lifetime, so returning a pointer out from under the lock is safe
    // (entries are never erased).
    mutex_lock(&cache->mtx);
    PdfDecodedObjStm **hit = (PdfDecodedObjStm **)intmap_get(&cache->map, entry_key(stream_num));
    PdfDecodedObjStm *found = hit ? *hit : NULL;
    mutex_unlock(&cache->mtx);
    if (found) return found;

    // Decode OUTSIDE the lock: resolving the ObjStm's own /Length (a rare
    // but legal indirect reference) re-enters resolve_object_at, which
    // could reach this function again for a different stream -- holding
    // the lock across that would risk deadlock. The cost of two threads
    // occasionally decoding the same stream on a cold miss (one loses the
    // insert race below) is negligible next to that.
    PdfDecodedObjStm *decoded = (PdfDecodedObjStm *)xmalloc(sizeof *decoded);
    str_init(&decoded->body);
    intmap_init(&decoded->offset, sizeof(size_t));

    const PdfXrefEntry *stream_entry = pdf_xref_find(x, stream_num);
    if (stream_entry && stream_entry->kind == PDF_XREF_IN_USE) {
        PdfIndirectObject stream_ind = PDF_INDIRECT_OBJECT_INIT;
        ResolveCtx ctx = {data, len, x, depth};
        if (pdf_parse_indirect_object(data, len, (size_t)stream_entry->offset, &stream_ind, resolve_length, &ctx) &&
            stream_ind.has_stream && pdf_obj_is_dict(&stream_ind.value)) {
            const PdfObj *stream_obj = &stream_ind.value;
            // The ObjStm's own raw bytes are decrypted as a whole stream
            // (using ITS OWN object number/generation) before FlateDecode;
            // the individual objects extracted from the decompressed body
            // are never separately decrypted -- spec 7.5.7: object-stream
            // contents are already plaintext once the containing stream is
            // decrypted. Cross-reference streams (load_xref_stream) are the
            // one stream type never encrypted at all, per the same section.
            Str raw = pdfcrypt_decrypt_stream_bytes(
                x->encryption, stream_ind.num, stream_ind.gen,
                sv_make((const char *)data + stream_ind.stream_offset, stream_ind.stream_length));
            Str body = STR_INIT;
            if (pdffilter_flate_decode(str_view(&raw), pdf_obj_find(stream_obj, "DecodeParms"), &body)) {
                long long n = 0, first = 0;
                const PdfObj *n_obj = pdf_obj_find(stream_obj, "N");
                if (n_obj) n = pdf_obj_as_int(n_obj, 0);
                const PdfObj *first_obj = pdf_obj_find(stream_obj, "First");
                if (first_obj) first = pdf_obj_as_int(first_obj, 0);

                // Index every "obj_num obj_offset" pair in the header once,
                // storing each object's ABSOLUTE value position (/First +
                // offset) so a later lookup is O(1).
                const unsigned char *header = (const unsigned char *)body.ptr;
                size_t header_len = body.len;
                size_t hpos = 0;
                for (long long i = 0; i < n; ++i) {
                    pdf_skip_ws(header, header_len, &hpos);
                    long long obj_num = 0;
                    if (!read_uint(header, header_len, &hpos, &obj_num)) break;
                    pdf_skip_ws(header, header_len, &hpos);
                    long long obj_offset = 0;
                    if (!read_uint(header, header_len, &hpos, &obj_offset)) break;
                    // first + obj_offset as the signed add wraps, without the overflow.
                    long long value_pos = (long long)((unsigned long long)first + (unsigned long long)obj_offset);
                    if (value_pos >= 0 && (size_t)value_pos < body.len) {
                        // First occurrence wins if a stream lists a number
                        // twice (matches the old early-break-on-match scan).
                        bool added = false;
                        size_t *slot = (size_t *)intmap_put(&decoded->offset, entry_key((int)obj_num), &added);
                        if (added) *slot = (size_t)value_pos;
                    }
                }
                str_free(&decoded->body);
                decoded->body = body;
                str_init(&body);
            }
            str_free(&body);
            str_free(&raw);
        }
        pdf_indirect_object_free(&stream_ind);
    }

    mutex_lock(&cache->mtx);
    // Another thread may have decoded the same stream while we worked
    // unlocked; keep whichever landed first, they are equivalent.
    bool added = false;
    PdfDecodedObjStm **slot = (PdfDecodedObjStm **)intmap_put(&cache->map, entry_key(stream_num), &added);
    if (added) {
        *slot = decoded;
    } else {
        str_free(&decoded->body);
        intmap_free(&decoded->offset);
        free(decoded);
    }
    PdfDecodedObjStm *result = *slot;
    mutex_unlock(&cache->mtx);
    return result;
}

bool pdf_xref_resolve_stream(const unsigned char *data, size_t len, const PdfXref *table, int num, int gen,
                             PdfObj *out_dict, Str *out_raw_stream) {
    (void)gen;
    pdf_obj_free(out_dict);
    str_clear(out_raw_stream);
    const PdfXrefEntry *entry = pdf_xref_find(table, num);
    if (!entry || entry->kind != PDF_XREF_IN_USE) return false;
    if (entry->offset < 0 || (size_t)entry->offset >= len) return false;

    PdfIndirectObject ind = PDF_INDIRECT_OBJECT_INIT;
    ResolveCtx ctx = {data, len, table, 0};
    if (!pdf_parse_indirect_object(data, len, (size_t)entry->offset, &ind, resolve_length, &ctx)) {
        pdf_indirect_object_free(&ind);
        return false;
    }
    pdfcrypt_decrypt_object_strings(table->encryption, ind.num, ind.gen, &ind.value);
    pdf_obj_copy(out_dict, &ind.value);
    bool has_stream = ind.has_stream;
    if (has_stream) {
        Str raw = pdfcrypt_decrypt_stream_bytes(table->encryption, ind.num, ind.gen,
                                                sv_make((const char *)data + ind.stream_offset, ind.stream_length));
        str_free(out_raw_stream);
        *out_raw_stream = raw;
    }
    pdf_indirect_object_free(&ind);
    return has_stream;
}
