#ifndef MEP_JULIA_PARSE_BLOCKS_H
#define MEP_JULIA_PARSE_BLOCKS_H

#include "julia_parse_stream.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*JuliaBlockRule)(void *context);

typedef struct JuliaBlockParser {
    JuliaParseStream *stream;
    void *context;
    bool skip_newlines, end_symbol, for_generator;
    JuliaBlockRule parse_expression, parse_assignment, parse_condition, parse_reserved, parse_range;
    void (*parse_pipe)(void *context, bool force_space_sensitive);
} JuliaBlockParser;

void julia_parse_toplevel(const JuliaBlockParser *parser);
void julia_parse_block(const JuliaBlockParser *parser, JuliaBlockRule statement, bool emit_block);
void julia_parse_docstring(const JuliaBlockParser *parser);
void julia_parse_public(const JuliaBlockParser *parser);
void julia_parse_if(const JuliaBlockParser *parser);
void julia_parse_try(const JuliaBlockParser *parser);
/** @brief Parses a do block after consuming its opening keyword. */
void julia_parse_do_body(const JuliaBlockParser *parser, JuliaStreamPosition mark);
void julia_parse_iteration_specs(const JuliaBlockParser *parser);
void julia_parse_generator(const JuliaBlockParser *parser, JuliaStreamPosition mark);
void julia_parse_close(const JuliaBlockParser *parser, JuliaKind closing, const char *hint);

#ifdef __cplusplus
}
#endif
#endif
