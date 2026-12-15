#include "fish_parse_lex.h"

#include "base/array.h"

size_t fish_comment_end(const char32_t *text, size_t len, size_t pos) {
    do {
        pos++;
    } while (pos < len && text[pos] != '\n');
    return pos;
}

size_t fish_quote_end(const char32_t *text, size_t len, size_t pos, char32_t quote) {
    while (++pos < len) {
        char32_t c = text[pos];
        if (c == '\\') pos++;
        else if (c == quote || (quote == '"' && c == '$' && pos + 1 < len && text[pos + 1] == '(')) return pos;
    }
    return SIZE_MAX;
}

bool fish_token_string_char(char32_t c, char32_t next) {
    switch (c) {
        case 0: case ' ': case '\n': case '|': case '\t': case ';': case '\r': case '<': case '>':
            return false;
        case '&': return next != 0 && fish_token_string_char(next, 0);
        default: return true;
    }
}

bool fish_token_delimiter(char32_t c, char32_t next) {
    return c == '(' || !fish_token_string_char(c, next);
}

typedef struct CmdsubScan {
    const char32_t *text;
    size_t len, last_dollar;
    long depth;
    bool *quoted;
    ARRAY(long) quoted_subs;
} CmdsubScan;

static size_t open_quote(CmdsubScan *scan, size_t pos, char32_t quote, bool resumed) {
    if (resumed && pos) pos--;
    size_t end = fish_quote_end(scan->text, scan->len, pos, quote);
    if (end == SIZE_MAX) return end;
    bool dollar = scan->text[end] == '$';
    if (dollar) {
        scan->last_dollar = end;
        array_push(&scan->quoted_subs, scan->depth);
    }
    if (!scan->depth && scan->quoted) *scan->quoted = dollar;
    return end;
}

int fish_locate_cmdsub(const char32_t *text, size_t len, size_t *cursor, bool allow_incomplete,
                      bool *is_quoted, bool *has_dollar, FishCmdsub *out) {
    if (*cursor >= len) return 0;
    CmdsubScan scan = {.text = text, .len = len, .last_dollar = SIZE_MAX, .quoted = is_quoted};
    size_t pos = *cursor, begin = SIZE_MAX, end = SIZE_MAX;
    bool escaped = false, token_begin = true;
    if (is_quoted && *is_quoted) {
        size_t quote_end = open_quote(&scan, pos, '"', true);
        pos = quote_end == SIZE_MAX ? len : quote_end + 1;
    }
    while (pos < len) {
        char32_t c = text[pos];
        if (!escaped) {
            if (c == '\'' || c == '"') {
                size_t quote_end = open_quote(&scan, pos, c, false);
                if (quote_end == SIZE_MAX) break;
                pos = quote_end;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '#' && token_begin) {
                pos = fish_comment_end(text, len, pos) - 1;
            } else if (c == '$') {
                scan.last_dollar = pos;
            } else if (c == '(') {
                if (!scan.depth && begin == SIZE_MAX) {
                    begin = pos;
                    if (has_dollar) *has_dollar = pos > 0 && scan.last_dollar == pos - 1;
                }
                scan.depth++;
            } else if (c == ')') {
                scan.depth--;
                if (!scan.depth) {
                    end = pos;
                    break;
                }
                if (scan.depth < 0) break;
                if (scan.quoted_subs.len && array_last(&scan.quoted_subs) == scan.depth) {
                    scan.quoted_subs.len--;
                    size_t quote_end = open_quote(&scan, pos, '"', true);
                    if (quote_end == SIZE_MAX) break;
                    pos = quote_end;
                }
            }
            token_begin = fish_token_delimiter(c, pos + 1 < len ? text[pos + 1] : 0);
        } else {
            escaped = false;
            token_begin = false;
        }
        pos++;
    }
    array_free(&scan.quoted_subs);
    if (scan.depth < 0 || (scan.depth > 0 && !allow_incomplete)) return -1;
    if (begin == SIZE_MAX) return 0;
    *out = (FishCmdsub){begin, scan.depth ? len : end + 1, scan.depth ? 0u : 1u};
    *cursor = out->end;
    return 1;
}

void fish_decode_utf8(StrView text, void (*emit)(void *ctx, char32_t codepoint, size_t byte), void *ctx) {
    size_t i = 0;
    while (i < text.len) {
        unsigned char b0 = (unsigned char)text.ptr[i];
        size_t n = 0;
        char32_t cp = 0;
        if (b0 < 0x80) {
            n = 1;
            cp = b0;
        } else if ((b0 & 0xE0) == 0xC0) {
            n = 2;
            cp = b0 & 0x1Fu;
        } else if ((b0 & 0xF0) == 0xE0) {
            n = 3;
            cp = b0 & 0x0Fu;
        } else if ((b0 & 0xF8) == 0xF0) {
            n = 4;
            cp = b0 & 0x07u;
        }
        bool ok = n > 0 && i + n <= text.len;
        for (size_t k = 1; ok && k < n; k++) {
            unsigned char b = (unsigned char)text.ptr[i + k];
            if ((b & 0xC0) != 0x80) ok = false;
            cp = (cp << 6) | (b & 0x3Fu);
        }
        if (ok) {
            if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
                (cp >= 0xD800 && cp <= 0xDFFF))
                ok = false;
        }
        if (!ok) {
            n = 1;
            cp = FISH_ENCODE_DIRECT_BASE + b0;
        }
        emit(ctx, cp, i);
        i += n;
    }
}

static char32_t char_at(const char32_t *text, size_t len, size_t index) {
    return index < len ? text[index] : 0;
}

static bool take(const char32_t *text, size_t len, size_t *index, char32_t c) {
    if (char_at(text, len, *index) != c) return false;
    (*index)++;
    return true;
}

bool fish_pipe_or_redir(const char32_t *text, size_t len, FishPipeOrRedir *out) {
    size_t pos = 0;
    int64_t fd = -1;
    bool overflow = false;
    while (pos < len && text[pos] >= '0' && text[pos] <= '9') {
        if (!overflow) {
            if (fd < 0) fd = 0;
            fd = fd * 10 + (int64_t)(text[pos] - '0');
            if (fd > INT32_MAX) {
                fd = -1;
                overflow = true;
            }
        }
        pos++;
    }
    bool has_fd = pos != 0;
    FishPipeOrRedir token = {.fd = -1};
    char32_t op = char_at(text, len, pos);
    switch (op) {
        case '|':
            if (has_fd) return false;
            pos++;
            token.fd = 1;
            token.is_pipe = true;
            take(text, len, &pos, '&');
            break;
        case '>':
            pos++;
            take(text, len, &pos, '>');
            token.fd = has_fd ? (long)fd : 1;
            token.is_pipe = take(text, len, &pos, '|');
            if (!token.is_pipe && !take(text, len, &pos, '&')) take(text, len, &pos, '?');
            break;
        case '<':
            pos++;
            if (!take(text, len, &pos, '&')) take(text, len, &pos, '?');
            token.fd = has_fd ? (long)fd : 0;
            break;
        case '&':
            pos++;
            token.fd = 1;
            if (take(text, len, &pos, '|')) {
                token.is_pipe = true;
            } else if (take(text, len, &pos, '>')) {
                take(text, len, &pos, '>');
                take(text, len, &pos, '?');
            } else {
                return false;
            }
            break;
        default:
            return false;
    }
    token.consumed = pos;
    *out = token;
    return true;
}

size_t fish_assignment_equals(const char32_t *text, size_t len, FishNameChar valid) {
    if (!len || !valid(text[0])) return SIZE_MAX;
    for (size_t i = 1; i < len; i++) {
        if (text[i] == '=') return i;
        if (!valid(text[i])) break;
    }
    return SIZE_MAX;
}

bool fish_keyword_char(char32_t c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '\'' || c == '"' || c == '\\' || c == '\n' || c == '!';
}
