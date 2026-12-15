#ifndef MEP_TREESITTER_PARSE_CACHE_H
#define MEP_TREESITTER_PARSE_CACHE_H

#include "base/map.h"
#include <tree_sitter/api.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MepTsParseCache MepTsParseCache;

/* The caller serializes registry access and protects borrowed entries from removal. */
void mep_ts_parse_caches_init(StrMap *caches);
void mep_ts_parse_caches_free(StrMap *caches);
MepTsParseCache *mep_ts_parse_cache_get(StrMap *caches, StrView key);
void mep_ts_parse_cache_remove(StrMap *caches, StrView key);

/* The returned tree is borrowed until the next parse or removal for this entry. */
TSTree *mep_ts_parse_cached(MepTsParseCache *cache, const TSLanguage *language, StrView text);

/* Shared incrementally parsed trees. Removal requires the shared cache mutex. */
void mep_ts_shared_parse_cache_init(void);
TSTree *mep_ts_shared_parse(StrView key, const TSLanguage *language, StrView text);
void mep_ts_shared_parse_forget(StrView key);

#ifdef __cplusplus
}
#endif
#endif
