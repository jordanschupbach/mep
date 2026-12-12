#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE  // gmtime_r, localtime_r, tm_gmtoff
#endif

#include "tex/tex_time.h"


void tex_utc_time(time_t t, struct tm *out) {
#if defined(_WIN32)
    gmtime_s(out, &t);
#else
    gmtime_r(&t, out);
#endif
}

void tex_local_time(time_t t, struct tm *out) {
#if defined(_WIN32)
    localtime_s(out, &t);
#else
    localtime_r(&t, out);
#endif
}

long tex_utc_offset(const struct tm *local) {
#if defined(_WIN32)
    long tz = 0;
    _get_timezone(&tz);  // seconds west of UTC, standard time
    long off = -tz;
    if (local->tm_isdst > 0) {
        long dst = 0;
        _get_dstbias(&dst);  // negative: daylight time is that much further east
        off -= dst;
    }
    return off;
#else
    return local->tm_gmtoff;
#endif
}
