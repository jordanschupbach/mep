#include "cobol_lsp_lex.h"

#include <ctype.h>
#include <string.h>

static bool space(char c) { return isspace((unsigned char)c) != 0; }
static bool digit(char c) { return isdigit((unsigned char)c) != 0; }
static bool quote(char c) { return c == '\'' || c == '"'; }

static int read_literal(StrView line, int start, int end, Str *value) {
    const char delimiter = line.ptr[start];
    int i = start + 1;
    while (i < end) {
        char c = line.ptr[i++];
        if (c == delimiter) {
            if (i == end || line.ptr[i] != delimiter) break;
            i++;
        }
        str_push(value, c);
    }
    return i;
}

bool cobol_lsp_lex_next(StrView line, int end, int *column, CobolLspToken *token) {
    int start = *column;
    if (start < 0 || end < start || (size_t)end > line.len) return false;
    while (start < end && space(line.ptr[start])) start++;
    if (start == end) {
        *column = end;
        return false;
    }

    const char c = line.ptr[start];
    const bool prefixed = c && strchr("XxNnZzBbHhGg", c) && start + 1 < end && quote(line.ptr[start + 1]);
    CobolLspToken next = {.kind = COBOL_LSP_OTHER, .col = start};
    int i = start + 1;
    if (quote(c) || prefixed) {
        next.kind = COBOL_LSP_STRING;
        i = read_literal(line, start + (prefixed ? 1 : 0), end, &next.value);
    } else if (c == '.' && (i == end || space(line.ptr[i]))) {
        next.kind = COBOL_LSP_PERIOD;
    } else if (cobol_word_char(c)) {
        bool digits = digit(c);
        while (i < end && cobol_word_char(line.ptr[i])) {
            digits = digits && digit(line.ptr[i]);
            i++;
        }
        if (digits && end - i > 1 && (line.ptr[i] == '.' || line.ptr[i] == ',') && digit(line.ptr[i + 1])) {
            i++;
            while (i < end && digit(line.ptr[i])) i++;
        }
        next.kind = digits ? COBOL_LSP_NUMBER : COBOL_LSP_WORD;
    }
    next.end_col = i;
    next.text = sv_sub(line, (size_t)start, (size_t)(i - start));
    if (next.kind == COBOL_LSP_WORD) next.value = cobol_upper(next.text);
    if (next.kind == COBOL_LSP_NUMBER) next.value = str_from(next.text);
    *column = i;
    *token = next;
    return true;
}

bool cobol_lsp_valid_level(StrView digits) {
    if (!digits.len || digits.len > 2) return false;
    int value = 0;
    for (size_t i = 0; i < digits.len; i++) {
        if (!digit(digits.ptr[i])) return false;
        value = value * 10 + digits.ptr[i] - '0';
    }
    return (value >= 1 && value <= 49) || value == 66 || value == 77 || value == 78 || value == 88;
}

Str cobol_lsp_squeeze(StrView source) {
    Str out = STR_INIT;
    char delimiter = 0;
    for (size_t i = 0; i < source.len; i++) {
        const char c = source.ptr[i];
        if (delimiter) {
            str_push(&out, c);
            if (c == delimiter) delimiter = 0;
        } else if (space(c)) {
            if (out.len && out.ptr[out.len - 1] != ' ') str_push(&out, ' ');
        } else {
            str_push(&out, c);
            if (quote(c)) delimiter = c;
        }
    }
    while (out.len && space(out.ptr[out.len - 1])) str_truncate(&out, out.len - 1);
    return out;
}
