#include "cad_math.h"

#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"

// std::min / std::max exactly: (b < a) ? b : a and (a < b) ? b : a, which
// is what decides the answer when one side is a NaN.
static double std_min(double a, double b) { return (b < a) ? b : a; }
static double std_max(double a, double b) { return (a < b) ? b : a; }

static void doubles_assign(CadDoubles *d, size_t n, double v) {
    array_reserve(d, n ? n : 1);
    for (size_t i = 0; i < n; i++) d->items[i] = v;
    d->len = n;
}

static void doubles_copy(CadDoubles *d, const double *src, size_t n) {
    array_reserve(d, n ? n : 1);
    if (n) memcpy(d->items, src, n * sizeof(double));
    d->len = n;
}

static CadVec3 v3(double x, double y, double z) {
    CadVec3 r = {x, y, z};
    return r;
}
static CadVec3 v3_sub(CadVec3 a, CadVec3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static CadVec3 v3_scale(CadVec3 a, double s) { return v3(a.x * s, a.y * s, a.z * s); }
static double v3_dot(CadVec3 a, CadVec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static CadVec3 v3_cross(CadVec3 a, CadVec3 b) {
    return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
static double v3_length_squared(CadVec3 a) { return a.x * a.x + a.y * a.y + a.z * a.z; }
static CadVec3 v3_normalized(CadVec3 a) {
    const double len = sqrt(v3_length_squared(a));
    return len > 0.0 ? v3(a.x / len, a.y / len, a.z / len) : v3(0.0, 0.0, 0.0);
}
static double v3_at(CadVec3 v, size_t i) { return i == 0 ? v.x : (i == 1 ? v.y : v.z); }

// Legendre P_n(x) and its derivative, by the standard three-term
// recurrence. Returns P_n, writes P'_n. The derivative form used here,
// n*(x*P_n - P_{n-1})/(x^2 - 1), is singular at x = +/-1 -- which is
// harmless because no Gauss-Legendre node is ever at an endpoint.
static double legendre_p(int n, double x, double *deriv) {
    double p_prev = 1.0;  // P_0
    double p_curr = x;    // P_1
    if (n == 0) {
        *deriv = 0.0;
        return 1.0;
    }
    for (int k = 2; k <= n; ++k) {
        const double kd = (double)k;
        const double p_next = ((2.0 * kd - 1.0) * x * p_curr - (kd - 1.0) * p_prev) / kd;
        p_prev = p_curr;
        p_curr = p_next;
    }
    *deriv = (double)n * (x * p_curr - p_prev) / (x * x - 1.0);
    return p_curr;
}

// QUADPACK's dqk15 tables: the 15 Kronrod abscissae on [-1,1] given as
// the 8 non-negative ones in decreasing order (index 7 is the centre),
// their Kronrod weights, and the 7-point Gauss weights for the subset at
// odd indices. Tabulated rather than computed: unlike Gauss-Legendre
// (whose nodes are roots of a polynomial a few lines of recurrence
// produce), the Kronrod extension's nodes come from a Stieltjes
// polynomial whose construction is a substantial algorithm in its own
// right and is not worth carrying for one fixed order.
static const double kXgk[8] = {0.991455371120813, 0.949107912342759, 0.864864423359769, 0.741531185599394,
                               0.586087235467691, 0.405845151377397, 0.207784955007898, 0.000000000000000};
static const double kWgk[8] = {0.022935322010529, 0.063092092629979, 0.104790010322250, 0.140653259715525,
                               0.169004726639267, 0.190350578064785, 0.204432940075298, 0.209482141084728};
static const double kWg[4] = {0.129484966168870, 0.279705391489277, 0.381830050505119, 0.417959183673469};

// One G7-K15 panel over [a,b]: returns the Kronrod estimate and writes
// QUADPACK's own error estimate, which is not simply |K - G| -- that
// difference is an unreliable bound on its own (it can be accidentally
// tiny for an integrand the rule is resolving badly). The scaling below
// is dqk15's: the raw difference is normalized by resasc, the integral of
// |f - mean|, and raised to the 3/2 power, which reflects the actual
// asymptotic relationship between the two rules' errors.
static double gauss_kronrod15(CadScalarFn f, void *ctx, double a, double b, double *abs_err) {
    const double center = 0.5 * (a + b);
    const double half_length = 0.5 * (b - a);
    const double abs_half_length = fabs(half_length);

    const double fc = f(center, ctx);
    double result_k = kWgk[7] * fc;
    double result_g = kWg[3] * fc;
    double result_abs = fabs(result_k);

    double fv1[7];
    double fv2[7];
    for (int j = 0; j < 7; ++j) {
        const double offset = half_length * kXgk[j];
        fv1[j] = f(center - offset, ctx);
        fv2[j] = f(center + offset, ctx);
        const double fsum = fv1[j] + fv2[j];
        result_k += kWgk[j] * fsum;
        result_abs += kWgk[j] * (fabs(fv1[j]) + fabs(fv2[j]));
        // The Gauss subset sits at the odd Kronrod indices 1,3,5 (plus
        // the centre, already added above).
        if (j % 2 == 1) result_g += kWg[(j - 1) / 2] * fsum;
    }

    const double mean = result_k * 0.5;
    double result_asc = kWgk[7] * fabs(fc - mean);
    for (int j = 0; j < 7; ++j) result_asc += kWgk[j] * (fabs(fv1[j] - mean) + fabs(fv2[j] - mean));

    const double result = result_k * half_length;
    result_abs *= abs_half_length;
    result_asc *= abs_half_length;

    double err = fabs((result_k - result_g) * half_length);
    if (result_asc != 0.0 && err != 0.0) err = result_asc * std_min(1.0, pow(200.0 * err / result_asc, 1.5));
    // Floor at the unavoidable round-off of summing |f| over the panel --
    // no adaptive scheme can do better than this, and without the floor a
    // smooth integrand drives the bisection to max_depth chasing noise.
    const double round_off_floor = 50.0 * CAD_EPS * result_abs;
    if (result_abs > DBL_MIN / (50.0 * CAD_EPS)) err = std_max(round_off_floor, err);
    *abs_err = err;
    return result;
}

static double adaptive_quadrature_rec(CadScalarFn f, void *ctx, double a, double b, double abs_tol, int depth,
                                      int max_depth, double *out_error) {
    double err = 0.0;
    const double whole = gauss_kronrod15(f, ctx, a, b, &err);
    if (err <= abs_tol || depth >= max_depth) {
        *out_error += err;
        return whole;
    }
    const double mid = 0.5 * (a + b);
    // Halving the tolerance per side keeps the *total* error under
    // abs_tol; giving each side the full tolerance (a common shortcut)
    // silently doubles the achievable error at every level of recursion.
    const double left = adaptive_quadrature_rec(f, ctx, a, mid, abs_tol * 0.5, depth + 1, max_depth, out_error);
    const double right = adaptive_quadrature_rec(f, ctx, mid, b, abs_tol * 0.5, depth + 1, max_depth, out_error);
    return left + right;
}

// ---------------------------------------------------------------------
// Vectors
// ---------------------------------------------------------------------

CadVec3 cad_vec3_any_perpendicular(CadVec3 v) {
    // Cross with whichever world axis this vector leans on least: the
    // resulting cross product then has the largest magnitude available,
    // which is exactly the well-conditioned choice.
    const double ax = fabs(v.x);
    const double ay = fabs(v.y);
    const double az = fabs(v.z);
    CadVec3 axis = v3(0.0, 0.0, 1.0);
    if (ax <= ay && ax <= az) {
        axis = v3(1.0, 0.0, 0.0);
    } else if (ay <= az) {
        axis = v3(0.0, 1.0, 0.0);
    }
    return v3_normalized(v3_cross(v, axis));
}

// ---------------------------------------------------------------------
// Intervals
// ---------------------------------------------------------------------

CadInterval cad_interval_mul(CadInterval a, CadInterval b) {
    // The four corner products: a sign-case analysis would be faster but
    // has eight branches and is a well-known source of off-by-one-case
    // bugs, and this is never the bottleneck.
    const double p0 = a.lo * b.lo;
    const double p1 = a.lo * b.hi;
    const double p2 = a.hi * b.lo;
    const double p3 = a.hi * b.hi;
    CadInterval r = {std_min(std_min(p0, p1), std_min(p2, p3)), std_max(std_max(p0, p1), std_max(p2, p3))};
    return r;
}

// ---------------------------------------------------------------------
// Mat3d
// ---------------------------------------------------------------------

CadMat3 cad_mat3_identity(void) {
    CadMat3 r = {{{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}}};
    return r;
}

CadMat3 cad_mat3_zero(void) {
    CadMat3 r;
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) r.m[i][j] = 0.0;
    return r;
}

CadMat3 cad_mat3_from_columns(CadVec3 c0, CadVec3 c1, CadVec3 c2) {
    CadMat3 r = cad_mat3_identity();
    for (size_t i = 0; i < 3; ++i) {
        r.m[i][0] = v3_at(c0, i);
        r.m[i][1] = v3_at(c1, i);
        r.m[i][2] = v3_at(c2, i);
    }
    return r;
}

CadMat3 cad_mat3_from_rows(CadVec3 r0, CadVec3 r1, CadVec3 r2) {
    CadMat3 r = cad_mat3_identity();
    for (size_t j = 0; j < 3; ++j) {
        r.m[0][j] = v3_at(r0, j);
        r.m[1][j] = v3_at(r1, j);
        r.m[2][j] = v3_at(r2, j);
    }
    return r;
}

CadMat3 cad_mat3_rotation(CadVec3 axis, double angle) {
    const CadVec3 u = v3_normalized(axis);
    const double c = cos(angle);
    const double s = sin(angle);
    const double t = 1.0 - c;
    CadMat3 r;
    r.m[0][0] = t * u.x * u.x + c;
    r.m[0][1] = t * u.x * u.y - s * u.z;
    r.m[0][2] = t * u.x * u.z + s * u.y;
    r.m[1][0] = t * u.x * u.y + s * u.z;
    r.m[1][1] = t * u.y * u.y + c;
    r.m[1][2] = t * u.y * u.z - s * u.x;
    r.m[2][0] = t * u.x * u.z - s * u.y;
    r.m[2][1] = t * u.y * u.z + s * u.x;
    r.m[2][2] = t * u.z * u.z + c;
    return r;
}

CadVec3 cad_mat3_mul_vec(const CadMat3 *a, CadVec3 v) {
    const double(*m)[3] = a->m;
    return v3(m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z, m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
              m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z);
}

CadMat3 cad_mat3_mul(const CadMat3 *a, const CadMat3 *b) {
    CadMat3 r = cad_mat3_zero();
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j)
            for (size_t k = 0; k < 3; ++k) r.m[i][j] += a->m[i][k] * b->m[k][j];
    return r;
}

CadMat3 cad_mat3_add(const CadMat3 *a, const CadMat3 *b) {
    CadMat3 r;
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) r.m[i][j] = a->m[i][j] + b->m[i][j];
    return r;
}

CadMat3 cad_mat3_scale(const CadMat3 *a, double s) {
    CadMat3 r;
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) r.m[i][j] = a->m[i][j] * s;
    return r;
}

double cad_mat3_determinant(const CadMat3 *a) {
    const double(*m)[3] = a->m;
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
           m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

CadMat3 cad_mat3_transposed(const CadMat3 *a) {
    CadMat3 r;
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) r.m[i][j] = a->m[j][i];
    return r;
}

bool cad_mat3_inverse(const CadMat3 *a, CadMat3 *out, const CadTolerance *tol) {
    const double(*m)[3] = a->m;
    const double det = cad_mat3_determinant(a);
    if (fabs(det) <= tol->linear) return false;
    const double inv_det = 1.0 / det;
    CadMat3 r;
    r.m[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) * inv_det;
    r.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * inv_det;
    r.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * inv_det;
    r.m[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) * inv_det;
    r.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * inv_det;
    r.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * inv_det;
    r.m[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) * inv_det;
    r.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * inv_det;
    r.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * inv_det;
    *out = r;
    return true;
}

bool cad_mat3_solve(const CadMat3 *a, CadVec3 b, CadVec3 *out, const CadTolerance *tol) {
    CadMat3 inv;
    if (!cad_mat3_inverse(a, &inv, tol)) return false;
    *out = cad_mat3_mul_vec(&inv, b);
    return true;
}

// ---------------------------------------------------------------------
// Mat4d
// ---------------------------------------------------------------------

CadMat4 cad_mat4_identity(void) {
    CadMat4 r = {{{1.0, 0.0, 0.0, 0.0}, {0.0, 1.0, 0.0, 0.0}, {0.0, 0.0, 1.0, 0.0}, {0.0, 0.0, 0.0, 1.0}}};
    return r;
}

CadMat4 cad_mat4_translation(CadVec3 t) {
    CadMat4 r = cad_mat4_identity();
    r.m[0][3] = t.x;
    r.m[1][3] = t.y;
    r.m[2][3] = t.z;
    return r;
}

CadMat4 cad_mat4_scaling(CadVec3 s) {
    CadMat4 r = cad_mat4_identity();
    r.m[0][0] = s.x;
    r.m[1][1] = s.y;
    r.m[2][2] = s.z;
    return r;
}

CadMat4 cad_mat4_rotation(CadVec3 axis, double angle) {
    const CadMat3 rot = cad_mat3_rotation(axis, angle);
    CadMat4 r = cad_mat4_identity();
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) r.m[i][j] = rot.m[i][j];
    return r;
}

CadMat4 cad_mat4_frame(CadVec3 origin, CadVec3 z_axis, CadVec3 x_axis) {
    // STEP's AXIS2_PLACEMENT_3D semantics exactly: the axis (z) is
    // authoritative, the ref_direction (x) is only a hint for where zero
    // parameter lies and is projected perpendicular to z rather than
    // being trusted to already be so. Files in the wild routinely carry
    // an x that is a degree or two off, and a kernel that assumes
    // orthonormality produces a subtly sheared placement from them.
    const CadVec3 z = v3_normalized(z_axis);
    CadVec3 x = v3_sub(x_axis, v3_scale(z, v3_dot(z, x_axis)));
    if (v3_length_squared(x) <= CAD_EPS) {
        x = cad_vec3_any_perpendicular(z);
    } else {
        x = v3_normalized(x);
    }
    const CadVec3 y = v3_cross(z, x);
    CadMat4 r = cad_mat4_identity();
    for (size_t i = 0; i < 3; ++i) {
        r.m[i][0] = v3_at(x, i);
        r.m[i][1] = v3_at(y, i);
        r.m[i][2] = v3_at(z, i);
        r.m[i][3] = v3_at(origin, i);
    }
    return r;
}

CadMat3 cad_mat4_linear_part(const CadMat4 *a) {
    CadMat3 r;
    for (size_t i = 0; i < 3; ++i)
        for (size_t j = 0; j < 3; ++j) r.m[i][j] = a->m[i][j];
    return r;
}

CadMat4 cad_mat4_mul(const CadMat4 *a, const CadMat4 *b) {
    CadMat4 r;
    for (size_t i = 0; i < 4; ++i) {
        for (size_t j = 0; j < 4; ++j) {
            double sum = 0.0;
            for (size_t k = 0; k < 4; ++k) sum += a->m[i][k] * b->m[k][j];
            r.m[i][j] = sum;
        }
    }
    return r;
}

CadVec3 cad_mat4_transform_point(const CadMat4 *a, CadVec3 p) {
    const double(*m)[4] = a->m;
    return v3(m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3],
              m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3],
              m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3]);
}

CadVec3 cad_mat4_transform_vector(const CadMat4 *a, CadVec3 v) {
    const double(*m)[4] = a->m;
    return v3(m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z, m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
              m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z);
}

CadVec3 cad_mat4_transform_normal(const CadMat4 *a, CadVec3 n) {
    const CadMat3 linear = cad_mat4_linear_part(a);
    const CadTolerance tol = CAD_TOLERANCE_INIT;
    CadMat3 inv;
    if (!cad_mat3_inverse(&linear, &inv, &tol)) return cad_mat4_transform_vector(a, n);
    const CadMat3 inv_t = cad_mat3_transposed(&inv);
    return cad_mat3_mul_vec(&inv_t, n);
}

double cad_mat4_linear_determinant(const CadMat4 *a) {
    const double(*m)[4] = a->m;
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
           m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

bool cad_mat4_inverse(const CadMat4 *m, CadMat4 *out, const CadTolerance *tol) {
    // Gauss-Jordan with partial pivoting on [M | I]. The affine shortcut
    // (invert the 3x3, negate the translation through it) would be faster
    // and is correct for every matrix this kernel actually builds -- but
    // STEP and glTF can both hand us a general matrix, and a silently
    // wrong inverse for one is far more expensive than the handful of
    // extra operations here.
    double a[4][8];
    for (size_t i = 0; i < 4; ++i) {
        for (size_t j = 0; j < 4; ++j) {
            a[i][j] = m->m[i][j];
            a[i][j + 4] = (i == j) ? 1.0 : 0.0;
        }
    }
    for (size_t col = 0; col < 4; ++col) {
        size_t pivot = col;
        for (size_t r = col + 1; r < 4; ++r) {
            if (fabs(a[r][col]) > fabs(a[pivot][col])) pivot = r;
        }
        if (fabs(a[pivot][col]) <= tol->linear) return false;
        if (pivot != col) {
            for (size_t j = 0; j < 8; ++j) {
                const double tmp = a[col][j];
                a[col][j] = a[pivot][j];
                a[pivot][j] = tmp;
            }
        }
        const double inv_pivot = 1.0 / a[col][col];
        for (size_t j = 0; j < 8; ++j) a[col][j] *= inv_pivot;
        for (size_t r = 0; r < 4; ++r) {
            if (r == col) continue;
            const double factor = a[r][col];
            if (factor == 0.0) continue;
            for (size_t j = 0; j < 8; ++j) a[r][j] -= factor * a[col][j];
        }
    }
    for (size_t i = 0; i < 4; ++i)
        for (size_t j = 0; j < 4; ++j) out->m[i][j] = a[i][j + 4];
    return true;
}

// ---------------------------------------------------------------------
// MatrixNd
// ---------------------------------------------------------------------

void cad_matn_free(CadMatN *m) {
    free(m->a);
    m->a = NULL;
    m->rows = m->cols = 0;
}

void cad_matn_resize(CadMatN *m, size_t rows, size_t cols) {
    cad_matn_free(m);
    m->rows = rows;
    m->cols = cols;
    const size_t n = xmul(rows, cols);
    m->a = n ? (double *)xcalloc(n, sizeof(double)) : NULL;
}

void cad_matn_copy(CadMatN *dst, const CadMatN *src) {
    if (dst == src) return;
    CadMatN out = CAD_MATN_INIT;
    cad_matn_resize(&out, src->rows, src->cols);
    if (out.a) memcpy(out.a, src->a, src->rows * src->cols * sizeof(double));
    cad_matn_free(dst);
    *dst = out;
}

void cad_matn_fill(CadMatN *m, double v) {
    const size_t n = m->rows * m->cols;
    for (size_t i = 0; i < n; i++) m->a[i] = v;
}

static double *at(const CadMatN *m, size_t r, size_t c) { return &m->a[r * m->cols + c]; }

void cad_matn_set_identity(CadMatN *m) {
    cad_matn_fill(m, 0.0);
    const size_t n = m->rows < m->cols ? m->rows : m->cols;
    for (size_t i = 0; i < n; ++i) *at(m, i, i) = 1.0;
}

void cad_matn_transposed(const CadMatN *m, CadMatN *out) {
    CadMatN r = CAD_MATN_INIT;
    cad_matn_resize(&r, m->cols, m->rows);
    for (size_t i = 0; i < m->rows; ++i)
        for (size_t j = 0; j < m->cols; ++j) *at(&r, j, i) = *at(m, i, j);
    cad_matn_free(out);
    *out = r;
}

void cad_matn_mul(const CadMatN *a, const CadMatN *b, CadMatN *out) {
    CadMatN r = CAD_MATN_INIT;
    cad_matn_resize(&r, a->rows, b->cols);
    if (a->cols == b->rows) {
        for (size_t i = 0; i < a->rows; ++i) {
            for (size_t k = 0; k < a->cols; ++k) {
                const double aik = *at(a, i, k);
                if (aik == 0.0) continue;
                for (size_t j = 0; j < b->cols; ++j) *at(&r, i, j) += aik * *at(b, k, j);
            }
        }
    }
    cad_matn_free(out);
    *out = r;
}

void cad_matn_mul_vec(const CadMatN *m, const double *v, size_t n, CadDoubles *out) {
    doubles_assign(out, m->rows, 0.0);
    if (n != m->cols) return;
    for (size_t i = 0; i < m->rows; ++i) {
        double sum = 0.0;
        for (size_t j = 0; j < m->cols; ++j) sum += *at(m, i, j) * v[j];
        out->items[i] = sum;
    }
}

bool cad_matn_solve_lu(const CadMatN *m, const double *b, size_t bn, CadDoubles *out, double tol) {
    if (m->rows != m->cols || bn != m->rows) return false;
    const size_t n = m->rows;
    // Working copies; the caller's matrix is const.
    double *a = (double *)xmalloc(xmul(n ? n * n : 1, sizeof(double)));
    double *x = (double *)xmalloc(xmul(n ? n : 1, sizeof(double)));
    if (n) {
        memcpy(a, m->a, n * n * sizeof(double));
        memcpy(x, b, n * sizeof(double));
    }
    bool ok = true;
    for (size_t col = 0; col < n && ok; ++col) {
        size_t pivot = col;
        for (size_t r = col + 1; r < n; ++r) {
            if (fabs(a[r * n + col]) > fabs(a[pivot * n + col])) pivot = r;
        }
        if (fabs(a[pivot * n + col]) <= tol) {
            ok = false;
            break;
        }
        if (pivot != col) {
            for (size_t j = 0; j < n; ++j) {
                const double tmp = a[col * n + j];
                a[col * n + j] = a[pivot * n + j];
                a[pivot * n + j] = tmp;
            }
            const double tmp = x[col];
            x[col] = x[pivot];
            x[pivot] = tmp;
        }
        const double diag = a[col * n + col];
        for (size_t r = col + 1; r < n; ++r) {
            const double factor = a[r * n + col] / diag;
            if (factor == 0.0) continue;
            a[r * n + col] = 0.0;
            for (size_t j = col + 1; j < n; ++j) a[r * n + j] -= factor * a[col * n + j];
            x[r] -= factor * x[col];
        }
    }
    if (ok) {
        // Back substitution. Reverse iteration over an unsigned index, so
        // the loop counts down from n and the body uses i-1 -- the idiom
        // that avoids the wrap-around bug the naive
        // `for (size_t i = n-1; i >= 0)` has.
        for (size_t i = n; i-- > 0;) {
            double sum = x[i];
            for (size_t j = i + 1; j < n; ++j) sum -= a[i * n + j] * x[j];
            x[i] = sum / a[i * n + i];
        }
        doubles_copy(out, x, n);
    }
    free(a);
    free(x);
    return ok;
}

bool cad_matn_solve_cholesky(const CadMatN *m, const double *b, size_t bn, CadDoubles *out, double tol) {
    if (m->rows != m->cols || bn != m->rows) return false;
    const size_t n = m->rows;
    double *l = (double *)xcalloc(n ? n * n : 1, sizeof(double));
    bool ok = true;
    for (size_t i = 0; i < n && ok; ++i) {
        for (size_t j = 0; j <= i; ++j) {
            double sum = *at(m, i, j);
            for (size_t k = 0; k < j; ++k) sum -= l[i * n + k] * l[j * n + k];
            if (i == j) {
                // A non-positive pivot means the matrix is not positive
                // definite. That is not an error here -- it is the signal
                // LevenbergMarquardt reads to know its damping is still
                // too small -- so it returns false rather than aborting.
                if (sum <= tol) {
                    ok = false;
                    break;
                }
                l[i * n + j] = sqrt(sum);
            } else {
                l[i * n + j] = sum / l[j * n + j];
            }
        }
    }
    if (ok) {
        double *y = (double *)xcalloc(n ? n : 1, sizeof(double));
        for (size_t i = 0; i < n; ++i) {
            double sum = b[i];
            for (size_t k = 0; k < i; ++k) sum -= l[i * n + k] * y[k];
            y[i] = sum / l[i * n + i];
        }
        double *x = (double *)xcalloc(n ? n : 1, sizeof(double));
        for (size_t i = n; i-- > 0;) {
            double sum = y[i];
            for (size_t k = i + 1; k < n; ++k) sum -= l[k * n + i] * x[k];
            x[i] = sum / l[i * n + i];
        }
        doubles_copy(out, x, n);
        free(y);
        free(x);
    }
    free(l);
    return ok;
}

bool cad_matn_solve_least_squares(const CadMatN *mat, const double *b, size_t bn, CadDoubles *out, double tol) {
    if (bn != mat->rows || mat->rows < mat->cols || mat->cols == 0) return false;
    const size_t m = mat->rows;
    const size_t n = mat->cols;
    double *a = (double *)xmalloc(xmul(m * n, sizeof(double)));
    memcpy(a, mat->a, m * n * sizeof(double));
    double *rhs = (double *)xmalloc(xmul(m, sizeof(double)));
    memcpy(rhs, b, m * sizeof(double));
    double *v = (double *)xmalloc(xmul(m, sizeof(double)));
    bool ok = true;
    // Householder QR in place: each reflector zeroes the sub-diagonal of
    // one column and is applied to the remaining columns and to the rhs.
    for (size_t k = 0; k < n; ++k) {
        double norm = 0.0;
        for (size_t i = k; i < m; ++i) norm += a[i * n + k] * a[i * n + k];
        norm = sqrt(norm);
        if (norm <= tol) {  // rank-deficient
            ok = false;
            break;
        }
        // Sign chosen to move *away* from the existing diagonal entry:
        // the opposite choice can cancel catastrophically when the column
        // is already nearly axis-aligned, which for a fitting matrix is
        // the common case rather than the exotic one.
        const double alpha = (a[k * n + k] > 0.0) ? -norm : norm;
        for (size_t i = k; i < m; ++i) v[i - k] = a[i * n + k];
        v[0] -= alpha;
        double v_norm_sq = 0.0;
        for (size_t i = 0; i < m - k; i++) v_norm_sq += v[i] * v[i];
        if (v_norm_sq <= tol * tol) {
            a[k * n + k] = alpha;
            continue;
        }
        for (size_t j = k; j < n; ++j) {
            double dot = 0.0;
            for (size_t i = k; i < m; ++i) dot += v[i - k] * a[i * n + j];
            const double factor = 2.0 * dot / v_norm_sq;
            for (size_t i = k; i < m; ++i) a[i * n + j] -= factor * v[i - k];
        }
        double dot_rhs = 0.0;
        for (size_t i = k; i < m; ++i) dot_rhs += v[i - k] * rhs[i];
        const double factor_rhs = 2.0 * dot_rhs / v_norm_sq;
        for (size_t i = k; i < m; ++i) rhs[i] -= factor_rhs * v[i - k];
    }
    if (ok) {
        double *x = (double *)xcalloc(n, sizeof(double));
        for (size_t i = n; i-- > 0;) {
            double sum = rhs[i];
            for (size_t j = i + 1; j < n; ++j) sum -= a[i * n + j] * x[j];
            if (fabs(a[i * n + i]) <= tol) {
                ok = false;
                break;
            }
            x[i] = sum / a[i * n + i];
        }
        if (ok) doubles_copy(out, x, n);
        free(x);
    }
    free(a);
    free(rhs);
    free(v);
    return ok;
}

// --- Singular value decomposition -------------------------------------

// One sweep of one-sided Jacobi over the columns of `a` (m x n, stored
// row-major), accumulating the right rotations into `v`. Returns the
// largest off-diagonality it found, so the caller can stop sweeping.
static double jacobi_sweep(double *a, double *v, size_t m, size_t n) {
    double worst = 0.0;
    for (size_t p = 0; p + 1 < n; ++p) {
        for (size_t q = p + 1; q < n; ++q) {
            double alpha = 0.0;
            double beta = 0.0;
            double gamma = 0.0;
            for (size_t i = 0; i < m; ++i) {
                const double ap = a[i * n + p];
                const double aq = a[i * n + q];
                alpha += ap * ap;
                beta += aq * aq;
                gamma += ap * aq;
            }
            if (alpha <= 0.0 || beta <= 0.0) continue;
            // The measure of how far these two columns are from being
            // orthogonal, scaled so it is comparable across columns of
            // very different lengths -- which is the whole point of the
            // one-sided form, and what gives the small singular values
            // their relative accuracy.
            const double off = fabs(gamma) / sqrt(alpha * beta);
            worst = std_max(worst, off);
            if (off <= 1e-15) continue;
            // The rotation that makes them orthogonal, in the stable
            // form (t from the smaller root of the quadratic, rather
            // than theta from an arctangent).
            const double zeta = (beta - alpha) / (2.0 * gamma);
            const double t =
                (zeta >= 0.0) ? 1.0 / (zeta + sqrt(1.0 + zeta * zeta)) : -1.0 / (-zeta + sqrt(1.0 + zeta * zeta));
            const double c = 1.0 / sqrt(1.0 + t * t);
            const double s = c * t;
            for (size_t i = 0; i < m; ++i) {
                const double ap = a[i * n + p];
                const double aq = a[i * n + q];
                a[i * n + p] = c * ap - s * aq;
                a[i * n + q] = s * ap + c * aq;
            }
            for (size_t i = 0; i < n; ++i) {
                const double vp = v[i * n + p];
                const double vq = v[i * n + q];
                v[i * n + p] = c * vp - s * vq;
                v[i * n + q] = s * vp + c * vq;
            }
        }
    }
    return worst;
}

typedef struct SigmaIndex {
    double sigma;
    size_t index;
} SigmaIndex;

static int sigma_descending(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const double x = ((const SigmaIndex *)a)->sigma, y = ((const SigmaIndex *)b)->sigma;
    return x > y ? -1 : (y > x ? 1 : 0);
}

// The decomposition for the m >= n case, which is all jacobi_sweep can do.
static void svd_tall(const CadMatN *a, CadMatN *u, CadDoubles *s, CadMatN *v) {
    const size_t m = a->rows;
    const size_t n = a->cols;
    double *work = (double *)xmalloc(xmul(m * n, sizeof(double)));
    memcpy(work, a->a, m * n * sizeof(double));
    double *right = (double *)xcalloc(n * n, sizeof(double));
    for (size_t i = 0; i < n; ++i) right[i * n + i] = 1.0;

    // Thirty sweeps is far more than convergence needs (it is quadratic
    // once the off-diagonality is small, and eight or so is typical); the
    // count is a guard against a pathological input, not a schedule.
    for (int sweep = 0; sweep < 30; ++sweep) {
        if (jacobi_sweep(work, right, m, n) <= 1e-15) break;
    }

    // The columns of the rotated matrix are now orthogonal; their norms
    // are the singular values and their normalisations are U. Sorted as
    // std::sort sorted them, so equal singular values keep its order.
    SigmaIndex *order = (SigmaIndex *)xmalloc(xmul(n, sizeof(SigmaIndex)));
    for (size_t j = 0; j < n; ++j) {
        double norm = 0.0;
        for (size_t i = 0; i < m; ++i) norm += work[i * n + j] * work[i * n + j];
        order[j].sigma = sqrt(norm);
        order[j].index = j;
    }
    sort_like_std(order, n, sizeof(SigmaIndex), sigma_descending, NULL);

    doubles_assign(s, n, 0.0);
    if (u != NULL) cad_matn_resize(u, m, n);
    if (v != NULL) cad_matn_resize(v, n, n);
    for (size_t k = 0; k < n; ++k) {
        const double sigma = order[k].sigma;
        const size_t j = order[k].index;
        s->items[k] = sigma;
        if (v != NULL) {
            for (size_t i = 0; i < n; ++i) *at(v, i, k) = right[i * n + j];
        }
        if (u != NULL) {
            // A zero singular value leaves the corresponding column of U
            // undetermined; it is left at zero rather than filled with a
            // made-up direction, since no caller here uses it and a
            // fabricated one would make U look orthogonal when it is not.
            if (sigma > 0.0) {
                for (size_t i = 0; i < m; ++i) *at(u, i, k) = work[i * n + j] / sigma;
            }
        }
    }
    free(order);
    free(work);
    free(right);
}

bool cad_svd(const CadMatN *a, CadMatN *u, CadDoubles *s, CadMatN *v) {
    if (a->rows == 0 || a->cols == 0) return false;
    if (a->rows >= a->cols) {
        svd_tall(a, u, s, v);
        return true;
    }
    // A wide matrix is decomposed through its transpose: A = U S V^T
    // gives A^T = V S U^T, so the two orthogonal factors simply swap.
    // A sketch is wide far more often than not -- that is what an
    // under-constrained sketch *is* -- so this is the usual path, not the
    // exceptional one.
    CadMatN t = CAD_MATN_INIT, tall_u = CAD_MATN_INIT, tall_v = CAD_MATN_INIT;
    cad_matn_transposed(a, &t);
    svd_tall(&t, &tall_u, s, &tall_v);
    cad_matn_free(&t);
    if (u != NULL) {
        cad_matn_free(u);
        *u = tall_v;
    } else {
        cad_matn_free(&tall_v);
    }
    if (v != NULL) {
        cad_matn_free(v);
        *v = tall_u;
    } else {
        cad_matn_free(&tall_u);
    }
    return true;
}

int cad_matrix_rank(const CadMatN *a, double relative_tolerance) {
    CadDoubles s = CAD_DOUBLES_INIT;
    if (!cad_svd(a, NULL, &s, NULL)) return -1;
    int rank = 0;
    if (s.len) {
        const double cutoff = s.items[0] * relative_tolerance;
        for (size_t k = 0; k < s.len; k++)
            if (s.items[k] > cutoff) ++rank;
    }
    array_free(&s);
    return rank;
}

int cad_null_space(const CadMatN *a, CadMatN *basis, double relative_tolerance) {
    cad_matn_free(basis);
    CadMatN v = CAD_MATN_INIT;
    CadDoubles s = CAD_DOUBLES_INIT;
    if (!cad_svd(a, NULL, &s, &v)) return -1;
    const size_t n = a->cols;
    basis->cols = n;
    const double cutoff = s.len == 0 ? 0.0 : s.items[0] * relative_tolerance;

    // The right singular vectors with a non-zero singular value. Those
    // are the ones the decomposition actually determines: a zero singular
    // value leaves its vector arbitrary, and for a wide matrix -- which
    // is what an under-constrained sketch always is -- it is not even
    // stored, because that decomposition is computed through the
    // transpose and the vectors in question are columns of the *other*
    // factor. So the null space is built as the orthogonal complement of
    // what is known, rather than read off what is not.
    double *range = (double *)xmalloc(xmul(n * (n ? n : 1), sizeof(double)));
    size_t range_count = 0;
    for (size_t k = 0; k < s.len && k < v.cols; ++k) {
        if (s.items[k] <= cutoff) continue;
        double *direction = range + range_count * n;
        for (size_t i = 0; i < n; i++) direction[i] = 0.0;
        for (size_t i = 0; i < n && i < v.rows; ++i) direction[i] = *at(&v, i, k);
        range_count++;
    }
    const size_t wanted = n - range_count;

    // Pivoted Gram-Schmidt on the coordinate axes: each round takes the
    // axis whose component orthogonal to everything found so far is
    // largest. Taking them in index order instead would eventually pick
    // an axis that is almost entirely spanned already, and normalising
    // its residual would amplify the rounding error in it into a
    // direction that is not quite in the null space.
    double *found = (double *)xmalloc(xmul(n * (n ? n : 1), sizeof(double)));
    size_t found_count = 0;
    bool *used = (bool *)xcalloc(n ? n : 1, sizeof(bool));
    double *candidate = (double *)xmalloc(xmul(n ? n : 1, sizeof(double)));
    double *best = (double *)xmalloc(xmul(n ? n : 1, sizeof(double)));
    while (found_count < wanted) {
        double best_norm = -1.0;
        size_t best_axis = 0;
        for (size_t axis = 0; axis < n; ++axis) {
            if (used[axis]) continue;
            for (size_t i = 0; i < n; i++) candidate[i] = 0.0;
            candidate[axis] = 1.0;
            // Twice, which is the standard cure for classical
            // Gram-Schmidt losing orthogonality on the first pass.
            for (int pass = 0; pass < 2; ++pass) {
                for (int set = 0; set < 2; set++) {
                    const double *vectors = set == 0 ? range : found;
                    const size_t count = set == 0 ? range_count : found_count;
                    for (size_t qi = 0; qi < count; qi++) {
                        const double *q = vectors + qi * n;
                        double dot = 0.0;
                        for (size_t i = 0; i < n; ++i) dot += candidate[i] * q[i];
                        for (size_t i = 0; i < n; ++i) candidate[i] -= dot * q[i];
                    }
                }
            }
            double norm = 0.0;
            for (size_t i = 0; i < n; i++) norm += candidate[i] * candidate[i];
            norm = sqrt(norm);
            if (norm > best_norm) {
                best_norm = norm;
                memcpy(best, candidate, n * sizeof(double));
                best_axis = axis;
            }
        }
        if (best_norm <= 1e-9) break;
        double *out = found + found_count * n;
        for (size_t i = 0; i < n; i++) out[i] = best[i] / best_norm;
        found_count++;
        used[best_axis] = true;
    }
    basis->rows = found_count;
    basis->a = found_count ? found : NULL;
    if (!found_count) free(found);
    free(range);
    free(used);
    free(candidate);
    free(best);
    cad_matn_free(&v);
    array_free(&s);
    return (int)found_count;
}

// ---------------------------------------------------------------------
// Root finding and minimization
// ---------------------------------------------------------------------

static CadSolveResult result_init(void) {
    const CadSolveResult r = CAD_SOLVE_RESULT_INIT;
    return r;
}

CadSolveResult cad_newton_bracketed(CadScalarDerivFn f, void *ctx, double a, double b, double *root,
                                    const CadSolveOptions *opt) {
    CadSolveResult res = result_init();
    double deriv_lo = 0.0;
    double deriv_hi = 0.0;
    const double f_lo = f(a, &deriv_lo, ctx);
    const double f_hi = f(b, &deriv_hi, ctx);
    if (f_lo == 0.0) {
        *root = a;
        res.status = CAD_SOLVE_CONVERGED;
        return res;
    }
    if (f_hi == 0.0) {
        *root = b;
        res.status = CAD_SOLVE_CONVERGED;
        return res;
    }
    if ((f_lo > 0.0) == (f_hi > 0.0)) {
        // No sign change: there may still be a root in here, but nothing
        // in this routine can guarantee finding it, and silently
        // returning one endpoint would be worse than saying so.
        res.status = CAD_SOLVE_DIVERGED;
        return res;
    }
    // Orient so that f(lo) < 0 < f(hi); every bracket update below then
    // reads the same way regardless of which end started negative.
    double lo = a;
    double hi = b;
    if (f_lo > 0.0) {
        lo = b;
        hi = a;
    }

    double x = 0.5 * (lo + hi);
    double step_prev = fabs(hi - lo);
    double step = step_prev;
    double deriv = 0.0;
    double fx = f(x, &deriv, ctx);
    for (int i = 0; i < opt->max_iterations; ++i) {
        res.iterations = i + 1;
        // Take a bisection step when the Newton step would leave the
        // bracket, or when it is not at least halving the interval every
        // two iterations. Without that second test a Newton iteration
        // near an inflection can creep inside the bracket forever.
        const bool newton_out_of_range = ((x - hi) * deriv - fx) * ((x - lo) * deriv - fx) > 0.0;
        const bool newton_too_slow = fabs(2.0 * fx) > fabs(step_prev * deriv);
        step_prev = step;
        if (newton_out_of_range || newton_too_slow) {
            step = 0.5 * (hi - lo);
            x = lo + step;
        } else {
            step = fx / deriv;
            x -= step;
        }
        if (fabs(step) < opt->x_tol) {
            *root = x;
            res.status = CAD_SOLVE_CONVERGED;
            res.residual = fabs(fx);
            return res;
        }
        fx = f(x, &deriv, ctx);
        if (fabs(fx) <= opt->f_tol) {
            *root = x;
            res.status = CAD_SOLVE_CONVERGED;
            res.residual = fabs(fx);
            return res;
        }
        if (fx < 0.0) {
            lo = x;
        } else {
            hi = x;
        }
    }
    *root = x;
    res.residual = fabs(fx);
    res.status = CAD_SOLVE_MAX_ITERATIONS;
    return res;
}

CadSolveResult cad_brent_root(CadScalarFn f, void *ctx, double a, double b, double *root, const CadSolveOptions *opt) {
    CadSolveResult res = result_init();
    double fa = f(a, ctx);
    double fb = f(b, ctx);
    if (fa == 0.0) {
        *root = a;
        res.status = CAD_SOLVE_CONVERGED;
        return res;
    }
    if (fb == 0.0) {
        *root = b;
        res.status = CAD_SOLVE_CONVERGED;
        return res;
    }
    if ((fa > 0.0) == (fb > 0.0)) {
        res.status = CAD_SOLVE_DIVERGED;
        return res;
    }
    double c = a;
    double fc = fa;
    double d = b - a;
    double e = d;
    for (int i = 0; i < opt->max_iterations; ++i) {
        res.iterations = i + 1;
        if ((fb > 0.0) == (fc > 0.0)) {
            c = a;
            fc = fa;
            d = b - a;
            e = d;
        }
        if (fabs(fc) < fabs(fb)) {
            a = b;
            b = c;
            c = a;
            fa = fb;
            fb = fc;
            fc = fa;
        }
        const double tol1 = 2.0 * CAD_EPS * fabs(b) + 0.5 * opt->x_tol;
        const double xm = 0.5 * (c - b);
        if (fabs(xm) <= tol1 || fb == 0.0) {
            *root = b;
            res.status = CAD_SOLVE_CONVERGED;
            res.residual = fabs(fb);
            return res;
        }
        if (fabs(e) >= tol1 && fabs(fa) > fabs(fb)) {
            // Inverse quadratic interpolation through (a,fa),(b,fb),(c,fc)
            // -- or plain secant when only two distinct points exist.
            const double s = fb / fa;
            double p = 0.0;
            double q = 0.0;
            if (a == c) {
                p = 2.0 * xm * s;
                q = 1.0 - s;
            } else {
                const double qq = fa / fc;
                const double r = fb / fc;
                p = s * (2.0 * xm * qq * (qq - r) - (b - a) * (r - 1.0));
                q = (qq - 1.0) * (r - 1.0) * (s - 1.0);
            }
            if (p > 0.0) q = -q;
            p = fabs(p);
            const double min1 = 3.0 * xm * q - fabs(tol1 * q);
            const double min2 = fabs(e * q);
            if (2.0 * p < std_min(min1, min2)) {
                e = d;
                d = p / q;
            } else {
                d = xm;
                e = d;
            }
        } else {
            d = xm;
            e = d;
        }
        a = b;
        fa = fb;
        if (fabs(d) > tol1) {
            b += d;
        } else {
            b += (xm > 0.0 ? tol1 : -tol1);
        }
        fb = f(b, ctx);
    }
    *root = b;
    res.residual = fabs(fb);
    res.status = CAD_SOLVE_MAX_ITERATIONS;
    return res;
}

CadSolveResult cad_brent_minimize(CadScalarFn f, void *ctx, double a, double b, double *arg_min, double *min_value,
                                  const CadSolveOptions *opt) {
    CadSolveResult res = result_init();
    // The golden ratio's conjugate, the fraction Brent's method falls back
    // to whenever the parabolic fit is not usable.
    const double kGolden = 0.3819660112501051;
    double x = a + kGolden * (b - a);
    double w = x;
    double v = x;
    double fx = f(x, ctx);
    double fw = fx;
    double fv = fx;
    double d = 0.0;
    double e = 0.0;
    for (int i = 0; i < opt->max_iterations; ++i) {
        res.iterations = i + 1;
        const double xm = 0.5 * (a + b);
        const double tol1 = sqrt(CAD_EPS) * fabs(x) + opt->x_tol;
        const double tol2 = 2.0 * tol1;
        if (fabs(x - xm) <= tol2 - 0.5 * (b - a)) {
            *arg_min = x;
            *min_value = fx;
            res.status = CAD_SOLVE_CONVERGED;
            res.residual = fx;
            return res;
        }
        bool use_golden = true;
        if (fabs(e) > tol1) {
            // Fit a parabola through (x,fx), (w,fw), (v,fv).
            const double r = (x - w) * (fx - fv);
            double q = (x - v) * (fx - fw);
            double p = (x - v) * q - (x - w) * r;
            q = 2.0 * (q - r);
            if (q > 0.0) p = -p;
            q = fabs(q);
            const double e_prev = e;
            e = d;
            // Accept the parabolic step only if it lands inside the
            // bracket and is less than half the step before last --
            // Brent's own guard against the fit walking off a flat region.
            if (fabs(p) < fabs(0.5 * q * e_prev) && p > q * (a - x) && p < q * (b - x)) {
                d = p / q;
                const double u_trial = x + d;
                if (u_trial - a < tol2 || b - u_trial < tol2) d = (xm > x ? tol1 : -tol1);
                use_golden = false;
            }
        }
        if (use_golden) {
            e = (x >= xm) ? (a - x) : (b - x);
            d = kGolden * e;
        }
        const double u = (fabs(d) >= tol1) ? (x + d) : (x + (d > 0.0 ? tol1 : -tol1));
        const double fu = f(u, ctx);
        if (fu <= fx) {
            if (u >= x) {
                a = x;
            } else {
                b = x;
            }
            v = w;
            fv = fw;
            w = x;
            fw = fx;
            x = u;
            fx = fu;
        } else {
            if (u < x) {
                a = u;
            } else {
                b = u;
            }
            if (fu <= fw || w == x) {
                v = w;
                fv = fw;
                w = u;
                fw = fu;
            } else if (fu <= fv || v == x || v == w) {
                v = u;
                fv = fu;
            }
        }
    }
    *arg_min = x;
    *min_value = fx;
    res.residual = fx;
    res.status = CAD_SOLVE_MAX_ITERATIONS;
    return res;
}

CadSolveResult cad_newton_solve(CadResidualFn residual_and_jacobian, void *ctx, CadDoubles *x,
                                const CadSolveOptions *opt) {
    CadSolveResult res = result_init();
    const size_t n = x->len;
    if (n == 0) {
        res.status = CAD_SOLVE_CONVERGED;
        return res;
    }
    CadDoubles r = CAD_DOUBLES_INIT, neg_r = CAD_DOUBLES_INIT, dx = CAD_DOUBLES_INIT;
    doubles_assign(&r, n, 0.0);
    CadMatN j = CAD_MATN_INIT;
    cad_matn_resize(&j, n, n);
    res.status = CAD_SOLVE_MAX_ITERATIONS;
    for (int it = 0; it < opt->max_iterations; ++it) {
        res.iterations = it + 1;
        cad_matn_fill(&j, 0.0);
        residual_and_jacobian(x->items, x->len, &r, &j, ctx);
        double r_norm = 0.0;
        for (size_t i = 0; i < r.len; i++) r_norm += r.items[i] * r.items[i];
        r_norm = sqrt(r_norm);
        res.residual = r_norm;
        if (r_norm <= opt->f_tol) {
            res.status = CAD_SOLVE_CONVERGED;
            break;
        }
        doubles_assign(&neg_r, n, 0.0);
        for (size_t i = 0; i < n; ++i) neg_r.items[i] = -r.items[i];
        if (!cad_matn_solve_lu(&j, neg_r.items, neg_r.len, &dx, 1e-14)) {
            res.status = CAD_SOLVE_SINGULAR;
            break;
        }
        double dx_norm = 0.0;
        for (size_t i = 0; i < n; ++i) {
            x->items[i] += dx.items[i];
            dx_norm += dx.items[i] * dx.items[i];
        }
        if (sqrt(dx_norm) <= opt->x_tol) {
            res.status = CAD_SOLVE_CONVERGED;
            break;
        }
    }
    array_free(&r);
    array_free(&neg_r);
    array_free(&dx);
    cad_matn_free(&j);
    return res;
}

static double sum_of_squares(const CadDoubles *v) {
    double s = 0.0;
    for (size_t i = 0; i < v->len; i++) s += v->items[i] * v->items[i];
    return s;
}

CadSolveResult cad_levenberg_marquardt(CadResidualFn residual_and_jacobian, void *ctx, CadDoubles *x,
                                       size_t residual_count, const CadSolveOptions *opt, double lambda0) {
    CadSolveResult res = result_init();
    const size_t n = x->len;
    const size_t m = residual_count;
    if (n == 0 || m == 0) {
        res.status = CAD_SOLVE_CONVERGED;
        return res;
    }
    CadDoubles r = CAD_DOUBLES_INIT, jtr = CAD_DOUBLES_INIT, dx = CAD_DOUBLES_INIT, trial = CAD_DOUBLES_INIT,
               trial_r = CAD_DOUBLES_INIT;
    doubles_assign(&r, m, 0.0);
    CadMatN jac = CAD_MATN_INIT, jt = CAD_MATN_INIT, jtj = CAD_MATN_INIT, damped = CAD_MATN_INIT,
            trial_j = CAD_MATN_INIT;
    cad_matn_resize(&jac, m, n);

    cad_matn_fill(&jac, 0.0);
    residual_and_jacobian(x->items, x->len, &r, &jac, ctx);
    double current_cost = sum_of_squares(&r);
    double lambda = lambda0;
    bool done = false;

    for (int it = 0; it < opt->max_iterations && !done; ++it) {
        res.iterations = it + 1;
        res.residual = sqrt(current_cost);
        if (res.residual <= opt->f_tol) {
            res.status = CAD_SOLVE_CONVERGED;
            done = true;
            break;
        }
        // Normal equations: (JtJ + lambda*diag(JtJ)) dx = -Jt r.
        cad_matn_transposed(&jac, &jt);
        cad_matn_mul(&jt, &jac, &jtj);
        cad_matn_mul_vec(&jt, r.items, r.len, &jtr);
        for (size_t i = 0; i < n; ++i) jtr.items[i] = -jtr.items[i];

        bool stepped = false;
        // The largest curvature in the problem, used below to put a floor
        // under the damping.
        double largest_diagonal = 0.0;
        for (size_t i = 0; i < n; ++i) largest_diagonal = std_max(largest_diagonal, *at(&jtj, i, i));
        const double damping_floor = (largest_diagonal > 0.0) ? largest_diagonal * 1e-6 : 1.0;
        // Inner loop: raise the damping until the damped system is both
        // solvable and actually reduces the cost. Bounded so a hopeless
        // problem terminates rather than spinning -- at lambda this large
        // the step is numerically zero anyway.
        for (int inner = 0; inner < 32 && lambda < 1e14; ++inner) {
            cad_matn_copy(&damped, &jtj);
            for (size_t i = 0; i < n; ++i) {
                // Marquardt's scaling: damp each parameter in proportion
                // to its own curvature, so the step is invariant to the
                // units the parameters happen to be measured in.
                //
                // With a floor, because scaling by a parameter's *own*
                // curvature leaves a nearly flat direction almost
                // undamped, and the Gauss-Newton step along such a
                // direction is enormous -- gradient over curvature, with
                // a curvature of nothing. A sketch's construction line,
                // whose length no constraint depends on except through a
                // second-order term, was stretched from ten units to
                // fourteen hundred that way; the residual was not much
                // worse for it, which is exactly why nothing pushed back.
                // Flooring the damping at a fraction of the largest
                // curvature keeps those directions where they were,
                // which for an under-constrained problem -- the normal
                // state of a sketch -- is the only sensible answer.
                *at(&damped, i, i) += lambda * std_max(*at(&jtj, i, i), damping_floor);
            }
            if (!cad_matn_solve_cholesky(&damped, jtr.items, jtr.len, &dx, 1e-14)) {
                lambda *= 10.0;
                continue;
            }
            doubles_copy(&trial, x->items, x->len);
            double dx_norm = 0.0;
            for (size_t i = 0; i < n; ++i) {
                trial.items[i] += dx.items[i];
                dx_norm += dx.items[i] * dx.items[i];
            }
            dx_norm = sqrt(dx_norm);
            doubles_assign(&trial_r, m, 0.0);
            cad_matn_resize(&trial_j, m, n);
            residual_and_jacobian(trial.items, trial.len, &trial_r, &trial_j, ctx);
            const double trial_cost = sum_of_squares(&trial_r);
            if (trial_cost < current_cost) {
                doubles_copy(x, trial.items, trial.len);
                doubles_copy(&r, trial_r.items, trial_r.len);
                cad_matn_copy(&jac, &trial_j);
                current_cost = trial_cost;
                lambda = std_max(lambda * 0.1, 1e-14);
                stepped = true;
                if (dx_norm <= opt->x_tol) {
                    res.residual = sqrt(current_cost);
                    res.status = CAD_SOLVE_CONVERGED;
                    done = true;
                }
                break;
            }
            lambda *= 10.0;
        }
        if (done) break;
        if (!stepped) {
            // No damping value produced an improvement: this is a genuine
            // local minimum of the least-squares cost, which for an
            // over-constrained sketch is the right answer and not a
            // failure -- so the residual is reported and the caller
            // decides whether it is small enough to call solved.
            res.residual = sqrt(current_cost);
            res.status = (res.residual <= opt->f_tol) ? CAD_SOLVE_CONVERGED : CAD_SOLVE_MAX_ITERATIONS;
            done = true;
            break;
        }
    }
    if (!done) {
        res.residual = sqrt(current_cost);
        res.status = CAD_SOLVE_MAX_ITERATIONS;
    }
    array_free(&r);
    array_free(&jtr);
    array_free(&dx);
    array_free(&trial);
    array_free(&trial_r);
    cad_matn_free(&jac);
    cad_matn_free(&jt);
    cad_matn_free(&jtj);
    cad_matn_free(&damped);
    cad_matn_free(&trial_j);
    return res;
}

// ---------------------------------------------------------------------
// Quadrature
// ---------------------------------------------------------------------

// Shared by every Gauss-Legendre consumer: rules are computed once per
// order and published with a compare-and-swap, so mep-fem's worker
// threads never contend for them and never lock on a path taken once per
// element. (The C++ kept a thread_local cache per thread; the rules are a
// pure function of the order, so one shared copy gives the same numbers.)
// Orders past the table are computed on each call.
#define GL_CACHED_ORDERS 128
static AtomicInt g_gl_rules[GL_CACHED_ORDERS];  // (intptr_t) of 2n doubles: nodes, then weights

static void compute_gl_rule(int n, double *nodes, double *weights) {
    const size_t count = (size_t)n;
    for (size_t i = 0; i < count; i++) nodes[i] = weights[i] = 0.0;
    // Only half the roots are computed: they are symmetric about 0,
    // and computing both halves independently would let round-off
    // break that symmetry, which shows up downstream as a quadrature
    // rule that integrates odd functions to something other than zero.
    const size_t half = (count + 1) / 2;
    for (size_t i = 0; i < half; ++i) {
        // Chebyshev-like starting guess; accurate enough that Newton
        // converges in three or four iterations for every order.
        double x = cos(CAD_PI * ((double)i + 0.75) / ((double)n + 0.5));
        double deriv = 0.0;
        for (int iter = 0; iter < 100; ++iter) {
            const double p = legendre_p(n, x, &deriv);
            const double dx = p / deriv;
            x -= dx;
            if (fabs(dx) <= 1e-15) break;
        }
        legendre_p(n, x, &deriv);
        const double w = 2.0 / ((1.0 - x * x) * deriv * deriv);
        nodes[i] = -x;
        nodes[count - 1 - i] = x;
        weights[i] = w;
        weights[count - 1 - i] = w;
    }
}

// The cached rule of order n (1 <= n < GL_CACHED_ORDERS): n nodes, then n weights.
static const double *cached_gl_rule(int n) {
    AtomicInt *slot = &g_gl_rules[n];
    int64_t have = atomic_int_load(slot);
    if (have != 0) return (const double *)(intptr_t)have;
    double *rule = (double *)xmalloc(xmul(2 * (size_t)n, sizeof(double)));
    compute_gl_rule(n, rule, rule + n);
    int64_t expected = 0;
    if (atomic_int_cas(slot, &expected, (int64_t)(intptr_t)rule)) return rule;
    free(rule);  // another thread published the same numbers first
    return (const double *)(intptr_t)expected;
}

void cad_gauss_legendre_rule(int n, CadDoubles *nodes, CadDoubles *weights) {
    if (n < 1) {
        nodes->len = 0;
        weights->len = 0;
        return;
    }
    const size_t count = (size_t)n;
    if (n < GL_CACHED_ORDERS) {
        const double *rule = cached_gl_rule(n);
        doubles_copy(nodes, rule, count);
        doubles_copy(weights, rule + count, count);
        return;
    }
    doubles_assign(nodes, count, 0.0);
    doubles_assign(weights, count, 0.0);
    compute_gl_rule(n, nodes->items, weights->items);
}

double cad_gauss_legendre(CadScalarFn f, void *ctx, double a, double b, int n) {
    const double *nodes = NULL, *weights = NULL;
    double *uncached = NULL;
    size_t count = 0;
    if (n >= 1 && n < GL_CACHED_ORDERS) {
        nodes = cached_gl_rule(n);
        count = (size_t)n;
        weights = nodes + count;
    } else if (n >= GL_CACHED_ORDERS) {
        count = (size_t)n;
        uncached = (double *)xmalloc(xmul(2 * count, sizeof(double)));
        compute_gl_rule(n, uncached, uncached + count);
        nodes = uncached;
        weights = uncached + count;
    }
    const double half = 0.5 * (b - a);
    const double mid = 0.5 * (a + b);
    double sum = 0.0;
    for (size_t i = 0; i < count; ++i) sum += weights[i] * f(mid + half * nodes[i], ctx);
    free(uncached);
    return sum * half;
}

double cad_adaptive_quadrature(CadScalarFn f, void *ctx, double a, double b, double abs_tol, int max_depth,
                               double *out_error) {
    double error = 0.0;
    const double result = adaptive_quadrature_rec(f, ctx, a, b, abs_tol, 0, max_depth, &error);
    if (out_error != NULL) *out_error = error;
    return result;
}
