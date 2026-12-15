// Part J.5: error estimation and the adaptive loop, verified.

#include "fem_adapt.h"

#include "cad_feature.h"
#include "cad_pcurve.h"
#include "cad_surface.h"
#include "fem_elem.h"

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

#define CHECK(x) check((x), #x, __LINE__)

static size_t idx(int i) { return (size_t)i; }
// std::max's rule: the first unless the second is larger.
static double max_of(double a, double b) { return a < b ? b : a; }

static const double kPi = 3.14159265358979323846;
static const double kE = 1.0;
static const double kNu = 0.3;
#define kMu (kE / (2.0 * (1.0 + kNu)))

// The same divergence-free manufactured solution Part H.6 uses: the curl
// of (0, 0, sin pi x sin pi y sin pi z), whose Laplacian is -3 pi^2 times
// itself, so the body force that produces it is 3 pi^2 mu u and the exact
// stress is twice the shear modulus times the strain -- no Lame term,
// because the trace of the strain vanishes identically.
static CadVec3 exact(CadVec3 p) {
    const double sx = sin(kPi * p.x), sy = sin(kPi * p.y), sz = sin(kPi * p.z);
    const double cx = cos(kPi * p.x), cy = cos(kPi * p.y);
    return cad_v3(kPi * sx * cy * sz, -kPi * cx * sy * sz, 0.0);
}

static FemStressTensor exact_stress(CadVec3 p) {
    const double sx = sin(kPi * p.x), sy = sin(kPi * p.y), sz = sin(kPi * p.z);
    const double cx = cos(kPi * p.x), cy = cos(kPi * p.y), cz = cos(kPi * p.z);
    const double k = kPi * kPi;
    FemStressTensor out = {{0, 0, 0, 0, 0, 0}};
    out.s[0] = 2.0 * kMu * k * cx * cy * sz;
    out.s[1] = -2.0 * kMu * k * cx * cy * sz;
    out.s[4] = -kMu * k * cx * sy * cz;
    out.s[5] = kMu * k * sx * cy * cz;
    return out;
}

static CadVec3 body_force(CadVec3 p) { return cad_v3_scale(exact(p), 3.0 * kPi * kPi * kMu); }

static int node_count(const FemAnalysisModel *model) { return fem_analysis_model_node_count(model); }
static int element_count(const FemAnalysisModel *model) { return fem_analysis_model_element_count(model); }

// The caller frees `*model` (fem_analysis_model_free).
static void cube(int m, FemAnalysisModel *model) {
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
                array_push(&model->nodes, cad_v3((double)i / m, (double)j / m, (double)k / m));
            }
        }
    }
#define AT(i, j, k) (((k) * side + (j)) * side + (i))
    for (int k = 0; k < m; ++k) {
        for (int j = 0; j < m; ++j) {
            for (int i = 0; i < m; ++i) {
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

// The scratch an integration over an element needs.
typedef struct Scratch {
    FemQuadraturePoints rule;
    CadDoubles n, dn, dn_xyz;
    CadVec3s corner;
    Str error;
} Scratch;

static void scratch_free(Scratch *s) {
    str_free(&s->error);
    array_free(&s->corner);
    array_free(&s->dn_xyz);
    array_free(&s->dn);
    array_free(&s->n);
    array_free(&s->rule);
}

static void gather_corners(const FemAnalysisModel *model, const FemBoundElement *element, CadVec3s *corner) {
    array_clear(corner);
    for (size_t a = 0; a < element->nodes.len; ++a) {
        array_push(corner, model->nodes.items[idx(element->nodes.items[a])]);
    }
}

static CadVec3 interpolate(const FemBoundElement *element, const CadVec3s *corner, const CadDoubles *n) {
    CadVec3 where = cad_v3(0, 0, 0);
    for (size_t a = 0; a < element->nodes.len; ++a) {
        where = cad_v3_add(where, cad_v3_scale(corner->items[a], n->items[a]));
    }
    return where;
}

static void apply_body_force(FemAnalysisModel *model) {
    CadDoubles load = {NULL, 0, 0};
    array_resize(&load, idx(node_count(model) * 3));
    Scratch s = {{NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}, STR_INIT};
    for (size_t e = 0; e < model->elements.len; ++e) {
        const FemBoundElement *element = &model->elements.items[e];
        if (!fem_quadrature(element->shape, 4, &s.rule, &s.error)) continue;
        gather_corners(model, element, &s.corner);
        for (size_t q = 0; q < s.rule.len; ++q) {
            const FemQuadraturePoint *point = &s.rule.items[q];
            fem_shape_functions(element->shape, point->at, &s.n, &s.dn);
            const double determinant = fem_element_jacobian(element->shape, s.corner.items, s.dn.items, &s.dn_xyz);
            const CadVec3 where = interpolate(element, &s.corner, &s.n);
            const CadVec3 force = cad_v3_scale(body_force(where), determinant * point->weight);
            for (size_t a = 0; a < element->nodes.len; ++a) {
                load.items[idx(element->nodes.items[a] * 3 + 0)] += force.x * s.n.items[a];
                load.items[idx(element->nodes.items[a] * 3 + 1)] += force.y * s.n.items[a];
                load.items[idx(element->nodes.items[a] * 3 + 2)] += force.z * s.n.items[a];
            }
        }
    }
    for (int node = 0; node < node_count(model); ++node) {
        const CadVec3 force =
            cad_v3(load.items[idx(node * 3)], load.items[idx(node * 3 + 1)], load.items[idx(node * 3 + 2)]);
        if (cad_v3_length_squared(force) == 0.0) continue;
        const FemNodalLoad nodal = {node, force};
        array_push(&model->loads, nodal);
    }
    scratch_free(&s);
    array_free(&load);
}

static void constrain_boundary(FemAnalysisModel *model) {
    for (int node = 0; node < node_count(model); ++node) {
        const CadVec3 p = model->nodes.items[idx(node)];
        if (!(p.x == 0.0 || p.x == 1.0 || p.y == 0.0 || p.y == 1.0 || p.z == 0.0 || p.z == 1.0)) {
            continue;
        }
        const CadVec3 value = exact(p);
        const FemConstraint constraint = {node, {true, true, true}, {value.x, value.y, value.z}};
        array_push(&model->constraints, constraint);
    }
}

// The true error in the energy norm, element by element: the integral of
// (sigma_exact - sigma_h) against the compliance. THE SAME NORM THE
// ESTIMATE IS IN, which is the only way the two are comparable -- an
// effectivity index computed against an L2 error would be measuring two
// different things and would still come out near one on a fine enough
// mesh.
static bool true_error(const FemAnalysisModel *model, const CadDoubles *displacement, CadDoubles *per_element,
                       double *global) {
    array_clear(per_element);
    array_resize(per_element, model->elements.len);
    *global = 0.0;
    // The isotropic compliance, written out because this is the test's own
    // reckoning and must not share code with the thing under test.
    double compliance[6][6];
    memset(compliance, 0, sizeof compliance);
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) compliance[i][j] = i == j ? 1.0 / kE : -kNu / kE;
    }
    for (int i = 3; i < 6; ++i) compliance[i][i] = 2.0 * (1.0 + kNu) / kE;

    Scratch s = {{NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}, {NULL, 0, 0}, STR_INIT};
    bool ok = true;
    double total = 0.0;
    for (int e = 0; e < element_count(model) && ok; ++e) {
        const FemBoundElement *element = &model->elements.items[idx(e)];
        if (!fem_quadrature(element->shape, 4, &s.rule, &s.error)) {
            ok = false;
            break;
        }
        gather_corners(model, element, &s.corner);
        double squared = 0.0;
        for (size_t q = 0; q < s.rule.len; ++q) {
            const FemQuadraturePoint *point = &s.rule.items[q];
            fem_shape_functions(element->shape, point->at, &s.n, &s.dn);
            const double determinant = fem_element_jacobian(element->shape, s.corner.items, s.dn.items, &s.dn_xyz);
            const CadVec3 where = interpolate(element, &s.corner, &s.n);
            FemStressTensor computed = {{0, 0, 0, 0, 0, 0}};
            if (!fem_element_stress_at(model, e, point->at, displacement->items, &computed, &s.error)) {
                ok = false;
                break;
            }
            const FemStressTensor want = exact_stress(where);
            double difference[6];
            for (int i = 0; i < 6; ++i) difference[i] = want.s[i] - computed.s[i];
            double quadratic = 0.0;
            for (int i = 0; i < 6; ++i) {
                for (int j = 0; j < 6; ++j) {
                    quadratic += difference[i] * compliance[i][j] * difference[j];
                }
            }
            squared += determinant * point->weight * quadratic;
        }
        if (!ok) break;
        per_element->items[idx(e)] = sqrt(max_of(0.0, squared));
        total += squared;
    }
    if (ok) *global = sqrt(total);
    scratch_free(&s);
    return ok;
}

static double correlation_of(const CadDoubles *a, const CadDoubles *b) {
    if (a->len != b->len || a->len == 0) return 0.0;
    double mean_a = 0.0, mean_b = 0.0;
    for (size_t i = 0; i < a->len; ++i) {
        mean_a += a->items[i];
        mean_b += b->items[i];
    }
    mean_a /= (double)a->len;
    mean_b /= (double)b->len;
    double top = 0.0, left = 0.0, right = 0.0;
    for (size_t i = 0; i < a->len; ++i) {
        top += (a->items[i] - mean_a) * (b->items[i] - mean_b);
        left += (a->items[i] - mean_a) * (a->items[i] - mean_a);
        right += (b->items[i] - mean_b) * (b->items[i] - mean_b);
    }
    return left > 0.0 && right > 0.0 ? top / sqrt(left * right) : 0.0;
}

static bool solve_static(const FemAnalysisModel *model, FemStaticResult *result) {
    const FemStaticOptions options = FEM_STATIC_OPTIONS_INIT;
    fem_static_result_init(result);
    return fem_solve_static(model, NULL, 0, &options, result);
}

static void flatten(const FemAnalysisModel *model, const FemStaticResult *result, CadDoubles *flat) {
    array_clear(flat);
    array_resize(flat, idx(node_count(model) * 3));
    for (int node = 0; node < node_count(model); ++node) {
        flat->items[idx(node * 3 + 0)] = result->displacement.items[idx(node)].x;
        flat->items[idx(node * 3 + 1)] = result->displacement.items[idx(node)].y;
        flat->items[idx(node * 3 + 2)] = result->displacement.items[idx(node)].z;
    }
}

// --- The estimator ---------------------------------------------------------

static void test_effectivity(void) {
    printf("the effectivity index: what the estimate says over what is true\n");
    // THE ONE TEST AN ERROR ESTIMATOR HAS TO PASS. An estimator is a
    // claim about a quantity nobody can measure, so it is checked on a
    // problem where somebody can: a manufactured solution, whose exact
    // stress is known in closed form, so the true energy-norm error is
    // computable and the ratio of the two is meaningful. An estimator
    // that is merely "small when the error is small" is worth nothing --
    // so is a constant -- and the index has to approach one.
    const int meshes[3] = {4, 8, 16};
    double index[3] = {0, 0, 0};
    double estimated[3] = {0, 0, 0};
    double actual[3] = {0, 0, 0};
    double correlation[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        FemAnalysisModel model;
        cube(meshes[i], &model);
        apply_body_force(&model);
        constrain_boundary(&model);
        FemStaticResult result;
        CHECK(solve_static(&model, &result));
        if (!result.ok) {
            printf("  %s\n", str_cstr(&result.error));
            fem_static_result_free(&result);
            fem_analysis_model_free(&model);
            return;
        }
        CadDoubles flat = {NULL, 0, 0};
        flatten(&model, &result, &flat);
        FemErrorEstimate estimate;
        fem_error_estimate_init(&estimate);
        Str error = STR_INIT;
        CHECK(fem_estimate_error(&model, flat.items, flat.len, &result.stress, &estimate, &error));
        CadDoubles truth = {NULL, 0, 0};
        double true_global = 0.0;
        CHECK(true_error(&model, &flat, &truth, &true_global));
        estimated[i] = estimate.global_error;
        actual[i] = true_global;
        index[i] = estimate.global_error / true_global;
        correlation[i] = correlation_of(&estimate.element_error, &truth);
        printf("  %2d per side, %5d elements: estimated %.5e, true %.5e,"
               " index %.4f, per element r = %.4f\n",
               meshes[i], element_count(&model), estimated[i], actual[i], index[i], correlation[i]);
        printf("    relative error %.3f%%, energy norm %.5e\n", 100.0 * estimate.relative_error,
               estimate.global_energy);
        CHECK(estimate.element_error.len == model.elements.len);
        CHECK(estimate.worst_element >= 0);
        CHECK(estimate.relative_error > 0.0 && estimate.relative_error < 1.0);
        array_free(&truth);
        str_free(&error);
        fem_error_estimate_free(&estimate);
        array_free(&flat);
        fem_static_result_free(&result);
        fem_analysis_model_free(&model);
    }
    // ASYMPTOTICALLY EXACT: the index approaches one, and getting closer
    // with refinement is the property. A number that sat at 0.7 on every
    // mesh would be a usable estimator and not an asymptotically exact
    // one, and the difference decides whether the relative error it
    // reports can be believed as a percentage or only as a ranking.
    printf("  the index goes %.4f -> %.4f -> %.4f\n", index[0], index[1], index[2]);
    CHECK(fabs(index[2] - 1.0) < fabs(index[0] - 1.0));
    CHECK(fabs(index[2] - 1.0) < 0.15);
    // AND IT RANKS THE ELEMENTS, which is what refinement actually uses.
    // A global index near one with no per-element agreement would refine
    // the wrong elements while reporting the right total.
    printf("  per-element agreement with the true error: r = %.4f on the finest mesh\n", correlation[2]);
    CHECK(correlation[2] > 0.9);
    // The true error falls at the element's own rate, which says the
    // problem being estimated is the one it is supposed to be.
    const double rate = 0.5 * (log2(actual[0] / actual[1]) + log2(actual[1] / actual[2]));
    printf("  the true energy-norm error falls at rate %.3f (a linear element gives 1)\n", rate);
    CHECK(rate > 0.85 && rate < 1.25);
}

static void plan_free(FemRefinementPlan *plan) { fem_refinement_plan_free(plan); }

static bool plan_refinement(const FemAnalysisModel *model, const FemErrorEstimate *estimate,
                            const FemAdaptOptions *options, FemRefinementPlan *plan, Str *error) {
    memset(plan, 0, sizeof *plan);
    return fem_plan_refinement(model, estimate, options, plan, error);
}

static void test_planning(void) {
    printf("turning an estimate into element sizes:\n");
    FemAnalysisModel model;
    cube(4, &model);
    apply_body_force(&model);
    constrain_boundary(&model);
    FemStaticResult result;
    CHECK(solve_static(&model, &result));
    CadDoubles flat = {NULL, 0, 0};
    flatten(&model, &result, &flat);
    FemErrorEstimate estimate;
    fem_error_estimate_init(&estimate);
    Str error = STR_INIT;
    CHECK(fem_estimate_error(&model, flat.items, flat.len, &result.stress, &estimate, &error));

    FemAdaptOptions adapt = FEM_ADAPT_OPTIONS_INIT;
    adapt.target_relative_error = 0.02;
    FemRefinementPlan plan;
    CHECK(plan_refinement(&model, &estimate, &adapt, &plan, &error));
    printf("  a 2%% target on a %.3f%% mesh: %d of %d elements refined,"
           " smallest %.5f from %.5f\n",
           100.0 * estimate.relative_error, plan.refined, element_count(&model), plan.smallest_requested,
           0.25 * sqrt(3.0));
    CHECK(plan.refined > 0);
    CHECK(plan.refined <= element_count(&model));
    CHECK(plan.refinements.len == (size_t)plan.refined);

    // IT REFINES THE ELEMENTS WITH THE ERROR IN THEM, which is the only
    // thing distinguishing an adaptive loop from a uniform one. The
    // refined elements' errors must be larger than the untouched ones'.
    bool any_refined = false;
    bool any_untouched = false;
    double lowest_refined = 0.0;
    double highest_untouched = 0.0;
    for (int e = 0; e < element_count(&model); ++e) {
        const double value = estimate.element_error.items[idx(e)];
        const bool refined = value > plan.target_element_error;
        if (refined) {
            // std::min_element: the first of the smallest.
            if (!any_refined || value < lowest_refined) lowest_refined = value;
            any_refined = true;
        } else {
            // std::max_element: the first of the largest.
            if (!any_untouched || highest_untouched < value) highest_untouched = value;
            any_untouched = true;
        }
    }
    if (any_refined && any_untouched) {
        printf("  every refined element has more error than every untouched one:"
               " %.3e vs %.3e\n",
               lowest_refined, highest_untouched);
        CHECK(lowest_refined >= highest_untouched);
    }

    // A LOOSE TARGET REFINES NOTHING, which is how the loop knows to
    // stop, and a tight one refines more than a loose one -- monotone in
    // the target, which a formula with the exponent the wrong way round
    // would not be.
    FemAdaptOptions loose = adapt;
    loose.target_relative_error = 0.9;
    FemRefinementPlan nothing;
    CHECK(plan_refinement(&model, &estimate, &loose, &nothing, &error));
    FemAdaptOptions tight = adapt;
    tight.target_relative_error = 0.005;
    FemRefinementPlan more;
    CHECK(plan_refinement(&model, &estimate, &tight, &more, &error));
    printf("  targets of 90%%, 2%% and 0.5%% refine %d, %d and %d elements\n", nothing.refined, plan.refined,
           more.refined);
    CHECK(nothing.refined == 0);
    CHECK(more.refined >= plan.refined);
    CHECK(more.smallest_requested <= plan.smallest_requested);

    // The reduction is capped, so one cycle cannot ask for something the
    // mesher will choke on.
    const double longest = 0.25 * sqrt(3.0);
    for (size_t i = 0; i < plan.refinements.len; ++i) {
        const FemRefinement *refinement = &plan.refinements.items[i];
        CHECK(refinement->size >= longest / adapt.max_reduction - 1e-12);
        CHECK(refinement->radius > 0.0);
    }

    FemRefinementPlan ignored;
    FemAnalysisModel empty;
    fem_analysis_model_init(&empty);
    CHECK(!plan_refinement(&empty, &estimate, &adapt, &ignored, &error));

    plan_free(&ignored);
    fem_analysis_model_free(&empty);
    plan_free(&more);
    plan_free(&nothing);
    plan_free(&plan);
    str_free(&error);
    fem_error_estimate_free(&estimate);
    array_free(&flat);
    fem_static_result_free(&result);
    fem_analysis_model_free(&model);
}

// --- The loop --------------------------------------------------------------

// block_free releases it.
typedef struct Block {
    CadModel model;
    CadEntityId body;
    FemTarget bottom;
    FemTarget top;
} Block;

static void block_free(Block *block) {
    fem_target_free(&block->top);
    fem_target_free(&block->bottom);
    cad_model_free(&block->model);
}

static void make_block(CadVec3 size, Block *out) {
    cad_model_init(&out->model);
    out->body = CAD_NO_ENTITY;
    fem_target_init(&out->bottom);
    fem_target_init(&out->top);
    Str error = STR_INIT;
    const CadPCurveOptions pcurves = CAD_PCURVE_OPTIONS_INIT;
    if (cad_make_box(cad_v3(0, 0, 0), size, &out->model, &out->body) &&
        cad_build_all_pcurves(&out->model, &pcurves, &error)) {
        CadEntityId bottom = CAD_NO_ENTITY;
        CadEntityId top = CAD_NO_ENTITY;
        for (size_t f = 0; f < out->model.faces.len; ++f) {
            const CadFace *face = &out->model.faces.items[f];
            const CadSurface *surface = cad_model_surface_at(&out->model, face->surface);
            if (surface == NULL) continue;
            double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
            cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
            const CadVec3 normal =
                cad_model_face_normal(&out->model, face->id, (u_lo + u_hi) * 0.5, (v_lo + v_hi) * 0.5);
            if (normal.z < -0.9) bottom = face->id;
            if (normal.z > 0.9) top = face->id;
        }
        if (bottom != CAD_NO_ENTITY) fem_face_target(&out->model, bottom, 1, &out->bottom);
        if (top != CAD_NO_ENTITY) fem_face_target(&out->model, top, 1, &out->top);
    }
    str_free(&error);
}

// A study holding `block` at its bottom and pressing its top. With
// `labelled` the material, support and load are given names.
static void block_study(const Block *block, bool labelled, FemStudy *study) {
    fem_study_init(study);
    FemStudyMaterial steel;
    fem_study_material_init(&steel);
    if (labelled) str_set(&steel.name, SV_LIT("steel"));
    array_push(&study->materials, steel);
    FemSupport held;
    fem_support_init(&held);
    if (labelled) str_set(&held.label, SV_LIT("one end held"));
    fem_target_copy(&held.where, &block->bottom);
    array_push(&study->supports, held);
    FemLoad push;
    fem_load_init(&push);
    if (labelled) str_set(&push.label, SV_LIT("pressure on the other"));
    push.kind = FEM_LOAD_PRESSURE;
    fem_target_copy(&push.where, &block->top);
    push.magnitude = 5e6;
    array_push(&study->loads, push);
}

static bool adaptive_solve(const Block *block, const FemStudy *study, const FemAdaptOptions *options,
                           FemAnalysisModel *model, FemStaticResult *result, FemAdaptReport *report) {
    fem_analysis_model_init(model);
    fem_static_result_init(result);
    memset(report, 0, sizeof *report);
    return fem_adaptive_solve(&block->model, &block->body, 1, study, options, model, result, report);
}

static void test_the_loop_closes(void) {
    printf("the loop: mesh, solve, estimate, remesh, against the real geometry\n");
    // TEN BY SIX BY FOUR, AND NOT A BLOCK IN METRES, because the mesher
    // is scale dependent -- a known and recorded gap, see the plan's G.2
    // notes. The same block at 0.2 by 0.05 by 0.05 with a proportionally
    // smaller target produces tetrahedra with a worst dihedral angle of
    // zero. That is the mesher's problem and not adaptivity's, and using
    // the size the mesher is happy at is the right way to test this part
    // rather than the wrong way to hide that one.
    //
    // A BLOCK HELD AT ONE END AND PRESSED AT THE OTHER. What
    // matters is that each cycle goes back to the *CAD model* and meshes
    // it again -- a loop handed a mesh could only subdivide what it was
    // given, and would be refining a faceted approximation rather than
    // the part.
    Block block;
    make_block(cad_v3(10, 6, 4), &block);
    CHECK(block.body != CAD_NO_ENTITY);
    CHECK(block.bottom.kind == FEM_TARGET_FACE);

    FemStudy study;
    block_study(&block, true, &study);

    FemAdaptOptions options = FEM_ADAPT_OPTIONS_INIT;
    options.cycles = 4;
    options.target_relative_error = 0.02;
    options.mesh.surface.sizing.target = 2.0;
    options.min_size = 0.5;
    FemAnalysisModel final_model;
    FemStaticResult final_result;
    FemAdaptReport report;
    const bool ok = adaptive_solve(&block, &study, &options, &final_model, &final_result, &report);
    if (!ok) {
        printf("  %s\n", str_cstr(&report.error));
        CHECK(ok);
    } else {
        if (report.stopped_early) {
            printf("  stopped early: %s\n", str_cstr(&report.stop_reason));
        }
        printf("  cycle  elements  nodes   relative error   strain energy   smallest element\n");
        for (size_t c = 0; c < report.cycles.len; ++c) {
            const FemAdaptCycle *cycle = &report.cycles.items[c];
            printf("  %5d  %8d  %5d   %12.4f%%   %13.6e   %.6f\n", (int)c, cycle->elements, cycle->nodes,
                   100.0 * cycle->relative_error, cycle->strain_energy, cycle->smallest_element);
        }
        CHECK(report.cycles.len >= 2);
        if (report.cycles.len >= 2) {
            // THE ERROR FALLS AND THE MESH GROWS. Both, because either alone
            // proves nothing: an estimate that falls while the mesh does not
            // change would mean the estimator is unstable, and a mesh that grows
            // while the error does not would mean the refinement is going in the
            // wrong places.
            const FemAdaptCycle *first = &report.cycles.items[0];
            const FemAdaptCycle *last = &array_last(&report.cycles);
            printf("  error %.4f%% -> %.4f%% while the mesh went %d -> %d elements\n", 100.0 * first->relative_error,
                   100.0 * last->relative_error, first->elements, last->elements);
            CHECK(last->relative_error < first->relative_error);
            CHECK(last->elements > first->elements);
            for (size_t c = 1; c < report.cycles.len; ++c) {
                CHECK(report.cycles.items[c].elements >= report.cycles.items[c - 1].elements);
            }

            // THE STRAIN ENERGY CONVERGES FROM BELOW. A displacement formulation
            // is too stiff, always, so every refinement releases a little more
            // energy and the sequence is increasing. This is the classic check
            // that a refinement sequence is a refinement sequence and not a
            // sequence of different problems -- a load that changed with the mesh,
            // or a support that resolved to a different face, breaks it
            // immediately.
            bool increasing = true;
            for (size_t c = 1; c < report.cycles.len; ++c) {
                if (report.cycles.items[c].strain_energy < report.cycles.items[c - 1].strain_energy * (1.0 - 1e-9)) {
                    increasing = false;
                }
            }
            printf("  strain energy %.6e -> %.6e, increasing: %s\n", first->strain_energy, last->strain_energy,
                   increasing ? "yes" : "no");
            CHECK(increasing);

            // And the result that comes back is the last cycle's, not the first.
            CHECK(element_count(&final_model) == last->elements);
            CHECK(final_result.ok);
            CHECK(final_result.stress.nodal.len == final_model.nodes.len);
        }
    }
    fem_adapt_report_free(&report);
    fem_static_result_free(&final_result);
    fem_analysis_model_free(&final_model);
    fem_volume_mesh_options_free(&options.mesh);
    fem_study_free(&study);
    block_free(&block);
}

static void test_uniform_comparison(void) {
    printf("adaptive against uniform, at comparable cost:\n");
    // THE PAYOFF CLAIM, MEASURED. Adaptive refinement is only worth its
    // complexity if it beats simply making everything smaller at the same
    // number of degrees of freedom. Both runs start from the same mesh
    // and the same geometry; one refines where the estimate says, the
    // other everywhere.
    Block block;
    make_block(cad_v3(10, 6, 4), &block);
    FemStudy study;
    block_study(&block, false, &study);

    FemAdaptOptions adaptive = FEM_ADAPT_OPTIONS_INIT;
    adaptive.cycles = 3;
    adaptive.target_relative_error = 0.01;
    adaptive.stop_at_target = false;
    adaptive.mesh.surface.sizing.target = 2.0;
    adaptive.min_size = 0.5;
    FemAnalysisModel model;
    FemStaticResult result;
    FemAdaptReport report;
    if (!adaptive_solve(&block, &study, &adaptive, &model, &result, &report)) {
        printf("  %s\n", str_cstr(&report.error));
        CHECK(false);
    } else {
        const FemAdaptCycle reached = array_last(&report.cycles);

        // A uniform mesh with at least as many elements.
        double size = 2.0;
        FemAdaptCycle uniform;
        memset(&uniform, 0, sizeof uniform);
        for (int attempt = 0; attempt < 6; ++attempt) {
            size *= 0.8;
            FemAdaptOptions once = FEM_ADAPT_OPTIONS_INIT;
            once.cycles = 1;
            once.mesh.surface.sizing.target = size;
            FemAnalysisModel other;
            FemStaticResult other_result;
            FemAdaptReport other_report;
            const bool solved = adaptive_solve(&block, &study, &once, &other, &other_result, &other_report);
            bool done = false;
            if (solved) {
                uniform = array_last(&other_report.cycles);
                done = uniform.elements >= reached.elements;
            }
            fem_adapt_report_free(&other_report);
            fem_static_result_free(&other_result);
            fem_analysis_model_free(&other);
            fem_volume_mesh_options_free(&once.mesh);
            if (done) break;
        }
        printf("  adaptive: %6d elements, %.4f%% after %d of %d cycles%s\n", reached.elements,
               100.0 * reached.relative_error, (int)report.cycles.len, adaptive.cycles,
               report.stopped_early ? " (stopped early)" : "");
        if (report.stopped_early) printf("    %s\n", str_cstr(&report.stop_reason));
        printf("  uniform:  %6d elements, %.4f%%\n", uniform.elements, 100.0 * uniform.relative_error);
        CHECK(uniform.elements > 0);
        if (uniform.elements > 0) {
            printf("  adaptive is %.2f times better per element at %.2f times the size\n",
                   uniform.relative_error / reached.relative_error, (double)reached.elements / uniform.elements);
            // NOT ASSERTED AS A WIN, AND FOR TWO REASONS, BOTH RECORDED. On a
            // plain block under a uniform pressure there is no stress
            // concentration to find: the error is spread evenly, the best mesh
            // *is* the uniform one, and an adaptive loop that discovered
            // otherwise would be wrong. And the loop does not get to spend its
            // budget anyway, because the graded mesh its own refinement asks for
            // is where this mesher produces slivers, so it stops a cycle or two
            // in. Demonstrating the payoff needs a geometry with a concentration
            // *and* a mesher that grades cleanly, and the second of those is a
            // Part G.4 gap rather than this one's. What is asserted is that the
            // loop does no harm on the problem it cannot help with.
            CHECK(reached.relative_error < uniform.relative_error * 1.6);
        }
    }
    fem_adapt_report_free(&report);
    fem_static_result_free(&result);
    fem_analysis_model_free(&model);
    fem_volume_mesh_options_free(&adaptive.mesh);
    fem_study_free(&study);
    block_free(&block);
}

int main(void) {
    test_effectivity();
    test_planning();
    test_the_loop_closes();
    test_uniform_comparison();
    if (failures == 0) {
        printf("fem_adapt_test passed (%d checks)\n", checks);
        return 0;
    }
    printf("fem_adapt_test FAILED (%d of %d checks)\n", failures, checks);
    return 1;
}
