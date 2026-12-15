#include "tcl_lsp_index.h"

#include "tcl_lsp_lint.h"
#include "tcl_lsp_walk.h"

typedef struct {
    StrMap vars;
    size_t *order;
} VariableScope;

typedef ARRAY(VariableScope) VariableScopes;

struct TclLspVarIndex {
    VariableScopes scopes;
};

TclLspVarIndex *tcl_lsp_var_index_new(void) {
    TclLspVarIndex *index = calloc(1, sizeof(*index));
    if (!index) abort();
    return index;
}

void tcl_lsp_var_index_free(TclLspVarIndex *index) {
    if (!index) return;
    for (size_t i = 0; i < index->scopes.len; ++i) {
        VariableScope *scope = &index->scopes.items[i];
        for (size_t j = 0; j < strmap_len(&scope->vars); ++j) {
            TclLspVariable *var = strmap_value_at(&scope->vars, j);
            array_free(&var->sites);
        }
        strmap_free(&scope->vars);
        free(scope->order);
    }
    array_free(&index->scopes);
    free(index);
}

static TclLspVariable *var_put(TclLspVarIndex *index, int scope, StrView name) {
    const size_t id = (size_t)scope;
    while (id >= index->scopes.len) {
        VariableScope entry = {0};
        strmap_init(&entry.vars, sizeof(TclLspVariable));
        array_push(&index->scopes, entry);
    }
    bool added;
    TclLspVariable *var = strmap_put(&index->scopes.items[id].vars, name, &added);
    if (added) var->link_scope = -1;
    return var;
}

void tcl_lsp_var_read(TclLspVarIndex *index, int scope, StrView raw, int start, int end) {
    const StrView name = tcl_lsp_var_base(raw);
    if (!tcl_lsp_local_name(name)) return;
    TclLspVariable *var = var_put(index, scope, name);
    const int name_end = start + (int)name.len;
    var->read = true;
    array_push(&var->sites, ((TclLspVarSite){start, end < name_end ? end : name_end, false}));
}

void tcl_lsp_var_write(TclLspVarIndex *index, int scope, StrView raw, int start, bool read, bool plain) {
    const StrView name = tcl_lsp_var_base(raw);
    if (!tcl_lsp_local_name(name)) return;
    TclLspVariable *var = var_put(index, scope, name);
    var->read |= read;
    var->other_def |= !read && !plain;
    array_push(&var->sites, ((TclLspVarSite){start, start + (int)name.len, true}));
}

void tcl_lsp_var_link(TclLspVarIndex *index, int scope, StrView raw, int start, int target) {
    const size_t tail = tcl_lsp_name_tail(raw);
    const StrView name = tcl_lsp_var_base(sv_sub(raw, tail, raw.len - tail));
    if (!name.len) return;
    TclLspVariable *var = var_put(index, scope, name);
    var->linked = true;
    if (target >= 0) var->link_scope = target;
    if (sv_find_char(raw, '(', 0) == SV_NPOS) {
        const int end = start + (int)raw.len;
        array_push(&var->sites, ((TclLspVarSite){end - (int)name.len, end, true}));
    }
}

void tcl_lsp_var_param(TclLspVarIndex *index, int scope, StrView name, int start, int end) {
    TclLspVariable *var = var_put(index, scope, name);
    var->param = true;
    array_push(&var->sites, ((TclLspVarSite){start, end, true}));
}

void tcl_lsp_var_instance(TclLspVarIndex *index, int scope, StrView name) {
    var_put(index, scope, name)->linked = true;
}

void tcl_lsp_var_index_complete(TclLspVarIndex *index) {
    for (size_t i = 0; i < index->scopes.len; ++i) {
        VariableScope *scope = &index->scopes.items[i];
        free(scope->order);
        scope->order = strmap_sorted_order(&scope->vars);
    }
}

const TclLspVariable *tcl_lsp_var_find(const TclLspVarIndex *index, int scope, StrView name) {
    return scope >= 0 && (size_t)scope < index->scopes.len ?
           strmap_get(&index->scopes.items[scope].vars, name) : NULL;
}

size_t tcl_lsp_var_count(const TclLspVarIndex *index, int scope) {
    return scope >= 0 && (size_t)scope < index->scopes.len ?
           strmap_len(&index->scopes.items[scope].vars) : 0;
}

const TclLspVariable *tcl_lsp_var_row(const TclLspVarIndex *index, int scope, size_t row, StrView *name) {
    const VariableScope *entry = &index->scopes.items[scope];
    const size_t i = entry->order[row];
    *name = strmap_key_at(&entry->vars, i);
    return strmap_value_at(&entry->vars, i);
}

bool tcl_lsp_var_index_at(const TclLspVarIndex *index, int offset, int *scope, StrView *name, TclLspVarSite *site) {
    for (size_t i = 0; i < index->scopes.len; ++i) {
        const size_t count = tcl_lsp_var_count(index, (int)i);
        for (size_t j = 0; j < count; ++j) {
            StrView candidate_name;
            const TclLspVariable *var = tcl_lsp_var_row(index, (int)i, j, &candidate_name);
            for (size_t k = 0; k < var->sites.len; ++k) {
                const TclLspVarSite *candidate = &var->sites.items[k];
                if (offset >= candidate->start && offset <= candidate->end) {
                    *scope = (int)i;
                    *name = candidate_name;
                    *site = *candidate;
                    return true;
                }
            }
        }
    }
    return false;
}

static int var_owner(const TclLspVariable *var, int scope) {
    return var && var->linked && var->link_scope >= 0 ? var->link_scope : scope;
}

void tcl_lsp_var_index_sites(const TclLspVarIndex *index, int scope, StrView name, TclLspVarSites *out) {
    const int owner = var_owner(tcl_lsp_var_find(index, scope, name), scope);
    for (size_t i = 0; i < index->scopes.len; ++i) {
        const TclLspVariable *var = tcl_lsp_var_find(index, (int)i, name);
        if (!var || var_owner(var, (int)i) != owner || !var->sites.len) continue;
        const size_t start = out->len;
        array_resize(out, start + var->sites.len);
        memcpy(out->items + start, var->sites.items, var->sites.len * sizeof(*out->items));
    }
}

typedef ARRAY(TclLspCommandRecord) CommandRows;
typedef ARRAY(TclLspSymbolRecord) SymbolRows;
typedef ARRAY(TclLspProcRecord) ProcRows;
typedef ARRAY(TclLspClassRecord) ClassRows;

struct TclLspRecords {
    CommandRows commands;
    SymbolRows symbols;
    ProcRows procs;
    ClassRows classes;
};

TclLspRecords *tcl_lsp_records_new(void) {
    TclLspRecords *records = calloc(1, sizeof(*records));
    if (!records) abort();
    return records;
}

static void symbol_free(TclLspSymbolRecord *symbol) {
    str_free(&symbol->name);
    str_free(&symbol->detail);
}

void tcl_lsp_records_free(TclLspRecords *records) {
    if (!records) return;
    for (size_t i = 0; i < records->commands.len; ++i) {
        TclLspCommandRecord *command = &records->commands.items[i];
        str_free(&command->name);
        array_free(&command->words);
    }
    for (size_t i = 0; i < records->symbols.len; ++i) symbol_free(&records->symbols.items[i]);
    for (size_t i = 0; i < records->procs.len; ++i) tcl_lsp_proc_record_free(&records->procs.items[i]);
    for (size_t i = 0; i < records->classes.len; ++i) {
        TclLspClassRecord *klass = &records->classes.items[i];
        str_free(&klass->qname);
        str_free(&klass->doc);
        str_free(&klass->ns);
        strlist_free(&klass->supers);
    }
    array_free(&records->procs);
    array_free(&records->classes);
    array_free(&records->commands);
    array_free(&records->symbols);
    free(records);
}

void tcl_lsp_records_command(TclLspRecords *records, int start, int end, int scope, StrView name,
                             const TclLspSpan *words, size_t count) {
    TclLspCommandRecord command = {.start = start, .end = end, .scope = scope, .name = str_from(name)};
    if (count) {
        array_resize(&command.words, count);
        memcpy(command.words.items, words, count * sizeof(*words));
    }
    array_push(&records->commands, command);
}

const TclLspCommandRecord *tcl_lsp_command_at(const TclLspRecords *records, int offset, bool signature) {
    const TclLspCommandRecord *best = NULL;
    for (size_t i = 0; i < records->commands.len; ++i) {
        const TclLspCommandRecord *c = &records->commands.items[i];
        if (signature) {
            if (!c->words.len || offset <= c->words.items[0].end || (int64_t)offset > (int64_t)c->end + 1)
                continue;
        } else if (offset < c->start || offset > c->end) {
            continue;
        }
        if (!best || c->end - c->start <= best->end - best->start) best = c;
    }
    return best;
}

static StrView source_span(StrView text, TclLspSpan span) {
    return sv_sub(text, (size_t)span.start, (size_t)(span.end - span.start));
}

StrView tcl_lsp_records_var_class(const TclLspRecords *records, StrView source, StrView var, int offset) {
    StrView best = {0};
    int best_start = -1;
    bool before = false;
    for (size_t i = 0; i < records->commands.len; ++i) {
        const TclLspCommandRecord *c = &records->commands.items[i];
        if (!sv_eq_cstr(str_view(&c->name), "set") || c->words.len != 3 ||
            !sv_eq(source_span(source, c->words.items[1]), var)) continue;
        const StrView klass = tcl_lsp_constructor_class(source_span(source, c->words.items[2]));
        if (!klass.len) continue;
        const bool is_before = c->start < offset;
        if ((is_before && (!before || c->start > best_start)) || (!is_before && !before && best_start < 0)) {
            best = klass;
            best_start = c->start;
            before = is_before;
        }
    }
    return best;
}

void tcl_lsp_records_symbol(TclLspRecords *records, StrView name, StrView detail, int kind,
                            TclLspSpan range, TclLspSpan selection, int parent) {
    const TclLspSymbolRecord symbol = {str_from(name), str_from(detail), range, selection, kind, parent};
    array_push(&records->symbols, symbol);
}

void tcl_lsp_records_pop_symbol(TclLspRecords *records) {
    if (!records->symbols.len) return;
    symbol_free(&records->symbols.items[--records->symbols.len]);
}

size_t tcl_lsp_records_symbol_count(const TclLspRecords *records) {
    return records->symbols.len;
}

const TclLspSymbolRecord *tcl_lsp_records_symbols(const TclLspRecords *records) {
    return records->symbols.items;
}

typedef struct {
    size_t id;
    TclLspSpan span;
} ProcDefinition;

typedef struct {
    Str name, ns;
    TclLspSpan span;
    size_t target;
} ProcCall;

typedef ARRAY(ProcDefinition) ProcDefinitions;
typedef ARRAY(ProcCall) ProcCalls;
typedef ARRAY(TclLspSpan) ProcReferences;

struct TclLspProcIndex {
    StrMap names;
    IntMap refs;
    ProcDefinitions definitions;
    ProcCalls calls;
};

TclLspProcIndex *tcl_lsp_proc_index_new(void) {
    TclLspProcIndex *index = calloc(1, sizeof(*index));
    if (!index) abort();
    strmap_init(&index->names, sizeof(size_t));
    intmap_init(&index->refs, sizeof(ProcReferences));
    return index;
}

void tcl_lsp_proc_index_free(TclLspProcIndex *index) {
    if (!index) return;
    for (size_t i = 0; i < index->calls.len; ++i) {
        str_free(&index->calls.items[i].name);
        str_free(&index->calls.items[i].ns);
    }
    for (size_t i = 0; i < intmap_len(&index->refs); ++i) {
        ProcReferences *refs = intmap_value_at(&index->refs, i);
        array_free(refs);
    }
    array_free(&index->calls);
    array_free(&index->definitions);
    strmap_free(&index->names);
    intmap_free(&index->refs);
    free(index);
}

void tcl_lsp_proc_index_define(TclLspProcIndex *index, size_t id, StrView name, TclLspSpan span) {
    bool added;
    size_t *slot = strmap_put(&index->names, name, &added);
    if (added) *slot = id;
    array_push(&index->definitions, ((ProcDefinition){id, span}));
}

void tcl_lsp_proc_index_call(TclLspProcIndex *index, StrView name, StrView ns, TclLspSpan span) {
    const ProcCall call = {str_from(name), str_from(ns), span, SIZE_MAX};
    array_push(&index->calls, call);
}

size_t tcl_lsp_proc_index_resolve(const TclLspProcIndex *index, StrView name, StrView ns) {
    if (sv_starts_with(name, SV_LIT("::"))) {
        const size_t *id = strmap_get(&index->names, name);
        return id ? *id : SIZE_MAX;
    }
    Str candidate = {0};
    if (ns.len && !sv_eq_cstr(ns, "::")) {
        str_append(&candidate, ns);
        str_append_cstr(&candidate, "::");
        str_append(&candidate, name);
    }
    const size_t *id = candidate.len ? strmap_get(&index->names, str_view(&candidate)) : NULL;
    if (!id) {
        str_set(&candidate, SV_LIT("::"));
        str_append(&candidate, name);
        id = strmap_get(&index->names, str_view(&candidate));
    }
    str_free(&candidate);
    return id ? *id : SIZE_MAX;
}

void tcl_lsp_proc_index_complete(TclLspProcIndex *index) {
    for (size_t i = 0; i < index->calls.len; ++i) {
        ProcCall *call = &index->calls.items[i];
        call->target = tcl_lsp_proc_index_resolve(index, str_view(&call->name), str_view(&call->ns));
        str_free(&call->name);
        str_free(&call->ns);
        if (call->target != SIZE_MAX) {
            ProcReferences *refs = intmap_put(&index->refs, call->target, NULL);
            array_push(refs, call->span);
        }
    }
}

static bool contains(TclLspSpan span, int offset) {
    return offset >= span.start && offset <= span.end;
}

size_t tcl_lsp_proc_index_definition_at(const TclLspProcIndex *index, int offset) {
    for (size_t i = 0; i < index->definitions.len; ++i) {
        const ProcDefinition *def = &index->definitions.items[i];
        if (contains(def->span, offset)) return def->id;
    }
    return SIZE_MAX;
}

static const ProcCall *call_at(const TclLspProcIndex *index, int offset) {
    for (size_t i = 0; i < index->calls.len; ++i) {
        const ProcCall *call = &index->calls.items[i];
        if (contains(call->span, offset)) return call;
    }
    return NULL;
}

size_t tcl_lsp_proc_index_target_at(const TclLspProcIndex *index, int offset) {
    const size_t id = tcl_lsp_proc_index_definition_at(index, offset);
    if (id != SIZE_MAX) return id;
    const ProcCall *call = call_at(index, offset);
    return call ? call->target : SIZE_MAX;
}

const TclLspSpan *tcl_lsp_proc_index_call_at(const TclLspProcIndex *index, int offset) {
    const ProcCall *call = call_at(index, offset);
    return call ? &call->span : NULL;
}

const TclLspSpan *tcl_lsp_proc_index_references(const TclLspProcIndex *index, size_t id, size_t *count) {
    const ProcReferences *refs = intmap_get(&index->refs, id);
    *count = refs ? refs->len : 0;
    return refs ? refs->items : NULL;
}

typedef ARRAY(TclLspScope) ScopeRows;
typedef ARRAY(TclLspRegion) ScopeRegions;

struct TclLspScopes {
    ScopeRows rows;
    ScopeRegions regions;
    StrMap namespaces;
};

TclLspScopes *tcl_lsp_scopes_new(void) {
    TclLspScopes *scopes = calloc(1, sizeof(*scopes));
    if (!scopes) abort();
    strmap_init(&scopes->namespaces, sizeof(int));
    return scopes;
}

void tcl_lsp_scopes_free(TclLspScopes *scopes) {
    if (!scopes) return;
    for (size_t i = 0; i < scopes->rows.len; ++i) {
        str_free(&scopes->rows.items[i].ns);
        str_free(&scopes->rows.items[i].name);
    }
    array_free(&scopes->rows);
    array_free(&scopes->regions);
    strmap_free(&scopes->namespaces);
    free(scopes);
}

int tcl_lsp_scopes_add(TclLspScopes *scopes, TclLspScopeKind kind, StrView ns, StrView name,
                       int start, int end, bool dynamic) {
    const int id = (int)scopes->rows.len;
    const TclLspScope scope = {kind, str_from(ns), str_from(name), start, end, dynamic};
    array_push(&scopes->rows, scope);
    return id;
}

int tcl_lsp_scopes_namespace(TclLspScopes *scopes, StrView ns) {
    bool added;
    int *id = strmap_put(&scopes->namespaces, ns, &added);
    if (added) *id = tcl_lsp_scopes_add(scopes, TCL_SCOPE_NAMESPACE, ns, (StrView){0}, 0, 0, false);
    return *id;
}

void tcl_lsp_scopes_region(TclLspScopes *scopes, int start, int end, int scope) {
    array_push(&scopes->regions, ((TclLspRegion){start, end, scope}));
}

void tcl_lsp_scopes_dynamic(TclLspScopes *scopes, int scope) {
    scopes->rows.items[scope].dynamic = true;
}

const TclLspScope *tcl_lsp_scopes_get(const TclLspScopes *scopes, int scope) {
    return &scopes->rows.items[scope];
}

size_t tcl_lsp_scopes_count(const TclLspScopes *scopes) {
    return scopes->rows.len;
}

int tcl_lsp_scopes_at(const TclLspScopes *scopes, int offset) {
    return tcl_lsp_text_scope(scopes->regions.items, scopes->regions.len, offset);
}

void tcl_lsp_proc_record_free(TclLspProcRecord *proc) {
    str_free(&proc->qname);
    str_free(&proc->written);
    str_free(&proc->params_label);
    str_free(&proc->doc);
    str_free(&proc->klass);
    strlist_free(&proc->params);
}

void tcl_lsp_records_proc(TclLspRecords *records, TclLspProcRecord *proc) {
    array_push(&records->procs, *proc);
    *proc = (TclLspProcRecord){0};
}

void tcl_lsp_records_pop_proc(TclLspRecords *records) {
    if (records->procs.len) tcl_lsp_proc_record_free(&records->procs.items[--records->procs.len]);
}

const TclLspProcRecord *tcl_lsp_records_procs(const TclLspRecords *records, size_t *count) {
    *count = records->procs.len;
    return records->procs.items;
}

int tcl_lsp_records_class(TclLspRecords *records, StrView name, StrView ns, StrView doc, int start) {
    TclLspClassRecord klass = {.doc = str_from(doc), .ns = str_from(ns), .cmd_start = start};
    tcl_lsp_walk_qualify(ns, name, &klass.qname);
    const int id = (int)records->classes.len;
    array_push(&records->classes, klass);
    return id;
}

void tcl_lsp_records_super(TclLspRecords *records, int klass, StrView super) {
    strlist_push(&records->classes.items[klass].supers, super);
}

const TclLspClassRecord *tcl_lsp_records_classes(const TclLspRecords *records, size_t *count) {
    *count = records->classes.len;
    return records->classes.items;
}

void tcl_lsp_records_index_procs(const TclLspRecords *records, TclLspProcIndex *index) {
    for (size_t i = 0; i < records->procs.len; ++i) {
        const TclLspProcRecord *proc = &records->procs.items[i];
        if (!proc->method)
            tcl_lsp_proc_index_define(index, i, str_view(&proc->qname), (TclLspSpan){proc->name_start, proc->name_end});
    }
    tcl_lsp_proc_index_complete(index);
}

static const TclLspProcRecord *record_target(const TclLspRecords *records, const TclLspProcIndex *procs,
                                            int offset, size_t *id) {
    *id = tcl_lsp_proc_index_target_at(procs, offset);
    return *id < records->procs.len ? &records->procs.items[*id] : NULL;
}

bool tcl_lsp_records_references(const TclLspRecords *records, const TclLspProcIndex *procs,
                                 const TclLspVarIndex *variables, int offset, TclLspVarSites *out) {
    int scope;
    StrView name;
    TclLspVarSite site;
    if (tcl_lsp_var_index_at(variables, offset, &scope, &name, &site)) {
        tcl_lsp_var_index_sites(variables, scope, name, out);
        return true;
    }
    size_t id;
    const TclLspProcRecord *proc = record_target(records, procs, offset, &id);
    if (!proc) return false;
    array_push(out, ((TclLspVarSite){proc->name_start, proc->name_end, true}));
    size_t count;
    const TclLspSpan *calls = tcl_lsp_proc_index_references(procs, id, &count);
    for (size_t i = 0; i < count; ++i)
        array_push(out, ((TclLspVarSite){calls[i].start, calls[i].end, false}));
    return false;
}

static TclLspSpan tail_span(StrView source, TclLspSpan span) {
    span.start += (int)tcl_lsp_name_tail(source_span(source, span));
    return span;
}

bool tcl_lsp_records_rename_target(const TclLspRecords *records, const TclLspProcIndex *procs,
                                   const TclLspVarIndex *variables, StrView source, int offset,
                                   TclLspSpan *range, StrView *placeholder) {
    int scope;
    TclLspVarSite var;
    if (tcl_lsp_var_index_at(variables, offset, &scope, placeholder, &var)) {
        *range = (TclLspSpan){var.start, var.end};
        return true;
    }
    size_t id;
    const TclLspProcRecord *proc = record_target(records, procs, offset, &id);
    if (!proc) return false;
    const TclLspSpan def = {proc->name_start, proc->name_end};
    const TclLspSpan *call = tcl_lsp_proc_index_call_at(procs, offset);
    *range = tail_span(source, call && !contains(def, offset) ? *call : def);
    const StrView written = str_view(&proc->written);
    const size_t tail = tcl_lsp_name_tail(written);
    *placeholder = sv_sub(written, tail, written.len - tail);
    return true;
}

bool tcl_lsp_records_rename(const TclLspRecords *records, const TclLspProcIndex *procs,
                            const TclLspVarIndex *variables, StrView source, int offset, StrView name,
                            TclLspVarSites *out, bool *sort_sites, Str *error) {
    if (!tcl_lsp_plain_name(name)) {
        str_push(error, '"');
        str_append(error, name);
        str_append_cstr(error, "\" is not a plain Tcl name (letters, digits, _)");
        return false;
    }
    *sort_sites = tcl_lsp_records_references(records, procs, variables, offset, out);
    if (*sort_sites) return true;
    if (!out->len) {
        str_append_cstr(error, "nothing to rename here");
        return false;
    }
    for (size_t i = 0; i < out->len; ++i) {
        TclLspVarSite *site = &out->items[i];
        site->start = tail_span(source, (TclLspSpan){site->start, site->end}).start;
    }
    return true;
}

void tcl_lsp_var_sites_deduplicate(TclLspVarSites *sites) {
    size_t kept = 0;
    for (size_t i = 0; i < sites->len; ++i)
        if (!kept || sites->items[i].start != sites->items[kept - 1].start)
            sites->items[kept++] = sites->items[i];
    sites->len = kept;
}

const TclLspVarSite *tcl_lsp_sites_definition(const TclLspVarSites *sites) {
    for (size_t i = 0; i < sites->len; ++i)
        if (sites->items[i].def) return &sites->items[i];
    return NULL;
}
