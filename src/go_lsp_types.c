#include "go_lsp_types.h"

#include <ctype.h>

#include "base/thread.h"
#include "go_lsp_vocab.h"

static GoAstNode *as(GoAstNode *node, GoAstNodeKind kind) {
    return go_ast_node_kind(node) == kind ? node : NULL;
}

static GoAstNode *unparen(GoAstNode *node) {
    return (GoAstNode *)go_ast_unparen(node);
}

static StrView name_of(const GoAstIdent *id) {
    return str_view(&id->Name.value_);
}

static StrView node_text(const GoLspAnalysis *analysis, const GoAstNode *node) {
    return go_lsp_source_slice(&analysis->source, go_ast_node_start(node), go_ast_node_end(node));
}

static StrMap signatures, package_paths;
static Mutex cache_mutex;
static Once cache_once = ONCE_INIT;

static void free_cache(void) {
    for (size_t i = 0; i < strmap_len(&signatures); i++) go_parse_result_free(strmap_value_at(&signatures, i));
    strmap_free(&signatures);
    strmap_free(&package_paths);
    mutex_destroy(&cache_mutex);
}

static void init_cache(void) {
    mutex_init(&cache_mutex);
    strmap_init(&signatures, sizeof(GoParseResult));
    strmap_init(&package_paths, sizeof(StrView));
    atexit(free_cache);
}

static GoAstNode *vocab_decl(const GoVocabEntry *entry) {
    once_run(&cache_once, init_cache);
    Str signature = STR_INIT;
    if (entry->kind == 'F') str_append_cstr(&signature, "var ");
    str_append_cstr(&signature, entry->signature);
    mutex_lock(&cache_mutex);
    bool added;
    GoParseResult *parsed = strmap_put(&signatures, str_view(&signature), &added);
    if (added) {
        Str snippet = str_from_cstr("package p\n");
        str_append(&snippet, str_view(&signature));
        str_push(&snippet, '\n');
        go_parse_file(str_view(&snippet), (GoParseOptions){.all_errors = true, .parse_comments = true, .max_nest = GO_PARSE_DEFAULT_MAX_NEST}, parsed);
        str_free(&snippet);
    }
    GoAstNode *decl = NULL;
    if (!parsed->errors.len && parsed->file->Decls.list_.len) {
        GoAstNode *const *items = parsed->file->Decls.list_.items;
        decl = items[0];
    }
    mutex_unlock(&cache_mutex);
    str_free(&signature);
    return decl;
}

static GoAstFuncType *vocab_func(const GoVocabEntry *entry) {
    if (!entry || (entry->kind != 'f' && entry->kind != 'm')) return NULL;
    GoAstFuncDecl *decl = as(vocab_decl(entry), GO_AST_FuncDecl);
    return decl ? decl->Type : NULL;
}

static GoAstNode *vocab_spec(const GoVocabEntry *entry, GoAstNodeKind kind) {
    GoAstGenDecl *decl = as(vocab_decl(entry), GO_AST_GenDecl);
    if (!decl || !decl->Specs.list_.len) return NULL;
    GoAstNode *const *items = decl->Specs.list_.items;
    return as(items[0], kind);
}

static GoAstNode *vocab_var(const GoVocabEntry *entry) {
    GoAstValueSpec *spec = vocab_spec(entry, GO_AST_ValueSpec);
    return spec ? spec->Type : NULL;
}

static GoAstNode *vocab_type(const GoVocabEntry *entry) {
    GoAstTypeSpec *spec = vocab_spec(entry, GO_AST_TypeSpec);
    return spec ? spec->Type : NULL;
}

typedef struct PackageSearch { StrView name, found; } PackageSearch;

static void match_package(const GoVocabEntry *entry, void *context) {
    PackageSearch *search = context;
    if (search->found.len) return;
    StrView path = sv_from_cstr(entry->pkg);
    if (sv_find(path, SV_LIT("internal"), 0) == SV_NPOS &&
        sv_eq(go_lsp_std_package_name(path), search->name)) search->found = path;
}

static StrView std_path(StrView name) {
    const GoVocabEntry *package = go_vocab_find(name, (StrView){0});
    if (package) return sv_from_cstr(package->pkg);
    once_run(&cache_once, init_cache);
    mutex_lock(&cache_mutex);
    bool added;
    StrView *slot = strmap_put(&package_paths, name, &added);
    if (added) {
        PackageSearch search = {.name = name};
        go_vocab_packages(match_package, &search);
        *slot = search.found;
    }
    StrView path = *slot;
    mutex_unlock(&cache_mutex);
    return path;
}

int go_lsp_symbol_of_ident(const GoLspAnalysis *analysis, const GoAstIdent *id) {
    const GoLspRef *ref = go_lsp_ref_at(analysis->refs.items, analysis->refs.len, id->NamePos);
    if (ref && ref->ident == id) return ref->sym;
    return go_lsp_scope_lookup_at(&analysis->scopes, &analysis->syms, analysis->file_scope, name_of(id), id->NamePos);
}

static StrView import_path(const GoLspAnalysis *analysis, GoAstNode *node) {
    GoAstIdent *id = as(node, GO_AST_Ident);
    if (!id) return (StrView){0};
    int index = go_lsp_symbol_of_ident(analysis, id);
    if (index < 0 || analysis->syms.items[index].kind != GO_LSP_SYM_IMPORT) return (StrView){0};
    return str_view(&analysis->syms.items[index].import_path);
}

static GoLspNamedType named_type(const GoLspAnalysis *analysis, GoLspTypeRef type, int depth) {
    GoLspNamedType result = {.symbol = -1};
    if (!type.expr || depth > 12) return result;
    GoAstNode *node = unparen(type.expr);
    switch (go_ast_node_kind(node)) {
    case GO_AST_StarExpr: return named_type(analysis, (GoLspTypeRef){((GoAstStarExpr *)node)->X, type.package}, depth + 1);
    case GO_AST_IndexExpr: return named_type(analysis, (GoLspTypeRef){((GoAstIndexExpr *)node)->X, type.package}, depth + 1);
    case GO_AST_IndexListExpr: return named_type(analysis, (GoLspTypeRef){((GoAstIndexListExpr *)node)->X, type.package}, depth + 1);
    case GO_AST_Ident:
        if (!type.package.len) {
            int index = go_lsp_symbol_of_ident(analysis, node);
            if (index >= 0 && analysis->syms.items[index].kind == GO_LSP_SYM_TYPE) result.symbol = index;
        } else if (go_vocab_find(type.package, name_of(node))) {
            result.path = type.package;
            result.name = name_of(node);
        }
        break;
    case GO_AST_SelectorExpr: {
        GoAstSelectorExpr *selector = node;
        GoAstIdent *base = as(selector->X, GO_AST_Ident);
        if (!base) break;
        StrView path = type.package.len ? std_path(name_of(base)) : import_path(analysis, base);
        StrView name = name_of(selector->Sel);
        if (path.len && go_vocab_find(path, name)) {
            result.path = path;
            result.name = name;
        }
        break;
    }
    case GO_AST_StructType: case GO_AST_InterfaceType:
        result.literal = (GoLspTypeRef){node, type.package};
        break;
    default:
        break;
    }
    return result;
}

GoLspNamedType go_lsp_named_type(const GoLspAnalysis *analysis, GoLspTypeRef type) {
    return named_type(analysis, type, 0);
}

static GoLspTypeRef underlying(const GoLspAnalysis *analysis, GoLspTypeRef type, int depth) {
    if (!type.expr || depth > 12) return (GoLspTypeRef){0};
    GoAstNode *node = unparen(type.expr);
    GoAstStarExpr *star = as(node, GO_AST_StarExpr);
    if (star) return underlying(analysis, (GoLspTypeRef){star->X, type.package}, depth + 1);
    GoLspNamedType named = go_lsp_named_type(analysis, (GoLspTypeRef){node, type.package});
    if (named.symbol >= 0) {
        return underlying(analysis, (GoLspTypeRef){.expr = analysis->syms.items[named.symbol].type}, depth + 1);
    }
    if (named.path.len) {
        const GoVocabEntry *entry = go_vocab_find(named.path, named.name);
        GoAstNode *rhs = entry && entry->kind == 't' ? vocab_type(entry) : NULL;
        if (rhs && go_ast_node_kind(rhs) != GO_AST_StructType) return underlying(analysis, (GoLspTypeRef){rhs, named.path}, depth + 1);
    }
    return (GoLspTypeRef){node, type.package};
}

GoLspTypeRef go_lsp_underlying_type(const GoLspAnalysis *analysis, GoLspTypeRef type) {
    return underlying(analysis, type, 0);
}

static StrView first_lines(StrView text, int maximum, bool *truncated) {
    for (size_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\n' && --maximum == 0) {
            text.len = i;
            *truncated = true;
            break;
        }
    }
    return text;
}

Str go_lsp_decl_text(const GoLspAnalysis *analysis, const GoLspSym *sym) {
    StrView name = str_view(&sym->name);
    Str result = STR_INIT;
    switch (sym->kind) {
    case GO_LSP_SYM_FUNC: case GO_LSP_SYM_METHOD: {
        const GoAstFuncDecl *decl = as(sym->decl, GO_AST_FuncDecl);
        if (!decl) return str_from(name);
        GoAstPos end = decl->Body ? decl->Body->Lbrace : go_ast_node_end(decl);
        StrView text = go_lsp_source_slice(&analysis->source, go_ast_node_start(decl->Type), end);
        while (text.len && isspace((unsigned char)text.ptr[text.len - 1])) text.len--;
        return str_from(text);
    }
    case GO_LSP_SYM_TYPE: {
        str_append_cstr(&result, "type ");
        const GoAstTypeSpec *spec = as(sym->decl, GO_AST_TypeSpec);
        str_append(&result, spec ? node_text(analysis, spec) : name);
        bool truncated = false;
        StrView shortened = first_lines(str_view(&result), 20, &truncated);
        if (truncated) {
            str_erase(&result, shortened.len, result.len - shortened.len);
            str_append_cstr(&result, "\n\t// ...");
        }
        return result;
    }
    case GO_LSP_SYM_VAR: case GO_LSP_SYM_CONST: case GO_LSP_SYM_PARAM: case GO_LSP_SYM_RESULT: case GO_LSP_SYM_TYPE_PARAM:
        str_append_cstr(&result, sym->kind == GO_LSP_SYM_CONST ? "const " : sym->kind == GO_LSP_SYM_TYPE_PARAM ? "type " : "var ");
        str_append(&result, name);
        if (sym->type) {
            str_push(&result, ' ');
            str_append(&result, node_text(analysis, sym->type));
        } else if ((sym->kind == GO_LSP_SYM_VAR || sym->kind == GO_LSP_SYM_CONST) &&
                   sym->value && sym->value_index < 0 && !sym->range_key && !sym->range_value) {
            bool truncated = false;
            str_append_cstr(&result, " = ");
            str_append(&result, first_lines(node_text(analysis, sym->value), 1, &truncated));
            if (truncated) str_append_cstr(&result, "\n\t// ...");
        }
        return result;
    case GO_LSP_SYM_IMPORT:
        str_append_cstr(&result, "package ");
        str_append(&result, name);
        str_append_cstr(&result, " (\"");
        str_append(&result, str_view(&sym->import_path));
        str_append_cstr(&result, "\")");
        return result;
    case GO_LSP_SYM_LABEL: str_append_cstr(&result, "label "); break;
    case GO_LSP_SYM_TYPE_SWITCH: str_append_cstr(&result, "var "); break;
    case GO_LSP_SYM_FIELD: str_append_cstr(&result, "field "); break;
    }
    str_append(&result, name);
    return result;
}

void go_lsp_members_free(GoLspMembers *members) {
    for (size_t i = 0; i < members->len; i++) {
        str_free(&members->items[i].detail);
        str_free(&members->items[i].doc);
    }
    array_free(members);
}

typedef struct MemberCollector {
    const GoLspAnalysis *analysis;
    GoLspMembers *out;
    StrMap seen;
} MemberCollector;

static bool first_member(MemberCollector *collector, StrView name) {
    bool added;
    strmap_put(&collector->seen, name, &added);
    return added;
}

typedef struct VocabMembers {
    MemberCollector *collector;
    StrView path;
    size_t type_len;
} VocabMembers;

static void add_vocab_member(const GoVocabEntry *entry, void *context) {
    VocabMembers *visit = context;
    StrView name = sv_tail(sv_from_cstr(entry->name), visit->type_len + 1);
    if (!first_member(visit->collector, name)) return;
    bool method = entry->kind == 'm';
    GoLspMember member = {
        .name = name, .detail = str_from_cstr(entry->signature), .doc = str_from_cstr(entry->doc),
        .type = {method ? (GoAstNode *)vocab_func(entry) : vocab_var(entry), visit->path},
        .method = method, .deprecated = entry->deprecated,
    };
    array_push(visit->collector->out, member);
}

static void add_members(MemberCollector *collector, GoLspTypeRef type, int depth);

static void add_fields(MemberCollector *collector, const GoAstFieldList *fields, StrView path, bool iface, int depth) {
    if (!fields) return;
    GoAstField *const *items = fields->List.list_.items;
    for (size_t i = 0; i < fields->List.list_.len; i++) {
        const GoAstField *field = items[i];
        GoLspTypeRef member_type = {field->Type, path};
        if (!field->Names.list_.len) {
            if (!iface) {
                GoAstNode *embedded = field->Type;
                GoAstStarExpr *pointer = as(embedded, GO_AST_StarExpr);
                if (pointer) embedded = pointer->X;
                GoAstIdent *id = as(embedded, GO_AST_Ident);
                GoAstSelectorExpr *sel = as(embedded, GO_AST_SelectorExpr);
                StrView name = id ? name_of(id) : sel ? name_of(sel->Sel) : (StrView){0};
                if (name.len && first_member(collector, name)) {
                    GoLspMember member = {
                        .name = name, .detail = str_from(name), .type = member_type,
                        .pos = path.len ? 0 : go_ast_node_start(field->Type),
                        .doc = go_ast_comment_group_text(field->Doc ? field->Doc : field->Comment),
                    };
                    str_push(&member.detail, ' ');
                    str_append(&member.detail, node_text(collector->analysis, field->Type));
                    array_push(collector->out, member);
                }
            }
            add_members(collector, member_type, depth + 1);
            continue;
        }
        GoAstIdent *const *names = field->Names.list_.items;
        for (size_t j = 0; j < field->Names.list_.len; j++) {
            StrView name = name_of(names[j]);
            if (!first_member(collector, name)) continue;
            GoLspMember member = {
                .name = name, .type = member_type, .method = iface, .pos = path.len ? 0 : names[j]->NamePos,
                .doc = go_ast_comment_group_text(field->Doc ? field->Doc : field->Comment),
            };
            if (!path.len) str_append_cstr(&member.detail, iface ? "func " : "field ");
            str_append(&member.detail, name);
            if (!path.len) {
                if (!iface) str_push(&member.detail, ' ');
                str_append(&member.detail, node_text(collector->analysis, field->Type));
            }
            array_push(collector->out, member);
        }
    }
}

static void add_members(MemberCollector *collector, GoLspTypeRef type, int depth) {
    if (depth > 4) return;
    const GoLspAnalysis *analysis = collector->analysis;
    GoLspNamedType named = go_lsp_named_type(analysis, type);
    GoLspTypeRef body = named.literal;
    if (named.symbol >= 0) {
        const GoLspSym *sym = &analysis->syms.items[named.symbol];
        StrView owner = str_view(&sym->name);
        for (size_t i = 0; i < analysis->syms.len; i++) {
            const GoLspSym *method = &analysis->syms.items[i];
            StrView name = str_view(&method->name);
            if (method->kind != GO_LSP_SYM_METHOD || !sv_eq(str_view(&method->import_path), owner) ||
                !first_member(collector, name)) continue;
            GoLspMember member = {
                .name = name, .detail = go_lsp_decl_text(analysis, method), .pos = method->pos, .method = true,
                .doc = go_ast_comment_group_text(method->doc), .type = {.expr = method->type},
            };
            array_push(collector->out, member);
        }
        body = (GoLspTypeRef){.expr = unparen(sym->type)};
    } else if (named.path.len) {
        VocabMembers visit = {collector, named.path, named.name.len};
        go_vocab_type_members(named.path, named.name, add_vocab_member, &visit);
        const GoVocabEntry *entry = go_vocab_find(named.path, named.name);
        GoAstNode *rhs = entry ? vocab_type(entry) : NULL;
        body = (GoLspTypeRef){as(rhs, GO_AST_InterfaceType), named.path};
    }
    switch (go_ast_node_kind(body.expr)) {
    case GO_AST_StructType:
        add_fields(collector, ((GoAstStructType *)body.expr)->Fields, body.package, false, depth);
        break;
    case GO_AST_InterfaceType:
        add_fields(collector, ((GoAstInterfaceType *)body.expr)->Methods, body.package, true, depth);
        break;
    default:
        break;
    }
}

void go_lsp_members(const GoLspAnalysis *analysis, GoLspTypeRef type, GoLspMembers *out) {
    go_lsp_members_free(out);
    MemberCollector collector = {.analysis = analysis, .out = out};
    strmap_init(&collector.seen, 1);
    add_members(&collector, type, 0);
    strmap_free(&collector.seen);
}

static GoLspTypeRef function_type(const GoLspAnalysis *analysis, GoAstNode *node, GoAstPos at, int depth);

static GoLspTypeRef result_of(GoLspTypeRef function, int index) {
    GoAstFuncType *type = function.expr;
    if (!type || !type->Results) return (GoLspTypeRef){0};
    GoAstField *const *fields = type->Results->List.list_.items;
    for (size_t i = 0; i < type->Results->List.list_.len; i++) {
        int names = fields[i]->Names.list_.len ? (int)fields[i]->Names.list_.len : 1;
        if (index < names) return (GoLspTypeRef){fields[i]->Type, function.package};
        index -= names;
    }
    return (GoLspTypeRef){0};
}

static GoLspTypeRef typed_symbol(const GoLspAnalysis *analysis, const GoLspSym *sym, GoAstPos at, int depth) {
    switch (sym->kind) {
    case GO_LSP_SYM_VAR: case GO_LSP_SYM_CONST: case GO_LSP_SYM_PARAM: case GO_LSP_SYM_RESULT: case GO_LSP_SYM_TYPE_SWITCH:
        break;
    default:
        return (GoLspTypeRef){0};
    }
    if (sym->type) return (GoLspTypeRef){.expr = sym->type};
    if (!sym->value) return (GoLspTypeRef){0};
    if (sym->range_key || sym->range_value) {
        GoLspTypeRef range = go_lsp_underlying_type(analysis, go_lsp_type_of(analysis, sym->value, at, depth + 1));
        GoAstNode *type = unparen(range.expr);
        switch (go_ast_node_kind(type)) {
        case GO_AST_MapType: {
            GoAstMapType *map = type;
            return (GoLspTypeRef){sym->range_key ? map->Key : map->Value, range.package};
        }
        case GO_AST_ArrayType:
            if (sym->range_value) return (GoLspTypeRef){((GoAstArrayType *)type)->Elt, range.package};
            break;
        case GO_AST_ChanType:
            if (sym->range_key) return (GoLspTypeRef){((GoAstChanType *)type)->Value, range.package};
            break;
        default:
            break;
        }
        return (GoLspTypeRef){0};
    }
    if (sym->kind == GO_LSP_SYM_TYPE_SWITCH) return (GoLspTypeRef){0};
    if (sym->value_index >= 0) {
        GoAstCallExpr *call = as(unparen(sym->value), GO_AST_CallExpr);
        if (!call) return (GoLspTypeRef){0};
        return result_of(function_type(analysis, call->Fun, at, depth + 1), sym->value_index);
    }
    return go_lsp_type_of(analysis, sym->value, at, depth + 1);
}

static GoLspTypeRef selected_type(const GoLspAnalysis *analysis, GoLspTypeRef base, StrView name, bool callable) {
    GoLspMembers members = {0};
    go_lsp_members(analysis, base, &members);
    GoLspTypeRef found = {0};
    for (size_t i = 0; i < members.len; i++) {
        const GoLspMember *member = &members.items[i];
        if (!sv_eq(member->name, name)) continue;
        if (callable) {
            GoLspTypeRef type = member->type;
            if (go_ast_node_kind(type.expr) != GO_AST_FuncType) type = go_lsp_underlying_type(analysis, type);
            if (go_ast_node_kind(type.expr) == GO_AST_FuncType) found = type;
        } else if (!member->method) {
            found = member->type;
        }
        break;
    }
    go_lsp_members_free(&members);
    return found;
}

static GoLspTypeRef call_type(const GoLspAnalysis *analysis, GoAstCallExpr *call, GoAstPos at, int depth) {
    GoAstNode *fun = unparen(call->Fun);
    switch (go_ast_node_kind(fun)) {
    case GO_AST_Ident: {
        int index = go_lsp_symbol_of_ident(analysis, fun);
        if (index >= 0 && analysis->syms.items[index].kind == GO_LSP_SYM_TYPE) return (GoLspTypeRef){.expr = fun};
        if (index < 0 && call->Args.list_.len) {
            GoAstNode *const *args = call->Args.list_.items;
            StrView name = name_of(fun);
            if (sv_eq_cstr(name, "new") || sv_eq_cstr(name, "make")) return (GoLspTypeRef){.expr = args[0]};
            if (sv_eq_cstr(name, "append")) return go_lsp_type_of(analysis, args[0], at, depth + 1);
        }
        break;
    }
    case GO_AST_ArrayType: case GO_AST_MapType: case GO_AST_ChanType: case GO_AST_FuncType:
        return (GoLspTypeRef){.expr = fun};
    case GO_AST_SelectorExpr: {
        GoLspNamedType named = go_lsp_named_type(analysis, (GoLspTypeRef){.expr = fun});
        const GoVocabEntry *entry = named.path.len ? go_vocab_find(named.path, named.name) : NULL;
        if (entry && entry->kind == 't') return (GoLspTypeRef){.expr = fun};
        break;
    }
    default:
        break;
    }
    return result_of(function_type(analysis, fun, at, depth + 1), 0);
}

GoLspTypeRef go_lsp_type_of(const GoLspAnalysis *analysis, GoAstNode *expr, GoAstPos at, int depth) {
    if (!expr || depth > 16) return (GoLspTypeRef){0};
    expr = unparen(expr);
    switch (go_ast_node_kind(expr)) {
    case GO_AST_Ident: {
        int index = go_lsp_symbol_of_ident(analysis, expr);
        if (index >= 0) return typed_symbol(analysis, &analysis->syms.items[index], at, depth);
        break;
    }
    case GO_AST_SelectorExpr: {
        GoAstSelectorExpr *selector = expr;
        StrView path = import_path(analysis, selector->X), name = name_of(selector->Sel);
        if (path.len) {
            const GoVocabEntry *entry = go_vocab_find(path, name);
            return entry && entry->kind == 'v' ? (GoLspTypeRef){vocab_var(entry), sv_from_cstr(entry->pkg)} : (GoLspTypeRef){0};
        }
        return selected_type(analysis, go_lsp_type_of(analysis, selector->X, at, depth + 1), name, false);
    }
    case GO_AST_CallExpr: return call_type(analysis, expr, at, depth);
    case GO_AST_CompositeLit: return (GoLspTypeRef){.expr = ((GoAstCompositeLit *)expr)->Type};
    case GO_AST_UnaryExpr: {
        GoAstUnaryExpr *unary = expr;
        if (unary->Op == GO_TOK_AND) return go_lsp_type_of(analysis, unary->X, at, depth + 1);
        if (unary->Op == GO_TOK_ARROW) {
            GoLspTypeRef type = go_lsp_underlying_type(analysis, go_lsp_type_of(analysis, unary->X, at, depth + 1));
            GoAstChanType *chan = as(type.expr, GO_AST_ChanType);
            if (chan) return (GoLspTypeRef){chan->Value, type.package};
        }
        break;
    }
    case GO_AST_StarExpr: {
        GoLspTypeRef type = go_lsp_type_of(analysis, ((GoAstStarExpr *)expr)->X, at, depth + 1);
        GoAstStarExpr *pointer = as(unparen(type.expr), GO_AST_StarExpr);
        if (pointer) type.expr = pointer->X;
        return type;
    }
    case GO_AST_IndexExpr: {
        GoLspTypeRef type = go_lsp_underlying_type(analysis, go_lsp_type_of(analysis, ((GoAstIndexExpr *)expr)->X, at, depth + 1));
        GoAstMapType *map = as(type.expr, GO_AST_MapType);
        GoAstArrayType *array = as(type.expr, GO_AST_ArrayType);
        if (map) return (GoLspTypeRef){map->Value, type.package};
        if (array) return (GoLspTypeRef){array->Elt, type.package};
        break;
    }
    case GO_AST_SliceExpr: return go_lsp_type_of(analysis, ((GoAstSliceExpr *)expr)->X, at, depth + 1);
    case GO_AST_TypeAssertExpr: return (GoLspTypeRef){.expr = ((GoAstTypeAssertExpr *)expr)->Type};
    case GO_AST_FuncLit: return (GoLspTypeRef){.expr = ((GoAstFuncLit *)expr)->Type};
    default:
        break;
    }
    return (GoLspTypeRef){0};
}

static GoLspTypeRef function_type(const GoLspAnalysis *analysis, GoAstNode *node, GoAstPos at, int depth) {
    if (!node || depth > 16) return (GoLspTypeRef){0};
    node = unparen(node);
    GoAstIndexExpr *instantiation = as(node, GO_AST_IndexExpr);
    if (instantiation) node = instantiation->X;
    GoAstIndexListExpr *indices = as(node, GO_AST_IndexListExpr);
    if (indices) node = indices->X;
    switch (go_ast_node_kind(node)) {
    case GO_AST_Ident: {
        int index = go_lsp_symbol_of_ident(analysis, node);
        if (index < 0) break;
        const GoLspSym *sym = &analysis->syms.items[index];
        if (sym->kind == GO_LSP_SYM_FUNC) return (GoLspTypeRef){.expr = as(sym->type, GO_AST_FuncType)};
        GoLspTypeRef type = go_lsp_underlying_type(analysis, go_lsp_type_of(analysis, node, at, depth + 1));
        if (go_ast_node_kind(type.expr) == GO_AST_FuncType) return type;
        break;
    }
    case GO_AST_SelectorExpr: {
        GoAstSelectorExpr *sel = node;
        StrView path = import_path(analysis, sel->X), name = name_of(sel->Sel);
        if (path.len) {
            const GoVocabEntry *entry = go_vocab_find(path, name);
            if (entry && entry->kind == 'f') return (GoLspTypeRef){vocab_func(entry), sv_from_cstr(entry->pkg)};
            if (entry && entry->kind == 'v') {
                GoLspTypeRef type = go_lsp_underlying_type(analysis, (GoLspTypeRef){vocab_var(entry), sv_from_cstr(entry->pkg)});
                if (go_ast_node_kind(type.expr) == GO_AST_FuncType) return type;
            }
            break;
        }
        return selected_type(analysis, go_lsp_type_of(analysis, sel->X, at, depth + 1), name, true);
    }
    case GO_AST_FuncLit: return (GoLspTypeRef){.expr = ((GoAstFuncLit *)node)->Type};
    default:
        break;
    }
    return (GoLspTypeRef){0};
}

void go_lsp_members_after(const GoLspAnalysis *analysis, const GoLspRef *ref, GoLspMembers *out) {
    GoLspTypeRef type = {0};
    if (ref && ref->selector_base) {
        StrView path = import_path(analysis, ref->selector_base);
        StrView name = name_of(ref->ident);
        if (path.len) {
            const GoVocabEntry *entry = go_vocab_find(path, name);
            if (entry && entry->kind == 'v') type = (GoLspTypeRef){vocab_var(entry), sv_from_cstr(entry->pkg)};
        } else {
            type = selected_type(analysis, go_lsp_type_of(analysis, ref->selector_base, ref->pos, 0), name, false);
        }
    } else if (ref) {
        type = go_lsp_type_of(analysis, ref->ident, ref->pos, 0);
    }
    go_lsp_members(analysis, type, out);
}

GoAstPos go_lsp_selector_declaration(const GoLspAnalysis *analysis, const GoLspRef *ref) {
    GoLspMembers members = {0};
    go_lsp_members(analysis, go_lsp_type_of(analysis, ref->selector_base, ref->pos, 0), &members);
    StrView name = name_of(ref->ident);
    GoAstPos pos = 0;
    for (size_t i = 0; i < members.len; i++) {
        if (sv_eq(members.items[i].name, name)) {
            pos = members.items[i].pos;
            break;
        }
    }
    go_lsp_members_free(&members);
    return pos;
}
