#ifndef MEP_NUM_SPARSE_H
#define MEP_NUM_SPARSE_H

// Sparse linear algebra (plans/CAD_FEM_PLAN.md Part 0.3).
//
// This is on the critical path for two things that look unrelated: the
// sketch constraint solver (Part D.2), which solves a nonlinear
// least-squares system whose Jacobian is extremely sparse because each
// constraint touches two or three entities out of hundreds, and every FEM
// solver from Part H onward, whose stiffness matrix is sparse for exactly
// the same structural reason -- an element couples only the handful of
// nodes it contains. Neither can use the dense MatrixNd in cad_math.h: a
// 100k-DOF stiffness matrix is 80 GB dense and about 8 MB sparse.
//
// There is no external dependency here, in keeping with the rest of this
// codebase (docs/architecture.org: "no UI toolkit, no browser engine, no
// PDF library"). What that costs and what it does not is worth being
// precise about, since numerical linear algebra is the one area where
// the gap between a correct implementation and a fast one is largest:
//
//   * Correctness and convergence are not compromised. The factorization
//     below is a textbook up-looking simplicial LDL^T, and it produces
//     the same factors to round-off as any other implementation of the
//     same algorithm.
//   * Raw speed is. A supernodal factorization groups columns with
//     identical sparsity patterns so the inner loops become dense
//     matrix-matrix products running at cache-friendly BLAS-3 speed;
//     this simplicial one works a column at a time and will be several
//     times slower on a large 3D problem. That is a known, bounded gap
//     with a known fix (Part H.4), and taking it now buys a factorization
//     that is small enough to read and test.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

// One entry of a matrix under construction. Assembly in both the
// constraint solver and the FEM assembler naturally produces duplicates
// -- every element that touches a pair of DOFs contributes to the same
// coefficient -- so duplicates are summed rather than rejected.
typedef struct NumTriplet {
    int row;
    int col;
    double value;
} NumTriplet;

typedef struct NumInts {
    int *items;
    size_t len, cap;
} NumInts;

typedef struct NumDoubles {
    double *items;
    size_t len, cap;
} NumDoubles;

/** @brief A read-only view of `len` doubles (a near-null-space vector). */
typedef struct NumVecView {
    const double *data;
    size_t len;
} NumVecView;

// Compressed sparse row. Immutable once built: every operation that would
// change the pattern makes a new matrix instead, which keeps the
// symbolic analysis below safe to cache against a given matrix.
typedef struct NumCsr {
    int rows, cols;
    int *row_start;  // rows+1 entries (NULL for an empty matrix)
    int *col_index;  // nnz, sorted within each row
    double *values;  // nnz
    int nnz;
} NumCsr;

#define NUM_CSR_INIT {0, 0, NULL, NULL, NULL, 0}

void num_csr_free(NumCsr *m);
void num_csr_copy(NumCsr *dst, const NumCsr *src);
// Builds from triplets, summing duplicates and dropping exact zeros.
// Out-of-range entries are ignored rather than clamped -- silently
// moving a coefficient to a different DOF would be far worse than
// losing it, and the assembler is where such a bug belongs.
void num_csr_from_triplets(int rows, int cols, const NumTriplet *triplets, size_t count, NumCsr *out);
// Identity, and a diagonal matrix -- used by the tests and as a
// trivial preconditioner.
void num_csr_identity(int n, NumCsr *out);
// Coefficient lookup by binary search within the row. O(log nnz_row)
// -- fine for tests and diagnostics, not for an inner loop.
double num_csr_at(const NumCsr *m, int row, int col);
/** @brief y = A*x into `y` (Rows() entries, zeros when `xlen` is not Cols()). */
void num_csr_multiply(const NumCsr *m, const double *x, size_t xlen, NumDoubles *y);
/** @brief y = A^T * x into `y` (Cols() entries, zeros when `xlen` is not Rows()). */
void num_csr_multiply_transposed(const NumCsr *m, const double *x, size_t xlen, NumDoubles *y);
void num_csr_transposed(const NumCsr *m, NumCsr *out);
// A^T * A, the normal-equations matrix behind the sketch solver's
// sparse path. Symmetric by construction, stored in full.
void num_csr_transposed_times_self(const NumCsr *m, NumCsr *out);
// True when the pattern and the values are both symmetric to `tol`.
// The factorization below assumes symmetry and does not check it on
// every call, so this exists for the caller to assert once.
bool num_csr_is_symmetric(const NumCsr *m, double tol);
// P*A*P^T for a permutation given as `perm[new_index] = old_index`.
void num_csr_permuted(const NumCsr *m, const int *perm, size_t n, NumCsr *out);

// ---------------------------------------------------------------------
// Fill-reducing orderings
// ---------------------------------------------------------------------

// Which ordering to apply before factorizing. The choice matters more
// than almost anything else in a direct solver: factorizing a 3D FEM
// stiffness matrix in its natural node order can produce an L with two
// orders of magnitude more nonzeros than a good ordering does, and the
// factorization cost grows faster than that.
typedef enum NumOrdering {
    // No reordering. Correct, and occasionally the right answer for a
    // matrix that is already banded (a 1D problem, a swept mesh).
    NUM_ORDERING_NATURAL,
    // Reverse Cuthill-McKee: a breadth-first numbering from a
    // pseudo-peripheral node, reversed. Cheap, deterministic, and good
    // at turning an arbitrary mesh's matrix into a narrow band. Weaker
    // than minimum degree on 3D problems, stronger on thin/elongated
    // ones where a band really does exist.
    NUM_ORDERING_REVERSE_CUTHILL_MCKEE,
    // Minimum degree: repeatedly eliminate the node of least degree,
    // filling in its neighbourhood as a clique.
    //
    // The straightforward O(n*d^2) formulation, kept because it is the
    // definition the approximate one is measured against and because on a
    // small matrix it is exact where the approximation is not. It forms
    // each clique explicitly, so it is too slow to leave on past a few
    // tens of thousands of unknowns -- which is what
    // ApproximateMinimumDegree exists for and why that is the default.
    NUM_ORDERING_MINIMUM_DEGREE,
    // AMD: the same heuristic on a quotient graph, with approximate
    // degrees, supervariables, mass elimination and element absorption.
    // Near-linear in practice and the right default for anything large.
    // The approximation is of the *degree*, which is a heuristic choice
    // of pivot -- not of the factorization, which is exact either way.
    NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE,
} NumOrdering;

// Computes an ordering of a symmetric matrix's graph. Returns
// `perm[new_index] = old_index`; `InvertPermutation` gives the other
// direction. Only the pattern is read, never the values.
void num_compute_ordering(const NumCsr *a, NumOrdering ordering, NumInts *perm);
void num_invert_permutation(const int *perm, size_t n, NumInts *inv);

// ---------------------------------------------------------------------
// Direct factorization
// ---------------------------------------------------------------------

// Sparse LDL^T of a symmetric matrix: A = P^T (L D L^T) P, with L unit
// lower triangular and D diagonal.
//
// No pivoting. That is a real restriction and not a shortcut: LDL^T
// without pivoting is guaranteed to exist only for a matrix that is
// positive definite (or quasi-definite). A FEM stiffness matrix with its
// rigid-body modes properly constrained is positive definite, which is
// why this is the right factorization for Part H; an *unconstrained* one
// is singular, and the honest response to that is to say so rather than
// to return a number, which is what Factorize does. Indefinite systems
// -- the saddle-point matrices that Lagrange-multiplier constraints and
// mixed formulations produce -- need Bunch-Kaufman pivoting and are not
// handled here; Part H.3 uses elimination rather than multipliers for
// single-point constraints partly for this reason.
typedef struct NumLdlt NumLdlt;

NumLdlt *num_ldlt_new(void);
void num_ldlt_free(NumLdlt *f);
// Analyzes and factorizes in one call. Returns false on a structurally
// or numerically singular matrix, with a description in Error().
//
// `singular_tolerance` is relative to the largest diagonal entry of
// `a`: a pivot smaller than that fraction of it is reported as
// singular rather than divided by. An exact-zero test is not enough,
// and the difference is the single most common user error in finite
// elements -- a model that is not fully restrained has rigid-body
// modes whose pivots land at round-off rather than at exactly zero,
// so an exact test lets the factorization "succeed" and return
// arbitrarily large garbage. The default is loose enough to admit a
// genuinely ill-conditioned but valid model (a thin shell can reach
// 1e10) and tight enough to catch a rigid-body mode (round-off, near
// 1e-16). A caller that knows its matrix is worse-conditioned than
// that can lower it.
bool num_ldlt_factorize(NumLdlt *f, const NumCsr *a, NumOrdering ordering, double singular_tolerance);
// Solves A*x = b using the stored factors. Factorize must have
// succeeded. Cheap relative to factorization, so many right-hand
// sides (a transient solve's time steps, a modal solver's shift-invert
// iterations) reuse one factorization -- which is the main reason to
// prefer a direct solver at all.
bool num_ldlt_solve(const NumLdlt *f, const double *b, size_t n, NumDoubles *x);
bool num_ldlt_is_factorized(const NumLdlt *f);
StrView num_ldlt_error(const NumLdlt *f);
// Nonzeros in L. The measure of how well the ordering worked, and
// what the tests compare across orderings.
int num_ldlt_factor_nonzeros(const NumLdlt *f);
// Number of negative entries in D. For a matrix that should be
// positive definite this must be zero; it is also exactly the
// information Sturm-sequence mode counting needs in Part I.4, which
// is why it is exposed rather than kept internal.
int num_ldlt_negative_eigenvalue_count(const NumLdlt *f);
/** @brief D, `*n` entries. */
const double *num_ldlt_diagonal(const NumLdlt *f, size_t *n);
// --- Out of core ------------------------------------------------------
//
// Writes L to `path`, releases it from memory, and makes Solve stream
// it back a column at a time. The factor is the large thing -- its
// fill is many times the matrix's own non-zeros in three dimensions --
// and it is also the thing a solve reads once forwards and once
// backwards in column order, which is exactly what a file is good at.
//
// WHAT THIS IS NOT. The *factorization* still needs the whole factor
// in memory, because the up-looking algorithm above reaches back into
// arbitrary earlier columns as it forms each row. Making that
// out-of-core means a left-looking or multifrontal scheme, where a
// column is finished and never revisited, and that is a different
// factorization rather than an option on this one. What is here helps
// the case where a factor is computed once and solved against many
// times afterwards -- a transient, a modal shift-invert, a load-case
// sweep -- and it is said plainly rather than described as more.
bool num_ldlt_spill_to(NumLdlt *f, const char *path, Str *error);
// Reads a spilled factor back into memory.
bool num_ldlt_reload(NumLdlt *f, Str *error);
bool num_ldlt_is_spilled(const NumLdlt *f);
// Bytes of L held in memory: what a caller decides to spill on.
long long num_ldlt_bytes_in_memory(const NumLdlt *f);

// ---------------------------------------------------------------------
// Iterative solution
// ---------------------------------------------------------------------

typedef enum NumPreconditioner {
    NUM_PRECONDITIONER_NONE,
    // Diagonal scaling. Almost free, and on a well-scaled FEM problem
    // still worth a large constant factor.
    NUM_PRECONDITIONER_JACOBI,
    // Incomplete Cholesky with no fill beyond A's own pattern. Much more
    // effective than Jacobi and still cheap to build, but it can break
    // down (a non-positive pivot) even for a positive-definite A, in
    // which case IncompleteCholesky below reports failure and the caller
    // falls back to Jacobi rather than silently producing a useless
    // preconditioner.
    NUM_PRECONDITIONER_INCOMPLETE_CHOLESKY,
    // Smoothed-aggregation algebraic multigrid, as one V-cycle per
    // application.
    //
    // WHAT MAKES IT DIFFERENT IN KIND from the three above. Jacobi and
    // incomplete Cholesky are local: they damp the parts of the error
    // that vary quickly from one unknown to the next and do nothing to
    // the parts that vary slowly across the whole model, so the iteration
    // count grows as the mesh is refined -- roughly like 1/h, which means
    // halving the element size doubles the work per solve on top of the
    // work from having more unknowns. Multigrid represents the slowly
    // varying error on a coarser problem, where it is no longer slowly
    // varying, and recurses. Done properly the iteration count stops
    // depending on the mesh size at all, which is the only thing that
    // makes a very large model solvable iteratively.
    NUM_PRECONDITIONER_ALGEBRAIC_MULTIGRID,
} NumPreconditioner;

// Smoothed aggregation, and the choices it needs.
typedef struct NumMultigridOptions {
    // Two unknowns are "strongly connected" when |a_ij| exceeds this
    // fraction of the largest off-diagonal in row i. Aggregates are grown
    // along strong connections only, so this is what decides the shape of
    // the coarsening. Measured against the row's own maximum rather than
    // against sqrt(a_ii * a_jj), which is the textbook form and does not
    // survive the change of scale the Galerkin product makes at each
    // level -- see the note where it is used.
    double strength_threshold;
    // Stop coarsening at this size and factor the coarse problem
    // directly. Small enough that the direct solve is negligible, large
    // enough that the hierarchy does not go on for ever.
    int coarse_limit;
    int max_levels;
    // Two, not one, and measured rather than chosen: on a cantilever at
    // four thousand unknowns one sweep took 41 iterations and two took
    // 32, for one extra damped-Jacobi pass in each direction. Three took
    // 28, which no longer pays for itself.
    int smoothing_sweeps;
    // Damping for the Jacobi smoother and for smoothing the prolongator.
    // Zero derives it from an estimate of the spectral radius, which is
    // what it should be; a fixed value is for reproducing a particular
    // run.
    double damping;
    // THE NEAR-NULL SPACE IS WHAT MAKES THIS WORK ON ELASTICITY, and
    // getting it wrong is the difference between mesh-independent
    // convergence and no convergence at all. Multigrid is built on the
    // coarse grid being able to represent the error that the smoother
    // cannot reduce, and for an elliptic operator that error looks like
    // the operator's near-null space: for a Laplacian, a constant; for
    // elasticity, the six rigid-body modes. The default is the single
    // constant vector, which is right for a scalar problem and only
    // partly right for a vector one. A caller with coordinates should
    // pass the rigid modes.
    const NumVecView *near_null_space;  // near_null_count vectors
    size_t near_null_count;
    // Unknowns per node: 3 for a solid, 1 for a scalar field.
    //
    // AGGREGATION HAPPENS ON NODES, NOT ON UNKNOWNS, AND IT MATTERS. Told
    // nothing, the aggregator works on the matrix graph, where a node's
    // x, y and z rows are three separate vertices that may land in three
    // different aggregates. The six rigid-body modes then describe
    // nothing in particular on any of them, and the method degenerates to
    // a slightly better Jacobi: on a cantilever its iteration count grew
    // with the mesh exactly as incomplete Cholesky's did, which is the
    // one thing multigrid is supposed not to do. With the block size the
    // node graph is aggregated instead and every unknown of a node goes
    // where the node goes.
    int block_size;
} NumMultigridOptions;

#define NUM_MULTIGRID_OPTIONS_INIT {0.25, 300, 25, 2, 0.0, NULL, 0, 1}

typedef struct NumIterativeOptions {
    int max_iterations;
    // Convergence is on the *relative* residual ||b - Ax|| / ||b||, so
    // the same tolerance means the same thing regardless of how the
    // problem is scaled.
    double tolerance;
    NumPreconditioner preconditioner;
    NumMultigridOptions multigrid;
    // Restart length for GMRES only. Larger converges in fewer iterations
    // but costs memory and orthogonalization time quadratic in this.
    int restart;
} NumIterativeOptions;

#define NUM_ITERATIVE_OPTIONS_INIT {1000, 1e-10, NUM_PRECONDITIONER_INCOMPLETE_CHOLESKY, NUM_MULTIGRID_OPTIONS_INIT, 30}

typedef struct NumIterativeResult {
    bool converged;
    int iterations;
    double relative_residual;
    Str message;
} NumIterativeResult;

void num_iterative_result_free(NumIterativeResult *r);

// The multigrid hierarchy, exposed rather than kept inside the solver.
//
// Worth its own type because almost everything that can be wrong with a
// multigrid method is visible in the hierarchy rather than in the answer:
// coarsening that barely coarsens, a level whose operator is denser than
// the one above it, a V-cycle that is not symmetric and so cannot be used
// with conjugate gradients at all. Each of those is checkable here
// without solving anything.
typedef struct NumAmg NumAmg;

NumAmg *num_amg_new(void);
void num_amg_free(NumAmg *m);
bool num_amg_build(NumAmg *m, const NumCsr *a, const NumMultigridOptions *options, Str *error);
int num_amg_levels(const NumAmg *m);
int num_amg_rows_at_level(const NumAmg *m, int level);
int num_amg_nonzeros_at_level(const NumAmg *m, int level);
// Total non-zeros across every level divided by the finest level's.
// The standard measure of whether a hierarchy is affordable: much
// above two and the cycle costs more than it saves.
double num_amg_operator_complexity(const NumAmg *m);
// One V-cycle: an approximate solve of A z = r.
void num_amg_apply(const NumAmg *m, const double *r, size_t n, NumDoubles *z);

// A * B for two sparse matrices. Exposed because the Galerkin coarse
// operator P^T A P is two of these and a test that wants to check one
// against a dense product needs the same routine the hierarchy used.
void num_multiply(const NumCsr *a, const NumCsr *b, NumCsr *out);

// Preconditioned conjugate gradients, for symmetric positive definite A.
// The workhorse for large structural and thermal problems where a direct
// factorization stops fitting in memory.
// `x` is the initial guess (reset to zeros unless it has Rows() entries) and the answer.
void num_conjugate_gradient(const NumCsr *a, const double *b, size_t bn, NumDoubles *x, const NumIterativeOptions *opt,
                            NumIterativeResult *result);

// Restarted GMRES, for a general (unsymmetric, possibly indefinite) A.
// Present because not every system in the roadmap is symmetric --
// transient problems with convective boundary terms and the tangent
// matrices of contact and friction are not.
void num_gmres(const NumCsr *a, const double *b, size_t bn, NumDoubles *x, const NumIterativeOptions *opt,
               NumIterativeResult *result);

// Builds an IC(0) factor with A's own lower-triangular pattern. Returns
// false (leaving the outputs unspecified) if a non-positive pivot is hit.
// Exposed because a caller solving many systems with the same matrix
// wants to build this once.
bool num_incomplete_cholesky(const NumCsr *a, NumInts *l_start, NumInts *l_index, NumDoubles *l_values);

// Dot product and 2-norm, shared by the solvers and useful to callers
// checking a residual themselves.
double num_dot(const double *a, size_t an, const double *b, size_t bn);
double num_norm2(const double *v, size_t n);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

namespace num {

using Triplet = NumTriplet;

namespace shim_detail {
template <class T>
inline std::vector<T> Take(T *items, size_t len) {
    std::vector<T> v(items, items + len);
    std::free(items);
    return v;
}
inline std::vector<double> Take(NumDoubles &d) { return Take(d.items, d.len); }
inline std::vector<int> Take(NumInts &d) { return Take(d.items, d.len); }
}  // namespace shim_detail

class SparseMatrix {
public:
    SparseMatrix() = default;
    static SparseMatrix FromTriplets(int rows, int cols, const std::vector<Triplet> &triplets) {
        NumCsr c = NUM_CSR_INIT;
        num_csr_from_triplets(rows, cols, triplets.data(), triplets.size(), &c);
        return Adopt(c);
    }
    static SparseMatrix Identity(int n) {
        NumCsr c = NUM_CSR_INIT;
        num_csr_identity(n, &c);
        return Adopt(c);
    }
    int Rows() const { return rows_; }
    int Cols() const { return cols_; }
    int NonZeros() const { return static_cast<int>(values_.size()); }
    bool IsEmpty() const { return rows_ == 0 || cols_ == 0; }
    const std::vector<int> &RowStart() const { return row_start_; }
    const std::vector<int> &ColIndex() const { return col_index_; }
    const std::vector<double> &Values() const { return values_; }
    double At(int row, int col) const {
        const NumCsr v = View();
        return num_csr_at(&v, row, col);
    }
    void Multiply(const std::vector<double> &x, std::vector<double> *y) const {
        const NumCsr v = View();
        NumDoubles out = {nullptr, 0, 0};
        num_csr_multiply(&v, x.data(), x.size(), &out);
        *y = shim_detail::Take(out);
    }
    void MultiplyTransposed(const std::vector<double> &x, std::vector<double> *y) const {
        const NumCsr v = View();
        NumDoubles out = {nullptr, 0, 0};
        num_csr_multiply_transposed(&v, x.data(), x.size(), &out);
        *y = shim_detail::Take(out);
    }
    SparseMatrix Transposed() const { return Op(num_csr_transposed); }
    SparseMatrix TransposedTimesSelf() const { return Op(num_csr_transposed_times_self); }
    bool IsSymmetric(double tol = 1e-12) const {
        const NumCsr v = View();
        return num_csr_is_symmetric(&v, tol);
    }
    SparseMatrix Permuted(const std::vector<int> &perm) const {
        const NumCsr v = View();
        NumCsr c = NUM_CSR_INIT;
        num_csr_permuted(&v, perm.data(), perm.size(), &c);
        return Adopt(c);
    }

    // A C view of this matrix: valid while it lives and is unchanged.
    NumCsr View() const {
        return NumCsr{rows_, cols_, const_cast<int *>(row_start_.empty() ? nullptr : row_start_.data()),
                      const_cast<int *>(col_index_.data()), const_cast<double *>(values_.data()), NonZeros()};
    }
    // Takes a C matrix's arrays (freeing them).
    static SparseMatrix Adopt(NumCsr &c) {
        SparseMatrix m;
        m.rows_ = c.rows;
        m.cols_ = c.cols;
        if (c.row_start) m.row_start_.assign(c.row_start, c.row_start + c.rows + 1);
        m.col_index_.assign(c.col_index, c.col_index + c.nnz);
        m.values_.assign(c.values, c.values + c.nnz);
        num_csr_free(&c);
        return m;
    }

private:
    SparseMatrix Op(void (*fn)(const NumCsr *, NumCsr *)) const {
        const NumCsr v = View();
        NumCsr c = NUM_CSR_INIT;
        fn(&v, &c);
        return Adopt(c);
    }
    int rows_ = 0;
    int cols_ = 0;
    std::vector<int> row_start_;
    std::vector<int> col_index_;
    std::vector<double> values_;
};

enum class Ordering { Natural, ReverseCuthillMcKee, MinimumDegree, ApproximateMinimumDegree };

inline NumOrdering ToC(Ordering o) {
    switch (o) {
        case Ordering::Natural: return NUM_ORDERING_NATURAL;
        case Ordering::ReverseCuthillMcKee: return NUM_ORDERING_REVERSE_CUTHILL_MCKEE;
        case Ordering::MinimumDegree: return NUM_ORDERING_MINIMUM_DEGREE;
        case Ordering::ApproximateMinimumDegree: return NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE;
    }
    return NUM_ORDERING_NATURAL;
}

inline std::vector<int> ComputeOrdering(const SparseMatrix &a, Ordering ordering) {
    const NumCsr v = a.View();
    NumInts p = {nullptr, 0, 0};
    num_compute_ordering(&v, ToC(ordering), &p);
    return shim_detail::Take(p);
}
inline std::vector<int> InvertPermutation(const std::vector<int> &perm) {
    NumInts p = {nullptr, 0, 0};
    num_invert_permutation(perm.data(), perm.size(), &p);
    return shim_detail::Take(p);
}

class SparseLDLT {
public:
    SparseLDLT() : f_(num_ldlt_new()) {}
    ~SparseLDLT() { num_ldlt_free(f_); }
    SparseLDLT(const SparseLDLT &) = delete;
    SparseLDLT &operator=(const SparseLDLT &) = delete;
    SparseLDLT(SparseLDLT &&o) noexcept : f_(o.f_), error_(std::move(o.error_)), d_(std::move(o.d_)) { o.f_ = num_ldlt_new(); }
    SparseLDLT &operator=(SparseLDLT &&o) noexcept {
        std::swap(f_, o.f_);
        std::swap(error_, o.error_);
        std::swap(d_, o.d_);
        return *this;
    }
    bool Factorize(const SparseMatrix &a, Ordering ordering = Ordering::ApproximateMinimumDegree,
                   double singular_tolerance = 1e-13) {
        const NumCsr v = a.View();
        const bool ok = num_ldlt_factorize(f_, &v, ToC(ordering), singular_tolerance);
        Sync();
        return ok;
    }
    bool Solve(const std::vector<double> &b, std::vector<double> *x) const {
        NumDoubles out = {nullptr, 0, 0};
        const bool ok = num_ldlt_solve(f_, b.data(), b.size(), &out);
        if (ok) *x = shim_detail::Take(out);
        else std::free(out.items);
        return ok;
    }
    bool IsFactorized() const { return num_ldlt_is_factorized(f_); }
    const std::string &Error() const { return error_; }
    int FactorNonZeros() const { return num_ldlt_factor_nonzeros(f_); }
    int NegativeEigenvalueCount() const { return num_ldlt_negative_eigenvalue_count(f_); }
    const std::vector<double> &Diagonal() const { return d_; }
    bool SpillTo(const std::string &path, std::string *error) {
        Str e = STR_INIT;
        const bool ok = num_ldlt_spill_to(f_, path.c_str(), &e);
        *error = mepc::take_std(e);
        return ok;
    }
    bool Reload(std::string *error) {
        Str e = STR_INIT;
        const bool ok = num_ldlt_reload(f_, &e);
        *error = mepc::take_std(e);
        return ok;
    }
    bool IsSpilled() const { return num_ldlt_is_spilled(f_); }
    long long BytesInMemory() const { return num_ldlt_bytes_in_memory(f_); }
    const NumLdlt *c() const { return f_; }

private:
    void Sync() {
        error_ = mepc::to_std(num_ldlt_error(f_));
        size_t n = 0;
        const double *d = num_ldlt_diagonal(f_, &n);
        d_.assign(d, d + n);
    }
    NumLdlt *f_;
    std::string error_;
    std::vector<double> d_;
};

enum class Preconditioner { None, Jacobi, IncompleteCholesky, AlgebraicMultigrid };

struct MultigridOptions {
    double strength_threshold = 0.25;
    int coarse_limit = 300;
    int max_levels = 25;
    int smoothing_sweeps = 2;
    double damping = 0.0;
    std::vector<std::vector<double>> near_null_space;
    int block_size = 1;
};

struct IterativeOptions {
    int max_iterations = 1000;
    double tolerance = 1e-10;
    Preconditioner preconditioner = Preconditioner::IncompleteCholesky;
    MultigridOptions multigrid;
    int restart = 30;
};

struct IterativeResult {
    bool converged = false;
    int iterations = 0;
    double relative_residual = 0.0;
    std::string message;
};

namespace shim_detail {
// C options over the C++ ones; `views` holds the near-null-space views.
inline NumMultigridOptions ToC(const MultigridOptions &o, std::vector<NumVecView> *views) {
    views->clear();
    for (const std::vector<double> &v : o.near_null_space) views->push_back(NumVecView{v.data(), v.size()});
    return NumMultigridOptions{o.strength_threshold, o.coarse_limit, o.max_levels, o.smoothing_sweeps, o.damping,
                               views->data(), views->size(), o.block_size};
}
inline NumPreconditioner ToC(Preconditioner p) {
    switch (p) {
        case Preconditioner::None: return NUM_PRECONDITIONER_NONE;
        case Preconditioner::Jacobi: return NUM_PRECONDITIONER_JACOBI;
        case Preconditioner::IncompleteCholesky: return NUM_PRECONDITIONER_INCOMPLETE_CHOLESKY;
        case Preconditioner::AlgebraicMultigrid: return NUM_PRECONDITIONER_ALGEBRAIC_MULTIGRID;
    }
    return NUM_PRECONDITIONER_NONE;
}
using Solver = void (*)(const NumCsr *, const double *, size_t, NumDoubles *, const NumIterativeOptions *,
                        NumIterativeResult *);
inline IterativeResult Run(Solver solver, const SparseMatrix &a, const std::vector<double> &b, std::vector<double> *x,
                           const IterativeOptions &opt) {
    std::vector<NumVecView> views;
    const NumIterativeOptions o = {opt.max_iterations, opt.tolerance, ToC(opt.preconditioner), ToC(opt.multigrid, &views),
                                   opt.restart};
    const NumCsr v = a.View();
    NumDoubles cx = {nullptr, 0, 0};
    cx.items = static_cast<double *>(std::malloc((x->empty() ? 1 : x->size()) * sizeof(double)));
    cx.cap = x->empty() ? 1 : x->size();
    cx.len = x->size();
    for (size_t i = 0; i < x->size(); i++) cx.items[i] = (*x)[i];
    NumIterativeResult r = {false, 0, 0.0, STR_INIT};
    solver(&v, b.data(), b.size(), &cx, &o, &r);
    *x = Take(cx);
    IterativeResult out{r.converged, r.iterations, r.relative_residual, mepc::to_std(r.message)};
    num_iterative_result_free(&r);
    return out;
}
}  // namespace shim_detail

class AlgebraicMultigridPreconditioner {
public:
    AlgebraicMultigridPreconditioner() : m_(num_amg_new()) {}
    ~AlgebraicMultigridPreconditioner() { num_amg_free(m_); }
    AlgebraicMultigridPreconditioner(const AlgebraicMultigridPreconditioner &) = delete;
    AlgebraicMultigridPreconditioner &operator=(const AlgebraicMultigridPreconditioner &) = delete;
    bool Build(const SparseMatrix &a, const MultigridOptions &options, std::string *error) {
        std::vector<NumVecView> views;
        const NumMultigridOptions o = shim_detail::ToC(options, &views);
        const NumCsr v = a.View();
        Str e = STR_INIT;
        const bool ok = num_amg_build(m_, &v, &o, &e);
        *error = mepc::take_std(e);
        return ok;
    }
    int Levels() const { return num_amg_levels(m_); }
    int RowsAtLevel(int level) const { return num_amg_rows_at_level(m_, level); }
    int NonZerosAtLevel(int level) const { return num_amg_nonzeros_at_level(m_, level); }
    double OperatorComplexity() const { return num_amg_operator_complexity(m_); }
    void Apply(const std::vector<double> &r, std::vector<double> *z) const {
        NumDoubles out = {nullptr, 0, 0};
        num_amg_apply(m_, r.data(), r.size(), &out);
        *z = shim_detail::Take(out);
    }

private:
    NumAmg *m_;
};

inline SparseMatrix Multiply(const SparseMatrix &a, const SparseMatrix &b) {
    const NumCsr va = a.View(), vb = b.View();
    NumCsr c = NUM_CSR_INIT;
    num_multiply(&va, &vb, &c);
    return SparseMatrix::Adopt(c);
}

inline IterativeResult ConjugateGradient(const SparseMatrix &a, const std::vector<double> &b, std::vector<double> *x,
                                         const IterativeOptions &opt = {}) {
    return shim_detail::Run(num_conjugate_gradient, a, b, x, opt);
}
inline IterativeResult Gmres(const SparseMatrix &a, const std::vector<double> &b, std::vector<double> *x,
                             const IterativeOptions &opt = {}) {
    return shim_detail::Run(num_gmres, a, b, x, opt);
}

inline bool IncompleteCholesky(const SparseMatrix &a, std::vector<int> *l_start, std::vector<int> *l_index,
                               std::vector<double> *l_values) {
    const NumCsr v = a.View();
    NumInts s = {nullptr, 0, 0}, i = {nullptr, 0, 0};
    NumDoubles d = {nullptr, 0, 0};
    const bool ok = num_incomplete_cholesky(&v, &s, &i, &d);
    *l_start = shim_detail::Take(s);
    *l_index = shim_detail::Take(i);
    *l_values = shim_detail::Take(d);
    return ok;
}

inline double Dot(const std::vector<double> &a, const std::vector<double> &b) {
    return num_dot(a.data(), a.size(), b.data(), b.size());
}
inline double Norm2(const std::vector<double> &v) { return num_norm2(v.data(), v.size()); }

}  // namespace num
#endif

#endif  // MEP_NUM_SPARSE_H
