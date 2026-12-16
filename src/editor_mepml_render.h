#ifndef MEP_EDITOR_MEPML_RENDER_H
#define MEP_EDITOR_MEPML_RENDER_H

// A mepml buffer's render state (C_MIGRATION_PLAN.md Stage 10, editor_mepml
// unit 1): what ed_mepml_scan and its helpers record per row for
// DrawPane and the row walkers to read. The records live in BufferCore
// (editor_buffer_core.h), as IntMaps of `{row, value}` entries (the row
// maps of editor_org_render.h). Records holding strings or lists have
// their own init/free/copy.
//
// Each record's meaning is noted at its BufferCore field.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "editor_mepml.h"
#include "editor_org_render.h"
#include "mepml_doc.h"


#define MEP_MEPML_RENDER_VALUE(T)

// A heading's look as its sheets give it (beyond its size).
typedef struct MepmlHeadingLook {
    MEP_MEPML_RENDER_VALUE(MepmlHeadingLook)
    bool bold, italic;
    int align;  // 0 left, 1 centre, 2 right
    bool underline, strike;
    Str line_hl;  // the decoration's colour, "" for the text's
    Str color_hl;
} MepmlHeadingLook;

// One column of a row of columns: its rows and its share of the width.
typedef struct MepmlColumn {
    int first_row, last_row, percent;
} MepmlColumn;
typedef ARRAY(MepmlColumn) MepmlColumnList;
typedef ARRAY(int) MepmlRowList;

// A row of columns (`\columns(` ... `)`): its rows, its columns', and the
// prose rows inside them (which soft-wrap to their column).
typedef struct MepmlColumnsBlock {
    MEP_MEPML_RENDER_VALUE(MepmlColumnsBlock)
    int start_row, end_row;
    MepmlColumnList columns;
    MepmlRowList prose_rows;
} MepmlColumnsBlock;
typedef ARRAY(MepmlColumnsBlock) MepmlColumnsBlockList;

// Where a row of a laid-out row of columns is drawn (ed_mepml_columns_place).
typedef struct MepmlColumnPlace {
    int x_cols /* default: 0 */, w_cols /* default: 0 */;
    int block_start /* default: 0 */, block_end /* default: 0 */;
    // The row's drawn length (its prose concealed), -1 when not a prose row.
    int drawn_cols /* default: -1 */;
} MepmlColumnPlace;

// A row holding text drawn larger than body size: its largest run's scale,
// valid while the row's text hashes to `text_hash` (editor_mepml_text_hash).
typedef struct MepmlRowScale {
    float scale /* default: 1.0f */;
    uint64_t text_hash /* default: 0 */;
} MepmlRowScale;

// One picture in a table cell.
typedef struct MepmlTableImage {
    MEP_MEPML_RENDER_VALUE(MepmlTableImage)
    Str path;
    int width, height;  // native pixels, 0/0 if unknown
    int col, cols;      // the cell's content box, display columns
} MepmlTableImage;
typedef ARRAY(MepmlTableImage) MepmlTableImageList;

typedef struct MepmlTableImageRow {
    MEP_MEPML_RENDER_VALUE(MepmlTableImageRow)
    MepmlTableImageList cells;
    uint64_t text_hash;
} MepmlTableImageRow;

// Generated content drawn in place of a row (\toc, \bibliography).
typedef struct MepmlVirtualBlock {
    MEP_MEPML_RENDER_VALUE(MepmlVirtualBlock)
    MepmlRenderedLines lines;
    uint64_t text_hash;         // the directive row's text when built
    OrgCardColor wash, border;  // the card behind them: the element's background and border-color
} MepmlVirtualBlock;

// What a folded run of rows reads as (a document header's title line).
typedef struct MepmlFoldSummary {
    MEP_MEPML_RENDER_VALUE(MepmlFoldSummary)
    Str title;
    Str detail;
    float title_scale;   // 1 by default: drawn this much larger than body text
    uint64_t text_hash;  // the fold's first row when built
    Str title_hl;  // "OrgHeadlineLevel1" by default
    bool keep_under_cursor;
} MepmlFoldSummary;

// A set of tabs' strip row (or, `footer`, the rule under its shown tab).
typedef struct MepmlTabRow {
    MEP_MEPML_RENDER_VALUE(MepmlTabRow)
    StrList titles;
    int active;
    int set;
    bool footer;  // the rule under the shown tab, not the strip
} MepmlTabRow;

// A span concealed on a row as DrawPane collapses it: its byte columns
// and the columns it is drawn in.
typedef struct MepmlConcealRun {
    int col_start, col_end, cols;
} MepmlConcealRun;
typedef ARRAY(MepmlConcealRun) MepmlConcealRunList;

// A block (or inline formula) with an alt text, and where that text sits.
typedef struct MepmlAltNote {
    MEP_MEPML_RENDER_VALUE(MepmlAltNote)
    int first, last;          // the block's rows
    int alt_first, alt_last;  // its \alttext()'s rows, -1 when inline or none
    Str text;
    // An inline formula's byte columns (first on `first`, last on `last`); -1 for a block.
    int col_first, col_last;
} MepmlAltNote;
typedef ARRAY(MepmlAltNote) MepmlAltNoteList;

// Row map entries (editor_org_render.h's row maps): the row and the value.
#define MEP_MEPML_ROW_ENTRY(Name, ValueT)                     \
    typedef struct Name {                                     \
        int row;               \
        ValueT value;         \
    } Name;
MEP_MEPML_ROW_ENTRY(MepmlRowIntEntry, int)
MEP_MEPML_ROW_ENTRY(MepmlRowFloatEntry, float)
MEP_MEPML_ROW_ENTRY(MepmlRowFlagEntry, bool)
MEP_MEPML_ROW_ENTRY(MepmlHeadingLookEntry, MepmlHeadingLook)
MEP_MEPML_ROW_ENTRY(MepmlColumnPlaceEntry, MepmlColumnPlace)
MEP_MEPML_ROW_ENTRY(MepmlRowScaleEntry, MepmlRowScale)
MEP_MEPML_ROW_ENTRY(MepmlTableImageRowEntry, MepmlTableImageRow)
MEP_MEPML_ROW_ENTRY(MepmlVirtualBlockEntry, MepmlVirtualBlock)
MEP_MEPML_ROW_ENTRY(MepmlFoldSummaryEntry, MepmlFoldSummary)
MEP_MEPML_ROW_ENTRY(MepmlTabRowEntry, MepmlTabRow)
MEP_MEPML_ROW_ENTRY(MepmlConcealEntry, MepmlConcealRunList)
#undef MEP_MEPML_ROW_ENTRY

struct BufferCore;

void mepml_heading_look_init(MepmlHeadingLook *l);
void mepml_heading_look_free(MepmlHeadingLook *l);
void mepml_heading_look_copy(MepmlHeadingLook *dst, const MepmlHeadingLook *src);
void mepml_columns_block_init(MepmlColumnsBlock *b);
void mepml_columns_block_free(MepmlColumnsBlock *b);
void mepml_columns_block_copy(MepmlColumnsBlock *dst, const MepmlColumnsBlock *src);
void mepml_table_image_init(MepmlTableImage *i);
void mepml_table_image_free(MepmlTableImage *i);
void mepml_table_image_copy(MepmlTableImage *dst, const MepmlTableImage *src);
void mepml_table_image_row_init(MepmlTableImageRow *r);
void mepml_table_image_row_free(MepmlTableImageRow *r);
void mepml_table_image_row_copy(MepmlTableImageRow *dst, const MepmlTableImageRow *src);
void mepml_virtual_block_init(MepmlVirtualBlock *b);
void mepml_virtual_block_free(MepmlVirtualBlock *b);
void mepml_virtual_block_copy(MepmlVirtualBlock *dst, const MepmlVirtualBlock *src);
void mepml_fold_summary_init(MepmlFoldSummary *s);
void mepml_fold_summary_free(MepmlFoldSummary *s);
void mepml_fold_summary_copy(MepmlFoldSummary *dst, const MepmlFoldSummary *src);
void mepml_tab_row_init(MepmlTabRow *r);
void mepml_tab_row_free(MepmlTabRow *r);
void mepml_tab_row_copy(MepmlTabRow *dst, const MepmlTabRow *src);
void mepml_alt_note_init(MepmlAltNote *n);
void mepml_alt_note_free(MepmlAltNote *n);
void mepml_alt_note_copy(MepmlAltNote *dst, const MepmlAltNote *src);

// The entry callbacks (void * for the row maps).
void mepml_row_int_entry_init(void *e);
void mepml_row_plain_entry_free(void *e);  // entries owning nothing
void mepml_row_float_entry_init(void *e);
void mepml_row_flag_entry_init(void *e);
void mepml_heading_look_entry_init(void *e);
void mepml_heading_look_entry_free(void *e);
void mepml_column_place_entry_init(void *e);
void mepml_row_scale_entry_init(void *e);
void mepml_table_image_row_entry_init(void *e);
void mepml_table_image_row_entry_free(void *e);
void mepml_virtual_block_entry_init(void *e);
void mepml_virtual_block_entry_free(void *e);
void mepml_fold_summary_entry_init(void *e);
void mepml_fold_summary_entry_free(void *e);
void mepml_tab_row_entry_init(void *e);
void mepml_tab_row_entry_free(void *e);
void mepml_conceal_entry_init(void *e);
void mepml_conceal_entry_free(void *e);

// A row's text as the records above remember it (`text_hash`): FNV-1a.
uint64_t editor_mepml_text_hash(StrView text);

// BufferCore's share: freed (left empty), and deep-copied into `dst`, whose
// fields are overwritten unfreed (as editor_org_render_buffer_copy).
void editor_mepml_render_buffer_free(struct BufferCore *buf);
void editor_mepml_render_buffer_copy(struct BufferCore *dst, const struct BufferCore *src);

// mepml_row_conceal: appends a run to `row`'s list; sorts every row's
// list (or one row's) by (col_start, col_end, cols).
void editor_mepml_conceal_add(struct BufferCore *buf, int row, int col_start, int col_end, int cols);
void editor_mepml_conceal_sort_all(struct BufferCore *buf);
void editor_mepml_conceal_sort_row(struct BufferCore *buf, int row);
// mepml_alt_notes: appends one (`text` copied).
void editor_mepml_alt_note_add(struct BufferCore *buf, int first, int last, int alt_first, int alt_last, StrView text,
                               int col_first, int col_last);

#undef MEP_MEPML_RENDER_VALUE

#endif
