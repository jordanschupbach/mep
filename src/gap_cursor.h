#ifndef MEP_GAP_CURSOR_H
#define MEP_GAP_CURSOR_H

#include "gap_scan.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GapParseError {
    Str message;
    int line, col;
    uint32_t offset;
    bool at_eof;
} GapParseError;

typedef struct GapCursor {
    GapScanner scanner;
    ARRAY(GapScanToken) tokens;
    ARRAY(GapScanComment) comments;
    ARRAY(GapParseError) errors;
    int current;
} GapCursor;

void gap_cursor_init(GapCursor *cursor, StrView text);
void gap_cursor_free(GapCursor *cursor);
const GapScanToken *gap_cursor_token(const GapCursor *cursor);
/* Returns a static scanner error, or NULL. */
const char *gap_cursor_advance(GapCursor *cursor);
const char *gap_cursor_rescan_float(GapCursor *cursor);
void gap_cursor_error(GapCursor *cursor, StrView message, bool scanner_error);
bool gap_cursor_matches(const GapCursor *cursor, GapTokenKind expected);
void gap_cursor_finish(GapCursor *cursor);
void gap_cursor_recover(GapCursor *cursor, int start);

#ifdef __cplusplus
}
#endif
#endif
