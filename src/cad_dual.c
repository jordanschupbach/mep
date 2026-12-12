#include "cad_dual.h"

#include <math.h>

CadDual cad_dual_const(double value) {
    CadDual r = {value, {0}};
    return r;
}

CadDual cad_dual_add(CadDual a, CadDual b) {
    CadDual r = cad_dual_const(a.v + b.v);
    for (int i = 0; i < CAD_DUAL_MAX_LOCAL; ++i) r.d[i] = a.d[i] + b.d[i];
    return r;
}

CadDual cad_dual_sub(CadDual a, CadDual b) {
    CadDual r = cad_dual_const(a.v - b.v);
    for (int i = 0; i < CAD_DUAL_MAX_LOCAL; ++i) r.d[i] = a.d[i] - b.d[i];
    return r;
}

CadDual cad_dual_mul(CadDual a, CadDual b) {
    CadDual r = cad_dual_const(a.v * b.v);
    for (int i = 0; i < CAD_DUAL_MAX_LOCAL; ++i) r.d[i] = a.d[i] * b.v + a.v * b.d[i];
    return r;
}

CadDual cad_dual_div(CadDual a, CadDual b) {
    CadDual r = cad_dual_const(a.v / b.v);
    const double inv = 1.0 / (b.v * b.v);
    for (int i = 0; i < CAD_DUAL_MAX_LOCAL; ++i) r.d[i] = (a.d[i] * b.v - a.v * b.d[i]) * inv;
    return r;
}

CadDual cad_dual_sqrt(CadDual a) {
    CadDual r = cad_dual_const(sqrt(a.v));
    // At zero the derivative is infinite. Every use goes through a
    // softened length or absolute value, which adds a positive term
    // precisely so this cannot be reached; the guard is for the case a
    // caller adds a new residual and forgets.
    const double scale = (r.v > 0.0) ? 0.5 / r.v : 0.0;
    for (int i = 0; i < CAD_DUAL_MAX_LOCAL; ++i) r.d[i] = a.d[i] * scale;
    return r;
}

CadDual cad_dual_atan2(CadDual y, CadDual x) {
    CadDual r = cad_dual_const(atan2(y.v, x.v));
    const double denominator = x.v * x.v + y.v * y.v;
    const double scale = (denominator > 0.0) ? 1.0 / denominator : 0.0;
    for (int i = 0; i < CAD_DUAL_MAX_LOCAL; ++i) r.d[i] = (x.v * y.d[i] - y.v * x.d[i]) * scale;
    return r;
}

CadDual cad_dual_smooth_abs(CadDual a, CadSoftening soft) {
    return cad_dual_sqrt(cad_dual_add(cad_dual_mul(a, a), cad_dual_const(soft.squared)));
}

CadDual cad_local_vars_variable(CadLocalVars *vars, double value, int global_column) {
    CadDual d = cad_dual_const(value);
    if (global_column < 0 || vars->count >= CAD_DUAL_MAX_LOCAL) return d;
    d.d[vars->count] = 1.0;
    vars->column[vars->count] = global_column;
    ++vars->count;
    return d;
}
