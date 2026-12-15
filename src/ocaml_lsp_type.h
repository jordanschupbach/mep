#ifndef MEP_OCAML_LSP_TYPE_H
#define MEP_OCAML_LSP_TYPE_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlArrowParam {
    Str text;
    StrView label;  // borrows the input type
    bool optional;
} OcamlArrowParam;

typedef struct OcamlArrows {
    ARRAY(OcamlArrowParam) parameters;
    Str result;
    bool valid;
} OcamlArrows;

OcamlArrows ocaml_split_arrows(StrView type);
void ocaml_arrows_free(OcamlArrows *arrows);

#ifdef __cplusplus
}
#endif
#endif
