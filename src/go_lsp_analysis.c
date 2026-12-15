#include "go_lsp_analysis.h"

#include "go_lsp_flow.h"

typedef ARRAY(GoLspBranchContext) Branches;

typedef struct Function {
    StrMap labels;
    Branches branches;
} Function;

typedef struct Resolver {
    GoLspBindings bindings;
    int scope;
    Function *function;
    const GoAstIdent *pending_label;
    GoLspFall fall;
} Resolver;

static void expr(Resolver *r, GoAstNode *node);
static void stmt(Resolver *r, GoAstNode *node);
static void stmts(Resolver *r, const GoAstNodeArray *list);

static StrView name_of(const GoAstIdent *id) {
    return str_view(&id->Name.value_);
}

static GoAstNode *unparen(GoAstNode *node) {
    return (GoAstNode *)go_ast_unparen(node);
}

static GoAstNode *as(GoAstNode *node, GoAstNodeKind kind) {
    return go_ast_node_kind(node) == kind ? node : NULL;
}

static void scope_push(Resolver *r, GoAstPos start, GoAstPos end) {
    r->scope = go_lsp_scope_push(r->bindings.scopes, r->scope, start, end);
}

static int declare(Resolver *r, GoAstIdent *id, GoLspSymKind kind, GoAstNode *decl, GoAstNode *type,
                   GoAstNode *value, int value_index) {
    return go_lsp_bind_declare(&r->bindings, r->scope, r->scope, id, kind, decl, type, value, value_index);
}

static void ref(Resolver *r, GoAstIdent *id, int symbol, bool write, bool declaration, GoAstNode *selector) {
    go_lsp_bind_ref(&r->bindings, r->scope, id, symbol, write, declaration, selector);
}

static void diag(Resolver *r, GoAstPos start, GoAstPos end, GoLspDiagSeverity severity,
                 StrView code, StrView message, bool unnecessary) {
    go_lsp_diag_push(r->bindings.diagnostics, go_lsp_source_range(r->bindings.source, start, end),
                     severity, code, message, unnecessary, false);
}

static void exprs(Resolver *r, const GoAstNodeArray *list) {
    GoAstNode *const *items = list->list_.items;
    for (size_t i = 0; i < list->list_.len; i++) expr(r, items[i]);
}

static void fields(Resolver *r, const GoAstFieldList *list) {
    if (!list) return;
    GoAstField *const *items = list->List.list_.items;
    for (size_t i = 0; i < list->List.list_.len; i++) expr(r, items[i]->Type);
}

static void declare_params(Resolver *r, const GoAstFieldList *list, GoLspSymKind kind) {
    if (!list) return;
    GoAstField *const *items = list->List.list_.items;
    for (size_t i = 0; i < list->List.list_.len; i++) {
        GoAstField *field = items[i];
        GoAstIdent *const *names = field->Names.list_.items;
        for (size_t j = 0; j < field->Names.list_.len; j++) declare(r, names[j], kind, field, field->Type, NULL, -1);
    }
}

typedef enum KeyMode { KEY_EXPR, KEY_FIELD, KEY_UNKNOWN } KeyMode;

static KeyMode key_mode(Resolver *r, GoAstNode *type, GoAstNode **element, int depth) {
    if (depth > 8) return KEY_UNKNOWN;
    type = unparen(type);
    switch (go_ast_node_kind(type)) {
    case GO_AST_MapType:
        *element = ((GoAstMapType *)type)->Value;
        return KEY_EXPR;
    case GO_AST_ArrayType:
        *element = ((GoAstArrayType *)type)->Elt;
        return KEY_EXPR;
    case GO_AST_StructType:
        return KEY_FIELD;
    case GO_AST_StarExpr:
        return key_mode(r, ((GoAstStarExpr *)type)->X, element, depth + 1);
    case GO_AST_Ident: {
        int index = go_lsp_scope_lookup(r->bindings.scopes, r->scope, name_of(type));
        if (index < 0 || r->bindings.symbols->items[index].kind != GO_LSP_SYM_TYPE) return KEY_UNKNOWN;
        return key_mode(r, r->bindings.symbols->items[index].type, element, depth + 1);
    }
    case GO_AST_IndexExpr:
        return key_mode(r, ((GoAstIndexExpr *)type)->X, element, depth + 1);
    case GO_AST_IndexListExpr:
        return key_mode(r, ((GoAstIndexListExpr *)type)->X, element, depth + 1);
    default:
        return KEY_UNKNOWN;
    }
}

static void composite_elements(Resolver *r, const GoAstCompositeLit *literal, GoAstNode *type) {
    GoAstNode *element = NULL;
    KeyMode mode = key_mode(r, type, &element, 0);
    GoAstNode *const *items = literal->Elts.list_.items;
    for (size_t i = 0; i < literal->Elts.list_.len; i++) {
        GoAstNode *value = items[i];
        GoAstKeyValueExpr *pair = as(value, GO_AST_KeyValueExpr);
        if (pair) {
            value = pair->Value;
            GoAstIdent *key = as(pair->Key, GO_AST_Ident);
            GoAstCompositeLit *nested = as(pair->Key, GO_AST_CompositeLit);
            if (key && mode == KEY_FIELD) {
                ref(r, key, -1, false, false, NULL);
            } else if (key && mode == KEY_UNKNOWN) {
                go_lsp_bind_use(&r->bindings, r->scope, key, false);
            } else if (nested && !nested->Type) {
                GoAstMapType *map = as(unparen(type), GO_AST_MapType);
                composite_elements(r, nested, map ? map->Key : NULL);
            } else {
                expr(r, pair->Key);
            }
        }
        GoAstCompositeLit *nested = as(value, GO_AST_CompositeLit);
        GoAstUnaryExpr *unary = as(value, GO_AST_UnaryExpr);
        GoAstCompositeLit *addressed = unary && unary->Op == GO_TOK_AND ? as(unary->X, GO_AST_CompositeLit) : NULL;
        if (nested && !nested->Type) {
            composite_elements(r, nested, element);
        } else if (addressed && !addressed->Type) {
            GoAstStarExpr *pointer = as(unparen(element), GO_AST_StarExpr);
            composite_elements(r, addressed, pointer ? pointer->X : element);
        } else {
            expr(r, value);
        }
    }
}

static GoAstNode *receiver_type(GoAstNode *type) {
    GoAstStarExpr *pointer = as(unparen(type), GO_AST_StarExpr);
    return pointer ? pointer->X : type;
}

static void receiver(Resolver *r, GoAstFieldList *list) {
    if (!list) return;
    GoAstField *const *items = list->List.list_.items;
    for (size_t i = 0; i < list->List.list_.len; i++) {
        GoAstField *field = items[i];
        GoAstNode *type = receiver_type(field->Type);
        GoAstIndexExpr *index = as(type, GO_AST_IndexExpr);
        GoAstIndexListExpr *indices = as(type, GO_AST_IndexListExpr);
        if (index) {
            expr(r, index->X);
            declare(r, as(index->Index, GO_AST_Ident), GO_LSP_SYM_TYPE_PARAM, field, NULL, NULL, -1);
        } else if (indices) {
            expr(r, indices->X);
            GoAstNode *const *args = indices->Indices.list_.items;
            for (size_t j = 0; j < indices->Indices.list_.len; j++) {
                declare(r, as(args[j], GO_AST_Ident), GO_LSP_SYM_TYPE_PARAM, field, NULL, NULL, -1);
            }
        } else {
            expr(r, field->Type);
        }
    }
    declare_params(r, list, GO_LSP_SYM_PARAM);
}

static void function_scope(Resolver *r, GoAstFieldList *recv, GoAstFuncType *type, GoAstBlockStmt *body,
                           GoAstPos start, GoAstPos end) {
    int saved = r->scope;
    scope_push(r, start, end);
    receiver(r, recv);
    if (type) {
        declare_params(r, type->TypeParams, GO_LSP_SYM_TYPE_PARAM);
        fields(r, type->TypeParams);
        fields(r, type->Params);
        fields(r, type->Results);
        declare_params(r, type->Params, GO_LSP_SYM_PARAM);
        declare_params(r, type->Results, GO_LSP_SYM_RESULT);
    }
    if (body) {
        Function function = {0};
        strmap_init(&function.labels, sizeof(int));
        Function *outer = r->function;
        r->function = &function;
        GoAstNode *const *items = body->List.list_.items;
        for (size_t i = 0; i < body->List.list_.len; i++) {
            go_lsp_bind_collect_labels(&r->bindings, r->scope, items[i], &function.labels);
        }
        GoLspFall fall = r->fall;
        r->fall = GO_LSP_FALL_NONE;
        stmts(r, &body->List);
        r->fall = fall;
        go_lsp_bind_check_labels(&r->bindings, &function.labels);
        r->function = outer;
        strmap_free(&function.labels);
        array_free(&function.branches);
    }
    r->scope = saved;
}

static void expr(Resolver *r, GoAstNode *node) {
    GoAstNodeKind kind = go_ast_node_kind(node);
    switch (kind) {
    case GO_AST_Ident:
        go_lsp_bind_use(&r->bindings, r->scope, node, false);
        return;
    case GO_AST_SelectorExpr: {
        GoAstSelectorExpr *sel = node;
        expr(r, sel->X);
        ref(r, sel->Sel, -1, false, false, sel->X);
        return;
    }
    case GO_AST_FuncLit: {
        GoAstFuncLit *literal = node;
        function_scope(r, NULL, literal->Type, literal->Body, go_ast_node_start(node), go_ast_node_end(node));
        return;
    }
    case GO_AST_CompositeLit: {
        GoAstCompositeLit *literal = node;
        expr(r, literal->Type);
        composite_elements(r, literal, literal->Type);
        return;
    }
    case GO_AST_StructType:
        fields(r, ((GoAstStructType *)node)->Fields);
        return;
    case GO_AST_InterfaceType: {
        GoAstFieldList *methods = ((GoAstInterfaceType *)node)->Methods;
        if (!methods) return;
        GoAstField *const *items = methods->List.list_.items;
        for (size_t i = 0; i < methods->List.list_.len; i++) {
            GoAstField *field = items[i];
            GoAstFuncType *type = as(field->Type, GO_AST_FuncType);
            if (type && field->Names.list_.len) {
                fields(r, type->Params);
                fields(r, type->Results);
            } else {
                expr(r, field->Type);
            }
        }
        return;
    }
    case GO_AST_FuncType: {
        GoAstFuncType *type = node;
        fields(r, type->TypeParams);
        fields(r, type->Params);
        fields(r, type->Results);
        return;
    }
    default: {
        GoAstChildCursor cursor = go_ast_child_cursor(node, kind, go_ast_read_child_field);
        GoAstNode *child;
        while ((child = go_ast_child_next(&cursor))) expr(r, child);
        return;
    }
    }
}

static void stmts(Resolver *r, const GoAstNodeArray *list) {
    bool reported = false;
    GoLspFall outer = r->fall;
    size_t last = go_lsp_flow_statement_count(list);
    GoAstNode *const *items = list->list_.items;
    for (size_t i = 0; i < list->list_.len; i++) {
        r->fall = i + 1 == last ? outer : GO_LSP_FALL_NONE;
        stmt(r, items[i]);
        if (!reported && i + 1 < list->list_.len && go_lsp_flow_unreachable(items[i], items[i + 1])) {
            GoAstNode *next = items[i + 1];
            diag(r, go_ast_node_start(next), go_ast_node_end(next), GO_LSP_DIAG_WARNING,
                 SV_LIT("unreachable"), SV_LIT("unreachable code"), true);
            reported = true;
        }
    }
    r->fall = outer;
}

static void branch(Resolver *r, GoAstBranchStmt *branch) {
    if (branch->Tok_ == GO_TOK_FALLTHROUGH) {
        go_lsp_flow_check_branch(r->bindings.diagnostics, r->bindings.source, branch, r->fall, NULL, 0);
        return;
    }
    Function *function = r->function;
    if (!function || !go_lsp_bind_branch_label(&r->bindings, r->scope, branch, &function->labels)) return;
    go_lsp_flow_check_branch(r->bindings.diagnostics, r->bindings.source, branch, r->fall,
                             function->branches.items, function->branches.len);
}

static void write(Resolver *r, GoAstIdent *id) {
    if (sv_eq_cstr(name_of(id), "_")) ref(r, id, -1, true, false, NULL);
    else go_lsp_bind_use(&r->bindings, r->scope, id, true);
}

static GoAstNode *value_for(const GoAstNodeArray *values, size_t names, size_t i, int *index) {
    GoAstNode *const *items = values->list_.items;
    *index = -1;
    if (values->list_.len == names) return items[i];
    if (values->list_.len != 1) return NULL;
    *index = (int)i;
    return items[0];
}

static void assignment(Resolver *r, GoAstAssignStmt *assign) {
    exprs(r, &assign->Rhs);
    GoAstNode *const *lhs = assign->Lhs.list_.items;
    if (assign->Tok_ == GO_TOK_DEFINE) {
        bool any_new = false;
        for (size_t i = 0; i < assign->Lhs.list_.len; i++) {
            GoAstIdent *id = as(lhs[i], GO_AST_Ident);
            if (!id) {
                expr(r, lhs[i]);
            } else if (sv_eq_cstr(name_of(id), "_") ||
                       go_lsp_scope_get(&r->bindings.scopes->items[r->scope], name_of(id)) >= 0) {
                write(r, id);
            } else {
                any_new = true;
                int index;
                GoAstNode *value = value_for(&assign->Rhs, assign->Lhs.list_.len, i, &index);
                declare(r, id, GO_LSP_SYM_VAR, assign, NULL, value, index);
            }
        }
        if (!any_new) {
            diag(r, assign->TokPos, assign->TokPos + 2, GO_LSP_DIAG_ERROR,
                 SV_LIT("no-new-variables"), SV_LIT("no new variables on left side of :="), false);
        }
    } else if (assign->Tok_ == GO_TOK_ASSIGN) {
        for (size_t i = 0; i < assign->Lhs.list_.len; i++) {
            GoAstIdent *id = as(lhs[i], GO_AST_Ident);
            if (id) write(r, id);
            else expr(r, lhs[i]);
        }
        go_lsp_flow_check_self_assign(r->bindings.diagnostics, r->bindings.source, assign);
    } else {
        exprs(r, &assign->Lhs);
    }
}

static GoAstCommentGroup *decl_doc(const GoAstGenDecl *group, GoAstCommentGroup *doc) {
    return doc ? doc : group->Doc;
}

static void declare_values(Resolver *r, GoAstValueSpec *spec, GoLspSymKind kind, GoAstCommentGroup *doc) {
    GoAstIdent *const *names = spec->Names.list_.items;
    for (size_t i = 0; i < spec->Names.list_.len; i++) {
        int index;
        GoAstNode *value = value_for(&spec->Values, spec->Names.list_.len, i, &index);
        int symbol = declare(r, names[i], kind, spec, spec->Type, value, index);
        if (symbol >= 0) r->bindings.symbols->items[symbol].doc = doc;
    }
}

static void gen_decl(Resolver *r, GoAstGenDecl *group, bool top) {
    GoAstNode *const *specs = group->Specs.list_.items;
    GoLspSymKind kind = group->Tok_ == GO_TOK_CONST ? GO_LSP_SYM_CONST : GO_LSP_SYM_VAR;
    for (size_t i = 0; i < group->Specs.list_.len; i++) {
        GoAstValueSpec *value = as(specs[i], GO_AST_ValueSpec);
        GoAstTypeSpec *type = as(specs[i], GO_AST_TypeSpec);
        if (value) {
            expr(r, value->Type);
            exprs(r, &value->Values);
            if (!top) declare_values(r, value, kind, NULL);
        } else if (type) {
            if (!top) declare(r, type->Name, GO_LSP_SYM_TYPE, type, type->Type, NULL, -1);
            int saved = r->scope;
            if (type->TypeParams) {
                scope_push(r, go_ast_node_start(type), go_ast_node_end(type));
                declare_params(r, type->TypeParams, GO_LSP_SYM_TYPE_PARAM);
                fields(r, type->TypeParams);
            }
            expr(r, type->Type);
            r->scope = saved;
        }
    }
}

static void branch_push(Resolver *r, GoAstNodeKind kind, const GoAstIdent *label) {
    if (!r->function) return;
    GoLspBranchContext context = {kind, label};
    array_push(&r->function->branches, context);
}

static void branch_pop(Resolver *r) {
    if (r->function) r->function->branches.len--;
}

static int switch_symbol(Resolver *r, GoAstNode *node, GoAstIdent **id) {
    GoAstAssignStmt *assign = as(node, GO_AST_AssignStmt);
    if (!assign || assign->Lhs.list_.len != 1 || assign->Rhs.list_.len != 1) {
        stmt(r, node);
        return -1;
    }
    GoAstNode *const *lhs = assign->Lhs.list_.items;
    GoAstNode *const *rhs = assign->Rhs.list_.items;
    expr(r, rhs[0]);
    *id = as(lhs[0], GO_AST_Ident);
    if (!*id || sv_eq_cstr(name_of(*id), "_")) return -1;
    GoLspSym symbol = go_lsp_sym_init(GO_LSP_SYM_TYPE_SWITCH);
    symbol.pos = (*id)->NamePos;
    symbol.decl = assign;
    symbol.value = rhs[0];
    symbol.local = true;
    symbol.scope = r->scope;
    int index = go_lsp_symbol_push(r->bindings.symbols, symbol, name_of(*id), (StrView){0});
    ref(r, *id, index, false, true, NULL);
    return index;
}

static void switch_stmt(Resolver *r, GoAstNode *node, GoAstNodeKind kind, const GoAstIdent *label) {
    int saved = r->scope;
    scope_push(r, go_ast_node_start(node), go_ast_node_end(node));
    GoAstBlockStmt *body;
    GoAstIdent *id = NULL;
    int symbol = -1;
    if (kind == GO_AST_TypeSwitchStmt) {
        GoAstTypeSwitchStmt *chosen = node;
        stmt(r, chosen->Init);
        body = chosen->Body;
        symbol = switch_symbol(r, chosen->Assign, &id);
    } else {
        GoAstSwitchStmt *chosen = node;
        stmt(r, chosen->Init);
        expr(r, chosen->Tag);
        body = chosen->Body;
    }
    branch_push(r, kind, label);
    GoLspFall fall = r->fall;
    GoAstNode *const *clauses = body->List.list_.items;
    for (size_t i = 0; i < body->List.list_.len; i++) {
        GoAstCaseClause *clause = as(clauses[i], GO_AST_CaseClause);
        if (!clause) continue;
        exprs(r, &clause->List);
        int outer = r->scope;
        scope_push(r, clause->Colon, go_ast_node_end(clause));
        if (symbol >= 0) go_lsp_scope_set(&r->bindings.scopes->items[r->scope], name_of(id), symbol);
        r->fall = kind == GO_AST_TypeSwitchStmt ? GO_LSP_FALL_TYPE_SWITCH :
                  i + 1 == body->List.list_.len ? GO_LSP_FALL_FINAL : GO_LSP_FALL_OK;
        stmts(r, &clause->Body);
        r->scope = outer;
    }
    r->fall = fall;
    branch_pop(r);
    r->scope = saved;
    if (symbol >= 0 && !r->bindings.symbols->items[symbol].used && body->List.list_.len) {
        Str message = str_from(name_of(id));
        str_append_cstr(&message, " declared and not used");
        diag(r, id->NamePos, go_ast_node_end(id), GO_LSP_DIAG_ERROR, SV_LIT("unused-variable"), str_view(&message), true);
        str_free(&message);
    }
}

static void select_stmt(Resolver *r, GoAstSelectStmt *select, const GoAstIdent *label) {
    branch_push(r, GO_AST_SelectStmt, label);
    GoLspFall fall = r->fall;
    r->fall = GO_LSP_FALL_NONE;
    GoAstNode *const *clauses = select->Body->List.list_.items;
    for (size_t i = 0; i < select->Body->List.list_.len; i++) {
        GoAstCommClause *clause = as(clauses[i], GO_AST_CommClause);
        if (!clause) continue;
        int saved = r->scope;
        scope_push(r, clause->Case, go_ast_node_end(clause));
        stmt(r, clause->Comm);
        stmts(r, &clause->Body);
        r->scope = saved;
    }
    r->fall = fall;
    branch_pop(r);
}

static void loop_body(Resolver *r, GoAstNodeKind kind, const GoAstIdent *label, GoAstBlockStmt *body) {
    branch_push(r, kind, label);
    GoLspFall fall = r->fall;
    r->fall = GO_LSP_FALL_NONE;
    stmt(r, body);
    r->fall = fall;
    branch_pop(r);
}

static void range_stmt(Resolver *r, GoAstRangeStmt *range, const GoAstIdent *label) {
    int saved = r->scope;
    expr(r, range->X);
    scope_push(r, range->For, go_ast_node_end(range));
    GoAstNode *values[] = {range->Key, range->Value};
    for (size_t i = 0; i < 2; i++) {
        GoAstIdent *id = as(values[i], GO_AST_Ident);
        if (range->Tok_ == GO_TOK_DEFINE && id) {
            int index = declare(r, id, GO_LSP_SYM_VAR, range, NULL, range->X, -1);
            if (index < 0) {
                ref(r, id, -1, true, false, NULL);
            } else if (!i) {
                r->bindings.symbols->items[index].range_key = true;
            } else {
                r->bindings.symbols->items[index].range_value = true;
            }
        } else if (range->Tok_ == GO_TOK_ASSIGN && id) {
            write(r, id);
        } else {
            expr(r, values[i]);
        }
    }
    loop_body(r, GO_AST_RangeStmt, label, range->Body);
    r->scope = saved;
}

static void stmt(Resolver *r, GoAstNode *node) {
    if (!node) return;
    const GoAstIdent *label = r->pending_label;
    r->pending_label = NULL;
    GoAstNodeKind kind = go_ast_node_kind(node);
    switch (kind) {
    case GO_AST_DeclStmt: {
        GoAstGenDecl *group = as(((GoAstDeclStmt *)node)->Decl, GO_AST_GenDecl);
        if (group) gen_decl(r, group, false);
        break;
    }
    case GO_AST_LabeledStmt: {
        GoAstLabeledStmt *labeled = node;
        r->pending_label = labeled->Label;
        stmt(r, labeled->Stmt);
        r->pending_label = NULL;
        break;
    }
    case GO_AST_ExprStmt:
        expr(r, ((GoAstExprStmt *)node)->X);
        break;
    case GO_AST_SendStmt: {
        GoAstSendStmt *send = node;
        expr(r, send->Chan);
        expr(r, send->Value);
        break;
    }
    case GO_AST_IncDecStmt:
        expr(r, ((GoAstIncDecStmt *)node)->X);
        break;
    case GO_AST_AssignStmt:
        assignment(r, node);
        break;
    case GO_AST_GoStmt:
        expr(r, ((GoAstGoStmt *)node)->Call);
        break;
    case GO_AST_DeferStmt:
        expr(r, ((GoAstDeferStmt *)node)->Call);
        break;
    case GO_AST_ReturnStmt:
        exprs(r, &((GoAstReturnStmt *)node)->Results);
        break;
    case GO_AST_BranchStmt:
        branch(r, node);
        break;
    case GO_AST_BlockStmt: {
        GoAstBlockStmt *block = node;
        int saved = r->scope;
        scope_push(r, block->Lbrace, go_ast_node_end(block));
        stmts(r, &block->List);
        r->scope = saved;
        break;
    }
    case GO_AST_IfStmt: {
        GoAstIfStmt *conditional = node;
        int saved = r->scope;
        scope_push(r, conditional->If, go_ast_node_end(conditional));
        stmt(r, conditional->Init);
        expr(r, conditional->Cond);
        GoLspFall fall = r->fall;
        r->fall = GO_LSP_FALL_NONE;
        stmt(r, conditional->Body);
        stmt(r, conditional->Else);
        r->fall = fall;
        r->scope = saved;
        break;
    }
    case GO_AST_SwitchStmt:
    case GO_AST_TypeSwitchStmt:
        switch_stmt(r, node, kind, label);
        break;
    case GO_AST_SelectStmt:
        select_stmt(r, node, label);
        break;
    case GO_AST_ForStmt: {
        GoAstForStmt *loop = node;
        int saved = r->scope;
        scope_push(r, loop->For, go_ast_node_end(loop));
        stmt(r, loop->Init);
        expr(r, loop->Cond);
        stmt(r, loop->Post);
        loop_body(r, kind, label, loop->Body);
        r->scope = saved;
        break;
    }
    case GO_AST_RangeStmt:
        range_stmt(r, node, label);
        break;
    default:
        break;
    }
}

static void package_declarations(Resolver *r, const GoAstFile *file) {
    GoAstNode *const *decls = file->Decls.list_.items;
    for (size_t i = 0; i < file->Decls.list_.len; i++) {
        GoAstFuncDecl *function = as(decls[i], GO_AST_FuncDecl);
        GoAstGenDecl *group = as(decls[i], GO_AST_GenDecl);
        if (function && !function->Recv) {
            StrView name = name_of(function->Name);
            if (sv_eq_cstr(name, "init") || sv_eq_cstr(name, "_")) {
                ref(r, function->Name, -1, false, true, NULL);
            } else {
                int symbol = declare(r, function->Name, GO_LSP_SYM_FUNC, function, function->Type, NULL, -1);
                if (symbol >= 0) r->bindings.symbols->items[symbol].doc = function->Doc;
            }
        } else if (group) {
            GoAstNode *const *specs = group->Specs.list_.items;
            GoLspSymKind kind = group->Tok_ == GO_TOK_CONST ? GO_LSP_SYM_CONST : GO_LSP_SYM_VAR;
            for (size_t j = 0; j < group->Specs.list_.len; j++) {
                GoAstValueSpec *value = as(specs[j], GO_AST_ValueSpec);
                GoAstTypeSpec *type = as(specs[j], GO_AST_TypeSpec);
                if (value) {
                    declare_values(r, value, kind, decl_doc(group, value->Doc));
                } else if (type) {
                    int symbol = declare(r, type->Name, GO_LSP_SYM_TYPE, type, type->Type, NULL, -1);
                    if (symbol >= 0) r->bindings.symbols->items[symbol].doc = decl_doc(group, type->Doc);
                }
            }
        }
    }
}

static void package_methods(Resolver *r, const GoAstFile *file) {
    GoAstNode *const *decls = file->Decls.list_.items;
    for (size_t i = 0; i < file->Decls.list_.len; i++) {
        GoAstFuncDecl *function = as(decls[i], GO_AST_FuncDecl);
        if (!function || !function->Recv || !function->Recv->List.list_.len) continue;
        GoAstField *const *recv = function->Recv->List.list_.items;
        GoAstNode *type = receiver_type(recv[0]->Type);
        GoAstIndexExpr *index = as(type, GO_AST_IndexExpr);
        if (index) type = index->X;
        GoAstIndexListExpr *indices = as(type, GO_AST_IndexListExpr);
        if (indices) type = indices->X;
        GoAstIdent *owner = as(type, GO_AST_Ident);
        GoLspSym symbol = go_lsp_sym_init(GO_LSP_SYM_METHOD);
        symbol.pos = function->Name->NamePos;
        symbol.decl = function;
        symbol.type = function->Type;
        symbol.doc = function->Doc;
        int id = go_lsp_symbol_push(r->bindings.symbols, symbol, name_of(function->Name),
                                    owner ? name_of(owner) : (StrView){0});
        ref(r, function->Name, id, false, true, NULL);
    }
}

void go_lsp_analysis_init(GoLspAnalysis *analysis, const StrView *lines, size_t count, StrView path) {
    *analysis = (GoLspAnalysis){0};
    go_lsp_source_init(&analysis->source, lines, count);
    GoAstFile *file = analysis->source.parse.file;
    bool host = go_lsp_builds_on_host(file, path);
    GoAstPos end = (GoAstPos)analysis->source.text.len + 2;
    int package = go_lsp_scope_push(&analysis->scopes, -1, 0, end);
    analysis->file_scope = go_lsp_scope_push(&analysis->scopes, package, 0, end);
    Resolver r = {
        .bindings = {&analysis->source, &analysis->scopes, &analysis->syms, &analysis->refs, &analysis->diagnostics,
                     package, analysis->file_scope},
        .scope = package,
    };
    GoAstImportSpec *const *imports = file->Imports.list_.items;
    for (size_t i = 0; i < file->Imports.list_.len; i++) {
        GoLspImport *import = go_lsp_import_push(&analysis->imports, imports[i]);
        if (import) go_lsp_bind_import(&r.bindings, import);
    }

    package_declarations(&r, file);
    package_methods(&r, file);

    GoAstNode *const *decls = file->Decls.list_.items;
    for (size_t i = 0; i < file->Decls.list_.len; i++) {
        r.scope = analysis->file_scope;
        GoAstFuncDecl *function = as(decls[i], GO_AST_FuncDecl);
        GoAstGenDecl *group = as(decls[i], GO_AST_GenDecl);
        if (function) {
            function_scope(&r, function->Recv, function->Type, function->Body,
                           go_ast_node_start(function), go_ast_node_end(function));
            go_lsp_flow_check_return(&analysis->diagnostics, &analysis->source, function->Type, function->Body);
        } else if (group && group->Tok_ != GO_TOK_IMPORT) {
            gen_decl(&r, group, true);
        }
    }
    for (size_t i = 0; i < file->Decls.list_.len; i++) {
        go_lsp_flow_check_literals(&analysis->diagnostics, &analysis->source, decls[i]);
    }

    go_lsp_refs_sort(&analysis->refs);
    go_lsp_bind_check_diagnostics(&r.bindings, &analysis->imports, host);
    go_lsp_diags_finish(&analysis->diagnostics, &analysis->source);
}

void go_lsp_analysis_free(GoLspAnalysis *analysis) {
    go_lsp_diags_free(&analysis->diagnostics);
    go_lsp_imports_free(&analysis->imports);
    go_lsp_refs_free(&analysis->refs);
    go_lsp_symbols_free(&analysis->syms);
    go_lsp_scopes_free(&analysis->scopes);
    go_lsp_source_free(&analysis->source);
    *analysis = (GoLspAnalysis){0};
}
