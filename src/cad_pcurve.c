#include "cad_pcurve.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"

// std::min / std::max, NaN handling included.
static double min_d(double a, double b) { return (b < a) ? b : a; }
static double max_d(double a, double b) { return (a < b) ? b : a; }

// A surface's period in each direction, or 0 where it does not close.
// This is what makes the seam handling possible: a jump of exactly one
// period in parameter space is not a discontinuity, it is the same point
// named twice.
static void surface_periods(const CadSurface *surface, const CadTolerance *tolerance, double *period_u,
                            double *period_v) {
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
    *period_u = cad_surface_is_closed_u(surface, tolerance) ? (u_hi - u_lo) : 0.0;
    *period_v = cad_surface_is_closed_v(surface, tolerance) ? (v_hi - v_lo) : 0.0;
}

// Is the surface degenerate here -- a pole, where the two tangents are
// parallel (or one vanishes) and the parameterization collapses? At such
// a point the projection's u is meaningless and must come from elsewhere.
static bool is_degenerate_at(const CadSurface *surface, double u, double v, CadVec3s *ders) {
    cad_surface_derivatives(surface, u, v, 1, ders);
    // Row-major [k][l]: [1][0] is d/du, [0][1] is d/dv.
    const CadVec3 su = ders->items[2], sv = ders->items[1];
    const double area = cad_v3_length(cad_v3_cross(su, sv));
    const double scale = cad_v3_length(su) * cad_v3_length(sv);
    // Relative, not absolute: a large surface has large tangents, and an
    // absolute threshold would call every big patch degenerate.
    return scale <= 0.0 || area <= scale * 1e-9;
}

// Shifts `value` by whole periods to land as close to `reference` as
// possible. The whole of the seam logic, in one line of arithmetic.
static double unwrap_toward(double value, double reference, double period) {
    if (period <= 0.0) return value;
    return value - period * round((value - reference) / period);
}

// Projects one 3D point into a surface's parameter space, seeded near a
// previous answer so that seams unwrap continuously and poles inherit a
// sensible u.
static CadVec2 project_sample(const CadSurface *surface, CadVec3 point, CadVec2 previous, bool have_previous,
                              double period_u, double period_v, const CadTolerance *tolerance, CadVec3s *ders) {
    double u = 0.0;
    double v = 0.0;
    cad_surface_closest_point(surface, point, &u, &v, NULL, tolerance, 24);
    if (!have_previous) return cad_v2(u, v);
    // At a pole the returned u is arbitrary, so keep the previous one --
    // the p-curve then runs straight to the pole rather than jumping
    // sideways along a parameter that does not correspond to any motion.
    if (is_degenerate_at(surface, u, v, ders)) return cad_v2(previous.x, v);
    return cad_v2(unwrap_toward(u, previous.x, period_u), unwrap_toward(v, previous.y, period_v));
}

// Recognises samples that lie on a straight line in parameter space and
// returns it exactly. Worth doing rather than always fitting: an edge on
// a plane, a seam, and every isoparametric edge all produce straight
// p-curves, which is most p-curves in most models -- and an exact line
// beats a spline that merely passes through the samples.
static bool try_fit_line(const CadVec2s *samples, double tolerance, CadCurve3 *out) {
    if (samples->len < 2) return false;
    const CadVec2 start = samples->items[0];
    const CadVec2 end = samples->items[samples->len - 1];
    const CadVec2 direction = cad_v2_sub(end, start);
    const double length = cad_v2_length(direction);
    if (length <= 0.0) return false;
    const CadVec2 unit = cad_v2_div(direction, length);
    for (size_t i = 0; i < samples->len; ++i) {
        const CadVec2 offset = cad_v2_sub(samples->items[i], start);
        const double across = fabs(cad_v2_cross(offset, unit));
        const double along = cad_v2_dot(offset, unit);
        if (across > tolerance) return false;
        // Also require monotone progress: a curve that doubles back is
        // not a segment even if every sample is on the infinite line.
        if (along < -tolerance || along > length + tolerance) return false;
    }
    *out = cad_line3_from_points(cad_v3(start.x, start.y, 0.0), cad_v3(end.x, end.y, 0.0));
    return true;
}

// Recognises samples that lie on a circle in parameter space and returns
// it exactly. The case that makes this worth having is the commonest
// trimmed face there is: a circular edge bounding a planar face -- a
// cylinder's cap, a hole's rim, a disc. Fitting a spline through 64
// samples of a circle leaves about 4e-7 of error, which is above the
// default tolerance and would make every such face fail validation for
// no better reason than that nobody looked for the circle.
static bool try_fit_circle(const CadVec2s *samples, double tolerance, CadCurve3 *out) {
    const size_t n = samples->len;
    if (n < 4) return false;
    // Three well-separated samples determine the circle; the rest verify
    // it. Picking them a third of the way apart avoids the near-collinear
    // configuration that three adjacent samples would give.
    const CadVec2 a = samples->items[0];
    const CadVec2 b = samples->items[n / 3];
    const CadVec2 c = samples->items[2 * n / 3];
    const CadTolerance default_tolerance = CAD_TOLERANCE_INIT;
    CadCurve3 circle;
    if (!cad_circle3_from_three_points(cad_v3(a.x, a.y, 0.0), cad_v3(b.x, b.y, 0.0), cad_v3(c.x, c.y, 0.0), &circle,
                                       &default_tolerance)) {
        return false;
    }
    const CadVec2 center = cad_v2(circle.as.circle.center.x, circle.as.circle.center.y);
    const double radius = circle.as.circle.radius;
    for (size_t i = 0; i < n; ++i) {
        if (fabs(cad_v2_length(cad_v2_sub(samples->items[i], center)) - radius) > tolerance) return false;
    }
    // Rebuild with a frame and sweep matching the samples' own direction,
    // so the p-curve runs the way the coedge does rather than whichever
    // way the three-point construction happened to orient it.
    const CadVec2 first = cad_v2_sub(samples->items[0], center);
    const CadVec2 last = cad_v2_sub(samples->items[n - 1], center);
    const CadVec2 middle = cad_v2_sub(samples->items[n / 2], center);
    const double start_angle = atan2(first.y, first.x);
    double mid_angle = atan2(middle.y, middle.x) - start_angle;
    double end_angle = atan2(last.y, last.x) - start_angle;
    // Unwrap the sweep so it is monotone from the start, in whichever
    // direction the middle sample says the curve actually goes.
    while (mid_angle < 0.0) mid_angle += CAD_TWO_PI;
    while (end_angle <= 0.0) end_angle += CAD_TWO_PI;
    const CadVec3 x_axis = cad_v3(first.x / radius, first.y / radius, 0.0);
    if (mid_angle > end_angle) {
        // Travelling clockwise: flip the frame's y axis and re-measure.
        const CadVec3 y_axis = cad_v3_cross(cad_v3(0.0, 0.0, -1.0), x_axis);
        double sweep = -end_angle + CAD_TWO_PI;
        if (sweep <= 0.0) sweep += CAD_TWO_PI;
        *out = cad_circle3_make(cad_v3(center.x, center.y, 0.0), x_axis, y_axis, radius, 0.0, sweep);
        return true;
    }
    const CadVec3 y_axis = cad_v3_cross(cad_v3(0.0, 0.0, 1.0), x_axis);
    *out = cad_circle3_make(cad_v3(center.x, center.y, 0.0), x_axis, y_axis, radius, 0.0, end_angle);
    return true;
}

CadVec2 cad_pcurve_point(const CadCurve3 *pcurve, double t) {
    const CadVec3 p = cad_curve3_point(pcurve, t);
    return cad_v2(p.x, p.y);
}

CadVec2 cad_pcurve_tangent(const CadCurve3 *pcurve, double t) {
    CadVec3s ders = {NULL, 0, 0};
    cad_curve3_derivatives(pcurve, t, 1, &ders);
    const CadVec2 out = cad_v2(ders.items[1].x, ders.items[1].y);
    array_free(&ders);
    return out;
}

// A sample sitting exactly on a degenerate point of the surface -- a
// sphere's pole, a cone's apex -- has one parameter that means nothing:
// every value of it maps to the same point, so the inversion returns
// whichever one the arithmetic happened to land on. That is decided by
// the last bit of a cosine which is supposed to be zero, and it comes out
// differently depending on how the edge's parameters were written down.
//
// Found by reading a sphere back from a STEP file. The file carried the
// same seam as the sphere it was written from, described with its
// parameters a full turn along -- the same arc by every geometric
// measure -- and the seam projected to a different place in parameter
// space, leaving a face whose boundary crossed its own middle.
//
// The free parameter is taken from the nearest sample that is not
// degenerate. Which one is free is not assumed: it is whichever
// derivative vanished.
static void fix_degenerate_samples(const CadSurface *surface, CadVec2s *samples, CadVec3s *ders) {
    const size_t count = samples->len;
    if (count < 2) return;
    int *free_axis = malloc(count * sizeof *free_axis);  // 0 = u is meaningless, 1 = v is
    bool any = false;
    for (size_t i = 0; i < count; ++i) {
        free_axis[i] = -1;
        const CadVec2 uv = samples->items[i];
        cad_surface_derivatives(surface, uv.x, uv.y, 1, ders);
        const double du = cad_v3_length_squared(ders->items[2]);
        const double dv = cad_v3_length_squared(ders->items[1]);
        const double scale = max_d(du, dv);
        if (!(scale > 0.0)) continue;
        if (du <= scale * 1e-18) {
            free_axis[i] = 0;
            any = true;
        } else if (dv <= scale * 1e-18) {
            free_axis[i] = 1;
            any = true;
        }
    }
    if (any) {
        CadVec2 *s = samples->items;
        for (size_t i = 1; i < count; ++i) {
            if (free_axis[i] >= 0 && free_axis[i - 1] < 0) {
                if (free_axis[i] == 0) s[i].x = s[i - 1].x;
                else s[i].y = s[i - 1].y;
                free_axis[i] = -1;
            }
        }
        for (size_t i = count - 1; i > 0; --i) {
            if (free_axis[i - 1] >= 0 && free_axis[i] < 0) {
                if (free_axis[i - 1] == 0) s[i - 1].x = s[i].x;
                else s[i - 1].y = s[i].y;
                free_axis[i - 1] = -1;
            }
        }
    }
    free(free_axis);
}

// "<what> <id> <problem>", as the error.
static void set_error(Str *error, const char *what, int id, const char *problem) {
    str_clear(error);
    str_appendf(error, "%s %d %s", what, id, problem);
}

static void free_samples(CadVec2s *per_coedge, size_t count) {
    for (size_t i = 0; i < count; ++i) array_free(&per_coedge[i]);
    free(per_coedge);
}

static void shift_samples(CadVec2s *samples, double shift_u, double shift_v) {
    for (size_t k = 0; k < samples->len; ++k) {
        samples->items[k].x += shift_u;
        samples->items[k].y += shift_v;
    }
}

bool cad_build_loop_pcurves(CadModel *model, CadEntityId loop_id, const CadPCurveOptions *options, Str *error) {
    const CadLoop *loop = cad_model_loop(model, loop_id);
    if (loop == NULL) {
        str_clear(error);
        str_append_cstr(error, "no such loop");
        return false;
    }
    const CadFace *face = cad_model_face(model, loop->face);
    if (face == NULL) {
        set_error(error, "loop", loop_id, "has no face");
        return false;
    }
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    if (surface == NULL) {
        set_error(error, "face", face->id, "has no surface");
        return false;
    }
    double period_u = 0.0;
    double period_v = 0.0;
    surface_periods(surface, &options->tolerance, &period_u, &period_v);
    double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
    cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);

    const int sample_count = (3 < options->sample_count) ? options->sample_count : 3;
    CadVec3s ders = {NULL, 0, 0};

    // Pass one: sample every coedge in its own traversal direction,
    // unwrapping within the coedge only. The result is continuous along
    // each coedge but each may sit on the wrong side of a seam.
    const size_t count = loop->coedges.len;
    CadVec2s *per_coedge = calloc(count > 0 ? count : 1, sizeof *per_coedge);
    for (size_t c = 0; c < count; ++c) {
        const CadEntityId coedge_id = loop->coedges.items[c];
        const CadCoEdge *coedge = cad_model_coedge(model, coedge_id);
        const CadEdge *edge = coedge != NULL ? cad_model_edge(model, coedge->edge) : NULL;
        const CadCurve3 *curve = edge != NULL ? cad_model_curve_at(model, edge->curve) : NULL;
        if (coedge == NULL) set_error(error, "loop", loop_id, "references a missing coedge");
        else if (edge == NULL) set_error(error, "coedge", coedge_id, "references a missing edge");
        else if (curve == NULL) set_error(error, "edge", edge->id, "has no curve");
        if (curve == NULL) {
            free_samples(per_coedge, count);
            array_free(&ders);
            return false;
        }
        CadVec2s *samples = &per_coedge[c];
        array_reserve(samples, (size_t)sample_count);
        CadVec2 previous = cad_v2(0.0, 0.0);
        bool have_previous = false;
        for (int i = 0; i < sample_count; ++i) {
            const double fraction = (double)i / (double)(sample_count - 1);
            // Traverse in the coedge's direction, so the p-curve runs the
            // way the loop does.
            const double t = coedge->orientation == CAD_FORWARD
                                 ? edge->t_start + fraction * (edge->t_end - edge->t_start)
                                 : edge->t_end - fraction * (edge->t_end - edge->t_start);
            const CadVec3 point = cad_curve3_point(curve, t);
            const CadVec2 uv = project_sample(surface, point, previous, have_previous, period_u, period_v,
                                              &options->tolerance, &ders);
            array_push(samples, uv);
            previous = uv;
            have_previous = true;
        }
        fix_degenerate_samples(surface, samples, &ders);
    }
    array_free(&ders);
    if (count == 0) {
        set_error(error, "loop", loop_id, "has no coedges");
        free_samples(per_coedge, count);
        return false;
    }

    // Pass two: place each coedge that lies on a seam.
    //
    // This is the part that cannot be done by chaining each coedge to its
    // predecessor, and it took a wrong implementation to make that
    // obvious. A sphere's face is bounded by *one* seam edge used twice;
    // chaining places the second use next to where the first ended, so
    // both land on the same side of the parameter rectangle and the loop
    // encloses zero area. The two uses have to end up a full period
    // apart, and nothing local to either one says so.
    //
    // The rule that does work is geometric: for a counter-clockwise outer
    // loop the face's interior lies to the *left* of the direction of
    // travel. On a u-seam, travelling in +v puts "left" at -u, so the
    // coedge belongs at u_hi (the interior is below it); travelling in -v
    // puts it at u_lo. A v-seam is the same statement rotated: +u belongs
    // at v_lo, -u at v_hi.
    //
    // Checked against all three periodic primitives -- it reproduces what
    // the cylinder and torus already had, and fixes the sphere.
    const double seam_tolerance = 1e-9;
    bool *placed = calloc(count, sizeof *placed);
    for (size_t i = 0; i < count; ++i) {
        CadVec2s *samples = &per_coedge[i];
        if (samples->len < 2) continue;
        CadVec2 *s = samples->items;
        const size_t n = samples->len;

        if (period_u > 0.0) {
            // Constant in u, and that constant is on the domain boundary
            // modulo the period?
            double min_u = s[0].x;
            double max_u = s[0].x;
            for (size_t k = 0; k < n; ++k) {
                min_u = min_d(min_u, s[k].x);
                max_u = max_d(max_u, s[k].x);
            }
            const double offset_from_boundary = fabs(unwrap_toward(min_u, u_lo, period_u) - u_lo);
            if (max_u - min_u <= seam_tolerance && offset_from_boundary <= seam_tolerance) {
                const double dv = s[n - 1].y - s[0].y;
                const double target = (dv >= 0.0) ? u_hi : u_lo;
                for (size_t k = 0; k < n; ++k) s[k].x = target;
                placed[i] = true;
                continue;
            }
        }
        if (period_v > 0.0) {
            double min_v = s[0].y;
            double max_v = s[0].y;
            for (size_t k = 0; k < n; ++k) {
                min_v = min_d(min_v, s[k].y);
                max_v = max_d(max_v, s[k].y);
            }
            const double offset_from_boundary = fabs(unwrap_toward(min_v, v_lo, period_v) - v_lo);
            if (max_v - min_v <= seam_tolerance && offset_from_boundary <= seam_tolerance) {
                const double du = s[n - 1].x - s[0].x;
                const double target = (du >= 0.0) ? v_lo : v_hi;
                for (size_t k = 0; k < n; ++k) s[k].y = target;
                placed[i] = true;
                continue;
            }
        }
    }

    // Pass three: everything not on a seam is placed by continuity with a
    // neighbour that has been, falling back to the domain's centre when
    // the loop has no seam at all (the ordinary case, where any placement
    // works because nothing is ambiguous).
    for (size_t pass = 0; pass < count; ++pass) {
        bool progress = false;
        for (size_t i = 0; i < count; ++i) {
            if (placed[i]) continue;
            const size_t previous = (i + count - 1) % count;
            const size_t next = (i + 1) % count;
            const CadVec2 *anchor = NULL;
            if (placed[previous]) {
                anchor = &per_coedge[previous].items[per_coedge[previous].len - 1];
            } else if (placed[next]) {
                anchor = &per_coedge[next].items[0];
            }
            if (anchor == NULL) continue;
            const CadVec2 reference = *anchor;
            const CadVec2 start =
                placed[previous] ? per_coedge[i].items[0] : per_coedge[i].items[per_coedge[i].len - 1];
            const double shift_u = unwrap_toward(start.x, reference.x, period_u) - start.x;
            const double shift_v = unwrap_toward(start.y, reference.y, period_v) - start.y;
            shift_samples(&per_coedge[i], shift_u, shift_v);
            placed[i] = true;
            progress = true;
        }
        if (!progress) break;
    }
    for (size_t i = 0; i < count; ++i) {
        if (placed[i]) continue;
        const double anchor_u = 0.5 * (u_lo + u_hi);
        const double anchor_v = 0.5 * (v_lo + v_hi);
        const CadVec2 start = per_coedge[i].items[0];
        const double shift_u = unwrap_toward(start.x, anchor_u, period_u) - start.x;
        const double shift_v = unwrap_toward(start.y, anchor_v, period_v) - start.y;
        shift_samples(&per_coedge[i], shift_u, shift_v);
        placed[i] = true;
    }
    free(placed);

    // Pass four: fit and attach.
    bool ok = true;
    for (size_t i = 0; i < count && ok; ++i) {
        const CadVec2s *samples = &per_coedge[i];
        CadCurve3 pcurve;
        if (!try_fit_line(samples, options->fit_tolerance, &pcurve) &&
            !try_fit_circle(samples, options->fit_tolerance, &pcurve)) {
            CadVec3 *lifted = malloc((samples->len > 0 ? samples->len : 1) * sizeof *lifted);
            for (size_t k = 0; k < samples->len; ++k) lifted[k] = cad_v3(samples->items[k].x, samples->items[k].y, 0.0);
            const int last = (int)samples->len - 1;
            const int degree = (last < options->fit_degree) ? last : options->fit_degree;
            const bool fitted =
                cad_nurbs_curve3_interpolate(lifted, samples->len, degree, CAD_PARAMETERIZATION_CENTRIPETAL, &pcurve);
            free(lifted);
            if (!fitted) {
                str_clear(error);
                str_appendf(error, "could not fit a p-curve for coedge %d", loop->coedges.items[i]);
                ok = false;
                break;
            }
        }
        const int index = cad_model_add_pcurve(model, pcurve);
        CadCoEdge *coedge = cad_model_coedge_mut(model, loop->coedges.items[i]);
        if (coedge != NULL) coedge->pcurve = index;
    }
    free_samples(per_coedge, count);
    return ok;
}

bool cad_build_all_pcurves(CadModel *model, const CadPCurveOptions *options, Str *error) {
    for (size_t l = 0; l < model->loops.len; ++l) {
        const CadLoop *loop = &model->loops.items[l];
        bool needs_build = false;
        for (size_t k = 0; k < loop->coedges.len; ++k) {
            const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[k]);
            if (coedge != NULL && coedge->pcurve < 0) needs_build = true;
        }
        if (!needs_build) continue;
        if (!cad_build_loop_pcurves(model, loop->id, options, error)) return false;
    }
    return true;
}

double cad_loop_signed_area(const CadModel *model, CadEntityId loop_id, int samples_per_coedge) {
    const CadLoop *loop = cad_model_loop(model, loop_id);
    if (loop == NULL) return 0.0;
    CadVec2s polygon = {NULL, 0, 0};
    const int steps = (2 < samples_per_coedge) ? samples_per_coedge : 2;
    for (size_t c = 0; c < loop->coedges.len; ++c) {
        const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[c]);
        if (coedge == NULL) continue;
        const CadCurve3 *pcurve = cad_model_pcurve_at(model, coedge->pcurve);
        if (pcurve == NULL) {
            array_free(&polygon);
            return 0.0;
        }
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(pcurve, &lo, &hi);
        for (int i = 0; i < steps; ++i) {
            const double t = lo + (hi - lo) * (double)i / (double)steps;
            array_push(&polygon, cad_pcurve_point(pcurve, t));
        }
        array_push(&polygon, cad_pcurve_point(pcurve, hi));
    }
    if (polygon.len < 3) {
        array_free(&polygon);
        return 0.0;
    }
    // Shoelace. Any gap between one coedge's end and the next one's start
    // is closed by the straight segment the polygon already implies --
    // see this function's note in the header on why that is correct for a
    // pole rather than a defect being hidden.
    double twice_area = 0.0;
    for (size_t i = 0; i < polygon.len; ++i) {
        twice_area += cad_v2_cross(polygon.items[i], polygon.items[(i + 1) % polygon.len]);
    }
    array_free(&polygon);
    return 0.5 * twice_area;
}
