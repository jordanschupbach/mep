#ifndef MEP_MEPML_IMPORT_RTF_H
#define MEP_MEPML_IMPORT_RTF_H

#include "base/map.h"
#include "mepml_import_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum MepmlRtfDestination {
    RTF_NORMAL, RTF_SKIP, RTF_FONT_TABLE, RTF_COLOR_TABLE, RTF_STYLES,
    RTF_TITLE, RTF_FOOTNOTE, RTF_FIELD_INSTRUCTION, RTF_LIST_TEXT, RTF_PICTURE,
    RTF_BOOKMARK, RTF_PROPERTY_NAME, RTF_STATIC_VALUE, RTF_PROPERTY_KEY, RTF_PROPERTY_VALUE
} MepmlRtfDestination;

typedef struct MepmlRtfGroup {
    unsigned markers;
    int size, color, font, character_style;
    MepmlRtfDestination dest;
} MepmlRtfGroup;

typedef struct MepmlRtfState {
    int outline, style, list_level, first_indent, left_indent;
    int font_definition, style_definition, default_size, unicode_count;
    bool in_table, border, row_header, next_result;
    int alignment;  // 0 default, 1 left, 2 center, 3 right
} MepmlRtfState;

typedef enum MepmlRtfAction {
    RTF_NO_ACTION, RTF_PARAGRAPH, RTF_LINE, RTF_CELL, RTF_ROW, RTF_TEXT,
    RTF_COLOR_COMPONENT, RTF_CAPTURE_TEXT, RTF_CAPTURE_FOOTNOTE,
    RTF_CAPTURE_FIELD, RTF_FIELD_RESULT, RTF_CAPTURE_LIST, RTF_CAPTURE_PICTURE,
    RTF_PICTURE_EXTENSION
} MepmlRtfAction;

typedef struct MepmlRtfControl {
    MepmlRtfAction action;
    const char *text;
} MepmlRtfControl;

MepmlRtfGroup mepml_rtf_group(void);
MepmlRtfState mepml_rtf_state(void);
bool mepml_rtf_optional_destination(StrView word, MepmlRtfDestination parent);
MepmlRtfControl mepml_rtf_control(MepmlRtfState *state, MepmlRtfGroup *group, StrView word,
                                 bool has_value, int value, bool in_footnote);

typedef enum MepmlRtfParagraphKind {
    RTF_BODY, RTF_HEADING, RTF_STYLE_TITLE, RTF_SUBTITLE, RTF_AUTHOR, RTF_DATE,
    RTF_TOC_HEADING, RTF_TOC, RTF_ABSTRACT_TITLE, RTF_ABSTRACT, RTF_CODE,
    RTF_QUOTE, RTF_CAPTION, RTF_BIBLIOGRAPHY, RTF_MATH_DISPLAY
} MepmlRtfParagraphKind;

MepmlRtfParagraphKind mepml_rtf_paragraph_kind(StrView style, int outline, int *level);
size_t mepml_rtf_list_marker(StrView first_run);
bool mepml_rtf_text_rule(StrView text);

typedef enum MepmlRtfFieldKind {
    RTF_FIELD_NONE, RTF_FIELD_IMAGE, RTF_FIELD_LINK, RTF_FIELD_CITE, RTF_FIELD_CITE_P
} MepmlRtfFieldKind;

typedef struct MepmlRtfField {
    MepmlRtfFieldKind kind;
    StrView target;  // borrows from the instruction
    bool anchor;
} MepmlRtfField;

MepmlRtfField mepml_rtf_field(StrView instruction);

typedef struct MepmlRtfFrame {
    MepmlRtfGroup group;
    Str link;
} MepmlRtfFrame;

typedef struct MepmlRtfImage {
    Str path, alt;
    bool result;
} MepmlRtfImage;

typedef struct MepmlRtfImages {
    MepmlRtfImage *items;
    size_t len, cap;
} MepmlRtfImages;

typedef struct MepmlRtfCaptures {
    MepmlRtfFrame current;
    MepmlRtfFrame *stack;
    size_t depth, stack_capacity;
    Str text, instruction, list_text, picture_hex, color_components;
    StrList colors, bookmarks;
    MepmlRtfImages images;
    Str title, picture_extension, picture_alt, property_key, property_name;
    bool include_alt;
    IntMap fonts, styles;
} MepmlRtfCaptures;

void mepml_rtf_captures_init(MepmlRtfCaptures *capture);
void mepml_rtf_captures_free(MepmlRtfCaptures *capture);
void mepml_rtf_open_group(MepmlRtfState *state, MepmlRtfCaptures *capture, bool optional, StrView destination);
MepmlRtfDestination mepml_rtf_close_group(MepmlRtfCaptures *capture);
// True if the text belongs to the paragraph rather than a destination.
bool mepml_rtf_capture_text(MepmlRtfCaptures *capture, StrView text);
void mepml_rtf_finish_color(MepmlRtfCaptures *capture);

void mepml_rtf_save_font(MepmlRtfCaptures *capture, int id);
void mepml_rtf_save_style(MepmlRtfCaptures *capture, int id);
StrView mepml_rtf_style(const MepmlRtfCaptures *capture, int id);

// Returned views borrow from capture or the caller's size buffer.
MepmlImportRun mepml_rtf_text_run(const MepmlRtfState *state, const MepmlRtfCaptures *capture,
                                  StrView text, Str *size);

typedef struct MepmlRtfRun {
    MepmlImportRunKind kind;
    unsigned markers;
    Str text, link, class_name, size, font, color;
} MepmlRtfRun;

typedef struct MepmlRtfRuns {
    MepmlRtfRun *items;
    size_t len, cap;
} MepmlRtfRuns;

typedef struct MepmlRtfRow {
    MepmlRtfRuns *items;
    size_t len, cap;
} MepmlRtfRow;

typedef struct MepmlRtfContent {
    MepmlRtfRuns paragraph;
    MepmlRtfRow saved;
    MepmlRtfRow row;
    struct {
        MepmlRtfRow *items;
        size_t len, cap;
    } rows;
    struct {
        int *items;
        size_t len, cap;
    } alignments;
    int header_rows;
} MepmlRtfContent;

void mepml_rtf_content_free(MepmlRtfContent *content);
void mepml_rtf_runs_free(MepmlRtfRuns *runs);
void mepml_rtf_append_run(MepmlRtfContent *content, MepmlImportRun run, bool merge);
MepmlRtfRuns mepml_rtf_take_paragraph(MepmlRtfContent *content);
void mepml_rtf_begin_footnote(MepmlRtfContent *content);
MepmlRtfRuns mepml_rtf_end_footnote(MepmlRtfContent *content);
void mepml_rtf_end_cell(MepmlRtfContent *content, int alignment);
void mepml_rtf_end_row(MepmlRtfContent *content, bool header);
void mepml_rtf_finish_table(MepmlRtfContent *content);
void mepml_rtf_clear_table(MepmlRtfContent *content);

typedef struct MepmlRtfParagraph {
    MepmlRtfParagraphKind kind;
    int level, indent;
    bool list_item, ordered, rule, gray;
} MepmlRtfParagraph;

void mepml_rtf_strip_uniform(MepmlRtfRuns *runs);
MepmlRtfParagraph mepml_rtf_prepare_paragraph(MepmlRtfState *state, const MepmlRtfCaptures *capture,
                                             MepmlRtfRuns *runs, StrView list_text, bool has_images);

typedef enum MepmlRtfGroupAction {
    RTF_GROUP_NONE, RTF_GROUP_PROPERTY, RTF_GROUP_PICTURE, RTF_GROUP_FOOTNOTE
} MepmlRtfGroupAction;

void mepml_rtf_images_free(MepmlRtfImages *images);
void mepml_rtf_add_image(MepmlRtfState *state, MepmlRtfCaptures *capture, StrView path, StrView alt);
MepmlRtfGroupAction mepml_rtf_end_group(MepmlRtfState *state, MepmlRtfCaptures *capture);
void mepml_rtf_start_field(MepmlRtfState *state, MepmlRtfCaptures *capture, MepmlRtfContent *content);
void mepml_rtf_clear_picture(MepmlRtfCaptures *capture);

typedef struct MepmlRtfReader {
    void *context;
    void (*open_group)(void *context, bool optional, StrView destination);
    void (*close_group)(void *context);
    void (*control_word)(void *context, StrView word, bool has_parameter, int parameter);
    void (*text)(void *context, StrView text);
    bool (*in_color_table)(void *context);
    void (*finish_color)(void *context);
    int (*unicode_fallback_count)(void *context);
} MepmlRtfReader;

void mepml_rtf_scan(StrView source, const MepmlRtfReader *reader);
void mepml_rtf_decode_picture(StrView hex, Str *out);

void mepml_rtf_import(StrView source, StrView media_dir, StrView relative_media_dir, Str *out);

#ifdef __cplusplus
}
#endif

#endif
