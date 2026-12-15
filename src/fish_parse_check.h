#ifndef MEP_FISH_PARSE_CHECK_H
#define MEP_FISH_PARSE_CHECK_H

#include "fish_parse_validation.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum FishCheckKind {
    FISH_KIND_JobList,
    FISH_KIND_JobConjunction,
    FISH_KIND_JobPipeline,
    FISH_KIND_JobConjunctionContinuationList,
    FISH_KIND_JobConjunctionContinuation,
    FISH_KIND_JobContinuationList,
    FISH_KIND_JobContinuation,
    FISH_KIND_VariableAssignmentList,
    FISH_KIND_VariableAssignment,
    FISH_KIND_Statement,
    FISH_KIND_DecoratedStatement,
    FISH_KIND_NotStatement,
    FISH_KIND_BlockStatement,
    FISH_KIND_BlockStatementHeader,
    FISH_KIND_ForHeader,
    FISH_KIND_WhileHeader,
    FISH_KIND_FunctionHeader,
    FISH_KIND_BeginHeader,
    FISH_KIND_BraceStatement,
    FISH_KIND_IfStatement,
    FISH_KIND_IfClause,
    FISH_KIND_ElseifClauseList,
    FISH_KIND_ElseifClause,
    FISH_KIND_ElseClause,
    FISH_KIND_SwitchStatement,
    FISH_KIND_CaseItemList,
    FISH_KIND_CaseItem,
    FISH_KIND_ArgumentOrRedirectionList,
    FISH_KIND_ArgumentOrRedirection,
    FISH_KIND_ArgumentList,
    FISH_KIND_Argument,
    FISH_KIND_Redirection,
    FISH_KIND_AndorJobList,
    FISH_KIND_AndorJob,
    FISH_KIND_MaybeNewlines,
    FISH_KIND_Keyword,
    FISH_KIND_Token,
} FishCheckKind;

typedef enum FishCheckRole {
    FISH_ROLE_None,
    FISH_ROLE_Item,
    FISH_ROLE_Decorator,
    FISH_ROLE_Job,
    FISH_ROLE_Continuations,
    FISH_ROLE_SemiNl,
    FISH_ROLE_Time,
    FISH_ROLE_Variables,
    FISH_ROLE_Statement,
    FISH_ROLE_Continuation,
    FISH_ROLE_Bg,
    FISH_ROLE_Pipe,
    FISH_ROLE_Newlines,
    FISH_ROLE_Conjunction,
    FISH_ROLE_OptDecoration,
    FISH_ROLE_Command,
    FISH_ROLE_ArgsOrRedirs,
    FISH_ROLE_Kw,
    FISH_ROLE_Contents,
    FISH_ROLE_Header,
    FISH_ROLE_Jobs,
    FISH_ROLE_End,
    FISH_ROLE_LeftBrace,
    FISH_ROLE_RightBrace,
    FISH_ROLE_VarName,
    FISH_ROLE_KwIn,
    FISH_ROLE_Args,
    FISH_ROLE_Condition,
    FISH_ROLE_AndorTail,
    FISH_ROLE_FirstArg,
    FISH_ROLE_IfClause,
    FISH_ROLE_ElseifClauses,
    FISH_ROLE_ElseClause,
    FISH_ROLE_Body,
    FISH_ROLE_Argument,
    FISH_ROLE_Cases,
    FISH_ROLE_Arguments,
    FISH_ROLE_Oper,
    FISH_ROLE_Target,
    FISH_ROLE_Embedded,
} FishCheckRole;

typedef enum FishCheckKw {
    FISH_KW_None,
    FISH_KW_And,
    FISH_KW_Begin,
    FISH_KW_Builtin,
    FISH_KW_Case,
    FISH_KW_Command,
    FISH_KW_Else,
    FISH_KW_End,
    FISH_KW_Exclam,
    FISH_KW_Exec,
    FISH_KW_For,
    FISH_KW_Function,
    FISH_KW_If,
    FISH_KW_In,
    FISH_KW_Not,
    FISH_KW_Or,
    FISH_KW_Switch,
    FISH_KW_Time,
    FISH_KW_While,
} FishCheckKw;

typedef enum FishCheckPTok {
    FISH_PTOK_Invalid,
    FISH_PTOK_String,
    FISH_PTOK_Pipe,
    FISH_PTOK_Redirection,
    FISH_PTOK_Background,
    FISH_PTOK_End,
    FISH_PTOK_LeftBrace,
    FISH_PTOK_RightBrace,
    FISH_PTOK_AndAnd,
    FISH_PTOK_OrOr,
    FISH_PTOK_TokenizerError,
    FISH_PTOK_Terminate,
} FishCheckPTok;

typedef struct FishCheckText {
    const char32_t *data;
    size_t len;
} FishCheckText;

typedef struct FishCheckRange {
    size_t start, len;
#ifdef __cplusplus
    size_t End() const { return start + len; }
#endif
} FishCheckRange;

typedef struct FishCheckNode {
    FishCheckKind kind;
    FishCheckKw keyword;
    FishCheckPTok token;
    int parent;
    const int *children;
    size_t count;
} FishCheckNode;

typedef struct FishCheckOps {
    FishCheckNode (*node)(void *ctx, int index);
    int (*field)(void *ctx, int index, FishCheckRole role);
    bool (*range)(void *ctx, int index, FishCheckRange *range);
    FishCheckText (*text)(void *ctx, int index);
    void (*argument)(void *ctx, int index);
    bool (*expand_command)(void *ctx, FishCheckText source, size_t start, FishCheckText *command);
    void (*flush_command_errors)(void *ctx);
    bool (*builtin)(FishCheckText command);
    FishValidationError error;
} FishCheckOps;

typedef struct FishCheckSubstitution {
    size_t start, end, command_start, command_end;
} FishCheckSubstitution;

typedef struct FishExpandOps {
    bool (*unescape)(void *ctx, FishCheckText in, bool special, bool incomplete, FishCheckText *out);
    int (*locate)(FishCheckText text, size_t *cursor, bool incomplete, bool *quoted, bool *dollar,
                  FishCheckSubstitution *sub);
    void (*nested)(FishCheckText text, FishValidationError emit, void *ctx);
    FishNameChar valid;
} FishExpandOps;

void fish_check_argument(const FishExpandOps *ops, void *ctx, FishCheckText text, size_t start,
                         FishValidationError emit, void *error_ctx);
bool fish_check_expand_command(const FishExpandOps *ops, void *ctx, FishCheckText text, size_t start,
                                FishValidationError emit, void *error_ctx, FishCheckText *command);

void fish_check_tree(const FishCheckOps *ops, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
