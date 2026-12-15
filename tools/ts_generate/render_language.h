#ifndef MEP_TS_GENERATE_RENDER_LANGUAGE_H
#define MEP_TS_GENERATE_RENDER_LANGUAGE_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsRenderLanguage {
    StrView name, keyword;
    size_t abi, states, large_states, lexer_states, symbols, aliases, tokens, external_tokens;
    size_t fields, max_alias_length, reserved_sets, max_reserved_size, productions, supertypes;
    uint8_t major, minor, patch;
} TsRenderLanguage;

void ts_render_language_header(const TsRenderLanguage *language, Str *out);
void ts_render_language_export(const TsRenderLanguage *language, Str *out);

#ifdef __cplusplus
}
#endif

#endif
