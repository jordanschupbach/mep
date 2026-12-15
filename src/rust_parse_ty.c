// Type grammar ported from rustc_parse/src/parser/ty.rs (MIT OR Apache-2.0).
#include "rust_parse_ty.h"

RustParseTypeForm rust_parse_type_form(RustParseTypeProbe probe, void* parser) {
    static const RustParseTypeForm order[] = {
        RUST_TYPE_TUPLE, RUST_TYPE_NEVER, RUST_TYPE_POINTER, RUST_TYPE_ARRAY,
        RUST_TYPE_REFERENCE, RUST_TYPE_TYPEOF, RUST_TYPE_BUILTIN, RUST_TYPE_INFER,
        RUST_TYPE_FN_POINTER, RUST_TYPE_BINDER, RUST_TYPE_IMPL_TRAIT, RUST_TYPE_DYN_TRAIT,
        RUST_TYPE_QUALIFIED_PATH, RUST_TYPE_C_POINTER, RUST_TYPE_PATH, RUST_TYPE_BARE_TRAIT,
        RUST_TYPE_VARIADIC, RUST_TYPE_UNSAFE_BINDER,
    };
    for (size_t i = 0; i < sizeof(order) / sizeof(*order); ++i)
        if (probe(parser, order[i])) return order[i];
    return RUST_TYPE_INVALID;
}

bool rust_parse_dyn_bound_2015(RustLexTokenKind kind, bool path_start, bool for_keyword) {
    if (path_start)
        return kind != RUST_TOK_PathSep && kind != RUST_TOK_Lt && kind != RUST_TOK_Shl;
    return kind == RUST_TOK_OpenParen || kind == RUST_TOK_Question || kind == RUST_TOK_Lifetime || for_keyword;
}
