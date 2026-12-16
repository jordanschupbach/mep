#ifndef MEP_FEM_MESH_H
#define MEP_FEM_MESH_H

#include "cad_math.h"
#include "cad_nurbs.h"
#include "cad_topology.h"
#include "fem_model.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Meshing: the CAD to FEM bridge (plans/CAD_FEM_PLAN.md Part G).
//
// THIS PART IS WHY THE TWO HALVES ARE IN ONE PROGRAM. A mesher that
// reads a tessellation is a mesher that has already lost: it can only
// place nodes on triangles somebody else chose, so a fillet gets however
// many elements across it that the *viewer's* chord tolerance happened to
// produce, and a mid-side node on a curved boundary can only be put on a
// chord rather than on the surface. Meshing from the B-rep means the
// sizing field can ask a face what its curvature is, the surface mesher
// can work in the face's own parameters, and Part G.5 can project a
// mid-edge node onto the exact surface. None of those is available from a
// mesh file, and together they are the whole argument for the coupling.
//
// The order below is the order the plan gives and the order the pieces
// depend on each other: a size field, then a mesh of each face, then the
// volume between them, then quality, then curvature.

// --- G.1: the sizing field ---------------------------------------------

// LOCAL REFINEMENTS, APPLIED AFTER THE FIELD IS BUILT AND BEFORE IT
// IS SMOOTHED. This is how an error estimator's verdict reaches the
// mesher (Part J.5) without the mesher knowing what an error
// estimator is, and it is the same door Part H.2's "mesh this named
// face at 0.5" goes through. A list rather than a callback because a
// meshing run has to be reproducible from its options alone.
typedef struct FemRefinement {
    CadVec3 centre;
    double radius;
    double size;
} FemRefinement;

typedef struct FemRefinements {
    FemRefinement *items;
    size_t len, cap;
} FemRefinements;

// The options own `refinements` (fem_sizing_options_free releases it);
// FEM_SIZING_OPTIONS_INIT is HEAD's defaults with none.
typedef struct FemSizingOptions {
    // The size to aim for away from any feature. Zero means "work it out
    // from the body", which is what a caller who has not thought about it
    // wants and is a twentieth of the body's diagonal.
    double target;
    // Hard bounds. Zero means derived: a hundredth and twice the target.
    double min_size;
    double max_size;
    // How much a curved face may turn across one element, in radians.
    // This is what puts elements across a fillet: a face of radius r gets
    // a size of about r * angle there, whatever the target says.
    double curvature_angle;
    // The largest ratio allowed between the sizes at two neighbouring
    // points. Without it a field seeded from a small feature jumps
    // straight back to the target and the elements next to the feature
    // are badly graded.
    double growth;
    // Look for thin walls, and size across them so that a thin part gets
    // at least a couple of elements through its thickness rather than one
    // badly shaped one.
    bool thin_wall;
    int thin_wall_elements;
    // How finely the octree may divide. A guard rather than a tuning
    // knob: eight levels is a million cells.
    int max_depth;
    FemRefinements refinements;
} FemSizingOptions;

#define FEM_SIZING_OPTIONS_INIT {0.0, 0.0, 0.0, 0.35, 1.5, true, 2, 8, {NULL, 0, 0}}

void fem_sizing_options_free(FemSizingOptions *o);
// Replaces `*dst` (freeing what it held) with a deep copy of `*src`.
void fem_sizing_options_copy(FemSizingOptions *dst, const FemSizingOptions *src);

// A background octree carrying a target element size.
//
// Deliberately a *background* structure rather than something attached to
// the geometry: the volume mesher asks for a size at points that are not
// on any face, and a field that could only answer on the boundary would
// have nothing to say about the interior.
typedef struct FemSizingCell {
    CadBox3 box;
    double size;
    int children[8];  // all -1 for a leaf
} FemSizingCell;

typedef struct FemSizingCells {
    FemSizingCell *items;
    size_t len, cap;
} FemSizingCells;

// fem_sizing_field_init gives an empty field (target 1, min 0.01, max 2,
// growth 1.5, depth 8, an empty extent); fem_sizing_field_free releases
// it. The fields are read directly; only these functions write them.
typedef struct FemSizingField {
    FemSizingCells cells;
    CadBox3 extent;
    double target;
    double min_size;
    double max_size;
    double growth;
    int max_depth;
} FemSizingField;

void fem_sizing_field_init(FemSizingField *f);
void fem_sizing_field_free(FemSizingField *f);
// Replaces `*dst` (freeing what it held) with a deep copy of `*src`.
void fem_sizing_field_copy(FemSizingField *dst, const FemSizingField *src);
// Clears `*error` first.
bool fem_sizing_field_build(FemSizingField *f, const CadModel *model, const CadEntityId *bodies, size_t body_count,
                            const FemSizingOptions *options, Str *error);
// The target size at a point. Defined everywhere, including outside
// the body, because the volume mesher asks about circumcentres that
// may briefly wander out.
double fem_sizing_field_at(const FemSizingField *f, CadVec3 point);
// A local override: everything within `radius` of `centre` is sized
// at `size` or finer. This is how Part H.2's "mesh this named face at
// 0.5" will reach the mesher without the mesher knowing what a name
// is.
void fem_sizing_field_refine(FemSizingField *f, CadVec3 centre, double radius, double size);
// Re-applies the growth limit. Called by fem_sizing_field_build; call it
// again after the last refine.
void fem_sizing_field_smooth(FemSizingField *f);

// --- G.2: the surface mesh ----------------------------------------------

// One triangle of the surface mesh, tagged with the CAD face it came
// from. The tag is not decoration: Part H.2 attaches loads and restraints
// to faces, and a mesh that had forgotten which face each triangle
// belonged to could not carry them.
typedef struct FemSurfaceTriangle {
    int a, b, c;
    CadEntityId face;
} FemSurfaceTriangle;

typedef struct FemSurfaceTriangles {
    FemSurfaceTriangle *items;
    size_t len, cap;
} FemSurfaceTriangles;

// Where each node came from, for Part G.5's projection: the face and
// its (u, v) for an interior node, the edge and its parameter for one
// on an edge, and CAD_NO_ENTITY for a vertex node.
typedef struct FemProvenance {
    CadEntityId face;
    CadEntityId edge;
    CadEntityId vertex;
    double u, v;  // face parameters, or t in u for an edge
} FemProvenance;

#define FEM_PROVENANCE_INIT {CAD_NO_ENTITY, CAD_NO_ENTITY, CAD_NO_ENTITY, 0.0, 0.0}

typedef struct FemProvenances {
    FemProvenance *items;
    size_t len, cap;
} FemProvenances;

// Zero-initialised is empty; fem_surface_mesh_free releases it.
typedef struct FemSurfaceMesh {
    CadVec3s nodes;
    FemProvenances provenance;
    FemSurfaceTriangles triangles;
} FemSurfaceMesh;

void fem_surface_mesh_free(FemSurfaceMesh *m);
// Every directed edge used once and its reverse once -- the same test
// Part B.5's tessellation has to pass, and for the same reason.
bool fem_surface_mesh_is_closed(const FemSurfaceMesh *m);
double fem_surface_mesh_signed_volume(const FemSurfaceMesh *m);

// Owns its sizing options' refinements (fem_surface_mesh_options_free).
typedef struct FemSurfaceMeshOptions {
    FemSizingOptions sizing;
    // The smallest angle a surface triangle may have, in degrees.
    // Ruppert's refinement terminates for anything up to about 20.7
    // degrees; past that it can cycle, so the cap is real rather than
    // cautious.
    double min_angle;
    // Refinement budget per face, so a pathological face cannot run away.
    int max_points_per_face;
    CadTolerance tolerance;
} FemSurfaceMeshOptions;

#define FEM_SURFACE_MESH_OPTIONS_INIT {FEM_SIZING_OPTIONS_INIT, 25.0, 20000, CAD_TOLERANCE_INIT}

void fem_surface_mesh_options_free(FemSurfaceMeshOptions *o);

// fem_mesh_report_init gives HEAD's defaults (not ok, everything zero);
// fem_mesh_report_free releases it.
typedef struct FemMeshReport {
    bool ok;
    Str error;
    StrList warnings;
    int nodes;
    int triangles;
    int tetrahedra;
    // Quality, as Part G.4 reports it.
    double min_dihedral;   // degrees
    double max_dihedral;
    double worst_aspect;
    double min_scaled_jacobian;
    int slivers;
    // Nodes the volume mesher added beyond the surface mesh's own. It
    // adds none today -- the boundary it produces is a re-triangulation
    // of the surface mesh's nodes rather than a recovery of its
    // triangles -- and the count is kept because refinement (Part G.4)
    // is where extra nodes will come from.
    int steiner_points;
    // Re-triangulations made to get rid of bad elements (Part G.4).
    int flips;
    // How many rounds of flip-and-smooth the quality repair needed. One
    // is the common case; more means the mesh was graded or thin enough
    // that the two had to take turns.
    int repair_rounds;
    // Surface nodes that turned out to be the same point and were merged.
    // Reported rather than silent: a mesh that needed welding came from
    // geometry whose edges very nearly coincide, and that is worth
    // knowing even though the mesh is now sound.
    int welded_nodes;
    // The smallest angle of any boundary triangle, in degrees. Reported
    // beside the dihedral because when a volume mesh is bad the first
    // question is always whether the surface it was built on was bad
    // first, and a tetrahedron cannot be better than the triangle it
    // stands on.
    double min_surface_angle;
    // Raising the order (Part G.5): how many mid-side nodes there are,
    // how many of them the exact geometry actually moved off the straight
    // position, and how many had to be walked back towards it to keep
    // their elements from turning inside out.
    int mid_nodes;
    int mid_nodes_curved;
    int mid_nodes_backed_off;
} FemMeshReport;

void fem_mesh_report_init(FemMeshReport *r);
void fem_mesh_report_free(FemMeshReport *r);

// Meshes every face of the bodies, sharing the nodes on edges between
// them so that adjacent faces match node for node -- which is what makes
// the result a closed surface rather than a pile of unrelated patches,
// and is the single most common thing a naive per-face mesher gets wrong.
bool fem_mesh_surface(const CadModel *model, const CadEntityId *bodies, size_t body_count,
                      const FemSurfaceMeshOptions *options, const FemSizingField *sizing, FemSurfaceMesh *out,
                      FemMeshReport *report);

// --- G.3 and G.4: the volume mesh ---------------------------------------

typedef struct FemTetrahedron {
    int a, b, c, d;
} FemTetrahedron;

typedef struct FemTetrahedra {
    FemTetrahedron *items;
    size_t len, cap;
} FemTetrahedra;

// THE EIGHT-NODE ORDERING, ONCE, EXPLICITLY. The one every mesh format
// and every element library uses: nodes 0-3 go round one face, nodes 4-7
// round the opposite face in the same rotational sense, and node 4 sits
// across from node 0. Wound so that 0-1-2-3 seen from *outside* the
// element turns clockwise -- equivalently, the 0-1-2-3 face's outward
// normal points away from 4-5-6-7 -- which is what makes the Jacobian
// positive. Getting this wrong gives a mesh that looks right, measures
// right and solves to nonsense.
typedef struct FemHexahedron {
    int n[8];
} FemHexahedron;

typedef struct FemHexahedra {
    FemHexahedron *items;
    size_t len, cap;
} FemHexahedra;

// A quadrilateral of a hex mesh's boundary, tagged with its CAD face for
// the same reason SurfaceTriangle is: Part H.2 attaches loads to faces,
// not to nodes.
typedef struct FemSurfaceQuad {
    int a, b, c, d;
    CadEntityId face;
} FemSurfaceQuad;

typedef struct FemSurfaceQuads {
    FemSurfaceQuad *items;
    size_t len, cap;
} FemSurfaceQuads;

// A ten-node tetrahedron (the four corners, then the six mid-edge nodes)
// and a six-node triangle (three corners, then the middles of ab, bc, ca).
typedef struct FemTet10 {
    int n[10];
} FemTet10;

typedef struct FemTet10s {
    FemTet10 *items;
    size_t len, cap;
} FemTet10s;

typedef struct FemTri6 {
    int n[6];
} FemTri6;

typedef struct FemTri6s {
    FemTri6 *items;
    size_t len, cap;
} FemTri6s;

// Zero-initialised is empty; fem_volume_mesh_free releases it.
typedef struct FemVolumeMesh {
    CadVec3s nodes;
    FemProvenances provenance;
    FemTetrahedra tets;
    // For a second-order mesh: the ten-node connectivity, with the
    // mid-edge nodes appended to `nodes`. Empty for a first-order mesh.
    FemTet10s tets10;
    // Surface triangles of the finished volume mesh, still tagged with
    // their CAD face so that Part H.2 can attach conditions to them.
    FemSurfaceTriangles boundary;
    // Part G.6's hexahedra, and the quadrilaterals of their boundary.
    // Empty for a tetrahedral mesh. A mesh carries one or the other; the
    // sweeper writes these and the tetrahedral mesher writes the others,
    // and nothing yet produces both at once.
    FemHexahedra hexes;
    FemSurfaceQuads boundary_quads;
    // The same triangles as six-node ones, in the order `boundary` is in:
    // the three corners, then the middles of edges ab, bc and ca. Empty
    // for a first-order mesh. A pressure on a curved face is applied to
    // these, so that it acts on the curve and not on its chords.
    FemTri6s boundary6;

} FemVolumeMesh;

void fem_volume_mesh_free(FemVolumeMesh *m);

typedef struct FemVolumeMeshOptions {
    FemSurfaceMeshOptions surface;
    // Insert interior points to the sizing field. Off gives a mesh whose
    // only nodes are on the boundary, which is what a thin part wants and
    // what a blocky one very much does not.
    bool interior_points;
    // Quality improvement (Part G.4).
    bool smooth;
    int smoothing_passes;
    bool remove_slivers;
    // A mesh whose worst element is below this is reported rather than
    // returned as if it were fine. In degrees.
    double min_acceptable_dihedral;
} FemVolumeMeshOptions;

#define FEM_VOLUME_MESH_OPTIONS_INIT {FEM_SURFACE_MESH_OPTIONS_INIT, true, true, 3, true, 5.0}

void fem_volume_mesh_options_free(FemVolumeMeshOptions *o);

// The whole pipeline: size, surface, volume, quality.
bool fem_mesh_body(const CadModel *model, const CadEntityId *bodies, size_t body_count,
                   const FemVolumeMeshOptions *options, FemVolumeMesh *out, FemMeshReport *report);

// --- G.5: curved second-order elements ----------------------------------

// Adds mid-edge nodes and projects them onto the exact B-rep surface
// where the edge lies on one.
//
// THIS IS THE CONCRETE PAYOFF of keeping exact geometry, and the
// validity check is what makes it usable rather than merely clever: a
// mid-node projected onto a tight fillet can invert the element it
// belongs to, and an inverted element is worse than a straight one. Where
// that happens the node is backed off towards the straight position until
// the element is valid again, and the number of times that was needed is
// reported rather than hidden.
bool fem_make_second_order(const CadModel *model, FemVolumeMesh *mesh, FemMeshReport *report);

// The volume a second-order mesh actually encloses, integrated over its
// curved elements rather than read off their corners.
//
// This is the number that says whether curving the mid-side nodes did
// anything, and it is why it is worth exposing: a straight mesh of a
// sphere under-measures it by the sum of all the little caps between the
// chords and the surface, and a curved one should give most of that
// back. Zero for a first-order mesh, which has no curved elements to
// integrate over.
double fem_curved_volume(const FemVolumeMesh *mesh);

// Every second-order element's quadratic map is the right way out
// everywhere inside it, not merely at its corners -- which is a stronger
// question than the first-order one and cannot be answered by looking at
// the corner nodes, because a quadratic map folds in the middle. Called
// by fem_check_mesh, and worth calling directly after anything that moves a
// mid-side node. True for a first-order mesh, which has none.
bool fem_check_curvature(const FemVolumeMesh *mesh, Str *error);

// --- G.6: structured and hex meshing -------------------------------------

typedef struct FemSweepMeshOptions {
    FemSizingOptions sizing;
    // Layers through the sweep direction. Zero means work it out from the
    // sizing field.
    int layers;
    FemSurfaceMeshOptions surface;
    // Smoothing passes over the quadrilateral mesh of the source face,
    // before it is swept. Smoothing the profile once is worth far more
    // than smoothing the solid afterwards, because every layer inherits
    // it.
    int smoothing_passes;
} FemSweepMeshOptions;

#define FEM_SWEEP_MESH_OPTIONS_INIT {FEM_SIZING_OPTIONS_INIT, 0, FEM_SURFACE_MESH_OPTIONS_INIT, 6}

void fem_sweep_mesh_options_free(FemSweepMeshOptions *o);

// Sweeps a prismatic body into hexahedra: mesh the source face with
// quadrilaterals, then extrude it along the sweep direction.
//
// Restricted to what can be checked: a body of one planar source face,
// one planar target face parallel to it, and side faces joining them.
// That is every extruded profile Part E.2 produces, which is the case
// worth having -- Hex8 behaves far better than Tet4 under bending, and a
// prismatic part is exactly the sort that gets bent.
bool fem_mesh_sweep(const CadModel *model, CadEntityId body, const FemSweepMeshOptions *options,
                    FemVolumeMesh *out, FemMeshReport *report);

// --- G.7: verification ---------------------------------------------------

typedef struct FemMeshQuality {
    double min_dihedral;
    double max_dihedral;
    double worst_aspect;
    double min_scaled_jacobian;
    double min_volume;
    int inverted;
    int slivers;
    // A histogram of the minimum dihedral angle, in ten-degree bins, for
    // comparing one mesher's output against another's.
    int dihedral_histogram[18];
} FemMeshQuality;

// The scaled Jacobian of a hexahedron: the smallest, over its eight
// corners, of the triple product of the three edges there divided by
// their lengths. One for a cube, zero for a flattened element, negative
// for one turned inside out.
//
// This rather than a dihedral angle because it is what a hex is judged by
// everywhere: a hex has twenty-four face angles and no single worst one
// that means anything, while the Jacobian is exactly the quantity a
// solver's element routines divide by.
double fem_hex_scaled_jacobian(const CadVec3 *nodes, const FemHexahedron *hex);
double fem_hex_volume(const CadVec3 *nodes, const FemHexahedron *hex);

// Every hexahedron the right way out, every node it names existing, and
// the quadrilateral boundary closed -- each face belonging to one element
// or two, never three, and each edge of the boundary to exactly two
// boundary faces. Called by fem_check_mesh. True for a mesh with no hexahedra.
bool fem_check_hexes(const FemVolumeMesh *mesh, Str *error);

// The Delaunay tetrahedralisation of a point set, exposed on its own
// because it is the piece most worth testing without a body wrapped
// round it: a failure here and a failure in the meshing that uses it
// look identical from the outside and have nothing to do with each
// other.
// Replaces `*out`'s contents.
void fem_tetrahedralise_points(const CadVec3 *points, size_t count, FemTetrahedra *out);

FemMeshQuality fem_measure_quality(const FemVolumeMesh *mesh);
// Every element positive, the boundary closed, and the orientation
// consistent. Reports what is wrong rather than only that something is.
bool fem_check_mesh(const FemVolumeMesh *mesh, Str *error);

// The mesh as an analysis model. Only the element types fem_model.h knows
// survive; the rest is reported rather than silently dropped.
bool fem_to_analysis_model(const FemVolumeMesh *mesh, const FemMaterial *material, FemModel *out, Str *error);

#endif
