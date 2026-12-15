#ifndef MEP_EDITOR_EXEC_STATE_H
#define MEP_EDITOR_EXEC_STATE_H

#include "base/array.h"
#include "base/defaults.h"
#include "gui_embed.h"
#include "gfx/types.h"
#include <stdbool.h>

struct EditorState;

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_EXEC_FIELD(cxx, c) cxx
#else
#define MEP_EXEC_FIELD(cxx, c) c
#endif

typedef struct EditorEmbeddedPointer {
    MEP_EXEC_FIELD(mep::gui_embed::Rect, GuiEmbedRect) clip;
    bool placed_now MEP_DEFAULT(false);
    bool visible MEP_DEFAULT(false);
    int x MEP_DEFAULT(-1), y MEP_DEFAULT(-1);
    int held MEP_DEFAULT(0);
    float wheel_x MEP_DEFAULT(0.0f), wheel_y MEP_DEFAULT(0.0f);
} EditorEmbeddedPointer;

typedef struct ExecAppSession {
    GuiEmbedApp *app;
    MEP_EXEC_FIELD(mep_cxx::StrField, Str) label, handoff_exe, cwd, web_url;
    MEP_EXEC_FIELD(mep_cxx::StrListField, StrList) argv;
    MEP_EXEC_FIELD(mep::gui_embed::Rect, GuiEmbedRect) placed;
    EditorEmbeddedPointer pointer;
    bool focus_when_shown;
    bool web, web_theme;
    int web_theme_epoch;
} ExecAppSession;

#undef MEP_EXEC_FIELD

typedef struct EditorExecEntry {
    int buffer_id;
    ExecAppSession *session;
} EditorExecEntry;

typedef ARRAY(EditorExecEntry) EditorExecEntries;

typedef struct EditorExecClosing {
    GuiEmbedApp *app;
    double deadline;
} EditorExecClosing;

typedef ARRAY(EditorExecClosing) EditorExecCloseQueue;

typedef enum EditorExecInputAction {
    EDITOR_EXEC_INPUT_COMMAND, EDITOR_EXEC_INPUT_WHICH_KEY, EDITOR_EXEC_INPUT_RESTART,
    EDITOR_EXEC_INPUT_THEME, EDITOR_EXEC_INPUT_RELOAD, EDITOR_EXEC_INPUT_BACK,
    EDITOR_EXEC_INPUT_FORWARD, EDITOR_EXEC_INPUT_ADDRESS,
} EditorExecInputAction;

#ifdef __cplusplus
extern "C" {
#endif

ExecAppSession *editor_exec_find(const struct EditorState *editor, int buffer_id);
ExecAppSession *editor_exec_at(const struct EditorState *editor, size_t index, int *buffer_id);
size_t editor_exec_count(const struct EditorState *editor);
void editor_exec_store(struct EditorState *editor, int buffer_id, ExecAppSession *session);
ExecAppSession *editor_exec_remove(struct EditorState *editor, int buffer_id);
void editor_exec_free_all(struct EditorState *editor);
ExecAppSession *editor_exec_session_new(void);
bool editor_exec_prepare_command(ExecAppSession *session, GuiEmbedBackend *backend,
                                 StrView line, StrView cwd, Str *error);
void editor_exec_session_free(ExecAppSession *session);
bool editor_exec_start_program(ExecAppSession *session, GuiEmbedBackend *backend, Str *error);
bool editor_exec_start_browser(ExecAppSession *session, GuiEmbedBackend *backend, void *window,
                               GuiEmbedChordFn reserved, void *context, const GuiEmbedTheme *theme,
                               int theme_epoch, Str *error);
void editor_exec_close(struct EditorState *editor, int buffer_id);
ExecAppSession *editor_exec_open_program(struct EditorState *editor, StrView args, StrView cwd,
                                       GuiEmbedBackend *(*get_backend)(void *), void *context);
ExecAppSession *editor_exec_open_browser(struct EditorState *editor, StrView target, StrView cwd,
                                       GuiEmbedBackend *backend, void *window, GuiEmbedChordFn reserved,
                                       void *context, const GuiEmbedTheme *theme, int theme_epoch, Str *reason);
void editor_exec_restart(struct EditorState *editor, int buffer_id, GuiEmbedBackend *backend,
                         const GuiEmbedTheme *theme, void *window, GuiEmbedChordFn reserved, void *context,
                         int theme_epoch);
void editor_exec_pane_input(struct EditorState *editor, int buffer_id, int leader, bool has_which_key,
                            void (*dispatch)(void *, EditorExecInputAction), void *context);
void editor_exec_chord_name(unsigned mod1, StrView key, unsigned mods, Str *name);
size_t editor_exec_closing_count(const struct EditorState *editor);
void editor_exec_tick_closing(struct EditorState *editor, double now);
void editor_exec_end_closing_frame(struct EditorState *editor);
void editor_exec_place(struct EditorState *editor, int buffer_id, GuiEmbedRect full, GuiEmbedRect clip);
void editor_exec_focus(struct EditorState *editor, int buffer_id);
GuiEmbedWindow *editor_exec_browser_view(const ExecAppSession *session);
bool editor_exec_browser_url(const struct EditorState *editor, int buffer_id, Str *url);
bool editor_exec_browser_action(struct EditorState *editor, int buffer_id, StrView action, StrView arg,
                                void (*sync_theme)(void *, ExecAppSession *, GuiEmbedWindow *),
                                void *context, bool *restart);
bool editor_exec_view(const struct EditorState *editor, int buffer_id, bool *shown, bool *focused,
                      Str *status, void (*why_no_window)(void *, Str *), void *context);
int editor_exec_waiting(const struct EditorState *editor);
void editor_exec_tick(struct EditorState *editor, bool allow_unowned, int active_buffer,
                      void (*sync_theme)(void *, ExecAppSession *, GuiEmbedWindow *), void *context,
                      Str *chord, unsigned *chord_mods);
void editor_exec_end_frame(struct EditorState *editor);
bool editor_exec_feed_pointer(GuiEmbedApp *app, GuiEmbedRect full, EditorEmbeddedPointer *pointer,
                              GfxVector2 wheel, bool wheel_ok, bool covered);

// Returns true when Ctrl-backslash requests that the editor take focus.
bool editor_exec_feed_keys(GuiEmbedApp *app);

#ifdef __cplusplus
}
#endif
#endif
