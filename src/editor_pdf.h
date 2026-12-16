#ifndef MEP_EDITOR_PDF_H
#define MEP_EDITOR_PDF_H

// The PDF viewer's editor state: one PdfBufferState per open PDF buffer
// (the document and its unsaved annotation edits, shared by every pane on
// the file) and one PdfSession per pane showing one (its page, scroll,
// zoom, page rasters, search, caret and selection). Both are boxed in
// EditorState (pdf_buffers_ by buffer id, pdfs_ by pane id), so pointers to
// them stay valid across inserts; a buffer state is reference-counted by
// the store and each session viewing it. editor_pdf.c holds the stores,
// rasterizing (one page at a time on a worker job), scrolling and zoom,
// search, the annotate-mode caret and selections, annotations and their
// save, auto-reload and the Pdf/PdfNav/PdfAnnotate keys; drawing is the
// UI's, and the editor core keeps buffer opening and a few hooks
// (editor_pdf_host_* below, in pure_c/editor_pdf_impl.c).

#include <stdbool.h>
#include <stddef.h>

#include "base/map.h"
#include "base/str.h"
#include "editor_buffer_core.h"
#include "pdf_doc.h"



// Visual gap (screen pixels, unscaled by zoom) drawn between consecutive
// pages in the PDF viewer's continuous-scroll stack. Shared between the
// scroll-rebase math (editor_pdf_rebase_scroll) and the UI's page stack --
// the two must agree exactly, or the page boundary the rebase computes and
// the one the UI draws drift apart into a visible jump/overlap.
#define EDITOR_PDF_PAGE_GAP_PX 16.0f

typedef struct PdfAnnotDeleteList {
    PdfAnnotDelete *items;
    size_t len, cap;
} PdfAnnotDeleteList;

typedef struct PdfByteList {
    unsigned char *items;
    size_t len, cap;
} PdfByteList;

typedef struct PdfIntList {
    int *items;
    size_t len, cap;
} PdfIntList;

// The caret's navigable visual rows: indices into the page's glyphs.
typedef struct PdfCaretRows {
    PdfIntList *items;
    size_t len, cap;
} PdfCaretRows;

// The parts of a PDF that every pane viewing the same file must agree on:
// the parsed document itself and the set of unsaved markup-annotation
// edits -- the PDF analogue of how a text Buffer's lines/modified are
// shared while each Pane keeps its own cursor/scroll. This is what makes
// an annotation added in one window appear in the other, and what lets
// `:w` (a buffer-level operation) find the pending edits regardless of
// which pane is focused.
//
// The `doc` is safe to share across panes' render workers: its reads go
// through the xref's mutex-guarded object cache, and the only unguarded
// mutable cache (the glyph cache) is touched exclusively on the main
// thread. Reloads and saves join every pane's in-flight render before
// mutating the doc in place.
typedef struct PdfBufferState {
    int buffer_id;
    // Fit the whole page in the pane the next time a pane showing this
    // buffer knows its size (editor_pdf_request_fit_page) -- a slide deck
    // the Run button just built, say, whose pane may not be drawn yet.
    bool fit_page_pending;
    // Counted: a background render holds its own reference, so an
    // in-place reload can't free it under a worker.
    PdfDocCore * doc;
    // Annotations created this session but not yet written to the file, in
    // page point space. The file's own existing annotations are re-read per
    // page for drawing and are NOT duplicated here; `pending_annots` holds
    // only the new ones, so a save appends exactly these. Cleared after a
    // successful save+reload (they become ordinary file annots).
    PdfMarkupAnnotList pending_annots;
    // True while there are unsaved annotations -- gates `:w` and the
    // "modified" buffer flag.
    bool annots_dirty;
    // Edits to existing FILE annotations (from_file, src_obj>0, new contents/
    // colour) and deletions of file annotations -- applied on :w alongside
    // pending_annots. Session (pending) annots are edited/deleted in place in
    // pending_annots instead. All three clear after a successful save+reload.
    PdfMarkupAnnotList annot_edits;
    PdfAnnotDeleteList annot_deletes;
    // Bumped on every change to the annotation set above. Each viewing
    // pane's PdfSession remembers the value it last rebuilt its raster
    // overlays against (last_annot_generation) and, when it falls behind,
    // re-derives them -- so an annotation created in one window shows up in
    // the other on its next frame.
    int annot_generation;
    // The `/` picker's results for what is typed in it so far
    // (editor_pdf_find); accepting one makes them the pane's search.
    Str find_query;
    PdfTextHitList find_matches;
    // The file as this document was last read from (or written to) it --
    // the PDF analogue of Buffer::disk, and what the auto-reload watcher
    // compares against to notice that pdflatex (or anything else) rewrote
    // the file under an open viewer. Unstamped (valid == false) for a
    // buffer that has no readable file (the wasm build, a PDF handed over
    // as bytes); the watcher leaves those alone.
    DiskStamp disk;
    // A stamp seen on disk that differs from `disk`, and when it was first
    // seen (the watcher's clock, seconds). A compiler writes its output
    // over a stretch of time, so the first differing stamp is a
    // half-written file as often as not; the reload waits until the stamp
    // has held still for a moment instead of decoding whatever bytes
    // happened to be there when it first looked.
    DiskStamp seen;
    double seen_at;
    // The store's reference plus one per PdfSession viewing this buffer.
    int refs;
} PdfBufferState;

// One cached page raster of a PdfSession.
typedef struct PdfPageRaster {
    int page;
    PdfByteList rgba;
    int w, h;
    // Bumped whenever this specific page is (re)rendered (new page entered
    // the window, or a rescale invalidated every cached raster). The UI's
    // per-page texture cache compares this (and theme_colors) against what
    // it last uploaded.
    int generation;
    // Device-pixel highlight rects for whichever of `search_matches` land
    // on this page, at this raster's own scale -- recomputed alongside rgba
    // and whenever search_matches itself changes, so the UI's draw code
    // never needs to touch the PDF stack itself.
    PdfTextHighlightList highlights;
    // This page's own Link annotations, device-pixel converted at this
    // raster's own scale -- computed once alongside rgba, not every frame:
    // the hint system would otherwise re-walk this page's /Annots every
    // frame a PDF pane with links is on screen, and a link's rect only
    // changes when the page is re-rastered anyway.
    PdfPageLinkList links;
    // This page's markup annotations (existing /Highlight and /Text from
    // the file, plus any session-created ones targeting this page),
    // device-pixel converted at this raster's own scale. `pending_index >=
    // 0` marks an unsaved, session-created annotation.
    PdfAnnotOverlayList annots;
    // What a tagged PDF describes in words on this page (a figure's
    // alternative text, a formula's, a table's summary), in device pixels
    // like `links`: shown when the pointer rests on one.
    PdfDescribedRegionList described;
} PdfPageRaster;

typedef struct PdfPageRasterList {
    PdfPageRaster *items;
    size_t len, cap;
} PdfPageRasterList;

// One page's share of a selection that spans pages.
typedef struct PdfPageQuads {
    int page;
    PdfQuadList quads;
} PdfPageQuads;

// Kept sorted by page (it was a std::map; the UI draws page by page).
typedef struct PdfPageQuadsList {
    PdfPageQuads *items;
    size_t len, cap;
} PdfPageQuadsList;

// A resolved reference to one annotation (session or file), used both for
// the annotation currently under the mouse (hover_annot, refreshed each
// frame by the UI's PDF pane for the active pane) and as the target the
// note prompt applies to when editing/attaching.
typedef struct PdfAnnotTarget {
    bool valid;
    int page;
    bool from_file;
    int pending_index;  // index into pending_annots when !from_file
    int src_obj, src_gen;  // file object when from_file
    int kind;  // 0 highlight, 1 note
    Str contents;  // current text (to prefill an edit prompt)
} PdfAnnotTarget;

/** @brief Invalid, page and pending_index -1. */
void editor_pdf_annot_target_init(PdfAnnotTarget *t);
void editor_pdf_annot_target_free(PdfAnnotTarget *t);
/** @brief A deep copy of `src` into `dst` (initialised here). */
void editor_pdf_annot_target_copy(PdfAnnotTarget *dst, const PdfAnnotTarget *src);

/** @brief Empties the list, freeing each raster's storage. */
void editor_pdf_rasters_clear(PdfPageRasterList *rasters);
/** @brief Empties the list, freeing each page's quads. */
void editor_pdf_page_quads_clear(PdfPageQuadsList *pages);

// The page render in flight on a worker job (editor_pdf.c).
typedef struct EditorPdfRender EditorPdfRender;

// The same worker render for other callers (ui_pdf.c's picker preview).
/** @brief Starts rendering `page` of `doc` at `scale` px/pt on a worker job; the render holds its own reference to `doc`. */
EditorPdfRender *editor_pdf_render_start(PdfDocCore *doc, int page, float scale);
/** @brief Whether the worker has finished (or never started). */
bool editor_pdf_render_done(const EditorPdfRender *r);
/** @brief The document the render reads. */
const PdfDocCore *editor_pdf_render_doc(const EditorPdfRender *r);
/** @brief Moves a finished render's pixels into `*rgba` (freed first) and returns whether the page rendered. */
bool editor_pdf_render_take(EditorPdfRender *r, PdfByteList *rgba, int *w, int *h);
/** @brief Joins the worker and frees the render. NULL is a no-op. */
void editor_pdf_render_free(EditorPdfRender *r);

// One PDF-viewer pane's state, keyed by pane id (a second pane on the same
// file gets an independent page/scroll/zoom of its own) -- a PDF buffer's
// own lines are a dummy single empty line. Unlike an image's fixed
// one-time decode, PDF content must be *re-rendered* per page/zoom level.
//
// Supports zathura-style continuous vertical scrolling across page
// boundaries (not just panning within one page): `page` is the *anchor*
// page -- the one `scroll_y` is measured from the top of -- and a small
// virtualized window of rasters (anchor page, plus its neighbours) is
// kept rendered via editor_pdf_ensure_rastered (one page at a time,
// anchor first), evicting anything outside a slightly wider keep band so
// short back-jumps stay instant. This keeps memory bounded regardless of
// document length while still letting h/j/k/l scroll smoothly through
// page boundaries instead of hard-cutting between pages.
typedef struct PdfSession {
    int buffer_id;
    int pane_id;  // the pane this view belongs to (pdfs_ is keyed by it)
    // The shared per-buffer document + annotation state (above); every pane
    // viewing this buffer points at the same one (and holds a reference).
    PdfBufferState *shared;
    // shared->doc, with a reference of its own, kept as a direct member so
    // the render/query call sites read `doc`.
    PdfDocCore * doc;
    // Value of shared->annot_generation this pane last rebuilt its raster
    // overlays for; a mismatch (a sibling pane changed the annotation set)
    // triggers a recompute of the page annotations on the next frame.
    int last_annot_generation;
    int page;  // 0-indexed anchor page
    // Vertical: device pixels (post-zoom, i.e. "on-screen" pixels) scrolled
    // into `page` from its top -- can transiently go negative or past the
    // anchor page's on-screen height; the input handlers re-base it
    // (adjusting `page`) back into range after every scroll. Horizontal:
    // same panning semantics as an image pane, clamped against the anchor
    // page's on-screen width.
    float scroll_y;
    int pan_x;
    int viewport_w, viewport_h;
    // Multiplier on top of each cached raster's already-rasterized pixels
    // (NOT on a page's native point size). 1.0 = display the last render
    // as-is. Drift outside a few percent is folded into a fresh render at a
    // new rendered_scale (rendered_scale *= zoom; zoom = 1), debounced
    // through zoom_settle_deadline, so text stays crisp; the on-screen size
    // of any page is unaffected by a rescale.
    float zoom;
    float rendered_scale;  // px per PDF point every cached raster below shares
    // When to fold `zoom` into `rendered_scale` and re-render, in the
    // monotonic clock's seconds; 0 = nothing pending.
    double zoom_settle_deadline;
    // If false, pages render with the PDF's own colours; if true (the
    // default), every rendered page is recoloured to match the editor's
    // colour scheme at texture-upload time (the UI's job). Toggled by
    // Ctrl-R.
    bool theme_colors;

    // Lazily rendered, evicted to a small band around `page` every frame.
    PdfPageRasterList rasters;
    int next_raster_generation;
    // The one page render in flight on a worker job: a heavy page (a
    // plotted mesh of tens of thousands of paths) can take far longer than
    // a frame -- rendered inline it froze the UI mid-scroll. Collected on a
    // later frame and dropped if the document or render scale changed
    // meanwhile.
    EditorPdfRender *render_job;
    int render_job_page;
    float render_job_scale;
    const PdfDocCore *render_job_doc;
    // Memoized page sizes in points (two doubles per page, by page index)
    // -- avoids repeated page-tree lookups for the size queries the
    // scroll/rebase math needs every frame while actively scrolling.
    IntMap page_size_pt;

    // --- '/' text search (the fallback in-pane prompt) ---
    // True while the user is typing a query after pressing '/' -- captures
    // all subsequent character/Backspace/Enter/Escape input instead of the
    // normal pan/zoom/page-nav keys. search_input is the in-progress query.
    bool search_active;
    Str search_input;
    // The last *submitted* query; empty means no active search / no
    // highlights. Set together with search_matches by editor_pdf_run_search.
    Str search_query;
    PdfTextHitList search_matches;  // document-wide, in page order
    // Index into search_matches the last n/p/search-submit jumped to; -1 if
    // there's no current match. Drawn more prominently than other matches.
    int search_current;

    // --- 'g' go-to-page prompt (Mode::PdfNav) ---
    bool nav_goto_active;
    Str nav_goto_input;

    // Set once the first time any page reports missing/undecodable content,
    // so the blank-page diagnostic surfaces a single time per document.
    bool content_warning_shown;

    // --- click-drag text selection (the UI's PDF pane) ---
    // Anchor/head are in device pixels at `rendered_scale` (zoom-invariant,
    // like the cached rasters), so a mid-drag zoom doesn't warp the anchor.
    // The head is kept because copying the selection has to resolve it
    // back to glyphs after the mouse has long since moved on.
    bool selecting;  // a drag is currently in progress
    int sel_page;  // page the selection lives on (-1 = none)
    double sel_anchor_dx, sel_anchor_dy;
    double sel_head_dx, sel_head_dy;
    PdfQuadList sel_quads;  // current selection, point space

    // --- vim caret (annotate mode) ---
    // A keyboard text caret over the page's text, moving over `caret_rows`
    // -- the page's glyphs grouped into VISUAL lines in reading order (top
    // to bottom, and on a two-column page down the left column, then down
    // the right; see pdf_text's GlyphRow) -- not over the raw reading
    // order in caret_glyphs. caret_row/caret_col is
    // the real position; caret_glyph is derived from it (the index into
    // caret_glyphs that pair names). Every non-empty visual row is
    // navigable, displayed equations included. -1 = no caret.
    int caret_page;
    int caret_glyph;
    PdfGlyphBoxList caret_glyphs;  // point space, caret_page's
    PdfCaretRows caret_rows;
    int caret_row, caret_col;
    bool visual_active;
    int visual_anchor_row, visual_anchor_col;
    // The page the visual selection was started on: a selection may run
    // across a page break.
    int visual_anchor_page;
    // The selection's quads per page, for a selection that spans more than
    // one. Empty for a mouse drag, which is single-page by nature and keeps
    // using sel_page/sel_quads; the draw code prefers this when it has
    // anything in it.
    PdfPageQuadsList sel_quads_pages;
    // Mode-local leader: in annotate mode, <space> starts this; the next
    // key is an annotation action (h/n/d/c/1-5/q).
    bool annot_leader;
    // Active highlight colour, an index into the highlight palette
    // (editor_pdf_highlight_color_name).
    int active_color;

    PdfAnnotTarget hover_annot;  // annotation under the mouse this frame (else valid==false)
    PdfAnnotTarget note_edit_target;  // set while the note prompt is editing/attaching (else standalone note)

    // --- annotate-mode note text entry ---
    // While true, keystrokes build up a sticky note's text; Enter commits
    // it at the current selection/match, Escape cancels.
    bool note_input_active;
    Str note_input;
    size_t note_caret;  // byte offset of the insertion caret within note_input (UTF-8 boundary)
} PdfSession;

struct EditorState;
struct BufferCore;

// -- Stores --
bool editor_pdf_is_buffer(const struct EditorState *editor, int buffer_id);
/** @brief The session of pane `pane_id`, or NULL. */
PdfSession *editor_pdf_find(const struct EditorState *editor, int pane_id);
PdfBufferState *editor_pdf_buffer(const struct EditorState *editor, int buffer_id);
size_t editor_pdf_count(const struct EditorState *editor);
PdfSession *editor_pdf_at(const struct EditorState *editor, size_t index);
size_t editor_pdf_buffer_count(const struct EditorState *editor);
PdfBufferState *editor_pdf_buffer_at(const struct EditorState *editor, size_t index);
/** @brief A new buffer state for `buffer_id` holding `doc` (taken), stamped against its file. */
PdfBufferState *editor_pdf_add_buffer(struct EditorState *editor, int buffer_id, PdfDocCore *doc);
/**
 * @brief Pane `pane_id`'s session on `buffer_id`, created (aliasing the
 * buffer's shared document) if the pane had none or showed another PDF;
 * NULL if `buffer_id` is not a PDF buffer.
 */
PdfSession *editor_pdf_ensure_session(struct EditorState *editor, int pane_id, int buffer_id);
/** @brief Any session on `buffer_id`, the active pane's first (else the lowest pane id), or NULL. */
PdfSession *editor_pdf_any_session_for_buffer(struct EditorState *editor, int buffer_id);
/** @brief Drops pane `pane_id`'s session (joining its render); the buffer state stays. */
void editor_pdf_close_pane(struct EditorState *editor, int pane_id);
void editor_pdf_free_all(struct EditorState *editor);

// -- Navigation, viewport and rasters --
void editor_pdf_goto_page_pane(struct EditorState *editor, int pane_id, int page);
/** @brief Moves every pane viewing `buffer_id` to `page` (clamped). */
void editor_pdf_goto_page(struct EditorState *editor, int buffer_id, int page);
/** @brief The `/` picker's matches for `query` in `buffer_id` (cached per query); NULL if not a PDF. */
const PdfTextHitList *editor_pdf_find_matches(struct EditorState *editor, int buffer_id, StrView query);
void editor_pdf_goto_find_match(struct EditorState *editor, int buffer_id, int index);
void editor_pdf_clear_search(struct EditorState *editor, PdfSession *sess);
void editor_pdf_page_size_pt(PdfSession *sess, int page_index, double *w, double *h);
float editor_pdf_page_screen_height(PdfSession *sess, int page_index);
void editor_pdf_fit_page(PdfSession *sess);
void editor_pdf_request_fit_page(struct EditorState *editor, int buffer_id);
void editor_pdf_resize_viewport(struct EditorState *editor, int pane_id, int w, int h);
void editor_pdf_ensure_rastered(struct EditorState *editor, int pane_id);
void editor_pdf_recompute_highlights(PdfSession *sess);
void editor_pdf_recompute_annots(PdfSession *sess);
void editor_pdf_rebase_scroll(PdfSession *sess);
void editor_pdf_clamp_pan_x(PdfSession *sess);
void editor_pdf_apply_rescale(PdfSession *sess);
void editor_pdf_settle_zoom(PdfSession *sess);
void editor_pdf_apply_zoom(PdfSession *sess, float new_zoom);
void editor_pdf_wheel(struct EditorState *editor, float dx, float dy);

// -- Search --
void editor_pdf_run_search(PdfSession *sess, StrView query);
void editor_pdf_goto_match(struct EditorState *editor, PdfSession *sess, int index);
void editor_pdf_search_command(struct EditorState *editor, StrView query);

// -- Annotations --
int editor_pdf_highlight_color_count(void);
const char *editor_pdf_highlight_color_name(int index);
void editor_pdf_set_highlight_color(struct EditorState *editor, int index);
bool editor_pdf_set_highlight_color_by_name(struct EditorState *editor, StrView name);
/** @brief Adds `a` (taken; left zeroed) to the buffer's pending annotations and marks the buffer modified. */
void editor_pdf_add_pending_annot(struct EditorState *editor, PdfSession *sess, int buffer_id, PdfMarkupAnnot *a);
void editor_pdf_enter_annotate_mode(struct EditorState *editor);
void editor_pdf_note_prompt(struct EditorState *editor);
/** @brief The hovered annotation, else the highlight the caret is in (`*out` initialised). */
void editor_pdf_active_annot_target(PdfSession *sess, PdfAnnotTarget *out);
void editor_pdf_resolve_annot_target_at_caret(PdfSession *sess, PdfAnnotTarget *out);
void editor_pdf_apply_note_to_target(struct EditorState *editor, PdfSession *sess, const PdfAnnotTarget *t, StrView text);
void editor_pdf_delete_target(struct EditorState *editor);
void editor_pdf_highlight_current_match(struct EditorState *editor);
void editor_pdf_add_note(struct EditorState *editor, StrView text);
/**
 * @brief Writes `buffer_id`'s annotation changes into `io_path` (backing the
 * original up once), reloads the document from the written bytes and
 * clears the pending sets. False with the status message set when there is
 * nothing to save or the write fails.
 */
bool editor_pdf_save_annotations(struct EditorState *editor, int buffer_id, StrView path, StrView io_path);

// -- The annotate-mode caret and selections --
void editor_pdf_load_caret_glyphs(PdfSession *sess, int page);
void editor_pdf_sync_caret_glyph(PdfSession *sess);
void editor_pdf_caret_update_visual(PdfSession *sess);
void editor_pdf_caret_ensure_visible(PdfSession *sess);
void editor_pdf_caret_move(PdfSession *sess, int cp);
void editor_pdf_caret_place_at_device(struct EditorState *editor, int pane_id, int page, double dx, double dy);
void editor_pdf_caret_toggle_visual(PdfSession *sess);
// Puts the caret on the first row, in reading order, that is on screen
// (loading the anchor page's rows if needed) without moving the view.
// Returns false when the anchor page has no text to stand on.
bool editor_pdf_caret_place_in_view(PdfSession *sess);
// Whether any of the caret's glyph is inside the viewport.
bool editor_pdf_caret_on_screen(PdfSession *sess);
// Where the annotate-mode caret is, for scripts and tests: the page,
// its row and column in reading order, the glyph's point-space box,
// and where that box sits on screen relative to the viewport's top
// (so 0 <= screen_top and screen_bottom <= viewport_h means in view).
typedef struct PdfCaretReport {
    int page, row, col, rows;
    double left, top, right, bottom;  // point space, y up
    double screen_top, screen_bottom;  // px below the viewport's top edge
    double scroll_y;                   // the anchor page's own scroll offset, px
    int viewport_h;
    Str text;  // the glyph under the caret
} PdfCaretReport;
#define PDF_CARET_REPORT_INIT {-1, -1, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, STR_INIT}
// The focused PDF pane's caret, or false when it has none (not a PDF
// pane, not in annotate mode, or a page with no text). `*out` must be
// initialised (PDF_CARET_REPORT_INIT); on true it is overwritten, its
// `text` replaced (the caller frees it), on false it is left alone.
bool editor_pdf_caret_state(struct EditorState *editor, PdfCaretReport *out);
// Applies one annotate-mode caret key to the focused PDF pane exactly
// as typing it would: h/l/j/k/w/b/e/0/$ motions, g (gg) and G, and v.
// False (and nothing done) outside annotate mode or for any other key.
bool editor_pdf_caret_key(struct EditorState *editor, int cp);
/** @brief The selected text (`*out` replaced; empty when nothing is selected). */
void editor_pdf_selection_text(const PdfSession *sess, Str *out);
int editor_pdf_selection_page(const PdfSession *sess);
void editor_pdf_yank_selection(struct EditorState *editor, PdfSession *sess);
bool editor_pdf_yank_current_selection(struct EditorState *editor);
void editor_pdf_text_under_annot(PdfSession *sess, const PdfAnnotTarget *t, Str *out);
void editor_pdf_newest_pending_highlight(const PdfSession *sess, int page, PdfAnnotTarget *out);
/** @brief The passage a K/C question is about (selection, highlight here, newest highlight on the page). */
bool editor_pdf_ask_passage(PdfSession *sess, Str *text, int *page, Str *source);
void editor_pdf_ask_about_selection(struct EditorState *editor, PdfSession *sess, int how);
void editor_pdf_annot_leader_action(struct EditorState *editor, PdfSession *sess, int cp);

// -- Reload --
/** @brief Re-decodes `bytes` into `buffer_id`'s document in place, resetting (or with `keep_view` keeping) every pane's view. */
void editor_pdf_reload_buffer(struct EditorState *editor, int buffer_id, const unsigned char *bytes, size_t len, bool keep_view);
void editor_pdf_stamp_buffer(struct EditorState *editor, PdfBufferState *bs);
void editor_pdf_tick_auto_reload(struct EditorState *editor, double now);

// -- Keys --
void editor_pdf_handle_input(struct EditorState *editor);
void editor_pdf_handle_note_input(struct EditorState *editor, PdfSession *sess);
void editor_pdf_handle_search_input(struct EditorState *editor, PdfSession *sess);
void editor_pdf_handle_nav_goto_input(PdfSession *sess);

// -- Host (the editor core, defined in pure_c/editor_pdf_impl.c) --
int editor_pdf_host_current_pane(const struct EditorState *editor);
int editor_pdf_host_current_buffer(const struct EditorState *editor);
int editor_pdf_host_active_pane(const struct EditorState *editor);
/** @brief Buffer `buffer_id`, or NULL when out of range. */
struct BufferCore *editor_pdf_host_buffer(struct EditorState *editor, int buffer_id);
/** @brief The buffer's resolved file path, "" for none (*out replaced). */
void editor_pdf_host_buffer_path(const struct EditorState *editor, int buffer_id, Str *out);
void editor_pdf_host_stat(StrView path, DiskStamp *out);
void editor_pdf_host_enter_command(struct EditorState *editor);
/** @brief Opens the leader (which-key) menu if any bindings exist; false when there are none. */
bool editor_pdf_host_leader(struct EditorState *editor);
/** @brief Puts `text` in the unnamed and "0 registers (characterwise) and the system clipboard. */
void editor_pdf_host_yank(struct EditorState *editor, StrView text);
bool editor_pdf_host_lua_has(const struct EditorState *editor, const char *fn);
/** @brief Calls Lua global `fn` with the first `nargs` (2 or 3) strings; a no-op without Lua. */
void editor_pdf_host_lua_call(struct EditorState *editor, const char *fn, int nargs, StrView a, StrView b, StrView c);

#endif  // MEP_EDITOR_PDF_H
