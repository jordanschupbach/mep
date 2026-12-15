// Pure-C core: the bodies of the `ed_internal_*` helpers declared in
// pure_c/editor_internal.h -- C++ `namespace editor_internal` (the inline
// helpers of src/editor_internal.h, and IsLispFiletype / LispNewlineIndent
// of src/editor.cpp:426-469). plans/PURE_C_SPRINT_PLAN.md S3.

#include "editor_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/fs.h"
#include "base/mem.h"
#include "base/thread.h"
#include "editor_org_cards.h"
#include "lisp_indent.h"

// Vim's word-class model: a "word" motion (w/b/e) stops at the boundary
// between any two of these three classes, so "foo.bar" is three words
// ("foo", ".", "bar") -- unlike a WORD motion (W/B/E), which only cares
// about whitespace vs. non-whitespace.
// (Reports whether a filetype (LspFiletype's bare extension) is Common
// Lisp: true for .lisp, .lsp, .cl and .asd.)
bool ed_internal_is_lisp_filetype(StrView ft) {
    return sv_eq(ft, SV_LIT("lisp")) || sv_eq(ft, SV_LIT("lsp")) || sv_eq(ft, SV_LIT("cl")) ||
           sv_eq(ft, SV_LIT("asd"));
}

// A new Common Lisp line's indentation. Unlike every other filetype's,
// it is not the previous line's plus or minus a level: it depends on
// every form still open above it (lisp_indent.h has the rules). Only the
// lines back to the enclosing top-level form can matter -- one that
// opens at column 0, the convention every Lisp editor relies on -- so
// that is all that is handed over, not the whole buffer on every Enter.
// `row` is the line the new one follows (-1 for a new first line), `head`
// the text of `row` that stays on it; returns the leading whitespace.
Str ed_internal_lisp_newline_indent(const StrList *lines, int row, StrView head) {
    Str out = STR_INIT;
    if (row < 0) return out;
    enum { kMaxLookback = 5000 };
    int start = row;
    while (start > 0 && row - start < kMaxLookback &&
           !(start < (int)lines->len && lines->items[(size_t)start].len != 0 &&
             lines->items[(size_t)start].ptr[0] == '('))
        start--;
    const size_t count = (size_t)(row - start) + 2;
    StrView *window = xmalloc(count * sizeof *window);
    size_t n = 0;
    for (int i = start; i < row; ++i) window[n++] = str_view(&lines->items[(size_t)i]);
    window[n++] = head;
    window[n++] = sv_make(NULL, 0);
    const int col = lisp_indent_for_line(window, n, (int)n - 1);
    free(window);
    for (int i = 0; i < (col > 0 ? col : 0); i++) str_push(&out, ' ');
    return out;
}

bool ed_internal_is_utf8_cont(char c) { return ((unsigned char)c & 0xC0) == 0x80; }

Str ed_internal_cad_lower_extension(StrView path) {
    Str out = STR_INIT;
    const size_t dot = sv_rfind_char(path, '.');
    if (dot == SV_NPOS) return out;
    out = str_from(sv_tail(path, dot + 1));
    for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)tolower((unsigned char)out.ptr[i]);
    return out;
}

// Splits file content into lines the same way std::getline does: a
// trailing newline does not produce a spurious empty final line, and a
// trailing '\r' (CRLF) is stripped from each line. Always at least one
// line, even for empty input.
StrList ed_internal_split_into_lines(StrView content) {
    StrList lines = STRLIST_INIT;
    size_t start = 0;
    while (start < content.len) {
        const size_t nl = sv_find_char(content, '\n', start);
        if (nl == SV_NPOS) {
            strlist_push(&lines, sv_tail(content, start));
            break;
        }
        StrView line = sv_sub(content, start, nl - start);
        if (line.len != 0 && line.ptr[line.len - 1] == '\r') line.len--;
        strlist_push(&lines, line);
        start = nl + 1;
    }
    if (lines.len == 0) strlist_push(&lines, SV_LIT(""));
    return lines;
}

// Reads a whole text file as lines, SplitIntoLines-style (a missing or
// unreadable file is an empty vector, which for an org todo file means
// "no items yet", not an error).
bool ed_internal_read_file_lines(StrView path, StrList *lines) {
    Str p = str_from(path);
    Str content = STR_INIT;
    const bool ok = fs_read_file(p.ptr ? p.ptr : "", &content);
    str_free(&p);
    if (!ok) {
        str_free(&content);
        return false;
    }
    StrList split = ed_internal_split_into_lines(str_view(&content));
    str_free(&content);
    strlist_free(lines);
    *lines = split;
    return true;
}

// The current local time as an org inactive-timestamp body
// (`YYYY-MM-DD Day HH:MM`).
Str ed_internal_format_org_timestamp_now(void) {
    time_t now = time(NULL);
    struct tm tmv;
    memset(&tmv, 0, sizeof tmv);
    localtime_r(&now, &tmv);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %a %H:%M", &tmv);
    return str_from_cstr(buf);
}

// Calendar/time-of-day fields (in local time) as a time_t, seconds 0 and
// DST auto-detected.
time_t ed_internal_make_local_time(int y, int mo, int d, int hh, int mm) {
    struct tm tmv;
    memset(&tmv, 0, sizeof tmv);
    tmv.tm_year = y - 1900;
    tmv.tm_mon = mo - 1;
    tmv.tm_mday = d;
    tmv.tm_hour = hh;
    tmv.tm_min = mm;
    tmv.tm_sec = 0;
    tmv.tm_isdst = -1;
    return mktime(&tmv);
}

// gfx::GetCharPressed() yields full Unicode codepoints (raylib's char callback,
// not a raw keycode), so a PDF search query typed via HandlePdfSearchInput
// needs to UTF-8-encode anything beyond ASCII itself. (Not
// str_push_codepoint: that one encodes surrogates and out-of-range values
// as U+FFFD, this one encodes them as is, as the C++ did.)
void ed_internal_append_utf8(Str *s, int cp) {
    if (cp < 0x80) {
        str_push(s, (char)cp);
    } else if (cp < 0x800) {
        str_push(s, (char)(0xC0 | (cp >> 6)));
        str_push(s, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_push(s, (char)(0xE0 | (cp >> 12)));
        str_push(s, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(s, (char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(s, (char)(0xF0 | (cp >> 18)));
        str_push(s, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(s, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(s, (char)(0x80 | (cp & 0x3F)));
    }
}

// Seconds since an arbitrary fixed point, for the debounce above. Only
// differences are ever used, so the epoch does not matter.
double ed_internal_monotonic_seconds(void) { return (double)time_monotonic_ns() / 1e9; }

// UTF-8 helpers for the cell editor, whose caret is a byte offset that
// must only ever sit on a character boundary.
size_t ed_internal_utf8_prev_boundary(StrView s, size_t i) {
    if (i == 0) return 0;
    i--;
    while (i > 0 && ((unsigned char)s.ptr[i] & 0xC0) == 0x80) i--;
    return i;
}

size_t ed_internal_utf8_next_boundary(StrView s, size_t i) {
    if (i >= s.len) return s.len;
    i++;
    while (i < s.len && ((unsigned char)s.ptr[i] & 0xC0) == 0x80) i++;
    return i;
}

// Whether `lit` appears case-insensitively at `pos` of `s`.
bool ed_internal_match_ci_literal(StrView s, size_t pos, StrView lit) {
    if (pos + lit.len > s.len) return false;
    for (size_t k = 0; k < lit.len; k++) {
        if (tolower((unsigned char)s.ptr[pos + k]) != tolower((unsigned char)lit.ptr[k])) return false;
    }
    return true;
}

// The position of the first non-whitespace character at or after `pos`
// (or s.len).
size_t ed_internal_skip_ws(StrView s, size_t pos) {
    while (pos < s.len && isspace((unsigned char)s.ptr[pos])) pos++;
    return pos;
}

// `#+begin_<word>` / `#+end_<word>`, case- and indent-insensitively.
// `rest` is whatever follows the word on the line (the language and
// header args, for a src block). (editor_org_cards.c.)
bool ed_internal_parse_org_block_marker(StrView line, bool *is_begin, Str *word, Str *rest) {
    Str w = STR_INIT, r = STR_INIT;
    const bool ok = editor_org_parse_block_marker(line, is_begin, &w, &r);
    if (ok) {
        str_free(word);
        *word = w;
        str_free(rest);
        *rest = r;
    } else {
        str_free(&w);
        str_free(&r);
    }
    return ok;
}
