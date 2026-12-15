#ifndef MEP_C_FORMAT_CONTINUATION_H
#define MEP_C_FORMAT_CONTINUATION_H

#include "c_format_annotated_line.h"
#include "c_format_indent_state.h"
#include "c_format_whitespace_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtContinuationState {
    CFmtIndentState fields;
    CFmtIndentStack stack;
    CFmtTokenFields *next;
    const CFmtAnnotatedLineFields *line;
} CFmtContinuationState;

typedef struct CFmtContinuation {
    StrView source;
    const CFmtStyle *style;
    CFmtWhitespaceRuntime *whitespace;
} CFmtContinuation;

void cfmt_continuation_copy(CFmtContinuationState *destination, const CFmtContinuationState *source);
void cfmt_continuation_free(CFmtContinuationState *state);
CFmtContinuationState cfmt_continuation_initial(const CFmtContinuation *indent, unsigned first_indent,
                                                unsigned first_column, const CFmtAnnotatedLineFields *line,
                                                bool dry_run);
bool cfmt_continuation_can_break(const CFmtContinuationState *state);
bool cfmt_continuation_must_break(const CFmtContinuation *indent, const CFmtContinuationState *state);
unsigned cfmt_continuation_add(const CFmtContinuation *indent, CFmtContinuationState *state, bool newline,
                               bool dry_run, unsigned extra_spaces);

#ifdef __cplusplus
}
#endif

#endif
