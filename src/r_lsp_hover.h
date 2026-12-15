#ifndef MEP_R_LSP_HOVER_H
#define MEP_R_LSP_HOVER_H

#include "r_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str text, help_topic, help_package, help_fallback_topic;
    StrList help_packages;
    RLexRange range;
    bool found, help_member;
} RHover;

RHover r_lsp_hover(const StrView *lines, size_t count, int line, int col);
void r_lsp_hover_free(RHover *hover);

#ifdef __cplusplus
}
#endif
#endif
