#include "fem_solve.h"

#include "fem_elem.h"

#include "json.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

static double dmax(double a, double b) { return (a < b) ? b : a; }

static const double kHexCorner[8][3] = {{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
                                        {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1}};

// THE ELEMENT MATHS LIVES IN fem_elem.c NOW, NOT HERE. Part 0.6 wrote
// Hex8's shape functions, Jacobian and strain-displacement matrix into
// this file, which was right for one element and became a duplicate the
// moment Part H.1 built the library. Two copies of the same shape
// functions is two places for a sign to be wrong and one of them to be
// noticed.
//
// The wrappers below keep this file's own shapes, because its callers
// pass fixed-size arrays and a FemModel rather than flat arrays and an
// AnalysisModel. Retiring those callers is what replacing the FemModel
// with AnalysisModel will do; until then this is a translation layer
// and nothing more.
//
// `scratch` holds the arrays the element library fills, reused across
// calls.
typedef struct HexScratch {
    CadDoubles shape, derivative, physical, matrix;
} HexScratch;

static void hex_scratch_free(HexScratch *s) {
    array_free(&s->shape);
    array_free(&s->derivative);
    array_free(&s->physical);
    array_free(&s->matrix);
}

static void hex_shape(HexScratch *scratch, double xi, double eta, double zeta, double n[8], double dn_ref[8][3]) {
    fem_shape_functions(FEM_SHAPE_HEX8, cad_v3(xi, eta, zeta), &scratch->shape, &scratch->derivative);
    for (int i = 0; i < 8; ++i) {
        n[i] = scratch->shape.items[i];
        for (int c = 0; c < 3; ++c) dn_ref[i][c] = scratch->derivative.items[i * 3 + c];
    }
}

static double hex_jacobian(HexScratch *scratch, const FemModel *model, const FemElement *element,
                           double dn_ref[8][3], double dn_xyz[8][3]) {
    CadVec3 nodes[8];
    for (int i = 0; i < 8; ++i) nodes[i] = model->nodes.items[element->nodes[i]];
    double flat[24];
    for (int i = 0; i < 8; ++i) {
        for (int c = 0; c < 3; ++c) flat[i * 3 + c] = dn_ref[i][c];
    }
    const double determinant = fem_element_jacobian(FEM_SHAPE_HEX8, nodes, flat, &scratch->physical);
    for (int i = 0; i < 8; ++i) {
        for (int c = 0; c < 3; ++c) dn_xyz[i][c] = scratch->physical.items[i * 3 + c];
    }
    return determinant;
}

static void strain_displacement(HexScratch *scratch, double dn_xyz[8][3], double b[6][24]) {
    double flat[24];
    for (int i = 0; i < 8; ++i) {
        for (int c = 0; c < 3; ++c) flat[i * 3 + c] = dn_xyz[i][c];
    }
    fem_strain_displacement(FEM_SHAPE_HEX8, flat, &scratch->matrix);
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 24; ++c) b[r][c] = scratch->matrix.items[r * 24 + c];
    }
}

// Stress at one reference point, from the element's nodal displacements.
static FemStressTensor stress_at(HexScratch *scratch, const FemModel *model, const FemElement *element,
                                 const double *displacement, double d_matrix[6][6], double xi, double eta,
                                 double zeta) {
    double n[8];
    double dn_ref[8][3];
    double dn_xyz[8][3];
    hex_shape(scratch, xi, eta, zeta, n, dn_ref);
    hex_jacobian(scratch, model, element, dn_ref, dn_xyz);
    double b[6][24];
    strain_displacement(scratch, dn_xyz, b);

    double local[24];
    for (int i = 0; i < 8; ++i) {
        const int node = element->nodes[i];
        for (int a = 0; a < 3; ++a) local[i * 3 + a] = displacement[node * 3 + a];
    }
    double strain[6] = {0, 0, 0, 0, 0, 0};
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 24; ++c) strain[r] += b[r][c] * local[c];
    }
    FemStressTensor stress = {{0.0, 0.0, 0.0, 0.0, 0.0, 0.0}};
    for (int r = 0; r < 6; ++r) {
        double sum = 0.0;
        for (int c = 0; c < 6; ++c) sum += d_matrix[r][c] * strain[c];
        stress.s[r] = sum;
    }
    return stress;
}

double fem_stress_von_mises(const FemStressTensor *t) {
    const double *s = t->s;
    const double sxx = s[0], syy = s[1], szz = s[2], sxy = s[3], syz = s[4], szx = s[5];
    const double deviatoric = 0.5 * ((sxx - syy) * (sxx - syy) + (syy - szz) * (syy - szz) + (szz - sxx) * (szz - sxx));
    return sqrt(deviatoric + 3.0 * (sxy * sxy + syz * syz + szx * szx));
}

// std::greater<double> as a sort comparator.
static int greater_first(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const double x = *(const double *)a, y = *(const double *)b;
    return x > y ? -1 : (y > x ? 1 : 0);
}

void fem_stress_principal(const FemStressTensor *t, double *out_sorted_three) {
    // Eigenvalues of the symmetric 3x3 stress tensor, by the closed-form
    // trigonometric solution of its characteristic cubic. Closed form
    // rather than an iterative eigensolver because this runs once per
    // node on every result and the 3x3 symmetric case has an exact,
    // well-conditioned formula.
    const double *s = t->s;
    const double sxx = s[0], syy = s[1], szz = s[2], sxy = s[3], syz = s[4], szx = s[5];
    const double p1 = sxy * sxy + syz * syz + szx * szx;
    if (p1 == 0.0) {
        // Already diagonal.
        out_sorted_three[0] = sxx;
        out_sorted_three[1] = syy;
        out_sorted_three[2] = szz;
        sort_like_std(out_sorted_three, 3, sizeof(double), greater_first, NULL);
        return;
    }
    const double trace_third = (sxx + syy + szz) / 3.0;
    const double q = trace_third;
    const double p2 = (sxx - q) * (sxx - q) + (syy - q) * (syy - q) + (szz - q) * (szz - q) + 2.0 * p1;
    const double p = sqrt(p2 / 6.0);
    // B = (A - qI)/p has determinant r; its eigenvalues are 2cos of
    // evenly-spaced angles.
    const double b11 = (sxx - q) / p, b22 = (syy - q) / p, b33 = (szz - q) / p;
    const double b12 = sxy / p, b23 = syz / p, b13 = szx / p;
    const double r = 0.5 * (b11 * (b22 * b33 - b23 * b23) - b12 * (b12 * b33 - b23 * b13) +
                            b13 * (b12 * b23 - b22 * b13));
    const double r_clamped = cad_clamp(r, -1.0, 1.0);
    const double phi = acos(r_clamped) / 3.0;
    out_sorted_three[0] = q + 2.0 * p * cos(phi);
    out_sorted_three[2] = q + 2.0 * p * cos(phi + 2.0 * CAD_PI / 3.0);
    out_sorted_three[1] = 3.0 * q - out_sorted_three[0] - out_sorted_three[2];  // trace is invariant
}

void fem_result_init(FemResult *r) {
    memset(r, 0, sizeof *r);
    r->max_displacement_node = -1;
    r->max_von_mises_node = -1;
}

void fem_result_free(FemResult *r) {
    str_free(&r->error);
    array_free(&r->displacements);
    array_free(&r->nodal_stress);
    array_free(&r->element_stress);
    array_free(&r->reactions);
    str_free(&r->solver_used);
    fem_result_init(r);
}

void fem_constitutive_matrix(const FemMaterial *material, double out[6][6]) {
    const double e = material->youngs_modulus;
    const double nu = material->poissons_ratio;
    const double factor = e / ((1.0 + nu) * (1.0 - 2.0 * nu));
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 6; ++c) out[r][c] = 0.0;
    }
    out[0][0] = out[1][1] = out[2][2] = factor * (1.0 - nu);
    out[0][1] = out[0][2] = out[1][0] = out[1][2] = out[2][0] = out[2][1] = factor * nu;
    // Shear terms use the *engineering* shear strain convention (gamma =
    // 2*epsilon), which is what the B matrix above produces -- hence G,
    // not 2G, on the diagonal here.
    const double shear = e / (2.0 * (1.0 + nu));
    out[3][3] = out[4][4] = out[5][5] = shear;
}

// fem_hex8_stiffness with the element library's arrays passed in.
static void hex8_stiffness(const FemModel *model, const FemElement *element, double out[24][24], CadDoubles *k,
                           Str *error) {
    CadVec3 nodes[8];
    for (int i = 0; i < 8; ++i) nodes[i] = model->nodes.items[element->nodes[i]];
    for (int r = 0; r < 24; ++r) {
        for (int c = 0; c < 24; ++c) out[r][c] = 0.0;
    }
    // A failure here is an element fem_model_validate should already have
    // rejected -- inverted, or a material that is not one -- so it leaves
    // the matrix zero rather than inventing a diagnosis this signature has
    // no way to return.
    const FemElementOptions options = FEM_ELEMENT_OPTIONS_INIT;
    if (!fem_element_stiffness(FEM_SHAPE_HEX8, nodes, 8, &model->material, &options, k, error)) return;
    for (int r = 0; r < 24; ++r) {
        for (int c = 0; c < 24; ++c) out[r][c] = k->items[r * 24 + c];
    }
}

void fem_hex8_stiffness(const FemModel *model, const FemElement *element, double out[24][24]) {
    CadDoubles k = {NULL, 0, 0};
    Str error = STR_INIT;
    hex8_stiffness(model, element, out, &k, &error);
    array_free(&k);
    str_free(&error);
}

typedef struct Triplets {
    NumTriplet *items;
    size_t len, cap;
} Triplets;

void fem_assemble_stiffness(const FemModel *model, NumCsr *out) {
    Triplets triplets = {NULL, 0, 0};
    // 576 entries per element, exactly; reserving avoids a dozen
    // reallocations of an array that gets very large.
    array_reserve(&triplets, model->elements.len * 24 * 24);
    CadDoubles k = {NULL, 0, 0};
    Str error = STR_INIT;
    for (size_t e = 0; e < model->elements.len; ++e) {
        const FemElement *element = &model->elements.items[e];
        double ke[24][24];
        hex8_stiffness(model, element, ke, &k, &error);
        int dof[24];
        for (int i = 0; i < 8; ++i) {
            for (int a = 0; a < 3; ++a) dof[i * 3 + a] = element->nodes[i] * 3 + a;
        }
        for (int r = 0; r < 24; ++r) {
            for (int c = 0; c < 24; ++c) {
                if (ke[r][c] != 0.0) {
                    const NumTriplet t = {dof[r], dof[c], ke[r][c]};
                    array_push(&triplets, t);
                }
            }
        }
    }
    array_free(&k);
    str_free(&error);
    num_csr_free(out);
    num_csr_from_triplets(fem_model_dof_count(model), fem_model_dof_count(model), triplets.items, triplets.len, out);
    array_free(&triplets);
}

static void report(const FemSolveOptions *options, double fraction, const char *stage) {
    if (options->progress) options->progress(fraction, sv_from_cstr(stage), options->progress_ctx);
}

void fem_solve(const FemModel *model, const FemSolveOptions *options_or_null, FemResult *out) {
    static const FemSolveOptions kDefaults = FEM_SOLVE_OPTIONS_INIT;
    const FemSolveOptions *options = options_or_null ? options_or_null : &kDefaults;
    FemResult result;
    fem_result_init(&result);

    NumCsr stiffness_free = NUM_CSR_INIT;
    NumCsr stiffness = NUM_CSR_INIT;
    NumDoubles k_times_prescribed = {NULL, 0, 0};
    NumDoubles displacement = {NULL, 0, 0};
    NumDoubles internal = {NULL, 0, 0};
    Triplets constrained = {NULL, 0, 0};
    double *force = NULL;
    int *is_fixed = NULL;
    double *prescribed = NULL;
    double *rhs = NULL;
    int *contributions = NULL;
    HexScratch scratch = {{NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}};

    if (!fem_model_validate(model, &result.error)) goto done;
    report(options, 0.0, "validating");

    const int dof_count = fem_model_dof_count(model);
    const size_t dofs = (size_t)dof_count;
    report(options, 0.05, "assembling");
    fem_assemble_stiffness(model, &stiffness_free);

    // Applied load vector.
    force = calloc(dofs + 1, sizeof *force);
    for (size_t i = 0; i < model->loads.len; ++i) {
        const FemNodalLoad *load = &model->loads.items[i];
        force[load->node * 3 + 0] += load->force.x;
        force[load->node * 3 + 1] += load->force.y;
        force[load->node * 3 + 2] += load->force.z;
    }

    // Constraints by elimination rather than Lagrange multipliers: zero
    // the constrained rows and columns, put 1 on the diagonal, and move
    // the prescribed value's contribution to the right-hand side. This
    // keeps the matrix positive definite, which is what lets the LDL^T
    // factorization work without pivoting (see NumLdlt's own note on
    // why saddle-point systems are out of scope).
    is_fixed = calloc(dofs + 1, sizeof *is_fixed);
    prescribed = calloc(dofs + 1, sizeof *prescribed);
    for (size_t i = 0; i < model->constraints.len; ++i) {
        const FemConstraint *c = &model->constraints.items[i];
        for (int a = 0; a < 3; ++a) {
            if (!c->fixed[a]) continue;
            const int dof = c->node * 3 + a;
            is_fixed[dof] = 1;
            prescribed[dof] = c->value[a];
        }
    }

    // Move the prescribed displacements' contributions across first,
    // using the *unmodified* matrix -- afterwards its constrained columns
    // are gone and the information with them.
    rhs = malloc((dofs + 1) * sizeof *rhs);
    memcpy(rhs, force, dofs * sizeof *rhs);
    num_csr_multiply(&stiffness_free, prescribed, dofs, &k_times_prescribed);
    for (int i = 0; i < dof_count; ++i) {
        if (!is_fixed[i]) rhs[i] -= k_times_prescribed.items[i];
    }
    array_reserve(&constrained, (size_t)stiffness_free.nnz);
    for (int r = 0; r < dof_count; ++r) {
        if (is_fixed[r]) {
            // The constrained row becomes `diagonal * u_r = diagonal *
            // prescribed_r`, which has the same solution as putting a 1 on
            // the diagonal but leaves the matrix well scaled. That matters:
            // stiffness diagonals here are of order 1e11, so a 1.0 among
            // them spans eleven orders of magnitude for no reason, and it
            // makes a *relative* singularity test -- the thing that catches
            // an under-constrained model -- impossible to set a threshold
            // for. Reusing the row's own original diagonal needs no
            // arbitrary scale factor and is exactly the right magnitude.
            const double diagonal = num_csr_at(&stiffness_free, r, r);
            const double pivot = (diagonal > 0.0) ? diagonal : 1.0;
            const NumTriplet t = {r, r, pivot};
            array_push(&constrained, t);
            rhs[r] = pivot * prescribed[r];
            continue;
        }
        for (int p = stiffness_free.row_start[r]; p < stiffness_free.row_start[r + 1]; ++p) {
            const int c = stiffness_free.col_index[p];
            if (is_fixed[c]) continue;
            const NumTriplet t = {r, c, stiffness_free.values[p]};
            array_push(&constrained, t);
        }
    }
    num_csr_from_triplets(dof_count, dof_count, constrained.items, constrained.len, &stiffness);

    report(options, 0.15, "solving");
    if (options->solver == FEM_SOLVER_DIRECT) {
        NumLdlt *ldlt = num_ldlt_new();
        if (!num_ldlt_factorize(ldlt, &stiffness, options->ordering, 1e-13)) {
            str_set(&result.error, sv_from_cstr("factorization failed: "));
            str_append(&result.error, num_ldlt_error(ldlt));
            num_ldlt_free(ldlt);
            goto done;
        }
        if (!num_ldlt_solve(ldlt, rhs, dofs, &displacement)) {
            str_set(&result.error,
                    sv_from_cstr("solve failed after a successful factorization (this should not happen)"));
            num_ldlt_free(ldlt);
            goto done;
        }
        num_ldlt_free(ldlt);
        str_set(&result.solver_used, sv_from_cstr("direct LDL^T"));
    } else {
        NumIterativeOptions iterative = NUM_ITERATIVE_OPTIONS_INIT;
        iterative.tolerance = options->iterative_tolerance;
        iterative.max_iterations = options->iterative_max_iterations;
        iterative.preconditioner = NUM_PRECONDITIONER_INCOMPLETE_CHOLESKY;
        // The starting guess is empty, as the C++ shim's was: room for
        // one value, none held.
        array_reserve(&displacement, 1);
        NumIterativeResult r = {false, 0, 0.0, STR_INIT};
        num_conjugate_gradient(&stiffness, rhs, dofs, &displacement, &iterative, &r);
        result.solver_iterations = r.iterations;
        str_set(&result.solver_used, sv_from_cstr("conjugate gradients"));
        if (!r.converged) {
            str_set(&result.error, sv_from_cstr("the iterative solver did not converge: "));
            str_append(&result.error, str_view(&r.message));
            str_appendf(&result.error, " (relative residual %f)", r.relative_residual);
            num_iterative_result_free(&r);
            goto done;
        }
        num_iterative_result_free(&r);
    }

    report(options, 0.7, "recovering stress");
    const double *u = displacement.items;
    array_resize(&result.displacements, model->nodes.len);
    for (int n = 0; n < fem_model_node_count(model); ++n) {
        result.displacements.items[n] = cad_v3(u[n * 3 + 0], u[n * 3 + 1], u[n * 3 + 2]);
        const double magnitude = cad_v3_length(result.displacements.items[n]);
        if (magnitude > result.max_displacement_magnitude) {
            result.max_displacement_magnitude = magnitude;
            result.max_displacement_node = n;
        }
    }

    double d_matrix[6][6];
    fem_constitutive_matrix(&model->material, d_matrix);

    // Element-centroid stress, unaveraged.
    array_resize(&result.element_stress, model->elements.len);
    for (size_t e = 0; e < model->elements.len; ++e) {
        result.element_stress.items[e] =
            stress_at(&scratch, model, &model->elements.items[e], u, d_matrix, 0.0, 0.0, 0.0);
    }

    // Nodal stress: each element evaluates the stress at each of its own
    // corners, and every element touching a node contributes to that
    // node's average.
    //
    // Evaluating at the corners rather than extrapolating from the Gauss
    // points is a simplification. The Gauss points are the
    // superconvergent locations for this element -- stress is most
    // accurate there and least accurate at the corners -- so the proper
    // recovery extrapolates outward from them, and Part J.1 will. What is
    // here is correct but less accurate near boundaries, and the
    // difference vanishes under refinement.
    array_resize(&result.nodal_stress, model->nodes.len);
    contributions = calloc(model->nodes.len + 1, sizeof *contributions);
    for (size_t e = 0; e < model->elements.len; ++e) {
        const FemElement *element = &model->elements.items[e];
        for (int c = 0; c < 8; ++c) {
            const FemStressTensor stress =
                stress_at(&scratch, model, element, u, d_matrix, kHexCorner[c][0], kHexCorner[c][1], kHexCorner[c][2]);
            const int node = element->nodes[c];
            for (int i = 0; i < 6; ++i) result.nodal_stress.items[node].s[i] += stress.s[i];
            ++contributions[node];
        }
    }
    for (size_t n = 0; n < result.nodal_stress.len; ++n) {
        if (contributions[n] == 0) continue;
        const double inverse = 1.0 / (double)contributions[n];
        for (int i = 0; i < 6; ++i) result.nodal_stress.items[n].s[i] *= inverse;
        const double von_mises = fem_stress_von_mises(&result.nodal_stress.items[n]);
        if (von_mises > result.max_von_mises) {
            result.max_von_mises = von_mises;
            result.max_von_mises_node = (int)n;
        }
    }

    // Reactions, from the unconstrained matrix: R = K*u - f, which is
    // non-zero only where a constraint supplied the missing force.
    report(options, 0.9, "computing reactions");
    num_csr_multiply(&stiffness_free, u, displacement.len, &internal);
    array_resize(&result.reactions, model->nodes.len);
    CadVec3 reaction_total = {0.0, 0.0, 0.0};
    CadVec3 applied_total = {0.0, 0.0, 0.0};
    for (int n = 0; n < fem_model_node_count(model); ++n) {
        CadVec3 r = {0.0, 0.0, 0.0};
        for (int a = 0; a < 3; ++a) {
            const int dof = n * 3 + a;
            if (!is_fixed[dof]) continue;
            const double value = internal.items[dof] - force[dof];
            if (a == 0) r.x = value;
            if (a == 1) r.y = value;
            if (a == 2) r.z = value;
        }
        result.reactions.items[n] = r;
        reaction_total = cad_v3_add(reaction_total, r);
    }
    for (size_t i = 0; i < model->loads.len; ++i) applied_total = cad_v3_add(applied_total, model->loads.items[i].force);

    // Global equilibrium: the reactions must balance the applied load
    // exactly, to round-off. This is nearly free and it catches a
    // surprising range of mistakes -- a mis-assembled element, a
    // constraint applied to the wrong degree of freedom, a load vector
    // built in the wrong units -- none of which a residual check on the
    // constrained system would notice, because that system is
    // self-consistent by construction.
    const CadVec3 imbalance = cad_v3_add(reaction_total, applied_total);
    const double scale = dmax(cad_v3_length(applied_total), 1e-30);
    result.equilibrium_residual = cad_v3_length(imbalance) / scale;

    report(options, 1.0, "done");
    result.ok = true;

done:
    num_csr_free(&stiffness_free);
    num_csr_free(&stiffness);
    array_free(&k_times_prescribed);
    array_free(&displacement);
    array_free(&internal);
    array_free(&constrained);
    free(force);
    free(is_fixed);
    free(prescribed);
    free(rhs);
    free(contributions);
    hex_scratch_free(&scratch);
    fem_result_free(out);
    *out = result;
}

static void push_number(JsonValue *arr, double x) { json_set_number(json_array_push(arr), x); }

// Moves `*value` in as `key`; a value never pushed to stays JSON null, as
// the C++ encoder's empty arrays did.
static void set_member(JsonValue *obj, const char *key, JsonValue *value) {
    JsonValue *slot = json_object_set(obj, sv_from_cstr(key));
    *slot = *value;
    json_init(value);
}

void fem_result_to_json(const FemResult *result, Str *out) {
    JsonValue root;
    json_init(&root);
    json_set_bool(json_object_set(&root, sv_from_cstr("ok")), result->ok);
    if (result->error.len != 0) json_set_string(json_object_set(&root, sv_from_cstr("error")), str_view(&result->error));
    if (!result->ok) {
        json_dump(out, &root);
        json_free(&root);
        return;
    }

    JsonValue displacements;
    json_init(&displacements);
    for (size_t i = 0; i < result->displacements.len; ++i) {
        const CadVec3 d = result->displacements.items[i];
        push_number(&displacements, d.x);
        push_number(&displacements, d.y);
        push_number(&displacements, d.z);
    }
    set_member(&root, "displacements", &displacements);

    // Von Mises per node rather than the full tensor: it is what the
    // colour map in Part J.2 consumes, and shipping six components per
    // node would multiply the message size by six for data nothing yet
    // reads. The tensors stay available in-process for anything that
    // needs them.
    JsonValue von_mises;
    json_init(&von_mises);
    for (size_t i = 0; i < result->nodal_stress.len; ++i) {
        push_number(&von_mises, fem_stress_von_mises(&result->nodal_stress.items[i]));
    }
    set_member(&root, "von_mises", &von_mises);

    JsonValue summary;
    json_init(&summary);
    json_set_number(json_object_set(&summary, sv_from_cstr("max_displacement")), result->max_displacement_magnitude);
    json_set_number(json_object_set(&summary, sv_from_cstr("max_displacement_node")),
                    (double)result->max_displacement_node);
    json_set_number(json_object_set(&summary, sv_from_cstr("max_von_mises")), result->max_von_mises);
    json_set_number(json_object_set(&summary, sv_from_cstr("max_von_mises_node")), (double)result->max_von_mises_node);
    json_set_number(json_object_set(&summary, sv_from_cstr("equilibrium_residual")), result->equilibrium_residual);
    json_set_string(json_object_set(&summary, sv_from_cstr("solver")), str_view(&result->solver_used));
    json_set_number(json_object_set(&summary, sv_from_cstr("iterations")), (double)result->solver_iterations);
    set_member(&root, "summary", &summary);
    json_dump(out, &root);
    json_free(&root);
}
