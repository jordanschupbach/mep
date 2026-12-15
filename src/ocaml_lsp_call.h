#ifndef MEP_OCAML_LSP_CALL_H
#define MEP_OCAML_LSP_CALL_H

#include "base/str.h"
#include <tree_sitter/api.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlCall {
    StrList path; // Empty when the cursor is outside a recognizable application.
    uint32_t start;
    StrView label; // Borrows the source. Empty for a positional argument.
    size_t positional;
} OcamlCall;

bool ocaml_lsp_comment_or_string(TSNode root, uint32_t cursor);
// The caller frees path with strlist_free.
OcamlCall ocaml_lsp_call(StrView source, TSNode root, uint32_t cursor);
int ocaml_lsp_active_parameter(const OcamlCall *call, const StrList *labels);

typedef struct OcamlValueSignature {
    bool found;
    Str label, documentation;
    StrList parameters, labels, parameter_docs;
} OcamlValueSignature;

OcamlValueSignature ocaml_lsp_value_signature(StrView name, StrView type, const StrView *parameters,
                                               size_t count, StrView documentation);
void ocaml_lsp_value_signature_free(OcamlValueSignature *signature);

struct OcamlDocument;
struct OcamlTargetModel;

typedef struct OcamlSignatureHelp {
    OcamlValueSignature signature;
    int active_parameter;
} OcamlSignatureHelp;

OcamlSignatureHelp ocaml_lsp_signature_help(const struct OcamlDocument *document, uint32_t cursor,
                                           const struct OcamlTargetModel *model);

#ifdef __cplusplus
}
#endif
#endif
