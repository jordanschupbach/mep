#ifndef MEP_OBJC_LSP_DECL_H
#define MEP_OBJC_LSP_DECL_H

#include "objc_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObjcMacro {
    StrView name, signature, doc;
    ObjcToken range;
    int name_col;
} ObjcMacro;

typedef struct ObjcPreprocessorVisitor {
    void *context;
    void (*import_file)(void *context, StrView spec);
    void (*macro)(void *context, ObjcMacro macro);
} ObjcPreprocessorVisitor;

// All visitor views are borrowed for the duration of the callback.
void objc_scan_preprocessor(StrView source, const ObjcLex *lex, ObjcPreprocessorVisitor visitor);

typedef struct ObjcClassHead {
    int name, body;
    bool implementation, category;
    StrView category_name, superclass;
    StrList protocols;
} ObjcClassHead;

// Indices refer to significant tokens. A missing name is -1; the protocol
// reader also sets name to -1 for a forward declaration.
ObjcClassHead objc_class_head(StrView source, const ObjcLex *lex, int start);
ObjcClassHead objc_protocol_head(StrView source, const ObjcLex *lex, int start);
int objc_skip_to(StrView source, const ObjcLex *lex, int start, int limit, StrView word);


typedef struct ObjcMemberDecl {
    int start, end, next, name;
    int type_start, type_end;
    bool class_member;
} ObjcMemberDecl;

typedef struct ObjcMethodParam {
    int keyword, name;
    int type_start, type_end;
    int local_token;
} ObjcMethodParam;

typedef struct ObjcMethodDecl {
    ObjcMemberDecl member;
    ARRAY(ObjcMethodParam) params;
    Str selector;
    int signature_end, body;
    bool variadic;
} ObjcMethodDecl;

// All indices are significant tokens. Name and type_start are -1 when absent.
ObjcMemberDecl objc_next_ivar(StrView source, const ObjcLex *lex, int start, int limit);
ObjcMemberDecl objc_property(StrView source, const ObjcLex *lex, int start);
ObjcMethodDecl objc_method(StrView source, const ObjcLex *lex, int start, bool resolve_locals);
void objc_method_free(ObjcMethodDecl *method);

typedef struct ObjcDeclExtent {
    int end, body, next;
    bool standalone_macro;
} ObjcDeclExtent;

typedef struct ObjcCDeclarator {
    int name, type_start, type_end;
} ObjcCDeclarator;

typedef struct ObjcCDecl {
    int function_name, signature_end;
    Str return_type;
    bool variadic;
    // Function parameter spans or, when function_name is -1, variable spans.
    ARRAY(ObjcCDeclarator) declarators;
} ObjcCDecl;

ObjcDeclExtent objc_c_extent(StrView source, const ObjcLex *lex, int start, int limit);
ObjcCDecl objc_c_declarators(StrView source, const ObjcLex *lex, int start, int end, int body);
void objc_c_decl_free(ObjcCDecl *decl);

typedef enum ObjcAggregateKind {
    OBJC_AGGREGATE_NONE, OBJC_AGGREGATE_ENUM, OBJC_AGGREGATE_STRUCT, OBJC_AGGREGATE_TYPEDEF,
} ObjcAggregateKind;

typedef struct ObjcAggregateDecl {
    ObjcAggregateKind kind;
    int name, signature_end;
    int type_start, type_end;
    int members_start, members_end;
    bool abbreviated_signature;
} ObjcAggregateDecl;

typedef struct ObjcAggregateMember {
    ObjcMemberDecl declaration;
    int signature_end, trailing_doc;
} ObjcAggregateMember;

ObjcAggregateDecl objc_aggregate_decl(StrView source, const ObjcLex *lex, int start, int end);
ObjcAggregateMember objc_aggregate_member(StrView source, const ObjcLex *lex, int start, int limit,
                                         ObjcAggregateKind kind);

typedef struct ObjcLocal {
    StrView name;  // Borrows from the token source.
    Str type;
    int init_tok, decl_tok, scope_end;
    int line, col;
} ObjcLocal;

typedef ARRAY(ObjcLocal) ObjcLocals;

void objc_local_add(ObjcLocals *locals, StrView name, StrView type, int decl_tok, int scope_end, int line, int col);
void objc_collect_locals(StrView source, const ObjcLex *lex, int open, int close, ObjcLocals *locals);
const ObjcLocal *objc_local_at(const ObjcLocals *locals, StrView name, int token);
void objc_locals_free(ObjcLocals *locals);

#ifdef __cplusplus
}
#endif
#endif
