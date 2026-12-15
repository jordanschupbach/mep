#ifndef MEP_MEPML_EXPORT_INTERNAL_H
#define MEP_MEPML_EXPORT_INTERNAL_H

// Helpers the C exporters share (mepml_export_text.c defines them).

#include <stdbool.h>

#include "base/str.h"
#include "mepml_doc.h"
#include "mepml_element.h"
#include "zip_archive.h"

#ifdef __cplusplus
extern "C" {
#endif

// std::getline over a stream of `*rest`: each '\n'-ended piece, and the
// last piece when it is not empty.
bool mepml_ex_next_line(StrView *rest, StrView *line);
// `s` without leading and trailing " \t\r\n".
StrView mepml_ex_trim(StrView s);
// Whether `s`, ASCII-lowercased, is `lower`.
bool mepml_ex_lower_eq(StrView s, const char *lower);
// `//? Build:` / `//? Post:`: how the .mepml is built, which exports leave out.
bool mepml_ex_is_build_key(StrView key);
// A \tab with a title (the formats with no tabs write its title in bold).
bool mepml_ex_is_tab(const MepmlBlock *b);
void mepml_ex_tab_title(const MepmlBlock *b, MepmlInlines *out);
// Soft line breaks as spaces.
void mepml_ex_unwrap(Str *s);
void mepml_ex_join(Str *out, const StrList *v, const char *sep);
// The citation keyed `key`, or NULL.
const MepmlCitation *mepml_ex_find_citation(const MepmlDocument *doc, StrView key);
// What a format with no place for SVG or HTML says of such a block.
void mepml_ex_markup_stand_in(const MepmlBlock *b, Str *out);
// A code block's results as lines of text: an html result as its text.
void mepml_ex_result_text_lines(const MepmlBlock *b, StrList *out);
// Whether a result line is an \image / \video; *img is its path.
bool mepml_ex_result_image(StrView line, Str *img);

// (mepml_export_rtf.c)
// `p` against `base_dir` unless it is absolute; leading "./" dropped.
void mepml_ex_resolve_rel(StrView base_dir, StrView p, Str *out);
// The file's bytes; a directory reads as nothing (as an ifstream did).
bool mepml_ex_read_binary(const char *path, Str *out);
// Pixel size from a PNG or JPEG header; *ext "png" / "jpeg". False otherwise.
bool mepml_ex_image_size(StrView b, int *w, int *h, const char **ext);
// "[video: path]", or "[video output: path]" for a code block's.
void mepml_ex_video_stand_in(Str *o, StrView path, bool result);
bool mepml_ex_only_raw(const MepmlInlines *ins);
// A figure whose \alttext is empty: it only decorates the page.
bool mepml_ex_decorative(const MepmlBlock *b);
// The custom document properties an office export carries (name, value).
void mepml_ex_office_props(const MepmlDocument *doc, MepmlAttrs *out);

// (mepml_export_docx.c)
// XML text: & < > " escaped, a newline a space.
void mepml_ex_xml_esc(Str *o, StrView s);
// What the document's style sheets change of a run, kept apart from the
// run's own formatting: Word and Writer carry it as a character style
// named for the change ("MepSheet-cAA0000-b1"), so the text looks as the
// sheet says and reads back as it was written.
typedef struct MepmlSheetLook {
    char color[16];  // RRGGBB, "" for none
    int bold, italic;  // -1 for no change
    // "ins" / "del": inserted or deleted text whose own colour gave way to
    // the sheet's -- the style's name says what it was.
    char tag[4];
} MepmlSheetLook;
void mepml_ex_sheet_look_init(MepmlSheetLook *l);
bool mepml_ex_sheet_look_any(const MepmlSheetLook *l);
void mepml_ex_sheet_look_take(MepmlSheetLook *l, const MepmlStyleChange *ch);
// The change, after the inline's own look; `run_color` is cleared when the
// sheet recolours +inserted+ or !deleted! text.
void mepml_ex_sheet_look_take_for(MepmlSheetLook *l, const MepmlInline *x, const MepmlStyleChange *ch, char *run_color);
// `sep` is '-' in Word's style ids and '_' in ODF's names.
void mepml_ex_sheet_look_id(const MepmlSheetLook *l, char sep, Str *out);
typedef struct MepmlSheetStyle {
    Str id;
    MepmlSheetLook look;
} MepmlSheetStyle;
// Sorted by id, each once (a std::map's order).
typedef struct MepmlSheetStyles {
    MepmlSheetStyle *items;
    size_t len, cap;
} MepmlSheetStyles;
void mepml_ex_sheet_styles_put(MepmlSheetStyles *s, const MepmlSheetLook *look, char sep);
void mepml_ex_sheet_styles_free(MepmlSheetStyles *s);
// Builds the archive and writes it to `path`; false (with *error "cannot
// write PATH" when the file cannot be opened) on failure.
bool mepml_ex_write_package(const char *path, const ZipEntries *entries, Str *error);

#ifdef __cplusplus
}
#endif

#endif
