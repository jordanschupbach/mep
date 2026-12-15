#ifndef MEP_EDITOR_SIDEBAR_H
#define MEP_EDITOR_SIDEBAR_H

#include "base/str.h"
#include "base/array.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SidebarStoredSpan {
    int row, start, end;
    Str highlight;
    bool background;
} SidebarStoredSpan;

typedef struct SidebarStoredWidget {
    Str id, text, icon, image, highlight, tooltip, trailing_icon;
    int on_click_ref, trailing_on_click_ref, drag_buffer_id;
    int image_rows, wrap_indent;
    bool current, wrap;
    ARRAY(SidebarStoredSpan) spans;
} SidebarStoredWidget;

typedef struct SidebarStoredSection {
    Str id, title;
    bool collapsed;
    ARRAY(SidebarStoredWidget) widgets;
} SidebarStoredSection;

typedef ARRAY(SidebarStoredSection) SidebarPayload;

// Widget fields, as the former C++ SidebarWidget declared and documented
// them (mep.sidebar_set_sections fills these; drawn by ui_sidebars.cpp):
// A generic reusable side/dock panel (NVIM_PARITY_PLAN.md Part I Phase 7):
// sections of clickable/hoverable widgets. Scoped down from the plan's
// full design -- rendered as a docked floating box (Phase 3's float
// primitive, edge-anchored instead of centered) rather than a real split
// participating in the pane layout, and keyboard-navigable only for now
// (mouse click-through is a documented follow-up, not blocking every
// later phase that builds a panel on top of this).
//   struct SidebarWidget {
//   std::string id, text, icon, hl, tooltip;
//   int on_click_ref = 0;  // Lua function ref (luaL_ref), 0 = none
// Marks this row as "where the cursor currently is" for a consumer
// that tracks an external position (kBuiltinStructure's outline, e.g.)
// rather than the sidebar's own input focus -- drawn as a persistent
// background tint in DrawSidebars regardless of whether the sidebar
// itself is focused, unlike the focus-driven PickerSelected row
// highlight (sidebar_cursor_) which only ever shows on the focused
// sidebar. At most one widget should set this per render.
//   bool current = false;
// Opt-in word-wrap (added for the Todo panel's own long task titles,
// kBuiltinActivityBar's mep.activity_todo_panel): when true,
// Editor::FlattenSidebar splits `text` into multiple SidebarLines --
// one row becomes several -- instead of the usual one, wrapped to
// the owning sidebar's own column width (SidebarInstance::size).
// Every other sidebar (Structure, git, file tree, ...) leaves this
// false and keeps today's single-row-per-widget behavior unchanged.
//   bool wrap = false;
// The number of leading characters of `text` treated as a fixed
// hanging-indent prefix when `wrap` is set (e.g. a per-level indent
// plus a "[ ] "/"[x] " checkbox mark) -- kept verbatim on the first
// wrapped line, replaced by that many spaces on every continuation
// line, so wrapped text stays left-justified starting right after
// the checkbox instead of restarting at column 0. Ignored when wrap
// is false.
//   int wrap_indent = 0;
// Right-aligned per-row action (e.g. the Buffers sidebar's "x" to
// delete a buffer without disturbing the rest of the row's own
// on_click/open behavior): `trailing_icon` is drawn flush against the
// row's right edge, in its own hit rect carved out of the row's main
// click/drag rect (DrawSidebars' draw_one) so a click there fires
// ONLY trailing_on_click_ref (via Editor::ActivateSidebarLineTrailing),
// never the row's own on_click_ref too. Empty icon = no trailing
// action at all, the pre-existing single-click-region-per-row
// behavior every other sidebar keeps unchanged.
//   std::string trailing_icon;
//   int trailing_on_click_ref = 0;
// The already-open buffer this row stands for, when it stands for one
// (the Buffers sidebar's rows; -1 everywhere else). Purely a drag
// payload: it makes the row draggable onto a pane the same way a row
// whose `id` happens to name a real file on disk already is
// (main.cpp's UpdatePaneMouseInteraction), except the drop shows that
// exact buffer (Editor::OpenBufferInPane) instead of re-opening a
// path -- so a terminal, a scratch buffer or any other pathless
// buffer drags just as well as a file-backed one, and dropping a
// modified buffer can't be confused with re-reading its file.
//   int drag_buffer_id = -1;
// Optional per-byte syntax coloring over `text` (PickerHlSpan; `row`
// unused), layered over `hl` the way a PickerItem's own spans are
// (mep.sidebar_set_sections' widget `spans` field). Ignored for a
// wrap=true widget: FlattenSidebar would have to re-split every span
// across the wrapped rows, and the one consumer (kBuiltinLearn's
// identify-the-code rows, Treesitter-highlighted through
// mep.ts_captures) never wraps code.
//   std::vector<PickerHlSpan> spans;
// Optional inline image (mep.sidebar_set_sections' widget `image` =
// an already-resolved path, `image_rows` = the row height it takes,
// default 8): FlattenSidebar expands the widget into image_rows
// SidebarLines and the renderers draw the texture (the same
// GetOrLoadOrgInlineImageTexture cache org inline images use) scaled
// into that box; `text` is ignored for an image widget. kBuiltinLearn's
// picture quiz is the first consumer.
//   std::string image;
//   int image_rows = 8;
//   };
//   struct SidebarSection {
//   std::string id, title;
//   bool collapsed = false;
//   std::vector<SidebarWidget> widgets;
//   };
typedef struct SidebarWidgetView {
    StrView id, text, icon, image, highlight, tooltip, trailing_icon;
    int on_click_ref, trailing_on_click_ref, drag_buffer_id;
    int image_rows, wrap_indent;
    bool current, wrap;
} SidebarWidgetView;

typedef void (*SidebarReleaseRef)(void *context, int ref);

SidebarStoredSection *editor_sidebar_add_section(SidebarPayload *payload, StrView id, StrView title, bool collapsed);
SidebarStoredWidget *editor_sidebar_add_widget(SidebarStoredSection *section, const SidebarWidgetView *view);
void editor_sidebar_add_span(SidebarStoredWidget *widget, int row, int start, int end, StrView highlight, bool background);
void editor_sidebar_payload_free(SidebarPayload *payload, SidebarReleaseRef release, void *context);
void editor_sidebar_payload_replace(SidebarPayload *payload, SidebarPayload *next, SidebarReleaseRef release, void *context);

typedef struct SidebarRowView {
    StrView text, image, highlight;
    int section, widget, image_index, image_rows, span_offset;
    bool current, include_spans;
} SidebarRowView;

typedef void (*SidebarEmitRow)(void *context, const SidebarRowView *row);

typedef struct SidebarDockEntry {
    StrView position, group;
    int id, size;
    bool open, popout_only;
} SidebarDockEntry;

typedef struct SidebarDockSource {
    size_t count;
    const void *context;
    void (*get)(const void *context, size_t index, SidebarDockEntry *entry);
    int (*preferred)(const void *context, StrView group);
} SidebarDockSource;

/* The caller provides source.count slots for the resulting IDs. */
size_t editor_sidebar_dock_ids(SidebarDockSource source, StrView position, int *ids);
size_t editor_sidebar_group_ids(SidebarDockSource source, StrView position, StrView group, int *ids);
int editor_sidebar_group_active(SidebarDockSource source, StrView position, StrView group);
int editor_sidebar_dock_size(SidebarDockSource source, StrView position);
int editor_sidebar_dock_neighbor(const int *ids, size_t count, int id, StrView direction);
void editor_sidebar_stack_shares(float *upper, float *lower, float fraction);

struct EditorState;

void editor_sidebar_focus(struct EditorState *state, int id, int row);
int editor_sidebar_tab_index(int index, int count, bool wrap);
void editor_sidebar_tab_reset(struct EditorState *state, int id, bool pane_hosted);

typedef struct SidebarInput {
    int tab_delta, half_pages;
    int rows, visible_lines;
    char control_key;
    bool pane, help, popout, escape, enter, down, up, has_lua;
} SidebarInput;

typedef enum SidebarInputAction {
    SIDEBAR_HELP, SIDEBAR_TAB, SIDEBAR_UNZOOM, SIDEBAR_CLOSE, SIDEBAR_ACTIVATE, SIDEBAR_COMMAND,
} SidebarInputAction;

typedef struct SidebarInputOps {
    void (*action)(void *context, SidebarInputAction action, int argument);
    bool (*on_key)(void *context, StrView key);
    int (*next_char)(void *context);
} SidebarInputOps;

void editor_sidebar_input(SidebarInput input, int *cursor, bool *pending_g, int *scroll,
                          const SidebarInputOps *ops, void *context);

StrList editor_sidebar_wrap(StrView text, int width);
void editor_sidebar_flatten(const SidebarPayload *payload, int columns, SidebarEmitRow emit, void *context);
void editor_sidebar_scroll(int *offset, int *last_current, int total, int visible_lines,
                           bool focused, int cursor, int current);

#ifdef __cplusplus
}
#endif

#endif
