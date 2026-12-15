#ifndef MEP_C_FORMAT_PARSER_H
#define MEP_C_FORMAT_PARSER_H

#include "c_format_directives.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef ARRAY(void *) CFmtParserComments;

typedef struct CFmtParserState {
    CFmtUnwrappedBuilder builder;
    CFmtDeclarationStack declarations;
    CFmtBranches branches;
    CFmtCursor cursor;
    CFmtParserComments pending_comments;
    void *current;
} CFmtParserState;

typedef struct CFmtParserRuntime {
    CFmtParserState *state;
    const CFmtBlockParser *blocks;
    StrView (*text)(void *token);
    bool (*first)(void *token);
    void (*set_previous)(void *token, void *previous);
    void (*after_directive)(void *token);
    void (*continues_comment)(void *token, bool continues);
    void (*directive)(void *context);
    bool (*run)(void *context, const CFmtUnwrappedLines *lines, size_t predicted);
    bool reflow_comments;
} CFmtParserRuntime;

// Initialize the state to zero and supply the cursor callbacks before executing.
// The run callback borrows its line records until it returns.
void cfmt_parser_execute(const CFmtParserRuntime *parser);
void cfmt_parser_free(CFmtParserState *state);
void cfmt_parser_flush(const CFmtParserRuntime *parser);
void cfmt_parser_flush_comments(const CFmtParserRuntime *parser, bool newline_before_next);
void cfmt_parser_next(const CFmtParserRuntime *parser, int level_difference);

#ifdef __cplusplus
}
#endif

#endif
