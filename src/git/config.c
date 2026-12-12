// git config files: parsing (with include.path / includeIf), lookup, and
// the two small in-place edits mep needs (set a key, drop a section).

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "git/git.h"
#include "git/util.h"

static void lower_in_place(Str *s) {
    for (size_t i = 0; i < s->len; i++) s->ptr[i] = (char)tolower((unsigned char)s->ptr[i]);
}

static Str lower_of(StrView v) {
    Str s = str_from(v);
    lower_in_place(&s);
    return s;
}

static Str expand_tilde(StrView p) {
    if (p.len >= 1 && p.ptr[0] == '~' && (p.len == 1 || p.ptr[1] == '/')) {
        const char *home = getenv("HOME");
        if (home) {
            Str s = str_from_cstr(home);
            str_append(&s, sv_tail(p, 1));
            return s;
        }
    }
    return str_from(p);
}

// One config file's text, parsed incrementally.
typedef struct Parser {
    StrView s;
    size_t i;
    Str section;  // "section" or "section.subsection" (canonical)
} Parser;

static int peek(const Parser *p) { return p->i < p->s.len ? (unsigned char)p->s.ptr[p->i] : -1; }
static int get(Parser *p) { return p->i < p->s.len ? (unsigned char)p->s.ptr[p->i++] : -1; }
static bool is_alnum_c(int c) { return c >= 0 && isalnum(c); }

static bool parse_section(Parser *p) {
    // after '['
    Str name = STR_INIT, sub = STR_INIT;
    bool ok = false;
    while (peek(p) != -1 && (is_alnum_c(peek(p)) || peek(p) == '-' || peek(p) == '.')) str_push(&name, (char)get(p));
    if (peek(p) == ']') {
        get(p);
        // [section.sub] (deprecated): whole thing lowercased
        str_set(&p->section, str_view(&name));
        lower_in_place(&p->section);
        ok = true;
        goto done;
    }
    if (peek(p) != ' ' && peek(p) != '\t') goto done;
    while (peek(p) == ' ' || peek(p) == '\t') get(p);
    if (get(p) != '"') goto done;
    for (;;) {
        int c = get(p);
        if (c == -1 || c == '\n') goto done;
        if (c == '"') break;
        if (c == '\\') {
            c = get(p);
            if (c == -1 || c == '\n') goto done;
        }
        str_push(&sub, (char)c);
    }
    if (get(p) != ']') goto done;
    str_set(&p->section, str_view(&name));
    lower_in_place(&p->section);
    str_push(&p->section, '.');
    str_append(&p->section, str_view(&sub));
    ok = true;
done:
    str_free(&name);
    str_free(&sub);
    return ok;
}

static bool parse_value(Parser *p, Str *out) {
    bool quote = false;
    size_t keep = 0;  // length of out that must survive trailing-space trimming
    str_clear(out);
    for (;;) {
        int c = get(p);
        if (c == -1 || c == '\n') {
            if (quote) return false;
            while (out->len > keep &&
                   (out->ptr[out->len - 1] == ' ' || out->ptr[out->len - 1] == '\t' || out->ptr[out->len - 1] == '\r'))
                str_truncate(out, out->len - 1);
            return true;
        }
        if (!quote && (c == ';' || c == '#')) {
            while (peek(p) != -1 && peek(p) != '\n') get(p);
            continue;
        }
        if (c == '\\') {
            c = get(p);
            switch (c) {
                case '\n': continue;
                case 't': str_push(out, '\t'); break;
                case 'b':
                    if (out->len) str_truncate(out, out->len - 1);
                    break;
                case 'n': str_push(out, '\n'); break;
                case '\\': str_push(out, '\\'); break;
                case '"': str_push(out, '"'); break;
                case '\r':
                    if (peek(p) == '\n') {
                        get(p);
                        continue;
                    }
                    return false;
                default: return false;
            }
            keep = out->len;
            continue;
        }
        if (c == '"') {
            quote = !quote;
            keep = out->len;
            continue;
        }
        if (!quote && (c == ' ' || c == '\t') && out->len == keep && out->len == 0) continue;  // leading ws
        str_push(out, (char)c);
        if (quote) keep = out->len;
    }
}

Str git_config_canonical_key(StrView key) {
    const size_t first = sv_find_char(key, '.', 0);
    const size_t last = sv_rfind_char(key, '.');
    if (first == SV_NPOS) return lower_of(key);
    Str out = lower_of(sv_make(key.ptr, first));
    if (last != first) str_append(&out, sv_make(key.ptr + first, last - first));
    Str tail = lower_of(sv_tail(key, last));
    str_append(&out, str_view(&tail));
    str_free(&tail);
    return out;
}

void git_config_init(GitConfig *c) { memset(c, 0, sizeof *c); }

static void entries_clear(GitConfig *c) {
    for (size_t i = 0; i < c->len; i++) {
        str_free(&c->items[i].key);
        str_free(&c->items[i].value);
    }
    c->len = 0;
}

void git_config_free(GitConfig *c) {
    entries_clear(c);
    array_free(c);
    str_free(&c->git_dir);
}

static void push_entry(GitConfig *c, StrView key, StrView value, bool has_value) {
    GitConfigEntry e;
    e.key = str_from(key);
    e.value = str_from(value);
    e.has_value = has_value;
    array_push(c, e);
}

// The path an include names: ~ expanded, relative to the including file's dir.
static Str include_path(StrView value, StrView dir) {
    Str inc = expand_tilde(value);
    if (inc.len && inc.ptr[0] != '/') {
        Str j = str_from(dir);
        str_push(&j, '/');
        str_append(&j, str_view(&inc));
        str_free(&inc);
        inc = j;
    }
    return inc;
}

static bool gitdir_match(const GitConfig *c, StrView pattern, StrView dir, bool icase) {
    Str pat = expand_tilde(pattern);
    if (sv_starts_with(str_view(&pat), SV_LIT("./"))) {
        Str j = str_from(dir);
        str_append(&j, sv_tail(str_view(&pat), 1));
        str_free(&pat);
        pat = j;
    } else if (pat.len && pat.ptr[0] != '/') {
        Str j = str_from_cstr("**/");
        str_append(&j, str_view(&pat));
        str_free(&pat);
        pat = j;
    }
    if (pat.len && pat.ptr[pat.len - 1] == '/') str_append(&pat, SV_LIT("**"));
    Str gd = str_from(str_view(&c->git_dir));
    if (icase) {
        lower_in_place(&pat);
        lower_in_place(&gd);
    }
    bool m = git_wild_match(str_view(&pat), str_view(&gd), true, false);
    if (!m) {
        str_push(&gd, '/');
        m = git_wild_match(str_view(&pat), str_view(&gd), true, false);
    }
    str_free(&pat);
    str_free(&gd);
    return m;
}

bool git_config_load_file(GitConfig *c, const char *path, int depth) {
    if (depth > 10) return false;
    Str text = STR_INIT;
    if (!git_read_file(path, &text)) {
        str_free(&text);
        return false;
    }
    Parser p = {str_view(&text), 0, STR_INIT};
    Str dir = git_dir_name(sv_from_cstr(path));
    Str name = STR_INIT, key = STR_INIT, value = STR_INIT;
    bool ok = true;
    while (p.i < text.len) {
        const int ch = get(&p);
        if (ch == '\n' || ch == ' ' || ch == '\t' || ch == '\r') continue;
        if (ch == 0xEF && p.i == 1 && text.len >= 3 && (unsigned char)text.ptr[1] == 0xBB) {
            p.i = 3;  // UTF-8 BOM
            continue;
        }
        if (ch == '#' || ch == ';') {
            while (peek(&p) != -1 && peek(&p) != '\n') get(&p);
            continue;
        }
        if (ch == '[') {
            if (!parse_section(&p)) {
                ok = false;
                break;
            }
            continue;
        }
        if (!isalpha(ch)) {
            ok = false;
            break;
        }
        str_clear(&name);
        str_push(&name, (char)tolower(ch));
        while (peek(&p) != -1 && (is_alnum_c(peek(&p)) || peek(&p) == '-')) str_push(&name, (char)tolower(get(&p)));
        while (peek(&p) == ' ' || peek(&p) == '\t') get(&p);
        str_set(&key, str_view(&p.section));
        str_push(&key, '.');
        str_append(&key, str_view(&name));
        bool has_value = true;
        if (peek(&p) == '=') {
            get(&p);
            if (!parse_value(&p, &value)) {
                ok = false;
                break;
            }
        } else {
            // bare boolean (or a comment / end of line after the name)
            bool bad = false;
            while (peek(&p) != -1 && peek(&p) != '\n') {
                const int d = get(&p);
                if (d == '#' || d == ';') {
                    while (peek(&p) != -1 && peek(&p) != '\n') get(&p);
                    break;
                }
                if (d != ' ' && d != '\t' && d != '\r') {
                    bad = true;
                    break;
                }
            }
            if (bad) {
                ok = false;
                break;
            }
            has_value = false;
            str_set(&value, SV_LIT("true"));
        }
        if (sv_eq_cstr(str_view(&key), "include.path")) {
            Str inc = include_path(str_view(&value), str_view(&dir));
            push_entry(c, str_view(&key), str_view(&value), has_value);
            git_config_load_file(c, str_cstr(&inc), depth + 1);
            str_free(&inc);
            continue;
        }
        if (sv_starts_with(str_view(&key), SV_LIT("includeif.")) && key.len > 15 &&
            sv_ends_with(str_view(&key), SV_LIT(".path"))) {
            const StrView cond = sv_make(key.ptr + 10, key.len - 15);
            bool match = false;
            if (sv_starts_with(cond, SV_LIT("gitdir:"))) {
                match = gitdir_match(c, sv_tail(cond, 7), str_view(&dir), false);
            } else if (sv_starts_with(cond, SV_LIT("gitdir/i:"))) {
                match = gitdir_match(c, sv_tail(cond, 9), str_view(&dir), true);
            } else if (sv_starts_with(cond, SV_LIT("onbranch:")) && c->git_dir.len) {
                Str head = STR_INIT, hp = str_from(str_view(&c->git_dir));
                str_append(&hp, SV_LIT("/HEAD"));
                if (git_read_file(str_cstr(&hp), &head) && sv_starts_with(str_view(&head), SV_LIT("ref: refs/heads/"))) {
                    const StrView br = git_trim(sv_tail(str_view(&head), 16));
                    Str pat = str_from(sv_tail(cond, 9));
                    if (pat.len && pat.ptr[pat.len - 1] == '/') str_append(&pat, SV_LIT("**"));
                    match = git_wild_match(str_view(&pat), br, true, false);
                    str_free(&pat);
                }
                str_free(&head);
                str_free(&hp);
            }
            if (match) {
                Str inc = include_path(str_view(&value), str_view(&dir));
                git_config_load_file(c, str_cstr(&inc), depth + 1);
                str_free(&inc);
            }
            continue;
        }
        push_entry(c, str_view(&key), str_view(&value), has_value);
    }
    str_free(&name);
    str_free(&key);
    str_free(&value);
    str_free(&dir);
    str_free(&p.section);
    str_free(&text);
    return ok;
}

static void load_joined(GitConfig *c, const char *a, const char *b) {
    Str s = str_from_cstr(a);
    str_append_cstr(&s, b);
    git_config_load_file(c, str_cstr(&s), 0);
    str_free(&s);
}

void git_config_load_standard(GitConfig *c, StrView common_dir, StrView git_dir) {
    entries_clear(c);
    str_set(&c->git_dir, git_dir);
    if (!getenv("GIT_CONFIG_NOSYSTEM")) {
        const char *sys = getenv("GIT_CONFIG_SYSTEM");
        if (sys) {
            git_config_load_file(c, sys, 0);
        } else {
            git_config_load_file(c, "/etc/gitconfig", 0);
#if defined(__APPLE__)
            // Apple's git (Xcode / Command Line Tools) keeps its system
            // config inside the toolchain.
            if (!git_config_load_file(c, "/Library/Developer/CommandLineTools/usr/share/git-core/gitconfig", 0))
                git_config_load_file(c, "/Applications/Xcode.app/Contents/Developer/usr/share/git-core/gitconfig", 0);
#endif
        }
    }
    const char *g = getenv("GIT_CONFIG_GLOBAL");
    if (g) {
        git_config_load_file(c, g, 0);
    } else {
        const char *xdg = getenv("XDG_CONFIG_HOME");
        const char *home = getenv("HOME");
        if (xdg && *xdg) load_joined(c, xdg, "/git/config");
        else if (home) load_joined(c, home, "/.config/git/config");
        if (home) load_joined(c, home, "/.gitconfig");
    }
    if (common_dir.len) {
        Str cd = str_from(common_dir);
        load_joined(c, str_cstr(&cd), "/config");
        str_free(&cd);
        if (git_config_get_bool(c, SV_LIT("extensions.worktreeconfig"), false)) {
            Str gd = str_from(git_dir);
            load_joined(c, str_cstr(&gd), "/config.worktree");
            str_free(&gd);
        }
    }
    const char *cnt = getenv("GIT_CONFIG_COUNT");
    if (cnt) {
        const long n = strtol(cnt, NULL, 10);
        for (long k = 0; k < n; k++) {
            char kname[64], vname[64];
            snprintf(kname, sizeof kname, "GIT_CONFIG_KEY_%ld", k);
            snprintf(vname, sizeof vname, "GIT_CONFIG_VALUE_%ld", k);
            const char *key = getenv(kname), *val = getenv(vname);
            if (key && val) {
                Str ck = git_config_canonical_key(sv_from_cstr(key));
                push_entry(c, str_view(&ck), sv_from_cstr(val), true);
                str_free(&ck);
            }
        }
    }
}

const Str *git_config_get(const GitConfig *c, StrView key) {
    Str k = git_config_canonical_key(key);
    const Str *found = NULL;
    for (size_t i = c->len; i-- > 0;)
        if (sv_eq(str_view(&c->items[i].key), str_view(&k))) {
            found = &c->items[i].value;
            break;
        }
    str_free(&k);
    return found;
}

void git_config_get_all(const GitConfig *c, StrView key, StrList *out) {
    Str k = git_config_canonical_key(key);
    for (size_t i = 0; i < c->len; i++)
        if (sv_eq(str_view(&c->items[i].key), str_view(&k))) strlist_push(out, str_view(&c->items[i].value));
    str_free(&k);
}

bool git_config_get_bool(const GitConfig *c, StrView key, bool def) {
    const Str *v = git_config_get(c, key);
    if (!v) return def;
    Str l = lower_of(str_view(v));
    const StrView lv = str_view(&l);
    bool r = def;
    if (sv_eq_cstr(lv, "true") || sv_eq_cstr(lv, "yes") || sv_eq_cstr(lv, "on") || sv_eq_cstr(lv, "1")) {
        r = true;
    } else if (sv_eq_cstr(lv, "false") || sv_eq_cstr(lv, "no") || sv_eq_cstr(lv, "off") || sv_eq_cstr(lv, "0") || l.len == 0) {
        r = false;
    } else {
        char *end = NULL;
        const long n = strtol(str_cstr(&l), &end, 10);
        if (end && *end == 0) r = n != 0;
    }
    str_free(&l);
    return r;
}

int64_t git_config_get_int(const GitConfig *c, StrView key, int64_t def) {
    const Str *v = git_config_get(c, key);
    if (!v || v->len == 0) return def;
    char *end = NULL;
    long long n = strtoll(str_cstr(v), &end, 10);
    if (end && (*end == 'k' || *end == 'K')) n *= 1024;
    else if (end && (*end == 'm' || *end == 'M')) n *= 1024 * 1024;
    else if (end && (*end == 'g' || *end == 'G')) n *= 1024LL * 1024 * 1024;
    return n;
}

// ------------------------------------------------------------ editing

typedef struct KeyParts {
    Str section, sub, name;
} KeyParts;

static KeyParts split_key(StrView key) {
    KeyParts k;
    const size_t first = sv_find_char(key, '.', 0), last = sv_rfind_char(key, '.');
    k.section = lower_of(first == SV_NPOS ? key : sv_make(key.ptr, first));
    k.sub = (Str)STR_INIT;
    if (last != first) str_set(&k.sub, sv_make(key.ptr + first + 1, last - first - 1));
    k.name = lower_of(last == SV_NPOS ? key : sv_tail(key, last + 1));
    return k;
}

static void key_parts_free(KeyParts *k) {
    str_free(&k->section);
    str_free(&k->sub);
    str_free(&k->name);
}

// Section header of `line` as (section, sub); false if not a header.
static bool header_of(StrView line, Str *section, Str *sub) {
    size_t i = 0;
    while (i < line.len && (line.ptr[i] == ' ' || line.ptr[i] == '\t')) i++;
    if (i >= line.len || line.ptr[i] != '[') return false;
    Parser p = {line, i + 1, STR_INIT};
    const bool ok = parse_section(&p);
    if (ok) {
        const size_t dot = sv_find_char(str_view(&p.section), '.', 0);
        str_set(section, dot == SV_NPOS ? str_view(&p.section) : sv_make(p.section.ptr, dot));
        str_set(sub, dot == SV_NPOS ? SV_LIT("") : sv_tail(str_view(&p.section), dot + 1));
    }
    str_free(&p.section);
    return ok;
}

static void quote_value(Str *out, StrView v) {
    bool need = v.len && (v.ptr[0] == ' ' || v.ptr[v.len - 1] == ' ' || v.ptr[0] == '\t' || v.ptr[v.len - 1] == '\t');
    Str body = STR_INIT;
    for (size_t i = 0; i < v.len; i++) {
        const char c = v.ptr[i];
        if (c == '"' || c == '\\') {
            str_push(&body, '\\');
            str_push(&body, c);
        } else if (c == '\n') {
            str_append(&body, SV_LIT("\\n"));
        } else if (c == '\t') {
            str_append(&body, SV_LIT("\\t"));
        } else {
            if (c == '#' || c == ';') need = true;
            str_push(&body, c);
        }
    }
    if (need) str_push(out, '"');
    str_append(out, str_view(&body));
    if (need) str_push(out, '"');
    str_free(&body);
}

static void split_lines_keep(StrView text, StrList *lines) {
    size_t pos = 0;
    while (pos < text.len) {
        const size_t nl = sv_find_char(text, '\n', pos);
        if (nl == SV_NPOS) {
            strlist_push(lines, sv_tail(text, pos));
            break;
        }
        strlist_push(lines, sv_make(text.ptr + pos, nl - pos));
        pos = nl + 1;
    }
}

bool git_config_set(const char *file, StrView key, StrView value, Str *err) {
    KeyParts k = split_key(key);
    Str text = STR_INIT, sec = STR_INIT, sub = STR_INIT, line = STR_INIT, out = STR_INIT;
    StrList lines = STRLIST_INIT;
    git_read_file(file, &text);
    split_lines_keep(str_view(&text), &lines);
    long last_in_section = -1, replace = -1;
    bool in_section = false;
    for (size_t i = 0; i < lines.len; i++) {
        if (header_of(str_view(&lines.items[i]), &sec, &sub)) {
            in_section = sv_eq(str_view(&sec), str_view(&k.section)) && sv_eq(str_view(&sub), str_view(&k.sub));
            if (in_section) last_in_section = (long)i;
            continue;
        }
        if (!in_section) continue;
        last_in_section = (long)i;
        const StrView t = git_trim(str_view(&lines.items[i]));
        size_t n = 0;
        while (n < t.len && (isalnum((unsigned char)t.ptr[n]) || t.ptr[n] == '-')) n++;
        if (n) {
            Str l = lower_of(sv_make(t.ptr, n));
            if (sv_eq(str_view(&l), str_view(&k.name))) replace = (long)i;
            str_free(&l);
        }
    }
    str_push(&line, '\t');
    str_append(&line, str_view(&k.name));
    str_append(&line, SV_LIT(" = "));
    quote_value(&line, value);
    if (replace >= 0) {
        str_set(&lines.items[replace], str_view(&line));
    } else if (last_in_section >= 0) {
        Str ins = str_from(str_view(&line));
        lines.items = (Str *)array_grow_(lines.items, &lines.cap, lines.len + 1, sizeof *lines.items);
        memmove(lines.items + last_in_section + 2, lines.items + last_in_section + 1,
                (lines.len - (size_t)last_in_section - 1) * sizeof *lines.items);
        lines.items[last_in_section + 1] = ins;
        lines.len++;
    } else {
        Str hdr = str_from_cstr("[");
        str_append(&hdr, str_view(&k.section));
        if (k.sub.len) {
            str_append(&hdr, SV_LIT(" \""));
            for (size_t i = 0; i < k.sub.len; i++) {
                if (k.sub.ptr[i] == '"' || k.sub.ptr[i] == '\\') str_push(&hdr, '\\');
                str_push(&hdr, k.sub.ptr[i]);
            }
            str_push(&hdr, '"');
        }
        str_push(&hdr, ']');
        strlist_push(&lines, str_view(&hdr));
        strlist_push(&lines, str_view(&line));
        str_free(&hdr);
    }
    for (size_t i = 0; i < lines.len; i++) {
        str_append(&out, str_view(&lines.items[i]));
        str_push(&out, '\n');
    }
    const bool ok = git_write_file_atomic(file, str_view(&out), err, NULL);
    key_parts_free(&k);
    str_free(&text);
    str_free(&sec);
    str_free(&sub);
    str_free(&line);
    str_free(&out);
    strlist_free(&lines);
    return ok;
}

bool git_config_remove_section(const char *file, StrView section, StrView subsection) {
    Str text = STR_INIT;
    if (!git_read_file(file, &text)) {
        str_free(&text);
        return false;
    }
    StrList lines = STRLIST_INIT;
    split_lines_keep(str_view(&text), &lines);
    Str out = STR_INIT, sec = STR_INIT, sub = STR_INIT, want = lower_of(section);
    bool skipping = false, removed = false;
    for (size_t i = 0; i < lines.len; i++) {
        if (header_of(str_view(&lines.items[i]), &sec, &sub)) {
            skipping = sv_eq(str_view(&sec), str_view(&want)) && sv_eq(str_view(&sub), subsection);
            if (skipping) removed = true;
        }
        if (!skipping) {
            str_append(&out, str_view(&lines.items[i]));
            str_push(&out, '\n');
        }
    }
    const bool ok = removed && git_write_file_atomic(file, str_view(&out), NULL, NULL);
    str_free(&text);
    str_free(&out);
    str_free(&sec);
    str_free(&sub);
    str_free(&want);
    strlist_free(&lines);
    return ok;
}
