#ifndef MEP_VB_FORMAT_H
#define MEP_VB_FORMAT_H

// mep's own Visual Basic (VB.NET) formatter: the builtin behind `gf` in a
// .vb buffer (mep.format_vb) and textDocument/formatting in mep-vb-lsp.
//
// It changes only whitespace and keyword casing, never line breaks:
//   - block structure re-indented (Namespace/Module/Class/Structure/
//     Interface/Enum, Sub/Function/Operator/Property/Get/Set/Custom Event,
//     If/ElseIf/Else, Select Case/Case, For/For Each/Next, While, Do/Loop,
//     Try/Catch/Finally, Using, With, SyncLock, multi-line lambdas);
//     continuation lines (explicit ` _` or implicit) one level per line that
//     opened an unclosed bracket, at least one;
//   - reserved keywords in VB's canonical casing (`end sub` -> `End Sub`),
//     contextual ones only where they are keywords (`Option Strict On`);
//   - one space around binary operators and after commas, none inside
//     brackets, before `(` of a call or after a unary minus.
// Comments, strings (also multi-line and interpolated ones), directives and
// line continuations are kept. The output is lexed again and must hold the
// same tokens as the input (keywords compared ignoring case); otherwise
// Format refuses with an error. Formatting its own output changes nothing.

#include "vb_format_lex.h"

typedef struct VbFormatOptions {
    int width, indent;
} VbFormatOptions;

typedef struct VbFormatResult {
    Str text, error;
    int error_line;
    bool ok;
} VbFormatResult;

/* A null options pointer uses defaults. Release results with vb_format_result_free. */
VbFormatResult vb_format_source(StrView source, const VbFormatOptions *options);
void vb_format_result_free(VbFormatResult *result);

#endif  // MEP_VB_FORMAT_H
