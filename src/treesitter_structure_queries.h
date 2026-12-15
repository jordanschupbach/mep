#ifndef MEP_TREESITTER_STRUCTURE_QUERIES_H
#define MEP_TREESITTER_STRUCTURE_QUERIES_H

#include "treesitter_queries.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Looks up an embedded outline query for a compiled-in grammar. */
const TsGrammarQuery *ts_structure_query(StrView filetype);

#ifdef __cplusplus
}
#endif
#endif
