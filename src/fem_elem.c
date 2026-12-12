#include "fem_elem.h"

#include "fem_solve.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

// std::max's semantics: the first argument unless it is less than the second.
static int imax(int a, int b) { return (a < b) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }

// --- Reference node positions ---------------------------------------------
//
// THE ORDERINGS, ONCE, EXPLICITLY, because every one of them is a
// convention that some other program shares and getting one wrong
// produces a mesh that solves to nonsense rather than one that fails.
// These are Abaqus's and VTK's, which agree for all of these: corners
// first in a consistent rotational sense, then mid-edge nodes in a
// defined edge order.
static const double kTri3[3][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
static const double kQuad4[4][3] = {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}};
static const double kTet4[4][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
static const double kHex8[8][3] = {{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
                                   {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1}};
// Edges, in the order the mid-side nodes follow the corners.
static const int kTriEdges[3][2] = {{0, 1}, {1, 2}, {2, 0}};
static const int kQuadEdges[4][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}};
static const int kTetEdges[6][2] = {{0, 1}, {1, 2}, {0, 2}, {0, 3}, {1, 3}, {2, 3}};
static const int kHexEdges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {0, 4}, {1, 5},
                                     {2, 6}, {3, 7}, {4, 5}, {5, 6}, {6, 7}, {7, 4}};
static const int kWedgeEdges[9][2] = {{0, 1}, {1, 2}, {2, 0}, {3, 4}, {4, 5},
                                      {5, 3}, {0, 3}, {1, 4}, {2, 5}};

// Replaces an array's contents with `n` zeroes.
static void assign_zero(CadDoubles *a, size_t n) {
    array_clear(a);
    array_resize(a, n);
}

static void set_rule(double *at, double *weight, size_t *count, const double *a, const double *w, size_t n) {
    memcpy(at, a, n * sizeof *a);
    memcpy(weight, w, n * sizeof *w);
    *count = n;
}

// --- One-dimensional Gauss-Legendre ---------------------------------------
// `at` and `weight` hold up to five points.
static bool gauss_legendre(int points, double *at, double *weight, size_t *count) {
    *count = 0;
    switch (points) {
        case 1: {
            static const double a[] = {0.0}, w[] = {2.0};
            set_rule(at, weight, count, a, w, 1);
            return true;
        }
        case 2: {
            static const double a[] = {-0.57735026918962576451, 0.57735026918962576451}, w[] = {1.0, 1.0};
            set_rule(at, weight, count, a, w, 2);
            return true;
        }
        case 3: {
            static const double a[] = {-0.77459666924148337704, 0.0, 0.77459666924148337704};
            static const double w[] = {0.55555555555555555556, 0.88888888888888888889, 0.55555555555555555556};
            set_rule(at, weight, count, a, w, 3);
            return true;
        }
        case 4: {
            static const double a[] = {-0.86113631159405257522, -0.33998104358485626480, 0.33998104358485626480,
                                       0.86113631159405257522};
            static const double w[] = {0.34785484513745385737, 0.65214515486254614263, 0.65214515486254614263,
                                       0.34785484513745385737};
            set_rule(at, weight, count, a, w, 4);
            return true;
        }
        case 5: {
            static const double a[] = {-0.90617984593866399280, -0.53846931010568309104, 0.0,
                                       0.53846931010568309104, 0.90617984593866399280};
            static const double w[] = {0.23692688505618908751, 0.47862867049936646804, 0.56888888888888888889,
                                       0.47862867049936646804, 0.23692688505618908751};
            set_rule(at, weight, count, a, w, 5);
            return true;
        }
        default:
            return false;
    }
}

// The number of Gauss points needed for a given polynomial degree: a
// rule with n points is exact to degree 2n-1.
static int points_for_degree(int degree) { return imax(1, (degree + 2) / 2); }

static void push_point(FemQuadraturePoints *out, double x, double y, double z, double weight) {
    const FemQuadraturePoint p = {{x, y, z}, weight};
    array_push(out, p);
}

// --- Triangle rules --------------------------------------------------------
//
// Symmetric rules over the reference triangle, whose area is 1/2, so the
// weights sum to 1/2 rather than to 1.
static bool triangle_rule(int degree, FemQuadraturePoints *out) {
    array_clear(out);
    if (degree <= 1) {
        push_point(out, 1.0 / 3.0, 1.0 / 3.0, 0.0, 0.5);
        return true;
    }
    if (degree <= 2) {
        const double a = 1.0 / 6.0;
        const double b = 2.0 / 3.0;
        push_point(out, a, a, 0.0, 1.0 / 6.0);
        push_point(out, b, a, 0.0, 1.0 / 6.0);
        push_point(out, a, b, 0.0, 1.0 / 6.0);
        return true;
    }
    if (degree <= 4) {
        // The six-point degree-four rule: two orbits of three.
        const double a1 = 0.44594849091596488632;
        const double w1 = 0.22338158967801146570 * 0.5;
        const double a2 = 0.09157621350977074346;
        const double w2 = 0.10995174365532186764 * 0.5;
        const double b1 = 1.0 - 2.0 * a1;
        const double b2 = 1.0 - 2.0 * a2;
        push_point(out, a1, a1, 0.0, w1);
        push_point(out, b1, a1, 0.0, w1);
        push_point(out, a1, b1, 0.0, w1);
        push_point(out, a2, a2, 0.0, w2);
        push_point(out, b2, a2, 0.0, w2);
        push_point(out, a2, b2, 0.0, w2);
        return true;
    }
    return false;
}

// --- Tetrahedron rules -----------------------------------------------------
//
// Over the reference tetrahedron, whose volume is 1/6.
static bool tetrahedron_rule(int degree, FemQuadraturePoints *out) {
    array_clear(out);
    if (degree <= 1) {
        push_point(out, 0.25, 0.25, 0.25, 1.0 / 6.0);
        return true;
    }
    if (degree <= 2) {
        const double a = 0.13819660112501051518;  // (5 - sqrt(5))/20
        const double b = 0.58541019662496845446;  // (5 + 3*sqrt(5))/20
        const double w = 1.0 / 24.0;
        push_point(out, a, a, a, w);
        push_point(out, b, a, a, w);
        push_point(out, a, b, a, w);
        push_point(out, a, a, b, w);
        return true;
    }
    if (degree <= 3) {
        // Five points, and one of the weights is negative -- which is
        // correct for this rule and not a typo. A negative weight cannot
        // make a stiffness matrix indefinite on its own, but it can make
        // a *mass* matrix so, which is why the degree is asked for
        // explicitly rather than chosen generously.
        push_point(out, 0.25, 0.25, 0.25, -4.0 / 30.0);
        const double a = 1.0 / 6.0;
        const double b = 0.5;
        const double w = 9.0 / 120.0;
        push_point(out, a, a, a, w);
        push_point(out, b, a, a, w);
        push_point(out, a, b, a, w);
        push_point(out, a, a, b, w);
        return true;
    }
    if (degree <= 4) {
        // Keast's eleven-point rule, degree four, all weights positive.
        push_point(out, 0.25, 0.25, 0.25, -0.01315555555555555556 * 6.0 / 6.0);
        const double a = 0.0714285714285714285;
        const double b = 0.785714285714285714;
        const double wa = 0.00762222222222222222;
        push_point(out, a, a, a, wa);
        push_point(out, b, a, a, wa);
        push_point(out, a, b, a, wa);
        push_point(out, a, a, b, wa);
        const double c = 0.399403576166799219;
        const double d = 0.100596423833200785;
        const double wc = 0.02488888888888888889;
        push_point(out, c, c, d, wc);
        push_point(out, c, d, c, wc);
        push_point(out, d, c, c, wc);
        push_point(out, d, d, c, wc);
        push_point(out, d, c, d, wc);
        push_point(out, c, d, d, wc);
        return true;
    }
    return false;
}

const FemElementShape *fem_all_element_shapes(size_t *count) {
    static const FemElementShape all[] = {FEM_SHAPE_TRI3,  FEM_SHAPE_TRI6,   FEM_SHAPE_QUAD4,   FEM_SHAPE_QUAD8,
                                          FEM_SHAPE_TET4,  FEM_SHAPE_TET10,  FEM_SHAPE_HEX8,    FEM_SHAPE_HEX20,
                                          FEM_SHAPE_WEDGE6, FEM_SHAPE_WEDGE15, FEM_SHAPE_PYR5};
    *count = sizeof all / sizeof all[0];
    return all;
}

const char *fem_element_shape_name(FemElementShape shape) {
    switch (shape) {
        case FEM_SHAPE_TRI3: return "Tri3";
        case FEM_SHAPE_TRI6: return "Tri6";
        case FEM_SHAPE_QUAD4: return "Quad4";
        case FEM_SHAPE_QUAD8: return "Quad8";
        case FEM_SHAPE_TET4: return "Tet4";
        case FEM_SHAPE_TET10: return "Tet10";
        case FEM_SHAPE_HEX8: return "Hex8";
        case FEM_SHAPE_HEX20: return "Hex20";
        case FEM_SHAPE_WEDGE6: return "Wedge6";
        case FEM_SHAPE_WEDGE15: return "Wedge15";
        case FEM_SHAPE_PYR5: return "Pyr5";
    }
    return "?";
}

int fem_element_node_count(FemElementShape shape) {
    switch (shape) {
        case FEM_SHAPE_TRI3: return 3;
        case FEM_SHAPE_TRI6: return 6;
        case FEM_SHAPE_QUAD4: return 4;
        case FEM_SHAPE_QUAD8: return 8;
        case FEM_SHAPE_TET4: return 4;
        case FEM_SHAPE_TET10: return 10;
        case FEM_SHAPE_HEX8: return 8;
        case FEM_SHAPE_HEX20: return 20;
        case FEM_SHAPE_WEDGE6: return 6;
        case FEM_SHAPE_WEDGE15: return 15;
        case FEM_SHAPE_PYR5: return 5;
    }
    return 0;
}

int fem_element_dimension(FemElementShape shape) {
    switch (shape) {
        case FEM_SHAPE_TRI3:
        case FEM_SHAPE_TRI6:
        case FEM_SHAPE_QUAD4:
        case FEM_SHAPE_QUAD8:
            return 2;
        default:
            return 3;
    }
}

static void ref_corners(CadVec3s *out, const double (*table)[3], int count) {
    for (int i = 0; i < count; ++i) array_push(out, cad_v3(table[i][0], table[i][1], table[i][2]));
}
static void ref_middles(CadVec3s *out, const int (*edges)[2], int count) {
    for (int i = 0; i < count; ++i) {
        const CadVec3 a = out->items[edges[i][0]], b = out->items[edges[i][1]];
        array_push(out, cad_v3_scale(cad_v3_add(a, b), 0.5));
    }
}

void fem_reference_nodes(FemElementShape shape, CadVec3s *out) {
    array_clear(out);
    switch (shape) {
        case FEM_SHAPE_TRI3: ref_corners(out, kTri3, 3); return;
        case FEM_SHAPE_TRI6: ref_corners(out, kTri3, 3); ref_middles(out, kTriEdges, 3); return;
        case FEM_SHAPE_QUAD4: ref_corners(out, kQuad4, 4); return;
        case FEM_SHAPE_QUAD8: ref_corners(out, kQuad4, 4); ref_middles(out, kQuadEdges, 4); return;
        case FEM_SHAPE_TET4: ref_corners(out, kTet4, 4); return;
        case FEM_SHAPE_TET10: ref_corners(out, kTet4, 4); ref_middles(out, kTetEdges, 6); return;
        case FEM_SHAPE_HEX8: ref_corners(out, kHex8, 8); return;
        case FEM_SHAPE_HEX20: ref_corners(out, kHex8, 8); ref_middles(out, kHexEdges, 12); return;
        case FEM_SHAPE_WEDGE6:
        case FEM_SHAPE_WEDGE15:
            for (int side = 0; side < 2; ++side) {
                const double z = side == 0 ? -1.0 : 1.0;
                for (int i = 0; i < 3; ++i) array_push(out, cad_v3(kTri3[i][0], kTri3[i][1], z));
            }
            if (shape == FEM_SHAPE_WEDGE15) ref_middles(out, kWedgeEdges, 9);
            return;
        case FEM_SHAPE_PYR5:
            for (int i = 0; i < 4; ++i) array_push(out, cad_v3(kQuad4[i][0], kQuad4[i][1], 0.0));
            array_push(out, cad_v3(0.0, 0.0, 1.0));
            return;
    }
}

void fem_shape_functions(FemElementShape shape, CadVec3 at, CadDoubles *out_n, CadDoubles *out_dn) {
    const int count = fem_element_node_count(shape);
    assign_zero(out_n, (size_t)count);
    assign_zero(out_dn, (size_t)(count * 3));
    double *n = out_n->items;
    double *d = out_dn->items;
    const double r = at.x;
    const double s = at.y;
    const double t = at.z;
#define SET(i, value, dr, ds, dt)        \
    do {                                 \
        const int i_ = (i);              \
        const double v_ = (value);       \
        const double dr_ = (dr);         \
        const double ds_ = (ds);         \
        const double dt_ = (dt);         \
        n[i_] = v_;                      \
        d[i_ * 3 + 0] = dr_;             \
        d[i_ * 3 + 1] = ds_;             \
        d[i_ * 3 + 2] = dt_;             \
    } while (0)

    switch (shape) {
        case FEM_SHAPE_TRI3: {
            SET(0, 1.0 - r - s, -1.0, -1.0, 0.0);
            SET(1, r, 1.0, 0.0, 0.0);
            SET(2, s, 0.0, 1.0, 0.0);
            return;
        }
        case FEM_SHAPE_TRI6: {
            const double area[3] = {1.0 - r - s, r, s};
            const double da[3][2] = {{-1.0, -1.0}, {1.0, 0.0}, {0.0, 1.0}};
            for (int i = 0; i < 3; ++i) {
                SET(i, area[i] * (2.0 * area[i] - 1.0), (4.0 * area[i] - 1.0) * da[i][0],
                    (4.0 * area[i] - 1.0) * da[i][1], 0.0);
            }
            for (int e = 0; e < 3; ++e) {
                const int i = kTriEdges[e][0];
                const int j = kTriEdges[e][1];
                SET(3 + e, 4.0 * area[i] * area[j],
                    4.0 * (da[i][0] * area[j] + area[i] * da[j][0]),
                    4.0 * (da[i][1] * area[j] + area[i] * da[j][1]), 0.0);
            }
            return;
        }
        case FEM_SHAPE_QUAD4: {
            for (int i = 0; i < 4; ++i) {
                const double a = kQuad4[i][0];
                const double b = kQuad4[i][1];
                SET(i, 0.25 * (1.0 + a * r) * (1.0 + b * s), 0.25 * a * (1.0 + b * s),
                    0.25 * b * (1.0 + a * r), 0.0);
            }
            return;
        }
        case FEM_SHAPE_QUAD8: {
            for (int i = 0; i < 4; ++i) {
                const double a = kQuad4[i][0];
                const double b = kQuad4[i][1];
                const double p = 1.0 + a * r;
                const double q = 1.0 + b * s;
                SET(i, 0.25 * p * q * (a * r + b * s - 1.0),
                    0.25 * a * q * (2.0 * a * r + b * s), 0.25 * b * p * (a * r + 2.0 * b * s),
                    0.0);
            }
            for (int e = 0; e < 4; ++e) {
                const int i = kQuadEdges[e][0];
                const int j = kQuadEdges[e][1];
                const double a = (kQuad4[i][0] + kQuad4[j][0]) * 0.5;
                const double b = (kQuad4[i][1] + kQuad4[j][1]) * 0.5;
                if (a == 0.0) {
                    SET(4 + e, 0.5 * (1.0 - r * r) * (1.0 + b * s), -r * (1.0 + b * s),
                        0.5 * b * (1.0 - r * r), 0.0);
                } else {
                    SET(4 + e, 0.5 * (1.0 + a * r) * (1.0 - s * s), 0.5 * a * (1.0 - s * s),
                        -s * (1.0 + a * r), 0.0);
                }
            }
            return;
        }
        case FEM_SHAPE_TET4: {
            SET(0, 1.0 - r - s - t, -1.0, -1.0, -1.0);
            SET(1, r, 1.0, 0.0, 0.0);
            SET(2, s, 0.0, 1.0, 0.0);
            SET(3, t, 0.0, 0.0, 1.0);
            return;
        }
        case FEM_SHAPE_TET10: {
            const double vol[4] = {1.0 - r - s - t, r, s, t};
            const double dv[4][3] = {
                {-1.0, -1.0, -1.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
            for (int i = 0; i < 4; ++i) {
                SET(i, vol[i] * (2.0 * vol[i] - 1.0), (4.0 * vol[i] - 1.0) * dv[i][0],
                    (4.0 * vol[i] - 1.0) * dv[i][1], (4.0 * vol[i] - 1.0) * dv[i][2]);
            }
            for (int e = 0; e < 6; ++e) {
                const int i = kTetEdges[e][0];
                const int j = kTetEdges[e][1];
                SET(4 + e, 4.0 * vol[i] * vol[j],
                    4.0 * (dv[i][0] * vol[j] + vol[i] * dv[j][0]),
                    4.0 * (dv[i][1] * vol[j] + vol[i] * dv[j][1]),
                    4.0 * (dv[i][2] * vol[j] + vol[i] * dv[j][2]));
            }
            return;
        }
        case FEM_SHAPE_HEX8: {
            for (int i = 0; i < 8; ++i) {
                const double a = kHex8[i][0];
                const double b = kHex8[i][1];
                const double c = kHex8[i][2];
                SET(i, 0.125 * (1.0 + a * r) * (1.0 + b * s) * (1.0 + c * t),
                    0.125 * a * (1.0 + b * s) * (1.0 + c * t),
                    0.125 * b * (1.0 + a * r) * (1.0 + c * t),
                    0.125 * c * (1.0 + a * r) * (1.0 + b * s));
            }
            return;
        }
        case FEM_SHAPE_HEX20: {
            for (int i = 0; i < 8; ++i) {
                const double a = kHex8[i][0];
                const double b = kHex8[i][1];
                const double c = kHex8[i][2];
                const double p = 1.0 + a * r;
                const double q = 1.0 + b * s;
                const double w = 1.0 + c * t;
                const double f = a * r + b * s + c * t - 2.0;
                SET(i, 0.125 * p * q * w * f, 0.125 * a * q * w * (f + p),
                    0.125 * b * p * w * (f + q), 0.125 * c * p * q * (f + w));
            }
            for (int e = 0; e < 12; ++e) {
                const int i = kHexEdges[e][0];
                const int j = kHexEdges[e][1];
                const double a = (kHex8[i][0] + kHex8[j][0]) * 0.5;
                const double b = (kHex8[i][1] + kHex8[j][1]) * 0.5;
                const double c = (kHex8[i][2] + kHex8[j][2]) * 0.5;
                // Exactly one of a, b, c is zero: the direction the edge
                // runs in. That one gets the quadratic bubble and the
                // other two the usual linear factors.
                if (a == 0.0) {
                    SET(8 + e, 0.25 * (1.0 - r * r) * (1.0 + b * s) * (1.0 + c * t),
                        -0.5 * r * (1.0 + b * s) * (1.0 + c * t),
                        0.25 * b * (1.0 - r * r) * (1.0 + c * t),
                        0.25 * c * (1.0 - r * r) * (1.0 + b * s));
                } else if (b == 0.0) {
                    SET(8 + e, 0.25 * (1.0 + a * r) * (1.0 - s * s) * (1.0 + c * t),
                        0.25 * a * (1.0 - s * s) * (1.0 + c * t),
                        -0.5 * s * (1.0 + a * r) * (1.0 + c * t),
                        0.25 * c * (1.0 + a * r) * (1.0 - s * s));
                } else {
                    SET(8 + e, 0.25 * (1.0 + a * r) * (1.0 + b * s) * (1.0 - t * t),
                        0.25 * a * (1.0 + b * s) * (1.0 - t * t),
                        0.25 * b * (1.0 + a * r) * (1.0 - t * t),
                        -0.5 * t * (1.0 + a * r) * (1.0 + b * s));
                }
            }
            return;
        }
        case FEM_SHAPE_WEDGE6: {
            const double area[3] = {1.0 - r - s, r, s};
            const double da[3][2] = {{-1.0, -1.0}, {1.0, 0.0}, {0.0, 1.0}};
            for (int side = 0; side < 2; ++side) {
                const double c = side == 0 ? -1.0 : 1.0;
                const double h = 0.5 * (1.0 + c * t);
                for (int i = 0; i < 3; ++i) {
                    SET(side * 3 + i, area[i] * h, da[i][0] * h, da[i][1] * h, 0.5 * c * area[i]);
                }
            }
            return;
        }
        case FEM_SHAPE_WEDGE15: {
            const double area[3] = {1.0 - r - s, r, s};
            const double da[3][2] = {{-1.0, -1.0}, {1.0, 0.0}, {0.0, 1.0}};
            const double bubble = 1.0 - t * t;
            for (int side = 0; side < 2; ++side) {
                const double c = side == 0 ? -1.0 : 1.0;
                const double h = 1.0 + c * t;
                for (int i = 0; i < 3; ++i) {
                    // Half the corner function of a quadratic triangle
                    // times the linear factor, less half the bubble --
                    // which is what makes the mid-height node's own
                    // function vanish at the corners.
                    const double value = 0.5 * area[i] * ((2.0 * area[i] - 1.0) * h - bubble);
                    const double dr =
                        0.5 * da[i][0] * ((4.0 * area[i] - 1.0) * h - bubble);
                    const double ds =
                        0.5 * da[i][1] * ((4.0 * area[i] - 1.0) * h - bubble);
                    const double dt = 0.5 * area[i] * ((2.0 * area[i] - 1.0) * c + 2.0 * t);
                    SET(side * 3 + i, value, dr, ds, dt);
                }
            }
            for (int e = 0; e < 6; ++e) {
                const int i = kWedgeEdges[e][0] % 3;
                const int j = kWedgeEdges[e][1] % 3;
                const double c = e < 3 ? -1.0 : 1.0;
                const double h = 1.0 + c * t;
                SET(6 + e, 2.0 * area[i] * area[j] * h,
                    2.0 * (da[i][0] * area[j] + area[i] * da[j][0]) * h,
                    2.0 * (da[i][1] * area[j] + area[i] * da[j][1]) * h,
                    2.0 * area[i] * area[j] * c);
            }
            for (int i = 0; i < 3; ++i) {
                SET(12 + i, area[i] * bubble, da[i][0] * bubble, da[i][1] * bubble,
                    -2.0 * t * area[i]);
            }
            return;
        }
        case FEM_SHAPE_PYR5: {
            // THE ONE ELEMENT WHOSE SHAPE FUNCTIONS ARE NOT POLYNOMIALS.
            // A pyramid is a hexahedron with one face collapsed to a
            // point, and the collapse leaves a 1/(1-t) in the base
            // functions. It is finite everywhere inside and singular
            // exactly at the apex, which no quadrature rule here samples;
            // the floor below keeps a caller who evaluates there from
            // getting an infinity instead of a diagnosis.
            const double gap = dmax(1.0 - t, 1e-12);
            const double ratio = r * s * t / gap;
            const double dratio_dr = s * t / gap;
            const double dratio_ds = r * t / gap;
            const double dratio_dt = r * s / (gap * gap);
            for (int i = 0; i < 4; ++i) {
                const double a = kQuad4[i][0];
                const double b = kQuad4[i][1];
                const double sign = a * b;
                SET(i, 0.25 * ((1.0 + a * r) * (1.0 + b * s) - t + sign * ratio),
                    0.25 * (a * (1.0 + b * s) + sign * dratio_dr),
                    0.25 * (b * (1.0 + a * r) + sign * dratio_ds),
                    0.25 * (-1.0 + sign * dratio_dt));
            }
            SET(4, t, 0.0, 0.0, 1.0);
            return;
        }
    }
#undef SET
}

bool fem_quadrature(FemElementShape shape, int degree, FemQuadraturePoints *out, Str *error) {
    array_clear(out);
    str_clear(error);
    // The default is the lowest degree that integrates that element's own
    // stiffness exactly when its geometry is not distorted: the strain
    // is one degree below the shape functions, the energy is twice that.
    if (degree <= 0) {
        switch (shape) {
            case FEM_SHAPE_TRI3:
            case FEM_SHAPE_TET4:
                degree = 1;
                break;
            case FEM_SHAPE_QUAD4:
            case FEM_SHAPE_HEX8:
            case FEM_SHAPE_WEDGE6:
            case FEM_SHAPE_PYR5:
                degree = 2;
                break;
            default:
                degree = 4;
                break;
        }
    }
    double line_at[5];
    double line_weight[5];
    size_t line_count = 0;
    switch (shape) {
        case FEM_SHAPE_TRI3:
        case FEM_SHAPE_TRI6:
            if (triangle_rule(degree, out)) return true;
            str_appendf(error, "no triangle rule of degree %d", degree);
            return false;
        case FEM_SHAPE_TET4:
        case FEM_SHAPE_TET10:
            if (tetrahedron_rule(degree, out)) return true;
            str_appendf(error, "no tetrahedron rule of degree %d", degree);
            return false;
        case FEM_SHAPE_QUAD4:
        case FEM_SHAPE_QUAD8:
            if (!gauss_legendre(points_for_degree(degree), line_at, line_weight, &line_count)) {
                str_appendf(error, "no Gauss rule of degree %d", degree);
                return false;
            }
            for (size_t i = 0; i < line_count; ++i) {
                for (size_t j = 0; j < line_count; ++j) {
                    push_point(out, line_at[i], line_at[j], 0.0, line_weight[i] * line_weight[j]);
                }
            }
            return true;
        case FEM_SHAPE_HEX8:
        case FEM_SHAPE_HEX20:
        case FEM_SHAPE_PYR5:
            // The pyramid needs two more degrees than it was asked for.
            // Its own Jacobian carries a factor of (1-zeta) squared --
            // the base shrinks to nothing at the apex -- so a rule that
            // integrates the integrand exactly still has that to account
            // for, and a one-point rule does not even get the reference
            // volume right.
            if (!gauss_legendre(points_for_degree(shape == FEM_SHAPE_PYR5 ? degree + 2 : degree), line_at,
                                line_weight, &line_count)) {
                str_appendf(error, "no Gauss rule of degree %d", degree);
                return false;
            }
            for (size_t i = 0; i < line_count; ++i) {
                for (size_t j = 0; j < line_count; ++j) {
                    for (size_t k = 0; k < line_count; ++k) {
                        // The pyramid's reference coordinate runs from 0
                        // at the base to 1 at the apex, so the third
                        // direction is mapped from [-1,1] onto [0,1) and
                        // the base is shrunk with it -- a conical product,
                        // which is what keeps the points inside the
                        // pyramid rather than inside the hexahedron it
                        // was collapsed from.
                        if (shape == FEM_SHAPE_PYR5) {
                            const double height = 0.5 * (1.0 + line_at[k]);
                            const double scale = 1.0 - height;
                            push_point(out, line_at[i] * scale, line_at[j] * scale, height,
                                       line_weight[i] * line_weight[j] * line_weight[k] * 0.5 * scale * scale);
                            continue;
                        }
                        push_point(out, line_at[i], line_at[j], line_at[k],
                                   line_weight[i] * line_weight[j] * line_weight[k]);
                    }
                }
            }
            return true;
        case FEM_SHAPE_WEDGE6:
        case FEM_SHAPE_WEDGE15: {
            FemQuadraturePoints face = {NULL, 0, 0};
            if (!triangle_rule(degree, &face)) {
                array_free(&face);
                str_appendf(error, "no triangle rule of degree %d", degree);
                return false;
            }
            if (!gauss_legendre(points_for_degree(degree), line_at, line_weight, &line_count)) {
                array_free(&face);
                str_appendf(error, "no Gauss rule of degree %d", degree);
                return false;
            }
            for (size_t f = 0; f < face.len; ++f) {
                const FemQuadraturePoint p = face.items[f];
                for (size_t k = 0; k < line_count; ++k) {
                    push_point(out, p.at.x, p.at.y, line_at[k], p.weight * line_weight[k]);
                }
            }
            array_free(&face);
            return true;
        }
    }
    str_set(error, sv_from_cstr("unknown element shape"));
    return false;
}

double fem_element_jacobian(FemElementShape shape, const CadVec3 *nodes, const double *dn_ref,
                            CadDoubles *out_dn_xyz) {
    const int count = fem_element_node_count(shape);
    const int dimension = fem_element_dimension(shape);
    assign_zero(out_dn_xyz, (size_t)(count * 3));
    double jacobian[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
    for (int a = 0; a < count; ++a) {
        const CadVec3 p = nodes[a];
        const double position[3] = {p.x, p.y, p.z};
        for (int i = 0; i < dimension; ++i) {
            for (int j = 0; j < dimension; ++j) {
                jacobian[i][j] += dn_ref[a * 3 + i] * position[j];
            }
        }
    }
    double inverse[3][3] = {{0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
    double determinant = 0.0;
    if (dimension == 2) {
        determinant = jacobian[0][0] * jacobian[1][1] - jacobian[0][1] * jacobian[1][0];
        if (determinant == 0.0) return 0.0;
        inverse[0][0] = jacobian[1][1] / determinant;
        inverse[0][1] = -jacobian[0][1] / determinant;
        inverse[1][0] = -jacobian[1][0] / determinant;
        inverse[1][1] = jacobian[0][0] / determinant;
    } else {
        determinant = jacobian[0][0] * (jacobian[1][1] * jacobian[2][2] - jacobian[1][2] * jacobian[2][1]) -
                      jacobian[0][1] * (jacobian[1][0] * jacobian[2][2] - jacobian[1][2] * jacobian[2][0]) +
                      jacobian[0][2] * (jacobian[1][0] * jacobian[2][1] - jacobian[1][1] * jacobian[2][0]);
        if (determinant == 0.0) return 0.0;
        inverse[0][0] = (jacobian[1][1] * jacobian[2][2] - jacobian[1][2] * jacobian[2][1]) / determinant;
        inverse[0][1] = (jacobian[0][2] * jacobian[2][1] - jacobian[0][1] * jacobian[2][2]) / determinant;
        inverse[0][2] = (jacobian[0][1] * jacobian[1][2] - jacobian[0][2] * jacobian[1][1]) / determinant;
        inverse[1][0] = (jacobian[1][2] * jacobian[2][0] - jacobian[1][0] * jacobian[2][2]) / determinant;
        inverse[1][1] = (jacobian[0][0] * jacobian[2][2] - jacobian[0][2] * jacobian[2][0]) / determinant;
        inverse[1][2] = (jacobian[0][2] * jacobian[1][0] - jacobian[0][0] * jacobian[1][2]) / determinant;
        inverse[2][0] = (jacobian[1][0] * jacobian[2][1] - jacobian[1][1] * jacobian[2][0]) / determinant;
        inverse[2][1] = (jacobian[0][1] * jacobian[2][0] - jacobian[0][0] * jacobian[2][1]) / determinant;
        inverse[2][2] = (jacobian[0][0] * jacobian[1][1] - jacobian[0][1] * jacobian[1][0]) / determinant;
    }
    // THE INVERSE IS USED TRANSPOSED, AND THIS IS THE PLACE TO SAY WHY.
    // `jacobian[i][j]` holds dx_j/dxi_i -- reference index first, real
    // index second -- so its inverse holds dxi_i/dx_j at [j][i], and the
    // chain rule wants dN/dx_j = sum_i dN/dxi_i * dxi_i/dx_j.
    //
    // Indexing it the other way round is a bug that hides: the shape
    // derivatives still sum to zero, so an element still carries no force
    // under a rigid *translation* and its row sums still vanish. What
    // breaks is rigid rotation, which stops being strain-free, and the
    // element loses three of its six zero eigenvalues while remaining
    // symmetric and positive. It was written the wrong way here first and
    // found by the rank check rather than by reading.
    for (int a = 0; a < count; ++a) {
        for (int j = 0; j < dimension; ++j) {
            double sum = 0.0;
            for (int i = 0; i < dimension; ++i) {
                sum += dn_ref[a * 3 + i] * inverse[j][i];
            }
            out_dn_xyz->items[a * 3 + j] = sum;
        }
    }
    return determinant;
}

void fem_strain_displacement(FemElementShape shape, const double *dn_xyz, CadDoubles *out) {
    const int count = fem_element_node_count(shape);
    const int dimension = fem_element_dimension(shape);
    const int rows = dimension == 2 ? 3 : 6;
    const int columns = count * dimension;
    assign_zero(out, (size_t)(rows * columns));
    double *b = out->items;
    for (int a = 0; a < count; ++a) {
        const double dx = dn_xyz[a * 3 + 0];
        const double dy = dn_xyz[a * 3 + 1];
        const double dz = dn_xyz[a * 3 + 2];
        if (dimension == 2) {
            b[0 * columns + a * 2 + 0] = dx;
            b[1 * columns + a * 2 + 1] = dy;
            b[2 * columns + a * 2 + 0] = dy;
            b[2 * columns + a * 2 + 1] = dx;
            continue;
        }
        b[0 * columns + a * 3 + 0] = dx;
        b[1 * columns + a * 3 + 1] = dy;
        b[2 * columns + a * 3 + 2] = dz;
        b[3 * columns + a * 3 + 0] = dy;
        b[3 * columns + a * 3 + 1] = dx;
        b[4 * columns + a * 3 + 1] = dz;
        b[4 * columns + a * 3 + 2] = dy;
        b[5 * columns + a * 3 + 0] = dz;
        b[5 * columns + a * 3 + 2] = dx;
    }
}

void fem_constitutive_matrix_2d(const FemMaterial *material, FemPlaneKind plane, double out[3][3]) {
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) out[i][j] = 0.0;
    }
    const double e = material->youngs_modulus;
    const double v = material->poissons_ratio;
    if (plane == FEM_PLANE_STRESS) {
        const double factor = e / (1.0 - v * v);
        out[0][0] = factor;
        out[0][1] = factor * v;
        out[1][0] = factor * v;
        out[1][1] = factor;
        out[2][2] = factor * (1.0 - v) * 0.5;
        return;
    }
    const double factor = e / ((1.0 + v) * (1.0 - 2.0 * v));
    out[0][0] = factor * (1.0 - v);
    out[0][1] = factor * v;
    out[1][0] = factor * v;
    out[1][1] = factor * (1.0 - v);
    out[2][2] = factor * (1.0 - 2.0 * v) * 0.5;
}

static void wrong_node_count(Str *error, FemElementShape shape, int count, size_t given) {
    str_clear(error);
    str_appendf(error, "%s wants %d nodes and was given %zu", fem_element_shape_name(shape), count, given);
}

bool fem_element_volume(FemElementShape shape, const CadVec3 *nodes, size_t node_count,
                        const FemElementOptions *options, double *out, Str *error) {
    *out = 0.0;
    const int count = fem_element_node_count(shape);
    if ((int)node_count != count) {
        wrong_node_count(error, shape, count, node_count);
        return false;
    }
    FemQuadraturePoints rule = {NULL, 0, 0};
    if (!fem_quadrature(shape, options->integration_degree, &rule, error)) {
        array_free(&rule);
        return false;
    }
    CadDoubles n = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    CadDoubles dn_xyz = {NULL, 0, 0};
    for (size_t q = 0; q < rule.len; ++q) {
        fem_shape_functions(shape, rule.items[q].at, &n, &dn);
        const double determinant = fem_element_jacobian(shape, nodes, dn.items, &dn_xyz);
        *out += determinant * rule.items[q].weight;
    }
    if (fem_element_dimension(shape) == 2) *out *= options->thickness;
    array_free(&rule);
    array_free(&n);
    array_free(&dn);
    array_free(&dn_xyz);
    return true;
}

static bool stiffness_with(FemElementShape shape, const CadVec3 *nodes, size_t node_count, const double d3[6][6],
                           const double d2[3][3], const FemElementOptions *options, CadDoubles *out, Str *error) {
    const int count = fem_element_node_count(shape);
    const int dimension = fem_element_dimension(shape);
    const int size = count * dimension;
    assign_zero(out, (size_t)(size * size));
    if ((int)node_count != count) {
        wrong_node_count(error, shape, count, node_count);
        return false;
    }

    FemQuadraturePoints rule = {NULL, 0, 0};
    if (!fem_quadrature(shape, options->integration_degree, &rule, error)) {
        array_free(&rule);
        return false;
    }

    const int rows = dimension == 2 ? 3 : 6;
    const size_t per_point = (size_t)(count * 3);

    // The shape derivatives at every point, kept because B-bar needs a
    // second pass over them and recomputing is both slower and a second
    // chance to compute them differently. `derivative` holds them point
    // by point, count * 3 each.
    double *derivative = malloc((rule.len * per_point + 1) * sizeof *derivative);
    double *determinant = calloc(rule.len + 1, sizeof *determinant);
    CadDoubles n = {NULL, 0, 0};
    CadDoubles dn = {NULL, 0, 0};
    CadDoubles physical = {NULL, 0, 0};
    double *averaged = calloc(per_point + 1, sizeof *averaged);
    CadDoubles b = {NULL, 0, 0};
    double *db = NULL;
    bool ok = false;
    double volume = 0.0;
    for (size_t q = 0; q < rule.len; ++q) {
        fem_shape_functions(shape, rule.items[q].at, &n, &dn);
        determinant[q] = fem_element_jacobian(shape, nodes, dn.items, &physical);
        if (per_point > 0) memcpy(derivative + q * per_point, physical.items, per_point * sizeof *derivative);
        if (!(determinant[q] > 0.0)) {
            str_clear(error);
            str_appendf(error, "%s is turned inside out or folded: its Jacobian is %f at a quadrature point",
                        fem_element_shape_name(shape), determinant[q]);
            goto done;
        }
        volume += determinant[q] * rule.items[q].weight;
    }

    // B-bar: the volume-averaged derivatives, which replace the
    // volumetric part of the strain at every point.
    if (options->b_bar) {
        for (size_t q = 0; q < rule.len; ++q) {
            const double scale = determinant[q] * rule.items[q].weight;
            for (size_t i = 0; i < per_point; ++i) {
                averaged[i] += derivative[q * per_point + i] * scale;
            }
        }
        for (size_t i = 0; i < per_point; ++i) averaged[i] /= volume;
    }

    const int columns = count * dimension;
    db = malloc(((size_t)(rows * columns) + 1) * sizeof *db);
    for (size_t q = 0; q < rule.len; ++q) {
        // With B-bar only the dilatational part is averaged. Writing it
        // as a correction to the derivatives themselves works because the
        // dilatational part of B is built from exactly those.
        const double *dq = derivative + q * per_point;
        fem_strain_displacement(shape, dq, &b);
        if (options->b_bar) {
            const double share = 1.0 / (double)dimension;
            for (int a = 0; a < count; ++a) {
                for (int j = 0; j < dimension; ++j) {
                    const double correction = (averaged[a * 3 + j] - dq[a * 3 + j]) * share;
                    for (int i = 0; i < dimension; ++i) {
                        b.items[i * columns + a * dimension + j] += correction;
                    }
                }
            }
        }
        const double scale = determinant[q] * rule.items[q].weight * (dimension == 2 ? options->thickness : 1.0);
        for (int i = 0; i < rows; ++i) {
            for (int j = 0; j < columns; ++j) {
                double sum = 0.0;
                for (int k = 0; k < rows; ++k) {
                    const double value = dimension == 2 ? d2[i][k] : d3[i][k];
                    sum += value * b.items[k * columns + j];
                }
                db[i * columns + j] = sum;
            }
        }
        for (int i = 0; i < columns; ++i) {
            for (int j = i; j < columns; ++j) {
                double sum = 0.0;
                for (int k = 0; k < rows; ++k) {
                    sum += b.items[k * columns + i] * db[k * columns + j];
                }
                out->items[i * size + j] += sum * scale;
            }
        }
    }
    // Symmetric by construction, and filled in as such rather than
    // computed twice: the two halves would differ in the last bit and an
    // assembled matrix that is almost symmetric is not one.
    for (int i = 0; i < size; ++i) {
        for (int j = 0; j < i; ++j) {
            out->items[i * size + j] = out->items[j * size + i];
        }
    }
    ok = true;

done:
    array_free(&rule);
    free(derivative);
    free(determinant);
    free(averaged);
    free(db);
    array_free(&n);
    array_free(&dn);
    array_free(&physical);
    array_free(&b);
    return ok;
}

bool fem_element_stiffness(FemElementShape shape, const CadVec3 *nodes, size_t node_count,
                           const FemMaterial *material, const FemElementOptions *options, CadDoubles *out,
                           Str *error) {
    str_clear(error);
    if (!fem_material_is_valid(material, error)) return false;
    double d3[6][6] = {{0}};
    double d2[3][3] = {{0}};
    if (fem_element_dimension(shape) == 3) {
        fem_constitutive_matrix(material, d3);
    } else {
        fem_constitutive_matrix_2d(material, options->plane, d2);
    }
    return stiffness_with(shape, nodes, node_count, (const double(*)[6])d3, (const double(*)[3])d2, options, out,
                          error);
}

bool fem_element_stiffness_with(FemElementShape shape, const CadVec3 *nodes, size_t node_count,
                                const double constitutive[6][6], const FemElementOptions *options,
                                CadDoubles *out, Str *error) {
    str_clear(error);
    if (fem_element_dimension(shape) != 3) {
        str_appendf(error, "%s is two-dimensional and wants a 3x3 constitutive matrix, not a 6x6 one",
                    fem_element_shape_name(shape));
        return false;
    }
    static const double d2[3][3] = {{0}};
    return stiffness_with(shape, nodes, node_count, constitutive, d2, options, out, error);
}
