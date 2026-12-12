#ifndef MEP_PROJECT_SEARCH_H
#define MEP_PROJECT_SEARCH_H

// A builtin stand-in for ripgrep: project-wide file listing and grep,
// in-process, for machines with no `rg` on PATH. Every project search mep
// ships (live grep, find files, the todo scan, the winbar's directory
// picker) is written against `rg`'s argv and output format, and without
// the binary each one used to fail outright -- live grep, with no
// fallback at all, simply never showed a result. mep.job_start routes an
// `rg` argv it can parse here instead (lua_env.cpp's l_job_start), so
// callers keep one code path and get the real rg whenever it is installed.
//
// What it reproduces is the subset those callers (and a typical user
// config) depend on, with rg's own defaults:
//   - the walk skips hidden entries (unless --hidden), never follows
//     directory symlinks, always skips .git, and honors .gitignore (inside
//     a git repository, from the repo root down), .git/info/exclude, the
//     global ~/.config/git/ignore, and .ignore/.rgignore, with gitignore's
//     glob rules (anchoring, trailing-slash dirs, **, negation);
//   - binary files (a NUL in the first 64KB) are skipped by grep;
//   - output is rg's --no-heading shape: `path`, `path:text` or
//     `path:line:text`, with paths spelled relative to how they were given
//     (`.` gives `./src/x`, no path gives `src/x`).
// The pattern is matched with mep's own regex engine (regex.h), which
// covers the ECMAScript/PCRE-ish syntax people actually type into a grep
// prompt; a pattern with no metacharacters takes a plain substring path.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RgOptions {
    Str pattern;
    bool files_only;     // --files
    bool hidden;         // --hidden / -.
    bool no_ignore;      // --no-ignore
    bool ignore_case;    // -i
    bool smart_case;     // -S
    bool fixed_strings;  // -F
    bool line_number;    // -n
    bool with_filename;  // -H/-I; rg's own default, except for a lone file argument
    bool with_filename_set;
    // --glob values: "!x" excludes, "x" whitelists files. A glob with no
    // '/' matches an entry's name at any depth, like rg's.
    StrList globs;
    StrList paths;  // empty: the cwd, printed without a prefix
    int max_depth;  // --max-depth/-d: entries deeper than this are skipped (-1: no limit)
} RgOptions;

void rg_options_init(RgOptions *o);
void rg_options_free(RgOptions *o);

/**
 * @brief Parses a ripgrep argv (argv[0] == "rg") into `*out` (replaced).
 * @return False for any flag outside the supported subset (the caller then spawns the real binary, unchanged).
 */
bool rg_parse_args(const StrView *argv, size_t argc, RgOptions *out);

typedef void (*RgEmitFn)(void *ctx, StrView line);
typedef bool (*RgCancelledFn)(void *ctx);

/**
 * @brief Runs a search, emitting one rg-shaped output line at a time.
 * @param cwd Directory relative paths (and the default path) resolve against ("" for the process's).
 * @param cancelled Polled throughout (may be NULL); the search returns early once it is true.
 * @return rg's exit status: 0 something matched, 1 nothing did, 2 error (e.g. a bad pattern).
 */
int rg_run(const RgOptions *opts, const char *cwd, RgEmitFn emit, RgCancelledFn cancelled, void *ctx);

/**
 * @brief Literals at least one of which every match of `pattern` must contain (one per top-level
 * alternative) -- the substring prefilter rg_run puts in front of the regex. Appended to `out`; none
 * when the pattern guarantees none.
 */
void rg_prefilter_literals(StrView pattern, StrList *out);

/**
 * @brief Matches a gitignore-style glob against a '/'-separated path (`*` and `?` stop at '/', `**`
 * crosses it, `[...]` classes, `\` escapes). True if the whole path matches.
 */
bool rg_glob_match(StrView glob, StrView path);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace mep_search {

struct Options {
    std::string pattern;
    bool files_only = false;     // --files
    bool hidden = false;         // --hidden / -.
    bool no_ignore = false;      // --no-ignore
    bool ignore_case = false;    // -i
    bool smart_case = false;     // -S
    bool fixed_strings = false;  // -F
    bool line_number = false;    // -n
    bool with_filename = true;   // -H/-I; rg's own default, except for a lone file argument
    bool with_filename_set = false;
    // --glob values: "!x" excludes, "x" whitelists files. A glob with no
    // '/' matches an entry's name at any depth, like rg's.
    std::vector<std::string> globs;
    std::vector<std::string> paths;  // empty: the cwd, printed without a prefix
    int max_depth = -1;              // --max-depth/-d: entries deeper than this are skipped (-1: no limit)
};

inline std::optional<Options> ParseRgArgs(const std::vector<std::string> &argv) {
    const std::vector<StrView> v = mepc::views(argv);
    RgOptions c;
    rg_options_init(&c);
    std::optional<Options> out;
    if (rg_parse_args(v.data(), v.size(), &c)) {
        Options o;
        o.pattern = mepc::to_std(c.pattern);
        o.files_only = c.files_only;
        o.hidden = c.hidden;
        o.no_ignore = c.no_ignore;
        o.ignore_case = c.ignore_case;
        o.smart_case = c.smart_case;
        o.fixed_strings = c.fixed_strings;
        o.line_number = c.line_number;
        o.with_filename = c.with_filename;
        o.with_filename_set = c.with_filename_set;
        o.globs = mepc::to_std(c.globs);
        o.paths = mepc::to_std(c.paths);
        o.max_depth = c.max_depth;
        out = std::move(o);
    }
    rg_options_free(&c);
    return out;
}

inline int Run(const Options &opts, const std::string &cwd, const std::function<void(const std::string &)> &emit,
               const std::atomic<bool> &cancelled) {
    RgOptions c;
    rg_options_init(&c);
    str_set(&c.pattern, mepc::sv(opts.pattern));
    c.files_only = opts.files_only;
    c.hidden = opts.hidden;
    c.no_ignore = opts.no_ignore;
    c.ignore_case = opts.ignore_case;
    c.smart_case = opts.smart_case;
    c.fixed_strings = opts.fixed_strings;
    c.line_number = opts.line_number;
    c.with_filename = opts.with_filename;
    c.with_filename_set = opts.with_filename_set;
    for (const std::string &g : opts.globs) strlist_push(&c.globs, mepc::sv(g));
    for (const std::string &p : opts.paths) strlist_push(&c.paths, mepc::sv(p));
    c.max_depth = opts.max_depth;
    struct Ctx {
        const std::function<void(const std::string &)> *emit;
        const std::atomic<bool> *cancelled;
    } ctx = {&emit, &cancelled};
    const int rc = rg_run(
        &c, cwd.c_str(), [](void *x, StrView line) { (*static_cast<Ctx *>(x)->emit)(mepc::to_std(line)); },
        [](void *x) { return static_cast<Ctx *>(x)->cancelled->load(); }, &ctx);
    rg_options_free(&c);
    return rc;
}

inline std::vector<std::string> PrefilterLiterals(const std::string &pattern) {
    StrList l = STRLIST_INIT;
    rg_prefilter_literals(mepc::sv(pattern), &l);
    std::vector<std::string> out = mepc::to_std(l);
    strlist_free(&l);
    return out;
}

inline bool GlobMatch(const std::string &glob, const std::string &path) {
    return rg_glob_match(mepc::sv(glob), mepc::sv(path));
}

}  // namespace mep_search
#endif

#endif  // MEP_PROJECT_SEARCH_H
