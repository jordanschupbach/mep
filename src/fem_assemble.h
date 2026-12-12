#ifndef MEP_FEM_ASSEMBLE_H
#define MEP_FEM_ASSEMBLE_H

#include "fem_study.h"
#include "num_sparse.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Assembly (plans/CAD_FEM_PLAN.md Part H.3).
//
// SYMBOLIC FIRST, THEN NUMERIC, AND THE SPLIT IS THE POINT. Where every
// non-zero of the global matrix lies follows from the connectivity alone:
// two degrees of freedom share an entry exactly when some element holds
// them both. That structure does not change when a material changes, when
// a load case changes, or between the iterations of a nonlinear solve --
// only the numbers in it do. Working it out once and filling it
// repeatedly is the difference between a nonlinear solve that rebuilds
// its matrix from a list of triplets every iteration, sorting and merging
// millions of them each time, and one that writes straight into a
// structure it already has.
//
// It is also what makes the fill checkable. A pattern built from
// connectivity and a matrix built from element stiffnesses are two
// independent derivations of the same set of positions, and the test
// compares them.
//
// CONSTRAINTS, AND WHY THERE ARE THREE WAYS. A single-point constraint --
// this node, this direction, this value -- is eliminated: the row and
// column leave the system and their effect moves to the right-hand side.
// That is exact, it makes the system smaller, and it cannot be done for a
// constraint that couples several degrees of freedom. Those need either a
// Lagrange multiplier, which is exact and makes the matrix indefinite and
// larger, or a penalty, which keeps it positive definite and the same
// size and is approximate by however large the penalty is not. Both are
// here because neither is right in every case, and the test holds them to
// each other.
#ifdef __cplusplus
extern "C" {
#endif

// One term of a linear constraint: a coefficient on one node's one
// direction.
typedef struct FemConstraintTerm {
    int node;
    int axis;
    double coefficient;  // 1 by default
} FemConstraintTerm;

typedef struct FemConstraintTerms {
    FemConstraintTerm *items;
    size_t len, cap;
} FemConstraintTerms;

// sum(coefficient * displacement) = value.
//
// Tying two nodes together is `u_a - u_b = 0`; a symmetry plane is one
// term; a rigid link is three rows per dependent node. fem_mpc_init gives
// "constraint" with no terms; fem_mpc_free releases it.
typedef struct FemMultiPointConstraint {
    Str label;
    FemConstraintTerms terms;
    double value;
} FemMultiPointConstraint;

void fem_mpc_init(FemMultiPointConstraint *c);
void fem_mpc_free(FemMultiPointConstraint *c);

typedef struct FemMultiPointConstraints {
    FemMultiPointConstraint *items;
    size_t len, cap;
} FemMultiPointConstraints;

// Frees every constraint and the array.
void fem_mpcs_free(FemMultiPointConstraints *c);

// Dependent nodes that move as a rigid body with a controlling node --
// what a bolt, a bearing or a load spread over a face is modelled as.
//
// The rotation is taken about the controlling node and enters through the
// dependent node's offset from it, which is why this needs the model's
// coordinates and is not a purely topological statement.
typedef struct FemRigidLink {
    Str label;
    int controlling;  // -1 for none
    FemInts dependent;
} FemRigidLink;

// The link's rows. Six degrees of freedom of motion are represented by
// the controlling node's three translations plus three rotation degrees
// of freedom appended to the model -- which a displacement-only solver
// does not have, so this writes the *translation-only* form: every
// dependent node moves with the controlling node exactly. That is a rigid
// link without rotation, which is what a short connection is, and it is
// said here rather than implied. Appends to `out`.
bool fem_expand_rigid_link(const FemAnalysisModel *model, const FemRigidLink *link, FemMultiPointConstraints *out,
                           Str *error);

// Where the non-zeros are, worked out from connectivity alone. Zeroed is
// empty; fem_sparsity_pattern_free releases it.
typedef struct FemSparsityPattern {
    int dofs;
    NumInts row_start;
    NumInts col_index;
} FemSparsityPattern;

void fem_sparsity_pattern_free(FemSparsityPattern *p);
// Rebuilds the pattern; `*error` is written only on failure.
bool fem_sparsity_pattern_build(FemSparsityPattern *p, const FemAnalysisModel *model, Str *error);
int fem_sparsity_pattern_non_zeros(const FemSparsityPattern *p);
// Where (row, col) lives in a value array laid out to this pattern,
// or -1 if the pattern has no such entry -- which for an assembly
// means the connectivity and the element matrices disagree, and is
// worth an error rather than a silent drop.
int fem_sparsity_pattern_find(const FemSparsityPattern *p, int row, int col);

// Fills the pattern with the assembled stiffness. `*error` is cleared
// first; `*out` is replaced (freeing what it held) only on success.
bool fem_assemble_stiffness_pattern(const FemAnalysisModel *model, const FemSparsityPattern *pattern, NumCsr *out,
                                    Str *error);

// The nodal load vector, one entry per degree of freedom, replacing
// `out`'s contents.
void fem_assemble_loads(const FemAnalysisModel *model, CadDoubles *out);

typedef enum FemMpcMethod {
    // Exact. Adds one unknown per constraint and makes the matrix
    // symmetric indefinite, which a plain Cholesky cannot factor and an
    // LDL^T can.
    FEM_MPC_LAGRANGE,
    // Approximate, by however large the penalty is not; keeps the matrix
    // positive definite and its original size. Too small a penalty leaves
    // the constraint loose, too large destroys the conditioning, and the
    // scale below is relative to the largest diagonal so that the choice
    // does not depend on the units the model is in.
    FEM_MPC_PENALTY,
} FemMpcMethod;

typedef struct FemAssemblyOptions {
    FemMpcMethod mpc;
    double penalty_scale;
} FemAssemblyOptions;

#define FEM_ASSEMBLY_OPTIONS_INIT {FEM_MPC_LAGRANGE, 1e8}

typedef struct FemBools {
    bool *items;
    size_t len, cap;
} FemBools;

// A system ready to solve, with single-point constraints eliminated and
// multi-point ones applied. Zeroed is empty; fem_system_free releases it.
typedef struct FemSystem {
    NumCsr matrix;
    CadDoubles rhs;
    // The global degree of freedom each row stands for; -1 for a Lagrange
    // multiplier, which stands for a constraint rather than a motion.
    FemInts dof_of_row;
    // Per global degree of freedom.
    FemBools fixed;
    CadDoubles prescribed;
    int multipliers;
} FemSystem;

void fem_system_free(FemSystem *s);
int fem_system_size(const FemSystem *s);
// Puts a solution of the reduced system back into a full
// displacement vector, prescribed values included. Replaces `full`.
void fem_system_expand(const FemSystem *s, const double *reduced, size_t reduced_len, CadDoubles *full);

// `*out` is replaced (freeing what it held) at the start.
bool fem_build_system(const FemAnalysisModel *model, const FemMultiPointConstraint *constraints, size_t count,
                      const FemAssemblyOptions *options, FemSystem *out, Str *error);

// The reaction at every constrained degree of freedom, from a full
// displacement solution: K*u - f, which is zero where nothing holds the
// model and is the reaction where something does. Replaces `out`'s
// contents on success.
//
// Exposed because the sum of the reactions balancing the applied load is
// the cheapest global check there is that a solve was right, and it is
// worth making without a solver wrapped round it.
bool fem_reactions(const FemAnalysisModel *model, const FemSparsityPattern *pattern, const double *displacement,
                   size_t count, CadVec3s *out, Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace fem {

struct ConstraintTerm {
    int node = 0;
    int axis = 0;
    double coefficient = 1.0;
};
static_assert(sizeof(ConstraintTerm) == sizeof(FemConstraintTerm), "fem::ConstraintTerm must match");

struct MultiPointConstraint {
    std::string label = "constraint";
    std::vector<ConstraintTerm> terms;
    double value = 0.0;
};

struct RigidLink {
    std::string label = "rigid link";
    int controlling = -1;
    std::vector<int> dependent;
};

namespace assemble_detail {
// Owned C copies of the constraints (fem_mpcs_free).
inline FemMultiPointConstraints ToC(const std::vector<MultiPointConstraint> &v) {
    FemMultiPointConstraints c;
    c.items = static_cast<FemMultiPointConstraint *>(std::malloc((v.size() + 1) * sizeof(FemMultiPointConstraint)));
    c.len = v.size();
    c.cap = v.size() + 1;
    for (size_t i = 0; i < v.size(); ++i) {
        c.items[i].label = str_from(mepc::sv(v[i].label));
        study_detail::Fill(&c.items[i].terms, v[i].terms);
        c.items[i].value = v[i].value;
    }
    return c;
}
inline MultiPointConstraint FromC(const FemMultiPointConstraint &c) {
    MultiPointConstraint m;
    m.label = mepc::to_std(c.label);
    study_detail::Read(&m.terms, c.terms);
    m.value = c.value;
    return m;
}
inline std::vector<double> Take(CadDoubles &d) {
    std::vector<double> v(d.items, d.items + d.len);
    std::free(d.items);
    return v;
}
}  // namespace assemble_detail

inline bool ExpandRigidLink(const AnalysisModel &model, const RigidLink &link, std::vector<MultiPointConstraint> *out,
                            std::string *error) {
    const study_detail::AnalysisModelC m(model);
    FemRigidLink l;
    l.label = str_from(mepc::sv(link.label));
    l.controlling = link.controlling;
    l.dependent = FemInts{const_cast<int *>(link.dependent.data()), link.dependent.size(), 0};
    FemMultiPointConstraints rows = {nullptr, 0, 0};
    model_detail::ErrorIO e(error);
    const bool ok = fem_expand_rigid_link(m.get(), &l, &rows, e.get());
    for (size_t i = 0; i < rows.len; ++i) out->push_back(assemble_detail::FromC(rows.items[i]));
    fem_mpcs_free(&rows);
    str_free(&l.label);
    return ok;
}

class SparsityPattern {
public:
    SparsityPattern() = default;
    ~SparsityPattern() { fem_sparsity_pattern_free(&c_); }
    SparsityPattern(const SparsityPattern &o) : row_start_(o.row_start_), col_index_(o.col_index_) { Sync(o.c_.dofs); }
    SparsityPattern &operator=(const SparsityPattern &o) {
        if (this != &o) {
            row_start_ = o.row_start_;
            col_index_ = o.col_index_;
            Sync(o.c_.dofs);
        }
        return *this;
    }

    bool Build(const AnalysisModel &model, std::string *error) {
        const study_detail::AnalysisModelC m(model);
        model_detail::ErrorIO e(error);
        const bool ok = fem_sparsity_pattern_build(&c_, m.get(), e.get());
        row_start_.assign(c_.row_start.items, c_.row_start.items + c_.row_start.len);
        col_index_.assign(c_.col_index.items, c_.col_index.items + c_.col_index.len);
        return ok;
    }

    int Dofs() const { return c_.dofs; }
    int NonZeros() const { return static_cast<int>(col_index_.size()); }
    const std::vector<int> &RowStart() const { return row_start_; }
    const std::vector<int> &ColIndex() const { return col_index_; }
    int Find(int row, int col) const { return fem_sparsity_pattern_find(&c_, row, col); }
    const FemSparsityPattern *c() const { return &c_; }

private:
    // The C pattern, kept in step with the vectors (an owned copy).
    void Sync(int dofs) {
        fem_sparsity_pattern_free(&c_);
        c_.dofs = dofs;
        for (int v : row_start_) {
            if (c_.row_start.len == c_.row_start.cap) {
                c_.row_start.cap = c_.row_start.cap ? c_.row_start.cap * 2 : 16;
                c_.row_start.items = static_cast<int *>(std::realloc(c_.row_start.items, c_.row_start.cap * sizeof(int)));
            }
            c_.row_start.items[c_.row_start.len++] = v;
        }
        for (int v : col_index_) {
            if (c_.col_index.len == c_.col_index.cap) {
                c_.col_index.cap = c_.col_index.cap ? c_.col_index.cap * 2 : 16;
                c_.col_index.items = static_cast<int *>(std::realloc(c_.col_index.items, c_.col_index.cap * sizeof(int)));
            }
            c_.col_index.items[c_.col_index.len++] = v;
        }
    }
    FemSparsityPattern c_{0, {nullptr, 0, 0}, {nullptr, 0, 0}};
    std::vector<int> row_start_;
    std::vector<int> col_index_;
};

inline bool AssembleStiffness(const AnalysisModel &model, const SparsityPattern &pattern, num::SparseMatrix *out,
                              std::string *error) {
    const study_detail::AnalysisModelC m(model);
    NumCsr c = NUM_CSR_INIT;
    model_detail::ErrorIO e(error);
    const bool ok = fem_assemble_stiffness_pattern(m.get(), pattern.c(), &c, e.get());
    if (ok) *out = num::SparseMatrix::Adopt(c);
    else num_csr_free(&c);
    return ok;
}

inline std::vector<double> AssembleLoads(const AnalysisModel &model) {
    const study_detail::AnalysisModelC m(model);
    CadDoubles out = {nullptr, 0, 0};
    fem_assemble_loads(m.get(), &out);
    return assemble_detail::Take(out);
}

enum class MpcMethod {
    Lagrange,
    Penalty,
};

struct AssemblyOptions {
    MpcMethod mpc = MpcMethod::Lagrange;
    double penalty_scale = 1e8;
};

struct System {
    num::SparseMatrix matrix;
    std::vector<double> rhs;
    std::vector<int> dof_of_row;
    std::vector<bool> fixed;
    std::vector<double> prescribed;
    int multipliers = 0;

    int Size() const { return static_cast<int>(rhs.size()); }
    void Expand(const std::vector<double> &reduced, std::vector<double> *full) const {
        // A C view of the parts Expand reads (std::vector<bool> has no
        // array to point at, so that one is copied).
        std::vector<unsigned char> flags(fixed.begin(), fixed.end());
        FemSystem c;
        std::memset(static_cast<void *>(&c), 0, sizeof c);
        c.dof_of_row = FemInts{const_cast<int *>(dof_of_row.data()), dof_of_row.size(), 0};
        bool *bits = static_cast<bool *>(std::malloc(flags.size() + 1));
        for (size_t i = 0; i < flags.size(); ++i) bits[i] = flags[i] != 0;
        c.fixed = FemBools{bits, flags.size(), 0};
        c.prescribed = CadDoubles{const_cast<double *>(prescribed.data()), prescribed.size(), 0};
        CadDoubles out = {nullptr, 0, 0};
        fem_system_expand(&c, reduced.data(), reduced.size(), &out);
        std::free(bits);
        *full = assemble_detail::Take(out);
    }
};

inline bool BuildSystem(const AnalysisModel &model, const std::vector<MultiPointConstraint> &constraints,
                        const AssemblyOptions &options, System *out, std::string *error) {
    const study_detail::AnalysisModelC m(model);
    FemMultiPointConstraints c = assemble_detail::ToC(constraints);
    const FemAssemblyOptions o = {options.mpc == MpcMethod::Penalty ? FEM_MPC_PENALTY : FEM_MPC_LAGRANGE,
                                  options.penalty_scale};
    FemSystem s;
    std::memset(static_cast<void *>(&s), 0, sizeof s);
    model_detail::ErrorIO e(error);
    const bool ok = fem_build_system(m.get(), c.items, c.len, &o, &s, e.get());
    *out = System{};
    out->matrix = num::SparseMatrix::Adopt(s.matrix);
    out->rhs.assign(s.rhs.items, s.rhs.items + s.rhs.len);
    out->dof_of_row.assign(s.dof_of_row.items, s.dof_of_row.items + s.dof_of_row.len);
    out->fixed.assign(s.fixed.items, s.fixed.items + s.fixed.len);
    out->prescribed.assign(s.prescribed.items, s.prescribed.items + s.prescribed.len);
    out->multipliers = s.multipliers;
    s.matrix = NumCsr NUM_CSR_INIT;
    fem_system_free(&s);
    fem_mpcs_free(&c);
    return ok;
}

inline bool Reactions(const AnalysisModel &model, const SparsityPattern &pattern,
                      const std::vector<double> &displacement, std::vector<cad::Vec3d> *out, std::string *error) {
    const study_detail::AnalysisModelC m(model);
    CadVec3s c;
    study_detail::Fill(&c, *out);
    model_detail::ErrorIO e(error);
    const bool ok = fem_reactions(m.get(), pattern.c(), displacement.data(), displacement.size(), &c, e.get());
    study_detail::Read(out, c);
    std::free(c.items);
    return ok;
}

}  // namespace fem
#endif

#endif
