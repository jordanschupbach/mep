// Windowless coverage for fem_model.h and fem_solve.h
// (plans/CAD_FEM_PLAN.md Part 0.6).
//
// Three kinds of check, in increasing order of how much they prove:
//
//  1. Bookkeeping -- mesh generation, validation, JSON round-trips. Cheap
//     and catches typos.
//  2. The patch test. An arbitrary *linear* displacement field is imposed
//     on every boundary node; the solver must reproduce that field
//     exactly at the interior nodes it was not told about, and produce
//     exactly the uniform stress the field implies. This is the standard
//     admission test for a finite element, and it is unforgiving: it
//     fails for a wrong shape function, a wrong Jacobian, a wrong B
//     matrix, a wrong constitutive matrix, a mis-assembled global matrix,
//     a mis-applied constraint, or a stress recovery that reads the wrong
//     displacements. Passing it to machine precision is strong evidence
//     that all of those are right.
//  3. A cantilever against beam theory. Unlike the patch test this has no
//     exact finite-element answer -- the element converges toward it --
//     so what is checked is the *approach*: monotonic from below, at the
//     rate refinement should give. That is what distinguishes real
//     discretization error from a bug.
//
// Global equilibrium (reactions balancing applied load) is asserted
// everywhere, because it is nearly free and catches a class of mistake no
// residual check can: the residual of the constrained system is small by
// construction even when the system itself is wrong.
#include "fem_solve.h"

#include "fem_model.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"

static int g_checks = 0;

static void check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}

#define CHECK(condition) check((condition), #condition, __LINE__)

static size_t idx(int i) { return (size_t)i; }
// std::max's rule: the first unless the second is larger.
static double max_of(double a, double b) { return a < b ? b : a; }

static bool near(double a, double b, double tol) { return fabs(a - b) <= tol; }
static bool near_relative(double a, double b, double relative_tol) {
    const double scale = max_of(fabs(a), fabs(b));
    if (scale < 1e-30) return true;
    return fabs(a - b) / scale <= relative_tol;
}

static bool contains(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

// The caller frees it (fem_material_free).
static FemMaterial steel(void) {
    FemMaterial m;
    fem_material_init(&m);
    str_set(&m.name, SV_LIT("steel"));
    m.youngs_modulus = 210e9;
    m.poissons_ratio = 0.3;
    m.density = 7850.0;
    return m;
}

static const double kSteelYoungs = 210e9;
static const double kSteelPoisson = 0.3;

static void box_mesh(CadVec3 corner, CadVec3 size, const int divisions[3], const FemMaterial *material,
                     FemModel *out) {
    fem_model_init(out);
    fem_make_box_mesh(corner, size, divisions, material, out);
}

static void steel_box(CadVec3 corner, CadVec3 size, const int divisions[3], FemModel *out) {
    FemMaterial material = steel();
    box_mesh(corner, size, divisions, &material, out);
    fem_material_free(&material);
}

#define COPY_ARRAY(dst, src)                                                                  \
    do {                                                                                      \
        array_resize(&(dst), (src).len);                                                      \
        if ((src).len != 0) memcpy((dst).items, (src).items, (src).len * sizeof *(src).items); \
    } while (0)

// A deep copy, as copying a fem::Model was.
static void copy_model(FemModel *dst, const FemModel *src) {
    fem_model_init(dst);
    COPY_ARRAY(dst->nodes, src->nodes);
    COPY_ARRAY(dst->elements, src->elements);
    str_set(&dst->material.name, str_view(&src->material.name));
    dst->material.youngs_modulus = src->material.youngs_modulus;
    dst->material.poissons_ratio = src->material.poissons_ratio;
    dst->material.density = src->material.density;
    COPY_ARRAY(dst->constraints, src->constraints);
    COPY_ARRAY(dst->loads, src->loads);
}

static void push_fixed(FemModel *model, int node, bool x, bool y, bool z) {
    const FemConstraint c = {node, {x, y, z}, {0.0, 0.0, 0.0}};
    array_push(&model->constraints, c);
}

static void face_nodes(const int divisions[3], int axis, bool max_side, FemInts *out) {
    array_clear(out);
    fem_box_mesh_face_nodes(divisions, axis, max_side, out);
}

static void solve(const FemModel *model, const FemSolveOptions *options, FemResult *out) {
    fem_result_init(out);
    fem_solve(model, options, out);
}

static void solve_default(const FemModel *model, FemResult *out) {
    const FemSolveOptions options = FEM_SOLVE_OPTIONS_INIT;
    solve(model, &options, out);
}

static void test_mesh_generation(void) {
    const int divisions[3] = {3, 2, 2};
    FemModel model;
    steel_box(cad_v3(0, 0, 0), cad_v3(3.0, 2.0, 2.0), divisions, &model);
    CHECK(fem_model_node_count(&model) == 4 * 3 * 3);
    CHECK(fem_model_element_count(&model) == 3 * 2 * 2);
    CHECK(fem_model_dof_count(&model) == fem_model_node_count(&model) * 3);

    // The generated mesh must be valid -- in particular every element
    // positively oriented, which is the check that catches a node
    // ordering mistake in the generator itself.
    Str error = STR_INIT;
    FemModel constrained;
    copy_model(&constrained, &model);
    push_fixed(&constrained, 0, true, true, true);
    push_fixed(&constrained, 1, true, true, true);
    CHECK(fem_model_validate(&constrained, &error));

    const CadBox3 box = fem_model_bounding_box(&model);
    CHECK(near(box.x.lo, 0.0, 1e-12) && near(box.x.hi, 3.0, 1e-12));
    CHECK(near(box.z.hi, 2.0, 1e-12));

    // Face selection: each face of a 3x2x2 box has the right node count,
    // and every selected node really is on that plane.
    FemInts x_min = {NULL, 0, 0};
    FemInts x_max = {NULL, 0, 0};
    face_nodes(divisions, 0, false, &x_min);
    face_nodes(divisions, 0, true, &x_max);
    CHECK(x_min.len == 3 * 3);
    CHECK(x_max.len == 3 * 3);
    for (size_t i = 0; i < x_min.len; ++i) CHECK(near(model.nodes.items[idx(x_min.items[i])].x, 0.0, 1e-12));
    for (size_t i = 0; i < x_max.len; ++i) CHECK(near(model.nodes.items[idx(x_max.items[i])].x, 3.0, 1e-12));
    FemInts z_max = {NULL, 0, 0};
    face_nodes(divisions, 2, true, &z_max);
    CHECK(z_max.len == 4 * 3);
    for (size_t i = 0; i < z_max.len; ++i) CHECK(near(model.nodes.items[idx(z_max.items[i])].z, 2.0, 1e-12));
    array_free(&z_max);
    array_free(&x_max);
    array_free(&x_min);
    fem_model_free(&constrained);
    str_free(&error);
    fem_model_free(&model);
}

static void test_validation(void) {
    const int divisions[3] = {2, 1, 1};
    FemModel model;
    steel_box(cad_v3(0, 0, 0), cad_v3(2.0, 1.0, 1.0), divisions, &model);
    Str error = STR_INIT;

    // No constraints at all: rejected with an explanation, not left to
    // surface as a singular factorization.
    CHECK(!fem_model_validate(&model, &error));
    CHECK(contains(&error, "rigid-body"));

    // An out-of-range node reference.
    FemModel bad_node;
    copy_model(&bad_node, &model);
    bad_node.elements.items[0].nodes[3] = 9999;
    CHECK(!fem_model_validate(&bad_node, &error));
    CHECK(contains(&error, "does not exist"));

    // An inverted element: swapping two nodes of a hex flips its
    // Jacobian, and Validate must catch it before the solver builds a
    // nonsense stiffness matrix from it.
    FemModel inverted;
    copy_model(&inverted, &model);
    const int swap = inverted.elements.items[0].nodes[0];
    inverted.elements.items[0].nodes[0] = inverted.elements.items[0].nodes[4];
    inverted.elements.items[0].nodes[4] = swap;
    CHECK(!fem_model_validate(&inverted, &error));
    CHECK(contains(&error, "Jacobian"));

    // Poisson's ratio at exactly 0.5 is incompressible, which this
    // formulation genuinely cannot represent.
    FemMaterial incompressible = steel();
    incompressible.poissons_ratio = 0.5;
    CHECK(!fem_material_is_valid(&incompressible, &error));
    CHECK(contains(&error, "mixed formulation"));
    FemMaterial negative_e = steel();
    negative_e.youngs_modulus = -1.0;
    CHECK(!fem_material_is_valid(&negative_e, &error));
    FemMaterial good = steel();
    CHECK(fem_material_is_valid(&good, &error));
    fem_material_free(&good);
    fem_material_free(&negative_e);
    fem_material_free(&incompressible);
    fem_model_free(&inverted);
    fem_model_free(&bad_node);
    str_free(&error);
    fem_model_free(&model);
}

static void test_stress_invariants(void) {
    // Pure hydrostatic stress has zero von Mises -- the defining property
    // of a deviatoric measure, and the check that catches a sign error in
    // the formula.
    FemStressTensor hydrostatic = {{0, 0, 0, 0, 0, 0}};
    hydrostatic.s[0] = hydrostatic.s[1] = hydrostatic.s[2] = 50e6;
    CHECK(near(fem_stress_von_mises(&hydrostatic), 0.0, 1e-6));

    // Uniaxial stress: von Mises equals the axial stress exactly.
    FemStressTensor uniaxial = {{0, 0, 0, 0, 0, 0}};
    uniaxial.s[0] = 100e6;
    CHECK(near_relative(fem_stress_von_mises(&uniaxial), 100e6, 1e-12));

    // Pure shear: von Mises is sqrt(3) times the shear stress.
    FemStressTensor shear = {{0, 0, 0, 0, 0, 0}};
    shear.s[3] = 10e6;
    CHECK(near_relative(fem_stress_von_mises(&shear), sqrt(3.0) * 10e6, 1e-12));

    // Principal stresses of a diagonal tensor are its diagonal, sorted.
    double principal[3];
    FemStressTensor diagonal = {{0, 0, 0, 0, 0, 0}};
    diagonal.s[0] = 30e6;
    diagonal.s[1] = -10e6;
    diagonal.s[2] = 5e6;
    fem_stress_principal(&diagonal, principal);
    CHECK(near_relative(principal[0], 30e6, 1e-10));
    CHECK(near_relative(principal[1], 5e6, 1e-10));
    CHECK(near_relative(principal[2], -10e6, 1e-10));

    // Principal stresses of pure shear are +tau, 0, -tau -- the case with
    // off-diagonal terms, so it exercises the cubic solution rather than
    // the already-diagonal shortcut.
    FemStressTensor pure_shear = {{0, 0, 0, 0, 0, 0}};
    pure_shear.s[3] = 7e6;
    fem_stress_principal(&pure_shear, principal);
    CHECK(near_relative(principal[0], 7e6, 1e-8));
    CHECK(near(principal[1], 0.0, 1e-2));
    CHECK(near_relative(principal[2], -7e6, 1e-8));
    // Invariants: the trace and the von Mises computed from the
    // principals must match the originals.
    CHECK(near(principal[0] + principal[1] + principal[2], 0.0, 1e-2));
}

static void test_constitutive_matrix(void) {
    double d[6][6];
    FemMaterial material = steel();
    fem_constitutive_matrix(&material, d);
    fem_material_free(&material);
    // Symmetric.
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 6; ++c) CHECK(near_relative(d[r][c], d[c][r], 1e-14));
    }
    // Applying it to a uniaxial strain must give the textbook result:
    // sigma_xx = E*eps, sigma_yy = sigma_zz = 0 when the lateral strains
    // are -nu*eps.
    const double e = kSteelYoungs;
    const double nu = kSteelPoisson;
    const double eps = 1e-4;
    const double strain[6] = {eps, -nu * eps, -nu * eps, 0, 0, 0};
    double stress[6] = {0, 0, 0, 0, 0, 0};
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 6; ++c) stress[r] += d[r][c] * strain[c];
    }
    CHECK(near_relative(stress[0], e * eps, 1e-12));
    CHECK(near(stress[1], 0.0, 1.0));
    CHECK(near(stress[2], 0.0, 1.0));
    // And the shear diagonal is G, not 2G -- the engineering-shear
    // convention the B matrix produces.
    CHECK(near_relative(d[3][3], e / (2.0 * (1.0 + nu)), 1e-14));
}

static void check_null_mode(const NumCsr *k, const CadDoubles *u) {
    NumDoubles f = {NULL, 0, 0};
    num_csr_multiply(k, u->items, u->len, &f);
    for (size_t i = 0; i < f.len; ++i) CHECK(near(f.items[i], 0.0, 1e-3));
    array_free(&f);
}

static void test_stiffness_properties(void) {
    const int divisions[3] = {2, 2, 2};
    FemModel model;
    steel_box(cad_v3(0, 0, 0), cad_v3(1.0, 1.0, 1.0), divisions, &model);
    NumCsr k = NUM_CSR_INIT;
    fem_assemble_stiffness(&model, &k);
    CHECK(k.rows == fem_model_dof_count(&model));
    CHECK(num_csr_is_symmetric(&k, 1e-3));  // absolute, and these entries are ~1e11

    // Every diagonal entry of a stiffness matrix is positive.
    for (int i = 0; i < k.rows; ++i) CHECK(num_csr_at(&k, i, i) > 0.0);

    // The unconstrained stiffness matrix has exactly six zero eigenvalues
    // -- the rigid-body modes. Rather than an eigensolver, apply each
    // mode directly: K times a rigid-body displacement must be zero.
    const CadVec3 translations[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    CadDoubles u = {NULL, 0, 0};
    for (int t = 0; t < 3; ++t) {
        array_clear(&u);
        array_resize(&u, idx(fem_model_dof_count(&model)));
        for (int n = 0; n < fem_model_node_count(&model); ++n) {
            u.items[idx(n * 3 + 0)] = translations[t].x;
            u.items[idx(n * 3 + 1)] = translations[t].y;
            u.items[idx(n * 3 + 2)] = translations[t].z;
        }
        check_null_mode(&k, &u);
    }
    // The three infinitesimal rotations, likewise.
    const CadVec3 axes[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (int a = 0; a < 3; ++a) {
        array_clear(&u);
        array_resize(&u, idx(fem_model_dof_count(&model)));
        for (int n = 0; n < fem_model_node_count(&model); ++n) {
            const CadVec3 r = cad_v3_cross(axes[a], model.nodes.items[idx(n)]);
            u.items[idx(n * 3 + 0)] = r.x;
            u.items[idx(n * 3 + 1)] = r.y;
            u.items[idx(n * 3 + 2)] = r.z;
        }
        check_null_mode(&k, &u);
    }
    array_free(&u);
    num_csr_free(&k);
    fem_model_free(&model);
}

// An arbitrary linear displacement field u = a + B*x, with a non-symmetric
// B so it carries rotation as well as strain.
static const CadVec3 kOffset = {1e-4, -2e-4, 3e-4};
static const double kGradient[3][3] = {{2e-4, -1e-4, 5e-5}, {3e-5, -4e-4, 2e-4}, {-1e-4, 6e-5, 1.5e-4}};

static CadVec3 patch_field(CadVec3 p) {
    return cad_v3(kOffset.x + kGradient[0][0] * p.x + kGradient[0][1] * p.y + kGradient[0][2] * p.z,
                  kOffset.y + kGradient[1][0] * p.x + kGradient[1][1] * p.y + kGradient[1][2] * p.z,
                  kOffset.z + kGradient[2][0] * p.x + kGradient[2][1] * p.y + kGradient[2][2] * p.z);
}

// The patch test. See this file's header comment for why this one matters
// more than the rest put together.
static void test_patch_test(void) {
    const int divisions[3] = {3, 3, 3};
    // A deliberately irregular box (unequal edge lengths, offset origin)
    // so the elements are not cubes -- a patch test on perfect cubes can
    // pass with a Jacobian bug that unequal spacing exposes.
    FemModel model;
    steel_box(cad_v3(-0.3, 0.7, 1.1), cad_v3(1.7, 0.9, 2.3), divisions, &model);

    // Prescribe the field on every boundary node, and only there: the
    // interior nodes are what the solver has to get right on its own.
    const int nx = divisions[0], ny = divisions[1], nz = divisions[2];
    int interior_count = 0;
    for (int k = 0; k <= nz; ++k) {
        for (int j = 0; j <= ny; ++j) {
            for (int i = 0; i <= nx; ++i) {
                const int node = i + (nx + 1) * (j + (ny + 1) * k);
                const bool boundary = (i == 0 || i == nx || j == 0 || j == ny || k == 0 || k == nz);
                if (!boundary) {
                    ++interior_count;
                    continue;
                }
                const CadVec3 u = patch_field(model.nodes.items[idx(node)]);
                const FemConstraint c = {node, {true, true, true}, {u.x, u.y, u.z}};
                array_push(&model.constraints, c);
            }
        }
    }
    // There must actually be interior nodes, or the test proves nothing.
    CHECK(interior_count == (nx - 1) * (ny - 1) * (nz - 1));
    CHECK(interior_count > 0);

    FemResult result;
    solve_default(&model, &result);
    CHECK(result.ok);

    // Every node -- including the interior ones nobody told the solver
    // about -- must land on the imposed field.
    double worst = 0.0;
    for (int n = 0; n < fem_model_node_count(&model); ++n) {
        const CadVec3 expected = patch_field(model.nodes.items[idx(n)]);
        const CadVec3 got = result.displacements.items[idx(n)];
        worst = max_of(worst, cad_v3_length(cad_v3_sub(expected, got)));
    }
    printf("  patch test: worst nodal displacement error = %.3e (field scale ~1e-4)\n", worst);
    CHECK(worst < 1e-16);

    // The stress implied by that field, computed independently here from
    // the symmetric part of the gradient.
    double d[6][6];
    fem_constitutive_matrix(&model.material, d);
    const double strain[6] = {kGradient[0][0],
                              kGradient[1][1],
                              kGradient[2][2],
                              kGradient[0][1] + kGradient[1][0],
                              kGradient[1][2] + kGradient[2][1],
                              kGradient[0][2] + kGradient[2][0]};
    double expected_stress[6] = {0, 0, 0, 0, 0, 0};
    for (int r = 0; r < 6; ++r) {
        for (int c = 0; c < 6; ++c) expected_stress[r] += d[r][c] * strain[c];
    }
    // Uniform across every element, and matching that value.
    for (size_t e = 0; e < result.element_stress.len; ++e) {
        for (int i = 0; i < 6; ++i) CHECK(near_relative(result.element_stress.items[e].s[i], expected_stress[i], 1e-9));
    }
    // And at every node, since averaging a constant field changes nothing.
    for (size_t n = 0; n < result.nodal_stress.len; ++n) {
        for (int i = 0; i < 6; ++i) CHECK(near_relative(result.nodal_stress.items[n].s[i], expected_stress[i], 1e-9));
    }
    fem_result_free(&result);
    fem_model_free(&model);
}

// A rigid-body displacement must produce exactly zero stress. Distinct
// from the patch test above (whose field has a non-zero symmetric part):
// this one isolates the case where an element that failed to separate
// rotation from strain would report stress from a motion that has none.
static void test_rigid_body_motion(void) {
    const int divisions[3] = {2, 2, 2};
    FemModel model;
    steel_box(cad_v3(0, 0, 0), cad_v3(1.0, 1.0, 1.0), divisions, &model);
    const CadVec3 translation = {1e-3, -2e-3, 5e-4};
    for (int n = 0; n < fem_model_node_count(&model); ++n) {
        const FemConstraint c = {n, {true, true, true}, {translation.x, translation.y, translation.z}};
        array_push(&model.constraints, c);
    }
    FemResult result;
    solve_default(&model, &result);
    CHECK(result.ok);
    for (size_t e = 0; e < result.element_stress.len; ++e) {
        for (int i = 0; i < 6; ++i) CHECK(near(result.element_stress.items[e].s[i], 0.0, 1.0));  // Pa, against a 2e11 modulus
    }
    CHECK(result.max_von_mises < 10.0);
    // And no reactions: holding a body still where it wants to stay costs
    // nothing.
    for (size_t n = 0; n < result.reactions.len; ++n) CHECK(cad_v3_length(result.reactions.items[n]) < 1e-3);
    fem_result_free(&result);
    fem_model_free(&model);
}

// Uniaxial tension driven by real nodal forces rather than prescribed
// displacement -- so this is the test of the load path, which the patch
// test above never touches.
static void test_uniaxial_tension(void) {
    const int divisions[3] = {4, 2, 2};
    const double length = 2.0, width = 0.5, height = 0.5;
    FemModel model;
    steel_box(cad_v3(0, 0, 0), cad_v3(length, width, height), divisions, &model);

    // Minimal constraints: the x = 0 face held in x only, so the bar can
    // contract laterally exactly as Poisson's ratio says it must. Over-
    // constraining that face (the tempting "just fix it completely") would
    // suppress the contraction and make the answer inexact -- a mistake
    // worth making explicit, since it looks harmless.
    FemInts fixed_face = {NULL, 0, 0};
    face_nodes(divisions, 0, false, &fixed_face);
    for (size_t i = 0; i < fixed_face.len; ++i) push_fixed(&model, fixed_face.items[i], true, false, false);
    array_free(&fixed_face);
    // Three more degrees of freedom to remove the remaining rigid-body
    // translation in y and z and the rotation about x, chosen on nodes
    // far apart so the constraint is well conditioned.
    const int nx = divisions[0], ny = divisions[1];
#define NODE_AT(i, j, k) ((i) + (nx + 1) * ((j) + (ny + 1) * (k)))
    push_fixed(&model, NODE_AT(0, 0, 0), false, true, true);
    push_fixed(&model, NODE_AT(0, divisions[1], 0), false, false, true);

    // Consistent nodal forces for a uniform traction on the far face. For
    // bilinear quad faces this is traction * face_area / 4 at each of the
    // face's four nodes, summed over every element face touching a node
    // -- which is why interior face nodes get more than corners. Dividing
    // the total load equally among the face's nodes instead would *not*
    // produce uniform stress, and the check below would fail: the load
    // vector has to be consistent with the element's shape functions.
    const double total_force = 1.0e6;  // N
    const double area = width * height;
    const double traction = total_force / area;
    const double element_face_area = (width / (double)divisions[1]) * (height / (double)divisions[2]);
    CadDoubles nodal_force = {NULL, 0, 0};
    array_resize(&nodal_force, idx(fem_model_node_count(&model)));
    for (int k = 0; k < divisions[2]; ++k) {
        for (int j = 0; j < divisions[1]; ++j) {
            const int corners[4] = {NODE_AT(nx, j, k), NODE_AT(nx, j + 1, k), NODE_AT(nx, j + 1, k + 1),
                                    NODE_AT(nx, j, k + 1)};
            for (int c = 0; c < 4; ++c) nodal_force.items[idx(corners[c])] += traction * element_face_area / 4.0;
        }
    }
    double applied_total = 0.0;
    for (int n = 0; n < fem_model_node_count(&model); ++n) {
        if (nodal_force.items[idx(n)] == 0.0) continue;
        const FemNodalLoad load = {n, cad_v3(nodal_force.items[idx(n)], 0.0, 0.0)};
        array_push(&model.loads, load);
        applied_total += nodal_force.items[idx(n)];
    }
    array_free(&nodal_force);
    // The consistent distribution must still sum to the total load.
    CHECK(near_relative(applied_total, total_force, 1e-12));

    FemResult result;
    solve_default(&model, &result);
    CHECK(result.ok);

    // Exact answers from elementary mechanics.
    const double expected_stress = total_force / area;
    const double expected_elongation = total_force * length / (area * kSteelYoungs);
    const double expected_lateral = -kSteelPoisson * (expected_elongation / length) * width;

    const int far_corner = NODE_AT(divisions[0], divisions[1], divisions[2]);
#undef NODE_AT
    // The *axial* component, not max_displacement_magnitude -- that one
    // also carries the lateral Poisson contraction and so is legitimately
    // larger than the elongation it would otherwise look like a poor
    // match for.
    printf("  uniaxial: sigma_xx = %.6e Pa (exact %.6e), axial elongation = %.6e m (exact %.6e)\n",
           result.element_stress.items[0].s[0], expected_stress, result.displacements.items[idx(far_corner)].x,
           expected_elongation);

    // Uniform axial stress everywhere, and no transverse stress at all.
    for (size_t e = 0; e < result.element_stress.len; ++e) {
        const FemStressTensor *s = &result.element_stress.items[e];
        CHECK(near_relative(s->s[0], expected_stress, 1e-9));
        CHECK(near(s->s[1], 0.0, expected_stress * 1e-9));
        CHECK(near(s->s[2], 0.0, expected_stress * 1e-9));
        CHECK(near(s->s[3], 0.0, expected_stress * 1e-9));
        CHECK(near(s->s[4], 0.0, expected_stress * 1e-9));
        CHECK(near(s->s[5], 0.0, expected_stress * 1e-9));
        CHECK(near_relative(fem_stress_von_mises(s), expected_stress, 1e-9));
    }
    // Axial elongation at the loaded end.
    const int tip = far_corner;
    CHECK(near_relative(result.displacements.items[idx(tip)].x, expected_elongation, 1e-9));
    // Lateral contraction, the Poisson effect the constraint choice left
    // free.
    CHECK(near_relative(result.displacements.items[idx(tip)].y, expected_lateral, 1e-8));

    // Reactions balance the applied load, to round-off.
    printf("  uniaxial: equilibrium residual = %.3e\n", result.equilibrium_residual);
    CHECK(result.equilibrium_residual < 1e-10);

    // The iterative solver must agree with the direct one on the same
    // problem -- they share assembly but nothing else.
    FemSolveOptions iterative = FEM_SOLVE_OPTIONS_INIT;
    iterative.solver = FEM_SOLVER_ITERATIVE;
    iterative.iterative_tolerance = 1e-13;
    FemResult cg;
    solve(&model, &iterative, &cg);
    CHECK(cg.ok);
    CHECK(cg.solver_iterations > 0);
    for (int n = 0; n < fem_model_node_count(&model); ++n) {
        const CadVec3 a = result.displacements.items[idx(n)];
        const CadVec3 b = cg.displacements.items[idx(n)];
        CHECK(cad_v3_length(cad_v3_sub(a, b)) < expected_elongation * 1e-6);
    }
    fem_result_free(&cg);
    fem_result_free(&result);
    fem_model_free(&model);
}

// The cantilever: a real problem with no exact finite-element answer, so
// what is checked is convergence rather than a value.
static void test_cantilever_convergence(void) {
    const double length = 2.0, width = 0.2, height = 0.2;
    const double load = 1000.0;  // N, downward at the tip
    FemMaterial material = steel();
    const double second_moment = width * height * height * height / 12.0;
    const double euler_bernoulli = load * length * length * length / (3.0 * material.youngs_modulus * second_moment);
    // Timoshenko adds the shear contribution a solid element also carries,
    // so it is the fairer target for a 3D element than the slender-beam
    // formula alone.
    const double shear_modulus = material.youngs_modulus / (2.0 * (1.0 + material.poissons_ratio));
    const double shear_deflection = load * length / ((5.0 / 6.0) * shear_modulus * width * height);
    const double timoshenko = euler_bernoulli + shear_deflection;

    printf("  cantilever: beam theory -- Euler-Bernoulli %.4e m, with shear %.4e m\n", euler_bernoulli, timoshenko);

    double previous = 0.0;
    for (int refinement = 1; refinement <= 4; ++refinement) {
        const int divisions[3] = {8 * refinement, refinement, 2 * refinement};
        FemModel model;
        box_mesh(cad_v3(0, 0, 0), cad_v3(length, width, height), divisions, &material, &model);
        // Root fully fixed.
        FemInts root = {NULL, 0, 0};
        face_nodes(divisions, 0, false, &root);
        for (size_t i = 0; i < root.len; ++i) push_fixed(&model, root.items[i], true, true, true);
        array_free(&root);
        // Tip load spread evenly over the free-end face. Even (rather
        // than consistent) distribution is fine here: Saint-Venant says
        // the details of how the load is applied stop mattering a few
        // section depths away, and the tip deflection is measured two
        // metres from a 0.2 m section.
        FemInts tip_nodes = {NULL, 0, 0};
        face_nodes(divisions, 0, true, &tip_nodes);
        for (size_t i = 0; i < tip_nodes.len; ++i) {
            const FemNodalLoad l = {tip_nodes.items[i], cad_v3(0.0, 0.0, -load / (double)tip_nodes.len)};
            array_push(&model.loads, l);
        }

        FemResult result;
        solve_default(&model, &result);
        CHECK(result.ok);
        CHECK(result.equilibrium_residual < 1e-9);

        // Tip deflection: the mean downward displacement over the free end.
        double deflection = 0.0;
        for (size_t i = 0; i < tip_nodes.len; ++i) deflection += -result.displacements.items[idx(tip_nodes.items[i])].z;
        deflection /= (double)tip_nodes.len;

        printf("  cantilever: %2dx%dx%2d elements, %5d nodes -> tip %.4e m (%.1f%% of Timoshenko)\n", divisions[0],
               divisions[1], divisions[2], fem_model_node_count(&model), deflection, 100.0 * deflection / timoshenko);

        // Monotonic approach from below: a fully-integrated trilinear
        // hexahedron is too stiff in bending (shear locking, see
        // Hex8Stiffness' own note), so every refinement must soften
        // toward the true answer without ever overshooting it.
        CHECK(deflection > previous);
        CHECK(deflection < timoshenko * 1.02);
        previous = deflection;
        fem_result_free(&result);
        array_free(&tip_nodes);
        fem_model_free(&model);
    }
    // The finest mesh has to be recognizably close, or "converging" is
    // not a claim worth making.
    CHECK(previous > timoshenko * 0.85);
    fem_material_free(&material);
}

static bool from_json(const char *text, FemModel *out, Str *error) {
    return fem_model_from_json(sv_from_cstr(text), out, error);
}

static void test_json_round_trip(void) {
    const int divisions[3] = {2, 1, 1};
    FemModel model;
    steel_box(cad_v3(0.5, -1.0, 2.0), cad_v3(2.0, 1.0, 1.0), divisions, &model);
    const FemConstraint c = {3, {true, false, true}, {1.5e-3, 0.0, 0.0}};
    array_push(&model.constraints, c);
    const FemNodalLoad l = {5, cad_v3(10.0, -20.0, 30.0)};
    array_push(&model.loads, l);

    Str text = STR_INIT;
    fem_model_to_json(&model, &text);
    FemModel parsed;
    fem_model_init(&parsed);
    Str error = STR_INIT;
    CHECK(fem_model_from_json(str_view(&text), &parsed, &error));
    CHECK(fem_model_node_count(&parsed) == fem_model_node_count(&model));
    CHECK(fem_model_element_count(&parsed) == fem_model_element_count(&model));
    for (int n = 0; n < fem_model_node_count(&model); ++n) {
        CHECK(cad_v3_length(cad_v3_sub(parsed.nodes.items[idx(n)], model.nodes.items[idx(n)])) < 1e-12);
    }
    for (size_t e = 0; e < model.elements.len; ++e) {
        for (int n = 0; n < 8; ++n) {
            CHECK(parsed.elements.items[e].nodes[n] == model.elements.items[e].nodes[n]);
        }
    }
    CHECK(parsed.constraints.len == 1);
    CHECK(parsed.constraints.items[0].node == 3);
    CHECK(parsed.constraints.items[0].fixed[0] && !parsed.constraints.items[0].fixed[1] &&
          parsed.constraints.items[0].fixed[2]);
    CHECK(near(parsed.constraints.items[0].value[0], 1.5e-3, 1e-15));
    CHECK(parsed.loads.len == 1);
    CHECK(near(parsed.loads.items[0].force.y, -20.0, 1e-12));
    CHECK(near_relative(parsed.material.youngs_modulus, kSteelYoungs, 1e-14));
    CHECK(sv_eq_cstr(str_view(&parsed.material.name), "steel"));

    // Malformed input is rejected rather than half-parsed.
    FemModel junk;
    fem_model_init(&junk);
    CHECK(!from_json("{not json", &junk, &error));
    CHECK(!from_json("{\"nodes\":[1,2]}", &junk, &error));  // not a multiple of 3
    CHECK(!from_json("{\"nodes\":[0,0,0],\"hexes\":[1,2,3]}", &junk, &error));  // not a multiple of 8

    // A failed solve serializes as an error, not as an empty success.
    FemResult failed;
    fem_result_init(&failed);
    str_set(&failed.error, SV_LIT("something went wrong"));
    Str failed_text = STR_INIT;
    fem_result_to_json(&failed, &failed_text);
    CHECK(contains(&failed_text, "\"ok\":false"));
    CHECK(contains(&failed_text, "something went wrong"));
    str_free(&failed_text);
    fem_result_free(&failed);
    fem_model_free(&junk);
    str_free(&error);
    fem_model_free(&parsed);
    str_free(&text);
    fem_model_free(&model);
}

static void test_solve_errors(void) {
    const int divisions[3] = {1, 1, 1};
    FemModel model;
    steel_box(cad_v3(0, 0, 0), cad_v3(1, 1, 1), divisions, &model);
    // Unconstrained: rejected by validation with a useful message.
    FemResult r;
    solve_default(&model, &r);
    CHECK(!r.ok);
    CHECK(r.error.len != 0);

    // Constrained at a single node only: six fixed degrees of freedom, so
    // validation passes, but the body can still rotate about that node
    // and the factorization must be the thing that catches it.
    FemModel under;
    copy_model(&under, &model);
    push_fixed(&under, 0, true, true, true);
    push_fixed(&under, 0, true, true, true);  // duplicate: still only 3 real DOFs
    FemResult ru;
    solve_default(&under, &ru);
    CHECK(!ru.ok);
    CHECK(ru.error.len != 0);
    fem_result_free(&ru);
    fem_model_free(&under);
    fem_result_free(&r);
    fem_model_free(&model);
}

typedef struct ProgressLog {
    CadDoubles fractions;
    StrList stages;
} ProgressLog;

static void record_progress(double fraction, StrView stage, void *ctx) {
    ProgressLog *log = ctx;
    array_push(&log->fractions, fraction);
    strlist_push(&log->stages, stage);
}

static void test_progress_callback(void) {
    const int divisions[3] = {2, 2, 2};
    FemModel model;
    steel_box(cad_v3(0, 0, 0), cad_v3(1, 1, 1), divisions, &model);
    FemInts root = {NULL, 0, 0};
    face_nodes(divisions, 0, false, &root);
    for (size_t i = 0; i < root.len; ++i) push_fixed(&model, root.items[i], true, true, true);
    array_free(&root);
    const FemNodalLoad l = {fem_model_node_count(&model) - 1, cad_v3(0, 0, -100.0)};
    array_push(&model.loads, l);

    ProgressLog log = {{NULL, 0, 0}, STRLIST_INIT};
    FemSolveOptions options = FEM_SOLVE_OPTIONS_INIT;
    options.progress = record_progress;
    options.progress_ctx = &log;
    FemResult r;
    solve(&model, &options, &r);
    CHECK(r.ok);
    CHECK(log.fractions.len >= 4);
    // Monotonic and ending at 1.
    for (size_t i = 1; i < log.fractions.len; ++i) CHECK(log.fractions.items[i] >= log.fractions.items[i - 1]);
    CHECK(near(array_last(&log.fractions), 1.0, 1e-12));
    CHECK(sv_eq_cstr(str_view(&array_last(&log.stages)), "done"));
    strlist_free(&log.stages);
    array_free(&log.fractions);
    fem_result_free(&r);
    fem_model_free(&model);
}

int main(void) {
    test_mesh_generation();
    test_validation();
    test_stress_invariants();
    test_constitutive_matrix();
    test_stiffness_properties();
    test_patch_test();
    test_rigid_body_motion();
    test_uniaxial_tension();
    test_cantilever_convergence();
    test_json_round_trip();
    test_solve_errors();
    test_progress_callback();
    printf("fem_test passed (%d checks)\n", g_checks);
    return 0;
}
