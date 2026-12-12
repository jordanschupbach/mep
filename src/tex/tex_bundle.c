#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // readlink/getpid under -std=c17; must precede every system header
#endif

#include "tex/tex_bundle.h"

#include "base/fs.h"
#include "base/map.h"
#include "deflate.h"
#include "pdf_crypt.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <process.h>  // _getpid
#include <windows.h>  // GetModuleFileNameW
#else
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>  // _NSGetExecutablePath
#endif

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// What std::ofstream's text mode wrote at a line end.
#if defined(_WIN32)
#define TEXT_NL "\r\n"
#else
#define TEXT_NL "\n"
#endif

static const char kMagic[] = "MEPTEXB1\n";

static bool is_file(StrView p) {
    if (p.len == 0) return false;
    Str s = str_from(p);
    const bool r = fs_is_file(str_cstr(&s));
    str_free(&s);
    return r;
}

Str tex_hex(const unsigned char *bytes, size_t n) {
    static const char kDigits[] = "0123456789abcdef";
    Str out = STR_INIT;
    for (size_t i = 0; i < n; i++) {
        str_push(&out, kDigits[bytes[i] >> 4]);
        str_push(&out, kDigits[bytes[i] & 15]);
    }
    return out;
}

static uint32_t le32(const char *d, size_t i) {
    return (uint32_t)(unsigned char)d[i] | (uint32_t)(unsigned char)d[i + 1] << 8 |
           (uint32_t)(unsigned char)d[i + 2] << 16 | (uint32_t)(unsigned char)d[i + 3] << 24;
}

// A path inside the bundle that stays inside the tree it is unpacked to.
static bool safe_path(StrView p) {
    if (p.len == 0 || p.ptr[0] == '/' || sv_find_char(p, '\\', 0) != SV_NPOS) return false;
    size_t i = 0;
    while (i <= p.len) {
        size_t j = sv_find_char(p, '/', i);
        if (j == SV_NPOS) j = p.len;
        const StrView part = sv_sub(p, i, j - i);
        if (part.len == 0 || sv_eq_cstr(part, ".") || sv_eq_cstr(part, "..")) return false;
        i = j + 1;
    }
    return true;
}

// std::filesystem's parent_path: everything before the last name, without trailing separators.
static StrView parent_path(StrView p) {
    size_t pos = p.len;
    while (pos > 0 && p.ptr[pos - 1] != '/') pos--;
    if (pos == 0) return sv_make(p.ptr, 0);
    size_t end = pos - 1;
    while (end > 0 && p.ptr[end - 1] == '/') end--;
    if (end == 0) return sv_make(p.ptr, 1);  // the root
    return sv_make(p.ptr, end);
}

// std::filesystem's `a / b` for a relative `b`.
static Str slash(StrView a, const char *b) {
    Str out = str_from(a);
    if (a.len > 0 && a.ptr[a.len - 1] != '/') str_push(&out, '/');
    str_append_cstr(&out, b);
    return out;
}

Str tex_absolute_path(StrView path) {
    if (path_is_absolute(path)) return str_from(path);
    Str cwd = STR_INIT;
    fs_cwd(&cwd);
    if (path.len == 0) return cwd;
    if (cwd.len > 0 && cwd.ptr[cwd.len - 1] != '/') str_push(&cwd, '/');
    str_append(&cwd, path);
    return cwd;
}

Str tex_file_stamp(StrView path) {
    Str p = str_from(path);
    uint64_t size = 0;
    if (!fs_file_size(str_cstr(&p), &size)) size = UINT64_MAX;  // std::filesystem's error value
    int64_t ns = 0;
    const bool have_time = fs_mtime_ns(str_cstr(&p), &ns);
    if (!have_time) {
        str_append_cstr(&p, ":?");
        return p;
    }
    // last_write_time's count: libstdc++'s clock counts nanoseconds from
    // 2174-01-01, libc++'s from 1970, MSVC's in 100 ns ticks from 1601.
#if defined(_MSC_VER)
    const long long count = (long long)(ns / 100 + 116444736000000000LL);
#elif defined(__APPLE__)
    const long long count = (long long)ns;
#else
    const long long count = (long long)ns - 6437664000LL * 1000000000LL;
#endif
    str_appendf(&p, ":%" PRIu64 ":%lld", size, count);
    return p;
}

Str tex_find_bundle(void) {
    Str none = STR_INIT;
    const char *e = getenv("MEP_TEX_BUNDLE");
    if (e && *e) return is_file(sv_from_cstr(e)) ? str_from_cstr(e) : none;
    Str self = tex_self_exe_path();
    if (self.len > 0) {
        const StrView dir = parent_path(str_view(&self));
        Str c1 = slash(parent_path(dir), "share/mep/tex/tex-bundle.mtb");
        Str c2 = slash(dir, "tex-bundle.mtb");
        Str found = STR_INIT;
        if (is_file(str_view(&c1))) found = str_from(str_view(&c1));
        else if (is_file(str_view(&c2))) found = str_from(str_view(&c2));
        str_free(&c1);
        str_free(&c2);
        str_free(&self);
        return found;
    }
    str_free(&self);
    return none;
}

Str tex_self_exe_path(void) {
    Str out = STR_INIT;
#if defined(_WIN32)
    wchar_t *buf = (wchar_t *)calloc(32768, sizeof *buf);
    if (!buf) return out;
    const DWORD len = GetModuleFileNameW(NULL, buf, 32768);
    if (len == 0 || len >= 32768) {
        free(buf);
        return out;
    }
    // std::filesystem::path::string(): the narrow (ANSI code page) spelling
    const int n = WideCharToMultiByte(CP_ACP, 0, buf, (int)len, NULL, 0, NULL, NULL);
    if (n > 0) {
        char *narrow = (char *)malloc((size_t)n);
        if (narrow) {
            WideCharToMultiByte(CP_ACP, 0, buf, (int)len, narrow, n, NULL, NULL);
            str_append_n(&out, narrow, (size_t)n);
            free(narrow);
        }
    }
    free(buf);
    return out;
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t size = sizeof buf;
    if (_NSGetExecutablePath(buf, &size) == 0) str_append_cstr(&out, buf);
    return out;
#else
    size_t cap = 256;
    for (;;) {
        char *buf = (char *)malloc(cap);
        if (!buf) return out;
        const ssize_t n = readlink("/proc/self/exe", buf, cap);
        if (n < 0) {
            free(buf);
            return out;
        }
        if ((size_t)n < cap) {
            str_append_n(&out, buf, (size_t)n);
            free(buf);
            return out;
        }
        free(buf);
        cap *= 2;
    }
#endif
}

long tex_process_id(void) {
#if defined(_WIN32)
    return (long)_getpid();
#else
    return (long)getpid();
#endif
}

static void set_err(Str *err, StrView a, const char *b, StrView c, const char *d) {
    str_clear(err);
    str_append(err, a);
    str_append_cstr(err, b);
    str_append(err, c);
    str_append_cstr(err, d);
}

Str tex_unpack_bundle(StrView bundle, StrView cache_dir, bool verbose, Str *err) {
    Str none = STR_INIT;
    // One directory per bundle file as it is now (path, size, time), so a
    // compile checks for it without reading the bundle; complete once
    // `.complete` is in it.
    Str abs = tex_absolute_path(bundle);
    Str stamp = tex_file_stamp(str_view(&abs));
    str_free(&abs);
    if (sv_ends_with(str_view(&stamp), SV_LIT(":?"))) {
        str_free(&stamp);
        set_err(err, SV_LIT(""), "cannot read the TeX bundle ", bundle, "");
        return none;
    }
    unsigned char md5[16];
    pdfcrypt_md5(str_view(&stamp), md5);
    str_free(&stamp);
    Str key = tex_hex(md5, sizeof md5);
    str_truncate(&key, 16);
    Str dir = str_from(cache_dir);
    str_append_cstr(&dir, "/bundle-");
    str_append(&dir, str_view(&key));
    Str complete = str_from(str_view(&dir));
    str_append_cstr(&complete, "/.complete");
    const bool done = is_file(str_view(&complete));
    str_free(&complete);
    if (done) {
        str_free(&key);
        return dir;
    }

    if (verbose) fprintf(stderr, "mep-tex: unpacking the TeX bundle into %s (once)\n", str_cstr(&dir));
    Str bpath = str_from(bundle);
    Str data = STR_INIT;
    const bool read = fs_read_file(str_cstr(&bpath), &data);
    str_free(&bpath);
    if (!read) {
        str_free(&data);
        str_free(&key);
        str_free(&dir);
        set_err(err, SV_LIT(""), "cannot read the TeX bundle ", bundle, "");
        return none;
    }
    const size_t magic_len = sizeof kMagic - 1;
    if (data.len < magic_len + 4 || memcmp(data.ptr, kMagic, magic_len) != 0) {
        str_free(&data);
        str_free(&key);
        str_free(&dir);
        set_err(err, bundle, " is not a TeX bundle", SV_LIT(""), "");
        return none;
    }
    Str tmp = str_from(str_view(&dir));
    str_appendf(&tmp, ".tmp%ld", tex_process_id());
    fs_remove_all(str_cstr(&tmp));
    if (!fs_mkdir_p(str_cstr(&tmp))) {
        set_err(err, SV_LIT(""), "cannot make ", str_view(&tmp), ": ");
        str_append_cstr(err, strerror(errno));
        str_free(&tmp);
        str_free(&data);
        str_free(&key);
        str_free(&dir);
        return none;
    }
    const uint32_t count = le32(data.ptr, magic_len);
    size_t i = magic_len + 4;
    StrMap listing;  // directory -> its files (a StrList), for ls-R
    strmap_init(&listing, sizeof(StrList));
    bool failed = false;
    for (uint32_t k = 0; k < count; k++) {
        if (i + 2 > data.len) break;
        const size_t name_len = (size_t)(unsigned char)data.ptr[i] | (size_t)(unsigned char)data.ptr[i + 1] << 8;
        i += 2;
        if (i + name_len + 13 > data.len) break;
        const StrView name = sv_make(data.ptr + i, name_len);
        i += name_len;
        const int method = (unsigned char)data.ptr[i];
        const uint32_t size = le32(data.ptr, i + 1), stored = le32(data.ptr, i + 5), crc = le32(data.ptr, i + 9);
        i += 13;
        if (i + stored > data.len || !safe_path(name)) {
            set_err(err, bundle, " is damaged (at ", name, ")");
            failed = true;
            break;
        }
        Str body = STR_INIT;
        if (method == 1) {
            if (!deflate_inflate_zlib((const unsigned char *)data.ptr + i, stored, &body)) str_clear(&body);
        } else {
            str_append_n(&body, data.ptr + i, stored);
        }
        i += stored;
        if (body.len != size || deflate_crc32(0, (const unsigned char *)body.ptr, body.len) != crc) {
            str_free(&body);
            set_err(err, bundle, " is damaged (", name, " does not check out)");
            failed = true;
            break;
        }
        Str out = str_from(str_view(&tmp));
        str_push(&out, '/');
        str_append(&out, name);
        Str parent = str_from(parent_path(str_view(&out)));
        fs_mkdir_p(str_cstr(&parent));
        str_free(&parent);
        const bool wrote = fs_write_file(str_cstr(&out), str_view(&body));
        str_free(&body);
        if (!wrote) {
            set_err(err, SV_LIT(""), "cannot write ", str_view(&out), "");
            str_free(&out);
            failed = true;
            break;
        }
        str_free(&out);
        const size_t sl = sv_rfind_char(name, '/');
        const StrView d = sl == SV_NPOS ? SV_LIT("") : sv_sub(name, 0, sl);
        const StrView base = sl == SV_NPOS ? name : sv_tail(name, sl + 1);
        bool added = false;
        StrList *names = (StrList *)strmap_put(&listing, d, &added);
        if (added) memset(names, 0, sizeof *names);
        strlist_push(names, base);
    }
    str_free(&data);
    str_free(&key);
    if (failed) {
        for (size_t k = 0; k < strmap_len(&listing); k++) strlist_free((StrList *)strmap_value_at(&listing, k));
        strmap_free(&listing);
        fs_remove_all(str_cstr(&tmp));
        str_free(&tmp);
        str_free(&dir);
        return none;
    }
    // ls-R, kpathsea's file list, so the tree is indexed without a walk
    {
        Str ls = str_from_cstr("% ls-R -- filename database for kpathsea; do not change this line." TEXT_NL);
        size_t *order = strmap_sorted_order(&listing);
        for (size_t k = 0; k < strmap_len(&listing); k++) {
            const StrList *names = (const StrList *)strmap_value_at(&listing, order[k]);
            str_append_cstr(&ls, TEXT_NL "./");
            str_append(&ls, strmap_key_at(&listing, order[k]));
            str_append_cstr(&ls, ":" TEXT_NL);
            for (size_t j = 0; j < names->len; j++) {
                str_append(&ls, str_view(&names->items[j]));
                str_append_cstr(&ls, TEXT_NL);
            }
        }
        free(order);
        Str p = slash(str_view(&tmp), "ls-R");
        fs_write_file(str_cstr(&p), str_view(&ls));
        str_free(&p);
        str_free(&ls);
    }
    for (size_t k = 0; k < strmap_len(&listing); k++) strlist_free((StrList *)strmap_value_at(&listing, k));
    strmap_free(&listing);
    {
        Str p = slash(str_view(&tmp), ".complete");
        Str text = str_from(bundle);
        str_append_cstr(&text, TEXT_NL);
        fs_write_file(str_cstr(&p), str_view(&text));
        str_free(&text);
        str_free(&p);
    }
    if (!fs_rename(str_cstr(&tmp), str_cstr(&dir))) {
        fs_remove_all(str_cstr(&tmp));  // unpacked meanwhile by another run
        str_free(&tmp);
        Str c = str_from(str_view(&dir));
        str_append_cstr(&c, "/.complete");
        const bool ok = is_file(str_view(&c));
        str_free(&c);
        if (!ok) {
            set_err(err, SV_LIT(""), "cannot store the TeX bundle in ", str_view(&dir), "");
            str_free(&dir);
            return none;
        }
        return dir;
    }
    str_free(&tmp);
    // Trees of older bundles are dead weight.
    StrList names = STRLIST_INIT;
    Str cd = str_from(cache_dir);
    if (fs_list_dir(str_cstr(&cd), &names)) {
        const StrView mine = sv_tail(str_view(&dir), cache_dir.len + 1);
        for (size_t k = 0; k < names.len; k++) {
            const StrView n = str_view(&names.items[k]);
            if (sv_starts_with(n, SV_LIT("bundle-")) && !sv_eq(n, mine) && sv_find(n, SV_LIT(".tmp"), 0) == SV_NPOS) {
                Str p = str_from(str_view(&cd));
                if (cd.len > 0 && cd.ptr[cd.len - 1] != '/') str_push(&p, '/');
                str_append(&p, n);
                fs_remove_all(str_cstr(&p));
                str_free(&p);
            }
        }
    }
    strlist_free(&names);
    str_free(&cd);
    return dir;
}
