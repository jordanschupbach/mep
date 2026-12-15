#ifndef MEP_CRYSTAL_AST_STORAGE_H
#define MEP_CRYSTAL_AST_STORAGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "crystal_lex_text.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t CrystalNodeKind;
enum {
    CRYSTAL_NODE_Nop,
    CRYSTAL_NODE_Expressions,
    CRYSTAL_NODE_NilLiteral,
    CRYSTAL_NODE_BoolLiteral,
    CRYSTAL_NODE_NumberLiteral,
    CRYSTAL_NODE_CharLiteral,
    CRYSTAL_NODE_StringLiteral,
    CRYSTAL_NODE_StringInterpolation,
    CRYSTAL_NODE_SymbolLiteral,
    CRYSTAL_NODE_ArrayLiteral,
    CRYSTAL_NODE_HashLiteral,
    CRYSTAL_NODE_NamedTupleLiteral,
    CRYSTAL_NODE_RangeLiteral,
    CRYSTAL_NODE_RegexLiteral,
    CRYSTAL_NODE_TupleLiteral,
    CRYSTAL_NODE_Var,
    CRYSTAL_NODE_Block,
    CRYSTAL_NODE_Call,
    CRYSTAL_NODE_NamedArgument,
    CRYSTAL_NODE_If,
    CRYSTAL_NODE_Unless,
    CRYSTAL_NODE_Assign,
    CRYSTAL_NODE_OpAssign,
    CRYSTAL_NODE_MultiAssign,
    CRYSTAL_NODE_InstanceVar,
    CRYSTAL_NODE_ReadInstanceVar,
    CRYSTAL_NODE_ClassVar,
    CRYSTAL_NODE_Global,
    CRYSTAL_NODE_And,
    CRYSTAL_NODE_Or,
    CRYSTAL_NODE_Arg,
    CRYSTAL_NODE_ProcNotation,
    CRYSTAL_NODE_Def,
    CRYSTAL_NODE_Macro,
    CRYSTAL_NODE_Not,
    CRYSTAL_NODE_PointerOf,
    CRYSTAL_NODE_SizeOf,
    CRYSTAL_NODE_InstanceSizeOf,
    CRYSTAL_NODE_AlignOf,
    CRYSTAL_NODE_InstanceAlignOf,
    CRYSTAL_NODE_Out,
    CRYSTAL_NODE_OffsetOf,
    CRYSTAL_NODE_VisibilityModifier,
    CRYSTAL_NODE_IsA,
    CRYSTAL_NODE_RespondsTo,
    CRYSTAL_NODE_Require,
    CRYSTAL_NODE_When,
    CRYSTAL_NODE_Case,
    CRYSTAL_NODE_Select,
    CRYSTAL_NODE_ImplicitObj,
    CRYSTAL_NODE_Path,
    CRYSTAL_NODE_ClassDef,
    CRYSTAL_NODE_ModuleDef,
    CRYSTAL_NODE_AnnotationDef,
    CRYSTAL_NODE_While,
    CRYSTAL_NODE_Until,
    CRYSTAL_NODE_Generic,
    CRYSTAL_NODE_TypeDeclaration,
    CRYSTAL_NODE_UninitializedVar,
    CRYSTAL_NODE_Rescue,
    CRYSTAL_NODE_ExceptionHandler,
    CRYSTAL_NODE_ProcLiteral,
    CRYSTAL_NODE_ProcPointer,
    CRYSTAL_NODE_Union,
    CRYSTAL_NODE_Self,
    CRYSTAL_NODE_Return,
    CRYSTAL_NODE_Break,
    CRYSTAL_NODE_Next,
    CRYSTAL_NODE_Yield,
    CRYSTAL_NODE_Include,
    CRYSTAL_NODE_Extend,
    CRYSTAL_NODE_LibDef,
    CRYSTAL_NODE_FunDef,
    CRYSTAL_NODE_TypeDef,
    CRYSTAL_NODE_CStructOrUnionDef,
    CRYSTAL_NODE_EnumDef,
    CRYSTAL_NODE_ExternalVar,
    CRYSTAL_NODE_Alias,
    CRYSTAL_NODE_Metaclass,
    CRYSTAL_NODE_Cast,
    CRYSTAL_NODE_NilableCast,
    CRYSTAL_NODE_TypeOf,
    CRYSTAL_NODE_Annotation,
    CRYSTAL_NODE_MacroExpression,
    CRYSTAL_NODE_MacroLiteral,
    CRYSTAL_NODE_MacroVerbatim,
    CRYSTAL_NODE_MacroIf,
    CRYSTAL_NODE_MacroFor,
    CRYSTAL_NODE_MacroVar,
    CRYSTAL_NODE_Underscore,
    CRYSTAL_NODE_Splat,
    CRYSTAL_NODE_DoubleSplat,
    CRYSTAL_NODE_MagicConstant,
    CRYSTAL_NODE_Asm,
    CRYSTAL_NODE_AsmOperand,
};

const char* crystal_node_kind_name(CrystalNodeKind kind);

typedef struct CrystalAstStorage CrystalAstStorage;
typedef void (*CrystalAstInit)(void* node, CrystalNodeKind kind);
typedef void (*CrystalAstDestroy)(void* node);
/* Allocates a node with fundamental alignment and registers it after initialization. */
void* crystal_ast_storage_make(CrystalAstStorage** storage, size_t node_size, CrystalNodeKind kind,
                               CrystalAstInit init);
size_t crystal_ast_storage_size(const CrystalAstStorage* storage);
void crystal_ast_storage_free(CrystalAstStorage* storage, CrystalAstDestroy destroy);

typedef struct { int line, column; } CrystalAstLocation;
typedef struct {
    CrystalNodeKind kind;
    CrystalAstLocation start, end;
    bool has_children;
    const void* first_child;
    const void* last_child;
    const void* last_assignment;
    const void* value;
    const void* right;
    const void* expression;
    const void* name;
} CrystalAstLocationView;
typedef CrystalAstLocationView (*CrystalAstReadLocation)(const void* node);
CrystalAstLocation crystal_ast_location(const void* node, bool end, CrystalAstReadLocation read);
bool crystal_ast_is_unary(CrystalNodeKind kind);
bool crystal_ast_accepts_doc(CrystalNodeKind kind);
typedef enum {
    CRYSTAL_VISIBILITY_IGNORE, CRYSTAL_VISIBILITY_SET, CRYSTAL_VISIBILITY_TARGET
} CrystalAstVisibilityAction;
CrystalAstVisibilityAction crystal_ast_visibility_action(CrystalNodeKind kind);

typedef struct { const char* text; size_t length; } CrystalAstText;
typedef CrystalAstText (*CrystalAstNamePart)(const void* context, size_t index);
typedef struct {
    CrystalNodeKind kind;
    CrystalAstText primary;
    CrystalAstText variable;
    CrystalNodeKind variable_kind;
    size_t path_count;
    bool global_path;
} CrystalAstName;
int crystal_ast_name_size(CrystalAstName name, int* cached, CrystalAstNamePart part, const void* context);
void crystal_ast_dump_escape(CrystalAstText text, char quote, CrystalTextSink emit, void* context);

typedef enum { CRYSTAL_DUMP_NODE, CRYSTAL_DUMP_HASH_ENTRY, CRYSTAL_DUMP_NAMED_ENTRY } CrystalAstDumpChildKind;
typedef struct {
    CrystalAstDumpChildKind kind;
    CrystalAstText label, key;
    const void* first;
    const void* second;
} CrystalAstDumpChild;
typedef struct {
    CrystalNodeKind kind;
    const void* fields;
    size_t scalars, children;
} CrystalAstDumpNode;
typedef struct {
    CrystalAstDumpNode (*read)(const void* node);
    CrystalAstText (*scalar)(const void* fields, size_t index);
    CrystalAstDumpChild (*child)(const void* fields, size_t index);
    void (*release)(const void* fields);
    CrystalAstReadLocation location;
    CrystalTextSink emit;
} CrystalAstDumpOps;
void crystal_ast_dump(const void* root, const CrystalAstDumpOps* ops, void* context);

#ifdef __cplusplus
}
#endif

#endif
