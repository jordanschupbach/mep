#ifndef MEP_CAD_PATTERN_H
#define MEP_CAD_PATTERN_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "cad_boolean.h"
#include "cad_sketch.h"
#include "cad_topology.h"

// Patterns and transforms (plans/CAD_FEM_PLAN.md Part E.5).
//
// A PATTERN IS A LIST OF PLACEMENTS, and everything else follows from
// that. Linear, circular, mirror, sketch-driven and table-driven are not
// five operations; they are five ways of writing down a list of rigid
// transforms, after which one routine copies the body once per entry and
// decides what to do with the copies. So the generators below return
// a list of CadMat4 and are pure functions of their arguments -- they
// never touch a body -- and cad_pattern_body is the only thing that does.
//
// That split is what makes table-driven patterns free rather than a
// sixth implementation, and it is why a caller who wants placements this
// header does not offer can simply hand cad_pattern_body its own list.
//
// MIRRORING IS NOT A RIGID MOTION and the difference is not cosmetic. A
// reflection reverses handedness, so a face's surface normal comes out
// pointing into the material rather than out of it, and a body mirrored
// without noticing is perfectly valid, perfectly watertight and has a
// negative volume. cad_transform_body checks the determinant and turns every
// face round when it is negative, which is the same correction Part E.4's
// cavity needed and is made in the same place: the orientation flag, not
// the loops, because a loop runs counter-clockwise in its surface's own
// parameters whichever way the face points.
#ifdef __cplusplus
extern "C" {
#endif

// What to do with the copies once they are placed.
typedef enum CadPatternCombine {
    // Each copy is its own body. A multi-body part, and the only option
    // that cannot fail for geometric reasons.
    CAD_PATTERN_SEPARATE,
    // Unioned into one. Copies that overlap transversally merge; copies
    // that merely touch along a face are the coincident-face case Part
    // C.4 does not handle, and are reported rather than approximated.
    CAD_PATTERN_MERGE,
} CadPatternCombine;

typedef struct CadPatternOptions {
    CadBooleanOptions boolean;
    // Drop a placement that would put a copy exactly where the seed
    // already is. A circular pattern of a body centred on its own axis
    // does this, and so does the identity entry every generator includes.
    bool skip_coincident;
    CadTolerance tolerance;
} CadPatternOptions;

#define CAD_PATTERN_OPTIONS_INIT {CAD_BOOLEAN_OPTIONS_INIT, true, CAD_TOLERANCE_INIT}

typedef struct CadMat4s {
    CadMat4 *items;
    size_t len, cap;
} CadMat4s;

// --- The one routine ---------------------------------------------------

// A deep copy of `body` through `transform`, appended to `out` (an
// owned model; p-curves are then built over all of it).
bool cad_transform_body(const CadModel *model, CadEntityId body, const CadMat4 *transform, CadModel *out,
                        CadEntityId *out_body, Str *error);

// Places one copy of `body` per entry in `placements`. `out` (owned) is
// emptied first and `out_bodies` replaced.
bool cad_pattern_body(const CadModel *model, CadEntityId body, const CadMat4 *placements, size_t count,
                      CadPatternCombine combine, const CadPatternOptions *options, CadModel *out,
                      CadEntityIds *out_bodies, Str *error);

// --- The generators ----------------------------------------------------
//
// Each replaces `out` with `count` transforms -- or `count_u * count_v`
// for the two dimensional form -- of which the first is the identity, so
// the seed body is placement zero rather than a special case the caller
// has to remember to include.

// `count` copies spaced `spacing` apart along `direction`.
void cad_linear_placements(CadVec3 direction, double spacing, int count, CadMat4s *out);

// A grid: the outer product of two linear patterns.
void cad_grid_placements(CadVec3 direction_u, double spacing_u, int count_u, CadVec3 direction_v, double spacing_v,
                         int count_v, CadMat4s *out);

// `count` copies about an axis. `total_angle` is the angle the whole
// pattern spans, not the step: a full turn of six copies steps by 60
// degrees and does not put a seventh on top of the first, while six
// copies spanning 90 degrees step by 18. Which of those a caller means
// is the one thing a circular pattern is always ambiguous about, so
// `close` says it: true spans the angle and leaves the last step open,
// false puts a copy at each end.
void cad_circular_placements(CadVec3 axis_point, CadVec3 axis, int count, double total_angle, bool close,
                             CadMat4s *out);

// The identity and one reflection.
void cad_mirror_placements(CadVec3 plane_point, CadVec3 plane_normal, CadMat4s *out);

// A copy at every point of a sketch (read on its own plane), translated
// from the first point to each of the others. Driving a pattern from
// sketch geometry is what makes it parametric: move the sketch point and
// the copy follows.
bool cad_sketch_placements(const CadSketch *sketch, const CadSketchId *points, size_t count, CadMat4s *out,
                           Str *error);

// Reflection about a plane, on its own -- the one transform the matrix
// constructors do not build and the one whose sign is easy to get wrong.
CadMat4 cad_reflection(CadVec3 plane_point, CadVec3 plane_normal);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// Models are read through a ModelCView and built through Model::EditInC.
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "base/cxx_shim.h"
#include "cad_feature.h"

namespace cad {

enum class PatternCombine {
    Separate,
    Merge,
};

struct PatternOptions {
    BooleanOptions boolean;
    bool skip_coincident = true;
    Tolerance tolerance;
};

namespace pattern_detail {
static_assert(sizeof(Mat4d) == sizeof(CadMat4), "Mat4d must match CadMat4");
inline const CadMat4 *C(const std::vector<Mat4d> &v) { return reinterpret_cast<const CadMat4 *>(v.data()); }
inline const CadMat4 *C(const Mat4d &m) { return reinterpret_cast<const CadMat4 *>(&m); }
inline std::vector<Mat4d> Take(CadMat4s &m) {
    std::vector<Mat4d> out(m.len);
    for (std::size_t i = 0; i < m.len; ++i) std::memcpy(static_cast<void *>(&out[i]), &m.items[i], sizeof(CadMat4));
    std::free(m.items);
    m = CadMat4s{nullptr, 0, 0};
    return out;
}
inline Mat4d FromC(const CadMat4 &c) {
    Mat4d m;
    std::memcpy(static_cast<void *>(&m), &c, sizeof m);
    return m;
}
}  // namespace pattern_detail

inline bool TransformBody(const Model &model, EntityId body, const Mat4d &transform, Model *out, EntityId *out_body,
                          std::string *error) {
    const ModelInput view(model, out);
    return feature_detail::WithError(error, [&](Str *e) {
        return out->EditInC([&](CadModel *m) {
            return cad_transform_body(view.get(), body, pattern_detail::C(transform), m, out_body, e);
        });
    });
}

inline bool PatternBody(const Model &model, EntityId body, const std::vector<Mat4d> &placements,
                        PatternCombine combine, const PatternOptions &options, Model *out,
                        std::vector<EntityId> *out_bodies, std::string *error) {
    const ModelCView view(model);
    const CadPatternOptions o{CadBooleanOptions{intersect_detail::ToC(options.boolean.intersect),
                                                classify_detail::ToC(options.boolean.classify),
                                                ToC(options.boolean.tolerance), options.boolean.curve_samples,
                                                options.boolean.validate_result},
                              options.skip_coincident, ToC(options.tolerance)};
    Model fresh;
    CadEntityIds bodies{nullptr, 0, 0};
    const bool ok = feature_detail::WithError(error, [&](Str *e) {
        return fresh.EditInC([&](CadModel *m) {
            return cad_pattern_body(view.get(), body, pattern_detail::C(placements), placements.size(),
                                    static_cast<CadPatternCombine>(combine), &o, m, &bodies, e);
        });
    });
    *out = std::move(fresh);
    out_bodies->assign(bodies.items, bodies.items + bodies.len);
    std::free(bodies.items);
    return ok;
}

inline std::vector<Mat4d> LinearPlacements(const Vec3d &direction, double spacing, int count) {
    CadMat4s m{nullptr, 0, 0};
    cad_linear_placements(ToC(direction), spacing, count, &m);
    return pattern_detail::Take(m);
}

inline std::vector<Mat4d> GridPlacements(const Vec3d &direction_u, double spacing_u, int count_u,
                                         const Vec3d &direction_v, double spacing_v, int count_v) {
    CadMat4s m{nullptr, 0, 0};
    cad_grid_placements(ToC(direction_u), spacing_u, count_u, ToC(direction_v), spacing_v, count_v, &m);
    return pattern_detail::Take(m);
}

inline std::vector<Mat4d> CircularPlacements(const Vec3d &axis_point, const Vec3d &axis, int count,
                                             double total_angle, bool close) {
    CadMat4s m{nullptr, 0, 0};
    cad_circular_placements(ToC(axis_point), ToC(axis), count, total_angle, close, &m);
    return pattern_detail::Take(m);
}

inline std::vector<Mat4d> MirrorPlacements(const Vec3d &plane_point, const Vec3d &plane_normal) {
    CadMat4s m{nullptr, 0, 0};
    cad_mirror_placements(ToC(plane_point), ToC(plane_normal), &m);
    return pattern_detail::Take(m);
}

inline bool SketchPlacements(const Sketch &sketch, const std::vector<SketchId> &points, std::vector<Mat4d> *out,
                             std::string *error) {
    const feature_detail::SketchView view(sketch);
    CadMat4s m{nullptr, 0, 0};
    const bool ok = feature_detail::WithError(
        error, [&](Str *e) { return cad_sketch_placements(view.get(), points.data(), points.size(), &m, e); });
    *out = pattern_detail::Take(m);
    return ok;
}

inline Mat4d Reflection(const Vec3d &plane_point, const Vec3d &plane_normal) {
    return pattern_detail::FromC(cad_reflection(ToC(plane_point), ToC(plane_normal)));
}

}  // namespace cad

#endif  // __cplusplus

#endif
