#include "base/str.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"

// --- StrView ---------------------------------------------------------------

StrView sv_from_cstr(const char *s) { return s ? sv_make(s, strlen(s)) : sv_make("", 0); }

StrView str_view(const Str *s) { return sv_make(str_cstr(s), s->len); }

bool sv_eq(StrView a, StrView b) { return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, a.len) == 0); }

bool sv_eq_cstr(StrView a, const char *b) {
    // (No strlen: a mismatch, or b's end, settles it at the first byte.)
    for (size_t i = 0; i < a.len; i++)
        if (b[i] == '\0' || b[i] != a.ptr[i]) return false;
    return b[a.len] == '\0';
}

static char ascii_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }
static char ascii_upper(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c; }

bool sv_eq_ignore_ascii_case(StrView a, StrView b) {
    if (a.len != b.len) return false;
    for (size_t i = 0; i < a.len; i++)
        if (ascii_lower(a.ptr[i]) != ascii_lower(b.ptr[i])) return false;
    return true;
}

int sv_cmp(StrView a, StrView b) {
    size_t n = a.len < b.len ? a.len : b.len;
    int c = n ? memcmp(a.ptr, b.ptr, n) : 0;
    if (c) return c;
    return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

bool sv_starts_with(StrView s, StrView prefix) {
    return s.len >= prefix.len && (prefix.len == 0 || memcmp(s.ptr, prefix.ptr, prefix.len) == 0);
}

bool sv_ends_with(StrView s, StrView suffix) {
    return s.len >= suffix.len && (suffix.len == 0 || memcmp(s.ptr + s.len - suffix.len, suffix.ptr, suffix.len) == 0);
}

size_t sv_find(StrView s, StrView needle, size_t from) {
    if (from > s.len) return SV_NPOS;
    if (needle.len == 0) return from;
    if (needle.len > s.len - from) return SV_NPOS;
    const size_t last = s.len - needle.len;
    for (size_t i = from; i <= last; i++) {
        const char *hit = (const char *)memchr(s.ptr + i, needle.ptr[0], last - i + 1);
        if (!hit) return SV_NPOS;
        i = (size_t)(hit - s.ptr);
        if (memcmp(hit, needle.ptr, needle.len) == 0) return i;
    }
    return SV_NPOS;
}

size_t sv_find_char(StrView s, char c, size_t from) {
    if (from >= s.len) return SV_NPOS;
    const char *hit = (const char *)memchr(s.ptr + from, c, s.len - from);
    return hit ? (size_t)(hit - s.ptr) : SV_NPOS;
}

size_t sv_rfind_char(StrView s, char c) {
    for (size_t i = s.len; i > 0; i--)
        if (s.ptr[i - 1] == c) return i - 1;
    return SV_NPOS;
}

size_t sv_find_any(StrView s, const char *set, size_t from) {
    for (size_t i = from; i < s.len; i++)
        if (s.ptr[i] != '\0' && strchr(set, s.ptr[i])) return i;
    return SV_NPOS;
}

StrView sv_sub(StrView s, size_t pos, size_t len) {
    if (pos > s.len) pos = s.len;
    if (len > s.len - pos) len = s.len - pos;
    return sv_make(s.ptr + pos, len);
}

StrView sv_tail(StrView s, size_t pos) { return sv_sub(s, pos, SV_NPOS); }

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }

StrView sv_trim_left(StrView s) {
    size_t i = 0;
    while (i < s.len && is_space(s.ptr[i])) i++;
    return sv_make(s.ptr + i, s.len - i);
}

StrView sv_trim_right(StrView s) {
    size_t n = s.len;
    while (n > 0 && is_space(s.ptr[n - 1])) n--;
    return sv_make(s.ptr, n);
}

StrView sv_trim(StrView s) { return sv_trim_right(sv_trim_left(s)); }

bool sv_split_next(StrView *rest, char sep, StrView *field) {
    if (rest->ptr == NULL) return false;  // the last field was handed out
    size_t at = sv_find_char(*rest, sep, 0);
    if (at == SV_NPOS) {
        *field = *rest;
        rest->ptr = NULL;
        rest->len = 0;
        return true;
    }
    *field = sv_make(rest->ptr, at);
    rest->ptr += at + 1;
    rest->len -= at + 1;
    return true;
}

bool sv_parse_i64(StrView s, int64_t *out) {
    size_t i = 0;
    bool neg = false;
    if (i < s.len && (s.ptr[i] == '+' || s.ptr[i] == '-')) neg = s.ptr[i++] == '-';
    if (i == s.len) return false;
    uint64_t v = 0;
    const uint64_t limit = neg ? (uint64_t)INT64_MAX + 1u : (uint64_t)INT64_MAX;
    for (; i < s.len; i++) {
        char c = s.ptr[i];
        if (c < '0' || c > '9') return false;
        uint64_t d = (uint64_t)(c - '0');
        if (v > (limit - d) / 10u) return false;
        v = v * 10u + d;
    }
    *out = neg ? (v == (uint64_t)INT64_MAX + 1u ? INT64_MIN : -(int64_t)v) : (int64_t)v;
    return true;
}

bool sv_parse_double(StrView s, double *out) {
    if (s.len == 0 || is_space(s.ptr[0])) return false;
    char buf[128];
    char *tmp = s.len < sizeof buf ? buf : xstrndup(s.ptr, s.len);
    if (tmp == buf) {
        memcpy(buf, s.ptr, s.len);
        buf[s.len] = '\0';
    }
    char *end = NULL;
    errno = 0;
    double v = strtod(tmp, &end);
    bool ok = end == tmp + s.len;
    if (tmp != buf) free(tmp);
    if (ok) *out = v;
    return ok;
}

uint64_t sv_hash(StrView s) {
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < s.len; i++) {
        h ^= (unsigned char)s.ptr[i];
        h *= 1099511628211ull;
    }
    return h;
}

// --- Str -------------------------------------------------------------------

void str_init(Str *s) {
    s->ptr = NULL;
    s->len = 0;
    s->cap = 0;
}

void str_free(Str *s) {
    free(s->ptr);
    str_init(s);
}

void str_clear(Str *s) {
    s->len = 0;
    if (s->ptr) s->ptr[0] = '\0';
}

void str_reserve(Str *s, size_t cap) {
    if (cap <= s->cap && s->ptr) return;
    size_t grown = s->cap ? s->cap * 2 : 16;
    if (grown < cap) grown = cap;
    s->ptr = (char *)xrealloc(s->ptr, grown + 1);
    s->cap = grown;
    s->ptr[s->len] = '\0';
}

const char *str_cstr(const Str *s) { return s->ptr ? s->ptr : ""; }

char *str_take(Str *s) {
    char *p = s->ptr ? s->ptr : xstrdup("");
    str_init(s);
    return p;
}

Str str_from(StrView v) {
    Str s = STR_INIT;
    str_append(&s, v);
    return s;
}

Str str_from_cstr(const char *c) { return str_from(sv_from_cstr(c)); }

void str_append_n(Str *s, const char *p, size_t n) {
    if (n == 0) return;
    // `p` may point into s's own buffer, which str_reserve can move.
    size_t offset = SV_NPOS;
    if (s->ptr && p >= s->ptr && p < s->ptr + s->cap + 1) offset = (size_t)(p - s->ptr);
    str_reserve(s, s->len + n);
    if (offset != SV_NPOS) p = s->ptr + offset;
    memmove(s->ptr + s->len, p, n);
    s->len += n;
    s->ptr[s->len] = '\0';
}

void str_set(Str *s, StrView v) {
    if (s->ptr && v.ptr >= s->ptr && v.ptr < s->ptr + s->cap + 1) {
        // A view into s itself: slide it down in place.
        memmove(s->ptr, v.ptr, v.len);
        s->len = v.len;
        s->ptr[s->len] = '\0';
        return;
    }
    str_clear(s);
    str_append(s, v);
}

void str_push(Str *s, char c) {
    if (s->ptr && s->len < s->cap) {  // room already: the common case, kept cheap
        s->ptr[s->len++] = c;
        s->ptr[s->len] = '\0';
        return;
    }
    str_append_n(s, &c, 1);
}
void str_append(Str *s, StrView v) { str_append_n(s, v.ptr, v.len); }
void str_append_cstr(Str *s, const char *c) { str_append(s, sv_from_cstr(c)); }

void str_vappendf(Str *s, const char *fmt, va_list ap) {
    va_list copy;
    va_copy(copy, ap);
    char small[256];
    int n = vsnprintf(small, sizeof small, fmt, copy);
    va_end(copy);
    if (n < 0) return;
    if ((size_t)n < sizeof small) {
        str_append_n(s, small, (size_t)n);
        return;
    }
    str_reserve(s, s->len + (size_t)n);
    vsnprintf(s->ptr + s->len, (size_t)n + 1, fmt, ap);
    s->len += (size_t)n;
}

void str_appendf(Str *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    str_vappendf(s, fmt, ap);
    va_end(ap);
}

Str str_printf(const char *fmt, ...) {
    Str s = STR_INIT;
    va_list ap;
    va_start(ap, fmt);
    str_vappendf(&s, fmt, ap);
    va_end(ap);
    return s;
}

void str_insert(Str *s, size_t pos, StrView v) {
    if (pos > s->len) pos = s->len;
    if (v.len == 0) return;
    // Copy first: `v` may be a view of `s`.
    char *copy = xstrndup(v.ptr, v.len);
    str_reserve(s, s->len + v.len);
    memmove(s->ptr + pos + v.len, s->ptr + pos, s->len - pos + 1);
    memcpy(s->ptr + pos, copy, v.len);
    s->len += v.len;
    free(copy);
}

void str_erase(Str *s, size_t pos, size_t n) {
    if (pos >= s->len) return;
    if (n > s->len - pos) n = s->len - pos;
    memmove(s->ptr + pos, s->ptr + pos + n, s->len - pos - n + 1);
    s->len -= n;
}

void str_truncate(Str *s, size_t len) {
    if (len >= s->len) return;
    s->len = len;
    s->ptr[len] = '\0';
}

size_t str_replace_all(Str *s, StrView from, StrView to) {
    if (from.len == 0 || s->len == 0) return 0;
    Str out = STR_INIT;
    StrView in = str_view(s);
    size_t count = 0, at = 0;
    for (;;) {
        size_t hit = sv_find(in, from, at);
        if (hit == SV_NPOS) break;
        str_append_n(&out, in.ptr + at, hit - at);
        str_append(&out, to);
        at = hit + from.len;
        count++;
    }
    if (count == 0) return 0;
    str_append_n(&out, in.ptr + at, in.len - at);
    str_free(s);
    *s = out;
    return count;
}

void str_ascii_lower(Str *s) {
    for (size_t i = 0; i < s->len; i++) s->ptr[i] = ascii_lower(s->ptr[i]);
}

void str_ascii_upper(Str *s) {
    for (size_t i = 0; i < s->len; i++) s->ptr[i] = ascii_upper(s->ptr[i]);
}

// --- StrList ---------------------------------------------------------------

void strlist_push(StrList *l, StrView v) {
    l->items = (Str *)array_grow_(l->items, &l->cap, l->len + 1, sizeof *l->items);
    l->items[l->len++] = str_from(v);
}

void strlist_push_cstr(StrList *l, const char *c) { strlist_push(l, sv_from_cstr(c)); }

void strlist_free(StrList *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i]);
    free(l->items);
    l->items = NULL;
    l->len = l->cap = 0;
}

static int cmp_strs(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view((const Str *)a), str_view((const Str *)b));
}

void strlist_sort(StrList *l) { sort_stable(l->items, l->len, sizeof *l->items, cmp_strs, NULL); }

Str strlist_join(const StrList *l, StrView sep) {
    Str out = STR_INIT;
    for (size_t i = 0; i < l->len; i++) {
        if (i) str_append(&out, sep);
        str_append(&out, str_view(&l->items[i]));
    }
    return out;
}

void strlist_split(StrList *out, StrView s, char sep) {
    StrView field;
    while (sv_split_next(&s, sep, &field)) strlist_push(out, field);
}

// --- UTF-8 -----------------------------------------------------------------

size_t utf8_decode(const char *p, size_t len, uint32_t *cp) {
    if (len == 0) return 0;
    const unsigned char *u = (const unsigned char *)p;
    unsigned char b = u[0];
    if (b < 0x80) {
        *cp = b;
        return 1;
    }
    size_t need;
    uint32_t v, min;
    if ((b & 0xE0) == 0xC0) {
        need = 2;
        v = b & 0x1Fu;
        min = 0x80;
    } else if ((b & 0xF0) == 0xE0) {
        need = 3;
        v = b & 0x0Fu;
        min = 0x800;
    } else if ((b & 0xF8) == 0xF0) {
        need = 4;
        v = b & 0x07u;
        min = 0x10000;
    } else {
        *cp = UTF8_REPLACEMENT;
        return 1;
    }
    if (len < need) {
        *cp = UTF8_REPLACEMENT;
        return 1;
    }
    for (size_t i = 1; i < need; i++) {
        if ((u[i] & 0xC0) != 0x80) {
            *cp = UTF8_REPLACEMENT;
            return 1;
        }
        v = (v << 6) | (u[i] & 0x3Fu);
    }
    if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) {
        *cp = UTF8_REPLACEMENT;
        return 1;
    }
    *cp = v;
    return need;
}

size_t utf8_encode(uint32_t cp, char out[4]) {
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = UTF8_REPLACEMENT;
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

void str_push_codepoint(Str *s, uint32_t cp) {
    char buf[4];
    str_append_n(s, buf, utf8_encode(cp, buf));
}

bool utf8_valid(StrView s) {
    size_t i = 0;
    while (i < s.len) {
        uint32_t cp;
        size_t n = utf8_decode(s.ptr + i, s.len - i, &cp);
        // A genuine U+FFFD is three bytes; a one-byte "U+FFFD" is an error.
        if (cp == UTF8_REPLACEMENT && n == 1) return false;
        i += n;
    }
    return true;
}

size_t utf8_count(StrView s) {
    size_t i = 0, count = 0;
    while (i < s.len) {
        uint32_t cp;
        i += utf8_decode(s.ptr + i, s.len - i, &cp);
        count++;
    }
    return count;
}
