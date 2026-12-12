#if !defined(_WIN32) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "persist.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/fs.h"

#if defined(_WIN32)
#include <direct.h>
#elif !defined(__EMSCRIPTEN__)
#include <sys/stat.h>
#endif

Str persist_data_dir(void) {
    Str base = STR_INIT;
#if !defined(__EMSCRIPTEN__)
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");
#if defined(_WIN32)
    if (!home || !*home) home = getenv("USERPROFILE");
#endif
    if (xdg && *xdg) {
        str_append_cstr(&base, xdg);
        str_append(&base, SV_LIT("/mep"));
    } else if (home && *home) {
        str_append_cstr(&base, home);
#if defined(__APPLE__)
        str_append(&base, SV_LIT("/Library/Application Support/mep"));
#else
        str_append(&base, SV_LIT("/.local/share/mep"));
#endif
    } else {
        return base;
    }
    if (!fs_mkdir_p(str_cstr(&base))) str_clear(&base);
#endif
    return base;
}

Str persist_agent_socket_dir(void) {
    Str dir = STR_INIT;
#if !defined(__EMSCRIPTEN__)
    Str base = persist_data_dir();
    if (base.len == 0) return dir;
    dir = base;
    str_append(&dir, SV_LIT("/agent-sockets"));
    // 0700, not fs_mkdir_p's 0777: the sockets in here take commands.
#if defined(_WIN32)
    _mkdir(str_cstr(&dir));
#else
    mkdir(str_cstr(&dir), 0700);
#endif
#endif
    return dir;
}

bool persist_read_json_file(const char *path, JsonValue *out) {
#if defined(__EMSCRIPTEN__)
    (void)path;
    (void)out;
    return false;
#else
    Str text = STR_INIT;
    bool ok = fs_read_file(path, &text) && json_parse(str_view(&text), out);
    str_free(&text);
    return ok;
#endif
}

bool persist_write_json_file(const char *path, const JsonValue *value) {
#if defined(__EMSCRIPTEN__)
    (void)path;
    (void)value;
    return false;
#else
    Str text = STR_INIT;
    json_dump(&text, value);
    bool ok = fs_write_file(path, str_view(&text));
    str_free(&text);
    return ok;
#endif
}

bool persist_write_json_file_atomic(const char *path, const JsonValue *value) {
#if defined(__EMSCRIPTEN__)
    (void)path;
    (void)value;
    return false;
#else
    Str tmp = str_from_cstr(path);
    str_append(&tmp, SV_LIT(".tmp"));
    Str text = STR_INIT;
    json_dump(&text, value);
    // fs_write_file checks the write and the close, where a full disk shows.
    bool ok = fs_write_file(str_cstr(&tmp), str_view(&text));
    if (ok) ok = fs_rename(str_cstr(&tmp), path);
    if (!ok) remove(str_cstr(&tmp));
    str_free(&text);
    str_free(&tmp);
    return ok;
#endif
}

bool persist_valid_window_size(int width, int height) {
    return width >= PERSIST_MIN_WINDOW_DIMENSION && width <= PERSIST_MAX_WINDOW_DIMENSION &&
           height >= PERSIST_MIN_WINDOW_DIMENSION && height <= PERSIST_MAX_WINDOW_DIMENSION;
}

bool persist_valid_font_size(float font_size) {
    return isfinite(font_size) && font_size > 0.0f && font_size <= PERSIST_MAX_FONT_SIZE;
}

Str persist_window_state_path(StrView data_dir) {
    Str s = str_from(data_dir);
    str_append(&s, SV_LIT("/window.json"));
    return s;
}

static double member_number(const JsonValue *doc, const char *key, double fallback) {
    const JsonValue *v = json_object_get(doc, sv_from_cstr(key));
    return v && v->type == JSON_NUMBER ? v->number : fallback;
}

bool persist_read_window_state(StrView data_dir, PersistWindowState *out) {
    if (data_dir.len == 0 || out == NULL) return false;
    Str path = persist_window_state_path(data_dir);
    JsonValue doc;
    json_init(&doc);
    bool ok = persist_read_json_file(str_cstr(&path), &doc) && doc.type == JSON_OBJECT;
    str_free(&path);
    if (ok) {
        // as_int's truncation, as the C++ read it.
        const int width = (int)member_number(&doc, "width", 0);
        const int height = (int)member_number(&doc, "height", 0);
        ok = persist_valid_window_size(width, height);
        if (ok) {
            out->width = width;
            out->height = height;
            const JsonValue *m = json_object_get(&doc, SV_LIT("maximized"));
            out->maximized = m && m->type == JSON_BOOL ? m->boolean : false;
            // The zoom is reported separately from the size rather than failing the
            // whole read with it: a file written by a build that didn't save zoom yet
            // still has a window size worth honouring.
            const float font_size = (float)member_number(&doc, "font_size", 0.0);
            out->font_size = persist_valid_font_size(font_size) ? font_size : 0.0f;
        }
    }
    json_free(&doc);
    return ok;
}

bool persist_write_window_state(StrView data_dir, const PersistWindowState *state) {
    if (data_dir.len == 0 || !persist_valid_window_size(state->width, state->height)) return false;
    JsonValue doc;
    json_init(&doc);
    json_set_object(&doc);
    json_set_number(json_object_set(&doc, SV_LIT("width")), state->width);
    json_set_number(json_object_set(&doc, SV_LIT("height")), state->height);
    json_set_bool(json_object_set(&doc, SV_LIT("maximized")), state->maximized);
    if (persist_valid_font_size(state->font_size))
        json_set_number(json_object_set(&doc, SV_LIT("font_size")), (double)state->font_size);
    Str path = persist_window_state_path(data_dir);
    const bool ok = persist_write_json_file(str_cstr(&path), &doc);
    str_free(&path);
    json_free(&doc);
    return ok;
}
