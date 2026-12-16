#ifndef MEP_JULIA_PARSE_STRINGS_H
#define MEP_JULIA_PARSE_STRINGS_H

#include "julia_parse_stream.h"

typedef struct JuliaStringParser {
    JuliaParseStream *stream;
    bool skip_newlines;
    void *context;
    void (*parse_parenthesized)(void *context);
    void (*parse_atom)(void *context);
} JuliaStringParser;

void julia_parse_string(const JuliaStringParser *parser, bool raw);

#endif
