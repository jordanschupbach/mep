#include "objc_lsp_stream.h"

#include "base/sort.h"
#include "objc_lsp_doc.h"

static const ObjcToken *significant_token(const ObjcLex *lex, size_t index) {
    return &lex->tokens.items[lex->significant.items[index]];
}

static StrView token_view(StrView source, const ObjcToken *token) {
    return sv_sub(source, token->off, token->end_off - token->off);
}

int objc_token_at(const ObjcLex *lex, size_t offset) {
    size_t lo = 0, hi = lex->significant.len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (significant_token(lex, mid)->off <= offset) lo = mid + 1;
        else hi = mid;
    }
    if (!lo || significant_token(lex, lo - 1)->end_off < offset) return -1;
    return (int)(lo - 1);
}

int objc_tokens_before(const ObjcLex *lex, size_t offset) {
    size_t lo = 0, hi = lex->significant.len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (significant_token(lex, mid)->end_off <= offset) lo = mid + 1;
        else hi = mid;
    }
    return (int)lo;
}

size_t objc_line_offset(StrView source, const size_t *starts, size_t count, int line, int col) {
    if (line < 0) return 0;
    const size_t row = (size_t)line;
    if (row >= count) return source.len;
    const size_t start = starts[row];
    const size_t end = row + 1 < count ? starts[row + 1] - 1 : source.len;
    const size_t column = col < 0 ? 0 : (size_t)col;
    return start + (column < end - start ? column : end - start);
}

Str objc_doc_above_token(StrView source, const ObjcLex *lex, int token) {
    Str out = STR_INIT;
    if (token < 0 || (size_t)token >= lex->tokens.len) return out;
    size_t start = (size_t)token;
    int line = lex->tokens.items[start].line;
    while (start > 0) {
        const ObjcToken *comment = &lex->tokens.items[start - 1];
        if (comment->kind != OBJC_TOKEN_DOC || comment->end_line < line - 1) break;
        const StrView raw = token_view(source, comment);
        if (sv_starts_with(raw, SV_LIT("///<")) || sv_starts_with(raw, SV_LIT("//!<"))) break;
        --start;
        line = comment->line;
        if (sv_starts_with(raw, SV_LIT("/*"))) break;
    }
    for (size_t i = start; i < (size_t)token; ++i) {
        Str body = objc_doc_body(token_view(source, &lex->tokens.items[i]));
        str_append(&out, str_view(&body));
        str_free(&body);
    }
    return out;
}

Str objc_doc_after(StrView source, const ObjcLex *lex, int significant) {
    if (significant < 0 || (size_t)significant >= lex->significant.len) return (Str)STR_INIT;
    const size_t token = (size_t)lex->significant.items[significant];
    const int line = lex->tokens.items[token].end_line;
    for (size_t i = token + 1; i < lex->tokens.len; ++i) {
        const ObjcToken *comment = &lex->tokens.items[i];
        if (comment->line != line) break;
        if (comment->kind != OBJC_TOKEN_DOC) continue;
        const StrView raw = token_view(source, comment);
        if (sv_starts_with(raw, SV_LIT("///<")) || sv_starts_with(raw, SV_LIT("/**<")) ||
            sv_starts_with(raw, SV_LIT("//!<"))) {
            Str clean = str_from(sv_sub(raw, 0, 3));
            str_append(&clean, sv_tail(raw, 4));
            Str body = objc_doc_body(str_view(&clean));
            str_free(&clean);
            return body;
        }
    }
    return (Str)STR_INIT;
}

Str objc_token_text(StrView source, const ObjcLex *lex, int start, int end) {
    if (start < 0 || start >= end || (size_t)end > lex->significant.len) return (Str)STR_INIT;
    const int first = lex->significant.items[start], last = lex->significant.items[end - 1];
    size_t offset = lex->tokens.items[first].off;
    const size_t limit = lex->tokens.items[last].end_off;
    Str joined = STR_INIT;
    for (int i = first; i < last; ++i) {
        const ObjcToken *token = &lex->tokens.items[i];
        if (token->kind != OBJC_TOKEN_COMMENT && token->kind != OBJC_TOKEN_DOC && token->kind != OBJC_TOKEN_PREPROC)
            continue;
        str_append(&joined, sv_sub(source, offset, token->off - offset));
        str_push(&joined, ' ');
        offset = token->end_off;
    }
    str_append(&joined, sv_sub(source, offset, limit - offset));
    Str text = objc_collapse_whitespace(str_view(&joined));
    str_free(&joined);
    return text;
}

static void fold_interior(ObjcFoldRanges *folds, int start, int end) {
    if (end <= start) return;
    const ObjcFoldRange range = {start, end - 1 > start ? end - 1 : end, ""};
    array_push(folds, range);
}

typedef struct FoldRun {
    int start, end;
    const char *kind;
} FoldRun;

static void flush_run(ObjcFoldRanges *folds, FoldRun *run) {
    if (run->start >= 0 && run->end > run->start) {
        const ObjcFoldRange range = {run->start, run->end, run->kind};
        array_push(folds, range);
    }
    run->start = run->end = -1;
}

static void extend_run(ObjcFoldRanges *folds, FoldRun *run, int line, bool contiguous) {
    if (run->start < 0 || !contiguous) {
        flush_run(folds, run);
        run->start = line;
    }
    run->end = line;
}

static bool is_import(StrView source, const ObjcToken *token) {
    if (token->kind != OBJC_TOKEN_PREPROC) return false;
    const StrView raw = token_view(source, token);
    return (sv_find(raw, SV_LIT("import"), 0) != SV_NPOS || sv_find(raw, SV_LIT("include"), 0) != SV_NPOS) &&
           sv_find_any(raw, "<\"", 0) != SV_NPOS;
}

static void fold_runs(StrView source, const ObjcLex *lex, ObjcFoldRanges *folds) {
    FoldRun comments = {-1, -1, "comment"};
    FoldRun imports = {-1, -1, "imports"};
    int prev_line = -1;
    for (size_t i = 0; i < lex->tokens.len; ++i) {
        const ObjcToken *token = &lex->tokens.items[i];
        const bool first_on_line = token->line != prev_line;
        const bool comment = token->kind == OBJC_TOKEN_COMMENT || token->kind == OBJC_TOKEN_DOC;
        prev_line = token->end_line;
        if (comment && token->end_line > token->line) {
            const ObjcFoldRange block = {token->line, token->end_line, "comment"};
            array_push(folds, block);
        }
        if (comment && first_on_line && token->line == token->end_line)
            extend_run(folds, &comments, token->line, token->line - comments.end == 1);
        else if (first_on_line && !comment)
            flush_run(folds, &comments);

        if (is_import(source, token))
            extend_run(folds, &imports, token->line, token->line - imports.end <= 2);
        else if (first_on_line && !comment)
            flush_run(folds, &imports);
    }
    flush_run(folds, &comments);
    flush_run(folds, &imports);
}

static int fold_order(const void *left, const void *right, void *context) {
    (void)context;
    const ObjcFoldRange *a = left, *b = right;
    if (a->start_line != b->start_line) return a->start_line < b->start_line ? -1 : 1;
    return (a->end_line < b->end_line) - (a->end_line > b->end_line);
}

ObjcFoldRanges objc_folds(StrView source, const ObjcLex *lex, const ObjcFoldRange *declarations, size_t count) {
    ObjcFoldRanges out = ARRAY_INIT;
    for (size_t i = 0; i < lex->significant.len; ++i) {
        const int match = lex->match.items[i];
        if (match < 0 || (size_t)match <= i) continue;
        const ObjcToken *open = significant_token(lex, i);
        const ObjcToken *close = significant_token(lex, (size_t)match);
        fold_interior(&out, open->line, close->line);
    }
    for (size_t i = 0; i < count; ++i)
        fold_interior(&out, declarations[i].start_line, declarations[i].end_line);
    fold_runs(source, lex, &out);
    sort_like_std(out.items, out.len, sizeof(*out.items), fold_order, NULL);

    // Keep the widest fold per start line.
    size_t kept = 0;
    for (size_t i = 0; i < out.len; ++i) {
        if (!kept || out.items[kept - 1].start_line != out.items[i].start_line)
            out.items[kept++] = out.items[i];
    }
    out.len = kept;
    return out;
}

void objc_folds_free(ObjcFoldRanges *folds) {
    array_free(folds);
}
