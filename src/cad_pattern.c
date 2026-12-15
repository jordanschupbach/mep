#include "cad_pattern.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "cad_pcurve.h"
#include "cad_validate.h"

// Whether a transformed surface still carries the same parameters over
// the same points.
//
// This is the subtle half of mirroring, and it splits by surface type
// rather than by anything a caller can see. A plane is stored as two
// axes and both of them reflect, so its (u, v) survives untouched: the
// same parameters name the reflected point. A cylinder is stored as an
// axis and *one* axis, with the second recovered as a cross product --
// which comes out the other way round under a reflection -- so its angle
// runs backwards afterwards, and the same face now occupies the negated
// half of its domain.
//
// The consequence is that the two need opposite corrections, and they
// cancel: where the parameters survive, the surface normal has flipped
// and the face's orientation flag must flip with it, while the loop is
// left alone. Where the parameters reversed, the normal came out
// unchanged and the flag stays, while the loop must be turned round to
// stay counter-clockwise in a parameter space that has been mirrored.
// Doing either correction in both cases yields a body that validates
// structurally and is inside out.
typedef enum Reparameterisation { REPARAM_SAME, REPARAM_REVERSED, REPARAM_INCONSISTENT } Reparameterisation;

static Reparameterisation sense_of(const CadSurface *before, const CadSurface *after, const CadMat4 *transform,
                                   const CadTolerance *tolerance) {
    double u_lo = 0.0;
    double u_hi = 0.0;
    double v_lo = 0.0;
    double v_hi = 0.0;
    cad_surface_domain(before, &u_lo, &u_hi, &v_lo, &v_hi);
    int same = 0;
    int total = 0;
    for (int i = 1; i < 4; ++i) {
        for (int j = 1; j < 4; ++j) {
            const double u = u_lo + (u_hi - u_lo) * (double)i / 4.0;
            const double v = v_lo + (v_hi - v_lo) * (double)j / 4.0;
            ++total;
            if (cad_tol_same_point3(tolerance, cad_surface_point(after, u, v),
                                    cad_mat4_transform_point(transform, cad_surface_point(before, u, v)))) {
                ++same;
            }
        }
    }
    if (same == total) return REPARAM_SAME;
    if (same == 0) return REPARAM_REVERSED;
    return REPARAM_INCONSISTENT;
}

CadMat4 cad_reflection(CadVec3 plane_point, CadVec3 plane_normal) {
    const CadVec3 n = cad_v3_normalized(plane_normal);
    const double d = cad_v3_dot(plane_point, n);
    CadMat4 out = cad_mat4_identity();
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            const double ni = i == 0 ? n.x : (i == 1 ? n.y : n.z);
            const double nj = j == 0 ? n.x : (j == 1 ? n.y : n.z);
            out.m[i][j] = (i == j ? 1.0 : 0.0) - 2.0 * ni * nj;
        }
    }
    out.m[0][3] = 2.0 * d * n.x;
    out.m[1][3] = 2.0 * d * n.y;
    out.m[2][3] = 2.0 * d * n.z;
    return out;
}

static CadOrientation flip(CadOrientation o) { return o == CAD_FORWARD ? CAD_REVERSED : CAD_FORWARD; }

// The copy: each source curve, surface, vertex and edge transformed once,
// on first use. (HEAD dereferenced a dangling id or a null geometry entry;
// those map to CAD_NO_ENTITY or a null entry here.)
typedef struct TransformCopy {
    const CadModel *model;
    const CadMat4 *transform;
    bool mirrored;
    CadModel *out;
    int *curve_map;
    int *surface_map;
    Reparameterisation *sense;
    CadEntityId *vertex_map;
    CadEntityId *edge_map;
} TransformCopy;

static int map_curve(TransformCopy *c, int index) {
    const bool known = index >= 0 && (size_t)index < c->model->curves.len;
    if (known && c->curve_map[index] >= 0) return c->curve_map[index];
    const CadCurve3 *curve = known ? c->model->curves.items[index] : NULL;
    int made;
    if (curve != NULL) {
        CadCurve3 copy = {0};  // the copy frees what it replaces, so start empty
        memset(&copy, 0, sizeof copy);  // (the copy assigns: it frees what copy held)
        cad_curve3_copy(&copy, curve);
        cad_curve3_transform(&copy, c->transform);
        made = cad_model_add_curve(c->out, copy);
    } else {
        array_push(&c->out->curves, (CadCurve3 *)NULL);
        made = (int)c->out->curves.len - 1;
    }
    if (known) c->curve_map[index] = made;
    return made;
}

// Each surface is transformed once, and once is also when its
// reparameterisation is worked out -- see sense_of above for why that has
// to be asked per surface and not per body.
static int map_surface(TransformCopy *c, int index, Reparameterisation *how_out, Str *why) {
    const bool known = index >= 0 && (size_t)index < c->model->surfaces.len;
    if (known && c->surface_map[index] >= 0) {
        *how_out = c->sense[index];
        return c->surface_map[index];
    }
    const CadSurface *before = known ? c->model->surfaces.items[index] : NULL;
    Reparameterisation how = REPARAM_SAME;
    int made;
    if (before != NULL) {
        CadSurface copy = {0};  // the copy frees what it replaces, so start empty
        memset(&copy, 0, sizeof copy);
        cad_surface_copy(&copy, before);
        cad_surface_transform(&copy, c->transform);
        if (c->mirrored) {
            const CadTolerance tolerance = CAD_TOLERANCE_INIT;
            how = sense_of(before, &copy, c->transform, &tolerance);
            if (how == REPARAM_INCONSISTENT) {
                str_clear(why);
                str_appendf(why,
                            "surface %d comes out of a reflection carrying its parameters over some of itself and not "
                            "the rest, which this cannot correct for",
                            index);
            }
        }
        made = cad_model_add_surface(c->out, copy);
    } else {
        array_push(&c->out->surfaces, (CadSurface *)NULL);
        made = (int)c->out->surfaces.len - 1;
    }
    if (known) {
        c->surface_map[index] = made;
        c->sense[index] = how;
    }
    *how_out = how;
    return made;
}

static CadEntityId map_vertex(TransformCopy *c, CadEntityId id) {
    const CadVertex *v = cad_model_vertex(c->model, id);
    if (v == NULL) return CAD_NO_ENTITY;
    if (c->vertex_map[id] == CAD_NO_ENTITY) {
        c->vertex_map[id] = cad_model_add_vertex(c->out, cad_mat4_transform_point(c->transform, v->point), v->tolerance);
    }
    return c->vertex_map[id];
}

static CadEntityId map_edge(TransformCopy *c, CadEntityId id) {
    const CadEdge *e = cad_model_edge(c->model, id);
    if (e == NULL) return CAD_NO_ENTITY;
    if (c->edge_map[id] != CAD_NO_ENTITY) return c->edge_map[id];
    // (HEAD passed these three as unsequenced arguments; this is the order
    // clang, the tree's compiler, evaluated them in.)
    const int curve = map_curve(c, e->curve);
    const CadEntityId start = map_vertex(c, e->start_vertex);
    const CadEntityId end = map_vertex(c, e->end_vertex);
    c->edge_map[id] = cad_model_add_edge(c->out, curve, start, end, e->t_start, e->t_end, e->tolerance);
    return c->edge_map[id];
}

static void *filled(size_t count, size_t size, int value) {
    int *p = xmalloc((count + 1) * size);
    for (size_t i = 0; i < count; ++i) p[i] = value;
    return p;
}

bool cad_transform_body(const CadModel *model, CadEntityId body, const CadMat4 *transform, CadModel *out,
                        CadEntityId *out_body, Str *error) {
    str_clear(error);
    *out_body = CAD_NO_ENTITY;
    const CadBody *source = cad_model_body(model, body);
    if (source == NULL) {
        str_append_cstr(error, "no such body");
        return false;
    }
    const double determinant = cad_mat4_linear_determinant(transform);
    if (!(fabs(determinant) > 1e-12)) {
        str_append_cstr(error, "the transform flattens the body");
        return false;
    }
    // A reflection reverses handedness: the surface's own normal, which
    // is the cross product of its two parameter directions, comes out on
    // the far side of the material. Flipping every face's orientation
    // flag puts the outward normals back where they belong. The loops are
    // left exactly as they are -- a loop runs counter-clockwise in its
    // surface's own parameters, and the transform does not touch those.
    TransformCopy c;
    c.model = model;
    c.transform = transform;
    c.mirrored = determinant < 0.0;
    c.out = out;
    c.curve_map = filled(model->curves.len, sizeof(int), -1);
    c.surface_map = filled(model->surfaces.len, sizeof(int), -1);
    c.sense = xmalloc((model->surfaces.len + 1) * sizeof *c.sense);
    c.vertex_map = filled(model->vertices.len, sizeof(CadEntityId), CAD_NO_ENTITY);
    c.edge_map = filled(model->edges.len, sizeof(CadEntityId), CAD_NO_ENTITY);

    bool ok = true;
    CadEntityIds new_shells = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s < source->shells.len && ok; ++s) {
        const CadShell *shell = cad_model_shell(model, source->shells.items[s]);
        if (shell == NULL) continue;
        CadEntityIds new_faces = CAD_ENTITY_IDS_INIT;
        for (size_t f = 0; f < shell->faces.len; ++f) {
            const CadFace *face = cad_model_face(model, shell->faces.items[f]);
            if (face == NULL) continue;
            Str why = STR_INIT;
            Reparameterisation how = REPARAM_SAME;
            const int surface = map_surface(&c, face->surface, &how, &why);
            if (why.len > 0) {
                str_append(error, str_view(&why));
                str_free(&why);
                ok = false;
                break;
            }
            str_free(&why);
            const bool parameters_reversed = how == REPARAM_REVERSED;
            CadEntityIds new_loops = CAD_ENTITY_IDS_INIT;
            for (size_t l = 0; l < face->loops.len; ++l) {
                const CadLoop *loop = cad_model_loop(model, face->loops.items[l]);
                if (loop == NULL) continue;
                CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
                for (size_t k = 0; k < loop->coedges.len; ++k) {
                    const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[k]);
                    if (coedge == NULL) continue;
                    // Turning a loop round means reversing both the order
                    // its edges are visited in and the direction each is
                    // travelled; doing only the first leaves it not
                    // joining up.
                    const CadEntityId edge = map_edge(&c, coedge->edge);
                    array_push(&coedges, cad_model_add_coedge(out, edge,
                                                              parameters_reversed ? flip(coedge->orientation)
                                                                                  : coedge->orientation,
                                                              -1));
                }
                if (parameters_reversed) {
                    for (size_t a = 0, b = coedges.len; a + 1 < b; ++a, --b) {
                        const CadEntityId t = coedges.items[a];
                        coedges.items[a] = coedges.items[b - 1];
                        coedges.items[b - 1] = t;
                    }
                }
                array_push(&new_loops, cad_model_add_loop(out, coedges.items, coedges.len, loop->is_outer));
                array_free(&coedges);
            }
            const bool flip_face = c.mirrored && !parameters_reversed;
            array_push(&new_faces, cad_model_add_face(out, surface, flip_face ? flip(face->orientation) : face->orientation,
                                                      new_loops.items, new_loops.len,
                                                      str_cstr(&face->name), face->tolerance));
            array_free(&new_loops);
        }
        if (ok) array_push(&new_shells, cad_model_add_shell(out, new_faces.items, new_faces.len, shell->is_outer));
        array_free(&new_faces);
    }
    free(c.curve_map);
    free(c.surface_map);
    free(c.sense);
    free(c.vertex_map);
    free(c.edge_map);
    if (!ok) {
        array_free(&new_shells);
        return false;
    }
    *out_body = cad_model_add_body(out, new_shells.items, new_shells.len, str_cstr(&source->name));
    array_free(&new_shells);

    const CadPCurveOptions pcurve_options = CAD_PCURVE_OPTIONS_INIT;
    if (!cad_build_all_pcurves(out, &pcurve_options, error)) {
        Str t = str_from_cstr("the transformed body's p-curves could not be built: ");
        str_append(&t, str_view(error));
        str_free(error);
        *error = t;
        return false;
    }
    return true;
}

static void prefix(Str *error, Str *p) {
    str_append(p, str_view(error));
    str_free(error);
    *error = *p;
}

bool cad_pattern_body(const CadModel *model, CadEntityId body, const CadMat4 *placements, size_t count,
                      CadPatternCombine combine, const CadPatternOptions *options, CadModel *out,
                      CadEntityIds *out_bodies, Str *error) {
    str_clear(error);
    cad_model_free(out);
    out_bodies->len = 0;
    if (count == 0) {
        str_append_cstr(error, "a pattern needs at least one placement");
        return false;
    }
    if (cad_model_body(model, body) == NULL) {
        str_append_cstr(error, "no such body");
        return false;
    }

    // Placements that land a copy exactly where an earlier one already
    // is. A circular pattern of something centred on its own axis is the
    // usual way to produce these, and stacking two identical bodies is
    // the coincident-face case the boolean cannot resolve -- so they are
    // dropped here, where the reason is still visible, rather than
    // failing deep inside a classification.
    CadMat4s kept = {NULL, 0, 0};
    for (size_t p = 0; p < count; ++p) {
        const CadMat4 *placement = &placements[p];
        bool duplicate = false;
        if (options->skip_coincident) {
            for (size_t k = 0; k < kept.len; ++k) {
                double worst = 0.0;
                for (int i = 0; i < 3; ++i) {
                    for (int j = 0; j < 4; ++j) {
                        const double d = fabs(placement->m[i][j] - kept.items[k].m[i][j]);
                        if (worst < d) worst = d;  // std::max
                    }
                }
                if (worst <= 1e-9) duplicate = true;
            }
        }
        if (!duplicate) array_push(&kept, *placement);
    }

    if (combine == CAD_PATTERN_SEPARATE) {
        for (size_t i = 0; i < kept.len; ++i) {
            CadEntityId made = CAD_NO_ENTITY;
            if (!cad_transform_body(model, body, &kept.items[i], out, &made, error)) {
                Str p = str_printf("placement %zu of %zu: ", i + 1, kept.len);
                prefix(error, &p);
                array_free(&kept);
                return false;
            }
            array_push(out_bodies, made);
        }
        array_free(&kept);
        return true;
    }

    // Merged. Each copy is unioned into what is there already, one at a
    // time, because the boolean takes two bodies -- and doing it in
    // placement order means a failure names which copy could not be
    // merged rather than reporting that the pattern, as a whole, did not
    // work.
    CadModel current;
    cad_model_init(&current);
    CadEntityId current_body = CAD_NO_ENTITY;
    bool ok = cad_transform_body(model, body, &kept.items[0], &current, &current_body, error);
    for (size_t i = 1; i < kept.len && ok; ++i) {
        CadModel copy;
        cad_model_init(&copy);
        CadEntityId copy_body = CAD_NO_ENTITY;
        if (!cad_transform_body(model, body, &kept.items[i], &copy, &copy_body, error)) {
            Str p = str_printf("placement %zu: ", i + 1);
            prefix(error, &p);
            cad_model_free(&copy);
            ok = false;
            break;
        }
        CadModel merged;
        cad_model_init(&merged);
        CadBooleanReport report;
        cad_boolean_report_init(&report);
        if (!cad_boolean_operation(&current, current_body, &copy, copy_body, CAD_BOOLEAN_UNION, &merged, &report,
                                   &options->boolean)) {
            str_clear(error);
            str_appendf(error, "copy %zu of %zu could not be merged: ", i + 1, kept.len);
            str_append(error, str_view(&report.error));
            ok = false;
        } else {
            cad_model_free(&current);
            current = merged;
            cad_model_init(&merged);
            current_body = report.body;
        }
        cad_boolean_report_free(&report);
        cad_model_free(&merged);
        cad_model_free(&copy);
    }
    array_free(&kept);
    if (!ok) {
        cad_model_free(&current);
        return false;
    }
    cad_model_free(out);
    *out = current;
    array_push(out_bodies, current_body);
    return true;
}

// --- The generators ----------------------------------------------------

void cad_linear_placements(CadVec3 direction, double spacing, int count, CadMat4s *out) {
    out->len = 0;
    if (count < 1) return;
    const double length = cad_v3_length(direction);
    const CadVec3 step = length > 0.0 ? cad_v3_scale(direction, spacing / length) : cad_v3(0.0, 0.0, 0.0);
    for (int i = 0; i < count; ++i) array_push(out, cad_mat4_translation(cad_v3_scale(step, (double)i)));
}

void cad_grid_placements(CadVec3 direction_u, double spacing_u, int count_u, CadVec3 direction_v, double spacing_v,
                         int count_v, CadMat4s *out) {
    out->len = 0;
    CadMat4s vs = {NULL, 0, 0};
    CadMat4s us = {NULL, 0, 0};
    cad_linear_placements(direction_v, spacing_v, count_v, &vs);
    for (size_t j = 0; j < vs.len; ++j) {
        cad_linear_placements(direction_u, spacing_u, count_u, &us);
        for (size_t i = 0; i < us.len; ++i) array_push(out, cad_mat4_mul(&vs.items[j], &us.items[i]));
    }
    array_free(&vs);
    array_free(&us);
}

void cad_circular_placements(CadVec3 axis_point, CadVec3 axis, int count, double total_angle, bool close,
                             CadMat4s *out) {
    out->len = 0;
    if (count < 1) return;
    const double length = cad_v3_length(axis);
    if (!(length > 0.0)) return;
    const CadVec3 unit = cad_v3_scale(axis, 1.0 / length);
    // `close` spans the angle and leaves the last step open, which is what
    // a full turn wants; otherwise there is a copy at each end.
    const double divisor = close ? (double)count : (double)(count - 1 > 1 ? count - 1 : 1);
    const CadMat4 to_origin = cad_mat4_translation(cad_v3_scale(axis_point, -1.0));
    const CadMat4 from_origin = cad_mat4_translation(axis_point);
    for (int i = 0; i < count; ++i) {
        const double angle = total_angle * (double)i / divisor;
        const CadMat4 rotation = cad_mat4_rotation(unit, angle);
        const CadMat4 a = cad_mat4_mul(&from_origin, &rotation);
        array_push(out, cad_mat4_mul(&a, &to_origin));
    }
}

void cad_mirror_placements(CadVec3 plane_point, CadVec3 plane_normal, CadMat4s *out) {
    out->len = 0;
    array_push(out, cad_mat4_identity());
    array_push(out, cad_reflection(plane_point, plane_normal));
}

bool cad_sketch_placements(const CadSketch *sketch, const CadSketchId *points, size_t count, CadMat4s *out,
                           Str *error) {
    str_clear(error);
    out->len = 0;
    if (count < 2) {
        str_append_cstr(error,
                        "a sketch-driven pattern needs at least two points: the first says where the seed is and the "
                        "rest say where the copies go");
        return false;
    }
    CadVec3 *world = xmalloc(count * sizeof *world);
    for (size_t i = 0; i < count; ++i) {
        const CadSketchPoint *point = cad_sketch_get_point(sketch, points[i]);
        if (point == NULL) {
            str_appendf(error, "sketch point %d does not exist", points[i]);
            free(world);
            return false;
        }
        world[i] = cad_sketch_plane_to_world(&sketch->plane, point->position);
    }
    for (size_t i = 0; i < count; ++i) array_push(out, cad_mat4_translation(cad_v3_sub(world[i], world[0])));
    free(world);
    return true;
}
