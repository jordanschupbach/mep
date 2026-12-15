// Pure-C core: src/editor_music.cpp translated (plans/PURE_C_SPRINT_PLAN.md S3,
// plans/pure_c_translation_brief.md).

#include "editor.h"

#include "editor_music.h"

#ifdef __EMSCRIPTEN__
void editor_music_browser_entries(EditorState *editor, const char *dir, MusicEntries *entries) {
    DirEntryList list = ed_list_directory(editor, sv_from_cstr(dir));
    for (size_t i = 0; i < list.len; i++) {
        const DirEntry *entry = &list.items[i];
        if (sv_eq_cstr(str_view(&entry->name), ".") || sv_eq_cstr(str_view(&entry->name), "..")) continue;
        MusicEntry item = {str_from(str_view(&entry->name)), entry->is_dir};
        array_push(entries, item);
    }
    dir_entry_list_free(&list);
}
#endif

bool ed_is_music_buffer(EditorState *e, int buffer_id) { return editor_music_find(e, buffer_id) != NULL; }

MusicSession *ed_get_music_mutable(EditorState *e, int buffer_id) { return editor_music_find(e, buffer_id); }

bool ed_is_music_file(StrView name) { return editor_music_file(name); }

void ed_open_music_in_place(EditorState *e, StrView root) {
    Str resolved = STR_INIT;
    if (!editor_music_root(root, &resolved, &e->status_message_)) {
        str_free(&resolved);
        return;
    }
    int buffer_id = ed_create_empty_buffer(e);
    editor_music_store(e, buffer_id, str_view(&resolved));
    str_free(&resolved);
    ed_cur_pane(e)->buffer_id = buffer_id;
    ed_cur_pane(e)->cursor = (CursorPos){0, 0};
    ed_cur_pane(e)->scroll_row = 0;
    str_clear(&e->status_message_);
}

void ed_music_activate(EditorState *e, MusicSession *sess) { editor_music_activate(sess, &e->status_message_); }

void ed_music_toggle_play(EditorState *e, MusicSession *sess) { editor_music_toggle(sess, &e->status_message_); }

void ed_music_next(EditorState *e, MusicSession *sess) { editor_music_next(sess, &e->status_message_); }

void ed_music_prev(EditorState *e, MusicSession *sess) { editor_music_prev(sess, &e->status_message_); }

void ed_music_set_volume(EditorState *e, MusicSession *sess, float volume) {
    (void)e;
    editor_music_volume(sess, volume);
}

void ed_music_poll_playback(EditorState *e, int buffer_id) {
    editor_music_poll(ed_get_music_mutable(e, buffer_id), &e->status_message_);
}

void ed_handle_music_input(EditorState *e) {
    MusicSession *sess = ed_get_music_mutable(e, ed_cur_pane(e)->buffer_id);
    if (!sess) {
        e->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    switch (editor_music_input(sess, &e->status_message_, (int)e->leader_key_, e->whichkey_bindings_.len != 0)) {
        case MUSIC_INPUT_COMMAND: ed_enter_command(e); break;
        case MUSIC_INPUT_LEADER: ed_trigger_which_key(e); break;
        case MUSIC_INPUT_NONE: break;
    }
}
