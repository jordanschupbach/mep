#ifndef MEP_EDITOR_PRES_H
#define MEP_EDITOR_PRES_H

// The presentation editor's session (one per open .pptx/.odp) and its
// model-side operations: slides and shapes, formatting, typing, undo, and
// the PresNormal / PresInsert keyboard handling. Sessions are boxed in
// EditorState::presdocs_ (an IntMap of PresSession *, keyed by buffer id)
// so pointers to them stay valid across inserts.
//
// A presentation buffer's Buffer::lines is a dummy: the deck lives here
// (resolved and flat -- see pres_doc.h), and :w writes it back in the
// format its path names. Drawing is DrawPresPane's (ui_pres.cpp), which
// publishes canvas_x/canvas_y/scale for the mouse.
//
// The struct is shared with C++ (C_MIGRATION_PLAN.md, pattern 2): C++
// sees the undo stacks as mep_cxx::ListField and the drag state as the
// old PresSession::Drag enum class.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"
#include "pres_doc.h"

#ifdef __cplusplus
enum class PresSessionDrag : int { None, Move, Resize };
#define MEP_PRES_SESSION_FIELD(cxx, c) cxx
#else
#define MEP_PRES_SESSION_FIELD(cxx, c) c
#endif

// A mouse drag on the canvas: moving the selection, or resizing it by one
// of its eight handles.
typedef enum EditorPresDrag { EDITOR_PRES_DRAG_NONE, EDITOR_PRES_DRAG_MOVE, EDITOR_PRES_DRAG_RESIZE } EditorPresDrag;

typedef ARRAY(PresDeck) EditorPresHistory;

typedef struct PresSession {
    int buffer_id;
    PresDeck doc;
    int slide;     // the slide on the canvas
    int selected;  // the selected shape (an index into that slide's shapes), -1 for none
    // PresInsert's caret in the selected shape's text: a paragraph, and a
    // byte offset into its plain text (pres_para_plain_text).
    int caret_para, caret_off;
    bool modified;
    // Full snapshots, one per committed edit (a drag, a typing session, a
    // command) -- pictures are reference counted, so a snapshot is cheap.
    MEP_PRES_SESSION_FIELD(mep_cxx::ListField<PresDeck>, EditorPresHistory) undo_stack, redo_stack;
    bool presenting;  // the slide fills the pane, no chrome (F5)
    // Theme colours (Ctrl-R, as in the PDF, image and HTML viewers; on by
    // default): the slides drawn in the editor's colours -- each colour's
    // lightness mapped onto the gradient from the theme's text colour to
    // its background -- rather than as printed. Drawing only; the file
    // keeps its own colours.
    bool theme_colors;
    // The command line was opened for maths from PresInsert (Ctrl-M, the
    // toolbar's maths button): :PresMath goes in at the caret, and typing
    // resumes after it.
    bool math_from_typing;
    bool has_clipboard;
    PresShape clipboard;
    // Which colour row the toolbar has open: 0 none, 1 fill, 2 text, 3 outline.
    int palette;
    // Published by DrawPresPane each frame for the mouse: where the slide's
    // top-left corner is on screen and how many pixels an EMU is.
    float canvas_x, canvas_y, scale;
    // Resizing is by one of the eight handles (0..7 clockwise from the
    // top-left corner).
    MEP_PRES_SESSION_FIELD(PresSessionDrag, EditorPresDrag) drag;
    int drag_handle;
    float drag_start_x, drag_start_y;
    PresShape drag_orig;
    bool drag_moved;
#ifdef __cplusplus
    using Drag = PresSessionDrag;
    // Created and freed by editor_pres_* only (boxed in EditorState).
    PresSession() = delete;
    PresSession(const PresSession &) = delete;
    PresSession &operator=(const PresSession &) = delete;
    ~PresSession() = delete;
#endif
} PresSession;

#undef MEP_PRES_SESSION_FIELD

struct EditorState;

#ifdef __cplusplus
extern "C" {
#endif

// -- Sessions --
PresSession *editor_pres_find(const struct EditorState *editor, int buffer_id);
/** @brief A new session for `buffer_id` holding `doc` (taken; `*doc` is left initialised and empty). */
PresSession *editor_pres_create(struct EditorState *editor, int buffer_id, PresDeck *doc);
void editor_pres_remove(struct EditorState *editor, int buffer_id);
void editor_pres_free_all(struct EditorState *editor);
size_t editor_pres_count(const struct EditorState *editor);
const PresSession *editor_pres_at(const struct EditorState *editor, size_t index);

// -- Editing (each as the editor's Pres* method of the same name) --
/** @brief The slide on the canvas (one is added to an empty deck, the index clamped). */
PresSlide *editor_pres_current_slide(PresSession *sess);
/** @brief The selected shape, or NULL (an out-of-range selection is cleared). */
PresShape *editor_pres_selected_shape(PresSession *sess);
void editor_pres_push_undo(PresSession *sess);
void editor_pres_mark_modified(struct EditorState *editor, PresSession *sess);
void editor_pres_undo(struct EditorState *editor, PresSession *sess);
void editor_pres_redo(struct EditorState *editor, PresSession *sess);
void editor_pres_goto_slide(struct EditorState *editor, PresSession *sess, int slide);
void editor_pres_select(struct EditorState *editor, PresSession *sess, int shape);
int editor_pres_shape_at(const PresSession *sess, double x, double y);
void editor_pres_add_slide(struct EditorState *editor, PresSession *sess, bool duplicate);
void editor_pres_delete_slide(struct EditorState *editor, PresSession *sess);
void editor_pres_move_slide(struct EditorState *editor, PresSession *sess, int delta);
void editor_pres_add_shape(struct EditorState *editor, PresSession *sess, PresShapeKind kind);
bool editor_pres_insert_image(struct EditorState *editor, PresSession *sess, StrView path);
void editor_pres_delete_shape(struct EditorState *editor, PresSession *sess);
void editor_pres_duplicate_shape(struct EditorState *editor, PresSession *sess);
void editor_pres_copy_shape(struct EditorState *editor, PresSession *sess);
void editor_pres_paste_shape(struct EditorState *editor, PresSession *sess);
void editor_pres_restack(struct EditorState *editor, PresSession *sess, int delta);
void editor_pres_toggle_style(struct EditorState *editor, PresSession *sess, char which);
void editor_pres_step_font_size(struct EditorState *editor, PresSession *sess, double factor);
void editor_pres_set_align(struct EditorState *editor, PresSession *sess, PresAlign align);
void editor_pres_toggle_bullets(struct EditorState *editor, PresSession *sess);
void editor_pres_set_color(struct EditorState *editor, PresSession *sess, int which, StrView rgb);
void editor_pres_set_background(struct EditorState *editor, PresSession *sess, StrView rgb);
void editor_pres_begin_text(struct EditorState *editor, PresSession *sess, int para, int off);
void editor_pres_math(struct EditorState *editor, PresSession *sess, StrView tex);
void editor_pres_edit_equation(struct EditorState *editor, PresSession *sess);
void editor_pres_end_text(struct EditorState *editor, PresSession *sess);
void editor_pres_set_shape_text(struct EditorState *editor, PresSession *sess, StrView text);
void editor_pres_insert_text(struct EditorState *editor, PresSession *sess, StrView text);
void editor_pres_backspace(struct EditorState *editor, PresSession *sess, bool forward);
void editor_pres_split_paragraph(struct EditorState *editor, PresSession *sess);
bool editor_pres_export(PresSession *sess, StrView path, Str *error);
void editor_pres_toggle_presenting(struct EditorState *editor, PresSession *sess);
void editor_pres_wheel(struct EditorState *editor, float dy);
void editor_pres_handle_normal_input(struct EditorState *editor);
void editor_pres_handle_insert_input(struct EditorState *editor);

// -- Host (the C++ editor, defined in editor_pres.cpp until it is C) --
/** @brief Marks buffer `buffer_id` modified (when it exists). */
void editor_pres_host_mark_buffer(struct EditorState *editor, int buffer_id);
void editor_pres_host_enter_command(struct EditorState *editor);
void editor_pres_host_begin_command(struct EditorState *editor, const char *text);
/** @brief Opens the leader (which-key) menu if any bindings exist; false when there are none. */
bool editor_pres_host_leader(struct EditorState *editor);
int editor_pres_host_current_buffer(const struct EditorState *editor);

#ifdef __cplusplus
}
#endif

#endif  // MEP_EDITOR_PRES_H
