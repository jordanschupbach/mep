#ifndef MEP_MEPML_IMPORT_TEXT_H
#define MEP_MEPML_IMPORT_TEXT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

bool mepml_import_marker_pre(char c);
bool mepml_import_marker_post(char c);
void mepml_import_escape_inline(StrView text, Str *out);
void mepml_import_escape_line_start(StrView line, Str *out);
void mepml_import_escape_parentheses(StrView text, Str *out);
void mepml_import_plain_text(StrView text, Str *out);

typedef enum MepmlImportRunKind {
    MEPML_IMPORT_TEXT,
    MEPML_IMPORT_CODE,
    MEPML_IMPORT_MATH,
    MEPML_IMPORT_DISPLAY_MATH,
    MEPML_IMPORT_FOOTNOTE,
    MEPML_IMPORT_CITE,
    MEPML_IMPORT_CITE_P,
    MEPML_IMPORT_BREAK
} MepmlImportRunKind;

enum {
    MEPML_MARK_BOLD = 1u << 0,
    MEPML_MARK_ITALIC = 1u << 1,
    MEPML_MARK_UNDERLINE = 1u << 2,
    MEPML_MARK_STRIKE = 1u << 3,
    MEPML_MARK_INSERT = 1u << 4,
    MEPML_MARK_DELETE = 1u << 5,
    MEPML_MARK_HIGHLIGHT = 1u << 6,
    MEPML_MARK_MONO = 1u << 7,
    MEPML_MARK_SMALL = 1u << 8,
    MEPML_MARK_BIG = 1u << 9,
    MEPML_MARK_SUPER = 1u << 10,
    MEPML_MARK_SUB = 1u << 11
};

typedef struct MepmlImportRun {
    MepmlImportRunKind kind;
    unsigned markers;
    StrView text, link, class_name, size, font, color, sheet_tag;
} MepmlImportRun;

void mepml_import_render_runs(const MepmlImportRun *runs, size_t count, Str *out);

typedef enum MepmlImportBlockKind {
    MEPML_IMPORT_BLOCK_NONE,
    MEPML_IMPORT_BLOCK_CODE,
    MEPML_IMPORT_BLOCK_FIGURE,
    MEPML_IMPORT_BLOCK_TABLE,
    MEPML_IMPORT_BLOCK_OTHER
} MepmlImportBlockKind;

typedef struct MepmlImportOutput {
    StrList metadata;
    StrList blocks;
    MepmlImportBlockKind last;
} MepmlImportOutput;

typedef struct MepmlImportOption {
    StrView key, value;
} MepmlImportOption;

void mepml_import_output_free(MepmlImportOutput *out);
void mepml_import_add_metadata(MepmlImportOutput *out, StrView line, bool first);
bool mepml_import_has_metadata(const MepmlImportOutput *out, StrView prefix, bool ignore_case);
void mepml_import_add_block(MepmlImportOutput *out, StrView block, MepmlImportBlockKind kind);
void mepml_import_attach(MepmlImportOutput *out, StrView text);
void mepml_import_assemble(const MepmlImportOutput *out, Str *text);
void mepml_import_heading(MepmlImportOutput *out, int level, StrView text);
void mepml_import_figure(MepmlImportOutput *out, StrView source, StrView alt, bool video, bool decorative);
void mepml_import_math(MepmlImportOutput *out, StrView tex);
void mepml_import_code(MepmlImportOutput *out, StrView lang, const MepmlImportOption *options, size_t count, StrView body);
void mepml_import_results(MepmlImportOutput *out, const StrView *lines, size_t count, StrView format);
bool mepml_import_result_images(MepmlImportOutput *out, const StrView *paths, size_t count);

typedef struct MepmlImportListItem {
    StrView text;
    int indent, number, checkbox;
    bool ordered;
} MepmlImportListItem;

typedef struct MepmlImportTableRow {
    const StrView *cells;
    size_t count;
} MepmlImportTableRow;

typedef enum MepmlImportAlignment {
    MEPML_IMPORT_ALIGN_DEFAULT,
    MEPML_IMPORT_ALIGN_LEFT,
    MEPML_IMPORT_ALIGN_CENTER,
    MEPML_IMPORT_ALIGN_RIGHT
} MepmlImportAlignment;

void mepml_import_paragraph(MepmlImportOutput *out, StrView text, StrView plain);
void mepml_import_caption(MepmlImportOutput *out, StrView text, StrView plain);
void mepml_import_callout(MepmlImportOutput *out, StrView kind, StrView text);
void mepml_import_abstract(MepmlImportOutput *out, const StrView *paragraphs, size_t count);
void mepml_import_box_open(MepmlImportOutput *out, StrView kind, StrView title);
void mepml_import_comment(MepmlImportOutput *out, StrView text);
void mepml_import_list(MepmlImportOutput *out, const MepmlImportListItem *items, size_t count);
void mepml_import_table(MepmlImportOutput *out, const MepmlImportTableRow *rows, size_t count, int header,
                        const MepmlImportAlignment *alignments, size_t alignment_count);

#ifdef __cplusplus
}
#endif

#endif
