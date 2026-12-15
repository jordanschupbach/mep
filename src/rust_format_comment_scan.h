#ifndef RUST_FORMAT_COMMENT_SCAN_H
#define RUST_FORMAT_COMMENT_SCAN_H

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    RUST_COMMENT_NORMAL, RUST_COMMENT_START, RUST_COMMENT_BODY, RUST_COMMENT_END,
    RUST_COMMENT_STRING_START, RUST_COMMENT_STRING_END, RUST_COMMENT_STRING,
    RUST_CODE_STRING, RUST_CODE_STRING_START, RUST_CODE_STRING_END
};

typedef struct {
    StrView input;
    size_t pos, peek;
    uint32_t depth;
    uint8_t status;
} RustFormatCommentScan;

typedef struct {
    uint8_t kind;
    size_t pos;
    uint32_t codepoint;
    size_t len;
} RustFormatScannedChar;

enum { RUST_SCAN_DONE, RUST_SCAN_CHAR, RUST_SCAN_BAD_DEPTH, RUST_SCAN_BAD_OPEN, RUST_SCAN_BAD_CLOSE, RUST_SCAN_BAD_BOUNDARY, RUST_SCAN_BAD_SLICE,
       RUST_SCAN_BAD_HEADER, RUST_SCAN_NOT_COMMENT };
uint8_t rust_format_comment_next(RustFormatCommentScan* scan, RustFormatScannedChar* out);
bool rust_format_comment_scan_normal(const RustFormatCommentScan* scan);

uint8_t rust_format_find_uncommented(StrView source, StrView pattern, bool last, size_t* offset);
uint8_t rust_format_find_comment_end(StrView source, size_t* offset);
uint8_t rust_format_contains_comment(StrView source);
uint8_t rust_format_comment_line(RustFormatCommentScan* scan, StrView* line, uint8_t* kind);
bool rust_format_class_is_comment(uint8_t kind);

typedef void (*RustFormatCommentSlice)(void* context, bool comment, size_t offset, StrView text);
uint8_t rust_format_comment_slices(StrView source, bool grouped, RustFormatCommentSlice emit, void* context);
uint8_t rust_format_filter_code(Str* out, StrView source);
uint8_t rust_format_filtered_fits(StrView source, size_t width, size_t max_width, size_t last_width, bool* fits);
uint8_t rust_format_comment_content_changed(StrView original, StrView rewritten, bool* changed);

#ifdef __cplusplus
}
#endif

#endif
