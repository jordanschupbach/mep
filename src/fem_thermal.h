#ifndef MEP_FEM_THERMAL_H
#define MEP_FEM_THERMAL_H

#include "fem_elem.h"
#include "fem_mesh.h"
#include "fem_solve.h"
#include "fem_study.h"
#include "num_sparse.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Steady-state heat conduction (plans/CAD_FEM_PLAN.md Part I.1).
//
// WHY THIS IS THE FIRST PHYSICS AFTER STATICS. It is a scalar field, so
// one unknown per node instead of three, and the whole of the machinery
// Parts H.1 to H.5 built -- shape functions, quadrature, a sparsity
// pattern, constraint elimination, a direct and an iterative solver --
// applies unchanged with the vector parts taken out. Everything genuinely
// new here is in the boundary conditions, and that is where the
// interesting part is: two of the four are *nonlinear*.
//
//   * A fixed temperature is a prescribed value, eliminated exactly as a
//     prescribed displacement is.
//   * A flux is a load, integrated over the face the same way a pressure
//     is.
//   * CONVECTION IS NOT A LOAD. `h(T - T_ambient)` depends on the
//     unknown, so part of it belongs on the left-hand side: it adds
//     `h * integral(N N^T)` to the conductivity matrix and
//     `h * T_ambient * integral(N)` to the load. Treating the whole of it
//     as a load and iterating converges slowly or not at all, and treating
//     it as a fixed temperature is a different problem.
//   * RADIATION IS NONLINEAR IN THE UNKNOWN TO THE FOURTH POWER.
//     `emissivity * sigma * (T^4 - T_ambient^4)` is linearised about the
//     current temperature and iterated, which is Newton's method with the
//     derivative written out: the tangent term is
//     `4 * emissivity * sigma * T^3`. Using the secant coefficient
//     `emissivity * sigma * (T + T_a)(T^2 + T_a^2)` on the left instead
//     converges too, and linearly rather than quadratically; the tangent
//     is used here and the residual is reported so that a caller can see
//     it converge.

// fem_thermal_material_init gives HEAD's defaults ("material", steel's
// density, specific heat and conductivity); fem_thermal_material_free
// releases it.
typedef struct FemThermalMaterial {
    Str name;
    // Only the transient solve needs these two, and it needs both: what
    // governs how fast a body heats is the product, the volumetric heat
    // capacity in J/(m^3 K). They are kept apart because that is how a
    // datasheet gives them.
    double density;                  // kg/m^3, 7850
    FemMaterialCurve specific_heat;  // J/(kg K), constant 460
    // W/(m K). A curve because conductivity varies with temperature for
    // every real material, and once it does the problem is nonlinear in
    // the same loop radiation already needs. Constant 45.
    FemMaterialCurve conductivity;
} FemThermalMaterial;

void fem_thermal_material_init(FemThermalMaterial *m);
void fem_thermal_material_free(FemThermalMaterial *m);

typedef struct FemThermalMaterials {
    FemThermalMaterial *items;
    size_t len, cap;
} FemThermalMaterials;

// One facet of the boundary carrying a condition. Built by hand or, more
// usually, by fem_face_conditions below from a mesh and a CAD face.
// fem_thermal_facet_init: a Tri3 with no nodes and no condition, at an
// ambient of 293.15 K; fem_thermal_facet_free releases the node list.
typedef struct FemThermalFacet {
    FemElementShape shape;
    FemInts nodes;
    // W/m^2, positive into the body.
    double flux;
    // W/(m^2 K); zero for no convection.
    double convection;
    // Zero for no radiation. The Stefan-Boltzmann constant is applied
    // here, so this is the emissivity itself.
    double emissivity;
    // K. Shared by convection and radiation, which is what a surface
    // exchanging with one environment means.
    double ambient;
} FemThermalFacet;

void fem_thermal_facet_init(FemThermalFacet *f);
void fem_thermal_facet_free(FemThermalFacet *f);

typedef struct FemThermalFacets {
    FemThermalFacet *items;
    size_t len, cap;
} FemThermalFacets;

// Frees every facet and the array.
void fem_thermal_facets_free(FemThermalFacets *f);

// A node held at a temperature, in kelvin.
typedef struct FemFixedTemperature {
    int node;
    double value;
} FemFixedTemperature;

typedef struct FemFixedTemperatures {
    FemFixedTemperature *items;
    size_t len, cap;
} FemFixedTemperatures;

// fem_thermal_model_init: empty; fem_thermal_model_free releases everything.
typedef struct FemThermalModel {
    CadVec3s nodes;
    // Shape and connectivity are exactly the structural ones; only the
    // number of unknowns per node differs. Sharing the type is the point:
    // a thermal-structural coupling has to be on the same mesh.
    FemBoundElements elements;
    FemThermalMaterials materials;
    // W/m^3, one per element, or empty for none.
    CadDoubles source;
    FemThermalFacets facets;
    // Node index and value, in kelvin.
    FemFixedTemperatures fixed;
} FemThermalModel;

void fem_thermal_model_init(FemThermalModel *m);
void fem_thermal_model_free(FemThermalModel *m);
int fem_thermal_model_node_count(const FemThermalModel *m);
int fem_thermal_model_element_count(const FemThermalModel *m);

typedef struct FemThermalOptions {
    FemSolverKind solver;
    NumOrdering ordering;
    // Newton, for radiation and for temperature-dependent conductivity.
    int max_iterations;
    // On the residual, relative to the largest heat flow in the problem.
    double tolerance;
    double initial_temperature;
} FemThermalOptions;

#define FEM_THERMAL_OPTIONS_INIT {FEM_SOLVER_DIRECT, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 40, 1e-10, 293.15}

// A list of whole fields, one value per node each (fem_thermal_fields_free).
typedef struct FemThermalFields {
    CadDoubles *items;
    size_t len, cap;
} FemThermalFields;

void fem_thermal_fields_free(FemThermalFields *f);

// fem_thermal_result_init: not ok, empty; fem_thermal_result_free releases it.
typedef struct FemThermalResult {
    bool ok;
    Str error;
    CadDoubles temperature;
    // Heat flux at each element's centre, W/m^2.
    CadVec3s flux;
    // Heat flowing in or out at each fixed node, W. Their sum plus every
    // applied source and surface load is zero, which is the conservation
    // check the solver makes on itself.
    CadDoubles reaction;
    double lowest;
    double highest;
    int iterations;
    double residual;
    // Net power imbalance over the total power in the problem. At
    // round-off for a converged solve.
    double energy_residual;
    // One field per entry of `sample_times`, in the same order.
    FemThermalFields samples;
} FemThermalResult;

void fem_thermal_result_init(FemThermalResult *r);
void fem_thermal_result_free(FemThermalResult *r);

// `*out` is reset first (freeing what it held). On failure it keeps the
// error and whatever the solve had reached (the residual and iteration of
// the sweep that failed).
bool fem_solve_steady_heat(const FemThermalModel *model, const FemThermalOptions *options, FemThermalResult *out);

// Facets covering one CAD face of a mesh, ready for a condition to be set
// on them. The thermal counterpart of fem_face_traction, and for the same
// reason: a condition belongs to a face of the model, not to a list of
// node numbers.
// `*out` is cleared (freeing its facets) first; `*error` is written only on
// failure.
bool fem_face_conditions(const FemVolumeMesh *mesh, CadEntityId face, FemThermalFacets *out, Str *error);

// --- Transient heat (Part I.2) --------------------------------------------

// GENERALISED THETA, AND THE CHOICE IS NOT A DETAIL. The step is
//
//     C (T' - T)/dt = theta * S(T') + (1 - theta) * S(T)
//
// where S is the steady residual -- everything conducted, supplied and
// exchanged -- and C the heat capacity. Three values matter:
//
//   theta = 1    backward Euler. First order in the step, and
//                unconditionally stable *and monotone*: it cannot
//                overshoot, whatever the step. The right default, because
//                a thermal transient's early steps are always too large
//                for the gradients in them.
//   theta = 0.5  Crank-Nicolson. Second order, and unconditionally stable
//                without being monotone -- it oscillates around a sharp
//                front instead of diverging from it, which looks like a
//                mesh problem and is not. Worth its extra order when the
//                solution is smooth in time.
//   theta = 0    forward Euler. Explicit, no solve per step, and only
//                conditionally stable: the limit is proportional to the
//                square of the element size, so refining a mesh by ten
//                costs a hundred times the steps. Offered because it is
//                the right answer for a very short transient on a coarse
//                mesh, and refused by the stability check when it is not.
typedef struct FemTransientOptions {
    double theta;     // 1
    double end_time;  // 1
    // The first step. Zero asks for one hundredth of the end time, which
    // is a starting guess and nothing more when adaptive is on.
    double step;
    // ADAPTIVE BY STEP DOUBLING. One step of dt and two of dt/2 differ by
    // an amount proportional to the local error, which is the cheapest
    // honest estimate there is: it costs three solves per accepted step
    // and needs nothing but the integrator it is estimating.
    bool adaptive;
    // Relative to the temperature range the solution has covered so far,
    // so that the same tolerance means the same thing whether the model is
    // in kelvin or in degrees and whatever it is being heated by.
    double tolerance;  // 1e-4
    double min_step;
    double max_step;
    int max_steps;  // 200000
    FemSolverKind solver;
    NumOrdering ordering;
    int newton_iterations;    // 30
    double newton_tolerance;  // 1e-10
    // TIMES TO RECORD THE WHOLE FIELD AT, for animation (Part J.3) and
    // for time histories at a probe (J.4). Ascending, within [0, end
    // time]. Asking for them by time rather than taking whatever the
    // steps happen to be is the whole point: the steps are adaptive, so a
    // history recorded at them is unevenly spaced and changes shape when
    // the tolerance does, which is no way to drive a fixed frame rate.
    // The field is linearly interpolated within the step that brackets
    // each time, which matches the integrator's own order.
    // Read only; the caller owns it.
    CadDoubles sample_times;
} FemTransientOptions;

#define FEM_TRANSIENT_OPTIONS_INIT                                                                                  \
    {1.0, 1.0, 0.0, false, 1e-4, 0.0, 0.0, 200000, FEM_SOLVER_DIRECT, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, 30, \
     1e-10, {NULL, 0, 0}}

// fem_transient_result_init: not ok, empty; fem_transient_result_free
// releases it.
typedef struct FemTransientResult {
    bool ok;
    Str error;
    StrList warnings;
    // At the end time.
    CadDoubles temperature;
    double time;
    int steps;
    int rejected;
    double smallest_step;
    double largest_step;
    double lowest;
    double highest;
    // Energy in minus energy stored, over the energy that moved. A
    // statement about the whole history rather than about one step.
    double energy_residual;
    // One field per entry of `sample_times`, in the same order.
    FemThermalFields samples;
} FemTransientResult;

void fem_transient_result_init(FemTransientResult *r);
void fem_transient_result_free(FemTransientResult *r);

// `initial` holds `initial_count` temperatures, one per node. `*out` is
// reset first; on failure it keeps the error and the history recorded so
// far (steps, step sizes, samples).
bool fem_solve_transient_heat(const FemThermalModel *model, const double *initial, size_t initial_count,
                              const FemTransientOptions *options, FemTransientResult *out);

// The explicit method's stability limit: the largest step forward Euler
// can take on this model before it diverges. Exposed because a caller
// choosing theta = 0 needs to know it, and because it is the number that
// explains why explicit time integration is not the easy option it looks
// like.
double fem_explicit_stability_limit(const FemThermalModel *model, double temperature);

#endif
