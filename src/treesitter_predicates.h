#ifndef MEP_TREESITTER_PREDICATES_H
#define MEP_TREESITTER_PREDICATES_H

#include "base/str.h"
#include <tree_sitter/api.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Unknown predicates and predicates with unavailable operands pass through. */
bool mep_ts_eval_predicates(const TSQuery *query, const TSQueryMatch *match, StrView source);

#ifdef __cplusplus
}
#endif
#endif
