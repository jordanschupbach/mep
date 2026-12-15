#ifndef MEP_C_FORMAT_ANNOTATED_LINE_H
#define MEP_C_FORMAT_ANNOTATED_LINE_H

#include "c_format_annotation_pass.h"
#include "c_format_token_fields.h"
#include "c_format_unwrapped.h"

struct CFmtAnnotatedLineFields {
    CFmtTokenFields *First, *Last;
    CFmtLayoutLines Children;
    CFmtLineType Type;
    unsigned Level, PPLevel;
    size_t MatchingOpeningBlockLineIndex, MatchingClosingBlockLineIndex;
    bool InPPDirective, InPragmaDirective, InMacroBody, MustBeDeclaration, MightBeFunctionDecl;
    bool IsMultiVariableDeclStmt, Computed, ReturnTypeWrapped, IsContinuation;
    unsigned FirstStartColumn;

};

#ifdef __cplusplus
extern "C" {
#endif

CFmtAnnotatedLineFields *cfmt_annotated_line_create(const CFmtUnwrappedLine *source);
void cfmt_layout_lines_free(CFmtLayoutLines *lines);

#ifdef __cplusplus
}
#endif

#endif
