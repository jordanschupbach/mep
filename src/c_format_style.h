#ifndef MEP_C_FORMAT_STYLE_H
#define MEP_C_FORMAT_STYLE_H

#include "c_format.h"
#include "c_format_spacing.h"
#include "c_format_whitespace.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CFmtShortFunctionStyle {
    CFMT_SHORT_FUNCTION_NONE,
    CFMT_SHORT_FUNCTION_INLINE_ONLY,
    CFMT_SHORT_FUNCTION_EMPTY,
    CFMT_SHORT_FUNCTION_INLINE,
    CFMT_SHORT_FUNCTION_ALL,
} CFmtShortFunctionStyle;

typedef enum CFmtShortBlockStyle {
    CFMT_SHORT_BLOCK_NEVER,
    CFMT_SHORT_BLOCK_EMPTY,
    CFMT_SHORT_BLOCK_ALWAYS,
} CFmtShortBlockStyle;

// The layout options used by the C formatter's LLVM-style rules.
typedef struct CFmtStyle {
    unsigned ColumnLimit;
    unsigned IndentWidth;
    unsigned ContinuationIndentWidth;
    unsigned TabWidth;
    CFmtTabStyle UseTab;
    unsigned MaxEmptyLinesToKeep;
    bool KeepEmptyLinesAtStartOfBlock;
    bool IndentCaseLabels;
    bool IndentGotoLabels;
    bool AllowShortEnumsOnASingleLine;
    CFmtShortFunctionStyle AllowShortFunctionsOnASingleLine;
    bool AllowShortIfStatementsOnASingleLine;
    bool AllowShortLoopsOnASingleLine;
    bool AllowShortCaseLabelsOnASingleLine;
    CFmtShortBlockStyle AllowShortBlocksOnASingleLine;
    // Brace wrapping (BS_Attach: nothing wraps).
    bool BraceWrappingAfterFunction;
    bool BraceWrappingAfterStruct;
    bool BraceWrappingAfterUnion;
    bool BraceWrappingAfterEnum;
    bool BraceWrappingAfterControlStatement;  // BWACS_Never
    bool BraceWrappingBeforeElse;
    bool BraceWrappingBeforeWhile;
    bool BraceWrappingAfterExternBlock;
    bool BraceWrappingAfterCaseLabel;
    bool BraceWrappingSplitEmptyFunction;
    bool BraceWrappingSplitEmptyRecord;
    CFmtPointerAlignment PointerAlignment;
    bool SpaceAfterCStyleCast;
    bool SpaceBeforeAssignmentOperators;
    CFmtParensSpacing SpaceBeforeParens;
    unsigned SpacesBeforeTrailingComments;
    bool AlignTrailingComments;
    bool AlignEscapedNewlinesRight;  // ENAS_Right; false is ENAS_Left
    bool AlignOperands;              // OAS_Align
    bool BinPackArguments;
    bool BinPackParameters;
    bool AllowAllArgumentsOnNextLine;
    bool AllowAllParametersOfDeclarationOnNextLine;
    bool BreakBeforeTernaryOperators;
    bool BreakStringLiterals;
    bool ReflowComments;
    bool BreakAdjacentStringLiterals;
    unsigned PenaltyBreakAssignment;
    unsigned PenaltyBreakBeforeFirstCallParameter;
    unsigned PenaltyBreakBeforeMemberAccess;
    unsigned PenaltyBreakComment;
    unsigned PenaltyBreakFirstLessLess;
    unsigned PenaltyBreakOpenParenthesis;
    unsigned PenaltyBreakScopeResolution;
    unsigned PenaltyBreakString;
    unsigned PenaltyBreakTemplateDeclaration;
    unsigned PenaltyExcessCharacter;
    unsigned PenaltyIndentedWhitespace;
    unsigned PenaltyReturnTypeOnItsOwnLine;
} CFmtStyle;

CFmtStyle cfmt_style(const CFmtOptions *options);

#ifdef __cplusplus
}
#endif
#endif
