#ifndef MEP_FEM_NONLINEAR_H
#define MEP_FEM_NONLINEAR_H

#include "fem_assemble.h"
#include "fem_contact.h"
#include "fem_static.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Geometric nonlinearity (plans/CAD_FEM_PLAN.md Part I.6).
//
// TOTAL LAGRANGIAN: everything is integrated over the *undeformed* body,
// with the Green-Lagrange strain and the second Piola-Kirchhoff stress.
// The alternative -- updating the reference configuration as the body
// moves -- needs the same equations rewritten each step and buys nothing
// for a hyperelastic material.
//
// WHY THE STRAIN MEASURE IS THE WHOLE POINT. Linear analysis uses
// `(grad u + grad u^T)/2`, which is not zero for a rigid rotation: rotate
// a body ninety degrees and it reports a strain of one, so a solver built
// on it tears a rotating part apart. Green-Lagrange,
// `E = (F^T F - I)/2`, is exactly zero for any rigid rotation however
// large, and that single property is what "geometrically nonlinear"
// means. It is also the sharpest available test, because it is exact
// rather than asymptotic.
//
// NEWTON WITH A CONSISTENT TANGENT, AND THE PROOF IS THE CONVERGENCE
// RATE. The tangent has two parts -- the material one, which is the
// linear stiffness with the deformation folded in, and the geometric one,
// which is the same stress-stiffness term Part I.5 assembles. Leave
// either out and Newton still converges, linearly, which looks like a
// hard problem rather than a wrong derivative. So the residual is
// reported at every iteration and the tests check that it *squares*.
//
// AND ARC LENGTH, BECAUSE LOAD CONTROL CANNOT PASS A LIMIT POINT. A
// shallow arch pushed down reaches a load beyond which no equilibrium
// exists at all; Newton under load control diverges there, and the honest
// reading of that divergence is not "the solver failed" but "there is
// nothing to find". Arc length makes the load factor an unknown and
// constrains the *distance* travelled along the equilibrium path instead,
// which walks round the limit point and down the far side.

typedef struct FemNonlinearOptions {
    // Load steps for the load-controlled path.
    int steps;
    int max_iterations;
    // On the residual, relative to the applied load.
    double tolerance;
    // Halve the step and try again, up to this many times, when a step
    // will not converge.
    int max_cuts;
    // Line search on the Newton direction. Cheap insurance: a full
    // Newton step can overshoot badly early in a strongly nonlinear
    // problem, and backtracking on the energy costs one residual
    // evaluation per trial.
    bool line_search;
    NumOrdering ordering;
    FemAssemblyOptions assembly;
    // Rigid obstacles the model may not pass through. Empty for none.
    // A view the caller owns (fem_contact_set_free).
    FemContactSet contact;
} FemNonlinearOptions;

#define FEM_NONLINEAR_OPTIONS_INIT \
    {10, 30, 1e-9, 6, true, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, FEM_ASSEMBLY_OPTIONS_INIT, FEM_CONTACT_SET_INIT}

typedef struct FemArcLengthOptions {
    int steps;
    int max_iterations;
    double tolerance;
    // The first step's arc length, as a fraction of the displacement a
    // linear solve under the full load would give. Zero picks 1/steps.
    double first_step;
    // Adapt the arc length to how hard the last step was.
    bool adaptive;
    double max_factor;
    NumOrdering ordering;
    FemAssemblyOptions assembly;
} FemArcLengthOptions;

#define FEM_ARC_LENGTH_OPTIONS_INIT \
    {40, 30, 1e-9, 0.0, true, 2.0, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, FEM_ASSEMBLY_OPTIONS_INIT}

// fem_nonlinear_step_free releases the displacement.
typedef struct FemNonlinearStep {
    double load_factor;
    CadVec3s displacement;
    int iterations;
    double residual;
} FemNonlinearStep;

typedef struct FemNonlinearSteps {
    FemNonlinearStep *items;
    size_t len, cap;
} FemNonlinearSteps;

void fem_nonlinear_step_free(FemNonlinearStep *s);

// Zeroed is a not-ok, empty result; fem_nonlinear_result_free releases it.
typedef struct FemNonlinearResult {
    bool ok;
    Str error;
    StrList warnings;
    FemNonlinearSteps path;
    // The last converged state.
    CadVec3s displacement;
    double load_factor;
    int total_iterations;
    int cuts;
    // The residual of each Newton iteration of the last step, so that a
    // caller -- or a test -- can see it square.
    CadDoubles last_residuals;
    // How many nodes were touching at the end, and by how much they had
    // sunk in. The penetration is the penalty method's error made visible:
    // it is the price of the method, and reporting it lets a caller decide
    // whether the price was worth paying.
    int touching;
    double worst_penetration;
} FemNonlinearResult;

void fem_nonlinear_result_free(FemNonlinearResult *r);

// The internal force and consistent tangent of the whole model at a
// displacement state. Exposed because every check worth making here is
// about these two rather than about a solution: the internal force of a
// rigidly rotated body must vanish, and the tangent must be the
// derivative of the internal force, which a finite difference can test.
// `*error` is cleared first; `*out_force` is replaced once the
// displacement's length has been checked, and `*out_tangent` (which may
// be NULL, for the force alone) only on success.
bool fem_internal_force(const FemAnalysisModel *model, const double *displacement, size_t count,
                        const FemSparsityPattern *pattern, CadDoubles *out_force, NumCsr *out_tangent, Str *error);

// Load-controlled Newton-Raphson, in steps. `*out` is replaced (freeing
// what it held) at the start.
bool fem_solve_nonlinear(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                         const FemNonlinearOptions *options, FemNonlinearResult *out);

// Riks arc-length continuation, which can pass a limit point. `*out` is
// replaced (freeing what it held) at the start.
bool fem_solve_arc_length(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                          const FemArcLengthOptions *options, FemNonlinearResult *out);

#endif
