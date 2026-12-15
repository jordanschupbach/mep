#ifndef MEP_JAVA_GJF_OUTPUT_H
#define MEP_JAVA_GJF_OUTPUT_H

#include "java_gjf_input.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JavaGjfBreakTag {
    bool recorded, taken;
} JavaGjfBreakTag;

typedef enum JavaGjfBlankKind {
    JAVA_GJF_BLANK_YES, JAVA_GJF_BLANK_NO, JAVA_GJF_BLANK_PRESERVE, JAVA_GJF_BLANK_CONDITIONAL,
} JavaGjfBlankKind;

typedef struct JavaGjfOutput {
    ARRAY(Str) lines;
    ARRAY(JavaGjfRange) ranges, partial_ranges;
    Str line, spaces;
    IntMap blank_lines;
    int input_line, last_token, pending_newlines;
} JavaGjfOutput;

typedef struct JavaGjfEdit {
    int lo, hi;
    Str text;
} JavaGjfEdit;

typedef ARRAY(JavaGjfEdit) JavaGjfEdits;

void java_gjf_output_init(JavaGjfOutput *out);
void java_gjf_output_blank(JavaGjfOutput *out, int token, JavaGjfBlankKind kind,
                           const JavaGjfBreakTag *const *tags, size_t count);
void java_gjf_output_mark(JavaGjfOutput *out, int lo, int hi);
bool java_gjf_output_edits(const JavaGjfOutput *out, const JavaGjfInput *input, StrView separator,
                           const JavaGjfRange *requests, size_t count, JavaGjfEdits *edits);

typedef struct JavaGjfEditView {
    int lo, hi;
    StrView text;
} JavaGjfEditView;

bool java_gjf_apply_edits(StrView input, JavaGjfEditView *edits, size_t count, Str *result);
void java_gjf_edits_free(JavaGjfEdits *edits);

void java_gjf_output_append(JavaGjfOutput *out, const JavaGjfInput *input, StrView text, JavaGjfRange range);
void java_gjf_output_indent(JavaGjfOutput *out, size_t indent);
void java_gjf_output_flush(JavaGjfOutput *out, int token_count);
JavaGjfRange java_gjf_output_range(const JavaGjfOutput *out, int line);
void java_gjf_output_free(JavaGjfOutput *out);

#ifdef __cplusplus
}
#endif
#endif
