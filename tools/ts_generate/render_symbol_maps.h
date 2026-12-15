#ifndef MEP_TS_GENERATE_RENDER_SYMBOL_MAPS_H
#define MEP_TS_GENERATE_RENDER_SYMBOL_MAPS_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsRenderAliasEntry {
    size_t nonterminal;
    StrView symbol, canonical, alias;
} TsRenderAliasEntry;

typedef struct TsRenderSupertype {
    StrView symbol;
    StrView *subtypes;
    size_t count;
} TsRenderSupertype;

// Sorts the alias entries by nonterminal and alias identifier.
void ts_render_alias_map(TsRenderAliasEntry *entries, size_t count, Str *out);
void ts_render_primary_states(const size_t *cores, size_t count, Str *out);
// Parent symbols are supplied in order. Subtype arrays are sorted and compacted.
void ts_render_supertypes(TsRenderSupertype *rows, size_t count, Str *out);

#ifdef __cplusplus
}
#endif

#endif
