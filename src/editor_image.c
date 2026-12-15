#include "editor_image.h"
#include "editor_state.h"
#include "base/mem.h"
#include "base/fs.h"
#include "gfx/input.h"
#include "svg_raster.h"

#include <math.h>

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

ImageSession *editor_image_find(const EditorState *editor, int buffer_id) {
    ImageSession **slot = intmap_get(&editor->images_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

ImageSession *editor_image_at(const EditorState *editor, size_t index) {
    ImageSession **slot = intmap_value_at(&editor->images_, index);
    return *slot;
}

size_t editor_image_count(const EditorState *editor) { return intmap_len(&editor->images_); }

void editor_image_store(EditorState *editor, int buffer_id, ImageData *doc) {
    IntMap *images = &editor->images_;
    if (!images->core.value_size) intmap_init(images, sizeof(ImageSession *));
    bool added;
    ImageSession **slot = intmap_put(images, (uint64_t)buffer_id, &added);
    if (added) {
        ImageSession *session = xmalloc(sizeof *session);
        *session = (ImageSession){.buffer_id = buffer_id, .doc = xmalloc(sizeof *doc), .zoom = 1.0f, .fit_to_pane = true};
        image_data_init(session->doc);
        *slot = session;
    }
    ImageSession *session = *slot;
    image_data_free(session->doc);
    *session->doc = *doc;
    image_data_init(doc);
    session->pan_x = 0;
    session->pan_y = 0;
    session->decode_generation++;
}

static void free_session(ImageSession *session) {
    image_data_free(session->doc);
    free(session->doc);
    free(session);
}

void editor_image_remove(EditorState *editor, int buffer_id) {
    ImageSession *session;
    if (intmap_remove(&editor->images_, (uint64_t)buffer_id, &session)) free_session(session);
}

void editor_image_free_all(EditorState *editor) {
    for (size_t i = 0; i < editor_image_count(editor); ++i)
        free_session(editor_image_at(editor, i));
    intmap_free(&editor->images_);
}

static float clamp_zoom(float zoom) {
    return zoom < 0.05f ? 0.05f : zoom > 20.0f ? 20.0f : zoom;
}

void editor_image_pan_limits(const ImageSession *session, int *x, int *y) {
    const ImageData *doc = session->doc;
    *x = doc ? (int)((float)doc->width * session->zoom) - session->viewport_w : 0;
    *y = doc ? (int)((float)doc->height * session->zoom) - session->viewport_h : 0;
    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
}

static int clamp_axis(int offset, int limit) {
    return offset < 0 ? 0 : offset > limit ? limit : offset;
}

static void clamp_pan(ImageSession *session) {
    int x, y;
    editor_image_pan_limits(session, &x, &y);
    session->pan_x = clamp_axis(session->pan_x, x);
    session->pan_y = clamp_axis(session->pan_y, y);
}

void editor_image_resize(ImageSession *session, int w, int h) {
    if (!session) return;
    session->viewport_w = w;
    session->viewport_h = h;
    const ImageData *doc = session->doc;
    if (session->fit_to_pane && doc && doc->width > 0 && doc->height > 0 && w > 0 && h > 0) {
        session->zoom = clamp_zoom(fminf((float)w / (float)doc->width, (float)h / (float)doc->height));
        session->pan_x = 0;
        session->pan_y = 0;
    } else {
        clamp_pan(session);
    }
}

void editor_image_zoom(ImageSession *session, float zoom) {
    if (!session->doc || session->doc->width <= 0 || session->doc->height <= 0) return;
    zoom = clamp_zoom(zoom);
    const float ratio = zoom / session->zoom;
    const float half_w = (float)session->viewport_w / 2.0f;
    const float half_h = (float)session->viewport_h / 2.0f;
    const float center_x = (float)session->pan_x + half_w;
    const float center_y = (float)session->pan_y + half_h;
    session->zoom = zoom;
    session->pan_x = (int)(center_x * ratio - half_w);
    session->pan_y = (int)(center_y * ratio - half_h);
    clamp_pan(session);
}

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
static bool ffmpeg_to_png(StrView path, Str *png, bool *missing) {
    *missing = false;
    char out_path[] = "/tmp/mep-image-XXXXXX.png";
    const int fd = mkstemps(out_path, 4);
    if (fd < 0) return false;
    close(fd);
    Str input = str_from(path);
    char *argv[] = {"ffmpeg", "-v", "error", "-nostdin", "-y", "-i", input.ptr,
                    "-frames:v", "1", "-c:v", "png", "-f", "image2", out_path, NULL};
    posix_spawn_file_actions_t actions;
    bool ok = false;
    if (posix_spawn_file_actions_init(&actions) == 0) {
        int rc = posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
        if (!rc) rc = posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
        pid_t pid;
        if (!rc) rc = posix_spawnp(&pid, "ffmpeg", &actions, NULL, argv, environ);
        if (rc) {
            *missing = true;
        } else {
            int status;
            pid_t done;
            do {
                done = waitpid(pid, &status, 0);
            } while (done < 0 && errno == EINTR);
            if (done == pid && WIFEXITED(status)) {
                const int code = WEXITSTATUS(status);
                *missing = code == 127;
                if (!code) ok = fs_read_file(out_path, png) && png->len > 0;
            }
        }
        posix_spawn_file_actions_destroy(&actions);
    }
    str_free(&input);
    unlink(out_path);
    return ok;
}
#endif

bool editor_image_decode(const EditorState *editor, StrView path, const unsigned char *bytes, size_t len,
                         ImageData *doc, Str *error) {
    if (image_data_load(doc, bytes, len)) return true;
    if (image_is_svg_path(path) || svg_raster_looks_like_svg(bytes, len)) {
        unsigned char *rgba = NULL;
        int width = 0, height = 0;
        if (!svg_raster_rasterize(bytes, len, &rgba, &width, &height, error, editor->svg_font_, editor->svg_font_len_,
                                  4096, 1024)) return false;
        // The rasterizer already returns owned RGBA8 storage of this size.
        free(doc->pixels);
        doc->pixels = rgba;
        doc->width = width;
        doc->height = height;
        return true;
    }
    if (image_is_converted_path(path)) {
        const StrView ext = path_extension(path);
#if defined(__EMSCRIPTEN__) || defined(_WIN32)
        str_set(error, SV_LIT("."));
        str_append(error, ext);
        str_append(error, SV_LIT(" images aren't supported in this build"));
        return false;
#else
        Str png = STR_INIT;
        bool missing;
        const bool converted = ffmpeg_to_png(path, &png, &missing);
        const bool ok = converted && image_data_load(doc, (const unsigned char *)png.ptr, png.len);
        str_free(&png);
        if (ok) return true;
        if (!converted) {
            str_set(error, missing ? SV_LIT("opening .") : SV_LIT("ffmpeg couldn't read this ."));
            str_append(error, ext);
            str_append(error, missing ? SV_LIT(" images needs ffmpeg, which isn't installed") : SV_LIT(" file"));
            return false;
        }
#endif
    }
    str_set(error, str_view(&doc->error));
    return false;
}

static bool held(GfxKey key) {
    return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key);
}

static bool control_down(void) {
    return gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
}

EditorImageAction editor_image_input(ImageSession *session, bool svg, bool has_which_key, int leader, int *lua_ref) {
    const bool left = held(GFX_KEY_H);
    const bool right = held(GFX_KEY_L);
    if (left && session->nav_prev_ref) {
        *lua_ref = session->nav_prev_ref;
        return EDITOR_IMAGE_LUA;
    }
    if (right && session->nav_next_ref) {
        *lua_ref = session->nav_next_ref;
        return EDITOR_IMAGE_LUA;
    }

    const int pan_step = 40;
    int max_x, max_y;
    editor_image_pan_limits(session, &max_x, &max_y);
    if (left || held(GFX_KEY_LEFT)) {
        session->pan_x = clamp_axis(session->pan_x - pan_step, max_x);
    }
    if (right || held(GFX_KEY_RIGHT)) {
        session->pan_x = clamp_axis(session->pan_x + pan_step, max_x);
    }
    if (held(GFX_KEY_K) || held(GFX_KEY_UP)) {
        session->pan_y = clamp_axis(session->pan_y - pan_step, max_y);
    }
    if (held(GFX_KEY_J) || held(GFX_KEY_DOWN)) {
        session->pan_y = clamp_axis(session->pan_y + pan_step, max_y);
    }
    if (control_down()) {
        if (held(GFX_KEY_D)) {
            session->pan_y = clamp_axis(session->pan_y + session->viewport_h / 2, max_y);
        }
        if (held(GFX_KEY_U)) {
            session->pan_y = clamp_axis(session->pan_y - session->viewport_h / 2, max_y);
        }
        if (gfx_is_key_pressed(GFX_KEY_R)) session->theme_colors = !session->theme_colors;
        if (gfx_is_key_pressed(GFX_KEY_E) && svg) return EDITOR_IMAGE_TOGGLE_SVG;
    }

    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp == ':') return EDITOR_IMAGE_COMMAND;
        if (cp == leader && has_which_key) return EDITOR_IMAGE_WHICH_KEY;
        if (cp == '+' || cp == '-') {
            session->fit_to_pane = false;
            editor_image_zoom(session, cp == '+' ? session->zoom * 1.25f : session->zoom / 1.25f);
        } else if (cp == '=' && session->doc && session->doc->width > 0 && session->doc->height > 0 &&
                   session->viewport_w > 0 && session->viewport_h > 0) {
            session->fit_to_pane = true;
            editor_image_resize(session, session->viewport_w, session->viewport_h);
        } else if (cp == 'e') {
            return EDITOR_IMAGE_EDIT;
        } else if (cp == 'I' && session->return_ref) {
            *lua_ref = session->return_ref;
            return EDITOR_IMAGE_LUA;
        }
    }
    return EDITOR_IMAGE_NONE;
}

void editor_image_wheel(ImageSession *session, float dx, float dy) {
    if (!session) return;
    if (control_down() && dy != 0.0f) {
        session->fit_to_pane = false;
        editor_image_zoom(session, session->zoom * powf(1.25f, dy));
        return;
    }
    int max_x, max_y;
    editor_image_pan_limits(session, &max_x, &max_y);
    if (dy != 0.0f) session->pan_y = clamp_axis(session->pan_y + (int)(-dy * 50.0f), max_y);
    if (dx != 0.0f) session->pan_x = clamp_axis(session->pan_x + (int)(dx * 50.0f), max_x);
}
