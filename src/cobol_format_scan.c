#include "cobol_format_scan.h"

#include <ctype.h>

static bool horizontal_space(char c) { return c == ' ' || c == '\t'; }

static bool word_char(char c) { return isalnum((unsigned char)c) || c == '-' || c == '_'; }

static void add_token(CobolFmtTokens *out, CobolFmtTokenKind kind, int start, int end, Str upper) {
    array_push(out, ((CobolFmtToken){kind, start, end, upper}));
}

static int literal(StrView line, int start, int body, char quote,
                   CobolFmtScanState *state, CobolFmtTokens *out) {
    int i = body;
    while ((size_t)i < line.len) {
        if (line.ptr[i] == quote) {
            if ((size_t)i + 1 < line.len && line.ptr[i + 1] == quote) {
                i += 2;
                continue;
            }
            add_token(out, COBOL_FMT_LITERAL, start, i + 1, (Str){0});
            state->quote = 0;
            return i + 1;
        }
        i++;
    }
    add_token(out, COBOL_FMT_OPEN_LITERAL, start, i, (Str){0});
    state->quote = quote;
    return i;
}

static int pseudo_text(StrView line, int start, int body, CobolFmtScanState *state, CobolFmtTokens *out) {
    const size_t at = sv_find(line, SV_LIT("=="), (size_t)body);
    state->pseudo = at == SV_NPOS;
    const int end = state->pseudo ? (int)line.len : (int)(at + 2);
    add_token(out, COBOL_FMT_PSEUDO, start, end, (Str){0});
    return end;
}

CobolFmtTokens cobol_fmt_scan(StrView line, int begin, int end, CobolFmtScanState *state) {
    CobolFmtTokens out = {0};
    if (begin < 0 || end < begin || (size_t)end > line.len) return out;
    line.len = (size_t)end;
    int i = begin;
    if (state->pseudo) {
        i = pseudo_text(line, i, i, state, &out);
        if (state->pseudo) return out;
    }
    if (state->quote) {
        // A continued literal resumes at the continuation line's first matching quote.
        const size_t quote_at = sv_find_char(line, state->quote, (size_t)i);
        if (quote_at != SV_NPOS) {
            i = literal(line, (int)quote_at, (int)quote_at + 1, state->quote, state, &out);
        } else {
            state->quote = 0;
        }
    }
    while (i < end) {
        const char c = line.ptr[i];
        if (horizontal_space(c)) {
            i++;
            continue;
        }
        if (c == '*' && i + 1 < end && line.ptr[i + 1] == '>') break;
        if (c == '"' || c == '\'') {
            i = literal(line, i, i + 1, c, state, &out);
            continue;
        }
        if (c == '=' && i + 1 < end && line.ptr[i + 1] == '=') {
            i = pseudo_text(line, i, i + 2, state, &out);
            continue;
        }
        if (word_char(c) || (c == '.' && i + 1 < end && isdigit((unsigned char)line.ptr[i + 1]))) {
            int j = i + 1;
            while (j < end) {
                const char d = line.ptr[j];
                if (word_char(d)) {
                    j++;
                } else if ((d == '.' || d == ',') && j + 1 < end &&
                           isdigit((unsigned char)line.ptr[j - 1]) && isdigit((unsigned char)line.ptr[j + 1])) {
                    j++;
                } else {
                    break;
                }
            }
            // X"..", N"..", Z"..": a prefixed literal.
            if (j < end && (line.ptr[j] == '"' || line.ptr[j] == '\'') && j - i <= 2) {
                bool letters = true;
                for (int k = i; k < j; k++) letters = letters && isalpha((unsigned char)line.ptr[k]);
                if (letters) {
                    i = literal(line, i, j + 1, line.ptr[j], state, &out);
                    continue;
                }
            }
            add_token(&out, COBOL_FMT_WORD, i, j, cobol_upper(sv_sub(line, (size_t)i, (size_t)(j - i))));
            i = j;
            continue;
        }
        if (c == '.' && (i + 1 == end || horizontal_space(line.ptr[i + 1]) || line.ptr[i + 1] == '\r')) {
            add_token(&out, COBOL_FMT_PERIOD, i, i + 1, (Str){0});
        } else {
            add_token(&out, COBOL_FMT_OTHER, i, i + 1, str_from(sv_sub(line, (size_t)i, 1)));
        }
        i++;
    }
    return out;
}

void cobol_fmt_tokens_free(CobolFmtTokens *tokens) {
    for (size_t i = 0; i < tokens->len; i++) str_free(&tokens->items[i].upper);
    array_free(tokens);
}

static Str normalize(StrView text) {
    Str out = STR_INIT;
    char quote = 0;
    bool space = false;
    for (size_t i = 0; i < text.len; i++) {
        const char c = text.ptr[i];
        if (quote) {
            str_push(&out, c);
            if (c == quote) quote = 0;
        } else if (horizontal_space(c)) {
            space = true;
        } else {
            if (space && out.len) str_push(&out, ' ');
            space = false;
            if (c == '"' || c == '\'') quote = c;
            str_push(&out, c);
        }
    }
    return out;
}

bool cobol_fmt_same_meaning(StrView before, StrView after, CobolSourceFormat format) {
    enum { CODE_START = 7, CODE_END = 72 };
    if (format == COBOL_FORMAT_FIXED) {
        if (!before.ptr) before = SV_LIT("");
        if (!after.ptr) after = SV_LIT("");
        if (!sv_eq(sv_sub(before, 0, CODE_START), sv_sub(after, 0, CODE_START)) ||
            !sv_eq(sv_tail(before, CODE_END), sv_tail(after, CODE_END))) return false;
        before = sv_sub(before, CODE_START, CODE_END - CODE_START);
        after = sv_sub(after, CODE_START, CODE_END - CODE_START);
    }
    Str left = normalize(before);
    Str right = normalize(after);
    const bool same = sv_eq(str_view(&left), str_view(&right));
    str_free(&left);
    str_free(&right);
    return same;
}
