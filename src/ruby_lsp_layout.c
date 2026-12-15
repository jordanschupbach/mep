#include "ruby_lsp_layout.h"

#include "base/mem.h"
#include "ruby_format.h"

#include <stdlib.h>
#include <string.h>

static bool one_of(const char *type, const char *const *types, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(type, types[i]) == 0) return true;
    }
    return false;
}

typedef struct {
    const StrView *lines;
    size_t count;
    bool *starts;
    RubyFoldRanges result;
} FoldScan;

static void fold_node(FoldScan *scan, TSNode node) {
    static const char *const types[] = {
        "module", "class", "singleton_class", "method", "singleton_method", "do_block", "block", "if", "unless",
        "case", "case_match", "while", "until", "for", "begin", "hash", "array", "argument_list", "heredoc_body",
        "lambda", "when", "elsif", "else", "rescue", "ensure", "string_array", "symbol_array",
    };
    static const char *const clauses[] = {"when", "elsif", "else", "rescue", "ensure"};
    uint32_t start = ts_node_start_point(node).row, end = ts_node_end_point(node).row;
    const char *type = ts_node_type(node);
    if (end > start && end < scan->count && one_of(type, types, sizeof(types) / sizeof(types[0]))) {
        int last = (int)end;
        StrView line = sv_trim(scan->lines[end]);
        if (strcmp(type, "heredoc_body") != 0 && line.len &&
            (sv_starts_with(line, SV_LIT("end")) || line.ptr[0] == '}' || line.ptr[0] == ']' || line.ptr[0] == ')')) --last;
        if (one_of(type, clauses, sizeof(clauses) / sizeof(clauses[0]))) {
            TSNode next = ts_node_next_named_sibling(node);
            if (!ts_node_is_null(next)) {
                int limit = (int)ts_node_start_point(next).row - 1;
                if (last > limit) last = limit;
            }
        }
        if (last > (int)start && !scan->starts[start]) {
            RubyFoldRange fold = {(int)start, last, false};
            array_push(&scan->result, fold);
            scan->starts[start] = true;
        }
    }
    uint32_t children = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < children; ++i) fold_node(scan, ts_node_named_child(node, i));
}

static int fold_order(const void *a, const void *b) {
    int left = ((const RubyFoldRange *)a)->start, right = ((const RubyFoldRange *)b)->start;
    return (left > right) - (left < right);
}

RubyFoldRanges ruby_lsp_fold_ranges(TSNode root, const StrView *lines, size_t count) {
    FoldScan scan = {.lines = lines, .count = count, .starts = xcalloc(count, sizeof(bool))};
    if (!ts_node_is_null(root)) fold_node(&scan, root);
    size_t run = 0;
    for (size_t i = 0; i < count; ++i) {
        if (sv_starts_with(sv_trim(lines[i]), SV_LIT("#"))) {
            ++run;
            continue;
        }
        if (run > 1 && !scan.starts[i - run]) {
            RubyFoldRange fold = {(int)(i - run), (int)(i - 1), true};
            array_push(&scan.result, fold);
        }
        run = 0;
    }
    if (run > 1 && !scan.starts[count - run]) {
        RubyFoldRange fold = {(int)(count - run), (int)(count - 1), true};
        array_push(&scan.result, fold);
    }
    if (scan.result.len > 1) qsort(scan.result.items, scan.result.len, sizeof(*scan.result.items), fold_order);
    free(scan.starts);
    return scan.result;
}

void ruby_lsp_fold_ranges_free(RubyFoldRanges *folds) { array_free(folds); }

typedef ARRAY(StrView) LineViews;

static LineViews split_lines(StrView text) {
    LineViews result = {0};
    size_t start = 0;
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] != '\n') continue;
        array_push(&result, sv_sub(text, start, i - start));
        start = i + 1;
    }
    array_push(&result, sv_tail(text, start));
    return result;
}

static RubyFormatEdit line_edit(const StrView *old, size_t count, const LineViews *updated) {
    size_t first = 0;
    while (first < count && first < updated->len && sv_eq(old[first], updated->items[first])) ++first;
    size_t suffix = 0;
    while (suffix < count - first && suffix < updated->len - first &&
           sv_eq(old[count - suffix - 1], updated->items[updated->len - suffix - 1])) ++suffix;
    RubyFormatEdit edit = {.changed = true, .line = (int)first};
    if (first == count) {
        edit.line = edit.end_line = count ? (int)(count - 1) : 0;
        edit.col = edit.end_col = count ? (int)old[count - 1].len : 0;
        for (size_t i = first; i < updated->len; ++i) {
            if (count || i) str_push(&edit.text, '\n');
            str_append(&edit.text, updated->items[i]);
        }
    } else if (!suffix) {
        edit.end_line = (int)(count - 1);
        edit.end_col = (int)old[count - 1].len;
        for (size_t i = first; i < updated->len; ++i) {
            if (i > first) str_push(&edit.text, '\n');
            str_append(&edit.text, updated->items[i]);
        }
    } else {
        edit.end_line = (int)(count - suffix);
        for (size_t i = first; i < updated->len - suffix; ++i) {
            str_append(&edit.text, updated->items[i]);
            str_push(&edit.text, '\n');
        }
    }
    return edit;
}

RubyFormatEdit ruby_lsp_format_edit(const StrView *lines, size_t count, int width, Str *error) {
    Str source = {0};
    for (size_t i = 0; i < count; ++i) {
        if (i) str_push(&source, '\n');
        str_append(&source, lines[i]);
    }
    RubyFormatOptions options = {width > 0 ? width : 100, 2};
    RubyFormatResult formatted = ruby_format(str_view(&source), &options);
    RubyFormatEdit edit = {0};
    if (!formatted.ok) {
        str_clear(error);
        if (formatted.error_line > 0) str_appendf(error, "line %d: ", formatted.error_line);
        str_append(error, str_view(&formatted.error));
    } else if (!sv_eq(str_view(&source), str_view(&formatted.text))) {
        LineViews updated = split_lines(str_view(&formatted.text));
        edit = line_edit(lines, count, &updated);
        array_free(&updated);
    }
    str_free(&source);
    str_free(&formatted.text);
    str_free(&formatted.error);
    return edit;
}
