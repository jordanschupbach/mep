#ifndef MEP_FEM_MOVIE_H
#define MEP_FEM_MOVIE_H

#include "fem_render.h"

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"

// Results as a playable film (plans/CAD_FEM_PLAN.md Part J.3, the half
// J.3 deferred).
//
// Part J.3 produces the frames of an animation -- one displacement field
// per frame, at known times -- and deliberately stops there, on the
// grounds that the camera, the keyframe track and the video encoder
// already exist for the 3D modeller and a second copy of any of them
// would be a second copy to keep working. That is right about the
// encoder and wrong about the renderer, and this file is the difference.
//
// WHY NOT Model3DRenderAnimationToVideoFile. Two reasons, and the second
// is the one that settles it.
//
//   * Its animation is a track of *transforms*. A mode shape is not a
//     transform of anything: every node moves differently, which is what
//     makes it a mode shape rather than a rigid motion. Driving it
//     through an object keyframe track would mean one object per frame
//     and a visibility track to hide the other thirty-five, which is not
//     a feature that exists and would be a strange one to add.
//   * It renders through OpenGL, from a live editor buffer. A benchmark
//     that produces its own film has to run in a test and on a machine
//     with no display, and a headless GL context is a thing that either
//     works or wastes a day. The rasteriser below is about two hundred
//     lines, has no dependencies at all, and renders the same picture on
//     every machine -- which also means a test can assert what is in it.
//
// The encoder is shared, though: these frames go through the same
// jpeg_encode and mov_write_file the modeller's export uses, and the
// file that comes out opens in mep's own video pane and in anything else
// that plays a QuickTime motion-JPEG.
#ifdef __cplusplus
extern "C" {
#endif

// Where the camera sits, in the model's own frame. Spherical rather than
// a point and a target because the interesting thing about a result view
// is the *direction* it is seen from; the distance that frames the model
// is arithmetic, and asking the caller for it is asking them to measure
// the model first.
typedef struct FemMovieCamera {
    double yaw;       // radians, anticlockwise about +z from +x
    double pitch;     // radians above the horizon
    double distance;  // 0 fits the model's bounding sphere
    double fov_y;     // radians, vertical
    CadVec3 up;
    // Turns a full circle over the length of the film. A fixed camera
    // shows how much a thing moves; a turning one shows the *shape* of
    // the movement, which one viewpoint of a symmetric part routinely
    // hides -- two mode shapes that differ only in which diameter they
    // bend about look identical from directly above.
    bool orbit;
} FemMovieCamera;

#define FEM_MOVIE_CAMERA_INIT {0.9, 0.5, 0.0, 0.7, {0.0, 0.0, 1.0}, false}

// The strings are borrowed for the length of a call.
typedef struct FemMovieOptions {
    int width;
    int height;
    int fps;
    int quality;
    // Rendered this many times larger and boxed back down. Three lines of
    // code against the single worst artefact of a software rasteriser,
    // which is that a mesh edge against a dark background crawls.
    int supersample;

    FemMovieCamera camera;
    FemRenderOptions render;

    // Edges of the drawn triangles, dark. A contour plot with no mesh on
    // it cannot be read for convergence: the whole question a benchmark
    // asks is whether the mesh is fine enough, and a picture that hides
    // the mesh cannot be used to answer it.
    bool mesh_lines;
    // The undeformed shape, as faint lines behind the deformed one.
    // Without it a mode animation is a shape wobbling in empty space with
    // nothing to be displaced *from*.
    bool ghost_undeformed;

    // A colour bar with the range on it, and a line of text along the
    // top. A picture of a stress field with no scale on it is decoration.
    bool legend;
    StrView caption;
    // What the colour bar is measuring, written under it: "von Mises,
    // Pa", "mm", and so on.
    StrView units;

    unsigned char background[3];
} FemMovieOptions;

#define FEM_MOVIE_OPTIONS_INIT                                                                             \
    {720, 540, 20, 88, 2, FEM_MOVIE_CAMERA_INIT, FEM_RENDER_OPTIONS_INIT, true, true, true, {NULL, 0}, \
     {NULL, 0}, {18, 20, 24}}

typedef struct FemMovieReport {
    int frames;
    int width;
    int height;
    double seconds;
    // The colour range actually used, which is what a caller needs to
    // write a caption that is true.
    double field_min;
    double field_max;
    double displacement_scale;
    long long bytes;
} FemMovieReport;

#define FEM_MOVIE_REPORT_INIT {0, 0, 0, 0.0, 0.0, 0.0, 1.0, 0}

// The camera resolved against a model: the centre it looks at and the
// radius it has to fit.
//
// COMPUTED ONCE, FROM THE UNDEFORMED SHAPE, AND HELD FIXED FOR EVERY
// FRAME. Fitting the camera to each frame in turn would zoom gently in
// and out over the cycle, because the deformed model really is a
// different size in each one -- and the resulting picture is one in which
// nothing appears to move, since the thing that moved and the frame
// around it moved together. This is the single easiest way to produce a
// mode animation that is subtly, unaccountably wrong, so the fit is
// deliberately not per-frame.
typedef struct FemMovieView {
    CadVec3 centre;
    double radius;
    // The bounding box as well as the sphere around it, because fitting
    // a long thin part to its bounding *sphere* wastes most of the
    // frame: a ten-to-one beam seen broadside fills a tenth of the
    // height it was given room for. The corners are projected and the
    // distance tightened onto them.
    CadVec3 low;
    CadVec3 high;
} FemMovieView;

#define FEM_MOVIE_VIEW_INIT {{0.0, 0.0, 0.0}, 1.0, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}}

// Only the model's nodes are read.
FemMovieView fem_fit_view(const FemAnalysisModel *model);

// A caption pinned to a point in the world rather than to the frame:
// drawn where that point projects, and hidden when it is behind the
// camera. Part L.2's annotation labels arrive this way. The text is
// borrowed.
typedef struct FemAnnotation {
    CadVec3 at;
    StrView text;
    unsigned char color[3];
} FemAnnotation;

// Several meshes at once, which is what a scene is (NULL entries are
// skipped). `fem_render_frame` below is this with one mesh and an
// optional ghost, kept because that is what a film of a single result
// wants and it reads better at the call site.
//
// On success `*out` is replaced (freeing what it held); on failure it is
// untouched and `*error` is written when `error` is not NULL.
bool fem_render_scene(const FemRenderMesh *const *meshes, size_t mesh_count, const FemAnnotation *labels,
                      size_t label_count, const FemMovieView *view, const FemMovieOptions *options, double turn,
                      double frame_min, double frame_max, FemBytes *out, Str *error);

// One frame, as RGBA8, top row first, `width * height * 4` bytes. `turn`
// is added to the camera's yaw. `ghost` may be NULL.
//
// Exposed rather than kept private because a still is worth having on its
// own -- a report wants a picture, not a film -- and because a test can
// say something precise about one image and almost nothing about a video.
bool fem_render_frame(const FemRenderMesh *mesh, const FemRenderMesh *ghost, const FemMovieView *view,
                      const FemMovieOptions *options, double turn, double frame_min, double frame_max, FemBytes *out,
                      Str *error);

// A film. One frame per entry of `displacement` (`frame_count` of them);
// `values` holds either one field per frame or exactly one field reused
// for all of them (`value_count`), which is what a mode animation wants
// -- a mode shape has no stress field of its own, only a shape.
//
// The colour range is taken over *every* frame and then held fixed, for
// the same reason the camera is: a per-frame range repaints the picture
// each frame and turns a growing stress into a constant one.
//
// `path` is used up to its first NUL. `out` and `error` may be NULL; a
// report is written only on success.
bool fem_write_movie(const FemAnalysisModel *model, const CadVec3s *displacement, size_t frame_count,
                     const CadDoubles *values, size_t value_count, const FemMovieOptions *options, StrView path,
                     FemMovieReport *out, Str *error);

// The same picture as a single PNG, for a report or a plan. A report
// leaves `seconds` as it was.
bool fem_write_still(const FemAnalysisModel *model, const CadVec3 *displacement, size_t displacement_count,
                     const double *values, size_t value_count, const FemMovieOptions *options, StrView path,
                     FemMovieReport *out, Str *error);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
// HEAD's types, unchanged; each call borrows them as C views.
#include <array>
#include <cstdlib>
#include <string>
#include <vector>

#include "base/cxx_shim.h"

namespace fem {

struct MovieCamera {
    double yaw = 0.9;       // radians, anticlockwise about +z from +x
    double pitch = 0.5;     // radians above the horizon
    double distance = 0.0;  // 0 fits the model's bounding sphere
    double fov_y = 0.7;     // radians, vertical
    cad::Vec3d up{0, 0, 1};
    bool orbit = false;
};

struct MovieOptions {
    int width = 720;
    int height = 540;
    int fps = 20;
    int quality = 88;
    int supersample = 2;

    MovieCamera camera;
    RenderOptions render;

    bool mesh_lines = true;
    bool ghost_undeformed = true;

    bool legend = true;
    std::string caption;
    std::string units;

    std::array<unsigned char, 3> background{18, 20, 24};
};

struct MovieReport {
    int frames = 0;
    int width = 0;
    int height = 0;
    double seconds = 0.0;
    double field_min = 0.0;
    double field_max = 0.0;
    double displacement_scale = 1.0;
    long long bytes = 0;
};

struct MovieView {
    cad::Vec3d centre;
    double radius = 1.0;
    cad::Vec3d low;
    cad::Vec3d high;
};

struct Annotation {
    cad::Vec3d at;
    std::string text;
    std::array<unsigned char, 3> color{235, 235, 240};
};

namespace movie_detail {
inline FemMovieOptions ToC(const MovieOptions &o) {
    FemMovieOptions c;
    c.width = o.width;
    c.height = o.height;
    c.fps = o.fps;
    c.quality = o.quality;
    c.supersample = o.supersample;
    c.camera = FemMovieCamera{o.camera.yaw,         o.camera.pitch, o.camera.distance, o.camera.fov_y,
                              render_detail::V(o.camera.up), o.camera.orbit};
    c.render = render_detail::ToC(o.render);
    c.mesh_lines = o.mesh_lines;
    c.ghost_undeformed = o.ghost_undeformed;
    c.legend = o.legend;
    c.caption = mepc::sv(o.caption);
    c.units = mepc::sv(o.units);
    for (int i = 0; i < 3; ++i) c.background[i] = o.background[static_cast<size_t>(i)];
    return c;
}
inline FemMovieView ToC(const MovieView &v) {
    return FemMovieView{render_detail::V(v.centre), v.radius, render_detail::V(v.low), render_detail::V(v.high)};
}
inline cad::Vec3d FromC(const CadVec3 &v) { return cad::Vec3d{v.x, v.y, v.z}; }
// Copies a C report over the fields the C call wrote: every one of them,
// since the caller's own `seconds` came in through ReportIn.
inline void FromC(const FemMovieReport &c, MovieReport *r) {
    r->frames = c.frames;
    r->width = c.width;
    r->height = c.height;
    r->seconds = c.seconds;
    r->field_min = c.field_min;
    r->field_max = c.field_max;
    r->displacement_scale = c.displacement_scale;
    r->bytes = c.bytes;
}
inline FemMovieReport ReportIn(const MovieReport *r) {
    FemMovieReport c = FEM_MOVIE_REPORT_INIT;
    if (r != nullptr) {
        c = FemMovieReport{r->frames,    r->width,     r->height,  r->seconds, r->field_min,
                           r->field_max, r->displacement_scale, r->bytes};
    }
    return c;
}
// A C view of the meshes, in place, null entries kept null.
class MeshViews {
public:
    explicit MeshViews(const std::vector<const RenderMesh *> &meshes) {
        views_.reserve(meshes.size());
        for (const RenderMesh *m : meshes) views_.push_back(m != nullptr ? render_detail::View(*m) : FemRenderMesh{});
        for (size_t i = 0; i < meshes.size(); ++i) pointers_.push_back(meshes[i] != nullptr ? &views_[i] : nullptr);
    }
    const FemRenderMesh *const *get() const { return pointers_.data(); }
    size_t size() const { return pointers_.size(); }

private:
    std::vector<FemRenderMesh> views_;
    std::vector<const FemRenderMesh *> pointers_;
};
inline bool Pixels(bool ok, FemBytes &c, std::vector<unsigned char> *out) {
    if (ok) out->assign(c.items, c.items + c.len);
    std::free(c.items);
    return ok;
}
}  // namespace movie_detail

inline MovieView FitView(const AnalysisModel &model) {
    // Only the nodes are read: a view of them is all C needs.
    FemAnalysisModel m;
    fem_analysis_model_init(&m);
    m.nodes = CadVec3s{reinterpret_cast<CadVec3 *>(const_cast<cad::Vec3d *>(model.nodes.data())), model.nodes.size(), 0};
    const FemMovieView c = fem_fit_view(&m);
    MovieView view;
    view.centre = movie_detail::FromC(c.centre);
    view.radius = c.radius;
    view.low = movie_detail::FromC(c.low);
    view.high = movie_detail::FromC(c.high);
    return view;
}

inline bool RenderScene(const std::vector<const RenderMesh *> &meshes, const std::vector<Annotation> &labels,
                        const MovieView &view, const MovieOptions &options, double turn, double frame_min,
                        double frame_max, std::vector<unsigned char> *out, std::string *error) {
    const movie_detail::MeshViews m(meshes);
    std::vector<FemAnnotation> l;
    l.reserve(labels.size());
    for (const Annotation &a : labels) {
        l.push_back(FemAnnotation{render_detail::V(a.at), mepc::sv(a.text), {a.color[0], a.color[1], a.color[2]}});
    }
    const FemMovieView v = movie_detail::ToC(view);
    const FemMovieOptions o = movie_detail::ToC(options);
    FemBytes c = {nullptr, 0, 0};
    model_detail::ErrorIO e(error);
    const bool ok = fem_render_scene(m.get(), m.size(), l.data(), l.size(), &v, &o, turn, frame_min, frame_max,
                                     out != nullptr ? &c : nullptr, e.get());
    return out != nullptr ? movie_detail::Pixels(ok, c, out) : ok;
}

inline bool RenderFrame(const RenderMesh &mesh, const RenderMesh *ghost, const MovieView &view,
                        const MovieOptions &options, double turn, double frame_min, double frame_max,
                        std::vector<unsigned char> *out, std::string *error) {
    const FemRenderMesh m = render_detail::View(mesh);
    FemRenderMesh g;
    if (ghost != nullptr) g = render_detail::View(*ghost);
    const FemMovieView v = movie_detail::ToC(view);
    const FemMovieOptions o = movie_detail::ToC(options);
    FemBytes c = {nullptr, 0, 0};
    model_detail::ErrorIO e(error);
    const bool ok = fem_render_frame(&m, ghost != nullptr ? &g : nullptr, &v, &o, turn, frame_min, frame_max,
                                     out != nullptr ? &c : nullptr, e.get());
    return out != nullptr ? movie_detail::Pixels(ok, c, out) : ok;
}

inline bool WriteMovie(const AnalysisModel &model, const std::vector<std::vector<cad::Vec3d>> &displacement,
                       const std::vector<std::vector<double>> &values, const MovieOptions &options,
                       const std::string &path, MovieReport *out, std::string *error) {
    const render_detail::ModelView m(model);
    std::vector<CadVec3s> d;
    d.reserve(displacement.size());
    for (const auto &f : displacement) {
        d.push_back(CadVec3s{reinterpret_cast<CadVec3 *>(const_cast<cad::Vec3d *>(f.data())), f.size(), 0});
    }
    std::vector<CadDoubles> v;
    v.reserve(values.size());
    for (const auto &f : values) v.push_back(CadDoubles{const_cast<double *>(f.data()), f.size(), 0});
    const FemMovieOptions o = movie_detail::ToC(options);
    FemMovieReport r = movie_detail::ReportIn(out);
    model_detail::ErrorIO e(error);
    const bool ok = fem_write_movie(m.get(), d.data(), d.size(), v.data(), v.size(), &o, mepc::sv(path),
                                    out != nullptr ? &r : nullptr, e.get());
    if (ok && out != nullptr) movie_detail::FromC(r, out);
    return ok;
}

inline bool WriteStill(const AnalysisModel &model, const std::vector<cad::Vec3d> &displacement,
                       const std::vector<double> &values, const MovieOptions &options, const std::string &path,
                       MovieReport *out, std::string *error) {
    const render_detail::ModelView m(model);
    const FemMovieOptions o = movie_detail::ToC(options);
    FemMovieReport r = movie_detail::ReportIn(out);
    model_detail::ErrorIO e(error);
    const bool ok = fem_write_still(m.get(), render_detail::V(displacement), displacement.size(), values.data(),
                                    values.size(), &o, mepc::sv(path), out != nullptr ? &r : nullptr, e.get());
    if (ok && out != nullptr) movie_detail::FromC(r, out);
    return ok;
}

}  // namespace fem
#endif

#endif
