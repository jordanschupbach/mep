#ifndef MEP_GO_LSP_TYPES_H
#define MEP_GO_LSP_TYPES_H

#include "go_lsp_analysis.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoLspTypeRef {
    GoAstNode *expr;
    StrView package;  // empty for a type written in this file
} GoLspTypeRef;

typedef struct GoLspNamedType {
    int symbol;
    StrView path, name;
    GoLspTypeRef literal;
} GoLspNamedType;

typedef struct GoLspMember {
    StrView name;
    Str detail, doc;
    GoLspTypeRef type;
    GoAstPos pos;
    bool method, deprecated;
} GoLspMember;

typedef ARRAY(GoLspMember) GoLspMembers;

int go_lsp_symbol_of_ident(const GoLspAnalysis *analysis, const GoAstIdent *id);
GoLspNamedType go_lsp_named_type(const GoLspAnalysis *analysis, GoLspTypeRef type);
GoLspTypeRef go_lsp_underlying_type(const GoLspAnalysis *analysis, GoLspTypeRef type);
GoLspTypeRef go_lsp_type_of(const GoLspAnalysis *analysis, GoAstNode *expr, GoAstPos at, int depth);
void go_lsp_members(const GoLspAnalysis *analysis, GoLspTypeRef type, GoLspMembers *out);
void go_lsp_members_after(const GoLspAnalysis *analysis, const GoLspRef *ref, GoLspMembers *out);
void go_lsp_members_free(GoLspMembers *members);
GoAstPos go_lsp_selector_declaration(const GoLspAnalysis *analysis, const GoLspRef *ref);
Str go_lsp_decl_text(const GoLspAnalysis *analysis, const GoLspSym *sym);

#ifdef __cplusplus
}
#endif
#endif
