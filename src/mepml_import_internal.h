#ifndef MEP_MEPML_IMPORT_INTERNAL_H
#define MEP_MEPML_IMPORT_INTERNAL_H

// What mepml's readers share (mepml_import_common.c): runs of formatted
// text (ImSeg) and the calls that hand them to the writer
// (mepml_import_text.h, mepml_import_office.h), which knows mepml's rules.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "mepml_import_office.h"
#include "mepml_import_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ImFmt {
    bool b, i, u, s, sup, sub, small, big, mono, mark, ins, del;
    Str color, font, size, link;
    Str cls;  // \class(name, ...): a style sheet's name for the run
    // "ins" / "del": inserted or deleted text a style sheet recoloured.
    Str sheet_tag;
} ImFmt;

void im_fmt_init(ImFmt *f);
void im_fmt_free(ImFmt *f);
void im_fmt_copy(ImFmt *dst, const ImFmt *src);  // dst initialized
unsigned im_markers(const ImFmt *f);

typedef struct ImSeg {
    MepmlImportRunKind kind;
    Str text;  // Text/Code/Math: the content; Footnote: rendered mepml; Cite: the key
    ImFmt f;
    bool hard;  // ODF: explicit spacing (<text:s/>), never collapsed
} ImSeg;

typedef struct ImSegs {
    ImSeg *items;
    size_t len, cap;
} ImSegs;

// A fresh Text seg at the end (zero format).
ImSeg *im_segs_push(ImSegs *l);
// A copy of `s` at the end.
void im_segs_push_copy(ImSegs *l, const ImSeg *s);
// `text` in format `f` (NULL: none) at the end.
void im_segs_push_text(ImSegs *l, StrView text, const ImFmt *f);
void im_segs_append(ImSegs *dst, const ImSegs *src);
void im_segs_clear(ImSegs *l);
void im_segs_free(ImSegs *l);
void im_segs_copy(ImSegs *dst, const ImSegs *src);  // dst empty

// Consecutive text runs of one format become one run.
void im_coalesce(ImSegs *l);
// The runs as mepml (appended).
void im_render(const ImSegs *l, Str *out);
// Coalesced (on a copy), then rendered.
void im_compact_text(const ImSegs *l, Str *out);
// The text when every run is plain text, else "".
void im_plain_paragraph(const ImSegs *l, Str *out);
// Borrowed runs for the C writer (`runs` holds l->len).
void im_native_runs(const ImSegs *l, MepmlImportRun *runs);

// --- small text helpers (as the C++ readers had them) ---
bool im_is_sp(char c);
StrView im_trim(StrView s);  // " \t\r\n"
void im_lower(StrView s, Str *out);  // replaces *out
void im_upper(StrView s, Str *out);  // replaces *out
// Lines split at '\n' (a '\r' before it dropped); a last unterminated
// line when not empty.
void im_split_lines(StrView s, StrList *out);
void im_paren_esc(StrView s, Str *out);  // appended
void im_group_esc(StrView s, Str *out);  // appended
// `\alttext(...)` of `text`, attached to the last block.
void im_attach_alttext(MepmlImportOutput *out, StrView text);

// "Figure 3: x" / "Table 1: x" -> "x" (mepml numbers them itself).
// (mepml_import_html.c)
void im_strip_label(ImSegs *segs);

// --- the writer, over segs ---
void im_paragraph(MepmlImportOutput *out, const ImSegs *segs);
void im_heading(MepmlImportOutput *out, int level, const ImSegs *segs);
void im_caption(MepmlImportOutput *out, const ImSegs *segs);
void im_callout(MepmlImportOutput *out, StrView kind, const ImSegs *segs);
void im_box_open(MepmlImportOutput *out, StrView kind, const ImSegs *title);
void im_abstract(MepmlImportOutput *out, const ImSegs *paras, size_t count);
void im_code(MepmlImportOutput *out, StrView lang, const StrList *keys, const StrList *values, StrView body);
void im_results(MepmlImportOutput *out, const StrList *lines, StrView format);
bool im_result_images(MepmlImportOutput *out, const StrList *paths);

typedef struct ImItem {
    int indent;
    bool ordered;
    int number;
    int checkbox;  // -1 none
    ImSegs segs;
} ImItem;
typedef struct ImItems {
    ImItem *items;
    size_t len, cap;
} ImItems;
ImItem *im_items_push(ImItems *l);  // indent 0, number 1, checkbox -1
void im_items_free(ImItems *l);
void im_list(MepmlImportOutput *out, const ImItems *items);

// A table: rows of cells of segs; rows[0..header) are header rows.
typedef struct ImRow {
    ImSegs *items;
    size_t len, cap;
} ImRow;
typedef struct ImRows {
    ImRow *items;
    size_t len, cap;
} ImRows;
ImRow *im_rows_push(ImRows *l);
ImSegs *im_row_push(ImRow *r);
void im_row_free(ImRow *r);
void im_rows_free(ImRows *l);
void im_table(MepmlImportOutput *out, const ImRows *rows, int header, const MepmlImportAlignment *aligns, size_t align_count,
              MepmlOfficeAssembly *office, StrView description);

#ifdef __cplusplus
}
#endif

#endif
