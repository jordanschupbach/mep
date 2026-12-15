#ifndef MEP_TREESITTER_DYNAMIC_H
#define MEP_TREESITTER_DYNAMIC_H

#include <tree_sitter/api.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The caller serializes access. Results, including misses, are cached. */
const TSLanguage *mep_ts_load_dynamic_language(const char *canonical_name);

#ifdef __cplusplus
}
#endif
#endif
