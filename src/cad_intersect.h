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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The result types keep their C++ shape (branches hold shared curves, the
// note is a std::string); each call views its inputs and converts the C
// result back.
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace cad {

enum class ContactKind {
    Transversal,
    Tangent,
    Coincident,
    None,
};

struct CurveCurveHit {
    ContactKind kind = ContactKind::Transversal;
    double t1 = 0.0;
    double t2 = 0.0;
    Vec3d point;
    double t1_end = 0.0;
    double t2_end = 0.0;
};

struct IntersectOptions {
    Tolerance tolerance;
    int samples = 64;
    int max_iterations = 40;
    int seed_grid = 24;
    double march_tolerance = 1e-4;
    double min_step_fraction = 1e-5;
    double max_step_fraction = 0.1;
    int max_points_per_branch = 4000;
};

struct CurveSurfaceHit {
    ContactKind kind = ContactKind::Transversal;
    double t = 0.0;
    double u = 0.0;
    double v = 0.0;
    Vec3d point;
};

struct IntersectionBranch {
    std::shared_ptr<const Curve3> curve;
    std::shared_ptr<const Curve3> pcurve_a;
    std::shared_ptr<const Curve3> pcurve_b;
    bool closed = false;
};

struct SurfaceIntersection {
    ContactKind kind = ContactKind::None;
    std::vector<IntersectionBranch> branches;
    bool exact = false;
    std::string note;
};

namespace intersect_detail {
inline CadIntersectOptions ToC(const IntersectOptions &o) {
    return CadIntersectOptions{cad::ToC(o.tolerance), o.samples,           o.max_iterations,
                               o.seed_grid,           o.march_tolerance,   o.min_step_fraction,
                               o.max_step_fraction,   o.max_points_per_branch};
}
inline std::shared_ptr<const Curve3> Share(const CadCurve3 *c) {
    if (c == nullptr) return nullptr;
    return std::shared_ptr<const Curve3>(CurveFromC(*c));
}
// Moves a C result into `out` and frees it.
inline void Take(CadSurfaceIntersection &c, SurfaceIntersection *out) {
    out->kind = static_cast<ContactKind>(c.kind);
    out->branches.clear();
    for (std::size_t i = 0; i < c.branches.len; ++i) {
        const CadIntersectionBranch &b = c.branches.items[i];
        out->branches.push_back(IntersectionBranch{Share(b.curve), Share(b.pcurve_a), Share(b.pcurve_b), b.closed});
    }
    out->exact = c.exact;
    out->note = mepc::to_std(c.note);
    cad_surface_intersection_free(&c);
}
}  // namespace intersect_detail

inline std::vector<CurveCurveHit> IntersectCurves(const Curve3 &a, const Curve3 &b,
                                                  const IntersectOptions &options = {}) {
    const CadCurve3 va = a.View(), vb = b.View();
    const CadIntersectOptions o = intersect_detail::ToC(options);
    CadCurveCurveHits hits = {nullptr, 0, 0};
    cad_intersect_curves(&va, &vb, &o, &hits);
    std::vector<CurveCurveHit> out;
    for (std::size_t i = 0; i < hits.len; ++i) {
        const CadCurveCurveHit &h = hits.items[i];
        out.push_back(CurveCurveHit{static_cast<ContactKind>(h.kind), h.t1, h.t2, FromC(h.point), h.t1_end, h.t2_end});
    }
    std::free(hits.items);
    return out;
}

inline std::vector<CurveSurfaceHit> IntersectCurveSurface(const Curve3 &curve, const Surface &surface,
                                                          const IntersectOptions &options = {}) {
    const CadCurve3 c = curve.View();
    SurfaceViewScratch scratch;
    const CadSurface s = surface.View(&scratch);
    const CadIntersectOptions o = intersect_detail::ToC(options);
    CadCurveSurfaceHits hits = {nullptr, 0, 0};
    cad_intersect_curve_surface(&c, &s, &o, &hits);
    std::vector<CurveSurfaceHit> out;
    for (std::size_t i = 0; i < hits.len; ++i) {
        const CadCurveSurfaceHit &h = hits.items[i];
        out.push_back(CurveSurfaceHit{static_cast<ContactKind>(h.kind), h.t, h.u, h.v, FromC(h.point)});
    }
    std::free(hits.items);
    return out;
}

inline bool IntersectSurfacesAnalytic(const Surface &a, const Surface &b, SurfaceIntersection *out,
                                      const IntersectOptions &options = {}) {
    SurfaceViewScratch sa, sb;
    const CadSurface va = a.View(&sa), vb = b.View(&sb);
    const CadIntersectOptions o = intersect_detail::ToC(options);
    CadSurfaceIntersection c = CAD_SURFACE_INTERSECTION_INIT;
    c.kind = static_cast<CadContactKind>(out->kind);
    const bool ok = cad_intersect_surfaces_analytic(&va, &vb, &c, &o);
    intersect_detail::Take(c, out);
    return ok;
}

inline SurfaceIntersection MarchSurfaces(const Surface &a, const Surface &b, const IntersectOptions &options = {}) {
    SurfaceViewScratch sa, sb;
    const CadSurface va = a.View(&sa), vb = b.View(&sb);
    const CadIntersectOptions o = intersect_detail::ToC(options);
    CadSurfaceIntersection c = CAD_SURFACE_INTERSECTION_INIT;
    cad_march_surfaces(&va, &vb, &o, &c);
    SurfaceIntersection out;
    intersect_detail::Take(c, &out);
    return out;
}

inline SurfaceIntersection IntersectSurfaces(const Surface &a, const Surface &b,
                                             const IntersectOptions &options = {}) {
    SurfaceViewScratch sa, sb;
    const CadSurface va = a.View(&sa), vb = b.View(&sb);
    const CadIntersectOptions o = intersect_detail::ToC(options);
    CadSurfaceIntersection c = CAD_SURFACE_INTERSECTION_INIT;
    cad_intersect_surfaces(&va, &vb, &o, &c);
    SurfaceIntersection out;
    intersect_detail::Take(c, &out);
    return out;
}

inline bool BuildPCurveOnSurface(const Surface &surface, const Curve3 &curve, double t_start, double t_end,
                                 const IntersectOptions &options, std::shared_ptr<const Curve3> *out) {
    SurfaceViewScratch scratch;
    const CadSurface s = surface.View(&scratch);
    const CadCurve3 c = curve.View();
    const CadIntersectOptions o = intersect_detail::ToC(options);
    CadCurve3 made;
    if (!cad_build_pcurve_on_surface(&s, &c, t_start, t_end, &o, &made)) return false;
    *out = intersect_detail::Share(&made);
    cad_curve3_free(&made);
    return true;
}

}  // namespace cad
#endif

#endif  // MEP_CAD_INTERSECT_H
