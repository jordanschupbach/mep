#ifndef MEP_CAD_ASSEMBLY_H
#define MEP_CAD_ASSEMBLY_H

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "cad_feature.h"
#include "cad_math.h"
#include "cad_naming.h"
#include "cad_topology.h"

// Datums and assemblies (plans/CAD_FEM_PLAN.md Part E.6).
//
// A DATUM IS A PIECE OF GEOMETRY WITH NO MATERIAL: a point, an axis or a
// plane, used to position things against. It is the same three kinds
// whatever it was made from -- the axis of a hole, the plane a face lies
// in, the line where two planes meet -- and reducing every reference to
// one of those three is what stops the mate solver below from needing to
// know anything about B-reps.
//
// AN ASSEMBLY IS INSTANCES AND MATES. Each instance is a part placed
// somewhere; each mate is a condition between a datum on one instance and
// a datum on another. Solving is finding placements that satisfy the
// mates, which is a least-squares problem in exactly the way Part D.2's
// sketches are -- and it is solved by the same machinery: forward-mode
// dual numbers for exact Jacobians (cad_dual.h, extracted from D.2 for
// this), Levenberg-Marquardt to drive it, and the rank of the Jacobian to
// report how many degrees of freedom are left.
//
// WHAT IS DIFFERENT IN THREE DIMENSIONS is the rotation. A sketch point
// is two numbers and its derivative is trivial; a placement is six
// degrees of freedom of which three are angular, and how those three are
// written down decides whether the solver works. Euler angles lock;
// a rotation matrix is nine numbers with six constraints between them.
// This uses a quaternion: four numbers, one constraint, no singularity
// anywhere, and rotation by it is a polynomial -- so the dual arithmetic
// differentiates it exactly with no special cases. The one constraint,
// that it be a unit quaternion, is carried as an ordinary residual
// alongside the mates, which is also what makes the degree-of-freedom
// count come out right: seven parameters an instance, one of them spent
// on the gauge, leaves six.

// --- Rotations ---------------------------------------------------------

typedef struct CadQuat {
    double w, x, y, z;
} CadQuat;

#define CAD_QUAT_IDENTITY {1.0, 0.0, 0.0, 0.0}

CadQuat cad_quat_identity(void);
CadQuat cad_quat_from_axis_angle(CadVec3 axis, double angle);
// The rotation taking `from` to `to`, by the shortest path.
CadQuat cad_quat_between(CadVec3 from, CadVec3 to);
CadQuat cad_quat_normalized(CadQuat q);
CadQuat cad_quat_conjugate(CadQuat q);
CadVec3 cad_quat_rotate(CadQuat q, CadVec3 v);
CadQuat cad_quat_mul(CadQuat a, CadQuat b);
double cad_quat_norm(CadQuat q);

typedef struct CadPlacement {
    CadVec3 position;
    CadQuat rotation;
} CadPlacement;

#define CAD_PLACEMENT_INIT {{0.0, 0.0, 0.0}, CAD_QUAT_IDENTITY}

CadVec3 cad_placement_apply(const CadPlacement *p, CadVec3 point);
CadVec3 cad_placement_apply_direction(const CadPlacement *p, CadVec3 direction);
CadMat4 cad_placement_to_matrix(const CadPlacement *p);

// --- Datums ------------------------------------------------------------

typedef enum CadDatumKind { CAD_DATUM_POINT, CAD_DATUM_AXIS, CAD_DATUM_PLANE } CadDatumKind;

// Owns its name: cad_datum_free.
typedef struct CadDatum {
    CadDatumKind kind;
    // A point on it. For a Point that is the whole story.
    CadVec3 origin;
    // The axis's direction, or the plane's normal. Unit. Unused for a
    // Point, where it is left as whatever it was.
    CadVec3 direction;
    Str name;
} CadDatum;

/** @brief The defaults: an unnamed plane through the origin with normal +z. */
void cad_datum_init(CadDatum *d);
void cad_datum_free(CadDatum *d);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_datum_copy(CadDatum *dst, const CadDatum *src);

// Each of these clears `error` first and, on success, sets the fields of
// the (initialised) `out` it makes -- a Point leaves `direction` alone --
// replacing its name. On failure `out` is untouched.

// A planar face gives a Plane whose normal is the face's *outward* one;
// a cylindrical face gives its Axis.
bool cad_datum_from_face(const CadModel *model, CadEntityId face, CadDatum *out, Str *error);
// A straight edge gives an Axis along it; a circular one gives the Axis
// through its centre, which is what a bolt hole's rim is usually meant
// to stand for.
bool cad_datum_from_edge(const CadModel *model, CadEntityId edge, CadDatum *out, Str *error);
bool cad_datum_from_vertex(const CadModel *model, CadEntityId vertex, CadDatum *out, Str *error);

// A plane moved along its own normal (`out` becomes a copy of `plane`
// with the origin moved; it may be `plane` itself).
bool cad_offset_datum_plane(const CadDatum *plane, double distance, CadDatum *out, Str *error);
bool cad_datum_plane_through_points(CadVec3 a, CadVec3 b, CadVec3 c, CadDatum *out, Str *error);
// The line where two planes meet.
bool cad_datum_axis_from_planes(const CadDatum *a, const CadDatum *b, CadDatum *out, Str *error);
// The point where an axis meets a plane.
bool cad_datum_point_from_axis_and_plane(const CadDatum *axis, const CadDatum *plane, CadDatum *out, Str *error);

// The same datum seen from the assembly rather than from its part. `out`
// is initialised here.
void cad_place_datum(const CadDatum *datum, const CadPlacement *placement, CadDatum *out);

// --- Mates -------------------------------------------------------------

typedef enum CadMateKind {
    // Two planes flush and facing each other. Removes three degrees of
    // freedom: two angular and one along the shared normal.
    CAD_MATE_COINCIDENT,
    // The same, held a distance apart along the first plane's normal.
    CAD_MATE_OFFSET,
    // Two axes collinear, either way round -- a pin in a hole. Removes
    // four: two angular and two across the axis.
    CAD_MATE_CONCENTRIC,
    // Two directions parallel, either way round. Removes two.
    CAD_MATE_PARALLEL,
    // A fixed angle between two directions. Removes one.
    CAD_MATE_ANGLE,
    // Two points together. Removes three.
    CAD_MATE_POINT_ON_POINT,
    // Two points a fixed distance apart. Removes one.
    CAD_MATE_DISTANCE,
} CadMateKind;

// Owns its datum and source: cad_mate_end_free.
typedef struct CadMateEnd {
    int instance;
    // In the part's own coordinates, so it survives the instance moving.
    CadDatum datum;

    // WHERE THE DATUM CAME FROM, so that it survives the part being
    // *rebuilt* as well -- which moving does not cover and is the harder
    // half. A mate that remembers only "the plane z = 1" is wrong the
    // moment the plate is thickened; one that remembers "the face this
    // names" is still right, and Part B.4 is what turns that name back
    // into a face. When the name cannot be honoured the mate is reported
    // rather than quietly left pointing at stale geometry.
    bool named;
    CadEntityName source;
    // Which face or edge of the part the name refers to. A face gives a
    // plane or a cylinder's axis; an edge gives its line or its circle's
    // axis. See cad_datum_from_face and cad_datum_from_edge.
    bool source_is_edge;
} CadMateEnd;

/** @brief The defaults: no instance, a default datum, unnamed. */
void cad_mate_end_init(CadMateEnd *e);
void cad_mate_end_free(CadMateEnd *e);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_mate_end_copy(CadMateEnd *dst, const CadMateEnd *src);

// Records where a datum came from, so the mate can find it again after
// the part it belongs to has been rebuilt. Clears `error` first; `out`
// (initialised) is left alone on failure.
bool cad_capture_mate_end(const CadModel *model, CadEntityId face_or_edge, bool is_edge, int instance,
                          int generating_feature, StrView role, CadMateEnd *out, Str *error);

// Owns its name and ends: cad_mate_free.
typedef struct CadMate {
    int id;
    CadMateKind kind;
    Str name;
    CadMateEnd a;
    CadMateEnd b;
    // The offset for Offset, the angle in radians for Angle, the distance
    // for Distance. Ignored otherwise.
    double value;
    // Faces flush the *same* way round rather than facing each other.
    bool flip;
    bool suppressed;
} CadMate;

/** @brief The defaults: no id, an unnamed Coincident mate of 0 between default ends. */
void cad_mate_init(CadMate *m);
void cad_mate_free(CadMate *m);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_mate_copy(CadMate *dst, const CadMate *src);

typedef struct CadMates {
    CadMate *items;
    size_t len, cap;
} CadMates;

// --- The assembly -------------------------------------------------------

// Owns `error` and the two lists: cad_assembly_report_free.
typedef struct CadAssemblyReport {
    bool ok;
    Str error;
    int iterations;
    double residual;
    // How much freedom the assembly has left. Zero means every instance
    // is pinned down; a positive number is not an error -- a hinge is
    // supposed to have one -- but it is the thing a user wants told.
    int degrees_of_freedom;
    // Mates that are still not satisfied once the solve has stopped.
    // Over-constraining an assembly consistently is harmless and leaves
    // this empty; over-constraining it inconsistently is what fills it,
    // and naming which mates disagree is the only useful thing to say.
    CadInts unsatisfied;
    // Mates whose geometry could not be found again after a rebuild.
    // Separate from `unsatisfied` because they are a different problem
    // with a different fix: one means the assembly is contradictory, the
    // other that a mate is pointing at something that is no longer there.
    CadInts lost;
} CadAssemblyReport;

void cad_assembly_report_init(CadAssemblyReport *r);
void cad_assembly_report_free(CadAssemblyReport *r);

typedef struct CadAssembly CadAssembly;

/** @brief Rebuilds a part's feature tree its owner's way, leaving the reason in `error` on failure. */
typedef bool (*CadAssemblyRebuildFn)(void *ctx, Str *error);

// Owns its name and model.
typedef struct CadAssemblyPart {
    Str name;
    // A part is one of three things, and the first two are the same
    // thing at different stages of its life: a finished body, or the
    // feature tree that produces one. Holding the tree is what makes
    // an assembly parametric all the way down -- change a dimension,
    // rebuild, and the mates re-find their faces by name.
    CadModel model;
    CadEntityId body;
    // Borrowed: whoever added the part keeps the tree alive (and may
    // change it and call cad_assembly_rebuild_parts). `rebuild`, when
    // set, rebuilds it instead of cad_feature_tree_rebuild -- for an
    // owner that keeps the tree's features somewhere of its own.
    CadFeatureTree *tree;
    CadAssemblyRebuildFn rebuild;
    void *rebuild_ctx;
    // ...or another assembly (borrowed the same way), used rigidly: its
    // own mates are solved within it, and from outside it moves as one
    // piece. That is the usual meaning of a sub-assembly and it is what
    // makes a large assembly tractable, since the parameters the outer
    // solve carries are six per sub-assembly rather than six per part in
    // it.
    CadAssembly *sub;
} CadAssemblyPart;

typedef struct CadAssemblyParts {
    CadAssemblyPart *items;
    size_t len, cap;
} CadAssemblyParts;

// Owns its name.
typedef struct CadAssemblyInstance {
    int id;
    int part;
    Str name;
    CadPlacement placement;
    // A grounded instance does not move. An assembly needs at least
    // one, for the same reason a sketch needs a fixed point: without
    // it every solution is a whole family, related by moving the
    // entire assembly at once.
    bool grounded;
} CadAssemblyInstance;

typedef struct CadAssemblyInstances {
    CadAssemblyInstance *items;
    size_t len, cap;
} CadAssemblyInstances;

struct CadAssembly {
    CadAssemblyParts parts;
    CadAssemblyInstances instances;
    CadMates mates;
    int next_instance;
    int next_mate;
};

void cad_assembly_init(CadAssembly *a);
void cad_assembly_free(CadAssembly *a);
/** @brief A deep copy of `src` into `dst` (initialised here); trees and sub-assemblies stay shared. */
void cad_assembly_copy(CadAssembly *dst, const CadAssembly *src);

// Each returns the new part's index. The model is copied.
int cad_assembly_add_part(CadAssembly *a, const CadModel *model, CadEntityId body, StrView name);
// A part that is rebuilt from its feature tree (see CadAssemblyPart:
// `rebuild` may be NULL). It is evaluated once now -- every tree part
// is rebuilt and the named mates re-resolved -- so that an instance of
// it has geometry before anything asks.
int cad_assembly_add_part_from_tree(CadAssembly *a, CadFeatureTree *tree, CadAssemblyRebuildFn rebuild,
                                    void *rebuild_ctx, StrView name);
// A sub-assembly, placed as one rigid piece.
int cad_assembly_add_sub_assembly(CadAssembly *a, CadAssembly *sub, StrView name);
// Returns the new instance's id. The rotation is normalised.
int cad_assembly_add_instance(CadAssembly *a, int part, StrView name, const CadPlacement *at, bool grounded);
// Adds a copy of `mate` under the next id and returns that id.
int cad_assembly_add_mate(CadAssembly *a, const CadMate *mate);
bool cad_assembly_remove_mate(CadAssembly *a, int id);

// NULL when there is no such part/instance/mate. Pointers last until the
// next addition or removal.
const CadAssemblyPart *cad_assembly_part(const CadAssembly *a, int id);
CadAssemblyInstance *cad_assembly_instance(const CadAssembly *a, int id);
CadMate *cad_assembly_mate(const CadAssembly *a, int id);

// Replays every feature-tree-backed part and re-resolves the mates
// that remember where their datums came from. Any mate whose geometry
// has gone is listed in `lost` and left alone, so the rest of the
// assembly still solves and the user is told which references broke
// rather than which assembly did. `lost` and `error` are cleared first.
bool cad_assembly_rebuild_parts(CadAssembly *a, CadInts *lost, Str *error);

// Re-resolves the named mates against the parts as they are now,
// without rebuilding anything. Called for you by
// cad_assembly_rebuild_parts.
bool cad_assembly_resolve_named_mates(CadAssembly *a, CadInts *lost, Str *error);

// Finds placements satisfying the mates, starting from wherever the
// instances are now -- so a good initial guess helps, and a solved
// assembly re-solves immediately after a dimension changes. `report`
// (initialised) is reset first.
bool cad_assembly_solve(CadAssembly *a, CadAssemblyReport *report);

// Every instance placed, in one model, with sub-assemblies unpacked
// all the way down. This is what gets tessellated, rendered, or
// handed to a mesher. `out` (owned) is emptied first and `out_bodies`
// cleared.
bool cad_assembly_flatten(const CadAssembly *a, CadModel *out, CadEntityIds *out_bodies, Str *error);

// Solves this assembly and every sub-assembly under it, innermost
// first -- which is the order that means anything, since a
// sub-assembly is rigid from outside and its shape has to be settled
// before it can be placed.
bool cad_assembly_solve_deep(CadAssembly *a, CadAssemblyReport *report);

#endif  // MEP_CAD_ASSEMBLY_H
