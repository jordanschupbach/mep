// STEP entities onto the B-rep (Part F.2).
//
// Everything hard about STEP is here rather than in the parser. The file
// parses; what it then says is a question of which of several hundred
// entity types it used, in which of several allowed spellings, with which
// conventions about orientation -- and the conventions are where the real
// work is. Three of them are worth knowing before reading any of this:
//
//   AN EDGE HAS TWO ORIENTATIONS AND THEY MULTIPLY. An EDGE_CURVE carries
//   a sense against its own curve; an ORIENTED_EDGE carries another
//   against the EDGE_CURVE. A loop traverses the edge forwards only when
//   the two agree, and a reader that honours one and forgets the other
//   produces faces whose boundaries run backwards -- which validates
//   structurally and tessellates inside out.
//
//   A FACE HAS ITS OWN. ADVANCED_FACE's same_sense says whether the
//   face's outward normal is the surface's own, which is exactly the
//   Orientation this kernel stores on a Face, and a FACE_BOUND carries
//   yet another orientation on top of the loop inside it.
//
//   PARAMETERS ARE NOT NORMALISED. A STEP circle is parameterised by
//   angle in degrees if the file says so, a B-spline by whatever knots it
//   was given, and a trimmed curve by either parameters or points. The
//   edge's range has to be worked out from the vertices rather than
//   assumed, because the two disagree often enough in real files that
//   assuming is how a reader ends up with edges that run the long way
//   round.
//
// HOSTILE FILES. A knot multiplicity is a 64-bit count, so a corrupt one
// could ask for more knots than memory holds; the knots stop (and the
// curve is refused) once there are more than the control points can use,
// which is exactly when the NURBS would be refused anyway. A periodic
// edge's start is brought into its curve's domain a turn at a time, at
// most a million turns.

#include "cad_pcurve.h"
#include "cad_step.h"
#include "cad_validate.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"

// Turns a periodic edge's start may be moved to land in its domain.
#define kMaxTurns (1 << 20)

static uint64_t key(int id) { return (uint64_t)(int64_t)id; }

// What (int)v gave on x86-64 (cvttsd2si) where the conversion is
// undefined: INT_MIN for NaN and anything out of range.
static int x86_double_to_int(double v) {
    if (!(v > -2147483649.0 && v < 2147483648.0)) return INT_MIN;
    return (int)v;
}

// --- Reading arguments ---------------------------------------------------

typedef struct Reader {
    const CadStepFile *file;
    CadModel *model;
    CadStepReadReport *report;
    const CadStepReadOptions *options;
    StrMap unsupported;  // type -> count
    IntMap curves;
    IntMap surfaces;
    IntMap vertices;
    IntMap edges;
    // An EDGE_CURVE's sense, kept so that an ORIENTED_EDGE can multiply
    // the two together. See the note at the top of the file.
    IntMap edge_sense;
} Reader;

static const CadStepEntity *resolve(const Reader *r, const CadStepValue *value) {
    return value != NULL && value->kind == CAD_STEP_REFERENCE ? cad_step_file_get(r->file, value->reference) : NULL;
}

// Argument `index`, or NULL (as HEAD's default StepValue, which resolves
// to nothing).
static const CadStepValue *argument_at(const CadStepEntity *entity, size_t index) {
    return index < entity->arguments.len ? &entity->arguments.items[index] : NULL;
}

static double number(const CadStepEntity *entity, size_t index, double fallback) {
    const CadStepValue *value = argument_at(entity, index);
    if (value == NULL || !cad_step_value_is_number(value)) return fallback;
    return cad_step_value_as_double(value);
}

static bool flag(const CadStepEntity *entity, size_t index, bool fallback) {
    const CadStepValue *value = argument_at(entity, index);
    if (value == NULL || value->kind != CAD_STEP_ENUMERATION) return fallback;
    return sv_eq_cstr(str_view(&value->text), "T");
}

static bool is_list(const CadStepValue *value) { return value != NULL && value->kind == CAD_STEP_LIST; }

// The sub-record of a complex instance with this type, or the entity
// itself when it is simple and matches.
static const CadStepEntity *part(const CadStepEntity *entity, const char *type) {
    if (!cad_step_entity_is_complex(entity)) return sv_eq_cstr(str_view(&entity->type), type) ? entity : NULL;
    for (size_t i = 0; i < entity->parts.len; ++i) {
        if (sv_eq_cstr(str_view(&entity->parts.items[i].type), type)) return &entity->parts.items[i];
    }
    return NULL;
}

// --- The reader ----------------------------------------------------------

static void unsupported(Reader *r, const CadStepEntity *entity) {
    ++*(int *)strmap_put(&r->unsupported, str_view(&entity->type), NULL);
}

static void warn(Reader *r, StrView message) {
    if (r->report->warnings.len < 64) strlist_push(&r->report->warnings, message);
}

static void warn_entity(Reader *r, const char *before, int id, const char *after) {
    if (r->report->warnings.len >= 64) return;
    Str message = STR_INIT;
    str_appendf(&message, "%s%d%s", before, id, after);
    strlist_push(&r->report->warnings, str_view(&message));
    str_free(&message);
}

static void read_items3(const CadStepValue *list, CadVec3 *out) {
    const CadStepValues *items = &list->items;
    out->x = items->len > 0 ? cad_step_value_as_double(&items->items[0]) : 0.0;
    out->y = items->len > 1 ? cad_step_value_as_double(&items->items[1]) : 0.0;
    out->z = items->len > 2 ? cad_step_value_as_double(&items->items[2]) : 0.0;
}

static bool read_point(const CadStepEntity *entity, CadVec3 *out) {
    const CadStepEntity *record = part(entity, "CARTESIAN_POINT");
    if (record == NULL) return false;
    const CadStepValue *coordinates = argument_at(record, 1);
    if (!is_list(coordinates)) return false;
    read_items3(coordinates, out);
    return true;
}

static bool read_direction(const CadStepEntity *entity, CadVec3 *out) {
    const CadStepEntity *record = part(entity, "DIRECTION");
    if (record == NULL) return false;
    const CadStepValue *ratios = argument_at(record, 1);
    if (!is_list(ratios)) return false;
    read_items3(ratios, out);
    return cad_v3_length(*out) > 0.0;
}

// AXIS2_PLACEMENT_3D: a location, an axis (local z) and a reference
// direction (local x). Both directions are optional in the schema and
// routinely absent in real files, which is why the defaults are here
// rather than at each call site.
static bool read_placement(const Reader *r, const CadStepEntity *entity, CadVec3 *origin, CadVec3 *axis,
                           CadVec3 *ref) {
    const CadStepEntity *record = part(entity, "AXIS2_PLACEMENT_3D");
    if (record == NULL) return false;
    const CadStepEntity *location = resolve(r, argument_at(record, 1));
    if (location == NULL || !read_point(location, origin)) return false;
    *axis = cad_v3(0.0, 0.0, 1.0);
    *ref = cad_v3(1.0, 0.0, 0.0);
    if (record->arguments.len > 2) {
        const CadStepEntity *z = resolve(r, &record->arguments.items[2]);
        if (z != NULL) read_direction(z, axis);
    }
    if (record->arguments.len > 3) {
        const CadStepEntity *x = resolve(r, &record->arguments.items[3]);
        if (x != NULL) read_direction(x, ref);
    }
    *axis = cad_v3_normalized(*axis);
    // The reference direction is only a hint: the schema says the local x
    // is its component perpendicular to the axis, and files exist where
    // the two are not perpendicular to begin with.
    const CadVec3 projected = cad_v3_sub(*ref, cad_v3_scale(*axis, cad_v3_dot(*axis, *ref)));
    *ref = cad_v3_length_squared(projected) > 0.0 ? cad_v3_normalized(projected) : cad_vec3_any_perpendicular(*axis);
    return true;
}

// The knots given as distinct values with multiplicities, flattened.
// False when the lists are missing or wrong, or (see the top of the file)
// when they hold more than `limit` knots.
static bool knots_from(const CadStepValue *multiplicities, const CadStepValue *values, size_t limit, CadDoubles *out) {
    if (multiplicities == NULL || values == NULL) return false;
    if (!is_list(multiplicities) || !is_list(values)) return false;
    for (size_t i = 0; i < values->items.len && i < multiplicities->items.len; ++i) {
        const long long count = multiplicities->items.items[i].integer;
        for (long long k = 0; k < count; ++k) {
            if (out->len >= limit) return false;
            array_push(out, cad_step_value_as_double(&values->items.items[i]));
        }
    }
    return true;
}

// The most knots a NURBS of this degree over `count` control points can
// take, plus one: anything longer fails the knot count. 0 when no knot
// vector would do (the degree is below 1 or needs more control points).
static size_t knot_limit(int degree, size_t count) {
    if (degree < 1 || (size_t)degree >= count) return 0;
    return count + (size_t)degree + 2;
}

static bool nurbs_curve_from(Reader *r, const CadStepEntity *entity, CadCurve3 *out) {
    const CadStepEntity *with_knots = part(entity, "B_SPLINE_CURVE_WITH_KNOTS");
    const CadStepEntity *base = part(entity, "B_SPLINE_CURVE");
    if (with_knots == NULL) return false;
    if (base == NULL) base = with_knots;

    const int degree = x86_double_to_int(number(base, 0, 3));
    const CadStepValue *control = argument_at(base, 1);
    if (!is_list(control)) return false;

    bool ok = false;
    CadVec4s points = {NULL, 0, 0};
    CadDoubles knots = {NULL, 0, 0};
    for (size_t i = 0; i < control->items.len; ++i) {
        const CadStepEntity *p = resolve(r, &control->items.items[i]);
        CadVec3 position;
        if (p == NULL || !read_point(p, &position)) goto done;
        const CadVec4 point = {position.x, position.y, position.z, 1.0};
        array_push(&points, point);
    }

    // Rational curves arrive as a complex instance with a
    // RATIONAL_B_SPLINE_CURVE part carrying the weights. Control points
    // are stored weighted here, so the weights are multiplied in.
    {
        const CadStepEntity *rational = part(entity, "RATIONAL_B_SPLINE_CURVE");
        if (rational != NULL) {
            const CadStepValue *weights = argument_at(rational, 0);
            if (is_list(weights)) {
                for (size_t i = 0; i < points.len && i < weights->items.len; ++i) {
                    const double w = cad_step_value_as_double(&weights->items.items[i]);
                    const CadVec4 weighted = {points.items[i].x * w, points.items[i].y * w, points.items[i].z * w, w};
                    points.items[i] = weighted;
                }
            }
        }
    }

    // The knots are given as distinct values with multiplicities, which
    // is a better representation than the flat vector and is not the one
    // anything else here uses.
    {
        const CadStepValue *multiplicities = argument_at(with_knots, 5);
        const CadStepValue *values = argument_at(with_knots, 6);
        if (multiplicities == NULL || values == NULL) {
            // The argument positions differ between the simple and complex
            // spellings; in the complex one B_SPLINE_CURVE_WITH_KNOTS carries
            // only its own three.
            multiplicities = argument_at(with_knots, 0);
            values = argument_at(with_knots, 1);
            if (multiplicities == NULL || values == NULL) goto done;
        }
        if (!is_list(multiplicities) || !is_list(values)) goto done;
        const size_t limit = knot_limit(degree, points.len);
        if (limit == 0 || !knots_from(multiplicities, values, limit, &knots)) goto done;
    }

    {
        Str error = STR_INIT;
        ok = cad_nurbs_curve3_create(degree, knots.items, knots.len, points.items, points.len, out, &error);
        str_free(&error);
    }
done:
    free(points.items);
    free(knots.items);
    return ok;
}

static bool nurbs_surface_from(Reader *r, const CadStepEntity *entity, CadSurface *out) {
    const CadStepEntity *with_knots = part(entity, "B_SPLINE_SURFACE_WITH_KNOTS");
    const CadStepEntity *base = part(entity, "B_SPLINE_SURFACE");
    if (with_knots == NULL) return false;
    if (base == NULL) base = with_knots;

    const int degree_u = x86_double_to_int(number(base, 0, 3));
    const int degree_v = x86_double_to_int(number(base, 1, 3));
    const CadStepValue *grid = argument_at(base, 2);
    if (!is_list(grid)) return false;

    // STEP stores the grid as a list of u-rows, each a list over v.
    const int count_u = (int)grid->items.len;
    if (count_u == 0 || grid->items.items[0].kind != CAD_STEP_LIST) return false;
    const int count_v = (int)grid->items.items[0].items.len;
    bool ok = false;
    CadVec4s control = {NULL, 0, 0};
    CadDoubles knots_u = {NULL, 0, 0};
    CadDoubles knots_v = {NULL, 0, 0};
    for (size_t i = 0; i < grid->items.len; ++i) {
        const CadStepValue *row = &grid->items.items[i];
        if ((int)row->items.len != count_v) goto done;
        for (size_t j = 0; j < row->items.len; ++j) {
            const CadStepEntity *p = resolve(r, &row->items.items[j]);
            CadVec3 position;
            if (p == NULL || !read_point(p, &position)) goto done;
            const CadVec4 point = {position.x, position.y, position.z, 1.0};
            array_push(&control, point);
        }
    }
    {
        const CadStepEntity *rational = part(entity, "RATIONAL_B_SPLINE_SURFACE");
        if (rational != NULL) {
            const CadStepValue *weights = argument_at(rational, 0);
            if (is_list(weights)) {
                size_t at = 0;
                for (size_t i = 0; i < weights->items.len; ++i) {
                    const CadStepValue *row = &weights->items.items[i];
                    for (size_t j = 0; j < row->items.len; ++j) {
                        if (at >= control.len) break;
                        const double weight = cad_step_value_as_double(&row->items.items[j]);
                        const CadVec4 weighted = {control.items[at].x * weight, control.items[at].y * weight,
                                                  control.items[at].z * weight, weight};
                        control.items[at] = weighted;
                        ++at;
                    }
                }
            }
        }
    }

    {
        const CadStepValue *mult_u = argument_at(with_knots, 7);
        const CadStepValue *mult_v = argument_at(with_knots, 8);
        const CadStepValue *knots_u_values = argument_at(with_knots, 9);
        const CadStepValue *knots_v_values = argument_at(with_knots, 10);
        const bool simple = mult_u != NULL && mult_v != NULL && knots_u_values != NULL && knots_v_values != NULL;
        if (!simple) {
            mult_u = argument_at(with_knots, 0);
            mult_v = argument_at(with_knots, 1);
            knots_u_values = argument_at(with_knots, 2);
            knots_v_values = argument_at(with_knots, 3);
            if (mult_u == NULL || mult_v == NULL || knots_u_values == NULL || knots_v_values == NULL) goto done;
        }
        const size_t limit_u = knot_limit(degree_u, (size_t)count_u);
        const size_t limit_v = knot_limit(degree_v, (size_t)count_v);
        if (limit_u == 0 || limit_v == 0) goto done;
        if (!knots_from(mult_u, knots_u_values, limit_u, &knots_u)) goto done;
        if (!knots_from(mult_v, knots_v_values, limit_v, &knots_v)) goto done;
    }

    {
        Str error = STR_INIT;
        ok = cad_nurbs_surface_create(degree_u, degree_v, knots_u.items, knots_u.len, knots_v.items, knots_v.len,
                                      control.items, control.len, count_u, count_v, out, &error);
        str_free(&error);
    }
done:
    free(control.items);
    free(knots_u.items);
    free(knots_v.items);
    return ok;
}

static int read_curve(Reader *r, const CadStepEntity *entity) {
    const int *found = (const int *)intmap_get(&r->curves, key(entity->id));
    if (found != NULL) return *found;
    int index = -1;
    bool have = false;
    CadCurve3 curve;

    const CadStepEntity *record = NULL;
    if ((record = part(entity, "LINE")) != NULL) {
        const CadStepEntity *origin = resolve(r, argument_at(record, 1));
        const CadStepEntity *vector = resolve(r, argument_at(record, 2));
        CadVec3 point = cad_v3(0.0, 0.0, 0.0);
        CadVec3 direction = cad_v3(1.0, 0.0, 0.0);
        double magnitude = 1.0;
        if (origin != NULL && read_point(origin, &point) && vector != NULL) {
            const CadStepEntity *vec = part(vector, "VECTOR");
            if (vec != NULL) {
                const CadStepEntity *d = resolve(r, argument_at(vec, 1));
                if (d != NULL) read_direction(d, &direction);
                magnitude = number(vec, 2, 1.0);
            }
            curve = cad_line3_make(point, cad_v3_scale(cad_v3_normalized(direction), magnitude), -1e6, 1e6);
            have = true;
        }
    } else if ((record = part(entity, "CIRCLE")) != NULL) {
        const CadStepEntity *placement = resolve(r, argument_at(record, 1));
        CadVec3 origin = cad_v3(0.0, 0.0, 0.0);
        CadVec3 axis = cad_v3(0.0, 0.0, 0.0);
        CadVec3 ref = cad_v3(0.0, 0.0, 0.0);
        if (placement != NULL && read_placement(r, placement, &origin, &axis, &ref)) {
            curve = cad_circle3_make(origin, ref, cad_v3_cross(axis, ref), number(record, 2, 1.0), 0.0, CAD_TWO_PI);
            have = true;
        }
    } else if ((record = part(entity, "ELLIPSE")) != NULL) {
        const CadStepEntity *placement = resolve(r, argument_at(record, 1));
        CadVec3 origin = cad_v3(0.0, 0.0, 0.0);
        CadVec3 axis = cad_v3(0.0, 0.0, 0.0);
        CadVec3 ref = cad_v3(0.0, 0.0, 0.0);
        if (placement != NULL && read_placement(r, placement, &origin, &axis, &ref)) {
            curve = cad_ellipse3_make(origin, ref, cad_v3_cross(axis, ref), number(record, 2, 1.0),
                                      number(record, 3, 1.0), 0.0, CAD_TWO_PI);
            have = true;
        }
    } else if (part(entity, "B_SPLINE_CURVE_WITH_KNOTS") != NULL) {
        have = nurbs_curve_from(r, entity, &curve);
    }

    if (have) {
        index = cad_model_add_curve(r->model, curve);
    } else {
        unsupported(r, entity);
    }
    *(int *)intmap_put(&r->curves, key(entity->id), NULL) = index;
    return index;
}

static int read_surface(Reader *r, const CadStepEntity *entity) {
    const int *found = (const int *)intmap_get(&r->surfaces, key(entity->id));
    if (found != NULL) return *found;
    int index = -1;
    bool have = false;
    CadSurface surface;
    CadVec3 origin = cad_v3(0.0, 0.0, 0.0);
    CadVec3 axis = cad_v3(0.0, 0.0, 0.0);
    CadVec3 ref = cad_v3(0.0, 0.0, 0.0);

    // One `record`, assigned in turn: declaring it in each branch would
    // shadow the one before it, which this build treats as an error --
    // rightly, since a shadowed pointer in a chain like this is how the
    // wrong entity ends up being read.
    const CadStepEntity *record = NULL;
    if ((record = part(entity, "PLANE")) != NULL) {
        const CadStepEntity *placement = resolve(r, argument_at(record, 1));
        if (placement != NULL && read_placement(r, placement, &origin, &axis, &ref)) {
            // The plane's own u and v are the placement's x and y, and a
            // generous domain: the face's bounds decide what is actually
            // used, and a domain trimmed to nothing loses p-curves.
            surface = cad_plane_surface_make(origin, ref, cad_v3_cross(axis, ref), -1e5, 1e5, -1e5, 1e5);
            have = true;
        }
    } else if ((record = part(entity, "CYLINDRICAL_SURFACE")) != NULL) {
        const CadStepEntity *placement = resolve(r, argument_at(record, 1));
        if (placement != NULL && read_placement(r, placement, &origin, &axis, &ref)) {
            surface = cad_cylinder_surface_make(origin, ref, axis, number(record, 2, 1.0), 0.0, CAD_TWO_PI, -1e5, 1e5);
            have = true;
        }
    } else if ((record = part(entity, "CONICAL_SURFACE")) != NULL) {
        const CadStepEntity *placement = resolve(r, argument_at(record, 1));
        if (placement != NULL && read_placement(r, placement, &origin, &axis, &ref)) {
            // STEP gives the radius at the placement's plane and the half
            // angle; this kernel's cone is written from its apex.
            const double radius = number(record, 2, 1.0);
            const double half_angle = number(record, 3, 0.25 * CAD_PI);
            const double to_apex = fabs(tan(half_angle)) > 1e-12 ? radius / tan(half_angle) : 0.0;
            surface = cad_cone_surface_make(cad_v3_sub(origin, cad_v3_scale(axis, to_apex)), ref, axis, half_angle,
                                            0.0, CAD_TWO_PI, 0.0, 1e5);
            have = true;
        }
    } else if ((record = part(entity, "SPHERICAL_SURFACE")) != NULL) {
        const CadStepEntity *placement = resolve(r, argument_at(record, 1));
        if (placement != NULL && read_placement(r, placement, &origin, &axis, &ref)) {
            surface = cad_sphere_surface_make(origin, number(record, 2, 1.0), ref, axis, 0.0, CAD_TWO_PI, -CAD_HALF_PI,
                                              CAD_HALF_PI);
            have = true;
        }
    } else if ((record = part(entity, "TOROIDAL_SURFACE")) != NULL) {
        const CadStepEntity *placement = resolve(r, argument_at(record, 1));
        if (placement != NULL && read_placement(r, placement, &origin, &axis, &ref)) {
            surface = cad_torus_surface_make(origin, ref, axis, number(record, 2, 2.0), number(record, 3, 1.0), 0.0,
                                             CAD_TWO_PI, 0.0, CAD_TWO_PI);
            have = true;
        }
    } else if (part(entity, "B_SPLINE_SURFACE_WITH_KNOTS") != NULL) {
        have = nurbs_surface_from(r, entity, &surface);
    }

    if (have) {
        index = cad_model_add_surface(r->model, surface);
    } else {
        unsupported(r, entity);
    }
    *(int *)intmap_put(&r->surfaces, key(entity->id), NULL) = index;
    return index;
}

static CadEntityId read_vertex(Reader *r, const CadStepEntity *entity) {
    const CadEntityId *found = (const CadEntityId *)intmap_get(&r->vertices, key(entity->id));
    if (found != NULL) return *found;
    CadEntityId id = CAD_NO_ENTITY;
    const CadStepEntity *record = part(entity, "VERTEX_POINT");
    if (record != NULL) {
        const CadStepEntity *point = resolve(r, argument_at(record, 1));
        CadVec3 position = cad_v3(0.0, 0.0, 0.0);
        if (point != NULL && read_point(point, &position)) id = cad_model_add_vertex(r->model, position, 1e-7);
    }
    if (id == CAD_NO_ENTITY) unsupported(r, entity);
    *(CadEntityId *)intmap_put(&r->vertices, key(entity->id), NULL) = id;
    return id;
}

static CadEntityId read_edge(Reader *r, const CadStepEntity *entity) {
    const CadEntityId *found = (const CadEntityId *)intmap_get(&r->edges, key(entity->id));
    if (found != NULL) return *found;
    CadEntityId id = CAD_NO_ENTITY;
    const CadStepEntity *record = part(entity, "EDGE_CURVE");
    if (record != NULL && record->arguments.len >= 5) {
        const CadStepEntity *start = resolve(r, &record->arguments.items[1]);
        const CadStepEntity *end = resolve(r, &record->arguments.items[2]);
        const CadStepEntity *geometry = resolve(r, &record->arguments.items[3]);
        const bool same_sense = flag(record, 4, true);
        if (start != NULL && end != NULL && geometry != NULL) {
            const CadEntityId a = read_vertex(r, start);
            const CadEntityId b = read_vertex(r, end);
            const int curve = read_curve(r, geometry);
            if (a != CAD_NO_ENTITY && b != CAD_NO_ENTITY && curve >= 0) {
                // The parameter range comes from the vertices, not from
                // the file: a STEP edge carries no range of its own, and
                // working it out from the geometry is the only way to get
                // an arc that runs the short way round when it should.
                const CadCurve3 *c = cad_model_curve_at(r->model, curve);
                double lo = 0.0;
                double hi = 1.0;
                cad_curve3_domain(c, &lo, &hi);
                double t_start = lo;
                double t_end = hi;
                CadVec3 hit;
                const CadTolerance tolerance = CAD_TOLERANCE_INIT;
                cad_curve3_closest_point(c, cad_model_vertex(r->model, a)->point, &t_start, &hit, &tolerance, 64);
                cad_curve3_closest_point(c, cad_model_vertex(r->model, b)->point, &t_end, &hit, &tolerance, 64);
                const bool periodic = c->kind == CAD_CURVE_CIRCLE || c->kind == CAD_CURVE_ELLIPSE;
                const bool closed = a == b;
                if (closed) {
                    // A whole circle: the two ends are the same point, so
                    // the range is one full turn from wherever it starts.
                    t_end = t_start + (periodic ? CAD_TWO_PI : hi - lo);
                } else if (periodic) {
                    // STEP means the arc travelling in the curve's own
                    // direction, so an end parameter behind the start is
                    // one turn ahead of it.
                    if (t_end <= t_start) t_end += CAD_TWO_PI;
                }
                if (periodic) {
                    // AND IT IS PUT WHERE THE CURVE'S DOMAIN IS. An angle
                    // only means anything modulo a turn, so [3pi/2, 5pi/2]
                    // and [-pi/2, pi/2] are the same arc -- but they are
                    // not the same thing to ask a kernel about. Round-off
                    // at a surface's pole, where the angle is decided by
                    // the last bit of a cosine that is supposed to be
                    // zero, comes out differently for the two, and a
                    // sphere's seam then projects to a different place in
                    // parameter space. The canonical form is the one
                    // starting inside the curve's own domain, and it is
                    // free to insist on it here.
                    int turns = 0;
                    while (t_start >= lo + CAD_TWO_PI && turns++ < kMaxTurns) {
                        t_start -= CAD_TWO_PI;
                        t_end -= CAD_TWO_PI;
                    }
                    while (t_start < lo && turns++ < kMaxTurns) {
                        t_start += CAD_TWO_PI;
                        t_end += CAD_TWO_PI;
                    }
                }
                id = cad_model_add_edge(r->model, curve, a, b, t_start, t_end, 1e-7);
                *(bool *)intmap_put(&r->edge_sense, key(entity->id), NULL) = same_sense;
            }
        }
    }
    if (id == CAD_NO_ENTITY) unsupported(r, entity);
    *(CadEntityId *)intmap_put(&r->edges, key(entity->id), NULL) = id;
    return id;
}

typedef struct EdgeUse {
    CadEntityId edge;
    CadOrientation orientation;
} EdgeUse;

static bool read_loop(Reader *r, const CadStepEntity *entity, bool bound_orientation, CadEntityIds *coedges) {
    const CadStepEntity *record = part(entity, "EDGE_LOOP");
    if (record == NULL) {
        unsupported(r, entity);
        return false;
    }
    const CadStepValue *list = argument_at(record, 1);
    if (!is_list(list)) return false;

    bool ok = false;
    ARRAY(EdgeUse) uses = ARRAY_INIT;
    for (size_t i = 0; i < list->items.len; ++i) {
        const CadStepEntity *oriented = resolve(r, &list->items.items[i]);
        if (oriented == NULL) goto done;
        const CadStepEntity *use = part(oriented, "ORIENTED_EDGE");
        if (use == NULL || use->arguments.len < 5) goto done;
        const CadStepEntity *edge = resolve(r, &use->arguments.items[3]);
        if (edge == NULL) goto done;
        const CadEntityId built = read_edge(r, edge);
        if (built == CAD_NO_ENTITY) goto done;
        // The two orientations multiply -- see the note at the top.
        const bool oriented_sense = flag(use, 4, true);
        const bool *sense = (const bool *)intmap_get(&r->edge_sense, key(edge->id));
        const bool edge_sense = sense != NULL ? *sense : true;
        const bool forward = oriented_sense == edge_sense;
        const EdgeUse u = {built, forward ? CAD_FORWARD : CAD_REVERSED};
        array_push(&uses, u);
    }
    if (uses.len == 0) goto done;
    // And the bound carries one more.
    if (!bound_orientation) {
        for (size_t i = 0, j = uses.len; i + 1 < j; ++i, --j) {
            const EdgeUse t = uses.items[i];
            uses.items[i] = uses.items[j - 1];
            uses.items[j - 1] = t;
        }
        for (size_t i = 0; i < uses.len; ++i) uses.items[i].orientation = cad_orientation_flip(uses.items[i].orientation);
    }
    for (size_t i = 0; i < uses.len; ++i) {
        array_push(coedges, cad_model_add_coedge(r->model, uses.items[i].edge, uses.items[i].orientation, -1));
    }
    ok = true;
done:
    free(uses.items);
    return ok;
}

static CadEntityId read_face(Reader *r, const CadStepEntity *entity) {
    const CadStepEntity *record = part(entity, "ADVANCED_FACE");
    if (record == NULL) record = part(entity, "FACE_SURFACE");
    if (record == NULL || record->arguments.len < 4) {
        unsupported(r, entity);
        return CAD_NO_ENTITY;
    }
    const CadStepEntity *geometry = resolve(r, &record->arguments.items[2]);
    if (geometry == NULL) return CAD_NO_ENTITY;
    const int surface = read_surface(r, geometry);
    if (surface < 0) return CAD_NO_ENTITY;
    const bool same_sense = flag(record, 3, true);

    const CadStepValue *bounds = argument_at(record, 1);
    if (!is_list(bounds)) return CAD_NO_ENTITY;

    CadEntityIds loops = CAD_ENTITY_IDS_INIT;
    CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
    bool saw_outer = false;
    for (size_t i = 0; i < bounds->items.len; ++i) {
        const CadStepEntity *bound = resolve(r, &bounds->items.items[i]);
        if (bound == NULL) continue;
        const CadStepEntity *record_bound = part(bound, "FACE_OUTER_BOUND");
        bool is_outer = record_bound != NULL;
        if (record_bound == NULL) record_bound = part(bound, "FACE_BOUND");
        if (record_bound == NULL || record_bound->arguments.len < 3) continue;
        const CadStepEntity *loop = resolve(r, &record_bound->arguments.items[1]);
        if (loop == NULL) continue;
        const bool orientation = flag(record_bound, 2, true);
        coedges.len = 0;
        if (!read_loop(r, loop, orientation, &coedges)) {
            warn_entity(r, "a bound of face #", entity->id, " could not be built");
            continue;
        }
        // Exactly one loop is the outer one. A file that marks none --
        // which happens, since FACE_BOUND is legal for all of them -- has
        // its first taken as the outer, because a face with none at all
        // is not a face.
        if (is_outer && saw_outer) is_outer = false;
        if (is_outer) saw_outer = true;
        array_push(&loops, cad_model_add_loop(r->model, coedges.items, coedges.len, is_outer));
    }
    free(coedges.items);
    if (loops.len == 0) {
        warn_entity(r, "face #", entity->id, " has no usable bounds");
        free(loops.items);
        return CAD_NO_ENTITY;
    }
    if (!saw_outer) cad_model_loop_mut(r->model, loops.items[0])->is_outer = true;
    const CadEntityId face = cad_model_add_face(r->model, surface, same_sense ? CAD_FORWARD : CAD_REVERSED, loops.items,
                                                loops.len, "step", 1e-7);
    free(loops.items);
    return face;
}

static bool read_shell(Reader *r, const CadStepEntity *entity, CadEntityIds *faces) {
    const CadStepEntity *record = part(entity, "CLOSED_SHELL");
    if (record == NULL) record = part(entity, "OPEN_SHELL");
    if (record == NULL || record->arguments.len < 2) {
        unsupported(r, entity);
        return false;
    }
    const CadStepValue *list = argument_at(record, 1);
    if (!is_list(list)) return false;
    for (size_t i = 0; i < list->items.len; ++i) {
        const CadStepEntity *face = resolve(r, &list->items.items[i]);
        if (face == NULL) continue;
        const CadEntityId built = read_face(r, face);
        if (built != CAD_NO_ENTITY) array_push(faces, built);
    }
    return faces->len != 0;
}

static void add_body(Reader *r, const CadEntityId *shells, size_t count, const Str *name) {
    array_push(&r->report->bodies, cad_model_add_body(r->model, shells, count, str_cstr(name)));
    strlist_push(&r->report->body_names, str_view(name));
}

static bool run(Reader *r) {
    CadStepEntityPtrs solids = {NULL, 0, 0};
    cad_step_file_of_type(r->file, SV_LIT("MANIFOLD_SOLID_BREP"), &solids);
    cad_step_file_of_type(r->file, SV_LIT("BREP_WITH_VOIDS"), &solids);
    CadEntityIds faces = CAD_ENTITY_IDS_INIT;
    CadEntityIds shells = CAD_ENTITY_IDS_INIT;
    const Str empty = STR_INIT;
    for (size_t s = 0; s < solids.len; ++s) {
        const CadStepEntity *solid = solids.items[s];
        const CadStepEntity *record = part(solid, "MANIFOLD_SOLID_BREP");
        if (record == NULL) record = part(solid, "BREP_WITH_VOIDS");
        if (record == NULL || record->arguments.len < 2) continue;
        const CadStepEntity *outer = resolve(r, &record->arguments.items[1]);
        if (outer == NULL) continue;
        faces.len = 0;
        if (!read_shell(r, outer, &faces)) {
            warn_entity(r, "solid #", solid->id, " has no usable outer shell");
            continue;
        }
        shells.len = 0;
        array_push(&shells, cad_model_add_shell(r->model, faces.items, faces.len, true));
        // The voids of a BREP_WITH_VOIDS are inner shells, which is
        // exactly what Part B.1 carries them as.
        if (sv_eq_cstr(str_view(&record->type), "BREP_WITH_VOIDS") && record->arguments.len >= 3 &&
            record->arguments.items[2].kind == CAD_STEP_LIST) {
            const CadStepValues *voids = &record->arguments.items[2].items;
            for (size_t v = 0; v < voids->len; ++v) {
                const CadStepEntity *void_shell = resolve(r, &voids->items[v]);
                if (void_shell == NULL) continue;
                const CadStepEntity *inner = part(void_shell, "ORIENTED_CLOSED_SHELL");
                const CadStepEntity *target =
                    inner != NULL && inner->arguments.len > 2 ? resolve(r, &inner->arguments.items[2]) : void_shell;
                faces.len = 0;
                if (target != NULL && read_shell(r, target, &faces)) {
                    array_push(&shells, cad_model_add_shell(r->model, faces.items, faces.len, false));
                }
            }
        }
        add_body(r, shells.items, shells.len, record->arguments.len == 0 ? &empty : &record->arguments.items[0].text);
    }
    free(solids.items);

    // A shell-based surface model is not a solid, but it is what a lot of
    // files carry, and reading it as an open body is more use than
    // refusing it.
    CadStepEntityPtrs models = {NULL, 0, 0};
    cad_step_file_of_type(r->file, SV_LIT("SHELL_BASED_SURFACE_MODEL"), &models);
    for (size_t m = 0; m < models.len; ++m) {
        const CadStepEntity *record = part(models.items[m], "SHELL_BASED_SURFACE_MODEL");
        if (record == NULL || record->arguments.len < 2 || record->arguments.items[1].kind != CAD_STEP_LIST) continue;
        faces.len = 0;
        const CadStepValues *list = &record->arguments.items[1].items;
        for (size_t i = 0; i < list->len; ++i) {
            const CadStepEntity *shell = resolve(r, &list->items[i]);
            if (shell != NULL) read_shell(r, shell, &faces);
        }
        if (faces.len == 0) continue;
        const CadEntityId shell = cad_model_add_shell(r->model, faces.items, faces.len, true);
        add_body(r, &shell, 1, &record->arguments.items[0].text);
    }
    free(models.items);
    free(faces.items);
    free(shells.items);

    if (r->report->bodies.len == 0) {
        str_set(&r->report->error, SV_LIT("the file has no solid in it that this reader could build: no "
                                          "MANIFOLD_SOLID_BREP and no SHELL_BASED_SURFACE_MODEL was usable"));
        return false;
    }

    if (r->options->build_pcurves) {
        CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
        pcurve_options.tolerance = r->options->tolerance;
        Str error = STR_INIT;
        if (!cad_build_all_pcurves(r->model, &pcurve_options, &error)) {
            Str message = STR_INIT;
            str_append(&message, SV_LIT("p-curves could not all be built: "));
            str_append(&message, str_view(&error));
            warn(r, str_view(&message));
            str_free(&message);
        }
        str_free(&error);
    }
    if (r->options->require_valid) {
        const CadValidationOptions validation_options = cad_validation_options_default();
        for (size_t b = 0; b < r->report->bodies.len; ++b) {
            CadValidationReport validation;
            cad_validation_report_init(&validation);
            const bool valid = cad_validate_body(r->model, r->report->bodies.items[b], &validation, &validation_options);
            if (!valid) {
                Str summary = cad_validation_report_summary(&validation);
                str_set(&r->report->error, SV_LIT("a solid in this file is not valid:\n"));
                str_append(&r->report->error, str_view(&summary));
                str_free(&summary);
                cad_validation_report_free(&validation);
                return false;
            }
            cad_validation_report_free(&validation);
        }
    }
    r->report->ok = true;
    return true;
}

void cad_step_read_report_init(CadStepReadReport *report) { memset(report, 0, sizeof *report); }

void cad_step_read_report_free(CadStepReadReport *report) {
    str_free(&report->error);
    free(report->bodies.items);
    strlist_free(&report->body_names);
    for (size_t i = 0; i < report->unsupported.len; ++i) str_free(&report->unsupported.items[i].type);
    free(report->unsupported.items);
    strlist_free(&report->warnings);
    memset(report, 0, sizeof *report);
}

bool cad_read_step_shapes(const CadStepFile *file, CadModel *out, CadStepReadReport *report,
                          const CadStepReadOptions *options) {
    cad_step_read_report_free(report);
    Reader r;
    r.file = file;
    r.model = out;
    r.report = report;
    r.options = options;
    strmap_init(&r.unsupported, sizeof(int));
    intmap_init(&r.curves, sizeof(int));
    intmap_init(&r.surfaces, sizeof(int));
    intmap_init(&r.vertices, sizeof(CadEntityId));
    intmap_init(&r.edges, sizeof(CadEntityId));
    intmap_init(&r.edge_sense, sizeof(bool));
    const bool ok = run(&r);
    // The unsupported types in byte order, as std::map<std::string, int>
    // kept them.
    size_t *order = strmap_sorted_order(&r.unsupported);
    for (size_t i = 0; i < strmap_len(&r.unsupported); ++i) {
        CadStepUnsupported u;
        u.type = str_from(strmap_key_at(&r.unsupported, order[i]));
        u.count = *(const int *)strmap_value_at(&r.unsupported, order[i]);
        array_push(&report->unsupported, u);
    }
    free(order);
    strmap_free(&r.unsupported);
    intmap_free(&r.curves);
    intmap_free(&r.surfaces);
    intmap_free(&r.vertices);
    intmap_free(&r.edges);
    intmap_free(&r.edge_sense);
    return ok;
}

bool cad_read_step_text(StrView text, CadModel *out, CadStepReadReport *report, const CadStepReadOptions *options) {
    cad_step_read_report_free(report);
    CadStepFile file;
    if (!cad_step_parse_file(text, &file, &report->error)) {
        cad_step_file_free(&file);
        return false;
    }
    const bool ok = cad_read_step_shapes(&file, out, report, options);
    cad_step_file_free(&file);
    return ok;
}
