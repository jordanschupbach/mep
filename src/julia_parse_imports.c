// Import grammar from JuliaSyntax.jl 0.4.10 (MIT "Expat" licence,
// Copyright (c) 2021 Julia Computing and contributors).

#include "julia_parse_imports.h"

enum {
#define JULIA_LEX_KIND(symbol, spelling, value) symbol = value,
#include "julia_lexer_kinds.inc"
#undef JULIA_LEX_KIND
    TRIVIA = 1u << 0,
    DOTTED = 1u << 1,
};

static JuliaSyntaxToken peek(const JuliaImportParser *parser) {
    JuliaSyntaxToken token;
    if (!julia_stream_peek(parser->stream, 1, parser->skip_newlines, true, NULL, &token)) {
        julia_stream_parser_stuck(parser->stream);
        abort();
    }
    return token;
}

static void bump(const JuliaImportParser *parser, uint16_t flags) {
    julia_stream_bump(parser->stream, flags, parser->skip_newlines, JL_None, (StrView){0});
}

static void emit_error(const JuliaImportParser *parser, JuliaStreamPosition mark, uint16_t flags, StrView message) {
    julia_stream_emit(parser->stream, mark, JL_error, flags, message);
}

static void warn_path_space(const JuliaImportParser *parser) {
    julia_stream_diag_here(parser->stream, true, JULIA_DIAG_WARNING, SV_LIT("space between dots in import path"));
}

static bool syntactic_operator(JuliaKind kind) {
    return kind == JL_AMPER_AMPER || kind == JL_BAR_BAR || kind == JL_DOT ||
           kind == JL_ELLIPSIS || kind == JL_MINUS_GT ||
           (kind >= JL_BEGIN_ASSIGNMENTS && kind <= JL_END_ASSIGNMENTS && kind != JL_TILDE);
}

static void parse_path(const JuliaImportParser *parser) {
    JuliaStreamPosition mark = julia_stream_position(parser->stream);
    julia_stream_trivia(parser->stream, 0, true, (StrView){0});
    bool first_dot = true;
    for (;;) {
        JuliaSyntaxToken token = peek(parser);
        if (!first_dot && token.preceding_whitespace) warn_path_space(parser);
        if (token.kind == JL_DOT) {
            bump(parser, 0);
        } else if (token.kind == JL_DOT_DOT || token.kind == JL_ELLIPSIS) {
            const JuliaSplitSpec dots[] = {{1, JL_DOT, 0}, {1, JL_DOT, 0}, {1, JL_DOT, 0}};
            julia_buffer_split(&parser->stream->buffer, dots, token.kind == JL_DOT_DOT ? 2 : 3);
        } else {
            break;
        }
        first_dot = false;
    }

    if (peek(parser).flags & DOTTED) {
        julia_stream_trivia(parser->stream, 0, true, (StrView){0});
        const JuliaSplitSpec split[] = {{1, JL_DOT, 0}, {1, peek(parser).kind, 0}};
        julia_buffer_split(&parser->stream->buffer, split, 2);
    } else {
        parser->parse_atom(parser->atom_context, false);
    }

    for (;;) {
        JuliaSyntaxToken token = peek(parser);
        if (token.kind == JL_DOT) {
            if (peek(parser).preceding_whitespace)
                julia_stream_trivia(parser->stream, TRIVIA, false, SV_LIT("whitespace is not allowed here"));
            bump(parser, TRIVIA);
            parser->parse_atom(parser->atom_context, true);
        } else if (token.flags & DOTTED) {
            if (token.preceding_whitespace) warn_path_space(parser);
            julia_stream_trivia(parser->stream, 0, true, (StrView){0});
            JuliaStreamPosition dotted = julia_stream_position(parser->stream);
            const JuliaSplitSpec split[] = {{1, JL_DOT, TRIVIA}, {1, token.kind, 0}};
            julia_buffer_split(&parser->stream->buffer, split, 2);
            if (syntactic_operator(token.kind)) {
                JuliaByteRange bytes = julia_buffer_diagnostic_marks(&parser->stream->buffer, dotted.token_index,
                                                                     parser->stream->buffer.tokens.len, false);
                julia_stream_diag(parser->stream, bytes, JULIA_DIAG_ERROR, SV_LIT("syntactic operators not allowed in import"));
            }
        } else if (token.kind == JL_ELLIPSIS) {
            const JuliaSplitSpec split[] = {{1, JL_DOT, TRIVIA}, {2, JL_DOT_DOT, 0}};
            julia_buffer_split(&parser->stream->buffer, split, 2);
        } else {
            break;
        }
    }
    julia_buffer_emit(&parser->stream->buffer, mark, JL_importpath, 0);
}

static bool parse_import(const JuliaImportParser *parser, JuliaKind word, bool prefixed) {
    JuliaStreamPosition mark = julia_stream_position(parser->stream);
    parse_path(parser);
    if (peek(parser).kind != JL_as) return false;
    bump(parser, TRIVIA);
    parser->parse_atom(parser->atom_context, false);
    julia_buffer_emit(&parser->stream->buffer, mark, JL_as, 0);
    if (word == JL_using && !prefixed)
        emit_error(parser, mark, 0, SV_LIT("`using` with `as` renaming requires a `:` and context module"));
    if (parser->stream->version_major < 1 || (parser->stream->version_major == 1 && parser->stream->version_minor < 6)) {
        Str message = str_printf("`import ... as` not supported in Julia version %d.%d < 1.6",
                                 parser->stream->version_major, parser->stream->version_minor);
        emit_error(parser, mark, 0, str_view(&message));
        str_free(&message);
    }
    return true;
}

static void parse_comma_separated(const JuliaImportParser *parser, JuliaKind word, bool prefixed) {
    for (;;) {
        parse_import(parser, word, prefixed);
        if (peek(parser).kind != JL_COMMA) return;
        bump(parser, TRIVIA);
    }
}

void julia_parse_imports(const JuliaImportParser *parser) {
    JuliaStreamPosition mark = julia_stream_position(parser->stream);
    JuliaKind word = peek(parser).kind;
    bump(parser, TRIVIA);
    JuliaStreamPosition first = julia_stream_position(parser->stream);
    bool initial_as = parse_import(parser, word, false);
    JuliaSyntaxToken token = peek(parser);
    bool prefixed = token.kind == JL_COLON && !token.preceding_whitespace;
    if (prefixed || token.kind == JL_COMMA) {
        bump(parser, TRIVIA);
        if (prefixed && initial_as)
            emit_error(parser, first, 0, SV_LIT("`as` before `:` in import/using"));
        parse_comma_separated(parser, word, prefixed);
        if (peek(parser).kind == JL_COLON) {
            JuliaStreamPosition colon = julia_stream_position(parser->stream);
            bump(parser, TRIVIA);
            parse_comma_separated(parser, word, prefixed);
            emit_error(parser, colon, TRIVIA,
                       SV_LIT("`:` can only be used when importing a single module. Split imports into multiple lines"));
        }
    }
    if (prefixed) julia_buffer_emit(&parser->stream->buffer, mark, JL_COLON, 0);
    julia_buffer_emit(&parser->stream->buffer, mark, word, 0);
}
