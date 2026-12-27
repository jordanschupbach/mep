#include "treesitter_extract.h"

#include "base/sort.h"
#include "treesitter_row_cache.h"
#include "treesitter_parse_cache.h"
#include "treesitter_structure_queries.h"

#include <string.h>

static void report_code_block(TSNode node, StrView text, TsCodeBlockReportFn *report, void *context) {
    StrView language = {0};
    int first = 0, last = -1;
    uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode child = ts_node_child(node, i);
        const char *type = ts_node_type(child);
        if (strcmp(type, "info") == 0) {
            TSNode lang = ts_node_child_by_field_name(child, "language", 8);
            if (!ts_node_is_null(lang)) {
                uint32_t start = ts_node_start_byte(lang), end = ts_node_end_byte(lang);
                if (start <= end && end <= text.len)
                    language = sv_make(text.ptr + start, end - start);
            }
        } else if (strcmp(type, "code_content") == 0) {
            TSPoint start = ts_node_start_point(child), end = ts_node_end_point(child);
            first = (int)start.row;
            last = (int)(end.column == 0 && end.row > start.row ? end.row - 1 : end.row);
        }
    }
    if (last >= first) report(context, language, first, last);
}

// Whether `node` may have a code block somewhere inside. Its code is on rows
// of its own, so nothing within a single row does; nor do the blocks that hold
// only text (unless the parser was recovering from an error in them). That
// skips the words and markup of the prose, most of the tree.
static bool may_hold_code_block(TSNode node) {
    if (ts_node_start_point(node).row == ts_node_end_point(node).row) return false;
    static const char *const text_blocks[] = {"paragraph", "list", "table", "display_math", "comment", "html_block", "svg_block"};
    const char *type = ts_node_type(node);
    for (size_t i = 0; i < sizeof text_blocks / sizeof *text_blocks; ++i)
        if (strcmp(type, text_blocks[i]) == 0) return ts_node_has_error(node);
    return true;
}

void ts_extract_mepml_code_blocks(TSNode root, StrView text, TsCodeBlockReportFn *report, void *context) {
    TSTreeCursor cursor = ts_tree_cursor_new(root);
    // Code blocks can occur inside containers such as sections and slides.
    for (;;) {
        TSNode node = ts_tree_cursor_current_node(&cursor);
        if (strcmp(ts_node_type(node), "code_block") == 0) {
            report_code_block(node, text, report, context);
        } else if (may_hold_code_block(node) && ts_tree_cursor_goto_first_child(&cursor)) {
            continue;
        }
        while (!ts_tree_cursor_goto_next_sibling(&cursor)) {
            if (!ts_tree_cursor_goto_parent(&cursor)) {
                ts_tree_cursor_delete(&cursor);
                return;
            }
        }
    }
}

void ts_extract_folds(const TSQuery *query, TSNode root, TsFoldReportFn *report, void *context) {
    TSQueryCursor *cursor = ts_query_cursor_new();
    ts_query_cursor_exec(cursor, query, root);
    TSQueryMatch match;
    while (ts_query_cursor_next_match(cursor, &match)) {
        for (uint16_t i = 0; i < match.capture_count; ++i) {
            TSNode node = match.captures[i].node;
            TSPoint start = ts_node_start_point(node);
            TSPoint end = ts_node_end_point(node);
            int last_row = (int)end.row;
            // An exclusive end at the next line's column zero follows the last fold row.
            if (end.column == 0 && last_row > 0) --last_row;
            if (last_row > (int)start.row) report(context, (int)start.row, last_row);
        }
    }
    ts_query_cursor_delete(cursor);
}

typedef struct OutlineSpan {
    uint32_t start;
    uint32_t end;
    TsOutlineEntry entry;
} OutlineSpan;

typedef ARRAY(OutlineSpan) OutlineSpans;

static void append_match(const TSQuery *query, const TSQueryMatch *match, StrView text, OutlineSpans *spans) {
    const StrView definition_prefix = SV_LIT("definition.");
    TSNode definition = {0};
    TSNode name_node = {0};
    StrView kind = {0};
    for (uint16_t i = 0; i < match->capture_count; ++i) {
        const TSQueryCapture *capture = &match->captures[i];
        uint32_t len = 0;
        const char *name = ts_query_capture_name_for_id(query, capture->index, &len);
        StrView label = sv_make(name, len);
        if (sv_eq(label, SV_LIT("name"))) {
            name_node = capture->node;
        } else if (sv_starts_with(label, definition_prefix)) {
            definition = capture->node;
            kind = sv_tail(label, definition_prefix.len);
        }
    }
    if (ts_node_is_null(definition) || ts_node_is_null(name_node)) return;

    uint32_t name_start = ts_node_start_byte(name_node);
    uint32_t name_end = ts_node_end_byte(name_node);
    if (name_end > (uint32_t)text.len) name_end = (uint32_t)text.len;
    if (name_end <= name_start) return;

    TSPoint name_point = ts_node_start_point(name_node);
    OutlineSpan span = {
        .start = ts_node_start_byte(definition),
        .end = ts_node_end_byte(definition),
        .entry = {
            .row = (int)name_point.row,
            .col = (int)name_point.column,
            .start_row = (int)ts_node_start_point(definition).row,
            .end_row = (int)ts_node_end_point(definition).row,
            .name = sv_make(text.ptr + name_start, name_end - name_start),
            .kind = kind,
        },
    };
    array_push(spans, span);
}

static int compare_spans(const void *a, const void *b, void *context) {
    (void)context;
    const OutlineSpan *left = a;
    const OutlineSpan *right = b;
    if (left->start != right->start) return left->start < right->start ? -1 : 1;
    if (left->end != right->end) return left->end < right->end ? -1 : 1;
    return 0;
}

static void report_spans(OutlineSpans *spans, TsOutlineReportFn *report, void *context) {
    sort_like_std(spans->items, spans->len, sizeof *spans->items, compare_spans, NULL);
    ARRAY(uint32_t) ancestors = ARRAY_INIT;
    for (size_t i = 0; i < spans->len;) {
        OutlineSpan span = spans->items[i++];
        while (i < spans->len && span.start == spans->items[i].start && span.end == spans->items[i].end) {
            // A more specific kind (e.g. struct) wins over a generic type on the same node.
            if (sv_eq(span.entry.kind, SV_LIT("type")) && !sv_eq(spans->items[i].entry.kind, SV_LIT("type"))) {
                span = spans->items[i];
            }
            ++i;
        }
        while (ancestors.len && array_last(&ancestors) <= span.start) --ancestors.len;
        span.entry.depth = (int)ancestors.len;
        report(context, &span.entry);
        array_push(&ancestors, span.end);
    }
    array_free(&ancestors);
}

void ts_extract_outline(const TSQuery *query, TSNode root, StrView text, TsQueryMatchFilterFn *accept,
                        TsOutlineReportFn *report, void *context) {
    OutlineSpans spans = ARRAY_INIT;
    TSQueryCursor *cursor = ts_query_cursor_new();
    ts_query_cursor_exec(cursor, query, root);
    TSQueryMatch match;
    while (ts_query_cursor_next_match(cursor, &match)) {
        if (!accept || accept(query, &match, context)) append_match(query, &match, text, &spans);
    }
    ts_query_cursor_delete(cursor);
    report_spans(&spans, report, context);
    array_free(&spans);
}

void ts_collect_highlights(const TSQuery *query, TSNode root, size_t text_len,
                           uint32_t first_row, uint32_t end_row, TsQueryMatchFilterFn *accept,
                           void *context, TsRawHighlights *out) {
    TSQueryCursor *cursor = ts_query_cursor_new();
    // A capture that begins before the window still comes back whole.
    if (first_row > 0 || end_row != UINT32_MAX)
        ts_query_cursor_set_point_range(cursor, (TSPoint){first_row, 0}, (TSPoint){end_row, 0});
    ts_query_cursor_exec(cursor, query, root);
    TSQueryMatch match;
    while (ts_query_cursor_next_match(cursor, &match)) {
        if (accept && !accept(query, &match, context)) continue;
        for (uint16_t i = 0; i < match.capture_count; ++i) {
            const TSQueryCapture *capture = &match.captures[i];
            uint32_t len = 0;
            const char *name = ts_query_capture_name_for_id(query, capture->index, &len);
            // The leading underscore marks captures used only by predicates.
            if (!len || name[0] == '_') continue;
            uint32_t start = ts_node_start_byte(capture->node);
            uint32_t end = ts_node_end_byte(capture->node);
            if (end > (uint32_t)text_len) end = (uint32_t)text_len;
            if (end <= start) continue;
            TSPoint point = ts_node_start_point(capture->node);
            TsRawHighlight span = {
                .start_byte = start,
                .end_byte = end,
                .start_row = point.row,
                .start_col = point.column,
                .pattern = match.pattern_index,
                .capture = sv_make(name, len),
            };
            array_push(out, span);
        }
    }
    ts_query_cursor_delete(cursor);
}

static int compare_highlights(const void *a, const void *b, void *context) {
    (void)context;
    const TsRawHighlight *left = a;
    const TsRawHighlight *right = b;
    uint32_t left_len = left->end_byte - left->start_byte;
    uint32_t right_len = right->end_byte - right->start_byte;
    // Later decorations paint over earlier ones. Emit broad spans first and later patterns last.
    if (left_len != right_len) return left_len > right_len ? -1 : 1;
    if (left->pattern != right->pattern) return left->pattern < right->pattern ? -1 : 1;
    return 0;
}

void ts_collect_markdown_inline(const TSQuery *finder, const TSLanguage *language, const TSQuery *query,
                                TSNode root, StrView text, uint32_t first_row, uint32_t end_row,
                                TsQueryMatchFilterFn *accept, void *context, TsRawHighlights *out) {
    TSQueryCursor *cursor = ts_query_cursor_new();
    if (first_row || end_row != UINT32_MAX)
        ts_query_cursor_set_point_range(cursor, (TSPoint){first_row, 0}, (TSPoint){end_row, 0});
    ts_query_cursor_exec(cursor, finder, root);
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, language);
    TSQueryMatch match;
    while (ts_query_cursor_next_match(cursor, &match)) {
        if (!match.capture_count) continue;
        TSNode node = match.captures[0].node;
        TSRange range = {.start_point = ts_node_start_point(node), .end_point = ts_node_end_point(node),
                         .start_byte = ts_node_start_byte(node), .end_byte = ts_node_end_byte(node)};
        if (range.end_byte <= range.start_byte) continue;
        ts_parser_set_included_ranges(parser, &range, 1);
        TSTree *tree = ts_parser_parse_string(parser, NULL, text.ptr ? text.ptr : "", (uint32_t)text.len);
        if (tree) {
            ts_collect_highlights(query, ts_tree_root_node(tree), text.len, 0, UINT32_MAX, accept, context, out);
            ts_tree_delete(tree);
        }
    }
    ts_parser_delete(parser);
    ts_query_cursor_delete(cursor);
}

typedef struct HighlightFilter {
    StrView text;
} HighlightFilter;

static bool accept_highlight(const TSQuery *query, const TSQueryMatch *match, void *context) {
    const HighlightFilter *filter = context;
    return mep_ts_eval_predicates(query, match, filter->text);
}

const TSQuery *mep_ts_markdown_inline_finder(void) {
    Mutex *mutex = mep_ts_cache_mutex();
    mutex_lock(mutex);
    const TSLanguage *language = ts_highlight_query(SV_LIT("md"))->language();
    const TSQuery *finder = mep_ts_compiled_query(language, "(inline) @inline");
    mutex_unlock(mutex);
    return finder;
}

void mep_ts_collect_highlight_window(TsResolvedHighlight highlight, TSNode root, StrView text,
                                     uint32_t first_row, uint32_t end_row,
                                     TsRawHighlights *out) {
    HighlightFilter filter = {text};
    ts_collect_highlights(highlight.query, root, text.len, first_row, end_row,
                          accept_highlight, &filter, out);
    if (highlight.markdown) {
        const TSQuery *finder = mep_ts_markdown_inline_finder();
        const TsGrammarQuery *entry = ts_markdown_inline_query();
        const TSLanguage *language = entry->language();
        Mutex *mutex = mep_ts_cache_mutex();
        mutex_lock(mutex);
        const TSQuery *query = mep_ts_compiled_query(language, entry->query_source);
        mutex_unlock(mutex);
        // Included ranges keep the inline parser's captures in document coordinates.
        if (finder && query)
            ts_collect_markdown_inline(finder, language, query, root, text, first_row, end_row,
                                       accept_highlight, &filter, out);
    }
    ts_sort_highlights(out);
}

void ts_sort_highlights(TsRawHighlights *spans) {
    sort_stable(spans->items, spans->len, sizeof *spans->items, compare_highlights, NULL);
}

void ts_clip_highlights(const TsRawHighlights *spans, StrView text, TsHighlightReportFn *report, void *context) {
    for (size_t i = 0; i < spans->len; ++i) {
        const TsRawHighlight *span = &spans->items[i];
        size_t pos = span->start_byte;
        uint32_t row = span->start_row;
        uint32_t col = span->start_col;
        while (pos < span->end_byte) {
            const char *newline = memchr(text.ptr + pos, '\n', span->end_byte - pos);
            size_t end = newline ? (size_t)(newline - text.ptr) : span->end_byte;
            report(context, (int)row, (int)col, (int)(col + end - pos), span->capture);
            if (!newline) break;
            pos = end + 1;
            ++row;
            col = 0;
        }
    }
}

void ts_raw_highlights_free(TsRawHighlights *spans) {
    array_free(spans);
}

static TsResolvedHighlight resolve_highlight(StrView filetype, bool compile_query) {
    Mutex *mutex = mep_ts_cache_mutex();
    mutex_lock(mutex);
    TsResolvedHighlight highlight = mep_ts_resolve_highlight(filetype, compile_query);
    mutex_unlock(mutex);
    return highlight;
}

bool mep_ts_has_grammar(StrView filetype) {
    return resolve_highlight(filetype, false).language != NULL;
}

static void append_highlight(void *context, int row, int start, int end, StrView capture) {
    MepTsHighlightSpans *spans = context;
    MepTsHighlightSpan span = {row, start, end, capture};
    array_push(spans, span);
}

MepTsHighlightSpans mep_ts_highlight(StrView filetype, StrView text, StrView key) {
    MepTsHighlightSpans out = ARRAY_INIT;
    TsResolvedHighlight highlight = resolve_highlight(filetype, true);
    if (!highlight.query) return out;
    const TSTree *tree = mep_ts_shared_parse(key.len ? key : filetype, highlight.language, text);
    if (!tree) return out;
    TsRawHighlights raw = ARRAY_INIT;
    mep_ts_collect_highlight_window(highlight, ts_tree_root_node(tree), text, 0, UINT32_MAX, &raw);
    ts_clip_highlights(&raw, text, append_highlight, &out);
    ts_raw_highlights_free(&raw);
    return out;
}

void mep_ts_highlight_spans_free(MepTsHighlightSpans *spans) {
    array_free(spans);
}

void mep_ts_mepml_code_blocks(StrView text, StrView key, TsCodeBlockReportFn *report, void *context) {
    const TsGrammarQuery *entry = ts_highlight_query(SV_LIT("mepml"));
    if (!key.len) key = SV_LIT("mepml");
    const TSTree *tree = mep_ts_shared_parse(key, entry->language(), text);
    if (tree) ts_extract_mepml_code_blocks(ts_tree_root_node(tree), text, report, context);
}

static const TSTree *parse_for_query(const TsGrammarQuery *entry, StrView key, StrView text,
                                     const TSQuery **query) {
    if (!entry) return NULL;
    const TSLanguage *language = entry->language();
    Mutex *mutex = mep_ts_cache_mutex();
    mutex_lock(mutex);
    *query = mep_ts_compiled_query(language, entry->query_source);
    mutex_unlock(mutex);
    return *query ? mep_ts_shared_parse(key, language, text) : NULL;
}

void mep_ts_fold_ranges(StrView filetype, StrView text, TsFoldReportFn *report, void *context) {
    const TSQuery *query = NULL;
    const TSTree *tree = parse_for_query(ts_fold_query(filetype), filetype, text, &query);
    if (tree) ts_extract_folds(query, ts_tree_root_node(tree), report, context);
}

typedef struct OutlineReport {
    HighlightFilter filter;
    TsOutlineReportFn *report;
    void *context;
} OutlineReport;

static bool accept_outline(const TSQuery *query, const TSQueryMatch *match, void *context) {
    OutlineReport *output = context;
    return accept_highlight(query, match, &output->filter);
}

static void report_outline(void *context, const TsOutlineEntry *entry) {
    OutlineReport *output = context;
    output->report(output->context, entry);
}

void mep_ts_outline(StrView filetype, StrView text,
                    TsOutlineReportFn *report, void *context) {
    const TSQuery *query = NULL;
    const TSTree *tree = parse_for_query(ts_structure_query(filetype), filetype, text, &query);
    if (tree) {
        OutlineReport output = {{text}, report, context};
        ts_extract_outline(query, ts_tree_root_node(tree), text, accept_outline, report_outline, &output);
    }
}

static void append_code_block(void *context, StrView language, int first, int last) {
    MepTsCodeBlocks *blocks = context;
    MepTsCodeBlock block = {language, first, last};
    array_push(blocks, block);
}

MepTsCodeBlocks mep_ts_code_blocks_collect(StrView text, StrView key) {
    MepTsCodeBlocks blocks = ARRAY_INIT;
    mep_ts_mepml_code_blocks(text, key, append_code_block, &blocks);
    return blocks;
}

static void append_fold(void *context, int start, int end) {
    MepTsFoldRanges *ranges = context;
    MepTsFoldRange range = {start, end};
    array_push(ranges, range);
}

MepTsFoldRanges mep_ts_fold_ranges_collect(StrView filetype, StrView text) {
    MepTsFoldRanges ranges = ARRAY_INIT;
    mep_ts_fold_ranges(filetype, text, append_fold, &ranges);
    return ranges;
}

static void append_outline(void *context, const TsOutlineEntry *entry) {
    MepTsOutline *outline = context;
    array_push(outline, *entry);
}

MepTsOutline mep_ts_outline_collect(StrView filetype, StrView text) {
    MepTsOutline outline = ARRAY_INIT;
    mep_ts_outline(filetype, text, append_outline, &outline);
    return outline;
}

void mep_ts_code_blocks_free(MepTsCodeBlocks *blocks) { array_free(blocks); }
void mep_ts_fold_ranges_free(MepTsFoldRanges *ranges) { array_free(ranges); }
void mep_ts_outline_free(MepTsOutline *outline) { array_free(outline); }
