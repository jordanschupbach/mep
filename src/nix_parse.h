#ifndef MEP_NIX_PARSE_H
#define MEP_NIX_PARSE_H

// The Nix language-server parser follows Nix's lexer rules, LALR tables
// and semantic checks. On malformed input it repairs the token stream
// where possible and returns a tree and diagnostics. Offsets are bytes.
#include "nix_parse_ast.h"
#include "nix_parse_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NixParseDiagnostic {
    int start, end;
    int nix_offset;
    StrView code, message;
    bool syntax;
} NixParseDiagnostic;

typedef struct NixParseDiagnostics {
    NixParseDiagnostic *items;
    size_t len, cap;
} NixParseDiagnostics;

typedef struct NixParseOptions {
    StrView origin;
    bool pipe_operators;
} NixParseOptions;

typedef struct NixParseResult {
    NixAst ast;
    NixAstNode *root;
    NixParseDiagnostics errors, warnings;
    bool has_syntax_error;
    int syntax_error_offset;
    bool recovered;
    const NixParseComment *comments;
    size_t comment_count;
} NixParseResult;

NixParseOptions nix_parse_default_options(void);
// The result owns its tree, comments, and diagnostics and may outlive source.
NixParseResult *nix_parse(StrView source, NixParseOptions options);
void nix_parse_result_free(NixParseResult *result);

// Lines and columns are one-based. CRLF, CR and LF all end a line.
void nix_parse_line_col(StrView source, int offset, int *line, int *col);

#ifdef __cplusplus
}
#endif
#endif
