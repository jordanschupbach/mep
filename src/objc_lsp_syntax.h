#ifndef MEP_OBJC_LSP_SYNTAX_H
#define MEP_OBJC_LSP_SYNTAX_H

#include <tree_sitter/api.h>

#include "base/array.h"
#include "base/str.h"
#include "objc_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObjcParsedSource {
    Str text;
    StrView *lines;  // views into text, with one trailing CR removed per input line
    size_t *line_offsets;
    size_t line_count;
    ObjcLex lex;
    TSTree *tree;
} ObjcParsedSource;

ObjcParsedSource objc_parse_source(const StrView *lines, size_t count);
void objc_parsed_source_free(ObjcParsedSource *source);
const ObjcToken *objc_parsed_token(const ObjcParsedSource *source, int index);

typedef struct ObjcSyntaxDiagnostic {
    int line, col, end_line, end_col;
    const char *code;
    Str message;
} ObjcSyntaxDiagnostic;

typedef ARRAY(ObjcSyntaxDiagnostic) ObjcSyntaxDiagnostics;

TSTree *objc_syntax_parse(StrView source);
ObjcSyntaxDiagnostics objc_syntax_diagnostics(const TSTree *tree, const StrView *lines, size_t count);
void objc_syntax_diagnostics_free(ObjcSyntaxDiagnostics *diagnostics);

#ifdef __cplusplus
}
#endif
#endif
