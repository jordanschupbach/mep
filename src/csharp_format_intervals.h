#ifndef MEP_CSHARP_FORMAT_INTERVALS_H
#define MEP_CSHARP_FORMAT_INTERVALS_H

#include <stdbool.h>

#include "csharp_text_span.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsFormatIntervalNode CsFormatIntervalNode;

typedef struct CsFormatIntervals {
    CsFormatIntervalNode* root;
} CsFormatIntervals;

bool cs_format_interval_add(CsFormatIntervals* tree, CsTextSpan span, const void* value);
void cs_format_intervals_destroy(CsFormatIntervals* tree);
const void* cs_format_interval_containing(const CsFormatIntervals* tree, int start, int length, bool exclusive);
bool cs_format_interval_has_span(const CsFormatIntervals* tree, CsTextSpan span);
bool cs_format_interval_intersects(const CsFormatIntervals* tree, int start, int length);
void cs_format_intervals_in_order(const CsFormatIntervals* tree, void* context, void (*visit)(void*, const void*));

#ifdef __cplusplus
}
#endif

#endif
