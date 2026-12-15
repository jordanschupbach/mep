#ifndef MEP_CRYSTAL_LSP_WALK_H
#define MEP_CRYSTAL_LSP_WALK_H

#include "base/array.h"
#include "crystal_lsp_positions.h"
#include "crystal_lsp_references.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    CrystalNodeKind kind;
    StrView name;
    bool has_receiver, has_block;
} CrystalStatement;
typedef struct {
    void (*visit)(void* context, size_t index, bool unreachable);
    CrystalStatement (*read)(void* context, size_t index);
} CrystalStatementOps;
void crystal_lsp_walk_statements(size_t count, const CrystalStatementOps* ops, void* context);

typedef struct {
    CrystalNodeKind kind;
    StrView name;
    size_t elements;
    void* operand;
} CrystalUnpackNode;
typedef struct {
    CrystalUnpackNode (*read)(const void* node);
    void* (*element)(const void* node, size_t index);
    void (*bind)(void* context, void* node, StrView name);
} CrystalUnpackOps;
void crystal_lsp_walk_unpack(void* node, const CrystalUnpackOps* ops, void* context);

typedef struct {
    void* default_value;
    bool named;
} CrystalParameter;
typedef struct {
    void* (*argument)(const void* declaration, size_t index);
    CrystalParameter (*read)(const void* argument);
    void (*visit)(void* context, void* node);
    void (*bind)(void* context, void* argument, bool abstract_owner);
} CrystalParameterOps;
void crystal_lsp_walk_parameters(const void* declaration, size_t count, void* double_splat, void* block,
                                 bool abstract, CrystalNodeKind body_kind, size_t body_count,
                                 const CrystalParameterOps* ops, void* context);

typedef struct {
    CrystalNodeKind kind;
    void* operand;
} CrystalAssignmentTarget;
typedef struct {
    CrystalAssignmentTarget (*target)(const void* node);
    void* (*item)(const void* context, bool value, size_t index);
    void (*visit)(void* context, void* node);
    void (*local)(void* context, void* target, bool write, void* value, void* type, int bind_kind);
    void (*constant)(void* context, void* target);
    void (*member)(void* context, void* target, bool class_var, bool definition);
} CrystalAssignmentOps;
void crystal_lsp_walk_assignment(CrystalNodeKind kind, void* target, void* value, void* type,
                                 size_t targets, size_t values, bool type_scope,
                                 const CrystalAssignmentOps* ops, void* context);

typedef struct {
    StrView name, receiver_root;
    void* receiver;
    void* block_argument;
    void* block;
    size_t arguments, named_arguments;
    bool named;
} CrystalAnalysisCall;
typedef struct {
    void* node;
    void* value;
    bool macro_declaration;
} CrystalAnalysisArgument;
typedef struct {
    int parent;
    bool closure, type_body, file_body;
} CrystalAnalysisScope;
typedef struct {
    CrystalAnalysisScope (*scope)(const void* context, int index);
    CrystalAnalysisArgument (*argument)(const void* context, size_t index, bool named);
    void (*visit)(void* context, void* node);
    void (*mark_macro)(void* context, int scope);
    void (*name)(void* context);
    void (*accessors)(void* context);
    void (*record)(void* context);
} CrystalAnalysisCallOps;

void crystal_lsp_mark_macro(int scope, CrystalAnalysisScope (*read)(const void*, int),
                            void (*mark)(void*, int), void* context);
void crystal_lsp_walk_call(CrystalAnalysisCall call, int scope, const CrystalAnalysisCallOps* ops, void* context);

typedef struct {
    StrView (*argument)(const void* context, size_t index);
    bool (*shadows)(const void* context, StrView name);
    void (*bind)(void* context, size_t index, bool shadow);
    void (*unpack)(void* context);
    void (*body)(void* context);
} CrystalBlockOps;
void crystal_lsp_walk_block(size_t arguments, const CrystalBlockOps* ops, void* context);

typedef struct {
    CrystalNodeKind kind;
    void* declaration;
    void* receiver;
    void* body;
    size_t arguments;
} CrystalCallable;
typedef struct {
    void (*record)(void* context, const char* kind, bool class_method, bool render_type);
    int (*enter)(void* context, bool proc);
    void (*leave)(void* context, int saved);
    void (*visit)(void* context, void* node);
    void (*parameters)(void* context, void* declaration);
    void (*foreign_parameter)(void* context, size_t index);
} CrystalCallableOps;
void crystal_lsp_walk_callable(CrystalCallable callable, const CrystalCallableOps* ops, void* context);

typedef struct {
    CrystalNodeKind kind;
    void* body;
    void* value;
    size_t members;
    bool is_struct, is_union;
} CrystalTypeDeclaration;
typedef struct {
    int (*record)(void* context, const char* kind, bool path, bool visit_superclass);
    void (*enter_owner)(void* context, int definition, bool path);
    void (*leave_owner)(void* context);
    int (*enter_scope)(void* context);
    void (*leave_scope)(void* context, int saved);
    void (*visit)(void* context, void* node);
    void* (*member)(void* context, size_t index);
    void (*enum_member)(void* context, void* member, int definition);
} CrystalTypeDeclarationOps;
void crystal_lsp_walk_type_declaration(CrystalTypeDeclaration type, const CrystalTypeDeclarationOps* ops, void* context);

typedef struct {
    void* (*type)(const void* context, size_t index);
    void (*visit)(void* context, void* node);
    void (*bind)(void* context, CrystalDiagRange range);
    CrystalPositionLine line;
} CrystalRescueOps;
void crystal_lsp_walk_rescue(size_t types, void* body, bool named, StrView name, CrystalAstLocation location,
                             size_t lines, const CrystalRescueOps* ops, void* context);

typedef void (*CrystalWalkNode)(void* context, void* node);
typedef struct {
    CrystalWalkNode statements, local, assignment, call, block, callable, type, rescue;
    void (*name)(void* context, void* node, CrystalNameKind kind);
    void (*include_type)(void* context, void* node, bool collect);
    void (*macro)(void* context);
    CrystalWalkNode require, children;
} CrystalAnalysisWalkOps;
void crystal_lsp_walk_node(CrystalNodeKind kind, void* node, const CrystalAnalysisWalkOps* ops, void* context);

typedef struct {
    void* node;
    CrystalAstLocation location;
} CrystalWalkChild;
typedef void (*CrystalUnknownChildOrder)(CrystalWalkChild* children, size_t count);
void crystal_lsp_walk_children(CrystalWalkChild* children, size_t count, CrystalUnknownChildOrder legacy_order,
                               CrystalWalkNode visit, void* context);

typedef struct {
    StrView name, type;
} CrystalAccessorArgument;
typedef struct {
    CrystalAccessorArgument (*argument)(void* context, size_t index);
    void (*method)(void* context, size_t index, const char* kind, StrView name, StrView signature,
                   StrView type, bool class_method);
    void (*variable)(void* context, size_t index, StrView name);
} CrystalAccessorOps;
void crystal_lsp_walk_accessors(StrView macro, size_t arguments, const CrystalAccessorOps* ops, void* context);

typedef struct {
    CrystalAccessorArgument (*argument)(void* context, size_t index);
    void (*enter)(void* context);
    void (*leave)(void* context);
    void (*method)(void* context, size_t index, const char* kind, StrView name, StrView signature,
                   StrView type, bool class_method);
} CrystalRecordOps;
void crystal_lsp_walk_record(StrView macro, bool path_name, size_t arguments, const CrystalRecordOps* ops, void* context);

typedef struct { Str owner; int definition; } CrystalTypeOwner;
typedef ARRAY(CrystalTypeOwner) CrystalTypeOwners;
void crystal_lsp_owner_push(CrystalTypeOwners* owners, StrView owner, int definition);
void crystal_lsp_owner_pop(CrystalTypeOwners* owners);
void crystal_lsp_owners_free(CrystalTypeOwners* owners);
StrView crystal_lsp_owner_name(const CrystalTypeOwners* owners);
int crystal_lsp_owner_definition(const CrystalTypeOwners* owners);
void crystal_lsp_qualified_name(Str* output, StrView owner, StrView name, bool global);

#ifdef __cplusplus
}
#endif

#endif
