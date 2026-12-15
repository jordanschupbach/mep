#include "c_format_delimiters.h"

#include "c_format_token_kind.h"

#include <assert.h>
#include <stddef.h>

static bool at_eof(const CFmtDelimiterParser *parser)
{
    return parser->current(parser->context).kind == CFMT_TOK_eof;
}

bool cfmt_try_braced_list(const CFmtDelimiterParser *parser)
{
    if (parser->brace_is_block(parser->context)) return false;
    parser->advance(parser->context);
    cfmt_parse_braced_list(parser, false, false);
    return true;
}

bool cfmt_parse_braced_list(const CFmtDelimiterParser *parser, bool angle, bool enumeration)
{
    void *context = parser->context;
    bool error = false;
    do {
        CFmtDelimiterToken token = parser->current(context);
        if (token.kind == (angle ? CFMT_TOK_greater : CFMT_TOK_r_brace)) {
            if (enumeration) {
                parser->mark_brace(token.token, true);
                if (!parser->single_line_enums) parser->flush_line(context);
            }
            parser->advance(context);
            return !error;
        }
        switch (token.kind) {
        case CFMT_TOK_l_square:
            cfmt_try_lambda(parser);
            break;
        case CFMT_TOK_l_paren:
            cfmt_parse_parens(parser, CFMT_TT_Unknown);
            break;
        case CFMT_TOK_l_brace:
            parser->mark_brace(token.token, false);
            if (!angle && token.previous && parser->describe(token.previous).kind == CFMT_TOK_greater)
                parser->finalize_type(token.previous, CFMT_TT_TemplateCloser);
            parser->advance(context);
            cfmt_parse_braced_list(parser, false, false);
            break;
        case CFMT_TOK_less:
            parser->advance(context);
            if (angle) cfmt_parse_braced_list(parser, true, false);
            break;
        case CFMT_TOK_semi:
            error = true;
            if (!enumeration) return false;
            parser->advance(context);
            break;
        case CFMT_TOK_comma:
            parser->advance(context);
            if (enumeration && !parser->single_line_enums) parser->flush_line(context);
            break;
        default:
            parser->advance(context);
            break;
        }
    } while (!at_eof(parser));
    return false;
}

static void parse_brace_or_block(const CFmtDelimiterParser *parser)
{
    if (!cfmt_try_braced_list(parser)) parser->child_block(parser->context);
}

static void advance_then_braced_list(const CFmtDelimiterParser *parser)
{
    parser->advance(parser->context);
    if (parser->current(parser->context).kind == CFMT_TOK_l_brace) {
        parser->advance(parser->context);
        cfmt_parse_braced_list(parser, false, false);
    }
}

bool cfmt_parse_parens(const CFmtDelimiterParser *parser, uint8_t ampamp_type)
{
    void *context = parser->context;
    CFmtDelimiterToken opening = parser->current(context);
    assert(opening.kind == CFMT_TOK_l_paren);
    bool seen_equal = false;
    parser->advance(context);
    do {
        CFmtDelimiterToken token = parser->current(context);
        switch (token.kind) {
        case CFMT_TOK_l_paren:
            if (cfmt_parse_parens(parser, ampamp_type)) seen_equal = true;
            break;
        case CFMT_TOK_r_paren:
            parser->advance(context);
            // Advancing can finish a line and clear the closing token's predecessor.
            if (opening.previous && parser->describe(opening.previous).kind == CFMT_TOK_greater &&
                parser->describe(token.token).previous == opening.token)
                parser->finalize_type(opening.previous, CFMT_TT_TemplateCloser);
            return seen_equal;
        case CFMT_TOK_r_brace:
            return seen_equal;
        case CFMT_TOK_l_square:
            cfmt_try_lambda(parser);
            break;
        case CFMT_TOK_l_brace:
            parse_brace_or_block(parser);
            break;
        case CFMT_TOK_at:
            advance_then_braced_list(parser);
            break;
        case CFMT_TOK_equal:
            seen_equal = true;
            parser->advance(context);
            break;
        case CFMT_TOK_ampamp:
            if (ampamp_type != CFMT_TT_Unknown) parser->finalize_type(token.token, ampamp_type);
            parser->advance(context);
            break;
        default:
            parser->advance(context);
            break;
        }
    } while (!at_eof(parser));
    return seen_equal;
}

void cfmt_parse_square(const CFmtDelimiterParser *parser, bool lambda_intro)
{
    void *context = parser->context;
    if (!lambda_intro) {
        assert(parser->current(context).kind == CFMT_TOK_l_square);
        if (cfmt_try_lambda(parser)) return;
    }
    do {
        switch (parser->current(context).kind) {
        case CFMT_TOK_l_paren:
            cfmt_parse_parens(parser, CFMT_TT_Unknown);
            break;
        case CFMT_TOK_r_square:
            parser->advance(context);
            return;
        case CFMT_TOK_r_brace:
            return;
        case CFMT_TOK_l_square:
            cfmt_parse_square(parser, false);
            break;
        case CFMT_TOK_l_brace:
            parse_brace_or_block(parser);
            break;
        case CFMT_TOK_at:
        case CFMT_TOK_colon:
            advance_then_braced_list(parser);
            break;
        default:
            parser->advance(context);
            break;
        }
    } while (!at_eof(parser));
}

static CFmtDelimiterToken previous_non_comment(const CFmtDelimiterParser *parser, CFmtDelimiterToken token)
{
    while (token.previous) {
        token = parser->describe(token.previous);
        if (token.kind != CFMT_TOK_comment) return token;
    }
    return (CFmtDelimiterToken){0};
}

static bool parse_lambda_intro(const CFmtDelimiterParser *parser, CFmtDelimiterToken opening)
{
    void *context = parser->context;
    parser->advance(context);
    if (opening.previous) {
        CFmtDelimiterToken previous = parser->describe(opening.previous);
        CFmtDelimiterToken before = previous_non_comment(parser, previous);
        CFmtLambdaTraits previous_traits = parser->lambda_traits(previous.token);
        if (previous.kind == CFMT_TOK_star && before.token && parser->lambda_traits(before.token).type_name)
            return false;
        if (previous_traits.closes_scope &&
            (previous.kind != CFMT_TOK_r_paren || (before.kind != CFMT_TOK_greater && before.kind != CFMT_TOK_r_paren)))
            return false;
        if (previous_traits.identifier && previous.kind != CFMT_TOK_kw_return) return false;
    }

    // A structured binding such as auto [a, b] has no lambda introducer.
    CFmtDelimiterToken before = parser->describe(opening.token);
    do {
        before = previous_non_comment(parser, before);
    } while (before.kind == CFMT_TOK_kw_const || before.kind == CFMT_TOK_kw_volatile ||
             before.kind == CFMT_TOK_amp || before.kind == CFMT_TOK_ampamp);
    if (before.kind == CFMT_TOK_kw_auto) return false;

    CFmtDelimiterToken token = parser->current(context);
    if (token.kind == CFMT_TOK_l_square || parser->lambda_traits(token.token).literal) return false;
    if (token.kind == CFMT_TOK_r_square && parser->peek_non_comment(context) == CFMT_TOK_greater) return false;
    cfmt_parse_square(parser, true);
    return true;
}

bool cfmt_try_lambda(const CFmtDelimiterParser *parser)
{
    void *context = parser->context;
    CFmtDelimiterToken opening = parser->current(context);
    assert(opening.kind == CFMT_TOK_l_square);
    if (!parse_lambda_intro(parser, opening)) return false;
    void *arrow = NULL;
    bool template_parameters = false;
    for (CFmtDelimiterToken token = parser->current(context); ; token = parser->current(context)) {
        if (token.kind == CFMT_TOK_l_brace) {
            parser->finalize_type(token.token, CFMT_TT_LambdaLBrace);
            parser->finalize_type(opening.token, CFMT_TT_LambdaLSquare);
            if (arrow) parser->finalize_type(arrow, CFMT_TT_LambdaArrow);
            parser->child_block(context);
            return true;
        }
        CFmtLambdaTraits traits = parser->lambda_traits(token.token);
        if (traits.type_name || traits.attribute) {
            parser->advance(context);
            continue;
        }
        switch (token.kind) {
        case CFMT_TOK_l_paren:
            cfmt_parse_parens(parser, CFMT_TT_PointerOrReference);
            break;
        case CFMT_TOK_l_square:
            cfmt_parse_square(parser, false);
            break;
        case CFMT_TOK_less:
            if (token.previous && parser->describe(token.previous).kind == CFMT_TOK_r_square)
                template_parameters = true;
            parser->advance(context);
            break;
        case CFMT_TOK_kw_auto:
        case CFMT_TOK_kw_struct:
        case CFMT_TOK_kw_union:
        case CFMT_TOK_amp:
        case CFMT_TOK_star:
        case CFMT_TOK_kw_const:
        case CFMT_TOK_kw_constexpr:
        case CFMT_TOK_comma:
        case CFMT_TOK_greater:
        case CFMT_TOK_identifier:
        case CFMT_TOK_numeric_constant:
        case CFMT_TOK_coloncolon:
        case CFMT_TOK_kw_static:
            parser->advance(context);
            break;
        case CFMT_TOK_plus:
        case CFMT_TOK_minus:
        case CFMT_TOK_exclaim:
        case CFMT_TOK_tilde:
        case CFMT_TOK_slash:
        case CFMT_TOK_percent:
        case CFMT_TOK_lessless:
        case CFMT_TOK_pipe:
        case CFMT_TOK_pipepipe:
        case CFMT_TOK_ampamp:
        case CFMT_TOK_caret:
        case CFMT_TOK_equalequal:
        case CFMT_TOK_exclaimequal:
        case CFMT_TOK_greaterequal:
        case CFMT_TOK_lessequal:
        case CFMT_TOK_question:
        case CFMT_TOK_colon:
        case CFMT_TOK_ellipsis:
        case CFMT_TOK_kw_true:
        case CFMT_TOK_kw_false:
            if (!arrow && !template_parameters) return true;
            parser->advance(context);
            break;
        case CFMT_TOK_arrow:
            arrow = token.token;
            parser->advance(context);
            break;
        case CFMT_TOK_equal:
            if (!template_parameters) return true;
            parser->advance(context);
            break;
        default:
            return true;
        }
    }
}

bool cfmt_try_cpp_attributes(const CFmtDelimiterParser *parser, CFmtCursor *cursor)
{
    assert(parser->current(parser->context).kind == CFMT_TOK_l_square);
    size_t saved = cursor->position;
    uint16_t kind = parser->describe(cfmt_cursor_next(cursor)).kind;
    bool attribute = false;
    if (kind == CFMT_TOK_l_square) {
        while (kind != CFMT_TOK_eof && kind != CFMT_TOK_r_square)
            kind = parser->describe(cfmt_cursor_next(cursor)).kind;
        if (kind == CFMT_TOK_r_square && parser->describe(cfmt_cursor_next(cursor)).kind == CFMT_TOK_r_square)
            attribute = parser->describe(cfmt_cursor_next(cursor)).kind != CFMT_TOK_semi;
    }
    cfmt_cursor_seek(cursor, saved);
    if (attribute) cfmt_parse_square(parser, false);
    return attribute;
}
