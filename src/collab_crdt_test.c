#include "collab_crdt.h"
#include "json.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/mt19937.h"

// Always active regardless of NDEBUG -- this project's own default
// CMAKE_BUILD_TYPE is Release (see CMakeLists.txt), which defines NDEBUG,
// and NDEBUG compiles assert(...) to nothing at all, including any
// side-effecting call inside it. A plain assert() here would silently
// skip calling crdt_restore()/comparing crdt_text() in exactly that build,
// and this test would report success regardless of whether the CRDT logic
// actually worked (see agent_rpc_test's own CHECK() for the same
// reasoning -- this mirrors it).
/**
 * @brief Prints a CHECK-failure message (with file/line) to stderr and aborts the process.
 * @param expr The source text of the failed condition.
 * @param file The source file the check ran in.
 * @param line The source line the check ran on.
 */
static void check_failed(const char *expr, const char *file, int line) {
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, file, line);
    fflush(stderr);
    abort();
}
#define CHECK(cond) ((cond) ? (void)0 : check_failed(#cond, __FILE__, __LINE__))

/** @brief A replica's visible text (owned by the caller). */
static Str text_of(const Crdt *c) {
    Str s = STR_INIT;
    crdt_text(c, &s);
    return s;
}

/** @brief Whether two replicas show the same text. */
static bool same_text(const Crdt *a, const Crdt *b) {
    Str ta = text_of(a), tb = text_of(b);
    const bool same = sv_eq(str_view(&ta), str_view(&tb));
    str_free(&ta);
    str_free(&tb);
    return same;
}

/** @brief Whether a replica's text is `want`. */
static bool text_is(const Crdt *c, const char *want) {
    Str t = text_of(c);
    const bool same = sv_eq_cstr(str_view(&t), want);
    str_free(&t);
    return same;
}

/** @brief `n` copies of `ch`. */
static Str repeat_char(size_t n, char ch) {
    Str s = STR_INIT;
    str_reserve(&s, n);
    for (size_t i = 0; i < n; ++i) str_push(&s, ch);
    return s;
}

/** @brief crdt_insert of `n` copies of `ch`, its operations appended to `out`. */
static void insert_run(Crdt *c, size_t offset, size_t n, char ch, CrdtOps *out) {
    Str text = repeat_char(n, ch);
    crdt_insert(c, offset, str_view(&text), out);
    str_free(&text);
}

/**
 * @brief Exercises Crdt convergence between two replicas (concurrent inserts, a delete, and snapshot/restore round-trip), asserting their text stays in sync.
 */
static void test_basic_convergence(void) {
    Crdt *a = crdt_new(SV_LIT("alice")), *b = crdt_new(SV_LIT("bob"));
    CrdtOps hello = {NULL, 0, 0}, left = {NULL, 0, 0}, right = {NULL, 0, 0}, erase = {NULL, 0, 0};
    crdt_insert(a, 0, SV_LIT("hello"), &hello);
    crdt_apply_all(b, &hello);
    crdt_insert(a, 5, SV_LIT(" A"), &left);
    crdt_insert(b, 5, SV_LIT(" B"), &right);
    crdt_apply_all(a, &right);
    crdt_apply_all(b, &left);
    CHECK(same_text(a, b));
    crdt_erase(a, 0, 1, &erase);
    crdt_apply_all(b, &erase);
    CHECK(same_text(a, b));
    JsonValue snapshot;
    json_init(&snapshot);
    crdt_snapshot(a, &snapshot);
    Crdt *restored = crdt_new(SV_LIT(""));
    CHECK(crdt_restore(restored, &snapshot));
    CHECK(same_text(restored, a));
    json_free(&snapshot);
    crdt_free(restored);
    crdt_ops_free(&hello);
    crdt_ops_free(&left);
    crdt_ops_free(&right);
    crdt_ops_free(&erase);
    crdt_free(a);
    crdt_free(b);
}

static size_t min_size(size_t a, size_t b) { return a < b ? a : b; }

/**
 * @brief CRDT_PERFORMANCE_PLAN.md Phase 2: many replicas (not just 2), each doing a mix of random
 * inserts/deletes at random positions in its own (locally up-to-date) view, interleaved with every other
 * replica's ops delivered in strict generation order -- the scale of correctness testing the Phase-2 treap
 * rewrite needed that the original 2-replica fixed example didn't cover.
 */
static void test_many_sites_convergence(void) {
    enum { kSites = 6, kOpsPerSite = 150 };
    Mt19937 rng;
    mt19937_seed(&rng, 1234);
    Crdt *replicas[kSites];
    for (int i = 0; i < kSites; i++) {
        char name[16];
        snprintf(name, sizeof name, "site%d", i);
        replicas[i] = crdt_new(sv_from_cstr(name));
    }
    CrdtOps all_ops = {NULL, 0, 0};
    for (int round = 0; round < kOpsPerSite; round++) {
        for (int i = 0; i < kSites; i++) {
            Crdt *r = replicas[i];
            size_t size = crdt_visible_size(r);
            // The draws happen in the order the old C++ evaluated them (left to right).
            if (size == 0 || mt19937_next(&rng) % 3 != 0) {
                size_t pos = size == 0 ? 0 : (size_t)mt19937_next(&rng) % (size + 1);
                const size_t count = 1 + (size_t)mt19937_next(&rng) % 4;
                const char ch = (char)('a' + mt19937_next(&rng) % 26);
                insert_run(r, pos, count, ch, &all_ops);
            } else {
                size_t pos = (size_t)mt19937_next(&rng) % size;
                crdt_erase(r, pos, 1 + (size_t)mt19937_next(&rng) % min_size(3, size - pos), &all_ops);
            }
        }
    }
    for (int i = 0; i < kSites; i++) crdt_apply_all(replicas[i], &all_ops);
    Str expected = text_of(replicas[0]);
    for (int i = 1; i < kSites; i++) {
        Str got = text_of(replicas[i]);
        CHECK(sv_eq(str_view(&got), str_view(&expected)));
        CHECK(crdt_visible_size(replicas[i]) == expected.len);
        str_free(&got);
    }
    str_free(&expected);
    crdt_ops_free(&all_ops);
    for (int i = 0; i < kSites; i++) crdt_free(replicas[i]);
}

static void swap_ops(void *ctx, size_t i, size_t j) {
    CrdtOp *items = ctx;
    const CrdtOp t = items[i];
    items[i] = items[j];
    items[j] = t;
}

/**
 * @brief CRDT_PERFORMANCE_PLAN.md Phase 2: applies a large batch of operations (generated by two
 * interleaved-writing replicas) to a fresh replica in randomly shuffled order, exercising the
 * pending-insert/pending-delete out-of-order-arrival buffering explicitly (a relay/network can deliver
 * ops in any order) -- checks the shuffled replica still converges to the same text as one that received
 * everything in generation order.
 */
static void test_out_of_order_delivery(void) {
    Mt19937 rng;
    mt19937_seed(&rng, 5678);
    Crdt *a = crdt_new(SV_LIT("alice")), *b = crdt_new(SV_LIT("bob"));
    CrdtOps all_ops = {NULL, 0, 0};
    for (int round = 0; round < 80; round++) {
        insert_run(a, (size_t)mt19937_next(&rng) % (crdt_visible_size(a) + 1), 1, (char)('A' + round % 26),
                   &all_ops);
        insert_run(b, (size_t)mt19937_next(&rng) % (crdt_visible_size(b) + 1), 1, (char)('a' + round % 26),
                   &all_ops);
        if (round % 5 == 0 && crdt_visible_size(a) > 0)
            crdt_erase(a, (size_t)mt19937_next(&rng) % crdt_visible_size(a), 1, &all_ops);
    }

    // In-order reference: a fresh replica fed every op in generation order.
    Crdt *in_order = crdt_new(SV_LIT("checker1"));
    crdt_apply_all(in_order, &all_ops);

    // Shuffled: a fresh replica fed the exact same ops in randomized order.
    CrdtOps shuffled = {NULL, 0, 0};
    for (size_t i = 0; i < all_ops.len; ++i) crdt_ops_push(&shuffled, &all_ops.items[i]);
    mt19937_shuffle(&rng, shuffled.len, swap_ops, shuffled.items);
    Crdt *out_of_order = crdt_new(SV_LIT("checker2"));
    crdt_apply_all(out_of_order, &shuffled);

    CHECK(same_text(in_order, out_of_order));
    CHECK(crdt_visible_size(in_order) == crdt_visible_size(out_of_order));
    crdt_ops_free(&shuffled);
    crdt_ops_free(&all_ops);
    crdt_free(in_order);
    crdt_free(out_of_order);
    crdt_free(a);
    crdt_free(b);
}

/**
 * @brief CRDT_PERFORMANCE_PLAN.md Phase 2: two replicas each insert several thousand characters (well past
 * the ~60k-character point the pre-rewrite recursive VisibleIds() used to stack-overflow crash at for a
 * single sequential run), interleaved, then converge -- a real-scale regression check for that crash and for
 * ordinary large-document correctness.
 */
static void test_large_sequential_convergence(void) {
    Crdt *a = crdt_new(SV_LIT("alice")), *b = crdt_new(SV_LIT("bob"));
    const size_t kChunk = 20000;
    CrdtOps ops_a = {NULL, 0, 0}, ops_b = {NULL, 0, 0};
    insert_run(a, 0, kChunk, 'x', &ops_a);
    insert_run(b, 0, kChunk, 'y', &ops_b);
    crdt_apply_all(b, &ops_a);
    crdt_apply_all(a, &ops_b);
    CHECK(same_text(a, b));
    CHECK(crdt_visible_size(a) == kChunk * 2);
    CHECK(crdt_visible_size(b) == kChunk * 2);
    crdt_ops_free(&ops_a);
    crdt_ops_free(&ops_b);
    crdt_free(a);
    crdt_free(b);
}

/**
 * @brief CRDT_PERFORMANCE_PLAN.md Phase 3 regression test: a second crdt_insert() at an anchor an earlier
 * crdt_insert() already used (the common case of editing at the same position more than once, e.g. twice at
 * position 0) must land at the requested position, not get sequenced after that earlier sibling's entire
 * subtree. test_many_sites_convergence/test_out_of_order_delivery above never caught this: they only assert
 * replicas agree with *each other*, which a deterministic-but-wrong tie-break still satisfies -- this checks
 * the actual text a single replica produces.
 */
static void test_repeated_anchor_insert_honors_position(void) {
    CrdtOps scratch = {NULL, 0, 0};
    Crdt *doc = crdt_new(SV_LIT("tester"));
    crdt_insert(doc, 0, SV_LIT("ABCDEF"), &scratch);
    crdt_erase(doc, 0, 3, &scratch);
    crdt_insert(doc, 0, SV_LIT("XYZ"), &scratch);
    CHECK(text_is(doc, "XYZDEF"));

    Crdt *doc2 = crdt_new(SV_LIT("tester2"));
    crdt_insert(doc2, 0, SV_LIT("ABCDEF"), &scratch);
    crdt_erase(doc2, 2, 2, &scratch);
    crdt_insert(doc2, 2, SV_LIT("XY"), &scratch);
    CHECK(text_is(doc2, "ABXYEF"));
    crdt_ops_free(&scratch);
    crdt_free(doc);
    crdt_free(doc2);
}

int main(void) {
    test_basic_convergence();
    test_many_sites_convergence();
    test_out_of_order_delivery();
    test_large_sequential_convergence();
    test_repeated_anchor_insert_honors_position();
    printf("collab_crdt_test passed\n");
    return 0;
}
