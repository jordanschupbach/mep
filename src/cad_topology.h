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
// is a heap object the model frees (the old C++ Model shared immutable
// geometry between copies through shared_ptr<const>).
//
// OWNERSHIP. Every array in a CadModel follows one rule: cap > 0 means
// the model owns it, cap == 0 means it is borrowed (a view of storage
// held elsewhere, which cad_model_free leaves alone). An owned loop,
// face, shell or body table owns its entries' names and id arrays; a
// borrowed one does not.
//
// Loops, faces, shells, bodies and the model have value semantics
// through their C init/copy/free. Each curve and surface is a heap object
// the model owns.



typedef int CadEntityId;
#define CAD_NO_ENTITY (-1)

// Which way a use runs relative to the thing it uses. For a CoEdge,
// FORWARD means the loop traverses the edge in the direction its curve is
// parameterized. For a Face, FORWARD means the surface's own normal is
// the face's outward normal.
typedef enum CadOrientation { CAD_FORWARD, CAD_REVERSED } CadOrientation;

static inline CadOrientation cad_orientation_flip(CadOrientation o) {
    return o == CAD_FORWARD ? CAD_REVERSED : CAD_FORWARD;
}

typedef struct CadEntityIds {
    CadEntityId *items;
    size_t len, cap;
} CadEntityIds;

#define CAD_ENTITY_IDS_INIT {NULL, 0, 0}

typedef struct CadVertex {
    CadEntityId id /* default: CAD_NO_ENTITY */;
    CadVec3 point;
    // Per-entity, not global. A vertex where three imported faces almost
    // meet legitimately has a looser tolerance than one this kernel just
    // constructed; see CadTolerance's own note in cad_math.h for why one
    // global epsilon cannot serve both.
    double tolerance /* default: 1e-7 */;
} CadVertex;

typedef struct CadEdge {
    CadEntityId id /* default: CAD_NO_ENTITY */;
    int curve /* default: -1 */;  // index into the model's curves
    CadEntityId start_vertex /* default: CAD_NO_ENTITY */;
    CadEntityId end_vertex /* default: CAD_NO_ENTITY */;
    // The piece of the curve this edge is, which need not be the curve's
    // whole domain -- one circle can carry several arcs.
    double t_start /* default: 0.0 */;
    double t_end /* default: 1.0 */;
    double tolerance /* default: 1e-7 */;
} CadEdge;

// A closed edge (a full circle bounding a disc) has the same vertex at
// both ends. Common enough that callers should test for it rather than
// assume two distinct vertices.
static inline bool cad_edge_is_closed(const CadEdge *e) {
    return e->start_vertex == e->end_vertex && e->start_vertex != CAD_NO_ENTITY;
}

typedef struct CadCoEdge {
    CadEntityId id /* default: CAD_NO_ENTITY */;
    CadEntityId edge /* default: CAD_NO_ENTITY */;
    CadOrientation orientation /* default: cad::Orientation::Forward */;
    // Index into the model's pcurves, or -1 if none has been built yet.
    // See cad_pcurve.h -- a p-curve is a curve confined to the z = 0
    // plane, where x is the face's u and y its v.
    int pcurve /* default: -1 */;
    CadEntityId loop /* default: CAD_NO_ENTITY */;
} CadCoEdge;

// Loops, faces, shells and bodies own their id lists (and names):
// cad_loop_init/_copy/_free and so on.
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
    Str name;  // optional, for diagnostics and Part B.4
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
    Str name;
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
// Frees what the model owns (see OWNERSHIP above), and its cache if any,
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
// Callers wanting the default tolerances pass 1e-7 for each tolerance. The add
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
// past them are freed).
typedef struct CadModelSizes {
    size_t vertices, edges, coedges, loops, faces, shells, bodies, curves, surfaces, pcurves;
} CadModelSizes;

CadModelSizes cad_model_sizes(const CadModel *m);
void cad_model_truncate(CadModel *m, const CadModelSizes *sizes);

#endif  // MEP_CAD_TOPOLOGY_H
