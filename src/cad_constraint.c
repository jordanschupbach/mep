#include "cad_constraint.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/sort.h"
#include "cad_dual.h"

static size_t Idx(int i) { return (size_t)i; }

// std::max / std::min, NaN handling included.
static double dmax(double a, double b) { return a < b ? b : a; }
static int imax(int a, int b) { return a < b ? b : a; }

typedef struct DualVec2 {
    CadDual x;
    CadDual y;
} DualVec2;

static CadDual dc(double v) { return cad_dual_const(v); }
static DualVec2 dv_zero(void) {
    DualVec2 r;
    r.x = dc(0.0);
    r.y = dc(0.0);
    return r;
}
static DualVec2 dv_sub(DualVec2 a, DualVec2 b) {
    DualVec2 r;
    r.x = cad_dual_sub(a.x, b.x);
    r.y = cad_dual_sub(a.y, b.y);
    return r;
}
static DualVec2 dv_add(DualVec2 a, DualVec2 b) {
    DualVec2 r;
    r.x = cad_dual_add(a.x, b.x);
    r.y = cad_dual_add(a.y, b.y);
    return r;
}
static DualVec2 dv_scale(DualVec2 a, double s) {
    DualVec2 r;
    r.x = cad_dual_mul(a.x, dc(s));
    r.y = cad_dual_mul(a.y, dc(s));
    return r;
}
static CadDual dv_dot(DualVec2 a, DualVec2 b) {
    return cad_dual_add(cad_dual_mul(a.x, b.x), cad_dual_mul(a.y, b.y));
}
static CadDual dv_cross(DualVec2 a, DualVec2 b) {
    return cad_dual_sub(cad_dual_mul(a.x, b.y), cad_dual_mul(a.y, b.x));
}

// The softened length, in two dimensions. See cad_dual.h for why the
// softening is there at all.
static CadDual dv_length(DualVec2 a, CadSoftening soft) {
    return cad_dual_sqrt(cad_dual_add(cad_dual_add(cad_dual_mul(a.x, a.x), cad_dual_mul(a.y, a.y)), dc(soft.squared)));
}

// --- Reading a sketch as duals ----------------------------------------

typedef struct Evaluator {
    const CadSketch *sketch;
    const CadSketchParameters *parameters;
    CadSoftening soft;
} Evaluator;

static DualVec2 ev_point(const Evaluator *eval, CadSketchId id, CadLocalVars *vars) {
    const CadSketchPoint *point = cad_sketch_get_point(eval->sketch, id);
    if (point == NULL) return dv_zero();
    DualVec2 r;
    r.x = cad_local_vars_variable(vars, point->position.x, cad_sketch_parameters_point_x(eval->parameters, id));
    r.y = cad_local_vars_variable(vars, point->position.y, cad_sketch_parameters_point_y(eval->parameters, id));
    return r;
}

static CadDual ev_scalar(const Evaluator *eval, CadSketchId entity_id, int index, CadLocalVars *vars) {
    const CadSketchEntity *entity = cad_sketch_get_entity(eval->sketch, entity_id);
    if (entity == NULL || (size_t)index >= entity->scalars.len) return dc(0.0);
    return cad_local_vars_variable(vars, entity->scalars.items[Idx(index)],
                                   cad_sketch_parameters_scalar(eval->parameters, entity_id, index));
}

// A line as its two endpoints. Also accepts a pair of loose points,
// which is what a horizontal or vertical constraint between two
// arbitrary points needs.
static bool ev_line(const Evaluator *eval, CadSketchId entity_id, CadLocalVars *vars, DualVec2 *start,
                    DualVec2 *end) {
    const CadSketchEntity *entity = cad_sketch_get_entity(eval->sketch, entity_id);
    if (entity == NULL || entity->kind != CAD_SKETCH_ENTITY_LINE || entity->points.len < 2) {
        return false;
    }
    *start = ev_point(eval, entity->points.items[0], vars);
    *end = ev_point(eval, entity->points.items[1], vars);
    return true;
}

// A circle or an arc as a centre and a radius. An arc's radius is
// derived from its start point, and the derivatives of that derivation
// come out of the arithmetic -- which is the whole reason an arc can be
// stored as three points without the constraint code having to know.
static bool ev_circle_like(const Evaluator *eval, CadSketchId entity_id, CadLocalVars *vars, DualVec2 *centre,
                           CadDual *radius) {
    const CadSketchEntity *entity = cad_sketch_get_entity(eval->sketch, entity_id);
    if (entity == NULL || entity->points.len == 0) return false;
    if (entity->kind == CAD_SKETCH_ENTITY_CIRCLE) {
        if (entity->scalars.len == 0) return false;
        *centre = ev_point(eval, entity->points.items[0], vars);
        *radius = ev_scalar(eval, entity_id, 0, vars);
        return true;
    }
    if (entity->kind == CAD_SKETCH_ENTITY_ARC) {
        if (entity->points.len < 3) return false;
        *centre = ev_point(eval, entity->points.items[0], vars);
        const DualVec2 start = ev_point(eval, entity->points.items[1], vars);
        *radius = dv_length(dv_sub(start, *centre), eval->soft);
        return true;
    }
    return false;
}

// The two points a Horizontal or Vertical constraint is about, taken
// either from an explicit pair or from a line entity.
static bool pair_for(const Evaluator *eval, const CadSketchConstraint *constraint, CadLocalVars *vars, DualVec2 *a,
                     DualVec2 *b) {
    if (constraint->points.len >= 2) {
        *a = ev_point(eval, constraint->points.items[0], vars);
        *b = ev_point(eval, constraint->points.items[1], vars);
        return true;
    }
    if (constraint->entities.len > 0) return ev_line(eval, constraint->entities.items[0], vars, a, b);
    return false;
}

typedef struct Duals {
    CadDual *items;
    size_t len, cap;
} Duals;

static bool two_lines(const Evaluator *eval, const CadInts *entities, CadLocalVars *vars, DualVec2 *d1,
                      DualVec2 *d2) {
    if (entities->len < 2) return false;
    DualVec2 s1 = dv_zero();
    DualVec2 e1 = dv_zero();
    DualVec2 s2 = dv_zero();
    DualVec2 e2 = dv_zero();
    if (!ev_line(eval, entities->items[0], vars, &s1, &e1)) return false;
    if (!ev_line(eval, entities->items[1], vars, &s2, &e2)) return false;
    *d1 = dv_sub(e1, s1);
    *d2 = dv_sub(e2, s2);
    return true;
}

// --- The residuals ----------------------------------------------------
//
// Each is written as the thing the constraint says, divided where
// necessary to make it a length or an angle rather than a length squared.
// The scaling matters: a least-squares solver weights residuals by how
// big they are, so a parallelism written as a bare cross product would
// count for a hundred times more than a coincidence on a sketch drawn a
// hundred units across, and the sketch would come out parallel and not
// quite joined up.
static bool evaluate_one(const Evaluator *eval, const CadSketchConstraint *constraint, CadLocalVars *vars,
                         Duals *out) {
    array_clear(out);
    const CadSoftening soft = eval->soft;
    const CadInts *points = &constraint->points;
    const CadInts *entities = &constraint->entities;

    switch (constraint->kind) {
        case CAD_CONSTRAINT_COINCIDENT: {
            if (points->len < 2) return false;
            const DualVec2 a = ev_point(eval, points->items[0], vars);
            const DualVec2 b = ev_point(eval, points->items[1], vars);
            array_push(out, cad_dual_sub(a.x, b.x));
            array_push(out, cad_dual_sub(a.y, b.y));
            return true;
        }
        case CAD_CONSTRAINT_HORIZONTAL: {
            DualVec2 a = dv_zero();
            DualVec2 b = dv_zero();
            if (!pair_for(eval, constraint, vars, &a, &b)) return false;
            array_push(out, cad_dual_sub(b.y, a.y));
            return true;
        }
        case CAD_CONSTRAINT_VERTICAL: {
            DualVec2 a = dv_zero();
            DualVec2 b = dv_zero();
            if (!pair_for(eval, constraint, vars, &a, &b)) return false;
            array_push(out, cad_dual_sub(b.x, a.x));
            return true;
        }
        case CAD_CONSTRAINT_PARALLEL: {
            DualVec2 d1 = dv_zero();
            DualVec2 d2 = dv_zero();
            if (!two_lines(eval, entities, vars, &d1, &d2)) return false;
            array_push(out, cad_dual_div(dv_cross(d1, d2), cad_dual_mul(dv_length(d1, soft), dv_length(d2, soft))));
            return true;
        }
        case CAD_CONSTRAINT_PERPENDICULAR: {
            DualVec2 d1 = dv_zero();
            DualVec2 d2 = dv_zero();
            if (!two_lines(eval, entities, vars, &d1, &d2)) return false;
            array_push(out, cad_dual_div(dv_dot(d1, d2), cad_dual_mul(dv_length(d1, soft), dv_length(d2, soft))));
            return true;
        }
        case CAD_CONSTRAINT_EQUAL: {
            if (entities->len < 2) return false;
            DualVec2 d1 = dv_zero();
            DualVec2 d2 = dv_zero();
            if (two_lines(eval, entities, vars, &d1, &d2)) {
                array_push(out, cad_dual_sub(dv_length(d1, soft), dv_length(d2, soft)));
                return true;
            }
            DualVec2 c1 = dv_zero();
            DualVec2 c2 = dv_zero();
            CadDual r1 = dc(0.0);
            CadDual r2 = dc(0.0);
            if (!ev_circle_like(eval, entities->items[0], vars, &c1, &r1)) return false;
            if (!ev_circle_like(eval, entities->items[1], vars, &c2, &r2)) return false;
            array_push(out, cad_dual_sub(r1, r2));
            return true;
        }
        case CAD_CONSTRAINT_CONCENTRIC: {
            if (entities->len < 2) return false;
            DualVec2 c1 = dv_zero();
            DualVec2 c2 = dv_zero();
            CadDual r1 = dc(0.0);
            CadDual r2 = dc(0.0);
            if (!ev_circle_like(eval, entities->items[0], vars, &c1, &r1)) return false;
            if (!ev_circle_like(eval, entities->items[1], vars, &c2, &r2)) return false;
            array_push(out, cad_dual_sub(c1.x, c2.x));
            array_push(out, cad_dual_sub(c1.y, c2.y));
            return true;
        }
        case CAD_CONSTRAINT_COLLINEAR: {
            if (entities->len < 2) return false;
            DualVec2 s1 = dv_zero();
            DualVec2 e1 = dv_zero();
            DualVec2 s2 = dv_zero();
            DualVec2 e2 = dv_zero();
            if (!ev_line(eval, entities->items[0], vars, &s1, &e1)) return false;
            if (!ev_line(eval, entities->items[1], vars, &s2, &e2)) return false;
            const DualVec2 d1 = dv_sub(e1, s1);
            const CadDual length = dv_length(d1, soft);
            array_push(out, cad_dual_div(dv_cross(d1, dv_sub(s2, s1)), length));
            array_push(out, cad_dual_div(dv_cross(d1, dv_sub(e2, s1)), length));
            return true;
        }
        case CAD_CONSTRAINT_SYMMETRIC: {
            if (points->len < 2 || entities->len == 0) return false;
            DualVec2 s = dv_zero();
            DualVec2 e = dv_zero();
            if (!ev_line(eval, entities->items[0], vars, &s, &e)) return false;
            const DualVec2 a = ev_point(eval, points->items[0], vars);
            const DualVec2 b = ev_point(eval, points->items[1], vars);
            const DualVec2 axis = dv_sub(e, s);
            const CadDual length = dv_length(axis, soft);
            const DualVec2 middle = dv_scale(dv_add(a, b), 0.5);
            // The midpoint is on the axis, and the two points are on
            // opposite sides of it at the same distance -- which is the
            // same as saying the line joining them is perpendicular to it.
            array_push(out, cad_dual_div(dv_cross(axis, dv_sub(middle, s)), length));
            array_push(out, cad_dual_div(dv_dot(axis, dv_sub(b, a)), length));
            return true;
        }
        case CAD_CONSTRAINT_POINT_ON_OBJECT: {
            if (points->len == 0 || entities->len == 0) return false;
            const DualVec2 p = ev_point(eval, points->items[0], vars);
            const CadSketchEntity *entity = cad_sketch_get_entity(eval->sketch, entities->items[0]);
            if (entity == NULL) return false;
            if (entity->kind == CAD_SKETCH_ENTITY_LINE) {
                DualVec2 s = dv_zero();
                DualVec2 e = dv_zero();
                if (!ev_line(eval, entities->items[0], vars, &s, &e)) return false;
                const DualVec2 d = dv_sub(e, s);
                array_push(out, cad_dual_div(dv_cross(d, dv_sub(p, s)), dv_length(d, soft)));
                return true;
            }
            if (entity->kind == CAD_SKETCH_ENTITY_ELLIPSE) {
                // (HEAD read points[0] unchecked, undefined for an ellipse
                // edited down to no points; that is refused here.)
                if (entity->scalars.len < 3 || entity->points.len == 0) return false;
                const DualVec2 centre = ev_point(eval, entity->points.items[0], vars);
                const CadDual major = ev_scalar(eval, entities->items[0], 0, vars);
                const CadDual minor = ev_scalar(eval, entities->items[0], 1, vars);
                const CadDual rotation = ev_scalar(eval, entities->items[0], 2, vars);
                const double c = cos(rotation.v);
                const double s = sin(rotation.v);
                // The rotation enters through its sine and cosine, whose
                // derivatives are folded in by hand here because the dual
                // arithmetic has no trigonometric functions -- the ellipse
                // is the only residual that needs them.
                CadDual cos_r = dc(c);
                CadDual sin_r = dc(s);
                for (int i = 0; i < CAD_DUAL_MAX_LOCAL; ++i) {
                    cos_r.d[Idx(i)] = -s * rotation.d[Idx(i)];
                    sin_r.d[Idx(i)] = c * rotation.d[Idx(i)];
                }
                const DualVec2 offset = dv_sub(p, centre);
                const CadDual along = cad_dual_add(cad_dual_mul(offset.x, cos_r), cad_dual_mul(offset.y, sin_r));
                const CadDual across = cad_dual_sub(cad_dual_mul(offset.y, cos_r), cad_dual_mul(offset.x, sin_r));
                const CadDual u = cad_dual_div(along, major);
                const CadDual w = cad_dual_div(across, minor);
                // Multiplied back up by the mean radius so the residual
                // is a length rather than a dimensionless number, for the
                // same scaling reason as everything else here.
                array_push(out, cad_dual_mul(cad_dual_sub(cad_dual_add(cad_dual_mul(u, u), cad_dual_mul(w, w)), dc(1.0)),
                                             cad_dual_mul(cad_dual_add(major, minor), dc(0.25))));
                return true;
            }
            DualVec2 centre = dv_zero();
            CadDual radius = dc(0.0);
            if (!ev_circle_like(eval, entities->items[0], vars, &centre, &radius)) return false;
            array_push(out, cad_dual_sub(dv_length(dv_sub(p, centre), soft), radius));
            return true;
        }
        case CAD_CONSTRAINT_TANGENT: {
            if (entities->len < 2) return false;
            const CadSketchEntity *first = cad_sketch_get_entity(eval->sketch, entities->items[0]);
            const CadSketchEntity *second = cad_sketch_get_entity(eval->sketch, entities->items[1]);
            if (first == NULL || second == NULL) return false;
            const bool first_is_line = first->kind == CAD_SKETCH_ENTITY_LINE;
            const bool second_is_line = second->kind == CAD_SKETCH_ENTITY_LINE;
            if (first_is_line && second_is_line) return false;
            if (first_is_line || second_is_line) {
                const CadSketchId line_id = first_is_line ? entities->items[0] : entities->items[1];
                const CadSketchId round_id = first_is_line ? entities->items[1] : entities->items[0];
                DualVec2 s = dv_zero();
                DualVec2 e = dv_zero();
                if (!ev_line(eval, line_id, vars, &s, &e)) return false;
                DualVec2 centre = dv_zero();
                CadDual radius = dc(0.0);
                if (!ev_circle_like(eval, round_id, vars, &centre, &radius)) return false;
                const DualVec2 d = dv_sub(e, s);
                const CadDual distance = cad_dual_div(dv_cross(d, dv_sub(centre, s)), dv_length(d, soft));
                // The squared form, so that tangency on either side of
                // the line satisfies the same equation -- a signed
                // distance would pick a side, and a sketch whose circle
                // happened to start on the other one would be dragged
                // through the line to reach it. Divided back down to a
                // length, which is what the difference of the two
                // squares is over their sum.
                array_push(out, cad_dual_div(cad_dual_sub(cad_dual_mul(distance, distance), cad_dual_mul(radius, radius)),
                                             cad_dual_add(cad_dual_smooth_abs(distance, soft), radius)));
                return true;
            }
            DualVec2 c1 = dv_zero();
            DualVec2 c2 = dv_zero();
            CadDual r1 = dc(0.0);
            CadDual r2 = dc(0.0);
            if (!ev_circle_like(eval, entities->items[0], vars, &c1, &r1)) return false;
            if (!ev_circle_like(eval, entities->items[1], vars, &c2, &r2)) return false;
            const CadDual centre_distance = dv_length(dv_sub(c2, c1), soft);
            // Two circles touch either outside each other or one inside
            // the other, and those are different equations. Which is
            // meant cannot be read off the geometry while the solver is
            // moving it, so it is recorded on the constraint: `value`
            // negative means internal. Deciding it per evaluation instead
            // would let the residual jump between the two as the sketch
            // moved, and the solve would never settle.
            if (constraint->value < 0.0) {
                array_push(out, cad_dual_sub(centre_distance, cad_dual_smooth_abs(cad_dual_sub(r1, r2), soft)));
            } else {
                array_push(out, cad_dual_sub(centre_distance, cad_dual_add(r1, r2)));
            }
            return true;
        }
        case CAD_CONSTRAINT_DISTANCE: {
            if (points->len < 2) return false;
            const DualVec2 a = ev_point(eval, points->items[0], vars);
            const DualVec2 b = ev_point(eval, points->items[1], vars);
            array_push(out, cad_dual_sub(dv_length(dv_sub(b, a), soft), dc(constraint->value)));
            return true;
        }
        case CAD_CONSTRAINT_HORIZONTAL_DISTANCE: {
            if (points->len < 2) return false;
            const DualVec2 a = ev_point(eval, points->items[0], vars);
            const DualVec2 b = ev_point(eval, points->items[1], vars);
            // Signed, which is what a horizontal dimension means: it says
            // where the second point is relative to the first, not merely
            // how far.
            array_push(out, cad_dual_sub(cad_dual_sub(b.x, a.x), dc(constraint->value)));
            return true;
        }
        case CAD_CONSTRAINT_VERTICAL_DISTANCE: {
            if (points->len < 2) return false;
            const DualVec2 a = ev_point(eval, points->items[0], vars);
            const DualVec2 b = ev_point(eval, points->items[1], vars);
            array_push(out, cad_dual_sub(cad_dual_sub(b.y, a.y), dc(constraint->value)));
            return true;
        }
        case CAD_CONSTRAINT_ANGLE: {
            DualVec2 d1 = dv_zero();
            DualVec2 d2 = dv_zero();
            if (!two_lines(eval, entities, vars, &d1, &d2)) return false;
            CadDual angle = cad_dual_sub(cad_dual_atan2(dv_cross(d1, d2), dv_dot(d1, d2)), dc(constraint->value));
            // Brought into (-pi, pi] by subtracting a whole number of
            // turns. The shift is a constant, so it changes the value and
            // not one derivative -- which is what makes this a wrap
            // rather than a different function.
            const double turns = round(angle.v / CAD_TWO_PI);
            angle.v -= turns * CAD_TWO_PI;
            array_push(out, angle);
            return true;
        }
        case CAD_CONSTRAINT_RADIUS: {
            if (entities->len == 0) return false;
            DualVec2 centre = dv_zero();
            CadDual radius = dc(0.0);
            if (!ev_circle_like(eval, entities->items[0], vars, &centre, &radius)) return false;
            array_push(out, cad_dual_sub(radius, dc(constraint->value)));
            return true;
        }
        case CAD_CONSTRAINT_DIAMETER: {
            if (entities->len == 0) return false;
            DualVec2 centre = dv_zero();
            CadDual radius = dc(0.0);
            if (!ev_circle_like(eval, entities->items[0], vars, &centre, &radius)) return false;
            array_push(out, cad_dual_sub(cad_dual_mul(radius, dc(2.0)), dc(constraint->value)));
            return true;
        }
        case CAD_CONSTRAINT_ARC_RADIUS: {
            if (entities->len == 0) return false;
            const CadSketchEntity *entity = cad_sketch_get_entity(eval->sketch, entities->items[0]);
            if (entity == NULL || entity->kind != CAD_SKETCH_ENTITY_ARC || entity->points.len < 3) {
                return false;
            }
            const DualVec2 centre = ev_point(eval, entity->points.items[0], vars);
            const DualVec2 start = ev_point(eval, entity->points.items[1], vars);
            const DualVec2 end = ev_point(eval, entity->points.items[2], vars);
            array_push(out, cad_dual_sub(dv_length(dv_sub(start, centre), soft), dv_length(dv_sub(end, centre), soft)));
            return true;
        }
    }
    return false;
}

static double sketch_scale(const CadSketch *sketch) {
    CadBox3 extent = cad_box3_empty();
    for (size_t i = 0; i < sketch->points.len; ++i) {
        const CadVec2 p = sketch->points.items[i].position;
        cad_box3_expand(&extent, cad_v3(p.x, p.y, 0.0));
    }
    double scale = cad_box3_is_empty(&extent) ? 1.0 : cad_v3_length(cad_box3_extent(&extent));
    for (size_t i = 0; i < sketch->entities.len; ++i) {
        const CadSketchEntity *entity = &sketch->entities.items[i];
        for (size_t k = 0; k < entity->scalars.len; ++k) scale = dmax(scale, fabs(entity->scalars.items[k]));
    }
    return dmax(1.0, scale);
}

static CadSoftening softening_for(const CadSketch *sketch) {
    const double scale = sketch_scale(sketch);
    CadSoftening soft;
    soft.squared = (1e-9 * scale) * (1e-9 * scale);
    return soft;
}

// --- Parameters ----------------------------------------------------------

static void push_owner(CadSketchParameters *p, CadSketchId point, CadSketchId entity, int component) {
    CadSketchParamOwner o;
    o.point = point;
    o.entity = entity;
    o.component = component;
    array_push(&p->owners, o);
}

void cad_sketch_parameters_build(CadSketchParameters *p, const CadSketch *sketch) {
    memset(p, 0, sizeof *p);
    for (size_t i = 0; i < sketch->points.len; ++i) {
        const CadSketchPoint *point = &sketch->points.items[i];
        if (point->fixed) continue;
        array_push(&p->point_ids, point->id);
        array_push(&p->point_slots, p->count);
        push_owner(p, point->id, CAD_NO_SKETCH_ID, 0);
        push_owner(p, point->id, CAD_NO_SKETCH_ID, 1);
        p->count += 2;
    }
    for (size_t i = 0; i < sketch->entities.len; ++i) {
        const CadSketchEntity *entity = &sketch->entities.items[i];
        for (size_t k = 0; k < entity->scalars.len; ++k) {
            if (k < entity->scalar_fixed.len && entity->scalar_fixed.items[k]) continue;
            array_push(&p->scalar_entities, entity->id);
            array_push(&p->scalar_indices, (int)k);
            array_push(&p->scalar_slots, p->count);
            push_owner(p, CAD_NO_SKETCH_ID, entity->id, (int)k);
            ++p->count;
        }
    }
}

void cad_sketch_parameters_free(CadSketchParameters *p) {
    array_free(&p->point_ids);
    array_free(&p->point_slots);
    array_free(&p->scalar_entities);
    array_free(&p->scalar_indices);
    array_free(&p->scalar_slots);
    array_free(&p->owners);
    p->count = 0;
}

#define COPY_ARRAY(dst, src)                                                      \
    do {                                                                          \
        for (size_t i_ = 0; i_ < (src)->len; ++i_) array_push((dst), (src)->items[i_]); \
    } while (0)

void cad_sketch_parameters_copy(CadSketchParameters *dst, const CadSketchParameters *src) {
    memset(dst, 0, sizeof *dst);
    dst->count = src->count;
    COPY_ARRAY(&dst->point_ids, &src->point_ids);
    COPY_ARRAY(&dst->point_slots, &src->point_slots);
    COPY_ARRAY(&dst->scalar_entities, &src->scalar_entities);
    COPY_ARRAY(&dst->scalar_indices, &src->scalar_indices);
    COPY_ARRAY(&dst->scalar_slots, &src->scalar_slots);
    COPY_ARRAY(&dst->owners, &src->owners);
}

int cad_sketch_parameters_point_x(const CadSketchParameters *p, CadSketchId point) {
    for (size_t i = 0; i < p->point_ids.len; ++i) {
        if (p->point_ids.items[i] == point) return p->point_slots.items[i];
    }
    return -1;
}

int cad_sketch_parameters_point_y(const CadSketchParameters *p, CadSketchId point) {
    const int x = cad_sketch_parameters_point_x(p, point);
    return x < 0 ? -1 : x + 1;
}

int cad_sketch_parameters_scalar(const CadSketchParameters *p, CadSketchId entity, int index) {
    for (size_t i = 0; i < p->scalar_slots.len; ++i) {
        if (p->scalar_entities.items[i] == entity && p->scalar_indices.items[i] == index) {
            return p->scalar_slots.items[i];
        }
    }
    return -1;
}

void cad_sketch_parameters_gather(const CadSketchParameters *p, const CadSketch *sketch, CadDoubles *out) {
    array_clear(out);
    for (int i = 0; i < p->count; ++i) array_push(out, 0.0);
    for (size_t i = 0; i < p->point_ids.len; ++i) {
        const CadSketchPoint *point = cad_sketch_get_point(sketch, p->point_ids.items[i]);
        if (point == NULL) continue;
        out->items[Idx(p->point_slots.items[i])] = point->position.x;
        out->items[Idx(p->point_slots.items[i] + 1)] = point->position.y;
    }
    for (size_t i = 0; i < p->scalar_slots.len; ++i) {
        const CadSketchEntity *entity = cad_sketch_get_entity(sketch, p->scalar_entities.items[i]);
        if (entity == NULL) continue;
        out->items[Idx(p->scalar_slots.items[i])] = entity->scalars.items[Idx(p->scalar_indices.items[i])];
    }
}

void cad_sketch_parameters_scatter(const CadSketchParameters *p, const double *values, size_t n, CadSketch *sketch) {
    if ((int)n != p->count) return;
    for (size_t i = 0; i < p->point_ids.len; ++i) {
        CadSketchPoint *point = (CadSketchPoint *)cad_sketch_get_point(sketch, p->point_ids.items[i]);
        if (point == NULL) continue;
        point->position = cad_v2(values[Idx(p->point_slots.items[i])], values[Idx(p->point_slots.items[i] + 1)]);
    }
    for (size_t i = 0; i < p->scalar_slots.len; ++i) {
        CadSketchEntity *entity = (CadSketchEntity *)cad_sketch_get_entity(sketch, p->scalar_entities.items[i]);
        if (entity == NULL) continue;
        entity->scalars.items[Idx(p->scalar_indices.items[i])] = values[Idx(p->scalar_slots.items[i])];
    }
}

// --- Evaluation --------------------------------------------------------

int cad_constraint_residual_count(const CadSketch *sketch, const CadSketchConstraint *constraint) {
    if (!constraint->driving) return 0;
    CadSketchParameters parameters;
    cad_sketch_parameters_build(&parameters, sketch);
    const CadSoftening soft = CAD_SOFTENING_INIT;
    const Evaluator eval = {sketch, &parameters, soft};
    CadLocalVars vars = CAD_LOCAL_VARS_INIT;
    Duals residuals = {NULL, 0, 0};
    const int count = evaluate_one(&eval, constraint, &vars, &residuals) ? (int)residuals.len : 0;
    array_free(&residuals);
    cad_sketch_parameters_free(&parameters);
    return count;
}

typedef struct RowEntry {
    int column;
    double value;
} RowEntry;

typedef struct RowEntries {
    RowEntry *items;
    size_t len, cap;
} RowEntries;

bool cad_evaluate_constraints(const CadSketch *sketch, const CadSketchParameters *parameters, CadDoubles *residuals,
                              CadMatN *jacobian, CadInts *residual_owner, Str *error) {
    if (error != NULL) str_clear(error);
    const Evaluator eval = {sketch, parameters, softening_for(sketch)};

    CadDoubles values = CAD_DOUBLES_INIT;
    CadInts owners = {NULL, 0, 0};
    // Each residual's row: up to CAD_DUAL_MAX_LOCAL (column, partial)
    // entries, flattened, with where each row starts.
    RowEntries entries = {NULL, 0, 0};
    CadInts row_start = {NULL, 0, 0};
    Duals local = {NULL, 0, 0};
    bool ok = true;
    for (size_t c = 0; c < sketch->constraints.len; ++c) {
        const CadSketchConstraint *constraint = &sketch->constraints.items[c];
        if (!constraint->driving) continue;
        CadLocalVars vars = CAD_LOCAL_VARS_INIT;
        if (!evaluate_one(&eval, constraint, &vars, &local)) {
            if (error != NULL) {
                str_appendf(error, "constraint %d does not apply to the geometry it names", constraint->id);
            }
            ok = false;
            break;
        }
        for (size_t i = 0; i < local.len; ++i) {
            const CadDual *residual = &local.items[i];
            array_push(&values, residual->v);
            array_push(&owners, constraint->id);
            array_push(&row_start, (int)entries.len);
            for (int k = 0; k < vars.count; ++k) {
                const RowEntry entry = {vars.column[Idx(k)], residual->d[Idx(k)]};
                array_push(&entries, entry);
            }
        }
    }

    if (ok) {
        if (residuals != NULL) {
            array_clear(residuals);
            for (size_t i = 0; i < values.len; ++i) array_push(residuals, values.items[i]);
        }
        if (residual_owner != NULL) {
            array_clear(residual_owner);
            for (size_t i = 0; i < owners.len; ++i) array_push(residual_owner, owners.items[i]);
        }
        if (jacobian != NULL) {
            const size_t cols = (size_t)imax(1, parameters->count);
            cad_matn_resize(jacobian, values.len, cols);
            for (size_t r = 0; r < row_start.len; ++r) {
                const size_t begin = (size_t)row_start.items[r];
                const size_t end = r + 1 < row_start.len ? (size_t)row_start.items[r + 1] : entries.len;
                for (size_t e = begin; e < end; ++e) {
                    const RowEntry *entry = &entries.items[e];
                    if (entry->column < 0 || entry->column >= parameters->count) continue;
                    // Accumulated, not assigned: a constraint can touch
                    // the same parameter through two of its arguments (a
                    // line told to be tangent to an arc that shares its
                    // endpoint), and the two contributions add.
                    jacobian->a[r * cols + Idx(entry->column)] += entry->value;
                }
            }
        }
    }
    array_free(&values);
    array_free(&owners);
    array_free(&entries);
    array_free(&row_start);
    array_free(&local);
    return ok;
}

void cad_update_reference_dimensions(CadSketch *sketch) {
    for (size_t c = 0; c < sketch->constraints.len; ++c) {
        const CadSketchConstraint *constraint = &sketch->constraints.items[c];
        if (constraint->driving) continue;
        CadSketchConstraint *target = (CadSketchConstraint *)cad_sketch_get_constraint(sketch, constraint->id);
        if (target == NULL) continue;
        const CadSketchPoint *a =
            constraint->points.len > 0 ? cad_sketch_get_point(sketch, constraint->points.items[0]) : NULL;
        const CadSketchPoint *b =
            constraint->points.len > 1 ? cad_sketch_get_point(sketch, constraint->points.items[1]) : NULL;
        switch (constraint->kind) {
            case CAD_CONSTRAINT_DISTANCE:
                if (a != NULL && b != NULL) target->value = cad_v2_length(cad_v2_sub(b->position, a->position));
                break;
            case CAD_CONSTRAINT_HORIZONTAL_DISTANCE:
                if (a != NULL && b != NULL) target->value = b->position.x - a->position.x;
                break;
            case CAD_CONSTRAINT_VERTICAL_DISTANCE:
                if (a != NULL && b != NULL) target->value = b->position.y - a->position.y;
                break;
            case CAD_CONSTRAINT_RADIUS:
                if (constraint->entities.len > 0) {
                    double radius = 0.0;
                    if (cad_sketch_radius(sketch, constraint->entities.items[0], &radius)) target->value = radius;
                }
                break;
            case CAD_CONSTRAINT_DIAMETER:
                if (constraint->entities.len > 0) {
                    double radius = 0.0;
                    if (cad_sketch_radius(sketch, constraint->entities.items[0], &radius)) {
                        target->value = 2.0 * radius;
                    }
                }
                break;
            case CAD_CONSTRAINT_ANGLE: {
                if (constraint->entities.len < 2) break;
                CadVec2 d[2];
                bool have = true;
                for (int k = 0; k < 2 && have; ++k) {
                    const CadSketchEntity *entity = cad_sketch_get_entity(sketch, constraint->entities.items[k]);
                    if (entity == NULL || entity->points.len < 2) {
                        have = false;
                        break;
                    }
                    const CadSketchPoint *s = cad_sketch_get_point(sketch, entity->points.items[0]);
                    const CadSketchPoint *e = cad_sketch_get_point(sketch, entity->points.items[1]);
                    if (s == NULL || e == NULL) {
                        have = false;
                        break;
                    }
                    d[k] = cad_v2_sub(e->position, s->position);
                }
                if (have) target->value = atan2(cad_v2_cross(d[0], d[1]), cad_v2_dot(d[0], d[1]));
                break;
            }
            default:
                break;
        }
    }
}

// --- Solving -----------------------------------------------------------

typedef struct IntLists {
    CadInts *items;
    size_t len, cap;
} IntLists;

static void int_lists_free(IntLists *lists) {
    for (size_t i = 0; i < lists->len; ++i) array_free(&lists->items[i]);
    array_free(lists);
}

// Independent groups of constraints, found by joining every parameter a
// constraint touches. A sketch is very often several unconnected pieces,
// and solving them as one dense block is both slower and worse
// conditioned than solving each on its own.
typedef struct Clustering {
    CadInts parameter_cluster;    // -1 for a parameter no constraint touches
    IntLists cluster_params;      // parameters, per cluster
    IntLists cluster_constraints;
    // Constraints that touch no parameter at all -- every point they
    // name is fixed. They cannot be solved, only checked, and they are
    // exactly how a conflict between two anchors shows up.
    CadInts unsolvable;
} Clustering;

static void clustering_free(Clustering *c) {
    array_free(&c->parameter_cluster);
    int_lists_free(&c->cluster_params);
    int_lists_free(&c->cluster_constraints);
    array_free(&c->unsolvable);
}

static int find_root(CadInts *parent, int x) {
    while (parent->items[Idx(x)] != x) {
        parent->items[Idx(x)] = parent->items[Idx(parent->items[Idx(x)])];
        x = parent->items[Idx(x)];
    }
    return x;
}

static int compare_ints(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = *(const int *)a;
    const int y = *(const int *)b;
    return x < y ? -1 : (y < x ? 1 : 0);
}

static void build_clusters(const CadSketch *sketch, const CadSketchParameters *parameters, Clustering *out) {
    memset(out, 0, sizeof *out);
    const int n = parameters->count;
    CadInts parent = {NULL, 0, 0};
    for (int i = 0; i < n; ++i) array_push(&parent, i);

    const Evaluator eval = {sketch, parameters, softening_for(sketch)};

    IntLists touched = {NULL, 0, 0};
    Duals local = {NULL, 0, 0};
    for (size_t c = 0; c < sketch->constraints.len; ++c) {
        const CadSketchConstraint *constraint = &sketch->constraints.items[c];
        CadInts columns = {NULL, 0, 0};
        if (constraint->driving) {
            CadLocalVars vars = CAD_LOCAL_VARS_INIT;
            if (evaluate_one(&eval, constraint, &vars, &local)) {
                for (int k = 0; k < vars.count; ++k) array_push(&columns, vars.column[Idx(k)]);
            }
        }
        sort_like_std(columns.items, columns.len, sizeof(int), compare_ints, NULL);
        size_t unique = 0;
        for (size_t k = 0; k < columns.len; ++k) {
            if (unique == 0 || columns.items[unique - 1] != columns.items[k]) columns.items[unique++] = columns.items[k];
        }
        columns.len = unique;
        for (size_t k = 1; k < columns.len; ++k) {
            const int ra = find_root(&parent, columns.items[0]);
            const int rb = find_root(&parent, columns.items[k]);
            if (ra != rb) parent.items[Idx(ra)] = rb;
        }
        array_push(&touched, columns);
    }
    array_free(&local);

    for (int i = 0; i < n; ++i) array_push(&out->parameter_cluster, -1);
    // Each root's cluster index, -1 while it has none.
    CadInts root_to_cluster = {NULL, 0, 0};
    for (int i = 0; i < n; ++i) array_push(&root_to_cluster, -1);
    for (size_t c = 0; c < sketch->constraints.len; ++c) {
        if (touched.items[c].len == 0) {
            if (sketch->constraints.items[c].driving) array_push(&out->unsolvable, (int)c);
            continue;
        }
        const int root = find_root(&parent, touched.items[c].items[0]);
        if (root_to_cluster.items[Idx(root)] < 0) {
            root_to_cluster.items[Idx(root)] = (int)out->cluster_params.len;
            const CadInts empty = {NULL, 0, 0};
            array_push(&out->cluster_params, empty);
            array_push(&out->cluster_constraints, empty);
        }
        array_push(&out->cluster_constraints.items[Idx(root_to_cluster.items[Idx(root)])], (int)c);
    }
    for (int i = 0; i < n; ++i) {
        const int cluster = root_to_cluster.items[Idx(find_root(&parent, i))];
        if (cluster < 0) continue;
        out->parameter_cluster.items[Idx(i)] = cluster;
        array_push(&out->cluster_params.items[Idx(cluster)], i);
    }
    array_free(&root_to_cluster);
    int_lists_free(&touched);
    array_free(&parent);
}

// What the residual callback of one cluster's solve needs.
typedef struct ClusterProblem {
    CadSketch *scratch;
    const CadSketchParameters *parameters;
    CadSoftening soft;
    const CadDoubles *all;
    CadDoubles full;
    const CadInts *columns;
    const CadInts *constraint_indices;
    // Each parameter's position in the local vector, -1 when it is not
    // the cluster's.
    CadInts column_to_local;
    size_t residual_count;
    Duals values;
} ClusterProblem;

static void cluster_residual(const double *x, size_t n, CadDoubles *r, CadMatN *j, void *ctx) {
    (void)n;
    ClusterProblem *p = ctx;
    array_clear(&p->full);
    for (size_t i = 0; i < p->all->len; ++i) array_push(&p->full, p->all->items[i]);
    for (size_t k = 0; k < p->columns->len; ++k) p->full.items[Idx(p->columns->items[k])] = x[k];
    cad_sketch_parameters_scatter(p->parameters, p->full.items, p->full.len, p->scratch);
    const Evaluator eval = {p->scratch, p->parameters, p->soft};
    array_clear(r);
    if (j != NULL) cad_matn_resize(j, p->residual_count, p->columns->len);
    size_t row = 0;
    for (size_t c = 0; c < p->constraint_indices->len; ++c) {
        const CadSketchConstraint *constraint = &p->scratch->constraints.items[Idx(p->constraint_indices->items[c])];
        CadLocalVars vars = CAD_LOCAL_VARS_INIT;
        if (!evaluate_one(&eval, constraint, &vars, &p->values)) continue;
        for (size_t i = 0; i < p->values.len; ++i) {
            const CadDual *value = &p->values.items[i];
            array_push(r, value->v);
            if (j != NULL) {
                for (int k = 0; k < vars.count; ++k) {
                    const int column = vars.column[Idx(k)];
                    const int local =
                        column >= 0 && (size_t)column < p->column_to_local.len ? p->column_to_local.items[column] : -1;
                    if (local < 0) continue;
                    j->a[row * j->cols + Idx(local)] += value->d[Idx(k)];
                }
            }
            ++row;
        }
    }
    // std::vector::resize(residual_count, 0.0).
    if (r->len > p->residual_count) r->len = p->residual_count;
    while (r->len < p->residual_count) array_push(r, 0.0);
}

// Solves one cluster with Levenberg-Marquardt, returning its iteration
// count. The residual function evaluates only that cluster's constraints,
// against a scratch copy of the sketch, so nothing outside the cluster is
// touched.
static int solve_cluster(CadSketch *sketch, const CadSketchParameters *parameters, const CadInts *columns,
                         const CadInts *constraint_indices, const CadConstraintSolveOptions *options) {
    CadDoubles all = CAD_DOUBLES_INIT;
    cad_sketch_parameters_gather(parameters, sketch, &all);

    CadDoubles local = CAD_DOUBLES_INIT;
    for (size_t k = 0; k < columns->len; ++k) array_push(&local, all.items[Idx(columns->items[k])]);

    ClusterProblem p;
    memset(&p, 0, sizeof p);
    p.soft = softening_for(sketch);
    p.parameters = parameters;
    p.all = &all;
    p.columns = columns;
    p.constraint_indices = constraint_indices;
    for (int i = 0; i < parameters->count; ++i) array_push(&p.column_to_local, -1);
    // (Later entries win, as std::map::emplace's first one did not -- the
    // columns are distinct, so it is the same map.)
    for (size_t k = 0; k < columns->len; ++k) p.column_to_local.items[Idx(columns->items[k])] = (int)k;

    CadSketch scratch;
    cad_sketch_copy(&scratch, sketch);
    p.scratch = &scratch;
    {
        const Evaluator eval = {&scratch, parameters, p.soft};
        for (size_t c = 0; c < constraint_indices->len; ++c) {
            CadLocalVars vars = CAD_LOCAL_VARS_INIT;
            if (evaluate_one(&eval, &scratch.constraints.items[Idx(constraint_indices->items[c])], &vars, &p.values)) {
                p.residual_count += p.values.len;
            }
        }
    }
    int iterations = 0;
    if (p.residual_count != 0 && columns->len != 0) {
        CadSolveOptions solve_options = CAD_SOLVE_OPTIONS_INIT;
        solve_options.max_iterations = options->max_iterations;
        solve_options.f_tol = options->tolerance * options->tolerance;
        solve_options.x_tol = options->tolerance * 1e-3;
        const CadSolveResult result =
            cad_levenberg_marquardt(cluster_residual, &p, &local, p.residual_count, &solve_options, 1e-3);
        iterations = result.iterations;
        for (size_t k = 0; k < columns->len; ++k) all.items[Idx(columns->items[k])] = local.items[k];
        cad_sketch_parameters_scatter(parameters, all.items, all.len, sketch);
    }
    cad_sketch_free(&scratch);
    array_free(&p.full);
    array_free(&p.column_to_local);
    array_free(&p.values);
    array_free(&all);
    array_free(&local);
    return iterations;
}

static void collect(const bool *flags, size_t n, const CadInts *owners, CadInts *ids) {
    array_clear(ids);
    for (size_t i = 0; i < n; ++i) {
        if (!flags[i]) continue;
        bool seen = false;
        for (size_t k = 0; k < ids->len && !seen; ++k) seen = ids->items[k] == owners->items[i];
        if (!seen) array_push(ids, owners->items[i]);
    }
}

static void set_message(CadSketchDiagnosis *out, const char *message) {
    str_clear(&out->message);
    str_append_cstr(&out->message, message);
}

// The analysis that turns a Jacobian and a residual into an answer a user
// can act on.
static void diagnose(const CadSketch *sketch, const CadSketchParameters *parameters,
                     const CadConstraintSolveOptions *options, CadSketchDiagnosis *out) {
    CadDoubles residuals = CAD_DOUBLES_INIT;
    CadMatN jacobian = CAD_MATN_INIT;
    CadInts owners = {NULL, 0, 0};
    Str error = STR_INIT;
    if (!cad_evaluate_constraints(sketch, parameters, &residuals, &jacobian, &owners, &error)) {
        out->status = CAD_SKETCH_NOT_CONVERGED;
        str_clear(&out->message);
        str_append(&out->message, str_view(&error));
        str_free(&error);
        return;
    }
    str_free(&error);
    const double scale = sketch_scale(sketch);
    const double tolerance = options->tolerance * scale;

    out->parameters = parameters->count;
    out->residuals = (int)residuals.len;
    double norm = 0.0;
    for (size_t i = 0; i < residuals.len; ++i) norm += residuals.items[i] * residuals.items[i];
    out->residual_norm = sqrt(norm);

    if (residuals.len == 0) {
        out->rank = 0;
        out->degrees_of_freedom = out->parameters;
        const size_t n = (size_t)imax(0, out->parameters);
        cad_matn_resize(&out->free_directions, n, n);
        for (size_t i = 0; i < n; ++i) out->free_directions.a[i * n + i] = 1.0;
        out->status = out->parameters > 0 ? CAD_SKETCH_UNDER_CONSTRAINED : CAD_SKETCH_SOLVED;
    } else {
        out->rank = cad_matrix_rank(&jacobian, options->rank_tolerance);
        out->degrees_of_freedom = imax(0, out->parameters - out->rank);
        cad_matn_free(&out->free_directions);
        cad_null_space(&jacobian, &out->free_directions, options->rank_tolerance);

        // Dependencies among the *constraints* live in the left null
        // space: combinations of rows that the parameters cannot
        // distinguish. Each one is either consistent with the residual or
        // not, and that is exactly the difference between a redundant
        // constraint and a conflicting one. Nothing else tells them apart
        // -- both are a rank deficiency, and a rank deficiency on its own
        // is not a complaint.
        CadMatN transposed = CAD_MATN_INIT;
        CadMatN left_null = CAD_MATN_INIT;
        cad_matn_transposed(&jacobian, &transposed);
        cad_null_space(&transposed, &left_null, options->rank_tolerance);
        bool *conflicting = xcalloc(residuals.len, sizeof *conflicting);
        bool *redundant = xcalloc(residuals.len, sizeof *redundant);
        for (size_t row = 0; row < left_null.rows; ++row) {
            const double *y = left_null.a + row * left_null.cols;
            const size_t y_len = left_null.cols;
            double projection = 0.0;
            double largest = 0.0;
            for (size_t i = 0; i < residuals.len && i < y_len; ++i) {
                projection += y[i] * residuals.items[i];
                largest = dmax(largest, fabs(y[i]));
            }
            if (largest <= 0.0) continue;
            const bool inconsistent = fabs(projection) > tolerance;
            for (size_t i = 0; i < residuals.len && i < y_len; ++i) {
                // A row participates in the dependency when its weight in
                // it is a real fraction of the largest, rather than the
                // residue of a rounding error in the decomposition.
                if (fabs(y[i]) < 0.05 * largest) continue;
                if (inconsistent) {
                    conflicting[i] = true;
                } else {
                    redundant[i] = true;
                }
            }
        }
        collect(conflicting, residuals.len, &owners, &out->conflicting);
        collect(redundant, residuals.len, &owners, &out->redundant);
        free(conflicting);
        free(redundant);
        cad_matn_free(&transposed);
        cad_matn_free(&left_null);

        if (out->conflicting.len > 0) {
            out->status = CAD_SKETCH_CONFLICTING;
            set_message(out, "constraints depend on one another and disagree");
        } else if (out->residual_norm > tolerance) {
            out->status = CAD_SKETCH_NOT_CONVERGED;
            set_message(out, "the solver did not reach a solution");
        } else if (out->redundant.len > 0) {
            out->status = CAD_SKETCH_REDUNDANT;
            set_message(out, "constraints depend on one another but agree");
        } else if (out->degrees_of_freedom > 0) {
            out->status = CAD_SKETCH_UNDER_CONSTRAINED;
        } else {
            out->status = CAD_SKETCH_SOLVED;
        }
    }
    array_free(&residuals);
    cad_matn_free(&jacobian);
    array_free(&owners);
}

void cad_sketch_diagnosis_init(CadSketchDiagnosis *d) {
    memset(d, 0, sizeof *d);
    d->status = CAD_SKETCH_NOT_CONVERGED;
    str_init(&d->message);
}

void cad_sketch_diagnosis_free(CadSketchDiagnosis *d) {
    cad_matn_free(&d->free_directions);
    array_free(&d->redundant);
    array_free(&d->conflicting);
    str_free(&d->message);
}

void cad_sketch_diagnosis_copy(CadSketchDiagnosis *dst, const CadSketchDiagnosis *src) {
    *dst = *src;
    dst->free_directions = (CadMatN)CAD_MATN_INIT;
    cad_matn_copy(&dst->free_directions, &src->free_directions);
    dst->redundant = (CadInts){NULL, 0, 0};
    array_resize(&dst->redundant, src->redundant.len);
    if (src->redundant.len) memcpy(dst->redundant.items, src->redundant.items, src->redundant.len * sizeof(int));
    dst->conflicting = (CadInts){NULL, 0, 0};
    array_resize(&dst->conflicting, src->conflicting.len);
    if (src->conflicting.len) memcpy(dst->conflicting.items, src->conflicting.items, src->conflicting.len * sizeof(int));
    dst->message = str_from(str_view(&src->message));
}

static void reset_diagnosis(CadSketchDiagnosis *d) {
    cad_sketch_diagnosis_free(d);
    cad_sketch_diagnosis_init(d);
}

bool cad_diagnose_sketch(const CadSketch *sketch, CadSketchDiagnosis *diagnosis,
                         const CadConstraintSolveOptions *options) {
    reset_diagnosis(diagnosis);
    CadSketchParameters parameters;
    cad_sketch_parameters_build(&parameters, sketch);
    diagnose(sketch, &parameters, options, diagnosis);
    Clustering clustering;
    build_clusters(sketch, &parameters, &clustering);
    diagnosis->clusters = (int)clustering.cluster_params.len;
    clustering_free(&clustering);
    cad_sketch_parameters_free(&parameters);
    return diagnosis->message.len == 0 || diagnosis->status != CAD_SKETCH_NOT_CONVERGED || diagnosis->residuals > 0;
}

bool cad_solve_sketch(CadSketch *sketch, CadSketchDiagnosis *diagnosis, const CadConstraintSolveOptions *options) {
    reset_diagnosis(diagnosis);
    CadSketchParameters parameters;
    cad_sketch_parameters_build(&parameters, sketch);
    // A first evaluation, purely to report a constraint that names
    // geometry it cannot apply to before anything is moved.
    if (!cad_evaluate_constraints(sketch, &parameters, NULL, NULL, NULL, &diagnosis->message)) {
        diagnosis->status = CAD_SKETCH_NOT_CONVERGED;
        cad_sketch_parameters_free(&parameters);
        return false;
    }

    Clustering clustering;
    build_clusters(sketch, &parameters, &clustering);
    diagnosis->clusters = (int)clustering.cluster_params.len;
    int iterations = 0;
    if (options->decompose) {
        for (size_t c = 0; c < clustering.cluster_params.len; ++c) {
            const int it = solve_cluster(sketch, &parameters, &clustering.cluster_params.items[c],
                                         &clustering.cluster_constraints.items[c], options);
            iterations = imax(iterations, it);
        }
    } else {
        CadInts columns = {NULL, 0, 0};
        for (int i = 0; i < parameters.count; ++i) array_push(&columns, i);
        CadInts all_constraints = {NULL, 0, 0};
        for (size_t i = 0; i < sketch->constraints.len; ++i) {
            if (sketch->constraints.items[i].driving) array_push(&all_constraints, (int)i);
        }
        iterations = solve_cluster(sketch, &parameters, &columns, &all_constraints, options);
        array_free(&columns);
        array_free(&all_constraints);
    }

    cad_update_reference_dimensions(sketch);
    diagnose(sketch, &parameters, options, diagnosis);
    diagnosis->clusters = (int)clustering.cluster_params.len;
    diagnosis->iterations = iterations;
    clustering_free(&clustering);
    cad_sketch_parameters_free(&parameters);
    return true;
}

bool cad_drag_point(CadSketch *sketch, CadSketchId point_id, CadVec2 target, CadSketchDiagnosis *diagnosis,
                    const CadConstraintSolveOptions *options) {
    reset_diagnosis(diagnosis);
    if (cad_sketch_get_point(sketch, point_id) == NULL) {
        set_message(diagnosis, "no such point");
        return false;
    }
    CadSketchParameters parameters;
    cad_sketch_parameters_build(&parameters, sketch);
    const int px = cad_sketch_parameters_point_x(&parameters, point_id);
    const int py = cad_sketch_parameters_point_y(&parameters, point_id);

    // The point is moved along the directions the sketch is actually free
    // to move in, not pinned to the pointer.
    //
    // Pinning is the obvious implementation and it is wrong. A rectangle
    // with a dimensioned width, dragged sideways by a corner, has no
    // solution with that corner where the pointer is -- so a pinned solve
    // reports a conflict and the whole drag is refused, including the
    // vertical part of it that was perfectly possible. What a user means
    // by dragging is "go as far toward here as you can", and the set of
    // directions that can be gone in is exactly the null space of the
    // constraint Jacobian: the same basis Part D.3 reports as drag
    // handles. Projecting the requested motion onto it and then
    // re-solving to clean up the second-order drift converges on the
    // reachable point closest to the pointer, and it falls out to doing
    // nothing at all when the sketch is fully constrained.
    int iterations = 0;
    CadDoubles x = CAD_DOUBLES_INIT;
    CadDoubles motion = CAD_DOUBLES_INIT;
    CadMatN jacobian = CAD_MATN_INIT;
    CadMatN free_directions = CAD_MATN_INIT;
    Str error = STR_INIT;
    bool failed = false;
    if (px >= 0 && py >= 0) {
        for (int step = 0; step < 16; ++step) {
            cad_sketch_parameters_gather(&parameters, sketch, &x);
            const CadVec2 current = cad_v2(x.items[Idx(px)], x.items[Idx(py)]);
            const CadVec2 wanted = cad_v2_sub(target, current);
            const double scale = sketch_scale(sketch);
            if (cad_v2_length(wanted) <= options->tolerance * scale) break;

            if (!cad_evaluate_constraints(sketch, &parameters, NULL, &jacobian, NULL, &error)) {
                str_clear(&diagnosis->message);
                str_append(&diagnosis->message, str_view(&error));
                failed = true;
                break;
            }
            if (jacobian.rows == 0) {
                // Nothing constrains anything: the point simply goes
                // where it was asked to.
                x.items[Idx(px)] = target.x;
                x.items[Idx(py)] = target.y;
                cad_sketch_parameters_scatter(&parameters, x.items, x.len, sketch);
                break;
            }
            cad_matn_free(&free_directions);
            cad_null_space(&jacobian, &free_directions, options->rank_tolerance);
            // The combination of free directions that moves *this point*
            // as close to the pointer as possible, and moves the rest of
            // the sketch as little as possible while doing it.
            //
            // Simply projecting the requested motion onto each direction
            // and adding the results is the tempting shortcut and it
            // under-shoots, badly. A rectangle's height direction moves
            // two corners together, so each unit of it moves the dragged
            // corner by only 1/sqrt(2); the projection then delivers half
            // the requested motion per step, and sixteen steps still
            // leave the corner a measurable distance from the pointer.
            // What is wanted is a least-squares fit in the two
            // coordinates of the dragged point, whose normal equations
            // are 2x2 however many free directions there are.
            const size_t modes = free_directions.rows;
            const size_t width = free_directions.cols;
            double g00 = 0.0;
            double g01 = 0.0;
            double g11 = 0.0;
            for (size_t m = 0; m < modes; ++m) {
                const double *direction = free_directions.a + m * width;
                const double mx = direction[Idx(px)];
                const double my = direction[Idx(py)];
                g00 += mx * mx;
                g01 += mx * my;
                g11 += my * my;
            }
            // Inverted through its eigenvalues, with the directions the
            // point genuinely cannot move in dropped rather than divided
            // by. Those are not an error: a corner on a dimensioned edge
            // cannot move along it, and the answer is to move in the
            // other direction only.
            const double trace = g00 + g11;
            const double determinant = g00 * g11 - g01 * g01;
            const double gap = sqrt(dmax(0.0, trace * trace - 4.0 * determinant));
            const double eigen[2] = {0.5 * (trace + gap), 0.5 * (trace - gap)};
            CadVec2 axes[2];
            if (fabs(g01) > 1e-300) {
                for (int k = 0; k < 2; ++k) {
                    axes[k] = cad_v2(eigen[k] - g11, g01);
                    const double length = cad_v2_length(axes[k]);
                    axes[k] = (length > 0.0) ? cad_v2_div(axes[k], length) : cad_v2(1.0, 0.0);
                }
            } else {
                axes[0] = (g00 >= g11) ? cad_v2(1.0, 0.0) : cad_v2(0.0, 1.0);
                axes[1] = (g00 >= g11) ? cad_v2(0.0, 1.0) : cad_v2(1.0, 0.0);
            }
            const double cutoff = dmax(trace, 1.0) * 1e-12;
            CadVec2 weights = cad_v2(0.0, 0.0);
            for (int k = 0; k < 2; ++k) {
                if (eigen[k] <= cutoff) continue;
                weights = cad_v2_add(weights, cad_v2_scale(axes[k], cad_v2_dot(axes[k], wanted) / eigen[k]));
            }
            array_clear(&motion);
            for (size_t i = 0; i < x.len; ++i) array_push(&motion, 0.0);
            for (size_t m = 0; m < modes; ++m) {
                const double *direction = free_directions.a + m * width;
                const double coefficient = direction[Idx(px)] * weights.x + direction[Idx(py)] * weights.y;
                for (size_t i = 0; i < motion.len; ++i) motion.items[i] += coefficient * direction[i];
            }
            const CadVec2 achieved = cad_v2(motion.items[Idx(px)], motion.items[Idx(py)]);
            if (cad_v2_length(achieved) <= options->tolerance * scale) break;
            for (size_t i = 0; i < x.len; ++i) x.items[i] += motion.items[i];
            cad_sketch_parameters_scatter(&parameters, x.items, x.len, sketch);

            // The projection is linear and the constraints are not, so
            // the step lands slightly off the solution set; re-solving
            // puts it back on, near where it landed rather than somewhere
            // else entirely, which is what makes the drag continuous.
            CadSketchDiagnosis inner;
            cad_sketch_diagnosis_init(&inner);
            cad_solve_sketch(sketch, &inner, options);
            iterations += inner.iterations;
            const bool conflicting = inner.status == CAD_SKETCH_CONFLICTING;
            cad_sketch_diagnosis_free(&inner);
            if (conflicting) break;
        }
    }
    array_free(&x);
    array_free(&motion);
    cad_matn_free(&jacobian);
    cad_matn_free(&free_directions);
    str_free(&error);
    cad_sketch_parameters_free(&parameters);
    if (failed) return false;

    const bool ok = cad_diagnose_sketch(sketch, diagnosis, options);
    diagnosis->iterations = iterations;
    return ok;
}
