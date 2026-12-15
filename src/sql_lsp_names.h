#ifndef MEP_SQL_LSP_NAMES_H
#define MEP_SQL_LSP_NAMES_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SqlLspFunction {
    const char *name;        // lower case
    const char *kind;        // scalar, aggregate, window, math, date, json, extension
    const char *signatures;  // one per line
    const char *doc;         // SQLite's documentation (public domain), "" when it has none
    int min_args;
    int max_args;            // -1: no upper bound
    const char *counts;      // the accepted counts when bounded ("1,3": not 2), "" otherwise
} SqlLspFunction;

typedef struct SqlLspPragma {
    const char *name;
    const char *signatures;
    const char *doc;
} SqlLspPragma;

const SqlLspFunction *SqlLspFunctionTable(size_t *count);
const SqlLspPragma *SqlLspPragmaTable(size_t *count);

#ifdef __cplusplus
}
#endif

#endif
