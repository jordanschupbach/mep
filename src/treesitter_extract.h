#ifndef MEP_TREESITTER_EXTRACT_H
#define MEP_TREESITTER_EXTRACT_H

#include "base/array.h"
#include "base/str.h"
#include "treesitter_predicates.h"
#include "treesitter_queries.h"

#include <tree_sitter/api.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void TsCodeBlockReportFn(void *context, StrView language, int first_row, int last_row);

/** @brief Reports mepml code block bodies in document order. Language borrows the source. */
void ts_extract_mepml_code_blocks(TSNode root, StrView text, TsCodeBlockReportFn *report, void *context);

typedef void TsFoldReportFn(void *context, int start_row, int end_row);

/** @brief Reports multi-line folds in query capture order. */
void ts_extract_folds(const TSQuery *query, TSNode root, TsFoldReportFn *report, void *context);

typedef bool TsQueryMatchFilterFn(const TSQuery *query, const TSQueryMatch *match, void *context);

typedef struct TsOutlineEntry {
    int row;
    int col;
    int start_row;
    int end_row;
    int depth;
    StrView name;
    StrView kind;
} TsOutlineEntry;

typedef void TsOutlineReportFn(void *context, const TsOutlineEntry *entry);

/** @brief Reports deduplicated outline entries in document order. Names and kinds borrow the source and query. */
void ts_extract_outline(const TSQuery *query, TSNode root, StrView text, TsQueryMatchFilterFn *accept,
                        TsOutlineReportFn *report, void *context);

typedef struct TsRawHighlight {
    uint32_t start_byte;
    uint32_t end_byte;
    uint32_t start_row;
    uint32_t start_col;
    uint32_t pattern;
    StrView capture;
} TsRawHighlight;

typedef ARRAY(TsRawHighlight) TsRawHighlights;

typedef void TsHighlightReportFn(void *context, int row, int start_col, int end_col, StrView capture);

/** @brief Appends query captures intersecting the row window. Capture names borrow the compiled query. */
void ts_collect_highlights(const TSQuery *query, TSNode root, size_t text_len,
                           uint32_t first_row, uint32_t end_row, TsQueryMatchFilterFn *accept,
                           void *context, TsRawHighlights *out);
/** @brief Parses and highlights Markdown inline regions intersecting the row window. */
void ts_collect_markdown_inline(const TSQuery *finder, const TSLanguage *language, const TSQuery *query,
                                TSNode root, StrView text, uint32_t first_row, uint32_t end_row,
                                TsQueryMatchFilterFn *accept, void *context, TsRawHighlights *out);
/** @brief Collects sorted captures for the requested rows, including Markdown's inline layer. */
void mep_ts_collect_highlight_window(TsResolvedHighlight highlight, TSNode root, StrView text,
                                     uint32_t first_row, uint32_t end_row,
                                     TsRawHighlights *out);
const TSQuery *mep_ts_markdown_inline_finder(void);
/** @brief Orders wide captures before narrow ones, with later patterns winning ties. */
void ts_sort_highlights(TsRawHighlights *spans);
/** @brief Reports the ordered captures split into byte-column ranges within lines. */
void ts_clip_highlights(const TsRawHighlights *spans, StrView text, TsHighlightReportFn *report, void *context);
void ts_raw_highlights_free(TsRawHighlights *spans);

typedef struct MepTsHighlightSpan {
    int row, col_start, col_end;
    StrView capture;
} MepTsHighlightSpan;

typedef ARRAY(MepTsHighlightSpan) MepTsHighlightSpans;

/* Capture names borrow the process-lifetime queries. Free the array with array_free. */
MepTsHighlightSpans mep_ts_highlight(StrView filetype, StrView text, StrView key);
void mep_ts_highlight_spans_free(MepTsHighlightSpans *spans);
bool mep_ts_has_grammar(StrView filetype);

/* Resolve the query and reuse the shared incremental parse before reporting. */
void mep_ts_mepml_code_blocks(StrView text, StrView key, TsCodeBlockReportFn *report, void *context);
void mep_ts_fold_ranges(StrView filetype, StrView text, TsFoldReportFn *report, void *context);
void mep_ts_outline(StrView filetype, StrView text,
                    TsOutlineReportFn *report, void *context);

typedef struct MepTsCodeBlock {
    StrView language;
    int first_row, last_row;
} MepTsCodeBlock;

typedef struct MepTsFoldRange {
    int start_row, end_row;
} MepTsFoldRange;

typedef ARRAY(MepTsCodeBlock) MepTsCodeBlocks;
typedef ARRAY(MepTsFoldRange) MepTsFoldRanges;
typedef ARRAY(TsOutlineEntry) MepTsOutline;

/* Array elements containing views borrow the input text or the query. */
MepTsCodeBlocks mep_ts_code_blocks_collect(StrView text, StrView key);
MepTsFoldRanges mep_ts_fold_ranges_collect(StrView filetype, StrView text);
MepTsOutline mep_ts_outline_collect(StrView filetype, StrView text);
void mep_ts_code_blocks_free(MepTsCodeBlocks *blocks);
void mep_ts_fold_ranges_free(MepTsFoldRanges *ranges);
void mep_ts_outline_free(MepTsOutline *outline);

#ifdef __cplusplus
}
#endif
#endif
