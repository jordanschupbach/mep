#ifndef MEP_D_FORMAT_H
#define MEP_D_FORMAT_H

// mep's own D formatter: the builtin behind `gf` in a D buffer
// (mep.format_d, lua_bind_d.c), and textDocument/formatting in
// mep-d-lsp. A port of dfmt (the D community's formatter) at its default
// settings, checked against dfmt with `just format-compare d`.

#include <stdbool.h>

#include "base/str.h"

typedef struct DFormatOptions {
    int width;      // dfmt's soft limit (dfmt_soft_max_line_length): 80
    int max_width;  // the hard limit (max_line_length): 120
    int indent;     // indent_size: 4
} DFormatOptions;

typedef struct DFormatResult {
    bool ok;
    Str text;  // the formatted source
    Str error;
    int error_line;  // 1-based; 0 when not tied to a line
} DFormatResult;

/** @brief dfmt's defaults: width 80, max_width 120, indent 4. */
DFormatOptions d_format_defaults(void);

/** @brief Formats D source (`options` NULL: the defaults). Release the result with d_format_free. */
DFormatResult d_format(StrView source, const DFormatOptions *options);
void d_format_free(DFormatResult *result);

#endif  // MEP_D_FORMAT_H
