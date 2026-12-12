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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <cstddef>

namespace cad {

inline constexpr int kMaxLocal = CAD_DUAL_MAX_LOCAL;

namespace dual_detail {
inline std::size_t Idx(int i) { return static_cast<std::size_t>(i); }
}  // namespace dual_detail

struct Dual : CadDual {
    Dual() : CadDual{} {}
    // Implicit, so a constant can be written as a plain number inside a
    // residual and the formula reads the way it does on paper.
    Dual(double value) : CadDual(cad_dual_const(value)) {}  // NOLINT(google-explicit-constructor)
    Dual(const CadDual &c) : CadDual(c) {}                   // NOLINT(google-explicit-constructor)
};

inline Dual operator+(const Dual &a, const Dual &b) { return cad_dual_add(a, b); }
inline Dual operator-(const Dual &a, const Dual &b) { return cad_dual_sub(a, b); }
inline Dual operator*(const Dual &a, const Dual &b) { return cad_dual_mul(a, b); }
inline Dual operator/(const Dual &a, const Dual &b) { return cad_dual_div(a, b); }
inline Dual Sqrt(const Dual &a) { return cad_dual_sqrt(a); }
inline Dual Atan2(const Dual &y, const Dual &x) { return cad_dual_atan2(y, x); }

struct Softening {
    double squared = 1e-24;
};

inline Dual SmoothAbs(const Dual &a, const Softening &soft) { return cad_dual_smooth_abs(a, CadSoftening{soft.squared}); }

struct LocalVars : CadLocalVars {
    LocalVars() : CadLocalVars{} {}
    Dual Variable(double value, int global_column) { return cad_local_vars_variable(this, value, global_column); }
};

}  // namespace cad
#endif

#endif  // MEP_CAD_DUAL_H
