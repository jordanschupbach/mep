// Structured hexahedral meshing by sweeping (plans/CAD_FEM_PLAN.md G.6).
//
// WHY BOTHER, GIVEN A TETRAHEDRAL MESHER THAT WORKS. Tet4 is stiff in
// bending -- it locks, so a beam meshed with a few of them through its
// thickness comes out far too rigid -- and it is worse again under
// plasticity and near-incompressibility, where the constant strain over
// each element leaves no room for the volume-preserving part of the
// deformation to go. Hex8 has none of those problems, and a prismatic
// part is exactly the sort that gets bent. So the bodies that most want
// hexes are the ones whose shape makes hexes easy, which is why this is
// worth having even though it handles only some bodies.
//
// THE SHAPE OF THE ALGORITHM. A prismatic body is a profile times a
// length. Mesh the profile with quadrilaterals, copy that mesh up the
// length in layers, and join layer to layer: every quadrilateral becomes
// a column of hexahedra. The structure is exact -- the element count is
// quads times layers, the boundary is the profile mesh at top and bottom
// and the profile's boundary edges up the sides -- and none of it has to
// be discovered, which is the whole difference between this and the
// tetrahedral mesher.
//
// QUADRILATERALS FROM TRIANGLES, BY SUBDIVISION RATHER THAN BY PAIRING.
// The obvious way to get quads is to mesh with triangles and glue
// adjacent pairs together. It is obvious and it does not work well: the
// pairing is a matching problem, some triangles always end up with no
// partner, and a mesh that is mostly hexes with a few wedges scattered
// through it needs two element libraries to solve and two sets of
// quality rules to judge. Splitting each triangle into three quads
// instead -- corner, edge midpoint, centroid, other edge midpoint --
// always works, for any triangulation of any profile with any number of
// holes, and gives every element the same type. It costs three times as
// many elements, and each of them is better shaped than the triangle it
// came from was: an equilateral triangle yields three quads whose worst
// angle is sixty degrees.

#include "fem_mesh.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/sort.h"

// std::min / std::max of two, with their exact NaN behaviour.
static double dmin(double a, double b) { return (b < a) ? b : a; }
static double dmax(double a, double b) { return (a < b) ? b : a; }
static int imax(int a, int b) { return (a < b) ? b : a; }

// The six faces of a hexahedron, each wound so that it faces outwards.
// Used for the boundary and for nothing else, so it lives next to the
// ordering comment in the header rather than being rediscovered.
static const int kHexFaces[6][4] = {
    {0, 3, 2, 1},  // the 0-1-2-3 face, reversed so it faces away from 4-7
    {4, 5, 6, 7},  // the opposite one
    {0, 1, 5, 4}, {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};

typedef struct Ints {
    int *items;
    size_t len, cap;
} Ints;

static int cmp_int(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const int a = *(const int *)x, b = *(const int *)y;
    return (a > b) - (a < b);
}

double fem_hex_volume(const CadVec3 *nodes, const FemHexahedron *hex) {
    // By the divergence theorem over its six faces, each split into two
    // triangles. Not by decomposing into tetrahedra, which needs a
    // choice of diagonals and gives a different answer for each.
    double total = 0.0;
    for (int f = 0; f < 6; ++f) {
        const int *face = kHexFaces[f];
        const CadVec3 p0 = nodes[hex->n[face[0]]];
        const CadVec3 p1 = nodes[hex->n[face[1]]];
        const CadVec3 p2 = nodes[hex->n[face[2]]];
        const CadVec3 p3 = nodes[hex->n[face[3]]];
        total += cad_v3_dot(cad_v3_cross(p0, p1), p2) + cad_v3_dot(cad_v3_cross(p0, p2), p3);
    }
    return total / 6.0;
}

double fem_hex_scaled_jacobian(const CadVec3 *nodes, const FemHexahedron *hex) {
    // The three edges leaving each corner, in an order that is
    // right-handed for a cube wound as the header describes.
    static const int corner_edges[8][3] = {{1, 3, 4}, {2, 0, 5}, {3, 1, 6}, {0, 2, 7},
                                           {7, 5, 0}, {4, 6, 1}, {5, 7, 2}, {6, 4, 3}};
    double worst = 2.0;
    for (int i = 0; i < 8; ++i) {
        const CadVec3 at = nodes[hex->n[i]];
        CadVec3 edge[3];
        double length[3];
        bool degenerate = false;
        for (int k = 0; k < 3; ++k) {
            edge[k] = cad_v3_sub(nodes[hex->n[corner_edges[i][k]]], at);
            length[k] = cad_v3_length(edge[k]);
            if (!(length[k] > 0.0)) degenerate = true;
        }
        if (degenerate) return 0.0;
        const double scaled =
            cad_v3_dot(cad_v3_cross(edge[0], edge[1]), edge[2]) / (length[0] * length[1] * length[2]);
        worst = dmin(worst, scaled);
    }
    return worst > 1.0 ? 0.0 : worst;
}

// A hexahedron face's sorted corners.
typedef struct Key4 {
    int k[4];
} Key4;

typedef struct Key4s {
    Key4 *items;
    size_t len, cap;
} Key4s;

static int cmp_key4(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const int *a = ((const Key4 *)x)->k, *b = ((const Key4 *)y)->k;
    for (int i = 0; i < 4; ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

static Key4 face_key(const FemHexahedron *hex, int f, int corner[4]) {
    Key4 key;
    for (int k = 0; k < 4; ++k) {
        corner[k] = hex->n[kHexFaces[f][k]];
        key.k[k] = corner[k];
    }
    sort_stable(key.k, 4, sizeof(int), cmp_int, NULL);
    return key;
}

// A directed edge and the +1 or -1 it contributes.
typedef struct Directed {
    int u, v;
    int delta;
} Directed;

typedef struct DirectedArray {
    Directed *items;
    size_t len, cap;
} DirectedArray;

static int cmp_directed(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const Directed *a = x, *b = y;
    if (a->u != b->u) return a->u < b->u ? -1 : 1;
    if (a->v != b->v) return a->v < b->v ? -1 : 1;
    return 0;
}

bool fem_check_hexes(const FemVolumeMesh *mesh, Str *error) {
    const int node_count = (int)mesh->nodes.len;
    for (size_t i = 0; i < mesh->hexes.len; ++i) {
        const FemHexahedron *hex = &mesh->hexes.items[i];
        for (int k = 0; k < 8; ++k) {
            const int node = hex->n[k];
            if (node >= 0 && node < node_count) continue;
            str_clear(error);
            str_appendf(error, "hexahedron %zu refers to node %d, which does not exist", i, node);
            return false;
        }
        int sorted[8];
        memcpy(sorted, hex->n, sizeof sorted);
        sort_stable(sorted, 8, sizeof(int), cmp_int, NULL);
        bool repeated = false;
        for (int k = 0; k + 1 < 8; ++k) {
            if (sorted[k] == sorted[k + 1]) repeated = true;
        }
        if (repeated) {
            str_clear(error);
            str_appendf(error, "hexahedron %zu uses the same node twice", i);
            return false;
        }
        if (fem_hex_scaled_jacobian(mesh->nodes.items, hex) > 0.0) continue;
        str_clear(error);
        str_appendf(error, "hexahedron %zu is flat or turned inside out at one of its corners", i);
        return false;
    }
    Key4s uses = {NULL, 0, 0};
    int corner[4];
    for (size_t i = 0; i < mesh->hexes.len; ++i) {
        for (int f = 0; f < 6; ++f) array_push(&uses, face_key(&mesh->hexes.items[i], f, corner));
    }
    sort_stable(uses.items, uses.len, sizeof(Key4), cmp_key4, NULL);
    for (size_t i = 0; i < uses.len;) {
        size_t j = i + 1;
        while (j < uses.len && cmp_key4(&uses.items[i], &uses.items[j], NULL) == 0) ++j;
        if (j - i > 2) {
            str_clear(error);
            str_appendf(error, "a face is shared by %d hexahedra, which is one more than a mesh allows", (int)(j - i));
            array_free(&uses);
            return false;
        }
        i = j;
    }
    // AND THE BOUNDARY CLOSES. Counted on *directed* edges of the faces
    // that belong to one element, each of which must appear once forward
    // and once backward -- which checks that the boundary is a closed
    // surface and that its quadrilaterals agree on which way is out, in
    // one pass. Counting undirected edges would pass a boundary with two
    // faces wound opposite ways, which is a mesh with an inside-out patch
    // in it.
    DirectedArray directed = {NULL, 0, 0};
    for (size_t i = 0; i < mesh->hexes.len; ++i) {
        for (int f = 0; f < 6; ++f) {
            const Key4 key = face_key(&mesh->hexes.items[i], f, corner);
            const size_t lo = sort_lower_bound(uses.items, uses.len, sizeof(Key4), &key, cmp_key4, NULL);
            const size_t hi = sort_upper_bound(uses.items, uses.len, sizeof(Key4), &key, cmp_key4, NULL);
            if (hi - lo != 1) continue;
            for (int k = 0; k < 4; ++k) {
                const int u = corner[k];
                const int v = corner[(k + 1) % 4];
                const Directed forward = {u, v, 1};
                const Directed backward = {v, u, -1};
                array_push(&directed, forward);
                array_push(&directed, backward);
            }
        }
    }
    sort_stable(directed.items, directed.len, sizeof(Directed), cmp_directed, NULL);
    bool ok = true;
    for (size_t i = 0; i < directed.len && ok;) {
        size_t j = i;
        int total = 0;
        while (j < directed.len && cmp_directed(&directed.items[i], &directed.items[j], NULL) == 0) {
            total += directed.items[j].delta;
            ++j;
        }
        if (total != 0) {
            str_clear(error);
            str_appendf(error,
                        "the boundary of the hexahedral mesh does not close: the edge between nodes %d and %d is "
                        "not matched by one running the other way",
                        directed.items[i].u, directed.items[i].v);
            ok = false;
        }
        i = j;
    }
    array_free(&uses);
    array_free(&directed);
    return ok;
}

// A candidate sweep: from one planar face to an opposite one.
typedef struct Candidate {
    CadEntityId source;
    CadEntityId target;
    CadVec3 direction;
    double distance;
} Candidate;

typedef struct Candidates {
    Candidate *items;
    size_t len, cap;
} Candidates;

static bool plane_of(const CadModel *model, CadEntityId face_id, CadVec3 *normal, CadVec3 *point) {
    const CadFace *face = cad_model_face(model, face_id);
    if (face == NULL) return false;
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    if (surface == NULL || surface->kind != CAD_SURFACE_PLANE) return false;
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    const double u = (u_lo + u_hi) * 0.5;
    const double v = (v_lo + v_hi) * 0.5;
    *point = cad_surface_point(surface, u, v);
    *normal = cad_model_face_normal(model, face_id, u, v);
    return cad_v3_length_squared(*normal) > 0.0;
}

// A side face must contain the sweep direction: its normal is
// perpendicular to it everywhere it is sampled. A cylinder whose axis
// is along the sweep passes this as readily as a plane, which is
// right -- a rounded profile, or a hole through the profile, sweeps
// perfectly well.
static bool sides_are_parallel(const CadModel *model, const CadEntityIds *faces, const Candidate *candidate,
                               double angular) {
    for (size_t f = 0; f < faces->len; ++f) {
        const CadEntityId face_id = faces->items[f];
        if (face_id == candidate->source || face_id == candidate->target) continue;
        const CadFace *face = cad_model_face(model, face_id);
        const CadSurface *surface = face != NULL ? cad_model_surface_at(model, face->surface) : NULL;
        if (surface == NULL) continue;
        double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
        cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
        for (int i = 0; i <= 3; ++i) {
            for (int j = 0; j <= 3; ++j) {
                const double u = u_lo + (u_hi - u_lo) * i / 3.0;
                const double v = v_lo + (v_hi - v_lo) * j / 3.0;
                const CadVec3 normal = cad_model_face_normal(model, face_id, u, v);
                if (!(cad_v3_length_squared(normal) > 0.0)) continue;
                if (fabs(cad_v3_dot(cad_v3_normalized(normal), candidate->direction)) < sin(angular)) continue;
                return false;
            }
        }
    }
    return true;
}

// The CAD edges a profile node lies on (see fem_mesh_sweep).
typedef struct EdgeLists {
    CadEntityIds *items;
    size_t len, cap;
} EdgeLists;

static void edge_lists_free(EdgeLists *l) {
    for (size_t i = 0; i < l->len; ++i) array_free(&l->items[i]);
    array_free(l);
}

static CadEntityId shared_edge(const EdgeLists *on_edges, int u, int v) {
    const CadEntityIds *a = &on_edges->items[u];
    const CadEntityIds *b = &on_edges->items[v];
    for (size_t i = 0; i < a->len; ++i) {
        for (size_t j = 0; j < b->len; ++j) {
            if (a->items[i] == b->items[j]) return a->items[i];
        }
    }
    return CAD_NO_ENTITY;
}

static CadEntityId side_face_of(const CadModel *model, CadEntityId edge, CadEntityId source, CadEntityId target,
                                CadEntityIds *scratch) {
    if (edge == CAD_NO_ENTITY) return CAD_NO_ENTITY;
    cad_model_faces_of_edge(model, edge, scratch);
    for (size_t i = 0; i < scratch->len; ++i) {
        if (scratch->items[i] != source && scratch->items[i] != target) return scratch->items[i];
    }
    return CAD_NO_ENTITY;
}

typedef struct Tri {
    int k[3];
} Tri;

typedef struct Tris {
    Tri *items;
    size_t len, cap;
} Tris;

typedef struct Quad {
    int k[4];
} Quad;

typedef struct Quads {
    Quad *items;
    size_t len, cap;
} Quads;

// One quadrilateral edge use: the sorted pair it is counted under, and the
// direction its own quadrilateral runs it.
typedef struct EdgeUse {
    int lo, hi;
    int u, v;
} EdgeUse;

typedef struct EdgeUses {
    EdgeUse *items;
    size_t len, cap;
} EdgeUses;

static int cmp_edge_use(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const EdgeUse *a = x, *b = y;
    if (a->lo != b->lo) return a->lo < b->lo ? -1 : 1;
    if (a->hi != b->hi) return a->hi < b->hi ? -1 : 1;
    return 0;
}

// The midpoint node already made for an edge of the profile.
typedef struct Middle {
    int other;
    int node;
} Middle;

typedef struct Middles {
    Middle *items;
    size_t len, cap;
} Middles;

typedef struct MiddleTable {
    Middles *items;
    size_t len, cap;
} MiddleTable;

bool fem_mesh_sweep(const CadModel *model, CadEntityId body_id, const FemSweepMeshOptions *options,
                    FemVolumeMesh *out, FemMeshReport *report) {
    fem_volume_mesh_free(out);
    fem_mesh_report_free(report);
    const CadBody *body = cad_model_body(model, body_id);
    if (body == NULL || body->shells.len == 0) {
        str_set(&report->error, sv_from_cstr("there is no such body to sweep"));
        return false;
    }

    bool ok = false;
    CadEntityIds faces = {NULL, 0, 0};
    Candidates candidates = {NULL, 0, 0};
    FemSizingField sizing;
    fem_sizing_field_init(&sizing);
    FemSurfaceMesh surface;
    memset(&surface, 0, sizeof surface);
    FemMeshReport surface_report;
    fem_mesh_report_init(&surface_report);
    Ints renumbered = {NULL, 0, 0};
    CadVec3s profile = {NULL, 0, 0};
    FemProvenances profile_from = {NULL, 0, 0};
    Tris triangles = {NULL, 0, 0};
    EdgeLists on_edges = {NULL, 0, 0};
    MiddleTable edge_middle = {NULL, 0, 0};
    Quads quads = {NULL, 0, 0};
    EdgeUses uses = {NULL, 0, 0};
    EdgeUses profile_rim = {NULL, 0, 0};
    Ints *neighbours = NULL;
    bool *pinned = NULL;
    size_t neighbour_count = 0;
    CadEntityIds scratch = {NULL, 0, 0};

    for (size_t s = 0; s < body->shells.len; ++s) {
        const CadShell *shell = cad_model_shell(model, body->shells.items[s]);
        if (shell == NULL) continue;
        for (size_t f = 0; f < shell->faces.len; ++f) array_push(&faces, shell->faces.items[f]);
    }
    if (faces.len < 3) {
        str_set(&report->error, sv_from_cstr("a body with fewer than three faces is not a swept solid"));
        goto done;
    }

    // --- Is it prismatic, and which way does it go? ------------------------
    //
    // A pair of planar faces whose outward normals are exactly opposite,
    // with every other face parallel to the line between them. That is
    // the definition, and it is checked rather than assumed: the whole
    // value of a structured mesher is that its structure is guaranteed,
    // and a body that is nearly prismatic would give a mesh that is
    // nearly right, which is no use at all.
    const double angular = options->surface.tolerance.angular;

    // EVERY CANDIDATE PAIR IS TRIED, NOT THE FIRST ONE THAT LOOKS RIGHT.
    // A drilled block has three pairs of parallel faces and only one of
    // them is the sweep: take the block's sides and the hole is not
    // parallel to them, so the body reads as unsweepable when it sweeps
    // perfectly well the other way up. Committing to the first pair
    // found turned a good body into an error message.
    for (size_t i = 0; i < faces.len; ++i) {
        CadVec3 normal_i = {0, 0, 0}, point_i = {0, 0, 0};
        if (!plane_of(model, faces.items[i], &normal_i, &point_i)) continue;
        for (size_t j = 0; j < faces.len; ++j) {
            if (i == j) continue;
            CadVec3 normal_j = {0, 0, 0}, point_j = {0, 0, 0};
            if (!plane_of(model, faces.items[j], &normal_j, &point_j)) continue;
            const CadVec3 a = cad_v3_normalized(normal_i);
            const CadVec3 b = cad_v3_normalized(normal_j);
            if (cad_v3_dot(a, b) > -cos(angular)) continue;
            // The sweep goes from face i towards face j, which is the
            // way face i's *inward* normal points.
            const CadVec3 along = cad_v3_scale(a, -1.0);
            const double gap = cad_v3_dot(cad_v3_sub(point_j, point_i), along);
            if (!(gap > options->surface.tolerance.linear)) continue;
            const Candidate c = {faces.items[i], faces.items[j], along, gap};
            array_push(&candidates, c);
        }
    }
    if (candidates.len == 0) {
        str_set(&report->error, sv_from_cstr("this body has no pair of parallel planar faces facing away from each "
                                             "other, so there is nothing to sweep between"));
        goto done;
    }

    CadEntityId source = CAD_NO_ENTITY;
    CadEntityId target = CAD_NO_ENTITY;
    CadVec3 direction = {0.0, 0.0, 0.0};
    double distance = 0.0;
    for (size_t c = 0; c < candidates.len; ++c) {
        if (!sides_are_parallel(model, &faces, &candidates.items[c], angular)) continue;
        source = candidates.items[c].source;
        target = candidates.items[c].target;
        direction = candidates.items[c].direction;
        distance = candidates.items[c].distance;
        break;
    }
    if (source == CAD_NO_ENTITY) {
        str_set(&report->error,
                sv_from_cstr("a side face of this body is not parallel to the sweep direction, so the body is not a "
                             "profile swept along a line and cannot be meshed with hexahedra this way"));
        goto done;
    }

    // --- The profile, meshed with triangles and then quadrangulated --------
    {
        const FemSizingOptions *sizing_options =
            options->sizing.target == 0.0 ? &options->surface.sizing : &options->sizing;
        if (!fem_sizing_field_build(&sizing, model, &body_id, 1, sizing_options, &report->error)) goto done;
    }
    if (!fem_mesh_surface(model, &body_id, 1, &options->surface, &sizing, &surface, &surface_report)) {
        str_set(&report->error, str_view(&surface_report.error));
        goto done;
    }
    for (size_t i = 0; i < surface_report.warnings.len; ++i) {
        strlist_push(&report->warnings, str_view(&surface_report.warnings.items[i]));
    }

    // Only the source face's triangles, and only the nodes they use.
    for (size_t i = 0; i < surface.nodes.len; ++i) array_push(&renumbered, -1);
    for (size_t ti = 0; ti < surface.triangles.len; ++ti) {
        const FemSurfaceTriangle *t = &surface.triangles.items[ti];
        if (t->face != source) continue;
        const int corners[3] = {t->a, t->b, t->c};
        Tri tri;
        for (int k = 0; k < 3; ++k) {
            const int node = corners[k];
            if (renumbered.items[node] < 0) {
                renumbered.items[node] = (int)profile.len;
                array_push(&profile, surface.nodes.items[node]);
                array_push(&profile_from, surface.provenance.items[node]);
            }
            tri.k[k] = renumbered.items[node];
        }
        array_push(&triangles, tri);
    }
    if (triangles.len == 0) {
        str_set(&report->error, sv_from_cstr("the source face produced no triangles to sweep"));
        goto done;
    }

    // The source face's outward normal is away from the body, so its
    // triangles are wound against the sweep direction; turning them round
    // here is what makes every hexahedron come out the right way up
    // without a per-element test.
    //
    // EACH TRIANGLE ON ITS OWN, not the whole set according to the first
    // one. The first version read the winding of triangle zero and
    // flipped all of them together, which is correct exactly as long as
    // the surface mesher hands back a consistently wound face -- and it
    // does for a rectangle and does not for a skewed or tapered one. The
    // symptom was "hexahedron 3 is flat or turned inside out" on a
    // rhombic plate and a tapered strip, both of which are as prismatic
    // as a body gets, and both of which sweep perfectly well once each
    // triangle is asked which way round it is. The test costs one cross
    // product per triangle and removes a dependence on somebody else's
    // invariant.
    for (size_t ti = 0; ti < triangles.len; ++ti) {
        int *t = triangles.items[ti].k;
        const CadVec3 a = profile.items[t[0]];
        const CadVec3 b = profile.items[t[1]];
        const CadVec3 c = profile.items[t[2]];
        if (cad_v3_dot(cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a)), direction) < 0.0) {
            const int swap = t[1];
            t[1] = t[2];
            t[2] = swap;
        }
    }

    // WHICH CAD EDGES A PROFILE NODE LIES ON. A node the surface mesher
    // put on an edge lies on that one; a node it put on a vertex lies on
    // every edge meeting there, in the order the model lists its edges.
    // Both are needed, because a profile edge running between two corners
    // of the profile has a node of each kind at its ends and neither alone
    // identifies it.
    for (size_t i = 0; i < profile.len; ++i) {
        const CadEntityIds none = {NULL, 0, 0};
        array_push(&on_edges, none);
        const FemProvenance *from = &profile_from.items[i];
        CadEntityIds *into = &on_edges.items[i];
        if (from->edge != CAD_NO_ENTITY) {
            array_push(into, from->edge);
            continue;
        }
        if (from->vertex == CAD_NO_ENTITY) continue;
        for (size_t e = 0; e < model->edges.len; ++e) {
            const CadEdge *edge = &model->edges.items[e];
            if (edge->start_vertex == from->vertex ||
                (edge->end_vertex != edge->start_vertex && edge->end_vertex == from->vertex)) {
                array_push(into, edge->id);
            }
        }
    }

    // Each triangle into three quadrilaterals: corner, the midpoint of
    // one of its edges, the centroid, the midpoint of the other.
    {
        const size_t corners = profile.len;
        for (size_t i = 0; i < corners; ++i) {
            const Middles none = {NULL, 0, 0};
            array_push(&edge_middle, none);
        }
        for (size_t ti = 0; ti < triangles.len; ++ti) {
            const int *t = triangles.items[ti].k;
            int middle[3];
            for (int k = 0; k < 3; ++k) {
                const int u = t[k];
                const int v = t[(k + 1) % 3];
                const int lo = u < v ? u : v;
                const int hi = u < v ? v : u;
                Middles *row = &edge_middle.items[lo];
                int found = -1;
                for (size_t m = 0; m < row->len; ++m) {
                    if (row->items[m].other == hi) found = row->items[m].node;
                }
                if (found >= 0) {
                    middle[k] = found;
                    continue;
                }
                middle[k] = (int)profile.len;
                array_push(&profile, cad_v3_scale(cad_v3_add(profile.items[u], profile.items[v]), 0.5));
                // A midpoint of two nodes of the same CAD edge is on that
                // edge; anything else is inside the face. Kept so that the
                // swept side faces can still be named.
                FemProvenance where = FEM_PROVENANCE_INIT;
                where.edge = shared_edge(&on_edges, u, v);
                array_push(&profile_from, where);
                CadEntityIds list = {NULL, 0, 0};
                if (where.edge != CAD_NO_ENTITY) array_push(&list, where.edge);
                array_push(&on_edges, list);
                const Middle made = {hi, middle[k]};
                array_push(row, made);
            }
            const int centre = (int)profile.len;
            array_push(&profile,
                       cad_v3_scale(cad_v3_add(cad_v3_add(profile.items[t[0]], profile.items[t[1]]), profile.items[t[2]]),
                                    1.0 / 3.0));
            const FemProvenance nowhere = FEM_PROVENANCE_INIT;
            array_push(&profile_from, nowhere);
            const CadEntityIds none = {NULL, 0, 0};
            array_push(&on_edges, none);
            for (int k = 0; k < 3; ++k) {
                const Quad q = {{t[k], middle[k], centre, middle[(k + 2) % 3]}};
                array_push(&quads, q);
            }
        }
    }

    // The profile's own boundary: the quadrilateral edges used once.
    // These are what sweep into the side faces, and knowing them is what
    // makes the boundary something built rather than something found.
    //
    // KEPT IN THE DIRECTION ITS OWN QUADRILATERAL RUNS IT, which is the
    // whole of a bug that took a benchmark to find. They used to be
    // stored as the *sorted* pair, because that is the key the
    // used-once count is kept under -- and a sorted pair has lost the
    // one thing the side quadrilateral needs, which is which way round
    // to be wound. The side faces then came out with their normals
    // pointing in or out according to how the nodes happened to be
    // numbered, and nothing noticed: fem_check_hexes verifies that the
    // boundary closes, but it does that from the hexahedra, not from
    // these quadrilaterals.
    //
    // What did notice was NAFEMS LE7. A pressure is applied along the
    // *inward* normal of the facet it acts on, so a facet wound the
    // wrong way pressurises the cylinder from the outside: the bore
    // moved inward under internal pressure, the hoop stress came out at
    // a third of Lame's and with the wrong sign at the outside, and the
    // model was otherwise perfectly well behaved. The profile
    // quadrilaterals are wound so their normal is along the sweep, so
    // the rim taken in their order runs anticlockwise seen from the far
    // end, and {below u, below v, above v, above u} then faces out.

    // --- Smooth the profile, once, before it is copied everywhere ----------
    //
    // Every layer inherits the profile, so a pass here is worth as many
    // passes as there are layers afterwards. Boundary nodes are pinned:
    // the profile's boundary is the body's, and moving it would move the
    // side faces off the model.
    {
        for (size_t qi = 0; qi < quads.len; ++qi) {
            const int *q = quads.items[qi].k;
            for (int k = 0; k < 4; ++k) {
                const int u = q[k];
                const int v = q[(k + 1) % 4];
                const EdgeUse e = {u < v ? u : v, u < v ? v : u, u, v};
                array_push(&uses, e);
            }
        }
        // Grouped by the sorted pair in ascending order, as a std::map
        // iterates; within a group the last use is the direction kept.
        sort_stable(uses.items, uses.len, sizeof(EdgeUse), cmp_edge_use, NULL);
        neighbour_count = profile.len;
        pinned = calloc(neighbour_count + 1, sizeof *pinned);
        neighbours = calloc(neighbour_count + 1, sizeof *neighbours);
        for (size_t i = 0; i < uses.len;) {
            size_t j = i + 1;
            while (j < uses.len && cmp_edge_use(&uses.items[i], &uses.items[j], NULL) == 0) ++j;
            if (j - i == 1) array_push(&profile_rim, uses.items[j - 1]);
            i = j;
        }
        for (size_t i = 0; i < uses.len;) {
            size_t j = i + 1;
            while (j < uses.len && cmp_edge_use(&uses.items[i], &uses.items[j], NULL) == 0) ++j;
            const int u = uses.items[i].lo;
            const int v = uses.items[i].hi;
            if (j - i == 1) {
                pinned[u] = true;
                pinned[v] = true;
            }
            array_push(&neighbours[u], v);
            array_push(&neighbours[v], u);
            i = j;
        }
        for (int pass = 0; pass < imax(0, options->smoothing_passes); ++pass) {
            for (size_t i = 0; i < profile.len; ++i) {
                if (pinned[i] || neighbours[i].len == 0) continue;
                CadVec3 sum = {0.0, 0.0, 0.0};
                for (size_t n = 0; n < neighbours[i].len; ++n) sum = cad_v3_add(sum, profile.items[neighbours[i].items[n]]);
                const CadVec3 target_at = cad_v3_scale(sum, 1.0 / (double)neighbours[i].len);
                const CadVec3 was = profile.items[i];
                profile.items[i] = cad_v3_add(was, cad_v3_scale(cad_v3_sub(target_at, was), 0.5));
                // Only if every quadrilateral it belongs to stays convex
                // and the right way round, tested by the same corner
                // cross products the hexahedra will be judged by.
                bool convex = true;
                for (size_t qi = 0; qi < quads.len; ++qi) {
                    const int *q = quads.items[qi].k;
                    if (q[0] != (int)i && q[1] != (int)i && q[2] != (int)i && q[3] != (int)i) continue;
                    for (int k = 0; k < 4 && convex; ++k) {
                        const CadVec3 at = profile.items[q[k]];
                        const CadVec3 e0 = cad_v3_sub(profile.items[q[(k + 1) % 4]], at);
                        const CadVec3 e1 = cad_v3_sub(profile.items[q[(k + 3) % 4]], at);
                        if (cad_v3_dot(cad_v3_cross(e0, e1), direction) >= 0.0) convex = false;
                    }
                    if (!convex) break;
                }
                if (!convex) profile.items[i] = was;
            }
        }
    }

    // --- Sweep -------------------------------------------------------------
    int layers = options->layers;
    if (layers <= 0) {
        double wanted = 0.0;
        for (size_t i = 0; i < profile.len; ++i) wanted += fem_sizing_field_at(&sizing, profile.items[i]);
        wanted /= (double)profile.len;
        layers = imax(1, (int)lround(distance / dmax(wanted, 1e-12)));
    }
    const int per_layer = (int)profile.len;
    array_reserve(&out->nodes, (size_t)per_layer * (size_t)(layers + 1));
    for (int layer = 0; layer <= layers; ++layer) {
        const double along = distance * layer / layers;
        for (size_t i = 0; i < profile.len; ++i) {
            array_push(&out->nodes, cad_v3_add(profile.items[i], cad_v3_scale(direction, along)));
            FemProvenance where = profile_from.items[i];
            if (layer == 0) {
                where.face = source;
            } else if (layer == layers) {
                where.face = target;
            } else if (where.edge != CAD_NO_ENTITY) {
                // A node that was on a CAD edge of the profile sweeps up
                // a side face; the faces meeting that edge are the ones
                // it is now on.
                cad_model_faces_of_edge(model, where.edge, &scratch);
                for (size_t s = 0; s < scratch.len; ++s) {
                    if (scratch.items[s] != source && scratch.items[s] != target) {
                        where.face = scratch.items[s];
                        break;
                    }
                }
                where.edge = CAD_NO_ENTITY;
            } else {
                const FemProvenance nowhere = FEM_PROVENANCE_INIT;
                where = nowhere;
            }
            array_push(&out->provenance, where);
        }
    }
    for (int layer = 0; layer < layers; ++layer) {
        const int below = layer * per_layer;
        const int above = (layer + 1) * per_layer;
        for (size_t qi = 0; qi < quads.len; ++qi) {
            const int *q = quads.items[qi].k;
            FemHexahedron hex;
            for (int k = 0; k < 4; ++k) {
                hex.n[k] = below + q[k];
                hex.n[k + 4] = above + q[k];
            }
            array_push(&out->hexes, hex);
        }
    }

    // --- The boundary, built rather than found -----------------------------
    //
    // A swept mesh's boundary is known before it is made: the profile at
    // the bottom, the profile at the top, and the profile's own rim
    // carried up each layer. The tetrahedral mesher has to find its
    // boundary by looking for faces used once, because it does not know
    // in advance which elements it will keep; here that would be work
    // done twice and, worse, would leave each quadrilateral to guess
    // which CAD face it came from. Built this way every one of them
    // knows, which is what Part H.2 needs to put a pressure on a face.
    {
        const int top = layers * per_layer;
        for (size_t qi = 0; qi < quads.len; ++qi) {
            const int *q = quads.items[qi].k;
            // The bottom faces away from the sweep and the top towards it,
            // so the bottom is the profile reversed.
            const FemSurfaceQuad bottom = {q[3], q[2], q[1], q[0], source};
            const FemSurfaceQuad upper = {top + q[0], top + q[1], top + q[2], top + q[3], target};
            array_push(&out->boundary_quads, bottom);
            array_push(&out->boundary_quads, upper);
        }
        int unnamed_sides = 0;
        for (size_t r = 0; r < profile_rim.len; ++r) {
            const EdgeUse *rim = &profile_rim.items[r];
            const CadEntityId side =
                side_face_of(model, shared_edge(&on_edges, rim->u, rim->v), source, target, &scratch);
            if (side == CAD_NO_ENTITY) ++unnamed_sides;
            for (int layer = 0; layer < layers; ++layer) {
                const int below = layer * per_layer;
                const int above = (layer + 1) * per_layer;
                const FemSurfaceQuad quad = {below + rim->u, below + rim->v, above + rim->v, above + rim->u, side};
                array_push(&out->boundary_quads, quad);
            }
        }
        if (unnamed_sides > 0) {
            Str warning = STR_INIT;
            str_appendf(&warning,
                        "%d edges of the profile could not be traced back to a side face, so the quadrilaterals "
                        "swept from them are not named and nothing can be attached to them by face",
                        unnamed_sides);
            strlist_push(&report->warnings, str_view(&warning));
            str_free(&warning);
        }
    }

    report->nodes = (int)out->nodes.len;
    report->tetrahedra = 0;
    report->triangles = (int)out->boundary_quads.len;
    {
        const FemMeshQuality quality = fem_measure_quality(out);
        report->min_scaled_jacobian = quality.min_scaled_jacobian;
        report->worst_aspect = quality.worst_aspect;
        report->min_dihedral = quality.min_dihedral;
        report->max_dihedral = quality.max_dihedral;
    }
    {
        Str error = STR_INIT;
        if (!fem_check_mesh(out, &error)) {
            str_set(&report->error, str_view(&error));
            str_free(&error);
            goto done;
        }
        str_free(&error);
    }
    report->ok = true;
    ok = true;

done:
    array_free(&faces);
    array_free(&candidates);
    fem_sizing_field_free(&sizing);
    fem_surface_mesh_free(&surface);
    fem_mesh_report_free(&surface_report);
    array_free(&renumbered);
    array_free(&profile);
    array_free(&profile_from);
    array_free(&triangles);
    edge_lists_free(&on_edges);
    for (size_t i = 0; i < edge_middle.len; ++i) array_free(&edge_middle.items[i]);
    array_free(&edge_middle);
    array_free(&quads);
    array_free(&uses);
    array_free(&profile_rim);
    if (neighbours) {
        for (size_t i = 0; i < neighbour_count; ++i) array_free(&neighbours[i]);
    }
    free(neighbours);
    free(pinned);
    array_free(&scratch);
    return ok;
}
