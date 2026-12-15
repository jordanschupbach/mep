#include "csharp_lsp_bcl_index.h"
#include "csharp_lsp_bcl.h"
#include "csharp_lsp_inference.h"
#include "csharp_lsp_type_name.h"
#include "csharp_lsp_source_tables.h"

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"

typedef ARRAY(size_t) SourceIndices;

typedef struct {
    Str full_name;
    size_t index;
} NamespaceType;

typedef ARRAY(NamespaceType) NamespaceTypes;

struct CsLspSourceTables {
    StrMap types;
    StrMap members;
    SourceIndices extensions;
    StrMap namespace_set;
    StrMap namespace_types;
    StrList namespaces;
};

CsLspSourceTables* cs_lsp_source_tables_create(void) {
    CsLspSourceTables* tables = xcalloc(1, sizeof(*tables));
    strmap_init(&tables->types, sizeof(SourceIndices));
    strmap_init(&tables->members, sizeof(SourceIndices));
    strmap_init(&tables->namespace_set, sizeof(bool));
    strmap_init(&tables->namespace_types, sizeof(NamespaceTypes));
    return tables;
}

static void free_matches(StrMap* map) {
    for (size_t i = 0; i < strmap_len(map); ++i) {
        SourceIndices* matches = strmap_value_at(map, i);
        array_free(matches);
    }
    strmap_free(map);
}

void cs_lsp_source_tables_free(CsLspSourceTables* tables) {
    if (!tables) return;
    free_matches(&tables->types);
    free_matches(&tables->members);
    array_free(&tables->extensions);
    for (size_t i = 0; i < strmap_len(&tables->namespace_types); ++i) {
        NamespaceTypes* rows = strmap_value_at(&tables->namespace_types, i);
        for (size_t j = 0; j < rows->len; ++j) str_free(&rows->items[j].full_name);
        array_free(rows);
    }
    strmap_free(&tables->namespace_types);
    strmap_free(&tables->namespace_set);
    strlist_free(&tables->namespaces);
    free(tables);
}

void cs_lsp_source_add_type(CsLspSourceTables* tables, StrView name, size_t arity, StrView namespace_name,
                            StrView owner, size_t index) {
    if (!owner.len) {
        NamespaceType row = {.index = index};
        CsLspSourceTypeCandidate candidate = {name, namespace_name, owner, arity, NULL};
        cs_lsp_source_type_full_name(&candidate, &row.full_name);
        NamespaceTypes* rows = strmap_put(&tables->namespace_types, namespace_name, NULL);
        array_push(rows, row);
    }
    Str key = STR_INIT;
    if (arity) {
        str_append(&key, name);
        str_appendf(&key, "`%zu", arity);
        name = str_view(&key);
    }
    SourceIndices* matches = strmap_put(&tables->types, name, NULL);
    array_push(matches, index);
    str_free(&key);

    for (size_t i = 1; i <= namespace_name.len; ++i) {
        if (i != namespace_name.len && namespace_name.ptr[i] != '.') continue;
        StrView prefix = sv_sub(namespace_name, 0, i);
        bool added;
        strmap_put(&tables->namespace_set, prefix, &added);
        if (added) strlist_push(&tables->namespaces, prefix);
    }
}

void cs_lsp_source_add_member(CsLspSourceTables* tables, StrView owner, size_t index, bool extension) {
    if (extension) array_push(&tables->extensions, index);
    SourceIndices* matches = strmap_put(&tables->members, owner, NULL);
    array_push(matches, index);
}

static CsLspSourceMatches find(const StrMap* map, StrView name) {
    const SourceIndices* matches = strmap_get(map, name);
    return matches ? (CsLspSourceMatches){matches->items, matches->len} : (CsLspSourceMatches){0};
}

CsLspSourceMatches cs_lsp_source_find_types(const CsLspSourceTables* tables, StrView name) {
    return find(&tables->types, name);
}

CsLspSourceMatches cs_lsp_source_find_members(const CsLspSourceTables* tables, StrView owner) {
    return find(&tables->members, owner);
}

bool cs_lsp_source_has_namespace(const CsLspSourceTables* tables, StrView name) {
    return strmap_has(&tables->namespace_set, name);
}

size_t cs_lsp_source_namespace_count(const CsLspSourceTables* tables) {
    return tables->namespaces.len;
}

StrView cs_lsp_source_namespace_at(const CsLspSourceTables* tables, size_t index) {
    return str_view(&tables->namespaces.items[index]);
}

CsLspTypeMatch cs_lsp_resolve_indexed_type(StrView name, StrView namespace_name,
                                         const StrView* imports, size_t import_count,
                                         const StrView* owners, size_t owner_count,
                                         const void* context, size_t layer_count,
                                         const CsLspSourceTables* (*layer)(const void*, size_t),
                                         CsLspSourceTypeCandidate (*candidate)(const void*, size_t, size_t)) {
    name = cs_lsp_keyword_type_full_name(name);
    StrView simple = cs_lsp_simple_type_name(name);
    ARRAY(CsLspSourceTypeCandidate) candidates = ARRAY_INIT;
    for (size_t i = 0; i < layer_count; ++i) {
        CsLspSourceMatches matches = cs_lsp_source_find_types(layer(context, i), simple);
        for (size_t j = 0; j < matches.length; ++j)
            array_push(&candidates, candidate(context, i, matches.items[j]));
    }
    const void* best = cs_lsp_choose_source_type(name, namespace_name, imports, import_count,
                                                 owners, owner_count, candidates.items, candidates.len);
    array_free(&candidates);
    size_t bcl_type = best ? SV_NPOS : cs_lsp_resolve_bcl_type(name, namespace_name, imports, import_count);
    return (CsLspTypeMatch){best, bcl_type};
}

static void add_child_namespace(StrMap* names, StrView parent, StrView full) {
    if (parent.len) {
        if (full.len <= parent.len || !sv_starts_with(full, parent) || full.ptr[parent.len] != '.') return;
        full = sv_tail(full, parent.len + 1);
    }
    size_t dot = sv_find_char(full, '.', 0);
    StrView name = dot == SV_NPOS ? full : sv_sub(full, 0, dot);
    strmap_put(names, name, NULL);
}

void cs_lsp_child_namespaces(StrView parent, const void* context, size_t layer_count,
                             const CsLspSourceTables* (*layer)(const void*, size_t), StrList* output) {
    StrMap names;
    strmap_init(&names, sizeof(bool));
    for (size_t i = 0; i < cs_bcl_namespace_count(); ++i)
        add_child_namespace(&names, parent, cs_bcl_namespace_at(i));
    for (size_t i = 0; i < layer_count; ++i) {
        const CsLspSourceTables* tables = layer(context, i);
        for (size_t j = 0; j < cs_lsp_source_namespace_count(tables); ++j)
            add_child_namespace(&names, parent, cs_lsp_source_namespace_at(tables, j));
    }
    for (size_t i = 0; i < strmap_len(&names); ++i) strlist_push(output, strmap_key_at(&names, i));
    strlist_sort(output);
    strmap_free(&names);
}

void cs_lsp_namespace_types(StrView namespace_name, const void* context, size_t layer_count,
                             const CsLspSourceTables* (*layer)(const void*, size_t),
                             void (*emit)(void*, size_t layer, size_t index), void* output) {
    size_t count = 0;
    CsBclTypes(&count);
    for (size_t i = 0; i < count; ++i) {
        if (cs_lsp_bcl_type_in_namespace(cs_bcl_normalized_type_name(i), namespace_name))
            emit(output, SV_NPOS, i);
    }
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < layer_count; ++i) {
        const CsLspSourceTables* tables = layer(context, i);
        const NamespaceTypes* rows = strmap_get(&tables->namespace_types, namespace_name);
        if (!rows) continue;
        for (size_t j = 0; j < rows->len; ++j) {
            const NamespaceType* row = &rows->items[j];
            bool added;
            strmap_put(&seen, str_view(&row->full_name), &added);
            if (added) emit(output, i, row->index);
        }
    }
    strmap_free(&seen);
}

struct CsLspMemberSearch {
    StrView name;
    StrMap hidden;
    StrMap current;
    StrMap declarations;
    Str key;
};

CsLspMemberSearch* cs_lsp_member_search_create(StrView name) {
    CsLspMemberSearch* search = xcalloc(1, sizeof(*search));
    search->name = name;
    strmap_init(&search->hidden, sizeof(bool));
    strmap_init(&search->current, sizeof(bool));
    strmap_init(&search->declarations, sizeof(bool));
    return search;
}

void cs_lsp_member_search_free(CsLspMemberSearch* search) {
    str_free(&search->key);
    strmap_free(&search->declarations);
    strmap_free(&search->current);
    strmap_free(&search->hidden);
    free(search);
}

static bool member_name_matches(const CsLspMemberSearch* search, StrView name) {
    return !search->name.len || sv_eq(search->name, name);
}

static bool duplicate_declaration(CsLspMemberSearch* search, CsLspSourceMemberView member) {
    str_clear(&search->key);
    str_append(&search->key, member.kind);
    str_append_cstr(&search->key, "\x1f");
    str_append(&search->key, member.signature);
    bool added;
    strmap_put(&search->declarations, str_view(&search->key), &added);
    return !added;
}

static bool visible_member(const CsLspMemberSearch* search, StrView name, bool inherited,
                           bool constructor, bool method) {
    return !inherited || cs_lsp_inherited_member_visible(constructor, method, strmap_has(&search->hidden, name));
}

static void bcl_members(CsLspMemberSearch* search, StrView owner, bool inherited,
                        const CsLspMemberSearchOps* ops, void* context) {
    size_t count;
    const CsBclMember* members = CsBclMembers(&count);
    CsBclRange range = cs_bcl_members_by_owner(owner);
    for (size_t i = range.first; i < range.end; ++i) {
        const CsBclMember* member = &members[i];
        StrView name = sv_from_cstr(member->name);
        if (!member_name_matches(search, name) || (member->flags & kCsBclExtension)) continue;
        if (!visible_member(search, name, inherited, member->kind == kCsBclConstructor,
                            member->kind == kCsBclMethod)) continue;
        ops->emit(context, SV_NPOS, i);
        strmap_put(&search->current, name, NULL);
    }
}

static void source_members(CsLspMemberSearch* search, StrView owner, bool inherited,
                           size_t layer_count, const CsLspMemberSearchOps* ops, void* context) {
    for (size_t layer = 0; layer < layer_count; ++layer) {
        CsLspSourceMatches matches = cs_lsp_source_find_members(ops->layer(context, layer), owner);
        if (!matches.length) continue;
        for (size_t i = 0; i < matches.length; ++i) {
            size_t index = matches.items[i];
            CsLspSourceMemberView member = ops->member(context, layer, index);
            if (!member_name_matches(search, member.name) || duplicate_declaration(search, member)) continue;
            if (!visible_member(search, member.name, inherited, sv_eq_cstr(member.kind, "constructor"),
                                sv_eq_cstr(member.kind, "method"))) continue;
            ops->emit(context, layer, index);
            strmap_put(&search->current, member.name, NULL);
        }
        break;
    }
    strmap_clear(&search->declarations);
}

void cs_lsp_member_search_type(CsLspMemberSearch* search, StrView owner, bool bcl, bool inherited,
                               size_t layer_count, const CsLspMemberSearchOps* ops, void* context) {
    if (bcl) bcl_members(search, owner, inherited, ops, context);
    else source_members(search, owner, inherited, layer_count, ops, context);
    for (size_t i = 0; i < strmap_len(&search->current); ++i)
        strmap_put(&search->hidden, strmap_key_at(&search->current, i), NULL);
    strmap_clear(&search->current);
}

static bool owner_imported(const CsBclMember* member, const StrView* imports, size_t count) {
    CsLspTypeName owner = {0};
    cs_lsp_parse_type_name(sv_from_cstr(member->owner), &owner);
    StrView name = str_view(&owner.name);
    size_t prefix = 0;
    for (size_t i = name.len; i > 0; --i) {
        if (name.ptr[i - 1] == '.') {
            prefix = i - 1;
            break;
        }
    }
    StrView ns = sv_sub(name, 0, prefix);
    bool found = false;
    for (size_t i = 0; !found && i < count; ++i) found = sv_eq(imports[i], ns);
    cs_lsp_free_type_name(&owner);
    return found;
}

void cs_lsp_extension_candidates(StrView name, const StrView* imports, size_t import_count, size_t layer_count,
                                 const CsLspExtensionSearchOps* ops, void* context) {
    size_t count;
    const CsBclMember* members = CsBclMembers(&count);
    CsBclRange range = cs_bcl_extensions(name);
    for (size_t i = range.first; i < range.end; ++i) {
        size_t index = cs_bcl_extension_at(i);
        const CsBclMember* member = &members[index];
        if (!owner_imported(member, imports, import_count)) continue;
        StrView receiver;
        if (cs_lsp_extension_receiver(sv_from_cstr(member->params), true, &receiver))
            ops->emit(context, SV_NPOS, index, receiver);
    }
    for (size_t layer = 0; layer < layer_count; ++layer) {
        const SourceIndices* extensions = &ops->layer(context, layer)->extensions;
        for (size_t i = 0; i < extensions->len; ++i) {
            const size_t index = extensions->items[i];
            StrView member_name, parameters, receiver;
            ops->source(context, layer, index, &member_name, &parameters);
            if (name.len && !sv_eq(name, member_name)) continue;
            if (cs_lsp_extension_receiver(parameters, false, &receiver))
                ops->emit(context, layer, index, receiver);
        }
    }
}
