#ifndef MEP_BASE_FS_H
#define MEP_BASE_FS_H

// Files and paths (C_MIGRATION_PLAN.md Stage 1): what std::filesystem and
// std::ifstream/ofstream-of-a-whole-file were. Paths are UTF-8 on every
// platform (on Windows they are converted to UTF-16 for the W APIs, as
// std::filesystem::u8path did). Functions that can fail return false and
// leave errno describing why; the path_* helpers are pure string work and
// never touch the disk.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Replaces `*out` with the whole file. False if it cannot be opened or read. */
bool fs_read_file(const char *path, Str *out);
/** @brief Read at most limit bytes into out. An oversized file fails with EFBIG. */
bool fs_read_file_limit(const char *path, Str *out, size_t limit);
/** @brief Creates or truncates `path` and writes `data`. */
bool fs_write_file(const char *path, StrView data);
/** @brief Appends `data` to `path`, creating it if needed. */
bool fs_append_file(const char *path, StrView data);

typedef enum FsKind { FS_NONE, FS_FILE, FS_DIR, FS_SYMLINK, FS_OTHER } FsKind;
/** @brief What `path` is; with `follow` false a symlink reports itself (lstat) rather than its target. FS_NONE if absent. */
FsKind fs_kind(const char *path, bool follow);
bool fs_exists(const char *path);
bool fs_is_dir(const char *path);
bool fs_is_file(const char *path);
/** @brief Size in bytes of a regular file. */
bool fs_file_size(const char *path, uint64_t *size);
/** @brief Seeks `f` to absolute byte `offset`; 64-bit safe where `fseek`'s `long` is not (Windows). */
bool fs_seek(FILE *f, uint64_t offset);
/** @brief Seeks `f` to its end and stores that position (its size) in `*size`; 64-bit safe. */
bool fs_seek_end(FILE *f, uint64_t *size);
/** @brief Last modification time, nanoseconds since the Unix epoch. */
bool fs_mtime_ns(const char *path, int64_t *ns);

/** @brief Creates one directory. False if it already exists or its parent is missing. */
bool fs_mkdir(const char *path);
/** @brief Creates `path` and any missing parents; true if it exists as a directory afterwards. */
bool fs_mkdir_p(const char *path);
/** @brief Removes a file or an empty directory. */
bool fs_remove(const char *path);
/** @brief Removes `path` and, for a directory, everything under it (symlinks are removed, not followed). */
bool fs_remove_all(const char *path);
/** @brief Renames, replacing an existing `to` (atomically where the platform can). */
bool fs_rename(const char *from, const char *to);
bool fs_copy_file(const char *from, const char *to);

/** @brief Appends the names in directory `path` (not "." or "..") to `names`, sorted bytewise. */
bool fs_list_dir(const char *path, StrList *names);
/** @brief As fs_list_dir, reading at most limit entries before sorting them. */
bool fs_list_dir_limit(const char *path, StrList *names, size_t limit);
/** @brief Appends up to limit directory entries in the filesystem iterator's order. */
bool fs_list_dir_native_order(const char *path, StrList *names, size_t limit);

/**
 * @brief std::filesystem::weakly_canonical: the longest leading part of `path` that exists, made
 * canonical (fs_realpath), then the rest appended and the whole lexically normalised ("." dropped,
 * ".." folded). False when the existing part cannot be resolved.
 */
bool fs_weakly_canonical(const char *path, Str *out);
/** @brief std::filesystem's lexically_normal, '/'-separated: "." gone, "name/.." folded, "" -> ".". In place. */
void path_lexically_normal(Str *path);
/** @brief Fills `buf` from the OS's entropy source (/dev/urandom, BCryptGenRandom); false if unavailable. */
bool os_random_bytes(void *buf, size_t len);
/** @brief The current working directory. */
bool fs_cwd(Str *out);
#ifdef _WIN32
/** Resolves drive-relative and rooted Windows paths without following links. */
bool fs_windows_full_path(const char *path, Str *out);
#endif
/** @brief The canonical absolute path (symlinks resolved); `path` must exist. */
bool fs_realpath(const char *path, Str *out);
/** @brief A directory for temporary files (TMPDIR/TEMP, else /tmp). */
void fs_temp_dir(Str *out);
/** @brief The user's home directory (HOME/USERPROFILE), or false. */
bool fs_home_dir(Str *out);

/** @brief True for "/x", and on Windows "C:\x", "C:/x" and "\\server\x". */
bool path_is_absolute(StrView path);
/** @brief The last component ("c" of "a/b/c", "" of "a/b/"). Both separators count on Windows. */
StrView path_basename(StrView path);
/** @brief Everything before the last separator ("a/b" of "a/b/c", "" of "c", "/" of "/c"). */
StrView path_dirname(StrView path);
/** @brief Splits a path into its filesystem parent and final filename, borrowing from path. */
void path_split_parent(StrView path, StrView *parent, StrView *filename);
/** @brief The extension without its dot, as is ("Md" of "x.Md"); "" if none or a dotfile. */
StrView path_extension(StrView path);
/** @brief path_extension, ASCII-lowercased. (Not path_util.h's LowerExt, which looks for the last dot anywhere in the path.) */
Str path_extension_lower(StrView path);
/** @brief `a` and `b` joined by one '/', unless `b` is absolute (then just `b`). */
Str path_join(StrView a, StrView b);

#ifdef __cplusplus
}
#endif

#endif  // MEP_BASE_FS_H
