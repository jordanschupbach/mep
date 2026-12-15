#include "c_lsp_scope.h"

#include "base/mem.h"

#include <stdlib.h>
#include <string.h>

// Completion published the native GNU string hash table's order through
// sortText. Keep that ordering across toolchains without a C++ runtime.
static uint64_t name_hash(StrView name) {
    const uint64_t multiplier = UINT64_C(0xc6a4a7935bd1e995);
    uint64_t hash = UINT64_C(0xc70f6907) ^ ((uint64_t)name.len * multiplier);
    size_t at = 0;
    while (name.len - at >= 8) {
        uint64_t word = 0;
        for (unsigned i = 0; i < 8; ++i)
            word |= (uint64_t)(unsigned char)name.ptr[at + i] << (8 * i);
        word *= multiplier;
        word ^= word >> 47;
        hash ^= word * multiplier;
        hash *= multiplier;
        at += 8;
    }
    if (at != name.len) {
        for (unsigned i = 0; at < name.len; ++at, ++i)
            hash ^= (uint64_t)(unsigned char)name.ptr[at] << (8 * i);
        hash *= multiplier;
    }
    hash ^= hash >> 47;
    hash *= multiplier;
    return hash ^ (hash >> 47);
}

typedef struct OrderNode {
    uint64_t hash;
    size_t next, previous;
} OrderNode;

typedef struct OrderList {
    OrderNode *nodes;
    size_t *buckets;
    size_t bucket_count;
    size_t head;
} OrderList;

static void prepend_to_bucket(OrderList *list, size_t index) {
    OrderNode *node = &list->nodes[index];
    size_t bucket = (size_t)(node->hash % list->bucket_count);
    size_t next = list->buckets[bucket];
    if (next == SIZE_MAX) next = list->head;
    size_t previous = next == SIZE_MAX ? SIZE_MAX : list->nodes[next].previous;
    node->previous = previous;
    node->next = next;
    if (previous == SIZE_MAX) list->head = index;
    else list->nodes[previous].next = index;
    if (next != SIZE_MAX) list->nodes[next].previous = index;
    list->buckets[bucket] = index;
}

static void reset_buckets(OrderList *list, size_t count) {
    list->buckets = xrealloc(list->buckets, xmul(count, sizeof *list->buckets));
    memset(list->buckets, 0xff, count * sizeof *list->buckets);
    list->bucket_count = count;
    size_t node = list->head;
    list->head = SIZE_MAX;
    while (node != SIZE_MAX) {
        size_t next = list->nodes[node].next;
        prepend_to_bucket(list, node);
        node = next;
    }
}

size_t *c_lsp_binding_order(const StrMap *map) {
    // Bucket counts at the default maximum load of one. The last count
    // is beyond practical document sizes and exceeds 32-bit address space.
    static const uint64_t growth[] = {
        13, 29, 59, 127, 257, 541, 1109, 2357, 5087, 10273, 20753,
        42043, 85229, 172933, 351061, 712697, 1447153, 2938679, 5967347,
        12117689, 24607243, 49969847, 101473717, 206062531, 418451333,
        849749479, 1725587117, 3504151727, UINT64_C(8589934583),
    };
    size_t count = strmap_len(map);
    if (!count) return NULL;
    size_t *order = xmalloc(xmul(count, sizeof *order));
    if (count == 1) {
        order[0] = 0;
        return order;
    }
    OrderList list = {.nodes = xmalloc(xmul(count, sizeof *list.nodes)), .head = SIZE_MAX};
    size_t grow = 0;
    for (size_t i = 0; i < count; ++i) {
        if (i == list.bucket_count) {
            uint64_t next = grow < sizeof growth / sizeof growth[0] ? growth[grow++] : count;
            reset_buckets(&list, next > SIZE_MAX ? count : (size_t)next);
        }
        list.nodes[i].hash = name_hash(strmap_key_at(map, i));
        prepend_to_bucket(&list, i);
    }
    size_t at = 0;
    for (size_t i = list.head; i != SIZE_MAX; i = list.nodes[i].next) order[at++] = i;
    free(list.nodes);
    free(list.buckets);
    return order;
}
