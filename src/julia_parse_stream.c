// ParseStream and parser dispatch from JuliaSyntax.jl 0.4.10 (MIT "Expat"
// licence, Copyright (c) 2021 Julia Computing and contributors).

#include "julia_parse_stream.h"

#include "julia_literals.h"

enum {
#define JULIA_LEX_KIND(symbol, spelling, value) symbol = value,
#include "julia_lexer_kinds.inc"
#undef JULIA_LEX_KIND
    TRIVIA = 1u << 0,
    RAW_STRING = 1u << 6,
};

static const JuliaStreamKinds stream_kinds = {
    JL_None, JL_EndMarker, JL_Whitespace, JL_Comment, JL_NewlineWs, JL_TOMBSTONE, JL_parens,
};

static void read_token(void *context, JuliaRawToken *token) {
    *token = julia_lexer_next(context, true);
}

static size_t lookahead_index(JuliaParseStream *stream, size_t n, bool skip_newlines) {
    return julia_buffer_lookahead_index(&stream->buffer, n, skip_newlines, read_token, &stream->lexer);
}

JuliaStreamPosition julia_stream_position(const JuliaParseStream *stream) {
    return (JuliaStreamPosition){(uint32_t)stream->buffer.tokens.len, (uint32_t)stream->buffer.ranges.len};
}

bool julia_stream_peek(JuliaParseStream *stream, size_t n, bool skip_newlines, bool skip_whitespace,
                       JuliaFullToken *full, JuliaSyntaxToken *token) {
    JuliaParseBuffer *buffer = &stream->buffer;
    size_t index = julia_buffer_peek(buffer, n, skip_newlines, skip_whitespace, read_token, &stream->lexer);
    if (!index) return false;
    const JuliaSyntaxToken *t = &buffer->lookahead.items[index - 1];
    if (token) *token = *t;
    if (full) {
        uint32_t first = index == 1 ? buffer->tokens.items[buffer->tokens.len - 1].next_byte :
                         buffer->lookahead.items[index - 2].next_byte;
        *full = (JuliaFullToken){t->kind, t->flags, first, t->next_byte - 1};
    }
    return true;
}

void julia_stream_diag(JuliaParseStream *stream, JuliaByteRange bytes, JuliaDiagnosticLevel level,
                       StrView message) {
    if (!stream->depth_exceeded)
        julia_diagnostics_add(&stream->diagnostics, bytes.first, bytes.last, level, message);
}

void julia_stream_diag_here(JuliaParseStream *stream, bool whitespace, JuliaDiagnosticLevel level,
                            StrView message) {
    size_t index = lookahead_index(stream, 1, true);
    JuliaByteRange bytes = julia_buffer_diagnostic_here(&stream->buffer, index, whitespace);
    julia_stream_diag(stream, bytes, level, message);
}

JuliaStreamPosition julia_stream_emit(JuliaParseStream *stream, JuliaStreamPosition mark, JuliaKind kind,
                                      uint16_t flags, StrView error) {
    if (error.ptr) {
        JuliaByteRange bytes = julia_buffer_diagnostic_marks(&stream->buffer, mark.token_index,
                                                             stream->buffer.tokens.len, false);
        julia_stream_diag(stream, bytes, JULIA_DIAG_ERROR, error);
    }
    julia_buffer_emit(&stream->buffer, mark, kind, flags);
    return julia_stream_position(stream);
}

JuliaStreamPosition julia_stream_bump(JuliaParseStream *stream, uint16_t flags, bool skip_newlines,
                                      JuliaKind remap, StrView error) {
    JuliaStreamPosition mark = julia_stream_position(stream);
    size_t index = lookahead_index(stream, 1, skip_newlines);
    julia_buffer_bump(&stream->buffer, index, flags, remap);
    return error.ptr ? julia_stream_emit(stream, mark, JL_error, flags, error) : julia_stream_position(stream);
}

JuliaStreamPosition julia_stream_trivia(JuliaParseStream *stream, uint16_t flags, bool skip_newlines,
                                        StrView error) {
    JuliaStreamPosition mark = julia_stream_position(stream);
    size_t index = lookahead_index(stream, 1, skip_newlines);
    julia_buffer_bump(&stream->buffer, index - 1, 0, JL_None);
    return error.ptr ? julia_stream_emit(stream, mark, JL_error, flags, error) : julia_stream_position(stream);
}

JuliaStreamPosition julia_stream_invisible(JuliaParseStream *stream, JuliaKind kind, uint16_t flags,
                                           StrView error) {
    JuliaParseBuffer *buffer = &stream->buffer;
    uint32_t byte = buffer->tokens.items[buffer->tokens.len - 1].next_byte;
    julia_buffer_invisible(buffer, kind, flags);
    if (error.ptr)
        julia_stream_diag(stream, (JuliaByteRange){byte, (int64_t)byte - 1}, JULIA_DIAG_ERROR, error);
    return julia_stream_position(stream);
}

void julia_stream_note_remap(JuliaParseStream *stream, size_t token) {
    array_push(&stream->remapped_102, token);
}

void julia_stream_parser_stuck(JuliaParseStream *stream) {
    if (!stream->grammar_recovery) abort();
    longjmp(*stream->grammar_recovery, 1);
}

static void recover_stuck(JuliaParseStream *stream) {
    stream->depth_exceeded = false;
    JuliaParseBuffer *buffer = &stream->buffer;
    JuliaStreamPosition mark = julia_stream_position(stream);
    // Recovery consumes input directly. It must not spend more of the exhausted peek budget.
    for (;;) {
        size_t index = lookahead_index(stream, 1, true);
        if (buffer->lookahead.items[buffer->lookahead_index - 1].kind == JL_EndMarker) break;
        julia_buffer_bump(buffer, index, TRIVIA, JL_None);
    }
    julia_stream_emit(stream, mark, JL_error, TRIVIA, SV_LIT("parser stuck"));
    julia_buffer_emit(buffer, (JuliaStreamPosition){1, 0}, JL_toplevel, 0);
}

static void validate_tokens(JuliaParseStream *stream) {
    static const JuliaValidationKinds kinds = {
        .none = JL_None, .decimal = JL_Float, .single = JL_Float32,
        .character = JL_Char, .string = JL_String, .error_first = JL_ErrorEofMultiComment,
        .error_last = JL_error, .error = JL_error, .overflow = JL_ErrorNumericOverflow,
        .invalid_escape = JL_ErrorInvalidEscapeSequence, .long_character = JL_ErrorOverLongCharacter,
        .invisible = JL_ErrorInvisibleChar, .unknown = JL_ErrorUnknownCharacter,
        .invalid_utf8 = JL_ErrorInvalidUTF8, .bidi = JL_ErrorBidiFormatting,
        .invalid_operator = JL_ErrorInvalidOperator, .double_star = JL_ErrorDoubleStar,
        .raw_string_flag = RAW_STRING,
    };
    julia_validate_tokens(&stream->buffer, stream->text, &kinds, stream->remapped_102.items,
                          stream->remapped_102.len, &stream->diagnostics);
}

void julia_parse(StrView text, JuliaParseResult *result) {
    *result = (JuliaParseResult){0};
    JuliaParseStream stream = {.text = text, .version_major = 1, .version_minor = 12};
    julia_lexer_init(&stream.lexer, text, 0);
    julia_buffer_init(&stream.buffer, &stream_kinds);
    if (!julia_parse_grammar(&stream)) recover_stuck(&stream);
    result->depth_limited = stream.depth_exceeded;
    validate_tokens(&stream);
    julia_green_build(&result->tree, stream.buffer.tokens.items, stream.buffer.tokens.len,
                      stream.buffer.ranges.items, stream.buffer.ranges.len, JL_TOMBSTONE, JL_wrapper);
    result->diagnostics = stream.diagnostics;
    array_free(&stream.remapped_102);
    array_free(&stream.bracket_parameters);
    julia_buffer_free(&stream.buffer);
    julia_lexer_free(&stream.lexer);
}
