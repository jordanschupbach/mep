#ifndef MEP_OCAML_LSP_DECLARATION_H
#define MEP_OCAML_LSP_DECLARATION_H

#include "base/array.h"
#include "ocaml_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(TSNode) OcamlPatternNames;
OcamlPatternNames ocaml_lsp_pattern_names(TSNode pattern);
Str ocaml_lsp_declaration_name(TSNode node, StrView source);
Str ocaml_lsp_type_text(TSNode node, StrView source);
bool ocaml_lsp_deprecated_attribute(TSNode node, StrView source, StrView *message);
Str ocaml_lsp_binding_head(TSNode binding, StrView source);
StrList ocaml_lsp_binding_parameters(TSNode binding, StrView source);

typedef struct OcamlTypeMember {
    TSNode node, name;
    bool is_field;
    Str signature, type, doc;
} OcamlTypeMember;

typedef ARRAY(OcamlTypeMember) OcamlTypeMembers;
OcamlTypeMembers ocaml_lsp_type_members(TSNode binding, StrView source);
void ocaml_lsp_type_members_free(OcamlTypeMembers *members);

typedef struct OcamlDocEntry {
    TSNode node;
    size_t first, last;  // half-open range of items produced by the declaration
    bool is_comment;
} OcamlDocEntry;

typedef struct OcamlDocItem {
    bool constructor_or_field;
    int end_line;
    StrView existing;
    bool already_deprecated;
} OcamlDocItem;

typedef struct OcamlItemDoc {
    Str text;
    bool deprecated;
    StrView deprecation;  // borrows text
} OcamlItemDoc;

typedef struct OcamlAttachedDocs {
    Str preamble;
    ARRAY(OcamlItemDoc) items;
} OcamlAttachedDocs;

OcamlAttachedDocs ocaml_lsp_attach_docs(StrView source, const OcamlDocEntry *entries, size_t entry_count,
                                         const OcamlDocItem *items, size_t item_count);
void ocaml_lsp_attached_docs_free(OcamlAttachedDocs *docs);

#ifdef __cplusplus
}
#endif
#endif
