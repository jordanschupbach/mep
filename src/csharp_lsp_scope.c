#include "csharp_lsp_scope.h"

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "csharp_syntax_metadata.h"

#define K(name) CS_SYNTAX_KIND_##name

typedef struct {
    const void* node;
    StrMap names;
} LexicalScope;

typedef struct {
    bool body_boundary;
    StrMap names;
} LabelScope;

struct CsLspScopes {
    ARRAY(LexicalScope) lexical;
    ARRAY(LabelScope) labels;
};

CsLspScopes* cs_lsp_scopes_create(void) {
    return xcalloc(1, sizeof(CsLspScopes));
}

void cs_lsp_scopes_free(CsLspScopes* scopes) {
    while (scopes->lexical.len) cs_lsp_scope_pop(scopes);
    while (scopes->labels.len) cs_lsp_labels_pop(scopes);
    array_free(&scopes->lexical);
    array_free(&scopes->labels);
    free(scopes);
}

void cs_lsp_scope_push(CsLspScopes* scopes, const void* node) {
    LexicalScope scope = {.node = node};
    strmap_init(&scope.names, sizeof(int));
    array_push(&scopes->lexical, scope);
}

void cs_lsp_scope_pop(CsLspScopes* scopes) {
    strmap_free(&scopes->lexical.items[--scopes->lexical.len].names);
}

const void* cs_lsp_scope_node(const CsLspScopes* scopes) {
    return scopes->lexical.len ? scopes->lexical.items[scopes->lexical.len - 1].node : NULL;
}

void cs_lsp_scope_set(CsLspScopes* scopes, StrView name, int symbol) {
    if (!scopes->lexical.len) return;
    StrMap* names = &scopes->lexical.items[scopes->lexical.len - 1].names;
    *(int*)strmap_put(names, name, NULL) = symbol;
}

int cs_lsp_scope_find(const CsLspScopes* scopes, StrView name) {
    for (size_t i = scopes->lexical.len; i > 0; --i) {
        const int* symbol = strmap_get(&scopes->lexical.items[i - 1].names, name);
        if (symbol) return *symbol;
    }
    return -1;
}

void cs_lsp_labels_push(CsLspScopes* scopes, bool body_boundary) {
    LabelScope scope = {.body_boundary = body_boundary};
    strmap_init(&scope.names, sizeof(int));
    array_push(&scopes->labels, scope);
}

void cs_lsp_labels_pop(CsLspScopes* scopes) {
    strmap_free(&scopes->labels.items[--scopes->labels.len].names);
}

void cs_lsp_label_set(CsLspScopes* scopes, StrView name, int symbol) {
    // Declaration initially registers the name with the current lexical scope.
    strmap_remove(&scopes->lexical.items[scopes->lexical.len - 1].names, name, NULL);
    StrMap* names = &scopes->labels.items[scopes->labels.len - 1].names;
    *(int*)strmap_put(names, name, NULL) = symbol;
}

int cs_lsp_label_find(const CsLspScopes* scopes, StrView name) {
    for (size_t i = scopes->labels.len; i > 0; --i) {
        const LabelScope* scope = &scopes->labels.items[i - 1];
        if (scope->body_boundary) break;
        const int* symbol = strmap_get(&scope->names, name);
        if (symbol) return *symbol;
    }
    return -1;
}

typedef struct {
    CsLspBindingDecl declaration;
    Str name;
    ARRAY(CsLspBindingReference) references;
    ARRAY(const void*) writes;
} BindingRow;

struct CsLspBindings {
    ARRAY(BindingRow) rows;
    IntMap by_token;
};

CsLspBindings* cs_lsp_bindings_create(void) {
    CsLspBindings* bindings = xcalloc(1, sizeof(*bindings));
    intmap_init(&bindings->by_token, sizeof(int));
    return bindings;
}

void cs_lsp_bindings_free(CsLspBindings* bindings) {
    for (size_t i = 0; i < bindings->rows.len; ++i) {
        BindingRow* row = &bindings->rows.items[i];
        str_free(&row->name);
        array_free(&row->references);
        array_free(&row->writes);
    }
    array_free(&bindings->rows);
    intmap_free(&bindings->by_token);
    free(bindings);
}

int cs_lsp_binding_find(const CsLspBindings* bindings, const void* token) {
    if (!bindings || !token) return -1;
    const int* symbol = intmap_get(&bindings->by_token, (uintptr_t)token);
    return symbol ? *symbol : -1;
}

int cs_lsp_binding_declare(CsLspBindings* bindings, CsLspScopes* scopes, CsLspBindingDecl declaration, StrView name) {
    if (!declaration.name_token || !name.len || sv_eq_cstr(name, "_")) return -1;
    int symbol = cs_lsp_binding_find(bindings, declaration.name_token);
    if (symbol >= 0) return symbol;
    declaration.scope = cs_lsp_scope_node(scopes);
    BindingRow row = {.declaration = declaration, .name = str_from(name)};
    if (declaration.initializer) array_push(&row.writes, declaration.initializer);
    symbol = (int)bindings->rows.len;
    array_push(&bindings->rows, row);
    *(int*)intmap_put(&bindings->by_token, (uintptr_t)declaration.name_token, NULL) = symbol;
    cs_lsp_scope_set(scopes, name, symbol);
    return symbol;
}

void cs_lsp_binding_reference(CsLspBindings* bindings, const void* token, int symbol, bool write, const void* assigned) {
    if (symbol < 0) return;
    BindingRow* row = &bindings->rows.items[symbol];
    CsLspBindingReference ref = {token, write};
    array_push(&row->references, ref);
    if (write && assigned) array_push(&row->writes, assigned);
    *(int*)intmap_put(&bindings->by_token, (uintptr_t)token, NULL) = symbol;
}

size_t cs_lsp_binding_count(const CsLspBindings* bindings) {
    return bindings->rows.len;
}

CsLspLocalBindingView cs_lsp_binding_at(const CsLspBindings* bindings, size_t index) {
    const BindingRow* row = &bindings->rows.items[index];
    return (CsLspLocalBindingView){row->declaration, str_view(&row->name), row->references.items,
                             row->references.len, row->writes.items, row->writes.len};
}

static CsTreeFieldRange fields(const CsLspBindingSyntax* syntax, const void* node, unsigned id) {
    CsTreeNodeView view = syntax->nodes.view(node);
    return cs_tree_field_range(view.green, id, view.child_count);
}

static const void* field(const CsLspBindingSyntax* syntax, const void* node, unsigned id) {
    CsTreeFieldRange range = fields(syntax, node, id);
    return range.count ? syntax->nodes.child(node, range.first) : NULL;
}

static CsSyntaxKind syntax_kind(const CsLspBindingSyntax* syntax, const void* node) {
    return syntax->nodes.view(node).green->kind;
}

static int declare_token(const CsLspBindingSyntax* syntax, CsLspBindings* bindings, CsLspScopes* scopes,
                         const void* identifier, CsLspBindingDecl declaration) {
    if (!identifier) return -1;
    const CsGreenNode* green = syntax->nodes.view(identifier).green;
    if (!(green->flags & CS_GREEN_NOT_MISSING)) return -1;
    Str name = STR_INIT;
    cs_lsp_doc_token_value(green, &name);
    declaration.name_token = identifier;
    int symbol = cs_lsp_binding_declare(bindings, scopes, declaration, str_view(&name));
    str_free(&name);
    return symbol;
}

static int declare_node(const CsLspBindingSyntax* syntax, CsLspBindings* bindings, CsLspScopes* scopes,
                        const void* node, CsLspBindingDecl declaration) {
    return declare_token(syntax, bindings, scopes, field(syntax, node, syntax->identifier), declaration);
}

static void cs_lsp_predeclare_functions(const CsLspBindingSyntax* syntax, CsLspBindings* bindings, CsLspScopes* scopes,
                                 const void* container, CsLspLocalKind kind) {
    CsTreeNodeView view = syntax->nodes.view(container);
    for (size_t i = 0; i < view.child_count; ++i) {
        const void* node = syntax->nodes.child(container, i);
        if (syntax_kind(syntax, node) == K(GlobalStatement)) node = field(syntax, node, syntax->statement);
        if (!node || syntax_kind(syntax, node) != K(LocalFunctionStatement)) continue;
        CsLspBindingDecl declaration = {.kind = kind, .declaration = node, .type = field(syntax, node, syntax->return_type)};
        declare_node(syntax, bindings, scopes, node, declaration);
    }
}

static void cs_lsp_predeclare_labels(const CsLspBindingSyntax* syntax, CsLspBindings* bindings, CsLspScopes* scopes,
                              const void* block, CsLspLocalKind kind) {
    CsTreeFieldRange range = fields(syntax, block, syntax->statements);
    for (size_t i = 0; i < range.count; ++i) {
        const void* node = syntax->nodes.child(block, range.first + i);
        while (node && syntax_kind(syntax, node) == K(LabeledStatement)) {
            CsLspBindingDecl declaration = {.kind = kind, .declaration = node};
            int symbol = declare_node(syntax, bindings, scopes, node, declaration);
            if (symbol >= 0) cs_lsp_label_set(scopes, cs_lsp_binding_at(bindings, (size_t)symbol).name, symbol);
            node = field(syntax, node, syntax->statement);
        }
    }
}

static void cs_lsp_declare_parameters(const CsLspBindingSyntax* syntax, CsLspBindings* bindings, CsLspScopes* scopes,
                               const void* list, CsLspLocalKind kind) {
    if (!list) return;
    CsTreeFieldRange range = fields(syntax, list, syntax->parameters);
    for (size_t i = 0; i < range.count; ++i) {
        const void* node = syntax->nodes.child(list, range.first + i);
        if (syntax_kind(syntax, node) != K(Parameter)) continue;
        CsLspBindingDecl declaration = {
            .kind = kind, .declaration = node, .type = field(syntax, node, syntax->type),
            .initializer = field(syntax, node, syntax->default_value),
        };
        declare_node(syntax, bindings, scopes, node, declaration);
    }
}

static void cs_lsp_declare_designation(const CsLspBindingSyntax* syntax, CsLspBindings* bindings, CsLspScopes* scopes,
                                CsLspBindingDecl declaration) {
    const void* node = declaration.name_token;
    if (!node) return;
    switch (syntax_kind(syntax, node)) {
        case K(SingleVariableDesignation):
            if (!declaration.declaration) declaration.declaration = node;
            declare_node(syntax, bindings, scopes, node, declaration);
            break;
        case K(ParenthesizedVariableDesignation): {
            CsTreeFieldRange range = fields(syntax, node, syntax->variables);
            for (size_t i = 0; i < range.count; ++i) {
                CsLspBindingDecl child = {.kind = declaration.kind, .name_token = syntax->nodes.child(node, range.first + i)};
                cs_lsp_declare_designation(syntax, bindings, scopes, child);
            }
            break;
        }
    }
}


typedef struct {
    const CsLspBindingSyntax* syntax;
    CsLspBindings* bindings;
    CsLspScopes* scopes;
} Binder;

static const void* get_field(const Binder* state, const void* node, unsigned id) {
    return field(state->syntax, node, id);
}

static CsSyntaxKind get_kind(const Binder* state, const void* node) {
    return syntax_kind(state->syntax, node);
}

static bool is_token(const Binder* state, const void* node) {
    return state->syntax->nodes.view(node).green->type == CS_GREEN_TOKEN;
}

static void declare(Binder* state, CsLspLocalKind kind, const void* token, const void* node,
                    const void* type, const void* initializer) {
    CsLspBindingDecl declaration = {.kind = kind, .declaration = node, .type = type, .initializer = initializer};
    declare_token(state->syntax, state->bindings, state->scopes, token, declaration);
}

static void predeclare(Binder* state, const void* container) {
    cs_lsp_predeclare_functions(state->syntax, state->bindings, state->scopes, container, CS_LSP_LOCAL_LOCAL_FUNCTION);
}

static void declare_labels(Binder* state, const void* block) {
    cs_lsp_predeclare_labels(state->syntax, state->bindings, state->scopes, block, CS_LSP_LOCAL_LABEL);
}

static void declare_parameters(Binder* state, const void* list) {
    cs_lsp_declare_parameters(state->syntax, state->bindings, state->scopes, list, CS_LSP_LOCAL_PARAMETER);
}

static void declare_designation(Binder* state, const void* node, CsLspLocalKind kind,
                                const void* type, const void* declaration) {
    CsLspBindingDecl spec = {.kind = kind, .name_token = node, .type = type, .declaration = declaration};
    cs_lsp_declare_designation(state->syntax, state->bindings, state->scopes, spec);
}

static void visit(Binder* state, const void* n);
static void visit_parameter_defaults(Binder* state, const void* list);
static void visit_variable_declaration(Binder* state, const void* vd, CsLspLocalKind declaration_kind);

static bool is_body_owner(CsSyntaxKind kind) {
    switch (kind) {
    case K(MethodDeclaration):
    case K(ConstructorDeclaration):
    case K(DestructorDeclaration):
    case K(OperatorDeclaration):
    case K(ConversionOperatorDeclaration):
    case K(GetAccessorDeclaration):
    case K(SetAccessorDeclaration):
    case K(InitAccessorDeclaration):
    case K(AddAccessorDeclaration):
    case K(RemoveAccessorDeclaration):
    case K(UnknownAccessorDeclaration):
    case K(LocalFunctionStatement):
    case K(ParenthesizedLambdaExpression):
    case K(SimpleLambdaExpression):
    case K(AnonymousMethodExpression):
    case K(IndexerDeclaration):
    case K(PropertyDeclaration):
        return true;
    default:
        return false;
    }
}

static void visit_children(Binder* state, const void* n) {
    for (size_t i = 0; i < state->syntax->nodes.view(n).child_count; ++i) visit(state, state->syntax->nodes.child(n, i));
}

static void visit(Binder* state, const void* n) {
    if (!n || is_token(state, n)) return;
    CsSyntaxKind kind = get_kind(state, n);
    switch (kind) {
    case K(IdentifierName):
    case K(GenericName): {
        if (kind == K(GenericName)) {
            visit(state, get_field(state, n, state->syntax->type_argument_list));
        }
        const void* tok = get_field(state, n, state->syntax->identifier);
        if (!tok || get_kind(state, tok) != K(IdentifierToken)) return;
        if (cs_lsp_nonlocal_name(&state->syntax->nodes, state->syntax->names, n)) return;
        const void* parent = state->syntax->nodes.view(n).parent;
        const bool label = parent && get_kind(state, parent) == K(GotoStatement);
        Str name = STR_INIT;
        cs_lsp_doc_token_value(state->syntax->nodes.view(tok).green, &name);
        int symbol = label ? cs_lsp_label_find(state->scopes, str_view(&name))
                           : cs_lsp_scope_find(state->scopes, str_view(&name));
        str_free(&name);
        if (symbol < 0) return;
        bool write = !label && cs_lsp_pure_write(&state->syntax->nodes, state->syntax->names.left, n);
        const void* assigned = NULL;
        if (write && parent && get_kind(state, parent) == K(SimpleAssignmentExpression))
            assigned = get_field(state, parent, state->syntax->names.right);
        cs_lsp_binding_reference(state->bindings, tok, symbol, write, assigned);
        return;
    }
    case K(Block):
    case K(SwitchSection):
        cs_lsp_scope_push(state->scopes, n);
        cs_lsp_labels_push(state->scopes, false);
        predeclare(state, n);
        declare_labels(state, n);
        visit_children(state, n);
        cs_lsp_labels_pop(state->scopes);
        cs_lsp_scope_pop(state->scopes);
        return;
    case K(CompilationUnit):
        visit_children(state, n);
        return;
    case K(ClassDeclaration):
    case K(StructDeclaration):
    case K(RecordDeclaration):
    case K(RecordStructDeclaration):
    case K(InterfaceDeclaration):
        // A primary constructor's parameters are visible in the whole type.
        cs_lsp_scope_push(state->scopes, n);
        declare_parameters(state, get_field(state, n, state->syntax->parameter_list));
        for (size_t i = 0; i < state->syntax->nodes.view(n).child_count; ++i) {
            const void* c = state->syntax->nodes.child(n, i);
            if (get_kind(state, c) != K(ParameterList)) visit(state, c);
            else visit_parameter_defaults(state, c);
        }
        cs_lsp_scope_pop(state->scopes);
        return;
    case K(LocalDeclarationStatement): {
        const void* vd = get_field(state, n, state->syntax->declaration);
        bool is_using = get_field(state, n, state->syntax->using_keyword) != NULL;
        visit_variable_declaration(state, vd, is_using ? CS_LSP_LOCAL_USING_VARIABLE : CS_LSP_LOCAL_LOCAL);
        return;
    }
    case K(ForStatement):
    case K(UsingStatement):
    case K(FixedStatement): {
        cs_lsp_scope_push(state->scopes, n);
        for (size_t i = 0; i < state->syntax->nodes.view(n).child_count; ++i) {
            const void* c = state->syntax->nodes.child(n, i);
            if (get_kind(state, c) == K(VariableDeclaration)) {
                visit_variable_declaration(state, c, kind == K(UsingStatement) ? CS_LSP_LOCAL_USING_VARIABLE : CS_LSP_LOCAL_LOCAL);
            } else {
                visit(state, c);
            }
        }
        cs_lsp_scope_pop(state->scopes);
        return;
    }
    case K(ForEachStatement): {
        cs_lsp_scope_push(state->scopes, n);
        const void* expr = get_field(state, n, state->syntax->expression);
        if (expr) visit(state, expr);  // the collection is outside the variable's scope
        declare(state, CS_LSP_LOCAL_FOR_EACH_VARIABLE, get_field(state, n, state->syntax->identifier), n, get_field(state, n, state->syntax->type), expr);
        const void* body = get_field(state, n, state->syntax->statement);
        if (body) visit(state, body);
        cs_lsp_scope_pop(state->scopes);
        return;
    }
    case K(ForEachVariableStatement): {
        cs_lsp_scope_push(state->scopes, n);
        const void* expr = get_field(state, n, state->syntax->expression);
        if (expr) visit(state, expr);
        const void* var = get_field(state, n, state->syntax->variable);
        if (var) visit(state, var);
        const void* body = get_field(state, n, state->syntax->statement);
        if (body) visit(state, body);
        cs_lsp_scope_pop(state->scopes);
        return;
    }
    case K(CatchClause): {
        cs_lsp_scope_push(state->scopes, n);
        const void* decl = get_field(state, n, state->syntax->declaration);
        if (decl) declare(state, CS_LSP_LOCAL_CATCH_VARIABLE, get_field(state, decl, state->syntax->identifier), decl, get_field(state, decl, state->syntax->type), NULL);
        for (size_t i = 0; i < state->syntax->nodes.view(n).child_count; ++i) {
            const void* c = state->syntax->nodes.child(n, i);
            if (c != decl) visit(state, c);
        }
        cs_lsp_scope_pop(state->scopes);
        return;
    }
    case K(DeclarationExpression): {
        // out var x / var (a, b) = ...
        const void* type = get_field(state, n, state->syntax->type);
        const void* p = state->syntax->nodes.view(n).parent;
        CsLspLocalKind declaration_kind = (p && get_kind(state, p) == K(Argument)) ? CS_LSP_LOCAL_OUT_VARIABLE : CS_LSP_LOCAL_LOCAL;
        declare_designation(state, get_field(state, n, state->syntax->designation), declaration_kind, type, n);
        return;
    }
    case K(DeclarationPattern):
    case K(VarPattern):
    case K(RecursivePattern): {
        for (size_t i = 0; i < state->syntax->nodes.view(n).child_count; ++i) {
            const void* c = state->syntax->nodes.child(n, i);
            if (get_kind(state, c) == K(SingleVariableDesignation) ||
                get_kind(state, c) == K(ParenthesizedVariableDesignation)) {
                declare_designation(state, c, CS_LSP_LOCAL_PATTERN_VARIABLE, get_field(state, n, state->syntax->type), NULL);
            } else {
                visit(state, c);
            }
        }
        return;
    }
    case K(SwitchExpressionArm):
    case K(QueryExpression):
        cs_lsp_scope_push(state->scopes, n);
        visit_children(state, n);
        cs_lsp_scope_pop(state->scopes);
        return;
    case K(FromClause):
    case K(JoinClause): {
        for (size_t i = 0; i < state->syntax->nodes.view(n).child_count; ++i) {
            const void* c = state->syntax->nodes.child(n, i);
            if (get_kind(state, c) != K(IdentifierToken)) visit(state, c);
        }
        declare(state, CS_LSP_LOCAL_RANGE_VARIABLE, get_field(state, n, state->syntax->identifier), n, get_field(state, n, state->syntax->type),
                get_field(state, n, state->syntax->in_expression) ? get_field(state, n, state->syntax->in_expression) : get_field(state, n, state->syntax->expression));
        return;
    }
    case K(LetClause): {
        const void* e = get_field(state, n, state->syntax->expression);
        if (e) visit(state, e);
        declare(state, CS_LSP_LOCAL_RANGE_VARIABLE, get_field(state, n, state->syntax->identifier), n, NULL, e);
        return;
    }
    case K(JoinIntoClause):
    case K(QueryContinuation):
        declare(state, CS_LSP_LOCAL_RANGE_VARIABLE, get_field(state, n, state->syntax->identifier), n, NULL, NULL);
        visit_children(state, n);
        return;
    default:
        break;
    }

    if (is_body_owner(kind)) {
        cs_lsp_scope_push(state->scopes, n);
        cs_lsp_labels_push(state->scopes, true);
        if (kind == K(SimpleLambdaExpression)) {
            const void* p = get_field(state, n, state->syntax->parameter);
            if (p) declare(state, CS_LSP_LOCAL_PARAMETER, get_field(state, p, state->syntax->identifier), p, get_field(state, p, state->syntax->type), NULL);
        } else {
            declare_parameters(state, get_field(state, n, state->syntax->parameter_list));
        }
        for (size_t i = 0; i < state->syntax->nodes.view(n).child_count; ++i) {
            const void* c = state->syntax->nodes.child(n, i);
            if (get_kind(state, c) == K(ParameterList) || get_kind(state, c) == K(BracketedParameterList)) {
                visit_parameter_defaults(state, c);
            } else if (get_kind(state, c) == K(Parameter) && kind == K(SimpleLambdaExpression)) {
                continue;
            } else if (get_kind(state, c) == K(IdentifierToken)) {
                continue;
            } else {
                visit(state, c);
            }
        }
        cs_lsp_labels_pop(state->scopes);
        cs_lsp_scope_pop(state->scopes);
        return;
    }
    visit_children(state, n);
}

static void visit_parameter_defaults(Binder* state, const void* list) {
    CsTreeFieldRange range = fields(state->syntax, list, state->syntax->parameters);
    for (size_t i = 0; i < range.count; ++i) {
        const void* p = state->syntax->nodes.child(list, range.first + i);
        if (is_token(state, p)) continue;
        for (size_t j = 0; j < state->syntax->nodes.view(p).child_count; ++j) {
            const void* c = state->syntax->nodes.child(p, j);
            if (get_kind(state, c) == K(EqualsValueClause) || get_kind(state, c) == K(AttributeList)) visit(state, c);
        }
    }
}

static void visit_variable_declaration(Binder* state, const void* vd, CsLspLocalKind declaration_kind) {
    if (!vd) return;
    const void* type = get_field(state, vd, state->syntax->type);
    if (type) visit(state, type);
    CsTreeFieldRange range = fields(state->syntax, vd, state->syntax->variables);
    for (size_t i = 0; i < range.count; ++i) {
        const void* v = state->syntax->nodes.child(vd, range.first + i);
        if (get_kind(state, v) != K(VariableDeclarator)) continue;
        const void* init = get_field(state, v, state->syntax->initializer);
        const void* value = init ? get_field(state, init, state->syntax->value) : NULL;
        // C#: the variable is in scope in its own initializer (an error to read it there).
        declare(state, declaration_kind, get_field(state, v, state->syntax->identifier), v, type, value);
        for (size_t j = 0; j < state->syntax->nodes.view(v).child_count; ++j) {
            const void* c = state->syntax->nodes.child(v, j);
            if (!is_token(state, c)) visit(state, c);
        }
    }
}

void cs_lsp_bind(const CsLspBindingSyntax* syntax, CsLspBindings* bindings, const void* root) {
    Binder state = {syntax, bindings, cs_lsp_scopes_create()};
    cs_lsp_scope_push(state.scopes, root);
    predeclare(&state, root);
    visit(&state, root);
    cs_lsp_scopes_free(state.scopes);
}

const CsLspBindingSyntax cs_lsp_binding_syntax = {
    {cs_tree_positioned_view, cs_tree_positioned_child},
    CS_FIELD_Statement,
    CS_FIELD_Statements,
    CS_FIELD_Identifier,
    CS_FIELD_Type,
    CS_FIELD_ReturnType,
    CS_FIELD_Parameters,
    CS_FIELD_Default,
    CS_FIELD_Variables,
    CS_FIELD_TypeArgumentList,
    CS_FIELD_ParameterList,
    CS_FIELD_Declaration,
    CS_FIELD_UsingKeyword,
    CS_FIELD_Expression,
    CS_FIELD_Variable,
    CS_FIELD_Designation,
    CS_FIELD_InExpression,
    CS_FIELD_Parameter,
    CS_FIELD_Initializer,
    CS_FIELD_Value,
    {CS_FIELD_Type, CS_FIELD_ReturnType, CS_FIELD_ElementType, CS_FIELD_Right, CS_FIELD_Name, CS_FIELD_Left},
};
