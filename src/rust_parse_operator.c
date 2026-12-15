// Operator rules ported from rustc_ast (MIT OR Apache-2.0).
#include "rust_parse_operator.h"

bool rust_parse_associated_operator(RustLexTokenKind kind, RustLexKeyword keyword, bool raw, RustParseOperator* op) {
    *op = (RustParseOperator){RUST_ASSOC_Binary, RUST_BIN_Add, RUST_ASSIGN_AddAssign, RUST_RANGE_HalfOpen};
    switch (kind) {
    case RUST_TOK_Plus: op->bin = RUST_BIN_Add; return true;
    case RUST_TOK_Minus: op->bin = RUST_BIN_Sub; return true;
    case RUST_TOK_Star: op->bin = RUST_BIN_Mul; return true;
    case RUST_TOK_Slash: op->bin = RUST_BIN_Div; return true;
    case RUST_TOK_Percent: op->bin = RUST_BIN_Rem; return true;
    case RUST_TOK_Caret: op->bin = RUST_BIN_BitXor; return true;
    case RUST_TOK_And: op->bin = RUST_BIN_BitAnd; return true;
    case RUST_TOK_Or: op->bin = RUST_BIN_BitOr; return true;
    case RUST_TOK_Shl: op->bin = RUST_BIN_Shl; return true;
    case RUST_TOK_Shr: op->bin = RUST_BIN_Shr; return true;
    case RUST_TOK_Lt: op->bin = RUST_BIN_Lt; return true;
    case RUST_TOK_Le: op->bin = RUST_BIN_Le; return true;
    case RUST_TOK_Ge: op->bin = RUST_BIN_Ge; return true;
    case RUST_TOK_Gt: op->bin = RUST_BIN_Gt; return true;
    case RUST_TOK_EqEq: op->bin = RUST_BIN_Eq; return true;
    case RUST_TOK_Ne: op->bin = RUST_BIN_Ne; return true;
    case RUST_TOK_AndAnd: op->bin = RUST_BIN_And; return true;
    case RUST_TOK_OrOr: op->bin = RUST_BIN_Or; return true;
    case RUST_TOK_LArrow: op->bin = RUST_BIN_Lt; return true;
    case RUST_TOK_PlusEq: op->kind = RUST_ASSOC_AssignOp; op->assign = RUST_ASSIGN_AddAssign; return true;
    case RUST_TOK_MinusEq: op->kind = RUST_ASSOC_AssignOp; op->assign = RUST_ASSIGN_SubAssign; return true;
    case RUST_TOK_StarEq: op->kind = RUST_ASSOC_AssignOp; op->assign = RUST_ASSIGN_MulAssign; return true;
    case RUST_TOK_SlashEq: op->kind = RUST_ASSOC_AssignOp; op->assign = RUST_ASSIGN_DivAssign; return true;
    case RUST_TOK_PercentEq: op->kind = RUST_ASSOC_AssignOp; op->assign = RUST_ASSIGN_RemAssign; return true;
    case RUST_TOK_CaretEq: op->kind = RUST_ASSOC_AssignOp; op->assign = RUST_ASSIGN_BitXorAssign; return true;
    case RUST_TOK_AndEq: op->kind = RUST_ASSOC_AssignOp; op->assign = RUST_ASSIGN_BitAndAssign; return true;
    case RUST_TOK_OrEq: op->kind = RUST_ASSOC_AssignOp; op->assign = RUST_ASSIGN_BitOrAssign; return true;
    case RUST_TOK_ShlEq: op->kind = RUST_ASSOC_AssignOp; op->assign = RUST_ASSIGN_ShlAssign; return true;
    case RUST_TOK_ShrEq: op->kind = RUST_ASSOC_AssignOp; op->assign = RUST_ASSIGN_ShrAssign; return true;
    case RUST_TOK_Eq: op->kind = RUST_ASSOC_Assign; return true;
    case RUST_TOK_DotDot: op->kind = RUST_ASSOC_Range; return true;
    case RUST_TOK_DotDotEq:
    case RUST_TOK_DotDotDot:
        op->kind = RUST_ASSOC_Range;
        op->range = RUST_RANGE_Closed;
        return true;
    case RUST_TOK_Ident:
        if (raw || keyword != RUST_KW_As) return false;
        op->kind = RUST_ASSOC_Cast;
        return true;
    default: return false;
    }
}

static uint8_t binop_precedence(uint8_t k) {
    switch (k) {
    case RUST_BIN_Mul:
    case RUST_BIN_Div:
    case RUST_BIN_Rem: return RUST_PREC_Product;
    case RUST_BIN_Add:
    case RUST_BIN_Sub: return RUST_PREC_Sum;
    case RUST_BIN_Shl:
    case RUST_BIN_Shr: return RUST_PREC_Shift;
    case RUST_BIN_BitAnd: return RUST_PREC_BitAnd;
    case RUST_BIN_BitXor: return RUST_PREC_BitXor;
    case RUST_BIN_BitOr: return RUST_PREC_BitOr;
    case RUST_BIN_Lt:
    case RUST_BIN_Gt:
    case RUST_BIN_Le:
    case RUST_BIN_Ge:
    case RUST_BIN_Eq:
    case RUST_BIN_Ne: return RUST_PREC_Compare;
    case RUST_BIN_And: return RUST_PREC_LAnd;
    case RUST_BIN_Or: return RUST_PREC_LOr;
    }
    return RUST_PREC_Compare;
}

uint8_t rust_parse_operator_precedence(RustParseOperator op) {
    switch (op.kind) {
    case RUST_ASSOC_Binary: return binop_precedence(op.bin);
    case RUST_ASSOC_Cast: return RUST_PREC_Cast;
    case RUST_ASSOC_Assign:
    case RUST_ASSOC_AssignOp: return RUST_PREC_Assign;
    case RUST_ASSOC_Range: return RUST_PREC_Range;
    }
    return RUST_PREC_Assign;
}

bool rust_parse_binop_is_comparison(uint8_t k) {
    return k == RUST_BIN_Eq || k == RUST_BIN_Lt || k == RUST_BIN_Le || k == RUST_BIN_Ne ||
           k == RUST_BIN_Gt || k == RUST_BIN_Ge;
}


uint8_t rust_parse_operator_fixity(RustParseOperator op) {
    switch (op.kind) {
    case RUST_ASSOC_Assign:
    case RUST_ASSOC_AssignOp: return RUST_FIXITY_Right;
    case RUST_ASSOC_Binary: return rust_parse_binop_is_comparison(op.bin) ? RUST_FIXITY_None : RUST_FIXITY_Left;
    case RUST_ASSOC_Cast: return RUST_FIXITY_Left;
    case RUST_ASSOC_Range: return RUST_FIXITY_None;
    }
    return RUST_FIXITY_Left;
}

bool rust_parse_operator_can_continue(RustParseOperator op) {
    switch (op.kind) {
    case RUST_ASSOC_Assign:
    case RUST_ASSOC_AssignOp:
    case RUST_ASSOC_Cast: return true;
    case RUST_ASSOC_Binary:
        return op.bin == RUST_BIN_BitXor || op.bin == RUST_BIN_Div || op.bin == RUST_BIN_Rem ||
               op.bin == RUST_BIN_Shr || op.bin == RUST_BIN_Le || op.bin == RUST_BIN_Gt ||
               op.bin == RUST_BIN_Ge;
    case RUST_ASSOC_Range: return false;
    }
    return false;
}
