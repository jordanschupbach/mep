#ifndef MEP_ZIG_FORMAT_DRIVER_H
#define MEP_ZIG_FORMAT_DRIVER_H

#include "zig_parse_state.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ZigFormatMode {
    ZIG_FORMAT_AUTO, ZIG_FORMAT_ZIG, ZIG_FORMAT_ZON
} ZigFormatMode;

typedef struct ZigFormatResult {
    Str text;
    Str error;
    int error_line;
    bool ok;
} ZigFormatResult;

ZigFormatResult zig_format_source(StrView source, ZigFormatMode mode);
void zig_format_result_free(ZigFormatResult *result);

/* The renderer borrows the parsed state and returns an owned output string. */
bool zig_format_render(const ZigParseState *parser, bool zon, Str *output);

#ifdef __cplusplus
}
#endif
#endif
