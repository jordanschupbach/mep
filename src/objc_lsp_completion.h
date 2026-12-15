#ifndef MEP_OBJC_LSP_COMPLETION_H
#define MEP_OBJC_LSP_COMPLETION_H

#include "objc_lsp_decl.h"
#include "objc_lsp_type.h"

#ifdef __cplusplus
extern "C" {
#endif

// Internal declaration categories used by completion's index adapters.
typedef enum ObjcCompletionDeclKind {
    OBJC_COMPLETE_CLASS, OBJC_COMPLETE_CATEGORY, OBJC_COMPLETE_PROTOCOL,
    OBJC_COMPLETE_METHOD, OBJC_COMPLETE_PROPERTY, OBJC_COMPLETE_IVAR,
    OBJC_COMPLETE_FUNCTION, OBJC_COMPLETE_STRUCT, OBJC_COMPLETE_ENUM,
    OBJC_COMPLETE_ENUM_CONST, OBJC_COMPLETE_TYPEDEF, OBJC_COMPLETE_MACRO,
    OBJC_COMPLETE_VARIABLE, OBJC_COMPLETE_FIELD,
} ObjcCompletionDeclKind;

typedef struct ObjcCompletionDecl {
    ObjcCompletionDeclKind kind;
    StrView name, type, signature, doc;
    bool class_member, has_params;
} ObjcCompletionDecl;

typedef bool (*ObjcCompletionVisitDecl)(ObjcCompletionDecl decl, void *context);

typedef struct ObjcCompletionLookup {
    const void *context;
    void (*members)(const void *context, StrView class_name, ObjcCompletionVisitDecl visit, void *visitor);
    void (*fields)(const void *context, StrView class_name, ObjcCompletionVisitDecl visit, void *visitor);
    void (*all)(const void *context, ObjcCompletionVisitDecl visit, void *visitor);
    StrView (*enclosing_class)(const void *context, int line, int col);
} ObjcCompletionLookup;

typedef struct ObjcCompletionItem {
    StrView label, insert, detail, doc;
    int kind, replace_start, replace_end;
} ObjcCompletionItem;

// Item views are valid only during the callback.
typedef void (*ObjcCompletionEmit)(ObjcCompletionItem item, void *context);

void objc_complete(ObjcExpr expr, ObjcTypeLookup types, ObjcCompletionLookup lookup,
                   const ObjcLocals *locals, StrView line_text, size_t line_start, int line, int column,
                   ObjcCompletionEmit emit, void *context);
bool objc_is_completion_keyword(StrView word);

#ifdef __cplusplus
}
#endif
#endif
