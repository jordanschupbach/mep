// Part I.1: steady-state heat conduction.
//
// One test per boundary condition, each against an answer written down
// rather than computed, because the four conditions fail in different
// ways: a flux that is integrated wrongly gives the right shape and the
// wrong level, a convection term put on the wrong side of the equation
// gives a plausible field that does not satisfy its own boundary
// condition, and radiation linearised wrongly converges to the right
// answer slowly enough that it looks like it works.

#include "fem_thermal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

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

static bool contains(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

static const double kPi = 3.14159265358979323846;
static const double kStefanBoltzmann = 5.670374419e-8;

// A slab of hexahedra: length along x, unit cross-section, so that every
// case below is one-dimensional and has a closed form.
// slab_free releases it.
typedef struct Slab {
    FemThermalModel model;
    FemThermalFacets at_x_min;
    FemThermalFacets at_x_max;
    int divisions;
    double length;
} Slab;

static void slab_free(Slab *slab) {
    fem_thermal_facets_free(&slab->at_x_max);
    fem_thermal_facets_free(&slab->at_x_min);
    fem_thermal_model_free(&slab->model);
}

static int node_count(const FemThermalModel *model) { return fem_thermal_model_node_count(model); }

static void push_hex(FemBoundElements *elements, const int nodes[8]) {
    FemBoundElement element = {FEM_SHAPE_HEX8, {NULL, 0, 0}, 0};
    for (int n = 0; n < 8; ++n) array_push(&element.nodes, nodes[n]);
    array_push(elements, element);
}

static void push_quad(FemThermalFacets *facets, int a, int b, int c, int d) {
    FemThermalFacet facet;
    fem_thermal_facet_init(&facet);
    facet.shape = FEM_SHAPE_QUAD4;
    array_push(&facet.nodes, a);
    array_push(&facet.nodes, b);
    array_push(&facet.nodes, c);
    array_push(&facet.nodes, d);
    array_push(facets, facet);
}

// A copy of `facet` (its own node list) appended to the model's facets,
// as pushing a copy of a ThermalFacet did.
static void add_facet(FemThermalModel *model, const FemThermalFacet *facet) {
    FemThermalFacet copy = *facet;
    copy.nodes.items = NULL;
    copy.nodes.len = copy.nodes.cap = 0;
    for (size_t i = 0; i < facet->nodes.len; ++i) array_push(&copy.nodes, facet->nodes.items[i]);
    array_push(&model->facets, copy);
}

static void push_material(FemThermalModel *model, double conductivity) {
    FemThermalMaterial material;
    fem_thermal_material_init(&material);
    fem_material_curve_constant(conductivity, &material.conductivity);
    array_push(&model->materials, material);
}

static void make_slab(double length, double conductivity, int nx, int ny, Slab *out) {
    fem_thermal_model_init(&out->model);
    out->at_x_min = (FemThermalFacets){NULL, 0, 0};
    out->at_x_max = (FemThermalFacets){NULL, 0, 0};
    out->divisions = nx;
    out->length = length;
    push_material(&out->model, conductivity);
    const int side = ny + 1;
    for (int k = 0; k < side; ++k) {
        for (int j = 0; j < side; ++j) {
            for (int i = 0; i <= nx; ++i) {
                array_push(&out->model.nodes,
                           cad_v3(length * (double)i / (double)nx, (double)j / (double)ny, (double)k / (double)ny));
            }
        }
    }
#define AT(i, j, k) (((k) * side + (j)) * (nx + 1) + (i))
    for (int k = 0; k < ny; ++k) {
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                const int nodes[8] = {AT(i, j, k),         AT(i + 1, j, k),         AT(i + 1, j + 1, k),
                                      AT(i, j + 1, k),     AT(i, j, k + 1),         AT(i + 1, j, k + 1),
                                      AT(i + 1, j + 1, k + 1), AT(i, j + 1, k + 1)};
                push_hex(&out->model.elements, nodes);
            }
        }
    }
    // The two ends, as quadrilateral facets.
    for (int k = 0; k < ny; ++k) {
        for (int j = 0; j < ny; ++j) {
            push_quad(&out->at_x_min, AT(0, j, k), AT(0, j + 1, k), AT(0, j + 1, k + 1), AT(0, j, k + 1));
            push_quad(&out->at_x_max, AT(nx, j, k), AT(nx, j + 1, k), AT(nx, j + 1, k + 1), AT(nx, j, k + 1));
        }
    }
#undef AT
}

static void fix(FemThermalModel *model, int node, double value) {
    const FemFixedTemperature fixed = {node, value};
    array_push(&model->fixed, fixed);
}

static void fix_end(Slab *slab, bool max_side, double value) {
    for (int node = 0; node < node_count(&slab->model); ++node) {
        const double x = slab->model.nodes.items[idx(node)].x;
        const bool there = max_side ? fabs(x - slab->length) < 1e-12 : fabs(x) < 1e-12;
        if (there) fix(&slab->model, node, value);
    }
}

static bool solve_steady(const FemThermalModel *model, FemThermalResult *result) {
    const FemThermalOptions options = FEM_THERMAL_OPTIONS_INIT;
    fem_thermal_result_init(result);
    return fem_solve_steady_heat(model, &options, result);
}

static void set_specific_heat(Slab *slab, double density, double specific_heat) {
    slab->model.materials.items[0].density = density;
    fem_material_curve_constant(specific_heat, &slab->model.materials.items[0].specific_heat);
}

// A uniform starting field, one value per node. The caller frees it.
static double *uniform(const FemThermalModel *model, double value) {
    const size_t n = idx(node_count(model));
    double *out = malloc((n + 1) * sizeof *out);
    for (size_t i = 0; i < n; ++i) out[i] = value;
    return out;
}

static bool solve_transient(const FemThermalModel *model, const double *initial, const FemTransientOptions *options,
                            FemTransientResult *result) {
    fem_transient_result_init(result);
    return fem_solve_transient_heat(model, initial, idx(node_count(model)), options, result);
}

// --- Conduction between two fixed temperatures -----------------------------

static void test_fixed_temperatures(void) {
    printf("conduction between two fixed temperatures:\n");
    const double length = 0.2;
    const double k = 45.0;
    Slab slab;
    make_slab(length, k, 8, 2, &slab);
    fix_end(&slab, false, 400.0);
    fix_end(&slab, true, 300.0);

    FemThermalResult result;
    CHECK_MESSAGE(solve_steady(&slab.model, &result), result.error);
    if (result.ok) {
        // T(x) = 400 - 500x, exactly: a linear field is in the element's own
        // space, so a correct element reproduces it to round-off and not
        // approximately. This is the patch test again, in one unknown.
        double worst = 0.0;
        for (int node = 0; node < node_count(&slab.model); ++node) {
            const double exact = 400.0 - 100.0 * slab.model.nodes.items[idx(node)].x / length;
            worst = max_of(worst, fabs(result.temperature.items[idx(node)] - exact));
        }
        // Fourier: q = -k dT/dx = k * 100 / L, and the total through the unit
        // area is the same.
        const double exact_flux = k * 100.0 / length;
        double flux = 0.0;
        for (size_t i = 0; i < result.flux.len; ++i) flux += result.flux.items[i].x;
        flux /= (double)result.flux.len;
        printf("  worst node error %.2e K, flux %.4f W/m2 (exactly %.4f), energy residual %.2e\n", worst, flux,
               exact_flux, result.energy_residual);
        CHECK(worst < 1e-9);
        CHECK(fabs(flux - exact_flux) < exact_flux * 1e-9);
        CHECK(result.energy_residual < 1e-10);
        // What went in came out: the reaction at one end balances the other.
        double supplied = 0.0;
        double removed = 0.0;
        for (int node = 0; node < node_count(&slab.model); ++node) {
            if (fabs(slab.model.nodes.items[idx(node)].x) < 1e-12) supplied += result.reaction.items[idx(node)];
            if (fabs(slab.model.nodes.items[idx(node)].x - length) < 1e-12) {
                removed += result.reaction.items[idx(node)];
            }
        }
        printf("  %.4f W in at the hot end, %.4f W out at the cold end\n", supplied, removed);
        CHECK(supplied > 0.0);
        CHECK(fabs(supplied + removed) < fabs(supplied) * 1e-9);
        CHECK(fabs(supplied - exact_flux) < exact_flux * 1e-9);
    }
    fem_thermal_result_free(&result);
    slab_free(&slab);
}

// --- Flux in, convection out ------------------------------------------------

static void test_flux_and_convection(void) {
    printf("a flux in one end and convection out the other:\n");
    const double length = 0.2;
    const double k = 45.0;
    const double flux = 5000.0;  // W/m^2
    const double h = 25.0;       // W/(m^2 K)
    const double ambient = 300.0;
    Slab slab;
    make_slab(length, k, 8, 2, &slab);
    for (size_t i = 0; i < slab.at_x_min.len; ++i) {
        FemThermalFacet *facet = &slab.at_x_min.items[i];
        facet->flux = flux;
        add_facet(&slab.model, facet);
    }
    for (size_t i = 0; i < slab.at_x_max.len; ++i) {
        FemThermalFacet *facet = &slab.at_x_max.items[i];
        facet->convection = h;
        facet->ambient = ambient;
        add_facet(&slab.model, facet);
    }

    FemThermalResult result;
    CHECK_MESSAGE(solve_steady(&slab.model, &result), result.error);
    if (result.ok) {
        // NOTHING IS FIXED HERE, and that is the point of the case: the
        // temperature level is set by the balance between the flux in and the
        // convection out, not by a prescribed value. In steady state all the
        // heat that enters leaves, so q = h (T_L - T_ambient), giving
        // T_L = T_ambient + q/h and T(x) = T_L + q (L - x)/k.
        const double at_far = ambient + flux / h;
        double worst = 0.0;
        for (int node = 0; node < node_count(&slab.model); ++node) {
            const double x = slab.model.nodes.items[idx(node)].x;
            const double exact = at_far + flux * (length - x) / k;
            worst = max_of(worst, fabs(result.temperature.items[idx(node)] - exact));
        }
        printf("  T at the hot face %.4f K, at the cooled face %.4f K (exactly %.4f and %.4f)\n", result.highest,
               result.lowest, at_far + flux * length / k, at_far);
        printf("  worst node error %.2e K, energy residual %.2e, %d sweeps\n", worst, result.energy_residual,
               result.iterations);
        CHECK(worst < 1e-8);
        CHECK(result.energy_residual < 1e-10);
        // Linear, so Newton is exact on the first correction and the second
        // sweep only confirms it.
        CHECK(result.iterations == 1);
    }
    fem_thermal_result_free(&result);
    slab_free(&slab);
}

// --- Radiation --------------------------------------------------------------

static void test_radiation(void) {
    printf("a flux in one end and radiation out the other:\n");
    const double length = 0.2;
    const double k = 45.0;
    const double flux = 5000.0;
    const double emissivity = 0.8;
    const double ambient = 300.0;
    Slab slab;
    make_slab(length, k, 8, 2, &slab);
    for (size_t i = 0; i < slab.at_x_min.len; ++i) {
        FemThermalFacet *facet = &slab.at_x_min.items[i];
        facet->flux = flux;
        add_facet(&slab.model, facet);
    }
    for (size_t i = 0; i < slab.at_x_max.len; ++i) {
        FemThermalFacet *facet = &slab.at_x_max.items[i];
        facet->emissivity = emissivity;
        facet->ambient = ambient;
        add_facet(&slab.model, facet);
    }

    FemThermalResult result;
    CHECK_MESSAGE(solve_steady(&slab.model, &result), result.error);
    if (result.ok) {
        // The radiating face's temperature solves
        // q = e sigma (T^4 - T_a^4), which is a quartic with one physical
        // root. Solved here by bisection, which shares no code with the
        // solver's Newton iteration -- so agreeing is a statement about both.
        const double sigma = emissivity * kStefanBoltzmann;
        double low = ambient;
        double high = 3000.0;
        for (int step = 0; step < 200; ++step) {
            const double middle = 0.5 * (low + high);
            const double residual = sigma * (pow(middle, 4.0) - pow(ambient, 4.0)) - flux;
            if (residual > 0.0) {
                high = middle;
            } else {
                low = middle;
            }
        }
        const double at_far = 0.5 * (low + high);
        double worst = 0.0;
        for (int node = 0; node < node_count(&slab.model); ++node) {
            const double x = slab.model.nodes.items[idx(node)].x;
            const double exact = at_far + flux * (length - x) / k;
            worst = max_of(worst, fabs(result.temperature.items[idx(node)] - exact));
        }
        printf("  radiating face %.4f K (bisection of the quartic gives %.4f), worst error %.2e K\n", result.lowest,
               at_far, worst);
        printf("  %d Newton sweeps to a residual of %.2e, energy residual %.2e\n", result.iterations,
               result.residual, result.energy_residual);
        CHECK(worst < 1e-6);
        CHECK(result.energy_residual < 1e-9);
        // QUADRATICALLY, WHICH IS WHAT THE CONSISTENT TANGENT BUYS. The secant
        // coefficient converges too, linearly, and would take tens of sweeps
        // here rather than a handful.
        CHECK(result.iterations <= 8);
    }
    fem_thermal_result_free(&result);
    slab_free(&slab);
}

// --- A manufactured solution, and the rate ---------------------------------

static double manufactured(CadVec3 p) { return sin(kPi * p.x) * sin(kPi * p.y) * sin(kPi * p.z); }

static void test_manufactured_solution(void) {
    printf("a manufactured temperature field, and the rate it converges at:\n");
    // T = sin(pi x) sin(pi y) sin(pi z) satisfies -k laplacian(T) = f with
    // f = 3 pi^2 k T, and vanishes on the unit cube's faces, so the
    // boundary condition is a fixed zero and the source is the whole of
    // the problem.
    const double k = 45.0;
    CadDoubles sizes = {NULL, 0, 0};
    CadDoubles errors = {NULL, 0, 0};
    static const int ms[] = {3, 6, 12, 24};
    bool stopped = false;
    for (int which = 0; which < 4 && !stopped; ++which) {
        const int m = ms[which];
        FemThermalModel model;
        fem_thermal_model_init(&model);
        push_material(&model, k);
        const int side = m + 1;
        for (int c = 0; c < side; ++c) {
            for (int b = 0; b < side; ++b) {
                for (int a = 0; a <= m; ++a) {
                    array_push(&model.nodes, cad_v3((double)a / (double)m, (double)b / (double)m,
                                                    (double)c / (double)m));
                }
            }
        }
#define AT(i, j, l) (((l) * side + (j)) * side + (i))
        for (int c = 0; c < m; ++c) {
            for (int b = 0; b < m; ++b) {
                for (int a = 0; a < m; ++a) {
                    const int nodes[8] = {AT(a, b, c),         AT(a + 1, b, c),         AT(a + 1, b + 1, c),
                                          AT(a, b + 1, c),     AT(a, b, c + 1),         AT(a + 1, b, c + 1),
                                          AT(a + 1, b + 1, c + 1), AT(a, b + 1, c + 1)};
                    push_hex(&model.elements, nodes);
                }
            }
        }
#undef AT
        // The source, element by element at its centre. A constant per
        // element rather than a field, which is what ThermalModel offers
        // and is enough: it is second-order accurate, the same as the
        // element.
        for (size_t e = 0; e < model.elements.len; ++e) {
            const FemBoundElement *element = &model.elements.items[e];
            CadVec3 centre = cad_v3(0, 0, 0);
            for (size_t n = 0; n < element->nodes.len; ++n) {
                centre = cad_v3_add(centre, model.nodes.items[idx(element->nodes.items[n])]);
            }
            centre = cad_v3_scale(centre, 0.125);
            array_push(&model.source, 3.0 * kPi * kPi * k * manufactured(centre));
        }
        for (int node = 0; node < node_count(&model); ++node) {
            const CadVec3 p = model.nodes.items[idx(node)];
            if (p.x == 0.0 || p.x == 1.0 || p.y == 0.0 || p.y == 1.0 || p.z == 0.0 || p.z == 1.0) {
                fix(&model, node, 0.0);
            }
        }
        FemThermalResult result;
        fem_thermal_result_init(&result);
        FemThermalOptions options = FEM_THERMAL_OPTIONS_INIT;
        options.initial_temperature = 0.0;
        CHECK_MESSAGE(fem_solve_steady_heat(&model, &options, &result), result.error);
        if (!result.ok) {
            stopped = true;
        } else {
            double squared = 0.0;
            for (int node = 0; node < node_count(&model); ++node) {
                const double difference =
                    result.temperature.items[idx(node)] - manufactured(model.nodes.items[idx(node)]);
                squared += difference * difference;
            }
            array_push(&sizes, 1.0 / m);
            array_push(&errors, sqrt(squared / node_count(&model)));
        }
        fem_thermal_result_free(&result);
        fem_thermal_model_free(&model);
    }
    if (!stopped) {
        CadDoubles orders = {NULL, 0, 0};
        for (size_t i = 0; i < sizes.len; ++i) {
            if (i == 0) {
                printf("      h = %.4f   error %.4e\n", sizes.items[i], errors.items[i]);
                continue;
            }
            const double order =
                log(errors.items[i - 1] / errors.items[i]) / log(sizes.items[i - 1] / sizes.items[i]);
            array_push(&orders, order);
            printf("      h = %.4f   error %.4e   order %.3f\n", sizes.items[i], errors.items[i], order);
        }
        CHECK(array_last(&orders) > 1.7);
        CHECK(array_last(&orders) < 2.6);
        CHECK(array_last(&errors) < errors.items[0] * 0.2);
        array_free(&orders);
    }
    array_free(&errors);
    array_free(&sizes);
}

// --- Temperature-dependent conductivity ------------------------------------

static void test_temperature_dependent(void) {
    printf("conductivity that varies with temperature:\n");
    // A slab between two fixed temperatures with k(T) linear in T. The
    // exact answer is not linear in x any more, and the heat flow is the
    // one thing still writable: in steady state q is constant, so
    // q L = integral of k(T) dT between the two ends, which for a linear
    // k is the mean conductivity times the difference.
    const double length = 0.2;
    const double hot = 800.0;
    const double cold = 300.0;
    Slab slab;
    make_slab(length, 1.0, 16, 1, &slab);
    FemMaterialCurve *varying = &slab.model.materials.items[0].conductivity;
    array_clear(varying);
    const FemCurvePoint first = {300.0, 60.0};
    const FemCurvePoint second = {800.0, 20.0};
    array_push(varying, first);
    array_push(varying, second);
    fix_end(&slab, false, hot);
    fix_end(&slab, true, cold);

    FemThermalResult result;
    CHECK_MESSAGE(solve_steady(&slab.model, &result), result.error);
    if (result.ok) {
        const double mean = 0.5 * (fem_material_curve_at(varying, hot) + fem_material_curve_at(varying, cold));
        const double exact_flow = mean * (hot - cold) / length;
        double supplied = 0.0;
        for (int node = 0; node < node_count(&slab.model); ++node) {
            if (fabs(slab.model.nodes.items[idx(node)].x) < 1e-12) supplied += result.reaction.items[idx(node)];
        }
        printf("  heat flow %.4f W (the mean-conductivity integral gives %.4f), %d sweeps\n", supplied, exact_flow,
               result.iterations);
        CHECK(fabs(supplied - exact_flow) < exact_flow * 0.01);
        CHECK(result.energy_residual < 1e-9);
        // NOT LINEAR IN X ANY MORE, which is the check that the varying
        // conductivity reached the element rather than being averaged away.
        // The direction is worth getting right rather than guessing at: the
        // conductivity *falls* with temperature here, so it is the hot end
        // that conducts badly, the gradient is steep there and shallow at the
        // cold end, and the temperature drops quickly and then levels off.
        // The midpoint is therefore *below* the straight line, not above it.
        double middle = 0.0;
        int counted = 0;
        for (int node = 0; node < node_count(&slab.model); ++node) {
            if (fabs(slab.model.nodes.items[idx(node)].x - length * 0.5) > 1e-12) continue;
            middle += result.temperature.items[idx(node)];
            ++counted;
        }
        middle /= (double)(counted < 1 ? 1 : counted);
        printf("  midpoint %.4f K, against %.4f K if conductivity were constant\n", middle, 0.5 * (hot + cold));
        CHECK(middle < 0.5 * (hot + cold) - 1.0);
        // MANY SWEEPS, AND THAT IS THE POINT RATHER THAN AN OVERSIGHT. The
        // conductivity is iterated as a fixed point, because its consistent
        // tangent is not symmetric and the direct solver factors symmetric
        // matrices; the note in fem_thermal.c says what fixing it needs.
        // Linear convergence on a conductivity that drops by two thirds across
        // the range costs tens of sweeps, and the number is asserted so that
        // making it quadratic later shows up here as the improvement it is.
        CHECK(result.iterations > 10);
        CHECK(result.iterations < 40);
    }
    fem_thermal_result_free(&result);
    slab_free(&slab);
}

// --- Transient (Part I.2) --------------------------------------------------

// A slab starting uniform at T0, both faces dropped to T1 at t = 0. The
// exact answer is a Fourier series in space and decaying exponentials in
// time, and it is worth writing out rather than approximating because it
// is the only thing here that knows what the right transient is.
//
//   T(x,t) = T1 + (T0 - T1) * sum over odd n of
//            (4/(n pi)) sin(n pi x/L) exp(-alpha (n pi/L)^2 t)
static double slab_exact(double x, double t, double length, double alpha, double start, double face) {
    double sum = 0.0;
    for (int n = 1; n < 400; n += 2) {
        const double lambda = n * kPi / length;
        sum += (4.0 / (n * kPi)) * sin(lambda * x) * exp(-alpha * lambda * lambda * t);
    }
    return face + (start - face) * sum;
}

static void test_transient_against_fourier(void) {
    printf("a slab quenched at both faces, against its Fourier series:\n");
    const double length = 0.1;
    const double k = 45.0;
    const double density = 7850.0;
    const double specific_heat = 460.0;
    const double alpha = k / (density * specific_heat);
    const double start = 500.0;
    const double face = 300.0;
    // Long enough that several modes have decayed and short enough that
    // the first has not: the interesting part of the transient.
    const double end = 0.25 * length * length / alpha;

    Slab slab;
    make_slab(length, k, 40, 1, &slab);
    set_specific_heat(&slab, density, specific_heat);
    fix_end(&slab, false, face);
    fix_end(&slab, true, face);
    double *initial = uniform(&slab.model, start);

    FemTransientOptions options = FEM_TRANSIENT_OPTIONS_INIT;
    options.theta = 0.5;
    options.end_time = end;
    options.step = end / 200.0;
    FemTransientResult result;
    CHECK_MESSAGE(solve_transient(&slab.model, initial, &options, &result), result.error);
    if (result.ok) {
        double worst = 0.0;
        for (int node = 0; node < node_count(&slab.model); ++node) {
            const double x = slab.model.nodes.items[idx(node)].x;
            if (x < 1e-12 || x > length - 1e-12) continue;
            const double exact = slab_exact(x, end, length, alpha, start, face);
            worst = max_of(worst, fabs(result.temperature.items[idx(node)] - exact));
        }
        printf("  after %.4f s: middle %.4f K, series says %.4f K, worst node error %.4f K\n", end, result.highest,
               slab_exact(length * 0.5, end, length, alpha, start, face), worst);
        printf("  %d steps, energy residual %.2e\n", result.steps, result.energy_residual);
        // A fraction of a kelvin out of a two hundred kelvin transient.
        CHECK(worst < (start - face) * 0.005);
        CHECK(result.energy_residual < 1e-6);
        // It really cooled: the middle is between the two, not at either.
        CHECK(result.highest < start);
        CHECK(result.highest > face);
    }
    fem_transient_result_free(&result);
    free(initial);
    slab_free(&slab);
}

// The temperature a quenched slab ends at, run with `step`. The caller
// frees it.
static CadDoubles time_order_run(double length, double k, double end, double theta, double step) {
    Slab slab;
    make_slab(length, k, 12, 1, &slab);
    set_specific_heat(&slab, 7850.0, 460.0);
    fix_end(&slab, false, 300.0);
    fix_end(&slab, true, 300.0);
    double *initial = uniform(&slab.model, 500.0);
    FemTransientOptions options = FEM_TRANSIENT_OPTIONS_INIT;
    options.theta = theta;
    options.end_time = end;
    options.step = step;
    FemTransientResult result;
    if (!solve_transient(&slab.model, initial, &options, &result)) {
        printf("    %s\n", str_cstr(&result.error));
        ++failures;
    }
    const CadDoubles temperature = result.temperature;
    result.temperature = (CadDoubles){NULL, 0, 0};
    fem_transient_result_free(&result);
    free(initial);
    slab_free(&slab);
    return temperature;
}

static void test_time_order(void) {
    printf("the order of the time integration:\n");
    // MEASURED AGAINST A REFERENCE ON THE SAME MESH, not against the
    // analytic answer. The spatial discretisation has an error of its own
    // and it does not shrink when the step does, so comparing with the
    // exact solution measures the sum of the two and reports an order of
    // zero as soon as the spatial part dominates. A reference taken with a
    // very small step on the same mesh has the same spatial error, which
    // therefore cancels.
    const double length = 0.1;
    const double k = 45.0;
    const double alpha = k / (7850.0 * 460.0);
    const double end = 0.05 * length * length / alpha;
    static const double thetas[] = {1.0, 0.5};
    static const int step_counts[] = {8, 16, 32, 64};
    for (int t = 0; t < 2; ++t) {
        const double theta = thetas[t];
        CadDoubles reference = time_order_run(length, k, end, theta, end / 2048.0);
        CadDoubles errors = {NULL, 0, 0};
        FemInts counts = {NULL, 0, 0};
        for (int s = 0; s < 4; ++s) {
            const int steps = step_counts[s];
            CadDoubles coarse = time_order_run(length, k, end, theta, end / steps);
            double worst = 0.0;
            for (size_t i = 0; i < coarse.len && i < reference.len; ++i) {
                worst = max_of(worst, fabs(coarse.items[i] - reference.items[i]));
            }
            array_push(&errors, worst);
            array_push(&counts, steps);
            array_free(&coarse);
        }
        printf("  theta = %.1f, expecting order %.0f\n", theta, theta == 0.5 ? 2.0 : 1.0);
        CadDoubles orders = {NULL, 0, 0};
        for (size_t i = 0; i < errors.len; ++i) {
            if (i == 0) {
                printf("      %3d steps   error %.4e\n", counts.items[i], errors.items[i]);
                continue;
            }
            const double order = log(errors.items[i - 1] / errors.items[i]) / log(2.0);
            array_push(&orders, order);
            printf("      %3d steps   error %.4e   order %.3f\n", counts.items[i], errors.items[i], order);
        }
        const double expected = theta == 0.5 ? 2.0 : 1.0;
        CHECK(array_last(&orders) > expected - 0.25);
        CHECK(array_last(&orders) < expected + 0.5);
        CHECK(array_last(&errors) < errors.items[0] * 0.4);
        array_free(&orders);
        array_free(&counts);
        array_free(&errors);
        array_free(&reference);
    }
}

static void test_adaptive_stepping(void) {
    printf("adaptive stepping:\n");
    // A slab heated by a flux that is switched on at t = 0: the gradient
    // is steepest at the very start and settles, which is the shape every
    // thermal transient has and the shape a fixed step handles worst --
    // too coarse at the start or wastefully fine at the end.
    const double length = 0.1;
    const double k = 45.0;
    const double end = 200.0;
    Slab slab;
    make_slab(length, k, 20, 1, &slab);
    set_specific_heat(&slab, 7850.0, 460.0);
    for (size_t i = 0; i < slab.at_x_min.len; ++i) {
        FemThermalFacet *facet = &slab.at_x_min.items[i];
        facet->flux = 20000.0;
        add_facet(&slab.model, facet);
    }
    for (size_t i = 0; i < slab.at_x_max.len; ++i) {
        FemThermalFacet *facet = &slab.at_x_max.items[i];
        facet->convection = 50.0;
        facet->ambient = 300.0;
        add_facet(&slab.model, facet);
    }
    double *initial = uniform(&slab.model, 300.0);

    FemTransientOptions fine = FEM_TRANSIENT_OPTIONS_INIT;
    fine.theta = 1.0;
    fine.end_time = end;
    fine.step = end / 4000.0;
    FemTransientResult reference;
    CHECK_MESSAGE(solve_transient(&slab.model, initial, &fine, &reference), reference.error);

    FemTransientOptions adaptive = FEM_TRANSIENT_OPTIONS_INIT;
    adaptive.theta = 1.0;
    adaptive.end_time = end;
    adaptive.step = end / 1000.0;
    adaptive.adaptive = true;
    adaptive.tolerance = 2e-4;
    FemTransientResult result;
    CHECK_MESSAGE(solve_transient(&slab.model, initial, &adaptive, &result), result.error);
    if (result.ok && reference.ok) {
        double worst = 0.0;
        for (size_t i = 0; i < result.temperature.len; ++i) {
            worst = max_of(worst, fabs(result.temperature.items[i] - reference.temperature.items[i]));
        }
        printf("  %d steps (%d rejected), from %.4g s to %.4g s; %d fixed steps for the reference\n", result.steps,
               result.rejected, result.smallest_step, result.largest_step, reference.steps);
        printf("  agrees with the fine fixed-step run to %.4f K of a %.1f K rise\n", worst,
               reference.highest - 300.0);
        // FEWER STEPS AND A STEP THAT GREW, which together are the claim: an
        // adaptive integrator that took a uniform step would be a fixed-step
        // integrator with extra cost.
        CHECK(result.steps < reference.steps / 4);
        CHECK(result.largest_step > result.smallest_step * 10.0);
        // And it agrees with the fine run, which is what the tolerance was
        // asked for.
        CHECK(worst < (reference.highest - 300.0) * 0.01);
        CHECK(result.energy_residual < 1e-5);
    }
    fem_transient_result_free(&result);
    fem_transient_result_free(&reference);
    free(initial);
    slab_free(&slab);
}

static void test_explicit_stability(void) {
    printf("the explicit method's stability limit:\n");
    const double length = 0.1;
    Slab slab;
    make_slab(length, 45.0, 10, 1, &slab);
    set_specific_heat(&slab, 7850.0, 460.0);
    fix_end(&slab, false, 400.0);
    fix_end(&slab, true, 300.0);
    double *initial = uniform(&slab.model, 300.0);

    const double limit = fem_explicit_stability_limit(&slab.model, 300.0);
    const double alpha = 45.0 / (7850.0 * 460.0);
    const double h = length / 10.0;
    printf("  limit %.4g s; h^2/(2 alpha) is %.4g s\n", limit, h * h / (2.0 * alpha));
    // The classical explicit limit for this operator is h^2/(2 alpha) up
    // to a constant that depends on the element and the lumping. Being
    // within an order of magnitude of it is the statement worth making;
    // being exactly it would mean the bound had been fitted to the formula
    // rather than computed from the matrices.
    CHECK(limit > 0.0);
    CHECK(limit < h * h / (2.0 * alpha));
    CHECK(limit > h * h / (2.0 * alpha) * 0.01);

    // ASKED FOR TOO LARGE A STEP, IT REFUSES RATHER THAN DIVERGING. An
    // explicit method handed a step past its limit does not produce a
    // slightly worse answer, it produces oscillations that double every
    // step until the numbers stop being numbers -- and the result looks
    // like a modelling problem.
    FemTransientOptions bad = FEM_TRANSIENT_OPTIONS_INIT;
    bad.theta = 0.0;
    bad.end_time = 10.0;
    bad.step = limit * 4.0;
    FemTransientResult result;
    CHECK(!solve_transient(&slab.model, initial, &bad, &result));
    CHECK(contains(&result.error, "conditional stability"));
    printf("  %s\n", str_cstr(&result.error));

    // And within the limit it works, and agrees with the implicit method.
    FemTransientOptions good = bad;
    good.step = limit * 0.4;
    good.end_time = 20.0;
    FemTransientResult explicit_run;
    CHECK_MESSAGE(solve_transient(&slab.model, initial, &good, &explicit_run), explicit_run.error);
    FemTransientOptions implicit = good;
    implicit.theta = 1.0;
    FemTransientResult implicit_run;
    CHECK_MESSAGE(solve_transient(&slab.model, initial, &implicit, &implicit_run), implicit_run.error);
    if (explicit_run.ok && implicit_run.ok) {
        double worst = 0.0;
        for (size_t i = 0; i < explicit_run.temperature.len; ++i) {
            worst = max_of(worst, fabs(explicit_run.temperature.items[i] - implicit_run.temperature.items[i]));
        }
        printf("  explicit and implicit agree to %.4f K at the same step\n", worst);
        CHECK(worst < 5.0);
    }
    fem_transient_result_free(&implicit_run);
    fem_transient_result_free(&explicit_run);
    fem_transient_result_free(&result);
    free(initial);
    slab_free(&slab);
}

int main(void) {
    test_fixed_temperatures();
    test_flux_and_convection();
    test_radiation();
    test_manufactured_solution();
    test_temperature_dependent();
    test_transient_against_fourier();
    test_time_order();
    test_adaptive_stepping();
    test_explicit_stability();
    if (failures != 0) {
        printf("fem_thermal_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_thermal_test passed (%d checks)\n", checks);
    return 0;
}
