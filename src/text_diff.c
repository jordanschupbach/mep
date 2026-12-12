#include "text_diff.h"

#include <stdlib.h>

#include "base/array.h"
#include "base/mem.h"

static void push_hunk(TextDiffHunks *out, int old_start, int old_count, int new_start, int new_count) {
    out->items = (TextDiffHunk *)array_grow_(out->items, &out->cap, out->len + 1, sizeof *out->items);
    TextDiffHunk h = {old_start, old_count, new_start, new_count};
    out->items[out->len++] = h;
}

// What text_diff_myers reports when the edit distance runs past
// TEXT_DIFF_MAX_EDIT_DISTANCE: the whole of `a` replaced by the whole of `b`.
// Identical in shape to what the search itself produces for an input
// with no shared lines at all (both starts are 1, the first line of
// each side), so a caller can't tell the bound was hit except by the
// hunk being large.
static void whole_file_hunk(TextDiffHunks *out, int n, int m) {
    if (n == 0 && m == 0) return;
    push_hunk(out, 1, n, 1, m);
}

void text_diff_myers(const StrView *a, size_t a_len, const StrView *b, size_t b_len, TextDiffHunks *out) {
    const int n = (int)a_len, m = (int)b_len;
    if (n + m == 0) return;
    // The search runs to at most TEXT_DIFF_MAX_EDIT_DISTANCE (see text_diff.h
    // for why it has to stop somewhere), so both the per-step V array and the
    // trace are sized against that bound rather than against the input.
    const int max_d = n + m < TEXT_DIFF_MAX_EDIT_DISTANCE ? n + m : TEXT_DIFF_MAX_EDIT_DISTANCE;
    // v[k + max_d]: the x-coordinate of the furthest-reaching D-path on diagonal k.
    int *v = (int *)xcalloc((size_t)(2 * max_d + 1), sizeof *v);
    // The trace keeps, for each step d, v's diagonals -d..d -- only those are
    // live at step d, so it is O(D^2) memory rather than O(D * (N + M)), and
    // on a big input with a big D that is the difference between gigabytes
    // and megabytes. Step d's 2d+1 entries start at d*d (the sum of the
    // earlier steps' sizes), so the whole trace is one flat array.
    int *trace = NULL;
    size_t trace_cap = 0;
    int found_d = -1;
    for (int d = 0; d <= max_d; d++) {
        const size_t base = (size_t)d * (size_t)d;
        trace = (int *)array_grow_(trace, &trace_cap, base + (size_t)(2 * d + 1), sizeof *trace);
        for (int k = -d; k <= d; k++) trace[base + (size_t)(k + d)] = v[k + max_d];
        for (int k = -d; k <= d; k += 2) {
            int x;
            if (k == -d || (k != d && v[k - 1 + max_d] < v[k + 1 + max_d])) {
                x = v[k + 1 + max_d];
            } else {
                x = v[k - 1 + max_d] + 1;
            }
            int y = x - k;
            while (x < n && y < m && sv_eq(a[x], b[y])) {
                x++;
                y++;
            }
            v[k + max_d] = x;
            if (x >= n && y >= m) {
                found_d = d;
                break;
            }
        }
        if (found_d >= 0) break;
    }
    free(v);

    // The two sides are too far apart to describe usefully line by line
    // (or at all, within the bound) -- say so as one hunk rather than
    // spending the memory to spell it out. See text_diff.h.
    if (found_d < 0) {
        free(trace);
        whole_file_hunk(out, n, m);
        return;
    }

    // Walk the recorded traces backward from (n,m) to (0,0), emitting
    // per-line ops ('=' both, '-' only in a, '+' only in b), then coalesce
    // contiguous runs into hunks below.
    char *ops = (char *)xmalloc((size_t)(n + m) + 1);
    size_t nops = 0;
    int x = n, y = m;
    for (int d = found_d; d > 0; d--) {
        const int *vd = trace + (size_t)d * (size_t)d;  // diagonal k at vd[k + d]
        const int k = x - y;
        const int prev_k = (k == -d || (k != d && vd[k - 1 + d] < vd[k + 1 + d])) ? k + 1 : k - 1;
        const int prev_x = vd[prev_k + d];
        const int prev_y = prev_x - prev_k;
        while (x > prev_x && y > prev_y) {
            ops[nops++] = '=';
            x--;
            y--;
        }
        if (x == prev_x) {
            ops[nops++] = '+';
            y--;
        } else {
            ops[nops++] = '-';
            x--;
        }
    }
    while (x > 0 && y > 0) {
        ops[nops++] = '=';
        x--;
        y--;
    }
    free(trace);
    // Reverse into forward order.
    for (size_t i = 0, j = nops; i + 1 < j; i++, j--) {
        const char t = ops[i];
        ops[i] = ops[j - 1];
        ops[j - 1] = t;
    }

    size_t i = 0;
    int a_pos = 0, b_pos = 0;  // 0-indexed count of `a`/`b` lines consumed so far
    while (i < nops) {
        if (ops[i] == '=') {
            a_pos++;
            b_pos++;
            i++;
            continue;
        }
        // A pure insertion has no `a` anchor of its own -- gitsigns
        // convention: report it at the line *after* which it was inserted
        // (0 if at the very top), i.e. `a_pos` (0-indexed) before the hunk.
        const int old_start = a_pos, new_start = b_pos;
        int old_count = 0, new_count = 0;
        while (i < nops && ops[i] != '=') {
            if (ops[i] == '-') {
                old_count++;
                a_pos++;
            } else {
                new_count++;
                b_pos++;
            }
            i++;
        }
        push_hunk(out, old_start + 1, old_count, new_start + 1, new_count);
    }
    free(ops);
}
