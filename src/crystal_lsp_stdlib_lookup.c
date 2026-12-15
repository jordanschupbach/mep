#include "crystal_lsp_stdlib_lookup.h"

#include <string.h>

#include "base/map.h"

#include "crystal_lsp_positions.h"
#include "crystal_lsp_references.h"

StrView crystal_lsp_base_type(StrView type) {
    while (type.len && type.ptr[type.len - 1] == '?') --type.len;
    for (size_t i = 0; i + 2 < type.len; ++i) {
        if (memcmp(type.ptr + i, " | ", 3) != 0) continue;
        const StrView first = sv_make(type.ptr, i);
        if (sv_eq_cstr(first, "Nil") || sv_eq_cstr(first, "::Nil")) {
            type.ptr += i + 3;
            type.len -= i + 3;
        } else {
            type = first;
        }
        break;
    }
    if (sv_starts_with(type, SV_LIT("::"))) {
        type.ptr += 2;
        type.len -= 2;
    }
    if (type.len) {
        const char* paren = memchr(type.ptr, '(', type.len);
        if (paren) type.len = (size_t)(paren - type.ptr);
    }
    while (type.len && type.ptr[type.len - 1] == ' ') --type.len;
    return type;
}

static size_t type_lower_bound(const CrystalStdType* types, size_t count, StrView name) {
    size_t start = 0;
    while (start < count) {
        const size_t mid = start + (count - start) / 2;
        if (sv_cmp(sv_from_cstr(types[mid].name), name) < 0) start = mid + 1;
        else count = mid;
    }
    return start;
}

const CrystalStdType* crystal_std_find_type(StrView name) {
    size_t count;
    const CrystalStdType* types = CrystalStdTypes(&count);
    const size_t exact = type_lower_bound(types, count, name);
    if (exact < count && sv_eq_cstr(name, types[exact].name)) return &types[exact];
    const StrView base = crystal_lsp_base_type(name);
    for (size_t i = type_lower_bound(types, count, base); i < count; ++i) {
        const StrView candidate = sv_from_cstr(types[i].name);
        if (!sv_starts_with(candidate, base)) break;
        if (sv_eq(crystal_lsp_base_type(candidate), base)) return &types[i];
    }
    return NULL;
}

typedef const char* (*OwnerAt)(const void* rows, size_t index);

static size_t owner_bound(const void* rows, size_t start, size_t end, StrView owner, OwnerAt owner_at, bool upper) {
    while (start < end) {
        const size_t mid = start + (end - start) / 2;
        const int comparison = sv_cmp(sv_from_cstr(owner_at(rows, mid)), owner);
        if (comparison < 0 || (upper && comparison == 0)) start = mid + 1;
        else end = mid;
    }
    return start;
}

static const char* method_owner(const void* rows, size_t index) {
    return ((const CrystalStdMethod*)rows)[index].owner;
}

static const char* constant_owner(const void* rows, size_t index) {
    return ((const CrystalStdConst*)rows)[index].owner;
}

const CrystalStdMethod* crystal_std_owner_methods(StrView owner, size_t* count) {
    size_t total;
    const CrystalStdMethod* rows = CrystalStdMethods(&total);
    const size_t first = owner_bound(rows, 0, total, owner, method_owner, false);
    *count = owner_bound(rows, first, total, owner, method_owner, true) - first;
    return rows + first;
}

const CrystalStdConst* crystal_std_owner_constants(StrView owner, size_t* count) {
    size_t total;
    const CrystalStdConst* rows = CrystalStdConsts(&total);
    const size_t first = owner_bound(rows, 0, total, owner, constant_owner, false);
    *count = owner_bound(rows, first, total, owner, constant_owner, true) - first;
    return rows + first;
}

void crystal_std_method_signature(Str* output, const CrystalStdMethod* method) {
    str_append(output, method->kind == 2 ? SV_LIT("macro ") : SV_LIT("def "));
    if (method->kind == 1) str_append(output, SV_LIT("self."));
    str_append_cstr(output, method->name);
    str_append_cstr(output, method->args);
    if (*method->ret) {
        str_append(output, SV_LIT(" : "));
        str_append_cstr(output, method->ret);
    }
}

typedef struct {
    size_t file_count, project_count;
    const CrystalAncestorOps* ops;
    void* context;
} AncestorSearch;

static void ancestors(StrView type, unsigned depth, const AncestorSearch* search) {
    const CrystalAncestorOps* ops = search->ops;
    void* context = search->context;
    ops->emit(context, type);
    if (depth > 6 || !type.len) return;

    const StrView name = crystal_lsp_last_segment(type);
    StrView kind = {0};
    StrView superclass = {0};
    for (unsigned source = 0; source < 2; ++source) {
        const bool project = source != 0;
        const size_t count = project ? search->project_count : search->file_count;
        for (size_t i = 0; i < count; ++i) {
            const CrystalAncestorDefinition def = ops->definition(context, project, i);
            if (!sv_eq(def.name, name) || !crystal_lsp_type_kind(def.kind)) continue;
            if (!project || !kind.len) kind = def.kind;
            if (def.superclass.len && (!project || !superclass.len)) superclass = def.superclass;
            for (size_t j = 0; j < def.includes; ++j) {
                const StrView included = ops->included(context, project, i, j);
                ancestors(crystal_lsp_base_type(included), depth + 1, search);
            }
        }
    }
    if (superclass.len) {
        ancestors(crystal_lsp_base_type(superclass), depth + 1, search);
    } else {
        const CrystalStdType* standard = crystal_std_find_type(type);
        if (standard) {
            crystal_lsp_split_nested_commas(sv_from_cstr(standard->ancestors), ops->emit, context);
        } else if (sv_eq_cstr(kind, "class")) {
            ops->emit(context, SV_LIT("Reference"));
            ops->emit(context, SV_LIT("Object"));
        } else if (sv_eq_cstr(kind, "struct")) {
            ops->emit(context, SV_LIT("Struct"));
            ops->emit(context, SV_LIT("Value"));
            ops->emit(context, SV_LIT("Object"));
        }
    }
}

void crystal_lsp_ancestors(StrView type, size_t file_count, size_t project_count,
                           const CrystalAncestorOps* ops, void* context) {
    const AncestorSearch search = {file_count, project_count, ops, context};
    ancestors(type, 0, &search);
}

typedef struct {
    const CrystalMemberSearchOps* ops;
    void* context;
    size_t file_count, project_count;
    bool class_side;
    StrMap seen;
    StrView name;
    bool named, found;
} MemberSearch;

static CrystalAncestorDefinition member_definition(const void* data, bool project, size_t index) {
    const MemberSearch* search = data;
    return search->ops->definition(search->context, project, index);
}

static StrView member_include(const void* data, bool project, size_t definition, size_t index) {
    const MemberSearch* search = data;
    return search->ops->included(search->context, project, definition, index);
}

static void member_ancestor(void* data, StrView ancestor) {
    MemberSearch* search = data;
    const StrView base = crystal_lsp_base_type(ancestor);
    const StrView segment = crystal_lsp_last_segment(base);
    for (unsigned source = 0; source < 2; ++source) {
        const bool project = source != 0;
        const size_t count = project ? search->project_count : search->file_count;
        for (size_t i = 0; i < count; ++i) {
            const CrystalAncestorDefinition def = member_definition(search, project, i);
            if (!crystal_lsp_method_kind(def.kind) || sv_eq_cstr(def.kind, "fun")) continue;
            if (def.class_method != search->class_side && !sv_eq_cstr(def.kind, "macro")) continue;
            const StrView owner = crystal_lsp_base_type(def.owner);
            if ((project || !sv_eq(owner, base)) && !sv_eq(crystal_lsp_last_segment(owner), segment)) continue;
            bool added;
            strmap_put(&search->seen, def.name, &added);
            if (added && (!search->named || sv_eq(def.name, search->name))) {
                search->ops->user_method(search->context, project, i);
                search->found = true;
            }
        }
    }
    const CrystalStdType* standard = crystal_std_find_type(ancestor);
    if (!standard) return;
    size_t count;
    const CrystalStdMethod* methods = crystal_std_owner_methods(sv_from_cstr(standard->name), &count);
    for (size_t i = 0; i < count; ++i) {
        const CrystalStdMethod* method = &methods[i];
        if ((method->kind == 1) != search->class_side && method->kind != 2) continue;
        /* Standard overloads are kept even if the name was already emitted. */
        strmap_put(&search->seen, sv_from_cstr(method->name), NULL);
        if (!search->named || sv_eq_cstr(search->name, method->name)) {
            search->ops->std_method(search->context, method);
            search->found = true;
        }
    }
}

static void search_members(MemberSearch* search, StrView type) {
    strmap_init(&search->seen, sizeof(char));
    const CrystalAncestorOps ancestry = {member_definition, member_include, member_ancestor};
    crystal_lsp_ancestors(crystal_lsp_base_type(type), search->file_count, search->project_count, &ancestry, search);
    if (search->class_side && (!search->named || sv_eq_cstr(search->name, "new")) &&
        !strmap_has(&search->seen, SV_LIT("new"))) {
        search->ops->constructor(search->context);
        search->found = true;
    }
    strmap_free(&search->seen);
}

void crystal_lsp_members(StrView type, bool class_side, size_t file_count, size_t project_count,
                         const CrystalMemberSearchOps* ops, void* context) {
    MemberSearch search = {.ops = ops, .context = context, .file_count = file_count,
                           .project_count = project_count, .class_side = class_side};
    search_members(&search, type);
}

void crystal_lsp_methods_for(CrystalMethodQuery query, size_t file_count, size_t project_count,
                             const CrystalMemberSearchOps* ops, void* context) {
    MemberSearch search = {.ops = ops, .context = context, .file_count = file_count,
                           .project_count = project_count, .class_side = query.class_side,
                           .name = query.name, .named = true};
    if (query.type.len) {
        search_members(&search, query.type);
        if (search.found) return;
    }
    for (unsigned source = 0; source < 2; ++source) {
        const bool project = source != 0;
        const size_t count = project ? project_count : file_count;
        for (size_t i = 0; i < count; ++i) {
            const CrystalAncestorDefinition def = ops->definition(context, project, i);
            if (!crystal_lsp_method_kind(def.kind) || !sv_eq(def.name, query.name)) continue;
            if (query.explicit_receiver || !def.owner.len || (query.definition && !project)) {
                ops->user_method(context, project, i);
            }
        }
    }
    if (query.explicit_receiver) return;
    size_t count;
    const CrystalStdMethod* methods = crystal_std_owner_methods(SV_LIT(""), &count);
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(query.name, methods[i].name)) ops->std_method(context, &methods[i]);
    }
}
