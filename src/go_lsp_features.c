#include "go_lsp_features.h"

#include <ctype.h>

#include "go_lsp_types.h"
#include "go_lsp_vocab.h"

static StrView name_of(const GoAstIdent *id) {
    return str_view(&id->Name.value_);
}

static StrView node_text(const GoLspAnalysis *analysis, const GoAstNode *node) {
    return go_lsp_source_slice(&analysis->source, go_ast_node_start(node), go_ast_node_end(node));
}

static const GoLspRef *ref_at(const GoLspAnalysis *analysis, GoAstPos pos) {
    return go_lsp_ref_at(analysis->refs.items, analysis->refs.len, pos);
}

static int lookup(const GoLspAnalysis *analysis, StrView name, GoAstPos pos) {
    return go_lsp_scope_lookup_at(&analysis->scopes, &analysis->syms, analysis->file_scope, name, pos);
}

static bool ident_char(char ch) {
    return isalnum((unsigned char)ch) || ch == '_' || ((unsigned char)ch & 0x80);
}

static GoLspCompletionKind completion_kind(const GoLspSym *sym) {
    switch (sym->kind) {
    case GO_LSP_SYM_FUNC: return GO_LSP_COMPLETION_FUNCTION;
    case GO_LSP_SYM_METHOD: return GO_LSP_COMPLETION_METHOD;
    case GO_LSP_SYM_TYPE:
        if (go_ast_node_kind(sym->decl) == GO_AST_TypeSpec) {
            switch (go_ast_node_kind(((const GoAstTypeSpec *)sym->decl)->Type)) {
            case GO_AST_StructType: return GO_LSP_COMPLETION_STRUCT;
            case GO_AST_InterfaceType: return GO_LSP_COMPLETION_INTERFACE;
            default: break;
            }
        }
        return GO_LSP_COMPLETION_CLASS;
    case GO_LSP_SYM_CONST: return GO_LSP_COMPLETION_CONSTANT;
    case GO_LSP_SYM_IMPORT: return GO_LSP_COMPLETION_MODULE;
    case GO_LSP_SYM_TYPE_PARAM: return GO_LSP_COMPLETION_TYPE_PARAM;
    case GO_LSP_SYM_FIELD: return GO_LSP_COMPLETION_FIELD;
    default: return GO_LSP_COMPLETION_VARIABLE;
    }
}

static GoLspCompletionKind vocab_kind(char kind) {
    switch (kind) {
    case 'f': return GO_LSP_COMPLETION_FUNCTION;
    case 'm': return GO_LSP_COMPLETION_METHOD;
    case 't': return GO_LSP_COMPLETION_CLASS;
    case 'c': return GO_LSP_COMPLETION_CONSTANT;
    case 'v': return GO_LSP_COMPLETION_VARIABLE;
    case 'F': return GO_LSP_COMPLETION_FIELD;
    default: return GO_LSP_COMPLETION_MODULE;
    }
}

typedef struct Completions {
    GoLspCompletionArray *out;
    StrView prefix;
    int start, end;
    StrMap seen;
} Completions;

static void add_completion(Completions *c, StrView label, GoLspCompletionKind kind, StrView detail, StrView docs) {
    if (!sv_starts_with(label, c->prefix)) return;
    GoLspCompletion item = {str_from(label), str_from(detail), str_from(docs), kind, c->start, c->end};
    array_push(c->out, item);
}

static void vocab_completion(const GoVocabEntry *entry, void *context) {
    add_completion(context, sv_from_cstr(entry->name), vocab_kind(entry->kind),
                   sv_from_cstr(entry->signature), sv_from_cstr(entry->doc));
}

static void import_completion(const GoVocabEntry *entry, void *context) {
    StrView path = sv_from_cstr(entry->pkg);
    if (sv_find(path, SV_LIT("internal"), 0) != SV_NPOS) return;
    add_completion(context, path, GO_LSP_COMPLETION_MODULE, sv_from_cstr(entry->signature), sv_from_cstr(entry->doc));
}

static bool import_prefix(const GoLspAnalysis *analysis, StrView line, GoAstPos at, Completions *c) {
    int start = c->end;
    while (start > 0 && line.ptr[start - 1] != '"' && line.ptr[start - 1] != ' ' && line.ptr[start - 1] != '\t') start--;
    if (!start || line.ptr[start - 1] != '"') return false;
    const GoAstNodeArray *decls = &analysis->source.parse.file->Decls;
    GoAstNode *const *items = decls->list_.items;
    bool in_import = false;
    for (size_t i = 0; i < decls->list_.len; i++) {
        if (go_ast_node_kind(items[i]) != GO_AST_GenDecl) continue;
        const GoAstGenDecl *decl = items[i];
        if (decl->Tok_ == GO_TOK_IMPORT && go_ast_node_start(decl) <= at && at <= go_ast_node_end(decl) + 1) {
            in_import = true;
            break;
        }
    }
    if (!in_import) {
        if (sv_find(line, SV_LIT("import"), 0) == SV_NPOS) return false;
        StrView head = sv_sub(line, 0, (size_t)(start - 1));
        while (head.len && (head.ptr[0] == ' ' || head.ptr[0] == '\t')) head = sv_tail(head, 1);
        if (!sv_starts_with(head, SV_LIT("import"))) {
            for (size_t i = 0; i < head.len; i++) {
                char ch = head.ptr[i];
                if (!ident_char(ch) && ch != ' ' && ch != '.' && ch != '\t') return false;
            }
        }
    }
    c->start = start;
    c->prefix = sv_sub(line, (size_t)start, (size_t)(c->end - start));
    return true;
}

static void selector_completions(const GoLspAnalysis *analysis, StrView line, int line_number, GoAstPos pos, Completions *c) {
    int end = c->start - 1, start = end;
    while (start > 0 && ident_char(line.ptr[start - 1])) start--;
    StrView base = sv_sub(line, (size_t)start, (size_t)(end - start));
    if (!base.len || isdigit((unsigned char)base.ptr[0])) return;
    int index = lookup(analysis, base, pos);
    const GoLspSym *sym = index >= 0 ? &analysis->syms.items[index] : NULL;
    if (sym && sym->kind == GO_LSP_SYM_IMPORT) {
        go_vocab_members(str_view(&sym->import_path), vocab_completion, c);
        return;
    }
    const GoLspRef *ref = ref_at(analysis, go_lsp_source_pos(&analysis->source, line_number, end));
    if (ref && ref->ident && !sv_eq(name_of(ref->ident), base)) ref = NULL;
    GoLspMembers members = {0};
    if (ref) {
        go_lsp_members_after(analysis, ref, &members);
    } else if (sym) {
        GoLspTypeRef type = {.expr = sym->type};
        if (!type.expr && sym->value && sym->value_index < 0) type = go_lsp_type_of(analysis, sym->value, pos, 0);
        go_lsp_members(analysis, type, &members);
    }
    for (size_t i = 0; i < members.len; i++) {
        const GoLspMember *member = &members.items[i];
        add_completion(c, member->name, member->method ? GO_LSP_COMPLETION_METHOD : GO_LSP_COMPLETION_FIELD,
                       str_view(&member->detail), str_view(&member->doc));
    }
    go_lsp_members_free(&members);
}

static bool first_name(Completions *c, StrView name) {
    bool added;
    strmap_put(&c->seen, name, &added);
    return added;
}

static void builtin_completion(const GoVocabEntry *entry, void *context) {
    if (first_name(context, sv_from_cstr(entry->name))) vocab_completion(entry, context);
}

static void unimported_completion(const GoVocabEntry *entry, void *context) {
    Completions *c = context;
    StrView path = sv_from_cstr(entry->pkg);
    if (sv_eq_cstr(path, "builtin") || sv_find(path, SV_LIT("internal"), 0) != SV_NPOS) return;
    StrView name = go_lsp_std_package_name(path);
    if (!name.len || sv_eq_cstr(name, "main") || !sv_starts_with(name, c->prefix) || !first_name(c, name)) return;
    Str detail = str_from_cstr("\"");
    str_append(&detail, path);
    str_append_cstr(&detail, "\" (not imported)");
    add_completion(c, name, GO_LSP_COMPLETION_MODULE, str_view(&detail), (StrView){0});
    str_free(&detail);
}

void go_lsp_completions_free(GoLspCompletionArray *out) {
    for (size_t i = 0; i < out->len; i++) {
        str_free(&out->items[i].label);
        str_free(&out->items[i].detail);
        str_free(&out->items[i].documentation);
    }
    array_free(out);
}

void go_lsp_complete(const GoLspAnalysis *analysis, int line, int col, GoLspCompletionArray *out) {
    go_lsp_completions_free(out);
    if (line < 0 || (size_t)line >= analysis->source.count) return;
    StrView text = go_lsp_source_line(&analysis->source, (size_t)line);
    if (col < 0) col = 0;
    if ((size_t)col > text.len) col = (int)text.len;
    int start = col;
    while (start > 0 && ident_char(text.ptr[start - 1])) start--;
    Completions c = {.out = out, .prefix = sv_sub(text, (size_t)start, (size_t)(col - start)), .start = start, .end = col};
    GoAstPos pos = go_lsp_source_pos(&analysis->source, line, col);
    if (import_prefix(analysis, text, pos, &c)) {
        go_vocab_packages(import_completion, &c);
        return;
    }
    if (start > 0 && text.ptr[start - 1] == '.') {
        selector_completions(analysis, text, line, pos, &c);
        return;
    }

    strmap_init(&c.seen, 1);
    for (int scope = go_lsp_scope_at(&analysis->scopes, analysis->file_scope, pos); scope >= 0;
         scope = analysis->scopes.items[scope].parent) {
        const StrMap *names = &analysis->scopes.items[scope].names;
        size_t *order = strmap_sorted_order(names);
        for (size_t i = 0; i < strmap_len(names); i++) {
            int index = *(const int *)strmap_value_at(names, order[i]);
            const GoLspSym *sym = &analysis->syms.items[index];
            if ((sym->local && sym->pos > pos) || (sym->pos <= pos && pos <= sym->pos + (int)sym->name.len)) continue;
            StrView name = strmap_key_at(names, order[i]);
            if (!first_name(&c, name) || !sv_starts_with(name, c.prefix)) continue;
            Str detail = go_lsp_decl_text(analysis, sym), doc = go_ast_comment_group_text(sym->doc);
            add_completion(&c, name, completion_kind(sym), str_view(&detail), str_view(&doc));
            str_free(&detail);
            str_free(&doc);
        }
        free(order);
    }
    if (c.prefix.len) {
        static const char *const keywords[] = {
            "break", "case", "chan", "const", "continue", "default", "defer", "else", "fallthrough", "for", "func", "go",
            "goto", "if", "import", "interface", "map", "package", "range", "return", "select", "struct", "switch", "type", "var",
        };
        go_vocab_members(SV_LIT("builtin"), builtin_completion, &c);
        for (size_t i = 0; i < sizeof(keywords) / sizeof(*keywords); i++) {
            StrView name = sv_from_cstr(keywords[i]);
            if (!strmap_has(&c.seen, name)) add_completion(&c, name, GO_LSP_COMPLETION_KEYWORD, (StrView){0}, (StrView){0});
        }
        go_vocab_packages(unimported_completion, &c);
    }
    strmap_free(&c.seen);
}

static void render_type(const GoLspAnalysis *analysis, GoLspTypeRef type, int depth, Str *out);

static void render_fields(const GoLspAnalysis *analysis, const GoAstFieldList *fields, StrView package, int depth, Str *out) {
    if (!fields) return;
    GoAstField *const *items = fields->List.list_.items;
    for (size_t i = 0; i < fields->List.list_.len; i++) {
        size_t count = items[i]->Names.list_.len ? items[i]->Names.list_.len : 1;
        for (size_t j = 0; j < count; j++) {
            if (out->len) str_append_cstr(out, ", ");
            render_type(analysis, (GoLspTypeRef){items[i]->Type, package}, depth, out);
        }
    }
}

static void render_type(const GoLspAnalysis *analysis, GoLspTypeRef type, int depth, Str *out) {
    if (!type.expr || depth > 20) return;
    if (!type.package.len) {
        str_append(out, node_text(analysis, type.expr));
        return;
    }
    switch (go_ast_node_kind(type.expr)) {
    case GO_AST_Ident: {
        StrView name = name_of(type.expr);
        if (!go_lsp_is_universe(name) && go_token_is_exported(name)) {
            str_append(out, go_lsp_std_package_name(type.package));
            str_push(out, '.');
        }
        str_append(out, name);
        break;
    }
    case GO_AST_SelectorExpr: {
        GoAstSelectorExpr *selector = type.expr;
        if (go_ast_node_kind(selector->X) == GO_AST_Ident && depth < 20) {
            str_append(out, name_of(selector->X));
            str_push(out, '.');
            str_append(out, name_of(selector->Sel));
        }
        break;
    }
    case GO_AST_StarExpr:
        str_push(out, '*');
        render_type(analysis, (GoLspTypeRef){((GoAstStarExpr *)type.expr)->X, type.package}, depth + 1, out);
        break;
    case GO_AST_ParenExpr:
        str_push(out, '(');
        render_type(analysis, (GoLspTypeRef){((GoAstParenExpr *)type.expr)->X, type.package}, depth + 1, out);
        str_push(out, ')');
        break;
    case GO_AST_Ellipsis:
        str_append_cstr(out, "...");
        render_type(analysis, (GoLspTypeRef){((GoAstEllipsis *)type.expr)->Elt, type.package}, depth + 1, out);
        break;
    case GO_AST_ArrayType: {
        GoAstArrayType *array = type.expr;
        str_push(out, '[');
        if (go_ast_node_kind(array->Len) == GO_AST_BasicLit) str_append(out, str_view(&((GoAstBasicLit *)array->Len)->Value.value_));
        else if (array->Len) str_append_cstr(out, "...");
        str_push(out, ']');
        render_type(analysis, (GoLspTypeRef){array->Elt, type.package}, depth + 1, out);
        break;
    }
    case GO_AST_MapType: {
        GoAstMapType *map = type.expr;
        str_append_cstr(out, "map[");
        render_type(analysis, (GoLspTypeRef){map->Key, type.package}, depth + 1, out);
        str_push(out, ']');
        render_type(analysis, (GoLspTypeRef){map->Value, type.package}, depth + 1, out);
        break;
    }
    case GO_AST_ChanType: {
        GoAstChanType *chan = type.expr;
        str_append_cstr(out, chan->Dir == GO_AST_RECV ? "<-chan " : chan->Dir == GO_AST_SEND ? "chan<- " : "chan ");
        render_type(analysis, (GoLspTypeRef){chan->Value, type.package}, depth + 1, out);
        break;
    }
    case GO_AST_StructType:
        str_append_cstr(out, "struct{...}");
        break;
    case GO_AST_InterfaceType: {
        const GoAstFieldList *methods = ((GoAstInterfaceType *)type.expr)->Methods;
        str_append_cstr(out, methods && methods->List.list_.len ? "interface{...}" : "interface{}");
        break;
    }
    case GO_AST_FuncType: {
        GoAstFuncType *function = type.expr;
        Str params = STR_INIT, results = STR_INIT;
        render_fields(analysis, function->Params, type.package, depth + 1, &params);
        render_fields(analysis, function->Results, type.package, depth + 1, &results);
        str_append_cstr(out, "func(");
        str_append(out, str_view(&params));
        str_push(out, ')');
        if (results.len) {
            bool multiple = sv_find_char(str_view(&results), ',', 0) != SV_NPOS;
            str_append_cstr(out, multiple ? " (" : " ");
            str_append(out, str_view(&results));
            if (multiple) str_push(out, ')');
        }
        str_free(&params);
        str_free(&results);
        break;
    }
    case GO_AST_IndexExpr: {
        GoAstIndexExpr *index = type.expr;
        render_type(analysis, (GoLspTypeRef){index->X, type.package}, depth + 1, out);
        str_push(out, '[');
        render_type(analysis, (GoLspTypeRef){index->Index, type.package}, depth + 1, out);
        str_push(out, ']');
        break;
    }
    default: break;
    }
}

static void markdown(GoLspHoverResult *out, StrView decl, StrView docs, StrView path, StrView name) {
    out->found = true;
    str_append_cstr(&out->text, "```go\n");
    str_append(&out->text, decl);
    str_append_cstr(&out->text, "\n```");
    if (docs.len) {
        str_append_cstr(&out->text, "\n\n");
        str_append(&out->text, docs);
    }
    if (path.len) {
        str_append_cstr(&out->text, "\n\n[`");
        str_append(&out->text, path);
        if (name.len) {
            str_push(&out->text, '.');
            str_append(&out->text, name);
        }
        str_append_cstr(&out->text, "` on pkg.go.dev](https://pkg.go.dev/");
        str_append(&out->text, path);
        if (name.len) {
            str_push(&out->text, '#');
            str_append(&out->text, name);
        }
        str_push(&out->text, ')');
    }
}

static void vocab_hover(GoLspHoverResult *out, const GoVocabEntry *entry) {
    StrView path = sv_from_cstr(entry->pkg);
    markdown(out, sv_from_cstr(entry->signature), sv_from_cstr(entry->doc),
             sv_eq_cstr(path, "builtin") ? (StrView){0} : path, sv_from_cstr(entry->name));
}

static bool import_hover(const GoLspAnalysis *analysis, GoAstPos pos, GoLspHoverResult *out) {
    for (size_t i = 0; i < analysis->imports.len; i++) {
        const GoLspImport *import = &analysis->imports.items[i];
        const GoAstBasicLit *literal = import->spec->Path;
        GoAstPos end = go_ast_node_end(literal);
        if (pos < literal->ValuePos || pos >= end) continue;
        StrView path = str_view(&import->path);
        const GoVocabEntry *entry = go_vocab_find(path, (StrView){0});
        Str decl = str_from_cstr("package ");
        str_append(&decl, str_view(&import->name));
        str_append_cstr(&decl, " // import \"");
        str_append(&decl, path);
        str_push(&decl, '"');
        markdown(out, str_view(&decl), sv_from_cstr(entry ? entry->doc : NULL),
                 entry ? path : (StrView){0}, (StrView){0});
        out->range = go_lsp_source_range(&analysis->source, go_ast_node_start(literal), end);
        str_free(&decl);
        return true;
    }
    return false;
}

static void symbol_hover(const GoLspAnalysis *analysis, const GoLspRef *ref, GoLspHoverResult *out) {
    const GoLspSym *sym = &analysis->syms.items[ref->sym];
    Str decl = go_lsp_decl_text(analysis, sym), doc = go_ast_comment_group_text(sym->doc);
    StrView path = {0};
    if (sym->kind == GO_LSP_SYM_IMPORT) {
        StrView imported = str_view(&sym->import_path);
        const GoVocabEntry *entry = go_vocab_find(imported, (StrView){0});
        if (entry) {
            path = imported;
            str_set(&doc, sv_from_cstr(entry->doc));
        }
    }
    if ((sym->kind == GO_LSP_SYM_VAR || sym->kind == GO_LSP_SYM_CONST) && !sym->type) {
        Str text = STR_INIT;
        render_type(analysis, go_lsp_type_of(analysis, ref->ident, ref->pos, 0), 0, &text);
        if (text.len) {
            str_clear(&decl);
            str_append_cstr(&decl, sym->kind == GO_LSP_SYM_CONST ? "const " : "var ");
            str_append(&decl, str_view(&sym->name));
            str_push(&decl, ' ');
            str_append(&decl, str_view(&text));
        }
        str_free(&text);
    }
    markdown(out, str_view(&decl), str_view(&doc), path, (StrView){0});
    str_free(&doc);
    str_free(&decl);
}

static void selector_hover(const GoLspAnalysis *analysis, const GoLspRef *ref, GoLspHoverResult *out) {
    StrView name = name_of(ref->ident);
    if (go_ast_node_kind(ref->selector_base) == GO_AST_Ident) {
        int index = go_lsp_symbol_of_ident(analysis, ref->selector_base);
        if (index >= 0 && analysis->syms.items[index].kind == GO_LSP_SYM_IMPORT) {
            const GoVocabEntry *entry = go_vocab_find(str_view(&analysis->syms.items[index].import_path), name);
            if (entry) vocab_hover(out, entry);
            return;
        }
    }
    GoLspTypeRef type = go_lsp_type_of(analysis, ref->selector_base, ref->pos, 0);
    GoLspNamedType named = go_lsp_named_type(analysis, type);
    GoLspMembers members = {0};
    go_lsp_members(analysis, type, &members);
    for (size_t i = 0; i < members.len; i++) {
        const GoLspMember *member = &members.items[i];
        if (!sv_eq(member->name, name)) continue;
        Str member_name = STR_INIT;
        if (named.path.len) {
            str_append(&member_name, named.name);
            str_push(&member_name, '.');
            str_append(&member_name, name);
        }
        markdown(out, str_view(&member->detail), str_view(&member->doc), named.path, str_view(&member_name));
        str_free(&member_name);
        break;
    }
    go_lsp_members_free(&members);
}

void go_lsp_hover_free(GoLspHoverResult *out) {
    str_free(&out->text);
    *out = (GoLspHoverResult){0};
}

void go_lsp_hover(const GoLspAnalysis *analysis, int line, int col, GoLspHoverResult *out) {
    go_lsp_hover_free(out);
    GoAstPos pos = go_lsp_source_pos(&analysis->source, line, col);
    if (import_hover(analysis, pos, out)) return;
    const GoLspRef *ref = ref_at(analysis, pos);
    if (!ref || !ref->ident) return;
    out->range = go_lsp_source_range(&analysis->source, ref->pos, ref->pos + ref->len);
    if (ref->sym >= 0) symbol_hover(analysis, ref, out);
    else if (ref->selector_base) selector_hover(analysis, ref, out);
    else if (go_lsp_is_universe(name_of(ref->ident))) {
        const GoVocabEntry *entry = go_vocab_find(SV_LIT("builtin"), name_of(ref->ident));
        if (entry) {
            vocab_hover(out, entry);
        } else {
            Str decl = str_from_cstr("type ");
            str_append(&decl, name_of(ref->ident));
            markdown(out, str_view(&decl), SV_LIT("A predeclared type."), (StrView){0}, (StrView){0});
            str_free(&decl);
        }
    }
}

typedef ARRAY(StrView) NameChain;

static int open_call(const GoParseTokens *tokens, int *commas) {
    int depth = 0;
    for (int i = (int)tokens->len - 1; i >= 0; i--) {
        const GoParseToken *token = &tokens->items[i];
        switch (token->token) {
        case GO_TOK_RPAREN: case GO_TOK_RBRACK: case GO_TOK_RBRACE: depth++; break;
        case GO_TOK_LPAREN: case GO_TOK_LBRACK: case GO_TOK_LBRACE:
            if (!depth) return token->token == GO_TOK_LPAREN ? i : -1;
            depth--;
            break;
        case GO_TOK_COMMA:
            if (!depth) (*commas)++;
            break;
        case GO_TOK_SEMICOLON:
            if (!depth && sv_eq_cstr(str_view(&token->literal), ";")) return -1;
            break;
        default: break;
        }
    }
    return -1;
}

static GoLspTypeRef signature_type(const GoLspAnalysis *analysis, const GoLspSym *sym, GoAstPos pos) {
    if (sym->type) return (GoLspTypeRef){.expr = sym->type};
    if (sym->value && sym->value_index < 0) return go_lsp_type_of(analysis, sym->value, pos, 0);
    return (GoLspTypeRef){0};
}

static void signature_label(const GoLspAnalysis *analysis, const NameChain *chain, GoAstPos callee, GoAstPos base,
                            Str *signature, Str *docs) {
    StrView name = chain->items[0];
    int index = lookup(analysis, chain->items[chain->len - 1], callee);
    const GoLspSym *sym = index >= 0 ? &analysis->syms.items[index] : NULL;
    StrView pkg = {0};
    if (chain->len == 1) {
        if (!sym) {
            pkg = SV_LIT("builtin");
        } else if (sym->kind == GO_LSP_SYM_FUNC) {
            *signature = go_lsp_decl_text(analysis, sym);
            *docs = go_ast_comment_group_text(sym->doc);
        } else if (sym->kind == GO_LSP_SYM_VAR || sym->kind == GO_LSP_SYM_PARAM) {
            GoLspTypeRef type = go_lsp_underlying_type(analysis, signature_type(analysis, sym, callee));
            if (go_ast_node_kind(type.expr) == GO_AST_FuncType) {
                str_append_cstr(signature, "func ");
                str_append(signature, name);
                str_append(signature, sv_tail(node_text(analysis, type.expr), 4));
            }
        }
    } else if (sym && sym->kind == GO_LSP_SYM_IMPORT && chain->len == 2) {
        pkg = str_view(&sym->import_path);
    } else if (sym) {
        GoLspTypeRef type = signature_type(analysis, sym, callee);
        if ((!sym->type && !sym->value) || sym->range_key || sym->range_value || sym->value_index >= 0) {
            const GoLspRef *ref = ref_at(analysis, base);
            if (ref && ref->ident) type = go_lsp_type_of(analysis, ref->ident, ref->pos, 0);
        }
        GoLspMembers members = {0};
        for (size_t k = chain->len - 1; k && type.expr; k--) {
            go_lsp_members(analysis, type, &members);
            type = (GoLspTypeRef){0};
            for (size_t i = 0; i < members.len; i++) {
                const GoLspMember *member = &members.items[i];
                if (!sv_eq(member->name, chain->items[k - 1])) continue;
                if (k == 1) {
                    str_set(signature, str_view(&member->detail));
                    str_set(docs, str_view(&member->doc));
                } else {
                    type = member->type;
                }
                break;
            }
        }
        go_lsp_members_free(&members);
    }

    if (!pkg.len) return;
    const GoVocabEntry *entry = go_vocab_find(pkg, name);
    if (!entry) return;
    str_append_cstr(docs, entry->doc);
    if (chain->len == 2 && entry->kind == 't') {
        str_append_cstr(signature, "func ");
        str_append(signature, name);
        str_append_cstr(signature, "(x)");
    } else {
        str_append_cstr(signature, entry->signature);
    }
}

static StrView trim_spaces(StrView text) {
    while (text.len && text.ptr[0] == ' ') text = sv_tail(text, 1);
    return text;
}

static bool signature_params(GoLspSignature *out, StrView signature, StrView name, int commas) {
    Str prefix = str_from(name);
    str_push(&prefix, '(');
    size_t start = sv_find(signature, str_view(&prefix), 0);
    if (start == SV_NPOS) {
        prefix.ptr[prefix.len - 1] = '[';
        start = sv_find(signature, str_view(&prefix), 0);
    }
    str_free(&prefix);
    StrView label = start != SV_NPOS ? sv_tail(signature, start) : signature;
    size_t open = sv_find_char(label, '(', 0), type_params = sv_find_char(label, '[', 0);
    if (type_params != SV_NPOS && type_params < open) {
        int depth = 0;
        for (size_t i = type_params; i < label.len; i++) {
            if (label.ptr[i] == '[') depth++;
            if (label.ptr[i] == ']' && --depth == 0) {
                size_t offset = sv_find_char(label, '(', i);
                open = offset;
                break;
            }
        }
    }
    if (open == SV_NPOS) return false;

    out->found = true;
    str_set(&out->label, label);
    int depth = 0;
    size_t param = open + 1;
    for (size_t i = open; i < label.len; i++) {
        char ch = label.ptr[i];
        if (ch == '(' || ch == '[' || ch == '{') {
            depth++;
        } else if (ch == ')' || ch == ']' || ch == '}') {
            if (--depth == 0) {
                StrView text = trim_spaces(sv_sub(label, param, i - param));
                if (text.len) strlist_push(&out->params, text);
                break;
            }
        } else if (ch == ',' && depth == 1) {
            strlist_push(&out->params, trim_spaces(sv_sub(label, param, i - param)));
            param = i + 2 <= label.len ? i + 2 : i + 1;
        }
    }
    int last = out->params.len ? (int)out->params.len - 1 : 0;
    out->active_param = commas < last ? commas : last;
    return true;
}

void go_lsp_signature_free(GoLspSignature *out) {
    str_free(&out->label);
    str_free(&out->documentation);
    strlist_free(&out->params);
    *out = (GoLspSignature){0};
}

void go_lsp_signature(const GoLspAnalysis *analysis, int line, int col, GoLspSignature *out) {
    go_lsp_signature_free(out);
    GoAstPos pos = go_lsp_source_pos(&analysis->source, line, col);
    GoParseTokens tokens = {0};
    go_parse_scan(sv_sub(str_view(&analysis->source.text), 0, (size_t)(pos - 1)), &tokens, NULL);
    int commas = 0;
    int open = open_call(&tokens, &commas);
    if (open > 0) {
        NameChain chain = {0};
        int i = open - 1;
        while (i >= 0 && tokens.items[i].token == GO_TOK_IDENT) {
            array_push(&chain, str_view(&tokens.items[i].literal));
            if (i < 1 || tokens.items[i - 1].token != GO_TOK_PERIOD) break;
            i -= 2;
        }
        if (chain.len) {
            Str signature = STR_INIT, docs = STR_INIT;
            signature_label(analysis, &chain, tokens.items[open - 1].pos, i >= 0 ? tokens.items[i].pos : 0, &signature, &docs);
            if (signature.len && signature_params(out, str_view(&signature), chain.items[0], commas)) {
                out->documentation = docs;
            } else {
                str_free(&docs);
            }
            str_free(&signature);
        }
        array_free(&chain);
    }
    go_parse_tokens_free(&tokens);
}
