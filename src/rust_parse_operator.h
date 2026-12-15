#ifndef RUST_PARSE_OPERATOR_H
#define RUST_PARSE_OPERATOR_H

#include "rust_lex_keyword.h"
#include "rust_lex_token.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RUST_BIN_Add,
    RUST_BIN_Sub,
    RUST_BIN_Mul,
    RUST_BIN_Div,
    RUST_BIN_Rem,
    RUST_BIN_And,
    RUST_BIN_Or,
    RUST_BIN_BitXor,
    RUST_BIN_BitAnd,
    RUST_BIN_BitOr,
    RUST_BIN_Shl,
    RUST_BIN_Shr,
    RUST_BIN_Eq,
    RUST_BIN_Lt,
    RUST_BIN_Le,
    RUST_BIN_Ne,
    RUST_BIN_Ge,
    RUST_BIN_Gt,
};

enum {
    RUST_ASSIGN_AddAssign,
    RUST_ASSIGN_SubAssign,
    RUST_ASSIGN_MulAssign,
    RUST_ASSIGN_DivAssign,
    RUST_ASSIGN_RemAssign,
    RUST_ASSIGN_BitXorAssign,
    RUST_ASSIGN_BitAndAssign,
    RUST_ASSIGN_BitOrAssign,
    RUST_ASSIGN_ShlAssign,
    RUST_ASSIGN_ShrAssign,
};

enum {
    RUST_RANGE_HalfOpen,
    RUST_RANGE_Closed,
};

enum {
    RUST_PREC_Jump,
    RUST_PREC_Assign,
    RUST_PREC_Range,
    RUST_PREC_LOr,
    RUST_PREC_LAnd,
    RUST_PREC_Compare,
    RUST_PREC_BitOr,
    RUST_PREC_BitXor,
    RUST_PREC_BitAnd,
    RUST_PREC_Shift,
    RUST_PREC_Sum,
    RUST_PREC_Product,
    RUST_PREC_Cast,
    RUST_PREC_Prefix,
    RUST_PREC_Unambiguous,
};

enum { RUST_ASSOC_Binary, RUST_ASSOC_AssignOp, RUST_ASSOC_Assign, RUST_ASSOC_Cast, RUST_ASSOC_Range };
enum { RUST_FIXITY_Left, RUST_FIXITY_Right, RUST_FIXITY_None };

typedef struct { uint8_t kind, bin, assign, range; } RustParseOperator;

bool rust_parse_associated_operator(RustLexTokenKind kind, RustLexKeyword keyword, bool raw, RustParseOperator* op);
uint8_t rust_parse_operator_precedence(RustParseOperator op);
bool rust_parse_binop_is_comparison(uint8_t kind);
uint8_t rust_parse_operator_fixity(RustParseOperator op);
bool rust_parse_operator_can_continue(RustParseOperator op);

#ifdef __cplusplus
}
#endif

#endif
