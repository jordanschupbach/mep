#ifndef MEP_MEPML_IMPORT_OFFICE_H
#define MEP_MEPML_IMPORT_OFFICE_H

#include "base/map.h"
#include "mepml_import_text.h"

#ifdef __cplusplus
extern "C" {
#endif

void mepml_import_group_escape(StrView text, Str *out);
void mepml_import_citation_entry(StrView key, StrView fields, Str *out);

void mepml_office_props_init(StrMap *props);
void mepml_office_props_free(StrMap *props);
void mepml_office_props_set(StrMap *props, StrView name, StrView raw);
void mepml_office_props_apply(const StrMap *props, MepmlImportOutput *out, StrList *citations);
const Str *mepml_office_prop(const StrMap *props, const char *prefix, int index);

typedef struct MepmlOfficeCode {
    StrView lang;
    MepmlImportOption *options;
    size_t count;
} MepmlOfficeCode;

// The returned strings borrow from props. Free options with free().
bool mepml_office_code(const StrMap *props, int index, MepmlOfficeCode *code);
void mepml_office_save_media(StrView dir, StrView relative, int *count, StrView bytes, StrView extension, Str *out);

void mepml_office_restore_format(MepmlImportRun *run, StrView sheet_tag);
void mepml_office_collapse_spaces(MepmlImportRunKind kind, StrView text, char *previous, Str *out);

typedef struct MepmlOfficeListItem {
    Str text;
    int indent, number, checkbox;
    bool ordered;
} MepmlOfficeListItem;

typedef struct MepmlOfficeAssembly {
    StrList code, results, abstract;
    Str lang, html_result;
    Str caption, caption_plain;
    StrList citations;
    bool has_caption, bibliography;
    StrList option_keys, option_values;
    struct {
        MepmlOfficeListItem *items;
        size_t len, cap;
    } list;
} MepmlOfficeAssembly;

void mepml_office_assembly_free(MepmlOfficeAssembly *state);
void mepml_office_start_code(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView lang,
                              const MepmlImportOption *options, size_t count, StrView html_result);
void mepml_office_flush_code(MepmlOfficeAssembly *state, MepmlImportOutput *out);
void mepml_office_code_line(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView line, bool gray);
void mepml_office_flush_list(MepmlOfficeAssembly *state, MepmlImportOutput *out);
void mepml_office_add_list_item(MepmlOfficeAssembly *state, const MepmlImportListItem *item);
int mepml_office_list_number(const MepmlOfficeAssembly *state, int indent, bool ordered);
void mepml_office_add_abstract(MepmlOfficeAssembly *state, StrView text);

void mepml_office_hold_caption(MepmlOfficeAssembly *state, StrView text, StrView plain);
void mepml_office_caption(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView text, StrView plain);
void mepml_office_finish_table(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView description, bool has_rows);
void mepml_office_image(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView path, StrView alt);
void mepml_office_markup(MepmlOfficeAssembly *state, MepmlImportOutput *out, StrView markup, StrView alt, bool has_alt);
void mepml_office_bibliography(MepmlOfficeAssembly *state, MepmlImportOutput *out);
void mepml_office_finish(MepmlOfficeAssembly *state, MepmlImportOutput *out);

typedef enum MepmlOfficeParagraphKind {
    MEPML_OFFICE_BODY, MEPML_OFFICE_TITLE, MEPML_OFFICE_SUBTITLE, MEPML_OFFICE_AUTHOR,
    MEPML_OFFICE_DATE, MEPML_OFFICE_HEADING, MEPML_OFFICE_CODE, MEPML_OFFICE_QUOTE,
    MEPML_OFFICE_CAPTION, MEPML_OFFICE_TOC_HEADING, MEPML_OFFICE_TOC, MEPML_OFFICE_BIBLIOGRAPHY,
    MEPML_OFFICE_MATH_DISPLAY, MEPML_OFFICE_RULE, MEPML_OFFICE_ABSTRACT_TITLE, MEPML_OFFICE_ABSTRACT
} MepmlOfficeParagraphKind;

void mepml_office_paragraph(MepmlOfficeAssembly *state, MepmlImportOutput *out, MepmlOfficeParagraphKind kind,
                            int level, MepmlImportRun *runs, size_t count, bool gray);

typedef struct MepmlImportRunCell {
    MepmlImportRun *runs;
    size_t count;
} MepmlImportRunCell;

typedef struct MepmlImportRunRow {
    const MepmlImportRunCell *cells;
    size_t count;
} MepmlImportRunRow;

void mepml_office_item(MepmlOfficeAssembly *state, MepmlImportOutput *out, MepmlImportListItem item,
                        MepmlImportRun *runs, size_t count);
void mepml_office_defer_caption(MepmlOfficeAssembly *state, MepmlImportOutput *out,
                                 MepmlImportRun *runs, size_t count);
// A null office state selects the generic table writer without office formatting.
void mepml_import_run_table(MepmlOfficeAssembly *state, MepmlImportOutput *out, const MepmlImportRunRow *rows,
                            size_t count, int header, const MepmlImportAlignment *alignments,
                            size_t alignment_count, StrView description);

bool mepml_office_bookmarks(MepmlOfficeAssembly *state, MepmlImportOutput *out, const StrMap *props,
                            const StrList *bookmarks);
void mepml_office_footnote(MepmlImportRun *runs, size_t count, Str *out);

#ifdef __cplusplus
}
#endif

#endif
