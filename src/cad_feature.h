#ifndef MEP_CAD_FEATURE_H
#define MEP_CAD_FEATURE_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "cad_boolean.h"
#include "cad_naming.h"
#include "cad_sketch.h"
#include "cad_topology.h"

// Parametric feature modeling (plans/CAD_FEM_PLAN.md Parts E.1 and E.2).
//
// A part is not geometry. It is an ordered list of operations -- sketch a
// rectangle, extrude it 10, sketch a circle on the top face, cut it
// through -- and the geometry is what you get by replaying them. Changing
// the 10 to a 14 and replaying is the whole point, and it is why the tree
// rather than the solid is what gets stored and undone.
//
// WHAT REBUILD ACTUALLY GUARANTEES, and what it does not. Replaying from
// the first dirty feature is straightforward; what is not is that a
// feature further down still means what it meant. A cut positioned
// against "that face" has to find that face again in a solid that has
// changed shape, which is Part B.4's problem and is solved there by
// naming rather than by index. When a reference cannot be resolved, the
// feature fails -- explicitly, with a message naming what was lost --
// and the features after it are still attempted. A tree that stops dead
// at the first failure is far more annoying than one that tells you which
// three features are broken.
//
// THE PROFILE-TO-SOLID CONSTRUCTION is the substance of E.2, and it is
// the same shape for every sketch-based feature: each piece of the
// profile's boundary sweeps into one side face, the profile itself caps
// each end, and the orientation conventions are what make the result a
// solid rather than a bag of faces. Those conventions are spelled out at
// the construction in cad_feature.c, because getting one of them
// backwards produces a body that validates structurally and has a
// negative volume.
//
// Value semantics through the C init/copy/free.



typedef enum CadFeatureKind {
    // A sketch, held as a feature so that it takes part in the tree: a
    // sketch that changes marks everything built on it dirty.
    CAD_FEATURE_SKETCH,
    CAD_FEATURE_EXTRUDE,
    CAD_FEATURE_REVOLVE,
    CAD_FEATURE_LOFT,
    CAD_FEATURE_SWEEP,
} CadFeatureKind;

// What a feature does to the body already there.
typedef enum CadFeatureCombine {
    // Leaves the previous body alone and adds a second one. The result
    // holds both, which is what a multi-body part is.
    CAD_COMBINE_NEW_BODY,
    CAD_COMBINE_ADD,
    CAD_COMBINE_CUT,
    CAD_COMBINE_INTERSECT,
} CadFeatureCombine;

// How far an extrude goes.
typedef enum CadExtrudeEnd {
    // `distance` from the sketch plane, one way.
    CAD_EXTRUDE_BLIND,
    // `distance` in total, half of it each way from the sketch plane --
    // so a symmetric extrude of the same `distance` as a blind one makes
    // a solid of the same thickness, centred instead of sitting on top.
    // (This comment used to say "each way", which is not what the
    // rebuild does and cost an afternoon of parts coming out half the
    // size they were asked for.)
    CAD_EXTRUDE_SYMMETRIC,
    // Far enough to pass through anything it might meet. Only meaningful
    // for a Cut or an Intersect, and resolved from the target body's own
    // bounding box rather than from a large constant.
    CAD_EXTRUDE_THROUGH_ALL,
} CadExtrudeEnd;

// Owns its name, sections and sketch: cad_feature_free / _copy.
typedef struct CadFeature {
    int id;
    CadFeatureKind kind;
    Str name;
    // A suppressed feature is skipped on rebuild and its inputs are still
    // checked, so un-suppressing it does not surprise anyone.
    bool suppressed;

    // --- Inputs --------------------------------------------------------
    // The Sketch feature supplying the profile, and which of that
    // sketch's profiles to use. -1 for the profile of largest area, which
    // is what a single closed outline with holes comes out as and so is
    // what is wanted almost always.
    int sketch;
    int profile_index;

    CadFeatureCombine combine;

    // --- Extrude -------------------------------------------------------
    CadExtrudeEnd end;
    double distance;
    // Extrude against the sketch plane's normal instead of along it.
    bool reverse;

    // --- Revolve -------------------------------------------------------
    // The axis, as a construction line in the sketch. Revolving about a
    // line the user drew keeps the axis parametric: move the line and the
    // revolve follows, which an axis given as two numbers would not.
    CadSketchId axis_entity;
    double angle;

    // --- Loft and sweep ------------------------------------------------
    // Sketch features whose profiles are the sections, in order.
    CadInts sections;
    // A Sketch feature holding the spine, and which of its entities is
    // the spine curve. The spine is one entity rather than a profile
    // because it need not close, and usually does not.
    int spine;
    CadSketchId spine_entity;
    // Sections generated along the spine. More follows a curved spine
    // more closely and costs a ruled surface per piece per section.
    int spine_sections;
    // Radians of twist from start to end, and the scale at the end.
    double twist;
    double end_scale;

    // --- The sketch itself ---------------------------------------------
    // Only for CAD_FEATURE_SKETCH. Held by value, its plane included: a
    // feature tree is a document, and a rebuild must not depend on
    // anything outside it.
    CadSketch sketch_geometry;
} CadFeature;

/** @brief HEAD's defaults: no id, an unnamed blind NewBody extrude of 1 from no sketch, a full-turn
 * revolve angle, 12 spine sections, end scale 1, and an empty sketch (its origin point only). */
void cad_feature_init(CadFeature *f);
void cad_feature_free(CadFeature *f);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_feature_copy(CadFeature *dst, const CadFeature *src);

// What one feature produced. (Owns `error` and `bodies`.)
typedef struct CadFeatureResult {
    bool ok;
    Str error;
    // The bodies in existence after this feature. A part is usually one,
    // but CAD_COMBINE_NEW_BODY makes more.
    CadEntityIds bodies;
    double volume;
} CadFeatureResult;

/** @brief Not ok, no error, no bodies, volume 0. */
void cad_feature_result_init(CadFeatureResult *r);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_feature_result_copy(CadFeatureResult *dst, const CadFeatureResult *src);
void cad_feature_result_free(CadFeatureResult *r);

typedef struct CadFeatures {
    CadFeature *items;
    size_t len, cap;
} CadFeatures;
typedef struct CadFeatureResults {
    CadFeatureResult *items;
    size_t len, cap;
} CadFeatureResults;

// The model and bodies as of one feature, kept so that a rebuild can
// start from the first dirty feature rather than from scratch.
typedef struct CadFeatureStep {
    CadModel model;
    CadEntityIds bodies;
} CadFeatureStep;
typedef struct CadFeatureSteps {
    CadFeatureStep *items;
    size_t len, cap;
} CadFeatureSteps;

// The tree. features, results and steps run in parallel, one entry per
// feature in order.
typedef struct CadFeatureTree {
    CadFeatures features;
    CadFeatureResults results;
    CadFeatureSteps steps;
    int next_id;
    int first_dirty;
    // The geometry as of the last feature that produced any.
    CadModel model;
    CadEntityIds bodies;
} CadFeatureTree;

void cad_feature_tree_init(CadFeatureTree *t);
void cad_feature_tree_free(CadFeatureTree *t);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_feature_tree_copy(CadFeatureTree *dst, const CadFeatureTree *src);

// --- Building the tree ----------------------------------------------
// Each adds a deep copy under the next id (an empty name becomes
// "sketch" for a sketch) and returns that id.
int cad_feature_tree_add_sketch(CadFeatureTree *t, const CadSketch *sketch, StrView name);
int cad_feature_tree_add_feature(CadFeatureTree *t, const CadFeature *feature);
bool cad_feature_tree_remove_feature(CadFeatureTree *t, int id);
/** @brief NULL when the id is unknown. */
const CadFeature *cad_feature_tree_get(const CadFeatureTree *t, int id);
// Handing out a mutable feature is itself the change: it marks the
// feature and everything after it dirty.
CadFeature *cad_feature_tree_get_mutable(CadFeatureTree *t, int id);
// Marks a feature and everything after it as needing a rebuild. Called
// for you by cad_feature_tree_get_mutable; exposed for a caller that
// changed a feature some other way.
void cad_feature_tree_mark_dirty(CadFeatureTree *t, int id);

// --- Rebuilding -------------------------------------------------------
//
// Replays from the first dirty feature. Returns false if any feature
// failed, with every failure available through
// cad_feature_tree_result_of -- the return value says "something is
// broken", not "nothing was built". `error` (cleared first) names the
// first failure.
bool cad_feature_tree_rebuild(CadFeatureTree *t, Str *error);
const CadFeatureResult *cad_feature_tree_result_of(const CadFeatureTree *t, int id);
// Total volume of every body, by tessellation. The cheapest thing to
// assert about a rebuild that is worth asserting.
double cad_feature_tree_volume(const CadFeatureTree *t);

// --- The construction underneath, usable on its own --------------------
//
// Exposed because they are what the features are, and because testing
// them directly is how the orientation conventions get pinned down
// without a whole tree standing in the way. Each appends to `out` (an
// owned model), sets *out_body when the body is assembled, and clears
// `error` first. The sketches are read with their own planes.

// Sweeps a sketch profile along `direction` for `distance`, building a
// closed solid. `direction` need not be the sketch normal -- an oblique
// extrude is the same construction.
bool cad_extrude_profile(const CadSketch *sketch, const CadSketchProfile *profile, CadVec3 direction,
                         double distance, CadModel *out, CadEntityId *out_body, Str *error);

// Revolves a sketch profile about an axis given in sketch coordinates.
// `angle` may be a full turn, in which case there are no cap faces and
// the side faces carry a seam instead.
bool cad_revolve_profile(const CadSketch *sketch, const CadSketchProfile *profile, CadVec2 axis_point,
                         CadVec2 axis_direction, double angle, CadModel *out, CadEntityId *out_body, Str *error);

// Lofts between the outer loops of several profiles, each on its own
// sketch plane, capping the first and last. The two counts must agree.
bool cad_loft_profiles(const CadSketch *const *sketches, size_t sketch_count, const CadSketchProfile *profiles,
                       size_t profile_count, CadModel *out, CadEntityId *out_body, Str *error);

// Sweeps a sketch profile along a spine curve, with optional twist (in
// radians, applied linearly along the spine) and scaling (1 at the start,
// `end_scale` at the end). The frame is rotation-minimizing, so the
// profile carries no twist beyond the one asked for.
bool cad_sweep_profile(const CadSketch *sketch, const CadSketchProfile *profile, const CadCurve3 *spine,
                       int sections, double twist, double end_scale, CadModel *out, CadEntityId *out_body,
                       Str *error);

// --- Naming an edge by the faces it lies between -----------------------
//
// Part B.4 will not guess: it reports a reference it cannot pin down as
// ambiguous rather than picking one, deliberately, because resolving
// wrongly costs a silently incorrect part. A box's twelve edges are
// alike in everything that scoring looks at, so a direct reference to
// one of them is ambiguous against the rest and always will be. Its two
// faces are not alike, so naming them instead is both stronger and the
// usual practice -- and it is what Part E.3's fillets will refer to
// their edges by when they are built.

// The edge two named faces share, resolved against a rebuilt model.
bool cad_resolve_edge_between_faces(const CadModel *model, CadEntityId body, const CadEntityName *face_a,
                                    const CadEntityName *face_b, CadEntityId *out, Str *error);

// Names an edge by the two faces it lies between, for a feature to keep.
// `face_a` and `face_b` (initialised names) are replaced on success.
bool cad_capture_edge_between_faces(const CadModel *model, CadEntityId edge, int generating_feature,
                                    CadEntityName *face_a, CadEntityName *face_b);

// --- Blends: fillets and chamfers (Part E.3) ---------------------------
//
// TRIM-AND-STITCH, NOT A BOOLEAN. The obvious way to round an edge is to
// build the material the fillet removes as a solid and subtract it, and
// that way does not work. A corner cutter is made almost entirely of
// degeneracies: its rounded face is *tangent* to both faces it trims
// rather than crossing them, and its remaining faces end exactly *on*
// them. Every one of those is the coincident-face case the boolean in
// Part C.4 does not handle, so the result is right when the arithmetic
// happens to land on the tolerant side and wrong when it does not --
// which is exactly what a sweep of box sizes showed when it was tried.
// That attempt and its post-mortem are written up in
// plans/CAD_FEM_PLAN.md.
//
// So a blend is done as what it actually is: a local edit. The two faces
// along the edge are trimmed back to the line where the rolling ball
// touches them, the blend surface is stitched in between, and the faces
// at the edge's two ends get an arc where they used to have a corner.
// Nothing else in the body is touched, nothing is classified, and no
// surface is ever intersected with one it is tangent to.
//
// WHAT IT HANDLES, precisely -- a straight edge between two planar faces,
// whose two end faces are planar and square to the edge. That covers the
// edges of anything prismatic, which is what a first blend is for, and
// every case outside it is refused by name rather than attempted. The
// general case (curved edges, curved neighbours, blends that run into
// each other at a corner) needs surface-surface intersection between the
// blend surface and its neighbours, which is Part C.3's marcher applied
// to a surface that does not exist yet; that is a later piece of work and
// not a tolerance away from this one.
//
// Concave edges work, and by the same code: the ball rolls in the void
// rather than on the solid, so the centre is offset to the other side and
// the blend surface faces inward. That is two signs, both named below.

typedef enum CadBlendKind {
    // A rolling-ball fillet: the blend face is a cylinder of the given
    // radius, tangent to both faces.
    CAD_BLEND_FILLET,
    // A flat chamfer: the blend face is a plane through the two points
    // the fillet would have been tangent at, so `radius` is the setback
    // along each face.
    CAD_BLEND_CHAMFER,
} CadBlendKind;

typedef struct CadBlendOptions {
    CadBlendKind kind;
    // The fillet radius, or the chamfer's setback along each face.
    double radius;
    CadTolerance tolerance;
} CadBlendOptions;

#define CAD_BLEND_OPTIONS_INIT {CAD_BLEND_FILLET, 1.0, CAD_TOLERANCE_INIT}

// Blends one edge of one body, writing the whole result into `out` (an
// owned model, emptied first) as a fresh model holding a single body.
// Other bodies in `model` are not copied; a caller with several should
// blend each.
bool cad_blend_edge(const CadModel *model, CadEntityId body, CadEntityId edge, const CadBlendOptions *options,
                    CadModel *out, CadEntityId *out_body, Str *error);

// Blends several edges in turn. Each blend rebuilds the body, so the
// edge ids of the later ones do not survive the earlier ones -- they are
// carried across by the face pair each lies between, which is what
// cad_capture_edge_between_faces is for and is why blends refer to edges
// that way in the first place. An edge that two earlier blends have both
// eaten into no longer lies between the same two faces and is reported
// by name rather than silently skipped. `out` and `out_body` are replaced
// only on success.
bool cad_blend_edges(const CadModel *model, CadEntityId body, const CadEntityId *edges, size_t edge_count,
                     const CadBlendOptions *options, CadModel *out, CadEntityId *out_body, Str *error);

// The profile a feature means: the one named by `profile_index`, or the
// largest if that is -1. `out` (initialised) is replaced on success.
bool cad_select_profile(const CadSketch *sketch, int profile_index, CadSketchProfile *out, Str *error);

#endif
