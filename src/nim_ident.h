#ifndef MEP_NIM_IDENT_H
#define MEP_NIM_IDENT_H

#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NimIdentCache {
    StrMap entries;
    Arena spellings;
    Str normalized;
    int counter;
} NimIdentCache;

void nim_ident_init(NimIdentCache *cache);
void nim_ident_free(NimIdentCache *cache);

// Interning is style-insensitive after the first byte. The result keeps
// the first spelling and remains valid until the cache is freed.
StrView nim_ident_get(NimIdentCache *cache, StrView source, int *id);
void nim_ident_normalize(Str *out, StrView source);
bool nim_ident_equal(StrView a, StrView b);

#ifdef __cplusplus
}
#endif
#endif
