#include "swift_lsp_internal.h"
#include "base/sort.h"
static bool available(void) {
    return true;
}
static Str format_text(StrView source, StrView path, int indent, int *line, Str *error) {
    (void)path;
    SwiftFormatOptions opts = SWIFT_FORMAT_OPTIONS_INIT;
    if (indent > 0 && indent <= 16) opts.indent = indent;
    SwiftFormatResult r = swift_format_source(source, &opts);
    *line = r.error_line;
    *error = r.error;
    return r.text;
}
const IndexedFormatter indexed_formatter = {available, indexed_format_edits, format_text};
static void flush(Arena *a, IndexedFolds *out, IndexedFold *run) {
    if (run->start_line >= 0 && run->end_line > run->start_line) arena_push(a, out, *run);
    run->start_line = run->end_line = -1;
}
static int by_line(const void *l, const void *r, void *ctx) {
    (void)ctx;
    const IndexedFold *x = l, *y = r;
    return x->start_line != y->start_line ? x->start_line - y->start_line : y->end_line - x->end_line;
}
IndexedFolds indexed_folds(IndexedQuery q) {
    IndexedFolds out = {0};
    const IndexedDocument *d = q.doc;
    for (size_t i = 0; i < d->frames.len; i++) {
        Frame f = d->frames.items[i];
        if (f.close >= d->toks.len) continue;
        int a = d->toks.items[f.open].line, b = d->toks.items[f.close].line;
        if (b > a) arena_push(q.arena, &out, ((IndexedFold){a, b - 1 > a ? b - 1 : b, SV_LIT("")}));
    }
    IndexedFold run = {-1, -1, SV_LIT("comment")}, imports = {-1, -1, SV_LIT("imports")};
    for (size_t i = 0; i < d->toks.len; i++) {
        Token t = d->toks.items[i];
        if (t.kind == SWIFT_TOK_NEWLINE) continue;
        bool first = !i || d->toks.items[i - 1].kind == SWIFT_TOK_NEWLINE;
        if (is_comment(t) && t.end_line > t.line)
            arena_push(q.arena, &out, ((IndexedFold){t.line, t.end_line, SV_LIT("comment")}));
        if (!first) continue;
        if (is_comment(t) && t.end_line == t.line) {
            if (run.start_line < 0 || t.line != run.end_line + 1) {
                flush(q.arena, &out, &run);
                run.start_line = t.line;
            }
            run.end_line = t.line;
        } else if (!is_comment(t))
            flush(q.arena, &out, &run);
        if (is_kw(t, "import")) {
            if (imports.start_line < 0 || t.line > imports.end_line + 2) {
                flush(q.arena, &out, &imports);
                imports.start_line = t.line;
            }
            imports.end_line = t.line;
        } else if (t.kind != SWIFT_TOK_DIRECTIVE && !is_comment(t))
            flush(q.arena, &out, &imports);
    }
    flush(q.arena, &out, &run);
    flush(q.arena, &out, &imports);
    sort_like_std(out.items, out.len, sizeof(IndexedFold), by_line, NULL);
    size_t n = 0;
    for (size_t i = 0; i < out.len; i++)
        if (!n || out.items[n - 1].start_line != out.items[i].start_line) out.items[n++] = out.items[i];
    out.len = n;
    return out;
}
