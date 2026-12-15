#ifndef MEP_GO_PRINT_COMMENTS_H
#define MEP_GO_PRINT_COMMENTS_H

#include "go_ast_nodes.h"
#include "go_print_buffer.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    GO_PRINT_NO_EXTRA_BLANK = 1,
    GO_PRINT_NO_EXTRA_LINEBREAK = 2,
    GO_PRINT_INFINITY = 1 << 30,
};

typedef struct GoPrintCommentStyle {
    int mode, level;
    GoToken last_token, previous_open;
    bool implied_semi;
} GoPrintCommentStyle;

typedef struct GoPrintComments {
    const int *lines;
    size_t line_count;
    int source_size;
    GoAstCommentGroup *const *groups;
    size_t count, index;
    GoAstCommentGroup *pending, *current;
    int offset;
    bool newline, use_node_comments;
    GoAstStorage *scratch;
} GoPrintComments;

/** @brief Starts traversal over borrowed groups and source positions. Zero-initialize before first use. */
void go_print_comments_init(GoPrintComments *comments, const GoAstCommentGroupArray *groups,
                            const int *lines, size_t line_count, int source_size);
void go_print_comments_free(GoPrintComments *comments);
bool go_print_comment_before(const GoPrintComments *comments, GoPrintPosition pos, bool implied_semi);
int go_print_comment_size(const GoPrintComments *comments, GoPrintPosition pos, bool implied_semi);
/** @brief Emits comments and pending whitespace before a token. */
GoPrintBreaks go_print_comments_flush(GoPrintComments *comments, GoPrintBuffer *buffer, GoPrintPosition next,
                                       GoToken next_token, GoPrintCommentStyle style);
/** @brief Queues a node's associated comments when printing a subtree. */
void go_print_set_comment(GoPrintComments *comments, GoPrintBuffer *buffer, GoAstCommentGroup *group,
                          GoPrintCommentStyle style);
void go_print_set_line_comment(GoPrintComments *comments, GoPrintBuffer *buffer, StrView text,
                               GoPrintCommentStyle style);

#ifdef __cplusplus
}
#endif
#endif
