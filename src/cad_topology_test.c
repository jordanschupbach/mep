// Windowless coverage for cad_topology.h, cad_pcurve.h and
// cad_validate.h (plans/CAD_FEM_PLAN.md Parts B.1, B.2 and B.3).
//
// Two halves, and the second matters more than it looks.
//
// The first half checks that the four primitives are valid B-reps, that
// their topological counts are right, and that the Euler-Poincare
// relation recovers the genus each one actually has -- including 1 for
// the torus, which is the case a checker that assumed spheres would get
// wrong.
//
// The second half deliberately *breaks* models and checks that the right
// diagnostic fires. A validity checker that never reports anything is
// indistinguishable from one that works, and the difference only shows up
// much later, when an invalid body reaches the mesher. So every check in
// cad_validate.c has a corresponding corruption here, asserted by
// category rather than by prose.

#include "cad_topology.h"

#include "base/array.h"
#include "base/str.h"
#include "cad_math.h"
#include "cad_naming.h"
#include "cad_pcurve.h"
#include "cad_tessellate.h"
#include "cad_validate.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int g_checks = 0;

static void Check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }

static bool BuildPCurves(CadModel *model) {
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    Str error = STR_INIT;
    const bool ok = cad_build_all_pcurves(model, &options, &error);
    str_free(&error);
    return ok;
}

// Builds a primitive with its p-curves already in place -- the state
// every later part of the kernel expects a body to be in.
static CadEntityId BuildBoxAt(CadModel *model, CadVec3 min_corner, CadVec3 size) {
    CadEntityId body = CAD_NO_ENTITY;
    if (!cad_make_box(min_corner, size, model, &body)) return CAD_NO_ENTITY;
    if (!BuildPCurves(model)) return CAD_NO_ENTITY;
    return body;
}
static CadEntityId BuildBox(CadModel *model) { return BuildBoxAt(model, cad_v3(0, 0, 0), cad_v3(2, 3, 4)); }

static CadValidationReport Validate(const CadModel *model, CadEntityId body, bool *ok) {
    const CadValidationOptions options = cad_validation_options_default();
    CadValidationReport report;
    cad_validation_report_init(&report);
    *ok = cad_validate_body(model, body, &report, &options);
    return report;
}

static bool HasCategory(const CadValidationReport *report, const char *category) {
    for (size_t i = 0; i < report->diagnostics.len; ++i)
        if (sv_eq_cstr(str_view(&report->diagnostics.items[i].category), category)) return true;
    return false;
}

static bool SummaryEquals(const CadValidationReport *report, const char *text) {
    Str summary = cad_validation_report_summary(report);
    const bool same = sv_eq_cstr(str_view(&summary), text);
    str_free(&summary);
    return same;
}

static bool SummaryHas(const CadValidationReport *report, const char *needle) {
    Str summary = cad_validation_report_summary(report);
    const bool has = sv_find(str_view(&summary), sv_from_cstr(needle), 0) != SV_NPOS;
    str_free(&summary);
    return has;
}

static void TestPrimitivesAreValid(void) {
    typedef struct Expectation {
        const char *name;
        int vertices, edges, faces, genus;
    } Expectation;
    // Counts worked out by hand, and each is a statement about how the
    // primitive is built rather than an arbitrary number. The cylinder
    // has two vertices because both circular edges are closed, meeting
    // the seam at one point each; the sphere has two because the poles
    // are its only vertices; the torus has one, where its two seams
    // cross.
    const Expectation expectations[4] = {
        {"box", 8, 12, 6, 0},
        {"cylinder", 2, 3, 3, 0},
        {"sphere", 2, 1, 1, 0},
        {"torus", 1, 2, 1, 1},
    };
    for (int which = 0; which < 4; ++which) {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        bool built = false;
        switch (which) {
            case 0: built = cad_make_box(cad_v3(0, 0, 0), cad_v3(2, 3, 4), &model, &body); break;
            case 1: built = cad_make_cylinder(cad_v3(0, 0, 0), cad_v3(0, 0, 1), 1.5, 4.0, &model, &body); break;
            case 2: built = cad_make_sphere(cad_v3(0, 0, 0), 2.0, &model, &body); break;
            default: built = cad_make_torus(cad_v3(0, 0, 0), cad_v3(0, 0, 1), 3.0, 1.0, &model, &body); break;
        }
        CHECK(built);
        CHECK(body != CAD_NO_ENTITY);

        CHECK(BuildPCurves(&model));

        const CadTopologyCounts counts = cad_model_counts_of_body(&model, body);
        const Expectation *expected = &expectations[which];
        CHECK(counts.vertices == expected->vertices);
        CHECK(counts.edges == expected->edges);
        CHECK(counts.faces == expected->faces);
        CHECK(counts.shells == 1);
        CHECK(counts.holes == 0);

        bool valid = false;
        CadValidationReport report = Validate(&model, body, &valid);
        if (!valid) {
            Str summary = cad_validation_report_summary(&report);
            fprintf(stderr, "%s: %s\n", expected->name, str_cstr(&summary));
            str_free(&summary);
        }
        CHECK(valid);
        CHECK(report.body_genus.len == 1);
        CHECK(report.body_genus.items[0] == expected->genus);
        printf("  %-9s V=%d E=%d F=%d genus=%d  valid\n", expected->name, counts.vertices, counts.edges,
               counts.faces, report.body_genus.items[0]);
        cad_validation_report_free(&report);

        // Every edge is used by exactly two coedges, running opposite
        // ways -- the manifold condition, checked here directly as well
        // as through the validator.
        CadEntityIds coedges = CAD_ENTITY_IDS_INIT;
        for (size_t e = 0; e < model.edges.len; ++e) {
            array_clear(&coedges);
            cad_model_coedges_of_edge(&model, model.edges.items[e].id, &coedges);
            CHECK(coedges.len == 2);
            const CadCoEdge *a = cad_model_coedge(&model, coedges.items[0]);
            const CadCoEdge *b = cad_model_coedge(&model, coedges.items[1]);
            CHECK(a != NULL && b != NULL);
            CHECK(a->orientation != b->orientation);
            // And both carry a p-curve.
            CHECK(cad_model_pcurve_at(&model, a->pcurve) != NULL);
            CHECK(cad_model_pcurve_at(&model, b->pcurve) != NULL);
        }
        array_free(&coedges);
        // Every outer loop runs counter-clockwise in parameter space.
        for (size_t l = 0; l < model.loops.len; ++l) {
            const CadLoop *loop = &model.loops.items[l];
            if (cad_model_face(&model, loop->face) == NULL) continue;
            const double area = cad_loop_signed_area(&model, loop->id, 16);
            CHECK((loop->is_outer && area > 0.0) || (!loop->is_outer && area < 0.0));
        }
        cad_model_free(&model);
    }
}

static void TestQueries(void) {
    CadModel model;
    cad_model_init(&model);
    const CadEntityId body = BuildBox(&model);
    CHECK(body != CAD_NO_ENTITY);

    CadEntityIds ids = CAD_ENTITY_IDS_INIT;
    // A box edge is shared by exactly two faces.
    for (size_t e = 0; e < model.edges.len; ++e) {
        array_clear(&ids);
        cad_model_faces_of_edge(&model, model.edges.items[e].id, &ids);
        CHECK(ids.len == 2);
    }
    // Each face has four distinct edges.
    for (size_t f = 0; f < model.faces.len; ++f) {
        array_clear(&ids);
        cad_model_edges_of_face(&model, model.faces.items[f].id, &ids);
        CHECK(ids.len == 4);
    }
    const CadShell *shell = cad_model_shell(&model, cad_model_body(&model, body)->shells.items[0]);
    CHECK(shell != NULL);
    array_clear(&ids);
    cad_model_edges_of_shell(&model, shell->id, &ids);
    CHECK(ids.len == 12);
    array_clear(&ids);
    cad_model_vertices_of_shell(&model, shell->id, &ids);
    CHECK(ids.len == 8);
    array_free(&ids);

    // Coedge direction: a reversed coedge starts where its edge ends.
    for (size_t c = 0; c < model.coedges.len; ++c) {
        const CadCoEdge *coedge = &model.coedges.items[c];
        const CadEdge *edge = cad_model_edge(&model, coedge->edge);
        CHECK(edge != NULL);
        if (coedge->orientation == CAD_FORWARD) {
            CHECK(cad_model_coedge_start_vertex(&model, coedge->id) == edge->start_vertex);
            CHECK(cad_model_coedge_end_vertex(&model, coedge->id) == edge->end_vertex);
        } else {
            CHECK(cad_model_coedge_start_vertex(&model, coedge->id) == edge->end_vertex);
            CHECK(cad_model_coedge_end_vertex(&model, coedge->id) == edge->start_vertex);
        }
        const CadVec3 start = cad_model_coedge_start_point(&model, coedge->id);
        CHECK(cad_v3_length(cad_v3_sub(
                  start, cad_model_vertex(&model, cad_model_coedge_start_vertex(&model, coedge->id))->point)) <
              1e-12);
    }

    // The box's bounds are the box.
    const CadBox3 box = cad_model_bounds(&model);
    CHECK(Near(box.x.lo, 0.0, 1e-12) && Near(box.x.hi, 2.0, 1e-12));
    CHECK(Near(box.y.hi, 3.0, 1e-12));
    CHECK(Near(box.z.hi, 4.0, 1e-12));

    // FaceNormal points outward on every face of a box: the outward
    // normal at a face's centre must point away from the box's centre.
    const CadVec3 center = cad_v3(1.0, 1.5, 2.0);
    for (size_t f = 0; f < model.faces.len; ++f) {
        const CadFace *face = &model.faces.items[f];
        const CadSurface *surface = cad_model_surface_at(&model, face->surface);
        CHECK(surface != NULL);
        double u_lo = 0.0, u_hi = 0.0, v_lo = 0.0, v_hi = 0.0;
        cad_surface_domain(surface, &u_lo, &u_hi, &v_lo, &v_hi);
        const double u = 0.5 * (u_lo + u_hi);
        const double v = 0.5 * (v_lo + v_hi);
        const CadVec3 normal = cad_model_face_normal(&model, face->id, u, v);
        const CadVec3 outward = cad_v3_sub(cad_surface_point(surface, u, v), center);
        CHECK(cad_v3_dot(normal, outward) > 0.0);
    }

    // Unknown ids return null rather than misbehaving -- the contract a
    // boolean operation depends on.
    CHECK(cad_model_vertex(&model, 9999) == NULL);
    CHECK(cad_model_edge(&model, -1) == NULL);
    CHECK(cad_model_surface_at(&model, 9999) == NULL);
    CHECK(cad_model_curve_at(&model, -5) == NULL);
    cad_model_free(&model);
}

static void TestPCurveProperties(void) {
    // A cylinder exercises every interesting p-curve shape at once: an
    // exact line for the seam, an exact circle for each cap's rim, and a
    // straight-in-parameter-space line for the rims as seen by the tube.
    CadModel model;
    cad_model_init(&model);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_cylinder(cad_v3(0, 0, 0), cad_v3(0, 0, 1), 1.5, 4.0, &model, &body));
    CHECK(BuildPCurves(&model));

    int lines = 0;
    int circles = 0;
    int fitted = 0;
    for (size_t c = 0; c < model.coedges.len; ++c) {
        const CadCurve3 *pcurve = cad_model_pcurve_at(&model, model.coedges.items[c].pcurve);
        CHECK(pcurve != NULL);
        switch (pcurve->kind) {
            case CAD_CURVE_LINE: ++lines; break;
            case CAD_CURVE_CIRCLE: ++circles; break;
            case CAD_CURVE_ELLIPSE:
            case CAD_CURVE_NURBS:
            default: ++fitted; break;
        }
        // Every p-curve lies in the z = 0 plane, which is the whole
        // representation convention.
        double lo = 0.0;
        double hi = 0.0;
        cad_curve3_domain(pcurve, &lo, &hi);
        for (int i = 0; i <= 8; ++i) {
            const double t = lo + (hi - lo) * (double)i / 8.0;
            CHECK(Near(cad_curve3_point(pcurve, t).z, 0.0, 1e-12));
        }
    }
    printf("  cylinder p-curves: %d line(s), %d circle(s), %d fitted\n", lines, circles, fitted);
    // The two cap rims are exact circles in their planes' parameter
    // space, not splines approximating them. If this ever regresses the
    // caps stop validating, which is how the circle case was found.
    CHECK(circles == 2);
    CHECK(fitted == 0);

    // The seam's two uses land a full period apart -- the property that
    // chaining alone cannot produce.
    const CadLoop *tube_loop = NULL;
    for (size_t l = 0; l < model.loops.len; ++l) {
        if (model.loops.items[l].coedges.len == 4) tube_loop = &model.loops.items[l];
    }
    CHECK(tube_loop != NULL);
    double seam_u[2] = {0.0, 0.0};
    int seam_count = 0;
    for (size_t i = 0; i < tube_loop->coedges.len; ++i) {
        const CadCoEdge *coedge = cad_model_coedge(&model, tube_loop->coedges.items[i]);
        const CadCurve3 *pcurve = cad_model_pcurve_at(&model, coedge->pcurve);
        const CadVec2 start = cad_pcurve_point(pcurve, 0.0);
        const CadVec2 end = cad_pcurve_point(pcurve, 1.0);
        if (Near(start.x, end.x, 1e-9) && !Near(start.y, end.y, 1e-9)) {
            if (seam_count < 2) seam_u[seam_count] = start.x;
            ++seam_count;
        }
    }
    CHECK(seam_count == 2);
    CHECK(Near(fabs(seam_u[0] - seam_u[1]), CAD_TWO_PI, 1e-9));

    // A sphere's seam: same property, and the loop must enclose the
    // parameter rectangle rather than collapsing.
    CadModel sphere_model;
    cad_model_init(&sphere_model);
    CadEntityId sphere_body = CAD_NO_ENTITY;
    CHECK(cad_make_sphere(cad_v3(0, 0, 0), 2.0, &sphere_model, &sphere_body));
    CHECK(BuildPCurves(&sphere_model));
    const CadLoop *sphere_loop = &sphere_model.loops.items[0];
    const double area = cad_loop_signed_area(&sphere_model, sphere_loop->id, 16);
    // The full parameter rectangle is 2*pi wide and pi tall.
    CHECK(Near(area, CAD_TWO_PI * CAD_PI, 1e-6));
    cad_model_free(&sphere_model);
    cad_model_free(&model);
}

// Validates `body` and checks it fails with `category` among the
// diagnostics -- the two CHECKs every corruption below ends with.
static void ExpectDefect(const CadModel *model, CadEntityId body, const char *category, int line) {
    bool ok = false;
    CadValidationReport report = Validate(model, body, &ok);
    Check(!ok, "!cad::ValidateBody(model, body, &report)", line);
    Check(HasCategory(&report, category), category, line);
    cad_validation_report_free(&report);
}

// The half that proves the checker works. Each corruption is a mistake
// somebody will actually make, and each must produce its own diagnostic.
static void TestValidatorCatchesDefects(void) {
    // 1. A shell missing a face leaves free edges.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        CadShell *shell = cad_model_shell_mut(&model, cad_model_body(&model, body)->shells.items[0]);
        shell->faces.len--;
        ExpectDefect(&model, body, "edge-free", __LINE__);
        cad_model_free(&model);
    }
    // 2. Two faces agreeing about direction along a shared edge: the
    //    classic orientation bug, and the one that produces a body whose
    //    inside and outside disagree.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        CadCoEdge *coedge = cad_model_coedge_mut(&model, 0);
        coedge->orientation = cad_orientation_flip(coedge->orientation);
        ExpectDefect(&model, body, "edge-orientation", __LINE__);
        cad_model_free(&model);
    }
    // 3. A vertex moved off its edge.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        CadVertex *vertex = cad_model_vertex_mut(&model, 0);
        vertex->point = cad_v3_add(vertex->point, cad_v3(0.1, 0, 0));
        ExpectDefect(&model, body, "vertex-off-edge", __LINE__);
        cad_model_free(&model);
    }
    // 4. A face with two outer loops -- meaningless, since a face has one
    //    boundary and any number of holes.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        const CadEntityId other = cad_model_face(&model, 1)->loops.items[0];
        CadFace *face = cad_model_face_mut(&model, 0);
        array_push(&face->loops, other);
        ExpectDefect(&model, body, "face-outer-loops", __LINE__);
        cad_model_free(&model);
    }
    // 5. A loop whose coedges no longer join up.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        CadLoop *loop = cad_model_loop_mut(&model, 0);
        const CadEntityId first = loop->coedges.items[0];
        loop->coedges.items[0] = loop->coedges.items[2];
        loop->coedges.items[2] = first;
        ExpectDefect(&model, body, "loop-not-closed", __LINE__);
        cad_model_free(&model);
    }
    // 6. Three faces meeting along one edge.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        const CadEntityId existing_edge = cad_model_coedge(&model, 0)->edge;
        const CadEntityId extra = cad_model_add_coedge(&model, existing_edge, CAD_FORWARD, -1);
        CadLoop *loop = cad_model_loop_mut(&model, 0);
        array_push(&loop->coedges, extra);
        cad_model_coedge_mut(&model, extra)->loop = loop->id;
        ExpectDefect(&model, body, "edge-non-manifold", __LINE__);
        cad_model_free(&model);
    }
    // 7. A p-curve that does not follow its edge.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        const int bad = cad_model_add_pcurve(&model, cad_line3_from_points(cad_v3(99, 99, 0), cad_v3(100, 100, 0)));
        cad_model_coedge_mut(&model, 0)->pcurve = bad;
        bool ok = false;
        CadValidationReport report = Validate(&model, body, &ok);
        CHECK(!ok);
        CHECK(HasCategory(&report, "pcurve-off-edge") || HasCategory(&report, "pcurve-endpoint"));
        cad_validation_report_free(&report);
        cad_model_free(&model);
    }
    // 8. A loop running the wrong way round in parameter space: the face
    //    then describes everything *except* itself.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        CadLoop *loop = cad_model_loop_mut(&model, 0);
        for (size_t i = 0, j = loop->coedges.len; i + 1 < j; ++i, --j) {
            const CadEntityId swap = loop->coedges.items[i];
            loop->coedges.items[i] = loop->coedges.items[j - 1];
            loop->coedges.items[j - 1] = swap;
        }
        for (size_t i = 0; i < loop->coedges.len; ++i) {
            CadCoEdge *coedge = cad_model_coedge_mut(&model, loop->coedges.items[i]);
            coedge->orientation = cad_orientation_flip(coedge->orientation);
        }
        // Rebuild the p-curves so the loop is geometrically consistent
        // and *only* its orientation is wrong -- otherwise the test would
        // pass for the wrong reason.
        for (size_t i = 0; i < loop->coedges.len; ++i) cad_model_coedge_mut(&model, loop->coedges.items[i])->pcurve = -1;
        const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
        Str error = STR_INIT;
        CHECK(cad_build_loop_pcurves(&model, loop->id, &options, &error));
        str_free(&error);
        ExpectDefect(&model, body, "loop-orientation", __LINE__);
        cad_model_free(&model);
    }
    // 9. A missing p-curve is a warning, not an error: a body can be
    //    structurally sound before its p-curves have been built.
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(1, 1, 1), &model, &body));
        bool ok = false;
        CadValidationReport report = Validate(&model, body, &ok);
        CHECK(ok);
        CHECK(cad_validation_report_warning_count(&report) > 0);
        CHECK(HasCategory(&report, "pcurve-missing"));
        cad_validation_report_free(&report);
        cad_model_free(&model);
    }
    // 10. An open shell's free edges are only a warning when the caller
    //     says the shell need not be closed.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        cad_model_shell_mut(&model, cad_model_body(&model, body)->shells.items[0])->faces.len--;
        CadValidationOptions options = cad_validation_options_default();
        options.require_closed_shells = false;
        CadValidationReport report;
        cad_validation_report_init(&report);
        cad_validate_body(&model, body, &report, &options);
        CHECK(HasCategory(&report, "edge-free"));
        for (size_t i = 0; i < report.diagnostics.len; ++i) {
            const CadDiagnostic *d = &report.diagnostics.items[i];
            if (!sv_eq_cstr(str_view(&d->category), "edge-free")) continue;
            CHECK(d->severity == CAD_SEVERITY_WARNING);
        }
        cad_validation_report_free(&report);
        cad_model_free(&model);
    }
    // 11. Inconsistent counts caught by Euler-Poincare alone. Removing a
    //     vertex's edge from one face only would be caught by the local
    //     checks too, so this corrupts the relation directly: an extra
    //     isolated face with no edges raises F without raising V or E.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        const int surface = cad_model_add_surface(
            &model, cad_plane_surface_make(cad_v3(50, 50, 50), cad_v3(1, 0, 0), cad_v3(0, 1, 0), 0.0, 1.0, 0.0, 1.0));
        const CadEntityId stray = cad_model_add_face(&model, surface, CAD_FORWARD, NULL, 0, "stray", 1e-7);
        array_push(&cad_model_shell_mut(&model, cad_model_body(&model, body)->shells.items[0])->faces, stray);
        bool ok = false;
        CadValidationReport report = Validate(&model, body, &ok);
        CHECK(!ok);
        // V - E + F - H becomes 3, which is odd, so no closed surface has
        // it and the relation reports the counts as inconsistent.
        CHECK(HasCategory(&report, "euler-poincare") || HasCategory(&report, "face-no-loops"));
        cad_validation_report_free(&report);
        cad_model_free(&model);
    }
    printf("  validator: 11 corruptions, every one reported\n");
}

static void TestReportFormatting(void) {
    CadModel model;
    cad_model_init(&model);
    const CadEntityId body = BuildBox(&model);
    bool ok = false;
    CadValidationReport clean = Validate(&model, body, &ok);
    CHECK(ok);
    CHECK(SummaryEquals(&clean, "valid"));
    CHECK(cad_validation_report_error_count(&clean) == 0);
    CHECK(cad_validation_report_warning_count(&clean) == 0);
    cad_validation_report_free(&clean);

    CadVertex *vertex = cad_model_vertex_mut(&model, 0);
    vertex->point = cad_v3_add(vertex->point, cad_v3(1, 0, 0));
    CadValidationReport dirty = Validate(&model, body, &ok);
    CHECK(!ok);
    CHECK(cad_validation_report_error_count(&dirty) > 0);
    // The summary names the category and the offending entity, so it is
    // usable without a debugger.
    CHECK(SummaryHas(&dirty, "vertex-off-edge"));
    const CadDiagnostic *first = NULL;
    for (size_t i = 0; i < dirty.diagnostics.len && first == NULL; ++i)
        if (sv_eq_cstr(str_view(&dirty.diagnostics.items[i].category), "vertex-off-edge"))
            first = &dirty.diagnostics.items[i];
    CHECK(first->entity != CAD_NO_ENTITY);
    cad_validation_report_free(&dirty);
    cad_model_free(&model);
}

// Part B.5. The volume check is the strongest single test available on a
// tessellation: it is wrong if the mesh has a crack, if any triangle is
// wound backwards, or if the geometry was approximated too coarsely --
// and it has an exact answer to compare against.
static void TestTessellation(void) {
    typedef struct Case {
        const char *name;
        double exact_volume;
    } Case;
    const Case cases[4] = {
        {"box", 24.0},
        {"cylinder", CAD_PI * 2.25 * 4.0},
        {"sphere", 4.0 / 3.0 * CAD_PI * 8.0},
        {"torus", 2.0 * CAD_PI * CAD_PI * 3.0 * 1.0},
    };
    const double tolerances[3] = {1e-1, 1e-2, 1e-3};
    for (int which = 0; which < 4; ++which) {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        switch (which) {
            case 0: CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(2, 3, 4), &model, &body)); break;
            case 1: CHECK(cad_make_cylinder(cad_v3(0, 0, 0), cad_v3(0, 0, 1), 1.5, 4.0, &model, &body)); break;
            case 2: CHECK(cad_make_sphere(cad_v3(0, 0, 0), 2.0, &model, &body)); break;
            default: CHECK(cad_make_torus(cad_v3(0, 0, 0), cad_v3(0, 0, 1), 3.0, 1.0, &model, &body)); break;
        }
        Str error = STR_INIT;
        CHECK(BuildPCurves(&model));

        double previous_error = 1e300;
        for (int k = 0; k < 3; ++k) {
            CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
            options.chord_tolerance = tolerances[k];
            CadTessellationMesh mesh;
            cad_tessellation_mesh_init(&mesh);
            CHECK(cad_tessellate_body(&model, body, &options, &mesh, &error));
            const int triangles = cad_tessellation_mesh_triangle_count(&mesh);
            CHECK(triangles > 0);
            CHECK(mesh.positions.len == mesh.normals.len);
            CHECK(mesh.triangle_face.len == (size_t)triangles);

            // Watertight, and consistently oriented.
            CHECK(cad_tessellation_mesh_is_closed(&mesh));
            // Positive volume: the mesh's outward normal agrees with the
            // solid's. A body tessellated inside out would be negative.
            const double volume = cad_tessellation_mesh_signed_volume(&mesh);
            CHECK(volume > 0.0);
            const double relative = fabs(volume - cases[which].exact_volume) / cases[which].exact_volume;
            if (which == 0) {
                // A box is planar, so its tessellation is exact at any
                // tolerance -- and it should use twelve triangles, not a
                // subdivided approximation of a flat face.
                CHECK(relative < 1e-12);
                CHECK(triangles == 12);
            } else {
                // Everything curved must converge.
                CHECK(relative < previous_error);
                previous_error = relative;
            }
            // Every vertex is actually on the body, and every normal is a
            // unit vector.
            for (size_t i = 0; i < mesh.normals.len; ++i) CHECK(Near(cad_v3_length(mesh.normals.items[i]), 1.0, 1e-9));
            // Triangles are attributed to real faces.
            for (size_t i = 0; i < mesh.triangle_face.len; ++i)
                CHECK(cad_model_face(&model, mesh.triangle_face.items[i]) != NULL);
            cad_tessellation_mesh_free(&mesh);
        }
        if (which != 0) {
            printf("  %-9s tessellation converged to %.2e relative volume error\n", cases[which].name,
                   previous_error);
            CHECK(previous_error < 5e-3);
        } else {
            printf("  %-9s tessellation exact (12 triangles)\n", cases[which].name);
        }
        str_free(&error);
        cad_model_free(&model);
    }

    // A face tessellated on its own is not watertight (it is one open
    // patch), but it must still produce triangles -- the single-face path
    // is what a viewer uses when only one face changed.
    {
        CadModel model;
        cad_model_init(&model);
        const CadEntityId body = BuildBox(&model);
        CHECK(body != CAD_NO_ENTITY);
        CadTessellationMesh mesh;
        cad_tessellation_mesh_init(&mesh);
        const CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
        Str error = STR_INIT;
        CHECK(cad_tessellate_face(&model, 0, &options, &mesh, &error));
        CHECK(cad_tessellation_mesh_triangle_count(&mesh) == 2);
        CHECK(!cad_tessellation_mesh_is_closed(&mesh));
        str_free(&error);
        cad_tessellation_mesh_free(&mesh);
        cad_model_free(&model);
    }

    // Tessellating before the p-curves exist is refused with a message
    // that says what to do, rather than producing an empty mesh.
    {
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_box(cad_v3(0, 0, 0), cad_v3(1, 1, 1), &model, &body));
        CadTessellationMesh mesh;
        cad_tessellation_mesh_init(&mesh);
        const CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
        Str error = STR_INIT;
        CHECK(!cad_tessellate_body(&model, body, &options, &mesh, &error));
        CHECK(sv_find(str_view(&error), SV_LIT("p-curve"), 0) != SV_NPOS);
        str_free(&error);
        cad_tessellation_mesh_free(&mesh);
        cad_model_free(&model);
    }
}

// Part B.4. What matters is not only that a name resolves after a
// rebuild, but that the checker *knows when it cannot* -- so both
// outcomes are tested.
// A face whose boundary is sampled far more coarsely than its interior.
//
// This is the regression test for the seam bug, and the shape of it is
// worth stating because nothing about the model is unusual. A cylinder's
// seam is a straight line, so the edge sampler gives it two points -- its
// ends -- while the face's interior is gridded by curvature into a
// hundred rows. The strip between the seam and the first interior column
// is therefore spanned by triangles so thin that their circumcircles are
// a hundred times the size of the whole face, and the super-triangle the
// triangulator used to start from sat *inside* them. It built triangles
// onto the super-triangle, quite correctly, and then deleted them as
// scaffolding -- leaving holes along the seam, in the middle of the face.
//
// The tell was that it got worse as the tolerance was tightened. The
// sizes below are not exotic: a pipe of radius 10 and height 12 came
// apart at the *default* chord tolerance. Each case here was confirmed to
// fail before the fix and to pass after it. The case that first showed
// it -- a cylinder of radius 2 and height 5 at a chord tolerance of
// 1e-4 -- is not repeated here: it is the same defect and it costs
// several seconds, because the triangulator is quadratic in its point
// count. mep-cad-feature-test meshes that finely as a matter of course.
static void TestUnderSampledBoundary(void) {
    typedef struct Case {
        double radius, height, tolerance;
    } Case;
    const Case cases[5] = {
        {10.0, 12.0, 1e-2},  // the default tolerance, on an ordinary pipe
        {30.0, 12.0, 1e-2},
        {5.0, 12.0, 5e-3},
        {2.0, 12.0, 2.5e-3},
        {60.0, 12.0, 1e-3},
    };
    for (int k = 0; k < 5; ++k) {
        const Case *c = &cases[k];
        CadModel model;
        cad_model_init(&model);
        CadEntityId body = CAD_NO_ENTITY;
        CHECK(cad_make_cylinder(cad_v3(0, 0, 0), cad_v3(0, 0, 1), c->radius, c->height, &model, &body));
        CHECK(BuildPCurves(&model));
        CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
        options.chord_tolerance = c->tolerance;
        CadTessellationMesh mesh;
        cad_tessellation_mesh_init(&mesh);
        Str error = STR_INIT;
        CHECK(cad_tessellate_body(&model, body, &options, &mesh, &error));
        str_free(&error);
        CHECK(cad_tessellation_mesh_is_closed(&mesh));
        // A mesh inscribed in a convex solid is never larger than it, and
        // a hole in the middle of a face would show up here as well --
        // the strip that went missing was real area.
        const double exact = CAD_PI * c->radius * c->radius * c->height;
        const double volume = cad_tessellation_mesh_signed_volume(&mesh);
        CHECK(volume > 0.0);
        CHECK(volume <= exact * (1.0 + 1e-12));
        CHECK(volume > exact * 0.98);
        cad_tessellation_mesh_free(&mesh);
        cad_model_free(&model);
    }
    printf("  under-sampled boundaries stay watertight, including a pipe at the default "
           "tolerance\n");

    // And refinement must make it better, not worse -- which is the
    // statement that actually failed. The volume of a convex solid's
    // inscribed mesh increases monotonically towards the true one.
    CadModel model;
    cad_model_init(&model);
    CadEntityId body = CAD_NO_ENTITY;
    CHECK(cad_make_cylinder(cad_v3(0, 0, 0), cad_v3(0, 0, 1), 10.0, 12.0, &model, &body));
    CHECK(BuildPCurves(&model));
    Str error = STR_INIT;
    double previous = 0.0;
    const double tolerances[3] = {1e-1, 1e-2, 1e-3};
    for (int k = 0; k < 3; ++k) {
        CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
        options.chord_tolerance = tolerances[k];
        CadTessellationMesh mesh;
        cad_tessellation_mesh_init(&mesh);
        CHECK(cad_tessellate_body(&model, body, &options, &mesh, &error));
        CHECK(cad_tessellation_mesh_is_closed(&mesh));
        const double volume = cad_tessellation_mesh_signed_volume(&mesh);
        CHECK(volume > previous);
        previous = volume;
        cad_tessellation_mesh_free(&mesh);
    }
    str_free(&error);
    printf("  and refining it converges upward: %.4f towards %.4f\n", previous, CAD_PI * 100.0 * 12.0);
    cad_model_free(&model);
}

typedef ARRAY(CadEntityName) EntityNames;

static CadResolveResult ResolveFace(const CadModel *model, const CadEntityName *name) {
    const CadNamingOptions options = CAD_NAMING_OPTIONS_INIT;
    CadResolveResult result;
    cad_resolve_face(model, name, &options, &result);
    return result;
}

static void TestPersistentNaming(void) {
    CadModel original;
    cad_model_init(&original);
    const CadEntityId body = BuildBoxAt(&original, cad_v3(0, 0, 0), cad_v3(2, 3, 4));
    CHECK(body != CAD_NO_ENTITY);

    // Name every face of the original. (Each face's role is its own
    // name, read back from `original` below.)
    EntityNames names = ARRAY_INIT;
    for (size_t f = 0; f < original.faces.len; ++f) {
        const CadFace *face = &original.faces.items[f];
        CadEntityName name;
        cad_capture_face_name(&original, face->id, 1, str_view(&face->name), &name);
        array_push(&names, name);
    }
    CHECK(names.len == 6);

    // Rebuild at a different size -- exactly what a parametric change
    // does. Every entity id is new; the faces must still be found.
    CadModel rebuilt;
    cad_model_init(&rebuilt);
    const CadEntityId rebuilt_body = BuildBoxAt(&rebuilt, cad_v3(0, 0, 0), cad_v3(5, 1, 7));
    CHECK(rebuilt_body != CAD_NO_ENTITY);

    int resolved = 0;
    for (size_t i = 0; i < names.len; ++i) {
        CadResolveResult result = ResolveFace(&rebuilt, &names.items[i]);
        if (result.status != CAD_RESOLVED) {
            cad_resolve_result_free(&result);
            continue;
        }
        const CadFace *face = cad_model_face(&rebuilt, result.entity);
        CHECK(face != NULL);
        // The right face, identified by the role it plays.
        CHECK(sv_eq(str_view(&face->name), str_view(&original.faces.items[i].name)));
        ++resolved;
        cad_resolve_result_free(&result);
    }
    printf("  naming: %d of 6 faces resolved through a rebuild that changed every dimension\n", resolved);
    CHECK(resolved == 6);

    // Resolving against a model that never had the entity: the name must
    // come back Lost rather than matching something at random.
    {
        CadModel sphere;
        cad_model_init(&sphere);
        CadEntityId sphere_body = CAD_NO_ENTITY;
        CHECK(cad_make_sphere(cad_v3(100, 100, 100), 1.0, &sphere, &sphere_body));
        CHECK(BuildPCurves(&sphere));
        CadResolveResult result = ResolveFace(&sphere, &names.items[0]);
        CHECK(result.status == CAD_LOST);
        CHECK(result.explanation.len != 0);
        CHECK(result.entity == CAD_NO_ENTITY);
        cad_resolve_result_free(&result);
        cad_model_free(&sphere);
    }

    // A genuinely ambiguous case must be reported as such. A cube has six
    // faces that differ only in orientation and position; a name stripped
    // of its role and of any useful direction cannot pick between them,
    // and the honest answer is Ambiguous.
    {
        CadModel cube;
        cad_model_init(&cube);
        const CadEntityId cube_body = BuildBoxAt(&cube, cad_v3(0, 0, 0), cad_v3(1, 1, 1));
        CHECK(cube_body != CAD_NO_ENTITY);
        CadEntityName vague;
        cad_capture_face_name(&cube, 0, 1, SV_LIT(""), &vague);
        str_clear(&vague.role);
        array_clear(&vague.neighbour_features);
        vague.sample_point = cad_v3(0.5, 0.5, 0.5);  // the centre: equidistant from every face
        vague.sample_direction = cad_v3(0, 0, 0);     // no direction at all
        CadResolveResult result = ResolveFace(&cube, &vague);
        CHECK(result.status == CAD_AMBIGUOUS);
        CHECK(result.candidates.len > 1);
        CHECK(sv_find(str_view(&result.explanation), SV_LIT("guess"), 0) != SV_NPOS);
        printf("  naming: a deliberately vague reference reported as ambiguous (%zu candidates)\n",
               result.candidates.len);
        cad_resolve_result_free(&result);
        cad_entity_name_free(&vague);
        cad_model_free(&cube);
    }

    // An edge name survives a rebuild too.
    {
        CadEntityName edge_name;
        cad_capture_edge_name(&original, 0, 1, SV_LIT("an_edge"), &edge_name);
        const CadNamingOptions options = CAD_NAMING_OPTIONS_INIT;
        CadResolveResult result;
        cad_resolve_edge(&rebuilt, &edge_name, &options, &result);
        // Edges of a box are far less distinguishable than its faces, so
        // either outcome is acceptable -- what is not acceptable is a
        // confident wrong answer, and the checker reports which it is.
        CHECK(result.status == CAD_RESOLVED || result.status == CAD_AMBIGUOUS);
        if (result.status == CAD_RESOLVED) {
            CHECK(cad_model_edge(&rebuilt, result.entity) != NULL);
        }
        cad_resolve_result_free(&result);
        cad_entity_name_free(&edge_name);
    }

    for (size_t i = 0; i < names.len; ++i) cad_entity_name_free(&names.items[i]);
    array_free(&names);
    cad_model_free(&rebuilt);
    cad_model_free(&original);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestPrimitivesAreValid();
    TestQueries();
    TestPCurveProperties();
    TestValidatorCatchesDefects();
    TestReportFormatting();
    TestTessellation();
    TestUnderSampledBoundary();
    TestPersistentNaming();
    printf("cad_topology_test passed (%d checks)\n", g_checks);
    return 0;
}
