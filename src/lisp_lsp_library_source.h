#ifndef MEP_LISP_LSP_LIBRARY_SOURCE_H
#define MEP_LISP_LSP_LIBRARY_SOURCE_H

#include "base/array.h"
#include "base/map.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum LispLibSourceKind {
    LISP_LIB_FUNCTION, LISP_LIB_MACRO, LISP_LIB_GENERIC, LISP_LIB_METHOD,
    LISP_LIB_CLASS, LISP_LIB_CONDITION, LISP_LIB_STRUCT, LISP_LIB_TYPE,
    LISP_LIB_CONSTANT, LISP_LIB_VARIABLE, LISP_LIB_ACCESSOR,
} LispLibSourceKind;

typedef struct LispLibSourceDef {
    LispLibSourceKind kind;
    Str name, package, lambda_list, doc, specializer, value, returns;
    StrList supers;
    int line, col, end_col;
} LispLibSourceDef;

typedef struct LispLibSourcePackage {
    Str name;
    StrList nicknames, uses;
    StrMap exports;
    Str doc;
    int line;
} LispLibSourcePackage;

typedef struct LispLibSource {
    ARRAY(LispLibSourcePackage) packages;
    ARRAY(LispLibSourceDef) defs;
} LispLibSource;

LispLibSource lisp_lib_index_source(const StrView *lines, size_t count);
void lisp_lib_source_free(LispLibSource *source);

#ifdef __cplusplus
}
#endif
#endif
