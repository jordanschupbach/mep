// Part J.1: result fields and stress recovery, verified.

#include "fem_result.h"

#include "fem_elem.h"
#include "fem_static.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mt19937.h"
#include "base/str.h"

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what, int line) {
    ++checks;
    if (ok) return;
    fflush(stdout);
    printf("CHECK FAILED: %s at %s:%d\n", what, __FILE__, line);
    ++failures;
}

#define CHECK(x) check((x), #x, __LINE__)

static size_t idx(int i) { return (size_t)i; }

static bool near(double a, double b, double tolerance) { return fabs(a - b) <= tolerance; }

// std::max / std::min: the first unless the second is strictly larger
// (smaller).
static double max_of(double a, double b) { return a < b ? b : a; }
static double min_of(double a, double b) { return b < a ? b : a; }

static const double kPi = 3.14159265358979323846;
static const double kE = 1.0;
static const double kNu = 0.3;
static double mu(void) { return kE / (2.0 * (1.0 + kNu)); }

// --- A field whose stress is writable in closed form -----------------------
//
// The same divergence-free curl field Part H.6's manufactured solution
// uses, and it is here for a different reason. THIS TEST DOES NOT SOLVE
// ANYTHING. It sets the nodal displacements to the exact field's values
// and asks the recovery what stress it makes of them, which separates the
// recovery's own error from the solver's completely: any discrepancy is
// the interpolation and the recovery and nothing else. A test that solved
// first would be measuring the sum of two errors and attributing it to
// one of them.
static CadVec3 exact(CadVec3 p) {
    const double sx = sin(kPi * p.x), sy = sin(kPi * p.y), sz = sin(kPi * p.z);
    const double cx = cos(kPi * p.x), cy = cos(kPi * p.y);
    return cad_v3(kPi * sx * cy * sz, -kPi * cx * sy * sz, 0.0);
}

// Divergence-free, so the trace of the strain vanishes and the stress is
// simply twice the shear modulus times it -- no Lame term at all.
static FemStressTensor exact_stress(CadVec3 p) {
    const double sx = sin(kPi * p.x), sy = sin(kPi * p.y), sz = sin(kPi * p.z);
    const double cx = cos(kPi * p.x), cy = cos(kPi * p.y), cz = cos(kPi * p.z);
    const double k = kPi * kPi;
    const double kMu = mu();
    FemStressTensor out;
    out.s[0] = 2.0 * kMu * k * cx * cy * sz;
    out.s[1] = -2.0 * kMu * k * cx * cy * sz;
    out.s[2] = 0.0;
    out.s[3] = 0.0;
    out.s[4] = -kMu * k * cx * sy * cz;
    out.s[5] = kMu * k * sx * cy * cz;
    return out;
}

// --- Meshes ----------------------------------------------------------------

static void push_element(FemAnalysisModel *model, FemElementShape shape, const int *nodes, int count) {
    FemBoundElement element = {shape, {NULL, 0, 0}, 0};
    for (int i = 0; i < count; ++i) array_push(&element.nodes, nodes[i]);
    array_push(&model->elements, element);
}

static uint64_t edge_key(int u, int v) {
    const int a = u < v ? u : v;
    const int b = u < v ? v : u;
    return ((uint64_t)(uint32_t)a << 32) | (uint64_t)(uint32_t)b;
}

// The caller frees it (fem_analysis_model_free).
static void cube(FemElementShape shape, int m, bool distort, FemAnalysisModel *model) {
    fem_analysis_model_init(model);
    FemStudyMaterial material;
    fem_study_material_init(&material);
    fem_material_curve_constant(kE, &material.youngs_modulus);
    fem_material_curve_constant(kNu, &material.poissons_ratio);
    array_push(&model->materials, material);

    const int side = m + 1;
    for (int k = 0; k < side; ++k) {
        for (int j = 0; j < side; ++j) {
            for (int i = 0; i < side; ++i) {
                CadVec3 p = cad_v3((double)i / m, (double)j / m, (double)k / m);
                // AN UNDISTORTED MESH IS THE EASY CASE AND HIDES THINGS.
                // On a regular grid the isoparametric map is affine, the
                // Jacobian is constant, and an extrapolation that got the
                // reference coordinates confused would still work. Moving
                // the interior nodes breaks all three.
                const bool interior = i > 0 && i < m && j > 0 && j < m && k > 0 && k < m;
                if (distort && interior) {
                    const double d = 0.22 / m;
                    p.x += d * sin(3.0 * p.y + 1.0);
                    p.y += d * sin(3.0 * p.z + 2.0);
                    p.z += d * sin(3.0 * p.x + 3.0);
                }
                array_push(&model->nodes, p);
            }
        }
    }
#define AT(i, j, k) (((k) * side + (j)) * side + (i))
    for (int k = 0; k < m; ++k) {
        for (int j = 0; j < m; ++j) {
            for (int i = 0; i < m; ++i) {
                const int h[8] = {AT(i, j, k),         AT(i + 1, j, k),
                                  AT(i + 1, j + 1, k), AT(i, j + 1, k),
                                  AT(i, j, k + 1),     AT(i + 1, j, k + 1),
                                  AT(i + 1, j + 1, k + 1), AT(i, j + 1, k + 1)};
                if (shape == FEM_SHAPE_HEX8 || shape == FEM_SHAPE_HEX20) {
                    push_element(model, FEM_SHAPE_HEX8, h, 8);
                    continue;
                }
                const int split[6][4] = {{h[0], h[1], h[2], h[6]}, {h[0], h[2], h[3], h[6]},
                                         {h[0], h[3], h[7], h[6]}, {h[0], h[7], h[4], h[6]},
                                         {h[0], h[4], h[5], h[6]}, {h[0], h[5], h[1], h[6]}};
                for (int t = 0; t < 6; ++t) push_element(model, FEM_SHAPE_TET4, split[t], 4);
            }
        }
    }
#undef AT
    if (shape != FEM_SHAPE_TET10 && shape != FEM_SHAPE_HEX20) return;

    static const int tet_edges[6][2] = {{0, 1}, {1, 2}, {0, 2}, {0, 3}, {1, 3}, {2, 3}};
    // The order the element library's own mid-side nodes follow its
    // corners. Getting it wrong builds a hex that is inside out at half
    // its quadrature points, which is what happened and is why this is a
    // copy of that table rather than a plausible-looking one.
    static const int hex_edges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {0, 4}, {1, 5},
                                         {2, 6}, {3, 7}, {4, 5}, {5, 6}, {6, 7}, {7, 4}};
    const int edge_count = shape == FEM_SHAPE_TET10 ? 6 : 12;
    IntMap middles;
    intmap_init(&middles, sizeof(int));
    for (size_t at = 0; at < model->elements.len; ++at) {
        FemBoundElement *element = &model->elements.items[at];
        int corners[8];
        const size_t corner_count = element->nodes.len;
        memcpy(corners, element->nodes.items, corner_count * sizeof *corners);
        element->shape = shape;
        for (int e = 0; e < edge_count; ++e) {
            const int a = shape == FEM_SHAPE_TET10 ? tet_edges[e][0] : hex_edges[e][0];
            const int b = shape == FEM_SHAPE_TET10 ? tet_edges[e][1] : hex_edges[e][1];
            const int u = corners[idx(a)];
            const int v = corners[idx(b)];
            const uint64_t key = edge_key(u, v);
            const int *found = intmap_get(&middles, key);
            if (found != NULL) {
                array_push(&element->nodes, *found);
                continue;
            }
            const int index = fem_analysis_model_node_count(model);
            const CadVec3 mid = cad_v3_scale(cad_v3_add(model->nodes.items[idx(u)], model->nodes.items[idx(v)]), 0.5);
            array_push(&model->nodes, mid);
            *(int *)intmap_put(&middles, key, NULL) = index;
            array_push(&element->nodes, index);
        }
    }
    intmap_free(&middles);
}

// The caller frees it (array_free).
static CadDoubles sample_exact(const FemAnalysisModel *model) {
    CadDoubles out = {NULL, 0, 0};
    array_resize(&out, idx(fem_analysis_model_node_count(model) * 3));
    for (size_t i = 0; i < out.len; ++i) out.items[i] = 0.0;
    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        const CadVec3 u = exact(model->nodes.items[idx(node)]);
        out.items[idx(node * 3 + 0)] = u.x;
        out.items[idx(node * 3 + 1)] = u.y;
        out.items[idx(node * 3 + 2)] = u.z;
    }
    return out;
}

static double frobenius(const FemStressTensor *a, const FemStressTensor *b) {
    double sum = 0.0;
    for (int i = 0; i < 3; ++i) sum += (a->s[i] - b->s[i]) * (a->s[i] - b->s[i]);
    for (int i = 3; i < 6; ++i) sum += 2.0 * (a->s[i] - b->s[i]) * (a->s[i] - b->s[i]);
    return sqrt(sum);
}

static bool recover(const FemAnalysisModel *model, const CadDoubles *displacement, FemRecovery how,
                    FemStressField *field, Str *error) {
    memset(field, 0, sizeof *field);
    return fem_recover_stress(model, displacement->items, displacement->len, how, field, error);
}

static bool on_the_surface(CadVec3 p) {
    return p.x <= 1e-12 || p.x >= 1.0 - 1e-12 || p.y <= 1e-12 || p.y >= 1.0 - 1e-12 || p.z <= 1e-12 ||
           p.z >= 1.0 - 1e-12;
}

static FemStressTensor zero_tensor(void) {
    FemStressTensor s;
    for (int i = 0; i < 6; ++i) s.s[i] = 0.0;
    return s;
}

// --- Invariants ------------------------------------------------------------

static void test_invariants(void) {
    printf("stress invariants against their closed forms:\n");
    {
        // Uniaxial tension: the one state where every criterion agrees,
        // which is exactly why every strength is quoted in it.
        FemStressTensor s = zero_tensor();
        s.s[0] = 250.0;
        const FemStressInvariants at = fem_invariants(&s);
        CHECK(near(at.principal[0], 250.0, 1e-12));
        CHECK(near(at.principal[1], 0.0, 1e-12));
        CHECK(near(at.principal[2], 0.0, 1e-12));
        CHECK(near(at.von_mises, 250.0, 1e-12));
        CHECK(near(at.tresca, 250.0, 1e-12));
        CHECK(near(at.hydrostatic, 250.0 / 3.0, 1e-12));
        CHECK(near(at.triaxiality, 1.0 / 3.0, 1e-12));
        printf("  uniaxial 250: von Mises %.6f, Tresca %.6f, triaxiality %.6f\n", at.von_mises, at.tresca,
               at.triaxiality);
    }
    {
        // Pure shear: where the two ductile criteria disagree most, by
        // exactly 2/sqrt(3).
        FemStressTensor s = zero_tensor();
        s.s[3] = 100.0;
        const FemStressInvariants at = fem_invariants(&s);
        CHECK(near(at.principal[0], 100.0, 1e-10));
        CHECK(near(at.principal[1], 0.0, 1e-10));
        CHECK(near(at.principal[2], -100.0, 1e-10));
        CHECK(near(at.von_mises, 100.0 * sqrt(3.0), 1e-10));
        CHECK(near(at.tresca, 200.0, 1e-10));
        CHECK(near(at.hydrostatic, 0.0, 1e-12));
        CHECK(near(at.triaxiality, 0.0, 1e-12));
        printf("  pure shear 100: Tresca over von Mises %.9f (2/sqrt3 is %.9f)\n", at.tresca / at.von_mises,
               2.0 / sqrt(3.0));
        CHECK(near(at.tresca / at.von_mises, 2.0 / sqrt(3.0), 1e-12));
    }
    {
        // Hydrostatic: von Mises is blind to it, and that blindness is
        // the criterion's content rather than a limitation of this code.
        FemStressTensor s = zero_tensor();
        s.s[0] = s.s[1] = s.s[2] = -1e9;
        const FemStressInvariants at = fem_invariants(&s);
        CHECK(near(at.von_mises, 0.0, 1e-6));
        CHECK(near(at.tresca, 0.0, 1e-6));
        CHECK(near(at.hydrostatic, -1e9, 1e-3));
        CHECK(at.triaxiality == 0.0);
        printf("  a gigapascal of pressure: von Mises %.3e, hydrostatic %.3e\n", at.von_mises, at.hydrostatic);
    }

    // THE INVARIANTS ARE INVARIANTS, which is a property the closed forms
    // above cannot test because they are all aligned with the axes. Over
    // random tensors: the principal values must reproduce all three
    // characteristic coefficients of the tensor they came from, and the
    // ratio of the two ductile criteria must stay inside [1, 2/sqrt(3)]
    // -- a bound that follows from the geometry of the two surfaces and
    // has nothing to do with how either is computed here.
    Mt19937 rng;
    mt19937_seed(&rng, 20260925u);
    double worst_trace = 0.0, worst_second = 0.0, worst_determinant = 0.0;
    double lowest_ratio = 1e9, highest_ratio = 0.0;
    for (int trial = 0; trial < 20000; ++trial) {
        FemStressTensor s = zero_tensor();
        for (int i = 0; i < 6; ++i) s.s[i] = mt19937_uniform_real(&rng, -100.0, 100.0);
        const FemStressInvariants at = fem_invariants(&s);
        CHECK(at.principal[0] >= at.principal[1] && at.principal[1] >= at.principal[2]);
        const double trace = s.s[0] + s.s[1] + s.s[2];
        const double second = s.s[0] * s.s[1] + s.s[1] * s.s[2] + s.s[2] * s.s[0] - s.s[3] * s.s[3] -
                              s.s[4] * s.s[4] - s.s[5] * s.s[5];
        const double determinant = s.s[0] * (s.s[1] * s.s[2] - s.s[4] * s.s[4]) -
                                   s.s[3] * (s.s[3] * s.s[2] - s.s[4] * s.s[5]) +
                                   s.s[5] * (s.s[3] * s.s[4] - s.s[1] * s.s[5]);
        const double p0 = at.principal[0], p1 = at.principal[1], p2 = at.principal[2];
        // SCALED BY THE LARGEST PRINCIPAL MAGNITUDE, not by p0. A wholly
        // compressive state has a small p0 and a large p2, and dividing
        // the second and third coefficients by the small one turns a
        // correct eigenvalue into a relative error of order one.
        const double scale = max_of(max_of(fabs(p0), fabs(p2)), 1e-30);
        worst_trace = max_of(worst_trace, fabs(p0 + p1 + p2 - trace) / scale);
        worst_second = max_of(worst_second, fabs(p0 * p1 + p1 * p2 + p2 * p0 - second) / (scale * scale));
        worst_determinant = max_of(worst_determinant, fabs(p0 * p1 * p2 - determinant) / (scale * scale * scale));
        if (at.von_mises > 1e-9) {
            const double ratio = at.tresca / at.von_mises;
            lowest_ratio = min_of(lowest_ratio, ratio);
            highest_ratio = max_of(highest_ratio, ratio);
        }
    }
    printf("  over 20000 random tensors the three characteristic coefficients are\n");
    printf("    reproduced to %.2e, %.2e and %.2e relative\n", worst_trace, worst_second, worst_determinant);
    printf("  Tresca over von Mises stays in [%.6f, %.6f]; the bound is [1, %.6f]\n", lowest_ratio, highest_ratio,
           2.0 / sqrt(3.0));
    CHECK(worst_trace < 1e-13);
    CHECK(worst_second < 1e-13);
    CHECK(worst_determinant < 1e-13);
    CHECK(lowest_ratio >= 1.0 - 1e-12);
    CHECK(highest_ratio <= 2.0 / sqrt(3.0) + 1e-12);
    // The upper end is attained exactly, by every state whose middle
    // principal stress is the mean of the other two. The lower end is
    // only approached -- it needs an exactly uniaxial state, which random
    // sampling never produces -- so how close it gets is a fact about the
    // sampling, and asking for better would be asking the wrong thing.
    CHECK(lowest_ratio < 1.01);
    CHECK(highest_ratio > 2.0 / sqrt(3.0) - 0.001);
}

static void test_safety_factors(void) {
    printf("safety factors:\n");
    const FemStrength steel = {250e6, 0.0};
    {
        FemStressTensor s = zero_tensor();
        s.s[0] = 125e6;
        CHECK(near(fem_safety_factor(&s, &steel, FEM_FAILURE_VON_MISES), 2.0, 1e-12));
        CHECK(near(fem_safety_factor(&s, &steel, FEM_FAILURE_TRESCA), 2.0, 1e-12));
        CHECK(near(fem_safety_factor(&s, &steel, FEM_FAILURE_MAX_PRINCIPAL), 2.0, 1e-12));
        printf("  half the yield strength, uniaxial: every criterion says 2.000000\n");
    }
    {
        // In pure shear Tresca is the more conservative by 2/sqrt(3), and
        // a design code that names one and a solver that plots the other
        // differ by 15.5% on a shaft in torsion.
        FemStressTensor s = zero_tensor();
        s.s[3] = 100e6;
        const double mises = fem_safety_factor(&s, &steel, FEM_FAILURE_VON_MISES);
        const double tresca = fem_safety_factor(&s, &steel, FEM_FAILURE_TRESCA);
        printf("  100 MPa of pure shear: von Mises %.6f, Tresca %.6f (%.1f%% apart)\n", mises, tresca,
               100.0 * (mises / tresca - 1.0));
        CHECK(near(mises / tresca, 2.0 / sqrt(3.0), 1e-12));
    }
    {
        // A brittle material in pure compression: Rankine says it cannot
        // break, Mohr-Coulomb says it can, and the gap between them is
        // the whole reason concrete needs the second criterion.
        FemStressTensor s = zero_tensor();
        s.s[0] = s.s[1] = s.s[2] = 0.0;
        s.s[2] = -30e6;
        const FemStrength concrete = {3e6, 30e6};
        const double rankine = fem_safety_factor(&s, &concrete, FEM_FAILURE_MAX_PRINCIPAL);
        const double coulomb = fem_safety_factor(&s, &concrete, FEM_FAILURE_MOHR_COULOMB);
        printf("  30 MPa of compression on concrete: Rankine %.3f, Mohr-Coulomb %.6f\n", rankine, coulomb);
        CHECK(isinf(rankine));
        CHECK(near(coulomb, 1.0, 1e-12));
    }
    {
        // MOHR-COULOMB WITH ONE STRENGTH IS TRESCA -- but only where the
        // state straddles zero, and I first wrote this test as though it
        // held everywhere. It does not, and the difference is the
        // criterion rather than a bug in it: with the largest and
        // smallest principal stresses both positive, Tresca compares
        // their difference against the strength while Mohr-Coulomb
        // compares the tensile one on its own, and those are different
        // statements about a material. Restricting the comparison to the
        // straddling case is what makes it a test of the formula.
        Mt19937 rng;
        mt19937_seed(&rng, 7u);
        double worst = 0.0;
        int straddling = 0;
        for (int trial = 0; trial < 5000; ++trial) {
            FemStressTensor s = zero_tensor();
            for (int i = 0; i < 6; ++i) s.s[i] = mt19937_uniform_real(&rng, -100e6, 100e6);
            double principal[3];
            fem_stress_principal(&s, principal);
            if (!(principal[0] > 0.0 && principal[2] < 0.0)) continue;
            ++straddling;
            const double tresca = fem_safety_factor(&s, &steel, FEM_FAILURE_TRESCA);
            const double coulomb = fem_safety_factor(&s, &steel, FEM_FAILURE_MOHR_COULOMB);
            worst = max_of(worst, fabs(tresca - coulomb) / max_of(1.0, tresca));
        }
        printf("  with equal strengths Mohr-Coulomb is Tresca where the state straddles\n");
        printf("    zero: %.2e over the %d of 5000 tensors that do\n", worst, straddling);
        CHECK(worst < 1e-12);
        CHECK(straddling > 3000);
    }
    {
        // Zero stress is infinitely safe, and saying so with an infinity
        // rather than a large number is what keeps a contour plot honest.
        const FemStressTensor s = zero_tensor();
        const FemStrength none = {0.0, 0.0};
        CHECK(isinf(fem_safety_factor(&s, &steel, FEM_FAILURE_VON_MISES)));
        CHECK(isnan(fem_safety_factor(&s, &none, FEM_FAILURE_VON_MISES)));
    }
}

// --- Recovery --------------------------------------------------------------

static void test_constant_stress_patch(void) {
    printf("the patch test: a linear displacement field, on distorted meshes:\n");
    // A LINEAR DISPLACEMENT FIELD HAS CONSTANT STRESS, and every element
    // in the library can represent it exactly. So the recovery must
    // return that constant at every node of every element, and the
    // disagreement between neighbours must be zero -- not small, zero.
    // Anything else means the extrapolation is inventing a gradient,
    // which is precisely the failure that would otherwise show up only as
    // a slightly wrong stress concentration on a real model.
    const FemElementShape shapes[] = {FEM_SHAPE_TET4, FEM_SHAPE_TET10, FEM_SHAPE_HEX8, FEM_SHAPE_HEX20};
    for (size_t which = 0; which < 4; ++which) {
        const FemElementShape shape = shapes[which];
        FemAnalysisModel model;
        cube(shape, 3, true, &model);
        CadDoubles displacement = {NULL, 0, 0};
        array_resize(&displacement, idx(fem_analysis_model_node_count(&model) * 3));
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            const CadVec3 p = model.nodes.items[idx(node)];
            // A general linear field, not an axis-aligned stretch: it has
            // every strain component non-zero, so a transposed Jacobian
            // or a swapped Voigt index cannot hide in it.
            displacement.items[idx(node * 3 + 0)] = 1e-3 * (2.0 * p.x + 0.7 * p.y - 0.3 * p.z);
            displacement.items[idx(node * 3 + 1)] = 1e-3 * (-0.4 * p.x + 1.1 * p.y + 0.9 * p.z);
            displacement.items[idx(node * 3 + 2)] = 1e-3 * (0.2 * p.x - 0.6 * p.y + 1.7 * p.z);
        }
        FemStressField field;
        Str error = STR_INIT;
        CHECK(recover(&model, &displacement, FEM_RECOVERY_EXTRAPOLATED, &field, &error));
        const FemStressTensor reference = field.element_centre.items[0];
        double worst = 0.0;
        double scale = 0.0;
        for (int i = 0; i < 6; ++i) scale = max_of(scale, fabs(reference.s[i]));
        for (size_t i = 0; i < field.element_nodal.len; ++i) {
            worst = max_of(worst, frobenius(&field.element_nodal.items[i], &reference));
        }
        double worst_gap = 0.0;
        for (size_t i = 0; i < field.discontinuity.len; ++i) worst_gap = max_of(worst_gap, field.discontinuity.items[i]);
        printf("  %-6s %5d elements: worst nodal error %.2e, worst neighbour gap %.2e"
               " (stress %.2e)\n",
               fem_element_shape_name(shape), fem_analysis_model_element_count(&model), worst, worst_gap, scale);
        CHECK(worst < scale * 1e-11);
        CHECK(worst_gap < scale * 1e-11);
        fem_stress_field_free(&field);
        str_free(&error);
        array_free(&displacement);
        fem_analysis_model_free(&model);
    }
}

static void test_basis_steps_down(void) {
    printf("what each element's quadrature rule can support:\n");
    // The step-down is reported, not silent. A Tet4 is integrated at one
    // point and a Tet10 at four, so neither can support a fit in its own
    // shape functions -- and neither needs to, because a Tet4's stress is
    // constant and a Tet10's is linear. An element whose fit fell short
    // *and* whose stress is not that simple would be a real loss of
    // accuracy, which is why the count is in the result.
    typedef struct Expected {
        FemElementShape shape;
        FemRecoveryBasis basis;
    } Expected;
    // Only the Tet4 falls short, and it is the one that loses nothing by
    // it: one Gauss point, a constant fit, and a constant stress field to
    // fit. I expected the Tet10 to step down too, on the assumption its
    // rule had four points; it has eleven, which is more than its ten
    // shape functions, so its fit is a least-squares one over its own
    // basis. Reading the rule rather than assuming it is the point.
    const Expected expected[] = {{FEM_SHAPE_TET4, FEM_RECOVERY_BASIS_CONSTANT},
                                 {FEM_SHAPE_TET10, FEM_RECOVERY_BASIS_SHAPE},
                                 {FEM_SHAPE_HEX8, FEM_RECOVERY_BASIS_SHAPE},
                                 {FEM_SHAPE_HEX20, FEM_RECOVERY_BASIS_SHAPE}};
    for (size_t which = 0; which < 4; ++which) {
        const Expected want = expected[which];
        FemAnalysisModel model;
        cube(want.shape, 2, false, &model);
        CadDoubles displacement = {NULL, 0, 0};
        array_resize(&displacement, idx(fem_analysis_model_node_count(&model) * 3));
        for (size_t i = 0; i < displacement.len; ++i) displacement.items[i] = 0.0;
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            displacement.items[idx(node * 3)] = 1e-3 * model.nodes.items[idx(node)].x;
        }
        FemStressField field;
        Str error = STR_INIT;
        CHECK(recover(&model, &displacement, FEM_RECOVERY_EXTRAPOLATED, &field, &error));
        FemQuadraturePoints rule = {NULL, 0, 0};
        Str ignored = STR_INIT;
        fem_quadrature(want.shape, 0, &rule, &ignored);
        printf("  %-6s %2d nodes, %2d quadrature points -> fits %s\n", fem_element_shape_name(want.shape),
               fem_element_node_count(want.shape), (int)rule.len,
               fem_recovery_basis_name(field.element_basis.items[0]));
        for (size_t i = 0; i < field.element_basis.len; ++i) CHECK(field.element_basis.items[i] == want.basis);
        str_free(&ignored);
        array_free(&rule);
        fem_stress_field_free(&field);
        str_free(&error);
        array_free(&displacement);
        fem_analysis_model_free(&model);
    }
}

// Returns the worst nodal error, and through `out_rms` the root-mean-
// square one. BOTH, BECAUSE THEY SAY DIFFERENT THINGS. Superconvergence
// is a statement in the mean -- it is proved in an integral norm -- and
// the worst node of a mesh is almost always on the surface, where the
// patch is borrowed and evaluated beyond its data. Reporting only the
// max would understate the gain; reporting only the mean would hide that
// the surface is harder. The rate is the same in both.
static double recovery_error(const FemAnalysisModel *model, FemRecovery how, double *out_worst_gap,
                             double *out_rms, double *out_interior_rms, double *out_surface_rms) {
    CadDoubles displacement = sample_exact(model);
    FemStressField field;
    Str error = STR_INIT;
    if (!recover(model, &displacement, how, &field, &error)) {
        printf("    recovery failed: %s\n", str_cstr(&error));
        fem_stress_field_free(&field);
        str_free(&error);
        array_free(&displacement);
        return -1.0;
    }
    double worst = 0.0;
    double sum = 0.0;
    double interior_sum = 0.0;
    double surface_sum = 0.0;
    int counted = 0;
    int interior = 0;
    int surface = 0;
    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        if (field.contributions.items[idx(node)] == 0) continue;
        const CadVec3 p = model->nodes.items[idx(node)];
        const FemStressTensor want = exact_stress(p);
        const double e = frobenius(&field.nodal.items[idx(node)], &want);
        worst = max_of(worst, e);
        sum += e * e;
        ++counted;
        if (on_the_surface(p)) {
            surface_sum += e * e;
            ++surface;
            continue;
        }
        interior_sum += e * e;
        ++interior;
    }
    if (out_rms != NULL) *out_rms = counted > 0 ? sqrt(sum / (double)counted) : 0.0;
    if (out_interior_rms != NULL) *out_interior_rms = interior > 0 ? sqrt(interior_sum / (double)interior) : 0.0;
    if (out_surface_rms != NULL) *out_surface_rms = surface > 0 ? sqrt(surface_sum / (double)surface) : 0.0;
    if (out_worst_gap != NULL) {
        *out_worst_gap = 0.0;
        for (size_t i = 0; i < field.discontinuity.len; ++i) {
            *out_worst_gap = max_of(*out_worst_gap, field.discontinuity.items[i]);
        }
    }
    fem_stress_field_free(&field);
    str_free(&error);
    array_free(&displacement);
    return worst;
}

static double rate(double coarse, double fine) { return log2(coarse / fine); }

static void test_patch_recovery_beats_both(void) {
    printf("recovered stress against a field whose stress is known exactly:\n");
    // NO SOLVE HAPPENS HERE. The nodal displacements are set to the exact
    // field, so the only error in the answer is the element's own
    // interpolation and this recovery. That separation matters: a test
    // that solved first would be measuring the sum of two errors and
    // attributing it to one of them.
    //
    // WHAT THIS MEASURED THAT I DID NOT EXPECT. Extrapolating from the
    // Gauss points came out *bit for bit identical* to evaluating at the
    // nodes, on every mesh, for both element types. It is not a bug and
    // it is not a coincidence: on an affine map a trilinear hexahedron's
    // stress field is exactly trilinear, so fitting eight shape functions
    // through eight Gauss points is exact interpolation, and re-reading
    // that same polynomial at the nodes returns what evaluating there
    // directly returns. Superconvergence is a property of where the
    // element is *sampled*, and moving a polynomial's argument does not
    // create it.
    //
    // Patch recovery is the one that is actually different, because its
    // fit is over-determined -- a patch holds far more samples than the
    // polynomial has terms -- so it is a genuine least-squares smoothing
    // of superconvergent data. That shows up here as a better convergence
    // *rate*, which is the part that cannot be arranged by luck.
    typedef struct Row {
        FemElementShape shape;
        int meshes[3];
    } Row;
    const Row rows[] = {{FEM_SHAPE_HEX8, {4, 8, 16}}, {FEM_SHAPE_HEX20, {2, 4, 8}}};
    for (size_t r = 0; r < 2; ++r) {
        const Row *row = &rows[r];
        printf("  %s:\n", fem_element_shape_name(row->shape));
        double at_nodes[3] = {0, 0, 0};
        double extrapolated[3] = {0, 0, 0};
        double patch[3] = {0, 0, 0};
        double naive_rms[3] = {0, 0, 0};
        double patch_rms[3] = {0, 0, 0};
        double naive_inside[3] = {0, 0, 0};
        double patch_inside[3] = {0, 0, 0};
        double naive_surface[3] = {0, 0, 0};
        double patch_surface[3] = {0, 0, 0};
        double gaps[3] = {0, 0, 0};
        for (int i = 0; i < 3; ++i) {
            FemAnalysisModel model;
            cube(row->shape, row->meshes[i], false, &model);
            at_nodes[i] = recovery_error(&model, FEM_RECOVERY_AT_NODES, NULL, &naive_rms[i], &naive_inside[i],
                                         &naive_surface[i]);
            extrapolated[i] = recovery_error(&model, FEM_RECOVERY_EXTRAPOLATED, NULL, NULL, NULL, NULL);
            patch[i] = recovery_error(&model, FEM_RECOVERY_PATCH, &gaps[i], &patch_rms[i], &patch_inside[i],
                                      &patch_surface[i]);
            printf("    %2d per side: rms inside %.3e -> %.3e (%.2fx), on the surface"
                   " %.3e -> %.3e (%.2fx)\n",
                   row->meshes[i], naive_inside[i], patch_inside[i], naive_inside[i] / patch_inside[i],
                   naive_surface[i], patch_surface[i], naive_surface[i] / patch_surface[i]);
            // Identical in every norm: the same polynomial read at the
            // same place.
            CHECK(fabs(extrapolated[i] - at_nodes[i]) <= at_nodes[i] * 1e-12);
            // Nothing is asserted per mesh here: the coarse ones are
            // worse and the reason is below.
            CHECK(patch_surface[i] > 0.0);
            CHECK(patch[i] > 0.0);
            fem_analysis_model_free(&model);
        }
        const double naive_rate = 0.5 * (rate(at_nodes[0], at_nodes[1]) + rate(at_nodes[1], at_nodes[2]));
        const double patch_rate = 0.5 * (rate(patch[0], patch[1]) + rate(patch[1], patch[2]));
        const double naive_inside_rate =
            0.5 * (rate(naive_inside[0], naive_inside[1]) + rate(naive_inside[1], naive_inside[2]));
        const double patch_inside_rate =
            0.5 * (rate(patch_inside[0], patch_inside[1]) + rate(patch_inside[1], patch_inside[2]));
        const double naive_surface_rate =
            0.5 * (rate(naive_surface[0], naive_surface[1]) + rate(naive_surface[1], naive_surface[2]));
        const double patch_surface_rate =
            0.5 * (rate(patch_surface[0], patch_surface[1]) + rate(patch_surface[1], patch_surface[2]));
        const double gap_rate = 0.5 * (rate(gaps[0], gaps[1]) + rate(gaps[1], gaps[2]));
        printf("    rate inside %.3f -> %.3f, on the surface %.3f -> %.3f,"
               " at the worst node %.3f -> %.3f\n",
               naive_inside_rate, patch_inside_rate, naive_surface_rate, patch_surface_rate, naive_rate, patch_rate);
        printf("    the gap between the patch field and the elements falls at rate %.3f\n", gap_rate);
        // BETTER IN THE MEAN ON EVERY MESH, AND AT THE WORST NODE ONLY
        // ASYMPTOTICALLY. The worst node is on the surface, where the
        // patch is borrowed from inside and evaluated beyond the data it
        // was fitted to, and on a mesh too coarse to resolve the field
        // that extrapolation overshoots -- on the coarsest Hex20 mesh
        // here by four times. The rate is the same in both norms and it
        // is a whole order better, which is the claim being made; a
        // single mesh's number is not.
        // THE SURFACE GAINS A WHOLE ORDER; THE INTERIOR GAINS NOTHING,
        // because there was nothing there to gain. Plain averaging over
        // the elements meeting at an interior node of a regular mesh is
        // *already* superconvergent -- the errors of the elements on
        // opposite sides are equal and opposite and cancel in the mean --
        // so it converges at very nearly the same rate patch recovery
        // does, with a smaller constant. That cancellation is one-sided
        // at a boundary node, which is why averaging is only first-order
        // there and why the worst node of the mesh is always on the
        // surface. SPR's entire value is fixing exactly that, which is
        // also where every result is read.
        CHECK(patch_surface_rate > naive_surface_rate + 1.2);
        CHECK(patch_rate > naive_rate + 0.8);
        // AND THE INTERIOR GAINS NO ORDER AT ALL -- asserted, because it
        // is the half of the explanation that is easy to leave out.
        CHECK(patch_inside_rate < naive_inside_rate + 0.4);
        // By the finest mesh the surface gain has carried the whole mesh
        // in the mean. Not yet at the worst single node for the Hex20,
        // where the crossover is still in progress at eight elements a
        // side; the rate says where that is going.
        CHECK(patch_surface[2] < naive_surface[2]);
        CHECK(patch_rms[2] < naive_rms[2]);
        // AND THE GAP IS THE ERROR'S PROXY. It needs no exact answer to
        // compute -- it is the difference between the recovered field and
        // each element's own -- and it falls at the same rate as the
        // error it stands in for. That equivalence is the entire basis of
        // Part J.5 estimating an error it cannot measure, so it is
        // checked here rather than assumed there.
        CHECK(gap_rate > naive_rate - 0.35);
    }
}

static void test_patches_at_the_boundary(void) {
    printf("patches at the boundary, where the stress concentrations are:\n");
    // A CORNER NODE OF A HEX8 MESH TOUCHES ONE ELEMENT, AND SO HAS ONE
    // SAMPLE, because the Barlow point of a trilinear element is its
    // centre. A linear patch needs four. Nor is a node on a face any
    // better off: it touches four elements whose centres are coplanar, so
    // the normal matrix is singular in the direction off that plane and
    // the fit fails for a reason no count of samples would reveal. On a
    // hex mesh, then, *every* surface node borrows -- which is the
    // situation Zienkiewicz and Zhu's prescription was written for. The
    // fallback is not to drop the order there -- that would make the recovery worst exactly where a
    // result is read -- but to evaluate an interior neighbour's
    // polynomial out at the corner. Checking how many nodes take each
    // route is checking that the fallback is actually exercised rather
    // than dead code, and the error at the borrowing nodes is checked
    // against the error everywhere else so that "it ran" is not mistaken
    // for "it worked".
    const FemElementShape shapes[] = {FEM_SHAPE_HEX8, FEM_SHAPE_HEX20};
    for (size_t which = 0; which < 2; ++which) {
        const FemElementShape shape = shapes[which];
        FemAnalysisModel model;
        cube(shape, 4, false, &model);
        FemStressField field;
        Str error = STR_INIT;
        CadDoubles sampled = sample_exact(&model);
        CHECK(recover(&model, &sampled, FEM_RECOVERY_PATCH, &field, &error));
        array_free(&sampled);
        printf("  %-6s %d nodes: %d own, %d borrowed, %d reduced, %d averaged\n", fem_element_shape_name(shape),
               fem_analysis_model_node_count(&model), field.own_patch, field.borrowed_patch, field.reduced_order,
               field.averaged);
        CHECK(field.own_patch + field.borrowed_patch + field.reduced_order + field.averaged ==
              fem_analysis_model_node_count(&model));
        // Every surface node borrows, and none of them silently drops an
        // order or falls back to averaging. On a 4-per-side cube that is
        // 27 interior nodes against 98 on the surface, so the borrowing
        // path carries four fifths of the mesh: it is the common case,
        // not an edge case.
        CHECK(field.averaged == 0);
        CHECK(field.reduced_order == 0);
        CHECK(field.borrowed_patch > field.own_patch);
        double worst_interior = 0.0;
        double worst_boundary = 0.0;
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            const CadVec3 p = model.nodes.items[idx(node)];
            const FemStressTensor want = exact_stress(p);
            const double e = frobenius(&field.nodal.items[idx(node)], &want);
            if (on_the_surface(p)) {
                worst_boundary = max_of(worst_boundary, e);
            } else {
                worst_interior = max_of(worst_interior, e);
            }
        }
        printf("    worst error: interior %.3e, surface %.3e (%.2f times)\n", worst_interior, worst_boundary,
               worst_boundary / worst_interior);
        // The surface is genuinely harder -- the patch is one-sided and
        // the polynomial is used slightly beyond its data -- so it is
        // allowed to be worse, but not by an order.
        CHECK(worst_boundary < worst_interior * 10.0);
        fem_stress_field_free(&field);
        str_free(&error);
        fem_analysis_model_free(&model);
    }
    // And a single element, where there is no neighbour to borrow from at
    // all, must still produce an answer rather than a failure.
    FemAnalysisModel one;
    cube(FEM_SHAPE_HEX8, 1, false, &one);
    FemStressField field;
    Str error = STR_INIT;
    CadDoubles sampled = sample_exact(&one);
    CHECK(recover(&one, &sampled, FEM_RECOVERY_PATCH, &field, &error));
    array_free(&sampled);
    printf("  a mesh of one element: %d own, %d borrowed, %d reduced, %d averaged\n", field.own_patch,
           field.borrowed_patch, field.reduced_order, field.averaged);
    CHECK(field.own_patch + field.borrowed_patch + field.reduced_order + field.averaged ==
          fem_analysis_model_node_count(&one));
    // One trilinear element has one Barlow point, which determines a
    // constant and nothing more. The reduced-order pass fits that, and
    // the other seven nodes then borrow it -- so the answer is the
    // element's centroid stress everywhere, which is the right answer to
    // give and is reported as reduced rather than passed off as a fit.
    CHECK(field.reduced_order == 1);
    fem_stress_field_free(&field);
    str_free(&error);
    fem_analysis_model_free(&one);
}

static bool sample_field(const FemAnalysisModel *model, const CadVec3s *displacement, const FemStressField *field,
                         FemScalarField which, const FemStrength *strength, CadDoubles *out, Str *error) {
    return fem_sample_field(model, displacement->items, displacement->len, field, which, strength, out, error);
}

static void test_field_sampling(void) {
    printf("the scalar fields a viewer and a probe both read:\n");
    FemAnalysisModel model;
    cube(FEM_SHAPE_HEX8, 2, false, &model);
    CadDoubles flat = sample_exact(&model);
    CadVec3s displacement = {NULL, 0, 0};
    array_resize(&displacement, model.nodes.len);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        displacement.items[idx(node)] =
            cad_v3(flat.items[idx(node * 3)], flat.items[idx(node * 3 + 1)], flat.items[idx(node * 3 + 2)]);
    }
    FemStressField field;
    Str error = STR_INIT;
    CHECK(recover(&model, &flat, FEM_RECOVERY_EXTRAPOLATED, &field, &error));
    const FemStrength steel = {250e6, 0.0};

    // Every field named must produce a value at every node, and the ones
    // that are defined in terms of each other must agree -- a probe that
    // disagrees with the contour it is drawn on is worse than either
    // being wrong.
    CadDoubles mises = {NULL, 0, 0}, tresca = {NULL, 0, 0}, shear = {NULL, 0, 0}, sxx = {NULL, 0, 0},
               principal_max = {NULL, 0, 0};
    CHECK(sample_field(&model, &displacement, &field, FEM_SCALAR_VON_MISES, &steel, &mises, &error));
    CHECK(sample_field(&model, &displacement, &field, FEM_SCALAR_TRESCA, &steel, &tresca, &error));
    CHECK(sample_field(&model, &displacement, &field, FEM_SCALAR_MAX_SHEAR, &steel, &shear, &error));
    CHECK(sample_field(&model, &displacement, &field, FEM_SCALAR_STRESS_XX, &steel, &sxx, &error));
    CHECK(sample_field(&model, &displacement, &field, FEM_SCALAR_MAX_PRINCIPAL, &steel, &principal_max, &error));
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        CHECK(near(shear.items[idx(node)], 0.5 * tresca.items[idx(node)], 1e-12));
        CHECK(near(sxx.items[idx(node)], field.nodal.items[idx(node)].s[0], 1e-15));
        CHECK(principal_max.items[idx(node)] >= field.nodal.items[idx(node)].s[0] - 1e-9);
        CHECK(tresca.items[idx(node)] >= mises.items[idx(node)] - 1e-9);
    }
    int named = 0;
    size_t field_count = 0;
    const FemScalarField *all = fem_all_scalar_fields(&field_count);
    for (size_t i = 0; i < field_count; ++i) {
        const FemScalarField which = all[i];
        CadDoubles values = {NULL, 0, 0};
        CHECK(sample_field(&model, &displacement, &field, which, &steel, &values, &error));
        CHECK(values.len == model.nodes.len);
        CHECK(strcmp(fem_scalar_field_name(which), "?") != 0);
        ++named;
        array_free(&values);
    }
    printf("  %d fields, all sampled at all %d nodes; larger is worse for %d of them\n", named,
           fem_analysis_model_node_count(&model), named - 1);
    CHECK(!fem_larger_is_worse(FEM_SCALAR_SAFETY_FACTOR));
    array_free(&principal_max);
    array_free(&sxx);
    array_free(&shear);
    array_free(&tresca);
    array_free(&mises);
    fem_stress_field_free(&field);
    str_free(&error);
    array_free(&displacement);
    array_free(&flat);
    fem_analysis_model_free(&model);
}

static void test_the_solver_uses_it(void) {
    printf("the static solver's own result carries the recovered field:\n");
    // A BAR IN PURE TENSION, whose stress is known without solving
    // anything: force over area, everywhere, exactly. The recovery has to
    // give that at every node including the corners, where a naive
    // extrapolation is most likely to overshoot.
    FemAnalysisModel model;
    cube(FEM_SHAPE_HEX8, 3, false, &model);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        const CadVec3 p = model.nodes.items[idx(node)];
        if (near(p.x, 0.0, 1e-12)) {
            FemConstraint constraint = {node, {false, false, false}, {0.0, 0.0, 0.0}};
            constraint.fixed[0] = true;
            if (near(p.y, 0.0, 1e-12)) constraint.fixed[1] = true;
            if (near(p.z, 0.0, 1e-12)) constraint.fixed[2] = true;
            array_push(&model.constraints, constraint);
        }
    }
    // A uniform traction on the far face, shared by tributary area: the
    // corner nodes get a quarter of what an interior node gets, and the
    // edges a half. Sharing it equally would put a stress concentration
    // at the corners that is not in the problem.
    const double traction = 1e-3;
    const int side = 4;
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        const CadVec3 p = model.nodes.items[idx(node)];
        if (!near(p.x, 1.0, 1e-12)) continue;
        double share = 1.0;
        if (near(p.y, 0.0, 1e-12) || near(p.y, 1.0, 1e-12)) share *= 0.5;
        if (near(p.z, 0.0, 1e-12) || near(p.z, 1.0, 1e-12)) share *= 0.5;
        const double cell = 1.0 / ((side - 1) * (side - 1));
        const FemNodalLoad load = {node, cad_v3(traction * cell * share, 0, 0)};
        array_push(&model.loads, load);
    }
    const FemStaticOptions options = FEM_STATIC_OPTIONS_INIT;
    FemStaticResult result;
    fem_static_result_init(&result);
    CHECK(fem_solve_static(&model, NULL, 0, &options, &result));
    if (!result.ok) {
        printf("  %s\n", str_cstr(&result.error));
        fem_static_result_free(&result);
        fem_analysis_model_free(&model);
        return;
    }
    double worst = 0.0;
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        FemStressTensor want = zero_tensor();
        want.s[0] = traction;
        worst = max_of(worst, frobenius(&result.nodal_stress.items[idx(node)], &want));
    }
    double worst_gap = 0.0;
    for (size_t i = 0; i < result.stress.discontinuity.len; ++i) {
        worst_gap = max_of(worst_gap, result.stress.discontinuity.items[i]);
    }
    printf("  uniform tension %.1e: worst nodal error %.2e, worst neighbour gap %.2e\n", traction, worst, worst_gap);
    CHECK(worst < traction * 1e-9);
    CHECK(worst_gap < traction * 1e-9);
    CHECK(result.stress.element_nodal.len == idx(fem_analysis_model_element_count(&model) * 8));
    CHECK(result.stress.shortfalls == 0);

    // And the naive recovery is available, gives the same answer on this
    // problem -- a constant field is exact for both -- which is what says
    // the two paths are solving the same problem before the harder tests
    // above distinguish them.
    FemStaticOptions naive = options;
    naive.recovery = FEM_RECOVERY_AT_NODES;
    FemStaticResult other;
    fem_static_result_init(&other);
    CHECK(fem_solve_static(&model, NULL, 0, &naive, &other));
    double difference = 0.0;
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        difference = max_of(difference,
                            frobenius(&result.nodal_stress.items[idx(node)], &other.nodal_stress.items[idx(node)]));
    }
    printf("  against the naive recovery on the same constant field: %.2e apart\n", difference);
    CHECK(difference < traction * 1e-9);
    fem_static_result_free(&other);
    fem_static_result_free(&result);
    fem_analysis_model_free(&model);
}

int main(void) {
    test_invariants();
    test_safety_factors();
    test_constant_stress_patch();
    test_basis_steps_down();
    test_patch_recovery_beats_both();
    test_patches_at_the_boundary();
    test_field_sampling();
    test_the_solver_uses_it();
    if (failures == 0) {
        printf("fem_result_test passed (%d checks)\n", checks);
        return 0;
    }
    printf("fem_result_test FAILED (%d of %d checks)\n", failures, checks);
    return 1;
}
