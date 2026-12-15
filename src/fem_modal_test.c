// Part I.4: modal analysis.

#include "fem_modal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "base/array.h"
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

static void check_message(bool ok, const char *what, const Str *message, int line) {
    Str text = str_printf("%s: %s", what, str_cstr(message));
    check(ok, text.ptr, line);
    str_free(&text);
}

#define CHECK(x) check((x), #x, __LINE__)
#define CHECK_MESSAGE(x, message) check_message((x), #x, &(message), __LINE__)

static size_t idx(int i) { return (size_t)i; }
// std::max's rule: the first unless the second is larger.
static double max_of(double a, double b) { return a < b ? b : a; }

static const double kPi = 3.14159265358979323846;

static bool near(double a, double b, double scale) { return fabs(a - b) <= scale * 1e-9; }

static bool contains(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

static int node_count(const FemAnalysisModel *model) { return fem_analysis_model_node_count(model); }

// The caller frees `*model` (fem_analysis_model_free).
static void bar(CadVec3 size, int nx, int ny, int nz, double youngs, double poisson, double density,
                FemAnalysisModel *model) {
    fem_analysis_model_init(model);
    FemStudyMaterial material;
    fem_study_material_init(&material);
    fem_material_curve_constant(youngs, &material.youngs_modulus);
    fem_material_curve_constant(poisson, &material.poissons_ratio);
    material.density = density;
    array_push(&model->materials, material);
    for (int k = 0; k <= nz; ++k) {
        for (int j = 0; j <= ny; ++j) {
            for (int i = 0; i <= nx; ++i) {
                array_push(&model->nodes, cad_v3(size.x * (double)i / (double)nx, size.y * (double)j / (double)ny,
                                                 size.z * (double)k / (double)nz));
            }
        }
    }
#define AT(i, j, k) (((k) * (ny + 1) + (j)) * (nx + 1) + (i))
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                FemBoundElement element = {FEM_SHAPE_HEX8, {NULL, 0, 0}, 0};
                const int nodes[8] = {AT(i, j, k),         AT(i + 1, j, k),         AT(i + 1, j + 1, k),
                                      AT(i, j + 1, k),     AT(i, j, k + 1),         AT(i + 1, j, k + 1),
                                      AT(i + 1, j + 1, k + 1), AT(i, j + 1, k + 1)};
                for (int n = 0; n < 8; ++n) array_push(&element.nodes, nodes[n]);
                array_push(&model->elements, element);
            }
        }
    }
#undef AT
}

static void print_frequencies(const CadDoubles *frequency, int precision) {
    for (size_t i = 0; i < frequency->len; ++i) printf(" %.*f", precision, frequency->items[i]);
}

// --- A free body has exactly six zero frequencies --------------------------

static void test_rigid_body_modes(void) {
    printf("an unrestrained block:\n");
    FemAnalysisModel model;
    bar(cad_v3(0.3, 0.1, 0.08), 4, 2, 2, 210e9, 0.3, 7850.0, &model);
    FemModalOptions options = FEM_MODAL_OPTIONS_INIT;
    options.modes = 9;
    FemModalResult result;
    fem_modal_result_init(&result);
    CHECK_MESSAGE(fem_solve_modal(&model, NULL, 0, &options, &result), result.error);
    if (result.ok) {
        printf("  first nine frequencies (Hz):");
        print_frequencies(&result.frequency, 3);
        printf("\n");
        // SIX ZERO MODES AND NO MORE. Three translations and three rotations
        // carry no strain, so they carry no energy and no frequency; a seventh
        // would be a mechanism the mesh invented, and five would mean one was
        // restrained by something that should not have restrained it. This is
        // the element rank check of Part H.1 restated for the whole assembly,
        // and it is the cheapest verification a modal solver has.
        printf("  %d of them are rigid-body modes\n", result.rigid_body_modes);
        CHECK(result.rigid_body_modes == 6);
        // And the first flexible mode is a real frequency, well clear of them.
        CHECK(result.frequency.items[6] > 1.0);
        CHECK(result.frequency.items[6] < result.frequency.items[7] + 1e-9);
    }
    fem_modal_result_free(&result);
    fem_analysis_model_free(&model);
}

// --- Longitudinal modes of a bar, against the closed form -------------------

static void test_longitudinal_bar(void) {
    printf("a fixed-free bar in longitudinal vibration:\n");
    // The wave speed is sqrt(E/rho) and the fixed-free modes are at
    // (2n-1)c/(4L). A slender bar with Poisson's ratio zero has no lateral
    // coupling at all, so the closed form is exact for the continuum and
    // the only error left is the discretisation -- which is what makes
    // this worth measuring rather than merely comparing.
    const double length = 2.0;
    const double youngs = 210e9;
    const double density = 7850.0;
    const double speed = sqrt(youngs / density);
    static const int counts[] = {8, 16, 32};
    for (int c = 0; c < 3; ++c) {
        const int n = counts[c];
        FemAnalysisModel model;
        bar(cad_v3(length, 0.05, 0.05), n, 1, 1, youngs, 0.0, density, &model);
        for (int node = 0; node < node_count(&model); ++node) {
            const CadVec3 p = model.nodes.items[idx(node)];
            FemConstraint constraint = {node, {false, false, false}, {0.0, 0.0, 0.0}};
            bool any = false;
            if (near(p.x, 0.0, 1.0)) {
                constraint.fixed[0] = true;
                any = true;
            }
            // Held against lateral motion everywhere, so that the modes
            // found are the longitudinal ones and not the far softer
            // bending ones -- which are a real part of the structure and
            // not what this case is about.
            constraint.fixed[1] = true;
            constraint.fixed[2] = true;
            any = true;
            if (any) array_push(&model.constraints, constraint);
        }
        FemModalOptions options = FEM_MODAL_OPTIONS_INIT;
        options.modes = 3;
        FemModalResult result;
        fem_modal_result_init(&result);
        CHECK_MESSAGE(fem_solve_modal(&model, NULL, 0, &options, &result), result.error);
        if (!result.ok) {
            fem_modal_result_free(&result);
            fem_analysis_model_free(&model);
            return;
        }
        printf("  %2d elements:", n);
        for (int mode = 0; mode < 3; ++mode) {
            const double exact = (2.0 * (mode + 1) - 1.0) * speed / (4.0 * length);
            printf("  %.2f (%.2f, %+.2f%%)", result.frequency.items[idx(mode)], exact,
                   (result.frequency.items[idx(mode)] / exact - 1.0) * 100.0);
        }
        printf("\n");
        for (int mode = 0; mode < 3; ++mode) {
            const double exact = (2.0 * (mode + 1) - 1.0) * speed / (4.0 * length);
            CHECK(result.frequency.items[idx(mode)] > exact * 0.95);
            CHECK(result.frequency.items[idx(mode)] < exact * 1.15);
        }
        if (n == 32) {
            CHECK(fabs(result.frequency.items[0] / (speed / (4.0 * length)) - 1.0) < 0.002);
        }
        fem_modal_result_free(&result);
        fem_analysis_model_free(&model);
    }
}

// --- Consistent and lumped bracket the answer -------------------------------

static double first_frequency(double length, double youngs, double density, bool lumped) {
    FemAnalysisModel model;
    bar(cad_v3(length, 0.05, 0.05), 8, 1, 1, youngs, 0.0, density, &model);
    for (int node = 0; node < node_count(&model); ++node) {
        FemConstraint constraint = {node, {false, false, false}, {0.0, 0.0, 0.0}};
        if (near(model.nodes.items[idx(node)].x, 0.0, 1.0)) constraint.fixed[0] = true;
        constraint.fixed[1] = true;
        constraint.fixed[2] = true;
        array_push(&model.constraints, constraint);
    }
    FemModalOptions options = FEM_MODAL_OPTIONS_INIT;
    options.modes = 1;
    options.lumped_mass = lumped;
    FemModalResult result;
    fem_modal_result_init(&result);
    double frequency = 0.0;
    if (!fem_solve_modal(&model, NULL, 0, &options, &result)) {
        printf("    %s\n", str_cstr(&result.error));
        ++failures;
    } else {
        frequency = result.frequency.items[0];
    }
    fem_modal_result_free(&result);
    fem_analysis_model_free(&model);
    return frequency;
}

static void test_mass_bracketing(void) {
    printf("consistent and lumped mass:\n");
    const double length = 2.0;
    const double youngs = 210e9;
    const double density = 7850.0;
    const double speed = sqrt(youngs / density);
    const double exact = speed / (4.0 * length);
    const double consistent = first_frequency(length, youngs, density, false);
    const double lumped = first_frequency(length, youngs, density, true);
    printf("  lumped %.4f Hz <= exact %.4f Hz <= consistent %.4f Hz\n", lumped, exact, consistent);
    // A LUMPED MASS MATRIX IS NOT A CRUDER CONSISTENT ONE, it errs the
    // other way: consistent mass over-estimates every frequency and lumped
    // under-estimates them, so the two together bracket the answer. That
    // is worth far more than either alone, and it is a property of the
    // formulation rather than of this problem -- so a solver that got it
    // backwards would be caught here whatever it was solving.
    CHECK(consistent > exact);
    CHECK(lumped < exact);
    CHECK(consistent < exact * 1.02);
    CHECK(lumped > exact * 0.98);
}

// --- The Sturm check --------------------------------------------------------

static void clamp_root(FemAnalysisModel *model) {
    for (int node = 0; node < node_count(model); ++node) {
        if (!near(model->nodes.items[idx(node)].x, 0.0, 1.0)) continue;
        const FemConstraint constraint = {node, {true, true, true}, {0.0, 0.0, 0.0}};
        array_push(&model->constraints, constraint);
    }
}

static void test_sturm_check(void) {
    printf("counting modes by inertia rather than by iteration:\n");
    FemAnalysisModel model;
    bar(cad_v3(1.0, 0.1, 0.06), 6, 2, 2, 210e9, 0.3, 7850.0, &model);
    clamp_root(&model);
    FemModalOptions options = FEM_MODAL_OPTIONS_INIT;
    options.modes = 8;
    FemModalResult result;
    fem_modal_result_init(&result);
    CHECK_MESSAGE(fem_solve_modal(&model, NULL, 0, &options, &result), result.error);
    if (!result.ok) {
        fem_modal_result_free(&result);
        fem_analysis_model_free(&model);
        return;
    }
    printf("  eight frequencies:");
    print_frequencies(&result.frequency, 1);
    printf("\n");
    printf("  the factorization counts %d below the highest; %s\n", result.modes_below,
           result.sturm_agrees ? "they agree" : "THEY DO NOT");
    CHECK(result.sturm_agrees);
    CHECK(result.modes_below == 8);

    // AND THE COUNT IS RIGHT AT EVERY CUT, not just at the last one. Each
    // frequency the iteration returned should have exactly as many modes
    // below it as its own index -- which turns one comparison into eight,
    // and would catch a solver that found the right modes in the wrong
    // order as well as one that missed one.
    for (int mode = 0; mode < 8; ++mode) {
        const double midpoint =
            mode == 0 ? result.frequency.items[0] * 0.5
                      : 0.5 * (result.frequency.items[idx(mode - 1)] + result.frequency.items[idx(mode)]);
        int below = -1;
        Str error = STR_INIT;
        CHECK_MESSAGE(fem_count_modes_below(&model, NULL, 0, midpoint, false, &below, &error), error);
        CHECK(below == mode);
        str_free(&error);
    }

    // A deliberately missed mode: ask for fewer than there are below the
    // highest, which is what happens when two frequencies are close and
    // the iteration converges to one of them twice.
    int below_third = 0;
    Str error = STR_INIT;
    CHECK_MESSAGE(
        fem_count_modes_below(&model, NULL, 0, result.frequency.items[3] * 1.001, false, &below_third, &error),
        error);
    printf("  below the fourth frequency there are %d modes, as there should be\n", below_third);
    CHECK(below_third == 4);
    str_free(&error);
    fem_modal_result_free(&result);
    fem_analysis_model_free(&model);
}

// --- Mode shapes are orthogonal and normalised ------------------------------

static void flatten(const FemAnalysisModel *model, const CadVec3s *shape, NumDoubles *out) {
    array_clear(out);
    array_resize(out, idx(node_count(model) * 3));
    for (int node = 0; node < node_count(model); ++node) {
        out->items[idx(node * 3 + 0)] = shape->items[idx(node)].x;
        out->items[idx(node * 3 + 1)] = shape->items[idx(node)].y;
        out->items[idx(node * 3 + 2)] = shape->items[idx(node)].z;
    }
}

static void test_shapes(void) {
    printf("the mode shapes themselves:\n");
    FemAnalysisModel model;
    bar(cad_v3(1.0, 0.1, 0.06), 5, 2, 2, 210e9, 0.3, 7850.0, &model);
    clamp_root(&model);
    FemModalOptions options = FEM_MODAL_OPTIONS_INIT;
    options.modes = 5;
    FemModalResult result;
    fem_modal_result_init(&result);
    CHECK_MESSAGE(fem_solve_modal(&model, NULL, 0, &options, &result), result.error);
    if (!result.ok) {
        fem_modal_result_free(&result);
        fem_analysis_model_free(&model);
        return;
    }

    FemSparsityPattern pattern;
    memset(&pattern, 0, sizeof pattern);
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_sparsity_pattern_build(&pattern, &model, &error), error);
    NumCsr mass = NUM_CSR_INIT;
    CHECK_MESSAGE(fem_assemble_mass(&model, &pattern, false, &mass, &error), error);
    double worst_norm = 0.0;
    double worst_cross = 0.0;
    NumDoubles a = {NULL, 0, 0};
    NumDoubles b = {NULL, 0, 0};
    NumDoubles ma = {NULL, 0, 0};
    for (int i = 0; i < 5; ++i) {
        flatten(&model, &result.shape.items[idx(i)], &a);
        array_clear(&ma);
        num_csr_multiply(&mass, a.items, a.len, &ma);
        for (int j = 0; j < 5; ++j) {
            flatten(&model, &result.shape.items[idx(j)], &b);
            double product = 0.0;
            for (size_t k = 0; k < a.len; ++k) product += b.items[k] * ma.items[k];
            if (i == j) {
                worst_norm = max_of(worst_norm, fabs(product - 1.0));
            } else {
                worst_cross = max_of(worst_cross, fabs(product));
            }
        }
    }
    // MASS-ORTHONORMAL, which is what makes a modal superposition's
    // participation factors mean anything and is not automatic: shapes
    // orthogonalised in the Euclidean inner product rather than the mass
    // one come out nearly right and not orthogonal, and a forced-response
    // built on them is wrong in a way that only shows up off resonance.
    printf("  phi^T M phi is 1 to %.2e, and 0 between modes to %.2e\n", worst_norm, worst_cross);
    CHECK(worst_norm < 1e-9);
    CHECK(worst_cross < 1e-8);
    array_free(&ma);
    array_free(&b);
    array_free(&a);
    num_csr_free(&mass);
    str_free(&error);
    fem_sparsity_pattern_free(&pattern);
    fem_modal_result_free(&result);
    fem_analysis_model_free(&model);
}

// --- Buckling (Part I.5) ----------------------------------------------------

// A column: pinned at both ends against lateral motion, held axially at
// one end and pushed at the other. Euler's answer is
// `P_cr = pi^2 E I / L^2`, and the point of the case is that it is a
// *stability* limit rather than a strength one -- the column is nowhere
// near yielding when it goes.
// The caller frees `model` (fem_analysis_model_free).
typedef struct Column {
    FemAnalysisModel model;
    double euler;
    double applied;
} Column;

typedef struct Middle {
    int u, v;
    int index;
} Middle;

typedef ARRAY(Middle) Middles;

// Hex8 into Hex20, by adding the mid-edge nodes.
static void make_quadratic(FemAnalysisModel *model) {
    static const int edges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {0, 4}, {1, 5},
                                     {2, 6}, {3, 7}, {4, 5}, {5, 6}, {6, 7}, {7, 4}};
    // A list searched in full, standing in for a map from edge to its
    // middle node: only lookups are made.
    Middles middles = {NULL, 0, 0};
    for (size_t e = 0; e < model->elements.len; ++e) {
        FemBoundElement *element = &model->elements.items[e];
        element->shape = FEM_SHAPE_HEX20;
        int corners[8];
        for (int c = 0; c < 8; ++c) corners[c] = element->nodes.items[c];
        for (int k = 0; k < 12; ++k) {
            const int u = corners[edges[k][0]];
            const int v = corners[edges[k][1]];
            const int lo = u < v ? u : v;
            const int hi = u < v ? v : u;
            int found = -1;
            for (size_t m = 0; m < middles.len; ++m) {
                if (middles.items[m].u == lo && middles.items[m].v == hi) {
                    found = middles.items[m].index;
                    break;
                }
            }
            if (found >= 0) {
                array_push(&element->nodes, found);
                continue;
            }
            const int index = node_count(model);
            const CadVec3 mid = cad_v3_scale(cad_v3_add(model->nodes.items[idx(u)], model->nodes.items[idx(v)]), 0.5);
            array_push(&model->nodes, mid);
            const Middle middle = {lo, hi, index};
            array_push(&middles, middle);
            array_push(&element->nodes, index);
        }
    }
    array_free(&middles);
}

// QUADRATIC ELEMENTS, AND NOT AS A REFINEMENT. A column slender enough
// for Euler's formula to mean anything has elements twenty-five times
// longer than they are thick, and a trilinear hexahedron in bending
// cannot represent the bending mode without a spurious shear along with
// it -- Part H.1 measured that and this is what it looks like downstream.
// With Hex8 the critical load came out a hundred and twenty times too
// high and *fell* with refinement, 2.1e6 to 5.6e5 to 2.7e5, which is
// locking easing rather than a solution converging. Hex20 has the bending
// mode in its space and needs no such apology.
// THE END CONDITION IS THE WHOLE OF EULER'S FORMULA, and it is easier to
// get wrong than it looks. Fixing y and z across the far face does *not*
// clamp it: rotation about y tilts the face, which moves its nodes along
// x, and x is free there -- so that end is pinned. Fixing all three at the
// near face does clamp it, because the same rotation is resisted by the x
// constraint. The first attempt here fixed all three at one end and two at
// the other and was described as pinned-pinned; it is clamped-pinned, and
// the solver said so in two ways at once -- a critical load 2.24 times
// Euler against the 2.046 that condition predicts, and a second-to-first
// mode ratio of 3.00 against the 2.96 it predicts rather than the 4.0 that
// pinned-pinned does.
//
// So both are built and both are checked, which is a stronger test than
// either: it says the solver responds to the end condition, not merely
// that it lands near a number.
static void make_column(double length, double width, double depth, int n, double load, bool clamp_base,
                        Column *out) {
    const double youngs = 210e9;
    bar(cad_v3(length, width, depth), n, 1, 1, youngs, 0.3, 7850.0, &out->model);
    make_quadratic(&out->model);
    const double second_moment = width * depth * depth * depth / 12.0;
    out->euler = kPi * kPi * youngs * second_moment / (length * length);
    out->applied = load;

    FemInts pushed = {NULL, 0, 0};
    for (int node = 0; node < node_count(&out->model); ++node) {
        const CadVec3 p = out->model.nodes.items[idx(node)];
        FemConstraint constraint = {node, {false, false, false}, {0.0, 0.0, 0.0}};
        if (near(p.x, 0.0, 1.0)) {
            constraint.fixed[1] = constraint.fixed[2] = true;
            // Clamped holds x across the whole face, which resists the
            // rotation; pinned holds it at one node, which does not and
            // only stops the column sliding along itself.
            if (clamp_base || (near(p.y, 0.0, 1.0) && near(p.z, 0.0, 1.0))) {
                constraint.fixed[0] = true;
            }
        } else if (near(p.x, length, length)) {
            constraint.fixed[1] = constraint.fixed[2] = true;
            array_push(&pushed, node);
        }
        // NOTHING HELD ALONG THE LENGTH. Holding u_y at every node to
        // force weak-axis bending looks harmless and is not: it forbids
        // the cross-section's Poisson contraction, which turns the beam
        // into a strip in cylindrical bending and stiffens it by exactly
        // 1/(1 - v^2). At Poisson 0.3 that is 9.9%, and the buckling load
        // came out 8.3% high and climbing towards it -- a discrepancy that
        // looks like mesh convergence and is a different structure. The
        // section is 50 by 20, so the weak axis is the short one anyway
        // and the first mode is the wanted one without being told.
        array_push(&out->model.constraints, constraint);
    }
    for (size_t i = 0; i < pushed.len; ++i) {
        const FemNodalLoad nodal = {pushed.items[i], cad_v3(-load / (double)pushed.len, 0, 0)};
        array_push(&out->model.loads, nodal);
    }
    array_free(&pushed);
}

static bool solve_buckling(const Column *column, int modes, FemBucklingResult *result) {
    FemBucklingOptions options = FEM_BUCKLING_OPTIONS_INIT;
    options.modes = modes;
    fem_buckling_result_init(result);
    return fem_solve_buckling(&column->model, NULL, 0, &options, result);
}

typedef struct Case {
    bool clamp;
    const char *name;
    double against_euler;
    double mode_ratio;
} Case;

static void test_euler_column(void) {
    printf("a column, against Euler, at two end conditions:\n");
    const double length = 2.0;
    const double width = 0.05;
    const double depth = 0.02;
    // Pinned-pinned buckles at Euler's load; clamped at one end and
    // pinned at the other buckles at 2.0457 times it, which is the
    // standard effective-length factor 0.699 squared and inverted.
    static const Case cases[2] = {{false, "pinned-pinned", 1.0, 4.0}, {true, "clamped-pinned", 2.0457, 2.96}};
    static const int counts[] = {10, 20, 30};
    for (int w = 0; w < 2; ++w) {
        const Case *which = &cases[w];
        printf("  %s (expecting %.4f x Euler)\n", which->name, which->against_euler);
        double last = 0.0;
        for (int c = 0; c < 3; ++c) {
            const int n = counts[c];
            Column column;
            make_column(length, width, depth, n, 1000.0, which->clamp, &column);
            FemBucklingResult result;
            CHECK_MESSAGE(solve_buckling(&column, 2, &result), result.error);
            if (!result.ok || result.factor.len < 2) {
                fem_buckling_result_free(&result);
                fem_analysis_model_free(&column.model);
                return;
            }
            const double critical = result.factor.items[0] * column.applied;
            const double wanted = column.euler * which->against_euler;
            printf("      %2d elements: P_cr = %.2f N against %.2f (%+.2f%%), "
                   "second mode %.3f times the first\n",
                   n, critical, wanted, (critical / wanted - 1.0) * 100.0,
                   result.factor.items[1] / result.factor.items[0]);
            CHECK(result.factor.items[0] > 0.0);
            CHECK(critical > wanted * 0.95);
            CHECK(critical < wanted * 1.10);
            CHECK(result.factor.items[1] / result.factor.items[0] > which->mode_ratio * 0.9);
            CHECK(result.factor.items[1] / result.factor.items[0] < which->mode_ratio * 1.1);
            last = critical;
            fem_buckling_result_free(&result);
            fem_analysis_model_free(&column.model);
        }
        CHECK(last > 0.0);
    }

    // THE FACTOR SCALES INVERSELY WITH THE LOAD, EXACTLY. The buckling
    // load is a property of the structure, so doubling the applied load
    // halves the factor -- to round-off, not approximately, because the
    // stress stiffness is linear in the stress and the stress is linear in
    // the load. It is the sharpest check here and needs no closed form.
    Column single;
    make_column(length, width, depth, 12, 1000.0, false, &single);
    Column doubled;
    make_column(length, width, depth, 12, 2000.0, false, &doubled);
    FemBucklingResult one;
    FemBucklingResult two;
    CHECK_MESSAGE(solve_buckling(&single, 1, &one), one.error);
    CHECK_MESSAGE(solve_buckling(&doubled, 1, &two), two.error);
    if (one.ok && two.ok) {
        printf("  at 1000 N the factor is %.6f, at 2000 N it is %.6f (ratio %.9f)\n", one.factor.items[0],
               two.factor.items[0], one.factor.items[0] / two.factor.items[0]);
        CHECK(fabs(one.factor.items[0] / two.factor.items[0] - 2.0) < 1e-6);
    }
    fem_buckling_result_free(&two);
    fem_buckling_result_free(&one);
    fem_analysis_model_free(&doubled.model);
    fem_analysis_model_free(&single.model);
}

static void test_tension_does_not_buckle(void) {
    printf("the same column pulled instead of pushed:\n");
    // A COLUMN IN TENSION HAS NO POSITIVE BUCKLING FACTOR, and the
    // negative one it does have is not a mistake: it says the structure
    // buckles if the load is *reversed*, at the same magnitude. Reporting
    // only positive factors would hide exactly that, which is a real
    // design question for anything whose load can reverse.
    Column pushed;
    make_column(2.0, 0.05, 0.02, 12, 1000.0, false, &pushed);
    Column pulled;
    make_column(2.0, 0.05, 0.02, 12, 1000.0, false, &pulled);
    for (size_t i = 0; i < pulled.model.loads.len; ++i) {
        pulled.model.loads.items[i].force = cad_v3_scale(pulled.model.loads.items[i].force, -1.0);
    }
    FemBucklingResult compression;
    FemBucklingResult tension;
    CHECK_MESSAGE(solve_buckling(&pushed, 2, &compression), compression.error);
    CHECK_MESSAGE(solve_buckling(&pulled, 2, &tension), tension.error);
    if (compression.ok && tension.ok) {
        printf("  in compression the first factor is %+.4f, in tension %+.4f\n", compression.factor.items[0],
               tension.factor.items[0]);
        CHECK(compression.factor.items[0] > 0.0);
        CHECK(tension.factor.items[0] < 0.0);
        CHECK(fabs(fabs(tension.factor.items[0]) - compression.factor.items[0]) <
              compression.factor.items[0] * 1e-6);
    }
    fem_buckling_result_free(&tension);
    fem_buckling_result_free(&compression);
    fem_analysis_model_free(&pulled.model);
    fem_analysis_model_free(&pushed.model);
}

static void test_buckling_shape(void) {
    printf("the first buckling shape:\n");
    Column column;
    make_column(2.0, 0.05, 0.02, 16, 1000.0, false, &column);
    FemBucklingResult result;
    CHECK_MESSAGE(solve_buckling(&column, 2, &result), result.error);
    if (result.ok && result.factor.len >= 2) {
        // A HALF SINE, which is a pinned-pinned column's first mode. Checked
        // by correlation rather than by eye: dotted against sin(pi x / L),
        // where anything but the first mode correlates badly.
        double dot = 0.0;
        double shape_norm = 0.0;
        double sine_norm = 0.0;
        for (int node = 0; node < node_count(&column.model); ++node) {
            const double x = column.model.nodes.items[idx(node)].x;
            const double sine = sin(kPi * x / 2.0);
            const double value = result.shape.items[0].items[idx(node)].z;
            dot += value * sine;
            shape_norm += value * value;
            sine_norm += sine * sine;
        }
        const double correlation = fabs(dot) / sqrt(shape_norm * sine_norm);
        printf("  correlates with a half sine to %.6f\n", correlation);
        CHECK(correlation > 0.99);
        // And the second mode is the full sine, at four times the load: the
        // Euler factor goes as n squared.
        printf("  second factor %.4f is %.3f times the first (Euler says 4)\n", result.factor.items[1],
               result.factor.items[1] / result.factor.items[0]);
        CHECK(result.factor.items[1] / result.factor.items[0] > 3.6);
        CHECK(result.factor.items[1] / result.factor.items[0] < 4.4);
    }
    fem_buckling_result_free(&result);
    fem_analysis_model_free(&column.model);
}

static void test_unimplemented_is_refused(void) {
    printf("an option that is not written:\n");
    FemAnalysisModel model;
    bar(cad_v3(0.3, 0.1, 0.08), 2, 1, 1, 210e9, 0.3, 7850.0, &model);
    FemModalOptions options = FEM_MODAL_OPTIONS_INIT;
    options.method = FEM_MODAL_LANCZOS;
    FemModalResult result;
    fem_modal_result_init(&result);
    CHECK(!fem_solve_modal(&model, NULL, 0, &options, &result));
    CHECK(contains(&result.error, "not written yet"));
    printf("  %s\n", str_cstr(&result.error));
    fem_modal_result_free(&result);
    fem_analysis_model_free(&model);
}

int main(void) {
    test_unimplemented_is_refused();
    test_rigid_body_modes();
    test_longitudinal_bar();
    test_mass_bracketing();
    test_sturm_check();
    test_shapes();
    test_euler_column();
    test_tension_does_not_buckle();
    test_buckling_shape();
    if (failures != 0) {
        printf("fem_modal_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_modal_test passed (%d checks)\n", checks);
    return 0;
}
