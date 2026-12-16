#include "bash_lsp_index.h"

bool bash_plain_word(const BashWord *w, StrView *text) {
    if (w->parts.len != 1 || w->parts.items[0].kind != BASH_PART_LITERAL) return false;
    StrView s = w->parts.items[0].text;
    if (!bash_index_is_plain_literal(s)) return false;
    if (text) *text = s;
    return true;
}
static BashIndexCommandView command_view(const BashCommand *command) {
    BashIndexCommandView view = {
        BASH_INDEX_COMPOUND_OTHER, command->name,       command->name_range,     command->redirects.len,
        command->cond.len,         command->bodies.len, command->case_items.len, command->sub.len,
    };
    switch (command->kind) {
        case BASH_CMD_SIMPLE: view.kind = BASH_INDEX_COMPOUND_SIMPLE; break;
        case BASH_CMD_FUNCTION: view.kind = BASH_INDEX_COMPOUND_FUNCTION; break;
        case BASH_CMD_FOR:
        case BASH_CMD_SELECT:
            view.kind = BASH_INDEX_COMPOUND_LOOP_VARIABLE;
            view.name = command->var;
            view.name_range = command->var_range;
            break;
        case BASH_CMD_IF:
        case BASH_CMD_WHILE:
        case BASH_CMD_UNTIL:
        case BASH_CMD_FOR_ARITH:
        case BASH_CMD_CASE: view.kind = BASH_INDEX_COMPOUND_BRANCH; break;
        case BASH_CMD_COPROC: view.kind = BASH_INDEX_COMPOUND_COPROC; break;
        case BASH_CMD_COND: view.kind = BASH_INDEX_COMPOUND_TEST; break;
        default: break;
    }
    return view;
}

typedef struct {
    const BashCommand *c;
    Arena *arena;
} SimpleInput;

static BashIndexWordView word_at(void *data, size_t i) {
    const BashWord *w = &((SimpleInput *)data)->c->words.items[i];
    BashIndexWordView v = {.raw = w->text, .range = w->range};
    v.is_plain = bash_plain_word(w, &v.plain);
    return v;
}
static BashIndexAssignmentView assignment_at(void *data, size_t i) {
    const BashAssignment *a = &((SimpleInput *)data)->c->assignments.items[i];
    StrView target = {0};
    bash_plain_word(&a->value, &target);
    return (BashIndexAssignmentView){
        a->name,        target,      a->name_range,    a->value.range, a->subscript_arith.range,
        a->declaration, a->is_array, a->has_subscript, a->append};
}
static bool literal_at(void *data, size_t i, StrView *out) {
    SimpleInput *input = data;
    return bash_word_literal(input->arena, &input->c->words.items[i], out);
}
static void collect_simple(const BashCommand *c, const BashCommand *fn, void *data) {
    BashIndex *ix = data;
    SimpleInput context = {c, &ix->parse.arena};
    BashIndexCommandInput input = {c->words.len, c->assignments.len, word_at, assignment_at, literal_at, &context};
    bash_index_collect_simple(&ix->records, ix->scopes, fn, &input);
}
static BashIndexRedirectView redirect_at(const BashCommand *c, size_t i) {
    const BashRedirect *r = &c->redirects.items[i];
    return (BashIndexRedirectView){r->fd, r->fd_range};
}
static BashIndexConditionView condition_at(const BashCommand *c, size_t i) {
    const BashCondTerm *t = &c->cond.items[i];
    return (BashIndexConditionView){t->word.text, t->word.range, t->kind == BASH_TERM_UNARY_OP,
                                    bash_plain_word(&t->word, NULL)};
}
static bool condition_literal(const BashCommand *c, size_t i, StrView *out, void *data) {
    BashIndex *ix = data;
    return bash_word_literal(&ix->parse.arena, &c->cond.items[i].word, out);
}
static bool collect_command(void *data, const BashCommand *c, const BashCommand *fn) {
    static const BashIndexCompoundOps ops = {command_view, redirect_at, condition_at, condition_literal,
                                             collect_simple};
    BashIndex *ix = data;
    bash_index_collect_command(&ix->records, c, fn, &ops, ix);
    return true;
}
static void collect_part(void *data, const BashWordPart *p, const BashCommand *fn) {
    BashIndexRecords *r = &((BashIndex *)data)->records;
    if (p->kind == BASH_PART_SINGLE_QUOTED || p->kind == BASH_PART_LITERAL) bash_index_record_string_refs(r, p->text);
    if (p->kind != BASH_PART_PARAM) return;
    if (p->has_subscript) bash_index_record_subscript(r, p->name, p->subscript_arith.range);
    bash_index_record_parameter(r, fn, p->name, p->name_range, p->op, p->quoted, p->indirect, p->has_subscript);
}
static void collect_ref(void *data, const BashArithRef *r, const BashCommand *fn) {
    bash_index_record_arithmetic(&((BashIndex *)data)->records, fn, r->name, r->range, r->assigned, true, true);
}
static BashIndexWalkEntry next_command(const BashList *l, BashIndexWalkCursor *cursor) {
    while (cursor->item < l->items.len) {
        const BashAndOr *a = &l->items.items[cursor->item];
        while (cursor->pipeline < a->pipelines.len) {
            const BashPipeline *p = &a->pipelines.items[cursor->pipeline];
            if (cursor->command < p->commands.len)
                return (BashIndexWalkEntry){&p->commands.items[cursor->command++], a->pipelines.len, p->commands.len};
            cursor->pipeline++;
            cursor->command = 0;
        }
        cursor->item++;
        cursor->pipeline = 0;
    }
    return (BashIndexWalkEntry){0};
}
static const BashList *body_at(const BashCommand *c, size_t i, bool is_case) {
    return is_case ? c->case_items.items[i].body : c->bodies.items[i];
}
static const BashCommand *subcommand_at(const BashCommand *c, size_t i) {
    return &c->sub.items[i];
}

BashIndex bash_build_index(StrView source) {
    static const BashIndexWalkOps walk = {command_view, next_command, body_at, subcommand_at};
    BashIndex ix = {.parse = bash_parse(source), .scopes = bash_index_scopes_new()};
    StrView rest = source.ptr ? source : SV_LIT(""), line;
    while (sv_split_next(&rest, '\n', &line)) {
        StrView copy = indexed_keep(&ix.parse.arena, line);
        arena_push(&ix.parse.arena, &ix.lines, copy);
    }
    BashIndexShebang sh = bash_index_shebang(ix.lines.items[0]);
    ix.records.facts.has_shebang = sh.present;
    ix.records.facts.posix_sh = sh.posix;
    ix.records.facts.set_e = sh.errexit;
    bash_walk(&ix.parse.program, (BashVisitor){&ix, collect_command, collect_part, collect_ref});
    bash_index_records_finish(&ix.records, ix.scopes);
    bash_index_mark_conditional(&ix.records, &ix.parse.program, &walk);
    return ix;
}
void bash_index_free(BashIndex *ix) {
    bash_index_records_free(&ix->records);
    bash_index_scopes_free(ix->scopes);
    bash_parse_free(&ix->parse);
    *ix = (BashIndex){0};
}
