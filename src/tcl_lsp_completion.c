#include "tcl_lsp_completion.h"

enum { COMPLETION_TEXT = 1, COMPLETION_METHOD = 2, COMPLETION_FUNCTION = 3,
       COMPLETION_VARIABLE = 6, COMPLETION_MODULE = 9 };

typedef struct {
    TclLspCompletionCursor cursor;
    TclLspCompletionRows *rows;
    StrMap seen;
} Completion;

static void add(Completion *c, StrView label, int kind, StrView detail, StrView documentation) {
    if (!tcl_lsp_completion_accept(&c->seen, c->cursor.prefix, label)) return;
    array_push(c->rows, ((TclLspCompletionRow){.label = label, .detail = detail,
                                                .documentation = documentation, .kind = kind}));
}

static void add_api(Completion *c, const TclLspApi *api, StrView name, int kind, StrView detail) {
    add(c, name, kind, detail, api->doc ? sv_from_cstr(api->doc) : (StrView){0});
}

static void variables(Completion *c, const TclLspScopes *scopes, const TclLspVarIndex *vars,
                      int scope, TclLspCompletionOrder order) {
    const size_t count = tcl_lsp_var_count(vars, scope);
    for (size_t i = 0; i < count; ++i) {
        StrView name;
        const TclLspVariable *v = tcl_lsp_var_row(vars, scope, i, &name);
        const char *detail = v->param ? "parameter" : v->linked ? "linked" : "local";
        add(c, name, COMPLETION_VARIABLE, sv_from_cstr(detail), (StrView){0});
    }
    if (tcl_lsp_scopes_get(scopes, scope)->kind != TCL_SCOPE_PROC) {
        for (size_t i = 0; i < order.variable_count; ++i) {
            const TclLspApi *api = order.variables[i];
            add_api(c, api, sv_from_cstr(api->name), COMPLETION_VARIABLE, SV_LIT("Tcl"));
        }
    }
}

static bool subcommands(Completion *c) {
    if (!c->cursor.ensemble.len) return false;
    size_t count;
    const TclLspApi *subs = tcl_lsp_vocab_subcommands(c->cursor.ensemble, &count);
    for (size_t i = 0; i < count; ++i)
        add_api(c, &subs[i], tcl_lsp_vocab_subname(&subs[i]), COMPLETION_METHOD, sv_from_cstr(subs[i].usage));
    return count != 0;
}

static void commands(Completion *c, const TclLspRecords *records) {
    size_t count;
    const TclLspProcRecord *procs = tcl_lsp_records_procs(records, &count);
    for (size_t i = 0; i < count; ++i) {
        const TclLspProcRecord *proc = &procs[i];
        const StrView label = str_view(&proc->written);
        if (proc->method || !tcl_lsp_completion_accept(&c->seen, c->cursor.prefix, label)) continue;
        TclLspCompletionRow row = {.label = label, .documentation = str_view(&proc->doc), .kind = COMPLETION_FUNCTION};
        str_append_cstr(&row.owned_detail, "proc {");
        str_append(&row.owned_detail, str_view(&proc->params_label));
        str_push(&row.owned_detail, '}');
        row.detail = str_view(&row.owned_detail);
        array_push(c->rows, row);
    }
    const TclLspApi *rows = tcl_lsp_vocab_group(TCL_VOCAB_COMMAND, &count);
    for (size_t i = 0; i < count; ++i) {
        const int kind = sv_eq_cstr(sv_from_cstr(rows[i].kind), "ensemble") ? COMPLETION_MODULE : COMPLETION_FUNCTION;
        add_api(c, &rows[i], sv_from_cstr(rows[i].name), kind, sv_from_cstr(rows[i].usage));
    }
}

static void words(Completion *c, const StrView *lines, size_t count, size_t line, TclLspCompletionOrder order) {
    for (size_t i = 0; i < order.function_count; ++i) {
        const TclLspApi *api = order.functions[i];
        add_api(c, api, sv_from_cstr(api->name), COMPLETION_FUNCTION, sv_from_cstr(api->usage));
    }
    TclLspWordViews views = ARRAY_INIT;
    tcl_lsp_completion_words(lines, count, line, &c->cursor, &c->seen, &views);
    for (size_t i = 0; i < views.len; ++i)
        array_push(c->rows, ((TclLspCompletionRow){.label = views.items[i], .kind = COMPLETION_TEXT}));
    array_free(&views);
}

void tcl_lsp_complete(const StrView *lines, const int *starts, size_t count, const TclLspScopes *scopes,
                      const TclLspVarIndex *vars, const TclLspRecords *records, TclLspCompletionOrder order,
                      int line, int col, TclLspCompletionResult *out) {
    if (line < 0 || (size_t)line >= count) return;
    Completion completion = {.rows = &out->rows};
    strmap_init(&completion.seen, sizeof(char));
    tcl_lsp_completion_cursor(lines[line], col, &completion.cursor);
    out->start = completion.cursor.start;
    out->end = completion.cursor.end;
    if (completion.cursor.variable) {
        const int scope = tcl_lsp_scopes_at(scopes, starts[line] + completion.cursor.start);
        variables(&completion, scopes, vars, scope, order);
    } else if (!subcommands(&completion)) {
        if (completion.cursor.command) commands(&completion, records);
        else words(&completion, lines, count, (size_t)line, order);
    }
    strmap_free(&completion.seen);
}

void tcl_lsp_completion_free(TclLspCompletionResult *result) {
    for (size_t i = 0; i < result->rows.len; ++i) str_free(&result->rows.items[i].owned_detail);
    array_free(&result->rows);
}
