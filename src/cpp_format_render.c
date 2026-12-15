#include "cpp_format_render.h"

static bool comment(const CppFmtAnnotatedToken *token) {
    return token->lex.kind == CPP_FMT_LINE_COMMENT || token->lex.kind == CPP_FMT_BLOCK_COMMENT;
}

static CppFmtSpacingToken spacing_token(const CppFmtAnnotatedToken *token) {
    return (CppFmtSpacingToken){token->lex.kind, token->lex.text, token->lex.pp, token->lex.pp_lead, &token->style};
}

Str cpp_fmt_render_flat(const CppFmtAnnotatedToken *tokens, size_t lo, size_t hi, int gap) {
    Str out = STR_INIT;
    for (size_t i = lo; i < hi; i++) {
        if (i != lo) {
            const int spaces = cpp_fmt_spacing(spacing_token(&tokens[i - 1]), spacing_token(&tokens[i]), gap);
            for (int j = 0; j < spaces; j++) str_push(&out, ' ');
        }
        str_append(&out, tokens[i].lex.text);
    }
    return out;
}

bool cpp_fmt_magic_comma(const CppFmtAnnotatedToken *tokens, size_t open, size_t close) {
    const CppFmtAnnotatedToken *token = &tokens[open];
    if (token->lex.kind != CPP_FMT_PUNCT || !sv_eq_cstr(token->lex.text, "{") ||
        token->style.ctx != CPP_FMT_BRACE_INIT) return false;
    size_t i = close;
    while (i > open + 1 && comment(&tokens[i - 1])) i--;
    return i > open + 1 && tokens[i - 1].lex.kind == CPP_FMT_PUNCT && sv_eq_cstr(tokens[i - 1].lex.text, ",");
}

bool cpp_fmt_has_magic_comma(const CppFmtAnnotatedToken *tokens, size_t lo, size_t hi) {
    for (size_t i = lo; i < hi; i++) {
        const size_t close = tokens[i].style.match;
        if (close > i && close < hi && cpp_fmt_magic_comma(tokens, i, close)) return true;
    }
    return false;
}

bool cpp_fmt_interior_line_comment(const CppFmtAnnotatedToken *tokens, size_t lo, size_t hi) {
    for (size_t i = lo; i + 1 < hi; i++) {
        if (tokens[i].lex.kind == CPP_FMT_LINE_COMMENT) return true;
    }
    return false;
}

// A braceless control header or a template declaration can join its next line.
static bool ends_control_header(const CppFmtAnnotatedToken *tokens, size_t hi) {
    const CppFmtAnnotatedToken *last = &tokens[hi - 1];
    if (last->lex.kind == CPP_FMT_PUNCT && sv_eq_cstr(last->lex.text, ")") &&
        (last->style.ctx == CPP_FMT_PAREN_CONTROL || last->style.ctx == CPP_FMT_PAREN_CATCH)) return true;
    if (last->lex.kind == CPP_FMT_KEYWORD &&
        (sv_eq_cstr(last->lex.text, "else") || sv_eq_cstr(last->lex.text, "do"))) return true;
    if (last->style.tmpl_close && last->style.match != SV_NPOS && last->style.match > 0) {
        size_t i = last->style.match;
        while (i > 0) {
            const CppFmtAnnotatedToken *keyword = &tokens[--i];
            if (comment(keyword)) continue;
            return keyword->lex.kind == CPP_FMT_KEYWORD && sv_eq_cstr(keyword->lex.text, "template");
        }
    }
    return false;
}

static size_t block_span(const CppFmtLine *lines, size_t count, size_t start) {
    int depth = 1;
    for (size_t i = start + 1; i < count; i++) {
        if (lines[i].pp) break;
        depth -= lines[i].starts_block_close;
        depth += lines[i].opens_block;
        if (!depth) return i - start + 1;
    }
    return 1;
}

static size_t fitting_span(const CppFmtAnnotatedToken *tokens, const CppFmtLine *lines, size_t start,
                           size_t span, int indent_width, int column_limit, int gap) {
    if (span == 1) return span;
    const CppFmtLine *first = &lines[start];
    const size_t lo = first->lo, hi = lines[start + span - 1].hi;
    if (tokens[lo].lex.line != tokens[hi - 1].lex.end_line) return 1;
    if (cpp_fmt_interior_line_comment(tokens, lo, hi) || cpp_fmt_has_magic_comma(tokens, lo, hi)) return 1;
    Str flat = cpp_fmt_render_flat(tokens, lo, hi, gap);
    const StrView text = str_view(&flat);
    const bool fits = sv_find_char(text, '\n', 0) == SV_NPOS &&
                      (int64_t)first->level * indent_width + cpp_fmt_width(text) <= column_limit;
    str_free(&flat);
    return fits ? span : 1;
}

size_t cpp_fmt_join_span(const CppFmtAnnotatedToken *tokens, const CppFmtLine *lines, size_t count,
                         size_t start, int indent_width, int column_limit, int gap) {
    if (lines[start].pp) return 1;
    // Follow adjacent headers, then test joins from the innermost one outward.
    size_t inner = start;
    while (!lines[inner].opens_block && inner + 1 < count && !lines[inner + 1].pp &&
           ends_control_header(tokens, lines[inner].hi)) inner++;

    size_t span = 1;
    const CppFmtLine *line = &lines[inner];
    if (line->opens_block) {
        span = block_span(lines, count, inner);
        const bool empty = span == 2 && lines[inner + 1].lo == line->hi &&
                           !tokens[line->hi - 1].lex.continuation_after &&
                           sv_eq_cstr(tokens[line->hi - 1].lex.text, "{") &&
                           sv_eq_cstr(tokens[lines[inner + 1].lo].lex.text, "}");
        if (!empty) span = fitting_span(tokens, lines, inner, span, indent_width, column_limit, gap);
    }
    while (inner > start) {
        inner--;
        span = fitting_span(tokens, lines, inner, 1 + span, indent_width, column_limit, gap);
    }
    return span;
}
