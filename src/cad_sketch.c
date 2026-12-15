#include "cad_sketch.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "cad_arrangement.h"
#include "cad_surface.h"

static CadVec3 lift(CadVec2 p) { return cad_v3(p.x, p.y, 0.0); }

// A frame's x axis, chosen from the normal alone and deterministically.
// Which axis it starts from matters: taking a fixed one means a normal
// nearly parallel to it gives a frame that swings wildly for a tiny
// change in the normal, and a sketch attached to such a face would appear
// to spin on rebuild. The least-aligned coordinate axis has no such
// neighbourhood.
static CadVec3 stable_tangent(CadVec3 normal) {
    const double ax = fabs(normal.x);
    const double ay = fabs(normal.y);
    const double az = fabs(normal.z);
    CadVec3 seed = cad_v3(1.0, 0.0, 0.0);
    if (ay <= ax && ay <= az) {
        seed = cad_v3(0.0, 1.0, 0.0);
    } else if (az <= ax && az <= ay) {
        seed = cad_v3(0.0, 0.0, 1.0);
    }
    const CadVec3 tangent = cad_v3_sub(seed, cad_v3_scale(normal, cad_v3_dot(seed, normal)));
    return cad_v3_normalized(tangent);
}

// --- Plane ---------------------------------------------------------------

void cad_sketch_plane_init(CadSketchPlane *plane) {
    plane->origin = cad_v3(0.0, 0.0, 0.0);
    plane->x_axis = cad_v3(1.0, 0.0, 0.0);
    plane->y_axis = cad_v3(0.0, 1.0, 0.0);
    plane->attached = false;
    cad_entity_name_init(&plane->face);
    plane->offset = 0.0;
}

void cad_sketch_plane_free(CadSketchPlane *plane) { cad_entity_name_free(&plane->face); }

void cad_sketch_plane_copy(CadSketchPlane *dst, const CadSketchPlane *src) {
    *dst = *src;
    cad_entity_name_copy(&dst->face, &src->face);
}

CadVec3 cad_sketch_plane_normal(const CadSketchPlane *plane) {
    return cad_v3_normalized(cad_v3_cross(plane->x_axis, plane->y_axis));
}

CadVec3 cad_sketch_plane_to_world(const CadSketchPlane *plane, CadVec2 p) {
    return cad_v3_add(cad_v3_add(plane->origin, cad_v3_scale(plane->x_axis, p.x)), cad_v3_scale(plane->y_axis, p.y));
}

CadVec2 cad_sketch_plane_to_plane(const CadSketchPlane *plane, CadVec3 p) {
    const CadVec3 d = cad_v3_sub(p, plane->origin);
    return cad_v2(cad_v3_dot(d, plane->x_axis), cad_v3_dot(d, plane->y_axis));
}

void cad_plane_from_normal(CadVec3 origin, CadVec3 normal, CadSketchPlane *out) {
    cad_sketch_plane_init(out);
    out->origin = origin;
    const CadVec3 unit = cad_v3_normalized(normal);
    out->x_axis = stable_tangent(unit);
    out->y_axis = cad_v3_normalized(cad_v3_cross(unit, out->x_axis));
}

bool cad_attach_plane_to_face(const CadModel *model, CadEntityId face_id, int generating_feature, StrView role,
                              double offset, CadSketchPlane *out) {
    const CadFace *face = cad_model_face(model, face_id);
    if (face == NULL) return false;
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    if (surface == NULL || surface->kind != CAD_SURFACE_PLANE) return false;
    double u0 = 0.0;
    double u1 = 0.0;
    double v0 = 0.0;
    double v1 = 0.0;
    cad_surface_domain(surface, &u0, &u1, &v0, &v1);
    const double u = 0.5 * (u0 + u1);
    const double v = 0.5 * (v0 + v1);
    CadVec3 normal = cad_surface_normal(surface, u, v);
    // The face's orientation, not the surface's: a Reversed face's
    // material is on the other side, and a sketch attached to it should
    // face out of the solid like every other consumer of that face.
    if (face->orientation == CAD_REVERSED) normal = cad_v3_neg(normal);

    CadSketchPlane plane;
    cad_plane_from_normal(cad_v3_add(cad_surface_point(surface, u, v), cad_v3_scale(normal, offset)), normal, &plane);
    plane.attached = true;
    plane.offset = offset;
    cad_entity_name_free(&plane.face);
    cad_capture_face_name(model, face_id, generating_feature, role, &plane.face);
    cad_sketch_plane_free(out);
    *out = plane;
    return true;
}

CadResolveStatus cad_reattach_plane(const CadModel *model, CadSketchPlane *plane, const CadNamingOptions *options) {
    if (plane == NULL || !plane->attached) return CAD_LOST;
    CadResolveResult found;
    cad_resolve_face(model, &plane->face, options, &found);
    const CadResolveStatus status = found.status;
    const CadEntityId entity = found.entity;
    cad_resolve_result_free(&found);
    if (status != CAD_RESOLVED) return status;
    CadSketchPlane rebuilt;
    cad_sketch_plane_init(&rebuilt);
    if (!cad_attach_plane_to_face(model, entity, plane->face.generating_feature, str_view(&plane->face.role),
                                  plane->offset, &rebuilt)) {
        cad_sketch_plane_free(&rebuilt);
        return CAD_LOST;
    }
    // The name that found the face is kept, not the one just captured.
    cad_entity_name_free(&rebuilt.face);
    rebuilt.face = plane->face;
    *plane = rebuilt;
    return CAD_RESOLVED;
}

// --- Names -------------------------------------------------------------

typedef struct KindName {
    CadConstraintKind kind;
    const char *name;
} KindName;
// Every kind, once. The switch in cad_constraint_kind_name below has no
// default case, so a kind added to the enum and forgotten there is a
// -Wswitch warning.
static const KindName kConstraintNames[] = {
    {CAD_CONSTRAINT_COINCIDENT, "coincident"},
    {CAD_CONSTRAINT_HORIZONTAL, "horizontal"},
    {CAD_CONSTRAINT_VERTICAL, "vertical"},
    {CAD_CONSTRAINT_PARALLEL, "parallel"},
    {CAD_CONSTRAINT_PERPENDICULAR, "perpendicular"},
    {CAD_CONSTRAINT_TANGENT, "tangent"},
    {CAD_CONSTRAINT_EQUAL, "equal"},
    {CAD_CONSTRAINT_CONCENTRIC, "concentric"},
    {CAD_CONSTRAINT_COLLINEAR, "collinear"},
    {CAD_CONSTRAINT_SYMMETRIC, "symmetric"},
    {CAD_CONSTRAINT_POINT_ON_OBJECT, "point_on_object"},
    {CAD_CONSTRAINT_DISTANCE, "distance"},
    {CAD_CONSTRAINT_HORIZONTAL_DISTANCE, "horizontal_distance"},
    {CAD_CONSTRAINT_VERTICAL_DISTANCE, "vertical_distance"},
    {CAD_CONSTRAINT_ANGLE, "angle"},
    {CAD_CONSTRAINT_RADIUS, "radius"},
    {CAD_CONSTRAINT_DIAMETER, "diameter"},
    {CAD_CONSTRAINT_ARC_RADIUS, "arc_radius"},
};

const char *cad_constraint_kind_name(CadConstraintKind kind) {
    switch (kind) {
        case CAD_CONSTRAINT_COINCIDENT: return "coincident";
        case CAD_CONSTRAINT_HORIZONTAL: return "horizontal";
        case CAD_CONSTRAINT_VERTICAL: return "vertical";
        case CAD_CONSTRAINT_PARALLEL: return "parallel";
        case CAD_CONSTRAINT_PERPENDICULAR: return "perpendicular";
        case CAD_CONSTRAINT_TANGENT: return "tangent";
        case CAD_CONSTRAINT_EQUAL: return "equal";
        case CAD_CONSTRAINT_CONCENTRIC: return "concentric";
        case CAD_CONSTRAINT_COLLINEAR: return "collinear";
        case CAD_CONSTRAINT_SYMMETRIC: return "symmetric";
        case CAD_CONSTRAINT_POINT_ON_OBJECT: return "point_on_object";
        case CAD_CONSTRAINT_DISTANCE: return "distance";
        case CAD_CONSTRAINT_HORIZONTAL_DISTANCE: return "horizontal_distance";
        case CAD_CONSTRAINT_VERTICAL_DISTANCE: return "vertical_distance";
        case CAD_CONSTRAINT_ANGLE: return "angle";
        case CAD_CONSTRAINT_RADIUS: return "radius";
        case CAD_CONSTRAINT_DIAMETER: return "diameter";
        case CAD_CONSTRAINT_ARC_RADIUS: return "arc_radius";
    }
    return "unknown";
}

bool cad_constraint_kind_from_name(StrView name, CadConstraintKind *out) {
    for (size_t i = 0; i < sizeof kConstraintNames / sizeof kConstraintNames[0]; i++) {
        if (sv_eq_cstr(name, kConstraintNames[i].name)) {
            *out = kConstraintNames[i].kind;
            return true;
        }
    }
    return false;
}

const char *cad_sketch_entity_kind_name(CadSketchEntityKind kind) {
    switch (kind) {
        case CAD_SKETCH_ENTITY_POINT: return "point";
        case CAD_SKETCH_ENTITY_LINE: return "line";
        case CAD_SKETCH_ENTITY_ARC: return "arc";
        case CAD_SKETCH_ENTITY_CIRCLE: return "circle";
        case CAD_SKETCH_ENTITY_ELLIPSE: return "ellipse";
        case CAD_SKETCH_ENTITY_SPLINE: return "spline";
    }
    return "unknown";
}

// Takes an int rather than the enum so cad_constraint.h need not be
// included here: the status is produced by the solver, and this header is
// the one a serialiser already has.
const char *cad_sketch_status_name(int status) {
    switch (status) {
        case 0: return "solved";
        case 1: return "under_constrained";
        case 2: return "redundant";
        case 3: return "conflicting";
        case 4: return "not_converged";
        default: return "unknown";
    }
}

// --- Elements --------------------------------------------------------------

void cad_sketch_entity_init(CadSketchEntity *e) {
    memset(e, 0, sizeof *e);
    e->id = CAD_NO_SKETCH_ID;
    e->kind = CAD_SKETCH_ENTITY_LINE;
    e->construction = false;
    e->arc_ccw = true;
    e->degree = 3;
}

void cad_sketch_entity_free(CadSketchEntity *e) {
    array_free(&e->points);
    array_free(&e->scalars);
    array_free(&e->scalar_fixed);
    array_free(&e->knots);
}

#define COPY_ARRAY(dst, src)                                                                   \
    do {                                                                                       \
        (dst)->items = NULL;                                                                   \
        (dst)->len = (dst)->cap = 0;                                                           \
        if ((src)->len > 0) {                                                                  \
            array_reserve((dst), (src)->len);                                                  \
            memcpy((dst)->items, (src)->items, (src)->len * sizeof *(src)->items);             \
            (dst)->len = (src)->len;                                                           \
        }                                                                                      \
    } while (0)

void cad_sketch_entity_copy(CadSketchEntity *dst, const CadSketchEntity *src) {
    *dst = *src;
    COPY_ARRAY(&dst->points, &src->points);
    COPY_ARRAY(&dst->scalars, &src->scalars);
    COPY_ARRAY(&dst->scalar_fixed, &src->scalar_fixed);
    COPY_ARRAY(&dst->knots, &src->knots);
}

void cad_sketch_constraint_init(CadSketchConstraint *c) {
    memset(c, 0, sizeof *c);
    c->id = CAD_NO_SKETCH_ID;
    c->kind = CAD_CONSTRAINT_COINCIDENT;
    c->value = 0.0;
    c->driving = true;
}

void cad_sketch_constraint_free(CadSketchConstraint *c) {
    array_free(&c->points);
    array_free(&c->entities);
}

void cad_sketch_constraint_copy(CadSketchConstraint *dst, const CadSketchConstraint *src) {
    *dst = *src;
    COPY_ARRAY(&dst->points, &src->points);
    COPY_ARRAY(&dst->entities, &src->entities);
}

// --- Sketch ------------------------------------------------------------

static CadSketchId next_id(CadSketch *s) { return s->next_id++; }

void cad_sketch_init(CadSketch *s) {
    cad_sketch_plane_init(&s->plane);
    s->points = (CadSketchPoints){NULL, 0, 0};
    s->entities = (CadSketchEntities){NULL, 0, 0};
    s->constraints = (CadSketchConstraints){NULL, 0, 0};
    s->origin = CAD_NO_SKETCH_ID;
    s->next_id = 0;
    s->origin = cad_sketch_add_point(s, cad_v2(0.0, 0.0), true);
}

void cad_sketch_free(CadSketch *s) {
    cad_sketch_plane_free(&s->plane);
    array_free(&s->points);
    for (size_t i = 0; i < s->entities.len; i++) cad_sketch_entity_free(&s->entities.items[i]);
    array_free(&s->entities);
    for (size_t i = 0; i < s->constraints.len; i++) cad_sketch_constraint_free(&s->constraints.items[i]);
    array_free(&s->constraints);
}

void cad_sketch_copy(CadSketch *dst, const CadSketch *src) {
    cad_sketch_plane_copy(&dst->plane, &src->plane);
    COPY_ARRAY(&dst->points, &src->points);
    dst->entities = (CadSketchEntities){NULL, 0, 0};
    if (src->entities.len > 0) array_reserve(&dst->entities, src->entities.len);
    for (size_t i = 0; i < src->entities.len; i++) cad_sketch_entity_copy(&dst->entities.items[i], &src->entities.items[i]);
    dst->entities.len = src->entities.len;
    dst->constraints = (CadSketchConstraints){NULL, 0, 0};
    if (src->constraints.len > 0) array_reserve(&dst->constraints, src->constraints.len);
    for (size_t i = 0; i < src->constraints.len; i++)
        cad_sketch_constraint_copy(&dst->constraints.items[i], &src->constraints.items[i]);
    dst->constraints.len = src->constraints.len;
    dst->origin = src->origin;
    dst->next_id = src->next_id;
}

CadSketchId cad_sketch_add_point(CadSketch *s, CadVec2 position, bool fixed) {
    CadSketchPoint point;
    point.id = next_id(s);
    point.position = position;
    point.fixed = fixed;
    array_push(&s->points, point);
    return point.id;
}

CadSketchId cad_sketch_add_line(CadSketch *s, CadVec2 start, CadVec2 end, bool construction) {
    const CadSketchId a = cad_sketch_add_point(s, start, false);
    const CadSketchId b = cad_sketch_add_point(s, end, false);
    return cad_sketch_add_line_from_points(s, a, b, construction);
}

CadSketchId cad_sketch_add_line_from_points(CadSketch *s, CadSketchId start, CadSketchId end, bool construction) {
    CadSketchEntity entity;
    cad_sketch_entity_init(&entity);
    entity.id = next_id(s);
    entity.kind = CAD_SKETCH_ENTITY_LINE;
    entity.construction = construction;
    array_push(&entity.points, start);
    array_push(&entity.points, end);
    array_push(&s->entities, entity);
    return entity.id;
}

// std::max(a, b): a unless a < b.
static double max_like_std(double a, double b) { return a < b ? b : a; }

CadSketchId cad_sketch_add_arc(CadSketch *s, CadVec2 centre, CadVec2 start, CadVec2 end, bool ccw,
                               bool construction) {
    // Both endpoints are put on one circle before the arc is created, so
    // the internal ArcRadius constraint is satisfied from the outset. An
    // arc created already violating its own invariant would be pulled
    // into shape by the first solve, moving geometry the user placed
    // deliberately and for no reason they could see.
    const double radius = max_like_std(cad_v2_length(cad_v2_sub(start, centre)), cad_v2_length(cad_v2_sub(end, centre)));
    CadVec2 on[2] = {start, end};
    for (int k = 0; k < 2; k++) {
        const CadVec2 offset = cad_v2_sub(on[k], centre);
        const double length = cad_v2_length(offset);
        on[k] = length <= 0.0 ? cad_v2_add(centre, cad_v2(radius, 0.0))
                              : cad_v2_add(centre, cad_v2_scale(offset, radius / length));
    }
    CadSketchEntity entity;
    cad_sketch_entity_init(&entity);
    entity.id = next_id(s);
    entity.kind = CAD_SKETCH_ENTITY_ARC;
    entity.construction = construction;
    entity.arc_ccw = ccw;
    const CadSketchId c = cad_sketch_add_point(s, centre, false);
    const CadSketchId a = cad_sketch_add_point(s, on[0], false);
    const CadSketchId b = cad_sketch_add_point(s, on[1], false);
    array_push(&entity.points, c);
    array_push(&entity.points, a);
    array_push(&entity.points, b);
    array_push(&s->entities, entity);

    CadSketchConstraint internal;
    cad_sketch_constraint_init(&internal);
    internal.kind = CAD_CONSTRAINT_ARC_RADIUS;
    array_push(&internal.entities, entity.id);
    cad_sketch_add_constraint(s, &internal);
    cad_sketch_constraint_free(&internal);
    return entity.id;
}

CadSketchId cad_sketch_add_circle(CadSketch *s, CadVec2 centre, double radius, bool construction) {
    CadSketchEntity entity;
    cad_sketch_entity_init(&entity);
    entity.id = next_id(s);
    entity.kind = CAD_SKETCH_ENTITY_CIRCLE;
    entity.construction = construction;
    array_push(&entity.points, cad_sketch_add_point(s, centre, false));
    array_push(&entity.scalars, radius);
    array_push(&s->entities, entity);
    return entity.id;
}

CadSketchId cad_sketch_add_ellipse(CadSketch *s, CadVec2 centre, double major, double minor, double rotation,
                                   bool construction) {
    CadSketchEntity entity;
    cad_sketch_entity_init(&entity);
    entity.id = next_id(s);
    entity.kind = CAD_SKETCH_ENTITY_ELLIPSE;
    entity.construction = construction;
    array_push(&entity.points, cad_sketch_add_point(s, centre, false));
    array_push(&entity.scalars, major);
    array_push(&entity.scalars, minor);
    array_push(&entity.scalars, rotation);
    array_push(&s->entities, entity);
    return entity.id;
}

CadSketchId cad_sketch_add_spline(CadSketch *s, const CadVec2 *control_points, size_t count, int degree,
                                  bool construction) {
    CadSketchEntity entity;
    cad_sketch_entity_init(&entity);
    entity.id = next_id(s);
    entity.kind = CAD_SKETCH_ENTITY_SPLINE;
    entity.construction = construction;
    const int top = (int)count - 1;
    const int clamped = degree < top ? degree : top;
    entity.degree = clamped > 1 ? clamped : 1;
    for (size_t i = 0; i < count; i++) array_push(&entity.points, cad_sketch_add_point(s, control_points[i], false));
    // A clamped uniform knot vector. It is stored rather than recomputed
    // so that a spline keeps its shape when control points are added or
    // moved by the solver -- and so that two sketches that look the same
    // are the same.
    const int n = (int)count - 1;
    const int p = entity.degree;
    const int m = n + p + 1;
    array_resize(&entity.knots, (size_t)m + 1);
    for (int i = 0; i <= m; ++i) {
        if (i <= p) {
            entity.knots.items[i] = 0.0;
        } else if (i >= n + 1) {
            entity.knots.items[i] = 1.0;
        } else {
            entity.knots.items[i] = (double)(i - p) / (double)(n - p + 1);
        }
    }
    array_push(&s->entities, entity);
    return entity.id;
}

CadSketchId cad_sketch_add_constraint(CadSketch *s, const CadSketchConstraint *constraint) {
    CadSketchConstraint copy;
    cad_sketch_constraint_copy(&copy, constraint);
    copy.id = next_id(s);
    array_push(&s->constraints, copy);
    return copy.id;
}

CadSketchId cad_sketch_constrain(CadSketch *s, CadConstraintKind kind, const CadSketchId *points, size_t point_count,
                                 const CadSketchId *entities, size_t entity_count, double value) {
    CadSketchConstraint constraint;
    cad_sketch_constraint_init(&constraint);
    constraint.kind = kind;
    for (size_t i = 0; i < point_count; i++) array_push(&constraint.points, points[i]);
    for (size_t i = 0; i < entity_count; i++) array_push(&constraint.entities, entities[i]);
    constraint.value = value;
    const CadSketchId id = cad_sketch_add_constraint(s, &constraint);
    cad_sketch_constraint_free(&constraint);
    return id;
}

bool cad_sketch_remove_constraint(CadSketch *s, CadSketchId id) {
    for (size_t i = 0; i < s->constraints.len; i++) {
        if (s->constraints.items[i].id != id) continue;
        cad_sketch_constraint_free(&s->constraints.items[i]);
        array_remove(&s->constraints, i);
        return true;
    }
    return false;
}

bool cad_sketch_remove_entity(CadSketch *s, CadSketchId entity_id, const CadSketchId *orphans, size_t orphan_count) {
    size_t found = s->entities.len;
    for (size_t i = 0; i < s->entities.len; i++) {
        if (s->entities.items[i].id == entity_id) {
            found = i;
            break;
        }
    }
    if (found == s->entities.len) return false;
    cad_sketch_entity_free(&s->entities.items[found]);
    array_remove(&s->entities, found);
    // The origin is never removed even if asked for: it is the sketch's
    // anchor, and a sketch without one is free to translate and rotate
    // however well constrained everything else in it is.
    size_t kept = 0;
    for (size_t i = 0; i < s->points.len; i++) {
        const CadSketchPoint p = s->points.items[i];
        bool remove = false;
        if (p.id != s->origin) {
            for (size_t k = 0; k < orphan_count; k++) {
                if (orphans[k] == p.id) {
                    remove = true;
                    break;
                }
            }
        }
        if (!remove) s->points.items[kept++] = p;
    }
    s->points.len = kept;
    return true;
}

const CadSketchPoint *cad_sketch_get_point(const CadSketch *s, CadSketchId id) {
    for (size_t i = 0; i < s->points.len; i++) {
        if (s->points.items[i].id == id) return &s->points.items[i];
    }
    return NULL;
}

const CadSketchEntity *cad_sketch_get_entity(const CadSketch *s, CadSketchId id) {
    for (size_t i = 0; i < s->entities.len; i++) {
        if (s->entities.items[i].id == id) return &s->entities.items[i];
    }
    return NULL;
}

const CadSketchConstraint *cad_sketch_get_constraint(const CadSketch *s, CadSketchId id) {
    for (size_t i = 0; i < s->constraints.len; i++) {
        if (s->constraints.items[i].id == id) return &s->constraints.items[i];
    }
    return NULL;
}

void cad_sketch_set_point_position(CadSketch *s, CadSketchId id, CadVec2 position) {
    CadSketchPoint *point = (CadSketchPoint *)cad_sketch_get_point(s, id);
    if (point != NULL) point->position = position;
}

void cad_sketch_set_point_fixed(CadSketch *s, CadSketchId id, bool fixed) {
    CadSketchPoint *point = (CadSketchPoint *)cad_sketch_get_point(s, id);
    if (point != NULL) point->fixed = fixed;
}

void cad_sketch_set_scalar_fixed(CadSketch *s, CadSketchId entity_id, int index, bool fixed) {
    CadSketchEntity *entity = (CadSketchEntity *)cad_sketch_get_entity(s, entity_id);
    if (entity == NULL || index < 0 || (size_t)index >= entity->scalars.len) return;
    // std::vector::resize(n, false): shrinks a longer list too.
    const size_t n = entity->scalars.len;
    const size_t old = entity->scalar_fixed.len;
    array_resize(&entity->scalar_fixed, n);
    for (size_t i = old; i < n; i++) entity->scalar_fixed.items[i] = false;
    entity->scalar_fixed.items[index] = fixed;
}

bool cad_sketch_is_scalar_fixed(const CadSketch *s, CadSketchId entity_id, int index) {
    const CadSketchEntity *entity = cad_sketch_get_entity(s, entity_id);
    if (entity == NULL || index < 0) return false;
    if ((size_t)index >= entity->scalar_fixed.len) return false;
    return entity->scalar_fixed.items[index];
}

bool cad_sketch_centre_point(const CadSketch *s, CadSketchId entity_id, CadSketchId *out) {
    const CadSketchEntity *entity = cad_sketch_get_entity(s, entity_id);
    if (entity == NULL || entity->points.len == 0) return false;
    switch (entity->kind) {
        case CAD_SKETCH_ENTITY_ARC:
        case CAD_SKETCH_ENTITY_CIRCLE:
        case CAD_SKETCH_ENTITY_ELLIPSE:
            *out = entity->points.items[0];
            return true;
        case CAD_SKETCH_ENTITY_POINT:
        case CAD_SKETCH_ENTITY_LINE:
        case CAD_SKETCH_ENTITY_SPLINE:
            return false;
    }
    return false;
}

bool cad_sketch_radius(const CadSketch *s, CadSketchId entity_id, double *out) {
    const CadSketchEntity *entity = cad_sketch_get_entity(s, entity_id);
    if (entity == NULL) return false;
    if (entity->kind == CAD_SKETCH_ENTITY_CIRCLE) {
        if (entity->scalars.len == 0) return false;
        *out = entity->scalars.items[0];
        return true;
    }
    if (entity->kind == CAD_SKETCH_ENTITY_ARC) {
        // (HEAD indexed points[0] and [1] unchecked.)
        if (entity->points.len < 2) return false;
        const CadSketchPoint *centre = cad_sketch_get_point(s, entity->points.items[0]);
        const CadSketchPoint *start = cad_sketch_get_point(s, entity->points.items[1]);
        if (centre == NULL || start == NULL) return false;
        *out = cad_v2_length(cad_v2_sub(start->position, centre->position));
        return true;
    }
    return false;
}

// The position of the entity's k-th point (the origin of the plane when
// that point is gone).
static CadVec2 position_of(const CadSketch *s, const CadSketchEntity *entity, size_t k) {
    const CadSketchPoint *point = cad_sketch_get_point(s, entity->points.items[k]);
    return point != NULL ? point->position : cad_v2(0.0, 0.0);
}

// A spline through the entity's control points, each mapped by `world`
// (NULL: lifted to z = 0).
static bool spline_curve(const CadSketch *s, const CadSketchEntity *entity, const CadSketchPlane *world,
                         CadCurve3 *out) {
    CadVec3 *control = xmalloc((entity->points.len ? entity->points.len : 1) * sizeof *control);
    for (size_t k = 0; k < entity->points.len; ++k) {
        const CadVec2 p = position_of(s, entity, k);
        control[k] = world != NULL ? cad_sketch_plane_to_world(world, p) : lift(p);
    }
    Str error = STR_INIT;
    const bool ok = cad_nurbs_curve3_create_from_points(entity->degree, entity->knots.items, entity->knots.len, control,
                                                        entity->points.len, out, &error);
    str_free(&error);
    free(control);
    return ok;
}

bool cad_sketch_curve(const CadSketch *s, CadSketchId entity_id, CadCurve3 *out) {
    const CadSketchEntity *entity = cad_sketch_get_entity(s, entity_id);
    if (entity == NULL) return false;
    switch (entity->kind) {
        case CAD_SKETCH_ENTITY_POINT:
            return false;
        case CAD_SKETCH_ENTITY_LINE: {
            if (entity->points.len < 2) return false;
            const CadVec2 a = position_of(s, entity, 0);
            const CadVec2 b = position_of(s, entity, 1);
            if (cad_v2_length(cad_v2_sub(b, a)) <= 0.0) return false;
            *out = cad_line3_from_points(lift(a), lift(b));
            return true;
        }
        case CAD_SKETCH_ENTITY_ARC: {
            if (entity->points.len < 3) return false;
            const CadVec2 centre = position_of(s, entity, 0);
            const CadVec2 start = position_of(s, entity, 1);
            const CadVec2 end = position_of(s, entity, 2);
            const double radius = cad_v2_length(cad_v2_sub(start, centre));
            if (radius <= 0.0) return false;
            double a0 = atan2(start.y - centre.y, start.x - centre.x);
            double a1 = atan2(end.y - centre.y, end.x - centre.x);
            // The curve always runs in increasing parameter, so a
            // clockwise arc is expressed by swapping the endpoints and
            // reversing -- a circle has no notion of direction beyond its
            // own frame, and giving it a negative sweep would make its
            // domain run backwards, which every consumer here assumes it
            // does not.
            if (!entity->arc_ccw) {
                const double t = a0;
                a0 = a1;
                a1 = t;
            }
            while (a1 <= a0) a1 += CAD_TWO_PI;
            *out = cad_circle3_make(lift(centre), cad_v3(1.0, 0.0, 0.0), cad_v3(0.0, 1.0, 0.0), radius, a0, a1);
            if (!entity->arc_ccw) cad_curve3_reverse(out);
            return true;
        }
        case CAD_SKETCH_ENTITY_CIRCLE: {
            if (entity->points.len == 0 || entity->scalars.len == 0) return false;
            if (entity->scalars.items[0] <= 0.0) return false;
            *out = cad_circle3_make(lift(position_of(s, entity, 0)), cad_v3(1.0, 0.0, 0.0), cad_v3(0.0, 1.0, 0.0),
                                    entity->scalars.items[0], 0.0, CAD_TWO_PI);
            return true;
        }
        case CAD_SKETCH_ENTITY_ELLIPSE: {
            if (entity->points.len == 0 || entity->scalars.len < 3) return false;
            const double major = entity->scalars.items[0];
            const double minor = entity->scalars.items[1];
            const double rotation = entity->scalars.items[2];
            if (major <= 0.0 || minor <= 0.0) return false;
            const CadVec3 x_axis = cad_v3(cos(rotation), sin(rotation), 0.0);
            const CadVec3 y_axis = cad_v3(-sin(rotation), cos(rotation), 0.0);
            *out = cad_ellipse3_make(lift(position_of(s, entity, 0)), x_axis, y_axis, major, minor, 0.0, CAD_TWO_PI);
            return true;
        }
        case CAD_SKETCH_ENTITY_SPLINE: {
            if (entity->points.len < 2) return false;
            return spline_curve(s, entity, NULL, out);
        }
    }
    return false;
}

bool cad_sketch_world_curve(const CadSketch *s, CadSketchId entity_id, CadCurve3 *out) {
    CadCurve3 flat;
    if (!cad_sketch_curve(s, entity_id, &flat)) return false;
    // Every curve type here is closed under a rigid motion, so the
    // mapping is done by rebuilding the curve on the plane's own axes. A
    // spline is rebuilt from its transformed control points, which is
    // exact because a B-spline is an affine combination of them.
    const CadSketchEntity *entity = cad_sketch_get_entity(s, entity_id);
    const CadSketchPlane *plane = &s->plane;
    bool ok = false;
    switch (entity->kind) {
        case CAD_SKETCH_ENTITY_LINE:
            *out = cad_line3_from_points(cad_sketch_plane_to_world(plane, position_of(s, entity, 0)),
                                         cad_sketch_plane_to_world(plane, position_of(s, entity, 1)));
            ok = true;
            break;
        case CAD_SKETCH_ENTITY_ARC:
        case CAD_SKETCH_ENTITY_CIRCLE:
        case CAD_SKETCH_ENTITY_ELLIPSE: {
            double lo = 0.0;
            double hi = 0.0;
            cad_curve3_domain(&flat, &lo, &hi);
            const CadVec2 centre = position_of(s, entity, 0);
            if (entity->kind == CAD_SKETCH_ENTITY_ELLIPSE) {
                const double rotation = entity->scalars.items[2];
                const CadVec3 x_axis =
                    cad_v3_add(cad_v3_scale(plane->x_axis, cos(rotation)), cad_v3_scale(plane->y_axis, sin(rotation)));
                const CadVec3 y_axis =
                    cad_v3_sub(cad_v3_scale(plane->y_axis, cos(rotation)), cad_v3_scale(plane->x_axis, sin(rotation)));
                *out = cad_ellipse3_make(cad_sketch_plane_to_world(plane, centre), x_axis, y_axis,
                                         entity->scalars.items[0], entity->scalars.items[1], lo, hi);
                ok = true;
                break;
            }
            double radius = 0.0;
            if (!cad_sketch_radius(s, entity_id, &radius)) break;
            *out = cad_circle3_make(cad_sketch_plane_to_world(plane, centre), plane->x_axis, plane->y_axis, radius, lo,
                                    hi);
            ok = true;
            break;
        }
        case CAD_SKETCH_ENTITY_SPLINE:
            ok = spline_curve(s, entity, plane, out);
            break;
        case CAD_SKETCH_ENTITY_POINT:
            break;
    }
    cad_curve3_free(&flat);
    return ok;
}

// --- Profile extraction ------------------------------------------------

// The signed area a loop of curve pieces encloses, by Green's theorem:
// twice the area is the integral of (x dy - y dx) around it.
//
// Computed from the curves rather than from the polygon the arrangement
// samples them with. The arrangement's polygon is what decides topology,
// and eight points per edge is plenty for that -- but it is an inscribed
// polygon, so a circle of radius 1.5 comes out 2.5% small, and a user
// reading the area of a profile off a dialog would see that. The same
// divergence-theorem argument Part A.6 makes for volumes applies here,
// and the integrand is polynomial in the curve's own derivatives, so a
// fixed Gauss rule is exact for lines and converges very fast otherwise.
static double loop_area(const CadSketch *s, const CadSketchPieces *pieces) {
    CadDoubles nodes = CAD_DOUBLES_INIT;
    CadDoubles weights = CAD_DOUBLES_INIT;
    cad_gauss_legendre_rule(16, &nodes, &weights);
    CadVec3s derivatives = {NULL, 0, 0};
    double twice = 0.0;
    for (size_t i = 0; i < pieces->len; i++) {
        const CadSketchPiece *piece = &pieces->items[i];
        CadCurve3 curve;
        if (!cad_sketch_curve(s, piece->entity, &curve)) continue;
        const double half = 0.5 * (piece->t1 - piece->t0);
        const double middle = 0.5 * (piece->t1 + piece->t0);
        for (size_t k = 0; k < nodes.len; ++k) {
            const double t = middle + half * nodes.items[k];
            cad_curve3_derivatives(&curve, t, 1, &derivatives);
            if (derivatives.len < 2) continue;
            const CadVec3 p = derivatives.items[0];
            const CadVec3 d = derivatives.items[1];
            twice += weights.items[k] * half * (p.x * d.y - p.y * d.x);
        }
        cad_curve3_free(&curve);
    }
    array_free(&derivatives);
    array_free(&nodes);
    array_free(&weights);
    return 0.5 * twice;
}

void cad_sketch_profile_init(CadSketchProfile *p) { memset(p, 0, sizeof *p); }

void cad_sketch_profile_free(CadSketchProfile *p) {
    array_free(&p->outer);
    for (size_t h = 0; h < p->holes.len; h++) array_free(&p->holes.items[h]);
    array_free(&p->holes);
}

void cad_sketch_profile_copy(CadSketchProfile *dst, const CadSketchProfile *src) {
    *dst = *src;
    COPY_ARRAY(&dst->outer, &src->outer);
    dst->holes = (CadSketchPieceLists){NULL, 0, 0};
    if (src->holes.len > 0) array_reserve(&dst->holes, src->holes.len);
    for (size_t h = 0; h < src->holes.len; h++) COPY_ARRAY(&dst->holes.items[h], &src->holes.items[h]);
    dst->holes.len = src->holes.len;
}

void cad_sketch_profiles_free(CadSketchProfiles *profiles) {
    for (size_t i = 0; i < profiles->len; i++) cad_sketch_profile_free(&profiles->items[i]);
    array_free(profiles);
}

static void convert_cycle(const CadArrangement *arrangement, int cycle, const CadInts *tags, CadSketchPieces *out) {
    CadArrangementSegments segments = {NULL, 0, 0};
    cad_arrangement_cycle_segments(arrangement, cycle, &segments);
    *out = (CadSketchPieces){NULL, 0, 0};
    for (size_t i = 0; i < segments.len; i++) {
        const CadArrangementSegment *segment = &segments.items[i];
        CadSketchPiece piece;
        piece.entity = (segment->tag >= 0 && (size_t)segment->tag < tags->len) ? tags->items[segment->tag]
                                                                                 : CAD_NO_SKETCH_ID;
        piece.t0 = segment->t0;
        piece.t1 = segment->t1;
        array_push(out, piece);
    }
    free(segments.items);
}

bool cad_sketch_extract_profiles(const CadSketch *s, CadSketchProfiles *out, Str *error) {
    cad_sketch_profiles_free(out);
    if (error != NULL) str_clear(error);

    // The curves, at stable addresses for the arrangement to borrow.
    CadCurve3 *curves = xmalloc((s->entities.len ? s->entities.len : 1) * sizeof *curves);
    CadInts tags = {NULL, 0, 0};
    CadArrangement arrangement;
    cad_arrangement_init(&arrangement);
    for (size_t i = 0; i < s->entities.len; i++) {
        const CadSketchEntity *entity = &s->entities.items[i];
        if (entity->construction) continue;
        if (entity->kind == CAD_SKETCH_ENTITY_POINT) continue;
        CadCurve3 *curve = &curves[tags.len];
        if (!cad_sketch_curve(s, entity->id, curve)) continue;
        CadArrangementSegment segment;
        segment.curve = curve;
        cad_curve3_domain(curve, &segment.t0, &segment.t1);
        segment.tag = (int)tags.len;
        array_push(&tags, entity->id);
        cad_arrangement_add_segment(&arrangement, &segment);
    }
    // Not an error when the build fails: open geometry has no cycles,
    // which is the normal state of a sketch halfway through being drawn.
    if (tags.len > 0 && cad_arrangement_build(&arrangement, 64)) {
        CadArrangementRegions regions = {NULL, 0, 0};
        cad_arrangement_regions(&arrangement, 1, &regions);
        for (size_t r = 0; r < regions.len; r++) {
            const CadArrangementRegion *region = &regions.items[r];
            CadSketchProfile profile;
            convert_cycle(&arrangement, region->outer_cycle, &tags, &profile.outer);
            profile.holes = (CadSketchPieceLists){NULL, 0, 0};
            for (size_t h = 0; h < region->hole_cycles.len; h++) {
                CadSketchPieces hole;
                convert_cycle(&arrangement, region->hole_cycles.items[h], &tags, &hole);
                array_push(&profile.holes, hole);
            }
            // The arrangement's own area is the sampled polygon's; the
            // profile reports the curves'.
            profile.area = loop_area(s, &profile.outer);
            for (size_t h = 0; h < profile.holes.len; h++) profile.area += loop_area(s, &profile.holes.items[h]);
            profile.interior = region->interior.items[0];
            array_push(out, profile);
        }
        cad_arrangement_regions_free(&regions);
    }
    cad_arrangement_free(&arrangement);
    for (size_t i = 0; i < tags.len; i++) cad_curve3_free(&curves[i]);
    free(curves);
    array_free(&tags);
    return true;
}
