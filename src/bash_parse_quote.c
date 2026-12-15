#include "bash_parse_quote.h"

#include <string.h>

BashHeredocExtent bash_heredoc_extent(StrView source, size_t start, StrView delimiter, bool strip_tabs) {
    for (size_t pos = start; pos < source.len;) {
        size_t eol = sv_find_char(source, '\n', pos);
        if (eol == SV_NPOS) eol = source.len;

        size_t text = pos;
        if (strip_tabs) {
            while (text < eol && source.ptr[text] == '\t') ++text;
        }
        size_t after = eol < source.len ? eol + 1 : eol;
        if (sv_eq(sv_make(source.ptr + text, eol - text), delimiter)) {
            return (BashHeredocExtent){pos, after, true};
        }
        pos = after;
    }
    return (BashHeredocExtent){source.len, source.len, false};
}

static bool double_quote_escape(char c) {
    return strchr("$`\"\\", c) != NULL;
}

bool bash_heredoc_delimiter(StrView raw, Str *out) {
    char quote = 0;
    bool quoted = false;
    for (size_t i = 0; i < raw.len; ++i) {
        char c = raw.ptr[i];
        if (c == '\'' || c == '"' || c == '\\') quoted = true;
        bool has_next = i + 1 < raw.len;
        char next = has_next ? raw.ptr[i + 1] : 0;
        if (quote) {
            if (c == quote) {
                quote = 0;
            } else if (quote == '"' && c == '\\' && has_next && double_quote_escape(next)) {
                str_push(out, next);
                ++i;
            } else {
                str_push(out, c);
            }
        } else if (c == '\'' || c == '"') {
            quote = c;
        } else if (c == '\\' && has_next) {
            if (next != '\n') str_push(out, next);
            ++i;
        } else if (c != '$' || (next != '\'' && next != '"')) {
            // With $'...' and $"...", only the quote changes delimiter decoding.
            str_push(out, c);
        }
    }
    return quoted;
}

void bash_word_append_literal(StrView raw, bool quoted, Str *out) {
    for (size_t i = 0; i < raw.len; ++i) {
        char c = raw.ptr[i];
        if (c == '\\' && i + 1 < raw.len) {
            char next = raw.ptr[i + 1];
            if (next == '\n') {
                ++i;
                continue;
            }
            if (!quoted || double_quote_escape(next)) c = raw.ptr[++i];
        }
        str_push(out, c);
    }
}
