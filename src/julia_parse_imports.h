#ifndef MEP_JULIA_PARSE_IMPORTS_H
#define MEP_JULIA_PARSE_IMPORTS_H

#include "julia_parse_stream.h"

typedef struct JuliaImportParser {
    JuliaParseStream *stream;
    bool skip_newlines;
    void *atom_context;
    void (*parse_atom)(void *context, bool allow_quotes_102);
} JuliaImportParser;

void julia_parse_imports(const JuliaImportParser *parser);

#endif
