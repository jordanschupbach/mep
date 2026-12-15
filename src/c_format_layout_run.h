#ifndef MEP_C_FORMAT_LAYOUT_RUN_H
#define MEP_C_FORMAT_LAYOUT_RUN_H

#include "c_format_annotated_line.h"
#include "c_format_layout.h"
#include "c_format_style.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtLayoutRun {
    CFmtLayoutLines lines;
    CFmtReplacements replacements;
    ARRAY(CFmtReplacementView) views;
} CFmtLayoutRun;

typedef struct CFmtLayoutRunOps {
    const void *context;
    CFmtReplacements (*format)(const void *context, const CFmtLayoutLines *lines);
} CFmtLayoutRunOps;

bool cfmt_layout_run(CFmtLayoutRun *run, const CFmtLayoutRunOps *ops, const CFmtStyle *style, const CFmtUnwrappedLines *unwrapped,
                     size_t predicted, size_t token_count, CFmtLayoutSink sink);
void cfmt_layout_run_free(CFmtLayoutRun *run);

typedef struct CFmtLayoutSourceRun {
    StrView source;
    const CFmtStyle *style;
    bool crlf;
    size_t token_count, predicted;
    CFmtLayoutSink sink;
    const CFmtUnwrappedLines *unwrapped;
    CFmtLayoutRun *run;
} CFmtLayoutSourceRun;

bool cfmt_layout_parse_source(StrView source, const CFmtOptions *options, bool crlf, CFmtLayoutSink sink,
                              void *context, bool (*consume)(void *, const CFmtLayoutSourceRun *));

#ifdef __cplusplus
}
#endif
#endif
