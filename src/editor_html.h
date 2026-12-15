#ifndef MEP_EDITOR_HTML_H
#define MEP_EDITOR_HTML_H

// HTML-preview panes (the in-pane browser, a rendered .html file, a mail
// message shown as HTML), keyed by buffer id the same way the image/PDF/
// office sessions are -- an html buffer's own lines stay a dummy and the
// page lives here as an HtmlDoc. Unlike PdfSession's paginated
// continuous-scroll, layout is one continuous flow computed by the UI
// (ui_html.cpp) every frame -- see html_doc.h's own header on why layout
// stays out of the doc model; `scroll_y` is a plain pixel offset into that
// flow, clamped by the draw against that frame's total height.
//
// Sessions are boxed in EditorState::htmldocs_ (an IntMap of HtmlSession *),
// so pointers to them -- and the page's live script runtime's pointers into
// `doc` -- stay valid across inserts. editor_html.c holds the session store,
// parsing and script start-up, history, the `/` find in page, form fields,
// the omnibar and the Html-mode keys; the parts of the editor still in C++
// (buffers, panes, Lua commands, the mail pane) are the editor_html_host_*
// hooks, defined in editor_html.cpp.
//
// Shared with C++ as one struct (C_MIGRATION_PLAN.md, pattern 2): C++ sees
// the strings as std::string-shaped fields and the lists as std::vector-
// shaped ones (base/cxx_fields.h), and HtmlTextLine/HtmlMatch get C++
// special members so the UI can still keep them in std::vectors.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"
#include "html_doc.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_EDITOR_HTML_FIELD(cxx, c) cxx
#else
#define MEP_EDITOR_HTML_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct EditorState;
struct JsRuntime;

// How many results the `/` pickers list (and give a context snippet).
#define EDITOR_HTML_FIND_RESULT_LIMIT 2000

// One page of an html pane's browser history.
typedef struct HtmlHistoryEntry {
#ifdef __cplusplus
    HtmlHistoryEntry();
    HtmlHistoryEntry(const HtmlHistoryEntry &o);
    HtmlHistoryEntry &operator=(const HtmlHistoryEntry &o);
    ~HtmlHistoryEntry();
#endif
    MEP_EDITOR_HTML_FIELD(mep_cxx::StrField, Str) origin;
    MEP_EDITOR_HTML_FIELD(mep_cxx::StrField, Str) source;
    // Keep the bytes rather than re-reading `source`: remote pages use
    // throwaway fetch files, and browser history should be a snapshot.
    MEP_EDITOR_HTML_FIELD(mep_cxx::StrField, Str) bytes;
} HtmlHistoryEntry;

typedef struct HtmlHistoryList {
    HtmlHistoryEntry *items;
    size_t len, cap;
} HtmlHistoryList;

// One visual line of a laid-out html page's text, for `/`: its words
// joined (whitespace collapsed to single spaces), and its box in page px
// (x from the content's left edge, y in HtmlSession::scroll_y's space).
// xs[i] is where byte i of `text` starts, and xs[text.size()] where the
// line ends, so a match inside it can be boxed.
typedef struct HtmlTextLine {
#ifdef __cplusplus
    HtmlTextLine();
    HtmlTextLine(const HtmlTextLine &o);
    HtmlTextLine(HtmlTextLine &&o) noexcept;
    HtmlTextLine &operator=(const HtmlTextLine &o);
    HtmlTextLine &operator=(HtmlTextLine &&o) noexcept;
    ~HtmlTextLine();
#endif
    MEP_EDITOR_HTML_FIELD(mep_cxx::StrField, Str) text;
    float x, y, w, h;
    MEP_EDITOR_HTML_FIELD(mep_cxx::ListField<float>, HtmlFloatList) xs;
} HtmlTextLine;

typedef struct HtmlTextLineList {
    HtmlTextLine *items;
    size_t len, cap;
} HtmlTextLineList;

typedef struct HtmlMatchRect {
    float x, y, w, h;
} HtmlMatchRect;

typedef struct HtmlMatchRectList {
    HtmlMatchRect *items;
    size_t len, cap;
} HtmlMatchRectList;

// One occurrence of a `/` query on an html page: a box per line it spans
// (page px, same space as HtmlTextLine), plus the text around it for the
// picker and the match's byte range in that text.
typedef struct HtmlMatch {
#ifdef __cplusplus
    using Rect = HtmlMatchRect;
    HtmlMatch();
    HtmlMatch(const HtmlMatch &o);
    HtmlMatch(HtmlMatch &&o) noexcept;
    HtmlMatch &operator=(const HtmlMatch &o);
    HtmlMatch &operator=(HtmlMatch &&o) noexcept;
    ~HtmlMatch();
#endif
    MEP_EDITOR_HTML_FIELD(mep_cxx::ListField<HtmlMatchRect>, HtmlMatchRectList) rects;
    MEP_EDITOR_HTML_FIELD(mep_cxx::StrField, Str) context;
    int hl_start, hl_end;
} HtmlMatch;

typedef struct HtmlMatchList {
    HtmlMatch *items;
    size_t len, cap;
} HtmlMatchList;

// A scrollable `position:fixed` panel (a nav sidebar), recorded each frame by
// the draw with its on-screen rect and scroll range, so a wheel over it
// scrolls the panel (its own node->fixed_scroll_y) instead of the page.
typedef struct EditorHtmlFixedPanel {
    DomNode *node;
    float x, y, w, h;  // screen rect
    float max_scroll;
} EditorHtmlFixedPanel;

typedef struct EditorHtmlFixedPanelList {
    EditorHtmlFixedPanel *items;
    size_t len, cap;
} EditorHtmlFixedPanelList;

// The console/error sinks a page's script runtime reports to (C-private).
typedef struct EditorHtmlScriptSinks EditorHtmlScriptSinks;

typedef struct HtmlSession {
    int buffer_id;
    HtmlDoc doc;
    // Images without a size of their own are CSS px, scaled like the page's
    // lengths (HtmlLayoutCtx::image_scale) -- set for a mail message.
    bool css_px_images;
    // The path/URL this was opened from, for the pane header label and
    // for resolving a local <img src="relative/path"> against the page's
    // own directory (the draw's html branch) -- not necessarily the same
    // as Buffer::filename, which mep.browse_command may point at a throw-
    // away curl-fetched temp file for a remote URL (kBuiltinTextTools).
    MEP_EDITOR_HTML_FIELD(mep_cxx::StrField, Str) source;
    // The user-facing URL/path this page was actually opened *from* --
    // for a remote page `source` is a throwaway curl-fetched temp file
    // (a fresh one per fetch, see editor_html_open_in_place), so reload
    // (mep.browse_reload) and the address bar's own prefill
    // (mep.browse_open_bar) both read this instead. Equal to `source` for a
    // plain local-file open, where there's no such indirection.
    MEP_EDITOR_HTML_FIELD(mep_cxx::StrField, Str) origin;
    float scroll_y;
    int viewport_w, viewport_h;
    // The (viewport width, dark) the CSS was last cascaded for, so the draw
    // re-runs the cascade only when they change -- `@media` queries resolve
    // against the pane size, so a resize across a breakpoint (or a
    // light/dark toggle) has to re-style. -1 forces a first pass.
    float styled_media_w;
    // Smooth-scroll destination a page's scrollIntoView asked for (negative =
    // no animation running); advanced toward each frame, cancelled by a
    // user wheel.
    float scroll_anim_target;
    bool styled_media_dark;
    // Rebuilt every frame by the draw (see EditorHtmlFixedPanel).
    MEP_EDITOR_HTML_FIELD(mep_cxx::ListField<EditorHtmlFixedPanel>, EditorHtmlFixedPanelList) fixed_panels;
    // Multiplies the pane's base font size -- same +/-/= convention as
    // ImageSession::zoom/PdfSession::zoom.
    float zoom;
    // If true (the default, matching PdfSession::theme_colors), the editor's
    // own color scheme takes over: the draw skips every element's own
    // background/border color, forces all text to the Normal group, and
    // recolors local <img> textures -- a reading-mode default, not a
    // color-accurate filter. If false, the page renders with its own CSS
    // colors/images, as in a real browser. Toggled by Ctrl-R.
    bool theme_colors;
    // The omnibar: the URL strip drawn across the top of the pane. Idle, it
    // shows `origin` (plus the page title); `o`, Ctrl-L or a click puts it
    // in edit mode, where the Html keys go to `omnibar_text` instead of
    // scrolling the page -- Enter hands the text to the Lua :MepBrowseGo
    // command, Escape abandons the edit.
    bool omnibar_active;
    // False for a page that is not a browser (a mail message rendered
    // in the mail pane): no omnibar is drawn, the page takes the pane.
    bool chrome;
    MEP_EDITOR_HTML_FIELD(mep_cxx::StrField, Str) omnibar_text;
    size_t omnibar_cursor;     // byte offset into omnibar_text
    bool omnibar_select_all;   // a fresh edit starts with the URL selected: typing replaces it
    MEP_EDITOR_HTML_FIELD(mep_cxx::ListField<HtmlHistoryEntry>, HtmlHistoryList) history;
    size_t history_index;
    // The page's scripts, still running: pumped once a frame so timers,
    // animation frames, promises and async functions make progress, and
    // handed the pane's clicks and keystrokes as DOM events. It points into
    // `doc`, so it is freed (editor_html_session_stop_scripts) before `doc`
    // is re-parsed or freed.
    struct JsRuntime *js;
    EditorHtmlScriptSinks *js_sinks;
    // The form field that owns the keyboard (clicked into); null otherwise.
    DomNode *focused_field;
    // The block the pointer was last over (editor_html_hover_node); only
    // compared, never dereferenced -- the page may have removed it since.
    const DomNode *hover_node;
    // --- `/` find in page ---
    // Only the draw has the layout, so `/` sets lines_request and the next
    // draw fills `lines` from that frame's runs and opens the picker
    // (editor_html_set_lines). find_matches are the picker's results for
    // what is typed in it so far (editor_html_find_text); accepting one
    // makes them search_matches, highlighted, with search_current the one
    // n/p is on. All of it is cleared when the page changes.
    bool lines_request;
    MEP_EDITOR_HTML_FIELD(mep_cxx::ListField<HtmlTextLine>, HtmlTextLineList) lines;
    MEP_EDITOR_HTML_FIELD(mep_cxx::StrField, Str) find_query;
    MEP_EDITOR_HTML_FIELD(mep_cxx::ListField<HtmlMatch>, HtmlMatchList) find_matches;
    MEP_EDITOR_HTML_FIELD(mep_cxx::StrField, Str) search_query;
    MEP_EDITOR_HTML_FIELD(mep_cxx::ListField<HtmlMatch>, HtmlMatchList) search_matches;
    int search_current;
    // What `lines` were laid out at. While a search is up, a draw that
    // finds any of these changed rebuilds them so the highlights follow
    // the text (editor_html_lines_stale).
    float lines_zoom;
    int lines_view_w;
    float lines_total_h;
} HtmlSession;

// A mepml export's source-line tag on a laid-out element (data-line /
// data-line-end, 1-based), with its laid-out box in page px.
typedef struct EditorHtmlSourceLine {
    int line, line_end;
    float y, h;
} EditorHtmlSourceLine;

typedef struct EditorHtmlSourceLineList {
    EditorHtmlSourceLine *items;
    size_t len, cap;
} EditorHtmlSourceLineList;

typedef ARRAY(int) EditorHtmlIdList;

void html_history_entry_init(HtmlHistoryEntry *e);
void html_history_entry_free(HtmlHistoryEntry *e);
void html_history_entry_copy(HtmlHistoryEntry *dst, const HtmlHistoryEntry *src);  // dst initialised
void html_text_line_init(HtmlTextLine *l);
void html_text_line_free(HtmlTextLine *l);
void html_text_line_copy(HtmlTextLine *dst, const HtmlTextLine *src);  // dst initialised
void html_text_line_list_free(HtmlTextLineList *l);
void html_match_init(HtmlMatch *m);
void html_match_free(HtmlMatch *m);
void html_match_copy(HtmlMatch *dst, const HtmlMatch *src);  // dst initialised
void html_match_list_clear(HtmlMatchList *l);
void html_match_list_free(HtmlMatchList *l);

// Every occurrence of `query` in `lines`, top to bottom, appended to `out`:
// case-insensitive (ASCII), with any run of whitespace in the query matching
// one space, and free to run from the end of one line onto the next. The
// first `context_limit` matches get their `context`.
void editor_html_find_matches(const HtmlTextLine *lines, size_t line_count, StrView query, size_t context_limit,
                              HtmlMatchList *out);

// --- The session store ---
HtmlSession *editor_html_find(const struct EditorState *editor, int buffer_id);
size_t editor_html_count(const struct EditorState *editor);
const HtmlSession *editor_html_at(const struct EditorState *editor, size_t index);
/** @brief The buffer's session, created empty (no page, defaults) when it has none. */
HtmlSession *editor_html_session_ensure(struct EditorState *editor, int buffer_id);
/** @brief Drops the buffer's session; false when it had none. */
bool editor_html_session_remove(struct EditorState *editor, int buffer_id);
/** @brief Frees the page's script runtime (before its doc is replaced). */
void editor_html_session_stop_scripts(HtmlSession *sess);
void editor_html_free_all(struct EditorState *editor);
/** @brief Every html buffer's id, ascending. */
void editor_html_buffer_ids(const struct EditorState *editor, EditorHtmlIdList *out);

// --- Per-frame state the draw feeds back ---
void editor_html_restyle_for_viewport(struct EditorState *editor, int buffer_id, float viewport_w, float viewport_h, bool dark);
void editor_html_sync_viewport_state(struct EditorState *editor, int buffer_id, float scroll_y, float view_w, float view_h);
void editor_html_advance_scroll_animation(struct EditorState *editor, int buffer_id, float max_scroll, float dt);
void editor_html_clear_fixed_panels(struct EditorState *editor, int buffer_id);
void editor_html_add_fixed_panel(struct EditorState *editor, int buffer_id, DomNode *node, float x, float y, float w, float h,
                                 float max_scroll);
bool editor_html_scroll_fixed_panel_at(struct EditorState *editor, float mouse_x, float mouse_y, float dy);
void editor_html_resize_viewport(struct EditorState *editor, int buffer_id, int w, int h);
void editor_html_clamp_scroll(struct EditorState *editor, int buffer_id, float max_scroll);
void editor_html_advance_media(struct EditorState *editor, int buffer_id, double seconds);
bool editor_html_pump_scripts(struct EditorState *editor, int buffer_id);
/** @brief Pumps the page's scripts until idle or `budget_ms` passes; true when it went idle. */
bool editor_html_settle_scripts(struct EditorState *editor, int buffer_id, int budget_ms);
const DomNode *editor_html_focused_field(const struct EditorState *editor, int buffer_id);
/** @brief A primary click on a laid-out node: blur/focus, labels, selects, the DOM click; false when a listener cancelled it. */
bool editor_html_click_node(struct EditorState *editor, int buffer_id, DomNode *node);
/** @brief The pointer is over `node` (NULL: off the page); true when :hover changed (styles re-run). */
bool editor_html_hover_node(struct EditorState *editor, int buffer_id, DomNode *node);

// --- Pages ---
void editor_html_open_in_place(struct EditorState *editor, StrView origin, StrView source, const unsigned char *bytes, size_t len);
void editor_html_reload_buffer(struct EditorState *editor, int buffer_id, StrView origin, StrView source,
                               const unsigned char *bytes, size_t len);
void editor_html_navigate_buffer(struct EditorState *editor, int buffer_id, StrView origin, StrView source,
                                 const unsigned char *bytes, size_t len);
bool editor_html_navigate_history(struct EditorState *editor, int buffer_id, int direction);
void editor_html_begin_omnibar_edit(struct EditorState *editor, int buffer_id);
/** @brief The page title, or the empty view when `buffer_id` is not an html buffer. */
StrView editor_html_title(const struct EditorState *editor, int buffer_id);
/** @brief The laid-out elements carrying mepml source-line tags, sorted by line (appended to `out`). */
void editor_html_source_lines(const struct EditorState *editor, int buffer_id, EditorHtmlSourceLineList *out);
void editor_html_scroll_to(struct EditorState *editor, int buffer_id, float y);
void editor_html_convert_to_text(struct EditorState *editor, int buffer_id);
void editor_html_convert_to_html(struct EditorState *editor, int buffer_id);
/** @brief :HtmlViewToggle: 1 now rendered, 0 now source, -1 not an html file. */
int editor_html_toggle_view(struct EditorState *editor);

// --- `/` find in page ---
void editor_html_request_lines(struct EditorState *editor, int buffer_id);
bool editor_html_take_lines_request(struct EditorState *editor, int buffer_id);
bool editor_html_lines_stale(const struct EditorState *editor, int buffer_id, float total_h);
/** @brief Takes `lines` (left empty) as the page's text; opens the picker when asked. */
void editor_html_set_lines(struct EditorState *editor, int buffer_id, HtmlTextLineList *lines, float total_h, bool open_picker);
/** @brief The picker's matches for `query`, or NULL when `buffer_id` is not an html page. */
const HtmlMatchList *editor_html_find_text(struct EditorState *editor, int buffer_id, StrView query);
void editor_html_goto_match(struct EditorState *editor, int buffer_id, int index);
void editor_html_step_match(struct EditorState *editor, HtmlSession *sess, int delta);
void editor_html_clear_search(struct EditorState *editor, HtmlSession *sess);

// --- Keys and wheel (Mode::Html) ---
void editor_html_handle_input(struct EditorState *editor);
void editor_html_wheel_scroll(struct EditorState *editor, float dx, float dy);

// --- Host: the parts of the editor still in C++ (editor_html.cpp) ---
int editor_html_host_current_buffer(const struct EditorState *editor);
/** @brief Shows `buffer_id` in the current pane (when >= 0) and puts its cursor and scroll at the top. */
void editor_html_host_show_buffer(struct EditorState *editor, int buffer_id);
/** @brief The active workspace's buffer named `filename`, or -1. */
int editor_html_host_find_buffer(struct EditorState *editor, StrView filename);
int editor_html_host_create_buffer(struct EditorState *editor, StrView filename);
void editor_html_host_set_filename(struct EditorState *editor, int buffer_id, StrView filename);
void editor_html_host_filename(const struct EditorState *editor, int buffer_id, Str *out);
/** @brief Replaces the buffer's lines with `lines` (taken, left empty). */
void editor_html_host_set_lines(struct EditorState *editor, int buffer_id, StrList *lines);
/** @brief The buffer's lines, each followed by "\n". */
void editor_html_host_text(const struct EditorState *editor, int buffer_id, Str *out);
void editor_html_host_sync_mode(struct EditorState *editor);
bool editor_html_host_has_command(const struct EditorState *editor, const char *name);
/** @brief Runs the registered Lua command `name` with `arg`; false when there is none. */
bool editor_html_host_run_command(struct EditorState *editor, const char *name, StrView arg);
/** @brief Opens the `/` picker over the buffer's collected lines (mep_html_search). */
void editor_html_host_open_search(struct EditorState *editor, int buffer_id);
bool editor_html_host_is_mail(const struct EditorState *editor, int buffer_id);
/** @brief A key for the mail pane showing this page; true when it took it. */
bool editor_html_host_mail_key(struct EditorState *editor, int cp);
void editor_html_host_enter_command(struct EditorState *editor);
/** @brief Opens which-key when any binding exists; false otherwise. */
bool editor_html_host_which_key(struct EditorState *editor);
/** @brief Previews `/` result `index` (-1: none) of `buffer_id`'s last find in the picker. */
void editor_html_host_preview_match(struct EditorState *editor, int buffer_id, int index);

#ifdef __cplusplus
}  // extern "C"

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string>
#include <utility>
#include <vector>

static_assert(sizeof(mep_cxx::ListField<HtmlMatchRect>) == sizeof(HtmlMatchRectList), "ListField must match HtmlMatchRectList");
static_assert(sizeof(mep_cxx::ListField<HtmlMatch>) == sizeof(HtmlMatchList), "ListField must match HtmlMatchList");
static_assert(sizeof(mep_cxx::ListField<HtmlTextLine>) == sizeof(HtmlTextLineList), "ListField must match HtmlTextLineList");
static_assert(sizeof(mep_cxx::ListField<HtmlHistoryEntry>) == sizeof(HtmlHistoryList), "ListField must match HtmlHistoryList");

inline HtmlHistoryEntry::HtmlHistoryEntry() { html_history_entry_init(this); }
inline HtmlHistoryEntry::HtmlHistoryEntry(const HtmlHistoryEntry &o) {
    html_history_entry_init(this);
    html_history_entry_copy(this, &o);
}
inline HtmlHistoryEntry &HtmlHistoryEntry::operator=(const HtmlHistoryEntry &o) {
    if (this != &o) html_history_entry_copy(this, &o);
    return *this;
}
inline HtmlHistoryEntry::~HtmlHistoryEntry() { html_history_entry_free(this); }

inline HtmlTextLine::HtmlTextLine() { html_text_line_init(this); }
inline HtmlTextLine::HtmlTextLine(const HtmlTextLine &o) {
    html_text_line_init(this);
    html_text_line_copy(this, &o);
}
inline HtmlTextLine::HtmlTextLine(HtmlTextLine &&o) noexcept {
    std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(HtmlTextLine));
    html_text_line_init(&o);
}
inline HtmlTextLine &HtmlTextLine::operator=(const HtmlTextLine &o) {
    if (this != &o) html_text_line_copy(this, &o);
    return *this;
}
inline HtmlTextLine &HtmlTextLine::operator=(HtmlTextLine &&o) noexcept {
    if (this != &o) {
        html_text_line_free(this);
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(HtmlTextLine));
        html_text_line_init(&o);
    }
    return *this;
}
inline HtmlTextLine::~HtmlTextLine() { html_text_line_free(this); }

inline HtmlMatch::HtmlMatch() { html_match_init(this); }
inline HtmlMatch::HtmlMatch(const HtmlMatch &o) {
    html_match_init(this);
    html_match_copy(this, &o);
}
inline HtmlMatch::HtmlMatch(HtmlMatch &&o) noexcept {
    std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(HtmlMatch));
    html_match_init(&o);
}
inline HtmlMatch &HtmlMatch::operator=(const HtmlMatch &o) {
    if (this != &o) html_match_copy(this, &o);
    return *this;
}
inline HtmlMatch &HtmlMatch::operator=(HtmlMatch &&o) noexcept {
    if (this != &o) {
        html_match_free(this);
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(HtmlMatch));
        html_match_init(&o);
    }
    return *this;
}
inline HtmlMatch::~HtmlMatch() { html_match_free(this); }

constexpr size_t kFindResultLimit = EDITOR_HTML_FIND_RESULT_LIMIT;

inline std::vector<HtmlMatch> FindHtmlMatches(const std::vector<HtmlTextLine> &lines, const std::string &query,
                                              size_t context_limit = 0) {
    HtmlMatchList found = {nullptr, 0, 0};
    editor_html_find_matches(lines.data(), lines.size(), sv_make(query.data(), query.size()), context_limit, &found);
    std::vector<HtmlMatch> out;
    out.reserve(found.len);
    for (size_t i = 0; i < found.len; i++) out.push_back(std::move(found.items[i]));
    html_match_list_free(&found);
    return out;
}
#endif

#endif  // MEP_EDITOR_HTML_H
