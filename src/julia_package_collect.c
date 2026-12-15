#include "julia_package_collect.h"

#include "base/fs.h"
#include "base/map.h"
#include "julia_lsp_outline.h"
#include "julia_lsp_document.h"
#include "julia_parse.h"
#include "julia_package_paths.h"

typedef enum JuliaPackageNodeKind {
    JULIA_PACKAGE_OTHER, JULIA_PACKAGE_BLOCK, JULIA_PACKAGE_DOC, JULIA_PACKAGE_BINDING,
    JULIA_PACKAGE_EXPORT, JULIA_PACKAGE_MODULE, JULIA_PACKAGE_MACRO_CALL, JULIA_PACKAGE_CALL,
    JULIA_PACKAGE_FUNCTION, JULIA_PACKAGE_ASSIGN, JULIA_PACKAGE_TYPE, JULIA_PACKAGE_MACRO,
    JULIA_PACKAGE_IDENTIFIER, JULIA_PACKAGE_MACRO_NAME, JULIA_PACKAGE_WRAPPED_TYPE,
} JuliaPackageNodeKind;

typedef struct JuliaPackageNode {
    JuliaPackageNodeKind kind;
    uint32_t offset, children;
} JuliaPackageNode;

typedef struct JuliaPackageSource {
    const JuliaLspSource *source;
    const JuliaLspSyntax *syntax;
} JuliaPackageSource;

typedef struct Entry {
    const char *kind;
    StrList signatures, docs;
    uint32_t definition;
    bool has_definition, extends_base;
} Entry;

typedef struct Collection {
    const JuliaPackageSource *source;
    StrMap entries;
    StrList exports;
    bool complete;
} Collection;

static bool is_identifier(JuliaPackageNodeKind kind) { return kind == JULIA_PACKAGE_IDENTIFIER; }

static JuliaPackageNodeKind package_kind(JuliaLspNodeKind kind) {
    switch (kind) {
    case JULIA_LSP_NODE_Block: case JULIA_LSP_NODE_Toplevel: return JULIA_PACKAGE_BLOCK;
    case JULIA_LSP_NODE_Doc: return JULIA_PACKAGE_DOC;
    case JULIA_LSP_NODE_Const: case JULIA_LSP_NODE_Global: return JULIA_PACKAGE_BINDING;
    case JULIA_LSP_NODE_Export: return JULIA_PACKAGE_EXPORT;
    case JULIA_LSP_NODE_Module: return JULIA_PACKAGE_MODULE;
    case JULIA_LSP_NODE_MacroCall: return JULIA_PACKAGE_MACRO_CALL;
    case JULIA_LSP_NODE_Call: return JULIA_PACKAGE_CALL;
    case JULIA_LSP_NODE_Function: return JULIA_PACKAGE_FUNCTION;
    case JULIA_LSP_NODE_Assign: return JULIA_PACKAGE_ASSIGN;
    case JULIA_LSP_NODE_Struct: case JULIA_LSP_NODE_Abstract: return JULIA_PACKAGE_WRAPPED_TYPE;
    case JULIA_LSP_NODE_Primitive: return JULIA_PACKAGE_TYPE;
    case JULIA_LSP_NODE_Macro: return JULIA_PACKAGE_MACRO;
    case JULIA_LSP_NODE_Ident: case JULIA_LSP_NODE_Var: return JULIA_PACKAGE_IDENTIFIER;
    case JULIA_LSP_NODE_MacroName: return JULIA_PACKAGE_MACRO_NAME;
    default: return JULIA_PACKAGE_OTHER;
    }
}

static JuliaPackageNode node(const JuliaPackageSource *source, int index) {
    const JuliaLspNode *value = &source->syntax->nodes.items[index];
    return (JuliaPackageNode){package_kind(value->k), value->b, value->nkid};
}

static int child(const JuliaPackageSource *source, int index, uint32_t slot) {
    const JuliaLspNode *value = &source->syntax->nodes.items[index];
    return (int)source->syntax->kids.items[value->kid0 + slot];
}

static StrView source_text(const JuliaPackageSource *source, int index) {
    const JuliaLspNode *value = &source->syntax->nodes.items[index];
    return sv_sub(str_view(&source->source->text), value->b, value->e - value->b);
}

static Str source_identifier(const JuliaPackageSource *source, int index) {
    return str_from(julia_lsp_syntax_name(source->syntax, str_view(&source->source->text), index));
}

static Str source_docstring(const JuliaPackageSource *source, int index) {
    return julia_lsp_docstring(source->syntax, str_view(&source->source->text), index);
}

static void add_unique(StrList *list, StrView text) {
    for (size_t i = 0; i < list->len; ++i)
        if (sv_eq(str_view(&list->items[i]), text)) return;
    strlist_push(list, text);
}

static void define(Entry *entry, uint32_t offset) {
    if (entry->has_definition) return;
    entry->definition = offset;
    entry->has_definition = true;
}

static void collect_exports(Collection *collection, int index, uint32_t children) {
    const JuliaPackageSource *source = collection->source;
    for (uint32_t slot = 0; slot < children; ++slot) {
        int id = child(source, index, slot);
        bool macro = node(source, id).kind == JULIA_PACKAGE_MACRO_NAME;
        Str name = macro ? str_from(source_text(source, id)) : source_identifier(source, id);
        if (name.len) {
            if (macro && name.ptr[0] != '@') str_insert(&name, 0, SV_LIT("@"));
            strlist_push(&collection->exports, str_view(&name));
        }
        str_free(&name);
    }
}

static void collect_submodule(Collection *collection, int index, JuliaPackageNode module) {
    const JuliaPackageSource *source = collection->source;
    for (uint32_t slot = 0; slot < module.children; ++slot) {
        int id = child(source, index, slot);
        if (!is_identifier(node(source, id).kind)) continue;
        Str name = source_identifier(source, id);
        Entry *entry = strmap_put(&collection->entries, str_view(&name), NULL);
        entry->kind = "module";
        Str doc = source_docstring(source, index);
        if (doc.len) strlist_push(&entry->docs, str_view(&doc));
        define(entry, module.offset);
        str_free(&doc);
        str_free(&name);
        break;
    }
}

static void collect_definition(Collection *collection, int index, JuliaPackageNode definition) {
    const JuliaPackageSource *source = collection->source;
    Str signature = julia_lsp_signature_text(source->syntax, str_view(&source->source->text), index);
    StrView sig = str_view(&signature);
    if (!sig.len) {
        str_free(&signature);
        return;
    }
    bool qualified;
    StrView name = julia_package_defined_name(sig, &qualified);
    bool macro = definition.kind == JULIA_PACKAGE_MACRO;
    bool extends_base = qualified && sv_starts_with(sig, SV_LIT("Base."));
    if ((!name.len && !macro) || sv_find_any(name, " ,;", 0) != SV_NPOS || (qualified && !extends_base)) {
        str_free(&signature);
        return;
    }
    Str macro_name = {0};
    if (macro) {
        str_push(&macro_name, '@');
        str_append(&macro_name, name);
        name = str_view(&macro_name);
    }
    Entry *entry = strmap_put(&collection->entries, name, NULL);
    if (!entry->kind) {
        size_t paren = sv_find_char(sig, '(', 0);
        bool call = paren != SV_NPOS && paren < sv_find_char(sig, '=', 0);
        bool type = definition.kind == JULIA_PACKAGE_TYPE || definition.kind == JULIA_PACKAGE_WRAPPED_TYPE;
        entry->kind = type ? "type" : macro ? "macro" :
                      definition.kind == JULIA_PACKAGE_FUNCTION || call ? "function" : "constant";
    }
    entry->extends_base |= extends_base;
    define(entry, definition.offset);

    Str doc = source_docstring(source, index);
    if (doc.len) {
        add_unique(&entry->docs, str_view(&doc));
        StrList signatures = julia_package_doc_signatures(str_view(&doc));
        bool function = sv_eq_cstr(SV_LIT("function"), entry->kind);
        for (size_t i = 0; i < signatures.len; ++i) {
            StrView item = str_view(&signatures.items[i]);
            if (!function || sv_find_char(item, '(', 0) != SV_NPOS) add_unique(&entry->signatures, item);
        }
        strlist_free(&signatures);
    }
    str_free(&doc);
    str_free(&macro_name);
    str_free(&signature);
}

static void collect(Collection *collection, int index) {
    const JuliaPackageSource *source = collection->source;
    JuliaPackageNode value = node(source, index);
    switch (value.kind) {
    case JULIA_PACKAGE_BLOCK:
        for (uint32_t slot = 0; slot < value.children; ++slot) collect(collection, child(source, index, slot));
        break;
    case JULIA_PACKAGE_DOC:
        if (value.children >= 2) collect(collection, child(source, index, 1));
        break;
    case JULIA_PACKAGE_BINDING:
        if (value.children) collect(collection, child(source, index, 0));
        break;
    case JULIA_PACKAGE_EXPORT:
        collect_exports(collection, index, value.children);
        break;
    case JULIA_PACKAGE_MODULE:
        collect_submodule(collection, index, value);
        break;
    case JULIA_PACKAGE_MACRO_CALL: {
        StrView text = source_text(source, index);
        if (sv_starts_with(text, SV_LIT("@reexport")) || sv_starts_with(text, SV_LIT("@eval")))
            collection->complete = false;
        if (value.children >= 2) {
            int last = child(source, index, value.children - 1);
            JuliaPackageNodeKind kind = node(source, last).kind;
            if (kind == JULIA_PACKAGE_WRAPPED_TYPE || kind == JULIA_PACKAGE_FUNCTION) collect(collection, last);
        }
        break;
    }
    case JULIA_PACKAGE_CALL: {
        StrView text = source_text(source, index);
        if (sv_starts_with(text, SV_LIT("include(")) || sv_starts_with(text, SV_LIT("eval(")))
            collection->complete = false;
        break;
    }
    case JULIA_PACKAGE_FUNCTION:
    case JULIA_PACKAGE_ASSIGN:
    case JULIA_PACKAGE_TYPE:
    case JULIA_PACKAGE_WRAPPED_TYPE:
    case JULIA_PACKAGE_MACRO:
        collect_definition(collection, index, value);
        break;
    default:
        break;
    }
}

static int package_body(JuliaPackage *package, const JuliaPackageSource *source) {
    int root = source->syntax->root;
    if (root < 0) return root;
    StrView name = sv_from_cstr(julia_package_name(package));
    uint32_t roots = node(source, root).children;
    for (uint32_t i = 0; i < roots; ++i) {
        int index = child(source, root, i);
        JuliaPackageNode value = node(source, index);
        if (value.kind == JULIA_PACKAGE_DOC && value.children >= 2) {
            index = child(source, index, 1);
            value = node(source, index);
        }
        if (value.kind != JULIA_PACKAGE_MODULE) continue;
        bool named = false;
        int body = root;
        for (uint32_t j = 0; j < value.children; ++j) {
            int member = child(source, index, j);
            JuliaPackageNodeKind kind = node(source, member).kind;
            if (is_identifier(kind)) {
                Str candidate = source_identifier(source, member);
                named |= sv_eq(name, str_view(&candidate));
                str_free(&candidate);
            }
            if (named && kind == JULIA_PACKAGE_BLOCK) body = member;
        }
        if (named) {
            Str doc = source_docstring(source, index);
            julia_package_set_doc(package, str_view(&doc));
            str_free(&doc);
            return body;
        }
    }
    return root;
}

static void collect_package(JuliaPackage *package, const JuliaPackageSource *source) {
    Collection collection = {.source = source, .complete = true};
    strmap_init(&collection.entries, sizeof(Entry));
    int body = package_body(package, source);
    if (body >= 0) collect(&collection, body);
    julia_package_set_complete(package, collection.complete);

    for (size_t i = 0; i < collection.exports.len; ++i) {
        StrView name = str_view(&collection.exports.items[i]);
        julia_package_export(package, name);
        bool added;
        Entry *entry = strmap_put(&collection.entries, name, &added);
        if (added) entry->kind = name.ptr[0] == '@' ? "macro" : "function";
    }
    strlist_free(&collection.exports);
    for (size_t i = 0; i < strmap_len(&collection.entries); ++i) {
        StrView name = strmap_key_at(&collection.entries, i);
        Entry *entry = strmap_value_at(&collection.entries, i);
        Str signatures = strlist_join(&entry->signatures, SV_LIT("\n"));
        Str docs = strlist_join(&entry->docs, SV_LIT("\n\n\n---\n\n"));
        int line = 0, column = 0;
        if (entry->has_definition) julia_lsp_source_position(source->source, entry->definition, &line, &column);
        julia_package_add_row(package, name, sv_from_cstr(entry->kind), str_view(&signatures), str_view(&docs),
                              entry->extends_base, entry->has_definition, line, column);
        str_free(&signatures);
        str_free(&docs);
        strlist_free(&entry->signatures);
        strlist_free(&entry->docs);
    }
    strmap_free(&collection.entries);
    julia_package_finish(package);
}

JuliaPackage *julia_package_build_source(void *context, StrView name, const char *file) {
    (void)context;
    Str text = STR_INIT;
    if (!fs_read_file(file, &text)) {
        str_free(&text);
        return NULL;
    }
    JuliaLspSource source = {0};
    julia_lsp_source_build_text(&source, str_view(&text));
    str_free(&text);

    JuliaParseResult parsed = {0};
    julia_parse(str_view(&source.text), &parsed);
    JuliaLspSyntax syntax = {0};
    julia_lsp_syntax_build(&syntax, &parsed.tree);
    julia_parse_result_free(&parsed);

    JuliaPackage *package = julia_package_new(name, sv_from_cstr(file));
    const JuliaPackageSource view = {&source, &syntax};
    collect_package(package, &view);
    julia_lsp_syntax_free(&syntax);
    julia_lsp_source_free(&source);
    return package;
}


static int import_child(const JuliaWireDocument *document, const JuliaLspNode *node, uint32_t index) {
    return (int)document->syntax.kids.items[node->kid0 + index];
}

static StrView import_text(const JuliaWireDocument *document, int id) {
    const JuliaLspNode *node = &document->syntax.nodes.items[id];
    return sv_sub(str_view(&document->source.text), node->b, node->e - node->b);
}

static void import_binding(JuliaWireDocument *document, int id, int scope, int module) {
    const JuliaLspNode *node = &document->syntax.nodes.items[id];
    int target;
    if (node->k == JULIA_LSP_NODE_As && node->nkid == 2) target = import_child(document, node, 1);
    else if (node->k == JULIA_LSP_NODE_ImportPath && node->nkid) target = import_child(document, node, node->nkid - 1);
    else if (node->k == JULIA_LSP_NODE_Ident || node->k == JULIA_LSP_NODE_Var || node->k == JULIA_LSP_NODE_MacroName)
        target = id;
    else return;

    const JuliaLspNode *entry = &document->syntax.nodes.items[target];
    bool macro = entry->k == JULIA_LSP_NODE_MacroName;
    StrView name = macro ? import_text(document, target) :
        julia_lsp_syntax_name(&document->syntax, str_view(&document->source.text), target);
    Str prefixed = STR_INIT;
    if (macro && (!name.len || name.ptr[0] != '@')) {
        str_push(&prefixed, '@');
        str_append(&prefixed, name);
        name = str_view(&prefixed);
    }
    if (name.len && !sv_eq_cstr(name, ".")) {
        int var = julia_lsp_scope_binding(&document->scopes.items[module], name);
        if (var < 0)
            var = julia_lsp_bind_variable(&document->scopes, &document->vars, module, name,
                                         JL_VAR_IMPORT, entry->b, entry->e, id);
        julia_lsp_record_occurrence(&document->occs, &document->vars, entry->b, entry->e, var, scope, true, true, name);
    }
    str_free(&prefixed);
}

static bool known_module(StrView name) {
    size_t count;
    const JuliaLspApi *api = JuliaLspApiTable(&count);
    for (size_t i = 0; i < count; ++i)
        if (sv_eq_cstr(name, api[i].module)) return true;
    return false;
}

static void using_path(JuliaWireDocument *document, const JuliaLspNode *node, int module) {
    Str path = STR_INIT;
    for (uint32_t i = 0; i < node->nkid; ++i) {
        if (path.len && path.ptr[path.len - 1] != '.') str_push(&path, '.');
        str_append(&path, import_text(document, import_child(document, node, i)));
    }
    StrView name = str_view(&path);
    if (!sv_eq_cstr(name, "Base") && !sv_eq_cstr(name, "Core")) {
        bool known = known_module(name);
        if (!known) {
            const JuliaPackage *package = julia_package_find(name, str_view(&document->path), julia_package_build_source, NULL);
            if (package) {
                known = julia_package_complete(package);
                julia_lsp_package_add(&document->packages, name, package);
            }
        }
        JuliaLspScope *scope = &document->scopes.items[module];
        strlist_push(known ? &scope->usings : &scope->unknown_usings, name);
    }
    str_free(&path);
}

void julia_lsp_import(JuliaWireDocument *document, int id, int scope, bool is_using) {
    int module = document->scopes.items[scope].module;
    const JuliaLspNode *node = &document->syntax.nodes.items[id];
    for (uint32_t i = 0; i < node->nkid; ++i) {
        int child = import_child(document, node, i);
        const JuliaLspNode *entry = &document->syntax.nodes.items[child];
        if (entry->k == JULIA_LSP_NODE_Colon) {
            for (uint32_t j = 1; j < entry->nkid; ++j)
                import_binding(document, import_child(document, entry, j), scope, module);
        } else if (entry->k == JULIA_LSP_NODE_ImportPath || entry->k == JULIA_LSP_NODE_As) {
            import_binding(document, child, scope, module);
            if (is_using && entry->k == JULIA_LSP_NODE_ImportPath) using_path(document, entry, module);
        }
    }
}
