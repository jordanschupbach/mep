#ifndef MEP_EDITOR_STATE_H
#define MEP_EDITOR_STATE_H

#include "editor_notify.h"
#include "editor_buffer_core.h"
#include "editor_org.h"
#include "editor_layout_state.h"
#include "editor_theme.h"
#include "editor_exec_state.h"
#include "base/map.h"
#include "pure_c/editor_core_types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EDITOR_HOVER_FOCUS_VISIBLE_ROWS 30

#ifdef __cplusplus
enum class Mode : int {
#define MEP_EDITOR_MODE(cxx, c) cxx,
#else
typedef enum EditorMode {
#define MEP_EDITOR_MODE(cxx, c) EDITOR_MODE_##c,
#endif
    MEP_EDITOR_MODE(Normal, NORMAL)
    MEP_EDITOR_MODE(Insert, INSERT)
    MEP_EDITOR_MODE(Visual, VISUAL)
    MEP_EDITOR_MODE(VisualLine, VISUAL_LINE)
    MEP_EDITOR_MODE(VisualBlock, VISUAL_BLOCK)
    MEP_EDITOR_MODE(Command, COMMAND)
    MEP_EDITOR_MODE(SearchForward, SEARCH_FORWARD)
    MEP_EDITOR_MODE(SearchBackward, SEARCH_BACKWARD)
    // Modal overlay interactions (NVIM_PARITY_PLAN.md Part I Phase 3):
    // take over input until confirmed/cancelled, then restore whatever
    // mode was active before they opened.
    MEP_EDITOR_MODE(Prompt, PROMPT)
    MEP_EDITOR_MODE(Confirm, CONFIRM)
    MEP_EDITOR_MODE(Select, SELECT)
    // Read-only informational float (NVIM_PARITY_PLAN.md Phase 17 gap:
    // git-gutter's "preview hunk"): shows text and closes on the very
    // next keypress -- no callback, unlike Prompt/Confirm/Select above.
    MEP_EDITOR_MODE(Preview, PREVIEW)
    // The org block settings popup (TODO.org "org settings"): the header
    // arguments of one `#+begin_src`/`#+begin_example` block, each row
    // typed as a dropdown, a number or free text. Navigated in a
    // normal-mode idiom (h/j/k/l between rows, Enter/i to edit the
    // focused one), and unlike the overlays above it writes straight
    // into the buffer as each edit is committed rather than handing a
    // result back through a callback. See Editor::BeginOrgBlockSettings.
    MEP_EDITOR_MODE(OrgBlockSettings, ORG_BLOCK_SETTINGS)
    // A focused Sidebar (Part I Phase 7) takes over input the same way,
    // navigating its flattened section/widget list.
    MEP_EDITOR_MODE(Sidebar, SIDEBAR)
    // The fuzzy picker (Part I Phase 8): prompt + live-filtered list.
    MEP_EDITOR_MODE(Picker, PICKER)
    // Roam backlink-graph view (Part VIII Phase 37's flagged gap, closed):
    // a full-screen node-link diagram, fuzzy-filterable like Picker but
    // navigating a 2D ring layout instead of a flat list. See
    // Editor::OpenRoamGraph.
    MEP_EDITOR_MODE(RoamGraph, ROAM_GRAPH)
    // Whichkey (Part II Phase 11): collects keys after the leader, showing
    // what's registered under the accumulated prefix; executes on an exact
    // unique match.
    MEP_EDITOR_MODE(WhichKey, WHICH_KEY)
    // Hints (Part III Phase 13): HintChar waits for the target character to
    // search for; HintLabel then collects the 1-2 char label picking which
    // occurrence to jump to.
    MEP_EDITOR_MODE(HintChar, HINT_CHAR)
    MEP_EDITOR_MODE(HintLabel, HINT_LABEL)
    // Quick jump (TODO.org "quickjump capability"): a flash.nvim/leap-style
    // typed-query jump. Unlike HintChar/HintLabel above, there's no
    // separate label phase -- every keystroke is either a label (jump) or
    // one more query character (narrow), see Editor::BeginQuickJump.
    MEP_EDITOR_MODE(QuickJump, QUICK_JUMP)
    // A focused `:terminal`/`:term` pane (Part VI Phase 27+): keystrokes
    // are encoded and forwarded live to the PTY-backed shell/program
    // instead of editing a buffer, the way Insert mode edits one. See
    // Editor::HandleTerminalInput.
    MEP_EDITOR_MODE(Terminal, TERMINAL)
    // A focused image-viewer pane (an ImageSession buffer -- see below):
    // plain h/j/k/l and the arrow keys pan the decoded image instead of
    // moving a text cursor over Buffer::lines (which stays a dummy single
    // empty line for an image buffer, same as a terminal's). Unlike
    // Mode::Terminal, this does NOT capture every keystroke -- ':' and the
    // leader key are explicitly forwarded (see Editor::HandleImageInput)
    // so the command line and whichkey/leader mappings (including the
    // buffer picker) keep working while parked on an image; there's simply
    // nothing meaningful for any other key to do.
    MEP_EDITOR_MODE(Image, IMAGE)
    // A focused in-pane image editor (an ImageEditorSession buffer, opened
    // by pressing 'e' on a Mode::Image pane -- see IMAGE_EDITOR.md and
    // Editor::EnterImageEditor). Unlike Mode::Image this DOES capture the
    // tool hotkeys/brush-size/[u]ndo keys (see Editor::HandleImageEditor-
    // Input); mouse painting/dragging on the canvas itself is driven from
    // main.cpp's DrawPane the same way pane-border/scrollbar dragging is
    // (see g_pane_drag's own comment) rather than through this dispatch,
    // since only DrawPane knows the pane's screen-space rect each frame.
    // ':' and the leader key are still forwarded, same as Mode::Image.
    MEP_EDITOR_MODE(ImageEditor, IMAGE_EDITOR)
    // A focused in-pane 3D modeler (a Model3DSession buffer -- see below,
    // opened for .obj/.gltf/.glb/.iqm/.vox/.m3d/.blend -- see MODEL3D.md and
    // Editor::OpenModel3DInPlace). Unlike Mode::Image/Mode::ImageEditor's
    // view/edit split, there is no separate passive viewer mode: these
    // formats land directly in the full editor, since MODEL3D.md's whole
    // point is that a Blender file should open ready to edit. Captures tool
    // hotkeys/undo keys the same way Mode::ImageEditor does (see Editor::
    // HandleModel3DInput); camera orbit/pan/zoom-drag on the viewport itself
    // is driven from main.cpp's DrawPane, same reasoning as ImageEditor's
    // own canvas painting (only DrawPane knows the pane's screen-space rect
    // each frame). ':' and the leader key are still forwarded.
    MEP_EDITOR_MODE(Model3D, MODEL3_D)
    // A focused in-pane 2D sketcher (a CadSketchSession buffer -- see
    // below; plans/CAD_FEM_PLAN.md Part D.5). The CAD lineage's front
    // end: geometry placed with single keys, constraints applied by
    // picking and pressing a key, dimensions typed into Mode::Prompt.
    //
    // It owns no geometry logic of its own. Every key ends in a call to
    // one of the Editor::CadSketch* methods below, which are the same
    // ones the Lua and agent-RPC surfaces call -- so anything the mouse
    // can do, a script can do, and the two cannot drift apart because
    // there is only one implementation. Panning and the rubber-band
    // preview are driven from main.cpp's DrawPane, same reasoning as
    // Mode::ImageEditor's canvas: only DrawPane knows the pane's
    // screen-space rect each frame. ':' and the leader key are still
    // forwarded.
    MEP_EDITOR_MODE(CadSketch, CAD_SKETCH)
    // A CAD part open in a pane (plans/CAD_FEM_PLAN.md Part F.5): the
    // feature tree down the side, the body it rebuilds to in the middle.
    // Same rule as CadSketch above -- every key here goes through one of
    // the Editor::Cad* methods, so a part built by hand and one built by
    // a script take the same path.
    MEP_EDITOR_MODE(Cad, CAD)
    // A focused viewer pane (plans/CAD_FEM_PLAN.md Part L): a scene a
    // script built, a camera to turn it with and a time to scrub. Same
    // rule again -- every key goes through an Editor::Viewer* method, so
    // the slider and `view.time` are the same operation.
    MEP_EDITOR_MODE(Viewer, VIEWER)
    // A focused PDF-viewer pane (a PdfSession buffer -- see below): same
    // shape as Mode::Image (h/j/k/l pan, ':'/leader forwarded, everything
    // else a no-op) plus zathura-style screenful scrolls (Ctrl-f/Ctrl-b/
    // PageDown/PageUp) and gg/G page jumps since PDF content is paginated.
    // See Editor::HandlePdfInput.
    MEP_EDITOR_MODE(Pdf, PDF)
    // Vim-like page-navigation sub-mode over a focused PDF pane, entered
    // with 'n' from Mode::Pdf (Editor::HandlePdfInput serves both modes):
    // count-prefixed Space/Shift-Space screenful scrolls (zathura's
    // sc_scroll FULL_DOWN/FULL_UP), a 'g' go-to-page prompt
    // (PdfSession::nav_goto_active), d/u half-page scrolls and f/b page
    // jumps.
    // Escape returns to Mode::Pdf. A distinct Mode value rather than a
    // PdfSession flag for the same reason Office/Sheet split their
    // Normal/Insert variants (see the comment above Mode::OfficeNormal):
    // it's a different key-handling regime, not a text-input capture. Like
    // those modes, a pane refocus always re-enters at plain Mode::Pdf
    // (SyncModeToActivePaneBuffer), never resumes mid-nav.
    MEP_EDITOR_MODE(PdfNav, PDF_NAV)
    // Annotation sub-mode over a focused PDF pane, entered with 'a' from
    // Mode::Pdf (Editor::HandlePdfInput serves it too, like PdfNav): single
    // keys create/color highlights and notes over the current text
    // selection or search match -- h highlight, n note (opens a text
    // prompt), 1-5 pick a highlight colour, c cycle colour. Movement
    // (j/k/h/l, scroll) still works. Escape returns to Mode::Pdf. Same
    // "distinct key regime, refocus re-enters plain Pdf" rationale as
    // PdfNav.
    MEP_EDITOR_MODE(PdfAnnotate, PDF_ANNOTATE)
    // A focused video-playback pane (a VideoSession buffer -- see below,
    // opened for a `.mov` file written by mov::WriteMovFile, see
    // ANIMATION_VIDEO_PLAN.md Phase 5). Same "flat viewer, ':'/leader
    // forwarded, everything else a no-op" shape as Mode::Image/Pdf: Space
    // toggles play/pause, Left/Right step one frame (pausing playback if
    // it was running, like scrubbing in any ordinary video player). See
    // Editor::HandleVideoInput.
    MEP_EDITOR_MODE(Video, VIDEO)
    // A focused HTML-preview pane (an HtmlSession buffer -- see below,
    // opened by mep.browse_command's in-pane default via mep.html_open,
    // kBuiltinTextTools). Same shape as Mode::Image/Pdf (h/j/k/l scroll,
    // ':'/leader forwarded, everything else a no-op): a read-only rendered
    // view, not an editor over the page's markup -- plain :e on the same
    // .html file still opens it as ordinary editable text (this pane is
    // never reachable from LoadFile's extension dispatch the way Image/
    // Pdf/Office/Sheet are, precisely so :e keeps editing the source).
    // See Editor::HandleHtmlInput.
    MEP_EDITOR_MODE(Html, HTML)
    // A focused music-player pane (a MusicSession buffer -- see below,
    // opened by the :music command). Drills an artist/album/song folder
    // hierarchy (metadata is the folder names, no ID3) with a transport bar
    // (prev/play-pause/next + volume). Same "':'/leader forwarded, own keys
    // otherwise" shape as Mode::Video: j/k move the list cursor, Enter drills
    // or plays, Backspace/h goes up, Space play/pause, n/p next/prev, +/-
    // volume. See Editor::HandleMusicInput.
    MEP_EDITOR_MODE(Music, MUSIC)
    // A focused :exec pane (an ExecAppSession buffer, opened by :exec):
    // another program's own window fills the pane's text area, the way a
    // mepml exec-gui block's fills its results. Enter or i hands the program
    // the keyboard (Ctrl-\ or a click outside its window takes it back);
    // ':' and the leader stay mep's; r starts it again once it has ended.
    // See Editor::HandleExecAppInput.
    MEP_EDITOR_MODE(ExecApp, EXEC_APP)
    // A focused YouTube-player pane (a YoutubeSession buffer -- see below,
    // opened by the :youtube command or the tab bar's YouTube button).
    // Searches and resolves through YouTube's InnerTube API, then downloads
    // and decodes the chosen video in-process (mp4_player.h: mep's own
    // MP4 demuxer, H.264 and AAC decoders) and draws it itself (no browser,
    // no embedded window). Same "':'/leader forwarded, own keys otherwise"
    // shape as Mode::Music: / or s search, o open a URL, j/k pick a
    // result, Enter play, Space pause, h/l seek, n/p next/prev result,
    // +/- volume, m mute, 0-9 jump, q close. See Editor::HandleYoutubeInput.
    MEP_EDITOR_MODE(Youtube, YOUTUBE)
    // A focused pane showing a sidebar's content as an ordinary tabbable
    // buffer (mep.sidebar_open_pane, sidebar_pane_buffers_ below) rather
    // than docked to a screen edge (Mode::Sidebar) -- e.g. the R language
    // UI mode's Plot/Data/Help/Objects/Packages/History (kBuiltinLanguageUiR)
    // so they can be split/moved/tab-cycled/merged with mod1's usual pane
    // chords like any other buffer. Same flat-list navigation as
    // Mode::Sidebar (j/k/gg/G move a row cursor, Enter/click activates a
    // widget's on_click) via Editor::HandleSidebarPaneInput, but with its
    // own cursor (sidebar_pane_cursor_) and none of Mode::Sidebar's
    // docked-only concepts (popout, q-to-close, overlay_previous_mode_,
    // ':'/leader forwarding -- like Mode::Sidebar, this captures all
    // regular key input; closing this view is an ordinary pane/tab close,
    // mod1+d, not a dedicated key of its own). See DrawPane's sidebar-
    // pane-buffer branch (main.cpp) for how
    // it's rendered, sharing SidebarLine/FlattenSidebar/ActivateSidebarLine
    // with the docked path rather than duplicating them.
    MEP_EDITOR_MODE(SidebarPane, SIDEBAR_PANE)
    // A focused WYSIWYG office-document pane (an OfficeSession buffer --
    // see below, opened for .docx/.odt). Unlike Image/Pdf's single flat
    // mode, this is a real modal editor over rich-text paragraphs -- three
    // separate Mode values mirroring the main buffer's own Normal/Insert/
    // Visual split (not a sub-state flag inside one mode), because it has
    // the same three behaviorally distinct key-handling regimes the main
    // buffer does. Navigation/motions operate on whole paragraphs as the
    // "logical line" (h/l move within a paragraph's flat text, j/k move
    // to the prev/next paragraph, gg/G to the first/last) -- matching how
    // the main text buffer itself has no soft-wrap-aware motions either,
    // even though a paragraph is word-wrapped across several *visual*
    // lines for display; cursor hit-testing for the visual caret position
    // is a main.cpp rendering concern, not a motion-logic one. See
    // Editor::HandleOfficeNormalInput/HandleOfficeInsertInput/
    // HandleOfficeVisualInput.
    MEP_EDITOR_MODE(OfficeNormal, OFFICE_NORMAL)
    MEP_EDITOR_MODE(OfficeInsert, OFFICE_INSERT)
    MEP_EDITOR_MODE(OfficeVisual, OFFICE_VISUAL)
    // A focused spreadsheet pane (a SheetSession buffer -- see below,
    // opened for .xlsx/.ods/.csv). Mirrors the Office pane's three-Mode
    // Normal/Insert/Visual split for the same reason (a real modal editor,
    // not a flat single-mode viewer), but SheetVisual selects a
    // rectangular *cell range* rather than a text span, and unlike
    // Office's word-wrap-oblivious-but-still-1D paragraph navigation,
    // grid navigation is genuinely 2D (h/l move columns, j/k move rows).
    // See Editor::HandleSheetNormalInput/HandleSheetInsertInput/
    // HandleSheetVisualInput.
    MEP_EDITOR_MODE(SheetNormal, SHEET_NORMAL)
    MEP_EDITOR_MODE(SheetInsert, SHEET_INSERT)
    MEP_EDITOR_MODE(SheetVisual, SHEET_VISUAL)
    // A focused presentation pane (a PresSession buffer -- a .pptx/.odp in
    // the WYSIWYG slide editor, see below). PresNormal works on objects:
    // select, move and resize shapes with the mouse or the keys, add and
    // remove slides and shapes. PresInsert types into the selected shape's
    // text. See Editor::HandlePresNormalInput/HandlePresInsertInput and
    // main.cpp's DrawPresPane.
    MEP_EDITOR_MODE(PresNormal, PRES_NORMAL)
    MEP_EDITOR_MODE(PresInsert, PRES_INSERT)
    // A focused Kanban-board pane (a KanbanSession, see below -- opened via
    // ":Kanban" on a .org buffer, closed back to plain text via ":Org").
    // Unlike Image/Pdf/Sheet/Office, the underlying Buffer::lines is NOT a
    // dummy stand-in for a separate binary model -- it's the buffer's real,
    // saved org text the whole time (see org_doc.h's top comment); a
    // KanbanSession is a disposable parsed-outline + UI-state cache layered
    // over it. hjkl move focus across columns/cards; 'i'/Enter enters
    // KanbanInsert to rename the focused card's title; 'n' appends a new
    // card; 'x'/'dd' deletes the focused card's whole subtree. See
    // Editor::HandleKanbanNormalInput/HandleKanbanInsertInput.
    MEP_EDITOR_MODE(KanbanNormal, KANBAN_NORMAL)
    MEP_EDITOR_MODE(KanbanInsert, KANBAN_INSERT)
    // A focused Gantt-chart pane (a GanttSession, see below -- opened via
    // ":Gantt"). Same "real org text, disposable outline cache" model as
    // Kanban. Up/down moves the focused row, left/right pans the date
    // axis, +/- zooms; card/bar dragging (main.cpp's
    // UpdateGanttMouseInteraction) reschedules/resizes/creates a deadline;
    // double-clicking a row's label (or 'i') enters GanttInsert to rename
    // it. See Editor::HandleGanttNormalInput/HandleGanttInsertInput.
    MEP_EDITOR_MODE(GanttNormal, GANTT_NORMAL)
    MEP_EDITOR_MODE(GanttInsert, GANTT_INSERT)
    // The hover-doc popup (ShowHover/DrawHoverPopup) with the cursor
    // parked inside its own text as a small read-only pseudo-buffer --
    // entered via Editor::EnterHoverFocus (Lua: mep.hover_focus_enter,
    // wired to pressing 'K' twice more at the same spot once hover is
    // already open -- see kBuiltinLsp's mep.lsp_hover), so the popup's
    // content can be navigated/selected/yanked with ordinary hjkl/v/V/y
    // instead of only being readable. Escape cancels an active selection
    // first, then on a second Escape leaves focus back to Mode::Normal
    // (Editor::HandleHoverFocusInput) -- the real buffer's cursor is never
    // touched while focused, so MaybeDismissHover's usual "cursor moved"
    // dismissal doesn't fire until the *next* Escape closes the popup for
    // real. See Editor::HandleHoverFocusInput.
    MEP_EDITOR_MODE(HoverFocus, HOVER_FOCUS)
#undef MEP_EDITOR_MODE
#ifdef __cplusplus
};
using EditorMode = Mode;
#else
} EditorMode;
#endif

// The physical modifier mod1 is (mep.set_mod1; editor_normal.c).
#ifdef __cplusplus
enum class EditorModKey : int { Alt, Control, Shift, Super };
#else
typedef enum EditorModKey { EDITOR_MOD1_ALT, EDITOR_MOD1_CONTROL, EDITOR_MOD1_SHIFT, EDITOR_MOD1_SUPER } EditorModKey;
#endif

// One mod1+key binding (RegisterMod1Mapping): `repeat` lets a held key
// re-fire it, `normal_only` limits it to Normal mode.
typedef struct EditorMod1Mapping {
    int lua_ref;
    bool repeat;
    bool normal_only;
} EditorMod1Mapping;

// Per-key state for editor_normal_input's motion-repeat timer (see its
// own comment for the wasm/webview lag the hjkl half originally
// existed to fix). Index: 0=h, 1=j, 2=k, 3=l, 4=Left, 5=Down, 6=Up,
// 7=Right -- the arrows run through the same timer as the letters so
// one :set caretdelay/caretrate governs both. They differ only in
// where the *initial* press comes from: a letter arrives as a
// gfx::GetCharPressed() codepoint, an arrow (which never produces a
// char event) as gfx::IsKeyPressed.
typedef struct EditorMotionRepeat {
    // GetTime() this key was last observed to go down (IsKeyDown
    // false -> true), or -1 while it's up. A *duration* below some
    // threshold is deliberately not enough on its own to call this a
    // "hold" -- see editor_normal_input's own comment on why -- this
    // only becomes meaningful once (now - down_since) clears
    // kMotionHoldConfirmSec.
    double down_since;
    // GetTime() until which a queued repeat of this key should be
    // discarded rather than acted on -- extended every frame the key
    // is down and the hold is confirmed, so it's always fresh at the
    // moment of release; left alone (not reset) once release starts
    // it counting down, so a late-arriving stale notification within
    // that window gets discarded even though the key itself has
    // already gone back up.
    double discard_until;
    // GetTime() this key last actually moved the cursor via the fast
    // path, or -1.0 if it hasn't fired yet during the current hold.
    // Without this, a confirmed hold moved the cursor once per
    // rendered frame -- which on a high-refresh display meant a caret
    // running at the monitor's refresh rate (165/s on a 165Hz panel,
    // against a system repeat rate of 50/s) and, worse, a different
    // speed on every machine. Gated here to ResolveCaretRepeat()'s
    // interval instead, which is frame-rate independent. Advanced by
    // exactly one interval per fire rather than reset to the current
    // time, so the average rate is the configured one instead of the
    // frame grid's nearest divisor of it -- see the fire site.
    double last_move_time_;
    // Set when this key has already moved the cursor once since it
    // last went down, by way of its initial press rather than the
    // timer -- the gfx::GetCharPressed() queue for a letter, or
    // gfx::IsKeyPressed for an arrow. Cleared when the key goes down
    // fresh and when it comes back up, so it only ever describes the
    // hold in progress.
    //
    // It does two jobs. The first: suppress the timer's own first
    // fire, because a hold whose
    // duration lands close to kMotionHoldConfirmSec can have a real
    // OS-repeat notification for this same tap still in flight when
    // the fast path's *own* first (unconditional) fire lands on a
    // later frame -- without this, both count as separate moves for
    // what was one continuous tap (confirmed empirically: a hold a
    // few ms past the threshold moved 2-3 rows/columns instead of 1,
    // reproducing when the OS's own key-repeat delay is close to
    // the confirm threshold, as this sandbox's 200ms/200ms is). The
    // fast path checks and immediately clears this rather than gating
    // on last_move_time_/the repeat interval (which can be shorter
    // than a frame, so it can't bridge a real ~16ms frame gap), so
    // only that one transition fire is skipped; normal interval-paced
    // repeat resumes the very next frame.
    //
    // The second: once the initial press has moved, every *OS*
    // auto-repeat notification for the same still-held key is
    // discarded (see the drain loop's discard check) instead of
    // moving the caret at the OS's rate. Without that, a caretdelay
    // longer than the OS's own repeat delay would leave the system
    // repeating through the queue during the gap before mep's timer
    // takes over, so the caret would start at the OS rate and then
    // change speed mid-hold.
    bool queue_moved_since_down_;
} EditorMotionRepeat;

#define EDITOR_MOTION_REPEAT_KEYS 8
#define EDITOR_MACRO_REGISTERS 26

// A recorded key sequence (`.` and macros): codepoints plus the negative
// ReplayKey sentinels.
typedef ARRAY(int) EditorKeyList;

// Scalar editor state shared between the C core and the C++ editor shell.
typedef struct EditorState {
    int notebook_figure_pane_id_;   // the split NotebookOpenFigure opened, reused while it lives
    // The renderer's current font metrics (SetRenderCharMetrics), in
    // pixels. Defaults match the built-in font at its default size so
    // anything measuring a texture's reserved height before the first
    // frame is drawn (and the headless tests, which never draw one)
    // still gets a sane answer.
    double render_char_width_;
    double render_line_height_;
    // Fractional-notch carry-over for each discrete-stepping content
    // type's WheelScroll* above -- see WheelSteps' own comment. Pixel-
    // based content (Pdf/Image/Html scroll_y/pan_x/pan_y) needs no
    // accumulator since it can apply a fractional wheel delta directly.
    float wheel_accum_text_row_, wheel_accum_text_col_;
    float wheel_accum_office_para_, wheel_accum_office_col_;
    float wheel_accum_sheet_row_, wheel_accum_sheet_col_;
    float wheel_accum_term_;
    float wheel_accum_sidebar_;
    // Hover targets for this frame's wheel gesture -- see
    // SetWheelHoverTarget's own comment. Not persisted with a session:
    // main.cpp rewrites both every frame.
    int wheel_hover_pane_id_;
    int wheel_hover_sidebar_id_;
    IntMap terminals_;
    IntMap images_;
    IntMap image_editors_;
    IntMap music_sessions_;
    IntMap video_sessions_;
    StrMap inline_videos_;
    IntMap youtube_sessions_;
    IntMap sheetdocs_;
    IntMap sheet_text_stash_;
    IntMap presdocs_;  // PresSession * by buffer id (editor_pres.h)
    IntMap officedocs_;  // OfficeSession * by buffer id (editor_office.h)
    IntMap htmldocs_;  // HtmlSession * by buffer id (editor_html.h)
    IntMap notebooks_;  // NotebookSession * by buffer id (editor_notebook.h)
    IntMap pdfs_;  // PdfSession * by pane id (editor_pdf.h)
    IntMap pdf_buffers_;  // PdfBufferState * by buffer id (editor_pdf.h); its presence is what IsPdfBuffer tests
    IntMap model3d_sessions_;  // Model3DSession * by buffer id (editor_model3d.h)
    IntMap cad_sketch_sessions_;  // CadSketchSession * by buffer id (editor_cad.h)
    IntMap cad_sessions_;  // CadSession * by buffer id (editor_cad.h)
    IntMap viewer_sessions_;  // ViewerSession * by buffer id (editor_cad.h)
    // Which org view each .org buffer shows (an int EditorOrgViewMode by
    // buffer id; absent = Text). Separate from the session maps below: a
    // buffer can keep a cached Kanban AND Gantt session (never reaped, so
    // toggling back in keeps focus/zoom) while only one, or neither, is
    // its active view (editor_orgview.h).
    IntMap org_view_mode_;
    IntMap kanban_views_;  // KanbanSession * by buffer id
    IntMap gantt_views_;   // GanttSession * by buffer id
    StrMap notebook_exported_figures_;  // figure files editor_notebook_export_figures wrote: the only ones it removes
    int next_mepml_term_;
    struct EditorMepmlStyles *mepml_styles_;  // editor_mepml.h; created on first use
    struct EditorMailCache *mail_cache_;
    struct EditorMailFolders *mail_folders_;
    struct EditorMailAccounts *mail_accounts_;
    StrMap mail_drafts_;
    StrMap mail_secrets_;
    uint64_t mail_secret_epoch_;
    int mail_signin_job_;
    bool mail_vault_unlocking_;
    IntMap mail_sessions_;
    int mail_namespace_;
    bool mail_sending_;
    EditorExecEntries exec_apps_;
    EditorExecCloseQueue exec_apps_closing_;
    int exec_app_focus_;  // the :exec buffer whose program holds the keyboard, or -1
    int mepml_gui_focus_;  // the GUI run holding the keyboard, or -1
    int mepml_term_focus_;  // the run the keyboard goes to while mode_ is Terminal
    // The viewer a running script belongs to, so that mep.view_* can
    // default to it. -1 when no script is running.
    int viewer_running_;
    // When TickPdfAutoReload last stat()ed the open PDFs (its own clock).
    double pdf_watch_checked_;
    float wheel_accum_pres_;
    // Ctrl-\ Ctrl-N (the exit-terminal-mode chord, matching Vim/Neovim's
    // own convention) needs one key of lookahead: a bare Ctrl-\ has to
    // reach the child (some programs bind it, e.g. SIGQUIT) unless the
    // *next* key turns out to be Ctrl-N. True while that first half is
    // still pending a decision.
    bool terminal_pending_ctrl_bs_;
#ifdef __cplusplus
    mep_cxx::ListField<Project> projects_;
    mep_cxx::OwnedPtr<SplitNode> float_node_;
#else
    LayoutProjects projects_;
    SplitNode *float_node_;
#endif
#ifdef __cplusplus
    mep_cxx::ListField<Buffer *> buffers_;
#else
    EditorBufferTable buffers_;
#endif
    int active_project_;
    int next_workspace_id_;
    int next_project_id_;
    // Global (not per workspace) so agent-rpc's bare pane ids stay unique
    // across the whole editor.
    int next_pane_id_;
    // Same global-uniqueness argument as next_pane_id_ (Tab::id's comment).
    int next_tab_id_;
    bool restore_workspaces_;
    bool restore_layouts_;
    // Zero-based virtual cursor for the startup dashboard's action rows.
    // It deliberately is not the empty buffer's real cursor.
    int dashboard_selection_;
    bool session_enabled_;
    uint64_t last_layout_fingerprint_;
    double layout_dirty_since_;
    bool layout_dirty_;
    bool persistence_primed_;
    struct WorkspaceFoldIndex *saved_folds_;
    int workspace_change_epoch_;
    int next_namespace_id_;
    bool spell_enabled_;
    const char *current_theme_name_;
    StrMap current_theme_groups_;
    int theme_epoch_;  // bumped by ApplyTheme; see ThemeEpoch()'s own comment
    // R (Replace mode): true while Mode::Insert should overwrite instead of
    // insert. Kept as a flag on top of Mode::Insert rather than a distinct
    // Mode value, since every other mode check in the codebase only cares
    // about "is this Insert-like" -- reset on EnterInsert()/EnterNormal().
    bool replace_mode_;
    // Insert-mode Ctrl-O (distinct from Normal-mode Ctrl-O's jumplist --
    // Vim itself disambiguates the two purely by which mode you're in when
    // you press it): drops into Mode::Normal for exactly one command, then
    // hops back to Insert automatically. Set when Ctrl-O is pressed in
    // Insert; ProcessNormalKey checks it after every dispatched key (the
    // same "is a command still mid-flight" test it already uses for change
    // recording) and flips back once the one command has actually finished.
    bool insert_one_shot_normal_;
    // Remembers whether Replace mode (`R`) was active before the one-shot
    // started, since EnterNormal() unconditionally clears replace_mode_ --
    // restored when hopping back to Insert so `R<C-o>...` resumes as Replace,
    // not plain Insert.
    bool insert_one_shot_was_replace_;
    // Insertion caret for prompt_input_, a byte offset kept on UTF-8
    // boundaries (like HandlePdfNoteInput's note_caret), so Left/Right/Home/
    // End/Delete edit mid-string instead of only appending at the end. Set to
    // the end of the default text by BeginPrompt/BeginPromptNative.
    size_t prompt_cursor_;
    int prompt_callback_ref_;
    // Masked/hidden-echo input (e.g. an API key prompt): the real typed
    // text still lives in prompt_input_ (and is what on_done_ref receives
    // unchanged) -- only main.cpp's DrawPromptOverlay renders '*' in its
    // place when this is set. See mep.ui_input's opts.masked/opts.password.
    bool prompt_masked_;
    bool confirm_default_yes_;
    // Destructive-action confirm: DrawConfirmOverlay renders the box red with
    // a warning header so the user can't gloss over an irreversible delete.
    bool confirm_danger_;
    int confirm_callback_ref_;
    int select_index_;
    int select_callback_ref_;
    // mep.ui_select's opts.on_key: every printable key the overlay does
    // not already spend on navigation (j/k, Ctrl-N/Ctrl-P, arrows) or on
    // Enter/Escape is handed to this ref along with the highlighted item's
    // own index, so a caller can hang extra actions off the list without
    // the overlay needing to know what they are (the LSP diagnostics
    // popup's "y" = copy this message to the clipboard is the first).
    // The overlay stays open across one; it is unrefed alongside
    // select_callback_ref_ so a cancelled select leaks neither.
    int select_on_key_ref_;
    // The one key this preview answers to rather than closing on -- see
    // SetPreviewAction. 0 when it has none.
    int preview_action_key_;
    int preview_action_ref_;
    // MepSettings only: the on_change(key, value) callback, as a Lua
    // registry ref. 0 = none. Released in CloseOrgBlockSettings.
    int settings_change_ref_;
    // The block the popup is editing. The buffer id is kept so an edit
    // can never land in a different buffer than the one the gear was
    // clicked on, and the `#+begin_` row is where a new argument goes
    // (and what the rows are reread from).
    int org_settings_buffer_;
    int org_settings_begin_row_;
    int org_settings_index_;
    // Which choice the highlight is on, and the typed text narrowing the
    // list. -1 means no list is open, which is what distinguishes a
    // list_popup row being edited from every other kind of row being
    // edited -- the two states share org_settings_editing_.
    int org_settings_list_index_;
    // Whether a list is up at all, which is NOT "index >= 0": a filter
    // that matches nothing leaves an open list with no highlight (the
    // state allow_custom commits from), and that list still has to own
    // Escape and Enter.
    bool org_settings_list_open_;
    // Editing the focused row's value rather than just sitting on it:
    // j/k then step a number or cycle a dropdown instead of moving, and
    // typing goes into the field.
    bool org_settings_editing_;
    // The caret within org_settings_pending_, in bytes, for a text row.
    // Text rows used to only append and backspace from the end, which a
    // one-word filename survives and a paragraph of prompt does not.
    size_t org_settings_pending_cursor_;
    // The rows (EditorSettingRow, editor_org.h) and the title.
    // `settings_source_` says which thing the popup is editing; reset to
    // OrgBlock when the popup closes, so a stale Settings session can never
    // make an org block's committed value go to a dead Lua ref.
    // The open drop-down's filter (a list_popup row entered with Enter),
    // and what the row held when it opened, so cancelling can put back a
    // value live_preview already applied to the whole UI. The staged value
    // while editing -- written to the buffer only when the edit is
    // committed, so one option changed is one undo entry. The block's whole
    // `:results` value as last read, which the four facet rows share (each
    // owns one word of it: OrgResultsWithFacet, org_doc.h).
#ifdef __cplusplus
    EditorSettingRowList org_settings_rows_;  // (C++ reads them converted: Editor::OrgSettingsRows)
    mep_cxx::StrField org_settings_title_;
    mep_cxx::StrField org_settings_list_filter_;
    mep_cxx::StrField org_settings_list_before_;
    mep_cxx::StrField org_settings_pending_;
    mep_cxx::StrField org_settings_results_;
#else
    EditorSettingRowList org_settings_rows_;
    Str org_settings_title_;
    Str org_settings_list_filter_;
    Str org_settings_list_before_;
    Str org_settings_pending_;
    Str org_settings_results_;
#endif
    EditorSettingsSource settings_source_;
    int next_sidebar_id_;
    int focused_sidebar_id_;  // 0 = none
    int sidebar_cursor_;      // index into the focused sidebar's flattened line list
    int sidebar_pane_cursor_;  // index into the active sidebar-pane buffer's flattened line list
    int float_return_sidebar_id_;
    int float_return_sidebar_row_;
    int float_workspace_id_;
    int float_tab_index_;
    bool float_save_on_close_;
    int float_on_close_ref_;
    // Whether a bare Escape dismisses this float (OpenFloatPane's
    // escape_dismiss). False for the git commit message float: a stray
    // Escape there would throw away a message that was just typed, so
    // aborting it is deliberate (mod1+d / :bd), as committing already was
    // (ZZ).
    bool float_escape_dismiss_;
    // Popout (see ToggleSidebarPopout): which sidebar is popped out (0 =
    // none), and the single preview slot it shows -- one slot, not
    // per-instance, since only one sidebar can be popped out at a time.
    int sidebar_popout_id_;
    bool sidebar_popout_preview_dirty_;
    int sidebar_popout_preview_current_row_;
    int sidebar_popout_preview_scroll_;
    bool picker_open_;
    bool picker_hint_replaces_standard_;
    int picker_selected_;
    int picker_on_select_ref_;
    int picker_on_query_change_ref_;
    int picker_on_key_ref_;
    int picker_on_select_change_ref_;
    bool picker_raw_results_;
    // First preview line drawn (mod1+j/k, see HandleMod1Shortcuts) --
    // reset to 0 by SetPickerPreview so switching the highlighted result
    // doesn't leave a later item's preview scrolled to wherever the
    // previous one happened to be.
    int picker_preview_scroll_;
    const unsigned char *svg_font_;
    size_t svg_font_len_;
    int picker_active_tab_;
    bool roam_graph_open_;
    int roam_graph_selected_;
    int roam_graph_on_select_ref_;
    int statusline_ref_;
    bool active_todo_;
    bool pomodoro_running_;
    int pomodoro_work_secs_;
    int pomodoro_break_secs_;
    bool direnv_active_;
    bool direnv_pending_;
    int winbar_click_ref_;
    bool zen_mode_;
    // See IsMenuBarVisible. Off by default -- the editor starts with the
    // tab bar at the top edge and the menu bar is summoned when wanted.
    // What keeps that from being a hidden feature is the dashboard, which
    // spells the gesture out on the empty-workspace screen every session
    // starts on (DrawDashboard, main.cpp).
    bool menu_bar_visible_;
    bool tab_bar_visible_;
    bool status_bar_visible_;
    bool pane_bar_visible_;
    // See MenuBarTapToggleEnabled. Off by default so a bare Alt tap no
    // longer flips the menu bar; the explicit <leader>m / :Menu binding
    // replaces it.
    bool menu_bar_tap_toggle_;
    // ConsumeMod1Tap's state machine. `armed` means mod1 has gone down and
    // nothing has disqualified the press yet; `down_at` is when, so a mod1
    // held open as a modifier (or across an alt-tab the WM swallowed)
    // times out instead of toggling on release.
    bool mod1_tap_armed_;
    double mod1_tap_down_at_;
    int zoomed_pane_id_;  // see TogglePaneZoom/ZoomedPaneId
    // ToggleAllSidebars: whether sidebars are currently hidden, and the
    // docked sidebars it closed (to reopen on the way back).
    bool sidebars_hidden_;
    // Speech-to-text recording indicator (Lua-driven, see mep.stt_toggle):
    // purely a display flag for DrawTabBar's mic icon -- the actual
    // recording process/job lives entirely in Lua, this just tells the
    // tab bar whether to show it. Deliberately independent of
    // ParticipantInfo/local_participants_ (not an AI-participant chip).
    bool stt_recording_;
    int completion_source_ref_;
    int completion_accept_hook_ref_;
    int completion_resolve_hook_ref_;
    int insert_tab_hook_ref_;
    int inline_suggestion_accept_hook_ref_;
    int inline_suggestion_row_;
    int inline_suggestion_col_;
    // The buffer the suggestion was computed against. Without this, a
    // suggestion requested in one buffer would still be "visible" after a
    // buffer switch that happened to leave the cursor on the same
    // (row, col) -- rare, but it would splice one file's code into
    // another's.
    int inline_suggestion_buffer_;
    // Running total of UTF-16 code units of inline_suggestion_'s *original*
    // text already accepted via AcceptInlineSuggestionPartial. The language
    // server's didPartiallyAcceptCompletion wants a length measured from
    // the start of the original insertText, not the length of this one
    // word, so each partial accept has to add to what came before it.
    int inline_suggestion_accepted_;
    // See SetDirectoryOpenHookRef's own comment above.
    int directory_open_hook_ref_;
    // See SetQuitUnsavedHookRef's own comment above.
    int quit_unsaved_hook_ref_;
    bool completion_open_;
    int completion_selected_;
    // The user moved through the menu (Ctrl-N/Ctrl-P) since it opened: in
    // a note buffer Enter accepts only then.
    bool completion_user_selected_;
    // Ctrl-N/Ctrl-E opened the menu at this row/word start (-1 = not forced).
    int completion_force_row_;
    int completion_force_start_;
    int completion_word_start_col_;
    double completion_last_query_time_;
    // Where Escape dismissed the popup, so InvalidateCompletionQuery's
    // re-query can't immediately undo that dismissal when a late async
    // response lands on the very word the user just waved away. Cleared
    // the moment the query position or prefix changes -- dismissing one
    // word must not suppress the next.
    bool completion_dismissed_;
    int completion_dismissed_row_;
    int completion_dismissed_start_;
    bool cmdline_completion_open_;
    int cmdline_completion_selected_;
    int cmdline_completion_word_start_;
    bool hover_open_;
    int hover_width_, hover_formatted_width_;
    int hover_reflow_ref_;
    // See ShowHover's `sticky` parameter: suppresses the move/mode
    // auto-dismiss for a popup that has to outlive typing.
    bool hover_sticky_;
    // row_/col_ index into hover_text_ split on '\n', vim-normal-mode-caret
    // style (col clamped to the last character, not one-past-the-end).
    int hover_focus_row_, hover_focus_col_;
    // First visible display line, scrolled by keyboard navigation and
    // clamped to the actual row budget supplied by the renderer.
    int hover_focus_scroll_;
    int hover_visible_rows_;
    bool hover_focus_pending_g_, hover_focus_pending_y_;
    bool hover_focus_selecting_, hover_focus_select_linewise_;
    int hover_focus_select_anchor_row_, hover_focus_select_anchor_col_;
    struct CollabSess *collaboration_;
    struct EditorLocalParticipants *local_participants_;
    int collaboration_buffer_id_;
#ifdef __cplusplus
    mep_cxx::StrField status_message_;
#else
    Str status_message_;
#endif
    EditorNotifyList toasts_, notify_history_;
    bool notify_toasts_enabled_;
    EditorNotifyLevel notify_toast_min_level_;
    int next_notify_id_;
    // Cached from the most recent PruneExpiredToasts(now) call (once per
    // frame, before input handling) so Notify() -- called from all over,
    // including Lua callbacks with no time value of their own -- has a
    // "now" to stamp entries with without editor.h/.cpp needing to touch
    // raylib's clock directly.
    double last_notify_now_;
    int notify_sidebar_id_;
    // Newest entry id the user has seen in the history panel -- entries
    // with a greater id are "unread" (UnreadNotifyCount) and badge the tab
    // bar's Notifications button.
    int notify_seen_id_;
    // Set by Notify(); PruneExpiredToasts re-renders the panel's sections
    // next frame when it's visible, rather than Notify() doing so inline
    // (it's called from everywhere, including mid-draw hooks).
    bool notify_pane_dirty_;
    bool last_search_forward_;
    // :set options (Phase 11) -- deliberately a small, fixed set of plain
    // bools rather than a general options table, matching the plan's own
    // "a small, real set of options mep can actually honor" scope.
    // text_width_ is the one numeric exception (":set textwidth=N"/"tw=N"),
    // for gq's ApplyOperator('q', ...) -> FormatLines wrap width.
    bool ignore_case_;
    bool wrapscan_;
    // `:set pdfautoreload` -- open PDFs follow their files (TickPdfAutoReload).
    bool pdf_auto_reload_;
    int text_width_;
    // :set caretdelay=<ms> / :set caretrate=<per-second> -- how long a
    // held motion key waits before the caret starts repeating, and how
    // fast it repeats once it does. Both apply to bare h/j/k/l and the
    // arrow keys alike (HandleNormalInput's motion table), which repeat
    // under mep's own timer rather than the OS's auto-repeat.
    //
    // 0 (the default, for both) means "inherit whatever the OS reports"
    // via gfx::GetKeyRepeatRate, so out of the box the caret matches the
    // system's own repeat settings. An explicit value overrides that and
    // is deliberately NOT clamped to what the OS would allow for its own
    // repeat: mep runs this timer itself, so a platform that caps its
    // repeat rate far below what a fast typist wants (macOS, whose
    // Key Repeat slider bottoms out around 30/s) has no say here.
    // ResolveCaretRepeat() turns this pair into the actual delay and
    // interval; HandleNormalInput additionally floors the delay at its
    // own kMotionTapGuardSec, which is a property of that loop's
    // tap-vs-hold detection rather than of the setting.
    double caret_delay_sec_;
    double caret_rate_;
    // :set maxfps=<N> -- an upper bound on how many frames a second mep
    // renders, or 0 (the default) for no bound, where pacing comes from
    // vsync alone and so equals the display's refresh rate.
    //
    // Default 0 because capping costs visible smoothness in scrolling and
    // caret motion, which on a high-refresh display is most of the point
    // of having one. It is worth setting on a laptop: mep redraws every
    // frame unconditionally, with no damage tracking at all, so an idle
    // editor's CPU cost is essentially *all* redraw. Measured on a 165Hz
    // panel (Release build, idle, % of one core): uncapped 163fps/32.1%,
    // maxfps=120 119fps/24.1%, =60 59.5fps/12.2%, =30 29.6fps/5.9%. That
    // is a near-perfect straight line at ~0.2% of a core per frame per
    // second with a fitted fixed cost of ~0.1%, so a cap buys back CPU in
    // direct proportion to the frames it drops.
    //
    // A cap below the caret's own repeat rate also becomes that caret's
    // ceiling, since the motion timer can only step once per frame -- so
    // `maxfps=30` quietly turns a 50/s caret into a 30/s one. See
    // NativeContextSwapBuffers, which implements the cap.
    int max_fps_;
    int idle_fps_;
    // :set pasteindent/nopasteindent (default on) -- whether a multi-line paste
    // is re-aligned onto the indent of wherever it lands (PasteAfter/
    // PasteBefore, and the Insert-mode paste through InsertTextAsTyped) instead
    // of arriving with the indentation of wherever it was copied from. The
    // block's own internal shape is kept either way; see
    // mepindent::ReindentPastedText. Off = the old byte-for-byte paste.
    bool paste_indent_;
    // :set pyindent/nopyindent (default on) -- whether saving a Python buffer
    // first re-indents it onto mep's own 4-space grid (RealignPythonIndent ->
    // python_format_realign). This is the other half of `:set pasteindent`: a
    // paste keeps the shape it was copied with, so a block from a 2-space or
    // tab-indented source lands correctly positioned but internally ragged,
    // and nothing put that right short of reformatting the whole file with
    // `gf`. Indentation only -- quoting, spacing and line breaks are `gf`'s
    // business, not a save's.
    bool py_indent_;
    // :set smarttab/nosmarttab (default on) -- whether one Backspace/Delete
    // press in a line's leading whitespace eats a whole soft tab (kShift
    // columns, back to / up to the nearest tab stop) instead of one space.
    // See mepindent::IndentBackspaceWidth / IndentDeleteWidth.
    bool smart_tab_;
    // :set wrap/nowrap -- whether a buffer row wider than the pane soft-
    // wraps onto extra *visual* rows (main.cpp's DrawPane) instead of
    // running off the right edge. Distinct from text_width_/gq's hard
    // reflow: this never touches buffer content, and the extra visual
    // rows a wrapped row claims are never their own line number (mirrors
    // how a closed fold or org inline image already claims more than one
    // visual slot for one buffer row -- see Wrap()'s own comment).
    bool wrap_;
    // On by default (hybrid "number relativenumber"), unlike every other
    // :set option here -- a plain, unmodified mep should already look
    // like a real editor's default layout (line numbers + a gutter for
    // git/LSP/DAP signs, see ShowRelativeNumbers' own comment) rather
    // than needing an init.lua just to turn on what most users expect.
    bool show_line_numbers_;
    bool show_relative_numbers_;
    bool show_cursorline_;
    // Org inline-image rendering (<leader>oti / mep.org_images_toggle):
    // global, not per-buffer, matching show_line_numbers_/show_cursorline_
    // above -- gates whether DrawPane (main.cpp) substitutes a rendered
    // texture for a row registered in Buffer::org_image_rows instead of
    // drawing its ordinary [[file:...]] text. The registry itself
    // (Buffer::org_image_rows) is kept fresh regardless of this flag (see
    // kBuiltinOrgImages' mep.on_buffer_changed hook) so toggling on shows
    // correct state immediately, with no edit needed first.
    //
    // On by default, the same reasoning as show_line_numbers_ above:
    // rendering a figure in place is what an org file showing a figure is
    // *for*, and real org-mode's own `org-startup-with-inline-images`
    // being off dates from a terminal Emacs that couldn't draw one at all.
    // Safe as a default because OrgImageScan (editor.cpp) only registers a
    // link whose target actually exists on disk, so a file referencing a
    // not-yet-generated plot reads as its ordinary [[file:...]] text
    // rather than a figure-tall blank.
    bool org_images_visible_;
    // Org LaTeX/math-mode rendering (<leader>otl / mep.org_latex_toggle):
    // same shape as org_images_visible_ above, but Buffer::org_latex_rows
    // is only ever populated while this is true -- see that field's own
    // comment for why (a multi-line fragment's hidden raw source, via a
    // 'latex'-provider Fold, is a real visible side effect this toggle
    // must own outright, not just gate the texture substitution).
    //
    // Also on by default. Unlike images this one shells out (tectonic ->
    // pdftoppm, kBuiltinOrgLatex), so a machine without those on PATH
    // can't render anything -- kBuiltinOrgLatex's own
    // mep_org_latex_notify_err reports each distinct failure once per
    // scan, and a missing-executable one only once per session, so the
    // fallback there is "the math stays plain source text", not a
    // notification per fragment per keystroke.
    bool org_latex_visible_;
    // Wrapped rendering of over-wide org tables (<leader>otw,
    // Editor::OrgTableWrapVisible()) -- same shape as the flags around
    // it, and like org_latex_visible_ the registry it gates
    // (Buffer::org_table_wrap_rows) is only ever populated while it is
    // on, since those rows are the only thing standing in for the raw
    // table text.
    bool org_table_wrap_visible_;
    // OrgTableWrapScan's early-out state: which buffer it last planned,
    // which row the cursor was on *while that row was a table row* (-1
    // for a cursor anywhere else) and which rows a Visual selection
    // covered. The scan runs off a per-frame, cursor-driven hook, and
    // re-planning every table in a long org file on every `j` would be
    // real work done for nothing -- a plain cursor move only changes the
    // layout while it is moving through a table (the row it lands on
    // steps aside) or crossing into or out of one. An edit changes the
    // text underneath all of that, so the edit hook passes `force`
    // instead of relying on these.
    int org_table_wrap_buffer_;
    int org_table_wrap_cursor_row_;  // -2 = nothing planned yet
    int org_table_wrap_sel_lo_;
    int org_table_wrap_sel_hi_;
    bool org_table_wrap_math_stale_;  // see OrgTableWrapStale
    size_t org_table_wrap_math_sig_;       // OrgTableMathSignature() as last planned
    // Org markup concealment / scaled headlines (<leader>otm, <leader>oth):
    // see OrgConcealVisible()/OrgHeadingScaleVisible() for what each gates
    // and why both start on.
    bool org_conceal_visible_;
    bool org_heading_scale_visible_;
    // OrgTableAutoAlign's memory of where the cursor was on the previous
    // frame: -1 until the first call, and reset whenever the active
    // buffer changes so a row index from one file can't be applied to
    // another.
    int org_table_last_row_;
    int org_table_last_buffer_;
    // Buffer::undo_stack's depth when the cursor entered the table it is
    // currently in -- compared on the way out, so a table is only ever
    // rewritten after a real edit, never after a read-only visit.
    int org_table_entry_undo_depth_;
    // Org block cards (<leader>otb / mep.org_block_cards_toggle): see
    // OrgBlockCardsVisible()'s own comment for why this one starts on.
    bool org_block_cards_visible_;
    // Org src-block LSP status (<leader>ots / mep.org_lsp_status_toggle):
    // see OrgLspStatusVisible() for why this one starts on too.
    bool org_lsp_status_visible_;
    // Plain cursor line (<leader>otc): see OrgPlainCursorLineVisible()'s
    // own comment. On by default -- the raw text of the row being edited
    // is what an editor should show.
    bool org_plain_cursor_line_;
    // The math preview popup (<leader>otp): see OrgLatexPopupVisible().
    bool org_latex_popup_;
    // The mepml alt text popup (<leader>ota): see MepmlAltPopupVisible()
    // for why this is the one rendering toggle that starts off.
    bool mepml_alt_popup_;
    int cmd_history_index_;
    int search_history_index_;
    // Insert-mode Ctrl-R seen, waiting for the register name that follows
    // (HandleInsertInput). Cancelled by any non-character key.
    bool insert_pending_ctrl_r_;
    // Same, for the ':' command line and '/' '?' search prompts
    // (HandleCommandInput / HandleSearchInput) -- one flag serves both
    // since the two modes are mutually exclusive.
    bool prompt_pending_ctrl_r_;
    // "{a-z}/"{A-Z} seen before an operator or p/P: which register it
    // should use (0 = none typed, meaning "unnamed"), and whether it was
    // uppercase (append to the existing contents rather than replace).
    // Set by the '"' prefix handling in DispatchNormalKey and consumed
    // (via TakeRegisterSpec) at the point the operator/paste actually
    // runs, so it survives an intervening count/motion/text-object the
    // same way pending_op_ does.
    bool awaiting_register_name_;
    bool pending_register_append_;
    // Count typed before the operator itself (e.g. the "2" in "2d3w"),
    // captured via TakeRawCount() when pending_op_ is set, separately from
    // whatever count precedes the motion that completes it -- Vim
    // multiplies the two together.
    int pending_op_count_;
    // 'g' waiting for a second key (gg / ge / gE).
    bool pending_g_;
    bool link_hint_request_;  // see TakeLinkHintRequest
    bool pane_pick_request_;  // see TakePanePickRequest
    // '[' / ']' waiting for a second key -- Lua-registered only
    // (mep.map_bracket_prev/mep.map_bracket_next, e.g. "[e"/"]e" for LSP
    // diagnostic navigation); mep has no built-in bracket motion of its
    // own beyond the unrelated i[/a[ text objects (pending_textobj_scope_).
    bool pending_bracket_prev_;
    bool pending_bracket_next_;
    // Retain the active end after `o` even for a one-line paragraph,
    // whose linewise anchor and cursor can have identical coordinates.
    int visual_direction_;
    // 'm' waiting for the mark letter to *set*. Kept separate from
    // pending_mark_jump_: unlike ` and ', m is never an operator target.
    bool pending_mark_set_;
    // Ctrl-W waiting for a second key (window commands: w/W/c/s/v).
    bool pending_ctrl_w_;
    // Ctrl-C waiting for a second chord key -- Ctrl-C (org-babel "execute
    // this source block", or "run this cell" in a Jupyter notebook buffer,
    // where HandleInsertInput honors the chord as well) or Ctrl-E (org
    // export-format dispatch, see pending_org_export_ below), mirroring
    // real Emacs org-mode's own C-c C-c / C-c C-e bindings (and EIN's
    // C-c C-c for notebooks). Unlike pending_g_/pending_ctrl_w_'s
    // second key (an ordinary unmodified char, consumed via
    // HandleNormalChar's char loop), every key in a Ctrl-C-led chord
    // holds Ctrl, so none of them ever produce a GetCharPressed() char
    // event -- all are read from the raw GetKeyPressed() key-code queue
    // instead (see HandleNormalInput's own Ctrl-combo comment), which
    // makes a "next different key clears the pending state" rule
    // impractical to hook in cleanly here; a short timeout
    // (kCtrlCChordTimeoutSec) is used instead.
    bool pending_ctrl_c_;
    double pending_ctrl_c_time_;
    // Ctrl-C Ctrl-E waiting for the export-format letter (h/p/o/m/a --
    // TryRunOrgExport's own switch has the exact mapping). Unlike
    // pending_ctrl_c_ above, this final key is a bare, unmodified letter
    // -- back to the ordinary pending_g_/pending_ctrl_w_ shape, consumed
    // via HandleNormalChar's char loop with no timeout needed.
    bool pending_org_export_;
    // 'z' waiting for a second key (scroll commands: z/t/b).
    bool pending_z_;
    // When pending_z_ was last set, in gfx::GetTime() seconds: the fold
    // hint panel (DrawFoldPrefixOverlay, main.cpp) only appears once the
    // prefix has been held a moment, so typing "zc" at speed never
    // flashes a panel on screen, while pausing on `z` explains itself.
    double pending_z_since_;
    // 'Z' waiting for a second key -- only ZZ is implemented (a float
    // pane's "confirm" chord, see CloseFloatPane's force_write param and
    // DispatchNormalKey); real vim's other Z-command, ZQ (discard and
    // quit), has no mep equivalent yet. A bare Z outside a float, or Z
    // followed by anything but a second Z, is silently swallowed.
    bool pending_capital_z_;
    // Accumulates digits typed before a command (e.g. the "5" in "5j");
    // 0 means no count was typed. See TakeRawCount().
    int pending_count_;
    // 'q' waiting for the register letter to start recording into.
    bool pending_macro_record_;
    // '@' waiting for the register letter (or a second '@' for "last
    // played") to replay.
    bool awaiting_macro_play_;
    // 'r' waiting for the replacement character; the count (default 1) is
    // read at the 'r' keypress itself, same as most operators.
    bool pending_replace_;
    int pending_replace_count_;
    bool change_recording_active_;
    bool change_had_edit_;
    // Bumped by PushUndo() -- used instead of comparing undo_stack sizes
    // directly, since that stack is capped (kMaxUndo) and silently stops
    // growing once full, which would otherwise make a real edit look like a
    // no-op change.
    int change_epoch_;
    // Bumped by SaveBuffer() -- lets Lua-side debounced "on save" consumers
    // (Phase 24 symbols refresh, etc.) detect a save via polling, the same
    // pattern as change_epoch_ above, without needing a synchronous
    // callback dispatched from inside the save call stack.
    int save_epoch_;
    double now_;
    // Set only while RepeatLastChange's own replay loop is running, so a
    // change replayed by `.` doesn't re-record itself as a *new* last
    // change (keeping a `.`-given count override from silently becoming
    // "sticky" for later bare `.` presses) and doesn't get appended into an
    // in-progress macro recording a second time (the literal '.' keystroke
    // that triggered the replay was already recorded by the outer call).
    bool replaying_change_;
    // Set while InsertTextAsTyped is splicing pasted/register text through
    // ProcessInsertKey: a paste carries its own indentation, so the newline
    // auto-indent and the else/elif/except/finally re-align must NOT fire
    // (they would double-indent the paste). Macro/`.`-repeat replays don't set
    // this -- there, recomputing the indent from context is exactly right.
    bool suppress_type_indent_;
    bool recording_macro_;
    // Set only while PlayMacro's own replay loop is running -- same
    // "don't record your own replay" purpose as replaying_change_, but for
    // macro_recording_buffer_ instead: a macro that calls another macro via
    // "@x" records the literal "@x", not x's expansion (matching Vim: what
    // gets replayed re-resolves live at playback time, e.g. if register x
    // is later redefined). Deliberately does *not* suppress last_change_
    // keys_ bookkeeping -- a change made during macro playback should
    // still become the next `.`-repeatable change, same as if it had been
    // typed directly.
    bool replaying_macro_;
    int macro_replay_depth_;
    // gv: the mode/anchor/cursor of the Visual selection last exited (by
    // Escape or an operator), captured in EnterNormal(). Global rather
    // than per-buffer/per-pane -- a small simplification versus Vim's
    // per-window memory.
    bool has_last_visual_;
    bool last_visual_linewise_;
    // Set by '$' while in Mode::VisualBlock: the block's right edge
    // becomes "each row's own actual end" (a ragged right edge) instead of
    // a fixed column, matching Vim. Cleared on entering a fresh Visual
    // Block selection and by any other motion that changes the column
    // extent (approximates Vim's "sticky $" -- not a byte-for-byte match
    // of every edge case Vim handles, but the common one).
    bool block_to_eol_;
    // The cursor's wanted column in Mode::VisualBlock (Vim's curswant):
    // j/k across a shorter line clamp the cursor, but the block keeps its
    // width. Only trusted while the cursor still sits where clamping this
    // column would put it (see BlockCursorCol), so a cursor moved by
    // anything else falls back to its own column.
    int block_want_col_;
    // Block-insert (I/A) in progress: which rows/column to replicate
    // block_insert_typed_ onto once Escape closes the Insert session (see
    // FinishVisualBlockInsert).
    bool block_insert_active_;
    int block_insert_top_;
    int block_insert_bottom_;
    int block_insert_col_;
    bool block_insert_eol_;
    bool should_quit_;
    // vim-gitgutter's `highlight_lines`: tint every hunk row's background
    // as well as marking it in the sign column. Off by default (gitsigns'
    // own default too) -- pushed here from mep.git_gutter_line_hl through
    // GitGutterTick, which invalidates every cached diff when it flips so
    // the change shows up without waiting for the next edit.
    bool git_gutter_line_hl_;
    IntMap syntax_applied_;
    IntMap git_signs_;
    uint64_t git_gutter_request_;
    // The current stop's placeholder is "selected": the next typed
    // character replaces it, Backspace/Delete remove it (SnippetBeforeInsertKey).
    bool snip_select_pending_;
    int snip_ns_;  // decoration namespace: placeholder highlight + choice hint
    EditorMode mode_;
    // --- Modal overlay state (Prompt/Confirm/Select) ---
    EditorMode overlay_previous_mode_;
    // PickerFilteredResults() cache: valid while picker_items_generation_
    // and the query match what it was computed from.
    unsigned picker_items_generation_;
    char leader_key_;
    long long active_todo_start_epoch_;
    long long pomodoro_end_epoch_;
    long long pomodoro_remaining_secs_;
    char pending_register_;
    // Operator pending a motion (e.g. 'd' waiting for 'w'/'$'/'d'...). 0 if
    // none pending.
    char pending_op_;
    // 'f'/'F'/'t'/'T' waiting for the target character.
    char pending_find_;
    // 'i' or 'a' waiting for the object key (w, ", (, p, ...) -- set after
    // an operator (or in Visual mode) when the next key is 'i'/'a', 0
    // otherwise. Kept separate from pending_find_/pending_g_ since it can
    // co-occur with a pending operator the same way those do.
    char pending_textobj_scope_;
    // For ';' and ',' to repeat the last f/F/t/T.
    char last_find_cmd_;
    char last_find_char_;
    // '`'/'\'' waiting for the mark letter (a jump *target*, so -- like
    // pending_find_ -- checked whether or not an operator is pending:
    // `` `a `` moves, `` d`a `` deletes to it).
    char pending_mark_jump_;
    char recording_macro_reg_;
    char last_played_macro_;  // for @@
    long long insert_typed_count_;
    // --- Normal mode and mod1 (editor_normal.c) ---
    EditorModKey mod1_;
    EditorMotionRepeat motion_repeat_[EDITOR_MOTION_REPEAT_KEYS];
    CursorPos pending_op_start_;
    // Replace mode's overwritten bytes, restored by Backspace (editor_insert.c).
    Str replace_overwritten_;
    // gv: the Visual selection last exited, captured in EnterNormal().
    CursorPos last_visual_anchor_;
    CursorPos last_visual_cursor_;
    StrMap mod1_mappings_;          // key -> EditorMod1Mapping
    StrMap normal_mappings_;        // key -> lua ref (int)
    StrMap visual_mappings_;        // key -> lua ref (int)
    StrMap g_mappings_;             // g-prefixed key -> lua ref (int)
    StrMap visual_g_mappings_;      // Visual-mode g-prefixed key -> lua ref (int)
    StrMap bracket_prev_mappings_;  // [-prefixed key -> lua ref (int)
    StrMap bracket_next_mappings_;  // ]-prefixed key -> lua ref (int)
    // Buffer-scoped Lua hooks (SetBufferOn*): buffer id -> lua ref (int).
    IntMap enter_hook_refs_;
    IntMap write_hook_refs_;
    IntMap image_toggle_hook_refs_;
    IntMap key_hook_refs_;
    // `.`: last_change_keys_ is the most recently committed repeatable
    // change in the ReplayKey encoding (empty until the first), only ever
    // replaced wholesale once a change completes. change_scratch_
    // accumulates the change being typed; it is committed only if the
    // change actually edited the buffer (change_had_edit_).
    // Macros: q{a-z}/q{A-Z} record keystrokes (the same encoding) into
    // macros_[letter - 'a'] -- not Vim's text registers_.
#ifdef __cplusplus
    mep_cxx::ListField<int> last_change_keys_;
    mep_cxx::ListField<int> change_scratch_;
    mep_cxx::ListField<int> macro_recording_buffer_;
    mep_cxx::ListField<int> macros_[EDITOR_MACRO_REGISTERS];  // registers a-z
#else
    EditorKeyList last_change_keys_;
    EditorKeyList change_scratch_;
    EditorKeyList macro_recording_buffer_;
    EditorKeyList macros_[EDITOR_MACRO_REGISTERS];
#endif
#include "pure_c/editor_core_fields.h"
#ifdef __cplusplus
    // The C editor owns initialization and teardown. C++ tools borrow it.
    EditorState() = delete;
#endif
} EditorState;

void editor_state_init(EditorState *editor);

// The active project's active workspace's active tab (Editor::ActiveTab).
Tab *editor_active_tab(EditorState *editor);
// The focused pane (Editor::CurPane): the float pane while one is open,
// else the active tab's active pane.
Pane *editor_cur_pane(EditorState *editor);
const Pane *editor_cur_pane_const(const EditorState *editor);
// Pane `pane_id`'s node: the float pane, or one in the active tab; NULL
// when neither has it.
SplitNode *editor_pane_node(EditorState *editor, int pane_id);
// Buffer `id`, NULL when out of range (a soft-deleted buffer is still there).
BufferCore *editor_buffer_at(EditorState *editor, int id);
const BufferCore *editor_buffer_at_const(const EditorState *editor, int id);
// The focused pane's buffer (Editor::Buf).
BufferCore *editor_cur_buffer(EditorState *editor);
const BufferCore *editor_cur_buffer_const(const EditorState *editor);

#ifdef __cplusplus
}

static_assert(sizeof(mep_cxx::ListField<Buffer *>) == sizeof(EditorBufferTable));
static_assert(sizeof(mep_cxx::ListField<int>) == sizeof(EditorKeyList));
#endif

#endif
