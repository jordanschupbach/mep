#ifndef MEP_CAD_INTERSECT_H
#define MEP_CAD_INTERSECT_H

#include "cad_curve.h"
#include "cad_math.h"
#include "cad_surface.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Intersections (plans/CAD_FEM_PLAN.md Parts C.1, C.2 and C.3).
//
// This is the part the plan calls "the project": every B-rep kernel's
// robustness reputation is decided by surface-surface intersection, and
// the reason is that the answer is a *curve* whose existence, shape and
// topology all depend on the input in ways no single formula covers.
//
// The structure of the answer is the argument of Part C.2. Roughly ninety
// per cent of the intersections a mechanical model actually asks for are
// between two members of a small family -- plane, cylinder, cone, sphere,
// torus -- and every one of those pairs has a closed form. A plane meets
// a cylinder in a line, a pair of lines, a circle or an ellipse, and
// which one it is falls out of two dot products. Routing those cases here
// means the general marcher in C.3 is reserved for the intersections that
// genuinely need it, where being slower and more delicate costs little
// because they are rare.
//
// The general path is not merely a fallback for exotic geometry, though.
// It is also what the analytic cases degrade into near tangency, where
// the closed forms are still exactly right but the *decision* between
// branches is ill-conditioned. Those cases are reported as tangent rather
// than resolved, so a caller can widen a tolerance or refuse, instead of
// receiving a confident answer built on a coin flip.

// What kind of contact was found. Distinguishing these is not pedantry:
// a boolean that treats a tangential touch as a transversal crossing
// produces a body with a zero-thickness sliver, which then fails to mesh.
typedef enum CadContactKind {
    // A clean transversal crossing -- the normal case, and the only one
    // where the answer is a simple point or curve.
    CAD_CONTACT_TRANSVERSAL,
    // The two touch without crossing. The intersection exists but has no
    // interior, and no boolean can use it to separate material.
    CAD_CONTACT_TANGENT,
    // They coincide over a region: two identical planes, two curves
    // sharing a segment. Booleans handle these by a separate path.
    CAD_CONTACT_COINCIDENT,
    // They do not meet.
    CAD_CONTACT_NONE,
} CadContactKind;

// ---------------------------------------------------------------------
// C.1 Curve-curve and curve-surface
// ---------------------------------------------------------------------

typedef struct CadCurveCurveHit {
    CadContactKind kind;
    double t1;
    double t2;
    CadVec3 point;
    // For a Coincident hit, the shared interval on each curve. Meaningless
    // otherwise.
    double t1_end;
    double t2_end;
} CadCurveCurveHit;

typedef struct CadCurveCurveHits {
    CadCurveCurveHit *items;
    size_t len, cap;
} CadCurveCurveHits;

typedef struct CadIntersectOptions {
    CadTolerance tolerance;
    // Initial subdivision of each curve or surface before refinement.
    // Raising it costs time linearly and reduces the chance of missing a
    // hit that is shorter than one interval.
    int samples;
    // Newton iterations per candidate.
    int max_iterations;

    // --- The general surface-surface marcher (Part C.3) ---------------

    // Grid resolution, per direction, used to find points to start
    // marching from. A branch smaller than one grid cell can be missed
    // entirely, which is the marcher's characteristic failure -- so this
    // is the knob that trades time against the size of feature it can
    // see.
    int seed_grid;
    // How far the marched curve may deviate from the true intersection
    // between one point and the next. The step size adapts to hold it.
    double march_tolerance;
    // Bounds on the adaptive step, as fractions of the model size.
    double min_step_fraction;
    double max_step_fraction;
    int max_points_per_branch;
} CadIntersectOptions;

#define CAD_INTERSECT_OPTIONS_INIT {CAD_TOLERANCE_INIT, 64, 40, 24, 1e-4, 1e-5, 0.1, 4000}

// Every intersection of two curves, into `out` (cleared first). Closed
// forms are used where both are lines or circles in the same plane;
// otherwise the curves are sampled, close approaches are isolated, and
// Newton refines them.
//
// Note that two curves in 3D generically do *not* intersect -- they pass
// each other. So a hit means the two came within the tolerance, and the
// returned point is the midpoint of the closest approach. That is the
// useful definition for a kernel, where edges that were built to meet do
// meet only to within the tolerance they were built with.
void cad_intersect_curves(const CadCurve3 *a, const CadCurve3 *b, const CadIntersectOptions *options,
                          CadCurveCurveHits *out);

typedef struct CadCurveSurfaceHit {
    CadContactKind kind;
    double t;  // parameter on the curve
    double u;  // parameters on the surface
    double v;
    CadVec3 point;
} CadCurveSurfaceHit;

typedef struct CadCurveSurfaceHits {
    CadCurveSurfaceHit *items;
    size_t len, cap;
} CadCurveSurfaceHits;

// Every crossing of a curve through a surface, into `out` (cleared
// first). Used by the boolean imprinting in C.4 to find where an
// intersection curve meets an existing edge, and by ray casting to
// classify a point as inside or outside.
void cad_intersect_curve_surface(const CadCurve3 *curve, const CadSurface *surface, const CadIntersectOptions *options,
                                 CadCurveSurfaceHits *out);

// ---------------------------------------------------------------------
// C.2 / C.3 Surface-surface
// ---------------------------------------------------------------------

// One branch of an intersection. The 3D curve is what the edge will be
// built from; the two p-curves are what the faces on either side need in
// order to be trimmed by it, and producing them here -- rather than
// re-deriving them by projection afterwards -- is what keeps them
// consistent with the curve and with each other. Each curve is owned
// (heap, cad_curve3_new_copy shape) and may be null.
typedef struct CadIntersectionBranch {
    CadCurve3 *curve;
    CadCurve3 *pcurve_a;  // in a's parameter space, z = 0
    CadCurve3 *pcurve_b;
    bool closed;
} CadIntersectionBranch;

typedef struct CadIntersectionBranches {
    CadIntersectionBranch *items;
    size_t len, cap;
} CadIntersectionBranches;

typedef struct CadSurfaceIntersection {
    CadContactKind kind;
    CadIntersectionBranches branches;
    // True when the branches came from a closed form rather than from
    // marching. Callers do not need to care; tests and diagnostics do,
    // because it says which code path ran.
    bool exact;
    Str note;
} CadSurfaceIntersection;

#define CAD_SURFACE_INTERSECTION_INIT {CAD_CONTACT_NONE, {NULL, 0, 0}, false, STR_INIT}

// Frees the branches' curves and the note; leaves `r` empty and reusable.
void cad_surface_intersection_free(CadSurfaceIntersection *r);

// The analytic table (Part C.2). Returns false when the pair is not one
// it handles -- the caller then falls through to the general path. Either
// way `out`'s branches, `exact` and note are reset first; its kind is
// set only when the table answers.
//
// Handled: plane/plane, plane/sphere, plane/cylinder, plane/cone,
// plane/torus (axis-aligned cases), sphere/sphere, sphere/cylinder
// (coaxial), cylinder/cylinder (parallel or coaxial).
bool cad_intersect_surfaces_analytic(const CadSurface *a, const CadSurface *b, CadSurfaceIntersection *out,
                                     const CadIntersectOptions *options);

// The general marcher (Part C.3), for the pairs the analytic table
// declines. Finds seed points on a grid, then walks each branch by
// stepping along the tangent (the cross product of the two normals) and
// correcting back onto both surfaces, then fits the traced points to a
// NURBS with p-curves in both parameter spaces. `out` is overwritten
// (an initialized result is freed first).
//
// Slower and more delicate than a closed form, which is exactly why Part
// C.2 exists to keep it off the common path. Its known limitation is
// stated plainly: a branch smaller than one seed grid cell can be missed,
// because nothing sampled it. Raising `seed_grid` is the remedy, and
// there is no way to be sure without one.
void cad_march_surfaces(const CadSurface *a, const CadSurface *b, const CadIntersectOptions *options,
                        CadSurfaceIntersection *out);

// The full intersection: the analytic table where it applies, the general
// marcher otherwise. `out` as for cad_march_surfaces.
void cad_intersect_surfaces(const CadSurface *a, const CadSurface *b, const CadIntersectOptions *options,
                            CadSurfaceIntersection *out);

// Builds the p-curve of a 3D curve on a surface, by projection and
// fitting, into `out` (a NURBS curve the caller frees; written only on
// success). Exposed because the boolean code needs it for curves that
// did not come from an intersection -- an existing edge being imprinted
// onto a new face, for instance.
//
// Returns false if any sample fails to project, which for a curve that
// genuinely lies on the surface means the caller has a geometry problem
// worth hearing about rather than a p-curve worth approximating.
bool cad_build_pcurve_on_surface(const CadSurface *surface, const CadCurve3 *curve, double t_start, double t_end,
                                 const CadIntersectOptions *options, CadCurve3 *out);

#endif  // MEP_CAD_INTERSECT_H
