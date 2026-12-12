#include "cad_classify.h"

#include <math.h>
#include <stdlib.h>

#include "base/array.h"
#include "base/sort.h"
#include "cad_pcurve.h"

// Samples a loop's p-curves into a polygon in parameter space. The same
// construction the tessellator uses, and for the same reason: a polygon
// is what a containment test can be run against. Empty when the loop, a
// coedge or a p-curve is missing.
static void loop_polygon(const CadModel *model, CadEntityId loop_id, int samples_per_coedge, CadVec2s *polygon) {
    array_clear(polygon);
    const CadLoop *loop = cad_model_loop(model, loop_id);
    if (loop == NULL) return;
    for (size_t c = 0; c < loop->coedges.len; ++c) {
        const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[c]);
        const CadCurve3 *pcurve = coedge != NULL ? cad_model_pcurve_at(model, coedge->pcurve) : NULL;
        if (pcurve == NULL) {
            array_clear(polygon);
            return;
        }
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(pcurve, &lo, &hi);
        // Inclusive of the end point. Stopping one step short leaves the
        // polygon not reaching the corners of the parameter region, and
        // those corners are exactly where the interesting points are: a
        // sphere's poles sit at the top and bottom of its rectangle, and
        // a polygon that stops short of them puts them outside the face.
        // The duplicate where one coedge's end meets the next one's start
        // is a zero-length segment, which both the crossing test and the
        // distance test below handle without special-casing.
        for (int i = 0; i <= samples_per_coedge; ++i) {
            const double t = lo + (hi - lo) * (double)i / (double)samples_per_coedge;
            array_push(polygon, cad_pcurve_point(pcurve, t));
        }
    }
}

static bool point_in_polygon(CadVec2 p, const CadVec2s *polygon) {
    bool inside = false;
    const size_t n = polygon->len;
    if (n < 3) return false;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const CadVec2 a = polygon->items[i];
        const CadVec2 b = polygon->items[j];
        if ((a.y > p.y) != (b.y > p.y)) {
            const double x = (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x;
            if (p.x < x) inside = !inside;
        }
    }
    return inside;
}

// How close a parameter point is to a loop's boundary polygon, in
// parameter space. Used to notice that a ray hit an edge rather than a
// face's interior -- the degeneracy that makes crossing parity wrong.
static double distance_to_polygon(CadVec2 p, const CadVec2s *polygon) {
    double best = 1e300;
    const size_t n = polygon->len;
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const CadVec2 a = polygon->items[j];
        const CadVec2 b = polygon->items[i];
        const CadVec2 edge = cad_v2_sub(b, a);
        const double length_squared = cad_v2_length_squared(edge);
        double t = 0.0;
        if (length_squared > 0.0) t = cad_clamp(cad_v2_dot(cad_v2_sub(p, a), edge) / length_squared, 0.0, 1.0);
        const double d = cad_v2_length(cad_v2_sub(p, cad_v2_add(a, cad_v2_scale(edge, t))));
        best = (d < best) ? d : best;  // std::min(best, d)
    }
    return best;
}

// A deterministic spread of ray directions. Deterministic matters: a
// classification that depends on a random number is a classification that
// cannot be reproduced when it goes wrong.
static CadVec3 ray_direction(int attempt) {
    static const CadVec3 directions[8] = {
        {1.0, 0.0, 0.0},
        {0.7071067811865476, 0.5773502691896258, 0.4082482904638631},
        {-0.3333333333333333, 0.8164965809277261, 0.4714045207910317},
        {0.2672612419124244, -0.5345224838248488, 0.8017837257372732},
        {-0.6, 0.48, -0.64},
        {0.4364357804719848, 0.8728715609439696, -0.2182178902359924},
        {-0.5144957554275265, -0.2572478777137632, 0.8181884472346283},
        {0.1543033499620919, -0.7715167498104595, -0.6172133998483676},
    };
    return cad_v3_normalized(directions[(size_t)attempt % 8]);
}

bool cad_point_in_face(const CadModel *model, CadEntityId face_id, double u, double v) {
    const CadFace *face = cad_model_face(model, face_id);
    if (face == NULL) return false;
    const CadVec2 p = cad_v2(u, v);
    bool inside_outer = false;
    bool result = true;
    CadVec2s polygon = {NULL, 0, 0};
    for (size_t l = 0; l < face->loops.len && result; ++l) {
        const CadEntityId loop_id = face->loops.items[l];
        const CadLoop *loop = cad_model_loop(model, loop_id);
        if (loop == NULL) {
            result = false;
            break;
        }
        loop_polygon(model, loop_id, 24, &polygon);
        if (polygon.len < 3) {
            result = false;
            break;
        }

        // A face includes its own boundary, and points *on* that boundary
        // are not rare: an edge is on two faces, and a sphere's poles sit
        // exactly on the top and bottom of its parameter rectangle. Ray
        // crossing is undefined there -- whether it reports inside
        // depends on which side of an exactly-coincident edge the
        // arithmetic lands -- so proximity to the boundary is tested
        // first and answers "yes" without asking the parity question.
        CadBox3 extent = cad_box3_empty();
        for (size_t k = 0; k < polygon.len; ++k) cad_box3_expand(&extent, cad_v3(polygon.items[k].x, polygon.items[k].y, 0.0));
        const double scaled = cad_v3_length(cad_box3_extent(&extent)) * 1e-9;
        const double on_boundary = (1e-12 < scaled) ? scaled : 1e-12;  // std::max(1e-12, scaled)
        const bool near_edge = distance_to_polygon(p, &polygon) <= on_boundary;
        const bool inside = near_edge || point_in_polygon(p, &polygon);
        if (loop->is_outer) {
            if (!inside) result = false;
            inside_outer = true;
        } else if (inside && !near_edge) {
            // Strictly inside a hole means outside the face; on the
            // hole's own rim it is still on the face.
            result = false;
        }
    }
    array_free(&polygon);
    return result && inside_outer;
}

// Nearest first (std::sort with `a.distance < b.distance`).
static int hit_nearer(const void *x, const void *y, void *ctx) {
    (void)ctx;
    const double a = ((const CadRayHit *)x)->distance, b = ((const CadRayHit *)y)->distance;
    return a < b ? -1 : (b < a ? 1 : 0);
}

void cad_cast_ray(const CadModel *model, CadEntityId body_id, CadVec3 origin, CadVec3 direction,
                  const CadClassifyOptions *options, CadRayHits *out) {
    array_clear(out);
    const CadBody *body = cad_model_body(model, body_id);
    if (body == NULL) return;
    const CadVec3 unit = cad_v3_normalized(direction);
    // Long enough to leave any body in the model.
    const CadBox3 bounds = cad_model_bounds(model);
    const double reach = cad_box3_is_empty(&bounds) ? 1.0 : cad_box3_diagonal(&bounds) * 4.0 + 1.0;
    const CadCurve3 ray = cad_line3_make(origin, unit, 0.0, reach);

    CadCurveSurfaceHits hits = {NULL, 0, 0};
    for (size_t s = 0; s < body->shells.len; ++s) {
        const CadShell *shell = cad_model_shell(model, body->shells.items[s]);
        if (shell == NULL) continue;
        for (size_t f = 0; f < shell->faces.len; ++f) {
            const CadEntityId face_id = shell->faces.items[f];
            const CadFace *face = cad_model_face(model, face_id);
            if (face == NULL) continue;
            const CadSurface *surface = cad_model_surface_at(model, face->surface);
            if (surface == NULL) continue;
            CadIntersectOptions ray_options = options->intersect;
            if (ray_options.samples < options->ray_samples) ray_options.samples = options->ray_samples;
            cad_intersect_curve_surface(&ray, surface, &ray_options, &hits);
            for (size_t h = 0; h < hits.len; ++h) {
                const CadCurveSurfaceHit *hit = &hits.items[h];
                if (hit->t <= options->intersect.tolerance.linear) continue;  // behind or at the origin
                if (!cad_point_in_face(model, face_id, hit->u, hit->v)) continue;
                CadRayHit entry;
                entry.distance = hit->t;
                entry.face = face_id;
                entry.point = hit->point;
                entry.normal = cad_model_face_normal(model, face_id, hit->u, hit->v);
                entry.u = hit->u;
                entry.v = hit->v;
                array_push(out, entry);
            }
        }
    }
    array_free(&hits);
    sort_like_std(out->items, out->len, sizeof *out->items, hit_nearer, NULL);
}

CadPointClass cad_classify_point(const CadModel *model, CadEntityId body_id, CadVec3 point,
                                 const CadClassifyOptions *options) {
    const CadBody *body = cad_model_body(model, body_id);
    if (body == NULL) return CAD_POINT_OUTSIDE;

    // On the boundary? Checked first and separately, because a point on a
    // face is neither inside nor outside and no amount of ray casting
    // will say so reliably.
    for (size_t s = 0; s < body->shells.len; ++s) {
        const CadShell *shell = cad_model_shell(model, body->shells.items[s]);
        if (shell == NULL) continue;
        for (size_t f = 0; f < shell->faces.len; ++f) {
            const CadEntityId face_id = shell->faces.items[f];
            const CadFace *face = cad_model_face(model, face_id);
            if (face == NULL) continue;
            const CadSurface *surface = cad_model_surface_at(model, face->surface);
            if (surface == NULL) continue;
            double u = 0.0;
            double v = 0.0;
            CadVec3 on_surface;
            if (!cad_surface_closest_point(surface, point, &u, &v, &on_surface, &options->intersect.tolerance, 24))
                continue;
            if (!cad_tol_same_point3(&options->intersect.tolerance, point, on_surface)) continue;
            if (cad_point_in_face(model, face_id, u, v)) return CAD_POINT_BOUNDARY;
        }
    }

    // Crossing parity, retried on a different ray when the first one was
    // unlucky. A ray is unlucky when it passes within tolerance of a
    // face's boundary in parameter space (so it may have hit an edge, and
    // been counted once, twice or not at all) or grazes a face
    // tangentially. Detecting and re-firing is far more reliable than
    // trying to decide such a hit correctly.
    const int attempts = (1 < options->max_ray_attempts) ? options->max_ray_attempts : 1;
    CadRayHits hits = {NULL, 0, 0};
    CadPointClass result = CAD_POINT_OUTSIDE;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        const CadVec3 direction = ray_direction(attempt);
        cad_cast_ray(model, body_id, point, direction, options, &hits);
        bool unlucky = false;
        for (size_t i = 0; i < hits.len; ++i) {
            // Grazing: the ray lies in the face's tangent plane, so
            // whether it "crossed" is not determined.
            if (fabs(cad_v3_dot(direction, hits.items[i].normal)) <= options->grazing_threshold) unlucky = true;
            // Through an edge or vertex: two hits at the same place, or a
            // hit close to the face's boundary in parameter space.
            if (i > 0 && fabs(hits.items[i].distance - hits.items[i - 1].distance) <=
                             options->intersect.tolerance.linear * 10.0) {
                unlucky = true;
            }
            // Proximity to a face's boundary in parameter space is
            // deliberately *not* treated as unlucky. Much of that
            // boundary is a seam -- a cylinder's or sphere's parameter
            // rectangle has two sides that are not edges of the solid at
            // all, only of its parameterization -- and a ray crossing
            // there is perfectly well defined. Hitting a *real* edge
            // shows up instead as two hits at the same distance, which
            // the test above already catches.
        }
        if (unlucky) continue;
        result = (hits.len % 2 == 1) ? CAD_POINT_INSIDE : CAD_POINT_OUTSIDE;
        break;
    }
    array_free(&hits);
    // Every ray degenerate leaves OUTSIDE. Saying so is a guess, but
    // there is no better answer available and a caller that cares can
    // move the point; what matters is that this is reached only in
    // genuinely pathological configurations, not silently in ordinary use.
    return result;
}
