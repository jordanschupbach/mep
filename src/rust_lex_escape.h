#ifndef RUST_LEX_ESCAPE_H
#define RUST_LEX_ESCAPE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { RUST_ESCAPE_Char, RUST_ESCAPE_Byte, RUST_ESCAPE_Str, RUST_ESCAPE_RawStr, RUST_ESCAPE_ByteStr, RUST_ESCAPE_RawByteStr, RUST_ESCAPE_CStr, RUST_ESCAPE_RawCStr } RustLexMode;

typedef enum {
    RUST_ESCAPE_OK,
    RUST_ESCAPE_ERR_ZeroChars, RUST_ESCAPE_ERR_MoreThanOneChar, RUST_ESCAPE_ERR_LoneSlash, RUST_ESCAPE_ERR_InvalidEscape, RUST_ESCAPE_ERR_BareCarriageReturn, RUST_ESCAPE_ERR_BareCarriageReturnInRawString,
    RUST_ESCAPE_ERR_EscapeOnlyChar, RUST_ESCAPE_ERR_TooShortHexEscape, RUST_ESCAPE_ERR_InvalidCharInHexEscape, RUST_ESCAPE_ERR_OutOfRangeHexEscape, RUST_ESCAPE_ERR_NoBraceInUnicodeEscape,
    RUST_ESCAPE_ERR_InvalidCharInUnicodeEscape, RUST_ESCAPE_ERR_EmptyUnicodeEscape, RUST_ESCAPE_ERR_UnclosedUnicodeEscape, RUST_ESCAPE_ERR_LeadingUnderscoreUnicodeEscape,
    RUST_ESCAPE_ERR_OverlongUnicodeEscape, RUST_ESCAPE_ERR_LoneSurrogateUnicodeEscape, RUST_ESCAPE_ERR_OutOfRangeUnicodeEscape, RUST_ESCAPE_ERR_UnicodeEscapeInByte,
    RUST_ESCAPE_ERR_NonAsciiCharInByte, RUST_ESCAPE_ERR_NulInCStr, RUST_ESCAPE_ERR_UnskippedWhitespaceWarning, RUST_ESCAPE_ERR_MultipleSkippedLinesWarning,
} RustLexEscErr;

typedef void (*RustLexEscapeSink)(void* context, size_t start, size_t end, RustLexEscErr error);

void rust_lex_check_escapes(const char* src, size_t size, RustLexMode mode,
                            RustLexEscapeSink sink, void* context);

typedef struct {
    size_t lo;
    size_t hi;
    const char* message;
    char text[96];
} RustLexEscapeDiagnostic;

/* A null message denotes a skipped warning. The message is valid while
 * the output record remains at its original address. */
void rust_lex_escape_diagnostic(const char* literal, size_t size, RustLexMode mode,
                                size_t lo, size_t hi, RustLexEscErr error,
                                RustLexEscapeDiagnostic* output);
void rust_lex_escaped_char(uint32_t c, char text[16]);

#ifdef __cplusplus
}
#endif

#endif
