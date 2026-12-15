#ifndef RUST_AST_KINDS_H
#define RUST_AST_KINDS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t RustAstExprKind;
enum {
    RUST_AST_EXPR_Array,
    RUST_AST_EXPR_ConstBlock,
    RUST_AST_EXPR_Call,
    RUST_AST_EXPR_MethodCall,
    RUST_AST_EXPR_Tup,
    RUST_AST_EXPR_Binary,
    RUST_AST_EXPR_Unary,
    RUST_AST_EXPR_Move,
    RUST_AST_EXPR_Lit,
    RUST_AST_EXPR_Cast,
    RUST_AST_EXPR_Type,
    RUST_AST_EXPR_Let,
    RUST_AST_EXPR_If,
    RUST_AST_EXPR_While,
    RUST_AST_EXPR_ForLoop,
    RUST_AST_EXPR_Loop,
    RUST_AST_EXPR_Match,
    RUST_AST_EXPR_Closure,
    RUST_AST_EXPR_Block,
    RUST_AST_EXPR_Gen,
    RUST_AST_EXPR_Await,
    RUST_AST_EXPR_Use,
    RUST_AST_EXPR_TryBlock,
    RUST_AST_EXPR_Assign,
    RUST_AST_EXPR_AssignOp,
    RUST_AST_EXPR_Field,
    RUST_AST_EXPR_Index,
    RUST_AST_EXPR_Range,
    RUST_AST_EXPR_Underscore,
    RUST_AST_EXPR_Path,
    RUST_AST_EXPR_AddrOf,
    RUST_AST_EXPR_Break,
    RUST_AST_EXPR_Continue,
    RUST_AST_EXPR_Ret,
    RUST_AST_EXPR_InlineAsm,
    RUST_AST_EXPR_OffsetOf,
    RUST_AST_EXPR_MacCall,
    RUST_AST_EXPR_Struct,
    RUST_AST_EXPR_Repeat,
    RUST_AST_EXPR_Paren,
    RUST_AST_EXPR_Try,
    RUST_AST_EXPR_Yield,
    RUST_AST_EXPR_Yeet,
    RUST_AST_EXPR_Become,
    RUST_AST_EXPR_IncludedBytes,
    RUST_AST_EXPR_FormatArgs,
    RUST_AST_EXPR_UnsafeBinderCast,
    RUST_AST_EXPR_Err,
    RUST_AST_EXPR_Dummy,
};

typedef uint8_t RustAstPatKind;
enum {
    RUST_AST_PAT_Missing,
    RUST_AST_PAT_Wild,
    RUST_AST_PAT_Ident,
    RUST_AST_PAT_Struct,
    RUST_AST_PAT_TupleStruct,
    RUST_AST_PAT_Or,
    RUST_AST_PAT_Path,
    RUST_AST_PAT_Tuple,
    RUST_AST_PAT_Box,
    RUST_AST_PAT_Deref,
    RUST_AST_PAT_Ref,
    RUST_AST_PAT_Expr,
    RUST_AST_PAT_Range,
    RUST_AST_PAT_Slice,
    RUST_AST_PAT_Rest,
    RUST_AST_PAT_Never,
    RUST_AST_PAT_Guard,
    RUST_AST_PAT_Paren,
    RUST_AST_PAT_MacCall,
    RUST_AST_PAT_Err,
};

typedef uint8_t RustAstTyKind;
enum {
    RUST_AST_TY_Slice,
    RUST_AST_TY_Array,
    RUST_AST_TY_Ptr,
    RUST_AST_TY_Ref,
    RUST_AST_TY_PinnedRef,
    RUST_AST_TY_FnPtr,
    RUST_AST_TY_UnsafeBinder,
    RUST_AST_TY_Never,
    RUST_AST_TY_Tup,
    RUST_AST_TY_Path,
    RUST_AST_TY_TraitObject,
    RUST_AST_TY_ImplTrait,
    RUST_AST_TY_Paren,
    RUST_AST_TY_Typeof,
    RUST_AST_TY_Infer,
    RUST_AST_TY_ImplicitSelf,
    RUST_AST_TY_MacCall,
    RUST_AST_TY_CVarArgs,
    RUST_AST_TY_Pat,
    RUST_AST_TY_FieldOf,
    RUST_AST_TY_Err,
    RUST_AST_TY_Dummy,
};

typedef uint8_t RustAstItemKind;
enum {
    RUST_AST_ITEM_ExternCrate,
    RUST_AST_ITEM_Use,
    RUST_AST_ITEM_Static,
    RUST_AST_ITEM_Const,
    RUST_AST_ITEM_ConstBlock,
    RUST_AST_ITEM_Fn,
    RUST_AST_ITEM_Mod,
    RUST_AST_ITEM_ForeignMod,
    RUST_AST_ITEM_GlobalAsm,
    RUST_AST_ITEM_TyAlias,
    RUST_AST_ITEM_Enum,
    RUST_AST_ITEM_Struct,
    RUST_AST_ITEM_Union,
    RUST_AST_ITEM_Trait,
    RUST_AST_ITEM_TraitAlias,
    RUST_AST_ITEM_Impl,
    RUST_AST_ITEM_MacCall,
    RUST_AST_ITEM_MacroDef,
    RUST_AST_ITEM_Delegation,
    RUST_AST_ITEM_DelegationMac,
};

typedef uint8_t RustAstStmtKind;
enum {
    RUST_AST_STMT_Let,
    RUST_AST_STMT_Item,
    RUST_AST_STMT_Expr,
    RUST_AST_STMT_Semi,
    RUST_AST_STMT_Empty,
    RUST_AST_STMT_MacCall,
};

typedef uint8_t RustAstUnOp;
enum {
    RUST_AST_UN_Deref,
    RUST_AST_UN_Not,
    RUST_AST_UN_Neg,
};

const char* rust_ast_binop_str(uint8_t k);
const char* rust_ast_assignop_str(uint8_t k);
const char* rust_ast_unop_str(RustAstUnOp k);
const char* rust_ast_expr_kind_name(RustAstExprKind k);
const char* rust_ast_pat_kind_name(RustAstPatKind k);
const char* rust_ast_ty_kind_name(RustAstTyKind k);
const char* rust_ast_item_kind_name(RustAstItemKind k);
bool rust_ast_expr_is_complete(RustAstExprKind kind);
bool rust_ast_expr_requires_semi(RustAstExprKind kind, bool braced_macro);

#ifdef __cplusplus
}
#endif

#endif
