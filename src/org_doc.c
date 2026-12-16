#include "org_doc.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/map.h"
#include "base/sort.h"

// --- Small string helpers (what std::string gave the C++ for free) -------

/** @brief A view of a Str (empty when it owns nothing). */
static StrView V(const Str *s) { return str_view(s); }

/** @brief `set` contains `c` (never true for NUL, unlike strchr). */
static bool cset_has(const char *set, char c) { return c != '\0' && strchr(set, c) != NULL; }

/** @brief `s` starts with the literal `lit` at `pos` (std::string::compare(pos, n, lit) == 0). */
static bool at_lit(StrView s, size_t pos, const char *lit) {
    const size_t n = strlen(lit);
    return pos <= s.len && s.len - pos >= n && memcmp(s.ptr + pos, lit, n) == 0;
}

/** @brief Equality with a NUL-terminated literal. */
static bool eq_lit(StrView s, const char *lit) { return sv_eq(s, sv_from_cstr(lit)); }

/**
 * @brief Compares two strings for equality ignoring ASCII case.
 * @param a the first string
 * @param b the second string
 * @return true if `a` and `b` are the same length and equal case-insensitively
 */
static bool EqualsIgnoreCase(StrView a, StrView b) {
    if (a.len != b.len) return false;
    for (size_t i = 0; i < a.len; i++) {
        if (tolower((unsigned char)a.ptr[i]) != tolower((unsigned char)b.ptr[i])) return false;
    }
    return true;
}

/**
 * @brief Strips leading ASCII space characters from a string.
 * @param s the string to strip
 * @return `s` with any leading ' ' characters removed
 */
static StrView LStrip(StrView s) {
    size_t i = 0;
    while (i < s.len && s.ptr[i] == ' ') i++;
    return sv_tail(s, i);
}

/**
 * @brief Drops leading and trailing ASCII whitespace.
 * @param s the string to trim
 * @return `s` without its surrounding whitespace
 */
static StrView Trim(StrView s) {
    size_t a = 0;
    while (a < s.len && isspace((unsigned char)s.ptr[a])) a++;
    size_t b = s.len;
    while (b > a && isspace((unsigned char)s.ptr[b - 1])) b--;
    return sv_sub(s, a, b - a);
}

/**
 * @brief Drops trailing ASCII whitespace from a string.
 * @param s the string to trim
 * @return `s` without its trailing whitespace
 */
static StrView RTrim(StrView s) {
    while (s.len > 0 && isspace((unsigned char)s.ptr[s.len - 1])) s.len--;
    return s;
}

/**
 * @brief Lowercases a string's ASCII letters (tolower, as the C++ did).
 * @param s the string to fold
 * @param out set to `s` with A-Z mapped to a-z
 */
static void LowerAsciiInto(StrView s, Str *out) {
    str_set(out, s);
    for (size_t i = 0; i < out->len; i++) out->ptr[i] = (char)tolower((unsigned char)out->ptr[i]);
}

/** @brief A lowercased copy, owned by the caller. */
static Str LowerAscii(StrView s) {
    Str out = STR_INIT;
    LowerAsciiInto(s, &out);
    return out;
}

/** @brief LowerAscii(s) == lit, without keeping the copy. */
static bool lower_eq(StrView s, const char *lit) {
    const size_t n = strlen(lit);
    if (s.len != n) return false;
    for (size_t i = 0; i < n; i++) {
        if ((char)tolower((unsigned char)s.ptr[i]) != lit[i]) return false;
    }
    return true;
}

/** @brief LowerAscii(s) starts with the (lowercase) literal. */
static bool lower_starts(StrView s, const char *lit) {
    const size_t n = strlen(lit);
    if (s.len < n) return false;
    return lower_eq(sv_make(s.ptr, n), lit);
}

/** @brief Appends every line of `lines[from, to)` to `out`. */
static void lines_push_range(StrList *out, const StrView *lines, size_t from, size_t to) {
    for (size_t i = from; i < to; i++) strlist_push(out, lines[i]);
}

/** @brief Index of the first char not in " \t" from 0, or SV_NPOS. */
static size_t find_first_not_blank(StrView s) {
    for (size_t i = 0; i < s.len; i++) {
        if (s.ptr[i] != ' ' && s.ptr[i] != '\t') return i;
    }
    return SV_NPOS;
}

/** @brief The views of a StrList's strings (valid while it is unchanged); free() the result. */
static StrView *list_views(const StrList *l) {
    StrView *v = (StrView *)malloc((l->len ? l->len : 1) * sizeof *v);
    for (size_t i = 0; i < l->len; i++) v[i] = V(&l->items[i]);
    return v;
}

// --- Calendar ---------------------------------------------------------------

// 0 = Sunday .. 6 = Saturday, via Sakamoto's algorithm.
/**
 * @brief Computes the day of week for a Gregorian calendar date via Sakamoto's algorithm.
 * @param y the calendar year
 * @param m the calendar month (1-12)
 * @param d the calendar day of month
 * @return the day of week, 0 = Sunday .. 6 = Saturday
 */
static int DayOfWeek(int y, int m, int d) {
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) y -= 1;
    return (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
}
static const char *const kWeekdayAbbrev[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

// Howard Hinnant's days_from_civil/civil_from_days (public-domain,
// proleptic Gregorian, day 0 = 1970-01-01) -- used only to add/subtract a
// whole number of days from a date without touching wall-clock time
// zones or libc's mktime range limits.
/**
 * @brief Converts a proleptic-Gregorian civil date to a day count from the epoch (day 0 = 1970-01-01).
 * @param y the calendar year
 * @param m the calendar month (1-12)
 * @param d the calendar day of month
 * @return the day count from the epoch
 */
static long long DaysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const int doy_numerator = 153 * ((int)m + (m > 2 ? -3 : 9)) + 2;
    const unsigned doy = (unsigned)doy_numerator / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}
/**
 * @brief Converts a day count from the epoch (day 0 = 1970-01-01) back to a proleptic-Gregorian civil date.
 * @param z the day count from the epoch
 * @param y set to the resulting calendar year
 * @param m set to the resulting calendar month (1-12)
 * @param d set to the resulting calendar day of month
 */
static void CivilFromDays(long long z, int *y, unsigned *m, unsigned *d) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long yy = (long long)yoe + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = (unsigned)((int)mp + (mp < 10 ? 3 : 9 - 12));  // mp<10 -> m=mp+3, else m=mp-9
    *y = (int)(yy + (*m <= 2));
}

// --- Struct lifetimes -------------------------------------------------------

void org_timestamp_init(OrgDocTimestamp *ts) {
    memset(ts, 0, sizeof *ts);
}

void org_timestamp_free(OrgDocTimestamp *ts) { str_free(&ts->raw); }

void org_timestamp_copy(OrgDocTimestamp *dst, const OrgDocTimestamp *src) {
    Str raw = str_from(V(&src->raw));
    str_free(&dst->raw);
    *dst = *src;
    dst->raw = raw;
}

void org_headline_init(OrgDocHeadline *h) {
    memset(h, 0, sizeof *h);
    h->line_start = -1;
    h->line_end = -1;
    h->planning_line = -1;
    h->parent_index = -1;
}

void org_headline_free(OrgDocHeadline *h) {
    str_free(&h->todo_keyword);
    str_free(&h->title);
    strlist_free(&h->tags);
    org_timestamp_free(&h->scheduled);
    org_timestamp_free(&h->deadline);
    str_free(&h->effort.value);
    str_free(&h->id);
    strlist_free(&h->blockers);
    str_free(&h->assignee);
}

void org_headline_copy(OrgDocHeadline *dst, const OrgDocHeadline *src) {
    *dst = *src;
    dst->todo_keyword = str_from(V(&src->todo_keyword));
    dst->title = str_from(V(&src->title));
    memset(&dst->tags, 0, sizeof dst->tags);
    for (size_t i = 0; i < src->tags.len; i++) strlist_push(&dst->tags, V(&src->tags.items[i]));
    org_timestamp_init(&dst->scheduled);
    org_timestamp_copy(&dst->scheduled, &src->scheduled);
    org_timestamp_init(&dst->deadline);
    org_timestamp_copy(&dst->deadline, &src->deadline);
    dst->effort.value = str_from(V(&src->effort.value));
    dst->id = str_from(V(&src->id));
    memset(&dst->blockers, 0, sizeof dst->blockers);
    for (size_t i = 0; i < src->blockers.len; i++) strlist_push(&dst->blockers, V(&src->blockers.items[i]));
    dst->assignee = str_from(V(&src->assignee));
}

void org_outline_init(OrgDocOutline *o) { memset(o, 0, sizeof *o); }

void org_outline_copy(OrgDocOutline *dst, const OrgDocOutline *src) {
    org_outline_init(dst);
    for (size_t i = 0; i < src->todo_keywords.len; i++) strlist_push(&dst->todo_keywords, V(&src->todo_keywords.items[i]));
    for (size_t i = 0; i < src->done_keywords.len; i++) strlist_push(&dst->done_keywords, V(&src->done_keywords.items[i]));
    array_reserve(&dst->headlines, src->headlines.len);
    for (size_t i = 0; i < src->headlines.len; i++) org_headline_copy(&dst->headlines.items[dst->headlines.len++], &src->headlines.items[i]);
}

void org_outline_free(OrgDocOutline *o) {
    strlist_free(&o->todo_keywords);
    strlist_free(&o->done_keywords);
    for (size_t i = 0; i < o->headlines.len; i++) org_headline_free(&o->headlines.items[i]);
    array_free(&o->headlines);
}

// --- Outline parsing --------------------------------------------------------

// "#+TODO: TODO(t) IN-PROGRESS(i) | DONE(d)" -- case-insensitive keyword,
// '(' fast-select suffixes stripped, keywords before '|' -> todo_out,
// after -> done_out. Without a '|' at all, the last token is treated as
// the done keyword (matching real org's own default when no separator is
// given), unless there's only one token.
/**
 * @brief Parses a "#+TODO: ..." line into separate TODO-side and DONE-side keyword lists.
 * @param line the candidate line to parse
 * @param todo_out appended with the TODO-side keyword tokens (fast-select "(x)" suffixes stripped); may be NULL
 * @param done_out appended with the DONE-side keyword tokens (fast-select "(x)" suffixes stripped); may be NULL
 * @return true if `line` was a valid "#+TODO:" line and at least one keyword was parsed
 */
static bool ParseTodoLine(StrView line, StrList *todo_out, StrList *done_out) {
    StrView trimmed = LStrip(line);
    static const char prefix[] = "#+TODO:";
    const size_t plen = sizeof prefix - 1;
    if (trimmed.len < plen) return false;
    if (!EqualsIgnoreCase(sv_make(trimmed.ptr, plen), sv_make(prefix, plen))) return false;
    StrView rest = sv_tail(trimmed, plen);

    typedef struct {
        StrView tok;
        bool after_pipe;
    } Tok;
    ARRAY(Tok) tokens = ARRAY_INIT;
    bool pipe_seen = false;
    size_t i = 0;
    while (i < rest.len) {
        while (i < rest.len && rest.ptr[i] == ' ') i++;
        size_t start = i;
        while (i < rest.len && rest.ptr[i] != ' ') i++;
        if (start == i) break;
        StrView tok = sv_sub(rest, start, i - start);
        if (eq_lit(tok, "|")) {
            pipe_seen = true;
            continue;
        }
        size_t paren = sv_find_char(tok, '(', 0);
        if (paren != SV_NPOS) tok.len = paren;
        if (tok.len == 0) continue;
        Tok t = {tok, pipe_seen};
        array_push(&tokens, t);
    }
    if (tokens.len == 0) {
        array_free(&tokens);
        return false;
    }

    // after_pipe is true only for tokens *seen after* a pipe; whether a
    // pipe appeared at all is whether any of them is set.
    bool has_pipe = false;
    for (size_t k = 0; k < tokens.len; k++) {
        if (tokens.items[k].after_pipe) has_pipe = true;
    }
    if (todo_out && done_out) {
        if (has_pipe) {
            for (size_t k = 0; k < tokens.len; k++) {
                strlist_push(tokens.items[k].after_pipe ? done_out : todo_out, tokens.items[k].tok);
            }
        } else if (tokens.len == 1) {
            strlist_push(todo_out, tokens.items[0].tok);
        } else {
            for (size_t k = 0; k + 1 < tokens.len; k++) strlist_push(todo_out, tokens.items[k].tok);
            strlist_push(done_out, tokens.items[tokens.len - 1].tok);
        }
    }
    array_free(&tokens);
    return true;
}

static bool tag_char_ok(char c) {
    return c == ':' || isalnum((unsigned char)c) || c == '_' || c == '@' || c == '%';
}

// Splits a trailing " :tag1:tag2:" block off `rest` (already right-
// trimmed), if one validly appears (a run of ':'-separated non-empty
// alnum/_/@/% tokens immediately preceded by whitespace or start-of-
// string). Otherwise `title` is the whole of `rest` and `tags` is empty.
/**
 * @brief Splits a trailing " :tag1:tag2:" block off a headline's remaining text, if one validly appears.
 * @param rest the right-trimmed text remaining after stars/keyword/priority have been stripped
 * @param title set to the title text with any trailing tags block removed
 * @param tags set to the parsed tag tokens, or cleared if no valid tags block was found
 */
static void ExtractTrailingTags(StrView rest, Str *title, StrList *tags) {
    strlist_free(tags);
    if (rest.len == 0 || rest.ptr[rest.len - 1] != ':') {
        str_set(title, rest);
        return;
    }
    size_t i = rest.len;
    while (i > 0) {
        if (!tag_char_ok(rest.ptr[i - 1])) break;
        i--;
    }
    if (i > 0 && rest.ptr[i - 1] != ' ') {
        str_set(title, rest);
        return;
    }
    StrView block = sv_tail(rest, i);
    if (block.len < 2 || block.ptr[0] != ':') {
        str_set(title, rest);
        return;
    }
    // block is ":" ... ":" -- split on ':'; parts.front() and parts.back()
    // are the empty strings around the outer colons, and every interior
    // part must be non-empty.
    size_t nparts = 1;
    for (size_t k = 0; k < block.len; k++) {
        if (block.ptr[k] == ':') nparts++;
    }
    if (nparts < 3) {
        str_set(title, rest);
        return;
    }
    // Interior parts: between consecutive colons. Any "::" makes one empty.
    for (size_t k = 1; k < block.len; k++) {
        if (block.ptr[k] == ':' && block.ptr[k - 1] == ':') {
            str_set(title, rest);
            return;
        }
    }
    size_t start = 1;
    for (size_t k = 1; k < block.len; k++) {
        if (block.ptr[k] == ':') {
            strlist_push(tags, sv_sub(block, start, k - start));
            start = k + 1;
        }
    }
    size_t title_end = i;
    while (title_end > 0 && rest.ptr[title_end - 1] == ' ') title_end--;
    str_set(title, sv_sub(rest, 0, title_end));
}

// Locates the keyword token (if any) right after a headline's stars, using
// the same tokenizing rule ParseHeadlineLine and org_rewrite_headline_keyword
// both rely on. Returns the [start,end) byte range of that token within
// `line` when it matches a known keyword, or a zero-length range at the
// position a keyword would start otherwise.
typedef struct KeywordSpan {
    size_t start, end;
    bool matched;
    bool is_done;
} KeywordSpan;
/**
 * @brief Locates the keyword token (if any) right after a headline's stars.
 * @param line the full headline line
 * @param after_stars byte offset into `line` just past the stars and following space(s)
 * @param todo_kw the file's TODO-side keyword sequence to match against
 * @param done_kw the file's DONE-side keyword sequence to match against
 * @return the [start,end) byte range of the token, with `matched`/`is_done` set; on no match, a zero-length range at the token's start position
 */
static KeywordSpan FindKeywordSpan(StrView line, size_t after_stars, const StrList *todo_kw, const StrList *done_kw) {
    size_t i = after_stars;
    size_t tok_start = i;
    while (i < line.len && line.ptr[i] != ' ') i++;
    StrView tok = sv_sub(line, tok_start, i - tok_start);
    KeywordSpan ks;
    for (size_t k = 0; k < todo_kw->len; k++) {
        if (sv_eq(V(&todo_kw->items[k]), tok)) {
            ks.start = tok_start, ks.end = i, ks.matched = true, ks.is_done = false;
            return ks;
        }
    }
    for (size_t k = 0; k < done_kw->len; k++) {
        if (sv_eq(V(&done_kw->items[k]), tok)) {
            ks.start = tok_start, ks.end = i, ks.matched = true, ks.is_done = true;
            return ks;
        }
    }
    ks.start = tok_start, ks.end = tok_start, ks.matched = false, ks.is_done = false;
    return ks;
}

/**
 * @brief Parses a single "*** KEYWORD [#A] Title :tags:" headline line into its component fields.
 * @param line the candidate line to parse
 * @param todo_kw the file's TODO-side keyword sequence, used to recognize a keyword token
 * @param done_kw the file's DONE-side keyword sequence, used to recognize a keyword token
 * @param out set with the parsed level/keyword/priority/title/tags (planning/properties are not filled in here)
 * @return true if `line` is a valid headline line (starts with '*'s followed by a space)
 */
static bool ParseHeadlineLine(StrView line, const StrList *todo_kw, const StrList *done_kw, OrgDocHeadline *out) {
    size_t i = 0, n = line.len;
    while (i < n && line.ptr[i] == '*') i++;
    if (i == 0 || i >= n || line.ptr[i] != ' ') return false;
    out->level = (int)i;
    i++;
    while (i < n && line.ptr[i] == ' ') i++;

    KeywordSpan kw = FindKeywordSpan(line, i, todo_kw, done_kw);
    str_clear(&out->todo_keyword);
    out->is_done_keyword = false;
    if (kw.matched) {
        str_set(&out->todo_keyword, sv_sub(line, kw.start, kw.end - kw.start));
        out->is_done_keyword = kw.is_done;
        i = kw.end;
        while (i < n && line.ptr[i] == ' ') i++;
    }

    out->priority = 0;
    if (i + 3 < n && line.ptr[i] == '[' && line.ptr[i + 1] == '#' && isupper((unsigned char)line.ptr[i + 2]) &&
        line.ptr[i + 3] == ']') {
        out->priority = line.ptr[i + 2];
        i += 4;
        while (i < n && line.ptr[i] == ' ') i++;
    }

    StrView rest = sv_tail(line, i);
    while (rest.len > 0 && rest.ptr[rest.len - 1] == ' ') rest.len--;
    ExtractTrailingTags(rest, &out->title, &out->tags);
    return true;
}

// Extracts a single "<...>" token starting at or after `from`, if the
// keyword ("SCHEDULED"/"DEADLINE") appears there followed by ':' and a
// '<'-opened timestamp. Returns an empty view if absent.
/**
 * @brief Extracts a single "<...>" timestamp token that immediately follows a keyword (e.g. "SCHEDULED:").
 * @param line the planning line to scan
 * @param keyword the keyword to look for ("SCHEDULED" or "DEADLINE")
 * @return the "<...>" token text, or empty if the keyword/colon/timestamp isn't found there
 */
static StrView ExtractTimestampAfterKeyword(StrView line, const char *keyword) {
    StrView none = sv_make("", 0);
    size_t kw_pos = sv_find(line, sv_from_cstr(keyword), 0);
    if (kw_pos == SV_NPOS) return none;
    size_t i = kw_pos + strlen(keyword);
    while (i < line.len && line.ptr[i] == ' ') i++;
    if (i >= line.len || line.ptr[i] != ':') return none;
    i++;
    while (i < line.len && line.ptr[i] == ' ') i++;
    if (i >= line.len || line.ptr[i] != '<') return none;
    size_t close = sv_find_char(line, '>', i);
    if (close == SV_NPOS) return none;
    return sv_sub(line, i, close - i + 1);
}

/**
 * @brief Parses a SCHEDULED/DEADLINE planning line, extracting either or both raw timestamp tokens.
 * @param line the candidate line to parse
 * @param sched_raw set to the raw "<...>" SCHEDULED timestamp token, or empty if absent
 * @param deadline_raw set to the raw "<...>" DEADLINE timestamp token, or empty if absent
 * @return true if `line` starts with "SCHEDULED"/"DEADLINE" and at least one timestamp was extracted
 */
static bool ParsePlanningLine(StrView line, StrView *sched_raw, StrView *deadline_raw) {
    StrView trimmed = LStrip(line);
    if (!at_lit(trimmed, 0, "SCHEDULED") && !at_lit(trimmed, 0, "DEADLINE")) return false;
    *sched_raw = ExtractTimestampAfterKeyword(line, "SCHEDULED");
    *deadline_raw = ExtractTimestampAfterKeyword(line, "DEADLINE");
    return sched_raw->len != 0 || deadline_raw->len != 0;
}

/**
 * @brief Checks whether a line is exactly a ":NAME:" drawer marker (case-insensitive, ignoring leading spaces).
 * @param line the candidate line to check
 * @param name the drawer marker to match, colons included (e.g. ":PROPERTIES:")
 * @return true if `line`, left-stripped, equals `name` case-insensitively
 */
static bool IsDrawerLine(StrView line, const char *name) { return EqualsIgnoreCase(LStrip(line), sv_from_cstr(name)); }

/**
 * @brief Parses a ":KEY: value" property-drawer line into its key and value.
 * @param line the candidate line to parse
 * @param key set to the property key (text between the two leading colons)
 * @param val set to the trimmed value text following the second colon
 * @return true if `line`, left-stripped, starts with ':' and contains a closing ':' for the key
 */
static bool ParsePropertyLine(StrView line, StrView *key, StrView *val) {
    StrView t = LStrip(line);
    if (t.len == 0 || t.ptr[0] != ':') return false;
    size_t colon2 = sv_find_char(t, ':', 1);
    if (colon2 == SV_NPOS) return false;
    *key = sv_sub(t, 1, colon2 - 1);
    size_t v = colon2 + 1;
    while (v < t.len && t.ptr[v] == ' ') v++;
    size_t vend = SV_NPOS;
    for (size_t k = t.len; k > 0; k--) {
        if (t.ptr[k - 1] != ' ') {
            vend = k - 1;
            break;
        }
    }
    *val = (vend == SV_NPOS || vend < v) ? sv_make("", 0) : sv_sub(t, v, vend - v + 1);
    return true;
}

/**
 * @brief Splits a :BLOCKER: property value into individual predecessor IDs.
 * @param value the raw property value, IDs separated by whitespace and/or commas
 * @param ids appended with the non-empty ID tokens
 */
static void ParseDependencyIds(StrView value, StrList *ids) {
    size_t pos = 0;
    while (pos < value.len) {
        while (pos < value.len && (isspace((unsigned char)value.ptr[pos]) || value.ptr[pos] == ',')) pos++;
        size_t end = pos;
        while (end < value.len && !isspace((unsigned char)value.ptr[end]) && value.ptr[end] != ',') end++;
        if (end > pos) strlist_push(ids, sv_sub(value, pos, end - pos));
        pos = end;
    }
}

/**
 * @brief Parses a full "<YYYY-MM-DD Day[ HH:MM...]>" org timestamp token into its date/time fields.
 * @param raw the raw "<...>" timestamp token text
 * @param ts set to the parsed timestamp (year/month/day/has_time/hour/min, with `raw` preserved verbatim);
 * `present` is false if `raw` doesn't start with a valid date
 */
static void ParseTimestamp(StrView raw, OrgDocTimestamp *ts) {
    org_timestamp_free(ts);
    org_timestamp_init(ts);
    ts->raw = str_from(raw);
    if (raw.len < 11 || raw.ptr[0] != '<') return;
    const char *c = str_cstr(&ts->raw);
    int y, mo, d;
    if (sscanf(c + 1, "%d-%d-%d", &y, &mo, &d) != 3) return;
    ts->year = y;
    ts->month = mo;
    ts->day = d;
    ts->present = true;

    size_t space_after_date = sv_find_char(raw, ' ', 1);
    if (space_after_date == SV_NPOS) return;
    size_t wd_end = sv_find_char(raw, ' ', space_after_date + 1);
    if (wd_end == SV_NPOS) return;
    size_t maybe_time = wd_end + 1;
    if (maybe_time < raw.len && isdigit((unsigned char)raw.ptr[maybe_time])) {
        int hh, mm;
        if (sscanf(c + maybe_time, "%d:%d", &hh, &mm) == 2) {
            ts->has_time = true;
            ts->hour = hh;
            ts->min = mm;
        }
    }
}

// Replaces just the "YYYY-MM-DD Day" portion of a full "<...>" token with
// the one computed from `new_date`, leaving anything after the weekday
// (time-of-day, repeater, warning period) byte-for-byte untouched.
/**
 * @brief Replaces the "YYYY-MM-DD Day" portion of a "<...>" timestamp token, preserving everything after it verbatim.
 * @param raw the original "<...>" timestamp token text
 * @param new_date the date (year/month/day) to substitute in; its weekday is recomputed
 * @param out appended with the rewritten token, or `raw` unchanged if it isn't a well-formed "<...>" token
 */
static void RewriteTimestampDate(StrView raw, const OrgDocTimestamp *new_date, Str *out) {
    if (raw.len < 11 || raw.ptr[0] != '<') {
        str_append(out, raw);
        return;
    }
    size_t space_after_date = sv_find_char(raw, ' ', 1);
    if (space_after_date == SV_NPOS) {
        str_append(out, raw);
        return;
    }
    size_t wd_end = sv_find_char(raw, ' ', space_after_date + 1);
    if (wd_end == SV_NPOS) wd_end = raw.len - 1;  // "<date Wed>", nothing follows
    char buf[24];
    int dow = DayOfWeek(new_date->year, new_date->month, new_date->day);
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %s", new_date->year, new_date->month, new_date->day,
             kWeekdayAbbrev[dow]);
    str_append(out, sv_sub(raw, 0, 1));
    str_append_cstr(out, buf);
    str_append(out, sv_tail(raw, wd_end));
}

/**
 * @brief Reads the NAME of a `#+begin_NAME` or `#+end_NAME` line.
 * @param line The line to read.
 * @param marker "begin_" or "end_".
 * @param name Set to NAME lower-cased, or "" when the line is not such a marker.
 */
static void OrgBlockMarkerName(StrView line, const char *marker, Str *name) {
    str_clear(name);
    size_t i = find_first_not_blank(line);
    if (i == SV_NPOS || !at_lit(line, i, "#+")) return;
    i += 2;
    const size_t mlen = strlen(marker);
    if (line.len < i + mlen) return;
    for (size_t k = 0; k < mlen; k++) {
        if (tolower((unsigned char)line.ptr[i + k]) != marker[k]) return;
    }
    i += mlen;
    size_t end = i;
    while (end < line.len && !isspace((unsigned char)line.ptr[end])) end++;
    LowerAsciiInto(sv_sub(line, i, end - i), name);
}

/**
 * @brief Finds where the block a `#+begin_NAME` line opens ends.
 * @param lines The document's lines.
 * @param n How many there are.
 * @param begin The `#+begin_NAME` line's index.
 * @return The index of its `#+end_NAME` line (same NAME, any case), or -1
 * when there is none: an unclosed `#+begin_` is not a block, in org.
 */
static int OrgBlockEnd(const StrView *lines, size_t n, size_t begin) {
    Str name = STR_INIT, other = STR_INIT;
    int result = -1;
    OrgBlockMarkerName(lines[begin], "begin_", &name);
    if (name.len != 0) {
        for (size_t j = begin + 1; j < n; j++) {
            OrgBlockMarkerName(lines[j], "end_", &other);
            if (sv_eq(V(&other), V(&name))) {
                result = (int)j;
                break;
            }
        }
    }
    str_free(&name);
    str_free(&other);
    return result;
}

void org_parse_outline(const StrView *lines, size_t n, OrgDocOutline *out) {
    org_outline_free(out);
    org_outline_init(out);
    for (size_t i = 0; i < n; i++) {
        StrList todo_kw = STRLIST_INIT, done_kw = STRLIST_INIT;
        if (ParseTodoLine(lines[i], &todo_kw, &done_kw)) {
            out->todo_keywords = todo_kw;
            out->done_keywords = done_kw;
            break;
        }
        strlist_free(&todo_kw);
        strlist_free(&done_kw);
    }
    if (out->todo_keywords.len == 0 && out->done_keywords.len == 0) {
        strlist_free(&out->todo_keywords);
        strlist_free(&out->done_keywords);
        strlist_push_cstr(&out->todo_keywords, "TODO");
        strlist_push_cstr(&out->done_keywords, "DONE");
    }

    ARRAY(int) stack_level = ARRAY_INIT;
    ARRAY(int) stack_index = ARRAY_INIT;
    for (size_t i = 0; i < n; i++) {
        // A block's lines are its contents, even when one looks like a
        // headline (an example block showing org markup).
        const int bend = OrgBlockEnd(lines, n, i);
        if (bend >= 0) {
            i = (size_t)bend;
            continue;
        }
        OrgDocHeadline h;
        org_headline_init(&h);
        if (!ParseHeadlineLine(lines[i], &out->todo_keywords, &out->done_keywords, &h)) {
            org_headline_free(&h);
            continue;
        }
        h.line_start = (int)i;
        h.line_end = (int)i;  // fixed up below

        while (stack_level.len > 0 && array_last(&stack_level) >= h.level) {
            stack_level.len--;
            stack_index.len--;
        }
        h.parent_index = stack_index.len == 0 ? -1 : array_last(&stack_index);

        int this_index = (int)out->headlines.len;
        array_push(&out->headlines, h);
        array_push(&stack_level, h.level);
        array_push(&stack_index, this_index);
        OrgDocHeadline *hp = &out->headlines.items[this_index];

        size_t pl = i + 1;
        if (pl < n) {
            StrView sched_raw, deadline_raw;
            if (ParsePlanningLine(lines[pl], &sched_raw, &deadline_raw)) {
                hp->planning_line = (int)pl;
                if (sched_raw.len) ParseTimestamp(sched_raw, &hp->scheduled);
                if (deadline_raw.len) ParseTimestamp(deadline_raw, &hp->deadline);
                pl++;
            }
        }
        if (pl < n && IsDrawerLine(lines[pl], ":PROPERTIES:")) {
            size_t d = pl + 1;
            while (d < n && !IsDrawerLine(lines[d], ":END:")) {
                StrView key, val;
                if (ParsePropertyLine(lines[d], &key, &val)) {
                    if (EqualsIgnoreCase(key, SV_LIT("EFFORT"))) {
                        hp->effort.present = true;
                        str_set(&hp->effort.value, val);
                    } else if (EqualsIgnoreCase(key, SV_LIT("ID"))) {
                        str_set(&hp->id, val);
                    } else if (EqualsIgnoreCase(key, SV_LIT("BLOCKER"))) {
                        strlist_free(&hp->blockers);
                        ParseDependencyIds(val, &hp->blockers);
                    } else if (EqualsIgnoreCase(key, SV_LIT("ASSIGNEE")) || EqualsIgnoreCase(key, SV_LIT("TEAM"))) {
                        str_set(&hp->assignee, val);
                    } else if (EqualsIgnoreCase(key, SV_LIT("PROGRESS"))) {
                        int progress = 0;
                        Str v = str_from(val);
                        if (sscanf(str_cstr(&v), "%d", &progress) == 1) {
                            hp->progress = progress < 0 ? 0 : (progress > 100 ? 100 : progress);
                        }
                        str_free(&v);
                    }
                }
                d++;
            }
        }
    }
    array_free(&stack_level);
    array_free(&stack_index);

    for (size_t hi = 0; hi < out->headlines.len; hi++) {
        int this_level = out->headlines.items[hi].level;
        int end = (int)n - 1;
        for (size_t hj = hi + 1; hj < out->headlines.len; hj++) {
            if (out->headlines.items[hj].level <= this_level) {
                end = out->headlines.items[hj].line_start - 1;
                break;
            }
        }
        out->headlines.items[hi].line_end = end;
    }
}

void org_rewrite_headline_keyword(StrView headline_line, StrView new_keyword, const StrList *todo_keywords,
                                  const StrList *done_keywords, Str *out) {
    str_clear(out);
    size_t i = 0, n = headline_line.len;
    while (i < n && headline_line.ptr[i] == '*') i++;
    if (i == 0 || i >= n || headline_line.ptr[i] != ' ') {
        str_append(out, headline_line);
        return;
    }
    i++;
    while (i < n && headline_line.ptr[i] == ' ') i++;

    KeywordSpan kw = FindKeywordSpan(headline_line, i, todo_keywords, done_keywords);
    str_append(out, sv_sub(headline_line, 0, kw.start));
    str_append(out, new_keyword);
    if (kw.matched) {
        str_append(out, sv_tail(headline_line, kw.end));
        return;
    }
    str_push(out, ' ');
    str_append(out, sv_tail(headline_line, kw.start));
}

void org_rewrite_timestamp_in_line(StrView planning_line, bool is_deadline, const OrgDocTimestamp *new_ts, Str *out) {
    str_clear(out);
    const char *kw = is_deadline ? "DEADLINE" : "SCHEDULED";
    size_t kw_pos = sv_find(planning_line, sv_from_cstr(kw), 0);
    size_t lt = kw_pos == SV_NPOS ? SV_NPOS : sv_find_char(planning_line, '<', kw_pos);
    size_t gt = lt == SV_NPOS ? SV_NPOS : sv_find_char(planning_line, '>', lt);
    if (gt == SV_NPOS) {
        str_append(out, planning_line);
        return;
    }
    StrView raw = sv_sub(planning_line, lt, gt - lt + 1);
    str_append(out, sv_sub(planning_line, 0, lt));
    RewriteTimestampDate(raw, new_ts, out);
    str_append(out, sv_tail(planning_line, gt + 1));
}

void org_shift_timestamp(const OrgDocTimestamp *ts, int delta_days, OrgDocTimestamp *out) {
    org_timestamp_copy(out, ts);
    if (!ts->present) return;
    long long dn = DaysFromCivil(ts->year, (unsigned)ts->month, (unsigned)ts->day) + delta_days;
    int y;
    unsigned m, d;
    CivilFromDays(dn, &y, &m, &d);
    out->year = y;
    out->month = (int)m;
    out->day = (int)d;
}

void org_format_timestamp(const OrgDocTimestamp *ts, Str *out) {
    str_clear(out);
    if (!ts->present) return;
    char buf[40];
    int dow = DayOfWeek(ts->year, ts->month, ts->day);
    if (ts->has_time) {
        snprintf(buf, sizeof(buf), "<%04d-%02d-%02d %s %02d:%02d>", ts->year, ts->month, ts->day, kWeekdayAbbrev[dow],
                 ts->hour, ts->min);
    } else {
        snprintf(buf, sizeof(buf), "<%04d-%02d-%02d %s>", ts->year, ts->month, ts->day, kWeekdayAbbrev[dow]);
    }
    str_append_cstr(out, buf);
}

/** @brief FormatHeadlineLine with the tags as views, appended to `out`. */
static void FormatHeadlineLineV(int level, StrView todo_keyword, char priority, StrView title, const StrView *tags,
                                size_t ntags, Str *out) {
    const int stars = level < 1 ? 1 : level;
    for (int k = 0; k < stars; k++) str_push(out, '*');
    str_push(out, ' ');
    if (todo_keyword.len) {
        str_append(out, todo_keyword);
        str_push(out, ' ');
    }
    if (priority) {
        str_append_cstr(out, "[#");
        str_push(out, priority);
        str_append_cstr(out, "] ");
    }
    str_append(out, title);
    if (ntags) {
        str_append_cstr(out, " :");
        for (size_t k = 0; k < ntags; k++) {
            str_append(out, tags[k]);
            str_push(out, ':');
        }
    }
}

void org_format_headline_line(int level, StrView todo_keyword, char priority, StrView title, const StrList *tags,
                              Str *out) {
    str_clear(out);
    StrView *tv = list_views(tags);
    FormatHeadlineLineV(level, todo_keyword, priority, title, tv, tags->len, out);
    free(tv);
}

long long org_day_number(int year, int month, int day) { return DaysFromCivil(year, (unsigned)month, (unsigned)day); }

void org_date_from_day_number(long long day_number, int *year, int *month, int *day) {
    unsigned m, d;
    CivilFromDays(day_number, year, &m, &d);
    *month = (int)m;
    *day = (int)d;
}

int org_find_todo_line_index(const StrView *lines, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (ParseTodoLine(lines[i], NULL, NULL)) return (int)i;
    }
    return -1;
}

void org_format_todo_line(const StrList *todo_keywords, const StrList *done_keywords, Str *out) {
    str_set(out, SV_LIT("#+TODO:"));
    for (size_t k = 0; k < todo_keywords->len; k++) {
        str_push(out, ' ');
        str_append(out, V(&todo_keywords->items[k]));
    }
    str_append_cstr(out, " |");
    for (size_t k = 0; k < done_keywords->len; k++) {
        str_push(out, ' ');
        str_append(out, V(&done_keywords->items[k]));
    }
}

// --- Activity-bar Todo panel -----------------------------------------------

static bool has_archive_tag(const StrList *tags) {
    for (size_t k = 0; k < tags->len; k++) {
        if (eq_lit(V(&tags->items[k]), ORG_ARCHIVE_TAG)) return true;
    }
    return false;
}

/**
 * @brief Marks which headlines of an outline sit in an :ARCHIVE: subtree (the tag on themselves or an ancestor).
 * @param outline the parsed outline, headlines in document order
 * @return one flag per outline->headlines entry, true when that headline is archived; free() it
 */
static bool *OrgArchivedHeadlines(const OrgDocOutline *outline) {
    const size_t n = outline->headlines.len;
    bool *archived = (bool *)calloc(n ? n : 1, sizeof *archived);
    // Ancestor chain as (level, archived) pairs, in document order:
    // a headline pops everything at its own level or deeper, so the
    // top is always its nearest ancestor.
    typedef struct {
        int level;
        bool archived;
    } Anc;
    ARRAY(Anc) stack = ARRAY_INIT;
    for (size_t i = 0; i < n; i++) {
        const OrgDocHeadline *h = &outline->headlines.items[i];
        while (stack.len > 0 && array_last(&stack).level >= h->level) stack.len--;
        bool self = has_archive_tag(&h->tags);
        bool is_archived = self || (stack.len > 0 && array_last(&stack).archived);
        archived[i] = is_archived;
        Anc a = {h->level, is_archived};
        array_push(&stack, a);
    }
    array_free(&stack);
    return archived;
}

void org_todo_item_init(OrgDocTodoItem *it) {
    memset(it, 0, sizeof *it);
    it->line = -1;
    it->level = 1;
}

void org_todo_item_free(OrgDocTodoItem *it) {
    str_free(&it->text);
    str_free(&it->keyword);
}

void org_todo_items_free(OrgDocTodoItemArray *items) {
    for (size_t i = 0; i < items->len; i++) org_todo_item_free(&items->items[i]);
    array_free(items);
}

void org_todo_list_items(const StrView *lines, size_t n, OrgDocTodoItemArray *items) {
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines, n, &outline);
    bool *archived = OrgArchivedHeadlines(&outline);
    for (size_t hi = 0; hi < outline.headlines.len; hi++) {
        const OrgDocHeadline *h = &outline.headlines.items[hi];
        if (h->todo_keyword.len == 0 || archived[hi]) continue;
        OrgDocTodoItem it;
        org_todo_item_init(&it);
        it.done = h->is_done_keyword;
        it.text = str_from(V(&h->title));
        it.line = h->line_start;
        it.level = h->level;
        it.keyword = str_from(V(&h->todo_keyword));
        array_push(items, it);
    }
    free(archived);
    org_outline_free(&outline);
}

void org_todo_list_apply(const StrView *lines, size_t n, const OrgDocTodoItem *items, size_t nitems, StrList *result) {
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines, n, &outline);
    const StrView todo_kw = outline.todo_keywords.len == 0 ? SV_LIT("TODO") : V(&outline.todo_keywords.items[0]);
    const StrView done_kw = outline.done_keywords.len == 0 ? SV_LIT("DONE") : V(&outline.done_keywords.items[0]);

    // Keyworded, non-archived headlines by their line index -- the
    // identity the panel hands back in OrgDocTodoItem::line. An archived
    // one is left out so that, never being "referenced", it also can't
    // be dropped below.
    bool *archived = OrgArchivedHeadlines(&outline);
    const OrgDocHeadline **by_line = (const OrgDocHeadline **)calloc(n ? n : 1, sizeof *by_line);
    for (size_t hi = 0; hi < outline.headlines.len; hi++) {
        const OrgDocHeadline *h = &outline.headlines.items[hi];
        if (h->todo_keyword.len == 0 || archived[hi]) continue;
        if (h->line_start >= 0 && h->line_start < (int)n) by_line[h->line_start] = h;
    }

    // `out` starts as `lines`; a rewritten line is held in `rewritten`.
    Str *rewritten = (Str *)calloc(n ? n : 1, sizeof *rewritten);
    bool *has_rewrite = (bool *)calloc(n ? n : 1, sizeof *has_rewrite);
    bool *referenced = (bool *)calloc(n ? n : 1, sizeof *referenced);
    ARRAY(const OrgDocTodoItem *) fresh = ARRAY_INIT;
    for (size_t k = 0; k < nitems; k++) {
        const OrgDocTodoItem *item = &items[k];
        if (item->line < 0) {
            array_push(&fresh, item);
            continue;
        }
        if (item->line >= (int)n) continue;  // stale: ignored, see the header
        const OrgDocHeadline *h = by_line[item->line];
        if (!h || referenced[item->line]) continue;
        referenced[item->line] = true;
        if (item->done != h->is_done_keyword) {
            org_rewrite_headline_keyword(lines[item->line], item->done ? done_kw : todo_kw, &outline.todo_keywords,
                                         &outline.done_keywords, &rewritten[item->line]);
            has_rewrite[item->line] = true;
        }
    }

    // Unreferenced keyworded headlines go, whole subtree each.
    bool *drop = (bool *)calloc(n ? n : 1, sizeof *drop);
    for (size_t i = 0; i < n; i++) {
        const OrgDocHeadline *h = by_line[i];
        if (!h || referenced[i]) continue;
        int end = h->line_end < (int)n - 1 ? h->line_end : (int)n - 1;
        for (int k = h->line_start; k <= end; k++) drop[k] = true;
    }

    for (size_t i = 0; i < n; i++) {
        if (!drop[i]) strlist_push(result, has_rewrite[i] ? V(&rewritten[i]) : lines[i]);
    }
    if (fresh.len > 0) {
        // A buffer's "empty file" is one empty line -- don't leave that as a
        // stray blank first line above the first appended headline.
        if (result->len == 1 && result->items[0].len == 0) strlist_free(result);
        Str line = STR_INIT;
        for (size_t k = 0; k < fresh.len; k++) {
            const OrgDocTodoItem *item = fresh.items[k];
            str_clear(&line);
            FormatHeadlineLineV(1, item->done ? done_kw : todo_kw, 0, V(&item->text), NULL, 0, &line);
            strlist_push(result, V(&line));
        }
        str_free(&line);
    }
    for (size_t i = 0; i < n; i++) str_free(&rewritten[i]);
    free(rewritten);
    free(has_rewrite);
    free(referenced);
    free(drop);
    array_free(&fresh);
    free(by_line);
    free(archived);
    org_outline_free(&outline);
}

void org_todo_list_archive(const StrView *lines, size_t n, int line, StrList *out) {
    if (line < 0 || line >= (int)n) {
        lines_push_range(out, lines, 0, n);
        return;
    }
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines, n, &outline);
    bool done = false;
    for (size_t hk = 0; hk < outline.headlines.len; hk++) {
        const OrgDocHeadline *h = &outline.headlines.items[hk];
        if (h->line_start != line) continue;
        if (h->todo_keyword.len == 0) break;
        if (has_archive_tag(&h->tags)) break;
        StrView *tags = (StrView *)malloc((h->tags.len + 1) * sizeof *tags);
        for (size_t k = 0; k < h->tags.len; k++) tags[k] = V(&h->tags.items[k]);
        tags[h->tags.len] = SV_LIT(ORG_ARCHIVE_TAG);

        // The tagged subtree (headline + body + children), relocated to
        // the very end of the file so archived items sink out of the way
        // instead of cluttering the spot they were working in.
        const int end = h->line_end < (int)n - 1 ? h->line_end : (int)n - 1;
        Str head = STR_INIT;
        FormatHeadlineLineV(h->level, V(&h->todo_keyword), h->priority, V(&h->title), tags, h->tags.len + 1, &head);
        free(tags);

        for (int i = 0; i < h->line_start; i++) strlist_push(out, lines[i]);
        for (int i = end + 1; i < (int)n; i++) strlist_push(out, lines[i]);
        strlist_push(out, V(&head));
        for (int i = h->line_start + 1; i <= end; i++) strlist_push(out, lines[i]);
        str_free(&head);
        done = true;
        break;
    }
    if (!done) lines_push_range(out, lines, 0, n);
    org_outline_free(&outline);
}

void org_todo_list_retitle(const StrView *lines, size_t n, int line, StrView new_title, StrList *out) {
    if (new_title.len == 0 || line < 0 || line >= (int)n) {
        lines_push_range(out, lines, 0, n);
        return;
    }
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines, n, &outline);
    bool done = false;
    for (size_t hk = 0; hk < outline.headlines.len; hk++) {
        const OrgDocHeadline *h = &outline.headlines.items[hk];
        if (h->line_start != line) continue;
        if (h->todo_keyword.len == 0) break;
        Str head = STR_INIT;
        org_format_headline_line(h->level, V(&h->todo_keyword), h->priority, new_title, &h->tags, &head);
        for (size_t i = 0; i < n; i++) strlist_push(out, (int)i == line ? V(&head) : lines[i]);
        str_free(&head);
        done = true;
        break;
    }
    if (!done) lines_push_range(out, lines, 0, n);
    org_outline_free(&outline);
}

void org_todo_list_move(const StrView *lines, size_t n, int line, int delta, int *new_line, StrList *out) {
    if (new_line) *new_line = line;
    if ((delta != -1 && delta != 1) || line < 0 || line >= (int)n) {
        lines_push_range(out, lines, 0, n);
        return;
    }
    OrgDocOutline outline;
    org_outline_init(&outline);
    org_parse_outline(lines, n, &outline);
    const OrgDocHeadline *hl = outline.headlines.items;
    const int nh = (int)outline.headlines.len;
    int hi = -1;
    for (int i = 0; i < nh; i++) {
        if (hl[i].line_start == line) {
            hi = i;
            break;
        }
    }
    int sib = -1;
    if (hi >= 0 && hl[hi].todo_keyword.len != 0) {
        const int parent = hl[hi].parent_index;
        if (delta < 0) {
            for (int i = hi - 1; i >= 0; i--) {
                if (hl[i].parent_index == parent) {
                    sib = i;
                    break;
                }
            }
        } else {
            for (int i = hi + 1; i < nh; i++) {
                if (hl[i].parent_index == parent) {
                    sib = i;
                    break;
                }
            }
        }
    }
    // The earlier of the two subtrees in document order, and the later
    // one -- contiguous, since nothing but `hi`'s own deeper-level
    // descendants can sit between siblings sharing `parent`.
    const OrgDocHeadline *earlier = sib < 0 ? NULL : (delta < 0 ? &hl[sib] : &hl[hi]);
    const OrgDocHeadline *later = sib < 0 ? NULL : (delta < 0 ? &hl[hi] : &hl[sib]);
    if (sib < 0 || earlier->line_end + 1 != later->line_start) {  // not contiguous -- shouldn't happen
        lines_push_range(out, lines, 0, n);
        org_outline_free(&outline);
        return;
    }

    for (int i = 0; i < earlier->line_start; i++) strlist_push(out, lines[i]);
    for (int i = later->line_start; i <= later->line_end; i++) strlist_push(out, lines[i]);
    for (int i = earlier->line_start; i <= earlier->line_end; i++) strlist_push(out, lines[i]);
    for (int i = later->line_end + 1; i < (int)n; i++) strlist_push(out, lines[i]);

    // Moving up: `hi` (the later block) lands first, at `earlier`'s old
    // start. Moving down: `hi` (the earlier block) lands second, shifted
    // by how long the (now-preceding) `later` block is.
    if (new_line) {
        *new_line = delta < 0 ? earlier->line_start
                              : earlier->line_start + (later->line_end - later->line_start + 1);
    }
    org_outline_free(&outline);
}

// --- Clocking ---------------------------------------------------------------

/**
 * @brief Returns the index of the first non-whitespace character at or after `pos`.
 * @param s the string to scan
 * @param pos the offset to start from
 * @return the index of the first non-space character, or s.len
 */
static size_t SkipSpaces(StrView s, size_t pos) {
    while (pos < s.len && isspace((unsigned char)s.ptr[pos])) pos++;
    return pos;
}

/**
 * @brief Checks whether a line is an org headline of any level ("*"+ followed by a space).
 * @param line the line to check
 * @return true if the line starts with one or more '*' followed by a space
 */
static bool IsAnyHeadlineLine(StrView line) {
    size_t i = 0;
    while (i < line.len && line.ptr[i] == '*') i++;
    return i > 0 && i < line.len && line.ptr[i] == ' ';
}

/**
 * @brief Parses exactly `count` consecutive decimal digits starting at a position.
 * @param s the string to read from
 * @param pos the offset to start reading at
 * @param count the exact number of digit characters required
 * @param out set to the parsed integer value on success
 * @return true if `count` digit characters were present at `pos`
 */
static bool ReadDigits(StrView s, size_t pos, int count, int *out) {
    if (pos + (size_t)count > s.len) return false;
    int v = 0;
    for (int i = 0; i < count; i++) {
        char c = s.ptr[pos + (size_t)i];
        if (!isdigit((unsigned char)c)) return false;
        v = v * 10 + (c - '0');
    }
    *out = v;
    return true;
}

bool org_match_open_clock_line(StrView line, Str *start_ts) {
    size_t i = SkipSpaces(line, 0);
    if (!at_lit(line, i, "CLOCK:")) return false;
    i = SkipSpaces(line, i + 6);
    if (i >= line.len || line.ptr[i] != '[') return false;
    size_t open = i + 1;
    size_t close = sv_find_char(line, ']', open);
    if (close == SV_NPOS) return false;
    if (SkipSpaces(line, close + 1) != line.len) return false;  // "--[...] => H:MM" tail -> already closed
    if (start_ts) str_set(start_ts, sv_sub(line, open, close - open));
    return true;
}

bool org_parse_clock_timestamp(StrView s, int *y, int *mo, int *d, int *hh, int *mm) {
    // "YYYY-MM-DD <weekday> HH:MM" -- the weekday token is any run of
    // non-space characters (locale names differ), the original Lua
    // pattern's `%d%d%d%d%-%d%d%-%d%d %S+ %d%d:%d%d`.
    for (size_t i = 0; i + 16 <= s.len; i++) {
        int yy = 0, mmo = 0, dd = 0, h = 0, m = 0;
        if (!ReadDigits(s, i, 4, &yy) || s.ptr[i + 4] != '-' || !ReadDigits(s, i + 5, 2, &mmo) ||
            s.ptr[i + 7] != '-' || !ReadDigits(s, i + 8, 2, &dd) || s.ptr[i + 10] != ' ') {
            continue;
        }
        size_t j = i + 11;
        while (j < s.len && !isspace((unsigned char)s.ptr[j])) j++;
        if (j == i + 11 || j >= s.len || s.ptr[j] != ' ') continue;
        j++;
        if (!ReadDigits(s, j, 2, &h) || j + 2 >= s.len || s.ptr[j + 2] != ':' || !ReadDigits(s, j + 3, 2, &m)) continue;
        *y = yy;
        *mo = mmo;
        *d = dd;
        *hh = h;
        *mm = m;
        return true;
    }
    return false;
}

void org_open_clock_init(OrgDocOpenClock *c) {
    c->line = -1;
    c->headline_line = -1;
    str_init(&c->start_ts);
}

void org_open_clock_free(OrgDocOpenClock *c) { str_free(&c->start_ts); }

void org_find_open_clock(const StrView *lines, size_t n, OrgDocOpenClock *out) {
    for (size_t i = 0; i < n; i++) {
        if (!org_match_open_clock_line(lines[i], &out->start_ts)) continue;
        out->line = (int)i;
        for (int k = (int)i - 1; k >= 0; k--) {
            if (IsAnyHeadlineLine(lines[k])) {
                out->headline_line = k;
                break;
            }
        }
        return;
    }
}

void org_clock_start_lines(const StrView *lines, size_t n, int headline_line, StrView now_ts, StrList *out) {
    if (headline_line < 0 || headline_line >= (int)n || !IsAnyHeadlineLine(lines[headline_line])) {
        lines_push_range(out, lines, 0, n);
        return;
    }
    OrgDocOpenClock clock;
    org_open_clock_init(&clock);
    org_find_open_clock(lines, n, &clock);
    const bool running = clock.line >= 0;
    org_open_clock_free(&clock);
    if (running) {
        lines_push_range(out, lines, 0, n);
        return;
    }
    // The headline's own body only (up to its first child headline, not
    // the whole subtree): a child's :LOGBOOK: is the child's.
    int subtree_end = (int)n - 1;
    for (int i = headline_line + 1; i < (int)n; i++) {
        if (IsAnyHeadlineLine(lines[i])) {
            subtree_end = i - 1;
            break;
        }
    }
    Str entry = str_from(SV_LIT("  CLOCK: ["));
    str_append(&entry, now_ts);
    str_push(&entry, ']');
    // An existing :LOGBOOK: drawer in that body: newest entry
    // first, org's own convention (and :MepOrgClockIn's).
    for (int i = headline_line + 1; i <= subtree_end; i++) {
        if (IsDrawerLine(lines[i], ":LOGBOOK:")) {
            lines_push_range(out, lines, 0, (size_t)i + 1);
            strlist_push(out, V(&entry));
            lines_push_range(out, lines, (size_t)i + 1, n);
            str_free(&entry);
            return;
        }
    }
    // No drawer yet: a new one after the planning line and :PROPERTIES:
    // drawer, if the headline has them, so those keep their org-mandated
    // position directly under the headline.
    int insert_at = headline_line + 1;
    if (insert_at <= subtree_end) {
        StrView sched, dead;
        if (ParsePlanningLine(lines[insert_at], &sched, &dead)) insert_at++;
    }
    if (insert_at <= subtree_end && IsDrawerLine(lines[insert_at], ":PROPERTIES:")) {
        for (int i = insert_at + 1; i <= subtree_end; i++) {
            if (IsDrawerLine(lines[i], ":END:")) {
                insert_at = i + 1;
                break;
            }
        }
    }
    lines_push_range(out, lines, 0, (size_t)insert_at);
    strlist_push(out, SV_LIT("  :LOGBOOK:"));
    strlist_push(out, V(&entry));
    strlist_push(out, SV_LIT("  :END:"));
    lines_push_range(out, lines, (size_t)insert_at, n);
    str_free(&entry);
}

void org_clock_stop_lines(const StrView *lines, size_t n, StrView now_ts, int *minutes, StrList *out) {
    if (minutes) *minutes = -1;
    OrgDocOpenClock clock;
    org_open_clock_init(&clock);
    org_find_open_clock(lines, n, &clock);
    if (clock.line < 0) {
        org_open_clock_free(&clock);
        lines_push_range(out, lines, 0, n);
        return;
    }
    long long mins = 0;
    int y1 = 0, mo1 = 0, d1 = 0, h1 = 0, m1 = 0, y2 = 0, mo2 = 0, d2 = 0, h2 = 0, m2 = 0;
    if (org_parse_clock_timestamp(V(&clock.start_ts), &y1, &mo1, &d1, &h1, &m1) &&
        org_parse_clock_timestamp(now_ts, &y2, &mo2, &d2, &h2, &m2)) {
        mins = (org_day_number(y2, mo2, d2) - org_day_number(y1, mo1, d1)) * 1440 + (h2 * 60 + m2) - (h1 * 60 + m1);
        if (mins < 0) mins = 0;
    }
    char durbuf[32];
    snprintf(durbuf, sizeof(durbuf), "%lld:%02lld", mins / 60, mins % 60);
    Str line = str_from(SV_LIT("  CLOCK: ["));
    str_append(&line, V(&clock.start_ts));
    str_append_cstr(&line, "]--[");
    str_append(&line, now_ts);
    str_append_cstr(&line, "] =>  ");
    str_append_cstr(&line, durbuf);
    for (size_t i = 0; i < n; i++) strlist_push(out, (int)i == clock.line ? V(&line) : lines[i]);
    str_free(&line);
    if (minutes) *minutes = (int)mins;
    org_open_clock_free(&clock);
}

// --- Display-side scans (see org_doc.h) ---

int org_headline_level(StrView line) {
    size_t stars = 0;
    while (stars < line.len && line.ptr[stars] == '*') stars++;
    if (stars == 0 || stars >= line.len || line.ptr[stars] != ' ') return 0;
    return (int)stars;
}

int org_headline_star_hide_len(StrView line) {
    const int level = org_headline_level(line);
    return level > 0 ? level + 1 : 0;  // the stars, plus the space that ends them
}

int org_headline_star_indent_cols(StrView line) {
    const int level = org_headline_level(line);
    return level > 1 ? level - 1 : 0;  // level 1 sits at the margin
}

bool org_emphasis_pre_ok(char c) {
    // '\0' is how both callers spell "there is no character here", i.e.
    // start-of-line, which org's own regexp allows via its `^` branch.
    if (c == '\0') return true;
    switch (c) {
        case ' ': case '\t': case '-': case '(': case '\'': case '"': case '{':
            return true;
        default:
            return false;
    }
}

bool org_emphasis_post_ok(char c) {
    if (c == '\0') return true;  // end-of-line, org's `$` branch
    switch (c) {
        case ' ': case '\t': case '-': case '.': case ',': case ':': case '!':
        case '?': case ';': case '\'': case '"': case ')': case '}': case '[':
            return true;
        default:
            return false;
    }
}

bool org_emphasis_border_blank(char c) { return c == ' ' || c == '\t'; }

// The characters org's own link syntax lets a bare URL run over --
// mep.nvim's MEP_URL_PATTERN body class, minus nothing. A trailing `.`
// or `,` IS in this set, which is deliberate: it is part of plenty of
// real URLs, and org's answer to "the sentence's full stop got eaten" is
// to bracket the link, not to guess.
/**
 * @brief Reports whether a character may appear in the body of a bare URL.
 * @param c the character to test
 * @return true if `c` is a URL body character
 */
static bool IsUrlBody(unsigned char c) {
    if (isalnum(c) != 0) return true;
    switch (c) {
        case '-': case '.': case '_': case '~': case ':': case '/': case '?':
        case '#': case '[': case ']': case '@': case '!': case '$': case '&':
        case '\'': case '(': case ')': case '*': case '+': case ',': case ';':
        case '=': case '%':
            return true;
        default:
            return false;
    }
}

// The `target][description` split inside a `[[...]]`. A `]` that isn't
// followed by `[` is part of the target, so `[[a]b][c]]` targets `a]b`.
/**
 * @brief Splits an org link's inner text into a target and an optional description.
 * @param inner the text between the outer `[[` and `]]`
 * @param target set to the target portion
 * @param desc set to the description, or left empty when there is none
 */
static void SplitOrgLinkInner(StrView inner, StrView *target, StrView *desc) {
    size_t rb = sv_find(inner, SV_LIT("]["), 0);
    if (rb == SV_NPOS) {
        *target = inner;
        *desc = sv_make("", 0);
        return;
    }
    // rb == 0 leaves an empty target, which org_scan_link_spans rejects --
    // `[[][desc]]` has nothing to follow, so it isn't a link yet.
    *target = sv_sub(inner, 0, rb);
    *desc = sv_tail(inner, rb + 2);
}

// What a concealed link should read as when it has no description of its
// own: the target with the scheme noise org also drops from a bare link's
// display. An `id:` target's raw uuid says nothing, so it shows unprefixed
// too -- there is nothing better to show, and the prefix is pure noise.
/**
 * @brief Chooses the text a concealed org link displays in place of its raw markup.
 * @param target the link's target
 * @param desc the link's description, or "" when it has none
 * @return the display text
 */
static StrView OrgLinkDisplay(StrView target, StrView desc) {
    if (desc.len) return desc;
    if (at_lit(target, 0, "file:")) return sv_tail(target, 5);
    if (at_lit(target, 0, "id:")) return sv_tail(target, 3);
    if (target.len && (target.ptr[0] == '*' || target.ptr[0] == '#')) return sv_tail(target, 1);
    return target;
}

/** @brief The character at `idx`, or NUL when out of bounds. */
static char char_at(StrView s, int idx) { return (idx >= 0 && idx < (int)s.len) ? s.ptr[idx] : '\0'; }

// Columns covered by a `=verbatim=` or `~code~` run, using org's own
// marker-boundary rules (a marker only opens after line-start or a
// non-word character and before a non-space, and only closes after a
// non-space and before line-end or a non-word character). Text inside one
// is literal: org does not linkify it, and neither should this -- this
// repo's own help/*.org writes `=[[file:x]]=` precisely to *show* link
// syntax, and treating that as a live link would both conceal the example
// and leave a stretch of prose clickable.
/**
 * @brief Marks the columns of a line that sit inside a `=verbatim=` or `~code~` run.
 * @param line the line to scan
 * @return one flag per byte of `line`, true where that byte is inside such a run; free() it
 */
static bool *OrgLiteralColumns(StrView line) {
    bool *literal = (bool *)calloc(line.len ? line.len : 1, sizeof *literal);
    const int len = (int)line.len;
    int i = 0;
    while (i < len) {
        const char ch = line.ptr[i];
        if (ch != '=' && ch != '~') {
            i++;
            continue;
        }
        const char pre = char_at(line, i - 1), nxt = char_at(line, i + 1);
        if (!(org_emphasis_pre_ok(pre) && nxt != '\0' && !org_emphasis_border_blank(nxt) && nxt != ch)) {
            i++;
            continue;
        }
        int close = -1;
        for (int k = i + 1; k < len; k++) {
            if (line.ptr[k] != ch) continue;
            if (!org_emphasis_border_blank(char_at(line, k - 1)) && char_at(line, k - 1) != ch &&
                org_emphasis_post_ok(char_at(line, k + 1))) {
                close = k;
                break;
            }
        }
        if (close < 0) {
            i++;
            continue;
        }
        for (int c = i; c <= close; c++) literal[c] = true;
        i = close + 1;
    }
    return literal;
}

void org_link_span_init(OrgDocLinkSpan *s) { memset(s, 0, sizeof *s); }

void org_link_span_free(OrgDocLinkSpan *s) {
    str_free(&s->target);
    str_free(&s->display);
}

void org_link_span_copy(OrgDocLinkSpan *dst, const OrgDocLinkSpan *src) {
    *dst = *src;
    dst->target = str_from(V(&src->target));
    dst->display = str_from(V(&src->display));
}

void org_link_spans_free(OrgDocLinkSpanArray *spans) {
    for (size_t i = 0; i < spans->len; i++) {
        str_free(&spans->items[i].target);
        str_free(&spans->items[i].display);
    }
    array_free(spans);
}

static int cmp_link_span(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const OrgDocLinkSpan *x = (const OrgDocLinkSpan *)a, *y = (const OrgDocLinkSpan *)b;
    return x->col_start < y->col_start ? -1 : (x->col_start > y->col_start ? 1 : 0);
}

void org_scan_link_spans(StrView line, OrgDocLinkSpanArray *spans) {
    const int len = (int)line.len;
    bool *literal = OrgLiteralColumns(line);
    // Columns a bracket link already covers, so the bare-URL pass below
    // doesn't also report the `https://...` sitting inside one.
    bool *claimed = (bool *)calloc(line.len ? line.len : 1, sizeof *claimed);

    size_t pos = 0;
    for (;;) {
        size_t open = sv_find(line, SV_LIT("[["), pos);
        if (open == SV_NPOS) break;
        size_t close = sv_find(line, SV_LIT("]]"), open + 2);
        if (close == SV_NPOS) break;
        const StrView inner = sv_sub(line, open + 2, close - (open + 2));
        pos = close + 2;
        StrView target, desc;
        SplitOrgLinkInner(inner, &target, &desc);
        // `[[]]` and `[[][desc]]` are not links: with no target there is
        // nothing to follow, and concealing them would hide the very
        // markup someone is in the middle of typing.
        if (target.len == 0) continue;
        if (literal[open]) continue;  // inside `=...=`/`~...~`: shown, not followed
        OrgDocLinkSpan sp;
        sp.col_start = (int)open;
        sp.col_end = (int)pos;
        sp.target = str_from(target);
        sp.display = str_from(OrgLinkDisplay(target, desc));
        sp.bracketed = true;
        for (int c = sp.col_start; c < sp.col_end; c++) claimed[c] = true;
        array_push(spans, sp);
    }

    int i = 0;
    while (i < len) {
        if (!at_lit(line, (size_t)i, "http")) {
            i++;
            continue;
        }
        int j = i + 4;
        if (j < len && line.ptr[j] == 's') j++;
        if (!at_lit(line, (size_t)j, "://")) {
            i++;
            continue;
        }
        int body_start = j + 3;
        int k = body_start;
        while (k < len && IsUrlBody((unsigned char)line.ptr[k])) k++;
        if (k == body_start) {
            i++;
            continue;
        }
        if (!claimed[i] && !literal[i]) {
            OrgDocLinkSpan sp;
            sp.col_start = i;
            sp.col_end = k;
            sp.target = str_from(sv_sub(line, (size_t)i, (size_t)(k - i)));
            sp.display = str_from(V(&sp.target));
            sp.bracketed = false;
            array_push(spans, sp);
        }
        i = k;
    }

    sort_like_std(spans->items, spans->len, sizeof *spans->items, cmp_link_span, NULL);
    free(literal);
    free(claimed);
}

// --- Org tables: the wrapped display layout (org_doc.h's own section) ---

// Byte length of the UTF-8 codepoint starting at `i`, clamped so a
// truncated or invalid sequence still advances by one byte rather than
// running off the end (the parsers here take whatever is in the buffer,
// which may be mid-edit and not yet valid UTF-8).
/**
 * @brief Returns the byte length of the UTF-8 codepoint starting at an offset, at least 1.
 * @param s the string to read
 * @param i the byte offset of the codepoint's first byte
 * @return the codepoint's length in bytes, clamped to the remaining string
 */
static int OrgUtf8Len(StrView s, size_t i) {
    if (i >= s.len) return 1;
    const unsigned char c = (unsigned char)s.ptr[i];
    int len = 1;
    if ((c & 0x80) == 0x00) len = 1;
    else if ((c & 0xE0) == 0xC0) len = 2;
    else if ((c & 0xF0) == 0xE0) len = 3;
    else if ((c & 0xF8) == 0xF0) len = 4;
    if (i + (size_t)len > s.len) len = (int)(s.len - i);
    return len < 1 ? 1 : len;
}

// The first `width` display columns of `s`, on a codepoint boundary.
/**
 * @brief Takes a prefix of a string measured in display columns rather than bytes.
 * @param s the string to cut
 * @param width the number of codepoints to keep
 * @return the prefix, cut on a codepoint boundary
 */
static StrView OrgTakeCols(StrView s, int width) {
    int seen = 0;
    size_t i = 0;
    while (i < s.len && seen < width) {
        i += (size_t)OrgUtf8Len(s, i);
        seen++;
    }
    return sv_sub(s, 0, i);
}

// Pads `s` out to `width` display columns with spaces. A cell already at
// or past its width is left untouched -- over-wide cells are the
// wrapper's problem, not the padder's.
/**
 * @brief Appends a string right-padded with spaces to a given display width.
 * @param s the string to pad
 * @param width the target width in display columns
 * @param out appended with `s` padded to `width` columns
 */
static void OrgPadCols(StrView s, int width, Str *out) {
    const int have = org_table_display_width(s);
    str_append(out, s);
    for (int k = have; k < width; k++) str_push(out, ' ');
}

// --- Wrapping a cell while keeping track of where its text came from ---
// The wrap drops the spaces it breaks on and hard-splits an over-wide
// word, so an offset into a wrapped line is not an offset into the cell.
// A link's span is in the cell's coordinates, though, which leaves the
// planner needing the map back: each word is recorded as one chunk of
// `len` bytes drawn at `out` in its line and taken from `src` in the
// cell, and a link span intersected against those chunks comes out as
// the columns it occupies on each line it reaches.
typedef struct OrgCellChunk {
    int out;  // byte offset into the wrapped line
    int src;  // byte offset into the cell's text
    int len;
} OrgCellChunk;

typedef struct OrgCellLine {
    Str text;
    ARRAY(OrgCellChunk) chunks;
} OrgCellLine;

typedef ARRAY(OrgCellLine) OrgCellLineArray;

static void cell_lines_free(OrgCellLineArray *a) {
    for (size_t i = 0; i < a->len; i++) {
        str_free(&a->items[i].text);
        array_free(&a->items[i].chunks);
    }
    array_free(a);
}

static void cell_chunk_push(OrgCellLine *l, int out, int src, int len) {
    OrgCellChunk ch = {out, src, len};
    array_push(&l->chunks, ch);
}

// The wrap itself: greedy at `width` display columns, breaking on spaces
// and splitting a word only when the word alone is wider than the
// column. org_table_wrap_cell is this with the chunks dropped, and the two
// must stay one algorithm -- a cell whose text and whose link columns
// disagreed would paint a link face over the wrong characters.
/**
 * @brief Word-wraps a cell to a column width, recording where each placed word came from.
 * @param text the cell's text
 * @param width the target width in display columns (values below 1 are treated as 1)
 * @param out the wrapped lines with their source chunks, never empty (freed and refilled)
 */
static void WrapCellTracked(StrView text, int width, OrgCellLineArray *out) {
    const int w = width < 1 ? 1 : width;
    cell_lines_free(out);
    // Split on runs of spaces: the cell text arrives already trimmed, and
    // interior runs collapse to one space, which is what makes a wrapped
    // cell read as prose instead of keeping the column padding of
    // whatever the author happened to type.
    OrgCellLine cur;
    memset(&cur, 0, sizeof cur);
    for (size_t i = 0; i < text.len;) {
        if (text.ptr[i] == ' ' || text.ptr[i] == '\t') {
            i++;
            continue;
        }
        size_t k = i;
        while (k < text.len && text.ptr[k] != ' ' && text.ptr[k] != '\t') k++;
        StrView piece = sv_sub(text, i, k - i);
        int piece_src = (int)i;
        i = k;
        // A word wider than the whole column can't be placed by breaking
        // on spaces: flush what we have and hard-split it across as many
        // lines as it needs (a long URL, a path, a chemical name).
        if (org_table_display_width(piece) > w) {
            if (cur.text.len) {
                array_push(out, cur);
                memset(&cur, 0, sizeof cur);
            }
            while (org_table_display_width(piece) > w) {
                const StrView head = OrgTakeCols(piece, w);
                OrgCellLine line;
                memset(&line, 0, sizeof line);
                cell_chunk_push(&line, 0, piece_src, (int)head.len);
                line.text = str_from(head);
                array_push(out, line);
                piece_src += (int)head.len;
                piece = sv_tail(piece, head.len);
            }
            if (piece.len) {
                cell_chunk_push(&cur, 0, piece_src, (int)piece.len);
                str_set(&cur.text, piece);
            }
            continue;
        }
        const int extra = cur.text.len == 0 ? 0 : 1;
        if (org_table_display_width(V(&cur.text)) + extra + org_table_display_width(piece) > w) {
            array_push(out, cur);
            memset(&cur, 0, sizeof cur);
            cell_chunk_push(&cur, 0, piece_src, (int)piece.len);
            str_set(&cur.text, piece);
        } else {
            if (cur.text.len) str_push(&cur.text, ' ');
            cell_chunk_push(&cur, (int)cur.text.len, piece_src, (int)piece.len);
            str_append(&cur.text, piece);
        }
    }
    if (cur.text.len || out->len == 0) {
        array_push(out, cur);
    } else {
        str_free(&cur.text);
        array_free(&cur.chunks);
    }
}

void org_table_cell_link_free(OrgDocTableCellLink *l) {
    str_free(&l->target);
    str_free(&l->hl);
}

void org_table_cell_links_free(OrgDocTableCellLinkArray *a) {
    for (size_t i = 0; i < a->len; i++) org_table_cell_link_free(&a->items[i]);
    array_free(a);
}

void org_table_wrap_link_free(OrgDocTableWrapLink *l) {
    str_free(&l->target);
    str_free(&l->hl);
}

void org_table_wrap_link_init(OrgDocTableWrapLink *l) { memset(l, 0, sizeof *l); }

void org_table_wrap_link_copy(OrgDocTableWrapLink *dst, const OrgDocTableWrapLink *src) {
    *dst = *src;
    dst->target = str_from(V(&src->target));
    dst->hl = str_from(V(&src->hl));
}

void org_table_wrap_line_init(OrgDocTableWrapLine *l) { memset(l, 0, sizeof *l); }

void org_table_wrap_line_free(OrgDocTableWrapLine *l) {
    str_free(&l->text);
    for (size_t k = 0; k < l->links.len; k++) org_table_wrap_link_free(&l->links.items[k]);
    array_free(&l->links);
}

void org_table_wrap_line_copy(OrgDocTableWrapLine *dst, const OrgDocTableWrapLine *src) {
    dst->text = str_from(V(&src->text));
    memset(&dst->links, 0, sizeof dst->links);
    array_reserve(&dst->links, src->links.len);
    for (size_t k = 0; k < src->links.len; k++) org_table_wrap_link_copy(&dst->links.items[dst->links.len++], &src->links.items[k]);
}

void org_table_wrap_lines_free(OrgDocTableWrapLineArray *a) {
    for (size_t i = 0; i < a->len; i++) org_table_wrap_line_free(&a->items[i]);
    array_free(a);
}

void org_table_wrap_run_init(OrgDocTableWrapRun *r) {
    memset(r, 0, sizeof *r);
    r->verbatim = true;
    r->math_baseline = -1.0f;
}

void org_table_wrap_run_free(OrgDocTableWrapRun *r) { str_free(&r->math); }

void org_table_wrap_run_copy(OrgDocTableWrapRun *dst, const OrgDocTableWrapRun *src) {
    *dst = *src;
    dst->math = str_from(V(&src->math));
}

void org_lsp_status_init(OrgLspStatus *st) {
    memset(st, 0, sizeof *st);
    st->state = ORG_LSP_UNSUPPORTED;
}

void org_lsp_status_free(OrgLspStatus *st) {
    str_free(&st->lang);
    str_free(&st->server);
}

void org_lsp_status_copy(OrgLspStatus *dst, const OrgLspStatus *src) {
    *dst = *src;
    dst->lang = str_from(V(&src->lang));
    dst->server = str_from(V(&src->server));
}

OrgDocLspStatus org_lsp_status_view(const OrgLspStatus *st) {
    OrgDocLspStatus v;
    v.state = st->state;
    v.lang = V(&st->lang);
    v.server = V(&st->server);
    v.errors = st->errors;
    v.warnings = st->warnings;
    v.hints = st->hints;
    return v;
}

// Where `link` lands on one wrapped line, appended to `into` with
// `base` (the cell's own offset within the assembled line) added on.
// One chunk per word, so a description of three words comes back as
// three spans separated by the single space the wrap joined them with;
// the caller merges those back together.
/**
 * @brief Appends the spans a cell link occupies on one wrapped line.
 * @param line the wrapped line and its source chunks
 * @param link the link's span in the cell's own text
 * @param base the byte offset the cell's text starts at in the assembled line
 * @param into the span list to append to
 */
static void AppendCellLinkSpans(const OrgCellLine *line, const OrgDocTableCellLink *link, int base,
                                OrgDocTableWrapLinkArray *into) {
    for (size_t k = 0; k < line->chunks.len; k++) {
        const OrgCellChunk *ch = &line->chunks.items[k];
        const int lo = link->start > ch->src ? link->start : ch->src;
        const int hi = link->end < ch->src + ch->len ? link->end : ch->src + ch->len;
        if (hi <= lo) continue;
        OrgDocTableWrapLink w;
        w.col_start = base + ch->out + (lo - ch->src);
        w.col_end = base + ch->out + (hi - ch->src);
        w.target = str_from(V(&link->target));
        w.concealed = link->concealed;
        w.hl = str_from(V(&link->hl));
        w.bold = link->bold;
        w.italic = link->italic;
        w.underline = link->underline;
        w.strike = link->strike;
        array_push(into, w);
    }
}

static int cmp_wrap_link(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const OrgDocTableWrapLink *x = (const OrgDocTableWrapLink *)a, *y = (const OrgDocTableWrapLink *)b;
    return x->col_start < y->col_start ? -1 : (x->col_start > y->col_start ? 1 : 0);
}

// Sorts one line's link spans into column order and joins the ones a
// word break split, so a multi-word description underlines as one run
// instead of a dotted sequence with a gap at every space.
/**
 * @brief Sorts a line's link spans and merges the pieces of a single link back together.
 * @param links the spans to normalize, in place
 */
static void MergeWrapLinks(OrgDocTableWrapLinkArray *links) {
    sort_like_std(links->items, links->len, sizeof *links->items, cmp_wrap_link, NULL);
    size_t kept = 0;
    for (size_t i = 0; i < links->len; i++) {
        OrgDocTableWrapLink *cand = &links->items[i];
        if (kept > 0) {
            OrgDocTableWrapLink *prev = &links->items[kept - 1];
            // `+ 1` is the joining space the wrap put between two words
            // of the same description; anything further apart is a
            // genuine gap and stays one.
            if (sv_eq(V(&prev->target), V(&cand->target)) && prev->concealed == cand->concealed &&
                sv_eq(V(&prev->hl), V(&cand->hl)) && prev->bold == cand->bold && prev->italic == cand->italic &&
                prev->underline == cand->underline && prev->strike == cand->strike &&
                cand->col_start <= prev->col_end + 1) {
                if (cand->col_end > prev->col_end) prev->col_end = cand->col_end;
                org_table_wrap_link_free(cand);
                continue;
            }
        }
        if (kept != i) links->items[kept] = *cand;
        kept++;
    }
    links->len = kept;
}

int org_table_display_width(StrView s) {
    int width = 0;
    for (size_t i = 0; i < s.len; i++) {
        // Every byte that isn't a UTF-8 continuation byte starts a new
        // codepoint, so this counts codepoints without decoding them.
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) width++;
    }
    return width;
}

void org_table_wrap_cell(StrView text, int width, StrList *out) {
    OrgCellLineArray lines = ARRAY_INIT;
    WrapCellTracked(text, width, &lines);
    for (size_t i = 0; i < lines.len; i++) strlist_push(out, V(&lines.items[i].text));
    cell_lines_free(&lines);
}

/** @brief `i` lies inside one of the spans (a link, for emphasis purposes). */
static bool in_link_span(const OrgDocTableCellLinkArray *spans, int i) {
    if (!spans) return false;
    for (size_t k = 0; k < spans->len; k++) {
        if (i >= spans->items[k].start && i < spans->items[k].end) return true;
    }
    return false;
}

static int cmp_cell_link(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const OrgDocTableCellLink *x = (const OrgDocTableCellLink *)a, *y = (const OrgDocTableCellLink *)b;
    return x->start < y->start ? -1 : (x->start > y->start ? 1 : 0);
}

// The second half of org_table_cell_display_text: `text` with its emphasis
// markers stood down (outside the link spans already in `spans`, whose
// positions are moved along), each span recorded with its style.
static void StandDownCellEmphasis(StrView text, const OrgDocCellEmphasisStyle *emphasis,
                                  OrgDocTableCellLinkArray *spans, Str *out) {
    static const char kMarkers[] = "*/_+=~";
    str_clear(out);
    ARRAY(int) removed = ARRAY_INIT;  // byte positions of `text` that `out` leaves out
    OrgDocTableCellLinkArray found = ARRAY_INIT;
    const int n = (int)text.len;
    int i = 0;
    while (i < n) {
        const char c = text.ptr[i];
        const char *m = c ? strchr(kMarkers, c) : NULL;
        if (!m || in_link_span(spans, i)) {
            str_push(out, c);
            ++i;
            continue;
        }
        // Org's own rules (the ones ed_org_highlight_emphasis applies).
        const char pre = char_at(text, i - 1), nxt = char_at(text, i + 1);
        int close = -1;
        if (org_emphasis_pre_ok(pre) && nxt != '\0' && !org_emphasis_border_blank(nxt) && nxt != c) {
            for (int j = i + 1; j < n; ++j) {
                if (text.ptr[j] != c) continue;
                if (in_link_span(spans, j)) break;
                const char prev = char_at(text, j - 1), after = char_at(text, j + 1);
                if (!org_emphasis_border_blank(prev) && prev != c && org_emphasis_post_ok(after)) {
                    close = j;
                    break;
                }
            }
        }
        // (A span may not straddle a link.)
        for (int j = i + 1; close >= 0 && j < close; ++j)
            if (in_link_span(spans, j)) close = -1;
        if (close < 0) {
            str_push(out, c);
            ++i;
            continue;
        }
        OrgDocTableCellLink span;
        memset(&span, 0, sizeof span);
        span.start = (int)out->len;
        str_append(out, sv_sub(text, (size_t)i + 1, (size_t)(close - i - 1)));
        span.end = (int)out->len;
        span.concealed = true;
        const OrgDocCellEmphasisStyle *st = &emphasis[m - kMarkers];
        span.hl = str_from(st->hl);
        span.bold = st->bold;
        span.italic = st->italic;
        span.underline = st->underline;
        span.strike = st->strike;
        array_push(&found, span);
        array_push(&removed, i);
        array_push(&removed, close);
        i = close + 1;
    }
    if (spans) {
        // The links' positions, less the markers stood down before them.
        for (size_t k = 0; k < spans->len; k++) {
            OrgDocTableCellLink *l = &spans->items[k];
            int before_start = 0, before_end = 0;
            for (size_t r = 0; r < removed.len; r++) {
                if (removed.items[r] < l->start) ++before_start;
                if (removed.items[r] < l->end) ++before_end;
            }
            l->start -= before_start;
            l->end -= before_end;
        }
        for (size_t k = 0; k < found.len; k++) array_push(spans, found.items[k]);
        array_free(&found);
        sort_like_std(spans->items, spans->len, sizeof *spans->items, cmp_cell_link, NULL);
    } else {
        org_table_cell_links_free(&found);
    }
    array_free(&removed);
}

void org_table_cell_display_text(StrView cell, bool conceal, OrgDocTableCellLinkArray *links,
                                 const OrgDocCellEmphasisStyle *emphasis, Str *result) {
    if (links) org_table_cell_links_free(links);
    str_clear(result);
    OrgDocLinkSpanArray spans = ARRAY_INIT;
    org_scan_link_spans(cell, &spans);
    if (spans.len == 0) {
        if (conceal && emphasis) StandDownCellEmphasis(cell, emphasis, links, result);
        else str_append(result, cell);
        org_link_spans_free(&spans);
        return;
    }
    Str out = STR_INIT;
    size_t pos = 0;
    for (size_t k = 0; k < spans.len; k++) {
        const OrgDocLinkSpan *sp = &spans.items[k];
        size_t a = (size_t)(sp->col_start > 0 ? sp->col_start : 0);
        size_t b = (size_t)(sp->col_end > 0 ? sp->col_end : 0);
        if (a > cell.len) a = cell.len;
        if (b > cell.len) b = cell.len;
        // org_scan_link_spans hands them back in column order and never
        // overlapping, so a span that walks backwards can only be a
        // clamped, degenerate one -- skipped rather than allowed to
        // scramble the output.
        if (b <= a || a < pos) continue;
        str_append(&out, sv_sub(cell, pos, a - pos));
        // A bare URL's own `display` is the URL itself, so this stands
        // only bracket links down -- and only while concealment is on,
        // since with it off the renderer shows the markup and the
        // columns have to be budgeted for it.
        const bool concealed = conceal && sp->bracketed;
        const StrView shown = concealed ? V(&sp->display) : sv_sub(cell, a, b - a);
        if (links && shown.len) {
            OrgDocTableCellLink link;
            memset(&link, 0, sizeof link);
            link.start = (int)out.len;
            link.end = (int)(out.len + shown.len);
            link.target = str_from(V(&sp->target));
            link.concealed = concealed;
            array_push(links, link);
        }
        str_append(&out, shown);
        pos = b;
    }
    str_append(&out, sv_tail(cell, pos));
    if (conceal && emphasis) StandDownCellEmphasis(V(&out), emphasis, links, result);
    else str_append(result, V(&out));
    str_free(&out);
    org_link_spans_free(&spans);
}

void org_table_cells_free(OrgDocTableCells *r) {
    strlist_free(&r->cells);
    for (size_t i = 0; i < r->links.len; i++) org_table_cell_links_free(&r->links.items[i]);
    array_free(&r->links);
}

void org_table_wrap_pos_lists_free(OrgDocTableWrapPosLists *p) {
    for (size_t i = 0; i < p->len; i++) array_free(&p->items[i]);
    array_free(p);
}

void org_layout_table_row(const OrgDocTableCells *r, const int *widths, size_t cols, int indent,
                          OrgDocTableWrapLineArray *out, OrgDocTableWrapPosLists *cell_pos) {
    if (cell_pos) {
        org_table_wrap_pos_lists_free(cell_pos);
        (void)array_push_zeroed(cell_pos, cols);
    }
    Str lead = STR_INIT;
    for (int k = 0; k < indent; k++) str_push(&lead, ' ');
    if (r->is_sep) {
        OrgDocTableWrapLine line;
        memset(&line, 0, sizeof line);
        str_append(&line.text, V(&lead));
        str_push(&line.text, '|');
        for (size_t c = 0; c < cols; c++) {
            if (c > 0) str_push(&line.text, '+');
            for (int k = 0; k < widths[c] + 2; k++) str_push(&line.text, '-');
        }
        str_push(&line.text, '|');
        array_push(out, line);
        str_free(&lead);
        return;
    }
    // Wrap every cell first: the row draws as however many lines its
    // tallest cell needs, with the shorter cells blank underneath.
    OrgCellLineArray *cell_lines = (OrgCellLineArray *)calloc(cols ? cols : 1, sizeof *cell_lines);
    size_t height = 1;
    for (size_t c = 0; c < cols; c++) {
        const StrView txt = c < r->cells.len ? V(&r->cells.items[c]) : sv_make("", 0);
        WrapCellTracked(txt, widths[c], &cell_lines[c]);
        if (cell_lines[c].len > height) height = cell_lines[c].len;
    }
    // Where each cell's text starts in the assembled lines (the same on
    // every line: every cell before it is padded to its width).
    int *cell_base = (int *)calloc(cols ? cols : 1, sizeof *cell_base);
    for (size_t l = 0; l < height; l++) {
        OrgDocTableWrapLine line;
        memset(&line, 0, sizeof line);
        str_append(&line.text, V(&lead));
        str_push(&line.text, '|');
        for (size_t c = 0; c < cols; c++) {
            if (c > 0) str_push(&line.text, '|');
            str_push(&line.text, ' ');
            // Where this cell's text starts in the assembled line,
            // which is what a link span inside it has to be offset
            // by to come out in the line's own columns.
            const int base = (int)line.text.len;
            if (l == 0) cell_base[c] = base;
            if (l < cell_lines[c].len) {
                const OrgCellLine *cl = &cell_lines[c].items[l];
                if (c < r->links.len) {
                    const OrgDocTableCellLinkArray *cell_links = &r->links.items[c];
                    for (size_t k = 0; k < cell_links->len; k++) {
                        AppendCellLinkSpans(cl, &cell_links->items[k], base, &line.links);
                    }
                }
                OrgPadCols(V(&cl->text), widths[c], &line.text);
            } else {
                OrgPadCols(sv_make("", 0), widths[c], &line.text);
            }
            str_push(&line.text, ' ');
        }
        str_push(&line.text, '|');
        MergeWrapLinks(&line.links);
        array_push(out, line);
    }
    if (cell_pos) {
        for (size_t c = 0; c < cols; c++) {
            const size_t txt_len = c < r->cells.len ? r->cells.items[c].len : 0;
            OrgDocTableWrapPosList *pos = &cell_pos->items[c];
            // A byte the wrap dropped (a space it broke on, or one of a
            // collapsed run) sits just past the word before it.
            OrgTableWrapPos at;
            at.line = 0;
            at.col = cell_base[c];
            array_resize(pos, txt_len + 1);
            for (size_t b = 0; b < pos->len; b++) pos->items[b] = at;
            size_t next = 0;
            for (size_t l = 0; l < cell_lines[c].len; l++) {
                const OrgCellLine *cl = &cell_lines[c].items[l];
                for (size_t q = 0; q < cl->chunks.len; q++) {
                    const OrgCellChunk *ch = &cl->chunks.items[q];
                    for (size_t b = next; b < (size_t)ch->src && b < pos->len; b++) pos->items[b] = at;
                    for (int k = 0; k < ch->len && (size_t)(ch->src + k) < pos->len; k++) {
                        pos->items[ch->src + k].line = (int)l;
                        pos->items[ch->src + k].col = cell_base[c] + ch->out + k;
                    }
                    at.line = (int)l;
                    at.col = cell_base[c] + ch->out + ch->len;
                    next = (size_t)(ch->src + ch->len);
                }
            }
            for (size_t b = next; b < pos->len; b++) pos->items[b] = at;
        }
    }
    for (size_t c = 0; c < cols; c++) cell_lines_free(&cell_lines[c]);
    free(cell_lines);
    free(cell_base);
    str_free(&lead);
}

void org_table_wrap_plan_free(OrgDocTableWrapPlan *plan) {
    array_free(&plan->col_widths);
    for (size_t i = 0; i < plan->rows.len; i++) org_table_wrap_lines_free(&plan->rows.items[i]);
    array_free(&plan->rows);
    plan->wrapped = false;
}

static int sum_ints(const int *v, size_t n) {
    int t = 0;
    for (size_t i = 0; i < n; i++) t += v[i];
    return t;
}

void org_plan_table_wrap(const OrgDocTableCells *rows, size_t nrows, int budget, int indent,
                         OrgDocTableWrapPlan *plan) {
    org_table_wrap_plan_free(plan);
    size_t cols = 0;
    for (size_t ri = 0; ri < nrows; ri++) {
        if (!rows[ri].is_sep && rows[ri].cells.len > cols) cols = rows[ri].cells.len;
    }
    if (cols == 0) return;

    // Natural width: the widest cell in each column, i.e. exactly the
    // widths :MepOrgTableAlign would write into the file.
    int *natural = (int *)calloc(cols, sizeof *natural);
    for (size_t ri = 0; ri < nrows; ri++) {
        if (rows[ri].is_sep) continue;
        for (size_t c = 0; c < rows[ri].cells.len; c++) {
            const int w = org_table_display_width(V(&rows[ri].cells.items[c]));
            if (w > natural[c]) natural[c] = w;
        }
    }

    // Every row spends `indent` columns of leading whitespace, one column
    // per `|` (cols + 1 of them) and two spaces of padding per cell, so
    // only what's left is available to the cell text itself.
    const int chrome = indent + (int)cols + 1 + 2 * (int)cols;
    const int avail = budget - chrome;
    const int natural_total = sum_ints(natural, cols);

    int *widths = (int *)malloc(cols * sizeof *widths);
    memcpy(widths, natural, cols * sizeof *widths);
    if (avail > 0 && natural_total > avail) {
        plan->wrapped = true;
        // Water-filling: columns that already fit an equal share of the
        // budget keep their natural width and leave the rest of the
        // budget to the columns that don't, repeated until no column
        // fits its share. The remainder is then split between the
        // over-wide columns in proportion to how much text they hold.
        bool *fixed = (bool *)calloc(cols, sizeof *fixed);
        int remaining = avail;
        size_t unfixed = cols;
        bool progress = true;
        while (progress && unfixed > 0) {
            progress = false;
            const int fair = remaining / (int)unfixed;
            for (size_t c = 0; c < cols; c++) {
                if (fixed[c] || natural[c] > fair) continue;
                fixed[c] = true;
                widths[c] = natural[c];
                remaining -= natural[c];
                unfixed--;
                progress = true;
            }
            if (unfixed == 0) break;
        }
        if (unfixed > 0) {
            int share_total = 0;
            for (size_t c = 0; c < cols; c++) {
                if (!fixed[c]) share_total += natural[c];
            }
            for (size_t c = 0; c < cols; c++) {
                if (fixed[c]) continue;
                const int share = share_total > 0 ? (int)((long long)remaining * natural[c] / share_total)
                                                  : remaining / (int)unfixed;
                const int floor_w = natural[c] < ORG_TABLE_MIN_COL_WIDTH ? natural[c] : ORG_TABLE_MIN_COL_WIDTH;
                widths[c] = floor_w > share ? floor_w : share;
            }
        }
        free(fixed);
        // The proportional split floors, and the minimum-width clamp can
        // push back over the budget, so settle the difference a column at
        // a time: shave the widest column while over, and feed the column
        // furthest short of its own content while under.
        while (sum_ints(widths, cols) > avail) {
            size_t pick = cols;
            for (size_t c = 0; c < cols; c++) {
                if (widths[c] > 1 && (pick == cols || widths[c] > widths[pick])) pick = c;
            }
            if (pick == cols) break;
            widths[pick]--;
        }
        while (sum_ints(widths, cols) < avail) {
            size_t pick = cols;
            for (size_t c = 0; c < cols; c++) {
                if (widths[c] >= natural[c]) continue;
                if (pick == cols || natural[c] - widths[c] > natural[pick] - widths[pick]) pick = c;
            }
            if (pick == cols) break;
            widths[pick]++;
        }
    }
    for (size_t c = 0; c < cols; c++) {
        if (widths[c] < 1) widths[c] = 1;
        array_push(&plan->col_widths, widths[c]);
    }

    for (size_t ri = 0; ri < nrows; ri++) {
        OrgDocTableWrapLineArray lines = ARRAY_INIT;
        org_layout_table_row(&rows[ri], widths, cols, indent, &lines, NULL);
        array_push(&plan->rows, lines);
    }
    free(natural);
    free(widths);
}

// --- Org inline images: the drawn figure's geometry (org_doc.h) -------

void org_image_layout_for(int px_w, int px_h, float char_width, float line_height, int avail_cols, int text_cols,
                          OrgImageLayout *out) {
    out->width = 0.0f;
    out->height = 0.0f;
    out->offset_x = 0.0f;
    out->slots = 1;
    if (char_width <= 0.0f) char_width = 1.0f;
    if (line_height <= 0.0f) line_height = 1.0f;
    // `:set textwidth=0` (wrapping off) still needs a measure to lay a
    // figure out against; org's own conventional 80 is it.
    if (text_cols <= 0) text_cols = ORG_IMAGE_LINE_WIDTH_CHARS;
    // A pane that hasn't reported its width yet (Pane::text_cols is 0
    // until first drawn) is measured as if it were exactly as wide as
    // the text column -- the ordinary case, and the one that makes the
    // very first frame agree with every later one.
    if (avail_cols <= 0) avail_cols = text_cols;

    // The column the figure is centered in: the text width, or the pane
    // if that is narrower.
    const float box_w = (float)(avail_cols < text_cols ? avail_cols : text_cols) * char_width;
    // ...and the widest it may be drawn within that column.
    const float a = (float)avail_cols, b = (float)text_cols * ORG_IMAGE_WIDTH_FRACTION;
    const float target_cols = b < a ? b : a;
    const float target_w = target_cols * char_width;

    if (px_w <= 0 || px_h <= 0) {
        out->width = target_w;
        out->slots = ORG_IMAGE_UNKNOWN_SLOTS;
        out->height = (float)out->slots * line_height;
        const float off = (box_w - out->width) * 0.5f;
        out->offset_x = 0.0f < off ? off : 0.0f;
        return;
    }

    // Downscale to the target width, but never *up*: past its native
    // size an image only gets blurrier, and a small figure sitting at
    // its own size reads as deliberate rather than broken.
    const float fit = target_w / (float)px_w;
    float scale = fit < 1.0f ? fit : 1.0f;
    // A portrait tall enough to run past the height ceiling shrinks the
    // rest of the way instead of being cropped or letterboxed.
    const float tall = (float)ORG_IMAGE_MAX_SLOTS * line_height / (float)px_h;
    scale = tall < scale ? tall : scale;

    out->width = (float)px_w * scale;
    out->height = (float)px_h * scale;
    // Round the reserved height up to whole line-heights -- the row grid
    // is the only granularity a slot count has. The epsilon keeps an
    // image whose height lands exactly on a multiple (the scaled-to-the-
    // ceiling case above, most visibly) from tipping into one extra,
    // empty, slot on a float hair.
    const float rows = out->height / line_height;
    const int slots = (int)ceilf(rows - 0.001f);
    out->slots = slots > 1 ? slots : 1;
    const float off = (box_w - out->width) * 0.5f;
    out->offset_x = 0.0f < off ? off : 0.0f;
}

// --- Per-src-block language-server status (<leader>ots) ---

/**
 * @brief Appends a count with a singular/plural noun ("1 error", "2 errors").
 * @param n The count.
 * @param noun The singular noun; an "s" is appended for any other count.
 * @param out Appended with the phrase.
 */
static void CountPhrase(int n, const char *noun, Str *out) {
    str_appendf(out, "%d %s", n, noun);
    if (n != 1) str_push(out, 's');
}

void org_format_lsp_status(const OrgDocLspStatus *st, Str *out) {
    str_clear(out);
    // A block with nothing to attach says why in plain words rather than
    // naming a server that doesn't exist. The language is only worth
    // repeating here in the case the title bar can't already show it --
    // a block with no language tag at all has an "src" chip up there and
    // nothing else, so "no language set" is the whole answer.
    if (st->state == ORG_LSP_UNSUPPORTED || st->server.len == 0) {
        if (st->lang.len == 0) {
            str_append_cstr(out, "LSP: no language set");
            return;
        }
        str_append_cstr(out, "LSP: no server for ");
        str_append(out, st->lang);
        return;
    }
    // Everywhere else the language is already on the card's title bar, so
    // the line leads with the one thing that bar doesn't carry: which
    // server, and what it is doing.
    str_append(out, st->server);
    str_append_cstr(out, ": ");
    switch (st->state) {
        case ORG_LSP_IDLE:
            // Not "off": the bridge attaches the first time an LSP
            // feature actually runs inside the block (hover, completion,
            // goto-definition -- mep_polyglot_context_at_cursor's callers),
            // and saying so is the difference between an idle block and a
            // broken one.
            str_append_cstr(out, "idle (attaches on first use)");
            return;
        case ORG_LSP_STARTING:
            str_append_cstr(out, "starting...");
            return;
        case ORG_LSP_EXITED:
            str_append_cstr(out, "not running");
            return;
        case ORG_LSP_READY:
        case ORG_LSP_UNSUPPORTED:
        default:
            break;
    }
    str_append_cstr(out, "ready");
    if (st->errors <= 0 && st->warnings <= 0 && st->hints <= 0) {
        str_append_cstr(out, ", no diagnostics");
        return;
    }
    str_append_cstr(out, ", ");
    bool first = true;
    if (st->errors > 0) {
        CountPhrase(st->errors, "error", out);
        first = false;
    }
    if (st->warnings > 0) {
        if (!first) str_append_cstr(out, ", ");
        CountPhrase(st->warnings, "warning", out);
        first = false;
    }
    if (st->hints > 0) {
        if (!first) str_append_cstr(out, ", ");
        CountPhrase(st->hints, "hint", out);
    }
}

OrgDocLspStatusTone org_lsp_status_tone_of(const OrgDocLspStatus *st) {
    // Counts first: what the server found matters more than the fact that
    // it is running, and a block whose code is broken should read as
    // broken even though its client is perfectly healthy.
    if (st->errors > 0) return ORG_LSP_TONE_ERROR;
    if (st->warnings > 0) return ORG_LSP_TONE_WARN;
    // A client that was started and is gone is a real fault (a crashed
    // server, a failed spawn) -- unlike ORG_LSP_IDLE, which is the normal
    // resting state of a block the cursor hasn't visited.
    if (st->state == ORG_LSP_EXITED) return ORG_LSP_TONE_WARN;
    if (st->state == ORG_LSP_READY) return ORG_LSP_TONE_OK;
    return ORG_LSP_TONE_MUTED;
}

OrgDocLspState org_lsp_state_from_name(StrView name) {
    if (eq_lit(name, "idle")) return ORG_LSP_IDLE;
    if (eq_lit(name, "starting")) return ORG_LSP_STARTING;
    if (eq_lit(name, "ready")) return ORG_LSP_READY;
    if (eq_lit(name, "exited")) return ORG_LSP_EXITED;
    return ORG_LSP_UNSUPPORTED;
}

OrgDocBlockPlay org_block_play_for(const OrgDocBlockPlayInput *in) {
    // Only src blocks run, and only once their closer exists: a block
    // still being typed has no body for ed_org_src_block_at to find, so
    // a button on it could only ever produce "Not in a src block".
    if (!in->is_src || !in->closed) return ORG_BLOCK_PLAY_HIDDEN;
    if (in->lang.len == 0) return ORG_BLOCK_PLAY_DISABLED;
    // Exactly the two values mep.org_babel_execute itself refuses, spelled
    // the same way (lowercase, no trimming beyond the header parse) -- the
    // button's job is to predict that path's answer, so matching it
    // loosely here would only let the two disagree.
    if (eq_lit(in->eval_arg, "no") || eq_lit(in->eval_arg, "never")) return ORG_BLOCK_PLAY_DISABLED;
    return ORG_BLOCK_PLAY_READY;
}

void org_block_play_hint(const OrgDocBlockPlayInput *in, Str *out) {
    str_clear(out);
    switch (org_block_play_for(in)) {
        case ORG_BLOCK_PLAY_HIDDEN:
            return;
        case ORG_BLOCK_PLAY_DISABLED:
            // Which of the two reasons it is: the `:eval` gate is a
            // deliberate choice someone made about this block, and saying
            // so is the difference between "you told me not to" and "I
            // can't tell what this is".
            if (in->lang.len == 0) {
                str_append_cstr(out, "No language on this block -- nothing to run");
                return;
            }
            str_append_cstr(out, "Blocked by :eval ");
            str_append(out, in->eval_arg);
            return;
        case ORG_BLOCK_PLAY_READY:
        default:
            break;
    }
    str_append_cstr(out, "Run this ");
    str_append(out, in->lang);
    str_append_cstr(out, " block (C-c C-c)");
}

// --- Block settings (the card's gear button) ------------------------------

/**
 * @brief Splits a string on runs of ASCII whitespace.
 * @param s the string to split
 * @param out appended with its whitespace-separated words, in order, with no empty entries
 */
static void SplitWords(StrView s, StrList *out) {
    size_t i = 0;
    while (i < s.len) {
        while (i < s.len && isspace((unsigned char)s.ptr[i])) i++;
        size_t start = i;
        while (i < s.len && !isspace((unsigned char)s.ptr[i])) i++;
        if (i > start) strlist_push(out, sv_sub(s, start, i - start));
    }
}

static bool key_char(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }

// Where a header line's `:key value` arguments may start: just past
// `#+HEADER:`/`#+HEADERS:`, or past the `#+begin_<word>` token. Anything
// between that point and the first token-boundary colon -- a language
// tag, a `-n` switch, an export backend -- is left alone by every
// rewrite below, which is what keeps them from being mistaken for
// arguments. Returns SV_NPOS for a line that is neither.
/**
 * @brief Locates where a block header line's `:key` arguments may begin.
 * @param line the `#+begin_...` or `#+HEADER:` line
 * @return the index just past the line's introducing token, or SV_NPOS when the line is neither form
 */
static size_t HeaderArgRegionStart(StrView line) {
    size_t i = 0;
    while (i < line.len && isspace((unsigned char)line.ptr[i])) i++;
    if (i + 2 > line.len || line.ptr[i] != '#' || line.ptr[i + 1] != '+') return SV_NPOS;
    size_t word_start = i + 2;
    size_t j = word_start;
    while (j < line.len && key_char(line.ptr[j])) j++;
    const StrView word = sv_sub(line, word_start, j - word_start);
    if (lower_eq(word, "header") || lower_eq(word, "headers")) {
        // `#+HEADER:` -- the colon is part of the keyword, not the start
        // of an argument, so the region opens after it.
        return j < line.len && line.ptr[j] == ':' ? j + 1 : SV_NPOS;
    }
    if (lower_starts(word, "begin_")) return j;
    return SV_NPOS;
}

// One `:key value` argument's span inside a line: `begin` is its colon,
// `end` the first character of the next argument (or the end of the
// line), so the span carries any whitespace that separated the two --
// which is what makes a removal collapse cleanly.
typedef struct HeaderArgSpan {
    bool found;
    size_t begin;
    size_t end;
} HeaderArgSpan;

/** @brief Index of the colon that starts the next argument at/after `j` (quotes respected), or s.len. */
static size_t ArgValueEnd(StrView s, size_t j) {
    char quote = 0;
    while (j < s.len) {
        const char c = s.ptr[j];
        if (quote != 0) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == ':' && j > 0 && isspace((unsigned char)s.ptr[j - 1])) {
            break;
        }
        j++;
    }
    return j;
}

// The value-scanning rule is editor_org_parse_header_args' own (editor_org_cards.c): a
// value runs to the next colon that starts a token outside quotes, so
// neither a `https://` inside a value nor a `:` inside `"a: b"` ends it
// early.
/**
 * @brief Finds one header argument's span in a line.
 * @param line the line to scan
 * @param key the key to find, matched without regard to case
 * @return the span of `:key value` including its trailing separator, or not-found
 */
static HeaderArgSpan FindHeaderArg(StrView line, StrView key) {
    HeaderArgSpan span = {false, 0, 0};
    const size_t region = HeaderArgRegionStart(line);
    if (region == SV_NPOS) return span;
    Str want = LowerAscii(key);
    Str found_key = STR_INIT;
    size_t i = region;
    while (i < line.len) {
        while (i < line.len && !(line.ptr[i] == ':' && i > 0 && isspace((unsigned char)line.ptr[i - 1]))) i++;
        if (i >= line.len) break;
        const size_t colon = i;
        size_t k = colon + 1;
        while (k < line.len && key_char(line.ptr[k])) k++;
        LowerAsciiInto(sv_sub(line, colon + 1, k - colon - 1), &found_key);
        // Walk to the start of the next argument, which is where this
        // one's value ends.
        const size_t j = ArgValueEnd(line, k);
        if (found_key.len && sv_eq(V(&found_key), V(&want))) {
            span.found = true;
            span.begin = colon;
            span.end = j;
            break;
        }
        i = j;
    }
    str_free(&want);
    str_free(&found_key);
    return span;
}

// Everything before the first `:key` argument and after the
// `#+begin_<word>` token: where org reads `-n`/`+n`/`-r`/`-k` from.
/**
 * @brief Locates a `#+begin_...` line's switch region.
 * @param line the line to scan
 * @param begin receives the region's first index
 * @param end receives the region's end (the first argument's colon, or the line's end)
 * @return true when the line is a `#+begin_...` line, false otherwise
 */
static bool BlockSwitchRegion(StrView line, size_t *begin, size_t *end) {
    const size_t region = HeaderArgRegionStart(line);
    if (region == SV_NPOS) return false;
    // A `#+HEADER:` line carries arguments only: its switch region would
    // be the empty span right after the keyword, and a switch written
    // there means nothing to org.
    if (region > 0 && line.ptr[region - 1] == ':') return false;
    size_t i = region;
    size_t stop = line.len;
    while (i < line.len) {
        if (line.ptr[i] == ':' && i > 0 && isspace((unsigned char)line.ptr[i - 1])) {
            stop = i;
            break;
        }
        i++;
    }
    *begin = region;
    *end = stop;
    return true;
}

bool org_block_has_settings(StrView block_kind) {
    // The two kinds org actually reads options from: `src` takes the
    // whole header-argument vocabulary, `example` takes the same line
    // switches `src` does. A `quote`/`verse`/`center`/`export` block has
    // nothing to set, so it gets a card but no gear.
    return eq_lit(block_kind, "src") || eq_lit(block_kind, "example");
}

const char *org_results_facet_of(StrView word) {
    Str w = LowerAscii(word);
    const StrView v = V(&w);
    const char *facet = "";
    if (eq_lit(v, "value") || eq_lit(v, "output")) {
        facet = "collection";
    } else if (eq_lit(v, "table") || eq_lit(v, "vector") || eq_lit(v, "list") || eq_lit(v, "scalar") ||
               eq_lit(v, "verbatim") || eq_lit(v, "file")) {
        facet = "type";
    } else if (eq_lit(v, "raw") || eq_lit(v, "org") || eq_lit(v, "html") || eq_lit(v, "latex") || eq_lit(v, "code") ||
               eq_lit(v, "pp") || eq_lit(v, "drawer") || eq_lit(v, "link") || eq_lit(v, "graphics")) {
        facet = "format";
    } else if (eq_lit(v, "replace") || eq_lit(v, "silent") || eq_lit(v, "append") || eq_lit(v, "prepend") ||
               eq_lit(v, "none")) {
        facet = "handling";
    }
    str_free(&w);
    return facet;
}

void org_results_facet_value(StrView results, StrView facet, Str *out) {
    str_clear(out);
    StrList words = STRLIST_INIT;
    SplitWords(results, &words);
    for (size_t k = 0; k < words.len; k++) {
        if (sv_eq(sv_from_cstr(org_results_facet_of(V(&words.items[k]))), facet)) {
            LowerAsciiInto(V(&words.items[k]), out);
            break;
        }
    }
    strlist_free(&words);
}

void org_results_with_facet(StrView results, StrView facet, StrView word, Str *out) {
    str_clear(out);
    StrList words = STRLIST_INIT;
    SplitWords(results, &words);
    bool replaced = false;
    for (size_t k = 0; k < words.len; k++) {
        const StrView existing = V(&words.items[k]);
        StrView keep;
        if (!sv_eq(sv_from_cstr(org_results_facet_of(existing)), facet)) {
            // A word from another facet -- or one org doesn't know, which
            // is kept rather than silently dropped: this rewrite owns one
            // facet, not the whole value.
            keep = existing;
        } else {
            if (replaced || word.len == 0) continue;
            keep = word;
            replaced = true;
        }
        if (out->len) str_push(out, ' ');
        str_append(out, keep);
    }
    if (!replaced && word.len) {
        if (out->len) str_push(out, ' ');
        str_append(out, word);
    }
    strlist_free(&words);
}

bool org_settings_filter_match(StrView haystack, StrView needle) {
    if (needle.len == 0) return true;
    if (needle.len > haystack.len) return false;
    for (size_t i = 0; i + needle.len <= haystack.len; i++) {
        size_t j = 0;
        // Folds one byte to lower case, ASCII only (tolower in the C locale).
        while (j < needle.len && (char)tolower((unsigned char)haystack.ptr[i + j]) ==
                                     (char)tolower((unsigned char)needle.ptr[j]))
            j++;
        if (j == needle.len) return true;
    }
    return false;
}

void org_quote_header_arg_value(StrView value, Str *out) {
    str_clear(out);
    if (value.len == 0) return;
    if (value.len >= 2 && value.ptr[0] == '"' && value.ptr[value.len - 1] == '"') {
        str_append(out, value);
        return;
    }
    // The only thing that actually breaks a value is a colon at a token
    // boundary, which the reparse would read as the next argument
    // starting. Spaces alone are fine (`:file my plot.png` is one value
    // to org), and quoting them anyway would corrupt the multi-word
    // values that must stay unquoted -- `:results output table`.
    bool needs = value.ptr[0] == ':';
    for (size_t i = 1; i < value.len && !needs; i++) {
        if (value.ptr[i] == ':' && isspace((unsigned char)value.ptr[i - 1])) needs = true;
    }
    if (needs) str_push(out, '"');
    str_append(out, value);
    if (needs) str_push(out, '"');
}

void org_format_header_arg_number(double v, Str *out) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%.6g", v);
    str_set(out, sv_from_cstr(buf));
}

void org_step_header_arg_number(const OrgDocHeaderArgSpec *spec, StrView value, int direction, Str *out) {
    double current = spec->default_value;
    bool have = false;
    if (value.len) {
        Str copy = str_from(value);
        const char *begin = str_cstr(&copy);
        char *stop = NULL;
        const double parsed = strtod(begin, &stop);
        // Only a value that is *entirely* a number is stepped from;
        // anything else (a `:width (fig-width)` elisp form, a typo) is
        // treated as unset, so the first press writes a number rather
        // than mangling whatever was there.
        if (stop != NULL && (size_t)(stop - begin) == value.len) {
            current = parsed;
            have = true;
        }
        str_free(&copy);
    }
    // An unset option's first press lands on the default rather than a
    // step away from it: the default is the value someone reaching for
    // this option most likely wants, and one more press moves off it.
    double next = have ? current + (double)direction * spec->step : spec->default_value;
    if (next < spec->min_value) next = spec->min_value;
    if (next > spec->max_value) next = spec->max_value;
    org_format_header_arg_number(next, out);
}

void org_set_header_arg_on_line(StrView line, StrView key, StrView value, Str *out) {
    str_clear(out);
    if (key.len == 0 || HeaderArgRegionStart(line) == SV_NPOS) {
        str_append(out, line);
        return;
    }
    const HeaderArgSpan span = FindHeaderArg(line, key);
    if (span.found) {
        Str tmp = str_from(sv_sub(line, 0, span.begin));
        if (value.len) {
            str_push(&tmp, ':');
            str_append(&tmp, key);
            str_push(&tmp, ' ');
            str_append(&tmp, value);
            // The span swallowed the separator before the next argument,
            // so put one back when there is one.
            if (span.end < line.len) str_push(&tmp, ' ');
        }
        str_append(&tmp, sv_tail(line, span.end));
        // Removing the last argument leaves the separator that preceded
        // it dangling.
        str_append(out, RTrim(V(&tmp)));
        str_free(&tmp);
        return;
    }
    if (value.len == 0) {  // nothing to remove
        str_append(out, line);
        return;
    }
    str_append(out, RTrim(line));
    str_append_cstr(out, " :");
    str_append(out, key);
    str_push(out, ' ');
    str_append(out, value);
}

bool org_block_line_has_switch(StrView line, StrView sw) {
    size_t begin = 0, end = 0;
    if (!BlockSwitchRegion(line, &begin, &end)) return false;
    StrList words = STRLIST_INIT;
    SplitWords(sv_sub(line, begin, end - begin), &words);
    bool has = false;
    for (size_t k = 0; k < words.len && !has; k++) has = sv_eq(V(&words.items[k]), sw);
    strlist_free(&words);
    return has;
}

void org_set_block_switch_on_line(StrView line, StrView sw, bool on, Str *out) {
    str_clear(out);
    size_t begin = 0, end = 0;
    if (sw.len == 0 || !BlockSwitchRegion(line, &begin, &end)) {
        str_append(out, line);
        return;
    }
    const bool has = org_block_line_has_switch(line, sw);
    if (on == has) {
        str_append(out, line);
        return;
    }
    if (on) {
        // Appended at the tail of the switch region, so it lands after
        // the language tag (which lives in that same region) and before
        // the first `:key` -- exactly where org looks for it.
        if (end >= line.len) {
            str_append(out, RTrim(line));
            str_push(out, ' ');
            str_append(out, sw);
            return;
        }
        str_append(out, sv_sub(line, 0, end));
        str_append(out, sw);
        str_push(out, ' ');
        str_append(out, sv_tail(line, end));
        return;
    }
    // Remove it plus one adjacent separator, preferring the one after it
    // so the switches before it keep their spacing.
    size_t i = begin;
    while (i < end) {
        while (i < end && isspace((unsigned char)line.ptr[i])) i++;
        size_t start = i;
        while (i < end && !isspace((unsigned char)line.ptr[i])) i++;
        if (!sv_eq(sv_sub(line, start, i - start), sw)) continue;
        size_t cut_from = start, cut_to = i;
        if (cut_to < line.len && isspace((unsigned char)line.ptr[cut_to])) {
            cut_to++;
        } else if (cut_from > 0 && isspace((unsigned char)line.ptr[cut_from - 1])) {
            cut_from--;
        }
        Str tmp = str_from(sv_sub(line, 0, cut_from));
        str_append(&tmp, sv_tail(line, cut_to));
        str_append(out, RTrim(V(&tmp)));
        str_free(&tmp);
        return;
    }
    str_append(out, line);
}

void org_header_arg_spec_init(OrgDocHeaderArgSpec *spec) {
    memset(spec, 0, sizeof *spec);
    spec->kind = ORG_HEADER_ARG_TEXT;
    spec->step = 1.0;
}

void org_header_arg_spec_free(OrgDocHeaderArgSpec *spec) {
    str_free(&spec->section);
    str_free(&spec->key);
    str_free(&spec->label);
    strlist_free(&spec->choices);
    str_free(&spec->facet);
    str_free(&spec->hint);
    strlist_free(&spec->choice_labels);
    strlist_free(&spec->choice_groups);
}

static void org_header_arg_strlist_copy(StrList *dst, const StrList *src) {
    for (size_t i = 0; i < src->len; i++) strlist_push(dst, str_view(&src->items[i]));
}

void org_header_arg_spec_copy(OrgDocHeaderArgSpec *dst, const OrgDocHeaderArgSpec *src) {
    org_header_arg_spec_init(dst);
    str_set(&dst->section, str_view(&src->section));
    str_set(&dst->key, str_view(&src->key));
    str_set(&dst->label, str_view(&src->label));
    dst->kind = src->kind;
    org_header_arg_strlist_copy(&dst->choices, &src->choices);
    dst->min_value = src->min_value;
    dst->max_value = src->max_value;
    dst->step = src->step;
    dst->default_value = src->default_value;
    str_set(&dst->facet, str_view(&src->facet));
    str_set(&dst->hint, str_view(&src->hint));
    dst->list_popup = src->list_popup;
    org_header_arg_strlist_copy(&dst->choice_labels, &src->choice_labels);
    org_header_arg_strlist_copy(&dst->choice_groups, &src->choice_groups);
    dst->live_preview = src->live_preview;
    dst->allow_custom = src->allow_custom;
    dst->wide_text = src->wide_text;
}

void org_header_arg_specs_free(OrgDocHeaderArgSpecArray *specs) {
    for (size_t i = 0; i < specs->len; i++) org_header_arg_spec_free(&specs->items[i]);
    array_free(specs);
}

/** @brief Appends a NULL-terminated list of literals to `l`. */
static void push_all(StrList *l, const char *const *words) {
    for (; *words; words++) strlist_push_cstr(l, *words);
}

/** @brief A spec with section/key/label/kind/hint filled in. */
static OrgDocHeaderArgSpec NewSpec(const char *section, const char *key, const char *label_prefix, const char *label,
                                   OrgDocHeaderArgKind kind, const char *hint) {
    OrgDocHeaderArgSpec spec;
    org_header_arg_spec_init(&spec);
    spec.section = str_from_cstr(section);
    spec.key = str_from_cstr(key);
    spec.label = str_from_cstr(label_prefix);
    str_append_cstr(&spec.label, label);
    spec.kind = kind;
    spec.hint = str_from_cstr(hint);
    return spec;
}

/**
 * @brief Appends one choice-valued option to a spec list.
 * @param out the list being built
 * @param section section heading for this row, "" to continue the previous section
 * @param key the header-arg key without its colon
 * @param label the row's label
 * @param choices the values offered, "" first for "not set" (NULL-terminated)
 * @param hint the one-line explanation shown under the list
 */
static void AddChoice(OrgDocHeaderArgSpecArray *out, const char *section, const char *key, const char *label,
                      const char *const *choices, const char *hint) {
    OrgDocHeaderArgSpec spec = NewSpec(section, key, "", label, ORG_HEADER_ARG_CHOICE, hint);
    push_all(&spec.choices, choices);
    array_push(out, spec);
}

/**
 * @brief Appends one free-text option to a spec list.
 * @param out the list being built
 * @param section section heading for this row, "" to continue the previous section
 * @param key the header-arg key without its colon
 * @param hint the one-line explanation shown under the list
 */
static void AddText(OrgDocHeaderArgSpecArray *out, const char *section, const char *key, const char *hint) {
    OrgDocHeaderArgSpec spec = NewSpec(section, key, ":", key, ORG_HEADER_ARG_TEXT, hint);
    array_push(out, spec);
}

/**
 * @brief Appends one numeric option to a spec list.
 * @param out the list being built
 * @param section section heading for this row, "" to continue the previous section
 * @param key the header-arg key without its colon
 * @param min_value lowest value j/k will reach
 * @param max_value highest value j/k will reach
 * @param step how far one press moves
 * @param default_value where the first press lands when the option is unset
 * @param hint the one-line explanation shown under the list
 */
static void AddNumber(OrgDocHeaderArgSpecArray *out, const char *section, const char *key, double min_value,
                      double max_value, double step, double default_value, const char *hint) {
    OrgDocHeaderArgSpec spec = NewSpec(section, key, ":", key, ORG_HEADER_ARG_NUMBER, hint);
    spec.min_value = min_value;
    spec.max_value = max_value;
    spec.step = step;
    spec.default_value = default_value;
    array_push(out, spec);
}

/**
 * @brief Appends one bare block switch to a spec list.
 * @param out the list being built
 * @param section section heading for this row, "" to continue the previous section
 * @param sw the switch token ("-n", "+n", "-r", "-k")
 * @param hint the one-line explanation shown under the list
 */
static void AddSwitch(OrgDocHeaderArgSpecArray *out, const char *section, const char *sw, const char *hint) {
    static const char *const kChoices[] = {"", "yes", NULL};
    OrgDocHeaderArgSpec spec = NewSpec(section, sw, "", sw, ORG_HEADER_ARG_SWITCH, hint);
    push_all(&spec.choices, kChoices);
    array_push(out, spec);
}

/**
 * @brief Appends the `-n`/`+n`/`-r`/`-k` line switches, which `src` and `example` blocks share.
 * @param out the list being built
 */
static void AddDisplaySwitches(OrgDocHeaderArgSpecArray *out) {
    AddSwitch(out, "Display", "-n", "Number the lines of this block.");
    AddSwitch(out, "", "+n", "Number the lines, continuing from the previous block.");
    AddSwitch(out, "", "-r", "Remove (ref:name) labels from the block as it is displayed.");
    AddSwitch(out, "", "-k", "Keep the (ref:name) labels visible in the displayed block.");
}

// A language tag as written -> the family whose own header arguments it
// takes. Everything not named here gets the common set only, which is
// the honest answer: an option list invented for a language org has no
// backend for would be a list of settings that do nothing.
/**
 * @brief Maps a block's language tag onto the header-arg family it belongs to.
 * @param lang the language tag as written on the `#+begin_src` line
 * @return one of "r", "python", "c", "shell", "sql", "latex", "maxima", "gap", or "" for a language with no extra options
 */
static const char *LanguageFamily(StrView lang) {
    if (lower_eq(lang, "r") || lower_eq(lang, "rscript")) return "r";
    if (lower_eq(lang, "python") || lower_eq(lang, "py") || lower_eq(lang, "jupyter-python") ||
        lower_eq(lang, "ipython"))
        return "python";
    if (lower_eq(lang, "c") || lower_eq(lang, "cpp") || lower_eq(lang, "c++")) return "c";
    if (lower_eq(lang, "sql") || lower_eq(lang, "sqlite")) return "sql";
    if (lower_eq(lang, "latex") || lower_eq(lang, "tex")) return "latex";
    if (lower_eq(lang, "maxima")) return "maxima";
    if (lower_eq(lang, "gap")) return "gap";
    return "";
}

// Whether a block's run goes through a real compile step, which is what
// decides if `:flags` and `:libs` reach anything -- they are passed to
// the compiler, and a language mep runs in one step (`zig run`, `nim r`)
// has none. Deliberately the same list the babel language table marks
// `compiled = true` (kBuiltinOrgBabel, builtin_lua.c); offering these two
// arguments any wider would put back the inert rows this list exists to
// remove.
/**
 * @brief Reports whether a language tag names one of babel's compiled languages.
 * @param lang the language tag as written on the `#+begin_src` line
 * @return true for the languages that compile before they run
 */
static bool IsCompiledLanguage(StrView l) {
    return lower_eq(l, "c") || lower_eq(l, "cpp") || lower_eq(l, "c++") || lower_eq(l, "d") || lower_eq(l, "rust") ||
           lower_eq(l, "go") || lower_eq(l, "fortran") || lower_eq(l, "java");
}

// Whether a block's body can be wrapped in an entry point for it, which
// is what `:main` turns on and off and what `:includes` feeds. Wider than
// the compiled set: `php` and `zig` wrap without compiling.
/**
 * @brief Reports whether a language tag names one babel wraps in an entry point.
 * @param lang the language tag as written on the `#+begin_src` line
 * @return true for the languages with a `wrap_main` in the babel language table
 */
static bool HasEntryPointWrapper(StrView l) {
    return IsCompiledLanguage(l) || lower_eq(l, "php") || lower_eq(l, "scala") || lower_eq(l, "zig") ||
           lower_eq(l, "haskell") || lower_eq(l, "latex") || lower_eq(l, "tex");
}

#define CHOICES(...) ((const char *const[]){__VA_ARGS__, NULL})

void org_header_arg_specs_for(StrView block_kind, StrView lang, OrgDocHeaderArgSpecArray *out) {
    if (!org_block_has_settings(block_kind)) return;
    if (!eq_lit(block_kind, "src")) {
        // An `example` block has no header arguments at all -- the
        // switches are the whole of what org reads from its line.
        AddDisplaySwitches(out);
        return;
    }
    // `:results` takes up to four words from four independent classes,
    // and mixing them into one text field is exactly how they get
    // mistyped ("output verbatim" vs "verbatim output" vs "ouput"). One
    // row per class, recombined on write (org_results_with_facet).
    {
        static const struct {
            const char *section, *label, *facet, *hint;
            const char *const choices[12];
        } kRows[] = {
            {"Results", ":results collection", "collection",
             "Capture the block's return value, or everything it printed.", {"", "value", "output", NULL}},
            {"", ":results type", "type", "How to interpret what came back.",
             {"", "table", "list", "scalar", "verbatim", "file", NULL}},
            {"", ":results format", "format", "How the results are written into the document.",
             {"", "raw", "org", "html", "latex", "code", "pp", "drawer", "link", "graphics", NULL}},
            {"", ":results handling", "handling", "What happens to the results already under the block.",
             {"", "replace", "silent", "append", "prepend", "none", NULL}},
        };
        for (size_t k = 0; k < sizeof kRows / sizeof kRows[0]; k++) {
            OrgDocHeaderArgSpec spec =
                NewSpec(kRows[k].section, "results", "", kRows[k].label, ORG_HEADER_ARG_CHOICE, kRows[k].hint);
            push_all(&spec.choices, kRows[k].choices);
            spec.facet = str_from_cstr(kRows[k].facet);
            array_push(out, spec);
        }
    }
    AddText(out, "", "wrap", "Wrap the results in this block (e.g. example, src html).");
    AddText(out, "", "post", "Name of another block the results are passed through first.");
    AddChoice(out, "Execution", "exports", ":exports", CHOICES("", "code", "results", "both", "none"),
              "What an export of the document includes for this block.");
    AddChoice(out, "", "eval", ":eval", CHOICES("", "yes", "no", "never", "query", "no-export", "never-export"),
              "Whether this block may run; no/never also grey out the play button.");
    AddText(out, "", "session", "REPL session to run in; none for a fresh process each time.");
    AddChoice(out, "", "cache", ":cache", CHOICES("", "yes", "no"),
              "Re-run only when the block's body or arguments have changed.");
    AddText(out, "", "dir", "Working directory the block runs in.");
    AddText(out, "", "var", "A name=value binding passed in; repeat :var for more than one.");
    AddText(out, "", "prologue", "Code prepended to the body before it runs (\\n separates lines).");
    AddText(out, "", "epilogue", "Code appended to the body before it runs (\\n separates lines).");
    AddText(out, "", "cmdline", "Arguments the block's own program is run with.");
    AddText(out, "", "cmd", "Shell command that runs the block: {file} source, {bin} temp program, {dir}, {exe}.");
    AddText(out, "", "nix-shell", "Run inside nix-shell: packages, a .nix file, yes for ./shell.nix, or a flake ref (.#name).");
    AddText(out, "", "stdin", "Name of a block whose results are fed in on stdin.");
    AddText(out, "Output", "file", "Write the results to this file and link to it.");
    AddText(out, "", "file-ext", "Extension used when :file is derived from the block's name.");
    AddText(out, "", "file-desc", "Description text for the link to :file.");
    AddText(out, "", "output-dir", "Directory :file is written into.");
    AddText(out, "", "sep", "Field separator used when reading a table back.");
    AddChoice(out, "", "hlines", ":hlines", CHOICES("", "yes", "no"),
              "Pass an input table's horizontal lines through to the code.");
    AddChoice(out, "", "colnames", ":colnames", CHOICES("", "yes", "no", "nil"),
              "Treat an input table's first row as column names.");
    AddChoice(out, "", "rownames", ":rownames", CHOICES("", "yes", "no"),
              "Treat an input table's first column as row names.");
    AddText(out, "Tangle", "tangle", "yes/no, or the file this block tangles into.");
    AddText(out, "", "tangle-mode", "Permissions for the tangled file (e.g. o755).");
    AddChoice(out, "", "mkdirp", ":mkdirp", CHOICES("", "yes", "no"),
              "Create the tangle target's directory when it is missing.");
    AddChoice(out, "", "comments", ":comments", CHOICES("", "no", "link", "yes", "org", "both", "noweb"),
              "What comments to leave around the tangled code.");
    AddChoice(out, "", "padline", ":padline", CHOICES("", "yes", "no"), "Leave a blank line between tangled blocks.");
    AddText(out, "", "shebang", "First line of the tangled file (e.g. #!/bin/sh).");
    AddChoice(out, "", "no-expand", ":no-expand", CHOICES("", "yes", "no"),
              "Skip variable and noweb expansion when tangling.");
    AddChoice(out, "Noweb", "noweb", ":noweb", CHOICES("", "no", "yes", "tangle", "no-export", "strip-export", "eval"),
              "When <<reference>> syntax in the body is expanded.");
    AddText(out, "", "noweb-ref", "Name this block answers to when another one references it.");
    AddText(out, "", "noweb-sep", "Separator inserted between concatenated noweb blocks.");
    // What a language's own build step takes, rather than what its syntax
    // family does -- the two cut differently, and the popup must only
    // offer a row the execution path will actually read.
    if (HasEntryPointWrapper(lang)) {
        AddChoice(out, "Compilation", "main", ":main", CHOICES("", "yes", "no"),
                  "Wrap the body in an entry point; no when it supplies its own.");
        AddText(out, "", "includes", "Imports the wrapper prepends, in the language's own spelling (<stdio.h>, std::io).");
    }
    if (IsCompiledLanguage(lang)) {
        AddText(out, HasEntryPointWrapper(lang) ? "" : "Compilation", "flags", "Extra flags passed to the compiler.");
        AddText(out, "", "libs", "Linker flags, passed after the source (e.g. -lm).");
    }
    const char *family = LanguageFamily(lang);
    if (strcmp(family, "r") == 0) {
        AddNumber(out, "Language: R", "width", 1.0, 100.0, 1.0, 7.0, "Graphics device width, in :units.");
        AddNumber(out, "", "height", 1.0, 100.0, 1.0, 7.0, "Graphics device height, in :units.");
        AddChoice(out, "", "units", ":units", CHOICES("", "in", "cm", "px"), "Units :width and :height are given in.");
        AddNumber(out, "", "res", 10.0, 1200.0, 10.0, 72.0, "Graphics resolution, in dpi.");
        AddNumber(out, "", "pointsize", 1.0, 96.0, 1.0, 12.0, "Base font size of the graphics device.");
        AddText(out, "", "bg", "Background of the graphics device (white, transparent, ...).");
    } else if (strcmp(family, "python") == 0) {
        AddText(out, "Language: Python", "return", "Expression whose value is returned under :results value.");
        AddText(out, "", "preamble", "Code run before the body (\\n separates lines).");
        AddText(out, "", "python", "Interpreter this block runs under (a virtualenv's, typically).");
    } else if (strcmp(family, "c") == 0) {
        AddText(out, "Language: C/C++", "defines", "Macros defined before the body (N=10 DEBUG).");
        AddText(out, "", "namespaces", "C++ using-directives prepended to the body (std).");
    } else if (strcmp(family, "sql") == 0) {
        AddChoice(out, "Language: SQL", "engine", ":engine",
                  CHOICES("", "postgresql", "mysql", "sqlite", "dbi", "oracle", "vertica", "msosql"),
                  "Database backend this block is sent to.");
        AddText(out, "", "database", "Database to connect to (a file path, for sqlite).");
        AddText(out, "", "dbhost", "Host the database is on.");
        AddNumber(out, "", "dbport", 1.0, 65535.0, 1.0, 5432.0, "Port the database listens on.");
        AddText(out, "", "dbuser", "User to connect as.");
        AddText(out, "", "dbpassword", "Password to connect with; visible in the process table while it runs.");
    } else if (strcmp(family, "latex") == 0) {
        AddText(out, "Language: LaTeX", "headers", "Extra preamble lines for this block (\\n separates them).");
        AddChoice(out, "", "fit", ":fit", CHOICES("", "yes", "no"),
                  "Crop the output to the drawing's own bounds; no renders a full page.");
        AddText(out, "", "border", "Border left around a fitted drawing (e.g. 1cm).");
        AddNumber(out, "", "res", 36.0, 1200.0, 12.0, 300.0, "Rasterization resolution, in dpi.");
    } else if (strcmp(family, "maxima") == 0) {
        AddChoice(out, "Language: Maxima", "display2d", ":display2d", CHOICES("", "yes", "no"),
                  "Show results as maxima's own centred 2D art instead of one line each.");
        AddNumber(out, "", "linel", 20.0, 400.0, 5.0, 79.0, "Width maxima wraps its output at, in columns.");
        AddNumber(out, "", "width", 100.0, 4000.0, 20.0, 640.0, "Plot width, in pixels.");
        AddNumber(out, "", "height", 100.0, 4000.0, 20.0, 480.0, "Plot height, in pixels.");
    } else if (strcmp(family, "gap") == 0) {
        // GAP clamps a width to 20..4096 itself rather than rejecting it,
        // so the slider's range is GAP's own; the default shown is the
        // widest, which is what the backend runs `gap -x` with when the
        // argument is absent (see kBuiltinOrgBabelGap, builtin_lua.c) -- GAP's
        // own 80 is what a block asks for when it *wants* wrapped output.
        AddNumber(out, "Language: GAP", "screen-width", 20.0, 4096.0, 16.0, 4096.0,
                  "Width GAP displays values at before wrapping them, in columns.");
        AddText(out, "", "memory", "Size GAP will not grow its workspace past, e.g. 2g.");
        AddChoice(out, "", "packages", ":packages", CHOICES("", "yes", "no"),
                  "Autoload GAP's packages; no starts faster and quieter.");
    }
    AddDisplaySwitches(out);
}

#undef CHOICES

// --- Babel header arguments ----------------------------------------------

// One `:key value` pair found while scanning a header-args string.
typedef struct ScannedArg {
    Str key;    // lowercased, no colon
    StrView value;  // trimmed, one layer of matching quotes removed (a view into the scanned text)
} ScannedArg;

typedef ARRAY(ScannedArg) ScannedArgArray;

static void scanned_free(ScannedArgArray *a) {
    for (size_t i = 0; i < a->len; i++) str_free(&a->items[i].key);
    array_free(a);
}

/**
 * @brief Strips one layer of matching surrounding quotes from a value.
 * @param v the value text
 * @return `v` without its outermost matching `"`/`'` pair, unchanged when it has none
 */
static StrView Unquote(StrView v) {
    if (v.len >= 2 && ((v.ptr[0] == '"' && v.ptr[v.len - 1] == '"') || (v.ptr[0] == '\'' && v.ptr[v.len - 1] == '\''))) {
        return sv_sub(v, 1, v.len - 2);
    }
    return v;
}

// The same value grammar editor_org_parse_header_args (editor_org_cards.c) and
// FindHeaderArg (above) use, run over a bare arguments string rather than
// a whole line: a `:key` starts at the string's start or after
// whitespace, and its value runs to the next such colon outside quotes.
/**
 * @brief Scans every `:key value` pair out of a header-args string.
 * @param args the arguments text
 * @param out appended with the pairs in written order (values are views into `args`)
 */
static void ScanHeaderArgs(StrView args, ScannedArgArray *out) {
    size_t i = 0;
    while (i < args.len) {
        // Find the next token-boundary colon.
        while (i < args.len && !(args.ptr[i] == ':' && (i == 0 || isspace((unsigned char)args.ptr[i - 1])))) i++;
        if (i >= args.len) break;
        const size_t key_start = ++i;
        while (i < args.len && key_char(args.ptr[i])) i++;
        if (i == key_start) continue;  // a stray ":" -- not a key
        ScannedArg arg;
        arg.key = LowerAscii(sv_sub(args, key_start, i - key_start));
        const size_t j = ArgValueEnd(args, i);
        arg.value = Unquote(Trim(sv_sub(args, i, j - i)));
        array_push(out, arg);
        i = j;
    }
}

void org_header_arg_value(StrView args, StrView key, Str *out) {
    str_clear(out);
    Str want = LowerAscii(key);
    ScannedArgArray scanned = ARRAY_INIT;
    ScanHeaderArgs(args, &scanned);
    // Later wins, matching org's own override order within one args string.
    for (size_t k = 0; k < scanned.len; k++) {
        if (sv_eq(V(&scanned.items[k].key), V(&want))) str_set(out, scanned.items[k].value);
    }
    scanned_free(&scanned);
    str_free(&want);
}

bool org_header_arg_present(StrView args, StrView key) {
    Str want = LowerAscii(key);
    ScannedArgArray scanned = ARRAY_INIT;
    ScanHeaderArgs(args, &scanned);
    bool found = false;
    for (size_t k = 0; k < scanned.len && !found; k++) found = sv_eq(V(&scanned.items[k].key), V(&want));
    scanned_free(&scanned);
    str_free(&want);
    return found;
}

void org_header_arg_pairs(StrView args, StrList *keys, StrList *values) {
    ScannedArgArray scanned = ARRAY_INIT;
    ScanHeaderArgs(args, &scanned);
    for (size_t k = 0; k < scanned.len; k++) {
        strlist_push(keys, V(&scanned.items[k].key));
        strlist_push(values, scanned.items[k].value);
    }
    scanned_free(&scanned);
}

void org_merge_header_args(const StrView *layers, size_t nlayers, Str *out) {
    // Keys in first-seen order with the last-written value, except
    // `:var`, which org accumulates: a file-wide `:var base=1` and a
    // block's own `:var x=2` bind two variables, not one. Two `:var`
    // bindings of the *same name* still override, which is why they are
    // keyed by name rather than simply appended. (Both maps keep
    // insertion order, which is the first-seen order wanted here.)
    StrMap values, vars;
    strmap_init(&values, sizeof(StrView));
    strmap_init(&vars, sizeof(StrView));
    ScannedArgArray scanned = ARRAY_INIT;
    for (size_t li = 0; li < nlayers; li++) {
        scanned_free(&scanned);
        ScanHeaderArgs(layers[li], &scanned);
        for (size_t k = 0; k < scanned.len; k++) {
            const ScannedArg *arg = &scanned.items[k];
            if (eq_lit(V(&arg->key), "var")) {
                const size_t eq = sv_find_char(arg->value, '=', 0);
                const StrView name = Trim(eq == SV_NPOS ? arg->value : sv_sub(arg->value, 0, eq));
                *(StrView *)strmap_put(&vars, name, NULL) = arg->value;
                continue;
            }
            *(StrView *)strmap_put(&values, V(&arg->key), NULL) = arg->value;
        }
    }
    str_clear(out);
    Str quoted = STR_INIT;
    for (size_t k = 0; k < strmap_len(&vars); k++) {
        if (out->len) str_push(out, ' ');
        str_append_cstr(out, ":var ");
        org_quote_header_arg_value(*(StrView *)strmap_value_at(&vars, k), &quoted);
        str_append(out, V(&quoted));
    }
    for (size_t k = 0; k < strmap_len(&values); k++) {
        if (out->len) str_push(out, ' ');
        str_push(out, ':');
        str_append(out, strmap_key_at(&values, k));
        const StrView v = *(StrView *)strmap_value_at(&values, k);
        if (v.len) {
            str_push(out, ' ');
            org_quote_header_arg_value(v, &quoted);
            str_append(out, V(&quoted));
        }
    }
    str_free(&quoted);
    scanned_free(&scanned);
    strmap_free(&values);
    strmap_free(&vars);
}

// --- Shell expansion inside a header argument -----------------------------

// The characters a backslash is allowed to escape here. Every other
// backslash is left alone (with its following character), so a flag like
// `-DPATH=C:\tmp` or `-Wl,--defsym\=x` survives expansion untouched.
/**
 * @brief Reports whether a backslash escapes the character that follows it.
 * @param c the character after the backslash
 * @return true for `$`, a backtick and another backslash
 */
static bool IsShellEscapable(char c) { return c == '$' || c == '`' || c == '\\'; }

/**
 * @brief Reports whether a character can appear in an unbraced `$NAME` reference.
 * @param c the character to test
 * @param first whether it is the first character after the `$`
 * @return true for identifier characters (a digit may not lead)
 */
static bool IsVarChar(char c, bool first) {
    const unsigned char u = (unsigned char)c;
    if (isalpha(u) != 0 || c == '_') return true;
    return !first && isdigit(u) != 0;
}

// A command's output, folded to one line: shell command substitution
// strips every trailing newline and then word-splits on the rest, and the
// caller here splits on whitespace too -- so interior newlines and tabs
// become plain spaces rather than surviving into an argv word.
/**
 * @brief Appends a command's captured output, normalized into a single line of words.
 * @param s the command's raw standard output
 * @param out appended with the output without trailing newlines and with interior whitespace flattened to spaces
 */
static void FoldCommandOutput(StrView s, Str *out) {
    while (s.len > 0 && (s.ptr[s.len - 1] == '\n' || s.ptr[s.len - 1] == '\r')) s.len--;
    for (size_t i = 0; i < s.len; i++) {
        const char c = s.ptr[i];
        str_push(out, (c == '\n' || c == '\r' || c == '\t') ? ' ' : c);
    }
}

// The `)` that closes the `$(...)` whose `(` sits at `open`, counting
// nested parentheses so `$(dirname $(which cc))` closes on its own `)`
// rather than the inner one. Returns SV_NPOS when the substitution is
// never closed, which leaves the text literal instead of swallowing the
// rest of the value.
/**
 * @brief Finds the closing parenthesis of a `$(...)` command substitution.
 * @param s the value being scanned
 * @param open the index of the opening `(`
 * @return the index of the matching `)`, or SV_NPOS when there is none
 */
static size_t FindSubstitutionEnd(StrView s, size_t open) {
    int depth = 1;
    for (size_t i = open + 1; i < s.len; i++) {
        if (s.ptr[i] == '\\' && i + 1 < s.len) {
            i++;
            continue;
        }
        if (s.ptr[i] == '(') {
            depth++;
        } else if (s.ptr[i] == ')') {
            depth--;
            if (depth == 0) return i;
        }
    }
    return SV_NPOS;
}

bool org_value_needs_shell_expansion(StrView value) {
    for (size_t i = 0; i < value.len; i++) {
        if (value.ptr[i] == '\\' && i + 1 < value.len && IsShellEscapable(value.ptr[i + 1])) {
            i++;
            continue;
        }
        if (value.ptr[i] == '$' || value.ptr[i] == '`') return true;
    }
    return false;
}

/** @brief Runs `cmd` through `run` (if any) and appends its folded output. */
static void RunAndFold(OrgShellRunFn run, void *ctx, StrView cmd, Str *out) {
    if (!run) return;
    Str got = STR_INIT;
    run(ctx, cmd, &got);
    FoldCommandOutput(V(&got), out);
    str_free(&got);
}

/** @brief Appends getenv(name) when set (the name cut at an embedded NUL, as c_str() did). */
static void AppendEnv(StrView name, Str *out) {
    Str n = str_from(name);
    const char *env = getenv(str_cstr(&n));
    if (env != NULL) str_append_cstr(out, env);
    str_free(&n);
}

void org_expand_shell_substitutions(StrView value, OrgShellRunFn run, void *ctx, Str *out) {
    str_clear(out);
    for (size_t i = 0; i < value.len; i++) {
        const char c = value.ptr[i];
        if (c == '\\' && i + 1 < value.len && IsShellEscapable(value.ptr[i + 1])) {
            str_push(out, value.ptr[i + 1]);
            i++;
            continue;
        }
        if (c == '`') {
            const size_t end = sv_find_char(value, '`', i + 1);
            if (end == SV_NPOS) {
                str_push(out, c);
                continue;
            }
            RunAndFold(run, ctx, sv_sub(value, i + 1, end - i - 1), out);
            i = end;
            continue;
        }
        if (c != '$' || i + 1 >= value.len) {
            str_push(out, c);
            continue;
        }
        if (value.ptr[i + 1] == '(') {
            const size_t end = FindSubstitutionEnd(value, i + 1);
            if (end == SV_NPOS) {
                str_push(out, c);
                continue;
            }
            RunAndFold(run, ctx, sv_sub(value, i + 2, end - i - 2), out);
            i = end;
            continue;
        }
        if (value.ptr[i + 1] == '{') {
            const size_t end = sv_find_char(value, '}', i + 2);
            if (end == SV_NPOS) {
                str_push(out, c);
                continue;
            }
            AppendEnv(sv_sub(value, i + 2, end - i - 2), out);
            i = end;
            continue;
        }
        if (!IsVarChar(value.ptr[i + 1], true)) {
            str_push(out, c);
            continue;
        }
        size_t j = i + 1;
        while (j < value.len && IsVarChar(value.ptr[j], j == i + 1)) j++;
        AppendEnv(sv_sub(value, i + 1, j - i - 1), out);
        i = j - 1;
    }
}

// --- Results blocks -------------------------------------------------------

void org_results_options_init(OrgDocResultsOptions *o) {
    memset(o, 0, sizeof *o);
    o->colnames = true;
}

void org_results_options_free(OrgDocResultsOptions *o) {
    str_free(&o->collection);
    str_free(&o->type);
    str_free(&o->format);
    str_free(&o->handling);
    str_free(&o->wrap);
    str_free(&o->lang);
    str_free(&o->sep);
}

void org_results_options_from(StrView args, StrView lang, OrgDocResultsOptions *opts) {
    Str results = STR_INIT, tmp = STR_INIT;
    org_header_arg_value(args, SV_LIT("results"), &results);
    org_results_facet_value(V(&results), SV_LIT("collection"), &opts->collection);
    org_results_facet_value(V(&results), SV_LIT("type"), &opts->type);
    org_results_facet_value(V(&results), SV_LIT("format"), &opts->format);
    org_results_facet_value(V(&results), SV_LIT("handling"), &opts->handling);
    org_header_arg_value(args, SV_LIT("wrap"), &opts->wrap);
    str_set(&opts->lang, lang);
    org_header_arg_value(args, SV_LIT("sep"), &opts->sep);
    // Org reads `:colnames` as a question about the *input* table too, but
    // the only thing it can say about an output one is whether to rule off
    // a header row -- and `no` is the one value that says not to.
    org_header_arg_value(args, SV_LIT("colnames"), &tmp);
    opts->colnames = !lower_eq(V(&tmp), "no");
    opts->file_link = false;
    str_free(&results);
    str_free(&tmp);
}

// `:sep` values org accepts as an escape rather than a literal.
/**
 * @brief Resolves a `:sep` value's backslash escapes.
 * @param sep the separator as written
 * @param out set to the literal separator characters
 */
static void ResolveSep(StrView sep, Str *out) {
    str_clear(out);
    for (size_t i = 0; i < sep.len; i++) {
        if (sep.ptr[i] == '\\' && i + 1 < sep.len) {
            const char c = sep.ptr[i + 1];
            if (c == 't' || c == 'n' || c == '\\') {
                str_push(out, c == 't' ? '\t' : (c == 'n' ? '\n' : '\\'));
                i++;
                continue;
            }
        }
        str_push(out, sep.ptr[i]);
    }
}

void org_format_results_table(const StrView *lines, size_t n, StrView sep, bool colnames, StrList *out) {
    if (n == 0) return;
    Str delim = STR_INIT;
    ResolveSep(sep, &delim);
    if (delim.len == 0) {
        // Auto-detect, tab before comma: a tab-separated row containing a
        // comma is far commoner than the reverse.
        for (size_t i = 0; i < n && delim.len == 0; i++) {
            if (sv_find_char(lines[i], '\t', 0) != SV_NPOS) str_push(&delim, '\t');
        }
        for (size_t i = 0; i < n && delim.len == 0; i++) {
            if (sv_find_char(lines[i], ',', 0) != SV_NPOS) str_push(&delim, ',');
        }
    }
    if (delim.len == 0) {
        lines_push_range(out, lines, 0, n);
        str_free(&delim);
        return;
    }
    Str line = STR_INIT;
    size_t first_cells = 0;
    for (size_t r = 0; r < n; r++) {
        const StrView l = lines[r];
        str_set(&line, SV_LIT("|"));
        size_t pos = 0, cells = 0;
        for (;;) {
            const size_t p = sv_find(l, V(&delim), pos);
            str_push(&line, ' ');
            cells++;
            if (p == SV_NPOS) {
                str_append(&line, sv_tail(l, pos));
                str_append_cstr(&line, " |");
                break;
            }
            str_append(&line, sv_sub(l, pos, p - pos));
            str_append_cstr(&line, " |");
            pos = p + delim.len;
        }
        strlist_push(out, V(&line));
        if (r == 0) {
            first_cells = cells;
            if (n > 1 && colnames) {
                str_set(&line, SV_LIT("|"));
                for (size_t i = 0; i < first_cells; i++) str_append_cstr(&line, i + 1 < first_cells ? "---+" : "---|");
                strlist_push(out, V(&line));
            }
        }
    }
    str_free(&line);
    str_free(&delim);
}

bool org_results_body_is_raw(const OrgDocResultsOptions *opts) {
    if (opts->file_link) return true;
    if (opts->wrap.len) return true;
    const StrView f = V(&opts->format);
    if (lower_eq(f, "raw") || lower_eq(f, "org") || lower_eq(f, "link") || lower_eq(f, "graphics")) return true;
    if (lower_eq(f, "html") || lower_eq(f, "latex") || lower_eq(f, "code") || lower_eq(f, "drawer")) return true;
    const StrView t = V(&opts->type);
    if (lower_eq(t, "table") || lower_eq(t, "list") || lower_eq(t, "file") || lower_eq(t, "verbatim")) return true;
    return false;
}

void org_format_results_body(const StrView *out_lines, size_t n, const OrgDocResultsOptions *opts, StrList *out) {
    // A `:file` result is already the one org link line it is supposed to
    // be -- no fencing, no prefixing, whatever else the header asked for.
    if (opts->file_link) {
        lines_push_range(out, out_lines, 0, n);
        return;
    }

    Str type = LowerAscii(V(&opts->type));
    Str format = LowerAscii(V(&opts->format));
    const StrView ty = V(&type), fo = V(&format);
    Str tmp = STR_INIT;

    // Step one: the *shape* of the payload, which `:results type` decides.
    StrList body = STRLIST_INIT;
    bool done = false;
    if (eq_lit(ty, "table")) {
        org_format_results_table(out_lines, n, V(&opts->sep), opts->colnames, &body);
    } else if (eq_lit(ty, "list")) {
        for (size_t i = 0; i < n; i++) {
            str_set(&tmp, SV_LIT("- "));
            str_append(&tmp, out_lines[i]);
            strlist_push(&body, V(&tmp));
        }
        if (body.len == 0) strlist_push_cstr(&body, "-");
    } else if (eq_lit(ty, "scalar")) {
        // Explicitly *not* interpreted: one `: `-prefixed example line per
        // output line, even when the output looks like a table or is a
        // single line that would otherwise be fenced.
        for (size_t i = 0; i < n; i++) {
            str_set(&tmp, SV_LIT(": "));
            str_append(&tmp, out_lines[i]);
            strlist_push(out, V(&tmp));
        }
        if (n == 0) strlist_push_cstr(out, ": ");
        done = true;
    } else if (eq_lit(ty, "verbatim")) {
        // `verbatim` is the *other* half of "not interpreted": the output
        // goes in exactly as the block wrote it -- no table or list
        // reading, and no `: ` quoting or example fence either. Org treats
        // it as a synonym for `scalar`; here it is the way to get output
        // that is already meant to be read as org (a maxima block's
        // `tex(...)`, say, writing `$$...$$` for the math renderer) into
        // the buffer intact, with `scalar` left as the quoted form.
        lines_push_range(out, out_lines, 0, n);
        done = true;
    } else {
        lines_push_range(&body, out_lines, 0, n);
    }

    if (!done) {
        // Step two: the *wrapper*, which `:wrap` decides, then `:results
        // format`. `:wrap` wins because it is the explicit form of the same
        // request ("put it in this block").
        Str open = STR_INIT, close = STR_INIT;
        if (opts->wrap.len) {
            // `:wrap src html` opens `#+begin_src html` but closes on the
            // block word alone -- the arguments belong to the opening line.
            StrList wrap_words = STRLIST_INIT;
            SplitWords(V(&opts->wrap), &wrap_words);
            str_set(&open, SV_LIT("#+begin_"));
            str_append(&open, V(&opts->wrap));
            str_set(&close, SV_LIT("#+end_"));
            if (wrap_words.len) str_append(&close, V(&wrap_words.items[0]));
            strlist_free(&wrap_words);
        } else if (eq_lit(fo, "drawer")) {
            str_set(&open, SV_LIT(":results:"));
            str_set(&close, SV_LIT(":end:"));
        } else if (eq_lit(fo, "html")) {
            str_set(&open, SV_LIT("#+begin_export html"));
            str_set(&close, SV_LIT("#+end_export"));
        } else if (eq_lit(fo, "latex")) {
            str_set(&open, SV_LIT("#+begin_export latex"));
            str_set(&close, SV_LIT("#+end_export"));
        } else if (eq_lit(fo, "code")) {
            str_set(&open, SV_LIT("#+begin_src"));
            if (opts->lang.len) {
                str_push(&open, ' ');
                str_append(&open, V(&opts->lang));
            }
            str_set(&close, SV_LIT("#+end_src"));
        }
        if (open.len) {
            strlist_push(out, V(&open));
            for (size_t i = 0; i < body.len; i++) strlist_push(out, V(&body.items[i]));
            strlist_push(out, V(&close));
        } else if (eq_lit(fo, "raw") || eq_lit(fo, "org") || eq_lit(fo, "link") || eq_lit(fo, "graphics") ||
                   eq_lit(ty, "table") || eq_lit(ty, "list") || eq_lit(ty, "file")) {
            // `raw`/`org`/`link`/`graphics` and the interpreted types are
            // inserted exactly as they stand -- they are already org markup.
            for (size_t i = 0; i < body.len; i++) strlist_push(out, V(&body.items[i]));
        } else if (body.len <= 1) {
            // Everything left is uninterpreted output: one line becomes a
            // `: ` example line, several become an example block.
            str_set(&tmp, SV_LIT(": "));
            if (body.len) str_append(&tmp, V(&body.items[0]));
            strlist_push(out, V(&tmp));
        } else {
            strlist_push_cstr(out, "#+begin_example");
            for (size_t i = 0; i < body.len; i++) strlist_push(out, V(&body.items[i]));
            strlist_push_cstr(out, "#+end_example");
        }
        str_free(&open);
        str_free(&close);
    }
    strlist_free(&body);
    str_free(&tmp);
    str_free(&type);
    str_free(&format);
}

// --- Noweb references -----------------------------------------------------

bool org_noweb_expands_in(StrView noweb, StrView context) {
    // Org's default is `no`: references are left alone unless asked for.
    if (noweb.len == 0 || lower_eq(noweb, "no")) return false;
    if (lower_eq(noweb, "yes")) return true;
    if (lower_eq(noweb, "tangle")) return eq_lit(context, "tangle");
    if (lower_eq(noweb, "eval")) return eq_lit(context, "eval");
    // `no-export`/`strip-export` both expand everywhere *but* export; the
    // difference between them (strip replaces with nothing rather than
    // leaving the reference) only shows on the export side, which never
    // expands either way.
    if (lower_eq(noweb, "no-export") || lower_eq(noweb, "strip-export")) return !eq_lit(context, "export");
    return false;
}

// `<<name>>`, optionally with arguments org ignores here (`<<name(a=1)>>`).
/**
 * @brief Finds the first noweb reference in a line.
 * @param line the line to scan
 * @param begin receives the reference's first index
 * @param end receives one past its last index
 * @param name receives the reference name (a view into `line`)
 * @return true when the line carries a reference
 */
static bool FindNowebRef(StrView line, size_t *begin, size_t *end, StrView *name) {
    size_t i = sv_find(line, SV_LIT("<<"), 0);
    while (i != SV_NPOS) {
        const size_t close = sv_find(line, SV_LIT(">>"), i + 2);
        if (close == SV_NPOS) return false;
        StrView inner = sv_sub(line, i + 2, close - i - 2);
        // Arguments are accepted syntactically (so the reference still
        // resolves) but not substituted: mep has no per-reference
        // argument binding, and silently dropping the reference would be
        // worse than expanding its body unbound.
        const size_t paren = sv_find_char(inner, '(', 0);
        if (paren != SV_NPOS) inner = sv_sub(inner, 0, paren);
        inner = Trim(inner);
        if (inner.len && sv_find_char(inner, '<', 0) == SV_NPOS) {
            *begin = i;
            *end = close + 2;
            *name = inner;
            return true;
        }
        i = sv_find(line, SV_LIT("<<"), i + 2);
    }
    return false;
}

/**
 * @brief Splits a newline-joined body into lines.
 * @param s the body text
 * @param out appended with its lines (a terminating newline leaves a trailing empty entry, as before)
 */
static void SplitLinesKeepEmpty(StrView s, StrList *out) {
    size_t pos = 0;
    for (;;) {
        const size_t nl = sv_find_char(s, '\n', pos);
        if (nl == SV_NPOS) {
            strlist_push(out, sv_tail(s, pos));
            break;
        }
        strlist_push(out, sv_sub(s, pos, nl - pos));
        pos = nl + 1;
    }
}

void org_noweb_expand(const StrView *body, size_t n, const StrMap *blocks, StrView sep, int depth_limit,
                      StrList *result) {
    (void)sep;
    if (depth_limit <= 0) {
        lines_push_range(result, body, 0, n);
        return;
    }
    StrList out = STRLIST_INIT;
    StrList ref_lines = STRLIST_INIT;
    Str tmp = STR_INIT;
    bool expanded_any = false;
    for (size_t li = 0; li < n; li++) {
        const StrView line = body[li];
        size_t begin = 0, end = 0;
        StrView name;
        const StrView *found = FindNowebRef(line, &begin, &end, &name) ? (const StrView *)strmap_get(blocks, name)
                                                                         : NULL;
        if (!found) {
            // No reference, or an unresolved one: left exactly as written,
            // so the failure is visible in the code that runs rather than
            // silently blank.
            strlist_push(&out, line);
            continue;
        }
        expanded_any = true;
        strlist_free(&ref_lines);
        SplitLinesKeepEmpty(*found, &ref_lines);
        const StrView prefix = sv_sub(line, 0, begin);
        const StrView suffix = sv_tail(line, end);
        const bool own_line = Trim(prefix).len == 0 && Trim(suffix).len == 0;
        for (size_t i = 0; i < ref_lines.len; i++) {
            const StrView rl = V(&ref_lines.items[i]);
            str_clear(&tmp);
            if (own_line) {
                // Org indents every expanded line by the reference's own
                // indentation -- which is the whole point in a
                // whitespace-significant language.
                if (rl.len) str_append(&tmp, prefix);
                str_append(&tmp, rl);
            } else if (i == 0) {
                // Inline: the first line joins the surrounding text, the
                // rest follow on their own lines.
                str_append(&tmp, prefix);
                str_append(&tmp, rl);
                if (ref_lines.len == 1) str_append(&tmp, suffix);
            } else if (i + 1 == ref_lines.len) {
                str_append(&tmp, rl);
                str_append(&tmp, suffix);
            } else {
                str_append(&tmp, rl);
            }
            strlist_push(&out, V(&tmp));
        }
    }
    // A reference whose body carries references of its own resolves on the
    // next pass; the depth limit is what stops a cycle.
    if (!expanded_any) {
        for (size_t i = 0; i < out.len; i++) strlist_push(result, V(&out.items[i]));
    } else {
        StrView *views = list_views(&out);
        org_noweb_expand(views, out.len, blocks, sep, depth_limit - 1, result);
        free(views);
    }
    strlist_free(&out);
    strlist_free(&ref_lines);
    str_free(&tmp);
}

// --- Block switches -------------------------------------------------------

void org_block_switches_init(OrgBlockSwitches *sw) {
    sw->number = false;
    sw->continue_numbers = false;
    sw->start = 1;
    sw->strip_refs = true;
}

void org_parse_block_switches(StrView line, OrgBlockSwitches *sw) {
    org_block_switches_init(sw);
    size_t begin = 0, end = 0;
    if (!BlockSwitchRegion(line, &begin, &end)) return;
    StrList words = STRLIST_INIT;
    SplitWords(sv_sub(line, begin, end - begin), &words);
    for (size_t i = 0; i < words.len; i++) {
        const StrView w = V(&words.items[i]);
        if (eq_lit(w, "-n") || eq_lit(w, "+n")) {
            sw->number = true;
            sw->continue_numbers = eq_lit(w, "+n");
            // `-n 12` / `+n 5`: an explicit starting number (for `+n`, an
            // offset org adds to the running count; treated as a start
            // here, which is the same thing for the common case of one
            // continued chain).
            if (i + 1 < words.len) {
                const StrView next = V(&words.items[i + 1]);
                bool numeric = next.len != 0;
                for (size_t k = 0; k < next.len; k++) {
                    if (!isdigit((unsigned char)next.ptr[k])) numeric = false;
                }
                if (numeric) {
                    sw->start = atoi(str_cstr(&words.items[i + 1]));
                    i++;
                }
            }
        } else if (eq_lit(w, "-r")) {
            sw->strip_refs = true;
        } else if (eq_lit(w, "-k")) {
            sw->strip_refs = false;
        }
    }
    strlist_free(&words);
}

// `(ref:name)` at the end of a line, with the whitespace that separates it
// from the code.
/**
 * @brief Removes a trailing `(ref:name)` label from a line.
 * @param line the line to strip
 * @return the line without its label and the whitespace before it
 */
static StrView StripRefLabel(StrView line) {
    size_t open = SV_NPOS;
    for (size_t i = line.len; i >= 5; i--) {
        if (memcmp(line.ptr + i - 5, "(ref:", 5) == 0) {
            open = i - 5;
            break;
        }
    }
    if (open == SV_NPOS) return line;
    const size_t close = sv_find_char(line, ')', open);
    if (close == SV_NPOS) return line;
    if (Trim(sv_tail(line, close + 1)).len) return line;
    size_t cut = open;
    while (cut > 0 && isspace((unsigned char)line.ptr[cut - 1])) cut--;
    return sv_sub(line, 0, cut);
}

void org_apply_block_switches(const StrView *body, size_t n, const OrgBlockSwitches *sw, int *counter, StrList *out) {
    int num = sw->number && sw->continue_numbers && counter != NULL ? *counter : sw->start;
    // Right-aligned to the widest number this block will print, so the
    // code stays in one column.
    int last = num + (int)n - 1;
    int width = 1;
    for (int v = last; v >= 10; v /= 10) width++;
    Str text = STR_INIT;
    for (size_t i = 0; i < n; i++) {
        const StrView line = sw->strip_refs ? StripRefLabel(body[i]) : body[i];
        str_clear(&text);
        if (sw->number) {
            str_appendf(&text, "%*d:  ", width, num);
            num++;
        }
        str_append(&text, line);
        strlist_push(out, V(&text));
    }
    str_free(&text);
    if (counter != NULL && sw->number) *counter = num;
}

// --- Tangling -------------------------------------------------------------

void org_tangle_options_init(OrgDocTangleOptions *o) {
    memset(o, 0, sizeof *o);
    o->padline = true;
}

void org_tangle_options_free(OrgDocTangleOptions *o) {
    str_free(&o->shebang);
    str_free(&o->mode);
    str_free(&o->comments);
}

void org_tangle_options_from(StrView args, OrgDocTangleOptions *opts) {
    Str tmp = STR_INIT;
    org_header_arg_value(args, SV_LIT("shebang"), &opts->shebang);
    org_header_arg_value(args, SV_LIT("tangle-mode"), &opts->mode);
    org_header_arg_value(args, SV_LIT("mkdirp"), &tmp);
    opts->mkdirp = lower_eq(V(&tmp), "yes");
    org_header_arg_value(args, SV_LIT("padline"), &tmp);
    opts->padline = !lower_eq(V(&tmp), "no");
    org_header_arg_value(args, SV_LIT("comments"), &tmp);
    LowerAsciiInto(V(&tmp), &opts->comments);
    if (eq_lit(V(&opts->comments), "no")) str_clear(&opts->comments);
    str_free(&tmp);
}

int org_parse_tangle_mode(StrView mode) {
    StrView digits = mode;
    // Org writes these as elisp octal literals (`#o755`); `o755` and a
    // bare `755` are both common in the wild.
    if (at_lit(digits, 0, "#o")) {
        digits = sv_tail(digits, 2);
    } else if (digits.len && (digits.ptr[0] == 'o' || digits.ptr[0] == 'O')) {
        digits = sv_tail(digits, 1);
    }
    if (digits.len == 0 || digits.len > 4) return -1;
    int value = 0;
    for (size_t i = 0; i < digits.len; i++) {
        const char c = digits.ptr[i];
        if (c < '0' || c > '7') return -1;
        value = value * 8 + (c - '0');
    }
    return value;
}

void org_tangle_comment(StrView comments, StrView comment_prefix, StrView org_file, StrView name, int start_row,
                        bool opening, StrList *out) {
    if (comments.len == 0 || lower_eq(comments, "no")) return;
    // `link` (and the `both`/`noweb` values that include it) is the one
    // org guarantees round-trips: the comment names the file and the
    // block, which is what `org-babel-detangle` reads back.
    if (lower_eq(comments, "link") || lower_eq(comments, "both") || lower_eq(comments, "noweb") ||
        lower_eq(comments, "yes") || lower_eq(comments, "org")) {
        Str line = str_from(comment_prefix);
        str_append_cstr(&line, "[[file:");
        str_append(&line, org_file);
        if (name.len) {
            str_append_cstr(&line, "::");
            str_append(&line, name);
        } else if (start_row > 0) {
            str_appendf(&line, "::%d", start_row);
        }
        str_append_cstr(&line, "][");
        str_append(&line, name.len ? name : org_file);
        str_append_cstr(&line, "]]");
        if (!opening) str_append_cstr(&line, " ends here");
        strlist_push(out, V(&line));
        str_free(&line);
    }
}

// --- `:exports` -----------------------------------------------------------

bool org_exports_code(StrView exports) {
    // Org's default for a src block is `code`.
    if (exports.len == 0) return true;
    return lower_eq(exports, "code") || lower_eq(exports, "both");
}

bool org_exports_results(StrView exports) { return lower_eq(exports, "results") || lower_eq(exports, "both"); }

// --- The results block already under a block ------------------------------

// The lines a results block can be made of, as org_format_results_body
// emits them: a `: ` example line, a table row, a file link, or one of
// the fenced forms (`#+begin_example`, `#+begin_export`, `#+begin_src`,
// whatever `:wrap` named, or a `:results:` drawer). Getting this wrong
// leaves a stale results block behind and writes a second one under it,
// which is exactly what `:wrap`/`:results drawer` used to do.
/**
 * @brief Classifies the line that opens a results body as a fence, and names its closer.
 * @param line the first line under the `#+RESULTS:` keyword
 * @param closer receives the line prefix that ends the fence, lowercased
 * @return true when the line opens a fenced results body
 */
static bool ResultsFenceOpener(StrView line, Str *closer) {
    Str l = LowerAscii(LStrip(line));
    bool fence = false;
    if (eq_lit(V(&l), ":results:")) {
        str_set(closer, SV_LIT(":end:"));
        fence = true;
    } else if (at_lit(V(&l), 0, "#+begin_")) {
        size_t end = 8;
        while (end < l.len && (isalnum((unsigned char)l.ptr[end]) || l.ptr[end] == '-')) end++;
        str_set(closer, SV_LIT("#+end_"));
        str_append(closer, sv_sub(V(&l), 8, end - 8));
        fence = true;
    }
    str_free(&l);
    return fence;
}

/**
 * @brief Reports whether a line continues an unfenced results body.
 * @param line the line to test
 * @return true for a `: ` example line, a table row, or a file link
 */
static bool ResultsPlainLine(StrView line) {
    const StrView l = LStrip(line);
    if (l.len == 0) return false;
    if (l.ptr[0] == ':' || l.ptr[0] == '|') return true;
    return at_lit(l, 0, "[[file:");
}

// The shapes above are the ones that announce themselves line by line.
// An unquoted body (`:results raw`/`org`/`verbatim`) announces nothing --
// it is whatever org markup the block wrote -- so it is read the way org
// reads the paragraph after a `#+RESULTS:` keyword: everything up to the
// first blank line or the start of the next element. Without this a
// re-run of such a block leaves its old output sitting under the new one.
/**
 * @brief Reports whether a line continues an unquoted (raw org markup) results body.
 * @param line the line to test
 * @return true unless the line is blank, a keyword, or a heading
 */
static bool ResultsRawLine(StrView line) {
    const StrView l = LStrip(line);
    if (l.len == 0) return false;
    if (at_lit(l, 0, "#+")) return false;
    // An org heading: `*`s from column zero, then a space.
    size_t stars = 0;
    while (stars < line.len && line.ptr[stars] == '*') stars++;
    return !(stars > 0 && stars < line.len && line.ptr[stars] == ' ');
}

bool org_find_results_block(const StrView *lines, size_t nlines, int after_row, int *start, int *end, bool raw_body) {
    const int n = (int)nlines;
    const int head = after_row + 1;
    if (head < 1 || head > n) return false;
    // `#+RESULTS:` optionally carries the block's name, which org writes
    // and which the old `%s*$`-anchored matcher refused to recognize.
    if (!lower_starts(LStrip(lines[head - 1]), "#+results:")) return false;
    *start = head;
    *end = head;
    if (head + 1 > n) return true;
    const StrView first = lines[head];
    Str closer = STR_INIT;
    if (ResultsFenceOpener(first, &closer)) {
        for (int i = head + 1; i <= n; i++) {
            const StrView l = LStrip(lines[i - 1]);
            if (l.len >= closer.len && lower_eq(sv_make(l.ptr, closer.len), str_cstr(&closer))) {
                *end = i;
                break;
            }
        }
        // Unterminated: only the keyword is safely ours to replace.
        str_free(&closer);
        return true;
    }
    str_free(&closer);
    int i = head + 1;
    while (i <= n && ResultsPlainLine(lines[i - 1])) i++;
    // Only when the caller knows this block writes an unquoted body: the
    // lines of one are indistinguishable from the prose that could just
    // as well be sitting under an empty `#+RESULTS:`, and eating that
    // prose on a re-run would be far worse than leaving a stale result.
    if (raw_body && i == head + 1) {
        while (i <= n && ResultsRawLine(lines[i - 1])) i++;
    }
    *end = i - 1;
    return true;
}

void org_splice_results_block(const StrView *lines, size_t nlines, int after_row, const StrView *block, size_t nblock,
                              StrView handling, bool raw_body, StrList *out) {
    if (lower_eq(handling, "none") || lower_eq(handling, "silent")) {
        lines_push_range(out, lines, 0, nlines);
        return;
    }
    int start = 0, end = 0;
    const bool existing = org_find_results_block(lines, nlines, after_row, &start, &end, raw_body);
    const int n = (int)nlines;
    if (!existing || lower_eq(handling, "replace") || handling.len == 0) {
        const int cut_from = existing ? start : after_row + 1;
        const int cut_to = existing ? end : after_row;  // inclusive; `after_row` means "nothing to cut"
        for (int i = 1; i < cut_from; i++) strlist_push(out, lines[i - 1]);
        lines_push_range(out, block, 0, nblock);
        for (int i = cut_to + 1; i <= n; i++) strlist_push(out, lines[i - 1]);
        return;
    }
    // `append`/`prepend` keep the block that is there and add the new
    // body to one end of it -- the keyword line is not repeated.
    const StrView *body = block + (nblock == 0 ? 0 : 1);
    const size_t nbody = nblock == 0 ? 0 : nblock - 1;
    const bool prepend = lower_eq(handling, "prepend"), append = lower_eq(handling, "append");
    for (int i = 1; i <= n; i++) {
        const StrView l = lines[i - 1];
        if (i == start) {
            strlist_push(out, l);
            if (prepend) lines_push_range(out, body, 0, nbody);
            // A keyword with nothing under it has start == end, so an
            // append lands right after it, here.
            if (append && start == end) lines_push_range(out, body, 0, nbody);
            continue;
        }
        strlist_push(out, l);
        if (i == end && append) lines_push_range(out, body, 0, nbody);
    }
}

// --- `:exports`: what an export leaves out --------------------------------

// A `#+begin_...`/`#+end_...` marker, case- and indent-insensitively.
/**
 * @brief Matches a `#+begin_src`/`#+end_src` line.
 * @param line the line to test
 * @param begin true to match the opener, false the closer
 * @param rest receives what follows the `src` word, for the opener (may be NULL)
 * @return true when the line is that marker
 */
static bool IsSrcMarker(StrView line, bool begin, StrView *rest) {
    const StrView l = LStrip(line);
    const char *want = begin ? "#+begin_src" : "#+end_src";
    const size_t wlen = strlen(want);
    if (!lower_starts(l, want)) return false;
    // `#+begin_srcfoo` is not a src block.
    if (l.len > wlen && (isalnum((unsigned char)tolower((unsigned char)l.ptr[wlen])) ||
                         (char)tolower((unsigned char)l.ptr[wlen]) == '_')) {
        return false;
    }
    if (rest != NULL) *rest = Trim(sv_tail(l, wlen));
    return true;
}

/**
 * @brief Splits a `#+begin_src` line's trailer into its language tag and its arguments.
 * @param rest the text after the `src` word
 * @param lang receives the lowercased language tag, "" when the block has none
 * @param args receives the arguments text
 */
static void SplitSrcTrailer(StrView rest, Str *lang, StrView *args) {
    size_t i = 0;
    while (i < rest.len && isspace((unsigned char)rest.ptr[i])) i++;
    if (i >= rest.len || rest.ptr[i] == ':') {
        str_clear(lang);
        *args = sv_tail(rest, i);
        return;
    }
    const size_t start = i;
    while (i < rest.len && !isspace((unsigned char)rest.ptr[i])) i++;
    LowerAsciiInto(sv_sub(rest, start, i - start), lang);
    while (i < rest.len && isspace((unsigned char)rest.ptr[i])) i++;
    *args = sv_tail(rest, i);
}

/**
 * @brief Reads a `#+HEADER:`/`#+HEADERS:` line's arguments.
 * @param line the line to read
 * @param args receives the arguments text
 * @return true when the line is a header-arg keyword line
 */
static bool ParseHeaderKeyword(StrView line, StrView *args) {
    const StrView l = LStrip(line);
    if (lower_starts(l, "#+headers:")) {
        *args = sv_tail(l, 10);
        return true;
    }
    if (lower_starts(l, "#+header:")) {
        *args = sv_tail(l, 9);
        return true;
    }
    return false;
}

// An *affiliated* keyword -- one that belongs to the element below it --
// rather than a document-level one. The distinction matters here: a
// `#+PROPERTY:` line directly above a block is not part of that block,
// and dropping it along with the block would take a file-wide setting
// out with it.
/**
 * @brief Reports whether a line is a keyword affiliated with the element below it.
 * @param line the line to test
 * @return true for `#+NAME:`/`#+CAPTION:`/`#+HEADER:`/`#+ATTR_*:` and friends
 */
static bool IsAffiliatedKeyword(StrView line) {
    const StrView l = LStrip(line);
    if (!at_lit(l, 0, "#+")) return false;
    const size_t colon = sv_find_char(l, ':', 0);
    if (colon == SV_NPOS) return false;
    const StrView key = sv_sub(l, 2, colon - 2);
    if (lower_starts(key, "attr_")) return true;
    return lower_eq(key, "name") || lower_eq(key, "caption") || lower_eq(key, "header") || lower_eq(key, "headers") ||
           lower_eq(key, "label") || lower_eq(key, "plot") || lower_eq(key, "index");
}

typedef ARRAY(StrView) OrgViewArray;

void org_apply_export_gates(const StrView *lines, size_t nlines, StrList *out) {
    const int n = (int)nlines;
    // File-wide `#+PROPERTY: header-args[:<lang>]`, collected first so a
    // block below one of them inherits it the way org says it should.
    OrgViewArray generic_property = ARRAY_INIT;
    StrMap lang_property;  // lowercased lang -> OrgViewArray
    strmap_init(&lang_property, sizeof(OrgViewArray));
    for (size_t li = 0; li < nlines; li++) {
        const StrView l = LStrip(lines[li]);
        if (!lower_starts(l, "#+property:")) continue;
        const StrView body = Trim(sv_tail(l, 11));
        size_t k = 0;
        while (k < body.len && !isspace((unsigned char)body.ptr[k])) k++;
        Str key = LowerAscii(sv_sub(body, 0, k));
        const StrView value = Trim(sv_tail(body, k));
        if (eq_lit(V(&key), "header-args")) {
            array_push(&generic_property, value);
        } else if (at_lit(V(&key), 0, "header-args:")) {
            bool added = false;
            OrgViewArray *arr = (OrgViewArray *)strmap_put(&lang_property, sv_tail(V(&key), 12), &added);
            if (added) memset(arr, 0, sizeof *arr);
            array_push(arr, value);
        }
        str_free(&key);
    }

    OrgViewArray header_layers = ARRAY_INIT;
    OrgViewArray layers = ARRAY_INIT;
    Str lang = STR_INIT, merged_args = STR_INIT, exports = STR_INIT;
    OrgDocResultsOptions ropts;
    org_results_options_init(&ropts);
    int i = 1;
    while (i <= n) {
        StrView rest;
        if (!IsSrcMarker(lines[i - 1], true, &rest)) {
            strlist_push(out, lines[i - 1]);
            i++;
            continue;
        }
        // The contiguous run of affiliated keyword lines above the block
        // belongs to it: they are the block's header, not the prose
        // before it, so they go wherever its code goes.
        int meta_start = i;
        array_clear(&header_layers);
        while (meta_start > 1) {
            const StrView above = lines[meta_start - 2];
            if (!IsAffiliatedKeyword(above)) break;
            StrView args;
            if (ParseHeaderKeyword(above, &args)) array_insert(&header_layers, 0, args);  // document order
            meta_start--;
        }
        int end_row = i;
        while (end_row <= n && !IsSrcMarker(lines[end_row - 1], false, NULL)) end_row++;
        if (end_row > n) {
            // Unterminated: nothing to gate, and dropping to the end of
            // the document on a typo would be unforgivable.
            strlist_push(out, lines[i - 1]);
            i++;
            continue;
        }
        StrView own_args;
        SplitSrcTrailer(rest, &lang, &own_args);
        array_clear(&layers);
        for (size_t k = 0; k < generic_property.len; k++) array_push(&layers, generic_property.items[k]);
        const OrgViewArray *per_lang = (const OrgViewArray *)strmap_get(&lang_property, V(&lang));
        if (per_lang) {
            for (size_t k = 0; k < per_lang->len; k++) array_push(&layers, per_lang->items[k]);
        }
        for (size_t k = 0; k < header_layers.len; k++) array_push(&layers, header_layers.items[k]);
        array_push(&layers, own_args);
        org_merge_header_args(layers.items, layers.len, &merged_args);
        org_header_arg_value(V(&merged_args), SV_LIT("exports"), &exports);
        org_results_options_free(&ropts);
        org_results_options_init(&ropts);
        org_results_options_from(V(&merged_args), V(&lang), &ropts);
        const bool raw_results = org_results_body_is_raw(&ropts);

        // The affiliated lines were already emitted; unwind them when the
        // code they belong to is not being exported.
        if (!org_exports_code(V(&exports))) {
            const int drop = i - meta_start;
            for (int k = 0; k < drop && out->len > 0; k++) str_free(&out->items[--out->len]);
        } else {
            for (int k = i; k <= end_row; k++) strlist_push(out, lines[k - 1]);
        }
        int res_start = 0, res_end = 0;
        const bool has_results = org_find_results_block(lines, nlines, end_row, &res_start, &res_end, raw_results);
        i = has_results ? res_end + 1 : end_row + 1;
        if (has_results && org_exports_results(V(&exports))) {
            for (int k = res_start; k <= res_end; k++) strlist_push(out, lines[k - 1]);
        }
    }
    org_results_options_free(&ropts);
    str_free(&lang);
    str_free(&merged_args);
    str_free(&exports);
    array_free(&header_layers);
    array_free(&layers);
    array_free(&generic_property);
    for (size_t k = 0; k < strmap_len(&lang_property); k++) array_free((OrgViewArray *)strmap_value_at(&lang_property, k));
    strmap_free(&lang_property);
}

// --- LaTeX/math fragments (org_latex_scan) ---------------------------------

// Display-math environments recognized as whole fragments: the amsmath
// family (all of them in the preview's own \usepackage{amsmath} set, so the
// render actually compiles) plus core LaTeX's displaymath/equation/eqnarray.
static const char *const kLatexMathEnvs[] = {"equation", "align",   "alignat",  "gather",
                                             "multline", "flalign", "eqnarray", "displaymath"};

// A fragment is allowed to cross a line break but never an *element*
// boundary, which is what real org-mode's own parser enforces (a fragment
// is an object, and an object lives inside one element). It is also the
// whole safety story for the multi-row delimiter forms: an unbalanced `$$`
// reaches the end of its paragraph and stops, instead of swallowing every
// row below it into one image. A blank line is additionally a `\par`, which
// no math mode accepts.
//
// A headline and a `#+keyword:` line are elements in their own right, so
// they are scanned -- `* Background: \(t\)-SNE` and `#+caption: $x^2$` both
// preview in org -- but only ever on their own, never joined to the rows
// around them.
/** @brief Reports whether a row is an element of its own, which a fragment may not be joined across. */
static bool LatexStandaloneRow(StrView line) {
    const StrView t = Trim(line);
    return IsAnyHeadlineLine(line) || (t.len >= 2 && t.ptr[0] == '#' && t.ptr[1] == '+');
}

/** @brief Reports whether a row holds nothing a fragment could start in. */
static bool LatexBlankRow(StrView line) { return Trim(line).len == 0; }

/** @brief Compares two strings for equality ignoring ASCII case, at an offset in the first. */
static bool LatexEqCiAt(StrView s, size_t pos, const char *lit) {
    const size_t n = strlen(lit);
    if (pos + n > s.len) return false;
    for (size_t k = 0; k < n; k++) {
        if (tolower((unsigned char)s.ptr[pos + k]) != tolower((unsigned char)lit[k])) return false;
    }
    return true;
}

/** @brief Checks whether a line is a `#+`-keyword line whose keyword starts with `marker`. */
static bool LatexKeywordLine(StrView line, const char *marker) {
    const StrView t = Trim(line);
    return t.len >= strlen(marker) + 2 && t.ptr[0] == '#' && t.ptr[1] == '+' && LatexEqCiAt(t, 2, marker);
}

/** @brief Checks whether a line opens or closes an org block (`#+begin_<name>` / `#+end_<name>`). */
static bool LatexBlockMarker(StrView line, const char *marker) {
    if (!LatexKeywordLine(line, marker)) return false;
    const StrView t = Trim(line);
    // `#+begin_src`, not a bare `#+begin_`: the block's own name has to be
    // there, the same requirement the rest of mep's block matching makes.
    const size_t m = strlen(marker);
    return t.len > m + 2 && isalpha((unsigned char)t.ptr[m + 2]);
}

/** @brief Checks whether a line is a standalone `#+BEGIN_LATEX` line (nothing after the keyword). */
static bool IsLatexBlockOpen(StrView line) {
    static const char kKeyword[] = "BEGIN_LATEX";
    return LatexKeywordLine(line, kKeyword) && Trim(line).len == sizeof kKeyword - 1 + 2;
}

/** @brief Checks whether a line is a standalone `#+begin_pseudocode` line (nothing after the keyword). */
static bool IsPseudocodeBlockOpen(StrView line) {
    static const char kKeyword[] = "BEGIN_PSEUDOCODE";
    return LatexKeywordLine(line, kKeyword) && Trim(line).len == sizeof kKeyword - 1 + 2;
}

/**
 * @brief The display maths a `#+begin_pseudocode` block's body typesets as.
 * @param inner The rows between the block's markers.
 * @param n How many there are.
 * @param out Set to one left-aligned array row per non-blank line, as `\[...\]`; "" for a body with none.
 *
 * The block is the wiki's own convention (the `pcode` snippet writes it):
 * one LaTeX math-mode statement per line, indented with `\quad`, words in
 * `\text{}`. Its exporter keeps the non-blank lines, strips any trailing
 * `\\` so a row is not doubled, and sets them as the rows of a
 * left-aligned array -- so the preview does the same, or it would show
 * a different picture from the page.
 */
static void PseudocodeDisplayBody(const StrView *inner, size_t n, Str *out) {
    Str rows = STR_INIT;
    for (size_t i = 0; i < n; i++) {
        StrView l = Trim(inner[i]);
        if (l.len >= 2 && l.ptr[l.len - 2] == '\\' && l.ptr[l.len - 1] == '\\') l = Trim(sv_sub(l, 0, l.len - 2));
        if (l.len == 0) continue;
        if (rows.len) str_append_cstr(&rows, " \\\\\n");
        str_append(&rows, l);
    }
    str_clear(out);
    if (rows.len) {
        str_append_cstr(out, "\\[\\begin{array}{l}\n");
        str_append(out, V(&rows));
        str_append_cstr(out, "\n\\end{array}\\]");
    }
    str_free(&rows);
}

/** @brief Checks whether a line is a `#+BEGIN_SRC latex` line. */
static bool IsSrcLatexOpen(StrView line) {
    static const char kKeyword[] = "BEGIN_SRC";
    if (!LatexKeywordLine(line, kKeyword)) return false;
    const StrView t = Trim(line);
    // The language argument has to be separated from the keyword, so
    // `#+begin_srclatex` is not a latex block.
    size_t i = sizeof kKeyword - 1 + 2;
    const size_t before_ws = i;
    while (i < t.len && isspace((unsigned char)t.ptr[i])) i++;
    return i > before_ws && LatexEqCiAt(t, i, "latex");
}

/**
 * @brief If a trimmed line opens a display-math environment, returns the environment name as written.
 * @param trimmed The whitespace-trimmed line to check.
 * @return The name (star included), or an empty view when this isn't a display-math `\begin` line.
 */
static StrView LatexMathEnvOpen(StrView trimmed) {
    static const char kBegin[] = "\\begin{";
    const size_t blen = sizeof kBegin - 1;
    StrView none = sv_make("", 0);
    if (!at_lit(trimmed, 0, kBegin)) return none;
    const size_t close = sv_find_char(trimmed, '}', blen);
    if (close == SV_NPOS) return none;
    const StrView name = sv_sub(trimmed, blen, close - blen);
    StrView base = name;
    if (base.len && base.ptr[base.len - 1] == '*') base.len--;
    for (size_t k = 0; k < sizeof kLatexMathEnvs / sizeof kLatexMathEnvs[0]; k++) {
        if (eq_lit(base, kLatexMathEnvs[k])) return name;
    }
    return none;
}

// One paragraph's rows, flattened into a single string so a delimiter scan
// can cross a line break: `text` is the rows joined with '\n', and
// `row_start[k]` is where row `first_row + k` begins in it.
typedef struct LatexScanRun {
    Str text;
    int first_row;
    ARRAY(size_t) row_start;
} LatexScanRun;

/** @brief The 1-based row an offset into a run's flattened text falls on. */
static int LatexRunRow(const LatexScanRun *run, size_t off) {
    size_t lo = 0, hi = run->row_start.len - 1;
    while (lo < hi) {
        const size_t mid = (lo + hi + 1) / 2;
        if (run->row_start.items[mid] <= off) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return run->first_row + (int)lo;
}

/**
 * @brief Finds the `$..$` fragment opening at an offset, if this bare `$` really opens one.
 * @param text The run's flattened text.
 * @param i The offset of the candidate opening `$`.
 * @return The offset one past the closing `$`, or 0 when this `$` opens nothing.
 *
 * Bare `$` is the one math delimiter that is also ordinary punctuation, so
 * it is the only one that needs rules about its neighbours, and each of
 * these earns its keep against real documents:
 *   - The character just inside either delimiter is neither blank nor
 *     sentence punctuation, so "$ 5" opens nothing and
 *     "($H_{ii} \mathrel{+}= $ =damping=" does not close at that second `$`.
 *   - The character after the closer is not a digit, which is what keeps
 *     "$5 and $10" from typesetting "5 and " as a formula. (Org is stricter
 *     -- it wants punctuation or whitespace there -- but that also refuses
 *     the `$t$/$p$` and `$R^2$/RMSE` that prose about statistics is full of,
 *     which are real formulae and do render here.)
 *   - The body holds no `$` of its own, org's rule and the one that keeps a
 *     failed guess from becoming a wild one: a candidate closer that fails
 *     the tests above *ends* the search rather than being stepped over, so
 *     "$\sim$8500 evaluations" cannot reach for a closer on the next line
 *     and swallow the sentence in between.
 *
 * One embedded line break, org's own limit for this delimiter and no
 * accident: at two the guess stops being a guess about a formula and starts
 * being a guess about a whole paragraph.
 */
static size_t LatexDollarSpan(StrView text, size_t i) {
    const size_t n = text.len;
    // What may not sit just inside either delimiter.
    static const char kNotInside[] = " \t\r\n,;.$";
    const char next_char = (i + 1 < n) ? text.ptr[i + 1] : '\0';
    if (next_char == '\0' || cset_has(kNotInside, next_char)) return 0;
    int newlines = 0;
    for (size_t s = i + 1; s < n; s++) {
        if (text.ptr[s] == '\n') {
            if (++newlines > 1) return 0;
            continue;
        }
        if (text.ptr[s] != '$') continue;
        const char prev_char = text.ptr[s - 1];
        const char after_char = (s + 1 < n) ? text.ptr[s + 1] : '\0';
        if (cset_has(kNotInside, prev_char)) return 0;
        if (isdigit((unsigned char)after_char)) return 0;
        return s + 1;
    }
    return 0;
}

/**
 * @brief Finds the fragment opening at an offset in a run's flattened text.
 * @param text The run's flattened text.
 * @param i The offset to test as a fragment start.
 * @return The offset one past the fragment's closing delimiter, or 0 when nothing opens at `i`.
 */
static size_t LatexFragmentEnd(StrView text, size_t i) {
    // `$$` before the bare `$` below, so a display fragment is never read
    // as an empty inline one.
    static const char *const kPairs[][2] = {{"\\[", "\\]"}, {"$$", "$$"}, {"\\(", "\\)"}};
    for (size_t k = 0; k < 3; k++) {
        const size_t open_len = strlen(kPairs[k][0]);
        if (!at_lit(text, i, kPairs[k][0])) continue;
        const size_t close = sv_find(text, sv_from_cstr(kPairs[k][1]), i + open_len);
        // `$$$$` and `\[\]` are not fragments: there is nothing between the
        // delimiters to typeset.
        if (close == SV_NPOS || close == i + open_len) return 0;
        return close + strlen(kPairs[k][1]);
    }
    if (text.ptr[i] == '$') return LatexDollarSpan(text, i);
    return 0;
}

static void latex_block_push(OrgDocLatexFragments *out, int start_row, int end_row, StrView body) {
    OrgDocLatexBlock b;
    b.start_row = start_row;
    b.end_row = end_row;
    b.body = str_from(body);
    array_push(&out->blocks, b);
}

static int cmp_latex_block(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const OrgDocLatexBlock *x = (const OrgDocLatexBlock *)a, *y = (const OrgDocLatexBlock *)b;
    return x->start_row < y->start_row ? -1 : (x->start_row > y->start_row ? 1 : 0);
}

void org_latex_fragments_free(OrgDocLatexFragments *f) {
    for (size_t i = 0; i < f->blocks.len; i++) str_free(&f->blocks.items[i].body);
    array_free(&f->blocks);
    for (size_t i = 0; i < f->inlines.len; i++) {
        str_free(&f->inlines.items[i].body);
        array_free(&f->inlines.items[i].parts);
    }
    array_free(&f->inlines);
}

void org_latex_scan(const StrView *lines, size_t nlines, OrgDocLatexFragments *out) {
    const int n = (int)nlines;
#define LINE_AT(row) (lines[(row) - 1])
    // Rows a block form has already claimed, or that sit inside a
    // non-LaTeX `#+begin_X`, are not scanned for delimiters afterwards.
    bool *scannable = (bool *)malloc((size_t)n + 1);
    for (int r = 0; r <= n; r++) scannable[r] = true;
#define CLAIM(from, to)                                                                \
    do {                                                                               \
        for (int r_ = (from) < 1 ? 1 : (from); r_ <= (to) && r_ <= n; r_++) scannable[r_] = false; \
    } while (0)

    Str body = STR_INIT, close = STR_INIT;
    OrgViewArray inner = ARRAY_INIT;

    // Pass 1: the block forms -- a LaTeX block, a `latex` src block, or a
    // display-math environment -- each of which is a whole fragment on its
    // own rows, and each of which takes those rows out of the delimiter
    // scan below.
    int row = 1;
    while (row <= n) {
        const StrView line = LINE_AT(row);
        const StrView trimmed = Trim(line);

        // A pseudocode block is LaTeX in all but name: its whole body is
        // one display, so it previews as one (PseudocodeDisplayBody).
        if (IsPseudocodeBlockOpen(line)) {
            array_clear(&inner);
            int j = row + 1;
            while (j <= n && !LatexKeywordLine(LINE_AT(j), "END_PSEUDOCODE")) {
                array_push(&inner, LINE_AT(j));
                j++;
            }
            str_clear(&body);
            if (j <= n) PseudocodeDisplayBody(inner.items, inner.len, &body);
            if (body.len) latex_block_push(out, row, j, V(&body));
            // Never prose, rendered or not.
            CLAIM(row, j);
            row = j + 1;
            continue;
        }

        // A `#+begin_X ... #+end_X` block that isn't itself LaTeX is
        // literal text, so nothing inside it is a math fragment: a `$` in
        // `iris$Sepal.Length` in an R block, every `$var` in a shell
        // block, or a `$` in a `#+begin_example` of shell output would all
        // otherwise open one.
        if (!IsLatexBlockOpen(line) && !IsSrcLatexOpen(line) && LatexBlockMarker(line, "begin_")) {
            int j = row + 1;
            while (j <= n && !LatexBlockMarker(LINE_AT(j), "end_")) j++;
            CLAIM(row, j);
            row = j + 1;
            continue;
        }

        str_clear(&body);
        int end_row = 0;
        StrView env;
        if (IsLatexBlockOpen(line) || IsSrcLatexOpen(line)) {
            const char *close_kw = IsSrcLatexOpen(line) ? "END_SRC" : "END_LATEX";
            array_clear(&inner);
            int j = row + 1;
            while (j <= n && !LatexKeywordLine(LINE_AT(j), close_kw)) {
                array_push(&inner, LINE_AT(j));
                j++;
            }
            if (j <= n) {
                for (size_t k = 0; k < inner.len; k++) {
                    if (k > 0) str_push(&body, '\n');
                    str_append(&body, inner.items[k]);
                }
                end_row = j;
            }
        } else if ((env = LatexMathEnvOpen(trimmed)).len != 0) {
            // The whole environment, `\begin`/`\end` lines included, is the
            // body -- unlike a delimiter pair there is nothing to re-wrap,
            // it already compiles as written.
            str_set(&close, SV_LIT("\\end{"));
            str_append(&close, env);
            str_push(&close, '}');
            if (trimmed.len > close.len && sv_ends_with(trimmed, V(&close))) {
                str_set(&body, trimmed);
                end_row = row;
            } else {
                Str acc = str_from(line);
                int j = row + 1;
                while (j <= n && !sv_eq(Trim(LINE_AT(j)), V(&close))) {
                    str_push(&acc, '\n');
                    str_append(&acc, LINE_AT(j));
                    j++;
                }
                if (j <= n) {
                    str_push(&acc, '\n');
                    str_append(&acc, LINE_AT(j));
                    str_set(&body, V(&acc));
                    end_row = j;
                }
                str_free(&acc);
            }
        }

        if (body.len == 0) {
            row++;
            continue;
        }
        latex_block_push(out, row, end_row, V(&body));
        CLAIM(row, end_row);
        row = end_row + 1;
    }

    // Pass 2: the delimiter forms, one element at a time -- each maximal
    // stretch of scannable rows that belong to the same element is
    // flattened and scanned as a single string, which is what lets a
    // fragment cross a line break without letting it cross anything else.
    LatexScanRun run;
    memset(&run, 0, sizeof run);
    row = 1;
    while (row <= n) {
        if (!scannable[row] || LatexBlankRow(LINE_AT(row))) {
            row++;
            continue;
        }
        str_clear(&run.text);
        array_clear(&run.row_start);
        run.first_row = row;
#define TAKE_ROW()                                         \
    do {                                                   \
        if (run.row_start.len) str_push(&run.text, '\n');  \
        array_push(&run.row_start, run.text.len);          \
        str_append(&run.text, LINE_AT(row));               \
        row++;                                             \
    } while (0)
        // A standalone row is a run of exactly one: it is scanned, but
        // nothing pairs across its edges.
        const bool standalone = LatexStandaloneRow(LINE_AT(row));
        TAKE_ROW();
        if (!standalone) {
            while (row <= n && scannable[row] && !LatexBlankRow(LINE_AT(row)) && !LatexStandaloneRow(LINE_AT(row))) {
                TAKE_ROW();
            }
        }
#undef TAKE_ROW

        const StrView text = V(&run.text);
        size_t i = 0;
        while (i < text.len) {
            const size_t frag_end = LatexFragmentEnd(text, i);
            if (frag_end == 0) {
                i++;
                continue;
            }
            const int start_row = LatexRunRow(&run, i);
            const int stop_row = LatexRunRow(&run, frag_end - 1);
            const size_t start_base = run.row_start.items[start_row - run.first_row];
            const size_t stop_base = run.row_start.items[stop_row - run.first_row];
            const int col_start = (int)(i - start_base) + 1;
            const int col_end = (int)(frag_end - stop_base) + 1;
            // A fragment with nothing but whitespace outside it on its
            // first and last row is a block: the preview replaces those
            // rows with the render, so a display equation is not squeezed
            // into a line of prose's worth of height. Anything else shares
            // its rows with text and is drawn into its own columns.
            const bool starts_row = Trim(sv_sub(LINE_AT(start_row), 0, (size_t)col_start - 1)).len == 0;
            const bool ends_row = Trim(sv_tail(LINE_AT(stop_row), (size_t)col_end - 1)).len == 0;
            if (starts_row && ends_row) {
                latex_block_push(out, start_row, stop_row, sv_sub(text, i, frag_end - i));
            } else {
                OrgDocLatexInline frag;
                memset(&frag, 0, sizeof frag);
                frag.body = str_from(sv_sub(text, i, frag_end - i));
                for (int r = start_row; r <= stop_row; r++) {
                    OrgLatexInlinePart part;
                    part.row = r;
                    part.col_start = (r == start_row) ? col_start : 1;
                    part.col_end = (r == stop_row) ? col_end : (int)LINE_AT(r).len + 1;
                    array_push(&frag.parts, part);
                }
                array_push(&out->inlines, frag);
            }
            i = frag_end;
        }
    }
    str_free(&run.text);
    array_free(&run.row_start);

    // Pass 2 walks paragraphs, pass 1 walked rows, so the two lists have to
    // be merged back into document order for the callers that care (the
    // preview's fold provider, and every test that reads blocks[0]).
    sort_stable(out->blocks.items, out->blocks.len, sizeof *out->blocks.items, cmp_latex_block, NULL);
    str_free(&body);
    str_free(&close);
    array_free(&inner);
    free(scannable);
#undef CLAIM
#undef LINE_AT
}

// --- Literal (non-prose) regions (org_literal_spans) -----------------------

// The greater-block types whose contents are literal rather than prose.
// `quote`, `verse`, `center`, `abstract` and any other block are prose and
// are deliberately absent: fencing text does not stop it being text.
static const char *const kOrgLiteralBlocks[] = {"src", "example", "export"};

/**
 * @brief Reports whether a line opens a literal greater block (`src`, `example` or `export`).
 * @param line The line to check.
 * @return true when the line opens such a block.
 */
static bool OrgLiteralBlockOpen(StrView line) {
    static const char kBegin[] = "begin_";
    if (!LatexKeywordLine(line, kBegin)) return false;
    const StrView t = Trim(line);
    const size_t name_start = sizeof kBegin - 1 + 2;
    size_t i = name_start;
    while (i < t.len && (isalnum((unsigned char)t.ptr[i]) || t.ptr[i] == '-')) i++;
    const StrView name = sv_sub(t, name_start, i - name_start);
    for (size_t k = 0; k < sizeof kOrgLiteralBlocks / sizeof kOrgLiteralBlocks[0]; k++) {
        if (lower_eq(name, kOrgLiteralBlocks[k])) return true;
    }
    return false;
}

// A fixed-width row: org's literal-output element, written as a line whose
// first non-blank is a colon followed by a space (or nothing at all). The
// space is what tells it apart from a drawer line such as `:PROPERTIES:`.
/** @brief Reports whether a row is an org fixed-width (literal output) row. */
static bool OrgFixedWidthRow(StrView line) {
    const StrView t = Trim(line);
    return eq_lit(t, ":") || (t.len >= 2 && t.ptr[0] == ':' && t.ptr[1] == ' ');
}

/**
 * @brief Appends every inline `=verbatim=`/`~code~` span on a row.
 * @param line The row's text.
 * @param row The row's 1-based number.
 * @param out Receives one span per code object found.
 *
 * Org's own rule for these two markers, kept deliberately narrow because a
 * bare `=` and a bare `~` are both ordinary characters: the opening marker
 * is preceded by the start of the line or by whitespace or opening
 * punctuation, the closing one is followed by the end of the line or by
 * whitespace or closing punctuation, and neither the character just inside
 * the markers may be whitespace. Anything looser turns `x = y` and a
 * `~/path` into code.
 */
static void AddOrgCodeSpans(StrView line, int row, OrgLiteralSpanArray *out) {
    static const char kPre[] = " \t-(['\"{";
    static const char kPost[] = " \t-.,:!?;')\"}[";
    const size_t n = line.len;
    size_t i = 0;
    while (i < n) {
        const char marker = line.ptr[i];
        if (marker != '=' && marker != '~') {
            i++;
            continue;
        }
        const bool pre_ok = (i == 0) || cset_has(kPre, line.ptr[i - 1]);
        const char inside = (i + 1 < n) ? line.ptr[i + 1] : '\0';
        if (!pre_ok || inside == '\0' || isspace((unsigned char)inside)) {
            i++;
            continue;
        }
        size_t close = SV_NPOS;
        for (size_t s = i + 1; s < n; s++) {
            if (line.ptr[s] != marker) continue;
            if (isspace((unsigned char)line.ptr[s - 1])) continue;
            const char after = (s + 1 < n) ? line.ptr[s + 1] : '\0';
            if (after != '\0' && !cset_has(kPost, after)) continue;
            close = s;
            break;
        }
        if (close == SV_NPOS) {
            i++;
            continue;
        }
        OrgLiteralSpan sp;
        sp.row = row;
        sp.col_start = (int)i + 1;
        sp.col_end = (int)close + 2;
        array_push(out, sp);
        i = close + 1;
    }
}

static void whole_row(const StrView *lines, int row, OrgLiteralSpanArray *out) {
    OrgLiteralSpan sp;
    sp.row = row;
    sp.col_start = 1;
    sp.col_end = (int)lines[row - 1].len + 1;
    array_push(out, sp);
}

void org_literal_spans(const StrView *lines, size_t nlines, OrgLiteralSpanArray *out) {
    const int n = (int)nlines;
    int row = 1;
    while (row <= n) {
        const StrView line = lines[row - 1];
        if (OrgLiteralBlockOpen(line)) {
            // The `#+end_` row closes it, whatever its name -- an org file
            // with mismatched markers is already broken, and treating the
            // first `#+end_` as the close is what every other block walk in
            // mep does. An unterminated block runs to the end of the
            // document, which is also what it looks like on screen.
            whole_row(lines, row, out);
            int j = row + 1;
            while (j <= n && !LatexBlockMarker(lines[j - 1], "end_")) {
                whole_row(lines, j, out);
                j++;
            }
            if (j <= n) whole_row(lines, j, out);
            row = j + 1;
            continue;
        }
        if (OrgFixedWidthRow(line)) {
            whole_row(lines, row, out);
            row++;
            continue;
        }
        AddOrgCodeSpans(line, row, out);
        row++;
    }
}
