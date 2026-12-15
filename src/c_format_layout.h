#ifndef MEP_C_FORMAT_LAYOUT_H
#define MEP_C_FORMAT_LAYOUT_H

#include "c_format.h"
#include "c_format_replacements.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtLayoutSink {
    void *context;
    bool (*begin_run)(void *context, size_t predicted, size_t token_count);
    bool (*edits)(void *context, const CFmtReplacementView *edits, size_t count);
} CFmtLayoutSink;

// Execute the layout passes. False indicates a
// source range failure, distinct from an early stop requested by the sink.
bool cfmt_layout_runs(StrView source, const CFmtOptions *options, bool use_crlf, CFmtLayoutSink sink);

#ifdef __cplusplus
}
#endif
#endif
