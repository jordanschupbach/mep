#include "editor_exec_state.h"

#include "editor_state.h"
#include "base/mem.h"
#include "gfx/input.h"

// Frame processing and pointer dispatch visit sessions in ascending buffer order.
static size_t lower_bound(const EditorExecEntries *entries, int buffer_id) {
    size_t first = 0, end = entries->len;
    while (first < end) {
        size_t middle = first + (end - first) / 2;
        if (entries->items[middle].buffer_id < buffer_id) first = middle + 1;
        else end = middle;
    }
    return first;
}

ExecAppSession *editor_exec_find(const EditorState *editor, int buffer_id) {
    const EditorExecEntries *entries = &editor->exec_apps_;
    size_t index = lower_bound(entries, buffer_id);
    if (index >= entries->len || entries->items[index].buffer_id != buffer_id) return NULL;
    return entries->items[index].session;
}

ExecAppSession *editor_exec_at(const EditorState *editor, size_t index, int *buffer_id) {
    const EditorExecEntries *entries = &editor->exec_apps_;
    if (index >= entries->len) return NULL;
    if (buffer_id) *buffer_id = entries->items[index].buffer_id;
    return entries->items[index].session;
}

size_t editor_exec_count(const EditorState *editor) {
    return editor->exec_apps_.len;
}

void editor_exec_store(EditorState *editor, int buffer_id, ExecAppSession *session) {
    EditorExecEntries *entries = &editor->exec_apps_;
    size_t index = lower_bound(entries, buffer_id);
    if (index < entries->len && entries->items[index].buffer_id == buffer_id) {
        editor_exec_session_free(entries->items[index].session);
        entries->items[index].session = session;
        return;
    }
    array_insert(entries, index, ((EditorExecEntry){buffer_id, session}));
}

ExecAppSession *editor_exec_remove(EditorState *editor, int buffer_id) {
    EditorExecEntries *entries = &editor->exec_apps_;
    size_t index = lower_bound(entries, buffer_id);
    if (index >= entries->len || entries->items[index].buffer_id != buffer_id) return NULL;
    ExecAppSession *session = entries->items[index].session;
    array_remove(entries, index);
    return session;
}

void editor_exec_free_all(EditorState *editor) {
    EditorExecEntries *entries = &editor->exec_apps_;
    for (size_t i = 0; i < entries->len; ++i) editor_exec_session_free(entries->items[i].session);
    array_free(entries);
    EditorExecCloseQueue *queue = &editor->exec_apps_closing_;
    for (size_t i = 0; i < queue->len; ++i) {
        EditorExecClosing *closing = &queue->items[i];
        gui_embed_app_free(closing->app);
    }
    array_free(queue);
}

ExecAppSession *editor_exec_session_new(void) {
    ExecAppSession *session = xcalloc(1, sizeof *session);
    session->focus_when_shown = true;
    session->web_theme = true;
    session->web_theme_epoch = -1;
    session->pointer.x = session->pointer.y = -1;
    return session;
}

bool editor_exec_prepare_command(ExecAppSession *session, GuiEmbedBackend *backend,
                                 StrView line, StrView cwd, Str *error) {
    str_set(&session->label, line);
    str_set(&session->cwd, cwd);
    str_clear(&session->handoff_exe);
    StrList *args = &session->argv;
    if (!gui_embed_split_command_line(line, args)) {
        // Use exec so the shell's PID becomes the program's PID.
        Str script = STR_INIT;
        str_set(&script, SV_LIT("exec "));
        str_append(&script, line);
        strlist_push_cstr(args, "/bin/sh");
        strlist_push_cstr(args, "-c");
        strlist_push(args, str_view(&script));
        str_free(&script);
        return true;
    }

    StrView name = str_view(&args->items[0]);
    Str *exe = &session->handoff_exe;
    gui_embed_find_program(name, exe);
    if (!exe->len) {
        // A display name may span the entire command line.
        gui_embed_backend_resolve_application(backend, line, exe);
        if (exe->len) {
            strlist_free(args);
            strlist_push(args, str_view(exe));
            return true;
        }
        gui_embed_backend_resolve_application(backend, name, exe);
    }
    if (!exe->len) {
        str_set(error, SV_LIT("E-exec: no program or application named "));
        str_append(error, name);
        return false;
    }
    str_set(&args->items[0], str_view(exe));
    return true;
}

void editor_exec_session_free(ExecAppSession *session) {
    if (!session) return;
    gui_embed_app_free(session->app);
    str_free(&session->label);
    str_free(&session->handoff_exe);
    str_free(&session->cwd);
    str_free(&session->web_url);
    strlist_free(&session->argv);
    free(session);
}

bool editor_exec_start_program(ExecAppSession *session, GuiEmbedBackend *backend, Str *error) {
    GuiEmbedApp *app = gui_embed_app_new(backend);
    gui_embed_app_set_snapshots(app, false);
    if (session->handoff_exe.len) gui_embed_app_set_handoff(app, str_view(&session->handoff_exe));
    const char **argv = xcalloc(session->argv.len, sizeof(*argv));
    for (size_t i = 0; i < session->argv.len; ++i) argv[i] = str_cstr(&session->argv.items[i]);
    const bool started = gui_embed_app_start(app, argv, session->argv.len, str_cstr(&session->cwd), error);
    free(argv);
    if (!started) {
        gui_embed_app_free(app);
        return false;
    }
    gui_embed_app_free(session->app);
    session->app = app;
    return true;
}

bool editor_exec_start_browser(ExecAppSession *session, GuiEmbedBackend *backend, void *window,
                               GuiEmbedChordFn reserved, void *context, const GuiEmbedTheme *theme,
                               int theme_epoch, Str *error) {
    GuiEmbedWindow *view = gui_embed_create_web_view(backend, window, reserved, context, error);
    if (!view) return false;
    session->web_theme_epoch = session->web_theme ? theme_epoch : -2;
    gui_embed_web_view_set_theme(view, theme);
    if (session->web_url.len) gui_embed_web_view_load(view, str_view(&session->web_url));
    else gui_embed_web_view_edit_address(view);

    GuiEmbedApp *app = gui_embed_app_new(backend);
    gui_embed_app_set_snapshots(app, false);
    gui_embed_app_set_pointer_through(app, true);
    gui_embed_app_start_window(app, view);
    gui_embed_app_free(session->app);
    session->app = app;
    session->focus_when_shown = session->web_url.len != 0;
    return true;
}

void editor_exec_close(EditorState *editor, int buffer_id) {
    ExecAppSession *session = editor_exec_remove(editor, buffer_id);
    if (!session) return;
    if (editor->exec_app_focus_ == buffer_id) editor->exec_app_focus_ = -1;
    GuiEmbedApp *app = session->app;
    if (app && gui_embed_app_state(app) != GUI_EMBED_APP_EXITED) {
        // Give the application time to handle its close request.
        gui_embed_app_stop(app);
        array_push(&editor->exec_apps_closing_, ((EditorExecClosing){app, editor->now_ + 5.0}));
        session->app = NULL;
    }
    editor_exec_session_free(session);
}

size_t editor_exec_closing_count(const EditorState *editor) {
    return editor->exec_apps_closing_.len;
}

void editor_exec_tick_closing(EditorState *editor, double now) {
    EditorExecCloseQueue *queue = &editor->exec_apps_closing_;
    size_t keep = 0;
    for (size_t i = 0; i < queue->len; ++i) {
        EditorExecClosing closing = queue->items[i];
        gui_embed_app_tick(closing.app, now, false);
        if (gui_embed_app_state(closing.app) == GUI_EMBED_APP_EXITED) {
            gui_embed_app_free(closing.app);
        } else if (now >= closing.deadline) {
            gui_embed_app_stop(closing.app);
            gui_embed_app_free(closing.app);
        } else {
            queue->items[keep++] = closing;
        }
    }
    queue->len = keep;
}

void editor_exec_end_closing_frame(EditorState *editor) {
    EditorExecCloseQueue *queue = &editor->exec_apps_closing_;
    for (size_t i = 0; i < queue->len; ++i) {
        EditorExecClosing *closing = &queue->items[i];
        gui_embed_app_end_frame(closing->app);
    }
}

static bool contains(GuiEmbedRect rect, GfxVector2 point) {
    return point.x >= (float)rect.x && point.y >= (float)rect.y &&
           point.x < (float)(rect.x + rect.w) && point.y < (float)(rect.y + rect.h);
}

static int pointer_offset(int position, int origin, int size) {
    const int offset = position - origin;
    if (offset <= 0 || size <= 1) return 0;
    return offset < size ? offset : size - 1;
}

static void send_wheel_notches(GuiEmbedApp *app, float *accumulator, float movement,
                              int up, int down) {
    *accumulator += movement;
    for (; *accumulator >= 1.0f; *accumulator -= 1.0f) {
        gui_embed_app_pointer_button(app, up, true);
        gui_embed_app_pointer_button(app, up, false);
    }
    for (; *accumulator <= -1.0f; *accumulator += 1.0f) {
        gui_embed_app_pointer_button(app, down, true);
        gui_embed_app_pointer_button(app, down, false);
    }
}

bool editor_exec_feed_pointer(GuiEmbedApp *app, GuiEmbedRect full, EditorEmbeddedPointer *p,
                              GfxVector2 wheel, bool wheel_ok, bool covered) {
    if (!gui_embed_app_drawn_by_mep(app) || !p->visible) {
        p->held = 0;
        return false;
    }
    const GfxVector2 mouse = gfx_get_mouse_position();
    const bool inside = contains(full, mouse) && contains(p->clip, mouse);
    // A drag stays with the window until its button is released.
    if (!inside && p->held == 0) return false;
    const int x = pointer_offset((int)mouse.x, full.x, full.w);
    const int y = pointer_offset((int)mouse.y, full.y, full.h);
    if (x != p->x || y != p->y) {
        gui_embed_app_pointer_move(app, x, y);
        p->x = x;
        p->y = y;
    }
    static const GfxMouseButton buttons[] = {
        GFX_MOUSE_BUTTON_LEFT, GFX_MOUSE_BUTTON_MIDDLE, GFX_MOUSE_BUTTON_RIGHT,
    };
    for (int n = 1; n <= 3; ++n) {
        const GfxMouseButton button = buttons[n - 1];
        const int bit = 1 << n;
        if (inside && !covered && gfx_is_mouse_button_pressed(button)) {
            gui_embed_app_pointer_button(app, n, true);
            p->held |= bit;
        }
        if ((p->held & bit) && !gfx_is_mouse_button_down(button)) {
            gui_embed_app_pointer_button(app, n, false);
            p->held &= ~bit;
        }
    }
    if (!inside || covered || !wheel_ok || (wheel.x == 0.0f && wheel.y == 0.0f)) return false;
    // Fractional trackpad steps accumulate into whole notches.
    send_wheel_notches(app, &p->wheel_y, wheel.y, 4, 5);
    send_wheel_notches(app, &p->wheel_x, wheel.x, 6, 7);
    return true;
}

// The X11 keysym of a key mep reads as a key rather than as text (0: none).
static unsigned keysym_of(GfxKey key) {
    if (key >= GFX_KEY_A && key <= GFX_KEY_Z) return (unsigned)'a' + (unsigned)(key - GFX_KEY_A);
    if (key >= GFX_KEY_ZERO && key <= GFX_KEY_NINE) return (unsigned)'0' + (unsigned)(key - GFX_KEY_ZERO);
    switch (key) {
        case GFX_KEY_ESCAPE: return 0xff1b;
        case GFX_KEY_ENTER: return 0xff0d;
        case GFX_KEY_KP_ENTER: return 0xff8d;
        case GFX_KEY_BACKSPACE: return 0xff08;
        case GFX_KEY_TAB: return 0xff09;
        case GFX_KEY_DELETE: return 0xffff;
        case GFX_KEY_INSERT: return 0xff63;
        case GFX_KEY_HOME: return 0xff50;
        case GFX_KEY_END: return 0xff57;
        case GFX_KEY_PAGE_UP: return 0xff55;
        case GFX_KEY_PAGE_DOWN: return 0xff56;
        case GFX_KEY_LEFT: return 0xff51;
        case GFX_KEY_UP: return 0xff52;
        case GFX_KEY_RIGHT: return 0xff53;
        case GFX_KEY_DOWN: return 0xff54;
        case GFX_KEY_SPACE: return ' ';
        case GFX_KEY_MINUS: return '-';
        case GFX_KEY_EQUAL: return '=';
        case GFX_KEY_LEFT_BRACKET: return '[';
        case GFX_KEY_RIGHT_BRACKET: return ']';
        case GFX_KEY_BACKSLASH: return '\\';
        default: return 0;
    }
}

// Keys that are never text: always passed on as keys (letters, digits and
// the like only with a modifier -- plain, they come as text).
static bool never_text(GfxKey key) {
    switch (key) {
        case GFX_KEY_ESCAPE: case GFX_KEY_ENTER: case GFX_KEY_KP_ENTER: case GFX_KEY_BACKSPACE: case GFX_KEY_TAB: case GFX_KEY_DELETE: case GFX_KEY_INSERT:
        case GFX_KEY_HOME: case GFX_KEY_END: case GFX_KEY_PAGE_UP: case GFX_KEY_PAGE_DOWN: case GFX_KEY_LEFT: case GFX_KEY_UP: case GFX_KEY_RIGHT: case GFX_KEY_DOWN:
            return true;
        default: return false;
    }
}

bool editor_exec_feed_keys(GuiEmbedApp *app) {
    const bool ctrl = gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
    const bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    const bool alt = gfx_is_key_down(GFX_KEY_LEFT_ALT) || gfx_is_key_down(GFX_KEY_RIGHT_ALT);
    const bool super = gfx_is_key_down(GFX_KEY_LEFT_SUPER) || gfx_is_key_down(GFX_KEY_RIGHT_SUPER);
    const unsigned mods = (shift ? (unsigned)GUI_EMBED_MOD_SHIFT : 0u) | (ctrl ? (unsigned)GUI_EMBED_MOD_CTRL : 0u) |
                          (alt ? (unsigned)GUI_EMBED_MOD_ALT : 0u) | (super ? (unsigned)GUI_EMBED_MOD_SUPER : 0u);
    const bool chord = ctrl || alt || super;
    for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
        if (ctrl && key == GFX_KEY_BACKSLASH) {
            return true;
        }
        if (!never_text(key) && !chord) continue;  // (comes as text, below)
        const unsigned sym = keysym_of(key);
        if (sym) gui_embed_app_key(app, sym, mods);
    }
    // Held keys that are never text repeat here (text repeats by itself).
    // Only a genuine repeat: IsKeyPressedRepeat is also true on the press
    // the loop above already passed on.
    static const GfxKey repeating[] = {
        GFX_KEY_BACKSPACE, GFX_KEY_DELETE, GFX_KEY_LEFT, GFX_KEY_RIGHT,
        GFX_KEY_UP, GFX_KEY_DOWN, GFX_KEY_PAGE_UP, GFX_KEY_PAGE_DOWN,
    };
    for (size_t i = 0; i < sizeof(repeating) / sizeof(repeating[0]); ++i) {
        const GfxKey key = repeating[i];
        if (gfx_is_key_pressed_repeat(key) && !gfx_is_key_pressed(key))
            gui_embed_app_key(app, keysym_of(key), mods);
    }
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        // A chord was passed on as its key; Tab as a key already.
        if (chord || cp == '\t') continue;
        gui_embed_app_text(app, (uint32_t)cp);
    }
    return false;
}

int editor_exec_waiting(const EditorState *editor) {
    int waiting = 0;
    for (size_t i = 0; i < editor->exec_apps_.len; ++i) {
        const GuiEmbedApp *app = editor->exec_apps_.items[i].session->app;
        if (app && gui_embed_app_state(app) == GUI_EMBED_APP_STARTING) ++waiting;
    }
    return waiting;
}

static bool reclaim_keyboard(GuiEmbedApp *app, GuiEmbedRect rect) {
    if (gui_embed_app_take_focus_lost(app) || !gui_embed_app_focused(app)) return true;
    if (!(gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT) ||
          gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT) ||
          gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE))) return false;
    const GfxVector2 mouse = gfx_get_mouse_position();
    if (mouse.x < (float)rect.x || mouse.y < (float)rect.y ||
        mouse.x >= (float)(rect.x + rect.w) || mouse.y >= (float)(rect.y + rect.h)) {
        gui_embed_app_focus(app, false);
        return true;
    }
    return false;
}

void editor_exec_tick(EditorState *editor, bool allow_unowned, int active_buffer,
                      void (*sync_theme)(void *, ExecAppSession *, GuiEmbedWindow *), void *context,
                      Str *chord, unsigned *chord_mods) {
    editor_exec_tick_closing(editor, editor->now_);
    Str *status = &editor->status_message_;
    for (size_t i = 0; i < editor->exec_apps_.len; ++i) {
        const EditorExecEntry *entry = &editor->exec_apps_.items[i];
        ExecAppSession *session = entry->session;
        const int buffer_id = entry->buffer_id;
        GuiEmbedApp *app = session->app;
        if (!app) continue;
        const GuiEmbedAppState before = gui_embed_app_state(app);
        gui_embed_app_tick(app, editor->now_, allow_unowned);
        const GuiEmbedAppState state = gui_embed_app_state(app);
        if (session->web) {
            StrView title = str_view(gui_embed_app_title(app));
            str_set(&session->label, title.len ? title : SV_LIT("Browser"));
            GuiEmbedWindow *view = editor_exec_browser_view(session);
            if (view) {
                Str url = STR_INIT;
                gui_embed_web_view_url(view, &url);
                if (url.len) str_set(&session->web_url, str_view(&url));
                str_free(&url);
                sync_theme(context, session, view);
            }
        }
        if (state == GUI_EMBED_APP_SHOWN && session->focus_when_shown) {
            session->focus_when_shown = false;
            if (active_buffer == buffer_id && gui_embed_app_focus(app, true)) {
                editor->exec_app_focus_ = buffer_id;
                str_set(status, str_view(&session->label));
                str_append_cstr(status, " has the keyboard -- Ctrl-\\ (or a click outside it) returns to mep");
            }
        }
        if (gui_embed_app_take_focus_gained(app)) {
            editor->exec_app_focus_ = buffer_id;
            str_set(status, session->web
                ? SV_LIT("The page has the keyboard: Ctrl-\\ or a click outside it comes back to mep")
                : SV_LIT("The program has the keyboard: Ctrl-\\ or a click outside its window comes back"));
        }
        if (editor->exec_app_focus_ == buffer_id && reclaim_keyboard(app, session->placed)) {
            editor->exec_app_focus_ = -1;
            str_set(status, SV_LIT("Back in mep"));
            gui_embed_app_take_reserved_chord(app, chord, chord_mods);
        }
        if (state == GUI_EMBED_APP_EXITED && before != GUI_EMBED_APP_EXITED) {
            if (editor->exec_app_focus_ == buffer_id) editor->exec_app_focus_ = -1;
            str_set(status, str_view(&session->label));
            str_append_cstr(status, " has closed");
        }
    }
}

void editor_exec_end_frame(EditorState *editor) {
    for (size_t i = 0; i < editor->exec_apps_.len; ++i) {
        const EditorExecEntry *entry = &editor->exec_apps_.items[i];
        ExecAppSession *session = entry->session;
        session->pointer.visible = session->pointer.placed_now;
        session->pointer.placed_now = false;
        GuiEmbedApp *app = session->app;
        if (!app) continue;
        gui_embed_app_end_frame(app);
        if (editor->exec_app_focus_ == entry->buffer_id && gui_embed_app_take_focus_lost(app)) {
            editor->exec_app_focus_ = -1;
            str_set(&editor->status_message_, SV_LIT("Back in mep"));
        }
    }
    editor_exec_end_closing_frame(editor);
}

void editor_exec_place(EditorState *editor, int buffer_id, GuiEmbedRect full, GuiEmbedRect clip) {
    ExecAppSession *session = editor_exec_find(editor, buffer_id);
    if (!session || !session->app) return;
    // A browser view sits above the editor and must step aside for popups.
    if (session->web && (editor->mode_ == EDITOR_MODE_PICKER || editor->mode_ == EDITOR_MODE_WHICH_KEY)) return;
    session->placed = full;
    session->pointer.clip = clip;
    session->pointer.placed_now = true;
    gui_embed_app_place(session->app, full, clip);
}

void editor_exec_focus(EditorState *editor, int buffer_id) {
    ExecAppSession *session = editor_exec_find(editor, buffer_id);
    if (!session || !session->app) return;
    GuiEmbedApp *app = session->app;
    Str *status = &editor->status_message_;
    if (gui_embed_app_state(app) != GUI_EMBED_APP_SHOWN || !gui_embed_app_focus(app, true)) {
        str_set(status, SV_LIT("Its window is not showing yet"));
        return;
    }
    editor->exec_app_focus_ = buffer_id;
    StrView title = str_view(gui_embed_app_title(app));
    str_set(status, SV_LIT("Typing into "));
    str_append(status, title.len ? title : str_view(&session->label));
    str_append_cstr(status, " -- Ctrl-\\ (or a click outside it) returns to mep");
}

GuiEmbedWindow *editor_exec_browser_view(const ExecAppSession *session) {
    if (!session || !session->web || !session->app) return NULL;
    GuiEmbedWindow *view = gui_embed_app_window(session->app);
    return gui_embed_window_is_web_view(view) ? view : NULL;
}

bool editor_exec_browser_url(const EditorState *editor, int buffer_id, Str *url) {
    const ExecAppSession *session = editor_exec_find(editor, buffer_id);
    if (!session || !session->web) return false;
    GuiEmbedWindow *view = editor_exec_browser_view(session);
    if (view) gui_embed_web_view_url(view, url);
    else str_set(url, str_view(&session->web_url));
    return true;
}

static StrView trim_command_arg(StrView arg) {
    while (arg.len && (arg.ptr[0] == ' ' || arg.ptr[0] == '\t' || arg.ptr[0] == '\n')) {
        ++arg.ptr;
        --arg.len;
    }
    while (arg.len) {
        const char c = arg.ptr[arg.len - 1];
        if (c != ' ' && c != '\t' && c != '\n') break;
        --arg.len;
    }
    return arg;
}

bool editor_exec_browser_action(EditorState *editor, int buffer_id, StrView action, StrView arg,
                                void (*sync_theme)(void *, ExecAppSession *, GuiEmbedWindow *),
                                void *context, bool *restart) {
    *restart = false;
    ExecAppSession *session = editor_exec_find(editor, buffer_id);
    if (!session || !session->web) return false;
    GuiEmbedWindow *view = editor_exec_browser_view(session);
    StrView trimmed = trim_command_arg(arg);
    const bool go = sv_eq_cstr(action, "go");
    const bool reload = sv_eq_cstr(action, "reload");
    if (sv_eq_cstr(action, "theme")) {
        if (sv_eq_cstr(trimmed, "on")) session->web_theme = true;
        else if (sv_eq_cstr(trimmed, "off")) session->web_theme = false;
        else session->web_theme = !session->web_theme;
        if (view) {
            sync_theme(context, session, view);
            str_set(&editor->status_message_, session->web_theme ? SV_LIT("Browser: theme colours")
                                                                : SV_LIT("Browser: the page's own colours"));
        }
    } else if (!view) {
        if (go && trimmed.len) str_set(&session->web_url, trimmed);
        *restart = go || reload;
    } else if (sv_eq_cstr(action, "back")) {
        gui_embed_web_view_back(view);
    } else if (sv_eq_cstr(action, "forward")) {
        gui_embed_web_view_forward(view);
    } else if (reload) {
        gui_embed_web_view_reload(view);
    } else if (sv_eq_cstr(action, "address") || (go && !trimmed.len)) {
        gui_embed_web_view_edit_address(view);
        if (gui_embed_app_focus(session->app, true)) editor->exec_app_focus_ = buffer_id;
    } else if (go) {
        gui_embed_web_view_load(view, arg);
    }
    return true;
}

bool editor_exec_view(const EditorState *editor, int buffer_id, bool *shown, bool *focused,
                      Str *status, void (*why_no_window)(void *, Str *), void *context) {
    const ExecAppSession *session = editor_exec_find(editor, buffer_id);
    if (!session) return false;
    const GuiEmbedApp *app = session->app;
    const StrView label = str_view(&session->label);
    *shown = false;
    *focused = editor->exec_app_focus_ == buffer_id;
    if (!app) {
        str_set(status, label);
        str_append_cstr(status, " is not running -- r starts it, :bd closes this pane");
        return true;
    }
    switch (gui_embed_app_state(app)) {
        case GUI_EMBED_APP_STARTING:
            str_set(status, SV_LIT("starting "));
            str_append(status, label);
            str_append_cstr(status, " ...");
            break;
        case GUI_EMBED_APP_NO_WINDOW: {
            Str why = STR_INIT;
            why_no_window(context, &why);
            str_set(status, label);
            str_append_cstr(status, " is running but has not opened a window");
            if (why.len) {
                str_append_cstr(status, " (");
                str_append(status, str_view(&why));
                str_push(status, ')');
            }
            str_append_cstr(status, " -- :bd stops it");
            str_free(&why);
            break;
        }
        case GUI_EMBED_APP_SHOWN:
            *shown = true;
            str_clear(status);
            break;
        case GUI_EMBED_APP_EXITED: {
            const int code = gui_embed_app_exit_code(app);
            if (session->web) {
                str_set(status, SV_LIT("This page was closed -- r opens it again, :bd closes this pane"));
            } else if (gui_embed_app_handed_off(app) || code == 0) {
                str_set(status, label);
                str_append_cstr(status, " has closed -- r starts it again, :bd closes this pane");
            } else {
                const StrList *error = gui_embed_app_stderr(app);
                str_set(status, label);
                str_appendf(status, " ended (exit %d)", code);
                if (error->len) {
                    str_append_cstr(status, ": ");
                    str_append(status, str_view(&error->items[error->len - 1]));
                }
                str_append_cstr(status, " -- r starts it again");
            }
            break;
        }
    }
    return true;
}

ExecAppSession *editor_exec_open_program(EditorState *editor, StrView args, StrView cwd,
                                       GuiEmbedBackend *(*get_backend)(void *), void *context) {
    StrView line = trim_command_arg(args);
    Str *status = &editor->status_message_;
    if (!line.len) {
        str_set(status, SV_LIT("Usage: :exec <program> [arguments] -- e.g. :exec firefox"));
        return NULL;
    }
    GuiEmbedBackend *backend = get_backend(context);
    Str error = STR_INIT;
    if (!gui_embed_backend_usable(backend, &error)) {
        str_set(status, SV_LIT("Cannot show a program's window here: "));
        str_append(status, str_view(&error));
        str_free(&error);
        return NULL;
    }
    ExecAppSession *session = editor_exec_session_new();
    const bool started = editor_exec_prepare_command(session, backend, line, cwd, &error) &&
                         editor_exec_start_program(session, backend, &error);
    if (!started) {
        str_set(status, str_view(&error));
        editor_exec_session_free(session);
        session = NULL;
    }
    str_free(&error);
    return session;
}

ExecAppSession *editor_exec_open_browser(EditorState *editor, StrView target, StrView cwd,
                                       GuiEmbedBackend *backend, void *window, GuiEmbedChordFn reserved,
                                       void *context, const GuiEmbedTheme *theme, int theme_epoch, Str *reason) {
    ExecAppSession *session = editor_exec_session_new();
    session->web = true;
    str_set(&session->label, SV_LIT("Browser"));
    str_set(&session->web_url, trim_command_arg(target));
    str_set(&session->cwd, cwd);
    if (editor_exec_start_browser(session, backend, window, reserved, context, theme, theme_epoch, reason))
        return session;
    str_set(&editor->status_message_, SV_LIT("E-Browser: "));
    str_append(&editor->status_message_, str_view(reason));
    editor_exec_session_free(session);
    return NULL;
}

void editor_exec_restart(EditorState *editor, int buffer_id, GuiEmbedBackend *backend,
                         const GuiEmbedTheme *theme, void *window, GuiEmbedChordFn reserved, void *context,
                         int theme_epoch) {
    ExecAppSession *session = editor_exec_find(editor, buffer_id);
    if (!session || !backend) return;
    Str *status = &editor->status_message_;
    if (session->app && gui_embed_app_state(session->app) != GUI_EMBED_APP_EXITED) {
        str_set(status, str_view(&session->label));
        str_append_cstr(status, " is still running");
        return;
    }
    Str error = STR_INIT;
    if (session->web) {
        if (!editor_exec_start_browser(session, backend, window, reserved, context, theme, theme_epoch, &error)) {
            str_set(status, SV_LIT("E-Browser: "));
            str_append(status, str_view(&error));
        }
    } else if (editor_exec_start_program(session, backend, &error)) {
        session->focus_when_shown = true;
        str_set(status, SV_LIT("Starting "));
        str_append(status, str_view(&session->label));
    } else {
        str_set(status, str_view(&error));
    }
    str_free(&error);
}

void editor_exec_pane_input(EditorState *editor, int buffer_id, int leader, bool has_which_key,
                            void (*dispatch)(void *, EditorExecInputAction), void *context) {
    if (!editor_exec_find(editor, buffer_id)) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    if (gfx_is_key_pressed(GFX_KEY_ENTER)) editor_exec_focus(editor, buffer_id);
    const bool ctrl = gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
    if (ctrl && gfx_is_key_pressed(GFX_KEY_R) && editor_exec_browser_view(editor_exec_find(editor, buffer_id)))
        dispatch(context, EDITOR_EXEC_INPUT_THEME);
    for (int cp = gfx_get_char_pressed(); cp > 0; cp = gfx_get_char_pressed()) {
        if (cp == ':') {
            dispatch(context, EDITOR_EXEC_INPUT_COMMAND);
            return;
        }
        if (cp == leader && has_which_key) {
            dispatch(context, EDITOR_EXEC_INPUT_WHICH_KEY);
            return;
        }
        if (cp == 'i' || cp == 'a') {
            editor_exec_focus(editor, buffer_id);
            continue;
        }
        const bool browser = editor_exec_browser_view(editor_exec_find(editor, buffer_id)) != NULL;
        if (cp == 'r') dispatch(context, browser ? EDITOR_EXEC_INPUT_RELOAD : EDITOR_EXEC_INPUT_RESTART);
        else if (browser && cp == 'H') dispatch(context, EDITOR_EXEC_INPUT_BACK);
        else if (browser && cp == 'L') dispatch(context, EDITOR_EXEC_INPUT_FORWARD);
        else if (browser && cp == 'o') dispatch(context, EDITOR_EXEC_INPUT_ADDRESS);
    }
}

void editor_exec_chord_name(unsigned mod1, StrView key, unsigned mods, Str *name) {
    str_clear(name);
    if (!(mods & mod1)) return;
    if (mod1 != GUI_EMBED_MOD_CTRL && (mods & GUI_EMBED_MOD_CTRL)) str_append_cstr(name, "C-");
    if (mod1 != GUI_EMBED_MOD_SHIFT && (mods & GUI_EMBED_MOD_SHIFT)) str_append_cstr(name, "S-");
    str_append(name, key);
}
