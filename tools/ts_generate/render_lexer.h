#ifndef MEP_TS_GENERATE_RENDER_LEXER_H
#define MEP_TS_GENERATE_RENDER_LEXER_H

#include "base/str.h"
#include "lex_dfa.h"
#include "render_lex_metadata.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsRenderLexEdge {
    const TsCharSet *characters;
    size_t target;
    bool main_token;
} TsRenderLexEdge;

typedef struct TsRenderLexState {
    StrView accept;
    size_t eof_target; // SIZE_MAX if absent.
    const TsRenderLexEdge *edges;
    size_t count;
} TsRenderLexState;

typedef struct TsRenderLexCharset {
    StrView name;
    const TsCharSet *characters;
    bool used;
} TsRenderLexCharset;

// Records which character sets are referenced by the emitted function.
void ts_render_lex_function(StrView name, const TsRenderLexState *states, size_t count,
                            TsRenderLexCharset *sets, size_t set_count, Str *out);
void ts_render_lex_dfa(StrView name, const TsLexDfaStates *dfa, TsRenderSymbolName symbol_name, const void *context,
                       TsRenderLexCharset *sets, size_t set_count, Str *out);
void ts_render_lex_charsets(const TsRenderLexCharset *sets, size_t count, Str *out);

typedef struct TsRenderCharsetName {
    size_t terminal; // SIZE_MAX for an extra character set.
    StrView symbol_id;
} TsRenderCharsetName;

// Each output string is initialized by the caller.
void ts_render_charset_names(const TsRenderCharsetName *sets, size_t count, Str *names);

#ifdef __cplusplus
}
#endif

#endif
