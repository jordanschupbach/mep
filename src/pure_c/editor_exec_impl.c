// Pure-C core: src/editor_exec.cpp translated (plans/PURE_C_SPRINT_PLAN.md S3,
// plans/pure_c_translation_brief.md).
//
// :exec panes -- another program's own window shown as a pane (`:exec
// firefox`). The windowing is gui_embed.h's, shared with mepml's exec-gui
// blocks (editor_mepml_impl.c): this file only decides what to run, keeps one
// EmbeddedApp per pane buffer, and hands the keyboard back and forth.
// DrawPane (ui_pane_1.c, DrawExecAppPane) puts the window over the pane's text
// area each frame; a frame that does not (another buffer shown, the pane
// closed) leaves it hidden.

#include "editor.h"

#include "base/str.h"
#include "editor_exec_state.h"
#include "editor_mepml_runs.h"
#include "editor_normal.h"
#include "gfx/input.h"
#include "gui_embed.h"
#include "lua_bind_exec.h"
#include "lua_env.h"

ExecAppSession *ed_find_exec_app_session(EditorState *e, int buffer_id) { return editor_exec_find(e, buffer_id); }

bool ed_is_exec_app_buffer(EditorState *e, int buffer_id) { return ed_find_exec_app_session(e, buffer_id) != NULL; }

void ed_free_exec_app_sessions(EditorState *e) { editor_exec_free_all(e); }

void ed_attach_exec_session(EditorState *e, ExecAppSession *session) {
    const int buffer_id = ed_create_empty_buffer(e);
    editor_exec_store(e, buffer_id, session);
    ed_cur_pane(e)->buffer_id = buffer_id;
    ed_cur_pane(e)->cursor = (CursorPos){0, 0};
    ed_cur_pane(e)->scroll_row = 0;
}

static GuiEmbedBackend *exec_get_backend(void *context) {
    EditorState *editor = (EditorState *)context;
    ed_ensure_gui_backend(editor);
    return editor->gui_backend_;
}

void ed_open_exec_in_place(EditorState *e, StrView args) {
    Str cwd = ed_active_root(e);
    ExecAppSession *session = editor_exec_open_program(e, args, str_view(&cwd), exec_get_backend, e);
    str_free(&cwd);
    if (!session) return;
    ed_attach_exec_session(e, session);
    str_clear(&e->status_message_);
    str_append(&e->status_message_, SV_LIT("Starting "));
    str_append(&e->status_message_, str_view(&session->label));
    str_append(&e->status_message_,
               SV_LIT(" -- its window fills this pane; Ctrl-\\ gives the keyboard back to mep, :bd closes it"));
}

bool ed_reserved_embed_chord(void *context, const char *key, unsigned mods) {
    return ed_is_reserved_chord((EditorState *)context, sv_from_cstr(key), mods);
}

bool ed_open_browser_in_place(EditorState *e, StrView target, Str *why) {
    ed_ensure_gui_backend(e);
    Str cwd = ed_active_root(e);
    const GuiEmbedTheme theme = ed_browser_theme(e, false);
    Str reason = STR_INIT;
    ExecAppSession *session = editor_exec_open_browser(e, target, str_view(&cwd), e->gui_backend_, e->native_window_handle_,
                                                       ed_reserved_embed_chord, e, &theme, e->theme_epoch_, &reason);
    str_free(&cwd);
    if (!session && why) str_set(why, str_view(&reason));
    str_free(&reason);
    if (!session) return false;
    ed_attach_exec_session(e, session);
    ed_sync_mode_to_active_pane_buffer(e);
    str_set(&e->status_message_,
            SV_LIT("Browser -- Ctrl-\\ gives the keyboard back to mep; then H/L back/forward, r reload, o address, i into the page"));
    return true;
}

void ed_sync_browser_theme(EditorState *e, ExecAppSession *sess, GuiEmbedWindow *view) {
    // (-2: given with recolouring off, so a theme change alone is not news.)
    const int epoch = sess->web_theme ? e->theme_epoch_ : -2;
    if (sess->web_theme_epoch == epoch) return;
    sess->web_theme_epoch = epoch;
    const GuiEmbedTheme theme = ed_browser_theme(e, sess->web_theme);
    gui_embed_web_view_set_theme(view, &theme);
}

static GuiEmbedRgb theme_group(EditorState *e, const char *name, GuiEmbedRgb fallback) {
    ThemeColor c;
    if (!ed_resolve_highlight(e, sv_from_cstr(name), &c)) return fallback;
    return (GuiEmbedRgb){c.r, c.g, c.b};
}

static double theme_luma(GuiEmbedRgb c) { return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b; }

GuiEmbedTheme ed_browser_theme(EditorState *e, bool recolor) {
    GuiEmbedTheme t = {0};
    t.recolor = recolor;
    t.bg = theme_group(e, "NormalBg", (GuiEmbedRgb){255, 255, 255});
    t.fg = theme_group(e, "Normal", (GuiEmbedRgb){0, 0, 0});
    t.dim = theme_group(e, "Comment", t.fg);
    t.selection = theme_group(e, "Visual", t.dim);
    t.border = theme_group(e, "Border", t.dim);
    t.bar = theme_group(e, "StatusLine", t.bg);
    t.red = theme_group(e, "Red", t.fg);
    t.green = theme_group(e, "Green", t.fg);
    t.yellow = theme_group(e, "Yellow", t.fg);
    t.blue = theme_group(e, "Blue", t.fg);
    t.purple = theme_group(e, "Purple", t.fg);
    t.cyan = theme_group(e, "Cyan", t.fg);
    t.orange = theme_group(e, "Orange", t.fg);
    // A dark theme is one whose paper is darker than its ink.
    t.dark = theme_luma(t.bg) < theme_luma(t.fg);
    return t;
}

static void exec_sync_theme(void *context, ExecAppSession *session, GuiEmbedWindow *view) {
    ed_sync_browser_theme((EditorState *)context, session, view);
}

bool ed_browser_action(EditorState *e, StrView action, StrView arg) {
    const int buffer_id = ed_cur_pane(e)->buffer_id;
    bool restart;
    const bool browser = editor_exec_browser_action(e, buffer_id, action, arg, exec_sync_theme, e, &restart);
    if (restart) ed_exec_app_restart(e, buffer_id);
    return browser;
}

bool ed_browser_url(EditorState *e, Str *url) {
    Str value = STR_INIT;
    const bool browser = editor_exec_browser_url(e, ed_cur_pane(e)->buffer_id, &value);
    if (browser) str_set(url, str_view(&value));
    str_free(&value);
    return browser;
}

static void exec_why_no_window(void *context, Str *why) {
    GuiEmbedBackend *backend = (GuiEmbedBackend *)context;
    if (backend) {
        // backend->WhyNoWindow(), assigned (str_set) as the C++ did.
        Str explanation = STR_INIT;
        gui_embed_backend_why_no_window(backend, &explanation);
        str_set(why, str_view(&explanation));
        str_free(&explanation);
    }
}

bool ed_exec_app_view_of(EditorState *e, int buffer_id, ExecAppView *out) {
    Str status = STR_INIT;
    const bool found =
        editor_exec_view(e, buffer_id, &out->shown, &out->focused, &status, exec_why_no_window, e->gui_backend_);
    if (found) str_set(&out->status, str_view(&status));
    str_free(&status);
    return found;
}

void ed_exec_app_place(EditorState *e, int buffer_id, const GuiEmbedRect *full, const GuiEmbedRect *clip) {
    editor_exec_place(e, buffer_id, *full, *clip);
}

GuiEmbedApp *ed_exec_app_of(EditorState *e, int buffer_id) {
    ExecAppSession *entry = ed_find_exec_app_session(e, buffer_id);
    return entry ? entry->app : NULL;
}

void ed_exec_app_focus(EditorState *e, int buffer_id) { editor_exec_focus(e, buffer_id); }

void ed_exec_app_restart(EditorState *e, int buffer_id) {
    const ExecAppSession *session = ed_find_exec_app_session(e, buffer_id);
    if (!session || !e->gui_backend_) return;
    GuiEmbedTheme theme = {0};
    if (session->web) theme = ed_browser_theme(e, session->web_theme);
    editor_exec_restart(e, buffer_id, e->gui_backend_, &theme, e->native_window_handle_, ed_reserved_embed_chord, e,
                        e->theme_epoch_);
}

void ed_exec_app_close(EditorState *e, int buffer_id) { editor_exec_close(e, buffer_id); }

int ed_exec_apps_waiting(EditorState *e) { return editor_exec_waiting(e); }

void ed_exec_apps_tick(EditorState *e, bool allow_unowned) {
    Str chord = STR_INIT;
    unsigned chord_mods = 0;
    editor_exec_tick(e, allow_unowned, ed_cur_pane(e)->buffer_id, exec_sync_theme, e, &chord, &chord_mods);
    // The chord may close a pane, so run it after traversal.
    if (chord.len) ed_run_reserved_chord(e, str_view(&chord), chord_mods);
    str_free(&chord);
}

void ed_exec_apps_end_frame(EditorState *e) { editor_exec_end_frame(e); }

static void exec_input_dispatch(void *context, EditorExecInputAction action) {
    EditorState *editor = (EditorState *)context;
    switch (action) {
        case EDITOR_EXEC_INPUT_COMMAND: ed_enter_command(editor); break;
        case EDITOR_EXEC_INPUT_WHICH_KEY: ed_trigger_which_key(editor); break;
        case EDITOR_EXEC_INPUT_RESTART: ed_exec_app_restart(editor, ed_cur_pane(editor)->buffer_id); break;
        case EDITOR_EXEC_INPUT_THEME: ed_browser_action(editor, SV_LIT("theme"), SV_LIT("")); break;
        case EDITOR_EXEC_INPUT_RELOAD: ed_browser_action(editor, SV_LIT("reload"), SV_LIT("")); break;
        case EDITOR_EXEC_INPUT_BACK: ed_browser_action(editor, SV_LIT("back"), SV_LIT("")); break;
        case EDITOR_EXEC_INPUT_FORWARD: ed_browser_action(editor, SV_LIT("forward"), SV_LIT("")); break;
        case EDITOR_EXEC_INPUT_ADDRESS: ed_browser_action(editor, SV_LIT("address"), SV_LIT("")); break;
    }
}

void ed_handle_exec_app_input(EditorState *e) {
    editor_exec_pane_input(e, ed_cur_pane(e)->buffer_id, (int)e->leader_key_, e->whichkey_bindings_.len != 0,
                           exec_input_dispatch, e);
}

// --- Windows mep draws itself (EmbeddedWindow::DrawnByMep) -------------------
// A program on a private display (gui_embed_xvfb.c) is shown only as the
// picture DrawPane / DrawMepmlGui draw, so mep is what gets its pointer and
// keys: they are passed on from here. The keyboard never leaves mep, which
// is what keeps mep's own chords (mod1 pane moves, tabs) mep's while a
// program "has" it.

bool ed_handle_embedded_pointer(EditorState *e, GfxVector2 wheel) {
    bool wheel_taken = false;
    const EditorMode m = e->mode_;
    const bool covered = m == EDITOR_MODE_PICKER || m == EDITOR_MODE_COMMAND || m == EDITOR_MODE_WHICH_KEY ||
                         m == EDITOR_MODE_PROMPT || m == EDITOR_MODE_CONFIRM;
    for (size_t i = 0; i < editor_exec_count(e); ++i) {
        ExecAppSession *session = editor_exec_at(e, i, NULL);
        if (session->app)
            wheel_taken |= editor_exec_feed_pointer(session->app, session->placed, &session->pointer, wheel, !wheel_taken,
                                                    covered);
    }
    // A document's block takes the wheel only while it has the keyboard:
    // otherwise the wheel scrolls the document past it.
    for (size_t i = 0; i < editor_mepml_gui_count(e); ++i) {
        EditorMepmlGuiRun *run = editor_mepml_gui_at(e, i);
        if (run->app)
            wheel_taken |= editor_exec_feed_pointer(run->app, run->placed, &run->pointer, wheel,
                                                    !wheel_taken && e->mepml_gui_focus_ == run->id, covered);
    }
    return wheel_taken;
}

void ed_release_drawn_app_keyboard(EditorState *e) {
    if (e->exec_app_focus_ >= 0) {
        GuiEmbedApp *app = ed_exec_app_of(e, e->exec_app_focus_);
        if (app) gui_embed_app_focus(app, false);
        e->exec_app_focus_ = -1;
    }
    if (e->mepml_gui_focus_ >= 0) {
        GuiEmbedApp *app = ed_mepml_gui_app_of(e, e->mepml_gui_focus_);
        if (app) gui_embed_app_focus(app, false);
        e->mepml_gui_focus_ = -1;
    }
}

bool ed_handle_embedded_keys(EditorState *e) {
    GuiEmbedApp *app = NULL;
    bool still_there = false;  // its pane (or document) is still the one being worked in
    if (e->exec_app_focus_ >= 0) {
        app = ed_exec_app_of(e, e->exec_app_focus_);
        still_there = ed_cur_pane(e)->buffer_id == e->exec_app_focus_;
    } else if (e->mepml_gui_focus_ >= 0) {
        app = ed_mepml_gui_app_of(e, e->mepml_gui_focus_);
        const EditorMepmlGuiRun *run = editor_mepml_gui_run(e, e->mepml_gui_focus_);
        still_there = run && run->buffer_id == ed_current_buffer_id(e);
    }
    if (!app || !gui_embed_app_drawn_by_mep(app)) return false;
    // Moved away (a mod1 pane move, a buffer switch): the keyboard stays
    // with mep.
    if (!still_there) {
        ed_release_drawn_app_keyboard(e);
        str_set(&e->status_message_, SV_LIT("Back in mep"));
        return false;
    }
    // Something of mep's own is up (a picker, the command line): its keys.
    if (e->mode_ != EDITOR_MODE_NORMAL && e->mode_ != EDITOR_MODE_EXEC_APP) return false;
    if (editor_exec_feed_keys(app)) {
        ed_release_drawn_app_keyboard(e);
        while (gfx_get_char_pressed() > 0) {
        }
        str_set(&e->status_message_, SV_LIT("Back in mep"));
    }
    return true;
}

// --- mep's own chords, kept from a program that has the keyboard -----------
// Where the windowing system hands a program the keys itself (a Mac app's
// own window), the backend keeps mep's mod1 chords from it and hands them
// back with the keyboard (EmbeddedWindow::TakeReservedChord): mod1+h moves
// to the pane on the left whether or not a program has the keyboard.

void ed_ensure_gui_backend(EditorState *e) {
    if (e->gui_backend_) return;
    e->gui_backend_ = gui_embed_create_backend(e->native_window_handle_);
    gui_embed_backend_set_reserved_chords(e->gui_backend_, ed_reserved_embed_chord, e);
}

// ChordMappingName (an anonymous-namespace helper of editor_exec.cpp).
static Str chord_mapping_name(unsigned mod1, StrView key, unsigned mods) {
    Str name = STR_INIT;
    editor_exec_chord_name(mod1, key, mods, &name);
    return name;
}

unsigned ed_mod1_bit(EditorState *e) {
    switch (e->mod1_) {
        case EDITOR_MOD1_ALT: return GUI_EMBED_MOD_ALT;
        case EDITOR_MOD1_CONTROL: return GUI_EMBED_MOD_CTRL;
        case EDITOR_MOD1_SHIFT: return GUI_EMBED_MOD_SHIFT;
        case EDITOR_MOD1_SUPER: return GUI_EMBED_MOD_SUPER;
    }
    return GUI_EMBED_MOD_ALT;
}

bool ed_is_reserved_chord(EditorState *e, StrView key, unsigned mods) {
    Str name = chord_mapping_name(ed_mod1_bit(e), key, mods);
    if (name.len == 0) {
        str_free(&name);
        return false;
    }
    const EditorMod1Mapping *mapping = editor_mod1_mapping(e, str_view(&name));
    str_free(&name);
    return mapping && !mapping->normal_only;
}

void ed_run_reserved_chord(EditorState *e, StrView key, unsigned mods) {
    Str name = chord_mapping_name(ed_mod1_bit(e), key, mods);
    const EditorMod1Mapping *mapping = editor_mod1_mapping(e, str_view(&name));
    str_free(&name);
    if (mapping && e->lua_) lua_env_call_ref(e->lua_, mapping->lua_ref);
}

bool lua_exec_browser_open(EditorState *editor, const char *target, Str *why) {
    Str reason = STR_INIT;
    if (ed_open_browser_in_place(editor, sv_from_cstr(target), &reason)) {
        str_free(&reason);
        return true;
    }
    str_set(why, str_view(&reason));
    str_free(&reason);
    return false;
}

bool lua_exec_browser_action(EditorState *editor, const char *action, const char *arg) {
    return ed_browser_action(editor, sv_from_cstr(action), sv_from_cstr(arg));
}

int lua_exec_current_buffer(const EditorState *editor) { return ed_current_buffer_id((EditorState *)editor); }
