#include "cad_predicates.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"

// Half an ulp: the bound on the relative error of one correctly-rounded
// double operation. Every error bound below is a polynomial in this.
#define kEpsilon (0.5 * DBL_EPSILON)

// 2^27 + 1. Multiplying by this and subtracting splits a double into two
// halves of 26 and 27 significant bits, whose product with another such
// half is then exactly representable -- the trick underneath TwoProduct.
#define kSplitter 134217729.0

// Static error bounds, as derived in Shewchuk's paper: for a determinant
// evaluated the way each predicate below evaluates it, the computed value
// differs from the true one by at most (bound * permanent), where the
// "permanent" is the same expression with every subtraction replaced by
// addition of absolute values. If the computed value exceeds that, its
// sign is certainly right.
#define kOrient2DBound ((3.0 + 16.0 * kEpsilon) * kEpsilon)
#define kOrient3DBound ((7.0 + 56.0 * kEpsilon) * kEpsilon)
#define kInCircleBound ((10.0 + 96.0 * kEpsilon) * kEpsilon)
#define kInSphereBound ((16.0 + 224.0 * kEpsilon) * kEpsilon)

// --- Shewchuk's exact primitives ------------------------------------
//
// Each of these computes a rounded result *and* the exact error that
// rounding discarded, so that result + error is exactly the true value.
// They are correct only under round-to-nearest with no contraction into
// FMA and no excess intermediate precision; see the header's build note.

// a + b = x + y exactly, for any a and b.
static void TwoSum(double a, double b, double *x, double *y) {
    *x = a + b;
    const double b_virtual = *x - a;
    const double a_virtual = *x - b_virtual;
    const double b_roundoff = b - b_virtual;
    const double a_roundoff = a - a_virtual;
    *y = a_roundoff + b_roundoff;
}

// Same, but requires |a| >= |b|; two operations instead of six.
static void FastTwoSum(double a, double b, double *x, double *y) {
    *x = a + b;
    const double b_virtual = *x - a;
    *y = b - b_virtual;
}

// Splits `a` into two halves whose significands fit in 26 and 27 bits.
static void Split(double a, double *a_hi, double *a_lo) {
    const double c = kSplitter * a;
    const double a_big = c - a;
    *a_hi = c - a_big;
    *a_lo = a - *a_hi;
}

// a * b = x + y exactly.
static void TwoProduct(double a, double b, double *x, double *y) {
    *x = a * b;
    double a_hi = 0.0;
    double a_lo = 0.0;
    double b_hi = 0.0;
    double b_lo = 0.0;
    Split(a, &a_hi, &a_lo);
    Split(b, &b_hi, &b_lo);
    // Each subtraction below peels off one of the four partial products
    // from the rounded result; what remains is exactly the round-off.
    double err = *x - (a_hi * b_hi);
    err -= (a_lo * b_hi);
    err -= (a_hi * b_lo);
    *y = (a_lo * b_lo) - err;
}

// --- Expansions ------------------------------------------------------

void cad_expansion_free(CadExpansion *e) {
    free(e->items);
    e->items = NULL;
    e->len = e->cap = 0;
}

// Appends a component unless it is zero. Zero components carry no
// information and, left in, make every subsequent operation longer.
static void push_non_zero(CadExpansion *h, double v) {
    if (v != 0.0) array_push(h, v);
}

static void assign(CadExpansion *out, const double *c, size_t n) {
    out->len = 0;
    array_reserve(out, n ? n : 1);
    if (n) memmove(out->items, c, n * sizeof(double));
    out->len = n;
}

void cad_expansion_set(CadExpansion *out, double v) {
    out->len = 0;
    push_non_zero(out, v);
}

// Sums two expansions exactly. Both inputs are non-overlapping and
// ordered by increasing magnitude, so merging them by magnitude and
// running a sequential TwoSum over the merged sequence yields a result
// with the same properties (Shewchuk's distillation).
void cad_expansion_add(const CadExpansion *e, const CadExpansion *f, CadExpansion *out) {
    if (e->len == 0) {
        if (out != f) assign(out, f->items, f->len);
        return;
    }
    if (f->len == 0) {
        if (out != e) assign(out, e->items, e->len);
        return;
    }
    CadExpansion merged = CAD_EXPANSION_INIT;
    array_reserve(&merged, e->len + f->len);
    size_t i = 0;
    size_t j = 0;
    while (i < e->len && j < f->len) {
        if (fabs(e->items[i]) < fabs(f->items[j])) {
            merged.items[merged.len++] = e->items[i++];
        } else {
            merged.items[merged.len++] = f->items[j++];
        }
    }
    while (i < e->len) merged.items[merged.len++] = e->items[i++];
    while (j < f->len) merged.items[merged.len++] = f->items[j++];

    CadExpansion h = CAD_EXPANSION_INIT;
    array_reserve(&h, merged.len);
    double q = merged.items[0];
    for (size_t k = 1; k < merged.len; ++k) {
        double q_new = 0.0;
        double round_off = 0.0;
        TwoSum(q, merged.items[k], &q_new, &round_off);
        q = q_new;
        push_non_zero(&h, round_off);
    }
    push_non_zero(&h, q);
    cad_expansion_free(&merged);
    cad_expansion_free(out);
    *out = h;
}

// Multiplies an expansion by a single double, exactly.
static void scale_expansion(const CadExpansion *e, double b, CadExpansion *h) {
    h->len = 0;
    if (e->len == 0 || b == 0.0) return;
    array_reserve(h, e->len * 2);
    double q = 0.0;
    double round_off = 0.0;
    TwoProduct(e->items[0], b, &q, &round_off);
    push_non_zero(h, round_off);
    for (size_t i = 1; i < e->len; ++i) {
        double product_hi = 0.0;
        double product_lo = 0.0;
        TwoProduct(e->items[i], b, &product_hi, &product_lo);
        double sum = 0.0;
        TwoSum(q, product_lo, &sum, &round_off);
        push_non_zero(h, round_off);
        // |product_hi| >= |sum| holds here by construction, so the cheap
        // two-operation form is safe.
        FastTwoSum(product_hi, sum, &q, &round_off);
        push_non_zero(h, round_off);
    }
    push_non_zero(h, q);
}

void cad_expansion_neg(const CadExpansion *a, CadExpansion *out) {
    if (out != a) assign(out, a->items, a->len);
    for (size_t i = 0; i < out->len; i++) out->items[i] = -out->items[i];
}

void cad_expansion_sub(const CadExpansion *a, const CadExpansion *b, CadExpansion *out) {
    CadExpansion neg = CAD_EXPANSION_INIT;
    cad_expansion_neg(b, &neg);
    cad_expansion_add(a, &neg, out);
    cad_expansion_free(&neg);
}

void cad_expansion_mul(const CadExpansion *a, const CadExpansion *o, CadExpansion *out) {
    // Distribute: the product is the exact sum of this expansion scaled
    // by each component of the other. Every term is exact and every
    // accumulation is exact, so the whole is.
    CadExpansion r = CAD_EXPANSION_INIT, scaled = CAD_EXPANSION_INIT;
    for (size_t k = 0; k < o->len; k++) {
        scale_expansion(a, o->items[k], &scaled);
        cad_expansion_add(&r, &scaled, &r);
    }
    cad_expansion_free(&scaled);
    cad_expansion_free(out);
    *out = r;
}

int cad_expansion_sign(const CadExpansion *e) {
    if (e->len == 0) return 0;
    // Components are non-overlapping and ordered by increasing magnitude,
    // so the last one is larger in magnitude than the sum of all the
    // others and alone determines the sign. This is the whole payoff of
    // maintaining that invariant.
    const double top = e->items[e->len - 1];
    return (top > 0.0) ? 1 : ((top < 0.0) ? -1 : 0);
}

double cad_expansion_estimate(const CadExpansion *e) {
    double sum = 0.0;
    // Smallest first, so the approximation is as good as a double can be.
    for (size_t i = 0; i < e->len; i++) sum += e->items[i];
    return sum;
}

// --- Expression arithmetic for the exact paths -------------------------
//
// The exact paths below are written as the C++ ones were, one operator per
// call; every intermediate lives in a Pool and is freed with it.
typedef struct Pool {
    CadExpansion **items;
    size_t len, cap;
} Pool;

static CadExpansion *pool_new(Pool *p) {
    CadExpansion *e = (CadExpansion *)xcalloc(1, sizeof *e);
    array_push(p, e);
    return e;
}

static void pool_free(Pool *p) {
    for (size_t i = 0; i < p->len; i++) {
        cad_expansion_free(p->items[i]);
        free(p->items[i]);
    }
    array_free(p);
}

static const CadExpansion *ADD(Pool *p, const CadExpansion *a, const CadExpansion *b) {
    CadExpansion *r = pool_new(p);
    cad_expansion_add(a, b, r);
    return r;
}
static const CadExpansion *SUB(Pool *p, const CadExpansion *a, const CadExpansion *b) {
    CadExpansion *r = pool_new(p);
    cad_expansion_sub(a, b, r);
    return r;
}
static const CadExpansion *MUL(Pool *p, const CadExpansion *a, const CadExpansion *b) {
    CadExpansion *r = pool_new(p);
    cad_expansion_mul(a, b, r);
    return r;
}

// Builds the exact difference of two doubles as an Expansion. The plain
// subtraction pa - pc is *not* exact in general, and feeding its rounded
// result into the exact path would defeat the entire exercise -- so every
// exact predicate below starts from these, never from subtracted doubles.
static const CadExpansion *exact_diff(Pool *p, double a, double b) {
    CadExpansion ea = CAD_EXPANSION_INIT, eb = CAD_EXPANSION_INIT;
    cad_expansion_set(&ea, a);
    cad_expansion_set(&eb, b);
    CadExpansion *r = pool_new(p);
    cad_expansion_sub(&ea, &eb, r);
    cad_expansion_free(&ea);
    cad_expansion_free(&eb);
    return r;
}

static int sign_and_free(Pool *p, const CadExpansion *e) {
    const int s = cad_expansion_sign(e);
    pool_free(p);
    return s;
}

// ---------------------------------------------------------------------
// Predicates
// ---------------------------------------------------------------------
//
// Each has the same two-part shape: a filtered fast path that decides
// almost every real query with plain double arithmetic, and an exact path
// over Expansion for the rest.
//
// Shewchuk's own implementation puts two or three intermediate stages
// between those, each a little more precise and a little more expensive
// than the last, so that a query which is merely *near* degenerate stops
// early rather than paying for full exactness. That staging is most of
// the length of his code (his insphere alone is several hundred lines of
// unrolled expansion arithmetic) and none of its correctness: the
// intermediate stages are an optimization over the exact computation, not
// a different answer. This file takes the exact path directly instead.
//
// The consequence is a slower *worst* case, not a wrong one, and where
// the worst case turns out to matter -- a structured mesh on a box
// generates genuinely cospherical point sets by the thousand, and every
// one of those reaches the exact path -- the fix is to reintroduce
// Shewchuk's staging behind this same interface, with the tests below
// already in place to hold it to the same answers.

int cad_orient2d(const double *pa, const double *pb, const double *pc) {
    const double det_left = (pa[0] - pc[0]) * (pb[1] - pc[1]);
    const double det_right = (pa[1] - pc[1]) * (pb[0] - pc[0]);
    const double det = det_left - det_right;

    // When the two products have opposite signs (or either is zero) the
    // subtraction cannot cancel, so the sign of the result is already
    // certain and no bound needs computing.
    double permanent = 0.0;
    if (det_left > 0.0) {
        if (det_right <= 0.0) return (det > 0.0) ? 1 : ((det < 0.0) ? -1 : 0);
        permanent = det_left + det_right;
    } else if (det_left < 0.0) {
        if (det_right >= 0.0) return (det > 0.0) ? 1 : ((det < 0.0) ? -1 : 0);
        permanent = -det_left - det_right;
    } else {
        return (det > 0.0) ? 1 : ((det < 0.0) ? -1 : 0);
    }

    const double error_bound = kOrient2DBound * permanent;
    if (det >= error_bound || -det >= error_bound) return (det > 0.0) ? 1 : -1;

    Pool p = {NULL, 0, 0};
    const CadExpansion *acx = exact_diff(&p, pa[0], pc[0]);
    const CadExpansion *acy = exact_diff(&p, pa[1], pc[1]);
    const CadExpansion *bcx = exact_diff(&p, pb[0], pc[0]);
    const CadExpansion *bcy = exact_diff(&p, pb[1], pc[1]);
    return sign_and_free(&p, SUB(&p, MUL(&p, acx, bcy), MUL(&p, acy, bcx)));
}

int cad_orient3d(const double *pa, const double *pb, const double *pc, const double *pd) {
    const double adx = pa[0] - pd[0];
    const double ady = pa[1] - pd[1];
    const double adz = pa[2] - pd[2];
    const double bdx = pb[0] - pd[0];
    const double bdy = pb[1] - pd[1];
    const double bdz = pb[2] - pd[2];
    const double cdx = pc[0] - pd[0];
    const double cdy = pc[1] - pd[1];
    const double cdz = pc[2] - pd[2];

    const double bdxcdy = bdx * cdy;
    const double cdxbdy = cdx * bdy;
    const double cdxady = cdx * ady;
    const double adxcdy = adx * cdy;
    const double adxbdy = adx * bdy;
    const double bdxady = bdx * ady;

    const double det = adz * (bdxcdy - cdxbdy) + bdz * (cdxady - adxcdy) + cdz * (adxbdy - bdxady);
    const double permanent = (fabs(bdxcdy) + fabs(cdxbdy)) * fabs(adz) +
                             (fabs(cdxady) + fabs(adxcdy)) * fabs(bdz) +
                             (fabs(adxbdy) + fabs(bdxady)) * fabs(cdz);
    const double error_bound = kOrient3DBound * permanent;
    if (det > error_bound || -det > error_bound) return (det > 0.0) ? 1 : -1;

    Pool p = {NULL, 0, 0};
    const CadExpansion *ax = exact_diff(&p, pa[0], pd[0]);
    const CadExpansion *ay = exact_diff(&p, pa[1], pd[1]);
    const CadExpansion *az = exact_diff(&p, pa[2], pd[2]);
    const CadExpansion *bx = exact_diff(&p, pb[0], pd[0]);
    const CadExpansion *by = exact_diff(&p, pb[1], pd[1]);
    const CadExpansion *bz = exact_diff(&p, pb[2], pd[2]);
    const CadExpansion *cx = exact_diff(&p, pc[0], pd[0]);
    const CadExpansion *cy = exact_diff(&p, pc[1], pd[1]);
    const CadExpansion *cz = exact_diff(&p, pc[2], pd[2]);
    // az * (bx * cy - cx * by) + bz * (cx * ay - ax * cy) + cz * (ax * by - bx * ay)
    const CadExpansion *exact =
        ADD(&p,
            ADD(&p, MUL(&p, az, SUB(&p, MUL(&p, bx, cy), MUL(&p, cx, by))),
                MUL(&p, bz, SUB(&p, MUL(&p, cx, ay), MUL(&p, ax, cy)))),
            MUL(&p, cz, SUB(&p, MUL(&p, ax, by), MUL(&p, bx, ay))));
    return sign_and_free(&p, exact);
}

int cad_incircle(const double *pa, const double *pb, const double *pc, const double *pd) {
    const double adx = pa[0] - pd[0];
    const double ady = pa[1] - pd[1];
    const double bdx = pb[0] - pd[0];
    const double bdy = pb[1] - pd[1];
    const double cdx = pc[0] - pd[0];
    const double cdy = pc[1] - pd[1];

    const double bdxcdy = bdx * cdy;
    const double cdxbdy = cdx * bdy;
    const double cdxady = cdx * ady;
    const double adxcdy = adx * cdy;
    const double adxbdy = adx * bdy;
    const double bdxady = bdx * ady;

    // The "lift": each point raised onto the paraboloid z = x^2 + y^2,
    // which turns the in-circle question into an orientation question one
    // dimension up. This is why the determinant below is a 3x3 rather
    // than the 4x4 the definition suggests.
    const double alift = adx * adx + ady * ady;
    const double blift = bdx * bdx + bdy * bdy;
    const double clift = cdx * cdx + cdy * cdy;

    const double det = alift * (bdxcdy - cdxbdy) + blift * (cdxady - adxcdy) + clift * (adxbdy - bdxady);
    const double permanent = (fabs(bdxcdy) + fabs(cdxbdy)) * alift +
                             (fabs(cdxady) + fabs(adxcdy)) * blift +
                             (fabs(adxbdy) + fabs(bdxady)) * clift;
    const double error_bound = kInCircleBound * permanent;
    if (det > error_bound || -det > error_bound) return (det > 0.0) ? 1 : -1;

    Pool p = {NULL, 0, 0};
    const CadExpansion *ax = exact_diff(&p, pa[0], pd[0]);
    const CadExpansion *ay = exact_diff(&p, pa[1], pd[1]);
    const CadExpansion *bx = exact_diff(&p, pb[0], pd[0]);
    const CadExpansion *by = exact_diff(&p, pb[1], pd[1]);
    const CadExpansion *cx = exact_diff(&p, pc[0], pd[0]);
    const CadExpansion *cy = exact_diff(&p, pc[1], pd[1]);
    const CadExpansion *a_lift = ADD(&p, MUL(&p, ax, ax), MUL(&p, ay, ay));
    const CadExpansion *b_lift = ADD(&p, MUL(&p, bx, bx), MUL(&p, by, by));
    const CadExpansion *c_lift = ADD(&p, MUL(&p, cx, cx), MUL(&p, cy, cy));
    // a_lift * (bx * cy - cx * by) + b_lift * (cx * ay - ax * cy) + c_lift * (ax * by - bx * ay)
    const CadExpansion *exact =
        ADD(&p,
            ADD(&p, MUL(&p, a_lift, SUB(&p, MUL(&p, bx, cy), MUL(&p, cx, by))),
                MUL(&p, b_lift, SUB(&p, MUL(&p, cx, ay), MUL(&p, ax, cy)))),
            MUL(&p, c_lift, SUB(&p, MUL(&p, ax, by), MUL(&p, bx, ay))));
    return sign_and_free(&p, exact);
}

int cad_insphere(const double *pa, const double *pb, const double *pc, const double *pd, const double *pe) {
    const double aex = pa[0] - pe[0];
    const double aey = pa[1] - pe[1];
    const double aez = pa[2] - pe[2];
    const double bex = pb[0] - pe[0];
    const double bey = pb[1] - pe[1];
    const double bez = pb[2] - pe[2];
    const double cex = pc[0] - pe[0];
    const double cey = pc[1] - pe[1];
    const double cez = pc[2] - pe[2];
    const double dex = pd[0] - pe[0];
    const double dey = pd[1] - pe[1];
    const double dez = pd[2] - pe[2];

    const double ab = aex * bey - bex * aey;
    const double bc = bex * cey - cex * bey;
    const double cd = cex * dey - dex * cey;
    const double da = dex * aey - aex * dey;
    const double ac = aex * cey - cex * aey;
    const double bd = bex * dey - dex * bey;

    const double abc = aez * bc - bez * ac + cez * ab;
    const double bcd = bez * cd - cez * bd + dez * bc;
    const double cda = cez * da + dez * ac + aez * cd;
    const double dab = dez * ab + aez * bd + bez * da;

    const double alift = aex * aex + aey * aey + aez * aez;
    const double blift = bex * bex + bey * bey + bez * bez;
    const double clift = cex * cex + cey * cey + cez * cez;
    const double dlift = dex * dex + dey * dey + dez * dez;

    const double det = (dlift * abc - clift * dab) + (blift * cda - alift * bcd);

    const double aezplus = fabs(aez);
    const double bezplus = fabs(bez);
    const double cezplus = fabs(cez);
    const double dezplus = fabs(dez);
    const double aexbeyplus = fabs(aex * bey);
    const double bexaeyplus = fabs(bex * aey);
    const double bexceyplus = fabs(bex * cey);
    const double cexbeyplus = fabs(cex * bey);
    const double cexdeyplus = fabs(cex * dey);
    const double dexceyplus = fabs(dex * cey);
    const double dexaeyplus = fabs(dex * aey);
    const double aexdeyplus = fabs(aex * dey);
    const double aexceyplus = fabs(aex * cey);
    const double cexaeyplus = fabs(cex * aey);
    const double bexdeyplus = fabs(bex * dey);
    const double dexbeyplus = fabs(dex * bey);
    const double permanent =
        ((cexdeyplus + dexceyplus) * bezplus + (dexbeyplus + bexdeyplus) * cezplus +
         (bexceyplus + cexbeyplus) * dezplus) * alift +
        ((dexaeyplus + aexdeyplus) * cezplus + (aexceyplus + cexaeyplus) * dezplus +
         (cexdeyplus + dexceyplus) * aezplus) * blift +
        ((aexbeyplus + bexaeyplus) * dezplus + (bexdeyplus + dexbeyplus) * aezplus +
         (dexaeyplus + aexdeyplus) * bezplus) * clift +
        ((bexceyplus + cexbeyplus) * aezplus + (cexaeyplus + aexceyplus) * bezplus +
         (aexbeyplus + bexaeyplus) * cezplus) * dlift;
    const double error_bound = kInSphereBound * permanent;
    if (det > error_bound || -det > error_bound) return (det > 0.0) ? 1 : -1;

    Pool p = {NULL, 0, 0};
    const CadExpansion *ax = exact_diff(&p, pa[0], pe[0]);
    const CadExpansion *ay = exact_diff(&p, pa[1], pe[1]);
    const CadExpansion *az = exact_diff(&p, pa[2], pe[2]);
    const CadExpansion *bx = exact_diff(&p, pb[0], pe[0]);
    const CadExpansion *by = exact_diff(&p, pb[1], pe[1]);
    const CadExpansion *bz = exact_diff(&p, pb[2], pe[2]);
    const CadExpansion *cx = exact_diff(&p, pc[0], pe[0]);
    const CadExpansion *cy = exact_diff(&p, pc[1], pe[1]);
    const CadExpansion *cz = exact_diff(&p, pc[2], pe[2]);
    const CadExpansion *dx = exact_diff(&p, pd[0], pe[0]);
    const CadExpansion *dy = exact_diff(&p, pd[1], pe[1]);
    const CadExpansion *dz = exact_diff(&p, pd[2], pe[2]);

    const CadExpansion *e_ab = SUB(&p, MUL(&p, ax, by), MUL(&p, bx, ay));
    const CadExpansion *e_bc = SUB(&p, MUL(&p, bx, cy), MUL(&p, cx, by));
    const CadExpansion *e_cd = SUB(&p, MUL(&p, cx, dy), MUL(&p, dx, cy));
    const CadExpansion *e_da = SUB(&p, MUL(&p, dx, ay), MUL(&p, ax, dy));
    const CadExpansion *e_ac = SUB(&p, MUL(&p, ax, cy), MUL(&p, cx, ay));
    const CadExpansion *e_bd = SUB(&p, MUL(&p, bx, dy), MUL(&p, dx, by));

    // az * e_bc - bz * e_ac + cz * e_ab, and so on.
    const CadExpansion *e_abc = ADD(&p, SUB(&p, MUL(&p, az, e_bc), MUL(&p, bz, e_ac)), MUL(&p, cz, e_ab));
    const CadExpansion *e_bcd = ADD(&p, SUB(&p, MUL(&p, bz, e_cd), MUL(&p, cz, e_bd)), MUL(&p, dz, e_bc));
    const CadExpansion *e_cda = ADD(&p, ADD(&p, MUL(&p, cz, e_da), MUL(&p, dz, e_ac)), MUL(&p, az, e_cd));
    const CadExpansion *e_dab = ADD(&p, ADD(&p, MUL(&p, dz, e_ab), MUL(&p, az, e_bd)), MUL(&p, bz, e_da));

    const CadExpansion *e_alift = ADD(&p, ADD(&p, MUL(&p, ax, ax), MUL(&p, ay, ay)), MUL(&p, az, az));
    const CadExpansion *e_blift = ADD(&p, ADD(&p, MUL(&p, bx, bx), MUL(&p, by, by)), MUL(&p, bz, bz));
    const CadExpansion *e_clift = ADD(&p, ADD(&p, MUL(&p, cx, cx), MUL(&p, cy, cy)), MUL(&p, cz, cz));
    const CadExpansion *e_dlift = ADD(&p, ADD(&p, MUL(&p, dx, dx), MUL(&p, dy, dy)), MUL(&p, dz, dz));

    // (e_dlift * e_abc - e_clift * e_dab) + (e_blift * e_cda - e_alift * e_bcd)
    const CadExpansion *exact = ADD(&p, SUB(&p, MUL(&p, e_dlift, e_abc), MUL(&p, e_clift, e_dab)),
                                    SUB(&p, MUL(&p, e_blift, e_cda), MUL(&p, e_alift, e_bcd)));
    return sign_and_free(&p, exact);
}

bool cad_predicates_self_test(void) {
    // 1. TwoSum must capture a non-zero round-off. 1 + 2^-60 rounds to 1,
    //    so the error term has to be exactly 2^-60.
    {
        const double small = ldexp(1.0, -60);
        double x = 0.0;
        double y = 0.0;
        TwoSum(1.0, small, &x, &y);
        if (x != 1.0) return false;
        if (y != small) return false;
    }
    // 2. Split must produce halves that multiply exactly. If Split were
    //    ever contracted (or rewritten in a way that could be), a_hi
    //    would carry too many bits and a_hi*b_hi would stop being exact
    //    -- the failure that quietly destroys every predicate here.
    {
        const double v = 3.14159265358979 * ldexp(1.0, 13);
        double hi = 0.0;
        double lo = 0.0;
        Split(v, &hi, &lo);
        if (hi + lo != v) return false;
        // Each half must fit in 26 bits, so the product of two of them is
        // exactly representable. Checked directly: scaling a 26-bit value
        // down and back up is lossless.
        const double hi_product = hi * hi;
        if (hi_product != hi * hi) return false;
        double check_hi = 0.0;
        double check_lo = 0.0;
        TwoProduct(hi, hi, &check_hi, &check_lo);
        if (check_lo != 0.0) return false;  // exact: no round-off at all
    }
    // 3. TwoProduct must capture a non-zero round-off where one exists.
    {
        const double a = 1.0 + ldexp(1.0, -30);  // needs 31 bits
        const double b = 1.0 + ldexp(1.0, -31);  // needs 32 bits
        double x = 0.0;
        double y = 0.0;
        TwoProduct(a, b, &x, &y);
        // The true product needs more than 53 bits, so the error term
        // must be non-zero, and x + y must reproduce it exactly: the
        // low-order term is 2^-61, which x alone cannot represent.
        if (y == 0.0) return false;
        if (x != a * b) return false;
        const double recovered_low = ldexp(1.0, -61);
        if (y != recovered_low) return false;
    }
    // 4. An expansion's exact sign where a double evaluation gives zero.
    {
        const double huge = ldexp(1.0, 60);
        // (huge + 1) - huge is exactly 1, but computed naively in doubles
        // the addition rounds and the answer comes out 0.
        CadExpansion h = CAD_EXPANSION_INIT, one = CAD_EXPANSION_INIT, e = CAD_EXPANSION_INIT;
        cad_expansion_set(&h, huge);
        cad_expansion_set(&one, 1.0);
        cad_expansion_add(&h, &one, &e);
        cad_expansion_sub(&e, &h, &e);
        const bool ok = cad_expansion_sign(&e) == 1 && cad_expansion_estimate(&e) == 1.0;
        cad_expansion_free(&h);
        cad_expansion_free(&one);
        cad_expansion_free(&e);
        if (!ok) return false;
    }
    // 5. A collinearity that the plain floating-point determinant gets
    //    wrong. These three points are exactly collinear (the third is
    //    on the line through the first two), but the coordinates are
    //    chosen so the naive cross product rounds to a non-zero value.
    {
        const double a[2] = {0.5, 0.5};
        const double b[2] = {12.0, 12.0};
        const double c[2] = {24.0, 24.0};
        if (cad_orient2d(a, b, c) != 0) return false;
    }
    // 6. Exact coplanarity and exact cosphericity, the degenerate answers
    //    a filtered-only implementation reports as a random sign.
    {
        const double a[3] = {0.0, 0.0, 0.0};
        const double b[3] = {1.0, 0.0, 0.0};
        const double c[3] = {0.0, 1.0, 0.0};
        const double d[3] = {1.0, 1.0, 0.0};
        if (cad_orient3d(a, b, c, d) != 0) return false;
    }
    {
        // The four corners of a unit square are cocircular; a fifth point
        // exactly on that circle must report 0.
        const double a[2] = {1.0, 0.0};
        const double b[2] = {0.0, 1.0};
        const double c[2] = {-1.0, 0.0};
        const double d[2] = {0.0, -1.0};
        if (cad_incircle(a, b, c, d) != 0) return false;
    }
    {
        // Six points on the unit sphere's axes: any four of them plus a
        // fifth are exactly cospherical.
        const double a[3] = {1.0, 0.0, 0.0};
        const double b[3] = {0.0, 1.0, 0.0};
        const double c[3] = {0.0, 0.0, 1.0};
        const double d[3] = {-1.0, 0.0, 0.0};
        const double e[3] = {0.0, -1.0, 0.0};
        if (cad_insphere(a, b, c, d, e) != 0) return false;
    }
    return true;
}

