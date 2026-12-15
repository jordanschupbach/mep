#ifndef MEP_OCAML_LSP_ODOC_H
#define MEP_OCAML_LSP_ODOC_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

Str ocaml_odoc_markdown(StrView raw);
Str ocaml_odoc_summary(StrView raw);

// One Markdown string per parameter. Empty labels are positional.
// The caller frees the result with strlist_free.
StrList ocaml_odoc_parameter_docs(StrView raw, const StrView *labels, size_t count);

// kind is empty for ordinary items, or "Constructor" / "Field".
Str ocaml_odoc_item(StrView signature, StrView qualifier, StrView kind, StrView owner,
                    StrView raw, bool deprecated, StrView deprecation);

#ifdef __cplusplus
}
#endif
#endif
