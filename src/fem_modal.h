#ifndef MEP_FEM_MODAL_H
#define MEP_FEM_MODAL_H

#include "fem_assemble.h"
#include "fem_static.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Modal analysis (plans/CAD_FEM_PLAN.md Part I.4).
//
// The generalised eigenproblem `K phi = lambda M phi`, whose eigenvalues
// are the squared natural frequencies and whose vectors are the shapes
// the structure moves in. Everything here rests on two things Part H
// already built: the assembled stiffness, and a factorization that
// reports how many negative pivots it found.
//
// SHIFT AND INVERT, BECAUSE THE WANTED MODES ARE THE SMALL ONES. A power
// method converges to the *largest* eigenvalue, and the largest natural
// frequency of a finite element mesh is an artefact of the mesh rather
// than anything a structure does. Replacing the operator by
// `(K - sigma M)^-1 M` turns the eigenvalues nearest `sigma` into the
// largest ones, so the same iteration finds the modes that matter and
// finds them fastest. It costs one factorization, which the direct solver
// already does well, and it is why a modal solver is built on a direct
// solver rather than an iterative one.
//
// AND THE STURM SEQUENCE, BECAUSE THE FAILURE MODE IS SILENCE. An
// iterative eigensolver returns the modes it converged to. If it missed
// one -- and a pair of close or repeated frequencies is exactly when it
// does -- nothing about the answer says so: the shapes are orthogonal,
// the frequencies are real and ordered, and a mode is simply absent. The
// count of negative pivots of `K - sigma M` is the number of eigenvalues
// below `sigma`, by Sylvester's law of inertia, and it comes from a
// factorization rather than from the iteration. Comparing the two is the
// only check that catches a missed mode.
#ifdef __cplusplus
extern "C" {
#endif

typedef enum FemModalMethod {
    // Subspace iteration: robust, simple, and converges to the lowest
    // modes together, which makes a missed mode less likely to begin
    // with. The right default.
    FEM_MODAL_SUBSPACE_ITERATION,
    // Lanczos with full reorthogonalisation. Fewer factorized solves for
    // the same number of modes, and more sensitive to losing orthogonality
    // -- which is what the reorthogonalisation is for and what makes it
    // cost memory proportional to the number of steps.
    FEM_MODAL_LANCZOS,
} FemModalMethod;

typedef struct FemModalOptions {
    int modes;
    FemModalMethod method;
    // A LUMPED MASS MATRIX IS NOT A CRUDER CONSISTENT ONE, it errs the
    // other way. A consistent mass matrix over-estimates every frequency
    // and a lumped one under-estimates them, so the two together bracket
    // the answer -- which is worth far more than either alone and is what
    // the tests check.
    bool lumped_mass;
    // The frequencies are sought nearest this, in Hz. Zero is right for
    // the fundamental modes; a non-zero shift finds the modes near a
    // forcing frequency without computing everything below it.
    double around_frequency;
    int max_iterations;
    double tolerance;
    NumOrdering ordering;
    // Ask the factorization how many modes lie below the highest one
    // found, and report whether it agrees. Costs one extra factorization
    // and is the only thing that can catch a missed mode.
    bool sturm_check;
} FemModalOptions;

#define FEM_MODAL_OPTIONS_INIT \
    {6, FEM_MODAL_SUBSPACE_ITERATION, false, 0.0, 300, 1e-10, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, true}

// One full-length displacement vector per mode.
typedef struct FemModeShapes {
    CadVec3s *items;
    size_t len, cap;
} FemModeShapes;

// Frees every shape and the array.
void fem_mode_shapes_free(FemModeShapes *s);

// fem_modal_result_init gives a not-ok, empty result whose Sturm check
// agrees; fem_modal_result_free releases it.
typedef struct FemModalResult {
    bool ok;
    Str error;
    StrList warnings;
    // Ascending. Squared angular frequency, rad^2/s^2.
    CadDoubles eigenvalue;
    // The same, in Hz.
    CadDoubles frequency;
    // One full-length displacement vector per mode, mass-normalised so
    // that phi^T M phi = 1 -- which is what makes a modal superposition's
    // participation factors mean anything.
    FemModeShapes shape;
    // How many of the modes found are rigid-body motions, which an
    // unrestrained model has six of and a restrained one none.
    int rigid_body_modes;
    // What the Sturm count said and whether it agreed.
    int modes_below;
    bool sturm_agrees;
    int iterations;
} FemModalResult;

void fem_modal_result_init(FemModalResult *r);
void fem_modal_result_free(FemModalResult *r);

// `*out` is replaced (freeing what it held) at the start.
bool fem_solve_modal(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                     const FemModalOptions *options, FemModalResult *out);

// The mass matrix, consistent or lumped, filled into a pattern built for
// the stiffness -- which it fits, because mass couples exactly the degrees
// of freedom an element holds and so has the same structure. `*error` is
// cleared first; `*out` is replaced only on success.
bool fem_assemble_mass(const FemAnalysisModel *model, const FemSparsityPattern *pattern, bool lumped, NumCsr *out,
                       Str *error);

// How many natural frequencies lie below `frequency`, counted from the
// inertia of `K - sigma M` rather than from any iteration. `*out` is
// zeroed first; `*error` is written only on failure.
bool fem_count_modes_below(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                           double frequency, bool lumped_mass, int *out, Str *error);

// --- Linear buckling (Part I.5) -------------------------------------------

// The stress stiffness matrix at a given stress state: the second-order
// part of the strain that a displacement-based formulation drops, which
// is what makes a compressed strut softer in bending than an uncompressed
// one and eventually not stiff at all.
//
//     K_G[3a+i][3b+j] = delta_ij * integral( dN_a/dx_k * sigma_kl * dN_b/dx_l )
//
// Symmetric, and *indefinite*: compression makes it negative and tension
// positive, which is the whole physics and is also why the eigenproblem
// below is posed the way round it is.
//
// The state is a static solution's displacement, one vector per node
// (`count` of them) -- all of the solution this reads. `*error` is
// cleared first; `*out` is replaced only on success.
bool fem_assemble_stress_stiffness(const FemAnalysisModel *model, const CadVec3 *displacement, size_t count,
                                   const FemSparsityPattern *pattern, NumCsr *out, Str *error);

typedef struct FemBucklingOptions {
    int modes;
    int max_iterations;
    double tolerance;
    NumOrdering ordering;
    FemStaticOptions statics;
} FemBucklingOptions;

#define FEM_BUCKLING_OPTIONS_INIT {4, 300, 1e-10, NUM_ORDERING_APPROXIMATE_MINIMUM_DEGREE, FEM_STATIC_OPTIONS_INIT}

// fem_buckling_result_init gives a not-ok, empty result;
// fem_buckling_result_free releases it.
typedef struct FemBucklingResult {
    bool ok;
    Str error;
    StrList warnings;
    // The load factors, smallest magnitude first. The structure buckles
    // when the applied load is multiplied by this.
    //
    // A NEGATIVE FACTOR IS NOT A MISTAKE. It means the structure buckles
    // when the load is *reversed* -- a strut in tension, loaded the other
    // way -- and reporting only the positive ones would hide a design
    // whose safety depends on never reversing a load. They are returned
    // and it is the caller's business which matter.
    CadDoubles factor;
    FemModeShapes shape;
    // The static solution the stress stiffness came from, since a caller
    // almost always wants both and solving twice would be a waste and a
    // chance for them to disagree.
    FemStaticResult statics;
    int iterations;
} FemBucklingResult;

void fem_buckling_result_init(FemBucklingResult *r);
void fem_buckling_result_free(FemBucklingResult *r);

// THE SAME EIGENSOLVER, POSED THE OTHER WAY ROUND. Buckling asks for
// `(K + lambda K_G) phi = 0`, and the obvious rearrangement
// `K phi = -lambda K_G phi` has an indefinite matrix on the right, which
// a subspace iteration cannot orthogonalise against. Swapping them --
// `-K_G phi = mu K phi`, with `lambda = 1/mu` -- puts the positive
// definite matrix where the method needs it, and the largest `mu` is the
// smallest load factor, which is the one that matters.
// `*out` is replaced (freeing what it held) at the start.
bool fem_solve_buckling(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                        const FemBucklingOptions *options, FemBucklingResult *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// HEAD's structs, unchanged; each call converts to C and back.
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace fem {

enum class ModalMethod {
    SubspaceIteration,
    Lanczos,
};

struct ModalOptions {
    int modes = 6;
    ModalMethod method = ModalMethod::SubspaceIteration;
    bool lumped_mass = false;
    double around_frequency = 0.0;
    int max_iterations = 300;
    double tolerance = 1e-10;
    num::Ordering ordering = num::Ordering::ApproximateMinimumDegree;
    bool sturm_check = true;
};

struct ModalResult {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings;
    std::vector<double> eigenvalue;
    std::vector<double> frequency;
    std::vector<std::vector<cad::Vec3d>> shape;
    int rigid_body_modes = 0;
    int modes_below = 0;
    bool sturm_agrees = true;
    int iterations = 0;
};

namespace modal_detail {
inline std::vector<std::vector<cad::Vec3d>> Shapes(const FemModeShapes &s) {
    std::vector<std::vector<cad::Vec3d>> out(s.len);
    for (size_t i = 0; i < s.len; ++i) result_detail::Read(&out[i], s.items[i]);
    return out;
}
inline FemModalOptions ToC(const ModalOptions &o) {
    FemModalOptions c = FEM_MODAL_OPTIONS_INIT;
    c.modes = o.modes;
    c.method = o.method == ModalMethod::Lanczos ? FEM_MODAL_LANCZOS : FEM_MODAL_SUBSPACE_ITERATION;
    c.lumped_mass = o.lumped_mass;
    c.around_frequency = o.around_frequency;
    c.max_iterations = o.max_iterations;
    c.tolerance = o.tolerance;
    c.ordering = num::ToC(o.ordering);
    c.sturm_check = o.sturm_check;
    return c;
}
}  // namespace modal_detail

inline bool SolveModal(const AnalysisModel &model, const std::vector<MultiPointConstraint> &constraints,
                       const ModalOptions &options, ModalResult *out) {
    const study_detail::AnalysisModelC m(model);
    FemMultiPointConstraints c = assemble_detail::ToC(constraints);
    const FemModalOptions o = modal_detail::ToC(options);
    FemModalResult r;
    fem_modal_result_init(&r);
    const bool ok = fem_solve_modal(m.get(), c.items, c.len, &o, &r);
    *out = ModalResult{};
    out->ok = r.ok;
    out->error = mepc::to_std(r.error);
    out->warnings = mepc::to_std(r.warnings);
    result_detail::Read(&out->eigenvalue, r.eigenvalue);
    result_detail::Read(&out->frequency, r.frequency);
    out->shape = modal_detail::Shapes(r.shape);
    out->rigid_body_modes = r.rigid_body_modes;
    out->modes_below = r.modes_below;
    out->sturm_agrees = r.sturm_agrees;
    out->iterations = r.iterations;
    fem_modal_result_free(&r);
    fem_mpcs_free(&c);
    return ok;
}

inline bool AssembleMass(const AnalysisModel &model, const SparsityPattern &pattern, bool lumped,
                         num::SparseMatrix *out, std::string *error) {
    const study_detail::AnalysisModelC m(model);
    NumCsr c = NUM_CSR_INIT;
    model_detail::ErrorIO e(error);
    const bool ok = fem_assemble_mass(m.get(), pattern.c(), lumped, &c, e.get());
    if (ok) *out = num::SparseMatrix::Adopt(c);
    else num_csr_free(&c);
    return ok;
}

inline bool CountModesBelow(const AnalysisModel &model, const std::vector<MultiPointConstraint> &constraints,
                            double frequency, bool lumped_mass, int *out, std::string *error) {
    const study_detail::AnalysisModelC m(model);
    FemMultiPointConstraints c = assemble_detail::ToC(constraints);
    model_detail::ErrorIO e(error);
    const bool ok = fem_count_modes_below(m.get(), c.items, c.len, frequency, lumped_mass, out, e.get());
    fem_mpcs_free(&c);
    return ok;
}

inline bool AssembleStressStiffness(const AnalysisModel &model, const StaticResult &state,
                                    const SparsityPattern &pattern, num::SparseMatrix *out, std::string *error) {
    const study_detail::AnalysisModelC m(model);
    NumCsr c = NUM_CSR_INIT;
    model_detail::ErrorIO e(error);
    const bool ok = fem_assemble_stress_stiffness(m.get(), reinterpret_cast<const CadVec3 *>(state.displacement.data()),
                                                  state.displacement.size(), pattern.c(), &c, e.get());
    if (ok) *out = num::SparseMatrix::Adopt(c);
    else num_csr_free(&c);
    return ok;
}

struct BucklingOptions {
    int modes = 4;
    int max_iterations = 300;
    double tolerance = 1e-10;
    num::Ordering ordering = num::Ordering::ApproximateMinimumDegree;
    StaticOptions statics;
};

struct BucklingResult {
    bool ok = false;
    std::string error;
    std::vector<std::string> warnings;
    std::vector<double> factor;
    std::vector<std::vector<cad::Vec3d>> shape;
    StaticResult statics;
    int iterations = 0;
};

inline bool SolveBuckling(const AnalysisModel &model, const std::vector<MultiPointConstraint> &constraints,
                          const BucklingOptions &options, BucklingResult *out) {
    const study_detail::AnalysisModelC m(model);
    FemMultiPointConstraints c = assemble_detail::ToC(constraints);
    std::vector<NumVecView> views;
    FemBucklingOptions o = FEM_BUCKLING_OPTIONS_INIT;
    o.modes = options.modes;
    o.max_iterations = options.max_iterations;
    o.tolerance = options.tolerance;
    o.ordering = num::ToC(options.ordering);
    o.statics = static_detail::ToC(options.statics, &views);
    FemBucklingResult r;
    fem_buckling_result_init(&r);
    const bool ok = fem_solve_buckling(m.get(), c.items, c.len, &o, &r);
    *out = BucklingResult{};
    out->ok = r.ok;
    out->error = mepc::to_std(r.error);
    out->warnings = mepc::to_std(r.warnings);
    result_detail::Read(&out->factor, r.factor);
    out->shape = modal_detail::Shapes(r.shape);
    static_detail::FromC(r.statics, &out->statics);
    out->iterations = r.iterations;
    fem_buckling_result_free(&r);
    fem_mpcs_free(&c);
    return ok;
}

}  // namespace fem
#endif

#endif
