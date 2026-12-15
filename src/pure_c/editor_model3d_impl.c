// Pure-C core: src/editor_model3d.cpp translated (plans/PURE_C_SPRINT_PLAN.md
// S3, plans/pure_c_translation_brief.md). The 3D modeler's editor side: the
// Editor's Model3D methods forward to editor_model3d.c (sessions, edits,
// undo, keyframes, the .blend import, keys), and the host functions give
// that C the parts of the editor that were in C++ (buffers, the current
// pane, the command line, which-key).

#include "editor.h"

#include <stdlib.h>

#include "editor_model3d.h"

// std::vector<int>(l) and l freed: the list's storage is taken over.
static EdIntList m3d_take_ints(Model3DInts *l) {
    EdIntList out = {0};
    out.items = l->items;
    out.len = l->len;
    out.cap = l->cap;
    l->items = NULL;
    l->len = 0;
    l->cap = 0;
    return out;
}

int editor_model3d_host_current_buffer(const EditorState *editor) { return ed_current_buffer_id((EditorState *)editor); }
int editor_model3d_host_find_buffer(const EditorState *editor, StrView path) {
    return ed_model3_d_host_find_buffer((EditorState *)editor, path);
}
int editor_model3d_host_create_buffer(EditorState *editor, StrView path) { return ed_model3_d_host_create_buffer(editor, path); }
void editor_model3d_host_show_buffer(EditorState *editor, int buffer_id) { ed_model3_d_host_show_buffer(editor, buffer_id); }
void editor_model3d_host_enter_command(EditorState *editor) { ed_model3_d_host_enter_command(editor); }
bool editor_model3d_host_leader(EditorState *editor) { return ed_model3_d_host_leader(editor); }

int ed_model3_d_host_find_buffer(EditorState *e, StrView path) {
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_in_active_workspace(e, (int)i)) continue;
        const BufferCore *b = ed_buffer_at(e, i);
        if (!b->deleted && b->filename.len != 0 && sv_eq(str_view(&b->filename), path)) return (int)i;
    }
    return -1;
}
int ed_model3_d_host_create_buffer(EditorState *e, StrView path) {
    int buffer_id = ed_create_empty_buffer(e);
    if (path.len != 0) str_set(&ed_buffer_at(e, (size_t)buffer_id)->filename, path);
    return buffer_id;
}
void ed_model3_d_host_show_buffer(EditorState *e, int buffer_id) {
    ed_cur_pane(e)->buffer_id = buffer_id;
    ed_cur_pane(e)->cursor = (CursorPos){0, 0};
    ed_cur_pane(e)->scroll_row = 0;
}
void ed_model3_d_host_enter_command(EditorState *e) { ed_enter_command(e); }
bool ed_model3_d_host_leader(EditorState *e) {
    if (e->whichkey_bindings_.len == 0) return false;
    ed_trigger_which_key(e);
    return true;
}

// --- In-pane 3D modeler (MODEL3D.md) ----------------------------------------

bool ed_is_model3_d_buffer(EditorState *e, int buffer_id) { return editor_model3d_find(e, buffer_id) != NULL; }

const Model3DSession *ed_get_model3_d(EditorState *e, int buffer_id) { return editor_model3d_find(e, buffer_id); }
Model3DSession *ed_get_model3_d_mutable(EditorState *e, int buffer_id) { return editor_model3d_find(e, buffer_id); }
int ed_new_model3_d_scene(EditorState *e) { return editor_model3d_new_scene(e); }
void ed_resize_model3_d_viewport(EditorState *e, int buffer_id, int w, int h) {
    editor_model3d_resize_viewport(e, buffer_id, w, h);
}
// `scene` is taken over: the C side moves it into the session (leaving it
// initialised and empty), and what is left is freed as the C++ by-value
// parameter's destructor did.
void ed_model3_d_finish_open(EditorState *e, int buffer_id, Model3DScene scene) {
    editor_model3d_finish_open(e, buffer_id, &scene);
    model3d_scene_free(&scene);
}
void ed_open_model3_d_in_place(EditorState *e, StrView path) { editor_model3d_open(e, path); }
void ed_model3_d_finish_blend_import(EditorState *e, int buffer_id, StrView original_path, StrView script_path,
                                     StrView glb_path, int exit_code, StrView child_output) {
    editor_model3d_finish_blend_import(e, buffer_id, original_path, script_path, glb_path, exit_code, child_output);
}

void ed_push_undo_model3_d(EditorState *e, int buffer_id) { editor_model3d_push_undo(e, buffer_id); }
void ed_undo_model3_d(EditorState *e, int buffer_id) { editor_model3d_undo(e, buffer_id); }
void ed_redo_model3_d(EditorState *e, int buffer_id) { editor_model3d_redo(e, buffer_id); }

int ed_model3_d_add_primitive(EditorState *e, int buffer_id, Model3DPrimitiveKind kind) {
    return editor_model3d_add_primitive(e, buffer_id, kind);
}
int ed_model3_d_add_lathe(EditorState *e, int buffer_id, const Model3DVec2List *profile, int segments, bool cap_top,
                          bool cap_bottom) {
    return editor_model3d_add_lathe(e, buffer_id, profile->items, profile->len, segments, cap_top, cap_bottom);
}
int ed_model3_d_add_custom_mesh(EditorState *e, int buffer_id, const Model3DVec3List *positions, const EdUintList *indices,
                                StrView name, const EdFloatList *texcoords) {
    return editor_model3d_add_custom_mesh(e, buffer_id, positions->items, positions->len, indices->items, indices->len, name,
                                          texcoords ? texcoords->items : NULL, texcoords ? texcoords->len : 0);
}
bool ed_model3_d_delete_object(EditorState *e, int buffer_id, int object_id, bool cascade) {
    return editor_model3d_delete_object(e, buffer_id, object_id, cascade);
}
int ed_model3_d_duplicate_object(EditorState *e, int buffer_id, int object_id, bool cascade) {
    return editor_model3d_duplicate_object(e, buffer_id, object_id, cascade);
}
bool ed_model3_d_set_transform(EditorState *e, int buffer_id, int object_id, bool has_position, Model3DVec3 position,
                               bool has_rotation, Model3DVec3 rotation_deg, bool has_scale, Model3DVec3 scale) {
    return editor_model3d_set_transform(e, buffer_id, object_id, has_position, position, has_rotation, rotation_deg, has_scale,
                                        scale);
}
bool ed_model3_d_set_material(EditorState *e, int buffer_id, int object_id, Model3DColor color, bool has_roughness,
                              float roughness, bool has_metallic, float metallic) {
    return editor_model3d_set_material(e, buffer_id, object_id, color, has_roughness, roughness, has_metallic, metallic);
}
int ed_model3_d_add_light(EditorState *e, int buffer_id, Model3DLightType type) {
    return editor_model3d_add_light(e, buffer_id, type);
}
bool ed_model3_d_set_light(EditorState *e, int buffer_id, int light_id, const Model3DLightParams *params) {
    return editor_model3d_set_light(e, buffer_id, light_id, params);
}
bool ed_model3_d_delete_light(EditorState *e, int buffer_id, int light_id) {
    return editor_model3d_delete_light(e, buffer_id, light_id);
}
bool ed_model3_d_set_texture(EditorState *e, int buffer_id, int object_id, StrView path, int kind) {
    return editor_model3d_set_texture(e, buffer_id, object_id, path, kind);
}
bool ed_model3_d_rename_object(EditorState *e, int buffer_id, int object_id, StrView name) {
    return editor_model3d_rename_object(e, buffer_id, object_id, name);
}
bool ed_model3_d_set_visible(EditorState *e, int buffer_id, int object_id, bool visible) {
    return editor_model3d_set_visible(e, buffer_id, object_id, visible);
}
void ed_model3_d_set_selection(EditorState *e, int buffer_id, const EdIntList *object_ids) {
    editor_model3d_set_selection(e, buffer_id, object_ids->items, object_ids->len);
}
void ed_model3_d_set_camera(EditorState *e, int buffer_id, const Model3DCameraParams *params) {
    editor_model3d_set_camera(e, buffer_id, params);
}
void ed_model3_d_anim_add_camera_keyframe(EditorState *e, int buffer_id, const Model3DCameraKeyframe *kf) {
    editor_model3d_anim_add_camera_keyframe(e, buffer_id, kf);
}
void ed_model3_d_anim_clear_camera(EditorState *e, int buffer_id) { editor_model3d_anim_clear_camera(e, buffer_id); }
void ed_model3_d_anim_orbit_camera(EditorState *e, int buffer_id, Model3DVec3 target, float distance, float pitch, float fov,
                                   float duration, float start_yaw, float revolutions) {
    editor_model3d_anim_orbit_camera(e, buffer_id, target, distance, pitch, fov, duration, start_yaw, revolutions);
}
void ed_model3_d_anim_set_camera_time(EditorState *e, int buffer_id, float time) {
    editor_model3d_anim_set_camera_time(e, buffer_id, time);
}
void ed_model3_d_anim_add_object_keyframe(EditorState *e, int buffer_id, int object_id, const Model3DObjectKeyframe *kf) {
    editor_model3d_anim_add_object_keyframe(e, buffer_id, object_id, kf);
}
void ed_model3_d_anim_clear_object_keyframes(EditorState *e, int buffer_id, int object_id) {
    editor_model3d_anim_clear_object_keyframes(e, buffer_id, object_id);
}
void ed_model3_d_anim_set_object_time(EditorState *e, int buffer_id, int object_id, float time) {
    editor_model3d_anim_set_object_time(e, buffer_id, object_id, time);
}
void ed_model3_d_anim_move_object(EditorState *e, int buffer_id, int object_id, Model3DVec3 from, Model3DVec3 to,
                                  float duration) {
    editor_model3d_anim_move_object(e, buffer_id, object_id, from, to, duration);
}
bool ed_save_model3_d_file(EditorState *e, Model3DSession *sess, StrView path) { return editor_model3d_save(e, sess, path); }
void ed_model3_d_set_view(EditorState *e, int buffer_id, bool has_show_grid, bool show_grid, bool has_wireframe,
                          bool wireframe, bool has_snap, bool snap, bool has_show_textures, bool show_textures, bool has_unlit,
                          bool unlit) {
    editor_model3d_set_view(e, buffer_id, has_show_grid, show_grid, has_wireframe, wireframe, has_snap, snap, has_show_textures,
                            show_textures, has_unlit, unlit);
}
void ed_model3_d_frame_all(EditorState *e, int buffer_id) { editor_model3d_frame_all(e, buffer_id); }
int ed_model3_d_set_transforms_batch(EditorState *e, int buffer_id, const Model3DTransformUpdateList *updates) {
    return editor_model3d_set_transforms_batch(e, buffer_id, updates->items, updates->len);
}
int ed_model3_d_set_materials_batch(EditorState *e, int buffer_id, const Model3DMaterialUpdateList *updates) {
    return editor_model3d_set_materials_batch(e, buffer_id, updates->items, updates->len);
}
int ed_model3_d_delete_objects_batch(EditorState *e, int buffer_id, const EdIntList *object_ids, bool cascade) {
    return editor_model3d_delete_objects_batch(e, buffer_id, object_ids->items, object_ids->len, cascade);
}
int ed_model3_d_duplicate_mirrored(EditorState *e, int buffer_id, int object_id, char axis) {
    return editor_model3d_duplicate_mirrored(e, buffer_id, object_id, axis);
}
EdIntList ed_model3_d_radial_array(EditorState *e, int buffer_id, int object_id, int count, char axis) {
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_radial_array(e, buffer_id, object_id, count, axis, &out);
    return m3d_take_ints(&out);
}
int ed_model3_d_group_objects(EditorState *e, int buffer_id, const EdIntList *object_ids) {
    return editor_model3d_group_objects(e, buffer_id, object_ids->items, object_ids->len);
}
bool ed_model3_d_set_parent(EditorState *e, int buffer_id, int object_id, int parent_id) {
    return editor_model3d_set_parent(e, buffer_id, object_id, parent_id);
}
bool ed_model3_d_set_vertex_position(EditorState *e, int buffer_id, int object_id, int vertex_index,
                                     Model3DVec3 local_position) {
    return editor_model3d_set_vertex_position(e, buffer_id, object_id, vertex_index, local_position);
}
bool ed_model3_d_delete_vertices(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices) {
    return editor_model3d_delete_vertices(e, buffer_id, object_id, vertex_indices->items, vertex_indices->len);
}
bool ed_model3_d_merge_vertices(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices) {
    return editor_model3d_merge_vertices(e, buffer_id, object_id, vertex_indices->items, vertex_indices->len);
}
bool ed_model3_d_recalculate_normals(EditorState *e, int buffer_id, int object_id) {
    return editor_model3d_recalculate_normals(e, buffer_id, object_id);
}
EdIntList ed_model3_d_subdivide_faces(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices) {
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_subdivide_faces(e, buffer_id, object_id, vertex_indices->items, vertex_indices->len, &out);
    return m3d_take_ints(&out);
}
EdIntList ed_model3_d_extrude_faces(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices,
                                    float distance) {
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_extrude_faces(e, buffer_id, object_id, vertex_indices->items, vertex_indices->len, distance, &out);
    return m3d_take_ints(&out);
}
bool ed_model3_d_dissolve_vertex(EditorState *e, int buffer_id, int object_id, int vertex_index) {
    return editor_model3d_dissolve_vertex(e, buffer_id, object_id, vertex_index);
}
EdIntList ed_model3_d_inset_faces(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices,
                                  float amount) {
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_inset_faces(e, buffer_id, object_id, vertex_indices->items, vertex_indices->len, amount, &out);
    return m3d_take_ints(&out);
}
int ed_model3_d_add_vertex(EditorState *e, int buffer_id, int object_id, Model3DVec3 local_position) {
    return editor_model3d_add_vertex(e, buffer_id, object_id, local_position);
}
bool ed_model3_d_make_face(EditorState *e, int buffer_id, int object_id, const EdIntList *vertex_indices) {
    return editor_model3d_make_face(e, buffer_id, object_id, vertex_indices->items, vertex_indices->len);
}
int ed_model3_d_merge_by_distance(EditorState *e, int buffer_id, int object_id, float threshold) {
    return editor_model3d_merge_by_distance(e, buffer_id, object_id, threshold);
}
bool ed_model3_d_flip_normals(EditorState *e, int buffer_id, int object_id) {
    return editor_model3d_flip_normals(e, buffer_id, object_id);
}
void ed_model3_d_bump_scene_generation(EditorState *e, int buffer_id) { editor_model3d_bump_scene_generation(e, buffer_id); }
void ed_handle_model3_d_input(EditorState *e) { editor_model3d_handle_input(e); }
void ed_wheel_scroll_model3_d(EditorState *e, float dx, float dy) { editor_model3d_wheel(e, dx, dy); }
