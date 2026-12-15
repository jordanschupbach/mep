#include "driver.h"
#include "agent_rpc_internal.h"

#ifndef __EMSCRIPTEN__
static bool fail(Str *error, const char *message) {
    str_set(error, sv_from_cstr(message));
    return false;
}

static bool screenshot(JsonValue *result, Str *error) {
    static unsigned counter;
    Str dir = persist_data_dir();
    bool ok = false;
    if (dir.len) {
        str_append_cstr(&dir, "/agent-screenshots");
#ifdef _WIN32
        fs_mkdir(str_cstr(&dir));
#else
        mkdir(str_cstr(&dir), 0700);
#endif
        str_appendf(&dir, "/shot-%lld-%03u.png", (long long)time(NULL), counter++);
        int w = gfx_get_screen_width(), h = gfx_get_screen_height();
        unsigned char *pixels = gfx_read_screen_pixels(w, h);
        if (pixels) {
            GfxImage img = {pixels, w, h, 1, GFX_PIXEL_FORMAT_R8G8B8A8};
            ok = gfx_export_image(img, str_cstr(&dir));
            gfx_unload_image(img);
            if (ok) arpc_set_str(result, "path", str_view(&dir));
        }
    }
    str_free(&dir);
    return ok || fail(error, "screenshot failed (no data directory, or the PNG write failed)");
}

static int button(const JsonValue *params) {
    StrView name = arpc_str(params, "button");
    if (sv_eq_cstr(name, "middle")) return 2;
    if (sv_eq_cstr(name, "right")) return 3;
    return 1;
}

static void drag(const JsonValue *params) {
    int x1 = arpc_int(params, "x1", 0), y1 = arpc_int(params, "y1", 0);
    int x2 = arpc_int(params, "x2", 0), y2 = arpc_int(params, "y2", 0);
    int b = button(params), steps = arpc_int(params, "steps", 12);
    if (steps < 1) steps = 1;
    ui_input_queue_mouse_button(x1, y1, b, true);
    for (int i = 0; i < steps; ++i) {
        float t = (float)(i + 1) / (float)steps;
        ui_input_queue_mouse_move(x1 + (int)((float)(x2 - x1) * t), y1 + (int)((float)(y2 - y1) * t));
    }
    ui_input_queue_mouse_button(x2, y2, b, false);
}

static void hint_state(JsonValue *result) {
    arpc_set_bool(result, "active", g_hint_mode_active);
    arpc_set_str(result, "typed", str_view(&g_hint_typed));
}

static bool ui_method(void *ctx, const JsonValue *p, JsonValue *result, Str *error) {
    const char *method = ctx;
    json_set_object(result);
    int x = arpc_int(p, "x", 0), y = arpc_int(p, "y", 0);
    if (!strcmp(method, "ui.screenshot")) return screenshot(result, error);
    if (!strcmp(method, "ui.mouse_move")) agent_ui_mouse_move(x, y);
    else if (!strcmp(method, "ui.mouse_down")) agent_ui_mouse_button(x, y, button(p), true);
    else if (!strcmp(method, "ui.mouse_up")) agent_ui_mouse_button(x, y, button(p), false);
    else if (!strcmp(method, "ui.mouse_click")) {
        int b = button(p), count = arpc_int(p, "clicks", 1);
        if (count < 1) count = 1;
        for (int i = 0; i < count; ++i) {
            ui_input_queue_mouse_button(x, y, b, true);
            ui_input_queue_mouse_button(x, y, b, false);
        }
    } else if (!strcmp(method, "ui.mouse_drag")) drag(p);
    else if (!strcmp(method, "ui.scroll")) agent_ui_scroll(x, y, arpc_int(p, "delta", 0));
    else if (!strcmp(method, "ui.key_down") || !strcmp(method, "ui.key_up")) {
        if (!agent_ui_key_event(arpc_str(p, "key"), !strcmp(method, "ui.key_down")))
            return fail(error, "unresolved key name");
    } else if (!strcmp(method, "ui.key_press")) {
        StrView key = arpc_str(p, "key");
        ui_input_queue_key(key, true);
        ui_input_queue_key(key, false);
    } else if (!strcmp(method, "ui.type_text")) {
        StrView text = arpc_str(p, "text");
        for (size_t i = 0; i < text.len; ++i) ui_input_queue_char(text.ptr[i]);
    } else if (!strcmp(method, "ui.hints")) {
        StrView scope = arpc_str_or(p, "scope", "links");
        if (sv_eq_cstr(scope, "all")) {
            if (!g_hint_mode_active) {
                CollectHintTargets();
                g_hint_mode_active = g_hint_targets.len != 0;
            }
        } else if (sv_eq_cstr(scope, "links")) ed_request_link_hints(&g_editor);
        else return fail(error, "scope must be \"links\" or \"all\"");
    } else if (!strcmp(method, "ui.hint_targets")) {
        hint_state(result);
        JsonValue *targets = arpc_set(result, "targets");
        json_set_array(targets);
        for (size_t i = 0; i < g_hint_targets.len; ++i) {
            HintTarget *t = &g_hint_targets.items[i];
            GfxRectangle badge = HintBadgeRect(t);
            JsonValue *entry = json_array_push(targets);
            arpc_set_str(entry, "label", str_view(&t->label));
            arpc_set_num(entry, "x", (double)badge.x);
            arpc_set_num(entry, "y", (double)badge.y);
        }
    } else if (!strcmp(method, "ui.hint_pick")) {
        if (!g_hint_mode_active) return fail(error, "hint mode is not active (call ui.hints first)");
        StrView label = arpc_str(p, "label");
        if (!label.len) return fail(error, "label is required");
        for (size_t i = 0; i < label.len; ++i)
            if (HintModeTypeChar((unsigned char)label.ptr[i])) break;
        hint_state(result);
    } else if (!strcmp(method, "ui.hint_cancel")) CancelHintMode();
    return true;
}

void RegisterUiAutomationMethods(void) {
    static char *const methods[] = {
        "ui.screenshot", "ui.mouse_move", "ui.mouse_down", "ui.mouse_up", "ui.mouse_click", "ui.mouse_drag",
        "ui.scroll", "ui.key_down", "ui.key_up", "ui.key_press", "ui.type_text", "ui.hints", "ui.hint_targets",
        "ui.hint_pick", "ui.hint_cancel"
    };
    for (size_t i = 0; i < sizeof methods / sizeof *methods; ++i)
        agent_ui_method_register(sv_from_cstr(methods[i]), (AgentUiMethod){ui_method, methods[i], NULL});
}

static int bounded(int x, int lo, int hi) { return x < lo ? lo : x > hi ? hi : x; }

static bool render_model(void *ctx, const JsonValue *p, JsonValue *result, Str *error) {
    int id = arpc_int(p, "buffer_id", -1);
    Model3DSession *s = ed_get_model3_d_mutable(&g_editor, id);
    if (!s) {
        str_appendf(error, "not a 3D-modeler buffer: %d", id);
        return false;
    }
    StrView path = arpc_str(p, "path");
    if (!path.len) return fail(error, "path is required");
    int w = bounded(arpc_int(p, "width", 1024), 16, 4096);
    int h = bounded(arpc_int(p, "height", 768), 16, 4096);
    int samples = bounded(arpc_int(p, "supersample", kModel3DDefaultSupersample), 1, 4);
    bool grid = arpc_bool(p, "show_grid", s->show_grid);
    bool wire = arpc_bool(p, "wireframe", s->wireframe);
    bool textures = arpc_bool(p, "show_textures", s->show_textures);
    bool unlit = arpc_bool(p, "unlit", s->unlit);
    int fps = bounded(arpc_int(p, "fps", 30), 1, 120);
    if (ctx) {
        int quality = bounded(arpc_int(p, "quality", 85), 1, 100);
        Str reason = {0};
        bool ok = Model3DRenderAnimationToVideoFile(id, path, fps, w, h, quality, grid, wire, textures, unlit, samples, &reason);
        if (!ok) str_appendf(error, "failed to render animation: %s", str_cstr(&reason));
        str_free(&reason);
        if (!ok) return false;
    } else if (!Model3DRenderToImageFile(id, path, w, h, arpc_bool(p, "transparent", false), grid, wire, textures, unlit, samples)) {
        str_set(error, SV_LIT("failed to write image: "));
        str_append(error, path);
        return false;
    }
    json_set_object(result);
    arpc_set_str(result, "path", path);
    arpc_set_num(result, "width", w);
    arpc_set_num(result, "height", h);
    if (ctx) arpc_set_num(result, "fps", fps);
    return true;
}

void RegisterModel3DAgentMethods(void) {
    static bool video = true;
    agent_ui_method_register(SV_LIT("model.renderToImage"), (AgentUiMethod){render_model, NULL, NULL});
    agent_ui_method_register(SV_LIT("model.renderAnimationToVideo"), (AgentUiMethod){render_model, &video, NULL});
}
#endif
