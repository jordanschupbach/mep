#include "indexed_lsp_text.h"
IndexedEdits indexed_format_edits(Arena *a, StrView source, StrView path, int indent, int first, int last, Str *error) {
    IndexedEdits edits = {0};
    int line = 0;
    Str message = {0};
    Str text = indexed_formatter.text(source, path, indent, &line, &message);
    if (message.len) {
        if (line > 0) str_appendf(error, "line %d: ", line);
        str_append(error, str_view(&message));
        str_free(&message);
        str_free(&text);
        return edits;
    }
    str_free(&message);
    IndexedStrings out = indexed_lines(a, indexed_take(a, &text)), lines = indexed_lines(a, source);
    if (indexed_language == INDEXED_DART && out.len > 1 && !out.items[out.len - 1].len &&
        lines.items[lines.len - 1].len)
        out.len--;
    for (size_t i = 0; i < lines.len && i < out.len; i++) {
        if (first >= 0 && ((int)i < first || (int)i > last)) continue;
        if (sv_eq(lines.items[i], out.items[i])) continue;
        IndexedEdit e = {{(int)i, 0, (int)i, (int)lines.items[i].len}, out.items[i]};
        arena_push(a, &edits, e);
    }
    if (first >= 0) return edits;
    int end = (int)lines.len - 1, col = (int)lines.items[end].len;
    if (out.len < lines.len) {
        int keep = (int)out.len - 1;
        IndexedEdit e = {{keep, (int)out.items[keep].len, end, col}, SV_LIT("")};
        arena_push(a, &edits, e);
    } else if (out.len > lines.len) {
        Str tail = {0};
        for (size_t i = lines.len; i < out.len; i++) {
            str_push(&tail, '\n');
            str_append(&tail, out.items[i]);
        }
        IndexedEdit e = {{end, col, end, col}, indexed_take(a, &tail)};
        arena_push(a, &edits, e);
    }
    return edits;
}
