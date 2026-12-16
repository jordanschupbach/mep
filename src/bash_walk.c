#include "bash_parse.h"
#include "bash_parse_quote.h"
#include "indexed_lsp_text.h"
static void walk_part(const BashWordPart *part, BashVisitor v, const BashCommand *fn);

static void walk_arith(const BashArith *ar, BashVisitor v, const BashCommand *fn) {
    for (size_t r_index = 0; r_index < ar->refs.len; r_index++) {
        const BashArithRef *r = &ar->refs.items[r_index];
        if (v.arith_ref) v.arith_ref(v.context, r, fn);
    }
    for (size_t p_index = 0; p_index < ar->parts.len; p_index++) {
        const BashWordPart *p = &ar->parts.items[p_index];
        walk_part(p, v, fn);
    }
}

static void walk_word(const BashWord *w, BashVisitor v, const BashCommand *fn) {
    for (size_t p_index = 0; p_index < w->parts.len; p_index++) {
        const BashWordPart *p = &w->parts.items[p_index];
        walk_part(p, v, fn);
    }
}

static void walk_list(const BashList *list, BashVisitor v, const BashCommand *fn) {
    for (size_t ao_index = 0; ao_index < list->items.len; ao_index++) {
        const BashAndOr *ao = &list->items.items[ao_index];
        for (size_t pl_index = 0; pl_index < ao->pipelines.len; pl_index++) {
            const BashPipeline *pl = &ao->pipelines.items[pl_index];
            for (size_t c_index = 0; c_index < pl->commands.len; c_index++) {
                const BashCommand *c = &pl->commands.items[c_index];
                bash_walk_command(c, v, fn);
            }
        }
    }
}

static void walk_part(const BashWordPart *part, BashVisitor v, const BashCommand *fn) {
    if (v.part) v.part(v.context, part, fn);
    for (size_t p_index = 0; p_index < part->parts.len; p_index++) {
        const BashWordPart *p = &part->parts.items[p_index];
        walk_part(p, v, fn);
    }
    for (size_t w_index = 0; w_index < part->args.len; w_index++) {
        const BashWord *w = &part->args.items[w_index];
        walk_word(w, v, fn);
    }
    if (part->body) walk_list(part->body, v, fn);
    if (part->kind == BASH_PART_ARITH_SUB) walk_arith(&part->arith, v, fn);
    if (part->has_subscript) walk_arith(&part->subscript_arith, v, fn);
}

void bash_walk_command(const BashCommand *cmd, BashVisitor v, const BashCommand *fn) {
    if (v.command && !v.command(v.context, cmd, fn)) return;
    const BashCommand *inner = cmd->kind == BASH_CMD_FUNCTION ? cmd : fn;
    for (size_t a_index = 0; a_index < cmd->assignments.len; a_index++) {
        const BashAssignment *a = &cmd->assignments.items[a_index];
        if (a->declaration) continue; // also in `words`
        walk_word(&a->value, v, fn);
        for (size_t w_index = 0; w_index < a->elements.len; w_index++) {
            const BashWord *w = &a->elements.items[w_index];
            walk_word(w, v, fn);
        }
        if (a->has_subscript) walk_arith(&a->subscript_arith, v, fn);
    }
    for (size_t a_index = 0; a_index < cmd->assignments.len; a_index++) {
        const BashAssignment *a = &cmd->assignments.items[a_index];
        if (!a->declaration) continue;
        for (size_t w_index = 0; w_index < a->elements.len; w_index++) {
            const BashWord *w = &a->elements.items[w_index];
            walk_word(w, v, fn);
        }
        if (a->has_subscript) walk_arith(&a->subscript_arith, v, fn);
    }
    for (size_t w_index = 0; w_index < cmd->words.len; w_index++) {
        const BashWord *w = &cmd->words.items[w_index];
        walk_word(w, v, fn);
    }
    for (size_t r_index = 0; r_index < cmd->redirects.len; r_index++) {
        const BashRedirect *r = &cmd->redirects.items[r_index];
        if (!r->heredoc) walk_word(&r->target, v, fn);
        for (size_t p_index = 0; p_index < r->body_parts.len; p_index++) {
            const BashWordPart *p = &r->body_parts.items[p_index];
            walk_part(p, v, fn);
        }
    }
    walk_word(&cmd->subject, v, fn);
    for (size_t w_index = 0; w_index < cmd->items.len; w_index++) {
        const BashWord *w = &cmd->items.items[w_index];
        walk_word(w, v, fn);
    }
    for (size_t ar_index = 0; ar_index < cmd->ariths.len; ar_index++) {
        const BashArith *ar = &cmd->ariths.items[ar_index];
        walk_arith(ar, v, fn);
    }
    for (size_t t_index = 0; t_index < cmd->cond.len; t_index++) {
        const BashCondTerm *t = &cmd->cond.items[t_index];
        if (t->kind == BASH_TERM_WORD) walk_word(&t->word, v, fn);
    }
    for (size_t b_index = 0; b_index < cmd->bodies.len; b_index++) {
        BashList *b = cmd->bodies.items[b_index];
        if (b) walk_list(b, v, inner);
    }
    for (size_t ci_index = 0; ci_index < cmd->case_items.len; ci_index++) {
        const BashCaseItem *ci = &cmd->case_items.items[ci_index];
        for (size_t w_index = 0; w_index < ci->patterns.len; w_index++) {
            const BashWord *w = &ci->patterns.items[w_index];
            walk_word(w, v, fn);
        }
        if (ci->body) walk_list(ci->body, v, inner);
    }
    for (size_t s_index = 0; s_index < cmd->sub.len; s_index++) {
        const BashCommand *s = &cmd->sub.items[s_index];
        bash_walk_command(s, v, inner);
    }
}

void bash_walk(const BashList *list, BashVisitor visitor) {
    walk_list(list, visitor, NULL);
}
static bool append_literal(BashWordParts parts, Str *out) {
    for (size_t i = 0; i < parts.len; i++) {
        const BashWordPart *part = &parts.items[i];
        switch (part->kind) {
            case BASH_PART_LITERAL: bash_word_append_literal(part->text, part->quoted, out); break;
            case BASH_PART_SINGLE_QUOTED: str_append(out, sv_sub(part->text, 1, part->text.len - 2)); break;
            case BASH_PART_DOUBLE_QUOTED:
                if (!append_literal(part->parts, out)) return false;
                break;
            default: return false;
        }
    }
    return true;
}
bool bash_word_literal(Arena *a, const BashWord *w, StrView *out) {
    Str literal = {0};
    if (!append_literal(w->parts, &literal)) {
        str_free(&literal);
        return false;
    }
    *out = indexed_take(a, &literal);
    return true;
}
