// Part I.3: thermal-structural coupling, sequential.

#include "fem_map.h"
#include "fem_static.h"
#include "fem_thermal.h"

#include <math.h>
#include <stdint.h>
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

static void check_message(bool ok, const char *what, const char *message, int line) {
    Str text = str_printf("%s: %s", what, message);
    check(ok, text.ptr, line);
    str_free(&text);
}

#define CHECK(x) check((x), #x, __LINE__)
#define CHECK_MESSAGE(x, message) check_message((x), #x, (message), __LINE__)

static size_t idx(int i) { return (size_t)i; }

// std::max's rule: the first unless the second is larger.
static double max_of(double a, double b) { return a < b ? b : a; }

// COORDINATES ARE COMPARED WITH A TOLERANCE, NEVER WITH ==. The nodes are
// built as `size * i / n`, and `0.3 * 4 / 4` is not bit-identical to
// `0.3`; so `p.x == size.x` was false at the far face, the constraints
// meant to hold it were never applied, and a block meant to be fully
// restrained expanded almost freely. The stress came out at 38% of the
// closed form and looked like a factor somebody had forgotten.
static bool near(double a, double b, double scale) { return fabs(a - b) <= scale * 1e-9; }

static void push_element(FemBoundElements *elements, FemElementShape shape, const int *nodes, int count) {
    FemBoundElement element = {shape, {NULL, 0, 0}, 0};
    for (int n = 0; n < count; ++n) array_push(&element.nodes, nodes[n]);
    array_push(elements, element);
}

// A deep copy of `src` appended to an empty `dst`.
static void copy_elements(FemBoundElements *dst, const FemBoundElements *src) {
    for (size_t e = 0; e < src->len; ++e) {
        push_element(dst, src->items[e].shape, src->items[e].nodes.items, (int)src->items[e].nodes.len);
        array_last(dst).material = src->items[e].material;
    }
}

static void fill_doubles(CadDoubles *values, size_t count, double value) {
    array_resize(values, count);
    for (size_t i = 0; i < count; ++i) values->items[i] = value;
}

static void constant(FemMaterialCurve *curve, double value) { fem_material_curve_constant(value, curve); }

// A block of hexahedra over [0,size], nx by ny by nz.
static void block(CadVec3 size, int nx, int ny, int nz, double expansion, FemAnalysisModel *model) {
    fem_analysis_model_init(model);
    FemStudyMaterial steel;
    fem_study_material_init(&steel);
    constant(&steel.youngs_modulus, 210e9);
    constant(&steel.poissons_ratio, 0.3);
    constant(&steel.thermal_expansion, expansion);
    array_push(&model->materials, steel);
    for (int k = 0; k <= nz; ++k) {
        for (int j = 0; j <= ny; ++j) {
            for (int i = 0; i <= nx; ++i) {
                array_push(&model->nodes, cad_v3(size.x * i / nx, size.y * j / ny, size.z * k / nz));
            }
        }
    }
#define AT(i, j, k) (((k) * (ny + 1) + (j)) * (nx + 1) + (i))
    for (int k = 0; k < nz; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                const int nodes[8] = {AT(i, j, k),         AT(i + 1, j, k),
                                      AT(i + 1, j + 1, k), AT(i, j + 1, k),
                                      AT(i, j, k + 1),     AT(i + 1, j, k + 1),
                                      AT(i + 1, j + 1, k + 1), AT(i, j + 1, k + 1)};
                push_element(&model->elements, FEM_SHAPE_HEX8, nodes, 8);
            }
        }
    }
#undef AT
}

typedef struct EdgeMiddle {
    int u, v, index;
} EdgeMiddle;

// The same block with its edges' mid-nodes added, which turns every Hex8
// into a Hex20 -- and is what lets the linear-gradient case be exact
// rather than merely convergent.
static void make_quadratic(FemAnalysisModel *model) {
    static const int edges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {0, 4}, {1, 5},
                                     {2, 6}, {3, 7}, {4, 5}, {5, 6}, {6, 7}, {7, 4}};
    ARRAY(EdgeMiddle) middles = ARRAY_INIT;
    for (size_t e = 0; e < model->elements.len; ++e) {
        FemBoundElement *element = &model->elements.items[e];
        element->shape = FEM_SHAPE_HEX20;
        int corners[8];
        for (int c = 0; c < 8; ++c) corners[c] = element->nodes.items[c];
        for (int g = 0; g < 12; ++g) {
            const int a = corners[edges[g][0]];
            const int b = corners[edges[g][1]];
            const int u = a < b ? a : b;
            const int v = a < b ? b : a;
            int found = -1;
            for (size_t s = 0; s < middles.len && found < 0; ++s) {
                if (middles.items[s].u == u && middles.items[s].v == v) found = middles.items[s].index;
            }
            if (found >= 0) {
                array_push(&element->nodes, found);
                continue;
            }
            const int index = fem_analysis_model_node_count(model);
            const CadVec3 middle = cad_v3_scale(cad_v3_add(model->nodes.items[idx(a)], model->nodes.items[idx(b)]), 0.5);
            array_push(&model->nodes, middle);
            const EdgeMiddle record = {u, v, index};
            array_push(&middles, record);
            array_push(&element->nodes, index);
        }
    }
    array_free(&middles);
}

static void push_constraint(FemAnalysisModel *model, int node, bool x, bool y, bool z) {
    const FemConstraint constraint = {node, {x, y, z}, {0.0, 0.0, 0.0}};
    array_push(&model->constraints, constraint);
}

// THREE SYMMETRY PLANES, NOT A THREE-POINT PIN. The body has to be left
// free to expand, so the restraint may only remove the six rigid motions
// -- and the textbook way of doing that, pinning one corner in three
// directions, a second in two and a third in one, is badly conditioned.
// It leaves modes that are *nearly* rigid: a rotation combined with just
// enough shear to keep the pinned node still, which strains the body very
// little and so has a tiny pivot. The factorization refused the matrix and
// blamed an unrestrained rigid-body mode, which is the usual cause and was
// not this one.
//
// Holding each of three faces against motion normal to itself removes the
// same six motions using whole faces, which is well conditioned, and costs
// nothing in accuracy here because the exact solution satisfies it: a
// block expanding about its own corner has no normal displacement on the
// three faces through that corner.
static void pin_rigid_motions(FemAnalysisModel *model) {
    for (int node = 0; node < fem_analysis_model_node_count(model); ++node) {
        const CadVec3 p = model->nodes.items[idx(node)];
        const bool x = near(p.x, 0.0, 1.0);
        const bool y = near(p.y, 0.0, 1.0);
        const bool z = near(p.z, 0.0, 1.0);
        if (x || y || z) push_constraint(model, node, x, y, z);
    }
}

// Solves the model's thermal load into its loads, as `model.loads = thermal`
// did. False (with the reason in `error`) when the load could not be made.
static bool apply_thermal_load(FemAnalysisModel *model, Str *error) {
    FemNodalLoads thermal = {NULL, 0, 0};
    const bool ok = fem_thermal_load(model, &thermal, error);
    array_free(&model->loads);
    model->loads = thermal;
    return ok;
}

static bool solve(const FemAnalysisModel *model, FemStaticResult *result) {
    const FemStaticOptions options = FEM_STATIC_OPTIONS_INIT;
    return fem_solve_static(model, NULL, 0, &options, result);
}

static double worst_von_mises(const FemStaticResult *result) {
    double worst = 0.0;
    for (size_t e = 0; e < result->element_stress.len; ++e) {
        worst = max_of(worst, fabs(fem_stress_von_mises(&result->element_stress.items[e])));
    }
    return worst;
}

// --- Free expansion: the sharpest test there is -----------------------------

static void test_free_expansion(void) {
    printf("a free block heated uniformly:\n");
    const CadVec3 size = {0.3, 0.2, 0.1};
    const double expansion = 1.2e-5;
    const double rise = 150.0;
    FemAnalysisModel model;
    block(size, 4, 3, 2, expansion, &model);
    model.reference_temperature = 20.0;
    fill_doubles(&model.node_temperature, idx(fem_analysis_model_node_count(&model)), 20.0 + rise);
    pin_rigid_motions(&model);
    Str error = STR_INIT;
    CHECK_MESSAGE(apply_thermal_load(&model, &error), str_cstr(&error));
    str_free(&error);

    FemStaticResult result;
    fem_static_result_init(&result);
    CHECK_MESSAGE(solve(&model, &result), str_cstr(&result.error));
    if (result.ok) {
        // It expanded by exactly alpha * dT in every direction. The far corner
        // moves by that times its distance from the pinned one.
        const CadVec3 wanted = {size.x * expansion * rise, size.y * expansion * rise, size.z * expansion * rise};
        CadVec3 found = {0.0, 0.0, 0.0};
        for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
            const CadVec3 p = model.nodes.items[idx(node)];
            if (!near(p.x, size.x, size.x) || !near(p.y, size.y, size.y) || !near(p.z, size.z, size.z)) {
                continue;
            }
            found = result.displacement.items[idx(node)];
        }
        printf("  far corner moved (%.6e, %.6e, %.6e), should be (%.6e, %.6e, %.6e)\n", found.x, found.y, found.z,
               wanted.x, wanted.y, wanted.z);
        CHECK(cad_v3_length(cad_v3_sub(found, wanted)) < cad_v3_length(wanted) * 1e-9);

        // AND THE STRESS IS ZERO. This is the whole test: a uniform
        // temperature on an unconstrained body strains it and stresses it not
        // at all, so the thermal load and the stiffness must cancel *exactly*.
        // An error anywhere -- in the load's integration, in the constitutive
        // matrix, or in the stress recovery forgetting to take the thermal
        // strain out -- shows up here as a large stress in the right places,
        // which is the most convincing kind of wrong answer.
        const double worst = worst_von_mises(&result);
        // Against the stress a fully restrained block of the same rise would
        // see, which is the scale of what could have gone wrong.
        const double restrained = 210e9 * expansion * rise / (1.0 - 2.0 * 0.3);
        printf("  worst von Mises %.4e Pa, against %.4e if it had been restrained\n", worst, restrained);
        CHECK(worst < restrained * 1e-10);
    }
    fem_static_result_free(&result);
    fem_analysis_model_free(&model);
}

// --- A linear gradient is also stress-free ---------------------------------

static double run_gradient(CadVec3 size, double expansion, int n, bool quadratic) {
    FemAnalysisModel model;
    block(size, n, n, n, expansion, &model);
    if (quadratic) make_quadratic(&model);
    model.reference_temperature = 20.0;
    fill_doubles(&model.node_temperature, idx(fem_analysis_model_node_count(&model)), 0.0);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        model.node_temperature.items[idx(node)] = 20.0 + 400.0 * model.nodes.items[idx(node)].x / size.x;
    }
    // A RESTRAINT THE EXACT SOLUTION SATISFIES, which the three
    // symmetry planes are not here. Working the stress-free field out
    // properly gives
    //     u_x = G(x) - g'(y^2 + z^2)/2,  u_y = g(x) y,  u_z = g(x) z
    // where g is the thermal strain and G its integral: quadratic in
    // *every* direction, not just along the gradient. So u_x is not
    // zero on the x = 0 face -- only at the one point where y and z
    // both vanish -- and holding the whole face fixes a body that
    // wants to dish, which produces stress of its own and got worse
    // the finer the mesh resolved the dishing. u_y on y = 0 and u_z on
    // z = 0 are satisfied exactly, so those stay.
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        const CadVec3 p = model.nodes.items[idx(node)];
        const bool y = near(p.y, 0.0, 1.0);
        const bool z = near(p.z, 0.0, 1.0);
        const bool x = near(p.x, 0.0, 1.0) && y && z;
        if (x || y || z) push_constraint(&model, node, x, y, z);
    }
    double worst = 0.0;
    Str error = STR_INIT;
    FemStaticResult result;
    fem_static_result_init(&result);
    if (!apply_thermal_load(&model, &error)) {
        printf("    %s\n", str_cstr(&error));
        ++failures;
    } else if (!solve(&model, &result)) {
        printf("    %s\n", str_cstr(&result.error));
        ++failures;
    } else {
        worst = worst_von_mises(&result);
    }
    fem_static_result_free(&result);
    str_free(&error);
    fem_analysis_model_free(&model);
    return worst;
}

static void test_linear_gradient(void) {
    printf("a free block with a linear temperature gradient:\n");
    // A LINEAR TEMPERATURE FIELD IS STRESS-FREE IN A FREE BODY, and a
    // trilinear element cannot show it. The strain a linear field wants is
    // compatible -- it satisfies Saint-Venant -- so there is a displacement
    // field that produces it and no stress, and that field is
    // *quadratic*: integrating a strain linear in x gives a displacement
    // with an x-squared term in it. Hex8 has no such term, so it develops
    // stress: nine percent of the fully restrained value on the mesh
    // below, which is discretisation error and not a defect.
    //
    // The test is therefore that the stress falls with refinement for Hex8
    // and is *exactly* zero for a quadratic element, which is a far
    // stronger pair of statements than either alone -- the first says the
    // error converges, the second says what it converges to.
    const CadVec3 size = {0.3, 0.2, 0.1};
    const double expansion = 1.2e-5;
    const double restrained = 210e9 * expansion * 400.0 / (1.0 - 2.0 * 0.3);
    const double coarse = run_gradient(size, expansion, 2, false);
    const double finer = run_gradient(size, expansion, 4, false);
    const double finest = run_gradient(size, expansion, 8, false);
    const double curved = run_gradient(size, expansion, 2, true);
    printf("  Hex8:  %.4e, %.4e, %.4e Pa as the mesh halves twice\n", coarse, finer, finest);
    printf("  Hex20: %.4e Pa on the coarsest mesh of all\n", curved);
    printf("  (a fully restrained block of the same gradient would see %.4e)\n", restrained);
    CHECK(finer < coarse * 0.7);
    CHECK(finest < finer * 0.7);
    // AND A QUADRATIC ELEMENT GETS IT EXACTLY, on two elements a side,
    // because the stress-free displacement field is in its space.
    CHECK(curved < restrained * 1e-9);
}

// --- Fully restrained: a closed form ---------------------------------------

static void test_restrained(void) {
    printf("a fully restrained block heated uniformly:\n");
    // Every face held, so no strain at all: the stress is whatever it takes
    // to prevent the expansion, which for an isotropic material is
    // hydrostatic at -E alpha dT / (1 - 2v).
    const CadVec3 size = {0.3, 0.2, 0.1};
    const double expansion = 1.2e-5;
    const double rise = 150.0;
    const double youngs = 210e9;
    const double poisson = 0.3;
    FemAnalysisModel model;
    block(size, 4, 3, 2, expansion, &model);
    model.reference_temperature = 20.0;
    fill_doubles(&model.node_temperature, idx(fem_analysis_model_node_count(&model)), 20.0 + rise);
    for (int node = 0; node < fem_analysis_model_node_count(&model); ++node) {
        const CadVec3 p = model.nodes.items[idx(node)];
        const bool x = near(p.x, 0.0, 1.0) || near(p.x, size.x, size.x);
        const bool y = near(p.y, 0.0, 1.0) || near(p.y, size.y, size.y);
        const bool z = near(p.z, 0.0, 1.0) || near(p.z, size.z, size.z);
        if (x || y || z) push_constraint(&model, node, x, y, z);
    }
    Str error = STR_INIT;
    CHECK_MESSAGE(apply_thermal_load(&model, &error), str_cstr(&error));
    str_free(&error);
    FemStaticResult result;
    fem_static_result_init(&result);
    CHECK_MESSAGE(solve(&model, &result), str_cstr(&result.error));
    if (result.ok) {
        const double exact = -youngs * expansion * rise / (1.0 - 2.0 * poisson);
        double mean = 0.0;
        for (size_t e = 0; e < result.element_stress.len; ++e) {
            const FemStressTensor *s = &result.element_stress.items[e];
            mean += (s->s[0] + s->s[1] + s->s[2]) / 3.0;
        }
        mean /= (double)result.element_stress.len;
        printf("  hydrostatic stress %.6e Pa, exactly %.6e; largest displacement %.3e m\n", mean, exact,
               result.max_displacement);
        CHECK(fabs(mean - exact) < fabs(exact) * 1e-9);
    }
    fem_static_result_free(&result);
    fem_analysis_model_free(&model);
}

// --- The mapping ------------------------------------------------------------

static bool map_field(const CadVec3s *from_nodes, const FemBoundElements *from_elements, const CadDoubles *values,
                      const CadVec3s *to, CadDoubles *out, FemMapReport *report) {
    array_free(out);
    fem_map_report_free(report);
    fem_map_report_init(report);
    return fem_map_field(from_nodes->items, from_nodes->len, from_elements->items, from_elements->len, values->items,
                         values->len, to->items, to->len, out, report);
}

static double linear_field(CadVec3 p) { return 20.0 + 3.0 * p.x - 2.0 * p.y + 5.0 * p.z; }

static double curved_field(CadVec3 p, CadVec3 size) { return 20.0 + 300.0 * sin(3.14159265358979 * p.x / size.x); }

static double unit_of(uint64_t h, int shift) { return (double)((h >> shift) & 0xFFFF) / 65535.0 - 0.5; }

static void test_mapping(void) {
    printf("mapping a field between two different meshes:\n");
    const CadVec3 size = {0.3, 0.2, 0.1};
    FemAnalysisModel coarse;
    block(size, 3, 2, 2, 1.2e-5, &coarse);
    FemAnalysisModel fine;
    block(size, 7, 5, 4, 1.2e-5, &fine);

    // A LINEAR FIELD MUST MAP EXACTLY, for the same reason an element must
    // represent one exactly: adding ten degrees everywhere has to arrive as
    // ten degrees everywhere, and a gradient has to arrive as the same
    // gradient. An interpolation that loses either turns a thermal-stress
    // answer into a plausible one that is wrong by what it lost.
    CadDoubles source = {NULL, 0, 0};
    fill_doubles(&source, idx(fem_analysis_model_node_count(&coarse)), 0.0);
    for (int node = 0; node < fem_analysis_model_node_count(&coarse); ++node) {
        source.items[idx(node)] = linear_field(coarse.nodes.items[idx(node)]);
    }
    CadDoubles mapped = {NULL, 0, 0};
    FemMapReport report;
    fem_map_report_init(&report);
    CHECK_MESSAGE(map_field(&coarse.nodes, &coarse.elements, &source, &fine.nodes, &mapped, &report),
                  str_cstr(&report.error));
    double worst = 0.0;
    for (int node = 0; node < fem_analysis_model_node_count(&fine); ++node) {
        worst = max_of(worst, fabs(mapped.items[idx(node)] - linear_field(fine.nodes.items[idx(node)])));
    }
    printf("  %d of %d target nodes found inside a source element, %d extrapolated "
           "(worst %.2e m outside)\n",
           report.inside, fem_analysis_model_node_count(&fine), report.extrapolated, report.worst_distance);
    printf("  a linear field maps to within %.2e K\n", worst);
    CHECK(worst < 1e-11);

    // A curved field maps to the accuracy of the coarse mesh, which is the
    // honest expectation: the mapping cannot recover what the source mesh
    // never resolved.
    for (int node = 0; node < fem_analysis_model_node_count(&coarse); ++node) {
        source.items[idx(node)] = curved_field(coarse.nodes.items[idx(node)], size);
    }
    CHECK_MESSAGE(map_field(&coarse.nodes, &coarse.elements, &source, &fine.nodes, &mapped, &report),
                  str_cstr(&report.error));
    worst = 0.0;
    for (int node = 0; node < fem_analysis_model_node_count(&fine); ++node) {
        worst = max_of(worst, fabs(mapped.items[idx(node)] - curved_field(fine.nodes.items[idx(node)], size)));
    }
    printf("  a sine over three elements maps to within %.4f K of 300\n", worst);
    CHECK(worst < 40.0);

    // The inverse map on its own, on a deliberately distorted element: the
    // piece everything else here is bookkeeping around.
    CadVec3s distorted = {NULL, 0, 0};
    fem_reference_nodes(FEM_SHAPE_HEX8, &distorted);
    for (size_t i = 0; i < distorted.len; ++i) {
        const uint64_t h = (uint64_t)(i + 1) * 0x9E3779B97F4A7C15ull;
        distorted.items[i] =
            cad_v3_add(distorted.items[i], cad_v3_scale(cad_v3(unit_of(h, 0), unit_of(h, 16), unit_of(h, 32)), 0.3));
    }
    CadDoubles shape = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    double worst_reference = 0.0;
    const CadVec3 targets[3] = {{0.2, -0.4, 0.6}, {-0.9, 0.1, -0.3}, {0, 0, 0}};
    for (int t = 0; t < 3; ++t) {
        const CadVec3 wanted = targets[t];
        fem_shape_functions(FEM_SHAPE_HEX8, wanted, &shape, &dn);
        CadVec3 physical = {0.0, 0.0, 0.0};
        for (size_t a = 0; a < distorted.len; ++a) {
            physical = cad_v3_add(physical, cad_v3_scale(distorted.items[a], shape.items[a]));
        }
        CadVec3 recovered = {0.0, 0.0, 0.0};
        double distance = 0.0;
        CHECK(fem_inverse_map(FEM_SHAPE_HEX8, distorted.items, distorted.len, physical, &recovered, &distance));
        worst_reference = max_of(worst_reference, cad_v3_length(cad_v3_sub(recovered, wanted)));
    }
    printf("  the inverse map recovers a reference coordinate to %.2e\n", worst_reference);
    CHECK(worst_reference < 1e-10);

    array_free(&shape);
    array_free(&dn);
    array_free(&distorted);
    fem_map_report_free(&report);
    array_free(&mapped);
    array_free(&source);
    fem_analysis_model_free(&fine);
    fem_analysis_model_free(&coarse);
}

// --- End to end -------------------------------------------------------------

static void end_to_end(FemThermalModel *thermal, FemAnalysisModel *structure) {
    const CadVec3 size = {0.3, 0.05, 0.05};
    const double expansion = 1.2e-5;
    const double hot = 500.0;
    const double cold = 300.0;

    FemThermalResult heat;
    fem_thermal_result_init(&heat);
    const FemThermalOptions thermal_options = FEM_THERMAL_OPTIONS_INIT;
    CHECK_MESSAGE(fem_solve_steady_heat(thermal, &thermal_options, &heat), str_cstr(&heat.error));
    if (!heat.ok) {
        fem_thermal_result_free(&heat);
        return;
    }

    // The structural mesh: different, and deliberately so -- coarser along
    // the length and finer across it, which is what a stress mesh wants and
    // a thermal one does not.
    block(size, 5, 3, 3, expansion, structure);
    structure->reference_temperature = cold;
    FemMapReport report;
    fem_map_report_init(&report);
    CHECK_MESSAGE(map_field(&thermal->nodes, &thermal->elements, &heat.temperature, &structure->nodes,
                            &structure->node_temperature, &report),
                  str_cstr(&report.error));
    printf("  thermal mesh %d nodes, structural %d; %d mapped inside, %d extrapolated\n", (int)thermal->nodes.len,
           fem_analysis_model_node_count(structure), report.inside, report.extrapolated);
    fem_map_report_free(&report);
    fem_thermal_result_free(&heat);

    // The temperature field is linear in x, so the mapping is exact and the
    // free body should still be stress free -- which makes this an
    // end-to-end test with a known answer rather than a plausibility check.
    double worst_temperature = 0.0;
    for (int node = 0; node < fem_analysis_model_node_count(structure); ++node) {
        const double exact = hot + (cold - hot) * structure->nodes.items[idx(node)].x / size.x;
        worst_temperature = max_of(worst_temperature, fabs(structure->node_temperature.items[idx(node)] - exact));
    }
    printf("  mapped temperature is within %.2e K of the analytic gradient\n", worst_temperature);
    CHECK(worst_temperature < 1e-9);

    pin_rigid_motions(structure);
    Str error = STR_INIT;
    CHECK_MESSAGE(apply_thermal_load(structure, &error), str_cstr(&error));
    str_free(&error);
    FemStaticResult result;
    fem_static_result_init(&result);
    CHECK_MESSAGE(solve(structure, &result), str_cstr(&result.error));
    if (!result.ok) {
        fem_static_result_free(&result);
        return;
    }
    const double worst = worst_von_mises(&result);
    fem_static_result_free(&result);
    const double restrained = 210e9 * expansion * (hot - cold) / (1.0 - 2.0 * 0.3);
    printf("  worst von Mises %.4e Pa, against %.4e if it had been restrained\n", worst, restrained);
    // A FEW PERCENT, NOT ZERO, AND THE REASON IS THE ELEMENT. The mapped
    // field is linear in x, which is stress-free in a free body -- but the
    // displacement that produces it is quadratic, and Hex8 has no
    // quadratic term. So the stress here is discretisation error, bounded
    // rather than eliminated, and the linear-gradient case above shows it
    // converging away and vanishing outright for Hex20.
    CHECK(worst < restrained * 0.05);

    // And restrained along its length it develops the stress the gradient
    // is worth -- the same model, so the difference is the boundary
    // condition and nothing else.
    for (int node = 0; node < fem_analysis_model_node_count(structure); ++node) {
        const double x = structure->nodes.items[idx(node)].x;
        if (!near(x, 0.0, 1.0) && !near(x, size.x, size.x)) continue;
        push_constraint(structure, node, true, false, false);
    }
    FemStaticResult held;
    fem_static_result_init(&held);
    CHECK_MESSAGE(solve(structure, &held), str_cstr(&held.error));
    if (held.ok) {
        double mean = 0.0;
        for (size_t e = 0; e < held.element_stress.len; ++e) mean += held.element_stress.items[e].s[0];
        mean /= (double)held.element_stress.len;
        // Held in x only, so the axial stress is -E alpha dT averaged over the
        // gradient, which for a linear field is the mean rise.
        const double exact = -210e9 * expansion * 0.5 * (hot - cold);
        printf("  held along its length: mean axial stress %.4e Pa, beam theory gives %.4e\n", mean, exact);
        CHECK(fabs(mean - exact) < fabs(exact) * 0.02);
    }
    fem_static_result_free(&held);
}

static void test_end_to_end(void) {
    printf("a thermal solve mapped onto a different structural mesh:\n");
    const CadVec3 size = {0.3, 0.05, 0.05};
    const double expansion = 1.2e-5;
    const double hot = 500.0;
    const double cold = 300.0;

    // The thermal mesh: fine along the length, where the gradient is.
    FemThermalModel thermal;
    fem_thermal_model_init(&thermal);
    FemThermalMaterial conductor;
    fem_thermal_material_init(&conductor);
    constant(&conductor.conductivity, 45.0);
    array_push(&thermal.materials, conductor);
    {
        FemAnalysisModel scaffold;
        block(size, 12, 1, 1, expansion, &scaffold);
        array_resize(&thermal.nodes, scaffold.nodes.len);
        memcpy(thermal.nodes.items, scaffold.nodes.items, scaffold.nodes.len * sizeof *scaffold.nodes.items);
        copy_elements(&thermal.elements, &scaffold.elements);
        fem_analysis_model_free(&scaffold);
        for (int node = 0; node < (int)thermal.nodes.len; ++node) {
            const double x = thermal.nodes.items[idx(node)].x;
            if (near(x, 0.0, 1.0)) {
                const FemFixedTemperature fixed = {node, hot};
                array_push(&thermal.fixed, fixed);
            }
            if (near(x, size.x, size.x)) {
                const FemFixedTemperature fixed = {node, cold};
                array_push(&thermal.fixed, fixed);
            }
        }
    }
    FemAnalysisModel structure;
    fem_analysis_model_init(&structure);
    end_to_end(&thermal, &structure);
    fem_analysis_model_free(&structure);
    fem_thermal_model_free(&thermal);
}

int main(void) {
    test_free_expansion();
    test_linear_gradient();
    test_restrained();
    test_mapping();
    test_end_to_end();
    if (failures != 0) {
        printf("fem_couple_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_couple_test passed (%d checks)\n", checks);
    return 0;
}
