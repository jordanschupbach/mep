#ifndef MEP_BASE_STR_H
#define MEP_BASE_STR_H

// Strings: what std::string_view and
// std::string were.
//
// StrView borrows: a pointer and a length, not NUL-terminated, never
// freed. Str owns: a heap buffer that is always NUL-terminated once it has
// one, so str_cstr() can be handed to any C API. A zeroed Str (STR_INIT,
// or str_init) is the empty string and owns nothing; str_free returns it
// to that state. Neither type knows about encodings beyond the UTF-8
// helpers at the end: lengths and positions are bytes, as they were.

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define MEP_PRINTF(fmt, args) __attribute__((format(printf, fmt, args)))
#else
#define MEP_PRINTF(fmt, args)
#endif

// The smallest of these are defined here rather than in str.c so that a loop
// over a buffer's lines does not make a call or two for each one.

/** @brief "Not found" for the sv_find family (as std::string::npos was). */
#define SV_NPOS SIZE_MAX

typedef struct StrView {
    const char *ptr;
    size_t len;
} StrView;

typedef struct Str {
    char *ptr;  // NULL while cap == 0; otherwise ptr[len] == '\0'
    size_t len;
    size_t cap;
} Str;

#define STR_INIT {NULL, 0, 0}
/** @brief A StrView of a string literal, length known at compile time. */
#define SV_LIT(lit) sv_make("" lit, sizeof(lit) - 1)

// --- StrView ---------------------------------------------------------------

static inline StrView sv_make(const char *ptr, size_t len) {
    StrView v;
    v.ptr = ptr;
    v.len = len;
    return v;
}
/** @brief A view of the NUL-terminated `s` (NULL is the empty view). */
StrView sv_from_cstr(const char *s);
/** @brief A view of `s`'s current contents; invalidated by any change to `s`. */
static inline StrView str_view(const Str *s) { return sv_make(s->ptr ? s->ptr : "", s->len); }

static inline bool sv_eq(StrView a, StrView b) { return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, a.len) == 0); }
bool sv_eq_cstr(StrView a, const char *b);
bool sv_eq_ignore_ascii_case(StrView a, StrView b);
/** @brief <0, 0, >0 by bytes (unsigned), the shorter first on a common prefix. */
int sv_cmp(StrView a, StrView b);
bool sv_starts_with(StrView s, StrView prefix);
bool sv_ends_with(StrView s, StrView suffix);

/** @brief Index of the first `needle` at or after `from`, or SV_NPOS. An empty needle matches at `from`. */
size_t sv_find(StrView s, StrView needle, size_t from);
size_t sv_find_char(StrView s, char c, size_t from);
/** @brief Index of the last `c`, or SV_NPOS. */
size_t sv_rfind_char(StrView s, char c);
/** @brief Index of the first byte at or after `from` that is one of `set`, or SV_NPOS. */
size_t sv_find_any(StrView s, const char *set, size_t from);

/** @brief Up to `len` bytes from `pos`, clamped to `s` (substr without the exception). */
static inline StrView sv_sub(StrView s, size_t pos, size_t len) {
    if (pos > s.len) pos = s.len;
    if (len > s.len - pos) len = s.len - pos;
    return sv_make(s.ptr + pos, len);
}
/** @brief Everything from `pos` on (empty past the end). */
static inline StrView sv_tail(StrView s, size_t pos) { return sv_sub(s, pos, SV_NPOS); }
StrView sv_trim(StrView s);
StrView sv_trim_left(StrView s);
StrView sv_trim_right(StrView s);

/**
 * @brief Splits off the next field of `*rest` at `sep`.
 * Stores the field in `*field`, advances `*rest` past the separator, and
 * returns true; returns false once the last field has been handed out
 * (`rest->ptr` is then NULL). Python's str.split: "a,,b" yields "a", "",
 * "b"; "a," yields "a", ""; "" yields one empty field.
 */
bool sv_split_next(StrView *rest, char sep, StrView *field);

/** @brief Parses all of `s` (optional sign, decimal digits) into `*out`; false on junk or overflow. */
bool sv_parse_i64(StrView s, int64_t *out);
/** @brief Parses all of `s` as strtod would; false on junk or an empty view. */
bool sv_parse_double(StrView s, double *out);

/** @brief 64-bit FNV-1a, for hash maps. Not for anything adversarial. */
uint64_t sv_hash(StrView s);

// --- Str -------------------------------------------------------------------

static inline void str_init(Str *s) {
    s->ptr = NULL;
    s->len = 0;
    s->cap = 0;
}
static inline void str_free(Str *s) {
    free(s->ptr);
    str_init(s);
}
/** @brief Empties `s`, keeping its buffer. */
void str_clear(Str *s);
/** @brief Ensures room for `cap` bytes plus the terminator. */
void str_reserve(Str *s, size_t cap);
/** @brief The contents as a C string; "" (static) for an empty Str with no buffer. */
static inline const char *str_cstr(const Str *s) { return s->ptr ? s->ptr : ""; }
/** @brief Hands the buffer to the caller (who frees it) and leaves `s` empty. Never NULL. */
char *str_take(Str *s);

Str str_from(StrView v);
Str str_from_cstr(const char *c);
/** @brief Replaces the contents of `s` with `v` (which may point into `s`). */
void str_set(Str *s, StrView v);

void str_append(Str *s, StrView v);
void str_append_cstr(Str *s, const char *c);
void str_append_n(Str *s, const char *p, size_t n);
static inline void str_push(Str *s, char c) {
    if (s->ptr && s->len < s->cap) {  // room already: the common case, kept cheap
        s->ptr[s->len++] = c;
        s->ptr[s->len] = '\0';
        return;
    }
    str_append_n(s, &c, 1);
}
void str_appendf(Str *s, const char *fmt, ...) MEP_PRINTF(2, 3);
void str_vappendf(Str *s, const char *fmt, va_list ap) MEP_PRINTF(2, 0);
/** @brief A fresh Str of the printf-formatted text. */
Str str_printf(const char *fmt, ...) MEP_PRINTF(1, 2);

/** @brief Inserts `v` at byte `pos` (clamped to the end). */
void str_insert(Str *s, size_t pos, StrView v);
/** @brief Removes up to `n` bytes from `pos` (clamped). */
void str_erase(Str *s, size_t pos, size_t n);
/** @brief Shortens `s` to `len` bytes; no-op if it is already no longer. */
void str_truncate(Str *s, size_t len);
/** @brief Every occurrence of `from` (non-empty) replaced by `to`; returns how many. */
size_t str_replace_all(Str *s, StrView from, StrView to);
void str_ascii_lower(Str *s);
void str_ascii_upper(Str *s);

// --- StrList ---------------------------------------------------------------

/** @brief A list of owned strings (std::vector<std::string>). Same layout as ARRAY(Str). */
typedef struct StrList {
    Str *items;
    size_t len;
    size_t cap;
} StrList;

#define STRLIST_INIT {NULL, 0, 0}
/** @brief Appends a copy of `v`. */
void strlist_push(StrList *l, StrView v);
void strlist_push_cstr(StrList *l, const char *c);
/** @brief Frees every string and the list itself. */
void strlist_free(StrList *l);
/** @brief Sorts bytewise (as std::sort of std::string did). */
void strlist_sort(StrList *l);
/** @brief The strings joined with `sep` between them. */
Str strlist_join(const StrList *l, StrView sep);
/** @brief Every field of `s` split at `sep` (sv_split_next's rules), appended to `out`. */
void strlist_split(StrList *out, StrView s, char sep);

// --- UTF-8 -----------------------------------------------------------------

/** @brief U+FFFD, what a malformed sequence decodes to. */
#define UTF8_REPLACEMENT 0xFFFDu

/**
 * @brief Decodes the code point at `p` (at most `len` bytes available).
 * Returns the bytes consumed (1..4; 0 only when len == 0). A malformed or
 * truncated sequence, an overlong form or a surrogate decodes as
 * UTF8_REPLACEMENT consuming one byte, so a loop over a string always
 * advances.
 */
size_t utf8_decode(const char *p, size_t len, uint32_t *cp);
/** @brief Writes `cp`'s UTF-8 form to `out`; returns 1..4. Invalid code points encode U+FFFD. */
size_t utf8_encode(uint32_t cp, char out[4]);
void str_push_codepoint(Str *s, uint32_t cp);
/** @brief True when all of `s` is well-formed UTF-8. */
bool utf8_valid(StrView s);
/** @brief The number of code points in `s` (malformed bytes count one each). */
size_t utf8_count(StrView s);

#endif  // MEP_BASE_STR_H
