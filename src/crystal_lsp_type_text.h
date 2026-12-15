#ifndef MEP_CRYSTAL_LSP_TYPE_TEXT_H
#define MEP_CRYSTAL_LSP_TYPE_TEXT_H

#include "crystal_lsp_positions.h"
#include "crystal_lsp_references.h"

#ifdef __cplusplus
extern "C" {
#endif

const char* crystal_lsp_literal_type(CrystalNodeKind kind, CrystalNumberKind number);
void crystal_lsp_header_text(Str* output, CrystalAstLocation start, size_t line_count,
                             CrystalPositionLine line_at, const void* context);

typedef enum {
    CRYSTAL_TYPE_SUFFIX_NONE, CRYSTAL_TYPE_SUFFIX_QUESTION,
    CRYSTAL_TYPE_SUFFIX_ASTERISK, CRYSTAL_TYPE_SUFFIX_BRACKET
} CrystalTypeSuffix;
typedef struct {
    CrystalNodeKind kind;
    CrystalTypeSuffix suffix;
    bool global_path;
    const void* name_node;
    const void* operand;
    StrView value;
    size_t names, arguments, named_arguments;
} CrystalTypeTextNode;
typedef struct {
    StrView name;
    const void* value;
} CrystalTypeNamedArgument;
typedef struct {
    CrystalTypeTextNode (*node)(const void* node);
    StrView (*name)(const void* node, size_t index);
    const void* (*argument)(const void* node, size_t index);
    CrystalTypeNamedArgument (*named_argument)(const void* node, size_t index);
} CrystalTypeTextOps;

void crystal_lsp_type_text(Str* output, const void* node, const CrystalTypeTextOps* ops);

typedef struct {
    CrystalNodeKind kind, receiver_kind;
    CrystalNumberKind number;
    StrView name;
    const void* explicit_type;
    const void* receiver;
    const void* first;
    const void* second;
    size_t elements;
    bool typed_hash;
} CrystalInferNode;
typedef struct {
    const void* declared_type;
    const void* first_value;
} CrystalInferLocal;
typedef struct {
    StrView kind, name, owner, return_type;
} CrystalInferDefinition;
typedef struct {
    CrystalInferNode (*node)(const void* node);
    const void* (*element)(const void* node, size_t index);
    void (*render)(Str* output, const void* node);
    CrystalInferLocal (*local)(const void* context, const void* node);
    CrystalInferDefinition (*definition)(const void* context, size_t index);
} CrystalInferOps;

void crystal_lsp_infer_type(Str* output, const void* node, int depth, size_t definitions,
                            const CrystalInferOps* ops, const void* context);

typedef struct { StrView signature, owner, documentation; } CrystalMethodText;
typedef CrystalMethodText (*CrystalMethodTextRead)(const void* context, size_t index);
void crystal_lsp_method_doc(Str* output, CrystalMethodText method);
void crystal_lsp_method_hover(Str* output, size_t count, CrystalMethodTextRead read, const void* context);
void crystal_lsp_variable_hover(Str* output, StrView name, StrView type, StrView label, StrView owner);

typedef struct {
    StrView name, owner, kind, signature, documentation, path;
    CrystalDiagRange range;
} CrystalTypeDefinition;
typedef CrystalTypeDefinition (*CrystalTypeDefinitionRead)(const void* context, bool project, size_t index);
typedef struct { bool found; StrView path; CrystalDiagRange range; } CrystalTypeLookup;
CrystalTypeLookup crystal_lsp_type_lookup(Str* text, StrView name, StrView owner, size_t file_count,
                                          size_t project_count, CrystalTypeDefinitionRead read, const void* context);

typedef struct {
    StrView name, type;
    bool parameter, block_parameter;
} CrystalHoverLocal;
typedef struct {
    CrystalHoverLocal (*local)(void* context);
    size_t (*methods)(void* context);
    CrystalMethodTextRead method;
    bool (*type)(void* context, Str* output);
    StrView (*member_type)(void* context);
} CrystalHoverOps;
bool crystal_lsp_hover_text(Str* output, CrystalTargetKind target, const CrystalNamedReference* name,
                           const CrystalHoverOps* ops, void* context);

typedef struct {
    CrystalDiagRange (*local)(void* context);
    size_t (*methods)(void* context);
    CrystalTypeLookup (*method)(const void* context, size_t index);
    CrystalTypeLookup (*type)(void* context);
} CrystalDefinitionOps;
CrystalTypeLookup crystal_lsp_definition_target(CrystalTargetKind target, const CrystalNamedReference* name,
                                                const CrystalNameOccurrences* occurrences,
                                                const CrystalDefinitionOps* ops, void* context);

typedef void (*CrystalNavigationEmit)(void* context, CrystalDiagRange range, StrView text);
bool crystal_lsp_document_hover(const StrList* lines, int line, int column, const CrystalProjectDefinitions* project,
                                CrystalNavigationEmit emit, void* context);
bool crystal_lsp_document_definition(const StrList* lines, int line, int column, const CrystalProjectDefinitions* project,
                                     CrystalNavigationEmit emit, void* context);

#ifdef __cplusplus
}
#endif

#endif
