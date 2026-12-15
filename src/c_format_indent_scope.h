#ifndef MEP_C_FORMAT_INDENT_SCOPE_H
#define MEP_C_FORMAT_INDENT_SCOPE_H

#include "c_format_indent_break.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtIndentFrame {
    const void *Tok;
    unsigned Indent;
    unsigned LastSpace;
    unsigned NestedBlockIndent;
    unsigned FirstLessLess;
    unsigned QuestionColumn;
    unsigned ColonPos;
    unsigned StartOfFunctionCall;
    unsigned StartOfArraySubscripts;
    unsigned CallContinuation;
    unsigned VariablePos;
    bool IsAligned;
    bool BreakBeforeClosingBrace;
    bool AvoidBinPacking;
    bool BreakBeforeParameter;
    bool NoLineBreak;
    bool NoLineBreakInOperand;
    bool LastOperatorWrapped;
    bool ContainsLineBreak;
    bool ContainsUnwrappedBuilder;
    bool AlignColons;
    bool ObjCSelectorNameFound;
    bool HasMultipleNestedBlocks;
    bool NestedBlockInlined;
    bool IsChainedConditional;
    bool IsWrappedConditional;
    bool UnindentOperator;
} CFmtIndentFrame;

CFmtIndentFrame cfmt_indent_frame(const void *opener, unsigned indent, unsigned last_space,
                                 bool avoid_bin_packing, bool no_line_break);

typedef struct CFmtFakeScope {
    CFmtIndentBreakToken previous;
    unsigned column, continuation_width;
    const CFmtIndentFrame *parent;
    bool has_previous, align_operands, newline, trailing_comment, unary_operator, generic_selection;
} CFmtFakeScope;

CFmtIndentFrame cfmt_indent_fake_scope(CFmtIndentFrame frame, const CFmtFakeScope *scope,
                                     CFmtPrecedence precedence, bool first);

typedef struct CFmtRealScope {
    CFmtIndentDescribe describe;
    const void *current, *context;
    unsigned (*matching_length)(const void *context, const void *opener);
    unsigned column, indent_width, continuation_width, column_limit, directive_limit;
    bool bin_pack_arguments, bin_pack_parameters, declaration;
} CFmtRealScope;

CFmtIndentFrame cfmt_indent_open_scope(const CFmtIndentFrame *frame, const CFmtRealScope *scope);
bool cfmt_indent_pop_scope(CFmtIndentBreakToken current, bool first, size_t depth);
void cfmt_indent_close_scope(CFmtIndentFrame *frame, const CFmtRealScope *scope);

#ifdef __cplusplus
}
#endif

#endif
