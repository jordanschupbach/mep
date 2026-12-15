#ifndef MEP_ZIG_LSP_ENTRY_H
#define MEP_ZIG_LSP_ENTRY_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

int zig_lsp_run_server(void);
typedef struct ZigLspFormatEdit {
    Str text, error;
    int end_line, end_column;
    bool ok, changed;
} ZigLspFormatEdit;

ZigLspFormatEdit zig_lsp_format_lines(const StrView *lines, size_t count, int width);
void zig_lsp_format_edit_free(ZigLspFormatEdit *edit);

#ifdef __cplusplus
}
#endif
#endif
