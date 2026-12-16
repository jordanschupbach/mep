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

#endif
