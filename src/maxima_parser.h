#ifndef MEP_MAXIMA_PARSER_H
#define MEP_MAXIMA_PARSER_H

#include "maxima_ast_reader.h"
#include "maxima_operators.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { MX_MAX_NESTING = 400 };

typedef struct MxAstArg {
    StrView name;
    int value;
    MxLexRange range;
} MxAstArg;

typedef struct MxAstNode {
    MxReaderKind kind;
    MxLexRange range;
    StrView text;
    ARRAY(int) kids;
    ARRAY(MxAstArg) args;
} MxAstNode;

typedef struct MxAstStatement {
    int node;
    bool terminated;
    char terminator;
    MxLexRange range;
} MxAstStatement;

typedef struct MxDocument {
    MxLexResult probe, tokens;
    Arena arena;
    MxOperatorDecls operators;
    ARRAY(MxAstNode) nodes;
    ARRAY(MxAstStatement) statements;
    ARRAY(MxLexError) errors;
} MxDocument;

// Replaces an initialized document. Source lines exclude their newlines.
void mx_parse_document(const StrView *lines, size_t count, MxDocument *out);
void mx_document_free(MxDocument *doc);

#ifdef __cplusplus
}
#endif

#endif
