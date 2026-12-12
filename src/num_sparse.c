#include "num_sparse.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/sort.h"

// Index helper: every container here is indexed by int (DOF numbers, matrix
// rows) but addressed by size_t, so the conversion happens in one place.
static size_t U(int i) { return (size_t)i; }

static void ints_assign(NumInts *a, size_t n, int value) {
    array_reserve(a, n ? n : 1);
    for (size_t i = 0; i < n; i++) a->items[i] = value;
    a->len = n;
}

static void doubles_assign(NumDoubles *a, size_t n, double value) {
    array_reserve(a, n ? n : 1);
    for (size_t i = 0; i < n; i++) a->items[i] = value;
    a->len = n;
}

static void doubles_copy(NumDoubles *dst, const double *src, size_t n) {
    array_reserve(dst, n ? n : 1);
    if (n) memcpy(dst->items, src, n * sizeof(double));
    dst->len = n;
}

// ---------------------------------------------------------------------
// SparseMatrix
// ---------------------------------------------------------------------

void num_csr_free(NumCsr *m) {
    free(m->row_start);
    free(m->col_index);
    free(m->values);
    const NumCsr empty = NUM_CSR_INIT;
    *m = empty;
}

void num_csr_copy(NumCsr *dst, const NumCsr *src) {
    if (dst == src) return;
    NumCsr out = NUM_CSR_INIT;
    out.rows = src->rows;
    out.cols = src->cols;
    out.nnz = src->nnz;
    if (src->row_start) {
        out.row_start = (int *)xmalloc(xmul(U(src->rows) + 1, sizeof(int)));
        memcpy(out.row_start, src->row_start, (U(src->rows) + 1) * sizeof(int));
    }
    out.col_index = (int *)xmalloc(xmul(src->nnz ? U(src->nnz) : 1, sizeof(int)));
    out.values = (double *)xmalloc(xmul(src->nnz ? U(src->nnz) : 1, sizeof(double)));
    if (src->nnz) {
        memcpy(out.col_index, src->col_index, U(src->nnz) * sizeof(int));
        memcpy(out.values, src->values, U(src->nnz) * sizeof(double));
    }
    num_csr_free(dst);
    *dst = out;
}

typedef struct Triplets {
    NumTriplet *items;
    size_t len, cap;
} Triplets;

static int col_of_cmp(const void *a, const void *b, void *ctx) {
    const int *cols = (const int *)ctx;
    const int x = cols[*(const int *)a], y = cols[*(const int *)b];
    return x < y ? -1 : x > y;
}

void num_csr_from_triplets(int rows, int cols, const NumTriplet *triplets, size_t count, NumCsr *out) {
    num_csr_free(out);
    if (rows <= 0 || cols <= 0) return;
    out->rows = rows;
    out->cols = cols;

    // Counting sort into rows, then sort each row by column and sum
    // duplicates in one pass. Avoids building an intermediate map, which for
    // an assembly of millions of triplets dominates everything else.
    int *counts = (int *)xcalloc(U(rows) + 1, sizeof(int));
    for (size_t k = 0; k < count; k++) {
        const NumTriplet *t = &triplets[k];
        if (t->row < 0 || t->row >= rows || t->col < 0 || t->col >= cols) continue;
        ++counts[U(t->row) + 1];
    }
    for (int i = 0; i < rows; ++i) counts[U(i) + 1] += counts[U(i)];
    const int total = counts[U(rows)];

    int *scratch_col = (int *)xcalloc(total ? U(total) : 1, sizeof(int));
    double *scratch_val = (double *)xcalloc(total ? U(total) : 1, sizeof(double));
    int *cursor = (int *)xmalloc(xmul(U(rows) + 1, sizeof(int)));
    memcpy(cursor, counts, (U(rows) + 1) * sizeof(int));
    for (size_t k = 0; k < count; k++) {
        const NumTriplet *t = &triplets[k];
        if (t->row < 0 || t->row >= rows || t->col < 0 || t->col >= cols) continue;
        const int p = cursor[U(t->row)]++;
        scratch_col[U(p)] = t->col;
        scratch_val[U(p)] = t->value;
    }

    out->row_start = (int *)xcalloc(U(rows) + 1, sizeof(int));
    out->col_index = (int *)xmalloc(xmul(total ? U(total) : 1, sizeof(int)));
    out->values = (double *)xmalloc(xmul(total ? U(total) : 1, sizeof(double)));
    int nnz = 0;
    NumInts order = {NULL, 0, 0};
    for (int r = 0; r < rows; ++r) {
        const int begin = counts[U(r)];
        const int end = counts[U(r) + 1];
        const int n = end - begin;
        array_reserve(&order, n ? U(n) : 1);
        for (int i = 0; i < n; i++) order.items[i] = begin + i;
        order.len = U(n);
        // std::sort's order, exactly: the order duplicates are summed in
        // decides the low bits of the sum.
        sort_like_std(order.items, order.len, sizeof(int), col_of_cmp, scratch_col);
        int i = 0;
        while (i < n) {
            const int col = scratch_col[order.items[i]];
            double sum = 0.0;
            while (i < n && scratch_col[order.items[i]] == col) {
                sum += scratch_val[order.items[i]];
                ++i;
            }
            // Exact zeros are dropped: they cost memory and factorization
            // time forever after, and an assembled coefficient that cancels
            // to exactly zero carries no structural meaning.
            if (sum != 0.0) {
                out->col_index[nnz] = col;
                out->values[nnz] = sum;
                nnz++;
            }
        }
        out->row_start[U(r) + 1] = nnz;
    }
    out->nnz = nnz;
    array_free(&order);
    free(counts);
    free(scratch_col);
    free(scratch_val);
    free(cursor);
}

void num_csr_identity(int n, NumCsr *out) {
    Triplets t = {NULL, 0, 0};
    for (int i = 0; i < n; ++i) {
        const NumTriplet e = {i, i, 1.0};
        array_push(&t, e);
    }
    num_csr_from_triplets(n, n, t.items, t.len, out);
    array_free(&t);
}

double num_csr_at(const NumCsr *m, int row, int col) {
    if (row < 0 || row >= m->rows || col < 0 || col >= m->cols) return 0.0;
    int lo = m->row_start[U(row)], hi = m->row_start[U(row) + 1];
    const int end = hi;
    while (lo < hi) {  // lower_bound
        const int mid = lo + (hi - lo) / 2;
        if (m->col_index[mid] < col) lo = mid + 1;
        else hi = mid;
    }
    if (lo == end || m->col_index[lo] != col) return 0.0;
    return m->values[lo];
}

void num_csr_multiply(const NumCsr *m, const double *x, size_t xlen, NumDoubles *y) {
    doubles_assign(y, U(m->rows), 0.0);
    if ((int)xlen != m->cols) return;
    for (int r = 0; r < m->rows; ++r) {
        double sum = 0.0;
        for (int p = m->row_start[U(r)]; p < m->row_start[U(r) + 1]; ++p) sum += m->values[p] * x[m->col_index[p]];
        y->items[r] = sum;
    }
}

void num_csr_multiply_transposed(const NumCsr *m, const double *x, size_t xlen, NumDoubles *y) {
    doubles_assign(y, U(m->cols), 0.0);
    if ((int)xlen != m->rows) return;
    for (int r = 0; r < m->rows; ++r) {
        const double xr = x[r];
        if (xr == 0.0) continue;
        for (int p = m->row_start[U(r)]; p < m->row_start[U(r) + 1]; ++p) y->items[m->col_index[p]] += m->values[p] * xr;
    }
}

void num_csr_transposed(const NumCsr *m, NumCsr *out) {
    Triplets t = {NULL, 0, 0};
    array_reserve(&t, m->nnz ? U(m->nnz) : 1);
    for (int r = 0; r < m->rows; ++r)
        for (int p = m->row_start[U(r)]; p < m->row_start[U(r) + 1]; ++p) {
            const NumTriplet e = {m->col_index[p], r, m->values[p]};
            array_push(&t, e);
        }
    NumCsr result = NUM_CSR_INIT;
    num_csr_from_triplets(m->cols, m->rows, t.items, t.len, &result);
    array_free(&t);
    num_csr_free(out);
    *out = result;
}

void num_csr_transposed_times_self(const NumCsr *m, NumCsr *out) {
    // Row r of A contributes the outer product of that row with itself to
    // A^T*A. Accumulating row by row keeps the working set to one row's
    // pattern, rather than materializing A^T first.
    Triplets t = {NULL, 0, 0};
    for (int r = 0; r < m->rows; ++r) {
        const int begin = m->row_start[U(r)];
        const int end = m->row_start[U(r) + 1];
        for (int p = begin; p < end; ++p)
            for (int q = begin; q < end; ++q) {
                const NumTriplet e = {m->col_index[p], m->col_index[q], m->values[p] * m->values[q]};
                array_push(&t, e);
            }
    }
    NumCsr result = NUM_CSR_INIT;
    num_csr_from_triplets(m->cols, m->cols, t.items, t.len, &result);
    array_free(&t);
    num_csr_free(out);
    *out = result;
}

bool num_csr_is_symmetric(const NumCsr *m, double tol) {
    if (m->rows != m->cols) return false;
    for (int r = 0; r < m->rows; ++r)
        for (int p = m->row_start[U(r)]; p < m->row_start[U(r) + 1]; ++p) {
            const int c = m->col_index[p];
            if (fabs(m->values[p] - num_csr_at(m, c, r)) > tol) return false;
        }
    return true;
}

void num_csr_permuted(const NumCsr *m, const int *perm, size_t n, NumCsr *out) {
    NumInts inv = {NULL, 0, 0};
    num_invert_permutation(perm, n, &inv);
    Triplets t = {NULL, 0, 0};
    array_reserve(&t, m->nnz ? U(m->nnz) : 1);
    for (int r = 0; r < m->rows; ++r)
        for (int p = m->row_start[U(r)]; p < m->row_start[U(r) + 1]; ++p) {
            const NumTriplet e = {inv.items[r], inv.items[m->col_index[p]], m->values[p]};
            array_push(&t, e);
        }
    NumCsr result = NUM_CSR_INIT;
    num_csr_from_triplets(m->rows, m->cols, t.items, t.len, &result);
    array_free(&t);
    array_free(&inv);
    num_csr_free(out);
    *out = result;
}

// ---------------------------------------------------------------------
// Orderings
// ---------------------------------------------------------------------

void num_invert_permutation(const int *perm, size_t n, NumInts *inv) {
    ints_assign(inv, n, 0);
    for (size_t i = 0; i < n; ++i) inv->items[perm[i]] = (int)i;
}

static void ints_push(NumInts *a, int v) { array_push(a, v); }

static void adj_free(NumInts *adj, int n) {
    for (int i = 0; i < n; i++) array_free(&adj[i]);
    free(adj);
}

// Adjacency (the matrix graph), excluding self-loops. Both orderings work
// from this rather than from the matrix directly.
static NumInts *build_adjacency(const NumCsr *a) {
    const int n = a->rows;
    NumInts *adj = (NumInts *)xcalloc(n ? U(n) : 1, sizeof *adj);
    for (int r = 0; r < n; ++r)
        for (int p = a->row_start[U(r)]; p < a->row_start[U(r) + 1]; ++p) {
            const int c = a->col_index[p];
            if (c != r) ints_push(&adj[r], c);
        }
    return adj;
}

// A pseudo-peripheral node: one at (nearly) maximum eccentricity, which is
// where a Cuthill-McKee sweep should start to produce the narrowest band.
// Found by George and Liu's iteration -- sweep from any node, take a
// minimum-degree node in the last level, repeat while the eccentricity
// keeps rising. Bounded so a pathological graph cannot loop.
static int pseudo_peripheral_node(const NumInts *adj, int n, int start, NumInts *level) {
    int current = start;
    int best_eccentricity = -1;
    NumInts queue = {NULL, 0, 0};
    for (int sweep = 0; sweep < 16; ++sweep) {
        ints_assign(level, U(n), -1);
        queue.len = 0;
        ints_push(&queue, current);
        level->items[current] = 0;
        size_t head = 0;
        int max_level = 0;
        while (head < queue.len) {
            const int u = queue.items[head++];
            for (size_t k = 0; k < adj[u].len; k++) {
                const int v = adj[u].items[k];
                if (level->items[v] < 0) {
                    level->items[v] = level->items[u] + 1;
                    if (level->items[v] > max_level) max_level = level->items[v];
                    ints_push(&queue, v);
                }
            }
        }
        if (max_level <= best_eccentricity) break;
        best_eccentricity = max_level;
        // Restart from the least-connected node of the deepest level.
        int next = current;
        size_t best_degree = SIZE_MAX;
        for (int v = 0; v < n; ++v) {
            if (level->items[v] == max_level && adj[v].len < best_degree) {
                best_degree = adj[v].len;
                next = v;
            }
        }
        if (next == current) break;
        current = next;
    }
    array_free(&queue);
    return current;
}

static int degree_cmp(const void *a, const void *b, void *ctx) {
    const NumInts *adj = (const NumInts *)ctx;
    const size_t x = adj[*(const int *)a].len, y = adj[*(const int *)b].len;
    return x < y ? -1 : x > y;
}

static void cuthill_mckee(const NumCsr *a, NumInts *order) {
    const int n = a->rows;
    NumInts *adj = build_adjacency(a);
    char *visited = (char *)xcalloc(n ? U(n) : 1, 1);
    NumInts level = {NULL, 0, 0}, queue = {NULL, 0, 0}, neighbours = {NULL, 0, 0};
    order->len = 0;
    // Every connected component gets its own sweep -- a mesh of several
    // disconnected bodies (an assembly, Part E.6) is the normal case, not an
    // error, and a single BFS would silently order only one of them.
    for (int seed = 0; seed < n; ++seed) {
        if (visited[seed]) continue;
        const int start = pseudo_peripheral_node(adj, n, seed, &level);
        if (visited[start]) continue;
        queue.len = 0;
        ints_push(&queue, start);
        visited[start] = 1;
        size_t head = 0;
        while (head < queue.len) {
            const int u = queue.items[head++];
            ints_push(order, u);
            // Neighbours entered in increasing degree: the ordering that
            // makes Cuthill-McKee produce a narrow band rather than a merely
            // breadth-first one. (std::sort's tie order, exactly.)
            neighbours.len = 0;
            for (size_t k = 0; k < adj[u].len; k++)
                if (!visited[adj[u].items[k]]) ints_push(&neighbours, adj[u].items[k]);
            sort_like_std(neighbours.items, neighbours.len, sizeof(int), degree_cmp, adj);
            for (size_t k = 0; k < neighbours.len; k++) {
                visited[neighbours.items[k]] = 1;
                ints_push(&queue, neighbours.items[k]);
            }
        }
    }
    // The reversal is what turns Cuthill-McKee into *Reverse* Cuthill-McKee:
    // same bandwidth, but markedly less fill under factorization, which is
    // the property that matters here.
    for (size_t i = 0, j = order->len; i + 1 < j; i++, j--) {
        const int tmp = order->items[i];
        order->items[i] = order->items[j - 1];
        order->items[j - 1] = tmp;
    }
    array_free(&level);
    array_free(&queue);
    array_free(&neighbours);
    free(visited);
    adj_free(adj, n);
}

static int int_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y;
}

// Sorts and drops duplicates in place.
static void sort_unique(NumInts *v) {
    sort_stable(v->items, v->len, sizeof(int), int_cmp, NULL);
    size_t keep = 0;
    for (size_t i = 0; i < v->len; i++)
        if (keep == 0 || v->items[keep - 1] != v->items[i]) v->items[keep++] = v->items[i];
    v->len = keep;
}

static bool ints_equal(const NumInts *a, const NumInts *b) {
    return a->len == b->len && (a->len == 0 || memcmp(a->items, b->items, a->len * sizeof(int)) == 0);
}

typedef struct HashEntry {
    unsigned long long hash;
    int var;
} HashEntry;

static int hash_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const unsigned long long x = ((const HashEntry *)a)->hash, y = ((const HashEntry *)b)->hash;
    return x < y ? -1 : x > y;
}

// --- Approximate minimum degree -------------------------------------------
//
// THE POINT OF THE QUOTIENT GRAPH. Minimum degree works by forming the
// clique that elimination creates, explicitly: eliminate a node, and every
// pair of its neighbours gains an edge. That is exactly right and it is why
// the routine is quadratic -- a node of degree d costs d^2 edge insertions,
// and in three dimensions d grows as elimination proceeds, so the graph the
// algorithm is walking becomes far denser than the matrix it came from.
//
// AMD never forms the clique. An eliminated node becomes an *element*, and a
// live variable records which elements it touches rather than which
// variables they imply; the clique is represented by the element, in space
// proportional to its size rather than its size squared. Three further
// things make it fast enough to leave on:
//
//   * APPROXIMATE DEGREES. The bound |L_p \ i| + sum over the other
//     elements of |L_e \ L_p| is computable in one pass over the element
//     lists, is never smaller than the truth, and is exact whenever a
//     variable touches at most two elements -- which most of them do.
//   * SUPERVARIABLES. Variables with identical adjacency are
//     indistinguishable and can be eliminated together. On a structural
//     mesh the three degrees of freedom of a node have exactly the same
//     pattern, so the graph collapses threefold before anything else.
//   * MASS ELIMINATION AND ELEMENT ABSORPTION. A variable whose whole
//     remaining neighbourhood is the element just formed costs nothing to
//     eliminate next; an element whose variable list is contained in the
//     new one carries no information and is dropped.
//
// The result is a different ordering from exact minimum degree, not a worse
// one: the approximation is of the *degree*, a heuristic choice of pivot,
// not of the factorization.
static void approximate_minimum_degree(const NumCsr *a, NumInts *out) {
    const int n = a->rows;
    NumInts *initial = build_adjacency(a);
    NumInts *var_adj = (NumInts *)xcalloc(U(n), sizeof(NumInts));
    NumInts *elem_adj = (NumInts *)xcalloc(U(n), sizeof(NumInts));
    NumInts *elem_vars = (NumInts *)xcalloc(U(n), sizeof(NumInts));
    NumInts *members = (NumInts *)xcalloc(U(n), sizeof(NumInts));
    int *degree = (int *)xcalloc(U(n), sizeof(int));
    int *weight = (int *)xmalloc(xmul(U(n), sizeof(int)));
    int *elem_size = (int *)xcalloc(U(n), sizeof(int));
    char *alive = (char *)xmalloc(U(n));
    char *is_element = (char *)xcalloc(U(n), 1);
    for (int i = 0; i < n; i++) {
        weight[i] = 1;
        alive[i] = 1;
    }

    for (int i = 0; i < n; ++i) {
        NumInts *list = &var_adj[i];
        array_reserve(list, initial[i].len ? initial[i].len : 1);
        if (initial[i].len) memcpy(list->items, initial[i].items, initial[i].len * sizeof(int));
        list->len = initial[i].len;
        sort_unique(list);
        size_t keep = 0;  // remove i itself
        for (size_t k = 0; k < list->len; k++)
            if (list->items[k] != i) list->items[keep++] = list->items[k];
        list->len = keep;
        degree[i] = (int)list->len;
        ints_push(&members[i], i);
    }

    // Degree buckets with lazy deletion: a stale entry is recognised by its
    // degree no longer matching the bucket it sits in.
    NumInts *bucket = (NumInts *)xcalloc(U(n) + 1, sizeof(NumInts));
    for (int i = 0; i < n; ++i) ints_push(&bucket[degree[i]], i);
    int min_degree = 0;

    NumInts order = {NULL, 0, 0};
    int *mark = (int *)xmalloc(xmul(U(n), sizeof(int)));
    for (int i = 0; i < n; i++) mark[i] = -1;
    int *element_work = (int *)xcalloc(U(n), sizeof(int));
    char *element_seen = (char *)xcalloc(U(n), 1);
    int eliminated = 0;
    int stamp = 0;
    NumInts lp = {NULL, 0, 0}, kept = {NULL, 0, 0};
    struct {
        HashEntry *items;
        size_t len, cap;
    } by_hash = {NULL, 0, 0};

    while (eliminated < n) {
        int p = -1;
        while (min_degree <= n) {
            NumInts *at = &bucket[min_degree];
            while (at->len) {
                const int candidate = at->items[--at->len];
                if (!alive[candidate] || is_element[candidate]) continue;
                if (degree[candidate] != min_degree) continue;
                p = candidate;
                break;
            }
            if (p >= 0) break;
            ++min_degree;
        }
        if (p < 0) break;

        // L_p: every live variable reachable from p, through its own edges
        // and through the elements it touches.
        ++stamp;
        lp.len = 0;
        mark[p] = stamp;
        for (size_t k = 0; k < var_adj[p].len; k++) {
            const int v = var_adj[p].items[k];
            if (!alive[v] || is_element[v] || mark[v] == stamp) continue;
            mark[v] = stamp;
            ints_push(&lp, v);
        }
        for (size_t k = 0; k < elem_adj[p].len; k++) {
            const int e = elem_adj[p].items[k];
            if (!is_element[e] || !alive[e]) continue;
            for (size_t q = 0; q < elem_vars[e].len; q++) {
                const int v = elem_vars[e].items[q];
                if (!alive[v] || is_element[v] || mark[v] == stamp) continue;
                mark[v] = stamp;
                ints_push(&lp, v);
            }
        }
        // The elements p touched are absorbed into p.
        for (size_t k = 0; k < elem_adj[p].len; k++) alive[elem_adj[p].items[k]] = 0;

        ints_push(&order, p);
        eliminated += weight[p];
        alive[p] = 1;
        is_element[p] = 1;
        var_adj[p].len = 0;
        elem_adj[p].len = 0;
        array_reserve(&elem_vars[p], lp.len ? lp.len : 1);
        if (lp.len) memcpy(elem_vars[p].items, lp.items, lp.len * sizeof(int));
        elem_vars[p].len = lp.len;
        int lp_weight = 0;
        for (size_t k = 0; k < lp.len; k++) lp_weight += weight[lp.items[k]];
        elem_size[p] = lp_weight;

        // Rewire each variable of L_p onto the new element, dropping the
        // edges the element now covers.
        for (size_t k = 0; k < lp.len; k++) {
            const int i = lp.items[k];
            NumInts *vars = &var_adj[i];
            size_t keep = 0;
            for (size_t q = 0; q < vars->len; q++) {
                const int v = vars->items[q];
                if (!alive[v] || is_element[v] || v == p) continue;
                if (mark[v] == stamp) continue;  // now covered by element p
                vars->items[keep++] = v;
            }
            vars->len = keep;
            NumInts *elems = &elem_adj[i];
            keep = 0;
            for (size_t q = 0; q < elems->len; q++) {
                const int e = elems->items[q];
                if (!is_element[e] || !alive[e]) continue;
                elems->items[keep++] = e;
            }
            elems->len = keep;
            ints_push(elems, p);
        }

        // The approximate degree, in two passes over the element lists.
        for (size_t k = 0; k < lp.len; k++) {
            const int i = lp.items[k];
            for (size_t q = 0; q < elem_adj[i].len; q++) {
                const int e = elem_adj[i].items[q];
                if (e == p) continue;
                if (!element_seen[e]) {
                    element_seen[e] = 1;
                    element_work[e] = elem_size[e];
                }
                element_work[e] -= weight[i];
            }
        }
        for (size_t k = 0; k < lp.len; k++) {
            const int i = lp.items[k];
            long long approximate = (long long)lp_weight - weight[i];
            for (size_t q = 0; q < elem_adj[i].len; q++) {
                const int e = elem_adj[i].items[q];
                if (e == p) continue;
                approximate += element_work[e] > 0 ? element_work[e] : 0;
            }
            for (size_t q = 0; q < var_adj[i].len; q++) approximate += weight[var_adj[i].items[q]];
            const long long limit = (long long)n - eliminated;
            const long long bounded = approximate < limit ? approximate : limit;
            degree[i] = (int)(bounded > 0 ? bounded : 0);
        }
        for (size_t k = 0; k < lp.len; k++) {
            const int i = lp.items[k];
            for (size_t q = 0; q < elem_adj[i].len; q++) {
                const int e = elem_adj[i].items[q];
                if (e == p || !element_seen[e]) continue;
                if (element_work[e] <= 0) alive[e] = 0;
                element_seen[e] = 0;
            }
        }

        // SUPERVARIABLES: hashed first (the C++ grouped them in a std::map,
        // visited in hash order, each group in insertion order -- which a
        // stable sort by hash reproduces), compared only on collision.
        by_hash.len = 0;
        for (size_t k = 0; k < lp.len; k++) {
            const int i = lp.items[k];
            if (!alive[i] || is_element[i]) continue;
            unsigned long long hash = 1469598103934665603ull;
            for (size_t q = 0; q < var_adj[i].len; q++) hash = (hash ^ (unsigned)var_adj[i].items[q]) * 1099511628211ull;
            for (size_t q = 0; q < elem_adj[i].len; q++) hash = (hash ^ (unsigned)(elem_adj[i].items[q] + n)) * 1099511628211ull;
            const HashEntry he = {hash, i};
            array_push(&by_hash, he);
        }
        sort_stable(by_hash.items, by_hash.len, sizeof(HashEntry), hash_cmp, NULL);
        for (size_t g0 = 0; g0 < by_hash.len;) {
            size_t g1 = g0;
            while (g1 < by_hash.len && by_hash.items[g1].hash == by_hash.items[g0].hash) g1++;
            for (size_t x = g0; x < g1; ++x) {
                const int i = by_hash.items[x].var;
                if (!alive[i] || is_element[i]) continue;
                for (size_t y = x + 1; y < g1; ++y) {
                    const int j = by_hash.items[y].var;
                    if (!alive[j] || is_element[j]) continue;
                    if (!ints_equal(&var_adj[i], &var_adj[j])) continue;
                    if (!ints_equal(&elem_adj[i], &elem_adj[j])) continue;
                    weight[i] += weight[j];
                    for (size_t m = 0; m < members[j].len; m++) ints_push(&members[i], members[j].items[m]);
                    members[j].len = 0;
                    alive[j] = 0;
                    degree[i] = degree[i] - weight[j] > 0 ? degree[i] - weight[j] : 0;
                }
            }
            g0 = g1;
        }
        for (size_t k = 0; k < lp.len; k++) {
            const int i = lp.items[k];
            if (!alive[i] || is_element[i]) continue;
            ints_push(&bucket[degree[i]], i);
            if (degree[i] < min_degree) min_degree = degree[i];
        }
        // MASS ELIMINATION: a variable with nothing outside L_p left to
        // connect to costs nothing to eliminate now.
        for (size_t k = 0; k < lp.len; k++) {
            const int i = lp.items[k];
            if (!alive[i] || is_element[i] || degree[i] != 0) continue;
            ints_push(&order, i);
            eliminated += weight[i];
            alive[i] = 0;
            is_element[i] = 0;
        }
    }

    // Any variable never picked -- one with no edges at all -- goes at the
    // end; the ordering has to be a permutation whatever the graph was.
    char *placed = (char *)xcalloc(U(n), 1);
    out->len = 0;
    for (size_t k = 0; k < order.len; k++) {
        const int super = order.items[k];
        for (size_t m = 0; m < members[super].len; m++) {
            const int member = members[super].items[m];
            if (placed[member]) continue;
            placed[member] = 1;
            ints_push(out, member);
        }
    }
    for (int i = 0; i < n; ++i)
        for (size_t m = 0; m < members[i].len; m++) {
            const int member = members[i].items[m];
            if (placed[member]) continue;
            placed[member] = 1;
            ints_push(out, member);
        }
    free(placed);
    array_free(&lp);
    array_free(&kept);
    array_free(&by_hash);
    array_free(&order);
    free(mark);
    free(element_work);
    free(element_seen);
    adj_free(bucket, n + 1);
    adj_free(initial, n);
    adj_free(var_adj, n);
    adj_free(elem_adj, n);
    adj_free(elem_vars, n);
    adj_free(members, n);
    free(degree);
    free(weight);
    free(elem_size);
    free(alive);
    free(is_element);
}

static void minimum_degree(const NumCsr *a, NumInts *order) {
    const int n = a->rows;
    NumInts *adj = build_adjacency(a);
    // Sorted-unique neighbour sets, updated as elimination fills them in.
    for (int i = 0; i < n; ++i) sort_unique(&adj[i]);
    char *eliminated = (char *)xcalloc(U(n), 1);
    NumInts nbrs = {NULL, 0, 0};
    order->len = 0;
    for (int step = 0; step < n; ++step) {
        // Linear scan for the minimum degree.
        int pick = -1;
        size_t best = SIZE_MAX;
        for (int i = 0; i < n; ++i) {
            if (eliminated[i]) continue;
            if (adj[i].len < best) {
                best = adj[i].len;
                pick = i;
            }
        }
        if (pick < 0) break;
        ints_push(order, pick);
        eliminated[pick] = 1;
        // The eliminated node's remaining neighbours become a clique.
        nbrs.len = 0;
        for (size_t k = 0; k < adj[pick].len; k++)
            if (!eliminated[adj[pick].items[k]]) ints_push(&nbrs, adj[pick].items[k]);
        for (size_t i = 0; i < nbrs.len; ++i) {
            NumInts *list = &adj[nbrs.items[i]];
            size_t keep = 0;  // drop the eliminated node
            for (size_t k = 0; k < list->len; k++)
                if (list->items[k] != pick) list->items[keep++] = list->items[k];
            list->len = keep;
            for (size_t j = 0; j < nbrs.len; ++j) {
                if (i == j) continue;
                const int other = nbrs.items[j];
                size_t lo = 0, hi = list->len;
                while (lo < hi) {
                    const size_t mid = lo + (hi - lo) / 2;
                    if (list->items[mid] < other) lo = mid + 1;
                    else hi = mid;
                }
                if (lo == list->len || list->items[lo] != other) array_insert(list, lo, other);
            }
        }
        adj[pick].len = 0;
    }
    array_free(&nbrs);
    free(eliminated);
    adj_free(adj, n);
}

void num_compute_ordering(const NumCsr *a, NumOrdering ordering, NumInts *perm) {
    perm->len = 0;
    const int n = a->rows;
    if (n <= 0) return;
    switch (ordering) {
        case NUM_ORDERING_REVERSE_CUTHILL_MCKEE: cuthill_mckee(a, perm); return;
        case NUM_ORDERING_MINIMUM_DEGREE: minimum_degree(a, perm); return;
        case NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE: approximate_minimum_degree(a, perm); return;
        case NUM_ORDERING_NATURAL: break;
    }
    ints_assign(perm, U(n), 0);
    for (int i = 0; i < n; i++) perm->items[i] = i;
}

// ---------------------------------------------------------------------
// SparseLDLT
// ---------------------------------------------------------------------

struct NumLdlt {
    bool factorized;
    int n;
    Str error;
    NumInts perm;      // perm[new] = old
    NumInts inv_perm;  // inv_perm[old] = new
    // L in compressed sparse column form, unit diagonal not stored.
    NumInts l_start;
    NumInts l_index;
    NumDoubles l_values;
    NumDoubles d;
    NumInts parent;  // elimination tree
    // Where L went, when it is not in l_index/l_values.
    Str spill_path;
};

NumLdlt *num_ldlt_new(void) { return (NumLdlt *)xcalloc(1, sizeof(NumLdlt)); }

void num_ldlt_free(NumLdlt *f) {
    if (!f) return;
    str_free(&f->error);
    array_free(&f->perm);
    array_free(&f->inv_perm);
    array_free(&f->l_start);
    array_free(&f->l_index);
    array_free(&f->l_values);
    array_free(&f->d);
    array_free(&f->parent);
    str_free(&f->spill_path);
    free(f);
}

bool num_ldlt_is_factorized(const NumLdlt *f) { return f->factorized; }
StrView num_ldlt_error(const NumLdlt *f) { return str_view(&f->error); }
int num_ldlt_factor_nonzeros(const NumLdlt *f) { return (int)f->l_values.len; }

const double *num_ldlt_diagonal(const NumLdlt *f, size_t *n) {
    *n = f->d.len;
    return f->d.items;
}

int num_ldlt_negative_eigenvalue_count(const NumLdlt *f) {
    int count = 0;
    for (size_t i = 0; i < f->d.len; i++)
        if (f->d.items[i] < 0.0) ++count;
    return count;
}

bool num_ldlt_is_spilled(const NumLdlt *f) { return f->spill_path.len != 0; }

long long num_ldlt_bytes_in_memory(const NumLdlt *f) {
    return (long long)f->l_index.len * (long long)sizeof(int) + (long long)f->l_values.len * (long long)sizeof(double);
}

bool num_ldlt_factorize(NumLdlt *f, const NumCsr *a, NumOrdering ordering, double singular_tolerance) {
    f->factorized = false;
    str_clear(&f->error);
    if (a->rows != a->cols || a->rows == 0) {
        str_set(&f->error, SV_LIT("matrix is not square, or is empty"));
        return false;
    }
    const int n = f->n = a->rows;
    num_compute_ordering(a, ordering, &f->perm);
    if ((int)f->perm.len != n) {
        str_set(&f->error, SV_LIT("ordering did not cover every row (disconnected or malformed graph)"));
        return false;
    }
    num_invert_permutation(f->perm.items, f->perm.len, &f->inv_perm);
    NumCsr pa = NUM_CSR_INIT;
    num_csr_permuted(a, f->perm.items, f->perm.len, &pa);

    // Reference scale for the singularity test below. The largest diagonal
    // entry, not a norm: it is what a pivot is directly comparable against,
    // and it costs one pass.
    double diagonal_scale = 0.0;
    for (int i = 0; i < n; ++i) {
        const double v = fabs(num_csr_at(a, i, i));
        diagonal_scale = diagonal_scale < v ? v : diagonal_scale;
    }
    if (diagonal_scale == 0.0) diagonal_scale = 1.0;
    const double pivot_floor = singular_tolerance * diagonal_scale;

    // Davis's LDL, in two passes over the lower triangle of the permuted
    // matrix. The symbolic pass builds the elimination tree and counts each
    // column of L; the numeric pass fills it in.
    //
    // The elimination tree is the structure that makes this work at all:
    // parent[i] is the row of the first off-diagonal nonzero in column i of
    // L, and the nonzero pattern of row k of L is exactly the set of nodes
    // on the tree paths from k's own nonzeros up to the root.
    const int *rs = pa.row_start;
    const int *ci = pa.col_index;
    const double *vals = pa.values;

    ints_assign(&f->parent, U(n), -1);
    int *flag = (int *)xmalloc(xmul(U(n), sizeof(int)));
    int *column_count = (int *)xcalloc(U(n), sizeof(int));
    for (int k = 0; k < n; ++k) {
        f->parent.items[k] = -1;
        flag[k] = k;
        for (int p = rs[k]; p < rs[k + 1]; ++p) {
            int i = ci[p];
            if (i >= k) continue;  // lower triangle only
            for (; flag[i] != k; i = f->parent.items[i]) {
                if (f->parent.items[i] == -1) f->parent.items[i] = k;
                ++column_count[i];
                flag[i] = k;
            }
        }
    }

    ints_assign(&f->l_start, U(n) + 1, 0);
    for (int k = 0; k < n; ++k) f->l_start.items[k + 1] = f->l_start.items[k] + column_count[k];
    const int nnz = f->l_start.items[n];
    ints_assign(&f->l_index, U(nnz), 0);
    doubles_assign(&f->l_values, U(nnz), 0.0);
    doubles_assign(&f->d, U(n), 0.0);

    double *y = (double *)xcalloc(U(n), sizeof(double));
    int *pattern = (int *)xcalloc(U(n), sizeof(int));
    int *fill = (int *)xcalloc(U(n), sizeof(int));  // entries written so far per column
    for (int i = 0; i < n; i++) flag[i] = -1;
    int *ls = f->l_start.items, *li = f->l_index.items;
    double *lv = f->l_values.items, *d = f->d.items;
    bool ok = true;

    for (int k = 0; k < n && ok; ++k) {
        y[k] = 0.0;
        int top = n;
        flag[k] = k;
        fill[k] = 0;
        for (int p = rs[k]; p < rs[k + 1]; ++p) {
            const int col = ci[p];
            if (col > k) continue;
            y[col] += vals[p];
            int len = 0;
            for (int i = col; flag[i] != k; i = f->parent.items[i]) {
                pattern[len++] = i;
                flag[i] = k;
            }
            // Reverse onto the top of the stack, so pattern[top..n) ends up
            // in increasing order -- which the elimination below needs.
            while (len > 0) pattern[--top] = pattern[--len];
        }
        d[k] = y[k];
        y[k] = 0.0;
        for (; top < n; ++top) {
            const int i = pattern[top];
            const double yi = y[i];
            y[i] = 0.0;
            for (int p = ls[i]; p < ls[i] + fill[i]; ++p) y[li[p]] -= lv[p] * yi;
            const double l_ki = yi / d[i];
            d[k] -= l_ki * yi;
            const int slot = ls[i] + fill[i];
            li[slot] = k;
            lv[slot] = l_ki;
            ++fill[i];
        }
        if (fabs(d[k]) <= pivot_floor) {
            str_clear(&f->error);
            str_appendf(&f->error,
                        "matrix is singular or near-singular: pivot %f at row %d is below %f (%f of the largest "
                        "diagonal, %f); an unrestrained rigid-body mode is by far the usual cause",
                        d[k], f->perm.items[k], pivot_floor, singular_tolerance, diagonal_scale);
            ok = false;
        }
    }
    free(y);
    free(pattern);
    free(fill);
    free(flag);
    free(column_count);
    num_csr_free(&pa);
    if (ok) f->factorized = true;
    return ok;
}

// One column of L: in memory, or read from the spill file.
typedef struct ColumnReader {
    const NumLdlt *f;
    FILE *file;
    long long value_base;
    NumInts index_buffer;
    NumDoubles value_buffer;
} ColumnReader;

static bool read_column(ColumnReader *r, int k, const int **index, const double **values, int *count) {
    const NumLdlt *f = r->f;
    const int begin = f->l_start.items[k];
    *count = f->l_start.items[k + 1] - begin;
    if (r->file == NULL) {
        *index = f->l_index.items + begin;
        *values = f->l_values.items + begin;
        return true;
    }
    array_reserve(&r->index_buffer, *count ? U(*count) : 1);
    array_reserve(&r->value_buffer, *count ? U(*count) : 1);
    r->index_buffer.len = r->value_buffer.len = U(*count);
    *index = r->index_buffer.items;
    *values = r->value_buffer.items;
    if (*count == 0) return true;
    if (fseek(r->file, (long)((long long)begin * (long long)sizeof(int)), SEEK_SET) != 0) return false;
    if (fread(r->index_buffer.items, sizeof(int), U(*count), r->file) != U(*count)) return false;
    if (fseek(r->file, (long)(r->value_base + (long long)begin * (long long)sizeof(double)), SEEK_SET) != 0) return false;
    if (fread(r->value_buffer.items, sizeof(double), U(*count), r->file) != U(*count)) return false;
    return true;
}

bool num_ldlt_solve(const NumLdlt *f, const double *b, size_t bn, NumDoubles *x) {
    if (!f->factorized || (int)bn != f->n) return false;
    const int n = f->n;

    // A spilled factor is read a column at a time. The two triangular solves
    // walk the columns in order, forwards then backwards, so this is
    // sequential reading in both directions and not random access.
    ColumnReader r = {f, NULL, 0, {NULL, 0, 0}, {NULL, 0, 0}};
    if (f->spill_path.len) {
        r.file = fopen(str_cstr(&f->spill_path), "rb");
        if (r.file == NULL) return false;
        const long long count = f->l_start.len ? f->l_start.items[f->l_start.len - 1] : 0;
        r.value_base = count * (long long)sizeof(int);
    }
    double *z = (double *)xcalloc(U(n), sizeof(double));
    bool ok = true;
    // Permute into the factorization's ordering.
    for (int i = 0; i < n; ++i) z[i] = b[f->perm.items[i]];
    // Forward solve L*z = Pb (L has an implicit unit diagonal).
    for (int k = 0; ok && k < n; ++k) {
        const int *index = NULL;
        const double *values = NULL;
        int count = 0;
        if (!read_column(&r, k, &index, &values, &count)) {
            ok = false;
            break;
        }
        const double zk = z[k];
        for (int p = 0; p < count; ++p) z[index[p]] -= values[p] * zk;
    }
    if (ok) {
        // Diagonal.
        for (int k = 0; k < n; ++k) z[k] /= f->d.items[k];
        // Backward solve L^T*z = z.
        for (int k = n; k-- > 0;) {
            const int *index = NULL;
            const double *values = NULL;
            int count = 0;
            if (!read_column(&r, k, &index, &values, &count)) {
                ok = false;
                break;
            }
            double sum = z[k];
            for (int p = 0; p < count; ++p) sum -= values[p] * z[index[p]];
            z[k] = sum;
        }
    }
    if (r.file) fclose(r.file);
    array_free(&r.index_buffer);
    array_free(&r.value_buffer);
    if (ok) {
        doubles_assign(x, U(n), 0.0);
        for (int i = 0; i < n; ++i) x->items[f->perm.items[i]] = z[i];
    }
    free(z);
    return ok;
}

bool num_ldlt_spill_to(NumLdlt *f, const char *path, Str *error) {
    str_clear(error);
    if (!f->factorized) {
        str_set(error, SV_LIT("there is no factor to spill"));
        return false;
    }
    if (f->spill_path.len) {
        str_set(error, SV_LIT("this factor is already spilled to "));
        str_append(error, str_view(&f->spill_path));
        return false;
    }
    // Indices in one block and values in the next, so that a column's
    // entries are contiguous within each and reading one costs two seeks
    // rather than one per entry.
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        str_set(error, SV_LIT("cannot write the factor to "));
        str_append_cstr(error, path);
        return false;
    }
    bool ok = true;
    if (f->l_index.len) ok = fwrite(f->l_index.items, sizeof(int), f->l_index.len, file) == f->l_index.len;
    if (ok && f->l_values.len) ok = fwrite(f->l_values.items, sizeof(double), f->l_values.len, file) == f->l_values.len;
    if (fclose(file) != 0) ok = false;
    if (!ok) {
        str_clear(error);
        str_appendf(error, "the factor could not be written to %s in full", path);
        remove(path);
        return false;
    }
    str_set(&f->spill_path, sv_from_cstr(path));
    // Freed rather than merely cleared: that allocation is the whole thing
    // this is for.
    array_free(&f->l_index);
    array_free(&f->l_values);
    return true;
}

bool num_ldlt_reload(NumLdlt *f, Str *error) {
    str_clear(error);
    if (f->spill_path.len == 0) return true;
    const int count = f->l_start.len ? f->l_start.items[f->l_start.len - 1] : 0;
    FILE *file = fopen(str_cstr(&f->spill_path), "rb");
    if (file == NULL) {
        str_clear(error);
        str_appendf(error, "the spilled factor %s cannot be read", str_cstr(&f->spill_path));
        return false;
    }
    NumInts index = {NULL, 0, 0};
    NumDoubles values = {NULL, 0, 0};
    ints_assign(&index, U(count), 0);
    doubles_assign(&values, U(count), 0.0);
    const bool ok = count == 0 || (fread(index.items, sizeof(int), U(count), file) == U(count) &&
                                   fread(values.items, sizeof(double), U(count), file) == U(count));
    fclose(file);
    if (!ok) {
        array_free(&index);
        array_free(&values);
        str_clear(error);
        str_appendf(error, "the spilled factor %s is shorter than it should be", str_cstr(&f->spill_path));
        return false;
    }
    array_free(&f->l_index);
    array_free(&f->l_values);
    f->l_index = index;
    f->l_values = values;
    str_clear(&f->spill_path);
    return true;
}

// ---------------------------------------------------------------------
// Iterative solvers
// ---------------------------------------------------------------------

double num_dot(const double *a, size_t an, const double *b, size_t bn) {
    double sum = 0.0;
    const size_t n = an < bn ? an : bn;
    for (size_t i = 0; i < n; ++i) sum += a[i] * b[i];
    return sum;
}

double num_norm2(const double *v, size_t n) { return sqrt(num_dot(v, n, v, n)); }

void num_iterative_result_free(NumIterativeResult *r) { str_free(&r->message); }

bool num_incomplete_cholesky(const NumCsr *a, NumInts *l_start_out, NumInts *l_index_out, NumDoubles *l_values_out) {
    const int n = a->rows;
    // Copy A's lower triangle, row by row -- IC(0) keeps exactly this
    // pattern and allows no fill, which is what makes it cheap and also what
    // makes it able to break down.
    ints_assign(l_start_out, U(n) + 1, 0);
    l_index_out->len = 0;
    l_values_out->len = 0;
    for (int r = 0; r < n; ++r) {
        for (int p = a->row_start[U(r)]; p < a->row_start[U(r) + 1]; ++p) {
            if (a->col_index[p] <= r) {
                ints_push(l_index_out, a->col_index[p]);
                array_push(l_values_out, a->values[p]);
            }
        }
        l_start_out->items[r + 1] = (int)l_index_out->len;
    }
    const int *ls = l_start_out->items, *li = l_index_out->items;
    double *lv = l_values_out->items;
    for (int r = 0; r < n; ++r) {
        for (int p = ls[r]; p < ls[r + 1]; ++p) {
            const int c = li[p];
            double sum = lv[p];
            // sum -= dot of row r and row c over their common columns below
            // c. Both rows are sorted, so this is a merge.
            int pr = ls[r];
            int pc = ls[c];
            while (pr < p && pc < ls[c + 1]) {
                const int kr = li[pr];
                const int kc = li[pc];
                if (kc >= c) break;
                if (kr < kc) {
                    ++pr;
                } else if (kc < kr) {
                    ++pc;
                } else {
                    sum -= lv[pr] * lv[pc];
                    ++pr;
                    ++pc;
                }
            }
            if (c == r) {
                if (sum <= 0.0) return false;  // breakdown; caller falls back
                lv[p] = sqrt(sum);
            } else {
                // Diagonal of row c is its last entry, by construction.
                const double diag = lv[ls[c + 1] - 1];
                if (diag == 0.0) return false;
                lv[p] = sum / diag;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------
// Smoothed-aggregation algebraic multigrid (Part H.5)
// ---------------------------------------------------------------------

void num_multiply(const NumCsr *a, const NumCsr *b, NumCsr *out) {
    const int rows = a->rows;
    const int cols = b->cols;
    Triplets triplets = {NULL, 0, 0};
    // One row of the product at a time, accumulated in a dense scratch row
    // with a list of which entries were touched -- the standard
    // sparse-times-sparse inner loop.
    double *accumulator = (double *)xcalloc(cols ? U(cols) : 1, sizeof(double));
    NumInts touched = {NULL, 0, 0};
    char *in_use = (char *)xcalloc(cols ? U(cols) : 1, 1);
    for (int i = 0; i < rows; ++i) {
        touched.len = 0;
        for (int pa = a->row_start[U(i)]; pa < a->row_start[U(i) + 1]; ++pa) {
            const int k = a->col_index[pa];
            const double av = a->values[pa];
            if (av == 0.0) continue;
            for (int pb = b->row_start[U(k)]; pb < b->row_start[U(k) + 1]; ++pb) {
                const int j = b->col_index[pb];
                if (!in_use[j]) {
                    in_use[j] = 1;
                    accumulator[j] = 0.0;
                    ints_push(&touched, j);
                }
                accumulator[j] += av * b->values[pb];
            }
        }
        sort_stable(touched.items, touched.len, sizeof(int), int_cmp, NULL);
        for (size_t t = 0; t < touched.len; t++) {
            const int j = touched.items[t];
            if (accumulator[j] != 0.0) {
                const NumTriplet e = {i, j, accumulator[j]};
                array_push(&triplets, e);
            }
            in_use[j] = 0;
        }
    }
    NumCsr result = NUM_CSR_INIT;
    num_csr_from_triplets(rows, cols, triplets.items, triplets.len, &result);
    array_free(&triplets);
    array_free(&touched);
    free(accumulator);
    free(in_use);
    num_csr_free(out);
    *out = result;
}

static bool strong(const double *strongest_in_row, double threshold, int i, int j, double value) {
    if (i == j) return false;
    if (!(strongest_in_row[i] > 0.0)) return false;
    return fabs(value) >= threshold * strongest_in_row[i];
}

// Greedy aggregation along strong connections: one aggregate index per row
// into `out`; returns the number of aggregates.
//
// Two passes, and the second one matters more than it looks. The first
// grows an aggregate around any node none of whose strong neighbours is
// taken yet; the second hands every node the first pass left over to
// whichever neighbouring aggregate it is strongly connected to. Without it,
// leftover nodes become aggregates of one, which represent nothing.
static int aggregate(const NumCsr *a, double threshold, NumInts *out) {
    const int n = a->rows;
    ints_assign(out, U(n), -1);
    int *o = out->items;
    // STRENGTH IS MEASURED AGAINST THE ROW'S OWN LARGEST OFF-DIAGONAL, not
    // against sqrt(a_ii * a_jj): the textbook form fails on the coarse
    // levels, where the Galerkin product has spread each row over many more
    // columns and scaled the whole thing differently.
    double *strongest_in_row = (double *)xcalloc(n ? U(n) : 1, sizeof(double));
    for (int i = 0; i < n; ++i)
        for (int p = a->row_start[U(i)]; p < a->row_start[U(i) + 1]; ++p) {
            if (a->col_index[p] == i) continue;
            const double v = fabs(a->values[p]);
            if (strongest_in_row[i] < v) strongest_in_row[i] = v;
        }
    int aggregates = 0;
    for (int i = 0; i < n; ++i) {
        if (o[i] >= 0) continue;
        bool clear = true;
        for (int p = a->row_start[U(i)]; p < a->row_start[U(i) + 1] && clear; ++p) {
            const int j = a->col_index[p];
            if (!strong(strongest_in_row, threshold, i, j, a->values[p])) continue;
            if (o[j] >= 0) clear = false;
        }
        if (!clear) continue;
        const int label = aggregates++;
        o[i] = label;
        for (int p = a->row_start[U(i)]; p < a->row_start[U(i) + 1]; ++p) {
            const int j = a->col_index[p];
            if (!strong(strongest_in_row, threshold, i, j, a->values[p])) continue;
            if (o[j] < 0) o[j] = label;
        }
    }
    for (int i = 0; i < n; ++i) {
        if (o[i] >= 0) continue;
        int best = -1;
        double strongest = 0.0;
        for (int p = a->row_start[U(i)]; p < a->row_start[U(i) + 1]; ++p) {
            const int j = a->col_index[p];
            if (o[j] < 0 || !strong(strongest_in_row, threshold, i, j, a->values[p])) continue;
            const double value = fabs(a->values[p]);
            if (value <= strongest) continue;
            strongest = value;
            best = o[j];
        }
        if (best < 0) {
            // No *strong* neighbour in an aggregate. A weak one is still
            // better than standing alone.
            for (int p = a->row_start[U(i)]; p < a->row_start[U(i) + 1]; ++p) {
                const int j = a->col_index[p];
                if (j == i || o[j] < 0) continue;
                const double value = fabs(a->values[p]);
                if (value <= strongest) continue;
                strongest = value;
                best = o[j];
            }
        }
        // Genuinely isolated: nothing to do but give it one of its own.
        o[i] = best >= 0 ? best : aggregates++;
    }
    free(strongest_in_row);
    return aggregates;
}

// The node graph of a matrix whose unknowns come in blocks: one vertex per
// node, with the weight between two of them the largest entry of the block
// that couples them.
static void block_norms(const NumCsr *a, int block, NumCsr *out) {
    const int nodes = a->rows / block;
    Triplets triplets = {NULL, 0, 0};
    double *row = (double *)xcalloc(nodes ? U(nodes) : 1, sizeof(double));
    NumInts touched = {NULL, 0, 0};
    char *in_use = (char *)xcalloc(nodes ? U(nodes) : 1, 1);
    for (int node = 0; node < nodes; ++node) {
        touched.len = 0;
        for (int sub = 0; sub < block; ++sub) {
            const int i = node * block + sub;
            for (int p = a->row_start[U(i)]; p < a->row_start[U(i) + 1]; ++p) {
                const int other = a->col_index[p] / block;
                if (!in_use[other]) {
                    in_use[other] = 1;
                    row[other] = 0.0;
                    ints_push(&touched, other);
                }
                const double v = fabs(a->values[p]);
                if (row[other] < v) row[other] = v;
            }
        }
        sort_stable(touched.items, touched.len, sizeof(int), int_cmp, NULL);
        for (size_t t = 0; t < touched.len; t++) {
            const int other = touched.items[t];
            if (row[other] != 0.0) {
                const NumTriplet e = {node, other, row[other]};
                array_push(&triplets, e);
            }
            in_use[other] = 0;
        }
    }
    num_csr_from_triplets(nodes, nodes, triplets.items, triplets.len, out);
    array_free(&triplets);
    array_free(&touched);
    free(row);
    free(in_use);
}

// An estimate of the largest eigenvalue of D^-1 A, by a few steps of the
// power method. Used to damp the smoother: Jacobi converges for a damping
// below 2/rho.
static double spectral_radius_estimate(const NumCsr *a, const double *inverse_diagonal) {
    const int n = a->rows;
    double *x = (double *)xcalloc(n ? U(n) : 1, sizeof(double));
    for (int i = 0; i < n; ++i) {
        // A deterministic start that is not the constant vector, which for a
        // Neumann-like operator is very nearly an eigenvector of the
        // *smallest* eigenvalue and would make the power method crawl.
        x[i] = 1.0 + 0.5 * sin((double)i * 0.7);
    }
    double value = 0.0;
    NumDoubles y = {NULL, 0, 0};
    double result = -1.0;
    for (int step = 0; step < 12; ++step) {
        num_csr_multiply(a, x, U(n), &y);
        for (int i = 0; i < n; ++i) y.items[i] *= inverse_diagonal[i];
        double norm = 0.0;
        for (size_t i = 0; i < y.len; i++) norm += y.items[i] * y.items[i];
        norm = sqrt(norm);
        if (!(norm > 0.0)) {
            result = 1.0;
            break;
        }
        value = norm;
        for (int i = 0; i < n; ++i) x[i] = y.items[i] / norm;
    }
    free(x);
    array_free(&y);
    if (result >= 0.0) return result;
    // Rounded up: an underestimate makes the smoother diverge, an
    // overestimate only makes it slower.
    return value > 0.0 ? value * 1.05 : 1.0;
}

typedef struct Level {
    NumCsr a;
    NumCsr p;  // prolongation from the level below
    NumDoubles inverse_diagonal;
    double damping;
} Level;

struct NumAmg {
    struct {
        Level *items;
        size_t len, cap;
    } levels;
    NumLdlt *coarse;
    int sweeps;
};

NumAmg *num_amg_new(void) {
    NumAmg *m = (NumAmg *)xcalloc(1, sizeof *m);
    m->coarse = num_ldlt_new();
    m->sweeps = 1;
    return m;
}

static void levels_clear(NumAmg *m) {
    for (size_t i = 0; i < m->levels.len; i++) {
        num_csr_free(&m->levels.items[i].a);
        num_csr_free(&m->levels.items[i].p);
        array_free(&m->levels.items[i].inverse_diagonal);
    }
    m->levels.len = 0;
}

void num_amg_free(NumAmg *m) {
    if (!m) return;
    levels_clear(m);
    array_free(&m->levels);
    num_ldlt_free(m->coarse);
    free(m);
}

int num_amg_levels(const NumAmg *m) { return (int)m->levels.len; }

int num_amg_rows_at_level(const NumAmg *m, int level) {
    if (level < 0 || level >= num_amg_levels(m)) return 0;
    return m->levels.items[level].a.rows;
}

int num_amg_nonzeros_at_level(const NumAmg *m, int level) {
    if (level < 0 || level >= num_amg_levels(m)) return 0;
    return m->levels.items[level].a.nnz;
}

double num_amg_operator_complexity(const NumAmg *m) {
    if (m->levels.len == 0 || m->levels.items[0].a.nnz == 0) return 0.0;
    long long total = 0;
    for (size_t i = 0; i < m->levels.len; i++) total += m->levels.items[i].a.nnz;
    return (double)total / (double)m->levels.items[0].a.nnz;
}

// A list of candidate vectors (the near-null space), each `len` long.
typedef struct Cands {
    NumDoubles *items;
    size_t len, cap;
} Cands;

static void cands_free(Cands *c) {
    for (size_t i = 0; i < c->len; i++) array_free(&c->items[i]);
    array_free(c);
}

static void push_level(NumAmg *m, Level *built) {
    array_push(&m->levels, *built);
    memset(built, 0, sizeof *built);
}

bool num_amg_build(NumAmg *m, const NumCsr *a, const NumMultigridOptions *options, Str *error) {
    levels_clear(m);
    str_clear(error);
    if (a->rows != a->cols || a->rows == 0) {
        str_set(error, SV_LIT("the matrix is not square, or is empty"));
        return false;
    }
    m->sweeps = options->smoothing_sweeps > 1 ? options->smoothing_sweeps : 1;

    // The near-null space on the finest level. One constant vector unless
    // the caller knows better, and it must: see the header.
    Cands candidates = {NULL, 0, 0};
    for (size_t c = 0; c < options->near_null_count; c++) {
        NumDoubles v = {NULL, 0, 0};
        doubles_copy(&v, options->near_null_space[c].data, options->near_null_space[c].len);
        array_push(&candidates, v);
    }
    if (candidates.len == 0) {
        NumDoubles v = {NULL, 0, 0};
        doubles_assign(&v, U(a->rows), 1.0);
        array_push(&candidates, v);
    }
    for (size_t c = 0; c < candidates.len; c++) {
        if ((int)candidates.items[c].len == a->rows) continue;
        str_set(error, SV_LIT("a near-null-space vector does not have one entry per unknown"));
        cands_free(&candidates);
        return false;
    }

    NumCsr current = NUM_CSR_INIT;
    num_csr_copy(&current, a);
    int block = options->block_size > 1 ? options->block_size : 1;
    const int max_levels = options->max_levels > 1 ? options->max_levels : 1;
    const int coarse_limit = options->coarse_limit > 1 ? options->coarse_limit : 1;
    NumInts agg = {NULL, 0, 0}, per_node = {NULL, 0, 0};
    for (int level = 0; level < max_levels; ++level) {
        Level built;
        memset(&built, 0, sizeof built);
        num_csr_copy(&built.a, &current);
        const int n = current.rows;
        doubles_assign(&built.inverse_diagonal, U(n), 1.0);
        for (int i = 0; i < n; ++i) {
            const double d = num_csr_at(&current, i, i);
            built.inverse_diagonal.items[i] = (d != 0.0) ? 1.0 / d : 1.0;
        }
        const double radius = spectral_radius_estimate(&current, built.inverse_diagonal.items);
        built.damping = options->damping > 0.0 ? options->damping : 1.0 / radius;

        if (n <= coarse_limit || level + 1 >= max_levels) {
            push_level(m, &built);
            break;
        }

        int coarse = 0;
        if (block > 1 && n % block == 0 && n / block > 1) {
            NumCsr nodes = NUM_CSR_INIT;
            block_norms(&current, block, &nodes);
            coarse = aggregate(&nodes, options->strength_threshold, &per_node);
            num_csr_free(&nodes);
            ints_assign(&agg, U(n), 0);
            for (int i = 0; i < n; ++i) agg.items[i] = per_node.items[i / block];
        } else {
            coarse = aggregate(&current, options->strength_threshold, &agg);
        }
        // No coarsening means the hierarchy has gone as far as it can.
        if (coarse >= n) {
            push_level(m, &built);
            break;
        }

        // The tentative prolongator: one column per aggregate per
        // near-null-space vector, each aggregate's columns orthonormalised
        // so that P^T P is the identity. COLUMNS THAT COME OUT EMPTY ARE
        // DROPPED, NOT KEPT: an aggregate of three rows cannot carry six
        // independent candidates, and a zero column of P is a singular
        // coarse operator.
        const int per_aggregate = (int)candidates.len;
        NumInts *members = (NumInts *)xcalloc(U(coarse), sizeof(NumInts));
        for (int i = 0; i < n; ++i) ints_push(&members[agg.items[i]], i);
        Triplets tentative = {NULL, 0, 0};
        // (column, candidate, norm): the coarse candidates' nonzeros.
        typedef struct CoarseEntry {
            int column, candidate;
            double norm;
        } CoarseEntry;
        struct {
            CoarseEntry *items;
            size_t len, cap;
        } coarse_entries = {NULL, 0, 0};
        int coarse_columns = 0;
        Cands local = {NULL, 0, 0};
        for (int c = 0; c < per_aggregate; c++) {
            NumDoubles v = {NULL, 0, 0};
            array_push(&local, v);
        }
        for (int group = 0; group < coarse; ++group) {
            const NumInts *mem = &members[group];
            for (int c = 0; c < per_aggregate; ++c) {
                NumDoubles *lc = &local.items[c];
                doubles_assign(lc, mem->len, 0.0);
                for (size_t r = 0; r < mem->len; ++r) lc->items[r] = candidates.items[c].items[mem->items[r]];
                for (int earlier = 0; earlier < c; ++earlier) {
                    const NumDoubles *le = &local.items[earlier];
                    if (le->len == 0) continue;
                    double dot = 0.0;
                    for (size_t r = 0; r < lc->len; ++r) dot += lc->items[r] * le->items[r];
                    for (size_t r = 0; r < lc->len; ++r) lc->items[r] -= dot * le->items[r];
                }
                double norm = 0.0;
                for (size_t r = 0; r < lc->len; r++) norm += lc->items[r] * lc->items[r];
                norm = sqrt(norm);
                // Relative to the candidate's own size, so that a genuinely
                // dependent direction is dropped and a merely small one is not.
                double original = 0.0;
                for (size_t r = 0; r < mem->len; ++r) {
                    const double entry = candidates.items[c].items[mem->items[r]];
                    original += entry * entry;
                }
                original = sqrt(original);
                const double floor_ = original * 1e-8 > 1e-300 ? original * 1e-8 : 1e-300;
                if (!(norm > floor_)) {
                    lc->len = 0;
                    continue;
                }
                const int column = coarse_columns++;
                for (size_t r = 0; r < lc->len; ++r) {
                    lc->items[r] /= norm;
                    const NumTriplet e = {mem->items[r], column, lc->items[r]};
                    array_push(&tentative, e);
                }
                // The coarse representation of this candidate: the norm that
                // was divided out, so that P applied to it reproduces the
                // fine one and the near-null space survives the level.
                const CoarseEntry ce = {column, c, norm};
                array_push(&coarse_entries, ce);
            }
        }
        cands_free(&local);
        for (int g = 0; g < coarse; g++) array_free(&members[g]);
        free(members);
        // AND THE COARSE LEVEL HAS TO BE SMALLER: with several near-null-
        // space vectors a coarse level can be *larger* than the level above
        // it. The guard has to be on the column count, not the aggregates.
        if (coarse_columns >= n * 3 / 4) {
            array_free(&tentative);
            array_free(&coarse_entries);
            push_level(m, &built);
            break;
        }
        Cands coarse_candidates = {NULL, 0, 0};
        for (int c = 0; c < per_aggregate; c++) {
            NumDoubles v = {NULL, 0, 0};
            doubles_assign(&v, U(coarse_columns), 0.0);
            array_push(&coarse_candidates, v);
        }
        for (size_t k = 0; k < coarse_entries.len; k++)
            coarse_candidates.items[coarse_entries.items[k].candidate].items[coarse_entries.items[k].column] =
                coarse_entries.items[k].norm;
        array_free(&coarse_entries);
        NumCsr tentative_p = NUM_CSR_INIT;
        num_csr_from_triplets(n, coarse_columns, tentative.items, tentative.len, &tentative_p);
        array_free(&tentative);

        // SMOOTHED aggregation: P = (I - damping * D^-1 A) * P0. One pass of
        // the smoother spreads the piecewise-constant tentative prolongator
        // out, which is the whole difference between this and plain
        // aggregation.
        NumCsr smoothed_p = NUM_CSR_INIT;
        {
            NumCsr ap = NUM_CSR_INIT;
            num_multiply(&current, &tentative_p, &ap);
            Triplets triplets = {NULL, 0, 0};
            for (int i = 0; i < n; ++i) {
                const double scale = built.damping * built.inverse_diagonal.items[i];
                for (int p = tentative_p.row_start[U(i)]; p < tentative_p.row_start[U(i) + 1]; ++p) {
                    const NumTriplet e = {i, tentative_p.col_index[p], tentative_p.values[p]};
                    array_push(&triplets, e);
                }
                for (int p = ap.row_start[U(i)]; p < ap.row_start[U(i) + 1]; ++p) {
                    const NumTriplet e = {i, ap.col_index[p], -scale * ap.values[p]};
                    array_push(&triplets, e);
                }
            }
            num_csr_from_triplets(n, coarse_columns, triplets.items, triplets.len, &smoothed_p);
            array_free(&triplets);
            num_csr_free(&ap);
        }
        num_csr_free(&tentative_p);

        num_csr_copy(&built.p, &smoothed_p);
        push_level(m, &built);
        // The Galerkin coarse operator. Symmetric because A is and P is the
        // same on both sides, which keeps the cycle usable with CG.
        {
            NumCsr pt = NUM_CSR_INIT, ap = NUM_CSR_INIT, next = NUM_CSR_INIT;
            num_csr_transposed(&smoothed_p, &pt);
            num_multiply(&current, &smoothed_p, &ap);
            num_multiply(&pt, &ap, &next);
            num_csr_free(&pt);
            num_csr_free(&ap);
            num_csr_free(&current);
            current = next;
        }
        num_csr_free(&smoothed_p);
        cands_free(&candidates);
        candidates = coarse_candidates;
        // The next level's unknowns come in blocks of however many
        // candidates every aggregate managed to keep.
        block = coarse_columns == coarse * per_aggregate ? per_aggregate : 1;
    }
    num_csr_free(&current);
    cands_free(&candidates);
    array_free(&agg);
    array_free(&per_node);

    // The coarsest level is factored, not smoothed: a V-cycle that only ever
    // smooths never removes the error it coarsened for.
    if (!num_ldlt_factorize(m->coarse, &m->levels.items[m->levels.len - 1].a, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE,
                            1e-15)) {
        // A coarse level that is singular is the usual outcome of a matrix
        // with a genuine null space -- an unconstrained model.
        str_clear(error);
        str_appendf(error, "the coarsest level of the hierarchy is singular (%s)", str_cstr(&m->coarse->error));
        return false;
    }
    return true;
}

// The damped-Jacobi sweeps at one level: symmetric, which is what lets the
// whole cycle be used with conjugate gradients.
static void smooth(const NumAmg *m, const Level *at, NumDoubles *correction, const NumDoubles *residual, NumDoubles *work) {
    const int n = at->a.rows;
    for (int sweep = 0; sweep < m->sweeps; ++sweep) {
        num_csr_multiply(&at->a, correction->items, correction->len, work);
        for (int i = 0; i < n; ++i)
            correction->items[i] += at->damping * at->inverse_diagonal.items[i] * (residual->items[i] - work->items[i]);
    }
}

void num_amg_apply(const NumAmg *m, const double *r, size_t rn, NumDoubles *z) {
    doubles_assign(z, rn, 0.0);
    if (m->levels.len == 0) {
        doubles_copy(z, r, rn);
        return;
    }
    // Iterative, not recursive, so that the stack depth does not depend on
    // how deep the hierarchy went.
    const int levels = (int)m->levels.len;
    const int deepest = levels - 1;
    NumDoubles *residual = (NumDoubles *)xcalloc(U(levels), sizeof(NumDoubles));
    NumDoubles *correction = (NumDoubles *)xcalloc(U(levels), sizeof(NumDoubles));
    NumDoubles work = {NULL, 0, 0}, fine = {NULL, 0, 0};
    doubles_copy(&residual[0], r, rn);

    for (int level = 0; level < deepest; ++level) {
        const Level *at = &m->levels.items[level];
        const int n = at->a.rows;
        doubles_assign(&correction[level], U(n), 0.0);
        smooth(m, at, &correction[level], &residual[level], &work);
        num_csr_multiply(&at->a, correction[level].items, correction[level].len, &work);
        doubles_assign(&fine, U(n), 0.0);
        for (int i = 0; i < n; ++i) fine.items[i] = residual[level].items[i] - work.items[i];
        num_csr_multiply_transposed(&at->p, fine.items, fine.len, &residual[level + 1]);
    }

    if (!num_ldlt_solve(m->coarse, residual[deepest].items, residual[deepest].len, &correction[deepest]))
        doubles_assign(&correction[deepest], residual[deepest].len, 0.0);

    NumDoubles prolonged = {NULL, 0, 0};
    for (int level = deepest; level-- > 0;) {
        const Level *at = &m->levels.items[level];
        const int n = at->a.rows;
        num_csr_multiply(&at->p, correction[level + 1].items, correction[level + 1].len, &prolonged);
        for (int i = 0; i < n; ++i) correction[level].items[i] += prolonged.items[i];
        // Post-smooth, the same number of sweeps as before, which is what
        // makes the operator symmetric rather than merely nearly so.
        smooth(m, at, &correction[level], &residual[level], &work);
    }
    doubles_copy(z, correction[0].items, correction[0].len);
    for (int i = 0; i < levels; i++) {
        array_free(&residual[i]);
        array_free(&correction[i]);
    }
    free(residual);
    free(correction);
    array_free(&work);
    array_free(&fine);
    array_free(&prolonged);
}

// A preconditioner built once per solve.
typedef struct Precond {
    NumPreconditioner kind;
    bool degraded;
    int n;
    const NumMultigridOptions *options;
    NumAmg *multigrid;
    NumDoubles inv_diag;
    NumInts l_start, l_index;
    NumDoubles l_values;
} Precond;

static void precond_free(Precond *p) {
    num_amg_free(p->multigrid);
    array_free(&p->inv_diag);
    array_free(&p->l_start);
    array_free(&p->l_index);
    array_free(&p->l_values);
}

static void precond_build(Precond *pc, const NumCsr *a, NumPreconditioner kind) {
    pc->kind = kind;
    const int n = a->rows;
    if (kind == NUM_PRECONDITIONER_NONE) return;
    if (kind == NUM_PRECONDITIONER_JACOBI) {
        doubles_assign(&pc->inv_diag, U(n), 1.0);
        for (int i = 0; i < n; ++i) {
            const double d = num_csr_at(a, i, i);
            // A zero diagonal makes Jacobi undefined; 1 for that row leaves
            // it unscaled rather than producing infinities.
            pc->inv_diag.items[i] = (d != 0.0) ? 1.0 / d : 1.0;
        }
        return;
    }
    if (kind == NUM_PRECONDITIONER_ALGEBRAIC_MULTIGRID) {
        if (!pc->multigrid) pc->multigrid = num_amg_new();
        Str error = STR_INIT;
        const bool ok = num_amg_build(pc->multigrid, a, pc->options, &error);
        str_free(&error);
        if (ok) {
            pc->n = n;
            return;
        }
        pc->degraded = true;
        precond_build(pc, a, NUM_PRECONDITIONER_JACOBI);
        return;
    }
    if (!num_incomplete_cholesky(a, &pc->l_start, &pc->l_index, &pc->l_values)) {
        // Breakdown is expected often enough that it is not an error: fall
        // back to Jacobi and say so through `degraded`.
        pc->degraded = true;
        precond_build(pc, a, NUM_PRECONDITIONER_JACOBI);
        return;
    }
    pc->n = n;
}

static void precond_apply(const Precond *pc, const double *r, size_t rn, NumDoubles *z) {
    if (pc->kind == NUM_PRECONDITIONER_NONE) {
        doubles_copy(z, r, rn);
        return;
    }
    if (pc->kind == NUM_PRECONDITIONER_JACOBI) {
        doubles_assign(z, rn, 0.0);
        for (size_t i = 0; i < rn; ++i) z->items[i] = r[i] * pc->inv_diag.items[i];
        return;
    }
    if (pc->kind == NUM_PRECONDITIONER_ALGEBRAIC_MULTIGRID) {
        num_amg_apply(pc->multigrid, r, rn, z);
        return;
    }
    // Solve L*L^T*z = r with the incomplete factor.
    doubles_copy(z, r, rn);
    const int *ls = pc->l_start.items, *li = pc->l_index.items;
    const double *lv = pc->l_values.items;
    double *zz = z->items;
    for (int i = 0; i < pc->n; ++i) {
        double sum = zz[i];
        for (int p = ls[i]; p < ls[i + 1] - 1; ++p) sum -= lv[p] * zz[li[p]];
        zz[i] = sum / lv[ls[i + 1] - 1];
    }
    for (int i = pc->n; i-- > 0;) {
        zz[i] /= lv[ls[i + 1] - 1];
        const double zi = zz[i];
        for (int p = ls[i]; p < ls[i + 1] - 1; ++p) zz[li[p]] -= lv[p] * zi;
    }
}

static void set_message(NumIterativeResult *r, const char *msg) { str_set(&r->message, sv_from_cstr(msg)); }

static void result_reset(NumIterativeResult *r) {
    r->converged = false;
    r->iterations = 0;
    r->relative_residual = 0.0;
    str_clear(&r->message);
}

void num_conjugate_gradient(const NumCsr *a, const double *b, size_t bn, NumDoubles *x, const NumIterativeOptions *opt,
                            NumIterativeResult *result) {
    result_reset(result);
    const int n = a->rows;
    if (a->cols != n || (int)bn != n) {
        set_message(result, "dimension mismatch");
        return;
    }
    if (x->len != U(n)) doubles_assign(x, U(n), 0.0);

    Precond precond;
    memset(&precond, 0, sizeof precond);
    precond.options = &opt->multigrid;
    precond_build(&precond, a, opt->preconditioner);
    if (precond.degraded)
        set_message(result, opt->preconditioner == NUM_PRECONDITIONER_ALGEBRAIC_MULTIGRID
                                ? "the multigrid hierarchy could not be built; fell back to Jacobi"
                                : "incomplete Cholesky broke down; fell back to Jacobi");

    const double b_norm = num_norm2(b, bn);
    if (b_norm == 0.0) {
        // A zero right-hand side has the zero solution, and the relative
        // residual test would divide by zero.
        doubles_assign(x, U(n), 0.0);
        result->converged = true;
        precond_free(&precond);
        return;
    }
    NumDoubles ax = {NULL, 0, 0}, r = {NULL, 0, 0}, z = {NULL, 0, 0}, p = {NULL, 0, 0}, ap = {NULL, 0, 0};
    num_csr_multiply(a, x->items, x->len, &ax);
    doubles_assign(&r, U(n), 0.0);
    for (int i = 0; i < n; ++i) r.items[i] = b[i] - ax.items[i];
    precond_apply(&precond, r.items, r.len, &z);
    doubles_copy(&p, z.items, z.len);
    double rz = num_dot(r.items, r.len, z.items, z.len);
    bool done = false;
    for (int it = 0; it < opt->max_iterations && !done; ++it) {
        result->iterations = it + 1;
        num_csr_multiply(a, p.items, p.len, &ap);
        const double p_ap = num_dot(p.items, p.len, ap.items, ap.len);
        if (p_ap <= 0.0) {
            // A non-positive curvature direction means A is not positive
            // definite, which CG cannot handle.
            set_message(result, "matrix is not positive definite (non-positive curvature in CG)");
            result->relative_residual = num_norm2(r.items, r.len) / b_norm;
            done = true;
            break;
        }
        const double alpha = rz / p_ap;
        for (int i = 0; i < n; ++i) {
            x->items[i] += alpha * p.items[i];
            r.items[i] -= alpha * ap.items[i];
        }
        const double residual = num_norm2(r.items, r.len) / b_norm;
        result->relative_residual = residual;
        if (residual <= opt->tolerance) {
            result->converged = true;
            done = true;
            break;
        }
        precond_apply(&precond, r.items, r.len, &z);
        const double rz_next = num_dot(r.items, r.len, z.items, z.len);
        const double beta = rz_next / rz;
        rz = rz_next;
        for (int i = 0; i < n; ++i) p.items[i] = z.items[i] + beta * p.items[i];
    }
    if (!done && result->message.len == 0) set_message(result, "reached the iteration limit without converging");
    precond_free(&precond);
    array_free(&ax);
    array_free(&r);
    array_free(&z);
    array_free(&p);
    array_free(&ap);
}

void num_gmres(const NumCsr *a, const double *b, size_t bn, NumDoubles *x, const NumIterativeOptions *opt,
               NumIterativeResult *result) {
    result_reset(result);
    const int n = a->rows;
    if (a->cols != n || (int)bn != n) {
        set_message(result, "dimension mismatch");
        return;
    }
    if (x->len != U(n)) doubles_assign(x, U(n), 0.0);
    const int m = opt->restart > 1 ? opt->restart : 1;

    Precond precond;
    memset(&precond, 0, sizeof precond);
    precond.options = &opt->multigrid;
    // Left preconditioning with IC(0) assumes symmetry, which GMRES's whole
    // reason for existing says we do not have; Jacobi is the only one that
    // is meaningful for a general matrix.
    precond_build(&precond, a, opt->preconditioner == NUM_PRECONDITIONER_NONE ? NUM_PRECONDITIONER_NONE : NUM_PRECONDITIONER_JACOBI);

    const double b_norm = num_norm2(b, bn);
    if (b_norm == 0.0) {
        doubles_assign(x, U(n), 0.0);
        result->converged = true;
        precond_free(&precond);
        return;
    }
    Cands basis = {NULL, 0, 0};
    double *hessenberg = (double *)xcalloc(U((m + 1) * m), sizeof(double));  // (m+1) x m, column major
    double *cosines = (double *)xcalloc(U(m), sizeof(double));
    double *sines = (double *)xcalloc(U(m), sizeof(double));
    double *g = (double *)xcalloc(U(m) + 1, sizeof(double));
    double *y = (double *)xcalloc(U(m), sizeof(double));
    NumDoubles ax = {NULL, 0, 0}, r = {NULL, 0, 0}, z = {NULL, 0, 0}, w_raw = {NULL, 0, 0}, w = {NULL, 0, 0};
    bool finished = false;

    int total_iterations = 0;
    while (!finished && total_iterations < opt->max_iterations) {
        num_csr_multiply(a, x->items, x->len, &ax);
        doubles_assign(&r, U(n), 0.0);
        for (int i = 0; i < n; ++i) r.items[i] = b[i] - ax.items[i];
        precond_apply(&precond, r.items, r.len, &z);
        const double beta = num_norm2(z.items, z.len);
        if (beta == 0.0) {
            result->converged = true;
            result->relative_residual = 0.0;
            finished = true;
            break;
        }
        cands_free(&basis);
        {
            NumDoubles v0 = {NULL, 0, 0};
            doubles_copy(&v0, z.items, z.len);
            array_push(&basis, v0);
        }
        for (int i = 0; i < n; ++i) basis.items[0].items[i] /= beta;
        memset(hessenberg, 0, U((m + 1) * m) * sizeof(double));
        memset(g, 0, (U(m) + 1) * sizeof(double));
        g[0] = beta;

        int k = 0;
        for (; k < m && total_iterations < opt->max_iterations; ++k, ++total_iterations) {
            result->iterations = total_iterations + 1;
            num_csr_multiply(a, basis.items[k].items, basis.items[k].len, &w_raw);
            precond_apply(&precond, w_raw.items, w_raw.len, &w);
            // Modified Gram-Schmidt.
            for (int j = 0; j <= k; ++j) {
                const double h = num_dot(w.items, w.len, basis.items[j].items, basis.items[j].len);
                hessenberg[j + k * (m + 1)] = h;
                for (int i = 0; i < n; ++i) w.items[i] -= h * basis.items[j].items[i];
            }
            const double h_next = num_norm2(w.items, w.len);
            hessenberg[k + 1 + k * (m + 1)] = h_next;

            // Apply the previous Givens rotations to the new column.
            for (int j = 0; j < k; ++j) {
                const double h1 = hessenberg[j + k * (m + 1)];
                const double h2 = hessenberg[j + 1 + k * (m + 1)];
                hessenberg[j + k * (m + 1)] = cosines[j] * h1 + sines[j] * h2;
                hessenberg[j + 1 + k * (m + 1)] = -sines[j] * h1 + cosines[j] * h2;
            }
            // Build and apply the new rotation.
            const double hk = hessenberg[k + k * (m + 1)];
            const double denominator = sqrt(hk * hk + h_next * h_next);
            if (denominator == 0.0) {
                ++k;
                break;
            }
            cosines[k] = hk / denominator;
            sines[k] = h_next / denominator;
            hessenberg[k + k * (m + 1)] = denominator;
            hessenberg[k + 1 + k * (m + 1)] = 0.0;
            g[k + 1] = -sines[k] * g[k];
            g[k] = cosines[k] * g[k];

            result->relative_residual = fabs(g[k + 1]) / b_norm;
            if (h_next == 0.0 || result->relative_residual <= opt->tolerance) {
                ++k;
                break;
            }
            NumDoubles next = {NULL, 0, 0};
            doubles_copy(&next, w.items, w.len);
            array_push(&basis, next);
            for (int i = 0; i < n; ++i) array_last(&basis).items[i] /= h_next;
        }

        // Back-substitute the small triangular system and update x.
        for (int i = k; i-- > 0;) {
            double sum = g[i];
            for (int j = i + 1; j < k; ++j) sum -= hessenberg[i + j * (m + 1)] * y[j];
            const double diag = hessenberg[i + i * (m + 1)];
            y[i] = (diag != 0.0) ? sum / diag : 0.0;
        }
        for (int j = 0; j < k; ++j)
            for (int i = 0; i < n; ++i) x->items[i] += y[j] * basis.items[j].items[i];

        // Recompute the true residual rather than trusting the estimate.
        num_csr_multiply(a, x->items, x->len, &ax);
        double true_residual = 0.0;
        for (int i = 0; i < n; ++i) {
            const double diff = b[i] - ax.items[i];
            true_residual += diff * diff;
        }
        result->relative_residual = sqrt(true_residual) / b_norm;
        if (result->relative_residual <= opt->tolerance) {
            result->converged = true;
            finished = true;
        }
    }
    if (!finished) set_message(result, "reached the iteration limit without converging");
    precond_free(&precond);
    cands_free(&basis);
    free(hessenberg);
    free(cosines);
    free(sines);
    free(g);
    free(y);
    array_free(&ax);
    array_free(&r);
    array_free(&z);
    array_free(&w_raw);
    array_free(&w);
}
