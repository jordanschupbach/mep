#include "go_lsp_navigation.h"

#include "base/sort.h"
#include "go_lsp_types.h"
#include "go_token.h"

static const GoLspRef *ref_at(const GoLspAnalysis *analysis, int line, int col) {
    return go_lsp_ref_at(analysis->refs.items, analysis->refs.len, go_lsp_source_pos(&analysis->source, line, col));
}

static GoLspSourceRange node_range(const GoLspSource *source, const GoAstNode *node) {
    return go_lsp_source_range(source, go_ast_node_start(node), go_ast_node_end(node));
}

static GoLspSourceRange ref_range(const GoLspSource *source, const GoLspRef *ref) {
    return go_lsp_source_range(source, ref->pos, ref->pos + ref->len);
}

static GoAstPos decl_pos(const GoLspAnalysis *analysis, const GoLspRef *ref) {
    if (ref->sym >= 0) return analysis->syms.items[ref->sym].pos;
    return ref->selector_base ? go_lsp_selector_declaration(analysis, ref) : 0;
}

bool go_lsp_definition(const GoLspAnalysis *analysis, int line, int col,
                       GoLspSourceRange *range) {
    const GoLspRef *ref = ref_at(analysis, line, col);
    if (!ref) return false;
    GoAstPos pos = decl_pos(analysis, ref);
    if (!pos) return false;
    int len = ref->len;
    if (ref->sym >= 0) {
        const GoLspSym *sym = &analysis->syms.items[ref->sym];
        if (sym->kind == GO_LSP_SYM_IMPORT && go_ast_node_kind(sym->decl) == GO_AST_ImportSpec) {
            *range = node_range(&analysis->source, sym->decl);
            return true;
        }
        len = (int)sym->name.len;
    }
    *range = go_lsp_source_range(&analysis->source, pos, pos + len);
    return true;
}

static void add_reference(GoLspReferenceRanges *out, GoLspSourceRange range, bool definition) {
    GoLspReferenceRange entry = {range, definition};
    array_push(out, entry);
}

void go_lsp_references(const GoLspAnalysis *analysis, int line, int col,
                       GoLspReferenceRanges *out) {
    out->len = 0;
    const GoLspRef *ref = ref_at(analysis, line, col);
    if (!ref) return;
    if (ref->sym >= 0) {
        for (size_t i = 0; i < analysis->refs.len; i++) {
            const GoLspRef *entry = &analysis->refs.items[i];
            if (entry->sym == ref->sym) add_reference(out, ref_range(&analysis->source, entry), entry->decl);
        }
        if (analysis->syms.items[ref->sym].kind != GO_LSP_SYM_METHOD) return;
    }
    GoAstPos target = decl_pos(analysis, ref);
    if (!target) return;
    if (ref->sym < 0) {
        add_reference(out, go_lsp_source_range(&analysis->source, target, target + ref->len), true);
    }
    StrView name = str_view(&ref->ident->Name.value_);
    for (size_t i = 0; i < analysis->refs.len; i++) {
        const GoLspRef *entry = &analysis->refs.items[i];
        if (!entry->selector_base || !sv_eq(str_view(&entry->ident->Name.value_), name) ||
            decl_pos(analysis, entry) != target) continue;
        add_reference(out, ref_range(&analysis->source, entry), false);
    }
}

void go_lsp_reference_ranges_free(GoLspReferenceRanges *ranges) {
    array_free(ranges);
}

static bool renamable(const GoLspSym *sym) {
    if (!sym->local) return false;
    switch (sym->kind) {
    case GO_LSP_SYM_VAR: case GO_LSP_SYM_CONST: case GO_LSP_SYM_TYPE: case GO_LSP_SYM_PARAM:
    case GO_LSP_SYM_RESULT: case GO_LSP_SYM_LABEL: case GO_LSP_SYM_TYPE_PARAM: case GO_LSP_SYM_TYPE_SWITCH:
        return true;
    default:
        return false;
    }
}

const GoLspRef *go_lsp_prepare_rename(const GoLspAnalysis *analysis, int line, int col) {
    const GoLspRef *ref = ref_at(analysis, line, col);
    return ref && ref->sym >= 0 && renamable(&analysis->syms.items[ref->sym]) ? ref : NULL;
}

static bool would_shadow(const GoLspScopes *scopes, const GoLspRef *entry, int scope, StrView name) {
    if (entry->decl) return false;
    for (int block = entry->scope; block >= 0 && block != scope; block = scopes->items[block].parent) {
        if (go_lsp_scope_get(&scopes->items[block], name) >= 0) return true;
    }
    return false;
}

bool go_lsp_rename(const GoLspAnalysis *analysis, int line, int col, StrView name, GoLspRenameRanges *out, Str *error) {
    out->len = 0;
    str_clear(error);
    const GoLspRef *ref = ref_at(analysis, line, col);
    if (!ref || ref->sym < 0) {
        str_append_cstr(error, "no symbol to rename here");
        return false;
    }
    const GoLspSym *sym = &analysis->syms.items[ref->sym];
    if (!renamable(sym)) {
        if (sym->local) {
            str_append_cstr(error, "only local names can be renamed");
        } else {
            str_append(error, str_view(&sym->name));
            str_append_cstr(error, " is visible in the whole package; renaming it in one file would miss the others");
        }
        return false;
    }
    if (!go_token_is_identifier(name)) {
        str_push(error, '"');
        str_append(error, name);
        str_append_cstr(error, "\" is not a valid Go identifier");
        return false;
    }
    if (sym->scope >= 0 && go_lsp_scope_get(&analysis->scopes.items[sym->scope], name) >= 0) {
        str_append(error, name);
        str_append_cstr(error, " is already declared in this block");
        return false;
    }
    for (size_t i = 0; i < analysis->refs.len; i++) {
        const GoLspRef *entry = &analysis->refs.items[i];
        if (entry->sym != ref->sym) continue;
        if (would_shadow(&analysis->scopes, entry, sym->scope, name)) {
            str_appendf(error, "renaming would make a use at line %d refer to another ",
                        go_lsp_source_physical_line(&analysis->source, entry->pos));
            str_append(error, name);
            out->len = 0;
            return false;
        }
        array_push(out, ref_range(&analysis->source, entry));
    }
    return true;
}

void go_lsp_rename_ranges_free(GoLspRenameRanges *ranges) {
    array_free(ranges);
}

static StrView node_text(const GoLspSource *source, const GoAstNode *node) {
    return go_lsp_source_slice(source, go_ast_node_start(node), go_ast_node_end(node));
}

static StrView name_of(const GoAstIdent *id) {
    return str_view(&id->Name.value_);
}

static int outline_add(const GoLspSource *source, GoLspOutline *out, StrView name, Str detail,
                       GoLspOutlineKind kind, const GoAstNode *node, const GoAstIdent *id, int parent) {
    GoLspSourceRange range = node_range(source, node);
    GoLspOutlineEntry entry = {str_from(name), detail, kind, range, id ? node_range(source, id) : range, parent};
    int index = (int)out->len;
    array_push(out, entry);
    return index;
}

static void outline_members(const GoLspSource *source, GoLspOutline *out, const GoAstNode *type, int parent) {
    const GoAstFieldList *fields;
    GoLspOutlineKind named, embedded;
    switch (go_ast_node_kind(type)) {
    case GO_AST_StructType:
        fields = ((const GoAstStructType *)type)->Fields;
        named = embedded = GO_LSP_OUTLINE_FIELD;
        break;
    case GO_AST_InterfaceType:
        fields = ((const GoAstInterfaceType *)type)->Methods;
        named = GO_LSP_OUTLINE_METHOD;
        embedded = GO_LSP_OUTLINE_INTERFACE;
        break;
    default:
        return;
    }
    if (!fields) return;
    GoAstField *const *items = fields->List.list_.items;
    for (size_t i = 0; i < fields->List.list_.len; i++) {
        const GoAstField *field = items[i];
        StrView detail = node_text(source, field->Type);
        if (!field->Names.list_.len) outline_add(source, out, detail, (Str){0}, embedded, field, NULL, parent);
        GoAstIdent *const *names = field->Names.list_.items;
        for (size_t j = 0; j < field->Names.list_.len; j++) {
            outline_add(source, out, name_of(names[j]), str_from(detail), named, field, names[j], parent);
        }
    }
}

static void outline_function(const GoLspSource *source, GoLspOutline *out, const GoAstFuncDecl *function) {
    Str name = STR_INIT;
    GoLspOutlineKind kind = GO_LSP_OUTLINE_FUNCTION;
    if (function->Recv && function->Recv->List.list_.len) {
        GoAstField *const *fields = function->Recv->List.list_.items;
        const GoAstNode *type = fields[0]->Type;
        bool pointer = go_ast_node_kind(type) == GO_AST_StarExpr;
        if (pointer) type = ((const GoAstStarExpr *)type)->X;
        if (go_ast_node_kind(type) == GO_AST_IndexExpr) type = ((const GoAstIndexExpr *)type)->X;
        if (go_ast_node_kind(type) == GO_AST_IndexListExpr) type = ((const GoAstIndexListExpr *)type)->X;
        str_append_cstr(&name, pointer ? "(*" : "(");
        str_append(&name, type ? node_text(source, type) : SV_LIT("?"));
        str_append_cstr(&name, ").");
        kind = GO_LSP_OUTLINE_METHOD;
    }
    str_append(&name, name_of(function->Name));
    StrView detail;
    if (function->Recv) {
        GoAstPos start = function->Type->Params ? go_ast_node_start(function->Type->Params) : go_ast_node_start(function->Name);
        detail = go_lsp_source_slice(source, start, go_ast_node_end(function->Type));
    } else {
        StrView sig = node_text(source, function->Type);
        size_t offset = function->Type->TypeParams ?
            (size_t)(go_ast_node_end(function->Type->TypeParams) - go_ast_node_start(function->Type)) : 4;
        size_t paren = sv_find(sv_tail(sig, offset), SV_LIT("("), 0);
        detail = paren == SV_NPOS ? sig : sv_tail(sig, offset + paren);
    }
    outline_add(source, out, str_view(&name), str_from(detail), kind, function, function->Name, -1);
    str_free(&name);
}

static void outline_type(const GoLspSource *source, GoLspOutline *out, const GoAstTypeSpec *type) {
    GoLspOutlineKind kind = GO_LSP_OUTLINE_CLASS;
    StrView detail = node_text(source, type->Type);
    if (go_ast_node_kind(type->Type) == GO_AST_StructType) {
        kind = GO_LSP_OUTLINE_STRUCT;
        detail = SV_LIT("struct");
    } else if (go_ast_node_kind(type->Type) == GO_AST_InterfaceType) {
        kind = GO_LSP_OUTLINE_INTERFACE;
        detail = SV_LIT("interface");
    }
    Str label = STR_INIT;
    if (detail.len > 60) {
        str_append(&label, sv_sub(detail, 0, 57));
        str_append_cstr(&label, "...");
    } else {
        str_append(&label, detail);
    }
    int parent = outline_add(source, out, name_of(type->Name), label, kind, type, type->Name, -1);
    outline_members(source, out, type->Type, parent);
}

static void outline_values(const GoLspSource *source, GoLspOutline *out, const GoAstGenDecl *group,
                           const GoAstValueSpec *value) {
    GoLspOutlineKind kind = group->Tok_ == GO_TOK_CONST ? GO_LSP_OUTLINE_CONSTANT : GO_LSP_OUTLINE_VARIABLE;
    const GoAstNode *whole = group->Specs.list_.len == 1 ? (const GoAstNode *)group : value;
    GoAstIdent *const *names = value->Names.list_.items;
    StrView detail = value->Type ? node_text(source, value->Type) : (StrView){0};
    for (size_t i = 0; i < value->Names.list_.len; i++) {
        StrView name = name_of(names[i]);
        if (!sv_eq_cstr(name, "_")) outline_add(source, out, name, str_from(detail), kind, whole, names[i], -1);
    }
}

void go_lsp_outline_free(GoLspOutline *outline) {
    for (size_t i = 0; i < outline->len; i++) {
        str_free(&outline->items[i].name);
        str_free(&outline->items[i].detail);
    }
    array_free(outline);
}

void go_lsp_outline(const GoLspAnalysis *analysis, GoLspOutline *out) {
    go_lsp_outline_free(out);
    const GoLspSource *source = &analysis->source;
    const GoAstNodeArray *decls = &source->parse.file->Decls;
    GoAstNode *const *nodes = decls->list_.items;
    for (size_t i = 0; i < decls->list_.len; i++) {
        GoAstNodeKind kind = go_ast_node_kind(nodes[i]);
        if (kind == GO_AST_FuncDecl) {
            outline_function(source, out, nodes[i]);
        } else if (kind == GO_AST_GenDecl) {
            const GoAstGenDecl *group = nodes[i];
            GoAstNode *const *specs = group->Specs.list_.items;
            for (size_t j = 0; j < group->Specs.list_.len; j++) {
                switch (go_ast_node_kind(specs[j])) {
                case GO_AST_TypeSpec: outline_type(source, out, specs[j]); break;
                case GO_AST_ValueSpec: outline_values(source, out, group, specs[j]); break;
                default: break;
                }
            }
        }
    }
}

typedef struct FoldCollector {
    const GoLspSource *source;
    GoLspFoldRanges *out;
    IntMap starts;
} FoldCollector;

static void fold_lines(FoldCollector *collector, int start, int end, const char *kind) {
    bool added;
    intmap_put(&collector->starts, (uint64_t)start, &added);
    if (added) {
        GoLspFoldRange range = {start, end, kind};
        array_push(collector->out, range);
    }
}

static void fold_positions(FoldCollector *collector, GoAstPos start, GoAstPos end, const char *kind) {
    if (!start || !end) return;
    int first = go_lsp_source_physical_line(collector->source, start);
    int last = go_lsp_source_physical_line(collector->source, end);
    if (last - 1 > first) fold_lines(collector, first - 1, last - 2, kind);
}

static void fold_clause(FoldCollector *collector, GoAstPos colon, const GoAstNodeArray *body) {
    if (!body->list_.len) return;
    GoAstNode *const *items = body->list_.items;
    fold_positions(collector, colon, go_ast_node_end(items[body->list_.len - 1]) + 1, "");
}

static void fold_walk(FoldCollector *collector, GoAstNode *node) {
    GoAstNodeKind kind = go_ast_node_kind(node);
    switch (kind) {
    case GO_AST_BlockStmt: {
        const GoAstBlockStmt *stmt = node;
        fold_positions(collector, stmt->Lbrace, stmt->Rbrace, "");
        break;
    }
    case GO_AST_CompositeLit: {
        const GoAstCompositeLit *literal = node;
        fold_positions(collector, literal->Lbrace, literal->Rbrace, "");
        break;
    }
    case GO_AST_FieldList: {
        const GoAstFieldList *fields = node;
        fold_positions(collector, fields->Opening, fields->Closing, "");
        break;
    }
    case GO_AST_CallExpr: {
        const GoAstCallExpr *call = node;
        fold_positions(collector, call->Lparen, call->Rparen, "");
        break;
    }
    case GO_AST_GenDecl: {
        const GoAstGenDecl *decl = node;
        fold_positions(collector, decl->Lparen, decl->Rparen, decl->Tok_ == GO_TOK_IMPORT ? "imports" : "");
        break;
    }
    case GO_AST_CaseClause: {
        const GoAstCaseClause *clause = node;
        fold_clause(collector, clause->Colon, &clause->Body);
        break;
    }
    case GO_AST_CommClause: {
        const GoAstCommClause *clause = node;
        fold_clause(collector, clause->Colon, &clause->Body);
        break;
    }
    default:
        break;
    }
    GoAstChildCursor cursor = go_ast_child_cursor(node, kind, go_ast_read_child_field);
    GoAstNode *child;
    while ((child = go_ast_child_next(&cursor))) fold_walk(collector, child);
}

static int fold_compare(const void *left, const void *right, void *context) {
    (void)context;
    int a = ((const GoLspFoldRange *)left)->start_line, b = ((const GoLspFoldRange *)right)->start_line;
    return (a > b) - (a < b);
}

void go_lsp_folds(const GoLspAnalysis *analysis, GoLspFoldRanges *out) {
    out->len = 0;
    FoldCollector collector = {.source = &analysis->source, .out = out};
    intmap_init(&collector.starts, 1);
    const GoAstFile *file = analysis->source.parse.file;
    GoAstNode *const *decls = file->Decls.list_.items;
    for (size_t i = 0; i < file->Decls.list_.len; i++) fold_walk(&collector, decls[i]);
    GoAstCommentGroup *const *comments = file->Comments.list_.items;
    for (size_t i = 0; i < file->Comments.list_.len; i++) {
        int start = go_lsp_source_physical_line(&analysis->source, go_ast_node_start(comments[i]));
        int end = go_lsp_source_physical_line(&analysis->source, go_ast_node_end(comments[i]) - 1);
        if (end > start) fold_lines(&collector, start - 1, end - 1, "comment");
    }
    intmap_free(&collector.starts);
    sort_stable(out->items, out->len, sizeof(*out->items), fold_compare, NULL);
}

void go_lsp_fold_ranges_free(GoLspFoldRanges *ranges) {
    array_free(ranges);
}
