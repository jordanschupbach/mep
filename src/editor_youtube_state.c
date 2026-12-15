#include "editor_youtube_state.h"

#include "base/array.h"
#include "base/mem.h"
#include "editor_state.h"
#include "job.h"
#include "jpeg_codec.h"
#include "gfx/input.h"

struct YoutubeSession *editor_youtube_find(const EditorState *editor, int buffer_id) {
    struct YoutubeSession **slot = intmap_get(&editor->youtube_sessions_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

struct YoutubeSession *editor_youtube_at(const EditorState *editor, size_t index) {
    struct YoutubeSession **slot = intmap_value_at(&editor->youtube_sessions_, index);
    return slot ? *slot : NULL;
}

size_t editor_youtube_count(const EditorState *editor) {
    return intmap_len(&editor->youtube_sessions_);
}

YoutubeSession *editor_youtube_create(EditorState *editor, int buffer_id) {
    IntMap *map = &editor->youtube_sessions_;
    if (!map->core.value_size) intmap_init(map, sizeof(YoutubeSession *));
    bool added;
    YoutubeSession **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    if (!added) return *slot;
    YoutubeSession *session = xcalloc(1, sizeof *session);
    session->editor = editor;
    session->buffer_id = buffer_id;
    session->thumb_index = -1;
    session->now_result = -1;
    session->show_results = true;
    session->playback.volume = 0.8f;
    *slot = session;
    return session;
}

void editor_youtube_session_free(YoutubeSession *session) {
    youtube_playback_free(&session->playback);
    yt_results_free(&session->results);
    yt_results_free(&session->up_next);
    yt_stream_info_free(&session->info);
    strlist_free(&session->played_ids);
    editor_youtube_clear_thumbs(session);
    editor_youtube_clear_thumb(&session->up_next_thumb);
    editor_youtube_clear_thumb(&session->now_thumb);
    str_free(&session->query);
    str_free(&session->now_url);
    str_free(&session->now_title);
    str_free(&session->now_channel);
    str_free(&session->resolve_err);
    str_free(&session->status);
    free(session);
}

const YoutubeThumb *editor_youtube_thumb(const YoutubeSession *session, int index) {
    return intmap_get(&session->thumbs, (uint64_t)index);
}

void editor_youtube_clear_thumb(YoutubeThumb *thumb) {
    free(thumb->rgba);
    *thumb = (YoutubeThumb){0};
}

void editor_youtube_clear_thumbs(YoutubeSession *session) {
    for (size_t i = 0; i < intmap_len(&session->thumbs); ++i)
        editor_youtube_clear_thumb(intmap_value_at(&session->thumbs, i));
    intmap_free(&session->thumbs);
}

void editor_youtube_decode_thumb(YoutubeThumb *thumb, int code, StrView bytes) {
    editor_youtube_clear_thumb(thumb);
    if (code == 0 && bytes.len) {
        Str error = STR_INIT;
        thumb->rgba = jpeg_decode((const unsigned char *)bytes.ptr, bytes.len, &thumb->w, &thumb->h, &error);
        str_free(&error);
        if (thumb->rgba && thumb->w > 0 && thumb->h > 0) return;
        editor_youtube_clear_thumb(thumb);
    }
    thumb->failed = true;
}

void editor_youtube_set_thumb(YoutubeSession *session, int index, int code, StrView bytes) {
    if (!session->thumbs.core.value_size) intmap_init(&session->thumbs, sizeof(YoutubeThumb));
    bool added;
    YoutubeThumb *thumb = intmap_put(&session->thumbs, (uint64_t)index, &added);
    if (added) *thumb = (YoutubeThumb){0};
    editor_youtube_decode_thumb(thumb, code, bytes);
}

struct YoutubeSession *editor_youtube_remove(EditorState *editor, int buffer_id) {
    struct YoutubeSession *session = NULL;
    intmap_remove(&editor->youtube_sessions_, (uint64_t)buffer_id, &session);
    return session;
}

void editor_youtube_free_map(EditorState *editor) {
    intmap_free(&editor->youtube_sessions_);
}

typedef struct YoutubeResponse {
    YoutubeResponseFn callback;
    void *context;
    int buffer_id, generation;
    Str body;
} YoutubeResponse;

static void read_response(void *context, StrView line) {
    YoutubeResponse *response = context;
    str_append(&response->body, line);
    str_push(&response->body, '\n');
}

static void read_binary(void *context, StrView bytes) {
    YoutubeResponse *response = context;
    str_append(&response->body, bytes);
}

static void finish_response(void *context, int code) {
    YoutubeResponse *response = context;
    response->callback(response->context, response->buffer_id, response->generation, code, str_view(&response->body));
}

static void free_response(void *context) {
    YoutubeResponse *response = context;
    str_free(&response->body);
    free(response);
}

static int spawn_response(const StrList *args, YoutubeResponseFn callback, void *context, int buffer_id,
                          int generation, bool binary) {
    const char **argv = xcalloc(args->len, sizeof *argv);
    for (size_t i = 0; i < args->len; ++i) argv[i] = str_cstr(&args->items[i]);
    YoutubeResponse *response = xcalloc(1, sizeof *response);
    *response = (YoutubeResponse){
        .callback = callback, .context = context, .buffer_id = buffer_id, .generation = generation,
    };
    JobCallbacks callbacks = {
        .on_stdout = binary ? NULL : read_response,
        .on_stdout_raw = binary ? read_binary : NULL,
        .on_exit = finish_response,
        .ctx = response,
        .ctx_free = free_response,
    };
    int result = job_manager_spawn(argv, args->len, "", &callbacks, false, NULL, 0, false);
    free(argv);
    return result;
}

static int request_job(const char *endpoint, const YtClient *client, StrView body, YoutubeResponseFn callback,
                       void *context, int buffer_id, int generation) {
    StrList args = STRLIST_INIT;
    yt_innertube_argv(endpoint, client, body, &args);
    int result = spawn_response(&args, callback, context, buffer_id, generation, false);
    strlist_free(&args);
    return result;
}

int editor_youtube_search_job(StrView query, YoutubeResponseFn callback, void *context, int buffer_id, int generation) {
    Str body = STR_INIT;
    yt_search_request_body(query, &body);
    int result = request_job(YT_SEARCH_ENDPOINT, yt_search_client(), str_view(&body), callback, context, buffer_id, generation);
    str_free(&body);
    return result;
}

int editor_youtube_resolve_job(StrView id, const YtClient *client, YoutubeResponseFn callback, void *context,
                               int buffer_id, int generation) {
    Str body = STR_INIT;
    yt_player_request_body(client, id, &body);
    int result = request_job(YT_PLAYER_ENDPOINT, client, str_view(&body), callback, context, buffer_id, generation);
    str_free(&body);
    return result;
}

int editor_youtube_next_job(StrView id, YoutubeResponseFn callback, void *context, int buffer_id, int generation) {
    Str body = STR_INIT;
    yt_next_request_body(id, &body);
    int result = request_job(YT_NEXT_ENDPOINT, yt_search_client(), str_view(&body), callback, context, buffer_id, generation);
    str_free(&body);
    return result;
}

int editor_youtube_thumbnail_job(StrView id, YoutubeResponseFn callback, void *context, int buffer_id, int generation) {
    Str url = STR_INIT;
    StrList args = STRLIST_INIT;
    yt_thumbnail_url(id, &url);
    yt_fetch_argv(str_view(&url), &args);
    int result = spawn_response(&args, callback, context, buffer_id, generation, true);
    strlist_free(&args);
    str_free(&url);
    return result;
}

void editor_youtube_cancel_job(int *id) {
    if (*id > 0) job_manager_kill(*id);
    *id = 0;
}

double editor_youtube_duration(const YoutubeSession *session) {
    if (session->info_valid && session->info.duration_sec > 0.0) return session->info.duration_sec;
    if (session->now_result >= 0 && (size_t)session->now_result < session->results.len)
        return session->results.items[session->now_result].duration_sec;
    return 0.0;
}

static bool held(GfxKey key) {
    return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key);
}

static void move_result(YoutubeSession *session, int delta) {
    if (!session->results.len) return;
    int target = session->selected + delta;
    if (target < 0) target = 0;
    if ((size_t)target >= session->results.len) target = (int)session->results.len - 1;
    session->selected = target;
}

static void select_last(YoutubeSession *session) {
    if (session->results.len) session->selected = (int)session->results.len - 1;
}

void editor_youtube_input(YoutubeSession *session, int leader, bool has_leader, YoutubeInputFn action, void *context) {
    if (session->show_help) {
        bool close = gfx_is_key_pressed(GFX_KEY_ESCAPE) || gfx_is_key_pressed(GFX_KEY_ENTER);
        for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed())
            if (cp == '?' || cp == 'q' || cp == ' ') close = true;
        if (close) session->show_help = false;
        return;
    }

    if (gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL)) {
        if (gfx_is_key_pressed(GFX_KEY_SPACE)) action(context, session, YOUTUBE_INPUT_PAUSE, 0);
        if (held(GFX_KEY_H) || held(GFX_KEY_P)) action(context, session, YOUTUBE_INPUT_PREVIOUS, 0);
        if (held(GFX_KEY_L) || held(GFX_KEY_N)) action(context, session, YOUTUBE_INPUT_NEXT, 0);
        return;
    }

    if (held(GFX_KEY_UP)) move_result(session, -1);
    if (held(GFX_KEY_DOWN)) move_result(session, 1);
    if (held(GFX_KEY_ENTER) || held(GFX_KEY_KP_ENTER)) {
        bool on_playing = session->playback.playing && session->now_result >= 0 && session->now_result == session->selected;
        action(context, session, on_playing ? YOUTUBE_INPUT_PAUSE : YOUTUBE_INPUT_PLAY_SELECTED, 0);
    }
    bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    if (held(GFX_KEY_LEFT)) action(context, session, YOUTUBE_INPUT_SEEK_BY, shift ? -60.0 : -10.0);
    if (held(GFX_KEY_RIGHT)) action(context, session, YOUTUBE_INPUT_SEEK_BY, shift ? 60.0 : 10.0);
    if (held(GFX_KEY_PAGE_UP)) move_result(session, -10);
    if (held(GFX_KEY_PAGE_DOWN)) move_result(session, 10);
    if (gfx_is_key_pressed(GFX_KEY_HOME)) session->selected = 0;
    if (gfx_is_key_pressed(GFX_KEY_END)) select_last(session);

    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp == ':') {
            action(context, session, YOUTUBE_INPUT_COMMAND, 0);
            return;
        }
        if (cp == leader && has_leader) {
            action(context, session, YOUTUBE_INPUT_LEADER, 0);
            return;
        }
        switch (cp) {
            case ' ': action(context, session, YOUTUBE_INPUT_PAUSE, 0); break;
            case 'i': action(context, session, YOUTUBE_INPUT_HIDE, 0); return;
            case '/': case 's': action(context, session, YOUTUBE_INPUT_SEARCH, 0); return;
            case 'o': action(context, session, YOUTUBE_INPUT_OPEN, 0); return;
            case 'j': move_result(session, 1); break;
            case 'k': move_result(session, -1); break;
            case 'g': session->selected = 0; break;
            case 'G': select_last(session); break;
            case 'h': case '-': case '_':
                youtube_playback_set_volume(&session->playback, session->playback.volume - 0.05f);
                break;
            case 'l': case '+': case '=':
                youtube_playback_set_volume(&session->playback, session->playback.volume + 0.05f);
                break;
            case 'H': action(context, session, YOUTUBE_INPUT_SEEK_BY, -10.0); break;
            case 'L': action(context, session, YOUTUBE_INPUT_SEEK_BY, 10.0); break;
            case '?': session->show_help = true; return;
            case 'n': action(context, session, YOUTUBE_INPUT_NEXT, 0); break;
            case 'p': action(context, session, YOUTUBE_INPUT_PREVIOUS, 0); break;
            case 'm': youtube_playback_toggle_mute(&session->playback); break;
            case 'x': action(context, session, YOUTUBE_INPUT_STOP, 0); break;
            case 'r': session->show_results = !session->show_results; break;
            case 'q': action(context, session, YOUTUBE_INPUT_CLOSE, 0); return;
            default:
                if (cp >= '0' && cp <= '9') {
                    double duration = editor_youtube_duration(session);
                    if (duration > 0.0) action(context, session, YOUTUBE_INPUT_SEEK_TO, duration * (double)(cp - '0') / 10.0);
                }
        }
    }
}
