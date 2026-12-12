#ifndef MEP_FEM_STATIC_H
#define MEP_FEM_STATIC_H

#include "fem_assemble.h"
#include "fem_result.h"
#include "fem_solve.h"
#include "fem_study.h"
#include "num_sparse.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Linear static analysis (plans/CAD_FEM_PLAN.md Part H.6).
//
// The same physics Part 0.6's solver does -- isotropic linear elasticity,
// small strain, small displacement -- on the analysis model Parts H.1 to
// H.3 built instead of on the eight-node-only one Part 0.6 could offer.
// Any element the library has, any material the study carries, any
// constraint the assembly can apply.
//
// HOW THIS IS VERIFIED, AND WHY A RESIDUAL IS NOT ENOUGH. A linear
// solver can satisfy ||Ku - f|| to round-off while solving the wrong
// problem, because the residual only ever sees the matrix it was handed:
// a wrong element, a wrong load vector and a wrong constraint all produce
// a system that is solved perfectly. So the tests do three things the
// residual cannot:
//
//   * A MANUFACTURED SOLUTION. Choose a displacement field, work out
//     analytically what body force it is the answer to, apply that force,
//     and compare against the field. The error must fall at the rate the
//     element's own order predicts -- squared in h for a linear element,
//     cubed for a quadratic one -- and a rate is far harder to fake than
//     a number: an element that is wrong converges at the wrong rate or
//     to the wrong thing.
//   * PUBLISHED BENCHMARKS, whose reference values were computed by other
//     people with other codes.
//   * ANOTHER SOLVER ENTIRELY, on the identical mesh.
#ifdef __cplusplus
extern "C" {
#endif

typedef struct FemStaticOptions {
    // Direct is right up to the point where the factor stops fitting.
    FemSolverKind solver;
    NumOrdering ordering;
    // `multigrid.near_null_space` is a view the caller keeps alive; it is
    // replaced by the rigid-body modes when `rigid_body_near_null_space`
    // applies, and `block_size` is always set to 3.
    NumMultigridOptions multigrid;
    double iterative_tolerance;
    int iterative_max_iterations;
    // Supply the rigid-body modes to the multigrid preconditioner. Almost
    // always what is wanted -- see the note in num_sparse.h -- and off
    // only to demonstrate what happens without them.
    bool rigid_body_near_null_space;
    FemAssemblyOptions assembly;
    // How the stress gets from the quadrature points to the nodes (J.1).
    // `FEM_RECOVERY_AT_NODES` is the naive way and is kept to measure the
    // other against.
    FemRecovery recovery;
} FemStaticOptions;

#define FEM_STATIC_OPTIONS_INIT                                                                                   \
    {FEM_SOLVER_DIRECT, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, NUM_MULTIGRID_OPTIONS_INIT, 1e-10, 5000, true, \
     FEM_ASSEMBLY_OPTIONS_INIT, FEM_RECOVERY_EXTRAPOLATED}

// fem_static_result_init gives a not-ok, empty result (the max nodes -1);
// fem_static_result_free releases it.
typedef struct FemStaticResult {
    bool ok;
    Str error;
    StrList warnings;

    CadVec3s displacement;
    // One tensor per element, at its centroid: unaveraged, so the gap
    // between this and the averaged nodal value at the same place is a
    // direct measure of discretisation error rather than of noise. Part
    // J.5's estimator is built on exactly that gap.
    FemStressTensors element_stress;
    // Averaged over every element touching the node.
    FemStressTensors nodal_stress;
    // The full recovered field: the two above are copies of parts of it,
    // kept because they were the shape of this result before J.1 and
    // plenty of callers only want them. The unaveraged
    // per-element-per-node values and the discontinuity map live only
    // here.
    FemStressField stress;
    CadVec3s reaction;

    double max_displacement;
    int max_displacement_node;
    double max_von_mises;
    int max_von_mises_node;
    // The work the loads did on the displacements, which equals twice the
    // stored energy for a linear problem and is the single most useful
    // scalar for comparing two solutions of the same problem.
    double strain_energy;
    // ||sum of reactions + sum of loads|| over the applied load, which
    // should be at round-off. Checked by fem_solve_static itself.
    double equilibrium_residual;
    int iterations;
    Str solver_used;
} FemStaticResult;

void fem_static_result_init(FemStaticResult *r);
void fem_static_result_free(FemStaticResult *r);
// Replaces `*dst` (freeing what it held) with a deep copy of `*src`.
void fem_static_result_copy(FemStaticResult *dst, const FemStaticResult *src);

// `*out` is replaced (freeing what it held) at the start; on failure it
// keeps whatever had been filled in by then, with the reason in `error`.
bool fem_solve_static(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                      const FemStaticOptions *options, FemStaticResult *out);

// The stress at one point of one element, from a full displacement
// vector (three per node). Exposed because a test comparing against an
// analytic field wants to ask at its own points rather than at the ones
// the solver chose. `*out` is zeroed first; `*error` is written only on
// failure.
bool fem_element_stress_at(const FemAnalysisModel *model, int element, CadVec3 reference, const double *displacement,
                           FemStressTensor *out, Str *error);

// The consistent nodal load of thermal expansion (Part I.3).
//
// A temperature change wants to strain the material by
// `alpha * (T - T_ref)` in every direction, and the load that produces
// that strain is `integral(B^T D epsilon_thermal)`. Two things make this
// worth its own function rather than a term inside the assembly:
//
//   * IT IS INTEGRATED AGAINST THE FIELD, not against an element average.
//     A uniform temperature on an unconstrained body produces *no stress*
//     -- the thermal load and the stiffness cancel exactly -- so any error
//     in this integral shows up as stress in a body that should have none,
//     which is the sharpest test there is of both.
//   * It is a load like any other, so it superposes with pressure and
//     gravity, and a caller can see how much of an answer is thermal by
//     leaving it out.
//
// `*out` and `*error` are cleared first.
bool fem_thermal_load(const FemAnalysisModel *model, FemNodalLoads *out, Str *error);

// The six rigid-body modes of a model, restricted to the degrees of
// freedom a system actually carries. What a multigrid preconditioner
// needs for elasticity, and what a test checking an assembly's rank uses.
// Only `system->dof_of_row` is read. Each `out[i]` is replaced.
void fem_rigid_body_modes(const FemAnalysisModel *model, const FemSystem *system, CadDoubles out[6]);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// HEAD's structs, unchanged; each call converts to C and back. The
// conversions (static_detail::ToC/FromC) are what the not-yet-converted
// FEM units use to hand these to C.
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace fem {

struct StaticOptions {
    SolverKind solver = SolverKind::Direct;
    num::Ordering ordering = num::Ordering::ApproximateMinimumDegree;
    num::MultigridOptions multigrid;
    double iterative_tolerance = 1e-10;
    int iterative_max_iterations = 5000;
    bool rigid_body_near_null_space = true;
    AssemblyOptions assembly;
    Recovery recovery = Recovery::Extrapolated;
};

struct StaticResult {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings;

    std::vector<cad::Vec3d> displacement;
    std::vector<StressTensor> element_stress;
    std::vector<StressTensor> nodal_stress;
    StressField stress;
    std::vector<cad::Vec3d> reaction;

    double max_displacement = 0.0;
    int max_displacement_node = -1;
    double max_von_mises = 0.0;
    int max_von_mises_node = -1;
    double strain_energy = 0.0;
    double equilibrium_residual = 0.0;
    int iterations = 0;
    std::string solver_used;
};

namespace static_detail {
// C options; `views` holds the near-null-space views and must outlive
// the result.
inline FemStaticOptions ToC(const StaticOptions &o, std::vector<NumVecView> *views) {
    FemStaticOptions c = FEM_STATIC_OPTIONS_INIT;
    c.solver = o.solver == SolverKind::Iterative ? FEM_SOLVER_ITERATIVE : FEM_SOLVER_DIRECT;
    c.ordering = num::ToC(o.ordering);
    c.multigrid = num::shim_detail::ToC(o.multigrid, views);
    c.iterative_tolerance = o.iterative_tolerance;
    c.iterative_max_iterations = o.iterative_max_iterations;
    c.rigid_body_near_null_space = o.rigid_body_near_null_space;
    c.assembly = FemAssemblyOptions{o.assembly.mpc == MpcMethod::Penalty ? FEM_MPC_PENALTY : FEM_MPC_LAGRANGE,
                                    o.assembly.penalty_scale};
    c.recovery = result_detail::ToC(o.recovery);
    return c;
}
inline void FromC(const FemStaticResult &c, StaticResult *r) {
    r->ok = c.ok;
    r->error = mepc::to_std(c.error);
    r->warnings = mepc::to_std(c.warnings);
    result_detail::Read(&r->displacement, c.displacement);
    result_detail::Read(&r->element_stress, c.element_stress);
    result_detail::Read(&r->nodal_stress, c.nodal_stress);
    r->stress = StressField{};
    result_detail::FromC(c.stress, &r->stress);
    result_detail::Read(&r->reaction, c.reaction);
    r->max_displacement = c.max_displacement;
    r->max_displacement_node = c.max_displacement_node;
    r->max_von_mises = c.max_von_mises;
    r->max_von_mises_node = c.max_von_mises_node;
    r->strain_energy = c.strain_energy;
    r->equilibrium_residual = c.equilibrium_residual;
    r->iterations = c.iterations;
    r->solver_used = mepc::to_std(c.solver_used);
}
// An owned C copy (fem_static_result_free).
inline void ToC(const StaticResult &r, FemStaticResult *c) {
    fem_static_result_init(c);
    c->ok = r.ok;
    str_set(&c->error, mepc::sv(r.error));
    c->warnings = mepc::to_strlist(r.warnings);
    study_detail::Fill(&c->displacement, r.displacement);
    study_detail::Fill(&c->element_stress, r.element_stress);
    study_detail::Fill(&c->nodal_stress, r.nodal_stress);
    result_detail::ToC(r.stress, &c->stress);
    study_detail::Fill(&c->reaction, r.reaction);
    c->max_displacement = r.max_displacement;
    c->max_displacement_node = r.max_displacement_node;
    c->max_von_mises = r.max_von_mises;
    c->max_von_mises_node = r.max_von_mises_node;
    c->strain_energy = r.strain_energy;
    c->equilibrium_residual = r.equilibrium_residual;
    c->iterations = r.iterations;
    str_set(&c->solver_used, mepc::sv(r.solver_used));
}
// A C view of the parts of a System rigid-body modes read.
inline FemSystem DofView(const System &system) {
    FemSystem c;
    std::memset(static_cast<void *>(&c), 0, sizeof c);
    c.dof_of_row = FemInts{const_cast<int *>(system.dof_of_row.data()), system.dof_of_row.size(), 0};
    return c;
}
}  // namespace static_detail

inline bool SolveStatic(const AnalysisModel &model, const std::vector<MultiPointConstraint> &constraints,
                        const StaticOptions &options, StaticResult *out) {
    const study_detail::AnalysisModelC m(model);
    FemMultiPointConstraints c = assemble_detail::ToC(constraints);
    std::vector<NumVecView> views;
    const FemStaticOptions o = static_detail::ToC(options, &views);
    FemStaticResult r;
    fem_static_result_init(&r);
    const bool ok = fem_solve_static(m.get(), c.items, c.len, &o, &r);
    *out = StaticResult{};
    static_detail::FromC(r, out);
    fem_static_result_free(&r);
    fem_mpcs_free(&c);
    return ok;
}

inline bool ElementStressAt(const AnalysisModel &model, int element, const cad::Vec3d &reference,
                            const std::vector<double> &displacement, StressTensor *out, std::string *error) {
    const study_detail::AnalysisModelC m(model);
    model_detail::ErrorIO e(error);
    return fem_element_stress_at(m.get(), element, cad::ToC(reference), displacement.data(),
                                 reinterpret_cast<FemStressTensor *>(out), e.get());
}

inline bool ThermalLoad(const AnalysisModel &model, std::vector<NodalLoad> *out, std::string *error) {
    const study_detail::AnalysisModelC m(model);
    FemNodalLoads loads = {nullptr, 0, 0};
    model_detail::ErrorIO e(error);
    const bool ok = fem_thermal_load(m.get(), &loads, e.get());
    study_detail::Read(out, loads);
    std::free(loads.items);
    return ok;
}

inline std::vector<std::vector<double>> RigidBodyModes(const AnalysisModel &model, const System &system) {
    const study_detail::AnalysisModelC m(model);
    const FemSystem s = static_detail::DofView(system);
    CadDoubles modes[6];
    for (CadDoubles &d : modes) d = CadDoubles{nullptr, 0, 0};
    fem_rigid_body_modes(m.get(), &s, modes);
    std::vector<std::vector<double>> out;
    for (CadDoubles &d : modes) out.push_back(assemble_detail::Take(d));
    return out;
}

}  // namespace fem
#endif

#endif
