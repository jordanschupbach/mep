#include "vb_lsp_syntax.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static StrView trim(StrView text) {
    while (text.len && isspace((unsigned char)text.ptr[0])) {
        text.ptr++;
        text.len--;
    }
    while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) text.len--;
    return text;
}

static void collect_diagnostics(const VbLspSource *source, TSNode node, int depth, VbSyntaxDiagnostics *out) {
    if (out->len >= 100 || depth > 500) return;
    if (ts_node_is_missing(node)) {
        TSPoint pos = ts_node_start_point(node);
        VbSyntaxDiagnostic diagnostic = {
            (int)pos.row, (int)pos.column, (int)pos.row, (int)pos.column,
            "missing", str_printf("syntax error: missing %s", ts_node_type(node))
        };
        array_push(out, diagnostic);
        return;
    }
    if (ts_node_is_error(node)) {
        TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
        size_t last = vb_lsp_source_line_count(source) - 1;
        StrView line = vb_lsp_source_line(source, start.row < last ? start.row : last);
        if (end.row > start.row) {
            end.row = start.row;
            end.column = (uint32_t)line.len;
        }
        StrView near = trim(sv_sub(line, start.column, 30));
        Str message = str_from_cstr("syntax error");
        if (near.len) {
            str_append_cstr(&message, " near `");
            str_append(&message, near);
            str_push(&message, '`');
        }
        VbSyntaxDiagnostic diagnostic = {
            (int)start.row, (int)start.column, (int)end.row, (int)end.column, "syntax-error", message
        };
        array_push(out, diagnostic);
        return;
    }
    if (!ts_node_has_error(node)) return;
    uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count && out->len < 100; i++)
        collect_diagnostics(source, ts_node_child(node, i), depth + 1, out);
}

VbSyntaxDiagnostics vb_lsp_syntax_diagnostics(const VbLspSource *source) {
    VbSyntaxDiagnostics out = ARRAY_INIT;
    const TSTree *tree = vb_lsp_source_tree(source);
    if (tree) collect_diagnostics(source, ts_tree_root_node(tree), 0, &out);
    return out;
}

void vb_lsp_syntax_diagnostics_free(VbSyntaxDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; i++) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

static bool block_type(const char *type) {
    static const char *blocks[] = {
        "namespace_block", "class_block", "structure_block", "module_block", "interface_block", "enum_block",
        "method_block", "property_block", "accessor_block", "event_block", "operator_block", "if_block",
        "select_block", "case_clause", "for_block", "for_each_block", "while_block", "do_block", "try_block",
        "using_block", "with_block", "synclock_block", "lambda_expression", "collection_initializer",
        "object_initializer"
    };
    for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
        if (strcmp(blocks[i], type) == 0) return true;
    }
    return false;
}

static void add_fold(VbSyntaxFolds *out, int start, int end, const char *kind) {
    VbSyntaxFold fold = {start, end, kind};
    array_push(out, fold);
}

static void collect_blocks(TSNode node, int depth, VbSyntaxFolds *out) {
    if (depth > 300) return;
    TSPoint a = ts_node_start_point(node), b = ts_node_end_point(node);
    if (b.row <= a.row) return;
    if (block_type(ts_node_type(node))) {
        int end = (int)b.row - (b.column == 0);
        // Keep the closing End statement visible.
        if (end - 1 > (int)a.row) add_fold(out, (int)a.row, end - 1, "");
    }
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; i++) collect_blocks(ts_node_named_child(node, i), depth + 1, out);
}

static bool starts_with_i(StrView text, StrView prefix) {
    return text.len >= prefix.len && vb_lex_iequals(sv_sub(text, 0, prefix.len), prefix);
}

static int compare_folds(const void *left, const void *right) {
    const VbSyntaxFold *a = left, *b = right;
    if (a->start_line != b->start_line) return a->start_line < b->start_line ? -1 : 1;
    return (a->end_line < b->end_line) - (a->end_line > b->end_line);
}

VbSyntaxFolds vb_lsp_syntax_folds(const VbLspSource *source) {
    VbSyntaxFolds out = ARRAY_INIT;
    const TSTree *tree = vb_lsp_source_tree(source);
    if (tree) collect_blocks(ts_tree_root_node(tree), 0, &out);
    ARRAY(int) regions = ARRAY_INIT;
    int run_start = -1;
    size_t count = vb_lsp_source_line_count(source);
    for (size_t i = 0; i <= count; i++) {
        StrView line = trim(vb_lsp_source_line(source, i));
        bool comment = line.len && (line.ptr[0] == '\'' || starts_with_i(line, SV_LIT("REM ")));
        if (comment && run_start < 0) run_start = (int)i;
        if (!comment && run_start >= 0) {
            if ((int)i - 1 > run_start) add_fold(&out, run_start, (int)i - 1, "comment");
            run_start = -1;
        }
        if (starts_with_i(line, SV_LIT("#Region"))) array_push(&regions, (int)i);
        if (starts_with_i(line, SV_LIT("#End Region")) && regions.len)
            add_fold(&out, regions.items[--regions.len], (int)i, "region");
    }
    array_free(&regions);
    if (out.len > 1) qsort(out.items, out.len, sizeof(*out.items), compare_folds);
    return out;
}

Str vb_lsp_format_diagnostic(StrView path, int line, int col, int severity, StrView message, StrView code) {
    const char *level = severity == 1 ? "error" : severity == 2 ? "warning" : severity == 3 ? "info" : "hint";
    Str out = str_from(path);
    str_appendf(&out, ":%d:%d: %s: ", line + 1, col + 1, level);
    str_append(&out, message);
    str_append_cstr(&out, " [");
    str_append(&out, code);
    str_push(&out, ']');
    return out;
}

bool vb_lsp_diagnostic_fails(int severity) {
    return severity == 1 || severity == 2;
}
