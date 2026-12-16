#ifndef MEP_FEM_ADAPT_H
#define MEP_FEM_ADAPT_H

#include "fem_mesh.h"
#include "fem_result.h"
#include "fem_static.h"
#include "fem_study.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Adaptivity (plans/CAD_FEM_PLAN.md Part J.5).
//
// WHY THIS IS THE ARGUMENT FOR THE WHOLE ARCHITECTURE, and not merely a
// feature. Adaptive refinement means throwing a mesh away and building a
// better one, and a better one can only be built against something that
// still knows what the part *is*. A package that imports a mesh can
// subdivide the elements it was given; it cannot put new nodes on the
// fillet, because it no longer has the fillet -- it has a faceted
// approximation, and every refinement makes a finer approximation of the
// facets rather than of the part. Keeping the exact B-rep through
// meshing, binding and solving is what makes the loop close.
//
// THE ESTIMATOR IS ZIENKIEWICZ AND ZHU'S, and its whole idea is that the
// recovered stress field of Part J.1 is a better answer than the
// element's own. If it is, then the difference between them estimates how
// wrong the element's own is -- without knowing the true answer, which is
// the entire difficulty of error estimation. The estimate is measured in
// the energy norm, because that is the norm the finite element method
// actually minimises in, so it is the one in which the statement is true
// rather than merely plausible.

// fem_error_estimate_init gives an empty estimate (worst element -1);
// fem_error_estimate_free releases it.
typedef struct FemErrorEstimate {
    // The energy norm of (recovered stress - element stress) over each
    // element.
    CadDoubles element_error;
    // The energy norm of the recovered stress over each element: the
    // denominator, per element, and useful on its own -- an element with
    // a large error and no energy in it is a different problem from one
    // with both.
    CadDoubles element_energy;
    // The longest edge of each element, which is what the sizing field
    // means by a size.
    CadDoubles element_size;

    double global_error;
    double global_energy;
    // error / sqrt(energy^2 + error^2), which is the form the estimate is
    // conventionally quoted in and is bounded by one however bad the
    // mesh. Dividing by the energy alone is unbounded and reports
    // thousands of percent for a mesh that is merely coarse.
    double relative_error;
    int worst_element;
} FemErrorEstimate;

void fem_error_estimate_init(FemErrorEstimate *e);
void fem_error_estimate_free(FemErrorEstimate *e);

// `displacement` is the full nodal vector, three per node; only
// `recovered->nodal` is read. `*out` is replaced (freeing what it held)
// at the start; `*error` is written only on failure.
bool fem_estimate_error(const FemAnalysisModel *model, const double *displacement, size_t count,
                        const FemStressField *recovered, FemErrorEstimate *out, Str *error);

typedef struct FemAdaptOptions {
    // The relative energy-norm error to aim for. Five percent is the
    // usual engineering default and is not a claim about the stress at
    // any one point.
    double target_relative_error;
    int cycles;
    // The most an element's size may fall in one cycle. Uncapped, the
    // first cycle on a bad mesh asks for elements a hundred times smaller
    // and the mesher either refuses or produces something enormous; the
    // estimate is not trustworthy enough at that distance to be obeyed in
    // one jump.
    double max_reduction;
    double min_size;
    // Stop once the target is met.
    bool stop_at_target;
    FemStaticOptions solve;
    // Owned by the caller (fem_volume_mesh_options_free).
    FemVolumeMeshOptions mesh;
} FemAdaptOptions;

#define FEM_ADAPT_OPTIONS_INIT {0.05, 3, 3.0, 0.0, true, FEM_STATIC_OPTIONS_INIT, FEM_VOLUME_MESH_OPTIONS_INIT}

// Zeroed is empty; fem_refinement_plan_free releases it.
typedef struct FemRefinementPlan {
    FemRefinements refinements;
    int refined;
    double smallest_requested;
    // The per-element error the target implies, which is what each
    // element is being compared against.
    double target_element_error;
} FemRefinementPlan;

void fem_refinement_plan_free(FemRefinementPlan *p);

// Turns an estimate into sizing-field refinements.
//
// THE EXPONENT IS THE ELEMENT'S CONVERGENCE RATE, not a tuning constant.
// An element of order p has an energy-norm error going as h^p, so an
// element whose error is `ratio` times too big needs its size divided by
// `ratio^(1/p)`. Using the wrong exponent does not break the loop -- it
// still converges -- it just takes more cycles, which is exactly the kind
// of quietly-wrong that is worth naming.
//
// `*out` is replaced (freeing what it held) at the start; `*error` is
// written only on failure.
bool fem_plan_refinement(const FemAnalysisModel *model, const FemErrorEstimate *estimate,
                         const FemAdaptOptions *options, FemRefinementPlan *out, Str *error);

typedef struct FemAdaptCycle {
    int elements;
    int nodes;
    double relative_error;
    double global_error;
    double strain_energy;
    double max_von_mises;
    double smallest_element;
    int refined;
} FemAdaptCycle;

typedef struct FemAdaptCycles {
    FemAdaptCycle *items;
    size_t len, cap;
} FemAdaptCycles;

// Zeroed is a not-ok, empty report; fem_adapt_report_free releases it.
typedef struct FemAdaptReport {
    bool ok;
    Str error;
    FemAdaptCycles cycles;
    bool reached_target;
    // STOPPED BECAUSE THE NEXT MESH COULD NOT BE BUILT, rather than
    // because the target was met. A refined sizing field asks for a
    // graded mesh, and grading is where a Delaunay mesher produces
    // slivers; the loop cannot fix that and must not pretend it did not
    // happen. What it *can* do is return the best result it reached and
    // say why it stopped, which is more use than a failure -- the answer
    // from the last good cycle is a real answer.
    bool stopped_early;
    Str stop_reason;
} FemAdaptReport;

void fem_adapt_report_free(FemAdaptReport *r);

// Mesh, bind, solve, estimate, refine, and go round again.
//
// Takes the CAD model and the study rather than an analysis model,
// because that is the point: each cycle re-meshes the *geometry*. An
// adaptive loop handed a mesh could only subdivide it.
//
// `*report` is replaced (freeing what it held) at the start. `*out_model`
// and `*out_result` are replaced by each cycle that gets as far as an
// estimate, and are untouched if none does.
bool fem_adaptive_solve(const CadModel *model, const CadEntityId *bodies, size_t body_count, const FemStudy *study,
                        const FemAdaptOptions *options, FemAnalysisModel *out_model, FemStaticResult *out_result,
                        FemAdaptReport *report);

#endif
