#ifndef MEP_GIT_UTIL_H
#define MEP_GIT_UTIL_H

// Small filesystem/string helpers shared by the mep::git sources.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <string_view>

#include "base/cxx_shim.h"

namespace mep::git {
inline bool ReadFile(const std::string &path, std::string &out) {
    Str s = STR_INIT;
    const bool ok = git_read_file(path.c_str(), &s);
    if (ok) out = mepc::to_std(s);
    str_free(&s);
    return ok;
}
inline bool WriteFile(const std::string &path, std::string_view data, bool exec = false) {
    return git_write_file(path.c_str(), mepc::sv(data), exec);
}
inline bool WriteFileAtomic(const std::string &path, std::string_view data, std::string *err,
                            const std::string_view *expected = nullptr) {
    Str e = STR_INIT;
    StrView ex{};
    if (expected) ex = mepc::sv(*expected);
    const bool ok = git_write_file_atomic(path.c_str(), mepc::sv(data), &e, expected ? &ex : nullptr);
    if (!ok && err) *err = mepc::to_std(e);
    str_free(&e);
    return ok;
}
inline bool FileExists(const std::string &path) { return git_file_exists(path.c_str()); }
inline bool IsDirectory(const std::string &path) { return git_is_directory(path.c_str()); }
inline bool MakeDirs(const std::string &path) { return git_make_dirs(path.c_str()); }
inline bool RemoveFile(const std::string &path) { return git_remove_file(path.c_str()); }
inline bool RemoveAll(const std::string &path) { return git_remove_all(path.c_str()); }
inline std::string DirName(const std::string &path) {
    Str s = git_dir_name(mepc::sv(path));
    return mepc::take_std(s);
}
inline std::string BaseName(const std::string &path) {
    Str s = git_base_name(mepc::sv(path));
    return mepc::take_std(s);
}
inline std::string JoinPath(const std::string &a, const std::string &b) {
    Str s = git_join_path(mepc::sv(a), mepc::sv(b));
    return mepc::take_std(s);
}
inline std::string RealPath(const std::string &path) {
    Str s = git_real_path(mepc::sv(path));
    return mepc::take_std(s);
}
inline std::string NormalizePath(const std::string &path) {
    Str s = git_normalize_path(mepc::sv(path));
    return mepc::take_std(s);
}
inline std::string Trim(std::string_view s) { return mepc::to_std(git_trim(mepc::sv(s))); }
inline bool WildMatch(std::string_view pattern, std::string_view text, bool pathname = true, bool icase = false) {
    return git_wild_match(mepc::sv(pattern), mepc::sv(text), pathname, icase);
}
inline std::string QuotePath(std::string_view path, bool quote_non_ascii = true, bool quote_space = false) {
    Str s = STR_INIT;
    git_quote_path(&s, mepc::sv(path), quote_non_ascii, quote_space);
    return mepc::take_std(s);
}
}  // namespace mep::git
#endif

#endif  // MEP_GIT_UTIL_H
