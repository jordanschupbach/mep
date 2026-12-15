#ifndef MEP_VIEW_SCENE_H
#define MEP_VIEW_SCENE_H

#include "cad_topology.h"
#include "fem_modal.h"
#include "fem_render.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// What a viewer shows (plans/CAD_FEM_PLAN.md Part L.2).
//
// A scene is a list of drawables, some labels, and the colour range they
// share. It is a *value*: building one touches no editor state, no GPU
// and no file, which is what lets the same scene be drawn into a pane,
// written to a PNG and filmed without three code paths agreeing by
// accident.
//
// A DRAWABLE IS A FemRenderMesh, DELIBERATELY, rather than a type of
// this file's own. Part J.2 already produces exactly that for a result,
// and a parallel struct would mean a conversion on the commonest path in
// the whole viewer -- and a second place for the colour convention to
// drift. A CAD body, a raw array from a script and an annotation line
// are all turned *into* one instead, which is the cheap direction.
//
// WHAT A SCENE DOES NOT HAVE is a camera or a time. Those belong to the
// viewer looking at it, not to the thing being looked at: two panes can
// show one scene from two directions, and the script that builds a scene
// should not have to know which of them asked.
#ifdef __cplusplus
#include "base/cxx_fields.h"
#define VIEW_SCENE_FIELD(cxx, c) cxx
#else
#define VIEW_SCENE_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

// The scene types are one struct for both languages (the shared-struct
// pattern): C++ (view::Label/Item/Scene) sees Vec3d, StrField and
// ListField spellings and value semantics through each type's C
// init/copy/free.
typedef struct ViewLabel {
    VIEW_SCENE_FIELD(cad::Vec3d, CadVec3) at;
    VIEW_SCENE_FIELD(mep_cxx::StrField, Str) text;
    unsigned char color[4];  // {235, 235, 240, 255} by default
#ifdef __cplusplus
    CAD_VALUE_MEMBERS(ViewLabel)
#endif
} ViewLabel;

typedef struct ViewLabels {
    ViewLabel *items;
    size_t len, cap;
} ViewLabels;

typedef struct ViewItem {
    FemRenderMesh mesh;
    // For the viewer's own listing, and for a script that wants to
    // replace one item rather than rebuild the scene.
    VIEW_SCENE_FIELD(mep_cxx::StrField, Str) name;
#ifdef __cplusplus
    CAD_VALUE_MEMBERS(ViewItem)
#endif
} ViewItem;

typedef struct ViewItems {
    ViewItem *items;
    size_t len, cap;
} ViewItems;

// view_scene_init gives an empty scene; view_scene_free releases it.
typedef struct ViewScene {
    VIEW_SCENE_FIELD(mep_cxx::ListField<ViewItem>, ViewItems) items;
    VIEW_SCENE_FIELD(mep_cxx::ListField<ViewLabel>, ViewLabels) labels;

    // The field the colours mean, when they mean one. A scene of plain
    // geometry has none and draws no colour bar, which is the honest
    // thing: a legend on a picture that is not measuring anything is
    // worse than no legend.
    bool has_field;
    double field_min;
    double field_max;
    VIEW_SCENE_FIELD(mep_cxx::StrField, Str) units;
    // What the viewer is called. Unlike everything above it, this
    // survives view_scene_clear: it is a title, set once beside the part
    // it names, not something derived from what is in the scene.
    VIEW_SCENE_FIELD(mep_cxx::StrField, Str) caption;
#ifdef __cplusplus
    CAD_VALUE_MEMBERS(ViewScene)
    inline bool Empty() const;
    inline int TriangleCount() const;
    inline int VertexCount() const;
    inline bool Bounds(cad::Vec3d *low, cad::Vec3d *high) const;
    inline void Clear();
    inline void NoteField(double low, double high, const std::string &units_of_it);
#endif
} ViewScene;

/** @brief An empty label at the origin, coloured {235, 235, 240, 255}. */
void view_label_init(ViewLabel *label);
void view_label_free(ViewLabel *label);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void view_label_copy(ViewLabel *dst, const ViewLabel *src);
/** @brief An empty unnamed item. */
void view_item_init(ViewItem *item);
void view_item_free(ViewItem *item);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void view_item_copy(ViewItem *dst, const ViewItem *src);

void view_scene_init(ViewScene *scene);
void view_scene_free(ViewScene *scene);
/** @brief A deep copy of `src` into `dst` (which is initialised here). */
void view_scene_copy(ViewScene *dst, const ViewScene *src);

bool view_scene_empty(const ViewScene *scene);
int view_scene_triangle_count(const ViewScene *scene);
int view_scene_vertex_count(const ViewScene *scene);
// The box everything occupies. False, and an untouched box, for an
// empty scene -- so a caller can tell "nothing here" from "something
// here of zero size".
bool view_scene_bounds(const ViewScene *scene, CadVec3 *low, CadVec3 *high);
void view_scene_clear(ViewScene *scene);
// Widens the field range to take in another item's. Used when a scene
// holds two results and one colour bar has to serve both.
void view_scene_note_field(ViewScene *scene, double low, double high, StrView units_of_it);

// --- Builders ---------------------------------------------------------
//
// Each one appends to the scene rather than replacing it, because a
// scene is routinely more than one thing -- a deformed result next to
// the undeformed part it came from, with a probe marker on it. Each
// failure sets `*error` (when it is not NULL) and leaves the scene as it
// was.

typedef struct ViewPartOptions {
    unsigned char color[4];
    // Zero means "from the body's own size", which is the only default
    // that is right for a part measured in microns and one measured in
    // metres.
    double chord_tolerance;
    // The edges of the tessellation, as lines. Off by default: a
    // tessellated cylinder has a great many of them and none of them is
    // a real edge of the part.
    bool facets;
    StrView name;
} ViewPartOptions;

#define VIEW_PART_OPTIONS_INIT {{150, 170, 200, 255}, 0.0, false, {NULL, 0}}

bool view_scene_add_part(ViewScene *scene, const CadModel *model, CadEntityId body, const ViewPartOptions *options,
                         Str *error);

typedef struct ViewResultOptions {
    FemRenderOptions render;
    FemScalarField field;
    double strength;
    StrView name;
} ViewResultOptions;

#define VIEW_RESULT_OPTIONS_INIT {FEM_RENDER_OPTIONS_INIT, FEM_SCALAR_VON_MISES, 250e6, {NULL, 0}}

bool view_scene_add_result(ViewScene *scene, const FemAnalysisModel *model, const CadVec3 *displacement,
                           size_t displacement_count, const FemStressField *stress, const ViewResultOptions *options,
                           Str *error);

// One mode, at one point in its cycle.
//
// THE PHASE IS THE TIME, and the amplitude is not the eigenvector's.
// fem_animate.h explains why at length: a mode shape is mass-normalised,
// so its magnitude is a number in units of one over the square root of
// mass with no interpretation as a displacement at all. The amplitude is
// therefore taken from the geometry, exactly as a deformed-shape scale
// is, and `phase` runs 0 to 2*pi over one cycle. Only `modes->shape` is
// read.
bool view_scene_add_mode(ViewScene *scene, const FemAnalysisModel *model, const FemModalResult *modes, int mode,
                         double phase, double amplitude_fraction, const FemRenderOptions *render, StrView name,
                         Str *error);

// Geometry a script worked out for itself. Doubles in, because that is
// what Lua has; converted once, here. Borrowed arrays.
typedef struct ViewRawMesh {
    const double *positions;  // 3 per vertex
    size_t position_count;
    const int *indices;  // 3 per triangle, may be empty
    size_t index_count;
    const int *line_indices;  // 2 per segment, may be empty
    size_t line_index_count;
    const unsigned char *colors;  // 4 per vertex, or empty for one colour
    size_t color_count;
    unsigned char color[4];
    StrView name;
} ViewRawMesh;

#define VIEW_RAW_MESH_INIT {NULL, 0, NULL, 0, NULL, 0, NULL, 0, {200, 200, 210, 255}, {NULL, 0}}

bool view_scene_add_mesh(ViewScene *scene, const ViewRawMesh *raw, Str *error);

// An empty `name` gives the default ("line", "point").
void view_scene_add_line(ViewScene *scene, CadVec3 a, CadVec3 b, const unsigned char color[4], StrView name);
// A small three-axis cross, which reads as a point at any zoom where a
// single pixel would not.
void view_scene_add_point(ViewScene *scene, CadVec3 at, double size, const unsigned char color[4], StrView name);
void view_scene_add_label(ViewScene *scene, CadVec3 at, StrView text, const unsigned char color[4]);

#ifdef __cplusplus
}
// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// view::Label/Item/Scene are the C structs above; the builders run the C
// on the scene itself.

#include <array>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"

CAD_VALUE_DEFS_PRE(ViewItem, view_item, fem_render_mesh_free(&mesh))
CAD_VALUE_DEFS(ViewLabel, view_label)
CAD_VALUE_DEFS(ViewScene, view_scene)
static_assert(sizeof(mep_cxx::ListField<ViewItem>) == sizeof(ViewItems), "ListField must match ViewItems");
static_assert(sizeof(mep_cxx::ListField<ViewLabel>) == sizeof(ViewLabels), "ListField must match ViewLabels");

inline bool ViewScene::Empty() const { return view_scene_empty(this); }
inline int ViewScene::TriangleCount() const { return view_scene_triangle_count(this); }
inline int ViewScene::VertexCount() const { return view_scene_vertex_count(this); }
inline bool ViewScene::Bounds(cad::Vec3d *low, cad::Vec3d *high) const {
    return view_scene_bounds(this, reinterpret_cast<CadVec3 *>(low), reinterpret_cast<CadVec3 *>(high));
}
inline void ViewScene::Clear() { view_scene_clear(this); }
inline void ViewScene::NoteField(double low, double high, const std::string &units_of_it) {
    view_scene_note_field(this, low, high, mepc::sv(units_of_it));
}

namespace view {

using Label = ::ViewLabel;
using Item = ::ViewItem;
using Scene = ::ViewScene;

struct PartOptions {
    std::array<unsigned char, 4> color{150, 170, 200, 255};
    double chord_tolerance = 0.0;
    bool facets = false;
    std::string name;
};
inline bool AddPart(Scene *scene, const cad::Model &model, cad::EntityId body, const PartOptions &options,
                    std::string *error) {
    const cad::ModelCView m(model);
    ViewPartOptions o = VIEW_PART_OPTIONS_INIT;
    std::memcpy(o.color, options.color.data(), 4);
    o.chord_tolerance = options.chord_tolerance;
    o.facets = options.facets;
    o.name = mepc::sv(options.name);
    fem::model_detail::ErrorIO e(error);
    return view_scene_add_part(scene, m.get(), body, &o, e.get());
}

struct ResultOptions {
    fem::RenderOptions render;
    fem::ScalarField field = fem::ScalarField::VonMises;
    double strength = 250e6;
    std::string name;
};
inline bool AddResult(Scene *scene, const fem::AnalysisModel &model, const std::vector<cad::Vec3d> &displacement,
                      const fem::StressField &stress, const ResultOptions &options, std::string *error) {
    const fem::render_detail::ModelView m(model);
    const fem::result_detail::StressFieldView sf(stress);
    ViewResultOptions o = VIEW_RESULT_OPTIONS_INIT;
    o.render = fem::render_detail::ToC(options.render);
    o.field = static_cast<FemScalarField>(options.field);
    o.strength = options.strength;
    o.name = mepc::sv(options.name);
    fem::model_detail::ErrorIO e(error);
    return view_scene_add_result(scene, m.get(), fem::render_detail::V(displacement), displacement.size(), sf.get(),
                                 &o, e.get());
}

inline bool AddMode(Scene *scene, const fem::AnalysisModel &model, const fem::ModalResult &modes, int mode,
                    double phase, double amplitude_fraction, const fem::RenderOptions &render, const std::string &name,
                    std::string *error) {
    const fem::render_detail::ModelView m(model);
    std::vector<CadVec3s> shapes(modes.shape.size());
    for (size_t i = 0; i < modes.shape.size(); ++i) {
        shapes[i] = CadVec3s{reinterpret_cast<CadVec3 *>(const_cast<cad::Vec3d *>(modes.shape[i].data())),
                             modes.shape[i].size(), 0};
    }
    FemModalResult c;
    std::memset(static_cast<void *>(&c), 0, sizeof c);
    c.shape = FemModeShapes{shapes.data(), shapes.size(), 0};
    const FemRenderOptions o = fem::render_detail::ToC(render);
    fem::model_detail::ErrorIO e(error);
    return view_scene_add_mode(scene, m.get(), &c, mode, phase, amplitude_fraction, &o, mepc::sv(name), e.get());
}

struct RawMesh {
    std::vector<double> positions;
    std::vector<int> indices;
    std::vector<int> line_indices;
    std::vector<unsigned char> colors;
    std::array<unsigned char, 4> color{200, 200, 210, 255};
    std::string name;
};
inline bool AddMesh(Scene *scene, const RawMesh &raw, std::string *error) {
    ViewRawMesh r = VIEW_RAW_MESH_INIT;
    r.positions = raw.positions.data();
    r.position_count = raw.positions.size();
    r.indices = raw.indices.data();
    r.index_count = raw.indices.size();
    r.line_indices = raw.line_indices.data();
    r.line_index_count = raw.line_indices.size();
    r.colors = raw.colors.data();
    r.color_count = raw.colors.size();
    std::memcpy(r.color, raw.color.data(), 4);
    r.name = mepc::sv(raw.name);
    fem::model_detail::ErrorIO e(error);
    return view_scene_add_mesh(scene, &r, e.get());
}

inline void AddLine(Scene *scene, const cad::Vec3d &a, const cad::Vec3d &b, const std::array<unsigned char, 4> &color,
                    const std::string &name = "") {
    view_scene_add_line(scene, cad::ToC(a), cad::ToC(b), color.data(), mepc::sv(name));
}
inline void AddPoint(Scene *scene, const cad::Vec3d &at, double size, const std::array<unsigned char, 4> &color,
                     const std::string &name = "") {
    view_scene_add_point(scene, cad::ToC(at), size, color.data(), mepc::sv(name));
}
inline void AddLabel(Scene *scene, const cad::Vec3d &at, const std::string &text,
                     const std::array<unsigned char, 4> &color) {
    view_scene_add_label(scene, cad::ToC(at), mepc::sv(text), color.data());
}

}  // namespace view
#endif

#endif
