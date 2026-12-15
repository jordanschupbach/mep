#ifndef MEP_JULIA_LITERALS_H
#define MEP_JULIA_LITERALS_H

#include "julia_parse_buffer.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum JuliaLiteralKind {
    JULIA_LITERAL_FLOAT, JULIA_LITERAL_FLOAT32, JULIA_LITERAL_CHAR, JULIA_LITERAL_STRING,
} JuliaLiteralKind;

typedef enum JuliaLiteralError {
    JULIA_LITERAL_OK, JULIA_LITERAL_OVERFLOW, JULIA_LITERAL_ESCAPE, JULIA_LITERAL_LONG_CHAR,
} JuliaLiteralError;

uint32_t julia_read_char_io(StrView text, size_t pos, size_t *length);
/** @brief Validate a literal in a 1-based byte range with an exclusive end. */
JuliaLiteralError julia_validate_literal(JuliaLiteralKind kind, StrView text, size_t first, size_t end,
                                          JuliaDiagnostics *diagnostics);

typedef struct JuliaValidationKinds {
    JuliaKind none, decimal, single, character, string, error_first, error_last, error;
    JuliaKind overflow, invalid_escape, long_character;
    JuliaKind invisible, unknown, invalid_utf8, bidi, invalid_operator, double_star;
    uint16_t raw_string_flag;
} JuliaValidationKinds;

void julia_validate_tokens(JuliaParseBuffer *buffer, StrView source, const JuliaValidationKinds *kinds,
                           const size_t *remapped, size_t remapped_count,
                           JuliaDiagnostics *diagnostics);

#ifdef __cplusplus
}
#endif
#endif
