// Request-local type resolution. Parsed names own their nested lists. Array
// elements and synthetic tuple/nullable names borrow these lists in the arena.
#include "csharp_lsp_analysis.h"

static CsLspTypeName *new_name(CsAnalysis *a) {
    CsLspTypeName *t = arena_calloc(&a->arena, 1, sizeof(*t));
    arena_push(&a->arena, &a->names, t);
    return t;
}
CsLspTypeName *cs_read_type(CsAnalysis *a, StrView text) {
    CsLspTypeName *t = new_name(a);
    cs_lsp_parse_type_name(text, t);
    return t;
}
static CsLspTypeName *simple(CsAnalysis *a, StrView name) {
    CsLspTypeName *t = new_name(a);
    str_append(&t->name, name);
    return t;
}
static CsLspTypeName *borrow(CsAnalysis *a, const CsLspTypeName *name) {
    CsLspTypeName *t = arena_alloc(&a->arena, sizeof(*t));
    *t = *name;
    return t;
}
static const CsLspTypeName *element(CsAnalysis *a, const CsLspTypeName *name) {
    CsLspTypeName *t = borrow(a, name);
    if (t->ranks.len) {
        t->ranks.items++;
        t->ranks.len--;
    }
    return t;
}
static CsLspTypeView type_view(const void *data) {
    const CsLspTypeName *t = data;
    return (CsLspTypeView){str_view(&t->name), t->args.len,  t->tuple.len, t->tuple_names.len,
                           t->ranks.items,     t->ranks.len, t->nullable,  t->pointer};
}
static const void *child(const void *data, bool tuple, size_t i) {
    const CsLspTypeName *t = data;
    return tuple ? &t->tuple.items[i] : &t->args.items[i];
}
static StrView tuple_name(const void *data, size_t i) {
    const CsLspTypeName *t = data;
    return str_view(&t->tuple_names.items[i]);
}
static const CsLspTypeViewOps views = {type_view, child, tuple_name};
StrView cs_display_type(CsAnalysis *a, const CsLspTypeName *name) {
    if (!name) return SV_LIT("");
    Str s = STR_INIT;
    cs_lsp_show_type(&views, name, &s);
    return take_text(a, &s);
}
static const void *lookup(const void *data, StrView name) {
    for (const CsArgument *arg = data; arg; arg = arg->next)
        if (sv_eq(arg->key, name)) return arg->value;
    return NULL;
}
static const CsLspTypeName *substitute(CsAnalysis *a, StrView text, const CsArgument *args) {
    CsLspTypeName *t = cs_read_type(a, text);
    if (!args) return t;
    CsLspTypeName *out = new_name(a);
    cs_lsp_substitute_type(&views, t, args, lookup, out);
    return out;
}
static void bind_arg(CsAnalysis *a, CsResolved *t, StrView key, const CsLspTypeName *value) {
    CsArgument *arg = arena_alloc(&a->arena, sizeof(*arg));
    *arg = (CsArgument){keep(a, key), value, t->args};
    t->args = arg;
}
typedef struct {
    CsAnalysis *a;
    CsResolved *type;
} Binding;
static StrView parameter(const void *data, size_t i) {
    const Binding *b = data;
    return str_view(&b->type->source->row->type_parameters.items[i]);
}
static void bind_parameter(void *data, StrView name, size_t i) {
    Binding *b = data;
    const CsLspTypeName *arg = &b->type->name->args.items[i];
    if (!b->type->bcl || !empty_name(arg)) bind_arg(b->a, b->type, name, arg);
}
static CsResolved resolved(CsAnalysis *a, const CsLspTypeName *name, const CsTypeEntry *source, size_t index) {
    CsResolved t = {.name = name, .source = source};
    if (source)
        t.full = source->full;
    else if (index != SV_NPOS) {
        size_t count;
        t.bcl = &CsBclTypes(&count)[index];
        t.full = cs_bcl_normalized_type_name(index);
    } else {
        if (name) t.full = str_view(&name->name);
        return t;
    }
    Binding b = {a, &t};
    cs_lsp_bind_type_arguments(t.bcl ? t.bcl->name : NULL, source ? source->row->type_parameters.len : 0,
                               name->args.len, &b, parameter, bind_parameter);
    return t;
}
static CsLspSourceTypeCandidate candidate(const void *data, size_t layer, size_t i) {
    const CsAnalysis *a = data;
    const CsTypeEntry *entry = &a->layers[layer]->types.items[i];
    const CsLspSourceTypeRow *r = entry->row;
    return (CsLspSourceTypeCandidate){str_view(&r->name), str_view(&r->namespace_name), str_view(&r->owner),
                                      r->type_parameters.len, entry};
}
static CsResolved resolve(CsAnalysis *a, const CsLspTypeName *name, CsScope scope) {
    if (!name) return (CsResolved){0};
    if (name->ranks.len) {
        size_t index = cs_bcl_type_by_full_name(SV_LIT("System.Array"));
        CsResolved t = resolved(a, name, NULL, index);
        if (t.bcl) bind_arg(a, &t, SV_LIT("T"), element(a, name));
        return t;
    }
    const CsLspTypeName *ref = name;
    if (name->tuple.len) {
        CsLspTypeName *vt = new_name(a);
        cs_lsp_tuple_metadata_name(name->tuple.len, &vt->name);
        CsLspTypeName *tuple = borrow(a, vt);
        tuple->args.items = name->tuple.items;
        tuple->args.len = name->tuple.len;
        ref = tuple;
    } else if (name->nullable) {
        CsLspTypeName *plain = borrow(a, name);
        plain->nullable = false;
        ref = plain;
        if (cs_lsp_supports_nullable_value(cs_lsp_keyword_type_full_name(str_view(&name->name)))) {
            CsLspTypeName *wrapper = borrow(a, simple(a, SV_LIT("System.Nullable`1")));
            wrapper->args.items = plain;
            wrapper->args.len = 1;
            ref = wrapper;
        }
    }
    CsLspTypeMatch m =
        cs_lsp_resolve_indexed_type(str_view(&ref->name), scope.ns, scope.imports, scope.import_count, scope.owners,
                                    scope.owner_count, a, a->count, cs_layer_at, candidate);
    CsResolved result = resolved(a, ref, m.source_type, m.bcl_type);
    if (ref->args.items != name->args.items || !known(result)) result.name = name;
    return result;
}
CsResolved cs_resolve_text(CsAnalysis *a, StrView text, const CsPositionedNode *node) {
    return resolve(a, cs_read_type(a, text), cs_scope_at(a, node));
}
CsResolved cs_declared_type(CsAnalysis *a, const CsPositionedNode *node) {
    if (!node) return (CsResolved){0};
    StrView text = node_text(a, node);
    return sv_eq_cstr(text, "var") ? (CsResolved){0} : cs_resolve_text(a, text, node);
}

typedef ARRAY(CsResolved) Types;
typedef struct {
    CsAnalysis *a;
    Types queue;
    bool (*visit)(void *, CsResolved, bool);
    void *context;
} Walk;
typedef struct {
    Walk *walk;
    const CsArgument *args;
} BaseRun;
static void add_bcl_base(void *data, StrView text) {
    BaseRun *run = data;
    CsAnalysis *a = run->walk->a;
    const CsLspTypeName *name = substitute(a, text, run->args);
    size_t index = cs_bcl_type_by_full_name(str_view(&name->name));
    if (index != SV_NPOS) {
        CsResolved t = resolved(a, name, NULL, index);
        arena_push(&a->arena, &run->walk->queue, t);
    }
}
static size_t expand(void *data, size_t i) {
    Walk *w = data;
    CsAnalysis *a = w->a;
    CsResolved t = w->queue.items[i];
    if (t.bcl) {
        BaseRun run = {w, t.args};
        cs_lsp_bcl_bases(type_kind(t), sv_from_cstr(t.bcl->base), sv_from_cstr(t.bcl->interfaces), is_array(t),
                         add_bcl_base, &run);
    } else if (t.source) {
        const CsLspSourceTypeRow *r = t.source->row;
        StrView imports[] = {SV_LIT("System"), SV_LIT("System.Collections.Generic")};
        StrView owners[] = {str_view(&r->owner), str_view(&r->name)};
        CsScope scope = {str_view(&r->namespace_name), imports, owners + (r->owner.len ? 0 : 1), 2,
                         r->owner.len ? 2u : 1u};
        bool has_class = false;
        for (size_t j = 0; j < r->bases.len; j++) {
            CsResolved base = resolve(a, substitute(a, str_view(&r->bases.items[j]), t.args), scope);
            if (!known(base)) continue;
            if (!sv_eq_cstr(type_kind(base), "interface")) has_class = true;
            arena_push(&a->arena, &w->queue, base);
        }
        const char *fallback = cs_lsp_source_fallback_base(type_kind(t), has_class);
        if (fallback) {
            StrView name = sv_from_cstr(fallback);
            size_t index = cs_bcl_type_by_full_name(name);
            if (index != SV_NPOS) {
                CsResolved base = resolved(a, simple(a, name), NULL, index);
                arena_push(&a->arena, &w->queue, base);
            }
        }
    }
    return w->queue.len;
}
static void walk_name(const void *data, size_t i, Str *out) {
    const Walk *w = data;
    str_append(out, w->queue.items[i].full);
}
static bool walk_visit(void *data, size_t i) {
    Walk *w = data;
    return w->visit(w->context, w->queue.items[i], i != 0);
}
static bool walk_bases(CsAnalysis *a, CsResolved t, bool inherited, bool (*visit)(void *, CsResolved, bool),
                       void *context) {
    Walk w = {.a = a, .visit = visit, .context = context};
    arena_push(&a->arena, &w.queue, t);
    const CsLspTypeWalkOps ops = {walk_name, walk_visit, expand};
    return cs_lsp_walk_type_bases(&ops, &w, inherited);
}
static const char *bcl_kind(uint8_t kind) {
    switch (kind) {
        case kCsBclMethod: return "method";
        case kCsBclConstructor: return "constructor";
        case kCsBclProperty: return "property";
        case kCsBclField: return "field";
        case kCsBclEvent: return "event";
        case kCsBclEnumMember: return "enum member";
        case kCsBclIndexer: return "indexer";
        default: return "method";
    }
}
typedef struct {
    CsAnalysis *a;
    CsResolved owner;
    CsMembers out;
    CsLspMemberSearch *search;
} Search;
static const CsLspSourceTables *search_layer(const void *data, size_t i) {
    const Search *s = data;
    return cs_layer_at(s->a, i);
}
static CsLspSourceMemberView member_view(const void *data, size_t layer, size_t i) {
    const Search *s = data;
    const CsLspSourceMemberRow *r = s->a->layers[layer]->members.items[i].row;
    return (CsLspSourceMemberView){str_view(&r->name), sv_from_cstr(r->kind), str_view(&r->signature)};
}
static CsMember member_at(CsAnalysis *a, CsResolved owner, size_t layer, size_t i) {
    CsMember m = {0};
    if (layer == SV_NPOS) {
        size_t count;
        const CsBclMember *r = &CsBclMembers(&count)[i];
        m.bcl = r;
        m.name = sv_from_cstr(r->name);
        m.kind = sv_from_cstr(r->kind == kCsBclField && (r->flags & kCsBclConst) ? "const" : bcl_kind(r->kind));
        m.type = substitute(a, sv_from_cstr(r->type), owner.args);
        m.signature = sv_from_cstr(r->signature);
        m.params = sv_from_cstr(r->params);
        m.doc = sv_from_cstr(r->doc);
        m.is_static = (r->flags & kCsBclStatic) != 0;
        m.is_extension = (r->flags & kCsBclExtension) != 0;
    } else {
        m.source = &a->layers[layer]->members.items[i];
        const CsLspSourceMemberRow *r = m.source->row;
        m.name = str_view(&r->name);
        m.kind = sv_from_cstr(r->kind);
        m.type = substitute(a, str_view(&r->type), owner.args);
        m.signature = str_view(&r->signature);
        m.params = str_view(&r->parameters);
        m.doc = str_view(&r->documentation);
        m.is_static = r->is_static;
        m.is_extension = r->is_extension;
    }
    return m;
}
static void emit_member(void *data, size_t layer, size_t i) {
    Search *s = data;
    CsMember m = member_at(s->a, s->owner, layer, i);
    arena_push(&s->a->arena, &s->out, m);
}
static bool search_type(void *data, CsResolved t, bool inherited) {
    Search *s = data;
    s->owner = t;
    static const CsLspMemberSearchOps ops = {search_layer, member_view, emit_member};
    if (known(t))
        cs_lsp_member_search_type(s->search, t.bcl ? sv_from_cstr(t.bcl->name) : t.full, t.bcl != NULL, inherited,
                                  s->a->count, &ops, s);
    return false;
}
CsMembers cs_members(CsAnalysis *a, CsResolved t, StrView name, bool inherited) {
    Search s = {.a = a, .search = cs_lsp_member_search_create(name)};
    walk_bases(a, t, inherited, search_type, &s);
    cs_lsp_member_search_free(s.search);
    return s.out;
}
typedef struct {
    CsAnalysis *a;
    CsResolved current, owner;
    const CsLspTypeName *receiver;
} Match;
static StrView match_parameter(const void *data, size_t i) {
    const Match *m = data;
    return str_view(&m->current.source->row->type_parameters.items[i]);
}
static void match_bind(void *data, StrView source, StrView target) {
    Match *m = data;
    const CsLspTypeName *arg = lookup(m->current.args, source);
    if (!empty_name(arg)) bind_arg(m->a, &m->owner, target, arg);
}
static bool match_base(void *data, CsResolved t, bool inherited) {
    (void)inherited;
    Match *m = data;
    m->current = t;
    return cs_lsp_extension_match_base(m->receiver, t.full, t.bcl ? t.bcl->name : NULL,
                                       t.source ? t.source->row->type_parameters.len : 0, m, match_parameter,
                                       match_bind);
}
static bool matches(Match *m, CsResolved t, StrView signature, StrView method) {
    CsLspExtensionMatch action = cs_lsp_extension_match_kind(m->receiver, signature, method, is_array(t));
    switch (action) {
        case CS_LSP_EXTENSION_NO_MATCH: return false;
        case CS_LSP_EXTENSION_ARRAY: return true;
        case CS_LSP_EXTENSION_BIND_RECEIVER:
        case CS_LSP_EXTENSION_BIND_ELEMENT:
            bind_arg(m->a, &m->owner, cs_lsp_keyword_type_full_name(str_view(&m->receiver->name)),
                     action == CS_LSP_EXTENSION_BIND_ELEMENT ? element(m->a, t.name) : t.name);
            return true;
        case CS_LSP_EXTENSION_SEARCH_BASES: return walk_bases(m->a, t, true, match_base, m);
    }
    return false;
}
static void extension_source(const void *data, size_t layer, size_t i, StrView *name, StrView *params) {
    const Search *s = data;
    const CsLspSourceMemberRow *r = s->a->layers[layer]->members.items[i].row;
    *name = str_view(&r->name);
    *params = str_view(&r->parameters);
}
static void emit_extension(void *data, size_t layer, size_t i, StrView receiver) {
    Search *s = data;
    StrView sig, name;
    if (layer == SV_NPOS) {
        size_t count;
        const CsBclMember *r = &CsBclMembers(&count)[i];
        sig = sv_from_cstr(r->signature);
        name = sv_from_cstr(r->name);
    } else {
        CsLspSourceMemberView r = member_view(s, layer, i);
        sig = r.signature;
        name = r.name;
    }
    CsLspTypeName type = {0};
    cs_lsp_parse_type_name(receiver, &type);
    Match m = {.a = s->a, .receiver = &type};
    if (matches(&m, s->owner, sig, name)) {
        CsMember item = member_at(s->a, m.owner, layer, i);
        arena_push(&s->a->arena, &s->out, item);
    }
    cs_lsp_free_type_name(&type);
}
CsMembers cs_accessible(CsAnalysis *a, CsResolved t, StrView name, const CsPositionedNode *node) {
    if (!known(t)) return (CsMembers){0};
    CsMembers members = cs_members(a, t, name, true);
    size_t kept = 0;
    for (size_t i = 0; i < members.len; i++) {
        CsMember m = members.items[i];
        if (cs_lsp_member_accessible(m.kind, m.is_static, t.is_static, m.bcl && (m.bcl->flags & kCsBclProtected), node))
            members.items[kept++] = m;
    }
    members.len = kept;
    if (t.is_static) return members;
    CsScope scope = cs_scope_at(a, node);
    Search s = {.a = a, .owner = t, .out = members};
    static const CsLspExtensionSearchOps ops = {search_layer, extension_source, emit_extension};
    cs_lsp_extension_candidates(name, scope.imports, scope.import_count, a->count, &ops, &s);
    return s.out;
}
static CsResolved enclosing_at(CsAnalysis *a, CsScope scope, size_t i) {
    scope.owner_count = i;
    return resolve(a, simple(a, scope.owners[i]), scope);
}
typedef struct {
    CsAnalysis *a;
    CsScope scope;
    StrView name;
    CsMembers out;
} Enclosing;
static bool try_enclosing(void *data, size_t i) {
    Enclosing *e = data;
    CsResolved t = enclosing_at(e->a, e->scope, i);
    if (known(t)) e->out = cs_members(e->a, t, e->name, true);
    return e->out.len > 0;
}
CsMembers cs_enclosing(CsAnalysis *a, const CsPositionedNode *node, StrView name) {
    Enclosing e = {.a = a, .scope = cs_scope_at(a, node), .name = name};
    if (e.scope.owner_count) {
        cs_lsp_find_enclosing(e.scope.owner_count, &e, try_enclosing);
        return e.out;
    }
    for (size_t l = 0; l < a->count; l++) {
        CsLspSourceMatches rows = cs_lsp_source_find_members(a->layers[l]->tables, SV_LIT("Program"));
        for (size_t j = 0; j < rows.length; j++) {
            size_t i = rows.items[j];
            if (name.len && !sv_eq(name, str_view(&a->layers[l]->members.items[i].row->name))) continue;
            CsMember m = member_at(a, (CsResolved){0}, l, i);
            m.is_static = false;
            m.is_extension = false;
            arena_push(&a->arena, &e.out, m);
        }
    }
    return e.out;
}

typedef struct {
    CsAnalysis *a;
    const CsPositionedNode *node;
    CsResolved value;
} Collection;
static bool collection_element(void *data, CsResolved t, bool inherited) {
    (void)inherited;
    Collection *c = data;
    const char *key = cs_lsp_foreach_type_parameter(t.full);
    if (!key) return false;
    const CsLspTypeName *arg = lookup(t.args, sv_from_cstr(key));
    if (!arg) return false;
    c->value = resolve(c->a, arg, cs_scope_at(c->a, c->node));
    return true;
}
CsResolved cs_local_type(CsAnalysis *a, int symbol, int depth) {
    if (symbol < 0 || depth > 12) return (CsResolved){0};
    CsLspBindingDecl decl = cs_lsp_binding_at(a->bindings, (size_t)symbol).declaration;
    switch (cs_lsp_classify_local(&decl, cs_source_text(&a->tree))) {
        case CS_LSP_LOCAL_INFER_DECLARED: return cs_declared_type(a, decl.type);
        case CS_LSP_LOCAL_INFER_INITIALIZER: return cs_infer_type(a, decl.initializer, depth + 1);
        case CS_LSP_LOCAL_INFER_EXCEPTION: return cs_resolve_text(a, SV_LIT("System.Exception"), decl.declaration);
        case CS_LSP_LOCAL_INFER_COLLECTION: {
            CsResolved t = cs_infer_type(a, decl.initializer, depth + 1);
            if (is_array(t)) return cs_resolve_text(a, cs_display_type(a, element(a, t.name)), decl.initializer);
            Collection c = {.a = a, .node = decl.initializer};
            if (known(t)) walk_bases(a, t, true, collection_element, &c);
            return c.value;
        }
        case CS_LSP_LOCAL_INFER_UNKNOWN: break;
    }
    return (CsResolved){0};
}

typedef struct {
    CsAnalysis *a;
    const CsPositionedNode *node;
    CsResolved values[2];
    CsMembers members;
} Evaluation;
static void infer(void *data, const CsPositionedNode *node, int depth, size_t slot) {
    Evaluation *e = data;
    e->values[slot] = cs_infer_type(e->a, node, depth);
}
static void declared(void *data, const CsPositionedNode *node) {
    Evaluation *e = data;
    e->values[0] = cs_declared_type(e->a, node);
}
static void local(void *data, int symbol, int depth) {
    Evaluation *e = data;
    e->values[0] = cs_local_type(e->a, symbol, depth);
}
static void infer_text(void *data, StrView text, bool expression) {
    Evaluation *e = data;
    e->values[0] = cs_resolve_text(e->a, expression ? node_text(e->a, e->node) : text, e->node);
}
static void enclosing_type(void *data, bool base) {
    Evaluation *e = data;
    CsScope scope = cs_scope_at(e->a, e->node);
    if (!scope.owner_count) return;
    CsResolved t = enclosing_at(e->a, scope, scope.owner_count - 1);
    if (base && known(t)) {
        Walk w = {.a = e->a};
        arena_push(&e->a->arena, &w.queue, t);
        expand(&w, 0);
        for (size_t i = 1; i < w.queue.len; i++) {
            CsResolved b = w.queue.items[i];
            if (!sv_eq_cstr(type_kind(b), "interface")) {
                t = b;
                break;
            }
        }
    }
    e->values[0] = t;
}
static CsLspInferenceValue value_at(const void *data, size_t slot) {
    const Evaluation *e = data;
    CsResolved t = e->values[slot];
    return (CsLspInferenceValue){known(t), t.is_static, is_array(t), t.ns};
}
static void full_name(const void *data, size_t slot, Str *out) {
    const Evaluation *e = data;
    str_append(out, e->values[slot].full);
}
static void set_static(void *data) {
    Evaluation *e = data;
    e->values[0].is_static = true;
}
bool cs_namespace_exists(const CsAnalysis *a, StrView name) {
    if (cs_bcl_namespace_exists(name)) return true;
    for (size_t i = 0; i < a->count; i++)
        if (cs_lsp_source_has_namespace(a->layers[i]->tables, name)) return true;
    return false;
}
static bool is_namespace(const void *data, StrView name) {
    const Evaluation *e = data;
    return cs_namespace_exists(e->a, name);
}
static void set_namespace(void *data, StrView name) {
    Evaluation *e = data;
    e->values[0] = (CsResolved){.ns = keep(e->a, name)};
}
static void eval_type(Evaluation *e, const CsLspTypeName *t) {
    e->values[0] = resolve(e->a, t, cs_scope_at(e->a, e->node));
}
static bool eval_arg(void *data, size_t slot, const char *key) {
    Evaluation *e = data;
    const CsLspTypeName *arg = lookup(e->values[slot].args, sv_from_cstr(key));
    if (!arg) return false;
    eval_type(e, arg);
    return true;
}
static void eval_element(void *data) {
    Evaluation *e = data;
    eval_type(e, element(e->a, e->values[1].name));
}
static size_t eval_members(void *data, CsLspInferenceMembers mode, StrView name) {
    Evaluation *e = data;
    switch (mode) {
        case CS_LSP_INFER_ENCLOSING_MEMBERS: e->members = cs_enclosing(e->a, e->node, name); break;
        case CS_LSP_INFER_ACCESSIBLE_MEMBERS: e->members = cs_accessible(e->a, e->values[1], name, e->node); break;
        case CS_LSP_INFER_ALL_MEMBERS: e->members = cs_members(e->a, e->values[1], SV_LIT(""), true); break;
    }
    return e->members.len;
}
static CsLspMethodCandidate eval_member(const void *data, size_t i) {
    const Evaluation *e = data;
    const CsMember *m = &e->members.items[i];
    return (CsLspMethodCandidate){m->kind, m->params, m->is_extension};
}
static void eval_result(void *data, size_t i) {
    Evaluation *e = data;
    eval_type(e, e->members.items[i].type);
}
CsResolved cs_infer_type(CsAnalysis *a, const CsPositionedNode *node, int depth) {
    Evaluation e = {.a = a, .node = node};
    static const CsLspExpressionOps ops = {infer,    declared,     local,        infer_text,   enclosing_type,
                                           value_at, full_name,    set_static,   is_namespace, set_namespace,
                                           eval_arg, eval_element, eval_members, eval_member,  eval_result};
    size_t selected = cs_lsp_infer_expression(node, depth, a->bindings, &ops, &e);
    return selected == SV_NPOS ? (CsResolved){0} : e.values[selected];
}
