#ifndef MEP_CSHARP_FORMAT_RULE_FACTS_H
#define MEP_CSHARP_FORMAT_RULE_FACTS_H

#include "csharp_syntax_kind_facts.h"
#include "csharp_format_operations.h"

#ifdef __cplusplus
extern "C" {
#endif

bool cs_format_embedded_statement_owner(CsSyntaxKind kind);
bool cs_format_embedded_owner_with_close_paren(CsSyntaxKind kind);
bool cs_format_argument_list(CsSyntaxKind kind);

typedef enum {
    CS_FORMAT_NO_DELIMITERS,
    CS_FORMAT_BRACES,
    CS_FORMAT_INITIALIZER_BRACES,
    CS_FORMAT_BRACKETS
} CsFormatDelimiterSource;

CsFormatDelimiterSource cs_format_delimiter_source(CsSyntaxKind kind);
bool cs_format_delimiters_match(CsSyntaxKind open, CsSyntaxKind close);
bool cs_format_lambda_body(CsSyntaxKind kind, CsSyntaxKind parent);
bool cs_format_anonymous_method_body(CsSyntaxKind kind, CsSyntaxKind parent);

bool cs_format_special_spaces(CsSyntaxKind previous_kind, CsSyntaxKind current_kind,
                              CsSyntaxKind previous_parent, CsSyntaxKind current_parent,
                              bool interpolation_has_format, bool var_deconstruction,
                              bool range_right, bool range_left, CsFormatSpaces* out);

void cs_format_newline_override(CsSyntaxKind previous, CsSyntaxKind current, CsSyntaxKind previous_parent,
                                CsSyntaxKind parent, CsSyntaxKind grandparent, CsFormatLines* op);

void cs_format_token_based_spaces(CsSyntaxKind pk, CsSyntaxKind ck, CsSyntaxKind ppk, CsSyntaxKind cpk,
                                  CsSyntaxKind pp_parent, bool argument_paren, bool last_accessor, CsFormatSpaces* out);

typedef struct {
    bool open_paren_of_expression;
    bool close_brace_expression;
    bool after_brace_continuation;
    bool else_if_same_line;
    bool for_semicolon;
    bool label_colon;
    bool empty_statement_at_boundary;
} CsFormatNewlineHints;

void cs_format_token_based_newlines(CsSyntaxKind pk, CsSyntaxKind ck, CsSyntaxKind ppk, CsSyntaxKind cpk,
                                    CsSyntaxKind pp_parent, CsFormatNewlineHints hints, CsFormatLines* out);

#ifdef __cplusplus
}
#endif

#endif
