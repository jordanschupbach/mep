#ifndef MEP_TS_GENERATE_RENDER_LEX_METADATA_H
#define MEP_TS_GENERATE_RENDER_LEX_METADATA_H

#include "rule_view.h"
#include "token_set.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef StrView (*TsRenderSymbolName)(const void *context, TsRuleSymbol symbol);

typedef struct TsRenderReserved {
    ARRAY(const TsTokenSet *) sets;
    ARRAY(size_t) ids;
    size_t max_size;
} TsRenderReserved;

// The layout borrows the word sets until it is freed.
void ts_render_reserved_init(TsRenderReserved *layout, const TsTokenSet *const *states, size_t count);
void ts_render_reserved_free(TsRenderReserved *layout);

typedef struct TsRenderLexMode {
    size_t lex_state, external_state;
    bool end_of_extra;
} TsRenderLexMode;

void ts_render_lex_modes(const TsRenderLexMode *modes, size_t count, const TsRenderReserved *reserved,
                         bool with_reserved, Str *out);
void ts_render_reserved_words(const TsRenderReserved *reserved, const void *context, TsRenderSymbolName name, Str *out);

typedef struct TsRenderExternal {
    StrView identifier;
    TsRuleSymbol symbol;
} TsRenderExternal;

void ts_render_external_scanner(const TsRenderExternal *tokens, size_t token_count,
                                const TsTokenSet *const *states, size_t state_count,
                                const void *context, TsRenderSymbolName name, Str *out);

#ifdef __cplusplus
}
#endif

#endif
