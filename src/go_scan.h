#ifndef MEP_GO_SCAN_H
#define MEP_GO_SCAN_H

#include "go_token.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Reports a diagnostic with a physical byte offset. The message is valid during the call. */
typedef void (*GoScanError)(void *ctx, int offset, StrView message);

typedef struct GoScanner {
    StrView source;
    GoScanError on_error;
    void *context;
    int32_t ch;
    int offset;
    int read_offset;
    int line_offset;
    bool insert_semi;
    int newline_pos;
} GoScanner;

/** @brief Initializes a scanner over borrowed source text. */
void go_scan_init(GoScanner *scanner, StrView source, GoScanError on_error, void *context);
/** @brief Scans a token, replacing literal text and setting positions (1-based bytes). */
GoToken go_scan_next(GoScanner *scanner, int *pos, Str *literal, int *string_end);

/** @brief Appends a Go quoted rune for a diagnostic. */
void go_quote_rune(Str *out, uint32_t rune);
/** @brief Decodes a Go literal, leaving any partial output on failure. */
bool go_unquote(StrView literal, Str *out);

#ifdef __cplusplus
}
#endif

#endif
