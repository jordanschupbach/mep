#ifndef MEP_TS_GENERATE_RENDER_PARSE_TABLE_H
#define MEP_TS_GENERATE_RENDER_PARSE_TABLE_H

#include "render_table.h"
#include "minimize_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TsRenderParseRow {
    const void *terminals, *gotos;
    size_t terminal_count, goto_count;
} TsRenderParseRow;

typedef struct TsRenderParseTerminal {
    TsRuleSymbol symbol;
    size_t order; // Zero for symbols without an explicit order.
    TsRenderActionList actions;
} TsRenderParseTerminal;

typedef struct TsRenderParseGoto {
    TsRuleSymbol symbol;
    size_t target;
    bool shift_extra;
} TsRenderParseGoto;

typedef struct TsRenderParseInput {
    const void *context;
    size_t count, dense_count;
    TsRenderParseRow (*row)(const void *context, size_t state);
    TsRenderParseTerminal (*terminal)(const void *context, const void *entries, size_t index);
    TsRenderParseGoto (*go_to)(const void *entries, size_t index);
    TsReadRenderAction action;
    StrView (*symbol_id)(const void *context, TsRuleSymbol symbol);
} TsRenderParseInput;

void ts_render_parse_table(const TsRenderParseInput *input, Str *out);
void ts_render_parse_rows(const TsParseRows *rows, size_t dense_count, const void *context,
                          size_t (*symbol_order)(const void *, TsRuleSymbol),
                          StrView (*symbol_id)(const void *, TsRuleSymbol), Str *out);

#ifdef __cplusplus
}
#endif

#endif
