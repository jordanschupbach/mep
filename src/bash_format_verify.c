#include "bash_format_internal.h"

// Signatures preserve literal text but compare nested substitutions by structure.
typedef struct {
    const BashFormatSource *src;
    const void *node;
} Signature;

static void sign_list(const BashFormatSource *s, const BashList *list, Str *out);
static void sign_command(const BashFormatSource *s, const BashCommand *c, Str *out);
static Str sign_span(const BashFormatSource *s, BashRange range, const BashWordParts *parts);

static bool sign_embedded(void *data, StrView text, Str *out) {
    (void)data;
    BashFormatSource src = bash_source_parse(text);
    bool ok = !src.parse.has_syntax_error;
    if (ok) sign_list(&src, &src.parse.program, out);
    bash_source_free(&src);
    return ok;
}

static Str sign_substitution(void *data) {
    const Signature *ctx = data;
    Str out = {0};
    sign_list(ctx->src, ctx->node, &out);
    return out;
}

static const BashWordPart *part_at(void *data, size_t i) {
    const Signature *ctx = data;
    const BashWordParts *parts = ctx->node;
    return &parts->items[i];
}

static BashRange part_range(void *data, size_t i) {
    return part_at(data, i)->range;
}

static Str sign_part(void *data, size_t i) {
    const Signature *ctx = data;
    const BashWordPart *p = part_at(data, i);
    switch (p->kind) {
        case BASH_PART_COMMAND_SUB:
        case BASH_PART_PROCESS_SUB:
            return bash_format_substitution_signature(p->text, p->kind == BASH_PART_PROCESS_SUB, p->backquoted,
                                                      p->body != NULL, sign_embedded, sign_substitution,
                                                      &(Signature){ctx->src, p->body});
        case BASH_PART_ARITH_SUB: return bash_format_arithmetic_signature(p->arith.text);
        case BASH_PART_DOUBLE_QUOTED:
        case BASH_PART_LOCALE: return sign_span(ctx->src, p->range, &p->parts);
        case BASH_PART_PARAM: {
            BashWordParts children = {0};
            for (size_t j = 0; j < p->args.len; j++) {
                const BashWordParts *parts = &p->args.items[j].parts;
                for (size_t k = 0; k < parts->len; k++)
                    array_push(&children, parts->items[k]);
            }
            Str out = sign_span(ctx->src, p->range, &children);
            array_free(&children);
            return out;
        }
        default: return str_from(p->text);
    }
}

static Str sign_span(const BashFormatSource *s, BashRange range, const BashWordParts *parts) {
    static const BashFormatSpanOps ops = {part_range, sign_part};
    return bash_format_span_signature(s->text, &s->starts, range, parts->len, &ops, &(Signature){s, parts});
}

static void append_owned(Str *out, Str value) {
    str_append(out, str_view(&value));
    str_free(&value);
}

static void sign_word(const BashFormatSource *s, const BashWord *w, Str *out) {
    append_owned(out, sign_span(s, w->range, &w->parts));
}

static void sign_redirect(const BashFormatSource *s, const BashRedirect *r, Str *out) {
    str_append_cstr(out, "R{");
    str_append(out, r->fd);
    str_append(out, r->op);
    if (r->heredoc) {
        bash_format_heredoc_signature(out, r->target.text, r->body_range.line, r->body_range.end_line,
                                      sv_eq_cstr(r->op, "<<-"), s->lines.len, bash_source_line, s);
    } else
        sign_word(s, &r->target, out);
    str_push(out, '}');
}

static void assignment_word(void *data, size_t i, Str *out) {
    const Signature *ctx = data;
    const BashAssignment *a = ctx->node;
    sign_word(ctx->src, a->is_array ? &a->elements.items[i] : &a->value, out);
}

static void sign_child(void *data, BashFormatCommandChild group, size_t i, Str *out) {
    const Signature *ctx = data;
    const BashCommand *c = ctx->node;
    const BashFormatSource *s = ctx->src;
    switch (group) {
        case BASH_SIG_ASSIGNMENT: {
            const BashAssignment *a = &c->assignments.items[i];
            bash_format_assignment_signature(out, a->name, a->has_subscript ? &a->subscript : NULL, a->append,
                                             a->declaration, a->is_array, a->elements.len, assignment_word,
                                             &(Signature){s, a});
            break;
        }
        case BASH_SIG_REDIRECT: sign_redirect(s, &c->redirects.items[i], out); break;
        case BASH_SIG_BODY: sign_list(s, c->bodies.items[i], out); break;
        case BASH_SIG_ITEM: sign_word(s, &c->items.items[i], out); break;
        case BASH_SIG_ARITH: append_owned(out, bash_format_arithmetic(c->ariths.items[i].text, true)); break;
        case BASH_SIG_SUBJECT: sign_word(s, &c->subject, out); break;
        case BASH_SIG_COMMAND: sign_command(s, &c->sub.items[i], out); break;
        case BASH_SIG_WORD: {
            const BashWord *w = &c->words.items[i];
            // A declaration's argument is compared as its assignment.
            for (size_t j = 0; j < c->assignments.len; j++) {
                const BashAssignment *a = &c->assignments.items[j];
                if (a->declaration && a->range.line == w->range.line && a->range.col == w->range.col) {
                    str_append_cstr(out, "W{=}");
                    return;
                }
            }
            str_append_cstr(out, "W{");
            sign_word(s, w, out);
            str_push(out, '}');
            break;
        }
        case BASH_SIG_CASE_ITEM: {
            const BashCaseItem *item = &c->case_items.items[i];
            str_append_cstr(out, "I{");
            for (size_t j = 0; j < item->patterns.len; j++) {
                sign_word(s, &item->patterns.items[j], out);
                str_push(out, '\x03');
            }
            sign_list(s, item->body, out);
            str_append(out, item->terminator.len ? item->terminator : SV_LIT(";;"));
            str_push(out, '}');
            break;
        }
        case BASH_SIG_CONDITION: {
            const BashCondTerm *term = &c->cond.items[i];
            str_appendf(out, "T%d", (int)term->kind);
            sign_word(s, &term->word, out);
            break;
        }
        case BASH_SIG_CHILD_COUNT: break;
    }
}

static void sign_command(const BashFormatSource *s, const BashCommand *c, Str *out) {
    bool loop = c->kind == BASH_CMD_FOR || c->kind == BASH_CMD_SELECT;
    bool is_case = c->kind == BASH_CMD_CASE;
    bool named = c->kind == BASH_CMD_FUNCTION || c->kind == BASH_CMD_COPROC;
    BashFormatCommandSignature cmd = {(int)c->kind,
                                      c->has_else,
                                      loop,
                                      c->has_in,
                                      named,
                                      c->function_keyword,
                                      c->var,
                                      c->name,
                                      {c->assignments.len, c->words.len, c->redirects.len, c->bodies.len,
                                       loop ? c->items.len : 0, c->ariths.len, is_case ? 1u : 0u,
                                       is_case ? c->case_items.len : 0, c->sub.len, c->cond.len}};
    bash_format_command_signature(out, &cmd, sign_child, &(Signature){s, c});
}

static void pipeline_command(void *data, size_t i, Str *out) {
    const Signature *ctx = data;
    const BashPipeline *p = ctx->node;
    sign_command(ctx->src, &p->commands.items[i], out);
}

static StrView pipeline_separator(const void *data, size_t i) {
    const Signature *ctx = data;
    const BashPipeline *p = ctx->node;
    return p->ops.items[i];
}

static void sign_pipeline(void *data, size_t i, Str *out) {
    const Signature *ctx = data;
    const BashAndOr *a = ctx->node;
    const BashPipeline *p = &a->pipelines.items[i];
    Str open = str_from_cstr("P{");
    if (p->commands.len) {
        BashRange r = p->commands.items[0].range;
        append_owned(&open,
                     bash_format_collapse(bash_source_slice(ctx->src, (BashFormatPoint){p->range.line, p->range.col},
                                                            (BashFormatPoint){r.line, r.col})));
    }
    str_push(&open, '|');
    bash_format_signature_sequence(out, str_view(&open), SV_LIT("}"), p->commands.len, pipeline_command,
                                   pipeline_separator, &(Signature){ctx->src, p});
    str_free(&open);
}

static StrView statement_separator(const void *data, size_t i) {
    const Signature *ctx = data;
    const BashAndOr *a = ctx->node;
    return a->ops.items[i];
}

static void sign_statement(void *data, size_t i, Str *out) {
    const Signature *ctx = data;
    const BashList *l = ctx->node;
    const BashAndOr *a = &l->items.items[i];
    bash_format_signature_sequence(out, SV_LIT("A{"), sv_eq_cstr(a->terminator, "&") ? SV_LIT("&}") : SV_LIT(";}"),
                                   a->pipelines.len, sign_pipeline, statement_separator, &(Signature){ctx->src, a});
}

static void sign_list(const BashFormatSource *s, const BashList *l, Str *out) {
    bash_format_signature_sequence(out, SV_LIT("L{"), SV_LIT("}"), l ? l->items.len : 0, sign_statement, NULL,
                                   &(Signature){s, l});
}

static Str statement_signature(void *data, size_t i) {
    Str out = {0};
    sign_statement(data, i, &out);
    return out;
}

static int source_line(const void *data, size_t i, bool comment) {
    const Signature *ctx = data;
    const BashParseResult *p = &ctx->src->parse;
    return comment ? p->comments.items[i].range.line : p->program.items.items[i].range.line;
}

static StrView comment_text(const void *data, size_t i) {
    const Signature *ctx = data;
    return ctx->src->parse.comments.items[i].text;
}

static BashFormatSignatureInput signature_input(Signature *ctx) {
    const BashParseResult *p = &ctx->src->parse;
    return (BashFormatSignatureInput){ctx, p->program.items.len, p->comments.len};
}

bool bash_verify_format(const BashFormatSource *a, const BashFormatSource *b, int *bad_line) {
    static const BashFormatSignatureOps ops = {statement_signature, source_line, comment_text};
    Signature before = {a, &a->parse.program}, after = {b, &b->parse.program};
    return bash_format_same_script(signature_input(&before), signature_input(&after), &ops, bad_line);
}
