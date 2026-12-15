#ifndef MEP_CSHARP_FORMAT_INDENTATION_H
#define MEP_CSHARP_FORMAT_INDENTATION_H

#include <stddef.h>

#include "csharp_format_intervals.h"
#include "csharp_format_operations.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsFormatIndentationEntry CsFormatIndentationEntry;

typedef struct CsFormatIndentation {
    CsFormatIntervals entries;
    CsFormatIntervals relative;
    CsFormatIndentationEntry* allocations;
} CsFormatIndentation;

typedef struct {
    CsFormatToken (*first_on_line)(const void* context, CsFormatToken token);
    int (*full_start)(CsFormatToken token);
    bool (*condition_anchor)(const void* context, CsFormatToken base, CsFormatToken effective);
    int (*column)(const void* context, CsFormatToken token);
} CsFormatIndentationOps;

void cs_format_sort_indents(CsFormatIndent* entries, size_t count);
bool cs_format_indentation_init(CsFormatIndentation* state, CsTextSpan document);
void cs_format_indentation_destroy(CsFormatIndentation* state);
bool cs_format_indentation_add(CsFormatIndentation* state, const CsFormatIndent* operation, int size,
                                 const void* context, const CsFormatIndentationOps* ops);
int cs_format_indentation_at(const CsFormatIndentation* state, int position, int size, const void* context,
                              const CsFormatIndentationOps* ops);
void cs_format_relative_indents(const CsFormatIndentation* state, void* context,
                                 void (*visit)(void*, const CsFormatIndent*));

#ifdef __cplusplus
}
#endif

#endif
