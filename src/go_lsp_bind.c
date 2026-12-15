#include "go_lsp_bind.h"

#include <stdint.h>

#include "go_lsp_vocab.h"
#include "go_token.h"

static StrView ident_name(const GoAstIdent *id) {
    return id ? str_view(&id->Name.value_) : (StrView){0};
}

static void diag(GoLspBindings *bindings, GoAstPos start, GoAstPos end, GoLspDiagSeverity severity,
                 StrView code, StrView message, bool unnecessary, bool deprecated) {
    go_lsp_diag_push(bindings->diagnostics, go_lsp_source_range(bindings->source, start, end),
                     severity, code, message, unnecessary, deprecated);
}

void go_lsp_bind_ref(GoLspBindings *bindings, int scope, GoAstIdent *id, int symbol,
                     bool write, bool declaration, GoAstNode *selector_base) {
    GoLspRef ref = {
        .pos = id->NamePos, .len = (int)id->Name.value_.len, .sym = symbol, .write = write,
        .decl = declaration, .ident = id, .selector_base = selector_base, .scope = scope,
    };
    go_lsp_ref_push(bindings->refs, ref);
}

int go_lsp_bind_declare(GoLspBindings *bindings, int scope, int ref_scope, GoAstIdent *id,
                        GoLspSymKind kind, GoAstNode *decl, GoAstNode *type, GoAstNode *value, int value_index) {
    StrView name = ident_name(id);
    if (!name.len || sv_eq_cstr(name, "_")) return -1;
    GoLspSym symbol = go_lsp_sym_init(kind);
    symbol.pos = id->NamePos;
    symbol.decl = decl;
    symbol.type = type;
    symbol.value = value;
    symbol.value_index = value_index;
    symbol.scope = scope;
    symbol.local = scope != bindings->package_scope && scope != bindings->file_scope;

    int index = go_lsp_symbol_push(bindings->symbols, symbol, name, (StrView){0});
    GoLspScope *block = &bindings->scopes->items[scope];
    if (go_lsp_scope_get(block, name) < 0) {
        go_lsp_scope_set(block, name, index);
    } else if (scope != bindings->package_scope || !sv_eq_cstr(name, "init")) {
        Str message = str_from(name);
        str_append_cstr(&message, " redeclared in this block");
        diag(bindings, symbol.pos, symbol.pos + (int)name.len, GO_LSP_DIAG_ERROR,
             SV_LIT("redeclared"), str_view(&message), false, false);
        str_free(&message);
    }
    go_lsp_bind_ref(bindings, ref_scope, id, index, false, true, NULL);
    return index;
}

void go_lsp_bind_use(GoLspBindings *bindings, int scope, GoAstIdent *id, bool write) {
    int index = go_lsp_scope_lookup(bindings->scopes, scope, ident_name(id));
    if (!write && index >= 0) bindings->symbols->items[index].used = true;
    go_lsp_bind_ref(bindings, scope, id, index, write, false, NULL);
}

void go_lsp_bind_import(GoLspBindings *bindings, GoLspImport *import) {
    GoAstImportSpec *spec = import->spec;
    int file = bindings->file_scope;
    if (go_lsp_import_binds(import)) {
        GoLspSym symbol = go_lsp_sym_init(GO_LSP_SYM_IMPORT);
        symbol.pos = spec->Name ? spec->Name->NamePos : spec->Path->ValuePos;
        symbol.decl = spec;
        symbol.scope = file;
        symbol.doc = spec->Doc;
        StrView name = str_view(&import->name);
        import->sym = go_lsp_symbol_push(bindings->symbols, symbol, name, str_view(&import->path));
        go_lsp_scope_set(&bindings->scopes->items[file], name, import->sym);
    }
    if (spec->Name) go_lsp_bind_ref(bindings, file, spec->Name, import->sym, false, true, NULL);
}

static void label_diag(GoLspBindings *bindings, GoAstPos start, GoAstPos end, StrView code,
                       StrView name, StrView suffix, bool unnecessary) {
    Str message = str_from_cstr("label ");
    str_append(&message, name);
    str_append(&message, suffix);
    diag(bindings, start, end, GO_LSP_DIAG_ERROR, code, str_view(&message), unnecessary, false);
    str_free(&message);
}

void go_lsp_bind_collect_labels(GoLspBindings *bindings, int scope, GoAstNode *node, StrMap *labels) {
    GoAstNodeKind kind = go_ast_node_kind(node);
    if (!node || kind <= GO_AST_ChanType) return;
    if (kind == GO_AST_LabeledStmt) {
        GoAstLabeledStmt *stmt = node;
        GoAstIdent *id = stmt->Label;
        StrView name = ident_name(id);
        if (!sv_eq_cstr(name, "_")) {
            if (strmap_has(labels, name)) {
                label_diag(bindings, id->NamePos, go_ast_node_end(id), SV_LIT("redeclared"),
                           name, SV_LIT(" already defined"), false);
            } else {
                GoLspSym symbol = go_lsp_sym_init(GO_LSP_SYM_LABEL);
                symbol.pos = id->NamePos;
                symbol.decl = stmt;
                symbol.local = true;
                symbol.scope = scope;
                int index = go_lsp_symbol_push(bindings->symbols, symbol, name, (StrView){0});
                *(int *)strmap_put(labels, name, NULL) = index;
                go_lsp_bind_ref(bindings, scope, id, index, false, true, NULL);
            }
        }
    }
    GoAstChildCursor cursor = go_ast_child_cursor(node, kind, go_ast_read_child_field);
    GoAstNode *child;
    while ((child = go_ast_child_next(&cursor))) go_lsp_bind_collect_labels(bindings, scope, child, labels);
}

void go_lsp_bind_check_labels(GoLspBindings *bindings, const StrMap *labels) {
    size_t *order = strmap_sorted_order(labels);
    for (size_t i = 0; i < strmap_len(labels); i++) {
        int index = *(const int *)strmap_value_at(labels, order[i]);
        const GoLspSym *symbol = &bindings->symbols->items[index];
        if (!symbol->used) {
            label_diag(bindings, symbol->pos, symbol->pos + (int)symbol->name.len, SV_LIT("unused-label"),
                       strmap_key_at(labels, order[i]), SV_LIT(" defined and not used"), true);
        }
    }
    free(order);
}

bool go_lsp_bind_branch_label(GoLspBindings *bindings, int scope, const GoAstBranchStmt *branch, const StrMap *labels) {
    if (!branch->Label) return true;
    GoAstIdent *id = branch->Label;
    StrView name = ident_name(id);
    const int *index = strmap_get(labels, name);
    go_lsp_bind_ref(bindings, scope, id, index ? *index : -1, false, false, NULL);
    if (index) {
        bindings->symbols->items[*index].used = true;
        return true;
    }
    label_diag(bindings, id->NamePos, go_ast_node_end(id), SV_LIT("undefined-label"),
               name, SV_LIT(" not defined"), false);
    return false;
}

static void check_unused(GoLspBindings *bindings) {
    for (size_t i = 0; i < bindings->symbols->len; i++) {
        const GoLspSym *symbol = &bindings->symbols->items[i];
        if (symbol->kind != GO_LSP_SYM_VAR || !symbol->local || symbol->used) continue;
        Str message = str_from_cstr("declared and not used: ");
        str_append(&message, str_view(&symbol->name));
        diag(bindings, symbol->pos, symbol->pos + (int)symbol->name.len, GO_LSP_DIAG_ERROR,
             SV_LIT("unused-variable"), str_view(&message), true, false);
        str_free(&message);
    }
}

static uint64_t ident_key(const GoAstNode *ident) {
    return (uint64_t)(uintptr_t)ident;
}

static int symbol_of(const IntMap *idents, const GoAstNode *ident) {
    const int *index = intmap_get(idents, ident_key(ident));
    return index ? *index : -1;
}

static bool has_unresolved_base(const GoLspRefArray *refs, const IntMap *idents) {
    for (size_t i = 0; i < refs->len; i++) {
        const GoAstIdent *base = refs->items[i].selector_base;
        if (go_ast_node_kind(base) == GO_AST_Ident && symbol_of(idents, base) < 0 &&
            !go_lsp_is_universe(ident_name(base))) return true;
    }
    return false;
}

static void check_imports(GoLspBindings *bindings, const GoLspImports *imports, const IntMap *idents) {
    bool unresolved = has_unresolved_base(bindings->refs, idents);
    for (size_t i = 0; i < imports->len; i++) {
        const GoLspImport *import = &imports->items[i];
        if (import->sym < 0 || bindings->symbols->items[import->sym].used || (!import->certain && unresolved)) continue;
        Str message = str_from_cstr("\"");
        str_append(&message, str_view(&import->path));
        str_append_cstr(&message, "\" imported");
        if (import->spec->Name) {
            str_append_cstr(&message, " as ");
            str_append(&message, str_view(&import->name));
        }
        str_append_cstr(&message, " and not used");
        diag(bindings, go_ast_node_start(import->spec), go_ast_node_end(import->spec), GO_LSP_DIAG_ERROR,
             SV_LIT("unused-import"), str_view(&message), true, false);
        str_free(&message);
    }
}

static bool platform_dependent(StrView path) {
    return sv_eq_cstr(path, "syscall") || sv_starts_with(path, SV_LIT("runtime")) ||
           sv_eq_cstr(path, "os/signal") || sv_starts_with(path, SV_LIT("internal/")) ||
           sv_find(path, SV_LIT("/internal/"), 0) != SV_NPOS;
}

static void append_deprecation(Str *message, StrView doc) {
    size_t start = sv_find(doc, SV_LIT("Deprecated:"), 0);
    if (start == SV_NPOS) return;
    StrView why = sv_tail(doc, start + 11);
    size_t end = sv_find(why, SV_LIT("\n\n"), 0);
    if (end != SV_NPOS) why.len = end;
    while (why.len && (why.ptr[0] == ' ' || why.ptr[0] == '\n')) why = sv_tail(why, 1);
    if (!why.len) return;
    str_append_cstr(message, ": ");
    for (size_t i = 0; i < why.len; i++) str_push(message, why.ptr[i] == '\n' ? ' ' : why.ptr[i]);
}

static void check_std_members(GoLspBindings *bindings, bool host_build, const IntMap *idents) {
    StrView pkg = ident_name(bindings->source->parse.file->Name);
    StrView tested = {0};
    if (pkg.len > 5 && sv_ends_with(pkg, SV_LIT("_test"))) tested = sv_sub(pkg, 0, pkg.len - 5);
    for (size_t i = 0; i < bindings->refs->len; i++) {
        const GoLspRef *ref = &bindings->refs->items[i];
        const GoAstIdent *base = ref->selector_base;
        if (go_ast_node_kind(base) != GO_AST_Ident) continue;
        int index = symbol_of(idents, base);
        if (index < 0 || bindings->symbols->items[index].kind != GO_LSP_SYM_IMPORT) continue;
        StrView path = str_view(&bindings->symbols->items[index].import_path);
        if (!go_vocab_find(path, (StrView){0})) continue;
        StrView name = ident_name(ref->ident);
        if (!go_token_is_exported(name)) continue;
        const GoVocabEntry *entry = go_vocab_find(path, name);
        if (entry && !entry->deprecated) continue;
        if (!entry && (!host_build || platform_dependent(path) || sv_eq(go_lsp_std_package_name(path), tested))) continue;

        Str message = entry ? (Str)STR_INIT : str_from_cstr("undefined: ");
        str_append(&message, ident_name(base));
        str_push(&message, '.');
        str_append(&message, name);
        GoAstPos end = ref->pos + ref->len;
        if (entry) {
            str_append_cstr(&message, " is deprecated");
            append_deprecation(&message, sv_from_cstr(entry->doc));
            diag(bindings, ref->pos, end, GO_LSP_DIAG_HINT, SV_LIT("deprecated"), str_view(&message), false, true);
        } else {
            diag(bindings, go_ast_node_start(base), end, GO_LSP_DIAG_ERROR,
                 SV_LIT("undefined"), str_view(&message), false, false);
        }
        str_free(&message);
    }
}

static void index_selector_bases(const GoLspRefArray *refs, IntMap *idents) {
    for (size_t i = 0; i < refs->len; i++) {
        const GoAstNode *base = refs->items[i].selector_base;
        if (go_ast_node_kind(base) == GO_AST_Ident) *(int *)intmap_put(idents, ident_key(base), NULL) = -1;
    }
    if (!intmap_len(idents)) return;
    for (size_t i = 0; i < refs->len; i++) {
        const GoLspRef *ref = &refs->items[i];
        int *index = intmap_get(idents, ident_key(ref->ident));
        if (index) *index = ref->sym;
    }
}

void go_lsp_bind_check_diagnostics(GoLspBindings *bindings, const GoLspImports *imports, bool host_build) {
    check_unused(bindings);
    IntMap idents;
    intmap_init(&idents, sizeof(int));
    index_selector_bases(bindings->refs, &idents);
    check_imports(bindings, imports, &idents);
    check_std_members(bindings, host_build, &idents);
    intmap_free(&idents);
}
