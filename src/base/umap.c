#include "base/umap.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

// See umap.h. Each function below names the libstdc++ _Hashtable member
// it reproduces; the structure is kept step for step because the
// iteration order is a product of every one of those steps.

static size_t load8(const unsigned char *p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return (size_t)v;
}

static size_t shift_mix(size_t v) { return v ^ (v >> 47); }

size_t umap_hash_bytes(const void *ptr, size_t len) {
    // libsupc++ hash_bytes.cc, the 64-bit (__SIZEOF_SIZE_T__ == 8) branch.
    const size_t mul = (((size_t)0xc6a4a793UL) << 32UL) + (size_t)0x5bd1e995UL;
    const unsigned char *buf = (const unsigned char *)ptr;
    const size_t len_aligned = len & ~(size_t)0x7;
    const unsigned char *end = buf + len_aligned;
    size_t hash = (size_t)0xc70f6907UL ^ (len * mul);
    for (const unsigned char *p = buf; p != end; p += 8) {
        const size_t data = shift_mix(load8(p) * mul) * mul;
        hash ^= data;
        hash *= mul;
    }
    if ((len & 0x7) != 0) {
        int n = (int)(len & 0x7);
        size_t data = 0;
        --n;
        do data = (data << 8) + end[n];
        while (--n >= 0);
        hash ^= data;
        hash *= mul;
    }
    hash = shift_mix(hash) * mul;
    hash = shift_mix(hash);
    return hash;
}

// __prime_list from index 6 on (std::lower_bound starts there), as far as
// any map here can grow.
static const unsigned long long kPrimes[] = {17ul, 19ul, 23ul, 29ul, 31ul, 37ul,41ul, 43ul, 47ul, 53ul, 59ul, 61ul,67ul, 71ul, 73ul, 79ul, 83ul, 89ul,97ul, 103ul, 109ul, 113ul, 127ul, 137ul,139ul, 149ul, 157ul, 167ul, 179ul, 193ul,199ul, 211ul, 227ul, 241ul, 257ul, 277ul,293ul, 313ul, 337ul, 359ul, 383ul, 409ul,439ul, 467ul, 503ul, 541ul, 577ul, 619ul,661ul, 709ul, 761ul, 823ul, 887ul, 953ul,1031ul, 1109ul, 1193ul, 1289ul, 1381ul, 1493ul,1613ul, 1741ul, 1879ul, 2029ul, 2179ul, 2357ul,2549ul, 2753ul, 2971ul, 3209ul, 3469ul, 3739ul,4027ul, 4349ul, 4703ul, 5087ul, 5503ul, 5953ul,6427ul, 6949ul, 7517ul, 8123ul, 8783ul, 9497ul,10273ul, 11113ul, 12011ul, 12983ul, 14033ul, 15173ul,16411ul, 17749ul, 19183ul, 20753ul, 22447ul, 24281ul,26267ul, 28411ul, 30727ul, 33223ul, 35933ul, 38873ul,42043ul, 45481ul, 49201ul, 53201ul, 57557ul, 62233ul,67307ul, 72817ul, 78779ul, 85229ul, 92203ul, 99733ul,107897ul, 116731ul, 126271ul, 136607ul, 147793ul, 159871ul,172933ul, 187091ul, 202409ul, 218971ul, 236897ul, 256279ul,277261ul, 299951ul, 324503ul, 351061ul, 379787ul, 410857ul,444487ul, 480881ul, 520241ul, 562841ul, 608903ul, 658753ul,712697ul, 771049ul, 834181ul, 902483ul, 976369ul, 1056323ul,1142821ul, 1236397ul, 1337629ul, 1447153ul, 1565659ul, 1693859ul,1832561ul, 1982627ul, 2144977ul, 2320627ul, 2510653ul, 2716249ul,2938679ul, 3179303ul, 3439651ul, 3721303ul, 4026031ul, 4355707ul,4712381ul, 5098259ul, 5515729ul, 5967347ul, 6456007ul, 6984629ul,7556579ul, 8175383ul, 8844859ul, 9569143ul, 10352717ul, 11200489ul,12117689ul, 13109983ul, 14183539ul, 15345007ul, 16601593ul, 17961079ul,19431899ul, 21023161ul, 22744717ul, 24607243ul, 26622317ul, 28802401ul,31160981ul, 33712729ul, 36473443ul, 39460231ul, 42691603ul, 46187573ul,49969847ul, 54061849ul, 58488943ul, 63278561ul, 68460391ul, 74066549ul,80131819ul, 86693767ul, 93793069ul, 101473717ul, 109783337ul, 118773397ul,128499677ul, 139022417ul, 150406843ul, 162723577ul, 176048909ul, 190465427ul,206062531ul, 222936881ul, 241193053ul, 260944219ul, 282312799ul, 305431229ul,330442829ul, 357502601ul, 386778277ul, 418451333ul, 452718089ul, 489790921ul,529899637ul, 573292817ul, 620239453ul, 671030513ul, 725980837ul, 785430967ul,849749479ul, 919334987ul, 994618837ul, 1076067617ul, 1164186217ul, 1259520799ul,1362662261ul, 1474249943ul, 1594975441ul, 1725587117ul, 1866894511ul, 2019773507ul,2185171673ul, 2364114217ul, 2557710269ul, 2767159799ul, 2993761039ul, 3238918481ul,3504151727ul, 3791104843ul, 4101556399ul, 4294967291ul, 6442450933ul, 8589934583ul,12884901857ul, 17179869143ul, 25769803693ul, 34359738337ul, 51539607367ul, 68719476731ul,};
#define PRIME_COUNT (sizeof kPrimes / sizeof kPrimes[0])

// _Prime_rehash_policy::_M_next_bkt (max load factor 1.0).
static size_t next_bkt(UMap *m, size_t n) {
    static const unsigned char kFast[] = {2, 2, 2, 3, 5, 5, 7, 7, 11, 11, 11, 11, 13, 13};
    if (n < sizeof kFast) {
        if (n == 0) return 1;
        m->next_resize = (size_t)floor((double)kFast[n]);
        return kFast[n];
    }
    size_t lo = 0, hi = PRIME_COUNT;
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        if (kPrimes[mid] < n) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= PRIME_COUNT) lo = PRIME_COUNT - 1;
    m->next_resize = (size_t)floor((double)kPrimes[lo]);
    return (size_t)kPrimes[lo];
}

static size_t bucket_count(const UMap *m) { return m->bucket_count ? m->bucket_count : 1; }

static void ensure_storage(UMap *m) {
    if (!m->before_begin) m->before_begin = xcalloc(1, sizeof *m->before_begin);
    if (!m->buckets) {
        m->bucket_count = bucket_count(m);
        m->buckets = xcalloc(m->bucket_count, sizeof *m->buckets);
    }
}

// _M_rehash_aux(n, true_type): relink every node into `n` fresh buckets.
static void rehash(UMap *m, size_t n) {
    UMapNode **nb = xcalloc(n, sizeof *nb);
    UMapNode *bb = m->before_begin;
    UMapNode *p = bb->next;
    bb->next = NULL;
    size_t bbegin_bkt = 0;
    while (p) {
        UMapNode *next = p->next;
        const size_t bkt = p->hash % n;
        if (!nb[bkt]) {
            p->next = bb->next;
            bb->next = p;
            nb[bkt] = bb;
            if (p->next) nb[bbegin_bkt] = p;
            bbegin_bkt = bkt;
        } else {
            p->next = nb[bkt]->next;
            nb[bkt]->next = p;
        }
        p = next;
    }
    free(m->buckets);
    m->buckets = nb;
    m->bucket_count = n;
}

void umap_init(UMap *m) { memset(m, 0, sizeof *m); }

static void free_node(UMapNode *n) {
    str_free(&n->key);
    str_free(&n->value);
    free(n);
}

void umap_clear(UMap *m) {
    if (!m->before_begin) return;
    UMapNode *p = m->before_begin->next;
    while (p) {
        UMapNode *next = p->next;
        free_node(p);
        p = next;
    }
    m->before_begin->next = NULL;
    if (m->buckets) memset(m->buckets, 0, bucket_count(m) * sizeof *m->buckets);
    m->size = 0;
}

void umap_free(UMap *m) {
    umap_clear(m);
    free(m->before_begin);
    free(m->buckets);
    memset(m, 0, sizeof *m);
}

// _M_assign_elements + _M_assign: same bucket count, policy state and node order.
void umap_assign(UMap *dst, const UMap *src) {
    if (dst == src) return;
    umap_clear(dst);
    const size_t n = bucket_count(src);
    if (bucket_count(dst) != n || !dst->buckets) {
        free(dst->buckets);
        dst->buckets = xcalloc(n, sizeof *dst->buckets);
        dst->bucket_count = n;
    }
    if (!dst->before_begin) dst->before_begin = xcalloc(1, sizeof *dst->before_begin);
    dst->size = src->size;
    dst->next_resize = src->next_resize;
    UMapNode *prev = dst->before_begin;
    for (UMapNode *s = umap_first(src); s; s = s->next) {
        UMapNode *d = xcalloc(1, sizeof *d);
        d->key = str_from(str_view(&s->key));
        d->value = str_from(str_view(&s->value));
        d->hash = s->hash;
        prev->next = d;
        const size_t bkt = d->hash % n;
        if (!dst->buckets[bkt]) dst->buckets[bkt] = prev;
        prev = d;
    }
}

void umap_move(UMap *dst, UMap *src) {
    if (dst == src) return;
    umap_free(dst);
    *dst = *src;
    memset(src, 0, sizeof *src);
}

static bool node_is(const UMapNode *n, StrView key, size_t hash) {
    return n->hash == hash && sv_eq(str_view(&n->key), key);
}

// _M_find_before_node: the node before `key`'s, or NULL.
static UMapNode *find_before(const UMap *m, size_t bkt, StrView key, size_t hash) {
    if (!m->buckets) return NULL;
    UMapNode *prev = m->buckets[bkt];
    if (!prev) return NULL;
    const size_t n = bucket_count(m);
    for (UMapNode *p = prev->next;; p = p->next) {
        if (node_is(p, key, hash)) return prev;
        if (!p->next || p->next->hash % n != bkt) break;
        prev = p;
    }
    return NULL;
}

UMapNode *umap_find(const UMap *m, StrView key) {
    if (m->size == 0) return NULL;
    // libstdc++'s small-size path (__small_size_threshold, 20 for a hash
    // that isn't "fast"): a plain scan, no hashing. Same answer either way;
    // element attribute maps are almost always this small.
    if (m->size <= 20) {
        for (UMapNode *n = umap_first(m); n; n = n->next)
            if (n->key.len == key.len && (key.len == 0 || memcmp(n->key.ptr, key.ptr, key.len) == 0)) return n;
        return NULL;
    }
    const size_t hash = umap_hash_bytes(key.ptr, key.len);
    UMapNode *prev = find_before(m, hash % bucket_count(m), key, hash);
    return prev ? prev->next : NULL;
}

Str *umap_get(const UMap *m, StrView key) {
    UMapNode *n = umap_find(m, key);
    return n ? &n->value : NULL;
}

StrView umap_get_view(const UMap *m, StrView key) {
    UMapNode *n = umap_find(m, key);
    return n ? str_view(&n->value) : sv_make("", 0);
}

// _M_insert_unique_node: maybe grow (_M_need_rehash), then
// _M_insert_bucket_begin.
static UMapNode *insert_new(UMap *m, StrView key, size_t hash) {
    ensure_storage(m);
    size_t n_bkt = bucket_count(m);
    if (m->size + 1 > m->next_resize) {
        const size_t want = m->size + 1 > (m->next_resize ? 0 : 11) ? m->size + 1 : 11;
        const double min_bkts = (double)want / 1.0;
        if (min_bkts >= (double)n_bkt) {
            size_t a = (size_t)floor(min_bkts) + 1, b = n_bkt * 2;
            rehash(m, next_bkt(m, a > b ? a : b));
            n_bkt = m->bucket_count;
        } else {
            m->next_resize = (size_t)floor((double)n_bkt * 1.0);
        }
    }
    UMapNode *node = xcalloc(1, sizeof *node);
    node->key = str_from(key);
    node->hash = hash;
    const size_t bkt = hash % n_bkt;
    if (m->buckets[bkt]) {
        node->next = m->buckets[bkt]->next;
        m->buckets[bkt]->next = node;
    } else {
        UMapNode *bb = m->before_begin;
        node->next = bb->next;
        bb->next = node;
        if (node->next) m->buckets[node->next->hash % n_bkt] = node;
        m->buckets[bkt] = bb;
    }
    m->size++;
    return node;
}

Str *umap_put(UMap *m, StrView key, bool *added) {
    const size_t hash = umap_hash_bytes(key.ptr, key.len);
    if (m->size) {
        UMapNode *prev = find_before(m, hash % bucket_count(m), key, hash);
        if (prev) {
            if (added) *added = false;
            return &prev->next->value;
        }
    }
    if (added) *added = true;
    return &insert_new(m, key, hash)->value;
}

void umap_set(UMap *m, StrView key, StrView value) { str_set(umap_put(m, key, NULL), value); }

bool umap_insert(UMap *m, StrView key, StrView value) {
    bool added = false;
    Str *slot = umap_put(m, key, &added);
    if (added) str_set(slot, value);
    return added;
}

// _M_erase(bkt, prev, n), with _M_remove_bucket_begin.
static void erase_after(UMap *m, size_t bkt, UMapNode *prev) {
    const size_t nb = bucket_count(m);
    UMapNode *n = prev->next;
    if (prev == m->buckets[bkt]) {
        UMapNode *next = n->next;
        const size_t next_bkt = next ? next->hash % nb : 0;
        if (!next || next_bkt != bkt) {
            if (next) m->buckets[next_bkt] = m->buckets[bkt];
            if (m->buckets[bkt] == m->before_begin) m->before_begin->next = next;
            m->buckets[bkt] = NULL;
        }
    } else if (n->next) {
        const size_t next_bkt = n->next->hash % nb;
        if (next_bkt != bkt) m->buckets[next_bkt] = prev;
    }
    prev->next = n->next;
    free_node(n);
    m->size--;
}

bool umap_erase(UMap *m, StrView key) {
    if (m->size == 0) return false;
    const size_t hash = umap_hash_bytes(key.ptr, key.len);
    const size_t bkt = hash % bucket_count(m);
    UMapNode *prev = find_before(m, bkt, key, hash);
    if (!prev) return false;
    erase_after(m, bkt, prev);
    return true;
}

UMapNode *umap_erase_node(UMap *m, UMapNode *node) {
    const size_t bkt = node->hash % bucket_count(m);
    UMapNode *prev = m->buckets[bkt];
    while (prev->next != node) prev = prev->next;
    UMapNode *next = node->next;
    erase_after(m, bkt, prev);
    return next;
}
