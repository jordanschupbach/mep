#ifndef MEP_CSHARP_FORMAT_CONTEXT_H
#define MEP_CSHARP_FORMAT_CONTEXT_H

#include "csharp_format_indentation.h"
#include "csharp_format_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsFormatContext CsFormatContext;

CsFormatContext* cs_format_context_create(void);
void cs_format_context_destroy(CsFormatContext* context);
CsFormatIndentation* cs_format_context_indentation(CsFormatContext* context);
bool cs_format_context_suppress(CsFormatContext* context, const CsFormatSuppress* operation, bool same_line);
bool cs_format_context_disabled(const CsFormatContext* context, CsTextSpan span);
bool cs_format_context_suppressed(const CsFormatContext* context, CsTextSpan span, bool wrapping);
bool cs_format_context_anchor(CsFormatContext* state, const CsFormatAnchor* operation, const void* context,
                              CsFormatToken (*first_on_line)(const void*, CsFormatToken),
                              int (*original_column)(const void*, CsFormatToken));
int cs_format_context_anchor_delta(const CsFormatContext* state, int position, const void* context,
                                  int (*column)(const void*, CsFormatToken));

typedef struct {
    CsFormatToken (*token)(void* context, int index);
    CsFormatTokenData (*data)(void* context, CsFormatToken token);
    CsFormatTokenData (*previous)(void* context, CsFormatTokenData token);
    CsFormatToken (*first_on_line)(void* context, CsFormatToken token);
    bool (*original_same_line)(void* context, CsFormatToken left, CsFormatToken right);
    const CsFormatTriviaState* (*trivia)(void* context, int pair);
    bool (*spacing_suppressed)(void* context, int pair);
    int (*anchor_delta)(void* context, CsFormatToken token);
    int (*column)(void* context, CsFormatToken token);
    void (*indent)(void* context, int pair, int indentation);
} CsFormatAnchorOps;

void cs_format_context_apply_anchors(CsFormatContext* state, const CsFormatPairOps* pairs, int count,
                                     void* context, const CsFormatAnchorOps* ops);

#ifdef __cplusplus
}
#endif

#endif
