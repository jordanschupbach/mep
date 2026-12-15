#ifndef MEP_NIM_LSP_H
#define MEP_NIM_LSP_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NimLspCompletion {
    StrList labels;
    int replace_start, replace_end;
} NimLspCompletion;

// Returns sorted, distinct document words matching the typed prefix.
// Release labels with strlist_free.
NimLspCompletion nim_lsp_complete(const StrList *lines, int line, int col);

typedef struct NimLspFormat {
    Str text, error;
    int end_line, end_col;
    bool changed;
} NimLspFormat;

// Returns an optional full-document replacement. Release text and error with str_free.
NimLspFormat nim_lsp_format(const StrList *lines, int width);

#ifdef __cplusplus
}
#endif
#endif
