#ifndef MEP_GAP_SCAN_H
#define MEP_GAP_SCAN_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum GapTokenKind {
#define GAP_TOKEN(name) GAP_TOKEN_##name,
#include "gap_token_kinds.def"
#undef GAP_TOKEN
} GapTokenKind;

typedef struct GapScanToken {
    GapTokenKind kind;
    uint32_t begin, end;
    int line, col;
    Str name;            /* Owned by the caller. */
    const char *error;   /* Static scanner error, or NULL. */
    bool newline_before;
} GapScanToken;

typedef struct GapScanComment {
    uint32_t begin, end;
    int line, col;
    bool pragma;
} GapScanComment;

typedef struct GapScanner {
    StrView text;
    size_t pos;
    ARRAY(uint32_t) line_starts;
} GapScanner;

typedef void (*GapScanCommentFn)(void *ctx, GapScanComment comment);

const char *gap_token_name(GapTokenKind kind);
bool gap_token_is_keyword(GapTokenKind kind);
GapTokenKind gap_scan_keyword(StrView name);
bool gap_scan_function_after(StrView text, size_t offset);
void gap_scan_init(GapScanner *scanner, StrView text);
void gap_scan_free(GapScanner *scanner);
int gap_scan_line(const GapScanner *scanner, size_t offset);
GapScanToken gap_scan_next(GapScanner *scanner, bool after_dot, GapScanCommentFn comment, void *ctx);
void gap_scan_rescan_float(GapScanner *scanner, GapScanToken *token);

#ifdef __cplusplus
}
#endif
#endif
