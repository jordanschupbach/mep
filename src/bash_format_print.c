#include "bash_format_internal.h"
#include "base/mem.h"

typedef BashFormatPoint Pos;
typedef struct {
    const BashFormatSource *src;
    BashFormatOutput out;
    bool *blank;
    bool case_indent, in_rhs;
    size_t next_comment;
    Pos last;
} Printer;

// Each recursive layout call has a separate cursor into the same source.
typedef struct {
    Printer *p;
    const BashCommand *command;
    const BashList *list;
    const BashAndOr *statement;
    const BashPipeline *pipeline;
} Layout;

static void command(Printer *p, const BashCommand *c);
static void span(Printer *p, BashRange range, const BashWordParts *parts);
static void statements(Printer *p, const BashList *l, Pos end);
static void inline_items(Printer *p, const BashList *l, bool final_separator);
static Pos start(BashRange r) {
    return (Pos){r.line, r.col};
}
static Pos end_of(BashRange r) {
    return (Pos){r.end_line, r.end_col};
}
static bool before(Pos a, Pos b) {
    return a.line != b.line ? a.line < b.line : a.col < b.col;
}
static bool at_start(const Printer *p) {
    return !p->out.current.len;
}
static void emit(Printer *p, StrView text) {
    bash_format_output_emit(&p->out, text);
}
static void space(Printer *p) {
    emit(p, SV_LIT(" "));
}
static void emit_owned(Printer *p, Str text) {
    emit(p, str_view(&text));
    str_free(&text);
}
static void token(Printer *p, Pos end) {
    p->last = end;
    if (end.line > p->out.last_source_line) p->out.last_source_line = end.line;
}
static void keyword(Printer *p, BashRange r) {
    emit(p, bash_source_slice(p->src, start(r), end_of(r)));
    token(p, end_of(r));
}
static void newline(Printer *p) {
    bash_format_output_newline(&p->out, p->src->lines.len, bash_source_line, p->src);
}

static void own_line(Printer *p, Pos pos) {
    if (!at_start(p)) newline(p);
    if (p->out.last_source_line < 0) return;
    for (int i = p->out.last_source_line + 1; i < pos.line && (size_t)i < p->src->lines.len; i++) {
        if (p->blank[i]) {
            bash_format_output_gap(&p->out);
            break;
        }
    }
}

// A statement written on one line can expand into several. Roll back the
// comment cursor and token position with the output when that happens.
typedef struct {
    BashFormatTrial output;
    bool rhs;
    size_t comment;
    Pos last;
} Trial;
static Trial begin_trial(Printer *p) {
    return (Trial){bash_format_output_begin_trial(&p->out), p->in_rhs, p->next_comment, p->last};
}
static bool finish_trial(Printer *p, Trial *trial) {
    if (bash_format_output_finish_trial(&p->out, &trial->output)) return true;
    p->in_rhs = trial->rhs;
    p->next_comment = trial->comment;
    p->last = trial->last;
    return false;
}

static void comments_before(Printer *p, Pos pos) {
    const BashComments *cs = &p->src->parse.comments;
    while (p->next_comment < cs->len && before(start(cs->items[p->next_comment].range), pos)) {
        const BashComment *c = &cs->items[p->next_comment++];
        StrView text = bash_format_trim_right(c->text);
        if (!at_start(p) && c->range.line == p->last.line)
            bash_format_output_comment(&p->out, text);
        else {
            own_line(p, start(c->range));
            emit(p, text);
        }
        newline(p);
        token(p, end_of(c->range));
    }
}

static bool comment_between(const Printer *p, Pos a, Pos b) {
    const BashComments *cs = &p->src->parse.comments;
    for (size_t i = p->next_comment; i < cs->len; i++) {
        Pos pos = start(cs->items[i].range);
        if (!before(pos, b)) break;
        if (!before(pos, a)) return true;
    }
    return false;
}

static bool starts_with_paren(const BashList *b) {
    if (!b->items.len || !b->items.items[0].pipelines.len) return false;
    const BashPipeline *pl = &b->items.items[0].pipelines.items[0];
    if (pl->negated || pl->timed || !pl->commands.len) return false;
    BashCommandKind kind = pl->commands.items[0].kind;
    return kind == BASH_CMD_SUBSHELL || kind == BASH_CMD_ARITH;
}

static bool hugs(Printer *p, const BashList *body, Pos open, Pos close) {
    return body->items.len == 1 && bash_format_inline_range(body->items.items[0].range, open.line, close.line) &&
           !comment_between(p, open, close);
}

static void parenthesized(Printer *p, const BashList *body, Pos open, Pos close) {
    if (!body->items.len) {
        comments_before(p, close);
    } else if (hugs(p, body, open, close)) {
        if (starts_with_paren(body)) space(p);
        inline_items(p, body, false);
    } else {
        p->out.indent++;
        statements(p, body, close);
        p->out.indent--;
        own_line(p, close);
    }
}

// Preserve escaped quotes inside double quotes and nested backquotes.
// Only convert when the unescaped body formats safely on a single line.
static bool escaped_backquote(Printer *p, const BashWordPart *part) {
    if (part->text.len < 2 || (part->quoted && sv_find(part->text, SV_LIT("\\\""), 0) != SV_NPOS)) return false;
    Str inner = bash_format_unescape_backquote(sv_sub(part->text, 1, part->text.len - 2));
    bool converted = false;
    if (sv_find_char(str_view(&inner), '`', 0) == SV_NPOS) {
        BashFormatOptions options = {
            .indent = p->out.unit, .default_indent = p->out.unit, .case_indent = p->case_indent};
        BashFormatResult result = bash_format_script(str_view(&inner), &options);
        StrView text = str_view(&result.text);
        if (sv_ends_with(text, SV_LIT("\n"))) text.len--;
        if (result.ok && text.len && sv_find_char(text, '\n', 0) == SV_NPOS) {
            emit(p, text.ptr[0] == '(' ? SV_LIT("$( ") : SV_LIT("$("));
            emit(p, text);
            emit(p, SV_LIT(")"));
            converted = true;
        }
        bash_format_result_free(&result);
    }
    str_free(&inner);
    return converted;
}

static void word_part(Printer *p, const BashWordPart *part) {
    Pos a = start(part->range), b = end_of(part->range);
    switch (part->kind) {
        case BASH_PART_COMMAND_SUB:
        case BASH_PART_PROCESS_SUB: {
            // A preceding dollar would turn the substitution into a PID expansion.
            size_t at = bash_fmt_offset(p->src, a);
            bool dollar = at && p->src->text.ptr[at - 1] == '$';
            bool escapes = part->backquoted && sv_find_char(part->text, '\\', 0) != SV_NPOS;
            if (escapes && !dollar && escaped_backquote(p, part)) {
                token(p, b);
                return;
            }
            if (!part->body || (part->backquoted && (escapes || dollar))) {
                keyword(p, part->range);
                return;
            }
            emit(p, part->kind == BASH_PART_PROCESS_SUB ? sv_sub(part->text, 0, 2) : SV_LIT("$("));
            token(p, a);
            Pos close = b;
            if (close.col > 0) close.col--;
            parenthesized(p, part->body, a, close);
            emit(p, SV_LIT(")"));
            token(p, b);
            return;
        }
        case BASH_PART_ARITH_SUB:
            emit(p, SV_LIT("$(("));
            emit_owned(p, bash_format_arithmetic(part->arith.text, false));
            emit(p, SV_LIT("))"));
            token(p, b);
            return;
        case BASH_PART_DOUBLE_QUOTED:
        case BASH_PART_LOCALE: span(p, part->range, &part->parts); return;
        case BASH_PART_PARAM: {
            BashWordParts children = {0};
            for (size_t j = 0; j < part->args.len; j++) {
                const BashWordParts *parts = &part->args.items[j].parts;
                for (size_t k = 0; k < parts->len; k++)
                    array_push(&children, parts->items[k]);
            }
            span(p, part->range, &children);
            array_free(&children);
            return;
        }
        default: emit(p, bash_source_slice(p->src, a, b)); return;
    }
}

static void span(Printer *p, BashRange range, const BashWordParts *parts) {
    Pos cur = start(range), end = end_of(range);
    for (size_t i = 0; i < parts->len; i++) {
        const BashWordPart *part = &parts->items[i];
        if (before(start(part->range), cur) || before(end, end_of(part->range))) break;
        emit(p, bash_source_slice(p->src, cur, start(part->range)));
        word_part(p, part);
        cur = end_of(part->range);
    }
    emit(p, bash_source_slice(p->src, cur, end));
}

static void word(Printer *p, const BashWord *w) {
    span(p, w->range, &w->parts);
    token(p, end_of(w->range));
}

static void layout_comments(void *data, Pos pos) {
    comments_before(((Layout *)data)->p, pos);
}
static void layout_line(void *data, Pos pos) {
    own_line(((Layout *)data)->p, pos);
}
static void layout_newline(void *data) {
    newline(((Layout *)data)->p);
}
static BashRange chain_range(const void *data, size_t i) {
    const Layout *l = data;
    return l->pipeline ? l->pipeline->commands.items[i].range : l->statement->pipelines.items[i].range;
}
static StrView chain_separator(const void *data, size_t i) {
    const Layout *l = data;
    return l->pipeline ? l->pipeline->ops.items[i] : l->statement->ops.items[i];
}
static void chain_child(void *data, size_t i);
static const BashFormatChainOps chain_ops = {chain_range, chain_separator, chain_child, layout_comments,
                                             layout_newline};
static void chain_child(void *data, size_t i) {
    const Layout *l = data;
    Printer *p = l->p;
    if (l->pipeline) {
        command(p, &l->pipeline->commands.items[i]);
        return;
    }
    const BashPipeline *pl = &l->statement->pipelines.items[i];
    Pos end = pl->commands.len ? start(pl->commands.items[0].range) : end_of(pl->range);
    Str prefix = bash_format_collapse(bash_source_slice(p->src, start(pl->range), end));
    if (prefix.len) {
        emit(p, str_view(&prefix));
        if (pl->commands.len) space(p);
    }
    str_free(&prefix);
    if (!pl->commands.len)
        token(p, end);
    else
        bash_format_chain(&p->out, &p->in_rhs, pl->commands.len, &chain_ops, &(Layout){.p = p, .pipeline = pl});
}

static BashRange statement_range(const void *data, size_t i) {
    return ((const Layout *)data)->list->items.items[i].range;
}
static bool background(const void *data, size_t i) {
    return sv_eq_cstr(((const Layout *)data)->list->items.items[i].terminator, "&");
}
static void print_statement(void *data, size_t i) {
    Layout *l = data;
    const BashAndOr *a = &l->list->items.items[i];
    bash_format_chain(&l->p->out, &l->p->in_rhs, a->pipelines.len, &chain_ops, &(Layout){.p = l->p, .statement = a});
}
static const BashFormatStatementOps statement_ops = {statement_range, background, print_statement, layout_comments,
                                                     layout_line};
static void statements(Printer *p, const BashList *l, Pos end) {
    bash_format_statements(&p->out, &p->in_rhs, l->items.len, end, false, false, &statement_ops,
                           &(Layout){.p = p, .list = l});
}
static void inline_items(Printer *p, const BashList *l, bool final_separator) {
    bash_format_statements(&p->out, &p->in_rhs, l->items.len, (Pos){0}, true, final_separator, &statement_ops,
                           &(Layout){.p = p, .list = l});
}

static void redirect(Printer *p, const BashRedirect *r) {
    emit(p, r->fd);
    emit(p, r->op);
    if (r->heredoc) {
        emit(p, r->target.text);
        token(p, end_of(r->target.range));
        bash_format_output_heredoc(&p->out, r->body_range.line, r->body_range.end_line, sv_eq_cstr(r->op, "<<-"));
        return;
    }
    // Keep process substitution separate from the redirect operator.
    if (sv_starts_with(r->target.text, SV_LIT("<(")) || sv_starts_with(r->target.text, SV_LIT(">("))) space(p);
    word(p, &r->target);
}

static void assignment(Printer *p, const BashAssignment *a) {
    Pos value = start(a->value.range);
    emit(p, bash_source_slice(p->src, start(a->range), value));
    if (!a->is_array) {
        word(p, &a->value);
        token(p, end_of(a->range));
        return;
    }
    emit(p, SV_LIT("("));
    token(p, (Pos){value.line, value.col + 1});
    Pos close = end_of(a->range);
    if (close.col > 0) close.col--;
    int save = p->out.indent, base = p->out.line_indent;
    Pos prev = value;
    for (size_t i = 0; i < a->elements.len; i++) {
        const BashWord *e = &a->elements.items[i];
        comments_before(p, start(e->range));
        if (e->range.line > prev.line || at_start(p)) {
            p->out.indent = base + 1;
            if (!at_start(p)) newline(p);
        } else if (i)
            space(p);
        word(p, e);
        prev = end_of(e->range);
    }
    comments_before(p, close);
    p->out.indent = base;
    if (close.line > prev.line && !at_start(p)) newline(p);
    emit(p, SV_LIT(")"));
    p->out.indent = save;
    token(p, end_of(a->range));
}

static BashFormatElementView element_view(const void *data, BashFormatElementKind kind, size_t i) {
    const BashCommand *c = ((const Layout *)data)->command;
    if (kind == BASH_FORMAT_ASSIGNMENT) {
        const BashAssignment *a = &c->assignments.items[i];
        return (BashFormatElementView){a->range, a->range.end_line, a->declaration, false};
    }
    if (kind == BASH_FORMAT_WORD) {
        BashRange r = c->words.items[i].range;
        return (BashFormatElementView){r, r.end_line, false, false};
    }
    const BashRedirect *r = &c->redirects.items[i];
    return (BashFormatElementView){r->range, r->heredoc ? r->target.range.end_line : r->range.end_line, false,
                                   r->heredoc};
}
static void element(void *data, BashFormatElementKind kind, size_t i) {
    Layout *l = data;
    const BashCommand *c = l->command;
    if (kind == BASH_FORMAT_ASSIGNMENT)
        assignment(l->p, &c->assignments.items[i]);
    else if (kind == BASH_FORMAT_REDIRECT)
        redirect(l->p, &c->redirects.items[i]);
    else {
        const BashWord *w = &c->words.items[i];
        for (size_t j = 0; j < c->assignments.len; j++) {
            const BashAssignment *a = &c->assignments.items[j];
            if (a->declaration && a->range.line == w->range.line && a->range.col == w->range.col) {
                assignment(l->p, a);
                return;
            }
        }
        word(l->p, w);
    }
}

static void after(Printer *p, BashRange kw, bool amp) {
    comments_before(p, start(kw));
    if (at_start(p))
        own_line(p, start(kw));
    else
        emit(p, amp ? SV_LIT(" ") : SV_LIT("; "));
    keyword(p, kw);
}

static void block(Printer *p, const BashList *body, BashRange closer) {
    p->out.indent++;
    statements(p, body, start(closer));
    p->out.indent--;
    own_line(p, start(closer));
    keyword(p, closer);
}

static void condition(void *data, size_t body, size_t key, size_t next_key) {
    Layout *l = data;
    Printer *p = l->p;
    const BashList *cond = l->command->bodies.items[body];
    BashRange kw = l->command->keywords.items[key], next = l->command->keywords.items[next_key];
    bool one_line =
        bash_format_inline_condition(cond->items.len, statement_range, &(Layout){.list = cond}, kw.end_line);
    if (!one_line || comment_between(p, end_of(kw), start(array_last(&cond->items).range))) {
        block(p, cond, next);
        return;
    }
    space(p);
    inline_items(p, cond, false);
    bool amp = cond->items.len && sv_eq_cstr(array_last(&cond->items).terminator, "&");
    // A single trailing comment on the condition follows the next keyword.
    const BashComments *cs = &p->src->parse.comments;
    size_t i = p->next_comment;
    if (!amp && i < cs->len) {
        const BashComment *cm = &cs->items[i];
        bool only = i + 1 == cs->len || !before(start(cs->items[i + 1].range), start(next));
        if (only && cm->range.line == p->last.line && next.line > cm->range.line) {
            p->next_comment++;
            emit(p, SV_LIT("; "));
            keyword(p, next);
            bash_format_output_comment(&p->out, cm->text);
            newline(p);
            if (next.end_line > p->out.last_source_line) p->out.last_source_line = next.end_line;
            return;
        }
    }
    after(p, next, amp);
}

static BashFormatBodyInfo body_info(void *data, size_t i) {
    const BashLists *b = &((Layout *)data)->command->bodies;
    if (i >= b->len || !b->items[i]) return (BashFormatBodyInfo){0};
    return (BashFormatBodyInfo){b->items[i]->items.len, true};
}
static bool one_line(void *data, size_t open, size_t close) {
    Layout *l = data;
    BashRange a = l->command->keywords.items[open], b = l->command->keywords.items[close];
    return a.line == b.end_line && !comment_between(l->p, start(a), end_of(b));
}
static bool line_start(void *data) {
    return at_start(((Layout *)data)->p);
}
static void layout_keyword(void *data, size_t i) {
    Layout *l = data;
    keyword(l->p, l->command->keywords.items[i]);
}
static void layout_after(void *data, size_t i) {
    Layout *l = data;
    after(l->p, l->command->keywords.items[i], false);
}
static void print_body(void *data, size_t body, size_t next, bool in_line) {
    Layout *l = data;
    Printer *p = l->p;
    const BashList *b = l->command->bodies.items[body];
    BashRange kw = l->command->keywords.items[next];
    if (!in_line) {
        block(p, b, kw);
        return;
    }
    space(p);
    inline_items(p, b, true);
    comments_before(p, start(kw));
    space(p);
    keyword(p, kw);
}

static bool try_body(void *data, size_t body, size_t next) {
    Layout *l = data;
    Trial t = begin_trial(l->p);
    print_body(data, body, next, true);
    return finish_trial(l->p, &t);
}
static const BashFormatCompoundOps compound_ops;
static bool try_if(void *data) {
    Layout *l = data;
    Trial t = begin_trial(l->p);
    bash_format_if_body(&compound_ops, l, l->command->bodies.len, l->command->has_else, true);
    return finish_trial(l->p, &t);
}
static void arithmetic_header(void *data) {
    Layout *l = data;
    const BashCommand *c = l->command;
    StrView parts[3] = {0};
    for (size_t i = 0; i < 3 && i < c->ariths.len; i++)
        parts[i] = c->ariths.items[i].text;
    emit_owned(l->p, bash_format_arithmetic_loop_header(parts, 3));
    token(l->p, end_of(c->keywords.items[1]));
}
static void word_header(void *data) {
    Layout *l = data;
    const BashCommand *c = l->command;
    Printer *p = l->p;
    space(p);
    emit(p, c->var);
    token(p, end_of(c->var_range));
    if (!c->has_in) return;
    space(p);
    keyword(p, c->keywords.items[1]);
    int prev = c->keywords.items[1].end_line, save = p->out.indent, base = bash_format_output_indent(&p->out);
    for (size_t i = 0; i < c->items.len; i++) {
        const BashWord *w = &c->items.items[i];
        if (w->range.line > prev) {
            emit(p, SV_LIT(" \\"));
            newline(p);
            p->out.indent = base + 1;
        } else
            space(p);
        word(p, w);
        prev = w->range.end_line;
    }
    p->out.indent = save;
}
static const BashFormatCompoundOps compound_ops = {body_info,    one_line,          line_start, layout_keyword,
                                                   condition,    print_body,        try_body,   try_if,
                                                   layout_after, arithmetic_header, word_header};

static const BashFormatCaseOps case_ops;
static bool case_one_line(void *data) {
    size_t n = ((Layout *)data)->command->keywords.len;
    return n >= 3 && one_line(data, 0, n - 1);
}
static bool try_case(void *data) {
    Layout *l = data;
    Trial t = begin_trial(l->p);
    bash_format_case_inline(&l->p->out, &case_ops, l, l->command->case_items.len);
    return finish_trial(l->p, &t);
}
static Pos case_end(void *data) {
    return start(array_last(&((Layout *)data)->command->keywords));
}
static void case_header(void *data) {
    Layout *l = data;
    layout_keyword(l, 0);
    space(l->p);
    word(l->p, &l->command->subject);
    space(l->p);
    layout_keyword(l, 1);
}
static void case_close(void *data, bool in_line) {
    Layout *l = data;
    if (!in_line) own_line(l->p, case_end(l));
    keyword(l->p, array_last(&l->command->keywords));
}
static BashFormatCaseItemView case_item(void *data, size_t i) {
    const BashCaseItem *item = &((Layout *)data)->command->case_items.items[i];
    size_t count = item->body ? item->body->items.len : 0;
    return (BashFormatCaseItemView){item->range,
                                    item->body ? item->body->range : (BashRange){0},
                                    count ? item->body->items.items[0].range : (BashRange){0},
                                    item->terminator,
                                    item->patterns.len,
                                    count,
                                    item->body != NULL,
                                    item->patterns.len && sv_eq_cstr(item->patterns.items[0].text, "esac")};
}
static const BashWord *case_pattern_at(void *data, size_t i, size_t j) {
    return &((Layout *)data)->command->case_items.items[i].patterns.items[j];
}
static BashRange case_pattern_range(void *data, size_t i, size_t j) {
    return case_pattern_at(data, i, j)->range;
}
static void case_pattern(void *data, size_t i, size_t j) {
    word(((Layout *)data)->p, case_pattern_at(data, i, j));
}
static void case_body(void *data, size_t i, Pos end, bool in_line) {
    Layout *l = data;
    const BashList *b = l->command->case_items.items[i].body;
    if (in_line)
        inline_items(l->p, b, false);
    else
        statements(l->p, b, end);
}
static bool case_has_comment(void *data, Pos a, Pos b) {
    return comment_between(((Layout *)data)->p, a, b);
}
static int source_column(Printer *p, Pos pos) {
    if (pos.line < 0 || (size_t)pos.line >= p->src->lines.len) return 0;
    StrView line = bash_source_line(p->src, (size_t)pos.line);
    int width = 0;
    for (int i = 0; i < pos.col && (size_t)i < line.len; i++)
        width += line.ptr[i] == '\t' ? 8 - width % 8 : 1;
    return width;
}
// A comment indented past the next pattern belongs to the preceding body.
static void case_comments(void *data, Pos next) {
    Printer *p = ((Layout *)data)->p;
    const BashComments *cs = &p->src->parse.comments;
    int at = source_column(p, next);
    while (p->next_comment < cs->len && before(start(cs->items[p->next_comment].range), next)) {
        Pos pos = start(cs->items[p->next_comment].range);
        int save = p->out.indent;
        if ((at_start(p) || pos.line != p->last.line) && source_column(p, pos) > at) p->out.indent++;
        comments_before(p, (Pos){pos.line, pos.col + 1});
        p->out.indent = save;
    }
}
static void layout_token(void *data, Pos pos) {
    token(((Layout *)data)->p, pos);
}
static const BashFormatCaseOps case_ops = {
    case_one_line, try_case,  case_end,         case_header,   case_close,  case_item,      case_pattern_range,
    case_pattern,  case_body, case_has_comment, case_comments, layout_line, layout_newline, layout_token};

static BashFormatConditionTerm condition_term(const void *data, size_t i) {
    const BashCondTerm *t = &((const Layout *)data)->command->cond.items[i];
    return (BashFormatConditionTerm){t->word.range, t->kind == BASH_TERM_AND || t->kind == BASH_TERM_OR,
                                     t->kind == BASH_TERM_OPEN, t->kind == BASH_TERM_CLOSE};
}
static void emit_term(void *data, size_t i) {
    Layout *l = data;
    const BashCondTerm *t = &l->command->cond.items[i];
    if (t->kind == BASH_TERM_WORD)
        word(l->p, &t->word);
    else {
        emit(l->p, t->word.text);
        token(l->p, end_of(t->word.range));
    }
}
static void condition_keyword(void *data, bool closing) {
    Layout *l = data;
    layout_keyword(l, closing ? l->command->keywords.len - 1 : 0);
}
static int redirect_line(const void *data, size_t i) {
    return ((const Layout *)data)->command->redirects.items[i].range.line;
}
static void emit_redirect(void *data, size_t i) {
    Layout *l = data;
    redirect(l->p, &l->command->redirects.items[i]);
}

static void command(Printer *p, const BashCommand *c) {
    static const BashFormatSimpleOps simple_ops = {element_view, element, layout_newline};
    static const BashFormatConditionOps condition_ops = {condition_term, emit_term, condition_keyword, layout_comments,
                                                         layout_newline};
    static const BashFormatRedirectOps redirect_ops = {redirect_line, emit_redirect, layout_newline};
    Layout layout = {.p = p, .command = c};
    const BashRange *kw = c->keywords.items;
    switch (c->kind) {
        case BASH_CMD_SIMPLE:
            bash_format_simple(&p->out, &simple_ops, &layout, c->assignments.len, c->words.len, c->redirects.len);
            return;
        case BASH_CMD_SUBSHELL: {
            keyword(p, kw[0]);
            BashRange close = array_last(&c->keywords);
            if (c->bodies.len && c->bodies.items[0]) parenthesized(p, c->bodies.items[0], end_of(kw[0]), start(close));
            keyword(p, close);
            break;
        }
        case BASH_CMD_GROUP: {
            keyword(p, kw[0]);
            BashRange close = array_last(&c->keywords);
            const BashList *b = c->bodies.items[0];
            if (hugs(p, b, start(kw[0]), start(close))) {
                space(p);
                inline_items(p, b, true);
                space(p);
                keyword(p, close);
            } else
                block(p, b, close);
            break;
        }
        case BASH_CMD_IF: bash_format_if(&compound_ops, &layout, c->keywords.len, c->bodies.len, c->has_else); break;
        case BASH_CMD_WHILE:
        case BASH_CMD_UNTIL:
        case BASH_CMD_FOR:
        case BASH_CMD_SELECT:
        case BASH_CMD_FOR_ARITH: {
            BashFormatLoop kind = c->kind == BASH_CMD_WHILE || c->kind == BASH_CMD_UNTIL ? BASH_FORMAT_CONDITION_LOOP
                                  : c->kind == BASH_CMD_FOR_ARITH                        ? BASH_FORMAT_ARITHMETIC_LOOP
                                                                                         : BASH_FORMAT_WORD_LOOP;
            bash_format_loop(&compound_ops, &layout, kind, c->has_in);
            break;
        }
        case BASH_CMD_CASE: bash_format_case(&p->out, &case_ops, &layout, c->case_items.len, p->case_indent); break;
        case BASH_CMD_FUNCTION: {
            if (!c->sub.len) return;
            Pos body = start(c->sub.items[0].range);
            StrView between = bash_source_slice(p->src, end_of(c->name_range), body);
            bash_format_function_header(&p->out, c->name, between, c->function_keyword);
            token(p, end_of(c->name_range));
            comments_before(p, body);
            if (!at_start(p)) space(p);
            command(p, &c->sub.items[0]);
            break;
        }
        case BASH_CMD_COND:
            bash_format_condition(&p->out, c->cond.len, start(array_last(&c->keywords)), &condition_ops, &layout);
            break;
        case BASH_CMD_ARITH:
            emit(p, SV_LIT("(("));
            if (c->ariths.len) emit_owned(p, bash_format_arithmetic(c->ariths.items[0].text, false));
            emit(p, SV_LIT("))"));
            token(p, end_of(array_last(&c->keywords)));
            break;
        case BASH_CMD_COPROC:
            keyword(p, kw[0]);
            space(p);
            if (c->name.len) {
                emit(p, c->name);
                space(p);
            }
            if (c->sub.len) command(p, &c->sub.items[0]);
            break;
    }
    bash_format_compound_redirects(&p->out, c->redirects.len, &p->last.line, &redirect_ops, &layout);
}

Str bash_print_script(const BashFormatSource *src, StrView unit, bool case_indent) {
    Printer p = {.src = src, .case_indent = case_indent, .last = {-1, 0}};
    bash_format_output_init(&p.out, unit);
    p.blank = xcalloc(src->lines.len, sizeof(*p.blank));
    for (size_t i = 0; i < src->lines.len; i++) {
        StrView line = bash_source_line(src, i);
        p.blank[i] = !bash_format_trim_right(line).len;
    }
    for (size_t i = 0; i < src->parse.heredoc_bodies.len; i++) {
        BashRange r = src->parse.heredoc_bodies.items[i];
        for (int j = r.line; j <= r.end_line && j < (int)src->lines.len; j++)
            if (j >= 0) p.blank[j] = false;
    }
    statements(&p, &src->parse.program, (Pos){(int)src->lines.len, 0});
    if (!at_start(&p)) newline(&p);
    Str result = bash_format_output_finish(&p.out);
    bash_format_output_free(&p.out);
    free(p.blank);
    return result;
}
