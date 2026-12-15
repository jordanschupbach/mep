#ifndef MEP_PASCAL_LSP_SYNTAX_H
#define MEP_PASCAL_LSP_SYNTAX_H

#include "base/array.h"
#include "base/defaults.h"
#include "base/map.h"
#include "base/str.h"
#include "pascal_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TSTree TSTree;

typedef struct PascalLspRange {
    int line MEP_DEFAULT(0);
    int col MEP_DEFAULT(0);
    int end_line MEP_DEFAULT(0);
    int end_col MEP_DEFAULT(0);
} PascalLspRange;

typedef struct PascalSyntaxDiagnostic {
    PascalLspRange range;
    const char *code;
    Str message;
} PascalSyntaxDiagnostic;

typedef ARRAY(PascalSyntaxDiagnostic) PascalSyntaxDiagnostics;

/** Collects up to 100 parser diagnostics. The result owns its messages. */
PascalSyntaxDiagnostics pascal_lsp_syntax_diagnostics(const TSTree *tree, const StrView *lines, size_t count);
void pascal_lsp_syntax_diagnostics_free(PascalSyntaxDiagnostics *diagnostics);

typedef struct PascalFormatEdit {
    PascalLspRange range;
    Str text;
} PascalFormatEdit;

typedef ARRAY(PascalFormatEdit) PascalFormatEdits;

/** Formats a document and returns owned edits for the selected inclusive line range. */
PascalFormatEdits pascal_lsp_format_edits(const StrView *lines, size_t count, int indent, int first, int last,
                                         Str *error);
void pascal_lsp_format_edits_free(PascalFormatEdits *edits);

typedef struct PascalSyntaxFold {
    int start_line, end_line;
    const char *kind;
} PascalSyntaxFold;

typedef ARRAY(PascalSyntaxFold) PascalSyntaxFolds;

/** Collects sorted tree and comment folding ranges. Free the array with array_free. */
PascalSyntaxFolds pascal_lsp_syntax_folds(const TSTree *tree, const PascalTokens *tokens);

typedef ARRAY(size_t) PascalTokenIndices;

/** Builds code-token indices and optionally the reverse map, with -1 for trivia. */
PascalTokenIndices pascal_lsp_index_code_tokens(const PascalTokens *tokens, int *reverse);

/** Fills line_count entries with the first token on or after each line. */
void pascal_lsp_index_lines(const PascalTokens *tokens, size_t *first_tokens, size_t line_count);
/** Finds a containing token or an identifier ending at the cursor. */
int pascal_lsp_token_at(const PascalTokens *tokens, size_t first_token, int line, int col, bool *inside);

/** Matches a closing parenthesis or bracket in the significant tokens. */
int pascal_lsp_match_open(const PascalTokens *tokens, const PascalTokenIndices *code, int close);
/** Counts arguments in a closed call, or returns -1 when the close is missing. */
int pascal_lsp_arg_count(const PascalTokens *tokens, const PascalTokenIndices *code, int open);

typedef struct PascalCallSite {
    int open, commas;
} PascalCallSite;

/** Finds the active call before the cursor, with open set to -1 when absent. */
PascalCallSite pascal_lsp_call_site(const PascalTokens *tokens, const PascalTokenIndices *code, int line, int col);

typedef struct PascalCompletionCursor {
    StrView prefix;
    size_t token;
    int replace_start, replace_end;
    int dot_token;
    bool suppressed, member_access;
} PascalCompletionCursor;

PascalCompletionCursor pascal_lsp_completion_cursor(const PascalTokens *tokens, size_t first_token, StrView text,
                                                     int line, int col);
/** Check the prefix and record the label/detail pair on its first occurrence. */
bool pascal_lsp_completion_candidate(StrMap *seen, StrView prefix, StrView label, StrView detail);
bool pascal_lsp_valid_rename(StrView name);

#ifdef __cplusplus
}
#endif
#endif
