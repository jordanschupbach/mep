#include "c_format_statements.h"

#include "c_format_token_kind.h"

#include <assert.h>

static uint16_t kind(const CFmtStatementParser *parser)
{
    return parser->delimiters->current(parser->delimiters->context).kind;
}

static void advance(const CFmtStatementParser *parser)
{
    parser->delimiters->advance(parser->delimiters->context);
}

static void flush(const CFmtStatementParser *parser)
{
    parser->delimiters->flush_line(parser->delimiters->context);
}

static void parens(const CFmtStatementParser *parser)
{
    cfmt_parse_parens(parser->delimiters, CFMT_TT_Unknown);
}

static void mark(const CFmtStatementParser *parser, uint8_t type)
{
    const CFmtDelimiterParser *delimiters = parser->delimiters;
    delimiters->finalize_type(delimiters->current(delimiters->context).token, type);
}

static void element(const CFmtStatementParser *parser)
{
    parser->structural_element(parser->delimiters->context);
}

static void parse_unbraced(const CFmtStatementParser *parser, bool flush_at_eof)
{
    flush(parser);
    ++parser->builder->line->level;
    ++parser->builder->line->unbraced_body_level;
    element(parser);
    --parser->builder->line->unbraced_body_level;
    if (flush_at_eof && kind(parser) == CFMT_TOK_eof) flush(parser);
    --parser->builder->line->level;
}

static void parse_control_block(const CFmtStatementParser *parser, uint8_t open_type, uint8_t close_type)
{
    mark(parser, open_type);
    unsigned level = parser->builder->line->level;
    void *context = parser->delimiters->context;
    parser->block(context);
    parser->builder->line->level = level;
    parser->mark_previous_right_brace(context, close_type);
}

void cfmt_parse_if(const CFmtStatementParser *parser)
{
    assert(kind(parser) == CFMT_TOK_kw_if);
    void *context = parser->delimiters->context;
    advance(parser);
    if (kind(parser) == CFMT_TOK_exclaim) advance(parser);
    if (kind(parser) == CFMT_TOK_kw_constexpr || kind(parser) == CFMT_TOK_identifier) advance(parser);
    if (kind(parser) == CFMT_TOK_l_paren) {
        mark(parser, CFMT_TT_ConditionLParen);
        parens(parser);
    }
    parser->attributes(context);
    bool needs_line = false;
    if (kind(parser) == CFMT_TOK_l_brace) {
        parse_control_block(parser, CFMT_TT_ControlStatementLBrace, CFMT_TT_ControlStatementRBrace);
        if (parser->wrap_before_else) flush(parser);
        else needs_line = true;
    } else {
        parse_unbraced(parser, false);
    }
    if (kind(parser) != CFMT_TOK_kw_else) {
        if (needs_line) flush(parser);
        return;
    }

    advance(parser);
    parser->attributes(context);
    if (kind(parser) == CFMT_TOK_l_brace) {
        parse_control_block(parser, CFMT_TT_ElseLBrace, CFMT_TT_ElseRBrace);
        flush(parser);
    } else if (kind(parser) == CFMT_TOK_kw_if) {
        bool follows_comment = parser->previous_kind(context) == CFMT_TOK_comment;
        if (follows_comment) {
            flush(parser);
            ++parser->builder->line->level;
        }
        cfmt_parse_if(parser);
        if (follows_comment) --parser->builder->line->level;
    } else {
        parse_unbraced(parser, true);
    }
}

void cfmt_parse_try(const CFmtStatementParser *parser)
{
    void *context = parser->delimiters->context;
    advance(parser);
    bool needs_line = false;
    if (kind(parser) == CFMT_TOK_l_brace) {
        unsigned level = parser->builder->line->level;
        parser->block(context);
        parser->builder->line->level = level;
        needs_line = true;
    } else {
        flush(parser);
        ++parser->builder->line->level;
        element(parser);
        --parser->builder->line->level;
    }
    for (;;) {
        if (kind(parser) == CFMT_TOK_at) advance(parser);
        if (kind(parser) != CFMT_TOK_kw___finally && !parser->is_except(context)) break;
        advance(parser);
        while (kind(parser) != CFMT_TOK_l_brace) {
            uint16_t token = kind(parser);
            if (token == CFMT_TOK_l_paren) {
                parens(parser);
                continue;
            }
            if (token == CFMT_TOK_semi || token == CFMT_TOK_r_brace || token == CFMT_TOK_eof) return;
            advance(parser);
        }
        parser->builder->line->must_be_declaration = false;
        unsigned level = parser->builder->line->level;
        parser->block(context);
        parser->builder->line->level = level;
        needs_line = true;
    }
    if (needs_line) flush(parser);
}

static void parse_loop_body(const CFmtStatementParser *parser, bool wrap_right_brace)
{
    if (kind(parser) == CFMT_TOK_l_brace) {
        parse_control_block(parser, CFMT_TT_ControlStatementLBrace, CFMT_TT_ControlStatementRBrace);
        if (wrap_right_brace) flush(parser);
    } else {
        parse_unbraced(parser, false);
    }
}

void cfmt_parse_for_or_while(const CFmtStatementParser *parser)
{
    void *context = parser->delimiters->context;
    advance(parser);
    if (kind(parser) == CFMT_TOK_l_paren) parens(parser);
    if (parser->single_line_loops && kind(parser) == CFMT_TOK_semi &&
        parser->previous_kind(context) == CFMT_TOK_r_paren) {
        advance(parser);
        flush(parser);
        return;
    }
    parser->attributes(context);
    parse_loop_body(parser, true);
}

void cfmt_parse_do_while(const CFmtStatementParser *parser)
{
    advance(parser);
    parse_loop_body(parser, parser->wrap_before_while);
    if (kind(parser) != CFMT_TOK_kw_while) {
        flush(parser);
        return;
    }
    mark(parser, CFMT_TT_DoWhile);
    advance(parser);
    element(parser);
}

void cfmt_parse_label(const CFmtStatementParser *parser, bool left_align)
{
    void *context = parser->delimiters->context;
    advance(parser);
    CFmtUnwrappedLine *line = parser->builder->line;
    unsigned line_level = line->level;
    if (left_align)
        line->level = 0;
    else if (line->level > 1 || (!line->in_pp_directive && line->level > 0))
        --line->level;
    if (!parser->has_pending_comments(context) && kind(parser) == CFMT_TOK_l_brace) {
        unsigned level = line->level;
        if (parser->wrap_after_case_label) flush(parser);
        parser->block(context);
        if (kind(parser) == CFMT_TOK_kw_break) element(parser);
        flush(parser);
        parser->builder->line->level = level;
    } else {
        if (kind(parser) == CFMT_TOK_semi) advance(parser);
        flush(parser);
    }
    parser->builder->line->level = line_level;
    if (kind(parser) != CFMT_TOK_l_brace) {
        element(parser);
        flush(parser);
    }
}

void cfmt_parse_case(const CFmtStatementParser *parser)
{
    assert(kind(parser) == CFMT_TOK_kw_case);
    do {
        advance(parser);
        if (kind(parser) == CFMT_TOK_colon) {
            mark(parser, CFMT_TT_CaseLabelColon);
            break;
        }
    } while (kind(parser) != CFMT_TOK_eof);
    cfmt_parse_label(parser, false);
}

void cfmt_parse_switch(const CFmtStatementParser *parser)
{
    advance(parser);
    if (kind(parser) == CFMT_TOK_l_paren) parens(parser);
    if (kind(parser) == CFMT_TOK_l_brace) {
        parse_control_block(parser, CFMT_TT_ControlStatementLBrace, CFMT_TT_ControlStatementRBrace);
        flush(parser);
    } else {
        flush(parser);
        ++parser->builder->line->level;
        element(parser);
        --parser->builder->line->level;
    }
}
