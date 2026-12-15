#ifndef MEP_JULIA_PARSE_STREAM_H
#define MEP_JULIA_PARSE_STREAM_H

#include "julia_parse.h"

#include <setjmp.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JuliaParseStream {
    JuliaLexer lexer;
    JuliaParseBuffer buffer;
    JuliaDiagnostics diagnostics;
    // Tokens remapped to Identifier for JuliaSyntax 1.0.2 diagnostics.
    ARRAY(size_t) remapped_102;
    // Nested bracket lists borrow a suffix of this scratch stack.
    ARRAY(JuliaStreamPosition) bracket_parameters;
    StrView text;
    jmp_buf *grammar_recovery;
    int depth;
    bool depth_exceeded;
    int version_major, version_minor;
} JuliaParseStream;

JuliaStreamPosition julia_stream_position(const JuliaParseStream *stream);
/** @brief False if the peek limit was exceeded. */
bool julia_stream_peek(JuliaParseStream *stream, size_t n, bool skip_newlines, bool skip_whitespace,
                       JuliaFullToken *full, JuliaSyntaxToken *token);
JuliaStreamPosition julia_stream_bump(JuliaParseStream *stream, uint16_t flags, bool skip_newlines,
                                      JuliaKind remap, StrView error);
JuliaStreamPosition julia_stream_trivia(JuliaParseStream *stream, uint16_t flags, bool skip_newlines,
                                        StrView error);
JuliaStreamPosition julia_stream_invisible(JuliaParseStream *stream, JuliaKind kind, uint16_t flags,
                                           StrView error);
JuliaStreamPosition julia_stream_emit(JuliaParseStream *stream, JuliaStreamPosition mark, JuliaKind kind,
                                      uint16_t flags, StrView error);
void julia_stream_diag(JuliaParseStream *stream, JuliaByteRange bytes, JuliaDiagnosticLevel level,
                       StrView message);
void julia_stream_diag_here(JuliaParseStream *stream, bool whitespace, JuliaDiagnosticLevel level,
                            StrView message);

void julia_stream_note_remap(JuliaParseStream *stream, size_t token);

/** @brief Runs the grammar. Returns false when it hits the peek limit. */
bool julia_parse_grammar(JuliaParseStream *stream);
void julia_stream_parser_stuck(JuliaParseStream *stream);

#ifdef __cplusplus
}
#endif
#endif
