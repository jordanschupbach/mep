#ifndef MEP_EDITOR_MODEL3D_H
#define MEP_EDITOR_MODEL3D_H

// The in-pane 3D modeler (MODEL3D.md): one Model3DSession per buffer, opened
// by Editor::NewModel3DScene or OpenModel3DInPlace (LoadFile's
// .obj/.gltf/.glb/.iqm/.vox/.m3d/.blend branch), never reaped. Sessions are
// boxed in EditorState::model3d_sessions_ (an IntMap of Model3DSession *),
// so pointers to them stay valid across inserts. editor_model3d.c owns the
// store, every scene edit with its snapshot undo, camera/object keyframes,
// the .blend import (in-house reader, or Blender on a background job), the
// :w save and the Model3D keys; drawing, picking and the gizmo drags are
// the UI's.
//
// Deliberately free of any graphics type: `scene` is plain CPU data
// (model3d_doc.h) and the camera is yaw/pitch/distance/target rather than a
// Camera3D; the GPU mesh cache lives in the UI, keyed by buffer id and
// invalidated by `scene_generation`.
//
// Shared with C++ as one struct (C_MIGRATION_PLAN.md, pattern 2): the
// arrays read as std::vector-shaped ListFields, `object_keyframes` as a
// map of object id to track the UI can iterate, the enums as the enum
// classes C++ always had.

#include <stdbool.h>
#include <stddef.h>

#include "base/defaults.h"
#include "base/str.h"
#include "model3d_doc.h"

#ifdef __cplusplus
#include <vector>

#include "base/cxx_fields.h"
// Tools the modeler's toolbar offers (MODEL3D.md Phase 1). OrbitCam/PanCam
// camera manipulation and Move/Rotate/Scale's on-canvas drag are the UI's
// per-frame mouse-drag tracking; this only selects which drag is active.
enum class Model3DTool : int { Select, Move, Rotate, Scale, OrbitCam, PanCam };
#define MEP_M3D_FIELD(cxx, c) cxx
#else
#define MEP_M3D_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum EditorModel3DTool {
    EDITOR_MODEL3D_TOOL_SELECT,
    EDITOR_MODEL3D_TOOL_MOVE,
    EDITOR_MODEL3D_TOOL_ROTATE,
    EDITOR_MODEL3D_TOOL_SCALE,
    EDITOR_MODEL3D_TOOL_ORBIT_CAM,
    EDITOR_MODEL3D_TOOL_PAN_CAM
} EditorModel3DTool;

// Sparse update for Model3DSetCamera: each field applies only when its
// has_* flag is set, so a caller can change just what it passed.
typedef struct Model3DCameraParams {
    bool has_target MEP_DEFAULT(false);
    Model3DVec3 target;
    bool has_yaw MEP_DEFAULT(false);
    float yaw MEP_DEFAULT(0.0f);
    bool has_pitch MEP_DEFAULT(false);
    float pitch MEP_DEFAULT(0.0f);
    bool has_distance MEP_DEFAULT(false);
    float distance MEP_DEFAULT(0.0f);
    bool has_fov MEP_DEFAULT(false);
    float fov MEP_DEFAULT(0.0f);
} Model3DCameraParams;

// Sparse update for Model3DSetLight (MULTILIGHT_ANIMATION_PLAN.md Part A),
// the same "only touch what's given" shape. C callers start from
// editor_model3d_light_params_init.
typedef struct Model3DLightParams {
    bool has_type MEP_DEFAULT(false);
    MEP_M3D_FIELD(LightType, Model3DLightType) type MEP_DEFAULT(LightType::Directional);
    bool has_position MEP_DEFAULT(false);
    Model3DVec3 position;
    bool has_direction MEP_DEFAULT(false);
    Model3DVec3 direction;
    bool has_color MEP_DEFAULT(false);
    Model3DColor color;
    bool has_intensity MEP_DEFAULT(false);
    float intensity MEP_DEFAULT(1.0f);
    bool has_range MEP_DEFAULT(false);
    float range MEP_DEFAULT(10.0f);
    bool has_visible MEP_DEFAULT(false);
    bool visible MEP_DEFAULT(true);
} Model3DLightParams;

// One object's sparse transform update for Model3DSetTransformsBatch
// (lets an agent reposition many objects in one call).
typedef struct Model3DTransformUpdate {
    int object_id MEP_DEFAULT(0);
    bool has_position MEP_DEFAULT(false);
    Model3DVec3 position;
    bool has_rotation MEP_DEFAULT(false);
    Model3DVec3 rotation_deg;
    bool has_scale MEP_DEFAULT(false);
    Model3DVec3 scale;
} Model3DTransformUpdate;

// One object's colour for Model3DSetMaterialsBatch.
typedef struct Model3DMaterialUpdate {
    int object_id MEP_DEFAULT(0);
    Model3DColor color;
} Model3DMaterialUpdate;

// One camera keyframe (ANIMATION_VIDEO_PLAN.md Phase 1).
typedef struct Model3DCameraKeyframe {
    float time MEP_DEFAULT(0.0f);
    Model3DVec3 target;
    float yaw MEP_DEFAULT(0.0f);
    float pitch MEP_DEFAULT(0.0f);
    float distance MEP_DEFAULT(0.0f);
    float fov MEP_DEFAULT(0.0f);
} Model3DCameraKeyframe;

// One object keyframe (MULTILIGHT_ANIMATION_PLAN.md Part B). C code
// starts one from editor_model3d_object_keyframe_init (scale 1).
typedef struct Model3DObjectKeyframe {
    float time MEP_DEFAULT(0.0f);
    Model3DVec3 position;
    Model3DVec3 rotation_deg;
    Model3DVec3 scale MEP_DEFAULT({1.0f, 1.0f, 1.0f});
} Model3DObjectKeyframe;

typedef struct Model3DCameraKeyframes {
    Model3DCameraKeyframe *items;
    size_t len, cap;
} Model3DCameraKeyframes;

typedef struct Model3DObjectKeyframes {
    Model3DObjectKeyframe *items;
    size_t len, cap;
} Model3DObjectKeyframes;

// One animated object's keyframes, sorted by time.
typedef struct Model3DObjectTrack {
    int object_id;
    MEP_M3D_FIELD(mep_cxx::ListField<Model3DObjectKeyframe>, Model3DObjectKeyframes) keyframes;
} Model3DObjectTrack;

#ifdef __cplusplus
// The object tracks as C++ reads them: a map of object id to keyframe list
// (iteration yields {first, second} like the std::unordered_map it was,
// in ascending id order).
struct Model3DObjectTracksField {
    Model3DObjectTrack *items;
    size_t len, cap;

    struct Entry {
        const int &first;
        mep_cxx::ListField<Model3DObjectKeyframe> &second;
    };
    struct iterator {
        Model3DObjectTrack *p;
        Entry operator*() const { return Entry{p->object_id, p->keyframes}; }
        iterator &operator++() {
            ++p;
            return *this;
        }
        bool operator==(const iterator &o) const { return p == o.p; }
        bool operator!=(const iterator &o) const { return p != o.p; }
    };
    Model3DObjectTracksField() = default;
    Model3DObjectTracksField(const Model3DObjectTracksField &) = delete;
    Model3DObjectTracksField &operator=(const Model3DObjectTracksField &) = delete;
    iterator begin() const { return iterator{items}; }
    iterator end() const { return iterator{items + len}; }
    size_t size() const { return len; }
    bool empty() const { return len == 0; }
};
#endif

typedef struct Model3DObjectTracks {
    Model3DObjectTrack *items;
    size_t len, cap;
} Model3DObjectTracks;

// Whole-scene snapshots, oldest first.
typedef struct Model3DSceneStack {
    Model3DScene *items;
    size_t len, cap;
} Model3DSceneStack;

typedef struct Model3DSession {
    int buffer_id;
    Model3DScene scene;

    // Set for the placeholder session OpenModel3DInPlace creates for a
    // .blend source while Blender converts it on a background job: `scene`
    // is empty and every tool is inert until it clears. The pane shows
    // `blend_import_status` instead of the normal view meanwhile.
    bool blend_import_pending;
    MEP_M3D_FIELD(mep_cxx::StrField, Str) blend_import_status;

    // Orbit camera around `camera_target` (yaw/pitch in degrees, distance
    // in scene units); the UI turns it into a Camera3D.
    Model3DVec3 camera_target;
    float camera_yaw;
    float camera_pitch;
    float camera_distance;
    float camera_fov;

    // Optional camera animation, kept sorted by time. The camera_* fields
    // above stay the live viewport camera; setting the animation time
    // writes sampled values into them.
    MEP_M3D_FIELD(mep_cxx::ListField<Model3DCameraKeyframe>, Model3DCameraKeyframes) camera_keyframes;

    // Optional per-object animation keyed by object id (stable across
    // undo/redo), each track sorted by time. Session-only like the camera
    // animation: not saved, not part of undo. An object without a track is
    // not animated.
    MEP_M3D_FIELD(Model3DObjectTracksField, Model3DObjectTracks) object_keyframes;

    MEP_M3D_FIELD(mep_cxx::ListField<int>, Model3DInts) selection;  // object ids, in selection order
    MEP_M3D_FIELD(Model3DTool, EditorModel3DTool) tool;

    bool modified;
    // Snapshot undo/redo: one full scene copy per completed edit, never per
    // drag frame.
    MEP_M3D_FIELD(mep_cxx::ListField<Model3DScene>, Model3DSceneStack) undo_stack;
    MEP_M3D_FIELD(mep_cxx::ListField<Model3DScene>, Model3DSceneStack) redo_stack;

    // Set by the UI once a drag has pushed its one undo entry.
    bool dragging;

    int viewport_w, viewport_h;
    bool show_grid;
    bool wireframe;
    // View-only toggles: skip every texture map / skip lighting.
    bool show_textures;
    bool unlit;
    // Gizmo/free-drag edits round to a fixed step when on.
    bool snap_enabled;

    // Bumped by any scene mutation; nothing reads it today.
    bool dirty;
    // A fresh, process-unique value whenever `scene` is replaced wholesale
    // (new, import/reopen, undo, redo) or a mesh's own content changes
    // (vertex edits): what the UI's GPU mesh cache compares.
    int scene_generation;

    // Phase 3 vertex editing: when on, the viewport shows and drags the
    // vertices of the one selected object; `vertex_selection` holds vertex
    // indices into its mesh (cleared when leaving the mode or changing the
    // object selection).
    bool mesh_edit_mode;
    MEP_M3D_FIELD(mep_cxx::ListField<int>, Model3DInts) vertex_selection;
#ifdef __cplusplus
    using CameraKeyframe = Model3DCameraKeyframe;
    using ObjectKeyframe = Model3DObjectKeyframe;
    // Created and freed by editor_model3d_* only (boxed in EditorState).
    Model3DSession() = delete;
    Model3DSession(const Model3DSession &) = delete;
    Model3DSession &operator=(const Model3DSession &) = delete;
    ~Model3DSession() = delete;
#endif
} Model3DSession;

struct EditorState;

void editor_model3d_light_params_init(Model3DLightParams *p);
void editor_model3d_object_keyframe_init(Model3DObjectKeyframe *kf);

// -- Sessions --
Model3DSession *editor_model3d_find(const struct EditorState *editor, int buffer_id);
size_t editor_model3d_count(const struct EditorState *editor);
const Model3DSession *editor_model3d_at(const struct EditorState *editor, size_t index);
void editor_model3d_free_all(struct EditorState *editor);
/** @brief A new empty scene in a new buffer, shown in the current pane (Mode::Model3D); the buffer id. */
int editor_model3d_new_scene(struct EditorState *editor);
void editor_model3d_resize_viewport(struct EditorState *editor, int buffer_id, int w, int h);
/** @brief Installs `scene` (taken; left initialised and empty) as `buffer_id`'s session, camera fitted. */
void editor_model3d_finish_open(struct EditorState *editor, int buffer_id, Model3DScene *scene);
/** @brief Opens a model file into the current pane (reusing a buffer already on `path`). */
void editor_model3d_open(struct EditorState *editor, StrView path);
/** @brief Completes a Blender conversion job (from its on_exit). */
void editor_model3d_finish_blend_import(struct EditorState *editor, int buffer_id, StrView original_path, StrView script_path,
                                        StrView glb_path, int exit_code, StrView child_output);
/** @brief Writes the scene as glTF; sets the status either way. */
bool editor_model3d_save(struct EditorState *editor, Model3DSession *sess, StrView path);

// -- Edits (each as the editor's method of the same name) --
void editor_model3d_push_undo(struct EditorState *editor, int buffer_id);
void editor_model3d_undo(struct EditorState *editor, int buffer_id);
void editor_model3d_redo(struct EditorState *editor, int buffer_id);
int editor_model3d_add_primitive(struct EditorState *editor, int buffer_id, Model3DPrimitiveKind kind);
int editor_model3d_add_lathe(struct EditorState *editor, int buffer_id, const Model3DVec2 *profile, size_t n, int segments,
                             bool cap_top, bool cap_bottom);
int editor_model3d_add_custom_mesh(struct EditorState *editor, int buffer_id, const Model3DVec3 *positions, size_t npositions,
                                   const unsigned int *indices, size_t nindices, StrView name, const float *texcoords,
                                   size_t ntexcoords);
bool editor_model3d_delete_object(struct EditorState *editor, int buffer_id, int object_id, bool cascade);
int editor_model3d_duplicate_object(struct EditorState *editor, int buffer_id, int object_id, bool cascade);
bool editor_model3d_set_transform(struct EditorState *editor, int buffer_id, int object_id, bool has_position,
                                  Model3DVec3 position, bool has_rotation, Model3DVec3 rotation_deg, bool has_scale,
                                  Model3DVec3 scale);
bool editor_model3d_set_material(struct EditorState *editor, int buffer_id, int object_id, Model3DColor color,
                                 bool has_roughness, float roughness, bool has_metallic, float metallic);
int editor_model3d_add_light(struct EditorState *editor, int buffer_id, Model3DLightType type);
bool editor_model3d_set_light(struct EditorState *editor, int buffer_id, int light_id, const Model3DLightParams *params);
bool editor_model3d_delete_light(struct EditorState *editor, int buffer_id, int light_id);
/** @brief `kind` is a TextureMapKind (0 albedo, 1 normal, 2 roughness, 3 metallic); an empty path clears the slot. */
bool editor_model3d_set_texture(struct EditorState *editor, int buffer_id, int object_id, StrView path, int kind);
bool editor_model3d_rename_object(struct EditorState *editor, int buffer_id, int object_id, StrView name);
bool editor_model3d_set_visible(struct EditorState *editor, int buffer_id, int object_id, bool visible);
void editor_model3d_set_selection(struct EditorState *editor, int buffer_id, const int *ids, size_t n);
void editor_model3d_set_camera(struct EditorState *editor, int buffer_id, const Model3DCameraParams *params);
void editor_model3d_set_view(struct EditorState *editor, int buffer_id, bool has_show_grid, bool show_grid, bool has_wireframe,
                             bool wireframe, bool has_snap, bool snap, bool has_show_textures, bool show_textures,
                             bool has_unlit, bool unlit);
void editor_model3d_frame_all(struct EditorState *editor, int buffer_id);
int editor_model3d_set_transforms_batch(struct EditorState *editor, int buffer_id, const Model3DTransformUpdate *updates,
                                        size_t n);
int editor_model3d_set_materials_batch(struct EditorState *editor, int buffer_id, const Model3DMaterialUpdate *updates,
                                       size_t n);
int editor_model3d_delete_objects_batch(struct EditorState *editor, int buffer_id, const int *ids, size_t n, bool cascade);
int editor_model3d_duplicate_mirrored(struct EditorState *editor, int buffer_id, int object_id, char axis);
/** @brief The new copies' ids into `*out` (appended). */
void editor_model3d_radial_array(struct EditorState *editor, int buffer_id, int object_id, int count, char axis,
                                 Model3DInts *out);
int editor_model3d_group_objects(struct EditorState *editor, int buffer_id, const int *ids, size_t n);
bool editor_model3d_set_parent(struct EditorState *editor, int buffer_id, int object_id, int parent_id);

// -- Mesh edits (each through model3d_scene_ensure_unique_mesh, with undo) --
bool editor_model3d_set_vertex_position(struct EditorState *editor, int buffer_id, int object_id, int vertex_index,
                                        Model3DVec3 local_position);
bool editor_model3d_delete_vertices(struct EditorState *editor, int buffer_id, int object_id, const int *v, size_t n);
bool editor_model3d_merge_vertices(struct EditorState *editor, int buffer_id, int object_id, const int *v, size_t n);
bool editor_model3d_recalculate_normals(struct EditorState *editor, int buffer_id, int object_id);
void editor_model3d_subdivide_faces(struct EditorState *editor, int buffer_id, int object_id, const int *v, size_t n,
                                    Model3DInts *out);
void editor_model3d_extrude_faces(struct EditorState *editor, int buffer_id, int object_id, const int *v, size_t n,
                                  float distance, Model3DInts *out);
bool editor_model3d_dissolve_vertex(struct EditorState *editor, int buffer_id, int object_id, int vertex_index);
void editor_model3d_inset_faces(struct EditorState *editor, int buffer_id, int object_id, const int *v, size_t n, float amount,
                                Model3DInts *out);
int editor_model3d_add_vertex(struct EditorState *editor, int buffer_id, int object_id, Model3DVec3 local_position);
bool editor_model3d_make_face(struct EditorState *editor, int buffer_id, int object_id, const int *v, size_t n);
int editor_model3d_merge_by_distance(struct EditorState *editor, int buffer_id, int object_id, float threshold);
bool editor_model3d_flip_normals(struct EditorState *editor, int buffer_id, int object_id);
void editor_model3d_bump_scene_generation(struct EditorState *editor, int buffer_id);

// -- Animation --
void editor_model3d_anim_add_camera_keyframe(struct EditorState *editor, int buffer_id, const Model3DCameraKeyframe *kf);
void editor_model3d_anim_clear_camera(struct EditorState *editor, int buffer_id);
void editor_model3d_anim_orbit_camera(struct EditorState *editor, int buffer_id, Model3DVec3 target, float distance, float pitch,
                                      float fov, float duration, float start_yaw, float revolutions);
void editor_model3d_anim_set_camera_time(struct EditorState *editor, int buffer_id, float time);
void editor_model3d_anim_add_object_keyframe(struct EditorState *editor, int buffer_id, int object_id,
                                             const Model3DObjectKeyframe *kf);
void editor_model3d_anim_clear_object_keyframes(struct EditorState *editor, int buffer_id, int object_id);
void editor_model3d_anim_set_object_time(struct EditorState *editor, int buffer_id, int object_id, float time);
void editor_model3d_anim_move_object(struct EditorState *editor, int buffer_id, int object_id, Model3DVec3 from, Model3DVec3 to,
                                     float duration);
/** @brief The camera at `time` (linear between bracketing keyframes, clamped); the live camera without keyframes. */
void editor_model3d_sample_camera(const Model3DSession *sess, float time, Model3DCameraKeyframe *out);
/** @brief Object `object_id`'s transform at `time`; its live transform without a track, identity if absent. */
void editor_model3d_sample_object(const Model3DSession *sess, int object_id, float time, Model3DObjectKeyframe *out);
/** @brief The track for `object_id`, or NULL. */
const Model3DObjectKeyframes *editor_model3d_object_track(const Model3DSession *sess, int object_id);
/** @brief World-space bounds of every object (transform applied); (-1,-1,-1)..(1,1,1) for a meshless scene. */
void editor_model3d_world_bounds(const Model3DScene *scene, Model3DVec3 *out_min, Model3DVec3 *out_max);

// -- Keys --
void editor_model3d_handle_input(struct EditorState *editor);
void editor_model3d_wheel(struct EditorState *editor, float dx, float dy);

// -- Host (the C++ editor, defined in editor_model3d.cpp until it is C) --
int editor_model3d_host_current_buffer(const struct EditorState *editor);
/** @brief The non-deleted buffer in the active workspace whose filename is `path`, or -1. */
int editor_model3d_host_find_buffer(const struct EditorState *editor, StrView path);
/** @brief A new empty buffer named `path` ("" for none); its id. */
int editor_model3d_host_create_buffer(struct EditorState *editor, StrView path);
/** @brief Points the current pane at `buffer_id` (cursor and scroll reset). */
void editor_model3d_host_show_buffer(struct EditorState *editor, int buffer_id);
void editor_model3d_host_enter_command(struct EditorState *editor);
/** @brief Opens the leader (which-key) menu if any bindings exist; false when there are none. */
bool editor_model3d_host_leader(struct EditorState *editor);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
static_assert(sizeof(Model3DTool) == sizeof(EditorModel3DTool), "Model3DTool must match");
static_assert(sizeof(Model3DObjectTracksField) == sizeof(Model3DObjectTracks), "tracks must match");
static_assert(sizeof(mep_cxx::ListField<Model3DScene>) == sizeof(Model3DSceneStack), "scene stack must match");

inline Model3DCameraKeyframe Model3DSampleCameraAtTime(const Model3DSession &sess, float time) {
    Model3DCameraKeyframe out;
    editor_model3d_sample_camera(&sess, time, &out);
    return out;
}
inline Model3DObjectKeyframe Model3DSampleObjectAtTime(const Model3DSession &sess, int object_id, float time) {
    Model3DObjectKeyframe out;
    editor_model3d_sample_object(&sess, object_id, time, &out);
    return out;
}
inline void ComputeSceneWorldBounds(const Scene &scene, Vec3f *out_min, Vec3f *out_max) {
    editor_model3d_world_bounds(&scene, out_min, out_max);
}
#endif

#undef MEP_M3D_FIELD

#endif  // MEP_EDITOR_MODEL3D_H
