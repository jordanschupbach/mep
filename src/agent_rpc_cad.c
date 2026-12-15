// The agent socket's CAD methods: the in-pane part (cad.*, plans/
// CAD_FEM_PLAN.md Part F.5), the viewer (view.*, Part L) and the 2D
// sketcher (sketch.*, Part D) -- the same editor_cad_* functions the
// keyboard and Lua call, so a sketch an agent builds and one a user draws
// are built by the same code.

#include "agent_rpc.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)

#include <stdlib.h>

#include "agent_rpc_internal.h"
#include "base/array.h"
#include "cad_constraint.h"
#include "cad_doc.h"
#include "cad_sketch.h"
#include "editor_bridge.h"
#include "editor_cad.h"
#include "editor_state.h"
#include "view_scene.h"

/**
 * The solver's verdict on a sketch, as JSON. Reported by sketch.solve and
 * sketch.diagnosis both, because "did it work" is the question an agent
 * has after every change and the answer is more than a boolean: a sketch
 * can solve and still be under-constrained, and it can fail because
 * constraints disagree rather than because the solver gave up.
 */
void arpc_sketch_diagnosis_json(JsonValue *out, const CadSketchDiagnosis *d) {
    json_set_object(out);
    arpc_set_cstr(out, "status", cad_sketch_status_name((int)d->status));
    arpc_set_num(out, "degrees_of_freedom", d->degrees_of_freedom);
    arpc_set_num(out, "parameters", d->parameters);
    arpc_set_num(out, "residuals", d->residuals);
    arpc_set_num(out, "rank", d->rank);
    arpc_set_num(out, "clusters", d->clusters);
    arpc_set_num(out, "residual_norm", d->residual_norm);
    JsonValue *redundant = arpc_set(out, "redundant");
    json_set_array(redundant);
    for (size_t i = 0; i < d->redundant.len; i++) arpc_push_num(redundant, d->redundant.items[i]);
    JsonValue *conflicting = arpc_set(out, "conflicting");
    json_set_array(conflicting);
    for (size_t i = 0; i < d->conflicting.len; i++) arpc_push_num(conflicting, d->conflicting.items[i]);
    if (d->message.len > 0) arpc_set_str(out, "message", str_view(&d->message));
}

static int cad_buffer(const AgentRpcCall *c) { return arpc_int(c->params, "buffer_id", -1); }

static void cad_summary(JsonValue *out, const EditorState *editor, int buffer_id) {
    Str summary = STR_INIT;
    editor_cad_summary(editor, buffer_id, &summary);
    arpc_set_str(out, "summary", str_view(&summary));
    str_free(&summary);
}

static void viewer_summary(JsonValue *out, const EditorState *editor, int buffer_id) {
    Str summary = STR_INIT;
    editor_cad_viewer_summary(editor, buffer_id, &summary);
    arpc_set_str(out, "summary", str_view(&summary));
    str_free(&summary);
}

static bool cad_ok(AgentRpcCall *c, bool ok) {
    json_set_object(c->result);
    arpc_set_bool(c->result, "ok", ok);
    return true;
}

// --- Part F.5: the CAD part pane ------------------------------------------

static bool m_cad_new(AgentRpcCall *c) {
    json_set_object(c->result);
    arpc_set_num(c->result, "buffer_id", editor_cad_new(c->editor));
    return true;
}

static bool m_cad_open(AgentRpcCall *c) {
    json_set_object(c->result);
    const bool ok = editor_cad_open(c->editor, arpc_str_or(c->params, "path", ""));
    arpc_set_bool(c->result, "ok", ok);
    // Which buffer it landed in, so a caller can go straight on to ask
    // about it without having to guess.
    arpc_set_num(c->result, "buffer_id", ok ? editor_current_buffer_id(c->editor) : -1);
    return true;
}

static bool m_cad_save(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_save(c->editor, cad_buffer(c), arpc_str_or(c->params, "path", "")));
}

static bool m_cad_rebuild(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    json_set_object(c->result);
    arpc_set_bool(c->result, "ok", editor_cad_rebuild(c->editor, buffer_id));
    cad_summary(c->result, c->editor, buffer_id);
    return true;
}

static bool m_cad_add_sketch(AgentRpcCall *c) {
    json_set_object(c->result);
    arpc_set_num(c->result, "feature",
                 editor_cad_add_sketch_from(c->editor, cad_buffer(c), arpc_int(c->params, "sketch_buffer_id", -1),
                                            arpc_str_or(c->params, "name", "sketch")));
    return true;
}

static bool m_cad_add_extrude(AgentRpcCall *c) {
    json_set_object(c->result);
    arpc_set_num(c->result, "feature",
                 editor_cad_add_extrude(c->editor, cad_buffer(c), arpc_int(c->params, "sketch", -1),
                                        arpc_num(c->params, "distance", 1.0), arpc_str_or(c->params, "combine", "new"),
                                        arpc_str_or(c->params, "name", "extrude")));
    return true;
}

static bool m_cad_add_revolve(AgentRpcCall *c) {
    json_set_object(c->result);
    arpc_set_num(c->result, "feature",
                 editor_cad_add_revolve(c->editor, cad_buffer(c), arpc_int(c->params, "sketch", -1),
                                        arpc_int(c->params, "axis_entity", -1),
                                        arpc_num(c->params, "angle", 6.283185307179586),
                                        arpc_str_or(c->params, "combine", "new"), arpc_str_or(c->params, "name", "revolve")));
    return true;
}

static bool m_cad_set(AgentRpcCall *c) {
    json_set_object(c->result);
    arpc_set_bool(c->result, "ok",
                  editor_cad_set_feature_number(c->editor, cad_buffer(c), arpc_int(c->params, "feature", -1),
                                                arpc_str_or(c->params, "field", ""), arpc_num(c->params, "value", 0.0)));
    cad_summary(c->result, c->editor, cad_buffer(c));
    return true;
}

static bool m_cad_suppress(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_suppress_feature(c->editor, cad_buffer(c), arpc_int(c->params, "feature", -1),
                                                 arpc_bool(c->params, "suppressed", true)));
}

static bool m_cad_remove(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_remove_feature(c->editor, cad_buffer(c), arpc_int(c->params, "feature", -1)));
}

static bool m_cad_select(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_select_feature(c->editor, cad_buffer(c), arpc_int(c->params, "feature", -1)));
}

static bool m_cad_export(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_export(c->editor, cad_buffer(c), arpc_str_or(c->params, "format", "step"),
                                       arpc_str_or(c->params, "path", "")));
}

static bool m_cad_view(AgentRpcCall *c) {
    editor_cad_set_view(c->editor, cad_buffer(c), arpc_str_or(c->params, "view", "shaded"));
    json_set_object(c->result);
    return true;
}

static bool m_cad_camera(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    const JsonValue *p = c->params;
    if (arpc_has(p, "yaw") || arpc_has(p, "pitch")) {
        editor_cad_orbit(c->editor, buffer_id, (float)arpc_num(p, "yaw", 0.0), (float)arpc_num(p, "pitch", 0.0));
    }
    if (arpc_has(p, "zoom")) editor_cad_zoom(c->editor, buffer_id, (float)arpc_num(p, "zoom", 1.0));
    // Part L.1: a pan, in fractions of the viewport, so that a script
    // asking for the same gesture the mouse makes writes the same numbers.
    if (arpc_has(p, "pan_x") || arpc_has(p, "pan_y")) {
        editor_cad_pan(c->editor, buffer_id, (float)arpc_num(p, "pan_x", 0.0), (float)arpc_num(p, "pan_y", 0.0));
    }
    if (arpc_bool(p, "frame_all", false)) editor_cad_frame_all(c->editor, buffer_id);
    json_set_object(c->result);
    return true;
}

static bool m_cad_info(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    const CadSession *sess = editor_cad_find(c->editor, buffer_id);
    if (!sess) return arpc_fail_int(c, -32602, "no CAD part in buffer ", buffer_id);
    JsonValue *j = c->result;
    json_set_object(j);
    cad_summary(j, c->editor, buffer_id);
    ARPC_SET(j, "volume", sess->volume);
    ARPC_SET(j, "triangles", sess->triangle_count);
    ARPC_SET(j, "imported", sess->from_import);
    arpc_set_str(j, "message", str_view(&sess->message));
    JsonValue *tree = arpc_set(j, "tree");
    json_set_array(tree);
    for (size_t i = 0; i < sess->document.tree.features.len; i++) {
        const CadFeature *feature = &sess->document.tree.features.items[i];
        bool failed = false;
        for (size_t k = 0; k < sess->failed_features.len; k++) {
            if (sess->failed_features.items[k] == feature->id) failed = true;
        }
        JsonValue f;
        json_init(&f);
        json_set_object(&f);
        arpc_set_num(&f, "id", feature->id);
        arpc_set_str(&f, "name", str_view(&feature->name));
        arpc_set_bool(&f, "suppressed", feature->suppressed);
        arpc_set_num(&f, "distance", feature->distance);
        arpc_set_bool(&f, "failed", failed);
        arpc_push(tree, &f);
    }
    return true;
}

// --- The viewer (plans/CAD_FEM_PLAN.md Part L) -----------------------------
//
// The *stateful* half of the viewer surface: open one, bind a script to
// it, run it, move the camera, move the time. Building a scene is
// deliberately not here -- a scene is built by a script, and the calls
// that fill one (`view.part`, `view.result`, ...) are bound in Lua where
// the script runs. An agent that wants a particular scene writes the
// script and binds it, which is also the thing a person does.

static bool m_view_new(AgentRpcCall *c) {
    json_set_object(c->result);
    const int buffer_id = editor_cad_viewer_new(c->editor);
    arpc_set_num(c->result, "buffer_id", buffer_id);
    const StrView script = arpc_str_or(c->params, "script", "");
    if (script.len > 0) {
        editor_cad_viewer_bind_script(c->editor, buffer_id, script);
        arpc_set_bool(c->result, "ran", editor_cad_viewer_run_script(c->editor, buffer_id));
    }
    viewer_summary(c->result, c->editor, buffer_id);
    return true;
}

static bool viewer_required(AgentRpcCall *c, int buffer_id) {
    if (editor_cad_viewer_find(c->editor, buffer_id)) return true;
    return arpc_fail_int(c, -32602, "no viewer in buffer ", buffer_id);
}

static bool m_view_bind(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    if (!viewer_required(c, buffer_id)) return false;
    const StrView script = arpc_str_or(c->params, "script", "");
    if (script.len == 0) return arpc_fail(c, -32602, "view.bind needs a script path");
    editor_cad_viewer_bind_script(c->editor, buffer_id, script);
    json_set_object(c->result);
    arpc_set_bool(c->result, "ran", editor_cad_viewer_run_script(c->editor, buffer_id));
    viewer_summary(c->result, c->editor, buffer_id);
    return true;
}

static bool m_view_run(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    if (!viewer_required(c, buffer_id)) return false;
    json_set_object(c->result);
    arpc_set_bool(c->result, "ran", editor_cad_viewer_run_script(c->editor, buffer_id));
    viewer_summary(c->result, c->editor, buffer_id);
    return true;
}

static bool m_view_camera(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    if (!viewer_required(c, buffer_id)) return false;
    const JsonValue *p = c->params;
    // Deltas, exactly as the mouse produces them, so a script that wants
    // the gesture the drag makes writes the numbers the drag writes. An
    // absolute camera goes through view.run's script.
    if (arpc_has(p, "yaw") || arpc_has(p, "pitch")) {
        editor_cad_viewer_orbit(c->editor, buffer_id, (float)arpc_num(p, "yaw", 0.0), (float)arpc_num(p, "pitch", 0.0));
    }
    if (arpc_has(p, "zoom")) editor_cad_viewer_zoom(c->editor, buffer_id, (float)arpc_num(p, "zoom", 1.0));
    if (arpc_has(p, "pan_x") || arpc_has(p, "pan_y")) {
        editor_cad_viewer_pan(c->editor, buffer_id, (float)arpc_num(p, "pan_x", 0.0), (float)arpc_num(p, "pan_y", 0.0));
    }
    if (arpc_bool(p, "frame_all", false)) editor_cad_viewer_frame_all(c->editor, buffer_id);
    json_set_object(c->result);
    return true;
}

static bool m_view_time(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    if (!viewer_required(c, buffer_id)) return false;
    const JsonValue *p = c->params;
    if (arpc_has(p, "from") && arpc_has(p, "to")) {
        editor_cad_viewer_set_time_range(c->editor, buffer_id, arpc_num(p, "from", 0.0), arpc_num(p, "to", 1.0));
    }
    if (arpc_has(p, "time")) editor_cad_viewer_set_time(c->editor, buffer_id, arpc_num(p, "time", 0.0));
    if (arpc_has(p, "playing")) editor_cad_viewer_play(c->editor, buffer_id, arpc_bool(p, "playing", false));
    const ViewerSession *sess = editor_cad_viewer_find(c->editor, buffer_id);
    json_set_object(c->result);
    ARPC_SET(c->result, "time", sess->time);
    ARPC_SET(c->result, "from", sess->time_from);
    ARPC_SET(c->result, "to", sess->time_to);
    ARPC_SET(c->result, "playing", sess->playing);
    return true;
}

static bool m_view_info(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    if (!viewer_required(c, buffer_id)) return false;
    const ViewerSession *sess = editor_cad_viewer_find(c->editor, buffer_id);
    JsonValue *j = c->result;
    json_set_object(j);
    viewer_summary(j, c->editor, buffer_id);
    arpc_set_num(j, "items", (int)sess->scene.items.len);
    arpc_set_num(j, "triangles", view_scene_triangle_count(&sess->scene));
    arpc_set_num(j, "labels", (int)sess->scene.labels.len);
    ARPC_SET(j, "time", sess->time);
    ARPC_SET(j, "from", sess->time_from);
    ARPC_SET(j, "to", sess->time_to);
    ARPC_SET(j, "playing", sess->playing);
    arpc_set_bool(j, "animated", sess->on_frame_ref >= 0);
    ARPC_SET(j, "has_field", sess->scene.has_field);
    ARPC_SET(j, "field_min", sess->scene.field_min);
    ARPC_SET(j, "field_max", sess->scene.field_max);
    arpc_set_str(j, "units", str_view(&sess->scene.units));
    arpc_set_str(j, "caption", str_view(&sess->scene.caption));
    arpc_set_str(j, "script", str_view(&sess->script_path));
    arpc_set_str(j, "message", str_view(&sess->message));
    arpc_set_num(j, "yaw", (double)sess->camera_yaw);
    arpc_set_num(j, "pitch", (double)sess->camera_pitch);
    arpc_set_num(j, "distance", (double)sess->camera_distance);
    return true;
}

// --- The 2D sketcher (plans/CAD_FEM_PLAN.md Part D) ------------------------

static const CadSketchSession *sketch_required(AgentRpcCall *c, int buffer_id) {
    const CadSketchSession *sess = editor_cad_sketch_find(c->editor, buffer_id);
    if (!sess) arpc_fail_int(c, -32602, "not a sketch buffer: ", buffer_id);
    return sess;
}

static bool m_sketch_new(AgentRpcCall *c) {
    json_set_object(c->result);
    arpc_set_num(c->result, "buffer_id", editor_cad_sketch_new(c->editor));
    return true;
}

static bool m_sketch_list(AgentRpcCall *c) {
    const CadSketchSession *sess = sketch_required(c, cad_buffer(c));
    if (!sess) return false;
    const CadSketch *sketch = &sess->sketch;
    JsonValue points, entities, constraints;
    json_init(&points);
    json_init(&entities);
    json_init(&constraints);
    json_set_array(&points);
    json_set_array(&entities);
    json_set_array(&constraints);
    for (size_t i = 0; i < sketch->points.len; i++) {
        const CadSketchPoint *point = &sketch->points.items[i];
        JsonValue *p = json_array_push(&points);
        json_set_object(p);
        arpc_set_num(p, "id", point->id);
        arpc_set_num(p, "x", point->position.x);
        arpc_set_num(p, "y", point->position.y);
        arpc_set_bool(p, "fixed", point->fixed);
    }
    for (size_t i = 0; i < sketch->entities.len; i++) {
        const CadSketchEntity *entity = &sketch->entities.items[i];
        JsonValue *e = json_array_push(&entities);
        json_set_object(e);
        arpc_set_num(e, "id", entity->id);
        arpc_set_cstr(e, "kind", cad_sketch_entity_kind_name(entity->kind));
        arpc_set_bool(e, "construction", entity->construction);
        JsonValue *refs = arpc_set(e, "points");
        json_set_array(refs);
        for (size_t k = 0; k < entity->points.len; k++) arpc_push_num(refs, entity->points.items[k]);
        double radius = 0.0;
        if (cad_sketch_radius(sketch, entity->id, &radius)) arpc_set_num(e, "radius", radius);
    }
    for (size_t i = 0; i < sketch->constraints.len; i++) {
        const CadSketchConstraint *constraint = &sketch->constraints.items[i];
        JsonValue *k = json_array_push(&constraints);
        json_set_object(k);
        arpc_set_num(k, "id", constraint->id);
        arpc_set_cstr(k, "kind", cad_constraint_kind_name(constraint->kind));
        arpc_set_num(k, "value", constraint->value);
        arpc_set_bool(k, "driving", constraint->driving);
    }
    json_set_object(c->result);
    arpc_put(c->result, "points", &points);
    arpc_put(c->result, "entities", &entities);
    arpc_put(c->result, "constraints", &constraints);
    return true;
}

static bool sketch_id_result(AgentRpcCall *c, const char *key, int id, int buffer_id, const char *error) {
    if (id < 0) {
        return error ? arpc_fail(c, -32602, error) : arpc_fail_int(c, -32602, "not a sketch buffer: ", buffer_id);
    }
    json_set_object(c->result);
    arpc_set_num(c->result, key, id);
    return true;
}

static bool m_sketch_add_point(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    const int id = editor_cad_sketch_add_point(c->editor, buffer_id, arpc_num(c->params, "x", 0), arpc_num(c->params, "y", 0),
                                               arpc_bool(c->params, "fixed", false));
    return sketch_id_result(c, "point_id", id, buffer_id, NULL);
}

static bool m_sketch_add_line(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    const JsonValue *p = c->params;
    const int id = editor_cad_sketch_add_line(c->editor, buffer_id, arpc_num(p, "x0", 0), arpc_num(p, "y0", 0),
                                              arpc_num(p, "x1", 0), arpc_num(p, "y1", 0), arpc_bool(p, "construction", false));
    return sketch_id_result(c, "entity_id", id, buffer_id, NULL);
}

static bool m_sketch_add_arc(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    const JsonValue *p = c->params;
    const int id = editor_cad_sketch_add_arc(c->editor, buffer_id, arpc_num(p, "cx", 0), arpc_num(p, "cy", 0),
                                             arpc_num(p, "sx", 0), arpc_num(p, "sy", 0), arpc_num(p, "ex", 0),
                                             arpc_num(p, "ey", 0), arpc_bool(p, "ccw", true), arpc_bool(p, "construction", false));
    return sketch_id_result(c, "entity_id", id, buffer_id, NULL);
}

static bool m_sketch_add_circle(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    const JsonValue *p = c->params;
    const int id = editor_cad_sketch_add_circle(c->editor, buffer_id, arpc_num(p, "cx", 0), arpc_num(p, "cy", 0),
                                                arpc_num(p, "radius", 0), arpc_bool(p, "construction", false));
    return sketch_id_result(c, "entity_id", id, buffer_id, "bad radius, or not a sketch buffer");
}

static bool m_sketch_add_ellipse(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    const JsonValue *p = c->params;
    const int id = editor_cad_sketch_add_ellipse(c->editor, buffer_id, arpc_num(p, "cx", 0), arpc_num(p, "cy", 0),
                                                 arpc_num(p, "major", 0), arpc_num(p, "minor", 0),
                                                 arpc_num(p, "rotation", 0), arpc_bool(p, "construction", false));
    return sketch_id_result(c, "entity_id", id, buffer_id, "bad axes, or not a sketch buffer");
}

static bool m_sketch_add_rectangle(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    const JsonValue *p = c->params;
    int ids[4];
    if (!editor_cad_sketch_add_rectangle(c->editor, buffer_id, arpc_num(p, "x0", 0), arpc_num(p, "y0", 0),
                                         arpc_num(p, "x1", 0), arpc_num(p, "y1", 0), arpc_bool(p, "construction", false),
                                         ids)) {
        return arpc_fail_int(c, -32602, "not a sketch buffer: ", buffer_id);
    }
    json_set_object(c->result);
    JsonValue *arr = arpc_set(c->result, "entity_ids");
    json_set_array(arr);
    for (int i = 0; i < 4; i++) arpc_push_num(arr, ids[i]);
    return true;
}

static bool m_sketch_constrain(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    AgentRpcInts points = {NULL, 0, 0}, entities = {NULL, 0, 0};
    arpc_ints(c->params, "points", &points);
    arpc_ints(c->params, "entities", &entities);
    const StrView kind = arpc_str(c->params, "kind");
    const int id = editor_cad_sketch_constrain(c->editor, buffer_id, kind, points.items, points.len, entities.items,
                                               entities.len, arpc_num(c->params, "value", 0));
    array_free(&points);
    array_free(&entities);
    if (id < 0) {
        *c->error_code = -32602;
        str_set(c->error_message, SV_LIT("cannot apply '"));
        str_append(c->error_message, kind);
        str_append(c->error_message, SV_LIT("' to that geometry (unknown kind, missing entity, or wrong number of arguments)"));
        return false;
    }
    json_set_object(c->result);
    arpc_set_num(c->result, "constraint_id", id);
    return true;
}

static bool m_sketch_remove_constraint(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_sketch_remove_constraint(c->editor, cad_buffer(c), arpc_int(c->params, "constraint_id", -1)));
}

static bool m_sketch_delete_entity(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_sketch_delete_entity(c->editor, cad_buffer(c), arpc_int(c->params, "entity_id", -1)));
}

static bool m_sketch_set_point(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_sketch_set_point(c->editor, cad_buffer(c), arpc_int(c->params, "point_id", -1),
                                                 arpc_num(c->params, "x", 0), arpc_num(c->params, "y", 0)));
}

static bool m_sketch_set_point_fixed(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_sketch_set_point_fixed(c->editor, cad_buffer(c), arpc_int(c->params, "point_id", -1),
                                                       arpc_bool(c->params, "fixed", true)));
}

static bool m_sketch_set_construction(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_sketch_set_construction(c->editor, cad_buffer(c), arpc_int(c->params, "entity_id", -1),
                                                        arpc_bool(c->params, "construction", true)));
}

static bool m_sketch_set_constraint_value(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_sketch_set_constraint_value(c->editor, cad_buffer(c), arpc_int(c->params, "constraint_id", -1),
                                                            arpc_num(c->params, "value", 0)));
}

static bool m_sketch_drag_point(AgentRpcCall *c) {
    return cad_ok(c, editor_cad_sketch_drag_point(c->editor, cad_buffer(c), arpc_int(c->params, "point_id", -1),
                                                  arpc_num(c->params, "x", 0), arpc_num(c->params, "y", 0)));
}

static bool m_sketch_select(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    AgentRpcInts points = {NULL, 0, 0}, entities = {NULL, 0, 0};
    arpc_ints(c->params, "points", &points);
    arpc_ints(c->params, "entities", &entities);
    const bool ok =
        editor_cad_sketch_select(c->editor, buffer_id, points.items, points.len, entities.items, entities.len);
    array_free(&points);
    array_free(&entities);
    if (!ok) return arpc_fail(c, -32602, "no such geometry, or not a sketch buffer");
    return cad_ok(c, true);
}

static bool m_sketch_selection(AgentRpcCall *c) {
    CadInts points = {NULL, 0, 0}, entities = {NULL, 0, 0};
    editor_cad_sketch_get_selection(c->editor, cad_buffer(c), &points, &entities);
    json_set_object(c->result);
    JsonValue *p = arpc_set(c->result, "points");
    json_set_array(p);
    for (size_t i = 0; i < points.len; i++) arpc_push_num(p, points.items[i]);
    JsonValue *e = arpc_set(c->result, "entities");
    json_set_array(e);
    for (size_t i = 0; i < entities.len; i++) arpc_push_num(e, entities.items[i]);
    free(points.items);
    free(entities.items);
    return true;
}

static bool m_sketch_solve(AgentRpcCall *c) {
    const int buffer_id = cad_buffer(c);
    editor_cad_sketch_solve(c->editor, buffer_id);
    const CadSketchSession *sess = sketch_required(c, buffer_id);
    if (!sess) return false;
    arpc_sketch_diagnosis_json(c->result, &sess->diagnosis);
    return true;
}

static bool m_sketch_diagnosis(AgentRpcCall *c) {
    const CadSketchSession *sess = sketch_required(c, cad_buffer(c));
    if (!sess) return false;
    arpc_sketch_diagnosis_json(c->result, &sess->diagnosis);
    return true;
}

static bool m_sketch_profiles(AgentRpcCall *c) {
    const CadSketchSession *sess = sketch_required(c, cad_buffer(c));
    if (!sess) return false;
    json_set_array(c->result);
    for (size_t i = 0; i < sess->profiles.len; i++) {
        const CadSketchProfile *profile = &sess->profiles.items[i];
        JsonValue *p = json_array_push(c->result);
        json_set_object(p);
        arpc_set_num(p, "area", profile->area);
        arpc_set_num(p, "holes", (int)profile->holes.len);
        arpc_set_num(p, "interior_x", profile->interior.x);
        arpc_set_num(p, "interior_y", profile->interior.y);
        JsonValue *outer = arpc_set(p, "outer_entities");
        json_set_array(outer);
        for (size_t k = 0; k < profile->outer.len; k++) arpc_push_num(outer, profile->outer.items[k].entity);
    }
    return true;
}

const AgentRpcMethod agent_rpc_cad_methods[] = {
    {"cad.new", m_cad_new},
    {"cad.open", m_cad_open},
    {"cad.save", m_cad_save},
    {"cad.rebuild", m_cad_rebuild},
    {"cad.addSketch", m_cad_add_sketch},
    {"cad.addExtrude", m_cad_add_extrude},
    {"cad.addRevolve", m_cad_add_revolve},
    {"cad.set", m_cad_set},
    {"cad.suppress", m_cad_suppress},
    {"cad.remove", m_cad_remove},
    {"cad.select", m_cad_select},
    {"cad.export", m_cad_export},
    {"cad.view", m_cad_view},
    {"cad.camera", m_cad_camera},
    {"view.new", m_view_new},
    {"view.bind", m_view_bind},
    {"view.run", m_view_run},
    {"view.camera", m_view_camera},
    {"view.time", m_view_time},
    {"view.info", m_view_info},
    {"cad.info", m_cad_info},
    {"sketch.new", m_sketch_new},
    {"sketch.list", m_sketch_list},
    {"sketch.addPoint", m_sketch_add_point},
    {"sketch.addLine", m_sketch_add_line},
    {"sketch.addArc", m_sketch_add_arc},
    {"sketch.addCircle", m_sketch_add_circle},
    {"sketch.addEllipse", m_sketch_add_ellipse},
    {"sketch.addRectangle", m_sketch_add_rectangle},
    {"sketch.constrain", m_sketch_constrain},
    {"sketch.removeConstraint", m_sketch_remove_constraint},
    {"sketch.deleteEntity", m_sketch_delete_entity},
    {"sketch.setPoint", m_sketch_set_point},
    {"sketch.setPointFixed", m_sketch_set_point_fixed},
    {"sketch.setConstruction", m_sketch_set_construction},
    {"sketch.setConstraintValue", m_sketch_set_constraint_value},
    {"sketch.dragPoint", m_sketch_drag_point},
    {"sketch.select", m_sketch_select},
    {"sketch.selection", m_sketch_selection},
    {"sketch.solve", m_sketch_solve},
    {"sketch.diagnosis", m_sketch_diagnosis},
    {"sketch.profiles", m_sketch_profiles},
    {NULL, NULL},
};

#endif  // !defined(__EMSCRIPTEN__) && !defined(_WIN32)
