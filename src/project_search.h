#ifndef MEP_PROJECT_SEARCH_H
#define MEP_PROJECT_SEARCH_H

// A builtin stand-in for ripgrep: project-wide file listing and grep,
// in-process, for machines with no `rg` on PATH. Every project search mep
// ships (live grep, find files, the todo scan, the winbar's directory
// picker) is written against `rg`'s argv and output format, and without
// the binary each one used to fail outright -- live grep, with no
// fallback at all, simply never showed a result. mep.job_start routes an
// `rg` argv it can parse here instead (lua_bind_job.c's l_job_start), so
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

#endif  // MEP_PROJECT_SEARCH_H
