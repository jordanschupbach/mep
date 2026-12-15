#ifndef MEP_LISP_FORMAT_SCAN_H
#define MEP_LISP_FORMAT_SCAN_H

#include <limits.h>

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// The edited prefix followed by the original, unedited suffix.
typedef struct LispScanText {
    StrView prefix, suffix;
} LispScanText;

typedef enum LispScanSyntax {
    LISP_SCAN_WS, LISP_SCAN_WORD, LISP_SCAN_SYMBOL, LISP_SCAN_OPEN, LISP_SCAN_CLOSE,
    LISP_SCAN_QUOTE, LISP_SCAN_STRING, LISP_SCAN_ESCAPE, LISP_SCAN_COMMENT, LISP_SCAN_END_COMMENT,
} LispScanSyntax;

typedef struct LispScanState {
    int depth;
    long inner;   // Innermost open paren.
    long last;    // Start of the last complete sexp at that level.
    char instr;   // String terminator, or zero.
    int comment;  // -1 in a line comment, positive nesting depth in a block comment.
    long comstr;  // Start of the comment or string.
    ARRAY(long) opens;
} LispScanState;

#define LISP_SCAN_STATE_INIT {0, -1, -1, 0, 0, -1, {NULL, 0, 0}}
#define LISP_SCAN_NO_TARGET INT_MIN

typedef struct LispScanStop {
    LispScanState state;
    long pos;
} LispScanStop;

unsigned char lisp_scan_at(LispScanText text, long pos);
long lisp_scan_size(LispScanText text);
long lisp_scan_bol(LispScanText text, long pos);
long lisp_scan_eol(LispScanText text, long pos);
int lisp_scan_column(LispScanText text, long pos);
LispScanSyntax lisp_scan_syntax(unsigned char ch);
bool lisp_scan_is_word_or_symbol(unsigned char ch);
char lisp_scan_lower(unsigned char ch);

LispScanState lisp_scan_state_copy(const LispScanState *source);
void lisp_scan_state_free(LispScanState *state);
void lisp_scan_prepend_opens(LispScanState *state, const LispScanState *outer);
/** @brief Scans up to limit, optionally resuming old state. Free the returned state after use. */
LispScanStop lisp_scan_parse(LispScanText text, long from, long limit, int target, bool stop_before,
                             const LispScanState *old, bool stop_string_end);
/** @brief Returns the end of the next sexp, or -1 on a scan error. */
long lisp_scan_forward_sexp(LispScanText text, long from);

#ifdef __cplusplus
}
#endif

#endif
