#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // tm_gmtoff, access()
#endif

#include "platform_compat.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

#if defined(_WIN32)
struct tm *localtime_r(const time_t *time, struct tm *result) { return localtime_s(result, time) == 0 ? result : NULL; }
struct tm *gmtime_r(const time_t *time, struct tm *result) { return gmtime_s(result, time) == 0 ? result : NULL; }
time_t timegm(struct tm *tm) { return _mkgmtime(tm); }
int setenv(const char *name, const char *value, int overwrite) {
    if (!overwrite && getenv(name) != NULL) return 0;
    return _putenv_s(name, value) == 0 ? 0 : -1;
}
int unsetenv(const char *name) { return _putenv_s(name, "") == 0 ? 0 : -1; }
#endif

long platform_gmt_offset_seconds(const struct tm *tm) {
#if defined(_WIN32)
    struct tm local = *tm;
    local.tm_isdst = -1;
    const time_t as_local = mktime(&local);
    if (as_local == (time_t)-1) return 0;
    struct tm utc = *tm;
    utc.tm_isdst = 0;
    const time_t as_utc = _mkgmtime(&utc);
    if (as_utc == (time_t)-1) return 0;
    return (long)(as_utc - as_local);
#else
    return (long)tm->tm_gmtoff;
#endif
}

// Splits a PATH-shaped variable (into `out`) on the platform's own separator. Empty
// entries are dropped rather than treated as "the current directory",
// which is the POSIX reading of them but a well-known way to pick up the
// wrong binary.
static void split_search_path(const char *value, char separator, StrList *out) {
    if (value == NULL) return;
    StrView rest = sv_from_cstr(value), entry;
    while (sv_split_next(&rest, separator, &entry))
        if (entry.len > 0) strlist_push(out, entry);
}

#if defined(_WIN32)
bool platform_program_on_path(const char *program) {
    if (program == NULL || *program == '\0') return false;
    // PATHEXT is the list of extensions the shell will append when
    // resolving a bare command name; ".COM;.EXE;.BAT;.CMD" is the
    // long-standing default if it is somehow unset. The empty string is
    // tried first so a name given with its extension already attached
    // ("ffmpeg.exe") still resolves.
    StrList extensions = STRLIST_INIT;
    strlist_push(&extensions, SV_LIT(""));
    const char *pathext = getenv("PATHEXT");
    split_search_path(pathext != NULL ? pathext : ".COM;.EXE;.BAT;.CMD", ';', &extensions);
    StrList dirs = STRLIST_INIT;
    split_search_path(getenv("PATH"), ';', &dirs);
    bool found = false;
    for (size_t d = 0; d < dirs.len && !found; d++) {
        for (size_t e = 0; e < extensions.len && !found; e++) {
            Str candidate = str_from(str_view(&dirs.items[d]));
            str_push(&candidate, '\\');
            str_append_cstr(&candidate, program);
            str_append(&candidate, str_view(&extensions.items[e]));
            // Mode 0 is "does it exist", the only question worth asking:
            // Windows has no execute permission bit, so a file found under
            // a PATHEXT extension is by definition runnable.
            found = _access(str_cstr(&candidate), 0) == 0;
            str_free(&candidate);
        }
    }
    strlist_free(&dirs);
    strlist_free(&extensions);
    return found;
}

bool platform_is_executable_file(StrView path) {
    if (path.len == 0) return false;
    Str p = str_from(path);
    const bool ok = _access(str_cstr(&p), 0) == 0;
    str_free(&p);
    return ok;
}
#else
bool platform_program_on_path(const char *program) {
    if (program == NULL || *program == '\0') return false;
    StrList dirs = STRLIST_INIT;
    split_search_path(getenv("PATH"), ':', &dirs);
    bool found = false;
    for (size_t d = 0; d < dirs.len && !found; d++) {
        Str candidate = str_from(str_view(&dirs.items[d]));
        str_push(&candidate, '/');
        str_append_cstr(&candidate, program);
        found = access(str_cstr(&candidate), X_OK) == 0;
        str_free(&candidate);
    }
    strlist_free(&dirs);
    return found;
}

bool platform_is_executable_file(StrView path) {
    if (path.len == 0) return false;
    Str p = str_from(path);
    const bool ok = access(str_cstr(&p), X_OK) == 0;
    str_free(&p);
    return ok;
}
#endif
