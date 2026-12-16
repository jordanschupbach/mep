#ifndef MEP_OCTAVE_LEXER_H
#define MEP_OCTAVE_LEXER_H

#include "octave_lex_patterns.h"

typedef struct OctaveLexToken {
    OctaveTokenKind kind;
    int begin, end, line, col, after_line, after_col;
    bool space_after, may_be_command, synthetic, command_arg;
    Str text;
} OctaveLexToken;

typedef ARRAY(OctaveLexToken) OctaveTokenBuffer;

/** Transfers the owned token text into the buffer. */
void octave_tokens_push(OctaveTokenBuffer *tokens, OctaveLexToken token);
void octave_tokens_repeat_last(OctaveTokenBuffer *tokens);
void octave_tokens_free(OctaveTokenBuffer *tokens);
/** Copies tokens into an empty destination. */
void octave_tokens_clone(OctaveTokenBuffer *destination, const OctaveTokenBuffer *source);

typedef struct OctaveLexer {
    Str source;
    size_t source_len;
    OctaveLexCursor cursor;
    OctaveLexStacks stacks;
    OctaveTokenCounter token_count;
    OctaveCommandArg command;
    OctaveLexFeedback feedback;
    OctaveCommentSink comment_sink;
    void *comment_context;
    OctaveLexToken *previous;
    OctaveLexToken token;
    bool emitted;
} OctaveLexer;

void octave_lexer_init(OctaveLexer *lexer, StrView source, OctaveCommentSink sink, void *context);
void octave_lexer_free(OctaveLexer *lexer);
/** Returns one owned token. May update the previous token's trailing space or reported column. */
OctaveLexToken octave_lexer_next(OctaveLexer *lexer, OctaveLexToken *previous);

#endif
