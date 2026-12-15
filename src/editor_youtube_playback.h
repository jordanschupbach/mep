#ifndef MEP_EDITOR_YOUTUBE_PLAYBACK_H
#define MEP_EDITOR_YOUTUBE_PLAYBACK_H

#include "base/array.h"
#include "gfx/types.h"
#include "mp4_player.h"

typedef struct YoutubePlayback {
    Mp4Player *player;
    uint8_t *frame_rgba;
    int frame_w, frame_h;
    int frame_serial;
    long frames_shown;
    ARRAY(int16_t) audio_scratch;
    GfxAudioStream audio;
    bool audio_open, audio_unavailable;
    int audio_rate, audio_channels;
    double start_sec, wall_started_at, wall_elapsed, tail_started_at, tail_clock;
    bool playing, paused, buffering, ended;
    float volume;
    bool muted;
    double position_sec;
} YoutubePlayback;

typedef enum YoutubePlaybackResult {
    YOUTUBE_PLAYBACK_RUNNING,
    YOUTUBE_PLAYBACK_FAILED,
    YOUTUBE_PLAYBACK_ENDED
} YoutubePlaybackResult;

#ifdef __cplusplus
extern "C" {
#endif

void youtube_playback_stop(YoutubePlayback *playback);
void youtube_playback_free(YoutubePlayback *playback);
void youtube_playback_clear_frame(YoutubePlayback *playback);
void youtube_playback_start(YoutubePlayback *playback, const Mp4PlayerSource *video, const Mp4PlayerSource *audio,
                            int width, int height, double start, double now);
YoutubePlaybackResult youtube_playback_poll(YoutubePlayback *playback, bool has_video, bool has_audio,
                                            double now, Str *error);
void youtube_playback_toggle_pause(YoutubePlayback *playback, double now);
void youtube_playback_set_volume(YoutubePlayback *playback, float volume);
void youtube_playback_toggle_mute(YoutubePlayback *playback);

#ifdef __cplusplus
}

#endif
#endif
