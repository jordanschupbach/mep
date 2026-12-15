#include "editor_inline_video.h"

#include "base/fs.h"
#include "base/mem.h"
#include "editor_state.h"
#include "gfx/audio.h"
#include "jpeg_codec.h"
#include "mepml_doc.h"

#include <math.h>

typedef struct InlineVideoFile {
    Mp4Source base;
    FILE *file;
    uint64_t position;
} InlineVideoFile;

static bool file_read(Mp4Source *source, uint8_t *dst, size_t size) {
    InlineVideoFile *file = (InlineVideoFile *)source;
    if (fread(dst, 1, size, file->file) != size) return false;
    file->position += size;
    return true;
}

static bool file_seek(Mp4Source *source, uint64_t offset) {
    InlineVideoFile *file = (InlineVideoFile *)source;
    if (!fs_seek(file->file, offset)) return false;
    file->position = offset;
    return true;
}

static uint64_t file_offset(const Mp4Source *source) {
    const InlineVideoFile *file = (const InlineVideoFile *)source;
    return file->position;
}

static void file_destroy(Mp4Source *source) {
    InlineVideoFile *file = (InlineVideoFile *)source;
    fclose(file->file);
    free(file);
}

static Mp4Source *file_source(void *context, const Mp4PlayerSource *source, const AtomicInt *cancel) {
    (void)context;
    (void)cancel;
    static const Mp4SourceOps ops = {
        .read = file_read, .seek_to = file_seek, .offset = file_offset, .destroy = file_destroy,
    };
    FILE *input = fopen(source->url, "rb");
    if (!input) return NULL;
    InlineVideoFile *file = xcalloc(1, sizeof *file);
    file->base.ops = &ops;
    file->file = input;
    return &file->base;
}

static unsigned int next_frame_serial;

static bool video_stamp(const char *path, int64_t *stamp) {
    return fs_mtime_ns(path, stamp);
}

static void open_video(InlineVideo *video) {
    video->backend = INLINE_VIDEO_NONE;
    str_clear(&video->error);
    video->width = video->height = 0;
    video->duration = 0.0;
    video->has_audio = false;
    mov_info_free(&video->mov);
    video->mov_frame = -1;
    const char *path = str_cstr(&video->path);
    StrView view = str_view(&video->path);
    if (!video_stamp(path, &video->stamp)) {
        str_set(&video->error, SV_LIT("file not found"));
        return;
    }

    Str error = STR_INIT;
    if (mov_is_path(view) && mov_open_file(path, &video->mov, &error)) {
        video->backend = INLINE_VIDEO_MOV;
        video->width = video->mov.width;
        video->height = video->mov.height;
        video->duration = video->mov.fps > 0.0 ? (double)video->mov.nframes / video->mov.fps : 0.0;
    } else {
        Mp4PlayerSource spec = {.url = path};
        Mp4Source *source = file_source(NULL, &spec, NULL);
        Mp4Reader *reader = mp4_reader_new();
        if (!source || !mp4_reader_open(reader, source, &error)) {
            StrView ext = path_extension(view);
            if (mepml_is_video_path(view) && !mov_is_path(view) && view.len > 4 &&
                !sv_eq_cstr(ext, "mp4") && !sv_eq_cstr(ext, "m4v")) {
                str_set(&video->error, SV_LIT("mep plays MP4 (H.264, AAC) and Motion-JPEG .mov files; convert this one with ffmpeg"));
            } else {
                str_set(&video->error, error.len ? str_view(&error) : SV_LIT("cannot read the file"));
            }
        } else {
            const Mp4Movie *movie = mp4_reader_movie(reader);
            int track = mp4_movie_video_track(movie);
            if (track < 0) {
                str_set(&video->error, SV_LIT("no H.264 video track"));
            } else {
                video->backend = INLINE_VIDEO_MP4;
                video->width = movie->tracks[track].width;
                video->height = movie->tracks[track].height;
                video->duration = movie->duration_sec;
                video->has_audio = mp4_movie_audio_track(movie) >= 0;
            }
        }
        mp4_reader_free(reader);
        if (source) mp4_source_free(source);
    }
    str_free(&error);
}

static void stop_player(InlineVideo *video) {
    if (video->player) {
        mp4_player_free(video->player);
        video->player = NULL;
    }
    if (video->audio_open) {
        gfx_close_audio_stream(video->audio);
        video->audio = (GfxAudioStream){0};
        video->audio_open = false;
    }
    array_clear(&video->audio_scratch);
    video->poster_pending = false;
    video->tail_started_at = 0.0;
    video->tail_clock = 0.0;
}

static void start_player(InlineVideo *video, double at) {
    stop_player(video);
    video->player = mp4_player_new();
    Mp4PlayerSource source = {.url = str_cstr(&video->path)};
    mp4_player_start(video->player, &source, video->has_audio ? &source : NULL, at, file_source, NULL);
    video->start_sec = at;
}

static void set_frame(InlineVideo *video, uint8_t *rgba, int width, int height) {
    free(video->rgba);
    video->rgba = rgba;
    video->frame_w = width;
    video->frame_h = height;
    video->frame_serial = ++next_frame_serial;
}

static void show_mov_frame(InlineVideo *video, double position) {
    if (!video->mov.nframes) return;
    int last = (int)video->mov.nframes - 1;
    double frame = position * video->mov.fps;
    int index = frame <= 0.0 ? 0 : frame >= last ? last : (int)frame;
    if (index == video->mov_frame) return;
    Str bytes = STR_INIT, error = STR_INIT;
    if (mov_read_frame_jpeg(str_cstr(&video->path), &video->mov, index, &bytes) && bytes.len) {
        int width = 0, height = 0;
        uint8_t *rgba = jpeg_decode((const unsigned char *)bytes.ptr, bytes.len, &width, &height, &error);
        if (rgba) {
            set_frame(video, rgba, width, height);
            video->mov_frame = index;
        }
    }
    str_free(&error);
    str_free(&bytes);
}

static void fetch_poster(InlineVideo *video) {
    if (video->backend == INLINE_VIDEO_MOV) show_mov_frame(video, video->position);
    else if (video->backend == INLINE_VIDEO_MP4) {
        start_player(video, video->position);
        video->poster_pending = true;
    }
}

InlineVideo *editor_inline_video_find(const EditorState *editor, StrView path) {
    InlineVideo **slot = strmap_get(&editor->inline_videos_, path);
    return slot ? *slot : NULL;
}

InlineVideo *editor_inline_video_for(EditorState *editor, StrView path) {
    StrMap *map = &editor->inline_videos_;
    if (!map->core.value_size) strmap_init(map, sizeof(InlineVideo *));
    bool added;
    InlineVideo **slot = strmap_put(map, path, &added);
    InlineVideo *video = added ? NULL : *slot;
    if (added) {
        video = xcalloc(1, sizeof *video);
        *slot = video;
        str_set(&video->path, path);
        open_video(video);
        fetch_poster(video);
    } else {
        int64_t now;
        if (!video->playing && !video->poster_pending && video_stamp(str_cstr(&video->path), &now) && now != video->stamp) {
            stop_player(video);
            set_frame(video, NULL, 0, 0);
            video->position = 0.0;
            video->ended = false;
            open_video(video);
            fetch_poster(video);
        }
    }
    return video;
}

static void open_audio(InlineVideo *video, double now) {
    if (!video->has_audio || video->audio_open || video->audio_unavailable) return;
    int rate = mp4_player_audio_rate(video->player);
    if (rate <= 0) return;
    video->audio_rate = rate;
    video->audio_channels = mp4_player_audio_channels(video->player);
    if (!gfx_is_audio_device_ready()) gfx_init_audio_device();
    if (gfx_is_audio_device_ready()) {
        video->audio = gfx_open_audio_stream(video->audio_channels, video->audio_rate);
        video->audio_open = video->audio.backend_handle != NULL;
    }
    if (video->audio_open) {
        gfx_set_audio_stream_volume(video->audio, 1.0f);
        gfx_set_audio_stream_paused(video->audio, false);
    } else {
        video->audio_unavailable = true;
        video->wall_base = video->start_sec;
        video->wall_started_at = now;
    }
}

static void drain_audio(InlineVideo *video) {
    size_t frames;
    if (video->audio_open) {
        size_t queued = gfx_audio_stream_queued_frames(video->audio);
        if (queued >= (size_t)video->audio_rate) return;
        frames = (size_t)video->audio_rate - queued;
    } else {
        if (!video->has_audio || !video->audio_unavailable) return;
        frames = mp4_player_queued_audio_frames(video->player);
    }
    int channels = mp4_player_audio_channels(video->player);
    if (!frames || channels <= 0) return;
    array_reserve(&video->audio_scratch, frames * (size_t)channels);
    size_t count = mp4_player_take_audio(video->player, video->audio_scratch.items, frames) * (size_t)channels;
    if (count && video->audio_open) gfx_push_audio_stream(video->audio, video->audio_scratch.items, count);
}

static double playback_clock(InlineVideo *video, double now) {
    if (!video->audio_open) {
        if (video->has_audio && !video->audio_unavailable) return video->start_sec;
        return video->wall_base + (now - video->wall_started_at);
    }
    double clock = video->start_sec + gfx_audio_stream_played_seconds(video->audio);
    bool audio_over = mp4_player_audio_done(video->player) && gfx_audio_stream_queued_frames(video->audio) == 0;
    if (!audio_over) video->tail_started_at = 0.0;
    else if (video->tail_started_at <= 0.0) {
        video->tail_started_at = now;
        video->tail_clock = fmax(clock, video->position);
    }
    if (video->tail_started_at > 0.0) clock = fmax(clock, video->tail_clock + (now - video->tail_started_at));
    return clock;
}

static void poll_video(InlineVideo *video, double now) {
    if (video->error.len) return;
    if (video->backend == INLINE_VIDEO_MOV) {
        if (!video->playing) return;
        double position = video->wall_base + (now - video->wall_started_at);
        if (position >= video->duration) {
            position = video->duration;
            video->playing = false;
            video->ended = true;
        }
        video->position = position;
        show_mov_frame(video, position);
        return;
    }
    if (!video->player) return;
    Mp4Player *player = video->player;
    if (mp4_player_failed(player, &video->error)) {
        video->playing = false;
        stop_player(video);
        return;
    }
    int width = 0, height = 0;
    uint8_t *frame = NULL;
    double pts = 0.0;
    if (video->poster_pending) {
        if (mp4_player_pop_frame(player, &frame, &width, &height, &pts)) {
            set_frame(video, frame, width, height);
            stop_player(video);
        } else if (mp4_player_video_done(player)) {
            stop_player(video);
        }
        return;
    }
    if (!video->playing) return;
    open_audio(video, now);
    drain_audio(video);
    double clock = playback_clock(video, now);
    video->position = fmax(video->position, clock);

    uint8_t *newest = NULL;
    while (mp4_player_peek_frame(player, &pts) && pts <= clock + 0.002 &&
           mp4_player_pop_frame(player, &frame, &width, &height, &pts)) {
        free(newest);
        newest = frame;
    }
    if (newest) set_frame(video, newest, width, height);
    if (mp4_player_video_done(player) && mp4_player_audio_done(player) &&
        (!video->audio_open || gfx_audio_stream_queued_frames(video->audio) == 0)) {
        video->playing = false;
        video->ended = true;
        video->position = video->duration;
        stop_player(video);
    }
}

void editor_inline_video_toggle(InlineVideo *video, double now) {
    if (video->error.len || video->backend == INLINE_VIDEO_NONE) return;
    if (video->playing) {
        poll_video(video, now);
        video->playing = false;
        if (video->backend == INLINE_VIDEO_MP4) stop_player(video);
        return;
    }
    if (video->ended || video->position >= video->duration - 1e-3) video->position = 0.0;
    video->ended = false;
    if (video->backend == INLINE_VIDEO_MP4) start_player(video, video->position);
    video->wall_base = video->position;
    video->wall_started_at = now;
    video->playing = true;
}

void editor_inline_video_seek(InlineVideo *video, double seconds, double now) {
    if (video->error.len || video->backend == INLINE_VIDEO_NONE) return;
    seconds = fmin(fmax(0.0, seconds), fmax(0.0, video->duration));
    video->position = video->wall_base = seconds;
    video->ended = false;
    video->wall_started_at = now;
    if (video->backend == INLINE_VIDEO_MOV) show_mov_frame(video, seconds);
    else if (video->playing) start_player(video, seconds);
    else fetch_poster(video);
}

void editor_inline_video_tick(EditorState *editor, double now) {
    StrMap *map = &editor->inline_videos_;
    for (size_t i = 0; i < strmap_len(map); ++i) {
        InlineVideo **slot = strmap_value_at(map, i);
        InlineVideo *video = *slot;
        if (video->playing || video->poster_pending) poll_video(video, now);
    }
}

static void free_video(InlineVideo *video) {
    stop_player(video);
    array_free(&video->audio_scratch);
    free(video->rgba);
    mov_info_free(&video->mov);
    str_free(&video->path);
    str_free(&video->error);
    free(video);
}

void editor_inline_video_remove(EditorState *editor, StrView path) {
    InlineVideo *video = NULL;
    if (strmap_remove(&editor->inline_videos_, path, &video)) free_video(video);
}

void editor_inline_video_free_all(EditorState *editor) {
    StrMap *map = &editor->inline_videos_;
    for (size_t i = 0; i < strmap_len(map); ++i) {
        InlineVideo **slot = strmap_value_at(map, i);
        free_video(*slot);
    }
    strmap_free(map);
}
