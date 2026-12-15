#ifndef MEP_OCTAVE_PARSER_H
#define MEP_OCTAVE_PARSER_H

#include "octave_ast.h"
#include "octave_lexer.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { OCTAVE_MAX_DEPTH = 400 };
typedef ARRAY(OctaveLexComment) OctaveComments;

typedef struct OctaveParseResult {
    OctaveTokenBuffer tokens;
    OctaveComments comments;
    OctaveAst nodes;
    int root;
    bool function_file, classdef_file;
    Str error;
    int error_line, error_col, error_tok;
} OctaveParseResult;

/** Parses into an empty result, retaining partial tokens and nodes on error. */
void octave_parse(StrView source, StrView file_base, OctaveParseResult *result);
void octave_parse_result_free(OctaveParseResult *result);

#ifdef __cplusplus
}
#endif

#endif
