// Video, inline video, music and YouTube panes, miniplayer and picture-in-picture.
// See ui_media.h.

#include "ui_media.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "editor_bridge.h"
#include "editor_inline_video.h"
#include "editor_state.h"
#include "editor_youtube_playback.h"
#include "gfx/audio.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "gfx/vecmath.h"
#include "ui_click.h"
#include "ui_globals.h"
#include "ui_text.h"
#include "youtube_player.h"

// kMarginX (ui_state.h).
#define UIMEDIA_MARGIN_X 8

static const GfxColor kUiMediaWhite = GFX_WHITE_INIT;
static const GfxColor kUiMediaBlack = GFX_BLACK_INIT;

static GfxColor uimedia_hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }

// std::max / std::min with their operand order (the first argument wins a tie).
static float uimedia_maxf(float a, float b) { return (a < b) ? b : a; }
static float uimedia_minf(float a, float b) { return (b < a) ? b : a; }
// std::clamp(v, lo, hi).
static float uimedia_clampf(float v, float lo, float hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }
static double uimedia_clampd(double v, double lo, double hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }

static GfxRectangle uimedia_rect(float x, float y, float w, float h) {
    GfxRectangle r;
    r.x = x;
    r.y = y;
    r.width = w;
    r.height = h;
    return r;
}

static GfxVector2 uimedia_v2(float x, float y) {
    GfxVector2 v;
    v.x = x;
    v.y = y;
    return v;
}

// PointInRect (ui_click.cpp): half-open on the right/bottom edges.
static bool uimedia_in_rect(GfxVector2 p, GfxRectangle r) {
    return p.x >= r.x && p.x < r.x + r.width && p.y >= r.y && p.y < r.y + r.height;
}

// Utf8FromCodepoint into a NUL-terminated buffer.
typedef struct UiMediaGlyph {
    char s[8];
} UiMediaGlyph;

static UiMediaGlyph uimedia_glyph(int cp) {
    UiMediaGlyph g;
    memset(&g, 0, sizeof g);
    utf8_encode((uint32_t)cp, g.s);
    return g;
}

static float uimedia_text(const char *s, float x, float y, float size, GfxColor tint) {
    return ui_draw_text(sv_from_cstr(s), uimedia_v2(x, y), size, tint, false);
}

static float uimedia_measure(const char *s, float size) { return ui_measure_text(sv_from_cstr(s), size); }

static GfxImage uimedia_rgba_image(void *pixels, int w, int h) {
    GfxImage img;
    memset(&img, 0, sizeof img);
    img.data = pixels;
    img.width = w;
    img.height = h;
    img.mipmaps = 1;
    img.format = GFX_PIXEL_FORMAT_R8G8B8A8;
    return img;
}

// `tex` scaled to fit (w, h) at (x, y), centred.
static void uimedia_draw_letterboxed(GfxTexture2D tex, float x, float y, float w, float h) {
    const float scale = uimedia_maxf(0.0f, uimedia_minf(w / (float)tex.width, h / (float)tex.height));
    const float dw = (float)tex.width * scale;
    const float dh = (float)tex.height * scale;
    const GfxRectangle src = uimedia_rect(0, 0, (float)tex.width, (float)tex.height);
    const GfxRectangle dst = uimedia_rect(x + (w - dw) / 2.0f, y + (h - dh) / 2.0f, dw, dh);
    gfx_draw_texture_pro(tex, src, dst, uimedia_v2(0, 0), 0.0f, kUiMediaWhite);
}

// --- Texture caches ---------------------------------------------------------------------

typedef struct UiMediaInlineTexture {
    GfxTexture2D tex;
    unsigned int serial;
    int w, h;
    bool ok;
} UiMediaInlineTexture;

typedef struct UiMediaYoutubeFrameTexture {
    GfxTexture2D tex;
    int w, h;
    int serial;
} UiMediaYoutubeFrameTexture;

typedef struct UiMediaYoutubeThumbTexture {
    GfxTexture2D tex;
    int generation;
} UiMediaYoutubeThumbTexture;

static bool g_uimedia_maps_ready;
// (buffer id << 32 | frame index) -> GfxTexture2D. A frame index's decoded
// pixels never change, so a texture is either uploaded for it or not.
static IntMap g_uimedia_video_frames;
// Clip path -> UiMediaInlineTexture * (boxed: a returned texture pointer
// survives later inserts).
static StrMap g_uimedia_inline_videos;
// Buffer id -> UiMediaYoutubeFrameTexture, re-uploaded in place whenever the
// session's frame_serial moves on.
static IntMap g_uimedia_youtube_frames;
// (buffer id << 20 | result index) -> UiMediaYoutubeThumbTexture; dropped
// when the session's thumb_generation changes (a new search).
static IntMap g_uimedia_youtube_thumbs;

static void uimedia_maps_init(void) {
    if (g_uimedia_maps_ready) return;
    g_uimedia_maps_ready = true;
    intmap_init(&g_uimedia_video_frames, sizeof(GfxTexture2D));
    strmap_init(&g_uimedia_inline_videos, sizeof(UiMediaInlineTexture *));
    intmap_init(&g_uimedia_youtube_frames, sizeof(UiMediaYoutubeFrameTexture));
    intmap_init(&g_uimedia_youtube_thumbs, sizeof(UiMediaYoutubeThumbTexture));
}

static uint64_t uimedia_pair_key(int a, int b) { return ((uint64_t)(uint32_t)a << 32) | (uint32_t)b; }

static GfxTexture2D uimedia_video_frame_texture(int buffer_id, int frame_index, const VideoFrame *frame) {
    uimedia_maps_init();
    const uint64_t key = uimedia_pair_key(buffer_id, frame_index);
    const GfxTexture2D *found = (const GfxTexture2D *)intmap_get(&g_uimedia_video_frames, key);
    if (found) return *found;
    const GfxTexture2D tex = gfx_load_texture_from_image(uimedia_rgba_image(frame->rgba, frame->w, frame->h));
    *(GfxTexture2D *)intmap_put(&g_uimedia_video_frames, key, NULL) = tex;
    return tex;
}

// Evicts the textures of `buffer_id`'s frames that editor_video_update no
// longer keeps a decode for (scrolled or played out of its window).
static void uimedia_prune_video_frames(int buffer_id, const VideoSession *sess) {
    uimedia_maps_init();
    for (size_t i = 0; i < intmap_len(&g_uimedia_video_frames);) {
        const uint64_t key = intmap_key_at(&g_uimedia_video_frames, i);
        const int buf = (int)(uint32_t)(key >> 32);
        const int frame = (int)(uint32_t)key;
        if (buf == buffer_id && !editor_video_frame(sess, frame)) {
            gfx_unload_texture(*(const GfxTexture2D *)intmap_value_at(&g_uimedia_video_frames, i));
            intmap_remove(&g_uimedia_video_frames, key, NULL);  // moves the last entry to i
        } else {
            i++;
        }
    }
}

// The clip's current frame as a texture, uploaded or updated when the
// frame changed; NULL while the clip has no frame yet.
static const GfxTexture2D *uimedia_inline_video_texture(const InlineVideo *v) {
    if (!v->rgba || v->frame_w <= 0 || v->frame_h <= 0) return NULL;
    uimedia_maps_init();
    bool added = false;
    UiMediaInlineTexture **slot =
        (UiMediaInlineTexture **)strmap_put(&g_uimedia_inline_videos, sv_from_cstr(str_cstr(&v->path)), &added);
    if (added) *slot = (UiMediaInlineTexture *)xcalloc(1, sizeof **slot);
    UiMediaInlineTexture *e = *slot;
    if (e->ok && e->serial == v->frame_serial) return &e->tex;
    if (e->ok && e->w == v->frame_w && e->h == v->frame_h) {
        gfx_update_texture(e->tex, v->rgba);
    } else {
        if (e->ok) gfx_unload_texture(e->tex);
        e->tex = gfx_load_texture_from_image(uimedia_rgba_image(v->rgba, v->frame_w, v->frame_h));
        e->ok = true;
        e->w = v->frame_w;
        e->h = v->frame_h;
    }
    e->serial = v->frame_serial;
    return &e->tex;
}

static void uimedia_prune_youtube_textures(void) {
    uimedia_maps_init();
    for (size_t i = 0; i < intmap_len(&g_uimedia_youtube_frames);) {
        const uint64_t key = intmap_key_at(&g_uimedia_youtube_frames, i);
        if (!editor_youtube_find(g_ui_editor, (int)(int64_t)key)) {
            const UiMediaYoutubeFrameTexture *ft = (const UiMediaYoutubeFrameTexture *)intmap_value_at(&g_uimedia_youtube_frames, i);
            if (ft->tex.id != 0) gfx_unload_texture(ft->tex);
            intmap_remove(&g_uimedia_youtube_frames, key, NULL);
        } else {
            i++;
        }
    }
    for (size_t i = 0; i < intmap_len(&g_uimedia_youtube_thumbs);) {
        const uint64_t key = intmap_key_at(&g_uimedia_youtube_thumbs, i);
        const int buffer_id = (int)((long long)key >> 20);
        const UiMediaYoutubeThumbTexture *tt = (const UiMediaYoutubeThumbTexture *)intmap_value_at(&g_uimedia_youtube_thumbs, i);
        const YoutubeSession *s = editor_youtube_find(g_ui_editor, buffer_id);
        if (!s || s->thumb_generation != tt->generation) {
            if (tt->tex.id != 0) gfx_unload_texture(tt->tex);
            intmap_remove(&g_uimedia_youtube_thumbs, key, NULL);
        } else {
            i++;
        }
    }
}

static bool uimedia_youtube_frame_texture(int buffer_id, const YoutubeSession *sess, GfxTexture2D *out) {
    if (!sess->playback.frame_rgba || sess->playback.frame_w <= 0 || sess->playback.frame_h <= 0) return false;
    uimedia_maps_init();
    bool added = false;
    UiMediaYoutubeFrameTexture *ft =
        (UiMediaYoutubeFrameTexture *)intmap_put(&g_uimedia_youtube_frames, (uint64_t)(int64_t)buffer_id, &added);
    if (added) ft->serial = -1;
    if (ft->tex.id != 0 && (ft->w != sess->playback.frame_w || ft->h != sess->playback.frame_h)) {
        gfx_unload_texture(ft->tex);
        memset(&ft->tex, 0, sizeof ft->tex);
    }
    if (ft->tex.id == 0) {
        ft->tex = gfx_load_texture_from_image(
            uimedia_rgba_image(sess->playback.frame_rgba, sess->playback.frame_w, sess->playback.frame_h));
        ft->w = sess->playback.frame_w;
        ft->h = sess->playback.frame_h;
        ft->serial = sess->playback.frame_serial;
    } else if (ft->serial != sess->playback.frame_serial) {
        gfx_update_texture(ft->tex, sess->playback.frame_rgba);
        ft->serial = sess->playback.frame_serial;
    }
    *out = ft->tex;
    return ft->tex.id != 0;
}

static bool uimedia_youtube_thumb_texture(int buffer_id, const YoutubeSession *sess, int index, GfxTexture2D *out) {
    const YoutubeThumb *thumb = editor_youtube_thumb(sess, index);
    if (!thumb || thumb->failed || !thumb->rgba) return false;
    uimedia_maps_init();
    const long long key = ((long long)buffer_id << 20) | (long long)index;
    UiMediaYoutubeThumbTexture *tt = (UiMediaYoutubeThumbTexture *)intmap_put(&g_uimedia_youtube_thumbs, (uint64_t)key, NULL);
    if (tt->tex.id == 0 || tt->generation != sess->thumb_generation) {
        if (tt->tex.id != 0) gfx_unload_texture(tt->tex);
        tt->tex = gfx_load_texture_from_image(uimedia_rgba_image(thumb->rgba, thumb->w, thumb->h));
        tt->generation = sess->thumb_generation;
    }
    *out = tt->tex;
    return tt->tex.id != 0;
}

// --- Click actions ----------------------------------------------------------------------

typedef enum UiMediaAct {
    UIMEDIA_INLINE_TOGGLE,  // data: the clip's path
    UIMEDIA_VIDEO_TOGGLE,
    UIMEDIA_FOCUS,
    UIMEDIA_MUSIC_ROW,
    UIMEDIA_MUSIC_PREV,
    UIMEDIA_MUSIC_PLAY,
    UIMEDIA_MUSIC_NEXT,
    UIMEDIA_YT_PICTURE,     // focus, then play/pause
    UIMEDIA_YT_ROW,
    UIMEDIA_YT_PREV,        // (when `focus`: after the session check)
    UIMEDIA_YT_PLAY,
    UIMEDIA_YT_NEXT,
    UIMEDIA_YT_MUTE,
    UIMEDIA_YT_SEEK,
    UIMEDIA_YT_HELP_CLOSE,
    UIMEDIA_MINI_CLOSE,
    UIMEDIA_MINI_EXPAND,
    UIMEDIA_MINI_POPOUT,
    UIMEDIA_PIP_FOCUS,
    UIMEDIA_PIP_PLAY,
    UIMEDIA_PIP_CLOSE,
    UIMEDIA_PIP_SEEK,
} UiMediaAct;

typedef struct UiMediaClick {
    UiMediaAct act;
    int buffer_id, pane_id, index;
    bool focus;  // the pane-hosted controls focus their pane, the popups don't
    float prog_x, prog_w;
    double dur;
} UiMediaClick;

static void uimedia_noop(void *ctx) { (void)ctx; }

static void uimedia_seek_click(YoutubeSession *s, const UiMediaClick *c) {
    const float t = uimedia_clampf((gfx_get_mouse_position().x - c->prog_x) / c->prog_w, 0.0f, 1.0f);
    editor_youtube_seek(s, c->dur * (double)t);
}

static void uimedia_run(void *ctx) {
    const UiMediaClick *c = (const UiMediaClick *)ctx;
    EditorState *ed = g_ui_editor;
    switch (c->act) {
        case UIMEDIA_INLINE_TOGGLE: break;
        case UIMEDIA_VIDEO_TOGGLE: editor_video_toggle(editor_video_find(ed, c->buffer_id), gfx_get_time()); break;
        case UIMEDIA_FOCUS: editor_pane_focus(ed, c->pane_id); break;
        case UIMEDIA_MUSIC_ROW: {
            MusicSession *s = editor_music_find(ed, c->buffer_id);
            if (!s || c->index < 0 || c->index >= (int)s->entries.len) return;
            editor_pane_focus(ed, c->pane_id);
            s->selected = c->index;
            editor_music_activate(s, &ed->status_message_);
            break;
        }
        case UIMEDIA_MUSIC_PREV:
        case UIMEDIA_MUSIC_PLAY:
        case UIMEDIA_MUSIC_NEXT: {
            MusicSession *s = editor_music_find(ed, c->buffer_id);
            if (!s) return;
            editor_pane_focus(ed, c->pane_id);
            if (c->act == UIMEDIA_MUSIC_PREV)
                editor_music_prev(s, &ed->status_message_);
            else if (c->act == UIMEDIA_MUSIC_PLAY)
                editor_music_toggle(s, &ed->status_message_);
            else
                editor_music_next(s, &ed->status_message_);
            break;
        }
        case UIMEDIA_YT_PICTURE: {
            editor_pane_focus(ed, c->pane_id);
            YoutubeSession *s = editor_youtube_find(ed, c->buffer_id);
            if (s) editor_youtube_toggle_pause(s);
            break;
        }
        case UIMEDIA_YT_ROW: {
            editor_pane_focus(ed, c->pane_id);
            YoutubeSession *s = editor_youtube_find(ed, c->buffer_id);
            if (!s) return;
            s->selected = c->index;
            editor_youtube_play_result(s, c->index);
            break;
        }
        case UIMEDIA_YT_PREV:
        case UIMEDIA_YT_PLAY:
        case UIMEDIA_YT_NEXT: {
            YoutubeSession *s = editor_youtube_find(ed, c->buffer_id);
            if (!s) return;
            if (c->focus) editor_pane_focus(ed, c->pane_id);
            if (c->act == UIMEDIA_YT_PREV)
                editor_youtube_prev(s);
            else if (c->act == UIMEDIA_YT_PLAY)
                editor_youtube_toggle_pause(s);
            else
                editor_youtube_next(s);
            break;
        }
        case UIMEDIA_YT_MUTE: {
            YoutubeSession *s = editor_youtube_find(ed, c->buffer_id);
            if (s) youtube_playback_toggle_mute(&s->playback);
            break;
        }
        case UIMEDIA_YT_SEEK: {
            YoutubeSession *s = editor_youtube_find(ed, c->buffer_id);
            if (!s) return;
            if (c->focus) editor_pane_focus(ed, c->pane_id);
            uimedia_seek_click(s, c);
            break;
        }
        case UIMEDIA_YT_HELP_CLOSE: {
            editor_pane_focus(ed, c->pane_id);
            YoutubeSession *s = editor_youtube_find(ed, c->buffer_id);
            if (s) s->show_help = false;
            break;
        }
        case UIMEDIA_MINI_CLOSE: g_youtube_mini_open = false; break;
        case UIMEDIA_MINI_EXPAND:
            g_youtube_mini_open = false;
            if (!editor_buffer_on_screen(ed, c->buffer_id)) editor_youtube_toggle(ed);
            break;
        case UIMEDIA_MINI_POPOUT:
            g_youtube_mini_open = false;
            g_youtube_pip_open = true;
            g_youtube_pip_focused = true;
            break;
        case UIMEDIA_PIP_FOCUS: g_youtube_pip_focused = true; break;
        case UIMEDIA_PIP_PLAY: {
            g_youtube_pip_focused = true;
            YoutubeSession *s = editor_youtube_find(ed, c->buffer_id);
            if (s) editor_youtube_toggle_pause(s);
            break;
        }
        case UIMEDIA_PIP_CLOSE: ui_media_close_youtube_pip(); break;
        case UIMEDIA_PIP_SEEK: {
            g_youtube_pip_focused = true;
            YoutubeSession *s = editor_youtube_find(ed, c->buffer_id);
            if (!s) return;
            uimedia_seek_click(s, c);
            break;
        }
    }
}

static UiMediaClick uimedia_click(UiMediaAct act, int buffer_id, int pane_id) {
    UiMediaClick c;
    memset(&c, 0, sizeof c);
    c.act = act;
    c.buffer_id = buffer_id;
    c.pane_id = pane_id;
    return c;
}

static UiAction uimedia_action(const UiMediaClick *c) { return ui_action_with_data(uimedia_run, c, sizeof *c); }

static void uimedia_register(GfxRectangle rect, UiMediaAct act, int buffer_id, int pane_id) {
    const UiMediaClick c = uimedia_click(act, buffer_id, pane_id);
    ui_click_register(rect, uimedia_action(&c));
}

static void uimedia_register_on_top(GfxRectangle rect, UiMediaAct act, int buffer_id, int pane_id) {
    const UiMediaClick c = uimedia_click(act, buffer_id, pane_id);
    ui_click_register_on_top(rect, uimedia_action(&c));
}

static void uimedia_inline_toggle(void *ctx) {
    InlineVideo *v = editor_inline_video_for(g_ui_editor, sv_from_cstr((const char *)ctx));
    editor_inline_video_toggle(v, gfx_get_time());
}

// Context-pointer actions (no allocation): the buffer or pane id itself.
static void uimedia_video_toggle_action_fn(void *ctx) {
    editor_video_toggle(editor_video_find(g_ui_editor, (int)(intptr_t)ctx), gfx_get_time());
}

static void uimedia_focus_action_fn(void *ctx) { editor_pane_focus(g_ui_editor, (int)(intptr_t)ctx); }

// --- Inline video (mepml \video) ----------------------------------------------------------

// "m:ss" for a transport bar's readout.
static void uimedia_clock(double sec, char *buf, size_t size) {
    const long r = lround(sec);
    const int s = (0 < (int)r) ? (int)r : 0;
    snprintf(buf, size, "%d:%02d", s / 60, s % 60);
}

void ui_media_draw_inline_video_row(const OrgImageRender *img, const OrgImageLayout *lay, float text_x, float ly,
                                    int line_height, bool is_active) {
    EditorState *ed = g_ui_editor;
    // The path as the C++ std::string copy saw it (up to its first NUL).
    const char *path = str_cstr(&img->path);
    InlineVideo *v = editor_inline_video_for(ed, sv_from_cstr(path));
    const float x = text_x + lay->offset_x;
    const float w = uimedia_maxf(1.0f, lay->width);
    const float pic_h = uimedia_maxf((float)line_height, lay->height);
    const GfxRectangle box = uimedia_rect(x, ly, w, pic_h);
    gfx_draw_rectangle_rec(box, kUiMediaBlack);
    const GfxTexture2D *tex = uimedia_inline_video_texture(v);
    if (tex) uimedia_draw_letterboxed(*tex, x, ly, w, pic_h);
    const float font_size = ui_menu_font_size();
    if (v->error.len) {
        Str msg = STR_INIT;
        str_append_cstr(&msg, "[video: ");
        str_append_cstr(&msg, str_cstr(&v->error));
        str_append_cstr(&msg, " -- ");
        str_append_cstr(&msg, path);
        str_append_cstr(&msg, "]");
        uimedia_text(str_cstr(&msg), x + 6.0f, ly + 4.0f, font_size, uimedia_hl("Warn"));
        str_free(&msg);
    } else if (!v->playing) {
        // A play mark over a paused clip, as every player shows.
        const UiMediaGlyph glyph = uimedia_glyph(0xf04b);  // nf-fa-play
        const float gs = uimedia_minf(pic_h * 0.4f, 48.0f);
        const float gw = uimedia_measure(glyph.s, gs);
        uimedia_text(glyph.s, x + (w - gw) / 2.0f, ly + (pic_h - gs) / 2.0f, gs, gfx_fade(kUiMediaWhite, 0.75f));
    }
    // (On top: the pane's catch-all focus region, registered earlier,
    // would otherwise win the click -- first match wins.)
    const size_t path_size = strlen(path) + 1;
    ui_click_register_on_top(box, ui_action_with_data(uimedia_inline_toggle, path, path_size));

    // --- Transport bar: one line under the picture ---
    const float bar_y = ly + pic_h;
    const float bar_h = (float)line_height;
    gfx_draw_rectangle((int)x, (int)bar_y, (int)w, (int)bar_h, uimedia_hl("MenuBar"));
    const UiMediaGlyph play_glyph = uimedia_glyph(v->playing ? 0xf04c : 0xf04b);  // nf-fa-pause / nf-fa-play
    char padded[16];
    snprintf(padded, sizeof padded, " %s ", play_glyph.s);
    const float btn_w = uimedia_maxf(28.0f, uimedia_measure(padded, font_size) + 6.0f);
    const GfxRectangle btn = uimedia_rect(x + 2.0f, bar_y + 1.0f, btn_w, bar_h - 2.0f);
    gfx_draw_rectangle_rec(btn, uimedia_hl(is_active ? "TabActive" : "NormalBg"));
    uimedia_text(play_glyph.s, btn.x + (btn.width - uimedia_measure(play_glyph.s, font_size)) / 2.0f,
                 btn.y + (btn.height - font_size) / 2.0f, font_size, uimedia_hl("Normal"));
    ui_click_register_on_top(btn, ui_action_with_data(uimedia_inline_toggle, path, path_size));

    const double shown = v->scrubbing ? v->scrub_to : v->position;
    char a[32], b[32], status[80];
    uimedia_clock(shown, a, sizeof a);
    uimedia_clock(v->duration, b, sizeof b);
    snprintf(status, sizeof status, "%s / %s", a, b);
    const float status_w = uimedia_measure(status, font_size);
    const float scrub_x = btn.x + btn.width + 8.0f;
    const float scrub_w = uimedia_maxf(0.0f, x + w - scrub_x - status_w - 12.0f);
    const GfxRectangle scrub = uimedia_rect(scrub_x, bar_y + bar_h / 2.0f - 2.0f, scrub_w, 4.0f);
    gfx_draw_rectangle_rec(scrub, uimedia_hl("Border"));
    if (v->duration > 0.0 && scrub_w > 0.0f) {
        const float t = (float)uimedia_clampd(shown / v->duration, 0.0, 1.0);
        gfx_draw_rectangle((int)scrub.x, (int)scrub.y, (int)(scrub_w * t), (int)scrub.height, uimedia_hl("TabActive"));
        const float knob_x = scrub.x + scrub_w * t;
        gfx_draw_rectangle((int)(knob_x - 2.0f), (int)(bar_y + 3.0f), 4, (int)(bar_h - 6.0f), uimedia_hl("Normal"));
    }
    // A drag along the bar moves the knob; releasing it seeks there (the
    // video pane's polling shape, with the seek deferred: an MP4 restarts
    // its decoder on a seek).
    if (!v->error.len && v->duration > 0.0 && scrub_w > 0.0f) {
        const GfxVector2 mouse = gfx_get_mouse_position();
        const bool in_bar =
            mouse.x >= scrub.x - 4.0f && mouse.x <= scrub.x + scrub_w + 4.0f && mouse.y >= bar_y && mouse.y <= bar_y + bar_h;
        const bool down = gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT);
        if (down && (in_bar || v->scrubbing)) {
            v->scrubbing = true;
            v->scrub_to = uimedia_clampd((double)((mouse.x - scrub.x) / scrub_w), 0.0, 1.0) * v->duration;
        } else if (!down && v->scrubbing) {
            v->scrubbing = false;
            editor_inline_video_seek(v, v->scrub_to, gfx_get_time());
        }
    }
    uimedia_text(status, scrub_x + scrub_w + 6.0f, bar_y + (bar_h - font_size) / 2.0f, font_size, uimedia_hl("Normal"));
}

// --- Video pane -------------------------------------------------------------------------

void ui_media_draw_video_pane(int pane_id, int buffer_id, VideoSession *sess, float x, float y, float w, float h,
                              bool is_active) {
    EditorState *ed = g_ui_editor;
    editor_video_update(editor_video_find(ed, buffer_id), gfx_get_time());
    uimedia_prune_video_frames(buffer_id, sess);

    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, uimedia_hl("NormalBg"));

    const int frame_count = (int)sess->mov.nframes;
    const float video_h = uimedia_maxf(0.0f, h - UI_VIDEO_TRANSPORT_H);

    const VideoFrame *frame = editor_video_frame(sess, sess->current_frame);
    if (frame && sess->mov.width > 0 && sess->mov.height > 0) {
        const GfxTexture2D tex = uimedia_video_frame_texture(buffer_id, sess->current_frame, frame);
        const float scale =
            uimedia_maxf(0.0f, uimedia_minf(w / (float)sess->mov.width, video_h / (float)sess->mov.height));
        const float dw = (float)sess->mov.width * scale;
        const float dh = (float)sess->mov.height * scale;
        const float dx = x + (w - dw) / 2.0f;
        const float dy = y + (video_h - dh) / 2.0f;
        const GfxRectangle src = uimedia_rect(0, 0, (float)tex.width, (float)tex.height);
        gfx_draw_texture_pro(tex, src, uimedia_rect(dx, dy, dw, dh), uimedia_v2(0, 0), 0.0f, kUiMediaWhite);
    }

    // --- Transport bar ---
    const float bar_y = y + video_h;
    gfx_draw_rectangle((int)x, (int)bar_y, (int)w, (int)UI_VIDEO_TRANSPORT_H, uimedia_hl("MenuBar"));
    const float font_size = ui_menu_font_size();

    const UiMediaGlyph play_glyph = uimedia_glyph(sess->playing ? 0xf04c : 0xf04b);  // nf-fa-pause / nf-fa-play
    // Floored at 44px regardless of the glyph's own measured width -- a
    // single icon glyph measures quite narrow at typical UI font sizes,
    // which made this button a genuinely hard-to-hit target.
    char padded[16];
    snprintf(padded, sizeof padded, " %s ", play_glyph.s);
    const float btn_w = uimedia_maxf(44.0f, uimedia_measure(padded, font_size) + 8.0f);
    const GfxRectangle btn_rect = uimedia_rect(x + 4, bar_y + 2, btn_w, UI_VIDEO_TRANSPORT_H - 4);
    gfx_draw_rectangle_rec(btn_rect, uimedia_hl(is_active ? "TabActive" : "NormalBg"));
    uimedia_text(play_glyph.s, btn_rect.x + 6, btn_rect.y + (btn_rect.height - font_size) / 2.0f, font_size,
                 uimedia_hl("Normal"));
    ui_click_register(btn_rect, (UiAction){uimedia_video_toggle_action_fn, (void *)(intptr_t)buffer_id, NULL, NULL});

    const double duration = sess->mov.fps > 0 ? (double)frame_count / sess->mov.fps : 0.0;
    const double cur_time = sess->mov.fps > 0 ? (double)sess->current_frame / sess->mov.fps : 0.0;
    char status[64];
    snprintf(status, sizeof status, "%d/%d  %.1fs/%.1fs", frame_count > 0 ? sess->current_frame + 1 : 0, frame_count,
             cur_time, duration);
    const float status_w = uimedia_measure(status, font_size);

    const float scrub_x = btn_rect.x + btn_rect.width + 8.0f;
    const float scrub_w = uimedia_maxf(0.0f, w - (scrub_x - x) - status_w - 16.0f);
    const GfxRectangle scrub_rect = uimedia_rect(scrub_x, bar_y + UI_VIDEO_TRANSPORT_H / 2.0f - 3.0f, scrub_w, 6.0f);
    gfx_draw_rectangle_rec(scrub_rect, uimedia_hl("Border"));
    if (frame_count > 1 && scrub_w > 0) {
        const float t = (float)sess->current_frame / (float)(frame_count - 1);
        gfx_draw_rectangle((int)scrub_rect.x, (int)scrub_rect.y, (int)(scrub_w * t), (int)scrub_rect.height,
                           uimedia_hl("TabActive"));
        const float knob_x = scrub_rect.x + scrub_w * t;
        gfx_draw_rectangle((int)(knob_x - 2), (int)(bar_y + 4), 4, (int)(UI_VIDEO_TRANSPORT_H - 8), uimedia_hl("Normal"));
    }
    // Click/drag anywhere in a slightly taller hit region seeks there --
    // polled each frame (not a click region) so a drag keeps tracking the
    // mouse while the button stays down.
    const GfxRectangle scrub_hit = uimedia_rect(scrub_rect.x - 4, bar_y, scrub_rect.width + 8, UI_VIDEO_TRANSPORT_H);
    const GfxVector2 mouse = gfx_get_mouse_position();
    const bool mouse_in_hit = mouse.x >= scrub_hit.x && mouse.x <= scrub_hit.x + scrub_hit.width && mouse.y >= scrub_hit.y &&
                              mouse.y <= scrub_hit.y + scrub_hit.height;
    if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT) && mouse_in_hit && scrub_w > 0 && frame_count > 1) {
        editor_video_scrub(sess, (mouse.x - scrub_rect.x) / scrub_w);
    }

    uimedia_text(status, scrub_x + scrub_w + 8.0f, bar_y + (UI_VIDEO_TRANSPORT_H - font_size) / 2.0f, font_size,
                 uimedia_hl("Normal"));

    ui_click_register(uimedia_rect(x, y, w, video_h), (UiAction){uimedia_focus_action_fn, (void *)(intptr_t)pane_id, NULL, NULL});
}

// --- Shared transport pieces ------------------------------------------------------------

// One circular transport button: a filled disc with a centred glyph, its
// whole square bounding box clickable. `filled` gives the central
// play/pause button an accent-filled disc (glyph in `filled_glyph`); the
// side buttons are subtle discs that brighten on hover.
typedef struct UiMediaCircleStyle {
    GfxVector2 mouse;
    float cy;
    GfxColor accent, fg, filled_glyph;
    float font_size, small;
    bool small_side_glyphs;  // the miniplayer draws the side glyphs at `small`
    bool on_top;
} UiMediaCircleStyle;

static void uimedia_circle_button(const UiMediaCircleStyle *st, float ccx, float radius, int glyph, bool filled,
                                  const UiMediaClick *click) {
    const float dx = st->mouse.x - ccx, dy = st->mouse.y - st->cy;
    const bool hovered = (dx * dx + dy * dy) <= radius * radius;
    const GfxColor disc =
        filled ? (hovered ? st->accent : gfx_fade(st->accent, 0.9f)) : gfx_fade(st->fg, hovered ? 0.20f : 0.10f);
    gfx_draw_circle_v(uimedia_v2(ccx, st->cy), radius, disc);
    const UiMediaGlyph g = uimedia_glyph(glyph);
    const float gs = (st->small_side_glyphs && !filled) ? st->small : st->font_size;
    const float gw = uimedia_measure(g.s, gs);
    uimedia_text(g.s, ccx - gw / 2.0f, st->cy - gs / 2.0f, gs, filled ? st->filled_glyph : st->fg);
    const GfxRectangle hit = uimedia_rect(ccx - radius, st->cy - radius, radius * 2.0f, radius * 2.0f);
    if (st->on_top)
        ui_click_register_on_top(hit, uimedia_action(click));
    else
        ui_click_register(hit, uimedia_action(click));
}

// The overlay states of a YouTube picture: resolving / buffering / paused / error.
static void uimedia_youtube_overlay(const YoutubeSession *sess, bool with_status, float fit_w, float fit_size, Str *out) {
    str_clear(out);
    if (sess->resolving) {
        str_append_cstr(out, "Resolving stream...");
    } else if (sess->playback.playing && sess->playback.buffering) {
        str_append_cstr(out, "Buffering...");
    } else if (sess->playback.playing && sess->playback.paused) {
        str_append_cstr(out, uimedia_glyph(0xf04c).s);  // nf-fa-pause
    } else if (with_status && !sess->playback.playing && sess->status.len) {
        Str ascii = STR_INIT;
        ui_media_youtube_ui_text(sv_from_cstr(str_cstr(&sess->status)), &ascii);
        if (fit_w < 0.0f)
            str_set(out, str_view(&ascii));
        else
            ui_media_youtube_fit_text(str_view(&ascii), fit_w, fit_size, out);
        str_free(&ascii);
    }
}

static void uimedia_draw_overlay(StrView overlay, float x, float y, float w, float h, float size, float px, float py) {
    const float ow = ui_measure_text(overlay, size);
    const float ox = x + (w - ow) / 2.0f, oy = y + (h - size) / 2.0f;
    gfx_draw_rectangle_rounded(uimedia_rect(ox - px, oy - py, ow + 2.0f * px, size + 2.0f * py), 0.4f, 6,
                               gfx_fade(kUiMediaBlack, 0.6f));
    ui_draw_text(overlay, uimedia_v2(ox, oy), size, kUiMediaWhite, false);
}

// "elapsed / total" ("live" without a duration), or "" before anything plays.
static void uimedia_youtube_times(const YoutubeSession *sess, double pos, double dur, Str *out) {
    str_clear(out);
    if (!sess->playback.playing && !sess->info_valid) return;
    Str part = STR_INIT;
    yt_format_duration(pos, &part);
    str_append(out, str_view(&part));
    str_append_cstr(out, " / ");
    if (dur > 0.0) {
        yt_format_duration(dur, &part);
        str_append(out, str_view(&part));
    } else {
        str_append_cstr(out, "live");
    }
    str_free(&part);
}

// --- Music pane -------------------------------------------------------------------------

void ui_media_draw_music_pane(int pane_id, int buffer_id, MusicSession *sess, float x, float y, float w, float h,
                              bool is_active) {
    EditorState *ed = g_ui_editor;
    editor_music_poll(editor_music_find(ed, buffer_id), &ed->status_message_);  // auto-advance a finished track

    const GfxColor bg = uimedia_hl("NormalBg");
    const GfxColor fg = uimedia_hl("Normal");
    // The accent drives every emphasized element; dimmed when the pane
    // isn't focused so an inactive player recedes.
    const GfxColor accent = is_active ? uimedia_hl("Accent") : gfx_fade(uimedia_hl("Accent"), 0.6f);
    const GfxColor muted = uimedia_hl("MutedFg");
    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, bg);

    const float font_size = ui_menu_font_size();
    const GfxVector2 mouse = gfx_get_mouse_position();

    // Transport bar and list geometry both scale with the UI font.
    const float bar_h = roundf(font_size * 3.0f);
    const float row_h = roundf(font_size + 16.0f);
    const float list_h = uimedia_maxf(0.0f, h - bar_h);
    const int n = (int)sess->entries.len;
    const float total = (float)n * row_h;

    // Keep the keyboard selection visible, then honor wheel scrolling, then clamp.
    if (n > 0) {
        const float sel_top = (float)sess->selected * row_h;
        const float sel_bot = sel_top + row_h;
        if (sel_top < sess->scroll) sess->scroll = sel_top;
        if (sel_bot > sess->scroll + list_h) sess->scroll = sel_bot - list_h;
    }
    const bool mouse_in_list = mouse.x >= x && mouse.x <= x + w && mouse.y >= y && mouse.y <= y + list_h;
    if (mouse_in_list) {
        const float wheel = gfx_get_mouse_wheel_move_v().y;
        if (wheel != 0.0f) sess->scroll -= wheel * row_h * 3.0f;
    }
    sess->scroll = uimedia_clampf(sess->scroll, 0.0f, uimedia_maxf(0.0f, total - list_h));

    // --- Entry list ---
    gfx_begin_scissor_mode((int)x, (int)y, (int)w, (int)list_h);
    const float pad = roundf(font_size * 0.7f);
    for (int i = 0; i < n; i++) {
        const MusicEntry *e = &sess->entries.items[(size_t)i];
        const float ry = y + (float)i * row_h - sess->scroll;
        if (ry + row_h <= y || ry >= y + list_h) continue;  // fully clipped

        const bool is_selected = (i == sess->selected);
        bool is_playing_row = false;
        if (!e->is_dir) {
            Str full = path_join(str_view(&sess->cur_dir), str_view(&e->name));
            is_playing_row = sv_eq(str_view(&full), str_view(&sess->cur_song_path));
            str_free(&full);
        }
        const bool hover = mouse_in_list && mouse.y >= ry && mouse.y < ry + row_h;

        // Rounded row highlight, inset from the pane edges; selected wins
        // over hover; a thin accent bar marks the selected row.
        const GfxRectangle row_rect = uimedia_rect(x + pad, ry + 2.0f, w - 2.0f * pad, row_h - 4.0f);
        if (is_selected) {
            gfx_draw_rectangle_rounded(row_rect, 0.35f, 6, gfx_fade(accent, 0.16f));
            gfx_draw_rectangle_rounded(uimedia_rect(x + pad, ry + 5.0f, 3.0f, row_h - 10.0f), 1.0f, 4, accent);
        } else if (hover) {
            gfx_draw_rectangle_rounded(row_rect, 0.35f, 6, gfx_fade(fg, 0.06f));
        }

        const int icon_cp = e->is_dir ? 0xf07b : 0xf001;  // nf-fa-folder / nf-fa-music
        const GfxColor icon_c = is_playing_row ? accent : (e->is_dir ? muted : gfx_fade(fg, 0.75f));
        const GfxColor text_c = is_playing_row ? accent : fg;
        const float text_y = ry + (row_h - font_size) / 2.0f;
        const float icon_x = x + pad + 10.0f;
        uimedia_text(uimedia_glyph(icon_cp).s, icon_x, text_y, font_size, icon_c);
        uimedia_text(str_cstr(&e->name), icon_x + font_size + 12.0f, text_y, font_size, text_c);
        // A "now playing" badge on the right of the active song;
        // directories get a right-aligned chevron.
        if (is_playing_row) {
            const UiMediaGlyph badge = uimedia_glyph(0xf028);  // volume icon = audible
            uimedia_text(badge.s, x + w - pad - 14.0f - uimedia_measure(badge.s, font_size), text_y, font_size, accent);
        } else if (e->is_dir) {
            const UiMediaGlyph chev = uimedia_glyph(0xf054);  // nf-fa-chevron_right
            uimedia_text(chev.s, x + w - pad - 14.0f - uimedia_measure(chev.s, font_size), text_y, font_size, muted);
        }

        const float rh = uimedia_minf(row_h, (y + list_h) - ry);
        if (rh > 2.0f) {
            UiMediaClick c = uimedia_click(UIMEDIA_MUSIC_ROW, buffer_id, pane_id);
            c.index = i;
            ui_click_register(uimedia_rect(x, ry, w, rh), uimedia_action(&c));
        }
    }
    if (n == 0) {
        uimedia_text("This folder has no songs or subfolders.", x + pad + 10.0f, y + pad, font_size, muted);
    }
    gfx_end_scissor_mode();

    // --- Transport bar ---
    const float bar_y = y + list_h;
    gfx_draw_rectangle((int)x, (int)bar_y, (int)w, (int)bar_h, uimedia_hl("MenuBar"));
    gfx_draw_rectangle((int)x, (int)bar_y, (int)w, 1, gfx_fade(fg, 0.12f));

    const float cy = bar_y + bar_h / 2.0f;
    const float r_small = roundf(font_size * 0.95f);
    const float r_big = roundf(font_size * 1.25f);
    const float gap = roundf(font_size * 0.7f);

    UiMediaCircleStyle st;
    memset(&st, 0, sizeof st);
    st.mouse = mouse;
    st.cy = cy;
    st.accent = accent;
    st.fg = fg;
    st.filled_glyph = bg;
    st.font_size = font_size;
    const float prev_cx = x + pad + r_small;
    const float play_cx = prev_cx + r_small + gap + r_big;
    const float next_cx = play_cx + r_big + gap + r_small;
    UiMediaClick c = uimedia_click(UIMEDIA_MUSIC_PREV, buffer_id, pane_id);
    uimedia_circle_button(&st, prev_cx, r_small, 0xf048, false, &c);
    c.act = UIMEDIA_MUSIC_PLAY;
    uimedia_circle_button(&st, play_cx, r_big, sess->playing ? 0xf04c : 0xf04b, true, &c);
    c.act = UIMEDIA_MUSIC_NEXT;
    uimedia_circle_button(&st, next_cx, r_small, 0xf051, false, &c);

    // Volume: a speaker glyph that reflects the level, a rounded track with
    // an accent-filled portion, and a knob; drag anywhere in a taller hit
    // band (polled per frame, like the video pane's scrub bar).
    const float vol = uimedia_clampf(sess->volume, 0.0f, 1.0f);
    const int vol_glyph = vol <= 0.001f ? 0xf026 : (vol < 0.5f ? 0xf027 : 0xf028);
    const float vol_icon_x = next_cx + r_small + gap * 1.5f;
    uimedia_text(uimedia_glyph(vol_glyph).s, vol_icon_x, cy - font_size / 2.0f, font_size, muted);
    const float slider_x = vol_icon_x + font_size + 12.0f;
    const float slider_w = roundf(font_size * 5.0f);
    const float track_h = roundf(font_size * 0.28f);
    const GfxRectangle track = uimedia_rect(slider_x, cy - track_h / 2.0f, slider_w, track_h);
    gfx_draw_rectangle_rounded(track, 1.0f, 6, gfx_fade(fg, 0.18f));
    gfx_draw_rectangle_rounded(uimedia_rect(slider_x, track.y, slider_w * vol, track_h), 1.0f, 6, accent);
    const float knob_x = slider_x + slider_w * vol;
    gfx_draw_circle_v(uimedia_v2(knob_x, cy), track_h * 1.6f, fg);
    const GfxRectangle slider_hit = uimedia_rect(slider_x - r_small, bar_y, slider_w + 2.0f * r_small, bar_h);
    const bool in_slider = mouse.x >= slider_hit.x && mouse.x <= slider_hit.x + slider_hit.width && mouse.y >= slider_hit.y &&
                           mouse.y <= slider_hit.y + slider_hit.height;
    if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT) && in_slider && slider_w > 0) {
        editor_pane_focus(ed, pane_id);
        editor_music_volume(sess, uimedia_clampf((mouse.x - slider_x) / slider_w, 0.0f, 1.0f));
    }

    // Now-playing readout, right-aligned: the title, then a dimmed
    // "· artist" and elapsed/total time.
    const float readout_left = slider_x + slider_w + gap * 1.5f;
    if (sess->cur_title.len != 0 && readout_left < x + w - pad) {
        const double elapsed = sess->sound_loaded ? gfx_get_sound_time_played(sess->sound) : 0.0;
        char buf[64];
        snprintf(buf, sizeof buf, "%d:%02d / %d:%02d", (int)elapsed / 60, (int)elapsed % 60, (int)sess->cur_duration / 60,
                 (int)sess->cur_duration % 60);
        Str tail = STR_INIT;
        if (sess->cur_artist.len) {
            str_append_cstr(&tail, "  \xc2\xb7  ");
            str_append_cstr(&tail, str_cstr(&sess->cur_artist));
        }
        str_append_cstr(&tail, "    ");
        str_append_cstr(&tail, buf);
        const char *title = str_cstr(&sess->cur_title);
        const float tail_w = ui_measure_text(str_view(&tail), font_size);
        const float title_w = uimedia_measure(title, font_size);
        const float rx = uimedia_maxf(readout_left, x + w - pad - tail_w - title_w);
        gfx_begin_scissor_mode((int)readout_left, (int)bar_y, (int)uimedia_maxf(0.0f, x + w - pad - readout_left), (int)bar_h);
        uimedia_text(title, rx, cy - font_size / 2.0f, font_size, fg);
        ui_draw_text(str_view(&tail), uimedia_v2(rx + title_w, cy - font_size / 2.0f), font_size, muted, false);
        gfx_end_scissor_mode();
        str_free(&tail);
    }
}

// --- YouTube text helpers ---------------------------------------------------------------

void ui_media_youtube_ui_text(StrView s, Str *out) {
    // Chrome text is drawn from an ASCII-only atlas, so a title's non-ASCII
    // runs (accents, CJK, emoji) collapse to one '?' rather than vanishing
    // and leaving the words jammed together.
    Str res = STR_INIT;
    bool in_run = false;
    for (size_t i = 0; i < s.len; i++) {
        const unsigned char c = (unsigned char)s.ptr[i];
        if (c < 0x80) {
            str_push(&res, (char)c);
            in_run = false;
        } else if (!in_run) {
            str_push(&res, '?');
            in_run = true;
        }
    }
    str_set(out, str_view(&res));
    str_free(&res);
}

void ui_media_youtube_fit_text(StrView s, float max_w, float font_size, Str *out) {
    if (max_w <= 0.0f) {
        str_clear(out);
        return;
    }
    if (ui_measure_text(s, font_size) <= max_w) {
        Str copy = STR_INIT;
        str_set(&copy, s);
        str_set(out, str_view(&copy));
        str_free(&copy);
        return;
    }
    // `buf` holds the kept bytes with "..." right after them.
    char *buf = (char *)xmalloc(s.len + 4);
    if (s.len) memcpy(buf, s.ptr, s.len);
    size_t n = s.len;
    memcpy(buf + n, "...", 4);
    while (n > 0 && ui_measure_text(sv_make(buf, n + 3), font_size) > max_w) {
        n--;
        memcpy(buf + n, "...", 4);
    }
    if (n == 0)
        str_clear(out);
    else
        str_set(out, sv_make(buf, n + 3));
    free(buf);
}

// Fit text of an ASCII-folded C string, drawn at (x, y).
static void uimedia_fit_ui_text(const char *s, float max_w, float size, float x, float y, GfxColor tint) {
    Str ascii = STR_INIT, fit = STR_INIT;
    ui_media_youtube_ui_text(sv_from_cstr(s), &ascii);
    ui_media_youtube_fit_text(str_view(&ascii), max_w, size, &fit);
    ui_draw_text(str_view(&fit), uimedia_v2(x, y), size, tint, false);
    str_free(&ascii);
    str_free(&fit);
}

// --- YouTube pane -----------------------------------------------------------------------

// The pane's own key sheet ('?'); an empty `key` is a section heading.
// HandleYoutubeInput owns the keys themselves: edit the two together.
typedef struct UiMediaHelpRow {
    const char *key;
    const char *what;
} UiMediaHelpRow;

static const UiMediaHelpRow kUiMediaYoutubeHelpRows[] = {
    {"", "Playback"},
    {"Ctrl+Space", "play / pause"},
    {"Enter", "play the selection (pause the playing one)"},
    {"x", "stop"},
    {"", "Volume"},
    {"h / l", "volume down / up"},
    {"+ / -", "volume up / down"},
    {"m", "mute"},
    {"", "Seek"},
    {"H / L", "back / forward 10 seconds"},
    {"Left / Right", "back / forward 10 seconds"},
    {"S-Left / S-Right", "back / forward a minute"},
    {"0 ... 9", "jump to 0% ... 90%"},
    {"", "Results"},
    {"Ctrl+h / Ctrl+p", "previous result"},
    {"Ctrl+l / Ctrl+n", "next result"},
    {"n / p", "next / previous result"},
    {"j / k", "move the selection"},
    {"g / G", "first / last result"},
    {"r", "hide / show the result list"},
    {"", "Pane"},
    {"/ or s", "search YouTube"},
    {"o", "open a watch URL or video id"},
    {"i", "hide the player, keep it playing"},
    {"q", "close the player"},
    {"?", "this sheet (Esc closes it)"},
};

void ui_media_draw_youtube_pane(int pane_id, int buffer_id, YoutubeSession *sess, float x, float y, float w, float h,
                                bool is_active) {
    EditorState *ed = g_ui_editor;
    editor_youtube_poll(editor_youtube_find(ed, buffer_id));
    uimedia_prune_youtube_textures();

    const GfxColor bg = uimedia_hl("NormalBg");
    const GfxColor fg = uimedia_hl("Normal");
    const GfxColor accent = is_active ? uimedia_hl("Accent") : gfx_fade(uimedia_hl("Accent"), 0.6f);
    const GfxColor muted = uimedia_hl("MutedFg");
    const GfxColor red = uimedia_hl("Red");
    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, bg);

    const float font_size = ui_menu_font_size();
    const float small = roundf(font_size * 0.85f);
    const GfxVector2 mouse = gfx_get_mouse_position();
    const float pad = roundf(font_size * 0.7f);
    const float bar_h = roundf(font_size * 3.0f);
    // The "?: help" line along the very bottom edge, under the transport
    // bar -- so `chrome_h`, not bar_h, is what the video/list stay clear of.
    const float footer_h = roundf(small + 7.0f);
    const float chrome_h = bar_h + footer_h;

    // --- Geometry: video (if any) on top, transport bar at the bottom, results between.
    const bool has_player = sess->playback.playing || sess->info_valid || sess->playback.frame_rgba || sess->resolving;
    float video_h = 0.0f;
    if (has_player) {
        if (!sess->show_results) {
            video_h = uimedia_maxf(0.0f, h - chrome_h);
        } else {
            video_h = uimedia_clampf(w * 9.0f / 16.0f, roundf(font_size * 6.0f), roundf((h - chrome_h) * 0.6f));
            video_h = uimedia_maxf(0.0f, uimedia_minf(video_h, h - chrome_h));
        }
    }
    const float bar_y = y + h - chrome_h;
    const float list_y = y + video_h;
    const float list_h = uimedia_maxf(0.0f, bar_y - list_y);

    Str tmp = STR_INIT;

    // --- Video area ---
    if (video_h > 0.0f) {
        gfx_draw_rectangle((int)x, (int)y, (int)w, (int)video_h, kUiMediaBlack);
        GfxTexture2D tex;
        memset(&tex, 0, sizeof tex);
        if (uimedia_youtube_frame_texture(buffer_id, sess, &tex)) {
            uimedia_draw_letterboxed(tex, x, y, w, video_h);
        } else if (sess->info_valid && !sess->info.has_video) {
            // Audio-only stream: a big note glyph instead of a black box.
            const UiMediaGlyph g = uimedia_glyph(0xf001);
            const float gs = font_size * 3.0f;
            const float gw = uimedia_measure(g.s, gs);
            uimedia_text(g.s, x + (w - gw) / 2.0f, y + (video_h - gs) / 2.0f, gs, gfx_fade(fg, 0.5f));
        }
        uimedia_youtube_overlay(sess, true, -1.0f, 0.0f, &tmp);
        if (tmp.len) uimedia_draw_overlay(str_view(&tmp), x, y, w, video_h, font_size, 10.0f, 6.0f);
        // Click on the picture = play/pause, like every video player.
        uimedia_register(uimedia_rect(x, y, w, video_h), UIMEDIA_YT_PICTURE, buffer_id, pane_id);
    }

    // --- Result list ---
    const float row_h = roundf(font_size * 2.9f);
    const float header_h = roundf(font_size * 1.9f);
    const int n = (int)sess->results.len;
    if (list_h > 0.0f) {
        // Header line: query + count, or the status/hint text.
        {
            Str head = STR_INIT;
            if (sess->searching) {
                str_appendf(&head, "Searching \"%s\"...", str_cstr(&sess->query));
            } else if (n > 0) {
                str_appendf(&head, "\"%s\"  %d results", str_cstr(&sess->query), n);
            } else if (sess->status.len && !has_player) {
                str_append_cstr(&head, str_cstr(&sess->status));
            } else {
                str_append_cstr(&head, "Press / to search YouTube, o to open a URL");
            }
            const UiMediaGlyph icon = uimedia_glyph(0xf167);  // nf-fa-youtube
            uimedia_text(icon.s, x + pad, list_y + (header_h - font_size) / 2.0f, font_size, red);
            const float hx = x + pad + uimedia_measure(icon.s, font_size) + 8.0f;
            uimedia_fit_ui_text(str_cstr(&head), x + w - pad - hx, small, hx, list_y + (header_h - small) / 2.0f,
                                n > 0 ? fg : muted);
            gfx_draw_rectangle((int)x, (int)(list_y + header_h - 1.0f), (int)w, 1, gfx_fade(fg, 0.10f));
            str_free(&head);
        }
        const float rows_y = list_y + header_h;
        const float rows_h = uimedia_maxf(0.0f, list_h - header_h);
        const float total = (float)n * row_h;
        if (n > 0) {
            const float sel_top = (float)sess->selected * row_h;
            const float sel_bot = sel_top + row_h;
            if (sel_top < sess->scroll) sess->scroll = sel_top;
            if (sel_bot > sess->scroll + rows_h) sess->scroll = sel_bot - rows_h;
        }
        const bool mouse_in_list = mouse.x >= x && mouse.x <= x + w && mouse.y >= rows_y && mouse.y <= rows_y + rows_h;
        if (mouse_in_list) {
            const float wheel = gfx_get_mouse_wheel_move_v().y;
            if (wheel != 0.0f) sess->scroll -= wheel * row_h * 2.0f;
        }
        sess->scroll = uimedia_clampf(sess->scroll, 0.0f, uimedia_maxf(0.0f, total - rows_h));
        // Rows are clipped to their own band so a row scrolled partly out
        // never paints over the header above.
        gfx_begin_scissor_mode((int)x, (int)rows_y, (int)w, (int)rows_h);

        const float thumb_h = row_h - 8.0f;
        const float thumb_w = roundf(thumb_h * 16.0f / 9.0f);
        for (int i = 0; i < n; i++) {
            const YtSearchResult *r = &sess->results.items[(size_t)i];
            const float ry = rows_y + (float)i * row_h - sess->scroll;
            if (ry + row_h <= rows_y || ry >= rows_y + rows_h) continue;
            const bool is_selected = (i == sess->selected);
            const bool is_playing_row = (i == sess->now_result && sess->playback.playing);
            const bool hover = mouse_in_list && mouse.y >= ry && mouse.y < ry + row_h;
            const GfxRectangle row_rect = uimedia_rect(x + pad, ry + 2.0f, w - 2.0f * pad, row_h - 4.0f);
            if (is_selected) {
                gfx_draw_rectangle_rounded(row_rect, 0.25f, 6, gfx_fade(accent, 0.16f));
                gfx_draw_rectangle_rounded(uimedia_rect(x + pad, ry + 5.0f, 3.0f, row_h - 10.0f), 1.0f, 4, accent);
            } else if (hover) {
                gfx_draw_rectangle_rounded(row_rect, 0.25f, 6, gfx_fade(fg, 0.06f));
            }
            // Thumbnail (or a placeholder box while it loads).
            const GfxRectangle trect = uimedia_rect(x + pad + 10.0f, ry + 4.0f, thumb_w, thumb_h);
            GfxTexture2D ttex;
            memset(&ttex, 0, sizeof ttex);
            if (uimedia_youtube_thumb_texture(buffer_id, sess, i, &ttex)) {
                const GfxRectangle src = uimedia_rect(0, 0, (float)ttex.width, (float)ttex.height);
                gfx_draw_texture_pro(ttex, src, trect, uimedia_v2(0, 0), 0.0f, kUiMediaWhite);
            } else {
                gfx_draw_rectangle_rec(trect, gfx_fade(fg, 0.08f));
                const UiMediaGlyph g = uimedia_glyph(r->is_live ? 0xf03d : 0xf16a);  // video-camera / youtube-play
                const float gw = uimedia_measure(g.s, font_size);
                uimedia_text(g.s, trect.x + (thumb_w - gw) / 2.0f, trect.y + (thumb_h - font_size) / 2.0f, font_size,
                             gfx_fade(fg, 0.4f));
            }
            if (r->duration_sec > 0.0 || r->is_live) {
                if (r->is_live)
                    str_set(&tmp, sv_from_cstr("LIVE"));
                else
                    yt_format_duration(r->duration_sec, &tmp);
                const float dw = ui_measure_text(str_view(&tmp), small * 0.9f);
                const GfxRectangle drect = uimedia_rect(trect.x + trect.width - dw - 8.0f, trect.y + trect.height - small - 2.0f,
                                                        dw + 6.0f, small + 2.0f);
                gfx_draw_rectangle_rounded(drect, 0.3f, 4, gfx_fade(kUiMediaBlack, 0.75f));
                ui_draw_text(str_view(&tmp), uimedia_v2(drect.x + 3.0f, drect.y + 1.0f), small * 0.9f,
                             r->is_live ? red : kUiMediaWhite, false);
            }
            // Title + channel / views.
            const float tx = trect.x + thumb_w + 12.0f;
            const float tw = x + w - pad - 12.0f - tx;
            const GfxColor title_c = is_playing_row ? accent : fg;
            uimedia_fit_ui_text(str_cstr(&r->title), tw, font_size, tx, ry + 6.0f, title_c);
            Str sub = STR_INIT, views = STR_INIT, fit = STR_INIT;
            ui_media_youtube_ui_text(sv_from_cstr(str_cstr(&r->channel)), &sub);
            yt_format_view_count(r->view_count, &views);
            if (views.len) {
                if (sub.len) str_append_cstr(&sub, "  -  ");
                str_append(&sub, str_view(&views));
            }
            ui_media_youtube_fit_text(str_view(&sub), tw, small, &fit);
            ui_draw_text(str_view(&fit), uimedia_v2(tx, ry + 6.0f + font_size + 4.0f), small, muted, false);
            str_free(&sub);
            str_free(&views);
            str_free(&fit);
            if (is_playing_row) {
                const UiMediaGlyph badge = uimedia_glyph(sess->playback.paused ? 0xf04c : 0xf028);
                uimedia_text(badge.s, x + w - pad - 10.0f - uimedia_measure(badge.s, font_size), ry + (row_h - font_size) / 2.0f,
                             font_size, accent);
            }
            const float rh = uimedia_minf(row_h, (rows_y + rows_h) - ry);
            if (rh > 2.0f) {
                UiMediaClick c = uimedia_click(UIMEDIA_YT_ROW, buffer_id, pane_id);
                c.index = i;
                ui_click_register(uimedia_rect(x, uimedia_maxf(ry, rows_y), w, rh), uimedia_action(&c));
            }
        }
        if (n == 0 && !sess->searching) {
            // Empty state: logo + key hints.
            const float cy0 = rows_y + rows_h / 2.0f;
            const UiMediaGlyph logo = uimedia_glyph(0xf167);
            const float ls = font_size * 3.2f;
            const float lw = uimedia_measure(logo.s, ls);
            if (rows_h > ls * 3.0f) {
                uimedia_text(logo.s, x + (w - lw) / 2.0f, cy0 - ls, ls, red);
                // One hint per line, each short enough for a narrow split;
                // stop at the bottom edge rather than running under the bar.
                static const char *const hints[] = {"/  search      o  open URL", "Enter  play      C-Space  pause",
                                                    "h / l  volume      H / L  seek 10s",
                                                    "C-h / C-l  prev / next      m  mute",
                                                    "r  hide list      q  close      ?  help"};
                float hy = cy0 + 10.0f;
                for (size_t k = 0; k < sizeof hints / sizeof hints[0]; k++) {
                    if (hy + small > rows_y + rows_h) break;
                    const float hw = uimedia_measure(hints[k], small);
                    uimedia_text(hints[k], x + uimedia_maxf(pad, (w - hw) / 2.0f), hy, small, muted);
                    hy += small + 6.0f;
                }
            }
        }
        gfx_end_scissor_mode();
    }

    // --- Transport bar ---
    gfx_draw_rectangle((int)x, (int)bar_y, (int)w, (int)bar_h, uimedia_hl("MenuBar"));
    gfx_draw_rectangle((int)x, (int)bar_y, (int)w, 1, gfx_fade(fg, 0.12f));
    const float cy = bar_y + bar_h / 2.0f;
    const float r_small = roundf(font_size * 0.95f);
    const float r_big = roundf(font_size * 1.25f);
    const float gap = roundf(font_size * 0.7f);
    UiMediaCircleStyle st;
    memset(&st, 0, sizeof st);
    st.mouse = mouse;
    st.cy = cy;
    st.accent = accent;
    st.fg = fg;
    st.filled_glyph = bg;
    st.font_size = font_size;
    const float prev_cx = x + pad + r_small;
    const float play_cx = prev_cx + r_small + gap + r_big;
    const float next_cx = play_cx + r_big + gap + r_small;
    {
        UiMediaClick c = uimedia_click(UIMEDIA_YT_PREV, buffer_id, pane_id);
        c.focus = true;
        uimedia_circle_button(&st, prev_cx, r_small, 0xf048, false, &c);
        c.act = UIMEDIA_YT_PLAY;
        uimedia_circle_button(&st, play_cx, r_big, (sess->playback.playing && !sess->playback.paused) ? 0xf04c : 0xf04b,
                              true, &c);
        c.act = UIMEDIA_YT_NEXT;
        uimedia_circle_button(&st, next_cx, r_small, 0xf051, false, &c);
    }

    // Volume (speaker glyph + slider), right of the buttons.
    const float vol = sess->playback.muted ? 0.0f : uimedia_clampf(sess->playback.volume, 0.0f, 1.0f);
    const int vol_glyph = vol <= 0.001f ? 0xf026 : (vol < 0.5f ? 0xf027 : 0xf028);
    const float vol_icon_x = next_cx + r_small + gap * 1.5f;
    uimedia_text(uimedia_glyph(vol_glyph).s, vol_icon_x, cy - font_size / 2.0f, font_size, muted);
    uimedia_register(uimedia_rect(vol_icon_x - 4.0f, cy - font_size, font_size + 8.0f, font_size * 2.0f), UIMEDIA_YT_MUTE,
                     buffer_id, pane_id);
    const float slider_x = vol_icon_x + font_size + 12.0f;
    const float slider_w = roundf(font_size * 4.0f);
    const float track_h = roundf(font_size * 0.28f);
    const GfxRectangle track = uimedia_rect(slider_x, cy - track_h / 2.0f, slider_w, track_h);
    gfx_draw_rectangle_rounded(track, 1.0f, 6, gfx_fade(fg, 0.18f));
    gfx_draw_rectangle_rounded(uimedia_rect(slider_x, track.y, slider_w * vol, track_h), 1.0f, 6, accent);
    gfx_draw_circle_v(uimedia_v2(slider_x + slider_w * vol, cy), track_h * 1.6f, fg);
    const GfxRectangle slider_hit = uimedia_rect(slider_x - r_small, bar_y, slider_w + 2.0f * r_small, bar_h);
    const bool in_slider = gfx_check_collision_point_rec(mouse, slider_hit);
    if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT) && in_slider && slider_w > 0) {
        editor_pane_focus(ed, pane_id);
        youtube_playback_set_volume(&sess->playback, uimedia_clampf((mouse.x - slider_x) / slider_w, 0.0f, 1.0f));
    }

    // Progress: "elapsed / total" readout then a click-to-seek bar filling the rest.
    const double dur = editor_youtube_duration(sess);
    const double pos = sess->playback.playing ? sess->playback.position_sec : 0.0;
    Str times = STR_INIT;
    uimedia_youtube_times(sess, pos, dur, &times);
    const float readout_x = slider_x + slider_w + gap * 1.5f;
    const float times_w = times.len == 0 ? 0.0f : ui_measure_text(str_view(&times), small);
    if (times.len) ui_draw_text(str_view(&times), uimedia_v2(readout_x, cy - small / 2.0f), small, muted, false);
    const float prog_x = readout_x + times_w + (times.len == 0 ? 0.0f : gap);
    const float prog_w = uimedia_maxf(0.0f, x + w - pad - prog_x);
    str_free(&times);
    if (prog_w > 40.0f) {
        // Title above the bar, bar itself a thin track in the lower half.
        const float title_y = bar_y + 6.0f;
        if (sess->now_title.len) {
            uimedia_fit_ui_text(str_cstr(&sess->now_title), prog_w, small, prog_x, title_y,
                                sess->playback.playing ? fg : muted);
        }
        const GfxRectangle ptrack = uimedia_rect(prog_x, cy + small * 0.5f, prog_w, track_h);
        gfx_draw_rectangle_rounded(ptrack, 1.0f, 6, gfx_fade(fg, 0.18f));
        if (dur > 0.0 && sess->playback.playing) {
            const float t = (float)uimedia_clampd(pos / dur, 0.0, 1.0);
            gfx_draw_rectangle_rounded(uimedia_rect(prog_x, ptrack.y, prog_w * t, track_h), 1.0f, 6, red);
            gfx_draw_circle_v(uimedia_v2(prog_x + prog_w * t, ptrack.y + track_h / 2.0f), track_h * 1.4f, fg);
        }
        if (dur > 0.0) {
            UiMediaClick c = uimedia_click(UIMEDIA_YT_SEEK, buffer_id, pane_id);
            c.focus = true;
            c.prog_x = prog_x;
            c.prog_w = prog_w;
            c.dur = dur;
            ui_click_register(uimedia_rect(prog_x, ptrack.y - 8.0f, prog_w, track_h + 16.0f), uimedia_action(&c));
        }
    }

    // --- Footer: the one-line "?: help" hint along the bottom edge (a
    // sidebar footer's shape: rule above, dimmed text, Yellow while the
    // sheet is up). ---
    {
        const float fy = y + h - footer_h;
        gfx_draw_rectangle((int)x + 2, (int)fy, (int)w - 4, 1, gfx_fade(fg, 0.12f));
        const char *hint = sess->show_help ? "Esc: back to the player" : "?: help";
        uimedia_text(hint, x + pad, fy + 3.0f, small, sess->show_help ? uimedia_hl("Yellow") : muted);
    }

    // --- Key sheet ('?'), over the whole pane: a modal readout
    // (HandleYoutubeInput swallows the pane's keys while it is up). ---
    if (sess->show_help) {
        const size_t row_count = sizeof kUiMediaYoutubeHelpRows / sizeof kUiMediaYoutubeHelpRows[0];
        const float hrow = roundf(small + 5.0f);
        float key_w = 0.0f, what_w = 0.0f;
        for (size_t i = 0; i < row_count; i++) {
            const UiMediaHelpRow *r = &kUiMediaYoutubeHelpRows[i];
            if (r->key[0] != '\0') key_w = uimedia_maxf(key_w, uimedia_measure(r->key, small));
            what_w = uimedia_maxf(what_w, uimedia_measure(r->what, small));
        }
        const float key_gap = roundf(font_size * 0.8f);
        const float col_w = key_w + key_gap + what_w;
        const float col_gap = roundf(font_size * 1.6f);
        const float box_pad = roundf(font_size * 0.9f);
        const float title = font_size + 10.0f;
        // One column, or two side by side when one would run off the
        // pane's bottom edge and there is width for the pair.
        size_t split = row_count;
        float box_w = col_w + 2.0f * box_pad;
        float box_h = title + (float)row_count * hrow + 2.0f * box_pad;
        if (box_h > h - 12.0f && w >= 2.0f * col_w + col_gap + 2.0f * box_pad + 12.0f) {
            split = (row_count + 1) / 2;
            box_w = 2.0f * col_w + col_gap + 2.0f * box_pad;
            box_h = title + (float)split * hrow + 2.0f * box_pad;
        }
        box_w = uimedia_minf(box_w, w - 8.0f);
        box_h = uimedia_minf(box_h, h - 8.0f);
        const float bx = roundf(x + (w - box_w) / 2.0f);
        const float by = roundf(y + (h - box_h) / 2.0f);
        gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, gfx_fade(kUiMediaBlack, 0.5f));
        const GfxRectangle box = uimedia_rect(bx, by, box_w, box_h);
        gfx_draw_rectangle_rounded(box, 0.04f, 8, gfx_fade(bg, 0.97f));
        gfx_draw_rectangle_rounded_lines(box, 0.04f, 8, gfx_fade(fg, 0.25f));
        // Clipped to the box so a pane too short for even the two-column
        // form drops rows off the bottom instead of painting outside it.
        gfx_begin_scissor_mode((int)bx, (int)by, (int)box_w, (int)box_h);
        {
            const UiMediaGlyph logo = uimedia_glyph(0xf167);  // nf-fa-youtube
            uimedia_text(logo.s, bx + box_pad, by + box_pad, font_size, red);
            uimedia_text("Player keys", bx + box_pad + uimedia_measure(logo.s, font_size) + 8.0f, by + box_pad, font_size, fg);
        }
        for (size_t i = 0; i < row_count; i++) {
            const UiMediaHelpRow *r = &kUiMediaYoutubeHelpRows[i];
            const bool second = i >= split;
            const float cx = bx + box_pad + (second ? col_w + col_gap : 0.0f);
            const float ry2 = by + box_pad + title + (float)(second ? i - split : i) * hrow;
            if (r->key[0] == '\0') {
                // Section heading: the accent, in the key column's place.
                uimedia_text(r->what, cx, ry2, small, accent);
                continue;
            }
            uimedia_text(r->key, cx, ry2, small, fg);
            uimedia_text(r->what, cx + key_w + key_gap, ry2, small, muted);
        }
        gfx_end_scissor_mode();
        // A click anywhere in the pane puts the sheet away -- on top of the
        // regions registered above, which would otherwise win.
        uimedia_register_on_top(uimedia_rect(x, y, w, h), UIMEDIA_YT_HELP_CLOSE, buffer_id, pane_id);
    }

    // Focus fallback for whatever the regions above don't cover (registered
    // last: first match wins).
    ui_click_register(uimedia_rect(x, y, w, h), (UiAction){uimedia_focus_action_fn, (void *)(intptr_t)pane_id, NULL, NULL});
    str_free(&tmp);
}

// --- Miniplayer -------------------------------------------------------------------------

// A glyph button on a strip: hover wash (when `hover_bg`), glyph, and its
// hit box registered on top. Returns the glyph's width.
static float uimedia_glyph_button(GfxVector2 mouse, float gx, float top, float strip_h, float cy, float font_size, int glyph,
                                  bool hover_bg, GfxColor hover_c, GfxColor idle_c, GfxColor wash, UiAction action) {
    const UiMediaGlyph g = uimedia_glyph(glyph);
    const float gw = uimedia_measure(g.s, font_size);
    const GfxRectangle hit = uimedia_rect(gx - 4.0f, top, gw + 8.0f, strip_h);
    const bool hovered = uimedia_in_rect(mouse, hit);
    if (hover_bg && hovered) gfx_draw_rectangle_rounded(hit, 0.3f, 4, wash);
    uimedia_text(g.s, gx, cy - font_size / 2.0f, font_size, hovered ? hover_c : idle_c);
    ui_click_register_on_top(hit, action);
    return gw;
}

static UiAction uimedia_action_of(UiMediaAct act, int buffer_id) {
    const UiMediaClick c = uimedia_click(act, buffer_id, -1);
    return uimedia_action(&c);
}

void ui_media_draw_youtube_miniplayer(void) {
    EditorState *ed = g_ui_editor;
    // The pill resets this every frame it draws; a frame without the pill
    // (no track, zen mode, status bar hidden) folds the popup up.
    const bool pill_drawn = g_youtube_mini_pill_drawn;
    g_youtube_mini_pill_drawn = false;
    if (!g_youtube_mini_open) {
        memset(&g_youtube_mini_rect, 0, sizeof g_youtube_mini_rect);
        return;
    }
    const int buffer_id = editor_youtube_buffer_id(ed);
    YoutubeSession *yt = buffer_id >= 0 ? editor_youtube_find(ed, buffer_id) : NULL;
    if (!pill_drawn || !yt) {
        g_youtube_mini_open = false;
        memset(&g_youtube_mini_rect, 0, sizeof g_youtube_mini_rect);
        return;
    }
    YoutubeSession *sess = yt;
    // No poll here: the pane polls when the player is visible,
    // YoutubePollOffscreen when it isn't -- either way frame_rgba is fresh.

    const GfxColor fg = uimedia_hl("Normal");
    const GfxColor accent = uimedia_hl("Accent");
    const GfxColor muted = uimedia_hl("MutedFg");
    const GfxColor red = uimedia_hl("Red");
    const GfxColor panel = uimedia_hl("Picker");
    const GfxColor border = uimedia_hl("PickerBorder");
    const float font_size = ui_menu_font_size();
    const float small = roundf(font_size * 0.85f);
    const float pad = roundf(font_size * 0.6f);
    const GfxVector2 mouse = gfx_get_mouse_position();
    const int screen_w = gfx_get_screen_width();

    // --- Geometry: 16:9 picture on top, a title row, then the transport row. ---
    const float r_small = roundf(font_size * 0.8f);
    const float r_big = roundf(font_size * 1.05f);
    const float gap = roundf(font_size * 0.5f);
    float w = uimedia_clampf(roundf(font_size * 24.0f), 240.0f, 420.0f);
    w = uimedia_minf(w, (float)screen_w - 2.0f * (float)UIMEDIA_MARGIN_X);
    const float video_h = roundf(w * 9.0f / 16.0f);
    const float seek_h = roundf(font_size * 0.9f);  // the click-to-seek strip under the picture
    const float title_h = roundf(font_size * 1.9f);
    const float bar_h = roundf(r_big * 2.0f + pad * 1.5f);
    const float h = video_h + seek_h + title_h + bar_h;
    // Right edge flush with the pill's, bottom just clear of the status bar.
    float x = g_youtube_mini_anchor.x + g_youtube_mini_anchor.width - w;
    x = uimedia_clampf(x, (float)UIMEDIA_MARGIN_X,
                       uimedia_maxf((float)UIMEDIA_MARGIN_X, (float)screen_w - w - UIMEDIA_MARGIN_X));
    const float y = uimedia_maxf(0.0f, g_youtube_mini_anchor.y - 6.0f - h);
    const GfxRectangle rect = uimedia_rect(x, y, w, h);
    g_youtube_mini_rect = rect;

    // A right-click anywhere but the popup or its pill dismisses it (the
    // pill's own right-click toggles it, see the status line).
    if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT) && !uimedia_in_rect(mouse, rect) &&
        !uimedia_in_rect(mouse, g_youtube_mini_anchor)) {
        g_youtube_mini_open = false;
        memset(&g_youtube_mini_rect, 0, sizeof g_youtube_mini_rect);
        return;
    }

    // Panel. Click regions go in on top so they beat the pane-wide focus
    // fallbacks underneath; this whole-popup catch-all is registered first
    // so each control registered after it lands in front of it.
    gfx_draw_rectangle_rec(rect, panel);
    ui_click_register_on_top(rect, (UiAction){uimedia_noop, NULL, NULL, NULL});

    // --- Picture ---
    const GfxRectangle video = uimedia_rect(x, y, w, video_h);
    gfx_draw_rectangle_rec(video, kUiMediaBlack);
    GfxTexture2D tex;
    memset(&tex, 0, sizeof tex);
    if (uimedia_youtube_frame_texture(buffer_id, sess, &tex)) {
        uimedia_draw_letterboxed(tex, x, y, w, video_h);
    } else if (sess->info_valid && !sess->info.has_video) {
        const UiMediaGlyph g = uimedia_glyph(0xf001);  // nf-fa-music
        const float gs = font_size * 2.5f;
        const float gw = uimedia_measure(g.s, gs);
        uimedia_text(g.s, x + (w - gw) / 2.0f, y + (video_h - gs) / 2.0f, gs, gfx_fade(fg, 0.5f));
    }
    {
        // Same overlay states as the pane's picture.
        Str overlay = STR_INIT;
        uimedia_youtube_overlay(sess, true, w - 2.0f * pad, small, &overlay);
        if (overlay.len) uimedia_draw_overlay(str_view(&overlay), x, y, w, video_h, small, 8.0f, 5.0f);
        str_free(&overlay);
    }
    ui_click_register_on_top(video, uimedia_action_of(UIMEDIA_YT_PLAY, buffer_id));

    // --- Seek strip: a full-width progress bar right under the picture
    // (nothing to seek while a resolve is in flight or for a live stream). ---
    const double dur = editor_youtube_duration(sess);
    const double pos = sess->playback.playing ? sess->playback.position_sec : 0.0;
    const float track_h = roundf(font_size * 0.28f);
    {
        const float seek_cy = y + video_h + seek_h / 2.0f;
        const float prog_x = x + pad, prog_w = w - 2.0f * pad;
        const GfxRectangle ptrack = uimedia_rect(prog_x, seek_cy - track_h / 2.0f, prog_w, track_h);
        gfx_draw_rectangle_rounded(ptrack, 1.0f, 6, gfx_fade(fg, 0.18f));
        if (dur > 0.0 && sess->playback.playing) {
            const float t = (float)uimedia_clampd(pos / dur, 0.0, 1.0);
            gfx_draw_rectangle_rounded(uimedia_rect(prog_x, ptrack.y, prog_w * t, track_h), 1.0f, 6, red);
            gfx_draw_circle_v(uimedia_v2(prog_x + prog_w * t, seek_cy), track_h * 1.4f, fg);
        }
        if (dur > 0.0) {
            UiMediaClick c = uimedia_click(UIMEDIA_YT_SEEK, buffer_id, -1);
            c.prog_x = prog_x;
            c.prog_w = prog_w;
            c.dur = dur;
            ui_click_register_on_top(uimedia_rect(x, y + video_h, w, seek_h), uimedia_action(&c));
        }
    }

    // --- Title row: title, then mute + volume, then expand and close on the right. ---
    const float title_y = y + video_h + seek_h;
    const float title_cy = title_y + title_h / 2.0f;
    const GfxColor wash = gfx_fade(fg, 0.12f);
    float right_x = x + w - pad;
    // Close.
    right_x -= uimedia_measure(uimedia_glyph(0xf00d).s, font_size);  // nf-fa-close
    uimedia_glyph_button(mouse, right_x, title_y, title_h, title_cy, font_size, 0xf00d, true, fg, muted, wash,
                         uimedia_action_of(UIMEDIA_MINI_CLOSE, buffer_id));
    right_x -= gap;
    // Expand: bring the player pane back when it is hidden; when it is
    // already on screen this just folds the popup up.
    right_x -= uimedia_measure(uimedia_glyph(0xf065).s, font_size);  // nf-fa-expand
    uimedia_glyph_button(mouse, right_x, title_y, title_h, title_cy, font_size, 0xf065, true, fg, muted, wash,
                         uimedia_action_of(UIMEDIA_MINI_EXPAND, buffer_id));
    right_x -= gap;
    // Pop out: the floating always-on-top viewer in place of this popup.
    right_x -= uimedia_measure(uimedia_glyph(0xf2d2).s, font_size);  // nf-fa-window_restore
    uimedia_glyph_button(mouse, right_x, title_y, title_h, title_cy, font_size, 0xf2d2, true, fg, muted, wash,
                         uimedia_action_of(UIMEDIA_MINI_POPOUT, buffer_id));
    right_x -= gap * 1.5f;
    // Volume slider + speaker glyph (click = mute), same look as the pane's.
    const float slider_w = roundf(font_size * 3.5f);
    const float slider_x = right_x - slider_w;
    {
        const float vol = sess->playback.muted ? 0.0f : uimedia_clampf(sess->playback.volume, 0.0f, 1.0f);
        const GfxRectangle track = uimedia_rect(slider_x, title_cy - track_h / 2.0f, slider_w, track_h);
        gfx_draw_rectangle_rounded(track, 1.0f, 6, gfx_fade(fg, 0.18f));
        gfx_draw_rectangle_rounded(uimedia_rect(slider_x, track.y, slider_w * vol, track_h), 1.0f, 6, accent);
        gfx_draw_circle_v(uimedia_v2(slider_x + slider_w * vol, title_cy), track_h * 1.6f, fg);
        const GfxRectangle slider_hit = uimedia_rect(slider_x - r_small, title_y, slider_w + 2.0f * r_small, title_h);
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT) && uimedia_in_rect(mouse, slider_hit) && slider_w > 0) {
            youtube_playback_set_volume(&sess->playback, uimedia_clampf((mouse.x - slider_x) / slider_w, 0.0f, 1.0f));
        }
        // A plain press on the slider must not fall through to the
        // catch-all (harmless) or, worse, to anything under it.
        ui_click_register_on_top(slider_hit, (UiAction){uimedia_noop, NULL, NULL, NULL});
        const int vol_glyph = vol <= 0.001f ? 0xf026 : (vol < 0.5f ? 0xf027 : 0xf028);
        const float vol_x = slider_x - gap - uimedia_measure(uimedia_glyph(vol_glyph).s, font_size);
        uimedia_glyph_button(mouse, vol_x, title_y, title_h, title_cy, font_size, vol_glyph, true, fg, muted, wash,
                             uimedia_action_of(UIMEDIA_YT_MUTE, buffer_id));
        right_x = vol_x - gap;
    }
    if (sess->now_title.len) {
        const float avail = right_x - (x + pad);
        uimedia_fit_ui_text(str_cstr(&sess->now_title), avail, small, x + pad, title_cy - small / 2.0f,
                            sess->playback.playing ? fg : muted);
    }

    // --- Transport row ---
    const float bar_y = title_y + title_h;
    gfx_draw_rectangle((int)x, (int)bar_y, (int)w, 1, gfx_fade(fg, 0.12f));
    const float cy = bar_y + bar_h / 2.0f;
    UiMediaCircleStyle st;
    memset(&st, 0, sizeof st);
    st.mouse = mouse;
    st.cy = cy;
    st.accent = accent;
    st.fg = fg;
    st.filled_glyph = panel;
    st.font_size = font_size;
    st.small = small;
    st.small_side_glyphs = true;
    st.on_top = true;
    const float prev_cx = x + pad + r_small;
    const float play_cx = prev_cx + r_small + gap + r_big;
    const float next_cx = play_cx + r_big + gap + r_small;
    {
        UiMediaClick c = uimedia_click(UIMEDIA_YT_PREV, buffer_id, -1);
        uimedia_circle_button(&st, prev_cx, r_small, 0xf048, false, &c);
        c.act = UIMEDIA_YT_PLAY;
        uimedia_circle_button(&st, play_cx, r_big, (sess->playback.playing && !sess->playback.paused) ? 0xf04c : 0xf04b,
                              true, &c);
        c.act = UIMEDIA_YT_NEXT;
        uimedia_circle_button(&st, next_cx, r_small, 0xf051, false, &c);
    }

    // Elapsed/total, right-aligned ("live" with no duration).
    Str times = STR_INIT;
    uimedia_youtube_times(sess, pos, dur, &times);
    if (times.len) {
        const float times_w = ui_measure_text(str_view(&times), small);
        const float times_x = uimedia_maxf(next_cx + r_small + gap, x + w - pad - times_w);
        ui_draw_text(str_view(&times), uimedia_v2(times_x, cy - small / 2.0f), small, muted, false);
    }
    str_free(&times);

    gfx_draw_rectangle_lines_ex(rect, 1.0f, border);
}

// --- Floating viewer --------------------------------------------------------------------

void ui_media_close_youtube_pip(void) {
    g_youtube_pip_open = false;
    g_youtube_pip_focused = false;
    g_youtube_pip_dragging = false;
    g_youtube_pip_resizing = false;
}

void ui_media_draw_youtube_pip(void) {
    if (!g_youtube_pip_open) return;
    EditorState *ed = g_ui_editor;
    const int buffer_id = editor_youtube_buffer_id(ed);
    YoutubeSession *yt = buffer_id >= 0 ? editor_youtube_find(ed, buffer_id) : NULL;
    // Nothing to show once the player is gone or stopped for good (the
    // list ran out, an error): fold up rather than frame a black box.
    if (!yt || !yt->now_title.len || (!yt->playback.playing && !yt->playback.ended)) {
        ui_media_close_youtube_pip();
        return;
    }
    YoutubeSession *sess = yt;
    const GfxColor fg = uimedia_hl("Normal");
    const GfxColor accent = uimedia_hl("Accent");
    const GfxColor border = uimedia_hl("PickerBorder");
    const GfxColor red = uimedia_hl("Red");
    const float font_size = ui_menu_font_size();
    const float small = roundf(font_size * 0.85f);
    const GfxVector2 mouse = gfx_get_mouse_position();
    const float screen_w = (float)gfx_get_screen_width();
    const float screen_h = (float)gfx_get_screen_height();

    // --- Geometry: a 16:9 frame, size and place remembered; first open
    // parks it bottom-right at a default size. ---
    const float min_w = 160.0f;
    const float max_w = uimedia_maxf(min_w, screen_w - 2.0f * UIMEDIA_MARGIN_X);
    GfxRectangle *rect = &g_youtube_pip_rect;
    if (rect->width <= 0.0f) {
        rect->width = uimedia_clampf(roundf(font_size * 22.0f), 220.0f, 400.0f);
        rect->height = roundf(rect->width * 9.0f / 16.0f);
        rect->x = screen_w - rect->width - 16.0f;
        rect->y = screen_h - rect->height - 72.0f;
    }

    // mod1+left drag moves it, mod1+right drag resizes it (either press
    // also focuses it, like any click).
    const bool hovered = uimedia_in_rect(mouse, *rect);
    if (hovered && editor_mod1_down(ed) && !g_youtube_pip_dragging && !g_youtube_pip_resizing) {
        if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
            g_youtube_pip_dragging = true;
            g_youtube_pip_drag_offset = uimedia_v2(mouse.x - rect->x, mouse.y - rect->y);
            g_youtube_pip_focused = true;
        } else if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT)) {
            g_youtube_pip_resizing = true;
            g_youtube_pip_resize_from = mouse;
            g_youtube_pip_resize_w0 = rect->width;
            g_youtube_pip_focused = true;
        }
    }
    if (g_youtube_pip_dragging) {
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
            rect->x = mouse.x - g_youtube_pip_drag_offset.x;
            rect->y = mouse.y - g_youtube_pip_drag_offset.y;
        } else {
            g_youtube_pip_dragging = false;
        }
    }
    if (g_youtube_pip_resizing) {
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_RIGHT)) {
            // Whichever axis the mouse has travelled further along sets the
            // new width (height follows at 16:9), so a diagonal pull feels
            // like grabbing the corner.
            const float dx = mouse.x - g_youtube_pip_resize_from.x;
            const float dy = (mouse.y - g_youtube_pip_resize_from.y) * 16.0f / 9.0f;
            const float d = fabsf(dx) >= fabsf(dy) ? dx : dy;
            rect->width = uimedia_clampf(roundf(g_youtube_pip_resize_w0 + d), min_w, max_w);
        } else {
            g_youtube_pip_resizing = false;
        }
    }
    rect->width = uimedia_clampf(rect->width, min_w, max_w);
    rect->height = roundf(rect->width * 9.0f / 16.0f);
    const float w = rect->width, h = rect->height;
    rect->x = uimedia_clampf(rect->x, 0.0f, uimedia_maxf(0.0f, screen_w - w));
    rect->y = uimedia_clampf(rect->y, 0.0f, uimedia_maxf(0.0f, screen_h - h));
    const float x = rect->x, y = rect->y;

    // Regions on top of everything else's, catch-all first: a bare click
    // focuses the viewer.
    ui_click_register_on_top(*rect, uimedia_action_of(UIMEDIA_PIP_FOCUS, buffer_id));

    // --- Picture ---
    gfx_draw_rectangle_rec(*rect, kUiMediaBlack);
    GfxTexture2D tex;
    memset(&tex, 0, sizeof tex);
    if (uimedia_youtube_frame_texture(buffer_id, sess, &tex)) {
        uimedia_draw_letterboxed(tex, x, y, w, h);
    } else if (sess->info_valid && !sess->info.has_video) {
        const UiMediaGlyph g = uimedia_glyph(0xf001);  // nf-fa-music
        const float gs = font_size * 2.5f;
        const float gw = uimedia_measure(g.s, gs);
        uimedia_text(g.s, x + (w - gw) / 2.0f, y + (h - gs) / 2.0f, gs, gfx_fade(fg, 0.5f));
    }
    {
        Str overlay = STR_INIT;
        uimedia_youtube_overlay(sess, false, -1.0f, 0.0f, &overlay);
        if (overlay.len) uimedia_draw_overlay(str_view(&overlay), x, y, w, h, small, 8.0f, 5.0f);
        str_free(&overlay);
    }

    // --- Transport strip along the bottom, only while hovered/focused/dragging ---
    if (hovered || g_youtube_pip_focused || g_youtube_pip_dragging || g_youtube_pip_resizing) {
        const float strip_h = roundf(font_size * 1.9f);
        const float sy = y + h - strip_h;
        const float cy = sy + strip_h / 2.0f;
        const float pad = roundf(font_size * 0.5f);
        gfx_draw_rectangle_rec(uimedia_rect(x, sy, w, strip_h), gfx_fade(kUiMediaBlack, 0.65f));
        const GfxColor idle = gfx_fade(kUiMediaWhite, 0.8f);
        float left_x = x + pad;
        left_x += uimedia_glyph_button(mouse, left_x, sy, strip_h, cy, font_size,
                                       (sess->playback.playing && !sess->playback.paused) ? 0xf04c : 0xf04b, false,
                                       kUiMediaWhite, idle, idle, uimedia_action_of(UIMEDIA_PIP_PLAY, buffer_id)) +
                  pad;
        float right_x = x + w - pad - uimedia_measure(uimedia_glyph(0xf00d).s, font_size);  // nf-fa-close
        uimedia_glyph_button(mouse, right_x, sy, strip_h, cy, font_size, 0xf00d, false, kUiMediaWhite, idle, idle,
                             uimedia_action_of(UIMEDIA_PIP_CLOSE, buffer_id));
        right_x -= pad;
        // Seek bar between the two.
        const double dur = editor_youtube_duration(sess);
        const double pos = sess->playback.playing ? sess->playback.position_sec : 0.0;
        const float track_h = roundf(font_size * 0.28f);
        const float prog_x = left_x, prog_w = uimedia_maxf(0.0f, right_x - left_x);
        if (prog_w > 20.0f) {
            const GfxRectangle ptrack = uimedia_rect(prog_x, cy - track_h / 2.0f, prog_w, track_h);
            gfx_draw_rectangle_rounded(ptrack, 1.0f, 6, gfx_fade(kUiMediaWhite, 0.25f));
            if (dur > 0.0 && sess->playback.playing) {
                const float t = (float)uimedia_clampd(pos / dur, 0.0, 1.0);
                gfx_draw_rectangle_rounded(uimedia_rect(prog_x, ptrack.y, prog_w * t, track_h), 1.0f, 6, red);
                gfx_draw_circle_v(uimedia_v2(prog_x + prog_w * t, cy), track_h * 1.4f, kUiMediaWhite);
            }
            if (dur > 0.0) {
                UiMediaClick c = uimedia_click(UIMEDIA_PIP_SEEK, buffer_id, -1);
                c.prog_x = prog_x;
                c.prog_w = prog_w;
                c.dur = dur;
                ui_click_register_on_top(uimedia_rect(prog_x, sy, prog_w, strip_h), uimedia_action(&c));
            }
        }
        // Title and the two gestures, along the top edge.
        const float top_h = roundf(small + 10.0f);
        gfx_draw_rectangle_rec(uimedia_rect(x, y, w, top_h), gfx_fade(kUiMediaBlack, 0.65f));
#if defined(__APPLE__)
        // (A Ctrl-click is a right-click on the Mac: backend_native_macos.mm.)
        const char *gestures = "alt+drag: move   alt+ctrl+drag: resize   alt+d: close";
#else
        const char *gestures = "alt+drag: move   alt+right-drag: resize   alt+d: close";
#endif
        Str hint = STR_INIT;
        ui_media_youtube_fit_text(sv_from_cstr(gestures), w - 2.0f * pad, small, &hint);
        const float hint_w = ui_measure_text(str_view(&hint), small);
        ui_draw_text(str_view(&hint), uimedia_v2(x + w - pad - hint_w, y + 5.0f), small, gfx_fade(kUiMediaWhite, 0.7f), false);
        str_free(&hint);
        const float title_avail = w - 2.0f * pad - hint_w - pad;
        if (title_avail > 30.0f)
            uimedia_fit_ui_text(str_cstr(&sess->now_title), title_avail, small, x + pad, y + 5.0f, kUiMediaWhite);
    }

    // Border: accent while it holds keyboard focus.
    if (g_youtube_pip_focused)
        gfx_draw_rectangle_lines_ex(*rect, 2.0f, accent);
    else
        gfx_draw_rectangle_lines_ex(*rect, 1.0f, border);
}

static void uimedia_drain_input(void) {
    while (gfx_get_key_pressed() != GFX_KEY_NONE) {
    }
    while (gfx_get_char_pressed() > 0) {
    }
}

bool ui_media_handle_youtube_pip_input(void) {
    if (!g_youtube_pip_open) return false;
    EditorState *ed = g_ui_editor;
    const bool hovered = uimedia_in_rect(gfx_get_mouse_position(), g_youtube_pip_rect);
    if ((g_youtube_pip_focused || hovered) && editor_mod1_down(ed) && gfx_is_key_pressed(GFX_KEY_D)) {
        ui_media_close_youtube_pip();
        uimedia_drain_input();
        return true;
    }
    if (!g_youtube_pip_focused) return false;
    const int buffer_id = editor_youtube_buffer_id(ed);
    YoutubeSession *s = buffer_id >= 0 ? editor_youtube_find(ed, buffer_id) : NULL;
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        g_youtube_pip_focused = false;
    } else if (s && (gfx_is_key_pressed(GFX_KEY_SPACE) || gfx_is_key_pressed(GFX_KEY_K))) {
        editor_youtube_toggle_pause(s);
    } else if (s && gfx_is_key_pressed(GFX_KEY_N)) {
        editor_youtube_next(s);
    } else if (s && gfx_is_key_pressed(GFX_KEY_P)) {
        editor_youtube_prev(s);
    } else if (s && gfx_is_key_pressed(GFX_KEY_M)) {
        youtube_playback_toggle_mute(&s->playback);
    }
    uimedia_drain_input();
    return true;
}
