// Object ids, object (de)serialization, signatures and dates.

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"
#include "git/git.h"
#include "git/sha1.h"

bool git_cancelled(const GitCancel *c) { return c && c->is_cancelled && c->is_cancelled(c->ctx); }

bool git_oid_is_null(const GitOid *o) {
    for (int i = 0; i < 20; i++)
        if (o->b[i]) return false;
    return true;
}

bool git_oid_eq(const GitOid *a, const GitOid *b) { return memcmp(a->b, b->b, 20) == 0; }
int git_oid_cmp(const GitOid *a, const GitOid *b) { return memcmp(a->b, b->b, 20); }
StrView git_oid_key(const GitOid *o) { return sv_make((const char *)o->b, 20); }

void git_oid_hex(const GitOid *o, char out[41]) {
    static const char kHex[] = "0123456789abcdef";
    for (size_t i = 0; i < 20; i++) {
        out[2 * i] = kHex[o->b[i] >> 4];
        out[2 * i + 1] = kHex[o->b[i] & 15];
    }
    out[40] = '\0';
}

void git_oid_append_hex(Str *out, const GitOid *o) {
    char h[41];
    git_oid_hex(o, h);
    str_append_n(out, h, 40);
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool git_oid_from_hex(StrView hex, GitOid *out) {
    if (hex.len != 40) return false;
    for (size_t i = 0; i < 20; i++) {
        const int hi = hex_val(hex.ptr[2 * i]), lo = hex_val(hex.ptr[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out->b[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

const char *git_type_name(GitObjType t) {
    switch (t) {
        case GIT_OBJ_COMMIT: return "commit";
        case GIT_OBJ_TREE: return "tree";
        case GIT_OBJ_BLOB: return "blob";
        case GIT_OBJ_TAG: return "tag";
        default: return "";
    }
}

GitObjType git_type_from_name(StrView name) {
    if (sv_eq_cstr(name, "commit")) return GIT_OBJ_COMMIT;
    if (sv_eq_cstr(name, "tree")) return GIT_OBJ_TREE;
    if (sv_eq_cstr(name, "blob")) return GIT_OBJ_BLOB;
    if (sv_eq_cstr(name, "tag")) return GIT_OBJ_TAG;
    return GIT_OBJ_NONE;
}

GitOid git_hash_object(GitObjType t, StrView data) {
    GitSha1 h;
    git_sha1_init(&h);
    char hdr[64];
    const int n = snprintf(hdr, sizeof hdr, "%s %zu", git_type_name(t), data.len);
    git_sha1_update(&h, hdr, (size_t)n + 1);  // including the NUL
    git_sha1_update(&h, data.ptr, data.len);
    GitOid o;
    git_sha1_final(&h, o.b);
    return o;
}

// ------------------------------------------------------------ signatures

void git_format_tz(Str *out, int minutes) {
    const int a = minutes < 0 ? -minutes : minutes;
    str_appendf(out, "%c%02d%02d", minutes < 0 ? '-' : '+', a / 60, a % 60);
}

void git_signature_free(GitSignature *s) {
    str_free(&s->name);
    str_free(&s->email);
    str_free(&s->tz_str);
    s->time = 0;
    s->tz = 0;
}

void git_signature_copy(GitSignature *dst, const GitSignature *src) {
    str_set(&dst->name, str_view(&src->name));
    str_set(&dst->email, str_view(&src->email));
    str_set(&dst->tz_str, str_view(&src->tz_str));
    dst->time = src->time;
    dst->tz = src->tz;
}

bool git_parse_signature(StrView line, GitSignature *out) {
    const size_t lt = sv_find_char(line, '<', 0);
    const size_t gt = sv_rfind_char(line, '>');
    if (lt == SV_NPOS || gt == SV_NPOS || gt < lt) return false;
    StrView name = sv_make(line.ptr, lt);
    while (name.len && name.ptr[name.len - 1] == ' ') name.len--;
    str_set(&out->name, name);
    str_set(&out->email, sv_make(line.ptr + lt + 1, gt - lt - 1));
    StrView rest = sv_tail(line, gt + 1);
    while (rest.len && rest.ptr[0] == ' ') rest = sv_tail(rest, 1);
    out->time = 0;
    out->tz = 0;
    str_set(&out->tz_str, SV_LIT("+0000"));
    size_t i = 0;
    while (i < rest.len && isdigit((unsigned char)rest.ptr[i])) {
        out->time = out->time * 10 + (rest.ptr[i] - '0');
        i++;
    }
    while (i < rest.len && rest.ptr[i] == ' ') i++;
    if (i < rest.len && (rest.ptr[i] == '+' || rest.ptr[i] == '-')) {
        const StrView tz = sv_tail(rest, i);
        size_t e = 1;
        while (e < tz.len && isdigit((unsigned char)tz.ptr[e])) e++;
        str_set(&out->tz_str, sv_make(tz.ptr, e));
        const int v = atoi(str_cstr(&out->tz_str) + 1);
        const int m = (v / 100) * 60 + v % 100;
        out->tz = tz.ptr[0] == '-' ? -m : m;
    }
    return true;
}

void git_format_signature(Str *out, const GitSignature *s) {
    str_append(out, str_view(&s->name));
    str_append(out, SV_LIT(" <"));
    str_append(out, str_view(&s->email));
    str_appendf(out, "> %lld ", (long long)s->time);
    if (s->tz_str.len) str_append(out, str_view(&s->tz_str));
    else git_format_tz(out, s->tz);
}

// ------------------------------------------------------------ commits

void git_commit_init(GitCommit *c) { memset(c, 0, sizeof *c); }

void git_commit_free(GitCommit *c) {
    array_free(&c->parents);
    git_signature_free(&c->author);
    git_signature_free(&c->committer);
    str_free(&c->encoding);
    str_free(&c->message);
    git_commit_init(c);
}

bool git_parse_commit(StrView data, GitCommit *out) {
    git_commit_free(out);
    size_t pos = 0;
    bool have_tree = false;
    while (pos < data.len) {
        size_t nl = sv_find_char(data, '\n', pos);
        if (nl == SV_NPOS) nl = data.len;
        const StrView line = sv_make(data.ptr + pos, nl - pos);
        pos = nl + 1;
        if (line.len == 0) {
            str_set(&out->message, sv_tail(data, pos < data.len ? pos : data.len));
            return have_tree;
        }
        if (line.ptr[0] == ' ') continue;  // continuation of a multi-line header (gpgsig, mergetag)
        const size_t sp = sv_find_char(line, ' ', 0);
        const StrView key = sp == SV_NPOS ? line : sv_make(line.ptr, sp);
        const StrView val = sp == SV_NPOS ? SV_LIT("") : sv_tail(line, sp + 1);
        if (sv_eq_cstr(key, "tree")) {
            have_tree = git_oid_from_hex(val, &out->tree);
        } else if (sv_eq_cstr(key, "parent")) {
            GitOid p;
            if (git_oid_from_hex(val, &p)) array_push(&out->parents, p);
        } else if (sv_eq_cstr(key, "author")) {
            git_parse_signature(val, &out->author);
        } else if (sv_eq_cstr(key, "committer")) {
            git_parse_signature(val, &out->committer);
        } else if (sv_eq_cstr(key, "encoding")) {
            str_set(&out->encoding, val);
        }
    }
    return have_tree;
}

void git_serialize_commit(Str *out, const GitCommit *c) {
    str_append(out, SV_LIT("tree "));
    git_oid_append_hex(out, &c->tree);
    str_push(out, '\n');
    for (size_t i = 0; i < c->parents.len; i++) {
        str_append(out, SV_LIT("parent "));
        git_oid_append_hex(out, &c->parents.items[i]);
        str_push(out, '\n');
    }
    str_append(out, SV_LIT("author "));
    git_format_signature(out, &c->author);
    str_append(out, SV_LIT("\ncommitter "));
    git_format_signature(out, &c->committer);
    str_push(out, '\n');
    if (c->encoding.len) {
        str_append(out, SV_LIT("encoding "));
        str_append(out, str_view(&c->encoding));
        str_push(out, '\n');
    }
    str_push(out, '\n');
    str_append(out, str_view(&c->message));
}

// Length of `line` with trailing whitespace removed (git's is_blank_line).
static size_t trimmed_len(StrView line) {
    size_t n = line.len;
    while (n && isspace((unsigned char)line.ptr[n - 1])) n--;
    return n;
}

static size_t line_end(StrView msg, size_t pos) {
    const size_t nl = sv_find_char(msg, '\n', pos);
    return nl == SV_NPOS ? msg.len : nl + 1;
}

static size_t skip_blank_lines(StrView msg, size_t pos) {
    while (pos < msg.len) {
        const size_t end = line_end(msg, pos);
        if (trimmed_len(sv_make(msg.ptr + pos, end - pos)) != 0) break;
        pos = end;
    }
    return pos;
}

void git_commit_subject(Str *out, StrView msg) {
    size_t pos = skip_blank_lines(msg, 0);
    bool first = true;
    while (pos < msg.len) {
        const size_t end = line_end(msg, pos);
        const size_t len = trimmed_len(sv_make(msg.ptr + pos, end - pos));
        if (len == 0) break;
        if (!first) str_push(out, ' ');
        str_append_n(out, msg.ptr + pos, len);
        first = false;
        pos = end;
    }
}

void git_commit_body(Str *out, StrView msg) {
    size_t pos = skip_blank_lines(msg, 0);
    while (pos < msg.len) {
        const size_t end = line_end(msg, pos);
        if (trimmed_len(sv_make(msg.ptr + pos, end - pos)) == 0) break;
        pos = end;
    }
    pos = skip_blank_lines(msg, pos);
    str_append(out, sv_tail(msg, pos));
}

// ------------------------------------------------------------ trees

bool git_tree_entry_is_tree(const GitTreeEntry *e) { return (e->mode & 0170000) == 0040000; }

void git_tree_entries_clear(GitTreeEntries *e) {
    for (size_t i = 0; i < e->len; i++) str_free(&e->items[i].name);
    e->len = 0;
}

void git_tree_entries_free(GitTreeEntries *e) {
    git_tree_entries_clear(e);
    array_free(e);
}

void git_tree_entries_push(GitTreeEntries *e, uint32_t mode, StrView name, const GitOid *oid) {
    GitTreeEntry t;
    t.mode = mode;
    t.name = str_from(name);
    t.oid = *oid;
    array_push(e, t);
}

bool git_parse_tree(StrView data, GitTreeEntries *out) {
    git_tree_entries_clear(out);
    size_t pos = 0;
    while (pos < data.len) {
        const size_t sp = sv_find_char(data, ' ', pos);
        if (sp == SV_NPOS) return false;
        uint32_t mode = 0;
        for (size_t i = pos; i < sp; i++) {
            if (data.ptr[i] < '0' || data.ptr[i] > '7') return false;
            mode = mode * 8 + (uint32_t)(data.ptr[i] - '0');
        }
        const size_t nul = sv_find_char(data, '\0', sp + 1);
        if (nul == SV_NPOS || nul + 21 > data.len) return false;
        GitOid oid;
        memcpy(oid.b, data.ptr + nul + 1, 20);
        git_tree_entries_push(out, mode, sv_make(data.ptr + sp + 1, nul - sp - 1), &oid);
        pos = nul + 21;
    }
    return true;
}

// Bytewise compare of a's name (+'/' if a tree) against b's.
static int tree_cmp(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const GitTreeEntry *a = (const GitTreeEntry *)pa, *b = (const GitTreeEntry *)pb;
    const size_t la = a->name.len + (git_tree_entry_is_tree(a) ? 1 : 0);
    const size_t lb = b->name.len + (git_tree_entry_is_tree(b) ? 1 : 0);
    const size_t n = la < lb ? la : lb;
    for (size_t i = 0; i < n; i++) {
        const unsigned char ca = i < a->name.len ? (unsigned char)a->name.ptr[i] : '/';
        const unsigned char cb = i < b->name.len ? (unsigned char)b->name.ptr[i] : '/';
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    return la < lb ? -1 : la > lb;
}

void git_serialize_tree(Str *out, GitTreeEntries *entries) {
    sort_stable(entries->items, entries->len, sizeof *entries->items, tree_cmp, NULL);
    for (size_t i = 0; i < entries->len; i++) {
        const GitTreeEntry *e = &entries->items[i];
        str_appendf(out, "%o ", e->mode);
        str_append(out, str_view(&e->name));
        str_push(out, '\0');
        str_append_n(out, (const char *)e->oid.b, 20);
    }
}

static int name_cmp(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view(&((const GitTreeEntry *)pa)->name), str_view(&((const GitTreeEntry *)pb)->name));
}

void git_tree_map_sort(GitTreeEntries *m) { sort_stable(m->items, m->len, sizeof *m->items, name_cmp, NULL); }

const GitTreeEntry *git_tree_map_find(const GitTreeEntries *m, StrView path) {
    size_t lo = 0, hi = m->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int c = sv_cmp(str_view(&m->items[mid].name), path);
        if (c == 0) return &m->items[mid];
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return NULL;
}

void git_tag_free(GitTag *t) {
    str_free(&t->name);
    git_signature_free(&t->tagger);
    str_free(&t->message);
    memset(t, 0, sizeof *t);
}

bool git_parse_tag(StrView data, GitTag *out) {
    git_tag_free(out);
    size_t pos = 0;
    while (pos < data.len) {
        size_t nl = sv_find_char(data, '\n', pos);
        if (nl == SV_NPOS) nl = data.len;
        const StrView line = sv_make(data.ptr + pos, nl - pos);
        pos = nl + 1;
        if (line.len == 0) {
            str_set(&out->message, sv_tail(data, pos < data.len ? pos : data.len));
            break;
        }
        const size_t sp = sv_find_char(line, ' ', 0);
        const StrView key = sp == SV_NPOS ? line : sv_make(line.ptr, sp);
        const StrView val = sp == SV_NPOS ? SV_LIT("") : sv_tail(line, sp + 1);
        if (sv_eq_cstr(key, "object")) git_oid_from_hex(val, &out->object);
        else if (sv_eq_cstr(key, "type")) out->type = git_type_from_name(val);
        else if (sv_eq_cstr(key, "tag")) str_set(&out->name, val);
        else if (sv_eq_cstr(key, "tagger")) out->has_tagger = git_parse_signature(val, &out->tagger);
    }
    return !git_oid_is_null(&out->object);
}

// ------------------------------------------------------------ dates

typedef struct Tm {
    int year, mon, mday, hour, min, sec, wday;
} Tm;

static Tm broken(int64_t t, int tz) {
    const int64_t s = t + (int64_t)tz * 60;
    int64_t days = s / 86400;
    int64_t rem = s % 86400;
    if (rem < 0) {
        rem += 86400;
        days--;
    }
    Tm tm;
    tm.hour = (int)(rem / 3600);
    tm.min = (int)((rem % 3600) / 60);
    tm.sec = (int)(rem % 60);
    tm.wday = (int)(((days % 7) + 11) % 7);  // 1970-01-01 was a Thursday (4)
    // Civil-from-days (Howard Hinnant).
    const int64_t z = days + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t y = yoe + era * 400;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    const int64_t d = doy - (153 * mp + 2) / 5 + 1;
    const int64_t m = mp < 10 ? mp + 3 : mp - 9;
    tm.year = (int)(y + (m <= 2 ? 1 : 0));
    tm.mon = (int)m;
    tm.mday = (int)d;
    return tm;
}

static int64_t days_from_civil(int64_t y, int m, int d) {
    y -= m <= 2 ? 1 : 0;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static const char *const kWeekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char *const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

void git_format_date_short(Str *out, int64_t t, int tz) {
    const Tm tm = broken(t, tz);
    str_appendf(out, "%04d-%02d-%02d", tm.year, tm.mon, tm.mday);
}

void git_format_date_normal(Str *out, int64_t t, int tz) {
    const Tm tm = broken(t, tz);
    str_appendf(out, "%s %s %d %02d:%02d:%02d %d ", kWeekdays[tm.wday], kMonths[tm.mon - 1], tm.mday, tm.hour, tm.min,
                tm.sec, tm.year);
    git_format_tz(out, tz);
}

void git_format_date_iso(Str *out, int64_t t, int tz) {
    const Tm tm = broken(t, tz);
    str_appendf(out, "%04d-%02d-%02d %02d:%02d:%02d ", tm.year, tm.mon, tm.mday, tm.hour, tm.min, tm.sec);
    git_format_tz(out, tz);
}

static void plural(Str *out, int64_t n, const char *unit) {
    str_appendf(out, "%lld %s%s", (long long)n, unit, n == 1 ? "" : "s");
}

// git's show_date_relative, word for word.
void git_format_date_relative(Str *out, int64_t t, int64_t now) {
    if (now < t) {
        str_append(out, SV_LIT("in the future"));
        return;
    }
    int64_t diff = now - t;
    if (diff < 90) {
        plural(out, diff, "second");
    } else if ((diff = (diff + 30) / 60) < 90) {
        plural(out, diff, "minute");
    } else if ((diff = (diff + 30) / 60) < 36) {
        plural(out, diff, "hour");
    } else if ((diff = (diff + 12) / 24) < 14) {
        plural(out, diff, "day");
    } else if (diff < 70) {
        plural(out, (diff + 3) / 7, "week");
    } else if (diff < 365) {
        plural(out, (diff + 15) / 30, "month");
    } else if (diff < 1825) {
        const int64_t totalmonths = (diff * 12 * 2 + 365) / (365 * 2);
        const int64_t years = totalmonths / 12;
        const int64_t months = totalmonths % 12;
        plural(out, years, "year");
        if (months) {
            str_append(out, SV_LIT(", "));
            plural(out, months, "month");
        }
    } else {
        plural(out, (diff + 183) / 365, "year");
    }
    str_append(out, SV_LIT(" ago"));
}

static bool parse_tz(StrView z, int *tz) {
    while (z.len && z.ptr[0] == ' ') z = sv_tail(z, 1);
    if (z.len == 0 || sv_eq_cstr(z, "Z") || sv_eq_cstr(z, "UTC") || sv_eq_cstr(z, "GMT")) {
        *tz = 0;
        return true;
    }
    if (z.ptr[0] != '+' && z.ptr[0] != '-') return false;
    char digits[64];
    size_t nd = 0;
    for (size_t i = 1; i < z.len; i++)
        if (isdigit((unsigned char)z.ptr[i])) {
            if (nd < sizeof digits - 1) digits[nd] = z.ptr[i];
            nd++;
        }
    if (nd != 4 && nd != 2) return false;
    const int hh = (digits[0] - '0') * 10 + (digits[1] - '0');
    const int mm = nd == 4 ? (digits[2] - '0') * 10 + (digits[3] - '0') : 0;
    *tz = (hh * 60 + mm) * (z.ptr[0] == '-' ? -1 : 1);
    return true;
}

bool git_parse_date(StrView s, int64_t *t, int *tz) {
    while (s.len && s.ptr[0] == ' ') s = sv_tail(s, 1);
    while (s.len && s.ptr[s.len - 1] == ' ') s.len--;
    if (s.len == 0) return false;
    {
        const size_t first_sp = sv_find_char(s, ' ', 0);
        const size_t lead = first_sp == SV_NPOS ? s.len : first_sp;
        bool all_digits = true;
        for (size_t i = 0; i < lead; i++) all_digits = all_digits && isdigit((unsigned char)s.ptr[i]);
        if (s.ptr[0] == '@' || all_digits) {
            const StrView num = s.ptr[0] == '@' ? sv_tail(s, 1) : s;
            const size_t sp = sv_find_char(num, ' ', 0);
            const StrView n = sp == SV_NPOS ? num : sv_make(num.ptr, sp);
            if (n.len >= 6) {
                Str ns = str_from(n);
                *t = strtoll(str_cstr(&ns), NULL, 10);
                str_free(&ns);
                return parse_tz(sp == SV_NPOS ? SV_LIT("") : sv_tail(num, sp + 1), tz);
            }
            // A short all-digit string is not a unix timestamp; fall through.
        }
    }
    // YYYY-MM-DD[T ]HH:MM:SS [tz]
    int y, mo, d, h = 0, mi = 0, se = 0;
    Str str = str_from(s);
    char sep = 0;
    int consumed = 0;
    bool ok = false;
    if (sscanf(str_cstr(&str), "%d-%d-%d%c%d:%d:%d%n", &y, &mo, &d, &sep, &h, &mi, &se, &consumed) >= 3 && consumed > 0) {
        const int64_t local = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + se;
        ok = parse_tz(sv_tail(str_view(&str), (size_t)consumed), tz);
        if (ok) *t = local - (int64_t)*tz * 60;
        str_free(&str);
        return ok;
    }
    // RFC 2822: "Thu, 07 Apr 2005 22:13:13 +0200"
    char wd[8] = {0}, mon[8] = {0}, tzs[16] = {0};
    if (sscanf(str_cstr(&str), "%3s, %d %3s %d %d:%d:%d %15s", wd, &d, mon, &y, &h, &mi, &se, tzs) == 8) {
        int m = 0;
        for (int i = 0; i < 12; i++)
            if (strcmp(kMonths[i], mon) == 0) m = i + 1;
        if (m && parse_tz(sv_from_cstr(tzs), tz)) {
            *t = days_from_civil(y, m, d) * 86400 + h * 3600 + mi * 60 + se - (int64_t)*tz * 60;
            ok = true;
        }
    }
    str_free(&str);
    return ok;
}
