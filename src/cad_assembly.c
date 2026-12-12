#include "cad_assembly.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "cad_dual.h"
#include "cad_pattern.h"

// std::max, NaN handling included: the first argument wins a tie or an
// unordered comparison.
static double max_d(double a, double b) { return a < b ? b : a; }

static void set_error(Str *error, const char *message) {
    str_clear(error);
    str_append_cstr(error, message);
}

static void set_name(Str *name, const char *value) {
    str_clear(name);
    str_append_cstr(name, value);
}

// --- Rotations ---------------------------------------------------------

CadQuat cad_quat_identity(void) {
    const CadQuat q = CAD_QUAT_IDENTITY;
    return q;
}

static CadQuat quat(double w, double x, double y, double z) {
    const CadQuat q = {w, x, y, z};
    return q;
}

CadQuat cad_quat_from_axis_angle(CadVec3 axis, double angle) {
    const double length = cad_v3_length(axis);
    if (!(length > 0.0)) return cad_quat_identity();
    const CadVec3 unit = cad_v3_scale(axis, 1.0 / length);
    const double half = 0.5 * angle;
    const double s = sin(half);
    return quat(cos(half), unit.x * s, unit.y * s, unit.z * s);
}

CadQuat cad_quat_between(CadVec3 from, CadVec3 to) {
    const CadVec3 a = cad_v3_normalized(from);
    const CadVec3 b = cad_v3_normalized(to);
    const double d = cad_v3_dot(a, b);
    if (d > 1.0 - 1e-12) return cad_quat_identity();
    // Opposite directions: the shortest path is a half turn about any
    // perpendicular, and there is no preferred one -- so say so by
    // picking a stable perpendicular rather than whatever round-off
    // suggests.
    if (d < -1.0 + 1e-12) {
        const CadVec3 axis = cad_vec3_any_perpendicular(a);
        return quat(0.0, axis.x, axis.y, axis.z);
    }
    const CadVec3 axis = cad_v3_cross(a, b);
    return cad_quat_normalized(quat(1.0 + d, axis.x, axis.y, axis.z));
}

double cad_quat_norm(CadQuat q) { return sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z); }

CadQuat cad_quat_normalized(CadQuat q) {
    const double n = cad_quat_norm(q);
    if (!(n > 0.0)) return cad_quat_identity();
    return quat(q.w / n, q.x / n, q.y / n, q.z / n);
}

CadQuat cad_quat_conjugate(CadQuat q) { return quat(q.w, -q.x, -q.y, -q.z); }

CadVec3 cad_quat_rotate(CadQuat rotation, CadVec3 v) {
    const CadQuat q = cad_quat_normalized(rotation);
    const CadVec3 u = cad_v3(q.x, q.y, q.z);
    const CadVec3 t = cad_v3_scale(cad_v3_cross(u, v), 2.0);
    return cad_v3_add(cad_v3_add(v, cad_v3_scale(t, q.w)), cad_v3_cross(u, t));
}

CadQuat cad_quat_mul(CadQuat a, CadQuat o) {
    return quat(a.w * o.w - a.x * o.x - a.y * o.y - a.z * o.z, a.w * o.x + a.x * o.w + a.y * o.z - a.z * o.y,
                a.w * o.y - a.x * o.z + a.y * o.w + a.z * o.x, a.w * o.z + a.x * o.y - a.y * o.x + a.z * o.w);
}

CadVec3 cad_placement_apply(const CadPlacement *p, CadVec3 point) {
    return cad_v3_add(p->position, cad_quat_rotate(p->rotation, point));
}

CadVec3 cad_placement_apply_direction(const CadPlacement *p, CadVec3 direction) {
    return cad_quat_rotate(p->rotation, direction);
}

CadMat4 cad_placement_to_matrix(const CadPlacement *p) {
    CadMat4 out = cad_mat4_identity();
    const CadVec3 ex = cad_quat_rotate(p->rotation, cad_v3(1.0, 0.0, 0.0));
    const CadVec3 ey = cad_quat_rotate(p->rotation, cad_v3(0.0, 1.0, 0.0));
    const CadVec3 ez = cad_quat_rotate(p->rotation, cad_v3(0.0, 0.0, 1.0));
    out.m[0][0] = ex.x; out.m[0][1] = ey.x; out.m[0][2] = ez.x; out.m[0][3] = p->position.x;
    out.m[1][0] = ex.y; out.m[1][1] = ey.y; out.m[1][2] = ez.y; out.m[1][3] = p->position.y;
    out.m[2][0] = ex.z; out.m[2][1] = ey.z; out.m[2][2] = ez.z; out.m[2][3] = p->position.z;
    return out;
}

// --- Datums ------------------------------------------------------------

void cad_datum_init(CadDatum *d) {
    d->kind = CAD_DATUM_PLANE;
    d->origin = cad_v3(0.0, 0.0, 0.0);
    d->direction = cad_v3(0.0, 0.0, 1.0);
    str_init(&d->name);
}

void cad_datum_free(CadDatum *d) { str_free(&d->name); }

void cad_datum_copy(CadDatum *dst, const CadDatum *src) {
    dst->kind = src->kind;
    dst->origin = src->origin;
    dst->direction = src->direction;
    dst->name = str_from(str_view(&src->name));
}

bool cad_datum_from_face(const CadModel *model, CadEntityId face_id, CadDatum *out, Str *error) {
    str_clear(error);
    const CadFace *face = cad_model_face(model, face_id);
    if (face == NULL) {
        set_error(error, "no such face");
        return false;
    }
    const bool unnamed = face->name == NULL || face->name[0] == '\0';
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    if (surface != NULL && surface->kind == CAD_SURFACE_PLANE) {
        const CadPlaneSurface *plane = &surface->as.plane;
        CadVec3 normal = cad_v3_normalized(cad_v3_cross(plane->x_axis, plane->y_axis));
        if (face->orientation == CAD_REVERSED) normal = cad_v3_scale(normal, -1.0);
        out->kind = CAD_DATUM_PLANE;
        out->origin = cad_surface_point(surface, 0.0, 0.0);
        out->direction = normal;
        set_name(&out->name, unnamed ? "plane" : face->name);
        return true;
    }
    if (surface != NULL && surface->kind == CAD_SURFACE_CYLINDER) {
        const CadCylinderSurface *cylinder = &surface->as.cylinder;
        out->kind = CAD_DATUM_AXIS;
        out->origin = cylinder->origin;
        out->direction = cad_v3_normalized(cylinder->axis);
        set_name(&out->name, unnamed ? "axis" : face->name);
        return true;
    }
    set_error(error, "a datum can be taken from a planar face or a cylindrical one; this face is neither");
    return false;
}

bool cad_datum_from_edge(const CadModel *model, CadEntityId edge_id, CadDatum *out, Str *error) {
    str_clear(error);
    const CadEdge *edge = cad_model_edge(model, edge_id);
    const CadCurve3 *curve = edge != NULL ? cad_model_curve_at(model, edge->curve) : NULL;
    if (curve == NULL) {
        set_error(error, "no such edge");
        return false;
    }
    if (curve->kind == CAD_CURVE_LINE) {
        const CadVec3 direction = curve->as.line.direction;
        if (!(cad_v3_length(direction) > 0.0)) {
            set_error(error, "the edge has no direction");
            return false;
        }
        out->kind = CAD_DATUM_AXIS;
        out->origin = cad_model_edge_start_point(model, edge_id);
        out->direction = cad_v3_normalized(direction);
        set_name(&out->name, "edge axis");
        return true;
    }
    if (curve->kind == CAD_CURVE_CIRCLE) {
        // A hole's rim stands for the hole: the useful datum is the axis
        // through its centre, not the circle itself.
        const CadCircle3 *circle = &curve->as.circle;
        out->kind = CAD_DATUM_AXIS;
        out->origin = circle->center;
        out->direction = cad_v3_normalized(cad_v3_cross(circle->x_axis, circle->y_axis));
        set_name(&out->name, "circle axis");
        return true;
    }
    set_error(error, "a datum can be taken from a straight edge or a circular one; this edge is neither");
    return false;
}

bool cad_datum_from_vertex(const CadModel *model, CadEntityId vertex, CadDatum *out, Str *error) {
    str_clear(error);
    const CadVertex *v = cad_model_vertex(model, vertex);
    if (v == NULL) {
        set_error(error, "no such vertex");
        return false;
    }
    out->kind = CAD_DATUM_POINT;
    out->origin = v->point;
    set_name(&out->name, "vertex");
    return true;
}

bool cad_offset_datum_plane(const CadDatum *plane, double distance, CadDatum *out, Str *error) {
    str_clear(error);
    if (plane->kind != CAD_DATUM_PLANE) {
        set_error(error, "only a plane can be offset along its normal");
        return false;
    }
    const CadVec3 origin = cad_v3_add(plane->origin, cad_v3_scale(cad_v3_normalized(plane->direction), distance));
    if (out != plane) {
        out->kind = plane->kind;
        out->direction = plane->direction;
        str_set(&out->name, str_view(&plane->name));
    }
    out->origin = origin;
    return true;
}

bool cad_datum_plane_through_points(CadVec3 a, CadVec3 b, CadVec3 c, CadDatum *out, Str *error) {
    str_clear(error);
    const CadVec3 normal = cad_v3_cross(cad_v3_sub(b, a), cad_v3_sub(c, a));
    if (!(cad_v3_length(normal) > 1e-12)) {
        set_error(error, "the three points are in a line, so they name no plane");
        return false;
    }
    out->kind = CAD_DATUM_PLANE;
    out->origin = a;
    out->direction = cad_v3_normalized(normal);
    set_name(&out->name, "plane through three points");
    return true;
}

bool cad_datum_axis_from_planes(const CadDatum *a, const CadDatum *b, CadDatum *out, Str *error) {
    str_clear(error);
    if (a->kind != CAD_DATUM_PLANE || b->kind != CAD_DATUM_PLANE) {
        set_error(error, "an axis from planes needs two planes");
        return false;
    }
    const CadVec3 na = cad_v3_normalized(a->direction);
    const CadVec3 nb = cad_v3_normalized(b->direction);
    const CadVec3 along = cad_v3_cross(na, nb);
    if (!(cad_v3_length(along) > 1e-12)) {
        set_error(error, "the two planes are parallel, so they meet in no line");
        return false;
    }
    const CadVec3 direction = cad_v3_normalized(along);
    const CadMat3 rows = cad_mat3_from_rows(na, nb, direction);
    const CadTolerance tol = CAD_TOLERANCE_INIT;
    CadVec3 point = cad_v3(0.0, 0.0, 0.0);
    if (!cad_mat3_solve(&rows, cad_v3(cad_v3_dot(na, a->origin), cad_v3_dot(nb, b->origin), 0.0), &point, &tol)) {
        set_error(error, "the line where the two planes meet is not determined");
        return false;
    }
    out->kind = CAD_DATUM_AXIS;
    out->origin = point;
    out->direction = direction;
    set_name(&out->name, "axis from two planes");
    return true;
}

bool cad_datum_point_from_axis_and_plane(const CadDatum *axis, const CadDatum *plane, CadDatum *out, Str *error) {
    str_clear(error);
    if (axis->kind != CAD_DATUM_AXIS || plane->kind != CAD_DATUM_PLANE) {
        set_error(error, "this needs an axis and a plane");
        return false;
    }
    const CadVec3 d = cad_v3_normalized(axis->direction);
    const CadVec3 n = cad_v3_normalized(plane->direction);
    const double along = cad_v3_dot(d, n);
    if (!(fabs(along) > 1e-12)) {
        set_error(error, "the axis runs along the plane, so it meets it nowhere or everywhere");
        return false;
    }
    out->kind = CAD_DATUM_POINT;
    out->origin = cad_v3_add(axis->origin, cad_v3_scale(d, cad_v3_dot(cad_v3_sub(plane->origin, axis->origin), n) / along));
    set_name(&out->name, "axis meets plane");
    return true;
}

void cad_place_datum(const CadDatum *datum, const CadPlacement *placement, CadDatum *out) {
    cad_datum_copy(out, datum);
    out->origin = cad_placement_apply(placement, datum->origin);
    out->direction = cad_placement_apply_direction(placement, datum->direction);
}

// --- Mates -------------------------------------------------------------

void cad_mate_end_init(CadMateEnd *e) {
    e->instance = -1;
    cad_datum_init(&e->datum);
    e->named = false;
    e->source = cad_entity_name_init();
    e->source_is_edge = false;
}

void cad_mate_end_free(CadMateEnd *e) {
    cad_datum_free(&e->datum);
    cad_entity_name_free(&e->source);
}

static void entity_name_copy(CadEntityName *dst, const CadEntityName *src) {
    *dst = *src;
    dst->role = str_from(str_view(&src->role));
    dst->neighbour_features.items = NULL;
    dst->neighbour_features.len = dst->neighbour_features.cap = 0;
    for (size_t i = 0; i < src->neighbour_features.len; ++i)
        array_push(&dst->neighbour_features, src->neighbour_features.items[i]);
}

void cad_mate_end_copy(CadMateEnd *dst, const CadMateEnd *src) {
    dst->instance = src->instance;
    cad_datum_copy(&dst->datum, &src->datum);
    dst->named = src->named;
    entity_name_copy(&dst->source, &src->source);
    dst->source_is_edge = src->source_is_edge;
}

bool cad_capture_mate_end(const CadModel *model, CadEntityId face_or_edge, bool is_edge, int instance,
                          int generating_feature, StrView role, CadMateEnd *out, Str *error) {
    str_clear(error);
    CadDatum datum;
    cad_datum_init(&datum);
    CadEntityName source;
    // An empty role means "whatever this entity calls itself", which is
    // almost always what is wanted: the role is the strongest signal Part
    // B.4 has, and it only helps if it is the same string the rebuilt
    // model will use. A role invented at the call site scores against
    // nothing and turns a resolvable reference into a lost one.
    if (is_edge) {
        if (!cad_datum_from_edge(model, face_or_edge, &datum, error)) {
            cad_datum_free(&datum);
            return false;
        }
        source = cad_capture_edge_name(model, face_or_edge, generating_feature, role);
    } else {
        if (!cad_datum_from_face(model, face_or_edge, &datum, error)) {
            cad_datum_free(&datum);
            return false;
        }
        const CadFace *face = cad_model_face(model, face_or_edge);
        source = cad_capture_face_name(model, face_or_edge, generating_feature,
                                       role.len == 0 ? sv_from_cstr(face->name != NULL ? face->name : "") : role);
    }
    cad_entity_name_free(&out->source);
    out->source = source;
    out->instance = instance;
    cad_datum_free(&out->datum);
    out->datum = datum;
    out->named = true;
    out->source_is_edge = is_edge;
    return true;
}

void cad_mate_init(CadMate *m) {
    m->id = -1;
    m->kind = CAD_MATE_COINCIDENT;
    str_init(&m->name);
    cad_mate_end_init(&m->a);
    cad_mate_end_init(&m->b);
    m->value = 0.0;
    m->flip = false;
    m->suppressed = false;
}

void cad_mate_free(CadMate *m) {
    str_free(&m->name);
    cad_mate_end_free(&m->a);
    cad_mate_end_free(&m->b);
}

void cad_mate_copy(CadMate *dst, const CadMate *src) {
    dst->id = src->id;
    dst->kind = src->kind;
    dst->name = str_from(str_view(&src->name));
    cad_mate_end_copy(&dst->a, &src->a);
    cad_mate_end_copy(&dst->b, &src->b);
    dst->value = src->value;
    dst->flip = src->flip;
    dst->suppressed = src->suppressed;
}

// --- The assembly -------------------------------------------------------

void cad_assembly_report_init(CadAssemblyReport *r) {
    r->ok = false;
    str_init(&r->error);
    r->iterations = 0;
    r->residual = 0.0;
    r->degrees_of_freedom = 0;
    r->unsatisfied = (CadInts){NULL, 0, 0};
    r->lost = (CadInts){NULL, 0, 0};
}

void cad_assembly_report_free(CadAssemblyReport *r) {
    str_free(&r->error);
    array_free(&r->unsatisfied);
    array_free(&r->lost);
}

static void report_reset(CadAssemblyReport *r) {
    cad_assembly_report_free(r);
    cad_assembly_report_init(r);
}

static void copy_ints(CadInts *dst, const CadInts *src) {
    dst->len = 0;
    for (size_t i = 0; i < src->len; ++i) array_push(dst, src->items[i]);
}

void cad_assembly_init(CadAssembly *a) {
    memset(a, 0, sizeof *a);
    a->next_instance = 0;
    a->next_mate = 0;
}

static void part_init(CadAssemblyPart *p, StrView name) {
    memset(p, 0, sizeof *p);
    p->name = str_from(name);
    cad_model_init(&p->model);
    p->body = CAD_NO_ENTITY;
}

void cad_assembly_free(CadAssembly *a) {
    for (size_t i = 0; i < a->parts.len; ++i) {
        str_free(&a->parts.items[i].name);
        cad_model_free(&a->parts.items[i].model);
    }
    array_free(&a->parts);
    for (size_t i = 0; i < a->instances.len; ++i) str_free(&a->instances.items[i].name);
    array_free(&a->instances);
    for (size_t i = 0; i < a->mates.len; ++i) cad_mate_free(&a->mates.items[i]);
    array_free(&a->mates);
    cad_assembly_init(a);
}

void cad_assembly_copy(CadAssembly *dst, const CadAssembly *src) {
    cad_assembly_init(dst);
    for (size_t i = 0; i < src->parts.len; ++i) {
        const CadAssemblyPart *from = &src->parts.items[i];
        CadAssemblyPart p = *from;
        p.name = str_from(str_view(&from->name));
        cad_model_copy(&p.model, &from->model);
        array_push(&dst->parts, p);
    }
    for (size_t i = 0; i < src->instances.len; ++i) {
        CadAssemblyInstance instance = src->instances.items[i];
        instance.name = str_from(str_view(&src->instances.items[i].name));
        array_push(&dst->instances, instance);
    }
    for (size_t i = 0; i < src->mates.len; ++i) {
        CadMate mate;
        cad_mate_copy(&mate, &src->mates.items[i]);
        array_push(&dst->mates, mate);
    }
    dst->next_instance = src->next_instance;
    dst->next_mate = src->next_mate;
}

int cad_assembly_add_part(CadAssembly *a, const CadModel *model, CadEntityId body, StrView name) {
    CadAssemblyPart part;
    part_init(&part, name);
    cad_model_free(&part.model);
    cad_model_copy(&part.model, model);
    part.body = body;
    array_push(&a->parts, part);
    return (int)a->parts.len - 1;
}

int cad_assembly_add_part_from_tree(CadAssembly *a, CadFeatureTree *tree, CadAssemblyRebuildFn rebuild,
                                    void *rebuild_ctx, StrView name) {
    CadAssemblyPart part;
    part_init(&part, name);
    part.tree = tree;
    part.rebuild = rebuild;
    part.rebuild_ctx = rebuild_ctx;
    array_push(&a->parts, part);
    // Evaluate it once now, so that an instance of it has geometry before
    // anything asks.
    CadInts lost = {NULL, 0, 0};
    Str error = STR_INIT;
    cad_assembly_rebuild_parts(a, &lost, &error);
    array_free(&lost);
    str_free(&error);
    return (int)a->parts.len - 1;
}

int cad_assembly_add_sub_assembly(CadAssembly *a, CadAssembly *sub, StrView name) {
    CadAssemblyPart part;
    part_init(&part, name);
    part.sub = sub;
    array_push(&a->parts, part);
    return (int)a->parts.len - 1;
}

bool cad_assembly_rebuild_parts(CadAssembly *a, CadInts *lost, Str *error) {
    str_clear(error);
    lost->len = 0;
    for (size_t i = 0; i < a->parts.len; ++i) {
        CadAssemblyPart *part = &a->parts.items[i];
        if (part->tree == NULL) continue;
        Str why = STR_INIT;
        const bool ok = part->rebuild != NULL ? part->rebuild(part->rebuild_ctx, &why)
                                              : cad_feature_tree_rebuild(part->tree, &why);
        if (!ok) {
            str_clear(error);
            str_append_cstr(error, "part ");
            str_append(error, str_view(&part->name));
            str_append_cstr(error, " could not be rebuilt: ");
            str_append(error, str_view(&why));
            str_free(&why);
            return false;
        }
        str_free(&why);
        const CadEntityIds *bodies = &part->tree->bodies;
        if (bodies->len == 0) {
            str_clear(error);
            str_append_cstr(error, "part ");
            str_append(error, str_view(&part->name));
            str_append_cstr(error, " rebuilt to nothing");
            return false;
        }
        // The tree owns its model, and the assembly needs one it can hand
        // to a transform, so it is copied across.
        cad_model_free(&part->model);
        cad_model_copy(&part->model, &part->tree->model);
        part->body = bodies->items[bodies->len - 1];
    }
    return cad_assembly_resolve_named_mates(a, lost, error);
}

static int compare_ints(const void *x, const void *y) {
    const int a = *(const int *)x, b = *(const int *)y;
    return (a > b) - (a < b);
}

bool cad_assembly_resolve_named_mates(CadAssembly *a, CadInts *lost, Str *error) {
    str_clear(error);
    lost->len = 0;
    const CadNamingOptions options = CAD_NAMING_OPTIONS_INIT;
    for (size_t m = 0; m < a->mates.len; ++m) {
        CadMate *mate = &a->mates.items[m];
        CadMateEnd *ends[2] = {&mate->a, &mate->b};
        for (int k = 0; k < 2; ++k) {
            CadMateEnd *end = ends[k];
            if (!end->named) continue;
            const CadAssemblyInstance *instance = cad_assembly_instance(a, end->instance);
            const CadAssemblyPart *part = instance != NULL ? cad_assembly_part(a, instance->part) : NULL;
            if (part == NULL) continue;
            CadResolveResult found;
            if (end->source_is_edge) cad_resolve_edge(&part->model, &end->source, &options, &found);
            else cad_resolve_face(&part->model, &end->source, &options, &found);
            if (found.status != CAD_RESOLVED) {
                cad_resolve_result_free(&found);
                array_push(lost, mate->id);
                continue;
            }
            CadDatum datum;
            cad_datum_init(&datum);
            Str why = STR_INIT;
            const bool ok = end->source_is_edge ? cad_datum_from_edge(&part->model, found.entity, &datum, &why)
                                                : cad_datum_from_face(&part->model, found.entity, &datum, &why);
            str_free(&why);
            cad_resolve_result_free(&found);
            if (!ok) {
                cad_datum_free(&datum);
                array_push(lost, mate->id);
                continue;
            }
            cad_datum_free(&end->datum);
            end->datum = datum;
        }
    }
    if (lost->len > 1) qsort(lost->items, lost->len, sizeof(int), compare_ints);
    size_t kept = 0;
    for (size_t i = 0; i < lost->len; ++i) {
        if (kept > 0 && lost->items[kept - 1] == lost->items[i]) continue;
        lost->items[kept++] = lost->items[i];
    }
    lost->len = kept;
    return true;
}

int cad_assembly_add_instance(CadAssembly *a, int part, StrView name, const CadPlacement *at, bool grounded) {
    CadAssemblyInstance instance;
    instance.id = a->next_instance++;
    instance.part = part;
    instance.name = str_from(name);
    instance.placement = *at;
    instance.placement.rotation = cad_quat_normalized(instance.placement.rotation);
    instance.grounded = grounded;
    array_push(&a->instances, instance);
    return instance.id;
}

int cad_assembly_add_mate(CadAssembly *a, const CadMate *mate) {
    CadMate copy;
    cad_mate_copy(&copy, mate);
    copy.id = a->next_mate++;
    array_push(&a->mates, copy);
    return copy.id;
}

bool cad_assembly_remove_mate(CadAssembly *a, int id) {
    for (size_t i = 0; i < a->mates.len; ++i) {
        if (a->mates.items[i].id != id) continue;
        cad_mate_free(&a->mates.items[i]);
        memmove(a->mates.items + i, a->mates.items + i + 1, (a->mates.len - i - 1) * sizeof *a->mates.items);
        a->mates.len--;
        return true;
    }
    return false;
}

const CadAssemblyPart *cad_assembly_part(const CadAssembly *a, int id) {
    if (id < 0 || id >= (int)a->parts.len) return NULL;
    return &a->parts.items[id];
}

CadAssemblyInstance *cad_assembly_instance(const CadAssembly *a, int id) {
    for (size_t i = 0; i < a->instances.len; ++i) {
        if (a->instances.items[i].id == id) return &a->instances.items[i];
    }
    return NULL;
}

CadMate *cad_assembly_mate(const CadAssembly *a, int id) {
    for (size_t i = 0; i < a->mates.len; ++i) {
        if (a->mates.items[i].id == id) return &a->mates.items[i];
    }
    return NULL;
}

// --- The solver ---------------------------------------------------------

typedef struct DualVec3 {
    CadDual x, y, z;
} DualVec3;

static DualVec3 dv3(CadDual x, CadDual y, CadDual z) {
    DualVec3 v;
    v.x = x;
    v.y = y;
    v.z = z;
    return v;
}
static DualVec3 dv3_add(DualVec3 a, DualVec3 b) {
    return dv3(cad_dual_add(a.x, b.x), cad_dual_add(a.y, b.y), cad_dual_add(a.z, b.z));
}
static DualVec3 dv3_sub(DualVec3 a, DualVec3 b) {
    return dv3(cad_dual_sub(a.x, b.x), cad_dual_sub(a.y, b.y), cad_dual_sub(a.z, b.z));
}
static DualVec3 dv3_scale(DualVec3 a, CadDual s) {
    return dv3(cad_dual_mul(a.x, s), cad_dual_mul(a.y, s), cad_dual_mul(a.z, s));
}
static CadDual dv3_dot(DualVec3 a, DualVec3 b) {
    return cad_dual_add(cad_dual_add(cad_dual_mul(a.x, b.x), cad_dual_mul(a.y, b.y)), cad_dual_mul(a.z, b.z));
}
static DualVec3 dv3_cross(DualVec3 a, DualVec3 b) {
    return dv3(cad_dual_sub(cad_dual_mul(a.y, b.z), cad_dual_mul(a.z, b.y)),
               cad_dual_sub(cad_dual_mul(a.z, b.x), cad_dual_mul(a.x, b.z)),
               cad_dual_sub(cad_dual_mul(a.x, b.y), cad_dual_mul(a.y, b.x)));
}
static CadDual dv3_length(DualVec3 a, CadSoftening soft) {
    const CadDual sum = cad_dual_add(cad_dual_add(cad_dual_mul(a.x, a.x), cad_dual_mul(a.y, a.y)), cad_dual_mul(a.z, a.z));
    return cad_dual_sqrt(cad_dual_add(sum, cad_dual_const(soft.squared)));
}
static CadDual quad_sum(CadDual w, CadDual x, CadDual y, CadDual z) {
    return cad_dual_add(cad_dual_add(cad_dual_add(cad_dual_mul(w, w), cad_dual_mul(x, x)), cad_dual_mul(y, y)),
                        cad_dual_mul(z, z));
}

// One instance's seven parameters, read as duals. A grounded instance
// contributes constants instead, which is how it stays put: no columns,
// no derivatives, nothing for the solver to move.
typedef struct DualPlacement {
    DualVec3 position;
    CadDual w, x, y, z;
} DualPlacement;

// Rotation by a quaternion, written so the dual arithmetic can
// differentiate it: v + 2w(u x v) + 2u x (u x v), divided through by the
// squared norm so that it is a rotation whether or not the quaternion is
// currently a unit one. That division is what lets the solver take a step
// that lengthens the quaternion without the geometry lurching -- the
// normalisation residual then pulls it back, rather than having to hold
// it exactly true at every trial point.
static DualVec3 rotate_by(const DualPlacement *p, DualVec3 v) {
    const DualVec3 u = dv3(p->x, p->y, p->z);
    const CadDual norm = quad_sum(p->w, p->x, p->y, p->z);
    const DualVec3 t = dv3_scale(dv3_cross(u, v), cad_dual_const(2.0));
    const DualVec3 rotated = dv3_add(dv3_add(dv3_scale(v, norm), dv3_scale(t, p->w)), dv3_cross(u, t));
    const CadDual inverse = cad_dual_div(cad_dual_const(1.0), norm);
    return dv3_scale(rotated, inverse);
}

static DualVec3 constant(CadVec3 v) { return dv3(cad_dual_const(v.x), cad_dual_const(v.y), cad_dual_const(v.z)); }

// Where each instance's parameters sit in the Jacobian, or -1 throughout
// for a grounded one.
typedef struct Columns {
    int position;  // three, starting here
    int rotation;  // four, starting here
} Columns;

// How many residuals each mate contributes. Several are deliberately
// over-determined -- three numbers for a two-parameter condition like
// "these directions are parallel" -- because the redundant form is
// the one without a singularity in it, and least squares does not
// mind. The degree-of-freedom count below reads the Jacobian's rank,
// not the residual count, so nothing downstream is misled.
static int residual_count(CadMateKind kind) {
    switch (kind) {
        case CAD_MATE_COINCIDENT:
        case CAD_MATE_OFFSET: return 4;
        case CAD_MATE_CONCENTRIC: return 6;
        case CAD_MATE_PARALLEL: return 3;
        case CAD_MATE_ANGLE: return 1;
        case CAD_MATE_POINT_ON_POINT: return 3;
        case CAD_MATE_DISTANCE: return 1;
    }
    return 0;
}

typedef struct Solver {
    CadAssembly *assembly;
    Columns *columns;  // one per instance
    size_t *free_instances;
    size_t free_count;
    const CadMate **active;
    int *mate_row;
    size_t active_count;
    size_t gauge_row;
    size_t rows;
    CadSoftening soft;
} Solver;

static int find_instance(const CadAssembly *a, int id) {
    for (size_t i = 0; i < a->instances.len; ++i) {
        if (a->instances.items[i].id == id) return (int)i;
    }
    return -1;
}

static DualPlacement read_placement(const Solver *s, int instance_index, CadLocalVars *vars) {
    const CadAssemblyInstance *instance = &s->assembly->instances.items[instance_index];
    const Columns *c = &s->columns[instance_index];
    const CadPlacement *p = &instance->placement;
    DualPlacement out;
    out.position.x = cad_local_vars_variable(vars, p->position.x, c->position < 0 ? -1 : c->position);
    out.position.y = cad_local_vars_variable(vars, p->position.y, c->position < 0 ? -1 : c->position + 1);
    out.position.z = cad_local_vars_variable(vars, p->position.z, c->position < 0 ? -1 : c->position + 2);
    out.w = cad_local_vars_variable(vars, p->rotation.w, c->rotation < 0 ? -1 : c->rotation);
    out.x = cad_local_vars_variable(vars, p->rotation.x, c->rotation < 0 ? -1 : c->rotation + 1);
    out.y = cad_local_vars_variable(vars, p->rotation.y, c->rotation < 0 ? -1 : c->rotation + 2);
    out.z = cad_local_vars_variable(vars, p->rotation.z, c->rotation < 0 ? -1 : c->rotation + 3);
    return out;
}

// Reads the current parameter vector back into the instances, so the
// residual function can be written against placements rather than
// against a flat array.
static void adopt(const Solver *s, const double *values) {
    for (size_t k = 0; k < s->free_count; ++k) {
        CadAssemblyInstance *instance = &s->assembly->instances.items[s->free_instances[k]];
        const Columns *c = &s->columns[s->free_instances[k]];
        instance->placement.position = cad_v3(values[c->position], values[c->position + 1], values[c->position + 2]);
        instance->placement.rotation =
            quat(values[c->rotation], values[c->rotation + 1], values[c->rotation + 2], values[c->rotation + 3]);
    }
}

static void emit(size_t row, CadDual value, const CadLocalVars *vars, CadDoubles *residuals, CadMatN *jacobian) {
    residuals->items[row] = value.v;
    if (jacobian == NULL) return;
    for (int k = 0; k < vars->count; ++k) jacobian->a[row * jacobian->cols + (size_t)vars->column[k]] += value.d[k];
}

static void evaluate(const double *values, size_t n, CadDoubles *residuals, CadMatN *jacobian, void *ctx) {
    const Solver *s = ctx;
    adopt(s, values);
    residuals->len = 0;
    array_reserve(residuals, s->rows);
    if (s->rows > 0) memset(residuals->items, 0, s->rows * sizeof(double));
    residuals->len = s->rows;
    if (jacobian != NULL) cad_matn_resize(jacobian, s->rows, n);

    for (size_t m = 0; m < s->active_count; ++m) {
        const CadMate *mate = s->active[m];
        const size_t row = (size_t)s->mate_row[m];
        CadLocalVars vars = CAD_LOCAL_VARS_INIT;
        const DualPlacement pa = read_placement(s, find_instance(s->assembly, mate->a.instance), &vars);
        const DualPlacement pb = read_placement(s, find_instance(s->assembly, mate->b.instance), &vars);
        const DualVec3 origin_a = dv3_add(pa.position, rotate_by(&pa, constant(mate->a.datum.origin)));
        const DualVec3 origin_b = dv3_add(pb.position, rotate_by(&pb, constant(mate->b.datum.origin)));
        const DualVec3 dir_a = rotate_by(&pa, constant(cad_v3_normalized(mate->a.datum.direction)));
        const DualVec3 dir_b = rotate_by(&pb, constant(cad_v3_normalized(mate->b.datum.direction)));
        const DualVec3 between = dv3_sub(origin_b, origin_a);

        switch (mate->kind) {
            case CAD_MATE_COINCIDENT:
            case CAD_MATE_OFFSET: {
                // Facing each other means the normals are opposite, so
                // their *sum* is what has to vanish. Three numbers for
                // a two-parameter condition; see residual_count.
                const DualVec3 facing = mate->flip ? dv3_sub(dir_a, dir_b) : dv3_add(dir_a, dir_b);
                emit(row + 0, facing.x, &vars, residuals, jacobian);
                emit(row + 1, facing.y, &vars, residuals, jacobian);
                emit(row + 2, facing.z, &vars, residuals, jacobian);
                emit(row + 3, cad_dual_sub(dv3_dot(between, dir_a), cad_dual_const(mate->value)), &vars, residuals,
                     jacobian);
                break;
            }
            case CAD_MATE_CONCENTRIC: {
                // A cross product, so a pin fits its hole either way
                // round -- which is what people mean by concentric and
                // is not what "the directions are equal" would give.
                const DualVec3 turn = dv3_cross(dir_a, dir_b);
                emit(row + 0, turn.x, &vars, residuals, jacobian);
                emit(row + 1, turn.y, &vars, residuals, jacobian);
                emit(row + 2, turn.z, &vars, residuals, jacobian);
                const DualVec3 across = dv3_sub(between, dv3_scale(dir_a, dv3_dot(between, dir_a)));
                emit(row + 3, across.x, &vars, residuals, jacobian);
                emit(row + 4, across.y, &vars, residuals, jacobian);
                emit(row + 5, across.z, &vars, residuals, jacobian);
                break;
            }
            case CAD_MATE_PARALLEL: {
                const DualVec3 turn = dv3_cross(dir_a, dir_b);
                emit(row + 0, turn.x, &vars, residuals, jacobian);
                emit(row + 1, turn.y, &vars, residuals, jacobian);
                emit(row + 2, turn.z, &vars, residuals, jacobian);
                break;
            }
            case CAD_MATE_ANGLE:
                emit(row, cad_dual_sub(dv3_dot(dir_a, dir_b), cad_dual_const(cos(mate->value))), &vars, residuals,
                     jacobian);
                break;
            case CAD_MATE_POINT_ON_POINT:
                emit(row + 0, between.x, &vars, residuals, jacobian);
                emit(row + 1, between.y, &vars, residuals, jacobian);
                emit(row + 2, between.z, &vars, residuals, jacobian);
                break;
            case CAD_MATE_DISTANCE:
                emit(row, cad_dual_sub(dv3_length(between, s->soft), cad_dual_const(mate->value)), &vars, residuals,
                     jacobian);
                break;
        }
    }

    // The gauge. A quaternion has four numbers and three degrees of
    // freedom, and this residual is the fourth's only job -- without
    // it the solver has a direction it can move in that changes
    // nothing, and the degree-of-freedom count comes out one too high
    // for every instance.
    for (size_t k = 0; k < s->free_count; ++k) {
        CadLocalVars vars = CAD_LOCAL_VARS_INIT;
        const DualPlacement p = read_placement(s, (int)s->free_instances[k], &vars);
        emit(s->gauge_row + k, cad_dual_sub(quad_sum(p.w, p.x, p.y, p.z), cad_dual_const(1.0)), &vars, residuals,
             jacobian);
    }
}

bool cad_assembly_solve(CadAssembly *a, CadAssemblyReport *report) {
    report_reset(report);
    const size_t count = a->instances.len;

    // --- Parameters -----------------------------------------------------
    Solver s;
    memset(&s, 0, sizeof s);
    s.assembly = a;
    s.columns = count ? xmalloc(count * sizeof *s.columns) : NULL;
    s.free_instances = count ? xmalloc(count * sizeof *s.free_instances) : NULL;
    CadDoubles x = CAD_DOUBLES_INIT;
    for (size_t i = 0; i < count; ++i) {
        const CadAssemblyInstance *instance = &a->instances.items[i];
        s.columns[i].position = -1;
        s.columns[i].rotation = -1;
        if (instance->grounded) continue;
        s.columns[i].position = (int)x.len;
        array_push(&x, instance->placement.position.x);
        array_push(&x, instance->placement.position.y);
        array_push(&x, instance->placement.position.z);
        s.columns[i].rotation = (int)x.len;
        const CadQuat q = cad_quat_normalized(instance->placement.rotation);
        array_push(&x, q.w);
        array_push(&x, q.x);
        array_push(&x, q.y);
        array_push(&x, q.z);
        s.free_instances[s.free_count++] = i;
    }
    if (s.free_count == 0) {
        // Everything is grounded. That is a valid assembly and there is
        // nothing to solve, but the mates still have to be checked --
        // otherwise a contradiction between two grounded parts is
        // silently reported as success.
        report->ok = true;
        report->degrees_of_freedom = 0;
    }

    bool ok = false;
    s.active = a->mates.len ? xmalloc(a->mates.len * sizeof *s.active) : NULL;
    s.mate_row = a->mates.len ? xmalloc(a->mates.len * sizeof *s.mate_row) : NULL;
    for (size_t m = 0; m < a->mates.len; ++m) {
        const CadMate *mate = &a->mates.items[m];
        if (mate->suppressed) continue;
        if (find_instance(a, mate->a.instance) < 0 || find_instance(a, mate->b.instance) < 0) {
            str_clear(&report->error);
            str_appendf(&report->error, "mate %d names an instance that is not here", mate->id);
            goto done;
        }
        s.active[s.active_count++] = mate;
    }

    for (size_t m = 0; m < s.active_count; ++m) {
        s.mate_row[m] = (int)s.rows;
        s.rows += (size_t)residual_count(s.active[m]->kind);
    }
    s.gauge_row = s.rows;
    s.rows += s.free_count;
    s.soft = (CadSoftening)CAD_SOFTENING_INIT;

    CadSolveResult result = CAD_SOLVE_RESULT_INIT;
    if (x.len > 0) {
        const CadSolveOptions options = {200, 1e-14, 1e-14};
        result = cad_levenberg_marquardt(evaluate, &s, &x, s.rows, &options, 1e-3);
        adopt(&s, x.items);
    }
    for (size_t i = 0; i < count; ++i) {
        CadPlacement *p = &a->instances.items[i].placement;
        p->rotation = cad_quat_normalized(p->rotation);
    }

    // --- What came of it -------------------------------------------------
    CadDoubles residuals = CAD_DOUBLES_INIT;
    CadMatN jacobian = CAD_MATN_INIT;
    evaluate(x.items, x.len, &residuals, &jacobian, &s);
    double worst = 0.0;
    for (size_t m = 0; m < s.active_count; ++m) {
        double mate_worst = 0.0;
        const size_t row = (size_t)s.mate_row[m];
        for (int k = 0; k < residual_count(s.active[m]->kind); ++k) {
            mate_worst = max_d(mate_worst, fabs(residuals.items[row + (size_t)k]));
        }
        worst = max_d(worst, mate_worst);
        if (mate_worst > 1e-7) array_push(&report->unsatisfied, s.active[m]->id);
    }
    report->residual = worst;
    report->iterations = result.iterations;
    if (x.len > 0) {
        const int rank = cad_matrix_rank(&jacobian, 1e-10);
        report->degrees_of_freedom = rank < 0 ? -1 : (int)x.len - rank;
    }
    report->ok = report->unsatisfied.len == 0;
    if (!report->ok) {
        str_clear(&report->error);
        str_appendf(&report->error, "%zu mate(s) could not be satisfied; the worst is out by %f",
                    report->unsatisfied.len, worst);
    }
    ok = report->ok;
    array_free(&residuals);
    cad_matn_free(&jacobian);

done:
    free(s.columns);
    free(s.free_instances);
    free(s.active);
    free(s.mate_row);
    array_free(&x);
    return ok;
}

// Places every body of an assembly into `out`, with `outer` applied on
// top of each instance's own placement. Recursive, because a
// sub-assembly's instances are placed within it and the whole thing is
// then placed within its parent -- so the transforms compose, one level
// per nesting, and the leaf bodies are transformed exactly once.
static bool flatten_into(const CadAssembly *a, const CadMat4 *outer, CadModel *out, CadEntityIds *out_bodies,
                         Str *error) {
    for (size_t i = 0; i < a->instances.len; ++i) {
        const CadAssemblyInstance *instance = &a->instances.items[i];
        const CadAssemblyPart *part = cad_assembly_part(a, instance->part);
        if (part == NULL) {
            str_clear(error);
            str_appendf(error, "instance %d names no part", instance->id);
            return false;
        }
        const CadMat4 placed = cad_placement_to_matrix(&instance->placement);
        const CadMat4 here = cad_mat4_mul(outer, &placed);
        if (part->sub != NULL) {
            if (!flatten_into(part->sub, &here, out, out_bodies, error)) return false;
            continue;
        }
        if (part->body == CAD_NO_ENTITY) {
            str_clear(error);
            str_append_cstr(error, "part ");
            str_append(error, str_view(&part->name));
            str_append_cstr(error, " has no body to place");
            return false;
        }
        CadEntityId made = CAD_NO_ENTITY;
        if (!cad_transform_body(&part->model, part->body, &here, out, &made, error)) {
            Str t = str_from_cstr("instance ");
            str_append(&t, str_view(&instance->name));
            str_append_cstr(&t, " could not be placed: ");
            str_append(&t, str_view(error));
            str_free(error);
            *error = t;
            return false;
        }
        array_push(out_bodies, made);
    }
    return true;
}

bool cad_assembly_flatten(const CadAssembly *a, CadModel *out, CadEntityIds *out_bodies, Str *error) {
    str_clear(error);
    cad_model_free(out);
    out_bodies->len = 0;
    const CadMat4 identity = cad_mat4_identity();
    return flatten_into(a, &identity, out, out_bodies, error);
}

bool cad_assembly_solve_deep(CadAssembly *a, CadAssemblyReport *report) {
    // Innermost first. A sub-assembly is rigid from outside, so its own
    // shape has to be settled before there is anything to place -- and a
    // sub-assembly that cannot be solved is reported as this assembly's
    // failure, since from here that is what it is.
    for (size_t i = 0; i < a->parts.len; ++i) {
        const CadAssemblyPart *part = &a->parts.items[i];
        if (part->sub == NULL) continue;
        CadAssemblyReport inner;
        cad_assembly_report_init(&inner);
        if (!cad_assembly_solve_deep(part->sub, &inner)) {
            report_reset(report);
            str_append_cstr(&report->error, "sub-assembly ");
            str_append(&report->error, str_view(&part->name));
            str_append_cstr(&report->error, ": ");
            str_append(&report->error, str_view(&inner.error));
            copy_ints(&report->unsatisfied, &inner.unsatisfied);
            copy_ints(&report->lost, &inner.lost);
            cad_assembly_report_free(&inner);
            return false;
        }
        cad_assembly_report_free(&inner);
    }
    return cad_assembly_solve(a, report);
}
