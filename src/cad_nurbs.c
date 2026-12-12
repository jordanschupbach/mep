#include "cad_nurbs.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"

static size_t Idx(int i) { return (size_t)i; }
static int imin(int a, int b) { return (b < a) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }

static CadVec4 v4(double x, double y, double z, double w) {
    CadVec4 r = {x, y, z, w};
    return r;
}
static const CadVec4 kZero4 = {0.0, 0.0, 0.0, 0.0};

static void doubles_assign(CadDoubles *d, size_t n, double v) {
    array_reserve(d, n ? n : 1);
    for (size_t i = 0; i < n; i++) d->items[i] = v;
    d->len = n;
}
static void doubles_copy(CadDoubles *d, const double *src, size_t n) {
    array_reserve(d, n ? n : 1);
    if (n) memmove(d->items, src, n * sizeof(double));
    d->len = n;
}
static void vec4s_assign(CadVec4s *d, size_t n, CadVec4 v) {
    array_reserve(d, n ? n : 1);
    for (size_t i = 0; i < n; i++) d->items[i] = v;
    d->len = n;
}
static void vec4s_copy(CadVec4s *d, const CadVec4 *src, size_t n) {
    array_reserve(d, n ? n : 1);
    if (n) memmove(d->items, src, n * sizeof(CadVec4));
    d->len = n;
}
// Moves `src` into `dst` (freeing what dst held), as a std::vector move.
static void doubles_move(CadDoubles *dst, CadDoubles *src) {
    array_free(dst);
    *dst = *src;
    src->items = NULL;
    src->len = src->cap = 0;
}
static void vec4s_move(CadVec4s *dst, CadVec4s *src) {
    array_free(dst);
    *dst = *src;
    src->items = NULL;
    src->len = src->cap = 0;
}

// Binomial coefficients, cached up to a degree far beyond anything a real
// NURBS uses. Needed by the rational derivative formulas, which are the
// only place in this file where a combinatorial factor appears.
#define BINOMIAL_MAX 40
static double g_binomial[BINOMIAL_MAX + 1][BINOMIAL_MAX + 1];

static void fill_binomial(void) {
    for (int i = 0; i <= BINOMIAL_MAX; ++i) {
        g_binomial[i][0] = 1.0;
        for (int j = 1; j <= i; ++j) g_binomial[i][j] = (j == i) ? 1.0 : g_binomial[i - 1][j - 1] + g_binomial[i - 1][j];
        for (int j = i + 1; j <= BINOMIAL_MAX; ++j) g_binomial[i][j] = 0.0;
    }
}

static double binomial(int n, int k) {
    if (k < 0 || k > n) return 0.0;
    static Once once = ONCE_INIT;
    once_run(&once, fill_binomial);
    if (n > BINOMIAL_MAX) return 0.0;
    return g_binomial[n][k];
}

static double distance4d(CadVec4 a, CadVec4 b) {
    const double dx = a.x - b.x;
    const double dy = a.y - b.y;
    const double dz = a.z - b.z;
    const double dw = a.w - b.w;
    return sqrt(dx * dx + dy * dy + dz * dz + dw * dw);
}

// Banded Gaussian elimination without pivoting, for the interpolation
// system in InterpolateCurve. The collocation matrix of a B-spline basis
// at its own averaged parameters is banded (half-bandwidth `degree`) and
// totally positive, which means it is non-singular and diagonally
// dominant enough that pivoting is provably unnecessary -- the standard
// result behind every B-spline interpolation routine. Using a dense
// solver here instead would be O(n^3) and would make interpolating the
// few thousand points that an intersection curve produces (Part C.3)
// impractical for no reason.
//
// `a` is n x n stored densely but only accessed within the band.
static bool solve_banded(double *a, int n, int bandwidth, CadVec4 *rhs) {
    for (int k = 0; k < n; ++k) {
        const double pivot = a[Idx(k * n + k)];
        if (fabs(pivot) < 1e-300) return false;
        const int last = imin(n - 1, k + bandwidth);
        for (int i = k + 1; i <= last; ++i) {
            const double factor = a[Idx(i * n + k)] / pivot;
            if (factor == 0.0) continue;
            const int last_col = imin(n - 1, k + bandwidth);
            for (int j = k; j <= last_col; ++j) a[Idx(i * n + j)] -= factor * a[Idx(k * n + j)];
            rhs[i] = cad_v4_sub(rhs[i], cad_v4_scale(rhs[k], factor));
        }
    }
    for (int i = n; i-- > 0;) {
        CadVec4 sum = rhs[i];
        const int last = imin(n - 1, i + bandwidth);
        for (int j = i + 1; j <= last; ++j) sum = cad_v4_sub(sum, cad_v4_scale(rhs[j], a[Idx(i * n + j)]));
        rhs[i] = cad_v4_div(sum, a[Idx(i * n + i)]);
    }
    return true;
}

// Small scratch arrays: on the stack for any degree a real model has, on
// the heap past that.
#define SCRATCH 32
typedef struct Scratch {
    double fixed[SCRATCH];
    double *p;
} Scratch;
static double *scratch_get(Scratch *s, size_t n) {
    s->p = n <= SCRATCH ? s->fixed : (double *)xcalloc(n, sizeof(double));
    if (n <= SCRATCH) memset(s->fixed, 0, sizeof s->fixed);
    return s->p;
}
static void scratch_free(Scratch *s) {
    if (s->p != s->fixed) free(s->p);
}

// ---------------------------------------------------------------------
// Knot vectors
// ---------------------------------------------------------------------

bool cad_nurbs_validate_knots(const double *knots, size_t knot_count, int degree, int control_point_count,
                              Str *error) {
    str_clear(error);
    if (degree < 1) {
        str_append_cstr(error, "degree must be at least 1");
        return false;
    }
    if (control_point_count < degree + 1) {
        str_appendf(error, "a degree-%d curve needs at least %d control points, got %d", degree, degree + 1,
                    control_point_count);
        return false;
    }
    const size_t expected = (size_t)(control_point_count + degree + 1);
    if (knot_count != expected) {
        str_appendf(error, "knot vector must have control_point_count + degree + 1 = %zu entries, got %zu", expected,
                    knot_count);
        return false;
    }
    for (size_t i = 1; i < knot_count; ++i) {
        if (knots[i] < knots[i - 1]) {
            str_appendf(error, "knot vector is not non-decreasing at index %zu", i);
            return false;
        }
    }
    if (!(knots[knot_count - 1] > knots[0])) {
        str_append_cstr(error, "knot vector spans an empty parameter range");
        return false;
    }
    // Interior multiplicity above `degree` would disconnect the curve.
    // The end knots are allowed degree+1 (that is what "clamped" means),
    // so the scan runs strictly between them.
    size_t i = 0;
    while (i < knot_count) {
        size_t j = i;
        while (j < knot_count && knots[j] == knots[i]) ++j;
        if (j == i) {
            // A NaN, which equals nothing (HEAD looped here for ever). The
            // ends were refused above, so it is an interior knot.
            str_appendf(error, "knot %zu is not a number", i);
            return false;
        }
        const int multiplicity = (int)(j - i);
        const bool at_start = (i == 0);
        const bool at_end = (j == knot_count);
        const int limit = (at_start || at_end) ? degree + 1 : degree;
        if (multiplicity > limit) {
            str_appendf(error, "knot %f has multiplicity %d, above the limit of %d%s", knots[i], multiplicity, limit,
                        at_start || at_end ? " for an end knot" : " for an interior knot");
            return false;
        }
        i = j;
    }
    return true;
}

void cad_nurbs_clamped_uniform_knots(int degree, int control_point_count, CadDoubles *out) {
    out->len = 0;
    if (degree < 1 || control_point_count < degree + 1) return;
    const int total = control_point_count + degree + 1;
    doubles_assign(out, Idx(total), 0.0);
    double *knots = out->items;
    const int interior = control_point_count - degree - 1;
    for (int i = 0; i <= degree; ++i) knots[i] = 0.0;
    for (int i = 1; i <= interior; ++i) knots[degree + i] = (double)i / (double)(interior + 1);
    for (int i = 0; i <= degree; ++i) knots[total - 1 - i] = 1.0;
}

bool cad_nurbs_is_clamped(const double *knots, size_t knot_count, int degree) {
    if (knot_count < (size_t)(2 * (degree + 1))) return false;
    for (int i = 1; i <= degree; ++i) {
        if (knots[i] != knots[0]) return false;
        if (knots[knot_count - 1 - Idx(i)] != knots[knot_count - 1]) return false;
    }
    return true;
}

void cad_nurbs_knot_domain(const double *knots, size_t knot_count, int degree, int control_point_count,
                           double *out_lo, double *out_hi) {
    if (knot_count == 0) {
        *out_lo = 0.0;
        *out_hi = 0.0;
        return;
    }
    *out_lo = knots[Idx(imin(degree, (int)knot_count - 1))];
    *out_hi = knots[Idx(imin(control_point_count, (int)knot_count - 1))];
}

void cad_nurbs_interior_knots(const double *knots, size_t knot_count, int degree, int control_point_count,
                              CadKnotSpans *out) {
    out->len = 0;
    double lo = 0.0;
    double hi = 0.0;
    cad_nurbs_knot_domain(knots, knot_count, degree, control_point_count, &lo, &hi);
    size_t i = 0;
    while (i < knot_count) {
        size_t j = i;
        while (j < knot_count && knots[j] == knots[i]) ++j;
        if (j == i) j = i + 1;  // a NaN equals nothing, itself included (HEAD looped for ever)
        if (knots[i] > lo && knots[i] < hi) {
            const CadKnotSpan span = {knots[i], (int)(j - i)};
            array_push(out, span);
        }
        i = j;
    }
}

// ---------------------------------------------------------------------
// Basis functions
// ---------------------------------------------------------------------

int cad_nurbs_find_span(int degree, const double *knots, size_t knot_count, double u, int control_point_count) {
    const int n = control_point_count - 1;
    if (degree < 0 || n < degree || knot_count < (size_t)(n + degree + 2)) return -1;
    // The domain's upper endpoint belongs to the last non-empty span. Without
    // this special case a binary search for u == knots[n+1] runs off the end,
    // and evaluating a curve at its own endpoint is not an edge case -- it is
    // what every tessellator does first.
    if (u >= knots[n + 1]) return n;
    if (u <= knots[degree]) return degree;
    int low = degree;
    int high = n + 1;
    int mid = (low + high) / 2;
    while (u < knots[mid] || u >= knots[mid + 1]) {
        if (u < knots[mid]) {
            high = mid;
        } else {
            low = mid;
        }
        mid = (low + high) / 2;
    }
    return mid;
}

void cad_nurbs_basis(int span, double u, int degree, const double *knots, double *out) {
    // A2.2. The recurrence is arranged so no division by zero can occur:
    // `right[r+1] + left[j-r]` is a knot *difference* that is provably
    // positive for every term the algorithm actually touches, which is why
    // the textbook formulation never needs the 0/0 guard the naive
    // Cox-de Boor recurrence does.
    Scratch sl, sr;
    double *left = scratch_get(&sl, Idx(degree + 1));
    double *right = scratch_get(&sr, Idx(degree + 1));
    out[0] = 1.0;
    for (int j = 1; j <= degree; ++j) {
        left[j] = u - knots[span + 1 - j];
        right[j] = knots[span + j] - u;
        double saved = 0.0;
        for (int r = 0; r < j; ++r) {
            const double denominator = right[r + 1] + left[j - r];
            const double temp = out[r] / denominator;
            out[r] = saved + right[r + 1] * temp;
            saved = left[j - r] * temp;
        }
        out[j] = saved;
    }
    scratch_free(&sl);
    scratch_free(&sr);
}

void cad_nurbs_basis_derivatives(int span, double u, int degree, int max_derivative, const double *knots,
                                 CadDoubles *out) {
    // A2.3.
    const size_t cols = Idx(degree + 1);
    doubles_assign(out, Idx(max_derivative + 1) * cols, 0.0);
    double *o = out->items;
#define OUT(k, j) o[Idx(k) * cols + Idx(j)]
    double *ndu = (double *)xcalloc(cols * cols, sizeof(double));
#define NDU(a, b) ndu[Idx(a) * cols + Idx(b)]
    double *left = (double *)xcalloc(cols, sizeof(double));
    double *right = (double *)xcalloc(cols, sizeof(double));
    NDU(0, 0) = 1.0;
    for (int j = 1; j <= degree; ++j) {
        left[j] = u - knots[span + 1 - j];
        right[j] = knots[span + j] - u;
        double saved = 0.0;
        for (int r = 0; r < j; ++r) {
            // Lower triangle holds the knot differences, upper the basis
            // values -- one array doing two jobs, as the book has it.
            NDU(j, r) = right[r + 1] + left[j - r];
            const double temp = NDU(r, j - 1) / NDU(j, r);
            NDU(r, j) = saved + right[r + 1] * temp;
            saved = left[j - r] * temp;
        }
        NDU(j, j) = saved;
    }
    for (int j = 0; j <= degree; ++j) OUT(0, j) = NDU(j, degree);

    double *a = (double *)xcalloc(2 * cols, sizeof(double));
#define A(s, j) a[Idx(s) * cols + Idx(j)]
    for (int r = 0; r <= degree; ++r) {
        int s1 = 0;
        int s2 = 1;
        A(0, 0) = 1.0;
        for (int k = 1; k <= max_derivative; ++k) {
            double d = 0.0;
            const int rk = r - k;
            const int pk = degree - k;
            if (r >= k) {
                A(s2, 0) = A(s1, 0) / NDU(pk + 1, rk);
                d = A(s2, 0) * NDU(rk, pk);
            }
            const int j1 = (rk >= -1) ? 1 : -rk;
            const int j2 = (r - 1 <= pk) ? (k - 1) : (degree - r);
            for (int j = j1; j <= j2; ++j) {
                A(s2, j) = (A(s1, j) - A(s1, j - 1)) / NDU(pk + 1, rk + j);
                d += A(s2, j) * NDU(rk + j, pk);
            }
            if (r <= pk) {
                A(s2, k) = -A(s1, k - 1) / NDU(pk + 1, r);
                d += A(s2, k) * NDU(r, pk);
            }
            OUT(k, r) = d;
            const int tmp = s1;
            s1 = s2;
            s2 = tmp;
        }
    }
    // The factor p!/(p-k)!, accumulated rather than computed per term.
    int factor = degree;
    for (int k = 1; k <= max_derivative; ++k) {
        for (int j = 0; j <= degree; ++j) OUT(k, j) *= (double)factor;
        factor *= (degree - k);
    }
#undef A
#undef NDU
#undef OUT
    free(ndu);
    free(left);
    free(right);
    free(a);
}

double cad_nurbs_basis_direct(int i, int degree, const double *knots, size_t knot_count, double u) {
    // The Cox-de Boor recurrence, evaluated literally. Exponential in
    // `degree` and written for clarity rather than speed -- it exists to
    // be an independent check on BasisFunctions above, so it deliberately
    // shares no code with it.
    const int m = (int)knot_count - 1;
    if (i < 0 || i + degree + 1 > m) return 0.0;
    if (degree == 0) {
        // The half-open convention, with the domain's right endpoint
        // included in the last non-empty span so the basis still sums to
        // one there.
        if (u >= knots[i] && u < knots[i + 1]) return 1.0;
        if (u == knots[m] && knots[i] <= u && u < knots[m]) return 1.0;
        // Right endpoint: belongs to the last span with non-zero width.
        if (u == knots[m] && knots[i] < knots[i + 1] && knots[i + 1] == knots[m]) return 1.0;
        return 0.0;
    }
    // 0/0 is defined to be 0 here, the standard convention that makes
    // repeated knots work.
    const double left_denominator = knots[i + degree] - knots[i];
    const double right_denominator = knots[i + degree + 1] - knots[i + 1];
    double result = 0.0;
    if (left_denominator > 0.0) {
        result += (u - knots[i]) / left_denominator * cad_nurbs_basis_direct(i, degree - 1, knots, knot_count, u);
    }
    if (right_denominator > 0.0) {
        result += (knots[i + degree + 1] - u) / right_denominator *
                  cad_nurbs_basis_direct(i + 1, degree - 1, knots, knot_count, u);
    }
    return result;
}

// ---------------------------------------------------------------------
// Evaluation
// ---------------------------------------------------------------------

CadVec4 cad_nurbs_curve_point(int degree, const double *knots, size_t knot_count, const CadVec4 *control,
                              size_t control_count, double u) {
    const int count = (int)control_count;
    const int span = cad_nurbs_find_span(degree, knots, knot_count, u, count);
    if (span < 0) return kZero4;
    Scratch sb;
    double *basis = scratch_get(&sb, Idx(degree + 1));
    cad_nurbs_basis(span, u, degree, knots, basis);
    CadVec4 point = kZero4;
    for (int i = 0; i <= degree; ++i) point = cad_v4_add(point, cad_v4_scale(control[span - degree + i], basis[i]));
    scratch_free(&sb);
    return point;
}

void cad_nurbs_curve_derivatives(int degree, const double *knots, size_t knot_count, const CadVec4 *control,
                                 size_t control_count, double u, int max_derivative, CadVec4s *out) {
    // A3.2.
    vec4s_assign(out, Idx(max_derivative + 1), kZero4);
    const int count = (int)control_count;
    const int span = cad_nurbs_find_span(degree, knots, knot_count, u, count);
    if (span < 0) return;
    // Derivatives above the degree are identically zero: the curve is a
    // piecewise polynomial of that degree and nothing more.
    const int computed = imin(max_derivative, degree);
    CadDoubles derivatives = CAD_DOUBLES_INIT;
    cad_nurbs_basis_derivatives(span, u, degree, computed, knots, &derivatives);
    const size_t cols = Idx(degree + 1);
    for (int k = 0; k <= computed; ++k) {
        CadVec4 sum = kZero4;
        for (int j = 0; j <= degree; ++j) {
            sum = cad_v4_add(sum, cad_v4_scale(control[span - degree + j], derivatives.items[Idx(k) * cols + Idx(j)]));
        }
        out->items[k] = sum;
    }
    array_free(&derivatives);
}

void cad_nurbs_rational_derivatives(const CadVec4 *homogeneous, size_t count, int max_derivative, CadVec3s *out) {
    // A4.2. The quotient rule, applied repeatedly: if C(u) = A(u)/w(u)
    // then
    //     C^(k) = (A^(k) - sum_{i=1..k} binom(k,i) w^(i) C^(k-i)) / w
    // Every lower-order derivative feeds forward, which is exactly why
    // the projection of the homogeneous derivative is not the answer --
    // that would be the i=0 term alone.
    array_reserve(out, Idx(max_derivative + 1) ? Idx(max_derivative + 1) : 1);
    out->len = Idx(max_derivative + 1);
    for (size_t i = 0; i < out->len; i++) out->items[i] = cad_v3(0.0, 0.0, 0.0);
    if (count == 0) return;
    const double w0 = homogeneous[0].w;
    if (w0 == 0.0) return;
    const int available = (int)count - 1;
    for (int k = 0; k <= max_derivative; ++k) {
        CadVec3 value = (k <= available) ? cad_v4_weighted(homogeneous[k]) : cad_v3(0.0, 0.0, 0.0);
        for (int i = 1; i <= k; ++i) {
            const double wi = (i <= available) ? homogeneous[i].w : 0.0;
            value = cad_v3_sub(value, cad_v3_scale(out->items[k - i], binomial(k, i) * wi));
        }
        out->items[k] = cad_v3_div(value, w0);
    }
}

// ---------------------------------------------------------------------
// Shape-preserving operations
// ---------------------------------------------------------------------

bool cad_nurbs_insert_knot(int degree, CadDoubles *knots, CadVec4s *control, double u, int multiplicity) {
    // A5.1.
    if (multiplicity <= 0) return true;
    const int np = (int)control->len - 1;
    const int mp = (int)knots->len - 1;
    const int span = cad_nurbs_find_span(degree, knots->items, knots->len, u, np + 1);
    if (span < 0) return false;
    double lo = 0.0;
    double hi = 0.0;
    cad_nurbs_knot_domain(knots->items, knots->len, degree, np + 1, &lo, &hi);
    if (u < lo || u > hi) return false;

    // Existing multiplicity of u.
    int s = 0;
    for (size_t i = 0; i < knots->len; ++i) {
        if (knots->items[i] == u) ++s;
    }
    // Inserting past multiplicity `degree` would break the curve into
    // disconnected pieces; clamp rather than refuse, since callers
    // (SplitCurve in particular) legitimately ask for "as much as
    // possible".
    const int r = imin(multiplicity, degree - s);
    if (r <= 0) return true;

    const int k = span;
    const double *uk = knots->items;
    const CadVec4 *pw = control->items;
    // Sizes, carefully: `mp` and `np` are the last *indices* of the knot
    // and control arrays, not their lengths, so the new arrays run
    // 0..mp+r and 0..np+r -- that is mp+r+1 and np+r+1 entries. Allocating
    // one more than that leaves a zero control point on the end, which
    // evaluates correctly everywhere (nothing references it) and so hides
    // from any check that only compares curve points.
    CadDoubles new_knots = CAD_DOUBLES_INIT;
    CadVec4s new_control = {NULL, 0, 0};
    doubles_assign(&new_knots, Idx(mp + r + 1), 0.0);
    vec4s_assign(&new_control, Idx(np + r + 1), kZero4);
    double *nk = new_knots.items;
    CadVec4 *nc = new_control.items;

    for (int i = 0; i <= k; ++i) nk[i] = uk[i];
    for (int i = 1; i <= r; ++i) nk[k + i] = u;
    for (int i = k + 1; i <= mp; ++i) nk[i + r] = uk[i];

    for (int i = 0; i <= k - degree; ++i) nc[i] = pw[i];
    for (int i = k - s; i <= np; ++i) nc[i + r] = pw[i];

    CadVec4 *temp = (CadVec4 *)xcalloc(Idx(degree - s + 1), sizeof(CadVec4));
    for (int i = 0; i <= degree - s; ++i) temp[i] = pw[k - degree + i];

    int l = 0;
    for (int j = 1; j <= r; ++j) {
        l = k - degree + j;
        for (int i = 0; i <= degree - j - s; ++i) {
            const double denominator = uk[i + k + 1] - uk[l + i];
            const double alpha = (denominator != 0.0) ? (u - uk[l + i]) / denominator : 0.0;
            temp[i] = cad_v4_add(cad_v4_scale(temp[i + 1], alpha), cad_v4_scale(temp[i], 1.0 - alpha));
        }
        nc[l] = temp[0];
        nc[k + r - j - s] = temp[degree - j - s];
    }
    for (int i = l + 1; i < k - s; ++i) nc[i] = temp[i - l];
    free(temp);

    doubles_move(knots, &new_knots);
    vec4s_move(control, &new_control);
    return true;
}

static int double_cmp(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : (y < x ? 1 : 0);
}

bool cad_nurbs_refine_knots(int degree, CadDoubles *knots, CadVec4s *control, const double *new_knots,
                            size_t new_count) {
    // A5.4. Repeated single insertion would be O(r * n); this is O(n + r).
    if (new_count == 0) return true;
    double *sorted = (double *)xmalloc(xmul(new_count, sizeof(double)));
    memcpy(sorted, new_knots, new_count * sizeof(double));
    sort_like_std(sorted, new_count, sizeof(double), double_cmp, NULL);

    const int n = (int)control->len - 1;
    const int m = n + degree + 1;
    const int r = (int)new_count - 1;
    const int a = cad_nurbs_find_span(degree, knots->items, knots->len, sorted[0], n + 1);
    int b = cad_nurbs_find_span(degree, knots->items, knots->len, sorted[r], n + 1);
    if (a < 0 || b < 0) {
        free(sorted);
        return false;
    }
    b = b + 1;
    const double *uk = knots->items;
    const CadVec4 *pw = control->items;

    CadVec4s qws = {NULL, 0, 0};
    CadDoubles ubars = CAD_DOUBLES_INIT;
    vec4s_assign(&qws, Idx(n + r + 2), kZero4);
    doubles_assign(&ubars, Idx(m + r + 2), 0.0);
    CadVec4 *qw = qws.items;
    double *ubar = ubars.items;
    for (int j = 0; j <= a - degree; ++j) qw[j] = pw[j];
    for (int j = b - 1; j <= n; ++j) qw[j + r + 1] = pw[j];
    for (int j = 0; j <= a; ++j) ubar[j] = uk[j];
    for (int j = b + degree; j <= m; ++j) ubar[j + r + 1] = uk[j];

    int i = b + degree - 1;
    int k = b + degree + r;
    for (int j = r; j >= 0; --j) {
        while (sorted[j] <= uk[i] && i > a) {
            qw[k - degree - 1] = pw[i - degree - 1];
            ubar[k] = uk[i];
            --k;
            --i;
        }
        qw[k - degree - 1] = qw[k - degree];
        for (int l = 1; l <= degree; ++l) {
            const int index = k - degree + l;
            double alpha = ubar[k + l] - sorted[j];
            if (fabs(alpha) == 0.0) {
                qw[index - 1] = qw[index];
            } else {
                alpha /= (ubar[k + l] - uk[i - degree + l]);
                qw[index - 1] = cad_v4_add(cad_v4_scale(qw[index - 1], alpha), cad_v4_scale(qw[index], 1.0 - alpha));
            }
        }
        ubar[k] = sorted[j];
        --k;
    }
    free(sorted);
    doubles_move(knots, &ubars);
    vec4s_move(control, &qws);
    return true;
}

int cad_nurbs_remove_knot(int degree, CadDoubles *knots, CadVec4s *control, double u, int times, double tolerance) {
    // A5.8. Unlike every other operation here, removal is conditional:
    // a knot can only come out if the curve can still be represented
    // without it to within `tolerance`. The algorithm runs the insertion
    // recurrence backwards and checks, at each step, whether the two
    // reconstructions of the same control point agree.
    const int n = (int)control->len - 1;
    const int m = n + degree + 1;
    double *uk = knots->items;
    CadVec4 *pw = control->items;
    int r = -1;
    for (int i = 0; i <= m; ++i) {
        if (uk[i] == u) r = i;
    }
    if (r < 0) return 0;
    int s = 0;
    for (int i = 0; i <= m; ++i) {
        if (uk[i] == u) ++s;
    }
    double lo = 0.0;
    double hi = 0.0;
    cad_nurbs_knot_domain(uk, knots->len, degree, n + 1, &lo, &hi);
    if (u <= lo || u >= hi) return 0;  // end knots keep the curve clamped
    // A knot cannot come out more often than it is there. (The C++ ran on
    // past `s` and wrote beyond its scratch array; capping is the defined
    // version of the same request.)
    if (times > s) times = s;

    const int order = degree + 1;
    const int fout = (2 * r - s - degree) / 2;
    int last = r - s;
    int first = r - degree;
    CadVec4 *temp = (CadVec4 *)xcalloc(Idx(2 * degree + 1), sizeof(CadVec4));

    int removed = 0;
    for (int t = 0; t < times; ++t) {
        const int off = first - 1;
        temp[0] = pw[off];
        temp[last + 1 - off] = pw[last + 1];
        int i = first;
        int j = last;
        int ii = 1;
        int jj = last - off;
        bool can_remove = false;
        while (j - i > t) {
            const double alfi = (u - uk[i]) / (uk[i + order + t] - uk[i]);
            const double alfj = (u - uk[j - t]) / (uk[j + order] - uk[j - t]);
            temp[ii] = cad_v4_scale(cad_v4_sub(pw[i], cad_v4_scale(temp[ii - 1], 1.0 - alfi)), 1.0 / alfi);
            temp[jj] = cad_v4_scale(cad_v4_sub(pw[j], cad_v4_scale(temp[jj + 1], alfj)), 1.0 / (1.0 - alfj));
            ++i;
            ++ii;
            --j;
            --jj;
        }
        if (j - i < t) {
            can_remove = distance4d(temp[ii - 1], temp[jj + 1]) <= tolerance;
        } else {
            const double alfi = (u - uk[i]) / (uk[i + order + t] - uk[i]);
            const CadVec4 reconstructed =
                cad_v4_add(cad_v4_scale(temp[ii + t + 1], alfi), cad_v4_scale(temp[ii - 1], 1.0 - alfi));
            can_remove = distance4d(pw[i], reconstructed) <= tolerance;
        }
        if (!can_remove) break;

        i = first;
        j = last;
        while (j - i > t) {
            pw[i] = temp[i - off];
            pw[j] = temp[j - off];
            ++i;
            --j;
        }
        --first;
        ++last;
        ++removed;
    }
    free(temp);
    if (removed == 0) return 0;

    for (int k = r + 1; k <= m; ++k) uk[k - removed] = uk[k];
    knots->len = Idx(m + 1 - removed);

    int j = fout;
    int i = j;
    for (int k = 1; k < removed; ++k) {
        if (k % 2 == 1) {
            ++i;
        } else {
            --j;
        }
    }
    for (int k = i + 1; k <= n; ++k) {
        pw[j] = pw[k];
        ++j;
    }
    control->len = Idx(n + 1 - removed);
    return removed;
}

bool cad_nurbs_elevate_degree(int *degree, CadDoubles *knots, CadVec4s *control, int times) {
    // A5.9. The longest algorithm in the book, and the shape of it is:
    // decompose into Bezier segments, elevate each one (which for a
    // Bezier is a simple binomial recombination), then remove the
    // artificial knots that the decomposition introduced. The bookkeeping
    // is doing all three at once in a single pass, which is why it looks
    // the way it does.
    if (times <= 0) return true;
    const int p = *degree;
    const int n = (int)control->len - 1;
    const int m = n + p + 1;
    const int ph = p + times;
    const int ph2 = ph / 2;
    const double *uk = knots->items;
    const CadVec4 *pw = control->items;

    const size_t bcols = Idx(p + 1);
    double *bezalfs = (double *)xcalloc(Idx(ph + 1) * bcols, sizeof(double));
#define BEZ(i, j) bezalfs[Idx(i) * bcols + Idx(j)]
    BEZ(0, 0) = 1.0;
    BEZ(ph, p) = 1.0;
    for (int i = 1; i <= ph2; ++i) {
        const double inv = 1.0 / binomial(ph, i);
        const int mpi = imin(p, i);
        for (int j = imax(0, i - times); j <= mpi; ++j) BEZ(i, j) = inv * binomial(p, j) * binomial(times, i - j);
    }
    for (int i = ph2 + 1; i <= ph - 1; ++i) {
        const int mpi = imin(p, i);
        for (int j = imax(0, i - times); j <= mpi; ++j) BEZ(i, j) = BEZ(ph - i, p - j);
    }

    // Generous upper bounds: each of the (at most n) knot spans can add
    // `times` knots, plus the elevated end clamps.
    const size_t capacity = Idx(n + 1) * Idx(times + 1) + Idx(2 * (ph + 1)) + 8;
    CadVec4 *qw = (CadVec4 *)xcalloc(capacity, sizeof(CadVec4));
    double *uh = (double *)xcalloc(capacity + Idx(ph + 1), sizeof(double));
    CadVec4 *bpts = (CadVec4 *)xcalloc(Idx(p + 1), sizeof(CadVec4));
    CadVec4 *ebpts = (CadVec4 *)xcalloc(Idx(ph + 1), sizeof(CadVec4));
    CadVec4 *next_bpts = (CadVec4 *)xcalloc(Idx(p - 1 > 0 ? p - 1 : 1), sizeof(CadVec4));
    double *alfs = (double *)xcalloc(Idx(p > 0 ? p : 1), sizeof(double));

    int mh = ph;
    int kind = ph + 1;
    int r = -1;
    int a = p;
    int b = p + 1;
    int cind = 1;
    double ua = uk[0];
    qw[0] = pw[0];
    for (int i = 0; i <= ph; ++i) uh[i] = ua;
    for (int i = 0; i <= p; ++i) bpts[i] = pw[i];

    while (b < m) {
        int i = b;
        while (b < m && uk[b] == uk[b + 1]) ++b;
        const int mul = b - i + 1;
        mh = mh + mul + times;
        const double ub = uk[b];
        const int oldr = r;
        r = p - mul;
        const int lbz = (oldr > 0) ? ((oldr + 2) / 2) : 1;
        const int rbz = (r > 0) ? (ph - (r + 1) / 2) : ph;

        if (r > 0) {
            const double numer = ub - ua;
            for (int k = p; k > mul; --k) alfs[k - mul - 1] = numer / (uk[a + k] - ua);
            for (int j = 1; j <= r; ++j) {
                const int save = r - j;
                const int sj = mul + j;
                for (int k = p; k >= sj; --k) {
                    bpts[k] = cad_v4_add(cad_v4_scale(bpts[k], alfs[k - sj]), cad_v4_scale(bpts[k - 1], 1.0 - alfs[k - sj]));
                }
                next_bpts[save] = bpts[p];
            }
        }
        for (int e = lbz; e <= ph; ++e) {
            ebpts[e] = kZero4;
            const int mpi = imin(p, e);
            for (int j = imax(0, e - times); j <= mpi; ++j) ebpts[e] = cad_v4_add(ebpts[e], cad_v4_scale(bpts[j], BEZ(e, j)));
        }

        if (oldr > 1) {
            int first = kind - 2;
            int last = kind;
            const double den = ub - ua;
            const double bet = (ub - uh[kind - 1]) / den;
            for (int tr = 1; tr < oldr; ++tr) {
                int ii = first;
                int jj = last;
                int kj = jj - kind + 1;
                while (jj - ii > tr) {
                    if (ii < cind) {
                        const double alf = (ub - uh[ii]) / (ua - uh[ii]);
                        qw[ii] = cad_v4_add(cad_v4_scale(qw[ii], alf), cad_v4_scale(qw[ii - 1], 1.0 - alf));
                    }
                    if (jj >= lbz) {
                        if (jj - tr <= kind - ph + oldr) {
                            const double gam = (ub - uh[jj - tr]) / den;
                            ebpts[kj] = cad_v4_add(cad_v4_scale(ebpts[kj], gam), cad_v4_scale(ebpts[kj + 1], 1.0 - gam));
                        } else {
                            ebpts[kj] = cad_v4_add(cad_v4_scale(ebpts[kj], bet), cad_v4_scale(ebpts[kj + 1], 1.0 - bet));
                        }
                    }
                    ++ii;
                    --jj;
                    --kj;
                }
                --first;
                ++last;
            }
        }

        if (a != p) {
            for (int e = 0; e < ph - oldr; ++e) {
                uh[kind] = ua;
                ++kind;
            }
        }
        for (int j = lbz; j <= rbz; ++j) {
            qw[cind] = ebpts[j];
            ++cind;
        }
        if (b < m) {
            for (int j = 0; j < r; ++j) bpts[j] = next_bpts[j];
            for (int j = r; j <= p; ++j) bpts[j] = pw[b - p + j];
            a = b;
            ++b;
            ua = ub;
        } else {
            for (int e = 0; e <= ph; ++e) uh[kind + e] = ub;
        }
    }
#undef BEZ

    const int nh = mh - ph - 1;
    vec4s_copy(control, qw, Idx(nh + 1));
    doubles_copy(knots, uh, Idx(nh + ph + 2));
    *degree = ph;
    free(bezalfs);
    free(qw);
    free(uh);
    free(bpts);
    free(ebpts);
    free(next_bpts);
    free(alfs);
    return true;
}

bool cad_nurbs_split_curve(int degree, const double *knots, size_t knot_count, const CadVec4 *control,
                           size_t control_count, double u, CadDoubles *left_knots, CadVec4s *left_control,
                           CadDoubles *right_knots, CadVec4s *right_control) {
    double lo = 0.0;
    double hi = 0.0;
    cad_nurbs_knot_domain(knots, knot_count, degree, (int)control_count, &lo, &hi);
    if (!(u > lo && u < hi)) return false;

    // Raise u to full multiplicity: the curve then has degree+1 coincident
    // knots there, which is exactly a clamped boundary, so the two halves
    // can simply be read off.
    CadDoubles work_knots = CAD_DOUBLES_INIT;
    CadVec4s work_control = {NULL, 0, 0};
    doubles_copy(&work_knots, knots, knot_count);
    vec4s_copy(&work_control, control, control_count);
    int existing = 0;
    for (size_t i = 0; i < knot_count; i++) {
        if (knots[i] == u) ++existing;
    }
    bool ok = cad_nurbs_insert_knot(degree, &work_knots, &work_control, u, degree - existing);
    if (ok) {
        // The split index: the first control point of the right half.
        const int span = cad_nurbs_find_span(degree, work_knots.items, work_knots.len, u, (int)work_control.len);
        const int split = span - degree;

        vec4s_copy(left_control, work_control.items, Idx(split + 1));
        doubles_copy(left_knots, work_knots.items, Idx(split + degree + 1));
        array_push(left_knots, u);

        vec4s_copy(right_control, work_control.items + split, work_control.len - Idx(split));
        const size_t tail = work_knots.len - Idx(split + degree + 1);
        doubles_assign(right_knots, Idx(degree + 1) + tail, u);
        if (tail) memcpy(right_knots->items + degree + 1, work_knots.items + split + degree + 1, tail * sizeof(double));
    }
    array_free(&work_knots);
    array_free(&work_control);
    return ok;
}

void cad_nurbs_reverse_curve(CadDoubles *knots, CadVec4s *control) {
    // Reflect the knot vector about the middle of its own domain, so the
    // reversed curve keeps the same parameter range rather than a mirrored
    // one -- callers overwhelmingly want [a,b] to stay [a,b].
    const size_t n = knots->len;
    const double lo = knots->items[0];
    const double hi = knots->items[n - 1];
    double *reversed = (double *)xcalloc(n ? n : 1, sizeof(double));
    for (size_t i = 0; i < n; ++i) reversed[i] = lo + hi - knots->items[n - 1 - i];
    memcpy(knots->items, reversed, n * sizeof(double));
    free(reversed);
    for (size_t i = 0, j = control->len; i + 1 < j; i++, j--) {
        const CadVec4 tmp = control->items[i];
        control->items[i] = control->items[j - 1];
        control->items[j - 1] = tmp;
    }
}

void cad_bezier_segments_free(CadBezierSegments *s) {
    array_free(&s->points);
    array_free(&s->breakpoints);
    s->segment_count = 0;
}

void cad_nurbs_decompose_curve(int degree, const double *knots, size_t knot_count, const CadVec4 *control,
                               size_t control_count, CadBezierSegments *result) {
    // A5.6.
    result->degree = degree;
    result->segment_count = 0;
    result->points.len = 0;
    result->breakpoints.len = 0;
    const int n = (int)control_count - 1;
    const int m = n + degree + 1;
    if (degree < 1 || n < degree) return;

    double lo = 0.0;
    double hi = 0.0;
    cad_nurbs_knot_domain(knots, knot_count, degree, n + 1, &lo, &hi);

    int a = degree;
    int b = degree + 1;
    CadVec4 *current = (CadVec4 *)xcalloc(Idx(degree + 1), sizeof(CadVec4));
    CadVec4 *next = (CadVec4 *)xcalloc(Idx(degree + 1), sizeof(CadVec4));
    double *alphas = (double *)xcalloc(Idx(degree > 0 ? degree : 1), sizeof(double));
    for (int i = 0; i <= degree; ++i) current[i] = control[i];
    array_push(&result->breakpoints, lo);

    while (b < m) {
        int i = b;
        while (b < m && knots[b + 1] == knots[b]) ++b;
        const int multiplicity = b - i + 1;
        if (multiplicity < degree) {
            const double numer = knots[b] - knots[a];
            for (int j = degree; j > multiplicity; --j) alphas[j - multiplicity - 1] = numer / (knots[a + j] - knots[a]);
            const int r = degree - multiplicity;
            for (int j = 1; j <= r; ++j) {
                const int save = r - j;
                const int s = multiplicity + j;
                for (int k = degree; k >= s; --k) {
                    const double alpha = alphas[k - s];
                    current[k] = cad_v4_add(cad_v4_scale(current[k], alpha), cad_v4_scale(current[k - 1], 1.0 - alpha));
                }
                if (b < m) next[save] = current[degree];
            }
        }
        for (int k = 0; k <= degree; ++k) array_push(&result->points, current[k]);
        result->segment_count++;
        array_push(&result->breakpoints, knots[b]);
        if (b < m) {
            for (int j = degree - multiplicity; j <= degree; ++j) current[j] = control[b - degree + j];
            for (int j = 0; j < degree - multiplicity; ++j) current[j] = next[j];
            a = b;
            ++b;
        }
    }
    // No trailing push: the book's `nb = nb+1` happens *inside* the loop,
    // so the final segment has already been emitted by the time `b`
    // reaches `m` and the loop exits. Appending here as well would
    // duplicate the last segment -- and because that duplicate is a
    // perfectly valid Bezier covering a zero-width parameter interval, it
    // would reconstruct the curve correctly and hide itself from any
    // check that only compares evaluated points.
    if (array_last(&result->breakpoints) != hi) array_push(&result->breakpoints, hi);
    free(current);
    free(next);
    free(alphas);
}

// ---------------------------------------------------------------------
// Fitting
// ---------------------------------------------------------------------

void cad_nurbs_compute_parameters(const CadVec3 *points, size_t count, CadParameterization kind, CadDoubles *out) {
    doubles_assign(out, count, 0.0);
    double *parameters = out->items;
    if (count < 2) return;
    if (kind == CAD_PARAMETERIZATION_UNIFORM) {
        for (size_t i = 0; i < count; ++i) parameters[i] = (double)i / (double)(count - 1);
        return;
    }
    // Chord length uses the distance itself; centripetal its square root.
    // The square root is Lee's rule, and the reason it is the default is
    // narrow but important: where the data turns sharply, chord-length
    // parameterization gives the long chord a large parameter interval,
    // and the interpolating curve overshoots into a visible loop.
    // Centripetal damps that.
    double *distances = (double *)xcalloc(count, sizeof(double));
    double total = 0.0;
    for (size_t i = 1; i < count; ++i) {
        const double d = cad_v3_length(cad_v3_sub(points[i], points[i - 1]));
        distances[i] = (kind == CAD_PARAMETERIZATION_CENTRIPETAL) ? sqrt(d) : d;
        total += distances[i];
    }
    if (total <= 0.0) {
        for (size_t i = 0; i < count; ++i) parameters[i] = (double)i / (double)(count - 1);
        free(distances);
        return;
    }
    double accumulated = 0.0;
    for (size_t i = 1; i + 1 < count; ++i) {
        accumulated += distances[i];
        parameters[i] = accumulated / total;
    }
    parameters[count - 1] = 1.0;
    free(distances);
}

bool cad_nurbs_interpolate_curve(const CadVec3 *points, size_t count, int degree,
                                 CadParameterization parameterization, CadDoubles *out_knots, CadVec4s *out_control) {
    CadDoubles parameters = CAD_DOUBLES_INIT;
    cad_nurbs_compute_parameters(points, count, parameterization, &parameters);
    const bool ok = cad_nurbs_interpolate_curve_with_parameters(points, count, degree, parameters.items, parameters.len,
                                                                out_knots, out_control);
    array_free(&parameters);
    return ok;
}

bool cad_nurbs_interpolate_curve_with_parameters(const CadVec3 *points, size_t count, int degree,
                                                 const double *parameters, size_t parameter_count,
                                                 CadDoubles *out_knots, CadVec4s *out_control) {
    CadVec4 *weighted = (CadVec4 *)xmalloc(xmul(count ? count : 1, sizeof(CadVec4)));
    for (size_t i = 0; i < count; i++) weighted[i] = cad_v4_from_weighted(points[i], 1.0);
    const bool ok =
        cad_nurbs_interpolate_homogeneous(weighted, count, degree, parameters, parameter_count, out_knots, out_control);
    free(weighted);
    return ok;
}

bool cad_nurbs_interpolate_homogeneous(const CadVec4 *points, size_t count, int degree, const double *parameters,
                                      size_t parameter_count, CadDoubles *out_knots, CadVec4s *out_control) {
    // A9.1, in homogeneous coordinates.
    //
    // Interpolating the *weighted* coordinates (wx, wy, wz, w) rather
    // than the Euclidean ones is what makes rational skinning work. A
    // circle is a rational quadratic whose middle control points carry
    // weight cos(delta/2); projecting to 3D first and interpolating
    // there discards those weights, and the resulting surface is a
    // polynomial through the circle's control points -- visibly not a
    // circle, and wrong by about 6% of the radius for a quarter span.
    const int n = (int)count - 1;
    if (degree < 1 || n < degree) return false;
    if (parameter_count != count) return false;

    // Knots by averaging, which is what guarantees the collocation matrix
    // is non-singular (de Boor's theorem: every basis function is
    // non-zero at its own parameter).
    CadDoubles knots = CAD_DOUBLES_INIT;
    doubles_assign(&knots, Idx(n + degree + 2), 0.0);
    double *k = knots.items;
    for (int i = 0; i <= degree; ++i) k[i] = 0.0;
    for (int i = 0; i <= degree; ++i) k[n + 1 + i] = 1.0;
    for (int j = 1; j <= n - degree; ++j) {
        double sum = 0.0;
        for (int i = j; i <= j + degree - 1; ++i) sum += parameters[i];
        k[j + degree] = sum / (double)degree;
    }

    const int size = n + 1;
    double *matrix = (double *)xcalloc(Idx(size) * Idx(size), sizeof(double));
    CadVec4s rhs = {NULL, 0, 0};
    vec4s_assign(&rhs, Idx(size), v4(0.0, 0.0, 0.0, 1.0));
    double *basis = (double *)xcalloc(Idx(degree + 1), sizeof(double));
    bool ok = true;
    for (int i = 0; i <= n && ok; ++i) {
        const int span = cad_nurbs_find_span(degree, k, knots.len, parameters[i], size);
        if (span < 0) {
            ok = false;
            break;
        }
        cad_nurbs_basis(span, parameters[i], degree, k, basis);
        for (int j = 0; j <= degree; ++j) matrix[Idx(i * size + span - degree + j)] = basis[j];
        rhs.items[i] = points[i];
    }
    if (ok) ok = solve_banded(matrix, size, degree, rhs.items);
    if (ok) {
        vec4s_move(out_control, &rhs);
        doubles_move(out_knots, &knots);
    }
    array_free(&rhs);
    array_free(&knots);
    free(matrix);
    free(basis);
    return ok;
}

bool cad_nurbs_approximate_curve(const CadVec3 *points, size_t count, int degree, int control_point_count,
                                 CadParameterization parameterization, CadDoubles *out_knots, CadVec4s *out_control) {
    // Least squares with the endpoints interpolated exactly, following the
    // book's A9.6 in structure but solving with Householder QR rather than
    // the normal equations. The normal equations square the condition
    // number, and a dense sampling of a nearly-straight curve -- exactly
    // what the intersection marcher produces -- is where that starts to
    // matter.
    //
    // The result is non-rational (all weights 1). Fitting the weights too
    // is a genuinely different, nonlinear problem, and every standard
    // approximation routine leaves them alone for that reason.
    const int m = (int)count - 1;
    const int n = control_point_count - 1;
    if (degree < 1 || n < degree || m < n) return false;

    CadDoubles parameters = CAD_DOUBLES_INIT, knots = CAD_DOUBLES_INIT;
    cad_nurbs_compute_parameters(points, count, parameterization, &parameters);
    const double *par = parameters.items;
    doubles_assign(&knots, Idx(n + degree + 2), 0.0);
    double *k = knots.items;
    for (int i = 0; i <= degree; ++i) k[i] = 0.0;
    for (int i = 0; i <= degree; ++i) k[n + 1 + i] = 1.0;
    // Knot placement spreads the interior knots over the data's own
    // parameter distribution, so spans carry roughly equal numbers of
    // points.
    const double d = (double)(m + 1) / (double)(n - degree + 1);
    for (int j = 1; j <= n - degree; ++j) {
        const double fd = (double)j * d;
        const int i = (int)fd;
        const double alpha = fd - (double)i;
        const int lo = imax(0, imin(m, i - 1));
        const int hi = imax(0, imin(m, i));
        k[j + degree] = (1.0 - alpha) * par[lo] + alpha * par[hi];
    }

    const CadVec4 unit = v4(0.0, 0.0, 0.0, 1.0);
    // Unknowns are the interior control points; the two ends are fixed.
    const int unknowns = n - 1;
    if (unknowns <= 0) {
        vec4s_assign(out_control, Idx(control_point_count), unit);
        out_control->items[0] = cad_v4_from_weighted(points[0], 1.0);
        out_control->items[n] = cad_v4_from_weighted(points[count - 1], 1.0);
        doubles_move(out_knots, &knots);
        array_free(&parameters);
        return true;
    }
    const int rows = m - 1;
    if (rows < unknowns) {
        array_free(&parameters);
        array_free(&knots);
        return false;
    }

    CadMatN design = CAD_MATN_INIT;
    cad_matn_resize(&design, Idx(rows), Idx(unknowns));
    double *residual = (double *)xcalloc(3 * Idx(rows), sizeof(double));
    double *basis = (double *)xcalloc(Idx(degree + 1), sizeof(double));
    bool ok = true;
    for (int kk = 1; kk <= m - 1; ++kk) {
        const int span = cad_nurbs_find_span(degree, k, knots.len, par[kk], control_point_count);
        if (span < 0) {
            ok = false;
            break;
        }
        cad_nurbs_basis(span, par[kk], degree, k, basis);
        double n0 = 0.0;
        double nn = 0.0;
        for (int j = 0; j <= degree; ++j) {
            const int column = span - degree + j;
            if (column == 0) {
                n0 = basis[j];
            } else if (column == n) {
                nn = basis[j];
            } else if (column > 0 && column < n) {
                design.a[Idx(kk - 1) * design.cols + Idx(column - 1)] = basis[j];
            }
        }
        // Move the two fixed endpoints' contributions to the right side.
        const CadVec3 target =
            cad_v3_sub(cad_v3_sub(points[kk], cad_v3_scale(points[0], n0)), cad_v3_scale(points[count - 1], nn));
        residual[0 * Idx(rows) + Idx(kk - 1)] = target.x;
        residual[1 * Idx(rows) + Idx(kk - 1)] = target.y;
        residual[2 * Idx(rows) + Idx(kk - 1)] = target.z;
    }

    CadDoubles solved[3] = {CAD_DOUBLES_INIT, CAD_DOUBLES_INIT, CAD_DOUBLES_INIT};
    if (ok) {
        vec4s_assign(out_control, Idx(control_point_count), unit);
        out_control->items[0] = cad_v4_from_weighted(points[0], 1.0);
        out_control->items[n] = cad_v4_from_weighted(points[count - 1], 1.0);
        for (int c = 0; c < 3 && ok; ++c) {
            if (!cad_matn_solve_least_squares(&design, residual + Idx(c) * Idx(rows), Idx(rows), &solved[c], 1e-14)) {
                ok = false;
            }
        }
    }
    if (ok) {
        for (int i = 0; i < unknowns; ++i) {
            const CadVec3 p = cad_v3(solved[0].items[i], solved[1].items[i], solved[2].items[i]);
            out_control->items[i + 1] = cad_v4_from_weighted(p, 1.0);
        }
        doubles_move(out_knots, &knots);
    }
    for (int c = 0; c < 3; c++) array_free(&solved[c]);
    cad_matn_free(&design);
    free(residual);
    free(basis);
    array_free(&parameters);
    array_free(&knots);
    return ok;
}

// ---------------------------------------------------------------------
// Surfaces
// ---------------------------------------------------------------------

size_t cad_nurbs_surface_index(int i, int j, int count_v) { return (size_t)i * (size_t)count_v + (size_t)j; }

CadVec4 cad_nurbs_surface_point(int degree_u, int degree_v, const double *knots_u, size_t knot_count_u,
                                const double *knots_v, size_t knot_count_v, const CadVec4 *control, int count_u,
                                int count_v, double u, double v) {
    // A3.5. Evaluate in v first for each of the degree_u+1 relevant rows,
    // then combine those in u -- the tensor product reduced to two curve
    // evaluations rather than a double sum over the whole grid.
    const int span_u = cad_nurbs_find_span(degree_u, knots_u, knot_count_u, u, count_u);
    const int span_v = cad_nurbs_find_span(degree_v, knots_v, knot_count_v, v, count_v);
    if (span_u < 0 || span_v < 0) return kZero4;
    Scratch su, sv;
    double *basis_u = scratch_get(&su, Idx(degree_u + 1));
    double *basis_v = scratch_get(&sv, Idx(degree_v + 1));
    cad_nurbs_basis(span_u, u, degree_u, knots_u, basis_u);
    cad_nurbs_basis(span_v, v, degree_v, knots_v, basis_v);
    CadVec4 point = kZero4;
    for (int i = 0; i <= degree_u; ++i) {
        CadVec4 row = kZero4;
        for (int j = 0; j <= degree_v; ++j) {
            row = cad_v4_add(row, cad_v4_scale(control[cad_nurbs_surface_index(span_u - degree_u + i,
                                                                                span_v - degree_v + j, count_v)],
                                               basis_v[j]));
        }
        point = cad_v4_add(point, cad_v4_scale(row, basis_u[i]));
    }
    scratch_free(&su);
    scratch_free(&sv);
    return point;
}

void cad_nurbs_surface_derivatives(int degree_u, int degree_v, const double *knots_u, size_t knot_count_u,
                                   const double *knots_v, size_t knot_count_v, const CadVec4 *control, int count_u,
                                   int count_v, double u, double v, int max_derivative, CadVec4s *out) {
    // A3.6.
    const size_t side = Idx(max_derivative + 1);
    vec4s_assign(out, side * side, kZero4);
    const int span_u = cad_nurbs_find_span(degree_u, knots_u, knot_count_u, u, count_u);
    const int span_v = cad_nurbs_find_span(degree_v, knots_v, knot_count_v, v, count_v);
    if (span_u < 0 || span_v < 0) return;
    const int du = imin(max_derivative, degree_u);
    const int dv = imin(max_derivative, degree_v);
    CadDoubles ders_u = CAD_DOUBLES_INIT, ders_v = CAD_DOUBLES_INIT;
    cad_nurbs_basis_derivatives(span_u, u, degree_u, du, knots_u, &ders_u);
    cad_nurbs_basis_derivatives(span_v, v, degree_v, dv, knots_v, &ders_v);
    const size_t cu = Idx(degree_u + 1), cv = Idx(degree_v + 1);

    CadVec4 *temp = (CadVec4 *)xcalloc(cv, sizeof(CadVec4));
    for (int k = 0; k <= du; ++k) {
        for (int s = 0; s <= degree_v; ++s) {
            temp[s] = kZero4;
            for (int r = 0; r <= degree_u; ++r) {
                temp[s] = cad_v4_add(
                    temp[s],
                    cad_v4_scale(control[cad_nurbs_surface_index(span_u - degree_u + r, span_v - degree_v + s, count_v)],
                                 ders_u.items[Idx(k) * cu + Idx(r)]));
            }
        }
        const int dd = imin(max_derivative - k, dv);
        for (int l = 0; l <= dd; ++l) {
            CadVec4 sum = kZero4;
            for (int s = 0; s <= degree_v; ++s) sum = cad_v4_add(sum, cad_v4_scale(temp[s], ders_v.items[Idx(l) * cv + Idx(s)]));
            out->items[Idx(k) * side + Idx(l)] = sum;
        }
    }
    free(temp);
    array_free(&ders_u);
    array_free(&ders_v);
}

static double weight_at(const CadVec4View *h, int available, int i, int j) {
    if (i > available || j > available) return 0.0;
    if (Idx(j) >= h[i].len) return 0.0;
    return h[i].data[j].w;
}

void cad_nurbs_rational_surface_derivatives(const CadVec4View *homogeneous, size_t row_count, int max_derivative,
                                            CadVec3s *out) {
    // A4.4. Same quotient-rule correction as the curve case, now summed
    // over both indices -- the inner double loop subtracts every already-
    // computed lower-order partial weighted by the matching weight
    // derivative.
    const size_t side = Idx(max_derivative + 1);
    array_reserve(out, side ? side * side : 1);
    out->len = side * side;
    for (size_t i = 0; i < out->len; i++) out->items[i] = cad_v3(0.0, 0.0, 0.0);
#define O(k, l) out->items[Idx(k) * side + Idx(l)]
    if (row_count == 0 || homogeneous[0].len == 0) return;
    const double w00 = homogeneous[0].data[0].w;
    if (w00 == 0.0) return;
    const int available = (int)row_count - 1;
    for (int k = 0; k <= max_derivative; ++k) {
        for (int l = 0; l <= max_derivative - k; ++l) {
            CadVec3 value = cad_v3(0.0, 0.0, 0.0);
            if (k <= available && Idx(l) < homogeneous[k].len) value = cad_v4_weighted(homogeneous[k].data[l]);
            for (int j = 1; j <= l; ++j) {
                value = cad_v3_sub(value, cad_v3_scale(O(k, l - j), binomial(l, j) * weight_at(homogeneous, available, 0, j)));
            }
            for (int i = 1; i <= k; ++i) {
                value = cad_v3_sub(value, cad_v3_scale(O(k - i, l), binomial(k, i) * weight_at(homogeneous, available, i, 0)));
                CadVec3 inner = cad_v3(0.0, 0.0, 0.0);
                for (int j = 1; j <= l; ++j) {
                    inner = cad_v3_add(inner, cad_v3_scale(O(k - i, l - j),
                                                           binomial(l, j) * weight_at(homogeneous, available, i, j)));
                }
                value = cad_v3_sub(value, cad_v3_scale(inner, binomial(k, i)));
            }
            O(k, l) = cad_v3_div(value, w00);
        }
    }
#undef O
}

bool cad_nurbs_surface_iso_curve(int degree_u, int degree_v, const double *knots_u, size_t knot_count_u,
                                 const double *knots_v, size_t knot_count_v, const CadVec4 *control, int count_u,
                                 int count_v, bool fix_u, double fixed_value, int *out_degree, CadDoubles *out_knots,
                                 CadVec4s *out_control) {
    // Holding one parameter fixed collapses the tensor product to a curve
    // in the other, whose control points are the fixed direction's basis
    // functions applied down each row (or column) of the control grid.
    if (fix_u) {
        const int span = cad_nurbs_find_span(degree_u, knots_u, knot_count_u, fixed_value, count_u);
        if (span < 0) return false;
        double *basis = (double *)xcalloc(Idx(degree_u + 1), sizeof(double));
        cad_nurbs_basis(span, fixed_value, degree_u, knots_u, basis);
        vec4s_assign(out_control, Idx(count_v), kZero4);
        for (int j = 0; j < count_v; ++j) {
            CadVec4 sum = kZero4;
            for (int i = 0; i <= degree_u; ++i) {
                sum = cad_v4_add(sum, cad_v4_scale(control[cad_nurbs_surface_index(span - degree_u + i, j, count_v)], basis[i]));
            }
            out_control->items[j] = sum;
        }
        free(basis);
        doubles_copy(out_knots, knots_v, knot_count_v);
        *out_degree = degree_v;
        return true;
    }
    const int span = cad_nurbs_find_span(degree_v, knots_v, knot_count_v, fixed_value, count_v);
    if (span < 0) return false;
    double *basis = (double *)xcalloc(Idx(degree_v + 1), sizeof(double));
    cad_nurbs_basis(span, fixed_value, degree_v, knots_v, basis);
    vec4s_assign(out_control, Idx(count_u), kZero4);
    for (int i = 0; i < count_u; ++i) {
        CadVec4 sum = kZero4;
        for (int j = 0; j <= degree_v; ++j) {
            sum = cad_v4_add(sum, cad_v4_scale(control[cad_nurbs_surface_index(i, span - degree_v + j, count_v)], basis[j]));
        }
        out_control->items[i] = sum;
    }
    free(basis);
    doubles_copy(out_knots, knots_u, knot_count_u);
    *out_degree = degree_u;
    return true;
}

bool cad_nurbs_insert_knot_surface(int degree_u, int degree_v, CadDoubles *knots_u, CadDoubles *knots_v,
                                   CadVec4s *control, int *count_u, int *count_v, bool in_u, double value,
                                   int multiplicity) {
    // A5.3, expressed as repeated curve insertion: inserting into u is the
    // same operation applied independently down each column of the control
    // grid, with the u knot vector updated once.
    if (multiplicity <= 0) return true;
    CadDoubles updated_knots = CAD_DOUBLES_INIT, line_knots = CAD_DOUBLES_INIT;
    CadVec4s updated = {NULL, 0, 0}, line = {NULL, 0, 0};
    int new_count = 0;
    bool ok = true;
    if (in_u) {
        for (int j = 0; j < *count_v && ok; ++j) {
            vec4s_assign(&line, Idx(*count_u), v4(0.0, 0.0, 0.0, 1.0));
            for (int i = 0; i < *count_u; ++i) line.items[i] = control->items[cad_nurbs_surface_index(i, j, *count_v)];
            doubles_copy(&line_knots, knots_u->items, knots_u->len);
            if (!cad_nurbs_insert_knot(degree_u, &line_knots, &line, value, multiplicity)) {
                ok = false;
                break;
            }
            if (j == 0) {
                new_count = (int)line.len;
                vec4s_assign(&updated, Idx(new_count) * Idx(*count_v), v4(0.0, 0.0, 0.0, 1.0));
                doubles_copy(&updated_knots, line_knots.items, line_knots.len);
            }
            for (int i = 0; i < new_count; ++i) updated.items[cad_nurbs_surface_index(i, j, *count_v)] = line.items[i];
        }
        if (ok) {
            vec4s_move(control, &updated);
            doubles_move(knots_u, &updated_knots);
            *count_u = new_count;
        }
    } else {
        for (int i = 0; i < *count_u && ok; ++i) {
            vec4s_assign(&line, Idx(*count_v), v4(0.0, 0.0, 0.0, 1.0));
            for (int j = 0; j < *count_v; ++j) line.items[j] = control->items[cad_nurbs_surface_index(i, j, *count_v)];
            doubles_copy(&line_knots, knots_v->items, knots_v->len);
            if (!cad_nurbs_insert_knot(degree_v, &line_knots, &line, value, multiplicity)) {
                ok = false;
                break;
            }
            if (i == 0) {
                new_count = (int)line.len;
                vec4s_assign(&updated, Idx(*count_u) * Idx(new_count), v4(0.0, 0.0, 0.0, 1.0));
                doubles_copy(&updated_knots, line_knots.items, line_knots.len);
            }
            for (int j = 0; j < new_count; ++j) updated.items[cad_nurbs_surface_index(i, j, new_count)] = line.items[j];
        }
        if (ok) {
            vec4s_move(control, &updated);
            doubles_move(knots_v, &updated_knots);
            *count_v = new_count;
        }
    }
    array_free(&updated);
    array_free(&updated_knots);
    array_free(&line);
    array_free(&line_knots);
    return ok;
}
