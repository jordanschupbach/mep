// Coverage for text_diff.h/.c's Myers diff.
//
// Two things are being pinned down here. The first is the ordinary
// contract: hunk starts are 1-indexed positions into their own side,
// and applying the hunks turns `a` into `b`. The second is the bound --
// TEXT_DIFF_MAX_EDIT_DISTANCE and the trimmed backtracking trace that goes
// with it, added after a 15MB PDF reached this function and asked for
// ~35GB of trace (see text_diff.h). The randomized section is what
// actually guards the trimming: it checks every generated diff against a
// from-scratch replay of the edit script, which catches an off-by-one in
// the trace indexing that a handful of fixed cases would sail past.

#include "text_diff.h"

#include <stdio.h>
#include <stdlib.h>

#include "base/mt19937.h"

static void check(bool condition, const char *expression, int line) {
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

// A side of the diff: views of the lines, plus (when they were built at
// run time) the strings that own them.
typedef struct Lines {
    StrView *items;
    size_t len, cap;
    StrList owned;
} Lines;

static void lines_push(Lines *l, StrView v) {
    if (l->len == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->items = realloc(l->items, l->cap * sizeof *l->items);
        if (!l->items) abort();
    }
    l->items[l->len++] = v;
}

static Lines lines_of(const char *const *l, size_t n) {
    Lines out = {NULL, 0, 0, STRLIST_INIT};
    for (size_t i = 0; i < n; ++i) lines_push(&out, sv_from_cstr(l[i]));
    return out;
}
#define LINES(...) \
    lines_of((const char *const[]){__VA_ARGS__}, sizeof((const char *const[]){__VA_ARGS__}) / sizeof(const char *))

// Re-points the views at the owned strings (after the StrList stops growing).
static void lines_from_owned(Lines *l) {
    l->len = 0;
    for (size_t i = 0; i < l->owned.len; ++i) lines_push(l, str_view(&l->owned.items[i]));
}

static void lines_free(Lines *l) {
    free(l->items);
    strlist_free(&l->owned);
    l->items = NULL;
    l->len = l->cap = 0;
}

static const Lines kNone = {NULL, 0, 0, STRLIST_INIT};

static TextDiffHunks myers(const Lines *a, const Lines *b) {
    TextDiffHunks h = {NULL, 0, 0};
    text_diff_myers(a->items, a->len, b->items, b->len, &h);
    return h;
}

static bool lines_eq(const Lines *x, const Lines *y) {
    if (x->len != y->len) return false;
    for (size_t i = 0; i < x->len; ++i)
        if (!sv_eq(x->items[i], y->items[i])) return false;
    return true;
}

// Rebuilds `b` from `a` by applying the hunks, which is the real
// statement of correctness: every hunk replaces old_count lines of `a`
// starting at old_start with the new_count lines of `b` starting at
// new_start (both 1-indexed), and everything between hunks is shared.
// True when the result equals `b`.
static bool apply_gives_b(const Lines *a, const Lines *b, const TextDiffHunks *hunks) {
    Lines out = {NULL, 0, 0, STRLIST_INIT};
    int a_at = 0;
    for (size_t k = 0; k < hunks->len; ++k) {
        const TextDiffHunk *h = &hunks->items[k];
        // old_start/new_start are 1-indexed positions into a/b, for an
        // insertion too (it names the line the inserted text pushes down).
        int cut = h->old_start - 1;
        while (a_at < cut && a_at < (int)a->len) lines_push(&out, a->items[(size_t)a_at++]);
        a_at += h->old_count;
        for (int i = 0; i < h->new_count; i++) {
            int bi = h->new_start - 1 + i;
            if (bi >= 0 && bi < (int)b->len) lines_push(&out, b->items[(size_t)bi]);
        }
    }
    while (a_at < (int)a->len) lines_push(&out, a->items[(size_t)a_at++]);
    const bool same = lines_eq(&out, b);
    lines_free(&out);
    return same;
}

static void test_identical_is_no_hunks(void) {
    Lines a = LINES("one", "two", "three");
    TextDiffHunks h = myers(&a, &a);
    CHECK(h.len == 0);
    free(h.items);
    h = myers(&kNone, &kNone);
    CHECK(h.len == 0);
    free(h.items);
    lines_free(&a);
}

static void test_single_line_change(void) {
    Lines a = LINES("one", "two", "three");
    Lines b = LINES("one", "TWO", "three");
    TextDiffHunks h = myers(&a, &b);
    CHECK(h.len == 1);
    CHECK(h.items[0].old_start == 2 && h.items[0].old_count == 1);
    CHECK(h.items[0].new_start == 2 && h.items[0].new_count == 1);
    CHECK(apply_gives_b(&a, &b, &h));
    free(h.items);
    lines_free(&a);
    lines_free(&b);
}

static void test_insertion_anchored_at_preceding_line(void) {
    Lines a = LINES("one", "two");
    Lines b = LINES("one", "inserted", "two");
    TextDiffHunks h = myers(&a, &b);
    CHECK(h.len == 1);
    CHECK(h.items[0].old_count == 0);
    CHECK(h.items[0].old_start == 2);  // the line the insertion pushes down
    CHECK(h.items[0].new_start == 2 && h.items[0].new_count == 1);
    CHECK(apply_gives_b(&a, &b, &h));

    // At the very top: both starts are line 1.
    Lines c = LINES("first", "one", "two");
    TextDiffHunks h2 = myers(&a, &c);
    CHECK(h2.len == 1);
    CHECK(h2.items[0].old_count == 0 && h2.items[0].old_start == 1 && h2.items[0].new_start == 1);
    CHECK(apply_gives_b(&a, &c, &h2));
    free(h.items);
    free(h2.items);
    lines_free(&a);
    lines_free(&b);
    lines_free(&c);
}

static void test_deletion_and_empty_sides(void) {
    Lines a = LINES("one", "two", "three");
    Lines b = LINES("one", "three");
    TextDiffHunks h = myers(&a, &b);
    CHECK(h.len == 1);
    CHECK(h.items[0].old_start == 2 && h.items[0].old_count == 1 && h.items[0].new_count == 0);
    CHECK(apply_gives_b(&a, &b, &h));

    // A brand-new file: every line is an addition.
    TextDiffHunks add = myers(&kNone, &a);
    CHECK(add.len == 1);
    CHECK(add.items[0].old_count == 0 && add.items[0].new_count == 3);
    // ...and a emptied one, all deletions.
    TextDiffHunks del = myers(&a, &kNone);
    CHECK(del.len == 1);
    CHECK(del.items[0].old_count == 3 && del.items[0].new_count == 0);
    free(h.items);
    free(add.items);
    free(del.items);
    lines_free(&a);
    lines_free(&b);
}

static void test_separate_hunks_stay_separate(void) {
    Lines a = LINES("a", "b", "c", "d", "e", "f", "g");
    Lines b = LINES("a", "B", "c", "d", "e", "F", "g");
    TextDiffHunks h = myers(&a, &b);
    CHECK(h.len == 2);
    CHECK(h.items[0].new_start == 2 && h.items[1].new_start == 6);
    CHECK(apply_gives_b(&a, &b, &h));
    free(h.items);
    lines_free(&a);
    lines_free(&b);
}

// Two sides with nothing in common at all -- the shape that used to
// make this quadratic in the input. It must come back promptly, and
// with a usable answer rather than an empty one.
static void test_huge_edit_distance_degrades_to_one_hunk(void) {
    Lines a = {NULL, 0, 0, STRLIST_INIT};
    Lines b = LINES("");
    Str s = STR_INIT;
    for (int i = 0; i < 40000; i++) {
        str_clear(&s);
        str_appendf(&s, "old line %d", i);
        strlist_push(&a.owned, str_view(&s));
    }
    str_free(&s);
    lines_from_owned(&a);
    TextDiffHunks h = myers(&a, &b);
    CHECK(h.len == 1);
    CHECK(h.items[0].old_count == 40000);
    CHECK(h.items[0].new_count == 1);

    // Same input as a brand-new file (the other half of the real case:
    // a viewer buffer's single empty line against a tracked file).
    TextDiffHunks h2 = myers(&b, &a);
    CHECK(h2.len == 1);
    CHECK(h2.items[0].old_count == 1 && h2.items[0].new_count == 40000);
    free(h.items);
    free(h2.items);
    lines_free(&a);
    lines_free(&b);
}

// A big file with a small edit stays exact however big it is: D is what
// the bound is on, not N.
static void test_large_file_small_edit_stays_exact(void) {
    Lines a = {NULL, 0, 0, STRLIST_INIT};
    Str s = STR_INIT;
    for (int i = 0; i < 50000; i++) {
        str_clear(&s);
        str_appendf(&s, "line %d", i);
        strlist_push(&a.owned, str_view(&s));
    }
    str_free(&s);
    lines_from_owned(&a);
    Lines b = {NULL, 0, 0, STRLIST_INIT};
    for (size_t i = 0; i < a.len; ++i) lines_push(&b, a.items[i]);
    b.items[30000] = SV_LIT("changed");
    TextDiffHunks h = myers(&a, &b);
    CHECK(h.len == 1);
    CHECK(h.items[0].old_start == 30001 && h.items[0].old_count == 1 && h.items[0].new_count == 1);
    free(h.items);
    lines_free(&a);
    lines_free(&b);
}

static const char *const kSymbols[] = {"a", "b", "c", "d", "e"};

static void test_randomized_round_trip(void) {
    Mt19937 rng;
    mt19937_seed(&rng, 12345);
    for (int iter = 0; iter < 400; iter++) {
        Lines a = {NULL, 0, 0, STRLIST_INIT};
        Lines b = {NULL, 0, 0, STRLIST_INIT};
        const int na = (int)mt19937_uniform_int(&rng, 0, 40);
        const int nb = (int)mt19937_uniform_int(&rng, 0, 40);
        for (int i = 0; i < na; i++) lines_push(&a, sv_from_cstr(kSymbols[mt19937_uniform_int(&rng, 0, 4)]));
        for (int i = 0; i < nb; i++) lines_push(&b, sv_from_cstr(kSymbols[mt19937_uniform_int(&rng, 0, 4)]));
        TextDiffHunks h = myers(&a, &b);
        CHECK(apply_gives_b(&a, &b, &h));
        // Hunks must be ordered and non-overlapping in both sequences.
        int prev_a = 0, prev_b = 0;
        for (size_t k = 0; k < h.len; ++k) {
            const TextDiffHunk *x = &h.items[k];
            CHECK(x->old_count > 0 || x->new_count > 0);
            CHECK(x->old_start >= prev_a);
            CHECK(x->new_start >= prev_b);
            prev_a = x->old_start + x->old_count;
            prev_b = x->new_start + x->new_count;
        }
        free(h.items);
        lines_free(&a);
        lines_free(&b);
    }
}

int main(void) {
    test_identical_is_no_hunks();
    test_single_line_change();
    test_insertion_anchored_at_preceding_line();
    test_deletion_and_empty_sides();
    test_separate_hunks_stay_separate();
    test_huge_edit_distance_degrades_to_one_hunk();
    test_large_file_small_edit_stays_exact();
    test_randomized_round_trip();
    printf("text_diff_test: all checks passed\n");
    return 0;
}
