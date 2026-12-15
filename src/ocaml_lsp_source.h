#ifndef MEP_OCAML_LSP_SOURCE_H
#define MEP_OCAML_LSP_SOURCE_H

#include <tree_sitter/api.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

TSTree *ocaml_lsp_parse_tree(StrView source, bool interface);
StrView ocaml_lsp_node_text(TSNode node, StrView source);
TSNode ocaml_lsp_field(TSNode node, const char *name);
TSNode ocaml_lsp_child_of_type(TSNode node, const char *type);
bool ocaml_lsp_has_token(TSNode node, const char *token);

Str ocaml_lsp_collapse(StrView source);
StrList ocaml_lsp_split_path(StrView dotted);
Str ocaml_lsp_raw_text(TSNode node, StrView source);
Str ocaml_lsp_strip_comments(StrView source);
Str ocaml_lsp_doc_comment(StrView source);

#ifdef __cplusplus
}
#endif
#endif
