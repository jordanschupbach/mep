#ifndef MEP_EDITOR_MEPML_RENDER_H
#define MEP_EDITOR_MEPML_RENDER_H

// A mepml buffer's render state (C_MIGRATION_PLAN.md Stage 10, editor_mepml
// unit 1): what Editor::MepmlScan and its helpers record per row for
// DrawPane and the row walkers to read. The records live in BufferCore
// (editor_buffer_core.h), as IntMaps of `{row, value}` entries (the row
// maps of editor_org_render.h), so C++ reads them through
// editor_org_render_cxx::RowMapField as it read the unordered_maps they
// replace. Records holding strings or lists have C++ value semantics
// (their own init/free/copy) -- pattern 2.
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

#ifdef __cplusplus
#include <cstring>

#include "base/cxx_fields.h"
#define MEP_MEPML_RENDER_FIELD(cxx, c) cxx
#define MEP_MEPML_RENDER_DEFAULT(value) = value
#define MEP_MEPML_RENDER_VALUE(T) \
    T();                          \
    ~T();                         \
    T(const T &other);            \
    T &operator=(const T &other); \
    T(T &&other) noexcept;        \
    T &operator=(T &&other) noexcept;
#else
#define MEP_MEPML_RENDER_FIELD(cxx, c) c
#define MEP_MEPML_RENDER_DEFAULT(value)
#define MEP_MEPML_RENDER_VALUE(T)
#endif

// A heading's look as its sheets give it (beyond its size).
typedef struct MepmlHeadingLook {
    MEP_MEPML_RENDER_VALUE(MepmlHeadingLook)
    bool bold, italic;
    int align;  // 0 left, 1 centre, 2 right
    bool underline, strike;
    MEP_MEPML_RENDER_FIELD(mep_cxx::StrField, Str) line_hl;  // the decoration's colour, "" for the text's
    MEP_MEPML_RENDER_FIELD(mep_cxx::StrField, Str) color_hl;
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
#ifdef __cplusplus
    using Column = MepmlColumn;
#endif
    int start_row, end_row;
    MEP_MEPML_RENDER_FIELD(mep_cxx::ListField<MepmlColumn>, MepmlColumnList) columns;
    MEP_MEPML_RENDER_FIELD(mep_cxx::ListField<int>, MepmlRowList) prose_rows;
} MepmlColumnsBlock;
typedef ARRAY(MepmlColumnsBlock) MepmlColumnsBlockList;

// Where a row of a laid-out row of columns is drawn (Editor::MepmlColumnsPlace).
typedef struct MepmlColumnPlace {
    int x_cols MEP_MEPML_RENDER_DEFAULT(0), w_cols MEP_MEPML_RENDER_DEFAULT(0);
    int block_start MEP_MEPML_RENDER_DEFAULT(0), block_end MEP_MEPML_RENDER_DEFAULT(0);
    // The row's drawn length (its prose concealed), -1 when not a prose row.
    int drawn_cols MEP_MEPML_RENDER_DEFAULT(-1);
} MepmlColumnPlace;

// A row holding text drawn larger than body size: its largest run's scale,
// valid while the row's text hashes to `text_hash` (editor_mepml_text_hash).
typedef struct MepmlRowScale {
    float scale MEP_MEPML_RENDER_DEFAULT(1.0f);
    uint64_t text_hash MEP_MEPML_RENDER_DEFAULT(0);
} MepmlRowScale;

// One picture in a table cell.
typedef struct MepmlTableImage {
    MEP_MEPML_RENDER_VALUE(MepmlTableImage)
    MEP_MEPML_RENDER_FIELD(mep_cxx::StrField, Str) path;
    int width, height;  // native pixels, 0/0 if unknown
    int col, cols;      // the cell's content box, display columns
} MepmlTableImage;
typedef ARRAY(MepmlTableImage) MepmlTableImageList;

typedef struct MepmlTableImageRow {
    MEP_MEPML_RENDER_VALUE(MepmlTableImageRow)
    MEP_MEPML_RENDER_FIELD(mep_cxx::ListField<MepmlTableImage>, MepmlTableImageList) cells;
    uint64_t text_hash;
} MepmlTableImageRow;

// Generated content drawn in place of a row (\toc, \bibliography).
typedef struct MepmlVirtualBlock {
    MEP_MEPML_RENDER_VALUE(MepmlVirtualBlock)
    MEP_MEPML_RENDER_FIELD(editor_org_render_cxx::StyledLinesField, MepmlRenderedLines) lines;
    uint64_t text_hash;         // the directive row's text when built
    OrgCardColor wash, border;  // the card behind them: the element's background and border-color
} MepmlVirtualBlock;

// What a folded run of rows reads as (a document header's title line).
typedef struct MepmlFoldSummary {
    MEP_MEPML_RENDER_VALUE(MepmlFoldSummary)
    MEP_MEPML_RENDER_FIELD(mep_cxx::StrField, Str) title;
    MEP_MEPML_RENDER_FIELD(mep_cxx::StrField, Str) detail;
    float title_scale;   // 1 by default: drawn this much larger than body text
    uint64_t text_hash;  // the fold's first row when built
    MEP_MEPML_RENDER_FIELD(mep_cxx::StrField, Str) title_hl;  // "OrgHeadlineLevel1" by default
    bool keep_under_cursor;
} MepmlFoldSummary;

// A set of tabs' strip row (or, `footer`, the rule under its shown tab).
typedef struct MepmlTabRow {
    MEP_MEPML_RENDER_VALUE(MepmlTabRow)
    MEP_MEPML_RENDER_FIELD(mep_cxx::StrListField, StrList) titles;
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
    MEP_MEPML_RENDER_FIELD(mep_cxx::StrField, Str) text;
    // An inline formula's byte columns (first on `first`, last on `last`); -1 for a block.
    int col_first, col_last;
} MepmlAltNote;
typedef ARRAY(MepmlAltNote) MepmlAltNoteList;

// Row map entries (editor_org_render.h's row maps): the row and the value.
#define MEP_MEPML_ROW_ENTRY(Name, ValueT)                     \
    typedef struct Name {                                     \
        int MEP_MEPML_RENDER_FIELD(first, row);               \
        ValueT MEP_MEPML_RENDER_FIELD(second, value);         \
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
MEP_MEPML_ROW_ENTRY(MepmlConcealEntry, MEP_MEPML_RENDER_FIELD(mep_cxx::ListField<MepmlConcealRun>, MepmlConcealRunList))
#undef MEP_MEPML_ROW_ENTRY

struct BufferCore;

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

#define MEP_MEPML_RENDER_VALUE_DEF(T, prefix)                                             \
    inline T::T() { prefix##_init(this); }                                                \
    inline T::~T() { prefix##_free(this); }                                               \
    inline T::T(const T &other) : T() { prefix##_copy(this, &other); }                    \
    inline T &T::operator=(const T &other) {                                              \
        if (this != &other) prefix##_copy(this, &other);                                  \
        return *this;                                                                     \
    }                                                                                     \
    inline T::T(T &&other) noexcept {                                                     \
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&other), sizeof(T)); \
        prefix##_init(&other);                                                            \
    }                                                                                     \
    inline T &T::operator=(T &&other) noexcept {                                          \
        if (this != &other) {                                                             \
            prefix##_free(this);                                                          \
            std::memcpy(static_cast<void *>(this), static_cast<const void *>(&other), sizeof(T)); \
            prefix##_init(&other);                                                        \
        }                                                                                 \
        return *this;                                                                     \
    }
MEP_MEPML_RENDER_VALUE_DEF(MepmlHeadingLook, mepml_heading_look)
MEP_MEPML_RENDER_VALUE_DEF(MepmlColumnsBlock, mepml_columns_block)
MEP_MEPML_RENDER_VALUE_DEF(MepmlTableImage, mepml_table_image)
MEP_MEPML_RENDER_VALUE_DEF(MepmlTableImageRow, mepml_table_image_row)
MEP_MEPML_RENDER_VALUE_DEF(MepmlVirtualBlock, mepml_virtual_block)
MEP_MEPML_RENDER_VALUE_DEF(MepmlFoldSummary, mepml_fold_summary)
MEP_MEPML_RENDER_VALUE_DEF(MepmlTabRow, mepml_tab_row)
MEP_MEPML_RENDER_VALUE_DEF(MepmlAltNote, mepml_alt_note)
#undef MEP_MEPML_RENDER_VALUE_DEF

namespace editor_org_render_cxx {
#define MEP_MEPML_ROW_OPS(E, init_fn, free_fn)       \
    template <> struct RowEntryOps<E> {              \
        static void init(void *e) { init_fn(e); }    \
        static void free(void *e) { free_fn(e); }    \
    };
MEP_MEPML_ROW_OPS(MepmlRowIntEntry, mepml_row_int_entry_init, mepml_row_plain_entry_free)
MEP_MEPML_ROW_OPS(MepmlRowFloatEntry, mepml_row_float_entry_init, mepml_row_plain_entry_free)
MEP_MEPML_ROW_OPS(MepmlRowFlagEntry, mepml_row_flag_entry_init, mepml_row_plain_entry_free)
MEP_MEPML_ROW_OPS(MepmlHeadingLookEntry, mepml_heading_look_entry_init, mepml_heading_look_entry_free)
MEP_MEPML_ROW_OPS(MepmlColumnPlaceEntry, mepml_column_place_entry_init, mepml_row_plain_entry_free)
MEP_MEPML_ROW_OPS(MepmlRowScaleEntry, mepml_row_scale_entry_init, mepml_row_plain_entry_free)
MEP_MEPML_ROW_OPS(MepmlTableImageRowEntry, mepml_table_image_row_entry_init, mepml_table_image_row_entry_free)
MEP_MEPML_ROW_OPS(MepmlVirtualBlockEntry, mepml_virtual_block_entry_init, mepml_virtual_block_entry_free)
MEP_MEPML_ROW_OPS(MepmlFoldSummaryEntry, mepml_fold_summary_entry_init, mepml_fold_summary_entry_free)
MEP_MEPML_ROW_OPS(MepmlTabRowEntry, mepml_tab_row_entry_init, mepml_tab_row_entry_free)
MEP_MEPML_ROW_OPS(MepmlConcealEntry, mepml_conceal_entry_init, mepml_conceal_entry_free)
#undef MEP_MEPML_ROW_OPS

// A set of rows (an IntMap of flag entries), read like std::unordered_set<int>.
struct RowSetField : RowMapField<MepmlRowFlagEntry> {
    void insert(int row) { (*this)[row] = true; }
};
}  // namespace editor_org_render_cxx

static_assert(sizeof(mep_cxx::ListField<MepmlColumn>) == sizeof(MepmlColumnList), "column list layout");
static_assert(sizeof(mep_cxx::ListField<MepmlTableImage>) == sizeof(MepmlTableImageList), "image list layout");
static_assert(sizeof(mep_cxx::ListField<MepmlConcealRun>) == sizeof(MepmlConcealRunList), "conceal list layout");
#endif

#undef MEP_MEPML_RENDER_FIELD
#undef MEP_MEPML_RENDER_DEFAULT
#undef MEP_MEPML_RENDER_VALUE

#endif
