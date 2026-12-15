#ifndef MEP_OCAML_LEX_H
#define MEP_OCAML_LEX_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OcamlTokenKind {
    OCAML_TOKEN_IDENT, OCAML_TOKEN_UIDENT, OCAML_TOKEN_KEYWORD, OCAML_TOKEN_NUMBER,
    OCAML_TOKEN_CHAR, OCAML_TOKEN_STRING, OCAML_TOKEN_QSTRING, OCAML_TOKEN_COMMENT,
    OCAML_TOKEN_OP, OCAML_TOKEN_PUNCT, OCAML_TOKEN_LABEL, OCAML_TOKEN_TYVAR,
    OCAML_TOKEN_TAG, OCAML_TOKEN_DIRECTIVE,
} OcamlTokenKind;

typedef struct OcamlToken {
    OcamlTokenKind kind;
    size_t begin, end;
    int line, col, end_line;  // zero-based
    StrView text;             // borrows the input source
} OcamlToken;

typedef struct OcamlLex {
    ARRAY(OcamlToken) tokens;
    const char *error;  // NULL on success
    int error_line;     // one-based on failure
} OcamlLex;

OcamlLex ocaml_lex(StrView source);
void ocaml_lex_free(OcamlLex *result);

#ifdef __cplusplus
}
#endif
#endif
