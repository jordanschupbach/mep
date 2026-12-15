#ifndef MEP_HASKELL_LSP_SYNTAX_H
#define MEP_HASKELL_LSP_SYNTAX_H

#include "haskell_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TSTree TSTree;

typedef struct HaskellSyntax {
    TSTree *tree;
    HaskellTokens tokens;
} HaskellSyntax;

typedef struct HaskellSyntaxDiag {
    int line, col, end_line, end_col;
    const char *code;
    Str message;
} HaskellSyntaxDiag;

typedef struct HaskellSyntaxFold {
    int start_line, end_line;
    const char *kind;
} HaskellSyntaxFold;

typedef ARRAY(HaskellSyntaxDiag) HaskellSyntaxDiags;
typedef ARRAY(HaskellSyntaxFold) HaskellSyntaxFolds;

/** @brief Initializes tree and tokens from borrowed source, which must outlive the token views. */
HaskellSyntax haskell_syntax_parse(StrView source);
void haskell_syntax_free(HaskellSyntax *syntax);
HaskellSyntaxDiags haskell_syntax_diagnostics(const HaskellSyntax *syntax, const StrView *lines, size_t count);
void haskell_syntax_diagnostics_free(HaskellSyntaxDiags *diagnostics);
HaskellSyntaxFolds haskell_syntax_folds(const HaskellSyntax *syntax, int first_import, int last_import);
void haskell_syntax_folds_free(HaskellSyntaxFolds *folds);
int haskell_token_at(const HaskellTokens *tokens, int line, int col);

#ifdef __cplusplus
}
#endif

#endif
