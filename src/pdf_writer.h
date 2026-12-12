#ifndef MEP_PDF_WRITER_H
#define MEP_PDF_WRITER_H

// mep's own in-house PDF *writer* -- the counterpart to pdf_object.h's
// parser. Two layers:
//
//   1. A value/object serializer (the inverse of pdf_parse_object):
//      turns a PdfObj back into conforming PDF syntax.
//   2. An incremental-update builder (PDF spec 7.5.6): given a loaded
//      document and a set of markup annotations to add, produces a NEW
//      complete file whose original bytes are untouched and which has a
//      fresh revision appended (new annotation objects + rewritten page
//      dicts + a classic cross-reference section whose /Prev chains back
//      to the file's existing xref). This is what lets the viewer save
//      user highlights/notes back into the PDF's /Annots without a
//      round-trip through a full rewrite.
//
// Scope note: the appended section is a CLASSIC `xref` table + trailer
// even when the base file uses cross-reference streams. mep's own reader
// merges mixed classic/stream /Prev chains (pdf_xref.c), and a classic
// trailer whose /Prev points at an xref stream is accepted by Adobe/
// Chrome/poppler -- far simpler than emitting an xref stream. Encrypted
// files are refused (pdf_crypt is decrypt-only for AES, and page dicts are
// decrypted on read so can't be re-emitted verbatim into a cipher file).

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include "base/defaults.h"
#include "base/str.h"
#include "pdf_annots.h"
#include "pdf_document.h"
#include "pdf_object.h"
#include "pdf_xref.h"

#ifdef __cplusplus
extern "C" {
#endif

// Every function below appends to `out`.

// -- Serializer -------------------------------------------------------

// Appends the textual encoding of a single value (no "N G obj"/"endobj"
// wrapper). The inverse of pdf_parse_object: Null->"null", numbers,
// names (with #xx escaping), strings (literal, escaped), arrays, dicts,
// and "N G R" references all round-trip.
void pdfwrite_serialize_value(const PdfObj *v, Str *out);

// Encodes one indirect object body: "num gen obj\n<value>\nendobj\n". If
// `stream_body` is non-NULL, emits a stream instead: `dict` is augmented
// with /Length (== the emitted body size) and, when `compress`, with
// /Filter /FlateDecode (the body is deflate_zlib-compressed).
void pdfwrite_serialize_indirect_object(int num, int gen, const PdfObj *dict, const StrView *stream_body, bool compress,
                                        Str *out);

// A PDF real, never in exponent notation (1e-5 is illegal PDF syntax):
// fixed 5 fractional digits, trailing zeros and a trailing '.' trimmed,
// and -0 normalised to 0.
void pdfwrite_format_real(double x, Str *out);

// Escapes a name's body (no leading '/'): every byte outside the "regular
// character" set (delimiters, whitespace, '#', or non-0x21..0x7E) becomes
// #xx.
void pdfwrite_encode_name(StrView name, Str *out);

// A PDF literal string body including the surrounding parentheses:
// backslash-escapes '(', ')', '\\', emits \r \n \t, and \ddd octal for
// other non-printables. Accepts arbitrary bytes.
void pdfwrite_encode_literal_string(StrView bytes, Str *out);

// A PDF date string, "D:YYYYMMDDHHmmSS+00'00'" (UTC), spec 7.9.4.
void pdfwrite_date_string(time_t t, Str *out);

// -- Incremental update ----------------------------------------------

// One annotation to remove from its page's /Annots array (by object
// number). The referenced object simply becomes unreferenced (spec-legal);
// deleting a highlight also removes its note, since a highlight carries its
// note in its own /Contents.
// (Also pdfwrite::AnnotDelete, used straight from C++.)
typedef struct PdfAnnotDelete {
    int page MEP_DEFAULT(0);     // 0-based page index the annotation is on
    int obj_num MEP_DEFAULT(0);  // the annotation's object number (PdfMarkupAnnot.src_obj)
} PdfAnnotDelete;

// Builds the full new file into *out (replaced) (original `data`/`len` verbatim + one appended
// incremental-update revision), returning true; or false with *out empty and *err (when non-NULL) set on
// refusal/failure (currently: encrypted documents). Three kinds of change:
//   - `adds`   : new annotations (from_file==false) -> fresh objects appended, refs added to their page /Annots.
//   - `edits`  : existing file annotations (from_file==true, src_obj>0) -> the rebuilt dict is re-emitted at the
//                SAME object number (its old /Annots ref still points there, now shadowed); no new ref added.
//   - `deletes`: object numbers removed from their page's /Annots array.
// Any page touched by an add/edit/delete has its dict rewritten. `table`/
// `document` must have been loaded from `data`/`len`. `now` timestamps
// annotations whose `modified` is empty and the new trailer /ID (pass a
// fixed value in tests for determinism).
bool pdfwrite_build_incremental_update(const unsigned char *data, size_t len, const PdfXref *table,
                                       const PdfDocument *document, const PdfMarkupAnnot *adds, size_t nadds,
                                       const PdfMarkupAnnot *edits, size_t nedits, const PdfAnnotDelete *deletes,
                                       size_t ndeletes, time_t now, Str *out, Str *err);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <ctime>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace pdfwrite {

using AnnotDelete = PdfAnnotDelete;

inline void SerializeValue(const pdfobj::Object &v, std::string *out) {
    pdfobj::CObj c(v);
    Str s = STR_INIT;
    pdfwrite_serialize_value(c.get(), &s);
    *out += mepc::view(s);
    str_free(&s);
}
inline std::string SerializeValue(const pdfobj::Object &v) {
    std::string out;
    SerializeValue(v, &out);
    return out;
}
inline std::string SerializeIndirectObject(int num, int gen, const pdfobj::Object &dict,
                                           const std::string *stream_body = nullptr, bool compress = false) {
    pdfobj::CObj c(dict);
    StrView body = stream_body ? mepc::sv(*stream_body) : sv_make(nullptr, 0);
    Str s = STR_INIT;
    pdfwrite_serialize_indirect_object(num, gen, c.get(), stream_body ? &body : nullptr, compress, &s);
    return mepc::take_std(s);
}
inline std::string FormatReal(double x) {
    Str s = STR_INIT;
    pdfwrite_format_real(x, &s);
    return mepc::take_std(s);
}
inline std::string EncodeName(const std::string &name) {
    Str s = STR_INIT;
    pdfwrite_encode_name(mepc::sv(name), &s);
    return mepc::take_std(s);
}
inline std::string EncodeLiteralString(const std::string &bytes) {
    Str s = STR_INIT;
    pdfwrite_encode_literal_string(mepc::sv(bytes), &s);
    return mepc::take_std(s);
}
inline std::string PdfDateString(std::time_t t) {
    Str s = STR_INIT;
    pdfwrite_date_string(t, &s);
    return mepc::take_std(s);
}

inline std::string BuildIncrementalUpdate(const unsigned char *data, size_t len, const pdfxref::XrefTable &table,
                                          const pdfdoc::PdfDocument &document,
                                          const std::vector<pdfannots::PdfAnnot> &adds,
                                          const std::vector<pdfannots::PdfAnnot> &edits,
                                          const std::vector<AnnotDelete> &deletes, std::time_t now, std::string *err) {
    pdfannots::CAnnotList a(adds), e(edits);
    Str out = STR_INIT, er = STR_INIT;
    const bool ok = pdfwrite_build_incremental_update(data, len, table.c(), document.c(), a.items(), a.len(), e.items(),
                                                      e.len(), deletes.data(), deletes.size(), now, &out,
                                                      err ? &er : nullptr);
    if (!ok && err) *err = mepc::to_std(er);
    str_free(&er);
    return mepc::take_std(out);
}

}  // namespace pdfwrite
#endif

#endif  // MEP_PDF_WRITER_H
