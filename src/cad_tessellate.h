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
#ifdef __cplusplus
#include "base/cxx_fields.h"
#define CAD_TESSELLATE_FIELD(cxx, c) cxx
#else
#define CAD_TESSELLATE_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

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
// C++ (cad::TessellationMesh) sees the same struct: each array reads like
// HEAD's std::vector (Vec3d positions and normals), with value semantics
// through cad_tessellation_mesh_init/_copy/_free.
typedef struct CadTessellationMesh {
    CAD_TESSELLATE_FIELD(mep_cxx::ListField<cad::Vec3d>, CadVec3s) positions;
    CAD_TESSELLATE_FIELD(mep_cxx::ListField<cad::Vec3d>, CadVec3s) normals;
    // 3 per triangle, indices into positions.
    CAD_TESSELLATE_FIELD(mep_cxx::ListField<int>, CadInts) indices;
    // Which face each triangle came from, so a viewer can colour or pick
    // by face and a diagnostic can say where a bad triangle came from.
    CAD_TESSELLATE_FIELD(mep_cxx::ListField<int>, CadEntityIds) triangle_face;
#ifdef __cplusplus
    CAD_VALUE_MEMBERS(CadTessellationMesh)
    int VertexCount() const { return static_cast<int>(positions.size()); }
    int TriangleCount() const { return static_cast<int>(indices.size() / 3); }
    // The C mesh: this struct.
    const CadTessellationMesh &View() const { return *this; }
    inline double SignedVolume() const;
    inline bool IsClosed() const;
#endif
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

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// The C++ mesh keeps HEAD's vectors (callers fill and read them). Each
// call tessellates into a fresh C mesh on a ModelCView and appends that to
// the caller's, its indices moved past the vertices already there.
#include <string>
#include <vector>

#include "base/cxx_shim.h"

static_assert(sizeof(mep_cxx::ListField<cad::Vec3d>) == sizeof(CadVec3s), "ListField must match CadVec3s");
static_assert(sizeof(mep_cxx::ListField<int>) == sizeof(CadEntityIds), "ListField must match CadEntityIds");

CAD_VALUE_DEFS(CadTessellationMesh, cad_tessellation_mesh)
inline double CadTessellationMesh::SignedVolume() const { return cad_tessellation_mesh_signed_volume(this); }
inline bool CadTessellationMesh::IsClosed() const { return cad_tessellation_mesh_is_closed(this); }

namespace cad {

struct TessellationOptions {
    double chord_tolerance = 1e-2;
    double angle_tolerance = 0.35;
    int max_triangles_per_face = 20000;
    Tolerance tolerance;
};

using TessellationMesh = ::CadTessellationMesh;

namespace tessellate_detail {
inline CadTessellationOptions ToC(const TessellationOptions &o) {
    return CadTessellationOptions{o.chord_tolerance, o.angle_tolerance, o.max_triangles_per_face,
                                  cad::ToC(o.tolerance)};
}
// HEAD appended to `out`: the C fills a fresh mesh, which is appended.
template <class F>
bool Run(const Model &model, TessellationMesh *out, std::string *error, F tessellate) {
    const ModelCView view(model);
    TessellationMesh mesh;
    Str e = str_from(mepc::sv(*error));
    const bool ok = tessellate(view.get(), &mesh, &e);
    cad_tessellation_mesh_append(out, &mesh);
    *error = mepc::take_std(e);
    return ok;
}
}  // namespace tessellate_detail

inline bool TessellateFace(const Model &model, EntityId face, const TessellationOptions &options,
                           TessellationMesh *out, std::string *error) {
    const CadTessellationOptions o = tessellate_detail::ToC(options);
    return tessellate_detail::Run(model, out, error, [&](const CadModel *m, CadTessellationMesh *mesh, Str *e) {
        return cad_tessellate_face(m, face, &o, mesh, e);
    });
}
// Tessellates a whole body, sharing edge samples across faces so the
// result is watertight.
inline bool TessellateBody(const Model &model, EntityId body, const TessellationOptions &options,
                           TessellationMesh *out, std::string *error) {
    const CadTessellationOptions o = tessellate_detail::ToC(options);
    return tessellate_detail::Run(model, out, error, [&](const CadModel *m, CadTessellationMesh *mesh, Str *e) {
        return cad_tessellate_body(m, body, &o, mesh, e);
    });
}
// Everything in the model.
inline bool TessellateModel(const Model &model, const TessellationOptions &options, TessellationMesh *out,
                            std::string *error) {
    const CadTessellationOptions o = tessellate_detail::ToC(options);
    return tessellate_detail::Run(model, out, error, [&](const CadModel *m, CadTessellationMesh *mesh, Str *e) {
        return cad_tessellate_model(m, &o, mesh, e);
    });
}

}  // namespace cad

#endif  // __cplusplus

#endif
