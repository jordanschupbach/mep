#ifndef MEP_GO_PRINT_EMIT_H
#define MEP_GO_PRINT_EMIT_H

#include "go_print_comments.h"
#include "go_print_layout.h"
#include "go_lines.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoPrintEmitter {
    GoPrintBuffer buffer;
    GoPrintComments comments;
    GoPrintCommentStyle style;
    const int *lines;
    size_t line_count;
    int source_size;
    GoPrintSizeCache *sizes;
    GoAstStorage *scratch;
    int *line_to_record;
    unsigned mode;
    int tab_width, depth;
} GoPrintEmitter;

void go_print_emitter_init(GoPrintEmitter *emitter, unsigned mode, int tab_width, int indent,
                           const int *lines, size_t count, int source_size, GoPrintSizeCache *sizes, int depth);
void go_print_emitter_free(GoPrintEmitter *emitter);
bool go_print_enter(GoPrintEmitter *emitter);
void go_print_leave(GoPrintEmitter *emitter);

void go_print_begin_node(GoPrintEmitter *emitter, GoAstNode *node);
GoSourcePosition go_print_position(const GoPrintEmitter *emitter, GoAstPos pos);
void go_print_set_pos(GoPrintEmitter *emitter, GoAstPos pos);
void go_print_record_line(GoPrintEmitter *emitter, int *line);
bool go_print_emitter_comment_before(const GoPrintEmitter *emitter, GoPrintPosition next);
int go_print_emitter_comment_size(const GoPrintEmitter *emitter, GoPrintPosition next);
void go_print_emitter_set_comment(GoPrintEmitter *emitter, GoAstCommentGroup *group);
void go_print_emitter_line_comment(GoPrintEmitter *emitter, StrView text);

void go_print_item_mode(GoPrintEmitter *emitter, int mode);
void go_print_item_space(GoPrintEmitter *emitter, unsigned char whitespace);
void go_print_item_ident(GoPrintEmitter *emitter, const GoAstIdent *ident);
void go_print_item_literal(GoPrintEmitter *emitter, const GoAstBasicLit *literal, bool normalize);
void go_print_item_token(GoPrintEmitter *emitter, GoToken token);
void go_print_item_text(GoPrintEmitter *emitter, StrView text);
int go_print_linebreak(GoPrintEmitter *emitter, int line, int minimum, unsigned char whitespace, bool new_section);
GoPrintBreaks go_print_emitter_flush(GoPrintEmitter *emitter, GoPrintPosition next, GoToken token);
void go_print_emitter_finish(GoPrintEmitter *emitter, Str *out);

#ifdef __cplusplus
}
#endif
#endif
