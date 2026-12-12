#ifndef MEP_FEM_SOLVE_H
#define MEP_FEM_SOLVE_H

#include "cad_math.h"
#include "cad_nurbs.h"
#include "fem_model.h"
#include "num_sparse.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Linear static finite-element analysis (plans/CAD_FEM_PLAN.md Part 0.6,
// and the seed of Parts H.1, H.3 and H.6).
//
// What this is: isotropic linear elasticity, small strain, small
// displacement, Hex8 elements, solved directly. It is the narrowest
// useful solver there is, and deliberately so -- Part 0.6 exists to prove
// the whole pipeline from geometry to a coloured picture works end to
// end, on a problem whose answer is known independently, before any of
// the harder physics is built on top of it.
//
// What it is not, and what each omission costs, so nobody discovers these
// by being surprised by a result:
//   * No large deformation, no plasticity, no contact (Part I.6-I.8).
//     Results scale linearly with load, which is exactly wrong once a
//     structure yields or parts touch.
//   * Hex8 only. Tet4/Tet10 and the second-order elements that make
//     curved boundaries worth having arrive with the mesher (Part G.5).
//   * Loads are nodal forces only. Pressure on a face, gravity and
//     thermal expansion are all Part H.2's consistent load vectors.
#ifdef __cplusplus
extern "C" {
#endif

// Where a stress tensor was evaluated. Gauss-point values are what the
// element actually computes; nodal values are extrapolated and averaged
// from them, which is what a contour plot needs and also what makes the
// averaging error visible (see StressField's own note).
typedef struct FemStressTensor {
    // Voigt order throughout: xx, yy, zz, xy, yz, zx.
    double s[6];
} FemStressTensor;

double fem_stress_von_mises(const FemStressTensor *t);
// The three principal stresses, sorted descending. Needed by the
// failure criteria in Part J.1 and useful on its own for reading a
// result: a von Mises plot cannot distinguish tension from
// compression, and plenty of materials care a great deal.
void fem_stress_principal(const FemStressTensor *t, double *out_sorted_three);

typedef struct FemStressTensors {
    FemStressTensor *items;
    size_t len, cap;
} FemStressTensors;

// fem_result_init gives a not-ok, empty result; fem_result_free releases it.
typedef struct FemResult {
    bool ok;
    Str error;

    // One displacement vector per node, in model node order.
    CadVec3s displacements;
    // Stress at each node, averaged across every element touching it.
    FemStressTensors nodal_stress;
    // Stress at each element's centroid -- unaveraged, so a large
    // disagreement between this and the averaged nodal values at the same
    // place is a direct measure of discretization error rather than
    // noise. Part J.5's error estimator is built on exactly that gap.
    FemStressTensors element_stress;
    // Reaction force at every constrained degree of freedom, summed per
    // node. Their total must balance the applied load, which is the
    // cheapest global check there is that the solve was right, and is
    // asserted by fem_solve itself.
    CadVec3s reactions;

    // Summary values, cheap to report and the first thing anyone looks at.
    double max_displacement_magnitude;
    int max_displacement_node;  // -1 when none
    double max_von_mises;
    int max_von_mises_node;  // -1 when none
    // Residual of the equilibrium check described above, relative to the
    // applied load magnitude. Should be at round-off.
    double equilibrium_residual;
    int solver_iterations;  // 0 for the direct solver
    Str solver_used;
} FemResult;

void fem_result_init(FemResult *r);
void fem_result_free(FemResult *r);

typedef enum FemSolverKind {
    // Sparse LDL^T. The right default at this scale: one factorization
    // answers any number of load cases.
    FEM_SOLVER_DIRECT,
    // Preconditioned conjugate gradients, for when the factorization
    // stops fitting in memory.
    FEM_SOLVER_ITERATIVE,
} FemSolverKind;

// Called with a 0..1 fraction and a stage name. The mep-fem process
// streams these back as JSON-RPC notifications so a long solve shows
// progress rather than appearing hung.
typedef void (*FemProgressFn)(double fraction, StrView stage, void *ctx);

typedef struct FemSolveOptions {
    FemSolverKind solver;
    NumOrdering ordering;
    double iterative_tolerance;
    int iterative_max_iterations;
    FemProgressFn progress;  // may be NULL
    void *progress_ctx;
} FemSolveOptions;

#define FEM_SOLVE_OPTIONS_INIT {FEM_SOLVER_DIRECT, NUM_ORDERING_MINIMUM_DEGREE, 1e-10, 5000, NULL, NULL}

// The isotropic 3D constitutive matrix (6x6, Voigt order), exposed
// because the element routine, the stress recovery and the tests all need
// exactly the same one and a second copy would be a second thing to get
// wrong.
void fem_constitutive_matrix(const FemMaterial *material, double out[6][6]);

// One Hex8 element's 24x24 stiffness matrix, integrated with 2x2x2 Gauss
// quadrature.
//
// Full integration, not reduced. That choice has a known cost: a
// fully-integrated trilinear hexahedron exhibits shear locking, meaning
// it is artificially stiff in bending, badly so when the element is thin
// in the bending direction. The honest fix is B-bar or selective reduced
// integration (Part H.1 lists it), and it is not here yet -- so the
// cantilever check in the tests converges toward beam theory from below
// and needs several elements through the thickness to get close. Reduced
// integration alone would trade locking for hourglassing, which is worse
// because it is not conservative.
void fem_hex8_stiffness(const FemModel *model, const FemElement *element, double out[24][24]);

// Assembles the global stiffness matrix. Exposed separately from Solve
// because modal analysis, buckling and every nonlinear iteration in Part
// I reuse exactly this, and because a test can check its symmetry and
// rank without solving anything.
// `*out` is replaced (freeing what it held).
void fem_assemble_stiffness(const FemModel *model, NumCsr *out);

// `*out` is replaced (freeing what it held). `options` may be NULL for the
// defaults.
void fem_solve(const FemModel *model, const FemSolveOptions *options, FemResult *out);

// JSON encoding of a result, the other half of the mep-fem wire format.
// Appends to `out`.
void fem_result_to_json(const FemResult *result, Str *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace fem {

struct StressTensor {
    double s[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};

    double VonMises() const { return fem_stress_von_mises(reinterpret_cast<const FemStressTensor *>(this)); }
    void Principal(double *out_sorted_three) const {
        fem_stress_principal(reinterpret_cast<const FemStressTensor *>(this), out_sorted_three);
    }
};
static_assert(sizeof(StressTensor) == sizeof(FemStressTensor), "fem::StressTensor must match FemStressTensor");

struct Result {
    bool ok = false;
    std::string error;
    std::vector<cad::Vec3d> displacements;
    std::vector<StressTensor> nodal_stress;
    std::vector<StressTensor> element_stress;
    std::vector<cad::Vec3d> reactions;
    double max_displacement_magnitude = 0.0;
    int max_displacement_node = -1;
    double max_von_mises = 0.0;
    int max_von_mises_node = -1;
    double equilibrium_residual = 0.0;
    int solver_iterations = 0;  // 0 for the direct solver
    std::string solver_used;
};

enum class SolverKind {
    Direct,
    Iterative,
};

struct SolveOptions {
    SolverKind solver = SolverKind::Direct;
    num::Ordering ordering = num::Ordering::MinimumDegree;
    double iterative_tolerance = 1e-10;
    int iterative_max_iterations = 5000;
    std::function<void(double, const std::string &)> progress;
};

namespace solve_detail {
inline std::vector<cad::Vec3d> Vecs(const CadVec3s &v) {
    std::vector<cad::Vec3d> out(v.len);
    for (size_t i = 0; i < v.len; ++i) out[i] = cad::FromC(v.items[i]);
    return out;
}
inline std::vector<StressTensor> Tensors(const FemStressTensors &v) {
    std::vector<StressTensor> out(v.len);
    for (size_t i = 0; i < v.len; ++i)
        for (int k = 0; k < 6; ++k) out[i].s[k] = v.items[i].s[k];
    return out;
}
inline CadVec3s View(const std::vector<cad::Vec3d> &v) {
    return CadVec3s{reinterpret_cast<CadVec3 *>(const_cast<cad::Vec3d *>(v.data())), v.size(), 0};
}
inline FemStressTensors View(const std::vector<StressTensor> &v) {
    return FemStressTensors{reinterpret_cast<FemStressTensor *>(const_cast<StressTensor *>(v.data())), v.size(), 0};
}
// Moves a C result into a Result, freeing the C one.
inline Result Take(FemResult &r) {
    Result out;
    out.ok = r.ok;
    out.error = mepc::to_std(r.error);
    out.displacements = Vecs(r.displacements);
    out.nodal_stress = Tensors(r.nodal_stress);
    out.element_stress = Tensors(r.element_stress);
    out.reactions = Vecs(r.reactions);
    out.max_displacement_magnitude = r.max_displacement_magnitude;
    out.max_displacement_node = r.max_displacement_node;
    out.max_von_mises = r.max_von_mises;
    out.max_von_mises_node = r.max_von_mises_node;
    out.equilibrium_residual = r.equilibrium_residual;
    out.solver_iterations = r.solver_iterations;
    out.solver_used = mepc::to_std(r.solver_used);
    fem_result_free(&r);
    return out;
}
// A read-only C view of a Result, valid while this and the result live.
struct ResultView {
    FemResult c;
    explicit ResultView(const Result &r) {
        c.ok = r.ok;
        c.error = str_from(mepc::sv(r.error));
        c.displacements = View(r.displacements);
        c.nodal_stress = View(r.nodal_stress);
        c.element_stress = View(r.element_stress);
        c.reactions = View(r.reactions);
        c.max_displacement_magnitude = r.max_displacement_magnitude;
        c.max_displacement_node = r.max_displacement_node;
        c.max_von_mises = r.max_von_mises;
        c.max_von_mises_node = r.max_von_mises_node;
        c.equilibrium_residual = r.equilibrium_residual;
        c.solver_iterations = r.solver_iterations;
        c.solver_used = str_from(mepc::sv(r.solver_used));
    }
    ~ResultView() {
        str_free(&c.error);
        str_free(&c.solver_used);
    }
    ResultView(const ResultView &) = delete;
    ResultView &operator=(const ResultView &) = delete;
    const FemResult *get() const { return &c; }
};
inline void Progress(double fraction, StrView stage, void *ctx) {
    (*static_cast<const std::function<void(double, const std::string &)> *>(ctx))(fraction, mepc::to_std(stage));
}
}  // namespace solve_detail

inline void ConstitutiveMatrix(const Material &material, double out[6][6]) {
    FemMaterial m = model_detail::ToC(material);
    fem_constitutive_matrix(&m, out);
    fem_material_free(&m);
}

inline void Hex8Stiffness(const Model &model, const Element &element, double out[24][24]) {
    const model_detail::ModelView v(model);
    fem_hex8_stiffness(v.get(), reinterpret_cast<const FemElement *>(&element), out);
}

inline num::SparseMatrix AssembleStiffness(const Model &model) {
    const model_detail::ModelView v(model);
    NumCsr c = NUM_CSR_INIT;
    fem_assemble_stiffness(v.get(), &c);
    return num::SparseMatrix::Adopt(c);
}

inline Result Solve(const Model &model, const SolveOptions &options = {}) {
    const model_detail::ModelView v(model);
    FemSolveOptions o = FEM_SOLVE_OPTIONS_INIT;
    o.solver = options.solver == SolverKind::Iterative ? FEM_SOLVER_ITERATIVE : FEM_SOLVER_DIRECT;
    o.ordering = num::ToC(options.ordering);
    o.iterative_tolerance = options.iterative_tolerance;
    o.iterative_max_iterations = options.iterative_max_iterations;
    if (options.progress) {
        o.progress = solve_detail::Progress;
        o.progress_ctx = const_cast<std::function<void(double, const std::string &)> *>(&options.progress);
    }
    FemResult r;
    fem_result_init(&r);
    fem_solve(v.get(), &o, &r);
    return solve_detail::Take(r);
}

inline std::string ResultToJson(const Result &result) {
    const solve_detail::ResultView v(result);
    Str out = STR_INIT;
    fem_result_to_json(v.get(), &out);
    return mepc::take_std(out);
}

}  // namespace fem
#endif

#endif
