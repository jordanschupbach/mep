#ifndef MEP_OCAML_FORMAT_SPACING_H
#define MEP_OCAML_FORMAT_SPACING_H

#include "ocaml_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlFormatLine {
    size_t start, end;  // half-open range of tokens
    int blank_before, original_indent, indent;
    bool keep_indent;
} OcamlFormatLine;

typedef struct OcamlSpacing {
    ARRAY(OcamlFormatLine) lines;
    StrView *gaps;  // one per token, borrowing from source or string literals
} OcamlSpacing;

// break_before has one byte per token; a nonzero byte starts a line.
OcamlSpacing ocaml_format_spacing(StrView source, const OcamlToken *tokens, size_t count,
                                  const unsigned char *break_before);
void ocaml_format_spacing_free(OcamlSpacing *spacing);

bool ocaml_operand_end(OcamlTokenKind kind, StrView text);
bool ocaml_binary_op(OcamlTokenKind kind, StrView text);
const char *ocaml_bracket_closer(StrView open);
bool ocaml_close_bracket(OcamlTokenKind kind, StrView text);

// On failure, fills why when supplied. On success, leaves why untouched.
bool ocaml_same_tokens(StrView a, StrView b, Str *why);

#ifdef __cplusplus
}
#endif
#endif
