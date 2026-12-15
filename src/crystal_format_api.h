#ifndef MEP_CRYSTAL_FORMAT_API_H
#define MEP_CRYSTAL_FORMAT_API_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool ok;
    Str text;
    Str error;
    int error_line;
} CrystalFormatResult;

/* The caller owns both result strings and releases them with str_free. */
CrystalFormatResult crystal_format_source(StrView source, bool verify);

#ifdef __cplusplus
}
#endif

#endif
