// Checked number parses with the std::sto* failure cases. See ui_parse.h.

#include "ui_parse.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>

// Like the standard library's own implementation, errno is saved and
// restored around the call so a caller's errno is left as it was.

bool ui_parse_float(const char *s, float *out) {
    const int saved = errno;
    errno = 0;
    char *end = NULL;
    const float v = strtof(s, &end);
    const bool ok = end != s && errno != ERANGE;
    if (errno == 0) errno = saved;
    if (ok) *out = v;
    return ok;
}

bool ui_parse_long(const char *s, long *out) {
    const int saved = errno;
    errno = 0;
    char *end = NULL;
    const long v = strtol(s, &end, 10);
    const bool ok = end != s && errno != ERANGE;
    if (errno == 0) errno = saved;
    if (ok) *out = v;
    return ok;
}

bool ui_parse_int(const char *s, int *out) {
    long v = 0;
    if (!ui_parse_long(s, &v) || v < INT_MIN || v > INT_MAX) return false;
    *out = (int)v;
    return true;
}
