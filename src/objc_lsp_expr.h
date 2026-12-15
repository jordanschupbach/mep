#ifndef MEP_OBJC_LSP_EXPR_H
#define MEP_OBJC_LSP_EXPR_H

#include "objc_lsp_lex.h"

#ifdef __cplusplus
extern "C" {
#endif

bool objc_is_reserved(StrView word);
bool objc_is_qualifier(StrView word);
// Class and generic element names borrow from the input type.
StrView objc_type_name(StrView type);
StrView objc_element_type_name(StrView type);

typedef bool (*ObjcIsClass)(StrView name, const void *context);
typedef struct ObjcExpr {
    StrView source;
    const ObjcLex *lex;
    ObjcIsClass is_class;
    const void *context;
} ObjcExpr;

typedef ARRAY(int) ObjcSelectorParts;

StrView objc_expr_token_text(ObjcExpr expr, int index);
bool objc_expr_token_is(ObjcExpr expr, int index, const char *word);
int objc_expr_partner(ObjcExpr expr, int index);
bool objc_looks_like_type(ObjcExpr expr, int start, int end);
bool objc_is_message_start(ObjcExpr expr, int index);
int objc_receiver_end(ObjcExpr expr, int start, int limit);
int objc_open_bracket_before(ObjcExpr expr, int index, const char *which);
// A standalone colon identifies an unnamed selector part. Free with array_free.
ObjcSelectorParts objc_selector_parts(ObjcExpr expr, int receiver_end, int limit);

typedef struct ObjcMessagePosition {
    int open, receiver_end;
} ObjcMessagePosition;

// An absent message has open == -1; receiver_end == -1 while typing its receiver.
ObjcMessagePosition objc_message_position(ObjcExpr expr, int before);

#ifdef __cplusplus
}
#endif
#endif
