#ifndef MEP_CAD_TOPOLOGY_H
#define MEP_CAD_TOPOLOGY_H

#include "cad_curve.h"
#include "cad_math.h"
#include "cad_surface.h"

#include <stdbool.h>
#include <stddef.h>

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
// held elsewhere, which cad_model_free leaves alone). An owned face or
// body table owns its entries' names and id arrays; a borrowed one does
// not. The C++ Model builds borrowed views of itself to run the queries
// here, which is the only reason the rule exists.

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
    CadEntityId id;
    CadVec3 point;
    // Per-entity, not global. A vertex where three imported faces almost
    // meet legitimately has a looser tolerance than one this kernel just
    // constructed; see CadTolerance's own note in cad_math.h for why one
    // global epsilon cannot serve both.
    double tolerance;
} CadVertex;

typedef struct CadEdge {
    CadEntityId id;
    int curve;  // index into the model's curves
    CadEntityId start_vertex;
    CadEntityId end_vertex;
    // The piece of the curve this edge is, which need not be the curve's
    // whole domain -- one circle can carry several arcs.
    double t_start;
    double t_end;
    double tolerance;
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
    CadEntityId id;
    CadEntityId edge;
    CadOrientation orientation;
    // Index into the model's pcurves, or -1 if none has been built yet.
    // See cad_pcurve.h -- a p-curve is a curve confined to the z = 0
    // plane, where x is the face's u and y its v.
    int pcurve;
    CadEntityId loop;
} CadCoEdge;

typedef struct CadLoop {
    CadEntityId id;
    // In traversal order: each coedge's end meets the next one's start.
    CadEntityIds coedges;
    CadEntityId face;
    // Exactly one loop per face is the outer boundary; the rest bound
    // holes in it.
    bool is_outer;
} CadLoop;

typedef struct CadFace {
    CadEntityId id;
    int surface;  // index into the model's surfaces
    CadOrientation orientation;
    CadEntityIds loops;
    CadEntityId shell;
    double tolerance;
    char *name;  // optional (NULL is ""), for diagnostics and Part B.4
} CadFace;

typedef struct CadShell {
    CadEntityId id;
    CadEntityIds faces;
    // The outer shell bounds the material; an inner shell bounds a void
    // inside it (a bubble). A body has exactly one outer shell.
    bool is_outer;
    CadEntityId body;
} CadShell;

typedef struct CadBody {
    CadEntityId id;
    CadEntityIds shells;
    char *name;  // NULL is ""
} CadBody;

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
    CadVertices vertices;
    CadEdges edges;
    CadCoEdges coedges;
    CadLoops loops;
    CadFaces faces;
    CadShells shells;
    CadBodies bodies;
    CadCurvePtrs curves;
    CadSurfacePtrs surfaces;
    // P-curves: curves in the z = 0 plane, x = u, y = v.
    CadCurvePtrs pcurves;
} CadModel;

void cad_model_init(CadModel *m);
// Frees what the model owns (see OWNERSHIP above) and leaves it empty.
void cad_model_free(CadModel *m);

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

// --- Growing an existing model --------------------------------------------
// How many entries each table holds. A builder that must give new
// entities ids following some other model's (the C++ shim's primitives)
// pads an owned model to that model's sizes with placeholder entries
// (ids set, everything else empty and NULL geometry), builds, and then
// reads back the entries past the padding.
typedef struct CadModelSizes {
    size_t vertices, edges, coedges, loops, faces, shells, bodies, curves, surfaces, pcurves;
} CadModelSizes;

CadModelSizes cad_model_sizes(const CadModel *m);
void cad_model_pad_to(CadModel *m, const CadModelSizes *sizes);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// Model keeps HEAD's storage: callers read Vertices()/Faces()/... as
// `const std::vector<T>&`, use Loop::coedges, Face::loops and
// Shell::faces as vectors and Face::name as a std::string, and write
// through the non-const Get* pointers (is_outer, coedge->pcurve). The
// queries run in C on a borrowed CadModel view (ModelCView):
//   * Vertex, Edge and CoEdge are layout-compatible with their C structs,
//     so the view points straight at the vectors.
//   * Loop, Face, Shell and Body get per-query view arrays whose id lists
//     and names point into the C++ members (cap = 0: borrowed), built
//     only for the tables a query reads.
//   * Geometry is immutable once added (shared_ptr<const>), so each curve
//     and surface gets its C view when it is added, kept beside it and
//     shared by copies of the Model; a query passes those tables as is.
// The primitives build into an owned CadModel padded to this model's
// sizes, then copy the new entries back. Callers change nothing.
#include <cstddef>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace cad {

using EntityId = int;
inline constexpr EntityId kNoEntity = -1;

enum class Orientation { Forward, Reversed };

inline Orientation Flip(Orientation o) {
    return o == Orientation::Forward ? Orientation::Reversed : Orientation::Forward;
}

struct Vertex {
    EntityId id = kNoEntity;
    Vec3d point;
    double tolerance = 1e-7;
};

struct Edge {
    EntityId id = kNoEntity;
    int curve = -1;  // index into Model::curves
    EntityId start_vertex = kNoEntity;
    EntityId end_vertex = kNoEntity;
    double t_start = 0.0;
    double t_end = 1.0;
    double tolerance = 1e-7;
    bool IsClosed() const { return start_vertex == end_vertex && start_vertex != kNoEntity; }
};

struct CoEdge {
    EntityId id = kNoEntity;
    EntityId edge = kNoEntity;
    Orientation orientation = Orientation::Forward;
    int pcurve = -1;
    EntityId loop = kNoEntity;
};

struct Loop {
    EntityId id = kNoEntity;
    std::vector<EntityId> coedges;
    EntityId face = kNoEntity;
    bool is_outer = true;
};

struct Face {
    EntityId id = kNoEntity;
    int surface = -1;  // index into Model::surfaces
    Orientation orientation = Orientation::Forward;
    std::vector<EntityId> loops;
    EntityId shell = kNoEntity;
    double tolerance = 1e-7;
    std::string name;  // optional, for diagnostics and Part B.4
};

struct Shell {
    EntityId id = kNoEntity;
    std::vector<EntityId> faces;
    bool is_outer = true;
    EntityId body = kNoEntity;
};

struct Body {
    EntityId id = kNoEntity;
    std::vector<EntityId> shells;
    std::string name;
};

struct TopologyCounts {
    int vertices = 0;
    int edges = 0;
    int faces = 0;
    int loops = 0;
    int shells = 0;
    int holes = 0;
};

static_assert(sizeof(Vertex) == sizeof(CadVertex) && offsetof(Vertex, point) == offsetof(CadVertex, point) &&
                  offsetof(Vertex, tolerance) == offsetof(CadVertex, tolerance),
              "Vertex must stay layout-compatible with CadVertex");
static_assert(sizeof(Edge) == sizeof(CadEdge) && offsetof(Edge, t_start) == offsetof(CadEdge, t_start) &&
                  offsetof(Edge, tolerance) == offsetof(CadEdge, tolerance),
              "Edge must stay layout-compatible with CadEdge");
static_assert(sizeof(CoEdge) == sizeof(CadCoEdge) && sizeof(Orientation) == sizeof(CadOrientation) &&
                  offsetof(CoEdge, orientation) == offsetof(CadCoEdge, orientation) &&
                  offsetof(CoEdge, loop) == offsetof(CadCoEdge, loop),
              "CoEdge must stay layout-compatible with CadCoEdge");

class Model;

namespace topology_detail {
// The C view of one surface: its children's views live in the scratch.
struct SurfaceView {
    SurfaceViewScratch scratch;
    CadSurface view{};
};
// A geometry table's C views, shared by copies of the Model that owns
// the geometry (both point at the same immutable objects).
struct CurveViews {
    std::vector<std::shared_ptr<CadCurve3>> keep;
    std::vector<CadCurve3 *> table;
    void Add(const Curve3 *c) {
        std::shared_ptr<CadCurve3> v;
        if (c != nullptr) v = std::make_shared<CadCurve3>(c->View());
        table.push_back(v.get());
        keep.push_back(std::move(v));
    }
};
struct SurfaceViews {
    std::vector<std::shared_ptr<SurfaceView>> keep;
    std::vector<CadSurface *> table;
    void Add(const Surface *s) {
        std::shared_ptr<SurfaceView> v;
        if (s != nullptr) {
            v = std::make_shared<SurfaceView>();
            v->view = s->View(&v->scratch);
        }
        table.push_back(v ? &v->view : nullptr);
        keep.push_back(std::move(v));
    }
};
inline CadEntityIds Ids(const std::vector<EntityId> &v) {
    return CadEntityIds{const_cast<EntityId *>(v.data()), v.size(), 0};
}
inline std::vector<EntityId> Take(CadEntityIds &ids) {
    std::vector<EntityId> out(ids.items, ids.items + ids.len);
    std::free(ids.items);
    ids = CadEntityIds{nullptr, 0, 0};
    return out;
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

// A borrowed C view of a Model, valid while it lives and the Model is
// unchanged. `tables` picks which of the per-query arrays to build (the
// others stay empty); the vertex, edge, coedge and geometry tables are
// always there, as they cost nothing.
class ModelCView {
public:
    enum : unsigned { kLoops = 1, kFaces = 2, kShells = 4, kBodies = 8, kAll = 15 };
    inline explicit ModelCView(const Model &model, unsigned tables = kAll);
    ModelCView(const ModelCView &) = delete;
    ModelCView &operator=(const ModelCView &) = delete;
    const CadModel *get() const { return &m_; }

private:
    CadModel m_{};
    std::vector<CadLoop> loops_;
    std::vector<CadFace> faces_;
    std::vector<CadShell> shells_;
    std::vector<CadBody> bodies_;
};

class Model {
public:
    Model() = default;

    // --- Geometry ------------------------------------------------------
    int AddCurve(std::shared_ptr<const Curve3> curve) {
        curve_views_.Add(curve.get());
        curves_.push_back(std::move(curve));
        return static_cast<int>(curves_.size()) - 1;
    }
    int AddSurface(std::shared_ptr<const Surface> surface) {
        surface_views_.Add(surface.get());
        surfaces_.push_back(std::move(surface));
        return static_cast<int>(surfaces_.size()) - 1;
    }
    // A p-curve: a Curve3 in the z = 0 plane, x = u, y = v.
    int AddPCurve(std::shared_ptr<const Curve3> pcurve) {
        pcurve_views_.Add(pcurve.get());
        pcurves_.push_back(std::move(pcurve));
        return static_cast<int>(pcurves_.size()) - 1;
    }

    const Curve3 *CurveAt(int index) const { return At(curves_, index); }
    const Surface *SurfaceAt(int index) const { return At(surfaces_, index); }
    const Curve3 *PCurveAt(int index) const { return At(pcurves_, index); }
    int CurveCount() const { return static_cast<int>(curves_.size()); }
    int SurfaceCount() const { return static_cast<int>(surfaces_.size()); }
    int PCurveCount() const { return static_cast<int>(pcurves_.size()); }

    // --- Topology creation ---------------------------------------------
    EntityId AddVertex(const Vec3d &point, double tolerance = 1e-7) {
        Vertex v;
        v.id = static_cast<EntityId>(vertices_.size());
        v.point = point;
        v.tolerance = tolerance;
        vertices_.push_back(v);
        return v.id;
    }
    EntityId AddEdge(int curve, EntityId start_vertex, EntityId end_vertex, double t_start, double t_end,
                     double tolerance = 1e-7) {
        Edge e;
        e.id = static_cast<EntityId>(edges_.size());
        e.curve = curve;
        e.start_vertex = start_vertex;
        e.end_vertex = end_vertex;
        e.t_start = t_start;
        e.t_end = t_end;
        e.tolerance = tolerance;
        edges_.push_back(e);
        return e.id;
    }
    EntityId AddCoEdge(EntityId edge, Orientation orientation, int pcurve = -1) {
        CoEdge c;
        c.id = static_cast<EntityId>(coedges_.size());
        c.edge = edge;
        c.orientation = orientation;
        c.pcurve = pcurve;
        coedges_.push_back(c);
        return c.id;
    }
    EntityId AddLoop(const std::vector<EntityId> &coedges, bool is_outer = true) {
        Loop l;
        l.id = static_cast<EntityId>(loops_.size());
        l.coedges = coedges;
        l.is_outer = is_outer;
        loops_.push_back(l);
        // Back-link, so a coedge can find its loop without a search.
        for (EntityId c : coedges) {
            if (CoEdge *coedge = GetCoEdge(c)) coedge->loop = l.id;
        }
        return l.id;
    }
    EntityId AddFace(int surface, Orientation orientation, const std::vector<EntityId> &loops,
                     const std::string &name = "", double tolerance = 1e-7) {
        Face f;
        f.id = static_cast<EntityId>(faces_.size());
        f.surface = surface;
        f.orientation = orientation;
        f.loops = loops;
        f.name = name;
        f.tolerance = tolerance;
        faces_.push_back(f);
        for (EntityId l : loops) {
            if (Loop *loop = GetLoop(l)) loop->face = f.id;
        }
        return f.id;
    }
    EntityId AddShell(const std::vector<EntityId> &faces, bool is_outer = true) {
        Shell s;
        s.id = static_cast<EntityId>(shells_.size());
        s.faces = faces;
        s.is_outer = is_outer;
        shells_.push_back(s);
        for (EntityId f : faces) {
            if (Face *face = GetFace(f)) face->shell = s.id;
        }
        return s.id;
    }
    EntityId AddBody(const std::vector<EntityId> &shells, const std::string &name = "") {
        Body b;
        b.id = static_cast<EntityId>(bodies_.size());
        b.shells = shells;
        b.name = name;
        bodies_.push_back(b);
        for (EntityId s : shells) {
            if (Shell *shell = GetShell(s)) shell->body = b.id;
        }
        return b.id;
    }

    // --- Access ---------------------------------------------------------
    // Return nullptr for an unknown id (see cad_model_vertex).
    const Vertex *GetVertex(EntityId id) const { return Lookup(vertices_, id); }
    const Edge *GetEdge(EntityId id) const { return Lookup(edges_, id); }
    const CoEdge *GetCoEdge(EntityId id) const { return Lookup(coedges_, id); }
    const Loop *GetLoop(EntityId id) const { return Lookup(loops_, id); }
    const Face *GetFace(EntityId id) const { return Lookup(faces_, id); }
    const Shell *GetShell(EntityId id) const { return Lookup(shells_, id); }
    const Body *GetBody(EntityId id) const { return Lookup(bodies_, id); }
    Vertex *GetVertex(EntityId id) { return Lookup(vertices_, id); }
    Edge *GetEdge(EntityId id) { return Lookup(edges_, id); }
    CoEdge *GetCoEdge(EntityId id) { return Lookup(coedges_, id); }
    Loop *GetLoop(EntityId id) { return Lookup(loops_, id); }
    Face *GetFace(EntityId id) { return Lookup(faces_, id); }
    Shell *GetShell(EntityId id) { return Lookup(shells_, id); }
    Body *GetBody(EntityId id) { return Lookup(bodies_, id); }

    const std::vector<Vertex> &Vertices() const { return vertices_; }
    const std::vector<Edge> &Edges() const { return edges_; }
    const std::vector<CoEdge> &CoEdges() const { return coedges_; }
    const std::vector<Loop> &Loops() const { return loops_; }
    const std::vector<Face> &Faces() const { return faces_; }
    const std::vector<Shell> &Shells() const { return shells_; }
    const std::vector<Body> &Bodies() const { return bodies_; }

    // --- Derived queries (see the cad_model_* functions) -----------------
    std::vector<EntityId> CoEdgesOfEdge(EntityId edge) const {
        return Ids(0, [&](const CadModel *m, CadEntityIds *o) { cad_model_coedges_of_edge(m, edge, o); });
    }
    std::vector<EntityId> FacesOfEdge(EntityId edge) const {
        return Ids(ModelCView::kLoops,
                   [&](const CadModel *m, CadEntityIds *o) { cad_model_faces_of_edge(m, edge, o); });
    }
    std::vector<EntityId> EdgesOfFace(EntityId face) const {
        return Ids(ModelCView::kLoops | ModelCView::kFaces,
                   [&](const CadModel *m, CadEntityIds *o) { cad_model_edges_of_face(m, face, o); });
    }
    std::vector<EntityId> EdgesOfShell(EntityId shell) const {
        return Ids(ModelCView::kLoops | ModelCView::kFaces | ModelCView::kShells,
                   [&](const CadModel *m, CadEntityIds *o) { cad_model_edges_of_shell(m, shell, o); });
    }
    std::vector<EntityId> VerticesOfShell(EntityId shell) const {
        return Ids(ModelCView::kLoops | ModelCView::kFaces | ModelCView::kShells,
                   [&](const CadModel *m, CadEntityIds *o) { cad_model_vertices_of_shell(m, shell, o); });
    }

    TopologyCounts CountsOfShell(EntityId shell) const {
        const ModelCView v(*this, ModelCView::kLoops | ModelCView::kFaces | ModelCView::kShells);
        return topology_detail::FromC(cad_model_counts_of_shell(v.get(), shell));
    }
    TopologyCounts CountsOfBody(EntityId body) const {
        const ModelCView v(*this);
        return topology_detail::FromC(cad_model_counts_of_body(v.get(), body));
    }

    Vec3d EdgePoint(EntityId edge, double t) const {
        const ModelCView v(*this, 0);
        return FromC(cad_model_edge_point(v.get(), edge, t));
    }
    Vec3d EdgeStartPoint(EntityId edge) const {
        const ModelCView v(*this, 0);
        return FromC(cad_model_edge_start_point(v.get(), edge));
    }
    Vec3d EdgeEndPoint(EntityId edge) const {
        const ModelCView v(*this, 0);
        return FromC(cad_model_edge_end_point(v.get(), edge));
    }
    Vec3d CoEdgeStartPoint(EntityId coedge) const {
        const ModelCView v(*this, 0);
        return FromC(cad_model_coedge_start_point(v.get(), coedge));
    }
    Vec3d CoEdgeEndPoint(EntityId coedge) const {
        const ModelCView v(*this, 0);
        return FromC(cad_model_coedge_end_point(v.get(), coedge));
    }
    EntityId CoEdgeStartVertex(EntityId coedge) const {
        const ModelCView v(*this, 0);
        return cad_model_coedge_start_vertex(v.get(), coedge);
    }
    EntityId CoEdgeEndVertex(EntityId coedge) const {
        const ModelCView v(*this, 0);
        return cad_model_coedge_end_vertex(v.get(), coedge);
    }

    Vec3d FaceNormal(EntityId face, double u, double v) const {
        const ModelCView w(*this, ModelCView::kFaces);
        return FromC(cad_model_face_normal(w.get(), face, u, v));
    }

    Box3d Bounds() const {
        const ModelCView v(*this, ModelCView::kFaces);
        return FromC(cad_model_bounds(v.get()));
    }
    Box3d BoundsOfFace(EntityId face) const {
        const ModelCView v(*this, ModelCView::kFaces);
        return FromC(cad_model_bounds_of_face(v.get(), face));
    }

    // Runs a C builder on an owned model padded to this one's sizes, then
    // takes the entries it appended. The builder must not touch existing
    // entities (the primitives do not).
    template <class F>
    bool BuildInC(F build) {
        CadModel c;
        cad_model_init(&c);
        const CadModelSizes before{vertices_.size(), edges_.size(), coedges_.size(), loops_.size(),
                                   faces_.size(),    shells_.size(), bodies_.size(), curves_.size(),
                                   surfaces_.size(), pcurves_.size()};
        cad_model_pad_to(&c, &before);
        const bool ok = build(&c);
        if (ok) TakeFrom(c, before);
        cad_model_free(&c);
        return ok;
    }

private:
    friend class ModelCView;

    template <typename T>
    static T *Lookup(std::vector<T> &items, EntityId id) {
        if (id < 0 || static_cast<std::size_t>(id) >= items.size()) return nullptr;
        return &items[static_cast<std::size_t>(id)];
    }
    template <typename T>
    static const T *Lookup(const std::vector<T> &items, EntityId id) {
        if (id < 0 || static_cast<std::size_t>(id) >= items.size()) return nullptr;
        return &items[static_cast<std::size_t>(id)];
    }
    template <typename T>
    static const T *At(const std::vector<std::shared_ptr<const T>> &items, int index) {
        if (index < 0 || static_cast<std::size_t>(index) >= items.size()) return nullptr;
        return items[static_cast<std::size_t>(index)].get();
    }
    template <class F>
    std::vector<EntityId> Ids(unsigned tables, F query) const {
        const ModelCView v(*this, tables);
        CadEntityIds out{nullptr, 0, 0};
        query(v.get(), &out);
        return topology_detail::Take(out);
    }
    static std::vector<EntityId> FromIds(const CadEntityIds &ids) {
        return std::vector<EntityId>(ids.items, ids.items + ids.len);
    }
    void TakeFrom(const CadModel &c, const CadModelSizes &from) {
        for (std::size_t i = from.vertices; i < c.vertices.len; ++i) {
            const CadVertex &s = c.vertices.items[i];
            Vertex v;
            v.id = s.id;
            v.point = cad::FromC(s.point);
            v.tolerance = s.tolerance;
            vertices_.push_back(v);
        }
        for (std::size_t i = from.edges; i < c.edges.len; ++i) {
            const CadEdge &s = c.edges.items[i];
            Edge e;
            e.id = s.id;
            e.curve = s.curve;
            e.start_vertex = s.start_vertex;
            e.end_vertex = s.end_vertex;
            e.t_start = s.t_start;
            e.t_end = s.t_end;
            e.tolerance = s.tolerance;
            edges_.push_back(e);
        }
        for (std::size_t i = from.coedges; i < c.coedges.len; ++i) {
            const CadCoEdge &s = c.coedges.items[i];
            CoEdge e;
            e.id = s.id;
            e.edge = s.edge;
            e.orientation = s.orientation == CAD_FORWARD ? Orientation::Forward : Orientation::Reversed;
            e.pcurve = s.pcurve;
            e.loop = s.loop;
            coedges_.push_back(e);
        }
        for (std::size_t i = from.loops; i < c.loops.len; ++i) {
            const CadLoop &s = c.loops.items[i];
            Loop l;
            l.id = s.id;
            l.coedges = FromIds(s.coedges);
            l.face = s.face;
            l.is_outer = s.is_outer;
            loops_.push_back(std::move(l));
        }
        for (std::size_t i = from.faces; i < c.faces.len; ++i) {
            const CadFace &s = c.faces.items[i];
            Face f;
            f.id = s.id;
            f.surface = s.surface;
            f.orientation = s.orientation == CAD_FORWARD ? Orientation::Forward : Orientation::Reversed;
            f.loops = FromIds(s.loops);
            f.shell = s.shell;
            f.tolerance = s.tolerance;
            if (s.name != nullptr) f.name = s.name;
            faces_.push_back(std::move(f));
        }
        for (std::size_t i = from.shells; i < c.shells.len; ++i) {
            const CadShell &s = c.shells.items[i];
            Shell sh;
            sh.id = s.id;
            sh.faces = FromIds(s.faces);
            sh.is_outer = s.is_outer;
            sh.body = s.body;
            shells_.push_back(std::move(sh));
        }
        for (std::size_t i = from.bodies; i < c.bodies.len; ++i) {
            const CadBody &s = c.bodies.items[i];
            Body b;
            b.id = s.id;
            b.shells = FromIds(s.shells);
            if (s.name != nullptr) b.name = s.name;
            bodies_.push_back(std::move(b));
        }
        for (std::size_t i = from.curves; i < c.curves.len; ++i) {
            const CadCurve3 *g = c.curves.items[i];
            AddCurve(g != nullptr ? std::shared_ptr<const Curve3>(CurveFromC(*g)) : nullptr);
        }
        for (std::size_t i = from.surfaces; i < c.surfaces.len; ++i) {
            const CadSurface *g = c.surfaces.items[i];
            AddSurface(g != nullptr ? std::shared_ptr<const Surface>(SurfaceFromC(*g)) : nullptr);
        }
        for (std::size_t i = from.pcurves; i < c.pcurves.len; ++i) {
            const CadCurve3 *g = c.pcurves.items[i];
            AddPCurve(g != nullptr ? std::shared_ptr<const Curve3>(CurveFromC(*g)) : nullptr);
        }
    }

    std::vector<Vertex> vertices_;
    std::vector<Edge> edges_;
    std::vector<CoEdge> coedges_;
    std::vector<Loop> loops_;
    std::vector<Face> faces_;
    std::vector<Shell> shells_;
    std::vector<Body> bodies_;
    std::vector<std::shared_ptr<const Curve3>> curves_;
    std::vector<std::shared_ptr<const Surface>> surfaces_;
    std::vector<std::shared_ptr<const Curve3>> pcurves_;
    // The geometry's C views, one per entry above (see the shim note).
    topology_detail::CurveViews curve_views_;
    topology_detail::SurfaceViews surface_views_;
    topology_detail::CurveViews pcurve_views_;
};

inline ModelCView::ModelCView(const Model &model, unsigned tables) {
    m_.vertices = CadVertices{reinterpret_cast<CadVertex *>(const_cast<Vertex *>(model.vertices_.data())),
                              model.vertices_.size(), 0};
    m_.edges = CadEdges{reinterpret_cast<CadEdge *>(const_cast<Edge *>(model.edges_.data())), model.edges_.size(), 0};
    m_.coedges = CadCoEdges{reinterpret_cast<CadCoEdge *>(const_cast<CoEdge *>(model.coedges_.data())),
                            model.coedges_.size(), 0};
    const auto orient = [](Orientation o) { return o == Orientation::Forward ? CAD_FORWARD : CAD_REVERSED; };
    if (tables & kLoops) {
        loops_.reserve(model.loops_.size());
        for (const Loop &l : model.loops_)
            loops_.push_back(CadLoop{l.id, topology_detail::Ids(l.coedges), l.face, l.is_outer});
        m_.loops = CadLoops{loops_.data(), loops_.size(), 0};
    }
    if (tables & kFaces) {
        faces_.reserve(model.faces_.size());
        for (const Face &f : model.faces_)
            faces_.push_back(CadFace{f.id, f.surface, orient(f.orientation), topology_detail::Ids(f.loops), f.shell,
                                     f.tolerance, const_cast<char *>(f.name.c_str())});
        m_.faces = CadFaces{faces_.data(), faces_.size(), 0};
    }
    if (tables & kShells) {
        shells_.reserve(model.shells_.size());
        for (const Shell &s : model.shells_)
            shells_.push_back(CadShell{s.id, topology_detail::Ids(s.faces), s.is_outer, s.body});
        m_.shells = CadShells{shells_.data(), shells_.size(), 0};
    }
    if (tables & kBodies) {
        bodies_.reserve(model.bodies_.size());
        for (const Body &b : model.bodies_)
            bodies_.push_back(CadBody{b.id, topology_detail::Ids(b.shells), const_cast<char *>(b.name.c_str())});
        m_.bodies = CadBodies{bodies_.data(), bodies_.size(), 0};
    }
    m_.curves = CadCurvePtrs{const_cast<CadCurve3 **>(model.curve_views_.table.data()),
                             model.curve_views_.table.size(), 0};
    m_.surfaces = CadSurfacePtrs{const_cast<CadSurface **>(model.surface_views_.table.data()),
                                 model.surface_views_.table.size(), 0};
    m_.pcurves = CadCurvePtrs{const_cast<CadCurve3 **>(model.pcurve_views_.table.data()),
                              model.pcurve_views_.table.size(), 0};
}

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
