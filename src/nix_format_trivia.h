#ifndef MEP_NIX_FORMAT_TRIVIA_H
#define MEP_NIX_FORMAT_TRIVIA_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum NixFmtTriviaKind {
    NIX_FMT_EMPTY_LINE,
    NIX_FMT_LINE_COMMENT,
    NIX_FMT_BLOCK_COMMENT,
    NIX_FMT_LANG_ANNOTATION,
} NixFmtTriviaKind;

typedef struct NixFmtTrivia {
    NixFmtTriviaKind kind;
    bool doc;
    Str text;
    StrList lines;
} NixFmtTrivia;

typedef struct NixFmtTriviaRun {
    ARRAY(NixFmtTrivia) leading;
    Str trailing;
} NixFmtTriviaRun;

size_t nixfmt_space_at(StrView source, size_t offset);
size_t nixfmt_space_before(StrView source, size_t end);
size_t nixfmt_horizontal_end(StrView source, size_t offset);
StrView nixfmt_strip_space(StrView source);

// Reads trivia at offset and advances it past the trivia. line_starts
// contains the byte offsets after each LF, starting with zero.
NixFmtTriviaRun nixfmt_read_trivia(StrView source, size_t *offset, const size_t *line_starts, size_t line_count,
                                  bool split_trailing);
void nixfmt_trivia_free(NixFmtTriviaRun *run);

#ifdef __cplusplus
}
#endif
#endif
