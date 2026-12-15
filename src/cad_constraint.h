#ifndef MEP_CAD_CONSTRAINT_H
#define MEP_CAD_CONSTRAINT_H

#include "cad_math.h"
#include "cad_sketch.h"

#include <stdbool.h>

#include "base/str.h"

// The sketch constraint solver and its diagnosis (plans/CAD_FEM_PLAN.md
// Parts D.2 and D.3).
//
// A sketch is a nonlinear least-squares problem: every constraint
// contributes residuals that are zero when it is satisfied, and the
// solver looks for parameter values making all of them zero at once.
// Levenberg-Marquardt is the driver rather than Gauss-Newton because an
// under-constrained sketch -- one with more parameters than independent
// equations -- is the normal state of a sketch being drawn, not an error,
// and LM's damped normal equations are solvable in that case while
// Gauss-Newton's are not.
//
// DERIVATIVES ARE EXACT, AND COME FROM THE RESIDUAL ITSELF. Each
// constraint is written once, in terms of a dual number carrying its own
// partial derivatives, so the Jacobian is the chain rule applied by the
// arithmetic rather than a second hand-derived formula that has to be
// kept in step with the first. That is not a finite difference: the
// values are exact to the last bit, and they cannot drift out of
// agreement with the residual because there is only one piece of code.
// The test still checks them against central differences, which now tests
// something real -- that the residual means what the constraint says, and
// that each partial lands in the right column.
//
// WHAT THE DIAGNOSIS IS FOR. "Too many constraints" is two completely
// different situations and a tool that conflates them is miserable to
// use. Three sides of a rectangle told to be equal and a diagonal told to
// be a length consistent with them is *redundant*: the equations depend
// on each other but agree, and the sketch solves. The same sketch with a
// diagonal of the wrong length is *conflicting*: the equations depend on
// each other and disagree, and nothing satisfies them. Both look like
// rank deficiency in the Jacobian. What tells them apart is whether the
// dependency is also present in the residual -- see CadSketchStatus below.

#ifdef __cplusplus
namespace cad {
enum class SketchStatus {
    Solved,
    UnderConstrained,
    Redundant,
    Conflicting,
    NotConverged,
};
}  // namespace cad

namespace cad_cxx {
// A C CadMatN of row vectors, read like HEAD's
// std::vector<std::vector<double>> (size/empty/[r][c], rows iterate as
// double spans). Read-only for C++: the solver fills it.
struct MatRowsField {
    size_t rows, cols;
    double *a;

    struct Row {
        const double *p;
        size_t n;
        size_t size() const { return n; }
        bool empty() const { return n == 0; }
        const double &operator[](size_t i) const { return p[i]; }
        const double *begin() const { return p; }
        const double *end() const { return p + n; }
        operator std::vector<double>() const { return std::vector<double>(p, p + n); }
    };
    struct iterator {
        const MatRowsField *m;
        size_t r;
        Row operator*() const { return (*m)[r]; }
        iterator &operator++() {
            ++r;
            return *this;
        }
        bool operator==(const iterator &o) const { return r == o.r; }
        bool operator!=(const iterator &o) const { return r != o.r; }
    };
    MatRowsField() = default;
    MatRowsField(const MatRowsField &) = delete;
    MatRowsField &operator=(const MatRowsField &) = delete;
    size_t size() const { return rows; }
    bool empty() const { return rows == 0; }
    Row operator[](size_t r) const { return Row{a + r * cols, cols}; }
    iterator begin() const { return iterator{this, 0}; }
    iterator end() const { return iterator{this, rows}; }
};
}  // namespace cad_cxx
#define CAD_CONSTRAINT_FIELD(cxx, c) cxx
#else
#define CAD_CONSTRAINT_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Which point and coordinate a parameter belongs to, for turning a free
// direction back into motion a user can see.
typedef struct CadSketchParamOwner {
    CadSketchId point;
    CadSketchId entity;
    int component;  // 0 = x or first scalar, 1 = y, ...
} CadSketchParamOwner;

// Where each of a sketch's parameters lives in the solver's vector.
//
// A fixed point contributes nothing, which is how anchoring works: the
// parameter simply does not exist, rather than existing and being held by
// a constraint. That matters for the degree-of-freedom count, which would
// otherwise have to know to subtract the anchors back out again.
typedef struct CadSketchParameters {
    int count;
    // Each free point's id and its first slot (x; y is the next one).
    CadInts point_ids;
    CadInts point_slots;
    // Entity, scalar index, slot. Listed one by one rather than as a
    // base offset because a fixed scalar takes no slot, so an entity's
    // scalars need not be contiguous in the parameter vector.
    CadInts scalar_entities;
    CadInts scalar_indices;
    CadInts scalar_slots;
    struct {
        CadSketchParamOwner *items;
        size_t len, cap;
    } owners;
} CadSketchParameters;

/** @brief Lays out `sketch`'s free parameters into `p` (initialised here). */
void cad_sketch_parameters_build(CadSketchParameters *p, const CadSketch *sketch);
void cad_sketch_parameters_free(CadSketchParameters *p);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void cad_sketch_parameters_copy(CadSketchParameters *dst, const CadSketchParameters *src);
// -1 when the point is fixed or unknown.
int cad_sketch_parameters_point_x(const CadSketchParameters *p, CadSketchId point);
int cad_sketch_parameters_point_y(const CadSketchParameters *p, CadSketchId point);
// -1 when the entity has no such scalar.
int cad_sketch_parameters_scalar(const CadSketchParameters *p, CadSketchId entity, int index);
/** @brief The parameter values, `count` long, into `out` (replacing its contents). */
void cad_sketch_parameters_gather(const CadSketchParameters *p, const CadSketch *sketch, CadDoubles *out);
/** @brief Writes `values` back; does nothing unless `n` is `count`. */
void cad_sketch_parameters_scatter(const CadSketchParameters *p, const double *values, size_t n, CadSketch *sketch);

typedef enum CadSketchStatus {
    // Every constraint satisfied, and no freedom left: the sketch is
    // fully constrained, which is the state a finished sketch should be in.
    CAD_SKETCH_SOLVED,
    // Every constraint satisfied, but the sketch can still move. Not an
    // error -- most sketches are here most of the time.
    CAD_SKETCH_UNDER_CONSTRAINED,
    // The constraints depend on one another but agree. The sketch solves;
    // the extra constraints simply say nothing new.
    CAD_SKETCH_REDUNDANT,
    // The constraints depend on one another and disagree. Nothing
    // satisfies them, and `conflicting` names the ones involved.
    CAD_SKETCH_CONFLICTING,
    // The solver ran out of iterations without the residual coming down,
    // and without a rank deficiency to explain why.
    CAD_SKETCH_NOT_CONVERGED,
} CadSketchStatus;

typedef struct CadConstraintSolveOptions {
    int max_iterations;
    // Residual norm below which the sketch counts as satisfied. In the
    // sketch's own length units, so a sketch drawn in metres and one in
    // millimetres are not held to the same absolute standard -- the
    // solver scales this by the sketch's extent.
    double tolerance;
    // Solve each independent group of constraints as its own problem.
    // A 400-entity sketch is almost never one coupled system, and solving
    // it as one means factorising a dense block that is mostly zeros.
    bool decompose;
    // Relative singular-value cutoff for the rank, and so for the
    // redundant-versus-independent decision.
    double rank_tolerance;
} CadConstraintSolveOptions;

#define CAD_CONSTRAINT_SOLVE_OPTIONS_INIT {200, 1e-9, true, 1e-9}

// C++ (cad::SketchDiagnosis) sees the same struct: HEAD's SketchStatus,
// free_directions read as rows, ListField id lists and a StrField message,
// with value semantics through cad_sketch_diagnosis_init/_copy/_free.
typedef struct CadSketchDiagnosis {
    CAD_CONSTRAINT_FIELD(cad::SketchStatus, CadSketchStatus) status;
    int parameters;
    int residuals;
    int rank;
    // parameters - rank: how many independent ways the sketch can still
    // move. Zero means fully constrained.
    int degrees_of_freedom;
    double residual_norm;
    int iterations;
    int clusters;
    // An orthonormal basis for those ways, one per row, each `parameters`
    // long. These are the drag handles: moving along one changes nothing
    // that any constraint can see.
    CAD_CONSTRAINT_FIELD(cad_cxx::MatRowsField, CadMatN) free_directions;
    // Constraints implicated in a dependency that agrees, and in one that
    // does not. Never both non-empty for the same dependency.
    CAD_CONSTRAINT_FIELD(mep_cxx::ListField<int>, CadInts) redundant;
    CAD_CONSTRAINT_FIELD(mep_cxx::ListField<int>, CadInts) conflicting;
    CAD_CONSTRAINT_FIELD(mep_cxx::StrField, Str) message;
#ifdef __cplusplus
    CAD_VALUE_MEMBERS(CadSketchDiagnosis)
#endif
} CadSketchDiagnosis;

/** @brief NotConverged, everything zero or empty. */
void cad_sketch_diagnosis_init(CadSketchDiagnosis *d);
void cad_sketch_diagnosis_free(CadSketchDiagnosis *d);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_sketch_diagnosis_copy(CadSketchDiagnosis *dst, const CadSketchDiagnosis *src);

// The residuals and Jacobian at the sketch's current geometry.
// `residual_owner` names, for each row, the constraint that produced it.
// Exposed because the diagnosis, the solver and the tests all need it,
// and because a UI that wants to show a constraint's current error should
// read the same numbers the solver does rather than recompute them. Any
// output may be NULL; each one given is replaced, and only on success.
bool cad_evaluate_constraints(const CadSketch *sketch, const CadSketchParameters *parameters, CadDoubles *residuals,
                              CadMatN *jacobian, CadInts *residual_owner, Str *error);

// How many residuals a constraint contributes, and whether it is
// supported at all in the sketch's current configuration.
int cad_constraint_residual_count(const CadSketch *sketch, const CadSketchConstraint *constraint);

// Solves, updating the sketch's geometry in place, and fills in the
// diagnosis (which is reset first). Returns false only when the sketch
// cannot be evaluated at all (a constraint naming a missing entity); a
// conflicting sketch returns true with the conflict reported, because
// that is an answer rather than a failure.
bool cad_solve_sketch(CadSketch *sketch, CadSketchDiagnosis *diagnosis, const CadConstraintSolveOptions *options);

// The same analysis without moving anything.
bool cad_diagnose_sketch(const CadSketch *sketch, CadSketchDiagnosis *diagnosis,
                         const CadConstraintSolveOptions *options);

// Drag `point` toward `target`, satisfying the constraints. Implemented
// as an ordinary solve with the dragged point temporarily pinned, warm
// started from where the sketch already is -- which is what makes it fast
// enough to run per mouse-move frame, and what makes it follow the
// pointer rather than jumping to some other solution of the same system.
bool cad_drag_point(CadSketch *sketch, CadSketchId point, CadVec2 target, CadSketchDiagnosis *diagnosis,
                    const CadConstraintSolveOptions *options);

// Rewrites every reference (non-driving) dimension from the geometry, so
// that it measures what the sketch actually is. Called at the end of a
// solve; exposed for a caller that changed geometry another way.
void cad_update_reference_dimensions(CadSketch *sketch);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The solver works on the C sketch every Sketch holds (Sketch::c()).
// SketchParameters wraps the C layout; SketchDiagnosis is the C struct.
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

CAD_VALUE_DEFS(CadSketchDiagnosis, cad_sketch_diagnosis)
static_assert(sizeof(cad::SketchStatus) == sizeof(CadSketchStatus), "SketchStatus must match");
static_assert(sizeof(cad_cxx::MatRowsField) == sizeof(CadMatN), "MatRowsField must match CadMatN");

namespace cad {

class SketchParameters {
public:
    explicit SketchParameters(const Sketch &sketch) { cad_sketch_parameters_build(&c_, sketch.c()); }
    SketchParameters(const SketchParameters &o) { cad_sketch_parameters_copy(&c_, &o.c_); }
    SketchParameters &operator=(const SketchParameters &o) {
        if (this != &o) {
            CadSketchParameters copy;
            cad_sketch_parameters_copy(&copy, &o.c_);
            cad_sketch_parameters_free(&c_);
            c_ = copy;
        }
        return *this;
    }
    ~SketchParameters() { cad_sketch_parameters_free(&c_); }

    int Count() const { return c_.count; }
    int PointX(SketchId point) const { return cad_sketch_parameters_point_x(&c_, point); }
    int PointY(SketchId point) const { return cad_sketch_parameters_point_y(&c_, point); }
    int Scalar(SketchId entity, int index) const { return cad_sketch_parameters_scalar(&c_, entity, index); }

    void Gather(const Sketch &sketch, std::vector<double> *out) const {
        CadDoubles d = CAD_DOUBLES_INIT;
        cad_sketch_parameters_gather(&c_, sketch.c(), &d);
        out->assign(d.items, d.items + d.len);
        std::free(d.items);
    }
    void Scatter(const std::vector<double> &values, Sketch *sketch) const {
        cad_sketch_parameters_scatter(&c_, values.data(), values.size(), sketch->c());
    }

    using Owner = ::CadSketchParamOwner;
    const Owner &OwnerOf(int parameter) const { return c_.owners.items[static_cast<std::size_t>(parameter)]; }

    const CadSketchParameters *c() const { return &c_; }

private:
    CadSketchParameters c_;
};

struct ConstraintSolveOptions {
    int max_iterations = 200;
    double tolerance = 1e-9;
    bool decompose = true;
    double rank_tolerance = 1e-9;
};

using SketchDiagnosis = ::CadSketchDiagnosis;

namespace constraint_detail {
inline CadConstraintSolveOptions ToC(const ConstraintSolveOptions &o) {
    return CadConstraintSolveOptions{o.max_iterations, o.tolerance, o.decompose, o.rank_tolerance};
}
}  // namespace constraint_detail

inline bool EvaluateConstraints(const Sketch &sketch, const SketchParameters &parameters,
                                std::vector<double> *residuals, MatrixNd *jacobian,
                                std::vector<SketchId> *residual_owner, std::string *error) {
    CadDoubles r = CAD_DOUBLES_INIT;
    CadMatN j = CAD_MATN_INIT;
    CadInts owners = {nullptr, 0, 0};
    Str e = STR_INIT;
    const bool ok = cad_evaluate_constraints(sketch.c(), parameters.c(), residuals != nullptr ? &r : nullptr,
                                             jacobian != nullptr ? &j : nullptr,
                                             residual_owner != nullptr ? &owners : nullptr, &e);
    if (error != nullptr) *error = mepc::to_std(e);
    if (ok) {
        if (residuals != nullptr) residuals->assign(r.items, r.items + r.len);
        if (jacobian != nullptr) *jacobian = MatrixNd::Adopt(j);
        if (residual_owner != nullptr) residual_owner->assign(owners.items, owners.items + owners.len);
    }
    std::free(r.items);
    cad_matn_free(&j);
    std::free(owners.items);
    str_free(&e);
    return ok;
}

inline int ResidualCount(const Sketch &sketch, const SketchConstraint &constraint) {
    return cad_constraint_residual_count(sketch.c(), &constraint);
}

inline bool SolveSketch(Sketch *sketch, SketchDiagnosis *diagnosis, const ConstraintSolveOptions &options = {}) {
    const CadConstraintSolveOptions o = constraint_detail::ToC(options);
    return cad_solve_sketch(sketch->c(), diagnosis, &o);
}

inline bool DiagnoseSketch(const Sketch &sketch, SketchDiagnosis *diagnosis,
                           const ConstraintSolveOptions &options = {}) {
    const CadConstraintSolveOptions o = constraint_detail::ToC(options);
    return cad_diagnose_sketch(sketch.c(), diagnosis, &o);
}

inline bool DragPoint(Sketch *sketch, SketchId point, const Vec2d &target, SketchDiagnosis *diagnosis,
                      const ConstraintSolveOptions &options = {}) {
    const CadConstraintSolveOptions o = constraint_detail::ToC(options);
    return cad_drag_point(sketch->c(), point, ToC(target), diagnosis, &o);
}

inline void UpdateReferenceDimensions(Sketch *sketch) { cad_update_reference_dimensions(sketch->c()); }

}  // namespace cad
#endif

#endif
