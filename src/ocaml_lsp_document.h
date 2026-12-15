#ifndef MEP_OCAML_LSP_DOCUMENT_H
#define MEP_OCAML_LSP_DOCUMENT_H

#include "ocaml_lsp_bindings.h"
#include "ocaml_lsp_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcamlDocument {
    Str source, directory;
    StrList include_dirs;
    ARRAY(StrView) lines;  // views into source
    TSTree *tree;
    OcamlIndexedModule *module, *twin;
    OcamlLocalAnalysis locals;
    bool interface;
} OcamlDocument;

OcamlDocument ocaml_lsp_document(const StrView *lines, size_t count, StrView path);
void ocaml_lsp_document_free(OcamlDocument *doc);
uint32_t ocaml_lsp_document_offset(const OcamlDocument *doc, int line, int column);

typedef struct OcamlCompletionPrefix {
    bool valid, upper;
    int start, end;
    StrView text;
    StrList qualifier;
} OcamlCompletionPrefix;

// text borrows the document. The caller frees qualifier with strlist_free.
OcamlCompletionPrefix ocaml_lsp_completion_prefix(const OcamlDocument *doc, int line, int column);
bool ocaml_lsp_completion_matches(StrView name, StrView prefix);

#ifdef __cplusplus
}
#endif
#endif
