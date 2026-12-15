#include "c_format_directives.h"
#include "c_format_token_fields.h"

#include "c_format_token_kind.h"

#include <assert.h>

static CFmtDelimiterToken current(const CFmtDelimiterParser *d)
{
    return d->current(d->context);
}

static void advance(const CFmtDelimiterParser *d)
{
    d->advance(d->context);
}

static void finish_directive(const CFmtDelimiterParser *d)
{
    while (current(d).kind != CFMT_TOK_eof) advance(d);
    d->flush_line(d->context);
}

static void parse_define(const CFmtDirectiveParser *parser)
{
    const CFmtBlockParser *blocks = parser->blocks;
    const CFmtDelimiterParser *d = blocks->delimiters;
    advance(d);
    CFmtTokenFields *name = current(d).token;
    if (!name->HasIdentifierInfo) {
        finish_directive(d);
        return;
    }
    // Macro names can be spelled like keywords.
    name->Kind = CFMT_TOK_identifier;
    name->HasIdentifierInfo = true;
    name->PPKind = CFMT_PP_none;
    advance(d);
    CFmtDelimiterToken token = current(d);
    const CFmtTokenFields *opening = token.token;
    if (token.kind == CFMT_TOK_l_paren && opening->WhitespaceStart == opening->WhitespaceEnd)
        cfmt_parse_parens(d, CFMT_TT_Unknown);
    d->flush_line(d->context);
    ++blocks->builder->line->level;
    blocks->builder->line->pp_level = (unsigned)(parser->branches->level + 1);
    blocks->builder->line->in_macro_body = true;
    cfmt_parse_file(blocks);
}

static void finish_branch(const CFmtDirectiveParser *parser)
{
    --parser->branches->level;
    finish_directive(parser->blocks->delimiters);
    ++parser->branches->level;
}

static void parse_directive_body(const CFmtDirectiveParser *parser)
{
    const CFmtDelimiterParser *d = parser->blocks->delimiters;
    advance(d);
    const CFmtTokenFields *token = current(d).token;
    uint8_t directive = token->HasIdentifierInfo ? token->PPKind : CFMT_PP_none;
    switch (directive) {
    case CFMT_PP_define:
        parse_define(parser);
        return;
    case CFMT_PP_if_:
    case CFMT_PP_ifdef:
    case CFMT_PP_ifndef: {
        advance(d);
        CFmtDelimiterToken argument = current(d);
        StrView text = ((const CFmtTokenFields *)argument.token)->TokenText;
        bool unreachable = directive == CFMT_PP_if_
            ? argument.kind == CFMT_TOK_kw_false || sv_eq_cstr(text, "0")
            : directive == CFMT_PP_ifdef && sv_eq_cstr(text, "SWIG");
        cfmt_branches_start(parser->branches, unreachable);
        finish_branch(parser);
        return;
    }
    case CFMT_PP_else_:
    case CFMT_PP_elif:
    case CFMT_PP_elifdef:
    case CFMT_PP_elifndef:
        cfmt_branches_alternative(parser->branches);
        finish_branch(parser);
        return;
    case CFMT_PP_endif:
        cfmt_branches_end(parser->branches);
        break;
    case CFMT_PP_pragma:
        parser->blocks->builder->line->in_pragma_directive = true;
        break;
    case CFMT_PP_error:
    case CFMT_PP_warning:
        advance(d);
        if (current(d).kind != CFMT_TOK_eof)
            d->finalize_type(current(d).token, CFMT_TT_AfterPPDirective);
        break;
    default:
        break;
    }
    finish_directive(d);
}

void cfmt_parse_directive(const CFmtDirectiveParser *parser)
{
    const CFmtBlockParser *blocks = parser->blocks;
    const CFmtDelimiterParser *d = blocks->delimiters;
    assert(current(d).kind == CFMT_TOK_hash);
    CFmtUnwrappedLine *line = blocks->builder->line;
    unsigned level = line->level;
    CFmtMacroCursor scope;
    CFmtTokenFields fake_eof = cfmt_token_fields(NULL);
    fake_eof.Kind = CFMT_TOK_eof;
    cfmt_cursor_enter_macro(blocks->cursor, &scope, &fake_eof);
    line->level = 0;
    line->in_pp_directive = true;
    parse_directive_body(parser);
    blocks->set_current(d->context, cfmt_cursor_leave_macro(blocks->cursor));
    line->in_pp_directive = false;
    line->in_macro_body = false;
    line->level = level;
    cfmt_token_fields_free(&fake_eof);
}
