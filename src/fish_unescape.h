#ifndef MEP_FISH_UNESCAPE_H
#define MEP_FISH_UNESCAPE_H

#include <stdbool.h>
#include <uchar.h>

#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(char32_t) FishUnescaped;

/* Reuse a zero-initialized buffer. On an invalid escape it retains the decoded prefix. */
bool fish_unescape(const char32_t *input, size_t len, bool special, bool allow_incomplete,
                   bool no_backslashes, FishUnescaped *result);
void fish_unescaped_free(FishUnescaped *out);

#ifdef __cplusplus
}
#endif
#endif
