#ifndef MEP_C_FORMAT_LINE_COMMENT_H
#define MEP_C_FORMAT_LINE_COMMENT_H

#include "base/array.h"
#include "c_format_token_wrap.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CFmtCommentToken {
    StrView text;
    const void *next;
    bool line_comment, continues, formatting, finalized;
} CFmtCommentToken;

typedef struct CFmtLineCommentLine {
    const void *token;
    StrView text, original, content, original_prefix, prefix;
    unsigned prefix_spaces, requested_spaces, column;
    bool formatting;
} CFmtLineCommentLine;

typedef struct CFmtLineComment {
    ARRAY(CFmtLineCommentLine) lines;
    const void *next;
    unsigned start_column, tab_width;
    bool directive, reflow, finalized, consumed_section;
} CFmtLineComment;

typedef struct CFmtTokenWhitespaceEdit {
    const void *token;
    StrView prefix, postfix;
    unsigned offset, length, prefix_spaces, newlines;
    int indent;
    bool outside_token, directive;
} CFmtTokenWhitespaceEdit;

typedef struct CFmtLineCommentEdits {
    CFmtTokenWhitespaceEdit items[2];
    unsigned count;
} CFmtLineCommentEdits;

void cfmt_line_comment_init(CFmtLineComment *section, const void *first,
                            CFmtCommentToken (*describe)(const void *token), unsigned column, unsigned tab_width,
                            bool directive, bool reflow);
void cfmt_line_comment_free(CFmtLineComment *section);
unsigned cfmt_line_comment_range(const CFmtLineComment *section, unsigned line, unsigned offset,
                                 size_t length, unsigned column);
CFmtTextSplit cfmt_line_comment_split(const CFmtLineComment *section, unsigned line, unsigned offset,
                                      unsigned limit, unsigned column);
CFmtTextSplit cfmt_line_comment_reflow(const CFmtLineComment *section, unsigned line);
CFmtLineCommentEdits cfmt_line_comment_edits(const CFmtLineComment *section, CFmtWrapEdit edit);

#ifdef __cplusplus
}
#endif

#endif
