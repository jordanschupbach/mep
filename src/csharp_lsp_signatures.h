#ifndef MEP_CSHARP_LSP_SIGNATURES_H
#define MEP_CSHARP_LSP_SIGNATURES_H

#include "base/str.h"
#include "csharp_lsp_document.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CS_LSP_CALL_NONE,
    CS_LSP_CALL_MEMBER,
    CS_LSP_CALL_NAME,
    CS_LSP_CALL_CONSTRUCTOR,
    CS_LSP_CALL_INDEXER,
} CsLspCallKind;

typedef struct {
    CsLspCallKind kind;
    const CsPositionedNode* target;
    const CsPositionedNode* receiver;
    const CsPositionedNode* identifier;
    int active;
    int count;
} CsLspCallPosition;

typedef struct {
    StrView name;
    StrView type;
    StrView kind;
    StrView parameters;
    StrView documentation;
    bool extension;
    bool bcl;
} CsLspSignatureView;

typedef struct {
    Str label;
    Str documentation;
    StrList parameters;
} CsLspSignatureRow;

typedef struct {
    CsLspSignatureRow* items;
    size_t len;
    size_t cap;
    int active_signature;
    int active_parameter;
} CsLspSignatureRows;

typedef struct {
    size_t (*lookup)(void*, CsLspCallPosition call, StrView name);
    CsLspSignatureView (*candidate)(const void*, size_t);
} CsLspSignatureQueryOps;

void cs_lsp_signatures_at(const CsParsedTree* tree, int line, int column, const CsLspBindings* bindings,
                         const CsLspSignatureQueryOps* ops, void* context, CsLspSignatureRows* result);
void cs_lsp_free_signatures(CsLspSignatureRows* result);

#ifdef __cplusplus
}
#endif
#endif
