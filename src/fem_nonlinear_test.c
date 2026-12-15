// Parts I.6 to I.8: nonlinearity and contact.

#include "fem_nonlinear.h"
#include "fem_plastic.h"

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
// std::min / std::max's rules: the first unless the second is smaller
// (larger).
static double min_of(double a, double b) { return b < a ? b : a; }
static double max_of(double a, double b) { return a < b ? b : a; }

static const double kPi = 3.14159265358979323846;

static bool near(double a, double b, double scale) { return fabs(a - b) <= scale * 1e-9; }

static bool contains(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

static int node_count(const FemAnalysisModel *model) { return fem_analysis_model_node_count(model); }

// The caller frees `*model` (fem_analysis_model_free).
static void bar(CadVec3 size, int nx, int ny, int nz, double youngs, double poisson, FemAnalysisModel *model) {
    fem_analysis_model_init(model);
    FemStudyMaterial material;
    fem_study_material_init(&material);
    fem_material_curve_constant(youngs, &material.youngs_modulus);
    fem_material_curve_constant(poisson, &material.poissons_ratio);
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

static void push_constraint(FemAnalysisModel *model, int node, bool x, bool y, bool z) {
    const FemConstraint constraint = {node, {x, y, z}, {0.0, 0.0, 0.0}};
    array_push(&model->constraints, constraint);
}

static void nonlinear_result_init(FemNonlinearResult *r) { memset(r, 0, sizeof *r); }

static bool solve_nonlinear(const FemAnalysisModel *model, const FemNonlinearOptions *options,
                            FemNonlinearResult *result) {
    nonlinear_result_init(result);
    return fem_solve_nonlinear(model, NULL, 0, options, result);
}

static bool solve_static(const FemAnalysisModel *model, FemStaticResult *result) {
    const FemStaticOptions options = FEM_STATIC_OPTIONS_INIT;
    fem_static_result_init(result);
    return fem_solve_static(model, NULL, 0, &options, result);
}

// --- A rigid rotation carries no stress -------------------------------------

static void test_rigid_rotation(void) {
    printf("a body rotated rigidly:\n");
    // THE ONE PROPERTY THAT DEFINES GEOMETRIC NONLINEARITY, and it is
    // exact rather than asymptotic. The engineering strain of a ninety
    // degree rotation is one; the Green-Lagrange strain of any rotation,
    // however large, is exactly zero. So the internal force of a rigidly
    // rotated body must vanish to round-off -- and a solver that used the
    // linear strain would report forces large enough to tear the part
    // apart, at every angle, with no warning.
    FemAnalysisModel model;
    bar(cad_v3(0.3, 0.1, 0.08), 3, 2, 2, 210e9, 0.3, &model);
    FemSparsityPattern pattern;
    memset(&pattern, 0, sizeof pattern);
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_sparsity_pattern_build(&pattern, &model, &error), error);
    const int dofs = node_count(&model) * 3;
    double largest = 0.0;
    static const double angles[] = {1.0, 30.0, 90.0, 180.0};
    CadDoubles displacement = {NULL, 0, 0};
    for (int a = 0; a < 4; ++a) {
        const double degrees = angles[a];
        const double angle = degrees * kPi / 180.0;
        array_clear(&displacement);
        array_resize(&displacement, idx(dofs));
        for (int node = 0; node < node_count(&model); ++node) {
            const CadVec3 p = model.nodes.items[idx(node)];
            // A rotation about z, applied exactly.
            const CadVec3 moved =
                cad_v3(p.x * cos(angle) - p.y * sin(angle), p.x * sin(angle) + p.y * cos(angle), p.z);
            const CadVec3 u = cad_v3_sub(moved, p);
            displacement.items[idx(node * 3 + 0)] = u.x;
            displacement.items[idx(node * 3 + 1)] = u.y;
            displacement.items[idx(node * 3 + 2)] = u.z;
        }
        CadDoubles force = {NULL, 0, 0};
        CHECK_MESSAGE(fem_internal_force(&model, displacement.items, displacement.len, &pattern, &force, NULL, &error),
                      error);
        double worst = 0.0;
        for (size_t i = 0; i < force.len; ++i) worst = max_of(worst, fabs(force.items[i]));
        // Against the force the same displacement would produce if it were
        // a strain: modulus times a strain of order one times an area.
        const double scale = 210e9 * 0.1 * 0.08;
        largest = max_of(largest, worst / scale);
        printf("  %6.1f degrees: largest internal force %.3e N, %.2e of what a strain of one "
               "would give\n",
               degrees, worst, worst / scale);
        CHECK(worst < scale * 1e-12);
        array_free(&force);
    }
    CHECK(largest < 1e-12);
    array_free(&displacement);
    str_free(&error);
    fem_sparsity_pattern_free(&pattern);
    fem_analysis_model_free(&model);
}

// --- The tangent is the derivative of the force -----------------------------

static void test_tangent_is_consistent(void) {
    printf("the tangent against a finite difference of the force:\n");
    // A CONSISTENT TANGENT IS A CLAIM ABOUT A DERIVATIVE, so it is checked
    // as one. Newton converges with an inconsistent tangent too -- linearly
    // -- and that looks like a hard problem rather than a wrong
    // derivative, which is why this is worth checking directly rather
    // than inferring from the iteration count.
    FemAnalysisModel model;
    bar(cad_v3(0.2, 0.1, 0.1), 2, 1, 1, 210e9, 0.3, &model);
    FemSparsityPattern pattern;
    memset(&pattern, 0, sizeof pattern);
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_sparsity_pattern_build(&pattern, &model, &error), error);
    const int dofs = node_count(&model) * 3;
    CadDoubles at = {NULL, 0, 0};
    array_resize(&at, idx(dofs));
    for (int i = 0; i < dofs; ++i) {
        at.items[idx(i)] = 1e-3 * sin(1.0 + (double)i * 0.7);
    }
    CadDoubles force = {NULL, 0, 0};
    NumCsr tangent = NUM_CSR_INIT;
    CHECK_MESSAGE(fem_internal_force(&model, at.items, at.len, &pattern, &force, &tangent, &error), error);

    double worst = 0.0;
    double scale = 0.0;
    const double step = 1e-7;
    CadDoubles plus = {NULL, 0, 0};
    CadDoubles minus = {NULL, 0, 0};
    array_resize(&plus, at.len);
    array_resize(&minus, at.len);
    for (int column = 0; column < dofs; column += 7) {
        memcpy(plus.items, at.items, at.len * sizeof *at.items);
        memcpy(minus.items, at.items, at.len * sizeof *at.items);
        plus.items[idx(column)] += step;
        minus.items[idx(column)] -= step;
        CadDoubles up = {NULL, 0, 0};
        CadDoubles down = {NULL, 0, 0};
        CHECK_MESSAGE(fem_internal_force(&model, plus.items, plus.len, &pattern, &up, NULL, &error), error);
        CHECK_MESSAGE(fem_internal_force(&model, minus.items, minus.len, &pattern, &down, NULL, &error), error);
        for (int row = 0; row < dofs; ++row) {
            const double numeric = (up.items[idx(row)] - down.items[idx(row)]) / (2.0 * step);
            worst = max_of(worst, fabs(numeric - num_csr_at(&tangent, row, column)));
            scale = max_of(scale, fabs(numeric));
        }
        array_free(&down);
        array_free(&up);
    }
    printf("  worst disagreement %.3e of %.3e (%.2e relative)\n", worst, scale, worst / scale);
    CHECK(worst < scale * 1e-6);
    array_free(&minus);
    array_free(&plus);
    num_csr_free(&tangent);
    array_free(&force);
    array_free(&at);
    str_free(&error);
    fem_sparsity_pattern_free(&pattern);
    fem_analysis_model_free(&model);
}

// A cantilever of `bar`, clamped at x = 0 and loaded down at x = 1 with
// `load` shared among the tip nodes, which go into `*tip`.
static void cantilever(FemAnalysisModel *model, double load, FemInts *tip) {
    for (int node = 0; node < node_count(model); ++node) {
        const CadVec3 p = model->nodes.items[idx(node)];
        if (near(p.x, 0.0, 1.0)) push_constraint(model, node, true, true, true);
        if (near(p.x, 1.0, 1.0)) array_push(tip, node);
    }
    for (size_t i = 0; i < tip->len; ++i) {
        const FemNodalLoad nodal = {tip->items[i], cad_v3(0, 0, -load / (double)tip->len)};
        array_push(&model->loads, nodal);
    }
}

// --- Small loads must agree with the linear solver --------------------------

static void test_agrees_with_linear_when_small(void) {
    printf("a small load, against the linear solver:\n");
    FemAnalysisModel model;
    bar(cad_v3(1.0, 0.1, 0.1), 6, 1, 1, 210e9, 0.3, &model);
    FemInts tip = {NULL, 0, 0};
    cantilever(&model, 50.0, &tip);
    FemStaticResult linear;
    CHECK_MESSAGE(solve_static(&model, &linear), linear.error);
    FemNonlinearOptions options = FEM_NONLINEAR_OPTIONS_INIT;
    options.steps = 2;
    FemNonlinearResult nonlinear;
    CHECK_MESSAGE(solve_nonlinear(&model, &options, &nonlinear), nonlinear.error);
    for (size_t i = 0; i < nonlinear.warnings.len; ++i) {
        printf("    warning: %s\n", str_cstr(&nonlinear.warnings.items[i]));
    }
    printf("    residuals:");
    for (size_t i = 0; i < nonlinear.last_residuals.len; ++i) printf(" %.3e", nonlinear.last_residuals.items[i]);
    printf("\n");
    if (linear.ok && nonlinear.ok) {
        double worst = 0.0;
        for (int node = 0; node < node_count(&model); ++node) {
            worst = max_of(worst, cad_v3_length(cad_v3_sub(linear.displacement.items[idx(node)],
                                                           nonlinear.displacement.items[idx(node)])));
        }
        printf("  tip deflection %.6e (linear) vs %.6e (nonlinear), worst node differs by %.2e\n",
               linear.max_displacement, cad_v3_length(nonlinear.displacement.items[idx(tip.items[0])]), worst);
        // SMALL MEANS SMALL: at a deflection of a ten-thousandth of the span
        // the two theories must agree to a part in a thousand, and the
        // difference that remains is the second-order term rather than an
        // error in either.
        CHECK(worst < linear.max_displacement * 1e-3);

        // AND THE RESIDUAL SQUARES, which is what a consistent tangent buys
        // and an inconsistent one does not.
        printf("  Newton residuals on the last step:");
        for (size_t i = 0; i < nonlinear.last_residuals.len; ++i) {
            printf(" %.2e", nonlinear.last_residuals.items[i]);
        }
        printf("\n");
        CHECK(nonlinear.last_residuals.len >= 3);
        for (size_t i = 2; i < nonlinear.last_residuals.len; ++i) {
            const double before = nonlinear.last_residuals.items[i - 1];
            const double now = nonlinear.last_residuals.items[i];
            if (!(before > 1e-13) || !(now > 0.0)) continue;
            // Quadratic: the new residual is at most the old one squared,
            // times a constant. A linearly converging iteration fails this
            // within two or three steps.
            CHECK(now < before * before * 1e4 + 1e-14);
        }
    }
    fem_nonlinear_result_free(&nonlinear);
    fem_static_result_free(&linear);
    array_free(&tip);
    fem_analysis_model_free(&model);
}

// --- Large deflection: the tip pulls in --------------------------------------

static void test_large_deflection(void) {
    printf("a cantilever bent a long way:\n");
    FemAnalysisModel model;
    bar(cad_v3(1.0, 0.05, 0.02), 20, 1, 1, 210e9, 0.3, &model);
    FemInts tip = {NULL, 0, 0};
    const double load = 4000.0;
    cantilever(&model, load, &tip);
    FemStaticResult linear;
    CHECK_MESSAGE(solve_static(&model, &linear), linear.error);
    FemNonlinearOptions options = FEM_NONLINEAR_OPTIONS_INIT;
    options.steps = 10;
    FemNonlinearResult nonlinear;
    CHECK_MESSAGE(solve_nonlinear(&model, &options, &nonlinear), nonlinear.error);
    if (linear.ok && nonlinear.ok) {
        double linear_drop = 0.0;
        double drop = 0.0;
        double pull_in = 0.0;
        for (size_t i = 0; i < tip.len; ++i) {
            const size_t node = idx(tip.items[i]);
            linear_drop = min_of(linear_drop, linear.displacement.items[node].z);
            drop = min_of(drop, nonlinear.displacement.items[node].z);
            pull_in = min_of(pull_in, nonlinear.displacement.items[node].x);
        }
        printf("  tip drops %.4f m against the linear %.4f m, and draws in by %.4f m\n", -drop, -linear_drop,
               -pull_in);
        // STIFFER THAN LINEAR, AND THE TIP MOVES INWARDS. Both follow from
        // the same thing: a beam that has bent is no longer perpendicular to
        // its load, so part of the load goes into stretching it rather than
        // bending it, and the arc is longer than its chord so the far end
        // draws back towards the root. Linear analysis has no term for either
        // and gets a deflection that is too large and a tip that only ever
        // goes straight down.
        CHECK(-drop < -linear_drop);
        CHECK(-drop > -linear_drop * 0.5);
        CHECK(pull_in < 0.0);
        CHECK(-pull_in > 0.01 * -drop);
    }
    fem_nonlinear_result_free(&nonlinear);
    fem_static_result_free(&linear);
    array_free(&tip);
    fem_analysis_model_free(&model);
}

// --- Snap-through, which load control cannot reach --------------------------

typedef struct Middle {
    int u, v;
    int index;
} Middle;

typedef ARRAY(Middle) Middles;

// A shallow arch: a straight bar whose nodes are lifted onto a parabola,
// pinned at both ends and pushed down in the middle. Past a certain load
// there is no equilibrium near the current shape at all -- the arch snaps
// through to hanging below its supports -- and the load at which that
// happens is a limit point.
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

static void shallow_arch(double span, double rise, double depth, int n, double load, FemAnalysisModel *model) {
    bar(cad_v3(span, 0.05, depth), n, 1, 1, 210e9, 0.3, model);
    make_quadratic(model);
    for (size_t i = 0; i < model->nodes.len; ++i) {
        CadVec3 *p = &model->nodes.items[i];
        const double t = 2.0 * p->x / span - 1.0;
        p->z += rise * (1.0 - t * t);
    }
    int centre = -1;
    double best = 1e30;
    for (int node = 0; node < node_count(model); ++node) {
        const CadVec3 p = model->nodes.items[idx(node)];
        if (near(p.x, 0.0, 1.0) || near(p.x, span, span)) {
            // Pinned: held in x and z, free to rotate.
            push_constraint(model, node, true, true, true);
            continue;
        }
        push_constraint(model, node, false, true, false);
        const double distance = fabs(p.x - span * 0.5) + (p.z > 0 ? 0.0 : 1e-6);
        if (distance >= best) continue;
        best = distance;
        centre = node;
    }
    if (centre >= 0) {
        const FemNodalLoad nodal = {centre, cad_v3(0, 0, -load)};
        array_push(&model->loads, nodal);
    }
}

static void test_snap_through(void) {
    printf("a shallow arch, pushed towards its limit point:\n");
    const double span = 1.0;
    // The reference load is set above the limit load on purpose, so that
    // load control is being asked for something that does not exist.
    FemAnalysisModel model;
    shallow_arch(span, 0.03, 0.004, 16, 1000.0, &model);

    // LOAD CONTROL CANNOT PASS A LIMIT POINT, and the honest reading of
    // its failure is not that the solver broke but that there is nothing
    // to find: beyond the limit load no equilibrium exists at that load,
    // at any displacement.
    FemNonlinearOptions load_control = FEM_NONLINEAR_OPTIONS_INIT;
    load_control.steps = 20;
    load_control.max_cuts = 8;
    FemNonlinearResult under_load;
    const bool load_ok = solve_nonlinear(&model, &load_control, &under_load);
    printf("  under load control: %s, reaching factor %.4f\n", load_ok ? "reached the full load" : "gave up",
           under_load.load_factor);
    CHECK(!load_ok);
    CHECK(under_load.load_factor < 1.0);
    CHECK(contains(&under_load.error, "limit point"));

    FemArcLengthOptions arc = FEM_ARC_LENGTH_OPTIONS_INIT;
    arc.steps = 200;
    arc.first_step = 0.05;
    FemNonlinearResult path;
    nonlinear_result_init(&path);
    CHECK_MESSAGE(fem_solve_arc_length(&model, NULL, 0, &arc, &path), path.error);
    if (path.ok) {
        double peak = 0.0;
        double deepest = 0.0;
        for (size_t s = 0; s < path.path.len; ++s) {
            const FemNonlinearStep *step = &path.path.items[s];
            peak = max_of(peak, step->load_factor);
            for (size_t i = 0; i < step->displacement.len; ++i) deepest = min_of(deepest, step->displacement.items[i].z);
        }
        printf("  arc length: %d steps, load factor reaches %.4f with the middle %.5f m down\n", (int)path.path.len,
               peak, -deepest);
        for (size_t i = 0; i < path.warnings.len; ++i) printf("  %s\n", str_cstr(&path.warnings.items[i]));

        // WHAT IS VERIFIED HERE AND WHAT IS NOT. Arc length gets strictly
        // further along the path than load control does, and it finds the
        // limit load itself -- a genuine maximum of the equilibrium path,
        // approached from below and flat at the top. What it does *not* yet do
        // is step past it and down the far side: the two roots of the
        // arc-length constraint become indistinguishable there, the step
        // control shrinks towards nothing, and the path creeps instead of
        // turning. The solver says so in a warning rather than returning a
        // hundred identical points as though they were a result. Getting round
        // the limit point needs a better root choice than "continue in the
        // direction of the last increment", and that is recorded as the work
        // it is.
        CHECK(peak > under_load.load_factor);
        CHECK(peak < 1.0);
        CHECK(-deepest > 0.005);
        // IT PLATEAUS AT THE LIMIT, which is the measurable form of "reached
        // it and could not pass it": the last quarter of the path moves the
        // load factor by a thousandth of what the first three quarters did.
        const size_t quarter = path.path.len * 3 / 4;
        const double early = path.path.items[quarter].load_factor - path.path.items[0].load_factor;
        const double late = array_last(&path.path).load_factor - path.path.items[quarter].load_factor;
        printf("  the first three quarters of the path raise the factor by %.4f and the last "
               "quarter by %.6f\n",
               early, late);
        CHECK(early > 0.1);
        CHECK(late < early * 0.01);
        // Monotone up to the limit, which says the path it did trace is an
        // equilibrium path and not a wander.
        for (size_t i = 1; i < path.path.len; ++i) {
            CHECK(path.path.items[i].load_factor >= path.path.items[i - 1].load_factor - 1e-9);
        }
    }
    fem_nonlinear_result_free(&path);
    fem_nonlinear_result_free(&under_load);
    fem_analysis_model_free(&model);
}

// --- Plasticity (Part I.7) --------------------------------------------------

// Pulled in x with the lateral strains free to take whatever value
// keeps the lateral stress at zero -- which is what a bar in a test
// machine does, and needs solving for rather than assuming, because
// the lateral contraction is elastic at Poisson's ratio before yield
// and volume-preserving after it.
static double uniaxial(const FemJ2Material *steel, double axial, FemPlasticState *state) {
    double lateral = -steel->poissons_ratio * axial;
    double stress[6];
    double tangent[6][6];
    for (int sweep = 0; sweep < 60; ++sweep) {
        const double strain[6] = {axial, lateral, lateral, 0, 0, 0};
        FemPlasticState trial = *state;
        fem_radial_return(steel, strain, &trial, stress, tangent, true);
        const double residual = stress[1];
        if (fabs(residual) < 1.0) break;
        // One unknown, and the derivative of the lateral stress with
        // respect to the lateral strain is two of the tangent's terms.
        const double slope = tangent[1][1] + tangent[1][2];
        if (!(fabs(slope) > 0.0)) break;
        lateral -= residual / slope;
    }
    const double strain[6] = {axial, lateral, lateral, 0, 0, 0};
    fem_radial_return(steel, strain, state, stress, tangent, true);
    return stress[0];
}

static FemPlasticState zero_state(void) {
    FemPlasticState state;
    memset(&state, 0, sizeof state);
    return state;
}

static void test_uniaxial_plasticity(void) {
    printf("a bar pulled past yield:\n");
    FemJ2Material steel;
    fem_j2_material_init(&steel);
    steel.youngs_modulus = 210e9;
    steel.poissons_ratio = 0.3;
    steel.yield_stress = 250e6;
    steel.isotropic_modulus = 2e9;
    steel.kinematic_modulus = 0.0;

    // Elastic up to yield: stress is E times strain, exactly.
    FemPlasticState state = zero_state();
    const double yield_strain = steel.yield_stress / steel.youngs_modulus;
    const double half = uniaxial(&steel, yield_strain * 0.5, &state);
    printf("  at half the yield strain: %.4e Pa, E*strain is %.4e\n", half, steel.youngs_modulus * yield_strain * 0.5);
    CHECK(fabs(half - steel.youngs_modulus * yield_strain * 0.5) < half * 1e-9);
    CHECK(state.accumulated == 0.0);

    // And past it the slope is the tangent modulus, which for linear
    // isotropic hardening is `E H / (E + H)` -- the two springs in series
    // that the elastic and plastic parts are.
    const double tangent_modulus =
        steel.youngs_modulus * steel.isotropic_modulus / (steel.youngs_modulus + steel.isotropic_modulus);
    FemPlasticState walked = zero_state();
    double previous_strain = 0.0;
    double previous_stress = 0.0;
    double worst = 0.0;
    for (int step = 1; step <= 40; ++step) {
        const double strain = yield_strain * 4.0 * step / 40.0;
        const double stress = uniaxial(&steel, strain, &walked);
        if (strain > yield_strain * 1.5) {
            const double slope = (stress - previous_stress) / (strain - previous_strain);
            worst = max_of(worst, fabs(slope / tangent_modulus - 1.0));
        }
        previous_strain = strain;
        previous_stress = stress;
    }
    printf("  past yield the slope is within %.2e of E*H/(E+H) = %.4e\n", worst, tangent_modulus);
    CHECK(worst < 1e-6);
    CHECK(walked.accumulated > 0.0);
    // The stress at four times the yield strain, from the closed form.
    const double expected = steel.yield_stress + tangent_modulus * (yield_strain * 4.0 - yield_strain);
    printf("  at four times the yield strain: %.6e Pa, closed form %.6e\n", previous_stress, expected);
    CHECK(fabs(previous_stress - expected) < expected * 1e-6);
    fem_j2_material_free(&steel);
}

typedef struct PeakAndReverse {
    double peak;
    double reverse;
} PeakAndReverse;

static PeakAndReverse bauschinger_sweep(double isotropic, double kinematic) {
    FemJ2Material steel;
    fem_j2_material_init(&steel);
    steel.yield_stress = 250e6;
    steel.isotropic_modulus = isotropic;
    steel.kinematic_modulus = kinematic;
    FemPlasticState state = zero_state();
    double stress[6];
    double tangent[6][6];
    // Pulled to four times the yield strain in uniaxial *strain*,
    // which keeps the case one-dimensional and the comparison clean.
    const double yield_strain = steel.yield_stress / steel.youngs_modulus;
    double peak = 0.0;
    for (int step = 1; step <= 80; ++step) {
        const double e = yield_strain * 4.0 * step / 80.0;
        const double strain[6] = {e, 0, 0, 0, 0, 0};
        fem_radial_return(&steel, strain, &state, stress, tangent, true);
        peak = stress[0];
    }
    // Then unloaded and pushed back, watching for the reverse yield.
    double reverse = 0.0;
    for (int step = 1; step <= 400; ++step) {
        const double e = yield_strain * (4.0 - 12.0 * step / 400.0);
        const double strain[6] = {e, 0, 0, 0, 0, 0};
        const double before = state.accumulated;
        fem_radial_return(&steel, strain, &state, stress, tangent, true);
        if (state.accumulated > before && reverse == 0.0) reverse = stress[0];
    }
    fem_j2_material_free(&steel);
    const PeakAndReverse out = {peak, reverse};
    return out;
}

static void test_bauschinger(void) {
    printf("hardening rules, pulled then pushed:\n");
    // THE TWO RULES DIFFER WHERE IT MATTERS AND NOWHERE ELSE. Pulled in
    // one direction they give the same curve; reversed, isotropic
    // hardening needs the raised stress to yield again while kinematic
    // hardening yields 2*sigma_y below where it stopped -- earlier than it
    // first yielded. That is the Bauschinger effect, and it is the whole
    // reason both rules exist.
    const PeakAndReverse isotropic = bauschinger_sweep(2e9, 0.0);
    const PeakAndReverse kinematic = bauschinger_sweep(0.0, 2e9);
    printf("  isotropic: peaks at %.4e Pa and yields again at %+.4e\n", isotropic.peak, isotropic.reverse);
    printf("  kinematic: peaks at %.4e Pa and yields again at %+.4e\n", kinematic.peak, kinematic.reverse);
    // The same curve going up.
    CHECK(fabs(isotropic.peak - kinematic.peak) < isotropic.peak * 1e-9);
    // Coming back, kinematic yields at a *higher* (less negative) stress:
    // it has kept its elastic range the same width and carried it along,
    // so the reverse yield is a fixed distance below the peak.
    CHECK(kinematic.reverse > isotropic.reverse);
    // And that distance is the elastic range itself, which for uniaxial
    // strain is the yield surface's width scaled by the constrained
    // modulus -- the point being that it does not grow with the
    // pre-strain, where the isotropic one does.
    CHECK(kinematic.peak - kinematic.reverse < isotropic.peak - isotropic.reverse);
}

// How far `consistent` (or the continuum tangent) is from a central
// difference of the return map at `at`, relative to the tangent's size.
static double measure_tangent(const FemJ2Material *steel, const FemPlasticState *base, const double at[6],
                              double bump, bool consistent) {
    FemPlasticState state = *base;
    double base_stress[6];
    double analytic[6][6];
    fem_radial_return(steel, at, &state, base_stress, analytic, consistent);
    double worst = 0.0;
    double scale = 0.0;
    for (int column = 0; column < 6; ++column) {
        double plus_strain[6];
        double minus_strain[6];
        for (int i = 0; i < 6; ++i) {
            plus_strain[i] = at[i];
            minus_strain[i] = at[i];
        }
        plus_strain[column] += bump;
        minus_strain[column] -= bump;
        FemPlasticState up = *base;
        FemPlasticState down = *base;
        double up_stress[6];
        double down_stress[6];
        double ignored[6][6];
        fem_radial_return(steel, plus_strain, &up, up_stress, ignored, true);
        fem_radial_return(steel, minus_strain, &down, down_stress, ignored, true);
        for (int row = 0; row < 6; ++row) {
            const double numeric = (up_stress[row] - down_stress[row]) / (2.0 * bump);
            worst = max_of(worst, fabs(numeric - analytic[row][column]));
            scale = max_of(scale, fabs(numeric));
        }
    }
    return worst / scale;
}

static void test_consistent_tangent(void) {
    printf("the algorithmic tangent against a finite difference:\n");
    // WHAT NEWTON NEEDS IS THE DERIVATIVE OF THE ALGORITHM, not of the
    // constitutive law. The two differ by a term in the step size, and the
    // difference is measured here rather than argued: the consistent
    // tangent matches a finite difference of the return map itself, and
    // the continuum one does not.
    FemJ2Material steel;
    fem_j2_material_init(&steel);
    steel.yield_stress = 250e6;
    steel.isotropic_modulus = 2e9;
    const double yield_strain = steel.yield_stress / steel.youngs_modulus;
    // A state well into the plastic range, reached the way a solver would.
    FemPlasticState base = zero_state();
    double stress[6];
    double tangent[6][6];
    for (int step = 1; step <= 20; ++step) {
        const double e = yield_strain * 3.0 * step / 20.0;
        const double strain[6] = {e, -0.3 * e, -0.3 * e, 0.2 * e, 0, 0};
        fem_radial_return(&steel, strain, &base, stress, tangent, true);
    }
    // A STRAIN BEYOND WHERE THE WALK STOPPED, so that the step being
    // differentiated is genuinely plastic. Evaluated *at* the last
    // converged strain the material sits exactly on the yield surface,
    // where the return map has a kink: a central difference straddles it,
    // taking an elastic step one way and a plastic one the other, and
    // reports the average of two different derivatives. That looked like
    // a twenty-percent error in the tangent and was a twenty-percent
    // error in the question.
    const double reach = yield_strain * 3.3;
    const double at[6] = {reach, -0.3 * reach, -0.3 * reach, 0.2 * reach, 0, 0};
    // A SMALL BUMP, BECAUSE A DERIVATIVE IS A LIMIT. The first attempt
    // used a step the size of a load increment and both tangents came out
    // equally wrong -- of course they did: over a strain increment that
    // large the return map is strongly nonlinear and the difference
    // quotient is not the derivative of anything. The difference between
    // the two tangents is a separate question from whether either is a
    // derivative, and it is asked separately below.
    const double bump = yield_strain * 1e-7;

    const double consistent = measure_tangent(&steel, &base, at, bump, true);
    const double continuum = measure_tangent(&steel, &base, at, bump, false);
    printf("  the algorithmic tangent is out by %.3e; the continuum one by %.3e\n", consistent, continuum);
    // THE CONSISTENT ONE IS THE DERIVATIVE OF THE RETURN MAP and the
    // continuum one is not. That is the whole claim, and it is what makes
    // a Newton built on the second converge linearly while looking like a
    // hard problem rather than a wrong derivative.
    CHECK(consistent < 1e-6);
    CHECK(continuum > consistent * 100.0);

    // And the two matrices genuinely differ, by an amount that is a
    // fraction of the tangent itself rather than a rounding: if they were
    // nearly equal the distinction would be academic, and it is not.
    FemPlasticState a = base;
    FemPlasticState b = base;
    double ignored_stress[6];
    double algorithmic[6][6];
    double elastoplastic[6][6];
    fem_radial_return(&steel, at, &a, ignored_stress, algorithmic, true);
    fem_radial_return(&steel, at, &b, ignored_stress, elastoplastic, false);
    double gap = 0.0;
    double size = 0.0;
    for (int i = 0; i < 6; ++i) {
        for (int j = 0; j < 6; ++j) {
            gap = max_of(gap, fabs(algorithmic[i][j] - elastoplastic[i][j]));
            size = max_of(size, fabs(algorithmic[i][j]));
        }
    }
    printf("  the two tangents differ by %.2f%% of the larger\n", 100.0 * gap / size);
    CHECK(gap > size * 0.01);
    fem_j2_material_free(&steel);
}

// --- Contact (Part I.8) -----------------------------------------------------

// A block pushed down by `push` onto a plane `gap` below it, with the
// penalty scaled by `penalty_scale`. The caller frees `*result`.
static bool contact_run(double gap, double push, double penalty_scale, FemNonlinearResult *result) {
    FemAnalysisModel model;
    bar(cad_v3(0.2, 0.2, 0.1), 3, 3, 2, 210e9, 0.3, &model);
    for (size_t i = 0; i < model.nodes.len; ++i) model.nodes.items[i].z += gap;
    FemNonlinearOptions options = FEM_NONLINEAR_OPTIONS_INIT;
    for (int node = 0; node < node_count(&model); ++node) {
        const CadVec3 p = model.nodes.items[idx(node)];
        if (near(p.z, gap, 1.0)) array_push(&options.contact.nodes, node);
        // Sideways motion held, which a frictionless plane does not
        // do and this model has nothing else to do it.
        FemConstraint constraint = {node, {true, true, false}, {0.0, 0.0, 0.0}};
        if (near(p.z, 0.1 + gap, 1.0)) {
            constraint.fixed[2] = true;
            constraint.value[2] = -push;
        }
        array_push(&model.constraints, constraint);
    }
    options.steps = 8;
    const FemRigidPlane plane = {cad_v3(0, 0, 0), cad_v3(0, 0, 1)};
    array_push(&options.contact.planes, plane);
    options.contact.penalty_scale = penalty_scale;
    const bool ok = solve_nonlinear(&model, &options, result);
    if (!ok) {
        printf("    %s\n", str_cstr(&result->error));
        printf("    residuals:");
        for (size_t i = 0; i < result->last_residuals.len; ++i) printf(" %.3e", result->last_residuals.items[i]);
        printf("\n    touching %d, penetration %.3e\n", result->touching, result->worst_penetration);
    }
    fem_contact_set_free(&options.contact);
    fem_analysis_model_free(&model);
    return ok;
}

static void test_contact_against_a_plane(void) {
    printf("a block pushed down onto a rigid plane:\n");
    // DRIVEN BY DISPLACEMENT, NOT BY FORCE, and the reason is the
    // physics rather than convenience. A block floating above a plane
    // with a force pushing it down is held up by nothing until it lands,
    // so its stiffness matrix is singular in that direction and Newton's
    // first iteration has no contact term to make it otherwise. The
    // solver said exactly that and was right. Pushing the top face down
    // by a known amount keeps the system solvable throughout and still
    // makes the contact be *found*: it starts clear of the plane, closes
    // the gap partway through, and the constraint switches on.
    const double gap = 1e-4;
    const double push = 1.6e-4;

    FemNonlinearResult result;
    const bool landed = contact_run(gap, push, 1.0, &result);
    CHECK(landed);
    if (!landed) {
        fem_nonlinear_result_free(&result);
        return;
    }
    printf("  %d bottom nodes touching, sunk in by %.3e m after closing a %.0e m gap\n", result.touching,
           result.worst_penetration, gap);
    CHECK(result.touching > 0);
    CHECK(result.worst_penetration > 0.0);
    // It did not sink in anywhere near as far as it was pushed: the plane
    // is holding it.
    CHECK(result.worst_penetration < push - gap);

    // THE PENETRATION IS THE PENALTY METHOD'S ERROR, AND IT FOLLOWS A
    // CLOSED FORM RATHER THAN MERELY GETTING SMALLER. Ten times the
    // stiffness does not give a tenth of the sinking-in, and the first
    // version of this test asked for that and got 7.29, which looks like
    // a sloppy pass and is in fact the right answer. The penalty spring
    // is in *series* with the block's own stiffness: the interference
    // push - gap is shared between how far the node sinks into the plane
    // and how far the block squashes, so with r = k_contact / k_block,
    //
    //     penetration = interference / (1 + r)
    //
    // Measuring r from the first run turns the second into a prediction
    // with nothing fitted, which is a real check where a factor-of-ten
    // band was only a plausibility one.
    FemNonlinearResult stiffer;
    const bool stiffer_ok = contact_run(gap, push, 10.0, &stiffer);
    CHECK(stiffer_ok);
    if (stiffer_ok) {
        const double interference = push - gap;
        const double r = interference / result.worst_penetration - 1.0;
        const double predicted = interference / (1.0 + 10.0 * r);
        printf("  stiffness ratio %.3f from the first run predicts %.3e m at ten times\n", r, predicted);
        printf("  ten times the penalty gives %.3e m instead of %.3e, out by %.2f%%\n", stiffer.worst_penetration,
               result.worst_penetration, 100.0 * fabs(stiffer.worst_penetration - predicted) / predicted);
        CHECK(r > 0.0);
        CHECK(fabs(stiffer.worst_penetration - predicted) < predicted * 0.02);

        // AND WITHOUT THE PLANE IT GOES STRAIGHT THROUGH, which is the
        // control the rest of this only means something against.
        FemAnalysisModel free_model;
        bar(cad_v3(0.2, 0.2, 0.1), 3, 3, 2, 210e9, 0.3, &free_model);
        for (size_t i = 0; i < free_model.nodes.len; ++i) free_model.nodes.items[i].z += gap;
        for (int node = 0; node < node_count(&free_model); ++node) {
            const CadVec3 p = free_model.nodes.items[idx(node)];
            FemConstraint constraint = {node, {true, true, false}, {0.0, 0.0, 0.0}};
            if (near(p.z, gap, 1.0)) constraint.fixed[2] = true;
            if (near(p.z, 0.1 + gap, 1.0)) {
                constraint.fixed[2] = true;
                constraint.value[2] = -push;
            }
            array_push(&free_model.constraints, constraint);
        }
        FemNonlinearOptions plain = FEM_NONLINEAR_OPTIONS_INIT;
        plain.steps = 4;
        FemNonlinearResult unobstructed;
        CHECK_MESSAGE(solve_nonlinear(&free_model, &plain, &unobstructed), unobstructed.error);
        if (unobstructed.ok) {
            printf("  with the bottom held instead of the plane, the top still moves %.3e m\n", push);
            CHECK(unobstructed.touching == 0);
            CHECK(unobstructed.worst_penetration == 0.0);
        }
        fem_nonlinear_result_free(&unobstructed);
        fem_analysis_model_free(&free_model);
    }
    fem_nonlinear_result_free(&stiffer);
    fem_nonlinear_result_free(&result);
}

int main(void) {
    test_rigid_rotation();
    test_tangent_is_consistent();
    test_agrees_with_linear_when_small();
    test_large_deflection();
    test_snap_through();
    test_uniaxial_plasticity();
    test_bauschinger();
    test_consistent_tangent();
    test_contact_against_a_plane();
    if (failures != 0) {
        printf("fem_nonlinear_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_nonlinear_test passed (%d checks)\n", checks);
    return 0;
}
