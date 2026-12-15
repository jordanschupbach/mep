#include "ruby_lsp_diagnostic.h"

#include "base/fs.h"

typedef struct {
    StrView source;
    const StrView *lines;
    size_t count, end;
    RubySourceDiagnostics diagnostics;
} SyntaxScan;

static RubySourceRange source_range(TSNode node) {
    TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
    return (RubySourceRange){(int)start.row, (int)start.column, (int)end.row, (int)end.column};
}

static bool block_opener(StrView text) {
    static const char *const words[] = {"class", "module", "def", "do", "if", "unless", "while", "until",
                                         "case", "begin", "for"};
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        if (sv_eq_cstr(text, words[i])) return true;
    }
    return false;
}

static void syntax_error(SyntaxScan *scan, TSNode node) {
    RubySourceDiagnostic item = {.range = source_range(node), .code = "syntax-error", .severity = 1};
    if (ts_node_is_missing(node)) {
        str_appendf(&item.message, "syntax error: missing `%s`", ts_node_type(node));
    } else {
        TSNode first = node;
        while (ts_node_child_count(first)) first = ts_node_child(first, 0);
        uint32_t start = ts_node_start_byte(first), end = ts_node_end_byte(first);
        StrView token = sv_sub(scan->source, start, end - start);
        size_t newline = sv_find_char(token, '\n', 0);
        if (newline != SV_NPOS) token.len = newline;
        if (item.range.end_line > item.range.line) {
            item.range = source_range(first);
            if (item.range.end_line > item.range.line) {
                item.range.end_line = item.range.line;
                size_t row = (size_t)item.range.line;
                if (row < scan->count) item.range.end_col = (int)scan->lines[row].len;
            }
        }
        if (!token.len) {
            str_append_cstr(&item.message, "syntax error");
        } else if (block_opener(token) && ts_node_end_byte(node) >= scan->end) {
            str_append_cstr(&item.message, "syntax error: `");
            str_append(&item.message, token);
            str_append_cstr(&item.message, "` without a matching `end`");
        } else {
            str_append_cstr(&item.message, "syntax error, unexpected `");
            str_append(&item.message, sv_sub(token, 0, token.len > 20 ? 20 : token.len));
            if (token.len > 20) str_append_cstr(&item.message, "...");
            str_push(&item.message, '`');
        }
    }
    array_push(&scan->diagnostics, item);
}

static void scan_syntax(SyntaxScan *scan, TSNode node) {
    if (scan->diagnostics.len >= 50) return;
    if (ts_node_is_missing(node) || ts_node_is_error(node)) {
        syntax_error(scan, node);
        return;
    }
    if (!ts_node_has_error(node)) return;
    uint32_t count = ts_node_child_count(node);
    for (uint32_t i = 0; i < count; ++i) scan_syntax(scan, ts_node_child(node, i));
}

static bool relative_file_exists(StrView parent, StrView name) {
    static const char *const extensions[] = {"", ".rb", ".so", ".bundle", ".dll"};
    Str path = path_join(parent, name);
    path_lexically_normal(&path);
    size_t base = path.len;
    bool found = false;
    for (size_t i = 0; i < sizeof(extensions) / sizeof(extensions[0]) && !found; ++i) {
        str_truncate(&path, base);
        str_append_cstr(&path, extensions[i]);
        found = fs_is_file(str_cstr(&path));
    }
    str_free(&path);
    return found;
}

RubySourceDiagnostics ruby_lsp_diagnose(TSNode root, StrView source, const StrView *lines, size_t count,
                                       StrView path, const RubyRequireView *requirements, size_t require_count) {
    SyntaxScan scan = {.source = source, .lines = lines, .count = count, .end = sv_trim_right(source).len};
    if (!ts_node_is_null(root)) scan_syntax(&scan, root);
    if (path.len) {
        StrView parent, filename;
        path_split_parent(path, &parent, &filename);
        for (size_t i = 0; i < require_count; ++i) {
            const RubyRequireView *item = &requirements[i];
            if (!item->relative || item->conditional || relative_file_exists(parent, item->name)) continue;
            RubySourceDiagnostic warning = {.range = item->range, .code = "missing-require", .severity = 2};
            str_append_cstr(&warning.message, "cannot find `");
            str_append(&warning.message, item->name);
            str_append_cstr(&warning.message, "` relative to this file");
            array_push(&scan.diagnostics, warning);
        }
    }
    return scan.diagnostics;
}

void ruby_lsp_diagnostics_free(RubySourceDiagnostics *diagnostics) {
    for (size_t i = 0; i < diagnostics->len; ++i) str_free(&diagnostics->items[i].message);
    array_free(diagnostics);
}

Str ruby_lsp_diagnostic_label(StrView path, RubySourceRange range, int severity, StrView message, StrView code) {
    const char *label = severity == 1 ? "error" : severity == 2 ? "warning" : severity == 3 ? "info" : "hint";
    Str result = str_from(path);
    str_appendf(&result, ":%lld:%lld: %s: ", (long long)range.line + 1, (long long)range.col + 1, label);
    str_append(&result, message);
    str_append_cstr(&result, " [");
    str_append(&result, code);
    str_push(&result, ']');
    return result;
}
