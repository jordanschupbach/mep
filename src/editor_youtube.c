#include "editor_youtube_state.h"

#include "gfx/platform.h"

#include <math.h>

enum {
    SEARCH_RESULT_LIMIT = 20,
    MAX_VIDEO_HEIGHT = 480,
    PLAY_HISTORY_LIMIT = 50,
};

static void notify_event(const YoutubeSession *session, YoutubeEvent event) {
    if (session->on_event) session->on_event(session->editor, session, event);
}

static void teardown(YoutubeSession *session) {
    ++session->generation;
    youtube_playback_stop(&session->playback);
    editor_youtube_cancel_job(&session->resolve_job);
    session->resolving = false;
}

void editor_youtube_close(YoutubeSession *session) {
    teardown(session);
    ++session->thumb_generation;
    ++session->next_generation;
    editor_youtube_cancel_job(&session->search_job);
    editor_youtube_cancel_job(&session->thumb_job);
    editor_youtube_cancel_job(&session->next_job);
    editor_youtube_cancel_job(&session->up_next_thumb_job);
}

void editor_youtube_stop(YoutubeSession *session) {
    teardown(session);
    session->resolve_client = 0;
    str_clear(&session->resolve_err);
    session->playback.playing = false;
    session->playback.paused = false;
    session->playback.ended = false;
    session->info_valid = false;
    str_clear(&session->now_url);
    str_clear(&session->now_title);
    session->now_result = -1;
    session->playback.position_sec = 0.0;
    youtube_playback_clear_frame(&session->playback);
    session->playback.frame_w = session->playback.frame_h = 0;
    str_clear(&session->status);
}

static void fetch_next_thumb(YoutubeSession *session);

static void receive_thumb(void *context, int buffer_id, int generation, int code, StrView bytes) {
    YoutubeSession *session = editor_youtube_find(context, buffer_id);
    if (!session || session->thumb_generation != generation) return;
    session->thumb_job = 0;
    editor_youtube_set_thumb(session, session->thumb_index, code, bytes);
    session->thumb_index = -1;
    fetch_next_thumb(session);
    notify_event(session, YOUTUBE_EVENT_ACTIVITY);
}

static void fetch_next_thumb(YoutubeSession *session) {
    if (session->thumb_job > 0) return;
    for (size_t index = 0; index < session->results.len; ++index) {
        if (editor_youtube_thumb(session, (int)index)) continue;
        session->thumb_index = (int)index;
        session->thumb_job = editor_youtube_thumbnail_job(str_view(&session->results.items[index].id),
                                                          receive_thumb, session->editor, session->buffer_id,
                                                          session->thumb_generation);
        if (!session->thumb_job) {
            for (size_t i = index; i < session->results.len; ++i)
                if (!editor_youtube_thumb(session, (int)i)) editor_youtube_set_thumb(session, (int)i, -1, (StrView){0});
        }
        return;
    }
}

static void receive_search(void *context, int buffer_id, int generation, int code, StrView body) {
    YoutubeSession *session = editor_youtube_find(context, buffer_id);
    if (!session || session->thumb_generation != generation) return;
    session->searching = false;
    session->search_job = 0;
    yt_parse_search_response(body, &session->results);
    yt_results_limit(&session->results, SEARCH_RESULT_LIMIT);
    str_clear(&session->status);
    if (session->results.len) {
        str_appendf(&session->status, "%zu results for \"%s\"", session->results.len, str_cstr(&session->query));
        fetch_next_thumb(session);
    } else if (code == 0) {
        str_appendf(&session->status, "No results for \"%s\"", str_cstr(&session->query));
    } else {
        str_appendf(&session->status, "Search failed (curl exit %d)", code);
    }
    notify_event(session, YOUTUBE_EVENT_ACTIVITY);
}

void editor_youtube_search(YoutubeSession *session, StrView query) {
    if (!query.len) return;
    editor_youtube_cancel_job(&session->search_job);
    editor_youtube_cancel_job(&session->thumb_job);
    session->thumb_index = -1;
    editor_youtube_clear_thumbs(session);
    ++session->thumb_generation;
    str_set(&session->query, query);
    yt_results_free(&session->results);
    session->selected = 0;
    session->scroll = 0.0f;
    session->searching = true;
    session->now_result = -1;
    str_clear(&session->status);
    str_appendf(&session->status, "Searching \"%s\"...", str_cstr(&session->query));
    session->search_job = editor_youtube_search_job(str_view(&session->query), receive_search, session->editor,
                                                    session->buffer_id, session->thumb_generation);
    if (!session->search_job) {
        session->searching = false;
        str_set(&session->status, SV_LIT("could not run curl"));
    }
}

static void receive_up_next_thumb(void *context, int buffer_id, int generation, int code, StrView bytes) {
    YoutubeSession *session = editor_youtube_find(context, buffer_id);
    if (!session || session->next_generation != generation) return;
    session->up_next_thumb_job = 0;
    if (session->up_next.len) editor_youtube_decode_thumb(&session->up_next_thumb, code, bytes);
}

static void receive_up_next(void *context, int buffer_id, int generation, int code, StrView body) {
    YoutubeSession *session = editor_youtube_find(context, buffer_id);
    if (!session || session->next_generation != generation) return;
    session->next_job = 0;
    if (code != 0) return;
    YtUpNext next = {0};
    yt_parse_next_response(body, &next);
    yt_results_prefer_unplayed(&next.videos, &session->played_ids);
    session->up_next = next.videos;
    next.videos = (YtResults){0};
    yt_up_next_free(&next);
    if (session->up_next.len)
        session->up_next_thumb_job = editor_youtube_thumbnail_job(str_view(&session->up_next.items[0].id),
                                                                  receive_up_next_thumb, session->editor,
                                                                  session->buffer_id, session->next_generation);
    notify_event(session, YOUTUBE_EVENT_ACTIVITY);
}

static void fetch_up_next(YoutubeSession *session, StrView id) {
    ++session->next_generation;
    editor_youtube_cancel_job(&session->next_job);
    editor_youtube_cancel_job(&session->up_next_thumb_job);
    yt_results_free(&session->up_next);
    editor_youtube_clear_thumb(&session->up_next_thumb);
    if (id.len)
        session->next_job = editor_youtube_next_job(id, receive_up_next, session->editor,
                                                    session->buffer_id, session->next_generation);
}

static void start_decoders(YoutubeSession *session, double start) {
    ++session->generation;
    const YtStreamInfo *info = &session->info;
    Mp4PlayerSource video = {str_cstr(&info->video_url), str_cstr(&info->video_user_agent)};
    Mp4PlayerSource audio = {str_cstr(&info->audio_url), str_cstr(&info->audio_user_agent)};
    youtube_playback_start(&session->playback, info->has_video ? &video : NULL, info->has_audio ? &audio : NULL,
                           info->width, info->height, start, gfx_get_time());
}

static void start_resolve(YoutubeSession *session, StrView id);

static void receive_stream(void *context, int buffer_id, int generation, int code, StrView body) {
    YoutubeSession *session = editor_youtube_find(context, buffer_id);
    if (!session || session->generation != generation) return;
    session->resolving = false;
    session->resolve_job = 0;
    size_t count = 0;
    const YtClient *clients = yt_player_clients(&count);
    const YtClient *client = &clients[session->resolve_client];
    YtStreamInfo info;
    yt_stream_info_init(&info);
    Str error = STR_INIT;
    if (code == 0 && yt_parse_player_response(body, client, MAX_VIDEO_HEIGHT, &info, &error)) {
        yt_stream_info_free(&session->info);
        session->info = info;
        session->info_valid = true;
        if (info.title.len) str_set(&session->now_title, str_view(&info.title));
        str_clear(&session->status);
        start_decoders(session, 0.0);
    } else {
        yt_stream_info_free(&info);
        if (code != 0) str_appendf(&error, "YouTube could not be reached (curl exit %d)", code);
        // Prefer the first refusal from a client that supports adaptive streams.
        bool adaptive_tried = false;
        for (size_t i = 0; i < session->resolve_client; ++i) adaptive_tried |= !clients[i].muxed_only;
        if (!session->resolve_err.len || (!client->muxed_only && !adaptive_tried))
            str_set(&session->resolve_err, str_view(&error));
        if (session->resolve_client + 1 < count) {
            Str id = STR_INIT;
            yt_video_id(str_view(&session->now_url), &id);
            ++session->resolve_client;
            start_resolve(session, str_view(&id));
            str_free(&id);
            str_free(&error);
            return;
        }
        str_set(&session->status, str_view(session->resolve_err.len ? &session->resolve_err : &error));
        session->playback.playing = false;
        notify_event(session, YOUTUBE_EVENT_ERROR);
    }
    str_free(&error);
    notify_event(session, YOUTUBE_EVENT_ACTIVITY);
}

static void start_resolve(YoutubeSession *session, StrView id) {
    if (!id.len) {
        session->resolving = false;
        session->playback.playing = false;
        str_set(&session->status, SV_LIT("Not a YouTube video: "));
        str_append(&session->status, str_view(&session->now_url));
        return;
    }
    size_t count = 0;
    const YtClient *clients = yt_player_clients(&count);
    if (session->resolve_client >= count) session->resolve_client = 0;
    session->resolving = true;
    str_set(&session->status, SV_LIT("Resolving stream..."));
    session->resolve_job = editor_youtube_resolve_job(id, &clients[session->resolve_client], receive_stream,
                                                      session->editor, session->buffer_id, session->generation);
    if (!session->resolve_job) {
        session->resolving = false;
        session->playback.playing = false;
        str_set(&session->status, SV_LIT("could not run curl"));
    }
}

void editor_youtube_play_url(YoutubeSession *session, StrView url, int index) {
    // A restart can borrow the current URL. Copy it before clearing old state.
    Str path = STR_INIT;
    str_set(&path, url);
    editor_youtube_stop(session);
    str_free(&session->now_url);
    session->now_url = path;
    session->now_result = index;
    str_clear(&session->now_channel);
    editor_youtube_clear_thumb(&session->now_thumb);
    if (index >= 0 && (size_t)index < session->results.len) {
        str_set(&session->now_title, str_view(&session->results.items[index].title));
        session->selected = index;
    } else {
        str_set(&session->now_title, str_view(&session->now_url));
    }
    Str id = STR_INIT;
    yt_video_id(str_view(&session->now_url), &id);
    if (id.len) yt_remember_played(&session->played_ids, str_view(&id), PLAY_HISTORY_LIMIT);
    session->playback.playing = true;
    start_resolve(session, str_view(&id));
    fetch_up_next(session, str_view(&id));
    str_free(&id);
}

static bool autoplay_next(YoutubeSession *session) {
    if (!session->up_next.len) return false;
    const YtSearchResult *pick = &session->up_next.items[0];
    Str title = STR_INIT, channel = STR_INIT;
    str_set(&title, str_view(&pick->title));
    str_set(&channel, str_view(&pick->channel));
    YoutubeThumb thumb = session->up_next_thumb;
    session->up_next_thumb = (YoutubeThumb){0};
    editor_youtube_play_url(session, str_view(&pick->url), -1);
    str_free(&session->now_title);
    str_free(&session->now_channel);
    session->now_title = title;
    session->now_channel = channel;
    if (thumb.failed) editor_youtube_clear_thumb(&thumb);
    session->now_thumb = thumb;
    return true;
}

static bool result_exists(const YoutubeSession *session, int index) {
    return index >= 0 && (size_t)index < session->results.len;
}

void editor_youtube_play_result(YoutubeSession *session, int index) {
    if (result_exists(session, index))
        editor_youtube_play_url(session, str_view(&session->results.items[index].url), index);
}

void editor_youtube_next(YoutubeSession *session) {
    if (session->now_result < 0 && autoplay_next(session)) {
        notify_event(session, YOUTUBE_EVENT_TRACK);
        return;
    }
    int index = session->now_result >= 0 ? session->now_result + 1 : session->selected;
    if (!result_exists(session, index)) return;
    editor_youtube_play_result(session, index);
    notify_event(session, YOUTUBE_EVENT_TRACK);
}

void editor_youtube_prev(YoutubeSession *session) {
    int index = session->now_result >= 0 ? session->now_result - 1 : session->selected;
    if (!result_exists(session, index)) return;
    editor_youtube_play_result(session, index);
    notify_event(session, YOUTUBE_EVENT_TRACK);
}

void editor_youtube_poll(YoutubeSession *session) {
    if (!session || !session->playback.playing || session->resolving || !session->info_valid) return;
    Str error = STR_INIT;
    YoutubePlaybackResult result = youtube_playback_poll(&session->playback, session->info.has_video,
                                                         session->info.has_audio, gfx_get_time(), &error);
    if (result == YOUTUBE_PLAYBACK_FAILED) {
        teardown(session);
        session->playback.playing = false;
        str_set(&session->status, str_view(&error));
        notify_event(session, YOUTUBE_EVENT_ERROR);
    } else if (result == YOUTUBE_PLAYBACK_ENDED) {
        int next = session->now_result >= 0 ? session->now_result + 1 : session->selected;
        if (autoplay_next(session)) {
            notify_event(session, YOUTUBE_EVENT_TRACK_TOAST);
        } else if (result_exists(session, next)) {
            editor_youtube_play_result(session, next);
            notify_event(session, YOUTUBE_EVENT_TRACK_TOAST);
        } else {
            teardown(session);
            session->playback.playing = false;
            str_set(&session->status, SV_LIT("Finished"));
        }
    }
    str_free(&error);
}

void editor_youtube_toggle_pause(YoutubeSession *session) {
    if (!session->playback.playing) {
        if (session->info_valid && session->now_url.len)
            editor_youtube_play_url(session, str_view(&session->now_url), session->now_result);
        else
            editor_youtube_play_result(session, session->selected);
        return;
    }
    youtube_playback_toggle_pause(&session->playback, gfx_get_time());
}

void editor_youtube_seek(YoutubeSession *session, double time) {
    if (!session->playback.playing || !session->info_valid) return;
    double duration = editor_youtube_duration(session);
    if (duration > 0.0) time = fmin(time, fmax(0.0, duration - 0.5));
    youtube_playback_clear_frame(&session->playback);
    start_decoders(session, fmax(0.0, time));
}
