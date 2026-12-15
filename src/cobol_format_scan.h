#ifndef MEP_COBOL_FORMAT_SCAN_H
#define MEP_COBOL_FORMAT_SCAN_H

#include "base/array.h"
#include "cobol_syntax.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CobolFmtTokenKind {
    COBOL_FMT_WORD, COBOL_FMT_LITERAL, COBOL_FMT_OPEN_LITERAL, COBOL_FMT_PSEUDO, COBOL_FMT_PERIOD, COBOL_FMT_OTHER,
} CobolFmtTokenKind;

typedef struct CobolFmtToken {
    CobolFmtTokenKind kind;
    int start, end;
    Str upper;
} CobolFmtToken;

typedef ARRAY(CobolFmtToken) CobolFmtTokens;

typedef struct CobolFmtScanState {
    char quote;
    bool pseudo;
} CobolFmtScanState;

/** @brief Scans the specified byte range, carrying literal and pseudo-text state across lines. */
CobolFmtTokens cobol_fmt_scan(StrView line, int begin, int end, CobolFmtScanState *state);
void cobol_fmt_tokens_free(CobolFmtTokens *tokens);

/** @brief Checks that rewriting changed only whitespace outside literals in the code area. */
bool cobol_fmt_same_meaning(StrView before, StrView after, CobolSourceFormat format);

#ifdef __cplusplus
}
#endif
#endif
