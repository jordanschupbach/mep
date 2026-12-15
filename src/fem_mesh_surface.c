// Surface meshing in parameter space (plans/CAD_FEM_PLAN.md Part G.2).
//
// WHY THIS CANNOT BE A GENERIC 2D MESHER. A face is meshed in its own
// (u, v), because that is where its boundary is a polygon and its
// interior is simply connected. But an element that is well-shaped in
// (u, v) is not well-shaped in space: a cylinder's parameters are an
// angle and a height, so a square in parameter space is a rectangle of
// aspect ratio r on the surface. Every length and angle below is
// therefore measured under the metric the surface induces on its
// parameters -- the first fundamental form -- and that is the whole
// difference between this and a mesher that happens to run on a
// rectangle.
//
// SHARED EDGES ARE MESHED ONCE. Two faces meeting along an edge get the
// *same* nodes on it, which is what makes the result a closed surface
// rather than a pile of patches that nearly line up. A per-face mesher
// that does not do this is the most common way to produce a surface mesh
// with cracks in it that no amount of tolerance will close.
//
// The refinement is Ruppert's: triangulate the boundary, then repeatedly
// split the worst triangle at its circumcentre, except that a point which
// would encroach on a boundary segment splits that segment instead. That
// exception is what keeps the boundary in the triangulation without a
// separate recovery step, and it is why the minimum angle is capped at
// 25 degrees below -- past about 20.7 the method can cycle, and that is a
// property of the algorithm rather than a tolerance to tune.

#include "cad_predicates.h"
#include "fem_mesh.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/sort.h"

static double dmin(double a, double b) { return (b < a) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }
static int imin(int a, int b) { return (b < a) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }

// (int)q as HEAD's static_cast gave it on x86-64: a NaN or out-of-range
// quotient (a zero or non-finite size or bucket) is undefined in C and
// converted to INT_MIN there, which the clamps around it then pin.
static int int_like_x86(double q) { return (q > -2147483649.0 && q < 2147483648.0) ? (int)q : INT_MIN; }

// a + d wrapping as HEAD's signed add did on x86-64: llround gives
// LLONG_MIN for a NaN or huge coordinate, and stepping a cell below that
// overflowed (undefined in C).
static long long add_wrapping(long long a, int d) { return (long long)((unsigned long long)a + (unsigned long long)(long long)d); }

typedef struct Vec2 {
    double x, y;
} Vec2;

typedef struct Vec2s {
    Vec2 *items;
    size_t len, cap;
} Vec2s;

typedef struct Ints {
    int *items;
    size_t len, cap;
} Ints;

typedef struct Doubles {
    double *items;
    size_t len, cap;
} Doubles;

typedef struct Segment {
    int first, second;
} Segment;

typedef struct Segments {
    Segment *items;
    size_t len, cap;
} Segments;

// The metric at a parameter point: lengths and angles in (u, v) measured
// as the surface sees them.
typedef struct Metric {
    double e, f, g;
} Metric;

// The 3D length of a step in parameter space.
static double metric_length_of(const Metric *m, Vec2 d) {
    return sqrt(dmax(0.0, m->e * d.x * d.x + 2.0 * m->f * d.x * d.y + m->g * d.y * d.y));
}

static Metric metric_at(const CadSurface *surface, Vec2 uv) {
    Metric m = {1.0, 0.0, 1.0};
    cad_surface_first_fundamental_form(surface, uv.x, uv.y, &m.e, &m.f, &m.g);
    if (!(m.e > 0.0)) m.e = 1.0;
    if (!(m.g > 0.0)) m.g = 1.0;
    return m;
}

// The 3D length of the segment ab, measured through the metric at its
// two ends. Averaging the two is a midpoint rule on the arc length
// integral and is exact for a metric that varies linearly.
static double metric_length(const CadSurface *surface, Vec2 a, Vec2 b) {
    const Vec2 d = {b.x - a.x, b.y - a.y};
    const Metric ma = metric_at(surface, a);
    const Metric mb = metric_at(surface, b);
    return 0.5 * (metric_length_of(&ma, d) + metric_length_of(&mb, d));
}

typedef struct Tri {
    int a, b, c;
    bool alive;
} Tri;

typedef struct Tris {
    Tri *items;
    size_t len, cap;
} Tris;

static void coord(const Vec2s *points, int i, double out[2]) {
    out[0] = points->items[i].x;
    out[1] = points->items[i].y;
}

static void push_tri(Tris *tris, int a, int b, int c) {
    const Tri t = {a, b, c, true};
    array_push(tris, t);
}

// TIES ARE BROKEN SYMBOLICALLY, THE SAME WAY PART G.3 BREAKS THEM.
// Exactly cocircular points are common on the faces a mesher meets --
// a lattice of them on a planar face is cocircular four at a time --
// and "cad_incircle returned zero, so no conflict" is not a consistent
// rule: the cavity a point digs stops being star-shaped and the
// triangulation is refilled with whatever the round-off suggested.
// Lifting point i onto the paraboloid by e^i more than its neighbours
// is a regular triangulation with weights too small to hide any point
// and it has no ties. cad_incircle is the determinant of the lifted
// points, so raising one lift moves it by the cofactor of that entry,
// which is up to sign a cad_orient2d of the other three; the signs
// alternate and were measured against a direct evaluation of the
// determinant rather than derived.
//
// THIS DOES NOT FIX THE SCALE-DEPENDENCE RECORDED IN THE PLAN, and it
// was written while looking for it. A cylinder's cap has boundary
// nodes that are cocircular in intent and not in fact: they come from
// evaluating a circle at parameters, so they sit on it to within
// round-off. The exact predicate then answers correctly for the points
// it was actually given, the answer differs between one scale and
// another because the round-off does, and there is no tie to break.
// What is left is that a *nearly* degenerate point set has many valid
// Delaunay triangulations and some of them contain slivers -- which is
// the refinement pass's job to remove, and the note at the
// encroachment test below says why it currently cannot.
static bool in_circle(const Vec2s *points, int a, int b, int c, int p) {
    const int v[4] = {a, b, c, p};
    double at[4][2];
    for (int k = 0; k < 4; ++k) coord(points, v[k], at[k]);
    const int s = cad_incircle(at[0], at[1], at[2], at[3]);
    if (s != 0) return s > 0;
    int order[4] = {0, 1, 2, 3};
    for (int k = 1; k < 4; ++k) {
        for (int m = k; m > 0 && v[order[m]] < v[order[m - 1]]; --m) {
            const int swap = order[m];
            order[m] = order[m - 1];
            order[m - 1] = swap;
        }
    }
    for (int o = 0; o < 4; ++o) {
        const int j = order[o];
        const double *other[3];
        int filled = 0;
        for (int r = 0; r < 4; ++r) {
            if (r != j) other[filled++] = at[r];
        }
        const int side = cad_orient2d(other[0], other[1], other[2]);
        if (side == 0) continue;
        return (j % 2 == 0) ? side > 0 : side < 0;
    }
    // All four collinear: the determinant is identically zero and no
    // perturbation of the lift alone breaks it.
    return false;
}

static bool conflicts(const Vec2s *points, int infinity, const Tri *t, int p) {
    double point[2];
    coord(points, p, point);
    if (t->c != infinity) return in_circle(points, t->a, t->b, t->c, p);
    double a[2], b[2];
    coord(points, t->a, a);
    coord(points, t->b, b);
    const int side = cad_orient2d(a, b, point);
    if (side != 0) return side > 0;
    const double ux = b[0] - a[0];
    const double uy = b[1] - a[1];
    return (point[0] - a[0]) * ux + (point[1] - a[1]) * uy > 0.0 &&
           (point[0] - b[0]) * ux + (point[1] - b[1]) * uy < 0.0;
}

// Delaunay by Bowyer-Watson with a vertex at infinity, exactly as
// cad_tessellate.c does it and for the reason recorded there: a super
// triangle cannot be made big enough, because it is the circumcircles
// that have to be contained and a sliver's is unbounded. `out` is
// replaced.
static void triangulate(const Vec2s *points, Tris *out) {
    array_clear(out);
    const int count = (int)points->len;
    if (count < 3) return;
    const int infinity = count;

    int second = -1;
    for (int i = 1; i < count && second < 0; ++i) {
        if (points->items[i].x != points->items[0].x || points->items[i].y != points->items[0].y) second = i;
    }
    if (second < 0) return;
    int third = -1;
    double p0[2], p1[2], p2[2];
    coord(points, 0, p0);
    coord(points, second, p1);
    for (int i = second + 1; i < count && third < 0; ++i) {
        coord(points, i, p2);
        if (cad_orient2d(p0, p1, p2) != 0) third = i;
    }
    if (third < 0) return;

    Tris tris = {NULL, 0, 0};
    Tri seed = {0, second, third, true};
    coord(points, seed.a, p0);
    coord(points, seed.b, p1);
    coord(points, seed.c, p2);
    if (cad_orient2d(p0, p1, p2) < 0) {
        const int swap = seed.b;
        seed.b = seed.c;
        seed.c = swap;
    }
    array_push(&tris, seed);
    push_tri(&tris, seed.b, seed.a, infinity);
    push_tri(&tris, seed.c, seed.b, infinity);
    push_tri(&tris, seed.a, seed.c, infinity);

    Segments cavity = {NULL, 0, 0};
    size_t dead = 0;
    for (int i = 0; i < count; ++i) {
        if (i == 0 || i == second || i == third) continue;
        if (dead * 2 > tris.len) {
            size_t kept = 0;
            for (size_t k = 0; k < tris.len; ++k) {
                if (tris.items[k].alive) tris.items[kept++] = tris.items[k];
            }
            tris.len = kept;
            dead = 0;
        }
        array_clear(&cavity);
        for (size_t k = 0; k < tris.len; ++k) {
            Tri *t = &tris.items[k];
            if (!t->alive || !conflicts(points, infinity, t, i)) continue;
            t->alive = false;
            ++dead;
            const Segment ab = {t->a, t->b}, bc = {t->b, t->c}, ca = {t->c, t->a};
            array_push(&cavity, ab);
            array_push(&cavity, bc);
            array_push(&cavity, ca);
        }
        for (size_t e = 0; e < cavity.len; ++e) {
            bool shared = false;
            for (size_t f = 0; f < cavity.len && !shared; ++f) {
                if (e == f) continue;
                if (cavity.items[e].first == cavity.items[f].second && cavity.items[e].second == cavity.items[f].first) {
                    shared = true;
                }
            }
            if (shared) continue;
            const int from = cavity.items[e].first;
            const int to = cavity.items[e].second;
            if (from == infinity) {
                push_tri(&tris, to, i, infinity);
            } else if (to == infinity) {
                push_tri(&tris, i, from, infinity);
            } else {
                push_tri(&tris, from, to, i);
            }
        }
    }
    for (size_t k = 0; k < tris.len; ++k) {
        if (tris.items[k].alive && tris.items[k].c != infinity) array_push(out, tris.items[k]);
    }
    array_free(&tris);
    array_free(&cavity);
}

// Is `p` inside the polygon, by ray crossing? The boundary is a closed
// chain of segment indices into `points`.
static bool inside_polygon(const Vec2s *points, const Segments *segments, Vec2 p) {
    bool inside = false;
    for (size_t s = 0; s < segments->len; ++s) {
        const Vec2 a = points->items[segments->items[s].first];
        const Vec2 b = points->items[segments->items[s].second];
        if ((a.y > p.y) == (b.y > p.y)) continue;
        const double x = a.x + (p.y - a.y) / (b.y - a.y) * (b.x - a.x);
        if (p.x < x) inside = !inside;
    }
    return inside;
}

// Ruppert's encroachment: a point encroaches a segment when it lies
// inside the segment's diametral circle. Splitting the segment instead of
// inserting the point is what keeps the boundary in the triangulation.
static bool encroaches(Vec2 a, Vec2 b, Vec2 p) {
    const Vec2 centre = {0.5 * (a.x + b.x), 0.5 * (a.y + b.y)};
    const double radius_squared = 0.25 * ((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
    const double dx = p.x - centre.x;
    const double dy = p.y - centre.y;
    return dx * dx + dy * dy < radius_squared * (1.0 - 1e-12);
}

static bool circumcentre(Vec2 a, Vec2 b, Vec2 c, Vec2 *out) {
    const double ax = a.x - c.x;
    const double ay = a.y - c.y;
    const double bx = b.x - c.x;
    const double by = b.y - c.y;
    const double d = 2.0 * (ax * by - ay * bx);
    if (fabs(d) < 1e-300) return false;
    const double a2 = ax * ax + ay * ay;
    const double b2 = bx * bx + by * by;
    out->x = c.x + (by * a2 - ay * b2) / d;
    out->y = c.y + (ax * b2 - bx * a2) / d;
    return true;
}

static double angle_opposite(double opposite, double x, double y) {
    const double cosine = (x * x + y * y - opposite * opposite) / (2.0 * x * y);
    return acos(dmax(-1.0, dmin(1.0, cosine)));
}

// The smallest angle of a triangle, measured *through the metric* -- so
// what is reported is the angle the element has in space, not in
// parameter space.
static double smallest_angle(const CadSurface *surface, Vec2 a, Vec2 b, Vec2 c) {
    const double ab = metric_length(surface, a, b);
    const double bc = metric_length(surface, b, c);
    const double ca = metric_length(surface, c, a);
    if (!(ab > 0.0 && bc > 0.0 && ca > 0.0)) return 0.0;
    // std::min of an initializer list: the first smallest wins.
    double m = angle_opposite(bc, ab, ca);
    const double second = angle_opposite(ca, ab, bc);
    const double third = angle_opposite(ab, bc, ca);
    if (second < m) m = second;
    if (third < m) m = third;
    return m;
}

// Directed edges for the closedness test, sorted so each one's count and
// its reverse can be found.
typedef struct DirectedEdge {
    int from, to;
} DirectedEdge;

static int cmp_directed(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const DirectedEdge *x = a, *y = b;
    if (x->from != y->from) return x->from < y->from ? -1 : 1;
    if (x->to != y->to) return x->to < y->to ? -1 : 1;
    return 0;
}

// How many times `key` occurs in the sorted run.
static size_t directed_count(const DirectedEdge *edges, size_t n, DirectedEdge key) {
    const size_t lo = sort_lower_bound(edges, n, sizeof *edges, &key, cmp_directed, NULL);
    const size_t hi = sort_upper_bound(edges, n, sizeof *edges, &key, cmp_directed, NULL);
    return hi - lo;
}

bool fem_surface_mesh_is_closed(const FemSurfaceMesh *m) {
    // Whether every directed edge is used once and its reverse once does
    // not depend on the order the edges are visited in, so a sorted array
    // stands in for HEAD's std::map of counts.
    const size_t n = m->triangles.len * 3;
    if (n == 0) return false;
    DirectedEdge *edges = malloc(n * sizeof *edges);
    for (size_t t = 0; t < m->triangles.len; ++t) {
        const FemSurfaceTriangle *tri = &m->triangles.items[t];
        const int v[3] = {tri->a, tri->b, tri->c};
        for (int k = 0; k < 3; ++k) {
            edges[t * 3 + (size_t)k].from = v[k];
            edges[t * 3 + (size_t)k].to = v[(k + 1) % 3];
        }
    }
    sort_stable(edges, n, sizeof *edges, cmp_directed, NULL);
    bool closed = true;
    for (size_t i = 0; i < n && closed; ++i) {
        if (directed_count(edges, n, edges[i]) != 1) closed = false;
        const DirectedEdge reverse = {edges[i].to, edges[i].from};
        if (closed && directed_count(edges, n, reverse) != 1) closed = false;
    }
    free(edges);
    return closed;
}

double fem_surface_mesh_signed_volume(const FemSurfaceMesh *m) {
    double total = 0.0;
    for (size_t t = 0; t < m->triangles.len; ++t) {
        const FemSurfaceTriangle *tri = &m->triangles.items[t];
        const CadVec3 a = m->nodes.items[tri->a];
        const CadVec3 b = m->nodes.items[tri->b];
        const CadVec3 c = m->nodes.items[tri->c];
        total += cad_v3_dot(a, cad_v3_cross(b, c));
    }
    return total / 6.0;
}

// --- MeshSurface's working state -----------------------------------------

static uint64_t id_key(CadEntityId id) { return (uint64_t)(uint32_t)id; }

typedef struct EdgeChain {
    Ints nodes;       // in the edge's own direction
    Doubles params;
} EdgeChain;

typedef struct EdgeChains {
    EdgeChain *items;
    size_t len, cap;
} EdgeChains;

static int node_for_point(FemSurfaceMesh *out, CadVec3 p, FemProvenance where) {
    array_push(&out->nodes, p);
    array_push(&out->provenance, where);
    return (int)out->nodes.len - 1;
}

static int vertex_node_or(const IntMap *vertex_node, CadEntityId vertex, FemSurfaceMesh *out, CadVec3 p) {
    const int *found = intmap_get(vertex_node, id_key(vertex));
    if (found != NULL) return *found;
    const FemProvenance none = FEM_PROVENANCE_INIT;
    return node_for_point(out, p, none);
}

static void warn_face(FemMeshReport *report, CadEntityId face, const char *what) {
    Str s = STR_INIT;
    str_appendf(&s, "face %d %s", face, what);
    strlist_push(&report->warnings, str_view(&s));
    str_free(&s);
}

// The refinement passes' spatial grid: 64 x 64 buckets over the face's
// parameter extent (an index outside is clamped into it), each holding
// point indices in insertion order.
#define BUCKETS 64

typedef struct Bucket {
    int u, v;
} Bucket;

typedef struct BucketGrid {
    CadInterval extent_u, extent_v;
    double bucket_u, bucket_v;
    Ints cells[BUCKETS * BUCKETS];
} BucketGrid;

static Bucket bucket_of(const BucketGrid *g, Vec2 p) {
    const Bucket b = {imax(0, imin(BUCKETS - 1, int_like_x86((p.x - g->extent_u.lo) / g->bucket_u))),
                      imax(0, imin(BUCKETS - 1, int_like_x86((p.y - g->extent_v.lo) / g->bucket_v)))};
    return b;
}

// The weld grid: cells keyed by three rounded coordinates, each holding
// the node last filed there (a hash of the key to a chain of entries).
typedef struct WeldEntry {
    long long key[3];
    int node;
    int next;
} WeldEntry;

typedef struct WeldEntries {
    WeldEntry *items;
    size_t len, cap;
} WeldEntries;

static uint64_t weld_hash(const long long key[3]) {
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < 3; ++i) {
        h ^= (uint64_t)key[i];
        h *= 1099511628211ull;
    }
    return h;
}

static int weld_find(const IntMap *heads, const WeldEntries *entries, const long long key[3]) {
    const int *head = intmap_get(heads, weld_hash(key));
    for (int at = head ? *head : -1; at >= 0; at = entries->items[at].next) {
        const WeldEntry *e = &entries->items[at];
        if (e->key[0] == key[0] && e->key[1] == key[1] && e->key[2] == key[2]) return at;
    }
    return -1;
}

static void weld_assign(IntMap *heads, WeldEntries *entries, const long long key[3], int node) {
    const int at = weld_find(heads, entries, key);
    if (at >= 0) {
        entries->items[at].node = node;
        return;
    }
    bool added = false;
    int *head = intmap_put(heads, weld_hash(key), &added);
    WeldEntry e;
    memcpy(e.key, key, sizeof e.key);
    e.node = node;
    e.next = added ? -1 : *head;
    array_push(entries, e);
    *head = (int)entries->len - 1;
}

bool fem_mesh_surface(const CadModel *model, const CadEntityId *bodies, size_t body_count,
                      const FemSurfaceMeshOptions *options, const FemSizingField *sizing, FemSurfaceMesh *out,
                      FemMeshReport *report) {
    fem_surface_mesh_free(out);
    strlist_free(&report->warnings);
    str_clear(&report->error);

    // --- Nodes shared between faces ----------------------------------------
    //
    // A vertex gets one node; an edge gets one chain of nodes, used by
    // both faces that meet along it. Built first, so that every face
    // mesher below finds its boundary already discretised.
    IntMap vertex_node;  // vertex id -> node
    intmap_init(&vertex_node, sizeof(int));
    IntMap edge_chain;  // edge id -> index into `chains`
    intmap_init(&edge_chain, sizeof(int));
    EdgeChains chains = {NULL, 0, 0};

    CadEntityIds faces = {NULL, 0, 0};
    CadEntityIds ids = {NULL, 0, 0};
    for (size_t bi = 0; bi < body_count; ++bi) {
        const CadBody *solid = cad_model_body(model, bodies[bi]);
        if (solid == NULL) continue;
        for (size_t si = 0; si < solid->shells.len; ++si) {
            const CadEntityId shell = solid->shells.items[si];
            const CadShell *shell_entity = cad_model_shell(model, shell);
            for (size_t f = 0; f < shell_entity->faces.len; ++f) array_push(&faces, shell_entity->faces.items[f]);
            cad_model_vertices_of_shell(model, shell, &ids);
            for (size_t vi = 0; vi < ids.len; ++vi) {
                const CadEntityId vertex = ids.items[vi];
                if (intmap_has(&vertex_node, id_key(vertex))) continue;
                FemProvenance where = FEM_PROVENANCE_INIT;
                where.vertex = vertex;
                const int node = node_for_point(out, cad_model_vertex(model, vertex)->point, where);
                *(int *)intmap_put(&vertex_node, id_key(vertex), NULL) = node;
            }
            cad_model_edges_of_shell(model, shell, &ids);
            for (size_t ei = 0; ei < ids.len; ++ei) {
                const CadEntityId edge_id = ids.items[ei];
                if (intmap_has(&edge_chain, id_key(edge_id))) continue;
                const CadEdge *edge = cad_model_edge(model, edge_id);
                const CadCurve3 *curve = cad_model_curve_at(model, edge->curve);
                if (curve == NULL) continue;
                EdgeChain chain = {{NULL, 0, 0}, {NULL, 0, 0}};
                // Walk the edge, stepping by whatever the sizing field
                // asks for where we are. Stepping uniformly would ignore
                // the field entirely on an edge that runs from a fine
                // region into a coarse one.
                array_push(&chain.params, edge->t_start);
                const double span = edge->t_end - edge->t_start;
                const double length = cad_curve3_length_between(curve, edge->t_start, edge->t_end, 1e-7);
                if (!(fabs(span) > 0.0) || !(length > 0.0)) {
                    array_push(&chains, chain);
                    *(int *)intmap_put(&edge_chain, id_key(edge_id), NULL) = (int)chains.len - 1;
                    continue;
                }
                double t = edge->t_start;
                for (int guard = 0; guard < 100000; ++guard) {
                    const double size = fem_sizing_field_at(sizing, cad_curve3_point(curve, t));
                    // Parameter step for that 3D step, from the local
                    // ratio of arc length to parameter.
                    const double probe = span * 1e-4;
                    const double local =
                        cad_v3_length(cad_v3_sub(cad_curve3_point(curve, t + probe), cad_curve3_point(curve, t)));
                    const double per_parameter = local > 0.0 ? local / fabs(probe) : length / fabs(span);
                    double step = size / dmax(1e-30, per_parameter);
                    step = dmin(step, fabs(span));
                    t += span > 0.0 ? step : -step;
                    if ((span > 0.0 && t >= edge->t_end - fabs(span) * 1e-9) ||
                        (span < 0.0 && t <= edge->t_end + fabs(span) * 1e-9)) {
                        break;
                    }
                    array_push(&chain.params, t);
                }
                array_push(&chain.params, edge->t_end);
                // The two ends are the edge's vertices, which already
                // have nodes; the rest are new and belong to the edge.
                const int first =
                    vertex_node_or(&vertex_node, edge->start_vertex, out, cad_curve3_point(curve, edge->t_start));
                array_push(&chain.nodes, first);
                for (size_t i = 1; i + 1 < chain.params.len; ++i) {
                    FemProvenance where = FEM_PROVENANCE_INIT;
                    where.edge = edge_id;
                    where.u = chain.params.items[i];
                    array_push(&chain.nodes, node_for_point(out, cad_curve3_point(curve, chain.params.items[i]), where));
                }
                const int last =
                    vertex_node_or(&vertex_node, edge->end_vertex, out, cad_curve3_point(curve, edge->t_end));
                array_push(&chain.nodes, last);
                array_push(&chains, chain);
                *(int *)intmap_put(&edge_chain, id_key(edge_id), NULL) = (int)chains.len - 1;
            }
        }
    }
    array_free(&ids);

    // --- One face at a time --------------------------------------------------
    Vec2s points = {NULL, 0, 0};
    Ints global = {NULL, 0, 0};  // parallel to points: the surface mesh node
    Segments segments = {NULL, 0, 0};
    Tris tris = {NULL, 0, 0};
    Tris inside = {NULL, 0, 0};
    Vec2s wanted = {NULL, 0, 0};
    BucketGrid *grid = calloc(1, sizeof *grid);
    for (size_t fi = 0; fi < faces.len; ++fi) {
        const CadEntityId face_id = faces.items[fi];
        const CadFace *face = cad_model_face(model, face_id);
        const CadSurface *surface = cad_model_surface_at(model, face->surface);
        if (surface == NULL) {
            warn_face(report, face_id, "has no surface");
            continue;
        }

        // The boundary, in this face's parameters. Each coedge
        // contributes the shared nodes of its edge, mapped into (u, v)
        // through the p-curve so that the parameter values are this
        // face's and the *nodes* are the shared ones.
        array_clear(&points);
        array_clear(&global);
        array_clear(&segments);
        bool usable = true;
        for (size_t li = 0; li < face->loops.len; ++li) {
            const CadLoop *loop = cad_model_loop(model, face->loops.items[li]);
            if (loop == NULL) continue;
            const int loop_start = (int)points.len;
            for (size_t ci = 0; ci < loop->coedges.len; ++ci) {
                const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[ci]);
                const CadCurve3 *pcurve = cad_model_pcurve_at(model, coedge->pcurve);
                const CadEdge *edge = cad_model_edge(model, coedge->edge);
                if (pcurve == NULL || edge == NULL) {
                    usable = false;
                    break;
                }
                const int *chain_index = intmap_get(&edge_chain, id_key(coedge->edge));
                if (chain_index == NULL) continue;  // an edge with no chain has fewer than two nodes
                const EdgeChain *chain = &chains.items[*chain_index];
                if (chain->nodes.len < 2) continue;
                double p_lo = 0.0;
                double p_hi = 0.0;
                cad_curve3_domain(pcurve, &p_lo, &p_hi);
                const double t_lo = edge->t_start;
                const double t_hi = edge->t_end;
                const bool forward = coedge->orientation == CAD_FORWARD;
                const size_t n = chain->nodes.len;
                for (size_t i = 0; i + 1 < n; ++i) {
                    const size_t at = forward ? i : n - 1 - i;
                    // The p-curve is parameterised over its own domain,
                    // running the way the coedge does; the edge's node i
                    // sits at the matching fraction along it.
                    const double fraction = fabs(t_hi - t_lo) > 0.0 ? (chain->params.items[at] - t_lo) / (t_hi - t_lo)
                                                                    : (double)at / (double)(n - 1);
                    const double along = forward ? fraction : 1.0 - fraction;
                    const CadVec3 on_pcurve = cad_curve3_point(pcurve, p_lo + (p_hi - p_lo) * along);
                    const Vec2 uv = {on_pcurve.x, on_pcurve.y};
                    array_push(&points, uv);
                    array_push(&global, chain->nodes.items[at]);
                }
            }
            if (!usable) break;
            const int loop_end = (int)points.len;
            if (loop_end - loop_start < 3) continue;
            for (int i = loop_start; i < loop_end; ++i) {
                const Segment s = {i, i + 1 < loop_end ? i + 1 : loop_start};
                array_push(&segments, s);
            }
        }
        if (!usable || segments.len < 3) {
            warn_face(report, face_id, "could not be bounded in parameter space");
            continue;
        }

        // --- Refinement ----------------------------------------------------
        //
        // IN PASSES, NOT ONE POINT AT A TIME. Ruppert's algorithm reads
        // "find the worst triangle, split it, repeat", and implemented
        // literally that re-triangulates the whole face for every point
        // inserted: quadratic work per point, cubic overall, and it does
        // not finish. Each pass here collects every triangle that wants
        // splitting, inserts the circumcentres that are far enough apart
        // to be worth inserting, and re-triangulates once. Element size
        // roughly halves per pass where it is too big, so a handful of
        // passes does what thousands of single insertions would.
        //
        // BOUNDARY SEGMENTS ARE NEVER SPLIT, and that is a departure from
        // Ruppert made on purpose. His rule splits an encroached segment,
        // which is what guarantees both the angle bound and the
        // boundary's presence in the triangulation. But a segment here
        // lies on a CAD edge shared with the face on the other side, and
        // that face is meshed separately: splitting it here and not there
        // leaves the two faces with different nodes along their common
        // edge, and the surface no longer closes. A mesh with a crack in
        // it is worth far less than a slightly worse-shaped element
        // beside the boundary. So the edges are discretised to the sizing
        // field before any face is meshed, and a refinement point that
        // would encroach one is dropped.
        // --- Seeding the interior -------------------------------------------
        //
        // A grid in parameter space, spaced so that its *3D* spacing is
        // the size the field asks for, kept where it falls inside the
        // face. Refinement alone would get here eventually on a simple
        // face and does not get here at all on a hard one: a sphere is
        // one face whose whole boundary is its seam, used twice, so the
        // starting triangulation is two parallel chains of points with
        // nothing between them, every triangle spans the entire face,
        // and the circumcentres of such triangles land outside it. Laying
        // down a grid first turns every face into the easy case and
        // leaves refinement to do what it is good at, which is fixing up
        // what the grid could not know about.
        {
            // A default-constructed Interval in HEAD: [0, 0], not empty,
            // so the extent always reaches the parameter origin.
            CadInterval extent_u = cad_interval(0.0, 0.0);
            CadInterval extent_v = cad_interval(0.0, 0.0);
            for (size_t k = 0; k < points.len; ++k) {
                cad_interval_expand(&extent_u, points.items[k].x);
                cad_interval_expand(&extent_v, points.items[k].y);
            }
            const Vec2 middle = {cad_interval_mid(extent_u), cad_interval_mid(extent_v)};
            const Metric metric = metric_at(surface, middle);
            const double size = fem_sizing_field_at(sizing, cad_surface_point(surface, middle.x, middle.y));
            const double step_u = size / sqrt(dmax(1e-30, metric.e));
            const double step_v = size / sqrt(dmax(1e-30, metric.g));
            const int steps_u = imax(1, imin(400, int_like_x86(ceil(cad_interval_width(extent_u) / step_u))));
            const int steps_v = imax(1, imin(400, int_like_x86(ceil(cad_interval_width(extent_v) / step_v))));
            for (int i = 1; i < steps_u; ++i) {
                for (int j = 1; j < steps_v; ++j) {
                    if ((int)points.len >= options->max_points_per_face) break;
                    const Vec2 at = {extent_u.lo + cad_interval_width(extent_u) * (double)i / (double)steps_u,
                                     extent_v.lo + cad_interval_width(extent_v) * (double)j / (double)steps_v};
                    if (!inside_polygon(&points, &segments, at)) continue;
                    // Not on top of the boundary, which would make a
                    // sliver rather than an element.
                    bool crowded = false;
                    for (size_t k = 0; k < points.len && !crowded; ++k) {
                        if (metric_length(surface, points.items[k], at) < size * 0.4) crowded = true;
                    }
                    if (crowded) continue;
                    array_push(&points, at);
                    FemProvenance where = FEM_PROVENANCE_INIT;
                    where.face = face_id;
                    where.u = at.x;
                    where.v = at.y;
                    array_push(&global, node_for_point(out, cad_surface_point(surface, at.x, at.y), where));
                }
            }
        }

        const double min_angle = dmin(options->min_angle, 25.0) * CAD_PI / 180.0;
        array_clear(&tris);
        for (int pass = 0; pass < 24; ++pass) {
            triangulate(&points, &tris);
            array_clear(&inside);
            for (size_t k = 0; k < tris.len; ++k) {
                const Tri t = tris.items[k];
                const Vec2 centroid = {
                    (points.items[t.a].x + points.items[t.b].x + points.items[t.c].x) / 3.0,
                    (points.items[t.a].y + points.items[t.b].y + points.items[t.c].y) / 3.0};
                if (inside_polygon(&points, &segments, centroid)) array_push(&inside, t);
            }
            {
                const Tris swap = tris;
                tris = inside;
                inside = swap;
            }
            if ((int)points.len >= options->max_points_per_face) {
                warn_face(report, face_id, "hit its refinement budget");
                break;
            }

            array_clear(&wanted);
            for (size_t k = 0; k < tris.len; ++k) {
                const Tri t = tris.items[k];
                const Vec2 a = points.items[t.a];
                const Vec2 b = points.items[t.b];
                const Vec2 c = points.items[t.c];
                Vec2 centre = {0.0, 0.0};
                if (!circumcentre(a, b, c, &centre)) continue;
                const double wanted_size = fem_sizing_field_at(sizing, cad_surface_point(surface, centre.x, centre.y));
                // std::max of an initializer list: the first largest wins.
                double longest = metric_length(surface, a, b);
                const double bc = metric_length(surface, b, c);
                const double ca = metric_length(surface, c, a);
                if (longest < bc) longest = bc;
                if (longest < ca) longest = ca;
                const bool too_big = longest > wanted_size * 1.3;
                const bool too_thin = smallest_angle(surface, a, b, c) < min_angle;
                if (!too_big && !too_thin) continue;
                if (!inside_polygon(&points, &segments, centre)) continue;
                bool encroached = false;
                for (size_t s = 0; s < segments.len; ++s) {
                    if (encroaches(points.items[segments.items[s].first], points.items[segments.items[s].second],
                                   centre)) {
                        encroached = true;
                        break;
                    }
                }
                // ENCROACHMENT IS SKIPPED WHERE RUPPERT WOULD SPLIT, AND
                // THAT IS WHY BOUNDARY SLIVERS SURVIVE. The algorithm's
                // answer to a circumcentre that encroaches a boundary
                // segment is to split the segment instead, which is what
                // makes it terminate with a guaranteed minimum angle. It
                // cannot be done here: these segments are shared with the
                // neighbouring face, and a face that splits one on its own
                // disagrees with its neighbour about the nodes along their
                // common edge -- which was tried and broke closure. Doing
                // it properly means refining the *edge* discretisation,
                // before any face is meshed, so that both faces see the
                // same split. Until then a thin triangle against the
                // boundary is left alone, and that is the mechanism behind
                // the scale-dependence the plan records: which near-
                // degenerate triangulation comes out decides whether there
                // is such a triangle, and nothing downstream can remove it.
                if (encroached) continue;
                array_push(&wanted, centre);
            }
            if (wanted.len == 0) break;

            // Points too close together make slivers rather than
            // progress, so a candidate is dropped if anything is already
            // within half the size asked for there.
            //
            // THROUGH A GRID, because the obvious loop over every point
            // is quadratic per candidate and cubic per pass -- which is
            // what turned a cylinder into a hang. The grid is over
            // parameter space and the query box is the metric distance
            // converted back into parameters, so what is compared is
            // still a distance on the surface.
            grid->extent_u = cad_interval(0.0, 0.0);  // HEAD's default Interval, as above
            grid->extent_v = cad_interval(0.0, 0.0);
            for (size_t k = 0; k < points.len; ++k) {
                cad_interval_expand(&grid->extent_u, points.items[k].x);
                cad_interval_expand(&grid->extent_v, points.items[k].y);
            }
            grid->bucket_u = dmax(1e-12, cad_interval_width(grid->extent_u) / BUCKETS);
            grid->bucket_v = dmax(1e-12, cad_interval_width(grid->extent_v) / BUCKETS);
            for (int k = 0; k < BUCKETS * BUCKETS; ++k) array_clear(&grid->cells[k]);
            for (size_t k = 0; k < points.len; ++k) {
                const Bucket b = bucket_of(grid, points.items[k]);
                array_push(&grid->cells[b.u * BUCKETS + b.v], (int)k);
            }
            int inserted = 0;
            for (size_t w = 0; w < wanted.len; ++w) {
                const Vec2 candidate = wanted.items[w];
                const CadVec3 at = cad_surface_point(surface, candidate.x, candidate.y);
                const double keep_apart = fem_sizing_field_at(sizing, at) * 0.5;
                const Metric metric = metric_at(surface, candidate);
                const double reach_u = keep_apart / sqrt(dmax(1e-30, metric.e));
                const double reach_v = keep_apart / sqrt(dmax(1e-30, metric.g));
                const Vec2 low = {candidate.x - reach_u, candidate.y - reach_v};
                const Vec2 high = {candidate.x + reach_u, candidate.y + reach_v};
                const Bucket lo = bucket_of(grid, low);
                const Bucket hi = bucket_of(grid, high);
                bool crowded = false;
                for (int bu = lo.u; bu <= hi.u && !crowded; ++bu) {
                    for (int bv = lo.v; bv <= hi.v && !crowded; ++bv) {
                        const Ints *cell = &grid->cells[bu * BUCKETS + bv];
                        for (size_t k = 0; k < cell->len; ++k) {
                            if (metric_length(surface, points.items[cell->items[k]], candidate) < keep_apart) {
                                crowded = true;
                                break;
                            }
                        }
                    }
                }
                if (crowded) continue;
                array_push(&points, candidate);
                const Bucket b = bucket_of(grid, candidate);
                array_push(&grid->cells[b.u * BUCKETS + b.v], (int)points.len - 1);
                FemProvenance where = FEM_PROVENANCE_INIT;
                where.face = face_id;
                where.u = candidate.x;
                where.v = candidate.y;
                array_push(&global, node_for_point(out, at, where));
                ++inserted;
                if ((int)points.len >= options->max_points_per_face) break;
            }
            if (inserted == 0) break;
        }

        // Emit, with the face's orientation applied so that every
        // triangle of the finished surface points out of the material.
        const bool flip = face->orientation == CAD_REVERSED;
        for (size_t k = 0; k < tris.len; ++k) {
            const Tri t = tris.items[k];
            FemSurfaceTriangle triangle;
            triangle.face = face_id;
            triangle.a = global.items[t.a];
            triangle.b = global.items[flip ? t.c : t.b];
            triangle.c = global.items[flip ? t.b : t.c];
            if (triangle.a == triangle.b || triangle.b == triangle.c || triangle.c == triangle.a) continue;
            array_push(&out->triangles, triangle);
        }
    }
    for (int k = 0; k < BUCKETS * BUCKETS; ++k) array_free(&grid->cells[k]);
    free(grid);
    array_free(&points);
    array_free(&global);
    array_free(&segments);
    array_free(&tris);
    array_free(&inside);
    array_free(&wanted);
    array_free(&faces);
    for (size_t c = 0; c < chains.len; ++c) {
        array_free(&chains.items[c].nodes);
        array_free(&chains.items[c].params);
    }
    array_free(&chains);
    intmap_free(&vertex_node);
    intmap_free(&edge_chain);

    // --- Welding -------------------------------------------------------------
    //
    // TWO NODES AT THE SAME PLACE ARE ONE NODE, and until they are, every
    // consumer downstream is working with geometry that is not what it
    // looks like. A vertex node and the first sample of an edge, or two
    // faces' discretisations of a shared edge, can land a few parts in a
    // billion apart -- close enough that nothing here notices and far
    // enough that they are distinct indices. The triangle between them is
    // not degenerate by area, so the check above lets it through, and the
    // tetrahedron built on it has a dihedral angle of zero.
    //
    // That is exactly what stopped the adaptive loop on an L-bracket: a
    // surface mesh of 442 nodes with one coincident pair and a shortest
    // edge of 4.2e-08 on a part ten units across, which the volume
    // mesher then reported as a quality failure. No amount of flipping or
    // smoothing repairs a degenerate input, and the error message blamed
    // the wrong stage.
    //
    // The tolerance is relative to the smallest size the field asks for
    // anywhere, because that is the shortest edge the mesher intends to
    // make and anything orders below it is not an edge, it is a
    // coincidence.
    {
        const double weld = dmax(sizing->min_size * 1e-6, 1e-12);
        const double cell = weld;
        IntMap heads;
        intmap_init(&heads, sizeof(int));
        WeldEntries entries = {NULL, 0, 0};
        const size_t node_count = out->nodes.len;
        int *replacement = malloc((node_count + 1) * sizeof *replacement);
        for (size_t i = 0; i < node_count; ++i) {
            const CadVec3 p = out->nodes.items[i];
            // Every one of the twenty-seven cells around it, so a pair
            // straddling a cell boundary is still found.
            int found = -1;
            for (int dx = -1; dx <= 1 && found < 0; ++dx) {
                for (int dy = -1; dy <= 1 && found < 0; ++dy) {
                    for (int dz = -1; dz <= 1 && found < 0; ++dz) {
                        const long long key[3] = {add_wrapping(llround(p.x / cell), dx),
                                                  add_wrapping(llround(p.y / cell), dy),
                                                  add_wrapping(llround(p.z / cell), dz)};
                        const int at = weld_find(&heads, &entries, key);
                        if (at < 0) continue;
                        const int candidate = entries.items[at].node;
                        if (cad_v3_length(cad_v3_sub(out->nodes.items[candidate], p)) <= weld) found = candidate;
                    }
                }
            }
            if (found >= 0) {
                replacement[i] = found;
                continue;
            }
            replacement[i] = (int)i;
            const long long key[3] = {llround(p.x / cell), llround(p.y / cell), llround(p.z / cell)};
            weld_assign(&heads, &entries, key, (int)i);
        }
        intmap_free(&heads);
        array_free(&entries);
        int welded = 0;
        for (size_t i = 0; i < node_count; ++i) {
            if (replacement[i] != (int)i) ++welded;
        }
        if (welded > 0) {
            // Compact, so the volume mesher never sees a node no triangle
            // uses -- a stray point inside the surface would be inserted
            // into the triangulation and is not wanted there.
            int *renumbered = malloc((node_count + 1) * sizeof *renumbered);
            for (size_t i = 0; i < node_count; ++i) renumbered[i] = -1;
            CadVec3s nodes = {NULL, 0, 0};
            FemProvenances provenance = {NULL, 0, 0};
            for (size_t i = 0; i < node_count; ++i) {
                if (replacement[i] != (int)i) continue;
                renumbered[i] = (int)nodes.len;
                array_push(&nodes, out->nodes.items[i]);
                if (i < out->provenance.len) array_push(&provenance, out->provenance.items[i]);
            }
            FemSurfaceTriangles kept = {NULL, 0, 0};
            for (size_t k = 0; k < out->triangles.len; ++k) {
                FemSurfaceTriangle t = out->triangles.items[k];
                t.a = renumbered[replacement[t.a]];
                t.b = renumbered[replacement[t.b]];
                t.c = renumbered[replacement[t.c]];
                // A triangle whose corners welded together had no area to
                // begin with; dropping it leaves the surface closed
                // because it was never separating anything.
                if (t.a == t.b || t.b == t.c || t.c == t.a) continue;
                array_push(&kept, t);
            }
            free(renumbered);
            fem_surface_mesh_free(out);
            out->nodes = nodes;
            out->provenance = provenance;
            out->triangles = kept;
            report->welded_nodes = welded;
            Str s = STR_INIT;
            str_appendf(&s, "%d coincident surface nodes were welded together", welded);
            strlist_push(&report->warnings, str_view(&s));
            str_free(&s);
        }
        free(replacement);
    }

    report->nodes = (int)out->nodes.len;
    report->triangles = (int)out->triangles.len;
    if (out->triangles.len == 0) {
        str_set(&report->error, sv_from_cstr("no face of these bodies could be meshed"));
        return false;
    }
    report->ok = true;
    return true;
}
