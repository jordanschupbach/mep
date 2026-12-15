// Pure-C core: src/editor_cad.cpp translated (plans/PURE_C_SPRINT_PLAN.md
// S3, plans/pure_c_translation_brief.md). The CAD panes' editor functions:
// forwarders to editor_cad.c, plus the editor_cad_host_* hooks it calls
// back into the editor through (C++: struct EditorCadHost).

#include "editor.h"

#include <stdlib.h>

#include "editor_cad.h"
#include "lua_env.h"

// --- The host hooks (C++: EditorCadHost's static functions) ----------------------

int editor_cad_host_current_buffer(const EditorState *editor) { return ed_cur_pane((EditorState *)editor)->buffer_id; }
int editor_cad_host_create_buffer(EditorState *editor) { return ed_create_empty_buffer(editor); }
void editor_cad_host_show_buffer(EditorState *editor, int buffer_id) {
    ed_cur_pane(editor)->buffer_id = buffer_id;
    ed_cur_pane(editor)->cursor = (CursorPos){0, 0};
    ed_cur_pane(editor)->scroll_row = 0;
}
void editor_cad_host_set_buffer_filename(EditorState *editor, int buffer_id, StrView filename) {
    str_set(&ed_buffer_at(editor, (size_t)buffer_id)->filename, filename);
}
void editor_cad_host_set_buffer_modified(EditorState *editor, int buffer_id, bool modified) {
    ed_buffer_at(editor, (size_t)buffer_id)->modified = modified;
}
void editor_cad_host_current_filename(const EditorState *editor, Str *out) {
    const BufferCore *buf = ed_current_buffer((EditorState *)editor);
    str_set(out, str_view(&buf->filename));
}
void editor_cad_host_enter_command(EditorState *editor) { ed_enter_command(editor); }
bool editor_cad_host_leader(EditorState *editor) {
    if (editor->whichkey_bindings_.len == 0) return false;
    ed_trigger_which_key(editor);
    return true;
}
void editor_cad_host_begin_prompt(EditorState *editor, StrView title, StrView default_text, EditorPromptCallback on_done) {
    ed_begin_prompt_native_2(editor, title, default_text, on_done, false);
}
LuaEnvState *editor_cad_host_lua(const EditorState *editor) { return editor->lua_; }

// --- The 2D sketcher ------------------------------------------------------------

bool ed_is_cad_sketch_buffer(EditorState *e, int buffer_id) { return editor_cad_sketch_find(e, buffer_id) != NULL; }
void ed_handle_cad_sketch_input(EditorState *e) { editor_cad_sketch_handle_input(e); }
int ed_new_cad_sketch(EditorState *e) { return editor_cad_sketch_new(e); }
const CadSketchSession *ed_get_cad_sketch(EditorState *e, int buffer_id) { return editor_cad_sketch_find(e, buffer_id); }
CadSketchSession *ed_get_cad_sketch_mutable(EditorState *e, int buffer_id) { return editor_cad_sketch_find(e, buffer_id); }
void ed_resize_cad_sketch_viewport(EditorState *e, int buffer_id, int w, int h) {
    editor_cad_sketch_resize_viewport(e, buffer_id, w, h);
}
int ed_cad_sketch_add_point(EditorState *e, int buffer_id, double x, double y, bool fixed) {
    return editor_cad_sketch_add_point(e, buffer_id, x, y, fixed);
}
int ed_cad_sketch_add_line(EditorState *e, int buffer_id, double x0, double y0, double x1, double y1, bool construction) {
    return editor_cad_sketch_add_line(e, buffer_id, x0, y0, x1, y1, construction);
}
int ed_cad_sketch_add_line_from_points(EditorState *e, int buffer_id, int start_point, int end_point, bool construction) {
    return editor_cad_sketch_add_line_from_points(e, buffer_id, start_point, end_point, construction);
}
int ed_cad_sketch_add_arc(EditorState *e, int buffer_id, double cx, double cy, double sx, double sy, double ex, double ey,
                          bool ccw, bool construction) {
    return editor_cad_sketch_add_arc(e, buffer_id, cx, cy, sx, sy, ex, ey, ccw, construction);
}
int ed_cad_sketch_add_circle(EditorState *e, int buffer_id, double cx, double cy, double radius, bool construction) {
    return editor_cad_sketch_add_circle(e, buffer_id, cx, cy, radius, construction);
}
int ed_cad_sketch_add_ellipse(EditorState *e, int buffer_id, double cx, double cy, double major, double minor,
                              double rotation, bool construction) {
    return editor_cad_sketch_add_ellipse(e, buffer_id, cx, cy, major, minor, rotation, construction);
}
EdIntList ed_cad_sketch_add_rectangle(EditorState *e, int buffer_id, double x0, double y0, double x1, double y1,
                                      bool construction) {
    EdIntList out = {0};
    int ids[4];
    if (!editor_cad_sketch_add_rectangle(e, buffer_id, x0, y0, x1, y1, construction, ids)) return out;
    for (int i = 0; i < 4; i++) array_push(&out, ids[i]);
    return out;
}
int ed_cad_sketch_constrain(EditorState *e, int buffer_id, StrView kind, const EdIntList *points,
                            const EdIntList *entities, double value) {
    return editor_cad_sketch_constrain(e, buffer_id, kind, points->items, points->len, entities->items, entities->len,
                                       value);
}
bool ed_cad_sketch_remove_constraint(EditorState *e, int buffer_id, int constraint_id) {
    return editor_cad_sketch_remove_constraint(e, buffer_id, constraint_id);
}
bool ed_cad_sketch_delete_entity(EditorState *e, int buffer_id, int entity_id) {
    return editor_cad_sketch_delete_entity(e, buffer_id, entity_id);
}
bool ed_cad_sketch_set_point(EditorState *e, int buffer_id, int point_id, double x, double y) {
    return editor_cad_sketch_set_point(e, buffer_id, point_id, x, y);
}
bool ed_cad_sketch_set_point_fixed(EditorState *e, int buffer_id, int point_id, bool fixed) {
    return editor_cad_sketch_set_point_fixed(e, buffer_id, point_id, fixed);
}
bool ed_cad_sketch_set_construction(EditorState *e, int buffer_id, int entity_id, bool construction) {
    return editor_cad_sketch_set_construction(e, buffer_id, entity_id, construction);
}
bool ed_cad_sketch_set_constraint_value(EditorState *e, int buffer_id, int constraint_id, double value) {
    return editor_cad_sketch_set_constraint_value(e, buffer_id, constraint_id, value);
}
bool ed_cad_sketch_solve(EditorState *e, int buffer_id) { return editor_cad_sketch_solve(e, buffer_id); }
bool ed_cad_sketch_drag_point(EditorState *e, int buffer_id, int point_id, double x, double y) {
    return editor_cad_sketch_drag_point(e, buffer_id, point_id, x, y);
}
bool ed_cad_sketch_select(EditorState *e, int buffer_id, const EdIntList *points, const EdIntList *entities) {
    return editor_cad_sketch_select(e, buffer_id, points->items, points->len, entities->items, entities->len);
}
// *points / *entities (when non-NULL) are replaced.
void ed_cad_sketch_get_selection(EditorState *e, int buffer_id, EdIntList *points, EdIntList *entities) {
    CadInts p = {NULL, 0, 0};
    CadInts en = {NULL, 0, 0};
    editor_cad_sketch_get_selection(e, buffer_id, points != NULL ? &p : NULL, entities != NULL ? &en : NULL);
    if (points != NULL) {
        array_clear(points);
        for (size_t i = 0; i < p.len; i++) array_push(points, p.items[i]);
    }
    if (entities != NULL) {
        array_clear(entities);
        for (size_t i = 0; i < en.len; i++) array_push(entities, en.items[i]);
    }
    free(p.items);
    free(en.items);
}
int ed_cad_sketch_pick(EditorState *e, int buffer_id, double x, double y, double radius, bool *is_point) {
    return editor_cad_sketch_pick(e, buffer_id, x, y, radius, is_point);
}
void ed_cad_sketch_fit_view(EditorState *e, int buffer_id) { editor_cad_sketch_fit_view(e, buffer_id); }

// --- The part pane ----------------------------------------------------------------

bool ed_is_cad_buffer(EditorState *e, int buffer_id) { return editor_cad_find(e, buffer_id) != NULL; }
void ed_handle_cad_input(EditorState *e) { editor_cad_handle_input(e); }
int ed_new_cad(EditorState *e) { return editor_cad_new(e); }
const CadSession *ed_get_cad(EditorState *e, int buffer_id) { return editor_cad_find(e, buffer_id); }
CadSession *ed_get_cad_mutable(EditorState *e, int buffer_id) { return editor_cad_find(e, buffer_id); }
void ed_resize_cad_viewport(EditorState *e, int buffer_id, int w, int h) { editor_cad_resize_viewport(e, buffer_id, w, h); }
bool ed_open_cad_in_place(EditorState *e, StrView path) { return editor_cad_open(e, path); }
bool ed_save_cad(EditorState *e, int buffer_id, StrView path) { return editor_cad_save(e, buffer_id, path); }
bool ed_cad_rebuild(EditorState *e, int buffer_id) { return editor_cad_rebuild(e, buffer_id); }
int ed_cad_add_sketch_from(EditorState *e, int buffer_id, int sketch_buffer_id, StrView name) {
    return editor_cad_add_sketch_from(e, buffer_id, sketch_buffer_id, name);
}
int ed_cad_add_extrude(EditorState *e, int buffer_id, int sketch_feature, double distance, StrView combine, StrView name) {
    return editor_cad_add_extrude(e, buffer_id, sketch_feature, distance, combine, name);
}
int ed_cad_add_revolve(EditorState *e, int buffer_id, int sketch_feature, int axis_entity, double angle, StrView combine,
                       StrView name) {
    return editor_cad_add_revolve(e, buffer_id, sketch_feature, axis_entity, angle, combine, name);
}
bool ed_cad_set_feature_number(EditorState *e, int buffer_id, int feature, StrView field, double value) {
    return editor_cad_set_feature_number(e, buffer_id, feature, field, value);
}
bool ed_cad_suppress_feature(EditorState *e, int buffer_id, int feature, bool suppressed) {
    return editor_cad_suppress_feature(e, buffer_id, feature, suppressed);
}
bool ed_cad_remove_feature(EditorState *e, int buffer_id, int feature) { return editor_cad_remove_feature(e, buffer_id, feature); }
bool ed_cad_select_feature(EditorState *e, int buffer_id, int feature) { return editor_cad_select_feature(e, buffer_id, feature); }
bool ed_cad_export(EditorState *e, int buffer_id, StrView format, StrView path) {
    return editor_cad_export(e, buffer_id, format, path);
}
void ed_cad_set_view(EditorState *e, int buffer_id, StrView view) { editor_cad_set_view(e, buffer_id, view); }
void ed_cad_orbit(EditorState *e, int buffer_id, float yaw_delta, float pitch_delta) {
    editor_cad_orbit(e, buffer_id, yaw_delta, pitch_delta);
}
void ed_cad_zoom(EditorState *e, int buffer_id, float factor) { editor_cad_zoom(e, buffer_id, factor); }
void ed_cad_pan(EditorState *e, int buffer_id, float dx, float dy) { editor_cad_pan(e, buffer_id, dx, dy); }
void ed_cad_frame_all(EditorState *e, int buffer_id) { editor_cad_frame_all(e, buffer_id); }
Str ed_cad_summary(EditorState *e, int buffer_id) {
    Str out = STR_INIT;
    editor_cad_summary(e, buffer_id, &out);
    return out;
}

// --- The viewer -----------------------------------------------------------------

bool ed_is_viewer_buffer(EditorState *e, int buffer_id) { return editor_cad_viewer_find(e, buffer_id) != NULL; }
void ed_handle_viewer_input(EditorState *e) { editor_cad_viewer_handle_input(e); }
Str ed_viewer_script_argument(EditorState *e, StrView args) {
    Str out = STR_INIT;
    editor_cad_viewer_script_argument(e, args, &out);
    return out;
}
int ed_new_viewer(EditorState *e) { return editor_cad_viewer_new(e); }
const ViewerSession *ed_get_viewer(EditorState *e, int buffer_id) { return editor_cad_viewer_find(e, buffer_id); }
ViewerSession *ed_get_viewer_mutable(EditorState *e, int buffer_id) { return editor_cad_viewer_find(e, buffer_id); }
void ed_resize_viewer_viewport(EditorState *e, int buffer_id, int w, int h) {
    editor_cad_viewer_resize_viewport(e, buffer_id, w, h);
}
void ed_viewer_orbit(EditorState *e, int buffer_id, float yaw_delta, float pitch_delta) {
    editor_cad_viewer_orbit(e, buffer_id, yaw_delta, pitch_delta);
}
void ed_viewer_zoom(EditorState *e, int buffer_id, float factor) { editor_cad_viewer_zoom(e, buffer_id, factor); }
void ed_viewer_pan(EditorState *e, int buffer_id, float dx, float dy) { editor_cad_viewer_pan(e, buffer_id, dx, dy); }
void ed_viewer_frame_all(EditorState *e, int buffer_id) { editor_cad_viewer_frame_all(e, buffer_id); }
void ed_viewer_set_time_range(EditorState *e, int buffer_id, double from, double to) {
    editor_cad_viewer_set_time_range(e, buffer_id, from, to);
}
void ed_viewer_set_time(EditorState *e, int buffer_id, double time) { editor_cad_viewer_set_time(e, buffer_id, time); }
void ed_viewer_play(EditorState *e, int buffer_id, bool playing) { editor_cad_viewer_play(e, buffer_id, playing); }
void ed_viewer_tick(EditorState *e, int buffer_id, double seconds) { editor_cad_viewer_tick(e, buffer_id, seconds); }
void ed_viewer_bind_script(EditorState *e, int buffer_id, StrView path) { editor_cad_viewer_bind_script(e, buffer_id, path); }
bool ed_viewer_run_script(EditorState *e, int buffer_id) { return editor_cad_viewer_run_script(e, buffer_id); }
int ed_viewer_script_saved(EditorState *e, StrView path) { return editor_cad_viewer_script_saved(e, path); }
void ed_viewer_clear(EditorState *e, int buffer_id) { editor_cad_viewer_clear(e, buffer_id); }
ViewScene *ed_viewer_scene(EditorState *e, int buffer_id) { return editor_cad_viewer_scene(e, buffer_id); }
void ed_viewer_scene_changed(EditorState *e, int buffer_id) { editor_cad_viewer_scene_changed(e, buffer_id); }
Str ed_viewer_summary(EditorState *e, int buffer_id) {
    Str out = STR_INIT;
    editor_cad_viewer_summary(e, buffer_id, &out);
    return out;
}
