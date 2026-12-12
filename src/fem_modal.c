#include "fem_modal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

#define TWO_PI 6.28318530717958647692

static double dmax(double a, double b) { return (a < b) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }
static int imin(int a, int b) { return (b < a) ? b : a; }

typedef struct Triplets {
    NumTriplet *items;
    size_t len, cap;
} Triplets;

static void push_triplet(Triplets *t, int row, int col, double value) {
    const NumTriplet x = {row, col, value};
    array_push(t, x);
}

// Eigenvalues and vectors of a small dense symmetric matrix, by cyclic
// Jacobi rotations. Written here rather than reached for because the
// projected problem is a few dozen unknowns at most, and a routine whose
// whole content is "rotate until the off-diagonal is gone" has nowhere
// for a subtle error to hide. `a` (n x n) is overwritten; `values` and
// `vectors` are replaced.
static void symmetric_eigen(double *a, int n, CadDoubles *values, CadDoubles *vectors) {
    array_clear(vectors);
    array_resize(vectors, (size_t)(n * n));
    for (int i = 0; i < n; ++i) vectors->items[i * n + i] = 1.0;
    double *v = vectors->items;
    for (int sweep = 0; sweep < 100; ++sweep) {
        double off = 0.0;
        for (int i = 0; i < n; ++i) {
            for (int j = i + 1; j < n; ++j) off += a[i * n + j] * a[i * n + j];
        }
        if (off < 1e-30) break;
        for (int p = 0; p < n; ++p) {
            for (int q = p + 1; q < n; ++q) {
                const double apq = a[p * n + q];
                if (fabs(apq) < 1e-300) continue;
                const double theta = (a[q * n + q] - a[p * n + p]) / (2.0 * apq);
                const double t = (theta >= 0.0 ? 1.0 : -1.0) / (fabs(theta) + sqrt(theta * theta + 1.0));
                const double c = 1.0 / sqrt(t * t + 1.0);
                const double s = t * c;
                for (int k = 0; k < n; ++k) {
                    const double akp = a[k * n + p];
                    const double akq = a[k * n + q];
                    a[k * n + p] = c * akp - s * akq;
                    a[k * n + q] = s * akp + c * akq;
                }
                for (int k = 0; k < n; ++k) {
                    const double apk = a[p * n + k];
                    const double aqk = a[q * n + k];
                    a[p * n + k] = c * apk - s * aqk;
                    a[q * n + k] = s * apk + c * aqk;
                }
                for (int k = 0; k < n; ++k) {
                    const double vkp = v[k * n + p];
                    const double vkq = v[k * n + q];
                    v[k * n + p] = c * vkp - s * vkq;
                    v[k * n + q] = s * vkp + c * vkq;
                }
            }
        }
    }
    array_clear(values);
    array_resize(values, (size_t)n);
    for (int i = 0; i < n; ++i) values->items[i] = a[i * n + i];
}

static double dot(const double *a, size_t an, const double *b, size_t bn) {
    double sum = 0.0;
    for (size_t i = 0; i < an && i < bn; ++i) sum += a[i] * b[i];
    return sum;
}

static int ascending(const void *x, const void *y, void *ctx) {
    const double *values = ctx;
    const double a = values[*(const int *)x], b = values[*(const int *)y];
    return a < b ? -1 : (b < a ? 1 : 0);
}

static int larger_magnitude(const void *x, const void *y, void *ctx) {
    const double *values = ctx;
    const double a = fabs(values[*(const int *)x]), b = fabs(values[*(const int *)y]);
    return a > b ? -1 : (b > a ? 1 : 0);
}

void fem_mode_shapes_free(FemModeShapes *s) {
    for (size_t i = 0; i < s->len; ++i) array_free(&s->items[i]);
    array_free(s);
}

void fem_modal_result_init(FemModalResult *r) {
    memset(r, 0, sizeof *r);
    r->sturm_agrees = true;
}

void fem_modal_result_free(FemModalResult *r) {
    str_free(&r->error);
    strlist_free(&r->warnings);
    array_free(&r->eigenvalue);
    array_free(&r->frequency);
    fem_mode_shapes_free(&r->shape);
    fem_modal_result_init(r);
}

void fem_buckling_result_init(FemBucklingResult *r) {
    memset(r, 0, sizeof *r);
    fem_static_result_init(&r->statics);
}

void fem_buckling_result_free(FemBucklingResult *r) {
    str_free(&r->error);
    strlist_free(&r->warnings);
    array_free(&r->factor);
    fem_mode_shapes_free(&r->shape);
    fem_static_result_free(&r->statics);
    fem_buckling_result_init(r);
}

// The triplets of a pattern-shaped value array, zeros left out, as one
// `dofs` x `dofs` matrix replacing `*out`.
static void pattern_matrix(const FemSparsityPattern *pattern, const double *values, NumCsr *out) {
    const int dofs = pattern->dofs;
    Triplets triplets = {NULL, 0, 0};
    array_reserve(&triplets, pattern->col_index.len + 1);
    for (int row = 0; row < dofs; ++row) {
        for (int at = pattern->row_start.items[row]; at < pattern->row_start.items[row + 1]; ++at) {
            if (values[at] == 0.0) continue;
            push_triplet(&triplets, row, pattern->col_index.items[at], values[at]);
        }
    }
    num_csr_free(out);
    num_csr_from_triplets(dofs, dofs, triplets.items, triplets.len, out);
    array_free(&triplets);
}

bool fem_assemble_mass(const FemAnalysisModel *model, const FemSparsityPattern *pattern, bool lumped, NumCsr *out,
                       Str *error) {
    str_clear(error);
    double *values = calloc(pattern->col_index.len + 1, sizeof *values);
    FemQuadraturePoints rule = {NULL, 0, 0};
    CadDoubles n = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    CadDoubles dn_xyz = {NULL, 0, 0};
    CadVec3s corner = {NULL, 0, 0};
    bool ok = false;
    for (size_t e = 0; e < model->elements.len; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        if (element->material < 0 || element->material >= (int)model->materials.len) {
            str_set(error, sv_from_cstr("an element names a material the model does not have"));
            goto done;
        }
        const double density = model->materials.items[element->material].density;
        array_clear(&corner);
        for (size_t k = 0; k < element->nodes.len; ++k) array_push(&corner, model->nodes.items[element->nodes.items[k]]);
        // A degree above the stiffness's rule: N N^T is twice the shape
        // functions' order where B^T D B is twice their derivatives'.
        if (!fem_quadrature(element->shape, fem_element_node_count(element->shape) > 8 ? 4 : 3, &rule, error)) {
            goto done;
        }
        const int count = (int)element->nodes.len;
        for (size_t q = 0; q < rule.len; ++q) {
            const FemQuadraturePoint *point = &rule.items[q];
            fem_shape_functions(element->shape, point->at, &n, &dn);
            const double determinant = fem_element_jacobian(element->shape, corner.items, dn.items, &dn_xyz);
            if (!(determinant > 0.0)) {
                str_set(error, sv_from_cstr("an element is turned inside out where the mass was integrated"));
                goto done;
            }
            const double weight = determinant * point->weight * density;
            for (int a = 0; a < count; ++a) {
                for (int b = 0; b < count; ++b) {
                    // LUMPED BY ROW SUM, which for these elements is the
                    // same as the usual scaling and is exact in one
                    // respect that matters: the total mass is preserved,
                    // because summing every row of the consistent matrix
                    // and putting it on the diagonal moves mass around
                    // without creating or destroying any.
                    const double value = n.items[a] * n.items[b] * weight;
                    const int target = lumped ? a : b;
                    for (int axis = 0; axis < 3; ++axis) {
                        const int row = element->nodes.items[a] * 3 + axis;
                        const int column = element->nodes.items[target] * 3 + axis;
                        const int at = fem_sparsity_pattern_find(pattern, row, column);
                        if (at < 0) {
                            str_set(error, sv_from_cstr("the sparsity pattern has no entry the mass matrix needs"));
                            goto done;
                        }
                        values[at] += value;
                    }
                }
            }
        }
    }
    pattern_matrix(pattern, values, out);
    ok = true;
done:
    free(values);
    array_free(&rule);
    array_free(&n);
    array_free(&dn);
    array_free(&dn_xyz);
    array_free(&corner);
    return ok;
}

// K and M reduced onto the free degrees of freedom, which is what the
// eigenproblem is posed on: a prescribed degree of freedom does not
// vibrate. Zeroed is empty; reduced_free releases it.
typedef struct Reduced {
    bool ok;
    Str error;
    NumCsr stiffness;
    NumCsr mass;
    FemInts dof_of_row;
    int size;
} Reduced;

static void reduced_free(Reduced *r) {
    str_free(&r->error);
    num_csr_free(&r->stiffness);
    num_csr_free(&r->mass);
    array_free(&r->dof_of_row);
}

static void reduce(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                   bool lumped, Reduced *out) {
    memset(out, 0, sizeof *out);
    FemSystem system;
    memset(&system, 0, sizeof system);
    FemSparsityPattern pattern = {0, {NULL, 0, 0}, {NULL, 0, 0}};
    NumCsr mass = NUM_CSR_INIT;
    int *row_of = NULL;
    Triplets triplets = {NULL, 0, 0};
    const FemAssemblyOptions assembly = FEM_ASSEMBLY_OPTIONS_INIT;
    if (!fem_build_system(model, constraints, count, &assembly, &system, &out->error)) goto done;
    if (system.multipliers > 0) {
        str_set(&out->error, sv_from_cstr("multi-point constraints in a modal analysis need the mass matrix projected "
                                          "onto the constraint's null space, which is not written; use elimination or "
                                          "a penalty for now"));
        goto done;
    }
    if (!fem_sparsity_pattern_build(&pattern, model, &out->error)) goto done;
    if (!fem_assemble_mass(model, &pattern, lumped, &mass, &out->error)) goto done;

    for (size_t i = 0; i < system.dof_of_row.len; ++i) array_push(&out->dof_of_row, system.dof_of_row.items[i]);
    out->size = (int)system.dof_of_row.len;
    row_of = malloc(((size_t)pattern.dofs + 1) * sizeof *row_of);
    for (int i = 0; i < pattern.dofs; ++i) row_of[i] = -1;
    for (int i = 0; i < out->size; ++i) row_of[system.dof_of_row.items[i]] = i;
    for (int row = 0; row < mass.rows; ++row) {
        const int reduced_row = row_of[row];
        if (reduced_row < 0) continue;
        for (int at = mass.row_start[row]; at < mass.row_start[row + 1]; ++at) {
            const int reduced_column = row_of[mass.col_index[at]];
            if (reduced_column < 0) continue;
            push_triplet(&triplets, reduced_row, reduced_column, mass.values[at]);
        }
    }
    num_csr_from_triplets(out->size, out->size, triplets.items, triplets.len, &out->mass);
    out->stiffness = system.matrix;
    system.matrix = (NumCsr)NUM_CSR_INIT;
    out->ok = true;
done:
    fem_system_free(&system);
    fem_sparsity_pattern_free(&pattern);
    num_csr_free(&mass);
    free(row_of);
    array_free(&triplets);
}

// K - sigma*M over the reduced rows, replacing `*out`.
static void shifted_matrix(const Reduced *reduced, double sigma, NumCsr *out) {
    Triplets triplets = {NULL, 0, 0};
    for (int row = 0; row < reduced->size; ++row) {
        for (int at = reduced->stiffness.row_start[row]; at < reduced->stiffness.row_start[row + 1]; ++at) {
            push_triplet(&triplets, row, reduced->stiffness.col_index[at], reduced->stiffness.values[at]);
        }
        for (int at = reduced->mass.row_start[row]; at < reduced->mass.row_start[row + 1]; ++at) {
            push_triplet(&triplets, row, reduced->mass.col_index[at], -sigma * reduced->mass.values[at]);
        }
    }
    num_csr_free(out);
    num_csr_from_triplets(reduced->size, reduced->size, triplets.items, triplets.len, out);
    array_free(&triplets);
}

bool fem_count_modes_below(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                           double frequency, bool lumped_mass, int *out, Str *error) {
    *out = 0;
    Reduced reduced;
    reduce(model, constraints, count, lumped_mass, &reduced);
    if (!reduced.ok) {
        str_set(error, str_view(&reduced.error));
        reduced_free(&reduced);
        return false;
    }
    const double sigma = (TWO_PI * frequency) * (TWO_PI * frequency);
    NumCsr shifted = NUM_CSR_INIT;
    shifted_matrix(&reduced, sigma, &shifted);
    NumLdlt *factor = num_ldlt_new();
    bool ok = false;
    // A loose singularity tolerance: the shifted matrix is *meant* to be
    // indefinite, and a pivot near zero means an eigenvalue near the
    // shift, which is information rather than failure.
    if (!num_ldlt_factorize(factor, &shifted, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 1e-300)) {
        str_set(error, num_ldlt_error(factor));
    } else {
        // SYLVESTER'S LAW OF INERTIA: the number of negative pivots of
        // `K - sigma M` is the number of eigenvalues below sigma, whatever
        // ordering the factorization used and whatever the pivots
        // themselves are. That is what makes this an independent check
        // rather than a restatement of the iteration.
        *out = num_ldlt_negative_eigenvalue_count(factor);
        ok = true;
    }
    num_ldlt_free(factor);
    num_csr_free(&shifted);
    reduced_free(&reduced);
    return ok;
}

// A block of `block` vectors of `size` each, contiguous, row j at j*size.
static double *new_block(int block, int size) { return calloc((size_t)block * (size_t)size + 1, sizeof(double)); }

static void fill_start(double *basis, int block, int size) {
    for (int j = 0; j < block; ++j) {
        for (int i = 0; i < size; ++i) {
            // Deterministic and not an eigenvector of anything: a starting
            // block that happened to be M-orthogonal to a mode would miss
            // it entirely, which is the silent failure this part is about.
            basis[j * size + i] = sin(1.0 + (double)i * 0.7 + (double)j * 1.3);
        }
    }
}

// Orthonormalises the block in the inner product `metric` gives, by
// modified Gram-Schmidt run twice; a vector that collapses is replaced by
// a fresh deterministic one.
static void orthonormalise(double *basis, int block, int size, const NumCsr *metric, NumDoubles *scratch) {
    for (int j = 0; j < block; ++j) {
        double *bj = &basis[j * size];
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i < j; ++i) {
                const double *bi = &basis[i * size];
                num_csr_multiply(metric, bi, (size_t)size, scratch);
                const double overlap = dot(bj, (size_t)size, scratch->items, scratch->len);
                for (int k = 0; k < size; ++k) bj[k] -= overlap * bi[k];
            }
        }
        num_csr_multiply(metric, bj, (size_t)size, scratch);
        const double inner = dot(bj, (size_t)size, scratch->items, scratch->len);
        const double norm = sqrt((inner < 0.0) ? 0.0 : inner);
        if (!(norm > 0.0)) {
            for (int k = 0; k < size; ++k) bj[k] = sin(2.0 + (double)(k * (j + 3)));
            continue;
        }
        for (int k = 0; k < size; ++k) bj[k] /= norm;
    }
}

// rotated[j] = sum_i vectors[i][order[j]] * basis[i], zero weights skipped.
static void rotate(const double *basis, int block, int size, const CadDoubles *vectors, const int *order,
                   double *rotated) {
    for (int k = 0; k < block * size; ++k) rotated[k] = 0.0;
    for (int j = 0; j < block; ++j) {
        const int from = order[j];
        for (int i = 0; i < block; ++i) {
            const double weight = vectors->items[i * block + from];
            if (weight == 0.0) continue;
            for (int k = 0; k < size; ++k) rotated[j * size + k] += weight * basis[i * size + k];
        }
    }
}

static void shape_of(const FemAnalysisModel *model, const int *dof_of_row, int size, const double *vector,
                     FemModeShapes *shapes) {
    CadVec3s shape = {NULL, 0, 0};
    array_resize(&shape, model->nodes.len);
    for (int i = 0; i < size; ++i) {
        const int dof = dof_of_row[i];
        if (dof < 0) continue;
        const int node = dof / 3;
        const int axis = dof % 3;
        double *component[3] = {&shape.items[node].x, &shape.items[node].y, &shape.items[node].z};
        *component[axis] = vector[i];
    }
    array_push(shapes, shape);
}

static double rigid_value(const FemAnalysisModel *model, int mode, int dof) {
    const CadVec3 p = model->nodes.items[dof / 3];
    const int axis = dof % 3;
    double motion[3] = {0.0, 0.0, 0.0};
    if (mode < 3) {
        motion[mode] = 1.0;
    } else if (mode == 3) {
        motion[1] = -p.z;
        motion[2] = p.y;
    } else if (mode == 4) {
        motion[0] = p.z;
        motion[2] = -p.x;
    } else {
        motion[0] = -p.y;
        motion[1] = p.x;
    }
    return motion[axis];
}

bool fem_solve_modal(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                     const FemModalOptions *options, FemModalResult *out) {
    fem_modal_result_free(out);
    if (options->method == FEM_MODAL_LANCZOS) {
        // SAID RATHER THAN SILENTLY SUBSTITUTED. An option that is
        // accepted and ignored is worse than one that is refused: a caller
        // who asked for Lanczos because subspace iteration was too slow
        // would get subspace iteration and the same run time, and conclude
        // the method makes no difference.
        str_set(&out->error, sv_from_cstr("Lanczos is not written yet; subspace iteration is what this solves with, "
                                          "and asking for the other one gets this message rather than the same answer "
                                          "under a different name"));
        return false;
    }
    Reduced reduced;
    reduce(model, constraints, count, options->lumped_mass, &reduced);
    if (!reduced.ok) {
        str_set(&out->error, str_view(&reduced.error));
        reduced_free(&reduced);
        return false;
    }
    const int size = reduced.size;
    const int wanted = imax(1, imin(options->modes, size));

    // A SHIFT BELOW THE LOWEST MODE, NOT AT ZERO, when the model is free.
    // An unrestrained structure has six zero eigenvalues, so `K` is
    // singular and `K - 0*M` cannot be factored; shifting a little below
    // zero makes it definite and leaves the rigid modes where they are,
    // at an eigenvalue the solver then reports as zero.
    double sigma = (TWO_PI * options->around_frequency) * (TWO_PI * options->around_frequency);
    double trace_k = 0.0;
    double trace_m = 0.0;
    for (int i = 0; i < size; ++i) {
        trace_k += num_csr_at(&reduced.stiffness, i, i);
        trace_m += num_csr_at(&reduced.mass, i, i);
    }
    const double typical = trace_m > 0.0 ? trace_k / trace_m : 1.0;
    if (options->around_frequency == 0.0) sigma = -typical * 1e-6;

    NumCsr shifted = NUM_CSR_INIT;
    shifted_matrix(&reduced, sigma, &shifted);
    NumLdlt *factor = num_ldlt_new();
    const int block = imin(size, imax(wanted + 4, wanted * 2));
    double *basis = NULL;
    double *rotated = NULL;
    double *small_k = NULL;
    double *previous = NULL;
    int *order = NULL;
    NumDoubles rhs = {NULL, 0, 0};
    NumDoubles next = {NULL, 0, 0};
    NumDoubles scratch = {NULL, 0, 0};
    CadDoubles values = {NULL, 0, 0};
    CadDoubles vectors = {NULL, 0, 0};
    bool ok = false;
    if (!num_ldlt_factorize(factor, &shifted, options->ordering, 1e-300)) {
        str_set(&out->error, num_ldlt_error(factor));
        goto done;
    }

    // The subspace: a few more vectors than modes wanted, which is what
    // makes the wanted ones converge rather than the whole block crawl.
    basis = new_block(block, size);
    rotated = new_block(block, size);
    small_k = calloc((size_t)(block * block) + 1, sizeof *small_k);
    previous = calloc((size_t)block + 1, sizeof *previous);
    order = calloc((size_t)block + 1, sizeof *order);
    fill_start(basis, block, size);

    for (int iteration = 0; iteration < imax(1, options->max_iterations); ++iteration) {
        out->iterations = iteration + 1;
        for (int j = 0; j < block; ++j) {
            // (K - sigma M)^-1 M x.
            num_csr_multiply(&reduced.mass, &basis[j * size], (size_t)size, &rhs);
            if (!num_ldlt_solve(factor, rhs.items, rhs.len, &next)) {
                str_set(&out->error, sv_from_cstr("the shifted factorization would not solve"));
                goto done;
            }
            memcpy(&basis[j * size], next.items, (size_t)size * sizeof(double));
        }
        // M-orthonormalise, by modified Gram-Schmidt in the M inner
        // product -- which is the one the eigenproblem is posed in, and
        // using the Euclidean one instead is a classic way to get modes
        // that are nearly right and not orthogonal.
        orthonormalise(basis, block, size, &reduced.mass, &scratch);

        // The projected problem: K restricted to the subspace. (HEAD also
        // projected M, and never read it: M is the identity after
        // orthonormalising, up to round-off, so the projected problem is a
        // plain symmetric one.)
        for (int j = 0; j < block; ++j) {
            num_csr_multiply(&reduced.stiffness, &basis[j * size], (size_t)size, &scratch);
            for (int i = 0; i < block; ++i) {
                small_k[i * block + j] = dot(&basis[i * size], (size_t)size, scratch.items, scratch.len);
            }
        }
        symmetric_eigen(small_k, block, &values, &vectors);
        for (int i = 0; i < block; ++i) order[i] = i;
        sort_like_std(order, (size_t)block, sizeof *order, ascending, values.items);

        rotate(basis, block, size, &vectors, order, rotated);
        double *swap = basis;
        basis = rotated;
        rotated = swap;

        double worst = 0.0;
        for (int j = 0; j < wanted; ++j) {
            const double value = values.items[order[j]];
            const double reference = dmax(fabs(value), typical * 1e-12);
            worst = dmax(worst, fabs(value - previous[j]) / reference);
            previous[j] = value;
        }
        if (iteration > 0 && worst < options->tolerance) break;
    }

    for (int j = 0; j < wanted; ++j) {
        // (The unsorted eigenvalue, as HEAD read it.)
        const double value = dmax(0.0, values.items[j] == 0.0 ? 0.0 : values.items[j]);
        array_push(&out->eigenvalue, value);
        array_push(&out->frequency, sqrt(dmax(0.0, value)) / TWO_PI);
        shape_of(model, reduced.dof_of_row.items, size, &basis[j * size], &out->shape);
    }
    // A rigid-body mode is one that *is* a rigid-body motion, and the way
    // to find out is to ask whether it lies in the span of the six.
    //
    // THE OBVIOUS TEST IS A THRESHOLD ON THE FREQUENCY AND IT IS WRONG
    // FOR THIN STRUCTURES. What stood here compared each eigenvalue
    // against `trace(K)/trace(M)`, called that scale-free, and it is not:
    // that ratio is an average dominated by the *stiffest* degrees of
    // freedom, and a thin part has a stiffness range of many orders. A
    // cantilevered strip 10 m long and 0.1 m thick reported its first
    // out-of-plane bending mode -- a perfectly genuine 1.2 Hz mode -- as
    // a rigid-body motion, because the through-thickness stiffness that
    // sets the average is enormous next to the bending stiffness that
    // sets the answer. Telling someone their model is unrestrained when
    // it is merely flexible is a bad way to be wrong: the natural next
    // step is to add constraints that do not belong.
    //
    // A rigid-body motion is a geometric object, not a small number. The
    // six of them are written down exactly by `fem_rigid_body_modes`, and
    // a mode is one of them exactly when it lies in their span --
    // measured in the mass metric, which is the one the modes are
    // orthonormal in. For a properly restrained model none of the six is
    // admissible, so every projection is near zero and the count is zero,
    // which is the right answer arrived at for the right reason.
    {
        // The six rigid-body motions, written out at each node: three
        // translations and three rotations about the origin. Built here
        // rather than reached for, because they depend on nothing but the
        // node positions.
        const int node_count = fem_analysis_model_node_count(model);
        double *basis_rigid = new_block(6, size);
        int kept = 0;
        double *direction = calloc((size_t)size + 1, sizeof *direction);
        // Which degrees of freedom the constraints removed, so that a
        // rigid motion they forbid can be discarded rather than clipped.
        bool *free_dof = calloc((size_t)(node_count * 3) + 1, sizeof *free_dof);
        for (int i = 0; i < size; ++i) {
            const int dof = reduced.dof_of_row.items[i];
            if (dof >= 0) free_dof[dof] = true;
        }
        for (int mode = 0; mode < 6; ++mode) {
            // A RIGID MOTION A CONSTRAINT FORBIDS IS NOT ADMISSIBLE AT
            // ALL, and must be dropped rather than clipped to the free
            // degrees of freedom. Zeroing its constrained components
            // leaves a vector that is no longer a rigid motion -- a
            // translation cut off at a symmetry plane is a shear -- and
            // counting projections onto *that* reported rigid-body modes
            // for a cylinder sector that has none.
            double scale = 0.0;
            double blocked = 0.0;
            for (int dof = 0; dof < node_count * 3; ++dof) {
                const double value = fabs(rigid_value(model, mode, dof));
                scale = dmax(scale, value);
                if (!free_dof[dof]) blocked = dmax(blocked, value);
            }
            if (blocked > dmax(scale, 1.0) * 1e-9) continue;
            for (int i = 0; i < size; ++i) {
                const int dof = reduced.dof_of_row.items[i];
                direction[i] = dof < 0 ? 0.0 : rigid_value(model, mode, dof);
            }
            // Mass-orthonormalised against the ones already kept, and
            // dropped if the constraints have removed it -- a model held
            // on a face has none of the six left, one held at a point
            // still has three rotations.
            for (int r = 0; r < kept; ++r) {
                const double *already = &basis_rigid[r * size];
                num_csr_multiply(&reduced.mass, already, (size_t)size, &scratch);
                double overlap = 0.0;
                for (int i = 0; i < size; ++i) overlap += direction[i] * scratch.items[i];
                for (int i = 0; i < size; ++i) direction[i] -= overlap * already[i];
            }
            num_csr_multiply(&reduced.mass, direction, (size_t)size, &scratch);
            double norm = 0.0;
            for (int i = 0; i < size; ++i) norm += direction[i] * scratch.items[i];
            if (!(norm > 1e-30)) continue;
            const double normalise = 1.0 / sqrt(norm);
            for (int i = 0; i < size; ++i) direction[i] *= normalise;
            memcpy(&basis_rigid[kept * size], direction, (size_t)size * sizeof(double));
            ++kept;
        }
        for (int j = 0; j < wanted; ++j) {
            const double *bj = &basis[j * size];
            double inside = 0.0;
            for (int r = 0; r < kept; ++r) {
                num_csr_multiply(&reduced.mass, &basis_rigid[r * size], (size_t)size, &scratch);
                double overlap = 0.0;
                for (int i = 0; i < size; ++i) overlap += bj[i] * scratch.items[i];
                inside += overlap * overlap;
            }
            num_csr_multiply(&reduced.mass, bj, (size_t)size, &scratch);
            double total = 0.0;
            for (int i = 0; i < size; ++i) total += bj[i] * scratch.items[i];
            if (total > 0.0 && inside / total > 0.99) ++out->rigid_body_modes;
        }
        free(basis_rigid);
        free(direction);
        free(free_dof);
    }

    if (options->sturm_check && out->eigenvalue.len != 0) {
        // Counted a little above the highest mode found, so that a mode
        // exactly at the boundary is not the thing being asked about.
        const double highest = array_last(&out->frequency) * 1.0001 + 1e-9;
        Str error = {NULL, 0, 0};
        if (!fem_count_modes_below(model, constraints, count, highest, options->lumped_mass, &out->modes_below,
                                   &error)) {
            Str warning = str_from_cstr("the Sturm check could not be made: ");
            str_append(&warning, str_view(&error));
            strlist_push(&out->warnings, str_view(&warning));
            str_free(&warning);
        } else {
            out->sturm_agrees = out->modes_below == (int)out->frequency.len;
            if (!out->sturm_agrees) {
                Str warning = str_printf(
                    "the factorization finds %d modes below the highest one returned and %zu were returned; a mode "
                    "has been missed, which for close or repeated frequencies is what an iterative eigensolver does "
                    "silently",
                    out->modes_below, out->frequency.len);
                strlist_push(&out->warnings, str_view(&warning));
                str_free(&warning);
            }
        }
        str_free(&error);
    }
    out->ok = true;
    ok = true;
done:
    num_ldlt_free(factor);
    num_csr_free(&shifted);
    reduced_free(&reduced);
    free(basis);
    free(rotated);
    free(small_k);
    free(previous);
    free(order);
    array_free(&rhs);
    array_free(&next);
    array_free(&scratch);
    array_free(&values);
    array_free(&vectors);
    return ok;
}

bool fem_assemble_stress_stiffness(const FemAnalysisModel *model, const CadVec3 *displacement, size_t count,
                                   const FemSparsityPattern *pattern, NumCsr *out, Str *error) {
    str_clear(error);
    const int node_count = fem_analysis_model_node_count(model);
    if ((int)count != node_count) {
        str_set(error, sv_from_cstr("the static solution does not cover the model's nodes"));
        return false;
    }
    double *full = calloc((size_t)(node_count * 3) + 1, sizeof *full);
    for (int node = 0; node < node_count; ++node) {
        full[node * 3 + 0] = displacement[node].x;
        full[node * 3 + 1] = displacement[node].y;
        full[node * 3 + 2] = displacement[node].z;
    }
    double *values = calloc(pattern->col_index.len + 1, sizeof *values);
    FemQuadraturePoints rule = {NULL, 0, 0};
    CadDoubles n = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    CadDoubles dn_xyz = {NULL, 0, 0};
    CadVec3s corner = {NULL, 0, 0};
    bool ok = false;
    const int element_count = fem_analysis_model_element_count(model);
    for (int e = 0; e < element_count; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        array_clear(&corner);
        for (size_t k = 0; k < element->nodes.len; ++k) array_push(&corner, model->nodes.items[element->nodes.items[k]]);
        if (!fem_quadrature(element->shape, 0, &rule, error)) goto done;
        const int nodes_here = (int)element->nodes.len;
        for (size_t q = 0; q < rule.len; ++q) {
            const FemQuadraturePoint *point = &rule.items[q];
            fem_shape_functions(element->shape, point->at, &n, &dn);
            const double determinant = fem_element_jacobian(element->shape, corner.items, dn.items, &dn_xyz);
            if (!(determinant > 0.0)) {
                str_set(error, sv_from_cstr("an element is turned inside out where the stress stiffness was "
                                            "integrated"));
                goto done;
            }
            // THE STRESS AT THE QUADRATURE POINT, not the element average.
            // The stress stiffness is what the stress *field* does to the
            // stiffness, and averaging it first throws away the part that
            // varies -- which for a column in bending is the part that
            // matters.
            FemStressTensor stress;
            if (!fem_element_stress_at(model, e, point->at, full, &stress, error)) goto done;
            // Voigt back to a tensor.
            const double sigma[3][3] = {{stress.s[0], stress.s[3], stress.s[5]},
                                        {stress.s[3], stress.s[1], stress.s[4]},
                                        {stress.s[5], stress.s[4], stress.s[2]}};
            const double weight = determinant * point->weight;
            for (int a = 0; a < nodes_here; ++a) {
                for (int b = 0; b < nodes_here; ++b) {
                    double coupling = 0.0;
                    for (int k = 0; k < 3; ++k) {
                        for (int l = 0; l < 3; ++l) {
                            coupling += dn_xyz.items[a * 3 + k] * sigma[k][l] * dn_xyz.items[b * 3 + l];
                        }
                    }
                    const double value = coupling * weight;
                    if (value == 0.0) continue;
                    // The same scalar on all three diagonal blocks: the
                    // geometric stiffness does not couple the directions.
                    for (int axis = 0; axis < 3; ++axis) {
                        const int row = element->nodes.items[a] * 3 + axis;
                        const int column = element->nodes.items[b] * 3 + axis;
                        const int at = fem_sparsity_pattern_find(pattern, row, column);
                        if (at < 0) {
                            str_set(error, sv_from_cstr("the sparsity pattern has no entry the stress stiffness "
                                                        "needs"));
                            goto done;
                        }
                        values[at] += value;
                    }
                }
            }
        }
    }
    pattern_matrix(pattern, values, out);
    ok = true;
done:
    free(full);
    free(values);
    array_free(&rule);
    array_free(&n);
    array_free(&dn);
    array_free(&dn_xyz);
    array_free(&corner);
    return ok;
}

bool fem_solve_buckling(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                        const FemBucklingOptions *options, FemBucklingResult *out) {
    fem_buckling_result_free(out);
    FemSparsityPattern pattern = {0, {NULL, 0, 0}, {NULL, 0, 0}};
    NumCsr geometric = NUM_CSR_INIT;
    NumCsr negated = NUM_CSR_INIT;
    FemSystem system;
    memset(&system, 0, sizeof system);
    NumLdlt *factor = NULL;
    int *row_of = NULL;
    Triplets triplets = {NULL, 0, 0};
    double *basis = NULL;
    double *rotated = NULL;
    double *small = NULL;
    double *previous = NULL;
    int *order = NULL;
    NumDoubles rhs = {NULL, 0, 0};
    NumDoubles next = {NULL, 0, 0};
    NumDoubles scratch = {NULL, 0, 0};
    CadDoubles values = {NULL, 0, 0};
    CadDoubles vectors = {NULL, 0, 0};
    bool ok = false;
    if (!fem_solve_static(model, constraints, count, &options->statics, &out->statics)) {
        str_set(&out->error, sv_from_cstr("the static solve the stress stiffness comes from failed: "));
        str_append(&out->error, str_view(&out->statics.error));
        goto done;
    }
    if (!fem_sparsity_pattern_build(&pattern, model, &out->error)) goto done;
    if (!fem_assemble_stress_stiffness(model, out->statics.displacement.items, out->statics.displacement.len, &pattern,
                                       &geometric, &out->error)) {
        goto done;
    }

    if (!fem_build_system(model, constraints, count, &options->statics.assembly, &system, &out->error)) goto done;
    if (system.multipliers > 0) {
        str_set(&out->error, sv_from_cstr("multi-point constraints in a buckling analysis need the stress stiffness "
                                          "projected onto the constraint's null space, which is not written"));
        goto done;
    }
    const int size = (int)system.dof_of_row.len;
    row_of = malloc(((size_t)pattern.dofs + 1) * sizeof *row_of);
    for (int i = 0; i < pattern.dofs; ++i) row_of[i] = -1;
    for (int i = 0; i < size; ++i) row_of[system.dof_of_row.items[i]] = i;
    for (int row = 0; row < geometric.rows; ++row) {
        const int reduced_row = row_of[row];
        if (reduced_row < 0) continue;
        for (int at = geometric.row_start[row]; at < geometric.row_start[row + 1]; ++at) {
            const int reduced_column = row_of[geometric.col_index[at]];
            if (reduced_column < 0) continue;
            // Negated here, so that what the iteration sees is `-K_G`.
            push_triplet(&triplets, reduced_row, reduced_column, -geometric.values[at]);
        }
    }
    num_csr_from_triplets(size, size, triplets.items, triplets.len, &negated);
    const NumCsr *stiffness = &system.matrix;

    factor = num_ldlt_new();
    if (!num_ldlt_factorize(factor, stiffness, options->ordering, 1e-13)) {
        str_set(&out->error, num_ldlt_error(factor));
        goto done;
    }
    const int wanted = imax(1, imin(options->modes, size));
    const int block = imin(size, imax(wanted + 4, wanted * 2));
    basis = new_block(block, size);
    rotated = new_block(block, size);
    small = calloc((size_t)(block * block) + 1, sizeof *small);
    previous = calloc((size_t)block + 1, sizeof *previous);
    order = calloc((size_t)block + 1, sizeof *order);
    fill_start(basis, block, size);

    for (int iteration = 0; iteration < imax(1, options->max_iterations); ++iteration) {
        out->iterations = iteration + 1;
        for (int j = 0; j < block; ++j) {
            num_csr_multiply(&negated, &basis[j * size], (size_t)size, &rhs);
            if (!num_ldlt_solve(factor, rhs.items, rhs.len, &next)) {
                str_set(&out->error, sv_from_cstr("the factorization would not solve"));
                goto done;
            }
            memcpy(&basis[j * size], next.items, (size_t)size * sizeof(double));
        }
        // Orthonormalised in the *stiffness* inner product, which is the
        // positive definite one here -- the roles of K and M are swapped
        // relative to a modal analysis, and so are the inner products.
        orthonormalise(basis, block, size, stiffness, &scratch);
        for (int j = 0; j < block; ++j) {
            num_csr_multiply(&negated, &basis[j * size], (size_t)size, &scratch);
            for (int i = 0; i < block; ++i) {
                small[i * block + j] = dot(&basis[i * size], (size_t)size, scratch.items, scratch.len);
            }
        }
        symmetric_eigen(small, block, &values, &vectors);
        for (int i = 0; i < block; ++i) order[i] = i;
        // The largest |mu| first, since lambda = 1/mu and the smallest
        // load factor is what a buckling analysis is for.
        sort_like_std(order, (size_t)block, sizeof *order, larger_magnitude, values.items);
        rotate(basis, block, size, &vectors, order, rotated);
        double *swap = basis;
        basis = rotated;
        rotated = swap;
        double worst = 0.0;
        for (int j = 0; j < wanted; ++j) {
            const double value = values.items[order[j]];
            worst = dmax(worst, fabs(value - previous[j]) / dmax(fabs(value), 1e-300));
            previous[j] = value;
        }
        if (iteration > 0 && worst < options->tolerance) break;
    }

    for (int j = 0; j < wanted; ++j) {
        const double mu = values.items[order[j]];
        if (!(fabs(mu) > 0.0)) continue;
        array_push(&out->factor, 1.0 / mu);
        shape_of(model, system.dof_of_row.items, size, &basis[j * size], &out->shape);
    }
    out->ok = true;
    ok = true;
done:
    fem_sparsity_pattern_free(&pattern);
    num_csr_free(&geometric);
    num_csr_free(&negated);
    fem_system_free(&system);
    if (factor) num_ldlt_free(factor);
    free(row_of);
    array_free(&triplets);
    free(basis);
    free(rotated);
    free(small);
    free(previous);
    free(order);
    array_free(&rhs);
    array_free(&next);
    array_free(&scratch);
    array_free(&values);
    array_free(&vectors);
    return ok;
}
