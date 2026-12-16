#include "cpp_lsp_lookup.h"

#include "base/fs.h"
#include "base/mem.h"
#include "base/umap.h"
#include "cpp_ast_lex.h"
#include "cpp_lsp_header.h"
#include "cpp_lsp_vocab.h"

bool cpp_index_is_header(StrView file_name) {
    return sv_ends_with(file_name, SV_LIT(".h")) || sv_ends_with(file_name, SV_LIT(".hpp")) ||
           sv_ends_with(file_name, SV_LIT(".hh")) || sv_ends_with(file_name, SV_LIT(".hxx")) ||
           sv_ends_with(file_name, SV_LIT(".inl")) ||
           (file_name.len && sv_find_char(file_name, '.', 0) == SV_NPOS);
}

int cpp_index_append_symbol(CppIndexData *index, CppSymbol symbol) {
    CppSymbols *symbols = &index->symbols;
    CppScope *scope = &index->scopes.items[symbol.scope];
    if (!symbol.qualified.len) {
        str_free(&symbol.qualified);
        symbol.qualified = cpp_ast_qualified_name(str_view(&scope->qualified), str_view(&symbol.name));
    }
    const int id = (int)symbols->len;
    array_push(symbols, symbol);
    cpp_index_append_scope_id(&scope->lists.symbols, id);
    return id;
}

static void free_symbols(CppSymbols *symbols) {
    for (size_t i = 0; i < symbols->len; ++i) {
        CppSymbol *symbol = &symbols->items[i];
        str_free(&symbol->name);
        str_free(&symbol->qualified);
        str_free(&symbol->type_text);
        str_free(&symbol->type_base);
        str_free(&symbol->detail);
        str_free(&symbol->doc);
        str_free(&symbol->access);
        str_free(&symbol->file);
    }
    array_free(symbols);
}

void cpp_index_append_scope_id(CppScopeIds *ids, int id) {
    array_push(ids, id);
}

static void free_scope_lists(CppScopeLists *lists) {
    array_free(&lists->symbols);
    array_free(&lists->children);
    array_free(&lists->transparent_children);
    array_free(&lists->bases);
    strlist_free(&lists->using_directives);
    strlist_free(&lists->unresolved_bases);
}

int cpp_index_append_scope(CppIndexData *index, CppScopeKind kind, int parent, StrView name,
                           CppPos start, CppPos end, bool has_node, bool lambda) {
    CppScopes *scopes = &index->scopes;
    StrView prefix = parent < 0 ? (StrView){0} : str_view(&scopes->items[parent].qualified);
    const CppScope scope = {
        .kind = kind, .parent = parent, .lexical_parent = -1,
        .name = str_from(name), .qualified = name.len ? cpp_ast_qualified_name(prefix, name) : str_from(prefix),
        .start = start, .end = end, .has_node = has_node, .lambda = lambda,
    };
    const int id = (int)scopes->len;
    array_push(scopes, scope);
    if (parent >= 0) cpp_index_append_scope_id(&scopes->items[parent].lists.children, id);
    return id;
}

static void free_scopes(CppScopes *scopes) {
    for (size_t i = 0; i < scopes->len; ++i) {
        CppScope *scope = &scopes->items[i];
        free_scope_lists(&scope->lists);
        str_free(&scope->name);
        str_free(&scope->qualified);
    }
    array_free(scopes);
}

int cpp_index_find_namespace(const CppIndexData *index, int parent, StrView name) {
    const CppScopes *scopes = &index->scopes;
    if (!name.len) return -1;
    const CppScopeIds *children = &scopes->items[parent].lists.children;
    for (size_t i = 0; i < children->len; ++i) {
        const int id = children->items[i];
        const CppScope *scope = &scopes->items[id];
        if (scope->kind == CPP_SCOPE_NAMESPACE && sv_eq(str_view(&scope->name), name)) return id;
    }
    return -1;
}

typedef struct CppIndexSymbolView {
    StrView name, type_base;
    int scope, child_scope;
    bool type, alias;
    StrView type_text;
    bool class_or_struct, constructor_or_method;
    StrView qualified;
    int kind;
    bool definition;
    CppPos pos;
    bool constructor, function_or_method, external, templated, has_node;
    bool union_type, template_parameter;
} CppIndexSymbolView;

static CppIndexSymbolView symbol_view(const CppIndexData *index, int id) {
    const CppSymbol *symbol = &index->symbols.items[id];
    const CppSymbolKind kind = symbol->kind;
    return (CppIndexSymbolView){
        .name = str_view(&symbol->name),
        .type_base = str_view(&symbol->type_base),
        .scope = symbol->scope, .child_scope = symbol->child_scope,
        .type = kind == CPP_SYMBOL_Class || kind == CPP_SYMBOL_Struct || kind == CPP_SYMBOL_Union ||
                kind == CPP_SYMBOL_Enum || kind == CPP_SYMBOL_Typedef || kind == CPP_SYMBOL_TemplateParam,
        .alias = kind == CPP_SYMBOL_Typedef, .type_text = str_view(&symbol->type_text),
        .class_or_struct = kind == CPP_SYMBOL_Class || kind == CPP_SYMBOL_Struct,
        .constructor_or_method = kind == CPP_SYMBOL_Constructor || kind == CPP_SYMBOL_Method,
        .qualified = str_view(&symbol->qualified), .kind = (int)kind,
        .definition = symbol->is_definition, .pos = symbol->pos,
        .constructor = kind == CPP_SYMBOL_Constructor,
        .function_or_method = kind == CPP_SYMBOL_Function || kind == CPP_SYMBOL_Method,
        .external = symbol->external, .templated = symbol->is_template || symbol->node_templated,
        .has_node = symbol->node != NULL, .union_type = kind == CPP_SYMBOL_Union,
        .template_parameter = kind == CPP_SYMBOL_TemplateParam,
    };
}

static bool valid_scope(const CppIndexData *index, int scope) {
    return scope >= 0 && (size_t)scope < index->scopes.len;
}

int cpp_index_scope_at(const CppIndexData *index, const CppPos *position) {
    // Scopes are created outermost first, so the last containing scope wins.
    for (size_t i = index->scopes.len; i > 0; i--) {
        const CppScope *scope = &index->scopes.items[i - 1];
        if (scope->has_node && !cpp_lex_pos_less(*position, scope->start) && !cpp_lex_pos_less(scope->end, *position)) {
            return (int)(i - 1);
        }
    }
    return 0;
}

static int local_symbol(const CppIndexData *index, const CppScope *scope, StrView name,
                        bool types_only) {
    for (size_t i = 0; i < scope->lists.symbols.len; i++) {
        const int symbol = scope->lists.symbols.items[i];
        const CppIndexSymbolView found = symbol_view(index, symbol);
        if (sv_eq(found.name, name) && (!types_only || found.type)) return symbol;
    }
    return -1;
}

typedef struct BaseVisit {
    int scope;
    const struct BaseVisit *parent;
} BaseVisit;

static int member(const CppIndexData *index, int number, StrView name, const BaseVisit *parent) {
    if (!valid_scope(index, number)) return -1;
    for (const BaseVisit *visit = parent; visit; visit = visit->parent) {
        if (visit->scope == number) return -1;
    }
    const CppScope *scope = &index->scopes.items[number];
    const int local = local_symbol(index, scope, name, false);
    if (local >= 0) return local;
    const BaseVisit visit = {number, parent};
    for (size_t i = 0; i < scope->lists.bases.len; i++) {
        const int inherited = member(index, scope->lists.bases.items[i], name, &visit);
        if (inherited >= 0) return inherited;
    }
    return -1;
}

int cpp_index_lookup_member(const CppIndexData *index, int scope, StrView name) {
    return member(index, scope, name, NULL);
}

static StrView last_component(StrView path) {
    for (size_t i = path.len; i > 1; i--) {
        if (path.ptr[i - 1] == ':' && path.ptr[i - 2] == ':') return sv_make(path.ptr + i, path.len - i);
    }
    return path;
}

int cpp_index_lookup_name(const CppIndexData *index, int scope, StrView name, bool types_only) {
    if (!name.len) return -1;
    // The lexical chains follow the scope's ordinary parent chain.
    int starts[8] = {scope};
    size_t count = 1;
    for (size_t chain = 0; chain < count; chain++) {
        int current = starts[chain];
        for (int depth = 0; valid_scope(index, current) && depth < 200; depth++) {
            const CppScope *here = &index->scopes.items[current];
            if (here->lexical_parent >= 0 && count < sizeof starts / sizeof starts[0])
                starts[count++] = here->lexical_parent;
            int found;
            if (here->kind == CPP_SCOPE_CLASS) {
                found = cpp_index_lookup_member(index, current, name);
                if (found >= 0 && (!types_only || symbol_view(index, found).type)) return found;
            } else {
                found = local_symbol(index, here, name, types_only);
                if (found >= 0) return found;
            }
            for (size_t i = 0; i < here->lists.transparent_children.len; i++) {
                const CppScope *child = &index->scopes.items[here->lists.transparent_children.items[i]];
                found = local_symbol(index, child, name, types_only);
                if (found >= 0) return found;
            }
            for (size_t u = 0; u < here->lists.using_directives.len; u++) {
                const StrView last = last_component(str_view(&here->lists.using_directives.items[u]));
                for (size_t i = 0; i < index->scopes.len; i++) {
                    const CppScope *candidate = &index->scopes.items[i];
                    if (candidate->kind != CPP_SCOPE_NAMESPACE || !sv_eq(str_view(&candidate->name), last)) continue;
                    found = local_symbol(index, candidate, name, false);
                    if (found >= 0) return found;
                }
            }
            current = here->parent;
        }
    }
    return -1;
}

static StrView trim(StrView text) {
    size_t a = 0, b = text.len;
    while (a < b && (text.ptr[a] == ' ' || text.ptr[a] == '\t' || text.ptr[a] == '\r')) a++;
    while (b > a && (text.ptr[b - 1] == ' ' || text.ptr[b - 1] == '\t' || text.ptr[b - 1] == '\r')) b--;
    return sv_make(text.ptr ? text.ptr + a : NULL, b - a);
}

static int resolve_type(const CppIndexData *index, int scope, StrView name, int depth);

static int qualifier_scope(const CppIndexData *index, int symbol, int depth) {
    const CppIndexSymbolView found = symbol_view(index, symbol);
    if (found.child_scope >= 0 || !found.alias || !found.type_base.len) return found.child_scope;
    const int target = resolve_type(index, found.scope, found.type_base, depth + 1);
    if (target < 0 || target == symbol) return -1;
    return symbol_view(index, target).child_scope;
}

int cpp_index_qualifier_scope(const CppIndexData *index, int symbol) { return qualifier_scope(index, symbol, 0); }

static StrView qualified_component(StrView text, size_t *cursor) {
    const size_t separator = sv_find(text, SV_LIT("::"), *cursor);
    const size_t end = separator == SV_NPOS ? text.len : separator;
    StrView part = sv_sub(text, *cursor, end - *cursor);
    *cursor = separator == SV_NPOS ? SV_NPOS : separator + 2;
    const size_t angle = sv_find_char(part, '<', 0);
    if (angle != SV_NPOS) part.len = angle;
    return trim(part);
}

int cpp_index_resolve_qualified(const CppIndexData *index, int scope, StrView qualified) {
    size_t cursor = 0;
    StrView part = qualified_component(qualified, &cursor);
    if (!part.len && cursor != SV_NPOS) part = qualified_component(qualified, &cursor);
    int symbol = cpp_index_lookup_name(index, scope, part, false);
    while (symbol >= 0 && cursor != SV_NPOS) {
        const int child = cpp_index_qualifier_scope(index, symbol);
        if (child < 0) return -1;
        part = qualified_component(qualified, &cursor);
        symbol = cpp_index_lookup_member(index, child, part);
    }
    return symbol;
}

int cpp_index_resolve_member_type(const CppIndexData *index, int scope, StrView type, StrView name,
                                  int *owner_type) {
    const int symbol = cpp_index_resolve_type(index, scope, type);
    if (symbol < 0) return -1;
    const int child = symbol_view(index, symbol).child_scope;
    if (child < 0) return -1;
    if (owner_type) *owner_type = symbol;
    return cpp_index_lookup_member(index, child, name);
}

static StrView deduce_auto(const CppIndexData *index, CppAstExprAccess access, CppIndexReadType read_type,
                             const void *initializer, int scope) {
    if (!initializer) return (StrView){0};
    const CppAstExprView init = access.read(initializer);
    if (!init.child_count) return (StrView){0};
    const void *first = access.child(initializer, 0);
    if (init.kind == CPP_NODE_Call) {
        if (first) {
            const CppAstExprView callee = access.read(first);
            if (callee.kind == CPP_NODE_Id) {
                const int symbol = cpp_index_lookup_id(index, scope, callee.name, callee.value);
                const StrView resolved = cpp_index_symbol_type(index, symbol);
                return resolved.len ? resolved : callee.value;
            }
        }
        return cpp_index_expression_type(index, access, initializer, scope);
    }
    if (init.kind == CPP_NODE_New || init.kind == CPP_NODE_Cast) {
        const CppAstTypeView type = read_type(first);
        return cpp_ast_type_base(type.base, type.spelling);
    }
    return (StrView){0};
}

void cpp_index_record_type_use(CppIndexData *index, int scope, CppAstTypeView type,
                               CppPos pos, bool extra_occurrence) {
    const StrView base = cpp_ast_type_base(type.base, type.spelling);
    if (!base.len || cpp_ast_fundamental_spelling(base)) return;
    const StrView name = last_component(base);
    const int id = cpp_index_lookup_name(index, scope, name, false);
    if (id >= 0) index->symbols.items[id].reads++;
    if (extra_occurrence) cpp_index_append_occurrence(index, name, pos, pos, id,
                                                      -1, scope, false, false, false, false);
}

int cpp_index_lookup_id(const CppIndexData *index, int scope, StrView name, StrView spelling) {
    if (sv_find(spelling, SV_LIT("::"), 0) != SV_NPOS) {
        const int found = cpp_index_resolve_qualified(index, scope, spelling);
        if (found >= 0) return found;
    }
    return cpp_index_lookup_name(index, scope, last_component(spelling.len ? spelling : name), false);
}

StrView cpp_index_symbol_type(const CppIndexData *index, int symbol) {
    if (symbol < 0) return (StrView){0};
    const CppIndexSymbolView target = symbol_view(index, symbol);
    if (target.class_or_struct || target.union_type) {
        return target.qualified.len ? target.qualified : target.name;
    }
    if (!target.type_base.len || sv_eq_cstr(target.type_base, "auto")) return (StrView){0};
    const int type = cpp_index_resolve_type(index, target.scope, target.type_base);
    if (type < 0 || type == symbol) return target.type_base;
    const CppIndexSymbolView found = symbol_view(index, type);
    return found.template_parameter || !found.qualified.len ? target.type_base : found.qualified;
}

int cpp_index_expression_member(const CppIndexData *index, CppAstExprAccess access, const void *node, int scope,
                                 int *owner_type) {
    if (!node) return -1;
    const CppAstExprView expression = access.read(node);
    if (!expression.child_count) return -1;
    const StrView type = cpp_index_expression_type(index, access, access.child(node, 0), scope);
    return cpp_index_resolve_member_type(index, scope, type, expression.name, owner_type);
}

StrView cpp_index_expression_type(const CppIndexData *index, CppAstExprAccess access, const void *node, int scope) {
    if (!node) return (StrView){0};
    const CppAstExprView expression = access.read(node);
    switch (expression.kind) {
        case CPP_NODE_Id:
            return cpp_index_symbol_type(index, cpp_index_lookup_id(index, scope, expression.name, expression.value));
        case CPP_NODE_This:
            for (int current = scope; valid_scope(index, current);) {
                const CppScope *enclosing = &index->scopes.items[current];
                if (enclosing->kind == CPP_SCOPE_CLASS) return str_view(&enclosing->name);
                current = enclosing->parent;
            }
            break;
        case CPP_NODE_Member:
            return cpp_index_symbol_type(index, cpp_index_expression_member(index, access, node, scope, NULL));
        case CPP_NODE_Paren:
        case CPP_NODE_Unary:
            if (expression.child_count) return cpp_index_expression_type(index, access, access.child(node, 0), scope);
            break;
        case CPP_NODE_Call: {
            const void *callee = expression.child_count ? access.child(node, 0) : NULL;
            if (!callee) break;
            const CppAstExprView called = access.read(callee);
            if (called.kind == CPP_NODE_Id || called.kind == CPP_NODE_Member) {
                return cpp_index_expression_type(index, access, callee, scope);
            }
            break;
        }
        default:
            break;
    }
    return (StrView){0};
}

static int lookup_type(const CppIndexData *index, int scope, StrView name, int recursion) {
    if (sv_find(name, SV_LIT("::"), 0) != SV_NPOS) {
        StrList parts = {0};
        Str current = {0};
        int depth = 0;
        for (size_t i = 0; i < name.len; i++) {
            const char ch = name.ptr[i];
            if (ch == '<') depth++;
            if (ch == '>') depth--;
            if (!depth && ch == ':' && i + 1 < name.len && name.ptr[i + 1] == ':') {
                strlist_push(&parts, trim(str_view(&current)));
                str_clear(&current);
                i++;
            } else if (!depth && ch != '>') {
                str_push(&current, ch);
            }
        }
        strlist_push(&parts, trim(str_view(&current)));
        str_free(&current);
        const size_t start = parts.items[0].len ? 0 : 1;
        int symbol = -1;
        if (parts.len - start >= 2) {
            symbol = cpp_index_lookup_name(index, scope, str_view(&parts.items[start]), false);
            for (size_t i = start + 1; symbol >= 0 && i < parts.len; i++) {
                const int child = qualifier_scope(index, symbol, recursion);
                symbol = child < 0 ? -1 : cpp_index_lookup_member(index, child, str_view(&parts.items[i]));
            }
        }
        strlist_free(&parts);
        if (symbol >= 0) return symbol;
    }
    return cpp_index_lookup_name(index, scope, last_component(name), true);
}

int cpp_index_lookup_type(const CppIndexData *index, int scope, StrView name) {
    return name.len ? lookup_type(index, scope, name, 0) : -1;
}

static Str without_templates(StrView name) {
    int depth = 0;
    Str base = {0};
    if (sv_find_char(name, '<', 0) == SV_NPOS) return str_from(name);
    for (size_t i = 0; i < name.len; i++) {
        const char ch = name.ptr[i];
        if (ch == '<')
            depth++;
        else if (ch == '>') {
            if (depth) depth--;
        } else if (!depth) {
            str_push(&base, ch);
        }
    }
    return base;
}

static int resolve_type(const CppIndexData *index, int scope, StrView name, int depth) {
    if (!name.len || depth >= 200) return -1;
    Str base = without_templates(name);
    int symbol = base.len ? lookup_type(index, scope, str_view(&base), depth) : -1;
    str_free(&base);
    for (int aliases = 0; symbol >= 0 && aliases < 16; aliases++) {
        const CppIndexSymbolView found = symbol_view(index, symbol);
        if (!found.alias || !found.type_base.len) break;
        base = without_templates(found.type_base);
        const int next = lookup_type(index, found.scope, str_view(&base), depth);
        str_free(&base);
        if (next < 0 || next == symbol) break;
        symbol = next;
    }
    return symbol;
}

int cpp_index_resolve_type(const CppIndexData *index, int scope, StrView name) {
    return resolve_type(index, scope, name, 0);
}

int cpp_index_call_diagnostic_target(const CppIndexData *index, CppPos pos, StrView name) {
    const int scope = cpp_index_scope_at(index, &pos);
    const int id = cpp_index_lookup_name(index, scope, name, false);
    if (id < 0) return -1;
    const CppIndexSymbolView symbol = symbol_view(index, id);
    return symbol.function_or_method && !symbol.external && !symbol.templated && symbol.has_node ? id : -1;
}

int cpp_index_initializer_scope(const CppIndexData *index, CppPos pos) {
    const int id = cpp_index_symbol_at(index, pos);
    if (id < 0) return -1;
    const CppIndexSymbolView symbol = symbol_view(index, id);
    if (!symbol.constructor || !valid_scope(index, symbol.scope)) return -1;
    return index->scopes.items[symbol.scope].kind == CPP_SCOPE_CLASS ? symbol.scope : -1;
}

int cpp_index_symbol_at(const CppIndexData *index, CppPos pos) {
    for (size_t i = 0; i < index->symbols.len; i++) {
        const CppPos start = symbol_view(index, (int)i).pos;
        if (start.line == pos.line && start.col == pos.col) return (int)i;
    }
    return -1;
}

int cpp_index_definition_target(const CppIndexData *index, int symbol) {
    if (symbol < 0 || (size_t)symbol >= index->symbols.len) return -1;
    const CppIndexSymbolView source = symbol_view(index, symbol);
    if (source.definition) return symbol;
    const StrView component = last_component(source.qualified);
    for (size_t i = 0; i < index->symbols.len; i++) {
        const CppIndexSymbolView candidate = symbol_view(index, (int)i);
        if (!candidate.definition || candidate.kind != source.kind || !sv_eq(candidate.name, source.name)) continue;
        if (source.qualified.len && candidate.qualified.len && !sv_eq(last_component(candidate.qualified), component)) {
            continue;
        }
        return (int)i;
    }
    return symbol;
}

int cpp_index_completion_owner(const CppIndexData *index, int scope, StrView qualified) {
    const int owner = cpp_index_lookup_name(index, scope, last_component(qualified), false);
    return owner < 0 ? -1 : symbol_view(index, owner).child_scope;
}

int cpp_index_constructor(const CppIndexData *index, int type_id) {
    for (int guard = 0; guard < 8 && type_id >= 0; guard++) {
        const CppIndexSymbolView type = symbol_view(index, type_id);
        if (type.alias) {
            const StrView name = type.type_base.len ? type.type_base : type.type_text;
            const int next = cpp_index_lookup_type(index, type.scope, name);
            if (next == type_id) return -1;
            type_id = next;
            continue;
        }
        if (!type.class_or_struct || type.child_scope < 0) return -1;
        const int constructor = cpp_index_lookup_member(index, type.child_scope, type.name);
        if (constructor < 0) return -1;
        return symbol_view(index, constructor).constructor_or_method ? constructor : -1;
    }
    return -1;
}

void cpp_index_completion_ids(const CppIndexData *index, int scope, StrView prefix,
                              bool unqualified, CppIndexCompletionIds *out) {
    CppIndexCompletionIds pending = {0};
    IntMap visited;
    StrMap offered;
    intmap_init(&visited, sizeof(bool));
    strmap_init(&offered, sizeof(bool));
    for (int guard = 0; guard < 100 && valid_scope(index, scope); guard++) {
        const CppScope *enclosing = &index->scopes.items[scope];
        intmap_clear(&visited);
        array_push(&pending, scope);
        while (pending.len) {
            const int current = pending.items[--pending.len];
            if (!valid_scope(index, current)) continue;
            bool first_visit;
            intmap_put(&visited, (uint64_t)current, &first_visit);
            if (!first_visit) continue;
            const CppScope *here = &index->scopes.items[current];
            for (size_t i = 0; i < here->lists.symbols.len; i++) {
                const int id = here->lists.symbols.items[i];
                const StrView name = symbol_view(index, id).name;
                if (!name.len || !sv_starts_with(name, prefix)) continue;
                if (unqualified) {
                    bool first_name;
                    strmap_put(&offered, name, &first_name);
                    if (!first_name) continue;
                }
                array_push(out, id);
            }
            for (size_t i = 0; i < here->lists.bases.len; i++) array_push(&pending, here->lists.bases.items[i]);
        }
        if (!unqualified) break;
        scope = enclosing->parent;
    }
    strmap_free(&offered);
    intmap_free(&visited);
    array_free(&pending);
}

Str cpp_index_guess_members(const CppIndexData *index, StrView name, int method_kind, int field_kind,
                            bool hover, CppIndexCompletionIds *out) {
    StrMap owners;
    strmap_init(&owners, sizeof(bool));
    for (size_t i = 0; i < index->symbols.len; i++) {
        const CppIndexSymbolView entry = symbol_view(index, (int)i);
        if (entry.kind != method_kind && (!hover || entry.kind != field_kind)) continue;
        if (!sv_eq(entry.name, name)) continue;
        array_push(out, (int)i);
        const StrView component = last_component(entry.qualified);
        const StrView owner = component.len == entry.qualified.len
                                  ? entry.qualified
                                  : sv_sub(entry.qualified, 0, entry.qualified.len - component.len - 2);
        strmap_put(&owners, owner, NULL);
    }

    Str note = {0};
    const size_t count = strmap_len(&owners);
    if (count == 1) {
        str_append_cstr(&note, "(object type unknown here; assuming ");
        str_append(&note, strmap_key_at(&owners, 0));
    } else if (count > 1) {
        str_append_cstr(&note, "(object type unknown here; `");
        str_append(&note, name);
        if (hover) {
            str_append_cstr(&note, "` is a member of: ");
            for (size_t i = 0; i < count && i < 6; i++) {
                if (i) str_append_cstr(&note, ", ");
                str_append(&note, strmap_key_at(&owners, i));
            }
            if (count > 6) str_append_cstr(&note, ", ...");
        } else {
            str_appendf(&note, "` is a member of %zu classes", count);
        }
    }
    if (count) str_push(&note, ')');
    strmap_free(&owners);
    return note;
}

static int min_distance(int a, int b) {
    return a < b ? a : b;
}

static int name_distance(StrView a, StrView b, int cap) {
    const size_t delta = a.len > b.len ? a.len - b.len : b.len - a.len;
    if (delta > (size_t)cap) return cap + 1;
    const size_t cols = b.len + 1;
    int stack[128];
    int *rows = cols <= 64 ? stack : xmalloc(xmul(cols, 2 * sizeof *rows));
    int *previous = rows, *current = rows + cols;
    for (size_t j = 0; j <= b.len; j++) previous[j] = (int)j;

    int distance = cap + 1;
    for (size_t i = 1; i <= a.len; i++) {
        current[0] = (int)i;
        int best = current[0];
        for (size_t j = 1; j <= b.len; j++) {
            const int cost = a.ptr[i - 1] != b.ptr[j - 1];
            current[j] = min_distance(min_distance(previous[j] + 1, current[j - 1] + 1), previous[j - 1] + cost);
            best = min_distance(best, current[j]);
        }
        if (best > cap) goto done;
        int *swap = previous;
        previous = current;
        current = swap;
    }
    distance = previous[b.len];
done:
    if (rows != stack) free(rows);
    return distance;
}

StrView cpp_index_nearest_name(const CppIndexData *index, int scope, StrView name) {
    const bool all = scope < 0;
    const CppScope *local = all ? NULL : &index->scopes.items[scope];
    const size_t count = all ? index->symbols.len : local->lists.symbols.len;
    StrView best = {0};
    int best_distance = 3;
    for (size_t i = 0; i < count && best_distance > 0; i++) {
        const int id = all ? (int)i : local->lists.symbols.items[i];
        const StrView candidate = symbol_view(index, id).name;
        if (!candidate.len || (all && sv_eq(candidate, name))) continue;
        const int distance = name_distance(name, candidate, best_distance);
        if (distance < best_distance) {
            best_distance = distance;
            best = candidate;
        }
    }
    return best;
}

void cpp_index_append_occurrence(CppIndexData *index, StrView name, CppPos start, CppPos end,
                                 int symbol, int owner, int scope, bool write, bool declaration,
                                 bool member, bool also_reads) {
    if (!name.len) return;
    const CppOccurrence entry = {
        .pos = start, .length = cpp_lsp_occurrence_length(name, start, end), .name = str_from(name),
        .symbol = symbol, .owner_type = owner, .scope = scope,
        .is_write = write, .is_declaration = declaration, .is_member = member,
    };
    array_push(&index->occurrences, entry);
    if (symbol >= 0 && !declaration) {
        CppSymbol *target = &index->symbols.items[symbol];
        if (write) target->writes++;
        // Read-modify-write expressions such as n++ also use the old value.
        if (!write || also_reads) target->reads++;
    }
}

static CppSymbol source_symbol(int scope, CppIndexDecl decl, CppSymbolKind kind) {
    return (CppSymbol){
        .name = str_from(decl.name), .kind = kind, .node = decl.node,
        .pos = decl.name_start, .end = decl.name_end, .range_start = decl.start, .range_end = decl.end,
        .node_templated = decl.templated, .scope = scope, .child_scope = -1,
    };
}

static int append_source_declaration(CppIndexData *index, CppIndexDecl decl, CppSymbol symbol) {
    const int id = cpp_index_append_symbol(index, symbol);
    cpp_index_append_occurrence(index, decl.name, decl.name_start, decl.name_end, id,
                                -1, 0, false, true, false, false);
    return id;
}

int cpp_index_enter_namespace(CppIndexData *index, int scope, CppIndexDecl decl, bool transparent) {
    const int existing = cpp_index_find_namespace(index, scope, decl.name);
    if (existing >= 0) {
        index->scopes.items[existing].end = decl.end;
        return existing;
    }
    const int inner = cpp_index_append_scope(index, CPP_SCOPE_NAMESPACE, scope, decl.name,
                                            decl.start, decl.end, true, false);
    if (transparent) cpp_index_append_scope_id(&index->scopes.items[scope].lists.transparent_children, inner);
    CppSymbol symbol = source_symbol(scope, decl, CPP_SYMBOL_Namespace);
    symbol.child_scope = inner;
    symbol.detail = str_from_cstr("namespace ");
    str_append(&symbol.detail, decl.name);
    append_source_declaration(index, decl, symbol);
    return inner;
}

int cpp_index_enter_enum(CppIndexData *index, int scope, CppIndexDecl decl, StrView spelling,
                         StrView doc, bool definition) {
    CppSymbol symbol = source_symbol(scope, decl, CPP_SYMBOL_Enum);
    symbol.is_definition = definition;
    symbol.doc = str_from(doc);
    symbol.detail = str_from(spelling);
    if (decl.name.len) {
        str_push(&symbol.detail, ' ');
        str_append(&symbol.detail, decl.name);
    }
    const int id = append_source_declaration(index, decl, symbol);
    // Scoped enumerators belong to the enum. Unscoped ones share the parent scope.
    if (!sv_eq_cstr(spelling, "enum class")) return scope;
    const int inner = cpp_index_append_scope(index, CPP_SCOPE_ENUM, scope, decl.name,
                                            decl.start, decl.end, true, false);
    index->symbols.items[id].child_scope = inner;
    return inner;
}

void cpp_index_add_enumerator(CppIndexData *index, int scope, CppIndexDecl decl, StrView enum_name, StrView doc) {
    CppSymbol symbol = source_symbol(scope, decl, CPP_SYMBOL_Enumerator);
    symbol.type_base = str_from(enum_name);
    symbol.detail = cpp_ast_qualified_name(enum_name, decl.name);
    symbol.doc = str_from(doc);
    append_source_declaration(index, decl, symbol);
}

void cpp_index_add_template_param(CppIndexData *index, int scope, CppIndexDecl decl, bool type_parameter) {
    if (!decl.name.len) return;
    CppSymbol symbol = source_symbol(scope, decl, CPP_SYMBOL_TemplateParam);
    if (type_parameter) symbol.detail = str_from_cstr("typename ");
    str_append(&symbol.detail, decl.name);
    append_source_declaration(index, decl, symbol);
}

void cpp_index_add_label(CppIndexData *index, int scope, CppIndexDecl decl) {
    CppSymbol symbol = source_symbol(scope, decl, CPP_SYMBOL_Label);
    symbol.reads = 1;  // Labels may be referenced by a goto elsewhere.
    append_source_declaration(index, decl, symbol);
}

void cpp_index_add_parameter(CppIndexData *index, int scope, CppIndexDecl decl, CppAstTypeView type,
                             CppIndexParamKind kind) {
    if (!decl.name.len) return;
    CppSymbol symbol = source_symbol(scope, decl, kind == CPP_INDEX_CATCH_PARAM ? CPP_SYMBOL_Variable
                                                                               : CPP_SYMBOL_Parameter);
    symbol.type_text = cpp_ast_type_text(type);
    symbol.type_base = str_from(cpp_ast_type_base(type.base, type.spelling));
    symbol.detail = str_from(str_view(&symbol.type_text));
    str_push(&symbol.detail, ' ');
    str_append(&symbol.detail, decl.name);
    if (kind == CPP_INDEX_FUNCTION_PARAM) {
        symbol.ptr_depth = type.ptr_depth;
        symbol.is_ref = type.is_ref;
    }
    // An unused exception variable is idiomatic.
    if (kind == CPP_INDEX_CATCH_PARAM) symbol.reads = 1;
    append_source_declaration(index, decl, symbol);
}

void cpp_index_add_variable(CppIndexData *index, int scope, CppIndexVariable variable,
                            CppAstExprAccess access, CppIndexReadType read_type, const void *initializer) {
    const CppSymbolKind kind = index->scopes.items[scope].kind == CPP_SCOPE_CLASS
                                  ? CPP_SYMBOL_Field : CPP_SYMBOL_Variable;
    CppSymbol symbol = source_symbol(scope, variable.decl, kind);
    symbol.qualified = str_from(variable.qualified);
    symbol.type_text = cpp_ast_type_text(variable.type);
    StrView base = cpp_ast_type_base(variable.type.base, variable.type.spelling);
    // Only deduce types named explicitly by the initializer, such as Point(1, 2) or new Node.
    if (sv_eq_cstr(base, "auto")) {
        const StrView deduced = deduce_auto(index, access, read_type, initializer, scope);
        if (deduced.len) base = deduced;
    }
    symbol.type_base = str_from(base);
    symbol.ptr_depth = variable.type.ptr_depth;
    symbol.is_ref = variable.type.is_ref;
    symbol.is_static = variable.is_static;
    symbol.is_extern = variable.is_extern;
    symbol.is_constexpr = variable.is_constexpr;
    symbol.is_const = variable.is_const;
    symbol.access = str_from(variable.access);
    symbol.detail = str_from(str_view(&symbol.type_text));
    if (symbol.detail.len) str_push(&symbol.detail, ' ');
    str_append(&symbol.detail, variable.decl.name);
    symbol.doc = str_from(variable.doc);
    append_source_declaration(index, variable.decl, symbol);
}

int cpp_index_enter_class(CppIndexData *index, CppPendingBases *pending, int scope, CppIndexDecl decl,
                           StrView spelling, StrView doc, bool definition,
                           const CppIndexDecl *bases, size_t base_count) {
    const int inner = cpp_index_append_scope(index, CPP_SCOPE_CLASS, scope, decl.name,
                                           decl.start, decl.end, true, false);
    const CppSymbolKind kind = sv_eq_cstr(spelling, "struct") ? CPP_SYMBOL_Struct :
                              sv_eq_cstr(spelling, "union") ? CPP_SYMBOL_Union : CPP_SYMBOL_Class;
    CppSymbol symbol = source_symbol(scope, decl, kind);
    symbol.child_scope = inner;
    symbol.is_definition = definition;
    symbol.is_template = decl.templated;
    symbol.detail = str_from(spelling);
    str_push(&symbol.detail, ' ');
    str_append(&symbol.detail, decl.name);
    symbol.doc = str_from(doc);
    if (base_count) str_append_cstr(&symbol.detail, " : ");
    for (size_t i = 0; i < base_count; ++i) {
        if (i) str_append_cstr(&symbol.detail, ", ");
        str_append(&symbol.detail, bases[i].name);
    }
    append_source_declaration(index, decl, symbol);
    for (size_t i = 0; i < base_count; ++i) {
        const CppIndexDecl *base = &bases[i];
        cpp_index_queue_base(pending, inner, base->name);
        StrView base_spelling = base->name;
        const size_t angle = sv_find_char(base_spelling, '<', 0);
        if (angle != SV_NPOS) base_spelling.len = angle;
        const StrView name = last_component(base_spelling);
        const int resolved = cpp_index_lookup_name(index, scope, name, false);
        cpp_index_append_occurrence(index, name, base->name_start, base->name_end, resolved,
                                    -1, 0, false, false, false, false);
    }
    return inner;
}

static int function_owner(CppIndexData *index, int scope, StrView qualified, CppPos pos) {
    const StrView tail = last_component(qualified);
    if (tail.len == qualified.len) return scope;
    StrView qualifier = sv_sub(qualified, 0, qualified.len - tail.len - 2);
    const size_t angle = sv_find_char(qualifier, '<', 0);
    if (angle != SV_NPOS) qualifier.len = angle;
    const StrView name = last_component(qualifier);
    const int owner = cpp_index_lookup_name(index, scope, name, false);
    if (owner < 0 || index->symbols.items[owner].child_scope < 0) return scope;
    cpp_index_append_occurrence(index, name, pos, pos, owner, -1, 0, false, false, false, false);
    return index->symbols.items[owner].child_scope;
}

static CppSymbolKind function_kind(const CppScope *owner, StrView name) {
    if (owner->kind != CPP_SCOPE_CLASS) return CPP_SYMBOL_Function;
    if (sv_eq(str_view(&owner->name), name)) return CPP_SYMBOL_Constructor;
    return sv_starts_with(name, SV_LIT("~")) ? CPP_SYMBOL_Destructor : CPP_SYMBOL_Method;
}

int cpp_index_enter_function(CppIndexData *index, int scope, const CppIndexFunction *function) {
    const CppIndexDecl decl = function->decl;
    const int owner = function_owner(index, scope, function->qualified, decl.start);
    CppSymbol symbol = source_symbol(owner, decl, function_kind(&index->scopes.items[owner], decl.name));
    symbol.qualified = str_from(function->qualified);
    symbol.is_static = function->is_static;
    symbol.is_virtual = function->is_virtual;
    symbol.is_pure = function->is_pure;
    symbol.is_const = function->is_const;
    symbol.is_definition = function->is_definition;
    symbol.is_template = decl.templated;
    symbol.is_extern = function->is_extern;
    symbol.is_deleted = function->is_deleted;
    symbol.is_defaulted = function->is_defaulted;
    symbol.is_constexpr = function->is_constexpr;
    symbol.access = str_from(function->access);
    symbol.doc = str_from(function->doc);
    if (function->has_result) {
        symbol.type_text = cpp_ast_return_type_text(function->result, function->return_suffix);
        symbol.type_base = str_from(cpp_ast_type_base(function->result.base, function->result.spelling));
    }
    symbol.detail = str_from(str_view(&symbol.type_text));
    if (symbol.detail.len) str_push(&symbol.detail, ' ');
    str_append(&symbol.detail, decl.name);
    str_append(&symbol.detail, function->params);
    if (function->qualifiers.len) {
        str_push(&symbol.detail, ' ');
        str_append(&symbol.detail, function->qualifiers);
    }
    const int id = append_source_declaration(index, decl, symbol);
    const int inner = cpp_index_append_scope(index, CPP_SCOPE_FUNCTION, owner, (StrView){0},
                                            decl.start, decl.end, true, false);
    if (owner != scope) index->scopes.items[inner].lexical_parent = scope;
    index->symbols.items[id].child_scope = inner;
    return inner;
}

void cpp_index_record_member_initializer(CppIndexData *index, int owner_scope, CppIndexDecl decl) {
    const int member = index->scopes.items[owner_scope].kind == CPP_SCOPE_CLASS
                           ? cpp_index_lookup_member(index, owner_scope, decl.name) : -1;
    cpp_index_append_occurrence(index, decl.name, decl.name_start, decl.name_end, member,
                                -1, owner_scope, true, false, false, false);
}

void cpp_index_bind_simple_declaration(CppIndexData *index, int scope, CppIndexDecl decl,
                                       CppNodeKind kind, StrView spelling, StrView doc,
                                       CppAstTypeView type, CppPos type_pos) {
    if (kind == CPP_NODE_UsingDirective) {
        strlist_push(&index->scopes.items[scope].lists.using_directives, decl.name);
        const StrView name = last_component(decl.name);
        if (cpp_index_lookup_name(index, scope, name, false) < 0 && !sv_eq_cstr(decl.name, "std")) {
            index->has_unknown_using_directive = true;
        }
        cpp_index_append_occurrence(index, name, decl.name_start, decl.name_end,
                                    -1, -1, 0, false, false, false, false);
        return;
    }
    const bool type_alias = kind == CPP_NODE_UsingAlias || kind == CPP_NODE_Typedef;
    CppSymbol symbol = source_symbol(scope, decl, CPP_SYMBOL_Typedef);
    symbol.doc = str_from(doc);
    switch (kind) {
        case CPP_NODE_NamespaceAlias: {
            symbol.kind = CPP_SYMBOL_Namespace;
            symbol.detail = str_from_cstr("namespace ");
            str_append(&symbol.detail, decl.name);
            str_append_cstr(&symbol.detail, " = ");
            str_append(&symbol.detail, spelling);
            const int target = cpp_index_resolve_qualified(index, scope, spelling);
            if (target >= 0) symbol.child_scope = index->symbols.items[target].child_scope;
            break;
        }
        case CPP_NODE_UsingDecl: {
            symbol.detail = str_from_cstr("using ");
            str_append(&symbol.detail, spelling);
            const int target = cpp_index_lookup_name(index, scope, decl.name, false);
            if (target >= 0) {
                const CppSymbol *binding = &index->symbols.items[target];
                symbol.kind = binding->kind;
                symbol.type_base = str_from(str_view(&binding->type_base));
                symbol.child_scope = binding->child_scope;
            }
            break;
        }
        case CPP_NODE_Concept:
            symbol.kind = CPP_SYMBOL_Concept;
            symbol.detail = str_from_cstr("concept ");
            str_append(&symbol.detail, decl.name);
            break;
        default:
            symbol.type_text = cpp_ast_type_text(type);
            symbol.type_base = str_from(cpp_ast_type_base(type.base, type.spelling));
            symbol.detail = str_from_cstr(kind == CPP_NODE_Typedef ? "typedef " : "using ");
            str_append(&symbol.detail, str_view(&symbol.type_text));
            str_push(&symbol.detail, ' ');
            str_append(&symbol.detail, decl.name);
            break;
    }
    append_source_declaration(index, decl, symbol);
    if (type_alias) cpp_index_record_type_use(index, scope, type, type_pos, false);
}

static void free_occurrences(CppOccurrences *out) {
    for (size_t i = 0; i < out->len; i++) str_free(&out->items[i].name);
    array_free(out);
}

void cpp_index_free(CppIndexData *index) {
    free_occurrences(&index->occurrences);
    free_symbols(&index->symbols);
    free_scopes(&index->scopes);
    cpp_frontend_free(&index->frontend);
    *index = (CppIndexData){0};
}

static void occurrence_span(const void *context, size_t i, CppLspSpan *out) {
    const CppOccurrence *entry = &((const CppOccurrence *)context)[i];
    *out = (CppLspSpan){entry->pos, {entry->pos.line, entry->pos.col + entry->length}, true};
}

const CppOccurrence *cpp_index_occurrence_at(const CppOccurrences *occurrences, int line, int col) {
    const CppLspSpans spans = {occurrences->items, occurrences->len, occurrence_span};
    const size_t found = cpp_lsp_occurrence_at(spans, line, col);
    return found == SV_NPOS ? NULL : &occurrences->items[found];
}

void cpp_index_bind_forward_references(CppIndexData *index) {
    CppOccurrences *occurrences = &index->occurrences;
    for (size_t i = 0; i < occurrences->len; i++) {
        CppOccurrence *entry = &occurrences->items[i];
        if (entry->symbol >= 0 || entry->is_declaration || !entry->name.len) continue;
        const StrView name = str_view(&entry->name);
        int symbol;
        if (entry->is_member) {
            if (entry->owner_type < 0 || (size_t)entry->owner_type >= index->symbols.len) continue;
            const int scope = symbol_view(index, entry->owner_type).child_scope;
            symbol = cpp_index_lookup_member(index, scope, name);
        } else {
            symbol = cpp_index_lookup_name(index, entry->scope, name, false);
        }
        if (symbol >= 0) {
            entry->symbol = symbol;
            if (entry->is_write) index->symbols.items[symbol].writes++;
            else index->symbols.items[symbol].reads++;
        }
    }
}

int cpp_index_resolve_base_scope(const CppIndexData *index, int scope, StrView name) {
    const size_t angle = sv_find_char(name, '<', 0);
    if (angle != SV_NPOS) name.len = angle;
    int symbol = cpp_index_resolve_type(index, scope, name);
    if (symbol < 0) symbol = cpp_index_lookup_name(index, scope, last_component(name), false);
    return symbol < 0 ? -1 : symbol_view(index, symbol).child_scope;
}

typedef struct PendingHeader {
    Str path;
    int depth;
} PendingHeader;
typedef ARRAY(PendingHeader) PendingHeaders;

bool cpp_index_import_headers(void *context, size_t count, bool check_files, CppIndexReadInclude read,
                               CppIndexImportHeader import_header) {
    enum { max_files = 1500, max_depth = 12 };
    PendingHeaders queue = {0};
    bool unresolved = false;
    for (size_t i = 0; i < count; i++) {
        const CppIndexHeaderEntry entry = read(context, i);
        if (entry.resolved.len) {
            if (check_files) {
                const PendingHeader item = {str_from(entry.resolved), 1};
                array_push(&queue, item);
            }
        } else if (!check_files || !entry.angled || !cpp_lsp_vocab_find(cpp_lsp_header_vocab(), entry.spelling)) {
            unresolved = true;
        }
    }
    if (!check_files) return unresolved;

    StrMap visited;
    strmap_init(&visited, sizeof(bool));
    while (queue.len && strmap_len(&visited) < max_files) {
        PendingHeader item = queue.items[--queue.len];
        if (item.depth <= max_depth) {
            bool first;
            strmap_put(&visited, str_view(&item.path), &first);
            if (first) {
                CppIndexHeaderChildren children = {0};
                if (import_header(context, str_view(&item.path), &children)) {
                    for (size_t i = 0; i < children.count; i++) {
                        const PendingHeader child = {str_from(children.read(children.context, i)), item.depth + 1};
                        array_push(&queue, child);
                    }
                } else {
                    unresolved = true;
                }
            }
        }
        str_free(&item.path);
    }
    while (queue.len) str_free(&queue.items[--queue.len].path);
    array_free(&queue);
    strmap_free(&visited);
    return unresolved;
}

typedef struct HeaderCacheEntry {
    void *header;
    int64_t mtime;
    bool loaded;
} HeaderCacheEntry;

void cpp_index_header_cache_init(CppIndexHeaderCache *cache, void (*destroy)(void *header)) {
    strmap_init(&cache->entries, sizeof(HeaderCacheEntry));
    cache->destroy = destroy;
}

void cpp_index_header_cache_free(CppIndexHeaderCache *cache) {
    for (size_t i = 0; i < strmap_len(&cache->entries); i++) {
        HeaderCacheEntry *entry = strmap_value_at(&cache->entries, i);
        if (entry->header) cache->destroy(entry->header);
    }
    strmap_free(&cache->entries);
}

static void header_lines(StrList *lines, StrView text) {
    StrView rest = text, line;
    while (rest.len && sv_split_next(&rest, '\n', &line)) {
        if (sv_ends_with(line, SV_LIT("\r"))) line.len--;
        strlist_push(lines, line);
    }
    if (!lines->len) strlist_push(lines, (StrView){0});
}

const void *cpp_index_header_cache_load(CppIndexHeaderCache *cache, StrView path, void *context,
                                        CppIndexParseHeader parse) {
    int64_t mtime;
    if (!fs_mtime_ns(path.ptr, &mtime)) return NULL;
    HeaderCacheEntry *entry = strmap_put(&cache->entries, path, NULL);
    if (entry->loaded && entry->mtime == mtime) return entry->header;

    Str contents = {0};
    void *header = NULL;
    if (fs_read_file(path.ptr, &contents)) {
        StrList lines = {0};
        header_lines(&lines, str_view(&contents));
        header = parse(context, path, &lines);
        strlist_free(&lines);
    }
    str_free(&contents);
    if (entry->header) cache->destroy(entry->header);
    *entry = (HeaderCacheEntry){header, mtime, true};
    return header;
}

static int external_scope(const StrMap *scopes, StrView qualified) {
    const int *scope = strmap_get(scopes, qualified);
    return scope ? *scope : -1;
}

static void register_external_scope(StrMap *scopes, StrView qualified, int scope) {
    *(int *)strmap_put(scopes, qualified, NULL) = scope;
}

static StrView qualifier_of(StrView qualified, StrView name) {
    return name.len == qualified.len ? (StrView){0}
                                    : sv_sub(qualified, 0, qualified.len - name.len - 2);
}

// Header collection returns flat qualified names. Build intermediate namespaces
// as needed and share their scopes with later headers and source declarations.
static int ensure_external_scope(CppIndexData *index, StrMap *scopes, StrView qualified, StrView path) {
    if (!qualified.len) return 0;
    const int known = external_scope(scopes, qualified);
    if (known >= 0) return known;
    const StrView name = last_component(qualified);
    const int parent = ensure_external_scope(index, scopes, qualifier_of(qualified, name), path);
    int scope = cpp_index_find_namespace(index, parent, name);
    if (scope < 0) {
        scope = cpp_index_append_scope(index, CPP_SCOPE_NAMESPACE, parent, name,
                                       (CppPos){0}, (CppPos){0}, false, false);
        Str detail = str_from_cstr("namespace ");
        str_append(&detail, qualified);
        cpp_index_append_symbol(index, (CppSymbol){
            .name = str_from(name), .qualified = str_from(qualified), .kind = CPP_SYMBOL_Namespace,
            .detail = detail, .external = true, .file = str_from(path), .scope = parent, .child_scope = scope,
        });
    }
    register_external_scope(scopes, qualified, scope);
    return scope;
}

static void add_header_symbol(CppIndexData *index, StrMap *scopes, CppPendingBases *pending,
                              const CppHeaderSymbol *entry, StrView path) {
    const StrView qualified = str_view(&entry->qualified);
    const StrView name = str_view(&entry->name);
    const int parent = ensure_external_scope(index, scopes, qualifier_of(qualified, last_component(qualified)), path);
    const bool opens_scope = entry->kind == CPP_SYMBOL_Class || entry->kind == CPP_SYMBOL_Struct ||
                             entry->kind == CPP_SYMBOL_Union || entry->kind == CPP_SYMBOL_Enum;
    StrView alias = str_view(&entry->alias_target);
    if (sv_starts_with(alias, SV_LIT("::"))) alias = sv_sub(alias, 2, alias.len - 2);
    int child = alias.len ? ensure_external_scope(index, scopes, alias, path) : -1;
    // Forward declarations and definitions of the same header class share a scope.
    const int existing = opens_scope ? external_scope(scopes, qualified) : -1;
    if (existing >= 0) child = existing;
    const CppPos end = {entry->pos.line, entry->end_col};
    const int id = cpp_index_append_symbol(index, (CppSymbol){
        .name = str_from(name), .qualified = str_from(qualified), .kind = entry->kind,
        .pos = entry->pos, .end = end, .range_start = entry->pos, .range_end = end,
        .type_base = str_from(str_view(&entry->type_base)), .detail = str_from(str_view(&entry->detail)),
        .doc = str_from(str_view(&entry->doc)), .is_function_like_macro = entry->function_like_macro,
        .external = true, .file = str_from(path), .scope = parent, .child_scope = child,
    });
    if (!opens_scope) return;
    if (existing < 0) {
        child = cpp_index_append_scope(index, CPP_SCOPE_CLASS, parent, name, (CppPos){0}, (CppPos){0}, false, false);
        index->symbols.items[id].child_scope = child;
        register_external_scope(scopes, qualified, child);
    }
    for (size_t i = 0; i < entry->bases.len; ++i) {
        cpp_index_queue_base(pending, child, str_view(&entry->bases.items[i]));
    }
}

void cpp_index_add_header_symbols(CppIndexData *index, StrMap *external_scopes, CppPendingBases *pending,
                                  const CppLspHeader *header, StrView path) {
    for (size_t i = 0; i < header->symbols.len; ++i) {
        add_header_symbol(index, external_scopes, pending, &header->symbols.items[i], path);
    }
}

void cpp_index_add_macro_symbol(CppIndexData *index, StrView name, int line, StrView source_line,
                               bool function_like, const StrView *params, size_t param_count, CppLspTokens tokens) {
    const CppPos start = {line, cpp_lsp_macro_name_column(source_line, name)};
    const CppPos end = {line, start.col + (int)name.len};
    cpp_index_append_symbol(index, (CppSymbol){
        .name = str_from(name), .kind = CPP_SYMBOL_Macro, .pos = start, .end = end,
        .range_start = start, .range_end = end,
        .detail = cpp_lsp_macro_definition(name, function_like, params, param_count, tokens, 120),
        .is_function_like_macro = function_like, .child_scope = -1,
    });
}

void cpp_index_queue_base(CppPendingBases *pending, int scope, StrView name) {
    const CppPendingBase base = {str_from(name), scope};
    array_push(pending, base);
}

void cpp_index_apply_bases(CppIndexData *index, CppPendingBases *pending) {
    for (size_t i = 0; i < pending->len; i++) {
        const CppPendingBase *entry = &pending->items[i];
        CppScope *scope = &index->scopes.items[entry->scope];
        const StrView name = str_view(&entry->name);
        const int base = cpp_index_resolve_base_scope(index, scope->parent, name);
        if (base >= 0) cpp_index_append_scope_id(&scope->lists.bases, base);
        else strlist_push(&scope->lists.unresolved_bases, name);
    }
    cpp_index_free_pending_bases(pending);
}

void cpp_index_free_pending_bases(CppPendingBases *pending) {
    for (size_t i = 0; i < pending->len; i++) str_free(&pending->items[i].name);
    array_free(pending);
}

struct CppIndexVariable;
typedef struct CppIndexSourceWalk {
    CppIndexData *index;
    CppPendingBases *pending;
    CppAstExprAccess access;
    void *context;
    CppIndexDecl (*read_decl)(const void *node);
    CppIndexReadType read_type;
    CppIndexStatementList (*list)(const void *node, CppIndexStatementListKind kind);
    const void *(*item)(const void *items, size_t i);
    bool (*definition)(const void *node);
    void (*read_function)(const void *node, CppIndexFunction *out);
    void (*read_variable)(const void *node, struct CppIndexVariable *out);
    Str (*params)(void *context, const void *node);
    Str (*doc)(void *context, const void *node);
    bool read_write;
} CppIndexSourceWalk;

static void walk_declaration_body(CppIndexSourceWalk *walk, const void *node, int scope);
static void walk_expression(CppIndexSourceWalk *walk, const void *node, int scope, bool write);
static void walk_statement(CppIndexSourceWalk *walk, const void *node, int scope);
static void walk_declaration(CppIndexSourceWalk *walk, const void *node, int scope);
static void walk_statement_list(CppIndexSourceWalk *walk, const void *node, int scope,
                                CppIndexStatementListKind kind);
static void walk_lambda_body(CppIndexSourceWalk *walk, const void *node, int scope);
static void bind_declaration(CppIndexSourceWalk *walk, const void *node, int scope, CppAstExprView decl);

static void walk_expression_children(CppIndexSourceWalk *walk, const void *node, int scope,
                                     size_t first, size_t count, bool write) {
    for (size_t i = first; i < count; i++) {
        walk_expression(walk, walk->access.child(node, i), scope, write);
    }
}

static void record_expression_occurrence(CppIndexSourceWalk *walk, const void *node,
                                         StrView name, int scope, int symbol, bool write, bool member, int owner) {
    const CppIndexDecl decl = walk->read_decl(node);
    cpp_index_append_occurrence(walk->index, name, decl.name_start, decl.name_end,
                                symbol, owner, scope, write, false, member, walk->read_write);
}

static void mark_address_taken(CppIndexSourceWalk *walk, const void *node, int scope) {
    if (!node) return;
    const CppAstExprView expr = walk->access.read(node);
    if (expr.kind != CPP_NODE_Id) return;
    const int symbol = cpp_index_lookup_name(walk->index, scope, last_component(expr.value), false);
    if (symbol >= 0) walk->index->symbols.items[symbol].address_taken = true;
}

static void walk_expression(CppIndexSourceWalk *walk, const void *node, int scope, bool write) {
    if (!node) return;
    const CppAstExprView expr = walk->access.read(node);
    const void *first = expr.child_count ? walk->access.child(node, 0) : NULL;
    switch (expr.kind) {
        case CPP_NODE_Id: {
            const StrView last = last_component(expr.value);
            const bool qualified = sv_find(expr.value, SV_LIT("::"), 0) != SV_NPOS;
            const int symbol = qualified ? cpp_index_resolve_qualified(walk->index, scope, expr.value)
                                         : cpp_index_lookup_name(walk->index, scope, last, false);
            record_expression_occurrence(walk, node, expr.name.len ? expr.name : last, scope, symbol, write, qualified, -1);
            break;
        }
        case CPP_NODE_Member: {
            walk_expression(walk, first, scope, false);
            int owner = -1;
            const int member = cpp_index_expression_member(walk->index, walk->access, node, scope, &owner);
            record_expression_occurrence(walk, node, expr.name, scope, member, write, true, owner);
            break;
        }
        case CPP_NODE_Binary: {
            const bool compound = expr.name.len >= 2 && sv_ends_with(expr.name, SV_LIT("=")) &&
                                  !sv_eq_cstr(expr.name, "==") && !sv_eq_cstr(expr.name, "!=") &&
                                  !sv_eq_cstr(expr.name, "<=") && !sv_eq_cstr(expr.name, ">=");
            const bool saved = walk->read_write;
            walk->read_write = compound;
            walk_expression(walk, first, scope, compound || sv_eq_cstr(expr.name, "="));
            walk->read_write = saved;
            walk_expression_children(walk, node, scope, 1, expr.child_count, false);
            break;
        }
        case CPP_NODE_Unary: {
            const bool mutates = sv_eq_cstr(expr.name, "++") || sv_eq_cstr(expr.name, "--");
            const bool saved = walk->read_write;
            if (mutates) walk->read_write = true;
            walk_expression(walk, first, scope, !sv_eq_cstr(expr.name, "*") && (mutates || write));
            walk->read_write = saved;
            if (expr.child_count && sv_eq_cstr(expr.name, "&")) mark_address_taken(walk, first, scope);
            break;
        }
        case CPP_NODE_Call:
        case CPP_NODE_Subscript:
            walk_expression_children(walk, node, scope, 0, expr.child_count, false);
            break;
        case CPP_NODE_Lambda:
            for (size_t i = 0; i < expr.child_count; i++) {
                const void *capture = walk->access.child(node, i);
                if (capture && walk->access.read(capture).kind != CPP_NODE_Type) {
                    walk_expression(walk, capture, scope, false);
                }
            }
            walk_lambda_body(walk, node, scope);
            break;
        case CPP_NODE_Cast:
        case CPP_NODE_New:
        case CPP_NODE_SizeOf:
            for (size_t i = 0; i < expr.child_count; i++) {
                const void *kid = walk->access.child(node, i);
                if (!kid) continue;
                const CppAstExprView child = walk->access.read(kid);
                if (child.kind == CPP_NODE_Type) {
                    cpp_index_record_type_use(walk->index, scope, walk->read_type(kid), child.start, true);
                } else {
                    walk_expression(walk, kid, scope, false);
                }
            }
            break;
        case CPP_NODE_Type:
            cpp_index_record_type_use(walk->index, scope, walk->read_type(node), expr.start, false);
            break;
        case CPP_NODE_Paren:
            walk_expression_children(walk, node, scope, 0, expr.child_count, write);
            break;
        case CPP_NODE_Literal:
        case CPP_NODE_This:
        case CPP_NODE_Placeholder:
            break;
        default:
            walk_expression_children(walk, node, scope, 0, expr.child_count, false);
            walk_statement_list(walk, node, scope, CPP_INDEX_BODY);
            break;
    }
}

static void walk_statement_list(CppIndexSourceWalk *walk, const void *node, int scope,
                                CppIndexStatementListKind kind) {
    const CppIndexStatementList list = walk->list(node, kind);
    for (size_t i = 0; i < list.count; i++) {
        walk_statement(walk, walk->item(list.items, i), scope);
    }
}

static bool declaration_child(CppNodeKind kind) {
    return kind == CPP_NODE_Variable || kind == CPP_NODE_Field || kind == CPP_NODE_DeclStmt;
}

static int enter_block(CppIndexSourceWalk *walk, const void *node, int scope) {
    const CppIndexDecl decl = walk->read_decl(node);
    return cpp_index_append_scope(walk->index, CPP_SCOPE_BLOCK, scope, (StrView){0},
                                  decl.start, decl.end, true, false);
}

static void walk_statement(CppIndexSourceWalk *walk, const void *node, int scope) {
    if (!node) return;
    const CppAstExprView stmt = walk->access.read(node);
    switch (stmt.kind) {
        case CPP_NODE_Compound:
            walk_statement_list(walk, node, enter_block(walk, node, scope), CPP_INDEX_BODY);
            break;
        case CPP_NODE_DeclStmt:
            for (size_t i = 0; i < stmt.child_count; i++) {
                walk_declaration(walk, walk->access.child(node, i), scope);
            }
            break;
        case CPP_NODE_ExprStmt:
        case CPP_NODE_Case:
        case CPP_NODE_Default:
        case CPP_NODE_Return:
        case CPP_NODE_CoReturn:
            for (size_t i = 0; i < stmt.child_count; i++) {
                walk_expression(walk, walk->access.child(node, i), scope, false);
            }
            walk_statement_list(walk, node, scope, CPP_INDEX_BODY);
            break;
        case CPP_NODE_If:
        case CPP_NODE_While:
        case CPP_NODE_Switch:
        case CPP_NODE_DoWhile:
        case CPP_NODE_For:
        case CPP_NODE_RangeFor: {
            const bool loop = stmt.kind == CPP_NODE_For || stmt.kind == CPP_NODE_RangeFor;
            const int block = enter_block(walk, node, scope);
            for (size_t i = 0; i < stmt.child_count; i++) {
                const void *kid = walk->access.child(node, i);
                if (!kid) continue;
                const CppNodeKind kind = walk->access.read(kid).kind;
                if (loop && declaration_child(kind)) walk_declaration(walk, kid, block);
                else if (declaration_child(kind) || kind == CPP_NODE_ExprStmt) walk_statement(walk, kid, block);
                else walk_expression(walk, kid, block, false);
            }
            walk_statement_list(walk, node, block, CPP_INDEX_BODY);
            if (!loop) walk_statement_list(walk, node, block, CPP_INDEX_ELSE);
            break;
        }
        case CPP_NODE_Try:
            walk_statement_list(walk, node, scope, CPP_INDEX_BODY);
            walk_statement_list(walk, node, scope, CPP_INDEX_HANDLERS);
            break;
        case CPP_NODE_Catch: {
            const int block = enter_block(walk, node, scope);
            for (size_t i = 0; i < stmt.child_count; i++) {
                const void *param = walk->access.child(node, i);
                if (param && walk->access.read(param).kind == CPP_NODE_Param) {
                    const CppAstExprView parameter = walk->access.read(param);
                    const void *type = parameter.child_count ? walk->access.child(param, 0) : NULL;
                    const CppAstTypeView spelling = walk->read_type(type);
                    cpp_index_add_parameter(walk->index, block, walk->read_decl(param), spelling, CPP_INDEX_CATCH_PARAM);
                    if (type) cpp_index_record_type_use(walk->index, block, spelling,
                                                        walk->access.read(type).start, false);
                }
            }
            walk_statement_list(walk, node, block, CPP_INDEX_BODY);
            break;
        }
        case CPP_NODE_Label:
            cpp_index_add_label(walk->index, scope, walk->read_decl(node));
            walk_statement_list(walk, node, scope, CPP_INDEX_BODY);
            break;
        case CPP_NODE_Goto: {
            const CppIndexDecl decl = walk->read_decl(node);
            const int target = cpp_index_lookup_name(walk->index, scope, decl.name, false);
            cpp_index_append_occurrence(walk->index, decl.name, decl.name_start, decl.name_end,
                                        target, -1, scope, false, false, false, false);
            break;
        }
        case CPP_NODE_Variable:
        case CPP_NODE_Field:
        case CPP_NODE_Class:
        case CPP_NODE_Enum:
        case CPP_NODE_Function:
        case CPP_NODE_Typedef:
        case CPP_NODE_UsingAlias:
        case CPP_NODE_UsingDecl:
        case CPP_NODE_UsingDirective:
        case CPP_NODE_StaticAssert:
        case CPP_NODE_Namespace:
            walk_declaration(walk, node, scope);
            break;
        case CPP_NODE_Break:
        case CPP_NODE_Continue:
        case CPP_NODE_Empty:
        case CPP_NODE_AsmStmt:
            break;
        default:
            walk_expression(walk, node, scope, false);
            break;
    }
}

static void walk_declaration(CppIndexSourceWalk *walk, const void *node, int scope) {
    if (!node) return;
    const CppAstExprView decl = walk->access.read(node);
    switch (decl.kind) {
        case CPP_NODE_Namespace:
        case CPP_NODE_LinkageSpec: {
            if (decl.kind == CPP_NODE_Namespace) {
                const bool transparent = !decl.name.len || sv_eq_cstr(decl.value, "inline");
                scope = cpp_index_enter_namespace(walk->index, scope, walk->read_decl(node), transparent);
            }
            walk_declaration_body(walk, node, scope);
            break;
        }
        case CPP_NODE_Friend:
        case CPP_NODE_DeclStmt:
            for (size_t i = 0; i < decl.child_count; i++) {
                walk_declaration(walk, walk->access.child(node, i), scope);
            }
            break;
        case CPP_NODE_StaticAssert:
            for (size_t i = 0; i < decl.child_count; i++) {
                walk_expression(walk, walk->access.child(node, i), scope, false);
            }
            break;
        case CPP_NODE_ModuleDecl:
            if (sv_eq_cstr(decl.value, "import")) walk->index->imports_module = true;
            break;
        case CPP_NODE_NamespaceAlias:
        case CPP_NODE_UsingDirective:
        case CPP_NODE_UsingDecl:
        case CPP_NODE_UsingAlias:
        case CPP_NODE_Typedef:
        case CPP_NODE_Class:
        case CPP_NODE_Enum:
        case CPP_NODE_Function:
        case CPP_NODE_Variable:
        case CPP_NODE_Field:
        case CPP_NODE_Concept:
            bind_declaration(walk, node, scope, decl);
            break;
        case CPP_NODE_Access:
        case CPP_NODE_Empty:
        case CPP_NODE_AsmStmt:
            break;
        default:
            walk_statement(walk, node, scope);
            break;
    }
}

static void walk_declaration_body(CppIndexSourceWalk *walk, const void *node, int scope) {
    if (!node) return;
    const CppIndexStatementList body = walk->list(node, CPP_INDEX_BODY);
    for (size_t i = 0; i < body.count; ++i) {
        walk_declaration(walk, walk->item(body.items, i), scope);
    }
}

static void walk_templates(CppIndexSourceWalk *walk, const void *node, int scope) {
    const CppIndexStatementList params = walk->list(node, CPP_INDEX_TEMPLATE_PARAMS);
    for (size_t i = 0; i < params.count; ++i) {
        const void *param = walk->item(params.items, i);
        if (!param) continue;
        const bool is_type = sv_eq_cstr(walk->access.read(param).value, "type");
        cpp_index_add_template_param(walk->index, scope, walk->read_decl(param), is_type);
    }
}

static void walk_class(CppIndexSourceWalk *walk,
                          const void *node, int scope, bool definition) {
    const CppIndexStatementList input = walk->list(node, CPP_INDEX_BASES);
    ARRAY(CppIndexDecl) bases = {0};
    for (size_t i = 0; i < input.count; ++i) {
        const void *base = walk->item(input.items, i);
        if (base) array_push(&bases, walk->read_decl(base));
    }
    Str doc = walk->doc(walk->context, node);
    const int inner = cpp_index_enter_class(walk->index, walk->pending, scope, walk->read_decl(node),
                                           walk->access.read(node).value, str_view(&doc), definition,
                                           bases.items, bases.len);
    str_free(&doc);
    array_free(&bases);
    walk_templates(walk, node, inner);
    if (definition) walk_declaration_body(walk, node, inner);
}

static void walk_initializer_expressions(CppIndexSourceWalk *walk, const void *node,
                                         size_t first, int scope) {
    const size_t count = walk->access.read(node).child_count;
    for (size_t i = first; i < count; ++i) {
        walk_expression(walk, walk->access.child(node, i), scope, false);
    }
}

static void walk_enum(CppIndexSourceWalk *walk, const void *node, int scope, bool definition) {
    const CppAstExprView view = walk->access.read(node);
    Str doc = walk->doc(walk->context, node);
    const int inner = cpp_index_enter_enum(walk->index, scope, walk->read_decl(node), view.value,
                                           str_view(&doc), definition);
    str_free(&doc);
    const CppIndexStatementList body = walk->list(node, CPP_INDEX_BODY);
    for (size_t i = 0; i < body.count; ++i) {
        const void *child = walk->item(body.items, i);
        if (!child || walk->access.read(child).kind != CPP_NODE_Enumerator) continue;
        doc = walk->doc(walk->context, child);
        cpp_index_add_enumerator(walk->index, inner, walk->read_decl(child), view.name, str_view(&doc));
        str_free(&doc);
        walk_initializer_expressions(walk, child, 0, scope);
    }
}

static void record_source_type(CppIndexSourceWalk *walk, const void *type, int scope) {
    if (!type) return;
    cpp_index_record_type_use(walk->index, scope, walk->read_type(type), walk->access.read(type).start, false);
}

static void walk_parameters(CppIndexSourceWalk *walk, const void *node, int scope, CppIndexParamKind kind) {
    const CppIndexStatementList params = walk->list(node, CPP_INDEX_PARAMS);
    for (size_t i = 0; i < params.count; ++i) {
        const void *param = walk->item(params.items, i);
        if (!param) continue;
        const CppAstExprView view = walk->access.read(param);
        const void *type = view.child_count ? walk->access.child(param, 0) : NULL;
        if (kind == CPP_INDEX_FUNCTION_PARAM) record_source_type(walk, type, scope);
        if (!view.name.len) continue;
        cpp_index_add_parameter(walk->index, scope, walk->read_decl(param), walk->read_type(type), kind);
        if (kind == CPP_INDEX_FUNCTION_PARAM) walk_initializer_expressions(walk, param, 1, scope);
    }
}

static void walk_function_body(CppIndexSourceWalk *walk, const void *node, int function_scope) {
    const int owner_scope = walk->index->scopes.items[function_scope].parent;
    walk_templates(walk, node, function_scope);
    walk_parameters(walk, node, function_scope, CPP_INDEX_FUNCTION_PARAM);
    const size_t children = walk->access.read(node).child_count;
    if (children) record_source_type(walk, walk->access.child(node, 0), owner_scope);
    for (size_t i = 1; i < children; ++i) {
        const void *init = walk->access.child(node, i);
        if (!init || walk->access.read(init).kind != CPP_NODE_MemberInit) continue;
        cpp_index_record_member_initializer(walk->index, owner_scope, walk->read_decl(init));
        walk_initializer_expressions(walk, init, 0, function_scope);
    }
    walk_statement_list(walk, node, function_scope, CPP_INDEX_BODY);
    walk_statement_list(walk, node, function_scope, CPP_INDEX_HANDLERS);
}

static void walk_lambda_body(CppIndexSourceWalk *walk, const void *node, int scope) {
    const CppIndexDecl decl = walk->read_decl(node);
    const int inner = cpp_index_append_scope(walk->index, CPP_SCOPE_FUNCTION, scope, (StrView){0},
                                            decl.start, decl.end, true, true);
    walk_parameters(walk, node, inner, CPP_INDEX_LAMBDA_PARAM);
    walk_statement_list(walk, node, inner, CPP_INDEX_BODY);
}

static void walk_variable_initializer(CppIndexSourceWalk *walk, const void *node, int scope) {
    if (walk->access.read(node).child_count) record_source_type(walk, walk->access.child(node, 0), scope);
    walk_initializer_expressions(walk, node, 1, scope);
}

static void bind_declaration(CppIndexSourceWalk *walk, const void *node, int scope, CppAstExprView decl) {
    switch (decl.kind) {
        case CPP_NODE_Class:
            walk_class(walk, node, scope, walk->definition(node));
            return;
        case CPP_NODE_Enum:
            walk_enum(walk, node, scope, walk->definition(node));
            return;
        case CPP_NODE_Function: {
            CppIndexFunction function = {.decl = walk->read_decl(node)};
            walk->read_function(node, &function);
            Str doc = walk->doc(walk->context, node);
            Str params = walk->params(walk->context, node);
            function.doc = str_view(&doc);
            function.params = str_view(&params);
            const int inner = cpp_index_enter_function(walk->index, scope, &function);
            str_free(&params);
            str_free(&doc);
            walk_function_body(walk, node, inner);
            return;
        }
        case CPP_NODE_Variable:
        case CPP_NODE_Field: {
            CppIndexVariable variable = {.decl = walk->read_decl(node)};
            walk->read_variable(node, &variable);
            Str doc = walk->doc(walk->context, node);
            variable.doc = str_view(&doc);
            const void *initializer = decl.child_count > 1 ? walk->access.child(node, 1) : NULL;
            cpp_index_add_variable(walk->index, scope, variable, walk->access, walk->read_type, initializer);
            str_free(&doc);
            walk_variable_initializer(walk, node, scope);
            return;
        }
        default: {
            const bool type_alias = decl.kind == CPP_NODE_UsingAlias || decl.kind == CPP_NODE_Typedef;
            const void *type = type_alias && decl.child_count ? walk->access.child(node, 0) : NULL;
            Str doc = {0};
            if (decl.kind != CPP_NODE_UsingDirective && decl.kind != CPP_NODE_UsingDecl) {
                doc = walk->doc(walk->context, node);
            }
            cpp_index_bind_simple_declaration(walk->index, scope, walk->read_decl(node), decl.kind,
                                              decl.value, str_view(&doc), walk->read_type(type),
                                              type ? walk->access.read(type).start : (CppPos){0});
            str_free(&doc);
            return;
        }
    }
}

typedef struct TreeSource {
    const StrView *lines;
    size_t line_count;
    CppLspComments comments;
} TreeSource;

static const CppAstTreeNode *tree_child(const CppParserNodes *children, size_t i) {
    return (const void *)children->items[i];  // fields is the first member.
}

static CppAstExprView tree_expression(const void *raw) {
    const CppAstTreeNode *node = raw;
    return (CppAstExprView){node->fields.kind, str_view(&node->name), str_view(&node->value),
                            node->kids.len, node->fields.start, node->fields.name_pos};
}

static const void *tree_expression_child(const void *raw, size_t i) {
    return tree_child(&((const CppAstTreeNode *)raw)->kids, i);
}

static const void *tree_else_branch(const void *raw) {
    const CppParserNodes *branches = &((const CppAstTreeNode *)raw)->orelse;
    return branches->len == 1 ? tree_child(branches, 0) : NULL;
}

const CppAstExprAccess cpp_index_tree_expression_access = {
    tree_expression, tree_expression_child, tree_else_branch,
};

static CppIndexDecl tree_decl(const void *raw) {
    const CppAstTreeNode *node = raw;
    const CppNodeFields *fields = &node->fields;
    return (CppIndexDecl){node, str_view(&node->name), fields->name_pos, fields->name_end,
                          fields->start, fields->end, fields->is_template};
}

static CppAstTypeView tree_type(const void *raw) {
    const CppAstTreeNode *node = raw;
    if (!node) return (CppAstTypeView){0};
    return (CppAstTypeView){str_view(&node->type_text), str_view(&node->type_base),
                            node->fields.ptr_depth, node->fields.is_ref};
}

static CppIndexStatementList tree_list(const void *raw, CppIndexStatementListKind kind) {
    const CppAstTreeNode *node = raw;
    const CppParserNodes *list = NULL;
    switch (kind) {
        case CPP_INDEX_BODY: list = &node->body; break;
        case CPP_INDEX_ELSE: list = &node->orelse; break;
        case CPP_INDEX_HANDLERS: list = &node->handlers; break;
        case CPP_INDEX_PARAMS: list = &node->params; break;
        case CPP_INDEX_TEMPLATE_PARAMS: list = &node->template_params; break;
        case CPP_INDEX_BASES: list = &node->bases; break;
    }
    return list ? (CppIndexStatementList){list->items, list->len} : (CppIndexStatementList){0};
}

static const void *tree_item(const void *items, size_t i) {
    return ((CppNodeFields *const *)items)[i];
}

static bool tree_definition(const void *raw) {
    return ((const CppAstTreeNode *)raw)->fields.is_definition;
}

static void tree_function(const void *raw, CppIndexFunction *out) {
    const CppAstTreeNode *node = raw;
    const CppNodeFields *fields = &node->fields;
    out->has_result = node->kids.len != 0;
    out->result = tree_type(out->has_result ? tree_child(&node->kids, 0) : NULL);
    out->qualified = str_view(&node->qualified);
    out->access = str_view(&node->value);
    out->qualifiers = str_view(&node->trailing_qualifiers);
    out->return_suffix = str_view(&node->return_suffix);
    out->is_static = fields->is_static;
    out->is_virtual = fields->is_virtual;
    out->is_pure = fields->is_pure;
    out->is_const = fields->is_const;
    out->is_definition = fields->is_definition;
    out->is_extern = fields->is_extern;
    out->is_deleted = fields->is_deleted;
    out->is_defaulted = fields->is_defaulted;
    out->is_constexpr = fields->is_constexpr;
}

static void tree_variable(const void *raw, CppIndexVariable *out) {
    const CppAstTreeNode *node = raw;
    const CppAstTreeNode *type = node->kids.len ? tree_child(&node->kids, 0) : NULL;
    out->type = tree_type(type);
    out->qualified = str_view(&node->qualified);
    out->access = str_view(&node->value);
    out->is_static = node->fields.is_static;
    out->is_extern = node->fields.is_extern;
    out->is_constexpr = node->fields.is_constexpr;
    out->is_const = type && type->fields.is_const;
}

static CppAstParameterSpelling tree_parameter(const void *context, size_t i) {
    const CppAstTreeNode *param = tree_item(context, i);
    if (!param) return (CppAstParameterSpelling){0};
    const CppAstTreeNode *type = param->kids.len ? tree_child(&param->kids, 0) : NULL;
    const CppAstTreeNode *init = param->kids.len > 1 ? tree_child(&param->kids, 1) : NULL;
    return (CppAstParameterSpelling){
        str_view(&param->name), tree_type(type), init ? init->fields.start : (CppPos){0},
        init ? init->fields.end : (CppPos){0}, true, param->fields.is_variadic,
        param->fields.is_variadic && !param->name.len && !param->kids.len, param->kids.len > 1, init != NULL,
    };
}

static StrView tree_source_line(const void *lines, size_t i) {
    return ((const StrView *)lines)[i];
}

static Str tree_params(void *context, const void *raw) {
    const TreeSource *source = context;
    const CppAstTreeNode *function = raw;
    return cpp_ast_parameter_list_text(function->params.items, function->params.len, tree_parameter,
                                       source->lines, source->line_count, tree_source_line);
}

static Str tree_doc(void *context, const void *raw) {
    const TreeSource *source = context;
    const CppAstTreeNode *node = raw;
    return cpp_lsp_doc_above(source->comments, node->fields.start.line);
}

void cpp_index_walk_tree(CppIndexData *index, CppPendingBases *pending, const CppAstTreeNode *unit,
                         const StrView *lines, size_t line_count, CppLspComments comments) {
    TreeSource source = {lines, line_count, comments};
    CppIndexSourceWalk walk = {
        .index = index, .pending = pending, .access = cpp_index_tree_expression_access, .context = &source,
        .read_decl = tree_decl, .read_type = tree_type, .list = tree_list, .item = tree_item,
        .definition = tree_definition, .read_function = tree_function, .read_variable = tree_variable,
        .params = tree_params, .doc = tree_doc,
    };
    walk_declaration_body(&walk, unit, 0);
}

static void read_comment(const void *raw, size_t i, CppLexComment *out) {
    *out = ((const CppLexComment *)raw)[i];
}

CppLspComments cpp_index_comments(const CppIndexData *index) {
    const CppLexResult *lex = &index->frontend.lex;
    return (CppLspComments){lex->comments.items, lex->comments.len, read_comment};
}

static void read_literal_span(const void *raw, size_t i, CppLspSpan *out) {
    const CppLexToken *token = &((const CppLexToken *)raw)[i];
    *out = (CppLspSpan){token->start, token->end, token->kind == CPP_LEX_STRING || token->kind == CPP_LEX_CHAR};
}

bool cpp_index_position_in_literal(const CppIndexData *index, int line, int col) {
    const CppLexResult *lex = &index->frontend.lex;
    const CppLspSpans literals = {lex->tokens.items, lex->tokens.len, read_literal_span};
    return cpp_lsp_position_in_literal(cpp_index_comments(index), literals, line, col);
}

const CppPpMacro *cpp_index_source_macro(const CppIndexData *index, StrView name) {
    const CppPpMacro *macro = strmap_get(&index->frontend.preprocessed.macros.entries, name);
    return macro && !macro->predefined ? macro : NULL;
}

typedef struct IndexBuild {
    CppIndexData *index;
    const CppIndexOptions *options;
    CppIndexHeaderCache *cache;
    const StrView *lines;
    size_t line_count;
    CppPendingBases pending;
    StrMap external_scopes;
} IndexBuild;

static CppLexToken read_macro_token(const void *raw, size_t i) {
    return ((const CppPpExpandToken *)raw)[i].lex;
}

static void emit_macro_symbol(void *context, StrView name, const CppPpMacro *macro) {
    IndexBuild *build = context;
    if (macro->predefined) return;
    const StrView line = macro->line >= 0 && (size_t)macro->line < build->line_count
                             ? build->lines[macro->line] : (StrView){0};
    const CppPpMacroView view = macro->view;
    const CppLspTokens tokens = {view.body, view.body_count, read_macro_token};
    cpp_index_add_macro_symbol(build->index, name, macro->line, line, view.function_like,
                               view.params, view.param_count, tokens);
}

// Keep the published completion order for document macros. The preprocessor
// owns the records, so the ordered map needs only their names.
static void index_macros(IndexBuild *build, const StrMap *entries) {
    UMap names = UMAP_INIT;
    for (size_t i = 0; i < strmap_len(entries); ++i) {
        const CppPpMacro *macro = strmap_value_at(entries, i);
        if (!macro->predefined) umap_put(&names, strmap_key_at(entries, i), NULL);
    }
    for (const UMapNode *n = umap_first(&names); n; n = n->next) {
        StrView name = str_view(&n->key);
        emit_macro_symbol(build, name, strmap_get(entries, name));
    }
    umap_free(&names);
}

static CppIndexHeaderEntry read_frontend_include(const void *context, size_t i) {
    const IndexBuild *build = context;
    const CppFrontendInclude *include = &build->index->frontend.includes.items[i];
    return (CppIndexHeaderEntry){include->header, str_view(&include->resolved), include->angled};
}

static void destroy_cached_header(void *header) {
    cpp_lsp_free_header(header);
}

static void *parse_index_header(void *context, StrView file, const StrList *lines) {
    const IndexBuild *build = context;
    const CppIndexOptions *options = build->options;
    Str directory = options->parent_path ? options->parent_path(file) : str_from(path_dirname(file));
    CppFrontendOptions frontend = options->frontend;
    frontend.doc_dir = str_view(&directory);
    frontend.resolve_includes = true;
    CppLspHeader *header = cpp_lsp_parse_header(lines, &frontend);
    str_free(&directory);
    return header;
}

static StrView read_header_child(const void *raw, size_t i) {
    return str_view(&((const Str *)raw)[i]);
}

static bool import_index_header(void *context, StrView path, CppIndexHeaderChildren *children) {
    IndexBuild *build = context;
    const CppLspHeader *header = cpp_index_header_cache_load(build->cache, path, build, parse_index_header);
    if (!header) return false;
    cpp_index_add_header_symbols(build->index, &build->external_scopes, &build->pending, header, path);
    *children = (CppIndexHeaderChildren){header->includes.items, header->includes.len, read_header_child};
    return true;
}

void cpp_index_build(CppIndexData *index, const StrView *lines, size_t count, const CppIndexOptions *options) {
    const CppIndexOptions defaults = {0};
    if (!options) options = &defaults;
    cpp_frontend_parse(&index->frontend, lines, count, &options->frontend);
    index->truncated = index->frontend.truncated;
    index->file_is_header = cpp_index_is_header(options->file_name);
    cpp_index_append_scope(index, CPP_SCOPE_FILE, -1, (StrView){0}, (CppPos){0}, (CppPos){0}, false, false);

    CppIndexHeaderCache local_cache = {0};
    IndexBuild build = {.index = index, .options = options, .cache = options->header_cache,
                        .lines = lines, .line_count = count};
    if (!build.cache && options->check_files) {
        cpp_index_header_cache_init(&local_cache, destroy_cached_header);
        build.cache = &local_cache;
    }
    strmap_init(&build.external_scopes, sizeof(int));
    index_macros(&build, &index->frontend.preprocessed.macros.entries);
    index->has_unresolved_include = cpp_index_import_headers(&build, index->frontend.includes.len,
                                                              options->check_files, read_frontend_include,
                                                              import_index_header);
    cpp_index_walk_tree(index, &build.pending, index->frontend.parsed.unit, lines, count, cpp_index_comments(index));
    cpp_index_apply_bases(index, &build.pending);
    cpp_index_bind_forward_references(index);
    strmap_free(&build.external_scopes);
    if (build.cache == &local_cache) cpp_index_header_cache_free(&local_cache);
}
