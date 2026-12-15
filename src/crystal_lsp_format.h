#ifndef MEP_CRYSTAL_LSP_FORMAT_H
#define MEP_CRYSTAL_LSP_FORMAT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    size_t start_line;
    size_t end_line;
    Str replacement;
} CrLspFormatEdit;

typedef StrView (*CrLspFormatLine)(const void* context, size_t index);

/* On success the caller owns edit->replacement. */
bool crystal_lsp_format(size_t count, CrLspFormatLine line_at, const void* context,
                        CrLspFormatEdit* edit);

#ifdef __cplusplus
}
#endif

#endif
