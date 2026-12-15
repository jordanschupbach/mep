#ifndef RUST_LEX_VALIDATE_H
#define RUST_LEX_VALIDATE_H

#include "rust_lex_scan.h"
#include "rust_lex_keyword.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*RustLexValidationSink)(void* context, const char* message, uint32_t lo, uint32_t hi);

bool rust_lex_validate_number(const char* src, uint32_t start, uint32_t end, uint32_t token_end,
                              const RustLexRawToken* token, RustLexValidationSink sink, void* context);
bool rust_lex_validate_frontmatter(const char* src, uint32_t start, uint32_t end,
                                   const RustLexRawToken* token, RustLexValidationSink sink,
                                   void* context, uint32_t* opening);

typedef struct {
    uint32_t symbol_start;
    uint32_t symbol_end;
    uint32_t suffix_start;
    RustLexLiteralKind kind;
    uint8_t n_hashes;
} RustLexCookedLiteral;

bool rust_lex_cook_literal(const char* src, size_t size, uint32_t start, uint32_t token_end,
                           const RustLexRawToken* token, RustLexValidationSink error,
                           RustLexValidationSink fatal, void* context, RustLexCookedLiteral* literal);

RustLexTokenKind rust_lex_cook_guarded(const char* src, size_t size, uint32_t start,
                                      uint32_t* end, RustLexEdition edition,
                                      RustLexValidationSink error, RustLexValidationSink fatal,
                                      void* context);
uint32_t rust_lex_literal_prefix_as_ident(RustLexRawLiteral literal, RustLexEdition edition);

typedef struct {
    size_t swallow;
    bool nbsp_is_whitespace;
} RustLexInvalidState;

typedef struct {
    RustLexTokenKind kind;
    bool whitespace;
    bool emoji_identifier;
} RustLexInvalidToken;

RustLexInvalidToken rust_lex_cook_invalid(const char* src, size_t size, uint32_t start, uint32_t end,
                                          RustLexRawKind kind, RustLexInvalidState* state,
                                          RustLexValidationSink error, void* context);

#ifdef __cplusplus
}
#endif

#endif
