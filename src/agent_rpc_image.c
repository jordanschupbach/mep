// The agent socket's image-editor methods (CHESS_SET_BENCHMARK_PLAN.md
// Phase 4): they mirror the 3D modeler's model.* surface shape
// (buffer_id-keyed sessions, plain {ok:true}/{...id} results, the same
// "not an image-editor buffer" error) so an agent can build a procedural
// texture, export it, and apply it via model.setTexture end to end with
// zero mouse/keyboard simulation.

#include "agent_rpc.h"

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)

#include <stdint.h>
#include <stdlib.h>

#include "agent_rpc_internal.h"
#include "editor_bridge.h"
#include "editor_imgedit.h"
#include "editor_state.h"
#include "image_procgen.h"

static int img_buffer(const AgentRpcCall *c) { return arpc_int(c->params, "buffer_id", -1); }

static const ImageEditorSession *img_required(AgentRpcCall *c, int buffer_id) {
    const ImageEditorSession *sess = editor_imgedit_find(c->editor, buffer_id);
    if (!sess) arpc_fail_int(c, -32602, "not an image-editor buffer: ", buffer_id);
    return sess;
}

static unsigned char img_channel(const JsonValue *color, const char *key, int fallback) {
    const int v = arpc_int(color, key, fallback);
    return (unsigned char)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// image.* methods' color params: a JSON {r,g,b,a} object, 0-255 ints, `a`
// optional (defaults fully opaque) -- ImageEditorSession's own RgbaColor
// convention (0-255 bytes), unlike the 3D modeler's 0-1 floats.
static bool img_color_param(AgentRpcCall *c, const char *key, RgbaColor *out) {
    const JsonValue *color = arpc_get(c->params, key);
    if (!arpc_is_object(color)) return arpc_fail_sv(c, -32602, "missing/invalid color param: ", sv_from_cstr(key));
    out->r = img_channel(color, "r", 0);
    out->g = img_channel(color, "g", 0);
    out->b = img_channel(color, "b", 0);
    out->a = img_channel(color, "a", 255);
    return true;
}

static ProcgenRgba8 img_procgen(RgbaColor c) {
    ProcgenRgba8 p;
    p.r = c.r;
    p.g = c.g;
    p.b = c.b;
    p.a = c.a;
    return p;
}

static bool img_ok(AgentRpcCall *c, bool ok) {
    json_set_object(c->result);
    arpc_set_bool(c->result, "ok", ok);
    return true;
}

static bool m_image_new(AgentRpcCall *c) {
    const int width = arpc_int(c->params, "width", 0);
    const int height = arpc_int(c->params, "height", 0);
    RgbaColor fill = {255, 255, 255, 255};
    if (arpc_has(c->params, "color") && !img_color_param(c, "color", &fill)) return false;
    const int buffer_id = editor_imgedit_new_buffer(c->editor, width, height, fill);
    if (buffer_id < 0) return arpc_fail(c, -32602, "width/height must both be > 0");
    json_set_object(c->result);
    arpc_set_num(c->result, "buffer_id", buffer_id);
    arpc_set_num(c->result, "width", width);
    arpc_set_num(c->result, "height", height);
    return true;
}

static bool m_image_info(AgentRpcCall *c) {
    const ImageEditorSession *sess = img_required(c, img_buffer(c));
    if (!sess) return false;
    json_set_object(c->result);
    arpc_set_num(c->result, "width", sess->width);
    arpc_set_num(c->result, "height", sess->height);
    arpc_set_num(c->result, "active_layer", sess->active_layer);
    JsonValue *layers = arpc_set(c->result, "layers");
    json_set_array(layers);
    for (size_t i = 0; i < sess->layers.len; i++) {
        const ImageEditorLayer *layer = &sess->layers.items[i];
        JsonValue *lj = json_array_push(layers);
        json_set_object(lj);
        arpc_set_str(lj, "name", str_view(&layer->name));
        arpc_set_bool(lj, "visible", layer->visible);
        arpc_set_num(lj, "opacity", (double)layer->opacity);
    }
    return true;
}

static bool m_image_new_layer(AgentRpcCall *c) {
    const int buffer_id = img_buffer(c);
    if (!img_required(c, buffer_id)) return false;
    editor_imgedit_add_layer_by_id(c->editor, buffer_id);
    ImageEditorSession *sess = editor_imgedit_find(c->editor, buffer_id);
    const int new_index = sess->active_layer;
    if (arpc_has(c->params, "name")) editor_imgedit_rename_layer(sess, new_index, arpc_str(c->params, "name"));
    json_set_object(c->result);
    arpc_set_num(c->result, "layer_index", new_index);
    return true;
}

static bool m_image_set_active_layer(AgentRpcCall *c) {
    ImageEditorSession *sess = editor_imgedit_find(c->editor, img_buffer(c));
    return img_ok(c, sess && editor_imgedit_set_active_layer(sess, arpc_int(c->params, "layer_index", -1)));
}

static bool m_image_export_png(AgentRpcCall *c) {
    const StrView path = arpc_str(c->params, "path");
    if (!editor_imgedit_export_png_by_id(c->editor, img_buffer(c), path)) {
        return arpc_fail_sv(c, -32000, "failed to export PNG: ", path);
    }
    json_set_object(c->result);
    arpc_set_str(c->result, "path", path);
    return true;
}

// Every image.fill* method: resolves the target layer's dimensions from
// the session (so callers only pass a buffer id), reads the two colors,
// then fills a width*height RGBA buffer and applies it to `layer_index`
// (default -1, the active layer).
typedef struct ImgFill {
    int buffer_id, width, height;
    RgbaColor a, b;
    unsigned char *pixels;
    size_t len;
} ImgFill;

static bool img_fill_begin(AgentRpcCall *c, ImgFill *fill) {
    fill->buffer_id = img_buffer(c);
    fill->pixels = NULL;
    fill->len = 0;
    const ImageEditorSession *sess = img_required(c, fill->buffer_id);
    if (!sess) return false;
    fill->width = sess->width;
    fill->height = sess->height;
    if (!img_color_param(c, "color_a", &fill->a) || !img_color_param(c, "color_b", &fill->b)) return false;
    return true;
}

static bool img_fill_alloc(ImgFill *fill) {
    if (fill->width <= 0 || fill->height <= 0) return false;
    fill->len = (size_t)fill->width * (size_t)fill->height * 4;
    fill->pixels = (unsigned char *)calloc(fill->len, 1);
    if (!fill->pixels) abort();
    return true;
}

static bool img_fill_finish(AgentRpcCall *c, ImgFill *fill) {
    const int layer_index = arpc_has(c->params, "layer_index") ? arpc_int(c->params, "layer_index", -1) : -1;
    const bool ok = editor_imgedit_apply_pixels_by_id(c->editor, fill->buffer_id, layer_index, fill->pixels, fill->len);
    free(fill->pixels);
    return img_ok(c, ok);
}

static float img_float(const AgentRpcCall *c, const char *key, float fallback) {
    return arpc_has(c->params, key) ? (float)arpc_num(c->params, key, (double)fallback) : fallback;
}

static uint32_t img_seed(const AgentRpcCall *c) {
    return (uint32_t)(arpc_has(c->params, "seed") ? arpc_int(c->params, "seed", 0) : 0);
}

static bool m_image_fill_gradient(AgentRpcCall *c) {
    ImgFill fill;
    if (!img_fill_begin(c, &fill)) return false;
    const StrView mode = arpc_has(c->params, "mode") ? arpc_str(c->params, "mode") : SV_LIT("linear");
    if (sv_eq_cstr(mode, "radial")) {
        if (img_fill_alloc(&fill))
            procgen_fill_radial_gradient(fill.pixels, fill.width, fill.height, img_procgen(fill.a), img_procgen(fill.b));
    } else if (sv_eq_cstr(mode, "linear")) {
        const float angle = img_float(c, "angle", 0.0f);
        if (img_fill_alloc(&fill))
            procgen_fill_linear_gradient(fill.pixels, fill.width, fill.height, img_procgen(fill.a), img_procgen(fill.b), angle);
    } else {
        return arpc_fail_sv(c, -32602, "unknown gradient mode (expected \"linear\" or \"radial\"): ", mode);
    }
    return img_fill_finish(c, &fill);
}

static bool m_image_fill_noise(AgentRpcCall *c) {
    ImgFill fill;
    if (!img_fill_begin(c, &fill)) return false;
    const float scale = img_float(c, "scale", 0.05f);
    const int octaves = arpc_has(c->params, "octaves") ? arpc_int(c->params, "octaves", 4) : 4;
    const uint32_t seed = img_seed(c);
    if (img_fill_alloc(&fill))
        procgen_fill_noise(fill.pixels, fill.width, fill.height, img_procgen(fill.a), img_procgen(fill.b), scale, octaves, seed);
    return img_fill_finish(c, &fill);
}

static bool m_image_fill_wood(AgentRpcCall *c) {
    ImgFill fill;
    if (!img_fill_begin(c, &fill)) return false;
    const float ring_scale = img_float(c, "ring_scale", 0.3f);
    const float warp = img_float(c, "warp", 6.0f);
    const uint32_t seed = img_seed(c);
    if (img_fill_alloc(&fill))
        procgen_fill_wood(fill.pixels, fill.width, fill.height, img_procgen(fill.a), img_procgen(fill.b), ring_scale, warp, seed);
    return img_fill_finish(c, &fill);
}

static bool m_image_fill_wood_turned(AgentRpcCall *c) {
    ImgFill fill;
    if (!img_fill_begin(c, &fill)) return false;
    const float ring_scale = img_float(c, "ring_scale", 4.0f);
    const float warp = img_float(c, "warp", 3.0f);
    const uint32_t seed = img_seed(c);
    if (img_fill_alloc(&fill))
        procgen_fill_wood_turned(fill.pixels, fill.width, fill.height, img_procgen(fill.a), img_procgen(fill.b), ring_scale,
                                 warp, seed);
    return img_fill_finish(c, &fill);
}

static bool m_image_fill_checkerboard(AgentRpcCall *c) {
    ImgFill fill;
    if (!img_fill_begin(c, &fill)) return false;
    const int squares_x = arpc_has(c->params, "squares_x") ? arpc_int(c->params, "squares_x", 8) : 8;
    const int squares_y = arpc_has(c->params, "squares_y") ? arpc_int(c->params, "squares_y", 8) : 8;
    if (img_fill_alloc(&fill))
        procgen_fill_checkerboard(fill.pixels, fill.width, fill.height, img_procgen(fill.a), img_procgen(fill.b), squares_x,
                                  squares_y);
    return img_fill_finish(c, &fill);
}

static bool m_image_fill_marble(AgentRpcCall *c) {
    ImgFill fill;
    if (!img_fill_begin(c, &fill)) return false;
    const float scale = img_float(c, "scale", 0.03f);
    const float turbulence = img_float(c, "turbulence", 6.0f);
    const uint32_t seed = img_seed(c);
    if (img_fill_alloc(&fill))
        procgen_fill_marble(fill.pixels, fill.width, fill.height, img_procgen(fill.a), img_procgen(fill.b), scale, turbulence,
                            seed);
    return img_fill_finish(c, &fill);
}

static bool m_image_blur(AgentRpcCall *c) {
    const int layer_index = arpc_has(c->params, "layer_index") ? arpc_int(c->params, "layer_index", -1) : -1;
    const int radius = arpc_has(c->params, "radius") ? arpc_int(c->params, "radius", 2) : 2;
    return img_ok(c, editor_imgedit_blur_layer_by_id(c->editor, img_buffer(c), layer_index, radius));
}

const AgentRpcMethod agent_rpc_image_methods[] = {
    {"image.new", m_image_new},
    {"image.info", m_image_info},
    {"image.newLayer", m_image_new_layer},
    {"image.setActiveLayer", m_image_set_active_layer},
    {"image.exportPng", m_image_export_png},
    {"image.fillGradient", m_image_fill_gradient},
    {"image.fillNoise", m_image_fill_noise},
    {"image.fillWood", m_image_fill_wood},
    {"image.fillWoodTurned", m_image_fill_wood_turned},
    {"image.fillCheckerboard", m_image_fill_checkerboard},
    {"image.fillMarble", m_image_fill_marble},
    {"image.blur", m_image_blur},
    {NULL, NULL},
};

#endif  // !defined(__EMSCRIPTEN__) && !defined(_WIN32)
