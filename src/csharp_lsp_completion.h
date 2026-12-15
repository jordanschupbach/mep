#ifndef MEP_CSHARP_LSP_COMPLETION_H
#define MEP_CSHARP_LSP_COMPLETION_H

#include "base/str.h"
#include "csharp_tree_positions.h"
#include "csharp_lsp_scope.h"
#include "csharp_parse_driver.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CsLspCompletion CsLspCompletion;
typedef struct {
    Str label;
    Str detail;
    Str documentation;
    Str sort;
    int kind;
} CsLspCompletionRow;

void cs_lsp_completion_free(CsLspCompletion* completion);
int cs_lsp_completion_start(const CsLspCompletion* completion);
typedef enum {
    CS_LSP_COMPLETION_NAMESPACE_TYPE,
    CS_LSP_COMPLETION_NESTED_TYPE,
    CS_LSP_COMPLETION_VISIBLE_TYPE,
} CsLspCompletionType;

void cs_lsp_completion_type(CsLspCompletion* completion, CsLspCompletionType context,
                            StrView display, StrView kind, StrView detail, StrView documentation);
void cs_lsp_completion_namespace(CsLspCompletion* completion, StrView parent, StrView name);
size_t cs_lsp_completion_count(const CsLspCompletion* completion);
const CsLspCompletionRow* cs_lsp_completion_at(const CsLspCompletion* completion, size_t index);
int cs_lsp_completion_kind(StrView name);

typedef struct {
    StrView namespace_name;
    StrView static_type_name;
    bool known;
    bool is_static;
} CsLspCompletionReceiver;

typedef struct {
    CsLspCompletionReceiver (*receiver)(void*, const CsPositionedNode*);
    void (*members)(void*, CsLspCompletion*, const CsPositionedNode*, bool qualified);
    void (*types)(void*, CsLspCompletion*, const CsPositionedNode*, StrView namespace_name, CsLspCompletionType);
    void (*namespaces)(void*, CsLspCompletion*, StrView parent);
    void (*local_type)(void*, int symbol, Str* output);
} CsLspCompletionOps;

CsLspCompletion* cs_lsp_completions_at(const CsParsedTree* tree, const CsLspBindings* bindings, StrView line_text,
                                      int line, int column, const CsLspCompletionOps* ops, void* context);

typedef struct {
    StrView namespace_name;
    bool is_static;
} CsLspNameReceiver;

typedef struct {
    CsLspNameReceiver (*receiver)(void*, const CsPositionedNode*);
    bool (*members)(void*, const CsPositionedNode*, StrView name, bool qualified);
    bool (*resolve_type)(void*, const CsPositionedNode*, StrView text);
    bool (*namespace_exists)(const void*, StrView name);
} CsLspNameResolveOps;

const CsPositionedNode* cs_lsp_resolve_name_site(const CsPositionedNode* token, CsGreenText source,
                                                const CsLspNameResolveOps* ops, void* context, Str* namespace_name);

typedef struct {
    StrView name;
    StrView kind;
    StrView detail;
    StrView documentation;
    bool extension;
} CsLspMemberDisplay;

void cs_lsp_completion_members(CsLspCompletion* completion, size_t count, const void* context,
                               StrView (*name)(const void*, size_t),
                               CsLspMemberDisplay (*view)(const void*, size_t));
const char* cs_lsp_local_kind_name(CsLspLocalKind kind);

typedef struct {
    const CsPositionedNode* declaration;
    size_t members;
    bool has_type;
    StrView namespace_name;
} CsLspHoverTarget;

typedef struct {
    bool (*predefined)(void*, const CsPositionedNode*, Str* output);
    void (*local_type)(void*, int symbol, Str* output);
    CsLspHoverTarget (*target)(void*, const CsPositionedNode*);
    void (*render_type)(void*, Str* output);
    void (*render_members)(void*, Str* output);
} CsLspHoverOps;

bool cs_lsp_hover_at(const CsParsedTree* tree, const CsPositionedNode* token, const CsLspBindings* bindings,
                     const CsLspHoverOps* ops, void* context, CsSourceRange* range, Str* output);

typedef struct {
    StrView path;
    CsSourceRange range;
} CsLspDefinitionTarget;

typedef struct {
    CsLspHoverTarget (*target)(void*, const CsPositionedNode*);
    bool (*source_member)(const void*, size_t index, CsLspDefinitionTarget* result);
    bool (*source_type)(const void*, CsLspDefinitionTarget* result);
} CsLspDefinitionOps;

bool cs_lsp_definition_at(const CsParsedTree* tree, const CsPositionedNode* token, const CsLspBindings* bindings,
                           const CsLspDefinitionOps* ops, void* context, CsLspDefinitionTarget* result);

void cs_lsp_hover_block(StrView code, StrView documentation, Str* output);
void cs_lsp_hover_type(StrView signature, StrView full_name, StrView documentation, bool bcl, Str* output);
void cs_lsp_hover_members(size_t count, const void* context, StrView (*display)(const void*, size_t),
                          StrView (*documentation)(const void*, size_t), Str* output);

#ifdef __cplusplus
}
#endif
#endif
