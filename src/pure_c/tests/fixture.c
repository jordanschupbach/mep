#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#include <unistd.h>
#else
#include <process.h>
#endif
#include "fixture.h"

// Feed one frame at a time through the editor's actual input dispatcher.
static int failures, character;
static GfxKey pressed, queued;
static bool control;
static Str scratch;
static bool is_pressed(GfxInputBackend *self, GfxKey key) {
    (void)self;
    return key != GFX_KEY_NONE && key == pressed;
}
static bool no_key(GfxInputBackend *self, GfxKey key) {
    (void)self;
    (void)key;
    return false;
}
static bool down(GfxInputBackend *self, GfxKey key) {
    (void)self;
    return control && (key == GFX_KEY_LEFT_CONTROL || key == pressed);
}
static GfxKey next_key(GfxInputBackend *self) {
    (void)self;
    GfxKey key = queued;
    queued = GFX_KEY_NONE;
    return key;
}
static int next_char(GfxInputBackend *self) {
    (void)self;
    int value = character;
    character = 0;
    return value;
}
static bool lost(GfxInputBackend *self) {
    (void)self;
    return false;
}
static bool no_mouse(GfxInputBackend *self, GfxMouseButton button) {
    (void)self;
    (void)button;
    return false;
}
static GfxVector2 origin(GfxInputBackend *self) {
    (void)self;
    return (GfxVector2){0, 0};
}
static const GfxInputBackendOps ops = {.is_key_pressed = is_pressed,
                                       .is_key_pressed_repeat = no_key,
                                       .is_key_down = down,
                                       .is_key_released = no_key,
                                       .get_key_pressed = next_key,
                                       .get_char_pressed = next_char,
                                       .window_focus_lost_this_frame = lost,
                                       .is_mouse_button_pressed = no_mouse,
                                       .is_mouse_button_down = no_mouse,
                                       .is_mouse_button_released = no_mouse,
                                       .get_mouse_position = origin,
                                       .get_mouse_wheel_move_v = origin};
static GfxInputBackend input = {&ops};
void test_setup(void) {
    Str tmp = STR_INIT;
    fs_temp_dir(&tmp);
#ifdef _WIN32
    int pid = _getpid();
#else
    int pid = (int)getpid();
#endif
    for (int i = 0; i < 100; i++) {
        char name[80];
        snprintf(name, sizeof name, "mep-editor-test-%d-%d", pid, i);
        scratch = path_join(str_view(&tmp), sv_from_cstr(name));
        if (fs_mkdir(str_cstr(&scratch))) break;
        str_free(&scratch);
    }
    str_free(&tmp);
    if (!scratch.len) {
        perror("editor test directory");
        exit(1);
    }
#ifdef _WIN32
    _putenv_s("XDG_DATA_HOME", str_cstr(&scratch));
#else
    setenv("XDG_DATA_HOME", str_cstr(&scratch), 1);
#endif
    GfxBackends backends = gfx_native_backend_set_backends(gfx_native_backend_set_new());
    backends.input = &input;
    gfx_set_backends(&backends);
}
int test_finish(void) {
    expect(fs_remove_all(str_cstr(&scratch)), "clean up temporary directory");
    str_free(&scratch);
    printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
void expect(bool ok, const char *label) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", label);
    if (!ok) failures++;
}
void type_char(EditorState *ed, int codepoint) {
    character = codepoint;
    ed_handle_input(ed);
    character = 0;
}
void press(EditorState *ed, GfxKey key) {
    queued = pressed = key;
    ed_handle_input(ed);
    queued = pressed = GFX_KEY_NONE;
}
void ctrl(EditorState *ed, GfxKey key) {
    control = true;
    press(ed, key);
    control = false;
}
void keys(EditorState *ed, const char *text) {
    for (; *text; text++) {
        if (*text == 27) {
            pressed = GFX_KEY_ESCAPE;
            ed_handle_input(ed);
            pressed = GFX_KEY_NONE;
        } else
            type_char(ed, (unsigned char)*text);
    }
}
Str test_path(const char *name) {
    return path_join(str_view(&scratch), sv_from_cstr(name));
}
void filename(EditorState *ed, int buf, const char *name) {
    Str path = test_path(name);
    ed_set_buffer_filename_for_lua(ed, buf, str_view(&path));
    str_free(&path);
}
void set_lines(EditorState *ed, int buf, const char *const *lines) {
    StrList list = STRLIST_INIT;
    for (; *lines; lines++)
        strlist_push_cstr(&list, *lines);
    ed_set_buffer_lines_for_lua(ed, buf, &list, false);
    strlist_free(&list);
}
bool lines_equal(EditorState *ed, int buf, const char *const *lines) {
    const StrList *actual = &ed_get_buffer(ed, buf)->lines;
    size_t i = 0;
    for (; lines[i]; i++)
        if (i >= actual->len || !sv_eq_cstr(str_view(&actual->items[i]), lines[i])) return false;
    return i == actual->len;
}
