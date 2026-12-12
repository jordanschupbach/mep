#include "folds.h"

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int absi(int v) { return v < 0 ? -v : v; }

void folds_list_free(FoldList *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].provider);
    free(l->items);
    l->items = NULL;
    l->len = l->cap = 0;
}

void folds_list_push(FoldList *l, int start_row, int end_row, bool closed, StrView provider) {
    l->items = (FoldSpan *)array_grow_(l->items, &l->cap, l->len + 1, sizeof *l->items);
    FoldSpan *f = &l->items[l->len++];
    f->start_row = start_row;
    f->end_row = end_row;
    f->closed = closed;
    f->provider = str_from(provider);
}

// Removes every fold no longer spanning at least two rows, keeping order.
static void drop_empty(FoldList *folds) {
    size_t w = 0;
    for (size_t i = 0; i < folds->len; i++) {
        if (folds->items[i].start_row >= folds->items[i].end_row) {
            str_free(&folds->items[i].provider);
            continue;
        }
        folds->items[w++] = folds->items[i];
    }
    folds->len = w;
}

static int cmp_outer_first(const void *pa, const void *pb, void *ctx) {
    (void)ctx;
    const FoldSpan *a = (const FoldSpan *)pa, *b = (const FoldSpan *)pb;
    if (a->start_row != b->start_row) return a->start_row < b->start_row ? -1 : 1;
    if (a->end_row != b->end_row) return a->end_row > b->end_row ? -1 : 1;
    return 0;
}

void folds_normalize(FoldList *folds, int line_count) {
    if (folds->len == 0) return;
    const int last = line_count - 1 > 0 ? line_count - 1 : 0;
    for (size_t i = 0; i < folds->len; i++) {
        FoldSpan *f = &folds->items[i];
        if (f->start_row > f->end_row) {
            const int t = f->start_row;
            f->start_row = f->end_row;
            f->end_row = t;
        }
        f->start_row = clampi(f->start_row, 0, last);
        f->end_row = clampi(f->end_row, 0, last);
    }
    drop_empty(folds);
    if (folds->len == 0) return;
    sort_stable(folds->items, folds->len, sizeof *folds->items, cmp_outer_first, NULL);
    for (int pass = 0; pass < 4; pass++) {
        bool changed = false;
        for (size_t i = 0; i < folds->len; i++) {
            for (size_t j = i + 1; j < folds->len; j++) {
                if (folds->items[j].start_row <= folds->items[i].end_row &&
                    folds->items[j].end_row > folds->items[i].end_row) {
                    folds->items[i].end_row = folds->items[j].end_row;
                    changed = true;
                }
            }
        }
        if (!changed) break;
        sort_stable(folds->items, folds->len, sizeof *folds->items, cmp_outer_first, NULL);
    }
    // Merge exact duplicates into the first of each run.
    size_t w = 0;
    for (size_t i = 0; i < folds->len; i++) {
        FoldSpan *f = &folds->items[i];
        if (w > 0 && folds->items[w - 1].start_row == f->start_row && folds->items[w - 1].end_row == f->end_row) {
            FoldSpan *keep = &folds->items[w - 1];
            keep->closed = keep->closed || f->closed;
            if (sv_eq(str_view(&f->provider), SV_LIT("manual"))) str_set(&keep->provider, SV_LIT("manual"));
            str_free(&f->provider);
            continue;
        }
        folds->items[w++] = *f;
    }
    folds->len = w;
}

void folds_shift(FoldList *folds, int at_row, int count, int line_count) {
    if (count == 0 || folds->len == 0) return;
    for (size_t i = 0; i < folds->len; i++) {
        FoldSpan *f = &folds->items[i];
        f->start_row = line_edit_shift_row(f->start_row, at_row, count, line_count, false);
        f->end_row = line_edit_shift_row(f->end_row, at_row, count, line_count, true);
    }
    drop_empty(folds);
    folds_normalize(folds, line_count);
}

void fold_anchor_free(FoldAnchorC *a) {
    str_free(&a->head);
    str_free(&a->tail);
    str_free(&a->before);
    str_free(&a->after);
}

bool fold_anchor_usable(StrView line) {
    for (size_t i = 0; i < line.len; i++) {
        const char c = line.ptr[i];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return true;
    }
    return false;
}

static int missed_context(const FoldAnchorC *anchor, const StrView *lines, int file_last, int r, int e) {
    int missed = 0;
    if (fold_anchor_usable(str_view(&anchor->before)) && !(r > 0 && sv_eq(lines[r - 1], str_view(&anchor->before))))
        missed++;
    if (fold_anchor_usable(str_view(&anchor->after)) &&
        !(e < file_last && sv_eq(lines[e + 1], str_view(&anchor->after))))
        missed++;
    return missed;
}

bool folds_refind_by_anchor(const FoldAnchorC *anchor, int want_start, int want_span, const StrView *lines,
                            size_t nlines, int *start, int *end, int window_lo, int window_hi) {
    if (nlines == 0 || want_span <= 0 || !fold_anchor_usable(str_view(&anchor->head))) return false;
    const int file_last = (int)nlines - 1;
    const int last = (window_hi < 0 || window_hi > file_last) ? file_last : window_hi;
    const int first = clampi(window_lo, 0, last);
    const StrView head = str_view(&anchor->head), tail = str_view(&anchor->tail);
    const bool tail_usable = fold_anchor_usable(tail);
    if (want_start >= first && want_start + want_span <= last && sv_eq(lines[want_start], head) &&
        (!tail_usable || sv_eq(lines[want_start + want_span], tail)) &&
        missed_context(anchor, lines, file_last, want_start, want_start + want_span) == 0) {
        *start = want_start;
        *end = want_start + want_span;
        return true;
    }
    int best_start = -1, best_end = -1;
    int best_cost[3] = {0, 0, 0};
    for (int r = first; r <= last; r++) {
        if (!sv_eq(lines[r], head)) continue;
        int e = -1;
        if (tail_usable) {
            for (int c = r + 1; c <= last; c++) {
                if (!sv_eq(lines[c], tail)) continue;
                if (e < 0 || absi((c - r) - want_span) < absi((e - r) - want_span)) e = c;
            }
            if (e < 0) continue;  // its last line is gone: this candidate is not the fold
        } else {
            e = r + want_span;
            if (e > last) continue;
        }
        const int cost[3] = {missed_context(anchor, lines, file_last, r, e), absi(r - want_start),
                             absi((e - r) - want_span)};
        // std::tuple's lexicographic <, as the C++ compared costs.
        const bool better = best_start < 0 || cost[0] < best_cost[0] ||
                            (cost[0] == best_cost[0] &&
                             (cost[1] < best_cost[1] || (cost[1] == best_cost[1] && cost[2] < best_cost[2])));
        if (better) {
            best_start = r;
            best_end = e;
            memcpy(best_cost, cost, sizeof cost);
        }
    }
    if (best_start < 0) return false;
    *start = best_start;
    *end = best_end;
    return true;
}

FoldAnchorC fold_anchor_for(const StrView *lines, size_t nlines, int start_row, int end_row) {
    FoldAnchorC a = {STR_INIT, STR_INIT, STR_INIT, STR_INIT};
    const int last = (int)nlines - 1;
    if (start_row < 0 || end_row > last || start_row > end_row) return a;
    a.head = str_from(lines[start_row]);
    a.tail = str_from(lines[end_row]);
    if (start_row > 0) a.before = str_from(lines[start_row - 1]);
    if (end_row < last) a.after = str_from(lines[end_row + 1]);
    return a;
}

bool folds_row_hidden(const FoldSpan *folds, size_t nfolds, int row, int *fold_start_row) {
    const FoldSpan *outermost = NULL;
    for (size_t i = 0; i < nfolds; i++) {
        const FoldSpan *f = &folds[i];
        if (!f->closed || row <= f->start_row || row > f->end_row) continue;
        if (outermost == NULL || f->start_row < outermost->start_row) outermost = f;
    }
    if (outermost == NULL) return false;
    if (fold_start_row != NULL) *fold_start_row = outermost->start_row;
    return true;
}

typedef struct OrderCtx {
    const FoldSpan *folds;
} OrderCtx;

static int cmp_order(const void *pa, const void *pb, void *ctx) {
    const FoldSpan *folds = ((const OrderCtx *)ctx)->folds;
    const FoldSpan *a = &folds[*(const size_t *)pa], *b = &folds[*(const size_t *)pb];
    return cmp_outer_first(a, b, NULL);
}

RefoundFoldC *folds_refind_by_anchors(const FoldSpan *folds, size_t nfolds, const FoldAnchorC *anchors, size_t nanchors,
                                      const StrView *lines, size_t nlines) {
    RefoundFoldC *out = (RefoundFoldC *)xcalloc(nfolds ? nfolds : 1, sizeof *out);
    if (nfolds == 0) return out;
    size_t *order = (size_t *)xmalloc(nfolds * sizeof *order);
    for (size_t i = 0; i < nfolds; i++) order[i] = i;
    OrderCtx octx = {folds};
    sort_stable(order, nfolds, sizeof *order, cmp_order, &octx);
    // parent[i]: the innermost other fold strictly containing fold i (nfolds = none).
    size_t *parent = (size_t *)xmalloc(nfolds * sizeof *parent);
    for (size_t i = 0; i < nfolds; i++) parent[i] = nfolds;
    for (size_t i = 0; i < nfolds; i++) {
        for (size_t j = 0; j < nfolds; j++) {
            if (i == j) continue;
            const bool contains = folds[j].start_row <= folds[i].start_row && folds[j].end_row >= folds[i].end_row &&
                                  (folds[j].start_row < folds[i].start_row || folds[j].end_row > folds[i].end_row);
            if (!contains) continue;
            if (parent[i] == nfolds || folds[j].start_row > folds[parent[i]].start_row ||
                folds[j].end_row < folds[parent[i]].end_row) {
                parent[i] = j;
            }
        }
    }
    for (size_t k = 0; k < nfolds; k++) {
        const size_t idx = order[k];
        if (idx >= nanchors) continue;
        int lo = 0, hi = -1;  // the whole file, unless a parent narrows it
        const size_t p = parent[idx];
        if (p < nfolds && out[p].found) {
            lo = out[p].start_row;
            hi = out[p].end_row;
        }
        int start = 0, end = 0;
        if (folds_refind_by_anchor(&anchors[idx], folds[idx].start_row, folds[idx].end_row - folds[idx].start_row, lines,
                                   nlines, &start, &end, lo, hi)) {
            out[idx].found = true;
            out[idx].start_row = start;
            out[idx].end_row = end;
        }
    }
    free(parent);
    free(order);
    return out;
}

void folds_shift_for_replace(FoldList *folds, const FoldAnchorC *anchors, size_t nanchors, int at_row, int removed,
                             int inserted, const StrView *lines, size_t nlines) {
    if (folds->len == 0) return;
    const int line_count = (int)nlines;
    RefoundFoldC *refound = folds_refind_by_anchors(folds->items, folds->len, anchors, nanchors, lines, nlines);
    size_t w = 0;
    for (size_t i = 0; i < folds->len; i++) {
        FoldSpan moved = folds->items[i];
        if (refound[i].found) {
            moved.start_row = refound[i].start_row;
            moved.end_row = refound[i].end_row;
        } else {
            moved.start_row = line_edit_shift_row(moved.start_row, at_row, -removed, line_count, false);
            moved.end_row = line_edit_shift_row(moved.end_row, at_row, -removed, line_count, true);
            moved.start_row = line_edit_shift_row(moved.start_row, at_row, inserted, line_count, false);
            moved.end_row = line_edit_shift_row(moved.end_row, at_row, inserted, line_count, true);
        }
        if (moved.start_row < moved.end_row) folds->items[w++] = moved;
        else str_free(&moved.provider);
    }
    folds->len = w;
    free(refound);
    folds_normalize(folds, line_count);
}

void folds_shift_for_text_swap(FoldList *folds, const StrView *before, size_t nbefore, const StrView *after,
                               size_t nafter) {
    if (folds->len == 0) return;
    const int delta = (int)nafter - (int)nbefore;
    if (delta == 0) return;  // same line count: no row moved, whatever the text now says
    FoldAnchorC *anchors = (FoldAnchorC *)xmalloc(folds->len * sizeof *anchors);
    for (size_t i = 0; i < folds->len; i++)
        anchors[i] = fold_anchor_for(before, nbefore, folds->items[i].start_row, folds->items[i].end_row);
    RefoundFoldC *refound = folds_refind_by_anchors(folds->items, folds->len, anchors, folds->len, after, nafter);
    for (size_t i = 0; i < folds->len; i++) fold_anchor_free(&anchors[i]);
    free(anchors);
    // Anchored folds take their new rows; the rest shift as a line edit at
    // the first differing row, then come after the anchored ones.
    FoldList anchored = {NULL, 0, 0}, unanchored = {NULL, 0, 0};
    for (size_t i = 0; i < folds->len; i++) {
        FoldSpan f = folds->items[i];
        FoldList *into = refound[i].found ? &anchored : &unanchored;
        if (refound[i].found) {
            f.start_row = refound[i].start_row;
            f.end_row = refound[i].end_row;
        }
        into->items = (FoldSpan *)array_grow_(into->items, &into->cap, into->len + 1, sizeof *into->items);
        into->items[into->len++] = f;  // moves the provider string
    }
    free(refound);
    free(folds->items);
    folds->items = NULL;
    folds->len = folds->cap = 0;
    if (unanchored.len > 0) {
        folds_shift(&unanchored, line_edit_first_differing_row(before, nbefore, after, nafter), delta, (int)nafter);
        for (size_t i = 0; i < unanchored.len; i++) {
            anchored.items = (FoldSpan *)array_grow_(anchored.items, &anchored.cap, anchored.len + 1, sizeof *anchored.items);
            anchored.items[anchored.len++] = unanchored.items[i];
        }
        free(unanchored.items);
    }
    *folds = anchored;
    folds_normalize(folds, (int)nafter);
}
