// Crystal analysis keeps recovered source and synthesized names live through the request.
#include "crystal_lsp_analysis.h"
#include "crystal_lsp_stdlib_lookup.h"
#include "crystal_lsp_type_text.h"
#include "crystal_lsp_recovery.h"
#include "crystal_lsp_walk.h"
typedef struct {
    Analysis *a_;
    int cur_;
    CrystalTypeOwners owners_;
} Walker;
typedef struct {
    Walker *walker;
    CrNode *call, *name_node;
    StrView type;
} MacroFields;
static size_t cr_length(StrView v) { return crystal_utf8_length(v.ptr, v.len); }
static StrView PositionLine(const void *context, size_t index);
static CrRange RangeOf(const Analysis *self, CrLocation loc, CrLocation end);
static CrRange RangeAt(Analysis *self, CrLocation loc, int chars);
CrRange NodeRange(const Analysis *self, const CrNode *n);

int ScopeAt(const Analysis *a, int line, int col);
static void RenderType(Str *output, const void *n);
static int LocalAtNode(const Analysis *a, const CrNode *n);
StrView InferType(Analysis *a, const CrNode *n, int depth);
static StrView HeaderText(Analysis *a, const CrNode *n);
static void Run(Walker *self);
static StrView Owner(Walker *self);
static int PushScope(Walker *self, ScopeKind kind, const CrNode *range_node);
static void PopScope(Walker *self, int saved);
static int Lookup(Walker *self, StrView name);
static int Bind(Walker *self, StrView name, CrRange range, bool is_param, bool is_block_param);
static void AddOcc(Walker *self, int id, CrRange r, bool write, bool def);
static void VarRef(Walker *self, CrNode *var, bool write, CrNode *value, CrNode *declared, int bind_kind);
static void AddName(Walker *self, CrystalNameKind kind, StrView name, CrRange r, CrNode *node, bool is_def, bool write);
static int AddDef(Walker *self, StrView kind, StrView name, CrNode *node, CrRange name_range);
static StrView QualifiedName(Walker *self, StrView owner, StrView name, bool global);
static StrView Join(Walker *self, StrView owner, const CrNode *path);
static CrRange ArgNameRange(Walker *self, const CrNode *arg);
static void VisitArgs(Walker *self, CrNode *def);
static void VisitStatements(Walker *self, CrNode *n);
static CrystalAccessorArgument ReadMacroField(MacroFields *state, size_t index, bool allow_literal);
static void AddMacroMethod(void *data, size_t index, const char *kind, StrView name, StrView signature, StrView type,
                           bool class_method);
static void Accessors(Walker *self, CrNode *call);
static void Record(Walker *self, CrNode *call);
static void VisitTypeDeclaration(Walker *self, CrNode *node);
static void VisitAssignment(Walker *self, CrNode *n);
static CrystalAnalysisScope ReadScope(const Walker *self, int index);
static void VisitCall(Walker *self, CrNode *n);
static void VisitBlock(Walker *self, CrNode *node);
static void VisitCallable(Walker *self, CrNode *node);
static void VisitRescue(Walker *self, CrNode *node);
static void Visit(Walker *self, CrNode *n);
static void MarkMacro(Walker *self);
static void BindUnpack(Walker *self, CrNode *n);
static void VisitChildren(Walker *self, CrNode *n);
static StrView PositionLine(const void *context, size_t index) {
    StrView line = ((const Analysis *)context)->lines.items[index];
    return sv_make(line.ptr, line.len);
}
static CrRange RangeOf(const Analysis *self, CrLocation loc, CrLocation end) {
    const CrystalDiagRange range =
        crystal_lsp_location_range((CrystalAstLocation){loc.line, loc.column},
                                   (CrystalAstLocation){end.line, end.column}, self->lines.len, PositionLine, self);
    return range;
}
static CrRange RangeAt(Analysis *self, CrLocation loc, int chars) {
    const CrystalDiagRange range =
        crystal_lsp_range_at((CrystalAstLocation){loc.line, loc.column}, chars, self->lines.len, PositionLine, self);
    return range;
}
CrRange NodeRange(const Analysis *self, const CrNode *n) { return RangeOf(self, cr_loc(n), cr_end_loc(n)); }

static CrystalDiagRange ScopeAt_callback(const void *context, size_t index) {
    CrRange range = ((const Analysis *)context)->scopes.items[index].range;
    return range;
}
int ScopeAt(const Analysis *a, int line, int col) {
    return crystal_lsp_scope_at(a->scopes.len, ScopeAt_callback, a, line, col);
}
static CrystalTypeTextNode RenderType_node(const void *data) {
    CrNode node = (*((const CrNode *)data));
    CrystalTypeSuffix suffix = CRYSTAL_TYPE_SUFFIX_NONE;
    switch (node.suffix) {
    case CR_SUFFIX_NONE:
        break;
    case CR_SUFFIX_QUESTION:
        suffix = CRYSTAL_TYPE_SUFFIX_QUESTION;
        break;
    case CR_SUFFIX_ASTERISK:
        suffix = CRYSTAL_TYPE_SUFFIX_ASTERISK;
        break;
    case CR_SUFFIX_BRACKET:
        suffix = CRYSTAL_TYPE_SUFFIX_BRACKET;
        break;
    }
    return (CrystalTypeTextNode){
        node.kind,
        suffix,
        node.global,
        node.name_node,
        (node.kind == CRYSTAL_NODE_Splat) ? node.exp : node.right,
        sv_make(node.value.ptr, node.value.len),
        node.names.len,
        node.exps.len,
        node.named_args.len,
    };
}
static StrView RenderType_name(const void *data, size_t index) {
    StrView name = ((const CrNode *)data)->names.items[index];
    return sv_make(name.ptr, name.len);
}
static const void *RenderType_argument(const void *data, size_t index) {
    return ((const CrNode *)data)->exps.items[index];
}
static CrystalTypeNamedArgument RenderType_named_argument(const void *data, size_t index) {
    const CrNode *arg = ((const CrNode *)data)->named_args.items[index];
    return (CrystalTypeNamedArgument){sv_make(arg->name.ptr, arg->name.len), arg->value_node};
}
static void RenderType(Str *output, const void *n) {
    static const CrystalTypeTextOps ops = {
        RenderType_node,
        RenderType_name,
        RenderType_argument,
        RenderType_named_argument,
    };
    crystal_lsp_type_text(output, n, &ops);
}
static int LocalAtNode(const Analysis *a, const CrNode *n) {
    const CrRange range = NodeRange(a, n);
    return crystal_lsp_local_at_range(&a->local_occs, range);
}
static CrystalInferNode InferType_node(const void *data) {
    CrNode node = (*((const CrNode *)data));
    CrystalInferNode view = (CrystalInferNode){0};
    view.kind = node.kind;
    view.number = node.number_kind;
    switch (node.kind) {
    case CRYSTAL_NODE_ArrayLiteral:
        view.explicit_type = node.name_node;
        view.first = node.of;
        view.elements = node.exps.len;
        break;
    case CRYSTAL_NODE_HashLiteral:
        view.explicit_type = node.name_node;
        view.typed_hash = node.has_of;
        view.elements = node.entries.len;
        if (node.has_of) {
            view.first = node.of_key;
            view.second = node.of_value;
        } else if (node.entries.len) {
            view.first = node.entries.items[0].first;
            view.second = node.entries.items[0].second;
        }
        break;
    case CRYSTAL_NODE_Cast:
    case CRYSTAL_NODE_NilableCast:
        view.first = node.right;
        break;
    case CRYSTAL_NODE_Expressions:
        view.elements = node.exps.len;
        break;
    case CRYSTAL_NODE_Call:
        view.name = sv_make(node.name.ptr, node.name.len);
        view.receiver = node.obj;
        if (node.obj)
            view.receiver_kind = node.obj->kind;
        break;
    default:
        break;
    }
    return view;
}
static const void *InferType_element(const void *data, size_t index) {
    return ((const CrNode *)data)->exps.items[index];
}
static CrystalInferLocal InferType_local(const void *data, const void *node) {
    const Analysis *analysis = data;
    const int id = LocalAtNode(analysis, ((const CrNode *)node));
    if (id < 0)
        return (CrystalInferLocal){0};
    Local local = analysis->locals.items[((size_t)id)];
    return (CrystalInferLocal){local.declared_type, local.first_value};
}

static CrystalInferDefinition InferType_definition(const void *data, size_t index) {
    Def def = ((const Analysis *)data)->defs.items[index];

    return (CrystalInferDefinition){def.kind, def.name, def.owner, def.ret};
}
typedef struct {
    Str text;
} CrInfertypeOutput;
StrView InferType(Analysis *a, const CrNode *n, int depth) {
    static const CrystalInferOps ops = {
        InferType_node, InferType_element, RenderType, InferType_local, InferType_definition,
    };
    CrInfertypeOutput output = {0};
    crystal_lsp_infer_type(&output.text, n, depth, a->defs.len, &ops, a);
    return cr_take(&a->ast.arena, &output.text);
}
typedef struct {
    Str text;
} CrHeadertextHeader;
static StrView HeaderText(Analysis *a, const CrNode *n) {
    const CrLocation loc = cr_loc(n);
    CrHeadertextHeader header = {0};
    crystal_lsp_header_text(&header.text, (CrystalAstLocation){loc.line, loc.column}, a->lines.len, PositionLine, a);
    return cr_take(&a->ast.arena, &header.text);
}
static void Run(Walker *self) {
    Scope file = (Scope){0};
    file.kind = SCOPE_File;
    file.parent = -1;
    strmap_init(&file.vars, sizeof(int));
    file.range.start_line = 0;
    file.range.end_line = ((int)self->a_->lines.len);
    file.range.end_col = 1 << 20;
    arena_push(&self->a_->ast.arena, &self->a_->scopes, (file));
    self->cur_ = 0;
    if (self->a_->root)
        Visit(self, self->a_->root);
}
static StrView Owner(Walker *self) {
    const StrView owner = crystal_lsp_owner_name(&self->owners_);
    return cr_keep(&self->a_->ast.arena, owner);
}
static int PushScope(Walker *self, ScopeKind kind, const CrNode *range_node) {
    Scope s = (Scope){0};
    s.kind = kind;
    strmap_init(&s.vars, sizeof(int));
    s.parent = self->cur_;
    s.owner = Owner(self);
    s.range = NodeRange(self->a_, range_node);
    arena_push(&self->a_->ast.arena, &self->a_->scopes, (s));
    self->cur_ = ((int)self->a_->scopes.len) - 1;
    return self->cur_;
}
static void PopScope(Walker *self, int saved) { self->cur_ = saved; }
static CrystalBindingScope Lookup_callback(const void *data, int scope) {
    return bindings(&((const Analysis *)data)->scopes.items[((size_t)scope)]);
}
static int Lookup(Walker *self, StrView name) {
    return crystal_lsp_lookup_binding(self->cur_, sv_make(name.ptr, name.len), Lookup_callback, self->a_);
}
static int Bind(Walker *self, StrView name, CrRange range, bool is_param, bool is_block_param) {
    Local l = (Local){0};
    l.name = name;
    l.scope = self->cur_;
    l.def_range = range;
    l.is_param = is_param;
    l.is_block_param = is_block_param;
    arena_push(&self->a_->ast.arena, &self->a_->locals, (l));
    const int id = ((int)self->a_->locals.len) - 1;
    crystal_lsp_bind(&self->a_->scopes.items[((size_t)self->cur_)].vars, sv_make(name.ptr, name.len), id);
    return id;
}
static void AddOcc(Walker *self, int id, CrRange r, bool write, bool def) {
    Local *l = &self->a_->locals.items[((size_t)id)];
    crystal_lsp_add_local_occurrence(
        &self->a_->local_occs, &l->occs, id,
        (CrystalReference){{r.start_line, r.start_col, r.end_line, r.end_col}, def, write});
}
static void VarRef(Walker *self, CrNode *var, bool write, CrNode *value, CrNode *declared, int bind_kind) {
    if (sv_eq(var->name, SV_LIT("self")) || (!var->name.len))
        return;
    const CrRange r = NodeRange(self->a_, var);
    int id = Lookup(self, var->name);
    if (id < 0) {
        id = Bind(self, var->name, r, false, false);
        Local *l = &self->a_->locals.items[((size_t)id)];
        l->first_value = value;
        l->declared_type = declared;
        l->bind_kind = bind_kind;
        AddOcc(self, id, r, write, true);
        return;
    }
    Local *l = &self->a_->locals.items[((size_t)id)];
    if (!l->declared_type && declared)
        l->declared_type = declared;
    if (!l->first_value && value)
        l->first_value = value;
    AddOcc(self, id, r, write, false);
}
static void AddName(Walker *self, CrystalNameKind kind, StrView name, CrRange r, CrNode *node, bool is_def,
                    bool write) {
    crystal_lsp_add_name_occurrence(
        &self->a_->names,
        (CrystalNamedReference){((CrystalNameKind)kind),
                                sv_make(name.ptr, name.len),
                                crystal_lsp_owner_name(&self->owners_),
                                {{r.start_line, r.start_col, r.end_line, r.end_col}, is_def, write}},
        node);
}
static int AddDef(Walker *self, StrView kind, StrView name, CrNode *node, CrRange name_range) {
    Def d = (Def){0};
    d.kind = kind;
    d.owner = Owner(self);
    d.name = cr_keep(&self->a_->ast.arena, name);
    d.node = node;
    d.range = name_range;
    d.full_range = node ? NodeRange(self->a_, node) : name_range;
    if (node && node->has_doc)
        d.doc = node->doc;
    d.parent = crystal_lsp_owner_definition(&self->owners_);
    arena_push(&self->a_->ast.arena, &self->a_->defs, (d));
    return ((int)self->a_->defs.len) - 1;
}
typedef struct {
    Str text;
} CrQualifiednameOutput;
static StrView QualifiedName(Walker *self, StrView owner, StrView name, bool global) {
    CrQualifiednameOutput output = {0};
    crystal_lsp_qualified_name(&output.text, sv_make(owner.ptr, owner.len), sv_make(name.ptr, name.len), global);
    return cr_take(&self->a_->ast.arena, &output.text);
}
static StrView Join(Walker *self, StrView owner, const CrNode *path) {
    return QualifiedName(self, owner, TypeText(&self->a_->ast.arena, path), path && path->global);
}
static CrRange ArgNameRange(Walker *self, const CrNode *arg) {
    const CrystalDiagRange range = crystal_lsp_argument_range(
        (CrystalAstLocation){arg->location.line, arg->location.column}, sv_make(arg->name.ptr, arg->name.len),
        sv_make(arg->external_name.ptr, arg->external_name.len), self->a_->lines.len, PositionLine, self->a_);
    return range;
}
static void *VisitArgs_token(const void *data, size_t index) { return ((const CrNode *)data)->args.items[index]; }
static CrystalParameter VisitArgs_skip(const void *data) {
    CrNode arg = (*((const CrNode *)data));
    return (CrystalParameter){arg.default_value, arg.name.len};
}
static void VisitArgs_declare(void *context, void *node) { Visit(((Walker *)context), ((CrNode *)node)); }
static void VisitArgs_external_name(void *context, void *data, bool abstract_owner) {
    Walker *walker = ((Walker *)context);
    const CrNode *arg = ((const CrNode *)data);
    const int id = Bind(walker, arg->name, ArgNameRange(walker, arg), true, false);
    Local *local = &walker->a_->locals.items[((size_t)id)];
    local->declared_type = arg->restriction;
    local->abstract_owner = abstract_owner;
    AddOcc(walker, id, local->def_range, true, true);
}
static void VisitArgs(Walker *self, CrNode *def) {
    static const CrystalParameterOps ops = {
        VisitArgs_token,
        VisitArgs_skip,
        VisitArgs_declare,
        VisitArgs_external_name,
    };
    const CrNode *body = def->body;
    crystal_lsp_walk_parameters(def, def->args.len, def->double_splat, def->block_arg, def->is_abstract,
                                body ? body->kind : CRYSTAL_NODE_Nop, body ? body->exps.len : 0, &ops, self);
}
typedef struct {
    Walker *walker;
    CrNodes statements;
} CrVisitStatementsContext;
static void VisitStatements_visit(void *data, size_t index, bool unreachable) {
    CrVisitStatementsContext *state = ((CrVisitStatementsContext *)data);
    CrNode *statement = state->statements.items[index];
    if (unreachable)
        arena_push(&state->walker->a_->ast.arena, &state->walker->a_->unreachable_ranges,
                   (NodeRange(state->walker->a_, statement)));
    Visit(state->walker, statement);
}
static CrystalStatement VisitStatements_read(void *data, size_t index) {
    const CrNode *statement = ((const CrVisitStatementsContext *)data)->statements.items[index];
    return (CrystalStatement){statement->kind, sv_make(statement->name.ptr, statement->name.len),
                              statement->obj != NULL, statement->block != NULL};
}
static void VisitStatements(Walker *self, CrNode *n) {
    CrVisitStatementsContext context = (CrVisitStatementsContext){.walker = self, .statements = n->exps};
    static const CrystalStatementOps ops = {
        VisitStatements_visit,
        VisitStatements_read,
    };
    crystal_lsp_walk_statements(n->exps.len, &ops, &context);
}
static CrystalAccessorArgument ReadMacroField(MacroFields *state, size_t index, bool allow_literal) {
    CrNode *arg = state->call->args.items[index];
    state->name_node = arg;
    state->type = (StrView){0};
    const StrView *name = NULL;
    if ((arg->kind == CRYSTAL_NODE_TypeDeclaration) && arg->var) {
        state->name_node = arg->var;
        name = &arg->var->name;
        state->type = TypeText(&state->walker->a_->ast.arena, arg->declared_type);
    } else if ((arg->kind == CRYSTAL_NODE_Assign) && arg->target) {
        state->name_node = arg->target;
        name = &arg->target->name;
        state->type = InferType(state->walker->a_, arg->value_node, 0);
    } else if ((arg->kind == CRYSTAL_NODE_Var) || (arg->kind == CRYSTAL_NODE_Call)) {
        name = &arg->name;
    } else if (allow_literal &&
               ((arg->kind == CRYSTAL_NODE_SymbolLiteral) || (arg->kind == CRYSTAL_NODE_StringLiteral))) {
        name = &arg->value;
    }
    return (CrystalAccessorArgument){(name ? sv_make(name->ptr, name->len) : (StrView){0}),
                                     sv_make(state->type.ptr, state->type.len)};
}
static void AddMacroMethod(void *data, size_t index, const char *kind, StrView name, StrView signature, StrView type,
                           bool class_method) {
    MacroFields *state = ((MacroFields *)data);
    Walker *walker = state->walker;
    const int id = AddDef(walker, sv_from_cstr(kind), sv_make(name.ptr, name.len), state->call->args.items[index],
                          NodeRange(walker->a_, state->name_node));
    Def *def = &walker->a_->defs.items[((size_t)id)];
    def->ret = cr_keep(&walker->a_->ast.arena, sv_make(type.ptr ? type.ptr : "", type.len));
    def->signature = cr_keep(&walker->a_->ast.arena, sv_make(signature.ptr, signature.len));
    def->class_method = class_method;
}
static CrystalAccessorArgument Accessors_argument(void *data, size_t index) {
    return ReadMacroField(((MacroFields *)data), index, true);
}
static void Accessors_variable(void *data, size_t index, StrView name) {
    MacroFields *state = ((MacroFields *)data);
    Walker *walker = state->walker;
    AddName(walker, CRYSTAL_NAME_INSTANCE_VAR, sv_make(name.ptr, name.len), NodeRange(walker->a_, state->name_node),
            state->call->args.items[index], true, true);
}
static void Accessors(Walker *self, CrNode *call) {
    MacroFields context = (MacroFields){self, call, NULL, {0}};
    static const CrystalAccessorOps ops = {
        Accessors_argument,
        AddMacroMethod,
        Accessors_variable,
    };
    crystal_lsp_walk_accessors(sv_make(call->name.ptr, call->name.len), call->args.len, &ops, &context);
}
static CrystalAccessorArgument Record_argument(void *data, size_t index) {
    return ReadMacroField(((MacroFields *)data), index, false);
}
static void Record_enter(void *data) {
    MacroFields *state = ((MacroFields *)data);
    Walker *walker = state->walker;
    CrNode *path = state->call->args.items[0];
    const CrRange range = NodeRange(walker->a_, path);
    const int id = AddDef(walker, SV_LIT("struct"), path->names.items[path->names.len - 1], state->call, range);
    Def *def = &walker->a_->defs.items[((size_t)id)];
    def->signature = HeaderText(walker->a_, state->call);
    def->superclass = SV_LIT("Struct");
    const StrView owner = Join(walker, Owner(walker), path);
    AddName(walker, CRYSTAL_NAME_PATH, owner, range, path, true, false);
    crystal_lsp_owner_push(&walker->owners_, sv_make(owner.ptr, owner.len), id);
}
static void Record_leave(void *data) {
    Walker *walker = ((MacroFields *)data)->walker;
    crystal_lsp_owner_pop(&walker->owners_);
}
static void Record(Walker *self, CrNode *call) {
    MacroFields context = (MacroFields){self, call, NULL, {0}};
    static const CrystalRecordOps ops = {
        Record_argument,
        Record_enter,
        Record_leave,
        AddMacroMethod,
    };
    const bool path_name = call->args.len && (call->args.items[0]->kind == CRYSTAL_NODE_Path);
    crystal_lsp_walk_record(sv_make(call->name.ptr, call->name.len), path_name, call->args.len, &ops, &context);
}
typedef struct {
    Walker *walker;
    CrNode *node;
} CrVisitTypeDeclarationContext;
static int VisitTypeDeclaration_check(void *data, const char *kind, bool path, bool visit_superclass) {
    CrVisitTypeDeclarationContext *state = ((CrVisitTypeDeclarationContext *)data);
    Walker *walker = state->walker;
    CrNode *declaration = state->node;
    CrRange range = (CrRange){0};
    if (path) {
        range = NodeRange(walker->a_, declaration->name_node);
    } else if (declaration->kind == CRYSTAL_NODE_CStructOrUnionDef) {
        range = RangeAt(walker->a_, declaration->location, 0);
    } else {
        range = RangeAt(walker->a_, declaration->name_location, ((int)cr_length(declaration->name)));
    }
    StrView name =
        (path ? declaration->name_node->names.items[declaration->name_node->names.len - 1] : declaration->name);
    const int id = AddDef(walker, sv_from_cstr(kind), name, declaration, range);
    Def *def = &walker->a_->defs.items[((size_t)id)];
    def->signature = HeaderText(walker->a_, declaration);
    if (visit_superclass) {
        def->is_abstract = declaration->is_abstract;
        if (declaration->superclass)
            def->superclass = TypeText(&walker->a_->ast.arena, declaration->superclass);
    }
    if (path) {
        AddName(walker, CRYSTAL_NAME_PATH, Join(walker, Owner(walker), declaration->name_node), range,
                declaration->name_node, true, false);
    }
    return id;
}
static void VisitTypeDeclaration_advance(void *data, int id, bool path) {
    CrVisitTypeDeclarationContext *state = ((CrVisitTypeDeclarationContext *)data);
    Walker *walker = state->walker;
    const StrView owner = Owner(walker);
    StrView name = state->node->name;
    const StrView full =
        (path ? Join(walker, owner, state->node->name_node) : QualifiedName(walker, owner, name, false));
    crystal_lsp_owner_push(&walker->owners_, sv_make(full.ptr, full.len), id);
}
static void VisitTypeDeclaration_write(void *data) {
    Walker *walker = ((CrVisitTypeDeclarationContext *)data)->walker;
    crystal_lsp_owner_pop(&walker->owners_);
}
static int VisitTypeDeclaration_expression(void *data) {
    CrVisitTypeDeclarationContext *state = ((CrVisitTypeDeclarationContext *)data);
    const int saved = state->walker->cur_;
    PushScope(state->walker, SCOPE_Type, state->node);
    return saved;
}
static void VisitTypeDeclaration_skip_space(void *data, int saved) {
    PopScope(((CrVisitTypeDeclarationContext *)data)->walker, saved);
}
static void VisitTypeDeclaration_next(void *data, void *child) {
    Visit(((CrVisitTypeDeclarationContext *)data)->walker, ((CrNode *)child));
}
static void *VisitTypeDeclaration_callback(void *data, size_t index) {
    return ((CrVisitTypeDeclarationContext *)data)->node->exps.items[index];
}
static void VisitTypeDeclaration_callback_2(void *data, void *child, int parent) {
    Walker *walker = ((CrVisitTypeDeclarationContext *)data)->walker;
    CrNode *member = ((CrNode *)child);
    if (!(member->kind == CRYSTAL_NODE_Arg))
        return;
    const CrRange range = RangeAt(walker->a_, member->location, ((int)cr_length(member->name)));
    const int id = AddDef(walker, SV_LIT("member"), member->name, member, range);
    Def *def = &walker->a_->defs.items[((size_t)id)];
    def->parent = parent;
    def->signature = member->name;
}
static void VisitTypeDeclaration(Walker *self, CrNode *node) {
    CrVisitTypeDeclarationContext context = (CrVisitTypeDeclarationContext){.walker = self, .node = node};
    static const CrystalTypeDeclarationOps ops = {
        VisitTypeDeclaration_check,      VisitTypeDeclaration_advance,    VisitTypeDeclaration_write,
        VisitTypeDeclaration_expression, VisitTypeDeclaration_skip_space, VisitTypeDeclaration_next,
        VisitTypeDeclaration_callback,   VisitTypeDeclaration_callback_2,
    };
    crystal_lsp_walk_type_declaration((CrystalTypeDeclaration){node->kind, node->body, node->value_node, node->exps.len,
                                                               node->is_struct, node->is_union},
                                      &ops, &context);
}
typedef struct {
    Walker *walker;
    CrNode *assignment;
} CrVisitAssignmentContext;
static CrystalAssignmentTarget VisitAssignment_target(const void *data) {
    const CrNode *target = ((const CrNode *)data);
    if (!target)
        return (CrystalAssignmentTarget){CRYSTAL_NODE_Nop, NULL};
    return (CrystalAssignmentTarget){target->kind, target->exp};
}
static void *VisitAssignment_item(const void *data, bool value, size_t index) {
    const CrNode *node = ((const CrVisitAssignmentContext *)data)->assignment;
    return (value ? node->exps2 : node->exps).items[index];
}
static void VisitAssignment_visit(void *data, void *node) {
    Visit(((CrVisitAssignmentContext *)data)->walker, ((CrNode *)node));
}
static void VisitAssignment_local(void *data, void *target, bool write, void *value, void *type, int bind_kind) {
    VarRef(((CrVisitAssignmentContext *)data)->walker, ((CrNode *)target), write, ((CrNode *)value), ((CrNode *)type),
           bind_kind);
}
static void VisitAssignment_constant(void *data, void *target) {
    CrVisitAssignmentContext *state = ((CrVisitAssignmentContext *)data);
    Walker *walker = state->walker;
    CrNode *path = ((CrNode *)target);
    const CrRange range = NodeRange(walker->a_, path);
    const int index = AddDef(walker, SV_LIT("const"), path->names.items[path->names.len - 1], state->assignment, range);
    Def *def = &walker->a_->defs.items[((size_t)index)];
    def->signature = HeaderText(walker->a_, state->assignment);
    def->ret = InferType(walker->a_, state->assignment->value_node, 0);
    AddName(walker, CRYSTAL_NAME_PATH, Join(walker, Owner(walker), path), range, path, true, false);
}
static void VisitAssignment_member(void *data, void *target, bool class_var, bool definition) {
    CrVisitAssignmentContext *state = ((CrVisitAssignmentContext *)data);
    CrNode *var = ((CrNode *)target);
    AddName(state->walker, class_var ? CRYSTAL_NAME_CLASS_VAR : CRYSTAL_NAME_INSTANCE_VAR, var->name,
            NodeRange(state->walker->a_, var), state->assignment, definition, true);
}
static void VisitAssignment(Walker *self, CrNode *n) {
    CrVisitAssignmentContext context = (CrVisitAssignmentContext){.walker = self, .assignment = n};
    static const CrystalAssignmentOps ops = {
        VisitAssignment_target, VisitAssignment_item,     VisitAssignment_visit,
        VisitAssignment_local,  VisitAssignment_constant, VisitAssignment_member,
    };
    CrNode *target = n->target;
    if ((n->kind == CRYSTAL_NODE_TypeDeclaration) || (n->kind == CRYSTAL_NODE_UninitializedVar))
        target = n->var;
    else if (n->kind == CRYSTAL_NODE_Out)
        target = n->exp;
    crystal_lsp_walk_assignment(n->kind, target, n->value_node, n->declared_type, n->exps.len, n->exps2.len,
                                self->a_->scopes.items[((size_t)self->cur_)].kind == SCOPE_Type, &ops, &context);
}
static CrystalAnalysisScope ReadScope(const Walker *self, int index) {
    Scope scope = self->a_->scopes.items[((size_t)index)];
    return (CrystalAnalysisScope){scope.parent, scope.kind == SCOPE_Block || scope.kind == SCOPE_Proc,
                                  scope.kind == SCOPE_Type, scope.kind == SCOPE_File};
}
typedef struct {
    Walker *walker;
    CrNode *call;
} CrVisitCallContext;
static CrystalAnalysisScope VisitCall_scope(const void *data, int index) {
    return ReadScope(((const CrVisitCallContext *)data)->walker, index);
}
static CrystalAnalysisArgument VisitCall_argument(const void *data, size_t index, bool named) {
    const CrNode *call = ((const CrVisitCallContext *)data)->call;
    if (named)
        return (CrystalAnalysisArgument){NULL, call->named_args.items[index]->value_node, false};
    CrNode *arg = call->args.items[index];
    const CrNode *target = (arg->kind == CRYSTAL_NODE_Assign)            ? arg->target
                           : (arg->kind == CRYSTAL_NODE_TypeDeclaration) ? arg->var
                                                                         : NULL;
    return (CrystalAnalysisArgument){arg, arg->value_node, target && (target->kind == CRYSTAL_NODE_Var)};
}
static void VisitCall_visit(void *data, void *node) { Visit(((CrVisitCallContext *)data)->walker, ((CrNode *)node)); }
static void VisitCall_mark_macro(void *data, int scope) {
    ((CrVisitCallContext *)data)->walker->a_->scopes.items[((size_t)scope)].has_macro = true;
}
static void VisitCall_name(void *data) {
    CrVisitCallContext *state = ((CrVisitCallContext *)data);
    const int width = cr_name_size(state->call);
    if (width > 0) {
        AddName(state->walker, CRYSTAL_NAME_CALL, state->call->name,
                RangeAt(state->walker->a_, state->call->name_location, width), state->call, false, false);
    }
}
static void VisitCall_accessors(void *data) {
    CrVisitCallContext *state = ((CrVisitCallContext *)data);
    Accessors(state->walker, state->call);
}
static void VisitCall_record(void *data) {
    CrVisitCallContext *state = ((CrVisitCallContext *)data);
    Record(state->walker, state->call);
}
static void VisitCall(Walker *self, CrNode *n) {
    CrVisitCallContext context = (CrVisitCallContext){.walker = self, .call = n};
    static const CrystalAnalysisCallOps ops = {
        VisitCall_scope, VisitCall_argument,  VisitCall_visit,  VisitCall_mark_macro,
        VisitCall_name,  VisitCall_accessors, VisitCall_record,
    };
    StrView receiver_root = (StrView){0};
    if (n->obj && (n->obj->kind == CRYSTAL_NODE_Path) && n->obj->names.len) {
        StrView name = n->obj->names.items[0];
        receiver_root = sv_make(name.ptr, name.len);
    }
    crystal_lsp_walk_call((CrystalAnalysisCall){sv_make(n->name.ptr, n->name.len), receiver_root, n->obj, n->block_arg,
                                                n->block, n->args.len, n->named_args.len,
                                                (n->name_location.line > 0) && n->name_size_ != 0},
                          self->cur_, &ops, &context);
}
typedef struct {
    Walker *walker;
    CrNode *node;
    int parent;
} CrVisitBlockContext;
static StrView VisitBlock_argument(const void *data, size_t index) {
    StrView name = ((const CrVisitBlockContext *)data)->node->exps.items[index]->name;
    return sv_make(name.ptr, name.len);
}
static CrystalBindingScope VisitBlock_callback(const void *analysis, int index) {
    return bindings(&((const Analysis *)analysis)->scopes.items[((size_t)index)]);
}
static bool VisitBlock_shadows(const void *data, StrView name) {
    CrVisitBlockContext state = (*((const CrVisitBlockContext *)data));
    return crystal_lsp_lookup_binding(state.parent, name, VisitBlock_callback, state.walker->a_) >= 0;
}
static void VisitBlock_bind(void *data, size_t index, bool shadow) {
    CrVisitBlockContext *state = ((CrVisitBlockContext *)data);
    Walker *walker = state->walker;
    const CrNode *arg = state->node->exps.items[index];
    CrRange range = NodeRange(walker->a_, arg);
    if (shadow || range.start_col == range.end_col) {
        const CrRange name_range = RangeAt(walker->a_, arg->location, ((int)cr_length(arg->name)));
        if (shadow)
            arena_push(&walker->a_->ast.arena, &walker->a_->shadows, ((CrSite){name_range, arg->name}));
        if (range.start_col == range.end_col)
            range = name_range;
    }
    const int id = Bind(walker, arg->name, range, false, true);
    AddOcc(walker, id, range, true, true);
}
static void VisitBlock_unpack(void *data) {
    CrVisitBlockContext *state = ((CrVisitBlockContext *)data);
    for (size_t item1 = 0; item1 < state->node->unpacks.len; ++item1) {
        CrUnpack *entry = &state->node->unpacks.items[item1];
        BindUnpack(state->walker, entry->second);
    }
}
static void VisitBlock_body(void *data) {
    CrVisitBlockContext *state = ((CrVisitBlockContext *)data);
    Visit(state->walker, state->node->body);
}
static void VisitBlock(Walker *self, CrNode *node) {
    const int saved = self->cur_;
    PushScope(self, SCOPE_Block, node);
    CrVisitBlockContext context = (CrVisitBlockContext){.walker = self, .node = node, .parent = saved};
    static const CrystalBlockOps ops = {
        VisitBlock_argument, VisitBlock_shadows, VisitBlock_bind, VisitBlock_unpack, VisitBlock_body,
    };
    crystal_lsp_walk_block(node->exps.len, &ops, &context);
    PopScope(self, saved);
}
typedef struct {
    Walker *walker;
    CrNode *node;
} CrVisitCallableContext;
static void VisitCallable_record(void *data, const char *kind, bool class_method, bool render_type) {
    CrVisitCallableContext *state = ((CrVisitCallableContext *)data);
    Walker *walker = state->walker;
    CrNode *declaration = state->node;
    const CrRange range = RangeAt(walker->a_, declaration->name_location, ((int)cr_length(declaration->name)));
    const int id = AddDef(walker, sv_from_cstr(kind), declaration->name, declaration, range);
    Def *def = &walker->a_->defs.items[((size_t)id)];
    def->class_method = class_method;
    def->is_abstract = (declaration->kind == CRYSTAL_NODE_Def) && declaration->is_abstract;
    def->signature = HeaderText(walker->a_, declaration);
    if (render_type)
        def->ret = TypeText(&walker->a_->ast.arena, declaration->return_type);
    AddName(walker, CRYSTAL_NAME_DEFINITION, declaration->name, range, declaration, true, false);
}
static int VisitCallable_enter(void *data, bool proc) {
    CrVisitCallableContext *state = ((CrVisitCallableContext *)data);
    const int saved = state->walker->cur_;
    PushScope(state->walker, proc ? SCOPE_Proc : SCOPE_Def, state->node);
    return saved;
}
static void VisitCallable_leave(void *data, int saved) { PopScope(((CrVisitCallableContext *)data)->walker, saved); }
static void VisitCallable_visit(void *data, void *child) {
    Visit(((CrVisitCallableContext *)data)->walker, ((CrNode *)child));
}
static void VisitCallable_parameters(void *data, void *declaration) {
    VisitArgs(((CrVisitCallableContext *)data)->walker, ((CrNode *)declaration));
}
static void VisitCallable_foreign_parameter(void *data, size_t index) {
    CrVisitCallableContext *state = ((CrVisitCallableContext *)data);
    Walker *walker = state->walker;
    const CrNode *arg = state->node->args.items[index];
    if ((!arg->name.len))
        return;
    const CrRange range = ArgNameRange(walker, arg);
    const int id = Bind(walker, arg->name, range, true, false);
    walker->a_->locals.items[((size_t)id)].declared_type = arg->restriction;
    AddOcc(walker, id, range, true, true);
}
static void VisitCallable(Walker *self, CrNode *node) {
    CrVisitCallableContext context = (CrVisitCallableContext){.walker = self, .node = node};
    static const CrystalCallableOps ops = {
        VisitCallable_record, VisitCallable_enter,      VisitCallable_leave,
        VisitCallable_visit,  VisitCallable_parameters, VisitCallable_foreign_parameter,
    };
    CrNode *declaration = (node->kind == CRYSTAL_NODE_ProcLiteral) ? node->def_ : node;
    crystal_lsp_walk_callable(
        (CrystalCallable){node->kind, declaration, declaration->receiver, declaration->body, declaration->args.len},
        &ops, &context);
}
typedef struct {
    Walker *walker;
    CrNode *node;
} CrVisitRescueContext;
static void *VisitRescue_type(const void *data, size_t index) {
    return ((const CrVisitRescueContext *)data)->node->exps.items[index];
}
static void VisitRescue_visit(void *data, void *child) {
    Visit(((CrVisitRescueContext *)data)->walker, ((CrNode *)child));
}
static void VisitRescue_bind(void *data, CrystalDiagRange source) {
    CrVisitRescueContext *state = ((CrVisitRescueContext *)data);
    Walker *walker = state->walker;
    StrView name = state->node->name;
    const CrRange range = (CrRange){source.start_line, source.start_col, source.end_line, source.end_col};
    int id = Lookup(walker, name);
    if (id < 0) {
        id = Bind(walker, name, range, false, false);
        walker->a_->locals.items[((size_t)id)].bind_kind = 2;
    }
    AddOcc(walker, id, range, true, walker->a_->locals.items[((size_t)id)].occs.first == 0);
}
static StrView VisitRescue_callback(const void *data, size_t index) {
    return PositionLine(((const CrVisitRescueContext *)data)->walker->a_, index);
}
static void VisitRescue(Walker *self, CrNode *node) {
    CrVisitRescueContext context = (CrVisitRescueContext){.walker = self, .node = node};
    static const CrystalRescueOps ops = {
        VisitRescue_type,
        VisitRescue_visit,
        VisitRescue_bind,
        VisitRescue_callback,
    };
    crystal_lsp_walk_rescue(node->exps.len, node->body, node->has_name, sv_make(node->name.ptr, node->name.len),
                            (CrystalAstLocation){node->location.line, node->location.column}, self->a_->lines.len, &ops,
                            &context);
}
static void Visit_name(void *ctx, void *node) { VisitStatements(((Walker *)ctx), ((CrNode *)node)); }
static void Visit_include_type(void *ctx, void *node) {
    VarRef(((Walker *)ctx), ((CrNode *)node), false, NULL, NULL, 0);
}
static void Visit_macro(void *ctx, void *node) { VisitAssignment(((Walker *)ctx), ((CrNode *)node)); }
static void Visit_callback(void *ctx, void *node) { VisitCall(((Walker *)ctx), ((CrNode *)node)); }
static void Visit_callback_2(void *ctx, void *node) { VisitBlock(((Walker *)ctx), ((CrNode *)node)); }
static void Visit_callback_3(void *ctx, void *node) { VisitCallable(((Walker *)ctx), ((CrNode *)node)); }
static void Visit_callback_4(void *ctx, void *node) { VisitTypeDeclaration(((Walker *)ctx), ((CrNode *)node)); }
static void Visit_callback_5(void *ctx, void *node) { VisitRescue(((Walker *)ctx), ((CrNode *)node)); }
static void Visit_callback_6(void *ctx, void *data, CrystalNameKind kind) {
    Walker *walker = ((Walker *)ctx);
    CrNode *node = ((CrNode *)data);
    AddName(walker, ((CrystalNameKind)kind),
            (kind == CRYSTAL_NAME_PATH ? TypeText(&walker->a_->ast.arena, node) : node->name),
            NodeRange(walker->a_, node), node, false, false);
}
static void Visit_callback_7(void *ctx, void *data, bool collect) {
    Walker *walker = ((Walker *)ctx);
    CrNode *node = ((CrNode *)data);
    const int parent = crystal_lsp_owner_definition(&walker->owners_);
    if (collect && parent >= 0 && node->name_node) {
        Def *def = &walker->a_->defs.items[((size_t)parent)];
        arena_push(&walker->a_->ast.arena, &def->includes, (TypeText(&walker->a_->ast.arena, node->name_node)));
    }
    Visit(walker, node->name_node);
}
static void Visit_callback_8(void *ctx) { MarkMacro(((Walker *)ctx)); }
static void Visit_callback_9(void *ctx, void *node) {
    arena_push(&((Walker *)ctx)->a_->ast.arena, &((Walker *)ctx)->a_->require_nodes, (((CrNode *)node)));
}
static void Visit_callback_10(void *ctx, void *node) { VisitChildren(((Walker *)ctx), ((CrNode *)node)); }
static void Visit(Walker *self, CrNode *n) {
    static const CrystalAnalysisWalkOps ops = {
        Visit_name,       Visit_include_type, Visit_macro,       Visit_callback,   Visit_callback_2,
        Visit_callback_3, Visit_callback_4,   Visit_callback_5,  Visit_callback_6, Visit_callback_7,
        Visit_callback_8, Visit_callback_9,   Visit_callback_10,
    };
    if (n)
        crystal_lsp_walk_node(n->kind, n, &ops, self);
}
static CrystalAnalysisScope MarkMacro_callback(const void *data, int scope) {
    return ReadScope(((const Walker *)data), scope);
}
static void MarkMacro_callback_2(void *data, int scope) {
    ((Walker *)data)->a_->scopes.items[((size_t)scope)].has_macro = true;
}
static void MarkMacro(Walker *self) {
    crystal_lsp_mark_macro(self->cur_, MarkMacro_callback, MarkMacro_callback_2, self);
}
static CrystalUnpackNode BindUnpack_read(const void *data) {
    CrNode node = (*((const CrNode *)data));
    return (CrystalUnpackNode){node.kind, sv_make(node.name.ptr, node.name.len), node.exps.len, node.exp};
}
static void *BindUnpack_element(const void *data, size_t index) { return ((const CrNode *)data)->exps.items[index]; }
static void BindUnpack_bind(void *context, void *data, StrView name) {
    Walker *walker = ((Walker *)context);
    CrNode node = (*((const CrNode *)data));
    const int width = ((int)cr_length(name));
    const CrRange range = RangeAt(walker->a_, node.location, width);
    const int id = Bind(walker, node.name, range, false, true);
    AddOcc(walker, id, range, true, true);
}
static void BindUnpack(Walker *self, CrNode *n) {
    static const CrystalUnpackOps ops = {
        BindUnpack_read,
        BindUnpack_element,
        BindUnpack_bind,
    };
    crystal_lsp_walk_unpack(n, &ops, self);
}
static bool VisitChildren_callback_2(CrystalWalkChild x, CrystalWalkChild y) {
    const CrystalAstLocation a = x.location;
    const CrystalAstLocation b = y.location;
    if (a.line <= 0 || b.line <= 0)
        return false;
    return a.line < b.line || (a.line == b.line && a.column < b.column);
}
static void VisitChildren_callback(CrystalWalkChild *children, size_t count) {
    // Preserve the legacy ordering for the rare synthesized nodes without locations.
    for (size_t i = 1; i < count; i++) {
        CrystalWalkChild v = children[i];
        size_t j = i;
        while (j && VisitChildren_callback_2(v, children[j - 1])) {
            children[j] = children[j - 1];
            j--;
        }
        children[j] = v;
    }
}
static void VisitChildren_callback_3(void *data, void *child) { Visit(((Walker *)data), ((CrNode *)child)); }
typedef ARRAY(CrystalWalkChild) WalkChildren;
static void add_child(WalkChildren *kids, CrNode *child) {
    if (!child)
        return;
    CrLocation loc = cr_loc(child);
    array_push(kids, ((CrystalWalkChild){child, {loc.line, loc.column}}));
}
static void VisitChildren(Walker *self, CrNode *n) {
    WalkChildren kids = {0};

    add_child(&kids, n->obj);
    add_child(&kids, n->receiver);
    add_child(&kids, n->cond);
    add_child(&kids, n->target);
    add_child(&kids, n->var);
    add_child(&kids, n->left);
    add_child(&kids, n->exp);
    add_child(&kids, n->value_node);
    add_child(&kids, n->declared_type);
    add_child(&kids, n->of);
    add_child(&kids, n->name_node);
    add_child(&kids, n->superclass);
    add_child(&kids, n->restriction);
    add_child(&kids, n->default_value);
    add_child(&kids, n->return_type);
    add_child(&kids, n->scope);
    add_child(&kids, n->then_);
    add_child(&kids, n->else_);
    add_child(&kids, n->body);
    add_child(&kids, n->ensure_);
    add_child(&kids, n->right);
    add_child(&kids, n->double_splat);
    add_child(&kids, n->def_);
    add_child(&kids, n->of_key);
    add_child(&kids, n->of_value);
    for (size_t item1 = 0; item1 < n->exps.len; ++item1) {
        CrNode *c = n->exps.items[item1];
        add_child(&kids, c);
    }
    for (size_t item2 = 0; item2 < n->exps2.len; ++item2) {
        CrNode *c = n->exps2.items[item2];
        add_child(&kids, c);
    }
    for (size_t item3 = 0; item3 < n->args.len; ++item3) {
        CrNode *c = n->args.items[item3];
        add_child(&kids, c);
    }
    for (size_t item4 = 0; item4 < n->named_args.len; ++item4) {
        CrNode *c = n->named_args.items[item4];
        add_child(&kids, c);
    }
    for (size_t item5 = 0; item5 < n->entries.len; ++item5) {
        CrEntry *e = &n->entries.items[item5];
        {
            add_child(&kids, e->first);
            add_child(&kids, e->second);
        }
    }
    for (size_t item6 = 0; item6 < n->named_entries.len; ++item6) {
        CrNamedEntry *e = &n->named_entries.items[item6];
        add_child(&kids, e->second);
    }
    add_child(&kids, n->block_arg);
    add_child(&kids, n->block);
    crystal_lsp_walk_children(kids.items, kids.len, VisitChildren_callback, VisitChildren_callback_3, self);
    array_free(&kids);
}

StrView TypeText(Arena *arena, const CrNode *n) {
    Str output = {0};
    RenderType(&output, n);
    return cr_take(arena, &output);
}
StrView BaseType(StrView type) { return crystal_lsp_base_type(type); }

typedef struct {
    Analysis *a;
    CrStrings warnings;
} ParseContext;
static StrView source_line(const void *data, size_t index) {
    return PositionLine(((const ParseContext *)data)->a, index);
}
static bool parse_document(void *data, StrView text, bool initial, CrystalParseFailure *failure) {
    ParseContext *ctx = data;
    Analysis *a = ctx->a;
    CrParser p;
    // Recovery reuses its input buffer. Keep each tree's spelling in the analysis arena.
    cr_parser_init(&p, &a->ast, cr_keep(&a->ast.arena, text));
    p.wants_doc = true;
    p.lex.doc_enabled = true;
    a->root = p.lex.error.message.len ? NULL : cr_parse_mode(&p, CR_MODE_Normal);
    if (p.lex.error.message.len) {
        a->root = NULL;
        *failure = (CrystalParseFailure){p.lex.error.message, p.lex.error.line, p.lex.error.column};
        return false;
    }
    if (initial)
        ctx->warnings = p.lex.warnings;
    return true;
}
void cr_analyze(Analysis *a, const StrList *lines) {
    *a = (Analysis){0};
    Arena *arena = &a->ast.arena;
    if (lines) {
        for (size_t i = 0; i < lines->len; i++)
            arena_push(arena, &a->lines, str_view(&lines->items[i]));
    } else
        arena_push(arena, &a->lines, SV_LIT(""));
    ParseContext ctx = {.a = a};
    CrystalRecoveryResult r = crystal_lsp_parse_recover(a->lines.len, source_line, parse_document, &ctx);
    a->ok = r.ok;
    a->repaired = r.repaired;
    a->error = cr_take(arena, &r.error);
    a->error_line = r.line;
    a->error_col = r.column;
    for (size_t i = 0; i < ctx.warnings.len; i++) {
        CrystalDiagSite site;
        if (crystal_lsp_parse_warning(ctx.warnings.items[i], a->lines.len, PositionLine, a, &site))
            arena_push(arena, &a->warnings, ((CrSite){site.range, site.text}));
    }
    Walker w = {.a_ = a};
    Run(&w);
    crystal_lsp_owners_free(&w.owners_);
}
void cr_analysis_free(Analysis *a) {
    for (size_t i = 0; i < a->scopes.len; i++)
        strmap_free(&a->scopes.items[i].vars);
    crystal_lsp_free_local_occurrences(&a->local_occs);
    crystal_lsp_free_name_occurrences(&a->names);
    arena_free(&a->ast.arena);
    *a = (Analysis){0};
}
