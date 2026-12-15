#include "editor_music.h"

#include "base/fs.h"
#include "base/mem.h"
#include "editor_state.h"
#include "gfx/audio.h"
#include "gfx/input.h"
#include "music_decode.h"

bool editor_music_file(StrView name) {
    for (size_t i = name.len; i > 0; --i) {
        if (name.ptr[i - 1] != '.') continue;
        StrView ext = sv_make(name.ptr + i, name.len - i);
        return sv_eq_ignore_ascii_case(ext, SV_LIT("wav")) || sv_eq_ignore_ascii_case(ext, SV_LIT("mp3")) ||
               sv_eq_ignore_ascii_case(ext, SV_LIT("flac")) || sv_eq_ignore_ascii_case(ext, SV_LIT("ogg"));
    }
    return false;
}

bool editor_music_root(StrView requested, Str *resolved, Str *status) {
    const char *home = getenv("HOME");
    if (requested.len) {
        if (requested.ptr[0] == '~' && home && *home) {
            str_append_cstr(resolved, home);
            str_append(resolved, sv_make(requested.ptr + 1, requested.len - 1));
        } else {
            str_set(resolved, requested);
        }
    } else {
        const char *env = getenv("MEP_MUSIC_DIR");
        if (env && *env) return editor_music_root(sv_from_cstr(env), resolved, status);
        if (home && *home) *resolved = path_join(sv_from_cstr(home), SV_LIT("Music"));
    }
    if (!resolved->len || !fs_is_dir(str_cstr(resolved))) {
        str_set(status, SV_LIT("E-music: not a directory: "));
        str_append_cstr(status, resolved->len ? str_cstr(resolved) : "(none)");
        return false;
    }

    Str absolute = STR_INIT;
#ifdef _WIN32
    if (!fs_windows_full_path(str_cstr(resolved), &absolute)) {
        str_set(status, SV_LIT("E-music: cannot resolve directory"));
        return false;
    }
#else
    if (path_is_absolute(str_view(resolved))) {
        str_set(&absolute, str_view(resolved));
    } else {
        Str cwd = STR_INIT;
        if (!fs_cwd(&cwd)) {
            str_set(status, SV_LIT("E-music: cannot resolve directory"));
            return false;
        }
        absolute = path_join(str_view(&cwd), str_view(resolved));
        str_free(&cwd);
    }
#endif
    path_lexically_normal(&absolute);
    while (absolute.len > 1 && absolute.ptr[absolute.len - 1] == '/') {
#ifdef _WIN32
        if (absolute.len == 3 && absolute.ptr[1] == ':') break;
#endif
        absolute.ptr[--absolute.len] = '\0';
    }
    str_free(resolved);
    *resolved = absolute;
    return true;
}

static void clear_entries(MusicEntries *entries) {
    for (size_t i = 0; i < entries->len; ++i) str_free(&entries->items[i].name);
    array_clear(entries);
}

static int compare_entries(const void *a, const void *b) {
    const MusicEntry *left = a, *right = b;
    if (left->is_dir != right->is_dir) return left->is_dir ? -1 : 1;
    return sv_cmp(str_view(&left->name), str_view(&right->name));
}

static void read_entries(MusicSession *session, const char *dir, MusicEntries *entries) {
#ifdef __EMSCRIPTEN__
    editor_music_browser_entries(session->editor, dir, entries);
#else
    (void)session;
    StrList names = STRLIST_INIT;
    fs_list_dir(dir, &names);
    for (size_t i = 0; i < names.len; ++i) {
        Str *name = &names.items[i];
        Str full = path_join(sv_from_cstr(dir), str_view(name));
        bool is_dir = fs_is_dir(str_cstr(&full));
        str_free(&full);
        array_push(entries, ((MusicEntry){*name, is_dir}));
        *name = (Str){0};
    }
    strlist_free(&names);
#endif
}

static void load_dir(MusicSession *session, StrView dir) {
    str_set(&session->cur_dir, dir);
    clear_entries(&session->entries);
    session->selected = 0;
    session->scroll = 0.0f;
    read_entries(session, str_cstr(&session->cur_dir), &session->entries);
    size_t kept = 0;
    for (size_t i = 0; i < session->entries.len; ++i) {
        MusicEntry *entry = &session->entries.items[i];
        if (!entry->is_dir && !editor_music_file(str_view(&entry->name))) {
            str_free(&entry->name);
        } else {
            session->entries.items[kept++] = *entry;
        }
    }
    session->entries.len = kept;
    if (kept > 1) qsort(session->entries.items, kept, sizeof(MusicEntry), compare_entries);
}

static void stop_sound(MusicSession *session) {
    if (!session->sound_loaded) return;
    gfx_unload_sound(session->sound);
    session->sound = (GfxSound){0};
    session->sound_loaded = false;
    session->playing = false;
}

static void free_session(MusicSession *session) {
    stop_sound(session);
    clear_entries(&session->entries);
    array_free(&session->entries);
    str_free(&session->root);
    str_free(&session->cur_dir);
    str_free(&session->cur_song_path);
    str_free(&session->cur_title);
    str_free(&session->cur_album);
    str_free(&session->cur_artist);
    strlist_free(&session->playlist);
    free(session);
}

MusicSession *editor_music_find(const EditorState *editor, int buffer_id) {
    MusicSession **slot = intmap_get(&editor->music_sessions_, (uint64_t)buffer_id);
    return slot ? *slot : NULL;
}

void editor_music_store(EditorState *editor, int buffer_id, StrView root) {
    IntMap *map = &editor->music_sessions_;
    if (!map->core.value_size) intmap_init(map, sizeof(MusicSession *));
    bool added;
    MusicSession **slot = intmap_put(map, (uint64_t)buffer_id, &added);
    if (!added) free_session(*slot);
    MusicSession *session = xcalloc(1, sizeof *session);
    *slot = session;
    session->buffer_id = buffer_id;
#ifdef __EMSCRIPTEN__
    session->editor = editor;
#endif
    session->volume = 0.8f;
    session->playlist_index = -1;
    str_set(&session->root, root);
    load_dir(session, root);
}

void editor_music_remove(EditorState *editor, int buffer_id) {
    MusicSession *session = NULL;
    if (intmap_remove(&editor->music_sessions_, (uint64_t)buffer_id, &session)) free_session(session);
}

void editor_music_stop_all(EditorState *editor) {
    IntMap *map = &editor->music_sessions_;
    for (size_t i = 0; i < intmap_len(map); ++i) {
        MusicSession **slot = intmap_value_at(map, i);
        stop_sound(*slot);
    }
}

void editor_music_free_all(EditorState *editor) {
    IntMap *map = &editor->music_sessions_;
    for (size_t i = 0; i < intmap_len(map); ++i) {
        MusicSession **slot = intmap_value_at(map, i);
        free_session(*slot);
    }
    intmap_free(map);
}

static void set_metadata(MusicSession *session, StrView path) {
    StrView dir = path_dirname(path);
    StrView filename = path_basename(path);
    StrView ext = path_extension(filename);
    if (ext.len || (filename.len > 1 && filename.ptr[filename.len - 1] == '.')) filename.len -= ext.len + 1;
    str_set(&session->cur_song_path, path);
    str_set(&session->cur_title, filename);
    str_set(&session->cur_album, path_basename(dir));
    str_set(&session->cur_artist, path_basename(path_dirname(dir)));

    MusicEntries entries = {0};
    Str folder = STR_INIT;
    str_set(&folder, dir);
    read_entries(session, str_cstr(&folder), &entries);
    str_free(&folder);
    if (entries.len > 1) qsort(entries.items, entries.len, sizeof(MusicEntry), compare_entries);
    StrList playlist = STRLIST_INIT;
    int current = -1;
    for (size_t i = 0; i < entries.len; ++i) {
        MusicEntry *entry = &entries.items[i];
        if (entry->is_dir || !editor_music_file(str_view(&entry->name))) continue;
        Str full = path_join(dir, str_view(&entry->name));
        if (sv_eq(str_view(&full), path)) current = (int)playlist.len;
        array_push(&playlist, full);
    }
    clear_entries(&entries);
    array_free(&entries);
    strlist_free(&session->playlist);
    session->playlist = playlist;
    session->playlist_index = current;
}

static void play_song(MusicSession *session, const Str *path, Str *status) {
    AudioPcm pcm = {0};
    Str error = STR_INIT;
    if (!audio_decode_file(str_cstr(path), &pcm, &error)) {
        str_set(status, SV_LIT("E-music: "));
        str_append(status, str_view(&error));
        str_free(&error);
        return;
    }
    str_free(&error);
    if (!gfx_is_audio_device_ready()) gfx_init_audio_device();
    if (!gfx_is_audio_device_ready()) {
        str_set(status, SV_LIT("E-music: no audio device"));
        audio_pcm_free(&pcm);
        return;
    }
    stop_sound(session);
    session->sound = gfx_load_sound_from_pcm(pcm.samples, pcm.nsamples, pcm.channels, pcm.rate);
    double duration = pcm.channels > 0 && pcm.rate > 0 ? (double)(pcm.nsamples / (size_t)pcm.channels) / pcm.rate : 0;
    audio_pcm_free(&pcm);
    if (!session->sound.frameCount) {
        str_clear(status);
        str_appendf(status, "E-music: failed to load '%s'", str_cstr(path));
        return;
    }
    session->sound_loaded = true;
    gfx_set_sound_volume(session->sound, session->volume);
    gfx_play_sound(session->sound);
    session->playing = true;
    session->cur_duration = duration;
    set_metadata(session, str_view(path));
    str_clear(status);
}

static MusicEntry *selected_entry(MusicSession *session) {
    return session->selected >= 0 && (size_t)session->selected < session->entries.len
               ? &session->entries.items[session->selected] : NULL;
}

void editor_music_activate(MusicSession *session, Str *status) {
    MusicEntry *entry = selected_entry(session);
    if (!entry) return;
    Str path = path_join(str_view(&session->cur_dir), str_view(&entry->name));
    if (entry->is_dir) load_dir(session, str_view(&path));
    else play_song(session, &path, status);
    str_free(&path);
}

void editor_music_toggle(MusicSession *session, Str *status) {
    if (!session->sound_loaded) {
        MusicEntry *entry = selected_entry(session);
        if (entry && !entry->is_dir) editor_music_activate(session, status);
        return;
    }
    if (session->playing) gfx_pause_sound(session->sound);
    else gfx_resume_sound(session->sound);
    session->playing = !session->playing;
}

void editor_music_next(MusicSession *session, Str *status) {
    if (session->playlist_index >= 0 && (size_t)session->playlist_index + 1 < session->playlist.len)
        play_song(session, &session->playlist.items[session->playlist_index + 1], status);
}

void editor_music_prev(MusicSession *session, Str *status) {
    if (session->playlist_index > 0) play_song(session, &session->playlist.items[session->playlist_index - 1], status);
}

void editor_music_volume(MusicSession *session, float volume) {
    session->volume = volume < 0.0f ? 0.0f : volume > 1.0f ? 1.0f : volume;
    if (session->sound_loaded) gfx_set_sound_volume(session->sound, session->volume);
}

void editor_music_poll(MusicSession *session, Str *status) {
    if (!session || !session->playing || !session->sound_loaded || gfx_is_sound_playing(session->sound)) return;
    if (session->playlist_index >= 0 && (size_t)session->playlist_index + 1 < session->playlist.len)
        editor_music_next(session, status);
    else
        session->playing = false;
}

static void move_cursor(MusicSession *session, int delta) {
    if (!session->entries.len) return;
    int target = session->selected + delta;
    if (target < 0) target = 0;
    if ((size_t)target >= session->entries.len) target = (int)session->entries.len - 1;
    session->selected = target;
}

static void ascend(MusicSession *session) {
    StrView current = str_view(&session->cur_dir), root = str_view(&session->root);
    if (sv_eq(current, root)) return;
    StrView parent = path_dirname(current);
    if (parent.len) load_dir(session, parent.len < root.len ? root : parent);
}

static bool held(GfxKey key) {
    return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key);
}

MusicInputAction editor_music_input(MusicSession *session, Str *status, int leader, bool has_bindings) {
    if (held(GFX_KEY_UP)) move_cursor(session, -1);
    if (held(GFX_KEY_DOWN)) move_cursor(session, 1);
    if (held(GFX_KEY_ENTER) || held(GFX_KEY_RIGHT)) editor_music_activate(session, status);
    if (held(GFX_KEY_BACKSPACE) || held(GFX_KEY_LEFT)) ascend(session);
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        switch (cp) {
            case ':': return MUSIC_INPUT_COMMAND;
            case ' ': editor_music_toggle(session, status); break;
            case 'j': move_cursor(session, 1); break;
            case 'k': move_cursor(session, -1); break;
            case 'l': editor_music_activate(session, status); break;
            case 'h': ascend(session); break;
            case 'n': editor_music_next(session, status); break;
            case 'p': editor_music_prev(session, status); break;
            case '+': case '=': editor_music_volume(session, session->volume + 0.05f); break;
            case '-': case '_': editor_music_volume(session, session->volume - 0.05f); break;
            default: if (cp == leader && has_bindings) return MUSIC_INPUT_LEADER;
        }
    }
    return MUSIC_INPUT_NONE;
}
