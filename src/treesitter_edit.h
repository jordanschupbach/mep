#ifndef MEP_TREESITTER_EDIT_H
#define MEP_TREESITTER_EDIT_H

#include "base/str.h"
#include "base/array.h"
#include <tree_sitter/api.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Describe the changed region after trimming the common prefix and suffix. */
TSInputEdit mep_ts_compute_edit(StrView old_text, StrView new_text);

typedef struct MepTsRowRange {
    uint32_t first, last;  /* Inclusive. */
} MepTsRowRange;

typedef ARRAY(MepTsRowRange) MepTsRowRanges;

MepTsRowRanges mep_ts_changed_rows(const TSTree *edited, const TSTree *current, TSInputEdit edit);
void mep_ts_expand_query_rows(MepTsRowRanges *ranges, const TSQuery *query, TSNode root);
size_t mep_ts_merge_rows(MepTsRowRanges *ranges, size_t row_count);
size_t mep_ts_previous_row(TSInputEdit edit, size_t row, size_t previous_count);

#ifdef __cplusplus
}
#endif
#endif
