#include "crystal_lsp_references.h"

#include "base/map.h"

void crystal_lsp_add_name_occurrence(CrystalNameOccurrences* names, CrystalNamedReference name, const void* node) {
    CrystalNameOccurrence occurrence = {name, node, str_from(name.name), str_from(name.owner)};
    occurrence.name.name = str_view(&occurrence.owned_name);
    occurrence.name.owner = str_view(&occurrence.owned_owner);
    array_push(names, occurrence);
}

void crystal_lsp_free_name_occurrences(CrystalNameOccurrences* names) {
    for (size_t i = 0; i < names->len; ++i) {
        str_free(&names->items[i].owned_name);
        str_free(&names->items[i].owned_owner);
    }
    array_free(names);
}

StrView crystal_lsp_last_segment(StrView path) {
    for (size_t i = path.len; i > 1; --i) {
        if (path.ptr[i - 2] == ':' && path.ptr[i - 1] == ':') {
            return sv_make(path.ptr + i, path.len - i);
        }
    }
    return path;
}

static bool method_name(CrystalNameKind kind) {
    return kind == CRYSTAL_NAME_CALL || kind == CRYSTAL_NAME_DEFINITION;
}

static bool matching_name(CrystalNamedReference target, StrView segment, CrystalNamedReference candidate) {
    if (method_name(target.kind)) return method_name(candidate.kind) && sv_eq(candidate.name, target.name);
    if (target.kind == CRYSTAL_NAME_PATH) {
        return candidate.kind == CRYSTAL_NAME_PATH && sv_eq(crystal_lsp_last_segment(candidate.name), segment);
    }
    return candidate.kind == target.kind && sv_eq(candidate.name, target.name) && sv_eq(candidate.owner, target.owner);
}

static void narrow_path_range(CrystalDiagRange* range, StrView segment) {
    if (range->start_line != range->end_line) return;
    const int start = range->end_col - (int)segment.len;
    if (start > range->start_col) range->start_col = start;
}

void crystal_lsp_named_references(CrystalNamedReference target, size_t count,
                                  CrystalReferenceRead read, CrystalReferenceEmit emit, void* context) {
    const StrView segment = crystal_lsp_last_segment(target.name);
    IntMap seen;
    intmap_init(&seen, sizeof(char));
    for (size_t i = 0; i < count; ++i) {
        const CrystalNamedReference candidate = read(context, i);
        if (!matching_name(target, segment, candidate)) continue;
        CrystalReference reference = candidate.reference;
        CrystalDiagRange* range = &reference.range;
        if (candidate.kind == CRYSTAL_NAME_PATH) narrow_path_range(range, segment);
        const uint64_t key = ((uint64_t)(uint32_t)range->start_line << 32) | (uint32_t)range->start_col;
        bool added;
        intmap_put(&seen, key, &added);
        if (added) emit(context, reference);
    }
    intmap_free(&seen);
}

static bool kind_in(StrView kind, const char* const* names, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(kind, names[i])) return true;
    }
    return false;
}

bool crystal_lsp_method_kind(StrView kind) {
    static const char* const names[] = {"def", "macro", "getter", "setter", "fun"};
    return kind_in(kind, names, sizeof(names) / sizeof(names[0]));
}

bool crystal_lsp_type_kind(StrView kind) {
    static const char* const names[] = {"class", "struct", "module", "enum", "lib", "alias", "annotation", "union"};
    return kind_in(kind, names, sizeof(names) / sizeof(names[0]));
}

bool crystal_lsp_prepare_named_rename(CrystalNamedReference target, size_t count,
                                      CrystalRenameDefinitionRead read, const void* context,
                                      CrystalDiagRange* range, StrView* placeholder) {
    const bool path = target.kind == CRYSTAL_NAME_PATH;
    const StrView segment = crystal_lsp_last_segment(target.name);
    bool defined = target.kind == CRYSTAL_NAME_INSTANCE_VAR || target.kind == CRYSTAL_NAME_CLASS_VAR;
    for (size_t i = 0; !defined && i < count; ++i) {
        const CrystalRenameDefinition def = read(context, i);
        if (!sv_eq(def.name, segment)) continue;
        defined = path ? crystal_lsp_type_kind(def.kind) || sv_eq_cstr(def.kind, "const")
                       : crystal_lsp_method_kind(def.kind);
    }
    if (!defined) return false;
    *range = target.reference.range;
    *placeholder = target.name;
    if (path && range->start_line == range->end_line) {
        narrow_path_range(range, segment);
        *placeholder = segment;
    }
    return true;
}

StrView crystal_lsp_ivar_replacement(StrView line, int column, StrView name) {
    if (column >= 0 && (size_t)column < line.len && line.ptr[column] != '@' &&
        name.len > 0 && name.ptr[0] == '@') {
        ++name.ptr;
        --name.len;
    }
    return name;
}

const CrystalNameOccurrence* crystal_lsp_member_definition(const CrystalNameOccurrences* names,
                                                           CrystalNamedReference target) {
    for (size_t i = 0; i < names->len; ++i) {
        const CrystalNameOccurrence* row = &names->items[i];
        const CrystalNamedReference member = row->name;
        if (member.kind == target.kind && (member.reference.definition || member.reference.write) &&
            sv_eq(member.name, target.name) && sv_eq(member.owner, target.owner)) return row;
    }
    return NULL;
}

static bool ivar_matches(CrystalNamedReference member, StrView owner, StrView name) {
    return member.kind == CRYSTAL_NAME_INSTANCE_VAR && sv_eq(member.name, name) &&
           (!owner.len || sv_eq(owner, member.owner));
}

StrView crystal_lsp_ivar_type(const CrystalNameOccurrences* names, size_t definitions, StrView owner,
                             StrView name, const CrystalMemberTypeOps* ops, void* context) {
    for (size_t i = 0; i < names->len; ++i) {
        const CrystalNameOccurrence* row = &names->items[i];
        if (!row->node || !ivar_matches(row->name, owner, name)) continue;
        StrView type;
        if (ops->declared_type(context, row->node, &type)) return type;
    }
    if (name.len && name.ptr[0] == '@') {
        const StrView getter = sv_make(name.ptr + 1, name.len - 1);
        for (size_t i = 0; i < definitions; ++i) {
            const CrystalMemberDefinition def = ops->definition(context, i);
            if (def.type.len && sv_eq_cstr(def.kind, "getter") && sv_eq(def.name, getter) &&
                (!owner.len || sv_eq(def.owner, owner))) return def.type;
        }
    }
    for (size_t i = 0; i < names->len; ++i) {
        const CrystalNameOccurrence* row = &names->items[i];
        if (!row->node || !row->name.reference.write || !ivar_matches(row->name, owner, name)) continue;
        const StrView type = ops->assigned_type(context, row->node);
        if (type.len) return type;
    }
    return (StrView){0};
}

void crystal_lsp_member_completions(const CrystalNameOccurrences* names, StrView owner, StrView prefix,
                                    CrystalMemberCompletion emit, void* context) {
    StrMap seen;
    strmap_init(&seen, sizeof(char));
    for (size_t i = 0; i < names->len; ++i) {
        const CrystalNamedReference member = names->items[i].name;
        if ((member.kind != CRYSTAL_NAME_INSTANCE_VAR && member.kind != CRYSTAL_NAME_CLASS_VAR) ||
            !sv_eq(member.owner, owner) || member.name.len == prefix.len || !sv_starts_with(member.name, prefix)) {
            continue;
        }
        bool added;
        strmap_put(&seen, member.name, &added);
        if (added) emit(context, member.name);
    }
    strmap_free(&seen);
}
