// POSIX file APIs under -std=c17; must precede every system header.
#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "git/util.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/array.h"
#include "base/fs.h"

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

bool git_read_file(const char *path, Str *out) {
#if !defined(_WIN32)
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || S_ISDIR(st.st_mode)) {
        close(fd);
        return false;
    }
    str_clear(out);
    const size_t want = (size_t)st.st_size;
    str_reserve(out, want);
    size_t got = 0;
    while (got < want) {
        const ssize_t n = read(fd, out->ptr + got, want - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    out->len = got;
    out->ptr[got] = '\0';
    // A file that grew while we read it: take the rest too.
    char buf[65536];
    for (;;) {
        const ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0) break;
        str_append_n(out, buf, (size_t)n);
    }
    close(fd);
    return true;
#else
    if (fs_is_dir(path)) return false;
    return fs_read_file(path, out);
#endif
}

bool git_write_file(const char *path, StrView data, bool exec) {
#if !defined(_WIN32)
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, exec ? 0777 : 0666);
    if (fd < 0) return false;
    size_t done = 0;
    while (done < data.len) {
        const ssize_t n = write(fd, data.ptr + done, data.len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        done += (size_t)n;
    }
    return close(fd) == 0;
#else
    (void)exec;
    return fs_write_file(path, data);
#endif
}

// Whether the file at `path` currently holds `*expected` (a missing file
// matches an empty expectation).
static bool contents_match(const char *path, const StrView *expected) {
    if (!expected) return true;
    const FsKind k = fs_kind(path, true);
    if (k == FS_NONE) return expected->len == 0;
    Str current = STR_INIT;
    const bool ok = k == FS_FILE && git_read_file(path, &current) && sv_eq(str_view(&current), *expected);
    str_free(&current);
    return ok;
}

static void set_err(Str *err, const char *a, const char *b, const char *c) {
    if (!err) return;
    str_set(err, sv_from_cstr(a));
    if (b) str_append_cstr(err, b);
    if (c) str_append_cstr(err, c);
}

bool git_write_file_atomic(const char *path, StrView data, Str *err, const StrView *expected) {
    Str lock = str_from_cstr(path);
    str_append(&lock, SV_LIT(".lock"));
    bool ok = false;
#if !defined(_WIN32)
    const int fd = open(str_cstr(&lock), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, expected ? 0600 : 0666);
    if (fd < 0) {
        if (errno == EEXIST && expected) {
            set_err(err, "File is locked: ", path, NULL);
        } else if (errno == EEXIST) {
            set_err(err, "Unable to create '", str_cstr(&lock),
                    "': File exists.\n\nAnother git process seems to be running in this repository.");
        } else if (err) {
            str_set(err, SV_LIT("Unable to create '"));
            str_append(err, str_view(&lock));
            str_append(err, SV_LIT("': "));
            str_append_cstr(err, strerror(errno));
        }
        goto done;
    }
    if (!contents_match(path, expected)) {
        close(fd);
        unlink(str_cstr(&lock));
        set_err(err, "File changed or could not be read: ", path, NULL);
        goto done;
    }
    {
        struct stat original;
        if (expected && stat(path, &original) == 0 && fchmod(fd, original.st_mode & 0777) != 0) {
            close(fd);
            unlink(str_cstr(&lock));
            set_err(err, "Unable to preserve file permissions: ", path, NULL);
            goto done;
        }
    }
    {
        size_t written = 0;
        while (written < data.len) {
            const ssize_t n = write(fd, data.ptr + written, data.len - written);
            if (n <= 0) {
                if (n < 0 && errno == EINTR) continue;
                close(fd);
                unlink(str_cstr(&lock));
                set_err(err, "write error on ", str_cstr(&lock), NULL);
                goto done;
            }
            written += (size_t)n;
        }
    }
    if (close(fd) != 0 || rename(str_cstr(&lock), path) != 0) {
        unlink(str_cstr(&lock));
        set_err(err, "unable to write ", path, NULL);
        goto done;
    }
    ok = true;
#else
    {
        FILE *file = fopen(str_cstr(&lock), "wbx");
        if (!file) {
            if (err) {
                str_set(err, SV_LIT("Unable to create '"));
                str_append(err, str_view(&lock));
                str_append(err, SV_LIT("': "));
                str_append_cstr(err, strerror(errno));
            }
            goto done;
        }
        const bool unchanged = contents_match(path, expected);
        const bool written = unchanged && (data.len == 0 || fwrite(data.ptr, 1, data.len, file) == data.len);
        if (fclose(file) != 0 || !written) {
            remove(str_cstr(&lock));
            if (unchanged) set_err(err, "Unable to write ", str_cstr(&lock), NULL);
            else set_err(err, "File changed or could not be read: ", path, NULL);
            goto done;
        }
        if (!fs_rename(str_cstr(&lock), path)) {
            remove(str_cstr(&lock));
            set_err(err, "unable to write ", path, NULL);
            goto done;
        }
        ok = true;
    }
#endif
done:
    str_free(&lock);
    return ok;
}

bool git_file_exists(const char *path) { return fs_kind(path, false) != FS_NONE; }

bool git_is_directory(const char *path) { return fs_kind(path, true) == FS_DIR; }

bool git_make_dirs(const char *path) {
    fs_mkdir_p(path);
    return git_is_directory(path);
}

bool git_remove_file(const char *path) {
#if !defined(_WIN32)
    if (fs_kind(path, false) == FS_DIR) return rmdir(path) == 0;
    return unlink(path) == 0;
#else
    return fs_remove(path);
#endif
}

bool git_remove_all(const char *path) {
    const FsKind k = fs_kind(path, false);
    if (k == FS_NONE) return true;
    if (k != FS_DIR) return git_remove_file(path);
    GitDirEntries entries = {NULL, 0, 0};
    bool ok = git_list_dir(path, &entries);
    for (size_t i = 0; i < entries.len; i++) {
        Str child = git_join_path(sv_from_cstr(path), str_view(&entries.items[i].name));
        if (!git_remove_all(str_cstr(&child))) ok = false;
        str_free(&child);
    }
    git_dir_entries_free(&entries);
    return git_remove_file(path) && ok;
}

void git_remove_empty_parents(StrView path, StrView stop) {
    Str dir = git_dir_name(path);
    while (dir.len > stop.len && sv_starts_with(str_view(&dir), stop)) {
#if !defined(_WIN32)
        if (rmdir(str_cstr(&dir)) != 0) break;
#else
        StrList names = STRLIST_INIT;
        const bool empty = fs_list_dir(str_cstr(&dir), &names) && names.len == 0;
        strlist_free(&names);
        if (!empty || !fs_remove(str_cstr(&dir))) break;
#endif
        Str up = git_dir_name(str_view(&dir));
        str_free(&dir);
        dir = up;
    }
    str_free(&dir);
}

Str git_dir_name(StrView path) {
    const size_t s = sv_rfind_char(path, '/');
    if (s == SV_NPOS) return str_from_cstr(".");
    if (s == 0) return str_from_cstr("/");
    return str_from(sv_make(path.ptr, s));
}

Str git_base_name(StrView p) {
    while (p.len > 1 && p.ptr[p.len - 1] == '/') p.len--;
    const size_t s = sv_rfind_char(p, '/');
    return str_from(s == SV_NPOS ? p : sv_tail(p, s + 1));
}

Str git_join_path(StrView a, StrView b) {
    if (a.len == 0) return str_from(b);
    if (b.len == 0) return str_from(a);
    Str s = str_from(a);
    if (a.ptr[a.len - 1] != '/') str_push(&s, '/');
    str_append(&s, b);
    return s;
}

Str git_normalize_path(StrView path) {
    const bool abs = path.len && path.ptr[0] == '/';
    StrList parts = STRLIST_INIT;
    size_t pos = 0;
    while (pos <= path.len) {
        size_t s = sv_find_char(path, '/', pos);
        if (s == SV_NPOS) s = path.len;
        const StrView part = sv_make(path.ptr + pos, s - pos);
        pos = s + 1;
        if (part.len == 0 || sv_eq_cstr(part, ".")) continue;
        if (sv_eq_cstr(part, "..")) {
            if (parts.len && !sv_eq_cstr(str_view(&parts.items[parts.len - 1]), ".."))
                str_free(&parts.items[--parts.len]);
            else if (!abs)
                strlist_push(&parts, part);
            continue;
        }
        strlist_push(&parts, part);
    }
    Str out = str_from_cstr(abs ? "/" : "");
    for (size_t i = 0; i < parts.len; i++) {
        if (i) str_push(&out, '/');
        str_append(&out, str_view(&parts.items[i]));
    }
    if (out.len == 0) str_set(&out, abs ? SV_LIT("/") : SV_LIT("."));
    strlist_free(&parts);
    return out;
}

Str git_absolute_path(StrView path, StrView base) {
    if (path.len && path.ptr[0] == '/') return git_normalize_path(path);
    Str j = git_join_path(base, path);
    Str out = git_normalize_path(str_view(&j));
    str_free(&j);
    return out;
}

Str git_real_path(StrView path) {
    Str p = str_from(path), out = STR_INIT;
    if (!fs_realpath(str_cstr(&p), &out)) {
        str_free(&out);
        out = git_normalize_path(path);
    }
#if defined(_WIN32)
    for (size_t i = 0; i < out.len; i++)
        if (out.ptr[i] == '\\') out.ptr[i] = '/';
#endif
    str_free(&p);
    return out;
}

StrView git_trim(StrView s) {
    size_t b = 0, e = s.len;
    while (b < e && isspace((unsigned char)s.ptr[b])) b++;
    while (e > b && isspace((unsigned char)s.ptr[e - 1])) e--;
    return sv_make(s.ptr + b, e - b);
}

void git_dir_entries_free(GitDirEntries *e) {
    for (size_t i = 0; i < e->len; i++) str_free(&e->items[i].name);
    array_free(e);
}

bool git_list_dir(const char *path, GitDirEntries *out) {
    git_dir_entries_free(out);
#if !defined(_WIN32)
    DIR *d = opendir(path);
    if (!d) return false;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *n = e->d_name;
        if (n[0] == '.' && (n[1] == 0 || (n[1] == '.' && n[2] == 0))) continue;
        GitDirEntry de;
        de.name = str_from_cstr(n);
        de.kind = GIT_DIRENT_UNKNOWN;
#if defined(DT_DIR)
        switch (e->d_type) {
            case DT_REG: de.kind = GIT_DIRENT_FILE; break;
            case DT_DIR: de.kind = GIT_DIRENT_DIR; break;
            case DT_LNK: de.kind = GIT_DIRENT_LINK; break;
            case DT_UNKNOWN: de.kind = GIT_DIRENT_UNKNOWN; break;
            default: de.kind = GIT_DIRENT_OTHER; break;
        }
#endif
        if (de.kind == GIT_DIRENT_UNKNOWN) {
            struct stat st;
            Str full = str_from_cstr(path);
            str_push(&full, '/');
            str_append(&full, str_view(&de.name));
            if (lstat(str_cstr(&full), &st) == 0) {
                if (S_ISREG(st.st_mode)) de.kind = GIT_DIRENT_FILE;
                else if (S_ISDIR(st.st_mode)) de.kind = GIT_DIRENT_DIR;
                else if (S_ISLNK(st.st_mode)) de.kind = GIT_DIRENT_LINK;
                else de.kind = GIT_DIRENT_OTHER;
            }
            str_free(&full);
        }
        array_push(out, de);
    }
    closedir(d);
    return true;
#else
    StrList names = STRLIST_INIT;
    const bool ok = fs_list_dir(path, &names);
    for (size_t i = 0; i < names.len; i++) {
        GitDirEntry de;
        de.name = str_from(str_view(&names.items[i]));
        Str full = git_join_path(sv_from_cstr(path), str_view(&de.name));
        const FsKind k = fs_kind(str_cstr(&full), false);
        de.kind = k == FS_SYMLINK ? GIT_DIRENT_LINK : k == FS_DIR ? GIT_DIRENT_DIR : k == FS_FILE ? GIT_DIRENT_FILE : GIT_DIRENT_OTHER;
        str_free(&full);
        array_push(out, de);
    }
    strlist_free(&names);
    return ok;
#endif
}

// ------------------------------------------------------------ wildmatch

enum { WM_MATCH = 0, WM_NOMATCH = 1, WM_ABORT_ALL = -1, WM_ABORT_TO_STARSTAR = -2 };

static bool is_glob_special(unsigned char c) { return c == '*' || c == '?' || c == '[' || c == '\\'; }

static bool class_match(const unsigned char *s, long len, unsigned char t, bool *known) {
#define CLASS_IS(name) ((long)strlen(name) == len && memcmp(s, name, (size_t)len) == 0)
    *known = true;
    if (CLASS_IS("alnum")) return isalnum(t);
    if (CLASS_IS("alpha")) return isalpha(t);
    if (CLASS_IS("blank")) return t == ' ' || t == '\t';
    if (CLASS_IS("cntrl")) return iscntrl(t);
    if (CLASS_IS("digit")) return isdigit(t);
    if (CLASS_IS("graph")) return isgraph(t);
    if (CLASS_IS("lower")) return islower(t);
    if (CLASS_IS("print")) return isprint(t);
    if (CLASS_IS("punct")) return ispunct(t);
    if (CLASS_IS("space")) return isspace(t);
    if (CLASS_IS("upper")) return isupper(t);
    if (CLASS_IS("xdigit")) return isxdigit(t);
#undef CLASS_IS
    *known = false;
    return false;
}

static unsigned char lower_if(bool icase, unsigned char c) { return icase && isupper(c) ? (unsigned char)tolower(c) : c; }

static int do_wild(const unsigned char *p, const unsigned char *text, bool pathname, bool icase) {
    const unsigned char *pattern = p;
    unsigned char p_ch;
    for (; (p_ch = *p) != '\0'; text++, p++) {
        int matched;
        bool match_slash;
        unsigned char t_ch, prev_ch;
        if ((t_ch = *text) == '\0' && p_ch != '*') return WM_ABORT_ALL;
        t_ch = lower_if(icase, t_ch);
        p_ch = lower_if(icase, p_ch);
        switch (p_ch) {
            case '\\':
                p_ch = lower_if(icase, *++p);
                if (t_ch != p_ch) return WM_NOMATCH;
                continue;
            default:
                if (t_ch != p_ch) return WM_NOMATCH;
                continue;
            case '?':
                if (pathname && t_ch == '/') return WM_NOMATCH;
                continue;
            case '*': {
                if (*++p == '*') {
                    const unsigned char *prev_p = p - 2;
                    while (*++p == '*') {
                    }
                    if ((prev_p < pattern || *prev_p == '/') && (*p == '\0' || *p == '/' || (p[0] == '\\' && p[1] == '/'))) {
                        if (p[0] == '/' && do_wild(p + 1, text, pathname, icase) == WM_MATCH) return WM_MATCH;
                        match_slash = true;
                    } else {
                        match_slash = false;
                    }
                } else {
                    match_slash = !pathname;
                }
                if (*p == '\0') {
                    if (!match_slash && strchr((const char *)text, '/')) return WM_NOMATCH;
                    return WM_MATCH;
                } else if (!match_slash && *p == '/') {
                    const char *slash = strchr((const char *)text, '/');
                    if (!slash) return WM_NOMATCH;
                    text = (const unsigned char *)slash;
                    break;
                }
                for (;;) {
                    if (t_ch == '\0') break;
                    if (!is_glob_special(*p)) {
                        p_ch = lower_if(icase, *p);
                        while ((t_ch = *text) != '\0' && (match_slash || t_ch != '/')) {
                            t_ch = lower_if(icase, t_ch);
                            if (t_ch == p_ch) break;
                            text++;
                        }
                        if (t_ch != p_ch) return WM_NOMATCH;
                    }
                    if ((matched = do_wild(p, text, pathname, icase)) != WM_NOMATCH) {
                        if (!match_slash || matched != WM_ABORT_TO_STARSTAR) return matched;
                    } else if (!match_slash && t_ch == '/') {
                        return WM_ABORT_TO_STARSTAR;
                    }
                    t_ch = *++text;
                }
                return WM_ABORT_ALL;
            }
            case '[': {
                p_ch = *++p;
                if (p_ch == '^') p_ch = '!';
                const bool negated = p_ch == '!';
                if (negated) p_ch = *++p;
                prev_ch = 0;
                matched = 0;
                do {
                    if (!p_ch) return WM_ABORT_ALL;
                    if (p_ch == '\\') {
                        p_ch = *++p;
                        if (!p_ch) return WM_ABORT_ALL;
                        if (t_ch == p_ch) matched = 1;
                    } else if (p_ch == '-' && prev_ch && p[1] && p[1] != ']') {
                        p_ch = *++p;
                        if (p_ch == '\\') {
                            p_ch = *++p;
                            if (!p_ch) return WM_ABORT_ALL;
                        }
                        if (t_ch <= p_ch && t_ch >= prev_ch) {
                            matched = 1;
                        } else if (icase && islower(t_ch)) {
                            const unsigned char up = (unsigned char)toupper(t_ch);
                            if (up <= p_ch && up >= prev_ch) matched = 1;
                        }
                        p_ch = 0;
                    } else if (p_ch == '[' && p[1] == ':') {
                        const unsigned char *s = p += 2;
                        for (; (p_ch = *p) && p_ch != ']'; p++) {
                        }
                        if (!p_ch) return WM_ABORT_ALL;
                        const long i = (long)(p - s) - 1;
                        if (i < 0 || p[-1] != ':') {
                            p = s - 2;
                            p_ch = '[';
                            if (t_ch == p_ch) matched = 1;
                            continue;
                        }
                        bool known = false;
                        if (class_match(s, i, t_ch, &known)) matched = 1;
                        else if (known && icase && i == 5 && memcmp(s, "upper", 5) == 0 && islower(t_ch)) matched = 1;
                        if (!known) return WM_ABORT_ALL;
                        p_ch = 0;
                    } else if (t_ch == p_ch) {
                        matched = 1;
                    }
                } while (prev_ch = p_ch, (p_ch = *++p) != ']');
                if (matched == (negated ? 1 : 0) || (pathname && t_ch == '/')) return WM_NOMATCH;
                continue;
            }
        }
    }
    return *text ? WM_NOMATCH : WM_MATCH;
}

bool git_wild_match(StrView pattern, StrView text, bool pathname, bool icase) {
    Str p = str_from(pattern), t = str_from(text);
    const bool ok = do_wild((const unsigned char *)str_cstr(&p), (const unsigned char *)str_cstr(&t), pathname, icase) == WM_MATCH;
    str_free(&p);
    str_free(&t);
    return ok;
}

void git_quote_path(Str *out, StrView path, bool quote_non_ascii, bool quote_space) {
    bool need = false;
    for (size_t i = 0; i < path.len; i++) {
        const unsigned char c = (unsigned char)path.ptr[i];
        if (c < 0x20 || c == '"' || c == '\\' || c == 0x7f || (quote_non_ascii && c >= 0x80) || (quote_space && c == ' '))
            need = true;
    }
    if (!need) {
        str_append(out, path);
        return;
    }
    str_push(out, '"');
    for (size_t i = 0; i < path.len; i++) {
        const unsigned char c = (unsigned char)path.ptr[i];
        switch (c) {
            case '\a': str_append(out, SV_LIT("\\a")); break;
            case '\b': str_append(out, SV_LIT("\\b")); break;
            case '\t': str_append(out, SV_LIT("\\t")); break;
            case '\n': str_append(out, SV_LIT("\\n")); break;
            case '\v': str_append(out, SV_LIT("\\v")); break;
            case '\f': str_append(out, SV_LIT("\\f")); break;
            case '\r': str_append(out, SV_LIT("\\r")); break;
            case '"': str_append(out, SV_LIT("\\\"")); break;
            case '\\': str_append(out, SV_LIT("\\\\")); break;
            default:
                if (c < 0x20 || c == 0x7f || (quote_non_ascii && c >= 0x80)) str_appendf(out, "\\%03o", c);
                else str_push(out, (char)c);
        }
    }
    str_push(out, '"');
}

int64_t git_now_seconds(void) { return (int64_t)time(NULL); }

int git_local_tz_minutes(int64_t t) {
    const time_t tt = (time_t)t;
    struct tm local;
    memset(&local, 0, sizeof local);
#if defined(_WIN32)
    localtime_s(&local, &tt);
    struct tm utc;
    memset(&utc, 0, sizeof utc);
    gmtime_s(&utc, &tt);
    utc.tm_isdst = local.tm_isdst;
    return (int)(difftime(mktime(&local), mktime(&utc)) / 60);
#else
    localtime_r(&tt, &local);
    return (int)(local.tm_gmtoff / 60);
#endif
}
