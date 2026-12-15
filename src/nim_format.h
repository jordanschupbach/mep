#ifndef MEP_NIM_FORMAT_H
#define MEP_NIM_FORMAT_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NimFormatOptions {
    int width, indent;
} NimFormatOptions;

typedef struct NimFormatResult {
    bool ok;
    StrView text, error;
    int error_line;  // 1-based, or zero when there is no associated line
} NimFormatResult;

NimFormatOptions nim_format_defaults(void);

// The current formatter returns a borrowed view of the original source.
NimFormatResult nim_format(StrView source, NimFormatOptions options);

#ifdef __cplusplus
}
#endif
#endif
