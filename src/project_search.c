#include "project_search.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/sort.h"
#include "regex.h"

// --- Globs -------------------------------------------------------------------------------

// Matches one `[...]` class at glob[*gi] (just past the '[') against `c`;
// *gi ends just past the closing ']'. True if `c` is in the class (after any
// `!`/`^` negation).
static bool match_class(StrView glob, size_t *gi, char c) {
    bool negate = false;
    if (*gi < glob.len && (glob.ptr[*gi] == '!' || glob.ptr[*gi] == '^')) {
        negate = true;
        (*gi)++;
    }
    bool hit = false, first = true;
    while (*gi < glob.len && (first || glob.ptr[*gi] != ']')) {
        first = false;
        char lo = glob.ptr[*gi];
        if (lo == '\\' && *gi + 1 < glob.len) lo = glob.ptr[++*gi];
        (*gi)++;
        char hi = lo;
        if (*gi + 1 < glob.len && glob.ptr[*gi] == '-' && glob.ptr[*gi + 1] != ']') {
            hi = glob.ptr[*gi + 1];
            if (hi == '\\' && *gi + 2 < glob.len) hi = glob.ptr[++*gi + 1];
            *gi += 2;
        }
        if (c >= lo && c <= hi) hit = true;
    }
    if (*gi < glob.len) (*gi)++;  // the ']'
    return hit != negate;
}

// rg_glob_match's recursive worker over glob[gi..] and path[si..].
static bool glob_at(StrView glob, size_t gi, StrView path, size_t si) {
    while (gi < glob.len) {
        const char g = glob.ptr[gi];
        if (g == '*') {
            if (gi + 1 < glob.len && glob.ptr[gi + 1] == '*') {
                size_t after = gi + 2;
                while (after < glob.len && glob.ptr[after] == '*') after++;
                if (after < glob.len && glob.ptr[after] == '/') {
                    // `**/`: zero or more whole directories.
                    after++;
                    if (glob_at(glob, after, path, si)) return true;
                    for (size_t k = si; k < path.len; k++)
                        if (path.ptr[k] == '/' && glob_at(glob, after, path, k + 1)) return true;
                    return false;
                }
                // `**` elsewhere (typically a trailing `/**`): anything at all.
                for (size_t k = si; k <= path.len; k++)
                    if (glob_at(glob, after, path, k)) return true;
                return false;
            }
            for (size_t k = si;; k++) {
                if (glob_at(glob, gi + 1, path, k)) return true;
                if (k >= path.len || path.ptr[k] == '/') return false;
            }
        }
        if (si >= path.len) return false;
        if (g == '?') {
            if (path.ptr[si] == '/') return false;
            gi++;
            si++;
            continue;
        }
        if (g == '[') {
            size_t ci = gi + 1;
            if (path.ptr[si] == '/' || !match_class(glob, &ci, path.ptr[si])) return false;
            gi = ci;
            si++;
            continue;
        }
        char lit = g;
        if (g == '\\' && gi + 1 < glob.len) lit = glob.ptr[++gi];
        if (path.ptr[si] != lit) return false;
        gi++;
        si++;
    }
    return si == path.len;
}

bool rg_glob_match(StrView glob, StrView path) { return glob_at(glob, 0, path, 0); }

// One line of a .gitignore (or --glob), already split into its parts.
typedef struct Rule {
    Str base;  // absolute dir the pattern is relative to ("" for a --glob)
    Str glob;
    bool negate;
    bool dir_only;
    bool anchored;  // contains a '/' (other than a trailing one): match the relative path, not the name
} Rule;

typedef struct Rules {
    Rule *items;
    size_t len, cap;
} Rules;

static void rule_free(Rule *r) {
    str_free(&r->base);
    str_free(&r->glob);
}

static void rules_truncate(Rules *rules, size_t len) {
    while (rules->len > len) rule_free(&rules->items[--rules->len]);
}

// Parses one gitignore line into `*out`; false for a blank line or comment.
static bool parse_rule(StrView line, StrView base, Rule *out) {
    if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
    // Trailing spaces are ignored unless escaped.
    while (line.len && line.ptr[line.len - 1] == ' ' && !(line.len >= 2 && line.ptr[line.len - 2] == '\\')) line.len--;
    if (line.len == 0 || line.ptr[0] == '#') return false;
    Rule r;
    memset(&r, 0, sizeof r);
    if (line.ptr[0] == '!') {
        r.negate = true;
        line = sv_tail(line, 1);
    } else if (line.ptr[0] == '\\' && line.len > 1 && (line.ptr[1] == '!' || line.ptr[1] == '#')) {
        line = sv_tail(line, 1);
    }
    if (line.len && line.ptr[line.len - 1] == '/') {
        r.dir_only = true;
        line.len--;
    }
    if (line.len == 0) return false;
    if (sv_find_char(line, '/', 0) != SV_NPOS) r.anchored = true;
    if (line.ptr[0] == '/') line = sv_tail(line, 1);
    r.base = str_from(base);
    r.glob = str_from(line);
    *out = r;
    return true;
}

// Appends every rule in an ignore file to `rules`, if the file exists.
static void load_ignore_file(StrView dir, const char *name, StrView base, Rules *rules) {
    Str path = path_join(dir, sv_from_cstr(name));
    Str data = STR_INIT;
    if (fs_kind(str_cstr(&path), true) == FS_FILE && fs_read_file(str_cstr(&path), &data)) {
        size_t pos = 0;
        while (pos < data.len) {
            size_t nl = sv_find_char(str_view(&data), '\n', pos);
            if (nl == SV_NPOS) nl = data.len;
            Rule r;
            if (parse_rule(sv_make(data.ptr + pos, nl - pos), base, &r)) array_push(rules, r);
            pos = nl + 1;
        }
    }
    str_free(&data);
    str_free(&path);
}

// Whether a single rule applies to an entry: `abs` its absolute,
// '/'-separated path, `name` its own name.
static bool rule_matches(const Rule *r, StrView abs, StrView name, bool is_dir) {
    if (r->dir_only && !is_dir) return false;
    if (!r->anchored) return rg_glob_match(str_view(&r->glob), name);
    if (abs.len <= r->base.len || memcmp(abs.ptr, r->base.ptr, r->base.len) != 0) return false;
    size_t start = r->base.len;
    if (abs.ptr[start] == '/') start++;
    return rg_glob_match(str_view(&r->glob), sv_tail(abs, start));
}

// Gitignore precedence: the last matching rule decides.
static bool is_ignored(const Rules *rules, StrView abs, StrView name, bool is_dir) {
    for (size_t i = rules->len; i-- > 0;)
        if (rule_matches(&rules->items[i], abs, name, is_dir)) return !rules->items[i].negate;
    return false;
}

// --- The prefilter ---------------------------------------------------------------------------

// Whether a pattern can be searched as a plain substring: no regex metacharacter.
static bool is_literal(StrView p) { return sv_find_any(p, "\\.^$|?*+()[]{}", 0) == SV_NPOS; }

// The index of the closing ')' or ']' of the group or class opening at p[i]
// (p.len if unclosed).
static size_t skip_group_or_class(StrView p, size_t i) {
    int depth = 0;
    bool in_class = false;
    for (; i < p.len; i++) {
        const char c = p.ptr[i];
        if (c == '\\') {
            i++;
            continue;
        }
        if (in_class) {
            if (c == ']') {
                in_class = false;
                if (depth == 0) return i;
            }
            continue;
        }
        if (c == '[') {
            in_class = true;
            // A ']' first in the class (after any '^') is a literal member.
            if (i + 1 < p.len && p.ptr[i + 1] == '^') i++;
            if (i + 1 < p.len && p.ptr[i + 1] == ']') i++;
        } else if (c == '(') {
            depth++;
        } else if (c == ')' && --depth == 0) {
            return i;
        }
    }
    return p.len;
}

static void end_run(Str *best, Str *run, bool *last_literal) {
    if (run->len > best->len) str_set(best, str_view(run));
    str_clear(run);
    *last_literal = false;
}

// The longest literal run a match of one alternative must contain into
// `*best`; empty when nothing literal is required.
static void required_run(StrView branch, Str *best) {
    Str run = STR_INIT;
    str_clear(best);
    bool last_literal = false;  // the previous atom is run's final character
    for (size_t i = 0; i < branch.len; i++) {
        const char c = branch.ptr[i];
        if (c == '*' || c == '?' || c == '{') {
            // The atom just appended was optional (or of uncertain count):
            // take it back off. `{n}` with n >= 1 would be safe to keep,
            // but dropping it only shortens the prefilter, never breaks it.
            if (last_literal) str_truncate(&run, run.len - 1);
            end_run(best, &run, &last_literal);
            if (c == '{')
                while (i < branch.len && branch.ptr[i] != '}') i++;
            if (i + 1 < branch.len && branch.ptr[i + 1] == '?') i++;  // lazy
            continue;
        }
        if (c == '+') {
            end_run(best, &run, &last_literal);  // the atom is still required once; the run cannot continue past it
            if (i + 1 < branch.len && branch.ptr[i + 1] == '?') i++;
            continue;
        }
        if (c == '(' || c == '[') {
            // A group or class: skip it whole (its contents may be optional
            // or alternatives), and the run cannot span it.
            end_run(best, &run, &last_literal);
            i = skip_group_or_class(branch, i);
            continue;
        }
        if (c == '.' || c == '^' || c == '$') {
            end_run(best, &run, &last_literal);
            continue;
        }
        if (c == '\\') {
            if (i + 1 >= branch.len) break;
            const char e = branch.ptr[++i];
            if (isalnum((unsigned char)e)) {
                end_run(best, &run, &last_literal);  // \d \w \b ... (or an escape this analysis does not know)
                continue;
            }
            str_push(&run, e);
            last_literal = true;
            continue;
        }
        str_push(&run, c);
        last_literal = true;
    }
    end_run(best, &run, &last_literal);
    str_free(&run);
}

// Literals at least one of which every match of `pattern` contains: one per
// top-level alternative. A cheap substring prefilter in front of the
// backtracking regex, which is far too slow to run on every line. Appends
// nothing when some alternative requires none.
void rg_prefilter_literals(StrView pattern, StrList *out) {
    const size_t start_len = out->len;
    int depth = 0;
    bool in_class = false;
    size_t start = 0;
    Str lit = STR_INIT;
    for (size_t i = 0; i <= pattern.len; i++) {
        if (i < pattern.len) {
            const char c = pattern.ptr[i];
            if (c == '\\') {
                i++;
                continue;
            }
            if (in_class) {
                if (c == ']') in_class = false;
                continue;
            }
            if (c == '[') {
                in_class = true;
                if (i + 1 < pattern.len && pattern.ptr[i + 1] == '^') i++;
                if (i + 1 < pattern.len && pattern.ptr[i + 1] == ']') i++;
                continue;
            }
            if (c == '(') depth++;
            if (c == ')') depth--;
            if (c != '|' || depth != 0) continue;
        }
        required_run(sv_make(pattern.ptr + start, (i < pattern.len ? i : pattern.len) - start), &lit);
        if (lit.len == 0) {
            while (out->len > start_len) str_free(&out->items[--out->len]);
            break;
        }
        strlist_push(out, str_view(&lit));
        start = i + 1;
    }
    str_free(&lit);
}

static bool contains_any(StrView hay, const StrList *needles) {
    for (size_t i = 0; i < needles->len; i++)
        if (sv_find(hay, str_view(&needles->items[i]), 0) != SV_NPOS) return true;
    return false;
}

static void lower_in_place(Str *s) {
    for (size_t i = 0; i < s->len; i++) s->ptr[i] = (char)tolower((unsigned char)s->ptr[i]);
}

// Lines longer than this are never handed to the regex engine: it is a
// recursive backtracker (regex.h), so its stack use grows with the
// subject's length, and these searches run on a job's background thread,
// whose stack is fixed up front: 64MB on POSIX (job.c's job_spawn_task),
// several times what 2000 characters were measured to need; Windows has
// only a thread's default 1MB. Only a minified file or a data blob has
// lines this long; the literal path still searches them.
#if defined(_WIN32)
#define MAX_REGEX_LINE 400
#else
#define MAX_REGEX_LINE 2000
#endif
// Backtracking budget per line (regex_search_bounded): ample for any
// sane pattern on a line under kMaxRegexLine, while a catastrophic one
// gives up on that line in milliseconds instead of hanging the search
// (and, with it, the job a later keystroke is trying to kill).
#define MAX_REGEX_STEPS 2000000
#define BINARY_PROBE (64 * 1024)
#define MAX_FILE_SIZE (64ull * 1024 * 1024)

// --- The search --------------------------------------------------------------------------------

typedef struct Searcher {
    const RgOptions *opts;
    RgEmitFn emit;
    RgCancelledFn cancelled;
    void *ctx;
    Rules excludes, whitelist;
    MepRegex regex;
    bool have_regex;
    // Substrings at least one of which every matching line contains (the
    // whole pattern, for a literal search), lowercased under case folding;
    // empty when the regex has none to offer. Checked against the whole
    // file first, then per line, so the regex itself only ever runs on
    // candidate lines.
    StrList prefilter;
    Str folded;  // the file, lowercased, when fold
    bool literal;
    bool fold;
    bool matched;
    bool in_git_repo;
} Searcher;

static bool is_cancelled(const Searcher *s) { return s->cancelled && s->cancelled(s->ctx); }

// Compiles the pattern and the --glob rules; false if the pattern does not compile.
static bool searcher_init(Searcher *s) {
    const RgOptions *o = s->opts;
    for (size_t i = 0; i < o->globs.len; i++) {
        StrView g = str_view(&o->globs.items[i]);
        Rule r;
        memset(&r, 0, sizeof r);
        if (g.len && g.ptr[0] == '!') {
            r.negate = true;
            g = sv_tail(g, 1);
        }
        if (g.len && g.ptr[g.len - 1] == '/') {
            r.dir_only = true;
            g.len--;
        }
        if (g.len == 0) continue;
        r.anchored = sv_find_char(g, '/', 0) != SV_NPOS;
        if (g.ptr[0] == '/') g = sv_tail(g, 1);
        r.glob = str_from(g);
        array_push(r.negate ? &s->excludes : &s->whitelist, r);
    }
    if (o->files_only) return true;
    s->fold = o->ignore_case;
    if (o->smart_case && !o->ignore_case) {
        bool upper = false;
        for (size_t i = 0; i < o->pattern.len; i++) upper = upper || isupper((unsigned char)o->pattern.ptr[i]);
        s->fold = !upper;
    }
    s->literal = o->fixed_strings || is_literal(str_view(&o->pattern));
    if (s->literal) {
        strlist_push(&s->prefilter, str_view(&o->pattern));
        if (s->fold) lower_in_place(&s->prefilter.items[0]);
        return true;
    }
    regex_init(&s->regex, str_view(&o->pattern), s->fold);
    s->have_regex = true;
    if (!s->regex.ok) return false;
    rg_prefilter_literals(str_view(&o->pattern), &s->prefilter);
    if (s->fold)
        for (size_t i = 0; i < s->prefilter.len; i++) lower_in_place(&s->prefilter.items[i]);
    return true;
}

static void searcher_free(Searcher *s) {
    for (size_t i = 0; i < s->excludes.len; i++) rule_free(&s->excludes.items[i]);
    for (size_t i = 0; i < s->whitelist.len; i++) rule_free(&s->whitelist.items[i]);
    array_free(&s->excludes);
    array_free(&s->whitelist);
    if (s->have_regex) regex_free(&s->regex);
    strlist_free(&s->prefilter);
    str_free(&s->folded);
}

// The parent of an absolute '/'-separated path ("/" stays "/").
static StrView parent_of(StrView p) {
    size_t i = p.len;
    while (i > 1 && p.ptr[i - 1] == '/') i--;
    while (i > 0 && p.ptr[i - 1] != '/') i--;
    while (i > 1 && p.ptr[i - 1] == '/') i--;
    if (i == 0) return p.len && p.ptr[0] == '/' ? SV_LIT("/") : SV_LIT("");
    return sv_make(p.ptr, i);
}

static bool has_git(StrView dir) {
    Str g = path_join(dir, SV_LIT(".git"));
    const bool yes = fs_exists(str_cstr(&g));
    str_free(&g);
    return yes;
}

// Loads the ignore rules that apply to `root` from above it: the global
// excludes file, .git/info/exclude, and every .gitignore from the
// repository root down to (not including) `root` itself.
static void load_parent_rules(Searcher *s, StrView root, Rules *rules) {
    StrView git_root = SV_LIT("");
    bool found = false;
    for (StrView p = root;; p = parent_of(p)) {
        if (has_git(p)) {
            git_root = p;
            found = true;
            break;
        }
        if (sv_eq(p, parent_of(p)) || p.len == 0) break;
    }
    if (!found) return;
    s->in_git_repo = true;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg) {
        Str dir = path_join(sv_from_cstr(xdg), SV_LIT("git"));
        load_ignore_file(str_view(&dir), "ignore", git_root, rules);
        str_free(&dir);
    } else if (home && *home) {
        Str dir = path_join(sv_from_cstr(home), SV_LIT(".config/git"));
        load_ignore_file(str_view(&dir), "ignore", git_root, rules);
        str_free(&dir);
    }
    {
        Str dir = path_join(git_root, SV_LIT(".git/info"));
        load_ignore_file(str_view(&dir), "exclude", git_root, rules);
        str_free(&dir);
    }
    // .gitignore files strictly above `root` (root's own is loaded by walk).
    StrView chain[256];
    size_t nchain = 0;
    for (StrView p = parent_of(root); nchain < 256; p = parent_of(p)) {
        if (p.len < git_root.len) break;
        chain[nchain++] = p;
        if (sv_eq(p, git_root) || sv_eq(p, parent_of(p))) break;
    }
    while (nchain-- > 0) {
        load_ignore_file(chain[nchain], ".gitignore", chain[nchain], rules);
        load_ignore_file(chain[nchain], ".ignore", chain[nchain], rules);
        load_ignore_file(chain[nchain], ".rgignore", chain[nchain], rules);
    }
}

// Whether a --glob exclusion (or a missing whitelist match) drops this entry.
static bool glob_excluded(const Searcher *s, StrView name, StrView rel, bool is_dir) {
    for (size_t i = 0; i < s->excludes.len; i++) {
        const Rule *r = &s->excludes.items[i];
        if (r->dir_only && !is_dir) continue;
        if (rg_glob_match(str_view(&r->glob), r->anchored ? rel : name)) return true;
    }
    if (!is_dir && s->whitelist.len) {
        for (size_t i = 0; i < s->whitelist.len; i++) {
            const Rule *r = &s->whitelist.items[i];
            if (rg_glob_match(str_view(&r->glob), r->anchored ? rel : name)) return false;
        }
        return true;
    }
    return false;
}

static void emit_line(Searcher *s, StrView line) {
    s->matched = true;
    s->emit(s->ctx, line);
}

// Lists or greps one file.
static void handle_file(Searcher *s, StrView shown, const char *abs) {
    if (s->opts->files_only) {
        emit_line(s, shown);
        return;
    }
    uint64_t size = 0;
    if (!fs_file_size(abs, &size) || size == 0 || size > MAX_FILE_SIZE) return;
    Str data = STR_INIT;
    if (!fs_read_file(abs, &data)) {
        str_free(&data);
        return;
    }
    if (memchr(data.ptr, '\0', data.len < BINARY_PROBE ? data.len : BINARY_PROBE) != NULL) {
        str_free(&data);
        return;
    }
    StrView hay = str_view(&data);
    if (s->fold) {
        str_set(&s->folded, str_view(&data));
        lower_in_place(&s->folded);
        hay = str_view(&s->folded);
    }
    Str out = STR_INIT;
    if (s->prefilter.len && !contains_any(hay, &s->prefilter)) goto done;
    {
        size_t pos = 0;
        long lnum = 0;
        while (pos < data.len) {
            if ((lnum & 1023) == 0 && is_cancelled(s)) goto done;
            size_t nl = sv_find_char(str_view(&data), '\n', pos);
            if (nl == SV_NPOS) nl = data.len;
            lnum++;
            const size_t line_start = pos;
            pos = nl + 1;
            if (s->prefilter.len && !contains_any(sv_make(hay.ptr + line_start, nl - line_start), &s->prefilter)) continue;
            StrView line = sv_make(data.ptr + line_start, nl - line_start);
            if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
            if (!s->literal) {
                if (line.len > MAX_REGEX_LINE) continue;
                RegexMatch m;
                const bool hit = regex_search_bounded(&s->regex, line, MAX_REGEX_STEPS, NULL, &m);
                regex_match_free(&m);
                if (!hit) continue;
            }
            str_clear(&out);
            if (s->opts->with_filename) {
                str_append(&out, shown);
                str_push(&out, ':');
            }
            if (s->opts->line_number) str_appendf(&out, "%ld:", lnum);
            str_append(&out, line);
            emit_line(s, str_view(&out));
        }
    }
done:
    str_free(&out);
    str_free(&data);
}

typedef struct DirEntry {
    Str name;
    bool is_dir;
} DirEntry;

typedef struct DirEntries {
    DirEntry *items;
    size_t len, cap;
} DirEntries;

static int entry_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return sv_cmp(str_view(&((const DirEntry *)a)->name), str_view(&((const DirEntry *)b)->name));
}

// Recursively walks a directory, honoring hidden/ignore/glob filters.
// `shown`: how `dir` is printed ("" for the default cwd); `rel`: its path
// relative to the search root ("" at the root). This level's ignore rules
// are appended to `rules` and removed again.
static void walk(Searcher *s, StrView shown, StrView dir, Rules *rules, StrView rel, int depth) {
    const RgOptions *o = s->opts;
    if (is_cancelled(s)) return;
    // rg's --max-depth: the root is depth 0, its entries depth 1.
    if (o->max_depth >= 0 && depth + 1 > o->max_depth) return;
    const size_t rules_before = rules->len;
    if (!o->no_ignore) {
        if (s->in_git_repo || has_git(dir)) {
            s->in_git_repo = true;
            load_ignore_file(dir, ".gitignore", dir, rules);
        }
        load_ignore_file(dir, ".ignore", dir, rules);
        load_ignore_file(dir, ".rgignore", dir, rules);
    }
    StrList names = STRLIST_INIT;
    DirEntries entries = {NULL, 0, 0};
    Str dir_c = str_from(dir);
    fs_list_dir(str_cstr(&dir_c), &names);
    for (size_t i = 0; i < names.len; i++) {
        const StrView name = str_view(&names.items[i]);
        if (sv_eq_cstr(name, ".git")) continue;
        if (!o->hidden && name.len && name.ptr[0] == '.') continue;
        Str child = path_join(dir, name);
        const FsKind lkind = fs_kind(str_cstr(&child), false);
        bool keep = true, is_dir = false;
        if (lkind == FS_SYMLINK) {
                // rg does not follow symlinks by default: a link to a file
                // is searched, a link to a directory is not descended.
            keep = fs_kind(str_cstr(&child), true) == FS_FILE;
        } else if (lkind == FS_DIR) {
            is_dir = true;
        } else if (lkind != FS_FILE) {
            keep = false;
        }
        str_free(&child);
        if (!keep) continue;
        DirEntry e;
        e.name = str_from(name);
        e.is_dir = is_dir;
        array_push(&entries, e);
    }
    strlist_free(&names);
    sort_stable(entries.items, entries.len, sizeof *entries.items, entry_cmp, NULL);
    Str abs = STR_INIT, child_rel = STR_INIT, child_shown = STR_INIT;
    for (size_t i = 0; i < entries.len; i++) {
        const DirEntry *e = &entries.items[i];
        if (is_cancelled(s)) break;
        str_set(&abs, dir);
        str_push(&abs, '/');
        str_append(&abs, str_view(&e->name));
        if (rel.len) {
            str_set(&child_rel, rel);
            str_push(&child_rel, '/');
            str_append(&child_rel, str_view(&e->name));
        } else {
            str_set(&child_rel, str_view(&e->name));
        }
        if (glob_excluded(s, str_view(&e->name), str_view(&child_rel), e->is_dir)) continue;
        if (!o->no_ignore && is_ignored(rules, str_view(&abs), str_view(&e->name), e->is_dir)) continue;
        if (shown.len == 0) {
            str_set(&child_shown, str_view(&e->name));
        } else {
            str_set(&child_shown, shown);
            if (shown.ptr[shown.len - 1] != '/') str_push(&child_shown, '/');
            str_append(&child_shown, str_view(&e->name));
        }
        if (e->is_dir) {
            // (The child's own strings: the recursion reuses none of these.)
            Str sub_shown = str_from(str_view(&child_shown)), sub_abs = str_from(str_view(&abs)),
                sub_rel = str_from(str_view(&child_rel));
            walk(s, str_view(&sub_shown), str_view(&sub_abs), rules, str_view(&sub_rel), depth + 1);
            str_free(&sub_shown);
            str_free(&sub_abs);
            str_free(&sub_rel);
        } else {
            handle_file(s, str_view(&child_shown), str_cstr(&abs));
        }
    }
    str_free(&abs);
    str_free(&child_rel);
    str_free(&child_shown);
    for (size_t i = 0; i < entries.len; i++) str_free(&entries.items[i].name);
    array_free(&entries);
    str_free(&dir_c);
    rules_truncate(rules, rules_before);
}

// Searches one path argument (file or directory): `shown` is how it is
// printed ("" for the default cwd), `abs` its absolute location.
static void search_root(Searcher *s, StrView shown, StrView abs) {
    Str path = str_from(abs);
    const FsKind kind = fs_kind(str_cstr(&path), true);
    if (kind == FS_FILE) {
        // An explicitly named file is searched whatever ignore rules say, as with rg.
        handle_file(s, shown, str_cstr(&path));
    } else if (kind == FS_DIR) {
        Rules rules = {NULL, 0, 0};
        path_lexically_normal(&path);
        while (path.len > 1 && path.ptr[path.len - 1] == '/') str_truncate(&path, path.len - 1);
        if (!s->opts->no_ignore) load_parent_rules(s, str_view(&path), &rules);
        walk(s, shown, str_view(&path), &rules, SV_LIT(""), 0);
        rules_truncate(&rules, 0);
        array_free(&rules);
    }
    str_free(&path);
}

// --- Arguments and the entry point ------------------------------------------------------------

void rg_options_init(RgOptions *o) {
    memset(o, 0, sizeof *o);
    o->with_filename = true;
    o->max_depth = -1;
}

void rg_options_free(RgOptions *o) {
    str_free(&o->pattern);
    strlist_free(&o->globs);
    strlist_free(&o->paths);
    rg_options_init(o);
}

// A flag taking a value, in both `--flag value` and `--flag=value` form:
// 1 with `*out` set, 0 when `a` is not this flag, -1 when its value is missing.
static int flag_value(const StrView *argv, size_t argc, size_t *i, const char *name, StrView *out) {
    const StrView a = argv[*i];
    const size_t n = strlen(name);
    if (sv_eq_cstr(a, name)) {
        if (*i + 1 >= argc) return -1;
        *out = argv[++*i];
        return 1;
    }
    if (a.len > n && memcmp(a.ptr, name, n) == 0 && a.ptr[n] == '=') {
        *out = sv_tail(a, n + 1);
        return 1;
    }
    return 0;
}

bool rg_parse_args(const StrView *argv, size_t argc, RgOptions *out) {
    rg_options_free(out);
    if (argc == 0 || !sv_eq_cstr(argv[0], "rg")) return false;
    RgOptions o;
    rg_options_init(&o);
    StrList positional = STRLIST_INIT;
    bool have_pattern = false, only_positional = false, ok = true;
    for (size_t i = 1; ok && i < argc; i++) {
        const StrView a = argv[i];
        if (only_positional || a.len == 0 || a.ptr[0] != '-' || sv_eq_cstr(a, "-")) {
            strlist_push(&positional, a);
            continue;
        }
        if (sv_eq_cstr(a, "--")) {
            only_positional = true;
            continue;
        }
        StrView v = SV_LIT("");
        int r;
        if ((r = flag_value(argv, argc, &i, "--glob", &v)) || (r = flag_value(argv, argc, &i, "-g", &v))) {
            if (r < 0) ok = false;
            else strlist_push(&o.globs, v);
            continue;
        }
        if ((r = flag_value(argv, argc, &i, "--regexp", &v)) || (r = flag_value(argv, argc, &i, "-e", &v))) {
            if (r < 0 || have_pattern) ok = false;  // multiple -e: not supported
            else {
                str_set(&o.pattern, v);
                have_pattern = true;
            }
            continue;
        }
        if ((r = flag_value(argv, argc, &i, "--max-depth", &v)) || (r = flag_value(argv, argc, &i, "--maxdepth", &v)) ||
            (r = flag_value(argv, argc, &i, "-d", &v))) {
            bool digits = r > 0 && v.len > 0;
            for (size_t k = 0; digits && k < v.len; k++) digits = v.ptr[k] >= '0' && v.ptr[k] <= '9';
            if (!digits) {
                ok = false;
            } else {
                long n = 0;
                for (size_t k = 0; k < v.len && n <= 2147483647L; k++) n = n * 10 + (v.ptr[k] - '0');
                if (n > 2147483647L) ok = false;  // (std::stoi threw here)
                else o.max_depth = (int)n;
            }
            continue;
        }
        if ((r = flag_value(argv, argc, &i, "--color", &v)) || (r = flag_value(argv, argc, &i, "--colors", &v))) {
            if (r < 0) ok = false;
            continue;  // never colored: output is a pipe either way
        }
        if (sv_eq_cstr(a, "--files")) o.files_only = true;
        else if (sv_eq_cstr(a, "--hidden")) o.hidden = true;
        else if (sv_eq_cstr(a, "--no-ignore") || sv_eq_cstr(a, "--no-ignore-vcs")) o.no_ignore = true;
        else if (sv_eq_cstr(a, "--ignore-case")) o.ignore_case = true;
        else if (sv_eq_cstr(a, "--case-sensitive")) o.ignore_case = o.smart_case = false;
        else if (sv_eq_cstr(a, "--smart-case")) o.smart_case = true;
        else if (sv_eq_cstr(a, "--fixed-strings")) o.fixed_strings = true;
        else if (sv_eq_cstr(a, "--line-number")) o.line_number = true;
        else if (sv_eq_cstr(a, "--no-line-number")) o.line_number = false;
        else if (sv_eq_cstr(a, "--with-filename")) o.with_filename = o.with_filename_set = true;
        else if (sv_eq_cstr(a, "--no-filename")) {
            o.with_filename = false;
            o.with_filename_set = true;
        } else if (sv_eq_cstr(a, "--no-heading") || sv_eq_cstr(a, "--no-messages")) {
        } else if (a.ptr[1] != '-') {
            // A cluster of single-letter switches (-n, -in, -uu, ...).
            for (size_t k = 1; ok && k < a.len; k++) {
                switch (a.ptr[k]) {
                    case 'n': o.line_number = true; break;
                    case 'N': o.line_number = false; break;
                    case 'i': o.ignore_case = true; break;
                    case 's': o.ignore_case = o.smart_case = false; break;
                    case 'S': o.smart_case = true; break;
                    case 'F': o.fixed_strings = true; break;
                    case 'H': o.with_filename = o.with_filename_set = true; break;
                    case 'I':
                        o.with_filename = false;
                        o.with_filename_set = true;
                        break;
                    case '.': o.hidden = true; break;
                    // -u: no ignore files; -uu: plus hidden; -uuu: plus binary (not supported, treated as -uu).
                    case 'u':
                        if (o.no_ignore) o.hidden = true;
                        o.no_ignore = true;
                        break;
                    default: ok = false; break;
                }
            }
        } else {
            ok = false;
        }
    }
    size_t first_path = 0;
    if (ok && !o.files_only && !have_pattern) {
        if (positional.len == 0) {
            ok = false;
        } else {
            str_set(&o.pattern, str_view(&positional.items[0]));
            first_path = 1;
        }
    }
    if (ok) {
        for (size_t i = first_path; i < positional.len; i++) strlist_push(&o.paths, str_view(&positional.items[i]));
    // rg reads stdin when given a pattern but no path and stdin is not a
    // tty; that has never been useful through mep.job_start (see live
    // grep's own comment in builtin_lua.c), so search the cwd instead.
        *out = o;
    } else {
        rg_options_free(&o);
    }
    strlist_free(&positional);
    return ok;
}

int rg_run(const RgOptions *opts, const char *cwd, RgEmitFn emit, RgCancelledFn cancelled, void *ctx) {
    RgOptions o = *opts;  // shallow: only with_filename changes
    Str base = STR_INIT;
    if (cwd && cwd[0]) str_set(&base, sv_from_cstr(cwd));
    else fs_cwd(&base);
    if (!o.with_filename_set) {
        // rg drops the file name only when its sole argument is one file.
        bool lone_file = false;
        if (o.paths.len == 1) {
            Str p = path_join(str_view(&base), str_view(&o.paths.items[0]));
            lone_file = fs_kind(str_cstr(&p), true) == FS_FILE;
            str_free(&p);
        }
        o.with_filename = !lone_file;
    }
    Searcher s;
    memset(&s, 0, sizeof s);
    s.opts = &o;
    s.emit = emit;
    s.cancelled = cancelled;
    s.ctx = ctx;
    int rc = 2;
    if (searcher_init(&s)) {
        if (o.paths.len == 0) {
            search_root(&s, SV_LIT(""), str_view(&base));
        } else {
            for (size_t i = 0; i < o.paths.len; i++) {
                if (cancelled && cancelled(ctx)) break;
                const StrView p = str_view(&o.paths.items[i]);
                Str abs = path_join(str_view(&base), p);
                if (!path_is_absolute(str_view(&abs))) {  // a relative cwd: against the process's, as fs::absolute
                    Str here = STR_INIT, joined;
                    fs_cwd(&here);
                    joined = path_join(str_view(&here), str_view(&abs));
                    str_free(&abs);
                    str_free(&here);
                    abs = joined;
                }
                search_root(&s, p, str_view(&abs));
                str_free(&abs);
            }
        }
        rc = s.matched ? 0 : 1;
    }
    searcher_free(&s);
    str_free(&base);
    return rc;
}
