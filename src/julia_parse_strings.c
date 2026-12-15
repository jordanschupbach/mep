// String grammar from JuliaSyntax.jl 0.4.10 (MIT "Expat" licence,
// Copyright (c) 2021 Julia Computing and contributors).

#include "julia_parse_strings.h"

enum {
#define JULIA_LEX_KIND(symbol, spelling, value) symbol = value,
#include "julia_lexer_kinds.inc"
#undef JULIA_LEX_KIND
    TRIVIA = 1u << 0,
    TRIPLE_STRING = 1u << 5,
    RAW_STRING = 1u << 6,
};

static JuliaFullToken peek(const JuliaStringParser *parser) {
    JuliaFullToken token;
    if (!julia_stream_peek(parser->stream, 1, parser->skip_newlines, true, &token, NULL)) {
        julia_stream_parser_stuck(parser->stream);
        abort();
    }
    return token;
}

static void bump(const JuliaStringParser *parser, uint16_t flags, JuliaKind remap) {
    julia_stream_bump(parser->stream, flags, parser->skip_newlines, remap, (StrView){0});
}

static void interpolation(const JuliaStringParser *parser) {
    JuliaKind kind = peek(parser).kind;
    if (kind == JL_LPAREN) {
        parser->parse_parenthesized(parser->context);
    } else if (kind == JL_var) {
        bump(parser, 0, JL_Identifier);
    } else if (kind == JL_Identifier || (kind >= JL_BEGIN_KEYWORDS && kind <= JL_END_KEYWORDS) ||
               kind == JL_in || kind == JL_isa || kind == JL_where) {
        parser->parse_atom(parser->context);
    } else {
        julia_stream_invisible(parser->stream, JL_error, 0, SV_LIT("identifier or parenthesized expression expected after $ in string"));
    }
}

static char text_byte(const JuliaStringParser *parser, uint32_t index) {
    return parser->stream->text.ptr[index - 1];
}

static bool newline(char byte) { return byte == '\n' || byte == '\r'; }

static bool first_line_break(const JuliaStringParser *parser, JuliaFullToken token) {
    uint32_t span = 1 + token.last_byte - token.first_byte;
    if (span == 1) return newline(text_byte(parser, token.last_byte));
    return span == 2 && text_byte(parser, token.first_byte) == '\r' &&
           text_byte(parser, token.last_byte) == '\n';
}

typedef struct Indent {
    uint32_t reference;
    size_t length;
} Indent;

static void record_indent(const JuliaStringParser *parser, JuliaFullToken token, Indent *indent) {
    size_t span = 1 + token.last_byte - token.first_byte;
    const char *text = parser->stream->text.ptr + token.first_byte - 1;
    size_t common = 0;
    if (!indent->reference) {
        while (common < span && (text[common] == ' ' || text[common] == '\t')) ++common;
        indent->reference = token.first_byte;
    } else {
        const char *reference = parser->stream->text.ptr + indent->reference - 1;
        while (common < span && common < indent->length && text[common] == reference[common]) ++common;
    }
    indent->length = common;
    JuliaStreamPosition pos = julia_stream_invisible(parser->stream, JL_TOMBSTONE, 0, (StrView){0});
    array_push(&parser->stream->buffer.string_indents, pos);
}

void julia_parse_string(const JuliaStringParser *parser, bool raw) {
    JuliaParseBuffer *buffer = &parser->stream->buffer;
    JuliaStreamPosition mark = julia_stream_position(parser->stream);
    size_t saved_indents = buffer->string_indents.len;
    JuliaKind delimiter = peek(parser).kind;
    bool triple = delimiter == JL_TRIPLE_QUOTE || delimiter == JL_TRIPLE_BACKTICK;
    bool quoted = delimiter == JL_QUOTE || delimiter == JL_TRIPLE_QUOTE;
    JuliaKind chunk_kind = quoted ? JL_String : JL_CmdString;
    uint16_t chunk_flags = raw ? RAW_STRING : 0;
    Indent indent = {0, SIZE_MAX};
    bump(parser, TRIVIA, JL_None);
    bool first = true, after_newline = false;
    size_t chunks = 0;
    for (;;) {
        JuliaFullToken token = peek(parser);
        if (token.kind == JL_DOLLAR) {
            if (raw) break;
            if (after_newline) indent = (Indent){token.first_byte, 0};
            bump(parser, TRIVIA, JL_None);
            interpolation(parser);
            first = false;
            after_newline = false;
            ++chunks;
        } else if (token.kind == chunk_kind) {
            if (triple && first && first_line_break(parser, token)) {
                bump(parser, TRIVIA, JL_None);
                after_newline = true;
            } else {
                if (triple) {
                    if (after_newline && !newline(text_byte(parser, token.first_byte)))
                        record_indent(parser, token, &indent);
                    after_newline = newline(text_byte(parser, token.last_byte));
                }
                bump(parser, chunk_flags, JL_None);
                ++chunks;
            }
            first = false;
        } else if (token.kind == JL_ErrorInvalidInterpolationTerminator || token.kind == JL_ErrorBidiFormatting ||
                   token.kind == JL_ErrorInvalidUTF8) {
            bump(parser, 0, JL_None);
            ++chunks;
        } else {
            break;
        }
    }

    bool closed = peek(parser).kind == delimiter;
    if (triple && after_newline && closed) indent.length = 0;
    if (triple && indent.length != 0) {
        const JuliaKind whitespace = JL_Whitespace;
        const uint16_t flags = TRIVIA;
        for (size_t i = saved_indents; i < buffer->string_indents.len; ++i) {
            JuliaStreamPosition pos = buffer->string_indents.items[i];
            julia_buffer_reset(buffer, pos, &whitespace, &flags);
            if (julia_buffer_steal(buffer, pos, (uint32_t)indent.length)) --chunks;
        }
    }
    buffer->string_indents.len = saved_indents;
    if (closed) {
        if (!chunks) julia_buffer_invisible(buffer, chunk_kind, chunk_flags);
        bump(parser, TRIVIA, JL_None);
    } else {
        julia_stream_invisible(parser->stream, JL_error, TRIVIA, SV_LIT("unterminated string literal"));
    }
    julia_buffer_emit(buffer, mark, quoted ? JL_string : JL_cmdstring,
                      (triple ? TRIPLE_STRING : 0) | chunk_flags);
}
