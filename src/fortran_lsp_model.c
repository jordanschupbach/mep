#include "fortran_lsp_model.h"

typedef struct Declaration {
    const FortranDeclarationModel *model;
    const FortranParsedStatement *stmt;
    int index, scope;
} Declaration;

static FortranModelScope *scope_at(const Declaration *decl, int scope) {
    return &decl->model->scopes->records.items[scope];
}

static FortranModelSymbol *symbol_at(const Declaration *decl, int symbol) {
    return &decl->model->symbols->items[symbol];
}

static const FortranConstruct *construct_at(const Declaration *decl, int id) {
    return &decl->model->source->constructs.items[id];
}

static FortranSpecialEntity entity_view(const FortranParsedEntity *entity) {
    return (FortranSpecialEntity){str_view(&entity->name), str_view(&entity->spelling),
                                  entity->pos, entity->end, entity->array};
}

static FortranSpecialEntity entity(void *ctx, size_t index) {
    return entity_view(&((Declaration *)ctx)->stmt->entities.items[index]);
}

static int add_symbol(void *ctx, int scope, const FortranSpecialEntity *e, FortranSymbolKind kind, bool placeholder) {
    const Declaration *decl = ctx;
    FortranDeclarationSite site = fortran_declaration_site(e->name, e->spelling, kind, e->pos, e->end,
                                                           decl->index, placeholder);
    return fortran_model_add_named_symbol(decl->model->symbols, &scope_at(decl, scope)->names, scope, e->name, site);
}

static int add_unit_symbol(void *ctx, int scope, const FortranSpecialEntity *e, FortranSymbolKind kind) {
    return add_symbol(ctx, scope, e, kind, false);
}

static int add_type_symbol(void *ctx, const FortranSpecialEntity *e, FortranSymbolKind kind) {
    return add_unit_symbol(ctx, ((Declaration *)ctx)->scope, e, kind);
}

static int scope_of_construct(void *ctx, int construct) {
    const FortranModelScopes *scopes = ((Declaration *)ctx)->model->scopes;
    return construct >= 0 && (size_t)construct < scopes->by_construct.len ? scopes->by_construct.items[construct] : -1;
}

static int construct_parent(void *ctx, int construct) { return construct_at(ctx, construct)->parent; }
static FortranStmtKind construct_kind(void *ctx, int construct) { return construct_at(ctx, construct)->kind; }

static FortranSpecialEntity dummy(void *ctx, size_t index) {
    return entity_view(&((Declaration *)ctx)->stmt->dummies.items[index]);
}

static void set_unit(void *ctx, int symbol, int own, StrView type, StrView prefix, StrView result,
                     bool has_result, bool module_procedure) {
    FortranModelSymbol *s = symbol_at(ctx, symbol);
    s->unit = own;
    str_set(&s->type, type);
    str_set(&s->prefix, prefix);
    if (has_result) str_set(&s->result, result);
    if (module_procedure) str_set(&s->detail, SV_LIT("module procedure"));
}

static void add_dummy(void *ctx, int symbol, StrView name) {
    fortran_symbol_dummy(&symbol_at(ctx, symbol)->lists, name);
}

static void add_specific(void *ctx, int scope, int construct, StrView name) {
    const Declaration *decl = ctx;
    if (construct <= 0) return;
    int opening = construct_at(decl, construct)->open;
    const FortranParsedStatement *stmt = &decl->model->source->statements.items[opening].parsed;
    if (!stmt->unit_name.len || stmt->generic_spec) return;
    int id = fortran_name_index_get(&scope_at(decl, scope)->names, str_view(&stmt->unit_name));
    if (id >= 0) fortran_symbol_specific(&symbol_at(decl, id)->lists, name, true);
}

static void set_dummy_result(void *ctx, int symbol, int stmt, bool result, StrView type) {
    FortranModelSymbol *s = symbol_at(ctx, symbol);
    if (s->stmt == stmt) s->stmt = -1;
    if (result) {
        str_set(&s->type, type);
        if (type.len) s->declared = true;
    }
}

static StrView ref_name(void *ctx, size_t index) {
    return str_view(&((Declaration *)ctx)->stmt->references.refs.items[index].name);
}

static void attribute(void *ctx, int id, FortranStmtKind stmt, StrView word, bool array) {
    FortranModelSymbol *s = symbol_at(ctx, id);
    FortranDeclaredSymbol state = fortran_model_declaration(s);
    fortran_declare_attribute(&state, stmt, word, array);
    fortran_model_set_declaration(s, state);
}

static void default_private(void *ctx, int scope, bool value) { scope_at(ctx, scope)->default_private = value; }

static void parameter(void *ctx, int id, bool enumerator) {
    FortranModelSymbol *symbol = symbol_at(ctx, id);
    if (enumerator) {
        str_set(&symbol->type, SV_LIT("integer (enumerator)"));
        symbol->declared = true;
    } else {
        symbol->kind = FORTRAN_SYMBOL_PARAMETER;
    }
}

static void statement_function(void *ctx, int id) {
    str_set(&symbol_at(ctx, id)->detail, SV_LIT("statement function"));
}

static void equivalence(void *ctx, int scope, StrView name) {
    int id = fortran_name_index_get(&scope_at(ctx, scope)->names, name);
    if (id >= 0) symbol_at(ctx, id)->equivalenced = true;
}

static int lookup_name(void *ctx, StrView name) {
    Declaration *decl = ctx;
    return fortran_name_index_get(&scope_at(decl, decl->scope)->names, name);
}
static FortranSymbolKind symbol_kind(void *ctx, int id) { return symbol_at(ctx, id)->kind; }
static FortranRefContext ref_info(void *ctx, size_t index, StrView *name) {
    const FortranParsedRef *ref = &((Declaration *)ctx)->stmt->references.refs.items[index];
    *name = str_view(&ref->name);
    return ref->context;
}
static StrView entity_name(void *ctx, size_t index) { return entity(ctx, index).name; }

static StrView source_line(void *ctx, int row) {
    const StrList *lines = ((Declaration *)ctx)->model->lines;
    return row >= 0 && (size_t)row < lines->len ? str_view(&lines->items[row]) : (StrView){0};
}

static void type_symbol(void *ctx, int id, const FortranSpecialEntity *e, int stmt, bool constructor,
                        StrView extends, bool abstract) {
    Declaration *decl = ctx;
    FortranModelSymbol *s = symbol_at(decl, id);
    if (constructor) {
        s->kind = FORTRAN_SYMBOL_TYPE;
        s->constructor = true;
        str_set(&s->spelling, e->spelling);
        s->line = e->pos.line;
        s->col = e->pos.col;
        s->end_col = e->end.col;
        s->stmt = stmt;
    }
    if (extends.ptr) str_set(&s->extends, extends);
    if (abstract) str_set(&s->detail, SV_LIT("abstract"));
    FortranNameIndex *types = &decl->model->scopes->types;
    if (fortran_name_index_get(types, e->name) < 0) fortran_name_index_put(types, e->name, id);
}

static void constructor(void *ctx, int id) { symbol_at(ctx, id)->constructor = true; }

static FortranModelSymbol *append_member(const Declaration *decl, int owner, const FortranSpecialEntity *e,
                                        FortranSymbolKind kind, int stmt) {
    int id = (int)decl->model->symbols->len;
    FortranModelSymbol *s = fortran_model_symbol_append(decl->model->symbols);
    s->name = str_from(e->name);
    s->spelling = str_from(e->spelling);
    s->kind = kind;
    s->line = e->pos.line;
    s->col = e->pos.col;
    s->end_col = e->end.col;
    s->stmt = stmt;
    s->owner = owner;
    fortran_lsp_add_component(decl->model->indexes, owner, id);
    return s;
}

static int generic_binding(void *ctx, int owner, const FortranSpecialEntity *e, int stmt) {
    Declaration *decl = ctx;
    int id = (int)decl->model->symbols->len;
    FortranModelSymbol *s = append_member(decl, owner, e, FORTRAN_SYMBOL_BINDING, stmt);
    s->detail = str_from_cstr("generic binding");
    return id;
}

static void binding_specific(void *ctx, int id, StrView name) {
    fortran_symbol_specific(&symbol_at(ctx, id)->lists, name, false);
}

static bool known_local(void *ctx, StrView module) {
    return fortran_name_index_get(&((Declaration *)ctx)->model->scopes->modules, module) >= 0;
}

static void opaque_use(void *ctx) {
    Declaration *decl = ctx;
    scope_at(decl, decl->scope)->opaque_use = true;
}

static void import_module(void *ctx, StrView name) {
    const FortranDeclarationModel *model = ((Declaration *)ctx)->model;
    model->import_module(model->ctx, name);
}

static FortranUseEntity use_entity(void *ctx, size_t index) {
    const FortranParsedEntity *e = &((Declaration *)ctx)->stmt->entities.items[index];
    return (FortranUseEntity){entity_view(e), str_view(&e->rename)};
}

static void use_alias(void *ctx, const FortranSpecialEntity *e, StrView from) {
    Declaration *decl = ctx;
    int id = add_unit_symbol(ctx, decl->scope, e, FORTRAN_SYMBOL_USE);
    str_set(&symbol_at(ctx, id)->from, from);
}

static FortranDeclaredSymbol declaration_state(void *ctx, int id) {
    return fortran_model_declaration(symbol_at(ctx, id));
}

static void typed_symbol(void *ctx, int id, const FortranDeclaredSymbol *state, StrView type) {
    FortranModelSymbol *symbol = symbol_at(ctx, id);
    fortran_model_set_declaration(symbol, *state);
    str_set(&symbol->type, type);
}

static void component(void *ctx, int owner, const FortranSpecialEntity *e, FortranSymbolKind kind,
                      StrView type, uint32_t attrs, int stmt, FortranBindingDetails binding) {
    FortranModelSymbol *s = append_member(ctx, owner, e, kind, stmt);
    s->type = str_from(type);
    s->attrs = attrs;
    s->array = e->array;
    s->declared = true;
    s->pass = str_from(binding.pass);
    s->target = str_from(binding.target);
    if (binding.deferred) s->detail = str_from_cstr("deferred");
}

static FortranExprToken get_token(const void *ctx, size_t index) {
    return ((const FortranStatementTokens *)ctx)->items[index];
}

void fortran_model_declare(const FortranDeclarationModel *model, int index, int scope) {
    const FortranParsedSourceStmt *record = &model->source->statements.items[index];
    const FortranParsedStatement *s = &record->parsed;
    Declaration context = {model, s, index, scope};
    FortranModelScope *sc = scope_at(&context, scope);
    int construct_id = record->construct;
    const FortranConstruct *in = construct_id > 0 ? construct_at(&context, construct_id) : NULL;
    FortranStmtKind container = in ? in->kind : FORTRAN_STMT_Unknown;
    const FortranSpecialEntity name = {str_view(&s->unit_name), str_view(&s->unit_spelling), s->unit_pos, s->unit_end, false};
    if (in && fortran_stmt_is_unit(s->kind)) {
        const FortranUnitDeclaration unit = {
            s->kind, index, scope, sc->parent, in->open, in->parent, sc->is_interface_body, name,
            str_view(&s->unit_type), str_view(&s->unit_prefix), str_view(&s->unit_result), s->dummies.len, s->entities.len,
        };
        const FortranUnitDeclarationSink sink = {&context, scope_of_construct, construct_parent, construct_kind,
            dummy, entity, add_unit_symbol, set_unit, add_dummy, add_specific, set_dummy_result};
        if (fortran_declare_unit(&unit, &sink)) return;
    }

    const FortranExprTokens tokens = {&s->tokens, s->tokens.len, get_token};
    const FortranSpecialDeclaration special = {
        s->kind, container, scope, sc->parent, s->first, s->entities.len, s->references.refs.len,
        name.name, name.spelling, str_view(&s->group), name.pos, name.end, tokens,
    };
    const FortranSpecialSink special_sink = {&context, entity, ref_name, add_symbol, attribute, default_private,
                                             parameter, statement_function, add_dummy, equivalence};
    if (fortran_declare_special(&special, &special_sink)) return;

    StrView parent_type = SV_LIT("");
    if (container == FORTRAN_STMT_DerivedType)
        parent_type = str_view(&model->source->statements.items[in->open].parsed.unit_name);
    if (s->kind == FORTRAN_STMT_DerivedType || s->kind == FORTRAN_STMT_Interface ||
        s->kind == FORTRAN_STMT_ModuleProcedureList || s->kind == FORTRAN_STMT_Generic) {
        const FortranTypeDeclaration type = {
            s->kind, container, index, scope, construct_id, name, parent_type, s->abstract, s->generic_spec,
            s->entities.len, s->references.refs.len,
        };
        const FortranTypeDeclarationSink sink = {&context, add_type_symbol, lookup_name, symbol_kind, ref_info,
            entity_name, source_line, type_symbol, constructor, add_specific, generic_binding, binding_specific};
        if (fortran_declare_type(&type, &sink)) return;
    }

    switch (s->kind) {
    case FORTRAN_STMT_Use: {
        const FortranUseDeclarationOps ops = {known_local, opaque_use, import_module, use_entity, use_alias};
        fortran_use_declaration(&sc->uses, str_view(&s->group), s->use_only, s->use_intrinsic,
                                s->entities.len, &ops, &context);
        break;
    }
    case FORTRAN_STMT_Implicit:
        if (s->implicit_none) sc->implicit_none = true;
        else sc->has_implicit = true;
        break;
    case FORTRAN_STMT_TypeDecl:
    case FORTRAN_STMT_Procedure: {
        const FortranTypedDeclaration typed = {s->kind, container, index, scope, construct_id, in ? in->contains : -1,
                                               str_view(&s->type), parent_type, s->attrs, s->first, s->entities.len, tokens};
        const FortranTypedSink sink = {&context, entity, lookup_name, add_specific, add_symbol,
                                       declaration_state, typed_symbol, component};
        fortran_declare_entities(&typed, &sink);
        break;
    }
    default: break;
    }
}

static FortranResolveScope resolve_scope(void *ctx, int index) {
    const FortranDeclarationModel *model = ctx;
    const FortranModelScope *scope = &model->scopes->records.items[index];
    StrView parent = {0};
    if (scope->kind == FORTRAN_STMT_Submodule && scope->construct > 0) {
        int open = model->source->constructs.items[scope->construct].open;
        parent = str_view(&model->source->statements.items[open].parsed.unit_parent);
    }
    return (FortranResolveScope){scope->parent, scope->uses.len, parent};
}

static StrView resolve_use(void *ctx, int scope, size_t index) {
    const FortranDeclarationModel *model = ctx;
    return str_view(&model->scopes->records.items[scope].uses.items[index].module);
}
static int resolve_name(void *ctx, int scope, StrView name) {
    const FortranDeclarationModel *model = ctx;
    return fortran_name_index_get(&model->scopes->records.items[scope].names, name);
}
static int resolve_module(void *ctx, StrView name) {
    const FortranDeclarationModel *model = ctx;
    return fortran_name_index_get(&model->scopes->modules, name);
}
static int resolve_type(void *ctx, StrView name) {
    const FortranDeclarationModel *model = ctx;
    return fortran_name_index_get(&model->scopes->types, name);
}
static FortranResolveSymbol resolve_symbol(void *ctx, int index) {
    const FortranModelSymbol *s = &((const FortranDeclarationModel *)ctx)->symbols->items[index];
    return (FortranResolveSymbol){str_view(&s->name), str_view(&s->type), str_view(&s->from),
                                  s->scope, s->kind == FORTRAN_SYMBOL_USE};
}
static FortranResolveComponents resolve_components(void *ctx, int type) {
    return fortran_lsp_components(((const FortranDeclarationModel *)ctx)->indexes, type);
}
static FortranResolveStmt resolve_statement(void *ctx, size_t index) {
    const FortranDeclarationModel *model = ctx;
    return (FortranResolveStmt){
        model->scopes->by_statement.items[index], model->source->statements.items[index].parsed.references.refs.len,
    };
}
static FortranResolveRef resolve_reference(void *ctx, size_t statement, size_t index) {
    const FortranDeclarationModel *model = ctx;
    const FortranParsedStatement *s = &model->source->statements.items[statement].parsed;
    const FortranParsedRef *r = &s->references.refs.items[index];
    return (FortranResolveRef){str_view(&r->name), r->pos, r->end, r->context, r->base};
}
static void emit_reference(void *ctx, int statement, const FortranResolveRef *ref, int symbol) {
    fortran_lsp_add_reference(((const FortranDeclarationModel *)ctx)->indexes, statement, ref, symbol);
}

void fortran_model_resolve(const FortranDeclarationModel *model) {
    FortranDeclarationModel view = *model;
    const FortranResolveSource source = {
        &view, model->source->statements.len, resolve_scope, resolve_use, resolve_name, resolve_module, resolve_type,
        resolve_symbol, resolve_components, resolve_statement, resolve_reference, emit_reference,
    };
    fortran_resolve_refs(&source);
}

static FortranLintDiag lint_diagnostic(const void *ctx, size_t index) {
    const FortranDeclarationModel *model = ctx;
    const FortranParsedSourceDiag *d = &model->source->diagnostics.items[index];
    return (FortranLintDiag){d->pos, d->end, d->severity, sv_from_cstr(d->code), str_view(&d->message), false};
}
static FortranLintStmt lint_statement(const void *ctx, int index) {
    const FortranDeclarationModel *model = ctx;
    const FortranParsedSourceStmt *s = &model->source->statements.items[index];
    return (FortranLintStmt){s->parsed.kind, str_view(&s->label), model->scopes->by_statement.items[index],
                             s->parsed.references.labels.len};
}
static FortranLintScope lint_scope(const void *ctx, int index) {
    const FortranModelScope *s = &((const FortranDeclarationModel *)ctx)->scopes->records.items[index];
    return (FortranLintScope){s->kind, s->parent, s->implicit_none, s->opaque_use, s->uses.len != 0, s->is_interface_body};
}
static FortranLintRef lint_reference(const void *ctx, size_t index) {
    return ((const FortranDeclarationModel *)ctx)->indexes->references.items[index];
}
static FortranLintSymbol lint_symbol(const void *ctx, size_t index) {
    const FortranModelSymbol *s = &((const FortranDeclarationModel *)ctx)->symbols->items[index];
    return (FortranLintSymbol){str_view(&s->name), s->line, s->col, s->end_col, s->scope, s->attrs,
                               s->kind == FORTRAN_SYMBOL_VARIABLE, s->in_common, s->equivalenced, s->declared};
}
static StrView lint_label(const void *ctx, int statement, size_t index, FortranSourcePos *pos) {
    const FortranDeclarationModel *model = ctx;
    const FortranParsedStatement *s = &model->source->statements.items[statement].parsed;
    const FortranParsedLabel *label = &s->references.labels.items[index];
    *pos = label->pos;
    return str_view(&label->text);
}
static bool lint_has_args(const void *ctx, const FortranLintRef *ref) {
    const FortranDeclarationModel *model = ctx;
    const FortranParsedStatement *s = &model->source->statements.items[ref->stmt].parsed;
    bool args = false;
    for (size_t i = 0; i < s->references.refs.len; i++) {
        const FortranParsedRef *r = &s->references.refs.items[i];
        if (r->pos.line == ref->line && r->pos.col == ref->col) args = r->has_args;
    }
    return args;
}
static bool lint_global(const void *ctx, StrView name) {
    const FortranDeclarationModel *model = ctx;
    return fortran_name_index_get(&model->scopes->records.items[0].names, name) >= 0;
}
static StrView lint_line(const void *ctx, size_t index) {
    return str_view(&((const FortranDeclarationModel *)ctx)->lines->items[index]);
}
static void emit_lint(void *ctx, const FortranLintDiag *diag) { fortran_diagnostics_add(ctx, diag); }

void fortran_model_lint(const FortranDeclarationModel *model, bool fixed, FortranDiagnostics *diagnostics) {
    const FortranParsedSource *parsed = model->source;
    const FortranLintSource source = {
        model, parsed->diagnostics.len, parsed->statements.len, model->indexes->references.len,
        model->symbols->len, model->lines->len, parsed->inactive_lines.items, parsed->inactive_lines.len,
        parsed->unresolved_include || parsed->macros.len != 0, fixed, lint_diagnostic, lint_statement, lint_scope,
        lint_reference, lint_symbol, lint_label, lint_has_args, lint_global, lint_line,
    };
    fortran_lint_run(&source, emit_lint, diagnostics);
    if (!source.diag_count && !source.blind) fortran_diagnostics_sort(diagnostics);
}
