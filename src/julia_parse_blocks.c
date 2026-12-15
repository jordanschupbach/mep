// Block grammar from JuliaSyntax.jl 0.4.10 (MIT "Expat" licence,
// Copyright (c) 2021 Julia Computing and contributors).

#include "julia_parse_blocks.h"

enum {
#define JULIA_LEX_KIND(symbol, spelling, value) symbol = value,
#include "julia_lexer_kinds.inc"
#undef JULIA_LEX_KIND
    TRIVIA = 1u << 0,
    TOPLEVEL_SEMICOLONS = 1u << 5,
};

static JuliaKind peek_at(const JuliaBlockParser *parser, size_t n, bool skip_newlines) {
    JuliaSyntaxToken token;
    if (!julia_stream_peek(parser->stream, n, skip_newlines, true, NULL, &token)) {
        julia_stream_parser_stuck(parser->stream);
        abort();
    }
    return token.kind;
}

static JuliaKind peek(const JuliaBlockParser *parser) { return peek_at(parser, 1, parser->skip_newlines); }

static JuliaStreamPosition position(const JuliaBlockParser *parser) {
    return julia_stream_position(parser->stream);
}

static void bump(const JuliaBlockParser *parser, uint16_t flags) {
    julia_stream_bump(parser->stream, flags, parser->skip_newlines, JL_None, (StrView){0});
}

static void trivia(const JuliaBlockParser *parser) {
    julia_stream_trivia(parser->stream, 0, true, (StrView){0});
}

static void emit(const JuliaBlockParser *parser, JuliaStreamPosition mark, JuliaKind kind) {
    julia_stream_emit(parser->stream, mark, kind, 0, (StrView){0});
}

static void error(const JuliaBlockParser *parser, JuliaStreamPosition mark, uint16_t flags, StrView message) {
    julia_stream_emit(parser->stream, mark, JL_error, flags, message);
}

static bool block_terminator(JuliaKind k) {
    return k == JL_end || k == JL_else || k == JL_elseif || k == JL_catch || k == JL_finally;
}

static bool closing_token(const JuliaBlockParser *parser, JuliaKind k) {
    return (block_terminator(k) && (k != JL_end || !parser->end_symbol)) ||
           k == JL_COMMA || k == JL_RPAREN || k == JL_RBRACKET || k == JL_RBRACE ||
           k == JL_SEMICOLON || k == JL_EndMarker;
}

static bool newline_or_semicolon(JuliaKind k) { return k == JL_NewlineWs || k == JL_SEMICOLON; }
static bool newline(JuliaKind k) { return k == JL_NewlineWs; }
static bool semicolon(JuliaKind k) { return k == JL_SEMICOLON; }

static void diag_mark(const JuliaBlockParser *parser, JuliaStreamPosition mark, bool trim,
                      JuliaDiagnosticLevel level, StrView message) {
    JuliaByteRange bytes = julia_buffer_diagnostic_marks(&parser->stream->buffer, mark.token_index,
                                                         parser->stream->buffer.tokens.len, trim);
    julia_stream_diag(parser->stream, bytes, level, message);
}

void julia_parse_close(const JuliaBlockParser *parser, JuliaKind closing, const char *hint) {
    if (peek(parser) == closing) {
        trivia(parser);
        bump(parser, TRIVIA);
        return;
    }
    Str message = str_printf("Expected `%s`", julia_kind_name(closing));
    if (hint) str_append_cstr(&message, hint);
    JuliaStreamPosition mark = position(parser);
    JuliaByteRange bytes = julia_buffer_diagnostic_marks(&parser->stream->buffer, mark.token_index,
                                                         mark.token_index, false);
    julia_stream_diag(parser->stream, bytes, JULIA_DIAG_ERROR, str_view(&message));
    str_free(&message);
    for (;;) {
        JuliaKind k = peek(parser);
        if (closing_token(parser, k) && k != JL_COMMA && k != JL_SEMICOLON) break;
        bump(parser, 0);
    }
    julia_stream_emit(parser->stream, mark, JL_error, TRIVIA, (StrView){0});
    if (peek(parser) == closing) bump(parser, TRIVIA);
}

typedef void (*Rule)(const JuliaBlockParser *parser, JuliaBlockRule statement);
typedef bool (*KindTest)(JuliaKind kind);

static void call_statement(const JuliaBlockParser *parser, JuliaBlockRule statement) { statement(parser->context); }

static bool nary(const JuliaBlockParser *parser, Rule down, JuliaBlockRule statement,
                 KindTest delimiter, KindTest closing) {
    trivia(parser);
    JuliaKind k = peek(parser);
    if (closing(k)) return true;
    bool saw_delimiter = false;
    if (!delimiter(k)) down(parser, statement);
    while (delimiter(peek(parser))) {
        bump(parser, TRIVIA);
        saw_delimiter = true;
        k = peek(parser);
        if (k == JL_EndMarker || closing(k)) break;
        if (!delimiter(k)) down(parser, statement);
    }
    return saw_delimiter;
}

void julia_parse_block(const JuliaBlockParser *parser, JuliaBlockRule statement, bool emit_block) {
    JuliaStreamPosition mark = position(parser);
    nary(parser, call_statement, statement, newline_or_semicolon, block_terminator);
    if (emit_block) emit(parser, mark, JL_block);
}

void julia_parse_docstring(const JuliaBlockParser *parser) {
    JuliaStreamPosition mark = position(parser);
    parser->parse_expression(parser->context);
    const JuliaParseBuffer *buffer = &parser->stream->buffer;
    JuliaStreamPosition previous = julia_buffer_behind_pos(buffer, true, true);
    if (julia_buffer_behind(buffer, previous).kind != JL_string) return;

    JuliaKind kind = peek(parser);
    if (closing_token(parser, kind)) return;
    if (kind == JL_NewlineWs) {
        JuliaKind next = peek_at(parser, 2, parser->skip_newlines);
        if (closing_token(parser, next) || next == JL_NewlineWs) return;
        bump(parser, TRIVIA);
    }
    parser->parse_expression(parser->context);
    emit(parser, mark, JL_doc);
}

void julia_parse_public(const JuliaBlockParser *parser) {
    if ((parser->stream->version_major > 1 || parser->stream->version_minor >= 11) && peek(parser) == JL_public) {
        JuliaKind next = peek_at(parser, 2, parser->skip_newlines);
        if (next == JL_LPAREN || next == JL_EQ || next == JL_LBRACKET) {
            julia_stream_diag_here(parser->stream, false, JULIA_DIAG_WARNING,
                                   SV_LIT("using public as an identifier is deprecated"));
        } else {
            parser->parse_reserved(parser->context);
            return;
        }
    }
    julia_parse_docstring(parser);
}

static void public_statement(const JuliaBlockParser *parser, JuliaBlockRule statement) {
    (void)statement;
    julia_parse_public(parser);
}

static void parse_statements(const JuliaBlockParser *parser) {
    JuliaStreamPosition mark = position(parser);
    bool do_emit = nary(parser, public_statement, NULL, semicolon, newline);
    JuliaStreamPosition junk = position(parser);
    for (;;) {
        JuliaKind kind = peek(parser);
        if (kind == JL_EndMarker || kind == JL_NewlineWs) break;
        bump(parser, 0);
    }
    JuliaStreamPosition end = position(parser);
    if (junk.token_index != end.token_index || junk.range_index != end.range_index)
        error(parser, junk, TRIVIA, SV_LIT("extra tokens after end of expression"));
    if (do_emit) julia_buffer_emit(&parser->stream->buffer, mark, JL_toplevel, TOPLEVEL_SEMICOLONS);
}

void julia_parse_toplevel(const JuliaBlockParser *parser) {
    JuliaStreamPosition mark = position(parser);
    while (peek_at(parser, 1, true) != JL_EndMarker) parse_statements(parser);
    trivia(parser);
    emit(parser, mark, JL_toplevel);
}

static void check_depth(const JuliaBlockParser *parser) {
    JuliaParseStream *stream = parser->stream;
    if (stream->depth_exceeded || stream->depth <= JULIA_MAX_NESTING_DEPTH) return;
    JuliaStreamPosition mark = position(parser);
    while (peek_at(parser, 1, true) != JL_EndMarker)
        julia_stream_bump(stream, 0, true, JL_None, (StrView){0});
    error(parser, mark, 0, SV_LIT("expression nested too deeply"));
    stream->depth_exceeded = true;
}

static void parse_if_branch(const JuliaBlockParser *parser, bool elseif, bool separated) {
    ++parser->stream->depth;
    JuliaStreamPosition mark = position(parser);
    JuliaKind word = peek(parser);
    if (separated) word = JL_elseif;
    else bump(parser, TRIVIA);
    JuliaKind condition = peek(parser);
    if (condition == JL_NewlineWs || condition == JL_end) {
        Str message = str_printf("missing condition in `%s`", julia_kind_name(word));
        julia_stream_trivia(parser->stream, 0, true, str_view(&message));
        str_free(&message);
    } else {
        parser->parse_condition(parser->context);
    }
    julia_parse_block(parser, parser->parse_expression, true);
    trivia(parser);
    JuliaKind next = peek(parser);
    if (next == JL_elseif) {
        if (parser->stream->depth > JULIA_MAX_NESTING_DEPTH) check_depth(parser);
        else parse_if_branch(parser, true, false);
    } else if (next == JL_else) {
        JuliaStreamPosition else_mark = position(parser);
        bump(parser, TRIVIA);
        if (peek(parser) == JL_if) {
            bump(parser, TRIVIA);
            error(parser, else_mark, TRIVIA, SV_LIT("use `elseif` instead of `else if`"));
            if (parser->stream->depth > JULIA_MAX_NESTING_DEPTH) check_depth(parser);
            else parse_if_branch(parser, true, true);
        } else {
            julia_parse_block(parser, parser->parse_expression, true);
        }
    }
    if (!elseif) julia_parse_close(parser, JL_end, NULL);
    emit(parser, mark, word);
    --parser->stream->depth;
}

void julia_parse_if(const JuliaBlockParser *parser) { parse_if_branch(parser, false, false); }

static void parse_catch(const JuliaBlockParser *parser) {
    JuliaStreamPosition mark = position(parser);
    bump(parser, TRIVIA);
    JuliaKind k = peek(parser);
    if (newline_or_semicolon(k) || closing_token(parser, k)) {
        julia_stream_invisible(parser->stream, JL_false, 0, (StrView){0});
    } else {
        JuliaStreamPosition variable = position(parser);
        parser->parse_assignment(parser->context);
        JuliaParseBuffer *buffer = &parser->stream->buffer;
        JuliaKind previous = julia_buffer_behind(buffer, julia_buffer_behind_pos(buffer, true, true)).kind;
        if (previous != JL_Identifier && previous != JL_var && previous != JL_DOLLAR)
            error(parser, variable, 0, SV_LIT("a variable name is expected after `catch`"));
    }
    julia_parse_block(parser, parser->parse_expression, true);
    emit(parser, mark, JL_catch);
}

void julia_parse_try(const JuliaBlockParser *parser) {
    JuliaStreamPosition mark = position(parser);
    bump(parser, TRIVIA);
    julia_parse_block(parser, parser->parse_expression, true);
    trivia(parser);
    bool has_catch = peek(parser) == JL_catch;
    if (has_catch) parse_catch(parser);

    trivia(parser);
    if (peek(parser) == JL_else) {
        JuliaStreamPosition clause = position(parser);
        bump(parser, TRIVIA);
        julia_parse_block(parser, parser->parse_expression, true);
        if (!has_catch) error(parser, clause, 0, SV_LIT("Expected `catch` before `else`"));
        int major = parser->stream->version_major, minor = parser->stream->version_minor;
        if (major < 1 || (major == 1 && minor < 8)) {
            Str message = str_printf("`else` after `catch` not supported in Julia version %d.%d < 1.8", major, minor);
            error(parser, clause, 0, str_view(&message));
            str_free(&message);
        }
        emit(parser, clause, JL_else);
    }
    trivia(parser);
    bool has_finally = peek(parser) == JL_finally;
    if (has_finally) {
        JuliaStreamPosition clause = position(parser);
        bump(parser, TRIVIA);
        julia_parse_block(parser, parser->parse_expression, true);
        emit(parser, clause, JL_finally);
    }
    trivia(parser);
    if (!has_catch && peek(parser) == JL_catch) {
        JuliaStreamPosition clause = position(parser);
        parse_catch(parser);
        diag_mark(parser, clause, true, JULIA_DIAG_WARNING, SV_LIT("`catch` after `finally` will execute out of order"));
    }
    bool missing = !has_catch && !has_finally;
    if (missing) julia_stream_invisible(parser->stream, JL_error, TRIVIA, (StrView){0});
    julia_parse_close(parser, JL_end, NULL);
    emit(parser, mark, JL_try);
    if (missing) diag_mark(parser, mark, true, JULIA_DIAG_ERROR, SV_LIT("try without catch or finally"));
}

void julia_parse_do_body(const JuliaBlockParser *parser, JuliaStreamPosition mark) {
    JuliaStreamPosition arguments = position(parser);
    if (newline_or_semicolon(peek(parser))) {
        bump(parser, TRIVIA);
    } else {
        for (;;) {
            parser->parse_range(parser->context);
            if (peek(parser) != JL_COMMA) break;
            bump(parser, TRIVIA);
        }
    }
    emit(parser, arguments, JL_tuple);
    julia_parse_block(parser, parser->parse_expression, true);
    julia_parse_close(parser, JL_end, NULL);
    emit(parser, mark, JL_do);
}

static bool iteration_operator(const JuliaBlockParser *parser) {
    JuliaKind kind = peek(parser);
    // A generator allows a newline before its iterator operator.
    if (parser->for_generator && kind == JL_NewlineWs) kind = peek_at(parser, 2, parser->skip_newlines);
    return kind == JL_EQ || kind == JL_in || kind == JL_MEMBER_OF;
}

static void parse_iteration_spec(const JuliaBlockParser *parser) {
    JuliaStreamPosition mark = position(parser);
    parser->parse_pipe(parser->context, true);
    JuliaParseBuffer *buffer = &parser->stream->buffer;
    JuliaStreamPosition previous = julia_buffer_behind_pos(buffer, true, true);
    if (julia_buffer_behind(buffer, previous).orig_kind == JL_outer && !iteration_operator(parser)) {
        const JuliaKind kind = JL_outer;
        const uint16_t flags = TRIVIA;
        julia_buffer_reset(buffer, position(parser), &kind, &flags);
        parser->parse_pipe(parser->context, false);
        emit(parser, mark, JL_outer);
    }

    if (iteration_operator(parser)) {
        bump(parser, TRIVIA);
        parser->parse_pipe(parser->context, false);
    } else {
        JuliaStreamPosition start = position(parser);
        for (;;) {
            JuliaKind kind = peek(parser);
            if (kind == JL_EndMarker) {
                julia_stream_invisible(parser->stream, JL_error, TRIVIA, SV_LIT("premature end of input"));
                break;
            }
            if (kind == JL_NewlineWs || closing_token(parser, kind)) break;
            bump(parser, 0);
        }
        error(parser, start, 0, SV_LIT("invalid iteration spec: expected one of `=` `in` or `∈`"));
    }
    emit(parser, mark, JL_EQ);
}

void julia_parse_iteration_specs(const JuliaBlockParser *parser) {
    JuliaStreamPosition mark = position(parser);
    parse_iteration_spec(parser);
    bool multiple = false;
    while (peek(parser) == JL_COMMA) {
        multiple = true;
        bump(parser, TRIVIA);
        parse_iteration_spec(parser);
    }
    if (multiple) emit(parser, mark, JL_cartesian_iterator);
}

void julia_parse_generator(const JuliaBlockParser *parser, JuliaStreamPosition mark) {
    for (;;) {
        JuliaSyntaxToken token;
        if (!julia_stream_peek(parser->stream, 1, parser->skip_newlines, true, NULL, &token)) {
            julia_stream_parser_stuck(parser->stream);
            abort();
        }
        if (token.kind != JL_for) break;
        if (!token.preceding_whitespace)
            julia_stream_invisible(parser->stream, JL_error, TRIVIA, SV_LIT("Expected space before `for` in generator"));
        bump(parser, TRIVIA);
        JuliaStreamPosition iter = position(parser);
        julia_parse_iteration_specs(parser);
        if (peek(parser) == JL_if) {
            bump(parser, TRIVIA);
            parser->parse_condition(parser->context);
            emit(parser, iter, JL_filter);
        }
    }
    emit(parser, mark, JL_generator);
}
