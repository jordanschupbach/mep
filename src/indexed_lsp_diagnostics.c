#include "indexed_lsp_diagnostics.h"
#include <stdio.h>
static void syntax(Arena *arena, IndexedStrings lines, IndexedDiagnostics *out, TSNode n, int depth) {
    if (out->len >= 100 || depth > 500) return;
    TSPoint a = ts_node_start_point(n), b = ts_node_end_point(n);
    IndexedDiagnostic d = {.severity = 1, .range = {(int)a.row, (int)a.column, (int)b.row, (int)b.column}};
    if (ts_node_is_missing(n)) {
        d.range.end_line = d.range.line;
        d.range.end_col = d.range.col;
        d.code = SV_LIT("missing");
        StrView what = sv_from_cstr(ts_node_type(n));
        if (indexed_language != INDEXED_ADA) {
            // The grammar inserts a missing ! during recovery for valid closures.
            if (indexed_language == INDEXED_SWIFT && sv_eq_cstr(what, "!")) return;
            if (what.len > 1 && what.ptr[0] == '_') what = sv_tail(what, 1);
            d.message = indexed_concat(arena, SV_LIT("syntax error: missing "), what);
        } else
            d.message =
                indexed_concat(arena, SV_LIT("syntax error: missing '"), sv_from_cstr(ts_node_type(n)), SV_LIT("'"));
        arena_push(arena, out, d);
        return;
    }
    if (!ts_node_has_error(n) && !ts_node_is_error(n)) return;
    uint32_t count = ts_node_child_count(n);
    if (ts_node_is_error(n)) {
        // Prefer a specific error inside a recovery node spanning an entire unit.
        bool nested = false;
        if (indexed_language == INDEXED_ADA && b.row > a.row)
            for (uint32_t i = 0; i < count && !nested; i++) {
                TSNode c = ts_node_child(n, i);
                nested = ts_node_is_error(c) || ts_node_is_missing(c) || ts_node_has_error(c);
            }
        if (!nested) {

            StrView line = lines.items[a.row < lines.len ? a.row : lines.len - 1];
            if (b.row > a.row) {
                d.range.end_line = d.range.line;
                d.range.end_col = (int)line.len;
            }
            d.code = SV_LIT("syntax-error");
            StrView near_text = sv_trim(sv_sub(line, a.column, 30));
            d.message = near_text.len ? indexed_concat(arena, SV_LIT("syntax error near `"), near_text, SV_LIT("`"))
                                      : SV_LIT("syntax error");
            arena_push(arena, out, d);
            return;
        }
    }
    for (uint32_t i = 0; i < count; i++)
        syntax(arena, lines, out, ts_node_child(n, i), depth + 1);
}

IndexedDiagnostics indexed_syntax(Arena *a, IndexedStrings lines, TSTree *tree) {
    IndexedDiagnostics out = {0};
    if (tree) syntax(a, lines, &out, ts_tree_root_node(tree), 0);
    return out;
}
IndexedDiagnostics indexed_compiler_output(Arena *a, StrView source, StrView rest, StrView prefix, int status,
                                           bool *ran) {
    IndexedDiagnostics out = {0};
    StrView line;
    StrView compiler = indexed_language == INDEXED_SWIFT ? SV_LIT("swiftc") : SV_LIT("gnat");
    if (ran) *ran = status == 0 || sv_find(rest, prefix, 0) != SV_NPOS;
    IndexedStrings lines = indexed_lines(a, source);
    while (out.len < 20 && sv_split_next(&rest, '\n', &line)) {
        if (!sv_starts_with(line, prefix)) continue;
        int ln = 0, col = 0, offset = 0;
        char sev[16] = {0};
        if (sscanf(line.ptr + prefix.len, "%d:%d: %15[a-z]:%n", &ln, &col, sev, &offset) != 3 || !offset) continue;
        if (strcmp(sev, "error") && strcmp(sev, "warning")) continue;
        int l = ln<1 ? 0 : ln>(int) lines.len ? (int)lines.len - 1 : ln - 1, c = col > 0 ? col - 1 : 0,
            end = (int)lines.items[l].len;
        IndexedDiagnostic d = {
            .range = {l, c, l, end < c ? c : end}, .severity = !strcmp(sev, "error") ? 1 : 2, .code = compiler};
        d.message = indexed_concat(a, compiler, SV_LIT(": "), sv_trim(sv_tail(line, prefix.len + (size_t)offset)));
        arena_push(a, &out, d);
    }
    return out;
}
