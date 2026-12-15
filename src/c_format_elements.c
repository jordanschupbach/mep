#include "c_format_elements.h"

#include "c_format_token_kind.h"

static CFmtDelimiterToken current(const CFmtDelimiterParser *parser)
{
    return parser->current(parser->context);
}

static uint16_t kind(const CFmtDelimiterParser *parser)
{
    return current(parser).kind;
}

static void advance(const CFmtDelimiterParser *parser)
{
    parser->advance(parser->context);
}

static void flush(const CFmtDelimiterParser *parser)
{
    parser->flush_line(parser->context);
}

static void mark(const CFmtDelimiterParser *parser, uint8_t type)
{
    parser->finalize_type(current(parser).token, type);
}

static bool c78_type(uint16_t kind)
{
    switch (kind) {
    case CFMT_TOK_kw_char:
    case CFMT_TOK_kw_short:
    case CFMT_TOK_kw_int:
    case CFMT_TOK_kw_long:
    case CFMT_TOK_kw_unsigned:
    case CFMT_TOK_kw_float:
    case CFMT_TOK_kw_double:
    case CFMT_TOK_identifier:
        return true;
    default:
        return false;
    }
}

static bool c78_parameter(const CFmtElementParser *parser, CFmtDelimiterToken function)
{
    const CFmtDelimiterParser *d = parser->blocks->delimiters;
    function = d->describe(function.token);
    if (function.kind != CFMT_TOK_identifier || !function.previous) return false;
    uint16_t before = d->describe(function.previous).kind;
    if (before != CFMT_TOK_star && !c78_type(before)) return false;
    CFmtDelimiterToken token = current(d);
    if (!c78_type(token.kind) && token.kind != CFMT_TOK_kw_register &&
        token.kind != CFMT_TOK_kw_struct && token.kind != CFMT_TOK_kw_union) return false;
    void *next = cfmt_cursor_peek(parser->blocks->cursor, true);
    if (d->describe(next).kind != CFMT_TOK_star && !parser->describe(next).identifier) return false;
    if (!token.previous) return false;
    CFmtDelimiterToken paren = d->describe(token.previous);
    if (paren.kind != CFMT_TOK_r_paren || !paren.previous) return false;
    CFmtDelimiterToken name = d->describe(paren.previous);
    if (name.kind != CFMT_TOK_identifier || !name.previous) return false;
    uint16_t before_name = d->describe(name.previous).kind;
    return before_name == CFMT_TOK_l_paren || before_name == CFMT_TOK_comma;
}

static bool token_can_start_line(uint16_t kind)
{
    switch (kind) {
    case CFMT_TOK_semi: case CFMT_TOK_l_brace: case CFMT_TOK_period: case CFMT_TOK_arrow:
    case CFMT_TOK_less: case CFMT_TOK_greater: case CFMT_TOK_slash: case CFMT_TOK_percent:
    case CFMT_TOK_lessless: case CFMT_TOK_greatergreater: case CFMT_TOK_equal: case CFMT_TOK_plusequal:
    case CFMT_TOK_minusequal: case CFMT_TOK_starequal: case CFMT_TOK_slashequal: case CFMT_TOK_percentequal:
    case CFMT_TOK_ampequal: case CFMT_TOK_pipeequal: case CFMT_TOK_caretequal:
    case CFMT_TOK_greatergreaterequal: case CFMT_TOK_lesslessequal: case CFMT_TOK_colon:
        return false;
    default:
        return true;
    }
}

static bool is_all_upper(StrView text)
{
    for (size_t i = 0; i < text.len; ++i)
        if (text.ptr[i] >= 'a' && text.ptr[i] <= 'z') return false;
    return true;
}

static void statement_macro(const CFmtDelimiterParser *d)
{
    advance(d);
    if (kind(d) == CFMT_TOK_l_paren) cfmt_parse_parens(d, CFMT_TT_Unknown);
    if (kind(d) == CFMT_TOK_semi) advance(d);
    flush(d);
}

static bool module_import(const CFmtElementParser *parser)
{
    const CFmtDelimiterParser *d = parser->blocks->delimiters;
    void *next = cfmt_cursor_peek(parser->blocks->cursor, true);
    uint16_t next_kind = d->describe(next).kind;
    if (!parser->describe(next).identifier && next_kind != CFMT_TOK_colon &&
        next_kind != CFMT_TOK_less && next_kind != CFMT_TOK_string_literal) return false;
    advance(d);
    while (kind(d) != CFMT_TOK_eof) {
        if (kind(d) == CFMT_TOK_less) {
            advance(d);
            while (kind(d) != CFMT_TOK_semi && kind(d) != CFMT_TOK_greater && kind(d) != CFMT_TOK_eof) {
                CFmtDelimiterToken token = current(d);
                if (token.kind != CFMT_TOK_comment && !sv_starts_with(parser->describe(token.token).text, SV_LIT("//")))
                    mark(d, CFMT_TT_ImplicitStringLiteral);
                advance(d);
            }
        }
        if (kind(d) == CFMT_TOK_semi) {
            advance(d);
            break;
        }
        advance(d);
    }
    flush(d);
    return true;
}

static bool enum_macro(StrView text)
{
    return sv_eq_cstr(text, "NS_ENUM") || sv_eq_cstr(text, "NS_OPTIONS") || sv_eq_cstr(text, "CF_ENUM") ||
           sv_eq_cstr(text, "CF_OPTIONS") || sv_eq_cstr(text, "CF_CLOSED_ENUM") || sv_eq_cstr(text, "NS_CLOSED_ENUM");
}

static bool dispatch(const CFmtElementParser *parser, bool *do_while, bool *label)
{
    const CFmtBlockParser *blocks = parser->blocks;
    const CFmtDelimiterParser *d = blocks->delimiters;
    switch (kind(d)) {
    case CFMT_TOK_kw_asm:
        advance(d);
        if (kind(d) == CFMT_TOK_l_brace) {
            mark(d, CFMT_TT_InlineASMBrace);
            advance(d);
            while (kind(d) != CFMT_TOK_eof) {
                if (kind(d) == CFMT_TOK_r_brace) {
                    mark(d, CFMT_TT_InlineASMBrace);
                    advance(d);
                    flush(d);
                    break;
                }
                parser->finalize(current(d).token);
                advance(d);
            }
        }
        break;
    case CFMT_TOK_kw_if:
        cfmt_parse_if(parser->statements);
        return true;
    case CFMT_TOK_kw_for:
    case CFMT_TOK_kw_while:
        cfmt_parse_for_or_while(parser->statements);
        return true;
    case CFMT_TOK_kw_do:
        cfmt_parse_do_while(parser->statements);
        if (do_while) *do_while = true;
        return true;
    case CFMT_TOK_kw_switch:
        cfmt_parse_switch(parser->statements);
        return true;
    case CFMT_TOK_kw_default:
        advance(d);
        if (kind(d) == CFMT_TOK_colon) {
            mark(d, CFMT_TT_CaseLabelColon);
            cfmt_parse_label(parser->statements, false);
            return true;
        }
        break;
    case CFMT_TOK_kw_case:
        cfmt_parse_case(parser->statements);
        return true;
    case CFMT_TOK_kw_goto:
        advance(d);
        if (kind(d) == CFMT_TOK_kw_case) advance(d);
        break;
    case CFMT_TOK_kw___try:
        cfmt_parse_try(parser->statements);
        return true;
    case CFMT_TOK_kw_extern:
        advance(d);
        if (kind(d) == CFMT_TOK_string_literal) {
            advance(d);
            if (kind(d) == CFMT_TOK_l_brace) {
                if (parser->wrap_extern) flush(d);
                cfmt_parse_block(blocks, true, parser->wrap_extern ? 1 : 0, true);
                flush(d);
                return true;
            }
        }
        break;
    case CFMT_TOK_kw_inline:
        advance(d);
        break;
    case CFMT_TOK_identifier: {
        CFmtElementToken token = parser->describe(current(d).token);
        if (token.type == CFMT_TT_ForEachMacro) {
            cfmt_parse_for_or_while(parser->statements);
            return true;
        }
        if (sv_eq_cstr(token.text, "import") && module_import(parser)) return true;
        if (sv_eq_cstr(token.text, "signals") || sv_eq_cstr(token.text, "Q_SIGNALS") ||
            sv_eq_cstr(token.text, "slots") || sv_eq_cstr(token.text, "Q_SLOTS")) {
            advance(d);
            if (kind(d) == CFMT_TOK_colon) {
                advance(d);
                flush(d);
                return true;
            }
        }
        if (parser->describe(current(d).token).type == CFMT_TT_StatementMacro) {
            statement_macro(d);
            return true;
        }
        void *next = cfmt_cursor_peek(blocks->cursor, false);
        if (d->describe(next).kind == CFMT_TOK_colon && !blocks->builder->line->must_be_declaration) {
            advance(d);
            if ((!blocks->builder->line->in_macro_body || blocks->builder->destination->len > 1) &&
                blocks->builder->line->tokens.len)
                parser->break_before(blocks->builder->line->tokens.items[0].token);
            mark(d, CFMT_TT_GotoLabelColon);
            cfmt_parse_label(parser->statements, !parser->indent_goto_labels);
            if (label) *label = true;
            return true;
        }
        break;
    }
    default:
        break;
    }
    return false;
}

static bool parse_identifier(const CFmtElementParser *parser, void *token)
{
    const CFmtDelimiterParser *d = parser->blocks->delimiters;
    CFmtElementToken info = parser->describe(token);
    if (info.type == CFMT_TT_StatementMacro) {
        statement_macro(d);
        return true;
    }
    advance(d);
    CFmtUnwrappedLine *line = parser->blocks->builder->line;
    size_t i = 0;
    while (i < line->tokens.len && d->describe(line->tokens.items[i].token).kind == CFMT_TOK_comment) ++i;
    if (i == line->tokens.len || i + 1 != line->tokens.len) return false;

    bool function_like = kind(d) == CFMT_TOK_l_paren;
    if (function_like) cfmt_parse_parens(d, CFMT_TT_Unknown);
    uint16_t next = kind(d);
    if (parser->followed_by_newline(d->context) &&
        (info.text.len >= 5 || (function_like && next != CFMT_TOK_l_paren)) &&
        token_can_start_line(next) && is_all_upper(info.text)) {
        if (parser->describe(token).type != CFMT_TT_UntouchableMacroFunc)
            d->finalize_type(token, CFMT_TT_FunctionLikeOrFreestandingMacro);
        flush(d);
        return true;
    }
    return false;
}

static void mark_previous_brace(const CFmtDelimiterParser *d, uint8_t type)
{
    void *previous = current(d).previous;
    while (previous) {
        CFmtDelimiterToken token = d->describe(previous);
        if (token.kind != CFMT_TOK_comment) {
            if (token.kind == CFMT_TOK_r_brace) d->finalize_type(previous, type);
            return;
        }
        previous = token.previous;
    }
}

static bool enum_header_token(const CFmtElementParser *parser, CFmtDelimiterToken token)
{
    switch (token.kind) {
    case CFMT_TOK_colon: case CFMT_TOK_coloncolon: case CFMT_TOK_less: case CFMT_TOK_greater:
    case CFMT_TOK_comma: case CFMT_TOK_question: case CFMT_TOK_l_square:
        return true;
    default:
        return parser->describe(token.token).identifier;
    }
}

static void parse_enum(const CFmtElementParser *parser)
{
    const CFmtBlockParser *blocks = parser->blocks;
    const CFmtDelimiterParser *d = blocks->delimiters;
    if (kind(d) == CFMT_TOK_kw_enum) advance(d);
    if (kind(d) == CFMT_TOK_kw_struct) advance(d);
    while (kind(d) == CFMT_TOK_l_square) {
        if (!cfmt_try_cpp_attributes(d, blocks->cursor)) return;
    }
    while (enum_header_token(parser, current(d))) {
        advance(d);
        if (kind(d) == CFMT_TOK_l_paren) cfmt_parse_parens(d, CFMT_TT_Unknown);
        if (kind(d) == CFMT_TOK_identifier) {
            advance(d);
            if (kind(d) == CFMT_TOK_identifier) return;
        }
    }
    if (kind(d) != CFMT_TOK_l_brace) return;
    mark(d, CFMT_TT_EnumLBrace);
    blocks->set_brace(current(d).token, CFMT_BRACE_BLOCK);
    if (!d->single_line_enums && parser->wrap_enum) flush(d);
    advance(d);
    if (!d->single_line_enums) {
        flush(d);
        ++blocks->builder->line->level;
    }
    bool valid = cfmt_parse_braced_list(d, false, true);
    if (!d->single_line_enums) --blocks->builder->line->level;
    if (!valid) {
        if (kind(d) == CFMT_TOK_semi) advance(d);
        flush(d);
    }
    mark_previous_brace(d, CFMT_TT_EnumRBrace);
}

static bool non_macro_identifier(const CFmtElementParser *parser, void *token)
{
    const CFmtDelimiterParser *d = parser->blocks->delimiters;
    return token && d->describe(token).kind == CFMT_TOK_identifier && !is_all_upper(parser->describe(token).text);
}

static bool record_header_token(const CFmtElementParser *parser, CFmtDelimiterToken token)
{
    switch (token.kind) {
    case CFMT_TOK_identifier: case CFMT_TOK_coloncolon: case CFMT_TOK_hashhash:
    case CFMT_TOK_kw_alignas: case CFMT_TOK_l_square:
        return true;
    default:
        return parser->blocks->is_attribute(token.token);
    }
}

static bool record_list_init(const CFmtDelimiterParser *d, void *name, bool derived)
{
    if (!name || derived) return false;
    void *previous = current(d).previous;
    while (previous) {
        CFmtDelimiterToken token = d->describe(previous);
        if (token.kind != CFMT_TOK_comment)
            return previous != name && token.kind == CFMT_TOK_identifier && cfmt_try_braced_list(d);
        previous = token.previous;
    }
    return false;
}

static void parse_record(const CFmtElementParser *parser)
{
    const CFmtBlockParser *blocks = parser->blocks;
    const CFmtDelimiterParser *d = blocks->delimiters;
    CFmtDelimiterToken initial = current(d);
    advance(d);
    void *name = NULL;
    bool derived = false;
    for (CFmtDelimiterToken token = current(d); record_header_token(parser, token); token = current(d)) {
        if (token.kind == CFMT_TOK_l_square && cfmt_try_cpp_attributes(d, blocks->cursor)) continue;
        advance(d);
        switch (kind(d)) {
        case CFMT_TOK_l_paren:
            if (!non_macro_identifier(parser, token.token) || d->describe(token.token).previous == initial.token)
                cfmt_parse_parens(d, CFMT_TT_Unknown);
            break;
        case CFMT_TOK_coloncolon:
        case CFMT_TOK_hashhash:
            break;
        default:
            if (!name && d->describe(token.token).kind == CFMT_TOK_identifier) {
                CFmtElementToken info = parser->describe(token.token);
                if (info.type != CFMT_TT_AttributeMacro && (info.text.len == 1 || !is_all_upper(info.text)))
                    name = token.token;
            }
            break;
        }
    }

    if (kind(d) == CFMT_TOK_colon || kind(d) == CFMT_TOK_less) {
        int angles = 0;
        do {
            CFmtDelimiterToken token = current(d);
            if (token.kind == CFMT_TOK_less) ++angles;
            else if (token.kind == CFMT_TOK_greater) --angles;
            if (angles == 0) {
                if (token.kind == CFMT_TOK_colon) {
                    derived = true;
                } else if (!derived && token.kind == CFMT_TOK_identifier && token.previous &&
                           d->describe(token.previous).kind == CFMT_TOK_coloncolon) {
                    name = token.token;
                } else if (token.kind == CFMT_TOK_l_paren && non_macro_identifier(parser, token.previous)) {
                    break;
                }
            }
            if (token.kind == CFMT_TOK_l_brace) {
                if (angles == 0 && record_list_init(d, name, derived)) return;
                cfmt_calculate_brace_types(blocks, true);
                if (!cfmt_try_braced_list(d)) break;
                token = current(d);
            }
            if (token.kind == CFMT_TOK_l_square) {
                uint16_t previous = token.previous ? d->describe(token.previous).kind : CFMT_TOK_unknown;
                bool type_or_identifier = token.previous &&
                    (previous == CFMT_TOK_kw_auto || previous == CFMT_TOK_identifier ||
                     parser->describe(token.previous).type_name);
                if (previous != CFMT_TOK_r_paren && !type_or_identifier) {
                    if (!cfmt_try_lambda(d)) continue;
                } else {
                    cfmt_parse_square(d, false);
                    continue;
                }
            }
            if (kind(d) == CFMT_TOK_semi) return;
            advance(d);
        } while (kind(d) != CFMT_TOK_eof);
    }
    if (kind(d) != CFMT_TOK_l_brace || record_list_init(d, name, derived)) return;
    if (name) d->finalize_type(name, CFMT_TT_ClassHeadName);
    bool is_struct = initial.kind == CFMT_TOK_kw_struct;
    bool is_union = initial.kind == CFMT_TOK_kw_union;
    mark(d, is_struct ? CFMT_TT_StructLBrace : is_union ? CFMT_TT_UnionLBrace : CFMT_TT_RecordLBrace);
    if ((is_struct && parser->wrap_struct) || (is_union && parser->wrap_union)) flush(d);
    cfmt_parse_block(blocks, true, 1, false);
    mark_previous_brace(d, is_struct ? CFMT_TT_StructRBrace : is_union ? CFMT_TT_UnionRBrace : CFMT_TT_RecordRBrace);
}

void cfmt_parse_element(const CFmtElementParser *parser, const void *opening, bool *do_while, bool *label)
{
    const CFmtBlockParser *blocks = parser->blocks;
    const CFmtDelimiterParser *d = blocks->delimiters;
    while (kind(d) == CFMT_TOK_l_square && cfmt_try_cpp_attributes(d, blocks->cursor)) {}
    if (dispatch(parser, do_while, label)) return;
    while (kind(d) != CFMT_TOK_eof) {
        CFmtDelimiterToken token = current(d);
        CFmtDelimiterToken prev = token.previous ? d->describe(token.previous) : (CFmtDelimiterToken){0};
        switch (token.kind) {
        case CFMT_TOK_at:
        case CFMT_TOK_equal:
            advance(d);
            if (kind(d) == CFMT_TOK_l_brace) {
                advance(d);
                cfmt_parse_braced_list(d, false, false);
            }
            break;
        case CFMT_TOK_kw_enum:
            if (prev.kind == CFMT_TOK_less || prev.kind == CFMT_TOK_arrow || prev.kind == CFMT_TOK_comma)
                advance(d);
            else
                parse_enum(parser);
            break;
        case CFMT_TOK_kw_typedef: {
            advance(d);
            CFmtElementToken info = parser->describe(current(d).token);
            if (info.identifier && enum_macro(info.text)) parse_enum(parser);
            break;
        }
        case CFMT_TOK_kw_struct:
        case CFMT_TOK_kw_union:
            parse_record(parser);
            break;
        case CFMT_TOK_semi:
            advance(d);
            flush(d);
            return;
        case CFMT_TOK_r_brace:
            flush(d);
            return;
        case CFMT_TOK_l_paren:
            cfmt_parse_parens(d, CFMT_TT_Unknown);
            if (!opening && prev.token && kind(d) != CFMT_TOK_eof && c78_parameter(parser, prev)) {
                flush(d);
                return;
            }
            break;
        case CFMT_TOK_caret:
            while (prev.kind == CFMT_TOK_comment && prev.previous) prev = d->describe(prev.previous);
            advance(d);
            if (prev.kind == CFMT_TOK_identifier) break;
            if (kind(d) == CFMT_TOK_identifier || parser->describe(current(d).token).type_name) {
                advance(d);
                while (kind(d) == CFMT_TOK_star) advance(d);
            }
            if (kind(d) == CFMT_TOK_l_paren) cfmt_parse_parens(d, CFMT_TT_Unknown);
            if (kind(d) == CFMT_TOK_l_brace) cfmt_parse_child_block(blocks);
            break;
        case CFMT_TOK_l_brace:
            if (cfmt_try_braced_list(d)) break;
            if (parser->wrap_function) flush(d);
            if (!prev.token || parser->describe(prev.token).type != CFMT_TT_TypeDeclarationParen)
                mark(d, CFMT_TT_FunctionLBrace);
            cfmt_parse_block(blocks, false, 1, true);
            flush(d);
            return;
        case CFMT_TOK_identifier:
            if (parse_identifier(parser, token.token)) return;
            break;
        case CFMT_TOK_l_square:
            cfmt_parse_square(d, false);
            break;
        case CFMT_TOK_kw_case:
            cfmt_parse_case(parser->statements);
            break;
        case CFMT_TOK_greater:
            advance(d);
            if (kind(d) == CFMT_TOK_l_brace && current(d).previous)
                d->finalize_type(current(d).previous, CFMT_TT_TemplateCloser);
            break;
        default:
            advance(d);
            break;
        }
    }
}
