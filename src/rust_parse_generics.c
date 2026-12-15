// Generic parameter rules ported from rustc_parse/src/parser/generics.rs (MIT OR Apache-2.0).
#include "rust_parse_generics.h"

bool rust_parse_mistyped_const(const char* name, size_t size) {
    if (size != 5) return false;
    const char* spelling = "const";
    for (size_t i = 0; i < size; ++i) {
        char ch = name[i];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        if (ch != spelling[i]) return false;
    }
    return true;
}

bool rust_parse_generics_over_qpath(RustLexTokenKind first, RustLexTokenKind second, RustLexTokenKind third,
                                    RustLexKeyword keyword, bool raw) {
    if (first != RUST_TOK_Lt) return false;
    if (second == RUST_TOK_Pound || second == RUST_TOK_Gt) return true;
    if (second == RUST_TOK_Lifetime || second == RUST_TOK_Ident) {
        if (third == RUST_TOK_Gt || third == RUST_TOK_Comma || third == RUST_TOK_Colon ||
            third == RUST_TOK_Eq || third == RUST_TOK_Question) return true;
    }
    return second == RUST_TOK_Ident && !raw && keyword == RUST_KW_Const;
}

RustParseGenericKind rust_parse_generic_kind(const RustParseGenericChecks* checks, void* parser) {
    if (checks->check_lifetime(parser)) return RUST_GENERIC_LIFETIME;
    if (checks->check_const(parser)) return RUST_GENERIC_CONST;
    if (checks->check_identifier(parser)) return RUST_GENERIC_TYPE;
    if (checks->can_begin_type(parser)) return RUST_GENERIC_ASSOCIATED_BOUND;
    return RUST_GENERIC_END;
}

void rust_parse_generic_list(RustParseGenericStep (*parse_one)(void* context), void* context) {
    while (parse_one(context) == RUST_GENERIC_LIST_CONTINUE) {
    }
}
