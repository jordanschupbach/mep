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
// One set of element structs for both languages (C_MIGRATION_PLAN.md,
// the shared-struct pattern of sheet_doc.h). The editor, the agent RPC
// and the document layer hold sketch points, entities and constraints
// and edit them in place, field by field (`entity->points[1] = id`,
// `constraint.points = {a, b}`), so CadSketchPoint/CadSketchEntity/
// CadSketchConstraint *are* the C++ SketchPoint/SketchEntity/
// SketchConstraint. What differs per language is how a field is spelled
// (CAD_SKETCH_FIELD): C sees CadInts/CadDoubles/CadBools/CadVec2/C enums,
// C++ sees layout-identical value types with a std::vector-shaped
// interface (cad_cxx:: below) and HEAD's enum classes, and C++ gets
// HEAD's default member values (CAD_SKETCH_INIT). Copying the storage
// out into C views per call was the alternative and was rejected: every
// Add* would then copy the whole sketch (HEAD's are amortised O(1)), and
// std::vector<bool> scalar_fixed cannot be borrowed at all.
//
// The plane, the sketch itself and its profiles are shared structs too:
// cad::SketchPlane is CadSketchPlane (its face a CadEntityName, which is
// cad::EntityName), cad::Sketch is CadSketch with HEAD's member functions
// declared in it (C++ only) and defined in the shim at the bottom, and
// cad::Sketch::Profile is CadSketchProfile.

#ifdef __cplusplus
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include "base/mem.h"

namespace cad {

enum class SketchEntityKind {
    Point,
    Line,
    Arc,
    Circle,
    Ellipse,
    Spline,
};

// A sketch: a plane, points, entities, and the constraints between them.
// The constraints live here rather than in cad_constraint.h because they
// are part of the document; cad_constraint.h holds the solver that reads
// them.
enum class ConstraintKind {
    // Geometric.
    Coincident,      // points[0] == points[1]
    Horizontal,      // points[0], points[1] share a y   (or entities[0] is a line)
    Vertical,        // ... share an x
    Parallel,        // entities[0] || entities[1]        (lines)
    Perpendicular,   // entities[0] _|_ entities[1]       (lines)
    Tangent,         // line/circle, line/arc, circle/circle, circle/arc, arc/arc
    Equal,           // equal length (lines) or equal radius (circles and arcs)
    Concentric,      // entities share a centre
    Collinear,       // entities[1]'s endpoints lie on entities[0]'s line
    Symmetric,       // points[0], points[1] mirror across entities[0] (a line)
    PointOnObject,   // points[0] lies on entities[0]

    // Dimensional. `value` carries the dimension.
    Distance,
    HorizontalDistance,
    VerticalDistance,
    Angle,           // between two lines, in radians
    Radius,
    Diameter,

    // Internal, created automatically with an arc: its two endpoints stay
    // equidistant from its centre. See the note at the top of this file.
    ArcRadius,
};

}  // namespace cad

// Field types for the shared structs. Written to move to base/cxx_fields.h
// (as mep_cxx::PodVecField) when that lands; nothing here is sketch-specific.
namespace cad_cxx {

// A C {items, len, cap} array of a trivially copyable T (CadInts,
// CadDoubles, CadBools), read and written like a std::vector<T> and --
// unlike sheet_cxx::ListField -- a value type: copying deep-copies, and
// the destructor frees. The memory is xrealloc'd and free()d exactly as
// the C side's array_* macros do, so either language may grow or free a
// field the other filled.
template <class T> struct PodVecField {
    T *items;
    size_t len;
    size_t cap;

    PodVecField() : items(nullptr), len(0), cap(0) {}
    PodVecField(std::initializer_list<T> l) : PodVecField() { assign(l.begin(), l.end()); }
    PodVecField(const std::vector<T> &v) : PodVecField() { assign(v.begin(), v.end()); }
    PodVecField(const PodVecField &o) : PodVecField() { assign(o.begin(), o.end()); }
    PodVecField(PodVecField &&o) noexcept : items(o.items), len(o.len), cap(o.cap) {
        o.items = nullptr;
        o.len = o.cap = 0;
    }
    ~PodVecField() { std::free(items); }
    PodVecField &operator=(const PodVecField &o) {
        if (this != &o) assign(o.begin(), o.end());
        return *this;
    }
    PodVecField &operator=(PodVecField &&o) noexcept {
        if (this != &o) {
            std::free(items);
            items = o.items;
            len = o.len;
            cap = o.cap;
            o.items = nullptr;
            o.len = o.cap = 0;
        }
        return *this;
    }
    PodVecField &operator=(std::initializer_list<T> l) {
        assign(l.begin(), l.end());
        return *this;
    }
    PodVecField &operator=(const std::vector<T> &v) {
        assign(v.begin(), v.end());
        return *this;
    }

    template <class It> void assign(It first, It last) {
        len = 0;
        for (; first != last; ++first) push_back(static_cast<T>(*first));
    }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    T &operator[](size_t i) { return items[i]; }
    const T &operator[](size_t i) const { return items[i]; }
    T *data() { return items; }
    const T *data() const { return items; }
    T *begin() { return items; }
    T *end() { return items + len; }
    const T *begin() const { return items; }
    const T *end() const { return items + len; }
    T &front() { return items[0]; }
    const T &front() const { return items[0]; }
    T &back() { return items[len - 1]; }
    const T &back() const { return items[len - 1]; }
    void reserve(size_t n) {
        if (n <= cap) return;
        items = static_cast<T *>(xrealloc(static_cast<void *>(items), n * sizeof(T)));
        cap = n;
    }
    void push_back(const T &v) {
        if (len == cap) {
            const T copy = v;  // v may live in this array
            reserve(cap ? cap * 2 : 4);
            items[len++] = copy;
            return;
        }
        items[len++] = v;
    }
    void pop_back() { len--; }
    void clear() { len = 0; }
    void resize(size_t n, const T &v = T()) {
        reserve(n);
        for (size_t i = len; i < n; i++) items[i] = v;
        len = n;
    }
    std::vector<T> vec() const { return std::vector<T>(begin(), end()); }
    operator std::vector<T>() const { return vec(); }
};
template <class T> bool operator==(const PodVecField<T> &a, const PodVecField<T> &b) {
    if (a.len != b.len) return false;
    for (size_t i = 0; i < a.len; i++)
        if (!(a.items[i] == b.items[i])) return false;
    return true;
}
template <class T> bool operator!=(const PodVecField<T> &a, const PodVecField<T> &b) { return !(a == b); }
template <class T> bool operator==(const PodVecField<T> &a, const std::vector<T> &b) {
    return a.len == b.size() && std::equal(a.begin(), a.end(), b.begin());
}
template <class T> bool operator==(const std::vector<T> &a, const PodVecField<T> &b) { return b == a; }

// A C {items, len, cap} array of structs, read like a const
// std::vector<T> (the sketch's own tables; the C side grows and frees
// them).
template <class T> struct ListView {
    T *items;
    size_t len;
    size_t cap;

    ListView() = delete;
    ListView(const ListView &) = delete;
    ListView &operator=(const ListView &) = delete;
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
    const T &operator[](size_t i) const { return items[i]; }
    const T *data() const { return items; }
    const T *begin() const { return items; }
    const T *end() const { return items + len; }
    const T &front() const { return items[0]; }
    const T &back() const { return items[len - 1]; }
};

}  // namespace cad_cxx

#define CAD_SKETCH_FIELD(cxx, c) cxx
#define CAD_SKETCH_INIT(...) = __VA_ARGS__
#else
#define CAD_SKETCH_FIELD(cxx, c) c
#define CAD_SKETCH_INIT(...)
#endif

#ifdef __cplusplus
extern "C" {
#endif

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
//
// C++ (cad::SketchPlane) sees the same struct with HEAD's Vec3d fields and
// default values, and the face's value semantics give it copy/move/
// destruction equivalent to cad_sketch_plane_copy/_free.
typedef struct CadSketchPlane {
    CAD_SKETCH_FIELD(cad::Vec3d, CadVec3) origin CAD_SKETCH_INIT({0.0, 0.0, 0.0});
    CAD_SKETCH_FIELD(cad::Vec3d, CadVec3) x_axis CAD_SKETCH_INIT({1.0, 0.0, 0.0});
    CAD_SKETCH_FIELD(cad::Vec3d, CadVec3) y_axis CAD_SKETCH_INIT({0.0, 1.0, 0.0});
    bool attached CAD_SKETCH_INIT(false);
    CadEntityName face;
    // How far along the face's normal the sketch plane sits. A sketch on
    // an offset plane is common enough (a boss standing off a face) that
    // it belongs here rather than being a separate datum.
    double offset CAD_SKETCH_INIT(0.0);
#ifdef __cplusplus
    cad::Vec3d Normal() const { return x_axis.Cross(y_axis).Normalized(); }
    cad::Vec3d ToWorld(const cad::Vec2d &p) const { return origin + x_axis * p.x + y_axis * p.y; }
    cad::Vec2d ToPlane(const cad::Vec3d &p) const {
        const cad::Vec3d d = p - origin;
        return cad::Vec2d{d.Dot(x_axis), d.Dot(y_axis)};
    }
#endif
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
    CadSketchId id CAD_SKETCH_INIT(CAD_NO_SKETCH_ID);
    CAD_SKETCH_FIELD(cad::Vec2d, CadVec2) position;
    // A fixed point contributes no parameters at all. That is how a
    // sketch is anchored: without at least one, every sketch is
    // under-constrained by the three degrees of freedom of a rigid
    // motion, and the solver would happily translate the whole thing.
    bool fixed CAD_SKETCH_INIT(false);
} CadSketchPoint;

// Owns its arrays: cad_sketch_entity_free / _copy (C++: value semantics).
typedef struct CadSketchEntity {
    CadSketchId id CAD_SKETCH_INIT(CAD_NO_SKETCH_ID);
    CAD_SKETCH_FIELD(cad::SketchEntityKind, CadSketchEntityKind) kind CAD_SKETCH_INIT(cad::SketchEntityKind::Line);
    // Construction geometry is real geometry that constraints may refer
    // to and that profile extraction ignores. A centreline is the obvious
    // case; so is a circle used only to keep three points concentric.
    bool construction CAD_SKETCH_INIT(false);

    // Point references. What they mean, by kind:
    //   Point    [p]
    //   Line     [start, end]
    //   Arc      [centre, start, end]
    //   Circle   [centre]
    //   Ellipse  [centre]
    //   Spline   [c0 .. cn]  (control points)
    CAD_SKETCH_FIELD(cad_cxx::PodVecField<CadSketchId>, CadInts) points;

    // Scalar degrees of freedom the entity owns itself. By kind:
    //   Circle   [radius]
    //   Ellipse  [major, minor, rotation]
    //   others   []
    CAD_SKETCH_FIELD(cad_cxx::PodVecField<double>, CadDoubles) scalars;
    // Which of them the solver may not move. Empty means none are fixed.
    // The same idea as a fixed point and needed for the same reason: an
    // ellipse's axes are unbounded parameters, and a sketch that says
    // only "this point is on that ellipse" lets the solver satisfy it by
    // shrinking the ellipse onto the point -- which it will, because that
    // is a perfectly good solution of the system as stated.
    CAD_SKETCH_FIELD(cad_cxx::PodVecField<bool>, CadBools) scalar_fixed;

    // An arc runs counter-clockwise from its start point to its end point
    // when true. Which of the two arcs between the endpoints is meant is
    // not derivable from the points, so it is stored.
    bool arc_ccw CAD_SKETCH_INIT(true);

    // Spline only.
    int degree CAD_SKETCH_INIT(3);
    CAD_SKETCH_FIELD(cad_cxx::PodVecField<double>, CadDoubles) knots;
} CadSketchEntity;

// The constraint kinds (C++: ConstraintKind, commented above).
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

// Owns its arrays: cad_sketch_constraint_free / _copy (C++: value semantics).
typedef struct CadSketchConstraint {
    CadSketchId id CAD_SKETCH_INIT(CAD_NO_SKETCH_ID);
    CAD_SKETCH_FIELD(cad::ConstraintKind, CadConstraintKind) kind CAD_SKETCH_INIT(cad::ConstraintKind::Coincident);
    CAD_SKETCH_FIELD(cad_cxx::PodVecField<CadSketchId>, CadInts) points;
    CAD_SKETCH_FIELD(cad_cxx::PodVecField<CadSketchId>, CadInts) entities;
    double value CAD_SKETCH_INIT(0.0);
    // A reference dimension measures the sketch rather than constraining
    // it: it contributes no residual and no rank, and its value is
    // rewritten from the geometry after each solve.
    bool driving CAD_SKETCH_INIT(true);
} CadSketchConstraint;

// (The element structs go by pointer: C++ sees them as non-trivial types,
// which a C function may not return by value.)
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
    CadSketchId entity CAD_SKETCH_INIT(CAD_NO_SKETCH_ID);
    double t0 CAD_SKETCH_INIT(0.0);
    double t1 CAD_SKETCH_INIT(1.0);
} CadSketchPiece;
typedef struct CadSketchPieces {
    CadSketchPiece *items;
    size_t len, cap;
} CadSketchPieces;
typedef struct CadSketchPieceLists {
    CadSketchPieces *items;
    size_t len, cap;
} CadSketchPieceLists;
// C++ (cad::Sketch::Profile) sees the same struct: `outer` and `holes`
// read like HEAD's std::vector<Piece> and std::vector<std::vector<Piece>>.
typedef struct CadSketchProfile {
    CAD_SKETCH_FIELD(mep_cxx::ListField<CadSketchPiece>, CadSketchPieces) outer;
    CAD_SKETCH_FIELD(mep_cxx::ListField<cad_cxx::PodVecField<CadSketchPiece>>, CadSketchPieceLists) holes;
    // Signed area, holes subtracted.
    double area;
    CAD_SKETCH_FIELD(cad::Vec2d, CadVec2) interior;
#ifdef __cplusplus
    using Piece = CadSketchPiece;
    CAD_VALUE_MEMBERS(CadSketchProfile)
#endif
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
#ifdef __cplusplus
    // C++: cad::Sketch is this struct. Value semantics through
    // cad_sketch_init/_copy/_free; the members are HEAD's Sketch API, each
    // running the C below (defined in the shim at the bottom).
    CAD_VALUE_MEMBERS(CadSketch)
    explicit CadSketch(const CadSketchPlane &plane);
    using Profile = CadSketchProfile;

    const CadSketchPlane &Plane() const { return plane; }
    CadSketchPlane &Plane() { return plane; }

    int AddPoint(const cad::Vec2d &position, bool fixed = false);
    int AddLine(const cad::Vec2d &start, const cad::Vec2d &end, bool construction = false);
    int AddLineFromPoints(int start, int end, bool construction = false);
    int AddArc(const cad::Vec2d &centre, const cad::Vec2d &start, const cad::Vec2d &end, bool ccw = true,
               bool construction = false);
    int AddCircle(const cad::Vec2d &centre, double radius, bool construction = false);
    int AddEllipse(const cad::Vec2d &centre, double major, double minor, double rotation, bool construction = false);
    int AddSpline(const std::vector<cad::Vec2d> &control_points, int degree = 3, bool construction = false);
    int AddConstraint(const CadSketchConstraint &constraint);
    int Constrain(cad::ConstraintKind kind, const std::vector<int> &point_ids, const std::vector<int> &entity_ids,
                  double value = 0.0);
    bool RemoveConstraint(int id);
    bool RemoveEntity(int entity, const std::vector<int> &orphans);

    const cad_cxx::ListView<CadSketchPoint> &Points() const {
        return reinterpret_cast<const cad_cxx::ListView<CadSketchPoint> &>(points);
    }
    const cad_cxx::ListView<CadSketchEntity> &Entities() const {
        return reinterpret_cast<const cad_cxx::ListView<CadSketchEntity> &>(entities);
    }
    const cad_cxx::ListView<CadSketchConstraint> &Constraints() const {
        return reinterpret_cast<const cad_cxx::ListView<CadSketchConstraint> &>(constraints);
    }
    const CadSketchPoint *GetPoint(int id) const;
    CadSketchPoint *GetPoint(int id);
    const CadSketchEntity *GetEntity(int id) const;
    CadSketchEntity *GetEntity(int id);
    const CadSketchConstraint *GetConstraint(int id) const;
    CadSketchConstraint *GetConstraint(int id);
    int Origin() const { return origin; }

    void SetPointPosition(int id, const cad::Vec2d &position);
    void SetPointFixed(int id, bool fixed);
    void SetScalarFixed(int entity, int index, bool fixed);
    bool IsScalarFixed(int entity, int index) const;

    std::shared_ptr<const cad::Curve3> Curve(int entity) const;
    std::shared_ptr<const cad::Curve3> WorldCurve(int entity) const;
    bool CentrePoint(int entity, int *out) const;
    bool Radius(int entity, double *out) const;

    bool ExtractProfiles(std::vector<Profile> *out, std::string *error) const;

    // For the document layer (Part F.1): restores the tables exactly, ids
    // included (see cad_doc).
    void Restore(const CadSketchPlane &with_plane, const std::vector<CadSketchPoint> &with_points,
                 const std::vector<CadSketchEntity> &with_entities,
                 const std::vector<CadSketchConstraint> &with_constraints, int with_origin, int with_next_id);
    int PeekNextId() const { return next_id; }

    // The C sketch: this struct.
    const CadSketch *c() const { return this; }
    CadSketch *c() { return this; }
#endif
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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// SketchPoint/SketchEntity/SketchConstraint/SketchPlane/Sketch/
// Sketch::Profile are the C structs above; the Sketch members run the C.
#include "base/cxx_shim.h"

static_assert(sizeof(cad_cxx::PodVecField<int>) == sizeof(CadInts), "PodVecField must match CadInts");
static_assert(sizeof(cad_cxx::PodVecField<double>) == sizeof(CadDoubles), "PodVecField must match CadDoubles");
static_assert(sizeof(cad_cxx::PodVecField<bool>) == sizeof(CadBools), "PodVecField must match CadBools");
static_assert(sizeof(cad_cxx::PodVecField<CadSketchPiece>) == sizeof(CadSketchPieces), "pieces must match");
static_assert(sizeof(mep_cxx::ListField<CadSketchPiece>) == sizeof(CadSketchPieces), "pieces must match");
static_assert(sizeof(mep_cxx::ListField<cad_cxx::PodVecField<CadSketchPiece>>) == sizeof(CadSketchPieceLists),
              "piece lists must match");
static_assert(sizeof(cad::SketchEntityKind) == sizeof(CadSketchEntityKind), "SketchEntityKind must match");
static_assert(sizeof(cad::ConstraintKind) == sizeof(CadConstraintKind), "ConstraintKind must match");
static_assert(static_cast<int>(cad::SketchEntityKind::Spline) == CAD_SKETCH_ENTITY_SPLINE, "SketchEntityKind");
static_assert(static_cast<int>(cad::ConstraintKind::ArcRadius) == CAD_CONSTRAINT_ARC_RADIUS, "ConstraintKind");

CAD_VALUE_DEFS(CadSketchProfile, cad_sketch_profile)

// Moved-from: empty tables, as HEAD's moved-from vectors were (not
// CAD_VALUE_DEFS, which would give the source a fresh origin point).
inline void cad_sketch_cxx_release(CadSketch *s) {
    cad_sketch_plane_init(&s->plane);
    s->points = CadSketchPoints{nullptr, 0, 0};
    s->entities = CadSketchEntities{nullptr, 0, 0};
    s->constraints = CadSketchConstraints{nullptr, 0, 0};
}
inline CadSketch::CadSketch() { cad_sketch_init(this); }
inline CadSketch::CadSketch(const CadSketchPlane &with_plane) {
    cad_sketch_init(this);
    plane = with_plane;
}
inline CadSketch::CadSketch(const CadSketch &o) { cad_sketch_copy(this, &o); }
inline CadSketch::CadSketch(CadSketch &&o) noexcept {
    std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o);
    cad_sketch_cxx_release(&o);
}
inline CadSketch &CadSketch::operator=(const CadSketch &o) {
    if (this != &o) {
        CadSketch copy(o);
        *this = static_cast<CadSketch &&>(copy);
    }
    return *this;
}
inline CadSketch &CadSketch::operator=(CadSketch &&o) noexcept {
    if (this != &o) {
        cad_sketch_free(this);
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof o);
        cad_sketch_cxx_release(&o);
    }
    return *this;
}
inline CadSketch::~CadSketch() { cad_sketch_free(this); }

inline int CadSketch::AddPoint(const cad::Vec2d &position, bool fixed) {
    return cad_sketch_add_point(this, cad::ToC(position), fixed);
}
inline int CadSketch::AddLine(const cad::Vec2d &start, const cad::Vec2d &end, bool construction) {
    return cad_sketch_add_line(this, cad::ToC(start), cad::ToC(end), construction);
}
inline int CadSketch::AddLineFromPoints(int start, int end, bool construction) {
    return cad_sketch_add_line_from_points(this, start, end, construction);
}
inline int CadSketch::AddArc(const cad::Vec2d &centre, const cad::Vec2d &start, const cad::Vec2d &end, bool ccw,
                             bool construction) {
    return cad_sketch_add_arc(this, cad::ToC(centre), cad::ToC(start), cad::ToC(end), ccw, construction);
}
inline int CadSketch::AddCircle(const cad::Vec2d &centre, double radius, bool construction) {
    return cad_sketch_add_circle(this, cad::ToC(centre), radius, construction);
}
inline int CadSketch::AddEllipse(const cad::Vec2d &centre, double major, double minor, double rotation,
                                 bool construction) {
    return cad_sketch_add_ellipse(this, cad::ToC(centre), major, minor, rotation, construction);
}
inline int CadSketch::AddSpline(const std::vector<cad::Vec2d> &control_points, int degree, bool construction) {
    static_assert(sizeof(cad::Vec2d) == sizeof(CadVec2), "Vec2d must match CadVec2");
    return cad_sketch_add_spline(this, reinterpret_cast<const CadVec2 *>(control_points.data()),
                                 control_points.size(), degree, construction);
}
inline int CadSketch::AddConstraint(const CadSketchConstraint &constraint) {
    return cad_sketch_add_constraint(this, &constraint);
}
inline int CadSketch::Constrain(cad::ConstraintKind kind, const std::vector<int> &point_ids,
                                const std::vector<int> &entity_ids, double value) {
    return cad_sketch_constrain(this, static_cast<CadConstraintKind>(kind), point_ids.data(), point_ids.size(),
                                entity_ids.data(), entity_ids.size(), value);
}
inline bool CadSketch::RemoveConstraint(int id) { return cad_sketch_remove_constraint(this, id); }
inline bool CadSketch::RemoveEntity(int entity, const std::vector<int> &orphans) {
    return cad_sketch_remove_entity(this, entity, orphans.data(), orphans.size());
}
inline const CadSketchPoint *CadSketch::GetPoint(int id) const { return cad_sketch_get_point(this, id); }
inline CadSketchPoint *CadSketch::GetPoint(int id) { return const_cast<CadSketchPoint *>(cad_sketch_get_point(this, id)); }
inline const CadSketchEntity *CadSketch::GetEntity(int id) const { return cad_sketch_get_entity(this, id); }
inline CadSketchEntity *CadSketch::GetEntity(int id) {
    return const_cast<CadSketchEntity *>(cad_sketch_get_entity(this, id));
}
inline const CadSketchConstraint *CadSketch::GetConstraint(int id) const { return cad_sketch_get_constraint(this, id); }
inline CadSketchConstraint *CadSketch::GetConstraint(int id) {
    return const_cast<CadSketchConstraint *>(cad_sketch_get_constraint(this, id));
}
inline void CadSketch::SetPointPosition(int id, const cad::Vec2d &position) {
    cad_sketch_set_point_position(this, id, cad::ToC(position));
}
inline void CadSketch::SetPointFixed(int id, bool fixed) { cad_sketch_set_point_fixed(this, id, fixed); }
inline void CadSketch::SetScalarFixed(int entity, int index, bool fixed) {
    cad_sketch_set_scalar_fixed(this, entity, index, fixed);
}
inline bool CadSketch::IsScalarFixed(int entity, int index) const {
    return cad_sketch_is_scalar_fixed(this, entity, index);
}
inline std::shared_ptr<const cad::Curve3> CadSketch::Curve(int entity) const {
    CadCurve3 c;
    if (!cad_sketch_curve(this, entity, &c)) return nullptr;
    std::shared_ptr<const cad::Curve3> out(cad::CurveFromC(c));
    cad_curve3_free(&c);
    return out;
}
inline std::shared_ptr<const cad::Curve3> CadSketch::WorldCurve(int entity) const {
    CadCurve3 c;
    if (!cad_sketch_world_curve(this, entity, &c)) return nullptr;
    std::shared_ptr<const cad::Curve3> out(cad::CurveFromC(c));
    cad_curve3_free(&c);
    return out;
}
inline bool CadSketch::CentrePoint(int entity, int *out) const { return cad_sketch_centre_point(this, entity, out); }
inline bool CadSketch::Radius(int entity, double *out) const { return cad_sketch_radius(this, entity, out); }
inline bool CadSketch::ExtractProfiles(std::vector<Profile> *out, std::string *error) const {
    CadSketchProfiles c{nullptr, 0, 0};
    Str e = STR_INIT;
    const bool ok = cad_sketch_extract_profiles(this, &c, error != nullptr ? &e : nullptr);
    out->clear();
    for (std::size_t i = 0; i < c.len; ++i) out->push_back(std::move(c.items[i]));
    cad_sketch_profiles_free(&c);
    if (error != nullptr) *error = mepc::to_std(e);
    str_free(&e);
    return ok;
}
// Copy-constructs each element into the C table (the element types own
// their arrays, so a bitwise copy would share them).
template <class Table, class T> inline void cad_sketch_cxx_fill(Table *table, const std::vector<T> &from) {
    if (from.empty()) return;
    table->items = static_cast<T *>(xmalloc(from.size() * sizeof(T)));
    for (std::size_t i = 0; i < from.size(); ++i) new (static_cast<void *>(table->items + i)) T(from[i]);
    table->len = table->cap = from.size();
}
inline void CadSketch::Restore(const CadSketchPlane &with_plane, const std::vector<CadSketchPoint> &with_points,
                               const std::vector<CadSketchEntity> &with_entities,
                               const std::vector<CadSketchConstraint> &with_constraints, int with_origin,
                               int with_next_id) {
    CadSketch fresh;
    cad_sketch_free(&fresh);
    cad_sketch_cxx_release(&fresh);
    fresh.plane = with_plane;
    cad_sketch_cxx_fill(&fresh.points, with_points);
    cad_sketch_cxx_fill(&fresh.entities, with_entities);
    cad_sketch_cxx_fill(&fresh.constraints, with_constraints);
    fresh.origin = with_origin;
    fresh.next_id = with_next_id;
    *this = std::move(fresh);
}

namespace cad {

using SketchId = int;
constexpr SketchId kNoSketchId = -1;

using SketchPoint = ::CadSketchPoint;
using SketchEntity = ::CadSketchEntity;
using SketchConstraint = ::CadSketchConstraint;
using SketchPlane = ::CadSketchPlane;
using Sketch = ::CadSketch;

inline SketchPlane PlaneFromNormal(const Vec3d &origin, const Vec3d &normal) {
    SketchPlane out;
    cad_sketch_plane_free(&out);
    cad_plane_from_normal(ToC(origin), ToC(normal), &out);
    return out;
}

inline bool AttachPlaneToFace(const Model &model, EntityId face, int generating_feature, const std::string &role,
                              double offset, SketchPlane *out) {
    const ModelCView view(model);
    return cad_attach_plane_to_face(view.get(), face, generating_feature, mepc::sv(role), offset, out);
}

inline ResolveStatus ReattachPlane(const Model &model, SketchPlane *plane, const NamingOptions &options = {}) {
    if (plane == nullptr) return ResolveStatus::Lost;
    const ModelCView view(model);
    const CadNamingOptions o{options.accept_threshold, options.dominance_margin, cad::ToC(options.tolerance)};
    return static_cast<ResolveStatus>(cad_reattach_plane(view.get(), plane, &o));
}

inline const char *ConstraintKindName(ConstraintKind kind) {
    return cad_constraint_kind_name(static_cast<CadConstraintKind>(kind));
}
inline bool ConstraintKindFromName(const std::string &name, ConstraintKind *out) {
    CadConstraintKind c;
    if (!cad_constraint_kind_from_name(mepc::sv(name), &c)) return false;
    *out = static_cast<ConstraintKind>(c);
    return true;
}
inline const char *SketchEntityKindName(SketchEntityKind kind) {
    return cad_sketch_entity_kind_name(static_cast<CadSketchEntityKind>(kind));
}
// Takes an int rather than the enum so cad_constraint.h need not be
// included here: the status is produced by the solver, and this header is
// the one a serialiser already has.
inline const char *SketchStatusName(int status) { return cad_sketch_status_name(status); }

}  // namespace cad

#endif

#endif
