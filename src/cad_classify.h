#ifndef MEP_CAD_CLASSIFY_H
#define MEP_CAD_CLASSIFY_H

#include "cad_intersect.h"
#include "cad_math.h"
#include "cad_topology.h"

#include <stdbool.h>
#include <stddef.h>

// Point classification against a solid (plans/CAD_FEM_PLAN.md, the
// "classify" third of Part C.4's imprint-classify-stitch).
//
// A boolean works by cutting both bodies along their intersection curves
// and then deciding, for each resulting piece of surface, whether it lies
// inside the other body, outside it, or on its boundary. That decision is
// this file, and everything else in a boolean is bookkeeping around it.
//
// The method is ray casting with crossing parity: fire a ray from the
// point and count how many times it passes through the boundary. Odd
// means inside. What makes it delicate is not the idea but the
// degeneracies -- a ray that grazes a face tangentially, passes exactly
// through an edge, or hits a vertex, gets counted once, twice or not at
// all depending on arithmetic that is right at the tolerance. The
// standard defence, used here, is to detect that the ray was unlucky and
// fire a different one rather than to try to decide the degenerate case.

#ifdef __cplusplus
extern "C" {
#endif

typedef enum CadPointClass {
    CAD_POINT_INSIDE,
    CAD_POINT_OUTSIDE,
    // Within tolerance of the boundary. A boolean must treat this as its
    // own case: a face piece lying *on* the other body's surface is kept
    // or dropped depending on whether the two agree about which way is
    // out, and guessing INSIDE or OUTSIDE for it produces a solid with a
    // duplicated or missing face.
    CAD_POINT_BOUNDARY,
} CadPointClass;

typedef struct CadClassifyOptions {
    CadIntersectOptions intersect;
    // How many differently-aimed rays to try before giving up. Each
    // retry costs a full pass over the faces, and needing more than two
    // is rare enough that the default is generous.
    int max_ray_attempts;

    // Samples along the ray when looking for crossings, and the
    // |direction . normal| below which a crossing counts as grazing and
    // the ray is retried.
    //
    // These two have to be chosen together, and getting that wrong is
    // subtle. A ray that nearly misses a body enters and leaves through a
    // very short chord; if that chord is shorter than one sampling
    // interval, the two crossings collapse into one sample and only one
    // is found -- giving odd parity and calling an outside point inside.
    //
    // For a sphere of radius r, a chord of length c meets the surface at
    // |direction . normal| = (c/2)/r. So a grazing threshold of g catches
    // every chord shorter than 2*g*r, and the sampling must resolve
    // anything longer than that. With the defaults below, over a ray
    // reaching four body-diagonals, the threshold has roughly an order of
    // magnitude of margin over the sampling interval.
    int ray_samples;
    double grazing_threshold;
} CadClassifyOptions;

#define CAD_CLASSIFY_OPTIONS_INIT {CAD_INTERSECT_OPTIONS_INIT, 8, 256, 0.02}

// Classifies a point against one body of the model.
CadPointClass cad_classify_point(const CadModel *model, CadEntityId body, CadVec3 point,
                                 const CadClassifyOptions *options);

// Whether a point in a face's parameter space lies within that face's
// trimming loops -- inside the outer one and outside every hole. The
// building block of the above, and separately useful: a boolean asks it
// of every candidate face piece.
//
// Requires p-curves. Returns false (meaning "not in the face") when they
// are missing, rather than guessing.
bool cad_point_in_face(const CadModel *model, CadEntityId face, double u, double v);

// Where a ray crosses a body's boundary, in increasing distance. Exposed
// because the imprinting half of a boolean wants the hits themselves, not
// only their parity.
typedef struct CadRayHit {
    double distance;
    CadEntityId face;
    CadVec3 point;
    CadVec3 normal;  // the face's outward normal there
    double u;
    double v;
} CadRayHit;

typedef struct CadRayHits {
    CadRayHit *items;
    size_t len, cap;
} CadRayHits;

// Replaces `out`'s contents (free with array_free).
void cad_cast_ray(const CadModel *model, CadEntityId body, CadVec3 origin, CadVec3 direction,
                  const CadClassifyOptions *options, CadRayHits *out);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// Each call runs in C on one ModelCView of the model.
#include <cstdlib>
#include <vector>

namespace cad {

enum class PointClass { Inside, Outside, Boundary };

struct ClassifyOptions {
    IntersectOptions intersect;
    int max_ray_attempts = 8;
    int ray_samples = 256;
    double grazing_threshold = 0.02;
};

struct RayHit {
    double distance = 0.0;
    EntityId face = kNoEntity;
    Vec3d point;
    Vec3d normal;
    double u = 0.0;
    double v = 0.0;
};

namespace classify_detail {
inline CadClassifyOptions ToC(const ClassifyOptions &o) {
    return CadClassifyOptions{intersect_detail::ToC(o.intersect), o.max_ray_attempts, o.ray_samples,
                              o.grazing_threshold};
}
}  // namespace classify_detail

inline PointClass ClassifyPoint(const Model &model, EntityId body, const Vec3d &point,
                                const ClassifyOptions &options = {}) {
    const ModelCView view(model);
    const CadClassifyOptions o = classify_detail::ToC(options);
    return static_cast<PointClass>(cad_classify_point(view.get(), body, ToC(point), &o));
}

inline bool PointInFace(const Model &model, EntityId face, double u, double v) {
    const ModelCView view(model, ModelCView::kLoops | ModelCView::kFaces);
    return cad_point_in_face(view.get(), face, u, v);
}

inline std::vector<RayHit> CastRay(const Model &model, EntityId body, const Vec3d &origin, const Vec3d &direction,
                                   const ClassifyOptions &options = {}) {
    const ModelCView view(model);
    const CadClassifyOptions o = classify_detail::ToC(options);
    CadRayHits c{nullptr, 0, 0};
    cad_cast_ray(view.get(), body, ToC(origin), ToC(direction), &o, &c);
    std::vector<RayHit> out;
    out.reserve(c.len);
    for (std::size_t i = 0; i < c.len; ++i) {
        RayHit h;
        h.distance = c.items[i].distance;
        h.face = c.items[i].face;
        h.point = FromC(c.items[i].point);
        h.normal = FromC(c.items[i].normal);
        h.u = c.items[i].u;
        h.v = c.items[i].v;
        out.push_back(h);
    }
    std::free(c.items);
    return out;
}

}  // namespace cad
#endif

#endif  // MEP_CAD_CLASSIFY_H
