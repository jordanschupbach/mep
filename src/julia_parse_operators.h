#ifndef MEP_JULIA_PARSE_OPERATORS_H
#define MEP_JULIA_PARSE_OPERATORS_H

#include "julia_parse_stream.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaBracketFacts {
    bool had_commas, had_splat;
    int semicolons, expressions;
} JuliaBracketFacts;

typedef bool (*JuliaBracketClassifier)(void *context, JuliaBracketFacts facts);

typedef struct JuliaOperatorParser {
    JuliaParseStream *stream;
    bool skip_newlines, range_colon_enabled, space_sensitive, end_symbol, where_enabled, for_generator;
} JuliaOperatorParser;

void julia_parse_assignment(JuliaOperatorParser parser);
void julia_parse_assignment_no_comma(JuliaOperatorParser parser);
bool julia_parse_declaration_vars(JuliaOperatorParser parser);
void julia_parse_conditional(JuliaOperatorParser parser);
void julia_parse_comparison(JuliaOperatorParser parser, bool subtype_comparison);
void julia_parse_pipe_lt(JuliaOperatorParser parser);
void julia_parse_range(JuliaOperatorParser parser);
void julia_parse_where_chain(JuliaOperatorParser parser, JuliaStreamPosition mark);
void julia_parse_unary_prefix(JuliaOperatorParser parser);
void julia_parse_call(JuliaOperatorParser parser);
void julia_parse_call_chain(JuliaOperatorParser parser, JuliaStreamPosition mark, bool is_macrocall);
void julia_parse_atom(JuliaOperatorParser parser, bool check_identifiers);
void julia_parse_macro_name(JuliaOperatorParser parser);
void julia_parse_fix_macro_name(JuliaOperatorParser parser, JuliaStreamPosition name, JuliaKind kind);
void julia_parse_atsym(JuliaOperatorParser parser, bool allow_quotes, bool allow_quotes_102);
void julia_parse_string_literal(JuliaOperatorParser parser, bool raw);
void julia_parse_brackets(JuliaOperatorParser parser, JuliaKind closer, bool generator_is_last,
                          JuliaBracketClassifier classify, void *context);

typedef struct JuliaArrayResult {
    JuliaKind kind;
    uint16_t flags;
} JuliaArrayResult;

void julia_parse_call_arglist(JuliaOperatorParser parser, JuliaKind closer);
int julia_parse_space_separated(JuliaOperatorParser parser);
JuliaArrayResult julia_parse_array_contents(JuliaOperatorParser parser, JuliaKind closer, bool end_is_symbol);
void julia_parse_braces_contents(JuliaOperatorParser parser, JuliaStreamPosition mark);

#ifdef __cplusplus
}
#endif
#endif
