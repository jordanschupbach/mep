// Windowless coverage for cad_boolean.h (plans/CAD_FEM_PLAN.md Part C.4,
// and the algebraic fuzzing of Part C.5).
//
// A boolean result is checked three ways, and all three matter:
//
//   VALID    Every result goes through Part B.3's validator. That is the
//            check that catches a shell left open along an edge, two
//            faces disagreeing about which side the material is on, or a
//            loop that does not close -- none of which show up in a
//            volume, because an open shell still has one.
//   CLOSED   The tessellation must be watertight, welded by position.
//            Validity is topological and says the faces are sewn to each
//            other; this says they actually meet in space.
//   VOLUME   Against the closed form where there is one, and against the
//            algebraic identities where there is not.
//
// The identity V(A or B) + V(A and B) == V(A) + V(B) is the strongest
// test here, because it holds *exactly* under tessellation: both sides
// facet the same curved surfaces the same way, so the faceting error
// cancels rather than being something to allow a tolerance for. A
// boolean that drops or duplicates a face piece breaks it immediately,
// which is how three missing pieces of a box/box union were found.

#include "cad_boolean.h"

#include "base/mt19937.h"
#include "base/str.h"
#include "cad_math.h"
#include "cad_pcurve.h"
#include "cad_tessellate.h"
#include "cad_topology.h"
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

// std::max's own rule: the first unless the first is less than the second.
static double Max(double a, double b) { return a < b ? b : a; }
static double Min(double a, double b) { return b < a ? b : a; }

// The corners of a boolean result are computed, not given: they come out
// of a surface-surface intersection and land within its tolerance of the
// exact point, not on it. A unit cube cut out of two boxes therefore has
// a volume of 1.000000002, and asserting 1.0 to the last bit would be
// asserting something untrue about the algorithm rather than something
// demanding about the implementation. A relative error of 1e-6 is still
// four orders tighter than any wrong answer seen while building this.
static const double kVolumeTolerance = 1e-6;

// Relative to the volume being checked, since the error is relative: the
// corners move by a tolerance, and how much volume that is depends on how
// big the solid is.
static bool NearVolume(double actual, double expected) {
    return fabs(actual - expected) <= kVolumeTolerance * Max(1.0, fabs(expected));
}

static bool HasText(const Str *s, const char *needle) {
    return sv_find(str_view(s), sv_from_cstr(needle), 0) != SV_NPOS;
}

// Runs one operation and reports everything worth asserting about the
// result in one struct, so each test reads as a list of expectations
// rather than a repeated twelve-line preamble. (Owns `error`:
// OutcomeFree.)
typedef struct Outcome {
    bool ok;
    Str error;
    bool valid;
    bool closed;
    double volume;
    int faces;
    int pieces_kept;
} Outcome;

static void OutcomeFree(Outcome *outcome) { str_free(&outcome->error); }

static Outcome Run(const CadModel *a, CadEntityId a_body, const CadModel *b, CadEntityId b_body, CadBooleanOp op) {
    Outcome outcome = {false, STR_INIT, false, false, 0.0, 0, 0};
    CadModel out;
    cad_model_init(&out);
    CadBooleanReport report;
    cad_boolean_report_init(&report);
    const CadBooleanOptions options = CAD_BOOLEAN_OPTIONS_INIT;
    outcome.ok = cad_boolean_operation(a, a_body, b, b_body, op, &out, &report, &options);
    outcome.error = str_from(str_view(&report.error));
    outcome.pieces_kept = report.pieces_kept;
    if (!outcome.ok) {
        cad_boolean_report_free(&report);
        cad_model_free(&out);
        return outcome;
    }

    CadValidationReport validation;
    cad_validation_report_init(&validation);
    const CadValidationOptions validation_options = cad_validation_options_default();
    outcome.valid = cad_validate_body(&out, report.body, &validation, &validation_options);
    cad_validation_report_free(&validation);

    const CadBody *body = cad_model_body(&out, report.body);
    if (body != NULL) {
        for (size_t i = 0; i < body->shells.len; ++i) {
            const CadShell *shell = cad_model_shell(&out, body->shells.items[i]);
            if (shell != NULL) outcome.faces += (int)shell->faces.len;
        }
    }

    CadTessellationMesh mesh;
    cad_tessellation_mesh_init(&mesh);
    const CadTessellationOptions tessellation = CAD_TESSELLATION_OPTIONS_INIT;
    Str error = STR_INIT;
    if (cad_tessellate_body(&out, report.body, &tessellation, &mesh, &error)) {
        outcome.closed = cad_tessellation_mesh_is_closed(&mesh);
        outcome.volume = cad_tessellation_mesh_signed_volume(&mesh);
    }
    str_free(&error);
    cad_tessellation_mesh_free(&mesh);
    cad_boolean_report_free(&report);
    cad_model_free(&out);
    return outcome;
}

static bool BuildPCurves(CadModel *model) {
    const CadPCurveOptions options = CAD_PCURVE_OPTIONS_INIT;
    Str error = STR_INIT;
    const bool ok = cad_build_all_pcurves(model, &options, &error);
    str_free(&error);
    return ok;
}

// Two axis-aligned boxes, p-curves built, ready to hand to Run.
// (BoxPairFree.)
typedef struct BoxPair {
    CadModel a;
    CadModel b;
    CadEntityId a_body;
    CadEntityId b_body;
} BoxPair;

static void BoxPairFree(BoxPair *pair) {
    cad_model_free(&pair->a);
    cad_model_free(&pair->b);
}

static void MakeBoxPair(CadVec3 a_min, CadVec3 a_size, CadVec3 b_min, CadVec3 b_size, BoxPair *pair) {
    cad_model_init(&pair->a);
    cad_model_init(&pair->b);
    pair->a_body = CAD_NO_ENTITY;
    pair->b_body = CAD_NO_ENTITY;
    cad_make_box(a_min, a_size, &pair->a, &pair->a_body);
    cad_make_box(b_min, b_size, &pair->b, &pair->b_body);
    Check(BuildPCurves(&pair->a), "BuildAllPCurves(a)", __LINE__);
    Check(BuildPCurves(&pair->b), "BuildAllPCurves(b)", __LINE__);
}

// --- The canonical overlapping pair ------------------------------------
//
// A = [0,2]^3 and B = [1,3]^3 overlap in the unit cube [1,2]^3. Every
// face of the overlap region is worth naming: each of the three faces of
// A that B reaches is cut into an L-shaped piece outside B and a unit
// square inside it, and symmetrically for B. That makes the piece counts
// predictable, and asserting them catches a miscut that the volume alone
// would not -- a face split into the wrong two pieces of the right total
// area still integrates correctly.

static void TestOverlappingBoxes(void) {
    printf("overlapping boxes\n");
    BoxPair pair;
    MakeBoxPair(cad_v3(0, 0, 0), cad_v3(2, 2, 2), cad_v3(1, 1, 1), cad_v3(2, 2, 2), &pair);

    Outcome united = Run(&pair.a, pair.a_body, &pair.b, pair.b_body, CAD_BOOLEAN_UNION);
    CHECK(united.ok);
    CHECK(united.valid);
    CHECK(united.closed);
    // Three uncut faces plus three L-shaped pieces, from each solid.
    CHECK(united.pieces_kept == 12);
    CHECK(united.faces == 12);
    CHECK(NearVolume(united.volume, 15.0));

    Outcome met = Run(&pair.a, pair.a_body, &pair.b, pair.b_body, CAD_BOOLEAN_INTERSECTION);
    CHECK(met.ok);
    CHECK(met.valid);
    CHECK(met.closed);
    // The unit cube: three faces from each solid, no uncut face at all.
    CHECK(met.pieces_kept == 6);
    CHECK(met.faces == 6);
    CHECK(NearVolume(met.volume, 1.0));

    Outcome cut = Run(&pair.a, pair.a_body, &pair.b, pair.b_body, CAD_BOOLEAN_DIFFERENCE);
    CHECK(cut.ok);
    CHECK(cut.valid);
    CHECK(cut.closed);
    // A's six pieces, plus the three faces of B that now bound the notch.
    CHECK(cut.pieces_kept == 9);
    CHECK(cut.faces == 9);
    CHECK(NearVolume(cut.volume, 7.0));

    // The identities, on the numbers just computed.
    CHECK(NearVolume(united.volume + met.volume, 8.0 + 8.0));
    CHECK(NearVolume(cut.volume + met.volume, 8.0));

    printf("  union %.6f, intersection %.6f, difference %.6f\n", united.volume, met.volume, cut.volume);
    OutcomeFree(&united);
    OutcomeFree(&met);
    OutcomeFree(&cut);
    BoxPairFree(&pair);
}

// --- Containment and disjointness --------------------------------------
//
// Neither cuts the other, so none of the imprint runs at all. These are
// the shortcuts, and they are the cases most likely to be quietly wrong,
// because "no intersection curves" reads like "nothing to do".

static void TestContainment(void) {
    printf("containment\n");
    BoxPair nested;
    MakeBoxPair(cad_v3(0, 0, 0), cad_v3(4, 4, 4), cad_v3(1, 1, 1), cad_v3(2, 2, 2), &nested);

    Outcome united = Run(&nested.a, nested.a_body, &nested.b, nested.b_body, CAD_BOOLEAN_UNION);
    CHECK(united.ok);
    CHECK(united.valid);
    CHECK(united.closed);
    CHECK(united.faces == 6);
    CHECK(NearVolume(united.volume, 64.0));

    Outcome met = Run(&nested.a, nested.a_body, &nested.b, nested.b_body, CAD_BOOLEAN_INTERSECTION);
    CHECK(met.ok);
    CHECK(met.valid);
    CHECK(met.closed);
    CHECK(met.faces == 6);
    CHECK(NearVolume(met.volume, 8.0));

    // The cavity: two shells, twelve faces, and a signed volume that is
    // the outer box less the void. The inner shell's faces have to point
    // into the material for that subtraction to happen at all -- a void
    // shell copied without flipping gives 64 + 8, not 64 - 8.
    Outcome cut = Run(&nested.a, nested.a_body, &nested.b, nested.b_body, CAD_BOOLEAN_DIFFERENCE);
    CHECK(cut.ok);
    CHECK(cut.valid);
    CHECK(cut.closed);
    CHECK(cut.faces == 12);
    CHECK(NearVolume(cut.volume, 56.0));

    // The other way round: A inside B leaves nothing behind.
    Outcome empty = Run(&nested.b, nested.b_body, &nested.a, nested.a_body, CAD_BOOLEAN_DIFFERENCE);
    CHECK(!empty.ok);
    CHECK(HasText(&empty.error, "empty result"));

    printf("  union %.6f, intersection %.6f, cavity %.6f\n", united.volume, met.volume, cut.volume);
    OutcomeFree(&united);
    OutcomeFree(&met);
    OutcomeFree(&cut);
    OutcomeFree(&empty);
    BoxPairFree(&nested);
}

static void TestDisjoint(void) {
    printf("disjoint\n");
    BoxPair apart;
    MakeBoxPair(cad_v3(0, 0, 0), cad_v3(1, 1, 1), cad_v3(5, 5, 5), cad_v3(1, 1, 1), &apart);

    // A - B is A: removing something that never met it changes nothing.
    Outcome cut = Run(&apart.a, apart.a_body, &apart.b, apart.b_body, CAD_BOOLEAN_DIFFERENCE);
    CHECK(cut.ok);
    CHECK(cut.valid);
    CHECK(cut.closed);
    CHECK(NearVolume(cut.volume, 1.0));
    OutcomeFree(&cut);

    // The other two would need a body with two unconnected outer shells,
    // or no body at all. Both are refused, and the refusal says which.
    const CadBooleanOp ops[] = {CAD_BOOLEAN_UNION, CAD_BOOLEAN_INTERSECTION};
    for (size_t i = 0; i < 2; ++i) {
        Outcome refused = Run(&apart.a, apart.a_body, &apart.b, apart.b_body, ops[i]);
        CHECK(!refused.ok);
        CHECK(HasText(&refused.error, "disjoint"));
        OutcomeFree(&refused);
    }
    BoxPairFree(&apart);
}

// --- A curved face with a seam -----------------------------------------
//
// A cylinder through a box exercises everything the planar cases do not:
// an intersection circle lying wholly inside a face with nothing to
// cross, a lateral face whose parameter space is periodic, and the same
// circle described as one closed curve on the plane and as two arcs on
// the cylinder. The volumes cannot be checked against the closed form to
// more than the faceting error -- but the two halves must still add back
// to the box exactly, because they facet the cylinder identically.

static void TestCylinderThroughBox(void) {
    printf("cylinder through box\n");
    CadModel box;
    CadModel cylinder;
    cad_model_init(&box);
    cad_model_init(&cylinder);
    CadEntityId box_body = CAD_NO_ENTITY;
    CadEntityId cylinder_body = CAD_NO_ENTITY;
    cad_make_box(cad_v3(-1, -1, -1), cad_v3(2, 2, 2), &box, &box_body);
    cad_make_cylinder(cad_v3(0, 0, -2), cad_v3(0, 0, 1), 0.5, 4.0, &cylinder, &cylinder_body);
    CHECK(BuildPCurves(&box));
    CHECK(BuildPCurves(&cylinder));

    Outcome drilled = Run(&box, box_body, &cylinder, cylinder_body, CAD_BOOLEAN_DIFFERENCE);
    CHECK(drilled.ok);
    CHECK(drilled.valid);
    CHECK(drilled.closed);
    // Six box faces -- two of them now carrying a circular hole -- plus
    // the piece of the cylinder's lateral face inside the box.
    CHECK(drilled.faces == 7);

    Outcome plug = Run(&box, box_body, &cylinder, cylinder_body, CAD_BOOLEAN_INTERSECTION);
    CHECK(plug.ok);
    CHECK(plug.valid);
    CHECK(plug.closed);
    // The plug: two discs and the lateral wall.
    CHECK(plug.faces == 3);

    // Exact, despite both being faceted approximations of a curved solid.
    CHECK(NearVolume(drilled.volume + plug.volume, 8.0));
    // And each within the faceting error of the closed form.
    const double exact_plug = CAD_PI * 0.25 * 2.0;
    CHECK(Near(plug.volume, exact_plug, 0.05));
    CHECK(Near(drilled.volume, 8.0 - exact_plug, 0.05));

    printf("  drilled %.6f + plug %.6f = %.9f (box is 8)\n", drilled.volume, plug.volume,
           drilled.volume + plug.volume);
    OutcomeFree(&drilled);
    OutcomeFree(&plug);
    cad_model_free(&box);
    cad_model_free(&cylinder);
}

// --- The refusals ------------------------------------------------------
//
// Each of these is a case the implementation knows it cannot do. What is
// tested is that it says so, rather than returning something plausible:
// an unchecked boolean that quietly drops a face is far worse than one
// that refuses, because the damage surfaces much later.

static void TestRefusals(void) {
    printf("refusals\n");

    // A parameterization pole.
    {
        CadModel box;
        CadModel sphere;
        cad_model_init(&box);
        cad_model_init(&sphere);
        CadEntityId box_body = CAD_NO_ENTITY;
        CadEntityId sphere_body = CAD_NO_ENTITY;
        cad_make_box(cad_v3(0, 0, 0), cad_v3(2, 2, 2), &box, &box_body);
        cad_make_sphere(cad_v3(1, 1, 2), 0.5, &sphere, &sphere_body);
        CHECK(BuildPCurves(&box));
        CHECK(BuildPCurves(&sphere));
        Outcome refused = Run(&box, box_body, &sphere, sphere_body, CAD_BOOLEAN_UNION);
        CHECK(!refused.ok);
        CHECK(HasText(&refused.error, "pole"));
        OutcomeFree(&refused);
        cad_model_free(&box);
        cad_model_free(&sphere);
    }

    // Coincident faces: two boxes sharing the plane x = 2 exactly.
    {
        BoxPair touching;
        MakeBoxPair(cad_v3(0, 0, 0), cad_v3(2, 2, 2), cad_v3(2, 0, 0), cad_v3(2, 2, 2), &touching);
        Outcome refused = Run(&touching.a, touching.a_body, &touching.b, touching.b_body, CAD_BOOLEAN_UNION);
        CHECK(!refused.ok);
        CHECK(refused.error.len != 0);
        OutcomeFree(&refused);
        BoxPairFree(&touching);
    }
}

// --- Algebraic fuzzing (Part C.5) --------------------------------------
//
// Random overlapping boxes, each triple checked against
// V(A or B) + V(A and B) == V(A) + V(B) and V(A - B) + V(A and B) ==
// V(A). The boxes are generated on a coarse grid deliberately: shared
// coordinates are where the arrangement's decisions become ties, and a
// generator using continuous random values almost never produces one.
// Pairs whose faces land coincident are skipped rather than counted as
// failures, since that case is refused by design.

// One draw from each of the old test's distributions (size 2..5, inset
// 0..3, overhang 1..3, shift -3..3), as doubles.
static double Size(Mt19937 *rng) { return (double)mt19937_uniform_int(rng, 2, 5); }
static double Inset(Mt19937 *rng) { return (double)mt19937_uniform_int(rng, 0, 3); }
static double Overhang(Mt19937 *rng) { return (double)mt19937_uniform_int(rng, 1, 3); }
static double Shift(Mt19937 *rng) { return (double)mt19937_uniform_int(rng, -3, 3); }

static void TestFuzz(void) {
    printf("fuzz\n");
    Mt19937 rng;
    mt19937_seed(&rng, 20260923u);

    int tested = 0;
    int refused = 0;
    double worst_union = 0.0;
    double worst_difference = 0.0;
    for (int trial = 0; trial < 40; ++trial) {
        // A corner overlap, constructed rather than hoped for. B starts
        // strictly inside A on every axis and ends strictly outside it on
        // every axis, so the two genuinely interpenetrate: neither
        // contains the other and they are not disjoint. Generating both
        // boxes freely almost never produces that -- the first attempt
        // here refused 58 of 60 pairs as disjoint or nested, which tests
        // the shortcuts rather than the boolean.
        //
        // The half-integer offsets are the point of the grid: they keep
        // B's faces off A's, since coincident faces are refused by
        // design, while leaving every other coordinate an exact small
        // number so that ties in the arrangement are common rather than
        // vanishingly unlikely.
        //
        // Each vector's components are drawn x, y, z in order.
        const double ax = Shift(&rng);
        const double ay = Shift(&rng);
        const double az = Shift(&rng);
        const CadVec3 a_min = cad_v3(ax, ay, az);
        const double sx = Size(&rng);
        const double sy = Size(&rng);
        const double sz = Size(&rng);
        const CadVec3 a_size = cad_v3(sx, sy, sz);
        const double ox = Min(Inset(&rng) + 0.5, a_size.x - 0.5);
        const double oy = Min(Inset(&rng) + 0.5, a_size.y - 0.5);
        const double oz = Min(Inset(&rng) + 0.5, a_size.z - 0.5);
        const CadVec3 offset = cad_v3(ox, oy, oz);
        const CadVec3 b_min = cad_v3_add(a_min, offset);
        const double bx = a_size.x - offset.x + Overhang(&rng);
        const double by = a_size.y - offset.y + Overhang(&rng);
        const double bz = a_size.z - offset.z + Overhang(&rng);
        const CadVec3 b_size = cad_v3(bx, by, bz);

        BoxPair pair;
        MakeBoxPair(a_min, a_size, b_min, b_size, &pair);
        Outcome united = Run(&pair.a, pair.a_body, &pair.b, pair.b_body, CAD_BOOLEAN_UNION);
        Outcome met = Run(&pair.a, pair.a_body, &pair.b, pair.b_body, CAD_BOOLEAN_INTERSECTION);
        Outcome cut = Run(&pair.a, pair.a_body, &pair.b, pair.b_body, CAD_BOOLEAN_DIFFERENCE);
        BoxPairFree(&pair);
        const bool all_ok = united.ok && met.ok && cut.ok;
        if (!all_ok) {
            ++refused;
        } else {
            CHECK(united.valid);
            CHECK(met.valid);
            CHECK(cut.valid);
            CHECK(united.closed);
            CHECK(met.closed);
            CHECK(cut.closed);

            const double volume_a = a_size.x * a_size.y * a_size.z;
            const double volume_b = b_size.x * b_size.y * b_size.z;
            // A corner overlap always cuts each solid into the same pieces:
            // three faces untouched, three split in two. That the counts are
            // predictable at all is worth asserting -- it is what a dropped
            // or duplicated piece breaks first.
            CHECK(united.faces == 12);
            CHECK(met.faces == 6);
            CHECK(cut.faces == 9);

            worst_union = Max(worst_union, fabs(united.volume + met.volume - volume_a - volume_b));
            worst_difference = Max(worst_difference, fabs(cut.volume + met.volume - volume_a));
            CHECK(NearVolume(united.volume + met.volume, volume_a + volume_b));
            CHECK(NearVolume(cut.volume + met.volume, volume_a));
            // The overlap is the box of the two ranges' intersection, which
            // is known in closed form here and pins the absolute answer
            // rather than only the sums.
            const double overlap = (a_size.x - offset.x) * (a_size.y - offset.y) * (a_size.z - offset.z);
            CHECK(NearVolume(met.volume, overlap));
            CHECK(NearVolume(united.volume, volume_a + volume_b - overlap));
            CHECK(NearVolume(cut.volume, volume_a - overlap));
            ++tested;
        }
        OutcomeFree(&united);
        OutcomeFree(&met);
        OutcomeFree(&cut);
    }
    printf("  %d random pairs verified, %d refused; worst identity error %.3e / %.3e\n", tested, refused,
           worst_union, worst_difference);
    CHECK(refused == 0);
    CHECK(tested >= 35);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    TestOverlappingBoxes();
    TestContainment();
    TestDisjoint();
    TestCylinderThroughBox();
    TestRefusals();
    TestFuzz();
    printf("cad_boolean_test passed (%d checks)\n", g_checks);
    return 0;
}
