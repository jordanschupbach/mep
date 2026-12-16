#ifndef MEP_CAD_SKETCH_H
#define MEP_CAD_SKETCH_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "cad_curve.h"
#include "cad_math.h"
#include "cad_naming.h"
#include "cad_topology.h"

// 2D sketch geometry on a plane (plans/CAD_FEM_PLAN.md Parts D.1 and D.4).
//
// THE ONE DESIGN DECISION EVERYTHING ELSE FOLLOWS FROM: points are the
// degrees of freedom, and entities are built out of shared points.
//
// An arc is a centre point and two endpoints, not a centre plus a radius
// plus two angles. The second form is the more obvious one and it is
// wrong for a sketcher, because the thing a user does most is join one
// curve's end to another's -- and in the second form that join is a
// constraint between a point and a *derived* quantity, whose derivative
// has to be pushed back through the derivation. In the first form it is
// two points being the same point, which is the simplest constraint there
// is, and dragging an endpoint is just moving a parameter.
//
// The price is that an arc's representation is redundant: three points
// are six numbers where an arc has five degrees of freedom. That missing
// equation is added explicitly, as an internal constraint keeping the two
// endpoints equidistant from the centre, and it is visible to the solver
// and to the degree-of-freedom count like any other. Making the
// redundancy explicit is what keeps the diagnosis in Part D.3 honest --
// an implicit invariant maintained on the side would show up there as a
// phantom degree of freedom that no drag handle corresponds to.
//
// A circle keeps its radius as a scalar rather than as a point on the
// rim, because a circle genuinely has no distinguished point, and
// inventing one would mean the solver could rotate it -- a degree of
// freedom that does not exist and that the diagnosis would have to report.
//
// The editor, the agent RPC and the document layer hold sketch points,
// entities and constraints and edit them in place, field by field
// (`entity->points[1] = id`), through the CadInts/CadDoubles/CadBools/
// CadVec2 fields and C enums below. CAD_SKETCH_INIT is a leftover of the
// C++ era (it spelled a field's default) and expands to nothing.



typedef int CadSketchId;
#define CAD_NO_SKETCH_ID (-1)

typedef struct CadBools {
    bool *items;
    size_t len, cap;
} CadBools;

// The plane a sketch lives on.
//
// It can stand alone, or be attached to a face of a model. Attached, it
// is recomputed from that face on every rebuild, which is what makes a
// sketch drawn on a block's top face stay on the top face after the block
// gets taller. The face is remembered by Part B.4's persistent name
// rather than by index, for the same reason every other reference in this
// kernel is. (Owns `face`: cad_sketch_plane_free.)
typedef struct CadSketchPlane {
    CadVec3 origin /* default: {0.0, 0.0, 0.0} */;
    CadVec3 x_axis /* default: {1.0, 0.0, 0.0} */;
    CadVec3 y_axis /* default: {0.0, 1.0, 0.0} */;
    bool attached /* default: false */;
    CadEntityName face;
    // How far along the face's normal the sketch plane sits. A sketch on
    // an offset plane is common enough (a boss standing off a face) that
    // it belongs here rather than being a separate datum.
    double offset /* default: 0.0 */;
} CadSketchPlane;

/** @brief The xy plane through the origin, unattached (`plane` is overwritten). */
void cad_sketch_plane_init(CadSketchPlane *plane);
void cad_sketch_plane_free(CadSketchPlane *plane);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_sketch_plane_copy(CadSketchPlane *dst, const CadSketchPlane *src);
CadVec3 cad_sketch_plane_normal(const CadSketchPlane *plane);
CadVec3 cad_sketch_plane_to_world(const CadSketchPlane *plane, CadVec2 p);
CadVec2 cad_sketch_plane_to_plane(const CadSketchPlane *plane, CadVec3 p);

// Builds a plane from a point and a normal, choosing the in-plane x axis
// deterministically so that the same face always yields the same frame --
// otherwise every rebuild would renumber the sketch's own coordinates.
// `out` is overwritten (initialised here, not freed first).
void cad_plane_from_normal(CadVec3 origin, CadVec3 normal, CadSketchPlane *out);

// Attaches a plane to a planar face of `model`, capturing the name that
// will find that face again after a rebuild. Fails on a non-planar face
// (leaving `out`, an initialised plane, untouched).
bool cad_attach_plane_to_face(const CadModel *model, CadEntityId face, int generating_feature, StrView role,
                              double offset, CadSketchPlane *out);

// Re-resolves an attached plane against a rebuilt model. Returns the
// resolution status so a caller can tell "the face moved" from "the face
// is gone", which are different things to report to a user.
CadResolveStatus cad_reattach_plane(const CadModel *model, CadSketchPlane *plane, const CadNamingOptions *options);

typedef enum CadSketchEntityKind {
    CAD_SKETCH_ENTITY_POINT,
    CAD_SKETCH_ENTITY_LINE,
    CAD_SKETCH_ENTITY_ARC,
    CAD_SKETCH_ENTITY_CIRCLE,
    CAD_SKETCH_ENTITY_ELLIPSE,
    CAD_SKETCH_ENTITY_SPLINE,
} CadSketchEntityKind;

typedef struct CadSketchPoint {
    CadSketchId id /* default: CAD_NO_SKETCH_ID */;
    CadVec2 position;
    // A fixed point contributes no parameters at all. That is how a
    // sketch is anchored: without at least one, every sketch is
    // under-constrained by the three degrees of freedom of a rigid
    // motion, and the solver would happily translate the whole thing.
    bool fixed /* default: false */;
} CadSketchPoint;

// Owns its arrays: cad_sketch_entity_free / _copy.
typedef struct CadSketchEntity {
    CadSketchId id /* default: CAD_NO_SKETCH_ID */;
    CadSketchEntityKind kind /* default: cad::SketchEntityKind::Line */;
    // Construction geometry is real geometry that constraints may refer
    // to and that profile extraction ignores. A centreline is the obvious
    // case; so is a circle used only to keep three points concentric.
    bool construction /* default: false */;

    // Point references. What they mean, by kind:
    //   Point    [p]
    //   Line     [start, end]
    //   Arc      [centre, start, end]
    //   Circle   [centre]
    //   Ellipse  [centre]
    //   Spline   [c0 .. cn]  (control points)
    CadInts points;

    // Scalar degrees of freedom the entity owns itself. By kind:
    //   Circle   [radius]
    //   Ellipse  [major, minor, rotation]
    //   others   []
    CadDoubles scalars;
    // Which of them the solver may not move. Empty means none are fixed.
    // The same idea as a fixed point and needed for the same reason: an
    // ellipse's axes are unbounded parameters, and a sketch that says
    // only "this point is on that ellipse" lets the solver satisfy it by
    // shrinking the ellipse onto the point -- which it will, because that
    // is a perfectly good solution of the system as stated.
    CadBools scalar_fixed;

    // An arc runs counter-clockwise from its start point to its end point
    // when true. Which of the two arcs between the endpoints is meant is
    // not derivable from the points, so it is stored.
    bool arc_ccw /* default: true */;

    // Spline only.
    int degree /* default: 3 */;
    CadDoubles knots;
} CadSketchEntity;

// The constraint kinds.
typedef enum CadConstraintKind {
    CAD_CONSTRAINT_COINCIDENT,
    CAD_CONSTRAINT_HORIZONTAL,
    CAD_CONSTRAINT_VERTICAL,
    CAD_CONSTRAINT_PARALLEL,
    CAD_CONSTRAINT_PERPENDICULAR,
    CAD_CONSTRAINT_TANGENT,
    CAD_CONSTRAINT_EQUAL,
    CAD_CONSTRAINT_CONCENTRIC,
    CAD_CONSTRAINT_COLLINEAR,
    CAD_CONSTRAINT_SYMMETRIC,
    CAD_CONSTRAINT_POINT_ON_OBJECT,
    CAD_CONSTRAINT_DISTANCE,
    CAD_CONSTRAINT_HORIZONTAL_DISTANCE,
    CAD_CONSTRAINT_VERTICAL_DISTANCE,
    CAD_CONSTRAINT_ANGLE,
    CAD_CONSTRAINT_RADIUS,
    CAD_CONSTRAINT_DIAMETER,
    CAD_CONSTRAINT_ARC_RADIUS,
} CadConstraintKind;

// Owns its arrays: cad_sketch_constraint_free / _copy.
typedef struct CadSketchConstraint {
    CadSketchId id /* default: CAD_NO_SKETCH_ID */;
    CadConstraintKind kind /* default: cad::ConstraintKind::Coincident */;
    CadInts points;
    CadInts entities;
    double value /* default: 0.0 */;
    // A reference dimension measures the sketch rather than constraining
    // it: it contributes no residual and no rank, and its value is
    // rewritten from the geometry after each solve.
    bool driving /* default: true */;
} CadSketchConstraint;

/** @brief HEAD's defaults: no id, a construction-free ccw Line of degree 3, no arrays. */
void cad_sketch_entity_init(CadSketchEntity *e);
void cad_sketch_entity_free(CadSketchEntity *e);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_sketch_entity_copy(CadSketchEntity *dst, const CadSketchEntity *src);
/** @brief HEAD's defaults: no id, a driving Coincident with value 0 and no references. */
void cad_sketch_constraint_init(CadSketchConstraint *c);
void cad_sketch_constraint_free(CadSketchConstraint *c);
void cad_sketch_constraint_copy(CadSketchConstraint *dst, const CadSketchConstraint *src);

// A stable name for each kind, for the Lua and agent-RPC surfaces and
// for anything that serialises a sketch. Kept next to the enum so that
// adding a kind without naming it is a compile error rather than a
// silently unreachable API.
const char *cad_constraint_kind_name(CadConstraintKind kind);
bool cad_constraint_kind_from_name(StrView name, CadConstraintKind *out);

const char *cad_sketch_entity_kind_name(CadSketchEntityKind kind);
const char *cad_sketch_status_name(int status);

typedef struct CadSketchPoints {
    CadSketchPoint *items;
    size_t len, cap;
} CadSketchPoints;
typedef struct CadSketchEntities {
    CadSketchEntity *items;
    size_t len, cap;
} CadSketchEntities;
typedef struct CadSketchConstraints {
    CadSketchConstraint *items;
    size_t len, cap;
} CadSketchConstraints;

// --- Profile extraction (Part D.4) -----------------------------------
//
// The closed regions the non-construction geometry divides the plane
// into, with nested regions reported as holes rather than as separate
// profiles. That distinction is the whole point: an extrude wants "the
// region between these curves", and a washer drawn as two circles is
// one profile with a hole, not two profiles.
//
// Entities bounding the outer loop and each hole, in traversal order,
// each with the parameter range of the piece used. An entity appears
// more than once when other curves cut it.
typedef struct CadSketchPiece {
    CadSketchId entity /* default: CAD_NO_SKETCH_ID */;
    double t0 /* default: 0.0 */;
    double t1 /* default: 1.0 */;
} CadSketchPiece;
typedef struct CadSketchPieces {
    CadSketchPiece *items;
    size_t len, cap;
} CadSketchPieces;
typedef struct CadSketchPieceLists {
    CadSketchPieces *items;
    size_t len, cap;
} CadSketchPieceLists;
typedef struct CadSketchProfile {
    CadSketchPieces outer;
    CadSketchPieceLists holes;
    // Signed area, holes subtracted.
    double area;
    CadVec2 interior;
} CadSketchProfile;
typedef struct CadSketchProfiles {
    CadSketchProfile *items;
    size_t len, cap;
} CadSketchProfiles;
/** @brief An empty profile (no pieces, zero area, interior at the origin). */
void cad_sketch_profile_init(CadSketchProfile *p);
void cad_sketch_profile_free(CadSketchProfile *p);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_sketch_profile_copy(CadSketchProfile *dst, const CadSketchProfile *src);
void cad_sketch_profiles_free(CadSketchProfiles *profiles);


// A sketch: a plane, points, entities, and the constraints between them.
// Ids are drawn from one counter (next_id) shared by all three tables.
typedef struct CadSketch {
    CadSketchPlane plane;
    CadSketchPoints points;
    CadSketchEntities entities;
    CadSketchConstraints constraints;
    // The sketch's anchor: a fixed point at the plane origin, created by
    // cad_sketch_init. Every sketch has one, because a sketch without one
    // is under-constrained by a rigid motion no matter what else is said
    // about it.
    CadSketchId origin;
    CadSketchId next_id;
} CadSketch;

/** @brief A sketch on the default plane holding only its origin point. */
void cad_sketch_init(CadSketch *s);
void cad_sketch_free(CadSketch *s);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_sketch_copy(CadSketch *dst, const CadSketch *src);

// --- Construction ---------------------------------------------------
CadSketchId cad_sketch_add_point(CadSketch *s, CadVec2 position, bool fixed);
CadSketchId cad_sketch_add_line(CadSketch *s, CadVec2 start, CadVec2 end, bool construction);
CadSketchId cad_sketch_add_line_from_points(CadSketch *s, CadSketchId start, CadSketchId end, bool construction);
// The arc through `start` and `end` about `centre`. The two endpoints
// are placed exactly on the circle of the larger of the two radii, so
// the internal ArcRadius constraint starts satisfied rather than
// having to pull the sketch straight on the first solve.
CadSketchId cad_sketch_add_arc(CadSketch *s, CadVec2 centre, CadVec2 start, CadVec2 end, bool ccw, bool construction);
CadSketchId cad_sketch_add_circle(CadSketch *s, CadVec2 centre, double radius, bool construction);
CadSketchId cad_sketch_add_ellipse(CadSketch *s, CadVec2 centre, double major, double minor, double rotation,
                                   bool construction);
CadSketchId cad_sketch_add_spline(CadSketch *s, const CadVec2 *control_points, size_t count, int degree,
                                  bool construction);

/** @brief Appends a deep copy of `constraint` under a fresh id. */
CadSketchId cad_sketch_add_constraint(CadSketch *s, const CadSketchConstraint *constraint);
CadSketchId cad_sketch_constrain(CadSketch *s, CadConstraintKind kind, const CadSketchId *points, size_t point_count,
                                 const CadSketchId *entities, size_t entity_count, double value);
bool cad_sketch_remove_constraint(CadSketch *s, CadSketchId id);
/**
 * Removes an entity, and with it the points listed in `orphans`.
 *
 * The caller decides which points die rather than this working it out,
 * because "used only by this entity" is a question about the whole
 * sketch and the answer differs depending on whether constraints
 * count as a use. Constraints naming any of them must already be
 * gone: the solver refuses to evaluate a sketch whose constraint
 * names geometry that is not there, so one stale reference would make
 * the whole sketch unsolvable rather than merely leaving a stray.
 */
bool cad_sketch_remove_entity(CadSketch *s, CadSketchId entity, const CadSketchId *orphans, size_t orphan_count);

// --- Access (NULL when the id is unknown) ---------------------------
const CadSketchPoint *cad_sketch_get_point(const CadSketch *s, CadSketchId id);
const CadSketchEntity *cad_sketch_get_entity(const CadSketch *s, CadSketchId id);
const CadSketchConstraint *cad_sketch_get_constraint(const CadSketch *s, CadSketchId id);

void cad_sketch_set_point_position(CadSketch *s, CadSketchId id, CadVec2 position);
void cad_sketch_set_point_fixed(CadSketch *s, CadSketchId id, bool fixed);
void cad_sketch_set_scalar_fixed(CadSketch *s, CadSketchId entity, int index, bool fixed);
bool cad_sketch_is_scalar_fixed(const CadSketch *s, CadSketchId entity, int index);

// --- Derived geometry ------------------------------------------------
//
// The entity as a curve in the sketch plane's own coordinates (a
// curve confined to z = 0, which is the p-curve convention Part B.2
// uses, so these go straight into a planar arrangement). False (and
// `out` untouched) for a Point, which is not a curve, and for a
// degenerate entity; otherwise `out` is a curve to cad_curve3_free.
bool cad_sketch_curve(const CadSketch *s, CadSketchId entity, CadCurve3 *out);
// The same curve in world space, on s->plane.
bool cad_sketch_world_curve(const CadSketch *s, CadSketchId entity, CadCurve3 *out);

// Where an entity's centre is, for the kinds that have one.
bool cad_sketch_centre_point(const CadSketch *s, CadSketchId entity, CadSketchId *out);
// The radius of a circle or an arc. (False for an arc with fewer than two
// points, which HEAD read past the end of its point list for.)
bool cad_sketch_radius(const CadSketch *s, CadSketchId entity, double *out);

// Replaces `out` (initialised, possibly holding profiles). Returns false
// with an explanation when the geometry cannot be arranged at all; an
// empty profile list with no error means the sketch has no closed
// region, which is a legitimate state to be in while drawing.
bool cad_sketch_extract_profiles(const CadSketch *s, CadSketchProfiles *out, Str *error);

#endif
