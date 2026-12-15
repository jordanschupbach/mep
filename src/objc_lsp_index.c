#include "objc_lsp_index.h"

void objc_decl_index_init(ObjcDeclIndex *index) {
    strmap_init(&index->names, sizeof(ObjcDeclIndices));
    strmap_init(&index->containers, sizeof(ObjcDeclIndices));
}

static void free_indices(StrMap *map) {
    for (size_t i = 0; i < strmap_len(map); ++i) {
        ObjcDeclIndices *indices = strmap_value_at(map, i);
        array_free(indices);
    }
    strmap_free(map);
}

void objc_decl_index_free(ObjcDeclIndex *index) {
    free_indices(&index->names);
    free_indices(&index->containers);
}

void objc_decl_index_add(ObjcDeclIndex *index, int declaration, StrView name, StrView container) {
    ObjcDeclIndices *names = strmap_put(&index->names, name, NULL);
    array_push(names, declaration);
    if (container.len) {
        ObjcDeclIndices *members = strmap_put(&index->containers, container, NULL);
        array_push(members, declaration);
    }
}

const ObjcDeclIndices *objc_decl_index_names(const ObjcDeclIndex *index, StrView name) {
    return strmap_get(&index->names, name);
}

const ObjcDeclIndices *objc_decl_index_members(const ObjcDeclIndex *index, StrView container) {
    return strmap_get(&index->containers, container);
}

void objc_member_hits_add(ObjcMemberHits *hits, ObjcMemberHit hit) { array_push(hits, hit); }

static void report_members(ObjcMemberLookup lookup, const ObjcMemberHits *hits, StrMap *reported) {
    // First visit documented declarations, in file order, then undocumented ones.
    Str key = STR_INIT;
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < hits->len; ++i) {
            const ObjcMemberHit *hit = &hits->items[i];
            if (hit->documented != (pass == 0)) continue;
            str_clear(&key);
            str_push(&key, hit->class_member ? '+' : '-');
            str_append(&key, hit->kind);
            str_append(&key, hit->name);
            bool added;
            strmap_put(reported, str_view(&key), &added);
            if (added) lookup.visit(lookup.context, hit);
        }
    }
    str_free(&key);
}

void objc_walk_members(StrView container, ObjcMemberLookup lookup) {
    StrMap visited, reported;
    strmap_init(&visited, sizeof(bool));
    strmap_init(&reported, sizeof(bool));
    StrList queue = STRLIST_INIT;
    strlist_push(&queue, container);
    ObjcMemberHits hits = ARRAY_INIT;
    for (size_t i = 0; i < queue.len && i < 64; ++i) {
        const StrView owner = str_view(&queue.items[i]);
        if (!owner.len) continue;
        bool added;
        strmap_put(&visited, owner, &added);
        if (!added) continue;

        hits.len = 0;
        lookup.collect(lookup.context, owner, &hits);
        report_members(lookup, &hits, &reported);
        const bool known = lookup.parents(lookup.context, owner, &queue);
        if (!known && i + 1 == queue.len && !sv_eq_cstr(owner, "NSObject")) strlist_push_cstr(&queue, "NSObject");
    }
    array_free(&hits);
    strlist_free(&queue);
    strmap_free(&reported);
    strmap_free(&visited);
}
