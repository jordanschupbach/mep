#include "csharp_format_test_scramble.h"

#include <stdio.h>
#include <stdlib.h>

static unsigned below(unsigned long long* state, unsigned limit) {
    *state = *state * 6364136223846793005ull + 1442695040888963407ull;
    return (unsigned)(*state >> 33) % limit;
}

static bool in_interpolation(const CsScrambleToken* token) {
    switch (token->kind) {
    case CS_SYNTAX_KIND_InterpolatedStringStartToken:
    case CS_SYNTAX_KIND_InterpolatedVerbatimStringStartToken:
    case CS_SYNTAX_KIND_InterpolatedSingleLineRawStringStartToken:
    case CS_SYNTAX_KIND_InterpolatedMultiLineRawStringStartToken:
    case CS_SYNTAX_KIND_InterpolatedStringEndToken:
    case CS_SYNTAX_KIND_InterpolatedRawStringEndToken:
    case CS_SYNTAX_KIND_InterpolatedStringTextToken:
        return true;
    default:
        return token->parent_kind == CS_SYNTAX_KIND_Interpolation ||
               token->parent_kind == CS_SYNTAX_KIND_InterpolationFormatClause ||
               token->parent_kind == CS_SYNTAX_KIND_InterpolatedStringText;
    }
}

static bool separator(char16_t c) {
    for (const char16_t* p = u"(){}[],;"; *p; ++p) {
        if (*p == c) return true;
    }
    return false;
}

void cs_format_scramble_text(const char16_t* text, size_t length, const CsScrambleToken* tokens, size_t count,
                             unsigned long long* seed, int level, void* output,
                             void (*append)(void*, const char16_t*, size_t)) {
    size_t position = 0;
    for (size_t i = 1; i < count; ++i) {
        const CsScrambleToken* a = &tokens[i - 1];
        const CsScrambleToken* b = &tokens[i];
        size_t from = (size_t)a->end;
        size_t to = (size_t)b->start;
        if (to < from || in_interpolation(a) || in_interpolation(b)) continue;
        if (to == from) {
            if (a->empty || b->empty || below(seed, 4) != 0) continue;
            append(output, text + position, from - position);
            append(output, u" ", 1);
        } else {
            if (a->trailing_nonspace || b->leading_nonspace || b->kind == CS_SYNTAX_KIND_EndOfFileToken) continue;
            int lines = a->trailing_eols + b->leading_eols;
            if (!lines) {
                unsigned edit = below(seed, 5);
                if (!edit) continue;
                append(output, text + position, from - position);
                if (edit == 1) {
                    if (!separator(a->last) && !separator(b->first)) append(output, u" ", 1);
                } else if (edit == 4) {
                    append(output, u"\t", 1);
                } else {
                    append(output, u"   ", edit == 2 ? 1 : 3);
                }
            } else {
                append(output, text + position, from - position);
                if (level >= 2 && lines == 1 && below(seed, 8) == 0) {
                    append(output, u" ", 1);
                } else {
                    bool crlf = length - from >= 2 && text[from] == u'\r' && text[from + 1] == u'\n';
                    if (below(seed, 6) == 0) lines = 1 + (int)below(seed, 3);
                    for (int line = 0; line < lines; ++line) {
                        if (below(seed, 10) == 0) append(output, u"  ", 2);
                        append(output, crlf ? u"\r\n" : u"\n", crlf ? 2 : 1);
                    }
                    unsigned indent = below(seed, 6);
                    if (indent == 1) append(output, u"\t\t\t", below(seed, 4));
                    else if (indent != 0) append(output, u"                ", below(seed, 17));
                }
            }
        }
        position = to;
    }
    if (position < length) append(output, text + position, length - position);
}

void cs_scramble_signature_token(StrList* signature, CsSyntaxKind kind, StrView text) {
    Str part = STR_INIT;
    str_appendf(&part, "%u:", (unsigned)kind);
    str_append(&part, text);
    strlist_push(signature, str_view(&part));
    str_free(&part);
}

void cs_scramble_signature_trivia(StrList* signature, CsSyntaxKind kind) {
    if (kind == CS_SYNTAX_KIND_WhitespaceTrivia || kind == CS_SYNTAX_KIND_EndOfLineTrivia) return;
    char part[8];
    snprintf(part, sizeof(part), "t%u", (unsigned)kind);
    strlist_push_cstr(signature, part);
}

void cs_scramble_signature_error(StrList* signature, StrView id) {
    Str part = STR_INIT;
    str_append_cstr(&part, "e");
    str_append(&part, id);
    strlist_push(signature, str_view(&part));
    str_free(&part);
}

bool cs_scramble_signatures_equal(const StrList* expected, const StrList* actual) {
    size_t i = 0;
    while (i < expected->len && i < actual->len &&
           sv_eq(str_view(&expected->items[i]), str_view(&actual->items[i]))) ++i;
    if (i == expected->len && i == actual->len) return true;
    if (getenv("SCRAMBLE_DEBUG")) {
        if (i < expected->len && i < actual->len) {
            fprintf(stderr, "diff at %zu: %s vs %s\n", i,
                    str_cstr(&expected->items[i]), str_cstr(&actual->items[i]));
        }
        fprintf(stderr, "sizes %zu %zu\n", expected->len, actual->len);
    }
    return false;
}
