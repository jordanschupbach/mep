#ifndef MEP_CSHARP_LSP_SYMBOLS_H
#define MEP_CSHARP_LSP_SYMBOLS_H

#include "base/str.h"
#include "csharp_lsp_doc_text.h"
#include "csharp_syntax_kind_facts.h"
#include "csharp_tree_positions.h"
#include "csharp_text_span.h"
#include "csharp_source_index.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Str name;
    Str detail;
    int kind;
    CsTextSpan range;
    CsTextSpan selection;
    int parent;
} CsLspSymbolRow;

typedef struct {
    CsLspSymbolRow* items;
    size_t len;
    size_t cap;
} CsLspSymbolRows;

typedef struct {
    CsTreeReadOps nodes;
    unsigned name;
    unsigned declaration;
    unsigned type;
    unsigned modifiers;
    unsigned variables;
    unsigned identifier;
    unsigned parameters;
    unsigned type_parameters;
    unsigned return_type;
    unsigned this_keyword;
    unsigned operator_token;
    unsigned conversion_keyword;
    unsigned keyword;
} CsLspSymbolOps;

bool cs_lsp_has_modifier(const CsLspSymbolOps* ops, const void* declaration, CsSyntaxKind kind);
const void* cs_lsp_token_at(const CsTreeReadOps* ops, const void* tokens, size_t count, int position);
bool cs_lsp_type_declaration(CsSyntaxKind kind);
const void* cs_lsp_declaration_name(const CsLspSymbolOps* ops, const void* declaration);

typedef struct {
    unsigned type;
    unsigned return_type;
    unsigned element_type;
    unsigned right;
    unsigned name;
    unsigned left;
} CsLspNameFields;

bool cs_lsp_nonlocal_name(const CsTreeReadOps* ops, CsLspNameFields fields, const void* name);
bool cs_lsp_pure_write(const CsTreeReadOps* ops, unsigned left_field, const void* name);
void cs_lsp_declaration_signature(const CsLspSymbolOps* ops, CsGreenText source,
                                  const void* declaration, Str* out);

void cs_lsp_collect_symbols(const CsLspSymbolOps* ops, CsGreenText source, const void* root, CsLspSymbolRows* output);
void cs_lsp_free_symbols(CsLspSymbolRows* symbols);

typedef struct {
    unsigned usings;
    unsigned alias;
    unsigned static_keyword;
    unsigned namespace_or_type;
} CsLspContextFields;

typedef struct {
    Str namespace_name;
    StrList usings;
    StrList enclosing;
    const void* type_decl;
    const void* member_decl;
    bool in_static;
} CsLspContext;

void cs_lsp_context_at(const CsLspSymbolOps* ops, CsLspContextFields fields, CsGreenText source,
                        const void* root, const void* node, CsLspContext* context);
void cs_lsp_context_free(CsLspContext* context);

typedef struct {
    Str owner;
    Str name;
    Str type;
    Str parameters;
    Str signature;
    Str documentation;
    const char* kind;
    CsSourceRange range;
    bool is_static;
    bool is_extension;
} CsLspSourceMemberRow;

typedef struct {
    Str namespace_name;
    Str owner;
    Str name;
    Str signature;
    Str documentation;
    const char* kind;
    CsSourceRange range;
    StrList type_parameters;
    StrList bases;
} CsLspSourceTypeRow;

typedef struct {
    unsigned members;
    unsigned parameters;
    unsigned base_list;
    unsigned base_types;
    unsigned statement;
    const CsLspDocOps* documentation;
} CsLspSourceIndexOps;

typedef struct {
    struct {
        CsLspSourceTypeRow* items;
        size_t len;
        size_t cap;
    } types;
    struct {
        CsLspSourceMemberRow* items;
        size_t len;
        size_t cap;
    } members;
} CsLspSourceRows;

void cs_lsp_source_index(const CsLspSymbolOps* ops, const CsLspSourceIndexOps* index, CsGreenText source,
                         const CsSourceIndex* positions, const void* root, CsLspSourceRows* rows);
void cs_lsp_source_rows_free(CsLspSourceRows* rows);

extern const CsLspSymbolOps cs_lsp_symbol_ops;
extern const CsLspSourceIndexOps cs_lsp_source_index_ops;
extern const CsLspContextFields cs_lsp_context_fields;

#ifdef __cplusplus
}
#endif
#endif
