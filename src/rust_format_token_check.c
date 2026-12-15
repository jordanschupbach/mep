#include "rust_format_token_check.h"

#include "base/map.h"

static bool call_like(RustFormatCheckToken token) {
    return (token.kind == RUST_TOK_Ident && (token.keyword == RUST_KW_None ||
             token.keyword == RUST_KW_SelfUpper || token.keyword == RUST_KW_SelfLower)) ||
           token.kind == RUST_TOK_CloseParen || token.kind == RUST_TOK_CloseBracket ||
           token.kind == RUST_TOK_Gt || token.kind == RUST_TOK_Shr || token.kind == RUST_TOK_Bang;
}

void rust_format_token_rules(const RustFormatCheckToken* tokens, const uint32_t* partner, size_t count,
                             RustFormatTokenEditSink sink, void* context) {
    for (uint32_t i = 0; (size_t)i + 1 < count; ++i) {
        if (tokens[i].kind != RUST_TOK_Comma) continue;
        RustLexTokenKind next = tokens[i + 1].kind;
        bool drop = next == RUST_TOK_CloseBracket || next == RUST_TOK_CloseBrace || next == RUST_TOK_Gt ||
                    next == RUST_TOK_Shr || next == RUST_TOK_Ge || next == RUST_TOK_ShrEq || next == RUST_TOK_Or;
        if (next == RUST_TOK_CloseParen) {
            uint32_t open = partner[i + 1];
            for (uint32_t k = open + 1; k < i; ++k) {
                if (tokens[k].kind == RUST_TOK_Comma) {
                    drop = true;
                    break;
                }
                if (partner[k] != UINT32_MAX && partner[k] > k) k = partner[k];
            }
            drop |= open > 0 && open != UINT32_MAX && call_like(tokens[open - 1]);
        }
        if (drop) sink(context, RUST_FORMAT_DROP_COMMA, i, i + 1);
    }
    for (uint32_t i = 0; (size_t)i + 1 < count; ++i) {
        RustFormatCheckToken token = tokens[i], next = tokens[i + 1];
        if (token.kind == RUST_TOK_Ident && token.keyword == RUST_KW_Extern && !token.raw &&
            next.kind != RUST_TOK_Literal && !(next.kind == RUST_TOK_Ident && next.keyword == RUST_KW_Crate))
            sink(context, RUST_FORMAT_INSERT_ABI, i, i + 1);
    }
    for (uint32_t i = 0; (size_t)i + 5 < count; ++i) {
        if (tokens[i].kind != RUST_TOK_Pound || tokens[i + 1].kind != RUST_TOK_OpenBracket ||
            tokens[i + 2].kind != RUST_TOK_Ident || tokens[i + 2].raw ||
            !sv_eq_cstr(tokens[i + 2].symbol, "derive") || tokens[i + 3].kind != RUST_TOK_OpenParen) continue;
        uint32_t close = partner[i + 3];
        if (close == UINT32_MAX || (size_t)close + 1 >= count ||
            tokens[close + 1].kind != RUST_TOK_CloseBracket || partner[i + 1] != close + 1) continue;
        sink(context, RUST_FORMAT_EXPAND_DERIVE, i, close + 2);
        i = close + 1;
    }
}

RustFormatTokenDiff rust_format_compare_tokens(const StrView* before, size_t before_count,
                                               const StrView* after, size_t after_count,
                                               size_t* mismatch) {
    size_t common = before_count < after_count ? before_count : after_count;
    for (size_t i = 0; i < common; ++i) {
        if (!sv_eq(before[i], after[i])) {
            *mismatch = i;
            return RUST_FORMAT_CHANGED;
        }
    }
    *mismatch = common;
    if (before_count > after_count) return RUST_FORMAT_LOST;
    if (after_count > before_count) return RUST_FORMAT_ADDED;
    return RUST_FORMAT_SAME;
}

static size_t collapse_comment(StrView text, char* output) {
    size_t used = 0;
    bool whitespace = false;
    for (size_t i = 0; i < text.len; ++i) {
        char c = text.ptr[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
            whitespace = true;
            continue;
        }
        if (whitespace && used) output[used++] = ' ';
        whitespace = false;
        output[used++] = c;
    }
    return used;
}

static StrView comment_key(Str* buffer, StrView source, RustFormatCommentRange range) {
    StrView text = sv_sub(source, range.lo, range.hi - range.lo);
    str_clear(buffer);
    str_append(buffer, text);
    if (buffer->len) str_truncate(buffer, collapse_comment(text, buffer->ptr));
    return str_view(buffer);
}

RustFormatTokenDiff rust_format_compare_comments(StrView before, const RustFormatCommentRange* before_ranges,
                                                 size_t before_count, StrView after,
                                                 const RustFormatCommentRange* after_ranges, size_t after_count,
                                                 uint32_t* offset) {
    StrMap counts;
    strmap_init(&counts, sizeof(size_t));
    Str buffer = STR_INIT;
    for (size_t i = 0; i < after_count; ++i) {
        StrView key = comment_key(&buffer, after, after_ranges[i]);
        size_t* count = strmap_put(&counts, key, NULL);
        ++*count;
    }
    RustFormatTokenDiff result = before_count < after_count ? RUST_FORMAT_ADDED : RUST_FORMAT_SAME;
    *offset = 0;
    for (size_t i = 0; i < before_count; ++i) {
        StrView key = comment_key(&buffer, before, before_ranges[i]);
        size_t* count = strmap_get(&counts, key);
        if (!count || *count == 0) {
            result = RUST_FORMAT_LOST;
            *offset = before_ranges[i].lo;
            break;
        }
        --*count;
    }
    str_free(&buffer);
    strmap_free(&counts);
    return result;
}

static void emit_original(StrView source, const RustFormatTokenSpan* tokens, size_t index,
                          RustFormatCanonicalSink sink, void* context) {
    RustFormatTokenSpan token = tokens[index];
    if (token.drop || token.synthetic) return;
    if (token.kind == RUST_TOK_DocComment) {
        sink(context, SV_LIT("<doc>"), token.lo);
        return;
    }
    StrView text = sv_sub(source, token.lo, token.hi - token.lo);
    if (token.unsuffixed_float && index > 0 && tokens[index - 1].kind == RUST_TOK_Dot) {
        size_t dot = sv_find_char(text, '.', 0);
        sink(context, sv_sub(text, 0, dot), token.lo);
        if (dot != SV_NPOS) {
            sink(context, SV_LIT("."), token.lo);
            if (dot + 1 < text.len) sink(context, sv_tail(text, dot + 1), token.lo);
        }
    } else if (rust_lex_token_is_punct(token.kind)) {
        for (size_t i = 0; i < text.len; ++i)
            sink(context, sv_sub(text, i, 1), token.lo);
    } else {
        sink(context, text, token.lo);
    }
}

void rust_format_canonical_tokens(StrView source, const RustFormatTokenSpan* tokens, size_t count,
                                  const RustFormatRewrite* replacements, size_t replacement_count,
                                  const RustFormatRewrite* insertions, size_t insertion_count,
                                  RustFormatCanonicalSink sink, void* context) {
    size_t replace = 0, insert = 0;
    for (size_t i = 0; i < count && tokens[i].kind != RUST_TOK_Eof;) {
        while (replace < replacement_count && replacements[replace].index < i) ++replace;
        if (replace < replacement_count && replacements[replace].index == i && replacements[replace].end > i) {
            const RustFormatRewrite* edit = &replacements[replace++];
            for (size_t k = 0; k < edit->count; ++k) sink(context, edit->words[k], tokens[i].lo);
            i = edit->end;
            continue;
        }
        emit_original(source, tokens, i, sink, context);
        while (insert < insertion_count && insertions[insert].index < i) ++insert;
        if (insert < insertion_count && insertions[insert].index == i) {
            const RustFormatRewrite* edit = &insertions[insert++];
            for (size_t k = 0; k < edit->count; ++k) sink(context, edit->words[k], tokens[i].hi);
        }
        ++i;
    }
}

uint32_t rust_format_token_starting_at(const RustFormatTokenSpan* tokens, size_t count, uint32_t pos) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (tokens[mid].lo < pos) lo = mid + 1;
        else hi = mid;
    }
    return (uint32_t)lo;
}

uint32_t rust_format_token_ending_at(const RustFormatTokenSpan* tokens, size_t count, uint32_t pos) {
    uint32_t i = rust_format_token_starting_at(tokens, count, pos);
    while (i != 0) {
        --i;
        if (tokens[i].hi <= pos && !tokens[i].synthetic) return i;
    }
    return UINT32_MAX;
}

void rust_format_drop_pair(RustFormatTokenSpan* tokens, size_t count, uint32_t lo, uint32_t hi,
                           RustLexTokenKind open, RustLexTokenKind close) {
    uint32_t first = rust_format_token_starting_at(tokens, count, lo);
    uint32_t last = rust_format_token_ending_at(tokens, count, hi);
    if (first < count && last != UINT32_MAX && tokens[first].kind == open && tokens[last].kind == close) {
        tokens[first].drop = true;
        tokens[last].drop = true;
    }
}

void rust_format_drop_where_comma(RustFormatTokenSpan* tokens, size_t count, uint32_t lo, uint32_t hi) {
    uint32_t last = rust_format_token_ending_at(tokens, count, hi);
    if (last != UINT32_MAX && tokens[last].kind == RUST_TOK_Comma && tokens[last].lo >= lo)
        tokens[last].drop = true;
}

void rust_format_drop_match_pipe(RustFormatTokenSpan* tokens, size_t count, uint32_t pattern_lo) {
    uint32_t pipe = rust_format_token_ending_at(tokens, count, pattern_lo);
    if (pipe != UINT32_MAX && tokens[pipe].kind == RUST_TOK_Or) {
        RustLexTokenKind before = pipe == 0 ? RUST_TOK_OpenBrace : tokens[pipe - 1].kind;
        if (before == RUST_TOK_OpenBrace || before == RUST_TOK_Comma ||
            before == RUST_TOK_CloseBrace || before == RUST_TOK_CloseBracket)
            tokens[pipe].drop = true;
    }
    uint32_t first = rust_format_token_starting_at(tokens, count, pattern_lo);
    if (first < count && tokens[first].kind == RUST_TOK_Or) tokens[first].drop = true;
}

void rust_format_drop_visibility_in(RustFormatTokenSpan* tokens, size_t count, uint32_t lo, uint32_t hi,
                                    StrView name) {
    if (!(sv_eq_cstr(name, "crate") || sv_eq_cstr(name, "self") || sv_eq_cstr(name, "super"))) return;
    for (uint32_t i = rust_format_token_starting_at(tokens, count, lo); i < count && tokens[i].lo < hi; ++i) {
        if (tokens[i].kind == RUST_TOK_Ident && tokens[i].keyword == RUST_KW_In) {
            tokens[i].drop = true;
            return;
        }
    }
}
