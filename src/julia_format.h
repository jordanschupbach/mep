#ifndef MEP_JULIA_FORMAT_H
#define MEP_JULIA_FORMAT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaFormatOptions {
    int width, indent;
} JuliaFormatOptions;

typedef struct JuliaFormatResult {
    bool ok;
    Str text, error;
    int error_line;  // 1-based, or zero when there is no associated line
} JuliaFormatResult;

/** @brief Formats Julia source. On failure the result contains the original source. */
void julia_format(StrView source, const JuliaFormatOptions *options, JuliaFormatResult *result);
void julia_format_free(JuliaFormatResult *result);

#ifdef __cplusplus
}
#endif
#endif
