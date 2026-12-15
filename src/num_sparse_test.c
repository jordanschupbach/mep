// Windowless coverage for num_sparse.h (plans/CAD_FEM_PLAN.md Part 0.3).
//
// The test that matters most here is the last one, and it is worth saying
// why. Checking that a linear solver returns a small residual proves
// almost nothing: a solver can satisfy ||Ax - b|| tightly while solving
// the wrong problem, because the residual only ever sees the matrix it
// was handed. So the final test discretizes a Poisson problem whose exact
// solution is known in closed form, solves it on two grids, and checks
// that the error against that exact solution falls by the factor the
// discretization's own order predicts. That catches an assembly bug, an
// ordering bug, a factorization bug and a solver bug alike, and it is the
// same technique (the method of manufactured solutions) the FEM solvers
// in Part H are verified with later.

#include "num_sparse.h"

#include "cad_math.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "base/array.h"
#include "base/str.h"

static int g_checks = 0;

static void check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    // Flushed before aborting, because abort does not: a failing test
    // that loses the table it was printing takes the diagnosis with it,
    // which cost a run to discover.
    fflush(stdout);
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) check((condition), #condition, __LINE__)

static bool near_tol(double a, double b, double tol) { return fabs(a - b) <= tol; }
static bool near(double a, double b) { return near_tol(a, b, 1e-9); }
// std::max's rule: the first unless the second is larger.
static double max_of(double a, double b) { return a < b ? b : a; }

typedef ARRAY(NumTriplet) Triplets;

static void tp(Triplets *t, int row, int col, double value) {
    const NumTriplet e = {row, col, value};
    array_push(t, e);
}

// Builds from triplets and frees them.
static void from_triplets(int rows, int cols, Triplets *t, NumCsr *out) {
    num_csr_from_triplets(rows, cols, t->items, t->len, out);
    array_free(t);
}

static void doubles_filled(NumDoubles *v, size_t n, double value) {
    array_resize(v, n);
    for (size_t i = 0; i < n; ++i) v->items[i] = value;
}

static bool ldlt_solve(const NumLdlt *f, const NumDoubles *b, NumDoubles *x) {
    NumDoubles out = {NULL, 0, 0};
    const bool ok = num_ldlt_solve(f, b->items, b->len, &out);
    // As the C++ wrapper did: the output is replaced only on success.
    if (ok) {
        array_free(x);
        *x = out;
    } else {
        array_free(&out);
    }
    return ok;
}

static void multiply(const NumCsr *a, const NumDoubles *x, NumDoubles *y) {
    array_free(y);
    num_csr_multiply(a, x->items, x->len, y);
}

static NumIterativeResult conjugate_gradient(const NumCsr *a, const NumDoubles *b, NumDoubles *x,
                                             const NumIterativeOptions *opt) {
    NumIterativeResult r = {false, 0, 0.0, STR_INIT};
    num_conjugate_gradient(a, b->items, b->len, x, opt, &r);
    return r;
}

static NumIterativeResult gmres(const NumCsr *a, const NumDoubles *b, NumDoubles *x, const NumIterativeOptions *opt) {
    NumIterativeResult r = {false, 0, 0.0, STR_INIT};
    num_gmres(a, b->items, b->len, x, opt, &r);
    return r;
}

static NumIterativeOptions default_iterative_options(void) {
    const NumIterativeOptions o = NUM_ITERATIVE_OPTIONS_INIT;
    return o;
}

// The 5-point Laplacian on an n x n interior grid of the unit square with
// homogeneous Dirichlet boundaries. Symmetric positive definite, sparse,
// and the standard model problem for exactly this layer.
static int index2(int n, int i, int j) { return i * n + j; }

static void laplacian_2d(int n, double *out_h, NumCsr *out) {
    const double h = 1.0 / ((double)n + 1.0);
    *out_h = h;
    const double inv_h2 = 1.0 / (h * h);
    Triplets t = ARRAY_INIT;
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            const int row = index2(n, i, j);
            tp(&t, row, row, 4.0 * inv_h2);
            if (i > 0) tp(&t, row, index2(n, i - 1, j), -inv_h2);
            if (i < n - 1) tp(&t, row, index2(n, i + 1, j), -inv_h2);
            if (j > 0) tp(&t, row, index2(n, i, j - 1), -inv_h2);
            if (j < n - 1) tp(&t, row, index2(n, i, j + 1), -inv_h2);
        }
    }
    from_triplets(n * n, n * n, &t, out);
}

static void test_assembly(void) {
    Triplets t = ARRAY_INIT;
    tp(&t, 0, 0, 1.0);
    tp(&t, 0, 2, 2.0);
    tp(&t, 0, 0, 3.0);   // duplicate: must sum to 4
    tp(&t, 1, 1, 5.0);
    tp(&t, 2, 0, 7.0);
    tp(&t, 1, 2, 2.0);
    tp(&t, 1, 2, -2.0);  // cancels exactly: must be dropped
    tp(&t, 9, 9, 1.0);   // out of range: ignored, not clamped
    tp(&t, -1, 0, 1.0);
    NumCsr a = NUM_CSR_INIT;
    from_triplets(3, 3, &t, &a);
    CHECK(a.rows == 3 && a.cols == 3);
    CHECK(near(num_csr_at(&a, 0, 0), 4.0));
    CHECK(near(num_csr_at(&a, 0, 2), 2.0));
    CHECK(near(num_csr_at(&a, 1, 1), 5.0));
    CHECK(near(num_csr_at(&a, 2, 0), 7.0));
    CHECK(near(num_csr_at(&a, 1, 2), 0.0));
    CHECK(near(num_csr_at(&a, 2, 2), 0.0));
    // Four stored entries: the cancelled one and both out-of-range ones
    // are gone.
    CHECK(a.nnz == 4);
    // Columns are sorted within each row -- the merge in IncompleteCholesky
    // and the binary search in At both depend on it.
    for (int r = 0; r < a.rows; ++r) {
        for (int p = a.row_start[r] + 1; p < a.row_start[r + 1]; ++p) {
            CHECK(a.col_index[p] > a.col_index[p - 1]);
        }
    }

    // Matrix-vector products against a dense reference.
    const double x[3] = {1.0, 2.0, 3.0};
    NumDoubles y = {NULL, 0, 0};
    num_csr_multiply(&a, x, 3, &y);
    CHECK(near(y.items[0], 4.0 * 1.0 + 2.0 * 3.0));
    CHECK(near(y.items[1], 5.0 * 2.0));
    CHECK(near(y.items[2], 7.0 * 1.0));
    NumDoubles yt = {NULL, 0, 0};
    num_csr_multiply_transposed(&a, x, 3, &yt);
    CHECK(near(yt.items[0], 4.0 * 1.0 + 7.0 * 3.0));
    CHECK(near(yt.items[1], 5.0 * 2.0));
    CHECK(near(yt.items[2], 2.0 * 1.0));

    NumCsr at = NUM_CSR_INIT;
    num_csr_transposed(&a, &at);
    CHECK(near(num_csr_at(&at, 2, 0), 2.0));
    CHECK(near(num_csr_at(&at, 0, 2), 7.0));
    CHECK(!num_csr_is_symmetric(&a, 1e-12));
    NumCsr identity = NUM_CSR_INIT;
    num_csr_identity(4, &identity);
    CHECK(num_csr_is_symmetric(&identity, 1e-12));

    // A^T*A must be symmetric and match the explicit product.
    NumCsr ata = NUM_CSR_INIT;
    num_csr_transposed_times_self(&a, &ata);
    CHECK(num_csr_is_symmetric(&ata, 1e-12));
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            double expected = 0.0;
            for (int k = 0; k < 3; ++k) expected += num_csr_at(&a, k, i) * num_csr_at(&a, k, j);
            CHECK(near(num_csr_at(&ata, i, j), expected));
        }
    }
    num_csr_free(&ata);
    num_csr_free(&identity);
    num_csr_free(&at);
    array_free(&yt);
    array_free(&y);
    num_csr_free(&a);
}

static const NumOrdering kOrderings[4] = {NUM_ORDERING_NATURAL, NUM_ORDERING_REVERSE_CUTHILL_MCKEE,
                                          NUM_ORDERING_MINIMUM_DEGREE, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE};

static void test_orderings(void) {
    double h = 0.0;
    NumCsr a = NUM_CSR_INIT;
    laplacian_2d(12, &h, &a);
    const int n = a.rows;

    for (int kk = 0; kk < 4; ++kk) {
        NumInts perm = {NULL, 0, 0};
        num_compute_ordering(&a, kOrderings[kk], &perm);
        CHECK((int)perm.len == n);
        // Every ordering must be a genuine permutation -- a bug that
        // repeats or drops an index produces a factorization that is
        // silently wrong rather than one that fails.
        int *seen = calloc((size_t)n, sizeof *seen);
        for (size_t q = 0; q < perm.len; ++q) {
            const int v = perm.items[q];
            CHECK(v >= 0 && v < n);
            CHECK(seen[v] == 0);
            seen[v] = 1;
        }
        free(seen);
        NumInts inv = {NULL, 0, 0};
        num_invert_permutation(perm.items, perm.len, &inv);
        for (int i = 0; i < n; ++i) CHECK(perm.items[inv.items[i]] == i);
        // Permuting must preserve the matrix, not just its shape.
        NumCsr pa = NUM_CSR_INIT;
        num_csr_permuted(&a, perm.items, perm.len, &pa);
        CHECK(pa.nnz == a.nnz);
        CHECK(num_csr_is_symmetric(&pa, 1e-12));
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j) {
                if (num_csr_at(&a, i, j) != 0.0) {
                    CHECK(near(num_csr_at(&pa, inv.items[i], inv.items[j]), num_csr_at(&a, i, j)));
                }
            }
        }
        num_csr_free(&pa);
        array_free(&inv);
        array_free(&perm);
    }

    // A disconnected graph (two separate bodies, which an assembly makes
    // routine) must still produce a complete permutation -- a single
    // breadth-first sweep would silently cover only one component.
    Triplets t = ARRAY_INIT;
    for (int i = 0; i < 6; ++i) tp(&t, i, i, 2.0);
    tp(&t, 0, 1, -1.0);
    tp(&t, 1, 0, -1.0);
    tp(&t, 3, 4, -1.0);
    tp(&t, 4, 3, -1.0);
    NumCsr split = NUM_CSR_INIT;
    from_triplets(6, 6, &t, &split);
    for (int kk = 0; kk < 4; ++kk) {
        NumInts perm = {NULL, 0, 0};
        num_compute_ordering(&split, kOrderings[kk], &perm);
        CHECK(perm.len == 6);
        int seen[6] = {0, 0, 0, 0, 0, 0};
        for (size_t q = 0; q < perm.len; ++q) seen[perm.items[q]] = 1;
        for (int s = 0; s < 6; ++s) CHECK(seen[s] == 1);
        array_free(&perm);
    }
    num_csr_free(&split);
    num_csr_free(&a);
}

static void test_direct_solve(void) {
    // Small system, cross-checked against the dense LU in cad_math -- two
    // independent implementations agreeing is worth more than either
    // agreeing with a value typed into this file.
    Triplets t = ARRAY_INIT;
    tp(&t, 0, 0, 4.0);
    tp(&t, 0, 1, 1.0);
    tp(&t, 1, 0, 1.0);
    tp(&t, 1, 1, 3.0);
    tp(&t, 1, 2, 1.0);
    tp(&t, 2, 1, 1.0);
    tp(&t, 2, 2, 2.0);
    NumCsr a = NUM_CSR_INIT;
    from_triplets(3, 3, &t, &a);
    CHECK(num_csr_is_symmetric(&a, 1e-12));

    NumDoubles b = {NULL, 0, 0};
    array_push(&b, 1.0);
    array_push(&b, 2.0);
    array_push(&b, 3.0);

    CadMatN dense = CAD_MATN_INIT;
    cad_matn_resize(&dense, 3, 3);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) dense.a[(size_t)i * 3 + (size_t)j] = num_csr_at(&a, i, j);
    CadDoubles dense_x = CAD_DOUBLES_INIT;
    CHECK(cad_matn_solve_lu(&dense, b.items, b.len, &dense_x, 1e-14));

    for (int kk = 0; kk < 4; ++kk) {
        NumLdlt *ldlt = num_ldlt_new();
        CHECK(num_ldlt_factorize(ldlt, &a, kOrderings[kk], 1e-13));
        NumDoubles x = {NULL, 0, 0};
        CHECK(ldlt_solve(ldlt, &b, &x));
        for (size_t i = 0; i < 3; ++i) CHECK(near_tol(x.items[i], dense_x.items[i], 1e-10));
        // This matrix is positive definite, so D must have no negative
        // entries whichever ordering was used.
        CHECK(num_ldlt_negative_eigenvalue_count(ldlt) == 0);
        array_free(&x);
        num_ldlt_free(ldlt);
    }

    // A singular matrix must be reported, not solved. An unconstrained
    // stiffness matrix looks exactly like this, so the message matters.
    Triplets st = ARRAY_INIT;
    tp(&st, 0, 0, 1.0);
    tp(&st, 0, 1, -1.0);
    tp(&st, 1, 0, -1.0);
    tp(&st, 1, 1, 1.0);
    NumCsr singular = NUM_CSR_INIT;
    from_triplets(2, 2, &st, &singular);
    NumLdlt *bad = num_ldlt_new();
    CHECK(!num_ldlt_factorize(bad, &singular, NUM_ORDERING_NATURAL, 1e-13));
    CHECK(num_ldlt_error(bad).len != 0);
    CHECK(!num_ldlt_is_factorized(bad));
    NumDoubles unused = {NULL, 0, 0};
    CHECK(!ldlt_solve(bad, &b, &unused));
    array_free(&unused);
    num_ldlt_free(bad);

    // An indefinite matrix: LDL^T without pivoting still runs here, and
    // the negative entry in D is the signal the header promises.
    Triplets it = ARRAY_INIT;
    tp(&it, 0, 0, 1.0);
    tp(&it, 1, 1, -2.0);
    NumCsr indefinite = NUM_CSR_INIT;
    from_triplets(2, 2, &it, &indefinite);
    NumLdlt *ind = num_ldlt_new();
    CHECK(num_ldlt_factorize(ind, &indefinite, NUM_ORDERING_NATURAL, 1e-13));
    CHECK(num_ldlt_negative_eigenvalue_count(ind) == 1);
    num_ldlt_free(ind);
    num_csr_free(&indefinite);
    num_csr_free(&singular);
    free(dense_x.items);
    cad_matn_free(&dense);
    array_free(&b);
    num_csr_free(&a);
}

static void test_fill_reduction(void) {
    double h = 0.0;
    NumCsr a = NUM_CSR_INIT;
    laplacian_2d(20, &h, &a);
    int fill[4] = {0, 0, 0, 0};
    NumDoubles b = {NULL, 0, 0};
    doubles_filled(&b, (size_t)a.rows, 1.0);
    NumDoubles reference = {NULL, 0, 0};
    for (int k = 0; k < 4; ++k) {
        NumLdlt *ldlt = num_ldlt_new();
        CHECK(num_ldlt_factorize(ldlt, &a, kOrderings[k], 1e-13));
        fill[k] = num_ldlt_factor_nonzeros(ldlt);
        NumDoubles x = {NULL, 0, 0};
        CHECK(ldlt_solve(ldlt, &b, &x));
        // Whatever the ordering, the answer is the same problem's answer.
        if (k == 0) {
            array_resize(&reference, x.len);
            for (size_t i = 0; i < x.len; ++i) reference.items[i] = x.items[i];
        } else {
            for (size_t i = 0; i < x.len; ++i) CHECK(near_tol(x.items[i], reference.items[i], 1e-8));
        }
        // And it really solves the system.
        NumDoubles ax = {NULL, 0, 0};
        multiply(&a, &x, &ax);
        for (size_t i = 0; i < ax.len; ++i) CHECK(near_tol(ax.items[i], b.items[i], 1e-6));
        array_free(&ax);
        array_free(&x);
        num_ldlt_free(ldlt);
    }
    // The orderings must actually earn their place: both should produce
    // less fill than the natural ordering on a 2D grid, and minimum
    // degree should beat or match RCM.
    printf("  fill: natural=%d rcm=%d mindeg=%d amd=%d\n", fill[0], fill[1], fill[2], fill[3]);
    CHECK(fill[1] < fill[0]);
    CHECK(fill[2] < fill[0]);
    CHECK(fill[2] <= fill[1]);
    // AMD APPROXIMATES THE DEGREE, NOT THE FACTORIZATION. It may pick a
    // different pivot from exact minimum degree and so produce a
    // different amount of fill -- but it has to be in the same league,
    // and it has to beat the orderings it exists to replace.
    CHECK(fill[3] < fill[0]);
    CHECK(fill[3] <= fill[1]);
    CHECK(fill[3] < fill[2] * 2);
    array_free(&reference);
    array_free(&b);
    num_csr_free(&a);
}

// A 3D Laplacian, which is where an ordering earns its keep: in two
// dimensions almost anything works and in three the difference between
// orderings is the difference between a factorization that fits and one
// that does not.
static int index3(int m, int i, int j, int k) { return (k * m + j) * m + i; }

static void laplacian_3d(int m, NumCsr *out) {
    Triplets triplets = ARRAY_INIT;
    const int n = m * m * m;
    for (int k = 0; k < m; ++k) {
        for (int j = 0; j < m; ++j) {
            for (int i = 0; i < m; ++i) {
                const int row = index3(m, i, j, k);
                tp(&triplets, row, row, 6.0);
                const int neighbours[6][3] = {{i - 1, j, k}, {i + 1, j, k}, {i, j - 1, k},
                                              {i, j + 1, k}, {i, j, k - 1}, {i, j, k + 1}};
                for (int q = 0; q < 6; ++q) {
                    const int *nb = neighbours[q];
                    if (nb[0] < 0 || nb[0] >= m || nb[1] < 0 || nb[1] >= m || nb[2] < 0 || nb[2] >= m) {
                        continue;
                    }
                    tp(&triplets, row, index3(m, nb[0], nb[1], nb[2]), -1.0);
                }
            }
        }
    }
    from_triplets(n, n, &triplets, out);
}

static double seconds_for(const NumCsr *a, NumOrdering ordering, int *out_fill) {
    const clock_t began = clock();
    NumLdlt *ldlt = num_ldlt_new();
    const bool ok = num_ldlt_factorize(ldlt, a, ordering, 1e-13);
    const clock_t ended = clock();
    *out_fill = ok ? num_ldlt_factor_nonzeros(ldlt) : -1;
    if (!ok) {
        const StrView e = num_ldlt_error(ldlt);
        printf("      %.*s\n", (int)e.len, e.ptr);
    }
    num_ldlt_free(ldlt);
    return (double)(ended - began) / CLOCKS_PER_SEC;
}

static void test_multigrid(void) {
    printf("smoothed-aggregation multigrid:\n");
    // The sparse-times-sparse product the Galerkin operator is built
    // from, against a dense product of the same two matrices. Everything
    // in the hierarchy rests on this, so it is checked on its own first.
    {
        Triplets ta = ARRAY_INIT;
        Triplets tb = ARRAY_INIT;
        for (int i = 0; i < 5; ++i) {
            for (int j = 0; j < 4; ++j) {
                if ((i + j) % 3 == 0) continue;
                tp(&ta, i, j, 1.0 + 0.25 * (double)(i * 4 + j));
            }
        }
        for (int i = 0; i < 4; ++i) {
            for (int j = 0; j < 3; ++j) {
                if ((i * j) % 2 == 1) continue;
                tp(&tb, i, j, 0.5 - 0.1 * (double)(i * 3 + j));
            }
        }
        NumCsr a = NUM_CSR_INIT;
        NumCsr b = NUM_CSR_INIT;
        from_triplets(5, 4, &ta, &a);
        from_triplets(4, 3, &tb, &b);
        NumCsr product = NUM_CSR_INIT;
        num_multiply(&a, &b, &product);
        CHECK(product.rows == 5 && product.cols == 3);
        for (int i = 0; i < 5; ++i) {
            for (int j = 0; j < 3; ++j) {
                double expected = 0.0;
                for (int k = 0; k < 4; ++k) expected += num_csr_at(&a, i, k) * num_csr_at(&b, k, j);
                CHECK(near_tol(num_csr_at(&product, i, j), expected, 1e-12));
            }
        }
        num_csr_free(&product);
        num_csr_free(&b);
        num_csr_free(&a);
    }

    NumCsr a = NUM_CSR_INIT;
    laplacian_3d(16, &a);
    const NumMultigridOptions options = NUM_MULTIGRID_OPTIONS_INIT;
    NumAmg *amg = num_amg_new();
    Str error = STR_INIT;
    if (!num_amg_build(amg, &a, &options, &error)) {
        printf("  build failed: %s\n", str_cstr(&error));
        CHECK(false);
        str_free(&error);
        num_amg_free(amg);
        num_csr_free(&a);
        return;
    }
    str_free(&error);
    printf("  %d levels, operator complexity %.2f:", num_amg_levels(amg), num_amg_operator_complexity(amg));
    for (int level = 0; level < num_amg_levels(amg); ++level) {
        printf(" %d", num_amg_rows_at_level(amg, level));
    }
    printf("\n");

    // IT HAS TO ACTUALLY COARSEN. A hierarchy whose levels barely shrink
    // costs the work of every level and buys the convergence of none, and
    // it is the most common way an aggregation scheme fails while
    // appearing to work.
    CHECK(num_amg_levels(amg) >= 3);
    for (int level = 1; level < num_amg_levels(amg); ++level) {
        CHECK(num_amg_rows_at_level(amg, level) < num_amg_rows_at_level(amg, level - 1) * 3 / 4);
    }
    // And it has to be affordable. Much above two and the cycle costs
    // more than it saves.
    CHECK(num_amg_operator_complexity(amg) > 1.0);
    CHECK(num_amg_operator_complexity(amg) < 2.5);

    // THE V-CYCLE MUST BE SYMMETRIC OR CONJUGATE GRADIENTS IS INVALID.
    // Not approximately: the method's whole derivation assumes the
    // preconditioner is a symmetric positive-definite operator, and an
    // asymmetric one does not merely converge more slowly, it converges
    // to the wrong thing or wanders. This is why the smoother is damped
    // Jacobi and why there are the same number of sweeps before and after
    // the coarse solve, and it is worth checking rather than arguing.
    {
        const int n = a.rows;
        double *u = calloc((size_t)n, sizeof *u);
        double *v = calloc((size_t)n, sizeof *v);
        for (int i = 0; i < n; ++i) {
            u[i] = sin(0.7 * (double)i);
            v[i] = cos(0.3 * (double)i + 1.0);
        }
        NumDoubles mu = {NULL, 0, 0};
        NumDoubles mv = {NULL, 0, 0};
        num_amg_apply(amg, u, (size_t)n, &mu);
        num_amg_apply(amg, v, (size_t)n, &mv);
        double left = 0.0;
        double right = 0.0;
        double scale = 0.0;
        for (int i = 0; i < n; ++i) {
            left += mu.items[i] * v[i];
            right += u[i] * mv.items[i];
            scale += fabs(mu.items[i] * v[i]);
        }
        printf("  <Mu,v> - <u,Mv> = %.3e against %.3e\n", left - right, scale);
        CHECK(fabs(left - right) < scale * 1e-10);
        // Positive definite, which is the other half of the requirement.
        double energy = 0.0;
        for (int i = 0; i < n; ++i) {
            energy += u[i] * mu.items[i];
        }
        CHECK(energy > 0.0);
        array_free(&mv);
        array_free(&mu);
        free(v);
        free(u);
    }

    // THE DEFINING PROPERTY: the iteration count stops depending on the
    // mesh. A local preconditioner damps only the error that varies
    // quickly, so the count grows as the grid is refined; multigrid
    // represents the slowly varying error where it is no longer slowly
    // varying. This is the whole reason the part exists, and a table is
    // the only honest way to show it -- one grid size would prove nothing.
    printf("  %-8s %-10s %-10s %-10s %-10s\n", "grid", "unknowns", "jacobi", "ic(0)", "amg");
    int jacobi_counts[4];
    int cholesky_counts[4];
    int amg_counts[4];
    const int sizes[4] = {8, 12, 16, 20};
    for (int s = 0; s < 4; ++s) {
        const int m = sizes[s];
        NumCsr problem = NUM_CSR_INIT;
        laplacian_3d(m, &problem);
        NumDoubles b = {NULL, 0, 0};
        doubles_filled(&b, (size_t)problem.rows, 1.0);
        int counts[3] = {0, 0, 0};
        const NumPreconditioner kinds[3] = {NUM_PRECONDITIONER_JACOBI, NUM_PRECONDITIONER_INCOMPLETE_CHOLESKY,
                                            NUM_PRECONDITIONER_ALGEBRAIC_MULTIGRID};
        for (int which = 0; which < 3; ++which) {
            NumIterativeOptions opt = default_iterative_options();
            opt.preconditioner = kinds[which];
            opt.tolerance = 1e-10;
            opt.max_iterations = 4000;
            NumDoubles x = {NULL, 0, 0};
            NumIterativeResult result = conjugate_gradient(&problem, &b, &x, &opt);
            CHECK(result.converged);
            counts[which] = result.iterations;
            num_iterative_result_free(&result);
            // And it solved the problem, whichever preconditioner was used.
            NumDoubles ax = {NULL, 0, 0};
            multiply(&problem, &x, &ax);
            double worst = 0.0;
            for (size_t i = 0; i < ax.len; ++i) {
                worst = max_of(worst, fabs(ax.items[i] - 1.0));
            }
            CHECK(worst < 1e-6);
            array_free(&ax);
            array_free(&x);
        }
        printf("  %-8d %-10d %-10d %-10d %-10d\n", m, problem.rows, counts[0], counts[1], counts[2]);
        jacobi_counts[s] = counts[0];
        cholesky_counts[s] = counts[1];
        amg_counts[s] = counts[2];
        array_free(&b);
        num_csr_free(&problem);
    }
    // THE COMPARISON IS BETWEEN THE TRENDS, NOT BETWEEN TWO NUMBERS. On
    // any single grid a preconditioner can be made to look good by
    // tuning, and on a coarse one multigrid loses to incomplete Cholesky
    // outright -- it is a method for large problems and says so. What
    // makes it different in kind is that the local preconditioners' counts
    // grow with the mesh and multigrid's does not.
    CHECK(jacobi_counts[3] > jacobi_counts[0] * 2);
    CHECK(cholesky_counts[3] > cholesky_counts[0] * 3 / 2);
    CHECK(amg_counts[3] < amg_counts[0] * 13 / 10);
    // So its advantage widens as the problem grows, which is the claim
    // stated as a number: the ratio at the finest grid is at least twice
    // the ratio at the coarsest.
    const double coarse_ratio = (double)jacobi_counts[0] / (double)amg_counts[0];
    const double fine_ratio = (double)jacobi_counts[3] / (double)amg_counts[3];
    printf("  multigrid's advantage over Jacobi: %.2fx at %d unknowns, %.2fx at %d\n", coarse_ratio, 512, fine_ratio,
           8000);
    CHECK(fine_ratio > coarse_ratio * 2.0);
    CHECK(amg_counts[3] * 2 < jacobi_counts[3]);
    num_amg_free(amg);
    num_csr_free(&a);
}

static void out_of_core_rhs(NumDoubles *b, size_t n, int which) {
    doubles_filled(b, n, 0.0);
    for (size_t i = 0; i < b->len; ++i) {
        b->items[i] = 1.0 + (double)((i * 7 + (size_t)which) % 5);
    }
}

static void test_out_of_core(void) {
    printf("a factor solved from disk:\n");
    NumCsr a = NUM_CSR_INIT;
    laplacian_3d(12, &a);
    NumLdlt *ldlt = num_ldlt_new();
    CHECK(num_ldlt_factorize(ldlt, &a, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 1e-13));
    const long long in_memory = num_ldlt_bytes_in_memory(ldlt);
    NumDoubles answers[3] = {{NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}};
    // Several right-hand sides, because that is the case spilling is for:
    // one factorization solved against many times.
    for (int which = 0; which < 3; ++which) {
        NumDoubles b = {NULL, 0, 0};
        out_of_core_rhs(&b, (size_t)a.rows, which);
        NumDoubles x = {NULL, 0, 0};
        CHECK(ldlt_solve(ldlt, &b, &x));
        answers[which] = x;
        array_free(&b);
    }

    const char *tmpdir = getenv("TMPDIR");
    Str path = str_from_cstr(tmpdir != NULL ? tmpdir : "/tmp");
    str_append_cstr(&path, "/mep-num-sparse-spill.bin");
    Str error = STR_INIT;
    if (!num_ldlt_spill_to(ldlt, str_cstr(&path), &error)) printf("  %s\n", str_cstr(&error));
    CHECK(num_ldlt_is_spilled(ldlt));
    // THE MEMORY IS ACTUALLY RELEASED, which is the only reason to do
    // this. A buffer that has been cleared may still hold its allocation,
    // so the test asks for the number rather than trusting the call.
    printf("  %lld bytes of factor in memory, %lld after spilling to a file\n", in_memory,
           num_ldlt_bytes_in_memory(ldlt));
    CHECK(in_memory > 0);
    CHECK(num_ldlt_bytes_in_memory(ldlt) == 0);

    // AND THE ANSWERS ARE THE SAME BITS. Streaming the factor from a file
    // changes the order nothing is read in and none of the arithmetic, so
    // agreement to round-off would not be good enough -- it would mean
    // something had changed that should not have.
    for (int which = 0; which < 3; ++which) {
        NumDoubles b = {NULL, 0, 0};
        out_of_core_rhs(&b, (size_t)a.rows, which);
        NumDoubles x = {NULL, 0, 0};
        CHECK(ldlt_solve(ldlt, &b, &x));
        CHECK(x.len == answers[which].len);
        for (size_t i = 0; i < x.len; ++i) {
            CHECK(x.items[i] == answers[which].items[i]);
        }
        array_free(&x);
        array_free(&b);
    }

    // Read back into memory, and it is the same factor again.
    if (!num_ldlt_reload(ldlt, &error)) printf("  %s\n", str_cstr(&error));
    CHECK(!num_ldlt_is_spilled(ldlt));
    CHECK(num_ldlt_bytes_in_memory(ldlt) == in_memory);
    NumDoubles b = {NULL, 0, 0};
    doubles_filled(&b, (size_t)a.rows, 1.0);
    NumDoubles x = {NULL, 0, 0};
    CHECK(ldlt_solve(ldlt, &b, &x));
    NumDoubles ax = {NULL, 0, 0};
    multiply(&a, &x, &ax);
    for (size_t i = 0; i < ax.len; ++i) CHECK(near_tol(ax.items[i], 1.0, 1e-8));

    // A spilled factor whose file has gone is a failed solve, not a
    // solve with whatever was in the buffer. This is the failure mode
    // worth checking, because the rest of the object still looks
    // perfectly factorized.
    CHECK(num_ldlt_spill_to(ldlt, str_cstr(&path), &error));
    CHECK(remove(str_cstr(&path)) == 0);
    CHECK(!ldlt_solve(ldlt, &b, &x));
    CHECK(!num_ldlt_reload(ldlt, &error));
    printf("  with the file gone: %s\n", str_cstr(&error));
    array_free(&ax);
    array_free(&x);
    array_free(&b);
    str_free(&error);
    str_free(&path);
    for (int which = 0; which < 3; ++which) array_free(&answers[which]);
    num_ldlt_free(ldlt);
    num_csr_free(&a);
}

static void test_amd_scales(void) {
    printf("ordering a three-dimensional problem:\n");
    // THE SIZE IS THE TEST. Exact minimum degree forms every clique
    // explicitly, so it used to be switched off above twenty thousand
    // unknowns and replaced with Cuthill-McKee -- a correctness-adjacent
    // fallback, because the caller asked for one ordering and got
    // another. AMD is left on at every size, so what has to be shown is
    // that it stays fast where the exact one does not, and that its fill
    // is no worse for it.
    const int sizes[3] = {8, 14, 20};
    for (int s = 0; s < 3; ++s) {
        NumCsr a = NUM_CSR_INIT;
        laplacian_3d(sizes[s], &a);
        int amd_fill = 0;
        int md_fill = 0;
        int rcm_fill = 0;
        const double amd_seconds = seconds_for(&a, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, &amd_fill);
        const double rcm_seconds = seconds_for(&a, NUM_ORDERING_REVERSE_CUTHILL_MCKEE, &rcm_fill);
        const double md_seconds = seconds_for(&a, NUM_ORDERING_MINIMUM_DEGREE, &md_fill);
        printf("  %5d unknowns:  amd %8d in %6.3fs   mindeg %8d in %6.3fs   rcm %8d in "
               "%6.3fs\n",
               a.rows, amd_fill, amd_seconds, md_fill, md_seconds, rcm_fill, rcm_seconds);
        CHECK(amd_fill > 0);
        CHECK(md_fill > 0);
        // Both minimum-degree variants beat a bandwidth ordering in three
        // dimensions, which is the whole reason to prefer them.
        CHECK(amd_fill < rcm_fill);
        CHECK(amd_fill < md_fill * 1.5);
        // And AMD is not slower than the exact one it replaces. On the
        // smallest problem the two are too quick to compare, so this only
        // asks at the size where it matters.
        if (a.rows > 2000) CHECK(amd_seconds <= md_seconds);

        // It still has to solve the problem. An ordering is a permutation
        // and nothing else, so a wrong one shows up here rather than in
        // the fill count.
        NumLdlt *ldlt = num_ldlt_new();
        CHECK(num_ldlt_factorize(ldlt, &a, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 1e-13));
        NumDoubles b = {NULL, 0, 0};
        doubles_filled(&b, (size_t)a.rows, 1.0);
        NumDoubles x = {NULL, 0, 0};
        CHECK(ldlt_solve(ldlt, &b, &x));
        NumDoubles ax = {NULL, 0, 0};
        multiply(&a, &x, &ax);
        double worst = 0.0;
        for (size_t i = 0; i < ax.len; ++i) worst = max_of(worst, fabs(ax.items[i] - 1.0));
        CHECK(worst < 1e-8);
        array_free(&ax);
        array_free(&x);
        array_free(&b);
        num_ldlt_free(ldlt);
        num_csr_free(&a);
    }
}

static void test_iterative(void) {
    double h = 0.0;
    NumCsr a = NUM_CSR_INIT;
    laplacian_2d(16, &h, &a);
    const int n = a.rows;
    NumDoubles b = {NULL, 0, 0};
    doubles_filled(&b, (size_t)n, 0.0);
    for (int i = 0; i < n; ++i) b.items[i] = sin((double)i * 0.1);

    NumLdlt *direct = num_ldlt_new();
    CHECK(num_ldlt_factorize(direct, &a, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 1e-13));
    NumDoubles exact = {NULL, 0, 0};
    CHECK(ldlt_solve(direct, &b, &exact));

    const NumPreconditioner kinds[3] = {NUM_PRECONDITIONER_NONE, NUM_PRECONDITIONER_JACOBI,
                                        NUM_PRECONDITIONER_INCOMPLETE_CHOLESKY};
    int iterations[3] = {0, 0, 0};
    for (int k = 0; k < 3; ++k) {
        NumIterativeOptions opt = default_iterative_options();
        opt.preconditioner = kinds[k];
        opt.tolerance = 1e-12;
        opt.max_iterations = 5000;
        NumDoubles x = {NULL, 0, 0};
        NumIterativeResult r = conjugate_gradient(&a, &b, &x, &opt);
        CHECK(r.converged);
        iterations[k] = r.iterations;
        // Agreement with the direct solve, not merely a small residual.
        for (size_t i = 0; i < x.len; ++i) CHECK(near_tol(x.items[i], exact.items[i], 1e-8));
        num_iterative_result_free(&r);
        array_free(&x);
    }
    printf("  CG iterations: none=%d jacobi=%d ic0=%d\n", iterations[0], iterations[1], iterations[2]);
    // IC(0) must be a real improvement over no preconditioning, or it is
    // not worth its cost. (Jacobi on this matrix is a constant diagonal,
    // so it changes nothing -- which is itself worth asserting, since a
    // Jacobi that *did* change the count would mean a scaling bug.)
    CHECK(iterations[1] == iterations[0]);
    CHECK(iterations[2] < iterations[0]);

    // A zero right-hand side is a real case (an unloaded body) and must
    // not divide by zero in the relative-residual test.
    NumDoubles zero_b = {NULL, 0, 0};
    doubles_filled(&zero_b, (size_t)n, 0.0);
    NumDoubles zero_x = {NULL, 0, 0};
    const NumIterativeOptions defaults = default_iterative_options();
    NumIterativeResult rz = conjugate_gradient(&a, &zero_b, &zero_x, &defaults);
    CHECK(rz.converged);
    for (size_t i = 0; i < zero_x.len; ++i) CHECK(zero_x.items[i] == 0.0);
    num_iterative_result_free(&rz);

    // CG on a matrix that is not positive definite must say so rather
    // than iterating to a meaningless answer.
    Triplets nt = ARRAY_INIT;
    tp(&nt, 0, 0, 1.0);
    tp(&nt, 1, 1, -1.0);
    NumCsr not_spd = NUM_CSR_INIT;
    from_triplets(2, 2, &nt, &not_spd);
    NumDoubles nb = {NULL, 0, 0};
    array_push(&nb, 1.0);
    array_push(&nb, 1.0);
    NumDoubles nx = {NULL, 0, 0};
    NumIterativeOptions nopt = default_iterative_options();
    nopt.preconditioner = NUM_PRECONDITIONER_NONE;
    NumIterativeResult rn = conjugate_gradient(&not_spd, &nb, &nx, &nopt);
    CHECK(!rn.converged);
    CHECK(rn.message.len != 0);
    num_iterative_result_free(&rn);
    array_free(&nx);
    array_free(&nb);
    num_csr_free(&not_spd);
    array_free(&zero_x);
    array_free(&zero_b);
    array_free(&exact);
    num_ldlt_free(direct);
    array_free(&b);
    num_csr_free(&a);
}

static void test_gmres(void) {
    // 1D advection-diffusion: -u'' + beta*u' = 1, central differences.
    // The first-derivative term makes the matrix unsymmetric, which is
    // precisely the case CG cannot handle and GMRES exists for.
    const int n = 60;
    const double h = 1.0 / ((double)n + 1.0);
    const double beta = 4.0;
    Triplets t = ARRAY_INIT;
    for (int i = 0; i < n; ++i) {
        tp(&t, i, i, 2.0 / (h * h));
        if (i > 0) tp(&t, i, i - 1, -1.0 / (h * h) - beta / (2.0 * h));
        if (i < n - 1) tp(&t, i, i + 1, -1.0 / (h * h) + beta / (2.0 * h));
    }
    NumCsr a = NUM_CSR_INIT;
    from_triplets(n, n, &t, &a);
    CHECK(!num_csr_is_symmetric(&a, 1e-12));

    NumDoubles b = {NULL, 0, 0};
    doubles_filled(&b, (size_t)n, 1.0);
    NumDoubles x = {NULL, 0, 0};
    NumIterativeOptions opt = default_iterative_options();
    opt.tolerance = 1e-11;
    opt.restart = 30;
    opt.max_iterations = 2000;
    NumIterativeResult r = gmres(&a, &b, &x, &opt);
    CHECK(r.converged);
    num_iterative_result_free(&r);

    // The reported residual must be the true one, not the internal
    // estimate -- the check the implementation's own comment promises.
    NumDoubles ax = {NULL, 0, 0};
    multiply(&a, &x, &ax);
    double residual = 0.0;
    for (size_t i = 0; i < ax.len; ++i) residual += (ax.items[i] - b.items[i]) * (ax.items[i] - b.items[i]);
    CHECK(sqrt(residual) / num_norm2(b.items, b.len) <= 1e-10);

    // GMRES on a symmetric system must agree with CG on the same system.
    double hh = 0.0;
    NumCsr spd = NUM_CSR_INIT;
    laplacian_2d(8, &hh, &spd);
    NumDoubles sb = {NULL, 0, 0};
    doubles_filled(&sb, (size_t)spd.rows, 1.0);
    NumDoubles gx = {NULL, 0, 0};
    NumDoubles cx = {NULL, 0, 0};
    NumIterativeOptions gopt = default_iterative_options();
    gopt.tolerance = 1e-12;
    gopt.restart = 50;
    gopt.max_iterations = 5000;
    NumIterativeResult rg = gmres(&spd, &sb, &gx, &gopt);
    CHECK(rg.converged);
    num_iterative_result_free(&rg);
    NumIterativeResult rc = conjugate_gradient(&spd, &sb, &cx, &gopt);
    CHECK(rc.converged);
    num_iterative_result_free(&rc);
    for (size_t i = 0; i < gx.len; ++i) CHECK(near_tol(gx.items[i], cx.items[i], 1e-7));
    array_free(&cx);
    array_free(&gx);
    array_free(&sb);
    num_csr_free(&spd);
    array_free(&ax);
    array_free(&x);
    array_free(&b);
    num_csr_free(&a);
}

// -Laplacian(u) = 2*pi^2*sin(pi x)*sin(pi y) on the unit square, solved
// directly on an n x n grid; the maximum error against the exact
// solution, or -1 on a failed factorization or solve.
static double solve_on_grid(int n) {
    double h = 0.0;
    NumCsr a = NUM_CSR_INIT;
    laplacian_2d(n, &h, &a);
    NumDoubles b = {NULL, 0, 0};
    NumDoubles exact = {NULL, 0, 0};
    doubles_filled(&b, (size_t)(n * n), 0.0);
    doubles_filled(&exact, (size_t)(n * n), 0.0);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            const double x = ((double)i + 1.0) * h;
            const double y = ((double)j + 1.0) * h;
            const size_t row = (size_t)(i * n + j);
            b.items[row] = 2.0 * CAD_PI * CAD_PI * sin(CAD_PI * x) * sin(CAD_PI * y);
            exact.items[row] = sin(CAD_PI * x) * sin(CAD_PI * y);
        }
    }
    double result = -1.0;
    NumLdlt *ldlt = num_ldlt_new();
    NumDoubles u = {NULL, 0, 0};
    if (num_ldlt_factorize(ldlt, &a, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 1e-13) && ldlt_solve(ldlt, &b, &u)) {
        double max_error = 0.0;
        for (size_t i = 0; i < u.len; ++i) max_error = max_of(max_error, fabs(u.items[i] - exact.items[i]));
        result = max_error;
    }
    array_free(&u);
    num_ldlt_free(ldlt);
    array_free(&exact);
    array_free(&b);
    num_csr_free(&a);
    return result;
}

// The real verification: a problem whose exact solution is known, solved
// on two grids, checked for the convergence *rate* the discretization
// promises. See this file's header comment for why a residual check is
// not a substitute for this.
static void test_manufactured_solution(void) {
    // -Laplacian(u) = 2*pi^2*sin(pi x)*sin(pi y) on the unit square, with
    // u = 0 on the boundary. Exact solution: u = sin(pi x)*sin(pi y).
    // The 5-point stencil is second-order accurate, so halving h must cut
    // the maximum error by about four.
    const double coarse = solve_on_grid(15);
    const double fine = solve_on_grid(31);
    CHECK(coarse > 0.0);
    CHECK(fine > 0.0);
    const double ratio = coarse / fine;
    // Second order means a ratio near 4. A band rather than an exact
    // value, because the grids are finite and the constant is not.
    printf("  manufactured solution: coarse=%.3e fine=%.3e ratio=%.2f\n", coarse, fine, ratio);
    CHECK(ratio > 3.5 && ratio < 4.5);
    // And the absolute error has to be small, not merely converging.
    CHECK(fine < 5e-3);

    // The same problem through CG must reach the same answer -- if the
    // iterative and direct paths disagree here, one of them is solving a
    // different system.
    double h = 0.0;
    NumCsr a = NUM_CSR_INIT;
    laplacian_2d(15, &h, &a);
    NumDoubles b = {NULL, 0, 0};
    doubles_filled(&b, (size_t)(15 * 15), 0.0);
    for (int i = 0; i < 15; ++i) {
        for (int j = 0; j < 15; ++j) {
            const double x = ((double)i + 1.0) * h;
            const double y = ((double)j + 1.0) * h;
            b.items[i * 15 + j] = 2.0 * CAD_PI * CAD_PI * sin(CAD_PI * x) * sin(CAD_PI * y);
        }
    }
    NumLdlt *ldlt = num_ldlt_new();
    CHECK(num_ldlt_factorize(ldlt, &a, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 1e-13));
    NumDoubles direct_u = {NULL, 0, 0};
    CHECK(ldlt_solve(ldlt, &b, &direct_u));
    NumDoubles cg_u = {NULL, 0, 0};
    NumIterativeOptions opt = default_iterative_options();
    opt.tolerance = 1e-13;
    opt.max_iterations = 5000;
    NumIterativeResult r = conjugate_gradient(&a, &b, &cg_u, &opt);
    CHECK(r.converged);
    num_iterative_result_free(&r);
    for (size_t i = 0; i < direct_u.len; ++i) CHECK(near_tol(cg_u.items[i], direct_u.items[i], 1e-7));
    array_free(&cg_u);
    array_free(&direct_u);
    num_ldlt_free(ldlt);
    array_free(&b);
    num_csr_free(&a);
}

// One factorization reused for many right-hand sides -- the property that
// makes a direct solver worth its memory for transient and modal
// analyses, both of which solve with the same matrix hundreds of times.
static void test_multiple_right_hand_sides(void) {
    double h = 0.0;
    NumCsr a = NUM_CSR_INIT;
    laplacian_2d(10, &h, &a);
    NumLdlt *ldlt = num_ldlt_new();
    CHECK(num_ldlt_factorize(ldlt, &a, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 1e-13));
    for (int trial = 0; trial < 20; ++trial) {
        NumDoubles b = {NULL, 0, 0};
        doubles_filled(&b, (size_t)a.rows, 0.0);
        for (size_t i = 0; i < b.len; ++i) {
            b.items[i] = cos((double)i * 0.37 + (double)trial);
        }
        NumDoubles x = {NULL, 0, 0};
        CHECK(ldlt_solve(ldlt, &b, &x));
        NumDoubles ax = {NULL, 0, 0};
        multiply(&a, &x, &ax);
        for (size_t i = 0; i < ax.len; ++i) CHECK(near_tol(ax.items[i], b.items[i], 1e-7));
        array_free(&ax);
        array_free(&x);
        array_free(&b);
    }
    num_ldlt_free(ldlt);
    num_csr_free(&a);
}

int main(void) {
    test_assembly();
    test_orderings();
    test_direct_solve();
    test_fill_reduction();
    test_amd_scales();
    test_out_of_core();
    test_multigrid();
    test_iterative();
    test_gmres();
    test_manufactured_solution();
    test_multiple_right_hand_sides();
    printf("num_sparse_test passed (%d checks)\n", g_checks);
    return 0;
}
