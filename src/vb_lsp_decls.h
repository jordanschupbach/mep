#ifndef MEP_VB_LSP_DECLS_H
#define MEP_VB_LSP_DECLS_H

#include "vb_lsp_source.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum VbDeclKind {
    VB_DECL_NAMESPACE, VB_DECL_CLASS, VB_DECL_STRUCTURE, VB_DECL_MODULE, VB_DECL_INTERFACE,
    VB_DECL_ENUM, VB_DECL_ENUM_MEMBER, VB_DECL_SUB, VB_DECL_FUNCTION, VB_DECL_CONSTRUCTOR,
    VB_DECL_PROPERTY, VB_DECL_FIELD, VB_DECL_CONST, VB_DECL_EVENT, VB_DECL_DELEGATE,
    VB_DECL_DECLARE, VB_DECL_OPERATOR
} VbDeclKind;

typedef struct VbDeclRange {
    int line, col, end_line, end_col;
} VbDeclRange;

typedef struct VbDeclParam {
    Str name, type, text;
} VbDeclParam;

typedef struct VbDeclaration {
    Str name, qualified, container, signature, type, doc;
    StrList bases;
    ARRAY(VbDeclParam) params;
    VbDeclKind kind, container_kind;
    bool shared;
    VbDeclRange range, selection;
    int parent, depth;
} VbDeclaration;

typedef ARRAY(VbDeclaration) VbDeclarations;

VbDeclarations vb_lsp_extract_declarations(const VbLspSource *source);
void vb_lsp_declarations_free(VbDeclarations *decls);

#ifdef __cplusplus
}
#endif

#endif
