#ifndef MEP_CAD_DUAL_H
#define MEP_CAD_DUAL_H

// Forward-mode dual numbers, and the bookkeeping that turns them into
// rows of a Jacobian.
//
// Each Dual carries a value and its partial derivatives with respect to
// the handful of parameters the residual being evaluated touches. The
// arithmetic applies the chain rule, so writing the residual writes the
// Jacobian row with it -- which is the whole reason the sketch solver in
// Part D.2 has exact derivatives rather than finite differences, and why
// it converges quadratically on a well-posed sketch instead of crawling.
//
// Extracted from cad_constraint.cpp when Part E.6's assembly solver
// needed the same thing in three dimensions. Shared rather than copied,
// because the softening below is the kind of thing that gets fixed in
// one place and forgotten in the other.
//
// SIXTEEN SLOTS is comfortably more than any residual in the kernel
// needs. The widest in Part D.2 is an angle or a collinearity between two
// lines, at eight; the widest in Part E.6 is a mate between two
// instances, at fourteen.

#define CAD_DUAL_MAX_LOCAL 16

typedef struct CadDual {
    double v;
    double d[CAD_DUAL_MAX_LOCAL];
} CadDual;

/** @brief A constant: `value` with every derivative zero. */
CadDual cad_dual_const(double value);
CadDual cad_dual_add(CadDual a, CadDual b);
CadDual cad_dual_sub(CadDual a, CadDual b);
CadDual cad_dual_mul(CadDual a, CadDual b);
CadDual cad_dual_div(CadDual a, CadDual b);
CadDual cad_dual_sqrt(CadDual a);
CadDual cad_dual_atan2(CadDual y, CadDual x);

// Lengths and absolute values are softened by a term that is negligible
// against the model but keeps the square root away from zero, where its
// derivative does not exist. Without it a solver step that happens to
// make two points coincide -- which is exactly what a coincidence
// constraint is trying to do -- produces an infinite Jacobian entry and
// the solve ends in NaNs rather than in an answer.
typedef struct CadSoftening {
    double squared;
} CadSoftening;

#define CAD_SOFTENING_INIT {1e-24}

CadDual cad_dual_smooth_abs(CadDual a, CadSoftening soft);

// Maps each dual slot to the column of the Jacobian it belongs in. A
// parameter that does not exist -- a fixed point's coordinate, a
// grounded instance's position -- gets no slot and enters the arithmetic
// as a constant, which is exactly right: its derivative is zero and there
// is no column to put it in.
typedef struct CadLocalVars {
    int column[CAD_DUAL_MAX_LOCAL];
    int count;
} CadLocalVars;

#define CAD_LOCAL_VARS_INIT {{0}, 0}

/** @brief `value` as a variable in the next free slot, mapped to `global_column` (a constant when that is < 0 or the slots are full). */
CadDual cad_local_vars_variable(CadLocalVars *vars, double value, int global_column);

#endif  // MEP_CAD_DUAL_H
