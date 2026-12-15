// mep.list_dir, mep.is_image_path, the mep.fs_* primitives behind the file
// tree's create/rename/delete/copy keys and a mepml block's file= capture,
// and mep.getcwd/mep.chdir. Each reproduces what the std::filesystem call
// it replaced did with libstdc++ (std::error_code overloads), including
// what counts as success: create_directory on an existing directory,
// remove_all on a missing path, copy's recursive/copy_symlinks rules.

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L  // readlink, symlink, fchmod, opendir
#endif
#if !defined(_WIN32) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE  // d_type, DT_*
#endif

#include "lua_bind_fs.h"

#include "base/fs.h"
#include "base/sort.h"
#include "base/str.h"
#include "editor_bridge.h"
#include "image_doc.h"
#include "lua_env.h"

#include "lauxlib.h"
#include "lua.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__EMSCRIPTEN__)
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif
#endif

// --- mep.list_dir --------------------------------------------------------------

typedef struct FsDirEntry {
    Str name;
    bool is_dir;
    double mtime;
} FsDirEntry;

typedef ARRAY(FsDirEntry) FsDirEntries;

static void fs_dir_entries_free(void *payload) {
    FsDirEntries *list = (FsDirEntries *)payload;
    for (size_t i = 0; i < list->len; i++) str_free(&list->items[i].name);
    array_free(list);
}

static void list_dir_add(void *ctx, StrView name, bool is_dir, double mtime) {
    FsDirEntries *list = (FsDirEntries *)ctx;
    FsDirEntry e = {str_from(name), is_dir, mtime};
    array_push(list, e);
}

// Directories first, then by name (std::string's ordering).
static int list_dir_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const FsDirEntry *x = (const FsDirEntry *)a, *y = (const FsDirEntry *)b;
    if (x->is_dir != y->is_dir) return x->is_dir ? -1 : 1;
    return sv_cmp(str_view(&x->name), str_view(&y->name));
}

// mep.list_dir(path) -> array of {name=, is_dir=, mtime=}, directories first
// then files, both alphabetical (Phase 15 file tree). Editor::ListDirectory
// handles native vs. wasm (routed through the `just run-wasm` loopback bridge,
// same as :e/:w/:source -- empty when there's no bridge, e.g. a bare
// browser tab) so this is just the Lua table conversion. `mtime` (native
// builds only, always 0 under wasm) is an opaque comparable number, not a
// real timestamp -- see DirEntry::mtime's own comment (editor.h).
/**
 * @brief Implements mep.list_dir(path): lists a directory's entries, directories first then alphabetically.
 * @param L Lua state; arg 1 is the directory path.
 * @return Number of values pushed (1: the array of {name=, is_dir=, mtime=} entries).
 */
int l_list_dir(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    lua_settop(L, 1);
    // A Lua-owned box: a memory error while building the table leaks nothing.
    FsDirEntries *list = (FsDirEntries *)lua_env_box_new(L, sizeof(FsDirEntries), fs_dir_entries_free);
    editor_list_directory_entries(lua_env_editor(L), sv_from_cstr(path), list_dir_add, list);
    sort_stable(list->items, list->len, sizeof(FsDirEntry), list_dir_cmp, NULL);
    lua_createtable(L, 0, 0);
    for (size_t i = 0; i < list->len; i++) {
        lua_createtable(L, 0, 0);
        lua_pushstring(L, str_cstr(&list->items[i].name));
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, list->items[i].is_dir);
        lua_setfield(L, -2, "is_dir");
        lua_pushnumber(L, list->items[i].mtime);
        lua_setfield(L, -2, "mtime");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

// mep.is_image_path(path): thin wrapper around the native IsImagePath
// (image_doc.h/cpp, the extension check Editor::LoadFile's own IsImagePath
// branch uses) so Lua callers can filter a mep.list_dir listing down to
// images without re-duplicating the extension list -- kBuiltinFileTree's
// image-viewer toggle is the first caller.
/**
 * @brief Implements mep.is_image_path(path): checks whether a path's extension is a
 * recognized image format.
 * @param L Lua state; arg 1 is the path (only its extension is examined).
 * @return Number of values pushed (1: true/false).
 */
int l_is_image_path(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    lua_pushboolean(L, image_is_viewer_path(sv_from_cstr(path)));
    return 1;
}

// --- Platform helpers ----------------------------------------------------------------

#if !defined(__EMSCRIPTEN__)

#ifdef _WIN32
static wchar_t *fs_widen(const char *s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc((size_t)n * sizeof(wchar_t));
    if (w && MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}
#endif

// std::filesystem::file_time_type's tick count for a modification time in
// nanoseconds since the Unix epoch: libstdc++'s file clock counts
// nanoseconds from 2174-01-01, MSVC's 100 ns units from 1601, libc++'s
// nanoseconds from 1970. Only ever compared with another such value.
static long long fs_file_clock_ticks(int64_t ns) {
#if defined(_WIN32)
    return (long long)(ns / 100) + 116444736000000000LL;
#elif defined(__APPLE__) || defined(_LIBCPP_VERSION)
    return (long long)ns;
#else
    return (long long)ns - 6437664000LL * 1000000000LL;
#endif
}

// std::filesystem::create_directory: also true when `path` is already a directory.
static bool fs_create_directory(const char *path) {
    if (fs_mkdir(path)) return true;
    const int err = errno;
    return err == EEXIST && fs_is_dir(path);
}

// std::filesystem::remove_all(path, ec) succeeded: nothing at `path` is
// fine; children go depth first in the directory's own order and the
// first failure stops the walk (what libstdc++'s iterator-driven erase does).
static bool fs_remove_tree(const char *path, bool top) {
#ifdef _WIN32
    (void)top;
    if (fs_kind(path, false) == FS_NONE) return true;
    return fs_remove_all(path);
#else
    struct stat st;
    if (lstat(path, &st) != 0) return top && errno == ENOENT;
    if (S_ISDIR(st.st_mode)) {
        StrList names = STRLIST_INIT;
        if (!fs_list_dir_native_order(path, &names, SIZE_MAX)) {
            strlist_free(&names);
            return false;
        }
        bool ok = true;
        for (size_t i = 0; i < names.len && ok; i++) {
            Str child = path_join(sv_from_cstr(path), str_view(&names.items[i]));
            ok = fs_remove_tree(str_cstr(&child), false);
            str_free(&child);
        }
        strlist_free(&names);
        if (!ok) return false;
    }
    return remove(path) == 0 || errno == ENOENT;
#endif
}

// `dir` / `name` as std::filesystem::path's operator/ joins a relative name.
static Str fs_path_append(StrView dir, StrView name) {
    Str out = str_from(dir);
#ifdef _WIN32
    const bool sep = dir.len > 0 && (dir.ptr[dir.len - 1] == '/' || dir.ptr[dir.len - 1] == '\\');
#else
    const bool sep = dir.len > 0 && dir.ptr[dir.len - 1] == '/';
#endif
    if (dir.len > 0 && !sep) str_push(&out, '/');
    str_append(&out, name);
    return out;
}

#ifndef _WIN32
// std::filesystem::copy_file's body (libstdc++ do_copy_file, no options):
// `to` must not exist; the copy gets `from`'s permission bits.
static bool fs_copy_regular(const char *from, const char *to, const struct stat *from_st) {
    struct stat to_st;
    if (stat(to, &to_st) == 0) return false;  // exists: a directory or another file -- both errors
    if (errno != ENOENT && errno != ENOTDIR) return false;
    const int in = open(from, O_RDONLY);
    if (in == -1) return false;
    const int out = open(to, O_WRONLY | O_CREAT | O_EXCL, S_IWUSR);
    if (out == -1) {
        close(in);
        return false;
    }
    bool ok = fchmod(out, from_st->st_mode) == 0;
    char buf[65536];
    while (ok) {
        const ssize_t n = read(in, buf, sizeof buf);
        if (n < 0) ok = false;
        if (n <= 0) break;
        for (ssize_t off = 0; ok && off < n;) {
            const ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w <= 0) ok = false;
            else off += w;
        }
    }
    if (close(out) != 0) ok = false;
    close(in);
    return ok;
}

// std::filesystem::copy(from, to, recursive | copy_symlinks, ec) succeeded.
static bool fs_copy_tree(const char *from, const char *to) {
    struct stat f, t;
    if (lstat(from, &f) != 0) return false;
    bool t_exists = true;
    if (stat(to, &t) != 0) {
        if (errno != ENOENT && errno != ENOTDIR) return false;
        t_exists = false;
    }
    const bool f_other = !S_ISREG(f.st_mode) && !S_ISDIR(f.st_mode) && !S_ISLNK(f.st_mode);
    const bool t_other = t_exists && !S_ISREG(t.st_mode) && !S_ISDIR(t.st_mode) && !S_ISLNK(t.st_mode);
    if (t_exists && !f_other && !t_other && t.st_dev == f.st_dev && t.st_ino == f.st_ino) return false;
    if (f_other || t_other) return false;
    if (S_ISDIR(f.st_mode) && t_exists && S_ISREG(t.st_mode)) return false;
    if (S_ISLNK(f.st_mode)) {
        if (t_exists) return false;
        Str target = STR_INIT;
        size_t cap = 256;
        for (;;) {
            str_reserve(&target, cap);
            const ssize_t n = readlink(from, target.ptr, cap);
            if (n < 0) {
                str_free(&target);
                return false;
            }
            if ((size_t)n < cap) {
                target.len = (size_t)n;
                target.ptr[n] = '\0';
                break;
            }
            cap *= 2;
        }
        const bool ok = symlink(str_cstr(&target), to) == 0;
        str_free(&target);
        return ok;
    }
    if (S_ISREG(f.st_mode)) {
        if (t_exists && S_ISDIR(t.st_mode)) {
            const StrView src = sv_from_cstr(from);
            Str dest = fs_path_append(sv_from_cstr(to), path_basename(src));
            const bool ok = fs_copy_regular(from, str_cstr(&dest), &f);
            str_free(&dest);
            return ok;
        }
        return fs_copy_regular(from, to, &f);
    }
    // A directory: create `to` with `from`'s permissions, then each entry.
    if (!t_exists) {
        struct stat attrs;
        if (stat(from, &attrs) != 0) return false;
        if (mkdir(to, attrs.st_mode) != 0) {
            const int err = errno;
            if (err != EEXIST || !fs_is_dir(to)) return false;
            return true;  // (std::filesystem returns here without copying anything)
        }
    }
    DIR *d = opendir(from);
    if (!d) return false;
    bool ok = true;
    struct dirent *e;
    while (ok && (e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        Str src = fs_path_append(sv_from_cstr(from), sv_from_cstr(e->d_name));
        Str dst = fs_path_append(sv_from_cstr(to), sv_from_cstr(e->d_name));
        ok = fs_copy_tree(str_cstr(&src), str_cstr(&dst));
        str_free(&src);
        str_free(&dst);
    }
    closedir(d);
    return ok;
}
#else
// Windows: files and directories (recursively); a symlink is copied as what it points to.
static bool fs_copy_tree(const char *from, const char *to) {
    const FsKind f = fs_kind(from, true);
    const FsKind t = fs_kind(to, true);
    if (f == FS_FILE) {
        if (t == FS_DIR) {
            Str dest = fs_path_append(sv_from_cstr(to), path_basename(sv_from_cstr(from)));
            const bool ok = fs_kind(str_cstr(&dest), true) == FS_NONE && fs_copy_file(from, str_cstr(&dest));
            str_free(&dest);
            return ok;
        }
        return t == FS_NONE && fs_copy_file(from, to);
    }
    if (f != FS_DIR || t == FS_FILE) return false;
    if (t == FS_NONE && !fs_mkdir(to)) return false;
    StrList names = STRLIST_INIT;
    bool ok = fs_list_dir_native_order(from, &names, SIZE_MAX);
    for (size_t i = 0; ok && i < names.len; i++) {
        Str src = fs_path_append(sv_from_cstr(from), str_view(&names.items[i]));
        Str dst = fs_path_append(sv_from_cstr(to), str_view(&names.items[i]));
        ok = fs_copy_tree(str_cstr(&src), str_cstr(&dst));
        str_free(&src);
        str_free(&dst);
    }
    strlist_free(&names);
    return ok;
}
#endif

#endif  // !__EMSCRIPTEN__

// --- The fs_* primitives -------------------------------------------------------

// Filesystem write primitives for the file tree's create/rename/delete
// keybindings (Phase 15) -- native-only, same as list_dir/persist.h.
/**
 * @brief Implements mep.fs_mkdir(path): creates a directory (native builds only).
 * @param L Lua state; arg 1 is the directory path.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_mkdir(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    lua_pushboolean(L, fs_create_directory(path));
#else
    (void)path;
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_mkdirp(path): creates a directory and every missing parent (native builds only).
 * @param L Lua state; arg 1 is the directory path.
 * @return Number of values pushed (1: true when the directory exists afterwards, false on error or under wasm).
 */
int l_fs_mkdirp(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    // create_directories reports "created nothing" for a directory that
    // was already there, which is a success for a `:mkdirp yes` caller.
    lua_pushboolean(L, path[0] != '\0' && (fs_mkdir_p(path) || fs_is_dir(path)));
#else
    (void)path;
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_exists(path): reports whether a file or directory exists at `path`.
 * @param L Lua state; arg 1 is the path to test.
 * @return Number of values pushed (1: true if something exists at that path, false otherwise or under wasm).
 */
int l_fs_exists(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    lua_pushboolean(L, fs_exists(path));
#else
    (void)path;
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_mtime(path): the last modification time of a file or directory.
 * @param L Lua state; arg 1 is the path.
 * @return Number of values pushed (1: the time as an integer in file-clock ticks -- only for
 * comparing with another fs_mtime of the same path -- or nil when nothing is there or under wasm).
 */
int l_fs_mtime(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    int64_t ns = 0;
    if (fs_mtime_ns(path, &ns)) {
        lua_pushinteger(L, (lua_Integer)fs_file_clock_ticks(ns));
        return 1;
    }
#else
    (void)path;
#endif
    lua_pushnil(L);
    return 1;
}

/**
 * @brief Implements mep.fs_chmod(path, mode): sets a file's permission bits (native builds only).
 * @param L Lua state; arg 1 is the file path, arg 2 the mode as an integer (already octal-decoded).
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_chmod(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    const lua_Integer mode = luaL_checkinteger(L, 2);
#if !defined(__EMSCRIPTEN__)
#ifdef _WIN32
    // (std::filesystem on Windows: only the read-only attribute, set when no write bit is.)
    bool ok = false;
    wchar_t *w = fs_widen(path);
    if (w) {
        const DWORD attrs = GetFileAttributesW(w);
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            const DWORD want = (mode & 0222) ? (attrs & ~(DWORD)FILE_ATTRIBUTE_READONLY)
                                             : (attrs | (DWORD)FILE_ATTRIBUTE_READONLY);
            ok = want == attrs || SetFileAttributesW(w, want) != 0;
        }
        free(w);
    }
    lua_pushboolean(L, ok);
#else
    lua_pushboolean(L, chmod(path, (mode_t)(mode & 07777)) == 0);
#endif
#else
    (void)path;
    (void)mode;
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_create_file(path): creates an empty file if it doesn't already exist (native builds only).
 * @param L Lua state; arg 1 is the file path.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_create_file(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    bool ok = false;
#if !defined(__EMSCRIPTEN__)
    FILE *f = fopen(path, "ab");
    if (f) {
        ok = true;
        fclose(f);
    }
#else
    (void)path;
#endif
    lua_pushboolean(L, ok);
    return 1;
}

/**
 * @brief Implements mep.fs_rename(from, to): renames/moves a file or directory (native builds only), retargeting any open buffers under `from`.
 * @param L Lua state; arg 1 is the source path, arg 2 the destination path.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_rename(lua_State *L) {
    const char *from = luaL_checkstring(L, 1);
    const char *to = luaL_checkstring(L, 2);
#if !defined(__EMSCRIPTEN__)
    const bool ok = fs_rename(from, to);
    if (ok) editor_retarget_buffers_for_renamed_path(lua_env_editor(L), from, to);
    lua_pushboolean(L, ok);
#else
    (void)from;
    (void)to;
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_delete(path): recursively deletes a file or directory (native builds only), closing any open buffers under it.
 * @param L Lua state; arg 1 is the path to delete.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_delete(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
    const bool ok = fs_remove_tree(path, true);  // ("" is nothing there: true)
    if (ok) editor_close_buffers_for_removed_path(lua_env_editor(L), path);
    lua_pushboolean(L, ok);
#else
    (void)path;
    lua_pushboolean(L, false);
#endif
    return 1;
}

/**
 * @brief Implements mep.fs_copy(from, to): recursively copies a file or directory (native builds only).
 * @param L Lua state; arg 1 is the source path, arg 2 the destination path.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_fs_copy(lua_State *L) {
    const char *from = luaL_checkstring(L, 1);
    const char *to = luaL_checkstring(L, 2);
#if !defined(__EMSCRIPTEN__)
    lua_pushboolean(L, fs_copy_tree(from, to));
#else
    (void)from;
    (void)to;
    lua_pushboolean(L, false);
#endif
    return 1;
}

// --- mep.fs_image_stamps -----------------------------------------------------------

#if !defined(__EMSCRIPTEN__)
enum { kImageStampsMaxEntries = 20000 };

typedef struct ImageStampWalk {
    lua_State *L;  // the result table on top
    int max_depth;
    int seen;
    bool stop;  // an error other than permission denied ends the walk
} ImageStampWalk;

// path::extension() of a file name, ASCII-lowercased into buf; "" if none.
static void image_stamp_ext(const char *name, char *buf, size_t cap) {
    buf[0] = '\0';
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return;
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || strlen(dot) >= cap) return;
    size_t i = 0;
    for (; dot[i]; i++) {
        const char c = dot[i];
        buf[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
    }
    buf[i] = '\0';
}

static bool image_stamp_wanted(const char *name) {
    // (Pictures, and the videos a block's file= may ask for.)
    static const char *const kExts[] = {".png", ".svg", ".jpg", ".jpeg", ".gif", ".bmp", ".webp", ".pdf",
                                        ".mp4", ".m4v", ".mov", ".webm", ".mkv", ".avi", ".ogv"};
    char ext[16];
    image_stamp_ext(name, ext, sizeof ext);
    for (size_t i = 0; i < sizeof kExts / sizeof kExts[0]; i++)
        if (strcmp(ext, kExts[i]) == 0) return true;
    return false;
}

static bool image_stamp_skip_dir(const char *name, int depth, int max_depth) {
    static const char *const kSkip[] = {"node_modules", "_deps", "target", "__pycache__", "CMakeFiles"};
    if (name[0] == '\0' || name[0] == '.' || depth >= max_depth) return true;
    for (size_t i = 0; i < sizeof kSkip / sizeof kSkip[0]; i++)
        if (strcmp(name, kSkip[i]) == 0) return true;
    return false;
}

static void image_stamp_add(ImageStampWalk *w, const char *rel, int64_t mtime_ns, uint64_t size) {
    lua_State *L = w->L;
    const long long mtime = fs_file_clock_ticks(mtime_ns);
    lua_createtable(L, 0, 0);
    lua_pushfstring(L, "%I:%I", (lua_Integer)mtime, (lua_Integer)size);
    lua_setfield(L, -2, "stamp");
    lua_pushinteger(L, (lua_Integer)mtime);
    lua_setfield(L, -2, "mtime");
    lua_setfield(L, -2, rel);
}

#ifndef _WIN32
// One directory of the walk, depth first in readdir order, as
// recursive_directory_iterator(dir, skip_permission_denied) visits it.
static void image_stamp_walk(ImageStampWalk *w, const char *dir, const char *rel_dir, int depth) {
    DIR *d = opendir(dir);
    if (!d) {
        if (errno != EACCES) w->stop = true;
        return;
    }
    struct dirent *e;
    while (!w->stop && w->seen < kImageStampsMaxEntries) {
        errno = 0;
        e = readdir(d);
        if (!e) {
            if (errno != 0) w->stop = true;
            break;
        }
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        w->seen++;
        Str path = fs_path_append(sv_from_cstr(dir), sv_from_cstr(e->d_name));
        Str rel = rel_dir[0] ? fs_path_append(sv_from_cstr(rel_dir), sv_from_cstr(e->d_name))
                             : str_from_cstr(e->d_name);
        // The entry's type from readdir, else (unknown or a symlink) from (l)stat.
        bool is_link = e->d_type == DT_LNK, real_dir = e->d_type == DT_DIR;
        bool is_dir = real_dir, is_reg = e->d_type == DT_REG;
        struct stat st;
        bool have_st = false;
        if (e->d_type == DT_UNKNOWN) {
            struct stat lst;
            if (lstat(str_cstr(&path), &lst) == 0) {
                is_link = S_ISLNK(lst.st_mode);
                real_dir = is_dir = S_ISDIR(lst.st_mode);
                is_reg = S_ISREG(lst.st_mode);
            }
        }
        if (is_link) {
            have_st = stat(str_cstr(&path), &st) == 0;
            is_dir = have_st && S_ISDIR(st.st_mode);
            is_reg = have_st && S_ISREG(st.st_mode);
        }
        if (is_dir) {
            if (real_dir && !image_stamp_skip_dir(e->d_name, depth, w->max_depth))
                image_stamp_walk(w, str_cstr(&path), str_cstr(&rel), depth + 1);
        } else if (is_reg && image_stamp_wanted(e->d_name)) {
            if (have_st || stat(str_cstr(&path), &st) == 0) {
#if defined(__APPLE__)
                const int64_t ns = (int64_t)st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
                const int64_t ns = (int64_t)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
#endif
                image_stamp_add(w, str_cstr(&rel), ns, (uint64_t)st.st_size);
            }
        }
        str_free(&path);
        str_free(&rel);
    }
    closedir(d);
}
#else
static void image_stamp_walk(ImageStampWalk *w, const char *dir, const char *rel_dir, int depth) {
    StrList names = STRLIST_INIT;
    if (!fs_list_dir_native_order(dir, &names, SIZE_MAX)) {
        strlist_free(&names);
        return;
    }
    for (size_t i = 0; i < names.len && !w->stop && w->seen < kImageStampsMaxEntries; i++) {
        w->seen++;
        const char *name = str_cstr(&names.items[i]);
        Str path = fs_path_append(sv_from_cstr(dir), sv_from_cstr(name));
        Str rel = rel_dir[0] ? fs_path_append(sv_from_cstr(rel_dir), sv_from_cstr(name)) : str_from_cstr(name);
        const FsKind kind = fs_kind(str_cstr(&path), true);
        if (kind == FS_DIR) {
            if (fs_kind(str_cstr(&path), false) == FS_DIR && !image_stamp_skip_dir(name, depth, w->max_depth))
                image_stamp_walk(w, str_cstr(&path), str_cstr(&rel), depth + 1);
        } else if (kind == FS_FILE && image_stamp_wanted(name)) {
            int64_t ns = 0;
            uint64_t size = 0;
            if (fs_mtime_ns(str_cstr(&path), &ns) && fs_file_size(str_cstr(&path), &size))
                image_stamp_add(w, str_cstr(&rel), ns, size);
        }
        str_free(&path);
        str_free(&rel);
    }
    strlist_free(&names);
}
#endif
#endif  // !__EMSCRIPTEN__

// mep.fs_image_stamps(dir[, max_depth]): the picture files under `dir`, each with what
// changes when it is written, so a caller can snapshot them before running
// a program and see afterwards which pictures it drew -- whatever language
// it is in and wherever under `dir` it chose to save them (a mepml block's
// file= capture). Hidden and build-tool directories are skipped and the
// walk is bounded (max_depth 6 by default; 0 is `dir` alone, no
// subdirectories), so a document in a large tree costs little.
/**
 * @brief Implements mep.fs_image_stamps(dir): lists the image files under a directory with their write stamps.
 * @param L Lua state; arg 1 is the directory to walk, optional arg 2 how many directory levels to descend.
 * @return Number of values pushed (1: a table mapping each image's path relative to `dir` to
 * {stamp = "<mtime>:<size>", mtime = <integer, file-clock ticks>}; empty under wasm or on error).
 */
int l_fs_image_stamps(lua_State *L) {
    const char *dir = luaL_checkstring(L, 1);
    const int max_depth = (int)luaL_optinteger(L, 2, 6);
    lua_newtable(L);
#if !defined(__EMSCRIPTEN__)
    if (dir[0] != '\0') {
        ImageStampWalk w = {L, max_depth, 0, false};
        image_stamp_walk(&w, dir, "", 0);
    }
#else
    (void)dir;
    (void)max_depth;
#endif
    return 1;
}

// --- Working directory ----------------------------------------------------------

/**
 * @brief Implements mep.getcwd(): returns the process's current working directory (native builds only).
 * @param L Lua state.
 * @return Number of values pushed (1: the cwd path, or "" on error or under wasm).
 */
int l_getcwd(lua_State *L) {
#if !defined(__EMSCRIPTEN__)
    Str cwd = STR_INIT;
    if (fs_cwd(&cwd)) lua_pushstring(L, str_cstr(&cwd));
    else lua_pushstring(L, "");
    str_free(&cwd);
#else
    lua_pushstring(L, "");
#endif
    return 1;
}

/**
 * @brief Implements mep.chdir(path): changes the process's current working directory (native builds only).
 * @param L Lua state; arg 1 is the target directory.
 * @return Number of values pushed (1: true on success, false on error or under wasm).
 */
int l_chdir(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
#if !defined(__EMSCRIPTEN__)
#ifdef _WIN32
    wchar_t *w = fs_widen(path);
    lua_pushboolean(L, w && _wchdir(w) == 0);
    free(w);
#else
    lua_pushboolean(L, chdir(path) == 0);
#endif
#else
    (void)path;
    lua_pushboolean(L, false);
#endif
    return 1;
}
