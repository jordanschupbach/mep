#ifndef MEP_GIT_UTIL_H
#define MEP_GIT_UTIL_H

// Small filesystem/string helpers shared by the mep::git sources.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

/** @brief Replaces `*out` with the file's bytes; false for a directory or an unreadable file. */
bool git_read_file(const char *path, Str *out);
bool git_write_file(const char *path, StrView data, bool exec);
// Writes `<path>.lock` then renames it over `path` (git's lockfile dance).
// Fails if the lock already exists (another git process holds it).
// If `expected` is given, compare the current contents under the lock.
bool git_write_file_atomic(const char *path, StrView data, Str *err, const StrView *expected);
bool git_file_exists(const char *path);  // lstat
bool git_is_directory(const char *path);  // stat
bool git_make_dirs(const char *path);
bool git_remove_file(const char *path);  // a file or an empty directory
// Removes `path` (file or directory tree). Never follows symlinks.
bool git_remove_all(const char *path);
// Removes now-empty parent directories of `path` up to (not including) `stop`.
void git_remove_empty_parents(StrView path, StrView stop);
Str git_dir_name(StrView path);
Str git_base_name(StrView path);
Str git_join_path(StrView a, StrView b);
Str git_absolute_path(StrView path, StrView base);
Str git_real_path(StrView path);
Str git_normalize_path(StrView path);  // collapses ., .., //
StrView git_trim(StrView s);

typedef enum GitDirKind { GIT_DIRENT_UNKNOWN, GIT_DIRENT_FILE, GIT_DIRENT_DIR, GIT_DIRENT_LINK, GIT_DIRENT_OTHER } GitDirKind;
typedef struct GitDirEntry {
    Str name;
    GitDirKind kind;
} GitDirEntry;
typedef struct GitDirEntries {
    GitDirEntry *items;
    size_t len, cap;
} GitDirEntries;
void git_dir_entries_free(GitDirEntries *e);
/** @brief Replaces `*out` with the directory's entries (no "." / ".."), in readdir order. */
bool git_list_dir(const char *path, GitDirEntries *out);

// git's wildmatch(): `*`/`?` stop at '/' when `pathname`, `**` crosses
// directories, [...] classes (incl. [:alpha:]), backslash escapes.
bool git_wild_match(StrView pattern, StrView text, bool pathname, bool icase);
// git's quote_c_style (core.quotePath on): "..." with C escapes and octal
// for control/non-ASCII bytes, or the path unchanged when nothing needs it.
// Appended to `out`.
void git_quote_path(Str *out, StrView path, bool quote_non_ascii, bool quote_space);
int64_t git_now_seconds(void);
int git_local_tz_minutes(int64_t t);

#endif  // MEP_GIT_UTIL_H
