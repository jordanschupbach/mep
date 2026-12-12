#ifndef MEP_GIT_LOG_H
#define MEP_GIT_LOG_H

// Internal: revision walking, pretty formats, decorations and the
// `--graph` renderer (a port of git's graph.c state machine).

#include <stdbool.h>
#include <stdint.h>

#include "base/str.h"
#include "git/git.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GitLogFormat {
    GIT_LOG_FORMAT_USER,
    GIT_LOG_FORMAT_ONELINE,
    GIT_LOG_FORMAT_MEDIUM,
    GIT_LOG_FORMAT_SHORT,
    GIT_LOG_FORMAT_FULL
} GitLogFormat;

typedef enum GitLogDate {
    GIT_LOG_DATE_DEFAULT,
    GIT_LOG_DATE_SHORT,
    GIT_LOG_DATE_RELATIVE,
    GIT_LOG_DATE_ISO,
    GIT_LOG_DATE_ISO_STRICT,
    GIT_LOG_DATE_UNIX,
    GIT_LOG_DATE_RAW
} GitLogDate;

typedef struct GitLogOptions {
    StrList revs;  // start points; empty = HEAD
    bool all;
    long max_count;  // -1: no limit
    bool graph;
    bool color;
    bool topo;
    bool first_parent;
    GitLogFormat format;  // default Medium
    Str user_format;      // for GIT_LOG_FORMAT_USER
    bool tformat;         // terminator (vs separator) semantics; default true
    GitLogDate date;
    int decorate;    // -1 auto (off: not a tty), 0 no, 1 short
    Str reflog_ref;  // non-empty: walk this ref's reflog (-g)
    bool reflog_walk;
    bool patch, stat;
    bool no_walk;  // git show
    bool abbrev_commit;
    bool combined_merges;  // git show: merges get a --cc diff (log -p shows none)
} GitLogOptions;
void git_log_options_init(GitLogOptions *o);
void git_log_options_free(GitLogOptions *o);

// Runs `git log` / `git show` style output into `out` (appended). Returns 0,
// or 128 with `err` set (bad revision etc.).
int git_run_log(GitRepo *repo, const GitLogOptions *opts, Str *out, Str *err);

void git_relative_date(Str *out, int64_t t);  // appends

#ifdef __cplusplus
}
#endif

#endif
