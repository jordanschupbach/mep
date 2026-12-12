#include "cad_validate.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/sort.h"
#include "cad_pcurve.h"
#include "cad_surface.h"

CadValidationOptions cad_validation_options_default(void) {
    CadValidationOptions o;
    o.tolerance = cad_tolerance_default();
    o.samples_per_edge = 16;
    o.check_geometry = true;
    o.require_closed_shells = true;
    return o;
}

void cad_validation_report_init(CadValidationReport *report) {
    report->diagnostics = (CadDiagnostics){NULL, 0, 0};
    report->body_genus = (CadInts){NULL, 0, 0};
}

static void clear_report(CadValidationReport *report) {
    for (size_t i = 0; i < report->diagnostics.len; i++) {
        str_free(&report->diagnostics.items[i].category);
        str_free(&report->diagnostics.items[i].message);
    }
    report->diagnostics.len = 0;
    report->body_genus.len = 0;
}

void cad_validation_report_free(CadValidationReport *report) {
    clear_report(report);
    array_free(&report->diagnostics);
    array_free(&report->body_genus);
}

int cad_validation_report_error_count(const CadValidationReport *report) {
    int count = 0;
    for (size_t i = 0; i < report->diagnostics.len; i++) {
        if (report->diagnostics.items[i].severity == CAD_SEVERITY_ERROR) ++count;
    }
    return count;
}

int cad_validation_report_warning_count(const CadValidationReport *report) {
    return (int)report->diagnostics.len - cad_validation_report_error_count(report);
}

bool cad_validation_report_ok(const CadValidationReport *report) {
    return cad_validation_report_error_count(report) == 0;
}

Str cad_validation_report_summary(const CadValidationReport *report) {
    Str text = STR_INIT;
    if (report->diagnostics.len == 0) {
        str_set(&text, sv_from_cstr("valid"));
        return text;
    }
    str_appendf(&text, "%d error(s), %d warning(s):", cad_validation_report_error_count(report),
                cad_validation_report_warning_count(report));
    for (size_t i = 0; i < report->diagnostics.len; i++) {
        const CadDiagnostic *d = &report->diagnostics.items[i];
        str_append_cstr(&text, "\n  [");
        str_append_cstr(&text, d->severity == CAD_SEVERITY_ERROR ? "error" : "warning");
        str_append_cstr(&text, "] ");
        str_append(&text, str_view(&d->category));
        str_append_cstr(&text, ": ");
        str_append(&text, str_view(&d->message));
    }
    return text;
}

// Takes ownership of `message`.
static void report_take(CadValidationReport *report, CadSeverity severity, const char *category, Str *message,
                        CadEntityId entity) {
    CadDiagnostic diagnostic;
    diagnostic.severity = severity;
    diagnostic.category = str_from_cstr(category);
    diagnostic.message = *message;
    *message = (Str)STR_INIT;
    diagnostic.entity = entity;
    array_push(&report->diagnostics, diagnostic);
}

// std::max(a, b): a unless a < b.
static double max_like_std(double a, double b) { return a < b ? b : a; }

// --- Structural ------------------------------------------------------

static void check_face_loops(const CadModel *model, const CadFace *face, CadValidationReport *report) {
    Str m = STR_INIT;
    if (face->loops.len == 0) {
        str_appendf(&m, "face %d has no loops, so it bounds nothing", face->id);
        report_take(report, CAD_SEVERITY_ERROR, "face-no-loops", &m, face->id);
        return;
    }
    int outer = 0;
    for (size_t i = 0; i < face->loops.len; i++) {
        const CadEntityId l = face->loops.items[i];
        const CadLoop *loop = cad_model_loop(model, l);
        if (loop == NULL) {
            str_appendf(&m, "face %d references missing loop %d", face->id, l);
            report_take(report, CAD_SEVERITY_ERROR, "dangling-reference", &m, face->id);
            continue;
        }
        if (loop->is_outer) ++outer;
        if (loop->coedges.len == 0) {
            str_appendf(&m, "loop %d has no coedges", l);
            report_take(report, CAD_SEVERITY_ERROR, "empty-loop", &m, l);
        }
    }
    if (outer != 1) {
        str_appendf(&m, "face %d has %d outer loops; exactly one is required", face->id, outer);
        report_take(report, CAD_SEVERITY_ERROR, "face-outer-loops", &m, face->id);
    }
    if (cad_model_surface_at(model, face->surface) == NULL) {
        str_appendf(&m, "face %d has no surface", face->id);
        report_take(report, CAD_SEVERITY_ERROR, "dangling-reference", &m, face->id);
    }
}

static void check_loop_closure(const CadModel *model, const CadLoop *loop, const CadValidationOptions *options,
                               CadValidationReport *report) {
    const size_t count = loop->coedges.len;
    if (count == 0) return;
    Str m = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        const CadEntityId current = loop->coedges.items[i];
        const CadEntityId next = loop->coedges.items[(i + 1) % count];
        const CadCoEdge *coedge = cad_model_coedge(model, current);
        if (coedge == NULL) {
            str_appendf(&m, "loop %d references missing coedge %d", loop->id, current);
            report_take(report, CAD_SEVERITY_ERROR, "dangling-reference", &m, loop->id);
            return;
        }
        if (cad_model_edge(model, coedge->edge) == NULL) {
            str_appendf(&m, "coedge %d references missing edge %d", current, coedge->edge);
            report_take(report, CAD_SEVERITY_ERROR, "dangling-reference", &m, current);
            return;
        }
        // Topological closure: the vertex chain must join up.
        const CadEntityId end_vertex = cad_model_coedge_end_vertex(model, current);
        const CadEntityId next_start = cad_model_coedge_start_vertex(model, next);
        if (end_vertex != next_start) {
            str_appendf(&m, "loop %d breaks at coedge %d: it ends at vertex %d but the next begins at vertex %d",
                        loop->id, current, end_vertex, next_start);
            report_take(report, CAD_SEVERITY_ERROR, "loop-not-closed", &m, loop->id);
        }
        // Geometric closure: and the points must actually meet.
        if (options->check_geometry) {
            const CadVec3 end_point = cad_model_coedge_end_point(model, current);
            const CadVec3 next_point = cad_model_coedge_start_point(model, next);
            if (!cad_tol_same_point3(&options->tolerance, end_point, next_point)) {
                str_appendf(&m, "loop %d has a gap of %f after coedge %d", loop->id,
                            cad_v3_length(cad_v3_sub(end_point, next_point)), current);
                report_take(report, CAD_SEVERITY_ERROR, "loop-gap", &m, loop->id);
            }
        }
    }
}

// --- Combinatorial ---------------------------------------------------

// The direction a coedge actually traverses its edge, as the solid sees
// it. A coedge's own orientation is relative to its face, and a face's
// orientation says whether the surface normal points out of the solid or
// into it -- so a Reversed face traverses its loops backwards. Booleans
// produce Reversed faces routinely (every face of B that ends up bounding
// the cavity in A - B is one), and comparing the raw coedge orientations
// there reports a disagreement that is not real.
static CadOrientation effective_sense(const CadModel *model, const CadCoEdge *coedge) {
    const CadLoop *loop = cad_model_loop(model, coedge->loop);
    const CadFace *face = loop != NULL ? cad_model_face(model, loop->face) : NULL;
    const bool face_reversed = face != NULL && face->orientation == CAD_REVERSED;
    const bool coedge_reversed = coedge->orientation == CAD_REVERSED;
    return (face_reversed != coedge_reversed) ? CAD_REVERSED : CAD_FORWARD;
}

static int compare_ids(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = *(const int *)a;
    const int y = *(const int *)b;
    return (x > y) - (x < y);
}

static void check_edge_use(const CadModel *model, CadEntityId shell_id, const CadValidationOptions *options,
                           CadValidationReport *report) {
    const CadShell *shell = cad_model_shell(model, shell_id);
    if (shell == NULL) return;
    // Count coedge uses per edge, restricted to this shell's faces: edge
    // id -> index into `uses`, reported in edge-id order.
    IntMap slot;
    intmap_init(&slot, sizeof(size_t));
    CadInts edges = {NULL, 0, 0};
    struct {
        CadEntityIds *items;
        size_t len, cap;
    } uses = {NULL, 0, 0};
    for (size_t fi = 0; fi < shell->faces.len; fi++) {
        const CadFace *face = cad_model_face(model, shell->faces.items[fi]);
        if (face == NULL) continue;
        for (size_t li = 0; li < face->loops.len; li++) {
            const CadLoop *loop = cad_model_loop(model, face->loops.items[li]);
            if (loop == NULL) continue;
            for (size_t ci = 0; ci < loop->coedges.len; ci++) {
                const CadEntityId c = loop->coedges.items[ci];
                const CadCoEdge *coedge = cad_model_coedge(model, c);
                if (coedge == NULL) continue;
                bool added = false;
                size_t *at = intmap_put(&slot, (uint64_t)(int64_t)coedge->edge, &added);
                if (added) {
                    *at = uses.len;
                    const CadEntityIds empty = {NULL, 0, 0};
                    array_push(&uses, empty);
                    array_push(&edges, coedge->edge);
                }
                array_push(&uses.items[*at], c);
            }
        }
    }
    sort_like_std(edges.items, edges.len, sizeof *edges.items, compare_ids, NULL);
    Str m = STR_INIT;
    for (size_t k = 0; k < edges.len; k++) {
        const CadEntityId edge = edges.items[k];
        const CadEntityIds *coedges = &uses.items[*(const size_t *)intmap_get(&slot, (uint64_t)(int64_t)edge)];
        if (coedges->len == 2) {
            // The manifold case. The two uses must run in opposite
            // senses -- that is what makes the faces agree about which
            // side the material is on. A seam edge has both uses on the
            // same face and must still satisfy it.
            const CadCoEdge *a = cad_model_coedge(model, coedges->items[0]);
            const CadCoEdge *b = cad_model_coedge(model, coedges->items[1]);
            if (a != NULL && b != NULL && effective_sense(model, a) == effective_sense(model, b)) {
                str_appendf(&m,
                            "edge %d is used twice in the same direction; the two faces disagree about which side "
                            "the material is on",
                            edge);
                report_take(report, CAD_SEVERITY_ERROR, "edge-orientation", &m, edge);
            }
            continue;
        }
        if (coedges->len < 2) {
            const CadSeverity severity = options->require_closed_shells ? CAD_SEVERITY_ERROR : CAD_SEVERITY_WARNING;
            str_appendf(&m, "edge %d is used by only %zu coedge(s); the shell is not closed there", edge,
                        coedges->len);
            report_take(report, severity, "edge-free", &m, edge);
            continue;
        }
        str_appendf(&m, "edge %d is used by %zu coedges; more than two faces meet along it", edge, coedges->len);
        report_take(report, CAD_SEVERITY_ERROR, "edge-non-manifold", &m, edge);
    }
    for (size_t i = 0; i < uses.len; i++) array_free(&uses.items[i]);
    array_free(&uses);
    array_free(&edges);
    intmap_free(&slot);
}

// The Euler-Poincare relation for a shell:
//
//     V - E + F - H = 2 (S - G)
//
// with H the number of inner loops and G the genus. Solving for G gives a
// value that must be a non-negative integer; anything else means the
// counts are inconsistent, which is a defect no local check would find --
// a shell can have every loop closed and every edge used twice and still
// not describe a surface.
static void check_euler_poincare(const CadModel *model, CadEntityId body_id, CadValidationReport *report) {
    const CadBody *body = cad_model_body(model, body_id);
    if (body == NULL) return;
    const CadTopologyCounts counts = cad_model_counts_of_body(model, body_id);
    const int characteristic = counts.vertices - counts.edges + counts.faces - counts.holes;
    Str m = STR_INIT;
    // 2(S - G) = characteristic, so G = S - characteristic/2.
    if (characteristic % 2 != 0) {
        str_appendf(&m,
                    "body %d has V - E + F - H = %d, which is odd; no closed surface has an odd Euler "
                    "characteristic, so the counts (V=%d, E=%d, F=%d, H=%d) are inconsistent",
                    body_id, characteristic, counts.vertices, counts.edges, counts.faces, counts.holes);
        report_take(report, CAD_SEVERITY_ERROR, "euler-poincare", &m, body_id);
        array_push(&report->body_genus, -1);
        return;
    }
    const int genus = counts.shells - characteristic / 2;
    if (genus < 0) {
        str_appendf(&m, "body %d implies a negative genus (%d), which is impossible", body_id, genus);
        report_take(report, CAD_SEVERITY_ERROR, "euler-poincare", &m, body_id);
    }
    array_push(&report->body_genus, genus);
}

// --- Geometric -------------------------------------------------------

static void check_vertex_on_edges(const CadModel *model, const CadEdge *edge, const CadValidationOptions *options,
                                  CadValidationReport *report) {
    Str m = STR_INIT;
    const CadCurve3 *curve = cad_model_curve_at(model, edge->curve);
    if (curve == NULL) {
        str_appendf(&m, "edge %d has no curve", edge->id);
        report_take(report, CAD_SEVERITY_ERROR, "dangling-reference", &m, edge->id);
        return;
    }
    const CadVertex *start = cad_model_vertex(model, edge->start_vertex);
    const CadVertex *end = cad_model_vertex(model, edge->end_vertex);
    if (start == NULL || end == NULL) {
        str_appendf(&m, "edge %d references a missing vertex", edge->id);
        report_take(report, CAD_SEVERITY_ERROR, "dangling-reference", &m, edge->id);
        return;
    }
    const CadVec3 curve_start = cad_curve3_point(curve, edge->t_start);
    const CadVec3 curve_end = cad_curve3_point(curve, edge->t_end);
    if (!cad_tol_same_point3(&options->tolerance, curve_start, start->point)) {
        str_appendf(&m, "edge %d starts %f from its start vertex", edge->id,
                    cad_v3_length(cad_v3_sub(curve_start, start->point)));
        report_take(report, CAD_SEVERITY_ERROR, "vertex-off-edge", &m, edge->id);
    }
    if (!cad_tol_same_point3(&options->tolerance, curve_end, end->point)) {
        str_appendf(&m, "edge %d ends %f from its end vertex", edge->id,
                    cad_v3_length(cad_v3_sub(curve_end, end->point)));
        report_take(report, CAD_SEVERITY_ERROR, "vertex-off-edge", &m, edge->id);
    }
}

static void check_edge_on_faces(const CadModel *model, const CadEdge *edge, const CadValidationOptions *options,
                                CadValidationReport *report) {
    const CadCurve3 *curve = cad_model_curve_at(model, edge->curve);
    if (curve == NULL) return;
    CadEntityIds faces = {NULL, 0, 0};
    cad_model_faces_of_edge(model, edge->id, &faces);
    const int samples = options->samples_per_edge > 2 ? options->samples_per_edge : 2;
    Str m = STR_INIT;
    for (size_t k = 0; k < faces.len; k++) {
        const CadEntityId f = faces.items[k];
        const CadFace *face = cad_model_face(model, f);
        if (face == NULL) continue;
        const CadSurface *surface = cad_model_surface_at(model, face->surface);
        if (surface == NULL) continue;
        double worst = 0.0;
        for (int i = 0; i < samples; ++i) {
            const double fraction = (double)i / (double)(samples - 1);
            const CadVec3 point = cad_curve3_point(curve, edge->t_start + fraction * (edge->t_end - edge->t_start));
            double u = 0.0;
            double v = 0.0;
            CadVec3 on_surface = cad_v3(0.0, 0.0, 0.0);
            if (!cad_surface_closest_point(surface, point, &u, &v, &on_surface, &options->tolerance, 24)) continue;
            worst = max_like_std(worst, cad_v3_length(cad_v3_sub(point, on_surface)));
        }
        if (worst > options->tolerance.linear) {
            str_appendf(&m, "edge %d strays %f from face %d, which claims to be bounded by it", edge->id, worst, f);
            report_take(report, CAD_SEVERITY_ERROR, "edge-off-face", &m, edge->id);
        }
    }
    array_free(&faces);
}

// The point of the edge nearest `point`: a sweep over the edge's own
// range, then a few bisection steps around the best sample. Enough to
// measure a distance that is supposed to be zero, which is all this is
// for.
static CadVec3 closest_on_edge(const CadCurve3 *curve, const CadEdge *edge, int edge_samples, CadVec3 point) {
    double best_t = edge->t_start;
    double best = cad_v3_length_squared(cad_v3_sub(cad_curve3_point(curve, edge->t_start), point));
    for (int i = 1; i <= edge_samples; ++i) {
        const double t = edge->t_start + (edge->t_end - edge->t_start) * (double)i / (double)edge_samples;
        const double distance = cad_v3_length_squared(cad_v3_sub(cad_curve3_point(curve, t), point));
        if (distance < best) {
            best = distance;
            best_t = t;
        }
    }
    double step = (edge->t_end - edge->t_start) / (double)edge_samples;
    for (int refine = 0; refine < 40 && fabs(step) > 0.0; ++refine) {
        step *= 0.5;
        for (int s = 0; s < 2; s++) {
            const double side = s == 0 ? -1.0 : 1.0;
            const double t = best_t + side * step;
            const double distance = cad_v3_length_squared(cad_v3_sub(cad_curve3_point(curve, t), point));
            if (distance < best) {
                best = distance;
                best_t = t;
            }
        }
    }
    return cad_curve3_point(curve, best_t);
}

static void check_pcurve(const CadModel *model, const CadCoEdge *coedge, const CadValidationOptions *options,
                         CadValidationReport *report) {
    Str m = STR_INIT;
    const CadCurve3 *pcurve = cad_model_pcurve_at(model, coedge->pcurve);
    if (pcurve == NULL) {
        str_appendf(&m, "coedge %d has no p-curve, so its face cannot be trimmed", coedge->id);
        report_take(report, CAD_SEVERITY_WARNING, "pcurve-missing", &m, coedge->id);
        return;
    }
    const CadLoop *loop = cad_model_loop(model, coedge->loop);
    if (loop == NULL) return;
    const CadFace *face = cad_model_face(model, loop->face);
    if (face == NULL) return;
    const CadSurface *surface = cad_model_surface_at(model, face->surface);
    const CadEdge *edge = cad_model_edge(model, coedge->edge);
    if (surface == NULL || edge == NULL) return;
    const CadCurve3 *curve = cad_model_curve_at(model, edge->curve);
    if (curve == NULL) return;

    // The p-curve, mapped through the surface, must land on the edge. The
    // check runs this way round (p-curve to 3D, not the reverse) because
    // it is the direction that catches a p-curve wandering off the edge,
    // which is what a bad seam choice produces.
    //
    // Parameterizations are deliberately not paired: the p-curve is fitted
    // and carries its own, and comparing point sets is both correct and
    // the only thing that would survive the fit being replaced.
    //
    // THE SEARCH IS OVER THE EDGE, NOT OVER ITS CURVE. Those are not the
    // same interval, and on a periodic curve they need not overlap at
    // all: an arc of a circle whose domain is [0, 2pi] may perfectly
    // legally run from 3pi/2 to 5pi/2, because a circle's parameter only
    // means anything modulo a turn. cad_curve3_closest_point clamps to the
    // curve's declared domain rather than reporting that it ran off the
    // end, so asking it where the nearest point is answers a question
    // about the wrong interval and reports a perfectly good face as
    // having a p-curve half a radius away from its edge. This is the
    // fourth place in the kernel where that clamping has produced a wrong
    // answer rather than a refusal -- see the note in Part E.3 -- and the
    // rule by now is plain: it is the wrong tool for asking whether a
    // point is on something.
    double lo = 0.0;
    double hi = 0.0;
    cad_curve3_domain(pcurve, &lo, &hi);
    const int samples = options->samples_per_edge > 2 ? options->samples_per_edge : 2;
    const int edge_samples = options->samples_per_edge * 2 > 32 ? options->samples_per_edge * 2 : 32;
    double worst = 0.0;
    for (int i = 0; i < samples; ++i) {
        const double t = lo + (hi - lo) * (double)i / (double)(samples - 1);
        const CadVec2 uv = cad_pcurve_point(pcurve, t);
        const CadVec3 from_surface = cad_surface_point(surface, uv.x, uv.y);
        worst = max_like_std(
            worst, cad_v3_length(cad_v3_sub(from_surface, closest_on_edge(curve, edge, edge_samples, from_surface))));
    }
    if (worst > options->tolerance.linear) {
        str_appendf(&m, "coedge %d's p-curve maps to points up to %f from the edge it represents", coedge->id, worst);
        report_take(report, CAD_SEVERITY_ERROR, "pcurve-off-edge", &m, coedge->id);
    }
    // And its ends must be the coedge's ends, in the coedge's direction.
    const CadVec2 start_uv = cad_pcurve_point(pcurve, lo);
    const CadVec2 end_uv = cad_pcurve_point(pcurve, hi);
    if (!cad_tol_same_point3(&options->tolerance, cad_surface_point(surface, start_uv.x, start_uv.y),
                             cad_model_coedge_start_point(model, coedge->id))) {
        str_appendf(&m, "coedge %d's p-curve does not start where the coedge does", coedge->id);
        report_take(report, CAD_SEVERITY_ERROR, "pcurve-endpoint", &m, coedge->id);
    }
    if (!cad_tol_same_point3(&options->tolerance, cad_surface_point(surface, end_uv.x, end_uv.y),
                             cad_model_coedge_end_point(model, coedge->id))) {
        str_appendf(&m, "coedge %d's p-curve does not end where the coedge does", coedge->id);
        report_take(report, CAD_SEVERITY_ERROR, "pcurve-endpoint", &m, coedge->id);
    }
}

static void check_loop_orientation(const CadModel *model, const CadLoop *loop, CadValidationReport *report) {
    // Needs p-curves; silently skipped without them, since check_pcurve
    // has already warned.
    for (size_t i = 0; i < loop->coedges.len; i++) {
        const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[i]);
        if (coedge == NULL || cad_model_pcurve_at(model, coedge->pcurve) == NULL) return;
    }
    const double area = cad_loop_signed_area(model, loop->id, 16);
    Str m = STR_INIT;
    if (loop->is_outer && area <= 0.0) {
        str_appendf(&m,
                    "outer loop %d encloses signed area %f in parameter space; an outer loop must run "
                    "counter-clockwise (positive)",
                    loop->id, area);
        report_take(report, CAD_SEVERITY_ERROR, "loop-orientation", &m, loop->id);
    }
    if (!loop->is_outer && area >= 0.0) {
        str_appendf(&m,
                    "inner loop %d encloses signed area %f in parameter space; a hole must run clockwise "
                    "(negative)",
                    loop->id, area);
        report_take(report, CAD_SEVERITY_ERROR, "loop-orientation", &m, loop->id);
    }
}

bool cad_validate(const CadModel *model, CadValidationReport *report, const CadValidationOptions *options) {
    clear_report(report);

    for (size_t i = 0; i < model->faces.len; i++) check_face_loops(model, &model->faces.items[i], report);
    for (size_t i = 0; i < model->loops.len; i++) check_loop_closure(model, &model->loops.items[i], options, report);
    for (size_t i = 0; i < model->shells.len; i++) check_edge_use(model, model->shells.items[i].id, options, report);
    for (size_t i = 0; i < model->bodies.len; i++) check_euler_poincare(model, model->bodies.items[i].id, report);

    if (options->check_geometry) {
        for (size_t i = 0; i < model->edges.len; i++) {
            check_vertex_on_edges(model, &model->edges.items[i], options, report);
            check_edge_on_faces(model, &model->edges.items[i], options, report);
        }
        for (size_t i = 0; i < model->coedges.len; i++) check_pcurve(model, &model->coedges.items[i], options, report);
        for (size_t i = 0; i < model->loops.len; i++) check_loop_orientation(model, &model->loops.items[i], report);
    }
    return cad_validation_report_ok(report);
}

bool cad_validate_body(const CadModel *model, CadEntityId body_id, CadValidationReport *report,
                       const CadValidationOptions *options) {
    clear_report(report);
    const CadBody *body = cad_model_body(model, body_id);
    if (body == NULL) {
        Str m = str_from_cstr("no such body");
        report_take(report, CAD_SEVERITY_ERROR, "dangling-reference", &m, body_id);
        return false;
    }
    CadEntityIds edges = {NULL, 0, 0};
    for (size_t si = 0; si < body->shells.len; si++) {
        const CadEntityId s = body->shells.items[si];
        const CadShell *shell = cad_model_shell(model, s);
        if (shell == NULL) continue;
        check_edge_use(model, s, options, report);
        for (size_t fi = 0; fi < shell->faces.len; fi++) {
            const CadFace *face = cad_model_face(model, shell->faces.items[fi]);
            if (face == NULL) continue;
            check_face_loops(model, face, report);
            for (size_t li = 0; li < face->loops.len; li++) {
                const CadLoop *loop = cad_model_loop(model, face->loops.items[li]);
                if (loop == NULL) continue;
                check_loop_closure(model, loop, options, report);
                if (options->check_geometry) {
                    check_loop_orientation(model, loop, report);
                    for (size_t ci = 0; ci < loop->coedges.len; ci++) {
                        const CadCoEdge *coedge = cad_model_coedge(model, loop->coedges.items[ci]);
                        if (coedge != NULL) check_pcurve(model, coedge, options, report);
                    }
                }
            }
        }
        if (options->check_geometry) {
            edges.len = 0;
            cad_model_edges_of_shell(model, s, &edges);
            for (size_t ei = 0; ei < edges.len; ei++) {
                const CadEdge *edge = cad_model_edge(model, edges.items[ei]);
                if (edge == NULL) continue;
                check_vertex_on_edges(model, edge, options, report);
                check_edge_on_faces(model, edge, options, report);
            }
        }
    }
    array_free(&edges);
    check_euler_poincare(model, body_id, report);
    return cad_validation_report_ok(report);
}
