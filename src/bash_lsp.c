#include "bash_lsp.h"
#include "bash_format.h"
#include "bash_format_text.h"
#include "bash_parse_lex.h"
#include "base/sort.h"
#include <string.h>

typedef struct {
    BashLspSymbol symbol;
    const BashCommand *cmd, *parent;
} OutlineItem;

static int compare_items(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const OutlineItem *x = a, *y = b;
    BashRange r = x->cmd ? x->symbol.range : x->symbol.sel_range, s = y->cmd ? y->symbol.range : y->symbol.sel_range;
    return r.line != s.line ? r.line - s.line : r.col - s.col;
}

BashSymbols bash_lsp_symbols(BashIndex *ix) {
    ARRAY(OutlineItem) items = {0};
    Arena *a = &ix->parse.arena;
    for (size_t i = 0; i < ix->records.definitions.len; i++) {
        const BashFunctionDef *d = &ix->records.definitions.items[i];
        OutlineItem item = {
            {str_view(&d->name), SV_LIT("function"), BASH_SYMBOL_FUNCTION, d->cmd->range, d->name_range, -1},
            d->cmd,
            d->parent};
        array_push(&items, item);
    }
    StrMap seen;
    strmap_init(&seen, 1);
    for (size_t i = 0; i < ix->records.vars.len; i++) {
        const BashOccurrence *o = &ix->records.vars.items[i];
        if (o->fn || o->kind == BASH_OCC_READ || !o->renameable) continue;
        StrView name = str_view(&o->name);
        bool added;
        strmap_put(&seen, name, &added);
        if (!added) continue;
        const BashIndexVarInfo *info = bash_index_find_var(ix->scopes, NULL, name);
        StrView text = ix->lines.items[o->range.line];
        size_t eq = sv_find_char(text, '=', (size_t)o->range.col);
        StrView detail = eq == SV_NPOS ? SV_LIT("") : sv_tail(text, eq + 1);
        if (detail.len > 40) detail = indexed_concat(a, sv_sub(detail, 0, 37), SV_LIT("..."));
        if (info && info->array && !detail.len) detail = SV_LIT("array");
        BashRange range = {o->range.line, 0, o->range.line, (int)text.len};
        BashLspSymbolKind kind = info && info->readonly ? BASH_SYMBOL_CONSTANT : BASH_SYMBOL_VARIABLE;
        OutlineItem item = {.symbol = {name, detail, kind, range, o->range, -1}};
        array_push(&items, item);
    }
    strmap_free(&seen);
    sort_stable(items.items, items.len, sizeof(*items.items), compare_items, NULL);
    IntMap parents;
    intmap_init(&parents, sizeof(int));
    BashSymbols out = {0};
    for (size_t i = 0; i < items.len; i++) {
        OutlineItem *item = &items.items[i];
        int *parent = intmap_get(&parents, (uintptr_t)item->parent);
        if (parent) item->symbol.parent = *parent;
        if (item->cmd) *(int *)intmap_put(&parents, (uintptr_t)item->cmd, NULL) = (int)i;
        arena_push(a, &out, item->symbol);
    }
    intmap_free(&parents);
    array_free(&items);
    return out;
}

static void add_fold(int *ends, int first, int last) {
    if (last > first && last > ends[first]) ends[first] = last;
}
static bool fold_command(void *data, const BashCommand *c, const BashCommand *fn) {
    (void)fn;
    if (c->kind == BASH_CMD_SIMPLE) {
        for (size_t i = 0; i < c->assignments.len; i++) {
            const BashAssignment *a = &c->assignments.items[i];
            if (a->is_array) add_fold(data, a->range.line, a->range.end_line);
        }
    } else
        add_fold(data, c->range.line, c->range.end_line);
    for (size_t i = 0; i < c->case_items.len; i++) {
        BashRange r = c->case_items.items[i].range;
        add_fold(data, r.line, r.end_line);
    }
    for (size_t i = 0; i < c->redirects.len; i++) {
        const BashRedirect *r = &c->redirects.items[i];
        if (r->heredoc) add_fold(data, r->range.line, r->body_range.end_line);
    }
    return true;
}
static void fold_part(void *data, const BashWordPart *p, const BashCommand *fn) {
    (void)fn;
    if (p->kind == BASH_PART_COMMAND_SUB || p->kind == BASH_PART_PROCESS_SUB)
        add_fold(data, p->range.line, p->range.end_line);
}
static int compare_folds(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const BashLspFold *x = a, *y = b;
    return x->start_line != y->start_line ? x->start_line - y->start_line : y->end_line - x->end_line;
}
BashFolds bash_lsp_folds(BashIndex *ix) {
    BashFolds out = {0};
    Arena *a = &ix->parse.arena;
    int *ends = arena_calloc(a, ix->lines.len, sizeof(int));
    bash_walk(&ix->parse.program, (BashVisitor){.context = ends, .command = fold_command, .part = fold_part});
    int run = -1;
    for (size_t i = 0; i <= ix->lines.len; i++) {
        bool comment = false;
        if (i < ix->lines.len) {
            if (ends[i]) {
                BashLspFold fold = {(int)i, ends[i], SV_LIT("")};
                arena_push(a, &out, fold);
            }
            StrView line = ix->lines.items[i];
            int f = bash_index_first_nonblank(line);
            comment = f >= 0 && line.ptr[f] == '#' && (i || !ix->records.facts.has_shebang);
        }
        if (comment && run < 0) run = (int)i;
        if (!comment && run >= 0) {
            if ((int)i - 1 > run) {
                BashLspFold fold = {run, (int)i - 1, SV_LIT("comment")};
                arena_push(a, &out, fold);
            }
            run = -1;
        }
    }
    sort_like_std(out.items, out.len, sizeof(*out.items), compare_folds, NULL);
    return out;
}

typedef struct {
    const BashOccurrence *occ, *definition;
    bool function;
    ARRAY(const BashOccurrence *) matches;
} Target;

// Prefer a local declaration over the first assignment.
static Target target_at(BashIndex *ix, int line, int col) {
    Target t = {.occ = bash_index_occurrence_at(&ix->records.vars, line, col)};
    if (!t.occ) {
        t.occ = bash_index_occurrence_at(&ix->records.calls, line, col);
        if (!t.occ) return t;
        t.function = true;
    }
    const BashOccurrences *list = t.function ? &ix->records.calls : &ix->records.vars;
    for (size_t i = 0; i < list->len; i++) {
        const BashOccurrence *o = &list->items[i];
        if (!t.function && o->scope != t.occ->scope) continue;
        if (!sv_eq(str_view(&o->name), str_view(&t.occ->name))) continue;
        arena_push(&ix->parse.arena, &t.matches, o);
        if (o->kind != BASH_OCC_READ &&
            (!t.definition || (t.definition->kind == BASH_OCC_WRITE && o->kind == BASH_OCC_DECLARE)))
            t.definition = o;
    }
    return t;
}
BashLspLocation bash_lsp_definition(BashIndex *ix, int line, int col) {
    Target t = target_at(ix, line, col);
    if (t.function) {
        for (size_t i = 0; i < ix->records.definitions.len; i++) {
            const BashFunctionDef *d = &ix->records.definitions.items[i];
            if (sv_eq(str_view(&d->name), str_view(&t.occ->name))) return (BashLspLocation){true, d->name_range};
        }
    } else if (t.definition)
        return (BashLspLocation){true, t.definition->range};
    return (BashLspLocation){0};
}
BashReferences bash_lsp_references(BashIndex *ix, int line, int col) {
    Target t = target_at(ix, line, col);
    BashReferences out = {0};
    for (size_t i = 0; i < t.matches.len; i++) {
        const BashOccurrence *o = t.matches.items[i];
        BashLspReference r = {o->range, o->kind != BASH_OCC_READ,
                              t.function ? o->kind == BASH_OCC_DECLARE : o == t.definition};
        arena_push(&ix->parse.arena, &out, r);
    }
    return out;
}

static bool renameable(const BashIndex *ix, const Target *t, Str *why) {
    if (!t->occ) {
        str_set(why, SV_LIT("nothing to rename here"));
        return false;
    }
    StrView name = str_view(&t->occ->name);
    const char *reason = NULL;
    if (t->function) {
        if (!bash_index_defines_function(&ix->records, name)) reason = "not a function this file defines";
    } else if (bash_index_known_variable(name))
        reason = "a variable bash or the environment provides";
    else if (!t->definition)
        reason = "never assigned in this file";
    if (reason) {
        str_appendf(why, "`%s' is %s", str_cstr(&t->occ->name), reason);
        return false;
    }
    for (size_t i = 0; i < t->matches.len; i++) {
        const BashOccurrence *o = t->matches.items[i];
        if (!o->renameable) {
            str_appendf(why, "a use of `%s' on line %d is not written out as a plain name", str_cstr(&o->name),
                        o->range.line + 1);
            return false;
        }
    }
    return true;
}

BashLspRenameTarget bash_lsp_prepare_rename(BashIndex *ix, int line, int col) {
    Target t = target_at(ix, line, col);
    Str why = {0};
    bool ok = renameable(ix, &t, &why);
    str_free(&why);
    if (!ok) return (BashLspRenameTarget){0};
    return (BashLspRenameTarget){true, t.occ->range, str_view(&t.occ->name)};
}

static bool valid_function_name(StrView s) {
    if (!s.len || bash_lex_is_reserved(s) || (s.ptr[0] >= '0' && s.ptr[0] <= '9')) return false;
    for (size_t i = 0; i < s.len; i++)
        if (strchr(" \t\n;&|()<>'\"\\$`=/", s.ptr[i])) return false;
    return true;
}

BashEdits bash_lsp_rename(BashIndex *ix, int line, int col, StrView name, Str *error) {
    BashEdits out = {0};
    Target t = target_at(ix, line, col);
    Str why = {0};
    if (renameable(ix, &t, &why)) {
        if (t.function ? !valid_function_name(name) : !bash_lex_is_name(name)) {
            str_push(&why, '`');
            str_append(&why, name);
            str_appendf(&why, "' is not a valid %s name", t.function ? "function" : "variable");
        } else {
            StrView copy = indexed_keep(&ix->parse.arena, name);
            for (size_t i = 0; i < t.matches.len; i++) {
                BashLspTextEdit edit = {t.matches.items[i]->range, copy};
                arena_push(&ix->parse.arena, &out, edit);
            }
        }
    }
    if (error) str_set(error, str_view(&why));
    str_free(&why);
    return out;
}

BashEdits bash_lsp_format(BashIndex *ix, StrView default_indent) {
    BashEdits out = {0};
    const BashStrings *lines = &ix->lines;
    Str source = {0};
    for (size_t i = 0; i < lines->len; i++) {
        str_append(&source, lines->items[i]);
        str_push(&source, '\n');
    }
    BashFormatOptions options = {.default_indent = default_indent.len ? default_indent : SV_LIT("\t"),
                                 .case_indent = -1};
    BashFormatResult r = bash_format_script(str_view(&source), &options);
    if (r.ok && !sv_eq(str_view(&r.text), str_view(&source))) {
        StrList got = {0};
        if (r.text.len) bash_format_lines(str_view(&r.text), &got, NULL);
        size_t head = 0, tail = 0;
        while (head < lines->len && head < got.len && sv_eq(lines->items[head], str_view(&got.items[head])))
            head++;
        while (tail < lines->len - head && tail < got.len - head &&
               sv_eq(lines->items[lines->len - 1 - tail], str_view(&got.items[got.len - 1 - tail])))
            tail++;
        Str text = {0};
        for (size_t i = head; i < got.len - tail; i++) {
            str_append(&text, str_view(&got.items[i]));
            str_push(&text, '\n');
        }
        BashLspTextEdit edit = {{(int)head, 0, (int)(lines->len - tail), 0}, indexed_take(&ix->parse.arena, &text)};
        arena_push(&ix->parse.arena, &out, edit);
        strlist_free(&got);
    }
    bash_format_result_free(&r);
    str_free(&source);
    return out;
}
