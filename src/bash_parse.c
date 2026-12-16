// Bash parser for mep's own Bash language server: see bash_parse.h.
//
// Recursive descent over the raw text, with no separate tokenizer: Bash's
// lexer depends on the parser's state at every turn (reserved words only
// in command position, `<` a redirection or a string comparison, `((` an
// arithmetic command or two subshells, here-document bodies starting at the
// next newline), so each parse function reads exactly the characters its
// construct allows. The grammar is parse.y's: lists of and-or lists of
// pipelines of commands, the compound commands, function definitions, and
// the word-level constructs (quoting, the expansions, extglob).
//
// A backslash-newline is a line continuation everywhere but inside single
// quotes, ANSI-C quotes, comments and here-document bodies; normalize() steps
// over it, so the rest of the parser never sees one.
#include "bash_parse.h"
#include "bash_parse_grammar.h"
#include "bash_parse_arith.h"
#include "bash_parse_lex.h"
#include "bash_parse_quote.h"
#include "bash_parse_recovery.h"
#include "indexed_lsp_text.h"
#include <string.h>

typedef struct {
    int id;
    StrView delimiter;
    bool quoted, strip_tabs;
    size_t op_pos;
} PendingHeredoc;
typedef ARRAY(PendingHeredoc) Pending;
typedef struct {
    BashRange body;
    BashWordParts parts;
    bool unterminated, ready;
} HeredocResult;
typedef ARRAY(BashArithSpan) Spans;
typedef struct {
    BashSourceMap source;
    BashRecovery recovery;
    StrView s;
    size_t end, i, last_end;
    BashParseResult res;
    Pending pending;
    ARRAY(HeredocResult) heredocs;
    bool failed;
    size_t failure_pos;
    BashParseError failure;
} Parser;

static size_t at_least_one(size_t n) {
    return n ? n : 1;
}
static StrView plain_name(Parser *parser, size_t start, size_t length) {
    char *word = arena_alloc(&parser->res.arena, length + 1);
    bash_lex_copy_plain_word(parser->s, start, length, word);
    word[length] = 0;
    return sv_make(word, length);
}
static void fix_list(Parser *, BashList *);
static void fix_part(Parser *, BashWordPart *);
static void fix_word(Parser *parser, BashWord *w) {
    for (size_t i = 0; i < w->parts.len; i++)
        fix_part(parser, &w->parts.items[i]);
}
static void fix_part(Parser *parser, BashWordPart *p) {
    for (size_t i = 0; i < p->parts.len; i++)
        fix_part(parser, &p->parts.items[i]);
    for (size_t i = 0; i < p->args.len; i++)
        fix_word(parser, &p->args.items[i]);
    if (p->body) fix_list(parser, p->body);
}
static void fix_command(Parser *parser, BashCommand *c) {
    for (size_t i = 0; i < c->redirects.len; i++) {
        BashRedirect *r = &c->redirects.items[i];
        if (r->heredoc_id >= 0) {
            HeredocResult *h = &parser->heredocs.items[r->heredoc_id];
            r->body_range = h->body;
            r->body_parts = h->parts;
            r->unterminated = !h->ready || h->unterminated;
            for (size_t j = 0; j < r->body_parts.len; j++)
                fix_part(parser, &r->body_parts.items[j]);
        }
        fix_word(parser, &r->target);
    }
    for (size_t i = 0; i < c->assignments.len; i++) {
        BashAssignment *a = &c->assignments.items[i];
        fix_word(parser, &a->value);
        for (size_t j = 0; j < a->elements.len; j++)
            fix_word(parser, &a->elements.items[j]);
    }
    for (size_t i = 0; i < c->words.len; i++)
        fix_word(parser, &c->words.items[i]);
    for (size_t i = 0; i < c->bodies.len; i++)
        if (c->bodies.items[i]) fix_list(parser, c->bodies.items[i]);
    for (size_t i = 0; i < c->sub.len; i++)
        fix_command(parser, &c->sub.items[i]);
    for (size_t i = 0; i < c->case_items.len; i++) {
        BashCaseItem *item = &c->case_items.items[i];
        for (size_t j = 0; j < item->patterns.len; j++)
            fix_word(parser, &item->patterns.items[j]);
        if (item->body) fix_list(parser, item->body);
    }
    fix_word(parser, &c->subject);
    for (size_t i = 0; i < c->cond.len; i++)
        fix_word(parser, &c->cond.items[i].word);
    for (size_t i = 0; i < c->items.len; i++)
        fix_word(parser, &c->items.items[i]);
}
static void fix_list(Parser *parser, BashList *list) {
    for (size_t i = 0; i < list->items.len; i++) {
        BashAndOr *ao = &list->items.items[i];
        for (size_t j = 0; j < ao->pipelines.len; j++) {
            BashPipeline *pl = &ao->pipelines.items[j];
            for (size_t k = 0; k < pl->commands.len; k++)
                fix_command(parser, &pl->commands.items[k]);
        }
    }
}

static void line_col(Parser *parser, size_t pos, int *line, int *col);
static BashRange range(Parser *parser, size_t a, size_t b);
static size_t normalize(Parser *parser, size_t p);
static char at(Parser *parser, size_t p);
static char current_char(Parser *parser);
static char peek_ahead(Parser *parser, int k);
static char peek_next(Parser *parser);
static void advance(Parser *parser);
static void advance_by(Parser *parser, size_t k);
static bool at_end(Parser *parser);
static size_t here(Parser *parser);
static void skip_blanks(Parser *parser);
static void skip_comment(Parser *parser);
static void skip_blanks_and_comment(Parser *parser);
static void consume_newline(Parser *parser);
static void skip_newlines(Parser *parser);
static void fail(Parser *parser, size_t pos, size_t end, StrView message, const char *code);
static StrView token_text_at(Parser *parser, size_t pos);
static void unexpected(Parser *parser, bool word_wanted);
static const char *peek_op(Parser *parser);
static StrView peek_plain_word(Parser *parser, size_t *after);
static bool at_reserved(Parser *parser, const char *kw);
static BashRange consume_reserved(Parser *parser, BashCommand *cmd);
static void expect_reserved(Parser *parser, const char *kw, BashCommand *cmd);
static void read_heredocs(Parser *parser);
static bool at_stop(Parser *parser, BashGrammarStop stop);
static void parse_top_level(Parser *parser);
static bool skip_stray_closer(Parser *parser);
static void parse_terminator(Parser *parser, BashAndOr *ao, BashGrammarStop stop);
static BashList *parse_list(Parser *parser, BashGrammarStop stop, bool allow_empty);
static size_t range_end_of(Parser *parser, BashAndOr ao);
static size_t offset_of(Parser *parser, int line, int col);
static BashAndOr parse_and_or(Parser *parser);
static BashPipeline parse_pipeline(Parser *parser);
static BashCommand parse_command(Parser *parser);
static void parse_redirects(Parser *parser, BashCommand *cmd);
static void parse_subshell(Parser *parser, BashCommand *cmd);
static void parse_group(Parser *parser, BashCommand *cmd);
static void parse_if(Parser *parser, BashCommand *cmd);
static void parse_while(Parser *parser, BashCommand *cmd, bool is_while);
static void parse_do_group(Parser *parser, BashCommand *cmd, bool brace_ok);
static void parse_for(Parser *parser, BashCommand *cmd, bool select);
static void parse_case(Parser *parser, BashCommand *cmd);
static void parse_function_keyword(Parser *parser, BashCommand *cmd);
static void parse_function_body(Parser *parser, BashCommand *cmd);
static void parse_coproc(Parser *parser, BashCommand *cmd);
static void parse_arith_command(Parser *parser, BashCommand *cmd);
static void skip_cond_blanks(Parser *parser);
static BashConditionalToken cond_token(Parser *parser);
static bool at_cond_end(Parser *parser);
static bool at_cond_newline(Parser *parser);
static void parse_cond(Parser *parser, BashCommand *cmd);
static StrView cond_token_text(Parser *parser);
static void push_cond_op(Parser *parser, BashCommand *cmd, BashTermKind kind, size_t len);
static void parse_cond_or(Parser *parser, BashCommand *cmd);
static void parse_cond_and(Parser *parser, BashCommand *cmd);
static void cond_fail(Parser *parser, StrView message);
static void parse_cond_term(Parser *parser, BashCommand *cmd);
static StrView peek_cond_word_text(Parser *parser);
static BashWord parse_cond_word(Parser *parser);
static BashWord parse_regex_word(Parser *parser);
static bool at_redirect(Parser *parser);
static BashRedirect parse_redirect(Parser *parser);
static bool looks_like_assignment(Parser *parser);
static bool array_assignment_ahead(Parser *parser);
static BashAssignment parse_assignment(Parser *parser);
static void parse_simple(Parser *parser, BashCommand *cmd);
static BashWord parse_word(Parser *parser);
static void flush_literal(Parser *parser, BashWordParts *parts, size_t *lit_start, size_t now, bool in_dq);
static void read_parts(Parser *parser, BashWordMode mode, BashWordParts *parts, bool in_dq, char extra_stop);
static BashWordPart read_single_quoted(Parser *parser);
static BashWordPart read_double_quoted(Parser *parser, BashPartKind kind, size_t open_len);
static BashWordPart read_dollar(Parser *parser, bool in_dq);
static void read_parameter_name(Parser *parser, BashWordPart *part, bool braced);
static BashWordPart read_param_expansion(Parser *parser, bool in_dq);
static BashWord read_param_word(Parser *parser, bool in_dq, char extra_stop);
static BashWordPart read_backquote(Parser *parser, bool in_dq);
static BashWordPart read_process_sub(Parser *parser);
static BashWordPart read_ext_glob(Parser *parser);
static BashArith read_arith(Parser *parser, BashArithCloser closer);
static void extract_arith_refs(Parser *parser, size_t a, size_t b, BashArith *ar, Spans skip);
static void open_command(Parser *parser, const char *keyword, size_t pos) {
    int line = 0, col = 0;
    line_col(parser, pos, &line, &col);
    bash_recovery_open(&parser->recovery, keyword, line + 1);
}
typedef struct {
    Parser *parser;
    BashArith *arith;
} ArithOutput;
static void arith_ref(void *context, BashArithSpan name, bool assigned) {
    ArithOutput *out = context;
    BashArithRef ref = {sv_sub(out->parser->s, name.start, name.end - name.start),
                        range(out->parser, name.start, name.end), assigned};
    arena_push(&out->parser->res.arena, &out->arith->refs, ref);
}
// --- Positions -----------------------------------------------------

static void line_col(Parser *parser, size_t pos, int *line, int *col) {
    bash_source_line_col(&parser->source, pos, line, col);
}

static BashRange range(Parser *parser, size_t a, size_t b) {
    BashRange range = {0};
    bash_source_range(&parser->source, a, b, &range);
    return range;
}

// --- Characters ----------------------------------------------------

// Steps over line continuations at `p`.
static size_t normalize(Parser *parser, size_t p) {
    return bash_lex_normalize(parser->s.ptr, parser->end, p);
}
static char at(Parser *parser, size_t p) {
    return p < parser->end ? parser->s.ptr[p] : '\0';
}
static char current_char(Parser *parser) {
    parser->i = normalize(parser, parser->i);
    return at(parser, parser->i);
}
static char peek_ahead(Parser *parser, int k) {
    size_t p = normalize(parser, parser->i);
    for (int j = 0; j < k; j++) {
        if (p >= parser->end) return '\0';
        p = normalize(parser, p + 1);
    }
    return at(parser, p);
}
static char peek_next(Parser *parser) {
    return peek_ahead(parser, 1);
}
static void advance(Parser *parser) {
    parser->i = normalize(parser, parser->i);
    if (parser->i < parser->end) parser->i = normalize(parser, parser->i + 1);
}
static void advance_by(Parser *parser, size_t k) {
    for (size_t j = 0; j < k; j++)
        advance(parser);
}
static bool at_end(Parser *parser) {
    return normalize(parser, parser->i) >= parser->end;
}
static size_t here(Parser *parser) {
    return normalize(parser, parser->i);
}

static void skip_blanks(Parser *parser) {
    while (bash_lex_is_blank(current_char(parser)))
        advance(parser);
}

static void skip_comment(Parser *parser) {
    const size_t start = here(parser);
    size_t p = start;
    while (p < parser->end && parser->s.ptr[p] != '\n')
        p++;
    BashComment c = {0};
    c.range = range(parser, start, p);
    c.text = sv_sub(parser->s, start, p - start);
    arena_push(&parser->res.arena, &parser->res.comments, c);
    parser->i = p;
}

static void skip_blanks_and_comment(Parser *parser) {
    skip_blanks(parser);
    if (current_char(parser) == '#') skip_comment(parser);
}

static void consume_newline(Parser *parser) {
    parser->i = normalize(parser, parser->i);
    if (parser->i < parser->end && parser->s.ptr[parser->i] == '\n') parser->i++;
    if (parser->pending.len) read_heredocs(parser);
}

static void skip_newlines(Parser *parser) {
    for (;;) {
        skip_blanks_and_comment(parser);
        if (current_char(parser) == '\n') {
            consume_newline(parser);
        } else {
            break;
        }
    }
}

// --- Errors --------------------------------------------------------

static void fail(Parser *parser, size_t pos, size_t end, StrView message, const char *code) {
    parser->failed = true;
    parser->failure_pos = pos;
    parser->failure = (BashParseError){range(parser, pos, end > pos ? end : pos), sv_from_cstr(code), message, false};
}
static StrView token_text_at(Parser *parser, size_t pos) {
    return bash_lex_token_text(sv_make(parser->s.ptr, parser->end), pos);
}

static void unexpected(Parser *parser, bool word_wanted) {
    const size_t pos = here(parser);
    const StrView op = pos < parser->end ? sv_from_cstr(peek_op(parser)) : SV_LIT("");
    Str message = {0};
    const BashUnexpected error = bash_recovery_unexpected(&parser->recovery, sv_make(parser->s.ptr, parser->end), pos,
                                                          word_wanted, op, &message);
    fail(parser, pos, error.end, indexed_take(&parser->res.arena, &message), error.code);
}

// --- Tokens --------------------------------------------------------

static const char *peek_op(Parser *parser) {
    const char first = current_char(parser);
    return bash_lex_operator(first, peek_next(parser), peek_ahead(parser, 2));
}

// The plain characters at the cursor, if they form a whole word (a
// metacharacter or the end follows); "" otherwise.
static StrView peek_plain_word(Parser *parser, size_t *after) {
    const size_t start = here(parser);
    const StrView text = sv_make(parser->s.ptr, parser->end);
    size_t length;
    const size_t end = bash_lex_plain_word_end(text, start, &length);
    if (end == SV_NPOS) return SV_LIT("");
    if (after) *after = end;
    if (!length) return SV_LIT("");
    if (length == end - start) return sv_sub(parser->s, start, length);

    return plain_name(parser, start, length);
}
static bool at_reserved(Parser *parser, const char *kw) {
    return bash_grammar_word_is(sv_make(parser->s.ptr, parser->end), here(parser), kw);
}

static BashRange consume_reserved(Parser *parser, BashCommand *cmd) {
    size_t after = 0;
    const size_t start = here(parser);
    peek_plain_word(parser, &after);
    parser->i = after;
    const BashRange r = range(parser, start, after);
    if (cmd) arena_push(&parser->res.arena, &cmd->keywords, r);
    return r;
}

static void expect_reserved(Parser *parser, const char *kw, BashCommand *cmd) {
    skip_newlines(parser);
    if (!at_reserved(parser, kw)) {
        unexpected(parser, false);
        return;
    }
    consume_reserved(parser, cmd);
}

// --- Here-documents --------------------------------------------------

static void read_heredocs(Parser *parser) {

    Pending pend = parser->pending;
    parser->pending = (Pending){0};
    for (size_t j = 0; j < pend.len; j++) {
        PendingHeredoc h = pend.items[j];
        HeredocResult r = {.ready = true};
        const size_t body_start = parser->i;
        const BashHeredocExtent extent =
            bash_heredoc_extent(sv_make(parser->s.ptr, parser->end), body_start, h.delimiter, h.strip_tabs);
        const size_t body_end = extent.body_end;
        const size_t after = extent.after;
        const bool found = extent.found;
        r.body = range(parser, body_start, body_end);
        arena_push(&parser->res.arena, &parser->res.heredoc_bodies,
                   range(parser, body_start, found ? (after > body_start ? after - 1 : after) : parser->end));
        if (!found) {
            r.unterminated = true;
            if (!parser->res.has_syntax_error) {
                BashParseError e = {0};
                int line = 0, col = 0;
                line_col(parser, h.op_pos, &line, &col);
                e.range = range(parser, h.op_pos, h.op_pos + 2);
                e.code = SV_LIT("unterminated-heredoc");

                Str warning = str_printf("here-document at line %d delimited by end-of-file (wanted `", line + 1);
                str_append(&warning, h.delimiter);
                str_append_cstr(&warning, "')");
                e.message = indexed_take(&parser->res.arena, &warning);
                e.warning = true;
                arena_push(&parser->res.arena, &parser->res.errors, e);
            }
        }
        if (!h.quoted && body_end > body_start) {
            const size_t save_i = parser->i, save_end = parser->end;
            parser->i = body_start;
            parser->end = body_end;

            // Bash defers an unclosed expansion in a body until expansion time.
            read_parts(parser, BASH_WORD_HEREDOC, &r.parts, false, 0);
            parser->failed = false;
            parser->i = save_i;
            parser->end = save_end;
        }
        parser->heredocs.items[h.id] = r;
        parser->i = after;
    }
}
static bool at_stop(Parser *parser, BashGrammarStop stop) {
    return bash_grammar_at_stop(sv_make(parser->s.ptr, parser->end), here(parser), &stop);
}

static void parse_top_level(Parser *parser) {
    for (;;) {
        skip_newlines(parser);
        if (at_end(parser)) return;
        if (parser->recovery.recovering && skip_stray_closer(parser)) continue;
        BashAndOr ao = parse_and_or(parser);
        if (parser->failed) return;
        {
            parse_terminator(parser, &ao, (BashGrammarStop){0});
            if (parser->failed) return;
        }
        arena_push(&parser->res.arena, &parser->res.program.items, ao);
    }
}

// After a syntax error, the closing half of whatever construct the error
// was in is skipped rather than reported again.
static bool skip_stray_closer(Parser *parser) {
    const StrView w = peek_plain_word(parser, NULL);
    if (bash_lex_is_closer(w) || sv_eq_cstr(w, "in")) {
        consume_reserved(parser, NULL);
        return true;
    }
    const StrView op = sv_from_cstr(peek_op(parser));
    if (sv_eq_cstr(op, ")") || sv_eq_cstr(op, ";;") || sv_eq_cstr(op, ";&") || sv_eq_cstr(op, ";;&") ||
        sv_eq_cstr(op, ";") || sv_eq_cstr(op, "&") || sv_eq_cstr(op, "|") || sv_eq_cstr(op, "||") ||
        sv_eq_cstr(op, "&&") || sv_eq_cstr(op, "|&")) {
        advance_by(parser, op.len);
        return true;
    }
    return false;
}

static void parse_terminator(Parser *parser, BashAndOr *ao, BashGrammarStop stop) {
    skip_blanks_and_comment(parser);
    const size_t at = here(parser);
    char separator = 0;
    switch (bash_grammar_terminator(sv_make(parser->s.ptr, parser->end), at, &stop, &separator)) {
        case BASH_GRAMMAR_SEPARATOR:
            ao->terminator = sv_sub(parser->s, at, 1);
            ao->terminator_range = range(parser, at, at + 1);
            advance(parser);
            break;
        case BASH_GRAMMAR_NEWLINE:
            ao->terminator = SV_LIT("\n");
            ao->terminator_range = range(parser, at, at + 1);
            consume_newline(parser);
            break;
        case BASH_GRAMMAR_END: break;
        case BASH_GRAMMAR_UNEXPECTED: {
            unexpected(parser, false);
            return;
        }
    }
}

static BashList *parse_list(Parser *parser, BashGrammarStop stop, bool allow_empty) {
    if (!bash_recovery_enter(&parser->recovery)) {
        fail(parser, parser->i, parser->i + 1, SV_LIT("nesting too deep"), "syntax-error");
        return NULL;
    }
    BashList *list = arena_calloc(&parser->res.arena, 1, sizeof(*list));
    skip_newlines(parser);
    const size_t start = here(parser);
    for (;;) {
        skip_newlines(parser);
        if (at_end(parser) || at_stop(parser, stop)) break;
        BashAndOr ao = parse_and_or(parser);
        if (parser->failed) {
            bash_recovery_leave(&parser->recovery);
            return NULL;
        }
        {
            parse_terminator(parser, &ao, stop);
            if (parser->failed) {
                bash_recovery_leave(&parser->recovery);
                return NULL;
            }
        }
        arena_push(&parser->res.arena, &list->items, ao);
    }
    if (!allow_empty && (!list->items.len)) {
        unexpected(parser, false);
        bash_recovery_leave(&parser->recovery);
        return NULL;
    }
    list->range =
        range(parser, start, (!list->items.len) ? start : range_end_of(parser, list->items.items[list->items.len - 1]));
    {
        BashList *result = list;
        bash_recovery_leave(&parser->recovery);
        return result;
    }
}

static size_t range_end_of(Parser *parser, BashAndOr ao) {
    return offset_of(parser, ao.range.end_line, ao.range.end_col);
}
static size_t offset_of(Parser *parser, int line, int col) {
    return bash_source_offset(&parser->source, line, col);
}

static BashAndOr parse_and_or(Parser *parser) {
    BashAndOr ao = {0};
    const size_t start = here(parser);
    {
        arena_push(&parser->res.arena, &ao.pipelines, parse_pipeline(parser));
        if (parser->failed) return (BashAndOr){0};
    }
    for (;;) {
        skip_blanks(parser);
        const char *op = bash_grammar_chain_operator(sv_make(parser->s.ptr, parser->end), here(parser), false);
        if (!op) break;
        advance_by(parser, 2);
        arena_push(&parser->res.arena, &ao.ops, sv_from_cstr(op));
        skip_newlines(parser);
        {
            arena_push(&parser->res.arena, &ao.pipelines, parse_pipeline(parser));
            if (parser->failed) return (BashAndOr){0};
        }
    }
    ao.range = range(parser, start, parser->last_end);
    return ao;
}

static BashPipeline parse_pipeline(Parser *parser) {
    BashPipeline pl = {0};
    const BashPipelinePrefix prefix = bash_grammar_pipeline_prefix(sv_make(parser->s.ptr, parser->end), here(parser));
    parser->i = prefix.after;
    pl.timed = prefix.timed;
    pl.negated = prefix.negated;
    if (prefix.present) parser->last_end = prefix.after;
    if (prefix.empty) {
        pl.range = range(parser, prefix.start, parser->last_end);
        return pl;
    }
    {
        arena_push(&parser->res.arena, &pl.commands, parse_command(parser));
        if (parser->failed) return (BashPipeline){0};
    }
    for (;;) {
        skip_blanks(parser);
        const char *op = bash_grammar_chain_operator(sv_make(parser->s.ptr, parser->end), here(parser), true);
        if (!op) break;
        advance_by(parser, strlen(op));
        arena_push(&parser->res.arena, &pl.ops, sv_from_cstr(op));
        skip_newlines(parser);
        {
            arena_push(&parser->res.arena, &pl.commands, parse_command(parser));
            if (parser->failed) return (BashPipeline){0};
        }
    }
    pl.range = range(parser, prefix.start, parser->last_end);
    return pl;
}

// --- Commands --------------------------------------------------------

static BashCommand parse_command(Parser *parser) {
    if (!bash_recovery_enter(&parser->recovery)) {
        fail(parser, parser->i, parser->i + 1, SV_LIT("nesting too deep"), "syntax-error");
        return (BashCommand){0};
    }
    skip_blanks(parser);
    const size_t start = here(parser);
    BashCommand cmd = {0};
    const BashCommandStart kind = bash_grammar_command_start(parser->s, parser->end, start);
    switch (kind) {
        case BASH_COMMAND_SIMPLE: parse_simple(parser, &cmd); break;
        case BASH_COMMAND_CLOSER: {
            unexpected(parser, false);
            goto done;
        }
        case BASH_COMMAND_SUBSHELL: parse_subshell(parser, &cmd); break;
        case BASH_COMMAND_ARITHMETIC: parse_arith_command(parser, &cmd); break;
        case BASH_COMMAND_GROUP: parse_group(parser, &cmd); break;
        case BASH_COMMAND_IF: parse_if(parser, &cmd); break;
        case BASH_COMMAND_WHILE: parse_while(parser, &cmd, true); break;
        case BASH_COMMAND_UNTIL: parse_while(parser, &cmd, false); break;
        case BASH_COMMAND_FOR: parse_for(parser, &cmd, false); break;
        case BASH_COMMAND_SELECT: parse_for(parser, &cmd, true); break;
        case BASH_COMMAND_CASE: parse_case(parser, &cmd); break;
        case BASH_COMMAND_FUNCTION: parse_function_keyword(parser, &cmd); break;
        case BASH_COMMAND_CONDITIONAL: parse_cond(parser, &cmd); break;
        case BASH_COMMAND_COPROC: parse_coproc(parser, &cmd); break;
    }
    if (parser->failed) goto done;
    if (kind != BASH_COMMAND_SIMPLE) {
        parse_redirects(parser, &cmd);
        if (parser->failed) goto done;
    }
    cmd.range = range(parser, start, parser->last_end);
done:
    bash_recovery_leave(&parser->recovery);
    return cmd;
}

static void parse_redirects(Parser *parser, BashCommand *cmd) {
    for (;;) {
        skip_blanks(parser);
        if (!at_redirect(parser)) break;
        arena_push(&parser->res.arena, &cmd->redirects, parse_redirect(parser));
        if (parser->failed) return;
    }
    if (cmd->redirects.len)
        parser->last_end = offset_of(parser, cmd->redirects.items[cmd->redirects.len - 1].range.end_line,
                                     cmd->redirects.items[cmd->redirects.len - 1].range.end_col);
}

static void parse_subshell(Parser *parser, BashCommand *cmd) {
    cmd->kind = BASH_CMD_SUBSHELL;
    const size_t a = here(parser);
    open_command(parser, "(", a);
    advance(parser);
    arena_push(&parser->res.arena, &cmd->keywords, range(parser, a, a + 1));
    BashGrammarStop stop = {0};
    stop.paren = true;
    arena_push(&parser->res.arena, &cmd->bodies, parse_list(parser, stop, false));
    if (parser->failed) goto done;
    skip_newlines(parser);
    if (current_char(parser) != ')') {
        unexpected(parser, false);
        goto done;
    }
    const size_t b = here(parser);
    advance(parser);
    arena_push(&parser->res.arena, &cmd->keywords, range(parser, b, b + 1));
    parser->last_end = b + 1;
done:
    bash_recovery_close(&parser->recovery);
}

static void parse_group(Parser *parser, BashCommand *cmd) {
    cmd->kind = BASH_CMD_GROUP;
    open_command(parser, "{", here(parser));
    consume_reserved(parser, cmd);
    BashGrammarStop stop = {0};
    stop.words = (const char *[]){"}"};
    stop.word_count = 1;
    arena_push(&parser->res.arena, &cmd->bodies, parse_list(parser, stop, false));
    if (parser->failed) goto done;
    {
        expect_reserved(parser, "}", cmd);
        if (parser->failed) goto done;
    }
    parser->last_end = here(parser);
done:
    bash_recovery_close(&parser->recovery);
}

static void parse_if(Parser *parser, BashCommand *cmd) {
    cmd->kind = BASH_CMD_IF;
    open_command(parser, "if", here(parser));
    consume_reserved(parser, cmd);
    BashGrammarStop then_stop = {0};
    then_stop.words = (const char *[]){"then"};
    then_stop.word_count = 1;
    BashGrammarStop body_stop = {0};
    body_stop.words = (const char *[]){"elif", "else", "fi"};
    body_stop.word_count = 3;
    arena_push(&parser->res.arena, &cmd->bodies, parse_list(parser, then_stop, false));
    if (parser->failed) goto done;
    expect_reserved(parser, "then", cmd);
    if (parser->failed) goto done;
    arena_push(&parser->res.arena, &cmd->bodies, parse_list(parser, body_stop, false));
    if (parser->failed) goto done;
    for (;;) {
        skip_newlines(parser);
        if (at_reserved(parser, "elif")) {
            consume_reserved(parser, cmd);
            arena_push(&parser->res.arena, &cmd->bodies, parse_list(parser, then_stop, false));
            if (parser->failed) goto done;
            expect_reserved(parser, "then", cmd);
            if (parser->failed) goto done;
            arena_push(&parser->res.arena, &cmd->bodies, parse_list(parser, body_stop, false));
            if (parser->failed) goto done;
        } else if (at_reserved(parser, "else")) {
            consume_reserved(parser, cmd);
            BashGrammarStop fi_stop = {0};
            fi_stop.words = (const char *[]){"fi"};
            fi_stop.word_count = 1;
            arena_push(&parser->res.arena, &cmd->bodies, parse_list(parser, fi_stop, false));
            if (parser->failed) goto done;
            cmd->has_else = true;
            break;
        } else {
            break;
        }
    }
    expect_reserved(parser, "fi", cmd);
    if (parser->failed) goto done;
    parser->last_end = here(parser);
done:
    bash_recovery_close(&parser->recovery);
}

static void parse_while(Parser *parser, BashCommand *cmd, bool is_while) {
    cmd->kind = is_while ? BASH_CMD_WHILE : BASH_CMD_UNTIL;
    open_command(parser, is_while ? "while" : "until", here(parser));
    consume_reserved(parser, cmd);
    BashGrammarStop do_stop = {0};
    do_stop.words = (const char *[]){"do"};
    do_stop.word_count = 1;
    arena_push(&parser->res.arena, &cmd->bodies, parse_list(parser, do_stop, false));
    if (parser->failed) goto done;
    parse_do_group(parser, cmd, false);
    if (parser->failed) goto done;
done:
    bash_recovery_close(&parser->recovery);
}

// `do list done`, or for a for/select loop also `{ list }`.
static void parse_do_group(Parser *parser, BashCommand *cmd, bool brace_ok) {
    skip_newlines(parser);
    if (brace_ok && at_reserved(parser, "{")) {
        consume_reserved(parser, cmd);
        BashGrammarStop stop = {0};
        stop.words = (const char *[]){"}"};
        stop.word_count = 1;
        arena_push(&parser->res.arena, &cmd->bodies, parse_list(parser, stop, false));
        if (parser->failed) return;
        {
            expect_reserved(parser, "}", cmd);
            if (parser->failed) return;
        }
    } else {
        expect_reserved(parser, "do", cmd);
        if (parser->failed) return;
        BashGrammarStop stop = {0};
        stop.words = (const char *[]){"done"};
        stop.word_count = 1;
        arena_push(&parser->res.arena, &cmd->bodies, parse_list(parser, stop, false));
        if (parser->failed) return;
        expect_reserved(parser, "done", cmd);
        if (parser->failed) return;
    }
    parser->last_end = here(parser);
}

static void parse_for(Parser *parser, BashCommand *cmd, bool select) {
    cmd->kind = select ? BASH_CMD_SELECT : BASH_CMD_FOR;
    open_command(parser, select ? "select" : "for", here(parser));
    consume_reserved(parser, cmd);
    skip_blanks(parser);
    if (!select && current_char(parser) == '(' && peek_next(parser) == '(') {
        cmd->kind = BASH_CMD_FOR_ARITH;
        const size_t a = here(parser);
        advance_by(parser, 2);
        arena_push(&parser->res.arena, &cmd->keywords, range(parser, a, a + 2));
        for (int k = 0; k < 3; k++) {
            const BashArithCloser close = k < 2 ? BASH_ARITH_SEMICOLON : BASH_ARITH_PARENS;
            arena_push(&parser->res.arena, &cmd->ariths, read_arith(parser, close));
            if (parser->failed) goto done;
            if (k < 2) {
                if (current_char(parser) != ';') {
                    unexpected(parser, false);
                    goto done;
                }
                advance(parser);
            }
        }
        advance_by(parser, 2);
        skip_blanks(parser);
        if (current_char(parser) == ';') advance(parser);
        parse_do_group(parser, cmd, true);
        if (parser->failed) goto done;
        {
            goto done;
        }
    }
    if (bash_lex_is_meta(current_char(parser))) {
        unexpected(parser, true);
        goto done;
    }
    const BashWord name = parse_word(parser);
    if (parser->failed) goto done;
    cmd->var = name.text;
    cmd->var_range = name.range;
    // `for 1 in ...` is an error when it runs (not a valid identifier),
    // not when it is read: the linter reports it.
    skip_newlines(parser);
    if (at_reserved(parser, "in")) {
        consume_reserved(parser, cmd);
        cmd->has_in = true;
        for (;;) {
            skip_blanks(parser);
            const char c = current_char(parser);
            if (c == ';' || c == '\n' || c == 0) break;
            if (c == '#') {
                skip_comment(parser);
                continue;
            }
            if (bash_lex_is_meta(c)) {
                unexpected(parser, false);
                goto done;
            }
            arena_push(&parser->res.arena, &cmd->items, parse_word(parser));
            if (parser->failed) goto done;
        }
        if (current_char(parser) == ';' && peek_next(parser) != ';') {
            advance(parser);
        } else if (current_char(parser) == '\n') {
            consume_newline(parser);
        } else {
            {
                unexpected(parser, false);
                goto done;
            }
        }
    } else if (current_char(parser) == ';') {
        advance(parser);
    }
    parse_do_group(parser, cmd, true);
    if (parser->failed) goto done;
done:
    bash_recovery_close(&parser->recovery);
}

static void parse_case(Parser *parser, BashCommand *cmd) {
    cmd->kind = BASH_CMD_CASE;
    open_command(parser, "case", here(parser));
    consume_reserved(parser, cmd);
    skip_blanks(parser);
    if (bash_lex_is_meta(current_char(parser))) {
        unexpected(parser, true);
        goto done;
    }
    cmd->subject = parse_word(parser);
    if (parser->failed) goto done;
    skip_newlines(parser);
    if (!at_reserved(parser, "in")) {
        unexpected(parser, false);
        goto done;
    }
    consume_reserved(parser, cmd);
    for (;;) {
        skip_newlines(parser);
        if (at_reserved(parser, "esac")) {
            consume_reserved(parser, cmd);
            break;
        }
        BashCaseItem item = {0};
        const size_t item_start = here(parser);
        if (current_char(parser) == '(') {
            advance(parser);
            skip_blanks(parser);
        }
        for (;;) {
            skip_blanks(parser);
            if (bash_lex_is_meta(current_char(parser))) {
                unexpected(parser, false);
                goto done;
            }
            arena_push(&parser->res.arena, &item.patterns, parse_word(parser));
            if (parser->failed) goto done;
            skip_blanks(parser);
            if (current_char(parser) == '|') {
                advance(parser);
                continue;
            }
            if (current_char(parser) == ')') {
                advance(parser);
                break;
            }
            {
                unexpected(parser, false);
                goto done;
            }
        }
        BashGrammarStop stop = {0};
        stop.words = (const char *[]){"esac"};
        stop.word_count = 1;
        stop.case_term = true;
        item.body = parse_list(parser, stop, true);
        if (parser->failed) goto done;
        skip_newlines(parser);
        const StrView op = sv_from_cstr(peek_op(parser));
        size_t item_end = here(parser);
        if (sv_eq_cstr(op, ";;") || sv_eq_cstr(op, ";&") || sv_eq_cstr(op, ";;&")) {
            item.terminator = op;
            advance_by(parser, op.len);
            item_end = here(parser);
            item.range = range(parser, item_start, item_end);
            arena_push(&parser->res.arena, &cmd->case_items, item);
            continue;
        }
        item.range = range(parser, item_start, item_end);
        arena_push(&parser->res.arena, &cmd->case_items, item);
        if (!at_reserved(parser, "esac")) {
            unexpected(parser, false);
            goto done;
        }
        consume_reserved(parser, cmd);
        break;
    }
    parser->last_end = here(parser);
done:
    bash_recovery_close(&parser->recovery);
}

static void parse_function_keyword(Parser *parser, BashCommand *cmd) {
    cmd->kind = BASH_CMD_FUNCTION;
    cmd->function_keyword = true;
    consume_reserved(parser, cmd);
    skip_blanks(parser);
    if (bash_lex_is_meta(current_char(parser))) {
        unexpected(parser, true);
        return;
    }
    const BashWord name = parse_word(parser);
    if (parser->failed) return;
    cmd->name = name.text;
    cmd->name_range = name.range;
    skip_blanks(parser);
    if (current_char(parser) == '(') {
        advance(parser);
        skip_blanks(parser);
        if (current_char(parser) != ')') {
            unexpected(parser, false);
            return;
        }
        advance(parser);
    }
    parse_function_body(parser, cmd);
    if (parser->failed) return;
}

static void parse_function_body(Parser *parser, BashCommand *cmd) {
    skip_newlines(parser);
    if (!bash_grammar_function_body(sv_make(parser->s.ptr, parser->end), here(parser))) {
        unexpected(parser, false);
        return;
    }
    arena_push(&parser->res.arena, &cmd->sub, parse_command(parser));
    if (parser->failed) return;
    parser->last_end = offset_of(parser, cmd->sub.items[cmd->sub.len - 1].range.end_line,
                                 cmd->sub.items[cmd->sub.len - 1].range.end_col);
}

static void parse_coproc(Parser *parser, BashCommand *cmd) {
    cmd->kind = BASH_CMD_COPROC;
    consume_reserved(parser, cmd);
    skip_blanks(parser);
    // coproc NAME compound-command: a name followed by a compound command.
    const size_t save = parser->i;
    size_t after = 0;
    const StrView w = peek_plain_word(parser, &after);
    if (w.len && !bash_lex_is_reserved(w)) {
        parser->i = after;
        skip_blanks(parser);
        if (bash_grammar_function_body(sv_make(parser->s.ptr, parser->end), here(parser))) {
            cmd->name = w;
            cmd->name_range = range(parser, normalize(parser, save), after);
        } else {
            parser->i = save;
        }
    }
    arena_push(&parser->res.arena, &cmd->sub, parse_command(parser));
    if (parser->failed) return;
    parser->last_end = offset_of(parser, cmd->sub.items[cmd->sub.len - 1].range.end_line,
                                 cmd->sub.items[cmd->sub.len - 1].range.end_col);
}

static void parse_arith_command(Parser *parser, BashCommand *cmd) {
    cmd->kind = BASH_CMD_ARITH;
    const size_t a = here(parser);
    advance_by(parser, 2);
    arena_push(&parser->res.arena, &cmd->keywords, range(parser, a, a + 2));
    arena_push(&parser->res.arena, &cmd->ariths, read_arith(parser, BASH_ARITH_PARENS));
    if (parser->failed) return;
    const size_t b = here(parser);
    advance_by(parser, 2);
    arena_push(&parser->res.arena, &cmd->keywords, range(parser, b, b + 2));
    parser->last_end = here(parser);
}

// --- [[ ]] -------------------------------------------------------------

// Inside [[ ]] newlines are skipped between terms, except right after
// a lone word: there bash wants a binary operator, and a newline is an
// error (`[[ a` newline `]]`), while `[[ -n a` newline `&& b ]]` is fine.
static void skip_cond_blanks(Parser *parser) {
    for (;;) {
        skip_blanks(parser);
        if (current_char(parser) == '\n') {
            consume_newline(parser);
        } else {
            break;
        }
    }
}

static BashConditionalToken cond_token(Parser *parser) {
    return bash_grammar_conditional_token(sv_make(parser->s.ptr, parser->end), parser->i);
}

static bool at_cond_end(Parser *parser) {
    skip_blanks(parser);
    return cond_token(parser) == BASH_COND_CLOSE_TEST;
}

static bool at_cond_newline(Parser *parser) {
    skip_blanks(parser);
    const BashConditionalToken token = cond_token(parser);
    return token == BASH_COND_NEWLINE || token == BASH_COND_EOF;
}

static void parse_cond(Parser *parser, BashCommand *cmd) {
    cmd->kind = BASH_CMD_COND;
    consume_reserved(parser, cmd);
    skip_cond_blanks(parser);
    if (at_cond_end(parser)) {
        fail(parser, here(parser), here(parser) + 2, SV_LIT("syntax error near `]]'"), "syntax-error");
        return;
    }
    parse_cond_or(parser, cmd);
    if (parser->failed) return;
    skip_cond_blanks(parser);
    if (!at_cond_end(parser)) {
        const size_t p = here(parser);
        {
            fail(parser, p, p + at_least_one(token_text_at(parser, p).len),
                 indexed_concat(&parser->res.arena,
                                SV_LIT("syntax error in conditional expression: unexpected token `"),
                                cond_token_text(parser), SV_LIT("'")),
                 "syntax-error");
            return;
        }
    }
    const size_t b = here(parser);
    advance_by(parser, 2);
    arena_push(&parser->res.arena, &cmd->keywords, range(parser, b, b + 2));
    parser->last_end = here(parser);
}

static StrView cond_token_text(Parser *parser) {
    if (at_end(parser)) return SV_LIT("newline");
    const StrView op = sv_from_cstr(peek_op(parser));
    if (op.len) return sv_eq_cstr(op, "\n") ? SV_LIT("newline") : op;
    return token_text_at(parser, here(parser));
}

static void push_cond_op(Parser *parser, BashCommand *cmd, BashTermKind kind, size_t len) {
    BashCondTerm t = {0};
    t.kind = kind;
    const size_t a = here(parser);
    advance_by(parser, len);
    t.word.range = range(parser, a, here(parser));
    t.word.text = sv_sub(parser->s, a, here(parser) - a);
    arena_push(&parser->res.arena, &cmd->cond, t);
}

static void parse_cond_or(Parser *parser, BashCommand *cmd) {
    if (!bash_recovery_enter(&parser->recovery)) {
        fail(parser, parser->i, parser->i + 1, SV_LIT("nesting too deep"), "syntax-error");
        return;
    }
    parse_cond_and(parser, cmd);
    if (parser->failed) goto done;
    for (;;) {
        skip_cond_blanks(parser);
        if (cond_token(parser) == BASH_COND_OR) {
            push_cond_op(parser, cmd, BASH_TERM_OR, 2);
            parse_cond_and(parser, cmd);
            if (parser->failed) goto done;
        } else {
            break;
        }
    }
done:
    bash_recovery_leave(&parser->recovery);
}

static void parse_cond_and(Parser *parser, BashCommand *cmd) {
    parse_cond_term(parser, cmd);
    if (parser->failed) return;
    for (;;) {
        skip_cond_blanks(parser);
        if (cond_token(parser) == BASH_COND_AND) {
            push_cond_op(parser, cmd, BASH_TERM_AND, 2);
            parse_cond_term(parser, cmd);
            if (parser->failed) return;
        } else {
            break;
        }
    }
}

static void cond_fail(Parser *parser, StrView message) {
    const size_t p = here(parser);
    fail(parser, p, p + (at_end(parser) ? 0 : at_least_one(token_text_at(parser, p).len)), message, "syntax-error");
}

static void parse_cond_term(Parser *parser, BashCommand *cmd) {
    if (!bash_recovery_enter(&parser->recovery)) {
        fail(parser, parser->i, parser->i + 1, SV_LIT("nesting too deep"), "syntax-error");
        return;
    }
    skip_cond_blanks(parser);
    if (at_end(parser)) {
        fail(parser, here(parser), here(parser), SV_LIT("unexpected EOF while looking for `]]'"), "unexpected-eof");
        goto done;
    }
    if (at_cond_end(parser)) {
        cond_fail(parser, SV_LIT("syntax error in conditional expression"));
        goto done;
    }
    if (cond_token(parser) == BASH_COND_NOT) {
        push_cond_op(parser, cmd, BASH_TERM_NOT, 1);
        parse_cond_term(parser, cmd);
        if (parser->failed) goto done;
        {
            goto done;
        }
    }
    if (cond_token(parser) == BASH_COND_OPEN_GROUP) {
        push_cond_op(parser, cmd, BASH_TERM_OPEN, 1);
        parse_cond_or(parser, cmd);
        if (parser->failed) goto done;
        skip_cond_blanks(parser);
        if (cond_token(parser) != BASH_COND_CLOSE_GROUP) {
            cond_fail(parser, SV_LIT("syntax error in conditional expression: expected `)'"));
            goto done;
        }
        push_cond_op(parser, cmd, BASH_TERM_CLOSE, 1);
        {
            goto done;
        }
    }
    BashCondTerm first = {0};
    first.word = parse_cond_word(parser);
    if (parser->failed) goto done;
    const StrView w1 = first.word.text;
    if (bash_lex_is_unary_test(w1) && !at_cond_end(parser)) {
        if (at_cond_newline(parser)) {
            cond_fail(parser, SV_LIT("unexpected argument `newline' to conditional unary operator"));
            goto done;
        }
        const BashConditionalToken token = cond_token(parser);
        if (token != BASH_COND_AND && token != BASH_COND_OR && token != BASH_COND_CLOSE_GROUP) {
            const size_t save = parser->i;
            BashWord operand = parse_cond_word(parser);
            if (parser->failed) goto done;
            skip_blanks(parser);
            // `-a` and friends can also be a plain string compared by a
            // binary operator: [[ -n == x ]].
            const StrView next = peek_cond_word_text(parser);
            if (!bash_lex_is_binary_test(next)) {
                first.kind = BASH_TERM_UNARY_OP;
                arena_push(&parser->res.arena, &cmd->cond, first);
                BashCondTerm t = {0};
                t.word = operand;
                arena_push(&parser->res.arena, &cmd->cond, t);
                {
                    goto done;
                }
            }
            parser->i = save;
        }
    }
    arena_push(&parser->res.arena, &cmd->cond, first);
    if (at_cond_end(parser)) {
        goto done;
    }
    skip_blanks(parser);
    const BashConditionalToken token = cond_token(parser);
    if (token == BASH_COND_AND || token == BASH_COND_OR || token == BASH_COND_CLOSE_GROUP) {
        goto done;
    }
    const StrView op = at_cond_newline(parser) ? SV_LIT("newline") : peek_cond_word_text(parser);
    if (!bash_lex_is_binary_test(op)) {
        {
            cond_fail(parser, indexed_concat(&parser->res.arena, SV_LIT("unexpected token `"),
                                             ((!op.len) ? cond_token_text(parser) : op),
                                             SV_LIT("', conditional binary operator expected")));
            goto done;
        }
    }
    BashCondTerm bop = {0};
    bop.kind = BASH_TERM_BINARY_OP;
    bop.word = parse_cond_word(parser);
    if (parser->failed) goto done;
    arena_push(&parser->res.arena, &cmd->cond, bop);
    skip_blanks(parser);
    if (at_cond_newline(parser)) {
        cond_fail(parser, SV_LIT("unexpected argument `newline' to conditional binary operator"));
        goto done;
    }
    if (at_cond_end(parser)) {
        cond_fail(parser, SV_LIT("unexpected argument `]]' to conditional binary operator"));
        goto done;
    }
    BashCondTerm rhs = {0};
    const BashConditionalRhs rhs_kind = bash_grammar_conditional_rhs(op);
    rhs.word = rhs_kind == BASH_COND_REGEX_RHS ? parse_regex_word(parser) : parse_cond_word(parser);
    if (parser->failed) goto done;
    rhs.pattern = rhs_kind != BASH_COND_LITERAL_RHS;
    arena_push(&parser->res.arena, &cmd->cond, rhs);
done:
    bash_recovery_leave(&parser->recovery);
}

static StrView peek_cond_word_text(Parser *parser) {
    const char c = current_char(parser);
    if (c == '<' || c == '>') return sv_sub(parser->s, here(parser), 1);
    return token_text_at(parser, here(parser));
}

// A word inside [[ ]]: `<` and `>` are words (string comparisons), and
// `&&`, `||`, `(`, `)` end it.
static BashWord parse_cond_word(Parser *parser) {
    const size_t start = here(parser);
    BashWord w = {0};
    const char c = current_char(parser);
    if (c == '<' || c == '>') {
        advance(parser);
    } else {
        if (bash_lex_is_meta(c)) {
            if (at_end(parser)) {
                fail(parser, here(parser), here(parser), SV_LIT("unexpected EOF while looking for `]]'"),
                     "unexpected-eof");
                return (BashWord){0};
            }
            {
                fail(parser, here(parser), here(parser) + 1,
                     indexed_concat(&parser->res.arena,
                                    SV_LIT("syntax error in conditional expression: unexpected token `"),
                                    cond_token_text(parser), SV_LIT("'")),
                     "syntax-error");
                return (BashWord){0};
            }
        }
        {
            read_parts(parser, BASH_WORD_NORMAL, &w.parts, false, 0);
            if (parser->failed) return (BashWord){0};
        }
    }
    w.range = range(parser, start, here(parser));
    w.text = sv_sub(parser->s, start, here(parser) - start);
    parser->last_end = here(parser);
    return w;
}

// The right side of =~: a regex, which may hold parentheses and `|` and
// ends at a blank outside them.
static BashWord parse_regex_word(Parser *parser) {
    const size_t start = here(parser);
    BashWord w = {0};
    {
        read_parts(parser, BASH_WORD_REGEX, &w.parts, false, 0);
        if (parser->failed) return (BashWord){0};
    }
    w.range = range(parser, start, here(parser));
    w.text = sv_sub(parser->s, start, here(parser) - start);
    if ((!w.text.len)) {
        unexpected(parser, false);
        return (BashWord){0};
    }
    return w;
}

// --- Simple commands ---------------------------------------------------

static bool at_redirect(Parser *parser) {
    current_char(parser); // Preserve normalization of the current cursor.
    return bash_lex_redirect_ahead(sv_make(parser->s.ptr, parser->end), parser->i);
}

static BashRedirect parse_redirect(Parser *parser) {
    BashRedirect r = {.heredoc_id = -1};
    const size_t start = here(parser);
    Str fd = {0};
    const BashRedirectPrefix prefix = bash_lex_redirect_prefix(sv_make(parser->s.ptr, parser->end), start, &fd);
    if (prefix.fd_end != start) {
        r.fd = indexed_take(&parser->res.arena, &fd);
        r.fd_range = range(parser, start, prefix.fd_end);
    }
    str_free(&fd);
    r.op = sv_from_cstr(prefix.op);
    parser->i = prefix.target_start;
    if (bash_lex_is_meta(current_char(parser)) &&
        !((current_char(parser) == '<' || current_char(parser) == '>') && peek_next(parser) == '(')) {
        unexpected(parser, true);
        return (BashRedirect){0};
    }
    {
        r.target = parse_word(parser);
        if (parser->failed) return (BashRedirect){0};
    }
    if (sv_eq_cstr(r.op, "<<") || sv_eq_cstr(r.op, "<<-")) {
        r.heredoc = true;
        Str delimiter = {0};
        r.heredoc_quoted = bash_heredoc_delimiter(r.target.text, &delimiter);
        r.delimiter = indexed_take(&parser->res.arena, &delimiter);
        r.heredoc_id = (int)parser->heredocs.len;
        arena_push(&parser->res.arena, &parser->heredocs, ((HeredocResult){0}));
        arena_push(&parser->res.arena, &parser->pending,
                   ((PendingHeredoc){r.heredoc_id, r.delimiter, r.heredoc_quoted, sv_eq_cstr(r.op, "<<-"), start}));
    }
    r.range = range(parser, start, here(parser));
    parser->last_end = here(parser);
    return r;
}

// name=, name+=, name[...]= at the cursor?
static bool looks_like_assignment(Parser *parser) {
    return bash_lex_assignment_ahead(sv_make(parser->s.ptr, parser->end), here(parser));
}

// At an assignment (LooksLikeAssignment), is its value an array: `=(`?
static bool array_assignment_ahead(Parser *parser) {
    return bash_lex_array_assignment_ahead(parser->s, parser->end, here(parser));
}

static BashAssignment parse_assignment(Parser *parser) {
    BashAssignment a = {0};
    const size_t start = here(parser);
    size_t length = 0;
    while (bash_lex_is_name_char(current_char(parser))) {
        length++;
        advance(parser);
    }
    a.name = plain_name(parser, start, length);
    a.name_range = range(parser, start, here(parser));
    if (current_char(parser) == '[') {
        advance(parser);
        a.has_subscript = true;
        const size_t sa = here(parser);
        {
            a.subscript_arith = read_arith(parser, BASH_ARITH_BRACKET);
            if (parser->failed) return (BashAssignment){0};
        }
        a.subscript = sv_sub(parser->s, sa, here(parser) - sa);
        advance(parser); // ]
    }
    if (current_char(parser) == '+') {
        a.append = true;
        advance(parser);
    }
    advance(parser); // =
    const size_t value_start = here(parser);
    if (current_char(parser) == '(') {
        a.is_array = true;
        advance(parser);
        for (;;) {
            skip_newlines(parser);
            if (current_char(parser) == ')') {
                advance(parser);
                break;
            }
            if (at_end(parser)) {
                fail(parser, here(parser), here(parser), SV_LIT("unexpected EOF while looking for matching `)'"),
                     "unexpected-eof");
                return (BashAssignment){0};
            }
            if (bash_lex_is_meta(current_char(parser))) {
                unexpected(parser, false);
                return (BashAssignment){0};
            }
            {
                arena_push(&parser->res.arena, &a.elements, parse_word(parser));
                if (parser->failed) return (BashAssignment){0};
            }
        }
        a.value.range = range(parser, value_start, here(parser));
        a.value.text = sv_sub(parser->s, value_start, here(parser) - value_start);
    } else if (!bash_lex_is_meta(current_char(parser))) {
        {
            a.value = parse_word(parser);
            if (parser->failed) return (BashAssignment){0};
        }
    } else {
        a.value.range = range(parser, value_start, value_start);
    }
    a.range = range(parser, start, here(parser));
    parser->last_end = here(parser);
    return a;
}

static void parse_simple(Parser *parser, BashCommand *cmd) {
    cmd->kind = BASH_CMD_SIMPLE;
    bool declaration = false;
    bool takes_assignments = false;
    for (;;) {
        skip_blanks(parser);
        const char c = current_char(parser);
        if (c == '#') {
            // A `#` starting a word starts a comment, which ends the
            // command; the newline after it is the terminator.
            skip_comment(parser);
            break;
        }
        if (at_redirect(parser)) {
            arena_push(&parser->res.arena, &cmd->redirects, parse_redirect(parser));
            if (parser->failed) return;
            continue;
        }
        const bool procsub = (c == '<' || c == '>') && peek_next(parser) == '(';
        if (bash_lex_is_meta(c) && !procsub) break;
        // name=(...) is an assignment before the command name and an
        // argument of declare & co.; bash also reads it, as one word, after
        // alias, eval and let (`eval a=( $x )`), and nowhere else.
        if (cmd->words.len && !declaration && takes_assignments && looks_like_assignment(parser) &&
            array_assignment_ahead(parser)) {
            BashAssignment a = parse_assignment(parser);
            if (parser->failed) return;
            BashWord w = {0};
            w.range = a.range;
            const size_t s0 = offset_of(parser, a.range.line, a.range.col);
            w.text = sv_sub(parser->s, s0, offset_of(parser, a.range.end_line, a.range.end_col) - s0);
            for (size_t j = 0; j < a.elements.len; j++) {
                BashWord e = a.elements.items[j];
                for (size_t k = 0; k < e.parts.len; k++)
                    arena_push(&parser->res.arena, &w.parts, e.parts.items[k]);
            }
            arena_push(&parser->res.arena, &cmd->words, w);
            continue;
        }
        if (((!cmd->words.len) || declaration) && looks_like_assignment(parser)) {
            BashAssignment a = parse_assignment(parser);
            if (parser->failed) return;
            if (declaration) {
                a.declaration = true;
                BashWord w = {0};
                w.range = a.range;
                const size_t s0 = offset_of(parser, a.range.line, a.range.col);
                w.text = sv_sub(parser->s, s0, offset_of(parser, a.range.end_line, a.range.end_col) - s0);
                w.parts = a.value.parts;
                arena_push(&parser->res.arena, &cmd->words, w);
            }
            arena_push(&parser->res.arena, &cmd->assignments, a);
            continue;
        }
        BashWord w = parse_word(parser);
        if (parser->failed) return;
        if ((!cmd->words.len)) {
            // name () compound-command: a function definition.
            const size_t save = parser->i;
            skip_blanks(parser);
            if (current_char(parser) == '(' && (!cmd->assignments.len) && (!cmd->redirects.len)) {
                advance(parser);
                skip_blanks(parser);
                if (current_char(parser) != ')') {
                    unexpected(parser, false);
                    return;
                }
                advance(parser);
                cmd->kind = BASH_CMD_FUNCTION;
                cmd->name = w.text;
                cmd->name_range = w.range;
                parse_function_body(parser, cmd);
                if (parser->failed) return;
                return;
            }
            parser->i = save;
            StrView lit;
            if (bash_word_literal(&parser->res.arena, &w, &lit)) {
                declaration = bash_lex_is_declaration(lit);
                takes_assignments = sv_eq_cstr(lit, "alias") || sv_eq_cstr(lit, "eval") || sv_eq_cstr(lit, "let");
            }
        }
        arena_push(&parser->res.arena, &cmd->words, w);
    }
    if ((!cmd->words.len) && (!cmd->assignments.len) && (!cmd->redirects.len)) {
        unexpected(parser, false);
        return;
    }
}

// --- Words ---------------------------------------------------------------

static BashWord parse_word(Parser *parser) {
    const size_t start = here(parser);
    BashWord w = {0};
    {
        read_parts(parser, BASH_WORD_NORMAL, &w.parts, false, 0);
        if (parser->failed) return (BashWord){0};
    }
    w.range = range(parser, start, here(parser));
    w.text = sv_sub(parser->s, start, here(parser) - start);
    parser->last_end = here(parser);
    return w;
}

static void flush_literal(Parser *parser, BashWordParts *parts, size_t *lit_start, size_t now, bool in_dq) {
    if (*lit_start == SV_NPOS) return;
    if (now > *lit_start) {
        BashWordPart p = {0};
        p.kind = BASH_PART_LITERAL;
        p.range = range(parser, *lit_start, now);
        p.text = sv_sub(parser->s, *lit_start, now - *lit_start);
        p.quoted = in_dq;
        arena_push(&parser->res.arena, parts, p);
    }
    *lit_start = SV_NPOS;
}

// Reads word parts until the mode's end. `extra_stop` is a further
// character that ends a ParamArg word (`/` or `:`), 0 for none.
static void read_parts(Parser *parser, BashWordMode mode, BashWordParts *parts, bool in_dq, char extra_stop) {
    if (!bash_recovery_enter(&parser->recovery)) {
        fail(parser, parser->i, parser->i + 1, SV_LIT("nesting too deep"), "syntax-error");
        return;
    }
    size_t lit = SV_NPOS;
    BashWordScan scan = {mode, 0, in_dq, extra_stop};
    const bool quoted_expansion = in_dq || mode == BASH_WORD_DOUBLE_QUOTED || mode == BASH_WORD_HEREDOC;
    for (;;) {
        const size_t p = here(parser);
        size_t next = p;
        const BashWordAction action =
            bash_lex_word_action(sv_make(parser->s.ptr, parser->end), &next, &scan, !parts->len && lit == SV_NPOS);
        if (action == BASH_WORD_STOP) break;
        if (action == BASH_WORD_LITERAL) {
            if (lit == SV_NPOS) lit = p;
            parser->i = next;
            continue;
        }

        flush_literal(parser, parts, &lit, p, in_dq);
        BashWordPart part = {0};
        switch (action) {
            case BASH_WORD_SINGLE_QUOTE: part = read_single_quoted(parser); break;
            case BASH_WORD_DOUBLE_QUOTE: part = read_double_quoted(parser, BASH_PART_DOUBLE_QUOTED, 1); break;
            case BASH_WORD_DOLLAR: part = read_dollar(parser, quoted_expansion); break;
            case BASH_WORD_BACKQUOTE: part = read_backquote(parser, quoted_expansion); break;
            case BASH_WORD_PROCESS: part = read_process_sub(parser); break;
            case BASH_WORD_GLOB: part = read_ext_glob(parser); break;
            case BASH_WORD_LITERAL:
            case BASH_WORD_STOP: continue;
        }
        if (parser->failed) break;
        arena_push(&parser->res.arena, parts, part);
    }
    if (!parser->failed) flush_literal(parser, parts, &lit, here(parser), in_dq);
    bash_recovery_leave(&parser->recovery);
}

static BashWordPart read_single_quoted(Parser *parser) {
    BashWordPart part = {0};
    part.kind = BASH_PART_SINGLE_QUOTED;
    const size_t a = here(parser);
    const size_t q = sv_find_char(sv_make(parser->s.ptr, parser->end), '\'', a + 1);
    if (q == SV_NPOS) {
        {
            fail(parser, a, a + 1, SV_LIT("unexpected EOF while looking for matching `''"), "unexpected-eof");
            return (BashWordPart){0};
        }
    }
    parser->i = normalize(parser, q + 1);
    part.range = range(parser, a, q + 1);
    part.text = sv_sub(parser->s, a, q + 1 - a);
    return part;
}

static BashWordPart read_double_quoted(Parser *parser, BashPartKind kind, size_t open_len) {
    BashWordPart part = {0};
    part.kind = kind;
    const size_t a = here(parser);
    advance_by(parser, open_len);
    {
        read_parts(parser, BASH_WORD_DOUBLE_QUOTED, &part.parts, true, 0);
        if (parser->failed) return (BashWordPart){0};
    }
    if (current_char(parser) != '"') {
        fail(parser, a, a + open_len, SV_LIT("unexpected EOF while looking for matching `\"'"), "unexpected-eof");
        return (BashWordPart){0};
    }
    advance(parser);
    part.range = range(parser, a, here(parser));
    part.text = sv_sub(parser->s, a, here(parser) - a);
    for (size_t j = 0; j < part.parts.len; j++)
        part.parts.items[j].quoted = true;
    return part;
}

static BashWordPart read_dollar(Parser *parser, bool in_dq) {
    const size_t a = here(parser);
    const char n1 = peek_next(parser);
    if (n1 == '\'') {
        // $'...': a backslash escapes the next character, the quote included.
        BashWordPart part = {0};
        part.kind = BASH_PART_ANSI_C;
        size_t p = normalize(parser, a + 1) + 1;
        while (p < parser->end && parser->s.ptr[p] != '\'') {
            if (parser->s.ptr[p] == '\\') p++;
            p++;
        }
        if (p >= parser->end) {
            fail(parser, a, a + 2, SV_LIT("unexpected EOF while looking for matching `''"), "unexpected-eof");
            return (BashWordPart){0};
        }
        parser->i = normalize(parser, p + 1);
        part.range = range(parser, a, p + 1);
        part.text = sv_sub(parser->s, a, p + 1 - a);
        part.quoted = in_dq;
        return part;
    }
    if (n1 == '"') {
        BashWordPart part = read_double_quoted(parser, BASH_PART_LOCALE, 2);
        if (parser->failed) return (BashWordPart){0};
        return part;
    }
    if (n1 == '(') {
        if (peek_ahead(parser, 2) == '(' && bash_lex_looks_like_arith(parser->s, parser->end, a, 3)) {
            BashWordPart part = {0};
            part.kind = BASH_PART_ARITH_SUB;
            advance_by(parser, 3);
            {
                part.arith = read_arith(parser, BASH_ARITH_PARENS);
                if (parser->failed) return (BashWordPart){0};
            }
            advance_by(parser, 2);
            part.range = range(parser, a, here(parser));
            part.text = sv_sub(parser->s, a, here(parser) - a);
            part.quoted = in_dq;
            return part;
        }
        BashWordPart part = {0};
        part.kind = BASH_PART_COMMAND_SUB;
        advance_by(parser, 2);
        BashGrammarStop stop = {0};
        stop.paren = true;
        {
            part.body = parse_list(parser, stop, true);
            if (parser->failed) return (BashWordPart){0};
        }
        skip_newlines(parser);
        if (current_char(parser) != ')') {
            if (at_end(parser)) {
                fail(parser, a, a + 2, SV_LIT("unexpected EOF while looking for matching `)'"), "unexpected-eof");
                return (BashWordPart){0};
            }
            {
                unexpected(parser, false);
                return (BashWordPart){0};
            }
        }
        advance(parser);
        part.range = range(parser, a, here(parser));
        part.text = sv_sub(parser->s, a, here(parser) - a);
        part.quoted = in_dq;
        return part;
    }
    if (n1 == '[') {
        BashWordPart part = {0};
        part.kind = BASH_PART_ARITH_SUB;
        advance_by(parser, 2);
        {
            part.arith = read_arith(parser, BASH_ARITH_BRACKET);
            if (parser->failed) return (BashWordPart){0};
        }
        advance(parser);
        part.range = range(parser, a, here(parser));
        part.text = sv_sub(parser->s, a, here(parser) - a);
        part.quoted = in_dq;
        return part;
    }
    if (n1 == '{') {
        const char n2 = peek_ahead(parser, 2);
        if (bash_lex_is_blank(n2) || n2 == '\n' || n2 == '|') {
            // ${ list; } and ${| list; }: bash 5.3's command substitution
            // in the current shell.
            BashWordPart part = {0};
            part.kind = BASH_PART_COMMAND_SUB;
            advance_by(parser, n2 == '|' ? 3 : 2);
            BashGrammarStop stop = {0};
            stop.brace = true;
            {
                part.body = parse_list(parser, stop, true);
                if (parser->failed) return (BashWordPart){0};
            }
            skip_newlines(parser);
            if (current_char(parser) != '}') {
                fail(parser, a, a + 2, SV_LIT("unexpected EOF while looking for matching `}'"), "unexpected-eof");
                return (BashWordPart){0};
            }
            advance(parser);
            part.range = range(parser, a, here(parser));
            part.text = sv_sub(parser->s, a, here(parser) - a);
            part.quoted = in_dq;
            return part;
        }
        return read_param_expansion(parser, in_dq);
    }
    // $name, $1, $@ ...
    BashWordPart part = {0};
    part.kind = BASH_PART_PARAM;
    part.quoted = in_dq;
    advance(parser);
    read_parameter_name(parser, &part, false);
    part.range = range(parser, a, here(parser));
    part.text = sv_sub(parser->s, a, here(parser) - a);
    return part;
}

static void read_parameter_name(Parser *parser, BashWordPart *part, bool braced) {
    const StrView text = sv_make(parser->s.ptr, parser->end);
    const BashParameterName name = bash_lex_parameter_name(text, here(parser), braced);
    part->indirect = name.indirect;
    part->length = name.length_prefix;
    if (!braced && name.start >= parser->end) {
        part->name = SV_LIT("\0");
    } else {
        part->name = plain_name(parser, name.start, name.length);
    }
    parser->i = name.end;
    part->name_range = range(parser, name.start, name.end);
}

static BashWordPart read_param_expansion(Parser *parser, bool in_dq) {
    BashWordPart part = {0};
    part.kind = BASH_PART_PARAM;
    part.braced = true;
    part.quoted = in_dq;
    const size_t a = here(parser);
    advance_by(parser, 2);
    read_parameter_name(parser, &part, true);
    if (part.name.len && current_char(parser) == '[') {
        advance(parser);
        part.has_subscript = true;
        const size_t sa = here(parser);
        {
            part.subscript_arith = read_arith(parser, BASH_ARITH_BRACKET);
            if (parser->failed) return (BashWordPart){0};
        }
        part.subscript = sv_sub(parser->s, sa, here(parser) - sa);
        advance(parser);
    }
    if (part.indirect && (current_char(parser) == '*' || current_char(parser) == '@') && peek_next(parser) == '}') {
        part.op = current_char(parser) == '*' ? SV_LIT("!*") : SV_LIT("!@");
        advance(parser);
    }
    if (current_char(parser) != '}') {
        const char *op = bash_lex_parameter_operator(sv_make(parser->s.ptr, parser->end), here(parser));
        if (*op) {
            part.op = sv_from_cstr(op);
            advance_by(parser, part.op.len);
        }
        if ((!part.op.len) || (!part.name.len)) {
            // Not a form bash knows (`${$x}`, `${a b}`): bash reports a bad
            // substitution when it runs, not when it reads. Read to the brace.
            part.op = (!part.op.len) ? SV_LIT("?bad") : part.op;
            {
                arena_push(&parser->res.arena, &part.args, read_param_word(parser, in_dq, 0));
                if (parser->failed) return (BashWordPart){0};
            }
        } else if (part.op.ptr[0] == '/') {
            {
                arena_push(&parser->res.arena, &part.args, read_param_word(parser, in_dq, '/'));
                if (parser->failed) return (BashWordPart){0};
            }
            if (current_char(parser) == '/') {
                advance(parser);
                {
                    arena_push(&parser->res.arena, &part.args, read_param_word(parser, in_dq, 0));
                    if (parser->failed) return (BashWordPart){0};
                }
            }
        } else if (sv_eq_cstr(part.op, ":")) {
            {
                arena_push(&parser->res.arena, &part.args, read_param_word(parser, in_dq, ':'));
                if (parser->failed) return (BashWordPart){0};
            }
            if (current_char(parser) == ':') {
                advance(parser);
                {
                    arena_push(&parser->res.arena, &part.args, read_param_word(parser, in_dq, 0));
                    if (parser->failed) return (BashWordPart){0};
                }
            }
        } else {
            {
                arena_push(&parser->res.arena, &part.args, read_param_word(parser, in_dq, 0));
                if (parser->failed) return (BashWordPart){0};
            }
        }
    }
    if (current_char(parser) != '}') {
        fail(parser, a, a + 2, SV_LIT("unexpected EOF while looking for matching `}'"), "unexpected-eof");
        return (BashWordPart){0};
    }
    advance(parser);
    part.range = range(parser, a, here(parser));
    part.text = sv_sub(parser->s, a, here(parser) - a);
    return part;
}

static BashWord read_param_word(Parser *parser, bool in_dq, char extra_stop) {
    BashWord w = {0};
    const size_t a = here(parser);
    {
        read_parts(parser, BASH_WORD_PARAMETER, &w.parts, in_dq, extra_stop);
        if (parser->failed) return (BashWord){0};
    }
    w.range = range(parser, a, here(parser));
    w.text = sv_sub(parser->s, a, here(parser) - a);
    return w;
}

static BashWordPart read_backquote(Parser *parser, bool in_dq) {
    BashWordPart part = {0};
    part.kind = BASH_PART_COMMAND_SUB;
    part.backquoted = true;
    part.quoted = in_dq;
    const size_t a = here(parser);
    const size_t p = bash_lex_backquote_end(sv_make(parser->s.ptr, parser->end), a + 1);
    if (p == SV_NPOS) {
        fail(parser, a, a + 1, SV_LIT("unexpected EOF while looking for matching ``'"), "unexpected-eof");
        return (BashWordPart){0};
    }
    // Bash reads what is between backquotes when it runs it, so an error
    // in there is not a syntax error of the script; still, parse it for
    // the names it uses.
    const size_t save_end = parser->end;
    Pending save_pending = parser->pending;
    parser->pending = (Pending){0};
    const int save_depth = parser->recovery.depth;
    parser->end = p;
    parser->i = a + 1;
    part.body = parse_list(parser, (BashGrammarStop){0}, true);
    if (parser->failed) {
        part.body = NULL;
        parser->failed = false;
    }
    parser->end = save_end;
    parser->pending = save_pending;
    parser->recovery.depth = save_depth;
    parser->i = normalize(parser, p + 1);
    part.range = range(parser, a, p + 1);
    part.text = sv_sub(parser->s, a, p + 1 - a);
    return part;
}

static BashWordPart read_process_sub(Parser *parser) {
    BashWordPart part = {0};
    part.kind = BASH_PART_PROCESS_SUB;
    const size_t a = here(parser);
    advance_by(parser, 2);
    BashGrammarStop stop = {0};
    stop.paren = true;
    {
        part.body = parse_list(parser, stop, true);
        if (parser->failed) return (BashWordPart){0};
    }
    skip_newlines(parser);
    if (current_char(parser) != ')') {
        if (at_end(parser)) {
            fail(parser, a, a + 2, SV_LIT("unexpected EOF while looking for matching `)'"), "unexpected-eof");
            return (BashWordPart){0};
        }
        {
            unexpected(parser, false);
            return (BashWordPart){0};
        }
    }
    advance(parser);
    part.range = range(parser, a, here(parser));
    part.text = sv_sub(parser->s, a, here(parser) - a);
    return part;
}

static BashWordPart read_ext_glob(Parser *parser) {
    BashWordPart part = {0};
    part.kind = BASH_PART_EXT_GLOB;
    const size_t a = here(parser);
    advance_by(parser, 2);
    {
        read_parts(parser, BASH_WORD_EXTGLOB, &part.parts, false, 0);
        if (parser->failed) return (BashWordPart){0};
    }
    if (current_char(parser) != ')') {
        fail(parser, a, a + 2, SV_LIT("unexpected EOF while looking for matching `)'"), "unexpected-eof");
        return (BashWordPart){0};
    }
    advance(parser);
    part.range = range(parser, a, here(parser));
    part.text = sv_sub(parser->s, a, here(parser) - a);
    return part;
}

// --- Arithmetic --------------------------------------------------------

// Reads the expression and leaves the cursor on its closer.
static BashArith read_arith(Parser *parser, BashArithCloser closer) {
    if (!bash_recovery_enter(&parser->recovery)) {
        fail(parser, parser->i, parser->i + 1, SV_LIT("nesting too deep"), "syntax-error");
        return (BashArith){0};
    }
    BashArith ar = {0};
    Spans skip = {0};
    const size_t a = here(parser);
    int depth = 0;
    for (;;) {
        parser->i = here(parser);
        const BashArithAction action =
            bash_arith_scan_next(sv_make(parser->s.ptr, parser->end), closer, &parser->i, &depth);
        if (action == BASH_ARITH_STOP) break;
        switch (action) {
            case BASH_ARITH_EOF: {
                fail(parser, a, a,
                     sv_from_cstr(closer == BASH_ARITH_BRACKET ? "unexpected EOF while looking for matching `]'"
                                                               : "unexpected EOF while looking for matching `)'"),
                     "unexpected-eof");
                goto done;
            }
            case BASH_ARITH_MISSING_EXPRESSION: {
                fail(parser, parser->i, parser->i + 2, SV_LIT("syntax error: arithmetic expression required"),
                     "syntax-error");
                goto done;
            }
            case BASH_ARITH_UNEXPECTED_PAREN: {
                fail(parser, parser->i, parser->i + 1, SV_LIT("syntax error near unexpected token `)'"),
                     "syntax-error");
                goto done;
            }
            case BASH_ARITH_DOLLAR:
                arena_push(&parser->res.arena, &ar.parts, read_dollar(parser, false));
                if (parser->failed) goto done;
                break;
            case BASH_ARITH_BACKQUOTE:
                arena_push(&parser->res.arena, &ar.parts, read_backquote(parser, false));
                if (parser->failed) goto done;
                break;
            case BASH_ARITH_DOUBLE_QUOTE: {
                // The expansions count, the surrounding quoted text does not.
                const size_t from = parser->i;
                BashWordPart quoted = read_double_quoted(parser, BASH_PART_DOUBLE_QUOTED, 1);
                if (parser->failed) goto done;
                for (size_t j = 0; j < quoted.parts.len; j++) {
                    BashWordPart part = quoted.parts.items[j];
                    if (part.kind != BASH_PART_LITERAL) arena_push(&parser->res.arena, &ar.parts, part);
                }
                arena_push(&parser->res.arena, &skip, ((BashArithSpan){from, here(parser)}));
                break;
            }
            case BASH_ARITH_SINGLE_QUOTE:
                read_single_quoted(parser);
                if (parser->failed) goto done;
                break;
            case BASH_ARITH_STOP: break;
        }
    }
    const size_t b = here(parser);
    ar.range = range(parser, a, b);
    ar.text = sv_sub(parser->s, a, b - a);
    extract_arith_refs(parser, a, b, &ar, skip);
done:
    bash_recovery_leave(&parser->recovery);
    return ar;
}

static void extract_arith_refs(Parser *parser, size_t a, size_t b, BashArith *ar, Spans skip) {
    for (size_t j = 0; j < ar->parts.len; j++) {
        BashRange r = ar->parts.items[j].range;
        arena_push(&parser->res.arena, &skip,
                   ((BashArithSpan){offset_of(parser, r.line, r.col), offset_of(parser, r.end_line, r.end_col)}));
    }
    ArithOutput output = {parser, ar};
    bash_arith_scan_refs(parser->s, ((BashArithSpan){a, b}), skip.items, skip.len, arith_ref, &output);
}

BashParseResult bash_parse(StrView source) {
    Parser parser = {0};
    parser.s = indexed_keep(&parser.res.arena, source);
    parser.end = parser.s.len;
    size_t count = 1;
    for (size_t i = 0; i < source.len; i++)
        if (source.ptr[i] == '\n') count++;
    bash_source_map_init(&parser.source, count);
    bash_source_set_line(&parser.source, 0, 0);
    size_t row = 1;
    for (size_t i = 0; i < source.len; i++)
        if (source.ptr[i] == '\n') bash_source_set_line(&parser.source, row++, i + 1);
    for (;;) {
        parse_top_level(&parser);
        if (!parser.failed) break;
        if (!parser.res.has_syntax_error) {
            parser.res.has_syntax_error = true;
            arena_push(&parser.res.arena, &parser.res.errors, parser.failure);
        }
        parser.failed = false;
        parser.end = parser.s.len;
        parser.pending.len = 0;
        size_t next = bash_recovery_next_line(&parser.recovery, parser.s, parser.i, parser.failure_pos);
        if (next == SV_NPOS) break;
        parser.i = next;
    }
    parser.res.program.range = range(&parser, 0, parser.s.len);
    if (parser.heredocs.len) fix_list(&parser, &parser.res.program);
    bash_source_map_free(&parser.source);
    bash_recovery_free(&parser.recovery);
    return parser.res;
}
void bash_parse_free(BashParseResult *res) {
    arena_free(&res->arena);
    *res = (BashParseResult){0};
}
