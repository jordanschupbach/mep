// The in-pane 3D modeler (MODEL3D.md): the session store, scene edits with
// snapshot undo, camera and object keyframes, the .blend import and the
// Model3D keys. See editor_model3d.h.

#include "editor_model3d.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "editor_notify.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/vecmath.h"
#include "job.h"
#include "model3d_blend_import.h"

enum { MODEL3D_MAX_UNDO = 200 };
static const float kModel3DWheelZoomStepPerNotch = 1.25f;
static const float kModel3DPi = 3.14159265358979323846f;

// std::min/max/clamp exactly (NaN and tie behaviour included).
static float m3d_minf(float a, float b) { return b < a ? b : a; }
static float m3d_maxf(float a, float b) { return a < b ? b : a; }
static float m3d_clampf(float v, float lo, float hi) { return v < lo ? lo : hi < v ? hi : v; }

static StrView m3d_sv(const char *s) { return sv_from_cstr(s); }

static void m3d_status(EditorState *editor, const char *s) { str_set(&editor->status_message_, m3d_sv(s)); }

static void m3d_notify(EditorState *editor, StrView msg, EditorNotifyLevel level) {
    editor_notify_push(editor, msg, level, sv_make("", 0), NULL, 0, 0, 0, false);
}

// --- Geometry helpers -------------------------------------------------------------

// Rotates a local vertex by an object's Euler XYZ rotation (degrees, X then
// Y then Z) -- the convention model3d_doc's glTF export and the renderer
// use, so computed bounds agree with what is drawn.
static Model3DVec3 m3d_rotate_euler_xyz_deg(Model3DVec3 v, Model3DVec3 deg) {
    float rx = deg.x * kModel3DPi / 180.0f, ry = deg.y * kModel3DPi / 180.0f, rz = deg.z * kModel3DPi / 180.0f;
    float y1 = v.y * cosf(rx) - v.z * sinf(rx);
    float z1 = v.y * sinf(rx) + v.z * cosf(rx);
    float x2 = v.x * cosf(ry) + z1 * sinf(ry);
    float z2 = -v.x * sinf(ry) + z1 * cosf(ry);
    float x3 = x2 * cosf(rz) - y1 * sinf(rz);
    float y3 = x2 * sinf(rz) + y1 * cosf(rz);
    Model3DVec3 r = {x3, y3, z2};
    return r;
}

// Rotates a point by `deg` degrees around one world axis through the origin
// (the radial array's placement).
static Model3DVec3 m3d_rotate_around_axis_deg(Model3DVec3 v, char axis, float deg) {
    float r = deg * kModel3DPi / 180.0f;
    float c = cosf(r), s = sinf(r);
    Model3DVec3 out;
    if (axis == 'x') {
        out.x = v.x;
        out.y = v.y * c - v.z * s;
        out.z = v.y * s + v.z * c;
    } else if (axis == 'y') {
        out.x = v.x * c + v.z * s;
        out.y = v.y;
        out.z = -v.x * s + v.z * c;
    } else {
        out.x = v.x * c - v.y * s;
        out.y = v.x * s + v.y * c;
        out.z = v.z;
    }
    return out;
}

void editor_model3d_world_bounds(const Model3DScene *scene, Model3DVec3 *out_min, Model3DVec3 *out_max) {
    bool any = false;
    Model3DVec3 mn = {0, 0, 0}, mx = {0, 0, 0};
    for (size_t i = 0; i < scene->objects.len; i++) {
        const Model3DObject *obj = &scene->objects.items[i];
        if (obj->mesh_index < 0 || obj->mesh_index >= (int)scene->meshes.len) continue;
        const Model3DMesh *md = &scene->meshes.items[(size_t)obj->mesh_index];
        for (size_t v = 0; v + 2 < md->positions.len; v += 3) {
            Model3DVec3 p = {md->positions.items[v] * obj->scale.x, md->positions.items[v + 1] * obj->scale.y,
                             md->positions.items[v + 2] * obj->scale.z};
            p = m3d_rotate_euler_xyz_deg(p, obj->rotation_deg);
            p.x += obj->position.x;
            p.y += obj->position.y;
            p.z += obj->position.z;
            if (!any) {
                mn = mx = p;
                any = true;
            }
            mn.x = m3d_minf(mn.x, p.x);
            mn.y = m3d_minf(mn.y, p.y);
            mn.z = m3d_minf(mn.z, p.z);
            mx.x = m3d_maxf(mx.x, p.x);
            mx.y = m3d_maxf(mx.y, p.y);
            mx.z = m3d_maxf(mx.z, p.z);
        }
    }
    if (any) {
        *out_min = mn;
        *out_max = mx;
    } else {
        Model3DVec3 lo = {-1, -1, -1}, hi = {1, 1, 1};
        *out_min = lo;
        *out_max = hi;
    }
}

// "Fit the whole scene in view" camera target and distance.
static void m3d_fit_camera(const Model3DScene *scene, Model3DVec3 *out_target, float *out_distance) {
    Model3DVec3 mn, mx;
    editor_model3d_world_bounds(scene, &mn, &mx);
    out_target->x = (mn.x + mx.x) * 0.5f;
    out_target->y = (mn.y + mx.y) * 0.5f;
    out_target->z = (mn.z + mx.z) * 0.5f;
    float ex = mx.x - mn.x, ey = mx.y - mn.y, ez = mx.z - mn.z;
    float largest = ex;
    if (largest < ey) largest = ey;
    if (largest < ez) largest = ez;
    float extent = largest * 0.5f;
    *out_distance = m3d_clampf(extent * 2.5f + 2.0f, 2.0f, 500.0f);
}

// A fresh, never-repeated value every call (see scene_generation): process
// global, so a new session at an old buffer id can never collide.
static int m3d_next_scene_generation(void) {
    static int next = 1;
    return next++;
}

// --- Records ---------------------------------------------------------------------

void editor_model3d_light_params_init(Model3DLightParams *p) {
    memset(p, 0, sizeof *p);
    p->type = MODEL3D_LIGHT_DIRECTIONAL;
    p->color.a = 1.0f;
    p->intensity = 1.0f;
    p->range = 10.0f;
    p->visible = true;
}

void editor_model3d_object_keyframe_init(Model3DObjectKeyframe *kf) {
    memset(kf, 0, sizeof *kf);
    kf->scale.x = kf->scale.y = kf->scale.z = 1.0f;
}

static void m3d_ints_remove_value(Model3DInts *l, int value) {
    size_t w = 0;
    for (size_t r = 0; r < l->len; r++)
        if (l->items[r] != value) l->items[w++] = l->items[r];
    l->len = w;
}

static bool m3d_ints_contains(const Model3DInts *l, int value) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i] == value) return true;
    return false;
}

static void m3d_ints_set(Model3DInts *l, const int *v, size_t n) {
    Model3DInts tmp = ARRAY_INIT;  // `v` may alias `l`
    for (size_t i = 0; i < n; i++) array_push(&tmp, v[i]);
    array_free(l);
    *l = tmp;
}

static void m3d_ints_set_one(Model3DInts *l, int value) {
    l->len = 0;
    array_push(l, value);
}

static void m3d_scenes_clear(Model3DSceneStack *s) {
    for (size_t i = 0; i < s->len; i++) model3d_scene_free(&s->items[i]);
    s->len = 0;
}

static void m3d_scenes_push_copy(Model3DSceneStack *s, const Model3DScene *scene) {
    Model3DScene copy;
    model3d_scene_copy(&copy, scene);
    array_push(s, copy);
}

static void m3d_scenes_pop(Model3DSceneStack *s) { model3d_scene_free(&s->items[--s->len]); }

// --- Sessions ----------------------------------------------------------------------

Model3DSession *editor_model3d_find(const EditorState *editor, int buffer_id) {
    Model3DSession **slot = intmap_get(&editor->model3d_sessions_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

size_t editor_model3d_count(const EditorState *editor) { return intmap_len(&editor->model3d_sessions_); }

const Model3DSession *editor_model3d_at(const EditorState *editor, size_t index) {
    Model3DSession **slot = intmap_value_at(&editor->model3d_sessions_, index);
    return slot ? *slot : NULL;
}

static void m3d_free_session(Model3DSession *s) {
    model3d_scene_free(&s->scene);
    str_free(&s->blend_import_status);
    array_free(&s->camera_keyframes);
    for (size_t i = 0; i < s->object_keyframes.len; i++) array_free(&s->object_keyframes.items[i].keyframes);
    array_free(&s->object_keyframes);
    array_free(&s->selection);
    m3d_scenes_clear(&s->undo_stack);
    array_free(&s->undo_stack);
    m3d_scenes_clear(&s->redo_stack);
    array_free(&s->redo_stack);
    array_free(&s->vertex_selection);
    free(s);
}

// A fresh session with the C++ defaults (camera at yaw -45, pitch 30,
// distance 6, fov 45; grid and textures on; dirty), replacing any old one.
static Model3DSession *m3d_create(EditorState *editor, int buffer_id) {
    Model3DSession *s = (Model3DSession *)xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->buffer_id = buffer_id;
    model3d_scene_init(&s->scene);
    s->camera_yaw = -45.0f;
    s->camera_pitch = 30.0f;
    s->camera_distance = 6.0f;
    s->camera_fov = 45.0f;
    s->tool = EDITOR_MODEL3D_TOOL_SELECT;
    s->show_grid = true;
    s->show_textures = true;
    s->dirty = true;
    IntMap *map = &editor->model3d_sessions_;
    if (!map->core.value_size) intmap_init(map, sizeof(Model3DSession *));
    bool added;
    Model3DSession **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    if (!added) m3d_free_session(*slot);
    *slot = s;
    return s;
}

void editor_model3d_free_all(EditorState *editor) {
    IntMap *map = &editor->model3d_sessions_;
    if (!map->core.value_size) return;
    for (size_t i = 0; i < intmap_len(map); i++) m3d_free_session(*(Model3DSession **)intmap_value_at(map, i));
    intmap_free(map);
}

int editor_model3d_new_scene(EditorState *editor) {
    int buffer_id = editor_model3d_host_create_buffer(editor, sv_make("", 0));
    Model3DSession *s = m3d_create(editor, buffer_id);
    s->scene_generation = m3d_next_scene_generation();
    editor_model3d_host_show_buffer(editor, buffer_id);
    editor->mode_ = EDITOR_MODE_MODEL3_D;
    str_clear(&editor->status_message_);
    return buffer_id;
}

void editor_model3d_resize_viewport(EditorState *editor, int buffer_id, int w, int h) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    s->viewport_w = w;
    s->viewport_h = h;
}

// Deliberately leaves the current pane alone: the synchronous open shows
// the buffer itself, and a finished background import must not pull focus
// from whatever the user moved on to.
void editor_model3d_finish_open(EditorState *editor, int buffer_id, Model3DScene *scene) {
    Model3DScene taken = *scene;
    model3d_scene_init(scene);
    Model3DSession *s = m3d_create(editor, buffer_id);
    model3d_scene_free(&s->scene);
    s->scene = taken;
    s->scene_generation = m3d_next_scene_generation();
    m3d_fit_camera(&s->scene, &s->camera_target, &s->camera_distance);
}

// --- The Blender job ------------------------------------------------------------------

typedef struct Model3DBlendJob {
    EditorState *editor;
    int buffer_id;
    Str path, script_path, glb_path;
    Str child_output;
} Model3DBlendJob;

static void m3d_blend_job_line(void *ctx, StrView line) {
    Model3DBlendJob *job = (Model3DBlendJob *)ctx;
    str_append(&job->child_output, line);
    str_push(&job->child_output, '\n');
}

static void m3d_blend_job_exit(void *ctx, int code) {
    Model3DBlendJob *job = (Model3DBlendJob *)ctx;
    editor_model3d_finish_blend_import(job->editor, job->buffer_id, str_view(&job->path), str_view(&job->script_path),
                                       str_view(&job->glb_path), code, str_view(&job->child_output));
}

static void m3d_blend_job_free(void *ctx) {
    Model3DBlendJob *job = (Model3DBlendJob *)ctx;
    str_free(&job->path);
    str_free(&job->script_path);
    str_free(&job->glb_path);
    str_free(&job->child_output);
    free(job);
}

static void m3d_open_error(EditorState *editor, StrView path, StrView error) {
    Str *st = &editor->status_message_;
    str_set(st, m3d_sv("E-\""));
    str_append(st, path);
    str_append_cstr(st, "\": ");
    str_append(st, error);
}

void editor_model3d_open(EditorState *editor, StrView path) {
    int buffer_id = editor_model3d_host_find_buffer(editor, path);
    bool blend = model3d_is_blend_path(path);
    if (blend && model3d_blend_importer() != MODEL3D_BLEND_BLENDER) {
        // The in-house .blend reader: synchronous like the other formats.
        // Only the 'auto' importer falls through to the Blender CLI below
        // when it fails; 'blender' skips it entirely.
        Model3DScene scene;
        model3d_scene_init(&scene);
        Str error = STR_INIT;
        StrList warnings = {NULL, 0, 0};
        if (model3d_load_blend(path, &scene, &error, &warnings)) {
            if (buffer_id < 0) buffer_id = editor_model3d_host_create_buffer(editor, path);
            editor_model3d_finish_open(editor, buffer_id, &scene);
            model3d_scene_free(&scene);
            editor_model3d_host_show_buffer(editor, buffer_id);
            str_clear(&editor->status_message_);
            if (warnings.len > 0) {
                Str msg = STR_INIT;
                str_push(&msg, '"');
                str_append(&msg, path);
                str_append_cstr(&msg, "\": ");
                str_append(&msg, str_view(&warnings.items[0]));
                if (warnings.len > 1) str_appendf(&msg, " (+%zu more)", warnings.len - 1);
                m3d_notify(editor, str_view(&msg), EDITOR_NOTIFY_WARN);
                str_free(&msg);
            }
            strlist_free(&warnings);
            str_free(&error);
            return;
        }
        strlist_free(&warnings);
        model3d_scene_free(&scene);
        if (model3d_blend_importer() == MODEL3D_BLEND_BUILTIN || !model3d_blender_available()) {
            m3d_open_error(editor, path, str_view(&error));
            str_free(&error);
            return;
        }
        str_free(&error);
        // 'auto' with Blender on PATH: retry through the CLI below.
    }
    if (blend) {
        StrList argv = {NULL, 0, 0};
        Str script_path = STR_INIT, glb_path = STR_INIT, prepare_error = STR_INIT;
        if (!model3d_prepare_blend_job(path, &argv, &script_path, &glb_path, &prepare_error)) {
            // A conversion that never starts creates no buffer (only a
            // buffer already on the path is reused).
            m3d_open_error(editor, path, str_view(&prepare_error));
            strlist_free(&argv);
            str_free(&script_path);
            str_free(&glb_path);
            str_free(&prepare_error);
            return;
        }
        str_free(&prepare_error);
        if (buffer_id < 0) buffer_id = editor_model3d_host_create_buffer(editor, path);
        // A placeholder session, so the pane has somewhere to show
        // "Converting..." straight away rather than waiting for Blender.
        Model3DSession *placeholder = m3d_create(editor, buffer_id);
        placeholder->blend_import_pending = true;
        str_set(&placeholder->blend_import_status, m3d_sv("Converting \""));
        str_append(&placeholder->blend_import_status, path);
        str_append_cstr(&placeholder->blend_import_status, "\" via Blender...");
        editor_model3d_host_show_buffer(editor, buffer_id);
        str_clear(&editor->status_message_);

        Model3DBlendJob *job = (Model3DBlendJob *)xmalloc(sizeof *job);
        memset(job, 0, sizeof *job);
        job->editor = editor;
        job->buffer_id = buffer_id;
        str_set(&job->path, path);
        job->script_path = script_path;
        job->glb_path = glb_path;
        const char **args = (const char **)xmalloc((argv.len ? argv.len : 1) * sizeof *args);
        for (size_t i = 0; i < argv.len; i++) args[i] = str_cstr(&argv.items[i]);
        JobCallbacks cb;
        memset(&cb, 0, sizeof cb);
        cb.on_stdout = m3d_blend_job_line;
        cb.on_stderr = m3d_blend_job_line;
        cb.on_exit = m3d_blend_job_exit;
        cb.ctx = job;
        cb.ctx_free = m3d_blend_job_free;
        int id = job_manager_spawn(args, argv.len, "", &cb, false, NULL, 0, false);
        free(args);
        strlist_free(&argv);
        // job_manager_spawn never returns 0 (a failed spawn reports
        // on_exit(-1) on the next poll); kept for parity with the old
        // synchronous-failure path.
        if (id == 0)
            editor_model3d_finish_blend_import(editor, buffer_id, path, str_view(&job->script_path), str_view(&job->glb_path), -1,
                                               sv_make("", 0));
        return;
    }

    Model3DScene scene;
    model3d_scene_init(&scene);
    Str error = STR_INIT;
    if (!model3d_load_file(path, &scene, &error)) {
        m3d_open_error(editor, path, str_view(&error));
        str_free(&error);
        model3d_scene_free(&scene);
        return;
    }
    str_free(&error);
    str_set(&scene.source_path, path);
    if (buffer_id < 0) buffer_id = editor_model3d_host_create_buffer(editor, path);
    editor_model3d_finish_open(editor, buffer_id, &scene);
    model3d_scene_free(&scene);
    editor_model3d_host_show_buffer(editor, buffer_id);
    str_clear(&editor->status_message_);
}

void editor_model3d_finish_blend_import(EditorState *editor, int buffer_id, StrView original_path, StrView script_path,
                                        StrView glb_path, int exit_code, StrView child_output) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s || !s->blend_import_pending) return;  // closed/replaced meanwhile

    // Notify rather than the status line either way: this runs from a job's
    // completion, possibly long after the user moved on.
    Str error = STR_INIT;
    Str msg = STR_INIT;
    str_push(&msg, '"');
    str_append(&msg, original_path);
    str_append_cstr(&msg, "\": ");
    if (!model3d_finish_blend_job(script_path, glb_path, exit_code, child_output, &error)) {
        s->blend_import_pending = false;
        str_append(&msg, str_view(&error));
        m3d_notify(editor, str_view(&msg), EDITOR_NOTIFY_ERROR);
        str_free(&msg);
        str_free(&error);
        return;
    }

    Model3DScene scene;
    model3d_scene_init(&scene);
    Str glb = str_from(glb_path);
    bool ok = model3d_load_file(glb_path, &scene, &error);
    remove(str_cstr(&glb));
    str_free(&glb);
    if (!ok) {
        s->blend_import_pending = false;
        str_append(&msg, str_view(&error));
        m3d_notify(editor, str_view(&msg), EDITOR_NOTIFY_ERROR);
        str_free(&msg);
        str_free(&error);
        model3d_scene_free(&scene);
        return;
    }
    str_free(&error);
    str_free(&msg);
    // The original .blend path (not the throwaway .glb) is the source.
    str_set(&scene.source_path, original_path);
    editor_model3d_finish_open(editor, buffer_id, &scene);
    model3d_scene_free(&scene);
    Str done = STR_INIT;
    str_push(&done, '"');
    str_append(&done, original_path);
    str_append_cstr(&done, "\" converted and imported");
    m3d_notify(editor, str_view(&done), EDITOR_NOTIFY_INFO);
    str_free(&done);
}

bool editor_model3d_save(EditorState *editor, Model3DSession *sess, StrView path) {
#if defined(__EMSCRIPTEN__)
    (void)sess;
    (void)path;
    m3d_status(editor, "E-3D modeler save isn't supported in the browser build yet (see MODEL3D.md)");
    return false;
#else
    Str error = STR_INIT;
    Str *st = &editor->status_message_;
    if (!model3d_save_gltf(&sess->scene, path, &error)) {
        str_set(st, m3d_sv("E212: Can't write \""));
        str_append(st, path);
        str_append_cstr(st, "\": ");
        str_append(st, str_view(&error));
        str_free(&error);
        return false;
    }
    str_free(&error);
    sess->modified = false;
    str_set(st, m3d_sv("\""));
    str_append(st, path);
    str_append_cstr(st, "\" written");
    return true;
#endif
}

// --- Undo ---------------------------------------------------------------------------

void editor_model3d_push_undo(EditorState *editor, int buffer_id) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    m3d_scenes_push_copy(&s->undo_stack, &s->scene);
    if (s->undo_stack.len > MODEL3D_MAX_UNDO) {
        model3d_scene_free(&s->undo_stack.items[0]);
        array_remove(&s->undo_stack, 0);
    }
    m3d_scenes_clear(&s->redo_stack);
}

// Swaps the scene with the top of `from`, pushing the current one on `to`.
static void m3d_step_history(Model3DSession *s, Model3DSceneStack *from, Model3DSceneStack *to) {
    m3d_scenes_push_copy(to, &s->scene);
    model3d_scene_free(&s->scene);
    model3d_scene_copy(&s->scene, &from->items[from->len - 1]);
    s->scene_generation = m3d_next_scene_generation();
    m3d_scenes_pop(from);
    s->selection.len = 0;
    s->modified = true;
    s->dirty = true;
}

void editor_model3d_undo(EditorState *editor, int buffer_id) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    if (s->undo_stack.len == 0) {
        m3d_status(editor, "Already at oldest change");
        return;
    }
    m3d_step_history(s, &s->undo_stack, &s->redo_stack);
}

void editor_model3d_redo(EditorState *editor, int buffer_id) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    if (s->redo_stack.len == 0) {
        m3d_status(editor, "Already at newest change");
        return;
    }
    m3d_step_history(s, &s->redo_stack, &s->undo_stack);
}

static void m3d_touched(Model3DSession *s) {
    s->modified = true;
    s->dirty = true;
}

// --- Adding objects ----------------------------------------------------------------

// The shared tail of the three quick-adds: a failed add drops its undo
// entry; a good one is offset along X (so a run of adds doesn't stack at
// the origin) and selected.
static int m3d_finish_add(Model3DSession *s, int id) {
    if (id < 0) {
        m3d_scenes_pop(&s->undo_stack);  // no-op edit -- no spurious undo entry
        return -1;
    }
    Model3DObject *obj = model3d_scene_find_object(&s->scene, id);
    if (obj) obj->position.x = (float)(s->scene.objects.len - 1) * 1.5f;
    m3d_ints_set_one(&s->selection, id);
    m3d_touched(s);
    return id;
}

int editor_model3d_add_primitive(EditorState *editor, int buffer_id, Model3DPrimitiveKind kind) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return -1;
    editor_model3d_push_undo(editor, buffer_id);
    return m3d_finish_add(s, model3d_add_primitive(&s->scene, kind));
}

int editor_model3d_add_lathe(EditorState *editor, int buffer_id, const Model3DVec2 *profile, size_t n, int segments, bool cap_top,
                             bool cap_bottom) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return -1;
    editor_model3d_push_undo(editor, buffer_id);
    return m3d_finish_add(s, model3d_add_lathe(&s->scene, profile, n, segments, cap_top, cap_bottom));
}

int editor_model3d_add_custom_mesh(EditorState *editor, int buffer_id, const Model3DVec3 *positions, size_t npositions,
                                   const unsigned int *indices, size_t nindices, StrView name, const float *texcoords,
                                   size_t ntexcoords) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return -1;
    editor_model3d_push_undo(editor, buffer_id);
    return m3d_finish_add(
        s, model3d_add_custom_mesh(&s->scene, positions, npositions, indices, nindices, name, texcoords, ntexcoords));
}

// --- Object edits --------------------------------------------------------------------

bool editor_model3d_delete_object(EditorState *editor, int buffer_id, int object_id, bool cascade) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return false;
    if (!model3d_scene_find_object(&s->scene, object_id)) return false;
    editor_model3d_push_undo(editor, buffer_id);
    if (cascade) {
        // The object and every descendant, collected before removal starts.
        Model3DInts to_remove = ARRAY_INIT;
        model3d_scene_descendants(&s->scene, object_id, &to_remove);
        array_push(&to_remove, object_id);
        for (size_t i = 0; i < to_remove.len; i++) {
            model3d_scene_remove_object(&s->scene, to_remove.items[i]);
            m3d_ints_remove_value(&s->selection, to_remove.items[i]);
        }
        array_free(&to_remove);
    } else {
        // Un-parent the direct children (they keep their own transforms:
        // a parent is never composed into a child's).
        for (size_t i = 0; i < s->scene.objects.len; i++)
            if (s->scene.objects.items[i].parent == object_id) s->scene.objects.items[i].parent = -1;
        model3d_scene_remove_object(&s->scene, object_id);
        m3d_ints_remove_value(&s->selection, object_id);
    }
    m3d_touched(s);
    return true;
}

typedef struct Model3DIdPair {
    int from, to;
} Model3DIdPair;
typedef ARRAY(Model3DIdPair) Model3DIdPairs;

int editor_model3d_duplicate_object(EditorState *editor, int buffer_id, int object_id, bool cascade) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return -1;
    const Model3DObject *src = model3d_scene_find_object(&s->scene, object_id);
    if (!src) return -1;
    editor_model3d_push_undo(editor, buffer_id);
    Model3DObject copy;
    model3d_object_copy(&copy, src);
    str_append_cstr(&copy.name, " copy");
    int new_id = model3d_scene_add_object(&s->scene, &copy);
    model3d_object_free(&copy);
    if (cascade) {
        // Every descendant too, re-parented to mirror the original
        // hierarchy under the copy. Descendants come breadth-first, so a
        // descendant's parent has its copy by the time it is reached.
        Model3DIdPairs old_to_new = ARRAY_INIT;
        Model3DIdPair first = {object_id, new_id};
        array_push(&old_to_new, first);
        Model3DInts descendants = ARRAY_INIT;
        model3d_scene_descendants(&s->scene, object_id, &descendants);
        for (size_t i = 0; i < descendants.len; i++) {
            int desc_id = descendants.items[i];
            const Model3DObject *desc_src = model3d_scene_find_object(&s->scene, desc_id);
            if (!desc_src) continue;
            Model3DObject desc_copy;
            model3d_object_copy(&desc_copy, desc_src);
            int parent = -1;
            for (size_t k = 0; k < old_to_new.len; k++)
                if (old_to_new.items[k].from == desc_copy.parent) {
                    parent = old_to_new.items[k].to;
                    break;
                }
            desc_copy.parent = parent;
            int copy_id = model3d_scene_add_object(&s->scene, &desc_copy);
            model3d_object_free(&desc_copy);
            bool replaced = false;
            for (size_t k = 0; k < old_to_new.len; k++)
                if (old_to_new.items[k].from == desc_id) {
                    old_to_new.items[k].to = copy_id;
                    replaced = true;
                    break;
                }
            if (!replaced) {
                Model3DIdPair pair = {desc_id, copy_id};
                array_push(&old_to_new, pair);
            }
        }
        array_free(&descendants);
        array_free(&old_to_new);
    }
    m3d_ints_set_one(&s->selection, new_id);
    m3d_touched(s);
    return new_id;
}

bool editor_model3d_set_transform(EditorState *editor, int buffer_id, int object_id, bool has_position, Model3DVec3 position,
                                  bool has_rotation, Model3DVec3 rotation_deg, bool has_scale, Model3DVec3 scale) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return false;
    if (!model3d_scene_find_object(&s->scene, object_id)) return false;
    editor_model3d_push_undo(editor, buffer_id);
    Model3DObject *obj = model3d_scene_find_object(&s->scene, object_id);
    if (has_position) obj->position = position;
    if (has_rotation) obj->rotation_deg = rotation_deg;
    if (has_scale) obj->scale = scale;
    m3d_touched(s);
    return true;
}

bool editor_model3d_set_material(EditorState *editor, int buffer_id, int object_id, Model3DColor color, bool has_roughness,
                                 float roughness, bool has_metallic, float metallic) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return false;
    if (!model3d_scene_find_object(&s->scene, object_id)) return false;
    editor_model3d_push_undo(editor, buffer_id);
    Model3DObject *obj = model3d_scene_find_object(&s->scene, object_id);
    obj->color = color;
    if (has_roughness) obj->roughness = m3d_clampf(roughness, 0.0f, 1.0f);
    if (has_metallic) obj->metallic = m3d_clampf(metallic, 0.0f, 1.0f);
    m3d_touched(s);
    return true;
}

int editor_model3d_add_light(EditorState *editor, int buffer_id, Model3DLightType type) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return -1;
    editor_model3d_push_undo(editor, buffer_id);
    Model3DLight light;
    model3d_light_init(&light);
    light.type = type;
    str_set(&light.name, m3d_sv(type == MODEL3D_LIGHT_POINT ? "Point Light" : "Directional Light"));
    int id = model3d_scene_add_light(&s->scene, &light);
    model3d_light_free(&light);
    m3d_touched(s);
    return id;
}

bool editor_model3d_set_light(EditorState *editor, int buffer_id, int light_id, const Model3DLightParams *params) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return false;
    if (!model3d_scene_find_light(&s->scene, light_id)) return false;
    editor_model3d_push_undo(editor, buffer_id);
    Model3DLight *light = model3d_scene_find_light(&s->scene, light_id);
    if (params->has_type) light->type = params->type;
    if (params->has_position) light->position = params->position;
    if (params->has_direction) light->direction = params->direction;
    if (params->has_color) light->color = params->color;
    if (params->has_intensity) light->intensity = m3d_maxf(0.0f, params->intensity);
    if (params->has_range) light->range = m3d_maxf(0.0f, params->range);
    if (params->has_visible) light->visible = params->visible;
    m3d_touched(s);
    return true;
}

bool editor_model3d_delete_light(EditorState *editor, int buffer_id, int light_id) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return false;
    if (!model3d_scene_find_light(&s->scene, light_id)) return false;
    editor_model3d_push_undo(editor, buffer_id);
    model3d_scene_remove_light(&s->scene, light_id);
    m3d_touched(s);
    return true;
}

static int *m3d_texture_slot(Model3DObject *obj, int kind) {
    switch (kind) {
        case 1: return &obj->normal_map_index;
        case 2: return &obj->roughness_map_index;
        case 3: return &obj->metallic_map_index;
        default: return &obj->texture_index;
    }
}

bool editor_model3d_set_texture(EditorState *editor, int buffer_id, int object_id, StrView path, int kind) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return false;
    if (!model3d_scene_find_object(&s->scene, object_id)) return false;
    if (path.len == 0) {
        editor_model3d_push_undo(editor, buffer_id);
        *m3d_texture_slot(model3d_scene_find_object(&s->scene, object_id), kind) = -1;
        m3d_touched(s);
        return true;
    }
    // Undo first, so one undo reverts both the appended texture and the
    // slot change rather than leaving an orphaned texture behind.
    editor_model3d_push_undo(editor, buffer_id);
    Str error = STR_INIT;
    int texture_index = model3d_load_texture(&s->scene, path, &error);
    str_free(&error);
    if (texture_index < 0) {
        if (s->undo_stack.len) m3d_scenes_pop(&s->undo_stack);  // load failed -- drop the push
        return false;
    }
    *m3d_texture_slot(model3d_scene_find_object(&s->scene, object_id), kind) = texture_index;
    m3d_touched(s);
    return true;
}

bool editor_model3d_rename_object(EditorState *editor, int buffer_id, int object_id, StrView name) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return false;
    if (!model3d_scene_find_object(&s->scene, object_id)) return false;
    editor_model3d_push_undo(editor, buffer_id);
    str_set(&model3d_scene_find_object(&s->scene, object_id)->name, name);
    s->modified = true;
    return true;
}

bool editor_model3d_set_visible(EditorState *editor, int buffer_id, int object_id, bool visible) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return false;
    if (!model3d_scene_find_object(&s->scene, object_id)) return false;
    editor_model3d_push_undo(editor, buffer_id);
    model3d_scene_find_object(&s->scene, object_id)->visible = visible;
    m3d_touched(s);
    return true;
}

void editor_model3d_set_selection(EditorState *editor, int buffer_id, const int *ids, size_t n) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    Model3DInts sel = ARRAY_INIT;  // `ids` may be the selection itself
    for (size_t i = 0; i < n; i++)
        if (model3d_scene_find_object(&s->scene, ids[i])) array_push(&sel, ids[i]);
    array_free(&s->selection);
    s->selection = sel;
}

void editor_model3d_set_camera(EditorState *editor, int buffer_id, const Model3DCameraParams *params) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    if (params->has_target) s->camera_target = params->target;
    if (params->has_yaw) s->camera_yaw = params->yaw;
    if (params->has_pitch) s->camera_pitch = m3d_clampf(params->pitch, -89.0f, 89.0f);
    if (params->has_distance) s->camera_distance = m3d_clampf(params->distance, 0.1f, 1000.0f);
    if (params->has_fov) s->camera_fov = m3d_clampf(params->fov, 1.0f, 170.0f);
}

void editor_model3d_set_view(EditorState *editor, int buffer_id, bool has_show_grid, bool show_grid, bool has_wireframe,
                             bool wireframe, bool has_snap, bool snap, bool has_show_textures, bool show_textures,
                             bool has_unlit, bool unlit) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    if (has_show_grid) s->show_grid = show_grid;
    if (has_wireframe) s->wireframe = wireframe;
    if (has_snap) s->snap_enabled = snap;
    if (has_show_textures) s->show_textures = show_textures;
    if (has_unlit) s->unlit = unlit;
}

void editor_model3d_frame_all(EditorState *editor, int buffer_id) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    m3d_fit_camera(&s->scene, &s->camera_target, &s->camera_distance);
}

int editor_model3d_set_transforms_batch(EditorState *editor, int buffer_id, const Model3DTransformUpdate *updates, size_t n) {
    int count = 0;
    for (size_t i = 0; i < n; i++) {
        const Model3DTransformUpdate *u = &updates[i];
        if (editor_model3d_set_transform(editor, buffer_id, u->object_id, u->has_position, u->position, u->has_rotation,
                                         u->rotation_deg, u->has_scale, u->scale))
            count++;
    }
    return count;
}

int editor_model3d_set_materials_batch(EditorState *editor, int buffer_id, const Model3DMaterialUpdate *updates, size_t n) {
    int count = 0;
    for (size_t i = 0; i < n; i++)
        if (editor_model3d_set_material(editor, buffer_id, updates[i].object_id, updates[i].color, false, 0.0f, false, 0.0f))
            count++;
    return count;
}

int editor_model3d_delete_objects_batch(EditorState *editor, int buffer_id, const int *ids, size_t n, bool cascade) {
    int count = 0;
    for (size_t i = 0; i < n; i++)
        if (editor_model3d_delete_object(editor, buffer_id, ids[i], cascade)) count++;
    return count;
}

static char m3d_axis(char axis) {
    char a = (char)((axis >= 'A' && axis <= 'Z') ? axis - 'A' + 'a' : axis);
    return (a == 'x' || a == 'y' || a == 'z') ? a : 0;
}

int editor_model3d_duplicate_mirrored(EditorState *editor, int buffer_id, int object_id, char axis) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return -1;
    const Model3DObject *src = model3d_scene_find_object(&s->scene, object_id);
    if (!src) return -1;
    char a = m3d_axis(axis);
    if (!a) return -1;
    editor_model3d_push_undo(editor, buffer_id);
    Model3DObject copy;
    model3d_object_copy(&copy, model3d_scene_find_object(&s->scene, object_id));
    str_append_cstr(&copy.name, " mirror");
    // Mirror the position across the plane through the origin and negate
    // the other two Euler components (exact for a single-axis rotation).
    if (a == 'x') {
        copy.position.x = -copy.position.x;
        copy.rotation_deg.y = -copy.rotation_deg.y;
        copy.rotation_deg.z = -copy.rotation_deg.z;
    } else if (a == 'y') {
        copy.position.y = -copy.position.y;
        copy.rotation_deg.x = -copy.rotation_deg.x;
        copy.rotation_deg.z = -copy.rotation_deg.z;
    } else {
        copy.position.z = -copy.position.z;
        copy.rotation_deg.x = -copy.rotation_deg.x;
        copy.rotation_deg.y = -copy.rotation_deg.y;
    }
    int id = model3d_scene_add_object(&s->scene, &copy);
    model3d_object_free(&copy);
    m3d_ints_set_one(&s->selection, id);
    m3d_touched(s);
    return id;
}

void editor_model3d_radial_array(EditorState *editor, int buffer_id, int object_id, int count, char axis, Model3DInts *out) {
    if (count < 1) return;
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    const Model3DObject *src_ptr = model3d_scene_find_object(&s->scene, object_id);
    if (!src_ptr) return;
    char a = m3d_axis(axis);
    if (!a) return;
    Model3DObject src;  // copied -- adding objects can move the array
    model3d_object_copy(&src, src_ptr);
    editor_model3d_push_undo(editor, buffer_id);
    Model3DInts result = ARRAY_INIT;
    for (int i = 1; i < count; i++) {
        float angle_deg = 360.0f * (float)i / (float)count;
        Model3DObject copy;
        model3d_object_copy(&copy, &src);
        str_appendf(&copy.name, " %d", i + 1);
        copy.position = m3d_rotate_around_axis_deg(src.position, a, angle_deg);
        if (a == 'x') copy.rotation_deg.x += angle_deg;
        else if (a == 'y') copy.rotation_deg.y += angle_deg;
        else copy.rotation_deg.z += angle_deg;
        array_push(&result, model3d_scene_add_object(&s->scene, &copy));
        model3d_object_free(&copy);
    }
    model3d_object_free(&src);
    m3d_ints_set(&s->selection, result.items, result.len);
    m3d_touched(s);
    for (size_t i = 0; i < result.len; i++) array_push(out, result.items[i]);
    array_free(&result);
}

int editor_model3d_group_objects(EditorState *editor, int buffer_id, const int *ids, size_t n) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return -1;
    Model3DInts valid = ARRAY_INIT;
    Model3DVec3 centroid = {0, 0, 0};
    for (size_t i = 0; i < n; i++) {
        const Model3DObject *o = model3d_scene_find_object(&s->scene, ids[i]);
        if (!o) continue;
        array_push(&valid, ids[i]);
        centroid.x += o->position.x;
        centroid.y += o->position.y;
        centroid.z += o->position.z;
    }
    if (valid.len == 0) {
        array_free(&valid);
        return -1;
    }
    centroid.x /= (float)valid.len;
    centroid.y /= (float)valid.len;
    centroid.z /= (float)valid.len;
    editor_model3d_push_undo(editor, buffer_id);
    Model3DObject group;
    model3d_object_init(&group);
    str_set(&group.name, m3d_sv("Group"));
    group.mesh_index = -1;
    group.kind = MODEL3D_PRIM_NONE;
    group.position = centroid;
    int group_id = model3d_scene_add_object(&s->scene, &group);
    model3d_object_free(&group);
    for (size_t i = 0; i < valid.len; i++) {
        Model3DObject *o = model3d_scene_find_object(&s->scene, valid.items[i]);
        if (o) o->parent = group_id;
    }
    array_free(&valid);
    m3d_ints_set_one(&s->selection, group_id);
    m3d_touched(s);
    return group_id;
}

bool editor_model3d_set_parent(EditorState *editor, int buffer_id, int object_id, int parent_id) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return false;
    if (!model3d_scene_find_object(&s->scene, object_id)) return false;
    if (parent_id == object_id) return false;
    if (parent_id != -1) {
        if (!model3d_scene_find_object(&s->scene, parent_id)) return false;
        Model3DInts descendants = ARRAY_INIT;
        model3d_scene_descendants(&s->scene, object_id, &descendants);
        bool cycle = m3d_ints_contains(&descendants, parent_id);
        array_free(&descendants);
        if (cycle) return false;  // would create a cycle
    }
    editor_model3d_push_undo(editor, buffer_id);
    model3d_scene_find_object(&s->scene, object_id)->parent = parent_id;
    m3d_touched(s);
    return true;
}

// --- Mesh edits ------------------------------------------------------------------------

// The session and the object's mesh index, or NULL when either is missing
// or the object has no mesh.
static Model3DSession *m3d_mesh_target(EditorState *editor, int buffer_id, int object_id, int *mesh_index) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return NULL;
    const Model3DObject *obj = model3d_scene_find_object(&s->scene, object_id);
    if (!obj || obj->mesh_index < 0) return NULL;
    *mesh_index = obj->mesh_index;
    return s;
}

static int m3d_vertex_count(const Model3DSession *s, int mesh_index) {
    return (int)(s->scene.meshes.items[(size_t)mesh_index].positions.len / 3);
}

// Undo, then a mesh of the object's own; the mesh to edit.
static Model3DMesh *m3d_begin_mesh_edit(EditorState *editor, Model3DSession *s, int buffer_id, int object_id) {
    editor_model3d_push_undo(editor, buffer_id);
    int mesh_index = model3d_scene_ensure_unique_mesh(&s->scene, object_id);
    return &s->scene.meshes.items[(size_t)mesh_index];
}

static void m3d_end_mesh_edit(Model3DSession *s) {
    s->scene_generation = m3d_next_scene_generation();
    m3d_touched(s);
}

bool editor_model3d_set_vertex_position(EditorState *editor, int buffer_id, int object_id, int vertex_index,
                                        Model3DVec3 local_position) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return false;
    if (vertex_index < 0 || vertex_index >= m3d_vertex_count(s, mi)) return false;
    Model3DMesh *md = m3d_begin_mesh_edit(editor, s, buffer_id, object_id);
    md->positions.items[(size_t)vertex_index * 3 + 0] = local_position.x;
    md->positions.items[(size_t)vertex_index * 3 + 1] = local_position.y;
    md->positions.items[(size_t)vertex_index * 3 + 2] = local_position.z;
    m3d_end_mesh_edit(s);
    return true;
}

bool editor_model3d_delete_vertices(EditorState *editor, int buffer_id, int object_id, const int *v, size_t n) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return false;
    model3d_mesh_remove_vertices(m3d_begin_mesh_edit(editor, s, buffer_id, object_id), v, n);
    m3d_end_mesh_edit(s);
    return true;
}

bool editor_model3d_merge_vertices(EditorState *editor, int buffer_id, int object_id, const int *v, size_t n) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return false;
    model3d_mesh_merge_vertices(m3d_begin_mesh_edit(editor, s, buffer_id, object_id), v, n);
    m3d_end_mesh_edit(s);
    return true;
}

bool editor_model3d_recalculate_normals(EditorState *editor, int buffer_id, int object_id) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return false;
    model3d_mesh_recalculate_normals(m3d_begin_mesh_edit(editor, s, buffer_id, object_id));
    m3d_end_mesh_edit(s);
    return true;
}

void editor_model3d_subdivide_faces(EditorState *editor, int buffer_id, int object_id, const int *v, size_t n, Model3DInts *out) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return;
    model3d_mesh_subdivide_faces(m3d_begin_mesh_edit(editor, s, buffer_id, object_id), v, n, out);
    m3d_end_mesh_edit(s);
}

void editor_model3d_extrude_faces(EditorState *editor, int buffer_id, int object_id, const int *v, size_t n, float distance,
                                  Model3DInts *out) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return;
    model3d_mesh_extrude_faces(m3d_begin_mesh_edit(editor, s, buffer_id, object_id), v, n, distance, out);
    m3d_end_mesh_edit(s);
}

bool editor_model3d_dissolve_vertex(EditorState *editor, int buffer_id, int object_id, int vertex_index) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return false;
    // Range-checked against the current (possibly shared) mesh before
    // anything clones it or pushes undo.
    if (vertex_index < 0 || vertex_index >= m3d_vertex_count(s, mi)) return false;
    bool ok = model3d_mesh_dissolve_vertex(m3d_begin_mesh_edit(editor, s, buffer_id, object_id), vertex_index);
    m3d_end_mesh_edit(s);
    return ok;
}

void editor_model3d_inset_faces(EditorState *editor, int buffer_id, int object_id, const int *v, size_t n, float amount,
                                Model3DInts *out) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return;
    model3d_mesh_inset_faces(m3d_begin_mesh_edit(editor, s, buffer_id, object_id), v, n, amount, out);
    m3d_end_mesh_edit(s);
}

int editor_model3d_add_vertex(EditorState *editor, int buffer_id, int object_id, Model3DVec3 local_position) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return -1;
    int index = model3d_mesh_add_vertex(m3d_begin_mesh_edit(editor, s, buffer_id, object_id), local_position.x, local_position.y,
                                        local_position.z);
    m3d_end_mesh_edit(s);
    return index;
}

bool editor_model3d_make_face(EditorState *editor, int buffer_id, int object_id, const int *v, size_t n) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return false;
    bool ok = model3d_mesh_make_face(m3d_begin_mesh_edit(editor, s, buffer_id, object_id), v, n);
    m3d_end_mesh_edit(s);
    return ok;
}

int editor_model3d_merge_by_distance(EditorState *editor, int buffer_id, int object_id, float threshold) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return 0;
    int removed = model3d_mesh_merge_by_distance(m3d_begin_mesh_edit(editor, s, buffer_id, object_id), threshold);
    m3d_end_mesh_edit(s);
    return removed;
}

bool editor_model3d_flip_normals(EditorState *editor, int buffer_id, int object_id) {
    int mi;
    Model3DSession *s = m3d_mesh_target(editor, buffer_id, object_id, &mi);
    if (!s) return false;
    model3d_mesh_flip_normals(m3d_begin_mesh_edit(editor, s, buffer_id, object_id));
    m3d_end_mesh_edit(s);
    return true;
}

void editor_model3d_bump_scene_generation(EditorState *editor, int buffer_id) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (s) s->scene_generation = m3d_next_scene_generation();
}

// --- Animation --------------------------------------------------------------------------

// std::lower_bound by time: the first keyframe whose time is not < `time`.
static size_t m3d_camera_lower_bound(const Model3DCameraKeyframes *kfs, float time) {
    size_t lo = 0, n = kfs->len;
    while (n > 0) {
        size_t half = n / 2;
        if (kfs->items[lo + half].time < time) {
            lo += half + 1;
            n -= half + 1;
        } else {
            n = half;
        }
    }
    return lo;
}

static size_t m3d_object_lower_bound(const Model3DObjectKeyframes *kfs, float time) {
    size_t lo = 0, n = kfs->len;
    while (n > 0) {
        size_t half = n / 2;
        if (kfs->items[lo + half].time < time) {
            lo += half + 1;
            n -= half + 1;
        } else {
            n = half;
        }
    }
    return lo;
}

void editor_model3d_anim_add_camera_keyframe(EditorState *editor, int buffer_id, const Model3DCameraKeyframe *kf) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    Model3DCameraKeyframe k = *kf;
    size_t pos = m3d_camera_lower_bound(&s->camera_keyframes, k.time);
    if (pos != s->camera_keyframes.len && s->camera_keyframes.items[pos].time == k.time) s->camera_keyframes.items[pos] = k;
    else array_insert(&s->camera_keyframes, pos, k);
}

void editor_model3d_anim_clear_camera(EditorState *editor, int buffer_id) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (s) s->camera_keyframes.len = 0;
}

void editor_model3d_anim_orbit_camera(EditorState *editor, int buffer_id, Model3DVec3 target, float distance, float pitch,
                                      float fov, float duration, float start_yaw, float revolutions) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    s->camera_keyframes.len = 0;
    duration = m3d_maxf(duration, 0.01f);
    pitch = m3d_clampf(pitch, -89.0f, 89.0f);
    distance = m3d_clampf(distance, 0.1f, 1000.0f);
    fov = m3d_clampf(fov, 1.0f, 170.0f);
    // Eight keyframes per revolution read as a smooth orbit under linear
    // interpolation: yaw is the only field that varies.
    const int steps_per_revolution = 8;
    int steps = (int)lroundf((float)steps_per_revolution * revolutions);
    if (steps < 1) steps = 1;
    for (int i = 0; i <= steps; i++) {
        float t = (float)i / (float)steps;
        Model3DCameraKeyframe kf;
        kf.time = t * duration;
        kf.target = target;
        kf.yaw = start_yaw + t * (360.0f * revolutions);
        kf.pitch = pitch;
        kf.distance = distance;
        kf.fov = fov;
        array_push(&s->camera_keyframes, kf);
    }
}

void editor_model3d_sample_camera(const Model3DSession *sess, float time, Model3DCameraKeyframe *out) {
    const Model3DCameraKeyframes *kfs = &sess->camera_keyframes;
    if (kfs->len == 0) {
        out->time = 0.0f;
        out->target = sess->camera_target;
        out->yaw = sess->camera_yaw;
        out->pitch = sess->camera_pitch;
        out->distance = sess->camera_distance;
        out->fov = sess->camera_fov;
        return;
    }
    if (kfs->len == 1 || time <= kfs->items[0].time) {
        *out = kfs->items[0];
        return;
    }
    if (time >= kfs->items[kfs->len - 1].time) {
        *out = kfs->items[kfs->len - 1];
        return;
    }
    size_t next = m3d_camera_lower_bound(kfs, time);
    // Only a NaN time or keyframe time gets here with no bracketing pair
    // (the old code read outside the array); hold the nearer end.
    if (next == 0 || next >= kfs->len) {
        *out = kfs->items[next == 0 ? 0 : kfs->len - 1];
        return;
    }
    const Model3DCameraKeyframe *b = &kfs->items[next];
    const Model3DCameraKeyframe *a = &kfs->items[next - 1];
    float span = b->time - a->time;
    float t = span > 0.0f ? (time - a->time) / span : 0.0f;
    out->time = time;
    out->target.x = gfx_lerp(a->target.x, b->target.x, t);
    out->target.y = gfx_lerp(a->target.y, b->target.y, t);
    out->target.z = gfx_lerp(a->target.z, b->target.z, t);
    out->yaw = gfx_lerp(a->yaw, b->yaw, t);
    out->pitch = gfx_lerp(a->pitch, b->pitch, t);
    out->distance = gfx_lerp(a->distance, b->distance, t);
    out->fov = gfx_lerp(a->fov, b->fov, t);
}

void editor_model3d_anim_set_camera_time(EditorState *editor, int buffer_id, float time) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s || s->camera_keyframes.len == 0) return;
    Model3DCameraKeyframe sample;
    editor_model3d_sample_camera(s, time, &sample);
    s->camera_target = sample.target;
    s->camera_yaw = sample.yaw;
    s->camera_pitch = sample.pitch;
    s->camera_distance = sample.distance;
    s->camera_fov = sample.fov;
}

// The track for `object_id` (tracks sorted by id): its index, or where it
// would go, with *found.
static size_t m3d_track_index(const Model3DObjectTracks *tracks, int object_id, bool *found) {
    size_t lo = 0, hi = tracks->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (tracks->items[mid].object_id < object_id) lo = mid + 1;
        else hi = mid;
    }
    *found = lo < tracks->len && tracks->items[lo].object_id == object_id;
    return lo;
}

const Model3DObjectKeyframes *editor_model3d_object_track(const Model3DSession *sess, int object_id) {
    bool found;
    size_t i = m3d_track_index(&sess->object_keyframes, object_id, &found);
    return found ? &sess->object_keyframes.items[i].keyframes : NULL;
}

// The track for `object_id`, created empty if absent (operator[]).
static Model3DObjectKeyframes *m3d_track_get(Model3DSession *s, int object_id) {
    bool found;
    size_t i = m3d_track_index(&s->object_keyframes, object_id, &found);
    if (!found) {
        Model3DObjectTrack track;
        memset(&track, 0, sizeof track);
        track.object_id = object_id;
        array_insert(&s->object_keyframes, i, track);
    }
    return &s->object_keyframes.items[i].keyframes;
}

void editor_model3d_anim_add_object_keyframe(EditorState *editor, int buffer_id, int object_id, const Model3DObjectKeyframe *kf) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    if (!model3d_scene_find_object(&s->scene, object_id)) return;
    Model3DObjectKeyframe k = *kf;
    Model3DObjectKeyframes *kfs = m3d_track_get(s, object_id);
    size_t pos = m3d_object_lower_bound(kfs, k.time);
    if (pos != kfs->len && kfs->items[pos].time == k.time) kfs->items[pos] = k;
    else array_insert(kfs, pos, k);
}

void editor_model3d_anim_clear_object_keyframes(EditorState *editor, int buffer_id, int object_id) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    bool found;
    size_t i = m3d_track_index(&s->object_keyframes, object_id, &found);
    if (!found) return;
    array_free(&s->object_keyframes.items[i].keyframes);
    array_remove(&s->object_keyframes, i);
}

void editor_model3d_sample_object(const Model3DSession *sess, int object_id, float time, Model3DObjectKeyframe *out) {
    const Model3DObject *obj = model3d_scene_find_object(&sess->scene, object_id);
    const Model3DObjectKeyframes *kfs = editor_model3d_object_track(sess, object_id);
    if (!kfs || kfs->len == 0) {
        editor_model3d_object_keyframe_init(out);
        if (obj) {
            out->position = obj->position;
            out->rotation_deg = obj->rotation_deg;
            out->scale = obj->scale;
        }
        return;
    }
    if (kfs->len == 1 || time <= kfs->items[0].time) {
        *out = kfs->items[0];
        return;
    }
    if (time >= kfs->items[kfs->len - 1].time) {
        *out = kfs->items[kfs->len - 1];
        return;
    }
    size_t next = m3d_object_lower_bound(kfs, time);
    if (next == 0 || next >= kfs->len) {  // NaN only, as for the camera
        *out = kfs->items[next == 0 ? 0 : kfs->len - 1];
        return;
    }
    const Model3DObjectKeyframe *b = &kfs->items[next];
    const Model3DObjectKeyframe *a = &kfs->items[next - 1];
    float span = b->time - a->time;
    float t = span > 0.0f ? (time - a->time) / span : 0.0f;
    out->time = time;
    out->position.x = gfx_lerp(a->position.x, b->position.x, t);
    out->position.y = gfx_lerp(a->position.y, b->position.y, t);
    out->position.z = gfx_lerp(a->position.z, b->position.z, t);
    out->rotation_deg.x = gfx_lerp(a->rotation_deg.x, b->rotation_deg.x, t);
    out->rotation_deg.y = gfx_lerp(a->rotation_deg.y, b->rotation_deg.y, t);
    out->rotation_deg.z = gfx_lerp(a->rotation_deg.z, b->rotation_deg.z, t);
    out->scale.x = gfx_lerp(a->scale.x, b->scale.x, t);
    out->scale.y = gfx_lerp(a->scale.y, b->scale.y, t);
    out->scale.z = gfx_lerp(a->scale.z, b->scale.z, t);
}

void editor_model3d_anim_set_object_time(EditorState *editor, int buffer_id, int object_id, float time) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    const Model3DObjectKeyframes *kfs = editor_model3d_object_track(s, object_id);
    if (!kfs || kfs->len == 0) return;
    Model3DObject *obj = model3d_scene_find_object(&s->scene, object_id);
    if (!obj) return;
    Model3DObjectKeyframe sample;
    editor_model3d_sample_object(s, object_id, time, &sample);
    obj->position = sample.position;
    obj->rotation_deg = sample.rotation_deg;
    obj->scale = sample.scale;
}

void editor_model3d_anim_move_object(EditorState *editor, int buffer_id, int object_id, Model3DVec3 from, Model3DVec3 to,
                                     float duration) {
    Model3DSession *s = editor_model3d_find(editor, buffer_id);
    if (!s) return;
    const Model3DObject *obj = model3d_scene_find_object(&s->scene, object_id);
    if (!obj) return;
    duration = m3d_maxf(duration, 0.01f);
    Model3DObjectKeyframe start;
    start.time = 0.0f;
    start.position = from;
    start.rotation_deg = obj->rotation_deg;
    start.scale = obj->scale;
    Model3DObjectKeyframe end = start;
    end.time = duration;
    end.position = to;
    Model3DObjectKeyframes *kfs = m3d_track_get(s, object_id);
    kfs->len = 0;
    array_push(kfs, start);
    array_push(kfs, end);
}

// --- Keys ----------------------------------------------------------------------------

// The mesh-edit hotkeys act on the one selected object's vertex selection.
static bool m3d_mesh_edit_ready(const Model3DSession *s, size_t min_vertices) {
    return s->mesh_edit_mode && s->selection.len == 1 && s->vertex_selection.len >= min_vertices;
}

void editor_model3d_handle_input(EditorState *editor) {
    Model3DSession *sess = editor_model3d_find(editor, editor_model3d_host_current_buffer(editor));
    if (!sess) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    const int buffer_id = sess->buffer_id;

    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        sess->selection.len = 0;
        return;
    }
    bool ctrl = gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
    if (ctrl && gfx_is_key_pressed(GFX_KEY_R)) {
        editor_model3d_redo(editor, buffer_id);
        return;
    }
    if (ctrl && gfx_is_key_pressed(GFX_KEY_D)) {
        Model3DInts selected = ARRAY_INIT;
        m3d_ints_set(&selected, sess->selection.items, sess->selection.len);
        for (size_t i = 0; i < selected.len; i++) editor_model3d_duplicate_object(editor, buffer_id, selected.items[i], false);
        array_free(&selected);
        return;
    }
    if (ctrl && gfx_is_key_pressed(GFX_KEY_X) && sess->mesh_edit_mode && sess->selection.len == 1 &&
        sess->vertex_selection.len == 1) {
        // Blender's X ("delete/dissolve"), with Ctrl to keep it clear of
        // plain Delete; one vertex only.
        editor_model3d_dissolve_vertex(editor, buffer_id, sess->selection.items[0], sess->vertex_selection.items[0]);
        sess->vertex_selection.len = 0;
        return;
    }

    // 1-6 pick the tool (Select/Move/Rotate/Scale/OrbitCam/PanCam), 'u'
    // undoes, 'a' quick-adds a Cube, 'g'/'z' toggle grid/wireframe. In Edit
    // Mesh mode: 'm' merges, 's' subdivides, 'e' extrudes, 'i' insets (each
    // on the triangles the vertex selection fully covers), 'f' makes a
    // face. ':' and the leader key are forwarded.
    int cp = gfx_get_char_pressed();
    while (cp > 0) {
        if (cp == ':') {
            editor_model3d_host_enter_command(editor);
            return;  // no longer Model3D -- stop draining as this mode
        } else if (cp == (int)editor->leader_key_ && editor_model3d_host_leader(editor)) {
            return;
        } else if (cp == '1') {
            sess->tool = EDITOR_MODEL3D_TOOL_SELECT;
        } else if (cp == '2') {
            sess->tool = EDITOR_MODEL3D_TOOL_MOVE;
        } else if (cp == '3') {
            sess->tool = EDITOR_MODEL3D_TOOL_ROTATE;
        } else if (cp == '4') {
            sess->tool = EDITOR_MODEL3D_TOOL_SCALE;
        } else if (cp == '5') {
            sess->tool = EDITOR_MODEL3D_TOOL_ORBIT_CAM;
        } else if (cp == '6') {
            sess->tool = EDITOR_MODEL3D_TOOL_PAN_CAM;
        } else if (cp == 'u') {
            editor_model3d_undo(editor, buffer_id);
        } else if (cp == 'a') {
            editor_model3d_add_primitive(editor, buffer_id, MODEL3D_PRIM_CUBE);
        } else if (cp == 'g') {
            sess->show_grid = !sess->show_grid;
        } else if (cp == 'z') {
            sess->wireframe = !sess->wireframe;
        } else if (cp == 'm' && m3d_mesh_edit_ready(sess, 2)) {
            // Weld at the averaged position; indices are stale afterwards.
            editor_model3d_merge_vertices(editor, buffer_id, sess->selection.items[0], sess->vertex_selection.items,
                                          sess->vertex_selection.len);
            sess->vertex_selection.len = 0;
        } else if (cp == 's' && m3d_mesh_edit_ready(sess, 3)) {
            Model3DInts centroids = ARRAY_INIT;
            editor_model3d_subdivide_faces(editor, buffer_id, sess->selection.items[0], sess->vertex_selection.items,
                                           sess->vertex_selection.len, &centroids);
            array_free(&centroids);
            sess->vertex_selection.len = 0;
        } else if (cp == 'e' && m3d_mesh_edit_ready(sess, 3)) {
            // A fixed small step; the new cap is selected so a follow-up
            // move drags it, as Blender's extrude-then-grab does.
            Model3DInts cap = ARRAY_INIT;
            editor_model3d_extrude_faces(editor, buffer_id, sess->selection.items[0], sess->vertex_selection.items,
                                         sess->vertex_selection.len, 0.5f, &cap);
            array_free(&sess->vertex_selection);
            sess->vertex_selection = cap;
        } else if (cp == 'i' && m3d_mesh_edit_ready(sess, 3)) {
            // A fixed 30% inset, the new cap selected as for extrude.
            Model3DInts cap = ARRAY_INIT;
            editor_model3d_inset_faces(editor, buffer_id, sess->selection.items[0], sess->vertex_selection.items,
                                       sess->vertex_selection.len, 0.3f, &cap);
            array_free(&sess->vertex_selection);
            sess->vertex_selection = cap;
        } else if (cp == 'f' && m3d_mesh_edit_ready(sess, 3)) {
            // Connects the selected vertices into new triangles; the
            // selection stays valid (nothing re-indexed).
            editor_model3d_make_face(editor, buffer_id, sess->selection.items[0], sess->vertex_selection.items,
                                     sess->vertex_selection.len);
        }
        cp = gfx_get_char_pressed();
    }
    if (gfx_is_key_pressed(GFX_KEY_DELETE) || gfx_is_key_pressed(GFX_KEY_BACKSPACE)) {
        if (sess->mesh_edit_mode && sess->selection.len == 1 && sess->vertex_selection.len > 0) {
            // Mesh-edit mode deletes the selected vertices (and their
            // triangles), not the object.
            editor_model3d_delete_vertices(editor, buffer_id, sess->selection.items[0], sess->vertex_selection.items,
                                           sess->vertex_selection.len);
            sess->vertex_selection.len = 0;
        } else if (!sess->mesh_edit_mode) {
            Model3DInts selected = ARRAY_INIT;
            m3d_ints_set(&selected, sess->selection.items, sess->selection.len);
            for (size_t i = 0; i < selected.len; i++) editor_model3d_delete_object(editor, buffer_id, selected.items[i], false);
            array_free(&selected);
        }
    }
}

void editor_model3d_wheel(EditorState *editor, float dx, float dy) {
    Model3DSession *s = editor_model3d_find(editor, editor_model3d_host_current_buffer(editor));
    if (!s) return;
    // No 2D pan to scroll: the wheel dollies the orbit camera instead.
    (void)dx;
    if (dy != 0.0f) s->camera_distance = m3d_clampf(s->camera_distance * powf(kModel3DWheelZoomStepPerNotch, -dy), 0.2f, 1000.0f);
}
