#include "c_format_blocks.h"

#include "c_format_token_kind.h"

#include <assert.h>

typedef struct BracePair {
    void *opening, *before_opening;
} BracePair;

typedef ARRAY(BracePair) BraceStack;

void cfmt_declaration_enter(CFmtDeclarationStack *stack, CFmtUnwrappedLine *line, bool declaration)
{
    line->must_be_declaration = declaration;
    array_push(stack, declaration);
}

void cfmt_declaration_leave(CFmtDeclarationStack *stack, CFmtUnwrappedLine *line)
{
    --stack->len;
    line->must_be_declaration = !stack->len || array_last(stack);
}

void cfmt_declaration_free(CFmtDeclarationStack *stack)
{
    array_free(stack);
}

static CFmtDelimiterToken current(const CFmtBlockParser *parser)
{
    return parser->delimiters->current(parser->delimiters->context);
}

static void advance(const CFmtBlockParser *parser, int level)
{
    parser->advance_level(parser->delimiters->context, level);
}

static void flush(const CFmtBlockParser *parser)
{
    parser->delimiters->flush_line(parser->delimiters->context);
}

static bool braced_list(const CFmtBlockParser *parser, BracePair pair, size_t depth,
                        void *previous, void **next, bool expect_class_body)
{
    if (parser->traits(pair.opening).enum_open) return false;
    CFmtDelimiterToken after = parser->delimiters->describe(*next);
    CFmtDelimiterToken before = parser->delimiters->describe(previous);
    CFmtBraceTraits next_traits = parser->traits(after.token);
    CFmtBraceTraits before_traits = parser->traits(before.token);
    bool objc_method = (after.kind == CFMT_TOK_plus || after.kind == CFMT_TOK_minus) && next_traits.column == 0;
    bool list = parser->traits(pair.opening).init_open || before_traits.literal ||
                after.kind == CFMT_TOK_l_paren || after.kind == CFMT_TOK_arrow ||
                after.kind == CFMT_TOK_comma || after.kind == CFMT_TOK_period || after.kind == CFMT_TOK_colon ||
                after.kind == CFMT_TOK_r_paren || after.kind == CFMT_TOK_r_square || after.kind == CFMT_TOK_ellipsis;
    if (after.kind == CFMT_TOK_l_brace && pair.before_opening) {
        uint16_t kind = parser->delimiters->describe(pair.before_opening).kind;
        list = list || kind == CFMT_TOK_identifier || kind == CFMT_TOK_greater;
    }
    list = list || (after.kind == CFMT_TOK_identifier && before.kind != CFMT_TOK_semi &&
                    before.kind != CFMT_TOK_r_brace && before.kind != CFMT_TOK_l_brace);
    list = list || (after.kind == CFMT_TOK_semi && (!expect_class_body || depth != 1)) ||
           (next_traits.binary_operator && !objc_method);
    if (after.kind == CFMT_TOK_l_square) {
        *next = cfmt_cursor_next(parser->cursor);
        after = parser->delimiters->describe(*next);
        list = after.kind != CFMT_TOK_l_square;
    }
    CFmtDelimiterToken opening = current(parser);
    if (parser->builder->line->in_macro_body && previous != opening.token && !opening.previous &&
        after.kind == CFMT_TOK_eof && before.kind != CFMT_TOK_semi && before_traits.brace != CFMT_BRACE_BLOCK &&
        before.kind != CFMT_TOK_colon)
        list = true;
    return list;
}

static void *next_brace_token(const CFmtBlockParser *parser)
{
    void *next = cfmt_cursor_next_non_comment(parser->cursor);
    if (parser->builder->line->in_macro_body) return next;
    while (parser->delimiters->describe(next).kind == CFMT_TOK_hash) {
        next = cfmt_cursor_next(parser->cursor);
        if (parser->traits(next).directive_stops_scan) break;
        do {
            next = cfmt_cursor_next(parser->cursor);
        } while (!parser->traits(next).unescaped_newline && parser->delimiters->describe(next).kind != CFMT_TOK_eof);
        while (parser->delimiters->describe(next).kind == CFMT_TOK_comment)
            next = cfmt_cursor_next(parser->cursor);
    }
    return next;
}

void cfmt_calculate_brace_types(const CFmtBlockParser *parser, bool expect_class_body)
{
    size_t saved = parser->cursor->position;
    CFmtDelimiterToken token = current(parser);
    void *previous = token.previous;
    BraceStack stack = ARRAY_INIT;
    do {
        void *next = next_brace_token(parser);
        switch (token.kind) {
        case CFMT_TOK_l_brace:
            parser->set_brace(token.token, CFMT_BRACE_UNKNOWN);
            array_push(&stack, ((BracePair){token.token, previous}));
            break;
        case CFMT_TOK_r_brace:
            if (stack.len) {
                BracePair pair = array_pop(&stack);
                if (parser->traits(pair.opening).brace == CFMT_BRACE_UNKNOWN) {
                    bool list = braced_list(parser, pair, stack.len + 1, previous, &next, expect_class_body);
                    CFmtBraceKind brace = list ? CFMT_BRACE_INITIALIZER : CFMT_BRACE_BLOCK;
                    parser->set_brace(token.token, brace);
                    parser->set_brace(pair.opening, brace);
                }
            }
            break;
        case CFMT_TOK_identifier:
        case CFMT_TOK_at:
        case CFMT_TOK_semi:
        case CFMT_TOK_kw_if:
        case CFMT_TOK_kw_while:
        case CFMT_TOK_kw_for:
        case CFMT_TOK_kw_switch:
        case CFMT_TOK_kw___try:
            if ((token.kind != CFMT_TOK_identifier || parser->traits(token.token).statement_macro) &&
                stack.len && parser->traits(array_last(&stack).opening).brace == CFMT_BRACE_UNKNOWN)
                parser->set_brace(array_last(&stack).opening, CFMT_BRACE_BLOCK);
            break;
        default:
            break;
        }
        previous = token.token;
        token = parser->delimiters->describe(next);
    } while (token.kind != CFMT_TOK_eof && stack.len);
    for (size_t i = 0; i < stack.len; ++i) {
        void *opening = stack.items[i].opening;
        if (parser->traits(opening).brace == CFMT_BRACE_UNKNOWN) parser->set_brace(opening, CFMT_BRACE_BLOCK);
    }
    array_free(&stack);
    parser->set_current(parser->delimiters->context, cfmt_cursor_seek(parser->cursor, saved));
}

void cfmt_parse_file(const CFmtBlockParser *parser)
{
    CFmtUnwrappedLine *line = parser->builder->line;
    cfmt_declaration_enter(parser->declarations, line, !line->in_pp_directive);
    cfmt_parse_level(parser, NULL);
    parser->flush_comments(parser->delimiters->context, true);
    flush(parser);
    cfmt_declaration_leave(parser->declarations, line);
}

void cfmt_parse_level(const CFmtBlockParser *parser, const void *opening)
{
    void *context = parser->delimiters->context;
    bool do_while = false, label = false, switch_label = false;
    do {
        CFmtDelimiterToken token = current(parser);
        if (parser->is_attribute(token.token)) {
            advance(parser, 0);
            if (current(parser).kind == CFMT_TOK_l_paren)
                cfmt_parse_parens(parser->delimiters, CFMT_TT_Unknown);
            continue;
        }
        switch (token.kind) {
        case CFMT_TOK_comment:
            advance(parser, 0);
            flush(parser);
            break;
        case CFMT_TOK_l_brace:
            if (cfmt_try_braced_list(parser->delimiters)) continue;
            parser->delimiters->finalize_type(token.token, CFMT_TT_BlockLBrace);
            cfmt_parse_block(parser, false, 1, true);
            flush(parser);
            break;
        case CFMT_TOK_r_brace:
            if (opening) return;
            advance(parser, 0);
            flush(parser);
            break;
        case CFMT_TOK_kw_default:
        case CFMT_TOK_kw_case:
            if (token.kind == CFMT_TOK_kw_default) {
                size_t saved = parser->cursor->position;
                void *next = cfmt_cursor_next_non_comment(parser->cursor);
                parser->set_current(context, cfmt_cursor_seek(parser->cursor, saved));
                uint16_t kind = parser->delimiters->describe(next).kind;
                if (kind != CFMT_TOK_colon && kind != CFMT_TOK_arrow) {
                    parser->structural_element(context, NULL, NULL, NULL);
                    break;
                }
            }
            if (!switch_label && (parser->indent_case_labels ||
                (parser->builder->line->in_pp_directive && parser->builder->line->level == 1))) {
                ++parser->builder->line->level;
            }
            switch_label = true;
            parser->structural_element(context, NULL, NULL, NULL);
            break;
        default:
            if (token.kind != CFMT_TOK_l_square || !cfmt_try_cpp_attributes(parser->delimiters, parser->cursor))
                parser->structural_element(context, opening, do_while ? NULL : &do_while, label ? NULL : &label);
            break;
        }
    } while (current(parser).kind != CFMT_TOK_eof);
}

void cfmt_parse_block(const CFmtBlockParser *parser, bool declaration, unsigned add_levels, bool munch_semi)
{
    CFmtDelimiterToken opening = current(parser);
    assert(opening.kind == CFMT_TOK_l_brace);
    parser->set_brace(opening.token, CFMT_BRACE_BLOCK);
    unsigned level = parser->builder->line->level;
    advance(parser, (int)add_levels);
    if (parser->builder->line->level > 300) return;
    flush(parser);
    CFmtUnwrappedLine *line = parser->builder->line;
    cfmt_declaration_enter(parser->declarations, line, declaration);
    line->level += add_levels;
    cfmt_parse_level(parser, opening.token);
    CFmtDelimiterToken closing = current(parser);
    if (closing.kind != CFMT_TOK_eof) {
        if (closing.kind == CFMT_TOK_r_brace) {
            parser->set_brace(closing.token, CFMT_BRACE_BLOCK);
            advance(parser, -(int)add_levels);
            parser->builder->line->level = level;
            if (current(parser).kind == CFMT_TOK_arrow) {
                advance(parser, 0);
                parser->structural_element(parser->delimiters->context, NULL, NULL, NULL);
            }
            if (munch_semi && current(parser).kind == CFMT_TOK_semi) advance(parser, 0);
        } else {
            parser->builder->line->level = level;
            parser->set_brace(closing.token, CFMT_BRACE_BLOCK);
        }
    }
    cfmt_declaration_leave(parser->declarations, line);
}

void cfmt_parse_child_block(const CFmtBlockParser *parser)
{
    CFmtDelimiterToken opening = current(parser);
    assert(opening.kind == CFMT_TOK_l_brace);
    parser->set_brace(opening.token, CFMT_BRACE_BLOCK);
    advance(parser, 0);
    CFmtUnwrappedScope scope;
    cfmt_unwrapped_enter(parser->builder, &scope, false);
    cfmt_declaration_enter(parser->declarations, parser->builder->line, false);
    ++parser->builder->line->level;
    cfmt_parse_level(parser, opening.token);
    CFmtCursorToken next = parser->cursor->describe(current(parser).token);
    parser->flush_comments(parser->delimiters->context,
                           (parser->builder->line->in_pp_directive || next.unescaped_newline) && next.newlines > 0);
    --parser->builder->line->level;
    cfmt_declaration_leave(parser->declarations, parser->builder->line);
    if (cfmt_unwrapped_leave(parser->builder, &scope)) parser->clear_previous(parser->delimiters->context);
    advance(parser, 0);
}
