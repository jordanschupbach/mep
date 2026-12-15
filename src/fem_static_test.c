// Part H.6: linear static analysis, verified.

#include "fem_static.h"

#include "cad_boolean.h"
#include "cad_feature.h"
#include "cad_pcurve.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

// The expression, then ": " and the message, as one string.
static void check_message(bool ok, const char *expression, const Str *message, int line) {
    Str what = str_from_cstr(expression);
    str_append_cstr(&what, ": ");
    str_append(&what, str_view(message));
    check(ok, str_cstr(&what), line);
    str_free(&what);
}

#define CHECK(x) check((x), #x, __LINE__)
#define CHECK_MESSAGE(x, message) check_message((x), #x, &(message), __LINE__)

static size_t idx(int i) { return (size_t)i; }
// std::max's and std::min's rule: the first unless the second is
// larger (smaller).
static double max_of(double a, double b) { return a < b ? b : a; }
static double min_of(double a, double b) { return b < a ? b : a; }

// --- The manufactured solution --------------------------------------------
//
// A DIVERGENCE-FREE FIELD, WHICH IS WHAT MAKES THE BODY FORCE WRITABLE.
// The Navier equation is (lambda + mu) grad(div u) + mu laplacian(u) + f
// = 0, and the first term is the awkward one: for a general field it
// needs second derivatives of every component crossed with every other.
// Choose u to be the curl of something and div u vanishes identically, so
// f = -mu laplacian(u) and nothing else. Taking the curl of (0, 0, phi)
// with phi = sin(pi x) sin(pi y) sin(pi z) gives a field whose Laplacian
// is -3 pi^2 times itself, so the body force is 3 pi^2 mu u -- one line,
// with no chance of the "exact" solution being exact for a different
// problem than the one solved.
static const double kPi = 3.14159265358979323846;

static CadVec3 exact_field(CadVec3 p) {
    const double sx = sin(kPi * p.x);
    const double sy = sin(kPi * p.y);
    const double sz = sin(kPi * p.z);
    const double cx = cos(kPi * p.x);
    const double cy = cos(kPi * p.y);
    return cad_v3(kPi * sx * cy * sz, -kPi * cx * sy * sz, 0.0);
}

static double shear_modulus(const FemStudyMaterial *material) {
    const double e = fem_material_curve_at(&material->youngs_modulus, 20.0);
    const double v = fem_material_curve_at(&material->poissons_ratio, 20.0);
    return e / (2.0 * (1.0 + v));
}

static CadVec3 body_force(CadVec3 p, double mu) { return cad_v3_scale(exact_field(p), 3.0 * kPi * kPi * mu); }

static void set_curve(FemMaterialCurve *curve, double value) {
    fem_material_curve_free(curve);
    fem_material_curve_constant(value, curve);
}

static void push_element(FemAnalysisModel *model, FemElementShape shape, const int *nodes, int count) {
    FemBoundElement element;
    memset(&element, 0, sizeof element);
    element.shape = shape;
    element.material = 0;
    for (int i = 0; i < count; ++i) array_push(&element.nodes, nodes[i]);
    array_push(&model->elements, element);
}

// --- Meshes of the unit cube, one per element type -------------------------

static int cube_at(int side, int i, int j, int k) { return (k * side + j) * side + i; }

// A shared edge's middle node, keyed by its two ends (smaller first).
typedef struct EdgeMiddle {
    int u, v, index;
} EdgeMiddle;
typedef ARRAY(EdgeMiddle) EdgeMiddles;

// The caller frees it (fem_analysis_model_free).
static void cube(FemElementShape shape, int m, FemAnalysisModel *model) {
    fem_analysis_model_init(model);
    FemStudyMaterial material;
    fem_study_material_init(&material);
    set_curve(&material.youngs_modulus, 1.0);
    set_curve(&material.poissons_ratio, 0.3);
    array_push(&model->materials, material);

    const int side = m + 1;
    for (int k = 0; k < side; ++k) {
        for (int j = 0; j < side; ++j) {
            for (int i = 0; i < side; ++i) {
                array_push(&model->nodes, cad_v3((double)i / m, (double)j / m, (double)k / m));
            }
        }
    }
    for (int k = 0; k < m; ++k) {
        for (int j = 0; j < m; ++j) {
            for (int i = 0; i < m; ++i) {
                const int h[8] = {cube_at(side, i, j, k),         cube_at(side, i + 1, j, k),
                                  cube_at(side, i + 1, j + 1, k), cube_at(side, i, j + 1, k),
                                  cube_at(side, i, j, k + 1),     cube_at(side, i + 1, j, k + 1),
                                  cube_at(side, i + 1, j + 1, k + 1), cube_at(side, i, j + 1, k + 1)};
                if (shape == FEM_SHAPE_HEX8) {
                    push_element(model, shape, h, 8);
                    continue;
                }
                // Six tetrahedra about the 0-6 diagonal: tiles without a
                // gap and matches face for face between cubes.
                const int split[6][4] = {{h[0], h[1], h[2], h[6]}, {h[0], h[2], h[3], h[6]},
                                         {h[0], h[3], h[7], h[6]}, {h[0], h[7], h[4], h[6]},
                                         {h[0], h[4], h[5], h[6]}, {h[0], h[5], h[1], h[6]}};
                for (int t = 0; t < 6; ++t) push_element(model, FEM_SHAPE_TET4, split[t], 4);
            }
        }
    }
    if (shape != FEM_SHAPE_TET10) return;

    // Mid-edge nodes, added once per edge and shared, which is what makes
    // the mesh conforming.
    static const int edges[6][2] = {{0, 1}, {1, 2}, {0, 2}, {0, 3}, {1, 3}, {2, 3}};
    EdgeMiddles middles = ARRAY_INIT;
    for (size_t el = 0; el < model->elements.len; ++el) {
        FemBoundElement *element = &model->elements.items[el];
        element->shape = FEM_SHAPE_TET10;
        int corners[4];
        for (int c = 0; c < 4; ++c) corners[c] = element->nodes.items[c];
        for (int e = 0; e < 6; ++e) {
            const int u = corners[edges[e][0]];
            const int v = corners[edges[e][1]];
            const int lo = u < v ? u : v;
            const int hi = u < v ? v : u;
            int found = -1;
            for (size_t q = 0; q < middles.len; ++q) {
                if (middles.items[q].u == lo && middles.items[q].v == hi) {
                    found = middles.items[q].index;
                    break;
                }
            }
            if (found >= 0) {
                array_push(&element->nodes, found);
                continue;
            }
            const int index = fem_analysis_model_node_count(model);
            const CadVec3 middle = cad_v3_scale(cad_v3_add(model->nodes.items[idx(u)], model->nodes.items[idx(v)]), 0.5);
            array_push(&model->nodes, middle);
            const EdgeMiddle entry = {lo, hi, index};
            array_push(&middles, entry);
            array_push(&element->nodes, index);
        }
    }
    array_free(&middles);
}

// Scratch for integrating over an element: what the loops below reuse.
typedef struct Integration {
    FemQuadraturePoints rule;
    CadDoubles n;
    CadDoubles dn;
    CadDoubles dn_xyz;
    CadVec3s corner;
    Str error;
} Integration;

static void integration_free(Integration *s) {
    array_free(&s->rule);
    array_free(&s->n);
    array_free(&s->dn);
    array_free(&s->dn_xyz);
    array_free(&s->corner);
    str_free(&s->error);
}

// The degree-4 rule for `element` and its corner positions; false (and
// skipped) when there is no such rule.
static bool integration_begin(Integration *s, const FemAnalysisModel *model, const FemBoundElement *element) {
    array_free(&s->rule);
    if (!fem_quadrature(element->shape, 4, &s->rule, &s->error)) return false;
    array_clear(&s->corner);
    for (size_t a = 0; a < element->nodes.len; ++a) array_push(&s->corner, model->nodes.items[idx(element->nodes.items[a])]);
    return true;
}

// Shape functions and the Jacobian determinant at one quadrature point.
static double integration_point(Integration *s, FemElementShape shape, CadVec3 at) {
    array_free(&s->n);
    array_free(&s->dn);
    fem_shape_functions(shape, at, &s->n, &s->dn);
    array_free(&s->dn_xyz);
    return fem_element_jacobian(shape, s->corner.items, s->dn.items, &s->dn_xyz);
}

// The consistent nodal load of the body force: the integral of the shape
// functions against it over each element.
//
// EXACTLY THE SAME MACHINERY THE LOADS USE, which is the point: if the
// integration were wrong the manufactured solution would converge to
// something that is not the exact field, and the convergence *rate* would
// still look right. That is why the rate is checked against an analytic
// field and not against a finer mesh of itself.
static void apply_body_force(FemAnalysisModel *model, double mu) {
    double *load = calloc(idx(fem_analysis_model_node_count(model) * 3), sizeof *load);
    Integration s;
    memset(&s, 0, sizeof s);
    for (size_t el = 0; el < model->elements.len; ++el) {
        const FemBoundElement *element = &model->elements.items[el];
        // Two degrees above the element's own, since the body force is a
        // sine rather than a polynomial and under-integrating it would
        // look exactly like an element that converges slowly.
        if (!integration_begin(&s, model, element)) continue;
        for (size_t q = 0; q < s.rule.len; ++q) {
            const FemQuadraturePoint point = s.rule.items[q];
            const double determinant = integration_point(&s, element->shape, point.at);
            CadVec3 where = cad_v3(0, 0, 0);
            for (size_t a = 0; a < element->nodes.len; ++a) {
                where = cad_v3_add(where, cad_v3_scale(s.corner.items[a], s.n.items[a]));
            }
            const CadVec3 force = cad_v3_scale(body_force(where, mu), determinant * point.weight);
            for (size_t a = 0; a < element->nodes.len; ++a) {
                load[idx(element->nodes.items[a] * 3 + 0)] += force.x * s.n.items[a];
                load[idx(element->nodes.items[a] * 3 + 1)] += force.y * s.n.items[a];
                load[idx(element->nodes.items[a] * 3 + 2)] += force.z * s.n.items[a];
            }
        }
    }
    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        const CadVec3 force = cad_v3(load[idx(node * 3 + 0)], load[idx(node * 3 + 1)], load[idx(node * 3 + 2)]);
        if (cad_v3_length_squared(force) == 0.0) continue;
        const FemNodalLoad l = {node, force};
        array_push(&model->loads, l);
    }
    integration_free(&s);
    free(load);
}

// The exact field imposed on every boundary node. The manufactured field
// vanishes on the cube's faces in two of its components and not the
// third, so this is not the same as fixing the boundary.
static void constrain_boundary(FemAnalysisModel *model) {
    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        const CadVec3 p = model->nodes.items[idx(node)];
        const bool boundary = p.x == 0.0 || p.x == 1.0 || p.y == 0.0 || p.y == 1.0 || p.z == 0.0 || p.z == 1.0;
        if (!boundary) continue;
        const CadVec3 value = exact_field(p);
        const FemConstraint constraint = {node, {true, true, true}, {value.x, value.y, value.z}};
        array_push(&model->constraints, constraint);
    }
}

// The L2 norm of the error, integrated over the elements rather than
// sampled at the nodes. Sampling at nodes measures the one place a
// Galerkin method is most accurate and would flatter every element in the
// library.
static double error_norm(const FemAnalysisModel *model, const FemStaticResult *result) {
    double squared = 0.0;
    Integration s;
    memset(&s, 0, sizeof s);
    for (size_t el = 0; el < model->elements.len; ++el) {
        const FemBoundElement *element = &model->elements.items[el];
        if (!integration_begin(&s, model, element)) continue;
        for (size_t q = 0; q < s.rule.len; ++q) {
            const FemQuadraturePoint point = s.rule.items[q];
            const double determinant = integration_point(&s, element->shape, point.at);
            CadVec3 where = cad_v3(0, 0, 0);
            CadVec3 computed = cad_v3(0, 0, 0);
            for (size_t a = 0; a < element->nodes.len; ++a) {
                where = cad_v3_add(where, cad_v3_scale(s.corner.items[a], s.n.items[a]));
                computed = cad_v3_add(computed,
                                      cad_v3_scale(result->displacement.items[idx(element->nodes.items[a])], s.n.items[a]));
            }
            const CadVec3 difference = cad_v3_sub(computed, exact_field(where));
            squared += cad_v3_length_squared(difference) * determinant * point.weight;
        }
    }
    integration_free(&s);
    return sqrt(squared);
}

typedef struct Case {
    FemElementShape shape;
    const char *name;
    double expected_order;
    int refinements[4];
} Case;

static void test_manufactured_solution(void) {
    printf("a manufactured solution, and the rate it converges at:\n");
    const Case cases[3] = {
        {FEM_SHAPE_HEX8, "Hex8", 2.0, {2, 4, 8, 12}},
        {FEM_SHAPE_TET4, "Tet4", 2.0, {2, 4, 8, 12}},
        {FEM_SHAPE_TET10, "Tet10", 3.0, {1, 2, 4, 6}},
    };
    for (int c = 0; c < 3; ++c) {
        const Case *which = &cases[c];
        double sizes[4];
        double errors[4];
        for (int r = 0; r < 4; ++r) {
            const int m = which->refinements[r];
            FemAnalysisModel model;
            cube(which->shape, m, &model);
            const double mu = shear_modulus(&model.materials.items[0]);
            apply_body_force(&model, mu);
            constrain_boundary(&model);
            FemStaticResult result;
            fem_static_result_init(&result);
            const FemStaticOptions options = FEM_STATIC_OPTIONS_INIT;
            CHECK_MESSAGE(fem_solve_static(&model, NULL, 0, &options, &result), result.error);
            if (!result.ok) {
                fem_static_result_free(&result);
                fem_analysis_model_free(&model);
                return;
            }
            // Equilibrium, every time: the reactions balance the loads, or
            // the solve did not solve what it was given.
            CHECK(result.equilibrium_residual < 1e-10);
            sizes[r] = 1.0 / (double)m;
            errors[r] = error_norm(&model, &result);
            fem_static_result_free(&result);
            fem_analysis_model_free(&model);
        }
        printf("  %-6s expecting order %.0f\n", which->name, which->expected_order);
        double orders[3];
        for (int i = 0; i < 4; ++i) {
            if (i == 0) {
                printf("      h = %.4f   error %.4e\n", sizes[i], errors[i]);
                continue;
            }
            const double order = log(errors[i - 1] / errors[i]) / log(sizes[i - 1] / sizes[i]);
            orders[i - 1] = order;
            printf("      h = %.4f   error %.4e   order %.3f\n", sizes[i], errors[i], order);
        }
        // THE RATE IS THE TEST. An element that is subtly wrong still
        // converges -- to the wrong answer, or at the wrong rate -- and
        // neither shows in a single mesh's error.
        //
        // JUDGED ON THE FINEST PAIR, AND ON THE TREND. The rate is
        // asymptotic: on the coarsest mesh here a linear tetrahedron
        // manages 1.29 against an expected 2, and that is the mesh being
        // coarse rather than the element being wrong. So the test asks
        // that the finest pair reaches the order and that each refinement
        // does better than the last, which together say the sequence is
        // heading where it should -- and a wrong element fails both.
        CHECK(orders[2] > which->expected_order - 0.25);
        CHECK(orders[2] < which->expected_order + 0.6);
        for (int i = 1; i < 3; ++i) {
            CHECK(orders[i] > orders[i - 1] - 0.15);
        }
        // And the error really does fall: a rate computed from two large
        // errors can look right while nothing is converging.
        CHECK(errors[3] < errors[0] * 0.2);
    }
}

// --- A closed-form answer on curved geometry ------------------------------
//
// A SOLID CYLINDER UNDER UNIFORM EXTERNAL PRESSURE, held against axial
// motion at both ends so that plane strain applies. The closed form is as
// simple as elasticity gets and as sharp a test as there is: the stress
// state is *uniform*, sigma_r = sigma_theta = -p everywhere, so the patch
// test guarantees that a correct element reproduces it exactly. Anything
// that is not exact here is the faceting of the boundary the pressure was
// applied to, and nothing else.
//
//     sigma_r = sigma_theta = -p,  sigma_z = -2 v p
//     u_r(r) = -r p (1 + v)(1 - 2v) / E
//
// Worth having next to the manufactured solution because it tests what
// the manufactured solution does not: a mesh from the mesher rather than
// from a nested loop, a pressure applied through Part H.2's surface
// integral over curved facets, and stress recovered against a value that
// is known rather than fitted.
//
// A THICK-WALLED CYLINDER WOULD HAVE BEEN BETTER AND DOES NOT WORK YET.
// Lame's annulus varies through the wall, so it would test the stress
// gradient and not just its level. Two things stopped it, both outside
// this part and both recorded rather than worked around:
//   * A full annulus has annular flat ends -- planar faces with an inner
//     loop -- and Part G.2's surface mesher does not mesh a face with a
//     hole in it. It produced a surface that was not closed.
//   * Taking a quarter to remove the hole needs an annulus intersected
//     with a box, and Part C.4's boolean returns an open shell for that,
//     reporting seven edges used by one coedge each.

// The part of the cylinder test after the mesh and its curved face.
static void solve_pressurised_cylinder(const FemVolumeMesh *mesh, CadEntityId side, double radius, double height,
                                       double pressure, double youngs, double poisson) {
    FemAnalysisModel analysis;
    fem_analysis_model_init(&analysis);
    FemStudyMaterial steel;
    fem_study_material_init(&steel);
    set_curve(&steel.youngs_modulus, youngs);
    set_curve(&steel.poissons_ratio, poisson);
    array_push(&analysis.materials, steel);
    for (size_t i = 0; i < mesh->nodes.len; ++i) array_push(&analysis.nodes, mesh->nodes.items[i]);
    for (size_t i = 0; i < mesh->tets.len; ++i) {
        const int nodes[4] = {mesh->tets.items[i].a, mesh->tets.items[i].b, mesh->tets.items[i].c,
                              mesh->tets.items[i].d};
        push_element(&analysis, FEM_SHAPE_TET4, nodes, 4);
    }
    // Plane strain from holding both flat ends axially, and the remaining
    // rigid motions removed by the two symmetry planes -- which the exact
    // solution satisfies, so they constrain nothing real.
    for (int node = 0; node < fem_analysis_model_node_count(&analysis); ++node) {
        const CadVec3 p = analysis.nodes.items[idx(node)];
        FemConstraint constraint = {node, {false, false, false}, {0.0, 0.0, 0.0}};
        bool any = false;
        if (fabs(p.z) < 1e-9 || fabs(p.z - height) < 1e-9) {
            constraint.fixed[2] = true;
            any = true;
        }
        if (fabs(p.x) < 1e-9) {
            constraint.fixed[0] = true;
            any = true;
        }
        if (fabs(p.y) < 1e-9) {
            constraint.fixed[1] = true;
            any = true;
        }
        if (any) array_push(&analysis.constraints, constraint);
    }
    FemNodalLoads applied = {NULL, 0, 0};
    double area = 0.0;
    Str error = STR_INIT;
    CHECK_MESSAGE(fem_face_traction(mesh, side, cad_v3(0, 0, 0), pressure, &applied, &area, &error), error);
    for (size_t i = 0; i < applied.len; ++i) array_push(&analysis.loads, applied.items[i]);
    array_free(&applied);
    str_free(&error);
    const double exact_area = 2.0 * kPi * radius * height;
    printf("  %d elements, curved area %.6f m2 (a true cylinder has %.6f, %+.2f%%)\n",
           fem_analysis_model_element_count(&analysis), area, exact_area, (area / exact_area - 1.0) * 100.0);
    // The faceted area is smaller than the cylinder's, which is the whole
    // source of the error below.
    CHECK(area < exact_area);
    CHECK(area > exact_area * 0.98);

    FemStaticResult result;
    fem_static_result_init(&result);
    const FemStaticOptions options = FEM_STATIC_OPTIONS_INIT;
    CHECK_MESSAGE(fem_solve_static(&analysis, NULL, 0, &options, &result), result.error);
    if (result.ok) {
        CHECK(result.equilibrium_residual < 1e-9);

        const double exact_radial = -radius * pressure * (1.0 + poisson) * (1.0 - 2.0 * poisson) / youngs;
        double at_rim = 0.0;
        int rim_nodes = 0;
        for (int node = 0; node < fem_analysis_model_node_count(&analysis); ++node) {
            const CadVec3 p = analysis.nodes.items[idx(node)];
            const double r = sqrt(p.x * p.x + p.y * p.y);
            if (fabs(r - radius) > 1e-6) continue;
            at_rim += (result.displacement.items[idx(node)].x * p.x + result.displacement.items[idx(node)].y * p.y) / r;
            ++rim_nodes;
        }
        CHECK(rim_nodes > 0);
        at_rim /= rim_nodes < 1 ? 1 : rim_nodes;
        printf("  radial displacement at the rim %.6e, exactly %.6e (%+.2f%%)\n", at_rim, exact_radial,
               (at_rim / exact_radial - 1.0) * 100.0);
        CHECK(at_rim < 0.0);
        CHECK(fabs(at_rim - exact_radial) < fabs(exact_radial) * 0.03);

        // THE STRESS IS UNIFORM, AND THAT IS THE SHARP PART. A constant-stress
        // state is in every element's own space, so the patch test says a
        // correct element reproduces it exactly; the spread across the mesh is
        // therefore a direct measure of how much the faceted boundary differs
        // from the cylinder, and nothing else can hide in it.
        double lowest = 1e30;
        double highest = -1e30;
        double mean = 0.0;
        for (int e = 0; e < fem_analysis_model_element_count(&analysis); ++e) {
            const FemStressTensor *s = &result.element_stress.items[idx(e)];
            const double in_plane = 0.5 * (s->s[0] + s->s[1]);
            lowest = min_of(lowest, in_plane);
            highest = max_of(highest, in_plane);
            mean += in_plane;
        }
        mean /= (double)fem_analysis_model_element_count(&analysis);
        printf("  in-plane stress %.4e on average, %.4e to %.4e across the mesh (exactly %.4e)\n", mean, lowest,
               highest, -pressure);
        CHECK(fabs(mean + pressure) < pressure * 0.05);
        // Axial stress follows from plane strain and is a second, independent
        // reading of the same solution.
        double axial = 0.0;
        for (int e = 0; e < fem_analysis_model_element_count(&analysis); ++e) {
            axial += result.element_stress.items[idx(e)].s[2];
        }
        axial /= (double)fem_analysis_model_element_count(&analysis);
        printf("  axial stress %.4e on average (plane strain gives %.4e)\n", axial, -2.0 * poisson * pressure);
        CHECK(fabs(axial + 2.0 * poisson * pressure) < 2.0 * poisson * pressure * 0.10);
    }
    fem_static_result_free(&result);
    fem_analysis_model_free(&analysis);
}

static void test_pressurised_cylinder(void) {
    printf("a cylinder under uniform external pressure:\n");
    // METRES, NOT MILLIMETRES, AND THAT IS A FINDING RATHER THAN A
    // CHOICE. A 50 mm cylinder -- an ordinary size for a part -- meshes
    // into slivers: the same shape at radius 0.5, 2 and 5 gives a worst
    // dihedral angle of 15 degrees and no slivers at all, and at radius
    // 0.05 gives 0.05 degrees and twenty-five of them, with the same
    // element and node counts. Part G's own cylinder test shrunk forty
    // times goes from no slivers to a hundred and twenty. Something in
    // the surface mesher is an absolute length where it should be a
    // relative one; the sizing field is not it, since the node counts are
    // identical at every scale. It is recorded in Part G rather than
    // worked around here, and the physics below is scale-free, so
    // verifying it at a size that meshes verifies it.
    const double radius = 2.0;
    const double height = 0.8;
    const double pressure = 10e6;
    const double youngs = 210e9;
    const double poisson = 0.3;

    CadModel model;
    cad_model_init(&model);
    CadEntityId body = CAD_NO_ENTITY;
    Str error = STR_INIT;
    CHECK(cad_make_cylinder(cad_v3(0, 0, 0), cad_v3(0, 0, 1), radius, height, &model, &body));
    const CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
    CHECK(cad_build_all_pcurves(&model, &pcurve_options, &error));
    str_free(&error);

    FemVolumeMeshOptions mesh_options = FEM_VOLUME_MESH_OPTIONS_INIT;
    mesh_options.surface.sizing.target = 0.32;
    FemVolumeMesh mesh;
    memset(&mesh, 0, sizeof mesh);
    FemMeshReport report;
    fem_mesh_report_init(&report);
    CHECK_MESSAGE(fem_mesh_body(&model, &body, 1, &mesh_options, &mesh, &report), report.error);
    if (report.ok) {
        // The curved face: the cylindrical one.
        CadEntityId side = CAD_NO_ENTITY;
        for (size_t f = 0; f < model.faces.len; ++f) {
            const CadFace *face = &model.faces.items[f];
            const CadSurface *surface = cad_model_surface_at(&model, face->surface);
            if (surface == NULL || surface->kind != CAD_SURFACE_CYLINDER) continue;
            FemInts on_face = {NULL, 0, 0};
            fem_nodes_on_face(&mesh, face->id, &on_face);
            if (on_face.len != 0) side = face->id;
            array_free(&on_face);
        }
        CHECK(side != CAD_NO_ENTITY);
        if (side != CAD_NO_ENTITY) {
            solve_pressurised_cylinder(&mesh, side, radius, height, pressure, youngs, poisson);
        }
    }
    fem_mesh_report_free(&report);
    fem_volume_mesh_free(&mesh);
    fem_volume_mesh_options_free(&mesh_options);
    cad_model_free(&model);
}

int main(void) {
    test_manufactured_solution();
    test_pressurised_cylinder();
    if (failures != 0) {
        printf("fem_static_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_static_test passed (%d checks)\n", checks);
    return 0;
}
