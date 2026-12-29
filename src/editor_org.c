// The editor's Org line parsers and outline queries (editor_org.h).

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "editor_org.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/mt19937.h"
#include "editor_org_cards.h"
#include "editor_overlay.h"
#include "editor_state.h"
#include "notebook_doc.h"

static bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'; }
static bool IsDigit(char c) { return c >= '0' && c <= '9'; }
static bool IsAlpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool IsAlnum(char c) { return IsDigit(c) || IsAlpha(c); }
static char Upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }

// --- OrgHeadlineParse ------------------------------------------------------------------

void org_headline_parse_init(OrgHeadlineParse *h) {
    h->is_headline = false;
    h->level = 0;
    str_init(&h->todo);
    h->has_todo = false;
    str_init(&h->priority);
    h->has_priority = false;
    str_init(&h->title);
    str_init(&h->tags);
    h->has_tags = false;
}

void org_headline_parse_free(OrgHeadlineParse *h) {
    str_free(&h->todo);
    str_free(&h->priority);
    str_free(&h->title);
    str_free(&h->tags);
    org_headline_parse_init(h);
}

void org_headline_parse_copy(OrgHeadlineParse *dst, const OrgHeadlineParse *src) {
    if (dst == src) return;
    dst->is_headline = src->is_headline;
    dst->level = src->level;
    str_set(&dst->todo, str_view(&src->todo));
    dst->has_todo = src->has_todo;
    str_set(&dst->priority, str_view(&src->priority));
    dst->has_priority = src->has_priority;
    str_set(&dst->title, str_view(&src->title));
    str_set(&dst->tags, str_view(&src->tags));
    dst->has_tags = src->has_tags;
}

void org_headline_parse_move(OrgHeadlineParse *dst, OrgHeadlineParse *src) {
    if (dst == src) return;
    org_headline_parse_free(dst);
    *dst = *src;
    org_headline_parse_init(src);
}

// --- Headlines ---------------------------------------------------------------------------

static bool IsOrgTagChar(char c) { return IsAlnum(c) || c == '_' || c == ':' || c == '@'; }

// mep_org_parse_headline's own `:([%w_:@]+):%s*$` port. Uses "leftmost
// colon within the trailing run of tag-class characters" as the opening
// delimiter -- Lua's own leftmost-then-greedy match for every realistic
// headline; no attempt at full regex backtracking for a pathological title
// with other colons positioned to make that leftmost choice fail.
bool editor_org_extract_tags(StrView rest, StrView *tags, size_t *start) {
    size_t end_pos = rest.len;
    while (end_pos > 0 && IsSpace(rest.ptr[end_pos - 1])) end_pos--;
    if (end_pos == 0 || rest.ptr[end_pos - 1] != ':') return false;
    size_t run_start = end_pos - 1;
    while (run_start > 0 && IsOrgTagChar(rest.ptr[run_start - 1])) run_start--;
    size_t open = run_start;
    while (open < end_pos - 1 && rest.ptr[open] != ':') open++;
    // No room for a non-empty capture. (Unsigned, as the C++ port had it: a
    // lone ":" passes, and its tags are whatever follows it.)
    if (open >= end_pos - 2) return false;
    const size_t from = open + 1, len = (end_pos - 1) - (open + 1);
    *tags = sv_sub(rest, from, len > rest.len - from ? rest.len - from : len);
    *start = open;
    return true;
}

void editor_org_parse_headline(StrView line, const StrView *keywords, size_t n_keywords, OrgHeadlineParse *h) {
    org_headline_parse_free(h);
    size_t i = 0;
    while (i < line.len && line.ptr[i] == '*') i++;
    if (i == 0) return;
    const size_t stars = i;
    size_t ws_end = i;
    while (ws_end < line.len && IsSpace(line.ptr[ws_end])) ws_end++;
    if (ws_end == stars) return;  // %s+ requires at least one whitespace char
    StrView rest = sv_tail(line, ws_end);
    h->is_headline = true;
    h->level = (int)stars;
    for (size_t k = 0; k < n_keywords; k++) {
        const StrView kw = keywords[k];
        if (rest.len >= kw.len + 1 && memcmp(rest.ptr, kw.ptr, kw.len) == 0 && rest.ptr[kw.len] == ' ') {
            str_set(&h->todo, kw);
            h->has_todo = true;
            rest = sv_tail(rest, kw.len + 1);
            break;
        }
    }
    if (rest.len >= 4 && rest.ptr[0] == '[' && rest.ptr[1] == '#' && IsAlpha(rest.ptr[2]) && rest.ptr[3] == ']') {
        str_set(&h->priority, sv_sub(rest, 2, 1));
        h->has_priority = true;
        size_t p = 4;
        while (p < rest.len && IsSpace(rest.ptr[p])) p++;
        rest = sv_tail(rest, p);
    }
    StrView tags;
    size_t tag_block_start = 0;
    if (editor_org_extract_tags(rest, &tags, &tag_block_start)) {
        str_set(&h->tags, tags);
        h->has_tags = true;
        size_t te = tag_block_start;
        while (te > 0 && IsSpace(rest.ptr[te - 1])) te--;
        str_set(&h->title, sv_sub(rest, 0, te));
    } else {
        str_set(&h->title, rest);
    }
}

// --- Drawer and clock lines --------------------------------------------------------------

// Only `tag`, modulo surrounding whitespace.
static bool IsTagLine(StrView line, const char *tag) {
    size_t i = 0;
    while (i < line.len && IsSpace(line.ptr[i])) i++;
    const size_t n = strlen(tag);
    if (line.len - i < n || memcmp(line.ptr + i, tag, n) != 0) return false;
    i += n;
    while (i < line.len && IsSpace(line.ptr[i])) i++;
    return i == line.len;
}

bool editor_org_is_logbook_open_line(StrView line) { return IsTagLine(line, ":LOGBOOK:"); }
bool editor_org_is_properties_open_line(StrView line) { return IsTagLine(line, ":PROPERTIES:"); }
bool editor_org_is_drawer_end_line(StrView line) { return IsTagLine(line, ":END:"); }

// `^%s*:([%w_]+):`; *after is the offset past the second colon.
static bool MatchKey(StrView line, StrView *key, size_t *after) {
    size_t i = 0;
    while (i < line.len && IsSpace(line.ptr[i])) i++;
    if (i >= line.len || line.ptr[i] != ':') return false;
    i++;
    const size_t key_start = i;
    while (i < line.len && (IsAlnum(line.ptr[i]) || line.ptr[i] == '_')) i++;
    if (i == key_start) return false;
    const size_t key_end = i;
    if (i >= line.len || line.ptr[i] != ':') return false;
    *key = sv_sub(line, key_start, key_end - key_start);
    *after = i + 1;
    return true;
}

bool editor_org_match_property_line(StrView line, StrView *key, StrView *value) {
    size_t i = 0;
    if (!MatchKey(line, key, &i)) return false;
    while (i < line.len && IsSpace(line.ptr[i])) i++;
    *value = sv_tail(line, i);
    return true;
}

bool editor_org_match_drawer_key_prefix(StrView line, StrView *key) {
    size_t after = 0;
    return MatchKey(line, key, &after);
}

bool editor_org_equals_ignore_case(StrView a, StrView b) {
    if (a.len != b.len) return false;
    for (size_t i = 0; i < a.len; i++)
        if (Upper(a.ptr[i]) != Upper(b.ptr[i])) return false;
    return true;
}

// Exactly `count` decimal digits at `pos`.
static bool MatchDigits(StrView s, size_t pos, int count, int *out) {
    if (pos + (size_t)count > s.len) return false;
    int val = 0;
    for (int k = 0; k < count; k++) {
        const char c = s.ptr[pos + (size_t)k];
        if (!IsDigit(c)) return false;
        val = val * 10 + (c - '0');
    }
    *out = val;
    return true;
}

bool editor_org_parse_clock_timestamp(StrView s, int *y, int *mo, int *d, int *hh, int *mm) {
    for (size_t pos = 0; pos <= s.len; pos++) {
        size_t i = pos;
        if (!MatchDigits(s, i, 4, y)) continue;
        i += 4;
        if (i >= s.len || s.ptr[i] != '-') continue;
        i++;
        if (!MatchDigits(s, i, 2, mo)) continue;
        i += 2;
        if (i >= s.len || s.ptr[i] != '-') continue;
        i++;
        if (!MatchDigits(s, i, 2, d)) continue;
        i += 2;
        if (i >= s.len || s.ptr[i] != ' ') continue;
        i++;
        const size_t wd_start = i;
        while (i < s.len && IsAlpha(s.ptr[i])) i++;
        if (i == wd_start) continue;
        if (i >= s.len || s.ptr[i] != ' ') continue;
        i++;
        if (!MatchDigits(s, i, 2, hh)) continue;
        i += 2;
        if (i >= s.len || s.ptr[i] != ':') continue;
        i++;
        if (!MatchDigits(s, i, 2, mm)) continue;
        return true;
    }
    return false;
}

bool editor_org_match_clock_duration(StrView line, int *total_minutes) {
    size_t end_pos = line.len;
    while (end_pos > 0 && IsSpace(line.ptr[end_pos - 1])) end_pos--;
    if (end_pos < 2) return false;
    if (!IsDigit(line.ptr[end_pos - 1]) || !IsDigit(line.ptr[end_pos - 2])) return false;
    const int h2 = (line.ptr[end_pos - 2] - '0') * 10 + (line.ptr[end_pos - 1] - '0');
    size_t p = end_pos - 2;
    if (p == 0 || line.ptr[p - 1] != ':') return false;
    p--;
    const size_t h1_end = p;
    while (p > 0 && IsDigit(line.ptr[p - 1])) p--;
    if (p == h1_end) return false;
    // (The C++ port's std::stoi threw on an out-of-range hour count; that
    // line is now just not a duration.)
    long long h1 = 0;
    for (size_t k = p; k < h1_end; k++) {
        h1 = h1 * 10 + (line.ptr[k] - '0');
        if (h1 > INT_MAX) return false;
    }
    size_t q = p;
    while (q > 0 && IsSpace(line.ptr[q - 1])) q--;
    if (q < 2 || line.ptr[q - 2] != '=' || line.ptr[q - 1] != '>') return false;
    // (The total wraps as the int arithmetic it replaces did not: kept in
    // range by saturating.)
    const long long total = h1 * 60 + h2;
    *total_minutes = total > INT_MAX ? INT_MAX : (int)total;
    return true;
}

// --- Outline queries -------------------------------------------------------------------------

static bool IsHeadline(StrView line, const StrView *keywords, size_t n_keywords, int *level) {
    OrgHeadlineParse h;
    org_headline_parse_init(&h);
    editor_org_parse_headline(line, keywords, n_keywords, &h);
    const bool is = h.is_headline;
    if (level) *level = h.level;
    org_headline_parse_free(&h);
    return is;
}

int editor_org_current_headline_row(const StrView *lines, size_t n, int row, const StrView *keywords, size_t n_keywords) {
    for (int i = row; i >= 1; i--) {
        if (i > (int)n) continue;
        if (IsHeadline(lines[i - 1], keywords, n_keywords, NULL)) return i;
    }
    return 0;
}

int editor_org_subtree_end(const StrView *lines, size_t n, int row, const StrView *keywords, size_t n_keywords) {
    int level = 0;
    if (row >= 1 && row <= (int)n) {
        int l = 0;
        if (IsHeadline(lines[row - 1], keywords, n_keywords, &l)) level = l;
    }
    // (From row 1 at the earliest: the C++ port read before the first line
    // for a negative row.)
    for (int i = row + 1 < 1 ? 1 : row + 1; i <= (int)n; i++) {
        int l = 0;
        if (IsHeadline(lines[i - 1], keywords, n_keywords, &l) && l <= level) return i;
    }
    return (int)n + 1;
}

bool editor_org_property_get(const StrView *lines, size_t n, int row, StrView key, const StrView *keywords, size_t n_keywords,
                             StrView *value) {
    if (row <= 0) return false;
    const int e = editor_org_subtree_end(lines, n, row, keywords, n_keywords);
    bool in_drawer = false;
    for (int i = row + 1; i <= e - 1; i++) {
        if (i < 1 || i > (int)n) continue;
        const StrView line = lines[i - 1];
        if (editor_org_is_properties_open_line(line)) {
            in_drawer = true;
        } else if (editor_org_is_drawer_end_line(line)) {
            break;
        } else if (in_drawer) {
            StrView k, v;
            if (editor_org_match_property_line(line, &k, &v) && editor_org_equals_ignore_case(k, key)) {
                *value = v;
                return true;
            }
        }
    }
    return false;
}

// --- Small line matchers -----------------------------------------------------------------------

bool editor_org_matches_glob(StrView name, StrView glob) {
    size_t n = 0, g = 0, star_g = SIZE_MAX, star_n = 0;
    while (n < name.len) {
        if (g < glob.len && glob.ptr[g] == '*') {
            star_g = g++;
            star_n = n;
        } else if (g < glob.len && glob.ptr[g] == name.ptr[n]) {
            g++;
            n++;
        } else if (star_g != SIZE_MAX) {
            g = star_g + 1;
            n = ++star_n;
        } else {
            return false;
        }
    }
    while (g < glob.len && glob.ptr[g] == '*') g++;
    return g == glob.len;
}

bool editor_org_match_planning_tag(StrView line, StrView tag, StrView *inside) {
    const size_t pos = sv_find(line, tag, 0);
    if (pos == SV_NPOS) return false;
    size_t i = pos + tag.len;
    while (i < line.len && IsSpace(line.ptr[i])) i++;
    if (i >= line.len || line.ptr[i] != '<') return false;
    const size_t start = i + 1;
    const size_t close = sv_find_char(line, '>', start);
    if (close == SV_NPOS || close == start) return false;
    *inside = sv_sub(line, start, close - start);
    return true;
}

bool editor_org_has_org_extension(StrView name) { return sv_ends_with(name, SV_LIT(".org")); }

static size_t SkipWsFrom(StrView s, size_t pos) {
    while (pos < s.len && IsSpace(s.ptr[pos])) pos++;
    return pos;
}

bool editor_org_match_title_keyword(StrView line, StrView *title) {
    if (line.len < 2 || line.ptr[0] != '#' || line.ptr[1] != '+') return false;
    if (line.len < 8) return false;
    static const char kTitle[] = "TITLE:";
    for (size_t k = 0; k < 6; k++)
        if (Upper(line.ptr[2 + k]) != kTitle[k]) return false;
    *title = sv_tail(line, SkipWsFrom(line, 8));
    return true;
}

bool editor_org_match_id_property(StrView line, StrView *id) {
    size_t i = SkipWsFrom(line, 0);
    if (line.len - i < 4 || memcmp(line.ptr + i, ":ID:", 4) != 0) return false;
    i = SkipWsFrom(line, i + 4);
    const size_t start = i;
    while (i < line.len && !IsSpace(line.ptr[i])) i++;
    if (i == start) return false;
    *id = sv_sub(line, start, i - start);
    return true;
}

void editor_org_extract_id_link_targets(StrView line, StrList *out) {
    size_t pos = 0;
    for (;;) {
        const size_t s = sv_find(line, SV_LIT("[[id:"), pos);
        if (s == SV_NPOS) break;
        size_t i = s + 5;
        const size_t start = i;
        while (i < line.len && (IsAlnum(line.ptr[i]) || line.ptr[i] == '-')) i++;
        if (i > start) {
            strlist_push(out, sv_sub(line, start, i - start));
            pos = i;
        } else {
            pos = s + 1;
        }
    }
}

bool editor_org_is_image_extension(StrView path) {
    const size_t pos = sv_rfind_char(path, '.');
    if (pos == SV_NPOS) return false;
    const size_t start = pos + 1;
    size_t i = start;
    while (i < path.len && IsAlnum(path.ptr[i])) i++;
    if (i != path.len || i == start) return false;
    char ext[8];
    const size_t n = path.len - start;
    if (n >= sizeof ext) return false;
    for (size_t k = 0; k < n; k++) ext[k] = path.ptr[start + k] >= 'A' && path.ptr[start + k] <= 'Z' ? (char)(path.ptr[start + k] - 'A' + 'a') : path.ptr[start + k];
    ext[n] = '\0';
    return strcmp(ext, "png") == 0 || strcmp(ext, "jpg") == 0 || strcmp(ext, "jpeg") == 0 || strcmp(ext, "bmp") == 0 ||
           strcmp(ext, "gif") == 0 || strcmp(ext, "svg") == 0;
}

void editor_org_split_link_target_desc(StrView inner, StrView *target, bool *has_desc, StrView *desc) {
    const size_t rb = sv_find_char(inner, ']', 0);
    if (rb == SV_NPOS || rb == 0 || rb + 1 >= inner.len || inner.ptr[rb + 1] != '[' || rb + 2 >= inner.len) {
        *target = inner;
        *has_desc = false;
        return;
    }
    *target = sv_sub(inner, 0, rb);
    *has_desc = true;
    *desc = sv_tail(inner, rb + 2);
}

bool editor_org_is_digit_run(StrView s, size_t pos, int count) {
    if (pos + (size_t)count > s.len) return false;
    for (int k = 0; k < count; k++)
        if (!IsDigit(s.ptr[pos + (size_t)k])) return false;
    return true;
}

StrView editor_org_timestamp_rest(StrView body) {
    size_t i = SkipWsFrom(body, 10);
    if (i > body.len) return sv_make(body.ptr + body.len, 0);
    while (i < body.len && IsAlpha(body.ptr[i])) i++;
    return sv_tail(body, i);
}

// --- Shared line helpers ------------------------------------------------------------------

static char Lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static bool MatchCi(StrView s, size_t pos, const char *lit) {
    size_t n = strlen(lit);
    if (pos > s.len || n > s.len - pos) return false;
    for (size_t k = 0; k < n; k++) {
        if (Lower(s.ptr[pos + k]) != Lower(lit[k])) return false;
    }
    return true;
}

static bool HasPrefixAt(StrView s, size_t pos, StrView lit) {
    return pos <= s.len && lit.len <= s.len - pos && memcmp(s.ptr + pos, lit.ptr, lit.len) == 0;
}

static size_t FindFrom(StrView s, const char *needle, size_t from) {
    if (from > s.len) return SV_NPOS;
    return sv_find(s, sv_from_cstr(needle), from);
}

static size_t FindCharFrom(StrView s, char c, size_t from) {
    if (from > s.len) return SV_NPOS;
    return sv_find_char(s, c, from);
}

static int LineCount(size_t n) { return n > (size_t)INT_MAX ? INT_MAX : (int)n; }

bool editor_org_matches_block_marker(StrView line, const char *keyword) {
    size_t i = SkipWsFrom(line, 0);
    if (i + 1 >= line.len || line.ptr[i] != '#' || line.ptr[i + 1] != '+') return false;
    i += 2;
    size_t klen = strlen(keyword);
    if (i + klen > line.len) return false;
    for (size_t k = 0; k < klen; k++) {
        if (Lower(line.ptr[i + k]) != keyword[k]) return false;
    }
    i += klen;
    return i < line.len && IsAlpha(line.ptr[i]);
}

static bool IsHashPlusAt(StrView line, size_t *k) {
    size_t i = SkipWsFrom(line, 0);
    if (i + 1 >= line.len || line.ptr[i] != '#' || line.ptr[i + 1] != '+') return false;
    *k = i + 2;
    return true;
}

bool editor_org_is_src_block_open(StrView line) {
    size_t k;
    return IsHashPlusAt(line, &k) && MatchCi(line, k, "BEGIN_SRC");
}

bool editor_org_is_src_close(StrView line) {
    size_t k;
    return IsHashPlusAt(line, &k) && MatchCi(line, k, "END_SRC");
}

StrView editor_org_trim(StrView s) {
    size_t start = 0, end = s.len;
    while (start < end && IsSpace(s.ptr[start])) start++;
    while (end > start && IsSpace(s.ptr[end - 1])) end--;
    return sv_sub(s, start, end - start);
}

static void LocalNow(struct tm *tmv) {
    time_t now = time(NULL);
    memset(tmv, 0, sizeof *tmv);
#ifdef _WIN32
    localtime_s(tmv, &now);
#else
    localtime_r(&now, tmv);
#endif
}

static void LocalOf(time_t t, struct tm *tmv) {
    memset(tmv, 0, sizeof *tmv);
#ifdef _WIN32
    localtime_s(tmv, &t);
#else
    localtime_r(&t, tmv);
#endif
}

static time_t MakeLocal(int y, int mo, int d, int hh, int mm) {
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

// A macro, so that the compiler checks each format where it is written.
#define AppendStrftime(out, fmt, tmv)                            \
    do {                                                         \
        char strftime_buf[32];                                   \
        size_t strftime_len = strftime(strftime_buf, sizeof strftime_buf, fmt, tmv); \
        str_append(out, sv_make(strftime_buf, strftime_len));    \
    } while (0)

void editor_org_format_timestamp_now(Str *out) {
    struct tm tmv;
    LocalNow(&tmv);
    str_clear(out);
    AppendStrftime(out, "%Y-%m-%d %a %H:%M", &tmv);
}

void editor_org_format_date_now(Str *out) {
    struct tm tmv;
    LocalNow(&tmv);
    str_clear(out);
    AppendStrftime(out, "%Y-%m-%d %a", &tmv);
}

static StrList OneLine(StrView v) {
    StrList l = STRLIST_INIT;
    strlist_push(&l, v);
    return l;
}

static void Replace(const EditorOrgEditHost *host, int start, int end, const StrList *with) {
    host->replace_lines(host->ctx, start, end, with);
}

static void ReplaceOne(const EditorOrgEditHost *host, int start, int end, StrView v) {
    StrList l = OneLine(v);
    Replace(host, start, end, &l);
    strlist_free(&l);
}

static void ReplaceNone(const EditorOrgEditHost *host, int start, int end) {
    StrList l = STRLIST_INIT;
    Replace(host, start, end, &l);
}

static void Notify(const EditorOrgEditHost *host, StrView text, bool warn) { host->notify(host->ctx, text, warn); }

static void NotifyC(const EditorOrgEditHost *host, const char *text, bool warn) {
    Notify(host, sv_from_cstr(text), warn);
}

// The host's lines as views (valid until the next edit).
typedef struct HostLines {
    StrView *v;
    size_t n;
} HostLines;

static HostLines ReadLines(const EditorOrgEditHost *host) {
    const StrList *l = host->lines(host->ctx);
    HostLines out = {NULL, l->len};
    if (l->len) {
        out.v = (StrView *)malloc(l->len * sizeof *out.v);
        if (!out.v) abort();
        for (size_t i = 0; i < l->len; i++) out.v[i] = str_view(&l->items[i]);
    }
    return out;
}

static void FreeLines(HostLines *l) {
    free(l->v);
    l->v = NULL;
    l->n = 0;
}

// The cursor as 1-based row and column.
static void Cursor1(const EditorOrgEditHost *host, int *row, int *col) {
    int r = 0, c = 0;
    host->get_cursor(host->ctx, &r, &c);
    *row = r + 1;
    *col = c + 1;
}

// --- Sorted string maps (std::map<std::string, std::string> / std::set) ---------------------

// Where `key` is, or would go, in the sorted `names`.
static size_t SortedFind(const StrList *names, StrView key, bool *found) {
    size_t lo = 0, hi = names->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = sv_cmp(str_view(&names->items[mid]), key);
        if (c == 0) {
            *found = true;
            return mid;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    *found = false;
    return lo;
}

// map[key] = value (`overwrite`) or map.try_emplace(key, value).
static void SortedPut(StrList *names, StrList *values, StrView key, StrView value, bool overwrite) {
    bool found;
    size_t at = SortedFind(names, key, &found);
    if (found) {
        if (overwrite) str_set(&values->items[at], value);
        return;
    }
    Str k = str_from(key), v = str_from(value);
    array_insert(names, at, k);
    if (values) array_insert(values, at, v);
    else str_free(&v);
}

static void SetInsert(StrList *set, StrView key) { SortedPut(set, NULL, key, sv_make("", 0), false); }

static const Str *SortedGet(const StrList *names, const StrList *values, StrView key) {
    bool found;
    size_t at = SortedFind(names, key, &found);
    return found ? &values->items[at] : NULL;
}

static void ClearList(StrList *l) {
    strlist_free(l);
    *l = (StrList)STRLIST_INIT;
}

// --- Babel src blocks ---------------------------------------------------------------------

void editor_org_parse_src_header(StrView header, bool *has_lang, StrView *lang, StrView *args) {
    size_t i = SkipWsFrom(header, 0);
    i += 2 + 9;  // "#+BEGIN_SRC"
    if (i > header.len) i = header.len;
    *lang = sv_make("", 0);
    size_t ws_start = i;
    i = SkipWsFrom(header, i);
    if (i == ws_start || i >= header.len) {
        *has_lang = false;
        *args = sv_make("", 0);
        return;
    }
    if (header.ptr[i] == ':') {
        // A language-less block (`#+begin_src :results none`).
        *has_lang = false;
        *args = sv_tail(header, i);
        return;
    }
    size_t lang_start = i;
    while (i < header.len && !IsSpace(header.ptr[i])) i++;
    *lang = sv_sub(header, lang_start, i - lang_start);
    *has_lang = true;
    i = SkipWsFrom(header, i);
    *args = sv_tail(header, i);
}

// `:var%s+([%w_]+)=`: the next declaration at/after `pos`.
static bool FindNextVarDecl(StrView s, size_t pos, size_t *decl_end, StrView *name) {
    for (;;) {
        size_t p = FindFrom(s, ":var", pos);
        if (p == SV_NPOS) return false;
        size_t i = p + 4;
        size_t ws_start = i;
        i = SkipWsFrom(s, i);
        if (i == ws_start) {
            pos = p + 1;
            continue;
        }
        size_t name_start = i;
        while (i < s.len && (IsAlnum(s.ptr[i]) || s.ptr[i] == '_')) i++;
        if (i == name_start || i >= s.len || s.ptr[i] != '=') {
            pos = p + 1;
            continue;
        }
        *name = sv_sub(s, name_start, i - name_start);
        *decl_end = i;
        return true;
    }
}

void editor_org_parse_vars(StrView args, StrList *names, StrList *values) {
    ClearList(names);
    ClearList(values);
    size_t pos = 0;
    size_t decl_end;
    StrView name;
    while (FindNextVarDecl(args, pos, &decl_end, &name)) {
        size_t vstart = decl_end + 1;
        if (vstart < args.len && args.ptr[vstart] == '"') {
            Str buf = STR_INIT;
            size_t j = vstart + 1;
            while (j < args.len) {
                char c = args.ptr[j];
                if (c == '\\' && j + 1 < args.len) {
                    str_push(&buf, args.ptr[j + 1]);
                    j += 2;
                } else if (c == '"') {
                    j++;
                    break;
                } else {
                    str_push(&buf, c);
                    j++;
                }
            }
            SortedPut(names, values, name, str_view(&buf), true);
            str_free(&buf);
            pos = j;
        } else {
            size_t tok = SkipWsFrom(args, vstart);
            if (tok >= args.len) {
                SortedPut(names, values, name, sv_make("", 0), true);
                pos = vstart;
            } else {
                size_t end = tok;
                while (end < args.len && !IsSpace(args.ptr[end])) end++;
                SortedPut(names, values, name, sv_sub(args, tok, end - tok), true);
                pos = end;
            }
        }
    }
}

void editor_org_parse_results(StrView args, StrList *modes) {
    ClearList(modes);
    size_t pos = 0;
    StrView results = sv_make("", 0);
    for (;;) {
        size_t p = FindFrom(args, ":results", pos);
        if (p == SV_NPOS) break;
        size_t i = p + 8;
        size_t ws_start = i;
        i = SkipWsFrom(args, i);
        if (i == ws_start) {
            pos = p + 1;
            continue;
        }
        size_t val_start = i;
        while (i < args.len && args.ptr[i] != ':') i++;
        results = sv_sub(args, val_start, i - val_start);
        break;
    }
    size_t end = results.len;
    while (end > 0 && IsSpace(results.ptr[end - 1])) end--;
    results.len = end;
    size_t i = 0;
    while (i < results.len) {
        while (i < results.len && IsSpace(results.ptr[i])) i++;
        size_t start = i;
        while (i < results.len && !IsSpace(results.ptr[i])) i++;
        if (i > start) SetInsert(modes, sv_sub(results, start, i - start));
    }
}

bool editor_org_babel_should_wrap_main(StrView lang_key, StrView args) {
    Str main_val = STR_INIT;
    org_header_arg_value(args, SV_LIT("main"), &main_val);
    StrView m = str_view(&main_val);
    bool yes = sv_eq_cstr(m, "yes"), no = sv_eq_cstr(m, "no");
    str_free(&main_val);
    if (yes) return true;
    if (no) return false;
    static const char *const kAlways[] = {"php", "latex", "vb", "vbnet", "dart", "ada", "objc", "objective-c",
                                          "objectivec"};
    for (size_t i = 0; i < sizeof kAlways / sizeof kAlways[0]; i++) {
        if (sv_eq_cstr(lang_key, kAlways[i])) return true;
    }
    return false;
}

static bool IsNumericLiteral(StrView s) {
    size_t i = 0;
    if (i < s.len && s.ptr[i] == '-') i++;
    size_t digit_start = i;
    while (i < s.len && IsDigit(s.ptr[i])) i++;
    if (i == digit_start) return false;
    if (i < s.len && s.ptr[i] == '.') {
        i++;
        while (i < s.len && IsDigit(s.ptr[i])) i++;
    }
    return i == s.len;
}

void editor_org_babel_format_literal(StrView raw, Str *out) {
    str_clear(out);
    if (IsNumericLiteral(raw)) {
        str_append(out, raw);
        return;
    }
    str_push(out, '"');
    for (size_t i = 0; i < raw.len; i++) {
        char c = raw.ptr[i];
        switch (c) {
            case '\\': str_append_cstr(out, "\\\\"); break;
            case '"': str_append_cstr(out, "\\\""); break;
            case '\n': str_append_cstr(out, "\\n"); break;
            case '\r': str_append_cstr(out, "\\r"); break;
            case '\t': str_append_cstr(out, "\\t"); break;
            default: str_push(out, c);
        }
    }
    str_push(out, '"');
}

void editor_org_property_rows(const StrView *lines, size_t n, OrgRowList *out) {
    const int count = LineCount(n);
    size_t k;
    for (int i = 1; i <= count; i++)
        if (IsHashPlusAt(lines[i - 1], &k) && MatchCi(lines[i - 1], k, "PROPERTY:")) array_push(out, i);
}

// `properties`: the document's #+PROPERTY: rows (editor_org_property_rows).
static void header_arg_layers(const StrView *lines, size_t n, int start_row, StrView lang, const OrgRowList *properties,
                              StrList *out) {
    StrList per_lang = STRLIST_INIT, affiliated = STRLIST_INIT;
    for (size_t p = 0; p < properties->len && properties->items[p] < start_row; p++) {
        StrView line = lines[properties->items[p] - 1];
        size_t k;
        if (!IsHashPlusAt(line, &k) || !MatchCi(line, k, "PROPERTY:")) continue;
        k = SkipWsFrom(line, k + 9);
        size_t key_start = k;
        while (k < line.len && !IsSpace(line.ptr[k])) k++;
        StrView key = sv_sub(line, key_start, k - key_start);
        StrView value = sv_tail(line, SkipWsFrom(line, k));
        Str lower = str_from(key);
        str_ascii_lower(&lower);
        StrView lk = str_view(&lower);
        if (sv_eq_cstr(lk, "header-args")) {
            strlist_push(out, value);  // generic layers come first
        } else if (sv_starts_with(lk, SV_LIT("header-args:")) && lang.len && sv_eq(sv_tail(lk, 12), lang)) {
            strlist_push(&per_lang, value);
        }
        str_free(&lower);
    }
    for (int i = start_row - 1; i >= 1; i--) {
        if ((size_t)i > n) continue;
        StrView line = lines[i - 1];
        size_t k;
        if (!IsHashPlusAt(line, &k)) break;
        if (MatchCi(line, k, "HEADERS:")) strlist_push(&affiliated, sv_tail(line, k + 8));
        else if (MatchCi(line, k, "HEADER:")) strlist_push(&affiliated, sv_tail(line, k + 7));
    }
    for (size_t i = 0; i < per_lang.len; i++) strlist_push(out, str_view(&per_lang.items[i]));
    // Scanned upward: the nearest line came first, and wins, so it goes last.
    for (size_t i = affiliated.len; i-- > 0;) strlist_push(out, str_view(&affiliated.items[i]));
    strlist_free(&per_lang);
    strlist_free(&affiliated);
}

void editor_org_header_arg_layers(const StrView *lines, size_t n, int start_row, StrView lang, StrList *out) {
    OrgRowList properties = ARRAY_INIT;
    editor_org_property_rows(lines, start_row > 0 && (size_t)start_row < n ? (size_t)start_row : n, &properties);
    header_arg_layers(lines, n, start_row, lang, &properties, out);
    array_free(&properties);
}

StrView editor_org_affiliated_name(const StrView *lines, size_t n, int start_row) {
    for (int i = start_row - 1; i >= 1; i--) {
        if ((size_t)i > n) continue;
        StrView line = lines[i - 1];
        size_t k;
        if (!IsHashPlusAt(line, &k)) break;
        if (!MatchCi(line, k, "NAME:")) continue;
        StrView name = sv_tail(line, SkipWsFrom(line, k + 5));
        while (name.len && IsSpace(name.ptr[name.len - 1])) name.len--;
        return name;
    }
    return sv_make("", 0);
}

void editor_org_src_block_init(EditorOrgSrcBlock *b) { memset(b, 0, sizeof *b); }

void editor_org_src_block_free(EditorOrgSrcBlock *b) {
    str_free(&b->lang);
    strlist_free(&b->var_names);
    strlist_free(&b->var_values);
    str_free(&b->tangle);
    str_free(&b->cache);
    str_free(&b->file);
    strlist_free(&b->results_modes);
    str_free(&b->args_str);
    str_free(&b->own_args_str);
    str_free(&b->begin_line);
    str_free(&b->name);
    str_free(&b->body);
    editor_org_src_block_init(b);
}

void editor_org_src_block_at(const StrView *lines, size_t n, int row, EditorOrgSrcBlock *out) {
    editor_org_src_block_at_with(lines, n, row, NULL, out);
}

void editor_org_src_block_at_with(const StrView *lines, size_t n, int row, const OrgRowList *properties,
                                  EditorOrgSrcBlock *out) {
    editor_org_src_block_free(out);
    const int count = LineCount(n);
    int start_row = 0;
    for (int i = row; i >= 1; i--) {
        if (i > count) continue;
        if (editor_org_is_src_block_open(lines[i - 1])) {
            start_row = i;
            break;
        }
        if (editor_org_is_src_close(lines[i - 1])) return;
    }
    if (start_row == 0) return;
    int end_row = 0;
    for (int i = start_row + 1; i <= count; i++) {
        if (editor_org_is_src_close(lines[i - 1])) {
            end_row = i;
            break;
        }
    }
    if (end_row == 0 || end_row < row) return;
    StrView header = lines[start_row - 1];
    bool has_lang = false;
    StrView lang, args;
    editor_org_parse_src_header(header, &has_lang, &lang, &args);
    str_set(&out->lang, has_lang ? lang : sv_make("", 0));
    str_ascii_lower(&out->lang);
    for (int i = start_row + 1; i <= end_row - 1; i++) {
        if (i > start_row + 1) str_push(&out->body, '\n');
        str_append(&out->body, lines[i - 1]);
    }
    StrList layers = STRLIST_INIT;
    if (properties) header_arg_layers(lines, n, start_row, str_view(&out->lang), properties, &layers);
    else editor_org_header_arg_layers(lines, n, start_row, str_view(&out->lang), &layers);
    strlist_push(&layers, args);
    StrView *views = (StrView *)malloc(layers.len * sizeof *views);
    if (!views) abort();
    for (size_t i = 0; i < layers.len; i++) views[i] = str_view(&layers.items[i]);
    org_merge_header_args(views, layers.len, &out->args_str);
    free(views);
    strlist_free(&layers);

    StrView merged = str_view(&out->args_str);
    out->found = true;
    out->start_row = start_row;
    out->end_row = end_row;
    out->has_lang = has_lang;
    str_set(&out->begin_line, header);
    str_set(&out->own_args_str, args);
    str_set(&out->name, editor_org_affiliated_name(lines, n, start_row));
    editor_org_parse_vars(merged, &out->var_names, &out->var_values);
    org_header_arg_value(merged, SV_LIT("tangle"), &out->tangle);
    out->has_tangle = out->tangle.len > 0;
    org_header_arg_value(merged, SV_LIT("cache"), &out->cache);
    out->has_cache = out->cache.len > 0;
    org_header_arg_value(merged, SV_LIT("file"), &out->file);
    out->has_file = out->file.len > 0;
    editor_org_parse_results(merged, &out->results_modes);
}

// --- Clock, properties, drill ----------------------------------------------------------------

int editor_org_headline_row_or_cursor(const EditorOrgEditHost *host, int row, const StrView *kws, size_t nk) {
    if (row > 0) return row;
    int r, c;
    Cursor1(host, &r, &c);
    HostLines l = ReadLines(host);
    int out = editor_org_current_headline_row(l.v, l.n, r, kws, nk);
    FreeLines(&l);
    return out;
}

void editor_org_clock_in(const EditorOrgEditHost *host, const StrView *kws, size_t nk) {
    HostLines l = ReadLines(host);
    for (size_t i = 0; i < l.n; i++) {
        if (org_match_open_clock_line(l.v[i], NULL)) {
            FreeLines(&l);
            NotifyC(host, "A clock is already running", true);
            return;
        }
    }
    FreeLines(&l);
    int row = editor_org_headline_row_or_cursor(host, 0, kws, nk);
    if (row <= 0) {
        NotifyC(host, "Not on a headline", true);
        return;
    }
    l = ReadLines(host);
    int e = editor_org_subtree_end(l.v, l.n, row, kws, nk);
    int logbook_start = 0;
    for (int i = row + 1; i <= e - 1; i++) {
        if (i < 1 || (size_t)i > l.n) continue;
        if (editor_org_is_logbook_open_line(l.v[i - 1])) {
            logbook_start = i;
            break;
        }
    }
    FreeLines(&l);
    Str now = STR_INIT, entry = STR_INIT;
    editor_org_format_timestamp_now(&now);
    str_append_cstr(&entry, "  CLOCK: [");
    str_append(&entry, str_view(&now));
    str_push(&entry, ']');
    if (logbook_start == 0) {
        StrList with = STRLIST_INIT;
        strlist_push_cstr(&with, "  :LOGBOOK:");
        strlist_push(&with, str_view(&entry));
        strlist_push_cstr(&with, "  :END:");
        Replace(host, row, row, &with);
        strlist_free(&with);
    } else {
        ReplaceOne(host, logbook_start, logbook_start, str_view(&entry));
    }
    str_free(&now);
    str_free(&entry);
    NotifyC(host, "Clock started", false);
}

void editor_org_clock_out(const EditorOrgEditHost *host) {
    HostLines l = ReadLines(host);
    Str start_ts = STR_INIT;
    for (size_t i = 0; i < l.n; i++) {
        if (!org_match_open_clock_line(l.v[i], &start_ts)) continue;
        int y = 0, mo = 0, d = 0, hh = 0, mm = 0;
        if (!editor_org_parse_clock_timestamp(str_view(&start_ts), &y, &mo, &d, &hh, &mm)) continue;
        FreeLines(&l);
        time_t start_time = MakeLocal(y, mo, d, hh, mm);
        time_t now = time(NULL);
        long long mins = (long long)floor(difftime(now, start_time) / 60.0);
        if (mins < 0) mins = 0;
        char durbuf[32];
        snprintf(durbuf, sizeof durbuf, "%lld:%02lld", mins / 60, mins % 60);
        Str ts = STR_INIT, line = STR_INIT;
        editor_org_format_timestamp_now(&ts);
        str_append_cstr(&line, "  CLOCK: [");
        str_append(&line, str_view(&start_ts));
        str_append_cstr(&line, "]--[");
        str_append(&line, str_view(&ts));
        str_append_cstr(&line, "] =>  ");
        str_append_cstr(&line, durbuf);
        host->set_line(host->ctx, (int)i, str_view(&line));
        str_clear(&line);
        str_append_cstr(&line, "Clock stopped: ");
        str_append_cstr(&line, durbuf);
        NotifyC(host, str_cstr(&line), false);
        str_free(&ts);
        str_free(&line);
        str_free(&start_ts);
        return;
    }
    FreeLines(&l);
    str_free(&start_ts);
    NotifyC(host, "No running clock", true);
}

int editor_org_clock_minutes_in_range(const StrView *lines, size_t n, int a, int b) {
    long long total = 0;
    for (int i = a; i <= b; i++) {
        if (i < 1 || (size_t)i > n) continue;
        int mins = 0;
        // (HEAD's int sum could overflow: it saturates here.)
        if (editor_org_match_clock_duration(lines[i - 1], &mins)) {
            total += mins;
            if (total > INT_MAX) total = INT_MAX;
        }
        if (i == INT_MAX) break;
    }
    return (int)total;
}

void editor_org_clock_table_items(const StrView *lines, size_t n, const StrView *kws, size_t nk, StrList *out) {
    OrgHeadlineParse h;
    org_headline_parse_init(&h);
    const int count = LineCount(n);
    Str item = STR_INIT;
    for (int i = 1; i <= count; i++) {
        editor_org_parse_headline(lines[i - 1], kws, nk, &h);
        if (!h.is_headline) continue;
        int mins = editor_org_clock_minutes_in_range(lines, n, i, editor_org_subtree_end(lines, n, i, kws, nk) - 1);
        if (mins <= 0) continue;
        str_clear(&item);
        for (int k = 1; k < h.level; k++) str_append_cstr(&item, "  ");
        str_append(&item, str_view(&h.title));
        char buf[32];
        snprintf(buf, sizeof buf, "  %d:%02d", mins / 60, mins % 60);
        str_append_cstr(&item, buf);
        strlist_push(out, str_view(&item));
    }
    str_free(&item);
    org_headline_parse_free(&h);
}

static void DrawerLine(Str *out, StrView key, StrView value) {
    str_clear(out);
    str_push(out, ':');
    str_append(out, key);
    str_append_cstr(out, ": ");
    str_append(out, value);
}

void editor_org_property_set(const EditorOrgEditHost *host, int row, StrView key, StrView value, const StrView *kws,
                             size_t nk) {
    row = editor_org_headline_row_or_cursor(host, row, kws, nk);
    if (row <= 0) return;
    HostLines l = ReadLines(host);
    int e = editor_org_subtree_end(l.v, l.n, row, kws, nk);
    int drawer_start = 0, drawer_end = 0;
    for (int i = row + 1; i <= e - 1; i++) {
        if (i < 1 || (size_t)i > l.n) continue;
        if (editor_org_is_properties_open_line(l.v[i - 1])) {
            drawer_start = i;
        } else if (editor_org_is_drawer_end_line(l.v[i - 1]) && drawer_start) {
            drawer_end = i;
            break;
        }
    }
    FreeLines(&l);
    if (drawer_start == 0) {
        StrList with = STRLIST_INIT;
        strlist_push_cstr(&with, ":PROPERTIES:");
        strlist_push_cstr(&with, ":END:");
        Replace(host, row, row, &with);
        strlist_free(&with);
        drawer_start = row + 1;
        drawer_end = row + 2;
    }
    Str line = STR_INIT;
    DrawerLine(&line, key, value);
    l = ReadLines(host);
    for (int i = drawer_start + 1; i <= drawer_end - 1; i++) {
        if (i < 1 || (size_t)i > l.n) continue;
        StrView k;
        if (editor_org_match_drawer_key_prefix(l.v[i - 1], &k) && editor_org_equals_ignore_case(k, key)) {
            FreeLines(&l);
            host->set_line(host->ctx, i - 1, str_view(&line));
            str_free(&line);
            return;
        }
    }
    FreeLines(&l);
    ReplaceOne(host, drawer_end - 1, drawer_end - 1, str_view(&line));
    str_free(&line);
}

void editor_org_property_remove(const EditorOrgEditHost *host, int row, StrView key, const StrView *kws, size_t nk) {
    row = editor_org_headline_row_or_cursor(host, row, kws, nk);
    if (row <= 0) return;
    HostLines l = ReadLines(host);
    int e = editor_org_subtree_end(l.v, l.n, row, kws, nk);
    for (int i = row + 1; i <= e - 1; i++) {
        if (i < 1 || (size_t)i > l.n) continue;
        StrView k;
        if (editor_org_match_drawer_key_prefix(l.v[i - 1], &k) && editor_org_equals_ignore_case(k, key)) {
            FreeLines(&l);
            ReplaceNone(host, i - 1, i);
            return;
        }
    }
    FreeLines(&l);
}

// A property as a number (`def` when unset or not numeric).
static bool PropertyText(const EditorOrgEditHost *host, int row, const char *key, const StrView *kws, size_t nk,
                         Str *out) {
    row = editor_org_headline_row_or_cursor(host, row, kws, nk);
    HostLines l = ReadLines(host);
    StrView v;
    bool found = editor_org_property_get(l.v, l.n, row, sv_from_cstr(key), kws, nk, &v);
    if (found) str_set(out, v);
    FreeLines(&l);
    return found;
}

static double PropertyNumberOr(const EditorOrgEditHost *host, int row, const char *key, const StrView *kws, size_t nk,
                               double def) {
    Str t = STR_INIT;
    double out = def;
    if (PropertyText(host, row, key, kws, nk, &t)) {
        const char *s = str_cstr(&t);
        char *end = NULL;
        double v = strtod(s, &end);
        if (end != s) out = v;
    }
    str_free(&t);
    return out;
}

static int PropertyIntOr(const EditorOrgEditHost *host, int row, const char *key, const StrView *kws, size_t nk,
                         int def) {
    Str t = STR_INIT;
    int out = def;
    if (PropertyText(host, row, key, kws, nk, &t)) {
        const char *s = str_cstr(&t);
        char *end = NULL;
        long v = strtol(s, &end, 10);
        if (end != s) out = (int)v;
    }
    str_free(&t);
    return out;
}

// A double as an int. HEAD's cast of a NaN or out-of-range value was UB;
// this gives what it produced on x86 (cvttsd2si's INT_MIN).
static int ClampToInt(double v) {
    if (!(v > -2147483649.0 && v < 2147483648.0)) return INT_MIN;
    return (int)v;
}

// kBuiltinOrgDrill's `mep_org_sm2`: one SM-2 step.
static void Sm2Update(double *ef, int *reps, int *interval, int quality) {
    if (quality < 3) {
        *reps = 0;
        *interval = 1;
    } else {
        if (*reps < INT_MAX) (*reps)++;  // (HEAD's ++ overflowed at INT_MAX)
        if (*reps == 1) {
            *interval = 1;
        } else if (*reps == 2) {
            *interval = 6;
        } else {
            *interval = ClampToInt(floor(*interval * (*ef) + 0.5));
        }
    }
    double q = 5.0 - (double)quality;
    *ef = *ef + (0.1 - q * (0.08 + q * 0.02));
    if (*ef < 1.3) *ef = 1.3;
}

static void SetProp(const EditorOrgEditHost *host, int row, const char *key, const char *value, const StrView *kws,
                    size_t nk) {
    editor_org_property_set(host, row, sv_from_cstr(key), sv_from_cstr(value), kws, nk);
}

void editor_org_drill_grade(const EditorOrgEditHost *host, int row, int quality, const StrView *kws, size_t nk) {
    double ef = PropertyNumberOr(host, row, "DRILL_EF", kws, nk, 2.5);
    int reps = PropertyIntOr(host, row, "DRILL_REPS", kws, nk, 0);
    int interval = PropertyIntOr(host, row, "DRILL_INTERVAL", kws, nk, 0);
    Sm2Update(&ef, &reps, &interval, quality);
    char buf[64];
    snprintf(buf, sizeof buf, "%.2f", ef);
    SetProp(host, row, "DRILL_EF", buf, kws, nk);
    snprintf(buf, sizeof buf, "%d", reps);
    SetProp(host, row, "DRILL_REPS", buf, kws, nk);
    snprintf(buf, sizeof buf, "%d", interval);
    SetProp(host, row, "DRILL_INTERVAL", buf, kws, nk);
    time_t due = time(NULL) + (time_t)interval * 86400;
    struct tm tmv;
    LocalOf(due, &tmv);
    char date[16];
    if (strftime(date, sizeof date, "%Y-%m-%d", &tmv) == 0) date[0] = '\0';
    SetProp(host, row, "DRILL_DUE", date, kws, nk);
}

// --- Paths and images ------------------------------------------------------------------------

void editor_org_document_dir(StrView filename, StrView abs_path, Str *out) {
    str_clear(out);
    if (filename.len == 0) {
        str_append(out, abs_path);
        return;
    }
    size_t slash = sv_rfind_char(abs_path, '/');
    if (slash == SV_NPOS) return;
    if (slash == 0) {
        str_push(out, '/');
        return;
    }
    str_append(out, sv_sub(abs_path, 0, slash));
}

void editor_org_document_base(StrView filename, StrView dir, Str *out) {
    StrView stem = filename;
    size_t slash = sv_rfind_char(stem, '/');
    if (slash != SV_NPOS) stem = sv_tail(stem, slash + 1);
    if (stem.len > 4 && sv_ends_with(stem, SV_LIT(".org"))) stem.len -= 4;
    if (stem.len == 0) stem = SV_LIT("untitled");
    str_clear(out);
    if (dir.len == 0) {
        str_append(out, stem);
        return;
    }
    if (!sv_eq_cstr(dir, "/")) str_append(out, dir);
    str_push(out, '/');
    str_append(out, stem);
}

void editor_org_resolve_path(StrView path, StrView dir, Str *out) {
    str_clear(out);
    if (path.len && path.ptr[0] == '/') {
        str_append(out, path);
        return;
    }
    if (path.len && path.ptr[0] == '~') {
        const char *home = getenv("HOME");
        if (home) {
            str_append_cstr(out, home);
            str_append(out, sv_tail(path, 1));
        } else {
            str_append(out, path);
        }
        return;
    }
    if (dir.len == 0) {
        str_append(out, path);
        return;
    }
    if (!sv_eq_cstr(dir, "/")) str_append(out, dir);
    str_push(out, '/');
    str_append(out, path);
}

static void ImageIfExists(StrView path, StrView dir, int row, void (*set_row)(void *, int, StrView), void *ctx) {
    if (!editor_org_is_image_extension(path)) return;
    Str resolved = STR_INIT;
    editor_org_resolve_path(path, dir, &resolved);
    if (fs_exists(str_cstr(&resolved))) {
        set_row(ctx, row, str_view(&resolved));
    }
    str_free(&resolved);
}

static size_t FindFirstNotOf(StrView s, const char *set, size_t from) {
    for (size_t i = from; i < s.len; i++) {
        if (!strchr(set, s.ptr[i]) || s.ptr[i] == '\0') return i;
    }
    return SV_NPOS;
}

void editor_org_image_scan(const StrView *lines, size_t n, bool markdown, StrView dir,
                           void (*set_row)(void *ctx, int row, StrView path), void *ctx) {
    if (markdown) {
        Str fence = STR_INIT, info = STR_INIT;
        for (size_t i = 0; i < n && i <= (size_t)INT_MAX; i++) {
            StrView line = lines[i];
            if (fence.len) {
                if (editor_md_fence_close(line, str_view(&fence))) str_clear(&fence);
                continue;
            }
            if (editor_md_fence_open(line, &fence, &info)) continue;
            size_t a = FindFirstNotOf(line, " \t", 0);
            if (a == SV_NPOS || !HasPrefixAt(line, a, SV_LIT("!["))) continue;
            size_t mid = FindFrom(line, "](", a + 2);
            if (mid == SV_NPOS) continue;
            size_t close = FindCharFrom(line, ')', mid + 2);
            if (close == SV_NPOS || FindFirstNotOf(line, " \t", close + 1) != SV_NPOS) continue;
            StrView path = sv_sub(line, mid + 2, close - mid - 2);
            size_t space = sv_find_char(path, ' ', 0);  // `![alt](path "title")`
            if (space != SV_NPOS) path.len = space;
            ImageIfExists(path, dir, (int)i, set_row, ctx);
        }
        str_free(&fence);
        str_free(&info);
        return;
    }
    for (size_t i = 0; i < n && i <= (size_t)INT_MAX; i++) {
        StrView line = lines[i];
        size_t pos = 0;
        for (;;) {
            size_t open = FindFrom(line, "[[", pos);
            if (open == SV_NPOS) break;
            size_t close = FindFrom(line, "]]", open + 2);
            if (close == SV_NPOS) break;
            StrView inner = sv_sub(line, open + 2, close - (open + 2));
            pos = close + 2;
            StrView target, desc;
            bool has_desc = false;
            editor_org_split_link_target_desc(inner, &target, &has_desc, &desc);
            if (!sv_starts_with(target, SV_LIT("file:"))) continue;
            StrView rest = sv_tail(target, 5);
            size_t hash = sv_find_char(rest, '#', 0);
            if (hash != SV_NPOS) rest.len = hash;
            ImageIfExists(rest, dir, (int)i, set_row, ctx);
        }
    }
}

// --- Agenda, capture, refile -----------------------------------------------------------------

void editor_org_dir_entry_add(StrList *names, EditorOrgBoolArray *is_dir, StrView name, bool dir) {
    strlist_push(names, name);
    array_push(is_dir, dir);
}

void editor_org_agenda_expand_glob(StrView pattern, EditorOrgListDirFn list, void *ctx, StrList *out) {
    size_t slash = sv_rfind_char(pattern, '/');
    if (slash == SV_NPOS) {
        strlist_push(out, pattern);
        return;
    }
    StrView dir = sv_sub(pattern, 0, slash), filepat = sv_tail(pattern, slash + 1);
    if (sv_find_char(filepat, '*', 0) == SV_NPOS) {
        strlist_push(out, pattern);
        return;
    }
    StrList names = STRLIST_INIT;
    EditorOrgBoolArray is_dir = ARRAY_INIT;
    list(ctx, dir, &names, &is_dir);
    Str path = STR_INIT;
    for (size_t i = 0; i < names.len; i++) {
        StrView name = str_view(&names.items[i]);
        if ((i < is_dir.len && is_dir.items[i]) || !editor_org_matches_glob(name, filepat)) continue;
        str_set(&path, dir);
        str_push(&path, '/');
        str_append(&path, name);
        strlist_push(out, str_view(&path));
    }
    str_free(&path);
    strlist_free(&names);
    array_free(&is_dir);
}

void editor_org_agenda_entries_free(EditorOrgAgendaEntryArray *a) {
    for (size_t i = 0; i < a->len; i++) org_headline_parse_free(&a->items[i].h);
    array_free(a);
}

void editor_org_agenda_scan_lines(const StrView *lines, size_t n, const StrView *kws, size_t nk,
                                  EditorOrgAgendaEntryArray *out) {
    for (size_t idx = 0; idx < n; idx++) {
        EditorOrgAgendaEntry e;
        memset(&e, 0, sizeof e);
        org_headline_parse_init(&e.h);
        editor_org_parse_headline(lines[idx], kws, nk, &e.h);
        if (!e.h.is_headline) {
            org_headline_parse_free(&e.h);
            continue;
        }
        e.line = idx + 1 > (size_t)INT_MAX ? INT_MAX : (int)idx + 1;
        if (idx + 1 < n) {
            e.has_scheduled = editor_org_match_planning_tag(lines[idx + 1], SV_LIT("SCHEDULED:"), &e.scheduled);
            e.has_deadline = editor_org_match_planning_tag(lines[idx + 1], SV_LIT("DEADLINE:"), &e.deadline);
        }
        array_push(out, e);
    }
}

// Every non-overlapping `from` replaced with `to`, left to right.
static void ReplaceAll(Str *s, const char *from, StrView to) {
    StrView f = sv_from_cstr(from);
    Str out = STR_INIT;
    StrView in = str_view(s);
    size_t pos = 0;
    for (;;) {
        size_t at = sv_find(in, f, pos);
        if (at == SV_NPOS) break;
        str_append(&out, sv_sub(in, pos, at - pos));
        str_append(&out, to);
        pos = at + f.len;
    }
    str_append(&out, sv_tail(in, pos));
    str_free(s);
    *s = out;
}

static void Wrapped(Str *out, char open, StrView body, char close) {
    str_clear(out);
    str_push(out, open);
    str_append(out, body);
    str_push(out, close);
}

void editor_org_expand_capture_template(StrView tmpl, StrView filename, Str *out) {
    Str s = str_from(tmpl), now = STR_INIT, w = STR_INIT;
    editor_org_format_timestamp_now(&now);
    Wrapped(&w, '[', str_view(&now), ']');
    ReplaceAll(&s, "%U", str_view(&w));
    editor_org_format_date_now(&now);
    Wrapped(&w, '[', str_view(&now), ']');
    ReplaceAll(&s, "%u", str_view(&w));
    editor_org_format_timestamp_now(&now);
    Wrapped(&w, '<', str_view(&now), '>');
    ReplaceAll(&s, "%T", str_view(&w));
    editor_org_format_date_now(&now);
    Wrapped(&w, '<', str_view(&now), '>');
    ReplaceAll(&s, "%t", str_view(&w));
    str_set(&w, SV_LIT("[[file:"));
    str_append(&w, filename);
    str_append_cstr(&w, "]]");
    ReplaceAll(&s, "%a", str_view(&w));
    ReplaceAll(&s, "%%", SV_LIT("%"));
    str_free(out);
    *out = s;
    str_free(&now);
    str_free(&w);
}

int editor_org_refile_move(const EditorOrgEditHost *host, int target_row, const StrView *kws, size_t nk) {
    int row = editor_org_headline_row_or_cursor(host, 0, kws, nk);
    if (row <= 0) return 0;
    HostLines l = ReadLines(host);
    int e = editor_org_subtree_end(l.v, l.n, row, kws, nk);
    StrList moved = STRLIST_INIT;
    for (int i = row; i <= e - 1; i++) {
        if (i < 1 || (size_t)i > l.n) continue;
        strlist_push(&moved, l.v[i - 1]);
    }
    if (moved.len == 0 || target_row < 1 || (size_t)target_row > l.n) {
        FreeLines(&l);
        strlist_free(&moved);
        return 0;
    }
    OrgHeadlineParse h;
    org_headline_parse_init(&h);
    editor_org_parse_headline(str_view(&moved.items[0]), kws, nk, &h);
    int src_level = h.level;
    editor_org_parse_headline(l.v[target_row - 1], kws, nk, &h);
    int target_level = h.level;
    org_headline_parse_free(&h);
    int target_end = editor_org_subtree_end(l.v, l.n, target_row, kws, nk);
    FreeLines(&l);

    int delta = (target_level + 1) - src_level;
    StrList reindented = STRLIST_INIT;
    Str t = STR_INIT;
    for (size_t k = 0; k < moved.len; k++) {
        StrView line = str_view(&moved.items[k]);
        size_t stars = 0;
        while (stars < line.len && line.ptr[stars] == '*') stars++;
        if (stars > 0 && delta != 0) {
            long long ns = (long long)stars + delta;
            if (ns < 1) ns = 1;
            str_clear(&t);
            for (long long s = 0; s < ns; s++) str_push(&t, '*');
            str_append(&t, sv_tail(line, stars));
            strlist_push(&reindented, str_view(&t));
        } else {
            strlist_push(&reindented, line);
        }
    }
    str_free(&t);
    strlist_free(&moved);
    int dest_row;
    if (target_row > row) {
        Replace(host, target_end - 1, target_end - 1, &reindented);
        ReplaceNone(host, row - 1, e - 1);
        dest_row = target_end - (e - row);
    } else {
        ReplaceNone(host, row - 1, e - 1);
        Replace(host, target_end - 1, target_end - 1, &reindented);
        dest_row = target_end;
    }
    strlist_free(&reindented);
    host->set_cursor(host->ctx, dest_row - 1, 0);
    return dest_row;
}

// --- LaTeX -----------------------------------------------------------------------------------

// Whether 1-based `row`'s bytes [col_start - 1, col_end - 1) hold a backtick.
static bool HasCode(const StrView *lines, int row, int col_start, int col_end) {
    StrView l = lines[row - 1];
    size_t a = (size_t)(col_start - 1 > 0 ? col_start - 1 : 0);
    size_t b = (size_t)(col_end - 1 > 0 ? col_end - 1 : 0);
    if (b > l.len) b = l.len;
    if (a >= b) return false;
    size_t at = sv_find_char(l, '`', a);
    return at != SV_NPOS && at < b;
}

void editor_org_latex_scan(const StrView *lines, size_t n, bool rmd, OrgDocLatexFragments *out) {
    if (!rmd) {
        org_latex_scan(lines, n, out);
        return;
    }
    // An .Rmd's math is in its prose only; its R is full of `$`.
    StrList masked = STRLIST_INIT;
    nb_mask_rmd_for_math(lines, n, &masked);
    StrView *mv = (StrView *)malloc((masked.len ? masked.len : 1) * sizeof *mv);
    if (!mv) abort();
    for (size_t i = 0; i < masked.len; i++) mv[i] = str_view(&masked.items[i]);
    org_latex_scan(mv, masked.len, out);
    free(mv);
    strlist_free(&masked);
    // Math around inline R (`$F = `r f`$`) has its value only once knitted:
    // left as source rather than previewed with a hole in it.
    size_t keep = 0;
    for (size_t i = 0; i < out->inlines.len; i++) {
        OrgDocLatexInline *fr = &out->inlines.items[i];
        bool code = false;
        for (size_t p = 0; p < fr->parts.len && !code; p++) {
            code = HasCode(lines, fr->parts.items[p].row, fr->parts.items[p].col_start, fr->parts.items[p].col_end);
        }
        if (code) {
            str_free(&fr->body);
            array_free(&fr->parts);
        } else {
            out->inlines.items[keep++] = *fr;
        }
    }
    out->inlines.len = keep;
    keep = 0;
    for (size_t i = 0; i < out->blocks.len; i++) {
        OrgDocLatexBlock *fr = &out->blocks.items[i];
        bool code = false;
        for (int r = fr->start_row; r <= fr->end_row && !code; r++) code = sv_find_char(lines[r - 1], '`', 0) != SV_NPOS;
        if (code) str_free(&fr->body);
        else out->blocks.items[keep++] = *fr;
    }
    out->blocks.len = keep;
}

// --- Bibliographies --------------------------------------------------------------------------

// `s` split on `sep` at brace depth 0, outside quotes (views into `s`).
typedef ARRAY(StrView) ViewArray;
static void BibSplitTopLevel(StrView s, char sep, ViewArray *parts) {
    parts->len = 0;
    int depth = 0;
    bool in_quotes = false;
    size_t start = 0;
    for (size_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if (c == '"' && depth == 0) {
            in_quotes = !in_quotes;
        } else if (c == '{' && !in_quotes) {
            depth++;
        } else if (c == '}' && !in_quotes) {
            depth--;
        } else if (c == sep && depth == 0 && !in_quotes) {
            array_push(parts, sv_sub(s, start, i - start));
            start = i + 1;
        }
    }
    array_push(parts, sv_tail(s, start));
}

typedef struct BibStrings {
    StrList names, values;
} BibStrings;

static bool Wrapped2(StrView t, char open, char close) {
    return t.len >= 2 && t.ptr[0] == open && t.ptr[t.len - 1] == close;
}

static void BibExpandValue(StrView val, const BibStrings *strings, Str *out) {
    str_clear(out);
    ViewArray parts = ARRAY_INIT;
    BibSplitTopLevel(val, '#', &parts);
    if (parts.len == 1 && val.len && (val.ptr[0] == '{' || val.ptr[0] == '"')) {
        if (Wrapped2(val, '{', '}') || Wrapped2(val, '"', '"')) str_append(out, sv_sub(val, 1, val.len - 2));
        else str_append(out, val);
        array_free(&parts);
        return;
    }
    Str lower = STR_INIT;
    for (size_t i = 0; i < parts.len; i++) {
        StrView t = editor_org_trim(parts.items[i]);
        if (Wrapped2(t, '{', '}') || Wrapped2(t, '"', '"')) {
            str_append(out, sv_sub(t, 1, t.len - 2));
        } else {
            str_set(&lower, t);
            str_ascii_lower(&lower);
            const Str *v = SortedGet(&strings->names, &strings->values, str_view(&lower));
            str_append(out, v ? str_view(v) : t);
        }
    }
    str_free(&lower);
    array_free(&parts);
}

// The next `@TYPE{balanced}` at/after `pos`.
static bool FindNextBibEntry(StrView text, size_t pos, StrView *etype, StrView *body, size_t *next_pos) {
    for (;;) {
        size_t at = FindCharFrom(text, '@', pos);
        if (at == SV_NPOS) return false;
        size_t i = at + 1, type_start = i;
        while (i < text.len && IsAlpha(text.ptr[i])) i++;
        if (i == type_start) {
            pos = at + 1;
            continue;
        }
        StrView type = sv_sub(text, type_start, i - type_start);
        size_t j = SkipWsFrom(text, i);
        if (j >= text.len || text.ptr[j] != '{') {
            pos = at + 1;
            continue;
        }
        long long depth = 0;
        size_t close = SV_NPOS;
        for (size_t k = j; k < text.len; k++) {
            if (text.ptr[k] == '{') {
                depth++;
            } else if (text.ptr[k] == '}') {
                depth--;
                if (depth == 0) {
                    close = k;
                    break;
                }
            }
        }
        if (close == SV_NPOS) {
            pos = at + 1;
            continue;
        }
        *etype = type;
        *body = sv_sub(text, j + 1, close - j - 1);
        *next_pos = close + 1;
        return true;
    }
}

// `^%s*([%w_%-]+)%s*=%s*(.-)%s*$`.
static bool BibMatchNameEqVal(StrView s, StrView *name, StrView *val) {
    size_t i = SkipWsFrom(s, 0), name_start = i;
    while (i < s.len && (IsAlnum(s.ptr[i]) || s.ptr[i] == '_' || s.ptr[i] == '-')) i++;
    if (i == name_start) return false;
    *name = sv_sub(s, name_start, i - name_start);
    i = SkipWsFrom(s, i);
    if (i >= s.len || s.ptr[i] != '=') return false;
    i = SkipWsFrom(s, i + 1);
    size_t end = s.len;
    while (end > i && IsSpace(s.ptr[end - 1])) end--;
    *val = sv_sub(s, i, end - i);
    return true;
}

// `^%s*([^,]+),(.*)$`.
static bool BibMatchKeyAndFieldstr(StrView body, StrView *key_raw, StrView *fieldstr) {
    size_t i = SkipWsFrom(body, 0), key_start = i;
    while (i < body.len && body.ptr[i] != ',') i++;
    if (i >= body.len || i == key_start) return false;
    *key_raw = sv_sub(body, key_start, i - key_start);
    *fieldstr = sv_tail(body, i + 1);
    return true;
}

static void LowerInto(Str *out, StrView v) {
    str_set(out, v);
    str_ascii_lower(out);
}

static void BibEntryFree(EditorOrgBibEntry *e) {
    str_free(&e->type);
    str_free(&e->key);
    strlist_free(&e->field_names);
    strlist_free(&e->field_values);
}

void editor_org_bib_entries_free(EditorOrgBibEntryArray *a) {
    for (size_t i = 0; i < a->len; i++) BibEntryFree(&a->items[i]);
    array_free(a);
}

static void BibParseText(StrView text, BibStrings *strings, EditorOrgBibEntryArray *entries, size_t file_index) {
    size_t pos = 0, next_pos = 0;
    StrView etype, body;
    Str lower = STR_INIT, expanded = STR_INIT, lname = STR_INIT;
    ViewArray parts = ARRAY_INIT;
    while (FindNextBibEntry(text, pos, &etype, &body, &next_pos)) {
        pos = next_pos;
        LowerInto(&lower, etype);
        StrView lt = str_view(&lower);
        if (sv_eq_cstr(lt, "string")) {
            StrView name, val;
            if (BibMatchNameEqVal(body, &name, &val)) {
                BibExpandValue(val, strings, &expanded);
                LowerInto(&lname, name);
                SortedPut(&strings->names, &strings->values, str_view(&lname), str_view(&expanded), true);
            }
        } else if (!sv_eq_cstr(lt, "comment") && !sv_eq_cstr(lt, "preamble")) {
            StrView key_raw, fieldstr;
            if (!BibMatchKeyAndFieldstr(body, &key_raw, &fieldstr)) continue;
            EditorOrgBibEntry entry;
            memset(&entry, 0, sizeof entry);
            entry.type = str_from(lt);
            entry.key = str_from(editor_org_trim(key_raw));
            entry.file_index = file_index;
            BibSplitTopLevel(fieldstr, ',', &parts);
            for (size_t k = 0; k < parts.len; k++) {
                StrView name, val;
                if (!BibMatchNameEqVal(parts.items[k], &name, &val)) continue;
                BibExpandValue(val, strings, &expanded);
                LowerInto(&lname, name);
                SortedPut(&entry.field_names, &entry.field_values, str_view(&lname), str_view(&expanded), true);
            }
            array_push(entries, entry);
        }
    }
    array_free(&parts);
    str_free(&lower);
    str_free(&expanded);
    str_free(&lname);
}

void editor_org_bib_parse_files(const StrView *texts, size_t n, bool first_crossref, EditorOrgBibEntryArray *out) {
    BibStrings strings = {STRLIST_INIT, STRLIST_INIT};
    for (size_t i = 0; i < n; i++) BibParseText(texts[i], &strings, out, i);
    strlist_free(&strings.names);
    strlist_free(&strings.values);
    // key -> entry index (std::map<std::string, OrgBibEntry *>).
    StrMap by_key;
    strmap_init(&by_key, sizeof(size_t));
    for (size_t i = 0; i < out->len; i++) {
        bool added = false;
        size_t *slot = (size_t *)strmap_put(&by_key, str_view(&out->items[i].key), &added);
        if (added || !first_crossref) *slot = i;
    }
    Str lower = STR_INIT;
    for (size_t i = 0; i < out->len; i++) {
        EditorOrgBibEntry *e = &out->items[i];
        const Str *cref = SortedGet(&e->field_names, &e->field_values, SV_LIT("crossref"));
        if (!cref) continue;
        const size_t *pi = (const size_t *)strmap_get(&by_key, str_view(cref));
        if (!pi) {
            LowerInto(&lower, str_view(cref));
            pi = (const size_t *)strmap_get(&by_key, str_view(&lower));
        }
        if (!pi) continue;
        const EditorOrgBibEntry *parent = &out->items[*pi];
        if (parent == e) continue;  // its own fields: nothing new
        for (size_t k = 0; k < parent->field_names.len; k++) {
            SortedPut(&e->field_names, &e->field_values, str_view(&parent->field_names.items[k]),
                      str_view(&parent->field_values.items[k]), false);
        }
    }
    str_free(&lower);
    strmap_free(&by_key);
}

static bool IsBibWordChar(char c) { return IsAlnum(c) || c == '_'; }
static bool IsBibKeyChar(char c) { return IsAlnum(c) || c == '_' || c == '-' || c == ':'; }

// `^%s*@?(%S+)%s*$`.
static bool BibMatchAtKey(StrView s, StrView *key) {
    size_t i = SkipWsFrom(s, 0);
    if (i < s.len && s.ptr[i] == '@') i++;
    size_t key_start = i;
    while (i < s.len && !IsSpace(s.ptr[i])) i++;
    if (i == key_start) return false;
    size_t key_end = i;
    if (SkipWsFrom(s, i) != s.len) return false;
    *key = sv_sub(s, key_start, key_end - key_start);
    return true;
}

// `%[cite[%a/]-:(.-)%]`.
static bool FindNextOrgCiteSpan(StrView line, size_t pos, size_t *match_start, size_t *match_end, StrView *body) {
    for (;;) {
        if (pos + 5 > line.len) return false;
        size_t s = FindFrom(line, "[cite", pos);
        if (s == SV_NPOS) return false;
        size_t i = s + 5;
        while (i < line.len && (IsAlpha(line.ptr[i]) || line.ptr[i] == '/')) i++;
        if (i >= line.len || line.ptr[i] != ':') {
            pos = s + 1;
            continue;
        }
        size_t body_start = i + 1;
        size_t close = FindCharFrom(line, ']', body_start);
        if (close == SV_NPOS) {
            pos = s + 1;
            continue;
        }
        *match_start = s;
        *match_end = close;
        *body = sv_sub(line, body_start, close - body_start);
        return true;
    }
}

static int SizeToInt(size_t v) { return v > (size_t)INT_MAX ? INT_MAX : (int)v; }

void editor_org_cite_spans_free(EditorOrgCiteSpanArray *a) {
    for (size_t i = 0; i < a->len; i++) strlist_free(&a->items[i].keys);
    array_free(a);
}

void editor_org_bib_cite_spans(StrView line, EditorOrgCiteSpanArray *out) {
    size_t first = out->len;
    size_t pos = 0, match_start = 0, match_end = 0;
    StrView body;
    ViewArray parts = ARRAY_INIT;
    while (FindNextOrgCiteSpan(line, pos, &match_start, &match_end, &body)) {
        pos = match_end + 1;
        EditorOrgCiteSpan span = {SizeToInt(match_start) + 1, SizeToInt(match_end) + 1, STRLIST_INIT};
        BibSplitTopLevel(body, ';', &parts);
        for (size_t k = 0; k < parts.len; k++) {
            StrView key;
            if (BibMatchAtKey(parts.items[k], &key)) strlist_push(&span.keys, key);
        }
        if (span.keys.len) array_push(out, span);
    }
    array_free(&parts);

    static const char *const kLegacy[] = {"citeauthor", "citeyear", "citep", "citet", "cite"};
    const size_t n = line.len;
    size_t p = 0;
    while (p < n) {
        bool matched = false;
        char prev = p > 0 ? line.ptr[p - 1] : '\0';
        bool prev_is_word = prev != '\0' && IsBibWordChar(prev);
        if (prev != '[' && !prev_is_word) {
            for (size_t x = 0; x < sizeof kLegacy / sizeof kLegacy[0] && !matched; x++) {
                size_t plen = strlen(kLegacy[x]);
                if (!(p + plen < n && memcmp(line.ptr + p, kLegacy[x], plen) == 0 && line.ptr[p + plen] == ':')) continue;
                size_t after = p + plen + 1;
                char after_char = after < n ? line.ptr[after] : '\0';
                if (after_char == '@' || after_char == '\0' || !IsBibKeyChar(after_char)) continue;
                size_t j = after, key_start = after;
                EditorOrgCiteSpan span = {SizeToInt(p) + 1, SizeToInt(after), STRLIST_INIT};
                while (j < n) {
                    char c = line.ptr[j];
                    if (IsBibKeyChar(c)) {
                        j++;
                    } else if (c == ',' && j + 1 < n && IsBibKeyChar(line.ptr[j + 1])) {
                        strlist_push(&span.keys, sv_sub(line, key_start, j - key_start));
                        j++;
                        key_start = j;
                    } else {
                        break;
                    }
                }
                strlist_push(&span.keys, sv_sub(line, key_start, j - key_start));
                span.col_end = SizeToInt(j);
                array_push(out, span);
                p = j;
                matched = true;
            }
        }
        if (!matched) p++;
    }
    // Left to right by starting column (no two spans share one).
    for (size_t i = first + 1; i < out->len; i++) {
        EditorOrgCiteSpan v = out->items[i];
        size_t j = i;
        while (j > first && out->items[j - 1].col_start > v.col_start) {
            out->items[j] = out->items[j - 1];
            j--;
        }
        out->items[j] = v;
    }
}

void editor_org_bib_cite_at_cursor(const EditorOrgEditHost *host, StrList *out) {
    int row, col;
    Cursor1(host, &row, &col);
    HostLines l = ReadLines(host);
    if (row >= 1 && (size_t)row <= l.n) {
        EditorOrgCiteSpanArray spans = ARRAY_INIT;
        editor_org_bib_cite_spans(l.v[row - 1], &spans);
        for (size_t i = 0; i < spans.len; i++) {
            if (col >= spans.items[i].col_start && col <= spans.items[i].col_end) {
                for (size_t k = 0; k < spans.items[i].keys.len; k++) strlist_push(out, str_view(&spans.items[i].keys.items[k]));
                break;
            }
        }
        editor_org_cite_spans_free(&spans);
    }
    FreeLines(&l);
}

// --- Roam --------------------------------------------------------------------------------------

void editor_org_roam_files_in(const StrView *dirs, size_t n, EditorOrgListDirFn list, void *ctx, StrList *out) {
    Str path = STR_INIT;
    for (size_t d = 0; d < n; d++) {
        StrList names = STRLIST_INIT;
        EditorOrgBoolArray is_dir = ARRAY_INIT;
        list(ctx, dirs[d], &names, &is_dir);
        for (size_t i = 0; i < names.len; i++) {
            if (!editor_org_has_org_extension(str_view(&names.items[i]))) continue;
            str_set(&path, dirs[d]);
            str_push(&path, '/');
            str_append(&path, str_view(&names.items[i]));
            strlist_push(out, str_view(&path));
        }
        strlist_free(&names);
        array_free(&is_dir);
    }
    str_free(&path);
}

bool editor_org_roam_title_of(const StrView *lines, size_t n, const StrView *kws, size_t nk, StrView *title) {
    for (size_t i = 0; i < n; i++) {
        if (editor_org_match_title_keyword(lines[i], title)) return true;
    }
    OrgHeadlineParse h;
    org_headline_parse_init(&h);
    for (size_t i = 0; i < n; i++) {
        editor_org_parse_headline(lines[i], kws, nk, &h);
        if (!h.is_headline) continue;
        // The title borrowed from the line: the parse trims it from there.
        size_t at = h.title.len ? sv_find(lines[i], str_view(&h.title), 0) : 0;
        *title = h.title.len ? sv_sub(lines[i], at, h.title.len) : sv_make("", 0);
        org_headline_parse_free(&h);
        return true;
    }
    org_headline_parse_free(&h);
    return false;
}

static bool IsAnyHeadline(StrView line) {
    OrgHeadlineParse h;
    org_headline_parse_init(&h);
    editor_org_parse_headline(line, NULL, 0, &h);
    bool is = h.is_headline;
    org_headline_parse_free(&h);
    return is;
}

void editor_org_roam_ensure_id(const EditorOrgEditHost *host, Str *out) {
    HostLines l = ReadLines(host);
    for (size_t i = 0; i < l.n; i++) {
        if (IsAnyHeadline(l.v[i])) break;
        StrView id;
        if (editor_org_match_id_property(l.v[i], &id)) {
            str_set(out, id);
            FreeLines(&l);
            return;
        }
    }
    FreeLines(&l);
    // `YYYYMMDDHHMMSS-NNNN`, the suffix random.
    struct tm tmv;
    LocalNow(&tmv);
    str_clear(out);
    AppendStrftime(out, "%Y%m%d%H%M%S", &tmv);
    static bool seeded = false;
    static Mt19937 rng;
    if (!seeded) {
        uint32_t seed = 0;
        if (!os_random_bytes(&seed, sizeof seed)) seed = (uint32_t)time(NULL);
        mt19937_seed(&rng, seed);
        seeded = true;
    }
    char buf[16];
    snprintf(buf, sizeof buf, "-%u", 1000u + mt19937_next(&rng) % 9000u);
    str_append_cstr(out, buf);
    StrList with = STRLIST_INIT;
    strlist_push_cstr(&with, ":PROPERTIES:");
    Str idline = STR_INIT;
    str_append_cstr(&idline, ":ID:       ");
    str_append(&idline, str_view(out));
    strlist_push(&with, str_view(&idline));
    strlist_push_cstr(&with, ":END:");
    Replace(host, 0, 0, &with);
    strlist_free(&with);
    str_free(&idline);
}

void editor_org_roam_find_backlink_lines(const StrView *lines, size_t n, StrView target_id, OrgIntArray *out) {
    Str needle = STR_INIT;
    str_append_cstr(&needle, "[[id:");
    str_append(&needle, target_id);
    for (size_t i = 0; i < n; i++) {
        if (sv_find(lines[i], str_view(&needle), 0) != SV_NPOS) array_push(out, SizeToInt(i + 1));
    }
    str_free(&needle);
}

void editor_org_roam_parse_file_index(const StrView *lines, size_t n, const StrView *kws, size_t nk,
                                      EditorOrgRoamIndex *out) {
    out->has_id = out->has_title = false;
    out->id = out->title = sv_make("", 0);
    for (size_t i = 0; i < n; i++) {
        if (IsAnyHeadline(lines[i])) break;
        if (editor_org_match_id_property(lines[i], &out->id)) {
            out->has_id = true;
            break;
        }
    }
    if (!out->has_id) return;
    out->has_title = editor_org_roam_title_of(lines, n, kws, nk, &out->title);
    StrMap seen;
    strmap_init(&seen, sizeof(char));
    StrList ids = STRLIST_INIT;
    for (size_t i = 0; i < n; i++) {
        strlist_free(&ids);
        ids = (StrList)STRLIST_INIT;
        editor_org_extract_id_link_targets(lines[i], &ids);
        for (size_t k = 0; k < ids.len; k++) {
            bool added = false;
            strmap_put(&seen, str_view(&ids.items[k]), &added);
            if (added) strlist_push(&out->links, str_view(&ids.items[k]));
        }
    }
    strlist_free(&ids);
    strmap_free(&seen);
}

// --- Tables ----------------------------------------------------------------------------------

void editor_org_table_row_free(EditorOrgTableRow *r) {
    array_free(&r->cells);
    r->is_row = r->is_sep = false;
}

void editor_org_table_row_parse(StrView line, EditorOrgTableRow *out) {
    out->is_row = out->is_sep = false;
    out->cells.len = 0;
    size_t i = SkipWsFrom(line, 0);
    if (i >= line.len || line.ptr[i] != '|') return;
    out->is_row = true;
    // `|---+---|` (Org), and `|-----|` / `|:----|` (a Markdown delimiter row).
    if (i + 1 < line.len &&
        (line.ptr[i + 1] == '-' || (line.ptr[i + 1] == ':' && i + 2 < line.len && line.ptr[i + 2] == '-'))) {
        out->is_sep = true;
        return;
    }
    size_t bar = i, end = line.len;
    while (end > bar + 1 && IsSpace(line.ptr[end - 1])) end--;
    StrView inner = end > bar + 1 && line.ptr[end - 1] == '|' ? sv_sub(line, bar + 1, end - 1 - (bar + 1))
                                                               : sv_sub(line, bar + 1, end - (bar + 1));
    size_t start = 0;
    for (size_t k = 0; k <= inner.len; k++) {
        if (k == inner.len || inner.ptr[k] == '|') {
            array_push(&out->cells, editor_org_trim(sv_sub(inner, start, k - start)));
            start = k + 1;
        }
    }
}

void editor_org_table_align(const EditorOrgEditHost *host) {
    int row, col;
    Cursor1(host, &row, &col);
    HostLines l = ReadLines(host);
    const int n = LineCount(l.n);
    EditorOrgTableRow r = {false, false, ARRAY_INIT};
    if (row >= 1 && row <= n) editor_org_table_row_parse(l.v[row - 1], &r);
    if (row < 1 || row > n || !r.is_row) {
        editor_org_table_row_free(&r);
        FreeLines(&l);
        NotifyC(host, "Not on a table row", true);
        return;
    }
    int top = row, bot = row;
    for (;;) {
        if (top <= 1) break;
        editor_org_table_row_parse(l.v[top - 2], &r);
        if (!r.is_row) break;
        top--;
    }
    for (;;) {
        if (bot >= n) break;
        editor_org_table_row_parse(l.v[bot], &r);
        if (!r.is_row) break;
        bot++;
    }
    OrgIntArray widths = ARRAY_INIT;
    for (int i = top; i <= bot; i++) {
        editor_org_table_row_parse(l.v[i - 1], &r);
        if (r.is_sep) continue;
        for (size_t ci = 0; ci < r.cells.len; ci++) {
            if (ci >= widths.len) array_push(&widths, 0);
            int w = org_table_display_width(r.cells.items[ci]);
            if (w > widths.items[ci]) widths.items[ci] = w;
        }
    }
    // The rewritten rows, built before any is written back (the parse
    // borrows from the lines the writes replace).
    StrList out = STRLIST_INIT;
    Str line = STR_INIT;
    for (int i = top; i <= bot; i++) {
        editor_org_table_row_parse(l.v[i - 1], &r);
        str_set(&line, SV_LIT("|"));
        for (size_t c = 0; c < widths.len; c++) {
            if (r.is_sep) {
                if (c > 0) str_push(&line, '+');
                for (int k = 0; k < widths.items[c] + 2; k++) str_push(&line, '-');
            } else {
                if (c > 0) str_push(&line, '|');
                StrView cell = c < r.cells.len ? r.cells.items[c] : sv_make("", 0);
                str_push(&line, ' ');
                str_append(&line, cell);
                for (int k = org_table_display_width(cell); k < widths.items[c]; k++) str_push(&line, ' ');
                str_push(&line, ' ');
            }
        }
        str_push(&line, '|');
        strlist_push(&out, str_view(&line));
    }
    FreeLines(&l);
    editor_org_table_row_free(&r);
    for (int i = top; i <= bot; i++) host->set_line(host->ctx, i - 1, str_view(&out.items[i - top]));
    str_free(&line);
    strlist_free(&out);
    array_free(&widths);
}

// --- Links, timestamps, footnotes, planning ----------------------------------------------------

void editor_org_link_at_cursor(const EditorOrgEditHost *host, EditorOrgLinkAt *out) {
    memset(out, 0, sizeof *out);
    int row, col;
    Cursor1(host, &row, &col);
    const StrList *lines = host->lines(host->ctx);
    if (row < 1 || (size_t)row > lines->len) return;
    StrView line = str_view(&lines->items[row - 1]);
    size_t pos = 0;
    for (;;) {
        size_t open = FindFrom(line, "[[", pos);
        if (open == SV_NPOS) break;
        size_t close = FindFrom(line, "]]", open + 2);
        if (close == SV_NPOS) break;
        long long s = (long long)open + 1, e = (long long)close + 2;
        if (col >= s && col <= e) {
            out->found = true;
            editor_org_split_link_target_desc(sv_sub(line, open + 2, close - (open + 2)), &out->target,
                                              &out->has_desc, &out->desc);
            return;
        }
        pos = close + 2;
    }
}

// The next `open YYYY-MM-DD ... close` at/after `pos`.
static bool FindTimestamp(StrView line, size_t pos, char open, char close, size_t *s, size_t *e, StrView *body) {
    for (;;) {
        size_t o = FindCharFrom(line, open, pos);
        if (o == SV_NPOS) return false;
        size_t i = o + 1;
        bool ok = editor_org_is_digit_run(line, i, 4) && i + 4 < line.len && line.ptr[i + 4] == '-' &&
                  editor_org_is_digit_run(line, i + 5, 2) && i + 7 < line.len && line.ptr[i + 7] == '-' &&
                  editor_org_is_digit_run(line, i + 8, 2);
        size_t close_pos = ok ? FindCharFrom(line, close, i + 10) : SV_NPOS;
        if (close_pos == SV_NPOS) {
            pos = o + 1;
            continue;
        }
        *s = o;
        *e = close_pos;
        *body = sv_sub(line, i, close_pos - i);
        return true;
    }
}

void editor_org_timestamp_at(StrView line, int col, EditorOrgTimestampAt *out) {
    memset(out, 0, sizeof *out);
    for (int pass = 0; pass < 2; pass++) {
        char open = pass == 0 ? '<' : '[', close = pass == 0 ? '>' : ']';
        size_t pos = 0, s0, e0;
        StrView body;
        while (FindTimestamp(line, pos, open, close, &s0, &e0, &body)) {
            int s = SizeToInt(s0) + 1, e = SizeToInt(e0) + 1;
            if (col >= s && col <= e) {
                out->found = true;
                out->col_start = s;
                out->col_end = e;
                out->body = body;
                out->active = pass == 0;
                return;
            }
            pos = e0 + 1;
        }
    }
}

void editor_org_timestamp_insert(const EditorOrgEditHost *host, bool active) {
    int row, col;
    Cursor1(host, &row, &col);
    const StrList *lines = host->lines(host->ctx);
    // HEAD indexed the row unchecked and threw from substr past the end;
    // out of range does nothing here.
    if (row < 1 || (size_t)row > lines->len) return;
    StrView line = str_view(&lines->items[row - 1]);
    if (col < 1 || (size_t)(col - 1) > line.len) return;
    Str body = STR_INIT, ts = STR_INIT, nl = STR_INIT;
    editor_org_format_date_now(&body);
    Wrapped(&ts, active ? '<' : '[', str_view(&body), active ? '>' : ']');
    str_append(&nl, sv_sub(line, 0, (size_t)(col - 1)));
    str_append(&nl, str_view(&ts));
    str_append(&nl, sv_tail(line, (size_t)(col - 1)));
    host->set_line(host->ctx, row - 1, str_view(&nl));
    host->set_cursor(host->ctx, row - 1, col - 1 + SizeToInt(ts.len));
    str_free(&body);
    str_free(&ts);
    str_free(&nl);
}

static int Digits(StrView s, size_t pos, size_t n) {
    int v = 0;
    for (size_t i = pos; i < pos + n && i < s.len; i++) v = v * 10 + (s.ptr[i] - '0');
    return v;
}

void editor_org_timestamp_shift(const EditorOrgEditHost *host, int delta_days) {
    int row, col;
    Cursor1(host, &row, &col);
    const StrList *lines = host->lines(host->ctx);
    if (row < 1 || (size_t)row > lines->len) return;
    StrView line = str_view(&lines->items[row - 1]);
    EditorOrgTimestampAt m;
    editor_org_timestamp_at(line, col, &m);
    if (!m.found) {
        NotifyC(host, "No timestamp under cursor", true);
        return;
    }
    int y = Digits(m.body, 0, 4), mo = Digits(m.body, 5, 2), d = Digits(m.body, 8, 2);
    StrView rest = editor_org_timestamp_rest(m.body);
    time_t t = MakeLocal(y, mo, d, 12, 0);
    t += (time_t)delta_days * 86400;
    struct tm tmv;
    LocalOf(t, &tmv);
    Str nl = STR_INIT;
    str_append(&nl, sv_sub(line, 0, (size_t)(m.col_start - 1)));
    str_push(&nl, m.active ? '<' : '[');
    AppendStrftime(&nl, "%Y-%m-%d %a", &tmv);
    str_append(&nl, rest);
    str_push(&nl, m.active ? '>' : ']');
    str_append(&nl, sv_tail(line, (size_t)m.col_end));
    host->set_line(host->ctx, row - 1, str_view(&nl));
    str_free(&nl);
}

// The `[fn:name]` reference around 1-based `col`.
static bool FindFootnoteRefAt(StrView line, int col, StrView *name) {
    size_t pos = 0;
    for (;;) {
        size_t s = FindFrom(line, "[fn:", pos);
        if (s == SV_NPOS) return false;
        size_t i = s + 4, name_start = i;
        while (i < line.len && (IsAlnum(line.ptr[i]) || line.ptr[i] == '_' || line.ptr[i] == '-')) i++;
        if (i == name_start || i >= line.len || line.ptr[i] != ']') {
            pos = s + 1;
            continue;
        }
        long long s1 = (long long)s + 1, e1 = (long long)i + 1;
        if (col >= s1 && col <= e1) {
            *name = sv_sub(line, name_start, i - name_start);
            return true;
        }
        pos = i + 1;
    }
}

void editor_org_footnote_jump(const EditorOrgEditHost *host) {
    int row, col;
    Cursor1(host, &row, &col);
    HostLines l = ReadLines(host);
    if (row < 1 || (size_t)row > l.n) {
        FreeLines(&l);
        return;
    }
    StrView name;
    if (!FindFootnoteRefAt(l.v[row - 1], col, &name)) {
        FreeLines(&l);
        NotifyC(host, "No footnote under cursor", true);
        return;
    }
    Str def = STR_INIT;
    str_append_cstr(&def, "[fn:");
    str_append(&def, name);
    str_push(&def, ']');
    StrView d = str_view(&def);
    int target = -1;
    for (size_t i = 0; i < l.n && target < 0; i++) {
        if ((int)i + 1 != row && sv_starts_with(l.v[i], d)) target = (int)i;
    }
    for (size_t i = 0; i < l.n && target < 0; i++) {
        if ((int)i + 1 != row && sv_find(l.v[i], d, 0) != SV_NPOS) target = (int)i;
    }
    FreeLines(&l);
    if (target >= 0) {
        host->set_cursor(host->ctx, target, 0);
    } else {
        Str msg = STR_INIT;
        str_append_cstr(&msg, "No counterpart found for ");
        str_append(&msg, d);
        Notify(host, str_view(&msg), true);
        str_free(&msg);
    }
    str_free(&def);
}

void editor_org_set_planning(const EditorOrgEditHost *host, StrView kind, const StrView *kws, size_t nk) {
    int row = editor_org_headline_row_or_cursor(host, 0, kws, nk);
    if (row <= 0) return;
    Str body = STR_INIT, text = STR_INIT, tag = STR_INIT;
    editor_org_format_date_now(&body);
    str_append(&text, kind);
    str_append_cstr(&text, ": <");
    str_append(&text, str_view(&body));
    str_push(&text, '>');
    str_append(&tag, kind);
    str_push(&tag, ':');
    const StrList *lines = host->lines(host->ctx);
    StrView next = (size_t)row + 1 <= lines->len ? str_view(&lines->items[row]) : sv_make("", 0);
    bool matches = HasPrefixAt(next, SkipWsFrom(next, 0), str_view(&tag));
    if (matches) host->set_line(host->ctx, row, str_view(&text));
    else ReplaceOne(host, row, row, str_view(&text));
    str_free(&body);
    str_free(&text);
    str_free(&tag);
}

// --- The block settings popup ------------------------------------------------

void editor_setting_row_init(EditorSettingRow *row) {
    org_header_arg_spec_init(&row->spec);
    str_init(&row->value);
    row->row = -1;
}

void editor_setting_row_free(EditorSettingRow *row) {
    org_header_arg_spec_free(&row->spec);
    str_free(&row->value);
}

void editor_setting_row_copy(EditorSettingRow *dst, const EditorSettingRow *src) {
    org_header_arg_spec_copy(&dst->spec, &src->spec);
    str_init(&dst->value);
    str_set(&dst->value, str_view(&src->value));
    dst->row = src->row;
}

void editor_setting_rows_clear(EditorSettingRowList *rows) {
    for (size_t i = 0; i < rows->len; i++) editor_setting_row_free(&rows->items[i]);
    rows->len = 0;
}

void editor_setting_rows_free(EditorSettingRowList *rows) {
    editor_setting_rows_clear(rows);
    array_free(rows);
}

EditorSettingRow *editor_setting_rows_push(EditorSettingRowList *rows) {
    EditorSettingRow *row = array_push_zeroed(rows, 1);
    editor_setting_row_init(row);
    return row;
}

void editor_org_settings_free(EditorState *ed) {
    editor_setting_rows_clear(&ed->org_settings_rows_);
    array_free(&ed->org_settings_rows_);
    str_free(&ed->org_settings_title_);
    str_free(&ed->org_settings_list_filter_);
    str_free(&ed->org_settings_list_before_);
    str_free(&ed->org_settings_pending_);
    str_free(&ed->org_settings_results_);
}

static bool settings_row_valid(const EditorState *ed, int index) {
    return index >= 0 && (size_t)index < ed->org_settings_rows_.len;
}

void editor_org_settings_begin(EditorState *ed, const EditorOrgSettingsHost *host, int buffer_id, bool mepml,
                               int begin_row) {
    if (mepml) {
        host->begin_mepml(ed, begin_row);
        return;
    }
    if (!host->buffer(ed, buffer_id)) return;
    const OrgBlockCard *card = host->find_card(ed, buffer_id, begin_row);
    if (!card) {
        host->notify(ed, sv_from_cstr("No block here"), true);
        return;
    }
    if (!org_block_has_settings(str_view(&card->kind))) {
        // `quote`/`verse`/`export` blocks get a card but no gear, so this
        // is only reachable from `:MepOrgBlockSettings` with the cursor
        // parked in one -- worth saying why rather than doing nothing.
        Str msg = STR_INIT;
        str_append_cstr(&msg, "A ");
        str_append(&msg, str_view(&card->kind));
        str_append_cstr(&msg, " block has no header arguments to set");
        host->notify(ed, str_view(&msg), true);
        str_free(&msg);
        return;
    }
    editor_org_settings_end_panel_session(ed, host);  // this popup edits a block, not mep's settings
    ed->org_settings_buffer_ = buffer_id;
    ed->org_settings_begin_row_ = begin_row;
    ed->org_settings_index_ = 0;
    ed->org_settings_editing_ = false;
    str_clear(&ed->org_settings_pending_);
    ed->org_settings_pending_cursor_ = 0;
    ed->overlay_previous_mode_ = ed->mode_;
    ed->mode_ = EDITOR_MODE_ORG_BLOCK_SETTINGS;
    editor_org_settings_reload(ed, host);
    // Reload closes the popup again if the block turned out not to be
    // one it can edit; nothing above this point has touched the buffer.
    if (ed->org_settings_rows_.len == 0 && ed->mode_ == EDITOR_MODE_ORG_BLOCK_SETTINGS) host->restore_from_overlay(ed);
}

void editor_org_settings_reload(EditorState *ed, const EditorOrgSettingsHost *host) {
    // A Settings session's rows belong to whoever opened the popup and are
    // not derived from a buffer, so there is nothing to re-read.
    if (ed->settings_source_ == EDITOR_SETTINGS_MEP_SETTINGS) return;
    if (ed->settings_source_ == EDITOR_SETTINGS_MEPML_BLOCK) {
        host->mepml_reload(ed);
        return;
    }
    editor_setting_rows_clear(&ed->org_settings_rows_);
    str_clear(&ed->org_settings_results_);
    const BufferCore *buf = host->buffer(ed, ed->org_settings_buffer_);
    if (!buf) {
        if (ed->mode_ == EDITOR_MODE_ORG_BLOCK_SETTINGS) host->restore_from_overlay(ed);
        return;
    }
    const OrgBlockCard *card = host->find_card(ed, ed->org_settings_buffer_, ed->org_settings_begin_row_);
    // The block moved or stopped being one (the buffer was edited from
    // under the popup -- a collaborator's edit, an undo). Closing beats
    // editing whatever now happens to sit on that row.
    if (!card || !org_block_has_settings(str_view(&card->kind))) {
        if (ed->mode_ == EDITOR_MODE_ORG_BLOCK_SETTINGS) host->restore_from_overlay(ed);
        return;
    }
    str_set(&ed->org_settings_title_, card->is_src && card->lang.len ? str_view(&card->lang) : str_view(&card->kind));
    str_append_cstr(&ed->org_settings_title_, " block settings");
    const int begin = ed->org_settings_begin_row_;
    const StrView begin_line =
        begin >= 0 && (size_t)begin < buf->lines.len ? str_view(&buf->lines.items[begin]) : sv_make(NULL, 0);
    for (size_t i = 0; i < card->options.len; i++) {
        const OrgBlockOption *opt = &card->options.items[i];
        if (sv_eq(str_view(&opt->key), sv_from_cstr("results"))) str_set(&ed->org_settings_results_, str_view(&opt->value));
    }
    OrgDocHeaderArgSpecArray specs = ARRAY_INIT;
    org_header_arg_specs_for(str_view(&card->kind), str_view(&card->lang), &specs);
    for (size_t k = 0; k < specs.len; k++) {
        EditorSettingRow row;
        editor_setting_row_init(&row);
        org_header_arg_spec_free(&row.spec);
        row.spec = specs.items[k];  // (taken: the array is only freed below)
        org_header_arg_spec_init(&specs.items[k]);
        if (row.spec.kind == ORG_HEADER_ARG_SWITCH) {
            // A switch is never on a `#+HEADER:` line -- org reads it
            // from the `#+begin_` line's own switch region.
            if (org_block_line_has_switch(begin_line, str_view(&row.spec.key))) str_set(&row.value, sv_from_cstr("yes"));
            row.row = begin;
        } else {
            for (size_t i = 0; i < card->options.len; i++) {
                const OrgBlockOption *opt = &card->options.items[i];
                if (!sv_eq(str_view(&opt->key), str_view(&row.spec.key))) continue;
                // Where the winning value was written: the `#+begin_`
                // line when it sets the key, else the `#+HEADER:` line
                // that does (the `#+begin_` line is parsed last).
                str_set(&row.value, str_view(&opt->value));
                row.row = opt->row;
                break;
            }
            // The four `:results` rows each own one word of that one value.
            if (row.spec.facet.len) {
                Str v = STR_INIT;
                org_results_facet_value(str_view(&ed->org_settings_results_), str_view(&row.spec.facet), &v);
                str_free(&row.value);
                row.value = v;
            }
        }
        array_push(&ed->org_settings_rows_, row);
    }
    org_header_arg_specs_free(&specs);
    if (ed->org_settings_index_ >= (int)ed->org_settings_rows_.len) ed->org_settings_index_ = (int)ed->org_settings_rows_.len - 1;
    if (ed->org_settings_index_ < 0) ed->org_settings_index_ = 0;
}

void editor_org_settings_apply(EditorState *ed, const EditorOrgSettingsHost *host, int index, StrView value) {
    if (!settings_row_valid(ed, index)) return;
    if (ed->settings_source_ == EDITOR_SETTINGS_MEPML_BLOCK) {
        host->mepml_apply(ed, index, value);
        return;
    }
    if (ed->settings_source_ == EDITOR_SETTINGS_MEP_SETTINGS) {
        EditorSettingRow *row = &ed->org_settings_rows_.items[index];
        if (sv_eq(value, str_view(&row->value))) return;  // nothing changed
        // The row is updated here rather than by re-reading anything: the
        // panel's Lua side owns the value now, and the popup has to show
        // the new one immediately whether or not applying it had any
        // visible effect. (`value` may be one of the row's own strings.)
        Str v = STR_INIT;
        str_set(&v, value);
        str_free(&row->value);
        row->value = v;
        // commit = true: apply it AND write it to settings.json.
        if (ed->settings_change_ref_ != 0)
            host->lua_change(ed, ed->settings_change_ref_, str_view(&row->spec.key), str_view(&row->value), true);
        return;
    }
    BufferCore *buf = host->buffer(ed, ed->org_settings_buffer_);
    if (!buf) return;
    const EditorSettingRow *row = &ed->org_settings_rows_.items[index];
    if (sv_eq(value, str_view(&row->value))) return;  // nothing to write
    const int target = row->row >= 0 ? row->row : ed->org_settings_begin_row_;
    if (target < 0 || (size_t)target >= buf->lines.len) return;
    const StrView line = str_view(&buf->lines.items[target]);
    Str updated = STR_INIT;
    if (row->spec.kind == ORG_HEADER_ARG_SWITCH) {
        org_set_block_switch_on_line(line, str_view(&row->spec.key), value.len > 0, &updated);
    } else if (row->spec.facet.len) {
        // One facet changes, the other three keep their words -- so the
        // whole `:results` value is recomposed and written as one.
        Str results = STR_INIT;
        org_results_with_facet(str_view(&ed->org_settings_results_), str_view(&row->spec.facet), value, &results);
        org_set_header_arg_on_line(line, sv_from_cstr("results"), str_view(&results), &updated);
        str_free(&results);
    } else {
        Str quoted = STR_INIT;
        org_quote_header_arg_value(value, &quoted);
        org_set_header_arg_on_line(line, str_view(&row->spec.key), str_view(&quoted), &updated);
        str_free(&quoted);
    }
    if (sv_eq(str_view(&updated), line)) {
        str_free(&updated);
        return;
    }
    // One undo entry per option committed: the popup stages a value
    // while it is being edited and only lands here once.
    const int buffer_id = ed->org_settings_buffer_;
    host->push_undo(ed, buffer_id);
    buf = host->buffer(ed, buffer_id);
    str_free(&buf->lines.items[target]);
    buf->lines.items[target] = updated;
    buf->modified = true;
    editor_org_settings_reload(ed, host);
}

void editor_org_settings_preview(EditorState *ed, const EditorOrgSettingsHost *host, int index, StrView value) {
    if (ed->settings_source_ != EDITOR_SETTINGS_MEP_SETTINGS) return;
    if (!settings_row_valid(ed, index)) return;
    if (ed->settings_change_ref_ == 0) return;
    // Deliberately does NOT touch the row's value: it still holds what was
    // committed, which is what the list draws its checkmark against and
    // what cancelling goes back to. Only the live UI moves.
    host->lua_change(ed, ed->settings_change_ref_, str_view(&ed->org_settings_rows_.items[index].spec.key), value, false);
}

void editor_org_settings_list_matches(const EditorState *ed, OrgIntArray *out) {
    out->len = 0;
    if (!settings_row_valid(ed, ed->org_settings_index_)) return;
    const OrgDocHeaderArgSpec *spec = &ed->org_settings_rows_.items[ed->org_settings_index_].spec;
    const StrView filter = str_view(&ed->org_settings_list_filter_);
    for (size_t i = 0; i < spec->choices.len; i++) {
        // Matched against both halves: someone who knows the model id
        // types "haiku", someone reading the list types "Haiku", and the
        // label is not always derived from the value.
        const StrView value = str_view(&spec->choices.items[i]);
        const StrView label = i < spec->choice_labels.len ? str_view(&spec->choice_labels.items[i]) : value;
        if (org_settings_filter_match(value, filter) || org_settings_filter_match(label, filter)) array_push(out, (int)i);
    }
}

void editor_org_settings_list_open_at_focus(EditorState *ed) {
    if (!settings_row_valid(ed, ed->org_settings_index_)) return;
    const EditorSettingRow *row = &ed->org_settings_rows_.items[ed->org_settings_index_];
    if (!row->spec.list_popup) return;
    str_clear(&ed->org_settings_list_filter_);
    str_set(&ed->org_settings_list_before_, str_view(&row->value));
    // Opens on what the row already holds, so Enter-then-Enter is a
    // no-op rather than a silent jump to the first choice.
    ed->org_settings_list_index_ = 0;
    for (size_t i = 0; i < row->spec.choices.len; i++) {
        if (sv_eq(str_view(&row->spec.choices.items[i]), str_view(&row->value))) {
            ed->org_settings_list_index_ = (int)i;
            break;
        }
    }
    ed->org_settings_list_open_ = true;
    ed->org_settings_editing_ = true;
    str_set(&ed->org_settings_pending_, str_view(&row->value));
}

void editor_org_settings_list_close(EditorState *ed, const EditorOrgSettingsHost *host, bool commit) {
    if (!ed->org_settings_list_open_) return;
    const int row_index = ed->org_settings_index_;
    const int choice = ed->org_settings_list_index_;
    Str filter = ed->org_settings_list_filter_, before = ed->org_settings_list_before_;
    str_init(&ed->org_settings_list_filter_);
    str_init(&ed->org_settings_list_before_);
    // Cleared before applying, because applying can reread the rows (the
    // org path) or notify, and neither should see a list that is still
    // nominally open.
    ed->org_settings_list_index_ = -1;
    ed->org_settings_list_open_ = false;
    ed->org_settings_editing_ = false;
    str_clear(&ed->org_settings_pending_);
    if (settings_row_valid(ed, row_index)) {
        const OrgDocHeaderArgSpec *spec = &ed->org_settings_rows_.items[row_index].spec;
        const bool live_preview = spec->live_preview;
        if (!commit) {
            // Put back whatever live_preview has been trying on.
            if (live_preview) editor_org_settings_preview(ed, host, row_index, str_view(&before));
        } else if (choice >= 0 && (size_t)choice < spec->choices.len) {
            Str value = STR_INIT;
            str_set(&value, str_view(&spec->choices.items[choice]));
            editor_org_settings_apply(ed, host, row_index, str_view(&value));
            str_free(&value);
        } else if (spec->allow_custom && filter.len) {
            // No choice under the highlight: with allow_custom the filter
            // itself is the answer (a model name the list could never have
            // listed).
            editor_org_settings_apply(ed, host, row_index, str_view(&filter));
        } else if (live_preview) {
            editor_org_settings_preview(ed, host, row_index, str_view(&before));
        }
    }
    str_free(&filter);
    str_free(&before);
}

// The focused row's choice under the list's highlight, staged (and tried
// out with live_preview).
static void settings_list_stage(EditorState *ed, const EditorOrgSettingsHost *host) {
    const EditorSettingRow *row = &ed->org_settings_rows_.items[ed->org_settings_index_];
    str_set(&ed->org_settings_pending_, str_view(&row->spec.choices.items[ed->org_settings_list_index_]));
    if (row->spec.live_preview)
        editor_org_settings_preview(ed, host, ed->org_settings_index_, str_view(&ed->org_settings_pending_));
}

void editor_org_settings_list_step(EditorState *ed, const EditorOrgSettingsHost *host, int direction) {
    if (!ed->org_settings_list_open_) return;
    OrgIntArray matches = ARRAY_INIT;
    editor_org_settings_list_matches(ed, &matches);
    const int choice = editor_overlay_visible_choice(matches.items, matches.len, ed->org_settings_list_index_, direction);
    array_free(&matches);
    if (choice < 0) return;
    ed->org_settings_list_index_ = choice;
    settings_list_stage(ed, host);
}

void editor_org_settings_list_clamp_to_filter(EditorState *ed, const EditorOrgSettingsHost *host) {
    if (!ed->org_settings_list_open_) return;
    OrgIntArray matches = ARRAY_INIT;
    editor_org_settings_list_matches(ed, &matches);
    const int choice = editor_overlay_visible_choice(matches.items, matches.len, ed->org_settings_list_index_, 0);
    array_free(&matches);
    if (choice == ed->org_settings_list_index_) return;
    ed->org_settings_list_index_ = choice;
    if (choice < 0) return;
    settings_list_stage(ed, host);
}

void editor_org_settings_list_choose(EditorState *ed, const EditorOrgSettingsHost *host, int choice_index) {
    if (!ed->org_settings_list_open_) return;
    if (settings_row_valid(ed, ed->org_settings_index_) && choice_index >= 0 &&
        (size_t)choice_index < ed->org_settings_rows_.items[ed->org_settings_index_].spec.choices.len) {
        ed->org_settings_list_index_ = choice_index;
        editor_org_settings_list_close(ed, host, true);
        return;
    }
    editor_org_settings_list_close(ed, host, false);
}

void editor_org_settings_select(EditorState *ed, const EditorOrgSettingsHost *host, int index, bool begin_edit) {
    if (!settings_row_valid(ed, index)) return;
    // A click elsewhere while a field is open commits it first, the way
    // clicking out of a form field does -- never silently discards it.
    if (ed->org_settings_editing_ && index != ed->org_settings_index_) editor_org_settings_commit_edit(ed, host);
    // That commit wrote to the buffer and reread the rows, which closes
    // the popup outright if the block went away underneath it -- so the
    // row asked for may no longer be one.
    if ((size_t)index >= ed->org_settings_rows_.len) return;
    ed->org_settings_index_ = index;
    if (!begin_edit || ed->org_settings_editing_) return;
    // A list_popup row opens its drop-down instead of staging an inline value.
    if (ed->org_settings_rows_.items[index].spec.list_popup) {
        editor_org_settings_list_open_at_focus(ed);
        return;
    }
    ed->org_settings_editing_ = true;
    str_set(&ed->org_settings_pending_, str_view(&ed->org_settings_rows_.items[index].value));
    // The caret starts at the end.
    ed->org_settings_pending_cursor_ = ed->org_settings_pending_.len;
}

void editor_org_settings_commit_edit(EditorState *ed, const EditorOrgSettingsHost *host) {
    if (!ed->org_settings_editing_) return;
    // A drop-down has its own commit path (and its own notion of what the
    // highlighted choice is).
    if (ed->org_settings_list_open_) {
        editor_org_settings_list_close(ed, host, true);
        return;
    }
    const int index = ed->org_settings_index_;
    Str value = ed->org_settings_pending_;
    str_init(&ed->org_settings_pending_);
    ed->org_settings_editing_ = false;
    ed->org_settings_pending_cursor_ = 0;
    editor_org_settings_apply(ed, host, index, str_view(&value));
    str_free(&value);
}

void editor_org_settings_end_panel_session(EditorState *ed, const EditorOrgSettingsHost *host) {
    if (ed->settings_change_ref_ != 0) host->lua_unref(ed, ed->settings_change_ref_);
    ed->settings_change_ref_ = 0;
    ed->settings_source_ = EDITOR_SETTINGS_ORG_BLOCK;
    // The list state is panel-only, and the org path shares these members
    // -- so it is cleared here rather than left for a later org popup to
    // open with a stale drop-down up.
    ed->org_settings_list_index_ = -1;
    ed->org_settings_list_open_ = false;
    str_clear(&ed->org_settings_list_filter_);
    str_clear(&ed->org_settings_list_before_);
    ed->org_settings_pending_cursor_ = 0;
}

void editor_org_settings_begin_panel(EditorState *ed, const EditorOrgSettingsHost *host, EditorSettingRowList *rows,
                                     StrView title, int on_change_ref) {
    if (rows->len == 0) {
        if (on_change_ref != 0) host->lua_unref(ed, on_change_ref);
        host->notify(ed, sv_from_cstr("No settings to show"), true);
        return;
    }
    editor_org_settings_end_panel_session(ed, host);  // reopening must not leak the previous callback
    ed->settings_source_ = EDITOR_SETTINGS_MEP_SETTINGS;
    ed->settings_change_ref_ = on_change_ref;
    editor_setting_rows_clear(&ed->org_settings_rows_);
    array_free(&ed->org_settings_rows_);
    ed->org_settings_rows_ = *rows;
    memset(rows, 0, sizeof *rows);
    str_set(&ed->org_settings_title_, title);
    // No buffer backs these rows; -1 keeps every org-side guard that checks
    // this from ever acting on them.
    ed->org_settings_buffer_ = -1;
    ed->org_settings_begin_row_ = -1;
    str_clear(&ed->org_settings_results_);
    ed->org_settings_index_ = 0;
    ed->org_settings_editing_ = false;
    str_clear(&ed->org_settings_pending_);
    ed->org_settings_pending_cursor_ = 0;
    ed->org_settings_list_index_ = -1;
    ed->org_settings_list_open_ = false;
    str_clear(&ed->org_settings_list_filter_);
    str_clear(&ed->org_settings_list_before_);
    ed->overlay_previous_mode_ = ed->mode_;
    ed->mode_ = EDITOR_MODE_ORG_BLOCK_SETTINGS;
}

void editor_org_settings_close(EditorState *ed, const EditorOrgSettingsHost *host) {
    if (ed->mode_ != EDITOR_MODE_ORG_BLOCK_SETTINGS) return;
    editor_org_settings_commit_edit(ed, host);  // Escape keeps what was typed, as everywhere else here
    editor_org_settings_end_panel_session(ed, host);
    host->restore_from_overlay(ed);
}
