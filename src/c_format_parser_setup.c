#include "c_format_parser_setup.h"

#include "c_format_elements.h"
#include "c_format_parser.h"
#include "c_format_token_fields.h"

typedef struct Parser {
    CFmtParserState state;
    CFmtDelimiterParser delimiters;
    CFmtBlockParser blocks;
    CFmtDirectiveParser directives;
    CFmtStatementParser statements;
    CFmtElementParser elements;
    CFmtParserRuntime runtime;
    void *context;
    CFmtUnwrappedRun run;
} Parser;

static CFmtDelimiterToken delimiter(void *opaque) {
    CFmtTokenFields *token = opaque;
    return (CFmtDelimiterToken){token, token->Previous, token->Kind};
}

static CFmtDelimiterToken current(void *opaque) {
    return delimiter(((Parser *)opaque)->state.current);
}

static void advance_level(void *opaque, int level) {
    cfmt_parser_next(&((Parser *)opaque)->runtime, level);
}

static void advance(void *opaque) {
    advance_level(opaque, 0);
}

static void flush(void *opaque) {
    cfmt_parser_flush(&((Parser *)opaque)->runtime);
}

static uint16_t peek(void *opaque) {
    CFmtTokenFields *token = cfmt_cursor_peek(&((Parser *)opaque)->state.cursor, true);
    return token->Kind;
}

static bool attribute(void *opaque) {
    const CFmtTokenFields *token = opaque;
    return token->Kind == CFMT_TOK_kw___attribute || token->Kind == CFMT_TOK_kw___declspec ||
           token->Type == CFMT_TT_AttributeMacro;
}

static CFmtLambdaTraits lambda_traits(void *opaque) {
    const CFmtTokenFields *token = opaque;
    bool closes = token->Kind == CFMT_TOK_r_paren || token->Kind == CFMT_TOK_r_brace ||
                  token->Kind == CFMT_TOK_r_square || token->Type == CFMT_TT_TemplateCloser;
    return (CFmtLambdaTraits){cfmt_token_is_type_name(token->Kind, token->TokenText),
                             attribute(opaque), token->HasIdentifierInfo,
                             cfmt_token_is_literal(token->Kind), closes};
}

static bool brace_is_block(void *opaque) {
    Parser *parser = opaque;
    const CFmtTokenFields *token = parser->state.current;
    if (token->BlockKind == CFMT_BRACE_UNKNOWN) cfmt_calculate_brace_types(&parser->blocks, false);
    return token->BlockKind == CFMT_BRACE_BLOCK;
}

static void child_block(void *opaque) {
    cfmt_parse_child_block(&((Parser *)opaque)->blocks);
}

static void set_block(void *opaque, bool block) {
    ((CFmtTokenFields *)opaque)->BlockKind = block ? CFMT_BRACE_BLOCK : CFMT_BRACE_INITIALIZER;
}

static void finalize_type(void *opaque, uint8_t type) {
    CFmtTokenFields *token = opaque;
    token->Type = type;
    token->TypeIsFinalized = true;
}

static CFmtBraceTraits brace_traits(void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtBraceTraits){
        (CFmtBraceKind)token->BlockKind, token->OriginalColumn, token->Type == CFMT_TT_EnumLBrace,
        token->Type == CFMT_TT_BracedListLBrace, token->Type == CFMT_TT_StatementMacro,
        cfmt_token_is_literal(token->Kind), cfmt_token_precedence(token->Kind) > CFMT_PREC_COMMA,
        token->HasUnescapedNewline, token->HasIdentifierInfo &&
            (token->PPKind == CFMT_PP_none || token->PPKind == CFMT_PP_define),
    };
}

static void set_brace(void *opaque, CFmtBraceKind brace) {
    ((CFmtTokenFields *)opaque)->BlockKind = (uint8_t)brace;
}

static void set_current(void *opaque, void *token) {
    ((Parser *)opaque)->state.current = token;
}

static void structural_element(void *opaque, const void *opening, bool *do_while, bool *label) {
    cfmt_parse_element(&((Parser *)opaque)->elements, opening, do_while, label);
}

static void flush_comments(void *opaque, bool newline) {
    cfmt_parser_flush_comments(&((Parser *)opaque)->runtime, newline);
}

static void detach_previous(void *opaque) {
    Parser *parser = opaque;
    ((CFmtTokenFields *)parser->state.current)->Previous = NULL;
}

static void element(void *opaque) {
    structural_element(opaque, NULL, NULL, NULL);
}

static void block(void *opaque) {
    cfmt_parse_block(&((Parser *)opaque)->blocks, false, 1, true);
}

static void attributes(void *opaque) {
    Parser *parser = opaque;
    const CFmtTokenFields *token = parser->state.current;
    if (attribute(parser->state.current)) advance(opaque);
    else if (token->Kind == CFMT_TOK_l_square) cfmt_try_cpp_attributes(&parser->delimiters, &parser->state.cursor);
}

static void previous_brace_type(void *opaque, uint8_t type) {
    Parser *parser = opaque;
    const CFmtTokenFields *token = parser->state.current;
    CFmtTokenFields *left = token->Previous;
    while (left && left->Kind == CFMT_TOK_comment) left = left->Previous;
    if (left && left->Kind == CFMT_TOK_r_brace) finalize_type(left, type);
}

static uint16_t previous_kind(void *opaque) {
    const CFmtTokenFields *token = cfmt_cursor_previous(&((Parser *)opaque)->state.cursor);
    return token ? token->Kind : CFMT_TOK_unknown;
}

static bool pending_comments(void *opaque) {
    return ((Parser *)opaque)->state.pending_comments.len != 0;
}

static bool except_identifier(void *opaque) {
    const CFmtTokenFields *token = ((Parser *)opaque)->state.current;
    return token->Kind == CFMT_TOK_identifier && sv_eq_cstr(token->TokenText, "__except");
}

static CFmtElementToken describe_element(void *opaque) {
    const CFmtTokenFields *token = opaque;
    return (CFmtElementToken){token->TokenText, token->Type, token->HasIdentifierInfo,
                             cfmt_token_is_type_name(token->Kind, token->TokenText)};
}

static void finalize(void *opaque) {
    ((CFmtTokenFields *)opaque)->Finalized = true;
}

static void require_break(void *opaque) {
    ((CFmtTokenFields *)opaque)->MustBreakBefore = true;
}

static bool starts_line(void *opaque) {
    const CFmtParserState *state = &((Parser *)opaque)->state;
    const CFmtTokenFields *first = state->pending_comments.len ? state->pending_comments.items[0] : state->current;
    return first->NewlinesBefore > 0;
}

static StrView text(void *opaque) {
    return ((CFmtTokenFields *)opaque)->TokenText;
}

static bool first(void *opaque) {
    return ((CFmtTokenFields *)opaque)->IsFirst;
}

static void set_previous(void *opaque, void *previous) {
    ((CFmtTokenFields *)opaque)->Previous = previous;
}

static void after_directive(void *opaque) {
    CFmtTokenFields *token = opaque;
    token->MustBreakBefore = true;
    token->MustBreakBeforeFinalized = true;
    token->FirstAfterPPLine = true;
}

static void continues_comment(void *opaque, bool continues) {
    ((CFmtTokenFields *)opaque)->ContinuesLineCommentSection = continues;
}

static void directive(void *opaque) {
    cfmt_parse_directive(&((Parser *)opaque)->directives);
}

static bool emit_run(void *opaque, const CFmtUnwrappedLines *lines, size_t predicted) {
    Parser *parser = opaque;
    return parser->run(parser->context, lines, predicted);
}

void cfmt_parse_pool(const CFmtTokenPool *pool, const CFmtStyle *style, void *context, CFmtUnwrappedRun run) {
    Parser parser = {.context = context, .run = run};
    parser.state.cursor = (CFmtCursor){pool, cfmt_token_pool_at, cfmt_describe_cursor_token, SIZE_MAX, NULL};
    parser.delimiters = (CFmtDelimiterParser){
        &parser, current, delimiter, advance, flush, peek, lambda_traits, brace_is_block, child_block,
        set_block, finalize_type, style->AllowShortEnumsOnASingleLine,
    };
    parser.blocks = (CFmtBlockParser){
        &parser.delimiters, &parser.state.builder, &parser.state.cursor, &parser.state.declarations,
        brace_traits, set_brace, set_current, advance_level, structural_element, attribute, flush_comments,
        detach_previous, style->IndentCaseLabels,
    };
    parser.directives = (CFmtDirectiveParser){&parser.blocks, &parser.state.branches};
    parser.statements = (CFmtStatementParser){
        &parser.delimiters, &parser.state.builder, element, block, attributes, previous_brace_type,
        previous_kind, pending_comments, except_identifier, style->BraceWrappingBeforeElse,
        style->BraceWrappingBeforeWhile, style->BraceWrappingAfterCaseLabel, style->AllowShortLoopsOnASingleLine,
    };
    parser.elements = (CFmtElementParser){
        &parser.blocks, &parser.statements, describe_element, finalize, require_break, starts_line,
        style->BraceWrappingAfterExternBlock, style->BraceWrappingAfterFunction, style->IndentGotoLabels,
        style->BraceWrappingAfterEnum, style->BraceWrappingAfterStruct, style->BraceWrappingAfterUnion,
    };
    parser.runtime = (CFmtParserRuntime){
        &parser.state, &parser.blocks, text, first, set_previous, after_directive, continues_comment,
        directive, emit_run, style->ReflowComments,
    };
    cfmt_parser_execute(&parser.runtime);
    cfmt_parser_free(&parser.state);
}
