#ifndef RUST_LEX_COOK_H
#define RUST_LEX_COOK_H

#include "rust_lex_validate.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t lo, hi;
    uint32_t symbol_start, symbol_end;
    uint32_t suffix_start;
    RustLexTokenKind kind;
    RustLexLiteralKind literal;
    RustLexKeyword keyword;
    uint8_t hashes, doc;
    bool block, raw, whitespace;
    bool underscore_symbol, intern_lifetime;
} RustLexCookedToken;

typedef struct {
    RustLexValidationSink error;
    RustLexValidationSink fatal;
    RustLexValidationSink late;
    void (*name_error)(void* context, const char* prefix, uint32_t name_start, uint32_t name_end,
                       const char* suffix, uint32_t lo, uint32_t hi, bool late);
    void (*comment)(void* context, uint32_t lo, uint32_t hi, uint8_t doc, bool block);
    void (*frontmatter)(void* context, uint32_t lo, uint32_t hi);
} RustLexCookSinks;

typedef struct {
    RustLexScan scan;
    RustLexInvalidState invalid;
    RustLexEdition edition;
    bool frontmatter_allowed;
} RustLexCooker;

bool rust_lex_cook_next(RustLexCooker* cooker, const RustLexCookSinks* sinks, void* context,
                        RustLexCookedToken* result);

#ifdef __cplusplus
}
#endif

#endif
