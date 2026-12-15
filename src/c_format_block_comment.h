#ifndef MEP_C_FORMAT_BLOCK_COMMENT_H
#define MEP_C_FORMAT_BLOCK_COMMENT_H

#include "base/array.h"
#include "c_format_token_wrap.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtBlockCommentLine {
    StrView original, content;
    int column;
} CFmtBlockCommentLine;

typedef struct CFmtBlockComment {
    StrView text, decoration;
    ARRAY(CFmtBlockCommentLine) lines;
    unsigned tail_length, tab_width;
    int break_indent;
    bool directive, reflow, preserve, last_line_needs_decoration;
} CFmtBlockComment;

typedef struct CFmtBlockCommentEdit {
    StrView prefix;
    unsigned offset, length, prefix_spaces, newlines;
    int indent;
    bool directive, apply;
} CFmtBlockCommentEdit;

void cfmt_block_comment_init(CFmtBlockComment *comment, StrView text, unsigned start_column,
                             unsigned original_column, unsigned tail_length, unsigned tab_width,
                             bool first, bool directive, bool crlf, bool reflow, bool preserve);
void cfmt_block_comment_free(CFmtBlockComment *comment);
unsigned cfmt_block_comment_range(const CFmtBlockComment *comment, unsigned line, unsigned offset,
                                  size_t length, unsigned column);
unsigned cfmt_block_comment_remaining(const CFmtBlockComment *comment, unsigned line, unsigned offset,
                                      unsigned column);
unsigned cfmt_block_comment_start(const CFmtBlockComment *comment, unsigned line, bool after_break);
CFmtTextSplit cfmt_block_comment_split(const CFmtBlockComment *comment, unsigned line, unsigned offset,
                                       unsigned limit, unsigned column);
CFmtTextSplit cfmt_block_comment_reflow(const CFmtBlockComment *comment, unsigned line);
CFmtBlockCommentEdit cfmt_block_comment_edit(const CFmtBlockComment *comment, CFmtWrapEdit edit);

#ifdef __cplusplus
}
#endif

#endif
