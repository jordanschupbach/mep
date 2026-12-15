#ifndef MEP_OFFICE_DOC_H
#define MEP_OFFICE_DOC_H

#include <stdbool.h>
#include <stddef.h>

#include "base/defaults.h"
#include "base/str.h"
#include "zip_archive.h"

// Deliberately raylib-free (same reasoning as image_doc.h/pdf_doc.h): the
// document model, parsing, and span-editing logic are pure CPU-side data
// structures, usable/testable without a GL context. main.cpp is the only
// place that turns a paragraph's spans into rendered/word-wrapped text.
//
// A hand-rolled, intentionally partial rich-text model for .docx/.odt --
// not a general-purpose office-document library. Tables round-trip as
// plain-text cells (no per-cell formatting/merged cells/nested tables);
// images render inline and insert, but don't yet round-trip through save
// (DocImage isn't written back to word/media//Pictures -- see
// SaveDocxToMemory/SaveOdtToMemory). No headers/footers, footnotes/
// comments, track changes, real numbered lists (bullet-or-not only), or
// full OOXML/ODF style-cascade inheritance. Legacy binary .doc is out of
// scope entirely. See WYSIWYG_TOOLBAR_PLAN.md and NVIM_PARITY_PLAN.md's
// Office pane phase for the full exclusion list and rationale.

// Logical font family a run draws with -- Sans is the pre-existing (and
// still default) Liberation Sans; Serif/Mono are Liberation Serif/Mono,
// same OFL-licensed family, embedded the same way (office_font_data_serif.h/
// office_font_data_mono.h). All three are real, distinct glyph atlases, not
// just a stored label -- a font-family *picker* genuinely changes what's
// drawn, unlike a v1 that would only round-trip the name.
//
// The model is C, and every struct is one type for both languages
// (C_MIGRATION_PLAN.md, pattern 2): only a field's type is spelled
// differently. C sees Str / StrList / {items,len,cap} lists / C enums; C++
// sees mep_cxx::StrField / StrListField / ListField and the old enum
// classes, so `doc.paragraphs[i].text` reads as it did. The containers get
// C++ special members over their C init/copy/free, and DocParagraph,
// DocTable, DocImage and OfficeDoc are aliases of OfficePara, OfficeTable,
// OfficeImage and OfficeDocument.

#ifdef __cplusplus
// The enum-class-typed field stays OfficeFontFamily for C++ (same int
// representation and values as the C enum C code sees; checked below).
enum class OfficeFontFamily : int { Sans, Serif, Mono };
enum class OfficeParaAlign : int { Left, Center, Right, Justify };
enum class OfficeParaListKind : int { None, Bullet, Numbered };
#include "base/cxx_fields.h"
#define MEP_OFFICE_ENUM_FIELD(cxx, c) cxx
#define MEP_OFFICE_FIELD(cxx, c) cxx
// C++ special members over the C init/copy/free of a value type.
#define MEP_OFFICE_VALUE_MEMBERS(T) \
    T();                            \
    T(const T &o);                  \
    T(T &&o) noexcept;              \
    T &operator=(const T &o);       \
    T &operator=(T &&o) noexcept;   \
    ~T();
#else
#define MEP_OFFICE_ENUM_FIELD(cxx, c) c
#define MEP_OFFICE_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum DocFontFamily { DOC_FONT_SANS, DOC_FONT_SERIF, DOC_FONT_MONO } DocFontFamily;

typedef struct DocFormat {
    bool bold MEP_DEFAULT(false), italic MEP_DEFAULT(false), underline MEP_DEFAULT(false), strike MEP_DEFAULT(false);
    bool superscript MEP_DEFAULT(false), subscript MEP_DEFAULT(false);  // mutually exclusive in practice; toggling one clears the other
    // Inline math (Editor::InsertOfficeMath): the run's own text is literal
    // LaTeX-subset source (mep's existing math engine, LayoutMathExpression/
    // DrawMathLayout -- the same one org-mode/HTML <math> spans use), drawn
    // as a typeset expression instead of literal glyphs. Round-trips as
    // plain formatted text in DOCX/ODT (no OMML/MathML v1) -- opening the
    // saved file elsewhere shows the raw LaTeX source, a documented loss.
    bool math MEP_DEFAULT(false);
    MEP_OFFICE_ENUM_FIELD(OfficeFontFamily, DocFontFamily) font_family MEP_DEFAULT(OfficeFontFamily::Sans);
    // 0 = inherit the paragraph's own default size (body text size, or a
    // heading's larger size) -- matches font_scale's own "0 means unset"
    // convention elsewhere in this codebase (html_doc.h's ComputedStyle).
    float font_size_pt MEP_DEFAULT(0.0f);
    bool has_color MEP_DEFAULT(false);
    unsigned char color_r MEP_DEFAULT(0), color_g MEP_DEFAULT(0), color_b MEP_DEFAULT(0);
    bool has_highlight MEP_DEFAULT(false);
    unsigned char highlight_r MEP_DEFAULT(255), highlight_g MEP_DEFAULT(255), highlight_b MEP_DEFAULT(0);
} DocFormat;

/** @brief A default DocFormat (everything off, highlight yellow). */
void doc_format_init(DocFormat *f);
/**
 * @brief Compares every formatting field for equality.
 * @return True if all bold/italic/font/color/highlight fields (etc.) match exactly.
 */
bool doc_format_eq(const DocFormat *a, const DocFormat *b);

// The boolean DocFormat fields office_toggle_format can flip.
typedef enum DocFormatFlag {
    DOC_FLAG_BOLD,
    DOC_FLAG_ITALIC,
    DOC_FLAG_UNDERLINE,
    DOC_FLAG_STRIKE,
    DOC_FLAG_SUPERSCRIPT,
    DOC_FLAG_SUBSCRIPT,
    DOC_FLAG_MATH,
    DOC_FLAG_HAS_COLOR,
    DOC_FLAG_HAS_HIGHLIGHT,
} DocFormatFlag;
/** @brief The field `flag` names in `f`. */
bool *doc_format_flag(DocFormat *f, DocFormatFlag flag);

// Half-open [start,end) character range into DocParagraph::text. Spans in
// a paragraph's list are always kept non-overlapping and sorted by start
// -- every span-editing function below both assumes and preserves this.
typedef struct DocSpan {
    int start MEP_DEFAULT(0), end MEP_DEFAULT(0);
    DocFormat fmt;
} DocSpan;

typedef struct DocSpanList {
    DocSpan *items;
    size_t len, cap;
} DocSpanList;

typedef enum DocAlign { DOC_ALIGN_LEFT, DOC_ALIGN_CENTER, DOC_ALIGN_RIGHT, DOC_ALIGN_JUSTIFY } DocAlign;
typedef enum DocListKind { DOC_LIST_NONE, DOC_LIST_BULLET, DOC_LIST_NUMBERED } DocListKind;

typedef struct OfficePara {
    // Flat UTF-8 text, like Buffer::lines[i]. An embedded '\t' represents
    // a preserved <w:tab/>/<text:tab/>; an embedded '\n' represents a
    // preserved soft line break (<w:br/>/<text:line-break/>) -- distinct
    // from the paragraph boundary itself, which is what splits paragraphs
    // in the first place. Neither is authorable via a v1 keybinding, only
    // preserved on round-trip if the source document already had one.
    MEP_OFFICE_FIELD(mep_cxx::StrField, Str) text;
    MEP_OFFICE_FIELD(mep_cxx::ListField<DocSpan>, DocSpanList) spans;
    MEP_OFFICE_ENUM_FIELD(OfficeParaAlign, DocAlign) align;
    int heading_level;  // 0 = body text, 1-6 = heading
    // v1: one flat list level, bullet-or-numbered-or-neither -- no real
    // multi-level list-style definitions (matches this file's own
    // documented scope exclusion). Numbered's displayed number is always
    // "position within the current run of consecutive Numbered paragraphs"
    // (computed at render/save time, not stored), so inserting/deleting a
    // list item never leaves stale numbers behind.
    MEP_OFFICE_ENUM_FIELD(OfficeParaListKind, DocListKind) list_kind;
    // Anchors a table/image (OfficeDocument::tables/images, below) to render
    // immediately after this paragraph -- -1 means none. A paragraph with
    // an anchor may still hold its own text (usually empty, e.g. right
    // after inserting a table at the cursor) so the anchor never has to be
    // its own zero-width paragraph type; paragraph-level cursor motion
    // treats an anchored table/image as a single step, never entering it
    // via the normal per-character column motions.
    int table_ref;
    int image_ref;
#ifdef __cplusplus
    using Align = OfficeParaAlign;
    using ListKind = OfficeParaListKind;
    MEP_OFFICE_VALUE_MEMBERS(OfficePara)
#endif
} OfficePara;

typedef struct OfficeParaList {
    OfficePara *items;
    size_t len, cap;
} OfficeParaList;

/** @brief An empty body paragraph with no anchors (table_ref/image_ref -1). */
void office_para_init(OfficePara *p);
void office_para_free(OfficePara *p);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void office_para_copy(OfficePara *dst, const OfficePara *src);

// A table's cells hold plain text only -- no per-cell rich formatting/
// nested tables/merged cells in v1 (this file's own documented scope
// exclusion). `cells` is always exactly rows*cols, row-major.
typedef struct OfficeTable {
    int rows, cols;
    MEP_OFFICE_FIELD(mep_cxx::StrListField, StrList) cells;
#ifdef __cplusplus
    MEP_OFFICE_VALUE_MEMBERS(OfficeTable)
    mep_cxx::StrField &Cell(int r, int c) { return cells[static_cast<size_t>(r) * static_cast<size_t>(cols) + static_cast<size_t>(c)]; }
    const mep_cxx::StrField &Cell(int r, int c) const {
        return cells[static_cast<size_t>(r) * static_cast<size_t>(cols) + static_cast<size_t>(c)];
    }
#endif
} OfficeTable;

typedef struct OfficeTableList {
    OfficeTable *items;
    size_t len, cap;
} OfficeTableList;

/** @brief The text of cell (r, c), computed from the row-major offset. */
Str *office_table_cell(const OfficeTable *t, int r, int c);
/** @brief An empty 0x0 table. */
void office_table_init(OfficeTable *t);
void office_table_free(OfficeTable *t);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void office_table_copy(OfficeTable *dst, const OfficeTable *src);

// An embedded image: `bytes` is the original encoded (PNG/JPEG/...) file
// content, decoded on demand into a texture by the renderer (main.cpp),
// not eagerly here (this file is deliberately raylib-free, same reasoning
// as image_doc.h/pdf_doc.h). `natural_w`/`natural_h` are the decoded pixel
// dimensions, cached at insert/load time so layout doesn't need to decode
// just to know the aspect ratio. No resize handles/cropping in v1 -- always
// drawn at its natural size, capped to the pane's content width.
typedef struct OfficeImage {
    MEP_OFFICE_FIELD(mep_cxx::StrField, Str) bytes;
    int natural_w, natural_h;
#ifdef __cplusplus
    MEP_OFFICE_VALUE_MEMBERS(OfficeImage)
#endif
} OfficeImage;

typedef struct OfficeImageList {
    OfficeImage *items;
    size_t len, cap;
} OfficeImageList;

typedef struct OfficeDocument {
    MEP_OFFICE_FIELD(mep_cxx::ListField<OfficePara>, OfficeParaList) paragraphs;
    MEP_OFFICE_FIELD(mep_cxx::ListField<OfficeTable>, OfficeTableList) tables;
    MEP_OFFICE_FIELD(mep_cxx::ListField<OfficeImage>, OfficeImageList) images;
    MEP_OFFICE_FIELD(mep_cxx::StrField, Str) source_format;  // "docx" or "odt", drives which office_save_* to use
#ifdef __cplusplus
    MEP_OFFICE_VALUE_MEMBERS(OfficeDocument)
#endif
} OfficeDocument;

void office_image_init(OfficeImage *img);
void office_image_free(OfficeImage *img);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void office_image_copy(OfficeImage *dst, const OfficeImage *src);

void office_doc_init(OfficeDocument *doc);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void office_doc_copy(OfficeDocument *dst, const OfficeDocument *src);
void office_doc_free(OfficeDocument *doc);
/** @brief Empties `doc` (paragraphs, tables, images, source_format). */
void office_doc_clear(OfficeDocument *doc);

// ============================================================================
// Span-editing primitives -- pure functions over one OfficePara, no I/O.
// Shared by Editor::HandleOffice{Normal,Insert,Visual}Input and by the
// parsers (which build spans directly rather than going through these).
// ============================================================================

// Deletes [a,b) from `p->text` and adjusts `p->spans` via the shared clamp
// rule: f(x) = x if x<=a; a if a<x<b; x-(b-a) if x>=b, applied to both
// span endpoints (s'=f(s), e'=f(e)); a span is dropped if s'==e' (unless
// it was already empty). This clamp is also reused by
// office_toggle_format to clip existing spans before inserting a new one
// for the toggled range -- it *is* the shared "cut a range out of a span
// list" primitive, not delete-specific.
/**
 * @brief Deletes the character range [a,b) from a paragraph's text and clamps its spans accordingly.
 * @param p The paragraph to modify in place.
 * @param a Start offset of the range to delete (clamped to the text).
 * @param b End offset of the range to delete (clamped to the text).
 */
void office_apply_delete(OfficePara *p, int a, int b);

// Inserts `inserted` at `col`. A span ending at/before col is unchanged;
// a span starting exactly at col is NOT extended (new text doesn't
// retroactively join a span it's merely adjacent to at its start); a span
// strictly containing col (s<col<e) IS extended by len(inserted) -- "typing
// inside a bold word stays bold"; a span ending exactly at col is NOT
// extended either (no "sticky" insert format -- typing right after a bold
// word isn't bold; Visual-select-then-toggle is the only v1 way to apply
// formatting, deliberately, see the plan doc); spans starting at/after col
// shift by +len(inserted).
/**
 * @brief Inserts text at a column, shifting/extending spans per the documented adjacency rules.
 * @param p The paragraph to modify in place.
 * @param col Offset at which to insert (clamped to the text).
 * @param inserted The text to insert.
 */
void office_apply_insert(OfficePara *p, int col, StrView inserted);

// Splits `p` at `col` into `second` (initialised here); `p` is truncated
// in place to become the first half. A span straddling the cut (s<col<e)
// is itself split into two spans (one per resulting paragraph), both
// keeping the original format -- the common real-world case of pressing
// Enter mid-bold-run. Both halves inherit p's original
// align/heading_level/bullet (a deliberate v1 simplification vs. Word's
// actual "Enter after a Heading demotes the next paragraph" behavior).
/**
 * @brief Splits a paragraph at a column into two, truncating `p` in place and filling the new second half.
 * @param p The paragraph to split; truncated in place to become the first half.
 * @param col Offset at which to split (clamped to the text).
 * @param second Receives the newly created second-half paragraph.
 */
void office_split_para(OfficePara *p, int col, OfficePara *second);

// Merges `next` onto the end of `p` in place; `next`'s spans shift by
// len(p->text) before appending (the result stays sorted because each
// paragraph's own span list was already sorted -- an invariant every
// function here assumes and preserves). `p` keeps its own paragraph
// properties (matches Word's own merge behavior).
/**
 * @brief Appends `next` onto the end of `p` in place, shifting `next`'s spans by `p`'s original length.
 * @param p The paragraph to merge into; keeps its own paragraph properties.
 * @param next The paragraph whose text/spans are appended.
 */
void office_merge_paras(OfficePara *p, const OfficePara *next);

// Toggles one boolean field of DocFormat (selected by DocFormatFlag, so
// one function serves bold/italic/underline/strike alike) over [a,b):
// if the whole range is already uniformly on, turns it off; otherwise
// turns it on (matches Word's own convention for a mixed-format
// selection). Clips every overlapping span via office_apply_delete's
// same clamp rule, inserts a fresh span for [a,b) with the toggled
// format, then coalesces adjacent same-format spans -- not optional, since
// repeated toggling is the main way an editing session's span list would
// otherwise grow unboundedly.
/**
 * @brief Toggles one boolean DocFormat field on/off over a character range, turning it on unless already uniformly on.
 * @param p The paragraph to modify in place.
 * @param a Start offset of the range (clamped to the text).
 * @param b End offset of the range (clamped to the text).
 * @param field Which boolean field to toggle (e.g. DOC_FLAG_BOLD).
 */
void office_toggle_format(OfficePara *p, int a, int b, DocFormatFlag field);

// Merges adjacent/overlapping spans that have identical DocFormat into
// one. Exposed separately from office_toggle_format since parsers may
// also want to normalize a freshly-built span list.
/**
 * @brief Merges adjacent/overlapping spans with identical DocFormat into single spans, in place.
 * @param spans The span list to sort and coalesce in place.
 */
void office_coalesce_spans(DocSpanList *spans);

// The DocFormat in effect at a single character offset (the span
// containing it, or a default DocFormat if none) -- used both by the
// renderer (per-run styling) and by office_toggle_format (determining
// on/off state).
/**
 * @brief Looks up the format in effect at a single character offset.
 * @param spans The paragraph's spans.
 * @param n How many spans there are.
 * @param col The character offset to look up.
 * @param out Receives the DocFormat of the span containing `col`, or a default DocFormat if none.
 */
void office_format_at(const DocSpan *spans, size_t n, int col, DocFormat *out);

// Sets one non-boolean DocFormat field to an explicit value over [a,b) --
// the font-family/size/color/highlight counterpart of office_toggle_format
// (which only makes sense for a bool: "on"/"off" has no equivalent for
// "what size"). Unlike toggling, there's no "already uniform" state to
// detect first -- the caller (a toolbar dropdown/color-swatch click)
// already knows the exact value to apply, so this always sets it.
// `apply` receives a mutable DocFormat* to set the one field it closes
// over (through `ctx`), mirroring office_toggle_format's flag dispatch but
// generalized to a callback since a non-bool field can't be toggled
// through a single shared code path the same way.
/**
 * @brief Sets one non-boolean DocFormat field to an explicit value over a character range.
 * @param p The paragraph to modify in place.
 * @param a Start offset of the range (clamped to the text).
 * @param b End offset of the range (clamped to the text).
 * @param apply Callback that mutates a DocFormat to set the one field it closes over.
 * @param ctx Passed through to `apply`.
 */
void office_set_format_over_range(OfficePara *p, int a, int b, void (*apply)(DocFormat *fmt, void *ctx), void *ctx);

// Sets every paragraph in [first,last] (inclusive paragraph indices) to
// `align`/`kind` -- the paragraph-level counterpart of the span-level
// setters above (alignment and list membership are whole-paragraph
// properties, not character-range ones, so there's no span math here at
// all, just a direct field assignment per paragraph). No-ops on an empty
// list.
/**
 * @brief The inclusive index range [*lo, *hi] the setters below touch for `first`/`last` over `n` paragraphs.
 * @param n How many paragraphs there are.
 * @param first Index of the first paragraph (clamped, swapped with `last` if greater).
 * @param last Index of the last paragraph (clamped, swapped with `first` if smaller).
 * @param lo Receives the first index to set.
 * @param hi Receives the last index to set (below *lo when there is nothing to set: `n` is 0).
 */
void office_para_range(size_t n, int first, int last, int *lo, int *hi);
/** @brief Sets the alignment of every paragraph in an inclusive index range (office_para_range's clamp). */
void office_set_alignment(OfficeParaList *paragraphs, int first, int last, DocAlign align);
/** @brief Sets the list-kind (bullet/numbered/none) of every paragraph in an inclusive index range. */
void office_set_list_kind(OfficeParaList *paragraphs, int first, int last, DocListKind kind);

// ============================================================================
// File I/O
// ============================================================================

/** @brief Checks whether a path's lowercased extension is "docx". */
bool office_is_docx_path(StrView path);
/** @brief Checks whether a path's lowercased extension is "odt". */
bool office_is_odt_path(StrView path);
/** @brief Checks whether a path's lowercased extension is "rtf". */
bool office_is_rtf_path(StrView path);

// Sniffs `bytes` (an OfficeImage's raw encoded content) by magic-number
// prefix to get a lowercase extension ("png"/"jpeg"/"gif"/"bmp") --
// image_data_load already validated the bytes decode as one of these at
// insert/load time, so this never needs to fail; unrecognized content
// falls back to "png" (a mismatched extension is cosmetic -- word/media/
// part names don't have to match their actual encoding -- not a
// correctness issue). Shared by office_save_docx's word/media/ part naming
// and office_save_odt's Pictures/ part naming, and their respective
// Content-Types/manifest MIME-type declarations.
/**
 * @brief Sniffs raw image bytes by magic-number prefix to determine a lowercase file extension.
 * @param bytes The raw encoded image content.
 * @return "png", "jpeg", "gif", or "bmp" if recognized; "png" as the fallback otherwise (static strings).
 */
const char *office_sniff_image_ext(StrView bytes);

// Maps an office_sniff_image_ext result ("png"/"jpeg"/"gif"/"bmp"/anything
// else) to its MIME type, for Content-Types/manifest declarations.
/**
 * @brief Maps a office_sniff_image_ext-style extension to its MIME type.
 * @param ext The lowercase extension ("png"/"jpeg"/"gif"/"bmp"/other).
 * @return The corresponding image MIME type (a static string), defaulting to "image/png" for unrecognized extensions.
 */
const char *office_mime_for_image_ext(StrView ext);

// Reads a named entry out of an in-memory ZIP archive (both .docx and
// .odt are ZIP containers of XML parts). Returns false (out left as it
// was) if the archive can't be opened or the entry isn't present. Shared
// between office_doc.c's DOCX parser and office_odt.c's ODT parser (and
// the spreadsheet loaders).
/**
 * @brief Reads a named entry out of an in-memory ZIP archive.
 * @param zip_bytes Pointer to the archive's raw bytes.
 * @param zip_len Length of `zip_bytes` in bytes.
 * @param entry_name Name of the ZIP entry to extract.
 * @param out Receives the entry's decompressed bytes on success (replacing what it held).
 * @return True if the archive opened and the entry was found and extracted; false otherwise (`out` untouched).
 */
bool office_read_zip_entry(const unsigned char *zip_bytes, size_t zip_len, const char *entry_name, Str *out);

// Rebuilds a ZIP archive from `orig_bytes`, replacing exactly one entry
// (`entry_name`) with `new_content`: every entry (including the
// untouched ones) is decompressed via zip_list_all and rebuilt fresh via
// zip_build_archive, in the original central-directory order -- unlike
// the miniz-based version this replaced, which raw-copied each unchanged
// entry's already-compressed bytes rather than decompressing and
// recompressing them (see MINIZ_REMOVAL_PLAN.md's Non-goals: matching
// the exact original compressed bytes was never a requirement, only
// that the decompressed *content* round-trips correctly, which this
// does). This is still what makes it safe for ODT: ODF requires its
// `mimetype` entry be first and stored uncompressed, and since original
// entry order is preserved and that entry is never the one being
// replaced, zip_build_archive's own `store` flag (carried through from
// zip_list_all's method-0 detection) keeps both properties intact.
// Shared by office_doc.c's DOCX save-back and office_odt.c's ODT
// save-back.
/**
 * @brief Rebuilds a ZIP archive from `orig_bytes`, replacing exactly one entry and copying every other entry through unchanged.
 * @param orig_bytes Pointer to the original archive's raw bytes.
 * @param orig_len Length of `orig_bytes` in bytes.
 * @param entry_name Name of the entry to replace (added if not already present).
 * @param new_content The replacement content for `entry_name`.
 * @param out Receives the rebuilt archive's bytes on success (replacing what it held).
 * @param error Receives a message on failure.
 * @return True on success; false if the original can't be read as a ZIP (`error` set).
 */
bool office_write_zip_replacing_entry(const unsigned char *orig_bytes, size_t orig_len, const char *entry_name,
                                      StrView new_content, Str *out, Str *error);

// Same as office_write_zip_replacing_entry but replaces every entry of
// `entries` (name -> data; `store` is ignored) in one pass over the
// original archive, rather than requiring one full reader/writer
// round-trip per entry -- needed by XLSX save-back (sheet_xlsx.c), which
// may rewrite several xl/worksheets/sheetN.xml parts (one per sheet) in a
// single save. Any name in `entries` not found in the original archive is
// appended at the end (matching office_write_zip_replacing_entry's own
// fallback), though v1's no-add/remove-sheets scope means that path is
// never actually exercised for sheets.
/**
 * @brief Rebuilds a ZIP archive from `orig_bytes`, replacing every (name, data) pair in `entries` in one pass.
 * @param orig_bytes Pointer to the original archive's raw bytes.
 * @param orig_len Length of `orig_bytes` in bytes.
 * @param entries Name/data pairs to replace (or append, if not found in the original).
 * @param n How many entries there are.
 * @param out Receives the rebuilt archive's bytes on success (replacing what it held).
 * @param error Receives a message on failure.
 * @return True on success; false if the original can't be read as a ZIP (`error` set).
 */
bool office_write_zip_replacing_entries(const unsigned char *orig_bytes, size_t orig_len, const ZipEntry *entries,
                                        size_t n, Str *out, Str *error);

// Parses a .docx from memory into `out`. Tolerant of malformed/
// unsupported content the same way PdfDoc is -- individual bad
// paragraphs/runs are skipped rather than failing the whole load. Returns
// false (with `error` set, `out` untouched) only if the file isn't a
// readable ZIP or has no `word/document.xml` part.
/**
 * @brief Parses a .docx file's bytes in memory into an OfficeDocument.
 * @param bytes Pointer to the .docx file's raw bytes.
 * @param len Length of `bytes` in bytes.
 * @param out Receives the parsed paragraphs/tables/images and source_format="docx" on success.
 * @param error Receives a message on failure.
 * @return True on success; false only if the file isn't a readable ZIP or has no word/document.xml part (`error` set).
 */
bool office_load_docx(const unsigned char *bytes, size_t len, OfficeDocument *out, Str *error);

// Serializes `doc->paragraphs`/`doc->tables` back into `word/document.xml`
// (re-parsing `original_bytes`'s copy of that part first, so the original
// root element's namespace declarations and a trailing <w:sectPr> -- page
// setup, which this model doesn't represent -- are preserved verbatim;
// only the <w:p>/<w:tbl> children are replaced) and rebuilds the full
// .docx ZIP via office_write_zip_replacing_entries. A table round-trips
// (plain cell text only -- no per-cell formatting/merged cells, matching
// OfficeTable's own scope note); each image gets a fresh word/media/ part.
// A bullet paragraph's <w:numPr> isn't re-emitted (no numbering.xml
// list-definition tracking in v1 -- safer to drop the bullet's list
// formatting on save than guess an unresolvable numId that could trigger
// a "needs repair" prompt).
/**
 * @brief Serializes an OfficeDocument's paragraphs/tables back into word/document.xml and rebuilds the full .docx ZIP.
 * @param doc The document model to serialize.
 * @param original_bytes The original .docx file's raw bytes, used to preserve namespace declarations/sectPr and other parts.
 * @param original_len Length of `original_bytes`.
 * @param out Receives the rebuilt .docx file's bytes on success (replacing what it held).
 * @param error Receives a message on failure.
 * @return True on success; false on failure (`error` set).
 */
bool office_save_docx(const OfficeDocument *doc, const unsigned char *original_bytes, size_t original_len, Str *out,
                      Str *error);

// Parses a .odt from memory into `out` (src/office_odt.c). Same
// tolerance convention as office_load_docx -- individual bad
// paragraphs/styles are skipped rather than failing the whole load;
// returns false (with `error` set) only if the file isn't a readable ZIP
// or has no `content.xml` part.
/**
 * @brief Parses a .odt file's bytes in memory into an OfficeDocument.
 * @param bytes Pointer to the .odt file's raw bytes.
 * @param len Length of `bytes` in bytes.
 * @param out Receives the parsed paragraphs/tables/images and source_format="odt" on success.
 * @param error Receives a message on failure.
 * @return True on success; false only if the file isn't a readable ZIP or has no content.xml part (`error` set).
 */
bool office_load_odt(const unsigned char *bytes, size_t len, OfficeDocument *out, Str *error);

// Serializes `doc->paragraphs`/`doc->tables` back into `content.xml` (same
// preserve-everything-else-via-reparse approach as office_save_docx,
// scoped to <office:text>'s children) and rebuilds the full .odt ZIP via
// office_write_zip_replacing_entries. Bullet paragraphs lose their
// <text:list> wrapping on save (no list-style tracking in v1) -- a table
// round-trips (plain cell text only, same scope as the DOCX path).
/**
 * @brief Serializes an OfficeDocument's paragraphs/tables back into content.xml and rebuilds the full .odt ZIP.
 * @param doc The document model to serialize.
 * @param original_bytes The original .odt file's raw bytes, used to preserve other parts via reparse.
 * @param original_len Length of `original_bytes`.
 * @param out Receives the rebuilt .odt file's bytes on success (replacing what it held).
 * @param error Receives a message on failure.
 * @return True on success; false on failure (`error` set).
 */
bool office_save_odt(const OfficeDocument *doc, const unsigned char *original_bytes, size_t original_len, Str *out,
                     Str *error);

// Parses an .rtf from memory into `out` (src/office_rtf.c): paragraphs
// with their runs' bold/italic/underline/strike/super/subscript, font
// family (by the font table's names), size, colour and highlight; headings
// from the style sheet's "heading N" names or \outlinelevel; alignment;
// bullet and numbered paragraphs from their \pntext/\listtext marker;
// tables (plain cell text, as OfficeTable holds it); PNG/JPEG pictures.
// Headers, footers, footnotes and fields' instructions are skipped (a
// hyperlink's text stays). Returns false only when the bytes are not RTF
// at all (no `{\rtf` header).
/**
 * @brief Parses an .rtf file's bytes in memory into an OfficeDocument.
 * @param bytes Pointer to the .rtf file's raw bytes.
 * @param len Length of `bytes` in bytes.
 * @param out Receives the parsed paragraphs/tables/images and source_format="rtf" on success.
 * @param error Receives a message on failure.
 * @return True on success; false only if the bytes are not an RTF document (`error` set).
 */
bool office_load_rtf(const unsigned char *bytes, size_t len, OfficeDocument *out, Str *error);

// Writes `doc` as a complete RTF file: a font table (sans, serif, mono),
// the colours the runs use, a style sheet with the six heading styles (so
// the headings read back as headings), then every paragraph with its
// runs, lists as \pn + \pntext, tables as \trowd rows and pictures as
// \pngblip/\jpegblip. RTF has no container to copy untouched parts
// from, so unlike office_save_docx nothing of the opened file survives
// but what the model holds. Pictures in an encoding RTF has no blip for
// (GIF, BMP) are left out.
/**
 * @brief Serializes an OfficeDocument as a complete RTF document.
 * @param doc The document model to serialize.
 * @param out Receives the RTF text's bytes on success (replacing what it held).
 * @param error Receives a message on failure.
 * @return True on success; false on failure (`error` set).
 */
bool office_save_rtf(const OfficeDocument *doc, Str *out, Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The structs above are the model for both languages; what is left here is
// their C++ special members, the old names as aliases, and the old free
// functions as wrappers taking std::string / std::vector.
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"
#include "base/mem.h"

static_assert(sizeof(OfficeFontFamily) == sizeof(DocFontFamily), "OfficeFontFamily must match DocFontFamily");
static_assert(static_cast<int>(OfficeFontFamily::Mono) == DOC_FONT_MONO, "OfficeFontFamily must match DocFontFamily");
static_assert(sizeof(OfficeParaAlign) == sizeof(DocAlign), "OfficeParaAlign must match DocAlign");
static_assert(static_cast<int>(OfficeParaAlign::Justify) == DOC_ALIGN_JUSTIFY, "OfficeParaAlign must match DocAlign");
static_assert(sizeof(OfficeParaListKind) == sizeof(DocListKind), "OfficeParaListKind must match DocListKind");
static_assert(static_cast<int>(OfficeParaListKind::Numbered) == DOC_LIST_NUMBERED, "OfficeParaListKind must match DocListKind");
static_assert(sizeof(mep_cxx::ListField<DocSpan>) == sizeof(DocSpanList), "ListField must match DocSpanList");
static_assert(sizeof(mep_cxx::ListField<OfficePara>) == sizeof(OfficeParaList), "ListField must match OfficeParaList");
static_assert(sizeof(mep_cxx::ListField<OfficeTable>) == sizeof(OfficeTableList), "ListField must match OfficeTableList");
static_assert(sizeof(mep_cxx::ListField<OfficeImage>) == sizeof(OfficeImageList), "ListField must match OfficeImageList");
static_assert(sizeof(mep_cxx::StrListField) == sizeof(StrList), "StrListField must match StrList");

inline bool operator==(const DocFormat &a, const DocFormat &b) { return doc_format_eq(&a, &b); }
inline bool operator!=(const DocFormat &a, const DocFormat &b) { return !doc_format_eq(&a, &b); }

// Copying assigns through a temporary, so `o` may live inside *this.
#define MEP_OFFICE_VALUE_DEFINE(T, init, copy, free_)                                         \
    inline T::T() { init(this); }                                                             \
    inline T::T(const T &o) { copy(this, &o); }                                               \
    inline T::T(T &&o) noexcept {                                                             \
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(T));     \
        init(&o);                                                                             \
    }                                                                                         \
    inline T &T::operator=(const T &o) {                                                      \
        if (this != &o) {                                                                     \
            T tmp(o);                                                                         \
            *this = std::move(tmp);                                                           \
        }                                                                                     \
        return *this;                                                                         \
    }                                                                                         \
    inline T &T::operator=(T &&o) noexcept {                                                  \
        if (this != &o) {                                                                     \
            free_(this);                                                                      \
            std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(T)); \
            init(&o);                                                                         \
        }                                                                                     \
        return *this;                                                                         \
    }                                                                                         \
    inline T::~T() { free_(this); }

MEP_OFFICE_VALUE_DEFINE(OfficePara, office_para_init, office_para_copy, office_para_free)
MEP_OFFICE_VALUE_DEFINE(OfficeTable, office_table_init, office_table_copy, office_table_free)
MEP_OFFICE_VALUE_DEFINE(OfficeImage, office_image_init, office_image_copy, office_image_free)
MEP_OFFICE_VALUE_DEFINE(OfficeDocument, office_doc_init, office_doc_copy, office_doc_free)
#undef MEP_OFFICE_VALUE_DEFINE
#undef MEP_OFFICE_VALUE_MEMBERS

using DocParagraph = OfficePara;
using DocTable = OfficeTable;
using DocImage = OfficeImage;
using OfficeDoc = OfficeDocument;

namespace office_shim {
inline void AssignBytes(const Str &s, std::vector<unsigned char> &out) {
    const unsigned char *p = reinterpret_cast<const unsigned char *>(str_cstr(&s));
    out.assign(p, p + s.len);
}
inline DocFormatFlag FlagOf(bool DocFormat::*field) {
    if (field == &DocFormat::bold) return DOC_FLAG_BOLD;
    if (field == &DocFormat::italic) return DOC_FLAG_ITALIC;
    if (field == &DocFormat::underline) return DOC_FLAG_UNDERLINE;
    if (field == &DocFormat::strike) return DOC_FLAG_STRIKE;
    if (field == &DocFormat::superscript) return DOC_FLAG_SUPERSCRIPT;
    if (field == &DocFormat::subscript) return DOC_FLAG_SUBSCRIPT;
    if (field == &DocFormat::math) return DOC_FLAG_MATH;
    if (field == &DocFormat::has_color) return DOC_FLAG_HAS_COLOR;
    return DOC_FLAG_HAS_HIGHLIGHT;
}
inline void ApplyFn(DocFormat *fmt, void *ctx) { (*static_cast<const std::function<void(DocFormat &)> *>(ctx))(*fmt); }
// The loaders fill a fresh document; `out` is replaced only on success.
template <class Load> inline bool LoadInto(OfficeDoc &out, std::string &error, Load load) {
    OfficeDocument d;
    Str err = str_from(mepc::sv(error));
    const bool ok = load(&d, &err);
    if (ok) out = std::move(d);
    error = mepc::take_std(err);
    return ok;
}
}  // namespace office_shim

inline void ApplyDeleteToParagraph(DocParagraph &p, int a, int b) { office_apply_delete(&p, a, b); }
inline void ApplyInsertToParagraph(DocParagraph &p, int col, const std::string &inserted) {
    office_apply_insert(&p, col, mepc::sv(inserted));
}
inline DocParagraph SplitParagraphAt(DocParagraph &p, int col) {
    DocParagraph second;
    office_para_free(&second);
    office_split_para(&p, col, &second);
    return second;
}
inline void MergeParagraphs(DocParagraph &p, const DocParagraph &next) { office_merge_paras(&p, &next); }
inline void ToggleFormatOverRange(DocParagraph &p, int a, int b, bool DocFormat::*field) {
    office_toggle_format(&p, a, b, office_shim::FlagOf(field));
}
inline void CoalesceSpans(mep_cxx::ListField<DocSpan> &spans) { office_coalesce_spans(reinterpret_cast<DocSpanList *>(&spans)); }
inline DocFormat FormatAt(const DocParagraph &p, int col) {
    DocFormat f;
    office_format_at(p.spans.data(), p.spans.size(), col, &f);
    return f;
}
inline void SetFormatFieldOverRange(DocParagraph &p, int a, int b, const std::function<void(DocFormat &)> &apply) {
    office_set_format_over_range(&p, a, b, office_shim::ApplyFn, const_cast<void *>(static_cast<const void *>(&apply)));
}
template <class Paras> inline void SetParagraphAlignment(Paras &paragraphs, int first, int last, DocParagraph::Align align) {
    int lo = 0, hi = -1;
    office_para_range(paragraphs.size(), first, last, &lo, &hi);
    for (int i = lo; i <= hi; i++) paragraphs[static_cast<size_t>(i)].align = align;
}
template <class Paras> inline void SetParagraphListKind(Paras &paragraphs, int first, int last, DocParagraph::ListKind kind) {
    int lo = 0, hi = -1;
    office_para_range(paragraphs.size(), first, last, &lo, &hi);
    for (int i = lo; i <= hi; i++) paragraphs[static_cast<size_t>(i)].list_kind = kind;
}

inline bool IsDocxPath(const std::string &path) { return office_is_docx_path(mepc::sv(path)); }
inline bool IsOdtPath(const std::string &path) { return office_is_odt_path(mepc::sv(path)); }
inline bool IsRtfPath(const std::string &path) { return office_is_rtf_path(mepc::sv(path)); }
inline std::string SniffImageExtension(const std::string &bytes) { return office_sniff_image_ext(mepc::sv(bytes)); }
inline std::string MimeForImageExt(const std::string &ext) { return office_mime_for_image_ext(mepc::sv(ext)); }

inline bool ReadZipEntry(const unsigned char *zip_bytes, size_t zip_len, const char *entry_name,
                         std::vector<unsigned char> &out) {
    Str s = STR_INIT;
    const bool ok = office_read_zip_entry(zip_bytes, zip_len, entry_name, &s);
    if (ok) office_shim::AssignBytes(s, out);
    str_free(&s);
    return ok;
}
inline bool WriteZipReplacingEntry(const unsigned char *orig_bytes, size_t orig_len, const char *entry_name,
                                   const std::string &new_content, std::vector<unsigned char> &out, std::string &error) {
    Str o = STR_INIT, err = str_from(mepc::sv(error));
    const bool ok = office_write_zip_replacing_entry(orig_bytes, orig_len, entry_name, mepc::sv(new_content), &o, &err);
    if (ok) office_shim::AssignBytes(o, out);
    str_free(&o);
    error = mepc::take_std(err);
    return ok;
}
inline bool WriteZipReplacingEntries(const unsigned char *orig_bytes, size_t orig_len,
                                     const std::vector<std::pair<std::string, std::string>> &entries,
                                     std::vector<unsigned char> &out, std::string &error) {
    ZipEntries l = {nullptr, 0, 0};
    for (const auto &e : entries) zip_entries_push(&l, mepc::sv(e.first), mepc::sv(e.second), false);
    Str o = STR_INIT, err = str_from(mepc::sv(error));
    const bool ok = office_write_zip_replacing_entries(orig_bytes, orig_len, l.items, l.len, &o, &err);
    if (ok) office_shim::AssignBytes(o, out);
    str_free(&o);
    zip_entries_free(&l);
    error = mepc::take_std(err);
    return ok;
}

inline bool LoadDocxFromMemory(const unsigned char *bytes, size_t len, OfficeDoc &out, std::string &error) {
    return office_shim::LoadInto(out, error, [&](OfficeDocument *d, Str *err) { return office_load_docx(bytes, len, d, err); });
}
inline bool LoadOdtFromMemory(const unsigned char *bytes, size_t len, OfficeDoc &out, std::string &error) {
    return office_shim::LoadInto(out, error, [&](OfficeDocument *d, Str *err) { return office_load_odt(bytes, len, d, err); });
}
inline bool LoadRtfFromMemory(const unsigned char *bytes, size_t len, OfficeDoc &out, std::string &error) {
    return office_shim::LoadInto(out, error, [&](OfficeDocument *d, Str *err) { return office_load_rtf(bytes, len, d, err); });
}
template <class Save> inline bool OfficeShimSave(const OfficeDoc &doc, std::vector<unsigned char> &out, std::string &error, Save save) {
    Str o = STR_INIT, err = str_from(mepc::sv(error));
    const bool ok = save(&doc, &o, &err);
    if (ok) office_shim::AssignBytes(o, out);
    str_free(&o);
    error = mepc::take_std(err);
    return ok;
}
inline bool SaveDocxToMemory(const OfficeDoc &doc, const std::vector<unsigned char> &original_bytes,
                             std::vector<unsigned char> &out, std::string &error) {
    return OfficeShimSave(doc, out, error, [&](const OfficeDocument *d, Str *o, Str *err) {
        return office_save_docx(d, original_bytes.data(), original_bytes.size(), o, err);
    });
}
inline bool SaveOdtToMemory(const OfficeDoc &doc, const std::vector<unsigned char> &original_bytes,
                            std::vector<unsigned char> &out, std::string &error) {
    return OfficeShimSave(doc, out, error, [&](const OfficeDocument *d, Str *o, Str *err) {
        return office_save_odt(d, original_bytes.data(), original_bytes.size(), o, err);
    });
}
inline bool SaveRtfToMemory(const OfficeDoc &doc, std::vector<unsigned char> &out, std::string &error) {
    return OfficeShimSave(doc, out, error, [&](const OfficeDocument *d, Str *o, Str *err) { return office_save_rtf(d, o, err); });
}
#endif

#undef MEP_OFFICE_ENUM_FIELD
#undef MEP_OFFICE_FIELD

#endif  // MEP_OFFICE_DOC_H
