// `git <command> ...` argv parsing and dispatch onto the in-house git,
// printing what git itself would. See git_run_command in git.h.

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "git/git.h"
#include "git/log.h"
#include "git/ops.h"
#include "git/util.h"

#define SVF(v) (int)(v).len, (v).ptr

static StrView S(const Str *s) { return str_view(s); }
static char ch0(StrView s) { return s.len ? s.ptr[0] : '\0'; }  // std::string's s[0] (NUL when empty)
static bool eq(StrView a, const char *b) { return sv_eq_cstr(a, b); }
static bool starts(StrView a, const char *p) { return sv_starts_with(a, sv_from_cstr(p)); }
static bool ends(StrView a, const char *p) { return sv_ends_with(a, sv_from_cstr(p)); }
static bool in_list(StrView s, const char *const *list) {
    for (; *list; list++)
        if (eq(s, *list)) return true;
    return false;
}
static bool pre_list(StrView s, const char *const *list) {
    for (; *list; list++)
        if (starts(s, *list)) return true;
    return false;
}
// std::string::substr(pos, count) with its clamping.
static StrView substr_clamped(StrView s, size_t pos, size_t count) {
    if (pos > s.len) pos = s.len;
    if (count > s.len - pos) count = s.len - pos;
    return sv_make(s.ptr + pos, count);
}
static long to_long(StrView s) {
    Str t = str_from(s);
    const long v = strtol(str_cstr(&t), NULL, 10);
    str_free(&t);
    return v;
}
static int to_int(StrView s) {
    Str t = str_from(s);
    const int v = atoi(str_cstr(&t));
    str_free(&t);
    return v;
}
static void ensure_nl(Str *err) {
    if (err->len && err->ptr[err->len - 1] != '\n') str_push(err, '\n');
}

typedef struct GArgv {
    StrList globals_cwd;  // -C dirs, in order
    StrView cmd;
    const StrView *args;
    size_t nargs;
    bool ok;
} GArgv;

static void parse_globals(const StrView *argv, size_t argc, GArgv *a) {
    memset(a, 0, sizeof *a);
    a->ok = true;
    size_t i = 0;
    if (argc && (eq(argv[0], "git") || ends(argv[0], "/git"))) i = 1;
    for (; i < argc; i++) {
        const StrView s = argv[i];
        if (eq(s, "-C")) {
            if (i + 1 >= argc) {
                a->ok = false;
                return;
            }
            strlist_push(&a->globals_cwd, argv[++i]);
        } else if (eq(s, "--no-optional-locks") || eq(s, "--no-pager") || eq(s, "-P") || eq(s, "--literal-pathspecs")) {
            continue;
        } else if (s.len && s.ptr[0] == '-') {
            a->ok = false;  // -c, --git-dir, --work-tree, ...: leave to the real git
            return;
        } else {
            a->cmd = s;
            a->args = argv + i + 1;
            a->nargs = argc - i - 1;
            return;
        }
    }
    a->ok = false;
}

static bool all_digits_from1(StrView opt) {
    for (size_t i = 1; i < opt.len; i++)
        if (!isdigit((unsigned char)opt.ptr[i])) return false;
    return true;
}

// Per-command option acceptance (anything else falls back to the CLI).
static bool option_known(StrView cmd, StrView opt, StrView sub) {
#define IN(...) in_list(opt, (const char *const[]){__VA_ARGS__, NULL})
#define PRE(...) pre_list(opt, (const char *const[]){__VA_ARGS__, NULL})
    if (eq(opt, "--")) return true;
    if (eq(cmd, "status"))
        return IN("--porcelain", "--porcelain=v1", "--porcelain=v2", "-s", "--short", "-b", "--branch", "--ignored",
                  "--ignored=traditional", "--show-stash", "--no-renames", "--renames", "--long", "-uno", "-unormal",
                  "-uall", "-u", "--no-ahead-behind", "--ahead-behind") ||
               PRE("--untracked-files");
    if (eq(cmd, "log") || eq(cmd, "show"))
        return IN("--oneline", "--decorate", "--no-decorate", "--decorate=short", "--decorate=no", "--graph", "--all",
                  "--color=always", "--color=never", "--color=auto", "--no-color", "--color", "--topo-order",
                  "--date-order", "--first-parent", "-g", "--walk-reflogs", "--stat", "-p", "-u", "--patch",
                  "--abbrev-commit", "--no-patch", "-s", "--no-walk") ||
               PRE("--date=", "--format=", "--pretty=", "-n", "--max-count=") ||
               (opt.len >= 2 && opt.ptr[0] == '-' && all_digits_from1(opt));
    if (eq(cmd, "diff"))
        return IN("--cached", "--staged", "--stat", "--name-only", "--name-status", "--no-color", "--color=never",
                  "--quiet", "--exit-code", "-p", "--patch", "--no-renames", "-M") ||
               PRE("-U", "--unified=");
    if (eq(cmd, "for-each-ref")) return PRE("--format=", "--sort=", "--count=");
    if (eq(cmd, "rev-parse"))
        return IN("--abbrev-ref", "--show-toplevel", "--git-path", "--git-dir", "--git-common-dir", "--absolute-git-dir",
                  "--is-inside-work-tree", "--is-bare-repository", "--verify", "-q", "--quiet", "--show-prefix",
                  "--short", "--symbolic-full-name") ||
               PRE("--short=");
    if (eq(cmd, "commit"))
        return IN("-F", "--file", "-m", "--message", "--amend", "--allow-empty", "--no-verify", "-n", "-a", "--all", "-q",
                  "--quiet", "--no-edit") ||
               PRE("--cleanup=", "--file=", "--message=");
    if (eq(cmd, "add")) return IN("-A", "--all", "-f", "--force", "-u", "--update");
    if (eq(cmd, "rm")) return IN("--cached", "-r", "-f", "--force", "-q", "--quiet");
    if (eq(cmd, "reset")) return IN("--mixed", "--hard", "-q", "--quiet");
    if (eq(cmd, "clean")) return IN("-f", "-d", "-n", "--dry-run", "-q", "--quiet", "-fd", "-df", "-ffd", "-fdf", "-dff", "--force");
    if (eq(cmd, "checkout")) return IN("-b", "--detach", "-q", "--quiet");
    if (eq(cmd, "branch")) return IN("-D", "-d", "--delete", "-f", "--force", "--list", "-q");
    if (eq(cmd, "merge")) return IN("--ff", "--ff-only", "-q", "--quiet");
    if (eq(cmd, "stash")) {
        if (eq(sub, "push") || eq(sub, "save")) return IN("-u", "--include-untracked", "-m", "--message", "-q", "--quiet");
        if (eq(sub, "list")) return PRE("--format=");
        if (eq(sub, "show")) return IN("-p", "--patch", "--stat", "-u") && !eq(opt, "-u");
        if (eq(sub, "apply") || eq(sub, "pop") || eq(sub, "drop")) return IN("-q", "--quiet");
        return false;
    }
    if (eq(cmd, "worktree")) {
        if (eq(sub, "add")) return IN("-b", "--detach", "-f", "--force", "-q", "--quiet");
        if (eq(sub, "list")) return IN("--porcelain", "-v", "--verbose");
        if (eq(sub, "remove")) return IN("-f", "--force");
        if (eq(sub, "prune")) return IN("-n", "--dry-run", "-v");
        return false;
    }
    if (eq(cmd, "hash-object")) return IN("-w", "-t");
    if (eq(cmd, "cat-file")) return IN("-t", "-s", "-e", "-p");
    return false;
#undef IN
#undef PRE
}

static const char *const kCommands[] = {"status", "log",   "show",  "diff",     "for-each-ref", "rev-parse",
                                        "commit", "add",   "rm",    "reset",    "clean",        "checkout",
                                        "branch", "merge", "stash", "worktree", "hash-object",  "cat-file",
                                        NULL};

static void mode6(Str *out, uint32_t m) { str_appendf(out, "%06o", m); }

static void hex_of(Str *out, const GitOid *o) { git_oid_append_hex(out, o); }

static Str norm_rel(GitRepo *repo, StrView a) {
    Str j = str_from(S(&repo->prefix));
    str_append(&j, a);
    Str n = git_normalize_path(S(&j));
    str_free(&j);
    return n;
}

// ------------------------------------------------------------ status

static int cmd_status(GitRepo *repo, const StrView *args, size_t n, Str *out, Str *err, const GitCancel *cancel) {
    GitStatusOptions so;
    git_status_options_init(&so);
    int porcelain = 0;  // 0 long, 1 v1/short, 2 v2
    bool branch = false, show_stash = false;
    bool after_dd = false;
    for (size_t i = 0; i < n; i++) {
        const StrView a = args[i];
        if (after_dd) {
            Str p = norm_rel(repo, a);
            strlist_push(&so.pathspec, S(&p));
            str_free(&p);
            continue;
        }
        if (eq(a, "--")) after_dd = true;
        else if (eq(a, "--porcelain") || eq(a, "--porcelain=v1") || eq(a, "-s") || eq(a, "--short")) porcelain = 1;
        else if (eq(a, "--porcelain=v2")) porcelain = 2;
        else if (eq(a, "--long")) porcelain = 0;
        else if (eq(a, "-b") || eq(a, "--branch")) branch = true;
        else if (eq(a, "--ignored") || eq(a, "--ignored=traditional")) so.ignored = true;
        else if (eq(a, "--show-stash")) show_stash = true;
        else if (eq(a, "--no-renames")) so.renames = false;
        else if (eq(a, "-uno") || eq(a, "--untracked-files=no")) {
            so.untracked = GIT_UNTRACKED_NO;
            so.untracked_set = true;
        } else if (eq(a, "-uall") || eq(a, "--untracked-files=all") || eq(a, "-u") || eq(a, "--untracked-files")) {
            so.untracked = GIT_UNTRACKED_ALL;
            so.untracked_set = true;
        } else if (eq(a, "-unormal") || eq(a, "--untracked-files=normal")) {
            so.untracked = GIT_UNTRACKED_NORMAL;
            so.untracked_set = true;
        } else if (a.len && a.ptr[0] != '-') {
            Str p = norm_rel(repo, a);
            strlist_push(&so.pathspec, S(&p));
            str_free(&p);
        }
    }
    so.ahead_behind = porcelain == 0 || branch;
    for (size_t i = 0; i < so.pathspec.len; i++)
        if (eq(S(&so.pathspec.items[i]), ".")) str_clear(&so.pathspec.items[i]);
    GitStatusResult st;
    git_status_result_init(&st);
    int rc = 0;
    if (!git_status(repo, &so, &st, err, cancel)) {
        ensure_nl(err);
        rc = 128;
        goto done;
    }
    if (porcelain == 0) {
        git_long_status(repo, &st, out);
        goto done;
    }
    const GitBranchInfo *b = &st.branch;
    if (porcelain == 1) {
        if (branch) {
            str_append(out, SV_LIT("## "));
            if (b->detached) {
                str_append(out, SV_LIT("HEAD (no branch)"));
            } else if (b->unborn) {
                str_appendf(out, "No commits yet on %.*s", SVF(b->branch));
            } else {
                str_append(out, S(&b->branch));
                if (b->has_upstream) {
                    str_appendf(out, "...%.*s", SVF(b->upstream));
                    if (b->gone) str_append(out, SV_LIT(" [gone]"));
                    else if (b->ahead && b->behind) str_appendf(out, " [ahead %d, behind %d]", b->ahead, b->behind);
                    else if (b->ahead) str_appendf(out, " [ahead %d]", b->ahead);
                    else if (b->behind) str_appendf(out, " [behind %d]", b->behind);
                }
            }
            str_push(out, '\n');
        }
        for (size_t i = 0; i < st.changes.len; i++) {
            const GitStatusEntry *e = &st.changes.items[i];
            str_push(out, e->x);
            str_push(out, e->y);
            str_push(out, ' ');
            if (e->orig_path.len) {
                git_quote_path(out, S(&e->orig_path), true, true);
                str_append(out, SV_LIT(" -> "));
            }
            git_quote_path(out, S(&e->path), true, true);
            str_push(out, '\n');
        }
        for (size_t i = 0; i < st.untracked.len; i++) {
            str_append(out, SV_LIT("?? "));
            git_quote_path(out, S(&st.untracked.items[i]), true, true);
            str_push(out, '\n');
        }
        for (size_t i = 0; i < st.ignored.len; i++) {
            str_append(out, SV_LIT("!! "));
            git_quote_path(out, S(&st.ignored.items[i]), true, true);
            str_push(out, '\n');
        }
        goto done;
    }
    // v2
    if (branch) {
        str_append(out, SV_LIT("# branch.oid "));
        if (b->unborn || git_oid_is_null(&b->head)) str_append(out, SV_LIT("(initial)"));
        else hex_of(out, &b->head);
        str_push(out, '\n');
        str_appendf(out, "# branch.head %.*s\n", SVF(b->detached ? SV_LIT("(detached)") : S(&b->branch)));
        if (b->has_upstream) {
            str_appendf(out, "# branch.upstream %.*s\n", SVF(b->upstream));
            if (!b->gone) str_appendf(out, "# branch.ab +%d -%d\n", b->ahead, b->behind);
        }
    }
    if (show_stash) {
        GitReflogEntries log = {NULL, 0, 0};
        git_repo_read_reflog(repo, SV_LIT("refs/stash"), &log);
        if (log.len) str_appendf(out, "# stash %zu\n", log.len);
        git_reflog_entries_free(&log);
    }
    for (size_t i = 0; i < st.changes.len; i++) {
        const GitStatusEntry *e = &st.changes.items[i];
        const char x = e->x == ' ' ? '.' : e->x, y = e->y == ' ' ? '.' : e->y;
        const StrView sub = S(&e->sub_state);
        const bool unmerged = e->x == 'U' || e->y == 'U' || (e->x == 'A' && e->y == 'A') || (e->x == 'D' && e->y == 'D');
        if (unmerged) {
            str_appendf(out, "u %c%c %.*s ", x, y, SVF(sub));
            for (int s = 1; s <= 3; s++) {
                mode6(out, e->stage_mode[s]);
                str_push(out, ' ');
            }
            mode6(out, e->mode_wt);
            for (int s = 1; s <= 3; s++) {
                str_push(out, ' ');
                hex_of(out, &e->stage_oid[s]);
            }
            str_push(out, ' ');
            git_quote_path(out, S(&e->path), true, false);
            str_push(out, '\n');
            continue;
        }
        const uint32_t mw = e->y == 'D' ? 0 : (e->mode_wt ? e->mode_wt : e->mode_index);
        str_appendf(out, "%s%c%c %.*s ", e->orig_path.len == 0 ? "1 " : "2 ", x, y, SVF(sub));
        mode6(out, e->mode_head);
        str_push(out, ' ');
        mode6(out, e->mode_index);
        str_push(out, ' ');
        mode6(out, mw);
        str_push(out, ' ');
        hex_of(out, &e->oid_head);
        str_push(out, ' ');
        hex_of(out, &e->oid_index);
        str_push(out, ' ');
        if (e->orig_path.len) {
            str_appendf(out, "R%d ", e->score);
            git_quote_path(out, S(&e->path), true, false);
            str_push(out, '\t');
            git_quote_path(out, S(&e->orig_path), true, false);
        } else {
            git_quote_path(out, S(&e->path), true, false);
        }
        str_push(out, '\n');
    }
    for (size_t i = 0; i < st.untracked.len; i++) {
        str_append(out, SV_LIT("? "));
        git_quote_path(out, S(&st.untracked.items[i]), true, false);
        str_push(out, '\n');
    }
    for (size_t i = 0; i < st.ignored.len; i++) {
        str_append(out, SV_LIT("! "));
        git_quote_path(out, S(&st.ignored.items[i]), true, false);
        str_push(out, '\n');
    }
done:
    git_status_result_free(&st);
    git_status_options_free(&so);
    return rc;
}

// ------------------------------------------------------------ log / show

static bool parse_log_args(const StrView *args, size_t n, GitLogOptions *lo, StrList *paths, Str *err) {
    bool after_dd = false;
    for (size_t i = 0; i < n; i++) {
        const StrView a = args[i];
        if (after_dd) {
            strlist_push(paths, a);
            continue;
        }
        if (eq(a, "--")) {
            after_dd = true;
        } else if (eq(a, "--oneline")) {
            lo->format = GIT_LOG_FORMAT_ONELINE;
            lo->abbrev_commit = true;
        } else if (eq(a, "--decorate") || eq(a, "--decorate=short")) {
            lo->decorate = 1;
        } else if (eq(a, "--no-decorate") || eq(a, "--decorate=no")) {
            lo->decorate = 0;
        } else if (eq(a, "--graph")) {
            lo->graph = true;
        } else if (eq(a, "--all")) {
            lo->all = true;
        } else if (eq(a, "--color=always") || eq(a, "--color")) {
            lo->color = true;
        } else if (eq(a, "--color=never") || eq(a, "--no-color") || eq(a, "--color=auto")) {
            lo->color = false;
        } else if (eq(a, "--topo-order")) {
            lo->topo = true;
        } else if (eq(a, "--date-order")) {
        } else if (eq(a, "--first-parent")) {
            lo->first_parent = true;
        } else if (eq(a, "-g") || eq(a, "--walk-reflogs")) {
            lo->reflog_walk = true;
        } else if (eq(a, "--stat")) {
            lo->stat = true;
        } else if (eq(a, "-p") || eq(a, "-u") || eq(a, "--patch")) {
            lo->patch = true;
        } else if (eq(a, "--no-patch") || eq(a, "-s")) {
            lo->patch = lo->stat = false;
        } else if (eq(a, "--abbrev-commit")) {
            lo->abbrev_commit = true;
        } else if (eq(a, "--no-walk")) {
            lo->no_walk = true;
        } else if (starts(a, "--date=")) {
            const StrView d = sv_tail(a, 7);
            if (eq(d, "short")) lo->date = GIT_LOG_DATE_SHORT;
            else if (eq(d, "relative")) lo->date = GIT_LOG_DATE_RELATIVE;
            else if (eq(d, "iso") || eq(d, "iso8601")) lo->date = GIT_LOG_DATE_ISO;
            else if (eq(d, "unix")) lo->date = GIT_LOG_DATE_UNIX;
            else if (eq(d, "raw")) lo->date = GIT_LOG_DATE_RAW;
            else if (eq(d, "default")) lo->date = GIT_LOG_DATE_DEFAULT;
            else return false;
        } else if (starts(a, "--format=") || starts(a, "--pretty=")) {
            const StrView f = sv_tail(a, sv_find_char(a, '=', 0) + 1);
            if (eq(f, "oneline")) lo->format = GIT_LOG_FORMAT_ONELINE;
            else if (eq(f, "medium")) lo->format = GIT_LOG_FORMAT_MEDIUM;
            else if (eq(f, "short")) lo->format = GIT_LOG_FORMAT_SHORT;
            else if (eq(f, "full")) lo->format = GIT_LOG_FORMAT_FULL;
            else if (starts(f, "format:")) {
                lo->format = GIT_LOG_FORMAT_USER;
                str_set(&lo->user_format, sv_tail(f, 7));
                lo->tformat = false;
            } else if (starts(f, "tformat:")) {
                lo->format = GIT_LOG_FORMAT_USER;
                str_set(&lo->user_format, sv_tail(f, 8));
            } else if (sv_find_char(f, '%', 0) != SV_NPOS) {
                lo->format = GIT_LOG_FORMAT_USER;
                str_set(&lo->user_format, f);
            } else {
                return false;
            }
        } else if (eq(a, "-n")) {
            if (i + 1 >= n) return false;
            lo->max_count = to_long(args[++i]);
        } else if (starts(a, "-n") && a.len > 2) {
            lo->max_count = to_long(sv_tail(a, 2));
        } else if (starts(a, "--max-count=")) {
            lo->max_count = to_long(sv_tail(a, 12));
        } else if (a.len >= 2 && a.ptr[0] == '-' && isdigit((unsigned char)a.ptr[1])) {
            lo->max_count = to_long(sv_tail(a, 1));
        } else if (a.len && a.ptr[0] == '-') {
            str_set(err, SV_LIT("fatal: unrecognized argument: "));
            str_append(err, a);
            return false;
        } else {
            strlist_push(&lo->revs, a);
        }
    }
    return true;
}

static int cmd_log(GitRepo *repo, const StrView *args, size_t n, Str *out, Str *err) {
    GitLogOptions lo;
    git_log_options_init(&lo);
    StrList paths = STRLIST_INIT;
    int code;
    if (!parse_log_args(args, n, &lo, &paths, err)) {
        if (err->len == 0) str_set(err, SV_LIT("fatal: unsupported log option"));
        str_push(err, '\n');
        code = 128;
    } else {
        if (lo.reflog_walk && lo.revs.len) {
            str_set(&lo.reflog_ref, S(&lo.revs.items[0]));
            strlist_free(&lo.revs);
        }
        code = git_run_log(repo, &lo, out, err);
        ensure_nl(err);
    }
    strlist_free(&paths);
    git_log_options_free(&lo);
    return code;
}

static int cmd_show(GitRepo *repo, const StrView *args, size_t n, Str *out, Str *err) {
    GitLogOptions lo, one;
    git_log_options_init(&lo);
    git_log_options_init(&one);
    lo.no_walk = true;
    lo.patch = true;
    lo.combined_merges = true;
    lo.format = GIT_LOG_FORMAT_MEDIUM;
    StrList paths = STRLIST_INIT;
    Str all_out = STR_INIT, data = STR_INIT, e = STR_INIT;
    int rc = 0;
    bool stat_given = false, patch_given = false;
    for (size_t i = 0; i < n; i++) {
        if (eq(args[i], "--stat")) stat_given = true;
        if (eq(args[i], "-p") || eq(args[i], "--patch") || eq(args[i], "-u")) patch_given = true;
    }
    if (!parse_log_args(args, n, &lo, &paths, err)) {
        if (err->len == 0) str_set(err, SV_LIT("fatal: unsupported show option"));
        str_push(err, '\n');
        rc = 128;
        goto done;
    }
    if (stat_given && !patch_given) lo.patch = false;
    if (lo.revs.len == 0) strlist_push(&lo.revs, SV_LIT("HEAD"));
    // Each object: blobs print raw, trees list, tags print their header.
    for (size_t ri = 0; ri < lo.revs.len; ri++) {
        const StrView r = S(&lo.revs.items[ri]);
        GitOid o;
        uint32_t mode = 0;
        str_clear(&e);
        if (!git_repo_rev_parse_mode(repo, r, &o, &mode, &e)) {
            if (e.len == 0) str_appendf(err, "fatal: bad revision '%.*s'", SVF(r));
            else str_append(err, S(&e));
            str_push(err, '\n');
            rc = 128;
            goto done;
        }
        GitObjType t;
        if ((mode & 0170000) == 0160000 || !git_repo_read(repo, &o, &t, &data)) {
            str_appendf(err, "fatal: bad object %.*s\n", SVF(r));
            rc = 128;
            goto done;
        }
        if (t == GIT_OBJ_BLOB) {
            str_append(&all_out, S(&data));
            continue;
        }
        if (t == GIT_OBJ_TREE) {
            GitTreeEntries ents = {NULL, 0, 0};
            git_parse_tree(S(&data), &ents);
            str_appendf(&all_out, "tree %.*s\n\n", SVF(r));
            for (size_t k = 0; k < ents.len; k++) {
                str_append(&all_out, S(&ents.items[k].name));
                if (git_tree_entry_is_tree(&ents.items[k])) str_push(&all_out, '/');
                str_push(&all_out, '\n');
            }
            git_tree_entries_free(&ents);
            continue;
        }
        if (t == GIT_OBJ_TAG) {
            GitTag tg;
            memset(&tg, 0, sizeof tg);
            git_parse_tag(S(&data), &tg);
            str_appendf(&all_out, "tag %.*s\n", SVF(tg.name));
            if (tg.has_tagger) {
                str_appendf(&all_out, "Tagger: %.*s <%.*s>\n", SVF(tg.tagger.name), SVF(tg.tagger.email));
                str_append(&all_out, SV_LIT("Date:   "));
                git_format_date_normal(&all_out, tg.tagger.time, tg.tagger.tz);
                str_push(&all_out, '\n');
            }
            str_push(&all_out, '\n');
            str_append(&all_out, S(&tg.message));
            if (tg.message.len && tg.message.ptr[tg.message.len - 1] != '\n') str_push(&all_out, '\n');
            str_push(&all_out, '\n');
            git_tag_free(&tg);
            GitOid c;
            if (!git_repo_peel_to_commit(repo, &o, &c)) continue;
            o = c;
        }
        // LogOptions one = lo; one.revs = {o.Hex()};
        git_log_options_free(&one);
        git_log_options_init(&one);
        one = lo;
        one.revs = (StrList)STRLIST_INIT;
        one.user_format = str_from(S(&lo.user_format));
        one.reflog_ref = str_from(S(&lo.reflog_ref));
        {
            char hex[41];
            git_oid_hex(&o, hex);
            strlist_push(&one.revs, sv_from_cstr(hex));
        }
        Str piece = STR_INIT;
        const int code = git_run_log(repo, &one, &piece, err);
        str_append(&all_out, S(&piece));
        str_free(&piece);
        if (code) {
            rc = code;
            goto done;
        }
    }
    str_append(out, S(&all_out));
done:
    str_free(&all_out);
    str_free(&data);
    str_free(&e);
    strlist_free(&paths);
    git_log_options_free(&lo);
    git_log_options_free(&one);
    return rc;
}

// ------------------------------------------------------------ diff

static bool tree_of(GitRepo *repo, StrView r, GitOid *tree, Str *err) {
    GitOid o;
    Str e = STR_INIT;
    const bool ok = git_repo_rev_parse(repo, r, &o, &e) && git_repo_peel_to_tree(repo, &o, tree);
    if (!ok) {
        if (e.len == 0) str_appendf(err, "fatal: bad revision '%.*s'", SVF(r));
        else str_append(err, S(&e));
        str_push(err, '\n');
    }
    str_free(&e);
    return ok;
}

// Binary search in a path-sorted map; -1 when absent.
static long map_index(const GitTreeEntries *m, StrView path) {
    size_t lo = 0, hi = m->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        const int c = sv_cmp(S(&m->items[mid].name), path);
        if (c == 0) return (long)mid;
        if (c < 0) lo = mid + 1;
        else hi = mid;
    }
    return -1;
}

static int cmd_diff(GitRepo *repo, const StrView *args, size_t n, Str *out, Str *err) {
    bool cached = false, stat = false, name_only = false, name_status = false, quiet = false, exit_code = false;
    bool patch = false, renames = true;
    int context = 3;
    StrList revs = STRLIST_INIT, paths = STRLIST_INIT;
    GitDiffPairs pairs = {NULL, 0, 0};
    GitIndex idx;
    git_index_init(&idx);
    int rc = 0;
    bool after_dd = false;
    for (size_t i = 0; i < n; i++) {
        const StrView a = args[i];
        if (after_dd) {
            Str p = norm_rel(repo, a);
            strlist_push(&paths, eq(S(&p), ".") ? SV_LIT("") : S(&p));
            str_free(&p);
            continue;
        }
        if (eq(a, "--")) after_dd = true;
        else if (eq(a, "--cached") || eq(a, "--staged")) cached = true;
        else if (eq(a, "--stat")) stat = true;
        else if (eq(a, "--name-only")) name_only = true;
        else if (eq(a, "--name-status")) name_status = true;
        else if (eq(a, "--quiet")) quiet = exit_code = true;
        else if (eq(a, "--exit-code")) exit_code = true;
        else if (eq(a, "-p") || eq(a, "--patch")) patch = true;
        else if (eq(a, "--no-renames")) renames = false;
        else if (starts(a, "-U")) context = to_int(sv_tail(a, 2));
        else if (starts(a, "--unified=")) context = to_int(sv_tail(a, 10));
        else if (a.len && a.ptr[0] == '-') {
        } else strlist_push(&revs, a);
    }
    if (!stat && !name_only && !name_status) patch = true;
    {
        Str ifile = git_repo_index_file(repo);
        const bool loaded = git_index_load(&idx, str_cstr(&ifile), err);
        str_free(&ifile);
        if (!loaded) {
            Str m = str_printf("fatal: %.*s\n", SVF(*err));
            str_free(err);
            *err = m;
            rc = 128;
            goto done;
        }
    }
    if (revs.len == 1 && sv_find(S(&revs.items[0]), SV_LIT(".."), 0) != SV_NPOS) {
        Str r = str_from(S(&revs.items[0]));
        const size_t dd = sv_find(S(&r), SV_LIT(".."), 0);
        const StrView left = sv_make(r.ptr, dd), right = sv_tail(S(&r), dd + 2);
        strlist_free(&revs);
        strlist_push(&revs, left.len == 0 ? SV_LIT("HEAD") : left);
        strlist_push(&revs, right.len == 0 ? SV_LIT("HEAD") : right);
        str_free(&r);
    }
    if (revs.len == 2) {
        GitOid a, b;
        if (!tree_of(repo, S(&revs.items[0]), &a, err) || !tree_of(repo, S(&revs.items[1]), &b, err)) {
            rc = 128;
            goto done;
        }
        git_diff_trees(repo, &a, &b, &paths, &pairs);
    } else if (cached) {
        GitOid tree;
        memset(&tree, 0, sizeof tree);
        if (revs.len == 1) {
            if (!tree_of(repo, S(&revs.items[0]), &tree, err)) {
                rc = 128;
                goto done;
            }
        } else {
            GitOid head;
            if (git_repo_resolve(repo, SV_LIT("HEAD"), &head, NULL)) git_repo_peel_to_tree(repo, &head, &tree);
        }
        git_diff_tree_index(repo, &tree, &idx, &paths, &pairs);
    } else if (revs.len == 1) {
        // tree vs worktree: tree vs index, then index entries refreshed from the worktree.
        GitOid tree;
        if (!tree_of(repo, S(&revs.items[0]), &tree, err)) {
            rc = 128;
            goto done;
        }
        GitDiffPairs wt = {NULL, 0, 0};
        git_diff_index_worktree(repo, &idx, &paths, &wt);
        GitTreeEntries a = {NULL, 0, 0}, b = {NULL, 0, 0};
        git_repo_flatten_tree_map(repo, &tree, &a);
        for (size_t k = 0; k < idx.len; k++) {
            const GitIndexEntry *e = &idx.items[k];
            if (!git_index_entry_stage(e) && git_pathspec_match(&paths, S(&e->path), false))
                git_tree_entries_push(&b, e->mode, S(&e->path), &e->oid);
        }
        git_tree_map_sort(&b);
        StrMap abs_of;
        strmap_init(&abs_of, sizeof(Str));
        bool *dropped = NULL;
        size_t dropped_len = 0;
        bool appended = false;
        for (size_t k = 0; k < wt.len; k++) {
            GitDiffPair *p = &wt.items[k];
            const long bi = map_index(&b, S(&p->a.path));
            if (p->status == 'D') {
                if (bi >= 0) {
                    if (!dropped) {
                        dropped_len = b.len;
                        dropped = (bool *)xcalloc(dropped_len + 1, sizeof *dropped);
                    }
                    if ((size_t)bi < dropped_len) dropped[bi] = true;
                }
            } else {
                if (git_oid_is_null(&p->b.oid)) git_load_side(repo, &p->b);
                if (bi >= 0 && !(dropped && (size_t)bi < dropped_len && dropped[bi])) {
                    b.items[bi].mode = p->b.mode;
                    b.items[bi].oid = p->b.oid;
                } else {
                    // (Not reached: every worktree pair is an index path.)
                    git_tree_entries_push(&b, p->b.mode, S(&p->a.path), &p->b.oid);
                    appended = true;
                }
                Str *slot = (Str *)strmap_put(&abs_of, S(&p->a.path), NULL);
                str_set(slot, S(&p->b.abs));
            }
        }
        if (dropped) {
            size_t keep = 0;
            for (size_t k = 0; k < b.len; k++) {
                if (k < dropped_len && dropped[k]) {
                    str_free(&b.items[k].name);
                    continue;
                }
                b.items[keep++] = b.items[k];
            }
            b.len = keep;
            free(dropped);
        }
        if (appended) git_tree_map_sort(&b);
        {
            size_t keep = 0;
            for (size_t k = 0; k < a.len; k++) {
                if (git_pathspec_match(&paths, S(&a.items[k].name), false)) a.items[keep++] = a.items[k];
                else str_free(&a.items[k].name);
            }
            a.len = keep;
        }
        git_diff_maps(&a, &b, &pairs);
        for (size_t k = 0; k < pairs.len; k++) {
            const Str *abs = (const Str *)strmap_get(&abs_of, S(&pairs.items[k].b.path));
            if (abs) str_set(&pairs.items[k].b.abs, S(abs));
        }
        for (size_t k = 0; k < strmap_len(&abs_of); k++) str_free((Str *)strmap_value_at(&abs_of, k));
        strmap_free(&abs_of);
        git_tree_entries_free(&a);
        git_tree_entries_free(&b);
        git_diff_pairs_free(&wt);
    } else {
        git_diff_index_worktree(repo, &idx, &paths, &pairs);
    }
    if (renames && git_config_get_bool(&repo->config, SV_LIT("diff.renames"), true)) git_detect_renames(repo, &pairs, 50);
    if (exit_code && pairs.len && quiet) {
        rc = 1;
        goto done;
    }
    GitDiffOptions dopt;
    git_diff_options_init(&dopt);
    dopt.context = context;
    if (name_only)
        for (size_t k = 0; k < pairs.len; k++) {
            const GitDiffPair *p = &pairs.items[k];
            git_quote_path(out, p->b.mode ? S(&p->b.path) : S(&p->a.path), true, false);
            str_push(out, '\n');
        }
    if (name_status)
        for (size_t k = 0; k < pairs.len; k++) {
            const GitDiffPair *p = &pairs.items[k];
            if (p->status == 'R') {
                str_appendf(out, "R%s%d\t", p->score < 100 ? "0" : "", p->score);
                git_quote_path(out, S(&p->a.path), true, false);
                str_push(out, '\t');
                git_quote_path(out, S(&p->b.path), true, false);
                str_push(out, '\n');
            } else {
                str_push(out, p->status);
                str_push(out, '\t');
                git_quote_path(out, p->b.mode ? S(&p->b.path) : S(&p->a.path), true, false);
                str_push(out, '\n');
            }
        }
    if (stat && pairs.len) git_format_stat(repo, &pairs, &dopt, out);
    if (patch) {
        if (stat && pairs.len) str_push(out, '\n');
        git_format_patch(repo, &pairs, &dopt, out);
    }
    if (exit_code && pairs.len) rc = 1;
done:
    git_diff_pairs_free(&pairs);
    git_index_free(&idx);
    strlist_free(&revs);
    strlist_free(&paths);
    return rc;
}

// ------------------------------------------------------------ for-each-ref

typedef struct RefInfo {
    Str name;
    GitOid oid;
    GitObjType type;
    bool loaded;
    GitCommit commit;
    bool is_commit;
    GitTag tag;
    bool is_tag;
} RefInfo;
typedef struct RefInfos {
    RefInfo *items;
    size_t len, cap;
} RefInfos;

typedef struct FerCtx {
    GitRepo *repo;
    RefInfos refs;
    Str head_ref;
    int64_t now;
    StrMap up_cache;  // ref -> Str
    StrList keys;     // sort keys, primary first
} FerCtx;

static void fer_load(FerCtx *cx, RefInfo *ri) {
    if (ri->loaded) return;
    ri->loaded = true;
    Str data = STR_INIT;
    if (git_repo_read(cx->repo, &ri->oid, &ri->type, &data)) {
        if (ri->type == GIT_OBJ_COMMIT) ri->is_commit = git_parse_commit(S(&data), &ri->commit);
        else if (ri->type == GIT_OBJ_TAG) ri->is_tag = git_parse_tag(S(&data), &ri->tag);
    }
    str_free(&data);
}

static StrView fer_upstream_of(FerCtx *cx, StrView ref) {
    const Str *hit = (const Str *)strmap_get(&cx->up_cache, ref);
    if (hit) return S(hit);
    Str u = STR_INIT;
    git_repo_upstream_of(cx->repo, ref, &u);
    Str *slot = (Str *)strmap_put(&cx->up_cache, ref, NULL);
    *slot = u;
    return S(slot);
}

static const GitSignature *fer_date_of(FerCtx *cx, RefInfo *ri, bool committer) {
    fer_load(cx, ri);
    if (ri->is_commit) return committer ? &ri->commit.committer : &ri->commit.author;
    if (ri->is_tag && ri->tag.has_tagger && !committer) return &ri->tag.tagger;
    return NULL;
}

// Appends the value of atom `a` for `ri`.
static void fer_atom(FerCtx *cx, RefInfo *ri, StrView a, Str *out) {
    GitRepo *repo = cx->repo;
    StrView name = a, mod = SV_LIT("");
    const size_t colon = sv_find_char(a, ':', 0);
    if (colon != SV_NPOS) {
        name = sv_make(a.ptr, colon);
        mod = sv_tail(a, colon + 1);
    }
    if (eq(name, "refname")) {
        if (eq(mod, "short")) {
            Str s = STR_INIT;
            git_repo_shorten_ref(repo, S(&ri->name), &s);
            str_append(out, S(&s));
            str_free(&s);
            return;
        }
        if (starts(mod, "lstrip=") || starts(mod, "strip=")) {
            const int nstrip = to_int(sv_tail(mod, sv_find_char(mod, '=', 0) + 1));
            StrView s = S(&ri->name);
            for (int k = 0; k < nstrip; k++) {
                const size_t sl = sv_find_char(s, '/', 0);
                if (sl == SV_NPOS) return;
                s = sv_tail(s, sl + 1);
            }
            str_append(out, s);
            return;
        }
        str_append(out, S(&ri->name));
        return;
    }
    if (eq(name, "objectname")) {
        if (eq(mod, "short")) git_repo_abbrev(repo, out, &ri->oid, -1);
        else hex_of(out, &ri->oid);
        return;
    }
    if (eq(name, "objecttype")) {
        fer_load(cx, ri);
        str_append_cstr(out, git_type_name(ri->type));
        return;
    }
    if (eq(name, "HEAD")) {
        str_append_cstr(out, sv_eq(S(&ri->name), S(&cx->head_ref)) ? "*" : " ");
        return;
    }
    if (eq(name, "symref")) {
        GitOid o;
        Str sym = STR_INIT;
        git_repo_read_ref_raw(repo, S(&ri->name), &o, &sym);
        if (eq(mod, "short") && sym.len) {
            Str s = STR_INIT;
            git_repo_shorten_ref(repo, S(&sym), &s);
            str_append(out, S(&s));
            str_free(&s);
        } else {
            str_append(out, S(&sym));
        }
        str_free(&sym);
        return;
    }
    if (eq(name, "upstream")) {
        Str u = str_from(fer_upstream_of(cx, S(&ri->name)));
        if (u.len == 0) {
        } else if (mod.len == 0) {
            str_append(out, S(&u));
        } else if (eq(mod, "short")) {
            Str s = STR_INIT;
            git_repo_shorten_ref(repo, S(&u), &s);
            str_append(out, S(&s));
            str_free(&s);
        } else if (eq(mod, "track") || eq(mod, "trackshort") || eq(mod, "track,nobracket")) {
            GitOid uo, ho;
            memset(&ho, 0, sizeof ho);
            if (!git_repo_resolve(repo, S(&u), &uo, NULL)) {
                str_append_cstr(out, eq(mod, "trackshort") ? "" : (eq(mod, "track") ? "[gone]" : "gone"));
            } else {
                git_repo_resolve(repo, S(&ri->name), &ho, NULL);
                int ahead = 0, behind = 0;
                git_repo_ahead_behind(repo, &ho, &uo, &ahead, &behind);
                if (eq(mod, "trackshort")) {
                    str_append_cstr(out, ahead && behind ? "<>" : ahead ? ">" : behind ? "<" : "=");
                } else {
                    Str s = STR_INIT;
                    if (ahead && behind) str_appendf(&s, "ahead %d, behind %d", ahead, behind);
                    else if (ahead) str_appendf(&s, "ahead %d", ahead);
                    else if (behind) str_appendf(&s, "behind %d", behind);
                    if (s.len) {
                        if (eq(mod, "track")) str_appendf(out, "[%.*s]", SVF(s));
                        else str_append(out, S(&s));
                    }
                    str_free(&s);
                }
            }
        } else if (eq(mod, "remotename")) {
            const StrView br = starts(S(&ri->name), "refs/heads/") ? sv_tail(S(&ri->name), 11) : SV_LIT("");
            Str key = str_printf("branch.%.*s.remote", SVF(br));
            const Str *v = git_config_get(&repo->config, S(&key));
            if (v) str_append(out, S(v));
            str_free(&key);
        } else {
            str_append(out, S(&u));
        }
        str_free(&u);
        return;
    }
    if (eq(name, "committerdate") || eq(name, "authordate") || eq(name, "creatordate") || eq(name, "taggerdate")) {
        const bool committer = eq(name, "committerdate") || eq(name, "creatordate");
        const GitSignature *s = fer_date_of(cx, ri, committer);
        if (!s) {
            if (!eq(name, "creatordate")) return;
            s = fer_date_of(cx, ri, false);
            if (!s) return;
        }
        if (eq(mod, "relative")) git_format_date_relative(out, s->time, cx->now);
        else if (eq(mod, "short")) git_format_date_short(out, s->time, s->tz);
        else if (eq(mod, "iso") || eq(mod, "iso8601")) git_format_date_iso(out, s->time, s->tz);
        else if (eq(mod, "unix")) str_appendf(out, "%lld", (long long)s->time);
        else git_format_date_normal(out, s->time, s->tz);
        return;
    }
    if (eq(name, "subject") || eq(name, "contents:subject") || (eq(name, "contents") && eq(mod, "subject"))) {
        fer_load(cx, ri);
        if (ri->is_commit) git_commit_subject(out, S(&ri->commit.message));
        else if (ri->is_tag) git_commit_subject(out, S(&ri->tag.message));
        return;
    }
    if (eq(name, "body") || (eq(name, "contents") && eq(mod, "body"))) {
        fer_load(cx, ri);
        if (ri->is_commit) git_commit_body(out, S(&ri->commit.message));
        return;
    }
    if (eq(name, "authorname") || eq(name, "committername")) {
        fer_load(cx, ri);
        if (!ri->is_commit) return;
        str_append(out, eq(name, "authorname") ? S(&ri->commit.author.name) : S(&ri->commit.committer.name));
        return;
    }
    if (eq(name, "authoremail") || eq(name, "committeremail")) {
        fer_load(cx, ri);
        if (!ri->is_commit) return;
        str_appendf(out, "<%.*s>", SVF(eq(name, "authoremail") ? ri->commit.author.email : ri->commit.committer.email));
        return;
    }
}

static int64_t fer_sort_time(FerCtx *cx, RefInfo *ri, StrView k, bool committer) {
    const GitSignature *s = fer_date_of(cx, ri, committer);
    if (s) return s->time;
    if (eq(k, "creatordate")) {
        s = fer_date_of(cx, ri, false);
        if (s) return s->time;
    }
    return 0;
}

static int fer_cmp(const void *pa, const void *pb, void *ctx) {
    FerCtx *cx = (FerCtx *)ctx;
    RefInfo *x = &cx->refs.items[*(const size_t *)pa];
    RefInfo *y = &cx->refs.items[*(const size_t *)pb];
    for (size_t ki = 0; ki < cx->keys.len; ki++) {
        const StrView k0 = S(&cx->keys.items[ki]);
        const bool rev = k0.len && k0.ptr[0] == '-';
        const StrView k = rev ? sv_tail(k0, 1) : k0;
        int c = 0;
        if (eq(k, "refname")) {
            c = sv_cmp(S(&x->name), S(&y->name));
        } else if (eq(k, "committerdate") || eq(k, "authordate") || eq(k, "creatordate")) {
            const bool committer = !eq(k, "authordate");
            const int64_t tx = fer_sort_time(cx, x, k, committer);
            const int64_t ty = fer_sort_time(cx, y, k, committer);
            c = tx < ty ? -1 : (tx > ty ? 1 : 0);
        } else {
            Str ax = STR_INIT, ay = STR_INIT;
            fer_atom(cx, x, k, &ax);
            fer_atom(cx, y, k, &ay);
            c = sv_cmp(S(&ax), S(&ay));
            str_free(&ax);
            str_free(&ay);
        }
        if (c) return rev ? (c > 0 ? -1 : 1) : (c < 0 ? -1 : 1);
    }
    return sv_cmp(S(&x->name), S(&y->name));
}

static bool is_xdigit_c(char c) { return isxdigit((unsigned char)c) != 0; }

static int cmd_for_each_ref(GitRepo *repo, const StrView *args, size_t n, Str *out, Str *err) {
    StrView format = SV_LIT("%(objectname) %(objecttype)\t%(refname)");
    StrList sorts = STRLIST_INIT, patterns = STRLIST_INIT;
    long count = -1;
    for (size_t i = 0; i < n; i++) {
        const StrView a = args[i];
        if (starts(a, "--format=")) format = sv_tail(a, 9);
        else if (starts(a, "--sort=")) strlist_push(&sorts, sv_tail(a, 7));
        else if (starts(a, "--count=")) count = to_long(sv_tail(a, 8));
        else if (eq(a, "--")) continue;
        else if (a.len && a.ptr[0] != '-') strlist_push(&patterns, a);
    }
    FerCtx cx;
    memset(&cx, 0, sizeof cx);
    cx.repo = repo;
    strmap_init(&cx.up_cache, sizeof(Str));
    int rc = 0;
    {
        GitRefEntries all = {NULL, 0, 0};
        git_repo_list_refs(repo, SV_LIT("refs/"), &all);
        for (size_t k = 0; k < all.len; k++) {
            const GitRefEntry *r = &all.items[k];
            if (patterns.len) {
                bool m = false;
                for (size_t pi = 0; pi < patterns.len; pi++) {
                    StrView p = S(&patterns.items[pi]);
                    if (sv_find_any(p, "*?[", 0) != SV_NPOS) {
                        if (git_wild_match(p, S(&r->name), true, false)) m = true;
                        continue;
                    }
                    while (p.len && p.ptr[p.len - 1] == '/') p.len--;
                    const StrView rn = S(&r->name);
                    if (sv_eq(rn, p) || (rn.len > p.len && sv_starts_with(rn, p) && rn.ptr[p.len] == '/')) m = true;
                }
                if (!m) continue;
            }
            RefInfo ri;
            memset(&ri, 0, sizeof ri);
            ri.name = str_from(S(&r->name));
            ri.oid = r->oid;
            git_commit_init(&ri.commit);
            array_push(&cx.refs, ri);
        }
        git_ref_entries_free(&all);
    }
    git_repo_head_ref(repo, &cx.head_ref);
    cx.now = git_now_seconds();
    // Sorting: keys applied in order given; the last --sort is primary in git.
    if (sorts.len) {
        for (size_t k = sorts.len; k-- > 0;) strlist_push(&cx.keys, S(&sorts.items[k]));
        size_t *order = (size_t *)xmalloc((cx.refs.len + 1) * sizeof *order);
        for (size_t k = 0; k < cx.refs.len; k++) order[k] = k;
        sort_stable(order, cx.refs.len, sizeof *order, fer_cmp, &cx);
        RefInfo *sorted = (RefInfo *)xmalloc((cx.refs.len + 1) * sizeof *sorted);
        for (size_t k = 0; k < cx.refs.len; k++) sorted[k] = cx.refs.items[order[k]];
        if (cx.refs.len) memcpy(cx.refs.items, sorted, cx.refs.len * sizeof *sorted);
        free(sorted);
        free(order);
    }
    long shown = 0;
    Str line = STR_INIT;
    for (size_t k = 0; k < cx.refs.len; k++) {
        RefInfo *ri = &cx.refs.items[k];
        if (count >= 0 && shown >= count) break;
        str_clear(&line);
        for (size_t i = 0; i < format.len; i++) {
            if (format.ptr[i] == '%' && i + 1 < format.len && format.ptr[i + 1] == '(') {
                const size_t close = sv_find_char(format, ')', i);
                if (close == SV_NPOS) {
                    str_clear(err);
                    str_appendf(err, "fatal: malformed format string %.*s\n", SVF(format));
                    rc = 128;
                    goto done;
                }
                fer_atom(&cx, ri, sv_make(format.ptr + i + 2, close - i - 2), &line);
                i = close;
            } else if (format.ptr[i] == '%' && i + 1 < format.len && format.ptr[i + 1] == '%') {
                str_push(&line, '%');
                i++;
            } else if (format.ptr[i] == '%' && i + 2 < format.len && is_xdigit_c(format.ptr[i + 1]) &&
                       is_xdigit_c(format.ptr[i + 2])) {
                const char hex[3] = {format.ptr[i + 1], format.ptr[i + 2], '\0'};
                str_push(&line, (char)strtol(hex, NULL, 16));
                i += 2;
            } else {
                str_push(&line, format.ptr[i]);
            }
        }
        str_append(out, S(&line));
        str_push(out, '\n');
        shown++;
    }
done:
    str_free(&line);
    for (size_t k = 0; k < cx.refs.len; k++) {
        RefInfo *ri = &cx.refs.items[k];
        str_free(&ri->name);
        git_commit_free(&ri->commit);
        git_tag_free(&ri->tag);
    }
    array_free(&cx.refs);
    for (size_t k = 0; k < strmap_len(&cx.up_cache); k++) str_free((Str *)strmap_value_at(&cx.up_cache, k));
    strmap_free(&cx.up_cache);
    strlist_free(&cx.keys);
    str_free(&cx.head_ref);
    strlist_free(&sorts);
    strlist_free(&patterns);
    return rc;
}

// ------------------------------------------------------------ rev-parse

static void git_path(GitRepo *repo, StrView p, Str *out) {
    static const char *const kCommon[] = {"branches", "common", "config",   "hooks",     "info",    "logs",
                                          "lost-found", "objects", "packed-refs", "refs", "remotes", "rr-cache",
                                          "shallow", "worktrees", "modules", "description", NULL};
    const size_t slash = sv_find_char(p, '/', 0);
    const StrView top = slash == SV_NPOS ? p : sv_make(p.ptr, slash);
    bool common = in_list(top, kCommon);
    if (eq(p, "logs/HEAD") || starts(p, "logs/HEAD") || starts(p, "refs/bisect") || starts(p, "refs/worktree") ||
        starts(p, "logs/refs/bisect") || eq(p, "info/sparse-checkout"))
        common = false;
    str_append(out, common ? S(&repo->common_dir) : S(&repo->git_dir));
    str_push(out, '/');
    str_append(out, p);
}

static int cmd_rev_parse(GitRepo *repo, const StrView *args, size_t n, Str *out, Str *err) {
    bool abbrev_ref = false, verify = false, quiet = false, symbolic_full = false;
    int short_len = 0;
    for (size_t i = 0; i < n; i++) {
        const StrView a = args[i];
        if (eq(a, "--abbrev-ref")) abbrev_ref = true;
        else if (eq(a, "--verify")) verify = true;
        else if (eq(a, "-q") || eq(a, "--quiet")) quiet = true;
        else if (eq(a, "--symbolic-full-name")) symbolic_full = true;
        else if (eq(a, "--short")) short_len = -1;
        else if (starts(a, "--short=")) short_len = to_int(sv_tail(a, 8));
        else if (eq(a, "--show-toplevel")) {
            if (git_repo_is_bare(repo)) {
                str_append(err, SV_LIT("fatal: this operation must be run in a work tree\n"));
                return 128;
            }
            str_appendf(out, "%.*s\n", SVF(repo->work_tree));
        } else if (eq(a, "--show-prefix")) {
            str_appendf(out, "%.*s\n", SVF(repo->prefix));
        } else if (eq(a, "--git-dir") || eq(a, "--absolute-git-dir")) {
            str_appendf(out, "%.*s\n", SVF(repo->git_dir));
        } else if (eq(a, "--git-common-dir")) {
            str_appendf(out, "%.*s\n", SVF(repo->common_dir));
        } else if (eq(a, "--is-inside-work-tree")) {
            str_append_cstr(out, git_repo_is_bare(repo) ? "false\n" : "true\n");
        } else if (eq(a, "--is-bare-repository")) {
            str_append_cstr(out, git_repo_is_bare(repo) ? "true\n" : "false\n");
        } else if (eq(a, "--git-path")) {
            if (i + 1 >= n) {
                str_append(err, SV_LIT("fatal: --git-path requires an argument\n"));
                return 128;
            }
            git_path(repo, args[++i], out);
            str_push(out, '\n');
        } else if (eq(a, "--")) {
            continue;
        } else {
            if (abbrev_ref || symbolic_full) {
                Str ref = STR_INIT;
                git_repo_dwim_ref(repo, a, &ref);
                if (eq(a, "HEAD") || eq(a, "@")) {
                    git_repo_head_ref(repo, &ref);
                    if (ref.len == 0) str_set(&ref, SV_LIT("HEAD"));
                }
                const size_t at = sv_find(a, SV_LIT("@{"), 0);
                if (at != SV_NPOS) {
                    const StrView sel = substr_clamped(a, at + 2, a.len - at - 3);
                    const StrView b = sv_make(a.ptr, at);
                    Str full = STR_INIT;
                    if (b.len == 0 || eq(b, "HEAD")) git_repo_head_ref(repo, &full);
                    else git_repo_dwim_ref(repo, b, &full);
                    if (eq(sel, "u") || eq(sel, "upstream")) git_repo_upstream_of(repo, S(&full), &ref);
                    str_free(&full);
                }
                if (ref.len == 0) {
                    if (!quiet)
                        str_appendf(err,
                                    "fatal: ambiguous argument '%.*s': unknown revision or path not in the working "
                                    "tree.\n",
                                    SVF(a));
                    str_free(&ref);
                    return 128;
                }
                if (abbrev_ref) {
                    if (eq(S(&ref), "HEAD")) {
                        str_append(out, SV_LIT("HEAD"));
                    } else {
                        Str s = STR_INIT;
                        git_repo_shorten_ref(repo, S(&ref), &s);
                        str_append(out, S(&s));
                        str_free(&s);
                    }
                    str_push(out, '\n');
                } else {
                    str_appendf(out, "%.*s\n", SVF(ref));
                }
                str_free(&ref);
                continue;
            }
            GitOid o;
            Str e = STR_INIT;
            if (!git_repo_rev_parse(repo, a, &o, &e)) {
                if (verify) {
                    if (!quiet) str_append(err, SV_LIT("fatal: Needed a single revision\n"));
                } else {
                    if (e.len == 0) str_appendf(err, "fatal: bad revision '%.*s'", SVF(a));
                    else str_append(err, S(&e));
                    str_push(err, '\n');
                }
                str_free(&e);
                return 128;
            }
            str_free(&e);
            if (short_len) git_repo_abbrev(repo, out, &o, short_len > 0 ? short_len : -1);
            else hex_of(out, &o);
            str_push(out, '\n');
        }
    }
    return 0;
}

// ------------------------------------------------------------ small plumbing

static int cmd_hash_object(GitRepo *repo, const StrView *args, size_t n, Str *out, Str *err) {
    bool write = false;
    GitObjType type = GIT_OBJ_BLOB;
    for (size_t i = 0; i < n; i++) {
        const StrView a = args[i];
        if (eq(a, "-w")) {
            write = true;
        } else if (eq(a, "-t") && i + 1 < n) {
            type = git_type_from_name(args[++i]);
        } else if (eq(a, "--")) {
            continue;
        } else {
            Str data = STR_INIT;
            Str base = git_join_path(S(&repo->work_tree), S(&repo->prefix));
            Str path = git_absolute_path(a, S(&base));
            const bool read = git_read_file(str_cstr(&path), &data);
            str_free(&base);
            str_free(&path);
            if (!read) {
                str_appendf(err, "fatal: could not open '%.*s' for reading: No such file or directory\n", SVF(a));
                str_free(&data);
                return 128;
            }
            GitOid o;
            if (write) {
                if (!git_repo_write(repo, type, S(&data), &o, err)) {
                    str_free(&data);
                    return 128;
                }
            } else {
                o = git_hash_object(type, S(&data));
            }
            str_free(&data);
            hex_of(out, &o);
            str_push(out, '\n');
        }
    }
    return 0;
}

static int cmd_cat_file(GitRepo *repo, const StrView *args, size_t n, Str *out, Str *err) {
    StrView mode = SV_LIT(""), spec = SV_LIT("");
    for (size_t i = 0; i < n; i++) {
        const StrView a = args[i];
        if (eq(a, "-t") || eq(a, "-s") || eq(a, "-e") || eq(a, "-p")) {
            mode = a;
        } else if (a.len && a.ptr[0] != '-') {
            if (mode.len == 0 && git_type_from_name(a) != GIT_OBJ_NONE && spec.len == 0) mode = a;
            else spec = a;
        }
    }
    GitOid o;
    if (!git_repo_rev_parse(repo, spec, &o, err)) {
        if (eq(mode, "-e")) return 1;
        str_clear(err);
        str_appendf(err, "fatal: Not a valid object name %.*s\n", SVF(spec));
        return 128;
    }
    GitObjType t;
    Str data = STR_INIT;
    if (!git_repo_read(repo, &o, &t, &data)) {
        str_free(&data);
        if (eq(mode, "-e")) return 1;
        str_clear(err);
        str_appendf(err, "fatal: Not a valid object name %.*s\n", SVF(spec));
        return 128;
    }
    if (eq(mode, "-e")) {
    } else if (eq(mode, "-t")) {
        str_appendf(out, "%s\n", git_type_name(t));
    } else if (eq(mode, "-s")) {
        str_appendf(out, "%zu\n", data.len);
    } else if (eq(mode, "-p") && t == GIT_OBJ_TREE) {
        GitTreeEntries ents = {NULL, 0, 0};
        git_parse_tree(S(&data), &ents);
        for (size_t k = 0; k < ents.len; k++) {
            const GitTreeEntry *e = &ents.items[k];
            const char *tn = git_tree_entry_is_tree(e) ? "tree" : ((e->mode & 0170000) == 0160000 ? "commit" : "blob");
            mode6(out, e->mode);
            str_appendf(out, " %s ", tn);
            hex_of(out, &e->oid);
            str_appendf(out, "\t%.*s\n", SVF(e->name));
        }
        git_tree_entries_free(&ents);
    } else {
        str_append(out, S(&data));
    }
    str_free(&data);
    return 0;
}

// ------------------------------------------------------------ dispatch helpers

static int run_cli(const StrView *argv, size_t argc, const char *cwd, Str *out, Str *err) {
    const bool has_git = argc && (eq(argv[0], "git") || ends(argv[0], "/git"));
    StrView *full = (StrView *)xmalloc((argc + 1) * sizeof *full);
    size_t n = 0;
    if (!has_git) full[n++] = SV_LIT("git");
    for (size_t i = 0; i < argc; i++) full[n++] = argv[i];
    const int code = git_run_process(full, n, cwd, NULL, 0, out, err, NULL);
    free(full);
    if (code == -1) {
        str_append(err, SV_LIT("error: this operation needs the git command-line tool, which could not be run\n"));
        return 128;
    }
    return code;
}

bool git_is_supported(const StrView *argv, size_t argc) {
    GArgv a;
    parse_globals(argv, argc, &a);
    bool ok = a.ok && in_list(a.cmd, kCommands);
    StrView sub = SV_LIT("");
    size_t start = 0;
    if (ok && (eq(a.cmd, "stash") || eq(a.cmd, "worktree"))) {
        if (a.nargs == 0) {
            sub = eq(a.cmd, "stash") ? SV_LIT("push") : SV_LIT("");
        } else if (ch0(a.args[0]) != '-') {
            sub = a.args[0];
            start = 1;
        } else if (eq(a.cmd, "stash")) {
            sub = SV_LIT("push");
        }
        if (eq(a.cmd, "worktree") && sub.len == 0) ok = false;
        static const char *const kStash[] = {"push", "save", "list", "show", "apply", "pop", "drop", NULL};
        static const char *const kWt[] = {"add", "list", "remove", "prune", NULL};
        if (ok && eq(a.cmd, "stash") && !in_list(sub, kStash)) ok = false;
        if (ok && eq(a.cmd, "worktree") && !in_list(sub, kWt)) ok = false;
    }
    bool after_dd = false;
    for (size_t i = start; ok && i < a.nargs; i++) {
        const StrView s = a.args[i];
        if (after_dd) continue;
        if (eq(s, "--")) {
            after_dd = true;
            continue;
        }
        if (s.len > 1 && s.ptr[0] == '-') {
            if (!option_known(a.cmd, s, sub)) {
                ok = false;
                break;
            }
            // options that take a separate value
            const StrView c = a.cmd;
            if (((eq(c, "log") || eq(c, "show")) && eq(s, "-n")) ||
                (eq(c, "commit") && (eq(s, "-F") || eq(s, "--file") || eq(s, "-m") || eq(s, "--message"))) ||
                (eq(c, "checkout") && eq(s, "-b")) || (eq(c, "stash") && (eq(s, "-m") || eq(s, "--message"))) ||
                (eq(c, "worktree") && eq(s, "-b")) || (eq(c, "rev-parse") && eq(s, "--git-path")) ||
                (eq(c, "hash-object") && eq(s, "-t")))
                i++;
        }
    }
    // log/show with a path limit is not in-house yet.
    if (ok && eq(a.cmd, "log") && after_dd) {
        size_t dd = 0;
        while (dd < a.nargs && !eq(a.args[dd], "--")) dd++;
        if (dd + 1 < a.nargs) ok = false;
    }
    if (ok && eq(a.cmd, "hash-object"))
        for (size_t i = 0; i < a.nargs; i++)
            if (eq(a.args[i], "--stdin")) ok = false;
    strlist_free(&a.globals_cwd);
    return ok;
}

// Paths after "--" (and plain words) for the path-taking commands; returns
// whether a "--" was seen.
static bool split_args(const StrView *args, size_t n, size_t from, StrList *opts, StrList *words) {
    bool after = false;
    for (size_t i = from; i < n; i++) {
        if (after) {
            strlist_push(words, args[i]);
            continue;
        }
        if (eq(args[i], "--")) {
            after = true;
            continue;
        }
        if (args[i].len > 1 && args[i].ptr[0] == '-') strlist_push(opts, args[i]);
        else strlist_push(words, args[i]);
    }
    return after;
}

static bool has_any(const StrList *v, const char *const *list) {
    for (; *list; list++)
        for (size_t i = 0; i < v->len; i++)
            if (eq(S(&v->items[i]), *list)) return true;
    return false;
}
#define HAS(v, ...) has_any((v), (const char *const[]){__VA_ARGS__, NULL})

static size_t find_dd(const StrView *args, size_t n) {
    size_t i = 0;
    while (i < n && !eq(args[i], "--")) i++;
    return i;
}

static void list_from(StrList *out, const StrView *args, size_t from, size_t to) {
    for (size_t i = from; i < to; i++) strlist_push(out, args[i]);
}

static int dispatch_ops(GitRepo *r, const StrView *args, size_t n, StrView cmd, GitOut *o, bool *need_cli) {
    int code = 0;
    StrList opts = STRLIST_INIT, words = STRLIST_INIT, paths = STRLIST_INIT;
    if (eq(cmd, "add")) {
        split_args(args, n, 0, &opts, &words);
        bool all = HAS(&opts, "-A", "--all");
        if (HAS(&opts, "-u", "--update")) all = true;  // -u: tracked files only (as the C++: same as -A)
        code = git_op_add(r, all, &words, HAS(&opts, "-f", "--force"), o);
    } else if (eq(cmd, "rm")) {
        split_args(args, n, 0, &opts, &words);
        code = git_op_rm(r, HAS(&opts, "--cached"), HAS(&opts, "-r"), HAS(&opts, "-f", "--force"), &words, o);
    } else if (eq(cmd, "reset")) {
        const bool dd = split_args(args, n, 0, &opts, &words);
        StrView rev = SV_LIT("");
        if (dd) {
            // reset [rev] -- paths
            const size_t pos = find_dd(args, n);
            for (size_t i = 0; i < pos; i++)
                if (ch0(args[i]) != '-') rev = args[i];
            list_from(&paths, args, pos + 1, n);
        } else if (words.len) {
            GitOid tmp;
            if (git_repo_rev_parse(r, S(&words.items[0]), &tmp, NULL)) {
                rev = S(&words.items[0]);
                for (size_t i = 1; i < words.len; i++) strlist_push(&paths, S(&words.items[i]));
            } else {
                for (size_t i = 0; i < words.len; i++) strlist_push(&paths, S(&words.items[i]));
            }
        }
        code = git_op_reset(r, rev, &paths, HAS(&opts, "--hard"), o);
    } else if (eq(cmd, "clean")) {
        split_args(args, n, 0, &opts, &words);
        int force_count = 0;
        bool dirs = false, dry = false;
        for (size_t k = 0; k < opts.len; k++) {
            const StrView op = S(&opts.items[k]);
            if (eq(op, "--force")) force_count++;
            else if (eq(op, "--dry-run")) dry = true;
            else if (op.ptr[0] == '-' && op.ptr[1] != '-')
                for (size_t c = 1; c < op.len; c++) {
                    if (op.ptr[c] == 'f') force_count++;
                    else if (op.ptr[c] == 'd') dirs = true;
                    else if (op.ptr[c] == 'n') dry = true;
                }
        }
        code = git_op_clean(r, force_count > 0, dirs, dry, force_count, &words, o);
    } else if (eq(cmd, "commit")) {
        GitCommitOptions co;
        git_commit_options_init(&co);
        for (size_t i = 0; i < n; i++) {
            const StrView s = args[i];
            if ((eq(s, "-F") || eq(s, "--file")) && i + 1 < n) {
                str_set(&co.message_file, args[++i]);
            } else if (starts(s, "--file=")) {
                str_set(&co.message_file, sv_tail(s, 7));
            } else if ((eq(s, "-m") || eq(s, "--message")) && i + 1 < n) {
                if (co.have_message) str_push(&co.message, '\n');
                str_append(&co.message, args[++i]);
                if (co.message.len && co.message.ptr[co.message.len - 1] != '\n') str_push(&co.message, '\n');
                co.have_message = true;
            } else if (starts(s, "--message=")) {
                str_append(&co.message, sv_tail(s, 10));
                str_push(&co.message, '\n');
                co.have_message = true;
            } else if (starts(s, "--cleanup=")) {
                str_set(&co.cleanup, sv_tail(s, 10));
            } else if (eq(s, "--amend")) {
                co.amend = true;
            } else if (eq(s, "--allow-empty")) {
                co.allow_empty = true;
            } else if (eq(s, "--no-verify") || eq(s, "-n")) {
                co.no_verify = true;
            } else if (eq(s, "-a") || eq(s, "--all")) {
                co.all = true;
            }
        }
        if (co.amend && !co.have_message && co.message_file.len == 0) {
            bool no_edit = false;
            for (size_t i = 0; i < n; i++)
                if (eq(args[i], "--no-edit")) no_edit = true;
            if (no_edit) {
                GitOid head;
                GitCommit hc;
                git_commit_init(&hc);
                if (git_repo_resolve(r, SV_LIT("HEAD"), &head, NULL) && git_repo_read_commit(r, &head, &hc)) {
                    str_set(&co.message, S(&hc.message));
                    co.have_message = true;
                }
                git_commit_free(&hc);
            }
        }
        code = git_op_commit(r, &co, o);
        git_commit_options_free(&co);
    } else if (eq(cmd, "branch")) {
        split_args(args, n, 0, &opts, &words);
        if (HAS(&opts, "-D", "-d", "--delete")) {
            const bool force = HAS(&opts, "-D", "-f", "--force");
            if (!force) {
                // -d: refuse unless merged into HEAD (or its upstream).
                StrList ok = STRLIST_INIT;
                for (size_t k = 0; k < words.len; k++) {
                    const StrView nm = S(&words.items[k]);
                    Str ref = str_printf("refs/heads/%.*s", SVF(nm));
                    GitOid b, h;
                    const bool unmerged = git_repo_resolve(r, S(&ref), &b, NULL) &&
                                          git_repo_resolve(r, SV_LIT("HEAD"), &h, NULL) &&
                                          !git_repo_is_ancestor(r, &b, &h);
                    str_free(&ref);
                    if (unmerged) {
                        str_appendf(&o->err,
                                    "error: the branch '%.*s' is not fully merged\nhint: If you are sure you want to "
                                    "delete it, run 'git branch -D %.*s'\n",
                                    SVF(nm), SVF(nm));
                        code = 1;
                        continue;
                    }
                    strlist_push(&ok, nm);
                }
                const int c2 = git_op_branch_delete(r, &ok, false, o);
                if (c2) code = c2;
                strlist_free(&ok);
            } else {
                code = git_op_branch_delete(r, &words, true, o);
            }
        } else if (words.len == 0 || HAS(&opts, "--list")) {
            Str head = STR_INIT;
            git_repo_head_ref(r, &head);
            GitRefEntries refs = {NULL, 0, 0};
            git_repo_list_refs(r, SV_LIT("refs/heads/"), &refs);
            for (size_t k = 0; k < refs.len; k++) {
                const StrView nm = S(&refs.items[k].name);
                str_appendf(&o->out, "%s%.*s\n", sv_eq(nm, S(&head)) ? "* " : "  ", SVF(sv_tail(nm, 11)));
            }
            git_ref_entries_free(&refs);
            str_free(&head);
        } else {
            code = git_op_branch_create(r, S(&words.items[0]), words.len > 1 ? S(&words.items[1]) : SV_LIT(""),
                                        HAS(&opts, "-f", "--force"), o);
        }
    } else if (eq(cmd, "checkout")) {
        const bool dd = split_args(args, n, 0, &opts, &words);
        const size_t dd_pos = find_dd(args, n);
        if (HAS(&opts, "-b")) {
            // checkout -b <name> [<start>]
            StrView name = SV_LIT(""), start = SV_LIT("");
            for (size_t i = 0; i < n; i++) {
                if (eq(args[i], "-b") && i + 1 < n) name = args[++i];
                else if (ch0(args[i]) != '-' && name.len && start.len == 0) start = args[i];
            }
            code = git_op_checkout_new_branch(r, name, start, o);
        } else if (dd) {
            StrView tree_ish = SV_LIT("");
            for (size_t i = 0; i < dd_pos; i++)
                if (ch0(args[i]) != '-') tree_ish = args[i];
            list_from(&paths, args, dd_pos + 1, n);
            code = git_op_checkout_paths(r, tree_ish, &paths, o);
        } else if (words.len == 1) {
            code = git_op_checkout(r, S(&words.items[0]), HAS(&opts, "--detach"), o);
        } else if (words.len > 1) {
            for (size_t i = 1; i < words.len; i++) strlist_push(&paths, S(&words.items[i]));
            code = git_op_checkout_paths(r, S(&words.items[0]), &paths, o);
        } else {
            str_append(&o->err, SV_LIT("fatal: you must specify a branch to checkout\n"));
            code = 128;
        }
    } else if (eq(cmd, "merge")) {
        split_args(args, n, 0, &opts, &words);
        if (words.len != 1) *need_cli = true;
        else code = git_op_merge_fast_forward(r, S(&words.items[0]), HAS(&opts, "--ff-only"), o, need_cli);
    } else if (eq(cmd, "stash")) {
        StrView sub = SV_LIT("push");
        size_t from = 0;
        if (n && ch0(args[0]) != '-') {
            sub = args[0];
            from = 1;
        }
        split_args(args, n, from, &opts, &words);
        if (eq(sub, "push") || eq(sub, "save")) {
            Str msg = STR_INIT;
            for (size_t i = from; i < n; i++)
                if ((eq(args[i], "-m") || eq(args[i], "--message")) && i + 1 < n) str_set(&msg, args[++i]);
            if (eq(sub, "save") && words.len) {
                for (size_t k = 0; k < words.len; k++) {
                    if (msg.len) str_push(&msg, ' ');
                    str_append(&msg, S(&words.items[k]));
                }
            } else if (words.len) {
                *need_cli = true;  // pathspec-limited stash
            }
            if (!*need_cli) code = git_op_stash_push(r, HAS(&opts, "-u", "--include-untracked"), S(&msg), o);
            str_free(&msg);
        } else if (eq(sub, "list")) {
            StrView fmt = SV_LIT("");
            for (size_t k = 0; k < opts.len; k++)
                if (starts(S(&opts.items[k]), "--format=")) fmt = sv_tail(S(&opts.items[k]), 9);
            code = git_op_stash_list(r, fmt, o);
        } else if (eq(sub, "show")) {
            const bool patch = HAS(&opts, "-p", "--patch");
            const bool stat = HAS(&opts, "--stat");
            code = git_op_stash_show(r, words.len ? S(&words.items[0]) : SV_LIT(""), patch, stat || !patch, o);
        } else if (eq(sub, "apply") || eq(sub, "pop")) {
            code = git_op_stash_apply(r, words.len ? S(&words.items[0]) : SV_LIT(""), eq(sub, "pop"), o, need_cli);
        } else if (eq(sub, "drop")) {
            code = git_op_stash_drop(r, words.len ? S(&words.items[0]) : SV_LIT(""), o);
        }
    } else if (eq(cmd, "worktree")) {
        const StrView sub = n ? args[0] : SV_LIT("");
        split_args(args, n, 1, &opts, &words);
        if (eq(sub, "add")) {
            StrView new_branch = SV_LIT("");
            StrList pos = STRLIST_INIT;
            for (size_t i = 1; i < n; i++) {
                if (eq(args[i], "-b") && i + 1 < n) new_branch = args[++i];
                else if (eq(args[i], "--")) continue;
                else if (ch0(args[i]) != '-') strlist_push(&pos, args[i]);
            }
            if (pos.len == 0) {
                str_append(&o->err, SV_LIT("usage: git worktree add [<options>] <path> [<commit-ish>]\n"));
                code = 129;
            } else {
                code = git_op_worktree_add(r, S(&pos.items[0]), pos.len > 1 ? S(&pos.items[1]) : SV_LIT(""), new_branch,
                                           HAS(&opts, "--detach"), HAS(&opts, "-f", "--force"), o);
            }
            strlist_free(&pos);
        } else if (eq(sub, "list")) {
            code = git_op_worktree_list(r, HAS(&opts, "--porcelain"), o);
        } else if (eq(sub, "remove")) {
            int force = 0;
            for (size_t k = 0; k < opts.len; k++)
                if (eq(S(&opts.items[k]), "-f") || eq(S(&opts.items[k]), "--force")) force++;
            if (words.len == 0) {
                str_append(&o->err, SV_LIT("usage: git worktree remove [<options>] <worktree>\n"));
                code = 129;
            } else {
                code = git_op_worktree_remove(r, S(&words.items[0]), force, o);
            }
        } else if (eq(sub, "prune")) {
            code = git_op_worktree_prune(r, o);
        }
    }
    strlist_free(&opts);
    strlist_free(&words);
    strlist_free(&paths);
    return code;
}

int git_run_command(const StrView *argv, size_t argc, const char *cwd_in, Str *out, Str *err, const GitCancel *cancel) {
    if (!git_is_supported(argv, argc)) return -2;
    GArgv a;
    parse_globals(argv, argc, &a);
    const StrView cwd0 = (cwd_in && *cwd_in) ? sv_from_cstr(cwd_in) : SV_LIT(".");
    Str cwd = str_from(cwd0);
    for (size_t i = 0; i < a.globals_cwd.len; i++) {
        Str real = git_real_path(S(&cwd));
        Str next = git_absolute_path(S(&a.globals_cwd.items[i]), S(&real));
        str_free(&real);
        str_free(&cwd);
        cwd = next;
    }
    strlist_free(&a.globals_cwd);
    Str derr = STR_INIT;
    GitRepo *r = git_repo_discover(S(&cwd), &derr);
    str_free(&cwd);
    if (!r) {
        str_append(err, S(&derr));
        str_push(err, '\n');
        str_free(&derr);
        return 128;
    }
    str_free(&derr);
    const StrView *args = a.args;
    const size_t n = a.nargs;
    const StrView cmd = a.cmd;
    int code = 0;
    if (eq(cmd, "status")) {
        if (git_repo_is_bare(r)) {
            str_append(err, SV_LIT("fatal: this operation must be run in a work tree\n"));
            code = 128;
        } else {
            code = cmd_status(r, args, n, out, err, cancel);
        }
    } else if (eq(cmd, "log")) {
        code = cmd_log(r, args, n, out, err);
    } else if (eq(cmd, "show")) {
        code = cmd_show(r, args, n, out, err);
    } else if (eq(cmd, "diff")) {
        code = cmd_diff(r, args, n, out, err);
    } else if (eq(cmd, "for-each-ref")) {
        code = cmd_for_each_ref(r, args, n, out, err);
    } else if (eq(cmd, "rev-parse")) {
        code = cmd_rev_parse(r, args, n, out, err);
    } else if (eq(cmd, "hash-object")) {
        code = cmd_hash_object(r, args, n, out, err);
    } else if (eq(cmd, "cat-file")) {
        code = cmd_cat_file(r, args, n, out, err);
    } else {
        // (The C++ evaluated worktree_required() first, so a bare repo got
        // the message even for branch/worktree -- which then went on.)
        bool bare_msg = false;
        if (git_repo_is_bare(r)) {
            str_append(err, SV_LIT("fatal: this operation must be run in a work tree\n"));
            bare_msg = true;
        }
        if (bare_msg && !eq(cmd, "branch") && !eq(cmd, "worktree")) {
            code = 128;
        } else {
            GitOut o = {STR_INIT, STR_INIT};
            bool need_cli = false;
            code = dispatch_ops(r, args, n, cmd, &o, &need_cli);
            if (need_cli) {
                // Not (yet) in-house: non-fast-forward merge, conflicting stash
                // apply, pathspec stash. Run the real git for these.
                code = run_cli(argv, argc, (cwd_in && *cwd_in) ? cwd_in : ".", out, err);
            } else {
                str_append(out, S(&o.out));
                str_append(err, S(&o.err));
            }
            str_free(&o.out);
            str_free(&o.err);
        }
    }
    git_repo_free(r);
    return code;
}
