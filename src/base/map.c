#include "base/map.h"

#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "base/sort.h"

#define SLOT_EMPTY ((size_t)0)
#define SLOT_DELETED ((size_t)-1)
#define NOT_FOUND ((size_t)-1)

static uint64_t mix64(uint64_t x) {  // splitmix64's finalizer
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}

static void core_init(HashCore *c, size_t value_size, bool int_keys) {
    memset(c, 0, sizeof *c);
    c->value_size = value_size;
    c->int_keys = int_keys;
}

static void core_clear(HashCore *c) {
    if (!c->int_keys)
        for (size_t i = 0; i < c->len; i++) free(c->keys[i]);
    c->len = 0;
    if (c->index) memset(c->index, 0, c->index_cap * sizeof *c->index);
    c->index_used = 0;
}

static void core_free(HashCore *c) {
    core_clear(c);
    free(c->keys);
    free(c->key_lens);
    free(c->int_keys_v);
    free(c->hashes);
    free(c->values);
    free(c->index);
    core_init(c, c->value_size, c->int_keys);
}

static bool entry_matches(const HashCore *c, size_t e, uint64_t hash, const char *k, size_t klen, uint64_t ik) {
    if (c->hashes[e] != hash) return false;
    if (c->int_keys) return c->int_keys_v[e] == ik;
    return c->key_lens[e] == klen && (klen == 0 || memcmp(c->keys[e], k, klen) == 0);
}

// The index slot holding entry `e`'s mark, or holding the key's, or NOT_FOUND.
static size_t find_slot(const HashCore *c, uint64_t hash, const char *k, size_t klen, uint64_t ik) {
    if (c->index_cap == 0) return NOT_FOUND;
    const size_t mask = c->index_cap - 1;
    for (size_t s = (size_t)hash & mask, probes = 0; probes < c->index_cap; s = (s + 1) & mask, probes++) {
        size_t mark = c->index[s];
        if (mark == SLOT_EMPTY) return NOT_FOUND;
        if (mark != SLOT_DELETED && entry_matches(c, mark - 1, hash, k, klen, ik)) return s;
    }
    return NOT_FOUND;
}

static void place(HashCore *c, size_t entry) {
    const size_t mask = c->index_cap - 1;
    size_t s = (size_t)c->hashes[entry] & mask;
    while (c->index[s] != SLOT_EMPTY && c->index[s] != SLOT_DELETED) s = (s + 1) & mask;
    if (c->index[s] == SLOT_EMPTY) c->index_used++;
    c->index[s] = entry + 1;
}

static void rehash(HashCore *c, size_t want_entries) {
    size_t cap = 16;
    while (cap * 3 < want_entries * 4 + 4) cap *= 2;
    free(c->index);
    c->index = (size_t *)xcalloc(cap, sizeof *c->index);
    c->index_cap = cap;
    c->index_used = 0;
    for (size_t e = 0; e < c->len; e++) place(c, e);
}

static void grow_entries(HashCore *c) {
    if (c->len < c->cap) return;
    size_t cap = c->cap ? c->cap * 2 : 8;
    if (c->int_keys) {
        c->int_keys_v = (uint64_t *)xrealloc(c->int_keys_v, xmul(cap, sizeof *c->int_keys_v));
    } else {
        c->keys = (char **)xrealloc(c->keys, xmul(cap, sizeof *c->keys));
        c->key_lens = (size_t *)xrealloc(c->key_lens, xmul(cap, sizeof *c->key_lens));
    }
    c->hashes = (uint64_t *)xrealloc(c->hashes, xmul(cap, sizeof *c->hashes));
    c->values = (unsigned char *)xrealloc(c->values, xmul(cap, c->value_size ? c->value_size : 1));
    c->cap = cap;
}

static void *value_at(const HashCore *c, size_t e) { return c->values + e * c->value_size; }

static void *core_get(const HashCore *c, uint64_t hash, const char *k, size_t klen, uint64_t ik) {
    size_t s = find_slot(c, hash, k, klen, ik);
    return s == NOT_FOUND ? NULL : value_at(c, c->index[s] - 1);
}

static void *core_put(HashCore *c, uint64_t hash, const char *k, size_t klen, uint64_t ik, bool *added) {
    size_t s = find_slot(c, hash, k, klen, ik);
    if (s != NOT_FOUND) {
        if (added) *added = false;
        return value_at(c, c->index[s] - 1);
    }
    if ((c->index_used + 1) * 4 > c->index_cap * 3) rehash(c, c->len + 1);
    grow_entries(c);
    size_t e = c->len++;
    if (c->int_keys) {
        c->int_keys_v[e] = ik;
    } else {
        c->keys[e] = xstrndup(k, klen);
        c->key_lens[e] = klen;
    }
    c->hashes[e] = hash;
    memset(value_at(c, e), 0, c->value_size);
    place(c, e);
    if (added) *added = true;
    return value_at(c, e);
}

static bool core_remove(HashCore *c, uint64_t hash, const char *k, size_t klen, uint64_t ik, void *out) {
    size_t s = find_slot(c, hash, k, klen, ik);
    if (s == NOT_FOUND) return false;
    size_t e = c->index[s] - 1;
    if (out) memcpy(out, value_at(c, e), c->value_size);
    c->index[s] = SLOT_DELETED;
    if (!c->int_keys) free(c->keys[e]);
    size_t last = c->len - 1;
    if (e != last) {
        // Move the last entry into the hole and repoint its index slot.
        size_t ls = find_slot(c, c->hashes[last], c->int_keys ? NULL : c->keys[last],
                              c->int_keys ? 0 : c->key_lens[last], c->int_keys ? c->int_keys_v[last] : 0);
        if (c->int_keys) {
            c->int_keys_v[e] = c->int_keys_v[last];
        } else {
            c->keys[e] = c->keys[last];
            c->key_lens[e] = c->key_lens[last];
        }
        c->hashes[e] = c->hashes[last];
        memcpy(value_at(c, e), value_at(c, last), c->value_size);
        c->index[ls] = e + 1;
    }
    c->len--;
    return true;
}

// --- StrMap ------------------------------------------------------------------

void strmap_init(StrMap *m, size_t value_size) { core_init(&m->core, value_size, false); }
void strmap_free(StrMap *m) { core_free(&m->core); }
void strmap_clear(StrMap *m) { core_clear(&m->core); }

void *strmap_get(const StrMap *m, StrView key) { return core_get(&m->core, sv_hash(key), key.ptr, key.len, 0); }

void *strmap_put(StrMap *m, StrView key, bool *added) {
    return core_put(&m->core, sv_hash(key), key.ptr, key.len, 0, added);
}

bool strmap_remove(StrMap *m, StrView key, void *out) {
    return core_remove(&m->core, sv_hash(key), key.ptr, key.len, 0, out);
}

StrView strmap_key_at(const StrMap *m, size_t i) { return sv_make(m->core.keys[i], m->core.key_lens[i]); }
void *strmap_value_at(const StrMap *m, size_t i) { return value_at(&m->core, i); }

static int cmp_str_entries(const void *a, const void *b, void *ctx) {
    const StrMap *m = (const StrMap *)ctx;
    return sv_cmp(strmap_key_at(m, *(const size_t *)a), strmap_key_at(m, *(const size_t *)b));
}

static size_t *identity_order(size_t n) {
    size_t *order = (size_t *)xmalloc(xmul(n, sizeof *order));
    for (size_t i = 0; i < n; i++) order[i] = i;
    return order;
}

size_t *strmap_sorted_order(const StrMap *m) {
    size_t *order = identity_order(m->core.len);
    sort_stable(order, m->core.len, sizeof *order, cmp_str_entries, (void *)m);
    return order;
}

// --- IntMap ------------------------------------------------------------------

void intmap_init(IntMap *m, size_t value_size) { core_init(&m->core, value_size, true); }
void intmap_free(IntMap *m) { core_free(&m->core); }
void intmap_clear(IntMap *m) { core_clear(&m->core); }

void *intmap_get(const IntMap *m, uint64_t key) { return core_get(&m->core, mix64(key), NULL, 0, key); }
void *intmap_put(IntMap *m, uint64_t key, bool *added) { return core_put(&m->core, mix64(key), NULL, 0, key, added); }
bool intmap_remove(IntMap *m, uint64_t key, void *out) { return core_remove(&m->core, mix64(key), NULL, 0, key, out); }

uint64_t intmap_key_at(const IntMap *m, size_t i) { return m->core.int_keys_v[i]; }
void *intmap_value_at(const IntMap *m, size_t i) { return value_at(&m->core, i); }

static int cmp_int_entries(const void *a, const void *b, void *ctx) {
    const IntMap *m = (const IntMap *)ctx;
    uint64_t x = intmap_key_at(m, *(const size_t *)a), y = intmap_key_at(m, *(const size_t *)b);
    return x < y ? -1 : x > y ? 1 : 0;
}

size_t *intmap_sorted_order(const IntMap *m) {
    size_t *order = identity_order(m->core.len);
    sort_stable(order, m->core.len, sizeof *order, cmp_int_entries, (void *)m);
    return order;
}
