#ifndef MEP_MAXIMA_LSP_FOLDS_H
#define MEP_MAXIMA_LSP_FOLDS_H

#include "maxima_parser.h"

typedef struct MxLspFold {
    int start_line, end_line;
    bool comment;
} MxLspFold;

typedef ARRAY(MxLspFold) MxLspFolds;

// Returns an owned array, released with mx_lsp_folds_free.
MxLspFolds mx_lsp_folds(const MxDocument *doc);
void mx_lsp_folds_free(MxLspFolds *folds);

#endif
