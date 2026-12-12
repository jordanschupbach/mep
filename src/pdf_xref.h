#ifndef MEP_PDF_XREF_H
#define MEP_PDF_XREF_H

// mep's own in-house PDF cross-reference table -- see
// PDFIUM_REMOVAL_PLAN.md Phase 3. Turns a PDF's "startxref" trailer
// pointer into a full object-number -> byte-offset (or -> containing
// ObjStm) map, by parsing classic xref tables, cross-reference streams
// (PDF 1.5+), or -- if neither is parseable -- a brute-force scan for
// "N G obj" patterns across the whole file. Xref-stream decoding depends
// on pdf_filters.h's pdffilter_flate_decode (confirmed necessary even for the most
// basic /Root lookup: Phase 1/3's own tectonic fixtures compress nearly
// every small object, /Root and /Info included, into one compressed
// object stream (ObjStm) -- there is no way to read a modern PDF 1.5+
// file's catalog without decompressing at least one stream first).

#include <stdbool.h>
#include <stddef.h>

#include "base/map.h"
#include "base/str.h"
#include "pdf_crypt.h"
#include "pdf_object.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum PdfXrefKind { PDF_XREF_FREE, PDF_XREF_IN_USE, PDF_XREF_COMPRESSED } PdfXrefKind;

typedef struct PdfXrefEntry {
    PdfXrefKind kind;
    long long offset;           // InUse: byte offset of "N G obj" in the file
    int gen;                    // InUse: generation number
    long long stream_num;       // Compressed: object number of the containing ObjStm
    long long index_in_stream;  // Compressed: this object's index within that ObjStm
} PdfXrefEntry;

// A single object stream (ObjStm), decompressed exactly once and kept for
// the document's lifetime -- see pdf_xref_decoded_objstm. `body` is the
// fully FlateDecoded stream content; `offset` maps every contained
// object's number (IntMap key: the int, sign-extended) to the absolute
// byte position (a size_t) of its value within `body` (i.e. the stream's
// /First plus that object's recorded relative offset), so a resolve is a
// single hash lookup + pdf_parse_object instead of re-inflating and
// re-scanning the whole stream. An ObjStm that failed to decode is still
// cached (empty `offset`) so a broken stream isn't retried once per
// referring object.
typedef struct PdfDecodedObjStm {
    Str body;
    IntMap offset;
} PdfDecodedObjStm;

// Holds every decoded ObjStm behind one mutex, so the render worker
// thread and the main thread -- which both call pdf_xref_resolve_object
// on the same shared table -- see one shared cache. Private to
// pdf_xref.c; reached through a pointer so a `const PdfXref *` can still
// fill it.
typedef struct PdfObjStmCache PdfObjStmCache;

// The document-wide cross-reference table + merged trailer dict. Start
// from pdf_xref_init, release with pdf_xref_free; not copyable.
typedef struct PdfXref {
    IntMap entries;  // object number (sign-extended) -> PdfXrefEntry
    PdfObj trailer;
    bool is_encrypted;
    PdfEncryptionState *encryption;  // see pdf_xref_encryption
    PdfObjStmCache *objstm_cache;
} PdfXref;

void pdf_xref_init(PdfXref *x);
void pdf_xref_free(PdfXref *x);

// Parses `data`/`len` starting from its "startxref" trailer offset,
// walking the /Prev chain (classic and stream sections may be mixed
// across an incrementally-updated file) with cycle protection so a
// malformed circular /Prev chain can't loop forever. Falls back to
// pdf_xref_recover_by_scanning if "startxref"/the section it points to
// can't be parsed at all. Always leaves *some* state (possibly empty)
// rather than signaling failure -- matches this codebase's tolerant
// convention; callers that care check pdf_xref_count() == 0 or whether
// the trailer's /Root resolves to anything.
void pdf_xref_load(PdfXref *x, const unsigned char *data, size_t len);

// Brute-force recovery: scans the whole buffer for "N G obj"
// patterns (a later file-position occurrence of the same object
// number wins, matching incremental-update "last revision is
// authoritative" semantics), and reconstructs a trailer -- from a
// `trailer` keyword's dict if one is found anywhere in the buffer,
// else by locating a recovered object whose value has
// `/Type /Catalog` and pointing /Root at it directly. Public (not
// just an internal pdf_xref_load fallback) so a caller can force
// recovery even when a xref section technically parses but looks wrong.
void pdf_xref_recover_by_scanning(PdfXref *x, const unsigned char *data, size_t len);

const PdfXrefEntry *pdf_xref_find(const PdfXref *x, int num);
size_t pdf_xref_count(const PdfXref *x);
/** @brief Every object number in the table, ascending (as signed ints); the caller frees it. */
int *pdf_xref_sorted_nums(const PdfXref *x);

// Returns the object stream with object number `stream_num`, decoded
// and indexed on first request and cached thereafter for the whole
// document lifetime. pdf_xref_resolve_object calls this for every
// Compressed entry, so without the cache a document that packs its page
// dicts into a shared ObjStm re-inflated that entire stream once per
// page -- O(pages x stream_size), the ~20s freeze that opening a large
// object-stream PDF used to cause. Never returns NULL (a stream that
// can't be decoded is cached as an empty PdfDecodedObjStm); thread-safe.
const PdfDecodedObjStm *pdf_xref_decoded_objstm(const PdfXref *x, const unsigned char *data, size_t len,
                                                int stream_num);

// Whether the trailer has an /Encrypt entry at all (regardless of
// whether an empty password actually authenticated against it) --
// PDFIUM_REMOVAL_PLAN.md Phase 12. Distinguishes "not encrypted" from
// "encrypted, but pdf_xref_encryption below is NULL because it needs a
// real password / uses an unsupported scheme" for a caller
// (pdf_document_load, pdf_doc.c) that needs to tell the two apart --
// e.g. to report a password-required error rather than just "this
// document has 0 pages" with no explanation.
bool pdf_xref_is_encrypted(const PdfXref *x);

// Non-NULL only once pdf_xref_is_encrypted is true AND an empty user
// password successfully authenticated against it (pdf_crypt.h's
// pdfcrypt_setup_standard_security_handler) -- pdf_xref_resolve_object/
// pdf_xref_resolve_stream below decrypt every string/stream through this
// automatically; a caller never needs to touch it directly except to
// detect "encrypted but this is NULL" (wrong/real password, or an
// unsupported encryption scheme -- both reported identically, matching
// PDFium's own FPDF_ERR_PASSWORD outcome for both cases).
const PdfEncryptionState *pdf_xref_encryption(const PdfXref *x);

// Resolves object (num, gen) to its parsed value using `table`,
// following through an ObjStm for Compressed entries, into `*out` (an
// initialized object, replaced). Leaves a Null (matching pdf_object.h's
// own tolerant-failure convention) if the entry is Free/absent or fails
// to parse in any way.
//
// `gen` is accepted for interface symmetry with PDF's own "N G R"
// addressing but not checked against the entry's recorded generation --
// multi-generation object reuse only matters for incrementally-updated
// files with a freed-and-reallocated object slot, which is out of this
// plan's scope (every real target-producer fixture uses generation 0
// throughout, confirmed in Phase 1).
//
// An indirect /Length is resolved through this same function; a chain
// of them nested deeper than 100 levels (in practice only a cycle -- a
// stream whose /Length names itself -- which would otherwise recurse
// until the stack overflows) is treated as unresolvable, falling back
// to the endstream scan.
void pdf_xref_resolve_object(const unsigned char *data, size_t len, const PdfXref *table, int num, int gen,
                             PdfObj *out);

// Like pdf_xref_resolve_object, but for a stream object (one with an
// actual `stream`/`endstream` body -- a page's /Contents, a Form/Image
// XObject, an embedded font file, ...) also returns its raw,
// NOT-YET-filter-decoded bytes (see pdf_filters.h for that step) in
// `*out_raw_stream` (replaced). `*out_dict` is always populated with
// the resolved value if it's a dict, even when this returns false
// (matching pdf_xref_resolve_object's own tolerant style, so a caller
// that just wants to check /Type or /Subtype first doesn't need two
// calls) -- it only returns true when a raw stream body actually
// exists. A Compressed (in-ObjStm) entry can never be a stream per spec
// (streams are always direct top-level indirect objects), so this always
// returns false for one.
bool pdf_xref_resolve_stream(const unsigned char *data, size_t len, const PdfXref *table, int num, int gen,
                             PdfObj *out_dict, Str *out_raw_stream);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// XrefTable owns a PdfXref (or, inside pdfdoc::PdfDocument, views one)
// and keeps C++ copies of its entries, trailer and encryption state,
// refreshed after every load.
#include <cstddef>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>

#include "base/cxx_shim.h"

namespace pdfxref {

enum class EntryKind { Free, InUse, Compressed };

struct Entry {
    EntryKind kind = EntryKind::Free;
    long long offset = 0;
    int gen = 0;
    long long stream_num = 0;
    long long index_in_stream = 0;
};

class XrefTable {
public:
    XrefTable() : c_(new PdfXref), owned_(true) { pdf_xref_init(c_); }
    // A view of a PdfXref owned elsewhere (pdfdoc::PdfDocument's); Sync() after it changes.
    explicit XrefTable(PdfXref *borrowed) : c_(borrowed), owned_(false) { Sync(); }
    ~XrefTable() { Release(); }
    XrefTable(const XrefTable &) = delete;
    XrefTable &operator=(const XrefTable &) = delete;
    XrefTable(XrefTable &&o) noexcept
        : c_(o.c_), owned_(o.owned_), entries_(std::move(o.entries_)), trailer_(std::move(o.trailer_)),
          encryption_(std::move(o.encryption_)) {
        o.c_ = nullptr;
        o.owned_ = false;
    }
    XrefTable &operator=(XrefTable &&o) noexcept {
        if (this != &o) {
            Release();
            c_ = o.c_;
            owned_ = o.owned_;
            entries_ = std::move(o.entries_);
            trailer_ = std::move(o.trailer_);
            encryption_ = std::move(o.encryption_);
            o.c_ = nullptr;
            o.owned_ = false;
        }
        return *this;
    }

    void Load(const unsigned char *data, size_t len) {
        pdf_xref_load(c_, data, len);
        Sync();
    }
    void RecoverByScanning(const unsigned char *data, size_t len) {
        pdf_xref_recover_by_scanning(c_, data, len);
        Sync();
    }

    const Entry *Find(int num) const {
        auto it = entries_.find(num);
        return it == entries_.end() ? nullptr : &it->second;
    }
    const pdfobj::Object &Trailer() const { return trailer_; }
    const std::map<int, Entry> &Entries() const { return entries_; }
    bool IsEncrypted() const { return c_ && pdf_xref_is_encrypted(c_); }
    const pdfcrypt::EncryptionState *Encryption() const { return encryption_.get(); }

    const PdfXref *c() const { return c_; }

    void Sync() {
        entries_.clear();
        encryption_.reset();
        trailer_ = pdfobj::Object();
        if (!c_) return;
        int *nums = pdf_xref_sorted_nums(c_);
        for (size_t i = 0, n = pdf_xref_count(c_); i < n; ++i) {
            const PdfXrefEntry *e = pdf_xref_find(c_, nums[i]);
            Entry out;
            out.kind = static_cast<EntryKind>(static_cast<int>(e->kind));
            out.offset = e->offset;
            out.gen = e->gen;
            out.stream_num = e->stream_num;
            out.index_in_stream = e->index_in_stream;
            entries_.emplace_hint(entries_.end(), nums[i], out);
        }
        std::free(nums);
        trailer_ = pdfobj::FromC(c_->trailer);
        if (const PdfEncryptionState *s = pdf_xref_encryption(c_))
            encryption_ = std::make_unique<pdfcrypt::EncryptionState>(pdfcrypt::FromC(*s));
    }

private:
    void Release() {
        if (owned_ && c_) {
            pdf_xref_free(c_);
            delete c_;
        }
        c_ = nullptr;
    }

    PdfXref *c_;
    bool owned_;
    std::map<int, Entry> entries_;
    pdfobj::Object trailer_;
    std::unique_ptr<pdfcrypt::EncryptionState> encryption_;
};

inline pdfobj::Object ResolveObject(const unsigned char *data, size_t len, const XrefTable &table, int num,
                                    int gen = 0) {
    PdfObj o = PDF_OBJ_INIT;
    pdf_xref_resolve_object(data, len, table.c(), num, gen, &o);
    pdfobj::Object out = pdfobj::FromC(o);
    pdf_obj_free(&o);
    return out;
}

inline bool ResolveStream(const unsigned char *data, size_t len, const XrefTable &table, int num, int gen,
                          pdfobj::Object *out_dict, std::string *out_raw_stream) {
    PdfObj o = PDF_OBJ_INIT;
    Str raw = STR_INIT;
    const bool ok = pdf_xref_resolve_stream(data, len, table.c(), num, gen, &o, &raw);
    *out_dict = pdfobj::FromC(o);
    *out_raw_stream = mepc::take_std(raw);
    pdf_obj_free(&o);
    return ok;
}

}  // namespace pdfxref
#endif

#endif  // MEP_PDF_XREF_H
