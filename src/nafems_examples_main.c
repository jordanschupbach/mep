// Builds the geometry for the NAFEMS example set: one `.mepcad` feature
// tree per benchmark, written into examples/nafems and opened by the
// editor's CAD pane or by `part.import` on the headless surface.
//
// WHY A GENERATOR AND NOT NINE CHECKED-IN FILES. A `.mepcad` document is
// JSON holding a feature tree, and a feature tree hand-written as JSON is
// a thing nobody can read and nobody dares change: every sketch entity
// refers to its points by id, every constraint refers to entities by id,
// and the whole benchmark is one mistyped integer away from being a
// different part. Here the geometry is the benchmark's own numbers,
// written once, and the ids are the sketch's business.
//
// The files are still checked in -- an example you have to build before
// you can open it is not an example -- and this program is what keeps
// them honest. It rebuilds every tree it writes and reports the volume
// against the closed form, so a geometry that has quietly stopped being
// the benchmark's geometry says so here rather than in a frequency six
// steps later.
//
// EVERY QUARTER MODEL IS MADE THE SAME WAY: the full section, then an
// intersect with a big block covering the quadrant. The alternative --
// sketching the quarter directly -- needs elliptical *arcs*, which the
// sketch has no entity for (it has whole ellipses), and approximating
// one with a spline would put a benchmark's boundary a little way off the
// ellipse it is defined by. An intersect is exact.

#include "base/str.h"
#include "cad_doc.h"
#include "cad_feature.h"
#include "cad_sketch.h"

#include <math.h>
#include <stdio.h>

static const double kPi = 3.14159265358979323846;
static const double kTwoPi = 2.0 * 3.14159265358979323846;

static int failures = 0;

static CadVec2 v2(double x, double y) {
    CadVec2 v = {x, y};
    return v;
}

static void rectangle(CadSketch *sketch, CadVec2 low, CadVec2 high) {
    const CadSketchId a = cad_sketch_add_point(sketch, v2(low.x, low.y), false);
    const CadSketchId b = cad_sketch_add_point(sketch, v2(high.x, low.y), false);
    const CadSketchId c = cad_sketch_add_point(sketch, v2(high.x, high.y), false);
    const CadSketchId d = cad_sketch_add_point(sketch, v2(low.x, high.y), false);
    cad_sketch_add_line_from_points(sketch, a, b, false);
    cad_sketch_add_line_from_points(sketch, b, c, false);
    cad_sketch_add_line_from_points(sketch, c, d, false);
    cad_sketch_add_line_from_points(sketch, d, a, false);
}

static void polygon(CadSketch *sketch, const CadVec2 *corners, size_t count) {
    CadSketchId points[16];
    for (size_t i = 0; i < count; ++i) points[i] = cad_sketch_add_point(sketch, corners[i], false);
    for (size_t i = 0; i < count; ++i) {
        cad_sketch_add_line_from_points(sketch, points[i], points[(i + 1) % count], false);
    }
}

// WHICH PROFILE AN EXTRUDE SHOULD USE, when the sketch is two nested
// closed curves.
//
// A CadFeature's default is -1, "the profile of largest area, which is
// what a single closed outline with holes comes out as". That is true
// right up until the hole is most of the part: extraction offers both the
// annulus and the disc filling its hole, and for FV41's cylinder -- a
// 50 mm wall on a 1 m radius -- the disc is nine times the larger. The
// extrude then quietly produced a solid rod where a tube was asked for,
// and the first sign of it was a volume.
//
// So the profile is chosen by what it *is* rather than by how big it is:
// the one with a hole in it.
static int profile_with_a_hole(const CadSketch *sketch) {
    CadSketchProfiles profiles = {NULL, 0, 0};
    Str error = STR_INIT;
    int found = -1;
    if (cad_sketch_extract_profiles(sketch, &profiles, &error)) {
        for (size_t i = 0; i < profiles.len; ++i) {
            if (profiles.items[i].holes.len != 0) {
                found = (int)i;
                break;
            }
        }
    }
    cad_sketch_profiles_free(&profiles);
    str_free(&error);
    return found;
}

// The quadrant selector: a block covering x >= 0, y >= 0 and the whole
// thickness, intersected with whatever came before.
static void add_quadrant(CadFeatureTree *tree, double reach) {
    CadSketch selector;
    cad_sketch_init(&selector);
    rectangle(&selector, v2(0.0, 0.0), v2(reach, reach));
    const int id = cad_feature_tree_add_sketch(tree, &selector, sv_from_cstr("quadrant"));
    cad_sketch_free(&selector);
    CadFeature cut;
    cad_feature_init(&cut);
    cut.kind = CAD_FEATURE_EXTRUDE;
    str_set(&cut.name, sv_from_cstr("quarter"));
    cut.sketch = id;
    cut.end = CAD_EXTRUDE_SYMMETRIC;
    cut.distance = reach;
    cut.combine = CAD_COMBINE_INTERSECT;
    cad_feature_tree_add_feature(tree, &cut);
    cad_feature_free(&cut);
}

// Takes the tree (frees it).
static bool write_example(const char *directory, const char *name, const char *title, const char *notes,
                          CadFeatureTree *tree, double expected_volume) {
    CadDoc document;
    cad_doc_init(&document);
    cad_feature_tree_free(&document.tree);
    document.tree = *tree;
    tree = &document.tree;
    Str error = STR_INIT;
    Str path = STR_INIT;
    Str text = STR_INIT;
    bool ok = false;
    if (!cad_feature_tree_rebuild(tree, &error)) {
        printf("  %-8s REBUILD FAILED: %s\n", name, str_cstr(&error));
        ++failures;
        goto done;
    }
    const double volume = cad_feature_tree_volume(tree);
    const double slip = expected_volume > 0.0 ? fabs(volume - expected_volume) / expected_volume : 0.0;
    str_set(&document.title, sv_from_cstr(title));
    str_set(&document.notes, sv_from_cstr(notes));
    str_appendf(&path, "%s/%s.mepcad", directory, name);
    FILE *file = fopen(str_cstr(&path), "wb");
    if (file == NULL) {
        printf("  %-8s cannot write %s\n", name, str_cstr(&path));
        ++failures;
        goto done;
    }
    cad_doc_write(&document, &text);
    fwrite(text.ptr, 1, text.len, file);
    fclose(file);
    for (size_t i = 0; i < tree->features.len; ++i) {
        const CadFeature *feature = &tree->features.items[i];
        const CadFeatureResult *result = cad_feature_tree_result_of(tree, feature->id);
        if (result == NULL || feature->kind == CAD_FEATURE_SKETCH) continue;
        printf("  %-8s   after '%s': %d bod%s, %.6g m3\n", name, str_cstr(&feature->name),
               (int)result->bodies.len, result->bodies.len == 1 ? "y" : "ies", result->volume);
    }
    printf("  %-8s %2d features, %d bod%s, volume %.6g m3 (%.6g expected, %.3f%% apart)\n", name,
           (int)tree->features.len, (int)tree->bodies.len, tree->bodies.len == 1 ? "y" : "ies", volume,
           expected_volume, slip * 100.0);
    // A percent is generous for a volume and tight for a tessellated one:
    // the ellipses and arcs here are measured by facets, so exact
    // agreement is not on offer and a disagreement of a percent is a
    // geometry that is not the benchmark's.
    if (slip > 0.01) {
        printf("  %-8s VOLUME IS WRONG\n", name);
        ++failures;
    }
    ok = true;
done:
    str_free(&error);
    str_free(&path);
    str_free(&text);
    cad_doc_free(&document);
    return ok;
}

// --- The quarter elliptic annulus, shared by LE1 and LE10 -----------------
static double quarter_elliptic_annulus_area(void) {
    return 0.25 * kPi * (3.25 * 2.75 - 2.00 * 1.00);
}

// The index of the profile whose area is nearest `want`.
static int profile_by_area(const CadSketch *sketch, double want) {
    CadSketchProfiles profiles = {NULL, 0, 0};
    Str error = STR_INIT;
    int best = -1;
    if (cad_sketch_extract_profiles(sketch, &profiles, &error)) {
        double nearest = 0.0;
        for (size_t i = 0; i < profiles.len; ++i) {
            const double apart = fabs(fabs(profiles.items[i].area) - want);
            if (best < 0 || apart < nearest) {
                best = (int)i;
                nearest = apart;
            }
        }
    }
    cad_sketch_profiles_free(&profiles);
    str_free(&error);
    return best;
}

// Each builder fills an initialised tree.
static void elliptic_plate(double thickness, bool symmetric, CadFeatureTree *tree) {
    CadSketch plan;
    cad_sketch_init(&plan);
    // Outer first: cad_sketch_extract_profiles takes the largest-area loop
    // as the outer one and everything inside it as a hole, so the order
    // here is documentation rather than instruction.
    // THE QUARTER IS SKETCHED, NOT CUT OUT, and this is the one place in
    // the set where that distinction cost anything.
    //
    // Every other quarter model here is the full section intersected with
    // a block over the quadrant, which is exact and reads well. For the
    // ellipses it does not work: the boolean comes back with an open
    // shell -- a dozen edges each used by a single coedge -- wherever the
    // cutting plane has to trim an elliptical lateral face. Moving the
    // ellipse's seam out of the way (a half turn, which leaves an ellipse
    // exactly where it was) does not help, so it is the trimming of the
    // face and not the seam. That is a real limitation of the boolean and
    // it is written up in plans/NAFEMS_PLAN.md rather than worked around
    // silently.
    //
    // What works instead is to let the *sketch* do it. Two whole ellipses
    // and two line segments along the axes make an arrangement with three
    // bounded faces -- the hole, the quadrant, and the other three
    // quadrants -- and profile extraction already cuts entities where
    // other curves cross them. The quadrant is picked by its area, which
    // is a number the benchmark itself gives.
    cad_sketch_add_ellipse(&plan, v2(0.0, 0.0), 3.25, 2.75, 0.0, false);
    cad_sketch_add_ellipse(&plan, v2(0.0, 0.0), 2.00, 1.00, 0.0, false);
    cad_sketch_add_line(&plan, v2(2.00, 0.0), v2(3.25, 0.0), false);
    cad_sketch_add_line(&plan, v2(0.0, 1.00), v2(0.0, 2.75), false);
    const int sketch = cad_feature_tree_add_sketch(tree, &plan, sv_from_cstr("ellipses"));
    CadFeature plate;
    cad_feature_init(&plate);
    plate.kind = CAD_FEATURE_EXTRUDE;
    str_set(&plate.name, sv_from_cstr("plate"));
    plate.sketch = sketch;
    plate.profile_index = profile_by_area(&plan, quarter_elliptic_annulus_area());
    plate.end = symmetric ? CAD_EXTRUDE_SYMMETRIC : CAD_EXTRUDE_BLIND;
    plate.distance = thickness;
    cad_feature_tree_add_feature(tree, &plate);
    cad_feature_free(&plate);
    cad_sketch_free(&plan);
}

// --- A quarter tube, shared by LE7 and FV41 -------------------------------
static void tube(double inner, double outer, double length, bool centred, CadFeatureTree *tree) {
    CadSketch section;
    cad_sketch_init(&section);
    cad_sketch_add_circle(&section, v2(0.0, 0.0), outer, false);
    cad_sketch_add_circle(&section, v2(0.0, 0.0), inner, false);
    const int sketch = cad_feature_tree_add_sketch(tree, &section, sv_from_cstr("section"));
    CadFeature extrude;
    cad_feature_init(&extrude);
    extrude.kind = CAD_FEATURE_EXTRUDE;
    str_set(&extrude.name, sv_from_cstr("tube"));
    extrude.sketch = sketch;
    extrude.profile_index = profile_with_a_hole(&section);
    extrude.end = centred ? CAD_EXTRUDE_SYMMETRIC : CAD_EXTRUDE_BLIND;
    extrude.distance = length;
    cad_feature_tree_add_feature(tree, &extrude);
    cad_feature_free(&extrude);
    cad_sketch_free(&section);
    add_quadrant(tree, (outer > length ? outer : length) * 3.0);
}

// --- A quarter hollow sphere, revolved ------------------------------------
static void hollow_sphere(double inner, double outer, CadFeatureTree *tree) {
    // A plane containing the axis: sketch x is world x, sketch y is world
    // z. A revolve's profile has to lie in such a plane, and the axis has
    // to be a construction line drawn in it -- which is what keeps the
    // axis parametric rather than a pair of numbers nobody can find
    // again.
    CadSketch profile;
    cad_sketch_init(&profile);
    profile.plane.origin = (CadVec3){0.0, 0.0, 0.0};
    profile.plane.x_axis = (CadVec3){1.0, 0.0, 0.0};
    profile.plane.y_axis = (CadVec3){0.0, 0.0, 1.0};
    const CadSketchId axis_start = cad_sketch_add_point(&profile, v2(0.0, -outer * 2.0), false);
    const CadSketchId axis_end = cad_sketch_add_point(&profile, v2(0.0, outer * 2.0), false);
    const CadSketchId axis = cad_sketch_add_line_from_points(&profile, axis_start, axis_end, true);
    // Clockwise from the north pole, so the arc goes out through the
    // equator rather than the wrong way round the back.
    cad_sketch_add_arc(&profile, v2(0.0, 0.0), v2(0.0, outer), v2(0.0, -outer), false, false);
    cad_sketch_add_arc(&profile, v2(0.0, 0.0), v2(0.0, inner), v2(0.0, -inner), false, false);
    const CadSketchId top_inner = cad_sketch_add_point(&profile, v2(0.0, inner), false);
    const CadSketchId top_outer = cad_sketch_add_point(&profile, v2(0.0, outer), false);
    const CadSketchId bottom_inner = cad_sketch_add_point(&profile, v2(0.0, -inner), false);
    const CadSketchId bottom_outer = cad_sketch_add_point(&profile, v2(0.0, -outer), false);
    cad_sketch_add_line_from_points(&profile, top_inner, top_outer, false);
    cad_sketch_add_line_from_points(&profile, bottom_inner, bottom_outer, false);
    const int sketch = cad_feature_tree_add_sketch(tree, &profile, sv_from_cstr("profile"));
    CadFeature shell;
    cad_feature_init(&shell);
    shell.kind = CAD_FEATURE_REVOLVE;
    str_set(&shell.name, sv_from_cstr("shell"));
    shell.sketch = sketch;
    shell.axis_entity = axis;
    shell.angle = kTwoPi * 0.25;
    cad_feature_tree_add_feature(tree, &shell);
    cad_feature_free(&shell);
    cad_sketch_free(&profile);
}

static void prism(const CadVec2 *plan, size_t count, double thickness, bool symmetric, CadFeatureTree *tree) {
    CadSketch outline;
    cad_sketch_init(&outline);
    polygon(&outline, plan, count);
    const int sketch = cad_feature_tree_add_sketch(tree, &outline, sv_from_cstr("outline"));
    CadFeature solid;
    cad_feature_init(&solid);
    solid.kind = CAD_FEATURE_EXTRUDE;
    str_set(&solid.name, sv_from_cstr("solid"));
    solid.sketch = sketch;
    solid.end = symmetric ? CAD_EXTRUDE_SYMMETRIC : CAD_EXTRUDE_BLIND;
    solid.distance = thickness;
    cad_feature_tree_add_feature(tree, &solid);
    cad_feature_free(&solid);
    cad_sketch_free(&outline);
}

int main(int argc, char **argv) {
    Str directory = str_from_cstr(argc > 1 ? argv[1] : ".");
    str_append_cstr(&directory, "/examples/nafems");
    const char *dir = str_cstr(&directory);
    printf("writing the NAFEMS example geometry into %s\n", dir);
    CadFeatureTree tree;

    // LE1: the elliptic membrane. Modelled as HALF the thickness, from
    // the mid-plane up, because the mid-plane is where the plane-stress
    // slab is held: a plane-stress state has u_z proportional to z, so it
    // is already zero there, and holding it there removes the rigid
    // motion without restraining anything. Held on the *faces* it would
    // be plane strain, which is a different problem.
    cad_feature_tree_init(&tree);
    elliptic_plate(0.05, false, &tree);
    write_example(dir, "le1", "NAFEMS LE1 -- elliptic membrane (quarter, half thickness)",
                  "Quarter of an elliptic annulus, 0.05 m of a 0.1 m slab. The cut at z = 0 is the"
                  " mid-plane and is where u_z is held. Outer edge carries 10 MPa outward.",
                  &tree, quarter_elliptic_annulus_area() * 0.05);

    // LE10: the same plan, 0.6 m thick, modelled through its full
    // thickness because the load is on the face and the answer is a
    // through-thickness bending stress.
    cad_feature_tree_init(&tree);
    elliptic_plate(0.6, true, &tree);
    write_example(dir, "le10", "NAFEMS LE10 -- thick elliptic plate (quarter)",
                  "Quarter of an elliptic annulus 0.6 m thick, 1 MPa on the upper face. The target is"
                  " sigma_yy at D = (3.25, 0, 0.3).",
                  &tree, quarter_elliptic_annulus_area() * 0.6);

    // LE7: a thick cylinder under internal pressure. The benchmark's own
    // part is a cylinder capped by a hemisphere; this is the cylinder,
    // which is the half that has Lame's closed form at every point.
    cad_feature_tree_init(&tree);
    tube(1.0, 2.0, 1.0, false, &tree);
    write_example(dir, "le7", "NAFEMS LE7 -- thick cylinder (quarter sector)",
                  "Bore 1 m, outside 2 m, 10 MPa internal with the closed-end axial traction applied as"
                  " well, so Lame holds at every node. Half the length is modelled, from the"
                  " mid-length plane at z = 0 to the end at z = 1.",
                  &tree, 0.25 * kPi * (4.0 - 1.0) * 1.0);

    // FV41: a free hollow cylinder. The wall is the thin one of the
    // sweep, where the ring formula corrected for axial Poisson inertia
    // is within 0.03%.
    cad_feature_tree_init(&tree);
    tube(0.95, 1.05, 1.0, true, &tree);
    write_example(dir, "fv41", "NAFEMS FV41 -- free hollow cylinder (quarter sector)",
                  "Mid-surface radius 1 m, wall 0.10 m, length 1 m, free at both ends. The breathing"
                  " mode is the one that is radial and uniform along the axis.",
                  &tree, 0.25 * kPi * (1.05 * 1.05 - 0.95 * 0.95) * 1.0);

    // FV42 IS NOT HERE, and the reason is worth stating rather than
    // leaving as a gap in the numbering.
    //
    // A hollow sphere is a revolve, and its profile -- the region between
    // two circles, in a half-plane -- necessarily *touches* the axis, at
    // both poles. The revolve refuses a profile that touches its axis by
    // name, so there is no feature tree for it and therefore no `.mepcad`
    // file. It is built instead from two `part.sphere` primitives and a
    // difference, in examples/nafems/fv42.lua, which writes a STEP file
    // the CAD pane can open -- a body without a history, which is exactly
    // what STEP is for.
    (void)&hollow_sphere;

    // FV52: a simply-supported square plate, thick enough that thin-plate
    // theory is an upper bound rather than an answer.
    {
        const CadVec2 plan[] = {{0, 0}, {10, 0}, {10, 10}, {0, 10}};
        cad_feature_tree_init(&tree);
        prism(plan, 4, 1.0, false, &tree);
        write_example(dir, "fv52", "NAFEMS FV52 -- simply supported square plate",
                      "10 x 10 x 1 m, simply supported along all four lower edges.", &tree, 100.0);
    }

    // FV5: a deep simply-supported beam, where Timoshenko is the
    // reference and Euler-Bernoulli is visibly not.
    {
        const CadVec2 plan[] = {{0, 0}, {10, 0}, {10, 1}, {0, 1}};
        cad_feature_tree_init(&tree);
        prism(plan, 4, 1.0, false, &tree);
        write_example(dir, "fv5", "NAFEMS FV5 -- deep simply supported beam",
                      "10 m span, 1 x 1 m square section, simply supported at both lower ends.", &tree, 10.0);
    }

    // FV22: a clamped rhombic plate. All four side faces are built in,
    // which is the one support condition on this surface that needs no
    // edge at all.
    {
        const double skew = 45.0 * kPi / 180.0;
        const double run = 10.0 * cos(skew);
        const double rise = 10.0 * sin(skew);
        const CadVec2 plan[] = {{0, 0}, {10, 0}, {10 + run, rise}, {run, rise}};
        cad_feature_tree_init(&tree);
        prism(plan, 4, 1.0, false, &tree);
        write_example(dir, "fv22", "NAFEMS FV22 -- clamped rhombic plate",
                      "10 m sides skewed 45 degrees, 1 m thick, clamped on all four side faces.", &tree,
                      10.0 * rise * 1.0);
    }

    // FV32: a cantilevered tapered strip, in-plane vibration. A slab
    // again, and this one keeps its out-of-plane modes rather than
    // suppressing them -- suppressing them would make it plane strain.
    {
        const CadVec2 plan[] = {{0, -1.0}, {10, -0.25}, {10, 0.25}, {0, 1.0}};
        cad_feature_tree_init(&tree);
        prism(plan, 4, 0.1, true, &tree);
        write_example(dir, "fv32", "NAFEMS FV32 -- cantilevered tapered membrane",
                      "10 m long, 2 m deep at the root and 0.5 m at the tip, 0.1 m thick, clamped at the"
                      " root. The in-plane modes are picked out of the list by what they are.",
                      &tree, 0.5 * (2.0 + 0.5) * 10.0 * 0.1);
    }

    str_free(&directory);
    if (failures != 0) {
        printf("%d of the example geometries is wrong\n", failures);
        return 1;
    }
    printf("every example geometry rebuilt and measured\n");
    return 0;
}
