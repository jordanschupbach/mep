// Path grammar ported from rustc_parse/src/parser/path.rs (MIT OR Apache-2.0).
#include "rust_parse_path.h"

bool rust_parse_path_generic_ambiguity(RustParsePathStyle style) {
    return style == RUST_PATH_Expr || style == RUST_PATH_Pat;
}

bool rust_parse_path_args_start(RustLexTokenKind kind) {
    return kind == RUST_TOK_Lt || kind == RUST_TOK_Shl || kind == RUST_TOK_OpenParen || kind == RUST_TOK_LArrow;
}

bool rust_parse_path_const_arg_end(RustLexTokenKind kind) {
    return kind == RUST_TOK_Gt || kind == RUST_TOK_Ge || kind == RUST_TOK_Shr || kind == RUST_TOK_ShrEq;
}

bool rust_parse_path_const_arg_operator(RustLexTokenKind kind, RustLexKeyword keyword, bool raw) {
    switch (kind) {
    case RUST_TOK_Plus: case RUST_TOK_Minus: case RUST_TOK_Star: case RUST_TOK_Slash: case RUST_TOK_Percent:
    case RUST_TOK_Caret: case RUST_TOK_And: case RUST_TOK_Or: case RUST_TOK_Shl: case RUST_TOK_Le:
    case RUST_TOK_EqEq: case RUST_TOK_Ne: case RUST_TOK_AndAnd: case RUST_TOK_OrOr: case RUST_TOK_DotDot:
    case RUST_TOK_DotDotEq:
        return true;
    case RUST_TOK_Ident: return !raw && keyword == RUST_KW_As;
    default: return false;
    }
}

void rust_parse_path_segments(const RustParsePathOps* ops, void* context, RustParsePathStyle style) {
    bool recover_extra_angles = rust_parse_path_generic_ambiguity(style);
    for (;;) {
        ops->append_segment(context, style, recover_extra_angles);
        if (!ops->is_import_coupler(context) && ops->eat_separator(context)) continue;
        if (style != RUST_PATH_Expr || !ops->single_colon_before_identifier(context)) return;
        ops->recover_adjacent_colon(context);
    }
}
