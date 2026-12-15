#include "lisp_reader_atoms.h"

#include "lisp_reader_tokens.h"

LispReaderString lisp_reader_read_string(StrView text, size_t start) {
    LispReaderString result = {0};
    size_t pos = start + 1;
    while (pos < text.len) {
        char ch = text.ptr[pos++];
        if (ch == '\\' && pos < text.len) {
            str_push(&result.value, text.ptr[pos++]);
        } else if (ch == '"') {
            result.closed = true;
            break;
        } else {
            str_push(&result.value, ch);
        }
    }
    result.end = pos;
    return result;
}

LispReaderToken lisp_reader_scan_token(StrView text, size_t start) {
    LispReaderToken token = {.start = start, .pending_escape = SV_NPOS};
    size_t pos = start;
    while (pos < text.len) {
        char ch = text.ptr[pos];
        if (token.pending_escape != SV_NPOS) {
            ++pos;
            if (ch == '|') {
                token.pending_escape = SV_NPOS;
            } else {
                if (ch == '\\' && pos < text.len) ch = text.ptr[pos++];
                str_push(&token.canonical, ch);
            }
            continue;
        }

        if (lisp_reader_is_whitespace(ch) || lisp_reader_is_terminating(ch)) break;
        ++pos;
        if (ch == '|') {
            token.pending_escape = pos - 1;
            token.escaped = true;
        } else if (ch == '\\') {
            token.escaped = true;
            if (pos < text.len) str_push(&token.canonical, text.ptr[pos++]);
        } else {
            if (ch == ':') {
                if (token.colon_count == 0) token.first_colon = token.canonical.len;
                if (token.colon_count == 1) token.second_colon = token.canonical.len;
                ++token.colon_count;
            }
            str_push(&token.canonical, lisp_reader_upcase_ascii(ch));
        }
    }
    token.end = pos;
    token.raw = sv_sub(text, start, pos - start);
    return token;
}

size_t lisp_reader_symbol_name_offset(StrView raw, size_t canonical_offset) {
    size_t pos = 0;
    size_t canonical = 0;
    while (pos < raw.len && canonical < canonical_offset) {
        char ch = raw.ptr[pos++];
        if (ch == '|') continue;
        if (ch == '\\') ++pos;
        ++canonical;
    }
    return pos;
}
