#ifndef MEP_NIM_LITERAL_H
#define MEP_NIM_LITERAL_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NimLexCursor {
    StrView source;
    int pos;
    int line;
    int line_start;
} NimLexCursor;

typedef enum NimStringMode {
    NIM_STRING_NORMAL,
    NIM_STRING_RAW,
    NIM_STRING_GENERALIZED,
} NimStringMode;

typedef struct NimLiteral {
    Str text;
    int offset_a, offset_b;
    bool triple;
} NimLiteral;

typedef void (*NimLiteralDiagnostic)(void *context, int line, int col, StrView message, bool warning);

// Consume CR, LF, or CRLF at pos and update the cursor's line information.
int nim_lex_newline(NimLexCursor *cursor, int pos);

// The cursor starts on the opening quote. Release result.text with str_free.
NimLiteral nim_string_scan(NimLexCursor *cursor, NimStringMode mode, NimLiteralDiagnostic diagnostic, void *context);
NimLiteral nim_character_scan(NimLexCursor *cursor, NimLiteralDiagnostic diagnostic, void *context);

#ifdef __cplusplus
}
#endif
#endif
