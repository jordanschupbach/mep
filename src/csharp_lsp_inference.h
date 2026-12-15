#ifndef MEP_CSHARP_LSP_INFERENCE_H
#define MEP_CSHARP_LSP_INFERENCE_H

#include "base/str.h"
#include "csharp_syntax_kind_facts.h"
#include "csharp_tree_positions.h"
#include "csharp_lsp_scope.h"
#include "csharp_lsp_type_name.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CS_LSP_INFER_UNKNOWN,
    CS_LSP_INFER_FIXED,
    CS_LSP_INFER_RECURSE,
    CS_LSP_INFER_DECLARED,
    CS_LSP_INFER_THIS,
    CS_LSP_INFER_BASE,
    CS_LSP_INFER_AWAIT,
    CS_LSP_INFER_CONDITIONAL,
    CS_LSP_INFER_ADD,
    CS_LSP_INFER_NAME,
    CS_LSP_INFER_STATIC_TYPE,
    CS_LSP_INFER_MEMBER,
    CS_LSP_INFER_INVOKE_MEMBER,
    CS_LSP_INFER_INVOKE_NAME,
    CS_LSP_INFER_INDEXER,
} CsLspInferenceAction;

typedef struct {
    CsLspInferenceAction action;
    const char* full_name;
    const CsPositionedNode* first;
    const CsPositionedNode* second;
    const CsPositionedNode* identifier;
    size_t arguments;
} CsLspInference;

CsLspInference cs_lsp_classify_expression(const CsPositionedNode* expression);
bool cs_lsp_supports_nullable_value(StrView full_name);
void cs_lsp_tuple_metadata_name(size_t arity, Str* output);
bool cs_lsp_member_accessible(StrView kind, bool is_static, bool static_receiver, bool protected_member,
                             const CsPositionedNode* context);

typedef enum {
    CS_LSP_LOCAL_INFER_UNKNOWN,
    CS_LSP_LOCAL_INFER_DECLARED,
    CS_LSP_LOCAL_INFER_COLLECTION,
    CS_LSP_LOCAL_INFER_INITIALIZER,
    CS_LSP_LOCAL_INFER_EXCEPTION,
} CsLspLocalInference;

CsLspLocalInference cs_lsp_classify_local(const CsLspBindingDecl* declaration, CsGreenText source);
bool cs_lsp_find_enclosing(size_t count, void* context, bool (*visit)(void*, size_t));

typedef struct {
    StrView kind;
    StrView parameters;
    bool extension;
} CsLspMethodCandidate;

size_t cs_lsp_choose_method(const void* context, size_t count, size_t arguments,
                            CsLspMethodCandidate (*candidate)(const void*, size_t));

typedef enum {
    CS_LSP_INFER_ENCLOSING_MEMBERS,
    CS_LSP_INFER_ACCESSIBLE_MEMBERS,
    CS_LSP_INFER_ALL_MEMBERS,
} CsLspInferenceMembers;

typedef struct {
    bool known;
    bool static_reference;
    bool array;
    StrView namespace_name;
} CsLspInferenceValue;

typedef struct {
    void (*infer)(void*, const CsPositionedNode*, int depth, size_t slot);
    void (*declared)(void*, const CsPositionedNode*);
    void (*local)(void*, int symbol, int depth);
    void (*resolve)(void*, StrView text, bool use_expression);
    void (*enclosing_type)(void*, bool base);
    CsLspInferenceValue (*value)(const void*, size_t slot);
    void (*full_name)(const void*, size_t slot, Str* output);
    void (*set_static)(void*);
    bool (*namespace_exists)(const void*, StrView name);
    void (*set_namespace)(void*, StrView name);
    bool (*substitution)(void*, size_t slot, const char* parameter);
    void (*array_element)(void*);
    size_t (*members)(void*, CsLspInferenceMembers mode, StrView name);
    CsLspMethodCandidate (*member)(const void*, size_t index);
    void (*member_type)(void*, size_t index);
} CsLspExpressionOps;

/* Returns the slot containing the inferred type, or SV_NPOS for unknown. */
size_t cs_lsp_infer_expression(const CsPositionedNode* node, int depth, const CsLspBindings* bindings,
                              const CsLspExpressionOps* ops, void* context);

typedef struct {
    void (*name)(const void* context, size_t index, Str* output);
    bool (*visit)(void* context, size_t index);
    size_t (*expand)(void* context, size_t index);
} CsLspTypeWalkOps;

void cs_lsp_bind_type_arguments(const char* bcl_name, size_t source_parameter_count, size_t argument_count,
                                void* context, StrView (*source_parameter)(const void*, size_t),
                                void (*bind)(void*, StrView name, size_t argument));
const char* cs_lsp_foreach_type_parameter(StrView full_name);

bool cs_lsp_walk_type_bases(const CsLspTypeWalkOps* ops, void* context, bool include_inherited);
bool cs_lsp_inherited_member_visible(bool constructor, bool method, bool hidden);
bool cs_lsp_receiver_type_matches(StrView full_name, StrView expected);

typedef enum {
    CS_LSP_EXTENSION_NO_MATCH,
    CS_LSP_EXTENSION_ARRAY,
    CS_LSP_EXTENSION_BIND_RECEIVER,
    CS_LSP_EXTENSION_BIND_ELEMENT,
    CS_LSP_EXTENSION_SEARCH_BASES,
} CsLspExtensionMatch;

CsLspExtensionMatch cs_lsp_extension_match_kind(const CsLspTypeName* receiver, StrView signature,
                                               StrView method, bool is_array);
bool cs_lsp_extension_match_base(const CsLspTypeName* receiver, StrView full_name, const char* bcl_declaration,
                                 size_t type_parameter_count, void* context,
                                 StrView (*parameter)(const void*, size_t),
                                 void (*bind)(void*, StrView parameter, StrView argument));

void cs_lsp_bcl_bases(StrView kind, StrView base, StrView interfaces, bool array,
                      void (*emit)(void*, StrView), void* context);
const char* cs_lsp_source_fallback_base(StrView kind, bool has_class_base);

#ifdef __cplusplus
}
#endif
#endif
