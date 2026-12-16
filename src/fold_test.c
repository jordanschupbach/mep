// Windowless tests for fold normalization, edit shifting, and anchors.
#include "folds.h"
#include "line_edit.h"
#include "base/array.h"

#include <stdio.h>

static void check_failed(const char *expression, int line) {
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(cond) ((cond) ? (void)0 : check_failed(#cond, __LINE__))

typedef struct FoldSpec {
    int start, end;
    bool closed;
    const char *provider;
} FoldSpec;

#define FOLD_SPEC(start, end, closed, provider) ((FoldSpec){start, end, closed, provider})
#define CLOSED_FOLD(start, end) FOLD_SPEC(start, end, true, "manual")
#define FOLDS(...) make_folds((const FoldSpec[]){__VA_ARGS__}, sizeof((const FoldSpec[]){__VA_ARGS__}) / sizeof(FoldSpec))
#define LINES(...) make_lines((const char *const[]){__VA_ARGS__}, sizeof((const char *const[]){__VA_ARGS__}) / sizeof(char *))

static FoldList make_folds(const FoldSpec *specs, size_t count) {
    FoldList list = {0};
    for (size_t i = 0; i < count; i++)
        folds_list_push(&list, specs[i].start, specs[i].end, specs[i].closed, sv_from_cstr(specs[i].provider));
    return list;
}

static FoldList copy_folds(const FoldList *input) {
    FoldList list = {0};
    for (size_t i = 0; i < input->len; i++) {
        const FoldSpan *f = &input->items[i];
        folds_list_push(&list, f->start_row, f->end_row, f->closed, str_view(&f->provider));
    }
    return list;
}

static bool has_fold(const FoldList *list, int start, int end) {
    for (size_t i = 0; i < list->len; i++)
        if (list->items[i].start_row == start && list->items[i].end_row == end) return true;
    return false;
}

// A closed fold must have a reachable summary even when it is nested.
static bool every_closed_fold_is_reachable(const FoldList *list) {
    for (size_t i = 0; i < list->len; i++) {
        const FoldSpan *inner = &list->items[i];
        if (!inner->closed) continue;
        for (size_t j = 0; j < list->len; j++) {
            const FoldSpan *outer = &list->items[j];
            if (i == j || !outer->closed) continue;
            if (inner->start_row > outer->start_row && inner->start_row <= outer->end_row &&
                inner->end_row > outer->end_row) return false;
        }
    }
    return true;
}

static StrList make_lines(const char *const *text, size_t count) {
    StrList lines = {0};
    for (size_t i = 0; i < count; i++) strlist_push_cstr(&lines, text[i]);
    return lines;
}

static void append_lines(StrList *out, const StrList *input) {
    for (size_t i = 0; i < input->len; i++) strlist_push(out, str_view(&input->items[i]));
}

static StrList copy_lines(const StrList *input) {
    StrList out = {0};
    append_lines(&out, input);
    return out;
}

static void append_numbered_line(StrList *lines, const char *prefix, int n, const char *suffix) {
    Str line = STR_INIT;
    str_appendf(&line, "%s%d%s", prefix, n, suffix);
    array_push(lines, line);
}

static void erase_lines(StrList *lines, size_t start, size_t count) {
    for (size_t i = start; i < start + count; i++) str_free(&lines->items[i]);
    array_remove_n(lines, start, count);
}

static void insert_lines(StrList *lines, size_t start, size_t count, const char *text) {
    for (size_t i = 0; i < count; i++) array_insert(lines, start + i, str_from(sv_from_cstr(text)));
}

typedef ARRAY(StrView) Views;
typedef ARRAY(FoldAnchorC) Anchors;

static Views views_of(const StrList *lines) {
    Views views = ARRAY_INIT;
    array_reserve(&views, lines->len);
    for (size_t i = 0; i < lines->len; i++) array_push(&views, str_view(&lines->items[i]));
    return views;
}

static void shift_for_swap(FoldList *folds, const StrList *before, const StrList *after) {
    Views b = views_of(before), a = views_of(after);
    folds_shift_for_text_swap(folds, b.items, b.len, a.items, a.len);
    array_free(&a);
    array_free(&b);
}

static bool refind(const FoldAnchorC *anchor, int want, int span, const StrList *lines, int *start, int *end) {
    Views views = views_of(lines);
    bool found = folds_refind_by_anchor(anchor, want, span, views.items, views.len, start, end, 0, -1);
    array_free(&views);
    return found;
}

static bool refind_pair(const char *head, const char *tail, int want, int span, const StrList *lines,
                        int *start, int *end) {
    FoldAnchorC anchor = {.head = str_from(sv_from_cstr(head)), .tail = str_from(sv_from_cstr(tail))};
    bool found = refind(&anchor, want, span, lines, start, end);
    fold_anchor_free(&anchor);
    return found;
}

static FoldAnchorC anchor_for_line_list(const StrList *lines, int start, int end) {
    Views views = views_of(lines);
    FoldAnchorC anchor = fold_anchor_for(views.items, views.len, start, end);
    array_free(&views);
    return anchor;
}

static Anchors anchors_for(const FoldList *folds, const StrList *lines) {
    Views views = views_of(lines);
    Anchors anchors = ARRAY_INIT;
    for (size_t i = 0; i < folds->len; i++)
        array_push(&anchors, fold_anchor_for(views.items, views.len, folds->items[i].start_row, folds->items[i].end_row));
    array_free(&views);
    return anchors;
}

static void free_anchors(Anchors *anchors) {
    for (size_t i = 0; i < anchors->len; i++) fold_anchor_free(&anchors->items[i]);
    array_free(anchors);
}

static void shift_for_replace(FoldList *folds, const Anchors *anchors, int at_row, int removed, int inserted,
                              const StrList *lines) {
    Views views = views_of(lines);
    folds_shift_for_replace(folds, anchors->items, anchors->len, at_row, removed, inserted, views.items, views.len);
    array_free(&views);
}

static RefoundFoldC *refind_all(const FoldList *folds, const Anchors *anchors, const StrList *lines) {
    Views views = views_of(lines);
    RefoundFoldC *result = folds_refind_by_anchors(folds->items, folds->len, anchors->items, anchors->len,
                                                 views.items, views.len);
    array_free(&views);
    return result;
}

static int first_difference(const StrList *before, const StrList *after) {
    Views b = views_of(before), a = views_of(after);
    int row = line_edit_first_differing_row(b.items, b.len, a.items, a.len);
    array_free(&a);
    array_free(&b);
    return row;
}

static int first_difference_and_free(const StrList *before, StrList after) {
    int row = first_difference(before, &after);
    strlist_free(&after);
    return row;
}

int main(void) {
    // --- Invariant 1: ranges stay inside the file ---------------------------
    // The undo/:e!/buf_set_lines case: the line vector was replaced under
    // the folds. An end_row past EOF is the one that makes DrawPane skip
    // every row after the fold's start, so the rest of the file vanishes.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(5, 200));
        folds_normalize(&folds, 50);
        CHECK(folds.len == 1);
        CHECK(folds.items[0].start_row == 5);
        CHECK(folds.items[0].end_row == 49);
        folds_list_free(&folds);
    }
    // Shrunk past the fold entirely: nothing left to hide, so it goes.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(80, 200));
        folds_normalize(&folds, 50);
        CHECK(folds.len == 0);
        folds_list_free(&folds);
    }
    // A range that survived an edit as a single line isn't a fold anymore
    // -- the same rule ed_create_fold applies when one is first made.
    // A *reversed* one is, though: that is just the range written
    // backwards, which CreateFold also accepts by swapping the ends.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(10, 10), CLOSED_FOLD(7, 6), CLOSED_FOLD(3, 9));
        folds_normalize(&folds, 100);
        CHECK(folds.len == 2);
        CHECK(has_fold(&folds, 3, 9) && has_fold(&folds, 6, 7));
        CHECK(!has_fold(&folds, 10, 10));
        folds_list_free(&folds);
    }
    // Negative rows (a deletion that ran off the top) are clamped, not kept.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(-4, 8));
        folds_normalize(&folds, 100);
        CHECK(folds.len == 1);
        CHECK(folds.items[0].start_row == 0 && folds.items[0].end_row == 8);
        folds_list_free(&folds);
    }
    // A one-line file can hold no fold at all.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(0, 5));
        folds_normalize(&folds, 1);
        CHECK(folds.len == 0);
        folds_list_free(&folds);
    }

    // --- Invariant 2: one fold per range ------------------------------------
    // zf over the same lines twice. Two identical folds meant za/zo, which
    // open exactly one level per press, left the copy underneath closed --
    // the fold read as refusing to open.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(10, 20), CLOSED_FOLD(10, 20));
        folds_normalize(&folds, 100);
        CHECK(folds.len == 1);
        CHECK(folds.items[0].closed);
        folds_list_free(&folds);
    }
    // The survivor keeps the collapse if either copy had it...
    {
        FoldList folds = FOLDS(FOLD_SPEC(10, 20, /*closed=*/false, "manual"), FOLD_SPEC(10, 20, /*closed=*/true, "manual"));
        folds_normalize(&folds, 100);
        CHECK(folds.len == 1);
        CHECK(folds.items[0].closed);
        folds_list_free(&folds);
    }
    // ...and the hand-made tag if either was hand-made, so the session
    // file still saves it whole rather than as a rebuildable provider fold.
    {
        FoldList folds = FOLDS(FOLD_SPEC(10, 20, true, "treesitter"), CLOSED_FOLD(10, 20));
        folds_normalize(&folds, 100);
        CHECK(folds.len == 1);
        CHECK(sv_eq_cstr(str_view(&folds.items[0].provider), "manual"));
        folds_list_free(&folds);
    }
    // Nesting is not duplication: distinct ranges all survive.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(0, 99), CLOSED_FOLD(10, 20), CLOSED_FOLD(12, 15));
        folds_normalize(&folds, 100);
        CHECK(folds.len == 3);
        CHECK(has_fold(&folds, 0, 99) && has_fold(&folds, 10, 20) && has_fold(&folds, 12, 15));
        folds_list_free(&folds);
    }

    // --- Invariant 3: folds nest, they never cross --------------------------
    // The headline case: fold 10-50, then fold 20-60. DrawPane draws the
    // first, jumps to 51, and never reaches row 20 -- so rows 51-60 render
    // as ordinary text that the cursor refuses to land on, with no summary
    // line anywhere to open the second fold from.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(10, 50), CLOSED_FOLD(20, 60));
        CHECK(!every_closed_fold_is_reachable(&folds));  // the bug, before the fix
        folds_normalize(&folds, 100);
        CHECK(every_closed_fold_is_reachable(&folds));
        // Widened, not clipped: neither range's content is lost.
        CHECK(has_fold(&folds, 10, 60));
        CHECK(has_fold(&folds, 20, 60));
        folds_list_free(&folds);
    }
    // A chain of crossings settles in one call, not one call per link.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(0, 10), CLOSED_FOLD(5, 20), CLOSED_FOLD(15, 30), CLOSED_FOLD(25, 40));
        folds_normalize(&folds, 100);
        CHECK(every_closed_fold_is_reachable(&folds));
        CHECK(folds.len == 4);
        CHECK(folds.items[0].start_row == 0 && folds.items[0].end_row == 40);
        folds_list_free(&folds);
    }
    // Already-nested input is left exactly as it was.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(0, 40), CLOSED_FOLD(5, 20), CLOSED_FOLD(8, 12));
        folds_normalize(&folds, 100);
        CHECK(folds.len == 3);
        CHECK(has_fold(&folds, 0, 40) && has_fold(&folds, 5, 20) && has_fold(&folds, 8, 12));
        folds_list_free(&folds);
    }
    // So is a disjoint set -- adjacent folds are not crossing folds.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(0, 10), CLOSED_FOLD(11, 20), CLOSED_FOLD(21, 30));
        folds_normalize(&folds, 100);
        CHECK(folds.len == 3);
        CHECK(has_fold(&folds, 0, 10) && has_fold(&folds, 11, 20) && has_fold(&folds, 21, 30));
        folds_list_free(&folds);
    }
    // Crossing *and* running off the end: clamping happens first, so the
    // merge works against ranges that actually exist.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(10, 50), CLOSED_FOLD(20, 500));
        folds_normalize(&folds, 60);
        CHECK(every_closed_fold_is_reachable(&folds));
        for (size_t i = 0; i < folds.len; i++) CHECK(folds.items[i].end_row < 60);
        folds_list_free(&folds);
    }
    // An *open* fold crossing a closed one still gets merged: it can be
    // closed later (za on its start row), and the invariant has to hold
    // then too, not just at the moment it was built.
    {
        FoldList folds = FOLDS(FOLD_SPEC(10, 50, /*closed=*/true, "manual"), FOLD_SPEC(20, 60, /*closed=*/false, "manual"));
        folds_normalize(&folds, 100);
        for (size_t i = 0; i < folds.len; i++) folds.items[i].closed = true;
        CHECK(every_closed_fold_is_reachable(&folds));
        folds_list_free(&folds);
    }

    // --- Canonical ordering -------------------------------------------------
    // The editor's layout fingerprint hashes the list in order, so two providers
    // that built the same ranges in different orders must normalize to the
    // same sequence -- otherwise every rebuild reads as a change worth
    // writing a session file for.
    {
        FoldList a = FOLDS(CLOSED_FOLD(12, 15), CLOSED_FOLD(0, 99), CLOSED_FOLD(10, 20));
        FoldList b = FOLDS(CLOSED_FOLD(10, 20), CLOSED_FOLD(12, 15), CLOSED_FOLD(0, 99));
        folds_normalize(&a, 100);
        folds_normalize(&b, 100);
        CHECK(a.len == b.len);
        for (size_t i = 0; i < a.len; i++) {
            CHECK(a.items[i].start_row == b.items[i].start_row);
            CHECK(a.items[i].end_row == b.items[i].end_row);
        }
        // Outer before inner, so a walk can rely on seeing a fold before
        // anything nested in it.
        CHECK(a.items[0].start_row == 0 && a.items[0].end_row == 99);
        folds_list_free(&b);
        folds_list_free(&a);
    }
    // Two folds sharing a start row sort widest first -- the one DrawPane
    // picks to draw.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(5, 9), CLOSED_FOLD(5, 30));
        folds_normalize(&folds, 100);
        CHECK(folds.len == 2);
        CHECK(folds.items[0].end_row == 30);
        CHECK(folds.items[1].end_row == 9);
        folds_list_free(&folds);
    }

    // --- Idempotence --------------------------------------------------------
    // It runs once per frame on any buffer whose line count moved, so a
    // second pass over its own output must change nothing.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(10, 50), CLOSED_FOLD(20, 60), CLOSED_FOLD(20, 60), CLOSED_FOLD(5, 500), CLOSED_FOLD(3, 3));
        folds_normalize(&folds, 80);
        FoldList once = copy_folds(&folds);
        folds_normalize(&folds, 80);
        CHECK(folds.len == once.len);
        for (size_t i = 0; i < folds.len; i++) {
            CHECK(folds.items[i].start_row == once.items[i].start_row);
            CHECK(folds.items[i].end_row == once.items[i].end_row);
            CHECK(folds.items[i].closed == once.items[i].closed);
        }
        CHECK(every_closed_fold_is_reachable(&folds));
        folds_list_free(&once);
        folds_list_free(&folds);
    }
    // The empty list is the common case (most buffers have no folds).
    {
        FoldList folds = {0};
        folds_normalize(&folds, 100);
        CHECK(folds.len == 0);
        folds_list_free(&folds);
    }

    // --- ShiftFoldList: a fold rides the text it was made over -------------
    // Lines inserted above a fold push the whole range down; lines
    // inserted inside it extend end_row and leave start_row put.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(20, 30));
        folds_shift(&folds, 9, 4, 104);  // 4 lines inserted at row 9
        CHECK(has_fold(&folds, 24, 34));
        folds_list_free(&folds);
        folds = FOLDS(CLOSED_FOLD(20, 30));
        folds_shift(&folds, 25, 4, 104);  // 4 lines inserted inside it
        CHECK(has_fold(&folds, 20, 34));
        folds_list_free(&folds);
        folds = FOLDS(CLOSED_FOLD(20, 30));
        folds_shift(&folds, 40, 4, 104);  // below it: nothing moves
        CHECK(has_fold(&folds, 20, 30));
        folds_list_free(&folds);
    }
    // Deletions, including one that eats a boundary: a start_row inside
    // the deleted run collapses to the row the deletion started at, while
    // an end_row stops one row earlier -- `at_row` itself is the first
    // line that came *after* the deleted run, so it was never inside the
    // fold. Collapsing both ends alike grew the fold by one line every
    // time a delete overlapped its tail, which is the "the fold swallowed
    // a line I never selected" half of the reported breakage.
    {
        FoldList folds = FOLDS(CLOSED_FOLD(20, 30));
        folds_shift(&folds, 9, -4, 96);
        CHECK(has_fold(&folds, 16, 26));
        folds_list_free(&folds);
        folds = FOLDS(CLOSED_FOLD(20, 30));
        folds_shift(&folds, 25, -20, 80);  // swallows end_row and then some
        // Rows 25..44 are gone; 20..24 is all that is left of the fold.
        CHECK(has_fold(&folds, 20, 24));
        folds_list_free(&folds);
        folds = FOLDS(CLOSED_FOLD(20, 30));
        folds_shift(&folds, 18, -20, 80);  // swallows the whole fold
        CHECK(folds.len == 0);
        folds_list_free(&folds);
    }

    // --- ShiftFoldListForTextSwap: undo and redo ---------------------------
    // The reported bug, in miniature. Deleting four lines shifts the folds
    // up (above); undoing has to put them back, and nothing but the two
    // line vectors is available to work that out from.
    {
        StrList full = {0};
        for (int i = 1; i <= 60; i++) append_numbered_line(&full, "line ", i, "");
        StrList cut = copy_lines(&full);
        erase_lines(&cut, 9, 13 - 9);  // :10,13d

        FoldList folds = FOLDS(CLOSED_FOLD(20, 30));
        folds_shift(&folds, 9, -4, (int)cut.len);
        CHECK(has_fold(&folds, 16, 26));  // the delete, as the editor already handled it
        shift_for_swap(&folds, &cut, &full);
        CHECK(has_fold(&folds, 20, 30));  // the undo puts it back exactly
        shift_for_swap(&folds, &full, &cut);
        CHECK(has_fold(&folds, 16, 26));  // and the redo takes it away again
        folds_list_free(&folds);
        strlist_free(&cut);
        strlist_free(&full);
    }
    // A swap that changes no line count moves nothing, however different
    // the text is -- an in-place edit never moved a row.
    {
        StrList a = LINES("one", "two", "three", "four");
        StrList b = LINES("ONE", "TWO", "THREE", "FOUR");
        FoldList folds = FOLDS(CLOSED_FOLD(1, 3));
        shift_for_swap(&folds, &a, &b);
        CHECK(has_fold(&folds, 1, 3));
        folds_list_free(&folds);
        strlist_free(&b);
        strlist_free(&a);
    }
    // A change entirely *below* a fold leaves it alone: the first
    // disagreement is past the fold, so the shift starts past it too.
    {
        StrList a = {0}, b = {0};
        for (int i = 0; i < 40; i++) {
            append_numbered_line(&a, "l", i, "");
            append_numbered_line(&b, "l", i, "");
        }
        insert_lines(&b, 35, 3, "new");
        FoldList folds = FOLDS(CLOSED_FOLD(5, 15));
        shift_for_swap(&folds, &a, &b);
        CHECK(has_fold(&folds, 5, 15));
        folds_list_free(&folds);
        strlist_free(&a);
    }

    // --- RefindFoldByAnchor: finding a fold's text again -------------------
    //
    // The report this exists for: a file with folds in it is opened, the
    // file changed since the folds were saved (another editor, a
    // formatter, an agent in a terminal pane, a git pull), and every fold
    // comes back a few rows above its own function. Rows can't survive
    // that; the fold's own first and last line can.
    {
        // A small Python file, and the same file with two lines added at
        // the top and one added inside the function.
        StrList before = LINES("import os", "", "def alpha(x):", "    total = 0", "    return total",
                                           "", "def beta(y):", "    return -y");
        StrList after = LINES("from typing import List", "", "import os", "",
                                          "def alpha(x):", "    total = 0", "    total += 1", "    return total",
                                          "", "def beta(y):", "    return -y");
        int s = -1, e = -1;
        CHECK(refind_pair("def alpha(x):", "    return total", 2, 2, &after, &s, &e));
        CHECK(s == 4 && e == 7);  // moved down two, and grew by the inserted line
        // The unchanged file is the common case: the answer is the rows
        // the fold already had, with no search needed to notice it.
        CHECK(refind_pair("def alpha(x):", "    return total", 2, 2, &before, &s, &e));
        CHECK(s == 2 && e == 4);
        // Text that is gone is reported gone -- the caller drops the fold
        // rather than leaving it over whatever now occupies those rows.
        CHECK(!refind_pair("def gamma(z):", "    return z", 2, 2, &after, &s, &e));
        // A blank start line anchors nothing (it matches everywhere), and
        // says so rather than matching the first blank in the file.
        CHECK(!refind_pair("", "    return total", 2, 2, &after, &s, &e));
        // A blank *end* line is allowed: a matched head plus the old span.
        CHECK(refind_pair("def alpha(x):", "", 2, 3, &after, &s, &e));
        CHECK(s == 4 && e == 7);
        strlist_free(&after);
        strlist_free(&before);
    }
    // Repeated lines, which is what real Python is: the match nearest to
    // where the fold already was wins, so a fold on the tenth identical
    // method does not jump to the first one.
    {
        StrList lines = {0};
        for (int i = 0; i < 12; i++) {
            append_numbered_line(&lines, "class Thing", i, ":");
            strlist_push_cstr(&lines, "    def __init__(self):");
            strlist_push_cstr(&lines, "        self.x = 0");
            strlist_push_cstr(&lines, "        return None");
            strlist_push_cstr(&lines, "");
        }
        int s = -1, e = -1;
        // The __init__ of class 10 is rows 51..53. With no context to go
        // on, proximity is all there is, so asking from a row that moved
        // (an insert above the fold) lands on the nearest copy -- which
        // is the wrong class.
        CHECK(refind_pair("    def __init__(self):", "        return None", 51, 2, &lines, &s, &e));
        CHECK(s == 51 && e == 53);
        CHECK(refind_pair("    def __init__(self):", "        return None", 48, 2, &lines, &s, &e));
        CHECK(s == 46 && e == 48);
        // With the context either side -- which is what FoldAnchorFor
        // records and the session file carries -- the right copy wins
        // however far the rows moved: `class Thing10:` above it is the
        // only thing in the file that distinguishes it at all.
        FoldAnchorC with_context = anchor_for_line_list(&lines, 51, 53);
        CHECK(sv_eq_cstr(str_view(&with_context.before), "class Thing10:"));
        CHECK(refind(&with_context, 46, 2, &lines, &s, &e));
        CHECK(s == 51 && e == 53);
        CHECK(refind(&with_context, 5, 2, &lines, &s, &e));
        CHECK(s == 51 && e == 53);
        // Five lines added at the top: the fold is asked for at its old
        // rows and has to come back five lower, still under Thing10.
        StrList shifted = LINES("# a", "# b", "# c", "# d", "# e");
        append_lines(&shifted, &lines);
        CHECK(refind(&with_context, 51, 2, &shifted, &s, &e));
        CHECK(s == 56 && e == 58);
        CHECK(s > 0 && sv_eq_cstr(str_view(&shifted.items[(size_t)s - 1]), "class Thing10:"));
        strlist_free(&shifted);
        fold_anchor_free(&with_context);
        strlist_free(&lines);
    }
    // ShiftFoldListForTextSwap on a *scattered* rewrite -- a reformat, or
    // an agent editing three places at once. No single (at_row, count)
    // describes it, so the old arithmetic put the fold wherever the first
    // disagreement happened to be; the anchors put it on its text.
    {
        StrList before = LINES("import os", "", "def alpha(x):", "    total = 0", "    return total",
                                           "", "def beta(y):", "    if y:", "        return y", "    return -y");
        StrList after = LINES("import os", "import sys", "", "def alpha(x):", "    total = 0",
                                          "    return total", "", "def beta(y):", "    if y:", "        return y",
                                          "    return -y", "", "def gamma():", "    pass");
        FoldList folds = FOLDS(CLOSED_FOLD(2, 4), CLOSED_FOLD(6, 9));
        shift_for_swap(&folds, &before, &after);
        CHECK(has_fold(&folds, 3, 5));   // def alpha, one row down
        CHECK(has_fold(&folds, 7, 10));  // def beta, likewise
        folds_list_free(&folds);
        strlist_free(&after);
        strlist_free(&before);
    }
    // A fold whose own text the swap deleted outright goes away, rather
    // than coming back over whatever moved into those rows.
    {
        StrList before = LINES("a", "def gone():", "    x = 1", "    return x", "z", "end");
        StrList after = LINES("a", "z", "end");
        FoldList folds = FOLDS(CLOSED_FOLD(1, 3));
        shift_for_swap(&folds, &before, &after);
        CHECK(folds.len == 0);
        folds_list_free(&folds);
        strlist_free(&after);
        strlist_free(&before);
    }

    // --- Nested folds through the anchor paths -----------------------------
    //
    // Python is nested folds by default: a class, and a fold per method
    // inside it. Each fold is re-found by its own text, which on its own
    // is not enough -- the lookups are independent, so an inner fold can
    // match a copy of its last line *below* its parent and come back as a
    // range that crosses out of it, and NormalizeFoldList resolves a
    // crossing by widening the outer fold. The class the user folded then
    // silently covers whatever followed it.
    {
        StrList klass = LINES(
            "class Gamma:",          // 0  outer
            "    def one(self):",    // 1  inner A
            "        return 1",      // 2
            "",                      // 3
            "    def two(self):",    // 4  inner B
            "        return 2",      // 5
            "",                      // 6
            "    done = True",       // 7  outer ends
            "",                      // 8
            "print(1)",              // 9
        );
        // Two lines added above the class: every fold moves by two and
        // the nesting is unchanged.
        {
            StrList after = LINES("# a", "# b");
            append_lines(&after, &klass);
            FoldList folds = FOLDS(CLOSED_FOLD(0, 7), CLOSED_FOLD(1, 2), CLOSED_FOLD(4, 5));
            shift_for_swap(&folds, &klass, &after);
            CHECK(has_fold(&folds, 2, 9) && has_fold(&folds, 3, 4) && has_fold(&folds, 6, 7));
            CHECK(every_closed_fold_is_reachable(&folds));
            folds_list_free(&folds);
            strlist_free(&after);
        }
        // A line added inside the first method: that fold grows, the
        // class grows with it, and the second method slides down.
        {
            StrList after = copy_lines(&klass);
            insert_lines(&after, 2, 1, "        x = 1");
            FoldList folds = FOLDS(CLOSED_FOLD(0, 7), CLOSED_FOLD(1, 2), CLOSED_FOLD(4, 5));
            shift_for_swap(&folds, &klass, &after);
            CHECK(has_fold(&folds, 0, 8) && has_fold(&folds, 1, 3) && has_fold(&folds, 5, 6));
            folds_list_free(&folds);
            strlist_free(&after);
        }
        // The first method deleted outright: its fold goes, the class and
        // the other method stay on their own text.
        {
            StrList after = copy_lines(&klass);
            erase_lines(&after, 1, 4 - 1);
            FoldList folds = FOLDS(CLOSED_FOLD(0, 7), CLOSED_FOLD(1, 2), CLOSED_FOLD(4, 5));
            shift_for_swap(&folds, &klass, &after);
            CHECK(folds.len == 2);
            CHECK(has_fold(&folds, 0, 4) && has_fold(&folds, 1, 2));
            folds_list_free(&folds);
            strlist_free(&after);
        }
        // The *outer* fold's own last line rewritten, so its anchor fails
        // and it falls back to arithmetic while its children anchor
        // normally -- the mixed case, which still has to come out nested.
        {
            StrList after = LINES("# a", "# b", "# c");
            append_lines(&after, &klass);
            str_set(&after.items[3 + 7], SV_LIT("    done = False"));
            FoldList folds = FOLDS(CLOSED_FOLD(0, 7), CLOSED_FOLD(1, 2), CLOSED_FOLD(4, 5));
            shift_for_swap(&folds, &klass, &after);
            CHECK(has_fold(&folds, 3, 10) && has_fold(&folds, 4, 5) && has_fold(&folds, 7, 8));
            CHECK(every_closed_fold_is_reachable(&folds));
            folds_list_free(&folds);
            strlist_free(&after);
        }
        strlist_free(&klass);
    }
    // The crossing case itself: an inner fold whose last line was
    // rewritten, with an identical copy of that line sitting just below
    // its parent. Found freely, the inner fold lands on [2..6] and drags
    // the class out to row 6 with it; confined to its parent, it does not.
    {
        StrList before = LINES(
            "class Gamma:",        // 0  outer
            "    def one(self):",  // 1  inner
            "        return 1",    // 2  inner's last line
            "    done = True",     // 3  outer ends
            "",                    // 4
            "        return 1",    // 5  the same text, outside the class
            "print(1)",            // 6
        );
        StrList after = LINES("# header");
        append_lines(&after, &before);
        str_set(&after.items[1 + 2], SV_LIT("        return 42"));  // the inner fold's last line, edited
        FoldList folds = FOLDS(CLOSED_FOLD(0, 3), CLOSED_FOLD(1, 2));
        shift_for_swap(&folds, &before, &after);
        CHECK(has_fold(&folds, 1, 4));           // the class, moved by the header line
        CHECK(!has_fold(&folds, 1, 6));          // and NOT widened to swallow what follows it
        for (size_t i = 0; i < folds.len; i++) CHECK(folds.items[i].end_row <= 4);
        CHECK(every_closed_fold_is_reachable(&folds));
        folds_list_free(&folds);
        strlist_free(&after);
        strlist_free(&before);
    }
    // Same shape through the replace path (:Format). The inner fold's
    // text is genuinely gone from inside its parent, so it is dropped --
    // never placed on the copy below.
    {
        StrList before = LINES(
            "class Gamma:", "    def one(self):", "        return 1", "    done = True", "", "        return 1",
            "print(1)",
        );
        StrList after = LINES("# header");
        append_lines(&after, &before);
        str_set(&after.items[1 + 2], SV_LIT("        return 42"));
        FoldList folds = FOLDS(CLOSED_FOLD(0, 3), CLOSED_FOLD(1, 2));
        Anchors anchors = anchors_for(&folds, &before);
        shift_for_replace(&folds, &anchors, 0, (int)before.len, (int)after.len, &after);
        CHECK(has_fold(&folds, 1, 4));
        for (size_t i = 0; i < folds.len; i++) CHECK(folds.items[i].end_row <= 4);
        free_anchors(&anchors);
        folds_list_free(&folds);
        strlist_free(&after);
        strlist_free(&before);
    }
    // RefindFoldsByAnchors' own contract: a child is looked for inside its
    // parent's *new* range, not the whole file.
    {
        StrList before = LINES("class A:", "    def m(self):", "        pass", "x = 1");
        StrList after = LINES("# one", "# two");
        append_lines(&after, &before);
        FoldList folds = FOLDS(CLOSED_FOLD(0, 2), CLOSED_FOLD(1, 2));
        Anchors anchors = anchors_for(&folds, &before);
        RefoundFoldC *got = refind_all(&folds, &anchors, &after);
        CHECK(got != NULL);
        CHECK(got[0].found && got[0].start_row == 2 && got[0].end_row == 4);
        CHECK(got[1].found && got[1].start_row == 3 && got[1].end_row == 4);
        free(got);
        free_anchors(&anchors);
        folds_list_free(&folds);
        strlist_free(&after);
        strlist_free(&before);
    }

    // --- line_edit.h: the rule marks and folds share --------------------
    // One row, one edit. A row at or below an insertion point moves down
    // by it; one above does not move at all.
    {
        CHECK(line_edit_shift_row(20, 9, 4, 104, false) == 24);
        CHECK(line_edit_shift_row(9, 9, 4, 104, false) == 13);
        CHECK(line_edit_shift_row(8, 9, 4, 104, false) == 8);
    }
    // A deletion: below the run, move up by it; strictly inside it,
    // collapse to the deletion point -- the text that row named is gone,
    // and where it was is the nearest honest answer. Above it, stay.
    {
        CHECK(line_edit_shift_row(20, 9, -4, 96, false) == 16);
        CHECK(line_edit_shift_row(11, 9, -4, 96, false) == 9);   // inside the deleted run
        CHECK(line_edit_shift_row(13, 9, -4, 96, false) == 9);   // first surviving row
        CHECK(line_edit_shift_row(8, 9, -4, 96, false) == 8);
    }
    // Never out of the buffer, whichever way the edit went.
    {
        CHECK(line_edit_shift_row(95, 0, 4, 10, false) == 9);
        CHECK(line_edit_shift_row(5, 0, -90, 1, false) == 0);
    }
    // FirstDifferingRow: where an undo's edit actually starts.
    {
        StrList a = LINES("x", "y", "z");
        CHECK(first_difference(&a, &a) == 3);                                   // identical
        CHECK(first_difference_and_free(&a, LINES("x", "y")) == 2);                          // one is a prefix
        CHECK(first_difference_and_free(&a, LINES("x", "Q", "z")) == 1);                     // differs in the middle
        CHECK(first_difference_and_free(&a, LINES("Q", "y", "z")) == 0);                     // differs at the top
        CHECK(first_difference_and_free(&a, (StrList){0}) == 0);                                  // emptied
        CHECK(first_difference(&(StrList){0}, &a) == 0);
        strlist_free(&a);
    }

    puts("mep-fold-test: all checks passed");
    return 0;
}
