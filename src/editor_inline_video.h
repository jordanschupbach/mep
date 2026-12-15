#ifndef MEP_EDITOR_INLINE_VIDEO_H
#define MEP_EDITOR_INLINE_VIDEO_H

#include "base/array.h"
#include "gfx/types.h"
#include "mov_container.h"
#include "mp4_player.h"

typedef enum InlineVideoBackend {
    INLINE_VIDEO_NONE, INLINE_VIDEO_MOV, INLINE_VIDEO_MP4
} InlineVideoBackend;

typedef struct InlineVideo {
    Str path, error;
    InlineVideoBackend backend;
    int width, height;
    double duration;
    bool has_audio;
    int64_t stamp;

    MovInfo mov;
    int mov_frame;
    Mp4Player *player;
    bool poster_pending;
    double start_sec;
    GfxAudioStream audio;
    bool audio_open, audio_unavailable;
    int audio_rate, audio_channels;
    ARRAY(int16_t) audio_scratch;
    double tail_started_at, tail_clock;

    bool playing, ended;
    double position, wall_started_at, wall_base;
    bool scrubbing;
    double scrub_to;

    uint8_t *rgba;
    int frame_w, frame_h;
    unsigned int frame_serial;
} InlineVideo;

struct EditorState;

#ifdef __cplusplus
extern "C" {
#endif

InlineVideo *editor_inline_video_find(const struct EditorState *editor, StrView path);
InlineVideo *editor_inline_video_for(struct EditorState *editor, StrView path);
void editor_inline_video_toggle(InlineVideo *video, double now);
void editor_inline_video_seek(InlineVideo *video, double seconds, double now);
void editor_inline_video_tick(struct EditorState *editor, double now);
void editor_inline_video_remove(struct EditorState *editor, StrView path);
void editor_inline_video_free_all(struct EditorState *editor);

#ifdef __cplusplus
}
#endif
#endif
