// The email client's pure half (mail.h).

// Must precede every system header: localtime_r under -std=c17.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "mail.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"
#include "json.h"

// The build's own OAuth clients (CMakeLists.txt); absent in builds that
// don't generate it (the unit test), which then have none.
#if defined(__has_include)
#if __has_include("mail_oauth_clients.h")
#include "mail_oauth_clients.h"
#endif
#endif
#ifndef MEP_GOOGLE_OAUTH_CLIENT_ID
#define MEP_GOOGLE_OAUTH_CLIENT_ID ""
#define MEP_GOOGLE_OAUTH_CLIENT_SECRET ""
#define MEP_MICROSOFT_OAUTH_CLIENT_ID ""
#endif

#if defined(_WIN32)
#include "platform_compat.h"
#else
#include <sys/stat.h>
#endif

// --- Small helpers ------------------------------------------------------

#define NPOS SV_NPOS

static StrView sv_of(const Str *s) { return sv_make(s->ptr ? s->ptr : "", s->len); }
static StrView svc(const char *c) { return sv_from_cstr(c); }

Str mail_lower(StrView s) {
    Str out = str_from(s);
    for (size_t i = 0; i < out.len; i++) out.ptr[i] = (char)tolower((unsigned char)out.ptr[i]);
    return out;
}

static StrView trim_view(StrView s) {
    size_t b = 0, e = s.len;
    while (b < e && isspace((unsigned char)s.ptr[b])) b++;
    while (e > b && isspace((unsigned char)s.ptr[e - 1])) e--;
    return sv_make(s.ptr + b, e - b);
}

Str mail_trim(StrView s) { return str_from(trim_view(s)); }

static bool iequals(StrView a, StrView b) {
    if (a.len != b.len) return false;
    for (size_t i = 0; i < a.len; i++) {
        if (tolower((unsigned char)a.ptr[i]) != tolower((unsigned char)b.ptr[i])) return false;
    }
    return true;
}

static bool iequals_c(StrView a, const char *b) { return iequals(a, svc(b)); }

static bool istarts_with(StrView s, StrView prefix) {
    return s.len >= prefix.len && iequals(sv_make(s.ptr, prefix.len), prefix);
}

static bool starts_with_c(StrView s, const char *prefix) { return sv_starts_with(s, svc(prefix)); }

static size_t find_sv(StrView s, const char *needle, size_t from) {
    if (from > s.len) return NPOS;
    return sv_find(s, svc(needle), from);
}

static void str_set_cstr(Str *s, const char *c) { str_set(s, svc(c)); }

/** @brief Moves `*src` into `*dst` (freeing what `dst` held); `src` is left empty. */
static void str_move(Str *dst, Str *src) {
    str_free(dst);
    *dst = *src;
    str_init(src);
}

static void append_utf8(Str *out, uint32_t cp) {
    if (cp < 0x80) {
        str_push(out, (char)cp);
    } else if (cp < 0x800) {
        str_push(out, (char)(0xC0 | (cp >> 6)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_push(out, (char)(0xE0 | (cp >> 12)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x110000) {
        str_push(out, (char)(0xF0 | (cp >> 18)));
        str_push(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(out, (char)(0x80 | (cp & 0x3F)));
    } else {
        append_utf8(out, 0xFFFD);
    }
}

// Decodes one code point at s[*i]; advances *i. Invalid sequences yield
// U+FFFD and consume one byte.
static uint32_t next_code_point(StrView s, size_t *i) {
    const unsigned char c = (unsigned char)s.ptr[*i];
    size_t len = 0;
    uint32_t cp = 0;
    if (c < 0x80) {
        (*i)++;
        return c;
    } else if ((c & 0xE0) == 0xC0) {
        len = 2;
        cp = c & 0x1Fu;
    } else if ((c & 0xF0) == 0xE0) {
        len = 3;
        cp = c & 0x0Fu;
    } else if ((c & 0xF8) == 0xF0) {
        len = 4;
        cp = c & 0x07u;
    } else {
        (*i)++;
        return 0xFFFD;
    }
    if (*i + len > s.len) {
        (*i)++;
        return 0xFFFD;
    }
    for (size_t k = 1; k < len; k++) {
        const unsigned char cc = (unsigned char)s.ptr[*i + k];
        if ((cc & 0xC0) != 0x80) {
            (*i)++;
            return 0xFFFD;
        }
        cp = (cp << 6) | (cc & 0x3Fu);
    }
    const bool overlong = (len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000);
    if (overlong || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        (*i)++;
        return 0xFFFD;
    }
    *i += len;
    return cp;
}

static bool is_valid_utf8(StrView s) {
    size_t i = 0;
    while (i < s.len) {
        const unsigned char c = (unsigned char)s.ptr[i];
        size_t before = i;
        uint32_t cp = next_code_point(s, &i);
        if (cp == 0xFFFD && !(c == 0xEF && i - before == 3)) return false;
    }
    return true;
}

static Str sanitize_utf8(StrView s) {
    Str out = STR_INIT;
    str_reserve(&out, s.len);
    size_t i = 0;
    while (i < s.len) append_utf8(&out, next_code_point(s, &i));
    return out;
}

// Windows-1252's 0x80..0x9F block (the rest is ISO-8859-1).
static const uint16_t kCp1252High[32] = {0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
                                         0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
                                         0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
                                         0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178};

static Str single_byte_to_utf8(StrView bytes, int table) {
    // table: 0 = ISO-8859-1, 1 = Windows-1252, 2 = ISO-8859-15
    Str out = STR_INIT;
    str_reserve(&out, bytes.len);
    for (size_t k = 0; k < bytes.len; k++) {
        const unsigned char c = (unsigned char)bytes.ptr[k];
        uint32_t cp = c;
        if (table == 1 && c >= 0x80 && c < 0xA0) cp = kCp1252High[c - 0x80];
        if (table == 2) {
            switch (c) {
                case 0xA4: cp = 0x20AC; break;
                case 0xA6: cp = 0x0160; break;
                case 0xA8: cp = 0x0161; break;
                case 0xB4: cp = 0x017D; break;
                case 0xB8: cp = 0x017E; break;
                case 0xBC: cp = 0x0152; break;
                case 0xBD: cp = 0x0153; break;
                case 0xBE: cp = 0x0178; break;
                default: break;
            }
        }
        append_utf8(&out, cp);
    }
    return out;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

// --- Encodings ----------------------------------------------------------

typedef struct B64Out {
    Str *out;
    size_t wrap, col;
} B64Out;

static void b64_put(B64Out *o, char c) {
    str_push(o->out, c);
    if (o->wrap && ++o->col == o->wrap) {
        str_append_cstr(o->out, "\r\n");
        o->col = 0;
    }
}

Str mail_base64_encode(StrView in, size_t wrap) {
    Str out = STR_INIT;
    str_reserve(&out, (in.len + 2) / 3 * 4 + (wrap ? in.len / wrap * 2 + 2 : 0));
    B64Out o = {&out, wrap, 0};
    const unsigned char *p = (const unsigned char *)in.ptr;
    size_t i = 0;
    for (; i + 2 < in.len; i += 3) {
        const uint32_t v = ((uint32_t)p[i] << 16) | ((uint32_t)p[i + 1] << 8) | (uint32_t)p[i + 2];
        b64_put(&o, kB64[(v >> 18) & 63]);
        b64_put(&o, kB64[(v >> 12) & 63]);
        b64_put(&o, kB64[(v >> 6) & 63]);
        b64_put(&o, kB64[v & 63]);
    }
    if (i < in.len) {
        uint32_t v = (uint32_t)p[i] << 16;
        if (i + 1 < in.len) v |= (uint32_t)p[i + 1] << 8;
        b64_put(&o, kB64[(v >> 18) & 63]);
        b64_put(&o, kB64[(v >> 12) & 63]);
        b64_put(&o, i + 1 < in.len ? kB64[(v >> 6) & 63] : '=');
        b64_put(&o, '=');
    }
    if (wrap && o.col != 0) str_append_cstr(&out, "\r\n");
    return out;
}

Str mail_base64_decode(StrView in) {
    Str out = STR_INIT;
    str_reserve(&out, in.len * 3 / 4);
    uint32_t acc = 0;
    int bits = 0;
    for (size_t k = 0; k < in.len; k++) {
        const char c = in.ptr[k];
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else if (c == '=') break;
        else continue;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            str_push(&out, (char)((acc >> bits) & 0xFF));
        }
    }
    return out;
}

Str mail_qp_decode(StrView in, bool header) {
    Str out = STR_INIT;
    str_reserve(&out, in.len);
    for (size_t i = 0; i < in.len; i++) {
        const char c = in.ptr[i];
        if (c == '=') {
            // Soft line break: "=", optional whitespace, then (CR)LF or the end.
            size_t j = i + 1;
            while (j < in.len && (in.ptr[j] == ' ' || in.ptr[j] == '\t')) j++;
            if (j >= in.len) break;
            if (in.ptr[j] == '\r' || in.ptr[j] == '\n') {
                if (in.ptr[j] == '\r' && j + 1 < in.len && in.ptr[j + 1] == '\n') j++;
                i = j;
                continue;
            }
            const int hi = i + 1 < in.len ? hex_val(in.ptr[i + 1]) : -1;
            const int lo = i + 2 < in.len ? hex_val(in.ptr[i + 2]) : -1;
            if (hi >= 0 && lo >= 0) {
                str_push(&out, (char)(hi * 16 + lo));
                i += 2;
                continue;
            }
            str_push(&out, '=');
        } else if (header && c == '_') {
            str_push(&out, ' ');
        } else {
            str_push(&out, c);
        }
    }
    return out;
}

static void qp_emit(Str *out, size_t *col, const char *piece, size_t n) {
    if (*col + n > 75) {
        str_append_cstr(out, "=\r\n");
        *col = 0;
    }
    str_append_n(out, piece, n);
    *col += n;
}

Str mail_qp_encode(StrView in) {
    static const char kHex[] = "0123456789ABCDEF";
    Str out = STR_INIT;
    str_reserve(&out, in.len + in.len / 8);
    size_t col = 0;
    size_t i = 0;
    while (i < in.len) {
        const char c = in.ptr[i];
        if (c == '\r' && i + 1 < in.len && in.ptr[i + 1] == '\n') {
            i++;
            continue;
        }
        if (c == '\n') {
            str_append_cstr(&out, "\r\n");
            col = 0;
            i++;
            continue;
        }
        const unsigned char u = (unsigned char)c;
        const bool at_eol = i + 1 >= in.len || in.ptr[i + 1] == '\n' || in.ptr[i + 1] == '\r';
        const bool literal = (u >= 33 && u <= 126 && u != '=') || ((u == ' ' || u == '\t') && !at_eol);
        // A leading '.' is quoted too: some relays still choke on a lone "." line.
        if (literal && !(c == '.' && col == 0)) {
            qp_emit(&out, &col, &c, 1);
        } else {
            const char esc[3] = {'=', kHex[u >> 4], kHex[u & 15]};
            qp_emit(&out, &col, esc, 3);
        }
        i++;
    }
    return out;
}

Str mail_to_utf8(StrView bytes, StrView charset_in) {
    Str cs = mail_lower(trim_view(charset_in));
    if (cs.len >= 2 && cs.ptr[0] == '"' && cs.ptr[cs.len - 1] == '"') {
        str_erase(&cs, cs.len - 1, 1);
        str_erase(&cs, 0, 1);
    }
    const StrView c = sv_of(&cs);
    Str out;
    if (sv_eq_cstr(c, "iso-8859-1") || sv_eq_cstr(c, "latin1") || sv_eq_cstr(c, "iso8859-1") || sv_eq_cstr(c, "l1") ||
        sv_eq_cstr(c, "iso_8859-1")) {
        out = single_byte_to_utf8(bytes, 0);
    } else if (sv_eq_cstr(c, "windows-1252") || sv_eq_cstr(c, "cp1252") || sv_eq_cstr(c, "x-cp1252")) {
        out = single_byte_to_utf8(bytes, 1);
    } else if (sv_eq_cstr(c, "iso-8859-15") || sv_eq_cstr(c, "latin9") || sv_eq_cstr(c, "iso8859-15")) {
        out = single_byte_to_utf8(bytes, 2);
    } else if (c.len == 0 || sv_eq_cstr(c, "utf-8") || sv_eq_cstr(c, "utf8") || sv_eq_cstr(c, "us-ascii") ||
               sv_eq_cstr(c, "ascii")) {
        if (is_valid_utf8(bytes)) out = str_from(bytes);
        // Mislabeled mail is common: 8-bit text claiming ASCII/UTF-8 is
        // nearly always Windows-1252.
        else out = starts_with_c(c, "utf") ? sanitize_utf8(bytes) : single_byte_to_utf8(bytes, 1);
    } else if (is_valid_utf8(bytes)) {
        out = str_from(bytes);
    } else {
        out = single_byte_to_utf8(bytes, 1);
    }
    str_free(&cs);
    return out;
}

Str mail_decode_header_words(StrView v) {
    Str out = STR_INIT;
    size_t i = 0;
    bool last_was_word = false;
    Str pending_ws = STR_INIT;
    while (i < v.len) {
        if (v.ptr[i] == '=' && i + 1 < v.len && v.ptr[i + 1] == '?') {
            // =?charset?enc?text?=
            const size_t q1 = sv_find_char(v, '?', i + 2);
            const size_t q2 = q1 == NPOS ? q1 : sv_find_char(v, '?', q1 + 1);
            const size_t end = q2 == NPOS ? q2 : find_sv(v, "?=", q2 + 1);
            if (end != NPOS && q2 == q1 + 2) {
                StrView charset = sv_make(v.ptr + i + 2, q1 - i - 2);
                const size_t star = sv_find_char(charset, '*', 0);  // RFC 2231 language suffix
                if (star != NPOS) charset.len = star;
                const char enc = (char)toupper((unsigned char)v.ptr[q1 + 1]);
                const StrView text = sv_make(v.ptr + q2 + 1, end - q2 - 1);
                Str bytes;
                if (enc == 'B') bytes = mail_base64_decode(text);
                else if (enc == 'Q') bytes = mail_qp_decode(text, true);
                else bytes = str_from(text);
                if (!last_was_word) str_append(&out, sv_of(&pending_ws));
                str_clear(&pending_ws);
                Str u = mail_to_utf8(sv_of(&bytes), charset);
                str_append(&out, sv_of(&u));
                str_free(&u);
                str_free(&bytes);
                last_was_word = true;
                i = end + 2;
                continue;
            }
        }
        const char ch = v.ptr[i];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            str_push(&pending_ws, ch == '\t' || ch == ' ' ? ch : ' ');
            i++;
            continue;
        }
        str_append(&out, sv_of(&pending_ws));
        str_clear(&pending_ws);
        last_was_word = false;
        // A run of ordinary text up to the next whitespace or encoded word.
        size_t j = i;
        while (j < v.len && v.ptr[j] != ' ' && v.ptr[j] != '\t' && v.ptr[j] != '\r' && v.ptr[j] != '\n' &&
               !(v.ptr[j] == '=' && j + 1 < v.len && v.ptr[j + 1] == '?' && j > i)) {
            j++;
        }
        if (j == i) j = i + 1;
        Str u = mail_to_utf8(sv_make(v.ptr + i, j - i), SV_LIT("utf-8"));
        str_append(&out, sv_of(&u));
        str_free(&u);
        i = j;
    }
    str_append(&out, sv_of(&pending_ws));
    str_free(&pending_ws);
    Str r = mail_trim(sv_of(&out));
    str_free(&out);
    return r;
}

Str mail_encode_header_words(StrView v) {
    bool plain = true;
    for (size_t k = 0; k < v.len; k++) {
        const unsigned char u = (unsigned char)v.ptr[k];
        if (u >= 0x80 || (u < 0x20 && v.ptr[k] != '\t')) plain = false;
    }
    if (plain && find_sv(v, "=?", 0) == NPOS) return str_from(v);
    // Split on code point boundaries so each word decodes on its own:
    // "=?UTF-8?B?" + base64 + "?=" must stay within 75 chars, which is 45
    // raw bytes of base64 input.
    Str out = STR_INIT;
    size_t i = 0;
    while (i < v.len) {
        size_t j = i;
        while (j < v.len) {
            size_t k = j;
            next_code_point(v, &k);
            if (k - i > 45) break;
            j = k;
        }
        if (j == i) j = i + 1;
        if (out.len) str_append_cstr(&out, "\r\n ");
        Str b = mail_base64_encode(sv_make(v.ptr + i, j - i), 0);
        str_append_cstr(&out, "=?UTF-8?B?");
        str_append(&out, sv_of(&b));
        str_append_cstr(&out, "?=");
        str_free(&b);
        i = j;
    }
    return out;
}

Str mail_decode_mailbox_name(StrView s) {
    Str out = STR_INIT;
    size_t i = 0;
    while (i < s.len) {
        if (s.ptr[i] != '&') {
            str_push(&out, s.ptr[i++]);
            continue;
        }
        const size_t end = sv_find_char(s, '-', i + 1);
        if (end == NPOS) {
            str_append(&out, sv_tail(s, i));
            break;
        }
        if (end == i + 1) {
            str_push(&out, '&');
            i = end + 1;
            continue;
        }
        Str b64 = str_from(sv_make(s.ptr + i + 1, end - i - 1));
        for (size_t k = 0; k < b64.len; k++) {
            if (b64.ptr[k] == ',') b64.ptr[k] = '/';
        }
        Str utf16 = mail_base64_decode(sv_of(&b64));
        const unsigned char *p = (const unsigned char *)str_cstr(&utf16);
        for (size_t k = 0; k + 1 < utf16.len; k += 2) {
            uint32_t u = ((uint32_t)p[k] << 8) | (uint32_t)p[k + 1];
            if (u >= 0xD800 && u <= 0xDBFF && k + 3 < utf16.len) {
                const uint32_t lo = ((uint32_t)p[k + 2] << 8) | (uint32_t)p[k + 3];
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                    k += 2;
                }
            }
            append_utf8(&out, u);
        }
        str_free(&utf16);
        str_free(&b64);
        i = end + 1;
    }
    return out;
}

static void mbox_flush(Str *out, Str *utf16) {
    if (utf16->len == 0) return;
    Str b = mail_base64_encode(sv_of(utf16), 0);
    while (b.len && b.ptr[b.len - 1] == '=') str_truncate(&b, b.len - 1);
    for (size_t k = 0; k < b.len; k++) {
        if (b.ptr[k] == '/') b.ptr[k] = ',';
    }
    str_push(out, '&');
    str_append(out, sv_of(&b));
    str_push(out, '-');
    str_free(&b);
    str_clear(utf16);
}

static void put16(Str *utf16, uint32_t u) {
    str_push(utf16, (char)((u >> 8) & 0xFF));
    str_push(utf16, (char)(u & 0xFF));
}

Str mail_encode_mailbox_name(StrView s) {
    Str out = STR_INIT;
    Str utf16 = STR_INIT;
    size_t i = 0;
    while (i < s.len) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if (c >= 0x20 && c < 0x7F) {
            mbox_flush(&out, &utf16);
            if (c == '&') str_append_cstr(&out, "&-");
            else str_push(&out, (char)c);
            i++;
            continue;
        }
        uint32_t cp = next_code_point(s, &i);
        if (cp >= 0x10000) {
            cp -= 0x10000;
            put16(&utf16, 0xD800 + (cp >> 10));
            put16(&utf16, 0xDC00 + (cp & 0x3FF));
        } else {
            put16(&utf16, cp);
        }
    }
    mbox_flush(&out, &utf16);
    str_free(&utf16);
    return out;
}

// --- RFC 5322 -----------------------------------------------------------

void mail_header_list_free(MailHeaderList *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].name);
        str_free(&l->items[i].value);
    }
    array_free(l);
}

void mail_parse_headers(StrView block, MailHeaderList *out) {
    size_t pos = 0;
    while (pos < block.len) {
        size_t eol = sv_find_char(block, '\n', pos);
        if (eol == NPOS) eol = block.len;
        StrView line = sv_make(block.ptr + pos, eol - pos);
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        pos = eol + 1;
        if (line.len == 0) break;
        if (line.ptr[0] == ' ' || line.ptr[0] == '\t') {
            if (out->len) {
                Str *v = &array_last(out).value;
                str_push(v, ' ');
                str_append(v, trim_view(line));
            }
            continue;
        }
        const size_t colon = sv_find_char(line, ':', 0);
        if (colon == NPOS || colon == 0) continue;
        MailHeader h;
        h.name = str_from(trim_view(sv_make(line.ptr, colon)));
        h.value = str_from(trim_view(sv_tail(line, colon + 1)));
        array_push(out, h);
    }
}

StrView mail_header_value(const MailHeaderList *headers, StrView name) {
    for (size_t i = 0; i < headers->len; i++) {
        if (iequals(sv_of(&headers->items[i].name), name)) return sv_of(&headers->items[i].value);
    }
    return sv_make("", 0);
}

void mail_address_free(MailAddress *a) {
    str_free(&a->name);
    str_free(&a->email);
}

void mail_address_list_free(MailAddressList *l) {
    for (size_t i = 0; i < l->len; i++) mail_address_free(&l->items[i]);
    array_free(l);
}

void mail_address_list_push(MailAddressList *l, StrView name, StrView email) {
    MailAddress a;
    a.name = str_from(name);
    a.email = str_from(email);
    array_push(l, a);
}

static void address_list_copy(MailAddressList *dst, const MailAddressList *src) {
    for (size_t i = 0; i < src->len; i++)
        mail_address_list_push(dst, sv_of(&src->items[i].name), sv_of(&src->items[i].email));
}

Str mail_address_display(const MailAddress *a) {
    if (a->name.len == 0) return str_from(sv_of(&a->email));
    if (a->email.len == 0) return str_from(sv_of(&a->name));
    Str out = str_from(sv_of(&a->name));
    str_append_cstr(&out, " <");
    str_append(&out, sv_of(&a->email));
    str_push(&out, '>');
    return out;
}

Str mail_address_short(const MailAddress *a) { return str_from(a->name.len == 0 ? sv_of(&a->email) : sv_of(&a->name)); }

void mail_parse_address_list(StrView v, MailAddressList *out) {
    // Split on commas outside quotes, angle brackets and comments; a group
    // ("team: a@x, b@y;") contributes its members.
    StrList parts = STRLIST_INIT;
    Str cur = STR_INIT;
    bool in_quote = false;
    int angle = 0, paren = 0;
    for (size_t i = 0; i < v.len; i++) {
        const char c = v.ptr[i];
        if (in_quote) {
            str_push(&cur, c);
            if (c == '\\' && i + 1 < v.len) {
                str_push(&cur, v.ptr[++i]);
            } else if (c == '"') {
                in_quote = false;
            }
            continue;
        }
        if (c == '"') in_quote = true;
        else if (c == '<') angle++;
        else if (c == '>' && angle > 0) angle--;
        else if (c == '(') paren++;
        else if (c == ')' && paren > 0) paren--;
        if ((c == ',' || c == ';') && angle == 0 && paren == 0) {
            strlist_push(&parts, sv_of(&cur));
            str_clear(&cur);
            continue;
        }
        if (c == ':' && angle == 0 && paren == 0) {
            str_clear(&cur);  // group name -- the members follow
            continue;
        }
        str_push(&cur, c);
    }
    strlist_push(&parts, sv_of(&cur));
    str_free(&cur);
    for (size_t pi = 0; pi < parts.len; pi++) {
        const StrView p = trim_view(sv_of(&parts.items[pi]));
        if (p.len == 0) continue;
        MailAddress a = {STR_INIT, STR_INIT};
        const size_t lt = sv_rfind_char(p, '<');
        const size_t gt = sv_rfind_char(p, '>');
        Str name_part = STR_INIT;
        if (lt != NPOS && gt != NPOS && gt > lt) {
            a.email = str_from(trim_view(sv_make(p.ptr + lt + 1, gt - lt - 1)));
            name_part = str_from(trim_view(sv_make(p.ptr, lt)));
        } else {
            // bare addr-spec, maybe with a "(Name)" comment
            const size_t lp = sv_find_char(p, '(', 0);
            const size_t rp = sv_rfind_char(p, ')');
            if (lp != NPOS && rp != NPOS && rp > lp) {
                name_part = str_from(sv_make(p.ptr + lp + 1, rp - lp - 1));
                Str joined = str_from(sv_make(p.ptr, lp));
                str_append(&joined, sv_tail(p, rp + 1));
                a.email = mail_trim(sv_of(&joined));
                str_free(&joined);
            } else {
                a.email = str_from(p);
            }
        }
        // Strip quotes (unescaping), then decode encoded words.
        Str unq = STR_INIT;
        bool q = false;
        for (size_t i = 0; i < name_part.len; i++) {
            const char c = name_part.ptr[i];
            if (c == '"') {
                q = !q;
                continue;
            }
            if (q && c == '\\' && i + 1 < name_part.len) {
                str_push(&unq, name_part.ptr[++i]);
                continue;
            }
            str_push(&unq, c);
        }
        a.name = mail_decode_header_words(sv_of(&unq));
        str_free(&unq);
        str_free(&name_part);
        if (sv_find_char(sv_of(&a.email), '@', 0) == NPOS && a.name.len == 0 &&
            sv_find_char(sv_of(&a.email), ' ', 0) != NPOS) {
            mail_address_free(&a);
            continue;  // not an address at all
        }
        if (sv_eq(sv_of(&a.name), sv_of(&a.email))) str_clear(&a.name);
        if (a.email.len || a.name.len) array_push(out, a);
        else mail_address_free(&a);
    }
    strlist_free(&parts);
}

Str mail_format_address_list(const MailAddress *addrs, size_t n) {
    Str out = STR_INIT;
    for (size_t ai = 0; ai < n; ai++) {
        const MailAddress *a = &addrs[ai];
        if (out.len) str_append_cstr(&out, ", ");
        if (a->name.len == 0) {
            str_append(&out, sv_of(&a->email));
            continue;
        }
        bool ascii = true, needs_quote = false;
        for (size_t k = 0; k < a->name.len; k++) {
            const char c = a->name.ptr[k];
            if ((unsigned char)c >= 0x80) ascii = false;
            if (strchr("()<>[]:;@\\,.\"", c)) needs_quote = true;  // a NUL matches the terminator, as before
        }
        if (!ascii) {
            Str e = mail_encode_header_words(sv_of(&a->name));
            str_append(&out, sv_of(&e));
            str_free(&e);
        } else if (needs_quote) {
            str_push(&out, '"');
            for (size_t k = 0; k < a->name.len; k++) {
                const char c = a->name.ptr[k];
                if (c == '"' || c == '\\') str_push(&out, '\\');
                str_push(&out, c);
            }
            str_push(&out, '"');
        } else {
            str_append(&out, sv_of(&a->name));
        }
        str_append_cstr(&out, " <");
        str_append(&out, sv_of(&a->email));
        str_push(&out, '>');
    }
    return out;
}

static int month_index(StrView m) {
    static const char *const kMonths[] = {"jan", "feb", "mar", "apr", "may", "jun",
                                          "jul", "aug", "sep", "oct", "nov", "dec"};
    if (m.len < 3) return -1;
    Str l = mail_lower(sv_make(m.ptr, 3));
    int found = -1;
    for (int i = 0; i < 12 && found < 0; i++) {
        if (sv_eq_cstr(sv_of(&l), kMonths[i])) found = i;
    }
    str_free(&l);
    return found;
}

// Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant's
// algorithm). The era product wraps (unsigned) instead of overflowing for
// absurd years, as the arithmetic did in practice before.
static long long days_from_civil(long long y, unsigned m, unsigned d) {
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? (unsigned)-3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (long long)((unsigned long long)era * 146097ULL + (unsigned long long)doe - 719468ULL);
}

static bool local_tm(long long t, struct tm *out) {
    const time_t tt = (time_t)t;
    return localtime_r(&tt, out) != NULL;
}

typedef struct DateTokens {
    StrList tok;
    Str cur;
} DateTokens;

static void date_push(DateTokens *d) {
    if (d->cur.len == 0) return;
    const StrView cur = sv_of(&d->cur);
    const size_t dash = sv_find_char(cur, '-', 0);
    if (dash != NPOS && dash > 0 && isdigit((unsigned char)cur.ptr[0]) != 0) {
        size_t p = 0;
        while (p <= cur.len) {
            size_t e = sv_find_char(cur, '-', p);
            if (e == NPOS) e = cur.len;
            if (e > p) strlist_push(&d->tok, sv_make(cur.ptr + p, e - p));
            p = e + 1;
        }
    } else {
        strlist_push(&d->tok, cur);
    }
    str_clear(&d->cur);
}

long long mail_parse_date(StrView value) {
    StrView s = value;
    const size_t paren = sv_find_char(s, '(', 0);  // trailing "(PDT)" comment
    if (paren != NPOS) s.len = paren;
    // Tokens split on spaces and commas; an INTERNALDATE's "10-Oct-2026"
    // splits further on its dashes (a zone's leading '-' does not).
    DateTokens d = {STRLIST_INIT, STR_INIT};
    for (size_t k = 0; k < s.len; k++) {
        const char c = s.ptr[k];
        if (c == ' ' || c == ',' || c == '\t' || c == '\r' || c == '\n') date_push(&d);
        else str_push(&d.cur, c);
    }
    date_push(&d);
    str_free(&d.cur);
    int day = -1, month = -1, hh = 0, mm = 0, ss = 0;
    long long year = -1;
    long zone_sec = 0;
    bool have_time = false;
    for (size_t ti = 0; ti < d.tok.len; ti++) {
        const Str *ts = &d.tok.items[ti];
        const StrView t = sv_of(ts);
        if (t.len == 0) continue;
        if (sv_find_char(t, ':', 0) != NPOS && !have_time) {
            int a = 0, b = 0, c = 0;
            const int n = sscanf(str_cstr(ts), "%d:%d:%d", &a, &b, &c);
            if (n >= 2) {
                hh = a;
                mm = b;
                ss = n == 3 ? c : 0;
                have_time = true;
            }
            continue;
        }
        if ((t.ptr[0] == '+' || t.ptr[0] == '-') && t.len == 5 && isdigit((unsigned char)t.ptr[1])) {
            const int v = atoi(str_cstr(ts) + 1);
            zone_sec = (v / 100) * 3600L + (v % 100) * 60L;
            if (t.ptr[0] == '-') zone_sec = -zone_sec;
            continue;
        }
        if (month < 0 && month_index(t) >= 0 && !isdigit((unsigned char)t.ptr[0])) {
            month = month_index(t);
            continue;
        }
        if (isdigit((unsigned char)t.ptr[0])) {
            const long long v = atoll(str_cstr(ts));
            if (day < 0 && v >= 1 && v <= 31 && t.len <= 2) day = (int)v;
            else if (year < 0) year = v;
            continue;
        }
        Str zs = mail_lower(t);
        const StrView z = sv_of(&zs);
        if (sv_eq_cstr(z, "ut") || sv_eq_cstr(z, "utc") || sv_eq_cstr(z, "gmt") || sv_eq_cstr(z, "z")) zone_sec = 0;
        else if (sv_eq_cstr(z, "edt")) zone_sec = -4 * 3600;
        else if (sv_eq_cstr(z, "est") || sv_eq_cstr(z, "cdt")) zone_sec = -5 * 3600;
        else if (sv_eq_cstr(z, "cst") || sv_eq_cstr(z, "mdt")) zone_sec = -6 * 3600;
        else if (sv_eq_cstr(z, "mst") || sv_eq_cstr(z, "pdt")) zone_sec = -7 * 3600;
        else if (sv_eq_cstr(z, "pst")) zone_sec = -8 * 3600;
        str_free(&zs);
    }
    strlist_free(&d.tok);
    if (day < 0 || month < 0 || year < 0) return -1;
    if (year < 50) year += 2000;
    else if (year < 1000) year += 1900;
    const long long days = days_from_civil(year, (unsigned)(month + 1), (unsigned)day);
    // Wrapping (not overflowing) for absurd years, as before in practice.
    const unsigned long long r = (unsigned long long)days * 86400ULL + (unsigned long long)(hh * 3600LL) +
                                 (unsigned long long)(mm * 60LL) + (unsigned long long)(long long)ss -
                                 (unsigned long long)(long long)zone_sec;
    return (long long)r;
}

Str mail_format_rfc5322_date(long long t) {
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if (!local_tm(t, &tm)) return str_from_cstr("");
    char buf[64];
    strftime(buf, sizeof(buf), "%a, %d %b %Y %H:%M:%S ", &tm);
    // The offset from the local broken-down time (portable: no %z on all CRTs).
    const long long local_as_utc =
        days_from_civil(tm.tm_year + 1900LL, (unsigned)(tm.tm_mon + 1), (unsigned)tm.tm_mday) * 86400 +
        tm.tm_hour * 3600LL + tm.tm_min * 60LL + tm.tm_sec;
    long long off = (local_as_utc - t) / 60;
    const char sign = off < 0 ? '-' : '+';
    if (off < 0) off = -off;
    Str out = str_from_cstr(buf);
    str_appendf(&out, "%c%02lld%02lld", sign, off / 60, off % 60);
    return out;
}

Str mail_format_list_date(long long t, long long now) {
    if (t < 0) return str_from_cstr("");
    struct tm tm, tn;
    memset(&tm, 0, sizeof(tm));
    memset(&tn, 0, sizeof(tn));
    if (!local_tm(t, &tm) || !local_tm(now, &tn)) return str_from_cstr("");
    char buf[32];
    if (tm.tm_year == tn.tm_year && tm.tm_yday == tn.tm_yday) {
        strftime(buf, sizeof(buf), "%H:%M", &tm);
    } else if (tm.tm_year == tn.tm_year) {
        strftime(buf, sizeof(buf), "%b %d", &tm);
    } else {
        strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
    }
    return str_from_cstr(buf);
}

Str mail_format_long_date(long long t) {
    if (t < 0) return str_from_cstr("");
    struct tm tm;
    memset(&tm, 0, sizeof(tm));
    if (!local_tm(t, &tm)) return str_from_cstr("");
    char buf[64];
    strftime(buf, sizeof(buf), "%a, %d %b %Y %H:%M", &tm);
    return str_from_cstr(buf);
}

// --- MIME ---------------------------------------------------------------

// "text/plain; charset=utf-8; format=flowed" -> type + params (lower-cased names).
typedef struct ContentType {
    Str type;
    MailQueryList params;
} ContentType;

static void content_type_free(ContentType *ct) {
    str_free(&ct->type);
    mail_query_list_free(&ct->params);
}

/** @brief The parameter's value (borrowed), or "". */
static StrView ct_param(const ContentType *ct, const char *name) {
    for (size_t i = 0; i < ct->params.len; i++) {
        if (sv_eq_cstr(sv_of(&ct->params.items[i].key), name)) return sv_of(&ct->params.items[i].value);
    }
    return sv_make("", 0);
}

static void query_push(MailQueryList *l, StrView k, StrView v) {
    MailQueryPair p;
    p.key = str_from(k);
    p.value = str_from(v);
    array_push(l, p);
}

static ContentType parse_content_type(StrView v) {
    ContentType ct = {str_from_cstr("text/plain"), {NULL, 0, 0}};
    StrList pieces = STRLIST_INIT;
    Str cur = STR_INIT;
    bool q = false;
    for (size_t k = 0; k < v.len; k++) {
        const char c = v.ptr[k];
        if (c == '"') q = !q;
        if (c == ';' && !q) {
            strlist_push(&pieces, sv_of(&cur));
            str_clear(&cur);
            continue;
        }
        str_push(&cur, c);
    }
    strlist_push(&pieces, sv_of(&cur));
    str_free(&cur);
    if (trim_view(sv_of(&pieces.items[0])).len) {
        str_free(&ct.type);
        ct.type = mail_lower(trim_view(sv_of(&pieces.items[0])));
    }
    // RFC 2231 continuations (name*0*=..., name*1=...) are joined here.
    MailQueryList raw = {NULL, 0, 0};
    for (size_t i = 1; i < pieces.len; i++) {
        const StrView piece = sv_of(&pieces.items[i]);
        const size_t eq = sv_find_char(piece, '=', 0);
        if (eq == NPOS) continue;
        Str name = mail_lower(trim_view(sv_make(piece.ptr, eq)));
        Str val = mail_trim(sv_tail(piece, eq + 1));
        if (val.len >= 2 && val.ptr[0] == '"' && val.ptr[val.len - 1] == '"') {
            Str unq = STR_INIT;
            for (size_t k = 1; k + 1 < val.len; k++) {
                if (val.ptr[k] == '\\' && k + 2 < val.len) k++;
                str_push(&unq, val.ptr[k]);
            }
            str_move(&val, &unq);
        }
        MailQueryPair p = {name, val};
        array_push(&raw, p);
    }
    strlist_free(&pieces);
    for (size_t ri = 0; ri < raw.len; ri++) {
        const StrView pname = sv_of(&raw.items[ri].key);
        const size_t star = sv_find_char(pname, '*', 0);
        if (star == NPOS) {
            query_push(&ct.params, pname, sv_of(&raw.items[ri].value));
            continue;
        }
        const StrView base = sv_make(pname.ptr, star);
        const bool encoded = pname.ptr[pname.len - 1] == '*';
        Str val = str_from(sv_of(&raw.items[ri].value));
        if (encoded) {
            // charset'lang'percent-encoded (only on the first segment), then %XX.
            Str charset = STR_INIT;
            const StrView vv = sv_of(&val);
            const size_t a1 = sv_find_char(vv, '\'', 0);
            const size_t a2 = a1 == NPOS ? a1 : sv_find_char(vv, '\'', a1 + 1);
            const bool base_star = pname.len == base.len + 1;  // p.first == base + "*"
            if (a2 != NPOS && (find_sv(pname, "*0", 0) != NPOS || base_star)) {
                str_set(&charset, sv_make(vv.ptr, a1));
                Str rest = str_from(sv_tail(vv, a2 + 1));
                str_move(&val, &rest);
            }
            Str dec = STR_INIT;
            for (size_t k = 0; k < val.len; k++) {
                if (val.ptr[k] == '%' && k + 2 < val.len && hex_val(val.ptr[k + 1]) >= 0 && hex_val(val.ptr[k + 2]) >= 0) {
                    str_push(&dec, (char)(hex_val(val.ptr[k + 1]) * 16 + hex_val(val.ptr[k + 2])));
                    k += 2;
                } else {
                    str_push(&dec, val.ptr[k]);
                }
            }
            Str u = mail_to_utf8(sv_of(&dec), charset.len == 0 ? SV_LIT("utf-8") : sv_of(&charset));
            str_move(&val, &u);
            str_free(&dec);
            str_free(&charset);
        }
        bool found = false;
        for (size_t k = 0; k < ct.params.len; k++) {
            if (sv_eq(sv_of(&ct.params.items[k].key), base)) {
                str_append(&ct.params.items[k].value, sv_of(&val));
                found = true;
            }
        }
        if (!found) query_push(&ct.params, base, sv_of(&val));
        str_free(&val);
    }
    mail_query_list_free(&raw);
    return ct;
}

static Str decode_transfer(StrView body, StrView cte) {
    Str e = mail_lower(trim_view(cte));
    Str out;
    if (sv_eq_cstr(sv_of(&e), "base64")) out = mail_base64_decode(body);
    else if (sv_eq_cstr(sv_of(&e), "quoted-printable")) out = mail_qp_decode(body, false);
    else out = str_from(body);
    str_free(&e);
    return out;
}

// Splits a message/part into its header block and body.
static void split_head_body(StrView raw, StrView *head, StrView *body) {
    size_t pos = 0;
    while (pos < raw.len) {
        const size_t eol = sv_find_char(raw, '\n', pos);
        if (eol == NPOS) {
            *head = raw;
            *body = sv_make("", 0);
            return;
        }
        const StrView line = sv_make(raw.ptr + pos, eol - pos);
        if (line.len == 0 || sv_eq_cstr(line, "\r")) {
            *head = sv_make(raw.ptr, pos);
            *body = sv_tail(raw, eol + 1);
            return;
        }
        pos = eol + 1;
    }
    *head = raw;
    *body = sv_make("", 0);
}

typedef struct ViewList {
    StrView *items;
    size_t len, cap;
} ViewList;

static void split_multipart(StrView body, StrView boundary, ViewList *parts) {
    if (boundary.len == 0) return;
    Str delim = str_from_cstr("--");
    str_append(&delim, boundary);
    const StrView dl = sv_of(&delim);
    size_t pos = 0;
    long long part_start = -1;
    bool closed = false;
    while (pos <= body.len) {
        const size_t eol = sv_find_char(body, '\n', pos);
        const size_t line_end = eol == NPOS ? body.len : eol;
        StrView line = sv_make(body.ptr + pos, line_end - pos);
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        if (line.len >= dl.len && memcmp(line.ptr, dl.ptr, dl.len) == 0) {
            StrView rest = sv_tail(line, dl.len);
            while (rest.len && (rest.ptr[rest.len - 1] == ' ' || rest.ptr[rest.len - 1] == '\t')) rest.len--;
            const bool closing = sv_eq_cstr(rest, "--");
            if (rest.len == 0 || closing) {
                if (part_start >= 0) {
                    // The CRLF before the delimiter belongs to the delimiter.
                    size_t end = pos;
                    if (end > 0 && body.ptr[end - 1] == '\n') end--;
                    if (end > 0 && body.ptr[end - 1] == '\r') end--;
                    const size_t start = (size_t)part_start;
                    StrView part = sv_make(body.ptr + start, end >= start ? end - start : 0);
                    array_push(parts, part);
                }
                if (closing) {
                    closed = true;
                    break;
                }
                part_start = eol == NPOS ? (long long)body.len : (long long)(eol + 1);
            }
        }
        if (eol == NPOS) break;
        pos = eol + 1;
    }
    if (!closed && part_start >= 0 && (size_t)part_start < body.len) {
        StrView part = sv_tail(body, (size_t)part_start);
        array_push(parts, part);
    }
    str_free(&delim);
}

typedef struct WalkState {
    Str plain;
    Str html;
    MailAttachmentList attachments;
} WalkState;

static Str filename_of(const MailHeaderList *hs, const ContentType *ct) {
    ContentType disp = parse_content_type(mail_header_value(hs, SV_LIT("Content-Disposition")));
    StrView fn = ct_param(&disp, "filename");
    if (fn.len == 0) fn = ct_param(ct, "name");
    Str out = mail_decode_header_words(fn);
    content_type_free(&disp);
    return out;
}

void mail_attachment_list_free(MailAttachmentList *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].filename);
        str_free(&l->items[i].content_type);
        str_free(&l->items[i].data);
        str_free(&l->items[i].content_id);
    }
    array_free(l);
}

static void walk_part(StrView raw, WalkState *st, int depth, StrView default_type) {
    if (depth > 20) return;
    StrView head, body;
    split_head_body(raw, &head, &body);
    MailHeaderList hs = {NULL, 0, 0};
    mail_parse_headers(head, &hs);
    const StrView ct_raw = mail_header_value(&hs, SV_LIT("Content-Type"));
    ContentType ct = parse_content_type(ct_raw.len == 0 ? default_type : ct_raw);
    Str disp = mail_lower(mail_header_value(&hs, SV_LIT("Content-Disposition")));
    const bool is_attachment = starts_with_c(sv_of(&disp), "attachment");
    str_free(&disp);
    const StrView type = sv_of(&ct.type);
    if (starts_with_c(type, "multipart/")) {
        const StrView sub_default = sv_eq_cstr(type, "multipart/digest") ? SV_LIT("message/rfc822") : SV_LIT("text/plain");
        ViewList parts = {NULL, 0, 0};
        split_multipart(body, ct_param(&ct, "boundary"), &parts);
        // multipart/alternative: the last plain-text alternative wins for
        // text, the last HTML is kept too -- the same walk either way.
        for (size_t i = 0; i < parts.len; i++) walk_part(parts.items[i], st, depth + 1, sub_default);
        array_free(&parts);
        content_type_free(&ct);
        mail_header_list_free(&hs);
        return;
    }
    Str data = decode_transfer(body, mail_header_value(&hs, SV_LIT("Content-Transfer-Encoding")));
    Str filename = filename_of(&hs, &ct);
    const bool is_plain = sv_eq_cstr(type, "text/plain");
    if (!is_attachment && filename.len == 0 && (is_plain || sv_eq_cstr(type, "text/html"))) {
        Str text = mail_to_utf8(sv_of(&data), ct_param(&ct, "charset"));
        Str *dst = is_plain ? &st->plain : &st->html;
        if (dst->len) str_append_cstr(dst, is_plain ? "\n\n" : "<hr>");
        str_append(dst, sv_of(&text));
        str_free(&text);
    } else if (sv_eq_cstr(type, "message/rfc822") && !is_attachment) {
        // An inline forwarded message: show it as text, keep its own attachments.
        WalkState inner = {STR_INIT, STR_INIT, {NULL, 0, 0}};
        walk_part(sv_of(&data), &inner, depth + 1, SV_LIT("text/plain"));
        MailMessage fwd;
        mail_message_init(&fwd);
        mail_parse_message(sv_of(&data), &fwd);
        Str block = str_from_cstr("\n---------- Forwarded message ----------\n");
        if (fwd.from.len) {
            Str disp_from = mail_address_display(&fwd.from.items[0]);
            str_append_cstr(&block, "From: ");
            str_append(&block, sv_of(&disp_from));
            str_push(&block, '\n');
            str_free(&disp_from);
        }
        if (fwd.date_raw.len) {
            str_append_cstr(&block, "Date: ");
            str_append(&block, sv_of(&fwd.date_raw));
            str_push(&block, '\n');
        }
        str_append_cstr(&block, "Subject: ");
        str_append(&block, sv_of(&fwd.subject));
        str_append_cstr(&block, "\n\n");
        str_append(&block, sv_of(&fwd.text));
        str_push(&block, '\n');
        str_append(&st->plain, sv_of(&block));
        str_free(&block);
        for (size_t i = 0; i < inner.attachments.len; i++) array_push(&st->attachments, inner.attachments.items[i]);
        array_free(&inner.attachments);
        str_free(&inner.plain);
        str_free(&inner.html);
        mail_message_free(&fwd);
    } else {
        MailAttachment a;
        a.content_type = str_from(type);
        a.filename = str_from(sv_of(&filename));
        if (a.filename.len == 0) {
            if (sv_eq_cstr(type, "message/rfc822")) str_set_cstr(&a.filename, "message.eml");
            else if (sv_eq_cstr(type, "text/calendar")) str_set_cstr(&a.filename, "invite.ics");
            else {
                str_free(&a.filename);
                a.filename = str_printf("part%zu", st->attachments.len + 1);
            }
        }
        a.data = data;
        str_init(&data);
        a.content_id = mail_trim(mail_header_value(&hs, SV_LIT("Content-ID")));
        if (a.content_id.len >= 2 && a.content_id.ptr[0] == '<' && a.content_id.ptr[a.content_id.len - 1] == '>') {
            str_erase(&a.content_id, a.content_id.len - 1, 1);
            str_erase(&a.content_id, 0, 1);
        }
        array_push(&st->attachments, a);
    }
    str_free(&filename);
    str_free(&data);
    content_type_free(&ct);
    mail_header_list_free(&hs);
}

/** @brief std::getline over '\n': the next line of `s` from `*pos` into `*line`; false at the end. */
static bool next_line(StrView s, size_t *pos, StrView *line) {
    if (*pos >= s.len) return false;
    size_t e = sv_find_char(s, '\n', *pos);
    if (e == NPOS) e = s.len;
    *line = sv_make(s.ptr + *pos, e - *pos);
    *pos = e + 1;
    return true;
}

// Text with trailing whitespace stripped per line and runs of blank lines squeezed to one.
static Str tidy_text(StrView s) {
    Str out = STR_INIT;
    size_t pos = 0;
    StrView line;
    int blanks = 0;
    bool any = false;
    while (next_line(s, &pos, &line)) {
        while (line.len && (line.ptr[line.len - 1] == '\r' || line.ptr[line.len - 1] == ' ' ||
                            line.ptr[line.len - 1] == '\t'))
            line.len--;
        if (line.len == 0) {
            blanks++;
            continue;
        }
        if (any) str_append_cstr(&out, blanks > 0 ? "\n\n" : "\n");
        str_append(&out, line);
        blanks = 0;
        any = true;
    }
    return out;
}

void mail_message_init(MailMessage *m) {
    memset(m, 0, sizeof(*m));
    m->date = -1;
}

void mail_message_free(MailMessage *m) {
    mail_header_list_free(&m->headers);
    str_free(&m->subject);
    mail_address_list_free(&m->from);
    mail_address_list_free(&m->to);
    mail_address_list_free(&m->cc);
    mail_address_list_free(&m->reply_to);
    str_free(&m->date_raw);
    str_free(&m->message_id);
    str_free(&m->in_reply_to);
    str_free(&m->references);
    str_free(&m->text);
    str_free(&m->html);
    mail_attachment_list_free(&m->attachments);
    mail_message_init(m);
}

void mail_message_copy(MailMessage *dst, const MailMessage *src) {
    if (dst == src) return;
    mail_message_free(dst);
    for (size_t i = 0; i < src->headers.len; ++i) {
        const MailHeader *header = &src->headers.items[i];
        array_push(&dst->headers, ((MailHeader){str_from(sv_of(&header->name)), str_from(sv_of(&header->value))}));
    }
    dst->subject = str_from(sv_of(&src->subject));
    address_list_copy(&dst->from, &src->from);
    address_list_copy(&dst->to, &src->to);
    address_list_copy(&dst->cc, &src->cc);
    address_list_copy(&dst->reply_to, &src->reply_to);
    dst->date = src->date;
    dst->date_raw = str_from(sv_of(&src->date_raw));
    dst->message_id = str_from(sv_of(&src->message_id));
    dst->in_reply_to = str_from(sv_of(&src->in_reply_to));
    dst->references = str_from(sv_of(&src->references));
    dst->text = str_from(sv_of(&src->text));
    dst->text_from_html = src->text_from_html;
    dst->html = str_from(sv_of(&src->html));
    for (size_t i = 0; i < src->attachments.len; ++i) {
        const MailAttachment *attachment = &src->attachments.items[i];
        array_push(&dst->attachments, ((MailAttachment){
            str_from(sv_of(&attachment->filename)), str_from(sv_of(&attachment->content_type)),
            str_from(sv_of(&attachment->data)), str_from(sv_of(&attachment->content_id)),
        }));
    }
}

void mail_parse_message(StrView raw, MailMessage *m) {
    StrView head, body;
    split_head_body(raw, &head, &body);
    mail_parse_headers(head, &m->headers);
    const MailHeaderList *h = &m->headers;
    str_free(&m->subject);
    m->subject = mail_decode_header_words(mail_header_value(h, SV_LIT("Subject")));
    mail_parse_address_list(mail_header_value(h, SV_LIT("From")), &m->from);
    mail_parse_address_list(mail_header_value(h, SV_LIT("To")), &m->to);
    mail_parse_address_list(mail_header_value(h, SV_LIT("Cc")), &m->cc);
    mail_parse_address_list(mail_header_value(h, SV_LIT("Reply-To")), &m->reply_to);
    str_set(&m->date_raw, mail_header_value(h, SV_LIT("Date")));
    m->date = mail_parse_date(sv_of(&m->date_raw));
    str_set(&m->message_id, trim_view(mail_header_value(h, SV_LIT("Message-ID"))));
    str_set(&m->in_reply_to, trim_view(mail_header_value(h, SV_LIT("In-Reply-To"))));
    str_set(&m->references, trim_view(mail_header_value(h, SV_LIT("References"))));
    WalkState st = {STR_INIT, STR_INIT, {NULL, 0, 0}};
    walk_part(raw, &st, 0, SV_LIT("text/plain"));
    str_set(&m->html, sv_of(&st.html));
    if (trim_view(sv_of(&st.plain)).len) {
        Str t = tidy_text(sv_of(&st.plain));
        str_move(&m->text, &t);
    } else if (st.html.len) {
        Str t = mail_html_to_text(sv_of(&st.html));
        str_move(&m->text, &t);
        m->text_from_html = true;
    }
    for (size_t i = 0; i < st.attachments.len; i++) array_push(&m->attachments, st.attachments.items[i]);
    array_free(&st.attachments);
    str_free(&st.plain);
    str_free(&st.html);
}

typedef struct Entity {
    const char *name;
    uint32_t cp;
} Entity;

static const Entity kEntities[] = {
    {"amp", '&'},       {"lt", '<'},         {"gt", '>'},         {"quot", '"'},       {"apos", '\''},
    {"nbsp", 0xA0},     {"copy", 0xA9},      {"reg", 0xAE},       {"trade", 0x2122},   {"mdash", 0x2014},
    {"ndash", 0x2013},  {"hellip", 0x2026},  {"lsquo", 0x2018},   {"rsquo", 0x2019},   {"ldquo", 0x201C},
    {"rdquo", 0x201D},  {"bull", 0x2022},    {"middot", 0xB7},    {"laquo", 0xAB},     {"raquo", 0xBB},
    {"euro", 0x20AC},   {"pound", 0xA3},     {"yen", 0xA5},       {"cent", 0xA2},      {"deg", 0xB0},
    {"times", 0xD7},    {"divide", 0xF7},    {"zwnj", 0x200C},    {"zwj", 0x200D},     {"shy", 0xAD},
    {"rarr", 0x2192},   {"larr", 0x2190},    {"eacute", 0xE9},    {"egrave", 0xE8},    {"aacute", 0xE1},
    {"agrave", 0xE0},   {"ouml", 0xF6},      {"uuml", 0xFC},      {"auml", 0xE4},      {"szlig", 0xDF},
    {"ccedil", 0xE7},   {"ntilde", 0xF1},    {"iacute", 0xED},    {"oacute", 0xF3},    {"uacute", 0xFA},
    {"thinsp", 0x2009}, {"ensp", 0x2002},    {"emsp", 0x2003},    {"sect", 0xA7},      {"para", 0xB6},
};

static uint32_t strtoul_view(StrView s, int base) {
    char *tmp = xstrndup(s.ptr, s.len);
    const uint32_t v = (uint32_t)strtoul(tmp, NULL, base);
    free(tmp);
    return v;
}

static Str decode_entities(StrView s) {
    Str out = STR_INIT;
    str_reserve(&out, s.len);
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] != '&') {
            str_push(&out, s.ptr[i]);
            continue;
        }
        const size_t semi = sv_find_char(s, ';', i + 1);
        if (semi == NPOS || semi - i > 12) {
            str_push(&out, '&');
            continue;
        }
        const StrView ent = sv_make(s.ptr + i + 1, semi - i - 1);
        uint32_t cp = 0;
        if (ent.len && ent.ptr[0] == '#') {
            if (ent.len > 1 && (ent.ptr[1] == 'x' || ent.ptr[1] == 'X')) cp = strtoul_view(sv_tail(ent, 2), 16);
            else cp = strtoul_view(sv_tail(ent, 1), 10);
        } else {
            for (size_t k = 0; k < sizeof(kEntities) / sizeof(kEntities[0]); k++) {
                if (sv_eq_cstr(ent, kEntities[k].name)) cp = kEntities[k].cp;
            }
        }
        if (cp == 0) {
            str_push(&out, '&');
            continue;
        }
        if (cp == 0xA0) cp = ' ';
        if (cp == 0x200C || cp == 0x200D || cp == 0xAD || cp == 0x34F) {
            i = semi;
            continue;  // invisible; marketing mail pads previews with these
        }
        append_utf8(&out, cp);
        i = semi;
    }
    return out;
}

typedef struct HtmlState {
    Str out;
    int skip_depth;  // inside <style>/<script>/<head>/<title>
    int pre_depth;
    bool space_pending;
} HtmlState;

// Ensures the output ends with at least n newlines (n=1 line break, 2 paragraph).
static void html_newline(HtmlState *h, int n) {
    h->space_pending = false;
    if (h->out.len == 0) return;
    int have = 0;
    for (size_t k = h->out.len; k > 0 && h->out.ptr[k - 1] == '\n'; k--) have++;
    while (have < n) {
        str_push(&h->out, '\n');
        have++;
    }
}

static void html_put_text(HtmlState *h, StrView t) {
    if (h->skip_depth > 0) return;
    Str dec = decode_entities(t);
    if (h->pre_depth > 0) {
        str_append(&h->out, sv_of(&dec));
        str_free(&dec);
        return;
    }
    for (size_t k = 0; k < dec.len; k++) {
        const char c = dec.ptr[k];
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            h->space_pending = true;
            continue;
        }
        if (h->space_pending && h->out.len && h->out.ptr[h->out.len - 1] != '\n' && h->out.ptr[h->out.len - 1] != ' ')
            str_push(&h->out, ' ');
        h->space_pending = false;
        str_push(&h->out, c);
    }
    str_free(&dec);
}

static int max0(int v) { return v > 0 ? v : 0; }

Str mail_html_to_text(StrView html) {
    HtmlState h = {STR_INIT, 0, 0, false};
    StrList links = STRLIST_INIT;
    Str pending_href = STR_INIT;
    size_t link_text_start = 0;
    int list_depth = 0;
    size_t i = 0;
    while (i < html.len) {
        if (html.ptr[i] != '<') {
            const size_t lt = sv_find_char(html, '<', i);
            const size_t end = lt == NPOS ? html.len : lt;
            html_put_text(&h, sv_make(html.ptr + i, end - i));
            i = end;
            continue;
        }
        if (sv_starts_with(sv_tail(html, i), SV_LIT("<!--"))) {
            const size_t e = find_sv(html, "-->", i + 4);
            i = e == NPOS ? html.len : e + 3;
            continue;
        }
        // Find the tag's end, respecting quoted attribute values.
        size_t j = i + 1;
        char q = 0;
        while (j < html.len) {
            if (q) {
                if (html.ptr[j] == q) q = 0;
            } else if (html.ptr[j] == '"' || html.ptr[j] == '\'') {
                q = html.ptr[j];
            } else if (html.ptr[j] == '>') {
                break;
            }
            j++;
        }
        StrView tag = sv_make(html.ptr + i + 1, (j < html.len ? j : html.len) - i - 1);
        i = j < html.len ? j + 1 : html.len;
        const bool closing = tag.len && tag.ptr[0] == '/';
        if (closing) tag = sv_tail(tag, 1);
        size_t ne = 0;
        while (ne < tag.len && isalnum((unsigned char)tag.ptr[ne]) != 0) ne++;
        Str name_s = mail_lower(sv_make(tag.ptr, ne));
        const StrView name = sv_of(&name_s);
        if (name.len == 0) {
            str_free(&name_s);
            continue;
        }
#define NAME_IS(lit) sv_eq_cstr(name, lit)
        if (NAME_IS("style") || NAME_IS("script") || NAME_IS("head") || NAME_IS("title")) {
            if (closing) h.skip_depth = max0(h.skip_depth - 1);
            else if (tag.len == 0 || tag.ptr[tag.len - 1] != '/') h.skip_depth++;
        } else if (h.skip_depth > 0) {
            // inside a skipped element
        } else if (NAME_IS("br")) {
            str_push(&h.out, '\n');
            h.space_pending = false;
        } else if (NAME_IS("p") || NAME_IS("div") || NAME_IS("table") || NAME_IS("blockquote") || NAME_IS("section") ||
                   NAME_IS("article") || NAME_IS("header") || NAME_IS("footer") || NAME_IS("center")) {
            html_newline(&h, NAME_IS("p") || NAME_IS("blockquote") || NAME_IS("table") ? 2 : 1);
        } else if (name.len == 2 && name.ptr[0] == 'h' && name.ptr[1] >= '1' && name.ptr[1] <= '6') {
            html_newline(&h, 2);
        } else if (NAME_IS("tr")) {
            html_newline(&h, 1);
        } else if (NAME_IS("td") || NAME_IS("th")) {
            if (!closing) h.space_pending = true;
        } else if (NAME_IS("hr")) {
            html_newline(&h, 1);
            str_append_cstr(&h.out, "----------------------------------------");
            html_newline(&h, 1);
        } else if (NAME_IS("ul") || NAME_IS("ol")) {
            list_depth = closing ? max0(list_depth - 1) : list_depth + 1;
            html_newline(&h, 1);
        } else if (NAME_IS("li")) {
            if (!closing) {
                html_newline(&h, 1);
                for (int k = 0; k < max0(list_depth - 1) * 2; k++) str_push(&h.out, ' ');
                str_append_cstr(&h.out, "- ");
            }
        } else if (NAME_IS("pre")) {
            h.pre_depth = closing ? max0(h.pre_depth - 1) : h.pre_depth + 1;
            html_newline(&h, 1);
        } else if (NAME_IS("img") && !closing) {
            // alt text stands in for the picture
            Str lt = mail_lower(tag);
            const size_t a = find_sv(sv_of(&lt), "alt=", 0);
            if (a != NPOS && a + 4 < tag.len) {
                const char qc = tag.ptr[a + 4];
                if (qc == '"' || qc == '\'') {
                    const size_t e = sv_find_char(tag, qc, a + 5);
                    if (e != NPOS && e > a + 5) html_put_text(&h, sv_make(tag.ptr + a + 5, e - a - 5));
                }
            }
            str_free(&lt);
        } else if (NAME_IS("a")) {
            if (!closing) {
                str_clear(&pending_href);
                Str lt = mail_lower(tag);
                const size_t hp = find_sv(sv_of(&lt), "href=", 0);
                if (hp != NPOS && hp + 5 < tag.len) {
                    const char qc = tag.ptr[hp + 5];
                    if (qc == '"' || qc == '\'') {
                        const size_t e = sv_find_char(tag, qc, hp + 6);
                        if (e != NPOS) {
                            Str d = decode_entities(sv_make(tag.ptr + hp + 6, e - hp - 6));
                            str_move(&pending_href, &d);
                        }
                    } else {
                        size_t e = hp + 5;
                        while (e < tag.len && tag.ptr[e] != ' ') e++;
                        Str d = decode_entities(sv_make(tag.ptr + hp + 5, e - hp - 5));
                        str_move(&pending_href, &d);
                    }
                }
                str_free(&lt);
                link_text_start = h.out.len;
            } else if (pending_href.len) {
                const size_t from = link_text_start < h.out.len ? link_text_start : h.out.len;
                const StrView text = trim_view(sv_tail(sv_of(&h.out), from));
                const StrView href = sv_of(&pending_href);
                const bool is_web = starts_with_c(href, "http") || starts_with_c(href, "mailto:");
                if (is_web && !sv_eq(text, href)) {
                    size_t idx = 0;
                    for (; idx < links.len; idx++) {
                        if (sv_eq(sv_of(&links.items[idx]), href)) break;
                    }
                    if (idx == links.len) strlist_push(&links, href);
                    str_appendf(&h.out, " [%zu]", idx + 1);
                }
                str_clear(&pending_href);
            }
        }
#undef NAME_IS
        str_free(&name_s);
    }
    Str text = tidy_text(sv_of(&h.out));
    if (links.len) {
        str_append_cstr(&text, "\n\nLinks:\n");
        for (size_t k = 0; k < links.len; k++) {
            str_appendf(&text, "[%zu] ", k + 1);
            str_append(&text, sv_of(&links.items[k]));
            str_push(&text, '\n');
        }
        if (text.len && text.ptr[text.len - 1] == '\n') str_truncate(&text, text.len - 1);
    }
    strlist_free(&links);
    str_free(&pending_href);
    str_free(&h.out);
    return text;
}

Str mail_guess_content_type(StrView filename) {
    const size_t dot = sv_rfind_char(filename, '.');
    Str ext = dot == NPOS ? str_from_cstr("") : mail_lower(sv_tail(filename, dot + 1));
    static const char *const kTypes[][2] = {
        {"pdf", "application/pdf"},  {"png", "image/png"},        {"jpg", "image/jpeg"},
        {"jpeg", "image/jpeg"},      {"gif", "image/gif"},        {"webp", "image/webp"},
        {"svg", "image/svg+xml"},    {"txt", "text/plain"},       {"md", "text/markdown"},
        {"org", "text/plain"},       {"csv", "text/csv"},         {"html", "text/html"},
        {"htm", "text/html"},        {"ics", "text/calendar"},    {"json", "application/json"},
        {"xml", "application/xml"},  {"zip", "application/zip"},  {"gz", "application/gzip"},
        {"tar", "application/x-tar"}, {"mp3", "audio/mpeg"},      {"mp4", "video/mp4"},
        {"wav", "audio/wav"},        {"eml", "message/rfc822"},   {"patch", "text/x-diff"},
        {"diff", "text/x-diff"},     {"doc", "application/msword"},
        {"docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
        {"xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"},
        {"pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation"},
        {"odt", "application/vnd.oasis.opendocument.text"},
    };
    const char *found = "application/octet-stream";
    for (size_t k = 0; k < sizeof(kTypes) / sizeof(kTypes[0]); k++) {
        if (sv_eq_cstr(sv_of(&ext), kTypes[k][0])) {
            found = kTypes[k][1];
            break;
        }
    }
    str_free(&ext);
    return str_from_cstr(found);
}

// --- Composing ----------------------------------------------------------

void mail_draft_free(MailDraft *d) {
    str_free(&d->from);
    str_free(&d->to);
    str_free(&d->cc);
    str_free(&d->bcc);
    str_free(&d->subject);
    str_free(&d->in_reply_to);
    str_free(&d->references);
    strlist_free(&d->attach);
    str_free(&d->body);
}

void mail_parse_draft(const StrView *lines, size_t n, MailDraft *d) {
    size_t i = 0;
    Str *last = NULL;
    for (; i < n; i++) {
        StrView line = lines[i];
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        if (trim_view(line).len == 0) {
            i++;
            break;
        }
        if ((line.ptr[0] == ' ' || line.ptr[0] == '\t') && last) {
            str_push(last, ' ');
            str_append(last, trim_view(line));
            continue;
        }
        const size_t colon = sv_find_char(line, ':', 0);
        if (colon == NPOS) break;  // no blank line: the body starts here
        Str name_s = mail_lower(trim_view(sv_make(line.ptr, colon)));
        const StrView name = sv_of(&name_s);
        const StrView value = trim_view(sv_tail(line, colon + 1));
        last = NULL;
        if (sv_eq_cstr(name, "from")) last = &d->from;
        else if (sv_eq_cstr(name, "to")) last = &d->to;
        else if (sv_eq_cstr(name, "cc")) last = &d->cc;
        else if (sv_eq_cstr(name, "bcc")) last = &d->bcc;
        else if (sv_eq_cstr(name, "subject")) last = &d->subject;
        else if (sv_eq_cstr(name, "in-reply-to")) last = &d->in_reply_to;
        else if (sv_eq_cstr(name, "references")) last = &d->references;
        else if (sv_eq_cstr(name, "attach") || sv_eq_cstr(name, "attachment")) {
            if (value.len) strlist_push(&d->attach, value);
        }
        if (last) str_set(last, value);
        str_free(&name_s);
    }
    Str body = STR_INIT;
    for (size_t k = i; k < n; k++) {
        str_append(&body, lines[k]);
        if (k + 1 < n) str_push(&body, '\n');
    }
    str_move(&d->body, &body);
}

static void push_prefixed(StrList *out, const char *prefix, const Str *v) {
    Str s = str_from_cstr(prefix);
    str_append(&s, sv_of(v));
    strlist_push(out, sv_of(&s));
    str_free(&s);
}

void mail_draft_lines(const MailDraft *d, StrList *out) {
    push_prefixed(out, "From: ", &d->from);
    push_prefixed(out, "To: ", &d->to);
    push_prefixed(out, "Cc: ", &d->cc);
    push_prefixed(out, "Bcc: ", &d->bcc);
    push_prefixed(out, "Subject: ", &d->subject);
    if (d->in_reply_to.len) push_prefixed(out, "In-Reply-To: ", &d->in_reply_to);
    if (d->references.len) push_prefixed(out, "References: ", &d->references);
    for (size_t k = 0; k < d->attach.len; k++) push_prefixed(out, "Attach: ", &d->attach.items[k]);
    strlist_push_cstr(out, "");
    size_t pos = 0;
    StrView line;
    bool any = false;
    while (next_line(sv_of(&d->body), &pos, &line)) {
        strlist_push(out, line);
        any = true;
    }
    if (!any) strlist_push_cstr(out, "");
}

static Str prefixed_unless(StrView subject, const char *const *keep, const char *prefix) {
    const StrView s = trim_view(subject);
    for (size_t k = 0; keep[k]; k++) {
        if (istarts_with(s, svc(keep[k]))) return str_from(s);
    }
    Str out = str_from_cstr(prefix);
    str_append(&out, s);
    return out;
}

Str mail_reply_subject(StrView subject) {
    static const char *const kKeep[] = {"re:", "re[", "aw:", NULL};
    return prefixed_unless(subject, kKeep, "Re: ");
}

Str mail_forward_subject(StrView subject) {
    static const char *const kKeep[] = {"fwd:", "fw:", NULL};
    return prefixed_unless(subject, kKeep, "Fwd: ");
}

static Str quote_body(StrView text) {
    Str out = STR_INIT;
    size_t pos = 0;
    StrView line;
    while (next_line(text, &pos, &line)) {
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        str_append_cstr(&out, line.len == 0 || line.ptr[0] == '>' ? ">" : "> ");
        str_append(&out, line);
        str_push(&out, '\n');
    }
    return out;
}

typedef struct ReplyAdd {
    StrList seen;  // lower-cased emails
    const Str *self;
    bool all;
} ReplyAdd;

static bool strlist_contains(const StrList *l, StrView v) {
    for (size_t k = 0; k < l->len; k++) {
        if (sv_eq(sv_of(&l->items[k]), v)) return true;
    }
    return false;
}

static void reply_add(ReplyAdd *r, MailAddressList *dst, bool dst_is_cc, const MailAddress *a) {
    Str e = mail_lower(sv_of(&a->email));
    if (e.len == 0 || strlist_contains(&r->seen, sv_of(&e)) ||
        (sv_eq(sv_of(&e), sv_of(r->self)) && (r->all || dst_is_cc))) {
        str_free(&e);
        return;
    }
    strlist_push(&r->seen, sv_of(&e));
    str_free(&e);
    mail_address_list_push(dst, sv_of(&a->name), sv_of(&a->email));
}

void mail_make_reply_draft(const MailMessage *m, StrView from_line, StrView self_email, bool all, MailDraft *d) {
    str_set(&d->from, from_line);
    const MailAddressList *primary = m->reply_to.len == 0 ? &m->from : &m->reply_to;
    Str self = mail_lower(self_email);
    MailAddressList to = {NULL, 0, 0}, cc = {NULL, 0, 0};
    ReplyAdd r = {STRLIST_INIT, &self, all};
    for (size_t k = 0; k < primary->len; k++) reply_add(&r, &to, false, &primary->items[k]);
    if (all) {
        for (size_t k = 0; k < m->to.len; k++) reply_add(&r, &to, false, &m->to.items[k]);
        for (size_t k = 0; k < m->cc.len; k++) reply_add(&r, &cc, true, &m->cc.items[k]);
        // Replying to one's own sent message: reply to its recipients instead.
        if (to.len == 0) {
            for (size_t k = 0; k < m->to.len; k++) {
                Str e = mail_lower(sv_of(&m->to.items[k].email));
                if (!sv_eq(sv_of(&e), sv_of(&self)))
                    mail_address_list_push(&to, sv_of(&m->to.items[k].name), sv_of(&m->to.items[k].email));
                str_free(&e);
            }
        }
    }
    if (to.len == 0 && primary->len) address_list_copy(&to, primary);
    Str t = mail_format_address_list(to.items, to.len);
    str_move(&d->to, &t);
    Str c = mail_format_address_list(cc.items, cc.len);
    str_move(&d->cc, &c);
    Str s = mail_reply_subject(sv_of(&m->subject));
    str_move(&d->subject, &s);
    str_set(&d->in_reply_to, sv_of(&m->message_id));
    if (m->message_id.len) {
        Str refs = STR_INIT;
        if (m->references.len == 0) {
            str_set(&refs, sv_of(&m->message_id));
        } else {
            str_set(&refs, sv_of(&m->references));
            str_push(&refs, ' ');
            str_append(&refs, sv_of(&m->message_id));
        }
        str_set(&d->references, trim_view(sv_of(&refs)));
        str_free(&refs);
    }
    Str who = m->from.len == 0 ? str_from_cstr("someone") : mail_address_display(&m->from.items[0]);
    Str when = m->date >= 0 ? mail_format_long_date(m->date) : str_from(sv_of(&m->date_raw));
    Str quoted = quote_body(sv_of(&m->text));
    Str body = str_from_cstr("\n\nOn ");
    str_append(&body, sv_of(&when));
    str_append_cstr(&body, ", ");
    str_append(&body, sv_of(&who));
    str_append_cstr(&body, " wrote:\n");
    str_append(&body, sv_of(&quoted));
    str_move(&d->body, &body);
    str_free(&quoted);
    str_free(&when);
    str_free(&who);
    strlist_free(&r.seen);
    mail_address_list_free(&to);
    mail_address_list_free(&cc);
    str_free(&self);
}

static void append_list_line(Str *body, const char *label, const MailAddressList *l) {
    Str f = mail_format_address_list(l->items, l->len);
    str_append_cstr(body, label);
    str_append(body, sv_of(&f));
    str_push(body, '\n');
    str_free(&f);
}

void mail_make_forward_draft(const MailMessage *m, StrView from_line, MailDraft *d) {
    str_set(&d->from, from_line);
    Str s = mail_forward_subject(sv_of(&m->subject));
    str_move(&d->subject, &s);
    Str body = str_from_cstr("\n\n---------- Forwarded message ----------\n");
    if (m->from.len) append_list_line(&body, "From: ", &m->from);
    if (m->date_raw.len) {
        str_append_cstr(&body, "Date: ");
        str_append(&body, sv_of(&m->date_raw));
        str_push(&body, '\n');
    }
    str_append_cstr(&body, "Subject: ");
    str_append(&body, sv_of(&m->subject));
    str_push(&body, '\n');
    if (m->to.len) append_list_line(&body, "To: ", &m->to);
    if (m->cc.len) append_list_line(&body, "Cc: ", &m->cc);
    str_push(&body, '\n');
    str_append(&body, sv_of(&m->text));
    str_push(&body, '\n');
    str_move(&d->body, &body);
}

void mail_draft_recipients(const MailDraft *d, StrList *out) {
    StrList seen = STRLIST_INIT;
    const Str *fields[3] = {&d->to, &d->cc, &d->bcc};
    for (int f = 0; f < 3; f++) {
        MailAddressList addrs = {NULL, 0, 0};
        mail_parse_address_list(sv_of(fields[f]), &addrs);
        for (size_t k = 0; k < addrs.len; k++) {
            const MailAddress *a = &addrs.items[k];
            Str e = mail_lower(sv_of(&a->email));
            if (sv_find_char(sv_of(&a->email), '@', 0) != NPOS && !strlist_contains(&seen, sv_of(&e))) {
                strlist_push(&seen, sv_of(&e));
                strlist_push(out, sv_of(&a->email));
            }
            str_free(&e);
        }
        mail_address_list_free(&addrs);
    }
    strlist_free(&seen);
}

Str mail_new_message_id(StrView from_email, long long now) {
    uint64_t r = 0;
    if (!os_random_bytes(&r, sizeof(r))) {
        // No entropy source: still unique enough per process and second.
        static AtomicInt counter;
        r = (uint64_t)time_monotonic_ns() * 0x9E3779B97F4A7C15ULL + (uint64_t)atomic_int_add(&counter, 1);
    }
    r ^= (uint64_t)now;
    const size_t at = sv_rfind_char(from_email, '@');
    Str out = str_printf("<%llx.%016llx@", (unsigned long long)now, (unsigned long long)r);
    if (at == NPOS) str_append_cstr(&out, "localhost");
    else str_append(&out, sv_tail(from_email, at + 1));
    str_push(&out, '>');
    return out;
}

// Folds a header line at spaces so no line passes 78 chars where avoidable.
static void fold_header(Str *m, const char *name, StrView value) {
    const size_t name_len = strlen(name);
    str_append_cstr(m, name);
    str_append_cstr(m, ": ");
    size_t col = name_len + 2;
    size_t i = 0;
    while (i < value.len) {
        size_t sp = sv_find_char(value, ' ', i + 1);
        if (sp == NPOS) sp = value.len;
        const StrView word = sv_make(value.ptr + i, sp - i);
        if (col + word.len > 78 && col > name_len + 2 && word.len && word.ptr[0] == ' ') {
            str_append_cstr(m, "\r\n");
            col = 0;
        }
        str_append(m, word);
        col += word.len;
        const size_t nl = sv_rfind_char(word, '\n');
        if (nl != NPOS) col = word.len - nl - 1;
        i = sp;
    }
    str_append_cstr(m, "\r\n");
}

static void append_filename_param(Str *m, StrView fn) {
    bool ascii = true;
    for (size_t k = 0; k < fn.len; k++) {
        const char c = fn.ptr[k];
        if ((unsigned char)c >= 0x80 || c == '"' || c == '\\') ascii = false;
    }
    if (ascii) {
        str_append_cstr(m, "filename=\"");
        str_append(m, fn);
        str_push(m, '"');
        return;
    }
    str_append_cstr(m, "filename*=UTF-8''");
    static const char kHex[] = "0123456789ABCDEF";
    for (size_t k = 0; k < fn.len; k++) {
        const char c = fn.ptr[k];
        const unsigned char u = (unsigned char)c;
        if (isalnum(u) || strchr("-._~", c)) {  // a NUL matches the terminator, as before
            str_push(m, c);
        } else {
            str_push(m, '%');
            str_push(m, kHex[u >> 4]);
            str_push(m, kHex[u & 15]);
        }
    }
}

static bool needs_qp(StrView body) {
    size_t line_len = 0;
    for (size_t k = 0; k < body.len; k++) {
        const char c = body.ptr[k];
        const unsigned char u = (unsigned char)c;
        if (c == '\n') {
            line_len = 0;
            continue;
        }
        if (u >= 0x80 || (u < 0x20 && c != '\t' && c != '\r')) return true;
        if (++line_len > 900) return true;
    }
    return false;
}

static bool ends_crlf(const Str *s) { return s->len >= 2 && s->ptr[s->len - 2] == '\r' && s->ptr[s->len - 1] == '\n'; }

static Str crlf_body(StrView body) {
    Str out = STR_INIT;
    str_reserve(&out, body.len + body.len / 30);
    for (size_t i = 0; i < body.len; i++) {
        if (body.ptr[i] == '\r') continue;
        if (body.ptr[i] == '\n') str_append_cstr(&out, "\r\n");
        else str_push(&out, body.ptr[i]);
    }
    if (!ends_crlf(&out)) str_append_cstr(&out, "\r\n");
    return out;
}

static Str text_part(StrView body, const char **headers) {
    if (needs_qp(body)) {
        *headers = "Content-Type: text/plain; charset=UTF-8\r\nContent-Transfer-Encoding: quoted-printable\r\n";
        Str qp = mail_qp_encode(body);
        if (!ends_crlf(&qp)) str_append_cstr(&qp, "\r\n");
        return qp;
    }
    *headers = "Content-Type: text/plain; charset=UTF-8\r\nContent-Transfer-Encoding: 7bit\r\n";
    return crlf_body(body);
}

static void fold_address_header(Str *m, const char *name, const MailAddressList *l) {
    Str f = mail_format_address_list(l->items, l->len);
    fold_header(m, name, sv_of(&f));
    str_free(&f);
}

Str mail_build_message(const MailDraft *d, const MailOutgoingFile *files, size_t nfiles, long long now,
                       StrView message_id) {
    Str m = STR_INIT;
    Str date = mail_format_rfc5322_date(now);
    str_append_cstr(&m, "Date: ");
    str_append(&m, sv_of(&date));
    str_append_cstr(&m, "\r\n");
    str_free(&date);
    MailAddressList from = {NULL, 0, 0}, to = {NULL, 0, 0}, cc = {NULL, 0, 0};
    mail_parse_address_list(sv_of(&d->from), &from);
    fold_address_header(&m, "From", &from);
    mail_parse_address_list(sv_of(&d->to), &to);
    mail_parse_address_list(sv_of(&d->cc), &cc);
    if (to.len) fold_address_header(&m, "To", &to);
    if (cc.len) fold_address_header(&m, "Cc", &cc);
    if (to.len == 0 && cc.len == 0) str_append_cstr(&m, "To: undisclosed-recipients:;\r\n");
    mail_address_list_free(&from);
    mail_address_list_free(&to);
    mail_address_list_free(&cc);
    Str subj = mail_encode_header_words(sv_of(&d->subject));
    fold_header(&m, "Subject", sv_of(&subj));
    str_free(&subj);
    str_append_cstr(&m, "Message-ID: ");
    str_append(&m, message_id);
    str_append_cstr(&m, "\r\n");
    if (d->in_reply_to.len) {
        str_append_cstr(&m, "In-Reply-To: ");
        str_append(&m, sv_of(&d->in_reply_to));
        str_append_cstr(&m, "\r\n");
    }
    if (d->references.len) fold_header(&m, "References", sv_of(&d->references));
    str_append_cstr(&m, "MIME-Version: 1.0\r\n");
    str_append_cstr(&m, "User-Agent: mep\r\n");
    const char *text_headers = "";
    Str text = text_part(sv_of(&d->body), &text_headers);
    if (nfiles == 0) {
        str_append_cstr(&m, text_headers);
        str_append_cstr(&m, "\r\n");
        str_append(&m, sv_of(&text));
        str_free(&text);
        return m;
    }
    Str b64 = mail_base64_encode(message_id, 0);
    Str boundary = str_from_cstr("=_mep_");
    str_append(&boundary, sv_sub(sv_of(&b64), 0, 24));
    str_free(&b64);
    Str safe = STR_INIT;
    for (size_t k = 0; k < boundary.len; k++) {
        const char c = boundary.ptr[k];
        if (isalnum((unsigned char)c) || c == '_' || c == '=') str_push(&safe, c);
    }
    str_free(&boundary);
    str_append_cstr(&m, "Content-Type: multipart/mixed; boundary=\"");
    str_append(&m, sv_of(&safe));
    str_append_cstr(&m, "\"\r\n\r\n");
    str_append_cstr(&m, "This is a multi-part message in MIME format.\r\n");
    str_append_cstr(&m, "--");
    str_append(&m, sv_of(&safe));
    str_append_cstr(&m, "\r\n");
    str_append_cstr(&m, text_headers);
    str_append_cstr(&m, "\r\n");
    str_append(&m, sv_of(&text));
    str_free(&text);
    for (size_t k = 0; k < nfiles; k++) {
        const MailOutgoingFile *f = &files[k];
        str_append_cstr(&m, "--");
        str_append(&m, sv_of(&safe));
        str_append_cstr(&m, "\r\n");
        str_append_cstr(&m, "Content-Type: ");
        str_append(&m, f->content_type);
        str_append_cstr(&m, "\r\n");
        str_append_cstr(&m, "Content-Transfer-Encoding: base64\r\n");
        str_append_cstr(&m, "Content-Disposition: attachment; ");
        append_filename_param(&m, f->filename);
        str_append_cstr(&m, "\r\n\r\n");
        Str data = mail_base64_encode(f->data, 76);
        str_append(&m, sv_of(&data));
        str_free(&data);
    }
    str_append_cstr(&m, "--");
    str_append(&m, sv_of(&safe));
    str_append_cstr(&m, "--\r\n");
    str_free(&safe);
    return m;
}

// --- IMAP ---------------------------------------------------------------

void mail_imap_value_free(MailImapValue *v) {
    str_free(&v->text);
    mail_imap_value_list_free(&v->items);
}

void mail_imap_value_list_free(MailImapValueList *l) {
    for (size_t i = 0; i < l->len; i++) mail_imap_value_free(&l->items[i]);
    array_free(l);
}

bool mail_imap_value_is_atom(const MailImapValue *v, StrView a) {
    return v->kind == MAIL_IMAP_ATOM && iequals(sv_of(&v->text), a);
}

static void imap_response_free(MailImapResponse *r) {
    str_free(&r->tag);
    mail_imap_value_list_free(&r->values);
    str_free(&r->line);
}

void mail_imap_response_list_free(MailImapResponseList *l) {
    for (size_t i = 0; i < l->len; i++) imap_response_free(&l->items[i]);
    array_free(l);
}

typedef struct ImapReader {
    StrView d;
    size_t pos;
} ImapReader;

static bool reader_at_end(const ImapReader *r) { return r->pos >= r->d.len; }

static void reader_skip_spaces(ImapReader *r) {
    while (r->pos < r->d.len && r->d.ptr[r->pos] == ' ') r->pos++;
}

static bool reader_value(ImapReader *r, MailImapValue *v, int depth) {
    if (depth > 50 || reader_at_end(r)) return false;
    const char *d = r->d.ptr;
    const size_t n = r->d.len;
    const char c = d[r->pos];
    if (c == '(') {
        r->pos++;
        v->kind = MAIL_IMAP_LIST;
        while (!reader_at_end(r)) {
            reader_skip_spaces(r);
            if (reader_at_end(r)) break;
            if (d[r->pos] == ')') {
                r->pos++;
                break;
            }
            if (d[r->pos] == '\r' || d[r->pos] == '\n') {
                r->pos++;  // a list never spans raw line breaks; be lenient
                continue;
            }
            MailImapValue item;
            memset(&item, 0, sizeof(item));
            item.kind = MAIL_IMAP_NIL;
            if (!reader_value(r, &item, depth + 1)) {
                mail_imap_value_free(&item);
                break;
            }
            array_push(&v->items, item);
        }
        return true;
    }
    if (c == '"') {
        r->pos++;
        v->kind = MAIL_IMAP_STRING;
        while (r->pos < n && d[r->pos] != '"') {
            if (d[r->pos] == '\\' && r->pos + 1 < n) r->pos++;
            if (d[r->pos] == '\r' || d[r->pos] == '\n') break;
            str_push(&v->text, d[r->pos++]);
        }
        if (r->pos < n && d[r->pos] == '"') r->pos++;
        return true;
    }
    if (c == '{' || (c == '~' && r->pos + 1 < n && d[r->pos + 1] == '{')) {
        const size_t brace = sv_find_char(r->d, '}', r->pos);
        if (brace == NPOS) return false;
        const size_t num_start = r->pos + (c == '~' ? 2 : 1);
        char *num = xstrndup(d + num_start, brace - num_start);
        const unsigned long long count = strtoull(num, NULL, 10);
        free(num);
        r->pos = brace + 1;
        if (r->pos < n && d[r->pos] == '\r') r->pos++;
        if (r->pos < n && d[r->pos] == '\n') r->pos++;
        const unsigned long long left = (unsigned long long)(n - r->pos);
        const size_t take = (size_t)(count < left ? count : left);
        v->kind = MAIL_IMAP_STRING;
        str_set(&v->text, sv_make(d + r->pos, take));
        r->pos += take;
        return true;
    }
    // Atom; a '[' section (BODY[HEADER.FIELDS (A B)]) is read whole, including spaces.
    const size_t start = r->pos;
    int bracket = 0;
    while (r->pos < n) {
        const char ch = d[r->pos];
        if (ch == '\n') break;
        if (ch == '[') bracket++;
        else if (ch == ']' && bracket > 0) bracket--;
        else if (bracket == 0 && (ch == ' ' || ch == '(' || ch == ')' || ch == '\r' || ch == '\n' || ch == '{' ||
                                  ch == '"')) {
            break;
        }
        r->pos++;
    }
    if (r->pos == start) {
        r->pos++;
        return false;
    }
    str_set(&v->text, sv_make(d + start, r->pos - start));
    v->kind = iequals_c(sv_of(&v->text), "NIL") ? MAIL_IMAP_NIL : MAIL_IMAP_ATOM;
    return true;
}

// Reads one response (through its final CRLF) into `*resp` (zeroed).
static bool reader_response(ImapReader *r, MailImapResponse *resp) {
    if (reader_at_end(r)) return false;
    const char *d = r->d.ptr;
    const size_t n = r->d.len;
    const size_t line_start = r->pos;
    const size_t eol = sv_find_char(r->d, '\n', r->pos);
    str_set(&resp->line, sv_make(d + r->pos, (eol == NPOS ? n : eol) - r->pos));
    if (resp->line.len && resp->line.ptr[resp->line.len - 1] == '\r') str_truncate(&resp->line, resp->line.len - 1);
    reader_skip_spaces(r);
    // tag
    const size_t tstart = r->pos;
    while (r->pos < n && d[r->pos] != ' ' && d[r->pos] != '\r' && d[r->pos] != '\n') r->pos++;
    str_set(&resp->tag, sv_make(d + tstart, r->pos - tstart));
    const StrView tag = sv_of(&resp->tag);
    if (!sv_eq_cstr(tag, "*") && !sv_eq_cstr(tag, "+")) {
        // Tagged status: keep "OK"/"NO"/"BAD" and the rest of the line as atoms/text.
        reader_skip_spaces(r);
        const size_t e2 = sv_find_char(r->d, '\n', r->pos);
        StrView rest = sv_make(d + r->pos, (e2 == NPOS ? n : e2) - r->pos);
        if (rest.len && rest.ptr[rest.len - 1] == '\r') rest.len--;
        MailImapValue v;
        memset(&v, 0, sizeof(v));
        v.kind = MAIL_IMAP_ATOM;
        v.text = str_from(rest);
        array_push(&resp->values, v);
        r->pos = e2 == NPOS ? n : e2 + 1;
        return true;
    }
    while (!reader_at_end(r)) {
        reader_skip_spaces(r);
        if (reader_at_end(r)) break;
        if (d[r->pos] == '\r' || d[r->pos] == '\n') {
            if (d[r->pos] == '\r') r->pos++;
            if (r->pos < n && d[r->pos] == '\n') r->pos++;
            break;
        }
        MailImapValue v;
        memset(&v, 0, sizeof(v));
        v.kind = MAIL_IMAP_NIL;
        if (!reader_value(r, &v, 0)) {
            mail_imap_value_free(&v);
            break;
        }
        array_push(&resp->values, v);
    }
    if (r->pos == line_start) r->pos++;  // never loop in place
    return true;
}

void mail_parse_imap_stream(StrView data, MailImapResponseList *out) {
    ImapReader r = {data, 0};
    for (;;) {
        MailImapResponse resp;
        memset(&resp, 0, sizeof(resp));
        if (!reader_response(&r, &resp)) {
            imap_response_free(&resp);
            break;
        }
        if (resp.tag.len) array_push(out, resp);
        else imap_response_free(&resp);
    }
}

void mail_summary_init(MailSummary *m) {
    memset(m, 0, sizeof(*m));
    m->internal_date = -1;
    m->date = -1;
}

void mail_summary_free(MailSummary *m) {
    strlist_free(&m->flags);
    str_free(&m->subject);
    mail_address_list_free(&m->from);
    mail_address_list_free(&m->to);
    str_free(&m->message_id);
    mail_summary_init(m);
}

void mail_summary_list_free(MailSummaryList *l) {
    for (size_t i = 0; i < l->len; i++) mail_summary_free(&l->items[i]);
    array_free(l);
}

bool mail_summary_has_flag(const MailSummary *m, StrView flag) {
    for (size_t i = 0; i < m->flags.len; i++) {
        if (iequals(sv_of(&m->flags.items[i]), flag)) return true;
    }
    return false;
}

void mail_summary_set_flag(MailSummary *m, StrView flag, bool on) {
    if (on == mail_summary_has_flag(m, flag)) return;
    if (on) {
        strlist_push(&m->flags, flag);
        return;
    }
    size_t w = 0;
    for (size_t i = 0; i < m->flags.len; i++) {
        if (iequals(sv_of(&m->flags.items[i]), flag)) str_free(&m->flags.items[i]);
        else m->flags.items[w++] = m->flags.items[i];
    }
    m->flags.len = w;
}

void mail_folder_init(MailFolder *f) {
    memset(f, 0, sizeof(*f));
    f->delim = '/';
    f->selectable = true;
}

void mail_folder_free(MailFolder *f) {
    str_free(&f->raw);
    str_free(&f->name);
    strlist_free(&f->attrs);
    str_free(&f->role);
    mail_folder_init(f);
}

void mail_folder_list_free(MailFolderList *l) {
    for (size_t i = 0; i < l->len; i++) mail_folder_free(&l->items[i]);
    array_free(l);
}

static bool is_star(const MailImapResponse *r) { return sv_eq_cstr(sv_of(&r->tag), "*"); }

void mail_read_list_responses(const MailImapResponseList *rs, MailFolderList *out) {
    for (size_t ri = 0; ri < rs->len; ri++) {
        const MailImapResponse *r = &rs->items[ri];
        if (!is_star(r) || r->values.len < 4 ||
            !(mail_imap_value_is_atom(&r->values.items[0], SV_LIT("LIST")) ||
              mail_imap_value_is_atom(&r->values.items[0], SV_LIT("XLIST"))))
            continue;
        MailFolder f;
        mail_folder_init(&f);
        const MailImapValue *attrs = &r->values.items[1];
        for (size_t k = 0; k < attrs->items.len; k++) {
            Str a = mail_lower(sv_of(&attrs->items.items[k].text));
            strlist_push(&f.attrs, sv_of(&a));
            str_free(&a);
        }
        const MailImapValue *dv = &r->values.items[2];
        if (dv->kind == MAIL_IMAP_STRING && dv->text.len) f.delim = dv->text.ptr[0];
        str_set(&f.raw, sv_of(&r->values.items[3].text));
        f.name = mail_decode_mailbox_name(sv_of(&f.raw));
        for (size_t k = 0; k < f.attrs.len; k++) {
            const StrView a = sv_of(&f.attrs.items[k]);
            if (sv_eq_cstr(a, "\\noselect") || sv_eq_cstr(a, "\\nonexistent")) f.selectable = false;
            if (sv_eq_cstr(a, "\\trash")) str_set_cstr(&f.role, "trash");
            else if (sv_eq_cstr(a, "\\sent")) str_set_cstr(&f.role, "sent");
            else if (sv_eq_cstr(a, "\\archive")) str_set_cstr(&f.role, "archive");
            else if (sv_eq_cstr(a, "\\all") || sv_eq_cstr(a, "\\allmail")) str_set_cstr(&f.role, "all");
            else if (sv_eq_cstr(a, "\\drafts")) str_set_cstr(&f.role, "drafts");
            else if (sv_eq_cstr(a, "\\junk") || sv_eq_cstr(a, "\\spam")) str_set_cstr(&f.role, "junk");
            else if (sv_eq_cstr(a, "\\flagged") || sv_eq_cstr(a, "\\starred")) str_set_cstr(&f.role, "flagged");
            else if (sv_eq_cstr(a, "\\important") && f.role.len == 0) str_set_cstr(&f.role, "important");
        }
        if (f.role.len == 0) {
            Str leaf_s = mail_lower(sv_of(&f.name));
            StrView leaf = sv_of(&leaf_s);
            const size_t dpos = sv_rfind_char(leaf, f.delim);
            if (dpos != NPOS) leaf = sv_tail(leaf, dpos + 1);
            if (sv_eq_cstr(leaf, "trash") || sv_eq_cstr(leaf, "deleted items") || sv_eq_cstr(leaf, "deleted messages") ||
                sv_eq_cstr(leaf, "bin"))
                str_set_cstr(&f.role, "trash");
            else if (sv_eq_cstr(leaf, "sent") || sv_eq_cstr(leaf, "sent items") || sv_eq_cstr(leaf, "sent mail") ||
                     sv_eq_cstr(leaf, "sent messages"))
                str_set_cstr(&f.role, "sent");
            else if (sv_eq_cstr(leaf, "archive") || sv_eq_cstr(leaf, "archives")) str_set_cstr(&f.role, "archive");
            else if (sv_eq_cstr(leaf, "drafts")) str_set_cstr(&f.role, "drafts");
            else if (sv_eq_cstr(leaf, "junk") || sv_eq_cstr(leaf, "spam") || sv_eq_cstr(leaf, "junk e-mail"))
                str_set_cstr(&f.role, "junk");
            str_free(&leaf_s);
        }
        if (iequals_c(sv_of(&f.raw), "INBOX")) {
            str_set_cstr(&f.raw, "INBOX");
            str_set_cstr(&f.name, "INBOX");
        }
        array_push(out, f);
    }
}

static uint32_t strtoul_str(const Str *s) { return (uint32_t)strtoul(str_cstr(s), NULL, 10); }

void mail_read_fetch_summaries(const MailImapResponseList *rs, MailSummaryList *out) {
    for (size_t ri = 0; ri < rs->len; ri++) {
        const MailImapResponse *r = &rs->items[ri];
        if (!is_star(r) || r->values.len < 3 || !mail_imap_value_is_atom(&r->values.items[1], SV_LIT("FETCH"))) continue;
        const MailImapValue *list = &r->values.items[2];
        if (list->kind != MAIL_IMAP_LIST) continue;
        MailSummary s;
        mail_summary_init(&s);
        s.seq = strtoul_str(&r->values.items[0].text);
        Str header_block = STR_INIT;
        for (size_t i = 0; i + 1 < list->items.len; i += 2) {
            const MailImapValue *key = &list->items.items[i];
            const MailImapValue *val = &list->items.items[i + 1];
            Str ks = mail_lower(sv_of(&key->text));
            const StrView k = sv_of(&ks);
            if (sv_eq_cstr(k, "uid")) s.uid = strtoul_str(&val->text);
            else if (sv_eq_cstr(k, "flags")) {
                for (size_t f = 0; f < val->items.len; f++) strlist_push(&s.flags, sv_of(&val->items.items[f].text));
            } else if (sv_eq_cstr(k, "internaldate")) s.internal_date = mail_parse_date(sv_of(&val->text));
            else if (sv_eq_cstr(k, "rfc822.size")) s.size = (uint64_t)strtoull(str_cstr(&val->text), NULL, 10);
            else if (starts_with_c(k, "body[") || starts_with_c(k, "rfc822.header")) str_append(&header_block, sv_of(&val->text));
            str_free(&ks);
        }
        if (s.uid == 0) {
            str_free(&header_block);
            mail_summary_free(&s);
            continue;
        }
        if (header_block.len) {
            MailHeaderList hs = {NULL, 0, 0};
            mail_parse_headers(sv_of(&header_block), &hs);
            str_free(&s.subject);
            s.subject = mail_decode_header_words(mail_header_value(&hs, SV_LIT("Subject")));
            mail_parse_address_list(mail_header_value(&hs, SV_LIT("From")), &s.from);
            mail_parse_address_list(mail_header_value(&hs, SV_LIT("To")), &s.to);
            s.date = mail_parse_date(mail_header_value(&hs, SV_LIT("Date")));
            str_set(&s.message_id, trim_view(mail_header_value(&hs, SV_LIT("Message-ID"))));
            Str ct = mail_lower(mail_header_value(&hs, SV_LIT("Content-Type")));
            s.has_attachment = starts_with_c(sv_of(&ct), "multipart/mixed");
            str_free(&ct);
            mail_header_list_free(&hs);
        }
        if (s.date < 0) s.date = s.internal_date;
        // A later FETCH for the same UID (flags changed mid-session) updates the earlier one.
        bool merged = false;
        for (size_t k = 0; k < out->len; k++) {
            MailSummary *e = &out->items[k];
            if (e->uid != s.uid) continue;
            strlist_free(&e->flags);
            for (size_t f = 0; f < s.flags.len; f++) strlist_push(&e->flags, sv_of(&s.flags.items[f]));
            if (header_block.len) {
                str_set(&e->subject, sv_of(&s.subject));
                mail_address_list_free(&e->from);
                address_list_copy(&e->from, &s.from);
            }
            merged = true;
        }
        str_free(&header_block);
        if (!merged) array_push(out, s);
        else mail_summary_free(&s);
    }
}

void mail_read_search(const MailImapResponseList *rs, MailU32List *out) {
    for (size_t ri = 0; ri < rs->len; ri++) {
        const MailImapResponse *r = &rs->items[ri];
        if (!is_star(r) || r->values.len == 0 || !mail_imap_value_is_atom(&r->values.items[0], SV_LIT("SEARCH"))) continue;
        for (size_t i = 1; i < r->values.len; i++) {
            if (r->values.items[i].kind != MAIL_IMAP_ATOM) continue;
            const unsigned long v = strtoul(str_cstr(&r->values.items[i].text), NULL, 10);
            if (v > 0) array_push(out, (uint32_t)v);
        }
    }
}

void mail_uid_body_list_free(MailUidBodyList *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].raw);
    array_free(l);
}

void mail_read_fetch_bodies(const MailImapResponseList *rs, MailUidBodyList *out) {
    for (size_t ri = 0; ri < rs->len; ri++) {
        const MailImapResponse *r = &rs->items[ri];
        if (!is_star(r) || r->values.len < 3 || !mail_imap_value_is_atom(&r->values.items[1], SV_LIT("FETCH"))) continue;
        const MailImapValue *list = &r->values.items[2];
        if (list->kind != MAIL_IMAP_LIST) continue;
        uint32_t uid = 0;
        const Str *body = NULL;
        for (size_t i = 0; i + 1 < list->items.len; i += 2) {
            Str ks = mail_lower(sv_of(&list->items.items[i].text));
            const StrView k = sv_of(&ks);
            if (sv_eq_cstr(k, "uid")) uid = strtoul_str(&list->items.items[i + 1].text);
            else if (sv_eq_cstr(k, "body[]") || sv_eq_cstr(k, "body.peek[]") || sv_eq_cstr(k, "rfc822"))
                body = &list->items.items[i + 1].text;
            str_free(&ks);
        }
        if (uid != 0 && body) {
            MailUidBody b = {uid, str_from(sv_of(body))};
            array_push(out, b);
        }
    }
}

MailSelectInfo mail_read_select(const MailImapResponseList *rs) {
    MailSelectInfo s = {0, 0, 0, false};
    for (size_t ri = 0; ri < rs->len; ri++) {
        const MailImapResponse *r = &rs->items[ri];
        if (is_star(r) && r->values.len >= 2 && mail_imap_value_is_atom(&r->values.items[1], SV_LIT("EXISTS"))) {
            s.exists = strtoul_str(&r->values.items[0].text);
            s.ok = true;
        }
        Str up = mail_lower(sv_of(&r->line));
        const size_t v = find_sv(sv_of(&up), "[uidvalidity ", 0);
        if (v != NPOS) s.uidvalidity = (uint32_t)strtoul(str_cstr(&up) + v + 13, NULL, 10);
        const size_t n = find_sv(sv_of(&up), "[uidnext ", 0);
        if (n != NPOS) s.uidnext = (uint32_t)strtoul(str_cstr(&up) + n + 9, NULL, 10);
        str_free(&up);
    }
    return s;
}

Str mail_imap_quote(StrView s) {
    Str out = str_from_cstr("\"");
    for (size_t k = 0; k < s.len; k++) {
        const char c = s.ptr[k];
        if (c == '\r' || c == '\n') continue;
        if (c == '"' || c == '\\') str_push(&out, '\\');
        str_push(&out, c);
    }
    str_push(&out, '"');
    return out;
}

static int cmp_u32(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

Str mail_imap_set(const uint32_t *nums_in, size_t count) {
    uint32_t *nums = xmalloc(xmul(count ? count : 1, sizeof(uint32_t)));
    if (count) memcpy(nums, nums_in, count * sizeof(uint32_t));
    sort_stable(nums, count, sizeof(uint32_t), cmp_u32, NULL);
    size_t n = 0;
    for (size_t k = 0; k < count; k++) {
        if (n == 0 || nums[n - 1] != nums[k]) nums[n++] = nums[k];
    }
    Str out = STR_INIT;
    size_t i = 0;
    while (i < n) {
        size_t j = i;
        while (j + 1 < n && nums[j + 1] == nums[j] + 1) j++;
        if (out.len) str_push(&out, ',');
        str_appendf(&out, "%u", (unsigned)nums[i]);
        if (j > i) str_appendf(&out, ":%u", (unsigned)nums[j]);
        i = j + 1;
    }
    free(nums);
    return out;
}

const char *mail_summary_fetch_items(void) {
    return "(UID FLAGS INTERNALDATE RFC822.SIZE BODY.PEEK[HEADER.FIELDS (FROM TO SUBJECT DATE MESSAGE-ID CONTENT-TYPE)])";
}

void mail_curl_trace_free(MailCurlTrace *t) {
    str_free(&t->received);
    strlist_free(&t->sent);
}

void mail_parse_curl_trace(StrView trace, MailCurlTrace *t) {
    enum { BLOCK_NONE, BLOCK_RECV, BLOCK_SEND } block = BLOCK_NONE;
    Str sent_bytes = STR_INIT;
    size_t pos = 0;
    while (pos < trace.len) {
        size_t eol = sv_find_char(trace, '\n', pos);
        if (eol == NPOS) eol = trace.len;
        StrView line = sv_make(trace.ptr + pos, eol - pos);
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        pos = eol + 1;
        if (starts_with_c(line, "<= ") || starts_with_c(line, "=> ") || starts_with_c(line, "== ")) {
            if (starts_with_c(line, "<= Recv header")) block = BLOCK_RECV;
            else if (starts_with_c(line, "=> Send header")) block = BLOCK_SEND;
            else block = BLOCK_NONE;
            continue;
        }
        if (block == BLOCK_NONE) continue;
        // "0000: 2a 20 4f ..." -- up to 16 hex pairs, then the ASCII column.
        const size_t colon = find_sv(line, ": ", 0);
        if (colon == NPOS || colon == 0) {
            block = BLOCK_NONE;
            continue;
        }
        bool hex_offset = true;
        for (size_t k = 0; k < colon; k++) hex_offset = hex_offset && hex_val(line.ptr[k]) >= 0;
        if (!hex_offset) {
            block = BLOCK_NONE;
            continue;
        }
        const StrView hex = sv_tail(line, colon + 2);
        Str *dst = block == BLOCK_RECV ? &t->received : &sent_bytes;
        for (size_t k = 0; k < 16; k++) {
            const size_t at = k * 3;
            if (at + 2 > hex.len) break;
            const int hi = hex_val(hex.ptr[at]);
            const int lo = hex_val(hex.ptr[at + 1]);
            if (hi < 0 || lo < 0 || (at + 2 < hex.len && hex.ptr[at + 2] != ' ')) break;
            str_push(dst, (char)(hi * 16 + lo));
        }
    }
    // Keep tagged command lines only, minus anything carrying a credential.
    const StrView sb = sv_of(&sent_bytes);
    size_t p = 0;
    while (p < sb.len) {
        size_t e = sv_find_char(sb, '\n', p);
        if (e == NPOS) e = sb.len;
        StrView line = sv_make(sb.ptr + p, e - p);
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        p = e + 1;
        const size_t sp = sv_find_char(line, ' ', 0);
        if (sp == NPOS || sp == 0) continue;
        Str cmd = mail_lower(sv_tail(line, sp + 1));
        const bool secret = starts_with_c(sv_of(&cmd), "login") || starts_with_c(sv_of(&cmd), "authenticate");
        str_free(&cmd);
        if (secret) continue;
        bool tag_ok = isalpha((unsigned char)line.ptr[0]) != 0;
        for (size_t k = 1; k < sp; k++) tag_ok = tag_ok && isalnum((unsigned char)line.ptr[k]) != 0;
        if (tag_ok) strlist_push(&t->sent, line);
    }
    str_free(&sent_bytes);
}

Str mail_tagged_status(const MailCurlTrace *t, const MailImapResponseList *rs, StrView command_prefix) {
    StrView tag = sv_make("", 0);
    for (size_t k = 0; k < t->sent.len; k++) {
        const StrView s = sv_of(&t->sent.items[k]);
        const size_t sp = sv_find_char(s, ' ', 0);
        if (sp == NPOS) continue;
        if (istarts_with(sv_tail(s, sp + 1), command_prefix)) tag = sv_make(s.ptr, sp);
    }
    if (tag.len == 0) return str_from_cstr("");
    for (size_t k = 0; k < rs->len; k++) {
        const MailImapResponse *r = &rs->items[k];
        if (sv_eq(sv_of(&r->tag), tag) && r->values.len) return str_from(sv_of(&r->values.items[0].text));
    }
    return str_from_cstr("");
}

// --- Accounts -----------------------------------------------------------

typedef struct ProviderRow {
    const char *id, *label, *imap_host;
    int imap_port;
    const char *smtp_host;
    int smtp_port;
    bool server_saves_sent;
    const char *password_help;
    const char *domains[5];
} ProviderRow;

static const ProviderRow kProviderRows[] = {
    {"gmail", "Gmail", "imap.gmail.com", 993, "smtp.gmail.com", 465, true,
     "Google account > Security > 2-Step Verification > App passwords (https://myaccount.google.com/apppasswords)",
     {"gmail.com", "googlemail.com", NULL}},
    {"outlook", "Outlook / Microsoft 365", "outlook.office365.com", 993, "smtp.office365.com", 587, true,
     "Microsoft account > Security > Advanced security options > App passwords (accounts that allow IMAP)",
     {"outlook.com", "hotmail.com", "live.com", "msn.com", NULL}},
    {"icloud", "iCloud", "imap.mail.me.com", 993, "smtp.mail.me.com", 587, false,
     "Apple Account > Sign-In and Security > App-Specific Passwords (https://account.apple.com)",
     {"icloud.com", "me.com", "mac.com", NULL}},
    {"yahoo", "Yahoo Mail", "imap.mail.yahoo.com", 993, "smtp.mail.yahoo.com", 465, false,
     "Yahoo Account Security > Generate app password", {"yahoo.com", "ymail.com", "rocketmail.com", NULL}},
    {"fastmail", "Fastmail", "imap.fastmail.com", 993, "smtp.fastmail.com", 465, false,
     "Fastmail Settings > Privacy & Security > App passwords", {"fastmail.com", "fastmail.fm", NULL}},
    {"proton", "Proton Mail (Bridge)", "127.0.0.1", 1143, "127.0.0.1", 1025, false,
     "Proton Mail Bridge shows the IMAP/SMTP password to use", {"proton.me", "protonmail.com", "pm.me", NULL}},
    {"zoho", "Zoho Mail", "imap.zoho.com", 993, "smtp.zoho.com", 465, false, "Zoho Accounts > Security > App Passwords",
     {"zoho.com", "zohomail.com", NULL}},
    {"aol", "AOL Mail", "imap.aol.com", 993, "smtp.aol.com", 465, false, "AOL Account Security > Generate app password",
     {"aol.com", NULL}},
    {"gmx", "GMX", "imap.gmx.com", 993, "mail.gmx.com", 465, false, "GMX settings > enable POP3/IMAP access",
     {"gmx.com", "gmx.net", "gmx.de", NULL}},
};

#define PROVIDER_COUNT (sizeof(kProviderRows) / sizeof(kProviderRows[0]))

static MailProvider g_providers[PROVIDER_COUNT];
static Once g_providers_once = ONCE_INIT;

static void providers_build(void) {
    for (size_t i = 0; i < PROVIDER_COUNT; i++) {
        const ProviderRow *r = &kProviderRows[i];
        MailProvider *p = &g_providers[i];
        p->id = str_from_cstr(r->id);
        p->label = str_from_cstr(r->label);
        p->imap_host = str_from_cstr(r->imap_host);
        p->imap_port = r->imap_port;
        p->smtp_host = str_from_cstr(r->smtp_host);
        p->smtp_port = r->smtp_port;
        p->server_saves_sent = r->server_saves_sent;
        p->password_help = str_from_cstr(r->password_help);
        for (size_t d = 0; r->domains[d]; d++) strlist_push_cstr(&p->domains, r->domains[d]);
    }
}

const MailProvider *mail_providers(size_t *count) {
    once_run(&g_providers_once, providers_build);
    *count = PROVIDER_COUNT;
    return g_providers;
}

const MailProvider *mail_provider_for_email(StrView email) {
    const size_t at = sv_rfind_char(email, '@');
    if (at == NPOS) return NULL;
    Str domain = mail_lower(trim_view(sv_tail(email, at + 1)));
    size_t n = 0;
    const MailProvider *ps = mail_providers(&n);
    const MailProvider *found = NULL;
    for (size_t i = 0; i < n && !found; i++) {
        for (size_t d = 0; d < ps[i].domains.len && !found; d++) {
            if (sv_eq(sv_of(&ps[i].domains.items[d]), sv_of(&domain))) found = &ps[i];
        }
    }
    str_free(&domain);
    return found;
}

const MailProvider *mail_provider_by_id(StrView id) {
    size_t n = 0;
    const MailProvider *ps = mail_providers(&n);
    for (size_t i = 0; i < n; i++) {
        if (sv_eq(sv_of(&ps[i].id), id)) return &ps[i];
    }
    return NULL;
}

void mail_account_init(MailAccount *a) {
    memset(a, 0, sizeof(*a));
    a->imap_port = 993;
    a->smtp_port = 465;
    a->secret = str_from_cstr("keychain");
}

#define MAIL_ACCOUNT_STRS(X)                                                                                      \
    X(id) X(name) X(email) X(username) X(provider) X(imap_host) X(smtp_host) X(secret) X(secret_command)        \
    X(oauth_provider) X(oauth_client_id) X(oauth_client_secret) X(oauth_auth_url) X(oauth_token_url)            \
    X(oauth_scope) X(signature) X(trash) X(archive) X(sent) X(drafts)

void mail_account_free(MailAccount *a) {
#define FREE_FIELD(f) str_free(&a->f);
    MAIL_ACCOUNT_STRS(FREE_FIELD)
#undef FREE_FIELD
    memset(a, 0, sizeof(*a));
}

void mail_account_copy(MailAccount *dst, const MailAccount *src) {
    mail_account_free(dst);
    *dst = *src;
#define COPY_FIELD(f) dst->f = str_from(sv_of(&src->f));
    MAIL_ACCOUNT_STRS(COPY_FIELD)
#undef COPY_FIELD
}

void mail_account_list_free(MailAccountList *l) {
    for (size_t i = 0; i < l->len; i++) mail_account_free(&l->items[i]);
    array_free(l);
}

StrView mail_account_login(const MailAccount *a) {
    return a->username.len == 0 ? sv_of(&a->email) : sv_of(&a->username);
}

bool mail_account_uses_oauth(const MailAccount *a) { return a->oauth2 || a->oauth_provider.len != 0; }

Str mail_account_from_line(const MailAccount *a) {
    MailAddress addr = {a->name, a->email};  // borrowed for the call
    return mail_format_address_list(&addr, 1);
}

void mail_apply_provider_defaults(MailAccount *a) {
    const MailProvider *p = mail_provider_by_id(sv_of(&a->provider));
    if (!p && a->provider.len == 0) {
        p = mail_provider_for_email(sv_of(&a->email));
        if (p) str_set(&a->provider, sv_of(&p->id));
    }
    if (!p) return;
    if (a->imap_host.len == 0) {
        str_set(&a->imap_host, sv_of(&p->imap_host));
        a->imap_port = p->imap_port;
    }
    if (a->smtp_host.len == 0) {
        str_set(&a->smtp_host, sv_of(&p->smtp_host));
        a->smtp_port = p->smtp_port;
    }
    if (sv_eq_cstr(sv_of(&p->id), "gmail")) a->server_saves_sent = true;
    if (sv_eq_cstr(sv_of(&p->id), "proton")) a->insecure = true;  // Bridge listens on localhost without TLS by default
}

// JSON readers with the C++ Json accessors' fallbacks.
static const JsonValue *jget(const JsonValue *obj, const char *key) { return json_object_get(obj, svc(key)); }

static StrView jstr(const JsonValue *obj, const char *key, const char *fallback) {
    const JsonValue *v = jget(obj, key);
    return v && v->type == JSON_STRING ? sv_of(&v->string) : svc(fallback);
}

/** @brief Json::as_int: the number truncated to int; out of range (UB in C++) gives INT_MIN, as x86 did. */
static int jint(const JsonValue *obj, const char *key, int fallback) {
    const JsonValue *v = jget(obj, key);
    if (!v || v->type != JSON_NUMBER) return fallback;
    const double n = v->number;
    if (!(n > -2147483649.0 && n < 2147483648.0)) return (-2147483647 - 1);
    return (int)n;
}

static bool jbool(const JsonValue *obj, const char *key, bool fallback) {
    const JsonValue *v = jget(obj, key);
    return v && v->type == JSON_BOOL ? v->boolean : fallback;
}

static double jnum(const JsonValue *obj, const char *key, double fallback) {
    const JsonValue *v = jget(obj, key);
    return v && v->type == JSON_NUMBER ? v->number : fallback;
}

bool mail_load_accounts(const char *path, MailAccountList *out, Str *error) {
    Str text = STR_INIT;
    if (!fs_read_file(path, &text)) {
        str_free(&text);
        return true;
    }
    JsonValue root;
    json_init(&root);
    if (!json_parse(sv_of(&text), &root) || root.type != JSON_OBJECT) {
        if (error) {
            str_set_cstr(error, path);
            str_append_cstr(error, " is not valid JSON");
        }
        json_free(&root);
        str_free(&text);
        return false;
    }
    str_free(&text);
    const JsonValue *list = jget(&root, "accounts");
    const size_t n = list && list->type == JSON_ARRAY ? list->len : 0;
    for (size_t i = 0; i < n; i++) {
        const JsonValue *j = &list->items[i];
        if (j->type != JSON_OBJECT) continue;
        MailAccount a;
        mail_account_init(&a);
        str_set(&a.id, jstr(j, "id", ""));
        str_set(&a.name, jstr(j, "name", ""));
        str_set(&a.email, jstr(j, "email", ""));
        str_set(&a.username, jstr(j, "username", ""));
        str_set(&a.provider, jstr(j, "provider", ""));
        str_set(&a.imap_host, jstr(j, "imap_host", ""));
        a.imap_port = jint(j, "imap_port", 993);
        str_set(&a.smtp_host, jstr(j, "smtp_host", ""));
        a.smtp_port = jint(j, "smtp_port", 465);
        str_set(&a.secret, jstr(j, "secret", "keychain"));
        str_set(&a.secret_command, jstr(j, "secret_command", ""));
        a.oauth2 = jbool(j, "oauth2", false);
        str_set(&a.oauth_provider, jstr(j, "oauth_provider", ""));
        str_set(&a.oauth_client_id, jstr(j, "oauth_client_id", ""));
        str_set(&a.oauth_client_secret, jstr(j, "oauth_client_secret", ""));
        str_set(&a.oauth_auth_url, jstr(j, "oauth_auth_url", ""));
        str_set(&a.oauth_token_url, jstr(j, "oauth_token_url", ""));
        str_set(&a.oauth_scope, jstr(j, "oauth_scope", ""));
        a.server_saves_sent = jbool(j, "server_saves_sent", false);
        a.insecure = jbool(j, "insecure", false);
        str_set(&a.signature, jstr(j, "signature", ""));
        str_set(&a.trash, jstr(j, "trash", ""));
        str_set(&a.archive, jstr(j, "archive", ""));
        str_set(&a.sent, jstr(j, "sent", ""));
        str_set(&a.drafts, jstr(j, "drafts", ""));
        if (a.email.len == 0) {
            mail_account_free(&a);
            continue;
        }
        const bool had_saves_sent = jget(j, "server_saves_sent") != NULL;
        mail_apply_provider_defaults(&a);
        if (had_saves_sent) a.server_saves_sent = jbool(j, "server_saves_sent", false);
        if (a.id.len == 0) {
            Str id = mail_account_id_for(sv_of(&a.email), out->items, out->len);
            str_move(&a.id, &id);
        }
        array_push(out, a);
    }
    json_free(&root);
    return true;
}

typedef struct AccountWriter {
    Str s;
} AccountWriter;

static void acc_field_json(AccountWriter *w, const char *k, const JsonValue *v, bool last) {
    str_append_cstr(&w->s, "      \"");
    str_append_cstr(&w->s, k);
    str_append_cstr(&w->s, "\": ");
    json_dump(&w->s, v);
    str_append_cstr(&w->s, last ? "\n" : ",\n");
}

static void acc_field_str(AccountWriter *w, const char *k, const Str *v) {
    JsonValue j;
    json_init(&j);
    json_set_string(&j, sv_of(v));
    acc_field_json(w, k, &j, false);
    json_free(&j);
}

static void acc_field_num(AccountWriter *w, const char *k, int v) {
    JsonValue j;
    json_init(&j);
    json_set_number(&j, (double)v);
    acc_field_json(w, k, &j, false);
    json_free(&j);
}

static void acc_field_bool(AccountWriter *w, const char *k, bool v, bool last) {
    JsonValue j;
    json_init(&j);
    json_set_bool(&j, v);
    acc_field_json(w, k, &j, last);
    json_free(&j);
}

/** @brief Writes `data` to `path` + ".tmp" (owner-only), then renames it over `path`. */
static bool write_private_replace(const char *path, StrView data) {
    Str tmp = str_from_cstr(path);
    str_append_cstr(&tmp, ".tmp");
    if (!fs_write_file(str_cstr(&tmp), data)) {
        str_free(&tmp);
        return false;
    }
#if !defined(_WIN32)
    chmod(str_cstr(&tmp), 0600);
#endif
    remove(path);
    const bool ok = rename(str_cstr(&tmp), path) == 0;
    str_free(&tmp);
    return ok;
}

bool mail_save_accounts(const char *path, const MailAccount *accounts, size_t n) {
    // Pretty-printed by hand so the file reads (and diffs) well when edited.
    AccountWriter w = {str_from_cstr("{\n  \"accounts\": [\n")};
    for (size_t i = 0; i < n; i++) {
        const MailAccount *a = &accounts[i];
        str_append_cstr(&w.s, "    {\n");
        acc_field_str(&w, "id", &a->id);
        acc_field_str(&w, "name", &a->name);
        acc_field_str(&w, "email", &a->email);
        if (a->username.len) acc_field_str(&w, "username", &a->username);
        acc_field_str(&w, "provider", &a->provider);
        acc_field_str(&w, "imap_host", &a->imap_host);
        acc_field_num(&w, "imap_port", a->imap_port);
        acc_field_str(&w, "smtp_host", &a->smtp_host);
        acc_field_num(&w, "smtp_port", a->smtp_port);
        acc_field_str(&w, "secret", &a->secret);
        if (a->secret_command.len) acc_field_str(&w, "secret_command", &a->secret_command);
        if (a->oauth2) acc_field_bool(&w, "oauth2", true, false);
        if (a->oauth_provider.len) acc_field_str(&w, "oauth_provider", &a->oauth_provider);
        if (a->oauth_client_id.len) acc_field_str(&w, "oauth_client_id", &a->oauth_client_id);
        if (a->oauth_client_secret.len) acc_field_str(&w, "oauth_client_secret", &a->oauth_client_secret);
        if (a->oauth_auth_url.len) acc_field_str(&w, "oauth_auth_url", &a->oauth_auth_url);
        if (a->oauth_token_url.len) acc_field_str(&w, "oauth_token_url", &a->oauth_token_url);
        if (a->oauth_scope.len) acc_field_str(&w, "oauth_scope", &a->oauth_scope);
        if (a->insecure) acc_field_bool(&w, "insecure", true, false);
        if (a->signature.len) acc_field_str(&w, "signature", &a->signature);
        if (a->trash.len) acc_field_str(&w, "trash", &a->trash);
        if (a->archive.len) acc_field_str(&w, "archive", &a->archive);
        if (a->sent.len) acc_field_str(&w, "sent", &a->sent);
        if (a->drafts.len) acc_field_str(&w, "drafts", &a->drafts);
        acc_field_bool(&w, "server_saves_sent", a->server_saves_sent, true);
        str_append_cstr(&w.s, i + 1 < n ? "    },\n" : "    }\n");
    }
    str_append_cstr(&w.s, "  ]\n}\n");
    const bool ok = write_private_replace(path, sv_of(&w.s));
    str_free(&w.s);
    return ok;
}

Str mail_account_id_for(StrView email, const MailAccount *existing, size_t n) {
    const size_t at = sv_find_char(email, '@', 0);
    Str base = mail_lower(at == NPOS ? email : sv_make(email.ptr, at));
    Str clean = STR_INIT;
    for (size_t k = 0; k < base.len; k++) {
        const char c = base.ptr[k];
        if (isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_') str_push(&clean, c);
    }
    str_free(&base);
    if (clean.len == 0) str_set_cstr(&clean, "mail");
    Str id = str_from(sv_of(&clean));
    for (int k = 2;; k++) {
        bool taken = false;
        for (size_t i = 0; i < n; i++) taken = taken || sv_eq(sv_of(&existing[i].id), sv_of(&id));
        if (!taken) break;
        str_set(&id, sv_of(&clean));
        str_appendf(&id, "%d", k);
    }
    str_free(&clean);
    return id;
}

// --- OAuth2 browser sign-in -----------------------------------------------

typedef struct OAuthRow {
    const char *id, *label, *auth_url, *token_url, *scope, *redirect_host, *extra_params;
    bool needs_secret;
    const char *console_url;
} OAuthRow;

static const OAuthRow kOAuthRows[] = {
    {"google", "Google", "https://accounts.google.com/o/oauth2/v2/auth", "https://oauth2.googleapis.com/token",
     "https://mail.google.com/ openid email profile", "127.0.0.1", "access_type=offline&prompt=consent", true,
     "https://console.cloud.google.com/auth/clients"},
    {"microsoft", "Microsoft", "https://login.microsoftonline.com/common/oauth2/v2.0/authorize",
     "https://login.microsoftonline.com/common/oauth2/v2.0/token",
     "https://outlook.office.com/IMAP.AccessAsUser.All https://outlook.office.com/SMTP.Send offline_access openid "
     "email profile",
     "localhost", "prompt=select_account", false,
     "https://portal.azure.com/#view/Microsoft_AAD_RegisteredApps/ApplicationsListBlade"},
};

#define OAUTH_COUNT (sizeof(kOAuthRows) / sizeof(kOAuthRows[0]))

static MailOAuthProvider g_oauth[OAUTH_COUNT];
static Once g_oauth_once = ONCE_INIT;

static void oauth_fill(MailOAuthProvider *p, const OAuthRow *r) {
    p->id = str_from_cstr(r->id);
    p->label = str_from_cstr(r->label);
    p->auth_url = str_from_cstr(r->auth_url);
    p->token_url = str_from_cstr(r->token_url);
    p->scope = str_from_cstr(r->scope);
    p->redirect_host = str_from_cstr(r->redirect_host);
    p->extra_params = str_from_cstr(r->extra_params);
    p->needs_secret = r->needs_secret;
    p->console_url = str_from_cstr(r->console_url);
}

static void oauth_build(void) {
    for (size_t i = 0; i < OAUTH_COUNT; i++) oauth_fill(&g_oauth[i], &kOAuthRows[i]);
}

const MailOAuthProvider *mail_oauth_providers(size_t *count) {
    once_run(&g_oauth_once, oauth_build);
    *count = OAUTH_COUNT;
    return g_oauth;
}

void mail_oauth_provider_free(MailOAuthProvider *p) {
    str_free(&p->id);
    str_free(&p->label);
    str_free(&p->auth_url);
    str_free(&p->token_url);
    str_free(&p->scope);
    str_free(&p->redirect_host);
    str_free(&p->extra_params);
    str_free(&p->console_url);
    p->needs_secret = false;
}

void mail_oauth_provider_copy(MailOAuthProvider *dst, const MailOAuthProvider *src) {
    mail_oauth_provider_free(dst);
    dst->id = str_from(sv_of(&src->id));
    dst->label = str_from(sv_of(&src->label));
    dst->auth_url = str_from(sv_of(&src->auth_url));
    dst->token_url = str_from(sv_of(&src->token_url));
    dst->scope = str_from(sv_of(&src->scope));
    dst->redirect_host = str_from(sv_of(&src->redirect_host));
    dst->extra_params = str_from(sv_of(&src->extra_params));
    dst->needs_secret = src->needs_secret;
    dst->console_url = str_from(sv_of(&src->console_url));
}

const MailOAuthProvider *mail_oauth_provider_by_id(StrView id) {
    size_t n = 0;
    const MailOAuthProvider *ps = mail_oauth_providers(&n);
    for (size_t i = 0; i < n; i++) {
        if (sv_eq(sv_of(&ps[i].id), id)) return &ps[i];
    }
    return NULL;
}

const MailOAuthProvider *mail_oauth_provider_for_mail(StrView mail_provider) {
    if (sv_eq_cstr(mail_provider, "gmail")) return mail_oauth_provider_by_id(SV_LIT("google"));
    if (sv_eq_cstr(mail_provider, "outlook")) return mail_oauth_provider_by_id(SV_LIT("microsoft"));
    return NULL;
}

static void env_or(Str *out, const char *name, const char *fallback) {
    const char *v = getenv(name);
    str_set_cstr(out, v && *v ? v : fallback);
}

static void builtin_client(StrView provider_id, Str *id, Str *secret) {
    str_clear(id);
    str_clear(secret);
    if (sv_eq_cstr(provider_id, "google")) {
        env_or(id, "MEP_GOOGLE_OAUTH_CLIENT_ID", MEP_GOOGLE_OAUTH_CLIENT_ID);
        env_or(secret, "MEP_GOOGLE_OAUTH_CLIENT_SECRET", MEP_GOOGLE_OAUTH_CLIENT_SECRET);
    } else if (sv_eq_cstr(provider_id, "microsoft")) {
        env_or(id, "MEP_MICROSOFT_OAUTH_CLIENT_ID", MEP_MICROSOFT_OAUTH_CLIENT_ID);
    }
}

bool mail_has_builtin_oauth_client(StrView provider_id) {
    Str id = STR_INIT, secret = STR_INIT;
    builtin_client(provider_id, &id, &secret);
    const MailOAuthProvider *p = mail_oauth_provider_by_id(provider_id);
    const bool ok = id.len != 0 && (!p || !p->needs_secret || secret.len != 0);
    str_free(&id);
    str_free(&secret);
    return ok;
}

void mail_fill_builtin_oauth_client(MailAccount *a) {
    if (a->oauth_client_id.len || !mail_has_builtin_oauth_client(sv_of(&a->oauth_provider))) return;
    builtin_client(sv_of(&a->oauth_provider), &a->oauth_client_id, &a->oauth_client_secret);
}

Str mail_preset_for_oauth(StrView oauth_provider) {
    if (sv_eq_cstr(oauth_provider, "google")) return str_from_cstr("gmail");
    if (sv_eq_cstr(oauth_provider, "microsoft")) return str_from_cstr("outlook");
    return str_from_cstr("");
}

void mail_parse_id_token_claims(StrView jwt, Str *email, Str *name) {
    const size_t a = sv_find_char(jwt, '.', 0);
    const size_t b = a == NPOS ? a : sv_find_char(jwt, '.', a + 1);
    if (b == NPOS) return;
    Str payload = mail_base64_decode(sv_make(jwt.ptr + a + 1, b - a - 1));
    JsonValue claims;
    json_init(&claims);
    if (json_parse(sv_of(&payload), &claims) && claims.type == JSON_OBJECT) {
        str_set(email, jstr(&claims, "email", ""));
        // Microsoft personal accounts may carry the address only as the sign-in name.
        if (email->len == 0) {
            const StrView upn = jstr(&claims, "preferred_username", "");
            if (sv_find_char(upn, '@', 0) != NPOS) str_set(email, upn);
        }
        str_set(name, jstr(&claims, "name", ""));
    }
    json_free(&claims);
    str_free(&payload);
}

bool mail_account_oauth_provider(const MailAccount *a, MailOAuthProvider *out) {
    if (a->oauth_provider.len == 0) return false;
    const MailOAuthProvider *preset = mail_oauth_provider_by_id(sv_of(&a->oauth_provider));
    MailOAuthProvider p;
    memset(&p, 0, sizeof(p));
    if (preset) {
        mail_oauth_provider_copy(&p, preset);
    } else {
        p.id = str_from(sv_of(&a->oauth_provider));
        p.label = str_from(sv_of(&a->oauth_provider));
        p.redirect_host = str_from_cstr("127.0.0.1");
    }
    if (a->oauth_auth_url.len) str_set(&p.auth_url, sv_of(&a->oauth_auth_url));
    if (a->oauth_token_url.len) str_set(&p.token_url, sv_of(&a->oauth_token_url));
    if (a->oauth_scope.len) str_set(&p.scope, sv_of(&a->oauth_scope));
    if (p.auth_url.len == 0 || p.token_url.len == 0) {
        mail_oauth_provider_free(&p);
        return false;
    }
    mail_oauth_provider_free(out);
    *out = p;
    return true;
}

static uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

Str mail_sha256(StrView data) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
        0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
        0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2};
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    // The padded tail: what is left after the whole 64-byte blocks, 0x80, zeros, the bit length.
    const size_t whole = data.len / 64 * 64;
    unsigned char tail[128];
    const size_t rest = data.len - whole;
    memset(tail, 0, sizeof(tail));
    if (rest) memcpy(tail, data.ptr + whole, rest);
    tail[rest] = 0x80;
    const size_t tail_len = rest + 1 + 8 <= 64 ? 64 : 128;
    const uint64_t bits = (uint64_t)data.len * 8;
    for (int i = 0; i < 8; i++) tail[tail_len - 1 - (size_t)i] = (unsigned char)((bits >> (i * 8)) & 0xFF);
    const size_t total = whole + tail_len;
    for (size_t off = 0; off < total; off += 64) {
        const unsigned char *blk = off < whole ? (const unsigned char *)data.ptr + off : tail + (off - whole);
        uint32_t w[64];
        for (size_t i = 0; i < 16; i++) {
            w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) | ((uint32_t)blk[i * 4 + 2] << 8) |
                   (uint32_t)blk[i * 4 + 3];
        }
        for (size_t i = 16; i < 64; i++) {
            const uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (size_t i = 0; i < 64; i++) {
            const uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            const uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + t1;
            d = c;
            c = b;
            b = a;
            a = t1 + t2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    }
    Str out = STR_INIT;
    str_reserve(&out, 32);
    for (int v = 0; v < 8; v++) {
        for (int i = 3; i >= 0; i--) str_push(&out, (char)((h[v] >> (i * 8)) & 0xFF));
    }
    return out;
}

Str mail_base64_url(StrView in) {
    Str b = mail_base64_encode(in, 0);
    while (b.len && b.ptr[b.len - 1] == '=') str_truncate(&b, b.len - 1);
    for (size_t k = 0; k < b.len; k++) {
        if (b.ptr[k] == '+') b.ptr[k] = '-';
        else if (b.ptr[k] == '/') b.ptr[k] = '_';
    }
    return b;
}

Str mail_pkce_challenge(StrView verifier) {
    Str d = mail_sha256(verifier);
    Str out = mail_base64_url(sv_of(&d));
    str_free(&d);
    return out;
}

Str mail_url_encode_component(StrView s) { return mail_url_encode_path(s, false); }

Str mail_url_decode_component(StrView s) {
    Str out = STR_INIT;
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] == '+') {
            str_push(&out, ' ');
        } else if (s.ptr[i] == '%' && i + 2 < s.len && hex_val(s.ptr[i + 1]) >= 0 && hex_val(s.ptr[i + 2]) >= 0) {
            str_push(&out, (char)(hex_val(s.ptr[i + 1]) * 16 + hex_val(s.ptr[i + 2])));
            i += 2;
        } else {
            str_push(&out, s.ptr[i]);
        }
    }
    return out;
}

void mail_query_list_free(MailQueryList *l) {
    for (size_t i = 0; i < l->len; i++) {
        str_free(&l->items[i].key);
        str_free(&l->items[i].value);
    }
    array_free(l);
}

void mail_parse_query(StrView query, MailQueryList *out) {
    size_t pos = 0;
    while (pos <= query.len) {
        size_t amp = sv_find_char(query, '&', pos);
        if (amp == NPOS) amp = query.len;
        const StrView part = sv_make(query.ptr + pos, amp - pos);
        if (part.len) {
            const size_t eq = sv_find_char(part, '=', 0);
            MailQueryPair p;
            if (eq == NPOS) {
                p.key = mail_url_decode_component(part);
                p.value = str_from_cstr("");
            } else {
                p.key = mail_url_decode_component(sv_make(part.ptr, eq));
                p.value = mail_url_decode_component(sv_tail(part, eq + 1));
            }
            array_push(out, p);
        }
        pos = amp + 1;
    }
}

static void append_encoded(Str *url, const char *label, StrView v) {
    Str e = mail_url_encode_component(v);
    str_append_cstr(url, label);
    str_append(url, sv_of(&e));
    str_free(&e);
}

Str mail_oauth_authorize_url(const MailOAuthProvider *p, StrView client_id, StrView redirect_uri, StrView state,
                             StrView challenge, StrView login_hint) {
    Str url = str_from(sv_of(&p->auth_url));
    str_append_cstr(&url, sv_find_char(sv_of(&p->auth_url), '?', 0) == NPOS ? "?" : "&");
    append_encoded(&url, "response_type=code&client_id=", client_id);
    append_encoded(&url, "&redirect_uri=", redirect_uri);
    append_encoded(&url, "&scope=", sv_of(&p->scope));
    append_encoded(&url, "&state=", state);
    append_encoded(&url, "&code_challenge=", challenge);
    str_append_cstr(&url, "&code_challenge_method=S256");
    if (login_hint.len) append_encoded(&url, "&login_hint=", login_hint);
    if (p->extra_params.len) {
        str_push(&url, '&');
        str_append(&url, sv_of(&p->extra_params));
    }
    return url;
}

void mail_oauth_tokens_free(MailOAuthTokens *t) {
    str_free(&t->email);
    str_free(&t->name);
    str_free(&t->access_token);
    str_free(&t->refresh_token);
    str_free(&t->scope);
    str_free(&t->error);
    t->expires_in = 0;
}

/** @brief static_cast<long long>(double), defined for every input: out of range gives LLONG_MIN, as x86 did. */
static long long double_to_ll(double d) {
    if (!(d > -9223372036854775808.0 - 1.0 && d < 9223372036854775808.0)) return (-9223372036854775807LL - 1);
    return (long long)d;
}

void mail_parse_token_response(StrView json, MailOAuthTokens *t) {
    JsonValue j;
    json_init(&j);
    if (!json_parse(json, &j) || j.type != JSON_OBJECT) {
        str_set_cstr(&t->error, "the sign-in server sent no usable answer");
        json_free(&j);
        return;
    }
    str_set(&t->access_token, jstr(&j, "access_token", ""));
    mail_parse_id_token_claims(jstr(&j, "id_token", ""), &t->email, &t->name);
    str_set(&t->refresh_token, jstr(&j, "refresh_token", ""));
    t->expires_in = double_to_ll(jnum(&j, "expires_in", 0.0));
    str_set(&t->scope, jstr(&j, "scope", ""));
    const StrView err = jstr(&j, "error", "");
    if (err.len) {
        str_set(&t->error, err);
        const StrView desc = jstr(&j, "error_description", "");
        if (desc.len) {
            str_append_cstr(&t->error, ": ");
            str_append(&t->error, desc);
        }
    } else if (t->access_token.len == 0) {
        str_set_cstr(&t->error, "the sign-in server sent no access token");
    }
    json_free(&j);
}

Str mail_missing_mail_scope(const MailOAuthProvider *p, StrView granted) {
    static const char kGmail[] = "https://mail.google.com/";
    if (!sv_eq_cstr(sv_of(&p->id), "google") || granted.len == 0) return str_from_cstr("");
    if (find_sv(sv_of(&p->scope), kGmail, 0) == NPOS) return str_from_cstr("");  // an account-set scope: not ours to judge
    size_t pos = 0;
    while (pos < granted.len) {
        size_t end = sv_find_char(granted, ' ', pos);
        if (end == NPOS) end = granted.len;
        if (sv_eq_cstr(sv_make(granted.ptr + pos, end - pos), kGmail)) return str_from_cstr("");
        pos = end + 1;
    }
    return str_from_cstr(kGmail);
}

// --- curl ---------------------------------------------------------------

Str mail_curl_config_quote(StrView s) {
    Str out = str_from_cstr("\"");
    for (size_t k = 0; k < s.len; k++) {
        const char c = s.ptr[k];
        switch (c) {
            case '\\': str_append_cstr(&out, "\\\\"); break;
            case '"': str_append_cstr(&out, "\\\""); break;
            case '\n': str_append_cstr(&out, "\\n"); break;
            case '\r': str_append_cstr(&out, "\\r"); break;
            case '\t': str_append_cstr(&out, "\\t"); break;
            default: str_push(&out, c);
        }
    }
    str_push(&out, '"');
    return out;
}

Str mail_url_encode_path(StrView s, bool keep_slash) {
    static const char kHex[] = "0123456789ABCDEF";
    Str out = STR_INIT;
    for (size_t k = 0; k < s.len; k++) {
        const char c = s.ptr[k];
        const unsigned char u = (unsigned char)c;
        if (isalnum(u) || c == '-' || c == '.' || c == '_' || c == '~' || (keep_slash && c == '/')) {
            str_push(&out, c);
        } else {
            str_push(&out, '%');
            str_push(&out, kHex[u >> 4]);
            str_push(&out, kHex[u & 15]);
        }
    }
    return out;
}

Str mail_imap_url(const MailAccount *a, StrView mailbox_raw) {
    // Port 143 means STARTTLS (required unless `insecure`, see mail_net.c); anything else implicit TLS.
    const bool implicit_tls = !a->insecure && a->imap_port != 143;
    Str url = str_from_cstr(implicit_tls ? "imaps://" : "imap://");
    str_append(&url, sv_of(&a->imap_host));
    str_appendf(&url, ":%d/", a->imap_port);
    // curl splits the path on ';' for its own parameters and URL-decodes
    // the rest, so everything but the hierarchy '/' is percent-encoded.
    if (mailbox_raw.len) {
        Str e = mail_url_encode_path(mailbox_raw, true);
        str_append(&url, sv_of(&e));
        str_free(&e);
    }
    return url;
}

Str mail_smtp_url(const MailAccount *a) {
    const bool implicit_tls = a->smtp_port == 465 && !a->insecure;
    Str url = str_from_cstr(implicit_tls ? "smtps://" : "smtp://");
    str_append(&url, sv_of(&a->smtp_host));
    str_appendf(&url, ":%d", a->smtp_port);
    return url;
}

// --- Safety checks --------------------------------------------------------

bool mail_is_loopback_host(StrView host_in) {
    Str hs = mail_lower(trim_view(host_in));
    StrView host = sv_of(&hs);
    if (host.len >= 2 && host.ptr[0] == '[' && host.ptr[host.len - 1] == ']') host = sv_make(host.ptr + 1, host.len - 2);
    bool ok;
    if (sv_eq_cstr(host, "localhost") || sv_eq_cstr(host, "::1")) {
        ok = true;
    } else if (!starts_with_c(host, "127.")) {
        // 127.0.0.0/8, written as four decimal octets.
        ok = false;
    } else {
        int dots = 0;
        ok = true;
        for (size_t k = 0; k < host.len && ok; k++) {
            if (host.ptr[k] == '.') dots++;
            else if (!isdigit((unsigned char)host.ptr[k])) ok = false;
        }
        ok = ok && dots == 3;
    }
    str_free(&hs);
    return ok;
}

Str mail_url_host(StrView url) {
    const size_t scheme = find_sv(url, "://", 0);
    if (scheme == NPOS) return str_from_cstr("");
    const StrView rest = sv_tail(url, scheme + 3);
    const size_t end = sv_find_any(rest, "/?#", 0);
    StrView authority = end == NPOS ? rest : sv_make(rest.ptr, end);
    const size_t at = sv_rfind_char(authority, '@');
    if (at != NPOS) authority = sv_tail(authority, at + 1);
    if (authority.len && authority.ptr[0] == '[') {
        const size_t close = sv_find_char(authority, ']', 0);
        return str_from(close == NPOS ? authority : sv_make(authority.ptr, close + 1));
    }
    const size_t colon = sv_rfind_char(authority, ':');
    return str_from(colon == NPOS ? authority : sv_make(authority.ptr, colon));
}

bool mail_is_safe_auth_url(StrView url) {
    Str lower = mail_lower(url);
    bool ok = false;
    if (starts_with_c(sv_of(&lower), "https://")) {
        Str h = mail_url_host(url);
        ok = h.len != 0;
        str_free(&h);
    } else if (starts_with_c(sv_of(&lower), "http://")) {
        Str h = mail_url_host(url);
        ok = mail_is_loopback_host(sv_of(&h));
        str_free(&h);
    }
    str_free(&lower);
    return ok;
}

Str mail_clean_pasted_value(StrView s) {
    StrView v = trim_view(s);
    while (v.len >= 2 && ((v.ptr[0] == '"' && v.ptr[v.len - 1] == '"') || (v.ptr[0] == '\'' && v.ptr[v.len - 1] == '\''))) {
        v = trim_view(sv_make(v.ptr + 1, v.len - 2));
    }
    return str_from(v);
}

bool mail_looks_like_google_client_id(StrView id) {
    static const char kSuffix[] = ".apps.googleusercontent.com";
    const size_t sl = sizeof(kSuffix) - 1;
    if (id.len <= sl || memcmp(id.ptr + id.len - sl, kSuffix, sl) != 0) return false;
    const StrView head = sv_make(id.ptr, id.len - sl);
    const size_t dash = sv_find_char(head, '-', 0);
    if (dash == NPOS || dash == 0 || dash + 1 >= head.len) return false;
    for (size_t i = 0; i < head.len; i++) {
        const unsigned char c = (unsigned char)head.ptr[i];
        if (i < dash ? !isdigit(c) : !(isalnum(c) != 0)) {
            if (i != dash) return false;
        }
    }
    return true;
}

bool mail_is_plain_email(StrView email) {
    const size_t at = sv_find_char(email, '@', 0);
    if (at == NPOS || at == 0 || at + 1 >= email.len || sv_find_char(email, '@', at + 1) != NPOS) return false;
    for (size_t k = 0; k < email.len; k++) {
        const char c = email.ptr[k];
        const unsigned char u = (unsigned char)c;
        if (u <= 0x20 || u == 0x7F || c == '"' || c == '\'' || c == '\\' || c == '`' || c == '$' || c == ';' ||
            c == '<' || c == '>' || c == '(' || c == ')' || c == ',') {
            return false;
        }
    }
    return true;
}

// --- Display helpers ----------------------------------------------------

static bool is_wide(uint32_t cp) {
    return (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) || (cp >= 0xAC00 && cp <= 0xD7A3) ||
           (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
           (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1FAFF) || (cp >= 0x20000 && cp <= 0x3FFFD);
}

static bool is_zero_width(uint32_t cp) {
    return (cp >= 0x300 && cp <= 0x36F) || cp == 0x200B || cp == 0x200C || cp == 0x200D || cp == 0xFE0F || cp == 0xAD;
}

size_t mail_display_width(StrView s) {
    size_t w = 0, i = 0;
    while (i < s.len) {
        const uint32_t cp = next_code_point(s, &i);
        if (is_zero_width(cp)) continue;
        w += is_wide(cp) ? 2 : 1;
    }
    return w;
}

Str mail_fit_width(StrView s_in, size_t width) {
    // Control characters (tabs, stray CR/LF in a subject) become spaces.
    Str ss = str_from(s_in);
    for (size_t k = 0; k < ss.len; k++) {
        if ((unsigned char)ss.ptr[k] < 0x20) ss.ptr[k] = ' ';
    }
    const StrView s = sv_of(&ss);
    Str out = STR_INIT;
    size_t w = 0, i = 0;
    const size_t total = mail_display_width(s);
    const bool cut = total > width;
    const size_t budget = cut && width > 0 ? width - 1 : width;
    while (i < s.len) {
        const size_t before = i;
        const uint32_t cp = next_code_point(s, &i);
        const size_t cw = is_zero_width(cp) ? 0 : (is_wide(cp) ? 2 : 1);
        if (w + cw > budget) break;
        str_append_n(&out, s.ptr + before, i - before);
        w += cw;
    }
    if (cut && width > 0) {
        str_append_cstr(&out, "\xE2\x80\xA6");  // U+2026
        w++;
    }
    while (w < width) {
        str_push(&out, ' ');
        w++;
    }
    str_free(&ss);
    return out;
}

Str mail_human_size(uint64_t bytes) {
    if (bytes < 1024) return str_printf("%llu B", (unsigned long long)bytes);
    if (bytes < 1024 * 1024) return str_printf("%.0f KB", (double)bytes / 1024.0);
    return str_printf("%.1f MB", (double)bytes / (1024.0 * 1024.0));
}

Str mail_safe_filename(StrView name) {
    Str out = STR_INIT;
    for (size_t k = 0; k < name.len; k++) {
        const char c = name.ptr[k];
        const unsigned char u = (unsigned char)c;
        if (u < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' ||
            c == '|') {
            str_push(&out, '_');
        } else {
            str_push(&out, c);
        }
    }
    StrView t = trim_view(sv_of(&out));
    while (t.len && t.ptr[0] == '.') t = sv_tail(t, 1);
    Str r = t.len == 0 ? str_from_cstr("attachment") : str_from(t);
    str_free(&out);
    return r;
}
