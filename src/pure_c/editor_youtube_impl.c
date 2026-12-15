#include "editor.h"
#include "editor_youtube_state.h"
#include "lua_bind_youtube.h"
#include "base/mem.h"
#include "frame_activity.h"
#include "platform_compat.h"

bool ed_is_youtube_buffer(EditorState *e, int buffer_id) {
    return editor_youtube_find(e, buffer_id) != NULL;
}

YoutubeSession *ed_get_youtube_mutable(EditorState *e, int buffer_id) {
    return editor_youtube_find(e, buffer_id);
}

void ed_youtube_search(EditorState *e, YoutubeSession *sess, StrView query) {
    (void)e;
    editor_youtube_search(sess, query);
}

void ed_youtube_play_url(EditorState *e, YoutubeSession *sess, StrView url, int result_index) {
    (void)e;
    editor_youtube_play_url(sess, url, result_index);
}

void ed_youtube_play_result(EditorState *e, YoutubeSession *sess, int index) {
    (void)e;
    editor_youtube_play_result(sess, index);
}

void ed_youtube_next(EditorState *e, YoutubeSession *sess) {
    (void)e;
    editor_youtube_next(sess);
}

void ed_youtube_prev(EditorState *e, YoutubeSession *sess) {
    (void)e;
    editor_youtube_prev(sess);
}

void ed_youtube_toggle_pause(EditorState *e, YoutubeSession *sess) {
    (void)e;
    editor_youtube_toggle_pause(sess);
}

void ed_youtube_seek_to(EditorState *e, YoutubeSession *sess, double sec) {
    (void)e;
    editor_youtube_seek(sess, sec);
}

void ed_youtube_stop(EditorState *e, YoutubeSession *sess) {
    (void)e;
    editor_youtube_stop(sess);
}

void ed_youtube_poll(EditorState *e, int buffer_id) {
    editor_youtube_poll(ed_get_youtube_mutable(e, buffer_id));
}

double ed_youtube_duration(EditorState *e, const YoutubeSession *sess) {
    (void)e;
    return editor_youtube_duration(sess);
}

void ed_youtube_close_session(EditorState *e, YoutubeSession *session) {
    (void)e;
    editor_youtube_close(session);
}

int ed_youtube_buffer_id(EditorState *e) {
    for (size_t i = 0; i < editor_youtube_count(e); ++i) {
        int id = editor_youtube_at(e, i)->buffer_id;
        if (id < 0 || (size_t)id >= e->buffers_.len || ed_buffer_at(e, (size_t)id)->deleted) continue;
        if (ed_buffer_in_active_workspace(e, id)) return id;
    }
    return -1;
}

void ed_youtube_notify_track(EditorState *e, const YoutubeSession *sess, bool toast) {
    if (!sess->now_title.len) return;
    NotifyOptions opts = {0};
    opts.always_toast = toast;
    const YoutubeThumb *thumb;
    if (sess->now_result >= 0 && (size_t)sess->now_result < sess->results.len) {
        str_set(&opts.subtitle, str_view(&sess->results.items[sess->now_result].channel));
        thumb = editor_youtube_thumb(sess, sess->now_result);
    } else {
        str_set(&opts.subtitle, str_view(&sess->now_channel));
        thumb = &sess->now_thumb;
    }
    if (toast && thumb && !thumb->failed && thumb->rgba) {
        opts.preview = thumb->rgba;
        opts.preview_len = (size_t)thumb->w * (size_t)thumb->h * 4u;
        opts.preview_width = thumb->w;
        opts.preview_height = thumb->h;
    }
    Str message = str_from(SV_LIT("Now playing: "));
    str_append(&message, str_view(&sess->now_title));
    ed_notify_2(e, str_view(&message), EDITOR_NOTIFY_INFO, opts);
    str_free(&message);
}

static void youtube_event(EditorState *e, const YoutubeSession *player, YoutubeEvent event) {
    switch (event) {
        case YOUTUBE_EVENT_ACTIVITY:
            activity_note();
            break;
        case YOUTUBE_EVENT_ERROR: {
            Str message = str_from(SV_LIT("YouTube: "));
            str_append(&message, str_view(&player->status));
            ed_notify(e, str_view(&message), EDITOR_NOTIFY_ERROR);
            str_free(&message);
            break;
        }
        case YOUTUBE_EVENT_TRACK:
        case YOUTUBE_EVENT_TRACK_TOAST:
            ed_youtube_notify_track(e, player, event == YOUTUBE_EVENT_TRACK_TOAST);
            break;
    }
}

static void play_or_search(EditorState *e, YoutubeSession *sess, StrView text, bool force_url) {
    if (!text.len) return;
    Str url = {0};
    yt_canonical_video_url(text, &url);
    if (force_url || sv_starts_with(text, SV_LIT("http://")) || sv_starts_with(text, SV_LIT("https://")) ||
        sv_find(text, SV_LIT("youtube.com/"), 0) != SV_NPOS || sv_find(text, SV_LIT("youtu.be/"), 0) != SV_NPOS ||
        !sv_eq(str_view(&url), text))
        ed_youtube_play_url(e, sess, str_view(&url), -1);
    else
        ed_youtube_search(e, sess, text);
    str_free(&url);
}

void ed_open_youtube_in_place(EditorState *e, StrView arg) {
    while (arg.len && (arg.ptr[arg.len - 1] == ' ' || arg.ptr[arg.len - 1] == '\t'))
        arg.len--;
    while (arg.len && (arg.ptr[0] == ' ' || arg.ptr[0] == '\t'))
        arg = sv_tail(arg, 1);
    Str trimmed = str_from(arg);
    int id = ed_youtube_buffer_id(e);
    if (id < 0) {
        id = ed_create_empty_buffer(e);
        YoutubeSession *session = editor_youtube_create(e, id);
        session->on_event = youtube_event;
        if (!platform_program_on_path("curl")) {
            ed_notify(e, SV_LIT("YouTube player needs `curl` on PATH"), EDITOR_NOTIFY_ERROR);
            str_set(&session->status, SV_LIT("curl must be installed"));
        }
    }
    Pane *pane = ed_cur_pane(e);
    ed_ensure_buffer_tab_seeded(e, pane);
    if (pane->buffer_tabs.len) pane->buffer_tabs.items[pane->buffer_tab_index] = id;
    pane->buffer_id = id;
    pane->cursor = (CursorPos){0};
    pane->scroll_row = 0;
    str_clear(&e->status_message_);
    ed_sync_mode_to_active_pane_buffer(e);
    play_or_search(e, ed_get_youtube_mutable(e, id), str_view(&trimmed), false);
    str_free(&trimmed);
}

void ed_toggle_youtube(EditorState *e) {
    int id = ed_youtube_buffer_id(e);
    if (id >= 0 && ed_is_buffer_on_screen(e, id)) {
        ed_hide_buffer_in_active_tab(e, id);
        YoutubeSession *s = ed_get_youtube_mutable(e, id);
        if (s && s->playback.playing && !s->playback.paused && !s->playback.ended)
            ed_notify(e, SV_LIT("YouTube player hidden, still playing (<leader>yt brings it back)"),
                      EDITOR_NOTIFY_INFO);
    } else {
        ed_split_current_pane(e, SPLIT_VERTICAL, SV_LIT(""), false);
        ed_open_youtube_in_place(e, SV_LIT(""));
    }
    ed_sync_mode_to_active_pane_buffer(e);
}

void ed_youtube_poll_offscreen(EditorState *e) {
    EdIntList ids = {0};
    for (size_t i = 0; i < editor_youtube_count(e); ++i)
        array_push(&ids, editor_youtube_at(e, i)->buffer_id);
    for (size_t i = 0; i < ids.len; i++) {
        int id = ids.items[i];
        if (id < 0 || (size_t)id >= e->buffers_.len || ed_buffer_at(e, (size_t)id)->deleted) continue;
        if (!ed_is_buffer_on_screen(e, id)) ed_youtube_poll(e, id);
    }
    array_free(&ids);
}

void ed_youtube_seek_by(EditorState *e, YoutubeSession *sess, double delta) {
    ed_youtube_seek_to(e, sess, sess->playback.position_sec + delta);
}

void ed_youtube_set_volume(EditorState *e, YoutubeSession *sess, float volume) {
    (void)e;
    youtube_playback_set_volume(&sess->playback, volume);
}

void ed_youtube_toggle_mute(EditorState *e, YoutubeSession *sess) {
    (void)e;
    youtube_playback_toggle_mute(&sess->playback);
}

typedef struct YoutubePrompt {
    EditorState *e;
    int id;
    bool force_url;
} YoutubePrompt;

static void prompt_done(void *ctx, StrView text) {
    YoutubePrompt *p = ctx;
    YoutubeSession *session = ed_get_youtube_mutable(p->e, p->id);
    while (text.len && text.ptr[text.len - 1] == ' ')
        text.len--;
    if (session) play_or_search(p->e, session, text, p->force_url);
}

static void youtube_prompt(EditorState *e, YoutubeSession *sess, bool url) {
    YoutubePrompt *p = xmalloc(sizeof *p);
    *p = (YoutubePrompt){e, sess->buffer_id, url};
    ed_begin_prompt_native(e, url ? SV_LIT("YouTube URL or video id") : SV_LIT("YouTube search"),
                           url ? SV_LIT("") : str_view(&sess->query), (EditorPromptCallback){prompt_done, p, free},
                           false);
}

void ed_youtube_prompt_search(EditorState *e, YoutubeSession *sess) {
    youtube_prompt(e, sess, false);
}
void ed_youtube_prompt_open(EditorState *e, YoutubeSession *sess) {
    youtube_prompt(e, sess, true);
}

static void youtube_action(void *ctx, YoutubeSession *s, YoutubeInputAction action, double value) {
    EditorState *e = ctx;
    switch (action) {
        case YOUTUBE_INPUT_PAUSE:
            ed_youtube_toggle_pause(e, s);
            break;
        case YOUTUBE_INPUT_PREVIOUS:
            ed_youtube_prev(e, s);
            break;
        case YOUTUBE_INPUT_NEXT:
            ed_youtube_next(e, s);
            break;
        case YOUTUBE_INPUT_PLAY_SELECTED:
            ed_youtube_play_result(e, s, s->selected);
            break;
        case YOUTUBE_INPUT_SEEK_BY:
            ed_youtube_seek_by(e, s, value);
            break;
        case YOUTUBE_INPUT_SEEK_TO:
            ed_youtube_seek_to(e, s, value);
            break;
        case YOUTUBE_INPUT_STOP:
            ed_youtube_stop(e, s);
            break;
        case YOUTUBE_INPUT_COMMAND:
            ed_enter_command(e);
            break;
        case YOUTUBE_INPUT_LEADER:
            ed_trigger_which_key(e);
            break;
        case YOUTUBE_INPUT_HIDE:
            ed_toggle_youtube(e);
            break;
        case YOUTUBE_INPUT_SEARCH:
            ed_youtube_prompt_search(e, s);
            break;
        case YOUTUBE_INPUT_OPEN:
            ed_youtube_prompt_open(e, s);
            break;
        case YOUTUBE_INPUT_CLOSE:
            ed_buffer_delete_by_id(e, s->buffer_id, true);
            ed_sync_mode_to_active_pane_buffer(e);
            break;
    }
}

void ed_handle_youtube_input(EditorState *e) {
    YoutubeSession *session = ed_get_youtube_mutable(e, ed_cur_pane(e)->buffer_id);
    if (!session) {
        e->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    editor_youtube_input(session, (int)e->leader_key_, e->whichkey_bindings_.len != 0, youtube_action, e);
}

void lua_youtube_toggle(EditorState *editor) {
    ed_toggle_youtube(editor);
}
void lua_youtube_open(EditorState *editor, const char *target) {
    ed_open_youtube_in_place(editor, sv_from_cstr(target));
}
int lua_youtube_buffer_id(const EditorState *editor) {
    return ed_youtube_buffer_id((EditorState *)editor);
}
bool lua_youtube_visible(const EditorState *editor, int id) {
    return ed_is_buffer_on_screen((EditorState *)editor, id);
}
