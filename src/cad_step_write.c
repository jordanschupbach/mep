// The B-rep onto STEP entities (Part F.3).
//
// ANALYTIC SURFACES STAY ANALYTIC. A cylinder goes out as a
// CYLINDRICAL_SURFACE, not as a B-spline that happens to be round, and
// that is not a nicety: the receiving system's own fillet, draft and
// shell operations all depend on knowing that a face is a cylinder, and a
// file that has thrown that away is a file whose recipient can only
// tessellate it. It is also the thing a round trip through another
// kernel tests hardest, since a reader that silently accepts an approximate
// surface will not notice it has been handed one.
//
// The writing itself is bookkeeping: every distinct point, direction and
// placement is emitted once and referred to afterwards, because a file
// that repeats CARTESIAN_POINT for every use of the origin is several
// times larger and is what a naive writer produces.
//
// KNOWN BUG, kept from HEAD (C_MIGRATION_PLAN.md): the header strings
// (description, author, organisation, schema), the product name and the
// body names are quoted but not escaped, so one with an apostrophe
// ("O'Brien") gives a file no Part 21 reader accepts.

#include "cad_step.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "cad_curve.h"
#include "cad_surface.h"

CadStepWriteOptions cad_step_write_options_default(void) {
    CadStepWriteOptions o;
    o.author = sv_from_cstr("mep");
    o.organisation = sv_from_cstr("");
    o.description = sv_from_cstr("mep CAD export");
    o.product = sv_from_cstr("");
    o.schema = sv_from_cstr("AUTOMOTIVE_DESIGN { 1 0 10303 214 3 1 1 }");
    return o;
}

typedef struct Writer {
    const CadModel *model;
    const CadStepWriteOptions *options;
    Str body;
    int next;
    StrMap points;      // key text -> int id
    StrMap directions;  // key text -> int id
    IntMap curves;      // curve index -> int id
    IntMap surfaces;    // surface index -> int id
    IntMap vertices;    // vertex id -> int id
    IntMap edges;       // edge id -> int id
    Str error;
} Writer;

static int next_id(Writer *w) { return w->next++; }

static int emit(Writer *w, const char *type, const Str *arguments) {
    const int id = next_id(w);
    str_appendf(&w->body, "#%d=%s(", id, type);
    str_append(&w->body, str_view(arguments));
    str_append_cstr(&w->body, ");\n");
    return id;
}

// For a complex instance, whose body is not "TYPE(args)".
static int emit_raw(Writer *w, const Str *text) {
    const int id = next_id(w);
    str_appendf(&w->body, "#%d=", id);
    str_append(&w->body, str_view(text));
    str_append_cstr(&w->body, ";\n");
    return id;
}

static int emit_raw_cstr(Writer *w, const char *text) {
    const int id = next_id(w);
    str_appendf(&w->body, "#%d=%s;\n", id, text);
    return id;
}

// A real as STEP writes one: %.15G with a decimal point always present
// (before the exponent when there is one); non-finite values as 0.
static void append_real(Str *s, double v) {
    if (!isfinite(v)) v = 0.0;
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%.15G", v);
    if (strchr(buffer, '.') == NULL) {
        char *e = strchr(buffer, 'E');
        if (e == NULL) {
            str_append_cstr(s, buffer);
            str_push(s, '.');
        } else {
            str_append_n(s, buffer, (size_t)(e - buffer));
            str_push(s, '.');
            str_append_cstr(s, e);
        }
        return;
    }
    str_append_cstr(s, buffer);
}

static void append_quote(Str *s, StrView text) {
    str_push(s, '\'');
    str_append(s, text);
    str_push(s, '\'');
}

static void append_reference(Str *s, int id) { str_appendf(s, "#%d", id); }

static void append_list(Str *s, const int *ids, size_t count) {
    str_push(s, '(');
    for (size_t i = 0; i < count; ++i) {
        if (i != 0) str_push(s, ',');
        append_reference(s, ids[i]);
    }
    str_push(s, ')');
}

static int *map_int(void *value) { return (int *)value; }

// "''," then the three coordinates in parentheses; `key` gets "x|y|z".
static int coordinates_id(Writer *w, StrMap *seen, const char *type, CadVec3 p) {
    Str key = STR_INIT;
    append_real(&key, p.x);
    str_push(&key, '|');
    append_real(&key, p.y);
    str_push(&key, '|');
    append_real(&key, p.z);
    const int *found = strmap_get(seen, str_view(&key));
    if (found != NULL) {
        const int id = *found;
        str_free(&key);
        return id;
    }
    Str args = STR_INIT;
    str_append_cstr(&args, "'',(");
    append_real(&args, p.x);
    str_push(&args, ',');
    append_real(&args, p.y);
    str_push(&args, ',');
    append_real(&args, p.z);
    str_push(&args, ')');
    const int id = emit(w, type, &args);
    str_free(&args);
    *map_int(strmap_put(seen, str_view(&key), NULL)) = id;
    str_free(&key);
    return id;
}

static int point_id(Writer *w, CadVec3 p) { return coordinates_id(w, &w->points, "CARTESIAN_POINT", p); }

static int direction_id(Writer *w, CadVec3 d) {
    return coordinates_id(w, &w->directions, "DIRECTION", cad_v3_normalized(d));
}

static int placement_id(Writer *w, CadVec3 origin, CadVec3 axis, CadVec3 ref) {
    const int o = point_id(w, origin);
    const int z = direction_id(w, axis);
    const int x = direction_id(w, ref);
    Str args = STR_INIT;
    str_appendf(&args, "'',#%d,#%d,#%d", o, z, x);
    const int id = emit(w, "AXIS2_PLACEMENT_3D", &args);
    str_free(&args);
    return id;
}

// Distinct knots with multiplicities, which is how STEP says it.
static void knot_text(const CadDoubles *knots, Str *counts, Str *values) {
    CadDoubles distinct = CAD_DOUBLES_INIT;
    CadInts multiplicity = {NULL, 0, 0};
    for (size_t i = 0; i < knots->len; i++) {
        const double k = knots->items[i];
        if (distinct.len > 0 && fabs(k - distinct.items[distinct.len - 1]) < 1e-12) {
            ++multiplicity.items[multiplicity.len - 1];
        } else {
            array_push(&distinct, k);
            array_push(&multiplicity, 1);
        }
    }
    str_push(counts, '(');
    str_push(values, '(');
    for (size_t i = 0; i < distinct.len; ++i) {
        if (i != 0) {
            str_push(counts, ',');
            str_push(values, ',');
        }
        str_appendf(counts, "%d", multiplicity.items[i]);
        append_real(values, distinct.items[i]);
    }
    str_push(counts, ')');
    str_push(values, ')');
    array_free(&distinct);
    array_free(&multiplicity);
}

static int curve_id(Writer *w, int index, const CadCurve3 *curve) {
    const int *found = intmap_get(&w->curves, (uint64_t)(int64_t)index);
    if (found != NULL) return *found;
    int id = 0;
    Str args = STR_INIT;
    if (curve != NULL && curve->kind == CAD_CURVE_LINE) {
        const CadLine3 *line = &curve->as.line;
        const int origin = point_id(w, line->origin);
        const double length = cad_v3_length(line->direction);
        const int direction = direction_id(w, line->direction);
        str_appendf(&args, "'',#%d,", direction);
        append_real(&args, length);
        const int vector = emit(w, "VECTOR", &args);
        str_clear(&args);
        str_appendf(&args, "'',#%d,#%d", origin, vector);
        id = emit(w, "LINE", &args);
    } else if (curve != NULL && curve->kind == CAD_CURVE_CIRCLE) {
        const CadCircle3 *circle = &curve->as.circle;
        const int placement =
            placement_id(w, circle->center, cad_v3_cross(circle->x_axis, circle->y_axis), circle->x_axis);
        str_appendf(&args, "'',#%d,", placement);
        append_real(&args, circle->radius);
        id = emit(w, "CIRCLE", &args);
    } else if (curve != NULL && curve->kind == CAD_CURVE_ELLIPSE) {
        const CadEllipse3 *ellipse = &curve->as.ellipse;
        const int placement =
            placement_id(w, ellipse->center, cad_v3_cross(ellipse->x_axis, ellipse->y_axis), ellipse->x_axis);
        str_appendf(&args, "'',#%d,", placement);
        append_real(&args, ellipse->major);
        str_push(&args, ',');
        append_real(&args, ellipse->minor);
        id = emit(w, "ELLIPSE", &args);
    } else {
        // Everything else goes out as the NURBS it can always be turned
        // into. Part A's ToNurbs is exact for every analytic family, so
        // this loses the *name* of the shape and not the shape. (A missing
        // curve -- which HEAD dereferenced -- fails the same way.)
        int degree = 3;
        CadDoubles knots = CAD_DOUBLES_INIT;
        CadVec4s control = {NULL, 0, 0};
        if (curve == NULL || !cad_curve3_to_nurbs(curve, &degree, &knots, &control) || control.len == 0) {
            str_set(&w->error, sv_from_cstr("a curve could not be written: it is neither a line, a circle, an "
                                            "ellipse, nor convertible to a B-spline"));
            array_free(&knots);
            array_free(&control);
            str_free(&args);
            return 0;
        }
        CadInts point_ids = {NULL, 0, 0};
        bool rational = false;
        for (size_t i = 0; i < control.len; i++) {
            const CadVec4 c = control.items[i];
            if (fabs(c.w - 1.0) > 1e-12) rational = true;
            const double wt = c.w != 0.0 ? c.w : 1.0;
            array_push(&point_ids, point_id(w, cad_v3(c.x / wt, c.y / wt, c.z / wt)));
        }
        Str knot_counts = STR_INIT;
        Str knot_values = STR_INIT;
        knot_text(&knots, &knot_counts, &knot_values);
        if (!rational) {
            str_appendf(&args, "'',%d,", degree);
            append_list(&args, point_ids.items, point_ids.len);
            str_append_cstr(&args, ",.UNSPECIFIED.,.F.,.F.,");
            str_append(&args, str_view(&knot_counts));
            str_push(&args, ',');
            str_append(&args, str_view(&knot_values));
            str_append_cstr(&args, ",.UNSPECIFIED.");
            id = emit(w, "B_SPLINE_CURVE_WITH_KNOTS", &args);
        } else {
            // The complex form, which is how STEP expresses a rational
            // B-spline: several simple records making one instance.
            str_appendf(&args, "(BOUNDED_CURVE()B_SPLINE_CURVE(%d,", degree);
            append_list(&args, point_ids.items, point_ids.len);
            str_append_cstr(&args, ",.UNSPECIFIED.,.F.,.F.)B_SPLINE_CURVE_WITH_KNOTS(");
            str_append(&args, str_view(&knot_counts));
            str_push(&args, ',');
            str_append(&args, str_view(&knot_values));
            str_append_cstr(&args, ",.UNSPECIFIED.)CURVE()GEOMETRIC_REPRESENTATION_ITEM()RATIONAL_B_SPLINE_CURVE((");
            for (size_t i = 0; i < control.len; ++i) {
                if (i != 0) str_push(&args, ',');
                append_real(&args, control.items[i].w);
            }
            str_append_cstr(&args, "))REPRESENTATION_ITEM(''))");
            id = emit_raw(w, &args);
        }
        str_free(&knot_counts);
        str_free(&knot_values);
        array_free(&point_ids);
        array_free(&knots);
        array_free(&control);
    }
    str_free(&args);
    *map_int(intmap_put(&w->curves, (uint64_t)(int64_t)index, NULL)) = id;
    return id;
}

static int surface_id(Writer *w, int index, const CadSurface *surface) {
    const int *found = intmap_get(&w->surfaces, (uint64_t)(int64_t)index);
    if (found != NULL) return *found;
    int id = 0;
    Str args = STR_INIT;
    const CadSurfaceKind kind = surface != NULL ? surface->kind : CAD_SURFACE_NURBS;
    if (surface != NULL && kind == CAD_SURFACE_PLANE) {
        const CadVec3 origin = cad_surface_point(surface, 0.0, 0.0);
        const CadVec3 x = cad_v3_normalized(cad_v3_sub(cad_surface_point(surface, 1.0, 0.0), origin));
        const CadPlaneSurface *plane = &surface->as.plane;
        const int placement = placement_id(w, origin, cad_v3_cross(plane->x_axis, plane->y_axis), x);
        str_appendf(&args, "'',#%d", placement);
        id = emit(w, "PLANE", &args);
    } else if (surface != NULL && kind == CAD_SURFACE_CYLINDER) {
        const CadCylinderSurface *cylinder = &surface->as.cylinder;
        const CadVec3 origin = cylinder->origin;
        const CadVec3 x = cad_v3_normalized(cad_v3_sub(cad_surface_point(surface, 0.0, 0.0), origin));
        const int placement = placement_id(w, origin, cylinder->axis, x);
        str_appendf(&args, "'',#%d,", placement);
        append_real(&args, cylinder->radius);
        id = emit(w, "CYLINDRICAL_SURFACE", &args);
    } else if (surface != NULL && kind == CAD_SURFACE_SPHERE) {
        // Its real axes, not the defaults. A sphere is the same set of
        // points whichever way its frame points, so writing the frame out
        // wrongly costs nothing until the p-curves arrive -- and then the
        // face's boundary is somewhere the surface no longer is.
        const CadSphereSurface *sphere = &surface->as.sphere;
        const CadVec3 x = cad_v3_normalized(cad_v3_sub(cad_surface_point(surface, 0.0, 0.0), sphere->center));
        const int placement = placement_id(w, sphere->center, sphere->axis, x);
        str_appendf(&args, "'',#%d,", placement);
        append_real(&args, sphere->radius);
        id = emit(w, "SPHERICAL_SURFACE", &args);
    } else if (surface != NULL && kind == CAD_SURFACE_CONE) {
        // STEP places a cone by the circle of a given radius; this
        // kernel places it by its apex, so a radius has to be chosen and
        // the placement moved to match. One unit along the axis is as
        // good as any and keeps the numbers readable.
        const CadConeSurface *cone = &surface->as.cone;
        const double half_angle = cone->half_angle;
        const double radius = tan(half_angle);
        const CadVec3 origin = cad_v3_add(cone->apex, cad_v3_normalized(cone->axis));
        const CadVec3 x = cad_v3_normalized(cad_v3_sub(cad_surface_point(surface, 0.0, 1.0), origin));
        const int placement = placement_id(w, origin, cone->axis, x);
        str_appendf(&args, "'',#%d,", placement);
        append_real(&args, radius);
        str_push(&args, ',');
        append_real(&args, half_angle);
        id = emit(w, "CONICAL_SURFACE", &args);
    } else if (surface != NULL && kind == CAD_SURFACE_TORUS) {
        const CadTorusSurface *torus = &surface->as.torus;
        const CadVec3 x = cad_v3_normalized(cad_v3_sub(cad_surface_point(surface, 0.0, 0.0), torus->center));
        const int placement = placement_id(w, torus->center, torus->axis, x);
        str_appendf(&args, "'',#%d,", placement);
        append_real(&args, torus->major);
        str_push(&args, ',');
        append_real(&args, torus->minor);
        id = emit(w, "TOROIDAL_SURFACE", &args);
    } else {
        int degree_u = 3;
        int degree_v = 3;
        CadDoubles knots_u = CAD_DOUBLES_INIT;
        CadDoubles knots_v = CAD_DOUBLES_INIT;
        CadVec4s control = {NULL, 0, 0};
        int count_u = 0;
        int count_v = 0;
        // (A missing surface -- which HEAD dereferenced -- fails here.)
        if (surface == NULL ||
            !cad_surface_to_nurbs(surface, &degree_u, &degree_v, &knots_u, &knots_v, &control, &count_u, &count_v) ||
            control.len == 0) {
            str_set(&w->error, sv_from_cstr("a surface could not be written: it is not one of the analytic "
                                            "families and cannot be turned into a B-spline"));
            array_free(&knots_u);
            array_free(&knots_v);
            array_free(&control);
            str_free(&args);
            return 0;
        }
        bool rational = false;
        Str grid = STR_INIT;
        str_push(&grid, '(');
        for (int i = 0; i < count_u; ++i) {
            if (i != 0) str_push(&grid, ',');
            str_push(&grid, '(');
            for (int j = 0; j < count_v; ++j) {
                if (j != 0) str_push(&grid, ',');
                const CadVec4 c = control.items[(size_t)(i * count_v + j)];
                if (fabs(c.w - 1.0) > 1e-12) rational = true;
                const double wt = c.w != 0.0 ? c.w : 1.0;
                append_reference(&grid, point_id(w, cad_v3(c.x / wt, c.y / wt, c.z / wt)));
            }
            str_push(&grid, ')');
        }
        str_push(&grid, ')');
        Str counts_u = STR_INIT;
        Str values_u = STR_INIT;
        Str counts_v = STR_INIT;
        Str values_v = STR_INIT;
        knot_text(&knots_u, &counts_u, &values_u);
        knot_text(&knots_v, &counts_v, &values_v);
        if (!rational) {
            str_appendf(&args, "'',%d,%d,", degree_u, degree_v);
            str_append(&args, str_view(&grid));
            str_append_cstr(&args, ",.UNSPECIFIED.,.F.,.F.,.F.,");
        } else {
            str_appendf(&args, "(BOUNDED_SURFACE()B_SPLINE_SURFACE(%d,%d,", degree_u, degree_v);
            str_append(&args, str_view(&grid));
            str_append_cstr(&args, ",.UNSPECIFIED.,.F.,.F.,.F.)B_SPLINE_SURFACE_WITH_KNOTS(");
        }
        str_append(&args, str_view(&counts_u));
        str_push(&args, ',');
        str_append(&args, str_view(&counts_v));
        str_push(&args, ',');
        str_append(&args, str_view(&values_u));
        str_push(&args, ',');
        str_append(&args, str_view(&values_v));
        if (!rational) {
            str_append_cstr(&args, ",.UNSPECIFIED.");
            id = emit(w, "B_SPLINE_SURFACE_WITH_KNOTS", &args);
        } else {
            str_append_cstr(&args, ",.UNSPECIFIED.)GEOMETRIC_REPRESENTATION_ITEM()RATIONAL_B_SPLINE_SURFACE((");
            for (int i = 0; i < count_u; ++i) {
                if (i != 0) str_push(&args, ',');
                str_push(&args, '(');
                for (int j = 0; j < count_v; ++j) {
                    if (j != 0) str_push(&args, ',');
                    append_real(&args, control.items[(size_t)(i * count_v + j)].w);
                }
                str_push(&args, ')');
            }
            str_append_cstr(&args, "))REPRESENTATION_ITEM('')SURFACE())");
            id = emit_raw(w, &args);
        }
        str_free(&grid);
        str_free(&counts_u);
        str_free(&values_u);
        str_free(&counts_v);
        str_free(&values_v);
        array_free(&knots_u);
        array_free(&knots_v);
        array_free(&control);
    }
    str_free(&args);
    *map_int(intmap_put(&w->surfaces, (uint64_t)(int64_t)index, NULL)) = id;
    return id;
}

static int vertex_id(Writer *w, CadEntityId vertex) {
    const int *found = intmap_get(&w->vertices, (uint64_t)(int64_t)vertex);
    if (found != NULL) return *found;
    const int point = point_id(w, cad_model_vertex(w->model, vertex)->point);
    Str args = STR_INIT;
    str_appendf(&args, "'',#%d", point);
    const int id = emit(w, "VERTEX_POINT", &args);
    str_free(&args);
    *map_int(intmap_put(&w->vertices, (uint64_t)(int64_t)vertex, NULL)) = id;
    return id;
}

static int edge_id(Writer *w, CadEntityId edge) {
    const int *found = intmap_get(&w->edges, (uint64_t)(int64_t)edge);
    if (found != NULL) return *found;
    const CadEdge *e = cad_model_edge(w->model, edge);
    const CadCurve3 *curve = cad_model_curve_at(w->model, e->curve);
    const int geometry = curve_id(w, e->curve, curve);
    if (geometry == 0) return 0;
    // An edge that runs against its curve's own direction is written with
    // its vertices the way the *curve* goes and same_sense false, which
    // is what the schema means by that flag.
    const bool forward = e->t_end >= e->t_start;
    const int a = vertex_id(w, forward ? e->start_vertex : e->end_vertex);
    const int b = vertex_id(w, forward ? e->end_vertex : e->start_vertex);
    Str args = STR_INIT;
    str_appendf(&args, "'',#%d,#%d,#%d,%s", a, b, geometry, forward ? ".T." : ".F.");
    const int id = emit(w, "EDGE_CURVE", &args);
    str_free(&args);
    *map_int(intmap_put(&w->edges, (uint64_t)(int64_t)edge, NULL)) = id;
    return id;
}

static int loop_id(Writer *w, CadEntityId loop_entity) {
    const CadLoop *loop = cad_model_loop(w->model, loop_entity);
    CadInts uses = {NULL, 0, 0};
    Str args = STR_INIT;
    for (size_t i = 0; i < loop->coedges.len; i++) {
        const CadCoEdge *coedge = cad_model_coedge(w->model, loop->coedges.items[i]);
        const CadEdge *edge = cad_model_edge(w->model, coedge->edge);
        const int written = edge_id(w, coedge->edge);
        if (written == 0) {
            array_free(&uses);
            str_free(&args);
            return 0;
        }
        // The coedge's direction is against the *edge*; the file's
        // EDGE_CURVE may itself be reversed. Both are folded in here so
        // that a reader multiplying them gets back what was meant.
        const bool edge_forward = edge->t_end >= edge->t_start;
        const bool forward = (coedge->orientation == CAD_FORWARD) == edge_forward;
        str_clear(&args);
        str_appendf(&args, "'',*,*,#%d,%s", written, forward ? ".T." : ".F.");
        array_push(&uses, emit(w, "ORIENTED_EDGE", &args));
    }
    str_clear(&args);
    str_append_cstr(&args, "'',");
    append_list(&args, uses.items, uses.len);
    const int id = emit(w, "EDGE_LOOP", &args);
    str_free(&args);
    array_free(&uses);
    return id;
}

static int face_id(Writer *w, CadEntityId face_entity) {
    const CadFace *face = cad_model_face(w->model, face_entity);
    const int surface = surface_id(w, face->surface, cad_model_surface_at(w->model, face->surface));
    if (surface == 0) return 0;
    CadInts bounds = {NULL, 0, 0};
    Str args = STR_INIT;
    for (size_t i = 0; i < face->loops.len; i++) {
        const CadLoop *loop = cad_model_loop(w->model, face->loops.items[i]);
        const int written = loop_id(w, face->loops.items[i]);
        if (written == 0) {
            array_free(&bounds);
            str_free(&args);
            return 0;
        }
        str_clear(&args);
        str_appendf(&args, "'',#%d,.T.", written);
        array_push(&bounds, emit(w, loop->is_outer ? "FACE_OUTER_BOUND" : "FACE_BOUND", &args));
    }
    str_clear(&args);
    str_append_cstr(&args, "'',");
    append_list(&args, bounds.items, bounds.len);
    str_appendf(&args, ",#%d,%s", surface, face->orientation == CAD_FORWARD ? ".T." : ".F.");
    const int id = emit(w, "ADVANCED_FACE", &args);
    str_free(&args);
    array_free(&bounds);
    return id;
}

static int shell_id(Writer *w, CadEntityId shell_entity) {
    const CadShell *shell = cad_model_shell(w->model, shell_entity);
    CadInts faces = {NULL, 0, 0};
    for (size_t i = 0; i < shell->faces.len; i++) {
        const int written = face_id(w, shell->faces.items[i]);
        if (written == 0) {
            array_free(&faces);
            return 0;
        }
        array_push(&faces, written);
    }
    Str args = STR_INIT;
    str_append_cstr(&args, "'',");
    append_list(&args, faces.items, faces.len);
    const int id = emit(w, "CLOSED_SHELL", &args);
    str_free(&args);
    array_free(&faces);
    return id;
}

// `error` gets w->error, or `fallback` when that is empty.
static void fail_with(Writer *w, Str *error, const char *fallback) {
    if (w->error.len == 0) {
        str_set(error, sv_from_cstr(fallback));
    } else {
        str_set(error, str_view(&w->error));
    }
}

static bool run(Writer *w, const CadEntityId *bodies, size_t body_count, Str *out, Str *error) {
    str_clear(error);
    if (body_count == 0) {
        str_set(error, sv_from_cstr("there are no bodies to write"));
        return false;
    }
    // The units and the tolerance, which every AP214 file carries and
    // most readers insist on.
    // The units are complex instances -- several simple records making
    // one entity -- so they are written whole rather than through emit,
    // which exists to write the simple form and would have to be bent out
    // of shape to produce this.
    const int length = emit_raw_cstr(w, "(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MILLI.,.METRE.))");
    const int angle = emit_raw_cstr(w, "(NAMED_UNIT(*)PLANE_ANGLE_UNIT()SI_UNIT($,.RADIAN.))");
    const int solid_angle = emit_raw_cstr(w, "(NAMED_UNIT(*)SI_UNIT($,.STERADIAN.)SOLID_ANGLE_UNIT())");
    Str args = STR_INIT;
    str_appendf(&args, "LENGTH_MEASURE(1.E-7),#%d,'distance_accuracy_value','confusion accuracy'", length);
    const int tolerance_value = emit(w, "UNCERTAINTY_MEASURE_WITH_UNIT", &args);
    str_clear(&args);
    str_appendf(&args,
                "(GEOMETRIC_REPRESENTATION_CONTEXT(3)GLOBAL_UNCERTAINTY_ASSIGNED_CONTEXT((#%d))"
                "GLOBAL_UNIT_ASSIGNED_CONTEXT((#%d,#%d,#%d))REPRESENTATION_CONTEXT('',''))",
                tolerance_value, length, angle, solid_angle);
    const int context = emit_raw(w, &args);

    CadInts items = {NULL, 0, 0};
    CadInts voids = {NULL, 0, 0};
    bool ok = true;
    for (size_t b = 0; b < body_count && ok; b++) {
        const CadBody *body = cad_model_body(w->model, bodies[b]);
        if (body == NULL || body->shells.len == 0) {
            str_set(error, sv_from_cstr("a body to be written has no shells"));
            ok = false;
            break;
        }
        const int outer = shell_id(w, body->shells.items[0]);
        if (outer == 0) {
            fail_with(w, error, "a shell could not be written");
            ok = false;
            break;
        }
        voids.len = 0;
        for (size_t i = 1; i < body->shells.len; ++i) {
            const int inner = shell_id(w, body->shells.items[i]);
            if (inner == 0) {
                fail_with(w, error, "an inner shell could not be written");
                ok = false;
                break;
            }
            str_clear(&args);
            str_appendf(&args, "'',*,#%d,.F.", inner);
            array_push(&voids, emit(w, "ORIENTED_CLOSED_SHELL", &args));
        }
        if (!ok) break;
        const char *name = body->name != NULL && body->name[0] != '\0' ? body->name : "body";
        str_clear(&args);
        append_quote(&args, sv_from_cstr(name));
        str_appendf(&args, ",#%d", outer);
        if (voids.len == 0) {
            array_push(&items, emit(w, "MANIFOLD_SOLID_BREP", &args));
        } else {
            str_push(&args, ',');
            append_list(&args, voids.items, voids.len);
            array_push(&items, emit(w, "BREP_WITH_VOIDS", &args));
        }
    }
    array_free(&voids);
    if (!ok) {
        array_free(&items);
        str_free(&args);
        return false;
    }
    str_clear(&args);
    str_append_cstr(&args, "'',");
    append_list(&args, items.items, items.len);
    str_appendf(&args, ",#%d", context);
    const int shape = emit(w, "ADVANCED_BREP_SHAPE_REPRESENTATION", &args);
    array_free(&items);

    // --- The product structure ---------------------------------------------
    //
    // WITHOUT THIS THE FILE IS INVISIBLE, AND IT LOOKS PERFECTLY FINE
    // WHILE BEING SO. A shape representation on its own is valid Part 21
    // and this library's own reader is happy with it -- it is only when
    // another system opens the file that the omission shows, and then it
    // does not show as an error either. A receiver transfers *roots*, and
    // it finds them by following SHAPE_DEFINITION_REPRESENTATION back to a
    // PRODUCT_DEFINITION; with no product there are no roots, so the file
    // reads cleanly and yields nothing. OpenCASCADE 7.8, through Gmsh,
    // reported "Done reading" and then meshed zero elements, which is
    // exactly the shape of the bug: silence rather than a complaint.
    //
    // So every export carries the minimum AP214 product structure. It is
    // eight entities and it is not optional.
    str_clear(&args);
    append_quote(&args, sv_from_cstr("automotive design"));
    const int application = emit(w, "APPLICATION_CONTEXT", &args);
    str_clear(&args);
    str_appendf(&args, "'international standard','automotive_design',2000,#%d", application);
    emit(w, "APPLICATION_PROTOCOL_DEFINITION", &args);
    str_clear(&args);
    str_appendf(&args, "'',#%d,'mechanical'", application);
    const int product_context = emit(w, "PRODUCT_CONTEXT", &args);
    const StrView product_name = w->options->product.len == 0 ? sv_from_cstr("mep") : w->options->product;
    str_clear(&args);
    append_quote(&args, product_name);
    str_push(&args, ',');
    append_quote(&args, product_name);
    str_append_cstr(&args, ",'',");
    append_list(&args, &product_context, 1);
    const int product = emit(w, "PRODUCT", &args);
    str_clear(&args);
    str_append_cstr(&args, "'part',$,");
    append_list(&args, &product, 1);
    emit(w, "PRODUCT_RELATED_PRODUCT_CATEGORY", &args);
    str_clear(&args);
    str_appendf(&args, "'','',#%d", product);
    const int formation = emit(w, "PRODUCT_DEFINITION_FORMATION", &args);
    str_clear(&args);
    str_appendf(&args, "'part definition',#%d,'design'", application);
    const int definition_context = emit(w, "PRODUCT_DEFINITION_CONTEXT", &args);
    str_clear(&args);
    str_appendf(&args, "'design','',#%d,#%d", formation, definition_context);
    const int definition = emit(w, "PRODUCT_DEFINITION", &args);
    str_clear(&args);
    str_appendf(&args, "'','',#%d", definition);
    const int definition_shape = emit(w, "PRODUCT_DEFINITION_SHAPE", &args);
    str_clear(&args);
    str_appendf(&args, "#%d,#%d", definition_shape, shape);
    emit(w, "SHAPE_DEFINITION_REPRESENTATION", &args);
    str_free(&args);

    str_set(out, sv_from_cstr("ISO-10303-21;\nHEADER;\n"));
    str_append_cstr(out, "FILE_DESCRIPTION((");
    append_quote(out, w->options->description);
    str_append_cstr(out, "),'2;1');\n");
    str_append_cstr(out, "FILE_NAME('','',(");
    append_quote(out, w->options->author);
    str_append_cstr(out, "),(");
    append_quote(out, w->options->organisation);
    str_append_cstr(out, "),'mep','mep','');\n");
    str_append_cstr(out, "FILE_SCHEMA((");
    append_quote(out, w->options->schema);
    str_append_cstr(out, "));\nENDSEC;\nDATA;\n");
    str_append(out, str_view(&w->body));
    str_append_cstr(out, "ENDSEC;\nEND-ISO-10303-21;\n");
    return true;
}

bool cad_write_step_shapes(const CadModel *model, const CadEntityId *bodies, size_t body_count, Str *out, Str *error,
                           const CadStepWriteOptions *options) {
    Writer w;
    w.model = model;
    w.options = options;
    w.body = (Str)STR_INIT;
    w.next = 1;
    strmap_init(&w.points, sizeof(int));
    strmap_init(&w.directions, sizeof(int));
    intmap_init(&w.curves, sizeof(int));
    intmap_init(&w.surfaces, sizeof(int));
    intmap_init(&w.vertices, sizeof(int));
    intmap_init(&w.edges, sizeof(int));
    w.error = (Str)STR_INIT;
    const bool ok = run(&w, bodies, body_count, out, error);
    str_free(&w.body);
    strmap_free(&w.points);
    strmap_free(&w.directions);
    intmap_free(&w.curves);
    intmap_free(&w.surfaces);
    intmap_free(&w.vertices);
    intmap_free(&w.edges);
    str_free(&w.error);
    return ok;
}
