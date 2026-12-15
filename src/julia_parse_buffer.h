#ifndef MEP_JULIA_PARSE_BUFFER_H
#define MEP_JULIA_PARSE_BUFFER_H

#include "julia_green_tree.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaRawToken {
    JuliaKind kind;
    int64_t startbyte, endbyte;
    bool dotop, suffix;
} JuliaRawToken;

typedef struct JuliaStreamPosition {
    uint32_t token_index, range_index;
#ifdef __cplusplus
    bool operator==(const JuliaStreamPosition &) const = default;
#endif
} JuliaStreamPosition;

typedef struct JuliaPeekBehind {
    JuliaKind kind;
    uint16_t flags;
    JuliaKind orig_kind;
    bool is_leaf;
} JuliaPeekBehind;

typedef struct JuliaFullToken {
    JuliaKind kind;
    uint16_t flags;
    uint32_t first_byte, last_byte;
#ifdef __cplusplus
    uint32_t span() const { return 1 + last_byte - first_byte; }
#endif
} JuliaFullToken;

typedef struct JuliaByteRange {
    int64_t first, last;
} JuliaByteRange;

typedef struct JuliaSplitSpec {
    int nbyte;
    JuliaKind kind;
    uint16_t flags;
} JuliaSplitSpec;

typedef struct JuliaStreamKinds {
    JuliaKind none, end_marker, whitespace, comment, newline, tombstone, parens;
} JuliaStreamKinds;

typedef struct JuliaParseBuffer {
    ARRAY(JuliaSyntaxToken) lookahead, tokens;
    ARRAY(JuliaTaggedRange) ranges;
    ARRAY(JuliaStreamPosition) string_indents;
    const JuliaStreamKinds *kinds;
    size_t lookahead_index;
    int peek_count;
} JuliaParseBuffer;

typedef void (*JuliaReadToken)(void *context, JuliaRawToken *token);

void julia_buffer_init(JuliaParseBuffer *buffer, const JuliaStreamKinds *kinds);
void julia_buffer_free(JuliaParseBuffer *buffer);
size_t julia_buffer_lookahead_index(JuliaParseBuffer *buffer, size_t n, bool skip_newlines,
                                    JuliaReadToken read, void *context);
/** @brief Returns zero when the parser has exceeded the peek limit. */
size_t julia_buffer_peek(JuliaParseBuffer *buffer, size_t n, bool skip_newlines, bool skip_whitespace,
                         JuliaReadToken read, void *context);
JuliaPeekBehind julia_buffer_behind(const JuliaParseBuffer *buffer, JuliaStreamPosition pos);
JuliaStreamPosition julia_buffer_first_child(const JuliaParseBuffer *buffer, JuliaStreamPosition pos);
JuliaStreamPosition julia_buffer_last_child(const JuliaParseBuffer *buffer, JuliaStreamPosition pos);
JuliaStreamPosition julia_buffer_behind_pos(const JuliaParseBuffer *buffer, bool skip_trivia, bool skip_parens);
void julia_buffer_bump(JuliaParseBuffer *buffer, size_t n, uint16_t flags, JuliaKind remap);
void julia_buffer_invisible(JuliaParseBuffer *buffer, JuliaKind kind, uint16_t flags);
void julia_buffer_glue(JuliaParseBuffer *buffer, JuliaKind kind, uint16_t flags);
void julia_buffer_split(JuliaParseBuffer *buffer, const JuliaSplitSpec *spec, size_t count);
void julia_buffer_reset(JuliaParseBuffer *buffer, JuliaStreamPosition pos, const JuliaKind *kind,
                        const uint16_t *flags);
bool julia_buffer_steal(JuliaParseBuffer *buffer, JuliaStreamPosition pos, uint32_t bytes);
void julia_buffer_emit(JuliaParseBuffer *buffer, JuliaStreamPosition mark, JuliaKind kind, uint16_t flags);

JuliaByteRange julia_buffer_diagnostic_here(const JuliaParseBuffer *buffer, size_t index, bool whitespace);
JuliaByteRange julia_buffer_diagnostic_marks(const JuliaParseBuffer *buffer, size_t first, size_t last,
                                             bool trim_whitespace);

#ifdef __cplusplus
}
#endif
#endif
