// The JS engine's garbage collector: non-moving, mark-sweep, conservative.
//
// Cells come from 64 KB pages, each holding cells of one size class and one
// kind (scanned or atomic); anything over 16 KB gets its own run of pages.
// A page table (hash of address >> 16) turns any word into "which cell, if
// any, does this point into" -- interior pointers resolve to their cell,
// and every cell is allocated one byte longer than asked so a one-past-the-
// end pointer still does.
//
// Roots: registered ranges (the runtime/interpreter structs, the per-
// document event state), the native C stack from the collector's own frame
// up to the marker the outermost js_gc_enter() recorded, the registers
// (spilled into a jmp_buf on that stack by setjmp), and every coroutine
// stack: those on the active resume chain unconditionally, a suspended one
// for as long as its coroutine record is itself reachable (marked to a
// fixpoint, so an abandoned generator's stack does not keep itself alive).
//
// A collection starts at allocation time once what was allocated since the
// last one exceeds max(8 MB, live bytes). Under __EMSCRIPTEN__ a stack
// scan cannot see wasm locals, so there collections only happen in
// js_gc_enter/js_gc_leave with no engine frame live (the wasm build has no
// coroutines); strings concatenate as ropes so a long-running script that
// never reaches such a point still builds strings in linear memory.
//
// Nothing the collector does is observable to scripts: there are no weak
// references, and finalizers only release malloc'd resources.

#include <setjmp.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "js_engine_internal.h"

#if defined(_WIN32)
#include <malloc.h>
#endif

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define JS_GC_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define JS_GC_ASAN 1
#endif
#if defined(JS_GC_ASAN)
#include <sanitizer/asan_interface.h>
#if defined(_MSC_VER) && !defined(__clang__)
#define JS_GC_NO_ASAN __declspec(no_sanitize_address)
#else
#define JS_GC_NO_ASAN __attribute__((no_sanitize("address")))
#endif
#define JS_GC_POISON(p, n) ASAN_POISON_MEMORY_REGION((p), (n))
#define JS_GC_UNPOISON(p, n) ASAN_UNPOISON_MEMORY_REGION((p), (n))
#else
#define JS_GC_NO_ASAN
#define JS_GC_POISON(p, n) ((void)0)
#define JS_GC_UNPOISON(p, n) ((void)0)
#endif

#ifndef JS_GC_STRESS
#define JS_GC_STRESS 0
#endif

#define GC_PAGE_SHIFT 16
#define GC_PAGE_SIZE ((size_t)1 << GC_PAGE_SHIFT)
#define GC_MAX_SMALL 16384
#define GC_FIN_HEADER 16

enum { CELL_ALLOC = 1, CELL_MARK = 2, CELL_FIN = 4 };

static const uint32_t kClassSizes[] = {16,   32,   48,   64,   80,   96,   112,  128,  160,  192,   224,   256,
                                       320,  384,  448,  512,  640,  768,  896,  1024, 1280, 1536,  1792,  2048,
                                       2560, 3072, 3584, 4096, 5120, 6144, 8192, 10240, 12288, 16384};
#define GC_NCLASSES (sizeof(kClassSizes) / sizeof(kClassSizes[0]))

typedef struct GcPage {
    char *base;
    size_t cell_size;  // small: the class size; large: the whole allocation
    uint32_t ncells;
    uint32_t nfree;
    uint32_t free_head;  // index + 1 of the first free cell, 0 = none
    uint32_t npages;     // pages spanned (large objects)
    int cls;             // class index, -1 for a large object
    bool atomic;
    bool in_avail;
    uint8_t *flags;  // per cell: CELL_*
    struct GcPage *next_avail;
} GcPage;

typedef struct GcRoot {
    char *start;
    size_t len;
} GcRoot;

typedef struct GcCoroutine {
    void *owner;
    JsStackSeg *seg;
    bool scanned;
} GcCoroutine;

typedef struct GcHeap {
    // page table: open addressing on address >> GC_PAGE_SHIFT
    uintptr_t *keys;  // 0 empty, 1 deleted, else key + 2
    GcPage **vals;
    size_t table_cap, table_used;
    GcPage **pages;  // every page/large descriptor
    size_t npages, pages_cap;
    GcPage *avail[GC_NCLASSES][2];
    GcRoot *roots;
    size_t nroots, roots_cap;
    GcCoroutine *coroutines;
    size_t ncoroutines, coroutines_cap;
    void **mark_stack;
    size_t mark_len, mark_cap;
    size_t allocated_since;
    size_t live_bytes;
    size_t heap_bytes;
    size_t collections;
    unsigned stress;
    unsigned stress_count;
    int depth;
    bool collecting;
    JsStackSeg main_seg;
    JsStackSeg *current;
} GcHeap;

MEP_TLS_DEFINE(static, GcHeap, g_heap)
#ifdef __TINYC__
#define g_heap (*g_heap_slot())
#endif

static GcHeap *heap(void) {
    GcHeap *h = &g_heap;
    if (!h->current) {
        h->current = &h->main_seg;
        h->stress = JS_GC_STRESS;
    }
    return h;
}

// ---- page table -------------------------------------------------------------

static size_t table_hash(uintptr_t key) { return (size_t)(key * 0x9E3779B97F4A7C15ull >> 17); }

static void table_insert_raw(GcHeap *h, uintptr_t key, GcPage *page) {
    size_t mask = h->table_cap - 1, i = table_hash(key) & mask;
    while (h->keys[i] > 1) i = (i + 1) & mask;
    if (h->keys[i] == 0) h->table_used++;
    h->keys[i] = key + 2;
    h->vals[i] = page;
}

static void table_grow(GcHeap *h) {
    uintptr_t *old_keys = h->keys;
    GcPage **old_vals = h->vals;
    size_t old_cap = h->table_cap;
    size_t live = 0;
    for (size_t i = 0; i < old_cap; i++)
        if (old_keys[i] > 1) live++;
    size_t cap = 64;
    while (cap < (live + 1) * 4) cap *= 2;
    h->keys = (uintptr_t *)xcalloc(cap, sizeof(uintptr_t));
    h->vals = (GcPage **)xcalloc(cap, sizeof(GcPage *));
    h->table_cap = cap;
    h->table_used = 0;
    for (size_t i = 0; i < old_cap; i++)
        if (old_keys[i] > 1) table_insert_raw(h, old_keys[i] - 2, old_vals[i]);
    free(old_keys);
    free(old_vals);
}

static void table_insert(GcHeap *h, uintptr_t key, GcPage *page) {
    if ((h->table_used + 1) * 2 > h->table_cap) table_grow(h);
    table_insert_raw(h, key, page);
}

static void table_remove(GcHeap *h, uintptr_t key) {
    if (!h->table_cap) return;
    size_t mask = h->table_cap - 1, i = table_hash(key) & mask;
    while (h->keys[i] != 0) {
        if (h->keys[i] == key + 2) {
            h->keys[i] = 1;
            h->vals[i] = NULL;
            return;
        }
        i = (i + 1) & mask;
    }
}

static GcPage *table_find(const GcHeap *h, uintptr_t key) {
    if (!h->table_cap) return NULL;
    size_t mask = h->table_cap - 1, i = table_hash(key) & mask;
    while (h->keys[i] != 0) {
        if (h->keys[i] == key + 2) return h->vals[i];
        i = (i + 1) & mask;
    }
    return NULL;
}

// ---- pages ------------------------------------------------------------------

static void *aligned_pages(size_t bytes) {
    void *p = NULL;
#if defined(_WIN32)
    p = _aligned_malloc(bytes, GC_PAGE_SIZE);
    if (!p) abort();
#else
    if (posix_memalign(&p, GC_PAGE_SIZE, bytes) != 0) abort();
#endif
    return p;
}

static void free_pages(void *p) {
#if defined(_WIN32)
    _aligned_free(p);
#else
    free(p);
#endif
}

static void pages_push(GcHeap *h, GcPage *page) {
    if (h->npages == h->pages_cap) {
        h->pages_cap = h->pages_cap ? h->pages_cap * 2 : 64;
        h->pages = (GcPage **)xrealloc(h->pages, h->pages_cap * sizeof(GcPage *));
    }
    h->pages[h->npages++] = page;
}

static GcPage *page_new_small(GcHeap *h, int cls, bool atomic) {
    GcPage *page = (GcPage *)xcalloc(1, sizeof(GcPage));
    page->base = (char *)aligned_pages(GC_PAGE_SIZE);
    page->cell_size = kClassSizes[cls];
    page->ncells = (uint32_t)(GC_PAGE_SIZE / page->cell_size);
    page->nfree = page->ncells;
    page->npages = 1;
    page->cls = cls;
    page->atomic = atomic;
    page->flags = (uint8_t *)xcalloc(page->ncells, 1);
    // Thread the free list through the cells, lowest first.
    for (uint32_t i = 0; i < page->ncells; i++) {
        uint32_t next = i + 1 < page->ncells ? i + 2 : 0;
        memcpy(page->base + (size_t)i * page->cell_size, &next, sizeof next);
    }
    page->free_head = 1;
    JS_GC_POISON(page->base, GC_PAGE_SIZE);
    table_insert(h, (uintptr_t)page->base >> GC_PAGE_SHIFT, page);
    pages_push(h, page);
    h->heap_bytes += GC_PAGE_SIZE;
    return page;
}

static void page_destroy(GcHeap *h, GcPage *page) {
    for (uint32_t i = 0; i < page->npages; i++) table_remove(h, ((uintptr_t)page->base >> GC_PAGE_SHIFT) + i);
    JS_GC_UNPOISON(page->base, (size_t)page->npages * GC_PAGE_SIZE);
    free_pages(page->base);
    h->heap_bytes -= (size_t)page->npages * GC_PAGE_SIZE;
    free(page->flags);
    free(page);
}

static void avail_add(GcHeap *h, GcPage *page) {
    if (page->in_avail || page->cls < 0) return;
    page->in_avail = true;
    page->next_avail = h->avail[page->cls][page->atomic];
    h->avail[page->cls][page->atomic] = page;
}

// ---- lookup -----------------------------------------------------------------

// The cell `p` points into (its start), with its page, or NULL.
static char *cell_of(const GcHeap *h, uintptr_t p, GcPage **page_out, uint32_t *index_out) {
    GcPage *page = table_find(h, p >> GC_PAGE_SHIFT);
    if (!page) return NULL;
    uintptr_t base = (uintptr_t)page->base;
    if (p < base) return NULL;
    if (page->cls < 0) {
        if (p >= base + page->cell_size || !(page->flags[0] & CELL_ALLOC)) return NULL;
        *page_out = page;
        *index_out = 0;
        return page->base;
    }
    size_t index = (size_t)(p - base) / page->cell_size;
    if (index >= page->ncells || !(page->flags[index] & CELL_ALLOC)) return NULL;
    *page_out = page;
    *index_out = (uint32_t)index;
    return page->base + index * page->cell_size;
}

// ---- marking ----------------------------------------------------------------

static void mark_push(GcHeap *h, void *cell) {
    if (h->mark_len == h->mark_cap) {
        h->mark_cap = h->mark_cap ? h->mark_cap * 2 : 1024;
        h->mark_stack = (void **)xrealloc(h->mark_stack, h->mark_cap * sizeof(void *));
    }
    h->mark_stack[h->mark_len++] = cell;
}

static void mark_word(GcHeap *h, uintptr_t word) {
    GcPage *page;
    uint32_t index;
    char *cell = cell_of(h, word, &page, &index);
    if (!cell || (page->flags[index] & CELL_MARK)) return;
    page->flags[index] |= CELL_MARK;
    h->live_bytes += page->cell_size;
    if (!page->atomic) mark_push(h, cell);
}

JS_GC_NO_ASAN static void mark_range(GcHeap *h, const char *lo, const char *hi) {
    uintptr_t start = ((uintptr_t)lo + sizeof(void *) - 1) & ~(uintptr_t)(sizeof(void *) - 1);
    for (uintptr_t p = start; p + sizeof(void *) <= (uintptr_t)hi; p += sizeof(void *)) {
        uintptr_t word;
        memcpy(&word, (const void *)p, sizeof word);
        mark_word(h, word);
    }
}

static void mark_drain(GcHeap *h) {
    while (h->mark_len) {
        char *cell = (char *)h->mark_stack[--h->mark_len];
        GcPage *page;
        uint32_t index;
        if (!cell_of(h, (uintptr_t)cell, &page, &index)) continue;
        mark_range(h, cell, cell + page->cell_size);
    }
}

static bool seg_in_chain(const GcHeap *h, const JsStackSeg *seg) {
    for (const JsStackSeg *s = h->current; s; s = s->resumer)
        if (s == seg) return true;
    return false;
}

JS_GC_NO_ASAN JS_NOINLINE static void mark_stack_and_roots(GcHeap *h, bool scan_stack) {
    jmp_buf regs;
    memset(&regs, 0, sizeof regs);
    (void)setjmp(regs);
    if (scan_stack) {
        volatile char here = 0;
        const char *sp = (const char *)&here;
        mark_range(h, (const char *)&regs, (const char *)&regs + sizeof regs);
        if (h->current->top && sp < h->current->top) mark_range(h, sp, h->current->top);
        for (JsStackSeg *s = h->current->resumer; s; s = s->resumer)
            if (s->top && s->saved_sp && s->saved_sp < s->top) mark_range(h, s->saved_sp, s->top);
    }
    for (size_t i = 0; i < h->nroots; i++) mark_range(h, h->roots[i].start, h->roots[i].start + h->roots[i].len);
    // A coroutine running (on the chain) keeps its record: its registers
    // may be saved inside that record's ucontext.
    for (size_t i = 0; i < h->ncoroutines; i++) {
        h->coroutines[i].scanned = false;
        if (scan_stack && seg_in_chain(h, h->coroutines[i].seg)) {
            mark_word(h, (uintptr_t)h->coroutines[i].owner);
            h->coroutines[i].scanned = true;
        }
    }
    mark_drain(h);
    // Suspended coroutines: their stacks are live exactly when their record is.
    for (bool progress = true; progress;) {
        progress = false;
        for (size_t i = 0; i < h->ncoroutines; i++) {
            GcCoroutine *co = &h->coroutines[i];
            if (co->scanned) continue;
            GcPage *page;
            uint32_t index;
            char *cell = cell_of(h, (uintptr_t)co->owner, &page, &index);
            if (cell && !(page->flags[index] & CELL_MARK)) continue;
            co->scanned = true;
            progress = true;
            if (co->seg->saved_sp && co->seg->top && co->seg->saved_sp < co->seg->top) mark_range(h, co->seg->saved_sp, co->seg->top);
            mark_drain(h);
        }
    }
}

// ---- sweeping ---------------------------------------------------------------

static void run_finalizer(char *cell) {
    JsFinalizer fin;
    memcpy(&fin, cell, sizeof fin);
    if (fin) fin(cell + GC_FIN_HEADER);
}

static void sweep(GcHeap *h, bool everything) {
    // Finalizers first (they may read other cells, which are all still intact).
    for (size_t i = 0; i < h->npages; i++) {
        GcPage *page = h->pages[i];
        for (uint32_t c = 0; c < page->ncells; c++) {
            uint8_t f = page->flags[c];
            if ((f & CELL_ALLOC) && (f & CELL_FIN) && (everything || !(f & CELL_MARK))) run_finalizer(page->base + (size_t)c * page->cell_size);
        }
    }
    for (int cls = 0; cls < (int)GC_NCLASSES; cls++) h->avail[cls][0] = h->avail[cls][1] = NULL;
    size_t kept = 0;
    for (size_t i = 0; i < h->npages; i++) {
        GcPage *page = h->pages[i];
        page->in_avail = false;
        uint32_t used = 0;
        for (uint32_t c = 0; c < page->ncells; c++) {
            uint8_t f = page->flags[c];
            if (!(f & CELL_ALLOC)) continue;
            if (!everything && (f & CELL_MARK)) {
                page->flags[c] = (uint8_t)(f & ~CELL_MARK);
                used++;
                continue;
            }
            char *cell = page->base + (size_t)c * page->cell_size;
            page->flags[c] = 0;
            if (page->cls >= 0) {
                memcpy(cell, &page->free_head, sizeof page->free_head);
                page->free_head = c + 1;
                page->nfree++;
                JS_GC_POISON(cell + sizeof(uint32_t), page->cell_size - sizeof(uint32_t));
            }
        }
        if (used == 0) {
            page_destroy(h, page);
            continue;
        }
        h->pages[kept++] = page;
        if (page->cls >= 0 && page->nfree) avail_add(h, page);
    }
    h->npages = kept;
}

static void collect(GcHeap *h, bool scan_stack) {
    if (h->collecting) return;
    h->collecting = true;
    h->live_bytes = 0;
    mark_stack_and_roots(h, scan_stack);
    sweep(h, false);
    h->allocated_since = 0;
    h->collections++;
    h->collecting = false;
}

static bool may_scan_stack(const GcHeap *h) {
#if defined(__EMSCRIPTEN__)
    (void)h;
    return false;
#else
    return h->depth > 0 && h->main_seg.top != NULL;
#endif
}

static size_t threshold(const GcHeap *h) {
    size_t floor_bytes = (size_t)8 << 20;
    return h->live_bytes > floor_bytes ? h->live_bytes : floor_bytes;
}

static void maybe_collect(GcHeap *h) {
    if (h->collecting || !may_scan_stack(h)) return;
    if (h->stress) {
        if (++h->stress_count >= h->stress) {
            h->stress_count = 0;
            collect(h, true);
        }
        return;
    }
    if (h->allocated_since > threshold(h)) collect(h, true);
}

// ---- allocation -------------------------------------------------------------

static int class_for(size_t size) {
    for (int i = 0; i < (int)GC_NCLASSES; i++)
        if (kClassSizes[i] >= size) return i;
    return -1;
}

static char *alloc_raw(GcHeap *h, size_t size, bool atomic, uint8_t extra_flags) {
    maybe_collect(h);
    size += 1;  // a one-past-the-end pointer still resolves to this cell
    int cls = size <= GC_MAX_SMALL ? class_for(size) : -1;
    char *cell;
    GcPage *page;
    if (cls >= 0) {
        page = h->avail[cls][atomic];
        while (page && page->nfree == 0) {
            page->in_avail = false;
            page = page->next_avail;
            h->avail[cls][atomic] = page;
        }
        if (!page) {
            page = page_new_small(h, cls, atomic);
            avail_add(h, page);
        }
        uint32_t index = page->free_head - 1;
        cell = page->base + (size_t)index * page->cell_size;
        JS_GC_UNPOISON(cell, page->cell_size);
        uint32_t next;
        memcpy(&next, cell, sizeof next);
        page->free_head = next;
        page->nfree--;
        page->flags[index] = (uint8_t)(CELL_ALLOC | extra_flags);
        memset(cell, 0, page->cell_size);
        if (page->nfree == 0) {
            h->avail[cls][atomic] = page->next_avail;
            page->in_avail = false;
        }
    } else {
        size_t npages = (size + GC_PAGE_SIZE - 1) / GC_PAGE_SIZE;
        page = (GcPage *)xcalloc(1, sizeof(GcPage));
        page->base = (char *)aligned_pages(npages * GC_PAGE_SIZE);
        page->cell_size = npages * GC_PAGE_SIZE;
        page->ncells = 1;
        page->npages = (uint32_t)npages;
        page->cls = -1;
        page->atomic = atomic;
        page->flags = (uint8_t *)xcalloc(1, 1);
        page->flags[0] = (uint8_t)(CELL_ALLOC | extra_flags);
        for (size_t i = 0; i < npages; i++) table_insert(h, ((uintptr_t)page->base >> GC_PAGE_SHIFT) + i, page);
        pages_push(h, page);
        h->heap_bytes += page->cell_size;
        cell = page->base;
        memset(cell, 0, page->cell_size);
    }
    h->allocated_since += page->cell_size;
    return cell;
}

void *js_gc_alloc(size_t size, int flags) { return alloc_raw(heap(), size, (flags & JS_GC_ATOMIC) != 0, 0); }

void *js_gc_alloc_finalized(size_t size, JsFinalizer fin) {
    char *cell = alloc_raw(heap(), size + GC_FIN_HEADER, false, CELL_FIN);
    memcpy(cell, &fin, sizeof fin);
    return cell + GC_FIN_HEADER;
}

size_t js_gc_size(const void *cell) {
    GcHeap *h = heap();
    GcPage *page;
    uint32_t index;
    char *start = cell_of(h, (uintptr_t)cell, &page, &index);
    if (!start) return 0;
    return page->cell_size - 1 - (size_t)((const char *)cell - start);
}

void *js_gc_realloc(void *cell, size_t size, int flags) {
    if (cell) {
        size_t have = js_gc_size(cell);
        if (have >= size) return cell;
        char *fresh = (char *)js_gc_alloc(size, flags);
        memcpy(fresh, cell, have);
        return fresh;
    }
    return js_gc_alloc(size, flags);
}

// ---- roots, entries, coroutines ---------------------------------------------

void js_gc_add_root(void *start, size_t len) {
    GcHeap *h = heap();
    if (h->nroots == h->roots_cap) {
        h->roots_cap = h->roots_cap ? h->roots_cap * 2 : 16;
        h->roots = (GcRoot *)xrealloc(h->roots, h->roots_cap * sizeof(GcRoot));
    }
    h->roots[h->nroots].start = (char *)start;
    h->roots[h->nroots].len = len;
    h->nroots++;
}

void js_gc_remove_root(void *start) {
    GcHeap *h = heap();
    for (size_t i = h->nroots; i-- > 0;) {
        if (h->roots[i].start == (char *)start) {
            memmove(h->roots + i, h->roots + i + 1, (h->nroots - i - 1) * sizeof(GcRoot));
            h->nroots--;
            break;
        }
    }
    js_gc_teardown_if_unrooted();
}

void js_gc_teardown_if_unrooted(void) {
    GcHeap *h = heap();
    if (h->nroots != 0 || h->depth != 0 || h->collecting) return;
    if (h->npages == 0) return;
    h->collecting = true;
    sweep(h, true);
    h->collecting = false;
    h->live_bytes = 0;
    h->allocated_since = 0;
    free(h->pages);
    h->pages = NULL;
    h->npages = h->pages_cap = 0;
    free(h->keys);
    free(h->vals);
    h->keys = NULL;
    h->vals = NULL;
    h->table_cap = h->table_used = 0;
    free(h->mark_stack);
    h->mark_stack = NULL;
    h->mark_len = h->mark_cap = 0;
    free(h->roots);
    h->roots = NULL;
    h->roots_cap = 0;
    free(h->coroutines);
    h->coroutines = NULL;
    h->coroutines_cap = 0;
}

void js_gc_enter(void *marker) {
    GcHeap *h = heap();
    if (h->depth++ == 0) {
        h->main_seg.top = (char *)marker + 64;
        h->main_seg.saved_sp = NULL;
        h->current = &h->main_seg;
#if defined(__EMSCRIPTEN__)
        if (h->allocated_since > threshold(h)) collect(h, false);
#endif
    }
}

void js_gc_leave(void) {
    GcHeap *h = heap();
    if (--h->depth == 0) {
        h->main_seg.top = NULL;
#if defined(__EMSCRIPTEN__)
        if (h->allocated_since > threshold(h)) collect(h, false);
#endif
    }
}

void js_gc_collect(void) {
    GcHeap *h = heap();
    collect(h, may_scan_stack(h));
}

void js_gc_set_stress(unsigned every) {
    GcHeap *h = heap();
    h->stress = every;
    h->stress_count = 0;
}

size_t js_gc_live_bytes(void) { return heap()->live_bytes; }
size_t js_gc_collections(void) { return heap()->collections; }

JsStackSeg *js_gc_current_seg(void) { return heap()->current; }
void js_gc_set_current_seg(JsStackSeg *seg) { heap()->current = seg; }

void js_gc_register_coroutine(void *owner, JsStackSeg *seg) {
    GcHeap *h = heap();
    if (h->ncoroutines == h->coroutines_cap) {
        h->coroutines_cap = h->coroutines_cap ? h->coroutines_cap * 2 : 16;
        h->coroutines = (GcCoroutine *)xrealloc(h->coroutines, h->coroutines_cap * sizeof(GcCoroutine));
    }
    h->coroutines[h->ncoroutines].owner = owner;
    h->coroutines[h->ncoroutines].seg = seg;
    h->coroutines[h->ncoroutines].scanned = false;
    h->ncoroutines++;
}

void js_gc_unregister_coroutine(void *owner) {
    GcHeap *h = heap();
    for (size_t i = 0; i < h->ncoroutines; i++) {
        if (h->coroutines[i].owner == owner) {
            h->coroutines[i] = h->coroutines[--h->ncoroutines];
            return;
        }
    }
}
