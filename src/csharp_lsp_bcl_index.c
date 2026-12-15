#include "csharp_lsp_bcl_index.h"

#include "base/array.h"
#include "base/map.h"
#include "base/thread.h"
#include "csharp_lsp_bcl.h"
#include "csharp_lsp_type_name.h"

#include <string.h>

typedef struct {
    StrView name;
    size_t index;
} NameEntry;

typedef ARRAY(NameEntry) NameEntries;
typedef ARRAY(Str) TypeNames;

static struct {
    StrMap full;
    StrMap members;
    NameEntries simple;
    NameEntries extensions;
    TypeNames types;
    StrList namespaces;
} index_data;

static int compare_entries(const void* left, const void* right) {
    const NameEntry* a = left;
    const NameEntry* b = right;
    int cmp = sv_cmp(a->name, b->name);
    if (cmp) return cmp;
    return (a->index > b->index) - (a->index < b->index);
}

static void build_index(void) {
    strmap_init(&index_data.full, sizeof(size_t));
    strmap_init(&index_data.members, sizeof(CsBclRange));
    size_t count;
    const CsBclType* types = CsBclTypes(&count);
    for (size_t i = 0; i < count; ++i) {
        CsLspTypeName type;
        cs_lsp_parse_type_name(sv_from_cstr(types[i].name), &type);
        StrView full = str_view(&type.name);
        size_t simple = 0;
        for (size_t j = 0; j < full.len; ++j) {
            if (full.ptr[j] == '.') simple = j + 1;
        }
        *(size_t*)strmap_put(&index_data.full, full, NULL) = i;
        array_push(&index_data.simple, ((NameEntry){sv_tail(full, simple), i}));
        array_push(&index_data.types, type.name);
        str_init(&type.name);
        cs_lsp_free_type_name(&type);
    }

    StrMap namespaces;
    strmap_init(&namespaces, sizeof(bool));
    for (size_t i = 0; i < index_data.types.len; ++i) {
        StrView full = str_view(&index_data.types.items[i]);
        for (size_t j = 0; j < full.len; ++j) {
            if (full.ptr[j] != '.') continue;
            StrView prefix = sv_sub(full, 0, j);
            if (strmap_has(&index_data.full, prefix)) break;
            bool added;
            strmap_put(&namespaces, prefix, &added);
            if (added) strlist_push(&index_data.namespaces, prefix);
        }
    }
    strmap_free(&namespaces);
    strlist_sort(&index_data.namespaces);
    const CsBclMember* members = CsBclMembers(&count);
    for (size_t first = 0; first < count;) {
        size_t end = first;
        while (end < count && strcmp(members[end].owner, members[first].owner) == 0) {
            if (members[end].flags & kCsBclExtension) {
                array_push(&index_data.extensions, ((NameEntry){sv_from_cstr(members[end].name), end}));
            }
            ++end;
        }
        *(CsBclRange*)strmap_put(&index_data.members, sv_from_cstr(members[first].owner), NULL) = (CsBclRange){first, end};
        first = end;
    }
    qsort(index_data.simple.items, index_data.simple.len, sizeof(NameEntry), compare_entries);
    qsort(index_data.extensions.items, index_data.extensions.len, sizeof(NameEntry), compare_entries);
}

static void ensure_index(void) {
    static Once once = ONCE_INIT;
    once_run(&once, build_index);
}

static size_t bound(const NameEntries* entries, StrView key, bool upper) {
    size_t first = 0;
    size_t end = entries->len;
    while (first < end) {
        size_t mid = first + (end - first) / 2;
        int cmp = sv_cmp(entries->items[mid].name, key);
        if (cmp < 0 || (upper && cmp == 0)) first = mid + 1;
        else end = mid;
    }
    return first;
}

size_t cs_bcl_type_by_full_name(StrView name) {
    ensure_index();
    const size_t* found = strmap_get(&index_data.full, name);
    return found ? *found : SV_NPOS;
}

CsBclRange cs_bcl_types_by_simple_name(StrView name) {
    ensure_index();
    return (CsBclRange){bound(&index_data.simple, name, false), bound(&index_data.simple, name, true)};
}

size_t cs_bcl_simple_type_at(size_t position) {
    ensure_index();
    return index_data.simple.items[position].index;
}

StrView cs_bcl_normalized_type_name(size_t index) {
    ensure_index();
    return str_view(&index_data.types.items[index]);
}

CsBclRange cs_bcl_members_by_owner(StrView name) {
    ensure_index();
    const CsBclRange* found = strmap_get(&index_data.members, name);
    return found ? *found : (CsBclRange){0, 0};
}

CsBclRange cs_bcl_extensions(StrView name) {
    ensure_index();
    if (!name.len) return (CsBclRange){0, index_data.extensions.len};
    return (CsBclRange){bound(&index_data.extensions, name, false), bound(&index_data.extensions, name, true)};
}

size_t cs_bcl_extension_at(size_t position) {
    ensure_index();
    return index_data.extensions.items[position].index;
}

size_t cs_bcl_namespace_count(void) {
    ensure_index();
    return index_data.namespaces.len;
}

StrView cs_bcl_namespace_at(size_t position) {
    ensure_index();
    return str_view(&index_data.namespaces.items[position]);
}

bool cs_bcl_namespace_exists(StrView name) {
    ensure_index();
    size_t low = 0;
    size_t high = index_data.namespaces.len;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        int cmp = sv_cmp(str_view(&index_data.namespaces.items[mid]), name);
        if (cmp < 0) low = mid + 1;
        else if (cmp > 0) high = mid;
        else return true;
    }
    return false;
}
