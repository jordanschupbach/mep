#ifndef RUST_PARSE_TY_H
#define RUST_PARSE_TY_H

#include "rust_lex_token.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RUST_TYPE_TUPLE,
    RUST_TYPE_NEVER,
    RUST_TYPE_POINTER,
    RUST_TYPE_ARRAY,
    RUST_TYPE_REFERENCE,
    RUST_TYPE_TYPEOF,
    RUST_TYPE_BUILTIN,
    RUST_TYPE_INFER,
    RUST_TYPE_FN_POINTER,
    RUST_TYPE_BINDER,
    RUST_TYPE_IMPL_TRAIT,
    RUST_TYPE_DYN_TRAIT,
    RUST_TYPE_QUALIFIED_PATH,
    RUST_TYPE_C_POINTER,
    RUST_TYPE_PATH,
    RUST_TYPE_BARE_TRAIT,
    RUST_TYPE_VARIADIC,
    RUST_TYPE_UNSAFE_BINDER,
    RUST_TYPE_INVALID,
} RustParseTypeForm;

typedef bool (*RustParseTypeProbe)(void* parser, RustParseTypeForm form);

/* The probe may consume introductory tokens or record expected tokens.
 * Call it in grammar order and stop as soon as a form matches. */
RustParseTypeForm rust_parse_type_form(RustParseTypeProbe probe, void* parser);
bool rust_parse_dyn_bound_2015(RustLexTokenKind kind, bool path_start, bool for_keyword);

#ifdef __cplusplus
}
#endif

#endif
