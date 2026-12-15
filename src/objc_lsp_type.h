#ifndef MEP_OBJC_LSP_TYPE_H
#define MEP_OBJC_LSP_TYPE_H

#include "objc_lsp_expr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ObjcType {
    Str class_name, spelling;
    bool is_class;
} ObjcType;

typedef struct ObjcTypeLookup {
    const void *context;
    ObjcType (*name)(const void *context, StrView name, int token, int depth);
    ObjcType (*function)(const void *context, StrView name);
    ObjcType (*member)(const void *context, const ObjcType *base, StrView name, bool arrow);
    ObjcType (*message)(const void *context, const ObjcType *receiver, StrView selector);
} ObjcTypeLookup;

// Results, including callback results, transfer ownership to the caller.
ObjcType objc_type_from_spelling(StrView type);
ObjcType objc_type_result(StrView type, StrView container, const ObjcType *receiver);
ObjcType objc_type_of_end(ObjcExpr expr, ObjcTypeLookup lookup, int end, int depth);
ObjcType objc_local_type(ObjcExpr expr, ObjcTypeLookup lookup, StrView spelling, int initializer, int depth);
void objc_type_free(ObjcType *type);

#ifdef __cplusplus
}
#endif
#endif
