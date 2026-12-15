// Tetrahedralisation and quality (plans/CAD_FEM_PLAN.md Parts G.3, G.4
// and G.7).
//
// Delaunay by Bowyer-Watson in three dimensions, with a vertex at
// infinity rather than a bounding tetrahedron -- the same formulation
// cad_tessellate.c uses in two, and for the same reason recorded
// there: what has to be contained is not the points but the
// circumspheres, and those are unbounded relative to the point set, so
// no bounding tetrahedron is big enough and one that is too small leaves
// holes in the middle of the result.
//
// THE HARD PART IS NOT THE DELAUNAY, IT IS THE BOUNDARY. A Delaunay
// tetrahedralisation of the surface mesh's nodes need not contain the
// surface mesh's triangles: in three dimensions, unlike two, a
// triangulation of a point set can fail to conform to a given surface
// however the points are arranged (Schonhardt's polyhedron is the
// standard example, and it cannot be tetrahedralised at all without
// extra points).
//
// The textbook answer is Steiner points -- split each missing triangle
// and insert the pieces until it comes back. That was written, and it
// diverged: five thousand of them left nine thousand triangles still
// missing on a cube. Almost every missing triangle was missing for a
// reason no amount of splitting addresses. The nodes of a planar face
// are exactly coplanar, so which diagonal each quadrilateral among them
// gets is a tie; the surface mesher broke it one way and the
// tetrahedraliser the other; and splitting a coplanar triangle adds
// another coplanar node and another tie.
//
// So the surface mesher's triangles are not the target here. Its nodes
// are. A different triangulation of the same nodes spans the same
// polygon on a planar face and interpolates the same points on a curved
// one, so the boundary is read off the elements that were kept -- every
// face used by exactly one of them -- which is watertight because a face
// of a tetrahedralisation belongs to one element or two and there is no
// third possibility. Which elements are kept is decided one at a time,
// against the surface; the comment at that code says why the cheaper
// thing there does not work either.
//
// What remains genuinely unhandled is Schonhardt: a body no
// tetrahedralisation of its own boundary nodes can fill. It is reported
// by the volume not adding up rather than silently meshed wrong.

#include "cad_predicates.h"
#include "fem_mesh.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

// std::min / std::max of two, with their exact NaN behaviour.
static double dmin(double a, double b) { return (b < a) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }
static int imin(int a, int b) { return (b < a) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }

typedef struct Tet {
    int a, b, c, d;
    bool alive;
} Tet;

typedef struct Tets {
    Tet *items;
    size_t len, cap;
} Tets;

typedef struct Int3 {
    int k[3];
} Int3;

typedef struct Int3s {
    Int3 *items;
    size_t len, cap;
} Int3s;

typedef struct Ints {
    int *items;
    size_t len, cap;
} Ints;

typedef struct Bools {
    bool *items;
    size_t len, cap;
} Bools;

static void coord(const CadVec3 *points, int i, double out[3]) {
    const CadVec3 p = points[i];
    out[0] = p.x;
    out[1] = p.y;
    out[2] = p.z;
}

static int orient(const CadVec3 *points, int a, int b, int c, int d) {
    double pa[3], pb[3], pc[3], pd[3];
    coord(points, a, pa);
    coord(points, b, pb);
    coord(points, c, pc);
    coord(points, d, pd);
    return cad_orient3d(pa, pb, pc, pd);
}

static void swap_int(int *a, int *b) {
    const int t = *a;
    *a = *b;
    *b = t;
}

// Three ints in ascending order (what std::sort of a std::array<int, 3>
// gives; ints have no ties that could be told apart).
static Int3 sorted3(int a, int b, int c) {
    Int3 k = {{a, b, c}};
    if (k.k[1] < k.k[0]) swap_int(&k.k[0], &k.k[1]);
    if (k.k[2] < k.k[1]) swap_int(&k.k[1], &k.k[2]);
    if (k.k[1] < k.k[0]) swap_int(&k.k[0], &k.k[1]);
    return k;
}

// Lexicographic order on keys: the order a std::map of them iterates in.
static int cmp_int3(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const int *a = ((const Int3 *)x)->k, *b = ((const Int3 *)y)->k;
    for (int i = 0; i < 3; ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

// ORIENTATION, ONCE, EXPLICITLY. cad_orient3d's sign convention is
// Shewchuk's -- positive when d lies *below* the plane abc -- which is
// the opposite of the right-hand rule the volume formula uses, so a
// tetrahedron with positive orientation has negative volume by that
// formula and the other way about. Deriving each face's winding from the
// other convention is how this went wrong the first time: 200 random
// points produced 328457 tetrahedra with fifty thousand faces belonging
// to more than two of them, which is not a mesh of anything. So nothing
// here derives an orientation. Every tetrahedron is ordered by asking
// cad_orient3d, and every face is ordered by asking it again.
static double tet_volume(CadVec3 a, CadVec3 b, CadVec3 c, CadVec3 d) {
    return cad_v3_dot(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)), cad_v3_sub(d, a)) / 6.0;
}

// The face of `t` opposite vertex `which`, ordered so that the omitted
// vertex lies below it -- so the tetrahedron the face came from is on
// the positive side, and so is any point in the cavity dug out of it.
static Int3 face_opposite(const CadVec3 *points, const Tet *t, int which) {
    const int v[4] = {t->a, t->b, t->c, t->d};
    Int3 face = {{0, 0, 0}};
    int at = 0;
    for (int i = 0; i < 4; ++i) {
        if (i != which) face.k[at++] = v[i];
    }
    if (orient(points, face.k[0], face.k[1], face.k[2], v[which]) < 0) swap_int(&face.k[1], &face.k[2]);
    return face;
}

// InSphere with the tie broken as described at tetrahedralise below.
static bool in_sphere(const CadVec3 *points, int a, int b, int c, int d, int p) {
    const int v[5] = {a, b, c, d, p};
    double at[5][3];
    for (int k = 0; k < 5; ++k) coord(points, v[k], at[k]);
    const int s = cad_insphere(at[0], at[1], at[2], at[3], at[4]);
    if (s != 0) return s > 0;
    int order[5] = {0, 1, 2, 3, 4};
    for (int k = 1; k < 5; ++k) {
        for (int m = k; m > 0 && v[order[m]] < v[order[m - 1]]; --m) swap_int(&order[m], &order[m - 1]);
    }
    for (int oi = 0; oi < 5; ++oi) {
        const int j = order[oi];
        const double *other[4];
        int filled = 0;
        for (int r = 0; r < 5; ++r) {
            if (r != j) other[filled++] = at[r];
        }
        const int side = cad_orient3d(other[0], other[1], other[2], other[3]);
        if (side == 0) continue;
        return (j % 2 == 1) ? side > 0 : side < 0;
    }
    // All five points lie in a plane: the determinant is identically
    // zero and no perturbation of the lift alone can break it. The
    // ghost test below is what decides these.
    return false;
}

// Delaunay of a point set. `infinity` is the index one past the last
// point and stands for the vertex at infinity.
//
// TIES ARE BROKEN SYMBOLICALLY, NOT BY MOVING THE POINTS. Bowyer-Watson
// only works when the cavity a new point digs is star-shaped, and that
// is only guaranteed when no two competing answers are exactly tied. On
// the inputs a mesher actually sees the ties are everywhere: a planar
// face's nodes are exactly coplanar -- that is what planar *means* --
// and a regular lattice is cospherical eight points at a time. The
// symptom is unmistakable and was how this was found: faces shared by
// six tetrahedra, which is not a mesh of anything.
//
// Nudging the coordinates fixes the ties and breaks the mesh: boundary
// nodes stop being coplanar, so the surface triangles stop being faces
// of the result, and boundary recovery then chases a target that moves.
// So the points are left exactly where they are and the tie is broken in
// the one place it is a tie -- by lifting point i onto the paraboloid a
// hair higher than its neighbours, by e^i for an infinitesimal e. That
// is a regular (weighted) triangulation with weights too small to hide
// any point, and it has no ties at all.
//
// InSphere is the determinant of the lifted points, so raising one
// point's lift moves that determinant by the cofactor of its entry --
// which is, up to sign, an Orient3D of the other four. So when InSphere
// is exactly zero the answer is the first non-zero such Orient3D, taken
// in order of the dominant point, which is the one with the smallest
// index. The signs below are not derived: they were measured against a
// direct evaluation of the 5x5 determinant, and they alternate because
// the cofactor does.
//
// `*out` is replaced.
static void tetrahedralise(const CadVec3 *points, size_t point_count, Tets *out) {
    array_clear(out);
    const int count = (int)point_count;
    if (count < 4) return;
    const int infinity = count;

    // A non-degenerate starting tetrahedron.
    int second = -1;
    for (int i = 1; i < count && second < 0; ++i) {
        if (cad_v3_length_squared(cad_v3_sub(points[i], points[0])) > 0.0) second = i;
    }
    if (second < 0) return;
    int third = -1;
    for (int i = second + 1; i < count && third < 0; ++i) {
        const CadVec3 cross = cad_v3_cross(cad_v3_sub(points[second], points[0]), cad_v3_sub(points[i], points[0]));
        if (cad_v3_length_squared(cross) > 0.0) third = i;
    }
    if (third < 0) return;
    int fourth = -1;
    for (int i = third + 1; i < count && fourth < 0; ++i) {
        if (orient(points, 0, second, third, i) != 0) fourth = i;
    }
    if (fourth < 0) return;

    Tets tets = {NULL, 0, 0};
    Tet seed = {0, second, third, fourth, true};
    if (orient(points, seed.a, seed.b, seed.c, seed.d) < 0) swap_int(&seed.c, &seed.d);
    array_push(&tets, seed);
    // A ghost beyond each of the seed's four faces. A ghost tetrahedron
    // (x, y, z, INF) stands for the half space beyond hull face (x, y, z),
    // stored so that the *inside* is on the positive side -- so a point
    // outside is on the negative side, which is one orientation test.
    for (int which = 0; which < 4; ++which) {
        const Int3 face = face_opposite(points, &seed, which);
        const Tet ghost = {face.k[0], face.k[1], face.k[2], infinity, true};
        array_push(&tets, ghost);
    }
    const CadVec3 inside = cad_v3_scale(
        cad_v3_add(cad_v3_add(cad_v3_add(points[seed.a], points[seed.b]), points[seed.c]), points[seed.d]), 0.25);
    const double inside_coord[3] = {inside.x, inside.y, inside.z};

    // A point exactly coplanar with a hull facet is the common case,
    // not the rare one -- every node of a box's face is coplanar with
    // that face -- and the rule for it is not "beyond the hull" either
    // way round. It is beyond the ghost exactly when it falls inside
    // that facet's circumcircle, which is the two-dimensional Delaunay
    // question asked within the plane.
    //
    // That question needs no separate predicate. A hull facet borders
    // exactly one real tetrahedron, and a sphere through the facet's
    // three points cuts their plane in their circumcircle whatever the
    // fourth point is -- so for a point already in that plane, "inside
    // the facet's circumcircle" and "inside the neighbour's
    // circumsphere" are the same question. So the coplanar ghosts are
    // decided from which real tetrahedra died, which also makes the two
    // tests consistent by construction rather than by argument, and
    // consistency is the whole of what the cavity needs to stay
    // star-shaped.
    Int3s cavity = {NULL, 0, 0};
    Int3s opened = {NULL, 0, 0};
    Int3s seen = {NULL, 0, 0};
    size_t dead = 0;
    for (int i = 0; i < count; ++i) {
        if (i == 0 || i == second || i == third || i == fourth) continue;
        if (dead * 2 > tets.len) {
            size_t kept = 0;
            for (size_t t = 0; t < tets.len; ++t) {
                if (tets.items[t].alive) tets.items[kept++] = tets.items[t];
            }
            tets.len = kept;
            dead = 0;
        }
        array_clear(&cavity);
        array_clear(&opened);
        double point[3];
        coord(points, i, point);
        for (size_t ti = 0; ti < tets.len; ++ti) {
            Tet *t = &tets.items[ti];
            if (!t->alive || t->d == infinity) continue;
            if (!in_sphere(points, t->a, t->b, t->c, t->d, i)) continue;
            t->alive = false;
            ++dead;
            for (int which = 0; which < 4; ++which) {
                const Int3 face = face_opposite(points, t, which);
                array_push(&cavity, face);
                array_push(&opened, sorted3(face.k[0], face.k[1], face.k[2]));
            }
        }
        sort_stable(opened.items, opened.len, sizeof(Int3), cmp_int3, NULL);
        const size_t ghosts_end = tets.len;
        for (size_t ti = 0; ti < ghosts_end; ++ti) {
            Tet *t = &tets.items[ti];
            if (!t->alive || t->d != infinity) continue;
            double pa[3], pb[3], pc[3];
            coord(points, t->a, pa);
            coord(points, t->b, pb);
            coord(points, t->c, pc);
            const int side = cad_orient3d(pa, pb, pc, point);
            if (side > 0) continue;
            if (side == 0) {
                const Int3 key = sorted3(t->a, t->b, t->c);
                const size_t at = sort_lower_bound(opened.items, opened.len, sizeof(Int3), &key, cmp_int3, NULL);
                if (!(at < opened.len && cmp_int3(&opened.items[at], &key, NULL) == 0)) continue;
            }
            t->alive = false;
            ++dead;
            const Int3 f0 = {{t->a, t->b, t->c}};
            const Int3 f1 = {{t->a, t->b, infinity}};
            const Int3 f2 = {{t->b, t->c, infinity}};
            const Int3 f3 = {{t->c, t->a, infinity}};
            array_push(&cavity, f0);
            array_push(&cavity, f1);
            array_push(&cavity, f2);
            array_push(&cavity, f3);
        }
        if (cavity.len == 0) continue;
        array_clear(&seen);
        for (size_t f = 0; f < cavity.len; ++f) {
            array_push(&seen, sorted3(cavity.items[f].k[0], cavity.items[f].k[1], cavity.items[f].k[2]));
        }
        sort_stable(seen.items, seen.len, sizeof(Int3), cmp_int3, NULL);
        for (size_t f = 0; f < cavity.len; ++f) {
            const Int3 face = cavity.items[f];
            const Int3 key = sorted3(face.k[0], face.k[1], face.k[2]);
            const size_t lo = sort_lower_bound(seen.items, seen.len, sizeof(Int3), &key, cmp_int3, NULL);
            const size_t hi = sort_upper_bound(seen.items, seen.len, sizeof(Int3), &key, cmp_int3, NULL);
            if (hi - lo != 1) continue;
            if (face.k[0] == infinity || face.k[1] == infinity || face.k[2] == infinity) {
                int x = -1;
                int y = -1;
                for (int k = 0; k < 3; ++k) {
                    const int v = face.k[k];
                    if (v == infinity) continue;
                    if (x < 0) {
                        x = v;
                    } else {
                        y = v;
                    }
                }
                if (x < 0 || y < 0) continue;
                int hull[3] = {x, y, i};
                double ha[3], hb[3], hc[3];
                coord(points, hull[0], ha);
                coord(points, hull[1], hb);
                coord(points, hull[2], hc);
                const int side = cad_orient3d(ha, hb, hc, inside_coord);
                // Three collinear points bound no half space, so a ghost
                // on them is a face with no inside and no outside --
                // which is one way a face ends up belonging to more than
                // two elements. A regular lattice has these in every row.
                if (side == 0) continue;
                if (side < 0) swap_int(&hull[1], &hull[2]);
                const Tet ghost = {hull[0], hull[1], hull[2], infinity, true};
                array_push(&tets, ghost);
            } else {
                Tet made = {face.k[0], face.k[1], face.k[2], i, true};
                const int orientation = orient(points, made.a, made.b, made.c, made.d);
                if (orientation == 0) continue;
                if (orientation < 0) swap_int(&made.b, &made.c);
                array_push(&tets, made);
            }
        }
    }

    for (size_t t = 0; t < tets.len; ++t) {
        if (tets.items[t].alive && tets.items[t].d != infinity) array_push(out, tets.items[t]);
    }
    array_free(&tets);
    array_free(&cavity);
    array_free(&opened);
    array_free(&seen);
}

// The nearest point of a triangle to a point, and how far it is.
static double distance_to_triangle(CadVec3 point, CadVec3 p0, CadVec3 p1, CadVec3 p2, CadVec3 *closest) {
    const CadVec3 edge0 = cad_v3_sub(p1, p0);
    const CadVec3 edge1 = cad_v3_sub(p2, p0);
    const CadVec3 from = cad_v3_sub(p0, point);
    const double a = cad_v3_dot(edge0, edge0);
    const double b = cad_v3_dot(edge0, edge1);
    const double c = cad_v3_dot(edge1, edge1);
    const double d = cad_v3_dot(edge0, from);
    const double e = cad_v3_dot(edge1, from);
    double determinant = a * c - b * b;
    if (determinant <= 0.0) determinant = 1e-300;
    double s = (b * e - c * d) / determinant;
    double t = (b * d - a * e) / determinant;
    // Clamped onto the triangle, corners and edges included.
    if (s < 0.0) s = 0.0;
    if (t < 0.0) t = 0.0;
    if (s + t > 1.0) {
        const double over = (s + t - 1.0) * 0.5;
        s -= over;
        t -= over;
        if (s < 0.0) {
            s = 0.0;
            t = dmin(1.0, dmax(0.0, -e / (c > 0.0 ? c : 1e-300)));
        } else if (t < 0.0) {
            t = 0.0;
            s = dmin(1.0, dmax(0.0, -d / (a > 0.0 ? a : 1e-300)));
        }
    }
    *closest = cad_v3_add(cad_v3_add(p0, cad_v3_scale(edge0, s)), cad_v3_scale(edge1, t));
    return cad_v3_length(cad_v3_sub(*closest, point));
}

// Whether a point is inside a closed triangulated surface.
//
// THE LAST RESORT IS NOT A GUESS. This counted ray crossings in three
// directions and returned "outside" when all three passed too near an
// edge to be trusted -- which on a structured mesh is not the rare case
// at all: a box's triangles are coplanar in sheets and share edges in
// rows, so a fixed direction grazes something almost every time. Whole
// interiors were being called outside, and a wrong answer on one thin
// element tears the boundary: the symptom is an edge belonging to four
// boundary faces.
//
// So there are more directions, and beneath them a test that cannot
// graze: the nearest point on the surface, and which side of its
// triangle the point is on. That is exact for a closed surface except
// when the nearest point is on an edge between two triangles facing
// different ways, which is why it is the fallback and not the method.
static bool inside_surface(const CadVec3 *nodes, const FemSurfaceTriangles *triangles, CadVec3 point) {
    // Deliberately unrelated to each other and to any axis: a direction
    // that grazes one sheet of coplanar triangles should not be replaced
    // by another that grazes the same sheet.
    static const CadVec3 directions[8] = {{0.5773502691896258, 0.5773502691896258, 0.5773502691896258},
                                          {0.2672612419124244, 0.5345224838248488, 0.8017837257372732},
                                          {0.8017837257372732, -0.5345224838248488, 0.2672612419124244},
                                          {-0.4242640687119285, 0.8081220356417685, -0.4082482904638631},
                                          {0.1543033499620919, -0.3086066999241838, 0.9386813331646488},
                                          {-0.7071067811865476, -0.1961161351381841, 0.6793662204867575},
                                          {0.3692744729379982, 0.8616404368553292, -0.3477574107276296},
                                          {-0.2182178902359924, -0.4364357804719848, -0.8728715609439696}};
    for (int di = 0; di < 8; ++di) {
        const CadVec3 direction = directions[di];
        int crossings = 0;
        bool grazed = false;
        for (size_t ti = 0; ti < triangles->len; ++ti) {
            const FemSurfaceTriangle *t = &triangles->items[ti];
            const CadVec3 p0 = nodes[t->a];
            const CadVec3 p1 = nodes[t->b];
            const CadVec3 p2 = nodes[t->c];
            const CadVec3 edge1 = cad_v3_sub(p1, p0);
            const CadVec3 edge2 = cad_v3_sub(p2, p0);
            const CadVec3 h = cad_v3_cross(direction, edge2);
            const double determinant = cad_v3_dot(edge1, h);
            if (fabs(determinant) < 1e-14) continue;
            const double inverse = 1.0 / determinant;
            const CadVec3 s = cad_v3_sub(point, p0);
            const double u = inverse * cad_v3_dot(s, h);
            if (u < -1e-10 || u > 1.0 + 1e-10) continue;
            const CadVec3 q = cad_v3_cross(s, edge1);
            const double v = inverse * cad_v3_dot(direction, q);
            if (v < -1e-10 || u + v > 1.0 + 1e-10) continue;
            const double distance = inverse * cad_v3_dot(edge2, q);
            if (distance <= 1e-12) continue;
            // Too close to an edge or a vertex for the parity to be
            // trusted: try another direction rather than guess.
            if (u < 1e-8 || v < 1e-8 || u + v > 1.0 - 1e-8) {
                grazed = true;
                break;
            }
            ++crossings;
        }
        if (!grazed) return (crossings % 2) == 1;
    }
    double nearest = HUGE_VAL;
    CadVec3 normal = {0, 0, 1};
    CadVec3 at = point;
    for (size_t ti = 0; ti < triangles->len; ++ti) {
        const FemSurfaceTriangle *t = &triangles->items[ti];
        const CadVec3 p0 = nodes[t->a];
        const CadVec3 p1 = nodes[t->b];
        const CadVec3 p2 = nodes[t->c];
        CadVec3 closest;
        const double distance = distance_to_triangle(point, p0, p1, p2, &closest);
        if (distance >= nearest) continue;
        nearest = distance;
        at = closest;
        normal = cad_v3_cross(cad_v3_sub(p1, p0), cad_v3_sub(p2, p0));
    }
    return cad_v3_dot(normal, cad_v3_sub(point, at)) < 0.0;
}

// A face met while rebuilding the boundary: its sorted key, and the
// triangle as last written under that key.
typedef struct Exposed {
    Int3 key;
    FemSurfaceTriangle triangle;
} Exposed;

typedef struct ExposedArray {
    Exposed *items;
    size_t len, cap;
} ExposedArray;

static int cmp_exposed(const void *x, const void *y, void *ctx) {
    return cmp_int3(&((const Exposed *)x)->key, &((const Exposed *)y)->key, ctx);
}

// The boundary is what the elements leave exposed: every face used by
// exactly one of them. Watertight by construction -- a face used by two
// is interior, and there is no third possibility in a tetrahedralisation.
// Each face keeps the CAD face its nodes came from, so that Part H.2 can
// still attach loads and constraints per face.
static void rebuild_boundary(FemVolumeMesh *out, const FemSurfaceTriangles *from, int surface_nodes) {
    array_clear(&out->boundary);
    ExposedArray exposed = {NULL, 0, 0};
    for (size_t ti = 0; ti < out->tets.len; ++ti) {
        const FemTetrahedron *t = &out->tets.items[ti];
        const int v[4] = {t->a, t->b, t->c, t->d};
        for (int which = 0; which < 4; ++which) {
            // Wound outwards: the omitted vertex is the inside.
            int face[3] = {0, 0, 0};
            int at = 0;
            for (int k = 0; k < 4; ++k) {
                if (k != which) face[at++] = v[k];
            }
            const CadVec3 a = out->nodes.items[face[0]];
            const CadVec3 b = out->nodes.items[face[1]];
            const CadVec3 c = out->nodes.items[face[2]];
            if (cad_v3_dot(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)), cad_v3_sub(out->nodes.items[v[which]], a)) >
                0.0) {
                swap_int(&face[1], &face[2]);
            }
            // The face tag is a value-initialised EntityId, which is 0.
            const Exposed e = {sorted3(face[0], face[1], face[2]), {face[0], face[1], face[2], 0}};
            array_push(&exposed, e);
        }
    }
    sort_stable(exposed.items, exposed.len, sizeof(Exposed), cmp_exposed, NULL);
    ExposedArray named = {NULL, 0, 0};
    for (size_t i = 0; i < from->len; ++i) {
        const FemSurfaceTriangle *t = &from->items[i];
        const Exposed e = {sorted3(t->a, t->b, t->c), *t};
        array_push(&named, e);
    }
    sort_stable(named.items, named.len, sizeof(Exposed), cmp_exposed, NULL);
    for (size_t i = 0; i < exposed.len;) {
        size_t j = i + 1;
        while (j < exposed.len && cmp_int3(&exposed.items[i].key, &exposed.items[j].key, NULL) == 0) ++j;
        if (j - i == 1) {
            // The last write under a key is what a std::map slot held.
            FemSurfaceTriangle face = exposed.items[j - 1].triangle;
            const size_t hi =
                sort_upper_bound(named.items, named.len, sizeof(Exposed), &exposed.items[i], cmp_exposed, NULL);
            if (hi > 0 && cmp_int3(&named.items[hi - 1].key, &exposed.items[i].key, NULL) == 0) {
                face.face = named.items[hi - 1].triangle.face;
            } else if (face.a < surface_nodes) {
                face.face = out->provenance.items[face.a].face;
            }
            array_push(&out->boundary, face);
        }
        i = j;
    }
    array_free(&exposed);
    array_free(&named);
}

// --- G.4: sliver removal by flipping ------------------------------------
//
// A SLIVER IS NOT DELETED, IT IS FLIPPED AWAY. Four nearly coplanar
// nodes make an element with almost no volume and a dihedral angle near
// zero and another near 180, which a solver's shape-function
// derivatives divide by. It cannot be deleted -- that leaves a hole --
// and it cannot be smoothed away either, because its four nodes are
// where they should be; it is the *connectivity* that is wrong. So the
// region it sits in is re-triangulated, which changes no node and moves
// no boundary.
//
// The three flips between them cover every re-triangulation of a small
// region that keeps its outer faces:
//
//   2-3  two elements sharing a face become three sharing a new edge
//   3-2  three elements sharing an edge become two sharing a new face
//   4-4  four elements around an edge become four around another; the
//        region is an octahedron and this picks a different one of its
//        three diagonals
//
// Every one of them is refused unless the pieces put back fill exactly
// the same space as the pieces taken out -- the volumes are summed and
// compared, which catches the non-convex cases where the flip is simply
// not available -- and unless the worst element it touches comes out
// better than it went in. Nothing here can make a mesh worse; the most
// it can do is nothing.

// The smallest of a tetrahedron's six dihedral angles, in degrees. The
// one number that says "sliver": a bad element has a tiny one, and the
// huge one that must accompany it says nothing extra.
static double worst_dihedral(CadVec3 a, CadVec3 b, CadVec3 c, CadVec3 d) {
    const CadVec3 faces[4] = {cad_v3_cross(cad_v3_sub(c, b), cad_v3_sub(d, b)),
                              cad_v3_cross(cad_v3_sub(d, a), cad_v3_sub(c, a)),
                              cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(d, a)),
                              cad_v3_cross(cad_v3_sub(c, a), cad_v3_sub(b, a))};
    double worst = 180.0;
    for (int i = 0; i < 4; ++i) {
        for (int j = i + 1; j < 4; ++j) {
            const double na = cad_v3_length(faces[i]);
            const double nb = cad_v3_length(faces[j]);
            if (!(na > 0.0 && nb > 0.0)) return 0.0;
            const double cosine = cad_v3_dot(faces[i], faces[j]) / (na * nb);
            const double angle = 180.0 - acos(dmax(-1.0, dmin(1.0, cosine))) * 180.0 / CAD_PI;
            worst = dmin(worst, angle);
        }
    }
    return worst;
}

// A tetrahedron wound so that its volume is positive, by the exact
// predicate rather than by the volume formula -- for the reason recorded
// where the mesher winds its elements.
static FemTetrahedron wound(const CadVec3 *nodes, int a, int b, int c, int d) {
    FemTetrahedron out = {a, b, c, d};
    if (orient(nodes, a, b, c, d) > 0) swap_int(&out.c, &out.d);
    return out;
}

static double quality_of(const CadVec3 *nodes, const FemTetrahedron *t) {
    return worst_dihedral(nodes[t->a], nodes[t->b], nodes[t->c], nodes[t->d]);
}

static double volume_of(const CadVec3 *nodes, const FemTetrahedron *t) {
    return tet_volume(nodes[t->a], nodes[t->b], nodes[t->c], nodes[t->d]);
}

// Accepts a proposed re-triangulation if it fills the same space and the
// worst of it is better than the worst of what it replaces.
static bool flip_is_an_improvement(const CadVec3 *nodes, const FemTetrahedron *before, size_t before_count,
                                   const FemTetrahedron *after, size_t after_count) {
    double old_volume = 0.0;
    double worst_before = 180.0;
    for (size_t i = 0; i < before_count; ++i) {
        old_volume += fabs(volume_of(nodes, &before[i]));
        worst_before = dmin(worst_before, quality_of(nodes, &before[i]));
    }
    double new_volume = 0.0;
    double worst_after = 180.0;
    for (size_t i = 0; i < after_count; ++i) {
        const FemTetrahedron *t = &after[i];
        const int winding = orient(nodes, t->a, t->b, t->c, t->d);
        // A flat piece means the region is not convex enough for this
        // flip -- the pieces would overlap rather than tile.
        if (winding == 0) return false;
        new_volume += fabs(volume_of(nodes, t));
        worst_after = dmin(worst_after, quality_of(nodes, t));
    }
    // THE VOLUMES HAVE TO MATCH. This is what makes the flip safe
    // without a separate convexity test: pieces that overlap or leave a
    // gap do not add up, and a flip that does not add up would put a
    // hole in the mesh that only the volume check at the end would find.
    if (fabs(new_volume - old_volume) > old_volume * 1e-9) return false;
    return worst_after > worst_before + 1e-9;
}

// One element's use of a face (sorted) or an edge (sorted, k[2] unused).
typedef struct Use {
    Int3 key;
    int tet;
} Use;

typedef struct Uses {
    Use *items;
    size_t len, cap;
} Uses;

static int cmp_use(const void *x, const void *y, void *ctx) {
    return cmp_int3(&((const Use *)x)->key, &((const Use *)y)->key, ctx);
}

// A run of Uses sharing one key: the elements are run[0..n).tet.
typedef struct UseRun {
    const Use *run;
    size_t n;
} UseRun;

// The elements under `key`, in the order they were recorded (a
// std::map<key, std::vector<int>> slot's contents), as a view into the
// sorted array rather than a copy: rings on a degenerate mesh are long, and
// copying each one cost more than the whole flip pass around it.
static UseRun uses_of(const Uses *uses, Int3 key) {
    const Use probe = {key, 0};
    const size_t at = sort_lower_bound(uses->items, uses->len, sizeof(Use), &probe, cmp_use, NULL);
    const size_t end = at + sort_upper_bound(uses->items + at, uses->len - at, sizeof(Use), &probe, cmp_use, NULL);
    const UseRun r = {uses->items + at, end - at};
    return r;
}

static Int3 edge_key(int a, int b) {
    Int3 k = {{a < b ? a : b, a < b ? b : a, 0}};
    return k;
}

typedef struct Order {
    const CadVec3 *nodes;
    const FemTetrahedra *tets;
} Order;

// Worst first: a smaller worst dihedral sorts earlier.
static int cmp_quality(const void *x, const void *y, void *ctx) {
    const Order *o = ctx;
    const double qx = quality_of(o->nodes, &o->tets->items[*(const int *)x]);
    const double qy = quality_of(o->nodes, &o->tets->items[*(const int *)y]);
    if (qx < qy) return -1;
    if (qy < qx) return 1;
    return 0;
}

typedef struct FlipState {
    const CadVec3 *nodes;
    const FemTetrahedra *tets;
    Bools alive;
    FemTetrahedra added;
    FemTetrahedra gathered;
    int flips;
} FlipState;

static bool usable(const FlipState *s, UseRun which) {
    for (size_t i = 0; i < which.n; ++i) {
        if (!s->alive.items[which.run[i].tet]) return false;
    }
    return true;
}

static const FemTetrahedra *gather(FlipState *s, UseRun which) {
    array_clear(&s->gathered);
    for (size_t i = 0; i < which.n; ++i) array_push(&s->gathered, s->tets->items[which.run[i].tet]);
    return &s->gathered;
}

static void apply(FlipState *s, UseRun replaced, const FemTetrahedron *with, size_t with_count) {
    for (size_t i = 0; i < replaced.n; ++i) s->alive.items[replaced.run[i].tet] = false;
    for (size_t i = 0; i < with_count; ++i) array_push(&s->added, with[i]);
    ++s->flips;
}

static bool try_flip(FlipState *s, UseRun replaced, const FemTetrahedron *after, size_t after_count) {
    const FemTetrahedra *before = gather(s, replaced);
    if (!flip_is_an_improvement(s->nodes, before->items, before->len, after, after_count)) return false;
    apply(s, replaced, after, after_count);
    return true;
}

static bool contains(const Ints *list, int value) {
    for (size_t i = 0; i < list->len; ++i) {
        if (list->items[i] == value) return true;
    }
    return false;
}

// Re-triangulates the region around bad elements, in passes. Returns how
// many flips were made.
static int improve_by_flipping(const CadVec3 *nodes, FemTetrahedra *tets, int passes, double below_degrees) {
    FlipState s;
    memset(&s, 0, sizeof s);
    s.nodes = nodes;
    s.tets = tets;
    Uses by_face = {NULL, 0, 0};
    Uses by_edge = {NULL, 0, 0};
    Ints order = {NULL, 0, 0};
    Ints around = {NULL, 0, 0};
    Ints cycle = {NULL, 0, 0};
    FemTetrahedra kept = {NULL, 0, 0};
    for (int pass = 0; pass < passes; ++pass) {
        array_clear(&s.alive);
        for (size_t i = 0; i < tets->len; ++i) array_push(&s.alive, true);
        array_clear(&s.added);
        array_clear(&by_face);
        array_clear(&by_edge);
        for (size_t i = 0; i < tets->len; ++i) {
            const FemTetrahedron *t = &tets->items[i];
            const int v[4] = {t->a, t->b, t->c, t->d};
            for (int which = 0; which < 4; ++which) {
                int face[3] = {0, 0, 0};
                int at = 0;
                for (int k = 0; k < 4; ++k) {
                    if (k != which) face[at++] = v[k];
                }
                const Use u = {sorted3(face[0], face[1], face[2]), (int)i};
                array_push(&by_face, u);
            }
            for (int i0 = 0; i0 < 4; ++i0) {
                for (int i1 = i0 + 1; i1 < 4; ++i1) {
                    const Use u = {edge_key(v[i0], v[i1]), (int)i};
                    array_push(&by_edge, u);
                }
            }
        }
        sort_stable(by_face.items, by_face.len, sizeof(Use), cmp_use, NULL);
        sort_stable(by_edge.items, by_edge.len, sizeof(Use), cmp_use, NULL);

        // Worst first: a mesh is judged by its worst element, so that is
        // where a pass's effort belongs.
        array_clear(&order);
        for (size_t i = 0; i < tets->len; ++i) {
            if (quality_of(nodes, &tets->items[i]) < below_degrees) array_push(&order, (int)i);
        }
        Order ctx = {nodes, tets};
        sort_like_std(order.items, order.len, sizeof(int), cmp_quality, &ctx);
        if (order.len == 0) break;

        for (size_t oi = 0; oi < order.len; ++oi) {
            const int seed = order.items[oi];
            if (!s.alive.items[seed]) continue;
            const FemTetrahedron t = tets->items[seed];
            const int v[4] = {t.a, t.b, t.c, t.d};
            bool done = false;

            // 2-3, on each of its four faces.
            for (int which = 0; which < 4 && !done; ++which) {
                int face3[3] = {0, 0, 0};
                int at = 0;
                for (int k = 0; k < 4; ++k) {
                    if (k != which) face3[at++] = v[k];
                }
                const Int3 face = sorted3(face3[0], face3[1], face3[2]);
                const UseRun pair = uses_of(&by_face, face);
                // One element means the face is on the boundary, which a
                // mesher may not alter.
                if (pair.n != 2 || !usable(&s, pair)) continue;
                int apex[2] = {-1, -1};
                for (int side = 0; side < 2; ++side) {
                    const FemTetrahedron *other = &tets->items[pair.run[side].tet];
                    const int w[4] = {other->a, other->b, other->c, other->d};
                    for (int k = 0; k < 4; ++k) {
                        const int node = w[k];
                        if (node != face.k[0] && node != face.k[1] && node != face.k[2]) apex[side] = node;
                    }
                }
                if (apex[0] < 0 || apex[1] < 0 || apex[0] == apex[1]) continue;
                const FemTetrahedron after[3] = {wound(nodes, face.k[0], face.k[1], apex[0], apex[1]),
                                                 wound(nodes, face.k[1], face.k[2], apex[0], apex[1]),
                                                 wound(nodes, face.k[2], face.k[0], apex[0], apex[1])};
                if (!try_flip(&s, pair, after, 3)) continue;
                done = true;
            }

            // 3-2 and 4-4, on each of its six edges.
            for (int i0 = 0; i0 < 4 && !done; ++i0) {
                for (int i1 = i0 + 1; i1 < 4 && !done; ++i1) {
                    const Int3 edge = edge_key(v[i0], v[i1]);
                    const UseRun ring = uses_of(&by_edge, edge);
                    if (!usable(&s, ring)) continue;
                    // The vertices around the edge, one per element.
                    array_clear(&around);
                    for (size_t r = 0; r < ring.n; ++r) {
                        const FemTetrahedron *other = &tets->items[ring.run[r].tet];
                        const int w[4] = {other->a, other->b, other->c, other->d};
                        for (int k = 0; k < 4; ++k) {
                            const int node = w[k];
                            if (node == edge.k[0] || node == edge.k[1]) continue;
                            if (!contains(&around, node)) array_push(&around, node);
                        }
                    }
                    if (ring.n == 3 && around.len == 3) {
                        const int *ar = around.items;
                        const FemTetrahedron after[2] = {wound(nodes, ar[0], ar[1], ar[2], edge.k[0]),
                                                         wound(nodes, ar[0], ar[1], ar[2], edge.k[1])};
                        if (!try_flip(&s, ring, after, 2)) continue;
                        done = true;
                        continue;
                    }
                    if (ring.n != 4 || around.len != 4) continue;
                    // The ring in order, so that consecutive vertices
                    // share an element with the edge. Without that the
                    // quadrilateral's diagonals are not the diagonals.
                    array_clear(&cycle);
                    array_push(&cycle, around.items[0]);
                    for (int step = 0; step < 3; ++step) {
                        const int from = array_last(&cycle);
                        int next = -1;
                        for (size_t r = 0; r < ring.n; ++r) {
                            const FemTetrahedron *other = &tets->items[ring.run[r].tet];
                            const int w[4] = {other->a, other->b, other->c, other->d};
                            bool has_from = false;
                            int candidate = -1;
                            for (int k = 0; k < 4; ++k) {
                                const int node = w[k];
                                if (node == edge.k[0] || node == edge.k[1]) continue;
                                if (node == from) has_from = true;
                                else candidate = node;
                            }
                            if (!has_from || candidate < 0) continue;
                            if (contains(&cycle, candidate)) continue;
                            next = candidate;
                            break;
                        }
                        if (next < 0) break;
                        array_push(&cycle, next);
                    }
                    if (cycle.len != 4) continue;
                    // Either diagonal of the quadrilateral, in place of
                    // the edge itself.
                    for (int diagonal = 0; diagonal < 2 && !done; ++diagonal) {
                        const int p0 = cycle.items[diagonal];
                        const int p1 = cycle.items[diagonal + 1];
                        const int p2 = cycle.items[diagonal + 2];
                        const int p3 = cycle.items[(diagonal + 3) % 4];
                        const FemTetrahedron after[4] = {
                            wound(nodes, p0, p1, p2, edge.k[0]), wound(nodes, p0, p1, p2, edge.k[1]),
                            wound(nodes, p0, p2, p3, edge.k[0]), wound(nodes, p0, p2, p3, edge.k[1])};
                        if (!try_flip(&s, ring, after, 4)) continue;
                        done = true;
                    }
                }
            }
        }

        if (s.added.len == 0) break;
        array_clear(&kept);
        for (size_t i = 0; i < tets->len; ++i) {
            if (s.alive.items[i]) array_push(&kept, tets->items[i]);
        }
        for (size_t i = 0; i < s.added.len; ++i) array_push(&kept, s.added.items[i]);
        array_clear(tets);
        for (size_t i = 0; i < kept.len; ++i) array_push(tets, kept.items[i]);
    }
    array_free(&s.alive);
    array_free(&s.added);
    array_free(&s.gathered);
    array_free(&by_face);
    array_free(&by_edge);
    array_free(&order);
    array_free(&around);
    array_free(&cycle);
    array_free(&kept);
    return s.flips;
}

void fem_tetrahedralise_points(const CadVec3 *points, size_t count, FemTetrahedra *out) {
    Tets tets = {NULL, 0, 0};
    tetrahedralise(points, count, &tets);
    array_clear(out);
    for (size_t i = 0; i < tets.len; ++i) {
        const Tet *t = &tets.items[i];
        FemTetrahedron keep = {t->a, t->b, t->c, t->d};
        if (tet_volume(points[t->a], points[t->b], points[t->c], points[t->d]) < 0.0) swap_int(&keep.c, &keep.d);
        array_push(out, keep);
    }
    array_free(&tets);
}

FemMeshQuality fem_measure_quality(const FemVolumeMesh *mesh) {
    FemMeshQuality out;
    memset(&out, 0, sizeof out);
    out.min_dihedral = 180.0;
    out.min_scaled_jacobian = 1.0;
    out.min_volume = HUGE_VAL;
    out.worst_aspect = 0.0;
    // A HEX MESH IS JUDGED BY ITS JACOBIAN, NOT BY ITS ANGLES. A
    // hexahedron has twenty-four face angles and no single worst one
    // that means anything, so the dihedral summary is left alone for
    // one and the scaled Jacobian carries the verdict. A mesh holds
    // hexahedra or tetrahedra, never both, so the two do not have to be
    // reconciled -- but saying so here is cheaper than finding out later.
    if (mesh->hexes.len != 0) {
        out.min_dihedral = 0.0;
        out.max_dihedral = 0.0;
        out.min_volume = HUGE_VAL;
        for (size_t h = 0; h < mesh->hexes.len; ++h) {
            const FemHexahedron *hex = &mesh->hexes.items[h];
            const double scaled = fem_hex_scaled_jacobian(mesh->nodes.items, hex);
            const double volume = fem_hex_volume(mesh->nodes.items, hex);
            out.min_scaled_jacobian = dmin(out.min_scaled_jacobian, scaled);
            out.min_volume = dmin(out.min_volume, volume);
            if (!(scaled > 0.0) || !(volume > 0.0)) ++out.inverted;
            // The same ten-degree bins as the tetrahedra use, filled from
            // the angle whose sine is the scaled Jacobian, so that the
            // two meshes can be compared on one histogram at all.
            const double equivalent = asin(dmax(0.0, dmin(1.0, scaled))) * 180.0 / CAD_PI;
            const int bin = imax(0, imin(17, (int)(equivalent / 10.0)));
            ++out.dihedral_histogram[bin];
            if (scaled < 0.1) ++out.slivers;
        }
        if (!isfinite(out.min_volume)) out.min_volume = 0.0;
        if (mesh->tets.len == 0) return out;
    }
    if (mesh->tets.len == 0) {
        out.min_dihedral = 0.0;
        out.min_volume = 0.0;
        out.min_scaled_jacobian = 0.0;
        return out;
    }
    for (size_t ti = 0; ti < mesh->tets.len; ++ti) {
        const FemTetrahedron *t = &mesh->tets.items[ti];
        const CadVec3 a = mesh->nodes.items[t->a];
        const CadVec3 b = mesh->nodes.items[t->b];
        const CadVec3 c = mesh->nodes.items[t->c];
        const CadVec3 d = mesh->nodes.items[t->d];
        const double volume = tet_volume(a, b, c, d);
        out.min_volume = dmin(out.min_volume, volume);
        if (volume <= 0.0) ++out.inverted;

        // The six dihedral angles, from the four face normals. The
        // minimum and maximum together are the standard summary of a
        // tetrahedron's shape: a sliver has a tiny one and a huge one at
        // once, which neither on its own would show.
        const CadVec3 faces[4] = {cad_v3_cross(cad_v3_sub(c, b), cad_v3_sub(d, b)),
                                  cad_v3_cross(cad_v3_sub(d, a), cad_v3_sub(c, a)),
                                  cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(d, a)),
                                  cad_v3_cross(cad_v3_sub(c, a), cad_v3_sub(b, a))};
        double worst_here = 180.0;
        for (int i = 0; i < 4; ++i) {
            for (int j = i + 1; j < 4; ++j) {
                const double na = cad_v3_length(faces[i]);
                const double nb = cad_v3_length(faces[j]);
                if (!(na > 0.0 && nb > 0.0)) continue;
                const double cosine = cad_v3_dot(faces[i], faces[j]) / (na * nb);
                const double angle = 180.0 - acos(dmax(-1.0, dmin(1.0, cosine))) * 180.0 / CAD_PI;
                out.min_dihedral = dmin(out.min_dihedral, angle);
                out.max_dihedral = dmax(out.max_dihedral, angle);
                worst_here = dmin(worst_here, angle);
            }
        }
        const int bin = imax(0, imin(17, (int)(worst_here / 10.0)));
        ++out.dihedral_histogram[bin];
        if (worst_here < 5.0) ++out.slivers;

        // Aspect ratio as the longest edge over the inradius, normalised
        // so that a regular tetrahedron scores 1.
        const double edges[6] = {cad_v3_length(cad_v3_sub(b, a)), cad_v3_length(cad_v3_sub(c, a)),
                                 cad_v3_length(cad_v3_sub(d, a)), cad_v3_length(cad_v3_sub(c, b)),
                                 cad_v3_length(cad_v3_sub(d, b)), cad_v3_length(cad_v3_sub(d, c))};
        double longest = 0.0;
        for (int e = 0; e < 6; ++e) longest = dmax(longest, edges[e]);
        double area = 0.0;
        for (int f = 0; f < 4; ++f) area += 0.5 * cad_v3_length(faces[f]);
        const double inradius = area > 0.0 ? 3.0 * fabs(volume) / area : 0.0;
        if (inradius > 0.0) {
            out.worst_aspect = dmax(out.worst_aspect, longest / (inradius * 2.0 * sqrt(6.0)));
        } else {
            out.worst_aspect = HUGE_VAL;
        }
        // The scaled Jacobian: the determinant normalised by the edge
        // lengths, which is what every mesh checker reports and what a
        // solver's element routines actually care about.
        double scaled = 0.0;
        if (edges[0] > 0.0 && edges[1] > 0.0 && edges[2] > 0.0) {
            scaled = 6.0 * volume * sqrt(2.0) / (edges[0] * edges[1] * edges[2]);
        }
        out.min_scaled_jacobian = dmin(out.min_scaled_jacobian, scaled);
    }
    if (!isfinite(out.min_volume)) out.min_volume = 0.0;
    return out;
}

// An undirected boundary edge, (u, v) with u <= v.
typedef struct Pair {
    int u, v;
} Pair;

typedef struct Pairs {
    Pair *items;
    size_t len, cap;
} Pairs;

static int cmp_pair(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const Pair *a = x, *b = y;
    if (a->u != b->u) return a->u < b->u ? -1 : 1;
    if (a->v != b->v) return a->v < b->v ? -1 : 1;
    return 0;
}

bool fem_check_mesh(const FemVolumeMesh *mesh, Str *error) {
    str_clear(error);
    if (!fem_check_curvature(mesh, error)) return false;
    if (mesh->hexes.len != 0 && !fem_check_hexes(mesh, error)) return false;
    if (mesh->tets.len == 0) {
        // A swept mesh is all hexahedra and has no tetrahedra at all,
        // which is not the same thing as having no elements.
        if (mesh->hexes.len != 0) return true;
        str_set(error, sv_from_cstr("the mesh has no elements"));
        return false;
    }
    const int node_count = (int)mesh->nodes.len;
    for (size_t i = 0; i < mesh->tets.len; ++i) {
        const FemTetrahedron *t = &mesh->tets.items[i];
        const int nodes[4] = {t->a, t->b, t->c, t->d};
        for (int k = 0; k < 4; ++k) {
            const int n = nodes[k];
            if (n < 0 || n >= node_count) {
                str_clear(error);
                str_appendf(error, "element %zu refers to node %d, which does not exist", i, n);
                return false;
            }
        }
        // Asked of the exact predicate, so that an element too flat for
        // the volume formula to sign reliably gets the same answer here
        // as it did when the mesher wound it.
        if (orient(mesh->nodes.items, t->a, t->b, t->c, t->d) >= 0) {
            str_clear(error);
            str_appendf(error, "element %zu has zero or negative volume", i);
            return false;
        }
    }
    // The boundary: every face used once is a boundary face, and those
    // have to form a closed surface.
    Int3s faces = {NULL, 0, 0};
    for (size_t i = 0; i < mesh->tets.len; ++i) {
        const FemTetrahedron *t = &mesh->tets.items[i];
        array_push(&faces, sorted3(t->b, t->c, t->d));
        array_push(&faces, sorted3(t->a, t->d, t->c));
        array_push(&faces, sorted3(t->a, t->b, t->d));
        array_push(&faces, sorted3(t->a, t->c, t->b));
    }
    sort_stable(faces.items, faces.len, sizeof(Int3), cmp_int3, NULL);
    Pairs boundary_edges = {NULL, 0, 0};
    int boundary_faces = 0;
    bool ok = true;
    for (size_t i = 0; i < faces.len && ok;) {
        size_t j = i + 1;
        while (j < faces.len && cmp_int3(&faces.items[i], &faces.items[j], NULL) == 0) ++j;
        const size_t uses = j - i;
        if (uses > 2) {
            str_clear(error);
            str_appendf(error, "a face is shared by %d elements, which is not a tetrahedral mesh", (int)uses);
            ok = false;
        } else if (uses == 1) {
            ++boundary_faces;
            for (int k = 0; k < 3; ++k) {
                int u = faces.items[i].k[k];
                int v = faces.items[i].k[(k + 1) % 3];
                if (u > v) swap_int(&u, &v);
                const Pair p = {u, v};
                array_push(&boundary_edges, p);
            }
        }
        i = j;
    }
    if (ok && boundary_faces == 0) {
        str_set(error, sv_from_cstr("the mesh has no boundary at all"));
        ok = false;
    }
    if (ok) {
        sort_stable(boundary_edges.items, boundary_edges.len, sizeof(Pair), cmp_pair, NULL);
        for (size_t i = 0; i < boundary_edges.len && ok;) {
            size_t j = i + 1;
            while (j < boundary_edges.len && cmp_pair(&boundary_edges.items[i], &boundary_edges.items[j], NULL) == 0) ++j;
            if (j - i != 2) {
                str_clear(error);
                str_appendf(error, "the boundary is not closed: an edge is used by %d boundary faces", (int)(j - i));
                ok = false;
            }
            i = j;
        }
    }
    array_free(&faces);
    array_free(&boundary_edges);
    return ok;
}

bool fem_to_analysis_model(const FemVolumeMesh *mesh, const FemMaterial *material, FemModel *out, Str *error) {
    str_clear(error);
    fem_model_free(out);
    fem_model_init(out);
    if (mesh->tets.len == 0) {
        str_set(error, sv_from_cstr("the mesh has no elements"));
        return false;
    }
    // fem_model.h knows Hex8 and nothing else so far (Part H.1 is the
    // element library). Saying so is better than writing tetrahedra into
    // a field that means hexahedra.
    str_appendf(error,
                "this mesh is tetrahedral and the analysis model so far carries only Hex8 elements "
                "(Part H.1 is the element library); %zu elements were not converted",
                mesh->tets.len);
    for (size_t i = 0; i < mesh->nodes.len; ++i) array_push(&out->nodes, mesh->nodes.items[i]);
    str_set(&out->material.name, str_view(&material->name));
    out->material.youngs_modulus = material->youngs_modulus;
    out->material.poissons_ratio = material->poissons_ratio;
    out->material.density = material->density;
    return false;
}

// Where a boundary node is allowed to go, from Part G.2's record of where
// it came from (see the smoothing in fem_mesh_body). `*out_point` is
// written only where the closest-point query succeeds.
static bool slide(const CadModel *model, const FemVolumeMesh *out, size_t node, CadVec3 towards, CadVec3 *out_point) {
    if (node >= out->provenance.len) return false;
    const FemProvenance *from = &out->provenance.items[node];
    if (from->vertex != CAD_NO_ENTITY) return false;  // a corner cannot move
    const CadTolerance tolerance = CAD_TOLERANCE_INIT;
    if (from->edge != CAD_NO_ENTITY) {
        const CadEdge *edge = cad_model_edge(model, from->edge);
        if (edge == NULL) return false;
        const CadCurve3 *curve = cad_model_curve_at(model, edge->curve);
        if (curve == NULL) return false;
        double t = 0.0;
        CadVec3 p;
        if (!cad_curve3_closest_point(curve, towards, &t, &p, &tolerance, 64)) return false;
        *out_point = p;
        // The closest point clamps to the curve's own range, so a node
        // pushed past the end of an edge lands on its endpoint -- which
        // is a vertex, and would weld two nodes together. Refusing the
        // move is the right answer; the flipping pass gets another turn
        // either way.
        double lo = 0.0, hi = 0.0;
        cad_curve3_domain(curve, &lo, &hi);
        const double margin = (hi - lo) * 1e-3;
        return t > lo + margin && t < hi - margin;
    }
    if (from->face == CAD_NO_ENTITY) return false;
    const CadFace *face = cad_model_face(model, from->face);
    if (face == NULL) return false;
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    if (surface == NULL) return false;
    double u = from->u;
    double v = from->v;
    CadVec3 p;
    if (!cad_surface_closest_point(surface, towards, &u, &v, &p, &tolerance, 24)) return false;
    *out_point = p;
    // ON THE SURFACE IS NOT THE SAME AS ON THE FACE. A face is a
    // trimmed piece of a surface, and the closest point of the whole
    // surface may be outside the trim -- off the end of a cylinder, or in
    // the hole of an annulus. Keeping the move inside the parameter box
    // the node started in is a cheap approximation of the trim, and the
    // direction it errs in is the safe one: it refuses some legal moves
    // rather than allowing an illegal one.
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    const double u_margin = (u_hi - u_lo) * 1e-3;
    const double v_margin = (v_hi - v_lo) * 1e-3;
    return u > u_lo + u_margin && u < u_hi - u_margin && v > v_lo + v_margin && v < v_hi - v_margin;
}

static double worst_angle(const FemVolumeMesh *out) {
    double worst = 180.0;
    for (size_t i = 0; i < out->tets.len; ++i) {
        const FemTetrahedron *t = &out->tets.items[i];
        worst = dmin(worst, worst_dihedral(out->nodes.items[t->a], out->nodes.items[t->b], out->nodes.items[t->c],
                                           out->nodes.items[t->d]));
    }
    return worst;
}

// The worst element touching node `i`, or -1 if one of them is inverted
// (an inverted element is worse than any angle).
static double worst_around(const FemVolumeMesh *out, size_t i) {
    double worst = 180.0;
    for (size_t k = 0; k < out->tets.len; ++k) {
        const FemTetrahedron *t = &out->tets.items[k];
        if (t->a != (int)i && t->b != (int)i && t->c != (int)i && t->d != (int)i) continue;
        const CadVec3 a = out->nodes.items[t->a];
        const CadVec3 b = out->nodes.items[t->b];
        const CadVec3 c = out->nodes.items[t->c];
        const CadVec3 d = out->nodes.items[t->d];
        // An inverted element is worse than any angle.
        if (tet_volume(a, b, c, d) <= 0.0) return -1.0;
        worst = dmin(worst, worst_dihedral(a, b, c, d));
    }
    return worst;
}

bool fem_mesh_body(const CadModel *model, const CadEntityId *bodies, size_t body_count,
                   const FemVolumeMeshOptions *options, FemVolumeMesh *out, FemMeshReport *report) {
    fem_volume_mesh_free(out);
    fem_mesh_report_free(report);

    FemSizingField sizing;
    fem_sizing_field_init(&sizing);
    FemSurfaceMesh surface;
    memset(&surface, 0, sizeof surface);
    Tets tets = {NULL, 0, 0};
    Bools keep = {NULL, 0, 0};
    Bools on_boundary = {NULL, 0, 0};
    Bools repairable = {NULL, 0, 0};
    CadVec3s sum = {NULL, 0, 0};
    Ints count = {NULL, 0, 0};
    Str check_error = STR_INIT;
    bool ok = false;

    if (!fem_sizing_field_build(&sizing, model, bodies, body_count, &options->surface.sizing, &report->error)) goto done;
    if (!fem_mesh_surface(model, bodies, body_count, &options->surface, &sizing, &surface, report)) goto done;
    if (!fem_surface_mesh_is_closed(&surface)) {
        str_set(&report->error, sv_from_cstr("the surface mesh is not closed, so there is no volume to fill"));
        goto done;
    }

    for (size_t i = 0; i < surface.nodes.len; ++i) array_push(&out->nodes, surface.nodes.items[i]);
    for (size_t i = 0; i < surface.provenance.len; ++i) array_push(&out->provenance, surface.provenance.items[i]);
    for (size_t i = 0; i < surface.triangles.len; ++i) array_push(&out->boundary, surface.triangles.items[i]);

    // --- Interior points ---------------------------------------------------
    //
    // A mesh whose only nodes are on the boundary is all boundary: every
    // element touches the surface, and a thick part gets elements as long
    // as it is thick. Laid down on a lattice spaced by the sizing field
    // and kept where they are inside, which is the cheap half of what a
    // proper interior insertion does and enough for a graded field.
    if (options->interior_points) {
        CadBox3 extent = cad_box3_empty();
        for (size_t i = 0; i < surface.nodes.len; ++i) cad_box3_expand(&extent, surface.nodes.items[i]);
        const double step = dmax(sizing.min_size, sizing.target) * 0.85;
        const int nx = imax(1, (int)(cad_interval_width(extent.x) / step));
        const int ny = imax(1, (int)(cad_interval_width(extent.y) / step));
        const int nz = imax(1, (int)(cad_interval_width(extent.z) / step));
        for (int i = 1; i < nx; ++i) {
            for (int j = 1; j < ny; ++j) {
                for (int k = 1; k < nz; ++k) {
                    CadVec3 at = cad_v3(extent.x.lo + cad_interval_width(extent.x) * i / nx,
                                        extent.y.lo + cad_interval_width(extent.y) * j / ny,
                                        extent.z.lo + cad_interval_width(extent.z) * k / nz);
                    // Offset by a fraction of the step so the lattice
                    // does not line up with the boundary, which would put
                    // interior points exactly on faces.
                    at = cad_v3_add(at, cad_v3(step * 0.123, step * 0.211, step * 0.317));
                    const double wanted = fem_sizing_field_at(&sizing, at);
                    bool crowded = false;
                    for (size_t n = 0; n < surface.nodes.len; ++n) {
                        if (cad_v3_length_squared(cad_v3_sub(surface.nodes.items[n], at)) < wanted * wanted * 0.36) {
                            crowded = true;
                            break;
                        }
                    }
                    if (crowded) continue;
                    if (!inside_surface(surface.nodes.items, &surface.triangles, at)) continue;
                    array_push(&out->nodes, at);
                    const FemProvenance nowhere = FEM_PROVENANCE_INIT;
                    array_push(&out->provenance, nowhere);
                }
            }
        }
    }

    // --- Delaunay, then the boundary it chose -----------------------------
    //
    // A Delaunay tetrahedralisation of the surface's nodes need not
    // contain the surface mesher's triangles, and on a planar face it
    // usually does not: the nodes there are exactly coplanar, so which
    // diagonal each quadrilateral among them gets is a tie, and the two
    // meshers break it independently. That is not a defect in either of
    // them and it is not worth chasing.
    //
    // IT WAS CHASED FIRST, WITH STEINER POINTS, AND IT DIVERGED: five
    // thousand of them left nine thousand triangles still missing.
    // Splitting a coplanar triangle at its centre adds another coplanar
    // node, which is another tie, which the tetrahedraliser breaks its
    // own way again. The loop was adding work to a problem it could not
    // reduce.
    //
    // So the surface mesher's triangulation is not the target. The nodes
    // are. A different triangulation of the same nodes spans the same
    // polygon on a planar face and interpolates the same points on a
    // curved one, so the boundary the tetrahedralisation chooses is the
    // boundary -- read off the elements that were kept, which makes it
    // watertight by construction rather than by recovery. What the
    // surface mesher decided still fixes every node position and so the
    // shape; only the diagonals are the tetrahedraliser's.
    const int surface_nodes = (int)surface.nodes.len;
    tetrahedralise(out->nodes.items, out->nodes.len, &tets);
    if (tets.len == 0) {
        str_set(&report->error, sv_from_cstr("the tetrahedralisation produced nothing"));
        goto done;
    }
    report->steiner_points = 0;
    // --- Inside or outside ---------------------------------------------
    //
    // One test per element, against the surface mesh. The obvious thing,
    // and it is here only after the clever thing was tried and was
    // wrong.
    //
    // The clever thing was to flood: build a barrier out of the faces
    // that lie on the body, let the elements fall into regions that do
    // not cross it, and decide each region once. That is much less work
    // and it fails on exactly the bodies it was meant for. A barrier is
    // built by asking whether a face lies on the body, and where the
    // boundary turns a reflex corner the honest answer for every
    // candidate face is no, because the tetrahedralisation cuts the
    // corner rather than turning it. The barrier then has a hole,
    // inside and outside join into one region, and the single test that
    // decides it is made deep in the material and says inside. On an
    // L-shaped block that kept half the notch: 224 of volume where the
    // body has 192. Sampling the region at several elements does not
    // help -- its biggest ones are all in the material and all agree.
    //
    // Per element there is no hole to leak through. It costs a ray test
    // each, which is the price of an answer that does not depend on a
    // barrier being complete, and the ray test is now reliable enough to
    // be asked near the surface, which is what made this affordable.
    for (size_t i = 0; i < tets.len; ++i) {
        const Tet *t = &tets.items[i];
        const CadVec3 *n = out->nodes.items;
        const CadVec3 centroid = cad_v3_scale(cad_v3_add(cad_v3_add(cad_v3_add(n[t->a], n[t->b]), n[t->c]), n[t->d]), 0.25);
        array_push(&keep, inside_surface(out->nodes.items, &surface.triangles, centroid));
    }
    for (size_t i = 0; i < tets.len; ++i) {
        if (!keep.items[i]) continue;
        // WOUND BY THE EXACT PREDICATE, NOT BY THE VOLUME FORMULA. For a
        // nearly flat element the two windings' volumes are not exact
        // negations of each other -- they are different sums of the same
        // rounded products -- so a tetrahedron measuring -1e-19 can still
        // measure negative after being turned over, and the mesh then
        // fails its own check. cad_orient3d has no such flat spot. Its
        // sign is the opposite way round from the volume formula's, so a
        // positive volume is a negative orientation.
        const int winding = orient(out->nodes.items, tets.items[i].a, tets.items[i].b, tets.items[i].c, tets.items[i].d);
        if (winding == 0) continue;
        FemTetrahedron element = {tets.items[i].a, tets.items[i].b, tets.items[i].c, tets.items[i].d};
        if (winding > 0) swap_int(&element.c, &element.d);
        array_push(&out->tets, element);
    }
    if (out->tets.len == 0) {
        str_set(&report->error, sv_from_cstr("no region of the triangulation was found to be inside the body"));
        goto done;
    }
    rebuild_boundary(out, &surface.triangles, surface_nodes);

    // --- Quality (Part G.4) -------------------------------------------------
    //
    // Flip, then smooth, then flip again. The two do different jobs and
    // each makes work for the other: flipping fixes an element whose
    // nodes are in the right places and whose connectivity is not,
    // smoothing fixes nodes that are in the wrong places, and a sliver
    // that neither could touch on its own often gives way once the other
    // has been past. The second pass is where most of the cylinder's
    // slivers go.
    // REPEATED UNTIL IT STOPS HELPING, not run once. Flipping and
    // smoothing feed each other -- a flip puts nodes somewhere smoothing
    // can use, and a smoothed node opens a flip that was not available --
    // so one round of each leaves work that a second round finds. One
    // round was enough for a block and not for the graded meshes an
    // adaptive cycle asks for: the L-bracket's second cycle came back
    // with a 1.9-degree sliver and stopped the loop.
    //
    // Bounded, and stopped as soon as the mesh is good enough or has
    // stopped improving, so the common case still costs one round. There
    // is no convergence guarantee here and there does not need to be:
    // every individual move is refused unless it makes the worst element
    // it touches better, so the worst angle is monotone and the only
    // question is when to stop paying for it.
    for (int round = 0; round < 8; ++round) {
        const double before = worst_angle(out);
        if (before >= options->min_acceptable_dihedral && round > 0) break;
        if (options->remove_slivers) {
            report->flips = improve_by_flipping(out->nodes.items, &out->tets, 6, 15.0);
        }
        if (options->smooth) {
            // Laplacian smoothing, of the interior nodes freely and of the
            // boundary nodes *along the geometry they came from*.
            //
            // THE EASY VERSION SMOOTHS ONLY THE INTERIOR, on the grounds that
            // a boundary node moved is a boundary changed, and that is the
            // one thing a mesher may not do. It is also useless on exactly
            // the meshes that need it most: a thin slab two elements thick
            // has *no* interior nodes at all, so the whole pass does nothing,
            // and a sliver there is left for the flipping to fix alone --
            // which it cannot, because a sliver whose four nodes are all on
            // the boundary has no interior face to flip across. A 1.0 x 0.25
            // x 0.25 block asked for 1.5 elements across its thickness came
            // out with a worst dihedral angle of 4.3 degrees and was refused
            // by the mesher's own quality gate.
            //
            // The boundary need not be frozen, only *respected*. A node that
            // came from a face may slide anywhere on that face; a node from
            // an edge may slide along that edge; a node at a vertex may not
            // move at all. Part G.2 already recorded which of those each node
            // is, and the exact surface is still here to re-evaluate -- so
            // the node lands on the true geometry rather than on the chord it
            // was sitting on, which is if anything a slight improvement to
            // the boundary rather than a change to it. This is the same
            // argument as G.5's mid-side projection and the same payoff for
            // having kept the B-rep.
            //
            // AND IT IS A REPAIR, NOT AN IMPROVEMENT: only nodes touching an
            // element the mesh would otherwise *refuse* are allowed to move.
            // Letting every boundary node slide is better on the quality
            // numbers and wrong in a way that took a test failure to see.
            // Boundary conditions are routinely attached by position -- "the
            // nodes on x = 0", a symmetry plane -- and a node sliding
            // tangentially along a cylinder leaves that plane while staying
            // perfectly on the geometry. The cylinder under external pressure
            // in mep-fem-static-test lost its symmetry restraint exactly that
            // way and came back as a singular matrix. The mesher cannot know
            // which positions a caller cares about, so the answer is to
            // disturb the surface only where the alternative is no mesh at
            // all.
            array_clear(&on_boundary);
            for (size_t i = 0; i < out->nodes.len; ++i) array_push(&on_boundary, false);
            for (size_t i = 0; i < out->boundary.len; ++i) {
                const FemSurfaceTriangle *t = &out->boundary.items[i];
                on_boundary.items[t->a] = true;
                on_boundary.items[t->b] = true;
                on_boundary.items[t->c] = true;
            }
            for (int pass = 0; pass < imax(0, options->smoothing_passes); ++pass) {
                // The boundary nodes of elements bad enough to be refused.
                // Rebuilt each pass, because repairing one sliver can leave
                // a different one as the worst.
                array_clear(&repairable);
                for (size_t i = 0; i < out->nodes.len; ++i) array_push(&repairable, false);
                for (size_t k = 0; k < out->tets.len; ++k) {
                    const FemTetrahedron *t = &out->tets.items[k];
                    const CadVec3 *n = out->nodes.items;
                    if (worst_dihedral(n[t->a], n[t->b], n[t->c], n[t->d]) >= options->min_acceptable_dihedral) continue;
                    repairable.items[t->a] = true;
                    repairable.items[t->b] = true;
                    repairable.items[t->c] = true;
                    repairable.items[t->d] = true;
                }
                array_clear(&sum);
                array_clear(&count);
                for (size_t i = 0; i < out->nodes.len; ++i) {
                    array_push(&sum, cad_v3(0.0, 0.0, 0.0));
                    array_push(&count, 0);
                }
                for (size_t k = 0; k < out->tets.len; ++k) {
                    const FemTetrahedron *t = &out->tets.items[k];
                    const int nodes[4] = {t->a, t->b, t->c, t->d};
                    for (int i = 0; i < 4; ++i) {
                        for (int j = 0; j < 4; ++j) {
                            if (i == j) continue;
                            sum.items[nodes[i]] = cad_v3_add(sum.items[nodes[i]], out->nodes.items[nodes[j]]);
                            ++count.items[nodes[i]];
                        }
                    }
                }
                for (size_t i = 0; i < out->nodes.len; ++i) {
                    if (count.items[i] == 0) continue;
                    const CadVec3 target = cad_v3_scale(sum.items[i], 1.0 / (double)count.items[i]);
                    CadVec3 moved =
                        cad_v3_add(out->nodes.items[i], cad_v3_scale(cad_v3_sub(target, out->nodes.items[i]), 0.5));
                    if (on_boundary.items[i] && (!repairable.items[i] || !slide(model, out, i, moved, &moved))) continue;

                    // SMART LAPLACIAN: the move is kept only if the worst
                    // element touching this node comes out better than it
                    // went in. Plain Laplacian smoothing moves a node to the
                    // average of its neighbours whether that helps or not,
                    // and on a boundary node it often does not -- it rounds
                    // out the surface triangulation at the expense of the
                    // tetrahedron behind it. Freeing the boundary without
                    // this guard fixed the thin slab (4.3 degrees to 10.6)
                    // and made four other meshes worse, one of them from
                    // 13.6 to 8.3. The guard is the same rule the flipping
                    // already follows: nothing may make the mesh worse, and
                    // the most a pass can do is nothing.
                    // Only if every element it belongs to stays valid --
                    // smoothing that inverts an element has made things
                    // worse, however much rounder the node looks.
                    const CadVec3 previous = out->nodes.items[i];
                    const double was = worst_around(out, i);
                    out->nodes.items[i] = moved;
                    if (worst_around(out, i) <= was) out->nodes.items[i] = previous;
                }
            }
        }

        if (options->remove_slivers) {
            report->flips += improve_by_flipping(out->nodes.items, &out->tets, 6, 15.0);
            // The boundary is read off the elements, so it is read off again
            // after they change. A flip never touches a boundary face -- the
            // 2-3 needs two elements on the face it opens and an edge that a
            // 3-2 or 4-4 closes is interior by the same count -- so this
            // rebuilds the same surface, and rebuilding it is how that stays
            // true rather than something to be remembered.
            rebuild_boundary(out, &surface.triangles, surface_nodes);
        }
        const double after = worst_angle(out);
        report->repair_rounds = round + 1;
        if (after <= before + 1e-9) break;
    }

    {
        const FemMeshQuality quality = fem_measure_quality(out);
        report->nodes = (int)out->nodes.len;
        report->triangles = (int)out->boundary.len;
        report->tetrahedra = (int)out->tets.len;
        report->min_dihedral = quality.min_dihedral;
        report->max_dihedral = quality.max_dihedral;
        report->worst_aspect = quality.worst_aspect;
        report->min_scaled_jacobian = quality.min_scaled_jacobian;
        report->slivers = quality.slivers;

        if (!fem_check_mesh(out, &check_error)) {
            str_set(&report->error, str_view(&check_error));
            goto done;
        }
        // The worst angle on the boundary, which is the first thing to look
        // at when the volume is bad.
        report->min_surface_angle = 180.0;
        for (size_t k = 0; k < out->boundary.len; ++k) {
            const FemSurfaceTriangle *t = &out->boundary.items[k];
            const CadVec3 p[3] = {out->nodes.items[t->a], out->nodes.items[t->b], out->nodes.items[t->c]};
            for (int i = 0; i < 3; ++i) {
                const CadVec3 u = cad_v3_sub(p[(i + 1) % 3], p[i]);
                const CadVec3 v = cad_v3_sub(p[(i + 2) % 3], p[i]);
                const double lengths = cad_v3_length(u) * cad_v3_length(v);
                if (!(lengths > 0.0)) {
                    report->min_surface_angle = 0.0;
                    continue;
                }
                const double cosine = cad_clamp(cad_v3_dot(u, v) / lengths, -1.0, 1.0);
                report->min_surface_angle = dmin(report->min_surface_angle, acos(cosine) * 180.0 / CAD_PI);
            }
        }
        if (quality.min_dihedral < options->min_acceptable_dihedral) {
            str_clear(&report->error);
            str_appendf(&report->error,
                        "the mesh's worst dihedral angle is %f degrees, below the %f asked for; it is returned but "
                        "should not be solved with",
                        quality.min_dihedral, options->min_acceptable_dihedral);
            // NAME THE STAGE THAT IS ACTUALLY AT FAULT. A tetrahedron cannot
            // be better than the boundary triangle it stands on, so when the
            // surface is just as bad, reporting this as a volume-quality
            // failure sends the reader to the wrong file -- it sent me there
            // for most of an afternoon. The volume mesher's flipping and
            // smoothing cannot repair a degenerate input and should not be
            // blamed for failing to.
            if (report->min_surface_angle < options->min_acceptable_dihedral) {
                str_appendf(&report->error,
                            ". The surface mesh it was built on is no better -- its worst triangle angle is %f "
                            "degrees -- so this is a surface meshing problem rather than a volume one, and a finer "
                            "or less abruptly graded sizing field is what would fix it",
                            report->min_surface_angle);
            }
            report->ok = false;
            goto done;
        }
        report->ok = true;
        ok = true;
    }

done:
    fem_sizing_field_free(&sizing);
    fem_surface_mesh_free(&surface);
    array_free(&tets);
    array_free(&keep);
    array_free(&on_boundary);
    array_free(&repairable);
    array_free(&sum);
    array_free(&count);
    str_free(&check_error);
    return ok;
}
