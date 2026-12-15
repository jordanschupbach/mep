// Splits tokens into unwrapped lines, visiting one preprocessor branch combination per run.
#include "c_format_parser.h"

#include "c_format_token_kind.h"

#include <assert.h>

static void push_token(const CFmtParserRuntime *parser, void *token)
{
    if (cfmt_unwrapped_push(&parser->state->builder, token)) parser->after_directive(token);
}

void cfmt_parser_flush(const CFmtParserRuntime *parser)
{
    if (cfmt_unwrapped_flush(&parser->state->builder))
        parser->set_previous(parser->state->current, NULL);
}

static bool on_new_line(const CFmtParserState *state, CFmtCursorToken token)
{
    return (state->builder.line->in_pp_directive || token.unescaped_newline) && token.newlines > 0;
}

static bool continues_comment(const CFmtParserRuntime *parser, void *token)
{
    const CFmtParserState *state = parser->state;
    const CFmtUnwrappedLine *line = state->builder.line;
    if (!line->tokens.len || !parser->reflow_comments) return false;
    StrView text = parser->text(token);
    if (sv_starts_with(text, SV_LIT("//")) || sv_starts_with(text, SV_LIT("/*")))
        text = sv_sub(text, 2, SV_NPOS);
    if (sv_starts_with(text, SV_LIT(" IWYU pragma:"))) return false;

    const CFmtDelimiterParser *d = parser->blocks->delimiters;
    void *min_column = line->tokens.items[0].token;
    void *previous = NULL;
    uint16_t previous_kind = CFMT_TOK_unknown;
    for (size_t i = 0; i < line->tokens.len; ++i) {
        void *item = line->tokens.items[i].token;
        CFmtCursorToken traits = state->cursor.describe(item);
        if (previous_kind == CFMT_TOK_l_brace && traits.line_comment) {
            min_column = previous;
            break;
        }
        previous = item;
        previous_kind = d->describe(item).kind;
        if (traits.newlines > 0) min_column = item;
    }
    if (previous_kind == CFMT_TOK_l_brace) min_column = previous;
    return cfmt_cursor_continues_comment(state->cursor.describe(token),
                                        state->cursor.describe(array_last(&line->tokens).token),
                                        state->cursor.describe(min_column));
}

void cfmt_parser_flush_comments(const CFmtParserRuntime *parser, bool newline_before_next)
{
    CFmtParserState *state = parser->state;
    bool just_comments = state->builder.line->tokens.len == 0;
    for (size_t i = 0; i < state->pending_comments.len; ++i) {
        void *token = state->pending_comments.items[i];
        bool continues = continues_comment(parser, token);
        parser->continues_comment(token, continues);
        if (on_new_line(state, state->cursor.describe(token)) && just_comments && !continues)
            cfmt_parser_flush(parser);
        push_token(parser, token);
    }
    if (newline_before_next && just_comments) cfmt_parser_flush(parser);
    array_clear(&state->pending_comments);
}

static void distribute_comments(const CFmtParserRuntime *parser, const CFmtParserComments *comments, void *next)
{
    if (!comments->len) return;
    CFmtParserState *state = parser->state;
    size_t aligned_trail = SIZE_MAX;
    if (next) {
        unsigned next_column = state->cursor.describe(next).column;
        for (size_t i = comments->len - 1; i > 0; --i) {
            if (state->cursor.describe(comments->items[i]).column == next_column) aligned_trail = i;
        }
    }
    bool push_here = true;
    for (size_t i = 0; i < comments->len; ++i) {
        void *token = comments->items[i];
        bool continues = i != aligned_trail && continues_comment(parser, token);
        parser->continues_comment(token, continues);
        if (!continues && (on_new_line(state, state->cursor.describe(token)) || parser->first(token)))
            push_here = false;
        if (push_here) push_token(parser, token);
        else array_push(&state->pending_comments, token);
    }
}

static bool first_on_line(const CFmtParserRuntime *parser, CFmtCursorToken traits)
{
    return traits.unescaped_newline || parser->first(parser->state->current);
}

static void read_token(const CFmtParserRuntime *parser, int level_difference)
{
    CFmtParserState *state = parser->state;
    const CFmtDelimiterParser *d = parser->blocks->delimiters;
    CFmtParserComments comments = ARRAY_INIT;
    bool previous_comment = false, first_noncomment = false;
    CFmtCursorToken traits;
    do {
        state->current = cfmt_cursor_next(&state->cursor);
        traits = state->cursor.describe(state->current);
        first_noncomment = first_on_line(parser, traits) || (previous_comment && first_noncomment);
        previous_comment = traits.comment;
        while (!state->builder.line->in_pp_directive && first_noncomment &&
               d->describe(state->current).kind == CFMT_TOK_hash) {
            distribute_comments(parser, &comments, state->current);
            array_clear(&comments);
            CFmtUnwrappedScope scope;
            cfmt_unwrapped_enter(&state->builder, &scope, state->builder.line->tokens.len != 0);
            CFmtUnwrappedLine *line = state->builder.line;
            line->level = (unsigned)((int)line->level + level_difference);
            line->level -= line->unbraced_body_level;
            cfmt_parser_flush_comments(parser, on_new_line(state, traits));
            parser->directive(d->context);
            traits = state->cursor.describe(state->current);
            previous_comment = traits.comment;
            first_noncomment = first_on_line(parser, traits) || (previous_comment && first_noncomment);
            if (cfmt_unwrapped_leave(&state->builder, &scope)) parser->set_previous(state->current, NULL);
        }
        if (cfmt_branches_unreachable(&state->branches) && !state->builder.line->in_pp_directive) continue;
        if (!traits.comment) {
            distribute_comments(parser, &comments, state->current);
            array_free(&comments);
            return;
        }
        array_push(&comments, state->current);
    } while (!traits.eof);
    distribute_comments(parser, &comments, NULL);
    array_free(&comments);
}

void cfmt_parser_next(const CFmtParserRuntime *parser, int level_difference)
{
    CFmtParserState *state = parser->state;
    CFmtCursorToken traits = state->cursor.describe(state->current);
    if (traits.eof) return;
    cfmt_parser_flush_comments(parser, on_new_line(state, traits));
    void *previous = state->current;
    push_token(parser, previous);
    read_token(parser, level_difference);
    parser->set_previous(state->current, previous);
}

void cfmt_parser_execute(const CFmtParserRuntime *parser)
{
    CFmtParserState *state = parser->state;
    do {
        cfmt_branches_reset_run(&state->branches);
        cfmt_unwrapped_reset(&state->builder);
        cfmt_cursor_reset(&state->cursor);
        array_clear(&state->pending_comments);
        state->current = NULL;
        array_clear(&state->declarations);
        read_token(parser, 0);
        cfmt_parse_file(parser->blocks);
        assert(state->cursor.describe(state->current).eof);
        push_token(parser, state->current);
        cfmt_parser_flush(parser);
        if (!parser->run(parser->blocks->delimiters->context, &state->builder.lines,
                         cfmt_branches_estimate(&state->branches))) return;
    } while (cfmt_branches_next_run(&state->branches));
}

void cfmt_parser_free(CFmtParserState *state)
{
    cfmt_unwrapped_free(&state->builder);
    cfmt_branches_free(&state->branches);
    cfmt_declaration_free(&state->declarations);
    array_free(&state->pending_comments);
}
