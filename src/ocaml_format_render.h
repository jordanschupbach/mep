#ifndef MEP_OCAML_FORMAT_RENDER_H
#define MEP_OCAML_FORMAT_RENDER_H

#include "ocaml_format_spacing.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(size_t) OcamlBreaks;

bool ocaml_format_block_open(const OcamlToken *token);
int ocaml_format_end_column(const OcamlToken *token, int column);
Str ocaml_format_render(const OcamlSpacing *spacing, const OcamlToken *tokens, const int *columns);
OcamlBreaks ocaml_format_breaks(const OcamlSpacing *spacing, const OcamlToken *tokens, const int *columns,
                                const unsigned char *binding_eq, const unsigned char *body_arrow, int width);
void ocaml_format_breaks_free(OcamlBreaks *breaks);

#ifdef __cplusplus
}
#endif
#endif
