#ifndef MEP_GO_PRINT_BUFFER_H
#define MEP_GO_PRINT_BUFFER_H

#include "base/array.h"
#include "go_print_text.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    GO_PRINT_WS_IGNORE = 0,
    GO_PRINT_WS_BLANK = ' ',
    GO_PRINT_WS_VTAB = '\v',
    GO_PRINT_WS_NEWLINE = '\n',
    GO_PRINT_WS_FORMFEED = '\f',
    GO_PRINT_WS_INDENT = '>',
    GO_PRINT_WS_UNINDENT = '<',
    GO_PRINT_WS_CAPACITY = 16,
    GO_PRINT_MAX_NEWLINES = 2,
};

typedef ARRAY(int) GoPrintOffsets;

typedef struct GoPrintBuffer {
    Str text;
    GoPrintOffsets go_build, plus_build;
    GoPrintPosition pos, out, last;
    int base_indent, indent;
    bool end_alignment;
    size_t pending_count;
    unsigned char pending[GO_PRINT_WS_CAPACITY];
} GoPrintBuffer;

typedef struct GoPrintBreaks {
    bool wrote_newline, dropped_formfeed;
} GoPrintBreaks;

void go_print_buffer_init(GoPrintBuffer *buffer, int base_indent);
void go_print_buffer_free(GoPrintBuffer *buffer);
void go_print_write_byte(GoPrintBuffer *buffer, char ch, int count);
void go_print_write_string(GoPrintBuffer *buffer, GoPrintPosition pos, StrView text, bool literal);
/** @brief Queues a whitespace item, flushing the pending items when the buffer is full. */
void go_print_queue_space(GoPrintBuffer *buffer, unsigned char space);
/** @brief Replaces any pending whitespace with one blank. */
void go_print_separate_tokens(GoPrintBuffer *buffer);
void go_print_flush_space(GoPrintBuffer *buffer);
bool go_print_has_linebreak(const GoPrintBuffer *buffer);
void go_print_comment_prefix(GoPrintBuffer *buffer, GoPrintPosition pos, GoPrintPosition next,
                             bool has_previous, bool previous_is_line, GoToken next_token);
GoPrintBreaks go_print_comment_suffix(GoPrintBuffer *buffer, bool needs_linebreak);
void go_print_record_build_line(GoPrintBuffer *buffer, StrView text);
void go_print_buffer_finish(const GoPrintBuffer *buffer, unsigned mode, int tab_width, Str *out);

#ifdef __cplusplus
}
#endif
#endif
