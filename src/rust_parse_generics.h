#ifndef RUST_PARSE_GENERICS_H
#define RUST_PARSE_GENERICS_H

#include "rust_lex_keyword.h"
#include "rust_lex_token.h"

#ifdef __cplusplus
extern "C" {
#endif

bool rust_parse_mistyped_const(const char* name, size_t size);
bool rust_parse_generics_over_qpath(RustLexTokenKind first, RustLexTokenKind second, RustLexTokenKind third,
                                    RustLexKeyword keyword, bool raw);

typedef enum {
    RUST_GENERIC_LIFETIME,
    RUST_GENERIC_CONST,
    RUST_GENERIC_TYPE,
    RUST_GENERIC_ASSOCIATED_BOUND,
    RUST_GENERIC_END,
} RustParseGenericKind;

typedef struct {
    bool (*check_lifetime)(void* parser);
    bool (*check_const)(void* parser);
    bool (*check_identifier)(void* parser);
    bool (*can_begin_type)(void* parser);
} RustParseGenericChecks;

RustParseGenericKind rust_parse_generic_kind(const RustParseGenericChecks* checks, void* parser);

typedef enum {
    RUST_GENERIC_LIST_STOP,
    RUST_GENERIC_LIST_LAST,
    RUST_GENERIC_LIST_CONTINUE,
} RustParseGenericStep;

void rust_parse_generic_list(RustParseGenericStep (*parse_one)(void* context), void* context);

#ifdef __cplusplus
}
#endif

#endif
