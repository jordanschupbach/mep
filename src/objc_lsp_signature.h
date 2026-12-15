#ifndef MEP_OBJC_LSP_SIGNATURE_H
#define MEP_OBJC_LSP_SIGNATURE_H

#include "objc_lsp_type.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObjcSignatureParam {
    StrView keyword, type, name;
} ObjcSignatureParam;

typedef struct ObjcSignatureDecl {
    StrView name, type, doc;
    const void *params;
    size_t count;
    ObjcSignatureParam (*param_at)(const void *params, size_t index);
    bool class_member, variadic;
} ObjcSignatureDecl;

typedef struct ObjcSignatureCandidates {
    StrView prefix;
    ObjcSignatureDecl best;
    size_t count;
} ObjcSignatureCandidates;

// Lookups borrow declarations and their strings until signature rendering finishes.
typedef struct ObjcSignatureLookup {
    const void *context;
    void (*methods)(const void *context, const ObjcType *receiver, ObjcSignatureCandidates *candidates);
    bool (*function)(const void *context, StrView name, ObjcSignatureDecl *decl);
} ObjcSignatureLookup;

typedef struct ObjcSignature {
    bool found;
    Str label, documentation;
    StrList params;
    int active_param;
} ObjcSignature;

void objc_signature_consider(ObjcSignatureCandidates *candidates, ObjcSignatureDecl decl);
ObjcSignature objc_signature_at(ObjcExpr expr, ObjcTypeLookup types, ObjcSignatureLookup lookup, int before);
void objc_signature_free(ObjcSignature *signature);

#ifdef __cplusplus
}
#endif
#endif
