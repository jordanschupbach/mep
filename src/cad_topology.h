#ifndef MEP_CAD_TOPOLOGY_H
#define MEP_CAD_TOPOLOGY_H

#include "cad_curve.h"
#include "cad_math.h"
#include "cad_surface.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// The boundary representation (plans/CAD_FEM_PLAN.md Part B.1).
//
// A solid is described by its boundary: which surfaces bound it, which
// parts of those surfaces, and how they meet. That is what separates a
// CAD model from the mesh in model3d_doc.h -- a mesh knows where its
// triangles are, a B-rep knows that this face is a cylinder of radius 5
// meeting that plane along a circle.
//
// Structure, outermost first:
//
//   Body    one solid (or several disjoint lumps of one)
//    Shell   a closed, oriented set of faces; one outer, any number of
//            inner ones bounding voids
//     Face    a bounded region of one Surface
//      Loop    one closed boundary of that region; one outer, any number
//              of inner ones bounding holes
//       CoEdge  one use of an Edge by a Loop, carrying the direction that
//               use runs in and the edge's curve in the face's own
//               parameter space (the p-curve)
//        Edge    a bounded piece of one Curve3, between two Vertices
//         Vertex  a point
//
// The CoEdge is the piece that is easy to mistake for redundant and is
// not. An edge is shared by exactly two faces in a closed solid, and each
// face traverses it in the opposite direction and sees it in its own,
// different parameter space. Attaching direction and p-curve to the
// *use* rather than to the edge is what lets one edge serve both.
//
// Storage is flat arrays with ids that are indices into them -- not a
// pointer graph. That makes a model copyable, serialisable and free of
// ownership questions, the same reasoning model3d_doc.h's Scene records
// for itself. In C a CadModel owns its geometry: each curve and surface
// is a heap object the model frees (the C++ Model below shares immutable
// geometry between copies through shared_ptr<const>).
//
// OWNERSHIP. Every array in a CadModel follows one rule: cap > 0 means
// the model owns it, cap == 0 means it is borrowed (a view of storage
// held elsewhere, which cad_model_free leaves alone). An owned loop,
// face, shell or body table owns its entries' names and id arrays; a
// borrowed one does not.
//
// C++ (cad::Model, cad::Vertex ... cad::Body) sees the same structs
// (C_MIGRATION_PLAN.md, the shared-struct pattern): the tables and id
// lists read like HEAD's std::vectors (mep_cxx::ListField), names like
// std::string (StrField), points as Vec3d and orientations as HEAD's enum
// class, with HEAD's default member values; loops, faces, shells, bodies
// and the model have value semantics through their C init/copy/free.
// Geometry is C (each curve and surface a heap object the model owns);
// CurveAt/SurfaceAt/PCurveAt hand out C++ Curve3/Surface objects built
// from it on first use and kept in a cache the model owns (`cxx_cache`,
// which C never reads: a C copy starts without one, cad_model_free frees
// it through `cxx_cache_free`).

#ifdef __cplusplus
#include <functional>

#include "base/cxx_fields.h"
namespace cad {
enum class Orientation { Forward, Reversed };
struct TopologyCounts {
    int vertices = 0;
    int edges = 0;
    int faces = 0;
    int loops = 0;
    int shells = 0;
    int holes = 0;
};
}  // namespace cad
#define CAD_TOPOLOGY_FIELD(cxx, c) cxx
#define CAD_TOPOLOGY_INIT(...) = __VA_ARGS__
#define CAD_TOPOLOGY_MUTABLE mutable
#else
#define CAD_TOPOLOGY_FIELD(cxx, c) c
#define CAD_TOPOLOGY_INIT(...)
#define CAD_TOPOLOGY_MUTABLE
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef int CadEntityId;
#define CAD_NO_ENTITY (-1)

// Which way a use runs relative to the thing it uses. For a CoEdge,
// FORWARD means the loop traverses the edge in the direction its curve is
// parameterized. For a Face, FORWARD means the surface's own normal is
// the face's outward normal.
typedef enum CadOrientation { CAD_FORWARD, CAD_REVERSED } CadOrientation;

#ifndef __cplusplus
static inline CadOrientation cad_orientation_flip(CadOrientation o) {
    return o == CAD_FORWARD ? CAD_REVERSED : CAD_FORWARD;
}
#endif

typedef struct CadEntityIds {
    CadEntityId *items;
    size_t len, cap;
} CadEntityIds;

#define CAD_ENTITY_IDS_INIT {NULL, 0, 0}

typedef struct CadVertex {
    CadEntityId id CAD_TOPOLOGY_INIT(CAD_NO_ENTITY);
    CAD_TOPOLOGY_FIELD(cad::Vec3d, CadVec3) point;
    // Per-entity, not global. A vertex where three imported faces almost
    // meet legitimately has a looser tolerance than one this kernel just
    // constructed; see CadTolerance's own note in cad_math.h for why one
    // global epsilon cannot serve both.
    double tolerance CAD_TOPOLOGY_INIT(1e-7);
} CadVertex;

typedef struct CadEdge {
    CadEntityId id CAD_TOPOLOGY_INIT(CAD_NO_ENTITY);
    int curve CAD_TOPOLOGY_INIT(-1);  // index into the model's curves
    CadEntityId start_vertex CAD_TOPOLOGY_INIT(CAD_NO_ENTITY);
    CadEntityId end_vertex CAD_TOPOLOGY_INIT(CAD_NO_ENTITY);
    // The piece of the curve this edge is, which need not be the curve's
    // whole domain -- one circle can carry several arcs.
    double t_start CAD_TOPOLOGY_INIT(0.0);
    double t_end CAD_TOPOLOGY_INIT(1.0);
    double tolerance CAD_TOPOLOGY_INIT(1e-7);
#ifdef __cplusplus
    bool IsClosed() const { return start_vertex == end_vertex && start_vertex != CAD_NO_ENTITY; }
#endif
} CadEdge;

// A closed edge (a full circle bounding a disc) has the same vertex at
// both ends. Common enough that callers should test for it rather than
// assume two distinct vertices.
#ifndef __cplusplus
static inline bool cad_edge_is_closed(const CadEdge *e) {
    return e->start_vertex == e->end_vertex && e->start_vertex != CAD_NO_ENTITY;
}
#endif

typedef struct CadCoEdge {
    CadEntityId id CAD_TOPOLOGY_INIT(CAD_NO_ENTITY);
    CadEntityId edge CAD_TOPOLOGY_INIT(CAD_NO_ENTITY);
    CAD_TOPOLOGY_FIELD(cad::Orientation, CadOrientation) orientation CAD_TOPOLOGY_INIT(cad::Orientation::Forward);
    // Index into the model's pcurves, or -1 if none has been built yet.
    // See cad_pcurve.h -- a p-curve is a curve confined to the z = 0
    // plane, where x is the face's u and y its v.
    int pcurve CAD_TOPOLOGY_INIT(-1);
    CadEntityId loop CAD_TOPOLOGY_INIT(CAD_NO_ENTITY);
} CadCoEdge;

// Loops, faces, shells and bodies own their id lists (and names):
// cad_loop_init/_copy/_free and so on.
typedef struct CadLoop {
    CadEntityId id;
    // In traversal order: each coedge's end meets the next one's start.
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadEntityId>, CadEntityIds) coedges;
    CadEntityId face;
    // Exactly one loop per face is the outer boundary; the rest bound
    // holes in it.
    bool is_outer;
#ifdef __cplusplus
    CAD_VALUE_MEMBERS(CadLoop)
#endif
} CadLoop;

typedef struct CadFace {
    CadEntityId id;
    int surface;  // index into the model's surfaces
    CAD_TOPOLOGY_FIELD(cad::Orientation, CadOrientation) orientation;
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadEntityId>, CadEntityIds) loops;
    CadEntityId shell;
    double tolerance;
    CAD_TOPOLOGY_FIELD(mep_cxx::StrField, Str) name;  // optional, for diagnostics and Part B.4
#ifdef __cplusplus
    CAD_VALUE_MEMBERS(CadFace)
#endif
} CadFace;

typedef struct CadShell {
    CadEntityId id;
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadEntityId>, CadEntityIds) faces;
    // The outer shell bounds the material; an inner shell bounds a void
    // inside it (a bubble). A body has exactly one outer shell.
    bool is_outer;
    CadEntityId body;
#ifdef __cplusplus
    CAD_VALUE_MEMBERS(CadShell)
#endif
} CadShell;

typedef struct CadBody {
    CadEntityId id;
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadEntityId>, CadEntityIds) shells;
    CAD_TOPOLOGY_FIELD(mep_cxx::StrField, Str) name;
#ifdef __cplusplus
    CAD_VALUE_MEMBERS(CadBody)
#endif
} CadBody;

// Defaults: no id, no references, outer, tolerance 1e-7, empty lists and
// name. The copies initialise `dst`.
void cad_loop_init(CadLoop *l);
void cad_loop_copy(CadLoop *dst, const CadLoop *src);
void cad_loop_free(CadLoop *l);
void cad_face_init(CadFace *f);
void cad_face_copy(CadFace *dst, const CadFace *src);
void cad_face_free(CadFace *f);
void cad_shell_init(CadShell *s);
void cad_shell_copy(CadShell *dst, const CadShell *src);
void cad_shell_free(CadShell *s);
void cad_body_init(CadBody *b);
void cad_body_copy(CadBody *dst, const CadBody *src);
void cad_body_free(CadBody *b);

// Topological counts, as the Euler-Poincare check and most diagnostics
// want them.
typedef struct CadTopologyCounts {
    int vertices;
    int edges;
    int faces;
    int loops;
    int shells;
    // Inner loops only -- the "holes" term in the Euler-Poincare formula.
    int holes;
} CadTopologyCounts;

typedef struct CadVertices { CadVertex *items; size_t len, cap; } CadVertices;
typedef struct CadEdges { CadEdge *items; size_t len, cap; } CadEdges;
typedef struct CadCoEdges { CadCoEdge *items; size_t len, cap; } CadCoEdges;
typedef struct CadLoops { CadLoop *items; size_t len, cap; } CadLoops;
typedef struct CadFaces { CadFace *items; size_t len, cap; } CadFaces;
typedef struct CadShells { CadShell *items; size_t len, cap; } CadShells;
typedef struct CadBodies { CadBody *items; size_t len, cap; } CadBodies;
// Geometry tables hold pointers; an entry may be NULL (an unknown index
// and a NULL entry both read back as NULL).
typedef struct CadCurvePtrs { CadCurve3 **items; size_t len, cap; } CadCurvePtrs;
typedef struct CadSurfacePtrs { CadSurface **items; size_t len, cap; } CadSurfacePtrs;

typedef struct CadModel {
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadVertex>, CadVertices) vertices;
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadEdge>, CadEdges) edges;
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadCoEdge>, CadCoEdges) coedges;
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadLoop>, CadLoops) loops;
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadFace>, CadFaces) faces;
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadShell>, CadShells) shells;
    CAD_TOPOLOGY_FIELD(mep_cxx::ListField<CadBody>, CadBodies) bodies;
    CadCurvePtrs curves;
    CadSurfacePtrs surfaces;
    // P-curves: curves in the z = 0 plane, x = u, y = v.
    CadCurvePtrs pcurves;
    // C++ only (see the note at the top): the Curve3/Surface objects
    // handed out for the geometry above. NULL until C++ asks; C leaves it
    // alone except that a copy starts without one and cad_model_free calls
    // cxx_cache_free on it.
    CAD_TOPOLOGY_MUTABLE void *cxx_cache;
    CAD_TOPOLOGY_MUTABLE void (*cxx_cache_free)(void *cache);
#ifdef __cplusplus
    // C++: cad::Model is this struct, with HEAD's Model API (defined in the
    // shim at the bottom). Value semantics through cad_model_init/_copy/
    // _free; a copy deep-copies the geometry.
    CAD_VALUE_MEMBERS(CadModel)

    // --- Geometry ------------------------------------------------------
    // The model keeps a C copy; CurveAt(index) then hands back `curve`
    // itself.
    int AddCurve(std::shared_ptr<const cad::Curve3> curve);
    int AddSurface(std::shared_ptr<const cad::Surface> surface);
    // A p-curve: a Curve3 in the z = 0 plane, x = u, y = v.
    int AddPCurve(std::shared_ptr<const cad::Curve3> pcurve);
    // Valid while the model lives (copies and assignments make new ones).
    const cad::Curve3 *CurveAt(int index) const;
    const cad::Surface *SurfaceAt(int index) const;
    const cad::Curve3 *PCurveAt(int index) const;
    int CurveCount() const { return static_cast<int>(curves.len); }
    int SurfaceCount() const { return static_cast<int>(surfaces.len); }
    int PCurveCount() const { return static_cast<int>(pcurves.len); }

    // --- Topology creation ---------------------------------------------
    CadEntityId AddVertex(const cad::Vec3d &point, double tolerance = 1e-7);
    CadEntityId AddEdge(int curve, CadEntityId start_vertex, CadEntityId end_vertex, double t_start, double t_end,
                        double tolerance = 1e-7);
    CadEntityId AddCoEdge(CadEntityId edge, cad::Orientation orientation, int pcurve = -1);
    CadEntityId AddLoop(const std::vector<CadEntityId> &coedges, bool is_outer = true);
    CadEntityId AddFace(int surface, cad::Orientation orientation, const std::vector<CadEntityId> &loops,
                        const std::string &name = "", double tolerance = 1e-7);
    CadEntityId AddShell(const std::vector<CadEntityId> &faces, bool is_outer = true);
    CadEntityId AddBody(const std::vector<CadEntityId> &shells, const std::string &name = "");

    // --- Access ---------------------------------------------------------
    // Return nullptr for an unknown id (see cad_model_vertex).
    const CadVertex *GetVertex(CadEntityId id) const { return Has(vertices.len, id) ? &vertices.items[id] : nullptr; }
    const CadEdge *GetEdge(CadEntityId id) const { return Has(edges.len, id) ? &edges.items[id] : nullptr; }
    const CadCoEdge *GetCoEdge(CadEntityId id) const { return Has(coedges.len, id) ? &coedges.items[id] : nullptr; }
    const CadLoop *GetLoop(CadEntityId id) const { return Has(loops.len, id) ? &loops.items[id] : nullptr; }
    const CadFace *GetFace(CadEntityId id) const { return Has(faces.len, id) ? &faces.items[id] : nullptr; }
    const CadShell *GetShell(CadEntityId id) const { return Has(shells.len, id) ? &shells.items[id] : nullptr; }
    const CadBody *GetBody(CadEntityId id) const { return Has(bodies.len, id) ? &bodies.items[id] : nullptr; }
    CadVertex *GetVertex(CadEntityId id) { return Has(vertices.len, id) ? &vertices.items[id] : nullptr; }
    CadEdge *GetEdge(CadEntityId id) { return Has(edges.len, id) ? &edges.items[id] : nullptr; }
    CadCoEdge *GetCoEdge(CadEntityId id) { return Has(coedges.len, id) ? &coedges.items[id] : nullptr; }
    CadLoop *GetLoop(CadEntityId id) { return Has(loops.len, id) ? &loops.items[id] : nullptr; }
    CadFace *GetFace(CadEntityId id) { return Has(faces.len, id) ? &faces.items[id] : nullptr; }
    CadShell *GetShell(CadEntityId id) { return Has(shells.len, id) ? &shells.items[id] : nullptr; }
    CadBody *GetBody(CadEntityId id) { return Has(bodies.len, id) ? &bodies.items[id] : nullptr; }

    const mep_cxx::ListField<CadVertex> &Vertices() const { return vertices; }
    const mep_cxx::ListField<CadEdge> &Edges() const { return edges; }
    const mep_cxx::ListField<CadCoEdge> &CoEdges() const { return coedges; }
    const mep_cxx::ListField<CadLoop> &Loops() const { return loops; }
    const mep_cxx::ListField<CadFace> &Faces() const { return faces; }
    const mep_cxx::ListField<CadShell> &Shells() const { return shells; }
    const mep_cxx::ListField<CadBody> &Bodies() const { return bodies; }

    // --- Derived queries (see the cad_model_* functions) -----------------
    std::vector<CadEntityId> CoEdgesOfEdge(CadEntityId edge) const;
    std::vector<CadEntityId> FacesOfEdge(CadEntityId edge) const;
    std::vector<CadEntityId> EdgesOfFace(CadEntityId face) const;
    std::vector<CadEntityId> EdgesOfShell(CadEntityId shell) const;
    std::vector<CadEntityId> VerticesOfShell(CadEntityId shell) const;
    cad::TopologyCounts CountsOfShell(CadEntityId shell) const;
    cad::TopologyCounts CountsOfBody(CadEntityId body) const;
    cad::Vec3d EdgePoint(CadEntityId edge, double t) const;
    cad::Vec3d EdgeStartPoint(CadEntityId edge) const;
    cad::Vec3d EdgeEndPoint(CadEntityId edge) const;
    cad::Vec3d CoEdgeStartPoint(CadEntityId coedge) const;
    cad::Vec3d CoEdgeEndPoint(CadEntityId coedge) const;
    CadEntityId CoEdgeStartVertex(CadEntityId coedge) const;
    CadEntityId CoEdgeEndVertex(CadEntityId coedge) const;
    cad::Vec3d FaceNormal(CadEntityId face, double u, double v) const;
    cad::Box3d Bounds() const;
    cad::Box3d BoundsOfFace(CadEntityId face) const;

    // Runs a C builder that only appends (the primitives, CopyBodyInto)
    // on this model; on failure what it appended is dropped again.
    bool BuildInC(const std::function<bool(CadModel *)> &build);
    // Runs a C editor that may also change existing entities (a boolean
    // builds p-curves over the whole model) on this model.
    bool EditInC(const std::function<bool(CadModel *)> &edit) { return edit(this); }

private:
    static bool Has(size_t len, CadEntityId id) { return id >= 0 && static_cast<size_t>(id) < len; }
#endif
} CadModel;

void cad_model_init(CadModel *m);
// Frees what the model owns (see OWNERSHIP above), and its C++ cache,
// and leaves it empty.
void cad_model_free(CadModel *m);
// An owned deep copy of `src` (owned or borrowed) into `dst`, which is
// initialised here: names, id arrays and every curve and surface are
// copied, a NULL geometry entry stays NULL.
void cad_model_copy(CadModel *dst, const CadModel *src);

// --- Geometry ------------------------------------------------------------
// Each takes ownership of the value's storage (a NURBS curve's arrays, a
// derived surface's children) and returns the new index.
int cad_model_add_curve(CadModel *m, CadCurve3 curve);
int cad_model_add_surface(CadModel *m, CadSurface surface);
int cad_model_add_pcurve(CadModel *m, CadCurve3 pcurve);

const CadCurve3 *cad_model_curve_at(const CadModel *m, int index);
const CadSurface *cad_model_surface_at(const CadModel *m, int index);
const CadCurve3 *cad_model_pcurve_at(const CadModel *m, int index);

// --- Topology creation -----------------------------------------------------
// Callers wanting the C++ defaults pass 1e-7 for each tolerance. The add
// functions back-link: a loop sets its coedges' `loop`, a face its loops'
// `face`, a shell its faces' `shell`, a body its shells' `body`. Ids that
// do not exist are stored as given and skipped by the back-link.
CadEntityId cad_model_add_vertex(CadModel *m, CadVec3 point, double tolerance);
CadEntityId cad_model_add_edge(CadModel *m, int curve, CadEntityId start_vertex, CadEntityId end_vertex,
                               double t_start, double t_end, double tolerance);
CadEntityId cad_model_add_coedge(CadModel *m, CadEntityId edge, CadOrientation orientation, int pcurve);
CadEntityId cad_model_add_loop(CadModel *m, const CadEntityId *coedges, size_t count, bool is_outer);
// `name` may be NULL; it is copied.
CadEntityId cad_model_add_face(CadModel *m, int surface, CadOrientation orientation, const CadEntityId *loops,
                               size_t count, const char *name, double tolerance);
CadEntityId cad_model_add_shell(CadModel *m, const CadEntityId *faces, size_t count, bool is_outer);
CadEntityId cad_model_add_body(CadModel *m, const CadEntityId *shells, size_t count, const char *name);

// --- Access ----------------------------------------------------------------
// Return NULL for an unknown id rather than asserting: a boolean
// operation routinely asks about entities that may have been removed,
// and branching on null is cheaper than tracking that.
const CadVertex *cad_model_vertex(const CadModel *m, CadEntityId id);
const CadEdge *cad_model_edge(const CadModel *m, CadEntityId id);
const CadCoEdge *cad_model_coedge(const CadModel *m, CadEntityId id);
const CadLoop *cad_model_loop(const CadModel *m, CadEntityId id);
const CadFace *cad_model_face(const CadModel *m, CadEntityId id);
const CadShell *cad_model_shell(const CadModel *m, CadEntityId id);
const CadBody *cad_model_body(const CadModel *m, CadEntityId id);
CadVertex *cad_model_vertex_mut(CadModel *m, CadEntityId id);
CadEdge *cad_model_edge_mut(CadModel *m, CadEntityId id);
CadCoEdge *cad_model_coedge_mut(CadModel *m, CadEntityId id);
CadLoop *cad_model_loop_mut(CadModel *m, CadEntityId id);
CadFace *cad_model_face_mut(CadModel *m, CadEntityId id);
CadShell *cad_model_shell_mut(CadModel *m, CadEntityId id);
CadBody *cad_model_body_mut(CadModel *m, CadEntityId id);

// --- Derived queries -------------------------------------------------------
// Each list query replaces `out`'s contents (owned; free with array_free).

// Every coedge referencing this edge. In a closed manifold solid there
// are exactly two; anything else is a defect the validity checker
// reports (a free edge, or a non-manifold one where three or more faces
// meet).
void cad_model_coedges_of_edge(const CadModel *m, CadEntityId edge, CadEntityIds *out);
// The faces meeting along an edge, via its coedges.
void cad_model_faces_of_edge(const CadModel *m, CadEntityId edge, CadEntityIds *out);
// Every edge used by a face, in no particular order, deduplicated.
void cad_model_edges_of_face(const CadModel *m, CadEntityId face, CadEntityIds *out);
// Every edge and vertex of a shell.
void cad_model_edges_of_shell(const CadModel *m, CadEntityId shell, CadEntityIds *out);
void cad_model_vertices_of_shell(const CadModel *m, CadEntityId shell, CadEntityIds *out);

CadTopologyCounts cad_model_counts_of_shell(const CadModel *m, CadEntityId shell);
CadTopologyCounts cad_model_counts_of_body(const CadModel *m, CadEntityId body);

// The 3D point at a parameter along an edge, honouring the edge's own
// parameter range. Threaded through everywhere, so it earns a name
// rather than being open-coded at each site. An unknown edge or curve
// gives the origin.
CadVec3 cad_model_edge_point(const CadModel *m, CadEntityId edge, double t);
CadVec3 cad_model_edge_start_point(const CadModel *m, CadEntityId edge);
CadVec3 cad_model_edge_end_point(const CadModel *m, CadEntityId edge);
// The same, but in the direction a *coedge* traverses: start and end
// swap for a reversed coedge, which is the whole point of the type.
CadVec3 cad_model_coedge_start_point(const CadModel *m, CadEntityId coedge);
CadVec3 cad_model_coedge_end_point(const CadModel *m, CadEntityId coedge);
CadEntityId cad_model_coedge_start_vertex(const CadModel *m, CadEntityId coedge);
CadEntityId cad_model_coedge_end_vertex(const CadModel *m, CadEntityId coedge);

// The face's outward normal at a surface parameter, which is the surface
// normal flipped when the face is reversed. Confusing these two is the
// most common orientation bug in a B-rep, so the face-level one is the
// only one most code should call.
CadVec3 cad_model_face_normal(const CadModel *m, CadEntityId face, double u, double v);

CadBox3 cad_model_bounds(const CadModel *m);
CadBox3 cad_model_bounds_of_face(const CadModel *m, CadEntityId face);

// ---------------------------------------------------------------------
// Primitive solids
//
// Needed here rather than in Part E because there is otherwise nothing to
// validate, tessellate or intersect: a topology layer with no way to
// build a body cannot be tested at all. These four cover the interesting
// cases deliberately -- the box has only ordinary faces, the cylinder has
// a seam, the sphere has a seam *and* two poles where the surface is
// degenerate, and the torus is genus 1 with two seams.
//
// Each appends to an owned model (one whose tables have cap > 0 or are
// empty) and touches no existing entity. On bad dimensions it returns
// false and leaves the model unchanged.
// ---------------------------------------------------------------------

// An axis-aligned box. Six planar faces, eight vertices, twelve edges.
bool cad_make_box(CadVec3 min_corner, CadVec3 size, CadModel *model, CadEntityId *out_body);

// A capped cylinder about the given axis: a cylindrical face with a
// seam, plus two planar caps.
bool cad_make_cylinder(CadVec3 base_center, CadVec3 axis, double radius, double height, CadModel *model,
                       CadEntityId *out_body);

// A sphere: one face, one seam edge running pole to pole, two vertices at
// the poles where the surface's normal is undefined.
bool cad_make_sphere(CadVec3 center, double radius, CadModel *model, CadEntityId *out_body);

// A torus: one face, two seam edges, one vertex. Genus 1, which is the
// case the Euler-Poincare check has to get right rather than assume away.
bool cad_make_torus(CadVec3 center, CadVec3 axis, double major_radius, double minor_radius, CadModel *model,
                    CadEntityId *out_body);

// --- Undoing an append ----------------------------------------------------
// How many entries each table holds. A caller that lets a builder append
// to an owned model and wants it unchanged when the builder fails takes
// the sizes first and truncates back to them afterwards (the entries
// past them are freed; the C++ shim drops its cache's wrappers for them).
typedef struct CadModelSizes {
    size_t vertices, edges, coedges, loops, faces, shells, bodies, curves, surfaces, pcurves;
} CadModelSizes;

CadModelSizes cad_model_sizes(const CadModel *m);
void cad_model_truncate(CadModel *m, const CadModelSizes *sizes);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// cad::Model and its entities are the C structs above (see the note at
// the top); the queries run the C on the model itself. Callers change
// nothing: the tables and id lists read like HEAD's vectors, names like
// its strings, and the non-const Get* pointers write in place.
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

static_assert(sizeof(mep_cxx::ListField<CadEntityId>) == sizeof(CadEntityIds), "ListField must match CadEntityIds");
static_assert(sizeof(mep_cxx::ListField<CadVertex>) == sizeof(CadVertices), "ListField must match CadVertices");
static_assert(sizeof(mep_cxx::StrField) == sizeof(Str), "StrField must match Str");
static_assert(sizeof(cad::Orientation) == sizeof(CadOrientation), "Orientation must match CadOrientation");
static_assert(sizeof(cad::Vec3d) == sizeof(CadVec3), "Vec3d must match CadVec3");

CAD_VALUE_DEFS(CadLoop, cad_loop)
CAD_VALUE_DEFS(CadFace, cad_face)
CAD_VALUE_DEFS(CadShell, cad_shell)
CAD_VALUE_DEFS(CadBody, cad_body)
CAD_VALUE_DEFS(CadModel, cad_model)

namespace cad {

using EntityId = int;
inline constexpr EntityId kNoEntity = -1;

inline Orientation Flip(Orientation o) {
    return o == Orientation::Forward ? Orientation::Reversed : Orientation::Forward;
}

using Vertex = ::CadVertex;
using Edge = ::CadEdge;
using CoEdge = ::CadCoEdge;
using Loop = ::CadLoop;
using Face = ::CadFace;
using Shell = ::CadShell;
using Body = ::CadBody;
using Model = ::CadModel;

namespace topology_detail {
// The Curve3/Surface objects handed out for a model's geometry, by index
// and by the C object each was made from (so a replaced entry gets a new
// one). Superseded objects stay alive with the model: a caller may still
// hold one, as HEAD's shared_ptr storage allowed.
struct GeometryCache {
    std::vector<std::pair<const CadCurve3 *, std::shared_ptr<const Curve3>>> curves;
    std::vector<std::pair<const CadSurface *, std::shared_ptr<const Surface>>> surfaces;
    std::vector<std::pair<const CadCurve3 *, std::shared_ptr<const Curve3>>> pcurves;
    std::vector<std::shared_ptr<const void>> retired;
};
inline void FreeGeometryCache(void *cache) { delete static_cast<GeometryCache *>(cache); }
inline GeometryCache &CacheOf(const Model &m) {
    if (m.cxx_cache == nullptr) {
        m.cxx_cache = new GeometryCache;
        m.cxx_cache_free = FreeGeometryCache;
    }
    return *static_cast<GeometryCache *>(m.cxx_cache);
}
template <class C, class T>
void SetSlot(std::vector<std::pair<const C *, std::shared_ptr<const T>>> &slots, GeometryCache &cache,
             std::size_t index, const C *c, std::shared_ptr<const T> object) {
    if (slots.size() <= index) slots.resize(index + 1);
    auto &slot = slots[index];
    if (slot.second) cache.retired.push_back(std::move(slot.second));
    slot.first = c;
    slot.second = std::move(object);
}
template <class C, class T, class Make>
const T *Wrapper(std::vector<std::pair<const C *, std::shared_ptr<const T>>> &slots, GeometryCache &cache,
                 std::size_t index, const C *c, Make make) {
    if (index < slots.size() && slots[index].first == c && slots[index].second) return slots[index].second.get();
    SetSlot(slots, cache, index, c, std::shared_ptr<const T>(make(*c)));
    return slots[index].second.get();
}
// Drops the wrappers of entries past the table's end (cad_model_truncate).
template <class C, class T>
void DropPast(std::vector<std::pair<const C *, std::shared_ptr<const T>>> &slots, GeometryCache &cache,
              std::size_t len) {
    for (std::size_t i = len; i < slots.size(); ++i)
        if (slots[i].second) cache.retired.push_back(std::move(slots[i].second));
    if (slots.size() > len) slots.resize(len);
}
inline CadCurve3 *CopyCurve(const Curve3 &curve) {
    const CadCurve3 v = curve.View();
    CadCurve3 *heap = static_cast<CadCurve3 *>(xcalloc(1, sizeof(CadCurve3)));  // (the copy assigns)
    cad_curve3_copy(heap, &v);
    return heap;
}
// Appends to a C pointer table (array_push's growth, in C++).
template <class Table, class P>
void PushPtr(Table *t, P p) {
    if (t->len == t->cap) {
        const std::size_t cap = t->cap ? t->cap * 2 : 8;
        t->items = static_cast<P *>(xrealloc(static_cast<void *>(t->items), xmul(cap, sizeof(P))));
        t->cap = cap;
    }
    t->items[t->len++] = p;
}
inline std::vector<EntityId> Take(CadEntityIds &ids) {
    std::vector<EntityId> out(ids.items, ids.items + ids.len);
    std::free(ids.items);
    ids = CadEntityIds{nullptr, 0, 0};
    return out;
}
template <class F>
std::vector<EntityId> Ids(F query) {
    CadEntityIds out{nullptr, 0, 0};
    query(&out);
    return Take(out);
}
inline TopologyCounts FromC(const CadTopologyCounts &c) {
    TopologyCounts t;
    t.vertices = c.vertices;
    t.edges = c.edges;
    t.faces = c.faces;
    t.loops = c.loops;
    t.shells = c.shells;
    t.holes = c.holes;
    return t;
}
}  // namespace topology_detail

// What the C functions take for a Model: the model itself. (It was a
// borrowed view while the C++ Model kept its own storage; callers still
// spell it this way.)
class ModelCView {
public:
    enum : unsigned { kLoops = 1, kFaces = 2, kShells = 4, kBodies = 8, kAll = 15 };
    explicit ModelCView(const Model &model, unsigned = kAll) : m_(&model) {}
    ModelCView(const ModelCView &) = delete;
    ModelCView &operator=(const ModelCView &) = delete;
    const CadModel *get() const { return m_; }

private:
    const CadModel *m_;
};

// For a C call that reads `input` and writes `out`: `input` itself, or a
// copy of it when the two are one model (the C would otherwise read what
// it is writing).
class ModelInput {
public:
    ModelInput(const Model &input, const Model *out) : m_(&input) {
        if (&input == out) {
            copy_ = std::make_unique<Model>(input);
            m_ = copy_.get();
        }
    }
    const CadModel *get() const { return m_; }

private:
    std::unique_ptr<Model> copy_;
    const CadModel *m_;
};

}  // namespace cad

inline int CadModel::AddCurve(std::shared_ptr<const cad::Curve3> curve) {
    CadCurve3 *c = curve ? cad::topology_detail::CopyCurve(*curve) : nullptr;
    cad::topology_detail::PushPtr(&curves, c);
    const int index = static_cast<int>(curves.len) - 1;
    if (curve) cad::topology_detail::SetSlot(cad::topology_detail::CacheOf(*this).curves,
                                             cad::topology_detail::CacheOf(*this), curves.len - 1, c, std::move(curve));
    return index;
}
inline int CadModel::AddPCurve(std::shared_ptr<const cad::Curve3> pcurve) {
    CadCurve3 *c = pcurve ? cad::topology_detail::CopyCurve(*pcurve) : nullptr;
    cad::topology_detail::PushPtr(&pcurves, c);
    const int index = static_cast<int>(pcurves.len) - 1;
    if (pcurve) cad::topology_detail::SetSlot(cad::topology_detail::CacheOf(*this).pcurves,
                                              cad::topology_detail::CacheOf(*this), pcurves.len - 1, c,
                                              std::move(pcurve));
    return index;
}
inline int CadModel::AddSurface(std::shared_ptr<const cad::Surface> surface) {
    CadSurface *c = nullptr;
    if (surface) {
        cad::SurfaceViewScratch scratch;
        const CadSurface v = surface->View(&scratch);
        c = static_cast<CadSurface *>(xcalloc(1, sizeof(CadSurface)));  // (the copy assigns)
        cad_surface_copy(c, &v);
    }
    cad::topology_detail::PushPtr(&surfaces, c);
    const int index = static_cast<int>(surfaces.len) - 1;
    if (surface) cad::topology_detail::SetSlot(cad::topology_detail::CacheOf(*this).surfaces,
                                               cad::topology_detail::CacheOf(*this), surfaces.len - 1, c,
                                               std::move(surface));
    return index;
}
inline const cad::Curve3 *CadModel::CurveAt(int index) const {
    const CadCurve3 *c = cad_model_curve_at(this, index);
    if (c == nullptr) return nullptr;
    cad::topology_detail::GeometryCache &cache = cad::topology_detail::CacheOf(*this);
    return cad::topology_detail::Wrapper(cache.curves, cache, static_cast<std::size_t>(index), c,
                                         [](const CadCurve3 &g) { return cad::CurveFromC(g); });
}
inline const cad::Curve3 *CadModel::PCurveAt(int index) const {
    const CadCurve3 *c = cad_model_pcurve_at(this, index);
    if (c == nullptr) return nullptr;
    cad::topology_detail::GeometryCache &cache = cad::topology_detail::CacheOf(*this);
    return cad::topology_detail::Wrapper(cache.pcurves, cache, static_cast<std::size_t>(index), c,
                                         [](const CadCurve3 &g) { return cad::CurveFromC(g); });
}
inline const cad::Surface *CadModel::SurfaceAt(int index) const {
    const CadSurface *c = cad_model_surface_at(this, index);
    if (c == nullptr) return nullptr;
    cad::topology_detail::GeometryCache &cache = cad::topology_detail::CacheOf(*this);
    return cad::topology_detail::Wrapper(cache.surfaces, cache, static_cast<std::size_t>(index), c,
                                         [](const CadSurface &g) { return cad::SurfaceFromC(g); });
}

inline CadEntityId CadModel::AddVertex(const cad::Vec3d &point, double tolerance) {
    return cad_model_add_vertex(this, cad::ToC(point), tolerance);
}
inline CadEntityId CadModel::AddEdge(int curve, CadEntityId start_vertex, CadEntityId end_vertex, double t_start,
                                     double t_end, double tolerance) {
    return cad_model_add_edge(this, curve, start_vertex, end_vertex, t_start, t_end, tolerance);
}
inline CadEntityId CadModel::AddCoEdge(CadEntityId edge, cad::Orientation orientation, int pcurve) {
    return cad_model_add_coedge(this, edge, orientation == cad::Orientation::Forward ? CAD_FORWARD : CAD_REVERSED,
                                pcurve);
}
inline CadEntityId CadModel::AddLoop(const std::vector<CadEntityId> &ids, bool is_outer) {
    return cad_model_add_loop(this, ids.data(), ids.size(), is_outer);
}
inline CadEntityId CadModel::AddFace(int surface, cad::Orientation orientation, const std::vector<CadEntityId> &ids,
                                     const std::string &name, double tolerance) {
    const CadEntityId id =
        cad_model_add_face(this, surface, orientation == cad::Orientation::Forward ? CAD_FORWARD : CAD_REVERSED,
                           ids.data(), ids.size(), nullptr, tolerance);
    faces[static_cast<size_t>(id)].name = name;  // (all of it: a name may hold a NUL)
    return id;
}
inline CadEntityId CadModel::AddShell(const std::vector<CadEntityId> &ids, bool is_outer) {
    return cad_model_add_shell(this, ids.data(), ids.size(), is_outer);
}
inline CadEntityId CadModel::AddBody(const std::vector<CadEntityId> &ids, const std::string &name) {
    const CadEntityId id = cad_model_add_body(this, ids.data(), ids.size(), nullptr);
    bodies[static_cast<size_t>(id)].name = name;
    return id;
}

inline std::vector<CadEntityId> CadModel::CoEdgesOfEdge(CadEntityId edge) const {
    return cad::topology_detail::Ids([&](CadEntityIds *o) { cad_model_coedges_of_edge(this, edge, o); });
}
inline std::vector<CadEntityId> CadModel::FacesOfEdge(CadEntityId edge) const {
    return cad::topology_detail::Ids([&](CadEntityIds *o) { cad_model_faces_of_edge(this, edge, o); });
}
inline std::vector<CadEntityId> CadModel::EdgesOfFace(CadEntityId face) const {
    return cad::topology_detail::Ids([&](CadEntityIds *o) { cad_model_edges_of_face(this, face, o); });
}
inline std::vector<CadEntityId> CadModel::EdgesOfShell(CadEntityId shell) const {
    return cad::topology_detail::Ids([&](CadEntityIds *o) { cad_model_edges_of_shell(this, shell, o); });
}
inline std::vector<CadEntityId> CadModel::VerticesOfShell(CadEntityId shell) const {
    return cad::topology_detail::Ids([&](CadEntityIds *o) { cad_model_vertices_of_shell(this, shell, o); });
}
inline cad::TopologyCounts CadModel::CountsOfShell(CadEntityId shell) const {
    return cad::topology_detail::FromC(cad_model_counts_of_shell(this, shell));
}
inline cad::TopologyCounts CadModel::CountsOfBody(CadEntityId body) const {
    return cad::topology_detail::FromC(cad_model_counts_of_body(this, body));
}
inline cad::Vec3d CadModel::EdgePoint(CadEntityId edge, double t) const {
    return cad::FromC(cad_model_edge_point(this, edge, t));
}
inline cad::Vec3d CadModel::EdgeStartPoint(CadEntityId edge) const {
    return cad::FromC(cad_model_edge_start_point(this, edge));
}
inline cad::Vec3d CadModel::EdgeEndPoint(CadEntityId edge) const {
    return cad::FromC(cad_model_edge_end_point(this, edge));
}
inline cad::Vec3d CadModel::CoEdgeStartPoint(CadEntityId coedge) const {
    return cad::FromC(cad_model_coedge_start_point(this, coedge));
}
inline cad::Vec3d CadModel::CoEdgeEndPoint(CadEntityId coedge) const {
    return cad::FromC(cad_model_coedge_end_point(this, coedge));
}
inline CadEntityId CadModel::CoEdgeStartVertex(CadEntityId coedge) const {
    return cad_model_coedge_start_vertex(this, coedge);
}
inline CadEntityId CadModel::CoEdgeEndVertex(CadEntityId coedge) const {
    return cad_model_coedge_end_vertex(this, coedge);
}
inline cad::Vec3d CadModel::FaceNormal(CadEntityId face, double u, double v) const {
    return cad::FromC(cad_model_face_normal(this, face, u, v));
}
inline cad::Box3d CadModel::Bounds() const { return cad::FromC(cad_model_bounds(this)); }
inline cad::Box3d CadModel::BoundsOfFace(CadEntityId face) const {
    return cad::FromC(cad_model_bounds_of_face(this, face));
}

inline bool CadModel::BuildInC(const std::function<bool(CadModel *)> &build) {
    const CadModelSizes before = cad_model_sizes(this);
    const bool ok = build(this);
    if (!ok) {
        cad_model_truncate(this, &before);
        if (cxx_cache != nullptr) {
            cad::topology_detail::GeometryCache &cache = cad::topology_detail::CacheOf(*this);
            cad::topology_detail::DropPast(cache.curves, cache, curves.len);
            cad::topology_detail::DropPast(cache.surfaces, cache, surfaces.len);
            cad::topology_detail::DropPast(cache.pcurves, cache, pcurves.len);
        }
    }
    return ok;
}

namespace cad {

inline bool MakeBox(const Vec3d &min_corner, const Vec3d &size, Model *model, EntityId *out_body) {
    return model->BuildInC([&](CadModel *c) { return cad_make_box(ToC(min_corner), ToC(size), c, out_body); });
}
inline bool MakeCylinder(const Vec3d &base_center, const Vec3d &axis, double radius, double height, Model *model,
                         EntityId *out_body) {
    return model->BuildInC(
        [&](CadModel *c) { return cad_make_cylinder(ToC(base_center), ToC(axis), radius, height, c, out_body); });
}
inline bool MakeSphere(const Vec3d &center, double radius, Model *model, EntityId *out_body) {
    return model->BuildInC([&](CadModel *c) { return cad_make_sphere(ToC(center), radius, c, out_body); });
}
inline bool MakeTorus(const Vec3d &center, const Vec3d &axis, double major_radius, double minor_radius,
                      Model *model, EntityId *out_body) {
    return model->BuildInC([&](CadModel *c) {
        return cad_make_torus(ToC(center), ToC(axis), major_radius, minor_radius, c, out_body);
    });
}

}  // namespace cad
#endif

#endif  // MEP_CAD_TOPOLOGY_H
