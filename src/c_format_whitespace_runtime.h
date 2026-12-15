#ifndef MEP_C_FORMAT_WHITESPACE_RUNTIME_H
#define MEP_C_FORMAT_WHITESPACE_RUNTIME_H

#include "c_format_style.h"
#include "c_format_token_fields.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtWhitespaceRuntime {
    StrView source;
    CFmtWhitespaceStyle style;
    CFmtWhitespaceChanges changes;
} CFmtWhitespaceRuntime;

CFmtWhitespaceRuntime cfmt_whitespace_runtime(StrView source, const CFmtStyle *style, bool crlf);
void cfmt_whitespace_replace(CFmtWhitespaceRuntime *runtime, CFmtTokenFields *token, unsigned newlines,
                             unsigned spaces, unsigned column, bool aligned, bool directive);
void cfmt_whitespace_preserve(CFmtWhitespaceRuntime *runtime, const CFmtTokenFields *token, bool directive);
void cfmt_whitespace_replace_inside(CFmtWhitespaceRuntime *runtime, const CFmtTokenFields *token,
                                    unsigned offset, unsigned length, StrView postfix, StrView prefix,
                                    bool directive, unsigned newlines, int spaces);
CFmtReplacements cfmt_whitespace_finish(CFmtWhitespaceRuntime *runtime);
void cfmt_whitespace_runtime_free(CFmtWhitespaceRuntime *runtime);

#ifdef __cplusplus
}
#endif

#endif
