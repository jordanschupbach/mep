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
typedef struct CadTessellationMesh {
    CadVec3s positions;
    CadVec3s normals;
    // 3 per triangle, indices into positions.
    CadInts indices;
    // Which face each triangle came from, so a viewer can colour or pick
    // by face and a diagnostic can say where a bad triangle came from.
    CadEntityIds triangle_face;
} CadTessellationMesh;

void cad_tessellation_mesh_free(CadTessellationMesh *mesh);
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

namespace cad {

struct TessellationOptions {
    double chord_tolerance = 1e-2;
    double angle_tolerance = 0.35;
    int max_triangles_per_face = 20000;
    Tolerance tolerance;
};

struct TessellationMesh {
    std::vector<Vec3d> positions;
    std::vector<Vec3d> normals;
    std::vector<int> indices;
    std::vector<EntityId> triangle_face;

    int VertexCount() const { return static_cast<int>(positions.size()); }
    int TriangleCount() const { return static_cast<int>(indices.size() / 3); }

    // A borrowed C view of the vectors (Vec3d and CadVec3 share a layout).
    CadTessellationMesh View() const {
        CadTessellationMesh m;
        m.positions = CadVec3s{const_cast<CadVec3 *>(reinterpret_cast<const CadVec3 *>(positions.data())),
                               positions.size(), positions.size()};
        m.normals = CadVec3s{const_cast<CadVec3 *>(reinterpret_cast<const CadVec3 *>(normals.data())),
                             normals.size(), normals.size()};
        m.indices = CadInts{const_cast<int *>(indices.data()), indices.size(), indices.size()};
        m.triangle_face = CadEntityIds{const_cast<CadEntityId *>(triangle_face.data()), triangle_face.size(),
                                       triangle_face.size()};
        return m;
    }
    double SignedVolume() const {
        const CadTessellationMesh m = View();
        return cad_tessellation_mesh_signed_volume(&m);
    }
    bool IsClosed() const {
        const CadTessellationMesh m = View();
        return cad_tessellation_mesh_is_closed(&m);
    }
};

namespace tessellate_detail {
inline CadTessellationOptions ToC(const TessellationOptions &o) {
    return CadTessellationOptions{o.chord_tolerance, o.angle_tolerance, o.max_triangles_per_face,
                                  cad::ToC(o.tolerance)};
}
template <class F>
bool Run(const Model &model, TessellationMesh *out, std::string *error, F tessellate) {
    const ModelCView view(model);
    CadTessellationMesh mesh{};
    Str e = str_from(mepc::sv(*error));
    const bool ok = tessellate(view.get(), &mesh, &e);
    const int base = out->VertexCount();
    for (std::size_t i = 0; i < mesh.positions.len; ++i) out->positions.push_back(cad::FromC(mesh.positions.items[i]));
    for (std::size_t i = 0; i < mesh.normals.len; ++i) out->normals.push_back(cad::FromC(mesh.normals.items[i]));
    for (std::size_t i = 0; i < mesh.indices.len; ++i) out->indices.push_back(base + mesh.indices.items[i]);
    out->triangle_face.insert(out->triangle_face.end(), mesh.triangle_face.items,
                              mesh.triangle_face.items + mesh.triangle_face.len);
    *error = mepc::take_std(e);
    cad_tessellation_mesh_free(&mesh);
    return ok;
}
}  // namespace tessellate_detail

// Tessellates one face. Its edges are tessellated for it, which is
// correct but gives no sharing and therefore no watertightness across
// faces.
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
