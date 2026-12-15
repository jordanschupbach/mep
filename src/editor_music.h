#ifndef MEP_EDITOR_MUSIC_H
#define MEP_EDITOR_MUSIC_H

#include "base/array.h"
#include "base/str.h"
#include "gfx/types.h"

typedef struct MusicEntry {
    Str name;
    bool is_dir;
} MusicEntry;

typedef ARRAY(MusicEntry) MusicEntries;

struct EditorState;

typedef struct MusicSession {
    int buffer_id;
#ifdef __EMSCRIPTEN__
    struct EditorState *editor;
#endif
    Str root, cur_dir;
    MusicEntries entries;
    int selected;
    float scroll;

    GfxSound sound;
    bool sound_loaded, playing;
    float volume;
    Str cur_song_path, cur_title, cur_album, cur_artist;
    double cur_duration;
    StrList playlist;
    int playlist_index;
} MusicSession;

typedef enum MusicInputAction {
    MUSIC_INPUT_NONE,
    MUSIC_INPUT_COMMAND,
    MUSIC_INPUT_LEADER,
} MusicInputAction;

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __EMSCRIPTEN__
void editor_music_browser_entries(struct EditorState *editor, const char *dir, MusicEntries *entries);
#endif
bool editor_music_file(StrView name);
bool editor_music_root(StrView requested, Str *resolved, Str *status);
MusicSession *editor_music_find(const struct EditorState *editor, int buffer_id);
void editor_music_store(struct EditorState *editor, int buffer_id, StrView root);
void editor_music_remove(struct EditorState *editor, int buffer_id);
void editor_music_stop_all(struct EditorState *editor);
void editor_music_free_all(struct EditorState *editor);
void editor_music_activate(MusicSession *session, Str *status);
void editor_music_toggle(MusicSession *session, Str *status);
void editor_music_next(MusicSession *session, Str *status);
void editor_music_prev(MusicSession *session, Str *status);
void editor_music_volume(MusicSession *session, float volume);
void editor_music_poll(MusicSession *session, Str *status);
MusicInputAction editor_music_input(MusicSession *session, Str *status, int leader, bool has_bindings);

#ifdef __cplusplus
}
#endif
#endif
