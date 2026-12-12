#ifndef MEP_GFX_BACKEND_H
#define MEP_GFX_BACKEND_H

// The Implementor side of the bridge: one small abstract interface per
// subsystem (platform/window, input, audio, 2D rendering, text, 3D
// rendering). gfx/backend_native.cpp implements all six, on an in-house
// X11/GLX windowing/input layer + OpenGL + an in-house ALSA audio backend
// (this app's raylib dependency was fully removed in Stage B10 -- see
// PLAN; miniaudio was later removed too, see MINIAUDIO_REMOVAL_PLAN.md;
// GLFW was removed last, see GLFW_REMOVAL_PLAN.md). Everything in src/
// outside gfx/ talks only to the free-function facades in gfx/platform.h,
// gfx/input.h, etc. -- never to these interfaces or to a concrete backend
// directly.
//
// In C each interface is an ops table: a backend object starts with
// `const Gfx<X>BackendOps *ops`, and every op takes that object as `self`.
// An op left NULL gets the behaviour the comment beside it gives (the
// old C++ default). C++ backends keep implementing the I<X>Backend
// classes at the bottom, and gfx::ToC() wraps each for the registry.

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/defaults.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

MEP_BEGIN_C_STRUCT_RETURNS

// `log_level` is one of the GFX_LOG_* constants in gfx/types.h.
typedef void (*GfxTraceLogCallback)(int log_level, const char *text, va_list args);

typedef struct GfxPlatformBackend GfxPlatformBackend;

typedef struct GfxPlatformBackendOps {
    void (*init_window)(GfxPlatformBackend *self, int width, int height, const char *title);
    void (*close_window)(GfxPlatformBackend *self);
    bool (*is_window_ready)(GfxPlatformBackend *self);
    bool (*window_should_close)(GfxPlatformBackend *self);
    void (*set_window_resizable)(GfxPlatformBackend *self);
    void (*maximize_window)(GfxPlatformBackend *self);
    // Whether the window manager currently has the window maximized. Needed
    // to persist window geometry across runs: a maximized window's size is
    // the screen's, so "maximized" has to be saved as a state of its own
    // rather than as a size (see persist.h's WindowState).
    bool (*is_window_maximized)(GfxPlatformBackend *self);
    // Full screen (no window-manager frame, covering the monitor) or back.
    // A request to the window manager, so it lands a frame or two later
    // (the next frame's screen size shows it). A no-op where unsupported.
    void (*set_window_fullscreen)(GfxPlatformBackend *self, bool on);  // NULL: does nothing
    // The window manager's title bar (on macOS: the strip with the
    // close/minimize/zoom buttons). Windows and macOS start without one;
    // other backends report unsupported and the setter is a no-op.
    bool (*supports_window_title_bar_toggle)(GfxPlatformBackend *self);  // NULL: returns false
    bool (*is_window_title_bar_visible)(GfxPlatformBackend *self);  // NULL: returns true
    void (*set_window_title_bar_visible)(GfxPlatformBackend *self, bool visible);  // NULL: does nothing
    // While another program's window is embedded in mep's with the pointer
    // passing straight to it (a web page in a mepml block), X would deliver
    // mep's keys to that window whenever the pointer rests over it (keys go
    // to the window under the pointer when the focus is on an ancestor of
    // it). `on` keeps the keyboard on a small window of mep's own beside
    // it instead -- a focus proxy, as XEmbed embedders do. A no-op where
    // there is no such problem.
    void (*set_keyboard_focus_proxy)(GfxPlatformBackend *self, bool on);  // NULL: does nothing
    void (*set_target_fps)(GfxPlatformBackend *self, int fps);
    // Whether this frame's WindowShouldClose poll took any window-system
    // event (input, a resize, focus, an expose) -- and a sleep until the
    // next one arrives or `timeout_sec` passes. An idle mep uses the pair
    // to stop redrawing (main()'s loop); a backend without them (wasm)
    // simply keeps rendering every frame.
    bool (*events_this_frame)(GfxPlatformBackend *self);  // NULL: returns true
    // `extra_fd` (>= 0) also ends the wait when it becomes readable.
    void (*wait_events)(GfxPlatformBackend *self, double timeout_sec, int extra_fd);  // NULL: does nothing
    int (*get_screen_width)(GfxPlatformBackend *self);
    int (*get_screen_height)(GfxPlatformBackend *self);
    double (*get_time)(GfxPlatformBackend *self);
    float (*get_frame_time)(GfxPlatformBackend *self);
    void (*set_exit_key)(GfxPlatformBackend *self, GfxKey key);  // Key::None disables the default Escape-quits-app behavior
    char *(*get_clipboard_text)(GfxPlatformBackend *self, size_t *out_len);  // malloc'd, NUL-terminated, length in *out_len; caller frees
    void (*set_clipboard_text)(GfxPlatformBackend *self, const char *text, size_t text_len);
    void (*set_mouse_cursor)(GfxPlatformBackend *self, GfxMouseCursor cursor);
    // Native window handle -- on the native backend, a
    // gfx::NativeWindowHandle* (an X11 Display*/Window pair, see
    // gfx/native_window_handle.h) passed straight through to
    // agent_ui_input.cpp's Init(), which unpacks it directly instead of
    // resolving it from a GLFW/raylib window handle (GLFW_REMOVAL_PLAN.md).
    void *(*get_native_window_handle)(GfxPlatformBackend *self);
    // Redirects the backend's own internal diagnostic logging (raylib's
    // TraceLog calls today -- texture/font/shader load chatter) to a
    // caller-supplied sink instead of stdout; see main.cpp's
    // SetUpTraceLogFile for why (thousands of lines of icon-font glyph
    // warnings per launch otherwise). `log_level` is one of the
    // gfx::kLog* constants in gfx/types.h.
    void (*set_trace_log_callback)(GfxPlatformBackend *self, GfxTraceLogCallback callback);
} GfxPlatformBackendOps;

struct GfxPlatformBackend {
    const GfxPlatformBackendOps *ops;
};

typedef struct GfxInputBackend GfxInputBackend;

typedef struct GfxInputBackendOps {
    bool (*is_key_pressed)(GfxInputBackend *self, GfxKey key);
    bool (*is_key_pressed_repeat)(GfxInputBackend *self, GfxKey key);
    // The OS's own keyboard auto-repeat settings, if this platform can be
    // asked: `delay_sec` is how long a key must be held before it starts
    // repeating, `interval_sec` the gap between repeats once it does.
    // Returns false (leaving both outputs untouched) when the platform
    // exposes no way to ask -- the browser doesn't, so the wasm backend
    // never answers -- and the caller then has to supply its own default.
    //
    // Deliberately *not* a cap on anything. A caller that runs its own
    // repeat timer off IsKeyDown (mep's h/j/k/l and arrow-key motion
    // repeat does exactly that, see Editor::HandleNormalInput) uses this
    // only as the default rate it inherits, so it still matches the
    // system by default while staying free to exceed it -- which is the
    // point on a platform whose own repeat rate is capped well below
    // what a fast typist wants (macOS).
    bool (*get_key_repeat_rate)(GfxInputBackend *self, double *delay_sec, double *interval_sec);  // NULL: returns false
    bool (*is_key_down)(GfxInputBackend *self, GfxKey key);
    bool (*is_key_released)(GfxInputBackend *self, GfxKey key);
    GfxKey (*get_key_pressed)(GfxInputBackend *self);  // drains one queued key-down event per call, Key::None when empty
    int (*get_char_pressed)(GfxInputBackend *self);  // drains one queued Unicode codepoint per call, 0 when empty
    // True on the one frame the window lost keyboard focus. Every key held
    // at that moment is reported released on that same frame (the native
    // backend's ReleaseAllKeys, which exists so a modifier can't get stuck
    // down when a WM shortcut steals the keyboard) -- so a caller that acts
    // on a key *release* rather than a press has to be able to tell a real
    // release from that synthetic one. Alt-tab is exactly this: mep sees
    // Alt go down, the WM grabs Tab, and the FocusOut then looks like the
    // user tapping and releasing Alt on its own.
    bool (*window_focus_lost_this_frame)(GfxInputBackend *self);
    bool (*is_mouse_button_pressed)(GfxInputBackend *self, GfxMouseButton button);
    bool (*is_mouse_button_down)(GfxInputBackend *self, GfxMouseButton button);
    bool (*is_mouse_button_released)(GfxInputBackend *self, GfxMouseButton button);
    GfxVector2 (*get_mouse_position)(GfxInputBackend *self);
    GfxVector2 (*get_mouse_wheel_move_v)(GfxInputBackend *self);
} GfxInputBackendOps;

struct GfxInputBackend {
    const GfxInputBackendOps *ops;
};

typedef struct GfxAudioBackend GfxAudioBackend;

typedef struct GfxAudioBackendOps {
    void (*init_audio_device)(GfxAudioBackend *self);
    bool (*is_audio_device_ready)(GfxAudioBackend *self);
    GfxSound (*load_sound)(GfxAudioBackend *self, const char *file_name);
    // Build a playable Sound from already-decoded interleaved PCM16 samples
    // (the music-player pane decodes mp3/flac/ogg/wav to PCM itself and hands
    // the raw samples here, rather than re-reading a file the way LoadSound
    // does). `count` is the total number of int16 samples (frames * channels).
    GfxSound (*load_sound_from_pcm)(GfxAudioBackend *self, const int16_t *samples, size_t count, int channels, int rate);
    void (*unload_sound)(GfxAudioBackend *self, GfxSound sound);
    void (*play_sound)(GfxAudioBackend *self, GfxSound sound);
    void (*pause_sound)(GfxAudioBackend *self, GfxSound sound);
    void (*resume_sound)(GfxAudioBackend *self, GfxSound sound);
    bool (*is_sound_playing)(GfxAudioBackend *self, GfxSound sound);
    void (*set_sound_volume)(GfxAudioBackend *self, GfxSound sound, float volume);
    // Seconds of audio played so far (playback cursor / sample rate), used by
    // the music pane's elapsed/total readout. 0 if the sound isn't valid.
    double (*get_sound_time_played)(GfxAudioBackend *self, GfxSound sound);
    // --- Streaming playback (push model) -----------------------------------
    // Opens a device for interleaved PCM16 at `channels` x `rate` and starts
    // a playback thread that drains whatever PushAudioStream has queued,
    // emitting silence while starved (so the device never closes). A null
    // handle means no device. Closing stops the thread and frees the queue.
    GfxAudioStream (*open_audio_stream)(GfxAudioBackend *self, int channels, int rate);
    void (*close_audio_stream)(GfxAudioBackend *self, GfxAudioStream stream);
    // Appends `count` int16 samples (frames * channels) to the queue.
    void (*push_audio_stream)(GfxAudioBackend *self, GfxAudioStream stream, const int16_t *samples, size_t count);
    // Frames queued but not yet handed to the device -- the feeder uses it
    // to keep roughly a second buffered without growing without bound.
    size_t (*audio_stream_queued_frames)(GfxAudioBackend *self, GfxAudioStream stream);
    // Seconds of *real* (non-silence) audio the listener has heard so far:
    // frames written minus the device's own output delay minus starvation
    // silence. This is the clock a video track syncs to. Monotonic.
    double (*audio_stream_played_seconds)(GfxAudioBackend *self, GfxAudioStream stream);
    // While paused the thread writes nothing (the clock stands still).
    void (*set_audio_stream_paused)(GfxAudioBackend *self, GfxAudioStream stream, bool paused);
    void (*set_audio_stream_volume)(GfxAudioBackend *self, GfxAudioStream stream, float volume);
} GfxAudioBackendOps;

struct GfxAudioBackend {
    const GfxAudioBackendOps *ops;
};

typedef struct GfxTextBackend GfxTextBackend;

typedef struct GfxTextBackendOps {
    GfxFont (*load_font_from_memory)(GfxTextBackend *self, const char *file_type, const unsigned char *file_data, int data_size, int font_size, int *codepoints, int codepoint_count);
    void (*unload_font)(GfxTextBackend *self, GfxFont font);
    void (*set_texture_filter)(GfxTextBackend *self, GfxTexture2D texture, GfxTextureFilter filter);
    // Split CPU-bake/GPU-upload pair backing main.cpp's icon-font async
    // bake: LoadFontData+GenImageFontAtlas do no GL calls (safe off the
    // main thread), LoadTextureFromImage below does the GPU upload and
    // must run on the main/GL thread.
    GfxGlyphInfo *(*load_font_data)(GfxTextBackend *self, const unsigned char *file_data, int data_size, int font_size, int *codepoints, int codepoint_count);
    GfxImage (*gen_image_font_atlas)(GfxTextBackend *self, const GfxGlyphInfo *glyphs, GfxRectangle * *glyph_recs, int glyph_count, int font_size, int padding);
    // Frees the CPU-side glyph/rect arrays LoadFontData/GenImageFontAtlas
    // allocated, for the (never actually reached, but kept for exact
    // parity) discard path in main.cpp's icon-font bake finalize.
    void (*unload_font_data)(GfxTextBackend *self, GfxGlyphInfo *glyphs, int glyph_count);
    void (*free_glyph_rects)(GfxTextBackend *self, GfxRectangle *recs);
    int (*get_glyph_index)(GfxTextBackend *self, GfxFont font, int codepoint);
    GfxVector2 (*measure_text_ex)(GfxTextBackend *self, GfxFont font, const char *text, float font_size, float spacing);
    void (*draw_text_ex)(GfxTextBackend *self, GfxFont font, const char *text, GfxVector2 position, float font_size, float spacing, GfxColor tint);
    void (*draw_text_codepoint)(GfxTextBackend *self, GfxFont font, int codepoint, GfxVector2 position, float font_size, GfxColor tint);
    int (*get_codepoint_next)(GfxTextBackend *self, const char *text, int *codepoint_size);
} GfxTextBackendOps;

struct GfxTextBackend {
    const GfxTextBackendOps *ops;
};

typedef struct GfxRenderer2DBackend GfxRenderer2DBackend;

typedef struct GfxRenderer2DBackendOps {
    void (*begin_drawing)(GfxRenderer2DBackend *self);
    void (*end_drawing)(GfxRenderer2DBackend *self);
    void (*clear_background)(GfxRenderer2DBackend *self, GfxColor color);
    void (*begin_scissor_mode)(GfxRenderer2DBackend *self, int x, int y, int width, int height);
    void (*end_scissor_mode)(GfxRenderer2DBackend *self);
    void (*draw_rectangle)(GfxRenderer2DBackend *self, int x, int y, int width, int height, GfxColor color);
    void (*draw_rectangle_rec)(GfxRenderer2DBackend *self, GfxRectangle rec, GfxColor color);
    void (*draw_rectangle_gradient_ex)(GfxRenderer2DBackend *self, GfxRectangle rec, GfxColor top_left, GfxColor bottom_left, GfxColor top_right, GfxColor bottom_right);
    void (*draw_rectangle_lines)(GfxRenderer2DBackend *self, int x, int y, int width, int height, GfxColor color);
    void (*draw_rectangle_lines_ex)(GfxRenderer2DBackend *self, GfxRectangle rec, float line_thick, GfxColor color);
    void (*draw_rectangle_rounded)(GfxRenderer2DBackend *self, GfxRectangle rec, float roundness, int segments, GfxColor color);
    void (*draw_rectangle_rounded_lines)(GfxRenderer2DBackend *self, GfxRectangle rec, float roundness, int segments, GfxColor color);
    void (*draw_rectangle_rounded_lines_ex)(GfxRenderer2DBackend *self, GfxRectangle rec, float roundness, int segments, float line_thick, GfxColor color);
    void (*draw_ellipse_lines)(GfxRenderer2DBackend *self, int center_x, int center_y, float radius_h, float radius_v, GfxColor color);
    void (*draw_line)(GfxRenderer2DBackend *self, int start_x, int start_y, int end_x, int end_y, GfxColor color);
    void (*draw_line_ex)(GfxRenderer2DBackend *self, GfxVector2 start, GfxVector2 end, float thick, GfxColor color);
    void (*draw_circle)(GfxRenderer2DBackend *self, int center_x, int center_y, float radius, GfxColor color);
    void (*draw_circle_v)(GfxRenderer2DBackend *self, GfxVector2 center, float radius, GfxColor color);
    void (*draw_circle_lines)(GfxRenderer2DBackend *self, int center_x, int center_y, float radius, GfxColor color);
    void (*draw_ring)(GfxRenderer2DBackend *self, GfxVector2 center, float inner_radius, float outer_radius, float start_angle, float end_angle, int segments, GfxColor color);
    void (*draw_triangle)(GfxRenderer2DBackend *self, GfxVector2 v1, GfxVector2 v2, GfxVector2 v3, GfxColor color);
    void (*draw_triangle_fan)(GfxRenderer2DBackend *self, const GfxVector2 *points, int point_count, GfxColor color);
    bool (*check_collision_point_rec)(GfxRenderer2DBackend *self, GfxVector2 point, GfxRectangle rec);
    GfxImage (*load_image)(GfxRenderer2DBackend *self, const char *file_name);
    GfxImage (*gen_image_color)(GfxRenderer2DBackend *self, int width, int height, GfxColor color);
    GfxImage (*image_from_image)(GfxRenderer2DBackend *self, GfxImage image, GfxRectangle rec);
    void (*image_format)(GfxRenderer2DBackend *self, GfxImage *image, int new_format);
    void (*image_flip_vertical)(GfxRenderer2DBackend *self, GfxImage *image);
    void (*image_crop)(GfxRenderer2DBackend *self, GfxImage *image, GfxRectangle crop);
    void (*unload_image)(GfxRenderer2DBackend *self, GfxImage image);
    bool (*export_image)(GfxRenderer2DBackend *self, GfxImage image, const char *file_name);
    // Encodes to real image bytes in memory (PNG only -- model3d_doc.cpp's
    // glTF exporter is the only caller, embedding a texture as a data:
    // URI) rather than writing to disk. Empty vector on failure; unlike
    // raylib's own ExportImageToMemory (a malloc'd buffer the caller must
    // MemFree), this owns its own buffer so there's no separate free call.
    unsigned char *(*export_image_to_memory)(GfxRenderer2DBackend *self, GfxImage image, const char *file_type, size_t *out_len);  // malloc'd (NULL when empty), length in *out_len; caller frees
    GfxVector3 (*color_to_hsv)(GfxRenderer2DBackend *self, GfxColor color);
    GfxColor (*color_from_hsv)(GfxRenderer2DBackend *self, float hue, float saturation, float value);
    GfxTexture2D (*load_texture_from_image)(GfxRenderer2DBackend *self, GfxImage image);
    void (*update_texture)(GfxRenderer2DBackend *self, GfxTexture2D texture, const void *pixels);
    void (*unload_texture)(GfxRenderer2DBackend *self, GfxTexture2D texture);
    void (*draw_texture_ex)(GfxRenderer2DBackend *self, GfxTexture2D texture, GfxVector2 position, float rotation, float scale, GfxColor tint);
    void (*draw_texture_rec)(GfxRenderer2DBackend *self, GfxTexture2D texture, GfxRectangle source, GfxVector2 position, GfxColor tint);
    void (*draw_texture_pro)(GfxRenderer2DBackend *self, GfxTexture2D texture, GfxRectangle source, GfxRectangle dest, GfxVector2 origin, float rotation, GfxColor tint);
    GfxRenderTexture2D (*load_render_texture)(GfxRenderer2DBackend *self, int width, int height);
    void (*unload_render_texture)(GfxRenderer2DBackend *self, GfxRenderTexture2D target);
    void (*begin_texture_mode)(GfxRenderer2DBackend *self, GfxRenderTexture2D target);
    void (*end_texture_mode)(GfxRenderer2DBackend *self);
    GfxImage (*load_image_from_texture)(GfxRenderer2DBackend *self, GfxTexture2D texture);
    GfxImage (*load_image_from_screen)(GfxRenderer2DBackend *self);
    // Raw RGBA8 screen readback (backs the mep_screenshot RPC) --
    // raylib's rlReadScreenPixels today, glReadPixels directly in Stage B.
    unsigned char *(*read_screen_pixels)(GfxRenderer2DBackend *self, int width, int height);
} GfxRenderer2DBackendOps;

struct GfxRenderer2DBackend {
    const GfxRenderer2DBackendOps *ops;
};

typedef struct GfxRenderer3DBackend GfxRenderer3DBackend;

typedef struct GfxRenderer3DBackendOps {
    // render_width/render_height: explicit render-target size to compute
    // the projection aspect ratio from, for an offscreen render whose
    // target dims differ from the live window's own framebuffer size.
    // 0 (either) means "use the live window's framebuffer size", the
    // live-viewport-drawing behavior this had before the params existed.
    void (*begin_mode_3d)(GfxRenderer3DBackend *self, GfxCamera3D camera, int render_width, int render_height);
    void (*end_mode_3d)(GfxRenderer3DBackend *self);
    void (*draw_grid)(GfxRenderer3DBackend *self, int slices, float spacing);
    void (*draw_line_3d)(GfxRenderer3DBackend *self, GfxVector3 start, GfxVector3 end, GfxColor color);
    void (*draw_cube)(GfxRenderer3DBackend *self, GfxVector3 position, float width, float height, float length, GfxColor color);
    void (*draw_sphere)(GfxRenderer3DBackend *self, GfxVector3 center, float radius, GfxColor color);
    void (*draw_cylinder_ex)(GfxRenderer3DBackend *self, GfxVector3 start, GfxVector3 end, float start_radius, float end_radius, int sides, GfxColor color);
    void (*draw_bounding_box)(GfxRenderer3DBackend *self, GfxBoundingBox box, GfxColor color);
    // Camera-space projection helpers for gizmo/picking math (mouse
    // position <-> world-space ray, world position -> screen position).
    GfxRay (*get_screen_to_world_ray_ex)(GfxRenderer3DBackend *self, GfxVector2 position, GfxCamera3D camera, int width, int height);
    GfxVector2 (*get_world_to_screen_ex)(GfxRenderer3DBackend *self, GfxVector3 position, GfxCamera3D camera, int width, int height);
    GfxModel (*load_model)(GfxRenderer3DBackend *self, const char *file_name);
    void (*unload_model)(GfxRenderer3DBackend *self, GfxModel model);
    void (*unload_mesh)(GfxRenderer3DBackend *self, GfxMesh mesh);
    void (*upload_mesh)(GfxRenderer3DBackend *self, GfxMesh *mesh, bool dynamic);
    void (*draw_mesh)(GfxRenderer3DBackend *self, GfxMesh mesh, GfxMaterial material, GfxMatrix transform);
    GfxMaterial (*load_material_default)(GfxRenderer3DBackend *self);
    GfxMesh (*gen_mesh_cube)(GfxRenderer3DBackend *self, float width, float height, float length);
    GfxMesh (*gen_mesh_sphere)(GfxRenderer3DBackend *self, float radius, int rings, int slices);
    GfxMesh (*gen_mesh_cylinder)(GfxRenderer3DBackend *self, float radius, float height, int slices);
    GfxMesh (*gen_mesh_cone)(GfxRenderer3DBackend *self, float radius, float height, int slices);
    GfxMesh (*gen_mesh_plane)(GfxRenderer3DBackend *self, float width, float length, int res_x, int res_z);
    GfxMesh (*gen_mesh_torus)(GfxRenderer3DBackend *self, float radius, float size, int rad_seg, int sides);
    GfxRayCollision (*get_ray_collision_mesh)(GfxRenderer3DBackend *self, GfxRay ray, GfxMesh mesh, GfxMatrix transform);
    GfxRayCollision (*get_ray_collision_box)(GfxRenderer3DBackend *self, GfxRay ray, GfxBoundingBox box);
    void (*enable_wire_mode)(GfxRenderer3DBackend *self);
    void (*disable_wire_mode)(GfxRenderer3DBackend *self);
    // "Toggle Lighting" (CHESS_SET_BENCHMARK_PLAN.md's GUI-parity
    // follow-up): when enabled, DrawMesh's fragment shader skips the
    // Lambertian/Blinn-Phong lighting math entirely and outputs the raw
    // textured/tinted base color, the same "flat" look the renderer had
    // before Phase 1 -- lets a user (or agent) A/B a scene's own lit vs.
    // unlit appearance without touching any material. Persists across
    // DrawMesh calls until toggled again, same statefulness as wire mode.
    void (*set_unlit_mode)(GfxRenderer3DBackend *self, bool unlit);
    // Multi-light mesh shading (MULTILIGHT_ANIMATION_PLAN.md Part A):
    // replaces whatever lights were set by an earlier call, persisting
    // across DrawMesh calls until changed again -- same per-frame-
    // until-toggled statefulness as SetUnlitMode above, called once per
    // frame (before the mesh-drawing loop) with the active Scene's own
    // light list, not per DrawMesh call. An empty/zero-count call falls
    // back to the renderer's own single hardcoded legacy key light, so
    // every scene with no lights of its own (every scene saved before
    // this existed) keeps rendering exactly as it always did.
    void (*set_scene_lights)(GfxRenderer3DBackend *self, const GfxSceneLight *lights, int count);
    // Shadow-map pass (CHESS_REALISM_PLAN.md Phase 3): a single
    // shadow-casting directional light. Call BeginShadowPass, then
    // DrawMeshShadow once per visible object (mirroring the main
    // DrawMesh loop but with each object's own model matrix), then
    // EndShadowPass -- this whole sequence must complete before the
    // frame's normal BeginMode3D/DrawMesh sequence, not be nested
    // inside it. `light_dir` is the direction light travels (from the
    // light toward the scene); `scene_min`/`scene_max` are world-space
    // scene bounds (e.g. from ComputeSceneWorldBounds) to fit the
    // shadow frustum to. Every DrawMesh call after EndShadowPass
    // automatically samples the resulting shadow map.
    void (*begin_shadow_pass)(GfxRenderer3DBackend *self, GfxVector3 light_dir, GfxVector3 scene_min, GfxVector3 scene_max);
    void (*draw_mesh_shadow)(GfxRenderer3DBackend *self, GfxMesh mesh, GfxMatrix transform);
    void (*end_shadow_pass)(GfxRenderer3DBackend *self);
    // Matrix-stack shim: ports main.cpp's rlPushMatrix/rlTranslatef/
    // rlMultMatrixf/rlPopMatrix gizmo-overlay code unchanged in Stage A.
    // Candidate for a cleanup (explicit transform args to DrawMesh/
    // DrawLine3D instead) once Stage B no longer needs 1:1 fidelity.
    void (*push_matrix)(GfxRenderer3DBackend *self);
    void (*pop_matrix)(GfxRenderer3DBackend *self);
    void (*translate_matrix)(GfxRenderer3DBackend *self, float x, float y, float z);
    void (*mult_matrix)(GfxRenderer3DBackend *self, const float *matrix_16_column_major);
} GfxRenderer3DBackendOps;

struct GfxRenderer3DBackend {
    const GfxRenderer3DBackendOps *ops;
};

typedef struct GfxBackends {
    GfxPlatformBackend *platform MEP_DEFAULT(NULL);
    GfxInputBackend *input MEP_DEFAULT(NULL);
    GfxAudioBackend *audio MEP_DEFAULT(NULL);
    GfxTextBackend *text MEP_DEFAULT(NULL);
    GfxRenderer2DBackend *renderer2d MEP_DEFAULT(NULL);
    GfxRenderer3DBackend *renderer3d MEP_DEFAULT(NULL);
} GfxBackends;

// Installs the active backend set. Must be called once, before any
// gfx_*/gfx::* facade function, from main() before InitWindow. Ownership stays
// with the caller (main() keeps the concrete backend objects alive for
// the process lifetime, same as raylib's own global state today).
void gfx_set_backends(const GfxBackends *backends);
// Aborts with a message when nothing is installed yet.
const GfxBackends *gfx_get_backends(void);
// Swaps the installed 2D/3D renderers for others, each only if the one
// installed is `from` (a caller may have installed its own) -- how the
// native backend changes to its CPU renderer inside InitWindow, once it
// knows there is no usable OpenGL. Leaves every other backend untouched.
void gfx_replace_renderers(GfxRenderer2DBackend *from_2d, GfxRenderer2DBackend *to_2d, GfxRenderer3DBackend *from_3d,
                           GfxRenderer3DBackend *to_3d);

MEP_END_C_STRUCT_RETURNS

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <vector>

namespace gfx {

class IPlatformBackend {
public:
    virtual ~IPlatformBackend() = default;
    virtual void InitWindow(int width, int height, const char *title) = 0;
    virtual void CloseWindow() = 0;
    virtual bool IsWindowReady() = 0;
    virtual bool WindowShouldClose() = 0;
    virtual void SetWindowResizable() = 0;
    virtual void MaximizeWindow() = 0;
    // Whether the window manager currently has the window maximized. Needed
    // to persist window geometry across runs: a maximized window's size is
    // the screen's, so "maximized" has to be saved as a state of its own
    // rather than as a size (see persist.h's WindowState).
    virtual bool IsWindowMaximized() = 0;
    // Full screen (no window-manager frame, covering the monitor) or back.
    // A request to the window manager, so it lands a frame or two later
    // (the next frame's screen size shows it). A no-op where unsupported.
    virtual void SetWindowFullscreen(bool on) { (void)on; }
    // The window manager's title bar (on macOS: the strip with the
    // close/minimize/zoom buttons). Windows and macOS start without one;
    // other backends report unsupported and the setter is a no-op.
    virtual bool SupportsWindowTitleBarToggle() { return false; }
    virtual bool IsWindowTitleBarVisible() { return true; }
    virtual void SetWindowTitleBarVisible(bool visible) { (void)visible; }
    // While another program's window is embedded in mep's with the pointer
    // passing straight to it (a web page in a mepml block), X would deliver
    // mep's keys to that window whenever the pointer rests over it (keys go
    // to the window under the pointer when the focus is on an ancestor of
    // it). `on` keeps the keyboard on a small window of mep's own beside
    // it instead -- a focus proxy, as XEmbed embedders do. A no-op where
    // there is no such problem.
    virtual void SetKeyboardFocusProxy(bool on) { (void)on; }
    virtual void SetTargetFPS(int fps) = 0;
    // Whether this frame's WindowShouldClose poll took any window-system
    // event (input, a resize, focus, an expose) -- and a sleep until the
    // next one arrives or `timeout_sec` passes. An idle mep uses the pair
    // to stop redrawing (main()'s loop); a backend without them (wasm)
    // simply keeps rendering every frame.
    virtual bool EventsThisFrame() { return true; }
    // `extra_fd` (>= 0) also ends the wait when it becomes readable.
    virtual void WaitEvents(double timeout_sec, int extra_fd = -1) {
        (void)timeout_sec;
        (void)extra_fd;
    }
    virtual int GetScreenWidth() = 0;
    virtual int GetScreenHeight() = 0;
    virtual double GetTime() = 0;
    virtual float GetFrameTime() = 0;
    virtual void SetExitKey(Key key) = 0;  // Key::None disables the default Escape-quits-app behavior
    virtual std::string GetClipboardText() = 0;
    virtual void SetClipboardText(const std::string &text) = 0;
    virtual void SetMouseCursor(MouseCursor cursor) = 0;
    // Native window handle -- on the native backend, a
    // gfx::NativeWindowHandle* (an X11 Display*/Window pair, see
    // gfx/native_window_handle.h) passed straight through to
    // agent_ui_input.cpp's Init(), which unpacks it directly instead of
    // resolving it from a GLFW/raylib window handle (GLFW_REMOVAL_PLAN.md).
    virtual void *GetNativeWindowHandle() = 0;

    // Redirects the backend's own internal diagnostic logging (raylib's
    // TraceLog calls today -- texture/font/shader load chatter) to a
    // caller-supplied sink instead of stdout; see main.cpp's
    // SetUpTraceLogFile for why (thousands of lines of icon-font glyph
    // warnings per launch otherwise). `log_level` is one of the
    // gfx::kLog* constants in gfx/types.h.
    using TraceLogCallback = void (*)(int log_level, const char *text, va_list args);
    virtual void SetTraceLogCallback(TraceLogCallback callback) = 0;
};

class IInputBackend {
public:
    virtual ~IInputBackend() = default;
    virtual bool IsKeyPressed(Key key) = 0;
    virtual bool IsKeyPressedRepeat(Key key) = 0;
    // The OS's own keyboard auto-repeat settings, if this platform can be
    // asked: `delay_sec` is how long a key must be held before it starts
    // repeating, `interval_sec` the gap between repeats once it does.
    // Returns false (leaving both outputs untouched) when the platform
    // exposes no way to ask -- the browser doesn't, so the wasm backend
    // never answers -- and the caller then has to supply its own default.
    //
    // Deliberately *not* a cap on anything. A caller that runs its own
    // repeat timer off IsKeyDown (mep's h/j/k/l and arrow-key motion
    // repeat does exactly that, see Editor::HandleNormalInput) uses this
    // only as the default rate it inherits, so it still matches the
    // system by default while staying free to exceed it -- which is the
    // point on a platform whose own repeat rate is capped well below
    // what a fast typist wants (macOS).
    virtual bool GetKeyRepeatRate(double *delay_sec, double *interval_sec) {
        (void)delay_sec;
        (void)interval_sec;
        return false;
    }
    virtual bool IsKeyDown(Key key) = 0;
    virtual bool IsKeyReleased(Key key) = 0;
    virtual Key GetKeyPressed() = 0;    // drains one queued key-down event per call, Key::None when empty
    virtual int GetCharPressed() = 0;   // drains one queued Unicode codepoint per call, 0 when empty
    // True on the one frame the window lost keyboard focus. Every key held
    // at that moment is reported released on that same frame (the native
    // backend's ReleaseAllKeys, which exists so a modifier can't get stuck
    // down when a WM shortcut steals the keyboard) -- so a caller that acts
    // on a key *release* rather than a press has to be able to tell a real
    // release from that synthetic one. Alt-tab is exactly this: mep sees
    // Alt go down, the WM grabs Tab, and the FocusOut then looks like the
    // user tapping and releasing Alt on its own.
    virtual bool WindowFocusLostThisFrame() = 0;
    virtual bool IsMouseButtonPressed(MouseButton button) = 0;
    virtual bool IsMouseButtonDown(MouseButton button) = 0;
    virtual bool IsMouseButtonReleased(MouseButton button) = 0;
    virtual Vector2 GetMousePosition() = 0;
    virtual Vector2 GetMouseWheelMoveV() = 0;
};

class IAudioBackend {
public:
    virtual ~IAudioBackend() = default;
    virtual void InitAudioDevice() = 0;
    virtual bool IsAudioDeviceReady() = 0;
    virtual Sound LoadSound(const char *file_name) = 0;
    // Build a playable Sound from already-decoded interleaved PCM16 samples
    // (the music-player pane decodes mp3/flac/ogg/wav to PCM itself and hands
    // the raw samples here, rather than re-reading a file the way LoadSound
    // does). `count` is the total number of int16 samples (frames * channels).
    virtual Sound LoadSoundFromPcm(const int16_t *samples, size_t count, int channels, int rate) = 0;
    virtual void UnloadSound(Sound sound) = 0;
    virtual void PlaySound(Sound sound) = 0;
    virtual void PauseSound(Sound sound) = 0;
    virtual void ResumeSound(Sound sound) = 0;
    virtual bool IsSoundPlaying(Sound sound) = 0;
    virtual void SetSoundVolume(Sound sound, float volume) = 0;
    // Seconds of audio played so far (playback cursor / sample rate), used by
    // the music pane's elapsed/total readout. 0 if the sound isn't valid.
    virtual double GetSoundTimePlayed(Sound sound) = 0;

    // --- Streaming playback (push model) -----------------------------------
    // Opens a device for interleaved PCM16 at `channels` x `rate` and starts
    // a playback thread that drains whatever PushAudioStream has queued,
    // emitting silence while starved (so the device never closes). A null
    // handle means no device. Closing stops the thread and frees the queue.
    virtual AudioStream OpenAudioStream(int channels, int rate) = 0;
    virtual void CloseAudioStream(AudioStream stream) = 0;
    // Appends `count` int16 samples (frames * channels) to the queue.
    virtual void PushAudioStream(AudioStream stream, const int16_t *samples, size_t count) = 0;
    // Frames queued but not yet handed to the device -- the feeder uses it
    // to keep roughly a second buffered without growing without bound.
    virtual size_t AudioStreamQueuedFrames(AudioStream stream) = 0;
    // Seconds of *real* (non-silence) audio the listener has heard so far:
    // frames written minus the device's own output delay minus starvation
    // silence. This is the clock a video track syncs to. Monotonic.
    virtual double AudioStreamPlayedSeconds(AudioStream stream) = 0;
    // While paused the thread writes nothing (the clock stands still).
    virtual void SetAudioStreamPaused(AudioStream stream, bool paused) = 0;
    virtual void SetAudioStreamVolume(AudioStream stream, float volume) = 0;
};

class ITextBackend {
public:
    virtual ~ITextBackend() = default;
    virtual Font LoadFontFromMemory(const char *file_type, const unsigned char *file_data, int data_size,
                                     int font_size, int *codepoints, int codepoint_count) = 0;
    virtual void UnloadFont(Font font) = 0;
    virtual void SetTextureFilter(Texture2D texture, TextureFilter filter) = 0;
    // Split CPU-bake/GPU-upload pair backing main.cpp's icon-font async
    // bake: LoadFontData+GenImageFontAtlas do no GL calls (safe off the
    // main thread), LoadTextureFromImage below does the GPU upload and
    // must run on the main/GL thread.
    virtual GlyphInfo *LoadFontData(const unsigned char *file_data, int data_size, int font_size,
                                     int *codepoints, int codepoint_count) = 0;
    virtual Image GenImageFontAtlas(const GlyphInfo *glyphs, Rectangle **glyph_recs, int glyph_count,
                                     int font_size, int padding) = 0;
    // Frees the CPU-side glyph/rect arrays LoadFontData/GenImageFontAtlas
    // allocated, for the (never actually reached, but kept for exact
    // parity) discard path in main.cpp's icon-font bake finalize.
    virtual void UnloadFontData(GlyphInfo *glyphs, int glyph_count) = 0;
    virtual void FreeGlyphRects(Rectangle *recs) = 0;
    virtual int GetGlyphIndex(Font font, int codepoint) = 0;
    virtual Vector2 MeasureTextEx(Font font, const char *text, float font_size, float spacing) = 0;
    virtual void DrawTextEx(Font font, const char *text, Vector2 position, float font_size, float spacing,
                             Color tint) = 0;
    virtual void DrawTextCodepoint(Font font, int codepoint, Vector2 position, float font_size,
                                    Color tint) = 0;
    virtual int GetCodepointNext(const char *text, int *codepoint_size) = 0;
};

class IRenderer2DBackend {
public:
    virtual ~IRenderer2DBackend() = default;
    virtual void BeginDrawing() = 0;
    virtual void EndDrawing() = 0;
    virtual void ClearBackground(Color color) = 0;
    virtual void BeginScissorMode(int x, int y, int width, int height) = 0;
    virtual void EndScissorMode() = 0;

    virtual void DrawRectangle(int x, int y, int width, int height, Color color) = 0;
    virtual void DrawRectangleRec(Rectangle rec, Color color) = 0;
    virtual void DrawRectangleGradientEx(Rectangle rec, Color top_left, Color bottom_left, Color top_right,
                                          Color bottom_right) = 0;
    virtual void DrawRectangleLines(int x, int y, int width, int height, Color color) = 0;
    virtual void DrawRectangleLinesEx(Rectangle rec, float line_thick, Color color) = 0;
    virtual void DrawRectangleRounded(Rectangle rec, float roundness, int segments, Color color) = 0;
    virtual void DrawRectangleRoundedLines(Rectangle rec, float roundness, int segments, Color color) = 0;
    virtual void DrawRectangleRoundedLinesEx(Rectangle rec, float roundness, int segments, float line_thick,
                                              Color color) = 0;
    virtual void DrawEllipseLines(int center_x, int center_y, float radius_h, float radius_v, Color color) = 0;
    virtual void DrawLine(int start_x, int start_y, int end_x, int end_y, Color color) = 0;
    virtual void DrawLineEx(Vector2 start, Vector2 end, float thick, Color color) = 0;
    virtual void DrawCircle(int center_x, int center_y, float radius, Color color) = 0;
    virtual void DrawCircleV(Vector2 center, float radius, Color color) = 0;
    virtual void DrawCircleLines(int center_x, int center_y, float radius, Color color) = 0;
    virtual void DrawRing(Vector2 center, float inner_radius, float outer_radius, float start_angle,
                           float end_angle, int segments, Color color) = 0;
    virtual void DrawTriangle(Vector2 v1, Vector2 v2, Vector2 v3, Color color) = 0;
    virtual void DrawTriangleFan(const Vector2 *points, int point_count, Color color) = 0;

    virtual bool CheckCollisionPointRec(Vector2 point, Rectangle rec) = 0;

    virtual Image LoadImage(const char *file_name) = 0;
    virtual Image GenImageColor(int width, int height, Color color) = 0;
    virtual Image ImageFromImage(Image image, Rectangle rec) = 0;
    virtual void ImageFormat(Image *image, int new_format) = 0;
    virtual void ImageFlipVertical(Image *image) = 0;
    virtual void ImageCrop(Image *image, Rectangle crop) = 0;
    virtual void UnloadImage(Image image) = 0;
    virtual bool ExportImage(Image image, const char *file_name) = 0;
    // Encodes to real image bytes in memory (PNG only -- model3d_doc.cpp's
    // glTF exporter is the only caller, embedding a texture as a data:
    // URI) rather than writing to disk. Empty vector on failure; unlike
    // raylib's own ExportImageToMemory (a malloc'd buffer the caller must
    // MemFree), this owns its own buffer so there's no separate free call.
    virtual std::vector<unsigned char> ExportImageToMemory(Image image, const char *file_type) = 0;
    virtual Vector3 ColorToHSV(Color color) = 0;
    virtual Color ColorFromHSV(float hue, float saturation, float value) = 0;

    virtual Texture2D LoadTextureFromImage(Image image) = 0;
    virtual void UpdateTexture(Texture2D texture, const void *pixels) = 0;
    virtual void UnloadTexture(Texture2D texture) = 0;
    virtual void DrawTextureEx(Texture2D texture, Vector2 position, float rotation, float scale,
                                Color tint) = 0;
    virtual void DrawTextureRec(Texture2D texture, Rectangle source, Vector2 position, Color tint) = 0;
    virtual void DrawTexturePro(Texture2D texture, Rectangle source, Rectangle dest, Vector2 origin,
                                 float rotation, Color tint) = 0;

    virtual RenderTexture2D LoadRenderTexture(int width, int height) = 0;
    virtual void UnloadRenderTexture(RenderTexture2D target) = 0;
    virtual void BeginTextureMode(RenderTexture2D target) = 0;
    virtual void EndTextureMode() = 0;
    virtual Image LoadImageFromTexture(Texture2D texture) = 0;
    virtual Image LoadImageFromScreen() = 0;
    // Raw RGBA8 screen readback (backs the mep_screenshot RPC) --
    // raylib's rlReadScreenPixels today, glReadPixels directly in Stage B.
    virtual unsigned char *ReadScreenPixels(int width, int height) = 0;
};

class IRenderer3DBackend {
public:
    virtual ~IRenderer3DBackend() = default;
    // render_width/render_height: explicit render-target size to compute
    // the projection aspect ratio from, for an offscreen render whose
    // target dims differ from the live window's own framebuffer size.
    // 0 (either) means "use the live window's framebuffer size", the
    // live-viewport-drawing behavior this had before the params existed.
    virtual void BeginMode3D(Camera3D camera, int render_width, int render_height) = 0;
    virtual void EndMode3D() = 0;
    virtual void DrawGrid(int slices, float spacing) = 0;
    virtual void DrawLine3D(Vector3 start, Vector3 end, Color color) = 0;
    virtual void DrawCube(Vector3 position, float width, float height, float length, Color color) = 0;
    virtual void DrawSphere(Vector3 center, float radius, Color color) = 0;
    virtual void DrawCylinderEx(Vector3 start, Vector3 end, float start_radius, float end_radius, int sides,
                                 Color color) = 0;
    virtual void DrawBoundingBox(BoundingBox box, Color color) = 0;

    // Camera-space projection helpers for gizmo/picking math (mouse
    // position <-> world-space ray, world position -> screen position).
    virtual Ray GetScreenToWorldRayEx(Vector2 position, Camera3D camera, int width, int height) = 0;
    virtual Vector2 GetWorldToScreenEx(Vector3 position, Camera3D camera, int width, int height) = 0;

    virtual Model LoadModel(const char *file_name) = 0;
    virtual void UnloadModel(Model model) = 0;
    virtual void UnloadMesh(Mesh mesh) = 0;
    virtual void UploadMesh(Mesh *mesh, bool dynamic) = 0;
    virtual void DrawMesh(Mesh mesh, Material material, Matrix transform) = 0;
    virtual Material LoadMaterialDefault() = 0;

    virtual Mesh GenMeshCube(float width, float height, float length) = 0;
    virtual Mesh GenMeshSphere(float radius, int rings, int slices) = 0;
    virtual Mesh GenMeshCylinder(float radius, float height, int slices) = 0;
    virtual Mesh GenMeshCone(float radius, float height, int slices) = 0;
    virtual Mesh GenMeshPlane(float width, float length, int res_x, int res_z) = 0;
    virtual Mesh GenMeshTorus(float radius, float size, int rad_seg, int sides) = 0;

    virtual RayCollision GetRayCollisionMesh(Ray ray, Mesh mesh, Matrix transform) = 0;
    virtual RayCollision GetRayCollisionBox(Ray ray, BoundingBox box) = 0;

    virtual void EnableWireMode() = 0;
    virtual void DisableWireMode() = 0;
    // "Toggle Lighting" (CHESS_SET_BENCHMARK_PLAN.md's GUI-parity
    // follow-up): when enabled, DrawMesh's fragment shader skips the
    // Lambertian/Blinn-Phong lighting math entirely and outputs the raw
    // textured/tinted base color, the same "flat" look the renderer had
    // before Phase 1 -- lets a user (or agent) A/B a scene's own lit vs.
    // unlit appearance without touching any material. Persists across
    // DrawMesh calls until toggled again, same statefulness as wire mode.
    virtual void SetUnlitMode(bool unlit) = 0;
    // Multi-light mesh shading (MULTILIGHT_ANIMATION_PLAN.md Part A):
    // replaces whatever lights were set by an earlier call, persisting
    // across DrawMesh calls until changed again -- same per-frame-
    // until-toggled statefulness as SetUnlitMode above, called once per
    // frame (before the mesh-drawing loop) with the active Scene's own
    // light list, not per DrawMesh call. An empty/zero-count call falls
    // back to the renderer's own single hardcoded legacy key light, so
    // every scene with no lights of its own (every scene saved before
    // this existed) keeps rendering exactly as it always did.
    virtual void SetSceneLights(const SceneLight *lights, int count) = 0;
    // Shadow-map pass (CHESS_REALISM_PLAN.md Phase 3): a single
    // shadow-casting directional light. Call BeginShadowPass, then
    // DrawMeshShadow once per visible object (mirroring the main
    // DrawMesh loop but with each object's own model matrix), then
    // EndShadowPass -- this whole sequence must complete before the
    // frame's normal BeginMode3D/DrawMesh sequence, not be nested
    // inside it. `light_dir` is the direction light travels (from the
    // light toward the scene); `scene_min`/`scene_max` are world-space
    // scene bounds (e.g. from ComputeSceneWorldBounds) to fit the
    // shadow frustum to. Every DrawMesh call after EndShadowPass
    // automatically samples the resulting shadow map.
    virtual void BeginShadowPass(Vector3 light_dir, Vector3 scene_min, Vector3 scene_max) = 0;
    virtual void DrawMeshShadow(Mesh mesh, Matrix transform) = 0;
    virtual void EndShadowPass() = 0;
    // Matrix-stack shim: ports main.cpp's rlPushMatrix/rlTranslatef/
    // rlMultMatrixf/rlPopMatrix gizmo-overlay code unchanged in Stage A.
    // Candidate for a cleanup (explicit transform args to DrawMesh/
    // DrawLine3D instead) once Stage B no longer needs 1:1 fidelity.
    virtual void PushMatrix() = 0;
    virtual void PopMatrix() = 0;
    virtual void TranslateMatrix(float x, float y, float z) = 0;
    virtual void MultMatrix(const float *matrix_16_column_major) = 0;
};

// The installed set: C objects. A C++ backend joins it through ToC() below.
using Backends = GfxBackends;

// Installs the active backend set. Must be called once, before any
// gfx::* facade function, from main() before InitWindow. Ownership stays
// with the caller (main() keeps the concrete backend objects alive for
// the process lifetime, same as raylib's own global state today).
inline void SetBackends(const Backends &backends) { gfx_set_backends(&backends); }
// Swaps the installed 2D/3D renderers for others, each only if the one
// installed is `from` (a caller may have installed its own) -- how the
// native backend changes to its CPU renderer inside InitWindow, once it
// knows there is no usable OpenGL. Leaves every other backend untouched.
void ReplaceRenderers(IRenderer2DBackend *from_2d, IRenderer2DBackend *to_2d, IRenderer3DBackend *from_3d,
                      IRenderer3DBackend *to_3d);

// The C object standing for a C++ backend (created on first use, kept
// for the process lifetime, the same one every time).
GfxPlatformBackend *ToC(IPlatformBackend *backend);
GfxInputBackend *ToC(IInputBackend *backend);
GfxAudioBackend *ToC(IAudioBackend *backend);
GfxTextBackend *ToC(ITextBackend *backend);
GfxRenderer2DBackend *ToC(IRenderer2DBackend *backend);
GfxRenderer3DBackend *ToC(IRenderer3DBackend *backend);

}  // namespace gfx
#endif

#endif  // MEP_GFX_BACKEND_H
