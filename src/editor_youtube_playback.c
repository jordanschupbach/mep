#include "editor_youtube_playback.h"

#include "gfx/audio.h"

#include <math.h>

static void close_audio(YoutubePlayback *playback) {
    if (!playback->audio_open) return;
    gfx_close_audio_stream(playback->audio);
    playback->audio = (GfxAudioStream){0};
    playback->audio_open = false;
}

void youtube_playback_stop(YoutubePlayback *playback) {
    if (playback->player) {
        mp4_player_free(playback->player);
        playback->player = NULL;
    }
    close_audio(playback);
    array_clear(&playback->audio_scratch);
    playback->frames_shown = 0;
    playback->buffering = false;
}

void youtube_playback_free(YoutubePlayback *playback) {
    youtube_playback_stop(playback);
    array_free(&playback->audio_scratch);
    free(playback->frame_rgba);
    playback->frame_rgba = NULL;
}

void youtube_playback_clear_frame(YoutubePlayback *playback) {
    free(playback->frame_rgba);
    playback->frame_rgba = NULL;
    playback->frame_serial++;
}

void youtube_playback_start(YoutubePlayback *playback, const Mp4PlayerSource *video, const Mp4PlayerSource *audio,
                            int width, int height, double start, double now) {
    close_audio(playback);
    array_clear(&playback->audio_scratch);
    playback->frames_shown = 0;
    playback->start_sec = fmax(0.0, start);
    playback->position_sec = playback->start_sec;
    playback->wall_started_at = now;
    playback->wall_elapsed = 0.0;
    playback->tail_started_at = 0.0;
    playback->tail_clock = 0.0;
    playback->ended = false;
    playback->buffering = true;
    if (video && !playback->frame_rgba) {
        playback->frame_w = width;
        playback->frame_h = height;
    }
    if (!playback->player) playback->player = mp4_player_new();
    mp4_player_start(playback->player, video, audio, playback->start_sec, NULL, NULL);
}

static void apply_volume(YoutubePlayback *playback) {
    if (playback->audio_open)
        gfx_set_audio_stream_volume(playback->audio, playback->muted ? 0.0f : playback->volume);
}

static void open_audio(YoutubePlayback *playback, double now) {
    if (playback->audio_open || playback->audio_unavailable) return;
    int rate = mp4_player_audio_rate(playback->player);
    if (rate <= 0) return;
    playback->audio_rate = rate;
    playback->audio_channels = mp4_player_audio_channels(playback->player);
    if (!gfx_is_audio_device_ready()) gfx_init_audio_device();
    if (gfx_is_audio_device_ready()) {
        playback->audio = gfx_open_audio_stream(playback->audio_channels, playback->audio_rate);
        playback->audio_open = playback->audio.backend_handle != NULL;
    }
    if (playback->audio_open) {
        apply_volume(playback);
        gfx_set_audio_stream_paused(playback->audio, playback->paused);
    } else {
        playback->audio_unavailable = true;
        playback->wall_started_at = now;
        playback->wall_elapsed = 0.0;
    }
}

static void drain_audio(YoutubePlayback *playback) {
    size_t frames;
    if (playback->audio_open) {
        size_t queued = gfx_audio_stream_queued_frames(playback->audio);
        if (queued >= (size_t)playback->audio_rate) return;
        frames = (size_t)playback->audio_rate - queued;
    } else {
        if (!playback->audio_unavailable || playback->paused) return;
        frames = mp4_player_queued_audio_frames(playback->player);
    }
    int channels = mp4_player_audio_channels(playback->player);
    if (!frames || channels <= 0) return;
    array_reserve(&playback->audio_scratch, frames * (size_t)channels);
    size_t taken = mp4_player_take_audio(playback->player, playback->audio_scratch.items, frames);
    if (taken && playback->audio_open)
        gfx_push_audio_stream(playback->audio, playback->audio_scratch.items, taken * (size_t)channels);
}

static double playback_clock(YoutubePlayback *playback, bool has_audio, double now) {
    if (!playback->audio_open) {
        if (has_audio && !playback->audio_unavailable) return playback->start_sec;
        double elapsed = playback->wall_elapsed;
        if (!playback->paused) elapsed += now - playback->wall_started_at;
        return playback->start_sec + elapsed;
    }

    double clock = playback->start_sec + gfx_audio_stream_played_seconds(playback->audio);
    bool audio_over = mp4_player_audio_done(playback->player) && gfx_audio_stream_queued_frames(playback->audio) == 0;
    if (!audio_over || playback->paused) playback->tail_started_at = 0.0;
    else if (playback->tail_started_at <= 0.0) {
        playback->tail_started_at = now;
        playback->tail_clock = fmax(clock, playback->position_sec);
    }
    if (playback->tail_started_at > 0.0)
        clock = fmax(clock, playback->tail_clock + (now - playback->tail_started_at));
    return clock;
}

static void take_frames(YoutubePlayback *playback, double clock) {
    double pts = 0.0;
    uint8_t *newest = NULL, *frame;
    int width = 0, height = 0;
    while (mp4_player_peek_frame(playback->player, &pts) && pts <= clock + 0.002 &&
           mp4_player_pop_frame(playback->player, &frame, &width, &height, &pts)) {
        free(newest);
        newest = frame;
        playback->frames_shown++;
    }
    if (newest) {
        free(playback->frame_rgba);
        playback->frame_rgba = newest;
        playback->frame_w = width;
        playback->frame_h = height;
        playback->frame_serial++;
    }
}

YoutubePlaybackResult youtube_playback_poll(YoutubePlayback *playback, bool has_video, bool has_audio,
                                            double now, Str *error) {
    Mp4Player *player = playback->player;
    if (!player) return YOUTUBE_PLAYBACK_RUNNING;
    if (mp4_player_failed(player, error)) return YOUTUBE_PLAYBACK_FAILED;
    if (has_audio) open_audio(playback, now);
    drain_audio(playback);
    double clock = playback_clock(playback, has_audio, now);
    if (!playback->paused) {
        playback->position_sec = fmax(playback->position_sec, clock);
        if (has_video) take_frames(playback, clock);
    }

    bool video_done = mp4_player_video_done(player);
    bool audio_done = mp4_player_audio_done(player);
    size_t queued_audio = playback->audio_open ? gfx_audio_stream_queued_frames(playback->audio) : 0;
    if (playback->audio_open) {
        playback->buffering = !playback->paused && !audio_done && queued_audio == 0;
    } else if (has_audio && !playback->audio_unavailable) {
        playback->buffering = !playback->paused;
    } else {
        playback->buffering = !playback->paused && !video_done &&
                              mp4_player_queued_frames(player) == 0 && !playback->frame_rgba;
    }
    if (video_done && audio_done && queued_audio == 0 && !playback->ended) {
        playback->ended = true;
        playback->buffering = false;
        return YOUTUBE_PLAYBACK_ENDED;
    }
    return YOUTUBE_PLAYBACK_RUNNING;
}

void youtube_playback_toggle_pause(YoutubePlayback *playback, double now) {
    playback->paused = !playback->paused;
    if (playback->paused) playback->wall_elapsed += now - playback->wall_started_at;
    else playback->wall_started_at = now;
    if (playback->audio_open) gfx_set_audio_stream_paused(playback->audio, playback->paused);
}

void youtube_playback_set_volume(YoutubePlayback *playback, float volume) {
    playback->volume = volume < 0.0f ? 0.0f : volume > 1.0f ? 1.0f : volume;
    playback->muted = false;
    apply_volume(playback);
}

void youtube_playback_toggle_mute(YoutubePlayback *playback) {
    playback->muted = !playback->muted;
    apply_volume(playback);
}
