#include "cad_modify.h"

#include "cad_pcurve.h"
#include "cad_validate.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"

// std::max, NaN handling included.
static double dmax(double a, double b) { return a < b ? b : a; }

static uint64_t key(CadEntityId id) { return (uint64_t)(int64_t)id; }

// HEAD's std::map<EntityId, Vec3d/EntityId>::operator[]: a missing id
// reads as a zero vector / id 0.
static CadVec3 vec_or_zero(const IntMap *m, CadEntityId id) {
    const CadVec3 *v = (const CadVec3 *)intmap_get(m, key(id));
    return v != NULL ? *v : cad_v3(0.0, 0.0, 0.0);
}
static CadEntityId id_or_zero(const IntMap *m, CadEntityId id) {
    const CadEntityId *v = (const CadEntityId *)intmap_get(m, key(id));
    return v != NULL ? *v : 0;
}

// A plane as the solver wants it: a point and a unit normal. Which way
// the normal points is the *face's* outward direction, not the surface's
// own -- a reversed face's surface normal points into the material, and
// every sign below would be backwards if that were not sorted out once,
// here.
typedef struct FacePlane {
    CadVec3 point;
    CadVec3 normal;  // outward from the body
    CadVec3 x_axis;  // the surface's own axes, kept so that the rebuilt
    CadVec3 y_axis;  // surface keeps the orientation the face records
} FacePlane;

static bool read_plane(const CadSurface *surface, CadOrientation orientation, FacePlane *out) {
    if (surface == NULL || surface->kind != CAD_SURFACE_PLANE) return false;
    const CadVec3 origin = cad_surface_point(surface, 0.0, 0.0);
    out->point = origin;
    out->x_axis = cad_v3_normalized(cad_v3_sub(cad_surface_point(surface, 1.0, 0.0), origin));
    out->y_axis = cad_v3_normalized(cad_v3_sub(cad_surface_point(surface, 0.0, 1.0), origin));
    const CadVec3 surface_normal =
        cad_v3_normalized(cad_v3_cross(surface->as.plane.x_axis, surface->as.plane.y_axis));
    out->normal = orientation == CAD_FORWARD ? surface_normal : cad_v3_scale(surface_normal, -1.0);
    return true;
}

// Every face that touches a vertex, found through the coedges that start
// or end there. A vertex of a polyhedron has three; anything else is
// either a non-manifold point or a shape whose corner is not determined
// by three planes, and both are refused rather than guessed at.
static void faces_at_vertex(const CadModel *model, CadEntityId shell, CadEntityId vertex, CadEntityIds *faces) {
    faces->len = 0;
    const CadShell *s = cad_model_shell(model, shell);
    if (s == NULL) return;
    for (size_t f = 0; f < s->faces.len; ++f) {
        const CadEntityId face_id = s->faces.items[f];
        const CadFace *face = cad_model_face(model, face_id);
        if (face == NULL) continue;
        bool touches = false;
        for (size_t l = 0; l < face->loops.len; ++l) {
            const CadLoop *loop = cad_model_loop(model, face->loops.items[l]);
            if (loop == NULL) continue;
            for (size_t c = 0; c < loop->coedges.len; ++c) {
                const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[c]);
                const CadEdge *edge = coedge != NULL ? cad_model_edge(model, coedge->edge) : NULL;
                if (edge == NULL) continue;
                if (edge->start_vertex == vertex || edge->end_vertex == vertex) touches = true;
            }
        }
        if (touches) array_push(faces, face_id);
    }
}

static void reset_output(CadModel *out, CadEntityId *out_body) {
    cad_model_free(out);
    cad_model_init(out);
    *out_body = CAD_NO_ENTITY;
}

// "<prefix>" + error, as `*error = "prefix" + *error` built it.
static void prefix_error(Str *error, const char *prefix) { str_insert(error, 0, sv_from_cstr(prefix)); }

static bool rebuild(const CadModel *model, CadEntityId body, const CadFaceSurface *replacements, size_t replacement_count,
                    const CadModifyOptions *options, CadModel *out, CadEntityId *out_body, Str *error) {
    const CadBody *source = cad_model_body(model, body);
    if (source == NULL) {
        str_set(error, SV_LIT("no such body"));
        return false;
    }
    if (source->shells.len != 1) {
        str_set(error, SV_LIT("this operation handles a body of one shell; a body with a void inside it would need "
                              "its inner shells re-solved too, which is the same routine run again and is not wired "
                              "up"));
        return false;
    }
    const CadEntityId shell_id = source->shells.items[0];
    const CadShell *shell = cad_model_shell(model, shell_id);
    if (shell == NULL) {
        str_set(error, SV_LIT("the body's shell is missing"));
        return false;
    }

    bool ok = false;
    IntMap planes;  // face -> FacePlane
    IntMap moved;   // vertex -> CadVec3
    IntMap new_vertex;
    IntMap new_edge;
    intmap_init(&planes, sizeof(FacePlane));
    intmap_init(&moved, sizeof(CadVec3));
    intmap_init(&new_vertex, sizeof(CadEntityId));
    intmap_init(&new_edge, sizeof(CadEntityId));
    CadEntityIds vertices = CAD_ENTITY_IDS_INIT;
    CadEntityIds edges = CAD_ENTITY_IDS_INIT;
    CadEntityIds at = CAD_ENTITY_IDS_INIT;
    CadEntityIds new_faces = CAD_ENTITY_IDS_INIT;
    CadEntityIds new_loops = CAD_ENTITY_IDS_INIT;
    CadEntityIds coedges = CAD_ENTITY_IDS_INIT;

    // --- The planes, old and new ---------------------------------------
    for (size_t f = 0; f < shell->faces.len; ++f) {
        const CadEntityId face_id = shell->faces.items[f];
        const CadFace *face = cad_model_face(model, face_id);
        if (face == NULL) continue;
        FacePlane plane;
        if (!read_plane(cad_model_surface_at(model, face->surface), face->orientation, &plane)) {
            str_clear(error);
            str_appendf(error,
                        "face %d is not a plane; this operation re-solves each corner as the meeting of three "
                        "planes, and a curved face needs its edges intersected instead",
                        face_id);
            goto done;
        }
        *(FacePlane *)intmap_put(&planes, key(face_id), NULL) = plane;
    }
    for (size_t i = 0; i < replacement_count; ++i) {
        const CadFaceSurface *replacement = &replacements[i];
        FacePlane *found = (FacePlane *)intmap_get(&planes, key(replacement->face));
        if (found == NULL) {
            str_clear(error);
            str_appendf(error, "a replacement names face %d, which is not in this body", replacement->face);
            goto done;
        }
        const CadFace *face = cad_model_face(model, replacement->face);
        FacePlane plane;
        if (!read_plane(replacement->surface, face->orientation, &plane)) {
            str_clear(error);
            str_appendf(error, "the replacement for face %d is not a plane", replacement->face);
            goto done;
        }
        *found = plane;
    }

    // --- The corners ----------------------------------------------------
    //
    // A corner is wherever its three faces now meet, which is one 3x3
    // solve. Three planes fail to meet in a point exactly when two of
    // them are parallel or all three share a direction, and that is a
    // real answer about the shape rather than a numerical accident, so it
    // is reported as what it is.
    cad_model_vertices_of_shell(model, shell_id, &vertices);
    for (size_t k = 0; k < vertices.len; ++k) {
        const CadEntityId vertex_id = vertices.items[k];
        faces_at_vertex(model, shell_id, vertex_id, &at);
        if (at.len != 3) {
            str_clear(error);
            str_appendf(error,
                        "vertex %d has %zu faces meeting at it; this operation needs exactly three, since that is "
                        "what fixes a corner once the faces have moved",
                        vertex_id, at.len);
            goto done;
        }
        const FacePlane *a = (const FacePlane *)intmap_get(&planes, key(at.items[0]));
        const FacePlane *b = (const FacePlane *)intmap_get(&planes, key(at.items[1]));
        const FacePlane *c = (const FacePlane *)intmap_get(&planes, key(at.items[2]));
        const CadMat3 rows = cad_mat3_from_rows(a->normal, b->normal, c->normal);
        const CadVec3 rhs =
            cad_v3(cad_v3_dot(a->normal, a->point), cad_v3_dot(b->normal, b->point), cad_v3_dot(c->normal, c->point));
        const CadTolerance tolerance = CAD_TOLERANCE_INIT;
        CadVec3 point = cad_v3(0.0, 0.0, 0.0);
        if (!cad_mat3_solve(&rows, rhs, &point, &tolerance)) {
            str_clear(error);
            str_appendf(error, "the three faces at vertex %d no longer meet at a point", vertex_id);
            goto done;
        }
        *(CadVec3 *)intmap_put(&moved, key(vertex_id), NULL) = point;
    }

    // --- Did anything turn inside out? ----------------------------------
    //
    // This is the self-intersection test, and it is exact. An edge is
    // between the same two corners it always was; if the vector from one
    // to the other has reversed, those corners have swapped over, which
    // is what it looks like locally when an offset has eaten the feature
    // they belonged to. Checking it here means the refusal can name the
    // edge instead of the caller discovering later that the volume came
    // out negative.
    cad_model_edges_of_shell(model, shell_id, &edges);
    for (size_t k = 0; k < edges.len; ++k) {
        const CadEntityId edge_id = edges.items[k];
        const CadEdge *edge = cad_model_edge(model, edge_id);
        if (edge == NULL) continue;
        if (edge->start_vertex == edge->end_vertex && edge->start_vertex != CAD_NO_ENTITY) {
            str_clear(error);
            str_appendf(error,
                        "edge %d is closed, so it has no two corners to re-solve; a body with a seam needs the "
                        "curved-face handling this operation does not have",
                        edge_id);
            goto done;
        }
        const CadVec3 before =
            cad_v3_sub(cad_model_edge_end_point(model, edge_id), cad_model_edge_start_point(model, edge_id));
        const CadVec3 after = cad_v3_sub(vec_or_zero(&moved, edge->end_vertex), vec_or_zero(&moved, edge->start_vertex));
        if (!(cad_v3_length(after) > 0.0)) {
            str_clear(error);
            str_appendf(error, "edge %d collapsed to nothing", edge_id);
            goto done;
        }
        if (cad_v3_dot(before, after) <= 0.0) {
            str_clear(error);
            str_appendf(error,
                        "edge %d turned back on itself, so the faces around it have passed through each other; "
                        "the change asked for is larger than this shape has room for",
                        edge_id);
            goto done;
        }
    }

    // --- Emit -----------------------------------------------------------
    //
    // The planes are rebuilt here rather than above because only now is
    // it known where the face's corners ended up, and a surface trimmed
    // to less than its face is the surest way to lose a p-curve.
    for (size_t k = 0; k < vertices.len; ++k) {
        const CadEntityId made = cad_model_add_vertex(out, vec_or_zero(&moved, vertices.items[k]), 1e-7);
        *(CadEntityId *)intmap_put(&new_vertex, key(vertices.items[k]), NULL) = made;
    }
    for (size_t k = 0; k < edges.len; ++k) {
        const CadEdge *edge = cad_model_edge(model, edges.items[k]);
        if (edge == NULL) continue;  // a dangling id (HEAD dereferenced null)
        const int curve = cad_model_add_curve(
            out, cad_line3_from_points(vec_or_zero(&moved, edge->start_vertex), vec_or_zero(&moved, edge->end_vertex)));
        const CadEntityId made = cad_model_add_edge(out, curve, id_or_zero(&new_vertex, edge->start_vertex),
                                                    id_or_zero(&new_vertex, edge->end_vertex), 0.0, 1.0, 1e-7);
        *(CadEntityId *)intmap_put(&new_edge, key(edges.items[k]), NULL) = made;
    }
    for (size_t f = 0; f < shell->faces.len; ++f) {
        const CadFace *face = cad_model_face(model, shell->faces.items[f]);
        if (face == NULL) continue;
        const FacePlane plane = *(const FacePlane *)intmap_get(&planes, key(shell->faces.items[f]));
        // HEAD's default Interval: [0, 0], not empty.
        CadInterval u = cad_interval(0.0, 0.0);
        CadInterval v = cad_interval(0.0, 0.0);
        for (size_t l = 0; l < face->loops.len; ++l) {
            const CadLoop *loop = cad_model_loop(model, face->loops.items[l]);
            if (loop == NULL) continue;
            for (size_t c = 0; c < loop->coedges.len; ++c) {
                const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[c]);
                const CadEdge *edge = coedge != NULL ? cad_model_edge(model, coedge->edge) : NULL;
                if (edge == NULL) continue;
                const CadEntityId ends[2] = {edge->start_vertex, edge->end_vertex};
                for (int k = 0; k < 2; ++k) {
                    const CadVec3 relative = cad_v3_sub(vec_or_zero(&moved, ends[k]), plane.point);
                    cad_interval_expand(&u, cad_v3_dot(relative, plane.x_axis));
                    cad_interval_expand(&v, cad_v3_dot(relative, plane.y_axis));
                }
            }
        }
        const double pad = dmax(1e-6, dmax(cad_interval_width(u), cad_interval_width(v)) * 1e-6);
        const int surface = cad_model_add_surface(out, cad_plane_surface_make(plane.point, plane.x_axis, plane.y_axis,
                                                                              u.lo - pad, u.hi + pad, v.lo - pad,
                                                                              v.hi + pad));
        new_loops.len = 0;
        for (size_t l = 0; l < face->loops.len; ++l) {
            const CadLoop *loop = cad_model_loop(model, face->loops.items[l]);
            if (loop == NULL) continue;
            coedges.len = 0;
            for (size_t c = 0; c < loop->coedges.len; ++c) {
                const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[c]);
                if (coedge == NULL) continue;
                array_push(&coedges,
                           cad_model_add_coedge(out, id_or_zero(&new_edge, coedge->edge), coedge->orientation, -1));
            }
            array_push(&new_loops, cad_model_add_loop(out, coedges.items, coedges.len, loop->is_outer));
        }
        array_push(&new_faces, cad_model_add_face(out, surface, face->orientation, new_loops.items, new_loops.len,
                                                  str_cstr(&face->name), face->tolerance));
    }
    {
        const CadEntityId shell_made = cad_model_add_shell(out, new_faces.items, new_faces.len, true);
        *out_body = cad_model_add_body(out, &shell_made, 1, str_cstr(&source->name));
    }

    {
        CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
        pcurve_options.tolerance = options->tolerance;
        if (!cad_build_all_pcurves(out, &pcurve_options, error)) {
            prefix_error(error, "the re-solved body's p-curves could not be built: ");
            goto done;
        }
    }
    ok = true;

done:
    intmap_free(&planes);
    intmap_free(&moved);
    intmap_free(&new_vertex);
    intmap_free(&new_edge);
    free(vertices.items);
    free(edges.items);
    free(at.items);
    free(new_faces.items);
    free(new_loops.items);
    free(coedges.items);
    return ok;
}

bool cad_rebuild_on_surfaces(const CadModel *model, CadEntityId body, const CadFaceSurface *replacements,
                             size_t replacement_count, const CadModifyOptions *options, CadModel *out,
                             CadEntityId *out_body, Str *error) {
    str_clear(error);
    reset_output(out, out_body);
    return rebuild(model, body, replacements, replacement_count, options, out, out_body, error);
}

// A plane moved along its own outward normal, with the surface's axes
// left alone so that the face's Forward/Reversed flag still means what
// it meant.
static CadSurface moved_plane(const FacePlane *plane, double distance) {
    return cad_plane_surface_make(cad_v3_add(plane->point, cad_v3_scale(plane->normal, distance)), plane->x_axis,
                                  plane->y_axis, -1.0, 1.0, -1.0, 1.0);
}

static bool plane_of_face(const CadModel *model, CadEntityId face_id, FacePlane *out, Str *error) {
    const CadFace *face = cad_model_face(model, face_id);
    if (face == NULL) {
        str_clear(error);
        str_appendf(error, "no such face: %d", face_id);
        return false;
    }
    if (!read_plane(cad_model_surface_at(model, face->surface), face->orientation, out)) {
        str_clear(error);
        str_appendf(error, "face %d is not a plane", face_id);
        return false;
    }
    return true;
}

static void faces_of_body(const CadModel *model, CadEntityId body, CadEntityIds *faces) {
    const CadBody *solid = cad_model_body(model, body);
    if (solid == NULL) return;
    for (size_t s = 0; s < solid->shells.len; ++s) {
        const CadShell *shell = cad_model_shell(model, solid->shells.items[s]);
        if (shell == NULL) continue;
        for (size_t f = 0; f < shell->faces.len; ++f) array_push(faces, shell->faces.items[f]);
    }
}

// The replacements built so far: each owns its surface.
typedef struct Replacements {
    CadFaceSurface *items;
    size_t len, cap;
} Replacements;

static void push_replacement(Replacements *r, CadEntityId face, CadSurface surface) {
    CadSurface *heap = (CadSurface *)malloc(sizeof *heap);
    *heap = surface;
    const CadFaceSurface item = {face, heap};
    array_push(r, item);
}

static void replacements_free(Replacements *r) {
    for (size_t i = 0; i < r->len; ++i) {
        CadSurface *s = (CadSurface *)(uintptr_t)r->items[i].surface;
        cad_surface_free(s);
        free(s);
    }
    free(r->items);
}

bool cad_offset_body(const CadModel *model, CadEntityId body, double distance, const CadModifyOptions *options,
                     CadModel *out, CadEntityId *out_body, Str *error) {
    str_clear(error);
    if (!(fabs(distance) > 0.0)) {
        str_set(error, SV_LIT("an offset of zero has nothing to do"));
        return false;
    }
    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    faces_of_body(model, body, &faces);
    Replacements replacements = {NULL, 0, 0};
    bool ok = true;
    for (size_t i = 0; i < faces.len && ok; ++i) {
        FacePlane plane;
        if (!plane_of_face(model, faces.items[i], &plane, error)) {
            ok = false;
            break;
        }
        push_replacement(&replacements, faces.items[i], moved_plane(&plane, distance));
    }
    if (ok) {
        ok = cad_rebuild_on_surfaces(model, body, replacements.items, replacements.len, options, out, out_body, error);
    }
    replacements_free(&replacements);
    free(faces.items);
    return ok;
}

bool cad_draft_faces(const CadModel *model, CadEntityId body, const CadEntityId *faces, size_t face_count,
                     CadVec3 neutral_point, CadVec3 pull_direction, double angle, const CadModifyOptions *options,
                     CadModel *out, CadEntityId *out_body, Str *error) {
    str_clear(error);
    if (face_count == 0) {
        str_set(error, SV_LIT("a draft needs at least one face"));
        return false;
    }
    const double pull_length = cad_v3_length(pull_direction);
    if (!(pull_length > 0.0)) {
        str_set(error, SV_LIT("the pull direction has no direction"));
        return false;
    }
    const CadVec3 pull = cad_v3_scale(pull_direction, 1.0 / pull_length);

    Replacements replacements = {NULL, 0, 0};
    bool ok = true;
    for (size_t i = 0; i < face_count; ++i) {
        const CadEntityId face_id = faces[i];
        FacePlane plane;
        if (!plane_of_face(model, face_id, &plane, error)) {
            ok = false;
            break;
        }
        // The hinge: the line where this face meets the neutral plane.
        // The face turns about it, so every point of that line stays put
        // and the part of the body at the neutral plane keeps its size --
        // which is what "neutral" means and why a draft is specified
        // against one.
        const CadVec3 hinge = cad_v3_cross(plane.normal, pull);
        const double hinge_length = cad_v3_length(hinge);
        if (!(hinge_length > 1e-9)) {
            str_clear(error);
            str_appendf(error,
                        "face %d is square to the pull direction, so it has no hinge to turn about; a face "
                        "facing the way the mould opens cannot be drafted",
                        face_id);
            ok = false;
            break;
        }
        const CadVec3 axis = cad_v3_scale(hinge, 1.0 / hinge_length);
        const CadMat3 rows = cad_mat3_from_rows(plane.normal, pull, axis);
        const CadVec3 rhs = cad_v3(cad_v3_dot(plane.normal, plane.point), cad_v3_dot(pull, neutral_point), 0.0);
        const CadTolerance tolerance = CAD_TOLERANCE_INIT;
        CadVec3 anchor = cad_v3(0.0, 0.0, 0.0);
        if (!cad_mat3_solve(&rows, rhs, &anchor, &tolerance)) {
            str_clear(error);
            str_appendf(error, "the hinge line for face %d is not determined", face_id);
            ok = false;
            break;
        }
        // Rodrigues about the hinge. Turning the outward normal towards
        // the pull direction is what leans the face inwards as the body
        // rises, so a positive angle narrows the part going up -- the
        // sign a mould tool means.
        const CadVec3 turned =
            cad_v3_add(cad_v3_add(cad_v3_scale(plane.normal, cos(angle)),
                                  cad_v3_scale(cad_v3_cross(axis, plane.normal), sin(angle))),
                       cad_v3_scale(axis, cad_v3_dot(axis, plane.normal) * (1.0 - cos(angle))));
        const CadFace *face = cad_model_face(model, face_id);
        const CadVec3 surface_normal = face->orientation == CAD_FORWARD ? turned : cad_v3_scale(turned, -1.0);
        // Axes for the new plane, chosen so their cross product is the
        // surface's normal and not the face's -- the face keeps the
        // orientation flag it had.
        // x cross y has to come out as the *surface's* normal, since
        // that is what PlaneSurface reports and what the face's
        // orientation flag is recorded against.
        const CadVec3 x = axis;
        const CadVec3 y = cad_v3_normalized(cad_v3_cross(surface_normal, x));
        push_replacement(&replacements, face_id, cad_plane_surface_make(anchor, x, y, -1.0, 1.0, -1.0, 1.0));
    }
    if (ok) {
        ok = cad_rebuild_on_surfaces(model, body, replacements.items, replacements.len, options, out, out_body, error);
    }
    replacements_free(&replacements);
    return ok;
}

static bool contains(const CadEntityId *ids, size_t count, CadEntityId id) {
    for (size_t i = 0; i < count; ++i) {
        if (ids[i] == id) return true;
    }
    return false;
}

// Copying between models for the shell: one per source model, so the
// outer body's and the cavity's entities are each copied once.
typedef struct Copier {
    const CadModel *from;
    CadModel *out;
    IntMap vertices;  // source id -> copy
    IntMap edges;
} Copier;

static void copier_init(Copier *c, const CadModel *from, CadModel *out) {
    c->from = from;
    c->out = out;
    intmap_init(&c->vertices, sizeof(CadEntityId));
    intmap_init(&c->edges, sizeof(CadEntityId));
}

static void copier_free(Copier *c) {
    intmap_free(&c->vertices);
    intmap_free(&c->edges);
}

// A missing vertex, edge, coedge or loop (HEAD dereferenced null) copies
// as nothing: CAD_NO_ENTITY, or is skipped.
static CadEntityId copy_vertex(Copier *c, CadEntityId id) {
    const CadEntityId *found = (const CadEntityId *)intmap_get(&c->vertices, key(id));
    if (found != NULL) return *found;
    const CadVertex *v = cad_model_vertex(c->from, id);
    if (v == NULL) return CAD_NO_ENTITY;
    const CadEntityId made = cad_model_add_vertex(c->out, v->point, v->tolerance);
    *(CadEntityId *)intmap_put(&c->vertices, key(id), NULL) = made;
    return made;
}

static CadEntityId copy_edge(Copier *c, CadEntityId id) {
    const CadEntityId *found = (const CadEntityId *)intmap_get(&c->edges, key(id));
    if (found != NULL) return *found;
    const CadEdge *e = cad_model_edge(c->from, id);
    if (e == NULL) return CAD_NO_ENTITY;
    const CadCurve3 *source = cad_model_curve_at(c->from, e->curve);
    int curve;
    if (source != NULL) {
        CadCurve3 copy = {0};  // the copy frees what it replaces, so start empty
        cad_curve3_copy(&copy, source);
        curve = cad_model_add_curve(c->out, copy);
    } else {
        array_push(&c->out->curves, (CadCurve3 *)NULL);
        curve = (int)c->out->curves.len - 1;
    }
    const CadEdge copied = *e;  // `e` may move as vertices are added
    const CadEntityId start = copy_vertex(c, copied.start_vertex);
    const CadEntityId end = copy_vertex(c, copied.end_vertex);
    const CadEntityId made = cad_model_add_edge(c->out, curve, start, end, copied.t_start, copied.t_end, copied.tolerance);
    *(CadEntityId *)intmap_put(&c->edges, key(id), NULL) = made;
    return made;
}

static int copy_surface(Copier *c, int index) {
    const CadSurface *source = cad_model_surface_at(c->from, index);
    if (source == NULL) {
        array_push(&c->out->surfaces, (CadSurface *)NULL);
        return (int)c->out->surfaces.len - 1;
    }
    CadSurface copy = {0};  // the copy frees what it replaces, so start empty
    cad_surface_copy(&copy, source);
    return cad_model_add_surface(c->out, copy);
}

// The coedges of one loop of `c->from`, copied (orientations flipped and
// the order reversed for a mouth).
static void copy_loop_coedges(Copier *c, const CadLoop *loop, bool mouth, CadEntityIds *coedges) {
    coedges->len = 0;
    for (size_t k = 0; k < loop->coedges.len; ++k) {
        const CadCoEdge *coedge = cad_model_coedge(c->from, loop->coedges.items[k]);
        if (coedge == NULL) continue;
        const CadOrientation orientation = coedge->orientation;
        const CadEntityId edge = copy_edge(c, coedge->edge);
        array_push(coedges, cad_model_add_coedge(c->out, edge, mouth ? cad_orientation_flip(orientation) : orientation, -1));
    }
    if (mouth) {
        for (size_t i = 0, j = coedges->len; i + 1 < j; ++i, --j) {
            const CadEntityId t = coedges->items[i];
            coedges->items[i] = coedges->items[j - 1];
            coedges->items[j - 1] = t;
        }
    }
}

// `flip` turns a face round: the cavity's faces bound the body from
// the inside, so every one of them faces the other way.
//
// Only the orientation flag changes. A loop runs counter-clockwise in
// its surface's own (u, v) whichever way the face points -- that is
// the convention the whole kernel builds to and the validator checks
// -- and the coedges along a shared edge already run opposite ways
// within the cavity, so leaving them alone is what keeps them
// opposite here.
static CadEntityId copy_face(Copier *c, CadEntityId id, bool flip, const char *name) {
    const CadFace *face = cad_model_face(c->from, id);
    if (face == NULL) return CAD_NO_ENTITY;
    const int surface = copy_surface(c, face->surface);
    CadEntityIds loops = CAD_ENTITY_IDS_INIT;
    CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
    for (size_t l = 0; l < face->loops.len; ++l) {
        const CadLoop *loop = cad_model_loop(c->from, face->loops.items[l]);
        if (loop == NULL) continue;
        copy_loop_coedges(c, loop, false, &coedges);
        array_push(&loops, cad_model_add_loop(c->out, coedges.items, coedges.len, loop->is_outer));
    }
    const char *face_name = str_cstr(&face->name);
    const CadEntityId made =
        cad_model_add_face(c->out, surface, flip ? cad_orientation_flip(face->orientation) : face->orientation,
                           loops.items, loops.len, name[0] == '\0' ? face_name : name, face->tolerance);
    free(loops.items);
    free(coedges.items);
    return made;
}

bool cad_shell_body(const CadModel *model, CadEntityId body, const CadEntityId *open_faces, size_t open_count,
                    double thickness, const CadModifyOptions *options, CadModel *out, CadEntityId *out_body,
                    Str *error) {
    str_clear(error);
    reset_output(out, out_body);
    if (!(thickness > 0.0)) {
        str_set(error, SV_LIT("a shell needs a positive wall thickness"));
        return false;
    }
    bool ok = false;
    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    CadEntityIds cavity_faces = CAD_ENTITY_IDS_INIT;
    CadEntityIds outer_shell_faces = CAD_ENTITY_IDS_INIT;
    CadEntityIds cavity_shell_faces = CAD_ENTITY_IDS_INIT;
    CadEntityIds loops = CAD_ENTITY_IDS_INIT;
    CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
    Replacements replacements = {NULL, 0, 0};
    CadModel cavity;
    cad_model_init(&cavity);
    Copier outer;
    Copier inner;
    copier_init(&outer, model, out);
    copier_init(&inner, &cavity, out);

    faces_of_body(model, body, &faces);
    for (size_t i = 0; i < open_count; ++i) {
        if (!contains(faces.items, faces.len, open_faces[i])) {
            str_clear(error);
            str_appendf(error, "face %d is not in this body, so it cannot be opened", open_faces[i]);
            goto done;
        }
    }

    // The cavity. Faces that stay move inwards by the wall thickness;
    // faces that are opened stay exactly where they are, so that the
    // cavity runs out to them rather than stopping a wall short. That one
    // distinction is the whole of shelling.
    for (size_t i = 0; i < faces.len; ++i) {
        if (contains(open_faces, open_count, faces.items[i])) continue;
        FacePlane plane;
        if (!plane_of_face(model, faces.items[i], &plane, error)) goto done;
        push_replacement(&replacements, faces.items[i], moved_plane(&plane, -thickness));
    }
    {
        CadEntityId cavity_body = CAD_NO_ENTITY;
        if (!cad_rebuild_on_surfaces(model, body, replacements.items, replacements.len, options, &cavity, &cavity_body,
                                     error)) {
            prefix_error(error, "the cavity could not be formed: ");
            goto done;
        }
        // The faces of the two bodies line up one for one, because the cavity
        // was re-solved on the same topology. That correspondence is what
        // lets an opened face be found again on the inside.
        faces_of_body(&cavity, cavity_body, &cavity_faces);
    }
    if (cavity_faces.len != faces.len) {
        str_set(error, SV_LIT("the cavity did not come out with the same faces as the body"));
        goto done;
    }

    // --- Assemble -------------------------------------------------------
    for (size_t i = 0; i < faces.len; ++i) {
        if (contains(open_faces, open_count, faces.items[i])) continue;
        array_push(&outer_shell_faces, copy_face(&outer, faces.items[i], false, ""));
        array_push(&cavity_shell_faces, copy_face(&inner, cavity_faces.items[i], true, "inner"));
    }

    const CadBody *source_body = cad_model_body(model, body);
    const char *body_name = str_cstr(&source_body->name);
    if (open_count == 0) {
        // Nothing was opened, so the cavity is sealed and belongs to the
        // body as a void -- an inner shell, which is exactly the thing
        // Part B.1 introduced them for.
        CadEntityId shells[2];
        shells[0] = cad_model_add_shell(out, outer_shell_faces.items, outer_shell_faces.len, true);
        shells[1] = cad_model_add_shell(out, cavity_shell_faces.items, cavity_shell_faces.len, false);
        *out_body = cad_model_add_body(out, shells, 2, body_name);
    } else {
        // Each opened face becomes a rim: the face as it was, with the
        // cavity's face in the same plane as a hole through it.
        for (size_t i = 0; i < faces.len; ++i) {
            if (!contains(open_faces, open_count, faces.items[i])) continue;
            const CadFace *face = cad_model_face(model, faces.items[i]);
            const CadFace *mouth = cad_model_face(&cavity, cavity_faces.items[i]);
            const int surface = copy_surface(&outer, face->surface);
            loops.len = 0;
            for (size_t l = 0; l < face->loops.len; ++l) {
                const CadLoop *loop = cad_model_loop(model, face->loops.items[l]);
                if (loop == NULL) continue;
                copy_loop_coedges(&outer, loop, false, &coedges);
                array_push(&loops, cad_model_add_loop(out, coedges.items, coedges.len, loop->is_outer));
            }
            // The mouth, reversed twice over: once because the cavity's
            // face pointed into the material, and once because a hole in
            // a face runs opposite to the boundary around it.
            for (size_t l = 0; mouth != NULL && l < mouth->loops.len; ++l) {
                const CadLoop *loop = cad_model_loop(&cavity, mouth->loops.items[l]);
                if (loop == NULL) continue;
                copy_loop_coedges(&inner, loop, true, &coedges);
                array_push(&loops, cad_model_add_loop(out, coedges.items, coedges.len, false));
            }
            array_push(&outer_shell_faces,
                       cad_model_add_face(out, surface, face->orientation, loops.items, loops.len, "rim", face->tolerance));
        }
        for (size_t i = 0; i < cavity_shell_faces.len; ++i) array_push(&outer_shell_faces, cavity_shell_faces.items[i]);
        const CadEntityId shell = cad_model_add_shell(out, outer_shell_faces.items, outer_shell_faces.len, true);
        *out_body = cad_model_add_body(out, &shell, 1, body_name);
    }

    {
        CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
        pcurve_options.tolerance = options->tolerance;
        if (!cad_build_all_pcurves(out, &pcurve_options, error)) {
            prefix_error(error, "the shelled body's p-curves could not be built: ");
            goto done;
        }
    }
    ok = true;

done:
    copier_free(&outer);
    copier_free(&inner);
    cad_model_free(&cavity);
    replacements_free(&replacements);
    free(faces.items);
    free(cavity_faces.items);
    free(outer_shell_faces.items);
    free(cavity_shell_faces.items);
    free(loops.items);
    free(coedges.items);
    return ok;
}
