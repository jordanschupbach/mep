#include "c_format_style.h"

#include "c_format_token_traits.h"

CFmtStyle cfmt_style(const CFmtOptions *options) {
    CFmtStyle style = {
        .ColumnLimit = 80,
        .IndentWidth = 2,
        .ContinuationIndentWidth = 4,
        .TabWidth = 8,
        .MaxEmptyLinesToKeep = 1,
        .KeepEmptyLinesAtStartOfBlock = true,
        .IndentGotoLabels = true,
        .AllowShortEnumsOnASingleLine = true,
        .AllowShortFunctionsOnASingleLine = CFMT_SHORT_FUNCTION_ALL,
        .BraceWrappingSplitEmptyFunction = true,
        .BraceWrappingSplitEmptyRecord = true,
        .PointerAlignment = CFMT_POINTER_RIGHT,
        .SpaceBeforeAssignmentOperators = true,
        .SpaceBeforeParens = CFMT_PARENS_CONTROL_STATEMENTS,
        .SpacesBeforeTrailingComments = 1,
        .AlignTrailingComments = true,
        .AlignEscapedNewlinesRight = true,
        .AlignOperands = true,
        .BinPackArguments = true,
        .BinPackParameters = true,
        .AllowAllArgumentsOnNextLine = true,
        .AllowAllParametersOfDeclarationOnNextLine = true,
        .BreakBeforeTernaryOperators = true,
        .BreakStringLiterals = true,
        .ReflowComments = true,
        .BreakAdjacentStringLiterals = true,
        .PenaltyBreakAssignment = CFMT_PREC_ASSIGNMENT,
        .PenaltyBreakBeforeFirstCallParameter = 19,
        .PenaltyBreakBeforeMemberAccess = 150,
        .PenaltyBreakComment = 300,
        .PenaltyBreakFirstLessLess = 120,
        .PenaltyBreakScopeResolution = 500,
        .PenaltyBreakString = 1000,
        .PenaltyBreakTemplateDeclaration = CFMT_PREC_RELATIONAL,
        .PenaltyExcessCharacter = 1000000,
        .PenaltyReturnTypeOnItsOwnLine = 60,
    };
    if (options) {
        style.ColumnLimit = options->column_limit;
        style.IndentWidth = options->indent_width;
        style.ContinuationIndentWidth = options->continuation_indent_width;
        style.TabWidth = options->tab_width;
        style.UseTab = options->use_tabs ? CFMT_TAB_FOR_INDENTATION : CFMT_TAB_NEVER;
        style.IndentCaseLabels = options->indent_case_labels;
    }
    return style;
}
