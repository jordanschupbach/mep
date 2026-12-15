#include "nix_lsp_navigation.h"

#include "nix_lsp_text.h"
#include "nix_parse_lexer.h"

typedef NixAstNode Node;
typedef NixDef Def;
typedef NixUse Use;
typedef NixScope Scope;

void nix_lsp_walk(Node *root, NixNodeVisitor visitor, void *context) {
    if (!root || !visitor(root, context)) return;
    for (size_t i = 0; i < root->kids.len; ++i) nix_lsp_walk(root->kids.items[i], visitor, context);
    nix_lsp_walk(root->body, visitor, context);
    nix_lsp_walk(root->e, visitor, context);
    nix_lsp_walk(root->def, visitor, context);
    for (size_t i = 0; i < root->path.len; ++i) nix_lsp_walk(root->path.items[i].expr, visitor, context);
    for (size_t i = 0; i < root->inherit_from.len; ++i) nix_lsp_walk(root->inherit_from.items[i], visitor, context);
    for (size_t i = 0; i < root->attrs.len; ++i) nix_lsp_walk(root->attrs.items[i].value, visitor, context);
    for (size_t i = 0; i < root->dynamic_attrs.len; ++i) {
        nix_lsp_walk(root->dynamic_attrs.items[i].name_expr, visitor, context);
        nix_lsp_walk(root->dynamic_attrs.items[i].value, visitor, context);
    }
    for (size_t i = 0; i < root->formals.len; ++i) nix_lsp_walk(root->formals.items[i].def, visitor, context);
}

typedef struct VarSearch {
    int offset;
    Node *best;
} VarSearch;

static bool find_var(Node *node, void *context) {
    VarSearch *search = context;
    const int offset = search->offset;
    if (node->kind == NIX_AST_VAR && !node->missing && node->start <= offset && offset <= node->end) {
        const Node *best = search->best;
        if (!best || node->end - node->start <= best->end - best->start) search->best = node;
    }
    return true;
}

Node *nix_lsp_var_at(Node *root, int offset) {
    VarSearch search = {.offset = offset};
    nix_lsp_walk(root, find_var, &search);
    return search.best;
}

NixDef *nix_lsp_decl_at(const NixLspIndex *index, int offset) {
    for (size_t i = 0; i < index->defs.len; ++i) {
        Def *def = index->defs.items[i];
        if (def->kind == NIX_DEF_BUILTIN) continue;
        for (size_t j = 0; j < def->decl_sites.len; ++j) {
            const NixDeclSite site = def->decl_sites.items[j];
            if (site.start <= offset && offset <= site.end) return def;
        }
        if (def->name_start <= offset && offset <= def->name_end && def->name_end > def->name_start) return def;
    }
    return NULL;
}

static const Def *target_at(const NixLspIndex *index, Node *root, int offset) {
    const Node *var = nix_lsp_var_at(root, offset);
    const Use *use = var ? nix_lsp_use_of(index, var) : NULL;
    return use && use->def ? use->def : nix_lsp_decl_at(index, offset);
}

static void add_occurrence(NixOccurrences *out, IntMap *seen, int start, int end, bool declaration) {
    const uint64_t key = ((uint64_t)(uint32_t)start << 32) | (uint32_t)end;
    bool added;
    intmap_put(seen, key, &added);
    if (added) array_push(out, ((NixOccurrence){start, end, declaration}));
}

static NixOccurrences occurrences(const NixLspIndex *index, const Def *def) {
    NixOccurrences out = ARRAY_INIT;
    IntMap seen;
    intmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < def->decl_sites.len; ++i) {
        const NixDeclSite site = def->decl_sites.items[i];
        add_occurrence(&out, &seen, site.start, site.end, true);
    }
    for (size_t i = 0; i < def->uses.len; ++i) {
        const Use *use = &index->uses.items[def->uses.items[i]];
        if (use->var) add_occurrence(&out, &seen, use->start, use->end, false);
    }
    intmap_free(&seen);
    return out;
}

NixOccurrences nix_lsp_references(const NixLspIndex *index, Node *root, int offset) {
    const Def *def = target_at(index, root, offset);
    return def ? occurrences(index, def) : (NixOccurrences){0};
}

NixRenameTarget nix_lsp_prepare_rename(const NixLspIndex *index, Node *root, int offset) {
    const Def *def = target_at(index, root, offset);
    if (!def || def->kind == NIX_DEF_BUILTIN) return (NixRenameTarget){0};
    NixRenameTarget target = {.name = def->name};
    for (size_t i = 0; i < def->decl_sites.len; ++i) {
        const NixDeclSite site = def->decl_sites.items[i];
        if (site.start <= offset && offset <= site.end)
            target = (NixRenameTarget){true, site.start, site.end, def->name};
    }
    for (size_t i = 0; i < def->uses.len; ++i) {
        const Use *use = &index->uses.items[def->uses.items[i]];
        if (use->var && use->start <= offset && offset <= use->end)
            target = (NixRenameTarget){true, use->start, use->end, def->name};
    }
    return target;
}

static void named_error(Str *error, StrView name, const char *suffix) {
    str_clear(error);
    str_push(error, '\'');
    str_append(error, name);
    str_append(error, sv_from_cstr(suffix));
}

static bool rename_allowed(const NixLspIndex *index, const Def *def, StrView name,
                           const int *line_starts, size_t line_count, Str *error) {
    if (def->kind == NIX_DEF_FORMAL) {
        named_error(error, def->name, "' is a named argument: callers pass it by name, so renaming it here would break them");
        return false;
    }
    if (def->attr_kind != NIX_AST_ATTR_DEF_PLAIN) {
        named_error(error, def->name, "' is bound by `inherit`, which takes its name from the attribute it inherits");
        return false;
    }
    for (size_t i = 0; i < def->uses.len; ++i) {
        const Use *use = &index->uses.items[def->uses.items[i]];
        if (use->inherit_use) {
            named_error(error, def->name, "' is inherited by name at line ");
            str_appendf(error, "%d; renaming it would rename that attribute too",
                        nix_lsp_line_at(line_starts, line_count, use->start) + 1);
            return false;
        }
        if (!use->var) {
            named_error(error, def->name, "' is used implicitly (by an operator or a <path>)");
            return false;
        }
        for (const Scope *scope = use->scope; scope && scope != def->scope; scope = scope->up) {
            if (scope->kind != NIX_SCOPE_WITH && nix_lsp_scope_find(scope, name)) {
                named_error(error, name, "' is already bound where '");
                str_append(error, def->name);
                str_append(error, SV_LIT("' is used"));
                return false;
            }
        }
    }
    if (nix_lsp_scope_find(def->scope, name)) {
        named_error(error, name, "' is already bound here");
        return false;
    }
    // A dynamic or undefined name must not acquire the renamed binding.
    for (size_t i = 0; i < index->uses.len; ++i) {
        const Use *use = &index->uses.items[i];
        if (!use->var || use->def || !sv_eq(use->var->name, name)) continue;
        for (const Scope *scope = use->scope; scope; scope = scope->up) {
            if (scope == def->scope) {
                named_error(error, name, "' is used inside this scope already (from a `with`)");
                return false;
            }
        }
    }
    return true;
}

NixOccurrences nix_lsp_rename(const NixLspIndex *index, Node *root, int offset, StrView name,
                             const int *line_starts, size_t line_count, Str *error) {
    const Def *def = target_at(index, root, offset);
    if (!def) str_set(error, SV_LIT("no binding here to rename"));
    else if (def->kind == NIX_DEF_BUILTIN) named_error(error, def->name, "' is a builtin");
    else if (!nix_parse_is_identifier(name)) named_error(error, name, "' is not a Nix identifier");
    else if (!sv_eq(def->name, name) && rename_allowed(index, def, name, line_starts, line_count, error))
        return occurrences(index, def);
    return (NixOccurrences){0};
}

void nix_lsp_occurrences_free(NixOccurrences *occurrences) {
    array_free(occurrences);
}

// Follow statically known attribute sets, limiting traversal through
// recursive bindings. The parser has already merged ordinary attributes.
static Node *static_attrs(const NixLspIndex *index, Node *expr, int depth);

static Node *follow_attr(const NixLspIndex *index, const Node *base, StrView name, int depth) {
    Node *next = NULL;
    for (size_t i = 0; i < base->attrs.len; ++i) {
        const NixAstAttrDef *attr = &base->attrs.items[i];
        if (attr->kind == NIX_AST_ATTR_DEF_PLAIN && sv_eq(attr->name, name))
            next = static_attrs(index, attr->value, depth);
    }
    return next;
}

static Node *static_attrs(const NixLspIndex *index, Node *expr, int depth) {
    if (!expr || depth > 24) return NULL;
    switch (expr->kind) {
    case NIX_AST_ATTRS:
        return expr->old_let ? NULL : expr;
    case NIX_AST_VAR: {
        const Use *use = nix_lsp_use_of(index, expr);
        const Def *def = use ? use->def : NULL;
        return def && (def->kind == NIX_DEF_LET || def->kind == NIX_DEF_REC)
            ? static_attrs(index, def->value, depth + 1) : NULL;
    }
    case NIX_AST_SELECT: {
        Node *base = static_attrs(index, expr->e, depth + 1);
        for (size_t i = 0; i < expr->path.len; ++i) {
            const NixAstAttrName *attr = &expr->path.items[i];
            if (!base || attr->dynamic) return NULL;
            base = follow_attr(index, base, attr->name, depth + 1);
        }
        return base;
    }
    case NIX_AST_LET:
    case NIX_AST_WITH:
    case NIX_AST_ASSERT:
        return static_attrs(index, expr->body, depth + 1);
    default:
        return NULL;
    }
}

Node *nix_lsp_static_attrs(const NixLspIndex *index, Node *expression) {
    return static_attrs(index, expression, 0);
}

Node *nix_lsp_attrs_before(const NixLspIndex *index, const Node *selection, size_t count, bool reject_dynamic) {
    Node *attrs = nix_lsp_static_attrs(index, selection->e);
    for (size_t i = 0; attrs && i < count; ++i) {
        const NixAstAttrName *component = &selection->path.items[i];
        if (reject_dynamic && component->dynamic) return NULL;
        attrs = follow_attr(index, attrs, component->name, 0);
    }
    return attrs;
}

typedef struct DefinitionSearch {
    const NixLspIndex *index;
    int offset;
    NixOccurrences matches;
} DefinitionSearch;

static void record_definition(NixOccurrences *matches, int start, int end) {
    array_push(matches, ((NixOccurrence){start, end, true}));
}

static bool search_definitions(Node *node, void *context) {
    DefinitionSearch *search = context;
    if (search->matches.len) return false;
    if (node->kind != NIX_AST_SELECT && node->kind != NIX_AST_HAS_ATTR) return true;

    for (size_t i = 0; i < node->path.len; ++i) {
        const NixAstAttrName *component = &node->path.items[i];
        if (component->dynamic || search->offset < component->start || search->offset > component->end) continue;
        const Node *attrs = nix_lsp_attrs_before(search->index, node, i, false);
        if (!attrs) continue;
        for (size_t j = 0; j < attrs->attrs.len; ++j) {
            const NixAstAttrDef *attr = &attrs->attrs.items[j];
            if (sv_eq(attr->name, component->name))
                record_definition(&search->matches, attr->name_start, attr->name_end);
        }
    }
    return true;
}

NixOccurrences nix_lsp_definition(const NixLspIndex *index, Node *root, int offset) {
    DefinitionSearch search = {.index = index, .offset = offset};
    const Node *var = nix_lsp_var_at(root, offset);
    const Use *use = var ? nix_lsp_use_of(index, var) : NULL;
    if (!use) {
        nix_lsp_walk(root, search_definitions, &search);
        return search.matches;
    }
    if (use->def && use->def->kind != NIX_DEF_BUILTIN) {
        record_definition(&search.matches, use->def->name_start, use->def->name_end);
        return search.matches;
    }
    if (use->dynamic) {
        for (const Scope *scope = use->scope; scope; scope = scope->up) {
            if (scope->kind != NIX_SCOPE_WITH) continue;
            const Node *with = scope->node;
            const Node *attrs = with->kids.len ? nix_lsp_static_attrs(index, with->kids.items[0]) : NULL;
            if (!attrs) continue;
            for (size_t i = 0; i < attrs->attrs.len; ++i) {
                const NixAstAttrDef *attr = &attrs->attrs.items[i];
                if (sv_eq(attr->name, var->name)) {
                    record_definition(&search.matches, attr->name_start, attr->name_end);
                    return search.matches;
                }
            }
        }
    }
    return search.matches;
}
