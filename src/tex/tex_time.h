#ifndef MEP_TEX_TIME_H
#define MEP_TEX_TIME_H

// Thread-safe broken-down time and the local UTC offset, on POSIX
// (gmtime_r/localtime_r/tm_gmtoff) and Windows (gmtime_s/localtime_s and
// the CRT's timezone settings), which spell all three differently.
// Defined in tex_time.c (C_MIGRATION_PLAN.md: no static inline bodies in
// headers), which asks for the POSIX declarations itself.

#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

void tex_utc_time(time_t t, struct tm *out);
void tex_local_time(time_t t, struct tm *out);
/** @brief Seconds east of UTC for @p local, a tex_local_time() result. */
long tex_utc_offset(const struct tm *local);

#ifdef __cplusplus
}
#endif

#endif
