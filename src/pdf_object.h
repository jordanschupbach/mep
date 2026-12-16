#ifndef MEP_PDF_OBJECT_H
#define MEP_PDF_OBJECT_H

// mep's own in-house PDF object-model parser -- see PDFIUM_REMOVAL_PLAN.md
// Phase 2. Parses PDF's object syntax (ISO 32000-1 7.3: null/boolean/
// numeric/string/name/array/dictionary/stream/indirect-reference objects)
// directly out of a byte buffer at a given offset. Deliberately
// xref-independent: this module knows nothing about object offsets,
// cross-reference tables, or the page tree (PDFIUM_REMOVAL_PLAN.md's
// Phase 3) -- it only turns "bytes at position N" into a PdfObj or a
// PdfIndirectObject. Resolving an indirect /Length (a stream dict whose
// length is itself `5 0 R` rather than a literal integer) needs the xref
// machinery Phase 3 builds, so pdf_parse_indirect_object takes an
// optional PdfLengthResolver callback instead of assuming one exists yet
// -- with no resolver (or one that fails), it falls back to scanning
// forward for the next "endstream" keyword, matching pdf_doc.h's
// documented tolerance for malformed/nonconforming content rather than
// failing outright.
//
// Not a general-purpose PDF value type in the sense of preserving object
// identity/sharing -- arrays and dicts nest PdfObjs by value (not
// indirectly through the object graph; indirect references stay as
// PDF_REFERENCE objects, resolved later by whatever holds the
// document-wide object cache, Phase 3's PdfDocument). That keeps this
// module a pure, allocation-simple recursive-descent parser with no
// ownership subtleties: a PdfObj owns everything under it.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

typedef enum PdfObjType {
    PDF_NULL,
    PDF_BOOL,
    PDF_INT,
    PDF_REAL,
    PDF_STRING,     // decoded bytes (escapes/hex already resolved) -- may contain arbitrary bytes, not necessarily text
    PDF_NAME,       // decoded text, without the leading '/', #xx escapes already resolved
    PDF_ARRAY,
    PDF_DICT,
    PDF_REFERENCE,  // "N G R"
} PdfObjType;

// An indirect reference's target: object number + generation.
typedef struct PdfRef {
    int num;
    int gen;
} PdfRef;

typedef struct PdfObj PdfObj;
typedef struct PdfDictEntry PdfDictEntry;

typedef struct PdfObjArray {
    PdfObj *items;
    size_t len, cap;
} PdfObjArray;

// Entries sorted by key, bytewise (the order std::map kept), keys unique.
typedef struct PdfDict {
    PdfDictEntry *items;
    size_t len, cap;
} PdfDict;

// A PDF object value. Exactly one of the fields below is meaningful,
// selected by `type` -- see the accessors, which return a sane default
// (matching PdfDoc::RenderPage's own "tolerant of malformed content"
// contract elsewhere in this codebase) rather than asserting when called
// against the wrong type. A zeroed PdfObj (PDF_OBJ_INIT) is a Null that
// owns nothing; pdf_obj_free returns one to that state.
struct PdfObj {
    PdfObjType type;

    bool bool_val;
    long long int_val;
    double real_val;
    Str str_val;            // String and Name payload
    PdfObjArray array_val;
    PdfDict dict_val;       // keyed by Name text (no leading '/')
    PdfRef ref_val;
};

struct PdfDictEntry {
    Str key;
    PdfObj value;
};

#define PDF_OBJ_INIT {PDF_NULL, false, 0, 0.0, STR_INIT, {NULL, 0, 0}, {NULL, 0, 0}, {0, 0}}

#define pdf_obj_is_null(o) ((o)->type == PDF_NULL)
#define pdf_obj_is_number(o) ((o)->type == PDF_INT || (o)->type == PDF_REAL)
#define pdf_obj_is_dict(o) ((o)->type == PDF_DICT)
#define pdf_obj_is_array(o) ((o)->type == PDF_ARRAY)
#define pdf_obj_is_name(o) ((o)->type == PDF_NAME)
#define pdf_obj_is_string(o) ((o)->type == PDF_STRING)
#define pdf_obj_is_reference(o) ((o)->type == PDF_REFERENCE)

void pdf_obj_init(PdfObj *o);
/** @brief Frees everything `o` owns and leaves it a Null. */
void pdf_obj_free(PdfObj *o);
/** @brief Replaces `*dst` (an initialized object) with a deep copy of `*src`. */
void pdf_obj_copy(PdfObj *dst, const PdfObj *src);
/** @brief Replaces `*dst` with `*src`'s contents, leaving `*src` a Null. */
void pdf_obj_move(PdfObj *dst, PdfObj *src);

// Numeric value as a double regardless of whether this parsed as an
// Int or a Real token -- PDF itself doesn't distinguish "3" from
// "3.0" semantically (e.g. either can appear in a /MediaBox), so
// call sites almost never care which. Returns `def` for a non-number.
double pdf_obj_as_double(const PdfObj *o, double def);
// Truncating integer accessor (e.g. /Width, /BitsPerComponent) --
// returns `def` for a non-number.
long long pdf_obj_as_int(const PdfObj *o, long long def);
// Decoded name/string text, or `def` if this isn't a Name/String. The
// view borrows from `o` (or is `def`).
StrView pdf_obj_as_sv(const PdfObj *o, StrView def);
/** @brief Whether `o` is a Name or String whose text is exactly `text`. */
bool pdf_obj_text_is(const PdfObj *o, const char *text);

// Dict-only: looks up `key`, returning NULL if this isn't a Dict or the
// key is absent. Never resolves references -- callers that need "follow
// this if it's a reference" go through Phase 3's object resolver, which
// wraps this.
const PdfObj *pdf_obj_find(const PdfObj *o, const char *key);
const PdfObj *pdf_obj_find_sv(const PdfObj *o, StrView key);

// dict_val edits, whatever `type` says (as the std::map member allowed).
/** @brief The value slot for `key`, created Null if absent (std::map's operator[]). */
PdfObj *pdf_dict_put(PdfObj *o, StrView key);
/** @brief Inserts a copy of `value` under `key` unless the key is present (first wins); true if inserted. */
bool pdf_dict_emplace(PdfObj *o, StrView key, const PdfObj *value);
/** @brief Removes `key`; false if it was absent. */
bool pdf_dict_erase(PdfObj *o, StrView key);
/** @brief Appends `*value` to array_val, leaving `*value` a Null. */
void pdf_array_push(PdfObj *o, PdfObj *value);

// Skips PDF whitespace (NUL/tab/LF/FF/CR/space) and `%`-to-end-of-line
// comments starting at data[*pos], advancing *pos past all of it.
void pdf_skip_ws(const unsigned char *data, size_t len, size_t *pos);

// Parses one object value starting at data[*pos] (after skipping
// leading whitespace/comments itself), advancing *pos past it. Returns
// false (leaving *out a Null and *pos unadvanced past the whitespace)
// if *pos is at/past len or the bytes there don't start a recognizable
// object -- callers decide whether that's fatal or skippable, matching
// this codebase's general "skip bad content, don't abort the whole
// document" approach (see RenderPage's own doc comment in pdf_doc.h).
// `*out` must be initialized; its old value is freed.
bool pdf_parse_object(const unsigned char *data, size_t len, size_t *pos, PdfObj *out);

// A text string (spec 7.9.2.2) -- a title, an /Alt, an /ActualText -- as
// UTF-8, appended to `out`: UTF-16BE behind a U+FEFF byte-order mark
// (surrogate pairs too), UTF-8 behind its own mark (PDF 2.0), anything
// else PDFDocEncoding, read here as Latin-1 (the two agree on what real
// files hold: ASCII and accented Latin letters).
void pdf_text_string_to_utf8(StrView raw, Str *out);

// Resolves an indirect object's /Length to a byte count. Returns false
// if it can't (e.g. the reference target isn't parseable yet) --
// pdf_parse_indirect_object then falls back to an endstream scan.
typedef bool (*PdfLengthResolver)(void *ctx, int num, int gen, long long *out_length);

// One "N G obj ... endobj" body, including its raw (not yet
// filter-decoded -- that's Phase 4) stream bytes if it has one.
typedef struct PdfIndirectObject {
    int num;
    int gen;
    PdfObj value;  // the dict/array/number/etc. between "obj" and "endobj" (or "stream")
    bool has_stream;
    size_t stream_offset;  // byte offset into the original buffer where raw stream data starts
    size_t stream_length;  // raw byte length (before any /Filter is applied)
} PdfIndirectObject;

#define PDF_INDIRECT_OBJECT_INIT {0, 0, PDF_OBJ_INIT, false, 0, 0}

void pdf_indirect_object_free(PdfIndirectObject *ind);

// Parses the indirect object starting at data[pos] (which must point at
// the leading digit of "N G obj", not at whitespace before it -- callers
// typically get `pos` from an xref entry's byte offset, which already
// points there). Returns false if the header itself ("N G obj") isn't
// recognizable; a missing "endobj"/malformed stream length is tolerated
// (see PdfLengthResolver's own doc comment) rather than failing the
// whole object. `resolve_length` may be NULL. `*out` must be
// initialized; its old value is freed.
bool pdf_parse_indirect_object(const unsigned char *data, size_t len, size_t pos, PdfIndirectObject *out,
                               PdfLengthResolver resolve_length, void *ctx);

#endif  // MEP_PDF_OBJECT_H
