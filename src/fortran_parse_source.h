#ifndef MEP_FORTRAN_PARSE_SOURCE_H
#define MEP_FORTRAN_PARSE_SOURCE_H

#include "fortran_parse_reader.h"
#include "fortran_parse_statement.h"
#include "fortran_parse_structure.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct FortranParsedSourceStmt {
    Str label;
    FortranSourcePos label_pos, pos, end;
    StrList token_text;
    FortranParsedStatement parsed;
    int construct;
} FortranParsedSourceStmt;

typedef struct FortranParsedSourceDiag {
    FortranSourcePos pos, end;
    Str message;
    const char *code;
    int severity;
    size_t order;
} FortranParsedSourceDiag;

typedef struct FortranParsedComment {
    FortranSourcePos pos, end;
    Str text;
} FortranParsedComment;

typedef struct FortranParsedDirective {
    int line;
    Str name, text;
    bool active;
} FortranParsedDirective;

typedef struct FortranParsedMacro {
    Str name, body;
} FortranParsedMacro;

typedef struct FortranParsedSource {
    ARRAY(FortranParsedSourceStmt) statements;
    ARRAY(FortranParsedSourceDiag) diagnostics;
    ARRAY(FortranParsedComment) comments;
    ARRAY(FortranParsedDirective) directives;
    ARRAY(FortranParsedMacro) macros;
    ARRAY(FortranConstruct) constructs;
    ARRAY(int) inactive_lines;
    bool unresolved_include;
} FortranParsedSource;

void fortran_source_read(const StrList *lines, FortranReaderOptions options, FortranParsedSource *source);
void fortran_source_free(FortranParsedSource *source);

#ifdef __cplusplus
}
#endif
#endif
