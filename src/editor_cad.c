// The CAD panes (plans/CAD_FEM_PLAN.md Parts D.5, F.5 and L): the session
// stores, the 2D sketcher's edits, the part pane's feature tree, rebuild and
// exports, the viewer's camera, time and script plumbing, and the keys of
// all three modes. See editor_cad.h.
//
// Every edit is a thin wrapper over cad_sketch.h / cad_constraint.h /
// cad_feature.h that also keeps the session's derived state in step with
// the geometry. Nothing here decides anything about geometry; this file is
// the seam where it meets a buffer and a keyboard. A key press, a Lua call
// and an agent's RPC call reach the geometry by the same functions, so
// there is no second implementation to keep in step.

#include "editor_cad.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/mem.h"
#include "cad_drawing.h"
#include "cad_exchange.h"
#include "cad_step.h"
#include "editor_notify.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "lua_env.h"

static const float kCadPi = 3.14159265358979f;

// std::min/max/clamp exactly (NaN and tie behaviour included).
static double cad_ed_mind(double a, double b) { return b < a ? b : a; }
static double cad_ed_maxd(double a, double b) { return a < b ? b : a; }
static double cad_ed_clampd(double v, double lo, double hi) {
    const double m = v < lo ? lo : v;
    return hi < m ? hi : m;
}

static void cad_ed_status(EditorState *editor, StrView s) { editor_status_set(editor, s); }
static void cad_ed_status_cstr(EditorState *editor, const char *s) { editor_status_set(editor, sv_from_cstr(s)); }

static bool cad_ed_ints_contains(const int *items, size_t n, int value) {
    for (size_t i = 0; i < n; i++)
        if (items[i] == value) return true;
    return false;
}

static void cad_ed_ints_set(CadInts *l, const int *v, size_t n) {
    CadInts tmp = {NULL, 0, 0};  // `v` may alias `l`
    for (size_t i = 0; i < n; i++) array_push(&tmp, v[i]);
    array_free(l);
    *l = tmp;
}

static void cad_ed_set_bodies(CadEntityIds *l, const CadEntityIds *from) {
    l->len = 0;
    for (size_t i = 0; i < from->len; i++) array_push(l, from->items[i]);
}

// Removes every element of `l` found in `gone` (keeping order).
static void cad_ed_ints_forget(CadInts *l, const int *gone, size_t n) {
    size_t w = 0;
    for (size_t r = 0; r < l->len; r++)
        if (!cad_ed_ints_contains(gone, n, l->items[r])) l->items[w++] = l->items[r];
    l->len = w;
}

// The whole of a file's bytes, as std::ifstream + istreambuf_iterator read
// them: false only when the file cannot be opened.
static bool cad_ed_read_file(const Str *path, Str *out) {
    FILE *f = fopen(str_cstr(path), "rb");
    if (f == NULL) return false;
    char buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) str_append_n(out, buf, n);
    fclose(f);
    return true;
}

// std::ofstream + operator<<: false only when the file cannot be opened.
static bool cad_ed_write_file(StrView path, StrView text) {
    Str p = str_from(path);
    FILE *f = fopen(str_cstr(&p), "wb");
    str_free(&p);
    if (f == NULL) return false;
    if (text.len > 0) (void)fwrite(text.ptr, 1, text.len, f);
    fclose(f);
    return true;
}

// The orbit camera's view direction, built as the panes build it.
static CadVec3 cad_ed_forward(float camera_yaw, float camera_pitch) {
    const float yaw = camera_yaw * kCadPi / 180.0f;
    const float pitch = camera_pitch * kCadPi / 180.0f;
    return cad_v3(-(double)(cosf(pitch) * sinf(yaw)), -(double)(cosf(pitch) * cosf(yaw)), -(double)sinf(pitch));
}

// A pan by a fraction of the viewport, in the camera's own frame. The span
// goes through the same focal length the projection uses, so a drag moves
// the part by the number of pixels the pointer moved, at any zoom.
static void cad_ed_pan(Model3DVec3 *target, float camera_yaw, float camera_pitch, float camera_distance, float dx,
                       float dy) {
    const CadVec3 forward = cad_ed_forward(camera_yaw, camera_pitch);
    CadVec3 up = cad_v3(0.0, 0.0, 1.0);
    up = cad_v3_normalized(cad_v3_sub(up, cad_v3_scale(forward, cad_v3_dot(forward, up))));
    const CadVec3 right = cad_v3_normalized(cad_v3_cross(up, forward));
    const double span = (double)camera_distance / 1.2;
    const CadVec3 move = cad_v3_add(cad_v3_scale(right, -(double)dx * span), cad_v3_scale(up, (double)dy * span));
    target->x += (float)move.x;
    target->y += (float)move.y;
    target->z += (float)move.z;
}

// Stop just short of straight up and straight down, where an orbit rig's
// up vector stops meaning anything.
static void cad_ed_orbit(float *yaw, float *pitch, float yaw_delta, float pitch_delta) {
    *yaw += yaw_delta;
    *pitch += pitch_delta;
    if (*pitch > 89.0f) *pitch = 89.0f;
    if (*pitch < -89.0f) *pitch = -89.0f;
}

// --- Stores ----------------------------------------------------------------------

static void *cad_ed_find(const IntMap *map, int buffer_id) {
    void **slot = intmap_get(map, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

static void *cad_ed_at(const IntMap *map, size_t index) {
    void **slot = intmap_value_at(map, index);
    return slot ? *slot : NULL;
}

CadSketchSession *editor_cad_sketch_find(const EditorState *editor, int buffer_id) {
    return (CadSketchSession *)cad_ed_find(&editor->cad_sketch_sessions_, buffer_id);
}
size_t editor_cad_sketch_count(const EditorState *editor) { return intmap_len(&editor->cad_sketch_sessions_); }
const CadSketchSession *editor_cad_sketch_at(const EditorState *editor, size_t index) {
    return (const CadSketchSession *)cad_ed_at(&editor->cad_sketch_sessions_, index);
}
CadSession *editor_cad_find(const EditorState *editor, int buffer_id) {
    return (CadSession *)cad_ed_find(&editor->cad_sessions_, buffer_id);
}
size_t editor_cad_count(const EditorState *editor) { return intmap_len(&editor->cad_sessions_); }
const CadSession *editor_cad_at(const EditorState *editor, size_t index) {
    return (const CadSession *)cad_ed_at(&editor->cad_sessions_, index);
}
ViewerSession *editor_cad_viewer_find(const EditorState *editor, int buffer_id) {
    return (ViewerSession *)cad_ed_find(&editor->viewer_sessions_, buffer_id);
}
size_t editor_cad_viewer_count(const EditorState *editor) { return intmap_len(&editor->viewer_sessions_); }
const ViewerSession *editor_cad_viewer_at(const EditorState *editor, size_t index) {
    return (const ViewerSession *)cad_ed_at(&editor->viewer_sessions_, index);
}

static void cad_ed_free_sketch_session(CadSketchSession *s) {
    cad_sketch_free(&s->sketch);
    cad_sketch_diagnosis_free(&s->diagnosis);
    cad_sketch_profiles_free(&s->profiles);
    array_free(&s->pending);
    array_free(&s->selected_points);
    array_free(&s->selected_entities);
    str_free(&s->message);
    free(s);
}

static void cad_ed_free_cad_session(CadSession *s) {
    cad_doc_free(&s->document);
    cad_model_free(&s->imported);
    array_free(&s->imported_bodies);
    str_free(&s->source_path);
    cad_tessellation_mesh_free(&s->tessellation);
    array_free(&s->failed_features);
    str_free(&s->message);
    free(s);
}

static void cad_ed_free_viewer_session(ViewerSession *s) {
    view_scene_free(&s->scene);
    str_free(&s->script_path);
    str_free(&s->message);
    free(s);
}

// Stores `session` at `buffer_id`, replacing (and freeing) any old one.
static void cad_ed_store(IntMap *map, int buffer_id, void *session, void (*free_old)(void *)) {
    if (!map->core.value_size) intmap_init(map, sizeof(void *));
    bool added;
    void **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    if (!added) free_old(*slot);
    *slot = session;
}

static void cad_ed_free_sketch_any(void *s) { cad_ed_free_sketch_session((CadSketchSession *)s); }
static void cad_ed_free_cad_any(void *s) { cad_ed_free_cad_session((CadSession *)s); }
static void cad_ed_free_viewer_any(void *s) { cad_ed_free_viewer_session((ViewerSession *)s); }

static void cad_ed_free_map(IntMap *map, void (*free_one)(void *)) {
    if (!map->core.value_size) return;
    for (size_t i = 0; i < intmap_len(map); i++) free_one(*(void **)intmap_value_at(map, i));
    intmap_free(map);
}

void editor_cad_free_all(EditorState *editor) {
    cad_ed_free_map(&editor->cad_sketch_sessions_, cad_ed_free_sketch_any);
    cad_ed_free_map(&editor->cad_sessions_, cad_ed_free_cad_any);
    cad_ed_free_map(&editor->viewer_sessions_, cad_ed_free_viewer_any);
}

bool editor_cad_viewer_any_playing(const EditorState *editor) {
    for (size_t i = 0; i < editor_cad_viewer_count(editor); i++)
        if (editor_cad_viewer_at(editor, i)->playing) return true;
    return false;
}

// Fresh sessions with HEAD's member defaults.
static CadSketchSession *cad_ed_sketch_session_new(int buffer_id) {
    CadSketchSession *s = (CadSketchSession *)xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->buffer_id = buffer_id;
    cad_sketch_init(&s->sketch);
    cad_sketch_diagnosis_init(&s->diagnosis);
    s->pixels_per_unit = 48.0;
    s->tool = EDITOR_CAD_SKETCH_TOOL_SELECT;
    s->dragging = CAD_NO_SKETCH_ID;
    s->show_constraints = true;
    s->snap = true;
    s->grid = 0.25;
    return s;
}

static CadSession *cad_ed_cad_session_new(int buffer_id) {
    CadSession *s = (CadSession *)xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->buffer_id = buffer_id;
    cad_doc_init(&s->document);
    cad_model_init(&s->imported);
    cad_tessellation_mesh_init(&s->tessellation);
    s->camera_yaw = -45.0f;
    s->camera_pitch = 30.0f;
    s->camera_distance = 10.0f;
    s->view = EDITOR_CAD_VIEW_SHADED;
    s->selected_feature = -1;
    return s;
}

static ViewerSession *cad_ed_viewer_session_new(int buffer_id) {
    ViewerSession *s = (ViewerSession *)xmalloc(sizeof *s);
    memset(s, 0, sizeof *s);
    s->buffer_id = buffer_id;
    view_scene_init(&s->scene);
    s->camera_yaw = -45.0f;
    s->camera_pitch = 25.0f;
    s->camera_distance = 10.0f;
    s->time_to = 1.0;
    s->play_rate = 1.0;
    s->loop = true;
    s->on_frame_ref = -1;
    s->show_legend = true;
    s->show_mesh_lines = true;
    s->drawn_generation = -1;
    return s;
}

// A new empty buffer shown in the current pane, in `mode`.
static int cad_ed_new_buffer(EditorState *editor) {
    const int buffer_id = editor_cad_host_create_buffer(editor);
    return buffer_id;
}

static void cad_ed_show(EditorState *editor, int buffer_id, EditorMode mode) {
    editor_cad_host_show_buffer(editor, buffer_id);
    editor->mode_ = mode;
}

// =====================================================================
// The 2D sketcher (plans/CAD_FEM_PLAN.md Part D.5)
// =====================================================================

// Re-solves and refreshes everything derived from the geometry.
//
// Called by every mutating function rather than left to the caller,
// because the alternative -- a `solve` the caller must remember -- means a
// sketch that is shown one way and is in fact another.
static void cad_ed_refresh_sketch(CadSketchSession *sess) {
    str_clear(&sess->message);
    const CadConstraintSolveOptions options = CAD_CONSTRAINT_SOLVE_OPTIONS_INIT;
    if (!cad_solve_sketch(&sess->sketch, &sess->diagnosis, &options)) {
        str_set(&sess->message, str_view(&sess->diagnosis.message));
    }
    Str error = STR_INIT;
    if (!cad_sketch_extract_profiles(&sess->sketch, &sess->profiles, &error) && error.len > 0) {
        str_set(&sess->message, str_view(&error));
    }
    str_free(&error);
    ++sess->generation;
}

int editor_cad_sketch_new(EditorState *editor) {
    const int buffer_id = cad_ed_new_buffer(editor);
    cad_ed_store(&editor->cad_sketch_sessions_, buffer_id, cad_ed_sketch_session_new(buffer_id), cad_ed_free_sketch_any);
    cad_ed_show(editor, buffer_id, EDITOR_MODE_CAD_SKETCH);
    str_clear(&editor->status_message_);
    return buffer_id;
}

void editor_cad_sketch_resize_viewport(EditorState *editor, int buffer_id, int w, int h) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return;
    sess->viewport_w = w;
    sess->viewport_h = h;
}

int editor_cad_sketch_add_point(EditorState *editor, int buffer_id, double x, double y, bool fixed) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return -1;
    const int id = cad_sketch_add_point(&sess->sketch, cad_v2(x, y), fixed);
    cad_ed_refresh_sketch(sess);
    return id;
}

int editor_cad_sketch_add_line(EditorState *editor, int buffer_id, double x0, double y0, double x1, double y1,
                               bool construction) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return -1;
    const int id = cad_sketch_add_line(&sess->sketch, cad_v2(x0, y0), cad_v2(x1, y1), construction);
    cad_ed_refresh_sketch(sess);
    return id;
}

int editor_cad_sketch_add_line_from_points(EditorState *editor, int buffer_id, int start_point, int end_point,
                                           bool construction) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return -1;
    if (cad_sketch_get_point(&sess->sketch, start_point) == NULL || cad_sketch_get_point(&sess->sketch, end_point) == NULL)
        return -1;
    const int id = cad_sketch_add_line_from_points(&sess->sketch, start_point, end_point, construction);
    cad_ed_refresh_sketch(sess);
    return id;
}

int editor_cad_sketch_add_arc(EditorState *editor, int buffer_id, double cx, double cy, double sx, double sy, double ex,
                              double ey, bool ccw, bool construction) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return -1;
    const int id = cad_sketch_add_arc(&sess->sketch, cad_v2(cx, cy), cad_v2(sx, sy), cad_v2(ex, ey), ccw, construction);
    cad_ed_refresh_sketch(sess);
    return id;
}

int editor_cad_sketch_add_circle(EditorState *editor, int buffer_id, double cx, double cy, double radius,
                                 bool construction) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL || radius <= 0.0) return -1;
    const int id = cad_sketch_add_circle(&sess->sketch, cad_v2(cx, cy), radius, construction);
    cad_ed_refresh_sketch(sess);
    return id;
}

int editor_cad_sketch_add_ellipse(EditorState *editor, int buffer_id, double cx, double cy, double major, double minor,
                                  double rotation, bool construction) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL || major <= 0.0 || minor <= 0.0) return -1;
    const int id = cad_sketch_add_ellipse(&sess->sketch, cad_v2(cx, cy), major, minor, rotation, construction);
    cad_ed_refresh_sketch(sess);
    return id;
}

bool editor_cad_sketch_add_rectangle(EditorState *editor, int buffer_id, double x0, double y0, double x1, double y1,
                                     bool construction, int out[4]) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return false;
    CadSketch *sketch = &sess->sketch;
    // Four corners, four lines sharing them, and the constraints that make
    // it a rectangle rather than four lines that happen to look like one.
    // Sharing the corners is what makes dragging one move the two edges
    // that meet there, so no coincidence constraints are needed.
    const CadSketchId a = cad_sketch_add_point(sketch, cad_v2(x0, y0), false);
    const CadSketchId b = cad_sketch_add_point(sketch, cad_v2(x1, y0), false);
    const CadSketchId c = cad_sketch_add_point(sketch, cad_v2(x1, y1), false);
    const CadSketchId d = cad_sketch_add_point(sketch, cad_v2(x0, y1), false);
    const CadSketchId bottom = cad_sketch_add_line_from_points(sketch, a, b, construction);
    const CadSketchId right = cad_sketch_add_line_from_points(sketch, b, c, construction);
    const CadSketchId top = cad_sketch_add_line_from_points(sketch, c, d, construction);
    const CadSketchId left = cad_sketch_add_line_from_points(sketch, d, a, construction);
    cad_sketch_constrain(sketch, CAD_CONSTRAINT_HORIZONTAL, NULL, 0, &bottom, 1, 0.0);
    cad_sketch_constrain(sketch, CAD_CONSTRAINT_HORIZONTAL, NULL, 0, &top, 1, 0.0);
    cad_sketch_constrain(sketch, CAD_CONSTRAINT_VERTICAL, NULL, 0, &right, 1, 0.0);
    cad_sketch_constrain(sketch, CAD_CONSTRAINT_VERTICAL, NULL, 0, &left, 1, 0.0);
    cad_ed_refresh_sketch(sess);
    out[0] = bottom;
    out[1] = right;
    out[2] = top;
    out[3] = left;
    return true;
}

int editor_cad_sketch_constrain(EditorState *editor, int buffer_id, StrView kind_name, const int *points,
                                size_t point_count, const int *entities, size_t entity_count, double value) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return -1;
    CadConstraintKind kind = CAD_CONSTRAINT_COINCIDENT;
    if (!cad_constraint_kind_from_name(kind_name, &kind)) return -1;
    for (size_t i = 0; i < point_count; i++)
        if (cad_sketch_get_point(&sess->sketch, points[i]) == NULL) return -1;
    for (size_t i = 0; i < entity_count; i++)
        if (cad_sketch_get_entity(&sess->sketch, entities[i]) == NULL) return -1;
    // Refused here rather than discovered as a silently ignored constraint:
    // cad_constraint.c reports "does not apply" by failing the whole
    // evaluation, which would take the sketch down with it.
    CadSketchConstraint probe;
    cad_sketch_constraint_init(&probe);
    probe.kind = kind;
    for (size_t i = 0; i < point_count; i++) array_push(&probe.points, points[i]);
    for (size_t i = 0; i < entity_count; i++) array_push(&probe.entities, entities[i]);
    probe.value = value;
    if (cad_constraint_residual_count(&sess->sketch, &probe) == 0) {
        cad_sketch_constraint_free(&probe);
        return -1;
    }
    const int id = cad_sketch_add_constraint(&sess->sketch, &probe);
    cad_sketch_constraint_free(&probe);
    cad_ed_refresh_sketch(sess);
    return id;
}

bool editor_cad_sketch_remove_constraint(EditorState *editor, int buffer_id, int constraint_id) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL || !cad_sketch_remove_constraint(&sess->sketch, constraint_id)) return false;
    cad_ed_refresh_sketch(sess);
    return true;
}

bool editor_cad_sketch_delete_entity(EditorState *editor, int buffer_id, int entity_id) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return false;
    const CadSketchEntity *entity = cad_sketch_get_entity(&sess->sketch, entity_id);
    if (entity == NULL) return false;
    // Every constraint that names the entity, or names a point only this
    // entity uses, goes with it: one stale constraint would make the whole
    // sketch unsolvable.
    CadInts doomed_points = {NULL, 0, 0};
    for (size_t i = 0; i < entity->points.len; i++) {
        const CadSketchId p = entity->points.items[i];
        bool used_elsewhere = false;
        for (size_t e = 0; e < sess->sketch.entities.len; e++) {
            const CadSketchEntity *other = &sess->sketch.entities.items[e];
            if (other->id == entity_id) continue;
            if (cad_ed_ints_contains(other->points.items, other->points.len, p)) used_elsewhere = true;
        }
        if (!used_elsewhere) array_push(&doomed_points, p);
    }
    CadInts doomed_constraints = {NULL, 0, 0};
    for (size_t i = 0; i < sess->sketch.constraints.len; i++) {
        const CadSketchConstraint *constraint = &sess->sketch.constraints.items[i];
        bool touches = cad_ed_ints_contains(constraint->entities.items, constraint->entities.len, entity_id);
        for (size_t p = 0; p < doomed_points.len; p++)
            if (cad_ed_ints_contains(constraint->points.items, constraint->points.len, doomed_points.items[p]))
                touches = true;
        if (touches) array_push(&doomed_constraints, constraint->id);
    }
    for (size_t i = 0; i < doomed_constraints.len; i++)
        cad_sketch_remove_constraint(&sess->sketch, doomed_constraints.items[i]);
    cad_sketch_remove_entity(&sess->sketch, entity_id, doomed_points.items, doomed_points.len);

    cad_ed_ints_forget(&sess->selected_entities, &entity_id, 1);
    cad_ed_ints_forget(&sess->selected_points, doomed_points.items, doomed_points.len);
    array_free(&doomed_points);
    array_free(&doomed_constraints);
    cad_ed_refresh_sketch(sess);
    return true;
}

bool editor_cad_sketch_set_point(EditorState *editor, int buffer_id, int point_id, double x, double y) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL || cad_sketch_get_point(&sess->sketch, point_id) == NULL) return false;
    cad_sketch_set_point_position(&sess->sketch, point_id, cad_v2(x, y));
    ++sess->generation;
    return true;
}

bool editor_cad_sketch_set_point_fixed(EditorState *editor, int buffer_id, int point_id, bool fixed) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL || cad_sketch_get_point(&sess->sketch, point_id) == NULL) return false;
    cad_sketch_set_point_fixed(&sess->sketch, point_id, fixed);
    cad_ed_refresh_sketch(sess);
    return true;
}

bool editor_cad_sketch_set_construction(EditorState *editor, int buffer_id, int entity_id, bool construction) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return false;
    CadSketchEntity *entity = (CadSketchEntity *)cad_sketch_get_entity(&sess->sketch, entity_id);
    if (entity == NULL) return false;
    entity->construction = construction;
    cad_ed_refresh_sketch(sess);
    return true;
}

bool editor_cad_sketch_set_constraint_value(EditorState *editor, int buffer_id, int constraint_id, double value) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return false;
    CadSketchConstraint *constraint = (CadSketchConstraint *)cad_sketch_get_constraint(&sess->sketch, constraint_id);
    if (constraint == NULL) return false;
    constraint->value = value;
    cad_ed_refresh_sketch(sess);
    return true;
}

bool editor_cad_sketch_solve(EditorState *editor, int buffer_id) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return false;
    cad_ed_refresh_sketch(sess);
    return sess->message.len == 0;
}

bool editor_cad_sketch_drag_point(EditorState *editor, int buffer_id, int point_id, double x, double y) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL || cad_sketch_get_point(&sess->sketch, point_id) == NULL) return false;
    const CadConstraintSolveOptions options = CAD_CONSTRAINT_SOLVE_OPTIONS_INIT;
    cad_drag_point(&sess->sketch, point_id, cad_v2(x, y), &sess->diagnosis, &options);
    Str error = STR_INIT;
    cad_sketch_extract_profiles(&sess->sketch, &sess->profiles, &error);
    str_free(&error);
    ++sess->generation;
    return true;
}

bool editor_cad_sketch_select(EditorState *editor, int buffer_id, const int *points, size_t point_count,
                              const int *entities, size_t entity_count) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return false;
    for (size_t i = 0; i < point_count; i++)
        if (cad_sketch_get_point(&sess->sketch, points[i]) == NULL) return false;
    for (size_t i = 0; i < entity_count; i++)
        if (cad_sketch_get_entity(&sess->sketch, entities[i]) == NULL) return false;
    cad_ed_ints_set(&sess->selected_points, points, point_count);
    cad_ed_ints_set(&sess->selected_entities, entities, entity_count);
    return true;
}

void editor_cad_sketch_get_selection(const EditorState *editor, int buffer_id, CadInts *points, CadInts *entities) {
    if (points != NULL) points->len = 0;
    if (entities != NULL) entities->len = 0;
    const CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return;
    if (points != NULL) cad_ed_ints_set(points, sess->selected_points.items, sess->selected_points.len);
    if (entities != NULL) cad_ed_ints_set(entities, sess->selected_entities.items, sess->selected_entities.len);
}

int editor_cad_sketch_pick(const EditorState *editor, int buffer_id, double x, double y, double radius, bool *is_point) {
    const CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return -1;
    const CadVec2 probe = cad_v2(x, y);
    // Points win ties with curves, and by a margin rather than on equal
    // terms: a point sits *on* the curves that use it, so a hit test that
    // ranked them together would pick the curve about half the time.
    double best = radius;
    int found = -1;
    bool point_hit = false;
    for (size_t i = 0; i < sess->sketch.points.len; i++) {
        const CadSketchPoint *point = &sess->sketch.points.items[i];
        const double distance = cad_v2_length(cad_v2_sub(point->position, probe));
        if (distance <= best) {
            best = distance;
            found = point->id;
            point_hit = true;
        }
    }
    if (found < 0) {
        const CadTolerance tolerance = CAD_TOLERANCE_INIT;
        for (size_t i = 0; i < sess->sketch.entities.len; i++) {
            const CadSketchEntity *entity = &sess->sketch.entities.items[i];
            CadCurve3 curve;
            if (!cad_sketch_curve(&sess->sketch, entity->id, &curve)) continue;
            double t = 0.0;
            CadVec3 closest = cad_v3(0.0, 0.0, 0.0);
            const bool ok = cad_curve3_closest_point(&curve, cad_v3(x, y, 0.0), &t, &closest, &tolerance, 64);
            cad_curve3_free(&curve);
            if (!ok) continue;
            const double distance = cad_v2_length(cad_v2_sub(cad_v2(closest.x, closest.y), probe));
            if (distance <= best) {
                best = distance;
                found = entity->id;
                point_hit = false;
            }
        }
    }
    if (is_point != NULL) *is_point = point_hit;
    return found;
}

void editor_cad_sketch_fit_view(EditorState *editor, int buffer_id) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, buffer_id);
    if (sess == NULL) return;
    CadVec2 lo = cad_v2(0.0, 0.0);
    CadVec2 hi = cad_v2(0.0, 0.0);
    bool any = false;
    for (size_t i = 0; i < sess->sketch.points.len; i++) {
        const CadVec2 p = sess->sketch.points.items[i].position;
        if (!any) {
            lo = hi = p;
            any = true;
            continue;
        }
        lo = cad_v2(cad_ed_mind(lo.x, p.x), cad_ed_mind(lo.y, p.y));
        hi = cad_v2(cad_ed_maxd(hi.x, p.x), cad_ed_maxd(hi.y, p.y));
    }
    // A circle's rim reaches beyond its centre point, and fitting to the
    // points alone would cut it off.
    for (size_t i = 0; i < sess->sketch.entities.len; i++) {
        const CadSketchEntity *entity = &sess->sketch.entities.items[i];
        double radius = 0.0;
        if (!cad_sketch_radius(&sess->sketch, entity->id, &radius)) continue;
        const CadSketchPoint *centre = cad_sketch_get_point(&sess->sketch, entity->points.items[0]);
        if (centre == NULL) continue;
        lo = cad_v2(cad_ed_mind(lo.x, centre->position.x - radius), cad_ed_mind(lo.y, centre->position.y - radius));
        hi = cad_v2(cad_ed_maxd(hi.x, centre->position.x + radius), cad_ed_maxd(hi.y, centre->position.y + radius));
    }
    if (!any) return;
    sess->view_centre = cad_v2_scale(cad_v2_add(lo, hi), 0.5);
    const double width = cad_ed_maxd(1e-6, hi.x - lo.x);
    const double height = cad_ed_maxd(1e-6, hi.y - lo.y);
    if (sess->viewport_w > 0 && sess->viewport_h > 0) {
        const double fit =
            cad_ed_mind((double)sess->viewport_w / (width * 1.2), (double)sess->viewport_h / (height * 1.2));
        sess->pixels_per_unit = cad_ed_clampd(fit, 0.5, 4000.0);
    }
}

// --- Mode::CadSketch's keyboard ---------------------------------------------------
//
// DIGITS PICK A DRAWING TOOL (the letters are wanted for actions, and a
// tool is a mode rather than an action); LETTERS APPLY A CONSTRAINT TO THE
// SELECTION, each the first letter of what it does. A constraint needing a
// number opens Mode::Prompt for it, so 'd' on two selected points asks for
// the distance rather than inventing one.

// Applies a constraint to whatever is selected, reporting rather than
// silently doing nothing when the selection does not suit it.
static void cad_ed_sketch_apply(EditorState *editor, CadSketchSession *sess, const char *kind) {
    const int id = editor_cad_sketch_constrain(editor, sess->buffer_id, sv_from_cstr(kind), sess->selected_points.items,
                                               sess->selected_points.len, sess->selected_entities.items,
                                               sess->selected_entities.len, 0.0);
    Str msg = STR_INIT;
    if (id < 0) {
        str_appendf(&msg, "cannot apply %s to this selection", kind);
        cad_ed_status(editor, str_view(&msg));
        str_free(&msg);
        return;
    }
    sess->selected_points.len = 0;
    sess->selected_entities.len = 0;
    str_appendf(&msg, "%s applied", kind);
    cad_ed_status(editor, str_view(&msg));
    str_free(&msg);
}

// The selection a dimension prompt applies to, captured when it opens
// because the user may click elsewhere before typing.
typedef struct CadEdDimensionPrompt {
    EditorState *editor;
    int buffer_id;
    Str kind;
    CadInts points;
    CadInts entities;
} CadEdDimensionPrompt;

static void cad_ed_dimension_prompt_free(void *ctx) {
    CadEdDimensionPrompt *p = (CadEdDimensionPrompt *)ctx;
    str_free(&p->kind);
    array_free(&p->points);
    array_free(&p->entities);
    free(p);
}

static void cad_ed_dimension_prompt_done(void *ctx, StrView text) {
    CadEdDimensionPrompt *p = (CadEdDimensionPrompt *)ctx;
    EditorState *editor = p->editor;
    Str msg = STR_INIT;
    Str copy = str_from(text);
    char *end = NULL;
    const double value = strtod(str_cstr(&copy), &end);
    const bool parsed = end != str_cstr(&copy);
    str_free(&copy);
    if (!parsed) {
        str_append_cstr(&msg, "not a number: ");
        str_append(&msg, text);
        cad_ed_status(editor, str_view(&msg));
        str_free(&msg);
        return;
    }
    if (editor_cad_sketch_constrain(editor, p->buffer_id, str_view(&p->kind), p->points.items, p->points.len,
                                    p->entities.items, p->entities.len, value) < 0) {
        str_append_cstr(&msg, "cannot apply ");
        str_append(&msg, str_view(&p->kind));
        str_append_cstr(&msg, " to this selection");
        cad_ed_status(editor, str_view(&msg));
        str_free(&msg);
        return;
    }
    CadSketchSession *s = editor_cad_sketch_find(editor, p->buffer_id);
    if (s != NULL) {
        s->selected_points.len = 0;
        s->selected_entities.len = 0;
    }
    str_append(&msg, str_view(&p->kind));
    str_append_cstr(&msg, " applied");
    cad_ed_status(editor, str_view(&msg));
    str_free(&msg);
}

// The same, for a constraint that needs a number: the prompt is
// Mode::Prompt, reused rather than reimplemented.
static void cad_ed_sketch_apply_dimension(EditorState *editor, CadSketchSession *sess, const char *kind, const char *title,
                                          double suggestion) {
    CadEdDimensionPrompt *p = (CadEdDimensionPrompt *)xmalloc(sizeof *p);
    memset(p, 0, sizeof *p);
    p->editor = editor;
    p->buffer_id = sess->buffer_id;
    p->kind = str_from_cstr(kind);
    cad_ed_ints_set(&p->points, sess->selected_points.items, sess->selected_points.len);
    cad_ed_ints_set(&p->entities, sess->selected_entities.items, sess->selected_entities.len);
    char shown[64];
    snprintf(shown, sizeof shown, "%g", suggestion);
    EditorPromptCallback cb = {cad_ed_dimension_prompt_done, p, cad_ed_dimension_prompt_free};
    editor_cad_host_begin_prompt(editor, sv_from_cstr(title), sv_from_cstr(shown), cb);
}

// What the selection currently measures, offered as the prompt's default
// so that a dimension applied without editing it changes nothing.
static double cad_ed_measured_distance(const CadSketchSession *sess) {
    if (sess->selected_points.len < 2) return 1.0;
    const CadSketchPoint *a = cad_sketch_get_point(&sess->sketch, sess->selected_points.items[0]);
    const CadSketchPoint *b = cad_sketch_get_point(&sess->sketch, sess->selected_points.items[1]);
    if (a == NULL || b == NULL) return 1.0;
    return cad_v2_length(cad_v2_sub(b->position, a->position));
}

static double cad_ed_measured_radius(const CadSketchSession *sess) {
    if (sess->selected_entities.len == 0) return 1.0;
    double radius = 1.0;
    cad_sketch_radius(&sess->sketch, sess->selected_entities.items[0], &radius);
    return radius;
}

static void cad_ed_sketch_set_tool(CadSketchSession *sess, EditorCadSketchTool tool) {
    sess->tool = tool;
    sess->pending.len = 0;
}

void editor_cad_sketch_handle_input(EditorState *editor) {
    CadSketchSession *sess = editor_cad_sketch_find(editor, editor_cad_host_current_buffer(editor));
    if (sess == NULL) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }

    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        // One Escape abandons a half-drawn shape, a second clears the
        // selection.
        if (sess->pending.len > 0) {
            sess->pending.len = 0;
        } else {
            sess->selected_points.len = 0;
            sess->selected_entities.len = 0;
        }
        return;
    }
    if (gfx_is_key_pressed(GFX_KEY_DELETE) || gfx_is_key_pressed(GFX_KEY_BACKSPACE)) {
        // A copy: each delete drops its entity from the selection.
        CadInts doomed = {NULL, 0, 0};
        cad_ed_ints_set(&doomed, sess->selected_entities.items, sess->selected_entities.len);
        for (size_t i = 0; i < doomed.len; i++) editor_cad_sketch_delete_entity(editor, sess->buffer_id, doomed.items[i]);
        array_free(&doomed);
        sess->selected_entities.len = 0;
        return;
    }

    int cp = gfx_get_char_pressed();
    while (cp > 0) {
        if (cp == ':') {
            editor_cad_host_enter_command(editor);
            return;  // mode_ is no longer CadSketch -- stop draining as this mode
        }
        if (cp == (int)editor->leader_key_ && editor_cad_host_leader(editor)) return;
        switch (cp) {
            // --- Tools ---------------------------------------------------
            case '1': cad_ed_sketch_set_tool(sess, EDITOR_CAD_SKETCH_TOOL_SELECT); break;
            case '2': cad_ed_sketch_set_tool(sess, EDITOR_CAD_SKETCH_TOOL_POINT); break;
            case '3': cad_ed_sketch_set_tool(sess, EDITOR_CAD_SKETCH_TOOL_LINE); break;
            case '4': cad_ed_sketch_set_tool(sess, EDITOR_CAD_SKETCH_TOOL_RECTANGLE); break;
            case '5': cad_ed_sketch_set_tool(sess, EDITOR_CAD_SKETCH_TOOL_CIRCLE); break;
            case '6': cad_ed_sketch_set_tool(sess, EDITOR_CAD_SKETCH_TOOL_ARC); break;

            // --- Geometric constraints ------------------------------------
            case 'c': cad_ed_sketch_apply(editor, sess, "coincident"); break;
            case 'h': cad_ed_sketch_apply(editor, sess, "horizontal"); break;
            case 'v': cad_ed_sketch_apply(editor, sess, "vertical"); break;
            case 'p': cad_ed_sketch_apply(editor, sess, "parallel"); break;
            case 'l': cad_ed_sketch_apply(editor, sess, "perpendicular"); break;  // 'p' is taken; "L" for the right angle
            case 't': cad_ed_sketch_apply(editor, sess, "tangent"); break;
            case 'e': cad_ed_sketch_apply(editor, sess, "equal"); break;
            case 'o': cad_ed_sketch_apply(editor, sess, "concentric"); break;
            case 'n': cad_ed_sketch_apply(editor, sess, "collinear"); break;
            case 'y': cad_ed_sketch_apply(editor, sess, "symmetric"); break;
            case 'g': cad_ed_sketch_apply(editor, sess, "point_on_object"); break;

            // --- Dimensions -----------------------------------------------
            case 'd':
                cad_ed_sketch_apply_dimension(editor, sess, "distance", "Distance", cad_ed_measured_distance(sess));
                break;
            case 'x':
                cad_ed_sketch_apply_dimension(editor, sess, "horizontal_distance", "Horizontal distance",
                                              cad_ed_measured_distance(sess));
                break;
            case 'z':
                cad_ed_sketch_apply_dimension(editor, sess, "vertical_distance", "Vertical distance",
                                              cad_ed_measured_distance(sess));
                break;
            case 'a': cad_ed_sketch_apply_dimension(editor, sess, "angle", "Angle (radians)", 0.0); break;
            case 'r': cad_ed_sketch_apply_dimension(editor, sess, "radius", "Radius", cad_ed_measured_radius(sess)); break;
            case 'm':
                cad_ed_sketch_apply_dimension(editor, sess, "diameter", "Diameter", 2.0 * cad_ed_measured_radius(sess));
                break;

            // --- Everything else ------------------------------------------
            case 'f':
                // Anchor or release the selected points.
                for (size_t i = 0; i < sess->selected_points.len; i++) {
                    const CadSketchId id = sess->selected_points.items[i];
                    const CadSketchPoint *point = cad_sketch_get_point(&sess->sketch, id);
                    editor_cad_sketch_set_point_fixed(editor, sess->buffer_id, id, point != NULL && !point->fixed);
                }
                break;
            case 'k':
                for (size_t i = 0; i < sess->selected_entities.len; i++) {
                    const CadSketchId id = sess->selected_entities.items[i];
                    const CadSketchEntity *entity = cad_sketch_get_entity(&sess->sketch, id);
                    editor_cad_sketch_set_construction(editor, sess->buffer_id, id,
                                                       entity != NULL && !entity->construction);
                }
                break;
            case 'K':
                // New geometry is construction from here on.
                sess->construction = !sess->construction;
                cad_ed_status_cstr(editor, sess->construction ? "placing construction geometry" : "placing normal geometry");
                break;
            case 's': editor_cad_sketch_solve(editor, sess->buffer_id); break;
            case 'F': editor_cad_sketch_fit_view(editor, sess->buffer_id); break;
            case 'G':
                sess->snap = !sess->snap;
                cad_ed_status_cstr(editor, sess->snap ? "grid snap on" : "grid snap off");
                break;
            case 'C': sess->show_constraints = !sess->show_constraints; break;
            case '+':
            case '=': sess->pixels_per_unit = cad_ed_mind(4000.0, sess->pixels_per_unit * 1.25); break;
            case '-': sess->pixels_per_unit = cad_ed_maxd(0.5, sess->pixels_per_unit / 1.25); break;
            case 'q': editor->mode_ = EDITOR_MODE_NORMAL; return;
            default: break;
        }
        cp = gfx_get_char_pressed();
    }
}

// =====================================================================
// The CAD part pane (plans/CAD_FEM_PLAN.md Part F.5)
// =====================================================================

// The model and bodies a session currently stands for: the feature tree's
// output for a part built here, the imported geometry for one read from a
// file that carries no tree.
static const CadModel *cad_ed_model_of(const CadSession *sess, const CadEntityIds **bodies) {
    if (sess->from_import) {
        *bodies = &sess->imported_bodies;
        return &sess->imported;
    }
    *bodies = &sess->document.tree.bodies;
    return &sess->document.tree.model;
}

static CadFeatureCombine cad_ed_combine_from_name(StrView name) {
    if (sv_eq_cstr(name, "add")) return CAD_COMBINE_ADD;
    if (sv_eq_cstr(name, "cut")) return CAD_COMBINE_CUT;
    if (sv_eq_cstr(name, "intersect")) return CAD_COMBINE_INTERSECT;
    return CAD_COMBINE_NEW_BODY;
}

int editor_cad_new(EditorState *editor) {
    const int buffer_id = cad_ed_new_buffer(editor);
    cad_ed_store(&editor->cad_sessions_, buffer_id, cad_ed_cad_session_new(buffer_id), cad_ed_free_cad_any);
    cad_ed_show(editor, buffer_id, EDITOR_MODE_CAD);
    str_clear(&editor->status_message_);
    return buffer_id;
}

void editor_cad_resize_viewport(EditorState *editor, int buffer_id, int w, int h) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) return;
    sess->viewport_w = w;
    sess->viewport_h = h;
}

// `error` after "E: <path>: " on the status line.
static void cad_ed_path_error(EditorState *editor, StrView path, StrView error) {
    Str msg = STR_INIT;
    str_append_cstr(&msg, "E: ");
    str_append(&msg, path);
    str_append_cstr(&msg, ": ");
    str_append(&msg, error);
    cad_ed_status(editor, str_view(&msg));
    str_free(&msg);
}

// The lower-case text after the last '.', or "" without one.
static void cad_ed_lower_extension(StrView path, Str *out) {
    str_clear(out);
    const size_t dot = sv_rfind_char(path, '.');
    if (dot == SV_NPOS || dot >= path.len) return;
    str_append(out, sv_tail(path, dot + 1));
    str_ascii_lower(out);
}

// A .mepcad read into `doc` the way HEAD's ReadCadDocument did: the parsed
// tree is replayed through AddSketch/AddFeature, keeping each sketch's
// suppression.
static bool cad_ed_read_document(StrView text, CadDoc *doc, Str *error) {
    CadDoc parsed;
    cad_doc_init(&parsed);
    const bool ok = cad_doc_read(text, &parsed, error);
    cad_doc_free(doc);
    cad_doc_init(doc);
    str_set(&doc->title, str_view(&parsed.title));
    str_set(&doc->notes, str_view(&parsed.notes));
    for (size_t i = 0; i < parsed.tree.features.len; i++) {
        const CadFeature *f = &parsed.tree.features.items[i];
        if (f->kind == CAD_FEATURE_SKETCH) {
            const int id = cad_feature_tree_add_sketch(&doc->tree, &f->sketch_geometry, str_view(&f->name));
            cad_feature_tree_get_mutable(&doc->tree, id)->suppressed = f->suppressed;
        } else {
            cad_feature_tree_add_feature(&doc->tree, f);
        }
    }
    cad_doc_free(&parsed);
    return ok;
}

bool editor_cad_open(EditorState *editor, StrView path_view) {
    Str path = str_from(path_view);
    Str text = STR_INIT;
    if (!cad_ed_read_file(&path, &text)) {
        Str msg = STR_INIT;
        str_append_cstr(&msg, "E212: can't open ");
        str_append(&msg, path_view);
        cad_ed_status(editor, str_view(&msg));
        str_free(&msg);
        str_free(&path);
        return false;
    }
    Str extension = STR_INIT;
    cad_ed_lower_extension(path_view, &extension);
    const StrView ext = str_view(&extension);

    CadSession *sess = cad_ed_cad_session_new(0);
    bool ok = true;
    if (sv_eq_cstr(ext, "mepcad")) {
        Str error = STR_INIT;
        if (!cad_ed_read_document(str_view(&text), &sess->document, &error)) {
            cad_ed_path_error(editor, path_view, str_view(&error));
            ok = false;
        }
        str_free(&error);
    } else if (sv_eq_cstr(ext, "step") || sv_eq_cstr(ext, "stp")) {
        CadStepReadReport report;
        cad_step_read_report_init(&report);
        const CadStepReadOptions options = CAD_STEP_READ_OPTIONS_INIT;
        if (!cad_read_step_text(str_view(&text), &sess->imported, &report, &options)) {
            cad_ed_path_error(editor, path_view, str_view(&report.error));
            ok = false;
        } else {
            cad_ed_set_bodies(&sess->imported_bodies, &report.bodies);
            sess->from_import = true;
            // What the file said that this reader could not build is worth
            // a line: a part that came in with four hundred faces missing
            // should not look like a part that came in whole.
            if (report.unsupported.len > 0) {
                str_append_cstr(&sess->message, "not read: ");
                for (size_t i = 0; i < report.unsupported.len; i++) {
                    if (i > 0) str_append_cstr(&sess->message, ", ");
                    str_append(&sess->message, str_view(&report.unsupported.items[i].type));
                    str_appendf(&sess->message, " x%d", report.unsupported.items[i].count);
                }
            }
        }
        cad_step_read_report_free(&report);
    } else if (sv_eq_cstr(ext, "iges") || sv_eq_cstr(ext, "igs")) {
        CadIgesReadReport report;
        cad_iges_read_report_init(&report);
        if (!cad_read_iges_text(str_view(&text), &sess->imported, &report)) {
            cad_ed_path_error(editor, path_view, str_view(&report.error));
            ok = false;
        } else {
            cad_ed_set_bodies(&sess->imported_bodies, &report.bodies);
            sess->from_import = true;
        }
        cad_iges_read_report_free(&report);
    } else {
        cad_ed_path_error(editor, path_view, sv_from_cstr("not a CAD file this build reads"));
        ok = false;
    }
    str_free(&extension);
    str_free(&text);
    if (!ok) {
        cad_ed_free_cad_session(sess);
        str_free(&path);
        return false;
    }

    const int buffer_id = cad_ed_new_buffer(editor);
    sess->buffer_id = buffer_id;
    str_set(&sess->source_path, path_view);
    cad_ed_store(&editor->cad_sessions_, buffer_id, sess, cad_ed_free_cad_any);
    editor_cad_host_set_buffer_filename(editor, buffer_id, path_view);
    cad_ed_show(editor, buffer_id, EDITOR_MODE_CAD);
    editor_cad_rebuild(editor, buffer_id);
    editor_cad_frame_all(editor, buffer_id);
    editor_cad_summary(editor, buffer_id, &editor->status_message_);
    str_free(&path);
    return true;
}

// "E212: can't write <path>" on the status line.
static void cad_ed_cant_write(EditorState *editor, StrView path) {
    Str msg = STR_INIT;
    str_append_cstr(&msg, "E212: can't write ");
    str_append(&msg, path);
    cad_ed_status(editor, str_view(&msg));
    str_free(&msg);
}

bool editor_cad_save(EditorState *editor, int buffer_id, StrView path) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) return false;
    if (sess->from_import) {
        // There is no tree to save. Saying so is better than writing an
        // empty document over the file the part came from.
        cad_ed_status_cstr(editor,
                           "E: this part was imported, so it has no feature tree to save; export it instead");
        return false;
    }
    Str text = STR_INIT;
    cad_doc_write(&sess->document, &text);
    const bool opened = cad_ed_write_file(path, str_view(&text));
    str_free(&text);
    if (!opened) {
        cad_ed_cant_write(editor, path);
        return false;
    }
    str_set(&sess->source_path, path);
    editor_cad_host_set_buffer_filename(editor, buffer_id, path);
    editor_cad_host_set_buffer_modified(editor, buffer_id, false);
    Str msg = STR_INIT;
    str_push(&msg, '"');
    str_append(&msg, path);
    str_append_cstr(&msg, "\" written");
    cad_ed_status(editor, str_view(&msg));
    str_free(&msg);
    return true;
}

bool editor_cad_rebuild(EditorState *editor, int buffer_id) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) return false;
    sess->failed_features.len = 0;
    sess->tessellation_valid = false;
    cad_tessellation_mesh_free(&sess->tessellation);
    cad_tessellation_mesh_init(&sess->tessellation);
    sess->volume = 0.0;
    sess->triangle_count = 0;
    ++sess->generation;

    bool ok = true;
    if (!sess->from_import) {
        Str error = STR_INIT;
        ok = cad_feature_tree_rebuild(&sess->document.tree, &error);
        if (ok) {
            str_clear(&sess->message);
        } else {
            str_set(&sess->message, str_view(&error));
        }
        str_free(&error);
        for (size_t i = 0; i < sess->document.tree.features.len; i++) {
            const int id = sess->document.tree.features.items[i].id;
            const CadFeatureResult *result = cad_feature_tree_result_of(&sess->document.tree, id);
            if (result != NULL && !result->ok) array_push(&sess->failed_features, id);
        }
    }

    const CadEntityIds *bodies = NULL;
    const CadModel *model = cad_ed_model_of(sess, &bodies);
    const CadTessellationOptions options = CAD_TESSELLATION_OPTIONS_INIT;
    for (size_t i = 0; i < bodies->len; i++) {
        CadTessellationMesh one;
        cad_tessellation_mesh_init(&one);
        Str error = STR_INIT;
        if (!cad_tessellate_body(model, bodies->items[i], &options, &one, &error)) {
            str_set(&sess->message, str_view(&error));
            ok = false;
        } else {
            cad_tessellation_mesh_append(&sess->tessellation, &one);
            sess->volume += cad_tessellation_mesh_signed_volume(&one);
        }
        str_free(&error);
        cad_tessellation_mesh_free(&one);
    }
    sess->triangle_count = cad_tessellation_mesh_triangle_count(&sess->tessellation);
    sess->tessellation_valid = sess->triangle_count > 0;
    return ok;
}

int editor_cad_add_sketch_from(EditorState *editor, int buffer_id, int sketch_buffer_id, StrView name) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    const CadSketchSession *source = editor_cad_sketch_find(editor, sketch_buffer_id);
    if (sess == NULL || source == NULL || sess->from_import) return -1;
    // By value: a feature tree is a document, and a rebuild must not depend
    // on a buffer that may since have been closed.
    const int id = cad_feature_tree_add_sketch(&sess->document.tree, &source->sketch, name);
    editor_cad_rebuild(editor, buffer_id);
    return id;
}

static int cad_ed_add_feature(EditorState *editor, CadSession *sess, CadFeature *feature) {
    const int id = cad_feature_tree_add_feature(&sess->document.tree, feature);
    cad_feature_free(feature);
    editor_cad_rebuild(editor, sess->buffer_id);
    return id;
}

int editor_cad_add_extrude(EditorState *editor, int buffer_id, int sketch_feature, double distance, StrView combine,
                           StrView name) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL || sess->from_import) return -1;
    CadFeature feature;
    cad_feature_init(&feature);
    feature.kind = CAD_FEATURE_EXTRUDE;
    str_set(&feature.name, name.len == 0 ? sv_from_cstr("extrude") : name);
    feature.sketch = sketch_feature;
    feature.distance = distance;
    feature.combine = cad_ed_combine_from_name(combine);
    return cad_ed_add_feature(editor, sess, &feature);
}

int editor_cad_add_revolve(EditorState *editor, int buffer_id, int sketch_feature, int axis_entity, double angle,
                           StrView combine, StrView name) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL || sess->from_import) return -1;
    CadFeature feature;
    cad_feature_init(&feature);
    feature.kind = CAD_FEATURE_REVOLVE;
    str_set(&feature.name, name.len == 0 ? sv_from_cstr("revolve") : name);
    feature.sketch = sketch_feature;
    feature.axis_entity = axis_entity;
    feature.angle = angle;
    feature.combine = cad_ed_combine_from_name(combine);
    return cad_ed_add_feature(editor, sess, &feature);
}

bool editor_cad_set_feature_number(EditorState *editor, int buffer_id, int feature, StrView field, double value) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL || sess->from_import) return false;
    // Handing out the feature marks it (and what follows) dirty, as HEAD's
    // GetMutable did, before the field is even looked at.
    CadFeature *target = cad_feature_tree_get_mutable(&sess->document.tree, feature);
    if (target == NULL) return false;
    if (sv_eq_cstr(field, "distance")) {
        target->distance = value;
    } else if (sv_eq_cstr(field, "angle")) {
        target->angle = value;
    } else if (sv_eq_cstr(field, "twist")) {
        target->twist = value;
    } else if (sv_eq_cstr(field, "end_scale")) {
        target->end_scale = value;
    } else if (sv_eq_cstr(field, "profile")) {
        target->profile_index = (int)value;
    } else {
        return false;
    }
    editor_cad_host_set_buffer_modified(editor, buffer_id, true);
    editor_cad_rebuild(editor, buffer_id);
    return true;
}

bool editor_cad_suppress_feature(EditorState *editor, int buffer_id, int feature, bool suppressed) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL || sess->from_import) return false;
    CadFeature *target = cad_feature_tree_get_mutable(&sess->document.tree, feature);
    if (target == NULL) return false;
    target->suppressed = suppressed;
    editor_cad_host_set_buffer_modified(editor, buffer_id, true);
    editor_cad_rebuild(editor, buffer_id);
    return true;
}

bool editor_cad_remove_feature(EditorState *editor, int buffer_id, int feature) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL || sess->from_import) return false;
    if (!cad_feature_tree_remove_feature(&sess->document.tree, feature)) return false;
    if (sess->selected_feature == feature) sess->selected_feature = -1;
    editor_cad_host_set_buffer_modified(editor, buffer_id, true);
    editor_cad_rebuild(editor, buffer_id);
    return true;
}

bool editor_cad_select_feature(EditorState *editor, int buffer_id, int feature) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) return false;
    if (feature >= 0 && cad_feature_tree_get(&sess->document.tree, feature) == NULL) return false;
    sess->selected_feature = feature;
    return true;
}

// "E: <error>" on the status line.
static void cad_ed_error(EditorState *editor, StrView error) {
    Str msg = STR_INIT;
    str_append_cstr(&msg, "E: ");
    str_append(&msg, error);
    cad_ed_status(editor, str_view(&msg));
    str_free(&msg);
}

bool editor_cad_export(EditorState *editor, int buffer_id, StrView format, StrView path) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) return false;
    const CadEntityIds *bodies = NULL;
    const CadModel *model = cad_ed_model_of(sess, &bodies);
    Str text = STR_INIT;
    Str error = STR_INIT;
    bool ok = true;
    if (sv_eq_cstr(format, "mepcad")) {
        if (sess->from_import) {
            cad_ed_status_cstr(editor, "E: an imported part has no feature tree to write");
            ok = false;
        } else {
            cad_doc_write(&sess->document, &text);
        }
    } else if (sv_eq_cstr(format, "step")) {
        const CadStepWriteOptions options = cad_step_write_options_default();
        if (!cad_write_step_shapes(model, bodies->items, bodies->len, &text, &error, &options)) {
            cad_ed_error(editor, str_view(&error));
            ok = false;
        }
    } else if (sv_eq_cstr(format, "stl") || sv_eq_cstr(format, "obj") || sv_eq_cstr(format, "gltf")) {
        const CadTessellationOptions tessellation = CAD_TESSELLATION_OPTIONS_INIT;
        CadMeshExportOptions options;
        options.tessellation = tessellation;
        options.name = sess->document.title.len == 0 ? sv_from_cstr("part") : str_view(&sess->document.title);
        options.ascii_stl = false;
        const bool written =
            sv_eq_cstr(format, "stl")   ? cad_write_stl(model, bodies->items, bodies->len, &text, &error, &options)
            : sv_eq_cstr(format, "obj") ? cad_write_obj(model, bodies->items, bodies->len, &text, &error, &options)
                                        : cad_write_gltf(model, bodies->items, bodies->len, &text, &error, &options);
        if (!written) {
            cad_ed_error(editor, str_view(&error));
            ok = false;
        }
    } else if (sv_eq_cstr(format, "svg")) {
        CadDrawingViewOptions options = CAD_DRAWING_VIEW_OPTIONS_INIT;
        // The direction the pane is looking, so what gets written is what
        // is on screen rather than a fixed front view.
        options.direction = cad_ed_forward(sess->camera_yaw, sess->camera_pitch);
        CadDrawingView view;
        cad_drawing_view_init(&view);
        if (!cad_make_drawing_view(model, bodies->items, bodies->len, &options, &view, &error)) {
            cad_ed_error(editor, str_view(&error));
            ok = false;
        } else {
            Str svg = cad_drawing_view_to_svg(&view, 210.0, 10.0);
            str_free(&text);
            text = svg;
        }
        cad_drawing_view_free(&view);
    } else {
        Str msg = STR_INIT;
        str_append_cstr(&msg, "E: unknown export format '");
        str_append(&msg, format);
        str_append_cstr(&msg, "' (step, stl, obj, gltf, svg, mepcad)");
        cad_ed_status(editor, str_view(&msg));
        str_free(&msg);
        ok = false;
    }
    str_free(&error);
    if (!ok) {
        str_free(&text);
        return false;
    }
    const bool opened = cad_ed_write_file(path, str_view(&text));
    str_free(&text);
    if (!opened) {
        cad_ed_cant_write(editor, path);
        return false;
    }
    Str msg = STR_INIT;
    str_push(&msg, '"');
    str_append(&msg, path);
    str_append_cstr(&msg, "\" written (");
    str_append(&msg, format);
    str_push(&msg, ')');
    cad_ed_status(editor, str_view(&msg));
    str_free(&msg);
    return true;
}

void editor_cad_set_view(EditorState *editor, int buffer_id, StrView view) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) return;
    if (sv_eq_cstr(view, "wireframe")) {
        sess->view = EDITOR_CAD_VIEW_WIREFRAME;
    } else if (sv_eq_cstr(view, "drawing")) {
        sess->view = EDITOR_CAD_VIEW_DRAWING;
    } else {
        sess->view = EDITOR_CAD_VIEW_SHADED;
    }
}

void editor_cad_orbit(EditorState *editor, int buffer_id, float yaw_delta, float pitch_delta) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) return;
    cad_ed_orbit(&sess->camera_yaw, &sess->camera_pitch, yaw_delta, pitch_delta);
}

void editor_cad_pan(EditorState *editor, int buffer_id, float dx, float dy) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) return;
    cad_ed_pan(&sess->camera_target, sess->camera_yaw, sess->camera_pitch, sess->camera_distance, dx, dy);
}

void editor_cad_zoom(EditorState *editor, int buffer_id, float factor) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL || !(factor > 0.0f)) return;
    sess->camera_distance /= factor;
    if (sess->camera_distance < 1e-3f) sess->camera_distance = 1e-3f;
    if (sess->camera_distance > 1e6f) sess->camera_distance = 1e6f;
}

void editor_cad_frame_all(EditorState *editor, int buffer_id) {
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) return;
    if (!sess->tessellation_valid) editor_cad_rebuild(editor, buffer_id);
    CadBox3 extent = cad_box3_empty();
    for (size_t i = 0; i < sess->tessellation.positions.len; i++) cad_box3_expand(&extent, sess->tessellation.positions.items[i]);
    if (cad_box3_is_empty(&extent)) {
        sess->camera_target.x = sess->camera_target.y = sess->camera_target.z = 0.0f;
        sess->camera_distance = 10.0f;
        sess->view_fitted = true;
        return;
    }
    const CadVec3 centre = cad_v3(cad_interval_mid(extent.x), cad_interval_mid(extent.y), cad_interval_mid(extent.z));
    sess->camera_target.x = (float)centre.x;
    sess->camera_target.y = (float)centre.y;
    sess->camera_target.z = (float)centre.z;
    // std::max({...}): the first largest.
    double size = cad_interval_width(extent.x);
    if (size < cad_interval_width(extent.y)) size = cad_interval_width(extent.y);
    if (size < cad_interval_width(extent.z)) size = cad_interval_width(extent.z);
    if (size < 1e-6) size = 1e-6;
    sess->camera_distance = (float)(size * 2.2);
    sess->view_fitted = true;
}

void editor_cad_summary(const EditorState *editor, int buffer_id, Str *out) {
    str_clear(out);
    const CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) return;
    const size_t bodies = sess->from_import ? sess->imported_bodies.len : sess->document.tree.bodies.len;
    char buffer[256];
    if (sess->from_import) {
        snprintf(buffer, sizeof buffer, "imported: %d bod%s, %d triangles, volume %.4f", (int)bodies,
                 bodies == 1 ? "y" : "ies", sess->triangle_count, sess->volume);
    } else {
        const size_t features = sess->document.tree.features.len;
        snprintf(buffer, sizeof buffer, "%d feature%s, %d bod%s, %d triangles, volume %.4f%s", (int)features,
                 features == 1 ? "" : "s", (int)bodies, bodies == 1 ? "y" : "ies", sess->triangle_count, sess->volume,
                 sess->failed_features.len == 0 ? "" : "  [FAILED]");
    }
    str_append_cstr(out, buffer);
}

// Keys in Mode::Cad: every one calls exactly one editor_cad_* function,
// so there is nothing the keyboard can do that a script cannot.
void editor_cad_handle_input(EditorState *editor) {
    const int buffer_id = editor_cad_host_current_buffer(editor);
    CadSession *sess = editor_cad_find(editor, buffer_id);
    if (sess == NULL) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    const bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    const float step = shift ? 15.0f : 5.0f;

    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    // Orbit with the arrows, which is the same idiom Mode::Model3D uses.
    if (gfx_is_key_pressed(GFX_KEY_LEFT)) editor_cad_orbit(editor, buffer_id, -step, 0.0f);
    if (gfx_is_key_pressed(GFX_KEY_RIGHT)) editor_cad_orbit(editor, buffer_id, step, 0.0f);
    if (gfx_is_key_pressed(GFX_KEY_UP)) editor_cad_orbit(editor, buffer_id, 0.0f, step);
    if (gfx_is_key_pressed(GFX_KEY_DOWN)) editor_cad_orbit(editor, buffer_id, 0.0f, -step);
    if (gfx_is_key_pressed(GFX_KEY_EQUAL)) editor_cad_zoom(editor, buffer_id, 1.2f);
    if (gfx_is_key_pressed(GFX_KEY_MINUS)) editor_cad_zoom(editor, buffer_id, 1.0f / 1.2f);
    if (gfx_is_key_pressed(GFX_KEY_F)) editor_cad_frame_all(editor, buffer_id);
    if (gfx_is_key_pressed(GFX_KEY_R)) {
        editor_cad_rebuild(editor, buffer_id);
        editor_cad_summary(editor, buffer_id, &editor->status_message_);
    }
    // Walk the feature tree with j and k, because that is how everything
    // else in this editor moves down a list.
    const CadFeatures *features = &sess->document.tree.features;
    if (features->len > 0 && (gfx_is_key_pressed(GFX_KEY_J) || gfx_is_key_pressed(GFX_KEY_K))) {
        int at = -1;
        for (size_t i = 0; i < features->len; i++)
            if (features->items[i].id == sess->selected_feature) at = (int)i;
        if (gfx_is_key_pressed(GFX_KEY_J)) {
            at = at + 1 >= (int)features->len ? 0 : at + 1;
        } else {
            at = at <= 0 ? (int)features->len - 1 : at - 1;
        }
        editor_cad_select_feature(editor, buffer_id, features->items[(size_t)at].id);
    }
    if (gfx_is_key_pressed(GFX_KEY_S) && sess->selected_feature >= 0) {
        const CadFeature *feature = cad_feature_tree_get(&sess->document.tree, sess->selected_feature);
        if (feature != NULL) {
            editor_cad_suppress_feature(editor, buffer_id, sess->selected_feature, !feature->suppressed);
            editor_cad_summary(editor, buffer_id, &editor->status_message_);
        }
    }
    if (gfx_is_key_pressed(GFX_KEY_W)) {
        editor_cad_set_view(editor, buffer_id,
                            sv_from_cstr(sess->view == EDITOR_CAD_VIEW_SHADED ? "wireframe" : "shaded"));
    }
}

// =====================================================================
// The viewer (plans/CAD_FEM_PLAN.md Part L)
// =====================================================================
//
// Every function here is one a script can call and one the pane calls:
// there is nothing the mouse or the timeline can do that `view.*` cannot.

// `%` IS THE WHOLE POINT OF TYPING IT: you are editing a viewer script and
// you want a viewer for *this*. Nothing else in this editor expands `%` in
// an ex command, so it is done here rather than in the command parser.
void editor_cad_viewer_script_argument(const EditorState *editor, StrView args, Str *out) {
    if (!sv_eq_cstr(args, "%")) {
        str_set(out, args);
        return;
    }
    editor_cad_host_current_filename(editor, out);
}

int editor_cad_viewer_new(EditorState *editor) {
    const int buffer_id = cad_ed_new_buffer(editor);
    cad_ed_store(&editor->viewer_sessions_, buffer_id, cad_ed_viewer_session_new(buffer_id), cad_ed_free_viewer_any);
    cad_ed_show(editor, buffer_id, EDITOR_MODE_VIEWER);
    str_clear(&editor->status_message_);
    return buffer_id;
}

void editor_cad_viewer_resize_viewport(EditorState *editor, int buffer_id, int w, int h) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) return;
    sess->viewport_w = w;
    sess->viewport_h = h;
}

void editor_cad_viewer_orbit(EditorState *editor, int buffer_id, float yaw_delta, float pitch_delta) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) return;
    cad_ed_orbit(&sess->camera_yaw, &sess->camera_pitch, yaw_delta, pitch_delta);
}

void editor_cad_viewer_zoom(EditorState *editor, int buffer_id, float factor) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL || !(factor > 0.0f)) return;
    sess->camera_distance /= factor;
    if (sess->camera_distance < 1e-4f) sess->camera_distance = 1e-4f;
    if (sess->camera_distance > 1e7f) sess->camera_distance = 1e7f;
}

void editor_cad_viewer_pan(EditorState *editor, int buffer_id, float dx, float dy) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) return;
    cad_ed_pan(&sess->camera_target, sess->camera_yaw, sess->camera_pitch, sess->camera_distance, dx, dy);
}

void editor_cad_viewer_frame_all(EditorState *editor, int buffer_id) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) return;
    CadVec3 low = cad_v3(0.0, 0.0, 0.0);
    CadVec3 high = cad_v3(0.0, 0.0, 0.0);
    if (!view_scene_bounds(&sess->scene, &low, &high)) {
        // Nothing in the scene: leave the camera where the user left it,
        // because a script that briefly clears its scene should not also
        // reset the view.
        sess->view_fitted = true;
        return;
    }
    if (!sess->camera_target_pinned) {
        const CadVec3 centre = cad_v3_scale(cad_v3_add(low, high), 0.5);
        sess->camera_target.x = (float)centre.x;
        sess->camera_target.y = (float)centre.y;
        sess->camera_target.z = (float)centre.z;
    }
    if (!sess->camera_distance_pinned) {
        const CadVec3 span = cad_v3_sub(high, low);
        const double radius = 0.5 * sqrt(cad_v3_dot(span, span));
        sess->camera_distance = (float)(radius > 0.0 ? radius * 2.6 : 1.0);
    }
    sess->view_fitted = true;
}

void editor_cad_viewer_set_time_range(EditorState *editor, int buffer_id, double from, double to) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) return;
    if (!(to > from)) to = from + 1.0;
    sess->time_from = from;
    sess->time_to = to;
    sess->time = cad_ed_clampd(sess->time, from, to);
}

void editor_cad_viewer_set_time(EditorState *editor, int buffer_id, double time) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) return;
    sess->time = cad_ed_clampd(time, sess->time_from, sess->time_to);
    // THE CALLBACK IS WHAT MAKES THE SLIDER MEAN ANYTHING. Without it the
    // time is a number nothing reads.
    LuaEnvState *lua = editor_cad_host_lua(editor);
    if (sess->on_frame_ref < 0 || lua == NULL) return;
    if (sess->running) return;  // no re-entry: on_frame must not move the time
    sess->running = true;
    const int was_running = editor->viewer_running_;
    editor->viewer_running_ = buffer_id;
    // The scene is rebuilt from scratch each frame, which is the contract
    // that lets a callback be written as "what is here now".
    view_scene_clear(&sess->scene);
    Str error = STR_INIT;
    const bool ok = lua_env_call_ref_with_number(lua, sess->on_frame_ref, sess->time, &error);
    // Found again: the callback may have created or closed viewers.
    ViewerSession *again = editor_cad_viewer_find(editor, buffer_id);
    if (again != NULL) {
        again->running = false;
        if (ok) {
            str_clear(&again->message);
        } else {
            str_set(&again->message, sv_from_cstr("on_frame: "));
            str_append(&again->message, str_view(&error));
        }
        ++again->generation;
    }
    str_free(&error);
    editor->viewer_running_ = was_running;
}

void editor_cad_viewer_play(EditorState *editor, int buffer_id, bool playing) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess != NULL) sess->playing = playing;
}

void editor_cad_viewer_tick(EditorState *editor, int buffer_id, double seconds) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL || !sess->playing) return;
    const double span = sess->time_to - sess->time_from;
    double next = sess->time + seconds * sess->play_rate;
    if (next > sess->time_to) {
        if (sess->loop && span > 0.0) {
            next = sess->time_from + fmod(next - sess->time_from, span);
        } else {
            next = sess->time_to;
            sess->playing = false;
        }
    }
    editor_cad_viewer_set_time(editor, buffer_id, next);
}

void editor_cad_viewer_bind_script(EditorState *editor, int buffer_id, StrView path) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) return;
    str_set(&sess->script_path, path);
}

bool editor_cad_viewer_run_script(EditorState *editor, int buffer_id) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    LuaEnvState *lua = editor_cad_host_lua(editor);
    if (sess == NULL || sess->script_path.len == 0 || lua == NULL) return false;
    // THE CALLBACK IS DROPPED BEFORE THE SCRIPT RUNS AGAIN, so that a script
    // edited to remove its on_frame stops animating.
    if (sess->on_frame_ref >= 0) {
        lua_env_unref(lua, sess->on_frame_ref);
        sess->on_frame_ref = -1;
    }
    view_scene_clear(&sess->scene);
    Str path = str_from(str_view(&sess->script_path));
    const int was_running = editor->viewer_running_;
    editor->viewer_running_ = buffer_id;
    const bool ok = lua_env_do_file(lua, str_cstr(&path));
    editor->viewer_running_ = was_running;
    sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) {
        str_free(&path);
        return false;
    }
    ++sess->generation;
    if (ok) {
        str_clear(&sess->message);
    } else {
        str_set(&sess->message, sv_from_cstr("the script did not run: "));
        str_append(&sess->message, str_view(&path));
    }
    str_free(&path);
    // A script that declared a callback gets it called once, so that
    // opening a viewer shows something without anyone touching the slider.
    if (ok && sess->on_frame_ref >= 0) editor_cad_viewer_set_time(editor, buffer_id, sess->time);
    sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess != NULL && !sess->view_fitted) editor_cad_viewer_frame_all(editor, buffer_id);
    return ok;
}

static int cad_ed_int_cmp(const void *a, const void *b) {
    const int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}

int editor_cad_viewer_script_saved(EditorState *editor, StrView path) {
    CadInts to_run = {NULL, 0, 0};
    for (size_t i = 0; i < editor_cad_viewer_count(editor); i++) {
        const ViewerSession *sess = editor_cad_viewer_at(editor, i);
        if (sv_eq(str_view(&sess->script_path), path)) array_push(&to_run, sess->buffer_id);
    }
    // Ascending buffer id (HEAD's unordered_map order was unspecified).
    if (to_run.len > 1) qsort(to_run.items, to_run.len, sizeof *to_run.items, cad_ed_int_cmp);
    for (size_t i = 0; i < to_run.len; i++) editor_cad_viewer_run_script(editor, to_run.items[i]);
    const int count = (int)to_run.len;
    array_free(&to_run);
    return count;
}

void editor_cad_viewer_clear(EditorState *editor, int buffer_id) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) return;
    view_scene_clear(&sess->scene);
    ++sess->generation;
}

ViewScene *editor_cad_viewer_scene(EditorState *editor, int buffer_id) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    return sess == NULL ? NULL : &sess->scene;
}

void editor_cad_viewer_scene_changed(EditorState *editor, int buffer_id) {
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess != NULL) ++sess->generation;
}

void editor_cad_viewer_summary(const EditorState *editor, int buffer_id, Str *out) {
    str_clear(out);
    const ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) {
        str_append_cstr(out, "no viewer");
        return;
    }
    const size_t items = sess->scene.items.len;
    str_appendf(out, "%zu item%s, %d triangles", items, items == 1 ? "" : "s", view_scene_triangle_count(&sess->scene));
    if (sess->on_frame_ref >= 0) {
        char buffer[96];
        snprintf(buffer, sizeof buffer, ", t = %.4g in [%.4g, %.4g]", sess->time, sess->time_from, sess->time_to);
        str_append_cstr(out, buffer);
    }
    if (sess->script_path.len > 0) {
        const StrView script = str_view(&sess->script_path);
        const size_t slash = sv_rfind_char(script, '/');
        str_append_cstr(out, ", ");
        str_append(out, slash == SV_NPOS || slash >= script.len ? script : sv_tail(script, slash + 1));
    }
    if (sess->message.len > 0) {
        str_append_cstr(out, " -- ");
        str_append(out, str_view(&sess->message));
    }
}

// Keys in Mode::Viewer: every one calls exactly one editor_cad_viewer_*
// function, so the keyboard, the mouse, the slider and a script are four
// ways of asking for the same operation.
void editor_cad_viewer_handle_input(EditorState *editor) {
    const int buffer_id = editor_cad_host_current_buffer(editor);
    ViewerSession *sess = editor_cad_viewer_find(editor, buffer_id);
    if (sess == NULL) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    const bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    const float step = shift ? 15.0f : 5.0f;

    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    // Shift turns the arrows from an orbit into a pan, which is the same
    // relationship the mouse has between a plain drag and a shifted one.
    if (gfx_is_key_pressed(GFX_KEY_LEFT)) {
        if (shift) {
            editor_cad_viewer_pan(editor, buffer_id, 0.05f, 0.0f);
        } else {
            editor_cad_viewer_orbit(editor, buffer_id, -step, 0.0f);
        }
    }
    if (gfx_is_key_pressed(GFX_KEY_RIGHT)) {
        if (shift) {
            editor_cad_viewer_pan(editor, buffer_id, -0.05f, 0.0f);
        } else {
            editor_cad_viewer_orbit(editor, buffer_id, step, 0.0f);
        }
    }
    if (gfx_is_key_pressed(GFX_KEY_UP)) {
        if (shift) {
            editor_cad_viewer_pan(editor, buffer_id, 0.0f, 0.05f);
        } else {
            editor_cad_viewer_orbit(editor, buffer_id, 0.0f, step);
        }
    }
    if (gfx_is_key_pressed(GFX_KEY_DOWN)) {
        if (shift) {
            editor_cad_viewer_pan(editor, buffer_id, 0.0f, -0.05f);
        } else {
            editor_cad_viewer_orbit(editor, buffer_id, 0.0f, -step);
        }
    }
    if (gfx_is_key_pressed(GFX_KEY_EQUAL)) editor_cad_viewer_zoom(editor, buffer_id, 1.2f);
    if (gfx_is_key_pressed(GFX_KEY_MINUS)) editor_cad_viewer_zoom(editor, buffer_id, 1.0f / 1.2f);
    if (gfx_is_key_pressed(GFX_KEY_F)) editor_cad_viewer_frame_all(editor, buffer_id);
    if (gfx_is_key_pressed(GFX_KEY_R)) {
        editor_cad_viewer_run_script(editor, buffer_id);
        editor_cad_viewer_summary(editor, buffer_id, &editor->status_message_);
    }
    // `p` plays and pauses (gfx has no space *key*; nothing needed one).
    if (gfx_is_key_pressed(GFX_KEY_P)) editor_cad_viewer_play(editor, buffer_id, !sess->playing);
    // A step of a fiftieth of the range, so the two brackets walk the
    // whole of it in about the time a play takes.
    const double nudge = (sess->time_to - sess->time_from) / 50.0;
    if (gfx_is_key_pressed(GFX_KEY_LEFT_BRACKET)) editor_cad_viewer_set_time(editor, buffer_id, sess->time - nudge);
    if (gfx_is_key_pressed(GFX_KEY_RIGHT_BRACKET)) editor_cad_viewer_set_time(editor, buffer_id, sess->time + nudge);
    if (gfx_is_key_pressed(GFX_KEY_L)) {
        ViewerSession *again = editor_cad_viewer_find(editor, buffer_id);
        if (again != NULL) again->show_legend = !again->show_legend;
    }
    if (gfx_is_key_pressed(GFX_KEY_W)) {
        ViewerSession *again = editor_cad_viewer_find(editor, buffer_id);
        if (again != NULL) again->show_mesh_lines = !again->show_mesh_lines;
    }
}
