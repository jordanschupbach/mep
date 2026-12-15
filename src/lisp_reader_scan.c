// Structural scanning and recovery for the Common Lisp reader.
#include "lisp_reader_scan.h"

#include "lisp_reader_tokens.h"

size_t lisp_reader_block_comment_end(StrView text, size_t body, bool *closed) {
    size_t pos = body;
    size_t depth = 1;
    while (pos < text.len && depth) {
        if (text.ptr[pos] == '|' && pos + 1 < text.len && text.ptr[pos + 1] == '#') {
            --depth;
            pos += 2;
        } else if (text.ptr[pos] == '#' && pos + 1 < text.len && text.ptr[pos + 1] == '|') {
            ++depth;
            pos += 2;
        } else {
            ++pos;
        }
    }
    if (closed) *closed = depth == 0;
    return pos;
}

static size_t quoted_end(StrView text, size_t start) {
    char quote = text.ptr[start];
    size_t pos = start + 1;
    while (pos < text.len && text.ptr[pos] != quote) pos += text.ptr[pos] == '\\' ? 2u : 1u;
    return pos + 1;
}

static size_t line_end(StrView text, size_t start) {
    size_t pos = sv_find_char(text, '\n', start);
    return pos == SV_NPOS ? text.len : pos;
}

bool lisp_reader_parens_balance(StrView text) {
    size_t depth = 0;
    size_t pos = 0;
    while (pos < text.len) {
        char ch = text.ptr[pos];
        if (ch == '\\') {
            pos += 2;
        } else if (ch == '#' && pos + 1 < text.len && text.ptr[pos + 1] == '\\') {
            pos += 3;
        } else if (ch == '#' && pos + 1 < text.len && text.ptr[pos + 1] == '|') {
            pos = lisp_reader_block_comment_end(text, pos + 2, NULL);
        } else if (ch == '"' || ch == '|') {
            pos = quoted_end(text, pos);
        } else if (ch == ';') {
            pos = line_end(text, pos);
        } else {
            if (ch == '(') ++depth;
            if (ch == ')') {
                if (!depth) return false;
                --depth;
            }
            ++pos;
        }
    }
    return depth == 0;
}

size_t lisp_reader_line_at(const size_t *starts, size_t count, size_t offset) {
    if (!count) return 0;
    size_t left = 0;
    size_t right = count;
    while (left < right) {
        size_t mid = left + (right - left) / 2;
        if (starts[mid] <= offset) left = mid + 1;
        else right = mid;
    }
    return left ? left - 1 : 0;
}

bool lisp_reader_definition_head(StrView text, size_t offset) {
    char name[24];
    size_t len = 0;
    for (size_t i = offset; i < text.len && len < sizeof name; ++i) {
        char ch = text.ptr[i];
        if (lisp_reader_is_whitespace(ch) || lisp_reader_is_terminating(ch)) break;
        name[len++] = lisp_reader_upcase_ascii(ch);
    }
    StrView head = sv_make(name, len);
    if (sv_starts_with(head, SV_LIT("CL:"))) head = sv_tail(head, 3);
    return sv_starts_with(head, SV_LIT("DEF")) || sv_eq_cstr(head, "IN-PACKAGE") || sv_eq_cstr(head, "EVAL-WHEN");
}

size_t lisp_reader_skip_raw_form(StrView text, size_t offset) {
    size_t depth = 0;
    size_t pos = offset;
    while (pos < text.len) {
        char ch = text.ptr[pos];
        if (ch == '\\' || (ch == '#' && pos + 1 < text.len && text.ptr[pos + 1] == '\\')) {
            pos += ch == '\\' ? 2u : 3u;
            continue;
        }
        if (ch == '"') {
            pos = quoted_end(text, pos);
            continue;
        }
        if (ch == ';') {
            pos = line_end(text, pos);
            continue;
        }
        if (ch == '(') ++depth;
        if (ch == ')') {
            if (!depth) return pos;
            ++pos;
            if (--depth == 0) return pos;
            continue;
        }
        ++pos;
        if (!depth && lisp_reader_is_whitespace(ch)) return pos;
    }
    return text.len;
}
