// The agent socket's in-pane 3D modeler methods (MODEL3D.md): each a thin
// wrapper around one editor_model3d_* function, matching lua_env's
// l_model_* bindings and mcp_bridge's mep_model_* tools one-for-one -- see
// MEP_AGENT_API.md's "in-pane 3D modeler" section.

#include "agent_rpc.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)

#include <stdlib.h>
#include <string.h>

#include "agent_rpc_internal.h"
#include "base/array.h"
#include "editor_model3d.h"
#include "editor_state.h"
#include "model3d_doc.h"

static int m3_buffer(const AgentRpcCall *c) { return arpc_int(c->params, "buffer_id", -1); }
static int m3_object(const AgentRpcCall *c) { return arpc_int(c->params, "object_id", -1); }

/** @brief An {x=,y=,z=} object as a vector (0 for any missing component, or for a non-object). */
static Model3DVec3 m3_vec3(const JsonValue *j) {
    Model3DVec3 v;
    v.x = (float)arpc_num(j, "x", 0);
    v.y = (float)arpc_num(j, "y", 0);
    v.z = (float)arpc_num(j, "z", 0);
    return v;
}

static Model3DVec3 m3_vec3_of(float x, float y, float z) {
    Model3DVec3 v;
    v.x = x;
    v.y = y;
    v.z = z;
    return v;
}

/** @brief A {r,g,b,a} object as a 0-1 float color, `a` defaulting to 1. */
static Model3DColor m3_color(const JsonValue *color) {
    Model3DColor c;
    c.r = (float)arpc_num(color, "r", 0);
    c.g = (float)arpc_num(color, "g", 0);
    c.b = (float)arpc_num(color, "b", 0);
    c.a = (float)(arpc_has(color, "a") ? arpc_num(color, "a", 1.0) : 1.0);
    return c;
}

static const Model3DSession *m3_required(AgentRpcCall *c, int buffer_id) {
    const Model3DSession *sess = editor_model3d_find(c->editor, buffer_id);
    if (!sess) arpc_fail_int(c, -32602, "not a 3D-modeler buffer: ", buffer_id);
    return sess;
}

static bool m3_lower_eq(StrView s, const char *lower) {
    size_t i = 0;
    for (; lower[i]; i++) {
        if (i >= s.len) return false;
        char ch = s.ptr[i];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        if (ch != lower[i]) return false;
    }
    return i == s.len;
}

static const char *const kPrimitiveNames[] = {"cube", "sphere", "cylinder", "cone", "plane", "torus", "wedge"};
static const Model3DPrimitiveKind kPrimitiveKinds[] = {MODEL3D_PRIM_CUBE,  MODEL3D_PRIM_SPHERE, MODEL3D_PRIM_CYLINDER,
                                                       MODEL3D_PRIM_CONE,  MODEL3D_PRIM_PLANE,  MODEL3D_PRIM_TORUS,
                                                       MODEL3D_PRIM_WEDGE};

/** @brief A primitive-kind name, case-insensitively; false (an RPC error set) if unrecognized. */
static bool m3_primitive_kind(AgentRpcCall *c, StrView name, Model3DPrimitiveKind *out) {
    for (size_t i = 0; i < sizeof kPrimitiveNames / sizeof kPrimitiveNames[0]; i++) {
        if (m3_lower_eq(name, kPrimitiveNames[i])) {
            *out = kPrimitiveKinds[i];
            return true;
        }
    }
    return arpc_fail_sv(c, -32602, "unknown primitive kind: ", name);
}

// model.setTexture's `kind` param (CHESS_SET_BENCHMARK_PLAN.md Phase 1),
// the same lowercase-string-to-enum convention: albedo/normal/roughness/
// metallic are 0..3.
static bool m3_texture_kind(AgentRpcCall *c, StrView name, int *out) {
    static const char *const kNames[] = {"albedo", "normal", "roughness", "metallic"};
    for (int i = 0; i < 4; i++) {
        if (m3_lower_eq(name, kNames[i])) {
            *out = i;
            return true;
        }
    }
    return arpc_fail_sv(c, -32602, "unknown texture map kind: ", name);
}

static bool m3_ok(AgentRpcCall *c, bool ok) {
    json_set_object(c->result);
    arpc_set_bool(c->result, "ok", ok);
    return true;
}

static bool m3_empty(AgentRpcCall *c) {
    json_set_object(c->result);
    return true;
}

static bool m3_int_result(AgentRpcCall *c, const char *key, int value) {
    json_set_object(c->result);
    arpc_set_num(c->result, key, value);
    return true;
}

// Shared by model.addPrimitive/addLathe/addCustomMesh: an optional
// `transform` object applied to the just-created object the same way, so
// an agent doesn't need a separate model.setTransform round trip for the
// common "create it already positioned" case.
static void m3_apply_optional_transform(AgentRpcCall *c, int buffer_id, int object_id) {
    const JsonValue *t = arpc_get(c->params, "transform");
    if (!arpc_is_object(t)) return;
    const bool has_position = arpc_has(t, "position");
    const bool has_rotation = arpc_has(t, "rotation");
    const bool has_scale = arpc_has(t, "scale");
    editor_model3d_set_transform(c->editor, buffer_id, object_id, has_position,
                                 has_position ? m3_vec3(arpc_get(t, "position")) : m3_vec3_of(0, 0, 0), has_rotation,
                                 has_rotation ? m3_vec3(arpc_get(t, "rotation")) : m3_vec3_of(0, 0, 0), has_scale,
                                 has_scale ? m3_vec3(arpc_get(t, "scale")) : m3_vec3_of(1, 1, 1));
}

static bool m_model_new(AgentRpcCall *c) { return m3_int_result(c, "buffer_id", editor_model3d_new_scene(c->editor)); }

static void m3_primitive_info(JsonValue *out, Model3DPrimitiveKind kind, StrView name) {
    const char *pivot = "", *dimensions = "";
    model3d_describe_primitive(kind, &pivot, &dimensions);
    json_set_object(out);
    arpc_set_str(out, "kind", name);
    arpc_set_cstr(out, "pivot", pivot);
    arpc_set_cstr(out, "dimensions", dimensions);
}

// No buffer_id/scene involved -- lets an agent ask the tool directly for a
// primitive's pivot/dimensions instead of having to already know or go
// read MEP_AGENT_API.md's table. model3d_describe_primitive is the single
// source of truth this and that table both draw from.
static bool m_model_primitive_info(AgentRpcCall *c) {
    if (arpc_has(c->params, "kind")) {
        const StrView name = arpc_str(c->params, "kind");
        Model3DPrimitiveKind want = MODEL3D_PRIM_NONE;
        if (!m3_primitive_kind(c, name, &want)) return false;
        m3_primitive_info(c->result, want, name);
        return true;
    }
    JsonValue kinds;
    json_init(&kinds);
    json_set_object(&kinds);
    for (size_t i = 0; i < sizeof kPrimitiveNames / sizeof kPrimitiveNames[0]; i++) {
        m3_primitive_info(arpc_set(&kinds, kPrimitiveNames[i]), kPrimitiveKinds[i], sv_from_cstr(kPrimitiveNames[i]));
    }
    json_set_object(c->result);
    arpc_put(c->result, "kinds", &kinds);
    return true;
}

static bool m_model_list_objects(AgentRpcCall *c) {
    const Model3DSession *sess = m3_required(c, m3_buffer(c));
    if (!sess) return false;
    json_set_array(c->result);
    for (size_t i = 0; i < sess->scene.objects.len; i++)
        arpc_object_json(json_array_push(c->result), &sess->scene, &sess->scene.objects.items[i]);
    return true;
}

static bool m_model_scene_stats(AgentRpcCall *c) {
    const Model3DSession *sess = m3_required(c, m3_buffer(c));
    if (!sess) return false;
    json_set_object(c->result);
    arpc_set_num(c->result, "object_count", (int)sess->scene.objects.len);
    arpc_set_num(c->result, "triangle_count", model3d_scene_total_triangles(&sess->scene));
    return true;
}

static bool m_model_add_primitive(AgentRpcCall *c) {
    const int buffer_id = m3_buffer(c);
    Model3DPrimitiveKind kind = MODEL3D_PRIM_NONE;
    if (!m3_primitive_kind(c, arpc_str(c->params, "kind"), &kind)) return false;
    const int id = editor_model3d_add_primitive(c->editor, buffer_id, kind);
    if (id < 0) return arpc_fail_int(c, -32602, "not a 3D-modeler buffer: ", buffer_id);
    m3_apply_optional_transform(c, buffer_id, id);
    return m3_int_result(c, "object_id", id);
}

static bool m_model_add_lathe(AgentRpcCall *c) {
    const int buffer_id = m3_buffer(c);
    struct {
        Model3DVec2 *items;
        size_t len, cap;
    } profile = {NULL, 0, 0};
    size_t count = 0;
    const JsonValue *points = arpc_items(arpc_get(c->params, "profile"), &count);
    for (size_t i = 0; i < count; i++) {
        const JsonValue *pt = &points[i];
        if (!arpc_is_array(pt) || pt->len != 2) {
            array_free(&profile);
            return arpc_fail(c, -32602, "profile points must be [radius, height]");
        }
        Model3DVec2 v;
        v.radius = (float)arpc_as_num(&pt->items[0], 0);
        v.height = (float)arpc_as_num(&pt->items[1], 0);
        array_push(&profile, v);
    }
    const int segments = arpc_has(c->params, "segments") ? arpc_int(c->params, "segments", 24) : 24;
    const bool cap_top = arpc_has(c->params, "cap_top") ? arpc_bool(c->params, "cap_top", true) : true;
    const bool cap_bottom = arpc_has(c->params, "cap_bottom") ? arpc_bool(c->params, "cap_bottom", true) : true;
    const int id = editor_model3d_add_lathe(c->editor, buffer_id, profile.items, profile.len, segments, cap_top, cap_bottom);
    array_free(&profile);
    if (id < 0) return arpc_fail_int(c, -32602, "not a 3D-modeler buffer, or invalid profile/segments: ", buffer_id);
    m3_apply_optional_transform(c, buffer_id, id);
    return m3_int_result(c, "object_id", id);
}

static bool m_model_add_custom_mesh(AgentRpcCall *c) {
    const int buffer_id = m3_buffer(c);
    struct {
        Model3DVec3 *items;
        size_t len, cap;
    } positions = {NULL, 0, 0};
    struct {
        unsigned int *items;
        size_t len, cap;
    } indices = {NULL, 0, 0};
    struct {
        float *items;
        size_t len, cap;
    } texcoords = {NULL, 0, 0};
    const char *error = NULL;
    size_t count = 0;
    const JsonValue *items = arpc_items(arpc_get(c->params, "vertices"), &count);
    for (size_t i = 0; i < count && !error; i++) {
        const JsonValue *v = &items[i];
        if (!arpc_is_array(v) || v->len != 3) {
            error = "vertices must be [x, y, z] triples";
            break;
        }
        array_push(&positions, m3_vec3_of((float)arpc_as_num(&v->items[0], 0), (float)arpc_as_num(&v->items[1], 0),
                                          (float)arpc_as_num(&v->items[2], 0)));
    }
    items = error ? NULL : arpc_items(arpc_get(c->params, "triangles"), &count);
    for (size_t i = 0; items && i < count && !error; i++) {
        const JsonValue *t = &items[i];
        if (!arpc_is_array(t) || t->len != 3) {
            error = "triangles must be [i, j, k] vertex-index triples";
            break;
        }
        for (size_t k = 0; k < t->len; k++) {
            const int idx = arpc_as_int(&t->items[k], -1);
            if (idx < 0) {
                error = "triangle vertex index must be >= 0";
                break;
            }
            array_push(&indices, (unsigned int)idx);
        }
    }
    if (!error && arpc_has(c->params, "uvs")) {
        items = arpc_items(arpc_get(c->params, "uvs"), &count);
        for (size_t i = 0; i < count; i++) {
            const JsonValue *uv = &items[i];
            if (!arpc_is_array(uv) || uv->len != 2) {
                error = "uvs must be [u, v] pairs";
                break;
            }
            array_push(&texcoords, (float)arpc_as_num(&uv->items[0], 0));
            array_push(&texcoords, (float)arpc_as_num(&uv->items[1], 0));
        }
    }
    int id = -1;
    if (!error) {
        const StrView name = arpc_has(c->params, "name") ? arpc_str(c->params, "name") : SV_LIT("CustomMesh");
        id = editor_model3d_add_custom_mesh(c->editor, buffer_id, positions.items, positions.len, indices.items, indices.len,
                                            name, texcoords.items, texcoords.len);
    }
    array_free(&positions);
    array_free(&indices);
    array_free(&texcoords);
    if (error) return arpc_fail(c, -32602, error);
    if (id < 0) return arpc_fail_int(c, -32602, "not a 3D-modeler buffer, or invalid vertices/triangles/uvs: ", buffer_id);
    m3_apply_optional_transform(c, buffer_id, id);
    return m3_int_result(c, "object_id", id);
}

static bool m_model_delete_object(AgentRpcCall *c) {
    return m3_ok(c, editor_model3d_delete_object(c->editor, m3_buffer(c), m3_object(c), arpc_bool(c->params, "cascade", false)));
}

static bool m_model_duplicate_object(AgentRpcCall *c) {
    return m3_int_result(
        c, "object_id",
        editor_model3d_duplicate_object(c->editor, m3_buffer(c), m3_object(c), arpc_bool(c->params, "cascade", false)));
}

static bool m_model_set_transform(AgentRpcCall *c) {
    const JsonValue *p = c->params;
    const bool has_position = arpc_has(p, "position");
    const bool has_rotation = arpc_has(p, "rotation");
    const bool has_scale = arpc_has(p, "scale");
    return m3_ok(c, editor_model3d_set_transform(
                        c->editor, m3_buffer(c), m3_object(c), has_position,
                        has_position ? m3_vec3(arpc_get(p, "position")) : m3_vec3_of(0, 0, 0), has_rotation,
                        has_rotation ? m3_vec3(arpc_get(p, "rotation")) : m3_vec3_of(0, 0, 0), has_scale,
                        has_scale ? m3_vec3(arpc_get(p, "scale")) : m3_vec3_of(1, 1, 1)));
}

static bool m_model_set_material(AgentRpcCall *c) {
    const Model3DColor color = m3_color(arpc_get(c->params, "color"));
    // roughness/metallic (CHESS_SET_BENCHMARK_PLAN.md Phase 1): both
    // optional -- omitted means "leave the object's current value alone",
    // not "reset to 0".
    const bool has_roughness = arpc_has(c->params, "roughness");
    const float roughness = has_roughness ? (float)arpc_num(c->params, "roughness", 0) : 0.0f;
    const bool has_metallic = arpc_has(c->params, "metallic");
    const float metallic = has_metallic ? (float)arpc_num(c->params, "metallic", 0) : 0.0f;
    return m3_ok(c, editor_model3d_set_material(c->editor, m3_buffer(c), m3_object(c), color, has_roughness, roughness,
                                                has_metallic, metallic));
}

static Model3DLightType m3_light_type(StrView name) {
    return sv_eq_cstr(name, "point") ? MODEL3D_LIGHT_POINT : MODEL3D_LIGHT_DIRECTIONAL;
}

static bool m_model_add_light(AgentRpcCall *c) {
    const StrView type = arpc_has(c->params, "type") ? arpc_str(c->params, "type") : SV_LIT("directional");
    return m3_int_result(c, "light_id", editor_model3d_add_light(c->editor, m3_buffer(c), m3_light_type(type)));
}

static bool m_model_set_light(AgentRpcCall *c) {
    const JsonValue *params = c->params;
    Model3DLightParams p;
    memset(&p, 0, sizeof p);
    p.type = MODEL3D_LIGHT_DIRECTIONAL;
    p.color.a = 1.0f;
    p.intensity = 1.0f;
    p.range = 10.0f;
    p.visible = true;
    if (arpc_has(params, "type")) {
        p.has_type = true;
        p.type = m3_light_type(arpc_str(params, "type"));
    }
    if (arpc_has(params, "position")) {
        p.has_position = true;
        p.position = m3_vec3(arpc_get(params, "position"));
    }
    if (arpc_has(params, "direction")) {
        p.has_direction = true;
        p.direction = m3_vec3(arpc_get(params, "direction"));
    }
    if (arpc_has(params, "color")) {
        p.has_color = true;
        p.color = m3_color(arpc_get(params, "color"));
    }
    if (arpc_has(params, "intensity")) {
        p.has_intensity = true;
        p.intensity = (float)arpc_num(params, "intensity", 1.0);
    }
    if (arpc_has(params, "range")) {
        p.has_range = true;
        p.range = (float)arpc_num(params, "range", 10.0);
    }
    if (arpc_has(params, "visible")) {
        p.has_visible = true;
        p.visible = arpc_bool(params, "visible", true);
    }
    return m3_ok(c, editor_model3d_set_light(c->editor, m3_buffer(c), arpc_int(params, "light_id", -1), &p));
}

static bool m_model_delete_light(AgentRpcCall *c) {
    return m3_ok(c, editor_model3d_delete_light(c->editor, m3_buffer(c), arpc_int(c->params, "light_id", -1)));
}

static bool m_model_list_lights(AgentRpcCall *c) {
    const Model3DSession *sess = m3_required(c, m3_buffer(c));
    if (!sess) return false;
    json_set_array(c->result);
    for (size_t i = 0; i < sess->scene.lights.len; i++) {
        const Model3DLight *l = &sess->scene.lights.items[i];
        JsonValue *lj = json_array_push(c->result);
        json_set_object(lj);
        arpc_set_num(lj, "light_id", l->id);
        arpc_set_str(lj, "name", str_view(&l->name));
        arpc_set_cstr(lj, "type", l->type == MODEL3D_LIGHT_POINT ? "point" : "directional");
        arpc_vec3_json(arpc_set(lj, "position"), &l->position);
        arpc_vec3_json(arpc_set(lj, "direction"), &l->direction);
        JsonValue *cj = arpc_set(lj, "color");
        json_set_object(cj);
        arpc_set_num(cj, "r", (double)l->color.r);
        arpc_set_num(cj, "g", (double)l->color.g);
        arpc_set_num(cj, "b", (double)l->color.b);
        arpc_set_num(cj, "a", (double)l->color.a);
        arpc_set_num(lj, "intensity", (double)l->intensity);
        arpc_set_num(lj, "range", (double)l->range);
        arpc_set_bool(lj, "visible", l->visible);
    }
    return true;
}

static bool m_model_set_texture(AgentRpcCall *c) {
    // kind (CHESS_SET_BENCHMARK_PLAN.md Phase 1): optional, defaults to
    // "albedo" -- preserves every caller from before this param existed.
    int kind = 0;
    if (arpc_has(c->params, "kind") && !m3_texture_kind(c, arpc_str(c->params, "kind"), &kind)) return false;
    return m3_ok(c, editor_model3d_set_texture(c->editor, m3_buffer(c), m3_object(c), arpc_str(c->params, "path"), kind));
}

static bool m_model_rename_object(AgentRpcCall *c) {
    return m3_ok(c, editor_model3d_rename_object(c->editor, m3_buffer(c), m3_object(c), arpc_str(c->params, "name")));
}

static bool m_model_set_visible(AgentRpcCall *c) {
    return m3_ok(c, editor_model3d_set_visible(c->editor, m3_buffer(c), m3_object(c), arpc_bool(c->params, "visible", true)));
}

static bool m_model_select(AgentRpcCall *c) {
    AgentRpcInts ids = {NULL, 0, 0};
    arpc_ints(c->params, "object_ids", &ids);
    editor_model3d_set_selection(c->editor, m3_buffer(c), ids.items, ids.len);
    array_free(&ids);
    return m3_empty(c);
}

static bool m_model_get_selection(AgentRpcCall *c) {
    const Model3DSession *sess = m3_required(c, m3_buffer(c));
    if (!sess) return false;
    json_set_array(c->result);
    for (size_t i = 0; i < sess->selection.len; i++) arpc_push_num(c->result, sess->selection.items[i]);
    return true;
}

static bool m_model_camera_set(AgentRpcCall *c) {
    const JsonValue *p = c->params;
    Model3DCameraParams cp;
    memset(&cp, 0, sizeof cp);
    cp.has_target = arpc_has(p, "target");
    if (cp.has_target) cp.target = m3_vec3(arpc_get(p, "target"));
    cp.has_yaw = arpc_has(p, "yaw");
    cp.yaw = (float)arpc_num(p, "yaw", 0);
    cp.has_pitch = arpc_has(p, "pitch");
    cp.pitch = (float)arpc_num(p, "pitch", 0);
    cp.has_distance = arpc_has(p, "distance");
    cp.distance = (float)arpc_num(p, "distance", 0);
    cp.has_fov = arpc_has(p, "fov");
    cp.fov = (float)arpc_num(p, "fov", 0);
    editor_model3d_set_camera(c->editor, m3_buffer(c), &cp);
    return m3_empty(c);
}

static bool m_model_camera_get(AgentRpcCall *c) {
    const Model3DSession *sess = m3_required(c, m3_buffer(c));
    if (!sess) return false;
    json_set_object(c->result);
    arpc_vec3_json(arpc_set(c->result, "target"), &sess->camera_target);
    arpc_set_num(c->result, "yaw", (double)sess->camera_yaw);
    arpc_set_num(c->result, "pitch", (double)sess->camera_pitch);
    arpc_set_num(c->result, "distance", (double)sess->camera_distance);
    arpc_set_num(c->result, "fov", (double)sess->camera_fov);
    return true;
}

static bool m_model_anim_add_camera_keyframe(AgentRpcCall *c) {
    const JsonValue *p = c->params;
    Model3DCameraKeyframe kf;
    kf.time = (float)arpc_num(p, "time", 0);
    kf.target = m3_vec3(arpc_get(p, "target"));
    kf.yaw = (float)arpc_num(p, "yaw", 0);
    kf.pitch = (float)arpc_num(p, "pitch", 0);
    kf.distance = (float)arpc_num(p, "distance", 0);
    kf.fov = (float)arpc_num(p, "fov", 45);
    editor_model3d_anim_add_camera_keyframe(c->editor, m3_buffer(c), &kf);
    return m3_empty(c);
}

static bool m_model_anim_clear_camera(AgentRpcCall *c) {
    editor_model3d_anim_clear_camera(c->editor, m3_buffer(c));
    return m3_empty(c);
}

static bool m_model_anim_orbit_camera(AgentRpcCall *c) {
    const JsonValue *p = c->params;
    editor_model3d_anim_orbit_camera(c->editor, m3_buffer(c), m3_vec3(arpc_get(p, "target")), (float)arpc_num(p, "distance", 6),
                                     (float)arpc_num(p, "pitch", 30), (float)arpc_num(p, "fov", 45),
                                     (float)arpc_num(p, "duration", 4), (float)arpc_num(p, "start_yaw", 0),
                                     (float)arpc_num(p, "revolutions", 1));
    return m3_empty(c);
}

static bool m_model_anim_set_camera_time(AgentRpcCall *c) {
    editor_model3d_anim_set_camera_time(c->editor, m3_buffer(c), (float)arpc_num(c->params, "time", 0));
    return m3_empty(c);
}

static bool m_model_anim_add_object_keyframe(AgentRpcCall *c) {
    const JsonValue *p = c->params;
    Model3DObjectKeyframe kf;
    kf.time = (float)arpc_num(p, "time", 0);
    kf.position = m3_vec3(arpc_get(p, "position"));
    kf.rotation_deg = m3_vec3(arpc_get(p, "rotation"));
    kf.scale = arpc_has(p, "scale") ? m3_vec3(arpc_get(p, "scale")) : m3_vec3_of(1, 1, 1);
    editor_model3d_anim_add_object_keyframe(c->editor, m3_buffer(c), m3_object(c), &kf);
    return m3_empty(c);
}

static bool m_model_anim_clear_object_keyframes(AgentRpcCall *c) {
    editor_model3d_anim_clear_object_keyframes(c->editor, m3_buffer(c), m3_object(c));
    return m3_empty(c);
}

static bool m_model_anim_set_object_time(AgentRpcCall *c) {
    editor_model3d_anim_set_object_time(c->editor, m3_buffer(c), m3_object(c), (float)arpc_num(c->params, "time", 0));
    return m3_empty(c);
}

static bool m_model_anim_move_object(AgentRpcCall *c) {
    const JsonValue *p = c->params;
    editor_model3d_anim_move_object(c->editor, m3_buffer(c), m3_object(c), m3_vec3(arpc_get(p, "from")),
                                    m3_vec3(arpc_get(p, "to")), (float)arpc_num(p, "duration", 2));
    return m3_empty(c);
}

static bool m_model_undo(AgentRpcCall *c) {
    editor_model3d_undo(c->editor, m3_buffer(c));
    return m3_empty(c);
}

static bool m_model_redo(AgentRpcCall *c) {
    editor_model3d_redo(c->editor, m3_buffer(c));
    return m3_empty(c);
}

static bool m_model_set_view(AgentRpcCall *c) {
    const JsonValue *p = c->params;
    editor_model3d_set_view(c->editor, m3_buffer(c), arpc_has(p, "show_grid"), arpc_bool(p, "show_grid", false),
                            arpc_has(p, "wireframe"), arpc_bool(p, "wireframe", false), arpc_has(p, "snap"),
                            arpc_bool(p, "snap", false), arpc_has(p, "show_textures"), arpc_bool(p, "show_textures", false),
                            arpc_has(p, "unlit"), arpc_bool(p, "unlit", false));
    return m3_empty(c);
}

static bool m_model_frame_all(AgentRpcCall *c) {
    editor_model3d_frame_all(c->editor, m3_buffer(c));
    return m3_empty(c);
}

static bool m_model_set_transforms(AgentRpcCall *c) {
    const int buffer_id = m3_buffer(c);
    struct {
        Model3DTransformUpdate *items;
        size_t len, cap;
    } updates = {NULL, 0, 0};
    size_t count = 0;
    const JsonValue *items = arpc_items(arpc_get(c->params, "updates"), &count);
    for (size_t i = 0; i < count; i++) {
        const JsonValue *item = &items[i];
        Model3DTransformUpdate u;
        memset(&u, 0, sizeof u);
        u.object_id = arpc_int(item, "object_id", -1);
        u.has_position = arpc_has(item, "position");
        if (u.has_position) u.position = m3_vec3(arpc_get(item, "position"));
        u.has_rotation = arpc_has(item, "rotation");
        if (u.has_rotation) u.rotation_deg = m3_vec3(arpc_get(item, "rotation"));
        u.has_scale = arpc_has(item, "scale");
        if (u.has_scale) u.scale = m3_vec3(arpc_get(item, "scale"));
        array_push(&updates, u);
    }
    const int applied = editor_model3d_set_transforms_batch(c->editor, buffer_id, updates.items, updates.len);
    array_free(&updates);
    return m3_int_result(c, "applied", applied);
}

static bool m_model_set_materials(AgentRpcCall *c) {
    const int buffer_id = m3_buffer(c);
    struct {
        Model3DMaterialUpdate *items;
        size_t len, cap;
    } updates = {NULL, 0, 0};
    size_t count = 0;
    const JsonValue *items = arpc_items(arpc_get(c->params, "updates"), &count);
    for (size_t i = 0; i < count; i++) {
        Model3DMaterialUpdate u;
        memset(&u, 0, sizeof u);
        u.object_id = arpc_int(&items[i], "object_id", -1);
        u.color = m3_color(arpc_get(&items[i], "color"));
        array_push(&updates, u);
    }
    const int applied = editor_model3d_set_materials_batch(c->editor, buffer_id, updates.items, updates.len);
    array_free(&updates);
    return m3_int_result(c, "applied", applied);
}

static bool m_model_delete_objects(AgentRpcCall *c) {
    AgentRpcInts ids = {NULL, 0, 0};
    arpc_ints(c->params, "object_ids", &ids);
    const int deleted =
        editor_model3d_delete_objects_batch(c->editor, m3_buffer(c), ids.items, ids.len, arpc_bool(c->params, "cascade", false));
    array_free(&ids);
    return m3_int_result(c, "deleted", deleted);
}

static char m3_axis(const AgentRpcCall *c) {
    const StrView axis = arpc_str(c->params, "axis");
    return axis.len == 0 ? '\0' : axis.ptr[0];
}

static bool m_model_duplicate_mirrored(AgentRpcCall *c) {
    return m3_int_result(c, "object_id", editor_model3d_duplicate_mirrored(c->editor, m3_buffer(c), m3_object(c), m3_axis(c)));
}

static void m3_push_ints(JsonValue *arr, Model3DInts *ints) {
    json_set_array(arr);
    for (size_t i = 0; i < ints->len; i++) arpc_push_num(arr, ints->items[i]);
    free(ints->items);
    ints->items = NULL;
    ints->len = ints->cap = 0;
}

static bool m_model_radial_array(AgentRpcCall *c) {
    const char axis = m3_axis(c);
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_radial_array(c->editor, m3_buffer(c), m3_object(c), arpc_int(c->params, "count", 0), axis, &out);
    m3_push_ints(c->result, &out);
    return true;
}

static bool m_model_group_objects(AgentRpcCall *c) {
    AgentRpcInts ids = {NULL, 0, 0};
    arpc_ints(c->params, "object_ids", &ids);
    const int group = editor_model3d_group_objects(c->editor, m3_buffer(c), ids.items, ids.len);
    array_free(&ids);
    return m3_int_result(c, "group_id", group);
}

static bool m_model_set_parent(AgentRpcCall *c) {
    const int parent = arpc_has(c->params, "parent_id") ? arpc_int(c->params, "parent_id", -1) : -1;
    return m3_ok(c, editor_model3d_set_parent(c->editor, m3_buffer(c), m3_object(c), parent));
}

static const Model3DMesh *m3_object_mesh(AgentRpcCall *c, bool *found) {
    const Model3DSession *sess = m3_required(c, m3_buffer(c));
    *found = false;
    if (!sess) return NULL;
    const Model3DObject *obj = model3d_scene_find_object(&sess->scene, m3_object(c));
    if (!obj) {
        arpc_fail(c, -32602, "no such object");
        return NULL;
    }
    *found = true;
    if (obj->mesh_index >= 0 && obj->mesh_index < (int)sess->scene.meshes.len) return &sess->scene.meshes.items[obj->mesh_index];
    return NULL;
}

static bool m_model_list_vertices(AgentRpcCall *c) {
    bool found = false;
    const Model3DMesh *md = m3_object_mesh(c, &found);
    if (!found) return false;
    json_set_array(c->result);
    if (!md) return true;
    const bool has_normals = md->normals.len > 0;
    const int vertex_count = (int)(md->positions.len / 3);
    for (int v = 0; v < vertex_count; v++) {
        JsonValue *vj = json_array_push(c->result);
        json_set_object(vj);
        arpc_set_num(vj, "index", v);
        arpc_set_num(vj, "x", (double)md->positions.items[(size_t)v * 3 + 0]);
        arpc_set_num(vj, "y", (double)md->positions.items[(size_t)v * 3 + 1]);
        arpc_set_num(vj, "z", (double)md->positions.items[(size_t)v * 3 + 2]);
        if (has_normals) {
            arpc_set_num(vj, "nx", (double)md->normals.items[(size_t)v * 3 + 0]);
            arpc_set_num(vj, "ny", (double)md->normals.items[(size_t)v * 3 + 1]);
            arpc_set_num(vj, "nz", (double)md->normals.items[(size_t)v * 3 + 2]);
        }
    }
    return true;
}

static bool m_model_list_triangles(AgentRpcCall *c) {
    bool found = false;
    const Model3DMesh *md = m3_object_mesh(c, &found);
    if (!found) return false;
    json_set_array(c->result);
    if (!md) return true;
    const int triangle_count = (int)(md->indices.len / 3);
    for (int t = 0; t < triangle_count; t++) {
        JsonValue *tj = json_array_push(c->result);
        json_set_object(tj);
        arpc_set_num(tj, "index", t);
        arpc_set_num(tj, "a", (int)md->indices.items[(size_t)t * 3 + 0]);
        arpc_set_num(tj, "b", (int)md->indices.items[(size_t)t * 3 + 1]);
        arpc_set_num(tj, "c", (int)md->indices.items[(size_t)t * 3 + 2]);
    }
    return true;
}

static bool m_model_set_vertex_position(AgentRpcCall *c) {
    return m3_ok(c, editor_model3d_set_vertex_position(c->editor, m3_buffer(c), m3_object(c),
                                                       arpc_int(c->params, "vertex_index", -1),
                                                       m3_vec3(arpc_get(c->params, "position"))));
}

typedef bool (*M3VertexOp)(struct EditorState *, int, int, const int *, size_t);

static bool m3_vertex_op(AgentRpcCall *c, M3VertexOp op) {
    AgentRpcInts v = {NULL, 0, 0};
    arpc_ints(c->params, "vertex_indices", &v);
    const bool ok = op(c->editor, m3_buffer(c), m3_object(c), v.items, v.len);
    array_free(&v);
    return m3_ok(c, ok);
}

static bool m_model_delete_vertices(AgentRpcCall *c) { return m3_vertex_op(c, editor_model3d_delete_vertices); }
static bool m_model_merge_vertices(AgentRpcCall *c) { return m3_vertex_op(c, editor_model3d_merge_vertices); }
static bool m_model_make_face(AgentRpcCall *c) { return m3_vertex_op(c, editor_model3d_make_face); }

static bool m_model_recalculate_normals(AgentRpcCall *c) {
    return m3_ok(c, editor_model3d_recalculate_normals(c->editor, m3_buffer(c), m3_object(c)));
}

static bool m3_new_vertices(AgentRpcCall *c, Model3DInts *out) {
    json_set_object(c->result);
    m3_push_ints(arpc_set(c->result, "new_vertex_indices"), out);
    return true;
}

static bool m_model_subdivide_faces(AgentRpcCall *c) {
    AgentRpcInts v = {NULL, 0, 0};
    arpc_ints(c->params, "vertex_indices", &v);
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_subdivide_faces(c->editor, m3_buffer(c), m3_object(c), v.items, v.len, &out);
    array_free(&v);
    return m3_new_vertices(c, &out);
}

static bool m_model_extrude_faces(AgentRpcCall *c) {
    AgentRpcInts v = {NULL, 0, 0};
    arpc_ints(c->params, "vertex_indices", &v);
    const float distance = (float)arpc_num(c->params, "distance", 0.0);
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_extrude_faces(c->editor, m3_buffer(c), m3_object(c), v.items, v.len, distance, &out);
    array_free(&v);
    return m3_new_vertices(c, &out);
}

static bool m_model_dissolve_vertex(AgentRpcCall *c) {
    return m3_ok(c, editor_model3d_dissolve_vertex(c->editor, m3_buffer(c), m3_object(c), arpc_int(c->params, "vertex_index", -1)));
}

static bool m_model_inset_faces(AgentRpcCall *c) {
    AgentRpcInts v = {NULL, 0, 0};
    arpc_ints(c->params, "vertex_indices", &v);
    const float amount = (float)arpc_num(c->params, "amount", 0.0);
    Model3DInts out = {NULL, 0, 0};
    editor_model3d_inset_faces(c->editor, m3_buffer(c), m3_object(c), v.items, v.len, amount, &out);
    array_free(&v);
    return m3_new_vertices(c, &out);
}

static bool m_model_add_vertex(AgentRpcCall *c) {
    return m3_int_result(c, "vertex_index",
                         editor_model3d_add_vertex(c->editor, m3_buffer(c), m3_object(c), m3_vec3(arpc_get(c->params, "position"))));
}

static bool m_model_merge_by_distance(AgentRpcCall *c) {
    const float threshold = (float)arpc_num(c->params, "threshold", 0.0001);
    return m3_int_result(c, "removed_count",
                         editor_model3d_merge_by_distance(c->editor, m3_buffer(c), m3_object(c), threshold));
}

static bool m_model_flip_normals(AgentRpcCall *c) {
    return m3_ok(c, editor_model3d_flip_normals(c->editor, m3_buffer(c), m3_object(c)));
}

const AgentRpcMethod agent_rpc_model_methods[] = {
    {"model.new", m_model_new},
    {"model.primitiveInfo", m_model_primitive_info},
    {"model.listObjects", m_model_list_objects},
    {"model.sceneStats", m_model_scene_stats},
    {"model.addPrimitive", m_model_add_primitive},
    {"model.addLathe", m_model_add_lathe},
    {"model.addCustomMesh", m_model_add_custom_mesh},
    {"model.deleteObject", m_model_delete_object},
    {"model.duplicateObject", m_model_duplicate_object},
    {"model.setTransform", m_model_set_transform},
    {"model.setMaterial", m_model_set_material},
    {"model.addLight", m_model_add_light},
    {"model.setLight", m_model_set_light},
    {"model.deleteLight", m_model_delete_light},
    {"model.listLights", m_model_list_lights},
    {"model.setTexture", m_model_set_texture},
    {"model.renameObject", m_model_rename_object},
    {"model.setVisible", m_model_set_visible},
    {"model.select", m_model_select},
    {"model.getSelection", m_model_get_selection},
    {"model.cameraSet", m_model_camera_set},
    {"model.cameraGet", m_model_camera_get},
    {"model.animAddCameraKeyframe", m_model_anim_add_camera_keyframe},
    {"model.animClearCamera", m_model_anim_clear_camera},
    {"model.animOrbitCamera", m_model_anim_orbit_camera},
    {"model.animSetCameraTime", m_model_anim_set_camera_time},
    {"model.animAddObjectKeyframe", m_model_anim_add_object_keyframe},
    {"model.animClearObjectKeyframes", m_model_anim_clear_object_keyframes},
    {"model.animSetObjectTime", m_model_anim_set_object_time},
    {"model.animMoveObject", m_model_anim_move_object},
    {"model.undo", m_model_undo},
    {"model.redo", m_model_redo},
    {"model.setView", m_model_set_view},
    {"model.frameAll", m_model_frame_all},
    {"model.setTransforms", m_model_set_transforms},
    {"model.setMaterials", m_model_set_materials},
    {"model.deleteObjects", m_model_delete_objects},
    {"model.duplicateMirrored", m_model_duplicate_mirrored},
    {"model.radialArray", m_model_radial_array},
    {"model.groupObjects", m_model_group_objects},
    {"model.setParent", m_model_set_parent},
    {"model.listVertices", m_model_list_vertices},
    {"model.listTriangles", m_model_list_triangles},
    {"model.setVertexPosition", m_model_set_vertex_position},
    {"model.deleteVertices", m_model_delete_vertices},
    {"model.mergeVertices", m_model_merge_vertices},
    {"model.recalculateNormals", m_model_recalculate_normals},
    {"model.subdivideFaces", m_model_subdivide_faces},
    {"model.extrudeFaces", m_model_extrude_faces},
    {"model.dissolveVertex", m_model_dissolve_vertex},
    {"model.insetFaces", m_model_inset_faces},
    {"model.addVertex", m_model_add_vertex},
    {"model.makeFace", m_model_make_face},
    {"model.mergeByDistance", m_model_merge_by_distance},
    {"model.flipNormals", m_model_flip_normals},
    {NULL, NULL},
};

#endif  // !defined(__EMSCRIPTEN__) && !defined(_WIN32)
