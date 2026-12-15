// Windowless coverage for cad_assembly.h (plans/CAD_FEM_PLAN.md Part E.6).
//
// THE DEGREE-OF-FREEDOM COUNT IS THE SHARPEST TEST HERE, sharper than any
// position, because it reads the rank of the Jacobian rather than the
// answer: it says what the mates *mean*, not merely where the solver
// stopped. Two plates, one on the other, tell the whole story in four
// numbers -- 6 free, 3 after a coincident mate, 1 after a hole is lined
// up, 0 after a second hole -- and a mate formulated so that it removes
// the wrong count gets caught there even when it happens to produce a
// plausible placement.
//
// The placements are then checked exactly. Every mate used below has a
// unique solution by construction, so "converged" and "converged to the
// right answer" are different claims and both are made.

#include "cad_assembly.h"

#include "cad_feature.h"

#include "cad_pcurve.h"
#include "cad_tessellate.h"
#include "cad_validate.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/array.h"
#include "base/str.h"

static int g_checks = 0;

static void Check(bool condition, const char *expression, int line) {
    ++g_checks;
    if (condition) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expression, __FILE__, line);
    abort();
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

static void CheckMessage(bool condition, const char *expression, int line, const Str *message) {
    if (!condition && message->len > 0) fprintf(stderr, "  reported: %s\n", str_cstr(message));
    Check(condition, expression, line);
}
#define CHECK_MESSAGE(condition, message) CheckMessage((condition), #condition, __LINE__, &(message))

static bool Near(double a, double b, double tol) { return fabs(a - b) <= tol; }
static bool NearVec(CadVec3 a, CadVec3 b, double tol) { return cad_v3_length(cad_v3_sub(a, b)) <= tol; }

static bool Contains(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

// `model` is initialised here.
static void BoxPart(CadModel *model, CadVec3 corner, CadVec3 size, CadEntityId *body) {
    cad_model_init(model);
    Str error = STR_INIT;
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    Check(cad_make_box(corner, size, model, body), "MakeBox", __LINE__);
    Check(cad_build_all_pcurves(model, &options, &error), "BuildAllPCurves", __LINE__);
    str_free(&error);
}

// `model` is initialised here.
static void CylinderPart(CadModel *model, double radius, double height, CadEntityId *body) {
    cad_model_init(model);
    Str error = STR_INIT;
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    Check(cad_make_cylinder(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), radius, height, model, body),
          "MakeCylinder", __LINE__);
    Check(cad_build_all_pcurves(model, &options, &error), "BuildAllPCurves", __LINE__);
    str_free(&error);
}

static CadEntityId FaceFacing(const CadModel *model, CadEntityId body, CadVec3 direction) {
    const CadBody *solid = cad_model_body(model, body);
    if (solid == NULL) return CAD_NO_ENTITY;
    for (size_t s = 0; s < solid->shells.len; ++s) {
        const CadShell *shell = cad_model_shell(model, solid->shells.items[s]);
        for (size_t f = 0; f < shell->faces.len; ++f) {
            const CadEntityId face_id = shell->faces.items[f];
            const CadFace *face = cad_model_face(model, face_id);
            const CadSurface *surface = cad_model_surface_at(model, face->surface);
            if (surface == NULL || surface->kind != CAD_SURFACE_PLANE) continue;
            CadVec3 normal = cad_v3_normalized(cad_v3_cross(surface->as.plane.x_axis, surface->as.plane.y_axis));
            if (face->orientation == CAD_REVERSED) normal = cad_v3_scale(normal, -1.0);
            if (cad_v3_dot(normal, cad_v3_normalized(direction)) > 0.999) return face_id;
        }
    }
    return CAD_NO_ENTITY;
}

// The body's cylindrical face (the last one found), or CAD_NO_ENTITY.
static CadEntityId CylindricalFace(const CadModel *model, CadEntityId body) {
    CadEntityId curved = CAD_NO_ENTITY;
    const CadBody *solid = cad_model_body(model, body);
    for (size_t s = 0; s < solid->shells.len; ++s) {
        const CadShell *shell = cad_model_shell(model, solid->shells.items[s]);
        for (size_t f = 0; f < shell->faces.len; ++f) {
            const CadEntityId face_id = shell->faces.items[f];
            const CadSurface *surface = cad_model_surface_at(model, cad_model_face(model, face_id)->surface);
            if (surface != NULL && surface->kind == CAD_SURFACE_CYLINDER) curved = face_id;
        }
    }
    return curved;
}

static double SolidVolume(const CadModel *model, CadEntityId body) {
    CadValidationReport report;
    cad_validation_report_init(&report);
    const CadValidationOptions validation = cad_validation_options_default();
    const bool valid = cad_validate_body(model, body, &report, &validation);
    cad_validation_report_free(&report);
    if (!valid) return nan("");
    CadTessellationMesh mesh;
    cad_tessellation_mesh_init(&mesh);
    Str error = STR_INIT;
    const CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
    double volume = nan("");
    if (cad_tessellate_body(model, body, &options, &mesh, &error) && cad_tessellation_mesh_is_closed(&mesh)) {
        volume = cad_tessellation_mesh_signed_volume(&mesh);
    }
    str_free(&error);
    cad_tessellation_mesh_free(&mesh);
    return volume;
}

static CadBox3 BodyExtent(const CadModel *model, CadEntityId body) {
    CadBox3 extent = cad_box3_empty();
    const CadBody *solid = cad_model_body(model, body);
    if (solid == NULL) return extent;
    CadEntityIds vertices = CAD_ENTITY_IDS_INIT;
    for (size_t s = 0; s < solid->shells.len; ++s) {
        cad_model_vertices_of_shell(model, solid->shells.items[s], &vertices);
        for (size_t v = 0; v < vertices.len; ++v) {
            cad_box3_expand(&extent, cad_model_vertex(model, vertices.items[v])->point);
        }
    }
    array_free(&vertices);
    return extent;
}

// A mate end, written without brace-initialising every field: the ones
// that record where a datum came from are filled in by
// cad_capture_mate_end and are left alone here. `end` is initialised.
static void On(CadMateEnd *end, int instance, const CadDatum *datum) {
    end->instance = instance;
    cad_datum_free(&end->datum);
    cad_datum_copy(&end->datum, datum);
}

// `d` is initialised here.
static void AxisAt(CadDatum *d, CadVec3 origin, CadVec3 direction) {
    cad_datum_init(d);
    d->kind = CAD_DATUM_AXIS;
    d->origin = origin;
    d->direction = cad_v3_normalized(direction);
}

// `d` is initialised here.
static void PointAt(CadDatum *d, CadVec3 origin) {
    cad_datum_init(d);
    d->kind = CAD_DATUM_POINT;
    d->origin = origin;
}

// On(instance, AxisAt(origin, direction)).
static void OnAxis(CadMateEnd *end, int instance, CadVec3 origin, CadVec3 direction) {
    CadDatum d;
    AxisAt(&d, origin, direction);
    On(end, instance, &d);
    cad_datum_free(&d);
}

// On(instance, PointAt(origin)).
static void OnPoint(CadMateEnd *end, int instance, CadVec3 origin) {
    CadDatum d;
    PointAt(&d, origin);
    On(end, instance, &d);
    cad_datum_free(&d);
}

static CadPlacement Identity(void) {
    const CadPlacement p = CAD_PLACEMENT_INIT;
    return p;
}

static int AddInstance(CadAssembly *a, int part, const char *name, CadPlacement at, bool grounded) {
    return cad_assembly_add_instance(a, part, sv_from_cstr(name), &at, grounded);
}

// Adds `mate` and frees it.
static int AddMate(CadAssembly *a, CadMate *mate) {
    const int id = cad_assembly_add_mate(a, mate);
    cad_mate_free(mate);
    return id;
}

// A fresh report each time, as the C++ AssemblyReport was.
static bool Solve(CadAssembly *a, CadAssemblyReport *report) {
    cad_assembly_report_free(report);
    cad_assembly_report_init(report);
    return cad_assembly_solve(a, report);
}

static bool SolveDeep(CadAssembly *a, CadAssemblyReport *report) {
    cad_assembly_report_free(report);
    cad_assembly_report_init(report);
    return cad_assembly_solve_deep(a, report);
}

// `flat` and `bodies` are replaced.
static bool Flatten(const CadAssembly *a, CadModel *flat, CadEntityIds *bodies, Str *error) {
    cad_model_free(flat);
    cad_model_init(flat);
    array_free(bodies);
    return cad_assembly_flatten(a, flat, bodies, error);
}

static bool IntsContain(const CadInts *ints, int value) {
    for (size_t i = 0; i < ints->len; ++i) {
        if (ints->items[i] == value) return true;
    }
    return false;
}

// --- Rotations -----------------------------------------------------------

static void TestQuaternion(void) {
    // A quarter turn about z takes x to y.
    const CadQuat q = cad_quat_from_axis_angle(cad_v3(0.0, 0.0, 1.0), CAD_HALF_PI);
    CHECK(NearVec(cad_quat_rotate(q, cad_v3(1.0, 0.0, 0.0)), cad_v3(0.0, 1.0, 0.0), 1e-12));
    CHECK(NearVec(cad_quat_rotate(q, cad_v3(0.0, 0.0, 1.0)), cad_v3(0.0, 0.0, 1.0), 1e-12));
    // Composition is rotation after rotation, in that order.
    const CadQuat twice = cad_quat_mul(q, q);
    CHECK(NearVec(cad_quat_rotate(twice, cad_v3(1.0, 0.0, 0.0)), cad_v3(-1.0, 0.0, 0.0), 1e-12));
    // The conjugate undoes it.
    const CadQuat back = cad_quat_mul(cad_quat_conjugate(q), q);
    CHECK(NearVec(cad_quat_rotate(back, cad_v3(3.0, -1.0, 2.0)), cad_v3(3.0, -1.0, 2.0), 1e-12));
    // Length is preserved, which a quaternion that had drifted off the
    // unit sphere would not do.
    const CadQuat tilted = cad_quat_from_axis_angle(cad_v3(1.0, 2.0, -3.0), 1.234);
    CHECK(Near(cad_v3_length(cad_quat_rotate(tilted, cad_v3(4.0, 5.0, 6.0))), cad_v3_length(cad_v3(4.0, 5.0, 6.0)),
               1e-12));
    // Between really takes one to the other, including the half-turn case
    // where there is no preferred axis.
    const CadVec3 targets[] = {{0.0, 1.0, 0.0}, {-1.0, 0.0, 0.0}, {0.3, -0.4, 0.5}};
    for (size_t i = 0; i < 3; ++i) {
        const CadVec3 to = targets[i];
        const CadQuat r = cad_quat_between(cad_v3(1.0, 0.0, 0.0), to);
        CHECK(NearVec(cad_quat_rotate(r, cad_v3(1.0, 0.0, 0.0)), cad_v3_normalized(to), 1e-12));
    }
    // And the matrix form agrees with the direct one, which is what
    // Flatten depends on.
    CadPlacement p = CAD_PLACEMENT_INIT;
    p.position = cad_v3(1.0, -2.0, 3.0);
    p.rotation = tilted;
    const CadMat4 m = cad_placement_to_matrix(&p);
    const CadVec3 points[] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {2.0, -3.0, 0.5}};
    for (size_t i = 0; i < 3; ++i) {
        const CadVec3 v = points[i];
        CHECK(NearVec(cad_mat4_transform_point(&m, v), cad_placement_apply(&p, v), 1e-12));
    }
    CHECK(cad_mat4_linear_determinant(&m) > 0.0);
    printf("quaternions: rotation, composition, inverse and the matrix form all agree\n");
}

// --- Datums --------------------------------------------------------------

static void TestDatums(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    BoxPart(&box, cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 3.0, 4.0), &body);
    Str error = STR_INIT;

    // A planar face gives the plane it lies in, with the face's *outward*
    // normal -- not the surface's own, which for half a box's faces
    // points the other way.
    CadDatum top;
    cad_datum_init(&top);
    CHECK_MESSAGE(cad_datum_from_face(&box, FaceFacing(&box, body, cad_v3(0.0, 0.0, 1.0)), &top, &error), error);
    CHECK(top.kind == CAD_DATUM_PLANE);
    CHECK(NearVec(top.direction, cad_v3(0.0, 0.0, 1.0), 1e-12));
    CHECK(Near(top.origin.z, 4.0, 1e-12));
    CadDatum bottom;
    cad_datum_init(&bottom);
    CHECK_MESSAGE(cad_datum_from_face(&box, FaceFacing(&box, body, cad_v3(0.0, 0.0, -1.0)), &bottom, &error),
                  error);
    CHECK(NearVec(bottom.direction, cad_v3(0.0, 0.0, -1.0), 1e-12));
    CHECK(Near(bottom.origin.z, 0.0, 1e-12));

    CadDatum raised;
    cad_datum_init(&raised);
    CHECK_MESSAGE(cad_offset_datum_plane(&top, 1.5, &raised, &error), error);
    CHECK(Near(raised.origin.z, 5.5, 1e-12));
    {
        CadDatum point;
        PointAt(&point, cad_v3(0.0, 0.0, 0.0));
        CHECK(!cad_offset_datum_plane(&point, 1.0, &raised, &error));
        cad_datum_free(&point);
    }

    // A cylindrical face gives its axis.
    CadEntityId tube_body = CAD_NO_ENTITY;
    CadModel tube;
    CylinderPart(&tube, 2.0, 5.0, &tube_body);
    const CadEntityId curved = CylindricalFace(&tube, tube_body);
    CHECK(curved != CAD_NO_ENTITY);
    CadDatum axis;
    cad_datum_init(&axis);
    CHECK_MESSAGE(cad_datum_from_face(&tube, curved, &axis, &error), error);
    CHECK(axis.kind == CAD_DATUM_AXIS);
    CHECK(NearVec(axis.direction, cad_v3(0.0, 0.0, 1.0), 1e-12));

    // A circular edge stands for its hole, so it gives the axis through
    // the centre rather than the circle.
    CadEntityId rim = CAD_NO_ENTITY;
    {
        const CadBody *solid = cad_model_body(&tube, tube_body);
        CadEntityIds edges = CAD_ENTITY_IDS_INIT;
        for (size_t s = 0; s < solid->shells.len; ++s) {
            cad_model_edges_of_shell(&tube, solid->shells.items[s], &edges);
            for (size_t i = 0; i < edges.len; ++i) {
                const CadEntityId e = edges.items[i];
                const CadCurve3 *curve = cad_model_curve_at(&tube, cad_model_edge(&tube, e)->curve);
                if (curve != NULL && curve->kind == CAD_CURVE_CIRCLE) rim = e;
            }
        }
        array_free(&edges);
    }
    CHECK(rim != CAD_NO_ENTITY);
    CadDatum rim_axis;
    cad_datum_init(&rim_axis);
    CHECK_MESSAGE(cad_datum_from_edge(&tube, rim, &rim_axis, &error), error);
    CHECK(rim_axis.kind == CAD_DATUM_AXIS);
    CHECK(Near(fabs(rim_axis.direction.z), 1.0, 1e-12));
    CHECK(Near(rim_axis.origin.x, 0.0, 1e-12) && Near(rim_axis.origin.y, 0.0, 1e-12));

    // Constructed datums.
    CadDatum through;
    cad_datum_init(&through);
    CHECK_MESSAGE(cad_datum_plane_through_points(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(0, 1, 0), &through, &error),
                  error);
    CHECK(Near(fabs(through.direction.z), 1.0, 1e-12));
    CHECK(!cad_datum_plane_through_points(cad_v3(0, 0, 0), cad_v3(1, 0, 0), cad_v3(2, 0, 0), &through, &error));
    CHECK(Contains(&error, "in a line"));

    CadDatum side;
    cad_datum_init(&side);
    CHECK_MESSAGE(cad_datum_plane_through_points(cad_v3(0, 0, 0), cad_v3(0, 1, 0), cad_v3(0, 0, 1), &side, &error),
                  error);
    CHECK(Near(fabs(side.direction.x), 1.0, 1e-12));
    CadDatum meeting;
    cad_datum_init(&meeting);
    CHECK_MESSAGE(cad_datum_axis_from_planes(&top, &side, &meeting, &error), error);
    // The top of the box is z = 4 and that side is x = 0, so they meet
    // along the y axis at that height.
    CHECK(Near(fabs(meeting.direction.y), 1.0, 1e-12));
    CHECK(Near(meeting.origin.x, 0.0, 1e-12) && Near(meeting.origin.z, 4.0, 1e-12));
    // Two faces of a box that face opposite ways are still parallel.
    CHECK(!cad_datum_axis_from_planes(&top, &bottom, &meeting, &error));
    CHECK(Contains(&error, "parallel"));

    CadDatum where;
    cad_datum_init(&where);
    {
        CadDatum vertical;
        AxisAt(&vertical, cad_v3(1.0, 2.0, 0.0), cad_v3(0, 0, 1));
        CHECK_MESSAGE(cad_datum_point_from_axis_and_plane(&vertical, &top, &where, &error), error);
        cad_datum_free(&vertical);
    }
    CHECK(NearVec(where.origin, cad_v3(1.0, 2.0, 4.0), 1e-12));
    {
        CadDatum lying;
        AxisAt(&lying, cad_v3(0.0, 0.0, 0.0), cad_v3(1, 0, 0));
        CHECK(!cad_datum_point_from_axis_and_plane(&lying, &top, &where, &error));
        cad_datum_free(&lying);
    }

    // And a datum moves with its instance.
    CadPlacement p = CAD_PLACEMENT_INIT;
    p.position = cad_v3(5.0, 0.0, 0.0);
    p.rotation = cad_quat_from_axis_angle(cad_v3(1, 0, 0), CAD_HALF_PI);
    CadDatum moved;
    cad_place_datum(&top, &p, &moved);
    CHECK(NearVec(moved.direction, cad_v3(0.0, -1.0, 0.0), 1e-12));
    CHECK(NearVec(moved.origin, cad_v3(5.0 + top.origin.x, -4.0, top.origin.y), 1e-12));
    printf("datums: from faces, edges and vertices, constructed, offset and placed\n");

    cad_datum_free(&moved);
    cad_datum_free(&where);
    cad_datum_free(&meeting);
    cad_datum_free(&side);
    cad_datum_free(&through);
    cad_datum_free(&rim_axis);
    cad_datum_free(&axis);
    cad_model_free(&tube);
    cad_datum_free(&raised);
    cad_datum_free(&bottom);
    cad_datum_free(&top);
    str_free(&error);
    cad_model_free(&box);
}

// --- Mates and degrees of freedom -----------------------------------------

// Two plates, one lying on the other. The count goes 6, 3, 1, 0 as the
// mates are added, and each of those numbers is a statement about what
// the mate means rather than about where the solver stopped.
static void TestDegreesOfFreedom(void) {
    CadEntityId plate_body = CAD_NO_ENTITY;
    CadModel plate;
    BoxPart(&plate, cad_v3(0.0, 0.0, 0.0), cad_v3(10.0, 6.0, 1.0), &plate_body);

    CadAssembly assembly;
    cad_assembly_init(&assembly);
    const int part = cad_assembly_add_part(&assembly, &plate, plate_body, SV_LIT("plate"));
    const int lower = AddInstance(&assembly, part, "lower", Identity(), true);
    CadPlacement guess = CAD_PLACEMENT_INIT;
    guess.position = cad_v3(4.0, -3.0, 7.0);
    guess.rotation = cad_quat_from_axis_angle(cad_v3(1.0, 2.0, 0.5), 0.7);
    const int upper = AddInstance(&assembly, part, "upper", guess, false);

    CadAssemblyReport report;
    cad_assembly_report_init(&report);
    CHECK(Solve(&assembly, &report));
    printf("two plates, mates added one at a time:\n");
    printf("  no mates:               %d degrees of freedom\n", report.degrees_of_freedom);
    CHECK(report.degrees_of_freedom == 6);

    CadDatum top;
    CadDatum bottom;
    cad_datum_init(&top);
    cad_datum_init(&bottom);
    Str error = STR_INIT;
    CHECK_MESSAGE(cad_datum_from_face(&plate, FaceFacing(&plate, plate_body, cad_v3(0, 0, 1)), &top, &error), error);
    CHECK_MESSAGE(cad_datum_from_face(&plate, FaceFacing(&plate, plate_body, cad_v3(0, 0, -1)), &bottom, &error),
                  error);

    CadMate flush;
    cad_mate_init(&flush);
    flush.kind = CAD_MATE_COINCIDENT;
    str_set(&flush.name, SV_LIT("upper sits on lower"));
    On(&flush.a, lower, &top);
    On(&flush.b, upper, &bottom);
    AddMate(&assembly, &flush);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    printf("  + faces flush:          %d\n", report.degrees_of_freedom);
    CHECK(report.degrees_of_freedom == 3);

    CadMate hole;
    cad_mate_init(&hole);
    hole.kind = CAD_MATE_CONCENTRIC;
    str_set(&hole.name, SV_LIT("first hole"));
    OnAxis(&hole.a, lower, cad_v3(2.0, 3.0, 0.0), cad_v3(0, 0, 1));
    OnAxis(&hole.b, upper, cad_v3(2.0, 3.0, 0.0), cad_v3(0, 0, 1));
    AddMate(&assembly, &hole);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    printf("  + one hole lined up:    %d\n", report.degrees_of_freedom);
    // Two of the concentric mate's four go to angles the flush mate had
    // already taken, so it is worth two here and not four.
    CHECK(report.degrees_of_freedom == 1);

    CadMate second;
    cad_mate_init(&second);
    second.kind = CAD_MATE_CONCENTRIC;
    str_set(&second.name, SV_LIT("second hole"));
    OnAxis(&second.a, lower, cad_v3(8.0, 3.0, 0.0), cad_v3(0, 0, 1));
    OnAxis(&second.b, upper, cad_v3(8.0, 3.0, 0.0), cad_v3(0, 0, 1));
    AddMate(&assembly, &second);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    printf("  + a second hole:        %d, residual %.3e in %d iterations\n", report.degrees_of_freedom,
           report.residual, report.iterations);
    CHECK(report.degrees_of_freedom == 0);

    // And it converged to the one placement those mates describe, from a
    // starting guess that was nowhere near it.
    const CadPlacement solved = cad_assembly_instance(&assembly, upper)->placement;
    CHECK(NearVec(solved.position, cad_v3(0.0, 0.0, 1.0), 1e-7));
    CHECK(NearVec(cad_quat_rotate(solved.rotation, cad_v3(1, 0, 0)), cad_v3(1, 0, 0), 1e-7));
    CHECK(NearVec(cad_quat_rotate(solved.rotation, cad_v3(0, 0, 1)), cad_v3(0, 0, 1), 1e-7));
    CHECK(report.residual < 1e-9);

    // Flattened, the stack is 10 by 6 by 2 and weighs what two plates
    // weigh -- which is the check that a solved placement is a real
    // transform and not just a number in a report.
    CadModel flat;
    cad_model_init(&flat);
    CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
    CHECK_MESSAGE(Flatten(&assembly, &flat, &bodies, &error), error);
    CHECK(bodies.len == 2);
    CHECK(Near(SolidVolume(&flat, bodies.items[0]) + SolidVolume(&flat, bodies.items[1]), 120.0, 1e-9));
    CHECK(Near(BodyExtent(&flat, bodies.items[1]).z.lo, 1.0, 1e-7));
    CHECK(Near(BodyExtent(&flat, bodies.items[1]).z.hi, 2.0, 1e-7));
    printf("  flattened: two plates, %.6f in all, the upper from z=1 to z=2\n",
           SolidVolume(&flat, bodies.items[0]) + SolidVolume(&flat, bodies.items[1]));

    array_free(&bodies);
    cad_model_free(&flat);
    str_free(&error);
    cad_datum_free(&bottom);
    cad_datum_free(&top);
    cad_assembly_report_free(&report);
    cad_assembly_free(&assembly);
    cad_model_free(&plate);
}

static void TestOffsetAndDistance(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    BoxPart(&box, cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 2.0, 2.0), &body);
    Str error = STR_INIT;
    CadDatum right;
    CadDatum left;
    cad_datum_init(&right);
    cad_datum_init(&left);
    CHECK_MESSAGE(cad_datum_from_face(&box, FaceFacing(&box, body, cad_v3(1, 0, 0)), &right, &error), error);
    CHECK_MESSAGE(cad_datum_from_face(&box, FaceFacing(&box, body, cad_v3(-1, 0, 0)), &left, &error), error);

    const double gaps[] = {0.0, 0.5, 3.0};
    for (size_t i = 0; i < 3; ++i) {
        const double gap = gaps[i];
        CadAssembly assembly;
        cad_assembly_init(&assembly);
        const int part = cad_assembly_add_part(&assembly, &box, body, SV_LIT("cube"));
        const int fixed = AddInstance(&assembly, part, "fixed", Identity(), true);
        CadPlacement guess = CAD_PLACEMENT_INIT;
        guess.position = cad_v3(-7.0, 2.0, 1.0);
        const int free_id = AddInstance(&assembly, part, "free", guess, false);
        CadMate mate;
        cad_mate_init(&mate);
        mate.kind = gap == 0.0 ? CAD_MATE_COINCIDENT : CAD_MATE_OFFSET;
        On(&mate.a, fixed, &right);
        On(&mate.b, free_id, &left);
        mate.value = gap;
        AddMate(&assembly, &mate);
        CadAssemblyReport report;
        cad_assembly_report_init(&report);
        CHECK_MESSAGE(Solve(&assembly, &report), report.error);
        CHECK(report.degrees_of_freedom == 3);
        CadModel flat;
        cad_model_init(&flat);
        CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
        CHECK_MESSAGE(Flatten(&assembly, &flat, &bodies, &error), error);
        // The free cube's near face is exactly `gap` beyond the fixed
        // one's far face.
        CHECK(Near(BodyExtent(&flat, bodies.items[1]).x.lo, 2.0 + gap, 1e-7));
        array_free(&bodies);
        cad_model_free(&flat);
        cad_assembly_report_free(&report);
        cad_assembly_free(&assembly);
    }
    printf("offset: a cube held 0, 0.5 and 3 beyond another's face\n");

    // Distance between two points, which leaves a sphere of solutions --
    // five degrees of freedom -- but pins the one number it names.
    CadAssembly assembly;
    cad_assembly_init(&assembly);
    const int part = cad_assembly_add_part(&assembly, &box, body, SV_LIT("cube"));
    const int fixed = AddInstance(&assembly, part, "fixed", Identity(), true);
    CadPlacement guess = CAD_PLACEMENT_INIT;
    guess.position = cad_v3(1.0, 1.0, 1.0);
    const int free_id = AddInstance(&assembly, part, "free", guess, false);
    CadMate span;
    cad_mate_init(&span);
    span.kind = CAD_MATE_DISTANCE;
    OnPoint(&span.a, fixed, cad_v3(0.0, 0.0, 0.0));
    OnPoint(&span.b, free_id, cad_v3(0.0, 0.0, 0.0));
    span.value = 9.0;
    AddMate(&assembly, &span);
    CadAssemblyReport report;
    cad_assembly_report_init(&report);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    CHECK(report.degrees_of_freedom == 5);
    CHECK(Near(cad_v3_length(cad_assembly_instance(&assembly, free_id)->placement.position), 9.0, 1e-7));
    printf("distance: one number pinned, five degrees of freedom left\n");

    cad_assembly_report_free(&report);
    cad_assembly_free(&assembly);
    cad_datum_free(&left);
    cad_datum_free(&right);
    str_free(&error);
    cad_model_free(&box);
}

static void TestAngleAndParallel(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    BoxPart(&box, cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 2.0, 2.0), &body);

    const double angles[] = {30.0, 45.0, 90.0, 120.0};
    for (size_t i = 0; i < 4; ++i) {
        const double degrees = angles[i];
        CadAssembly assembly;
        cad_assembly_init(&assembly);
        const int part = cad_assembly_add_part(&assembly, &box, body, SV_LIT("cube"));
        const int fixed = AddInstance(&assembly, part, "fixed", Identity(), true);
        CadPlacement guess = CAD_PLACEMENT_INIT;
        guess.rotation = cad_quat_from_axis_angle(cad_v3(0, 0, 1), 0.2);
        const int free_id = AddInstance(&assembly, part, "free", guess, false);
        CadMate angle;
        cad_mate_init(&angle);
        angle.kind = CAD_MATE_ANGLE;
        OnAxis(&angle.a, fixed, cad_v3(0.0, 0.0, 0.0), cad_v3(1, 0, 0));
        OnAxis(&angle.b, free_id, cad_v3(0.0, 0.0, 0.0), cad_v3(1, 0, 0));
        angle.value = cad_deg_to_rad(degrees);
        AddMate(&assembly, &angle);
        CadAssemblyReport report;
        cad_assembly_report_init(&report);
        CHECK_MESSAGE(Solve(&assembly, &report), report.error);
        CHECK(report.degrees_of_freedom == 5);
        const CadVec3 turned =
            cad_quat_rotate(cad_assembly_instance(&assembly, free_id)->placement.rotation, cad_v3(1, 0, 0));
        CHECK(Near(acos(fmax(-1.0, fmin(1.0, cad_v3_dot(turned, cad_v3(1, 0, 0))))), cad_deg_to_rad(degrees), 1e-7));
        cad_assembly_report_free(&report);
        cad_assembly_free(&assembly);
    }
    printf("angle: 30, 45, 90 and 120 degrees, each held to 1e-7\n");

    CadAssembly assembly;
    cad_assembly_init(&assembly);
    const int part = cad_assembly_add_part(&assembly, &box, body, SV_LIT("cube"));
    const int fixed = AddInstance(&assembly, part, "fixed", Identity(), true);
    CadPlacement guess = CAD_PLACEMENT_INIT;
    guess.rotation = cad_quat_from_axis_angle(cad_v3(1, 1, 0), 1.1);
    const int free_id = AddInstance(&assembly, part, "free", guess, false);
    CadMate parallel;
    cad_mate_init(&parallel);
    parallel.kind = CAD_MATE_PARALLEL;
    OnAxis(&parallel.a, fixed, cad_v3(0.0, 0.0, 0.0), cad_v3(0, 0, 1));
    OnAxis(&parallel.b, free_id, cad_v3(0.0, 0.0, 0.0), cad_v3(0, 0, 1));
    AddMate(&assembly, &parallel);
    CadAssemblyReport report;
    cad_assembly_report_init(&report);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    CHECK(report.degrees_of_freedom == 4);
    const CadVec3 up = cad_quat_rotate(cad_assembly_instance(&assembly, free_id)->placement.rotation, cad_v3(0, 0, 1));
    CHECK(Near(fabs(up.z), 1.0, 1e-7));
    printf("parallel: either way round, four degrees of freedom left\n");

    cad_assembly_report_free(&report);
    cad_assembly_free(&assembly);
    cad_model_free(&box);
}

static void TestConcentricEitherWayRound(void) {
    // A pin into a hole goes in from either end, which is what makes
    // concentric a cross product rather than a difference. Starting the
    // pin upside down has to converge, not fight.
    CadEntityId pin_body = CAD_NO_ENTITY;
    CadModel pin;
    CylinderPart(&pin, 0.5, 4.0, &pin_body);
    CadEntityId plate_body = CAD_NO_ENTITY;
    CadModel plate;
    BoxPart(&plate, cad_v3(-5.0, -5.0, 0.0), cad_v3(10.0, 10.0, 1.0), &plate_body);

    CadAssembly assembly;
    cad_assembly_init(&assembly);
    const int plate_part = cad_assembly_add_part(&assembly, &plate, plate_body, SV_LIT("plate"));
    const int pin_part = cad_assembly_add_part(&assembly, &pin, pin_body, SV_LIT("pin"));
    const int base = AddInstance(&assembly, plate_part, "plate", Identity(), true);
    CadPlacement upside_down = CAD_PLACEMENT_INIT;
    upside_down.position = cad_v3(3.0, -2.0, 6.0);
    upside_down.rotation = cad_quat_from_axis_angle(cad_v3(1, 0, 0), CAD_PI * 0.9);
    const int post = AddInstance(&assembly, pin_part, "pin", upside_down, false);

    CadMate concentric;
    cad_mate_init(&concentric);
    concentric.kind = CAD_MATE_CONCENTRIC;
    OnAxis(&concentric.a, base, cad_v3(1.0, 2.0, 0.0), cad_v3(0, 0, 1));
    OnAxis(&concentric.b, post, cad_v3(0.0, 0.0, 0.0), cad_v3(0, 0, 1));
    AddMate(&assembly, &concentric);
    CadAssemblyReport report;
    cad_assembly_report_init(&report);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    CHECK(report.degrees_of_freedom == 2);
    // On the axis, whichever way up it ended.
    const CadPlacement p = cad_assembly_instance(&assembly, post)->placement;
    const CadVec3 on_axis = cad_placement_apply(&p, cad_v3(0.0, 0.0, 0.0));
    CHECK(Near(on_axis.x, 1.0, 1e-7) && Near(on_axis.y, 2.0, 1e-7));
    CHECK(Near(fabs(cad_quat_rotate(p.rotation, cad_v3(0, 0, 1)).z), 1.0, 1e-7));
    printf("concentric: a pin started upside down still lands on the axis (%.6f, %.6f)\n", on_axis.x, on_axis.y);

    cad_assembly_report_free(&report);
    cad_assembly_free(&assembly);
    cad_model_free(&plate);
    cad_model_free(&pin);
}

static void TestOverAndUnderConstrained(void) {
    CadEntityId body = CAD_NO_ENTITY;
    CadModel box;
    BoxPart(&box, cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 2.0, 2.0), &body);
    Str error = STR_INIT;
    CadDatum right;
    CadDatum left;
    cad_datum_init(&right);
    cad_datum_init(&left);
    CHECK_MESSAGE(cad_datum_from_face(&box, FaceFacing(&box, body, cad_v3(1, 0, 0)), &right, &error), error);
    CHECK_MESSAGE(cad_datum_from_face(&box, FaceFacing(&box, body, cad_v3(-1, 0, 0)), &left, &error), error);

    // The same mate twice. Redundant, consistent, and not an error: the
    // rank is what counts, so the degree-of-freedom count is unchanged
    // and nothing is reported.
    {
        CadAssembly assembly;
        cad_assembly_init(&assembly);
        const int part = cad_assembly_add_part(&assembly, &box, body, SV_LIT("cube"));
        const int fixed = AddInstance(&assembly, part, "fixed", Identity(), true);
        const int free_id = AddInstance(&assembly, part, "free", Identity(), false);
        for (int i = 0; i < 2; ++i) {
            CadMate mate;
            cad_mate_init(&mate);
            mate.kind = CAD_MATE_COINCIDENT;
            On(&mate.a, fixed, &right);
            On(&mate.b, free_id, &left);
            AddMate(&assembly, &mate);
        }
        CadAssemblyReport report;
        cad_assembly_report_init(&report);
        CHECK_MESSAGE(Solve(&assembly, &report), report.error);
        CHECK(report.degrees_of_freedom == 3);
        CHECK(report.unsatisfied.len == 0);
        printf("the same mate twice: still 3 degrees of freedom, nothing reported\n");
        cad_assembly_report_free(&report);
        cad_assembly_free(&assembly);
    }

    // Two mates that cannot both hold: the same faces asked for two
    // different gaps. The solver splits the difference, and the report
    // names both, because which one to give up is not its decision.
    {
        CadAssembly assembly;
        cad_assembly_init(&assembly);
        const int part = cad_assembly_add_part(&assembly, &box, body, SV_LIT("cube"));
        const int fixed = AddInstance(&assembly, part, "fixed", Identity(), true);
        const int free_id = AddInstance(&assembly, part, "free", Identity(), false);
        CadMate near_mate;
        cad_mate_init(&near_mate);
        near_mate.kind = CAD_MATE_OFFSET;
        On(&near_mate.a, fixed, &right);
        On(&near_mate.b, free_id, &left);
        near_mate.value = 1.0;
        const int a = cad_assembly_add_mate(&assembly, &near_mate);
        CadMate far_mate;
        cad_mate_copy(&far_mate, &near_mate);
        far_mate.value = 4.0;
        const int b = AddMate(&assembly, &far_mate);
        cad_mate_free(&near_mate);
        CadAssemblyReport report;
        cad_assembly_report_init(&report);
        CHECK(!Solve(&assembly, &report));
        printf("two gaps at once: %s\n", str_cstr(&report.error));
        CHECK(report.unsatisfied.len == 2);
        CHECK(report.unsatisfied.items[0] == a && report.unsatisfied.items[1] == b);
        // Least squares, so it sits halfway between what the two asked
        // for: one wanted the face at x = 3, the other at x = 6.
        CHECK(Near(cad_assembly_instance(&assembly, free_id)->placement.position.x, 4.5, 1e-6));
        CHECK(Near(report.residual, 1.5, 1e-6));
        cad_assembly_report_free(&report);
        cad_assembly_free(&assembly);
    }

    // Nothing grounded: the mates are still satisfiable, but the whole
    // assembly can be picked up and moved, so six degrees of freedom
    // survive that no amount of mating removes.
    {
        CadAssembly assembly;
        cad_assembly_init(&assembly);
        const int part = cad_assembly_add_part(&assembly, &box, body, SV_LIT("cube"));
        const int one = AddInstance(&assembly, part, "one", Identity(), false);
        CadPlacement guess = CAD_PLACEMENT_INIT;
        guess.position = cad_v3(5.0, 1.0, 0.0);
        const int two = AddInstance(&assembly, part, "two", guess, false);
        CadMate mate;
        cad_mate_init(&mate);
        mate.kind = CAD_MATE_COINCIDENT;
        On(&mate.a, one, &right);
        On(&mate.b, two, &left);
        AddMate(&assembly, &mate);
        CadAssemblyReport report;
        cad_assembly_report_init(&report);
        CHECK_MESSAGE(Solve(&assembly, &report), report.error);
        CHECK(report.degrees_of_freedom == 9);
        printf("nothing grounded: 9 degrees of freedom, being 3 from the mate and 6 for the "
               "whole assembly\n");
        cad_assembly_report_free(&report);
        cad_assembly_free(&assembly);
    }

    // A mate naming an instance that is not there is refused rather than
    // quietly skipped.
    {
        CadAssembly assembly;
        cad_assembly_init(&assembly);
        const int part = cad_assembly_add_part(&assembly, &box, body, SV_LIT("cube"));
        const int one = AddInstance(&assembly, part, "one", Identity(), true);
        CadMate mate;
        cad_mate_init(&mate);
        mate.kind = CAD_MATE_COINCIDENT;
        On(&mate.a, one, &right);
        On(&mate.b, 999, &left);
        AddMate(&assembly, &mate);
        CadAssemblyReport report;
        cad_assembly_report_init(&report);
        CHECK(!Solve(&assembly, &report));
        CHECK(Contains(&report.error, "not here"));
        cad_assembly_report_free(&report);
        cad_assembly_free(&assembly);
    }

    cad_datum_free(&left);
    cad_datum_free(&right);
    str_free(&error);
    cad_model_free(&box);
}

// --- Sub-assemblies ------------------------------------------------------

typedef struct PairParts {
    const CadModel *cube;
    CadEntityId cube_body;
    const CadDatum *right;
    const CadDatum *left;
    const CadDatum *bottom;
} PairParts;

// A pair: two cubes side by side, fully pinned to each other. `pair` is
// initialised here.
static void MakePair(CadAssembly *pair, const PairParts *with) {
    cad_assembly_init(pair);
    const int part = cad_assembly_add_part(pair, with->cube, with->cube_body, SV_LIT("cube"));
    const int first = AddInstance(pair, part, "first", Identity(), true);
    CadPlacement guess = CAD_PLACEMENT_INIT;
    guess.position = cad_v3(4.0, 1.0, 1.0);
    const int second = AddInstance(pair, part, "second", guess, false);
    CadMate side;
    cad_mate_init(&side);
    side.kind = CAD_MATE_COINCIDENT;
    On(&side.a, first, with->right);
    On(&side.b, second, with->left);
    AddMate(pair, &side);
    CadMate level;
    cad_mate_init(&level);
    level.kind = CAD_MATE_COINCIDENT;
    level.flip = true;
    On(&level.a, first, with->bottom);
    On(&level.b, second, with->bottom);
    AddMate(pair, &level);
    CadMate aligned;
    cad_mate_init(&aligned);
    aligned.kind = CAD_MATE_POINT_ON_POINT;
    OnPoint(&aligned.a, first, cad_v3(2.0, 0.0, 0.0));
    OnPoint(&aligned.b, second, cad_v3(0.0, 0.0, 0.0));
    AddMate(pair, &aligned);
}

// Two instances of `inner_assembly`, the second `height` above the first.
// `out` is initialised here and refers to `inner_assembly`, which must
// outlive it.
static void StackOf(CadAssembly *out, CadAssembly *inner_assembly, double height) {
    cad_assembly_init(out);
    const int part = cad_assembly_add_sub_assembly(out, inner_assembly, SV_LIT("level"));
    const int a = AddInstance(out, part, "a", Identity(), true);
    CadPlacement up = CAD_PLACEMENT_INIT;
    up.position = cad_v3(0.0, 0.0, height);
    AddInstance(out, part, "b", up, true);
    (void)a;
}

// A sub-assembly is rigid from outside: its own mates are solved within
// it, and the parent places it as one piece. The saving is in the
// parameters -- six for the whole sub-assembly rather than six for every
// part in it -- and the degree-of-freedom count is where that shows.
static void TestSubAssembly(void) {
    CadEntityId cube_body = CAD_NO_ENTITY;
    CadModel cube;
    BoxPart(&cube, cad_v3(0.0, 0.0, 0.0), cad_v3(2.0, 2.0, 2.0), &cube_body);
    Str error = STR_INIT;
    CadDatum right;
    CadDatum left;
    cad_datum_init(&right);
    cad_datum_init(&left);
    CHECK_MESSAGE(cad_datum_from_face(&cube, FaceFacing(&cube, cube_body, cad_v3(1, 0, 0)), &right, &error), error);
    CHECK_MESSAGE(cad_datum_from_face(&cube, FaceFacing(&cube, cube_body, cad_v3(-1, 0, 0)), &left, &error), error);
    CadDatum top;
    CadDatum bottom;
    cad_datum_init(&top);
    cad_datum_init(&bottom);
    CHECK_MESSAGE(cad_datum_from_face(&cube, FaceFacing(&cube, cube_body, cad_v3(0, 0, 1)), &top, &error), error);
    CHECK_MESSAGE(cad_datum_from_face(&cube, FaceFacing(&cube, cube_body, cad_v3(0, 0, -1)), &bottom, &error),
                  error);
    const PairParts with = {&cube, cube_body, &right, &left, &bottom};

    CadAssembly pair;
    MakePair(&pair, &with);
    CadAssemblyReport inner;
    cad_assembly_report_init(&inner);
    CHECK_MESSAGE(Solve(&pair, &inner), inner.error);
    CHECK(inner.degrees_of_freedom == 0);
    CadModel pair_flat;
    cad_model_init(&pair_flat);
    CadEntityIds pair_bodies = CAD_ENTITY_IDS_INIT;
    CHECK_MESSAGE(Flatten(&pair, &pair_flat, &pair_bodies, &error), error);
    CHECK(pair_bodies.len == 2);
    CHECK(Near(BodyExtent(&pair_flat, pair_bodies.items[1]).x.lo, 2.0, 1e-7));

    // Now two of those pairs, stacked. Four cubes, but the outer solve
    // carries one instance's six parameters, not two.
    CadAssembly outer_pair;
    MakePair(&outer_pair, &with);
    CadAssembly outer;
    cad_assembly_init(&outer);
    const int pair_part = cad_assembly_add_sub_assembly(&outer, &outer_pair, SV_LIT("pair"));
    const int lower = AddInstance(&outer, pair_part, "lower", Identity(), true);
    CadPlacement guess = CAD_PLACEMENT_INIT;
    guess.position = cad_v3(-3.0, 5.0, 9.0);
    guess.rotation = cad_quat_from_axis_angle(cad_v3(1.0, 0.3, 0.2), 0.9);
    const int upper = AddInstance(&outer, pair_part, "upper", guess, false);

    CadMate stacked;
    cad_mate_init(&stacked);
    stacked.kind = CAD_MATE_COINCIDENT;
    On(&stacked.a, lower, &top);
    On(&stacked.b, upper, &bottom);
    AddMate(&outer, &stacked);
    CadMate ends;
    cad_mate_init(&ends);
    ends.kind = CAD_MATE_POINT_ON_POINT;
    OnPoint(&ends.a, lower, cad_v3(0.0, 0.0, 2.0));
    OnPoint(&ends.b, upper, cad_v3(0.0, 0.0, 0.0));
    AddMate(&outer, &ends);
    CadMate square;
    cad_mate_init(&square);
    square.kind = CAD_MATE_PARALLEL;
    OnAxis(&square.a, lower, cad_v3(0.0, 0.0, 0.0), cad_v3(1, 0, 0));
    OnAxis(&square.b, upper, cad_v3(0.0, 0.0, 0.0), cad_v3(1, 0, 0));
    AddMate(&outer, &square);

    CadAssemblyReport report;
    cad_assembly_report_init(&report);
    CHECK_MESSAGE(SolveDeep(&outer, &report), report.error);
    printf("two pairs stacked: %d degrees of freedom over one instance's six\n", report.degrees_of_freedom);
    CHECK(report.degrees_of_freedom == 0);

    // Flattened, the nesting is gone: four cubes, each placed once, in a
    // 4 by 2 by 4 block. A transform applied twice -- once inside and
    // once outside -- would put them somewhere else entirely.
    CadModel flat;
    cad_model_init(&flat);
    CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
    CHECK_MESSAGE(Flatten(&outer, &flat, &bodies, &error), error);
    CHECK(bodies.len == 4);
    double total = 0.0;
    CadBox3 whole = cad_box3_empty();
    for (size_t i = 0; i < bodies.len; ++i) {
        const CadEntityId b = bodies.items[i];
        total += SolidVolume(&flat, b);
        const CadBox3 extent = BodyExtent(&flat, b);
        cad_box3_expand(&whole, cad_v3(extent.x.lo, extent.y.lo, extent.z.lo));
        cad_box3_expand(&whole, cad_v3(extent.x.hi, extent.y.hi, extent.z.hi));
    }
    printf("  flattened to four cubes, %.6f, filling %.1f x %.1f x %.1f\n", total, cad_interval_width(whole.x),
           cad_interval_width(whole.y), cad_interval_width(whole.z));
    CHECK(Near(total, 32.0, 1e-9));
    CHECK(Near(cad_interval_width(whole.x), 4.0, 1e-7));
    CHECK(Near(cad_interval_width(whole.y), 2.0, 1e-7));
    CHECK(Near(cad_interval_width(whole.z), 4.0, 1e-7));

    // Three levels deep, to check the transforms compose rather than
    // accumulate: a pair of pairs of pairs is eight cubes and nothing
    // placed twice.
    CadAssembly deepest_pair;
    MakePair(&deepest_pair, &with);
    CadAssembly two;
    StackOf(&two, &deepest_pair, 2.0);
    CadAssembly four;
    StackOf(&four, &two, 4.0);
    CadAssembly deep;
    cad_assembly_init(&deep);
    const int deep_part = cad_assembly_add_sub_assembly(&deep, &four, SV_LIT("four"));
    AddInstance(&deep, deep_part, "all", Identity(), true);
    CadAssemblyReport deep_report;
    cad_assembly_report_init(&deep_report);
    CHECK_MESSAGE(SolveDeep(&deep, &deep_report), deep_report.error);
    CadModel deep_flat;
    cad_model_init(&deep_flat);
    CadEntityIds deep_bodies = CAD_ENTITY_IDS_INIT;
    CHECK_MESSAGE(Flatten(&deep, &deep_flat, &deep_bodies, &error), error);
    CHECK(deep_bodies.len == 8);
    double deep_total = 0.0;
    CadBox3 deep_extent = cad_box3_empty();
    for (size_t i = 0; i < deep_bodies.len; ++i) {
        const CadEntityId b = deep_bodies.items[i];
        deep_total += SolidVolume(&deep_flat, b);
        const CadBox3 e = BodyExtent(&deep_flat, b);
        cad_box3_expand(&deep_extent, cad_v3(e.x.lo, e.y.lo, e.z.lo));
        cad_box3_expand(&deep_extent, cad_v3(e.x.hi, e.y.hi, e.z.hi));
    }
    CHECK(Near(deep_total, 64.0, 1e-9));
    CHECK(Near(cad_interval_width(deep_extent.z), 8.0, 1e-7));
    printf("  three levels deep: eight cubes over a height of %.1f\n", cad_interval_width(deep_extent.z));

    // Sub-assemblies are borrowed, so each goes after the one holding it.
    array_free(&deep_bodies);
    cad_model_free(&deep_flat);
    cad_assembly_report_free(&deep_report);
    cad_assembly_free(&deep);
    cad_assembly_free(&four);
    cad_assembly_free(&two);
    cad_assembly_free(&deepest_pair);
    array_free(&bodies);
    cad_model_free(&flat);
    cad_assembly_report_free(&report);
    cad_assembly_free(&outer);
    cad_assembly_free(&outer_pair);
    array_free(&pair_bodies);
    cad_model_free(&pair_flat);
    cad_assembly_report_free(&inner);
    cad_assembly_free(&pair);
    cad_datum_free(&bottom);
    cad_datum_free(&top);
    cad_datum_free(&left);
    cad_datum_free(&right);
    str_free(&error);
    cad_model_free(&cube);
}

// --- Mates that survive a rebuild ---------------------------------------

static bool RebuildTree(void *ctx, Str *error) { return cad_feature_tree_rebuild((CadFeatureTree *)ctx, error); }

// A 10 x 6 plate of the given thickness. `tree` is initialised here.
static void PlateTree(CadFeatureTree *tree, double thickness) {
    cad_feature_tree_init(tree);
    CadSketch sketch;
    cad_sketch_init(&sketch);
    cad_sketch_plane_free(&sketch.plane);
    cad_plane_from_normal(cad_v3(0.0, 0.0, 0.0), cad_v3(0.0, 0.0, 1.0), &sketch.plane);
    const CadSketchId a = cad_sketch_add_point(&sketch, cad_v2(0.0, 0.0), false);
    const CadSketchId b = cad_sketch_add_point(&sketch, cad_v2(10.0, 0.0), false);
    const CadSketchId c = cad_sketch_add_point(&sketch, cad_v2(10.0, 6.0), false);
    const CadSketchId d = cad_sketch_add_point(&sketch, cad_v2(0.0, 6.0), false);
    cad_sketch_add_line_from_points(&sketch, a, b, false);
    cad_sketch_add_line_from_points(&sketch, b, c, false);
    cad_sketch_add_line_from_points(&sketch, c, d, false);
    cad_sketch_add_line_from_points(&sketch, d, a, false);
    const int sketch_id = cad_feature_tree_add_sketch(tree, &sketch, SV_LIT("outline"));
    CadFeature extrude;
    cad_feature_init(&extrude);
    extrude.kind = CAD_FEATURE_EXTRUDE;
    str_set(&extrude.name, SV_LIT("plate"));
    extrude.sketch = sketch_id;
    extrude.distance = thickness;
    cad_feature_tree_add_feature(tree, &extrude);
    Str error = STR_INIT;
    Check(cad_feature_tree_rebuild(tree, &error), "tree->Rebuild", __LINE__);
    str_free(&error);
    cad_feature_free(&extrude);
    cad_sketch_free(&sketch);
}

// A mate that remembers only the plane it was made on is wrong the moment
// the part changes thickness. One that remembers the *face* is still
// right, and Part B.4 is what turns the name back into a face.
static void TestMatesSurviveARebuild(void) {
    CadFeatureTree lower_tree;
    PlateTree(&lower_tree, 1.0);
    CadFeatureTree upper_tree;
    PlateTree(&upper_tree, 1.0);

    CadAssembly assembly;
    cad_assembly_init(&assembly);
    const int lower_part =
        cad_assembly_add_part_from_tree(&assembly, &lower_tree, RebuildTree, &lower_tree, SV_LIT("lower plate"));
    const int upper_part =
        cad_assembly_add_part_from_tree(&assembly, &upper_tree, RebuildTree, &upper_tree, SV_LIT("upper plate"));
    const int lower = AddInstance(&assembly, lower_part, "lower", Identity(), true);
    CadPlacement guess = CAD_PLACEMENT_INIT;
    guess.position = cad_v3(2.0, 1.0, 5.0);
    const int upper = AddInstance(&assembly, upper_part, "upper", guess, false);

    // Copies, as the C++ test's references were into the part mirrors,
    // which only a rebuild replaces (and these are not used after one).
    CadModel lower_model;
    CadModel upper_model;
    cad_model_copy(&lower_model, &cad_assembly_part(&assembly, lower_part)->model);
    cad_model_copy(&upper_model, &cad_assembly_part(&assembly, upper_part)->model);
    const CadEntityId lower_body = cad_assembly_part(&assembly, lower_part)->body;
    const CadEntityId upper_body = cad_assembly_part(&assembly, upper_part)->body;

    Str error = STR_INIT;
    CadMate flush;
    cad_mate_init(&flush);
    flush.kind = CAD_MATE_COINCIDENT;
    str_set(&flush.name, SV_LIT("upper sits on lower"));
    CHECK_MESSAGE(cad_capture_mate_end(&lower_model, FaceFacing(&lower_model, lower_body, cad_v3(0, 0, 1)), false,
                                       lower, -1, SV_LIT(""), &flush.a, &error),
                  error);
    CHECK_MESSAGE(cad_capture_mate_end(&upper_model, FaceFacing(&upper_model, upper_body, cad_v3(0, 0, -1)), false,
                                       upper, -1, SV_LIT(""), &flush.b, &error),
                  error);
    AddMate(&assembly, &flush);

    // The other two mates line the plates up sideways, and they are named
    // too. Side faces are the right thing to use here: they do not move
    // when the plate is thickened, so this test is about the *top* face
    // following, with everything else held still.
    CadMate along_x;
    cad_mate_init(&along_x);
    along_x.kind = CAD_MATE_COINCIDENT;
    along_x.flip = true;  // both face the same way, so their planes coincide
    CHECK_MESSAGE(cad_capture_mate_end(&lower_model, FaceFacing(&lower_model, lower_body, cad_v3(0, -1, 0)), false,
                                       lower, -1, SV_LIT(""), &along_x.a, &error),
                  error);
    CHECK_MESSAGE(cad_capture_mate_end(&upper_model, FaceFacing(&upper_model, upper_body, cad_v3(0, -1, 0)), false,
                                       upper, -1, SV_LIT(""), &along_x.b, &error),
                  error);
    AddMate(&assembly, &along_x);

    CadMate along_y;
    cad_mate_init(&along_y);
    along_y.kind = CAD_MATE_COINCIDENT;
    along_y.flip = true;
    CHECK_MESSAGE(cad_capture_mate_end(&lower_model, FaceFacing(&lower_model, lower_body, cad_v3(1, 0, 0)), false,
                                       lower, -1, SV_LIT(""), &along_y.a, &error),
                  error);
    CHECK_MESSAGE(cad_capture_mate_end(&upper_model, FaceFacing(&upper_model, upper_body, cad_v3(1, 0, 0)), false,
                                       upper, -1, SV_LIT(""), &along_y.b, &error),
                  error);
    AddMate(&assembly, &along_y);

    CadAssemblyReport report;
    cad_assembly_report_init(&report);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    CHECK(Near(cad_assembly_instance(&assembly, upper)->placement.position.z, 1.0, 1e-7));
    printf("plates 1 thick: the upper sits at z = %.6f\n", cad_assembly_instance(&assembly, upper)->placement.position.z);

    // Now thicken the lower plate. Its top face is somewhere else
    // entirely, and the mate has to follow it there.
    cad_feature_tree_get_mutable(&lower_tree, lower_tree.features.items[lower_tree.features.len - 1].id)->distance =
        4.0;
    CadInts lost = {NULL, 0, 0};
    CHECK_MESSAGE(cad_assembly_rebuild_parts(&assembly, &lost, &error), error);
    CHECK(lost.len == 0);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    CHECK(report.lost.len == 0);
    printf("after thickening the lower plate to 4: the upper sits at z = %.6f\n",
           cad_assembly_instance(&assembly, upper)->placement.position.z);
    CHECK(Near(cad_assembly_instance(&assembly, upper)->placement.position.z, 4.0, 1e-7));

    // And again, to a different number, because following once could be
    // luck.
    cad_feature_tree_get_mutable(&lower_tree, lower_tree.features.items[lower_tree.features.len - 1].id)->distance =
        2.5;
    CHECK_MESSAGE(cad_assembly_rebuild_parts(&assembly, &lost, &error), error);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    CHECK(Near(cad_assembly_instance(&assembly, upper)->placement.position.z, 2.5, 1e-7));
    CHECK(report.degrees_of_freedom == 0);

    // The flattened stack really is that tall, which is the check that
    // the part was rebuilt and not merely re-measured.
    CadModel flat;
    cad_model_init(&flat);
    CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
    CHECK_MESSAGE(Flatten(&assembly, &flat, &bodies, &error), error);
    CHECK(Near(SolidVolume(&flat, bodies.items[0]), 10.0 * 6.0 * 2.5, 1e-9));
    CHECK(Near(BodyExtent(&flat, bodies.items[1]).z.hi, 3.5, 1e-7));
    printf("  and the rebuilt stack is %.1f tall, of which %.1f is the lower plate\n",
           BodyExtent(&flat, bodies.items[1]).z.hi, 2.5);

    // AND THE OTHER HALF OF THE CLAIM. A mate written against a
    // coordinate rather than against a face does *not* follow, and the
    // failure is exactly the kind that would otherwise go unnoticed: the
    // assembly still solves, just to the wrong answer. Here it is made
    // to show itself by putting the two in contradiction, which is the
    // only way a solver can tell you that one of them is stale.
    CadMate stale;
    cad_mate_init(&stale);
    stale.kind = CAD_MATE_POINT_ON_POINT;
    str_set(&stale.name, SV_LIT("written against a coordinate"));
    OnPoint(&stale.a, lower, cad_v3(0.0, 0.0, 1.0));  // the old thickness
    OnPoint(&stale.b, upper, cad_v3(0.0, 0.0, 0.0));
    const int stale_id = AddMate(&assembly, &stale);
    CHECK(!Solve(&assembly, &report));
    printf("  a mate written against z = 1 instead of against the face: %s\n", str_cstr(&report.error));
    CHECK(IntsContain(&report.unsatisfied, stale_id));
    CHECK(cad_assembly_remove_mate(&assembly, stale_id));

    // A reference that really is gone is reported as lost, not as
    // unsatisfied -- a different problem with a different fix. Pointing a
    // mate at a face of a model that no longer has anything like it does
    // that.
    // Worth noting what does *not* make a reference lost: Part B.4 scores
    // on several signals at once, and mislabelling one of them is not
    // enough -- a name with the wrong role and the wrong surface kind
    // still resolves, because the sample point, the direction and the
    // neighbourhood all still agree. That is the design working, and it
    // is why this uses a reference to something genuinely not there: a
    // cylindrical face, named on a cylinder, looked for on a flat plate.
    CadEntityId tube_body = CAD_NO_ENTITY;
    CadModel tube;
    CylinderPart(&tube, 2.0, 5.0, &tube_body);
    const CadEntityId curved = CylindricalFace(&tube, tube_body);
    CHECK(curved != CAD_NO_ENTITY);
    CadMate orphan;
    cad_mate_init(&orphan);
    orphan.kind = CAD_MATE_COINCIDENT;
    CHECK_MESSAGE(cad_capture_mate_end(&tube, curved, false, lower, -1, SV_LIT(""), &orphan.a, &error), error);
    OnPoint(&orphan.b, upper, cad_v3(0.0, 0.0, 0.0));
    const int orphan_id = AddMate(&assembly, &orphan);
    CadInts orphan_lost = {NULL, 0, 0};
    CHECK_MESSAGE(cad_assembly_resolve_named_mates(&assembly, &orphan_lost, &error), error);
    CHECK(orphan_lost.len == 1 && orphan_lost.items[0] == orphan_id);
    printf("  and a reference that is genuinely gone is reported lost, not unsatisfied\n");

    array_free(&orphan_lost);
    cad_model_free(&tube);
    array_free(&bodies);
    cad_model_free(&flat);
    array_free(&lost);
    cad_assembly_report_free(&report);
    str_free(&error);
    cad_model_free(&upper_model);
    cad_model_free(&lower_model);
    cad_assembly_free(&assembly);
    cad_feature_tree_free(&upper_tree);
    cad_feature_tree_free(&lower_tree);
}

// --- A whole assembly ----------------------------------------------------

static void TestThreePartAssembly(void) {
    // A base, a bracket standing on it at a right angle, and a pin
    // through both. Three parts, four mates, nothing left loose.
    CadEntityId base_body = CAD_NO_ENTITY;
    CadModel base;
    BoxPart(&base, cad_v3(0.0, 0.0, 0.0), cad_v3(12.0, 8.0, 1.0), &base_body);
    CadEntityId bracket_body = CAD_NO_ENTITY;
    CadModel bracket;
    BoxPart(&bracket, cad_v3(0.0, 0.0, 0.0), cad_v3(6.0, 1.0, 5.0), &bracket_body);
    CadEntityId pin_body = CAD_NO_ENTITY;
    CadModel pin;
    CylinderPart(&pin, 0.4, 3.0, &pin_body);

    Str error = STR_INIT;
    CadDatum base_top;
    cad_datum_init(&base_top);
    CHECK_MESSAGE(cad_datum_from_face(&base, FaceFacing(&base, base_body, cad_v3(0, 0, 1)), &base_top, &error),
                  error);
    CadDatum bracket_bottom;
    cad_datum_init(&bracket_bottom);
    CHECK_MESSAGE(cad_datum_from_face(&bracket, FaceFacing(&bracket, bracket_body, cad_v3(0, 0, -1)),
                                      &bracket_bottom, &error),
                  error);
    CadDatum bracket_back;
    cad_datum_init(&bracket_back);
    CHECK_MESSAGE(cad_datum_from_face(&bracket, FaceFacing(&bracket, bracket_body, cad_v3(0, -1, 0)), &bracket_back,
                                      &error),
                  error);
    CadDatum base_back;
    cad_datum_init(&base_back);
    CHECK_MESSAGE(cad_datum_from_face(&base, FaceFacing(&base, base_body, cad_v3(0, -1, 0)), &base_back, &error),
                  error);

    CadAssembly assembly;
    cad_assembly_init(&assembly);
    const int base_part = cad_assembly_add_part(&assembly, &base, base_body, SV_LIT("base"));
    const int bracket_part = cad_assembly_add_part(&assembly, &bracket, bracket_body, SV_LIT("bracket"));
    const int pin_part = cad_assembly_add_part(&assembly, &pin, pin_body, SV_LIT("pin"));
    const int the_base = AddInstance(&assembly, base_part, "base", Identity(), true);
    CadPlacement bracket_guess = CAD_PLACEMENT_INIT;
    bracket_guess.position = cad_v3(-2.0, 5.0, 9.0);
    bracket_guess.rotation = cad_quat_from_axis_angle(cad_v3(0.3, 1.0, -0.2), 1.3);
    const int the_bracket = AddInstance(&assembly, bracket_part, "bracket", bracket_guess, false);

    // The bracket stands on the base, its back flush with the base's back,
    // and its left edge 3 along.
    CadMate standing;
    cad_mate_init(&standing);
    standing.kind = CAD_MATE_COINCIDENT;
    str_set(&standing.name, SV_LIT("bracket on base"));
    On(&standing.a, the_base, &base_top);
    On(&standing.b, the_bracket, &bracket_bottom);
    AddMate(&assembly, &standing);

    CadMate flush_back;
    cad_mate_init(&flush_back);
    flush_back.kind = CAD_MATE_COINCIDENT;
    str_set(&flush_back.name, SV_LIT("backs flush"));
    flush_back.flip = true;  // both face the same way, not towards each other
    On(&flush_back.a, the_base, &base_back);
    On(&flush_back.b, the_bracket, &bracket_back);
    AddMate(&assembly, &flush_back);

    CadMate along;
    cad_mate_init(&along);
    along.kind = CAD_MATE_OFFSET;
    str_set(&along.name, SV_LIT("3 along"));
    CadDatum base_left;
    cad_datum_init(&base_left);
    CHECK_MESSAGE(cad_datum_from_face(&base, FaceFacing(&base, base_body, cad_v3(-1, 0, 0)), &base_left, &error),
                  error);
    CadDatum bracket_left;
    cad_datum_init(&bracket_left);
    CHECK_MESSAGE(cad_datum_from_face(&bracket, FaceFacing(&bracket, bracket_body, cad_v3(-1, 0, 0)), &bracket_left,
                                      &error),
                  error);
    along.flip = true;
    On(&along.a, the_base, &base_left);
    On(&along.b, the_bracket, &bracket_left);
    along.value = -3.0;  // measured along the base's outward -x normal
    AddMate(&assembly, &along);

    CadAssemblyReport report;
    cad_assembly_report_init(&report);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    // Nothing is loose yet -- the pin is not in the assembly until its
    // own mates go in below, and an instance with no mates is six
    // degrees of freedom whatever else is pinned down.
    CHECK(report.degrees_of_freedom == 0);
    const CadPlacement placed = cad_assembly_instance(&assembly, the_bracket)->placement;
    CHECK(NearVec(placed.position, cad_v3(3.0, 0.0, 1.0), 1e-7));
    CHECK(NearVec(cad_quat_rotate(placed.rotation, cad_v3(1, 0, 0)), cad_v3(1, 0, 0), 1e-7));
    printf("bracket on base: placed at (%.6f, %.6f, %.6f), 0 degrees of freedom\n", placed.position.x,
           placed.position.y, placed.position.z);

    // The pin goes through a hole in the bracket, sitting on the base.
    CadPlacement pin_guess = CAD_PLACEMENT_INIT;
    pin_guess.position = cad_v3(9.0, 9.0, 9.0);
    const int the_pin = AddInstance(&assembly, pin_part, "pin", pin_guess, false);
    CadMate pin_axis;
    cad_mate_init(&pin_axis);
    pin_axis.kind = CAD_MATE_CONCENTRIC;
    OnAxis(&pin_axis.a, the_bracket, cad_v3(3.0, 0.5, 3.0), cad_v3(0, 1, 0));
    OnAxis(&pin_axis.b, the_pin, cad_v3(0.0, 0.0, 0.0), cad_v3(0, 0, 1));
    AddMate(&assembly, &pin_axis);
    CadMate pin_depth;
    cad_mate_init(&pin_depth);
    pin_depth.kind = CAD_MATE_POINT_ON_POINT;
    OnPoint(&pin_depth.a, the_bracket, cad_v3(3.0, -1.0, 3.0));
    OnPoint(&pin_depth.b, the_pin, cad_v3(0.0, 0.0, 0.0));
    AddMate(&assembly, &pin_depth);
    CHECK_MESSAGE(Solve(&assembly, &report), report.error);
    // The pin's own spin about its axis is still free; everything else
    // is pinned.
    printf("  with the pin: %d degrees of freedom left (its own spin)\n", report.degrees_of_freedom);
    CHECK(report.degrees_of_freedom == 1);
    const CadVec3 pin_base =
        cad_placement_apply(&cad_assembly_instance(&assembly, the_pin)->placement, cad_v3(0, 0, 0));
    CHECK(NearVec(pin_base, cad_v3(6.0, -1.0, 4.0), 1e-7));

    CadModel flat;
    cad_model_init(&flat);
    CadEntityIds bodies = CAD_ENTITY_IDS_INIT;
    CHECK_MESSAGE(Flatten(&assembly, &flat, &bodies, &error), error);
    CHECK(bodies.len == 3);
    double total = 0.0;
    for (size_t i = 0; i < bodies.len; ++i) {
        const double v = SolidVolume(&flat, bodies.items[i]);
        CHECK(v > 0.0);
        total += v;
    }
    const double expected = 12.0 * 8.0 * 1.0 + 6.0 * 1.0 * 5.0 + CAD_PI * 0.16 * 3.0;
    printf("  flattened: %.4f against %.4f (the pin is tessellated, so it reads a little under)\n", total, expected);
    CHECK(total < expected);
    CHECK(total > expected - 0.05);

    array_free(&bodies);
    cad_model_free(&flat);
    cad_assembly_report_free(&report);
    cad_datum_free(&bracket_left);
    cad_datum_free(&base_left);
    cad_assembly_free(&assembly);
    cad_datum_free(&base_back);
    cad_datum_free(&bracket_back);
    cad_datum_free(&bracket_bottom);
    cad_datum_free(&base_top);
    str_free(&error);
    cad_model_free(&pin);
    cad_model_free(&bracket);
    cad_model_free(&base);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestQuaternion();
    TestDatums();
    TestDegreesOfFreedom();
    TestOffsetAndDistance();
    TestAngleAndParallel();
    TestConcentricEitherWayRound();
    TestOverAndUnderConstrained();
    TestThreePartAssembly();
    TestSubAssembly();
    TestMatesSurviveARebuild();
    printf("cad_assembly_test passed (%d checks)\n", g_checks);
    return 0;
}
