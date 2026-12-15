#include "editor_video.h"

#include "base/mem.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "jpeg_codec.h"

#include <math.h>

static void free_session(VideoSession *session) {
    for (size_t i = 0; i < sizeof session->frames / sizeof session->frames[0]; ++i) free(session->frames[i].rgba);
    mov_info_free(&session->mov);
    str_free(&session->path);
    free(session);
}

VideoSession *editor_video_find(const EditorState *editor, int buffer_id) {
    VideoSession **slot = intmap_get(&editor->video_sessions_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

void editor_video_store(EditorState *editor, int buffer_id, StrView path, MovInfo *mov) {
    IntMap *map = &editor->video_sessions_;
    if (!map->core.value_size) intmap_init(map, sizeof(VideoSession *));
    bool added;
    VideoSession **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    if (!added) free_session(*slot);
    VideoSession *session = xcalloc(1, sizeof *session);
    *slot = session;
    session->buffer_id = buffer_id;
    session->mov = *mov;
    *mov = (MovInfo){0};
    str_set(&session->path, path);
}

void editor_video_free_all(EditorState *editor) {
    IntMap *map = &editor->video_sessions_;
    for (size_t i = 0; i < intmap_len(map); ++i) {
        VideoSession **slot = intmap_value_at(map, i);
        free_session(*slot);
    }
    intmap_free(map);
}

bool editor_video_is_playing(const EditorState *editor) {
    const IntMap *map = &editor->video_sessions_;
    for (size_t i = 0; i < intmap_len(map); ++i) {
        VideoSession **slot = intmap_value_at(map, i);
        if ((*slot)->playing) return true;
    }
    return false;
}

const VideoFrame *editor_video_frame(const VideoSession *session, int index) {
    const VideoFrame *frame = &session->frames[(unsigned int)index % 4];
    return frame->rgba && frame->index == index ? frame : NULL;
}

static void frame_clear(VideoFrame *frame) {
    free(frame->rgba);
    *frame = (VideoFrame){0};
}

static void cache_frame(VideoSession *session, int index, Str *jpeg, Str *error) {
    if (editor_video_frame(session, index)) return;
    if (!mov_read_frame_jpeg(str_cstr(&session->path), &session->mov, index, jpeg)) return;
    int width = 0, height = 0;
    unsigned char *rgba = jpeg_decode((const unsigned char *)jpeg->ptr, jpeg->len, &width, &height, error);
    if (!rgba) return;
    VideoFrame *frame = &session->frames[(unsigned int)index % 4];
    frame_clear(frame);
    *frame = (VideoFrame){rgba, index, width, height};
}

void editor_video_update(VideoSession *session, double now) {
    if (!session || !session->mov.nframes) return;
    int last = (int)session->mov.nframes - 1;
    if (session->playing) {
        double elapsed = now - session->play_started_wall_time;
        double advanced = elapsed * session->mov.fps;
        if (advanced >= (double)(last - session->play_started_frame)) {
            session->current_frame = last;
            session->playing = false;
        } else if (advanced <= -(double)session->play_started_frame) {
            session->current_frame = 0;
        } else {
            session->current_frame = session->play_started_frame + (int)advanced;
        }
    }
    int lo = session->current_frame > 0 ? session->current_frame - 1 : 0;
    int hi = last - session->current_frame > 2 ? session->current_frame + 2 : last;
    for (size_t i = 0; i < sizeof session->frames / sizeof session->frames[0]; ++i) {
        VideoFrame *frame = &session->frames[i];
        if (frame->rgba && (frame->index < lo || frame->index > hi)) frame_clear(frame);
    }
    Str jpeg = STR_INIT, error = STR_INIT;
    for (int i = lo; i <= hi; ++i) cache_frame(session, i, &jpeg, &error);
    str_free(&jpeg);
    str_free(&error);
}

void editor_video_toggle(VideoSession *session, double now) {
    if (!session || !session->mov.nframes) return;
    if (session->playing) {
        session->playing = false;
        return;
    }
    if ((size_t)session->current_frame >= session->mov.nframes - 1) session->current_frame = 0;
    session->playing = true;
    session->play_started_wall_time = now;
    session->play_started_frame = session->current_frame;
}

void editor_video_scrub(VideoSession *session, float fraction) {
    if (session->mov.nframes <= 1) return;
    float t = fraction < 0.0f ? 0.0f : fraction > 1.0f ? 1.0f : fraction;
    session->current_frame = (int)lroundf(t * (float)(session->mov.nframes - 1));
    session->playing = false;
}

static bool held(GfxKey key) {
    return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key);
}

VideoInputAction editor_video_input(VideoSession *session, int leader, bool has_bindings) {
    if (session->mov.nframes) {
        if (held(GFX_KEY_LEFT)) {
            session->playing = false;
            if (session->current_frame > 0) --session->current_frame;
        }
        if (held(GFX_KEY_RIGHT)) {
            session->playing = false;
            if ((size_t)session->current_frame + 1 < session->mov.nframes) ++session->current_frame;
        }
    }
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp == ':') return VIDEO_INPUT_COMMAND;
        if (cp == ' ' && session->mov.nframes) editor_video_toggle(session, gfx_get_time());
        else if (cp == leader && has_bindings) return VIDEO_INPUT_LEADER;
    }
    return VIDEO_INPUT_NONE;
}
