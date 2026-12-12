// Curved second-order elements (plans/CAD_FEM_PLAN.md Part G.5).
//
// A first-order tetrahedron has flat faces, so a mesh of them
// approximates a curved boundary by chords and the error in the boundary
// is the error in the answer, however fine the elements. A second-order
// one carries a node at the middle of each edge and its faces are
// quadratic surfaces, which can follow a curve -- but only if the
// mid-node is put where the curve is rather than halfway between its
// ends, and only the exact geometry knows where that is.
//
// THIS IS THE CONCRETE PAYOFF of the whole B-rep half of this plan. A
// pipeline that meshes a tessellation cannot do this at all: by the time
// it sees the model the curve is already chords, and the middle of a
// chord is exactly where the mid-node should not go.
//
// AND THE VALIDITY CHECK IS WHAT MAKES IT USABLE RATHER THAN MERELY
// CLEVER. Pulling a mid-node onto a tight fillet can turn its element
// inside out -- the quadratic map's Jacobian goes negative somewhere
// inside an element whose corners are all in the right places -- and an
// inverted element is worse than a straight one, because a straight one
// is merely inaccurate while an inverted one makes the assembled system
// wrong. Where that happens the node is walked back towards the straight
// position until every element holding it is valid again, and how often
// that was needed is reported rather than hidden.

#include "fem_mesh.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"

// THE TEN-NODE ORDERING, ONCE, EXPLICITLY. Corners first, then the
// mid-edge nodes in the order used by Abaqus's C3D10 and by VTK's
// quadratic tetrahedron, which is the one every mesh format and every
// element library this will meet expects:
//
//   0..3  the corners a, b, c, d
//   4     the middle of edge 0-1      7     the middle of edge 0-3
//   5     the middle of edge 1-2      8     the middle of edge 1-3
//   6     the middle of edge 0-2      9     the middle of edge 2-3
//
// Getting this wrong produces a mesh that looks right, measures right and
// solves to nonsense, so it is written down rather than remembered.
static const int kEdgeEnds[6][2] = {{0, 1}, {1, 2}, {0, 2}, {0, 3}, {1, 3}, {2, 3}};
static const int kEdgeSlot[6] = {4, 5, 6, 7, 8, 9};

// The quadratic tetrahedron's shape functions in barycentric form, and
// their derivatives with respect to the three reference coordinates.
// L0 = 1-r-s-t, L1 = r, L2 = s, L3 = t; a corner's function is
// L(2L-1) and a mid-edge node's is 4 L_i L_j.
static void shape_derivatives(double r, double s, double t, double d[10][3]) {
    const double barycentric[4] = {1.0 - r - s - t, r, s, t};
    // Derivatives of the barycentric coordinates themselves.
    const double dL[4][3] = {{-1.0, -1.0, -1.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    for (int corner = 0; corner < 4; ++corner) {
        for (int axis = 0; axis < 3; ++axis) {
            d[corner][axis] = (4.0 * barycentric[corner] - 1.0) * dL[corner][axis];
        }
    }
    for (int edge = 0; edge < 6; ++edge) {
        const int i = kEdgeEnds[edge][0];
        const int j = kEdgeEnds[edge][1];
        for (int axis = 0; axis < 3; ++axis) {
            d[kEdgeSlot[edge]][axis] = 4.0 * (dL[i][axis] * barycentric[j] + barycentric[i] * dL[j][axis]);
        }
    }
}

static double jacobian_at(const CadVec3 *nodes, const FemTet10 *element, double r, double s, double t) {
    double d[10][3];
    shape_derivatives(r, s, t, d);
    CadVec3 column[3] = {{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};
    for (int i = 0; i < 10; ++i) {
        const CadVec3 p = nodes[element->n[i]];
        for (int axis = 0; axis < 3; ++axis) column[axis] = cad_v3_add(column[axis], cad_v3_scale(p, d[i][axis]));
    }
    return cad_v3_dot(cad_v3_cross(column[0], column[1]), column[2]);
}

// Positive everywhere it is asked. THE CORNERS ARE NOT ENOUGH: a
// quadratic map can fold in the middle of an element whose corners are
// all fine, which is exactly what an over-pulled mid-node does. So the
// corners, the centroid and the six mid-edge points are all checked --
// the standard sample set, and the mid-edge points are where the fold
// shows first.
static bool element_is_valid(const CadVec3 *nodes, const FemTet10 *element) {
    static const double samples[11][3] = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0},
                                          {0.25, 0.25, 0.25}, {0.5, 0.0, 0.0}, {0.5, 0.5, 0.0}, {0.0, 0.5, 0.0},
                                          {0.0, 0.0, 0.5}, {0.5, 0.0, 0.5}, {0.0, 0.5, 0.5}};
    for (int k = 0; k < 11; ++k) {
        if (!(jacobian_at(nodes, element, samples[k][0], samples[k][1], samples[k][2]) > 0.0)) return false;
    }
    return true;
}

// An unordered pair of nodes, as one map key.
static uint64_t edge_key(int a, int b) {
    const int lo = a < b ? a : b;
    const int hi = a < b ? b : a;
    return ((uint64_t)(uint32_t)lo << 32) | (uint64_t)(uint32_t)hi;
}

// Where a node sits on the model: the CAD edges it lies on and the CAD
// faces it lies on. A node recorded against an edge lies on both faces
// that meet there, and one recorded against a vertex lies on every edge
// and face around it -- which is what makes a mid-node at a corner come
// out right instead of being left straight.
typedef struct OnModel {
    CadEntityIds edges;
    CadEntityIds faces;
} OnModel;

static bool contains_id(const CadEntityIds *ids, CadEntityId id) {
    for (size_t i = 0; i < ids->len; ++i) {
        if (ids->items[i] == id) return true;
    }
    return false;
}

// The ids of `a` that are also in `b`, in `a`'s order (replaces `out`).
static void shared_ids(const CadEntityIds *a, const CadEntityIds *b, CadEntityIds *out) {
    array_clear(out);
    for (size_t i = 0; i < a->len; ++i) {
        if (contains_id(b, a->items[i])) array_push(out, a->items[i]);
    }
}

// Every mesh edge gets one mid-node, made once and shared.
typedef struct MidNode {
    int index;
    CadVec3 straight;
    CadVec3 curved;
    bool moved;     // the geometry had something to say about it
    double pulled;  // how far along the way from straight to curved
} MidNode;

typedef struct MidNodes {
    MidNode *items;
    size_t len, cap;
} MidNodes;

// The parameter of a node along one of the CAD edges it lies on.
static bool parameter_on(const CadModel *model, const FemVolumeMesh *mesh, int node, CadEntityId edge_id,
                         double *out) {
    const FemProvenance *from = &mesh->provenance.items[node];
    const CadEdge *edge = cad_model_edge(model, edge_id);
    if (edge == NULL) return false;
    if (from->edge == edge_id) {
        *out = from->u;
        return true;
    }
    if (from->vertex == CAD_NO_ENTITY) return false;
    // A closed edge starts and ends at the same vertex, so the
    // parameter there is genuinely ambiguous and is left alone rather
    // than guessed at.
    if (edge->start_vertex == edge->end_vertex) return false;
    if (from->vertex == edge->start_vertex) {
        *out = edge->t_start;
        return true;
    }
    if (from->vertex == edge->end_vertex) {
        *out = edge->t_end;
        return true;
    }
    return false;
}

typedef struct SecondOrder {
    const CadModel *model;
    FemVolumeMesh *mesh;
    FemMeshReport *report;
    const OnModel *where;
    IntMap boundary_edges;  // edge key -> (unused)
    IntMap middles;         // edge key -> index into `mids`
    MidNodes mids;
    CadEntityIds shared;
} SecondOrder;

static int add_mid_node(SecondOrder *so, uint64_t key, MidNode *made) {
    made->index = (int)so->mesh->nodes.len;
    array_push(&so->mesh->nodes, made->curved);
    const FemProvenance none = FEM_PROVENANCE_INIT;
    array_push(&so->mesh->provenance, none);
    ++so->report->mid_nodes;
    array_push(&so->mids, *made);
    *(int *)intmap_put(&so->middles, key, NULL) = (int)so->mids.len - 1;
    return made->index;
}

static int mid_node_for(SecondOrder *so, int a, int b) {
    const uint64_t key = edge_key(a, b);
    const int *found = intmap_get(&so->middles, key);
    if (found != NULL) return so->mids.items[*found].index;
    const CadVec3 pa = so->mesh->nodes.items[a];
    const CadVec3 pb = so->mesh->nodes.items[b];
    MidNode made;
    made.index = 0;
    made.straight = cad_v3_scale(cad_v3_add(pa, pb), 0.5);
    made.curved = made.straight;
    made.moved = false;
    made.pulled = 1.0;
    // THE GUARD ON EVERY PROJECTION. A mid-node belongs near the
    // middle of its own edge; anything further is the projection
    // having found some other part of the surface -- the far side of
    // a cylinder across its seam, or the wrong one of two arcs
    // between the same pair of vertices. Half the edge's length is
    // far more than any real sagitta and far less than any such
    // mistake.
    const double reach = cad_v3_length(cad_v3_sub(pb, pa)) * 0.5;
    // "Moved" has to mean moved. Projecting the middle of an edge of
    // a planar face onto that plane returns it where it already was,
    // give or take the last bit of the mantissa, and counting those
    // as curved would report a box as having 312 curved nodes and
    // hide whether a sphere had any.
    const double meaningful = reach * 2e-9;
    if (!intmap_has(&so->boundary_edges, key)) return add_mid_node(so, key, &made);

    // On a CAD edge: the parametric middle, which needs no search and
    // cannot land on the wrong branch of anything.
    shared_ids(&so->where[a].edges, &so->where[b].edges, &so->shared);
    for (size_t i = 0; i < so->shared.len; ++i) {
        const CadEntityId edge = so->shared.items[i];
        double ta = 0.0;
        double tb = 0.0;
        if (!parameter_on(so->model, so->mesh, a, edge, &ta) || !parameter_on(so->model, so->mesh, b, edge, &tb)) {
            continue;
        }
        if (ta == tb) continue;
        const CadVec3 at = cad_model_edge_point(so->model, edge, (ta + tb) * 0.5);
        const double moved_by = cad_v3_length(cad_v3_sub(at, made.straight));
        if (moved_by > reach) continue;
        if (moved_by <= meaningful) break;
        made.curved = at;
        made.moved = true;
        break;
    }
    // On a CAD face, if it was not on an edge: the closest point of
    // the surface, seeded from the straight middle.
    if (!made.moved) {
        shared_ids(&so->where[a].faces, &so->where[b].faces, &so->shared);
        const CadTolerance tolerance = CAD_TOLERANCE_INIT;
        for (size_t i = 0; i < so->shared.len; ++i) {
            const CadFace *face = cad_model_face(so->model, so->shared.items[i]);
            if (face == NULL) continue;
            const CadSurface *surface = cad_model_surface_at(so->model, face->surface);
            if (surface == NULL) continue;
            double u = 0.0;
            double v = 0.0;
            CadVec3 at = {0.0, 0.0, 0.0};
            if (!cad_surface_closest_point(surface, made.straight, &u, &v, &at, &tolerance, 24)) continue;
            const double moved_by = cad_v3_length(cad_v3_sub(at, made.straight));
            if (moved_by > reach) continue;
            if (moved_by <= meaningful) break;
            made.curved = at;
            made.moved = true;
            break;
        }
    }
    const int index = add_mid_node(so, key, &made);
    if (made.moved) ++so->report->mid_nodes_curved;
    return index;
}

static void set_error(FemMeshReport *report, const char *message) {
    str_set(&report->error, sv_from_cstr(message));
}

bool fem_make_second_order(const CadModel *model, FemVolumeMesh *mesh, FemMeshReport *report) {
    if (mesh == NULL || report == NULL) return false;
    array_clear(&mesh->tets10);
    array_clear(&mesh->boundary6);
    report->mid_nodes = 0;
    report->mid_nodes_curved = 0;
    report->mid_nodes_backed_off = 0;
    if (mesh->tets.len == 0) {
        set_error(report, "the mesh has no elements to raise the order of");
        return false;
    }
    if (mesh->provenance.len != mesh->nodes.len) {
        set_error(report,
                  "the mesh's provenance does not cover its nodes, so its boundary cannot be put back on the model");
        return false;
    }

    // Which edges and faces each node lies on. A vertex's edges are the
    // model's edges that start or end there, in the model's order.
    const size_t node_count = mesh->nodes.len;
    OnModel *where = calloc(node_count + 1, sizeof *where);
    CadEntityIds faces = {NULL, 0, 0};
    for (size_t i = 0; i < node_count; ++i) {
        const FemProvenance *from = &mesh->provenance.items[i];
        if (from->face != CAD_NO_ENTITY) {
            array_push(&where[i].faces, from->face);
        } else if (from->edge != CAD_NO_ENTITY) {
            array_push(&where[i].edges, from->edge);
            cad_model_faces_of_edge(model, from->edge, &where[i].faces);
        } else if (from->vertex != CAD_NO_ENTITY) {
            for (size_t e = 0; e < model->edges.len; ++e) {
                const CadEdge *edge = &model->edges.items[e];
                if (edge->start_vertex == from->vertex ||
                    (edge->end_vertex != edge->start_vertex && edge->end_vertex == from->vertex)) {
                    array_push(&where[i].edges, edge->id);
                }
            }
            for (size_t k = 0; k < where[i].edges.len; ++k) {
                cad_model_faces_of_edge(model, where[i].edges.items[k], &faces);
                for (size_t f = 0; f < faces.len; ++f) {
                    if (!contains_id(&where[i].faces, faces.items[f])) array_push(&where[i].faces, faces.items[f]);
                }
            }
        }
    }
    array_free(&faces);

    SecondOrder so;
    so.model = model;
    so.mesh = mesh;
    so.report = report;
    so.where = where;
    intmap_init(&so.boundary_edges, 1);
    intmap_init(&so.middles, sizeof(int));
    so.mids = (MidNodes){NULL, 0, 0};
    so.shared = (CadEntityIds){NULL, 0, 0};

    // ONLY AN EDGE OF THE BOUNDARY MAY BE CURVED. Two nodes lying on the
    // same CAD face does not make the edge between them an edge of that
    // face: a chord straight through the middle of a sphere has both
    // ends on it, and pulling that chord's midpoint out to the surface
    // would turn an element inside out for no reason at all. The edges
    // that are genuinely on the surface are exactly the edges of the
    // boundary triangles, so that is what is asked.
    for (size_t i = 0; i < mesh->boundary.len; ++i) {
        const FemSurfaceTriangle *face = &mesh->boundary.items[i];
        intmap_put(&so.boundary_edges, edge_key(face->a, face->b), NULL);
        intmap_put(&so.boundary_edges, edge_key(face->b, face->c), NULL);
        intmap_put(&so.boundary_edges, edge_key(face->c, face->a), NULL);
    }

    array_reserve(&mesh->tets10, mesh->tets.len);
    for (size_t k = 0; k < mesh->tets.len; ++k) {
        const FemTetrahedron t = mesh->tets.items[k];
        const int corner[4] = {t.a, t.b, t.c, t.d};
        FemTet10 element;
        memset(&element, 0, sizeof element);
        for (int i = 0; i < 4; ++i) element.n[i] = corner[i];
        for (int edge = 0; edge < 6; ++edge) {
            element.n[kEdgeSlot[edge]] = mid_node_for(&so, corner[kEdgeEnds[edge][0]], corner[kEdgeEnds[edge][1]]);
        }
        array_push(&mesh->tets10, element);
    }

    // --- Back off until every element is valid -----------------------------
    //
    // A mid-node is shared, so pulling one back can fix one element and
    // is not allowed to have broken another; the only honest way to do it
    // is to keep sweeping until nothing is invalid. Halving converges in
    // a handful of sweeps and ends at the straight position, which is
    // always valid because the first-order mesh it came from was checked.
    //
    // Mid-nodes are appended to the mesh in the order they are made, so
    // a node's MidNode is found by its index: node - first mid index.
    IntMap mid_of_node;  // node -> index into mids
    intmap_init(&mid_of_node, sizeof(int));
    for (size_t m = 0; m < so.mids.len; ++m) {
        *(int *)intmap_put(&mid_of_node, (uint64_t)(uint32_t)so.mids.items[m].index, NULL) = (int)m;
    }
    // The nodes pulled back at least once; only their count and the set
    // matter, not the order (HEAD's std::set).
    IntMap pulled_back;
    intmap_init(&pulled_back, 1);
    for (int sweep = 0; sweep < 24; ++sweep) {
        bool any = false;
        for (size_t k = 0; k < mesh->tets10.len; ++k) {
            const FemTet10 *element = &mesh->tets10.items[k];
            if (element_is_valid(mesh->nodes.items, element)) continue;
            any = true;
            for (int slot = 4; slot < 10; ++slot) {
                const int node = element->n[slot];
                const int *found = intmap_get(&mid_of_node, (uint64_t)(uint32_t)node);
                if (found == NULL) continue;
                MidNode *mid = &so.mids.items[*found];
                if (mid->pulled <= 0.0) continue;
                mid->pulled = mid->pulled > 0.03 ? mid->pulled * 0.5 : 0.0;
                mesh->nodes.items[node] =
                    cad_v3_add(mid->straight, cad_v3_scale(cad_v3_sub(mid->curved, mid->straight), mid->pulled));
                intmap_put(&pulled_back, (uint64_t)(uint32_t)node, NULL);
            }
        }
        if (!any) break;
    }
    report->mid_nodes_backed_off = (int)intmap_len(&pulled_back);
    for (size_t i = 0; i < intmap_len(&pulled_back); ++i) {
        const int node = (int)(uint32_t)intmap_key_at(&pulled_back, i);
        const MidNode *mid = &so.mids.items[*(const int *)intmap_get(&mid_of_node, (uint64_t)(uint32_t)node)];
        if (mid->pulled <= 0.0 && mid->moved) --report->mid_nodes_curved;
    }
    intmap_free(&pulled_back);
    intmap_free(&mid_of_node);

    bool ok = true;
    for (size_t k = 0; k < mesh->tets10.len && ok; ++k) {
        if (element_is_valid(mesh->nodes.items, &mesh->tets10.items[k])) continue;
        set_error(report,
                  "an element could not be made valid even with its mid-side nodes put back where the straight "
                  "mesh had them, which means the first-order mesh it came from was already inverted");
        ok = false;
    }

    // The boundary as six-node triangles, so that a pressure or a contact
    // on a curved face is applied to the curve and not to its chords.
    if (ok) array_reserve(&mesh->boundary6, mesh->boundary.len);
    for (size_t i = 0; i < mesh->boundary.len && ok; ++i) {
        const FemSurfaceTriangle *face = &mesh->boundary.items[i];
        FemTri6 six;
        six.n[0] = face->a;
        six.n[1] = face->b;
        six.n[2] = face->c;
        const uint64_t keys[3] = {edge_key(face->a, face->b), edge_key(face->b, face->c), edge_key(face->c, face->a)};
        for (int k = 0; k < 3; ++k) {
            const int *found = intmap_get(&so.middles, keys[k]);
            six.n[3 + k] = found == NULL ? -1 : so.mids.items[*found].index;
        }
        if (six.n[3] < 0 || six.n[4] < 0 || six.n[5] < 0) {
            set_error(report, "a boundary triangle is not a face of any element, so it has no mid-side nodes");
            ok = false;
            break;
        }
        array_push(&mesh->boundary6, six);
    }

    if (ok) report->nodes = (int)mesh->nodes.len;
    for (size_t i = 0; i < node_count; ++i) {
        array_free(&where[i].edges);
        array_free(&where[i].faces);
    }
    free(where);
    intmap_free(&so.boundary_edges);
    intmap_free(&so.middles);
    array_free(&so.mids);
    array_free(&so.shared);
    return ok;
}

bool fem_check_curvature(const FemVolumeMesh *mesh, Str *error) {
    for (size_t i = 0; i < mesh->tets10.len; ++i) {
        for (int k = 0; k < 10; ++k) {
            const int node = mesh->tets10.items[i].n[k];
            if (node >= 0 && node < (int)mesh->nodes.len) continue;
            str_clear(error);
            str_appendf(error, "second-order element %zu refers to node %d, which does not exist", i, node);
            return false;
        }
        if (element_is_valid(mesh->nodes.items, &mesh->tets10.items[i])) continue;
        str_clear(error);
        str_appendf(error,
                    "second-order element %zu is turned inside out somewhere within itself; its corners may well "
                    "be fine, which is why this is asked of the map and not of them",
                    i);
        return false;
    }
    return true;
}

double fem_curved_volume(const FemVolumeMesh *mesh) {
    // Five points, exact to cubic. The map is quadratic, so its
    // derivatives are linear and the determinant of three of them is
    // cubic -- so this rule is not an approximation of the integral, it
    // is the integral. A finer rule would return the same number and a
    // coarser one would be wrong, which is the sort of thing worth
    // knowing before trusting a volume to four decimal places.
    static const double points[5][3] = {{0.25, 0.25, 0.25},
                                        {0.5, 1.0 / 6.0, 1.0 / 6.0},
                                        {1.0 / 6.0, 0.5, 1.0 / 6.0},
                                        {1.0 / 6.0, 1.0 / 6.0, 0.5},
                                        {1.0 / 6.0, 1.0 / 6.0, 1.0 / 6.0}};
    static const double weights[5] = {-0.8 / 6.0, 0.45 / 6.0, 0.45 / 6.0, 0.45 / 6.0, 0.45 / 6.0};
    double total = 0.0;
    for (size_t k = 0; k < mesh->tets10.len; ++k) {
        for (int q = 0; q < 5; ++q) {
            total += weights[q] * jacobian_at(mesh->nodes.items, &mesh->tets10.items[k], points[q][0], points[q][1],
                                              points[q][2]);
        }
    }
    return total;
}
