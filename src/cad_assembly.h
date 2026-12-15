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

#ifdef __cplusplus
extern "C" {
#endif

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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The value types keep HEAD's members and convert per call. Assembly
// holds a CadAssembly that does the work, plus C++ mirrors of its parts
// (a C++ Model each, and the shared tree/sub-assembly), instances and
// mates. The instances and mates are handed out by reference and edited
// in place, so the mirrors are the master copy: they are written into the
// C assembly (and every sub-assembly's) before each call that reads them
// and read back after. A tree part's C side rebuilds through the C++
// FeatureTree (FeatureTree::Rebuild), whose C tree it then reads.
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "base/cxx_shim.h"
#include "cad_pattern.h"

namespace cad {

// --- Rotations ---------------------------------------------------------

struct Quatd {
    double w = 1.0, x = 0.0, y = 0.0, z = 0.0;

    static Quatd FromAxisAngle(const Vec3d &axis, double angle) { return From(cad_quat_from_axis_angle(ToC(axis), angle)); }
    // The rotation taking `from` to `to`, by the shortest path.
    static Quatd Between(const Vec3d &from, const Vec3d &to) { return From(cad_quat_between(ToC(from), ToC(to))); }
    Quatd Normalized() const { return From(cad_quat_normalized(C())); }
    Quatd Conjugate() const { return Quatd{w, -x, -y, -z}; }
    Vec3d Rotate(const Vec3d &v) const { return FromC(cad_quat_rotate(C(), ToC(v))); }
    Quatd operator*(const Quatd &o) const { return From(cad_quat_mul(C(), o.C())); }
    double Norm() const { return cad_quat_norm(C()); }

    CadQuat C() const { return CadQuat{w, x, y, z}; }
    static Quatd From(const CadQuat &q) { return Quatd{q.w, q.x, q.y, q.z}; }
};

struct Placement {
    Vec3d position;
    Quatd rotation;

    Vec3d Apply(const Vec3d &point) const {
        const CadPlacement p = C();
        return FromC(cad_placement_apply(&p, ToC(point)));
    }
    Vec3d ApplyDirection(const Vec3d &direction) const {
        const CadPlacement p = C();
        return FromC(cad_placement_apply_direction(&p, ToC(direction)));
    }
    Mat4d ToMatrix() const {
        const CadPlacement p = C();
        return pattern_detail::FromC(cad_placement_to_matrix(&p));
    }

    CadPlacement C() const { return CadPlacement{ToC(position), rotation.C()}; }
    static Placement From(const CadPlacement &p) { return Placement{FromC(p.position), Quatd::From(p.rotation)}; }
};

// --- Datums ------------------------------------------------------------

enum class DatumKind { Point, Axis, Plane };

struct Datum {
    DatumKind kind = DatumKind::Plane;
    Vec3d origin;
    Vec3d direction{0.0, 0.0, 1.0};
    std::string name;
};

enum class MateKind {
    Coincident,
    Offset,
    Concentric,
    Parallel,
    Angle,
    PointOnPoint,
    Distance,
};

struct MateEnd {
    int instance = -1;
    Datum datum;
    bool named = false;
    EntityName source;
    bool source_is_edge = false;
};

struct Mate {
    int id = -1;
    MateKind kind = MateKind::Coincident;
    std::string name;
    MateEnd a;
    MateEnd b;
    double value = 0.0;
    bool flip = false;
    bool suppressed = false;
};

struct AssemblyReport {
    bool ok = false;
    std::string error;
    int iterations = 0;
    double residual = 0.0;
    int degrees_of_freedom = 0;
    std::vector<int> unsatisfied;
    std::vector<int> lost;
};

namespace assembly_detail {
// Owned C copies (free with the matching cad_*_free), and back.
inline void ToC(const Datum &d, CadDatum *out) {
    out->kind = static_cast<CadDatumKind>(d.kind);
    out->origin = cad::ToC(d.origin);
    out->direction = cad::ToC(d.direction);
    out->name = str_from(mepc::sv(d.name));
}
inline Datum FromC(const CadDatum &c) {
    Datum d;
    d.kind = static_cast<DatumKind>(c.kind);
    d.origin = cad::FromC(c.origin);
    d.direction = cad::FromC(c.direction);
    d.name = mepc::to_std(c.name);
    return d;
}
inline void ToC(const MateEnd &e, CadMateEnd *out) {
    out->instance = e.instance;
    ToC(e.datum, &out->datum);
    out->named = e.named;
    cad_entity_name_copy(&out->source, &e.source);  // out->source may be uninitialised
    out->source_is_edge = e.source_is_edge;
}
inline MateEnd FromC(const CadMateEnd &c) {
    MateEnd e;
    e.instance = c.instance;
    e.datum = FromC(c.datum);
    e.named = c.named;
    e.source = c.source;
    e.source_is_edge = c.source_is_edge;
    return e;
}
inline void ToC(const Mate &m, CadMate *out) {
    out->id = m.id;
    out->kind = static_cast<CadMateKind>(m.kind);
    out->name = str_from(mepc::sv(m.name));
    ToC(m.a, &out->a);
    ToC(m.b, &out->b);
    out->value = m.value;
    out->flip = m.flip;
    out->suppressed = m.suppressed;
}
inline Mate FromC(const CadMate &c) {
    Mate m;
    m.id = c.id;
    m.kind = static_cast<MateKind>(c.kind);
    m.name = mepc::to_std(c.name);
    m.a = FromC(c.a);
    m.b = FromC(c.b);
    m.value = c.value;
    m.flip = c.flip;
    m.suppressed = c.suppressed;
    return m;
}
inline AssemblyReport TakeReport(CadAssemblyReport &c) {
    AssemblyReport r;
    r.ok = c.ok;
    r.error = mepc::to_std(c.error);
    r.iterations = c.iterations;
    r.residual = c.residual;
    r.degrees_of_freedom = c.degrees_of_freedom;
    r.unsatisfied.assign(c.unsatisfied.items, c.unsatisfied.items + c.unsatisfied.len);
    r.lost.assign(c.lost.items, c.lost.items + c.lost.len);
    cad_assembly_report_free(&c);
    return r;
}
// A datum function: `out` converted in, called, and converted back.
template <class F>
bool WithDatum(Datum *out, std::string *error, F call) {
    CadDatum c;
    ToC(*out, &c);
    const bool ok = feature_detail::WithError(error, [&](Str *e) { return call(&c, e); });
    *out = FromC(c);
    cad_datum_free(&c);
    return ok;
}
}  // namespace assembly_detail

inline bool DatumFromFace(const Model &model, EntityId face, Datum *out, std::string *error) {
    const ModelCView view(model);
    return assembly_detail::WithDatum(out, error, [&](CadDatum *d, Str *e) { return cad_datum_from_face(view.get(), face, d, e); });
}
inline bool DatumFromEdge(const Model &model, EntityId edge, Datum *out, std::string *error) {
    const ModelCView view(model);
    return assembly_detail::WithDatum(out, error, [&](CadDatum *d, Str *e) { return cad_datum_from_edge(view.get(), edge, d, e); });
}
inline bool DatumFromVertex(const Model &model, EntityId vertex, Datum *out, std::string *error) {
    const ModelCView view(model);
    return assembly_detail::WithDatum(out, error,
                                      [&](CadDatum *d, Str *e) { return cad_datum_from_vertex(view.get(), vertex, d, e); });
}
inline bool OffsetDatumPlane(const Datum &plane, double distance, Datum *out, std::string *error) {
    CadDatum p;
    assembly_detail::ToC(plane, &p);
    const bool ok = assembly_detail::WithDatum(out, error, [&](CadDatum *d, Str *e) { return cad_offset_datum_plane(&p, distance, d, e); });
    cad_datum_free(&p);
    return ok;
}
inline bool DatumPlaneThroughPoints(const Vec3d &a, const Vec3d &b, const Vec3d &c, Datum *out, std::string *error) {
    return assembly_detail::WithDatum(out, error, [&](CadDatum *d, Str *e) {
        return cad_datum_plane_through_points(ToC(a), ToC(b), ToC(c), d, e);
    });
}
inline bool DatumAxisFromPlanes(const Datum &a, const Datum &b, Datum *out, std::string *error) {
    CadDatum ca, cb;
    assembly_detail::ToC(a, &ca);
    assembly_detail::ToC(b, &cb);
    const bool ok = assembly_detail::WithDatum(out, error, [&](CadDatum *d, Str *e) { return cad_datum_axis_from_planes(&ca, &cb, d, e); });
    cad_datum_free(&ca);
    cad_datum_free(&cb);
    return ok;
}
inline bool DatumPointFromAxisAndPlane(const Datum &axis, const Datum &plane, Datum *out, std::string *error) {
    CadDatum ca, cp;
    assembly_detail::ToC(axis, &ca);
    assembly_detail::ToC(plane, &cp);
    const bool ok = assembly_detail::WithDatum(out, error, [&](CadDatum *d, Str *e) {
        return cad_datum_point_from_axis_and_plane(&ca, &cp, d, e);
    });
    cad_datum_free(&ca);
    cad_datum_free(&cp);
    return ok;
}
inline Datum PlaceDatum(const Datum &datum, const Placement &placement) {
    CadDatum c, out;
    assembly_detail::ToC(datum, &c);
    const CadPlacement p = placement.C();
    cad_place_datum(&c, &p, &out);
    Datum d = assembly_detail::FromC(out);
    cad_datum_free(&c);
    cad_datum_free(&out);
    return d;
}

inline bool CaptureMateEnd(const Model &model, EntityId face_or_edge, bool is_edge, int instance, int generating_feature,
                           const std::string &role, MateEnd *out, std::string *error) {
    const ModelCView view(model);
    CadMateEnd c;
    assembly_detail::ToC(*out, &c);
    const bool ok = feature_detail::WithError(error, [&](Str *e) {
        return cad_capture_mate_end(view.get(), face_or_edge, is_edge, instance, generating_feature, mepc::sv(role), &c, e);
    });
    *out = assembly_detail::FromC(c);
    cad_mate_end_free(&c);
    return ok;
}

// --- The assembly (see the C functions) ---------------------------------

class Assembly {
public:
    struct Part {
        std::string name;
        Model model;
        EntityId body = kNoEntity;
        std::shared_ptr<FeatureTree> tree;
        std::shared_ptr<Assembly> sub;
    };
    struct Instance {
        int id = -1;
        int part = -1;
        std::string name;
        Placement placement;
        bool grounded = false;
    };

    Assembly() { cad_assembly_init(&c_); }
    Assembly(const Assembly &o) : parts_(o.parts_), instances_(o.instances_), mates_(o.mates_) {
        cad_assembly_copy(&c_, &o.c_);
    }
    Assembly(Assembly &&o) noexcept
        : parts_(std::move(o.parts_)), instances_(std::move(o.instances_)), mates_(std::move(o.mates_)), c_(o.c_) {
        cad_assembly_init(&o.c_);
    }
    Assembly &operator=(const Assembly &o) {
        if (this != &o) {
            CadAssembly copy;
            cad_assembly_copy(&copy, &o.c_);
            cad_assembly_free(&c_);
            c_ = copy;
            parts_ = o.parts_;
            instances_ = o.instances_;
            mates_ = o.mates_;
        }
        return *this;
    }
    Assembly &operator=(Assembly &&o) noexcept {
        if (this != &o) {
            cad_assembly_free(&c_);
            c_ = o.c_;
            cad_assembly_init(&o.c_);
            parts_ = std::move(o.parts_);
            instances_ = std::move(o.instances_);
            mates_ = std::move(o.mates_);
        }
        return *this;
    }
    ~Assembly() { cad_assembly_free(&c_); }

    int AddPart(Model model, EntityId body, const std::string &name) {
        {
            const ModelCView view(model);
            cad_assembly_add_part(&c_, view.get(), body, mepc::sv(name));
        }
        Part part;
        part.name = name;
        part.model = std::move(model);
        part.body = body;
        parts_.push_back(std::move(part));
        return static_cast<int>(parts_.size()) - 1;
    }
    int AddPartFromTree(std::shared_ptr<FeatureTree> tree, const std::string &name) {
        Part part;
        part.name = name;
        part.tree = std::move(tree);
        FeatureTree *t = part.tree.get();
        parts_.push_back(std::move(part));
        WriteIn();
        const int id = cad_assembly_add_part_from_tree(&c_, t != nullptr ? const_cast<CadFeatureTree *>(t->c()) : nullptr,
                                                      t != nullptr ? RebuildTree : nullptr, t, mepc::sv(name));
        ReadOut(true);
        return id;
    }
    int AddSubAssembly(std::shared_ptr<Assembly> assembly, const std::string &name) {
        cad_assembly_add_sub_assembly(&c_, assembly != nullptr ? &assembly->c_ : nullptr, mepc::sv(name));
        Part part;
        part.name = name;
        part.sub = std::move(assembly);
        parts_.push_back(std::move(part));
        return static_cast<int>(parts_.size()) - 1;
    }
    int AddInstance(int part, const std::string &name, const Placement &at = {}, bool grounded = false) {
        SyncIds();
        const CadPlacement p = at.C();
        const int id = cad_assembly_add_instance(&c_, part, mepc::sv(name), &p, grounded);
        instances_.push_back(InstanceFromC(c_.instances.items[c_.instances.len - 1]));
        return id;
    }
    int AddMate(const Mate &mate) {
        SyncIds();
        CadMate c;
        assembly_detail::ToC(mate, &c);
        const int id = cad_assembly_add_mate(&c_, &c);
        cad_mate_free(&c);
        mates_.push_back(mate);
        mates_.back().id = id;
        return id;
    }
    bool RemoveMate(int id) {
        SyncIds();
        const CadMate *m = cad_assembly_mate(&c_, id);
        if (m == nullptr) return false;
        const std::ptrdiff_t at = m - c_.mates.items;
        cad_assembly_remove_mate(&c_, id);
        mates_.erase(mates_.begin() + at);
        return true;
    }

    const Part *GetPart(int id) const {
        if (id < 0 || id >= static_cast<int>(parts_.size())) return nullptr;
        return &parts_[static_cast<std::size_t>(id)];
    }
    const Instance *GetInstance(int id) const {
        for (const Instance &instance : instances_) {
            if (instance.id == id) return &instance;
        }
        return nullptr;
    }
    Instance *GetInstanceMutable(int id) {
        for (Instance &instance : instances_) {
            if (instance.id == id) return &instance;
        }
        return nullptr;
    }
    const Mate *GetMate(int id) const {
        for (const Mate &mate : mates_) {
            if (mate.id == id) return &mate;
        }
        return nullptr;
    }
    Mate *GetMateMutable(int id) {
        for (Mate &mate : mates_) {
            if (mate.id == id) return &mate;
        }
        return nullptr;
    }
    const std::vector<Instance> &Instances() const { return instances_; }
    const std::vector<Mate> &Mates() const { return mates_; }

    bool RebuildParts(std::vector<int> *lost, std::string *error) {
        WriteIn();
        CadInts l{nullptr, 0, 0};
        const bool ok = feature_detail::WithError(error, [&](Str *e) { return cad_assembly_rebuild_parts(&c_, &l, e); });
        lost->assign(l.items, l.items + l.len);
        std::free(l.items);
        ReadOut(true);
        return ok;
    }
    bool ResolveNamedMates(std::vector<int> *lost, std::string *error) {
        WriteIn();
        CadInts l{nullptr, 0, 0};
        const bool ok = feature_detail::WithError(error, [&](Str *e) { return cad_assembly_resolve_named_mates(&c_, &l, e); });
        lost->assign(l.items, l.items + l.len);
        std::free(l.items);
        ReadOut(false);
        return ok;
    }
    bool Solve(AssemblyReport *report) {
        WriteIn();
        CadAssemblyReport r;
        cad_assembly_report_init(&r);
        const bool ok = cad_assembly_solve(&c_, &r);
        *report = assembly_detail::TakeReport(r);
        ReadOut(false);
        return ok;
    }
    bool Flatten(Model *out, std::vector<EntityId> *out_bodies, std::string *error) const {
        const_cast<Assembly *>(this)->WriteIn();
        CadModel m;
        cad_model_init(&m);
        CadEntityIds bodies{nullptr, 0, 0};
        const bool ok = feature_detail::WithError(error, [&](Str *e) { return cad_assembly_flatten(&c_, &m, &bodies, e); });
        *out = feature_detail::ModelFromC(m);
        cad_model_free(&m);
        out_bodies->assign(bodies.items, bodies.items + bodies.len);
        std::free(bodies.items);
        return ok;
    }
    bool SolveDeep(AssemblyReport *report) {
        WriteIn();
        CadAssemblyReport r;
        cad_assembly_report_init(&r);
        const bool ok = cad_assembly_solve_deep(&c_, &r);
        *report = assembly_detail::TakeReport(r);
        ReadOut(false);
        return ok;
    }

    // The C assembly (its instances and mates are written from the
    // mirrors before each call that reads them).
    const CadAssembly *c() const { return &c_; }

private:
    static bool RebuildTree(void *ctx, Str *error) {
        std::string why;
        const bool ok = static_cast<FeatureTree *>(ctx)->Rebuild(&why);
        str_set(error, mepc::sv(why));
        return ok;
    }
    static Instance InstanceFromC(const CadAssemblyInstance &c) {
        Instance i;
        i.id = c.id;
        i.part = c.part;
        i.name = mepc::to_std(c.name);
        i.placement = Placement::From(c.placement);
        i.grounded = c.grounded;
        return i;
    }
    // A caller may have changed an instance's or a mate's id in place.
    void SyncIds() {
        for (std::size_t i = 0; i < instances_.size(); ++i) c_.instances.items[i].id = instances_[i].id;
        for (std::size_t i = 0; i < mates_.size(); ++i) c_.mates.items[i].id = mates_[i].id;
    }
    // The mirrors into the C assembly, sub-assemblies included.
    void WriteIn() {
        for (std::size_t i = 0; i < instances_.size(); ++i) {
            CadAssemblyInstance &c = c_.instances.items[i];
            const Instance &m = instances_[i];
            c.id = m.id;
            c.part = m.part;
            str_set(&c.name, mepc::sv(m.name));
            c.placement = m.placement.C();
            c.grounded = m.grounded;
        }
        for (std::size_t i = 0; i < mates_.size(); ++i) {
            cad_mate_free(&c_.mates.items[i]);
            assembly_detail::ToC(mates_[i], &c_.mates.items[i]);
        }
        for (Part &part : parts_) {
            if (part.sub != nullptr) part.sub->WriteIn();
        }
    }
    // And back; `models` also takes the tree parts' rebuilt models.
    void ReadOut(bool models) {
        for (std::size_t i = 0; i < instances_.size(); ++i) instances_[i].placement = Placement::From(c_.instances.items[i].placement);
        for (std::size_t i = 0; i < mates_.size(); ++i) {
            mates_[i].a.datum = assembly_detail::FromC(c_.mates.items[i].a.datum);
            mates_[i].b.datum = assembly_detail::FromC(c_.mates.items[i].b.datum);
        }
        if (models) {
            for (std::size_t i = 0; i < parts_.size(); ++i) {
                if (parts_[i].tree == nullptr) continue;
                parts_[i].model = feature_detail::ModelFromC(c_.parts.items[i].model);
                parts_[i].body = c_.parts.items[i].body;
            }
        }
        for (Part &part : parts_) {
            if (part.sub != nullptr) part.sub->ReadOut(false);
        }
    }

    std::vector<Part> parts_;
    std::vector<Instance> instances_;
    std::vector<Mate> mates_;
    // Mutable only for Flatten's write-in of the mirrors.
    mutable CadAssembly c_;
};

}  // namespace cad
#endif

#endif  // MEP_CAD_ASSEMBLY_H
