#include "lua_bind_youtube.h"

#include "editor_youtube_state.h"
#include "gfx/audio.h"
#include "lua_bind_terminal.h"

#include "lauxlib.h"
#include "lua.h"

int l_youtube_toggle(lua_State *L) {
    lua_youtube_toggle(lua_binding_editor(L));
    return 0;
}

int l_youtube_search(lua_State *L) {
    const char *query = luaL_checkstring(L, 1);
    lua_youtube_open(lua_binding_editor(L), query);
    return 0;
}

int l_youtube_play(lua_State *L) {
    const char *target = luaL_checkstring(L, 1);
    Str url = STR_INIT;
    yt_canonical_video_url(sv_from_cstr(target), &url);
    lua_youtube_open(lua_binding_editor(L), str_cstr(&url));
    str_free(&url);
    return 0;
}

int l_youtube_seek(lua_State *L) {
    double sec = luaL_checknumber(L, 1);
    struct EditorState *editor = lua_binding_editor(L);
    int id = lua_youtube_buffer_id(editor);
    YoutubeSession *session = id >= 0 ? editor_youtube_find(editor, id) : NULL;
    if (session) editor_youtube_seek(session, sec);
    return 0;
}

int l_youtube_state(lua_State *L) {
    struct EditorState *editor = lua_binding_editor(L);
    int id = lua_youtube_buffer_id(editor);
    const YoutubeSession *s = id >= 0 ? editor_youtube_find(editor, id) : NULL;
    if (!s) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, id);
    lua_setfield(L, -2, "buffer_id");
    // false while hidden by mep.youtube_toggle (playback carries on).
    lua_pushboolean(L, lua_youtube_visible(editor, id));
    lua_setfield(L, -2, "visible");
    lua_pushstring(L, str_cstr(&s->query));
    lua_setfield(L, -2, "query");
    lua_newtable(L);
    for (size_t i = 0; i < s->results.len; i++) {
        const YtSearchResult *r = &s->results.items[i];
        lua_newtable(L);
        lua_pushstring(L, str_cstr(&r->id));
        lua_setfield(L, -2, "id");
        lua_pushstring(L, str_cstr(&r->url));
        lua_setfield(L, -2, "url");
        lua_pushstring(L, str_cstr(&r->title));
        lua_setfield(L, -2, "title");
        lua_pushstring(L, str_cstr(&r->channel));
        lua_setfield(L, -2, "channel");
        lua_pushnumber(L, r->duration_sec);
        lua_setfield(L, -2, "duration");
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }
    lua_setfield(L, -2, "results");
    lua_pushinteger(L, s->selected + 1);
    lua_setfield(L, -2, "selected");
    lua_pushboolean(L, s->searching);
    lua_setfield(L, -2, "searching");
    lua_pushboolean(L, s->playback.playing);
    lua_setfield(L, -2, "playing");
    lua_pushboolean(L, s->playback.paused);
    lua_setfield(L, -2, "paused");
    lua_pushboolean(L, s->playback.buffering);
    lua_setfield(L, -2, "buffering");
    lua_pushboolean(L, s->resolving);
    lua_setfield(L, -2, "resolving");
    lua_pushnumber(L, s->playback.position_sec);
    lua_setfield(L, -2, "position");
    lua_pushnumber(L, editor_youtube_duration(s));
    lua_setfield(L, -2, "duration");
    lua_pushstring(L, str_cstr(&s->now_title));
    lua_setfield(L, -2, "title");
    lua_pushstring(L, str_cstr(&s->now_url));
    lua_setfield(L, -2, "url");
    lua_pushnumber(L, (double)s->playback.volume);
    lua_setfield(L, -2, "volume");
    lua_pushboolean(L, s->playback.muted);
    lua_setfield(L, -2, "muted");
    // Pipeline internals, for diagnosing a stall from the agent socket:
    // which decoder is still running, what each buffer holds, and the
    // audio stream's own clock (what paces the video).
    lua_pushboolean(L, s->playback.audio_open);
    lua_setfield(L, -2, "audio_open");
    lua_pushnumber(L, s->playback.audio_open ? gfx_audio_stream_played_seconds(s->playback.audio) : 0.0);
    lua_setfield(L, -2, "audio_played");
    lua_pushinteger(L, s->playback.audio_open ? (lua_Integer)gfx_audio_stream_queued_frames(s->playback.audio) : 0);
    lua_setfield(L, -2, "audio_queued_frames");
    lua_pushinteger(L, s->playback.player ? (lua_Integer)mp4_player_queued_audio_frames(s->playback.player) : 0);
    lua_setfield(L, -2, "audio_pending_frames");
    lua_pushinteger(L, s->playback.player ? (lua_Integer)mp4_player_queued_frames(s->playback.player) : 0);
    lua_setfield(L, -2, "video_frames_ready");
    lua_pushinteger(L, (lua_Integer)s->playback.frames_shown);
    lua_setfield(L, -2, "video_frames_shown");
    lua_pushboolean(L, s->playback.player ? mp4_player_video_done(s->playback.player) : true);
    lua_setfield(L, -2, "video_done");
    lua_pushboolean(L, s->playback.player ? mp4_player_audio_done(s->playback.player) : true);
    lua_setfield(L, -2, "audio_done");
    lua_pushboolean(L, s->playback.ended);
    lua_setfield(L, -2, "ended");
    lua_pushnumber(L, s->playback.start_sec);
    lua_setfield(L, -2, "start");
    lua_pushstring(L, str_cstr(&s->status));
    lua_setfield(L, -2, "status");
    lua_pushinteger(L, s->playback.frame_serial);
    lua_setfield(L, -2, "frame_serial");
    return 1;
}
