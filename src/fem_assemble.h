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

#endif
