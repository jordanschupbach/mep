// Operator grammar from JuliaSyntax.jl 0.4.10 (MIT "Expat" licence,
// Copyright (c) 2021 Julia Computing and contributors).
#include "julia_parse_operators.h"

#include "julia_parse_blocks.h"
#include "julia_parse_imports.h"
#include "julia_parse_strings.h"

#include <limits.h>

enum {
#define JULIA_LEX_KIND(symbol, spelling, value) symbol = value,
#include "julia_lexer_kinds.inc"
#undef JULIA_LEX_KIND
    NL_DEFAULT = -1,
    EMPTY_FLAGS = 0,
    TRIVIA_FLAG = 1u << 0,
    DOTOP_FLAG = 1u << 1,
    SUFFIXED_FLAG = 1u << 2,
    INFIX_FLAG = 1u << 3,
    PREFIX_OP_FLAG = 2u << 3,
    POSTFIX_OP_FLAG = 3u << 3,
    PARENS_FLAG = 1u << 5,
};

typedef JuliaOperatorParser ParseState;
typedef JuliaKind Kind;
typedef JuliaSyntaxToken SyntaxToken;
typedef JuliaStreamPosition ParseStreamPosition;
typedef void (*ParseRule)(ParseState ps);
typedef bool (*KindPredicate)(Kind kind);

static bool KindIn(Kind k, Kind lo, Kind hi) { return k >= lo && k <= hi; }
static bool is_dotted(uint16_t flags) { return (flags & DOTOP_FLAG) != 0; }
static bool is_suffixed(uint16_t flags) { return (flags & SUFFIXED_FLAG) != 0; }
static bool is_decorated(uint16_t flags) { return is_dotted(flags) || is_suffixed(flags); }

static bool is_contextual_keyword(JuliaKind k) { return KindIn(k, JL_BEGIN_CONTEXTUAL_KEYWORDS, JL_END_CONTEXTUAL_KEYWORDS); }
static bool is_keyword(JuliaKind k) { return KindIn(k, JL_BEGIN_KEYWORDS, JL_END_KEYWORDS); }
static void parse_cond_body(ParseState ps);
static void parse_arrow_body(ParseState ps);
static void parse_arrow(ParseState ps);
static void parse_plain_comparison(ParseState ps);
static void parse_or(ParseState ps);
static void parse_and(ParseState ps);
static void parse_pipe_gt(ParseState ps);
static void parse_invalid_ops(ParseState ps);
static void parse_expr(ParseState ps);
static void parse_term(ParseState ps);
static void parse_rational(ParseState ps);
static void parse_shift(ParseState ps);

static bool is_prec_pair(JuliaKind k) { return KindIn(k, JL_BEGIN_PAIRARROW, JL_END_PAIRARROW); }
static bool is_prec_arrow(JuliaKind k) { return KindIn(k, JL_BEGIN_ARROW, JL_END_ARROW); }
static bool is_prec_lazy_or(JuliaKind k) { return KindIn(k, JL_BEGIN_LAZYOR, JL_END_LAZYOR); }
static bool is_prec_lazy_and(JuliaKind k) { return KindIn(k, JL_BEGIN_LAZYAND, JL_END_LAZYAND); }
static bool is_prec_comparison(JuliaKind k) { return KindIn(k, JL_BEGIN_COMPARISON, JL_END_COMPARISON); }
static bool is_prec_colon(JuliaKind k) { return KindIn(k, JL_BEGIN_COLON, JL_END_COLON); }
static bool is_prec_plus(JuliaKind k) { return KindIn(k, JL_BEGIN_PLUS, JL_END_PLUS); }
static bool is_prec_bitshift(JuliaKind k) { return KindIn(k, JL_BEGIN_BITSHIFTS, JL_END_BITSHIFTS); }
static bool is_prec_times(JuliaKind k) { return KindIn(k, JL_BEGIN_TIMES, JL_END_TIMES); }
static bool is_prec_rational(JuliaKind k) { return KindIn(k, JL_BEGIN_RATIONAL, JL_END_RATIONAL); }
static bool is_prec_pipe_lt(JuliaKind k) { return k == JL_LT_BAR; }
static bool is_prec_pipe_gt(JuliaKind k) { return k == JL_BAR_GT; }
static bool is_reserved_word(Kind k) { return is_keyword(k) && !is_contextual_keyword(k); }

static bool is_closing_token(ParseState ps, Kind k) {
    return k == JL_else || k == JL_elseif || k == JL_catch || k == JL_finally || k == JL_COMMA ||
           k == JL_RPAREN || k == JL_RBRACKET || k == JL_RBRACE || k == JL_SEMICOLON || k == JL_EndMarker ||
           (k == JL_end && !ps.end_symbol);
}
static bool is_block_continuation_keyword(ParseState ps, Kind k) {
    return KindIn(k, JL_BEGIN_BLOCK_CONTINUATION_KEYWORDS, JL_END_BLOCK_CONTINUATION_KEYWORDS) && !(ps.end_symbol && k == JL_end);
}
static bool is_type_operator(SyntaxToken t) {
    return (t.kind == JL_LT_COLON || t.kind == JL_GT_COLON) && !is_dotted(t.flags);
}
static bool is_both_unary_and_binary(SyntaxToken t) {
    Kind k = t.kind;
    return !is_suffixed(t.flags) &&
           (k == JL_PLUS || k == JL_MINUS || k == JL_UNICODE_STAR || k == JL_PLUS_MINUS || k == JL_MINUS_PLUS ||
            ((k == JL_DOLLAR || k == JL_AMPER || k == JL_TILDE) && !is_dotted(t.flags)));
}

static bool skip_nl(ParseState ps, int skip) { return skip == NL_DEFAULT ? ps.skip_newlines : skip != 0; }

static SyntaxToken peek_token(ParseState ps, size_t n, int skip) {
    SyntaxToken token;
    if (!julia_stream_peek(ps.stream, n, skip_nl(ps, skip), true, NULL, &token)) {
        julia_stream_parser_stuck(ps.stream);
        abort();
    }
    return token;
}

static Kind peek(ParseState ps, size_t n, int skip) { return peek_token(ps, n, skip).kind; }

static ParseStreamPosition position(ParseState ps) { return julia_stream_position(ps.stream); }

static void bump(ParseState ps, uint16_t flags, int skip) {
    julia_stream_bump(ps.stream, flags, skip_nl(ps, skip), JL_None, (StrView){0});
}

static void bump_trivia(ParseState ps, uint16_t flags, bool skip) {
    julia_stream_trivia(ps.stream, flags, skip, (StrView){0});
}

static void bump_invisible(ParseState ps, Kind kind, uint16_t flags, const char *error) {
    julia_stream_invisible(ps.stream, kind, flags, error ? sv_from_cstr(error) : (StrView){0});
}

static void emit(ParseState ps, ParseStreamPosition mark, Kind kind, uint16_t flags) {
    julia_stream_emit(ps.stream, mark, kind, flags, (StrView){0});
}

static void emit_err(ParseState ps, ParseStreamPosition mark, Kind kind, uint16_t flags, StrView error) {
    julia_stream_emit(ps.stream, mark, kind, flags, error);
}

static void diag_here(ParseState ps, const char *error, bool whitespace) {
    julia_stream_diag_here(ps.stream, whitespace, JULIA_DIAG_ERROR, sv_from_cstr(error));
}

static void reset_node(ParseState ps, ParseStreamPosition pos, Kind kind, uint16_t flags) {
    julia_buffer_reset(&ps.stream->buffer, pos, kind == JL_None ? NULL : &kind, &flags);
}

static ParseStreamPosition bump_dotsplit(ParseState ps, uint16_t flags, bool emit_dot_node) {
    SyntaxToken token = peek_token(ps, 1, NL_DEFAULT);
    if (is_dotted(token.flags)) {
        bump_trivia(ps, 0, true);
        ParseStreamPosition mark = position(ps);
        const JuliaSplitSpec spec[] = {{1, JL_DOT, TRIVIA_FLAG}, {0, token.kind, flags}};
        julia_buffer_split(&ps.stream->buffer, spec, 2);
        if (emit_dot_node) emit(ps, mark, JL_DOT, 0);
    } else {
        bump(ps, 0, NL_DEFAULT);
    }
    return position(ps);
}

static void enter_depth(ParseState ps) {
    JuliaParseStream *stream = ps.stream;
    ++stream->depth;
    if (stream->depth_exceeded || stream->depth <= JULIA_MAX_NESTING_DEPTH) return;
    ParseStreamPosition mark = position(ps);
    while (peek(ps, 1, true) != JL_EndMarker) bump(ps, 0, true);
    emit_err(ps, mark, JL_error, 0, SV_LIT("expression nested too deeply"));
    stream->depth_exceeded = true;
}

static void parse_LtoR(ParseState ps, ParseRule down, KindPredicate is_op) {
    ParseStreamPosition mark = position(ps);
    down(ps);
    while (is_op(peek(ps, 1, NL_DEFAULT))) {
        SyntaxToken token = peek_token(ps, 1, NL_DEFAULT);
        bump_dotsplit(ps, 0, false);
        down(ps);
        emit(ps, mark, is_dotted(token.flags) ? JL_dotcall : JL_call, INFIX_FLAG);
    }
}

static void parse_RtoL(ParseState ps, ParseRule down, KindPredicate is_op, ParseRule self) {
    enter_depth(ps);
    ParseStreamPosition mark = position(ps);
    down(ps);
    SyntaxToken token = peek_token(ps, 1, NL_DEFAULT);
    if (is_op(token.kind)) {
        bump_dotsplit(ps, 0, false);
        self(ps);
        emit(ps, mark, is_dotted(token.flags) ? JL_dotcall : JL_call, INFIX_FLAG);
    }
    --ps.stream->depth;
}

static void parse_subtype(ParseState ps);

static void parse_pair(ParseState ps) {
    parse_RtoL(ps, julia_parse_conditional, is_prec_pair, parse_pair);
}

static bool is_assignment_operator(Kind kind) {
    return KindIn(kind, JL_BEGIN_ASSIGNMENTS, JL_END_ASSIGNMENTS);
}

static bool parse_comma_tuple(ParseState ps, bool emit_tuple) {
    ParseStreamPosition mark = position(ps);
    bool saw_comma = false;
    parse_pair(ps);
    while (peek(ps, 1, NL_DEFAULT) == JL_COMMA) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        saw_comma = true;
        SyntaxToken next = peek_token(ps, 1, NL_DEFAULT);
        // Allow a trailing comma before an undecorated assignment.
        if (next.kind != JL_EQ || is_decorated(next.flags)) parse_pair(ps);
    }
    if (emit_tuple && saw_comma) emit(ps, mark, JL_tuple, EMPTY_FLAGS);
    return saw_comma;
}

static void parse_tuple(ParseState ps) { parse_comma_tuple(ps, true); }

static void parse_assignment(ParseState ps, ParseRule operand);

static void parse_assignment_tail(ParseState ps, ParseStreamPosition mark, ParseRule operand) {
    SyntaxToken token = peek_token(ps, 1, NL_DEFAULT);
    Kind kind = token.kind;
    if (!is_assignment_operator(kind)) return;
    if (kind == JL_TILDE) {
        // A tightly bound unary tilde starts a separate space-sensitive operand.
        if (ps.space_sensitive && token.preceding_whitespace &&
            !peek_token(ps, 2, NL_DEFAULT).preceding_whitespace) return;
        bump_dotsplit(ps, EMPTY_FLAGS, false);
        bump_trivia(ps, EMPTY_FLAGS, true);
        parse_assignment(ps, operand);
        emit(ps, mark, is_dotted(token.flags) ? JL_dotcall : JL_call, INFIX_FLAG);
    } else {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        bump_trivia(ps, EMPTY_FLAGS, true);
        parse_assignment(ps, operand);
        emit(ps, mark, kind, token.flags);
    }
}

static void parse_assignment(ParseState ps, ParseRule operand) {
    enter_depth(ps);
    ParseStreamPosition mark = position(ps);
    operand(ps);
    parse_assignment_tail(ps, mark, operand);
    --ps.stream->depth;
}

void julia_parse_assignment(ParseState ps) { parse_assignment(ps, parse_tuple); }

void julia_parse_assignment_no_comma(ParseState ps) {
    Kind first = peek(ps, 1, NL_DEFAULT);
    Kind next = peek(ps, 2, NL_DEFAULT);
    if ((KindIn(first, JL_BEGIN_LITERAL, JL_END_LITERAL) || first == JL_Identifier) &&
        (next == JL_COMMA || next == JL_RPAREN || next == JL_RBRACE || next == JL_RBRACKET)) {
        bump(ps, EMPTY_FLAGS, NL_DEFAULT);
    } else {
        parse_assignment(ps, parse_pair);
    }
}

bool julia_parse_declaration_vars(ParseState ps) {
    ParseStreamPosition mark = position(ps);
    bool saw_comma = parse_comma_tuple(ps, false);
    SyntaxToken token = peek_token(ps, 1, NL_DEFAULT);
    if (is_assignment_operator(token.kind)) {
        if (saw_comma) emit(ps, mark, JL_tuple, EMPTY_FLAGS);
        parse_assignment_tail(ps, mark, parse_tuple);
    }
    return token.kind == JL_EQ && !is_dotted(token.flags);
}

static void parse_cond_body(ParseState ps) {
    ParseStreamPosition mark = position(ps);
    parse_arrow(ps);
    SyntaxToken t = peek_token(ps, 1, NL_DEFAULT);
    if (t.kind != JL_QUESTION) return;
    if (!t.preceding_whitespace)
        bump_invisible(ps, JL_error, TRIVIA_FLAG, "space required before `?` operator");
    bump(ps, TRIVIA_FLAG, NL_DEFAULT);  // ?
    t = peek_token(ps, 1, NL_DEFAULT);
    if (!t.preceding_whitespace)
        bump_invisible(ps, JL_error, TRIVIA_FLAG, "space required after `?` operator");
    {
        ParseState ps2 = ps;
        ps2.range_colon_enabled = false;
        julia_parse_assignment_no_comma(ps2);
    }
    t = peek_token(ps, 1, NL_DEFAULT);
    if (!t.preceding_whitespace)
        bump_invisible(ps, JL_error, TRIVIA_FLAG, "space required before `:` in `?` expression");
    if (t.kind == JL_COLON) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    } else {
        bump_invisible(ps, JL_error, TRIVIA_FLAG, "`:` expected in `?` expression");
    }
    t = peek_token(ps, 1, 1);
    if (!t.preceding_whitespace)
        bump_invisible(ps, JL_error, TRIVIA_FLAG, "space required after `:` in `?` expression");
    if (is_block_continuation_keyword(ps, t.kind)) {
        Str message = str_printf("unexpected `%s`", julia_kind_name(t.kind));
        julia_stream_invisible(ps.stream, JL_error, TRIVIA_FLAG, str_view(&message));
        str_free(&message);
        emit(ps, mark, JL_if, EMPTY_FLAGS);
        return;
    }
    julia_parse_assignment_no_comma(ps);
    emit(ps, mark, JL_QUESTION, EMPTY_FLAGS);
}

void julia_parse_conditional(ParseState ps) {
    enter_depth(ps);
    parse_cond_body(ps);
    --ps.stream->depth;
}

static void parse_arrow_body(ParseState ps) {
    ParseStreamPosition mark = position(ps);
    parse_or(ps);
    SyntaxToken t = peek_token(ps, 1, NL_DEFAULT);
    Kind k = t.kind;
    if (is_prec_arrow(k)) {
        if (t.kind == JL_MINUS_MINUS_GT && !is_decorated(t.flags)) {
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            parse_arrow(ps);
            emit(ps, mark, k, t.flags);
        } else {
            bump_dotsplit(ps, EMPTY_FLAGS, false);
            parse_arrow(ps);
            emit(ps, mark, is_dotted(t.flags) ? JL_dotcall : JL_call, INFIX_FLAG);
        }
    }
}

static void parse_arrow(ParseState ps) {
    enter_depth(ps);
    parse_arrow_body(ps);
    --ps.stream->depth;
}

static void parse_lazy_cond(ParseState ps, ParseRule down, KindPredicate is_op, ParseRule self) {
    enter_depth(ps);
    ParseStreamPosition mark = position(ps);
    down(ps);
    SyntaxToken token = peek_token(ps, 1, NL_DEFAULT);
    if (is_op(token.kind)) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        self(ps);
        emit(ps, mark, token.kind, token.flags);
        if (is_dotted(token.flags) && (ps.stream->version_major < 1 ||
            (ps.stream->version_major == 1 && ps.stream->version_minor < 7))) {
            Str msg = str_printf("dotted operators `.||` and `.&&` not supported in Julia version %d.%d < 1.7",
                                 ps.stream->version_major, ps.stream->version_minor);
            emit_err(ps, mark, JL_error, EMPTY_FLAGS, str_view(&msg));
            str_free(&msg);
        }
    }
    --ps.stream->depth;
}

static void parse_plain_comparison(ParseState ps) { julia_parse_comparison(ps, false); }

static void parse_or(ParseState ps) { parse_lazy_cond(ps, parse_and, is_prec_lazy_or, parse_or); }

static void parse_and(ParseState ps) {
    parse_lazy_cond(ps, parse_plain_comparison, is_prec_lazy_and, parse_and);
}

void julia_parse_comparison(ParseState ps, bool subtype_comparison) {
    ParseStreamPosition mark = position(ps);
    if (subtype_comparison && is_reserved_word(peek(ps, 1, NL_DEFAULT))) {
        // Recovery
        const char *name = julia_kind_name(peek(ps, 1, NL_DEFAULT));
        bump(ps, EMPTY_FLAGS, NL_DEFAULT);
        Str message = str_printf("Invalid type name `%s`", name);
        emit_err(ps, mark, JL_error, EMPTY_FLAGS, str_view(&message));
        str_free(&message);
    } else {
        julia_parse_pipe_lt(ps);
    }
    int n_comparisons = 0;
    ParseStreamPosition op_pos = ((ParseStreamPosition){0, 0});
    bool op_dotted = false;
    SyntaxToken initial_tok = peek_token(ps, 1, NL_DEFAULT);
    while (true) {
        SyntaxToken t = peek_token(ps, 1, NL_DEFAULT);
        if (!is_prec_comparison(t.kind)) break;
        n_comparisons += 1;
        op_dotted = is_dotted(t.flags);
        op_pos = bump_dotsplit(ps, EMPTY_FLAGS, true);
        julia_parse_pipe_lt(ps);
    }
    if (n_comparisons == 1) {
        if (is_type_operator(initial_tok)) {
            reset_node(ps, op_pos, JL_None, TRIVIA_FLAG);
            emit(ps, mark, initial_tok.kind, EMPTY_FLAGS);
        } else {
            if (op_dotted) reset_node(ps, op_pos, JL_TOMBSTONE, TRIVIA_FLAG);
            emit(ps, mark, is_dotted(initial_tok.flags) ? JL_dotcall : JL_call, INFIX_FLAG);
        }
    } else if (n_comparisons > 1) {
        emit(ps, mark, JL_comparison, EMPTY_FLAGS);
    }
}

void julia_parse_pipe_lt(ParseState ps) {
    parse_RtoL(ps, parse_pipe_gt, is_prec_pipe_lt, julia_parse_pipe_lt);
}

static void parse_pipe_gt(ParseState ps) {
    parse_LtoR(ps, julia_parse_range, is_prec_pipe_gt);
}

void julia_parse_range(ParseState ps) {
    ParseStreamPosition mark = position(ps);
    parse_invalid_ops(ps);
    SyntaxToken initial_tok = peek_token(ps, 1, NL_DEFAULT);
    Kind initial_kind = initial_tok.kind;
    if (initial_kind != JL_COLON && is_prec_colon(initial_kind)) {
        bump_dotsplit(ps, EMPTY_FLAGS, false);
        parse_invalid_ops(ps);
        emit(ps, mark, is_dotted(initial_tok.flags) ? JL_dotcall : JL_call, INFIX_FLAG);
    } else if (initial_kind == JL_COLON && ps.range_colon_enabled) {
        int n_colons = 0;
        while (peek(ps, 1, NL_DEFAULT) == JL_COLON) {
            if (ps.space_sensitive && peek_token(ps, 1, NL_DEFAULT).preceding_whitespace &&
                !peek_token(ps, 2, NL_DEFAULT).preceding_whitespace) {
                // Tricky cases in space sensitive mode
                break;
            }
            SyntaxToken t2 = peek_token(ps, 2, NL_DEFAULT);
            if ((t2.kind == JL_LT || t2.kind == JL_GT) && !t2.preceding_whitespace) {
                // Error heuristic: `:>` or `:<`
                bump_trivia(ps, EMPTY_FLAGS, false);
                ParseStreamPosition emark = position(ps);
                bump(ps, EMPTY_FLAGS, NL_DEFAULT);  // K":"
                const char *ks = julia_kind_name(peek(ps, 1, NL_DEFAULT));
                bump(ps, EMPTY_FLAGS, NL_DEFAULT);  // K"<" or K">"
                Str message = str_printf("Invalid `:%s` found, maybe replace with `%s:`", ks, ks);
                emit_err(ps, emark, JL_error, EMPTY_FLAGS, str_view(&message));
                str_free(&message);
                parse_invalid_ops(ps);
                emit(ps, mark, JL_call, INFIX_FLAG);
                break;
            }
            n_colons += 1;
            bump(ps, n_colons == 1 ? EMPTY_FLAGS : TRIVIA_FLAG, NL_DEFAULT);
            bool had_newline = peek(ps, 1, NL_DEFAULT) == JL_NewlineWs;
            SyntaxToken t = peek_token(ps, 1, NL_DEFAULT);
            if (is_closing_token(ps, t.kind)) {
                bump_invisible(ps, JL_error, EMPTY_FLAGS, "missing last argument in range expression");
                emit(ps, mark, JL_call, INFIX_FLAG);
                diag_here(ps, "found unexpected closing token", false);
                return;
            }
            if (had_newline) {
                // Error message for people coming from python
                diag_here(ps, "line break after `:` in range expression", true);
                bump_invisible(ps, JL_error, EMPTY_FLAGS, NULL);
                emit(ps, mark, JL_call, INFIX_FLAG);
                return;
            }
            parse_invalid_ops(ps);
            if (n_colons == 2) {
                emit(ps, mark, JL_call, INFIX_FLAG);
                n_colons = 0;
            }
        }
        if (n_colons > 0) emit(ps, mark, JL_call, INFIX_FLAG);
    }

    if (peek(ps, 1, NL_DEFAULT) == JL_ELLIPSIS) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        emit(ps, mark, JL_ELLIPSIS, EMPTY_FLAGS);
    }
}

static void parse_invalid_ops(ParseState ps) {
    ParseStreamPosition mark = position(ps);
    parse_expr(ps);
    while (true) {
        SyntaxToken t = peek_token(ps, 1, NL_DEFAULT);
        if (!(t.kind == JL_ErrorInvalidOperator || t.kind == JL_ErrorDoubleStar)) break;
        bump_trivia(ps, EMPTY_FLAGS, true);
        bump_dotsplit(ps, EMPTY_FLAGS, false);
        parse_expr(ps);
        emit(ps, mark, is_dotted(t.flags) ? JL_dotcall : JL_call, INFIX_FLAG);
    }
}

// parse left to right chains of a given binary operator
static void parse_chain(ParseState ps, ParseRule down, Kind op_kind) {
    while (true) {
        SyntaxToken t = peek_token(ps, 1, NL_DEFAULT);
        if (!(t.kind == op_kind && !is_decorated(t.flags))) break;
        if (ps.space_sensitive && t.preceding_whitespace && is_both_unary_and_binary(t) &&
            !peek_token(ps, 2, NL_DEFAULT).preceding_whitespace) {
            break;
        }
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        down(ps);
    }
}

// Parse left to right, combining any of `chain_ops` into one call
static void parse_with_chains(ParseState ps, ParseRule down, KindPredicate is_op, KindPredicate is_chain_op) {
    ParseStreamPosition mark = position(ps);
    down(ps);
    while (true) {
        SyntaxToken t = peek_token(ps, 1, NL_DEFAULT);
        if (!is_op(t.kind)) break;
        if (ps.space_sensitive && t.preceding_whitespace && is_both_unary_and_binary(t) &&
            !peek_token(ps, 2, NL_DEFAULT).preceding_whitespace) {
            // The following is two elements of a hcat
            break;
        }
        bump_dotsplit(ps, EMPTY_FLAGS, false);
        down(ps);
        if (is_chain_op(t.kind) && !is_decorated(t.flags)) parse_chain(ps, down, t.kind);
        emit(ps, mark, is_dotted(t.flags) ? JL_dotcall : JL_call, INFIX_FLAG);
    }
}

static bool is_plus_chain(Kind k) { return k == JL_PLUS || k == JL_PLUS_PLUS; }
static bool is_times_chain(Kind k) { return k == JL_STAR; }

static void parse_expr(ParseState ps) {
    parse_with_chains(ps, parse_term, is_prec_plus, is_plus_chain);
}

static void parse_term(ParseState ps) {
    parse_with_chains(ps, parse_rational, is_prec_times, is_times_chain);
}

static void parse_rational(ParseState ps) {
    parse_LtoR(ps, parse_shift, is_prec_rational);
}

static void parse_shift(ParseState ps) {
    parse_LtoR(ps, parse_subtype, is_prec_bitshift);
}


static void parse_reserved(ParseState ps);

static bool is_initial_reserved(ParseState ps, Kind kind);

static bool starts_reserved_word(ParseState ps) {
    Kind kind = peek(ps, 1, NL_DEFAULT);
    if (is_initial_reserved(ps, kind)) return true;
    if (!is_contextual_keyword(kind)) return false;
    Kind next = peek(ps, 2, false);
    return (kind == JL_mutable && next == JL_struct) ||
        ((kind == JL_abstract || kind == JL_primitive) && next == JL_type);
}

void julia_parse_call(ParseState ps) {
    if (starts_reserved_word(ps)) {
        parse_reserved(ps);
    } else {
        ParseStreamPosition mark = position(ps);
        julia_parse_unary_prefix(ps);
        julia_parse_call_chain(ps, mark, false);
    }
}

static bool is_power(Kind kind) { return KindIn(kind, JL_BEGIN_POWER, JL_END_POWER); }

static bool is_number(Kind kind) { return KindIn(kind, JL_Integer, JL_Float32); }

static bool is_radical(Kind kind) {
    return kind == JL_SQUARE_ROOT || kind == JL_CUBE_ROOT || kind == JL_FOURTH_ROOT;
}

static bool is_syntactic_unary(Kind kind) {
    return kind == JL_DOLLAR || kind == JL_AMPER || kind == JL_DOUBLE_COLON;
}

static bool is_block_form(Kind kind) {
    switch (kind) {
    case JL_block: case JL_quote: case JL_if: case JL_for: case JL_while: case JL_let: case JL_function:
    case JL_macro: case JL_abstract: case JL_primitive: case JL_struct: case JL_try: case JL_module:
        return true;
    default:
        return false;
    }
}

static bool is_initial_reserved(ParseState ps, Kind kind) {
    switch (kind) {
    case JL_begin: return !ps.end_symbol;
    case JL_while: case JL_if: case JL_for: case JL_try: case JL_return: case JL_break: case JL_continue:
    case JL_function: case JL_macro: case JL_quote: case JL_let: case JL_local: case JL_global:
    case JL_const: case JL_do: case JL_struct: case JL_module: case JL_baremodule: case JL_using:
    case JL_import: case JL_export:
        return true;
    default:
        return false;
    }
}

void julia_parse_where_chain(ParseState ps, ParseStreamPosition mark) {
    ps.where_enabled = false;
    while (peek(ps, 1, NL_DEFAULT) == JL_where) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        bump_trivia(ps, EMPTY_FLAGS, true);
        if (peek(ps, 1, NL_DEFAULT) == JL_LBRACE) {
            ParseStreamPosition open = position(ps);
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            julia_parse_braces_contents(ps, open);
        } else {
            julia_parse_comparison(ps, false);
        }
        emit(ps, mark, JL_where, EMPTY_FLAGS);
    }
}

static void parse_where(ParseState ps, ParseRule operand_rule) {
    ParseStreamPosition mark = position(ps);
    operand_rule(ps);
    if (ps.where_enabled && peek(ps, 1, NL_DEFAULT) == JL_where) julia_parse_where_chain(ps, mark);
}

static void parse_unary(ParseState ps);
static void parse_factor(ParseState ps);
static void parse_factor_tail(ParseState ps, ParseStreamPosition mark);

static void parse_juxtapose(ParseState ps) {
    ParseStreamPosition mark = position(ps);
    parse_unary(ps);
    bool juxtaposed = false;
    for (;;) {
        SyntaxToken next = peek_token(ps, 1, NL_DEFAULT);
        JuliaParseBuffer *buffer = &ps.stream->buffer;
        JuliaStreamPosition previous = julia_buffer_behind_pos(buffer, true, true);
        Kind before = julia_buffer_behind(buffer, previous).kind;
        Kind after = next.kind;
        if (next.preceding_whitespace || is_closing_token(ps, after)) break;
        if (KindIn(after, JL_BEGIN_OPS, JL_END_OPS) && !is_radical(after)) break;
        if (!is_number(before) &&
            (is_number(after) || after == JL_AT || is_block_form(before) ||
             is_syntactic_unary(before) || is_initial_reserved(ps, before))) break;

        if (before == JL_string || after == JL_QUOTE || after == JL_TRIPLE_QUOTE) {
            bump_invisible(ps, JL_error, TRIVIA_FLAG, "cannot juxtapose string literal");
        } else if (is_initial_reserved(ps, after)) {
            break;
        }

        if (is_radical(after)) parse_unary(ps);
        else parse_factor(ps);
        juxtaposed = true;
    }
    if (juxtaposed) emit(ps, mark, JL_juxtapose, EMPTY_FLAGS);
}

static void parse_subtype(ParseState ps) {
    enter_depth(ps);
    SyntaxToken token = peek_token(ps, 1, NL_DEFAULT);
    if (is_type_operator(token)) {
        Kind next = peek(ps, 2, NL_DEFAULT);
        if (is_closing_token(ps, next) || next == JL_NewlineWs || next == JL_EQ) {
            bump(ps, EMPTY_FLAGS, NL_DEFAULT);
        } else if (next == JL_LBRACE || next == JL_LPAREN) {
            parse_where(ps, parse_juxtapose);
        } else {
            ParseStreamPosition mark = position(ps);
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            parse_subtype(ps);
            emit(ps, mark, token.kind, PREFIX_OP_FLAG);
        }
    } else {
        parse_where(ps, parse_juxtapose);
    }
    --ps.stream->depth;
}

static void parse_factor_after(ParseState ps) {
    parse_RtoL(ps, parse_juxtapose, is_power, parse_factor_after);
}

static void parse_factor_tail(ParseState ps, ParseStreamPosition mark) {
    while (peek(ps, 1, NL_DEFAULT) == JL_DOUBLE_COLON) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        parse_where(ps, julia_parse_call);
        emit(ps, mark, JL_DOUBLE_COLON, INFIX_FLAG);
    }
    if (peek(ps, 1, NL_DEFAULT) == JL_FUNCTION_ARROW) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        julia_parse_assignment_no_comma(ps);
        emit(ps, mark, JL_FUNCTION_ARROW, EMPTY_FLAGS);
    }
    SyntaxToken token = peek_token(ps, 1, NL_DEFAULT);
    if (is_power(token.kind)) {
        bump_dotsplit(ps, EMPTY_FLAGS, false);
        parse_factor_after(ps);
        emit(ps, mark, is_dotted(token.flags) ? JL_dotcall : JL_call, INFIX_FLAG);
    }
}

static void parse_factor(ParseState ps) {
    ParseStreamPosition mark = position(ps);
    julia_parse_call(ps);
    parse_factor_tail(ps, mark);
}

void julia_parse_unary_prefix(ParseState ps) {
    enter_depth(ps);
    ParseStreamPosition mark = position(ps);
    SyntaxToken token = peek_token(ps, 1, NL_DEFAULT);
    Kind kind = token.kind;
    if (is_syntactic_unary(kind) && !is_dotted(token.flags)) {
        Kind next = peek(ps, 2, NL_DEFAULT);
        if ((kind == JL_AMPER || kind == JL_DOLLAR) && (is_closing_token(ps, next) || next == JL_NewlineWs)) {
            bump(ps, EMPTY_FLAGS, NL_DEFAULT);
        } else {
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            if (kind == JL_AMPER || kind == JL_DOUBLE_COLON) parse_where(ps, julia_parse_call);
            else julia_parse_unary_prefix(ps);
            emit(ps, mark, kind, kind == JL_DOUBLE_COLON ? PREFIX_OP_FLAG : EMPTY_FLAGS);
        }
    } else {
        julia_parse_atom(ps, true);
    }
    --ps.stream->depth;
}

static bool is_unary_operator(SyntaxToken token) {
    if (is_suffixed(token.flags)) return false;
    switch (token.kind) {
    case JL_PLUS: case JL_MINUS: case JL_BANG: case JL_TILDE: case JL_NOT: case JL_SQUARE_ROOT:
    case JL_CUBE_ROOT: case JL_FOURTH_ROOT: case JL_UNICODE_STAR: case JL_PLUS_MINUS: case JL_MINUS_PLUS:
        return true;
    default:
        return is_type_operator(token);
    }
}

static bool is_syntactic_operator(Kind kind) {
    return kind == JL_AMPER_AMPER || kind == JL_BAR_BAR || kind == JL_DOT || kind == JL_ELLIPSIS ||
        kind == JL_FUNCTION_ARROW || (is_assignment_operator(kind) && kind != JL_TILDE);
}

static bool initial_unary(SyntaxToken token) {
    Kind kind = token.kind;
    if (!KindIn(kind, JL_BEGIN_OPS, JL_END_OPS)) return false;
    if (is_syntactic_unary(kind) && !is_dotted(token.flags)) return false;
    if (is_assignment_operator(kind) && kind != JL_TILDE) return false;
    switch (kind) {
    case JL_in: case JL_isa: case JL_where: case JL_COLON: case JL_PRIME: case JL_DOT_PRIME:
    case JL_AMPER_AMPER: case JL_BAR_BAR: case JL_DOT: case JL_ELLIPSIS: case JL_FUNCTION_ARROW:
        return false;
    default:
        return true;
    }
}

typedef enum UnaryParens { UNARY_GROUP, UNARY_BLOCK, UNARY_ARGLIST } UnaryParens;

typedef struct UnaryBracketContext {
    bool initial_semi;
    UnaryParens form;
} UnaryBracketContext;

static bool classify_unary_brackets(void *context, JuliaBracketFacts facts) {
    UnaryBracketContext *unary = context;
    bool call = facts.had_commas || facts.had_splat ||
        (unary->initial_semi && (facts.expressions > 0 || facts.semicolons == 1)) ||
        (!facts.semicolons && !facts.expressions);
    unary->form = call ? UNARY_ARGLIST : facts.semicolons ? UNARY_BLOCK : UNARY_GROUP;
    return call;
}

static void parse_unary_parens(ParseState ps, ParseStreamPosition mark, SyntaxToken op, bool spaced) {
    ParseStreamPosition op_pos = bump_dotsplit(ps, EMPTY_FLAGS, true);
    ParseStreamPosition ws_start = {0}, ws_node = {0}, ws_end = {0};
    if (spaced) {
        ws_start = position(ps);
        bump_trivia(ps, EMPTY_FLAGS, true);
        ws_node = julia_stream_emit(ps.stream, ws_start, JL_TOMBSTONE, EMPTY_FLAGS, (StrView){0});
        ws_end = position(ps);
    }

    ParseStreamPosition open = position(ps);
    bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    UnaryBracketContext unary = {.initial_semi = peek(ps, 1, true) == JL_SEMICOLON};
    julia_parse_brackets(ps, JL_RPAREN, true, classify_unary_brackets, &unary);
    if (unary.form == UNARY_ARGLIST) {
        if (spaced) {
            const JuliaKind kind = JL_error;
            julia_buffer_reset(&ps.stream->buffer, ws_node, &kind, NULL);
            JuliaByteRange range = julia_buffer_diagnostic_marks(&ps.stream->buffer, ws_start.token_index,
                                                                ws_end.token_index, false);
            julia_stream_diag(ps.stream, range, JULIA_DIAG_ERROR,
                              SV_LIT("whitespace not allowed between prefix function call and argument list"));
        }
        if (is_type_operator(op)) {
            emit(ps, mark, op.kind, EMPTY_FLAGS);
            reset_node(ps, op_pos, JL_None, TRIVIA_FLAG);
        } else {
            emit(ps, mark, JL_call, EMPTY_FLAGS);
        }
        julia_parse_call_chain(ps, mark, false);
        parse_factor_tail(ps, mark);
        return;
    }

    if (unary.form == UNARY_BLOCK) emit(ps, open, JL_block, PARENS_FLAG);
    else emit(ps, open, JL_parens, EMPTY_FLAGS);
    julia_parse_call_chain(ps, open, false);
    parse_factor_tail(ps, open);
    if (is_type_operator(op)) {
        emit(ps, mark, op.kind, PREFIX_OP_FLAG);
        reset_node(ps, op_pos, JL_None, TRIVIA_FLAG);
    } else if (is_dotted(op.flags)) {
        emit(ps, mark, JL_dotcall, PREFIX_OP_FLAG);
        const JuliaKind kind = JL_TOMBSTONE;
        julia_buffer_reset(&ps.stream->buffer, op_pos, &kind, NULL);
    } else {
        emit(ps, mark, JL_call, PREFIX_OP_FLAG);
    }
}

static bool parse_signed_literal(ParseState ps, ParseStreamPosition mark, SyntaxToken op, SyntaxToken number) {
    if ((op.kind != JL_MINUS && op.kind != JL_PLUS) || is_decorated(op.flags) || number.preceding_whitespace)
        return false;
    bool decimal = number.kind == JL_Integer || number.kind == JL_Float || number.kind == JL_Float32;
    bool unsigned_base = number.kind == JL_BinInt || number.kind == JL_HexInt || number.kind == JL_OctInt;
    if (!decimal && !(op.kind == JL_PLUS && unsigned_base)) return false;

    Kind next = peek(ps, 3, NL_DEFAULT);
    if (is_power(next) || next == JL_LBRACKET || next == JL_LBRACE) {
        bump(ps, EMPTY_FLAGS, NL_DEFAULT);
        parse_factor(ps);
        emit(ps, mark, JL_call, PREFIX_OP_FLAG);
    } else {
        julia_buffer_glue(&ps.stream->buffer, number.kind, EMPTY_FLAGS);
        parse_factor_tail(ps, mark);
    }
    return true;
}

static void parse_unary_body(ParseState ps) {
    ParseStreamPosition mark = position(ps);
    bump_trivia(ps, EMPTY_FLAGS, true);
    SyntaxToken op = peek_token(ps, 1, NL_DEFAULT);
    if (!initial_unary(op)) {
        parse_factor(ps);
        return;
    }
    SyntaxToken next = peek_token(ps, 2, NL_DEFAULT);
    if (parse_signed_literal(ps, mark, op, next)) return;
    if (is_closing_token(ps, next.kind) || next.kind == JL_NewlineWs || next.kind == JL_EQ) {
        julia_parse_atom(ps, true);
    } else if (next.kind == JL_LBRACE || (!is_unary_operator(op) && next.kind == JL_LPAREN)) {
        parse_factor(ps);
    } else if (next.kind == JL_LPAREN) {
        parse_unary_parens(ps, mark, op, next.preceding_whitespace);
    } else {
        ParseStreamPosition op_pos;
        if (is_unary_operator(op)) {
            op_pos = bump_dotsplit(ps, EMPTY_FLAGS, false);
        } else {
            bump_dotsplit(ps, EMPTY_FLAGS, true);
            // JuliaSyntax 1.0.2 suppresses the lexer diagnostic for these tokens here.
            if (op.kind == JL_ErrorInvalidOperator || op.kind == JL_ErrorDoubleStar)
                julia_stream_note_remap(ps.stream, ps.stream->buffer.tokens.len);
            op_pos = julia_stream_emit(ps.stream, mark, JL_error, EMPTY_FLAGS, SV_LIT("not a unary operator"));
        }
        parse_unary(ps);
        if (is_type_operator(op)) {
            reset_node(ps, op_pos, JL_None, TRIVIA_FLAG);
            emit(ps, mark, op.kind, PREFIX_OP_FLAG);
        } else {
            emit(ps, mark, is_dotted(op.flags) ? JL_dotcall : JL_call, PREFIX_OP_FLAG);
        }
    }
}

static void parse_unary(ParseState ps) {
    enter_depth(ps);
    parse_unary_body(ps);
    --ps.stream->depth;
}

static void bracket_pipe(void *context, bool force_space_sensitive) {
    ParseState parser = *(const ParseState *)context;
    if (force_space_sensitive) {
        parser.space_sensitive = true;
        parser.skip_newlines = false;
    }
    julia_parse_pipe_lt(parser);
}

static void block_range(void *context) { julia_parse_range(*(const ParseState *)context); }
static void block_expression(void *context) { julia_parse_assignment(*(const ParseState *)context); }
static void block_assignment(void *context) { julia_parse_assignment_no_comma(*(const ParseState *)context); }
static void block_reserved(void *context) { parse_reserved(*(const ParseState *)context); }

static void bracket_condition(void *context) {
    julia_parse_conditional(*(const ParseState *)context);
}

static JuliaBlockParser expression_blocks(ParseState *ps) {
    return (JuliaBlockParser){
        .stream = ps->stream,
        .context = ps,
        .skip_newlines = ps->skip_newlines,
        .end_symbol = ps->end_symbol,
        .for_generator = ps->for_generator,
        .parse_condition = bracket_condition,
        .parse_range = block_range,
        .parse_expression = block_expression,
        .parse_assignment = block_assignment,
        .parse_reserved = block_reserved,
        .parse_pipe = bracket_pipe,
    };
}

static void close_bracket(ParseState ps, Kind closer) {
    const JuliaBlockParser blocks = expression_blocks(&ps);
    julia_parse_close(&blocks, closer, NULL);
}

static bool same_position(ParseStreamPosition a, ParseStreamPosition b) {
    return a.token_index == b.token_index && a.range_index == b.range_index;
}

static void save_parameter_range(ParseState ps, ParseStreamPosition start) {
    ParseStreamPosition end = julia_stream_emit(ps.stream, start, JL_TOMBSTONE, EMPTY_FLAGS, (StrView){0});
    array_push(&ps.stream->bracket_parameters, end);
}

// JuliaSyntax 1.0.2 stops after a generator in some bracket lists where
// 0.4.10 parses more items. Preserve the 0.4.10 tree and the 1.0.2 diagnostic.
void julia_parse_brackets(ParseState ps, Kind closer, bool generator_is_last,
                          JuliaBracketClassifier classify, void *context) {
    ps.range_colon_enabled = true;
    ps.space_sensitive = false;
    ps.where_enabled = true;
    ps.skip_newlines = true;
    const JuliaBlockParser blocks = expression_blocks(&ps);
    JuliaParseStream *stream = ps.stream;
    size_t param_base = stream->bracket_parameters.len;
    JuliaBracketFacts facts = {0};
    ParseStreamPosition param_start = {0}, gen_stop = {0};
    size_t gen_ndiag = 0;
    bool have_gen_stop = false;
    for (;;) {
        Kind kind = peek(ps, 1, true);
        if (kind == closer) break;
        if (kind == JL_SEMICOLON) {
            if (facts.semicolons) save_parameter_range(ps, param_start);
            ++facts.semicolons;
            param_start = position(ps);
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            bump_trivia(ps, EMPTY_FLAGS, true);
        } else if (is_closing_token(ps, kind)) {
            break;
        } else {
            ParseStreamPosition mark = position(ps);
            julia_parse_assignment_no_comma(ps);
            if (++facts.expressions == 1) {
                JuliaStreamPosition previous = julia_buffer_behind_pos(&stream->buffer, true, true);
                facts.had_splat = julia_buffer_behind(&stream->buffer, previous).kind == JL_ELLIPSIS;
            }
            kind = peek(ps, 1, true);
            if (kind == JL_COMMA) {
                facts.had_commas = true;
                bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            } else if (kind == JL_SEMICOLON || kind == closer) {
                continue;
            } else if (kind == JL_for) {
                julia_parse_generator(&blocks, mark);
                Kind next = peek(ps, 1, true);
                bool stops = next != closer && (generator_is_last || (next != JL_COMMA && next != JL_SEMICOLON));
                if (stops && !have_gen_stop) {
                    have_gen_stop = true;
                    gen_stop = position(ps);
                    gen_ndiag = stream->diagnostics.len;
                }
            } else {
                break;
            }
        }
    }

    if (facts.semicolons && !same_position(position(ps), param_start)) save_parameter_range(ps, param_start);
    if (classify(context, facts)) {
        for (size_t i = param_base; i < stream->bracket_parameters.len; ++i) {
            const JuliaKind kind = JL_parameters;
            julia_buffer_reset(&stream->buffer, stream->bracket_parameters.items[i], &kind, NULL);
        }
    }
    stream->bracket_parameters.len = param_base;
    julia_parse_close(&blocks, closer, " or `,`");
    if (have_gen_stop && !stream->depth_exceeded) {
        julia_diagnostics_truncate(&stream->diagnostics, gen_ndiag);
        JuliaByteRange bytes = julia_buffer_diagnostic_marks(&stream->buffer, gen_stop.token_index,
                                                             gen_stop.token_index, false);
        Str message = str_printf("Expected `%s` or `,`", julia_kind_name(closer));
        julia_stream_diag(stream, bytes, JULIA_DIAG_ERROR, str_view(&message));
        str_free(&message);
    }
}

typedef enum ArrayOrder { ARRAY_UNKNOWN, ARRAY_ROW_MAJOR, ARRAY_COLUMN_MAJOR } ArrayOrder;

typedef struct ArraySeparator {
    int dimension, binding_power;
} ArraySeparator;

static uint16_t dimension_flags(int dimension) {
    return (uint16_t)((uint32_t)dimension << 8);
}

static void require_version(ParseState ps, int major, int minor, ParseStreamPosition mark, const char *feature) {
    int current_major = ps.stream->version_major;
    int current_minor = ps.stream->version_minor;
    if (current_major > major || (current_major == major && current_minor >= minor)) return;
    Str message = str_printf("%s not supported in Julia version %d.%d < %d.%d", feature,
                             current_major, current_minor, major, minor);
    emit_err(ps, mark, JL_error, EMPTY_FLAGS, str_view(&message));
    str_free(&message);
}

static ArraySeparator array_separator(ParseState ps, ArrayOrder *order) {
    StrView mismatch = SV_LIT("cannot mix space and ;; separators in an array expression, except to wrap a line");
    const ArraySeparator none = {INT_MIN, INT_MIN};
    ParseStreamPosition mark = position(ps);
    if (peek(ps, 1, true) == JL_SEMICOLON) {
        // Newlines adjacent to semicolon separators are insignificant.
        bump_trivia(ps, EMPTY_FLAGS, true);
        int semicolons = 1;
        for (;;) {
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            SyntaxToken next = peek_token(ps, 1, NL_DEFAULT);
            if (next.kind != JL_SEMICOLON) break;
            if (next.preceding_whitespace)
                julia_stream_trivia(ps.stream, TRIVIA_FLAG, false, SV_LIT("whitespace is not allowed here"));
            ++semicolons;
        }
        bool newline = peek(ps, 1, NL_DEFAULT) == JL_NewlineWs;
        bump_trivia(ps, EMPTY_FLAGS, true);
        if (semicolons == 2) {
            if (*order == ARRAY_ROW_MAJOR) {
                if (newline) return (ArraySeparator){2, 0};
                emit_err(ps, mark, JL_error, TRIVIA_FLAG, mismatch);
            } else {
                *order = ARRAY_COLUMN_MAJOR;
            }
        }
        return (ArraySeparator){semicolons, -semicolons};
    }
    SyntaxToken next = peek_token(ps, 1, NL_DEFAULT);
    if (next.kind == JL_NewlineWs) {
        bump_trivia(ps, EMPTY_FLAGS, true);
        return peek(ps, 1, NL_DEFAULT) == JL_RBRACKET ? none : (ArraySeparator){1, -1};
    }
    if (next.kind == JL_COMMA) {
        julia_stream_bump(ps.stream, TRIVIA_FLAG, ps.skip_newlines, JL_None,
                          SV_LIT("unexpected comma in array expression"));
        return (ArraySeparator){1, -1};
    }
    if (next.preceding_whitespace && !is_closing_token(ps, next.kind)) {
        if (*order == ARRAY_COLUMN_MAJOR)
            julia_stream_trivia(ps.stream, TRIVIA_FLAG, true, mismatch);
        else
            *order = ARRAY_ROW_MAJOR;
        return (ArraySeparator){2, 0};
    }
    return none;
}

static void emit_array_row(ParseState ps, ParseStreamPosition mark, ArraySeparator separator) {
    if (!separator.binding_power) emit(ps, mark, JL_row, EMPTY_FLAGS);
    else emit(ps, mark, JL_nrow, dimension_flags(separator.dimension));
}

static ArraySeparator parse_array_inner(ParseState ps, int binding_power, ArrayOrder *order) {
    ParseStreamPosition mark = {0};
    ArraySeparator separator = {-1, binding_power};
    while (separator.binding_power >= binding_power) {
        if (is_closing_token(ps, peek(ps, 1, NL_DEFAULT)))
            return (ArraySeparator){INT_MIN, INT_MIN};
        if (separator.binding_power == binding_power) {
            mark = position(ps);
            julia_parse_assignment_no_comma(ps);
            separator = array_separator(ps, order);
        } else {
            ArraySeparator next = parse_array_inner(ps, separator.binding_power, order);
            emit_array_row(ps, mark, separator);
            separator = next;
        }
    }
    return separator;
}

static JuliaArrayResult parse_array(ParseState ps, ParseStreamPosition mark, Kind closer) {
    ArrayOrder order = ARRAY_UNKNOWN;
    ArraySeparator separator = array_separator(ps, &order);
    if (separator.binding_power == INT_MIN) {
        close_bracket(ps, closer);
        return (JuliaArrayResult){JL_hcat, EMPTY_FLAGS};
    }
    for (;;) {
        ArraySeparator next = parse_array_inner(ps, separator.binding_power, &order);
        if (next.binding_power == INT_MIN) break;
        emit_array_row(ps, mark, separator);
        separator = next;
    }

    close_bracket(ps, closer);
    if (separator.binding_power == -1) return (JuliaArrayResult){JL_vcat, EMPTY_FLAGS};
    if (!separator.binding_power) return (JuliaArrayResult){JL_hcat, EMPTY_FLAGS};
    return (JuliaArrayResult){JL_ncat, dimension_flags(separator.dimension)};
}

static bool classify_parameters(void *context, JuliaBracketFacts facts) {
    (void)context;
    (void)facts;
    return true;
}

void julia_parse_call_arglist(ParseState ps, Kind closer) {
    ps.for_generator = true;
    julia_parse_brackets(ps, closer, false, classify_parameters, NULL);
}

int julia_parse_space_separated(ParseState ps) {
    ps.space_sensitive = true;
    ps.skip_newlines = false;
    int count = 0;
    for (;;) {
        Kind kind = peek(ps, 1, NL_DEFAULT);
        if (is_closing_token(ps, kind) || kind == JL_NewlineWs || (ps.for_generator && kind == JL_for))
            return count;
        julia_parse_assignment(ps);
        ++count;
    }
}

JuliaArrayResult julia_parse_array_contents(ParseState ps, Kind closer, bool end_is_symbol) {
    ps.range_colon_enabled = true;
    ps.space_sensitive = true;
    ps.where_enabled = true;
    ps.skip_newlines = false;
    ps.for_generator = true;
    Kind kind = peek(ps, 1, true);
    ParseStreamPosition mark = position(ps);
    if (kind == closer) {
        julia_parse_brackets(ps, closer, true, classify_parameters, NULL);
        return (JuliaArrayResult){JL_vect, EMPTY_FLAGS};
    }
    if (kind == JL_SEMICOLON) {
        bump_trivia(ps, EMPTY_FLAGS, true);
        ArrayOrder order = ARRAY_UNKNOWN;
        ArraySeparator separator = array_separator(ps, &order);
        require_version(ps, 1, 8, mark, "empty multidimensional array syntax");
        close_bracket(ps, closer);
        return (JuliaArrayResult){JL_ncat, dimension_flags(separator.dimension)};
    }

    julia_parse_assignment_no_comma(ps);
    kind = peek(ps, 1, true);
    if (kind == JL_COMMA || (is_closing_token(ps, kind) && kind != JL_SEMICOLON)) {
        if (kind == JL_COMMA) bump(ps, TRIVIA_FLAG, true);
        julia_parse_brackets(ps, closer, true, classify_parameters, NULL);
        return (JuliaArrayResult){JL_vect, EMPTY_FLAGS};
    }
    if (kind == JL_for) {
        ps.skip_newlines = true;
        ps.space_sensitive = false;
        ps.end_symbol = false;
        const JuliaBlockParser blocks = expression_blocks(&ps);
        julia_parse_generator(&blocks, mark);
        julia_parse_close(&blocks, closer, NULL);
        return (JuliaArrayResult){JL_comprehension, EMPTY_FLAGS};
    }
    ps.end_symbol = end_is_symbol;
    return parse_array(ps, mark, closer);
}

void julia_parse_braces_contents(ParseState ps, ParseStreamPosition mark) {
    JuliaArrayResult array = julia_parse_array_contents(ps, JL_RBRACE, ps.end_symbol);
    if (array.kind == JL_hcat) emit(ps, mark, JL_row, array.flags);
    if (array.kind == JL_ncat) {
        emit(ps, mark, JL_nrow, array.flags);
        require_version(ps, 1, 7, mark, "multidimensional array syntax");
    }
    Kind kind = array.kind == JL_vect || array.kind == JL_comprehension ? JL_braces : JL_bracescat;
    emit(ps, mark, kind, EMPTY_FLAGS);
}

static bool classify_parens(void *context, JuliaBracketFacts facts) {
    UnaryBracketContext *parens = context;
    bool tuple = facts.had_commas || (facts.had_splat && facts.semicolons >= 1) ||
        (parens->initial_semi && (facts.semicolons == 1 || facts.expressions > 0));
    parens->form = tuple ? UNARY_ARGLIST : facts.semicolons ? UNARY_BLOCK : UNARY_GROUP;
    return tuple;
}

static void parse_paren(ParseState ps, bool check_identifiers) {
    ps.range_colon_enabled = true;
    ps.space_sensitive = false;
    ps.where_enabled = true;
    ps.skip_newlines = true;
    ParseStreamPosition mark = position(ps);
    bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    Kind kind = peek(ps, 1, NL_DEFAULT);
    if (kind == JL_RPAREN) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        emit(ps, mark, JL_tuple, PARENS_FLAG);
    } else if (is_syntactic_operator(kind)) {
        julia_parse_atom(ps, check_identifiers);
        close_bracket(ps, JL_RPAREN);
        emit(ps, mark, JL_parens, EMPTY_FLAGS);
    } else if (!check_identifiers && kind == JL_DOUBLE_COLON && peek(ps, 2, true) == JL_RPAREN) {
        bump(ps, EMPTY_FLAGS, NL_DEFAULT);
        bump(ps, TRIVIA_FLAG, true);
        emit(ps, mark, JL_parens, EMPTY_FLAGS);
    } else {
        UnaryBracketContext parens = {.initial_semi = kind == JL_SEMICOLON};
        julia_parse_brackets(ps, JL_RPAREN, true, classify_parens, &parens);
        if (parens.form == UNARY_ARGLIST) emit(ps, mark, JL_tuple, PARENS_FLAG);
        else if (parens.form == UNARY_BLOCK) emit(ps, mark, JL_block, PARENS_FLAG);
        else emit(ps, mark, JL_parens, EMPTY_FLAGS);
    }
}

static bool classify_interpolation(void *context, JuliaBracketFacts facts) {
    bool *simple = context;
    *simple = !facts.had_commas && facts.semicolons == 0 && facts.expressions == 1;
    return false;
}

static void parse_string_interpolation(void *context) {
    ParseState ps = *(const ParseState *)context;
    ParseStreamPosition mark = position(ps);
    bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    bool simple = false;
    julia_parse_brackets(ps, JL_RPAREN, true, classify_interpolation, &simple);
    JuliaParseBuffer *buffer = &ps.stream->buffer;
    JuliaStreamPosition previous = julia_buffer_behind_pos(buffer, true, false);
    if (!simple || julia_buffer_behind(buffer, previous).kind == JL_generator)
        emit_err(ps, mark, JL_error, EMPTY_FLAGS, SV_LIT("invalid interpolation syntax"));
    emit(ps, mark, JL_parens, EMPTY_FLAGS);
}

static void parse_string_atom(void *context) {
    julia_parse_atom(*(const ParseState *)context, true);
}

void julia_parse_string_literal(ParseState ps, bool raw) {
    const JuliaStringParser string = {
        .stream = ps.stream,
        .skip_newlines = ps.skip_newlines,
        .context = &ps,
        .parse_parenthesized = parse_string_interpolation,
        .parse_atom = parse_string_atom,
    };
    julia_parse_string(&string, raw);
}

static bool word_operator(Kind kind) { return kind == JL_in || kind == JL_isa || kind == JL_where; }

static bool lexer_error(Kind kind) {
    return KindIn(kind, JL_ErrorEofMultiComment, JL_error) || kind == JL_ErrorInvalidOperator ||
        kind == JL_ErrorDoubleStar;
}

static void bump_atom(ParseState ps, uint16_t flags, Kind remap, StrView error) {
    julia_stream_bump(ps.stream, flags, ps.skip_newlines, remap, error);
}

static void parse_char_literal(ParseState ps, ParseStreamPosition mark) {
    bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    Kind kind = peek(ps, 1, NL_DEFAULT);
    if (kind == JL_PRIME) {
        bump_invisible(ps, JL_error, EMPTY_FLAGS, "empty character literal");
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    } else if (kind == JL_EndMarker) {
        bump_invisible(ps, JL_error, EMPTY_FLAGS, "unterminated character literal");
    } else {
        Kind remap = kind == JL_Char || lexer_error(kind) ? JL_None : JL_Char;
        bump_atom(ps, EMPTY_FLAGS, remap, (StrView){0});
        if (peek(ps, 1, NL_DEFAULT) == JL_PRIME) bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        else bump_invisible(ps, JL_error, TRIVIA_FLAG, "unterminated character literal");
    }
    emit(ps, mark, JL_char, EMPTY_FLAGS);
}

static void parse_symbol_quote(ParseState ps, ParseStreamPosition mark) {
    SyntaxToken next = peek_token(ps, 2, NL_DEFAULT);
    if (is_closing_token(ps, next.kind) && (!is_keyword(next.kind) || next.preceding_whitespace)) {
        bump(ps, EMPTY_FLAGS, NL_DEFAULT);
        return;
    }
    bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    if (next.preceding_whitespace)
        julia_stream_trivia(ps.stream, TRIVIA_FLAG, true, SV_LIT("whitespace not allowed after `:` used for quoting"));
    ps.end_symbol = false;
    julia_parse_atom(ps, false);
    emit(ps, mark, JL_quote, PARENS_FLAG); // This bit is COLON_QUOTE on a quote node.
}

static bool quoted_var_suffix_ends(SyntaxToken next) {
    if (next.preceding_whitespace || KindIn(next.kind, JL_BEGIN_OPS, JL_END_OPS)) return true;
    switch (next.kind) {
    case JL_LPAREN: case JL_RPAREN: case JL_LBRACKET: case JL_RBRACKET: case JL_LBRACE: case JL_RBRACE:
    case JL_COMMA: case JL_SEMICOLON: case JL_AT: case JL_EndMarker:
        return true;
    default:
        return false;
    }
}

static void parse_quoted_var(ParseState ps, ParseStreamPosition mark) {
    const uint16_t raw_string = 1u << 6;
    bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    if (peek(ps, 1, NL_DEFAULT) == JL_String) bump_atom(ps, raw_string, JL_Identifier, (StrView){0});
    else bump_invisible(ps, JL_Identifier, raw_string, NULL);

    if (peek(ps, 1, NL_DEFAULT) == JL_QUOTE) bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    else bump_invisible(ps, JL_error, TRIVIA_FLAG, "unterminated `var\"\"` identifier");
    SyntaxToken next = peek_token(ps, 1, NL_DEFAULT);
    Kind kind = next.kind;
    if (!quoted_var_suffix_ends(next)) {
        if (kind == JL_Identifier || is_keyword(kind) || word_operator(kind) || is_number(kind)) {
            bump_atom(ps, TRIVIA_FLAG, JL_None, SV_LIT("suffix not allowed after `var\"...\"` syntax"));
        } else if (kind == JL_BACKTICK || kind == JL_QUOTE || kind == JL_TRIPLE_QUOTE || kind == JL_TRIPLE_BACKTICK) {
            bump_invisible(ps, JL_error, TRIVIA_FLAG, "`var\"...\"` syntax not supported as string macro name");
        }
    }
    emit(ps, mark, JL_var, EMPTY_FLAGS);
}

static void parse_keyword_atom(ParseState ps, ParseStreamPosition mark, Kind kind, bool check_identifiers) {
    if (kind == JL_var) {
        SyntaxToken next = peek_token(ps, 2, NL_DEFAULT);
        if (next.kind == JL_QUOTE && !next.preceding_whitespace) {
            parse_quoted_var(ps, mark);
            return;
        }
    }
    if (check_identifiers && is_closing_token(ps, kind))
        bump_atom(ps, EMPTY_FLAGS, JL_None, SV_LIT("invalid identifier"));
    else
        bump_atom(ps, EMPTY_FLAGS, JL_Identifier, (StrView){0});
}

static void parse_atom_body(ParseState ps, bool check_identifiers) {
    bump_trivia(ps, EMPTY_FLAGS, true);
    ParseStreamPosition mark = position(ps);
    Kind kind = peek(ps, 1, NL_DEFAULT);
    if (lexer_error(kind)) {
        // Lexer errors are reported by token validation.
        bump(ps, EMPTY_FLAGS, NL_DEFAULT);
    } else if (kind == JL_PRIME) {
        parse_char_literal(ps, mark);
    } else if (kind == JL_Char || word_operator(kind)) {
        bump_atom(ps, EMPTY_FLAGS, JL_Identifier, (StrView){0});
    } else if (kind == JL_COLON) {
        parse_symbol_quote(ps, mark);
    } else if (kind == JL_EQ && check_identifiers && !is_decorated(peek_token(ps, 1, NL_DEFAULT).flags)) {
        bump_atom(ps, EMPTY_FLAGS, JL_None, SV_LIT("unexpected `=`"));
    } else if (kind == JL_Identifier) {
        bump(ps, EMPTY_FLAGS, NL_DEFAULT);
    } else if (KindIn(kind, JL_BEGIN_OPS, JL_END_OPS)) {
        bump_dotsplit(ps, EMPTY_FLAGS, true);
        if (check_identifiers && (is_syntactic_operator(kind) || kind == JL_QUESTION || kind == JL_DOT_PRIME))
            emit_err(ps, mark, JL_error, EMPTY_FLAGS, SV_LIT("invalid identifier"));
    } else if (is_keyword(kind)) {
        parse_keyword_atom(ps, mark, kind, check_identifiers);
    } else if (kind == JL_LPAREN) {
        parse_paren(ps, check_identifiers);
    } else if (kind == JL_LBRACKET) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        JuliaArrayResult array = julia_parse_array_contents(ps, JL_RBRACKET, ps.end_symbol);
        emit(ps, mark, array.kind, array.flags);
        if (array.kind == JL_ncat) require_version(ps, 1, 7, mark, "multidimensional array syntax");
    } else if (kind == JL_LBRACE) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        julia_parse_braces_contents(ps, mark);
    } else if (kind == JL_AT) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        julia_parse_macro_name(ps);
        julia_parse_call_chain(ps, mark, true);
    } else if (kind == JL_QUOTE || kind == JL_TRIPLE_QUOTE) {
        julia_parse_string_literal(ps, false);
    } else if (kind == JL_BACKTICK || kind == JL_TRIPLE_BACKTICK) {
        bump_invisible(ps, JL_CORE_CMD, EMPTY_FLAGS, NULL);
        julia_parse_string_literal(ps, true);
        emit(ps, mark, JL_macrocall, EMPTY_FLAGS);
    } else if (KindIn(kind, JL_BEGIN_LITERAL, JL_END_LITERAL)) {
        bump(ps, EMPTY_FLAGS, NL_DEFAULT);
    } else if (is_closing_token(ps, kind)) {
        // Keep the closer available to the enclosing production.
        if (kind == JL_EndMarker) {
            diag_here(ps, "premature end of input", false);
        } else {
            Str message = str_printf("unexpected `%s`", julia_kind_name(kind));
            diag_here(ps, str_cstr(&message), false);
            str_free(&message);
        }
        bump_invisible(ps, JL_error, EMPTY_FLAGS, NULL);
    } else {
        bump_atom(ps, EMPTY_FLAGS, JL_None, SV_LIT("invalid syntax atom"));
    }
}

void julia_parse_atom(ParseState ps, bool check_identifiers) {
    enter_depth(ps);
    parse_atom_body(ps, check_identifiers);
    --ps.stream->depth;
}

static bool valid_macro_name(JuliaPeekBehind name) {
    return !lexer_error(name.kind) && (name.is_leaf || name.kind == JL_var);
}

static void diagnostic_on_mark(ParseState ps, ParseStreamPosition mark, JuliaDiagnosticLevel level,
                               bool trim, StrView message) {
    JuliaParseBuffer *buffer = &ps.stream->buffer;
    JuliaByteRange bytes = julia_buffer_diagnostic_marks(buffer, mark.token_index, buffer->tokens.len, trim);
    julia_stream_diag(ps.stream, bytes, level, message);
}

void julia_parse_fix_macro_name(ParseState ps, ParseStreamPosition name, Kind kind) {
    JuliaParseBuffer *buffer = &ps.stream->buffer;
    Kind parsed = julia_buffer_behind(buffer, name).kind;
    if (parsed == JL_var || parsed == JL_parens) {
        name = julia_buffer_first_child(buffer, name);
        if (parsed == JL_parens && !name.token_index && !name.range_index) return;
    } else if (parsed == JL_error) {
        // The name parser already reported this error.
        return;
    }
    if (kind == JL_None) {
        kind = valid_macro_name(julia_buffer_behind(buffer, name)) ? JL_MacroName : JL_error;
        if (kind == JL_error) {
            JuliaByteRange bytes = julia_buffer_diagnostic_marks(buffer, name.token_index, name.token_index, false);
            julia_stream_diag(ps.stream, bytes, JULIA_DIAG_ERROR, SV_LIT("invalid macro name"));
        }
    }
    julia_buffer_reset(buffer, name, &kind, NULL);
}

void julia_parse_macro_name(ParseState ps) {
    if (peek_token(ps, 1, NL_DEFAULT).preceding_whitespace)
        julia_stream_trivia(ps.stream, TRIVIA_FLAG, false, SV_LIT("whitespace is not allowed here"));
    ParseStreamPosition mark = position(ps);
    julia_parse_atom(ps, false);
    JuliaParseBuffer *buffer = &ps.stream->buffer;
    JuliaStreamPosition previous = julia_buffer_behind_pos(buffer, true, false);
    JuliaPeekBehind name = julia_buffer_behind(buffer, previous);
    if (name.kind == JL_parens) {
        diagnostic_on_mark(ps, mark, JULIA_DIAG_WARNING, true, SV_LIT("parenthesizing macro names is unnecessary"));
    } else if (!valid_macro_name(name)) {
        emit_err(ps, mark, JL_error, EMPTY_FLAGS, SV_LIT("invalid macro name"));
    }
}

static JuliaPeekBehind symbol_atom(ParseState ps, bool allow_quotes, bool *warn_parens) {
    JuliaParseBuffer *buffer = &ps.stream->buffer;
    ParseStreamPosition pos = position(ps);
    JuliaPeekBehind atom = julia_buffer_behind(buffer, pos);
    *warn_parens = atom.kind == JL_parens;
    if (*warn_parens) {
        pos = julia_buffer_first_child(buffer, pos);
        atom = julia_buffer_behind(buffer, pos);
    }
    if (allow_quotes && atom.kind == JL_quote) {
        pos = julia_buffer_first_child(buffer, pos);
        atom = julia_buffer_behind(buffer, pos);
        if (atom.kind == JL_parens) {
            *warn_parens = true;
            pos = julia_buffer_first_child(buffer, pos);
            atom = julia_buffer_behind(buffer, pos);
        }
    }
    return atom;
}

static bool valid_symbol_atom(JuliaPeekBehind atom) {
    if (atom.is_leaf) return atom.kind == JL_Identifier || KindIn(atom.kind, JL_BEGIN_OPS, JL_END_OPS);
    return atom.kind == JL_DOLLAR || atom.kind == JL_var;
}

void julia_parse_atsym(ParseState ps, bool allow_quotes, bool allow_quotes_102) {
    bump_trivia(ps, EMPTY_FLAGS, true);
    if (peek(ps, 1, NL_DEFAULT) == JL_AT) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        julia_parse_macro_name(ps);
        julia_parse_fix_macro_name(ps, position(ps), JL_None);
        return;
    }

    ParseStreamPosition mark = position(ps);
    if (allow_quotes_102 && peek(ps, 1, NL_DEFAULT) == JL_COLON && !is_closing_token(ps, peek(ps, 2, NL_DEFAULT)))
        julia_stream_diag_here(ps.stream, false, JULIA_DIAG_WARNING,
                               SV_LIT("quoting with `:` is not required here"));
    julia_parse_unary_prefix(ps);
    bool warn_parens;
    JuliaPeekBehind atom = symbol_atom(ps, allow_quotes, &warn_parens);
    JuliaPeekBehind atom_102 = symbol_atom(ps, allow_quotes_102, &warn_parens);
    if (warn_parens && atom_102.orig_kind != JL_DOT_DOT)
        diagnostic_on_mark(ps, mark, JULIA_DIAG_WARNING, true, SV_LIT("parentheses are not required here"));
    if (!valid_symbol_atom(atom)) {
        emit_err(ps, mark, JL_error, EMPTY_FLAGS, SV_LIT("expected identifier"));
    } else if (!valid_symbol_atom(atom_102)) {
        // Only the newer grammar inserts an error around this atom.
        diagnostic_on_mark(ps, mark, JULIA_DIAG_ERROR, false, SV_LIT("expected identifier"));
    }
}

typedef struct MacroSuffix {
    bool active, have_at_range;
    ParseStreamPosition name, at_start, at_end;
} MacroSuffix;

static void disallow_space(ParseState ps) {
    if (peek_token(ps, 1, NL_DEFAULT).preceding_whitespace)
        julia_stream_trivia(ps.stream, TRIVIA_FLAG, false, SV_LIT("whitespace is not allowed here"));
}

static void parse_do_suffix(ParseState ps, ParseStreamPosition mark) {
    bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    ps.range_colon_enabled = true;
    ps.space_sensitive = false;
    ps.where_enabled = true;
    ps.for_generator = false;
    ps.end_symbol = false;
    ps.skip_newlines = false;
    const JuliaBlockParser blocks = expression_blocks(&ps);
    julia_parse_do_body(&blocks, mark);
}

static void finish_macro_suffix(ParseState ps, MacroSuffix *macro) {
    julia_parse_fix_macro_name(ps, macro->name, JL_None);
    macro->active = false;
    macro->have_at_range = false;
}

static void parse_macro_arguments(ParseState ps, ParseStreamPosition mark, MacroSuffix macro) {
    julia_parse_fix_macro_name(ps, macro.name, JL_None);
    ps.space_sensitive = true;
    ps.skip_newlines = false;
    int count = julia_parse_space_separated(ps);
    if (count == 1 && julia_buffer_behind(&ps.stream->buffer, macro.name).orig_kind == JL_doc) {
        Kind next = peek(ps, 2, NL_DEFAULT);
        if (peek(ps, 1, NL_DEFAULT) == JL_NewlineWs && !is_closing_token(ps, next) && next != JL_NewlineWs) {
            bump(ps, EMPTY_FLAGS, NL_DEFAULT);
            julia_parse_assignment(ps);
        }
    }
    emit(ps, mark, JL_macrocall, EMPTY_FLAGS);
}

static Kind indexed_kind(Kind kind) {
    switch (kind) {
    case JL_vect: return JL_ref;
    case JL_hcat: return JL_typed_hcat;
    case JL_vcat: return JL_typed_vcat;
    case JL_comprehension: return JL_typed_comprehension;
    case JL_ncat: return JL_typed_ncat;
    default: return JL_error;
    }
}

static void parse_index_suffix(ParseState ps, ParseStreamPosition mark, MacroSuffix *macro) {
    ParseStreamPosition open = position(ps);
    disallow_space(ps);
    bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    ParseState inside = ps;
    inside.end_symbol = true;
    JuliaArrayResult array = julia_parse_array_contents(inside, JL_RBRACKET, ps.end_symbol);
    if (macro->active) {
        finish_macro_suffix(ps, macro);
        emit(ps, open, array.kind, array.flags);
        if (array.kind == JL_ncat) require_version(ps, 1, 7, open, "multidimensional array syntax");
        emit(ps, mark, JL_macrocall, EMPTY_FLAGS);
    } else {
        emit(ps, mark, indexed_kind(array.kind), array.flags);
        if (array.kind == JL_ncat) require_version(ps, 1, 7, mark, "multidimensional array syntax");
    }
}

static bool parse_dot_suffix(ParseState ps, ParseStreamPosition mark, MacroSuffix *macro) {
    disallow_space(ps);
    ParseStreamPosition dot = position(ps);
    if (macro->have_at_range) {
        JuliaByteRange range = julia_buffer_diagnostic_marks(&ps.stream->buffer, macro->at_start.token_index,
                                                             macro->at_end.token_index, false);
        julia_stream_diag(ps.stream, range, JULIA_DIAG_ERROR,
                          SV_LIT("`@` must appear on first or last macro name component"));
        bump_atom(ps, TRIVIA_FLAG, JL_None, SV_LIT("Unexpected `.` after macro name"));
    } else {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    }

    Kind next = peek(ps, 1, NL_DEFAULT);
    ParseStreamPosition member = position(ps);
    switch (next) {
    case JL_LPAREN:
        if (macro->active) {
            bump_invisible(ps, JL_error, TRIVIA_FLAG, NULL);
            diagnostic_on_mark(ps, mark, JULIA_DIAG_ERROR, true, SV_LIT("dot call syntax not supported for macros"));
        }
        disallow_space(ps);
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        julia_parse_call_arglist(ps, JL_RPAREN);
        emit(ps, mark, JL_dotcall, EMPTY_FLAGS);
        return false;
    case JL_COLON:
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        disallow_space(ps);
        julia_parse_atom(ps, false);
        emit(ps, member, JL_quote, PARENS_FLAG);
        break;
    case JL_DOLLAR:
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        julia_parse_atom(ps, true);
        emit(ps, member, JL_DOLLAR, EMPTY_FLAGS);
        macro->name = position(ps);
        emit(ps, member, JL_inert, EMPTY_FLAGS);
        break;
    case JL_AT:
        bump_atom(ps, TRIVIA_FLAG, JL_None,
                  macro->active ? SV_LIT("repeated `@` in macro module path") : (StrView){0});
        macro->active = true;
        julia_parse_macro_name(ps);
        macro->name = position(ps);
        macro->have_at_range = true;
        macro->at_start = member;
        macro->at_end = position(ps);
        emit(ps, member, JL_quote, EMPTY_FLAGS);
        break;
    case JL_PRIME:
        bump(ps, EMPTY_FLAGS, NL_DEFAULT);
        emit_err(ps, dot, JL_error, TRIVIA_FLAG, SV_LIT("the .' operator for transpose is discontinued"));
        return false;
    default:
        julia_parse_atom(ps, false);
        macro->name = position(ps);
        emit(ps, member, JL_quote, EMPTY_FLAGS);
        emit(ps, mark, JL_DOT, EMPTY_FLAGS);
        return true;
    }
    emit(ps, mark, JL_DOT, EMPTY_FLAGS);
    return false;
}

static bool string_delimiter(Kind kind) {
    return kind == JL_QUOTE || kind == JL_TRIPLE_QUOTE || kind == JL_BACKTICK || kind == JL_TRIPLE_BACKTICK;
}

static void parse_string_macro_suffix(ParseState ps, ParseStreamPosition mark, ParseStreamPosition name, Kind opener) {
    Kind name_kind = opener == JL_QUOTE || opener == JL_TRIPLE_QUOTE ? JL_StringMacroName : JL_CmdMacroName;
    julia_parse_fix_macro_name(ps, name, name_kind);
    julia_parse_string_literal(ps, true);
    SyntaxToken suffix = peek_token(ps, 1, NL_DEFAULT);
    if (!suffix.preceding_whitespace) {
        Kind kind = suffix.kind;
        if (kind == JL_Identifier || is_keyword(kind) || word_operator(kind)) {
            bump_atom(ps, EMPTY_FLAGS, JL_String, (StrView){0});
        } else if (is_number(kind)) {
            bump_atom(ps, EMPTY_FLAGS, kind, (StrView){0});
        }
    }
    emit(ps, mark, JL_macrocall, EMPTY_FLAGS);
}

void julia_parse_call_chain(ParseState ps, ParseStreamPosition mark, bool is_macrocall) {
    JuliaParseBuffer *buffer = &ps.stream->buffer;
    ParseStreamPosition previous = julia_buffer_behind_pos(buffer, true, true);
    // Numeric juxtaposition with parentheses means multiplication.
    if (is_number(julia_buffer_behind(buffer, previous).kind) && peek(ps, 1, NL_DEFAULT) == JL_LPAREN) return;

    MacroSuffix macro = {.active = is_macrocall, .name = position(ps)};
    bool maybe_string_macro = true;
    for (;;) {
        SyntaxToken token = peek_token(ps, 1, NL_DEFAULT);
        Kind kind = token.kind;
        bool bracket = kind == JL_LPAREN || kind == JL_LBRACKET || kind == JL_LBRACE;
        if (!macro.active && ps.space_sensitive && token.preceding_whitespace && (bracket || string_delimiter(kind)))
            break;
        if (macro.active && (token.preceding_whitespace || !(bracket || kind == JL_PRIME || kind == JL_DOT))) {
            parse_macro_arguments(ps, mark, macro);
            break;
        }

        bool string_macro_next = false;
        if (kind == JL_LPAREN) {
            disallow_space(ps);
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            julia_parse_call_arglist(ps, JL_RPAREN);
            emit(ps, mark, macro.active ? JL_macrocall : JL_call, macro.active ? PARENS_FLAG : EMPTY_FLAGS);
            if (peek(ps, 1, NL_DEFAULT) == JL_do) parse_do_suffix(ps, mark);
            if (macro.active) finish_macro_suffix(ps, &macro);
        } else if (kind == JL_LBRACKET) {
            parse_index_suffix(ps, mark, &macro);
        } else if (kind == JL_DOT) {
            string_macro_next = parse_dot_suffix(ps, mark, &macro);
        } else if (kind == JL_PRIME && !token.preceding_whitespace) {
            bump(ps, EMPTY_FLAGS, NL_DEFAULT);
            emit(ps, mark, JL_call, POSTFIX_OP_FLAG);
        } else if (kind == JL_LBRACE) {
            ParseStreamPosition open = position(ps);
            disallow_space(ps);
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            julia_parse_call_arglist(ps, JL_RBRACE);
            if (macro.active) {
                finish_macro_suffix(ps, &macro);
                emit(ps, open, JL_braces, EMPTY_FLAGS);
                emit(ps, mark, JL_macrocall, EMPTY_FLAGS);
                require_version(ps, 1, 6, mark, "macro call without space before `{}`");
            } else {
                emit(ps, mark, JL_curly, EMPTY_FLAGS);
            }
        } else if (string_delimiter(kind) && !token.preceding_whitespace && maybe_string_macro) {
            Kind original = julia_buffer_behind(buffer, macro.name).orig_kind;
            if (original != JL_Identifier && !is_contextual_keyword(original) && !word_operator(original)) break;
            parse_string_macro_suffix(ps, mark, macro.name, kind);
        } else {
            break;
        }
        maybe_string_macro = string_macro_next;
    }
}

static JuliaPeekBehind previous_node(ParseState ps) {
    JuliaParseBuffer *buffer = &ps.stream->buffer;
    return julia_buffer_behind(buffer, julia_buffer_behind_pos(buffer, true, true));
}

static bool is_command_literal(ParseState ps) {
    JuliaParseBuffer *buffer = &ps.stream->buffer;
    JuliaStreamPosition previous = julia_buffer_behind_pos(buffer, true, true);
    if (!previous.range_index || julia_buffer_behind(buffer, previous).kind != JL_macrocall) return false;
    return julia_buffer_behind(buffer, julia_buffer_first_child(buffer, previous)).kind == JL_CORE_CMD;
}

static bool was_eventually_call(ParseState ps) {
    JuliaParseBuffer *buffer = &ps.stream->buffer;
    JuliaStreamPosition previous = julia_buffer_behind_pos(buffer, true, true);
    for (;;) {
        JuliaPeekBehind node = julia_buffer_behind(buffer, previous);
        if (node.kind == JL_call) return true;
        if (node.kind != JL_where && node.kind != JL_parens &&
            !(node.kind == JL_DOUBLE_COLON && (node.flags & INFIX_FLAG))) return false;
        previous = julia_buffer_first_child(buffer, previous);
    }
}

typedef struct FunctionSignature {
    ParseState parser;
    bool anonymous, parsed_call, needs_call, maybe_grouping;
} FunctionSignature;

static bool classify_signature(void *context, JuliaBracketFacts facts) {
    FunctionSignature *signature = context;
    ParseState ps = signature->parser;
    signature->parsed_call = was_eventually_call(ps);
    Kind after = peek(ps, 2, NL_DEFAULT);
    signature->needs_call = after == JL_LPAREN || after == JL_DOT;
    signature->anonymous = !signature->needs_call && !signature->parsed_call;
    signature->maybe_grouping = !facts.had_commas && !facts.had_splat &&
        !facts.semicolons && facts.expressions == 1;
    return signature->anonymous;
}

static StrView invalid_signature(bool function) {
    return function ? SV_LIT("Invalid signature in function definition") :
        SV_LIT("Invalid signature in macro definition");
}

static bool parse_function_signature(ParseState ps, bool function) {
    FunctionSignature signature = {.parser = ps, .needs_call = true};
    ParseStreamPosition mark = position(ps);
    if (!function) {
        julia_parse_unary_prefix(ps);
        if (is_initial_reserved(ps, previous_node(ps).orig_kind))
            emit_err(ps, mark, JL_error, EMPTY_FLAGS, SV_LIT("invalid macro name"));
    } else {
        if (peek(ps, 1, NL_DEFAULT) != JL_LPAREN) {
            julia_parse_unary_prefix(ps);
        } else {
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            bool empty = peek(ps, 1, true) == JL_RPAREN;
            julia_parse_brackets(ps, JL_RPAREN, true, classify_signature, &signature);
            if (signature.anonymous) {
                Kind kind = previous_node(ps).kind;
                bool ambiguous = signature.maybe_grouping &&
                    ((kind == JL_macrocall && !is_command_literal(ps)) || kind == JL_DOLLAR);
                emit(ps, mark, JL_tuple, PARENS_FLAG);
                if (ambiguous) {
                    diagnostic_on_mark(
                        ps, mark, JULIA_DIAG_ERROR, false,
                        SV_LIT("Ambiguous signature. Add a trailing comma if this is a 1-argument anonymous "
                               "function; remove parentheses if this is a macro call acting as function signature."));
                }
            } else {
                emit(ps, mark, empty ? JL_tuple : JL_parens, PARENS_FLAG);
            }
        }
        if (!signature.anonymous && is_reserved_word(previous_node(ps).orig_kind))
            emit_err(ps, mark, JL_error, EMPTY_FLAGS, SV_LIT("invalid function name"));
    }

    if (peek(ps, 1, true) == JL_end && !signature.anonymous && !signature.parsed_call) {
        if (signature.needs_call) {
            JuliaPeekBehind node = previous_node(ps);
            Kind kind = node.kind;
            bool op = node.is_leaf && KindIn(kind, JL_BEGIN_OPS, JL_END_OPS) && !is_dotted(node.flags) &&
                kind != JL_COLON;
            if (!(op || kind == JL_Identifier || kind == JL_var || kind == JL_DOLLAR || kind == JL_call ||
                  (kind == JL_macrocall && !is_command_literal(ps))))
                diagnostic_on_mark(ps, mark, JULIA_DIAG_ERROR, false, invalid_signature(function));
        }
        return false;
    }
    if (signature.needs_call) {
        julia_parse_call_chain(ps, mark, false);
        Kind kind = previous_node(ps).kind;
        if ((kind == JL_macrocall && !is_command_literal(ps)) || kind == JL_do) {
            // Keep the older grammar's error node with the newer grammar's diagnostics.
            emit(ps, mark, JL_error, EMPTY_FLAGS);
        } else if (kind != JL_call) {
            emit_err(ps, mark, JL_error, EMPTY_FLAGS, invalid_signature(function));
        }
    }
    if (function && peek(ps, 1, NL_DEFAULT) == JL_DOUBLE_COLON) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        julia_parse_call(ps);
        emit(ps, mark, JL_DOUBLE_COLON, INFIX_FLAG);
    }
    if (peek(ps, 1, NL_DEFAULT) == JL_where) julia_parse_where_chain(ps, mark);
    return true;
}

static void block_docstring(void *context) {
    ParseState ps = *(const ParseState *)context;
    const JuliaBlockParser blocks = expression_blocks(&ps);
    julia_parse_docstring(&blocks);
}

static void block_public(void *context) {
    ParseState ps = *(const ParseState *)context;
    const JuliaBlockParser blocks = expression_blocks(&ps);
    julia_parse_public(&blocks);
}

static void block_struct_field(void *context) {
    ParseState ps = *(const ParseState *)context;
    ParseStreamPosition mark = position(ps);
    bool constant = peek(ps, 1, NL_DEFAULT) == JL_const;
    if (constant) bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    julia_parse_assignment(ps);
    if (constant) {
        emit(ps, mark, JL_const, EMPTY_FLAGS);
        require_version(ps, 1, 8, mark, "`const` struct field");
    }
}

static void recover_statement(ParseState ps) {
    for (;;) {
        Kind kind = peek(ps, 1, NL_DEFAULT);
        if (kind == JL_EndMarker) {
            bump_invisible(ps, JL_error, TRIVIA_FLAG, "premature end of input");
            return;
        }
        if (kind == JL_NewlineWs || is_closing_token(ps, kind)) return;
        bump(ps, EMPTY_FLAGS, NL_DEFAULT);
    }
}

static void parse_let(ParseState ps, const JuliaBlockParser *blocks, ParseStreamPosition mark) {
    ParseStreamPosition bindings = position(ps);
    Kind kind = peek(ps, 1, NL_DEFAULT);
    if (kind != JL_NewlineWs && kind != JL_SEMICOLON) {
        julia_parse_assignment_no_comma(ps);
        while (peek(ps, 1, NL_DEFAULT) == JL_COMMA) {
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            julia_parse_assignment_no_comma(ps);
        }
    }
    emit(ps, bindings, JL_block, EMPTY_FLAGS);
    kind = peek(ps, 1, NL_DEFAULT);
    if (kind == JL_NewlineWs || kind == JL_SEMICOLON) {
        bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    } else if (kind != JL_end) {
        ParseStreamPosition invalid = position(ps);
        recover_statement(ps);
        emit_err(ps, invalid, JL_error, TRIVIA_FLAG, SV_LIT("let variables should end in `;` or newline"));
    }
    julia_parse_block(blocks, block_expression, true);
    julia_parse_close(blocks, JL_end, NULL);
    emit(ps, mark, JL_let, EMPTY_FLAGS);
}

static void parse_declaration(ParseState ps, ParseStreamPosition mark, Kind word) {
    Kind modifier = peek(ps, 1, NL_DEFAULT);
    bool have_modifier = word == JL_const ? modifier == JL_local || modifier == JL_global : modifier == JL_const;
    ParseStreamPosition modifier_start = position(ps);
    if (have_modifier) bump(ps, TRIVIA_FLAG, NL_DEFAULT);
    bool assignment = julia_parse_declaration_vars(ps);
    if (have_modifier) emit(ps, modifier_start, modifier, EMPTY_FLAGS);
    bool expected = !assignment && (word == JL_const || modifier == JL_const);
    if (expected && word != JL_const)
        emit_err(ps, mark, JL_error, EMPTY_FLAGS, SV_LIT("expected assignment after `const`"));
    emit(ps, mark, word, EMPTY_FLAGS);
    if (expected && word == JL_const)
        emit_err(ps, mark, JL_error, EMPTY_FLAGS, SV_LIT("expected assignment after `const`"));
}

static void parse_type_definition(ParseState ps, const JuliaBlockParser *blocks, ParseStreamPosition mark, Kind word) {
    if (word != JL_struct) bump(ps, TRIVIA_FLAG, NL_DEFAULT); // struct or type
    ParseState signature = ps;
    if (word == JL_primitive) signature.space_sensitive = true;
    julia_parse_comparison(signature, true);
    if (word == JL_primitive) julia_parse_conditional(signature);
    if (word == JL_struct || word == JL_mutable) {
        julia_parse_block(blocks, block_struct_field, true);
    } else {
        for (;;) {
            Kind next = peek(ps, 1, NL_DEFAULT);
            if (next != JL_SEMICOLON && next != JL_NewlineWs) break;
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
        }
    }
    julia_parse_close(blocks, JL_end, NULL);
    emit(ps, mark, word == JL_mutable ? JL_struct : word, word == JL_mutable ? PARENS_FLAG : EMPTY_FLAGS);
}

static void parse_import_atom(void *context, bool allow_quotes_102) {
    julia_parse_atsym(*(const ParseState *)context, true, allow_quotes_102);
}

static void parse_reserved_body(ParseState ps) {
    bump_trivia(ps, EMPTY_FLAGS, true);
    ParseStreamPosition mark = position(ps);
    Kind word = peek(ps, 1, NL_DEFAULT);
    const JuliaBlockParser blocks = expression_blocks(&ps);
    if (word == JL_if) {
        julia_parse_if(&blocks);
        return;
    }
    if (word == JL_try) {
        julia_parse_try(&blocks);
        return;
    }
    if (word == JL_import || word == JL_using) {
        const JuliaImportParser imports = {
            .stream = ps.stream,
            .skip_newlines = ps.skip_newlines,
            .atom_context = &ps,
            .parse_atom = parse_import_atom,
        };
        julia_parse_imports(&imports);
        return;
    }
    if (word == JL_do) {
        bump_atom(ps, TRIVIA_FLAG, JL_None, SV_LIT("invalid `do` syntax"));
        return;
    }

    bump(ps, word == JL_EndMarker ? EMPTY_FLAGS : TRIVIA_FLAG, NL_DEFAULT);
    switch (word) {
    case JL_begin: case JL_quote:
        julia_parse_block(&blocks, block_docstring, false);
        julia_parse_close(&blocks, JL_end, NULL);
        emit(ps, mark, JL_block, EMPTY_FLAGS);
        if (word == JL_quote) emit(ps, mark, JL_quote, EMPTY_FLAGS);
        break;
    case JL_while: case JL_for:
        if (word == JL_while) julia_parse_conditional(ps);
        else julia_parse_iteration_specs(&blocks);
        julia_parse_block(&blocks, block_expression, true);
        julia_parse_close(&blocks, JL_end, NULL);
        emit(ps, mark, word, EMPTY_FLAGS);
        break;
    case JL_let:
        parse_let(ps, &blocks, mark);
        break;
    case JL_global: case JL_local: case JL_const:
        parse_declaration(ps, mark, word);
        break;
    case JL_function: case JL_macro:
        bump_trivia(ps, EMPTY_FLAGS, true);
        if (parse_function_signature(ps, word == JL_function)) {
            julia_parse_block(&blocks, block_expression, true);
            julia_parse_close(&blocks, JL_end, NULL);
        } else {
            bump(ps, TRIVIA_FLAG, true);
        }
        emit(ps, mark, word, EMPTY_FLAGS);
        break;
    case JL_abstract: case JL_struct: case JL_mutable: case JL_primitive:
        parse_type_definition(ps, &blocks, mark, word);
        break;
    case JL_return: {
        Kind next = peek(ps, 1, NL_DEFAULT);
        if (next != JL_NewlineWs && !is_closing_token(ps, next)) julia_parse_assignment(ps);
        emit(ps, mark, JL_return, EMPTY_FLAGS);
        break;
    }
    case JL_break: case JL_continue: {
        emit(ps, mark, word, EMPTY_FLAGS);
        Kind next = peek(ps, 1, NL_DEFAULT);
        if (!(next == JL_NewlineWs || next == JL_SEMICOLON || next == JL_RPAREN || next == JL_COLON ||
              next == JL_EndMarker || (next == JL_end && !ps.end_symbol))) {
            ParseStreamPosition invalid = position(ps);
            recover_statement(ps);
            StrView message = word == JL_break ? SV_LIT("unexpected token after break") :
                SV_LIT("unexpected token after continue");
            emit_err(ps, invalid, JL_error, TRIVIA_FLAG, message);
        }
        break;
    }
    case JL_module: case JL_baremodule:
        if (is_reserved_word(peek(ps, 1, NL_DEFAULT))) bump_atom(ps, EMPTY_FLAGS, JL_None, SV_LIT("Invalid module name"));
        else julia_parse_unary_prefix(ps);
        julia_parse_block(&blocks, block_public, true);
        julia_parse_close(&blocks, JL_end, NULL);
        emit(ps, mark, JL_module, word == JL_baremodule ? PARENS_FLAG : EMPTY_FLAGS);
        break;
    case JL_export: case JL_public:
        julia_parse_atsym(ps, false, false);
        while (peek(ps, 1, NL_DEFAULT) == JL_COMMA) {
            bump(ps, TRIVIA_FLAG, NL_DEFAULT);
            julia_parse_atsym(ps, false, false);
        }
        emit(ps, mark, word, EMPTY_FLAGS);
        break;
    default:
        // Only reached after depth recovery has consumed the remaining input.
        break;
    }
}

static void parse_reserved(ParseState original) {
    ParseState ps = {.stream = original.stream, .range_colon_enabled = true, .where_enabled = true};
    ++ps.stream->depth;
    parse_reserved_body(ps);
    --ps.stream->depth;
}

bool julia_parse_grammar(JuliaParseStream *stream) {
    jmp_buf recovery;
    stream->grammar_recovery = &recovery;
    if (setjmp(recovery)) {
        stream->grammar_recovery = NULL;
        return false;
    }

    ParseState parser = {.stream = stream, .range_colon_enabled = true, .where_enabled = true};
    const JuliaBlockParser blocks = expression_blocks(&parser);
    julia_parse_toplevel(&blocks);
    stream->grammar_recovery = NULL;
    return true;
}
