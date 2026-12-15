#ifndef MEP_OCAML_FORMAT_CORE_H
#define MEP_OCAML_FORMAT_CORE_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { OCAML_FORMAT_DEFAULT_WIDTH = 80, OCAML_FORMAT_DEFAULT_INDENT = 2 };

typedef struct OcamlFormatResult {
    bool ok;
    Str text;
    Str error;
    int error_line;  // one-based, or zero when not tied to a line
} OcamlFormatResult;

// Both strings are owned by the caller. On failure, text contains source.
OcamlFormatResult ocaml_format(StrView source, int width, int indent, bool break_lines);
void ocaml_format_result_free(OcamlFormatResult *result);

#ifdef __cplusplus
}
#endif
#endif
