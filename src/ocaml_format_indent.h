#ifndef MEP_OCAML_FORMAT_INDENT_H
#define MEP_OCAML_FORMAT_INDENT_H

#include "ocaml_format_spacing.h"

#ifdef __cplusplus
extern "C" {
#endif

// Output arrays have one entry per token. Spacing receives per-line indents.
bool ocaml_format_indent(OcamlSpacing *spacing, const OcamlToken *tokens, size_t count, int step,
                         int *columns, unsigned char *binding_eq, unsigned char *body_arrow,
                         Str *error, int *error_line);

#ifdef __cplusplus
}
#endif
#endif
