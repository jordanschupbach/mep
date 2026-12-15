// POSIX needs these for realpath, nftw-free directory walking and friends
// under -std=c17; they must come before any system header.
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "base/fs.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef _WIN32
static bool is_sep(char c) { return c == '/' || c == '\\'; }
#else
static bool is_sep(char c) { return c == '/'; }
#endif

// --- 64-bit stdio seeking ------------------------------------------------------

bool fs_seek(FILE *f, uint64_t offset) {
    if (offset > (uint64_t)INT64_MAX) return false;
#ifdef _WIN32
    return _fseeki64(f, (__int64)offset, SEEK_SET) == 0;
#else
    return fseeko(f, (off_t)offset, SEEK_SET) == 0;
#endif
}

bool fs_seek_end(FILE *f, uint64_t *size) {
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END) != 0) return false;
    const __int64 pos = _ftelli64(f);
#else
    if (fseeko(f, 0, SEEK_END) != 0) return false;
    const off_t pos = ftello(f);
#endif
    if (pos < 0) return false;
    *size = (uint64_t)pos;
    return true;
}

// --- Pure path helpers --------------------------------------------------------

bool path_is_absolute(StrView p) {
    if (p.len >= 1 && p.ptr[0] == '/') return true;
#ifdef _WIN32
    if (p.len >= 1 && p.ptr[0] == '\\') return true;
    if (p.len >= 3 && p.ptr[1] == ':' && is_sep(p.ptr[2])) return true;
#endif
    return false;
}

static size_t last_sep(StrView p) {
    for (size_t i = p.len; i > 0; i--)
        if (is_sep(p.ptr[i - 1])) return i - 1;
    return SV_NPOS;
}

StrView path_basename(StrView p) {
    size_t s = last_sep(p);
    return s == SV_NPOS ? p : sv_tail(p, s + 1);
}

StrView path_dirname(StrView p) {
    size_t s = last_sep(p);
    if (s == SV_NPOS) return sv_make(p.ptr, 0);
    if (s == 0) return sv_make(p.ptr, 1);  // "/c" -> "/"
    return sv_make(p.ptr, s);
}

void path_split_parent(StrView path, StrView *parent, StrView *filename) {
    *parent = SV_LIT("");
    *filename = SV_LIT("");
    if (!path.len) return;

    size_t root = 0;
#ifdef _WIN32
    if (path.len >= 2 && path.ptr[1] == ':') {
        root = 2;
    } else if (path.len > 2 && is_sep(path.ptr[0]) && is_sep(path.ptr[1]) && !is_sep(path.ptr[2])) {
        // Keep the UNC server name together as the root.
        root = 2;
        while (root < path.len && !is_sep(path.ptr[root])) ++root;
    }
#endif
    size_t first = root;
    while (first < path.len && is_sep(path.ptr[first])) ++first;
    if (first == path.len) {
        *parent = path;
        return;
    }

    size_t name = path.len;
    while (name > first && !is_sep(path.ptr[name - 1])) --name;
    *filename = sv_tail(path, name);

    size_t end = name;
    while (end > root && is_sep(path.ptr[end - 1])) --end;
    if (end == root && first > root) ++end;
    *parent = sv_sub(path, 0, end);
}

StrView path_extension(StrView p) {
    StrView base = path_basename(p);
    size_t dot = sv_rfind_char(base, '.');
    if (dot == SV_NPOS || dot == 0) return sv_make(base.ptr + base.len, 0);
    return sv_tail(base, dot + 1);
}

Str path_extension_lower(StrView p) {
    Str s = str_from(path_extension(p));
    str_ascii_lower(&s);
    return s;
}

Str path_join(StrView a, StrView b) {
    if (a.len == 0 || path_is_absolute(b)) return str_from(b);
    Str s = str_from(a);
    if (!is_sep(a.ptr[a.len - 1])) str_push(&s, '/');
    str_append(&s, b);
    return s;
}

// --- Windows: UTF-8 <-> UTF-16 ------------------------------------------------

#ifdef _WIN32
static wchar_t *widen(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)xmalloc(xmul((size_t)n, sizeof *w));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static void narrow_into(const wchar_t *w, Str *out) {
    str_clear(out);
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 1) return;
    str_reserve(out, (size_t)n);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out->ptr, n, NULL, NULL);
    out->len = (size_t)n - 1;
}

bool fs_windows_full_path(const char *path, Str *out) {
    wchar_t *input = widen(path);
    if (!input) return false;
    DWORD cap = GetFullPathNameW(input, 0, NULL, NULL);
    bool ok = false;
    while (cap) {
        wchar_t *buffer = xmalloc(xmul((size_t)cap, sizeof(*buffer)));
        const DWORD len = GetFullPathNameW(input, cap, buffer, NULL);
        if (len && len < cap) {
            narrow_into(buffer, out);
            ok = true;
        }
        free(buffer);
        if (len < cap) break;
        cap = len;
    }
    free(input);
    return ok;
}

static void set_errno_from_win32(void) {
    switch (GetLastError()) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND: errno = ENOENT; break;
    case ERROR_ACCESS_DENIED: errno = EACCES; break;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS: errno = EEXIST; break;
    case ERROR_DIR_NOT_EMPTY: errno = ENOTEMPTY; break;
    default: errno = EIO; break;
    }
}

static FILE *open_file(const char *path, const wchar_t *mode) {
    wchar_t *w = widen(path);
    if (!w) {
        errno = EINVAL;
        return NULL;
    }
    FILE *f = _wfopen(w, mode);
    free(w);
    return f;
}
#else
static FILE *open_file(const char *path, const char *mode) { return fopen(path, mode); }
#endif

// --- Whole files ----------------------------------------------------------------

bool fs_read_file_limit(const char *path, Str *out, size_t limit) {
#ifdef _WIN32
    FILE *f = open_file(path, L"rb");
#else
    FILE *f = open_file(path, "rb");
#endif
    if (!f) return false;
    str_clear(out);
    // Leave room for callers on the default 64 KiB WebAssembly stack.
    char buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        if (n > limit - out->len) {
            fclose(f);
            errno = EFBIG;
            return false;
        }
        str_append_n(out, buf, n);
    }
    bool ok = !ferror(f);
    fclose(f);
    return ok;
}

bool fs_read_file(const char *path, Str *out) {
    return fs_read_file_limit(path, out, SIZE_MAX);
}

static bool write_mode(const char *path, StrView data, bool append) {
#ifdef _WIN32
    FILE *f = open_file(path, append ? L"ab" : L"wb");
#else
    FILE *f = open_file(path, append ? "ab" : "wb");
#endif
    if (!f) return false;
    bool ok = data.len == 0 || fwrite(data.ptr, 1, data.len, f) == data.len;
    if (fclose(f) != 0) ok = false;
    return ok;
}

bool fs_write_file(const char *path, StrView data) { return write_mode(path, data, false); }
bool fs_append_file(const char *path, StrView data) { return write_mode(path, data, true); }

// --- Metadata ---------------------------------------------------------------------

#ifdef _WIN32
static bool attributes(const char *path, WIN32_FILE_ATTRIBUTE_DATA *data) {
    wchar_t *w = widen(path);
    if (!w) {
        errno = EINVAL;
        return false;
    }
    BOOL ok = GetFileAttributesExW(w, GetFileExInfoStandard, data);
    free(w);
    if (!ok) set_errno_from_win32();
    return ok != 0;
}

bool fs_exists(const char *path) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    return attributes(path, &d);
}

bool fs_is_dir(const char *path) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    return attributes(path, &d) && (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool fs_is_file(const char *path) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    return attributes(path, &d) && !(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool fs_file_size(const char *path, uint64_t *size) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!attributes(path, &d) || (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    *size = ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    return true;
}

bool fs_mtime_ns(const char *path, int64_t *ns) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!attributes(path, &d)) return false;
    // FILETIME: 100 ns ticks since 1601-01-01.
    uint64_t ticks = ((uint64_t)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
    *ns = ((int64_t)ticks - 116444736000000000LL) * 100;
    return true;
}
#else
bool fs_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

bool fs_is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool fs_is_file(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool fs_file_size(const char *path, uint64_t *size) {
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    *size = (uint64_t)st.st_size;
    return true;
}

bool fs_mtime_ns(const char *path, int64_t *ns) {
    struct stat st;
    if (stat(path, &st) != 0) return false;
#if defined(__APPLE__)
    *ns = (int64_t)st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
    *ns = (int64_t)st.st_mtim.tv_sec * 1000000000LL + st.st_mtim.tv_nsec;
#endif
    return true;
}
#endif

// --- Creating, removing, renaming ---------------------------------------------------

bool fs_mkdir(const char *path) {
#ifdef _WIN32
    wchar_t *w = widen(path);
    if (!w) return false;
    BOOL ok = CreateDirectoryW(w, NULL);
    free(w);
    if (!ok) set_errno_from_win32();
    return ok != 0;
#else
    return mkdir(path, 0777) == 0;
#endif
}

bool fs_mkdir_p(const char *path) {
    if (fs_is_dir(path)) return true;
    Str p = str_from_cstr(path);
    // Strip trailing separators, then make the parent first.
    while (p.len > 1 && is_sep(p.ptr[p.len - 1])) str_truncate(&p, p.len - 1);
    StrView parent = path_dirname(str_view(&p));
    bool ok = true;
    if (parent.len > 0 && parent.len < p.len) {
        Str parent_s = str_from(parent);
        // "C:" alone is a drive, not something to create.
        if (!(parent_s.len == 2 && parent_s.ptr[1] == ':')) ok = fs_mkdir_p(str_cstr(&parent_s));
        str_free(&parent_s);
    }
    if (ok && !fs_mkdir(str_cstr(&p))) ok = fs_is_dir(str_cstr(&p));  // lost a race: fine if it exists now
    str_free(&p);
    return ok;
}

bool fs_remove(const char *path) {
#ifdef _WIN32
    wchar_t *w = widen(path);
    if (!w) return false;
    DWORD attrs = GetFileAttributesW(w);
    BOOL ok = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) ? RemoveDirectoryW(w) : DeleteFileW(w);
    free(w);
    if (!ok) set_errno_from_win32();
    return ok != 0;
#else
    return remove(path) == 0;
#endif
}

bool fs_remove_all(const char *path) {
#ifdef _WIN32
    bool is_link = false;
    {
        wchar_t *w = widen(path);
        DWORD attrs = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
        free(w);
        if (attrs == INVALID_FILE_ATTRIBUTES) return errno = ENOENT, false;
        is_link = (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    }
    bool dir = !is_link && fs_is_dir(path);
#else
    struct stat st;
    if (lstat(path, &st) != 0) return false;
    bool dir = S_ISDIR(st.st_mode);
#endif
    if (dir) {
        StrList names = STRLIST_INIT;
        if (!fs_list_dir(path, &names)) return false;
        bool ok = true;
        for (size_t i = 0; i < names.len && ok; i++) {
            Str child = path_join(sv_from_cstr(path), str_view(&names.items[i]));
            ok = fs_remove_all(str_cstr(&child));
            str_free(&child);
        }
        strlist_free(&names);
        if (!ok) return false;
    }
    return fs_remove(path);
}

bool fs_rename(const char *from, const char *to) {
#ifdef _WIN32
    wchar_t *wf = widen(from), *wt = widen(to);
    BOOL ok = wf && wt && MoveFileExW(wf, wt, MOVEFILE_REPLACE_EXISTING);
    free(wf);
    free(wt);
    if (!ok) set_errno_from_win32();
    return ok != 0;
#else
    return rename(from, to) == 0;
#endif
}

bool fs_copy_file(const char *from, const char *to) {
    Str data = STR_INIT;
    bool ok = fs_read_file(from, &data) && fs_write_file(to, str_view(&data));
    str_free(&data);
    return ok;
}

// --- Directories ------------------------------------------------------------------------

bool fs_list_dir(const char *path, StrList *names) {
    return fs_list_dir_limit(path, names, SIZE_MAX);
}

bool fs_list_dir_native_order(const char *path, StrList *names, size_t limit) {
    if (limit == 0) return true;
    size_t first = names->len;
#ifdef _WIN32
    Str pattern = path_join(sv_from_cstr(path), SV_LIT("*"));
    wchar_t *w = widen(str_cstr(&pattern));
    str_free(&pattern);
    if (!w) return false;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(w, &fd);
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        set_errno_from_win32();
        return false;
    }
    Str name = STR_INIT;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        narrow_into(fd.cFileName, &name);
        strlist_push(names, str_view(&name));
    } while (names->len - first < limit && FindNextFileW(h, &fd));
    str_free(&name);
    FindClose(h);
#else
    DIR *d = opendir(path);
    if (!d) return false;
    struct dirent *e;
    while (names->len - first < limit && (e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        strlist_push_cstr(names, e->d_name);
    }
    closedir(d);
#endif
    return true;
}

bool fs_list_dir_limit(const char *path, StrList *names, size_t limit) {
    const size_t first = names->len;
    if (!fs_list_dir_native_order(path, names, limit)) return false;
    // Sort just what this call added.
    if (names->len == first) return true;
    StrList added = {names->items + first, names->len - first, names->len - first};
    strlist_sort(&added);
    return true;
}

bool fs_cwd(Str *out) {
#ifdef _WIN32
    DWORD n = GetCurrentDirectoryW(0, NULL);
    if (n == 0) return false;
    wchar_t *w = (wchar_t *)xmalloc(xmul(n, sizeof *w));
    GetCurrentDirectoryW(n, w);
    narrow_into(w, out);
    free(w);
    return true;
#else
    size_t cap = 256;
    for (;;) {
        char *buf = (char *)xmalloc(cap);
        if (getcwd(buf, cap)) {
            str_set(out, sv_from_cstr(buf));
            free(buf);
            return true;
        }
        free(buf);
        if (errno != ERANGE) return false;
        cap *= 2;
    }
#endif
}

bool fs_realpath(const char *path, Str *out) {
#ifdef _WIN32
    wchar_t *w = widen(path);
    if (!w) return false;
    HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) {
        set_errno_from_win32();
        return false;
    }
    DWORD n = GetFinalPathNameByHandleW(h, NULL, 0, FILE_NAME_NORMALIZED);
    wchar_t *buf = (wchar_t *)xmalloc(xmul((size_t)n + 1, sizeof *buf));
    GetFinalPathNameByHandleW(h, buf, n + 1, FILE_NAME_NORMALIZED);
    CloseHandle(h);
    // Drop the \\?\ prefix GetFinalPathNameByHandle adds.
    const wchar_t *p = wcsncmp(buf, L"\\\\?\\", 4) == 0 ? buf + 4 : buf;
    narrow_into(p, out);
    free(buf);
    return true;
#else
    char *r = realpath(path, NULL);
    if (!r) return false;
    str_set(out, sv_from_cstr(r));
    free(r);
    return true;
#endif
}

static bool env_dir(const char *name, Str *out) {
    const char *v = getenv(name);
    if (!v || !*v) return false;
    str_set(out, sv_from_cstr(v));
    return true;
}

void fs_temp_dir(Str *out) {
    if (env_dir("TMPDIR", out) || env_dir("TEMP", out) || env_dir("TMP", out)) return;
    str_set(out, SV_LIT("/tmp"));
}

bool fs_home_dir(Str *out) { return env_dir("HOME", out) || env_dir("USERPROFILE", out); }

// --- weakly_canonical -----------------------------------------------------------

// Lexically normalises `p` in place, '/'-separated: "." gone, "name/.."
// folded, ".." right after the root dropped, an empty result ".". A
// trailing separator (or a final "." / "..") leaves a trailing '/'.
void path_lexically_normal(Str *p) {
    const bool absolute = p->len && is_sep(p->ptr[0]);
    StrList parts = STRLIST_INIT;
    bool trailing = false;
    size_t i = 0;
    while (i < p->len) {
        while (i < p->len && is_sep(p->ptr[i])) i++;
        if (i >= p->len) {
            trailing = parts.len > 0;
            break;
        }
        size_t j = i;
        while (j < p->len && !is_sep(p->ptr[j])) j++;
        const StrView c = sv_make(p->ptr + i, j - i);
        const bool last = j >= p->len;
        if (sv_eq_cstr(c, ".")) {
            if (last) trailing = parts.len > 0;
        } else if (sv_eq_cstr(c, "..")) {
            if (parts.len && !sv_eq_cstr(str_view(&parts.items[parts.len - 1]), "..")) {
                str_free(&parts.items[--parts.len]);
                if (last) trailing = parts.len > 0;
            } else if (!absolute) {
                strlist_push(&parts, c);
                if (last) trailing = false;
            }
        } else {
            strlist_push(&parts, c);
            if (last) trailing = false;
        }
        i = j;
    }
    str_clear(p);
    if (absolute) str_push(p, '/');
    for (size_t k = 0; k < parts.len; k++) {
        if (k) str_push(p, '/');
        str_append(p, str_view(&parts.items[k]));
    }
    if (trailing && parts.len) str_push(p, '/');
    if (p->len == 0) str_push(p, '.');
    strlist_free(&parts);
}

bool fs_weakly_canonical(const char *path, Str *out) {
    if (fs_exists(path)) return fs_realpath(path, out);
    const StrView p = sv_from_cstr(path);
    // The longest leading run of components that exists.
    Str head = STR_INIT;
    size_t i = 0;
    if (p.len && is_sep(p.ptr[0])) {
        str_push(&head, '/');
        while (i < p.len && is_sep(p.ptr[i])) i++;
    }
    size_t rest = i;  // where the not-yet-existing part starts
    while (i < p.len) {
        size_t j = i;
        while (j < p.len && !is_sep(p.ptr[j])) j++;
        Str tmp = str_from(str_view(&head));
        if (tmp.len && !is_sep(tmp.ptr[tmp.len - 1])) str_push(&tmp, '/');
        str_append(&tmp, sv_make(p.ptr + i, j - i));
        if (!fs_exists(str_cstr(&tmp))) {
            str_free(&tmp);
            break;
        }
        size_t k = j;
        while (k < p.len && is_sep(p.ptr[k])) k++;
        // A trailing separator is one more (empty) element, as
        // std::filesystem::path has it: "file/" does not exist.
        if (k > j && k == p.len) {
            str_push(&tmp, '/');
            const bool dir = fs_exists(str_cstr(&tmp));
            str_truncate(&tmp, tmp.len - 1);
            if (!dir) {
                str_free(&head);
                head = tmp;
                rest = j;
                break;
            }
        }
        str_free(&head);
        head = tmp;
        i = rest = k;
    }
    bool ok = true;
    if (head.len) {
        Str canon = STR_INIT;
        ok = fs_realpath(str_cstr(&head), &canon);
        str_free(&head);
        head = canon;
    }
    if (ok) {
        if (rest < p.len) {
            if (head.len && !is_sep(head.ptr[head.len - 1])) str_push(&head, '/');
            str_append(&head, sv_tail(p, rest));
        }
        path_lexically_normal(&head);
        str_set(out, str_view(&head));
    }
    str_free(&head);
    return ok;
}

// --- Entropy ------------------------------------------------------------------------

#ifdef _WIN32
#include <bcrypt.h>
#pragma comment(lib, "bcrypt")
#endif

bool os_random_bytes(void *buf, size_t len) {
#ifdef _WIN32
    return BCryptGenRandom(NULL, (PUCHAR)buf, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return false;
    const bool ok = fread(buf, 1, len, f) == len;
    fclose(f);
    return ok;
#endif
}

// --- File kinds ------------------------------------------------------------------------

FsKind fs_kind(const char *path, bool follow) {
#ifdef _WIN32
    wchar_t *w = widen(path);
    if (!w) return FS_NONE;
    const DWORD attrs = GetFileAttributesW(w);
    FsKind kind = FS_NONE;
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if (!follow && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) kind = FS_SYMLINK;
        else if (attrs & FILE_ATTRIBUTE_DIRECTORY) kind = FS_DIR;
        else kind = FS_FILE;
        if (follow && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
            // The target's kind: opening it follows the link.
            HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                                   FILE_FLAG_BACKUP_SEMANTICS, NULL);
            if (h == INVALID_HANDLE_VALUE) {
                kind = FS_NONE;
            } else {
                BY_HANDLE_FILE_INFORMATION info;
                if (GetFileInformationByHandle(h, &info))
                    kind = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? FS_DIR : FS_FILE;
                CloseHandle(h);
            }
        }
    }
    free(w);
    return kind;
#else
    struct stat st;
    if ((follow ? stat(path, &st) : lstat(path, &st)) != 0) return FS_NONE;
    if (S_ISLNK(st.st_mode)) return FS_SYMLINK;
    if (S_ISDIR(st.st_mode)) return FS_DIR;
    if (S_ISREG(st.st_mode)) return FS_FILE;
    return FS_OTHER;
#endif
}
