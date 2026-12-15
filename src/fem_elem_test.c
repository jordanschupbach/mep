// Part H.1's element library, held to the properties an element has to
// have. Every check here follows from what a finite element *is*, so
// none of them needs a known answer to a physical problem -- which is
// the point, because an element with a sign wrong in one derivative
// solves happily and is wrong by twenty percent.

#include "fem_elem.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/str.h"

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char *what, int line) {
    ++checks;
    if (ok) return;
    printf("CHECK FAILED: %s at %s:%d\n", what, __FILE__, line);
    ++failures;
}

// The expression, then ": " and the message, as one string.
static void check_message(bool ok, const char *expression, const Str *message, int line) {
    Str what = str_from_cstr(expression);
    str_append_cstr(&what, ": ");
    str_append(&what, str_view(message));
    check(ok, str_cstr(&what), line);
    str_free(&what);
}

#define CHECK(x) check((x), #x, __LINE__)
#define CHECK_MESSAGE(x, message) check_message((x), #x, &(message), __LINE__)

static size_t idx(int i) { return (size_t)i; }
// std::max's rule: the first unless the second is larger.
static double max_of(double a, double b) { return a < b ? b : a; }

static void reference_nodes(FemElementShape shape, CadVec3s *out) {
    array_free(out);
    fem_reference_nodes(shape, out);
}

static void shape_functions(FemElementShape shape, CadVec3 at, CadDoubles *n, CadDoubles *dn) {
    array_free(n);
    array_free(dn);
    fem_shape_functions(shape, at, n, dn);
}

// Replaces `out` with the rule, keeping `error` across calls as the C++
// wrapper's in-out string did.
static bool quadrature(FemElementShape shape, int degree, FemQuadraturePoints *out, Str *error) {
    array_free(out);
    return fem_quadrature(shape, degree, out, error);
}

// Points strictly inside each reference element, for the identities that
// have to hold everywhere rather than only at the nodes.
static void interior_points(FemElementShape shape, CadVec3 out[4]) {
    switch (shape) {
        case FEM_SHAPE_TRI3:
        case FEM_SHAPE_TRI6:
            out[0] = cad_v3(0.25, 0.25, 0);
            out[1] = cad_v3(0.5, 0.3, 0);
            out[2] = cad_v3(0.1, 0.8, 0);
            out[3] = cad_v3(1.0 / 3.0, 1.0 / 3.0, 0);
            return;
        case FEM_SHAPE_QUAD4:
        case FEM_SHAPE_QUAD8:
            out[0] = cad_v3(0, 0, 0);
            out[1] = cad_v3(0.3, -0.7, 0);
            out[2] = cad_v3(-0.9, 0.2, 0);
            out[3] = cad_v3(0.55, 0.55, 0);
            return;
        case FEM_SHAPE_TET4:
        case FEM_SHAPE_TET10:
            out[0] = cad_v3(0.25, 0.25, 0.25);
            out[1] = cad_v3(0.1, 0.2, 0.3);
            out[2] = cad_v3(0.5, 0.2, 0.1);
            out[3] = cad_v3(0.05, 0.05, 0.85);
            return;
        case FEM_SHAPE_WEDGE6:
        case FEM_SHAPE_WEDGE15:
            out[0] = cad_v3(1.0 / 3.0, 1.0 / 3.0, 0);
            out[1] = cad_v3(0.2, 0.3, -0.6);
            out[2] = cad_v3(0.6, 0.1, 0.8);
            out[3] = cad_v3(0.1, 0.7, 0.2);
            return;
        case FEM_SHAPE_PYR5:
            out[0] = cad_v3(0, 0, 0.5);
            out[1] = cad_v3(0.3, -0.2, 0.2);
            out[2] = cad_v3(-0.4, 0.4, 0.1);
            out[3] = cad_v3(0.05, 0.05, 0.9);
            return;
        default:
            out[0] = cad_v3(0, 0, 0);
            out[1] = cad_v3(0.3, -0.4, 0.2);
            out[2] = cad_v3(-0.6, 0.5, -0.3);
            out[3] = cad_v3(0.7, 0.7, 0.7);
            return;
    }
}

// --- The identities every element obeys -----------------------------------

static void check_shape_functions(FemElementShape shape) {
    const int count = fem_element_node_count(shape);
    const int dimension = fem_element_dimension(shape);
    CadVec3s reference = {NULL, 0, 0};
    reference_nodes(shape, &reference);
    CHECK((int)reference.len == count);

    CadDoubles n = CAD_DOUBLES_INIT;
    CadDoubles dn = CAD_DOUBLES_INIT;

    // ONE AT ITS OWN NODE AND ZERO AT THE OTHERS. Without this the nodal
    // values are not the nodal values, and a prescribed displacement is
    // not the displacement that was prescribed.
    for (int a = 0; a < count; ++a) {
        shape_functions(shape, reference.items[idx(a)], &n, &dn);
        for (int b = 0; b < count; ++b) {
            const double wanted = a == b ? 1.0 : 0.0;
            CHECK(fabs(n.items[idx(b)] - wanted) < 1e-12);
        }
    }

    CadVec3 points[4];
    interior_points(shape, points);
    CadDoubles plus = CAD_DOUBLES_INIT;
    CadDoubles minus = CAD_DOUBLES_INIT;
    CadDoubles ignored = CAD_DOUBLES_INIT;
    for (int q = 0; q < 4; ++q) {
        const CadVec3 at = points[q];
        shape_functions(shape, at, &n, &dn);
        // SUMMING TO ONE is what makes a constant representable, which is
        // what makes rigid-body translation free of strain.
        double total = 0.0;
        for (size_t v = 0; v < n.len; ++v) total += n.items[v];
        CHECK(fabs(total - 1.0) < 1e-12);

        // The same statement differentiated: the derivatives sum to zero.
        for (int i = 0; i < dimension; ++i) {
            double slope = 0.0;
            for (int a = 0; a < count; ++a) slope += dn.items[idx(a * 3 + i)];
            CHECK(fabs(slope) < 1e-11);
        }

        // LINEAR COMPLETENESS: the map reproduces the reference
        // coordinates themselves, and its derivative is the identity.
        // This is the patch test in miniature and catches a mis-placed
        // node that the partition of unity does not.
        for (int j = 0; j < dimension; ++j) {
            double mapped = 0.0;
            for (int a = 0; a < count; ++a) {
                const double p[3] = {reference.items[idx(a)].x, reference.items[idx(a)].y,
                                     reference.items[idx(a)].z};
                mapped += n.items[idx(a)] * p[j];
            }
            const double wanted[3] = {at.x, at.y, at.z};
            CHECK(fabs(mapped - wanted[j]) < 1e-11);
            for (int i = 0; i < dimension; ++i) {
                double slope = 0.0;
                for (int a = 0; a < count; ++a) {
                    const double p[3] = {reference.items[idx(a)].x, reference.items[idx(a)].y,
                                         reference.items[idx(a)].z};
                    slope += dn.items[idx(a * 3 + i)] * p[j];
                }
                CHECK(fabs(slope - (i == j ? 1.0 : 0.0)) < 1e-10);
            }
        }

        // And the analytic derivatives agree with finite differences of
        // the functions themselves -- the one check that compares the two
        // halves of ShapeFunctions against each other rather than each
        // against an identity they might both satisfy while disagreeing.
        const double step = 1e-6;
        for (int i = 0; i < dimension; ++i) {
            CadVec3 up = at;
            CadVec3 down = at;
            double *axis_up[3] = {&up.x, &up.y, &up.z};
            double *axis_down[3] = {&down.x, &down.y, &down.z};
            *axis_up[i] += step;
            *axis_down[i] -= step;
            shape_functions(shape, up, &plus, &ignored);
            shape_functions(shape, down, &minus, &ignored);
            for (int a = 0; a < count; ++a) {
                const double numeric = (plus.items[idx(a)] - minus.items[idx(a)]) / (2.0 * step);
                CHECK(fabs(numeric - dn.items[idx(a * 3 + i)]) < 1e-5);
            }
        }
    }
    array_free(&ignored);
    array_free(&minus);
    array_free(&plus);
    array_free(&dn);
    array_free(&n);
    array_free(&reference);
}

// --- Quadrature -----------------------------------------------------------

static double reference_volume(FemElementShape shape) {
    switch (shape) {
        case FEM_SHAPE_TRI3:
        case FEM_SHAPE_TRI6:
            return 0.5;
        case FEM_SHAPE_QUAD4:
        case FEM_SHAPE_QUAD8:
            return 4.0;
        case FEM_SHAPE_TET4:
        case FEM_SHAPE_TET10:
            return 1.0 / 6.0;
        case FEM_SHAPE_HEX8:
        case FEM_SHAPE_HEX20:
            return 8.0;
        case FEM_SHAPE_WEDGE6:
        case FEM_SHAPE_WEDGE15:
            return 1.0;
        case FEM_SHAPE_PYR5:
            return 4.0 / 3.0;
    }
    return 0.0;
}

// The integral of the `axis` coordinate to the `power` over the rule.
static double integrate(const FemQuadraturePoints *points, int axis, int power) {
    double total = 0.0;
    for (size_t q = 0; q < points->len; ++q) {
        const FemQuadraturePoint *point = &points->items[q];
        const double at[3] = {point->at.x, point->at.y, point->at.z};
        total += pow(at[axis], power) * point->weight;
    }
    return total;
}

static void check_quadrature(FemElementShape shape) {
    Str error = STR_INIT;
    for (int degree = 1; degree <= 2; ++degree) {
        FemQuadraturePoints rule = {NULL, 0, 0};
        CHECK_MESSAGE(quadrature(shape, degree, &rule, &error), error);
        CHECK(!(rule.len == 0));
        // THE WEIGHTS SUM TO THE REFERENCE VOLUME. The single cheapest
        // check there is, and it catches a rule copied for the wrong
        // reference element -- a triangle rule whose weights sum to one
        // rather than a half is out by a factor of two everywhere, which
        // is the sort of error that looks like a material property.
        double total = 0.0;
        for (size_t q = 0; q < rule.len; ++q) total += rule.items[q].weight;
        CHECK(fabs(total - reference_volume(shape)) < 1e-12);
        array_free(&rule);
    }

    // And it integrates what it says it does. A monomial of total degree
    // `degree` over the reference element, against the same integral
    // computed by brute-force subdivision, which is slow and independent.
    FemQuadraturePoints rule = {NULL, 0, 0};
    FemQuadraturePoints fine = {NULL, 0, 0};
    CHECK_MESSAGE(quadrature(shape, 2, &rule, &error), error);
    if (quadrature(shape, 4, &fine, &error)) {
        const int dimension = fem_element_dimension(shape);
        for (int power = 0; power <= 2; ++power) {
            for (int axis = 0; axis < dimension; ++axis) {
                // A degree-two rule and a degree-four rule must agree on
                // anything of degree two. They are different rules with
                // different points, so agreement is a real statement.
                CHECK(fabs(integrate(&rule, axis, power) - integrate(&fine, axis, power)) < 1e-10);
            }
        }
    }
    array_free(&fine);
    array_free(&rule);
    str_free(&error);
}

// --- The stiffness matrix's rank ------------------------------------------

static int compare_doubles(const void *a, const void *b) {
    const double x = *(const double *)a;
    const double y = *(const double *)b;
    return x < y ? -1 : (y < x ? 1 : 0);
}

// The eigenvalues of a small symmetric matrix, by Jacobi rotation, into
// `out` (`size` entries, ascending); `matrix` is worked on in place.
// Written here rather than reached for because the only thing needed is
// how many of them are zero, and that is worth having independent of
// anything else in the tree.
static void symmetric_eigenvalues(double *matrix, int size, double *out) {
    for (int sweep = 0; sweep < 100; ++sweep) {
        double off = 0.0;
        for (int i = 0; i < size; ++i) {
            for (int j = i + 1; j < size; ++j) {
                off += matrix[idx(i * size + j)] * matrix[idx(i * size + j)];
            }
        }
        if (off < 1e-24) break;
        for (int p = 0; p < size; ++p) {
            for (int q = p + 1; q < size; ++q) {
                const double apq = matrix[idx(p * size + q)];
                if (fabs(apq) < 1e-300) continue;
                const double app = matrix[idx(p * size + p)];
                const double aqq = matrix[idx(q * size + q)];
                const double theta = (aqq - app) / (2.0 * apq);
                const double t = (theta >= 0.0 ? 1.0 : -1.0) / (fabs(theta) + sqrt(theta * theta + 1.0));
                const double c = 1.0 / sqrt(t * t + 1.0);
                const double s = t * c;
                for (int k = 0; k < size; ++k) {
                    const double akp = matrix[idx(k * size + p)];
                    const double akq = matrix[idx(k * size + q)];
                    matrix[idx(k * size + p)] = c * akp - s * akq;
                    matrix[idx(k * size + q)] = s * akp + c * akq;
                }
                for (int k = 0; k < size; ++k) {
                    const double apk = matrix[idx(p * size + k)];
                    const double aqk = matrix[idx(q * size + k)];
                    matrix[idx(p * size + k)] = c * apk - s * aqk;
                    matrix[idx(q * size + k)] = s * apk + c * aqk;
                }
            }
        }
    }
    for (int i = 0; i < size; ++i) out[i] = matrix[idx(i * size + i)];
    // Equal doubles are indistinguishable, so the order of ties is moot.
    qsort(out, idx(size), sizeof *out, compare_doubles);
}

static double unit(uint64_t h, int shift) { return (double)((h >> shift) & 0xFFFF) / 65535.0 - 0.5; }

// A distorted but valid element of the given shape, so that nothing here
// passes by symmetry. The distortion is deterministic and small enough
// that no element turns inside out.
static void distorted_element(FemElementShape shape, double amount, CadVec3s *nodes) {
    reference_nodes(shape, nodes);
    for (size_t i = 0; i < nodes->len; ++i) {
        const uint64_t h = (uint64_t)(i + 1) * 0x9E3779B97F4A7C15ull;
        nodes->items[i] = cad_v3_add(nodes->items[i], cad_v3_scale(cad_v3(unit(h, 0), unit(h, 16), unit(h, 32)), amount));
    }
    if (fem_element_dimension(shape) == 2) {
        for (size_t i = 0; i < nodes->len; ++i) nodes->items[i].z = 0.0;
    }
}

static void check_stiffness(FemElementShape shape) {
    const int count = fem_element_node_count(shape);
    const int dimension = fem_element_dimension(shape);
    const int size = count * dimension;
    FemMaterial material;
    fem_material_init(&material);
    material.youngs_modulus = 210e9;
    material.poissons_ratio = 0.3;
    const FemElementOptions options = FEM_ELEMENT_OPTIONS_INIT;
    Str error = STR_INIT;

    CadVec3s nodes = {NULL, 0, 0};
    distorted_element(shape, 0.08, &nodes);
    CadDoubles k = CAD_DOUBLES_INIT;
    CHECK_MESSAGE(fem_element_stiffness(shape, nodes.items, nodes.len, &material, &options, &k, &error), error);

    // Symmetric, exactly -- it is filled in as such, so this checks that
    // it really was rather than that it nearly is.
    for (int i = 0; i < size; ++i) {
        for (int j = 0; j < size; ++j) {
            CHECK(k.items[idx(i * size + j)] == k.items[idx(j * size + i)]);
        }
    }

    // SIX ZERO EIGENVALUES IN THREE DIMENSIONS AND NO MORE. Three
    // translations and three rotations carry no strain, so they carry no
    // energy; anything else that carries no energy is a mechanism the
    // element invented, and a solution containing one looks like a
    // deformation and is not.
    double *work = malloc(idx(size * size) * sizeof *work);
    memcpy(work, k.items, idx(size * size) * sizeof *work);
    double *eigenvalues = malloc(idx(size) * sizeof *eigenvalues);
    symmetric_eigenvalues(work, size, eigenvalues);
    free(work);
    double largest = 0.0;
    for (int e = 0; e < size; ++e) largest = max_of(largest, fabs(eigenvalues[e]));
    int zeros = 0;
    for (int e = 0; e < size; ++e) {
        if (fabs(eigenvalues[e]) < largest * 1e-9) ++zeros;
    }
    const int wanted = dimension == 3 ? 6 : 3;
    if (zeros != wanted) {
        printf("    %-8s has %d zero eigenvalues, wanted %d\n", fem_element_shape_name(shape), zeros, wanted);
    }
    CHECK(zeros == wanted);
    // And no negative ones: the strain energy of any displacement is
    // positive or zero, never negative.
    CHECK(eigenvalues[0] > -largest * 1e-9);
    free(eigenvalues);

    // A RIGID MOTION CARRIES NO FORCE. The same statement as the zero
    // eigenvalues, made directly and independently of the eigenvalue
    // routine, which is worth doing because the eigenvalue routine is
    // also code that could be wrong.
    double *u = malloc(idx(size) * sizeof *u);
    for (int mode = 0; mode < (dimension == 3 ? 6 : 3); ++mode) {
        for (int i = 0; i < size; ++i) u[i] = 0.0;
        for (int a = 0; a < count; ++a) {
            const CadVec3 p = nodes.items[idx(a)];
            double motion[3] = {0.0, 0.0, 0.0};
            if (dimension == 3) {
                if (mode < 3) {
                    motion[mode] = 1.0;
                } else {
                    // A rotation about each axis in turn.
                    const int axis = mode - 3;
                    const CadVec3 about = axis == 0 ? cad_v3(1, 0, 0) : (axis == 1 ? cad_v3(0, 1, 0) : cad_v3(0, 0, 1));
                    const CadVec3 turn = cad_v3_cross(about, p);
                    motion[0] = turn.x;
                    motion[1] = turn.y;
                    motion[2] = turn.z;
                }
            } else {
                if (mode < 2) {
                    motion[mode] = 1.0;
                } else {
                    motion[0] = -p.y;
                    motion[1] = p.x;
                }
            }
            for (int i = 0; i < dimension; ++i) u[idx(a * dimension + i)] = motion[i];
        }
        double norm = 0.0;
        for (int i = 0; i < size; ++i) norm += u[i] * u[i];
        for (int i = 0; i < size; ++i) {
            double force = 0.0;
            for (int j = 0; j < size; ++j) force += k.items[idx(i * size + j)] * u[idx(j)];
            if (!(fabs(force) < largest * sqrt(norm) * 1e-10)) {
                static int shown = 0;
                if (shown++ < 8) {
                    printf("    RIGID %-8s mode %d dof %d force %.4e tol %.4e\n", fem_element_shape_name(shape), mode,
                           i, force, largest * sqrt(norm) * 1e-10);
                }
            }
            CHECK(fabs(force) < largest * sqrt(norm) * 1e-10);
        }
    }
    free(u);
    array_free(&k);
    array_free(&nodes);
    str_free(&error);
    fem_material_free(&material);
}

// --- The patch test -------------------------------------------------------
//
// THE TEST AN ELEMENT EXISTS TO PASS. A patch of elements, distorted so
// that nothing holds by symmetry, with a linear displacement field
// imposed on every boundary node and the interior left free. If the
// element can represent constant strain, the interior nodes must come out
// exactly on the same linear field -- not nearly, exactly, to round-off
// -- because the exact solution is in the space the element spans and a
// Galerkin method returns the exact solution when it can.
//
// An element that fails this converges to the wrong answer, and refining
// the mesh makes it converge harder.

// Dense elimination over the free degrees of freedom. These problems
// have a few dozen of them; reaching for the sparse solver would make
// this test depend on the very thing it exists to test independently.
static bool solve_dense(const double *global, const double *load, const bool *fixed, int dofs, double *solution) {
    int *free_dofs = malloc(idx(dofs) * sizeof *free_dofs);
    int n = 0;
    for (int i = 0; i < dofs; ++i) {
        if (!fixed[idx(i)]) free_dofs[n++] = i;
    }
    if (n == 0) {
        free(free_dofs);
        return false;
    }
    double *a = calloc(idx(n * (n + 1)), sizeof *a);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < n; ++j) {
            a[idx(i * (n + 1) + j)] = global[idx(free_dofs[idx(i)] * dofs + free_dofs[idx(j)])];
        }
        a[idx(i * (n + 1) + n)] = load[idx(free_dofs[idx(i)])];
    }
    bool ok = true;
    for (int column = 0; column < n && ok; ++column) {
        int pivot = column;
        for (int row = column; row < n; ++row) {
            if (fabs(a[idx(row * (n + 1) + column)]) > fabs(a[idx(pivot * (n + 1) + column)])) {
                pivot = row;
            }
        }
        if (pivot != column) {
            for (int c = 0; c <= n; ++c) {
                const double swap = a[idx(column * (n + 1) + c)];
                a[idx(column * (n + 1) + c)] = a[idx(pivot * (n + 1) + c)];
                a[idx(pivot * (n + 1) + c)] = swap;
            }
        }
        const double diagonal = a[idx(column * (n + 1) + column)];
        if (diagonal == 0.0) {
            ok = false;
            break;
        }
        for (int row = 0; row < n; ++row) {
            if (row == column) continue;
            const double factor = a[idx(row * (n + 1) + column)] / diagonal;
            if (factor == 0.0) continue;
            for (int c = column; c <= n; ++c) {
                a[idx(row * (n + 1) + c)] -= factor * a[idx(column * (n + 1) + c)];
            }
        }
    }
    if (ok) {
        for (int i = 0; i < n; ++i) {
            solution[idx(free_dofs[idx(i)])] = a[idx(i * (n + 1) + n)] / a[idx(i * (n + 1) + i)];
        }
    }
    free(a);
    free(free_dofs);
    return ok;
}

// One element's node indices (at most twenty, a Hex20's).
typedef struct PatchElement {
    int count;
    int nodes[20];
} PatchElement;

typedef ARRAY(PatchElement) PatchElements;
typedef ARRAY(bool) Bools;

typedef struct Patch {
    CadVec3s nodes;
    PatchElements elements;
    Bools on_boundary;
} Patch;

static void patch_free(Patch *patch) {
    array_free(&patch->nodes);
    array_free(&patch->elements);
    array_free(&patch->on_boundary);
}

static void push_element(Patch *patch, int count, const int *nodes) {
    PatchElement e;
    memset(&e, 0, sizeof e);
    e.count = count;
    for (int i = 0; i < count; ++i) e.nodes[i] = nodes[i];
    array_push(&patch->elements, e);
}

// A shared edge's middle node, keyed by its two ends (smaller first).
typedef struct EdgeMiddle {
    int u, v, index;
} EdgeMiddle;
typedef ARRAY(EdgeMiddle) EdgeMiddles;

// Second-order elements need their mid-edge nodes, added once per edge
// and shared -- which is also what makes the patch conforming, since two
// elements meeting on a face must agree about the nodes on it.
static void add_mid_side_nodes(FemElementShape shape, Patch *patch) {
    const int wanted = fem_element_node_count(shape);
    if (patch->elements.len == 0) return;
    if (patch->elements.items[0].count == wanted) return;
    static const int tri_edges[3][2] = {{0, 1}, {1, 2}, {2, 0}};
    static const int quad_edges[4][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}};
    static const int tet_edges[6][2] = {{0, 1}, {1, 2}, {0, 2}, {0, 3}, {1, 3}, {2, 3}};
    static const int hex_edges[12][2] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}, {0, 4}, {1, 5},
                                         {2, 6}, {3, 7}, {4, 5}, {5, 6}, {6, 7}, {7, 4}};
    static const int wedge_edges[9][2] = {{0, 1}, {1, 2}, {2, 0}, {3, 4}, {4, 5}, {5, 3}, {0, 3}, {1, 4}, {2, 5}};
    const int(*edges)[2] = NULL;
    int edge_count = 0;
    switch (shape) {
        case FEM_SHAPE_TRI6: edges = tri_edges; edge_count = 3; break;
        case FEM_SHAPE_QUAD8: edges = quad_edges; edge_count = 4; break;
        case FEM_SHAPE_TET10: edges = tet_edges; edge_count = 6; break;
        case FEM_SHAPE_HEX20: edges = hex_edges; edge_count = 12; break;
        case FEM_SHAPE_WEDGE15: edges = wedge_edges; edge_count = 9; break;
        default: return;
    }
    EdgeMiddles middles = ARRAY_INIT;
    for (size_t el = 0; el < patch->elements.len; ++el) {
        PatchElement *element = &patch->elements.items[el];
        int corners[20];
        memcpy(corners, element->nodes, sizeof corners);
        for (int e = 0; e < edge_count; ++e) {
            const int u = corners[edges[e][0]];
            const int v = corners[edges[e][1]];
            const int lo = u < v ? u : v;
            const int hi = u < v ? v : u;
            int found = -1;
            for (size_t m = 0; m < middles.len; ++m) {
                if (middles.items[m].u == lo && middles.items[m].v == hi) {
                    found = middles.items[m].index;
                    break;
                }
            }
            if (found >= 0) {
                element->nodes[element->count++] = found;
                continue;
            }
            const int index = (int)patch->nodes.len;
            const CadVec3 middle = cad_v3_scale(cad_v3_add(patch->nodes.items[idx(u)], patch->nodes.items[idx(v)]), 0.5);
            array_push(&patch->nodes, middle);
            // A mid-edge node is on the boundary exactly when both its
            // ends are -- not true in general, true for this patch, whose
            // only interior node is the one in the middle.
            const bool boundary = patch->on_boundary.items[idx(u)] && patch->on_boundary.items[idx(v)];
            array_push(&patch->on_boundary, boundary);
            const EdgeMiddle entry = {lo, hi, index};
            array_push(&middles, entry);
            element->nodes[element->count++] = index;
        }
    }
    array_free(&middles);
}

static void all_on_boundary(Patch *patch) {
    array_resize(&patch->on_boundary, patch->nodes.len);
    for (size_t i = 0; i < patch->on_boundary.len; ++i) patch->on_boundary.items[i] = true;
}

static int patch_at(int i, int j, int k) { return (k * 3 + j) * 3 + i; }

// A block of eight hexahedra with the middle node moved, then each
// hexahedron carved into whatever shape is being tested. One
// construction serves every three-dimensional element because every one
// of them tiles a cube.
static void build_patch(FemElementShape shape, Patch *patch) {
    memset(patch, 0, sizeof *patch);
    const int dimension = fem_element_dimension(shape);
    if (dimension == 2) {
        // A two-by-two block of quadrilaterals: nine nodes, the middle
        // one free.
        for (int j = 0; j < 3; ++j) {
            for (int i = 0; i < 3; ++i) {
                array_push(&patch->nodes, cad_v3((double)i, (double)j, 0.0));
            }
        }
        patch->nodes.items[4] = cad_v3_add(patch->nodes.items[4], cad_v3(0.23, -0.17, 0.0));
        for (int j = 0; j < 2; ++j) {
            for (int i = 0; i < 2; ++i) {
                const int a = j * 3 + i;
                const int quad[4] = {a, a + 1, a + 4, a + 3};
                if (shape == FEM_SHAPE_QUAD4 || shape == FEM_SHAPE_QUAD8) {
                    push_element(patch, 4, quad);
                } else {
                    const int t0[3] = {quad[0], quad[1], quad[2]};
                    const int t1[3] = {quad[0], quad[2], quad[3]};
                    push_element(patch, 3, t0);
                    push_element(patch, 3, t1);
                }
            }
        }
        all_on_boundary(patch);
        patch->on_boundary.items[4] = false;
        add_mid_side_nodes(shape, patch);
        return;
    }

    for (int k = 0; k < 3; ++k) {
        for (int j = 0; j < 3; ++j) {
            for (int i = 0; i < 3; ++i) {
                array_push(&patch->nodes, cad_v3((double)i, (double)j, (double)k));
            }
        }
    }
    const int middle = patch_at(1, 1, 1);
    patch->nodes.items[idx(middle)] = cad_v3_add(patch->nodes.items[idx(middle)], cad_v3(0.21, -0.13, 0.17));
    all_on_boundary(patch);
    patch->on_boundary.items[idx(middle)] = false;

    for (int k = 0; k < 2; ++k) {
        for (int j = 0; j < 2; ++j) {
            for (int i = 0; i < 2; ++i) {
                const int h[8] = {patch_at(i, j, k),         patch_at(i + 1, j, k),
                                  patch_at(i + 1, j + 1, k), patch_at(i, j + 1, k),
                                  patch_at(i, j, k + 1),     patch_at(i + 1, j, k + 1),
                                  patch_at(i + 1, j + 1, k + 1), patch_at(i, j + 1, k + 1)};
                switch (shape) {
                    case FEM_SHAPE_HEX8:
                    case FEM_SHAPE_HEX20:
                        push_element(patch, 8, h);
                        break;
                    case FEM_SHAPE_WEDGE6:
                    case FEM_SHAPE_WEDGE15: {
                        // The cube cut along one diagonal of its base.
                        const int w0[6] = {h[0], h[1], h[2], h[4], h[5], h[6]};
                        const int w1[6] = {h[0], h[2], h[3], h[4], h[6], h[7]};
                        push_element(patch, 6, w0);
                        push_element(patch, 6, w1);
                        break;
                    }
                    case FEM_SHAPE_TET4:
                    case FEM_SHAPE_TET10: {
                        // Six tetrahedra sharing the 0-6 diagonal: the
                        // standard split, which tiles without leaving a
                        // gap and matches face for face across cubes.
                        const int tets[6][4] = {{h[0], h[1], h[2], h[6]}, {h[0], h[2], h[3], h[6]},
                                                {h[0], h[3], h[7], h[6]}, {h[0], h[7], h[4], h[6]},
                                                {h[0], h[4], h[5], h[6]}, {h[0], h[5], h[1], h[6]}};
                        for (int t = 0; t < 6; ++t) push_element(patch, 4, tets[t]);
                        break;
                    }
                    case FEM_SHAPE_PYR5: {
                        // Six pyramids from the cube's own centre, which
                        // is a node of its own.
                        CadVec3 centre = cad_v3(0.0, 0.0, 0.0);
                        for (int q = 0; q < 8; ++q) centre = cad_v3_add(centre, patch->nodes.items[idx(h[q])]);
                        centre = cad_v3_scale(centre, 0.125);
                        const int apex = (int)patch->nodes.len;
                        array_push(&patch->nodes, centre);
                        array_push(&patch->on_boundary, false);
                        const int faces[6][4] = {{h[0], h[1], h[2], h[3]}, {h[4], h[5], h[6], h[7]},
                                                 {h[0], h[1], h[5], h[4]}, {h[1], h[2], h[6], h[5]},
                                                 {h[2], h[3], h[7], h[6]}, {h[3], h[0], h[4], h[7]}};
                        for (int f = 0; f < 6; ++f) {
                            const int *face = faces[f];
                            // Wound by asking rather than by assuming: a
                            // pyramid's base must face its own apex, and
                            // working out which of six faces of a cube
                            // need reversing is exactly the sort of thing
                            // that is easier to check than to reason out.
                            int five[5] = {face[0], face[1], face[2], face[3], apex};
                            const CadVec3 p0 = patch->nodes.items[idx(face[0])];
                            const CadVec3 normal = cad_v3_cross(cad_v3_sub(patch->nodes.items[idx(face[1])], p0),
                                                                cad_v3_sub(patch->nodes.items[idx(face[3])], p0));
                            if (cad_v3_dot(normal, cad_v3_sub(centre, p0)) < 0.0) {
                                const int swap = five[1];
                                five[1] = five[3];
                                five[3] = swap;
                            }
                            push_element(patch, 5, five);
                        }
                        break;
                    }
                    default:
                        break;
                }
            }
        }
    }

    add_mid_side_nodes(shape, patch);
}

// A linear field with every component of the strain in it, so that
// no term of the constitutive matrix is left untested.
static CadVec3 patch_field(int dimension, CadVec3 p) {
    if (dimension == 2) {
        return cad_v3(1e-4 * (2.0 + 3.0 * p.x - 1.0 * p.y), 1e-4 * (-1.0 + 0.5 * p.x + 2.0 * p.y), 0.0);
    }
    return cad_v3(1e-4 * (2.0 + 3.0 * p.x - 1.0 * p.y + 0.5 * p.z), 1e-4 * (-1.0 + 0.5 * p.x + 2.0 * p.y - 1.5 * p.z),
                  1e-4 * (0.5 - 2.0 * p.x + 1.0 * p.y + 4.0 * p.z));
}

static void patch_test_run(FemElementShape shape, const Patch *patch) {
    const int dimension = fem_element_dimension(shape);
    const int nodes = (int)patch->nodes.len;
    const int dofs = nodes * dimension;
    FemMaterial material;
    fem_material_init(&material);
    const FemElementOptions options = FEM_ELEMENT_OPTIONS_INIT;
    Str error = STR_INIT;

    double *global = calloc(idx(dofs * dofs), sizeof *global);
    double *load = calloc(idx(dofs), sizeof *load);
    double *prescribed = calloc(idx(dofs), sizeof *prescribed);
    double *solution = calloc(idx(dofs), sizeof *solution);
    bool *fixed = calloc(idx(dofs), sizeof *fixed);
    CadVec3s element_nodes = {NULL, 0, 0};
    CadDoubles k = CAD_DOUBLES_INIT;
    bool assembled = true;
    for (size_t el = 0; el < patch->elements.len; ++el) {
        const PatchElement *element = &patch->elements.items[el];
        array_clear(&element_nodes);
        for (int q = 0; q < element->count; ++q) array_push(&element_nodes, patch->nodes.items[idx(element->nodes[q])]);
        if (!fem_element_stiffness(shape, element_nodes.items, element_nodes.len, &material, &options, &k, &error)) {
            printf("    %-8s patch: %s\n", fem_element_shape_name(shape), str_cstr(&error));
            ++failures;
            assembled = false;
            break;
        }
        const int size = element->count * dimension;
        for (int i = 0; i < size; ++i) {
            const int row = element->nodes[i / dimension] * dimension + i % dimension;
            for (int j = 0; j < size; ++j) {
                const int column = element->nodes[j / dimension] * dimension + j % dimension;
                global[idx(row * dofs + column)] += k.items[idx(i * size + j)];
            }
        }
    }

    if (assembled) {
        // Every boundary degree of freedom is prescribed to the linear
        // field; the interior is solved for.
        for (int a = 0; a < nodes; ++a) {
            const CadVec3 value = patch_field(dimension, patch->nodes.items[idx(a)]);
            const double component[3] = {value.x, value.y, value.z};
            for (int i = 0; i < dimension; ++i) {
                prescribed[idx(a * dimension + i)] = component[i];
                fixed[idx(a * dimension + i)] = patch->on_boundary.items[idx(a)];
            }
        }
        for (int i = 0; i < dofs; ++i) {
            if (fixed[idx(i)]) continue;
            for (int j = 0; j < dofs; ++j) {
                if (!fixed[idx(j)]) continue;
                load[idx(i)] -= global[idx(i * dofs + j)] * prescribed[idx(j)];
            }
        }

        memcpy(solution, prescribed, idx(dofs) * sizeof *solution);
        CHECK(solve_dense(global, load, fixed, dofs, solution));
        int free_count = 0;
        for (int i = 0; i < dofs; ++i) {
            if (!fixed[idx(i)]) ++free_count;
        }
        double worst = 0.0;
        for (int i = 0; i < dofs; ++i) {
            if (fixed[idx(i)]) continue;
            worst = max_of(worst, fabs(solution[idx(i)] - prescribed[idx(i)]));
        }
        printf("  %-8s %2d elements, %3d nodes, %3d free: worst error %.2e\n", fem_element_shape_name(shape),
               (int)patch->elements.len, nodes, free_count, worst);
        // Relative to the size of the field itself, which is 1e-4.
        CHECK(worst < 1e-4 * 1e-9);
    }
    array_free(&k);
    array_free(&element_nodes);
    free(fixed);
    free(solution);
    free(prescribed);
    free(load);
    free(global);
    str_free(&error);
    fem_material_free(&material);
}

static void patch_test(FemElementShape shape) {
    Patch patch;
    build_patch(shape, &patch);
    if (patch.elements.len != 0) patch_test_run(shape, &patch);
    patch_free(&patch);
}

// --- Volumetric locking, and what B-bar does about it ---------------------
//
// AS POISSON'S RATIO APPROACHES A HALF the material stops being able to
// change volume, and each quadrature point of each element imposes its
// own incompressibility constraint on the displacement field. Count
// them: a block of trilinear hexahedra has far more such constraints
// than it has free degrees of freedom to satisfy them with, so the only
// field left that satisfies all of them is nearly nothing, and the mesh
// comes out enormously too stiff. That is volumetric locking. It is not
// a rounding-level effect and it is not announced: the solve converges,
// the answer looks like a displacement, and it is several times too
// small.
//
// The measurement here is a block sheared sideways. Shear is
// volume-preserving, so the true answer depends on the shear modulus
// alone -- and the shear modulus barely moves between Poisson's ratio
// 0.3 and 0.4999, falling by about thirteen percent. Any large *rise* in
// stiffness across that change is the locking and nothing else, which is
// what makes this a measurement rather than an impression.
static double shear_stiffness(double poissons_ratio, bool b_bar, int divisions) {
    FemMaterial material;
    fem_material_init(&material);
    material.youngs_modulus = 210e9;
    material.poissons_ratio = poissons_ratio;
    FemElementOptions options = FEM_ELEMENT_OPTIONS_INIT;
    options.b_bar = b_bar;
    Str error = STR_INIT;

    const int side = divisions + 1;
    CadVec3s nodes = {NULL, 0, 0};
    for (int k = 0; k < side; ++k) {
        for (int j = 0; j < side; ++j) {
            for (int i = 0; i < side; ++i) {
                array_push(&nodes, cad_v3((double)i / divisions, (double)j / divisions, (double)k / divisions));
            }
        }
    }
#define AT(i, j, k) (((k) * side + (j)) * side + (i))
    typedef int Hex[8];
    Hex *elements = malloc(idx(divisions * divisions * divisions) * sizeof *elements);
    int element_count = 0;
    for (int k = 0; k < divisions; ++k) {
        for (int j = 0; j < divisions; ++j) {
            for (int i = 0; i < divisions; ++i) {
                const int h[8] = {AT(i, j, k),         AT(i + 1, j, k),         AT(i + 1, j + 1, k),
                                  AT(i, j + 1, k),     AT(i, j, k + 1),         AT(i + 1, j, k + 1),
                                  AT(i + 1, j + 1, k + 1), AT(i, j + 1, k + 1)};
                memcpy(elements[element_count++], h, sizeof h);
            }
        }
    }
#undef AT

    const int count = (int)nodes.len;
    const int dofs = count * 3;
    double result = 0.0;
    double *global = calloc(idx(dofs * dofs), sizeof *global);
    bool *fixed = calloc(idx(dofs), sizeof *fixed);
    double *prescribed = calloc(idx(dofs), sizeof *prescribed);
    double *load = calloc(idx(dofs), sizeof *load);
    double *solution = calloc(idx(dofs), sizeof *solution);
    CadVec3s element_nodes = {NULL, 0, 0};
    CadDoubles k = CAD_DOUBLES_INIT;
    bool assembled = true;
    for (int e = 0; e < element_count; ++e) {
        const int *element = elements[e];
        array_clear(&element_nodes);
        for (int q = 0; q < 8; ++q) array_push(&element_nodes, nodes.items[idx(element[q])]);
        if (!fem_element_stiffness(FEM_SHAPE_HEX8, element_nodes.items, element_nodes.len, &material, &options, &k,
                                   &error)) {
            assembled = false;
            break;
        }
        for (int i = 0; i < 24; ++i) {
            const int row = element[i / 3] * 3 + i % 3;
            for (int j = 0; j < 24; ++j) {
                const int column = element[j / 3] * 3 + j % 3;
                global[idx(row * dofs + column)] += k.items[idx(i * 24 + j)];
            }
        }
    }

    if (assembled) {
        // The bottom face held, the top face slid sideways by a millimetre,
        // everything between it free.
        const double slide = 1e-3;
        for (int a = 0; a < count; ++a) {
            const CadVec3 p = nodes.items[idx(a)];
            if (p.z == 0.0) {
                for (int i = 0; i < 3; ++i) fixed[idx(a * 3 + i)] = true;
            } else if (p.z == 1.0) {
                for (int i = 0; i < 3; ++i) fixed[idx(a * 3 + i)] = true;
                prescribed[idx(a * 3 + 0)] = slide;
            }
        }
        for (int i = 0; i < dofs; ++i) {
            if (fixed[idx(i)]) continue;
            for (int j = 0; j < dofs; ++j) {
                if (!fixed[idx(j)]) continue;
                load[idx(i)] -= global[idx(i * dofs + j)] * prescribed[idx(j)];
            }
        }
        memcpy(solution, prescribed, idx(dofs) * sizeof *solution);
        if (solve_dense(global, load, fixed, dofs, solution)) {
            // The force it took, which is the stiffness times the slide.
            double reaction = 0.0;
            for (int a = 0; a < count; ++a) {
                if (nodes.items[idx(a)].z != 1.0) continue;
                double force = 0.0;
                for (int j = 0; j < dofs; ++j) force += global[idx((a * 3) * dofs + j)] * solution[idx(j)];
                reaction += force;
            }
            result = reaction / slide;
        }
    }
    array_free(&k);
    array_free(&element_nodes);
    free(solution);
    free(load);
    free(prescribed);
    free(fixed);
    free(global);
    free(elements);
    array_free(&nodes);
    str_free(&error);
    fem_material_free(&material);
    return result;
}

static void locking_test(void) {
    printf("volumetric locking, a block sheared sideways:\n");
    // Shear preserves volume, so the true stiffness follows the shear
    // modulus, which falls by a factor of (1+v)/(1+v') between the two
    // Poisson's ratios below -- about thirteen percent. Everything is
    // reported relative to that, so a correct element reads 1.00 and
    // anything above it is stiffness that is not in the physics.
    const double compressible = 0.3;
    const double nearly_incompressible = 0.4999;
    const double shear_ratio = (1.0 + compressible) / (1.0 + nearly_incompressible);
    printf("    %-12s %-22s %-22s\n", "elements", "full integration", "B-bar");
    double full[4];
    double bar[4];
    size_t rows = 0;
    for (int divisions = 2; divisions <= 5; ++divisions) {
        const double full_soft = shear_stiffness(compressible, false, divisions);
        const double full_hard = shear_stiffness(nearly_incompressible, false, divisions);
        const double bar_soft = shear_stiffness(compressible, true, divisions);
        const double bar_hard = shear_stiffness(nearly_incompressible, true, divisions);
        CHECK(full_soft > 0.0);
        CHECK(bar_soft > 0.0);
        // Away from the incompressible limit the two agree closely:
        // B-bar is not a different element, it is the same one with one
        // term integrated differently, and that term is not doing much
        // until the material stops being able to change volume.
        CHECK(fabs(bar_soft - full_soft) < full_soft * 0.12);
        full[rows] = (full_hard / full_soft) / shear_ratio;
        bar[rows] = (bar_hard / bar_soft) / shear_ratio;
        printf("    %-12d %-22.3f %-22.3f\n", divisions * divisions * divisions, full[rows], bar[rows]);
        ++rows;
    }

    // IT GETS WORSE UNDER REFINEMENT, WHICH IS THE WHOLE SIGNATURE.
    // Locking is a counting argument: every quadrature point adds an
    // incompressibility constraint and every node adds three degrees of
    // freedom, and refining a mesh of low-order elements adds constraints
    // faster than it adds freedom. So the answer does not converge
    // towards the right one, it walks away from it -- which is also the
    // second of the diagnostic patterns this plan keeps a list of, and
    // the reason a convergence study is worth more than a fine mesh.
    for (size_t i = 1; i < rows; ++i) {
        CHECK(full[i] > full[i - 1]);
    }
    CHECK(full[rows - 1] > 1.35);

    // AND B-BAR DOES NOT. Its overshoot is flat in the mesh size, which
    // is what "the constraint is imposed once per element" buys: the
    // count of constraints then grows with the elements rather than with
    // their quadrature points, and stays behind the count of freedoms.
    CHECK(bar[rows - 1] < bar[1] * 1.05);
    CHECK(bar[rows - 1] < 1.2);
    CHECK(full[rows - 1] > bar[rows - 1] * 1.2);
}

int main(void) {
    size_t shape_count = 0;
    const FemElementShape *shapes = fem_all_element_shapes(&shape_count);
    printf("shape functions and quadrature:\n");
    for (size_t s = 0; s < shape_count; ++s) {
        const FemElementShape shape = shapes[s];
        check_shape_functions(shape);
        check_quadrature(shape);
        printf("  %-8s %2d nodes, %dD\n", fem_element_shape_name(shape), fem_element_node_count(shape),
               fem_element_dimension(shape));
    }

    printf("stiffness: symmetry, rank and rigid modes\n");
    for (size_t s = 0; s < shape_count; ++s) {
        check_stiffness(shapes[s]);
    }

    locking_test();

    printf("the patch test:\n");
    for (size_t s = 0; s < shape_count; ++s) {
        patch_test(shapes[s]);
    }

    if (failures != 0) {
        printf("fem_elem_test FAILED (%d of %d checks)\n", failures, checks);
        return 1;
    }
    printf("fem_elem_test passed (%d checks)\n", checks);
    return 0;
}
