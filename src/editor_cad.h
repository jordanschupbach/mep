#ifndef MEP_EDITOR_CAD_H
#define MEP_EDITOR_CAD_H

// The CAD panes (plans/CAD_FEM_PLAN.md Parts D.5, F.5 and L): one session
// per buffer for each of the 2D sketcher (CadSketchSession), the part pane
// (CadSession) and the viewer (ViewerSession), opened by Editor::NewCadSketch
// / NewCad / OpenCadInPlace / NewViewer and never reaped. Sessions are boxed
// in EditorState::cad_sketch_sessions_ / cad_sessions_ / viewer_sessions_
// (IntMaps of session pointers), so pointers to them stay valid across
// inserts -- a viewer's on_frame callback may open another viewer while the
// caller holds one. editor_cad.c owns the stores, every sketch edit (each
// re-solving and re-extracting profiles), the feature-tree edits, rebuild
// and exports of a part, the viewer camera/time/script plumbing and the keys
// of all three modes; drawing and mouse handling are the UI's.
//
// Deliberately free of any graphics type: sketches, documents, models and
// scenes are plain CPU data (cad_*.h, view_scene.h); cameras are
// yaw/pitch/distance/target; the UI caches what it draws keyed by
// `generation`.
//
// Shared with C++ as one struct per session (C_MIGRATION_PLAN.md, pattern
// 2): the lists read as std::vector-shaped ListFields, the strings as
// StrFields, the enums as the enum classes C++ always had.

#include <stdbool.h>
#include <stddef.h>

#include "base/str.h"
#include "cad_constraint.h"
#include "cad_doc.h"
#include "cad_sketch.h"
#include "cad_tessellate.h"
#include "cad_topology.h"
#include "editor_callbacks.h"
#include "model3d_doc.h"
#include "view_scene.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
// What a click does in Mode::CadSketch (plans/CAD_FEM_PLAN.md Part D.5).
// Each drawing tool collects the points it needs and then calls exactly
// one Editor::CadSketchAdd* method, so the tool state here is a click
// counter and nothing more.
enum class CadSketchTool : int {
    Select,
    Point,
    Line,       // two clicks, then chains from the last point
    Rectangle,  // two clicks (opposite corners), built as four constrained lines
    Circle,     // centre, then a point on the rim
    Arc,        // centre, start, end
};
// What the CAD pane is showing (plans/CAD_FEM_PLAN.md Part F.5).
enum class CadView : int { Shaded, Wireframe, Drawing };
#define MEP_CAD_FIELD(cxx, c) cxx
#else
#define MEP_CAD_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum EditorCadSketchTool {
    EDITOR_CAD_SKETCH_TOOL_SELECT,
    EDITOR_CAD_SKETCH_TOOL_POINT,
    EDITOR_CAD_SKETCH_TOOL_LINE,
    EDITOR_CAD_SKETCH_TOOL_RECTANGLE,
    EDITOR_CAD_SKETCH_TOOL_CIRCLE,
    EDITOR_CAD_SKETCH_TOOL_ARC
} EditorCadSketchTool;

typedef enum EditorCadView { EDITOR_CAD_VIEW_SHADED, EDITOR_CAD_VIEW_WIREFRAME, EDITOR_CAD_VIEW_DRAWING } EditorCadView;

// A 2D sketch open in a pane. The view is stored as a centre and a scale
// rather than as a transform, so the UI owns the only code that turns
// sketch units into pixels.
typedef struct CadSketchSession {
    int buffer_id;
    CadSketch sketch;
    // Refreshed by every call that changes the sketch, so the status line
    // and the sidebar always describe the current state rather than the
    // state as of the last explicit solve.
    CadSketchDiagnosis diagnosis;
    MEP_CAD_FIELD(mep_cxx::ListField<CadSketchProfile>, CadSketchProfiles) profiles;

    // View. `pixels_per_unit` is the zoom; `view_centre` is the sketch
    // coordinate at the middle of the viewport.
    MEP_CAD_FIELD(cad::Vec2d, CadVec2) view_centre;
    double pixels_per_unit;
    int viewport_w;
    int viewport_h;
    // Cleared until the first frame that has both a viewport size and
    // something to look at, so a sketch built before the pane was ever
    // drawn still opens centred.
    bool view_fitted;

    MEP_CAD_FIELD(CadSketchTool, EditorCadSketchTool) tool;
    // Points clicked so far for a multi-click tool, in sketch units.
    MEP_CAD_FIELD(mep_cxx::ListField<cad::Vec2d>, CadVec2s) pending;

    // The current selection. Points and entities are kept apart because
    // most constraints take one or the other, and a constraint applied to
    // the wrong sort is a mistake worth refusing rather than guessing at.
    MEP_CAD_FIELD(mep_cxx::ListField<int>, CadInts) selected_points;
    MEP_CAD_FIELD(mep_cxx::ListField<int>, CadInts) selected_entities;

    // Set while the mouse is dragging a point; cleared on release.
    CadSketchId dragging;

    bool construction;  // place new geometry as construction
    bool show_constraints;
    bool snap;
    double grid;

    // Bumped whenever the geometry changes, so the UI can cache what it
    // draws without having to diff the sketch.
    int generation;
    // Set by a solve that could not be satisfied, shown in the pane.
    MEP_CAD_FIELD(mep_cxx::StrField, Str) message;
#ifdef __cplusplus
    // Created and freed by editor_cad_* only (boxed in EditorState).
    CadSketchSession() = delete;
    CadSketchSession(const CadSketchSession &) = delete;
    CadSketchSession &operator=(const CadSketchSession &) = delete;
    ~CadSketchSession() = delete;
#endif
} CadSketchSession;

// A CAD part open in a pane.
//
// THE DOCUMENT IS THE FEATURE TREE and the body is derived from it: the
// document is what gets saved, `tessellation` is a cache any change throws
// away. A part read from STEP or IGES has no tree -- those formats carry
// the faces and not the operations -- so `imported` holds the body
// directly and `document.tree` is empty.
typedef struct CadSession {
    int buffer_id;
    CadDoc document;
    // Geometry read from a file that carries no tree. Empty for a part
    // built here.
    CadModel imported;
    MEP_CAD_FIELD(mep_cxx::ListField<CadEntityId>, CadEntityIds) imported_bodies;
    bool from_import;
    MEP_CAD_FIELD(mep_cxx::StrField, Str) source_path;

    // The mesh of whatever the document currently is, rebuilt on demand.
    CadTessellationMesh tessellation;
    bool tessellation_valid;
    double volume;
    int triangle_count;

    // Orbit camera, in the same idiom Model3DSession uses.
    Model3DVec3 camera_target;
    float camera_yaw;
    float camera_pitch;
    float camera_distance;
    // Whether the automatic fit has run; only a target pins the target.
    bool view_fitted;
    bool camera_target_pinned;
    bool camera_distance_pinned;

    MEP_CAD_FIELD(CadView, EditorCadView) view;
    // Which feature the outliner has highlighted, or -1.
    int selected_feature;
    // Features whose rebuild failed, for the outliner to mark. Filled by
    // every rebuild.
    MEP_CAD_FIELD(mep_cxx::ListField<int>, CadInts) failed_features;

    int viewport_w;
    int viewport_h;
    // Bumped whenever the document changes, so the UI can cache.
    int generation;
    MEP_CAD_FIELD(mep_cxx::StrField, Str) message;
#ifdef __cplusplus
    CadSession() = delete;
    CadSession(const CadSession &) = delete;
    CadSession &operator=(const CadSession &) = delete;
    ~CadSession() = delete;
#endif
} CadSession;

// A viewer (plans/CAD_FEM_PLAN.md Part L): a camera, a time, and a script.
// The script says what is in the scene at a given time; the pane lets you
// turn the scene about and scrub the time while it does.
typedef struct ViewerSession {
    int buffer_id;

    // --- The scene ---------------------------------------------------
    ViewScene scene;
    // Bumped whenever the scene changes.
    int generation;

    // --- The camera --------------------------------------------------
    Model3DVec3 camera_target;
    float camera_yaw;
    float camera_pitch;
    float camera_distance;
    // Whether the automatic fit has run. `view.camera{distance=6}` means
    // "six units back from whatever this is"; only a target pins the target.
    bool view_fitted;
    bool camera_target_pinned;
    bool camera_distance_pinned;

    // --- Time ----------------------------------------------------------
    double time_from;
    double time_to;
    double time;
    bool playing;
    // Seconds of scene time per second of wall clock.
    double play_rate;
    bool loop;

    // --- The script ------------------------------------------------------
    // The .lua bound to this viewer, if any, so that saving it can rebuild
    // the scene.
    MEP_CAD_FIELD(mep_cxx::StrField, Str) script_path;
    // A Lua registry reference to the on_frame callback, or -1. Owned by
    // LuaEnv, which is what releases it.
    int on_frame_ref;
    // What the last run of the script said, error or otherwise.
    MEP_CAD_FIELD(mep_cxx::StrField, Str) message;
    // Set while the script is running, so a scene-building call knows
    // which viewer it belongs to without being told.
    bool running;

    // --- What the pane needs ----------------------------------------------
    int viewport_w;
    int viewport_h;
    bool show_legend;
    bool show_mesh_lines;
    // What was last drawn, so a frame that changes nothing costs nothing.
    int drawn_generation;
    double drawn_time;
    float drawn_yaw, drawn_pitch, drawn_distance;
    Model3DVec3 drawn_target;
    int drawn_w, drawn_h;
    bool drawn_reduced;
#ifdef __cplusplus
    ViewerSession() = delete;
    ViewerSession(const ViewerSession &) = delete;
    ViewerSession &operator=(const ViewerSession &) = delete;
    ~ViewerSession() = delete;
#endif
} ViewerSession;

struct EditorState;
struct LuaEnvState;

// -- Stores (the *_at accessors index the IntMap: unordered) --
CadSketchSession *editor_cad_sketch_find(const struct EditorState *editor, int buffer_id);
size_t editor_cad_sketch_count(const struct EditorState *editor);
const CadSketchSession *editor_cad_sketch_at(const struct EditorState *editor, size_t index);
CadSession *editor_cad_find(const struct EditorState *editor, int buffer_id);
size_t editor_cad_count(const struct EditorState *editor);
const CadSession *editor_cad_at(const struct EditorState *editor, size_t index);
ViewerSession *editor_cad_viewer_find(const struct EditorState *editor, int buffer_id);
size_t editor_cad_viewer_count(const struct EditorState *editor);
const ViewerSession *editor_cad_viewer_at(const struct EditorState *editor, size_t index);
/** @brief Frees all three stores (the editor's destructor). */
void editor_cad_free_all(struct EditorState *editor);
/** @brief Whether any viewer is playing (WantsFullFrameRate). */
bool editor_cad_viewer_any_playing(const struct EditorState *editor);

// -- The 2D sketcher (each as the editor's method of the same name) --
/** @brief A new sketch in a new buffer, shown in the current pane (Mode::CadSketch); the buffer id. */
int editor_cad_sketch_new(struct EditorState *editor);
void editor_cad_sketch_resize_viewport(struct EditorState *editor, int buffer_id, int w, int h);
int editor_cad_sketch_add_point(struct EditorState *editor, int buffer_id, double x, double y, bool fixed);
int editor_cad_sketch_add_line(struct EditorState *editor, int buffer_id, double x0, double y0, double x1, double y1,
                               bool construction);
int editor_cad_sketch_add_line_from_points(struct EditorState *editor, int buffer_id, int start_point, int end_point,
                                           bool construction);
int editor_cad_sketch_add_arc(struct EditorState *editor, int buffer_id, double cx, double cy, double sx, double sy,
                              double ex, double ey, bool ccw, bool construction);
int editor_cad_sketch_add_circle(struct EditorState *editor, int buffer_id, double cx, double cy, double radius,
                                 bool construction);
int editor_cad_sketch_add_ellipse(struct EditorState *editor, int buffer_id, double cx, double cy, double major,
                                  double minor, double rotation, bool construction);
/** @brief Four constrained lines; their ids (bottom, right, top, left) in `out`; false without a sketch. */
bool editor_cad_sketch_add_rectangle(struct EditorState *editor, int buffer_id, double x0, double y0, double x1, double y1,
                                     bool construction, int out[4]);
int editor_cad_sketch_constrain(struct EditorState *editor, int buffer_id, StrView kind, const int *points,
                                size_t point_count, const int *entities, size_t entity_count, double value);
bool editor_cad_sketch_remove_constraint(struct EditorState *editor, int buffer_id, int constraint_id);
bool editor_cad_sketch_delete_entity(struct EditorState *editor, int buffer_id, int entity_id);
bool editor_cad_sketch_set_point(struct EditorState *editor, int buffer_id, int point_id, double x, double y);
bool editor_cad_sketch_set_point_fixed(struct EditorState *editor, int buffer_id, int point_id, bool fixed);
bool editor_cad_sketch_set_construction(struct EditorState *editor, int buffer_id, int entity_id, bool construction);
bool editor_cad_sketch_set_constraint_value(struct EditorState *editor, int buffer_id, int constraint_id, double value);
bool editor_cad_sketch_solve(struct EditorState *editor, int buffer_id);
bool editor_cad_sketch_drag_point(struct EditorState *editor, int buffer_id, int point_id, double x, double y);
bool editor_cad_sketch_select(struct EditorState *editor, int buffer_id, const int *points, size_t point_count,
                              const int *entities, size_t entity_count);
/** @brief Replaces `*points` / `*entities` (either may be NULL) with the selection; empty without a sketch. */
void editor_cad_sketch_get_selection(const struct EditorState *editor, int buffer_id, CadInts *points, CadInts *entities);
int editor_cad_sketch_pick(const struct EditorState *editor, int buffer_id, double x, double y, double radius,
                           bool *is_point);
void editor_cad_sketch_fit_view(struct EditorState *editor, int buffer_id);
void editor_cad_sketch_handle_input(struct EditorState *editor);

// -- The part pane --
int editor_cad_new(struct EditorState *editor);
void editor_cad_resize_viewport(struct EditorState *editor, int buffer_id, int w, int h);
/** @brief Opens a .mepcad, .step/.stp or .iges/.igs into a new buffer in the current pane. */
bool editor_cad_open(struct EditorState *editor, StrView path);
bool editor_cad_save(struct EditorState *editor, int buffer_id, StrView path);
bool editor_cad_rebuild(struct EditorState *editor, int buffer_id);
int editor_cad_add_sketch_from(struct EditorState *editor, int buffer_id, int sketch_buffer_id, StrView name);
int editor_cad_add_extrude(struct EditorState *editor, int buffer_id, int sketch_feature, double distance, StrView combine,
                           StrView name);
int editor_cad_add_revolve(struct EditorState *editor, int buffer_id, int sketch_feature, int axis_entity, double angle,
                           StrView combine, StrView name);
bool editor_cad_set_feature_number(struct EditorState *editor, int buffer_id, int feature, StrView field, double value);
bool editor_cad_suppress_feature(struct EditorState *editor, int buffer_id, int feature, bool suppressed);
bool editor_cad_remove_feature(struct EditorState *editor, int buffer_id, int feature);
bool editor_cad_select_feature(struct EditorState *editor, int buffer_id, int feature);
bool editor_cad_export(struct EditorState *editor, int buffer_id, StrView format, StrView path);
void editor_cad_set_view(struct EditorState *editor, int buffer_id, StrView view);
void editor_cad_orbit(struct EditorState *editor, int buffer_id, float yaw_delta, float pitch_delta);
void editor_cad_pan(struct EditorState *editor, int buffer_id, float dx, float dy);
void editor_cad_zoom(struct EditorState *editor, int buffer_id, float factor);
void editor_cad_frame_all(struct EditorState *editor, int buffer_id);
/** @brief The status-line summary into `*out` (replaced); empty without a part. */
void editor_cad_summary(const struct EditorState *editor, int buffer_id, Str *out);
void editor_cad_handle_input(struct EditorState *editor);

// -- The viewer --
int editor_cad_viewer_new(struct EditorState *editor);
void editor_cad_viewer_resize_viewport(struct EditorState *editor, int buffer_id, int w, int h);
void editor_cad_viewer_orbit(struct EditorState *editor, int buffer_id, float yaw_delta, float pitch_delta);
void editor_cad_viewer_zoom(struct EditorState *editor, int buffer_id, float factor);
void editor_cad_viewer_pan(struct EditorState *editor, int buffer_id, float dx, float dy);
void editor_cad_viewer_frame_all(struct EditorState *editor, int buffer_id);
void editor_cad_viewer_set_time_range(struct EditorState *editor, int buffer_id, double from, double to);
/** @brief Clamps and sets the time, then rebuilds the scene through on_frame (if bound). */
void editor_cad_viewer_set_time(struct EditorState *editor, int buffer_id, double time);
void editor_cad_viewer_play(struct EditorState *editor, int buffer_id, bool playing);
void editor_cad_viewer_tick(struct EditorState *editor, int buffer_id, double seconds);
void editor_cad_viewer_bind_script(struct EditorState *editor, int buffer_id, StrView path);
bool editor_cad_viewer_run_script(struct EditorState *editor, int buffer_id);
/** @brief Re-runs every viewer bound to `path` (ascending buffer id); how many. */
int editor_cad_viewer_script_saved(struct EditorState *editor, StrView path);
void editor_cad_viewer_clear(struct EditorState *editor, int buffer_id);
ViewScene *editor_cad_viewer_scene(struct EditorState *editor, int buffer_id);
void editor_cad_viewer_scene_changed(struct EditorState *editor, int buffer_id);
/** @brief The status-line summary into `*out` (replaced). */
void editor_cad_viewer_summary(const struct EditorState *editor, int buffer_id, Str *out);
/** @brief :Viewer's path argument into `*out`: `%` is the current buffer's file. */
void editor_cad_viewer_script_argument(const struct EditorState *editor, StrView args, Str *out);
void editor_cad_viewer_handle_input(struct EditorState *editor);

// -- Host (the C++ editor, defined in editor_cad.cpp until it is C) --
int editor_cad_host_current_buffer(const struct EditorState *editor);
/** @brief A new empty buffer; its id. */
int editor_cad_host_create_buffer(struct EditorState *editor);
/** @brief Points the current pane at `buffer_id` (cursor and scroll reset). */
void editor_cad_host_show_buffer(struct EditorState *editor, int buffer_id);
void editor_cad_host_set_buffer_filename(struct EditorState *editor, int buffer_id, StrView filename);
void editor_cad_host_set_buffer_modified(struct EditorState *editor, int buffer_id, bool modified);
/** @brief The current buffer's filename into `*out` (replaced). */
void editor_cad_host_current_filename(const struct EditorState *editor, Str *out);
void editor_cad_host_enter_command(struct EditorState *editor);
/** @brief Opens the leader (which-key) menu if any bindings exist; false when there are none. */
bool editor_cad_host_leader(struct EditorState *editor);
/** @brief Mode::Prompt with `on_done` (owned from here on; not called on Escape). */
void editor_cad_host_begin_prompt(struct EditorState *editor, StrView title, StrView default_text,
                                  EditorPromptCallback on_done);
/** @brief The editor's Lua environment, or NULL. */
struct LuaEnvState *editor_cad_host_lua(const struct EditorState *editor);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
static_assert(sizeof(CadSketchTool) == sizeof(EditorCadSketchTool), "CadSketchTool must match");
static_assert(sizeof(CadView) == sizeof(EditorCadView), "CadView must match");
static_assert(sizeof(mep_cxx::ListField<CadSketchProfile>) == sizeof(CadSketchProfiles), "profiles must match");
static_assert(sizeof(mep_cxx::ListField<cad::Vec2d>) == sizeof(CadVec2s), "pending must match");
#endif

#undef MEP_CAD_FIELD

#endif  // MEP_EDITOR_CAD_H
