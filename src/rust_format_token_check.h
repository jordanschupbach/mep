#ifndef RUST_FORMAT_TOKEN_CHECK_H
#define RUST_FORMAT_TOKEN_CHECK_H

#include "rust_lex_token.h"
#include "rust_lex_keyword.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    RustLexTokenKind kind;
    RustLexKeyword keyword;
    StrView symbol;
    bool raw;
} RustFormatCheckToken;

typedef enum { RUST_FORMAT_DROP_COMMA, RUST_FORMAT_INSERT_ABI, RUST_FORMAT_EXPAND_DERIVE } RustFormatTokenEdit;
typedef void (*RustFormatTokenEditSink)(void* context, RustFormatTokenEdit edit, uint32_t start, uint32_t end);

void rust_format_token_rules(const RustFormatCheckToken* tokens, const uint32_t* partner, size_t count,
                             RustFormatTokenEditSink sink, void* context);

typedef enum { RUST_FORMAT_SAME, RUST_FORMAT_CHANGED, RUST_FORMAT_LOST, RUST_FORMAT_ADDED } RustFormatTokenDiff;
RustFormatTokenDiff rust_format_compare_tokens(const StrView* before, size_t before_count,
                                               const StrView* after, size_t after_count,
                                               size_t* mismatch);
typedef struct { uint32_t lo, hi; } RustFormatCommentRange;
RustFormatTokenDiff rust_format_compare_comments(StrView before, const RustFormatCommentRange* before_ranges,
                                                 size_t before_count, StrView after,
                                                 const RustFormatCommentRange* after_ranges, size_t after_count,
                                                 uint32_t* offset);

typedef struct {
    uint32_t lo, hi;
    RustLexTokenKind kind;
    RustLexKeyword keyword;
    bool drop, synthetic, unsuffixed_float;
} RustFormatTokenSpan;

typedef struct {
    uint32_t index, end;
    const StrView* words;
    size_t count;
} RustFormatRewrite;

/* Rewrites and insertions are sorted by index. Replacement end is exclusive. */
typedef void (*RustFormatCanonicalSink)(void* context, StrView token, uint32_t offset);
void rust_format_canonical_tokens(StrView source, const RustFormatTokenSpan* tokens, size_t count,
                                  const RustFormatRewrite* replacements, size_t replacement_count,
                                  const RustFormatRewrite* insertions, size_t insertion_count,
                                  RustFormatCanonicalSink sink, void* context);

uint32_t rust_format_token_starting_at(const RustFormatTokenSpan* tokens, size_t count, uint32_t pos);
uint32_t rust_format_token_ending_at(const RustFormatTokenSpan* tokens, size_t count, uint32_t pos);
void rust_format_drop_pair(RustFormatTokenSpan* tokens, size_t count, uint32_t lo, uint32_t hi,
                           RustLexTokenKind open, RustLexTokenKind close);
void rust_format_drop_where_comma(RustFormatTokenSpan* tokens, size_t count, uint32_t lo, uint32_t hi);
void rust_format_drop_match_pipe(RustFormatTokenSpan* tokens, size_t count, uint32_t pattern_lo);
void rust_format_drop_visibility_in(RustFormatTokenSpan* tokens, size_t count, uint32_t lo, uint32_t hi,
                                    StrView name);

#ifdef __cplusplus
}
#endif

#endif
