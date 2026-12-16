#ifndef MEP_CAD_TESSELLATE_H
#define MEP_CAD_TESSELLATE_H

#include "cad_math.h"
#include "cad_topology.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Tessellation (plans/CAD_FEM_PLAN.md Part B.5): turning a B-rep into
// triangles for display and export.
//
// This is the one-way bridge out of the CAD kernel. Everything upstream
// of it is exact; everything downstream is an approximation to a chosen
// tolerance, and nothing ever comes back. The mesh produced here is for
// *looking at* and for exporting to formats that only carry triangles --
// it is emphatically not the finite-element mesh, which Part G builds by
// a completely different route (metric-driven Delaunay refinement in
// parameter space, curved second-order elements projected back onto the
// exact surface). Confusing the two would give a structural analysis the
// accuracy of a viewport.
//
// The property that makes this non-trivial is watertightness. Two faces
// meeting along an edge must produce exactly the same points along it, or
// the mesh has cracks -- visible as light leaks in a render, and fatal to
// any volume computation. That is achieved by tessellating each *edge*
// once, shared, and having each face take its boundary points from there
// rather than from its own surface. The parameter-space coordinates are
// per-face (they must be -- each face sees the edge in its own
// parameters), but the 3D positions are one set of numbers used twice.


typedef struct CadTessellationOptions {
    // Maximum distance between the mesh and the true surface.
    double chord_tolerance;
    // Maximum turn between adjacent samples along an edge, in radians.
    double angle_tolerance;
    // Upper bound on refinement, so a pathological face cannot run away.
    int max_triangles_per_face;
    CadTolerance tolerance;
} CadTessellationOptions;

#define CAD_TESSELLATION_OPTIONS_INIT {1e-2, 0.35, 20000, CAD_TOLERANCE_INIT}

// A triangle mesh. Deliberately its own type rather than model3d_doc.h's
// MeshData: that type belongs to the polygonal modeler, and having the
// CAD kernel depend on it would couple two subsystems the plan
// specifically keeps apart. Converting is a copy of three arrays at the
// call site. A zeroed mesh is empty; cad_tessellation_mesh_free.
// Value semantics through cad_tessellation_mesh_init/_copy/_free.
typedef struct CadTessellationMesh {
    CadVec3s positions;
    CadVec3s normals;
    // 3 per triangle, indices into positions.
    CadInts indices;
    // Which face each triangle came from, so a viewer can colour or pick
    // by face and a diagnostic can say where a bad triangle came from.
    CadEntityIds triangle_face;
} CadTessellationMesh;

/** @brief An empty mesh. */
void cad_tessellation_mesh_init(CadTessellationMesh *mesh);
void cad_tessellation_mesh_free(CadTessellationMesh *mesh);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void cad_tessellation_mesh_copy(CadTessellationMesh *dst, const CadTessellationMesh *src);
/** @brief Appends `src`'s vertices and triangles to `dst`, its indices offset by dst's vertex count. */
void cad_tessellation_mesh_append(CadTessellationMesh *dst, const CadTessellationMesh *src);
int cad_tessellation_mesh_vertex_count(const CadTessellationMesh *mesh);
int cad_tessellation_mesh_triangle_count(const CadTessellationMesh *mesh);
// Signed volume of the mesh, by the divergence theorem over its
// triangles. For a correctly oriented closed mesh this is positive
// and converges to the solid's true volume -- which makes it the
// single strongest check available on a tessellation, since it is
// wrong if the mesh has a crack, if any triangle is wound backwards,
// or if the geometry was approximated too coarsely.
double cad_tessellation_mesh_signed_volume(const CadTessellationMesh *mesh);
// Every edge of the triangle mesh used exactly twice, in opposite
// directions. True exactly when the mesh is closed and consistently
// oriented; the direct test of watertightness.
bool cad_tessellation_mesh_is_closed(const CadTessellationMesh *mesh);

// The tessellators append to `out`. `error` is written only on the paths
// that report one (a face can succeed after a hole loop wrote one), so
// pass it in holding whatever the caller wants kept otherwise.
//
// Tessellates one face, tessellating its edges itself -- which is
// correct but gives no sharing and therefore no watertightness across
// faces.
bool cad_tessellate_face(const CadModel *model, CadEntityId face, const CadTessellationOptions *options,
                         CadTessellationMesh *out, Str *error);
// Tessellates a whole body, sharing edge samples across faces so the
// result is watertight.
bool cad_tessellate_body(const CadModel *model, CadEntityId body, const CadTessellationOptions *options,
                         CadTessellationMesh *out, Str *error);
// Everything in the model.
bool cad_tessellate_model(const CadModel *model, const CadTessellationOptions *options, CadTessellationMesh *out,
                          Str *error);

#endif
