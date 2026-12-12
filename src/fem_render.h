#ifndef MEP_FEM_RENDER_H
#define MEP_FEM_RENDER_H

#include "fem_result.h"
#include "fem_viz.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Result visualisation (plans/CAD_FEM_PLAN.md Part J.2).
//
// ONE DECOMPOSITION, AND EVERYTHING IS BUILT ON IT. Every element the
// library has is split into linear tetrahedra once, and then:
//
//   * the drawable surface is the boundary of that tetrahedralisation --
//     the faces belonging to exactly one tet -- so no per-element face
//     table is needed and no element type can be forgotten;
//   * an isosurface is marching tetrahedra over it;
//   * and a cut plane is *the same function*, because a plane section is
//     the isosurface of the signed distance to the plane. Writing them
//     as two routines would be writing the same polygon-through-a-tet
//     twice, and the second copy is where the two would disagree.
//
// Marching tetrahedra rather than marching cubes, and not only because
// the mesh is already tetrahedra: a tetrahedron has no ambiguous case.
// Marching cubes has fifteen, several of which admit two topologies, and
// choosing them inconsistently between neighbouring cells leaves holes in
// a surface that is supposed to be closed. A tetrahedron's four vertices
// admit exactly two shapes -- one vertex cut off, or two from two -- and
// neither has a choice in it.
//
// Deliberately produces plain float and index arrays rather than a
// gfx::Mesh: those belong to the renderer, and the FEM layer has no
// business depending on it. The arrays are already in the layout
// gfx::Mesh wants, so the caller's assembly is a memcpy.
#ifdef __cplusplus
extern "C" {
#endif

// One linear tetrahedron, as four node indices; one triangle, as three.
typedef struct FemTet {
    int v[4];
} FemTet;

typedef struct FemTets {
    FemTet *items;
    size_t len, cap;
} FemTets;

typedef struct FemTri {
    int v[3];
} FemTri;

typedef struct FemTris {
    FemTri *items;
    size_t len, cap;
} FemTris;

// Every element as linear tetrahedra over the model's own nodes. No
// points are invented, which is what lets a field be carried through
// without interpolation.
//
// A quadratic tetrahedron splits into eight sub-tetrahedra on its
// mid-edge nodes, so its curved faces are drawn as four triangles each
// and its curvature survives. A Hex20's does not: splitting it properly
// needs face and body centres, which are not nodes, so it is decomposed
// on its eight corners and drawn with straight edges. That is a real
// limitation and it is in the plan rather than hidden here.
//
// fem_tet_view_init gives an empty view; fem_tet_view_free releases it.
typedef struct FemTetView {
    FemTets tets;
    FemInts element_of_tet;
} FemTetView;

void fem_tet_view_init(FemTetView *v);
void fem_tet_view_free(FemTetView *v);

// `*out` is replaced (freeing what it held). On failure `*error` is
// written and `*out` keeps the tetrahedra of the elements before the one
// that could not be decomposed.
bool fem_decompose(const FemAnalysisModel *model, FemTetView *out, Str *error);

// The boundary triangles of a decomposition, wound so that the normal
// points out of the solid. `*out` is cleared first (its storage kept);
// never fails, and `error` is not touched.
bool fem_boundary_triangles(const FemAnalysisModel *model, const FemTetView *view, FemTris *out, Str *error);

typedef struct FemRenderOptions {
    // Displacements are typically microns on a part measured in metres,
    // so a true-scale deformed shape is indistinguishable from the
    // original. The default exaggerates until the largest displacement is
    // a fixed fraction of the model's diagonal, which keeps the picture
    // legible at any scale without the caller knowing anything about the
    // units.
    bool auto_scale;
    double auto_scale_fraction;
    double displacement_scale;
    bool undeformed;

    FemColorMap color_map;
    // Auto uses the field's own range over what is drawn. A fixed range is
    // what makes two load cases comparable by eye, which auto-ranging
    // actively prevents -- so it is offered rather than assumed.
    bool auto_range;
    double range_min;
    double range_max;

    // Draw only the part on the positive side of this plane. A cut-away,
    // as distinct from a section: the section is the flat face, this is
    // the solid behind it.
    bool clip;
    CadVec3 clip_point;
    CadVec3 clip_normal;
} FemRenderOptions;

#define FEM_RENDER_OPTIONS_INIT \
    {true, 0.08, 1.0, false, FEM_COLOR_MAP_VIRIDIS, true, 0.0, 0.0, false, {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}}

// fem_render_mesh_init gives an empty mesh (scale 1, everything else 0);
// fem_render_mesh_free releases it and leaves it as init does.
typedef struct FemRenderMesh {
    FemFloats positions;  // 3 per vertex
    FemFloats normals;    // 3 per vertex
    FemBytes colors;      // 4 per vertex, RGBA
    FemUints indices;     // 3 per triangle
    // Line segments, for vector plots and wireframes: 2 indices each,
    // into the same vertex arrays.
    FemUints line_indices;

    double field_min;
    double field_max;
    double scale_used;
    int vertex_count;
    int triangle_count;

    // Sums of the triangles' areas and of their signed contributions to
    // the enclosed volume. Not decoration: a surface whose area does not
    // match the geometry, or whose enclosed volume does not match the
    // model's, is a surface with holes or with a face wound backwards,
    // and neither is visible in a picture until it is too late.
    double area;
    double enclosed_volume;
} FemRenderMesh;

void fem_render_mesh_init(FemRenderMesh *m);
void fem_render_mesh_free(FemRenderMesh *m);

// In every renderer below, `displacement` holds `displacement_count`
// vectors (nodes past the end are not displaced) and each field holds
// `*_count` values, which must be one per node. `*out` is replaced
// (freeing what it held) before anything is checked, except where noted;
// on failure `*error` is written.

// The deformed outer surface, coloured by `values` (one per node, from
// `fem_sample_field`).
bool fem_render_surface(const FemAnalysisModel *model, const CadVec3 *displacement, size_t displacement_count,
                        const double *values, size_t value_count, const FemRenderOptions *options,
                        FemRenderMesh *out, Str *error);

// The flat section where a plane passes through the solid, coloured by
// the same values. The normal is the plane's; the section is drawn from
// both sides. A plane with no normal fails with `*out` untouched.
bool fem_render_section(const FemAnalysisModel *model, const CadVec3 *displacement, size_t displacement_count,
                        const double *values, size_t value_count, CadVec3 point, CadVec3 normal,
                        const FemRenderOptions *options, FemRenderMesh *out, Str *error);

// The surface where `values` equals `level`, coloured by a second field.
// Colouring by something other than the field being contoured is the
// whole point of an isosurface plot -- the shape of one field, painted
// with another -- so `colour_by` may be empty (`colour_count` 0) to colour
// by `values` itself, which is then a constant and draws flat.
bool fem_render_isosurface(const FemAnalysisModel *model, const CadVec3 *displacement, size_t displacement_count,
                           const double *values, size_t value_count, double level, const double *colour_by,
                           size_t colour_count, const FemRenderOptions *options, FemRenderMesh *out, Str *error);

typedef struct FemVectorOptions {
    // Draw one arrow per this many nodes. A vector at every node of a
    // real mesh is a solid block of colour, not a picture.
    int stride;
    bool auto_scale;
    double auto_scale_fraction;
    double scale;
    double head_fraction;
    FemColorMap color_map;
    bool auto_range;
    double range_min;
    double range_max;
} FemVectorOptions;

#define FEM_VECTOR_OPTIONS_INIT {1, true, 0.05, 1.0, 0.3, FEM_COLOR_MAP_VIRIDIS, true, 0.0, 0.0}

// Arrow glyphs, as line segments, coloured by magnitude. Used for
// displacement and for reaction forces, which is the plot that shows at a
// glance whether a model is held the way it was meant to be. `at` holds
// `at_count` positions and `vectors` `vector_count` vectors; the counts
// must agree.
bool fem_render_vectors(const FemAnalysisModel *model, const CadVec3 *at, size_t at_count, const CadVec3 *vectors,
                        size_t vector_count, const FemVectorOptions *options, FemRenderMesh *out, Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// HEAD's types, unchanged (callers build RenderMeshes of their own and
// push into their vectors); each call converts to C and back.
#include <array>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace fem {

struct TetView {
    std::vector<std::array<int, 4>> tets;
    std::vector<int> element_of_tet;
};

struct RenderOptions {
    bool auto_scale = true;
    double auto_scale_fraction = 0.08;
    double displacement_scale = 1.0;
    bool undeformed = false;

    ColorMap color_map = ColorMap::Viridis;
    bool auto_range = true;
    double range_min = 0.0;
    double range_max = 0.0;

    bool clip = false;
    cad::Vec3d clip_point;
    cad::Vec3d clip_normal{1, 0, 0};
};

struct RenderMesh {
    std::vector<float> positions;       // 3 per vertex
    std::vector<float> normals;         // 3 per vertex
    std::vector<unsigned char> colors;  // 4 per vertex, RGBA
    std::vector<unsigned int> indices;  // 3 per triangle
    std::vector<unsigned int> line_indices;

    double field_min = 0.0;
    double field_max = 0.0;
    double scale_used = 1.0;
    int vertex_count = 0;
    int triangle_count = 0;

    double area = 0.0;
    double enclosed_volume = 0.0;
};

struct VectorOptions {
    int stride = 1;
    bool auto_scale = true;
    double auto_scale_fraction = 0.05;
    double scale = 1.0;
    double head_fraction = 0.3;
    ColorMap color_map = ColorMap::Viridis;
    bool auto_range = true;
    double range_min = 0.0;
    double range_max = 0.0;
};

namespace render_detail {
// A C view of the nodes and elements of an AnalysisModel (all a renderer
// reads): node lists borrow the model's storage, so it is valid while the
// model lives and is unchanged.
class ModelView {
public:
    explicit ModelView(const AnalysisModel &m) {
        fem_analysis_model_init(&c_);
        c_.nodes = CadVec3s{reinterpret_cast<CadVec3 *>(const_cast<cad::Vec3d *>(m.nodes.data())), m.nodes.size(), 0};
        elements_.resize(m.elements.size());
        for (size_t i = 0; i < m.elements.size(); ++i) {
            elements_[i].shape = static_cast<FemElementShape>(m.elements[i].shape);
            elements_[i].nodes = FemInts{const_cast<int *>(m.elements[i].nodes.data()), m.elements[i].nodes.size(), 0};
            elements_[i].material = m.elements[i].material;
        }
        c_.elements = FemBoundElements{elements_.data(), elements_.size(), 0};
    }
    ModelView(const ModelView &) = delete;
    ModelView &operator=(const ModelView &) = delete;
    const FemAnalysisModel *get() const { return &c_; }

private:
    FemAnalysisModel c_;
    std::vector<FemBoundElement> elements_;
};
inline const CadVec3 *V(const std::vector<cad::Vec3d> &v) { return reinterpret_cast<const CadVec3 *>(v.data()); }
inline CadVec3 V(const cad::Vec3d &v) { return CadVec3{v.x, v.y, v.z}; }
inline FemRenderOptions ToC(const RenderOptions &o) {
    return FemRenderOptions{o.auto_scale, o.auto_scale_fraction, o.displacement_scale, o.undeformed,
                            static_cast<FemColorMap>(o.color_map), o.auto_range, o.range_min, o.range_max,
                            o.clip, V(o.clip_point), V(o.clip_normal)};
}
inline FemVectorOptions ToC(const VectorOptions &o) {
    return FemVectorOptions{o.stride, o.auto_scale, o.auto_scale_fraction, o.scale, o.head_fraction,
                            static_cast<FemColorMap>(o.color_map), o.auto_range, o.range_min, o.range_max};
}
// Moves a C mesh into a RenderMesh, freeing the C one.
inline RenderMesh Take(FemRenderMesh &m) {
    RenderMesh out;
    out.positions = viz_detail::Take<float>(m.positions);
    out.normals = viz_detail::Take<float>(m.normals);
    out.colors = viz_detail::Take<unsigned char>(m.colors);
    out.indices = viz_detail::Take<unsigned int>(m.indices);
    out.line_indices = viz_detail::Take<unsigned int>(m.line_indices);
    out.field_min = m.field_min;
    out.field_max = m.field_max;
    out.scale_used = m.scale_used;
    out.vertex_count = m.vertex_count;
    out.triangle_count = m.triangle_count;
    out.area = m.area;
    out.enclosed_volume = m.enclosed_volume;
    fem_render_mesh_free(&m);
    return out;
}
// A read-only C view of a RenderMesh, valid while it lives and is unchanged.
inline FemRenderMesh View(const RenderMesh &m) {
    FemRenderMesh c;
    fem_render_mesh_init(&c);
    c.positions = FemFloats{const_cast<float *>(m.positions.data()), m.positions.size(), 0};
    c.normals = FemFloats{const_cast<float *>(m.normals.data()), m.normals.size(), 0};
    c.colors = FemBytes{const_cast<unsigned char *>(m.colors.data()), m.colors.size(), 0};
    c.indices = FemUints{const_cast<unsigned int *>(m.indices.data()), m.indices.size(), 0};
    c.line_indices = FemUints{const_cast<unsigned int *>(m.line_indices.data()), m.line_indices.size(), 0};
    c.field_min = m.field_min;
    c.field_max = m.field_max;
    c.scale_used = m.scale_used;
    c.vertex_count = m.vertex_count;
    c.triangle_count = m.triangle_count;
    c.area = m.area;
    c.enclosed_volume = m.enclosed_volume;
    return c;
}
}  // namespace render_detail

inline bool Decompose(const AnalysisModel &model, TetView *out, std::string *error) {
    const render_detail::ModelView m(model);
    FemTetView c;
    fem_tet_view_init(&c);
    model_detail::ErrorIO e(error);
    const bool ok = fem_decompose(m.get(), &c, e.get());
    *out = TetView{};
    out->tets.resize(c.tets.len);
    for (size_t i = 0; i < c.tets.len; ++i) std::memcpy(out->tets[i].data(), c.tets.items[i].v, sizeof(int[4]));
    out->element_of_tet.assign(c.element_of_tet.items, c.element_of_tet.items + c.element_of_tet.len);
    fem_tet_view_free(&c);
    return ok;
}

inline bool BoundaryTriangles(const AnalysisModel &model, const TetView &view, std::vector<std::array<int, 3>> *out,
                              std::string *error) {
    const render_detail::ModelView m(model);
    std::vector<FemTet> tets(view.tets.size());
    for (size_t i = 0; i < tets.size(); ++i) std::memcpy(tets[i].v, view.tets[i].data(), sizeof(int[4]));
    FemTetView c;
    fem_tet_view_init(&c);
    c.tets = FemTets{tets.data(), tets.size(), 0};
    c.element_of_tet = FemInts{const_cast<int *>(view.element_of_tet.data()), view.element_of_tet.size(), 0};
    FemTris t = {nullptr, 0, 0};
    Str e = STR_INIT;
    const bool ok = fem_boundary_triangles(m.get(), &c, &t, &e);
    (void)error;
    out->resize(t.len);
    for (size_t i = 0; i < t.len; ++i) std::memcpy((*out)[i].data(), t.items[i].v, sizeof(int[3]));
    std::free(t.items);
    str_free(&e);
    return ok;
}

inline bool RenderSurface(const AnalysisModel &model, const std::vector<cad::Vec3d> &displacement,
                          const std::vector<double> &values, const RenderOptions &options, RenderMesh *out,
                          std::string *error) {
    const render_detail::ModelView m(model);
    const FemRenderOptions o = render_detail::ToC(options);
    FemRenderMesh c;
    fem_render_mesh_init(&c);
    model_detail::ErrorIO e(error);
    const bool ok = fem_render_surface(m.get(), render_detail::V(displacement), displacement.size(), values.data(),
                                       values.size(), &o, &c, e.get());
    *out = render_detail::Take(c);
    return ok;
}

inline bool RenderSection(const AnalysisModel &model, const std::vector<cad::Vec3d> &displacement,
                          const std::vector<double> &values, const cad::Vec3d &point, const cad::Vec3d &normal,
                          const RenderOptions &options, RenderMesh *out, std::string *error) {
    const render_detail::ModelView m(model);
    const FemRenderOptions o = render_detail::ToC(options);
    FemRenderMesh c;
    fem_render_mesh_init(&c);
    model_detail::ErrorIO e(error);
    const bool ok = fem_render_section(m.get(), render_detail::V(displacement), displacement.size(), values.data(),
                                       values.size(), render_detail::V(point), render_detail::V(normal), &o, &c,
                                       e.get());
    // The C leaves `*out` untouched exactly when the plane has no normal.
    if (!(normal.LengthSquared() <= 0.0)) *out = render_detail::Take(c);
    fem_render_mesh_free(&c);
    return ok;
}

inline bool RenderIsosurface(const AnalysisModel &model, const std::vector<cad::Vec3d> &displacement,
                             const std::vector<double> &values, double level, const std::vector<double> &colour_by,
                             const RenderOptions &options, RenderMesh *out, std::string *error) {
    const render_detail::ModelView m(model);
    const FemRenderOptions o = render_detail::ToC(options);
    FemRenderMesh c;
    fem_render_mesh_init(&c);
    model_detail::ErrorIO e(error);
    const bool ok = fem_render_isosurface(m.get(), render_detail::V(displacement), displacement.size(), values.data(),
                                          values.size(), level, colour_by.data(), colour_by.size(), &o, &c, e.get());
    *out = render_detail::Take(c);
    return ok;
}

inline bool RenderVectors(const AnalysisModel &model, const std::vector<cad::Vec3d> &at,
                          const std::vector<cad::Vec3d> &vectors, const VectorOptions &options, RenderMesh *out,
                          std::string *error) {
    const render_detail::ModelView m(model);
    const FemVectorOptions o = render_detail::ToC(options);
    FemRenderMesh c;
    fem_render_mesh_init(&c);
    model_detail::ErrorIO e(error);
    const bool ok = fem_render_vectors(m.get(), render_detail::V(at), at.size(), render_detail::V(vectors),
                                       vectors.size(), &o, &c, e.get());
    *out = render_detail::Take(c);
    return ok;
}

}  // namespace fem
#endif

#endif
