#ifndef RUST_LEX_STREAM_H
#define RUST_LEX_STREAM_H

#include "rust_lex_cook.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint32_t lo, hi; } RustLexRange;
typedef struct { RustLexRange span; uint8_t doc; bool block; } RustLexComment;
typedef struct { RustLexRange span; char* message; size_t message_size; } RustLexDiagnostic;

enum { RUST_LEX_ALONE, RUST_LEX_JOINT, RUST_LEX_JOINT_HIDDEN };
typedef struct {
    RustLexCookedToken token;
    uint32_t partner;
    uint8_t spacing;
    bool synthetic;
} RustLexStreamToken;

typedef struct {
    RustLexStreamToken* tokens;
    size_t token_count;
    RustLexComment* comments;
    size_t comment_count;
    RustLexDiagnostic* errors;
    size_t error_count;
    RustLexDiagnostic* late_errors;
    size_t late_error_count;
    size_t fatal_index; /* SIZE_MAX if there is no fatal diagnostic. */
    RustLexRange shebang, frontmatter;
} RustLexStream;

/* Returns false on allocation failure and clears the result. Token text is
 * represented by byte offsets into src. The result owns its arrays and messages. */
bool rust_lex_stream(const char* src, size_t size, RustLexEdition edition, bool strip,
                     RustLexStream* result);
void rust_lex_stream_free(RustLexStream* result);

#ifdef __cplusplus
}
#endif

#endif
