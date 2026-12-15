#include "rust_ast_kinds.h"

#include "rust_parse_operator.h"

const char* rust_ast_binop_str(uint8_t k) {
    switch (k) {
    case RUST_BIN_Add: return "+";
    case RUST_BIN_Sub: return "-";
    case RUST_BIN_Mul: return "*";
    case RUST_BIN_Div: return "/";
    case RUST_BIN_Rem: return "%";
    case RUST_BIN_And: return "&&";
    case RUST_BIN_Or: return "||";
    case RUST_BIN_BitXor: return "^";
    case RUST_BIN_BitAnd: return "&";
    case RUST_BIN_BitOr: return "|";
    case RUST_BIN_Shl: return "<<";
    case RUST_BIN_Shr: return ">>";
    case RUST_BIN_Eq: return "==";
    case RUST_BIN_Lt: return "<";
    case RUST_BIN_Le: return "<=";
    case RUST_BIN_Ne: return "!=";
    case RUST_BIN_Ge: return ">=";
    case RUST_BIN_Gt: return ">";
    }
    return "?";
}

const char* rust_ast_assignop_str(uint8_t k) {
    switch (k) {
    case RUST_ASSIGN_AddAssign: return "+=";
    case RUST_ASSIGN_SubAssign: return "-=";
    case RUST_ASSIGN_MulAssign: return "*=";
    case RUST_ASSIGN_DivAssign: return "/=";
    case RUST_ASSIGN_RemAssign: return "%=";
    case RUST_ASSIGN_BitXorAssign: return "^=";
    case RUST_ASSIGN_BitAndAssign: return "&=";
    case RUST_ASSIGN_BitOrAssign: return "|=";
    case RUST_ASSIGN_ShlAssign: return "<<=";
    case RUST_ASSIGN_ShrAssign: return ">>=";
    }
    return "?";
}

const char* rust_ast_unop_str(RustAstUnOp k) {
    switch (k) {
    case RUST_AST_UN_Deref: return "*";
    case RUST_AST_UN_Not: return "!";
    case RUST_AST_UN_Neg: return "-";
    }
    return "?";
}

const char* rust_ast_expr_kind_name(RustAstExprKind k) {
    switch (k) {
    case RUST_AST_EXPR_Array: return "Array";
    case RUST_AST_EXPR_ConstBlock: return "ConstBlock";
    case RUST_AST_EXPR_Call: return "Call";
    case RUST_AST_EXPR_MethodCall: return "MethodCall";
    case RUST_AST_EXPR_Tup: return "Tup";
    case RUST_AST_EXPR_Binary: return "Binary";
    case RUST_AST_EXPR_Unary: return "Unary";
    case RUST_AST_EXPR_Move: return "Move";
    case RUST_AST_EXPR_Lit: return "Lit";
    case RUST_AST_EXPR_Cast: return "Cast";
    case RUST_AST_EXPR_Type: return "Type";
    case RUST_AST_EXPR_Let: return "Let";
    case RUST_AST_EXPR_If: return "If";
    case RUST_AST_EXPR_While: return "While";
    case RUST_AST_EXPR_ForLoop: return "ForLoop";
    case RUST_AST_EXPR_Loop: return "Loop";
    case RUST_AST_EXPR_Match: return "Match";
    case RUST_AST_EXPR_Closure: return "Closure";
    case RUST_AST_EXPR_Block: return "Block";
    case RUST_AST_EXPR_Gen: return "Gen";
    case RUST_AST_EXPR_Await: return "Await";
    case RUST_AST_EXPR_Use: return "Use";
    case RUST_AST_EXPR_TryBlock: return "TryBlock";
    case RUST_AST_EXPR_Assign: return "Assign";
    case RUST_AST_EXPR_AssignOp: return "AssignOp";
    case RUST_AST_EXPR_Field: return "Field";
    case RUST_AST_EXPR_Index: return "Index";
    case RUST_AST_EXPR_Range: return "Range";
    case RUST_AST_EXPR_Underscore: return "Underscore";
    case RUST_AST_EXPR_Path: return "Path";
    case RUST_AST_EXPR_AddrOf: return "AddrOf";
    case RUST_AST_EXPR_Break: return "Break";
    case RUST_AST_EXPR_Continue: return "Continue";
    case RUST_AST_EXPR_Ret: return "Ret";
    case RUST_AST_EXPR_InlineAsm: return "InlineAsm";
    case RUST_AST_EXPR_OffsetOf: return "OffsetOf";
    case RUST_AST_EXPR_MacCall: return "MacCall";
    case RUST_AST_EXPR_Struct: return "Struct";
    case RUST_AST_EXPR_Repeat: return "Repeat";
    case RUST_AST_EXPR_Paren: return "Paren";
    case RUST_AST_EXPR_Try: return "Try";
    case RUST_AST_EXPR_Yield: return "Yield";
    case RUST_AST_EXPR_Yeet: return "Yeet";
    case RUST_AST_EXPR_Become: return "Become";
    case RUST_AST_EXPR_IncludedBytes: return "IncludedBytes";
    case RUST_AST_EXPR_FormatArgs: return "FormatArgs";
    case RUST_AST_EXPR_UnsafeBinderCast: return "UnsafeBinderCast";
    case RUST_AST_EXPR_Err: return "Err";
    case RUST_AST_EXPR_Dummy: return "Dummy";
    }
    return "?";
}

const char* rust_ast_pat_kind_name(RustAstPatKind k) {
    switch (k) {
    case RUST_AST_PAT_Missing: return "Missing";
    case RUST_AST_PAT_Wild: return "Wild";
    case RUST_AST_PAT_Ident: return "Ident";
    case RUST_AST_PAT_Struct: return "Struct";
    case RUST_AST_PAT_TupleStruct: return "TupleStruct";
    case RUST_AST_PAT_Or: return "Or";
    case RUST_AST_PAT_Path: return "Path";
    case RUST_AST_PAT_Tuple: return "Tuple";
    case RUST_AST_PAT_Box: return "Box";
    case RUST_AST_PAT_Deref: return "Deref";
    case RUST_AST_PAT_Ref: return "Ref";
    case RUST_AST_PAT_Expr: return "Expr";
    case RUST_AST_PAT_Range: return "Range";
    case RUST_AST_PAT_Slice: return "Slice";
    case RUST_AST_PAT_Rest: return "Rest";
    case RUST_AST_PAT_Never: return "Never";
    case RUST_AST_PAT_Guard: return "Guard";
    case RUST_AST_PAT_Paren: return "Paren";
    case RUST_AST_PAT_MacCall: return "MacCall";
    case RUST_AST_PAT_Err: return "Err";
    }
    return "?";
}

const char* rust_ast_ty_kind_name(RustAstTyKind k) {
    switch (k) {
    case RUST_AST_TY_Slice: return "Slice";
    case RUST_AST_TY_Array: return "Array";
    case RUST_AST_TY_Ptr: return "Ptr";
    case RUST_AST_TY_Ref: return "Ref";
    case RUST_AST_TY_PinnedRef: return "PinnedRef";
    case RUST_AST_TY_FnPtr: return "FnPtr";
    case RUST_AST_TY_UnsafeBinder: return "UnsafeBinder";
    case RUST_AST_TY_Never: return "Never";
    case RUST_AST_TY_Tup: return "Tup";
    case RUST_AST_TY_Path: return "Path";
    case RUST_AST_TY_TraitObject: return "TraitObject";
    case RUST_AST_TY_ImplTrait: return "ImplTrait";
    case RUST_AST_TY_Paren: return "Paren";
    case RUST_AST_TY_Typeof: return "Typeof";
    case RUST_AST_TY_Infer: return "Infer";
    case RUST_AST_TY_ImplicitSelf: return "ImplicitSelf";
    case RUST_AST_TY_MacCall: return "MacCall";
    case RUST_AST_TY_CVarArgs: return "CVarArgs";
    case RUST_AST_TY_Pat: return "Pat";
    case RUST_AST_TY_FieldOf: return "FieldOf";
    case RUST_AST_TY_Err: return "Err";
    case RUST_AST_TY_Dummy: return "Dummy";
    }
    return "?";
}

const char* rust_ast_item_kind_name(RustAstItemKind k) {
    switch (k) {
    case RUST_AST_ITEM_ExternCrate: return "ExternCrate";
    case RUST_AST_ITEM_Use: return "Use";
    case RUST_AST_ITEM_Static: return "Static";
    case RUST_AST_ITEM_Const: return "Const";
    case RUST_AST_ITEM_ConstBlock: return "ConstBlock";
    case RUST_AST_ITEM_Fn: return "Fn";
    case RUST_AST_ITEM_Mod: return "Mod";
    case RUST_AST_ITEM_ForeignMod: return "ForeignMod";
    case RUST_AST_ITEM_GlobalAsm: return "GlobalAsm";
    case RUST_AST_ITEM_TyAlias: return "TyAlias";
    case RUST_AST_ITEM_Enum: return "Enum";
    case RUST_AST_ITEM_Struct: return "Struct";
    case RUST_AST_ITEM_Union: return "Union";
    case RUST_AST_ITEM_Trait: return "Trait";
    case RUST_AST_ITEM_TraitAlias: return "TraitAlias";
    case RUST_AST_ITEM_Impl: return "Impl";
    case RUST_AST_ITEM_MacCall: return "MacCall";
    case RUST_AST_ITEM_MacroDef: return "MacroDef";
    case RUST_AST_ITEM_Delegation: return "Delegation";
    case RUST_AST_ITEM_DelegationMac: return "DelegationMac";
    }
    return "?";
}

bool rust_ast_expr_is_complete(RustAstExprKind kind) {
    switch (kind) {
    case RUST_AST_EXPR_If: case RUST_AST_EXPR_Match: case RUST_AST_EXPR_Block:
    case RUST_AST_EXPR_While: case RUST_AST_EXPR_Loop: case RUST_AST_EXPR_ForLoop:
    case RUST_AST_EXPR_TryBlock: case RUST_AST_EXPR_ConstBlock:
        return true;
    default: return false;
    }
}

bool rust_ast_expr_requires_semi(RustAstExprKind kind, bool braced_macro) {
    if (kind == RUST_AST_EXPR_MacCall) return !braced_macro;
    return !rust_ast_expr_is_complete(kind);
}
