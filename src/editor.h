#ifndef MEP_EDITOR_H
#define MEP_EDITOR_H

#include "pdf_doc.h"
#include "office_doc.h"
#include "sheet_doc.h"
#include "sheet_view.h"
#include "pres_doc.h"
#include "notebook_doc.h"
#include "html_doc.h"
#include "org_doc.h"
#include <chrono>

#include "mepml_doc.h"
#include "mepml_style.h"
#include "image_doc.h"
#include "cad_constraint.h"
#include "cad_doc.h"
#include "view_scene.h"
#include "cad_drawing.h"
#include "cad_exchange.h"
#include "cad_step.h"
#include "cad_sketch.h"
#include "model3d_doc.h"
#include "mov_container.h"
#include "mp4_player.h"
#include "youtube_player.h"
#include "mail_ui.h"
#include "folds.h"
#include "vterm.h"
#include "term_run_timer.h"
#include "spell.h"
#include "gfx/types.h"
#include "gui_embed.h"

#include <stddef.h>
#include <ctime>
#include <deque>
#include <functional>
#include <optional>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// PdfSession (below) needs PdfTextMatch/PdfHighlightRect by value (search
// results, held in std::vector members), not just a PdfDoc* -- a forward
// declaration isn't enough the way it is for ImageDoc/PdfDoc themselves
// (only ever held via unique_ptr). pdf_doc.h is as dependency-light as
// this header (no raylib), so including it directly here is safe.
// Same reasoning as pdf_doc.h above -- OfficeSession holds OfficeDoc (and
// its DocParagraph/DocSpan contents) by value, not behind a unique_ptr, so
// the full definitions need to be visible here.
// Same reasoning again -- SheetSession holds a Workbook by value.
// Same reasoning again -- HtmlSession holds an HtmlDoc (its DOM tree) by
// value.
// Same reasoning again -- KanbanSession/GanttSession hold an OrgOutline by
// value.

namespace mep::collab { class CollabSession; }

// editor.h is deliberately raylib-free (editor.cpp includes raylib.h,
// this header doesn't), so colors are stored as plain RGBA rather than
// raylib's Color -- main.cpp converts 1:1 when drawing (same layout).
struct ThemeColor {
    unsigned char r = 0, g = 0, b = 0, a = 255;
};

enum class Mode {
    Normal,
    Insert,
    Visual,
    VisualLine,
    VisualBlock,
    Command,
    SearchForward,
    SearchBackward,
    // Modal overlay interactions (NVIM_PARITY_PLAN.md Part I Phase 3):
    // take over input until confirmed/cancelled, then restore whatever
    // mode was active before they opened.
    Prompt,
    Confirm,
    Select,
    // Read-only informational float (NVIM_PARITY_PLAN.md Phase 17 gap:
    // git-gutter's "preview hunk"): shows text and closes on the very
    // next keypress -- no callback, unlike Prompt/Confirm/Select above.
    Preview,
    // The org block settings popup (TODO.org "org settings"): the header
    // arguments of one `#+begin_src`/`#+begin_example` block, each row
    // typed as a dropdown, a number or free text. Navigated in a
    // normal-mode idiom (h/j/k/l between rows, Enter/i to edit the
    // focused one), and unlike the overlays above it writes straight
    // into the buffer as each edit is committed rather than handing a
    // result back through a callback. See Editor::BeginOrgBlockSettings.
    OrgBlockSettings,
    // A focused Sidebar (Part I Phase 7) takes over input the same way,
    // navigating its flattened section/widget list.
    Sidebar,
    // The fuzzy picker (Part I Phase 8): prompt + live-filtered list.
    Picker,
    // Roam backlink-graph view (Part VIII Phase 37's flagged gap, closed):
    // a full-screen node-link diagram, fuzzy-filterable like Picker but
    // navigating a 2D ring layout instead of a flat list. See
    // Editor::OpenRoamGraph.
    RoamGraph,
    // Whichkey (Part II Phase 11): collects keys after the leader, showing
    // what's registered under the accumulated prefix; executes on an exact
    // unique match.
    WhichKey,
    // Hints (Part III Phase 13): HintChar waits for the target character to
    // search for; HintLabel then collects the 1-2 char label picking which
    // occurrence to jump to.
    HintChar,
    HintLabel,
    // Quick jump (TODO.org "quickjump capability"): a flash.nvim/leap-style
    // typed-query jump. Unlike HintChar/HintLabel above, there's no
    // separate label phase -- every keystroke is either a label (jump) or
    // one more query character (narrow), see Editor::BeginQuickJump.
    QuickJump,
    // A focused `:terminal`/`:term` pane (Part VI Phase 27+): keystrokes
    // are encoded and forwarded live to the PTY-backed shell/program
    // instead of editing a buffer, the way Insert mode edits one. See
    // Editor::HandleTerminalInput.
    Terminal,
    // A focused image-viewer pane (an ImageSession buffer -- see below):
    // plain h/j/k/l and the arrow keys pan the decoded image instead of
    // moving a text cursor over Buffer::lines (which stays a dummy single
    // empty line for an image buffer, same as a terminal's). Unlike
    // Mode::Terminal, this does NOT capture every keystroke -- ':' and the
    // leader key are explicitly forwarded (see Editor::HandleImageInput)
    // so the command line and whichkey/leader mappings (including the
    // buffer picker) keep working while parked on an image; there's simply
    // nothing meaningful for any other key to do.
    Image,
    // A focused in-pane image editor (an ImageEditorSession buffer, opened
    // by pressing 'e' on a Mode::Image pane -- see IMAGE_EDITOR.md and
    // Editor::EnterImageEditor). Unlike Mode::Image this DOES capture the
    // tool hotkeys/brush-size/[u]ndo keys (see Editor::HandleImageEditor-
    // Input); mouse painting/dragging on the canvas itself is driven from
    // main.cpp's DrawPane the same way pane-border/scrollbar dragging is
    // (see g_pane_drag's own comment) rather than through this dispatch,
    // since only DrawPane knows the pane's screen-space rect each frame.
    // ':' and the leader key are still forwarded, same as Mode::Image.
    ImageEditor,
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
    Model3D,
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
    CadSketch,
    // A CAD part open in a pane (plans/CAD_FEM_PLAN.md Part F.5): the
    // feature tree down the side, the body it rebuilds to in the middle.
    // Same rule as CadSketch above -- every key here goes through one of
    // the Editor::Cad* methods, so a part built by hand and one built by
    // a script take the same path.
    Cad,
    // A focused viewer pane (plans/CAD_FEM_PLAN.md Part L): a scene a
    // script built, a camera to turn it with and a time to scrub. Same
    // rule again -- every key goes through an Editor::Viewer* method, so
    // the slider and `view.time` are the same operation.
    Viewer,
    // A focused PDF-viewer pane (a PdfSession buffer -- see below): same
    // shape as Mode::Image (h/j/k/l pan, ':'/leader forwarded, everything
    // else a no-op) plus zathura-style screenful scrolls (Ctrl-f/Ctrl-b/
    // PageDown/PageUp) and gg/G page jumps since PDF content is paginated.
    // See Editor::HandlePdfInput.
    Pdf,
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
    PdfNav,
    // Annotation sub-mode over a focused PDF pane, entered with 'a' from
    // Mode::Pdf (Editor::HandlePdfInput serves it too, like PdfNav): single
    // keys create/color highlights and notes over the current text
    // selection or search match -- h highlight, n note (opens a text
    // prompt), 1-5 pick a highlight colour, c cycle colour. Movement
    // (j/k/h/l, scroll) still works. Escape returns to Mode::Pdf. Same
    // "distinct key regime, refocus re-enters plain Pdf" rationale as
    // PdfNav.
    PdfAnnotate,
    // A focused video-playback pane (a VideoSession buffer -- see below,
    // opened for a `.mov` file written by mov::WriteMovFile, see
    // ANIMATION_VIDEO_PLAN.md Phase 5). Same "flat viewer, ':'/leader
    // forwarded, everything else a no-op" shape as Mode::Image/Pdf: Space
    // toggles play/pause, Left/Right step one frame (pausing playback if
    // it was running, like scrubbing in any ordinary video player). See
    // Editor::HandleVideoInput.
    Video,
    // A focused HTML-preview pane (an HtmlSession buffer -- see below,
    // opened by mep.browse_command's in-pane default via mep.html_open,
    // kBuiltinTextTools). Same shape as Mode::Image/Pdf (h/j/k/l scroll,
    // ':'/leader forwarded, everything else a no-op): a read-only rendered
    // view, not an editor over the page's markup -- plain :e on the same
    // .html file still opens it as ordinary editable text (this pane is
    // never reachable from LoadFile's extension dispatch the way Image/
    // Pdf/Office/Sheet are, precisely so :e keeps editing the source).
    // See Editor::HandleHtmlInput.
    Html,
    // A focused music-player pane (a MusicSession buffer -- see below,
    // opened by the :music command). Drills an artist/album/song folder
    // hierarchy (metadata is the folder names, no ID3) with a transport bar
    // (prev/play-pause/next + volume). Same "':'/leader forwarded, own keys
    // otherwise" shape as Mode::Video: j/k move the list cursor, Enter drills
    // or plays, Backspace/h goes up, Space play/pause, n/p next/prev, +/-
    // volume. See Editor::HandleMusicInput.
    Music,
    // A focused :exec pane (an ExecAppSession buffer, opened by :exec):
    // another program's own window fills the pane's text area, the way a
    // mepml exec-gui block's fills its results. Enter or i hands the program
    // the keyboard (Ctrl-\ or a click outside its window takes it back);
    // ':' and the leader stay mep's; r starts it again once it has ended.
    // See Editor::HandleExecAppInput.
    ExecApp,
    // A focused YouTube-player pane (a YoutubeSession buffer -- see below,
    // opened by the :youtube command or the tab bar's YouTube button).
    // Searches and resolves through YouTube's InnerTube API, then downloads
    // and decodes the chosen video in-process (mp4_player.h: mep's own
    // MP4 demuxer, H.264 and AAC decoders) and draws it itself (no browser,
    // no embedded window). Same "':'/leader forwarded, own keys otherwise"
    // shape as Mode::Music: / or s search, o open a URL, j/k pick a
    // result, Enter play, Space pause, h/l seek, n/p next/prev result,
    // +/- volume, m mute, 0-9 jump, q close. See Editor::HandleYoutubeInput.
    Youtube,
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
    SidebarPane,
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
    OfficeNormal,
    OfficeInsert,
    OfficeVisual,
    // A focused spreadsheet pane (a SheetSession buffer -- see below,
    // opened for .xlsx/.ods/.csv). Mirrors the Office pane's three-Mode
    // Normal/Insert/Visual split for the same reason (a real modal editor,
    // not a flat single-mode viewer), but SheetVisual selects a
    // rectangular *cell range* rather than a text span, and unlike
    // Office's word-wrap-oblivious-but-still-1D paragraph navigation,
    // grid navigation is genuinely 2D (h/l move columns, j/k move rows).
    // See Editor::HandleSheetNormalInput/HandleSheetInsertInput/
    // HandleSheetVisualInput.
    SheetNormal,
    SheetInsert,
    SheetVisual,
    // A focused presentation pane (a PresSession buffer -- a .pptx/.odp in
    // the WYSIWYG slide editor, see below). PresNormal works on objects:
    // select, move and resize shapes with the mouse or the keys, add and
    // remove slides and shapes. PresInsert types into the selected shape's
    // text. See Editor::HandlePresNormalInput/HandlePresInsertInput and
    // main.cpp's DrawPresPane.
    PresNormal,
    PresInsert,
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
    KanbanNormal,
    KanbanInsert,
    // A focused Gantt-chart pane (a GanttSession, see below -- opened via
    // ":Gantt"). Same "real org text, disposable outline cache" model as
    // Kanban. Up/down moves the focused row, left/right pans the date
    // axis, +/- zooms; card/bar dragging (main.cpp's
    // UpdateGanttMouseInteraction) reschedules/resizes/creates a deadline;
    // double-clicking a row's label (or 'i') enters GanttInsert to rename
    // it. See Editor::HandleGanttNormalInput/HandleGanttInsertInput.
    GanttNormal,
    GanttInsert,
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
    HoverFocus,
};

// Maximum focused rows. The renderer passes the smaller screen-fitting
// budget through SetHoverVisibleRows so navigation scrolls the same viewport.
constexpr int kHoverFocusVisibleRows = 30;

// Display name for the status line (main.cpp) and agent_rpc.cpp's
// event.modeChanged notification -- the one place outside main.cpp that
// also needs a human/agent-readable mode string, hence living here
// rather than staying main.cpp-private.
/**
 * @brief Returns a human/agent-readable display name for a mode.
 * @param m The mode to name.
 * @param replace_mode Whether Insert mode should be reported as "REPLACE" instead of "INSERT".
 * @return The mode's display name string.
 */
// `settings_panel`: Mode::OrgBlockSettings drives two different popups (see
// SettingsPanelSource), and "BLOCK-SETTINGS" is the wrong thing to show the
// user while they are editing mep's own preferences.
const char *ModeName(Mode m, bool replace_mode = false, bool settings_panel = false);

// A stable, distinct color per participant id (COLLAB_CURSORS_PLAN.md) --
// hashes `id` into a small fixed palette so the same participant always
// gets the same color across frames/reconnects (as long as their id
// string itself is stable), and different participants are visually
// distinguishable. No precedent for this existed anywhere in the
// codebase before this feature (confirmed during design) -- every
// existing collaboration-peer UI element used one uniform color.
/**
 * @brief Deterministically derives a stable display color for a collaboration participant.
 * @param id The participant's identifier string.
 * @return The RGBA color assigned to that participant id.
 */
ThemeColor ParticipantColor(const std::string &id);

struct CursorPos {
    int row = 0;
    int col = 0;
};

// Dependency-free fzf-style fuzzy subsequence scorer (NVIM_PARITY_PLAN.md
// Part I Phase 8): every character of `query` must appear in `str`, in
// order (not necessarily contiguous). Returns -1 if it doesn't match at
// all; otherwise a non-negative score where higher is a better match. The
// best-scoring alignment is used, not the first greedy one: consecutive
// runs and word-boundary starts score higher, gaps cost, a contiguous
// whole-word match scores higher still and an exact whole-string match
// highest; longer strings score slightly lower, as a tiebreaker. Smart-case: case-insensitive
// unless `query` itself contains an uppercase letter. `positions`, if
// non-null, receives the matched byte offsets in `str` (for highlighting).
/**
 * @brief Scores how well `query` fuzzy-matches `str` as an ordered subsequence, fzf-style.
 * @param str The candidate string to match against.
 * @param query The subsequence query to search for within `str`.
 * @param positions Optional output vector to receive the matched byte offsets in `str`.
 * @return A higher-is-better match score, or -1 if `query` doesn't match `str` at all.
 */
int FuzzyScore(const std::string &str, const std::string &query, std::vector<int> *positions = nullptr);

// Filename/extension -> a Nerd Font icon glyph, UTF-8 encoded (NVIM_PARITY_
// PLAN.md Part II Phase 10). Same Private-Use-Area codepoints nvim-web-
// devicons/mep.nvim's own mep.icons ship (mep.nvim/lua/mep/icons/data.lua's
// M.nerd_font table) -- a widely-deployed, known-good set. Rendered via
// main.cpp's g_icon_font (icon_font_data.h, a pyftsubset subset of Symbols
// Nerd Font Mono covering exactly the codepoints this function and its
// main.cpp counterparts use), not g_font -- see DrawUiText's own comment.
/**
 * @brief Maps a filename or extension to its Nerd Font icon glyph.
 * @param name The filename (or bare extension) to look up.
 * @return A UTF-8 encoded icon glyph string.
 */
std::string IconForFilename(const std::string &name);

// Filename/extension -> highlight-group name (e.g. "Blue", "Green",
// "MutedFg") for coloring file tree rows by type. Names index into the
// active theme's BuildHighlightGroups() map (editor.cpp), so colors follow
// whatever :colorscheme is active rather than a fixed RGB value.
/**
 * @brief Maps a filename or extension to a highlight-group name for coloring file tree rows.
 * @param name The filename (or bare extension) to look up.
 * @return The highlight-group name to use for that file type.
 */
std::string HlGroupForFilename(const std::string &name);

// UTF-8-encodes a single Unicode codepoint. Icon tables below list plain hex
// ints (e.g. 0xf15b) rather than C++ universal-character-name escapes or raw
// multi-byte UTF-8 bytes directly in source: the short escape form is exactly
// four hex digits and the long form exactly eight, and a codepoint above the
// Basic Multilingual Plane (several of mep's own icons are) needs the long
// form, zero-padded -- easy to get subtly wrong by hand, where a plain int
// literal can't be. Icon codepoints are always in the Private Use Area or
// Supplementary PUA-A, never a surrogate half or otherwise invalid scalar,
// so this doesn't need to handle those cases.
/**
 * @brief UTF-8-encodes a single Unicode codepoint.
 * @param cp The Unicode codepoint to encode.
 * @return The UTF-8 byte sequence as a string.
 */
std::string Utf8FromCodepoint(int cp);

// The contents of one register (yank/delete target). Registers are global
// to the editor, not per-buffer, matching Vim -- you can yank in one
// buffer and paste in another.
struct Register {
    std::string text;
    bool linewise = false;
    // Visual Block yank/delete (Phase 9): `text` holds one block row per
    // line (newline-separated, same storage shape as linewise), and this
    // flag is how PasteAfter/PasteBefore tell "paste each row at the same
    // column, one below the other" apart from an ordinary linewise/
    // charwise paste. Mutually exclusive with linewise in practice.
    bool blockwise = false;
};

// One entry in a Pane's jumplist (Ctrl-O/Ctrl-I) -- unlike the single-slot
// ``/'' mechanism (Buffer::last_jump_from), the jumplist can span multiple
// buffers, so each entry records which one it belongs to.
struct JumpEntry {
    int buffer_id = 0;
    CursorPos pos;
};

// One highlight span over a picker's item display text or its preview
// column (Treesitter-backed syntax highlighting for `/`'s buffer-search
// picker, kBuiltinPickerSources' mep.buffer_search -- see
// Editor::SetPickerPreview and DrawPickerOverlay, main.cpp). `row` is
// unused (always 0) on a PickerItem's own single-line `display`; for the
// preview column it indexes into SplitLines(PickerPreview()) the same
// way Decoration::row indexes into buffer lines. col_start/col_end are
// byte offsets, [col_start, col_end) exclusive, matching Decoration's
// own convention. Declared this early because Decoration, SidebarWidget,
// and SidebarLine all reuse the same shape for per-span colors.
struct PickerHlSpan {
    int row = 0;
    int col_start = 0;
    int col_end = 0;
    std::string hl_group;
    // A background tint in hl_group's colour behind the text, which keeps
    // the colour other spans give it (only the picker preview draws these).
    bool bg = false;
};

// One colour of a block card as a style gives it: a highlight group (or a
// literal "#rrggbb") at an opacity; no group is no colour at all (`none`).
// Unset, the painter's own colour for the card stands.
struct OrgCardColor {
    bool set = false;
    std::string hl;
    float alpha = 1.0f;
};
// A card's colours when a style sheet sets them (a mepml block: its
// element's computed style, Editor::MepmlBuildCards): the paper behind it,
// its title band, its kind chip, its outline (and the outline while the
// cursor is inside it), the rule down its left edge. Org's cards leave all
// of it empty, and DrawPane paints them as it always has.
struct OrgCardLook {
    OrgCardColor wash, band, chip, border, border_active, stripe;
    // In its title bar: the words on its kind chip, its title, and its
    // option chips (their outline and their names).
    OrgCardColor chip_text, title, option;
    // ... its fold and run buttons, and the bar's plain text (an option's value).
    OrgCardColor button, header_text;
};

// One buffer decoration (NVIM_PARITY_PLAN.md Part I Phase 4 --
// mep.nvim/Neovim's "extmark", scoped down): a highlight span, virtual
// text, and/or a gutter sign anchored at a position. Row/col are plain
// snapshotted coordinates, NOT gravity-adjusted through arbitrary edits
// the way real extmarks are -- a deliberate simplification (see
// NVIM_PARITY_PLAN.md Phase 4). Most consumers (colorizer, todoscan, git
// gutter, diagnostics, markdown) already recompute on a debounce after
// edits and simply clear+re-add their whole namespace each time, which
// sidesteps the gap entirely; a feature that genuinely needs a range to
// track live edits (e.g. snippet tabstops) manages its own position
// bookkeeping rather than relying on this store to do it for them.
struct Decoration {
    int id = 0;
    int row = 0;
    // Highlight span [col_start, col_end); ignored if whole_line is set.
    int col_start = 0;
    int col_end = 0;
    bool whole_line = false;
    std::string hl_group;  // empty = no highlight span
    // Draw a thin underline under [col_start, col_end) instead of
    // recoloring the span's text (NVIM_PARITY_PLAN.md Phase 21 gap: LSP
    // diagnostics want to mark the exact affected columns the way a
    // squiggly underline would, not tint the whole span/line). When set,
    // hl_group still supplies the underline's color but no longer swaps
    // the text's foreground -- ignored if whole_line is set or the span
    // is empty. Distinct from VTermCell::underline (src/vterm.h), which
    // is terminal-emulator cell state, not an editor decoration.
    bool underline = false;
    // Org emphasis (*bold*/\/italic\//+strike+, kBuiltinOrg): the editor's
    // single monospace font (g_font, main.cpp) has no real bold/italic
    // face, so these are faked at draw time -- bold as a double-draw
    // offset by 1px, italic as an rlgl shear transform around the same
    // DrawTextEx call recoloring already uses, both drawn over
    // [col_start, col_end) the same way hl_group's own text-recolor
    // redraw is (see DrawPane, main.cpp) -- ignored if whole_line is set
    // or the span is empty, same as underline. strikethrough is a plain
    // line through the span's vertical middle, the same primitive
    // underline already uses just at a different y, and the one style
    // here with a *real* (non-faked) equivalent already elsewhere in this
    // codebase -- see OfficeFontFor's own comment (main.cpp) on why the
    // docx/office viewer draws it as an overlay line too rather than a
    // font variant.
    bool bold = false;
    bool italic = false;
    bool strikethrough = false;
    // Virtual text: inline (drawn before col_start, doesn't touch the
    // buffer) or overlay (drawn *instead of* [col_start, col_start+len)).
    std::string virt_text;
    std::string virt_text_hl;
    bool virt_overlay = false;
    // An overlay over nothing: with virt_overlay, `virt_text` is drawn
    // before col_start and the row's own text from there on moves right
    // by its width (col_end is ignored). What a prefix that must not cover
    // the text needs -- the file's line numbers down an include block
    // (Editor::MepmlScan) -- where a plain virt_text paints over it.
    bool virt_insert = false;
    // Anchors virt_text to just past the *end of this row's own text*
    // (buf.lines[row].size()) instead of col_start -- for an annotation
    // that describes the whole line (e.g. a diagnostic message) rather
    // than concealing/replacing a specific span the way virt_overlay's
    // col_start-anchored text does. Without this, a line-describing
    // virt_text drawn at its diagnostic's own (usually mid-line) column
    // paints directly over whatever real buffer text follows it, with no
    // background cover -- confirmed exactly this bug report ("diagnostic
    // text shows up overtop of the text") before this field existed.
    bool virt_text_eol = false;
    std::string sign;  // gutter glyph; empty = none. Multi-byte UTF-8 (a
                        // Nerd Font icon glyph) is valid here, not just a
                        // single ASCII char -- main.cpp's DrawUiText is
                        // what actually renders it.
    std::string sign_hl;
    // Draws a small filled shape (sign_hl's own color) behind `sign` in
    // the gutter instead of just plain colored text -- a "badge" look,
    // so a signal reads as a marked-up symbol rather than as one more
    // character in the margin. `sign_shape` picks the outline here
    // ("triangle" for a hazard sign, a disc otherwise) instead of
    // replacing `sign` the way it does on its own; the diagnostics
    // renderer uses the pair to say a severity with a shape and a glyph
    // rather than with a color alone (mep.lsp_render_diagnostics).
    bool sign_badge = false;
    // Draws a geometric mark in the sign column instead of a text glyph
    // (`sign` is ignored when this is set, unless `sign_badge` is also
    // set -- then this names the badge's outline and `sign` is the glyph
    // drawn inside it): "bar" is a full-height
    // vertical stripe, "delete"/"topdelete" a short horizontal stripe
    // along the row's bottom/top edge, "changedelete" both a bar and a
    // bottom stripe. This is what the git gutter draws its hunk marks
    // with -- gitsigns.nvim's own look, which in Neovim comes from box-
    // drawing/block glyphs (U+2503, U+2581, U+2594). None of those are
    // in any of mep's four embedded UI fonts (g_font is an ASCII-only
    // bake; see kIconCodepointRanges/kSymbolCodepointRanges, main.cpp),
    // so asking for them by text would draw blanks -- rectangles get the
    // same look with no font coverage to depend on.
    std::string sign_shape;
    int priority = 0;
    // Colorizer swatch (Part III Phase 13): a literal RGB drawn as a small
    // filled square at col_start, bypassing the named-highlight-group
    // system entirely -- the whole point is showing the *exact* parsed
    // color, not its nearest theme role.
    bool has_swatch = false;
    ThemeColor swatch_color;
    // The colour itself behind [col_start, col_end), opaque, with the
    // text over it in black or white as reads better (Editor::Colorize:
    // a `#rrggbb`, `rgb()` or CSS colour name drawn in its own colour).
    bool has_bg_color = false;
    ThemeColor bg_color;
    // Literal RGB text-color override, bypassing the named hl_group lookup
    // entirely -- distinct from has_swatch/swatch_color (which draws a
    // small square *next to* col_start, not a text recolor). Used by
    // Editor::EnterTerminalNormalMode to carry a snapshotted terminal
    // cell's actual ANSI color, which (256-color/truecolor especially)
    // doesn't map onto any of the theme's own named roles the way
    // hl_group's other consumers (syntax highlighting, diagnostics) do.
    bool has_fg_color = false;
    ThemeColor fg_color;
    // Pure concealment (mepml, Editor::MepmlScan): together with
    // virt_overlay and an empty virt_text, hides [col_start, col_end)
    // outright -- DrawPane collapses the columns exactly as it does for a
    // replacement-text overlay, just with nothing drawn in their place.
    // This is what lets nested markup (`*~x~*`, `\color{red}{*x*}`) hide
    // each delimiter on its own while the text between keeps every
    // decoration of its own; one whole-span overlay carrying the inner
    // text as its replacement (org's way) can only carry one style.
    bool conceal = false;
    // Tints [col_start, col_end)'s background with hl_group's colour at a
    // low alpha, under the text (mepml's `=highlight=`).
    bool bg_fill = false;
    // A concealing overlay's replacement drawn at a different size and/or
    // face than the editor's own (mepml's >big< / <small> / \fs{} / \f{}):
    // DrawPane reserves ceil(codepoints * virt_scale) columns for it --
    // deterministic, so the scan can lay out table columns without font
    // metrics -- and draws the text bottom-aligned with the row's body
    // text at g_font_size * virt_scale, from `virt_family` ("" = the
    // editor face, "sans", "serif" or "mono" = the embedded Liberation
    // faces), squeezed horizontally if a proportional face runs wider
    // than its reserved columns. The row reserves headroom above it
    // (Editor::RowTopPadSlots) when the text is taller than a line.
    float virt_scale = 1.0f;
    std::string virt_family;
    // Vertical shift of such a run, in body ems (positive = up): mepml's
    // ^superscript^ and ,,subscript,, are small runs raised / lowered.
    float virt_raise = 0.0f;
};

// `struct Fold` and NormalizeFoldList live in folds.h (included above) --
// split out so the fold invariants can be unit-tested without a window.

// A generic reusable side/dock panel (NVIM_PARITY_PLAN.md Part I Phase 7):
// sections of clickable/hoverable widgets. Scoped down from the plan's
// full design -- rendered as a docked floating box (Phase 3's float
// primitive, edge-anchored instead of centered) rather than a real split
// participating in the pane layout, and keyboard-navigable only for now
// (mouse click-through is a documented follow-up, not blocking every
// later phase that builds a panel on top of this).
struct SidebarWidget {
    std::string id, text, icon, hl, tooltip;
    int on_click_ref = 0;  // Lua function ref (luaL_ref), 0 = none
    // Marks this row as "where the cursor currently is" for a consumer
    // that tracks an external position (kBuiltinStructure's outline, e.g.)
    // rather than the sidebar's own input focus -- drawn as a persistent
    // background tint in DrawSidebars regardless of whether the sidebar
    // itself is focused, unlike the focus-driven PickerSelected row
    // highlight (sidebar_cursor_) which only ever shows on the focused
    // sidebar. At most one widget should set this per render.
    bool current = false;
    // Opt-in word-wrap (added for the Todo panel's own long task titles,
    // kBuiltinActivityBar's mep.activity_todo_panel): when true,
    // Editor::FlattenSidebar splits `text` into multiple SidebarLines --
    // one row becomes several -- instead of the usual one, wrapped to
    // the owning sidebar's own column width (SidebarInstance::size).
    // Every other sidebar (Structure, git, file tree, ...) leaves this
    // false and keeps today's single-row-per-widget behavior unchanged.
    bool wrap = false;
    // The number of leading characters of `text` treated as a fixed
    // hanging-indent prefix when `wrap` is set (e.g. a per-level indent
    // plus a "[ ] "/"[x] " checkbox mark) -- kept verbatim on the first
    // wrapped line, replaced by that many spaces on every continuation
    // line, so wrapped text stays left-justified starting right after
    // the checkbox instead of restarting at column 0. Ignored when wrap
    // is false.
    int wrap_indent = 0;
    // Right-aligned per-row action (e.g. the Buffers sidebar's "x" to
    // delete a buffer without disturbing the rest of the row's own
    // on_click/open behavior): `trailing_icon` is drawn flush against the
    // row's right edge, in its own hit rect carved out of the row's main
    // click/drag rect (DrawSidebars' draw_one) so a click there fires
    // ONLY trailing_on_click_ref (via Editor::ActivateSidebarLineTrailing),
    // never the row's own on_click_ref too. Empty icon = no trailing
    // action at all, the pre-existing single-click-region-per-row
    // behavior every other sidebar keeps unchanged.
    std::string trailing_icon;
    int trailing_on_click_ref = 0;
    // The already-open buffer this row stands for, when it stands for one
    // (the Buffers sidebar's rows; -1 everywhere else). Purely a drag
    // payload: it makes the row draggable onto a pane the same way a row
    // whose `id` happens to name a real file on disk already is
    // (main.cpp's UpdatePaneMouseInteraction), except the drop shows that
    // exact buffer (Editor::OpenBufferInPane) instead of re-opening a
    // path -- so a terminal, a scratch buffer or any other pathless
    // buffer drags just as well as a file-backed one, and dropping a
    // modified buffer can't be confused with re-reading its file.
    int drag_buffer_id = -1;
    // Optional per-byte syntax coloring over `text` (PickerHlSpan; `row`
    // unused), layered over `hl` the way a PickerItem's own spans are
    // (mep.sidebar_set_sections' widget `spans` field). Ignored for a
    // wrap=true widget: FlattenSidebar would have to re-split every span
    // across the wrapped rows, and the one consumer (kBuiltinLearn's
    // identify-the-code rows, Treesitter-highlighted through
    // mep.ts_captures) never wraps code.
    std::vector<PickerHlSpan> spans;
    // Optional inline image (mep.sidebar_set_sections' widget `image` =
    // an already-resolved path, `image_rows` = the row height it takes,
    // default 8): FlattenSidebar expands the widget into image_rows
    // SidebarLines and the renderers draw the texture (the same
    // GetOrLoadOrgInlineImageTexture cache org inline images use) scaled
    // into that box; `text` is ignored for an image widget. kBuiltinLearn's
    // picture quiz is the first consumer.
    std::string image;
    int image_rows = 8;
};
struct SidebarSection {
    std::string id, title;
    bool collapsed = false;
    std::vector<SidebarWidget> widgets;
};
struct SidebarInstance {
    int id = 0;
    std::string title;
    std::vector<SidebarSection> sections;
    std::string position = "right";  // "left"/"right"/"top"/"bottom"
    int size = 34;                   // width (left/right) or height (top/bottom), in cells
    bool open = false;
    // Catch-all for keys HandleSidebarInput doesn't already reserve
    // (j/k/q/arrows/Enter/Escape) -- called with the typed character so a
    // consumer (e.g. Phase 15's file tree) can bind its own keys (create/
    // rename/delete/refresh/toggle-hidden) without the generic sidebar
    // widget needing to know anything tree-specific. 0 = none registered.
    int on_key_ref = 0;
    // Popout preview source (mod1+m, Editor::ToggleSidebarPopout): called
    // with the widget id under the cursor ("" for a section header) each
    // time that changes while this sidebar is popped out, and expected to
    // answer -- synchronously or later, from a job callback -- through
    // mep.sidebar_set_preview. 0 = none registered, in which case the
    // popout is just a larger copy of the docked list with no preview
    // column.
    int on_preview_ref = 0;
    // Tab strip (mep.sidebar_set_tabs): view names drawn on a row under
    // the docked title and beside the popout's title. Tab/Shift-Tab while
    // focused, a click on a name, or mep.sidebar_set_active_tab switch
    // views, each firing on_tab_ref(index, 1-based) so the consumer
    // re-renders its sections for that view (the git panel's Status/Log/
    // Branches/Stash). Empty = no strip, nothing changes.
    std::vector<std::string> tabs;
    int active_tab = 0;  // 0-based index into `tabs`
    int on_tab_ref = 0;
    // Share of its dock's height this sidebar gets when several open
    // sidebars dock on the same left/right edge -- DrawSidebars merges
    // those into ONE column (width = the largest `size` among them, kept
    // in sync by SetSidebarSize) split vertically, each getting
    // stack_share / (sum of the open members' shares) of the column.
    // Adjusted by dragging the divider between two stacked sidebars or
    // mod1+Shift+j/k while one is focused (SetSidebarStackShares); the
    // default 1.0 everywhere means an even split.
    float stack_share = 1.0f;
    // Non-empty groups this sidebar with every other open sidebar (same
    // position) sharing the same string into ONE stack slot with a tab
    // strip of their titles, instead of each getting its own slice of the
    // stacked column -- e.g. the R language UI mode's Plot/Data/Help/R
    // sidebars (kBuiltinLanguageUiR) all set tab_group = "r_ui" so they
    // read as one tabbed panel rather than four stacked ones. Purely a
    // rendering/layout grouping: each member keeps its own id, sections,
    // and (if any) its own internal `tabs` strip underneath the group's
    // -- see Editor::OpenSidebarIdsOn/TabGroupActiveId and DrawSidebars.
    std::string tab_group;
    // Opened straight into the popout (mep.sidebar_popout_open, e.g. the
    // git panel's <leader>gg): while set the sidebar has no docked
    // footprint -- OpenSidebarIdsOn/DockSize/DrawSidebars all skip it --
    // and collapsing the popout closes it outright instead of leaving a
    // docked panel behind. Cleared by a plain OpenSidebar/CloseSidebar.
    bool popout_only = false;
    // Optional third column on the popout's *left* (mep.sidebar_set_parent):
    // read-only text beside the rows, the way a three-column file manager
    // (ranger/yazi) shows the directory holding the one being listed --
    // kBuiltinFileExplorer is the first caller. Drawn only while popped
    // out; parent_current_row (0-indexed, -1 = none) is tinted and kept in
    // view. parent_column false = the usual two-column popout.
    bool parent_column = false;
    std::string parent_text, parent_title;
    std::vector<PickerHlSpan> parent_spans;
    int parent_current_row = -1;
    // Sidebar-specific key bindings ({key, description}, in display order)
    // listed by the `?` help view (mep.sidebar_set_help), above the
    // generic navigation keys every sidebar shares.
    std::vector<std::pair<std::string, std::string>> help_keys;
    // `?` toggled the help view on: FlattenSidebar returns the key list
    // (SidebarLine::Kind::Text rows) instead of the sections until Escape/
    // `?`/q toggles it back, restoring the cursor/scroll saved here.
    bool help_open = false;
    int help_saved_cursor = 0;
    int help_saved_scroll = 0;
    // First flattened-line index drawn at the top of the sidebar's content
    // area -- this sidebar's mirror of Pane::scroll_row. Kept per-instance
    // (rather than a single field alongside sidebar_cursor_) so a sidebar
    // that loses focus (mod1+hjkl back into the pane tree, or another
    // sidebar taking focus) keeps its own scroll position instead of
    // sharing one slot with whichever sidebar happens to be focused right
    // now. Updated once per rendered frame by Editor::UpdateScrollForSidebar
    // (main.cpp's DrawSidebars, the same call shape as UpdateScrollForPane).
    // Column width Editor::FlattenSidebar wraps wrap=true widgets to when
    // > 0, refreshed every frame by whichever draw path last drew this
    // sidebar from the width it ACTUALLY drew at: DrawSidebarPaneContent
    // (main.cpp) measures the hosting pane, DrawSidebars' docked draw_one
    // its dock column. 0 (never drawn yet) falls back to `size`, which is
    // only the docked width -- a pane-hosted sidebar (mep.sidebar_open_pane,
    // e.g. kBuiltinLanguageUiR's Help tab) can be drawn at any width the
    // pane tree gives it, so wrapping to `size` there left long text
    // either clipped or wrapped far short of the pane's right edge.
    int wrap_cols = 0;
    // Flattened index of the row last seen with SidebarLine::current set
    // (-1 = none), so UpdateScrollForSidebar scrolls an unfocused sidebar
    // to it only when it moves.
    int last_current_row = -1;
    int scroll_offset = 0;
    // Pane-hosted rows (DrawSidebarPaneContent) activate on a *double*
    // click, selecting only on a single one -- the docked path's
    // behavior (main.cpp's UpdatePaneMouseInteraction) instead of this
    // path's default "a row is an ordinary button, one click both selects
    // and fires it". Opt-in per sidebar because it only earns its extra
    // click where activating is destructive or navigational enough that
    // doing it by accident hurts: the Buffers sidebar, whose rows open a
    // whole other buffer somewhere else in the layout. Every other
    // pane-hosted sidebar (git's Status/Log, the R UI's tabs, Help)
    // leaves this false and keeps single-click activation.
    bool activate_on_double_click = false;
};

// One flattened, renderable/navigable line of a sidebar: either a section
// header (collapse toggle) or a widget row. Shared by main.cpp's renderer
// and Editor::HandleSidebarInput so the two can't disagree about layout.
struct SidebarLine {
    // Text: a non-interactive row (the `?` key-binding view's lines) --
    // neither a collapse toggle nor backed by a widget.
    enum class Kind { SectionHeader, Widget, Text } kind = Kind::SectionHeader;
    int section_index = 0;
    int widget_index = -1;  // -1 for a header line
    std::string text;
    std::string hl;
    bool current = false;  // mirrors SidebarWidget::current; see its comment
    // SidebarWidget::spans shifted past the icon prefix FlattenSidebar
    // prepends to `text`, so they index this line's own bytes directly.
    std::vector<PickerHlSpan> spans;
    // Image rows (SidebarWidget::image): every line of the expansion
    // carries the path plus its 0-based offset within the block and the
    // block's total rows, so a renderer can position the texture from
    // whichever of the rows is on screen.
    std::string image;
    int image_index = 0;
    int image_rows = 0;
};

// A compact palette (mep.nvim's palettes.lua SPECS/FALLBACKS shape,
// scoped down): a handful of named "role" colors that BuildHighlightGroups
// (editor.cpp) expands into the full named highlight-group set every
// chrome/decoration consumer targets by name. `accent` is the scheme's own
// signature color (gruvbox's orange, dracula's purple, everforest's green,
// ...) -- the one tint the active pane border/header, the highlighted
// workspace/sidebar tab, picker titles/selection and the Accent/AccentTint
// groups all derive from, so switching themes changes more than just bg/fg.
struct Palette {
    std::string name;
    ThemeColor bg, fg, red, green, yellow, blue, purple, cyan, orange, border, accent;
};

// One entry in a picker's item list (NVIM_PARITY_PLAN.md Part I Phase 8).
// `data` is an opaque payload (e.g. a file path) handed back to the
// on_select callback verbatim -- `display` is what's matched/shown.
// `spans` is optional per-item syntax highlighting over `display`
// (PickerHlSpan above); empty for every existing plain-text picker.
struct PickerItem {
    std::string display;
    std::string data;
    std::vector<PickerHlSpan> spans;
    // Optional primary match text (e.g. a runner entry's recipe name when
    // `display` also carries its description). When set, items whose `key`
    // matches the query always rank above items that only match somewhere
    // else in `display`. Empty = match against `display` alone.
    std::string key;
};

// One insert-mode completion candidate (NVIM_PARITY_PLAN.md Phase 22
// follow-up: show which source a candidate came from, and an LSP item's
// signature/doc alongside it). `kind` is a short source tag ("lsp",
// "file", "snippet", "buffer") the popup renders as a badge; `detail`/
// `doc` come from LSP CompletionItem.detail/.documentation and drive the
// side info panel -- both empty for every non-LSP source.
struct CompletionCandidate {
    std::string text;
    std::string kind;
    std::string detail;
    std::string doc;
};

// One node in the Roam backlink-graph view (NVIM_PARITY_PLAN.md Phase 37's
// flagged "no fuzzy backlink-graph visualization" gap, closed). `hop` is
// graph-distance from the note the view was opened on: 0 = that note
// itself (always exactly one such node, rendered at the overlay's center),
// 1 = a note it directly links to or that directly links to it, 2 = a
// link/backlink of a hop-1 note. DrawRoamGraphOverlay's deterministic ring
// layout keys directly off `hop` (ring radius = f(hop)) -- no physics
// simulation, see the comment above Editor::OpenRoamGraph.
struct RoamGraphNode {
    std::string id;
    std::string title;
    std::string path;
    int hop = 0;
};

// One edge between two RoamGraphNode indices (into the same call's nodes
// vector). Undirected for rendering purposes even though the underlying
// `[[id:...]]` link it represents is directional.
struct RoamGraphEdge {
    int a = 0, b = 0;
};

// One labeled jump target (NVIM_PARITY_PLAN.md Part III Phase 13 hints).
struct HintMatch {
    int row = 0, col = 0;
    std::string label;
};

// One quick jump target (Editor::BeginQuickJump): which pane it's in --
// the scan covers every visible text pane, not just the active one --
// plus its position and the one-key label it was given ("" for a match
// past the usable label pool; still highlighted, just not pickable until
// the query narrows further).
struct QuickJumpMatch {
    int pane_id = -1;
    int row = 0, col = 0;
    std::string label;
};

// One leader-key binding (NVIM_PARITY_PLAN.md Part II Phase 11 whichkey):
// `sequence` is the key(s) typed *after* the leader (e.g. "ff" for a
// "find files" bound at <leader>ff). Registered via Lua; executed when the
// accumulated WhichKey-mode prefix matches `sequence` exactly.
struct WhichKeyBinding {
    std::string sequence;
    std::string description;
    int lua_ref = 0;
    int icon = 0;
    std::string icon_hl;
};

// A named leader-key group. `icon` is a Nerd Font codepoint (or zero for
// text-only groups) displayed before the group's key in the which-key popup.
struct WhichKeyGroup {
    std::string label;
    int icon = 0;
    std::string icon_hl;
};

// One row rendered by the which-key popup. Group rows carry their optional
// icon; ordinary command rows leave it at zero.
struct WhichKeyDisplayEntry {
    std::string key;
    std::string label;
    int icon = 0;
    std::string icon_hl;
};

// What a file looked like on disk at the last moment a buffer's text and
// that file's bytes were known to agree -- stamped when the buffer is read
// (FindOrCreateBuffer) and re-stamped after every successful write
// (SaveBuffer). A *different* stamp now means something outside this buffer
// rewrote the file underneath it.
//
// This exists because mep watches nothing. There is no inotify/kqueue/
// FSEvents anywhere in this codebase, so a `git pull` (or a rebase, a
// `git checkout`, a formatter, a second editor, `git` run in one of mep's
// own terminal panes) replaces a file's bytes with no notification of any
// kind, and until this struct there was nothing recorded anywhere that
// could even in principle detect it. The observed consequence was silent
// data loss: pull a branch with an open buffer, save, and the pre-pull text
// is written back over the pulled file -- while `git pull` keeps reporting
// "Already up to date", because HEAD really did move and only the working
// tree was reverted. See SaveBuffer's staleness guard and
// Editor::ReloadChangedBuffersUnder, the two readers.
//
// mtime + size, which is exactly what vim keeps for its own W11/W12 checks
// (b_mtime / b_orig_size) -- not a content hash: this is compared on every
// write and on every git action, and re-reading a large file to hash it
// there would be a real cost for a case two cheap stat fields already
// catch. A rewrite that preserves both the size and the nanosecond mtime is
// the accepted miss.
struct DiskStamp {
    // False means "never stamped" -- a buffer whose file did not exist when
    // it was opened, or any non-file buffer. Readers treat it as "no
    // information", never as "unchanged", so an unstamped buffer behaves
    // exactly as it did before this struct existed.
    bool valid = false;
    long long mtime = 0;  // last_write_time, in the clock's own ticks
    long long size = -1;

    bool operator==(const DiskStamp &other) const {
        return valid == other.valid && mtime == other.mtime && size == other.size;
    }
    bool operator!=(const DiskStamp &other) const { return !(*this == other); }
};

// stat()s `path` into a DiskStamp. An unreadable or missing path comes back
// `valid == false` (not an error): a file deleted under an open buffer is
// not a staleness conflict -- there is nothing newer to protect -- and a
// save that recreates it is what the user wants.
DiskStamp StatDiskStamp(const std::string &path);

// The in-memory content of one file (or scratch buffer). Undo history is
// per-buffer, not per-pane: two panes split on the same buffer share it,
// matching Vim.
struct Buffer {
    std::vector<std::string> lines{""};
    std::string filename;
    bool modified = false;
    // NVIM_PARITY_PLAN.md Part III Phase 12: never persisted, `:w` refuses
    // it the same way an unnamed buffer already does (empty filename) --
    // this flag only distinguishes it for :MepScratch's find-or-create and
    // its tab/status-line label ("[Scratch]" instead of "[No Name]").
    bool scratch = false;
    // The page a mepml presentation shows (Editor::MepmlPresentStart): a
    // generated view of the deck's current slide, never written anywhere
    // -- `:w` refuses it, and edits made in its caret mode are undone.
    bool mepml_present_view = false;
    // A mepml buffer's include blocks (`include=` on a code fence) hold
    // their file's lines between their fences while the document is open
    // (Editor::MepmlFillIncludes), and what each file had when the block
    // last took it is kept here, keyed by mepml::IncludeKey -- how a save
    // tells a block the user edited from one whose file moved on
    // (mepml::IncludeSyncEdits, MepmlSyncIncludesOut).
    std::map<std::string, std::vector<std::string>> mepml_include_synced;
    // mep.buffer_set_hide_line_numbers(id, true): opts a real, ordinary
    // buffer out of the :set number/relativenumber gutter regardless of
    // that global setting -- for a buffer whose lines aren't really "line
    // N of a file" at all (kBuiltinFileTree's editable tree view is the
    // first caller: each row's own icon+name text is the meaningful
    // "position", not its arbitrary line number).
    bool hide_line_numbers = false;
    // mep.buffer_set_wrap(id, false): opts a real, ordinary buffer out of
    // :set wrap's soft-wrap regardless of that global setting -- same
    // "this buffer's rows aren't prose to reflow" reasoning as
    // hide_line_numbers just above, and the same first caller
    // (kBuiltinFileTree's editable tree view: a long path wrapping onto a
    // second visual row reads as a second, indented entry rather than a
    // continuation of the first).
    bool no_wrap = false;
    // mep.buffer_set_footer(id, text, hl?): a one-line key hint drawn along
    // the bottom row of every pane showing this buffer (that row is taken
    // out of the text area) -- the pane-hosted counterpart of a sidebar's
    // `?: help` footer (DrawSidebarFooter). kBuiltinFileTree's tree is the
    // first caller. Empty = no footer.
    std::string footer_hint;
    std::string footer_hint_hl;
    // mep.buffer_set_row_cursor(id, true): this buffer's cursor selects a
    // whole *row*, not a character within it -- so a pane showing it draws
    // the cursor as a full-width row tint (always, regardless of the global
    // :set cursorline) and skips the per-character block cursor entirely.
    // Same "these rows aren't really text" family as hide_line_numbers/
    // no_wrap above, and the same first caller: kBuiltinFileTree's
    // read-only tree view, whose cursor always sits at column 0 -- which is
    // the row's own icon glyph for a top-level entry. The block cursor
    // repaints the glyph under it in NormalBg (so a normal text cursor
    // stays readable), and on an icon that reads as the icon changing
    // color/going dark as the cursor moves down the tree rather than as a
    // cursor at all. Deliberately not set on the oil.nvim-style directory
    // buffers (mep.oil_open), whose lines are genuinely editable text.
    bool row_cursor = false;
    // mep.buffer_set_unlisted(id, true): keeps a real, ordinary buffer out
    // of the buffer *lists* -- the Buffers sidebar (kBuiltinBuffers) and
    // the <leader>bb picker, both of which go through BufferLabelForLua --
    // for a pane whose buffer is an implementation detail rather than a
    // document the user opened. The generic counterpart of the
    // IsSidebarPaneBuffer check in that same function: a sidebar hosted in
    // a pane (mep.sidebar_open_pane) is recognisable from C++, but a panel
    // that predates that machinery and just splits a pane onto a buffer of
    // its own is not, so it says so itself. kBuiltinFileTree's tree view is
    // the first caller -- it is a sidebar in every way that matters to the
    // user, and listing it alongside their open files (under the project
    // root's own name, since that is what it sets as its filename) is the
    // same noise. Set on the tree buffer only, not in the shared
    // mep_tree_new_buffer helper: the oil.nvim-style directory buffers
    // (mep.oil_open) are ordinary editable buffers the user navigated to on
    // purpose, and belong in the list like any other. Lists only, like
    // Buffer::deleted's own note: :bnext/:bprev and the tab strip of the
    // pane actually showing it are unaffected.
    bool unlisted = false;
    // `:bd`/`:bdelete` (Editor::BufferDelete) -- soft-delete, not a real
    // erase from buffers_: buffer_id is treated as a stable index
    // everywhere in this codebase (panes, terminals_, agent-rpc
    // connections' cursor_buffer_id, ...). DropUnusedInitialBuffer used to
    // be the one place that erased-and-shifted instead (a "narrow,
    // startup-only" case, or so the reasoning went) -- it now soft-deletes
    // too, since a directory argument's on_directory_open hook can cache
    // the pre-shift id of a *later* buffer (kBuiltinFileTree's
    // mep_oil_by_dir) before that shift ever ran, silently pointing it
    // at the wrong buffer for the rest of the process. Reindexing every
    // buffer_id-holding site for a general "delete any buffer at any time"
    // command would be exactly the kind of invasive, easy-to-miss-a-site
    // change that class of bug comes from. A deleted buffer is closed out
    // of every pane/tab currently showing it (like `:bd` in real vim) and
    // hidden from buffer_list/
    // bnext/bprev (BufferLabelForLua/BufferNext/BufferPrevious all check
    // this), but its Buffer object -- content, undo history -- stays put
    // at its same index; FindOrCreateBuffer clears this again if the same
    // path is ever opened a second time.
    bool deleted = false;
    // WORKSPACES_PLAN.md decision 3: which Workspace (by stable id) this
    // buffer belongs to; -1 = unscoped (the startup dashboard buffer,
    // :MepScratch, transient help/quickfix-style buffers). Scoped readers
    // (:bnext, :ls, the buffer picker, agent buffer.list) filter on it;
    // global ones (:wa, the :qa guard) deliberately don't.
    int workspace_id = -1;

    // The absolute directory a relative `filename` is relative TO: the
    // process cwd at the moment the buffer was created (CreateEmptyBuffer
    // / FindOrCreateBuffer). Buffer::filename is stored exactly as the file was
    // reached (DisplayPathForBuffer's own comment), so `:e notes/x.org`
    // leaves a name that only means anything against the directory mep was
    // sitting in then -- and ChdirToActiveRoot moves that on every
    // workspace switch. Recorded once so BufferAbsolutePath (and through
    // it every org path: inline images, [[file:...]] links, :file/:dir/
    // :tangle targets, #+INCLUDE:, export output) keeps resolving against
    // the document's real location rather than the newest project's root.
    // Empty when unknown, in which case the workspace root / cwd is used.
    std::string base_dir;

    // The file's identity on disk as of the last read or write of it --
    // see DiskStamp for why this is kept and what reads it. Not persisted
    // in the session file: a stamp from a previous run says nothing about
    // the file now, and restore re-reads from disk anyway (which re-stamps).
    DiskStamp disk;

    // One point in the buffer's edit history: the text, and the folds that
    // were in force over exactly that text.
    //
    // The folds ride along rather than being recovered afterwards because
    // a deletion destroys information no later diff can reconstruct. Delete
    // a run that straddles a fold's start and the fold legitimately shrinks
    // to the rows that survived -- its original start row is simply gone.
    // ShiftFoldsForTextSwap (folds.h's ShiftFoldListForTextSwap) does a good
    // job on every whole-vector swap that has nothing better to go on, but
    // undo *does* have something better: the exact fold set from before the
    // edit. Restoring it is how `u` puts a fold back on `class Gamma` rather
    // than three rows into its body.
    //
    // An entry is a *reverse delta*, not a copy of the whole buffer
    // (plans/PERFORMANCE_PLAN.md 2.5: up to kMaxUndo snapshots of a
    // multi-megabyte file was most of a large buffer's memory, and every
    // `x` or mep.set_line copied it again): rows [start, start + count) of
    // the newer text are replaced by `lines` to get the older text back.
    struct UndoState {
        int start = 0;
        int count = 0;
        std::vector<std::string> lines;
        std::vector<Fold> folds;
    };
    std::vector<UndoState> undo_stack;
    std::vector<UndoState> redo_stack;
    // The text as of the newest undo checkpoint -- what the deltas above
    // are taken against -- and whether a checkpoint is open: PushUndo
    // opens one (remembering the folds of that moment), and the next
    // PushUndo/Undo/Redo closes it into an undo_stack entry by diffing the
    // text now against undo_base. One copy of the buffer, not one per step.
    std::vector<std::string> undo_base;
    std::vector<Fold> undo_pending_folds;
    bool undo_pending = false;
    // Every undo step, including the one still open (what callers used to
    // read as undo_stack.size()).
    size_t UndoDepth() const { return undo_stack.size() + (undo_pending ? 1 : 0); }
    void ResetUndo() {
        undo_stack.clear();
        redo_stack.clear();
        undo_base.clear();
        undo_pending_folds.clear();
        undo_pending = false;
    }

    // Marks (m{a-z}) are per-buffer in Vim, not global -- `a jumps to
    // nothing if it was set in a different buffer. Row is clamped (not
    // shifted) against edits that move lines around, a deliberate
    // simplification noted as a stretch goal in VIM_PARITY_PLAN.md.
    std::unordered_map<char, CursorPos> marks;
    // The position before the last "big" jump (G, gg, a search, or a mark
    // jump itself) in this buffer, for `` / '' to jump back to.
    CursorPos last_jump_from;
    bool has_last_jump = false;

    // Decorations, keyed by namespace id (see Editor::CreateNamespace).
    std::unordered_map<int, std::vector<Decoration>> decorations;
    int next_decoration_id = 1;

    // Folds (NVIM_PARITY_PLAN.md Part I Phase 5): possibly-nested inclusive
    // row ranges, each independently open/closed. No explicit tree -- a
    // "nested" fold is just an entry whose range sits inside another's;
    // operations that care about nesting (toggle-at-cursor) simply pick
    // the smallest range containing the row. Providers (org/markdown
    // headline depth, treesitter fold queries, ...) replace this whole
    // vector wholesale each recompute rather than diffing it.
    std::vector<Fold> folds;
    // vim-style 'foldlevel', stepped by zm/zr and snapped to an extreme by
    // zM/zR (Editor::AdjustFoldLevel/SetAllFoldsClosed): folds nested no
    // deeper than this stay open, anything deeper is closed. -1 means
    // "never explicitly set" -- treated as the deepest level present
    // (i.e. everything open), matching a freshly loaded/folded file where
    // nothing's been collapsed yet.
    int fold_level = -1;
    // vim's 'foldenable', toggled by zi (and set either way by zn/zN).
    // Folding is not implemented as a render-time gate -- every site that
    // hides a row reads Fold::closed directly -- so "disabled" is stored
    // as what it looks like: every fold forced open, with the rows that
    // *were* closed remembered here (by start row, the same handle every
    // provider recompute preserves state by) so zN/zi can put them back
    // exactly as they were rather than losing the collapse.
    bool fold_enabled = true;
    std::vector<int> folds_closed_before_disable;
    // Set by zE, cleared by zx: stops the lazy org/mepml/marker rebuild
    // that a fold command would otherwise run, which would resurrect
    // everything zE just eliminated on the very next keystroke. Only the
    // *lazy* rebuild is suppressed -- an explicit :MepOrgFold/:MepMarkdown/
    // :MepSyntaxFold still builds folds, since that is the user asking for
    // them outright.
    bool fold_providers_suppressed = false;
    // Set by the first Editor::RecomputeMepmlFolds on a mepml buffer: that
    // one builds the folds of code blocks the exports leave out
    // (`//? Exports: results`, `exports=results`/`none`) closed, so a
    // document opens reading the way it exports. Every later rebuild
    // keeps whatever the user has opened or closed since.
    bool mepml_folds_seeded = false;
    // The mepml render toggle (the pane header's eye button, <leader>kr,
    // :MepmlRawToggle): the document shows as its own text, coloured by
    // its tree-sitter grammar alone -- Editor::MepmlScan emits nothing and
    // fills none of the registries (cards, tables, captions, \toc, heading
    // sizes, results), and its maths is not rendered. Per buffer: every
    // pane showing the document agrees.
    bool mepml_raw = false;
    // The document view toggle (<leader>kv, :MepmlViewToggle; for an Org
    // or Markdown document :OrgViewToggle / :MarkdownViewToggle, which
    // read and set this same flag): the document
    // stays rendered on every row, the cursor's included. Rendering is
    // otherwise reveal-to-edit -- the cursor's row (and the caption, alt
    // text or formula it is in) shows its source -- so what is drawn
    // depends on where the caret is. With this on it depends on the
    // document and its style sheets alone: the ground truth the exports
    // are measured against. Every site that puts source back for the
    // cursor (Editor::MepmlScan's cursor row, OrgLatexRenderForRow,
    // OrgLatexInlineRevealed, MepmlFoldSummaryForRow, WrapLenForRow and
    // DrawPane's heading and alignment reveals) asks this flag; the caret
    // is drawn as an outline round its row rather than a block on a
    // glyph, since the row's columns are no longer the file's. Raw
    // (mepml_raw) still wins: raw shows nothing rendered at all. Per
    // buffer, like mepml_raw. An Org or Markdown buffer uses the same
    // flag (Editor::OrgHighlightEmphasis, OrgLinkScan, OrgTableWrapScan,
    // MdConceal and DrawPane's card headers all ask it), so one view mode
    // is the ground truth of every document format mep renders.
    bool mepml_view = false;
    // The document is a slide deck (`//? Type: presentation`, as of the
    // last Editor::MepmlScan): its pane header offers a present button.
    bool mepml_presentation = false;
    // Line count the fold list was last normalized against
    // (Editor::NormalizeFolds). Plenty of buffer mutations never route
    // through ShiftFoldsForLineEdit -- undo/redo swap the whole line
    // vector, :e! re-reads the file, mep.buf_set_lines replaces it from
    // Lua, a collaborator's edit lands in a buffer that isn't active --
    // and each of those leaves ranges pointing past the end of the file.
    // A fold whose end_row is beyond EOF is the one that reads as "the
    // fold broke": DrawPane jumps the row cursor straight to end_row, so
    // every line after the fold's start simply stops being drawn. Rather
    // than chase every mutation site, every frame compares this against
    // the live line count (Editor::NormalizeFoldsIfStale) and re-clamps
    // when they differ -- O(folds) only on the frame after a change.
    int folds_normalized_line_count = -1;
    // What each provider had collapsed when it last cleared its own folds,
    // keyed by provider tag and holding the start rows that were closed.
    // Providers all work clear-then-recreate (ClearFoldsFromProvider
    // followed by a run of CreateFold calls), and recreate every range in
    // its default state -- so without this, any provider rebuild reopened
    // everything the user had collapsed. The org/mepml/marker providers
    // each hand-rolled their own version of this; the Treesitter provider
    // behind every code filetype's folds (mep.syntax_fold) did not, which
    // is why closed Python folds sprang open again as the file was edited.
    // Honoured by CreateFold, so every provider gets it for free -- and
    // Editor::WorkspaceFoldsJson's "a provider's recompute preserves the
    // collapsed state by start row" rule finally holds for all of them.
    std::unordered_map<std::string, std::unordered_set<int>> fold_closed_rows_by_provider;

    // Org inline-image rendering: row -> a resolved file path plus that
    // file's native pixel size, populated by Editor::OrgImageScan (and
    // Lua's mep.buf_set_image_row) from [[file:...]] links whose target
    // is a raster image, consulted by DrawPane (main.cpp) when
    // Editor::OrgImagesVisible() is on. Kept fresh regardless of that
    // toggle (rebuilt wholesale on every scan, same "provider replaces
    // its own entries wholesale" convention as `folds` above) so
    // switching the toggle on shows correct state immediately rather
    // than waiting for the next edit.
    //
    // The pixel size is read out of the file's header without decoding
    // it (image_codec::Dimensions, mtime-cached in editor.cpp) because
    // every site that has to know how tall the row renders needs it --
    // DrawPane, DrawPane's cursor-Y lookup, its block-card walker and
    // Editor::UpdateScrollForPane -- and all four get their answer from
    // Editor::OrgImageLayoutForRow, which is a pure function of these
    // two numbers plus the current font metrics. 0/0 means "couldn't be
    // sniffed" and falls back to kOrgImageUnknownSlots (org_doc.h).
    struct OrgImageRender {
        std::string path;
        int width = 0;
        int height = 0;
        // A mepml \video(path) (or a code block's video result): the row
        // draws the clip's current frame and a transport bar under it
        // (Editor::InlineVideoFor, DrawPane's inline-video branch) rather
        // than a picture; width/height are the clip's, 0/0 until known.
        bool video = false;
        // A video's block (the \video line and its caption, or the code
        // block whose result it is): while the cursor is inside it the
        // row shows its source (Editor::MepmlVideoRevealTick).
        int reveal_first = -1, reveal_last = -1;
    };
    std::unordered_map<int, OrgImageRender> org_image_rows;
    // Video rows taken out of org_image_rows while the cursor is in their
    // block, put back when it leaves (MepmlVideoRevealTick). Every
    // renderer path reads org_image_rows alone, so they all agree.
    std::unordered_map<int, OrgImageRender> mepml_hidden_videos;

    // mepml headings (Editor::MepmlScan): row -> `>` depth, for exactly the
    // rows the parser read as headings -- a `> x` line inside a code block
    // or a results region is not one, which a per-line sniff like org's
    // OrgHeadlineLevel could not tell. Read through
    // Editor::HeadingLevelForRow by the same four slot walkers that scale
    // org headlines, so a mepml heading is drawn large the same way.
    std::unordered_map<int, int> mepml_heading_rows;
    // The size each of those headings is drawn at, as a multiple of body
    // text: its element's computed font-size (the style sheets'), read
    // through Editor::HeadingStyleForRow.
    std::unordered_map<int, float> mepml_heading_scale;
    // ... and its weight, slant and alignment (the sheets' font-weight,
    // font-style and text-align), for the scaled line DrawPane draws it as.
    struct MepmlHeadingLook {
        bool bold = false, italic = false;
        int align = 0;  // 0 left, 1 centre, 2 right
        bool underline = false, strike = false;
        std::string line_hl;  // the decoration's colour, "" for the text's
        // The heading's own text colour (the sheets' `color`), "" for
        // DrawPane's per-level default (OrgHeadlineLevel1..3).
        std::string color_hl;
    };
    // (Filled for an Org or Markdown heading too -- Editor::OrgHighlightEmphasis,
    // Editor::MdConceal -- from the same default sheet, so every document
    // format's headings are drawn alike.)
    std::unordered_map<int, MepmlHeadingLook> mepml_heading_look;
    // Rows of running text set centred (1) or flush right (2): their
    // block's text-align in the style sheets. DrawPane shifts such a row
    // within the text width (not the caret's row, nor a soft-wrapped one).
    std::unordered_map<int, int> mepml_row_align;
    // mepml's rows of columns (`\columns(` ... `)`, Editor::MepmlScan):
    // each row's lines and its columns', a column from its `\column(` to
    // its own `)`, with the width it names (a percentage, 0 for a share).
    struct MepmlColumnsBlock {
        struct Column {
            int first_row = 0, last_row = 0, percent = 0;
        };
        int start_row = 0, end_row = 0;
        std::vector<Column> columns;
        // Its rows of running text (paragraphs, list items): measured for
        // wrapping as they are drawn, their markup concealed.
        std::vector<int> prose_rows;
    };
    std::vector<MepmlColumnsBlock> mepml_columns;
    // Where the pane last laid out (Editor::MepmlColumnsPlace) draws the
    // rows of the columns it sets side by side: the display columns a row
    // starts at, right of the text's left edge, and how many it has.
    // Rows of a block the cursor is in are not here: that block is shown
    // as written, one column after another.
    struct MepmlColumnPlace {
        int x_cols = 0, w_cols = 0;
        int block_start = 0, block_end = 0;
        // The columns a row of running text is drawn across (its markup
        // concealed, mepml::ProseColumns), which soft-wrap measures it by
        // in a column (Editor::WrapLenForRow); -1 for any other row.
        int drawn_cols = -1;
    };
    mutable std::unordered_map<int, MepmlColumnPlace> mepml_col_place;
    // ... and the slots that layout moves a row by: back up to the top of
    // its row of columns on each column's first line after the first, down
    // to the foot of the tallest on the row's closing line. Added by
    // Editor::RowTopPadSlots, so every slot walker agrees.
    mutable std::unordered_map<int, int> mepml_col_pad;
    // A presented page's paper (Editor::MepmlPresentStart's view buffer):
    // its slide's `background` in the style sheets, unset for none. DrawPane
    // fills the pane with it under the page.
    OrgCardColor mepml_page_bg;
    // mepml rows holding text drawn larger than body size (Decoration::
    // virt_scale): row -> the largest scale on it, plus a hash of the
    // row's text so an edit since the scan never keeps stale headroom.
    // Editor::RowTopPadSlots turns it into the slots reserved above the
    // row -- read by the same walkers as mepml_heading_rows.
    struct MepmlRowScale {
        float scale = 1.0f;
        size_t text_hash = 0;
    };
    std::unordered_map<int, MepmlRowScale> mepml_row_scale;
    // mepml table rows with a picture in a cell (`| \image(path) |`,
    // mepml::TableCell::image): row -> the cells' images, each in the
    // display columns MepmlTableLayout gave its cell. The pictures are
    // drawn in headroom above the row (Editor::RowTopPadSlots, so every
    // slot walker already agrees on the height), sized by
    // Editor::MepmlTableImageBoxes; `text_hash` drops the entry once the
    // row is edited since the scan.
    struct MepmlTableImage {
        std::string path;
        int width = 0, height = 0;  // native pixels, 0/0 if unknown
        int col = 0, cols = 0;      // the cell's content box, display columns
    };
    struct MepmlTableImageRow {
        std::vector<MepmlTableImage> cells;
        size_t text_hash = 0;
    };
    std::unordered_map<int, MepmlTableImageRow> mepml_table_images;
    // mepml rows drawn as generated content in place of their own text:
    // `\toc` (the headings) and `\bibliography` (the cited entries), one
    // line of styled text per drawn line (mepml::RenderToc/
    // RenderBibliography). Like an inline image, the row claims one slot
    // per line -- read through Editor::MepmlVirtualBlockForRow by every
    // slot walker -- except while the cursor is on it, when it is the
    // raw directive again.
    struct MepmlVirtualBlock {
        std::vector<mepml::RenderedLine> lines;
        size_t text_hash = 0;  // the directive row's text when built
        OrgCardColor wash, border;  // the card behind them: the element's background and border-color
    };
    std::unordered_map<int, MepmlVirtualBlock> mepml_virtual_rows;
    // A folded mepml document header (a run of `//?` lines) reads as its
    // title plus a muted summary of the rest, not as its raw first line;
    // a folded \toc/\bibliography as its title and an entry count.
    struct MepmlFoldSummary {
        std::string title;
        std::string detail;
        float title_scale = 1.0f;  // drawn this much larger than body text (with headroom above, RowTopPadSlots)
        size_t text_hash = 0;      // the fold's first row when built
        std::string title_hl = "OrgHeadlineLevel1";
        // A folded \toc/\bibliography keeps its summary under the cursor,
        // as the unfolded block keeps its rendering (a header's raw `//?`
        // line comes back there instead, to be edited).
        bool keep_under_cursor = false;
    };
    std::unordered_map<int, MepmlFoldSummary> mepml_fold_summaries;
    // mepml's tabs (`\tabs(` ... `)`, Editor::RecomputeMepmlTabFolds): one
    // tab of each set is shown, the rest folded away. The set's opening row
    // folds down to its tab strip, the shown tab's closing row (to the
    // set's end) to a rule under it; this is what DrawPane draws on each.
    // `set` is the set's place among the document's sets (0 first), the key
    // of mepml_tab_active, which holds the tab each set shows.
    struct MepmlTabRow {
        std::vector<std::string> titles;
        int active = 0;
        int set = 0;
        bool footer = false;  // the rule under the shown tab, not the strip
    };
    std::unordered_map<int, MepmlTabRow> mepml_tab_rows;
    std::unordered_map<int, int> mepml_tab_active;
    // The sets' rows and titles when their folds were last built: a scan
    // that finds them changed builds them again.
    size_t mepml_tabs_sig = 0;

    // Org LaTeX/math-mode rendering (<leader>otl, Editor::OrgLatexVisible()):
    // row -> a rendered fragment's PNG path plus how many line-heights tall
    // to display it, populated by Lua's mep.org_latex_scan() (kBuiltinOrgLatex,
    // main.cpp) from $$..$$/\[..\]/#+BEGIN_LaTeX (etc.) fragments, each
    // rendered offline via tectonic+pdftoppm. `slots` is per-entry (unlike
    // org images', which is derived from the figure's own pixel size --
    // see Buffer::OrgImageRender above) since a fragment's
    // rendered height varies hugely -- a bare "$x$" and a multi-line matrix
    // shouldn't claim the same vertical space -- computed by
    // mep_org_latex_render (kBuiltinOrgLatex) from the rendered PNG's own
    // pixel height (mep.image_size) divided by the current line height, so
    // it's already correct by the time it's stored here; DrawPane (main.cpp),
    // its own cursor-Y lookup, and Editor::UpdateScrollForPane (editor.cpp)
    // all just read it back, the same three-site agreement org images'
    // fixed constant needs, just sourced from data instead of a constant.
    // Unlike org_image_rows, only ever populated while the toggle is on --
    // a multi-line fragment's *other* raw source rows must not linger
    // visible once the toggle is off. Unlike an earlier version of this
    // (which hid those other rows behind a 'latex'-provider closed Fold),
    // there's no Fold involved any more: `end_row` records the last raw
    // buffer row the fragment's own source spanned, and DrawPane/its
    // cursor-Y lookup/Editor::UpdateScrollForPane all jump straight from
    // `row` to `end_row + 1` themselves (the same "consume more than one
    // raw row" shape a closed Fold has, just without a fold's own visible
    // "+-- N lines: ... ---" summary line taking a slot of its own --
    // there's nothing left to summarize once the image already shows
    // everything the block ever had to show).
    struct OrgLatexRender {
        std::string path;
        int slots = 1;
        int end_row = 0;
        // Non-empty for a mepml code block's html result: the rows draw as
        // this markup, laid out by mep's HTML engine (DrawPane), instead
        // of as the texture at `path`. `base_dir` resolves its relative
        // <img src>/stylesheet paths (the document's directory).
        std::string html;
        std::string base_dir;
        int html_cols = 0;  // the width (columns) it was laid out at, and is drawn at
        // >= 0 for a mepml code block's running terminal (Editor::MepmlTerminalStart):
        // the rows draw its live screen, and stay drawn under the cursor.
        int term_run = -1;
        // Non-empty for a mepml caption (Editor::MepmlScan): the rows draw
        // as these lines, one slot each, at styled_scale. (A mepml alt
        // text's rows are a render of no slots at all: nothing to draw.)
        std::vector<mepml::RenderedLine> styled;
        float styled_scale = 1.0f;
    };
    std::unordered_map<int, OrgLatexRender> org_latex_rows;
    // mepml code blocks' html results (Editor::MepmlScan), in the same
    // "one row, N slots, skip to end_row" shape -- kept apart from
    // org_latex_rows, which the LaTeX scan clears and refills on its own.
    std::unordered_map<int, OrgLatexRender> mepml_html_rows;

    // Org tables laid out for the screen (Editor::OrgTableWrapScan),
    // for either of two reasons. A table whose width runs past `:set
    // textwidth` draws with re-budgeted columns and its long cells
    // wrapped, so one stored row takes several screen rows. A table
    // whose cells are *narrower* drawn than stored -- one holding
    // `[[file:x][desc]]` links, padded in the file to its markup's width
    // -- draws at its rendered widths instead, which closes the dead
    // gutter that padding leaves in the link column; such a row is
    // usually one line, not several. Display-only either way -- the file
    // keeps its own text (see org_doc.h's own section for why wrapping
    // *into* the buffer was rejected), and these strings are the only
    // thing the renderer draws for such a row.
    //
    // Same "one row, more than one slot" shape as org_latex_rows above,
    // and the same four-site agreement: DrawPane's row loop, its own
    // cursor-Y lookup (RowSlot) and its org-card slot walk (all main.cpp)
    // plus Editor::UpdateScrollForPane (editor.cpp) all read `lines.size()`
    // back as the row's slot count. Only ever populated while the toggle
    // is on, and never for the row the cursor is on (nor for a row a
    // Visual selection covers) -- concealment's own step-aside, one row
    // at a time, so the rest of the table stays rendered around the line
    // being edited. Every other row of that table keeps the widths it
    // already had, because the layout is planned from the stored cells
    // rather than from which row is stepping aside; absence of an entry
    // is the single signal that a row draws its own text, which is why
    // the four sites above need no cursor test of their own.
    struct OrgTableWrapRow {
        // What this row draws as, top to bottom -- each line carrying
        // the links on it (OrgTableWrapLine, org_doc.h), since the
        // row's own link decorations are skipped along with the rest of
        // them and this layout is the only thing the renderer has.
        std::vector<OrgTableWrapLine> lines;
        int indent = 0;  // display column the rendered leading `|` sits at
        int width = 0;   // rendered columns from `indent` to the trailing `|`
        // Set only on the cursor's own row, laid out with its markup
        // showing: where each byte of the stored line (and the spot just
        // past its end) is drawn -- `line` into `lines`, `col` a display
        // column -- so the caret can sit in the layout.
        std::vector<OrgTableWrapPos> caret;
        // A mepml table's row (Editor::MepmlTableLayout wraps a table
        // wider than the pane the same way): what each run of the layout
        // stands for in the stored row, so its decorations still colour
        // it, and a `caret` map on every row. Its scan can be a frame or
        // more behind an edit, so the entry is for the text hashed here
        // and no other (Editor::TableWrapRowFor).
        std::vector<OrgTableWrapRun> runs;
        bool hashed = false;
        size_t text_hash = 0;
    };
    std::unordered_map<int, OrgTableWrapRow> org_table_wrap_rows;

    // Inline math (a `$x^2$`/`\(x^2\)`/etc. fragment sharing its row with
    // other prose, e.g. "the value $x^2$ matters here"): unlike
    // org_latex_rows above, this can't replace the *whole* row -- mep's
    // row renderer (DrawLineFast, main.cpp) draws one row as one run of
    // text with no notion of a mid-row texture, so surrounding text has to
    // stay. Instead each span joins DrawPane's inline-conceal collapse as
    // one more run: its raw "$...$" columns are blanked by the base pass
    // and reserved at the render's own width, the rest of the row slides
    // left against it, and the texture is drawn into the hole -- so a
    // fragment sits in its line like a word rather than floating in a box
    // the length of its own source. The render is drawn 1:1 (the PNG's
    // DPI already matches the editor font, see DrawPane's
    // OrgLatexInlineScale) on the prose's baseline, and one taller than
    // the line -- a fraction, an \underbrace -- makes room for itself
    // instead of being shrunk: Editor::InlineMathPadFor.
    // A span whose texture hasn't baked yet gets no run and keeps showing
    // its raw source, as does a table cell with no slack to give back
    // before its `|` (that one falls back to painting a background-color
    // cover over the markup). An *empty* path is a span to conceal and
    // not draw: a fragment that wraps across a line break has one span
    // per row it touches but only one render, which goes on the row the
    // fragment started on, so the continuation rows' source is collapsed
    // to nothing rather than left showing as leftover TeX. Populated by
    // mep_org_latex_register_inline (kBuiltinOrgLatex), only while the
    // toggle is on (see org_latex_rows' own comment for why that's a hard
    // requirement here, not just a nicety -- unlike that field this one
    // has no Fold to also gate on, so this map being non-empty is the
    // *only* thing hiding the raw source).
    struct OrgLatexInlineSpan {
        int col_start = 0;
        int col_end = 0;  // exclusive
        std::string path;
        // The whole fragment's source rows (0-indexed, inclusive): a
        // fragment that wraps across line breaks has one span per row but
        // is revealed as a unit, so a cursor on any of its rows puts every
        // row's raw TeX back (Editor::OrgLatexInlineRevealed).
        int first_row = -1;
        int last_row = -1;
        // The render's size and where its baseline is (pixels from its
        // top; -1 when its renderer left no `.base` beside it, and it is
        // centred on the line instead), read once when it is registered:
        // every slot walker asks for them, every frame.
        int width = 0, height = 0;
        float baseline = -1.0f;
        // Which fragment, at which size and backend, this is the render of
        // (Editor::OrgLatexFragmentIdentity; 0 for a span registered without
        // one): what lets a rescan keep a span it would only register again
        // (Editor::OrgLatexScanDelta).
        size_t identity = 0;
    };
    std::unordered_map<int, std::vector<OrgLatexInlineSpan>> org_latex_inline;
    // mepml tables (Editor::MepmlTableLayout) size a cell holding inline
    // maths by its render's drawn columns: the columns each fragment in a
    // laid-out table row was measured at, keyed by (row, col_start), -1
    // for one with no render yet (measured by its source). A render that
    // lands with other columns bumps mepml_table_math_gen, which makes the
    // next frame lay the tables out again (Editor::MepmlTablesStale).
    std::map<std::pair<int, int>, int> mepml_table_math_cols;
    // The columns each laid-out mepml table row is drawn across (its
    // grid's), which is what soft-wrap measures it by rather than its
    // source (Editor::WrapLenForRow): a row whose markup and maths draw
    // narrower than they are written fits on one line.
    std::unordered_map<int, int> mepml_table_row_cols;
    // The spans Editor::MepmlScan conceals on each row, as DrawPane
    // collapses them: {col_start, col_end, columns drawn instead}, in
    // column order. Soft-wrap measures a row by what is left
    // (Editor::WrapLenForRow) rather than by its source, whose markup and
    // TeX wrapped onto lines the drawn text never reached -- blank lines
    // through every box. A row holding a run in a face of its own (only
    // the renderer can measure one) has no entry and is measured raw.
    std::unordered_map<int, std::vector<std::array<int, 3>>> mepml_row_conceal;
    // Rows that are never soft-wrapped: the source rows of a mepml alt
    // text (Editor::MepmlScan), which show -- only under the cursor -- on
    // one line however long they are; DrawPane slides the row sideways to
    // keep the caret in view. WrapLenForRow answers 1 for them.
    std::unordered_set<int> mepml_single_line_rows;
    // Each mepml block with an alt text (Editor::MepmlScan): while the
    // mouse is over the block's rows, [first, last], DrawPane shows the
    // text in a popup by it. [alt_first, alt_last] are the alt text's own
    // source rows (-1: it has none here, a presented slide), where the
    // cursor shows the source itself. An empty text is a decoration's
    // (`\alttext()`). An inline formula's (col_first >= 0) shows while the
    // mouse is over its render; its source runs from byte col_first of row
    // `first` up to (not including) byte col_last of row `last` -- the
    // formula and the \alttext() after it.
    struct MepmlAltNote {
        int first = -1, last = -1;
        int alt_first = -1, alt_last = -1;
        std::string text;
        int col_first = -1, col_last = -1;
    };
    std::vector<MepmlAltNote> mepml_alt_notes;
    unsigned long mepml_table_math_gen = 0;
    // The math preview popup's render (DrawPane, main.cpp) for the
    // fragment the cursor is in. The scan defers that fragment's own
    // render while it is being edited (mep.org_latex_scan), so the popup
    // gets its own, set by mep.buf_set_latex_preview: rows move with the
    // fragment at once, and `path` keeps the last render that compiled
    // until a newer one does. Rows are 0-indexed and inclusive; `col` is
    // the display column the popup lines up with.
    struct OrgLatexPreview {
        std::string path;
        int first_row = -1;
        int last_row = -1;
        int col = 0;
        // The fragment's current source (delimiters included), and the
        // source `path` was rendered from. While they differ -- tectonic is
        // still behind the typing -- the popup lays out `tex` with mep's own
        // math engine (LayoutMathExpression) in the same frame instead of
        // showing the stale PNG.
        std::string tex;
        std::string path_tex;
    };
    OrgLatexPreview org_latex_preview;

    // Org links (Editor::OrgLinkScan): every `[[target]]`/`[[target][desc]]`
    // and every bare `http(s)://...` on a row, in column order. Two
    // consumers, which is why this is a registry rather than just
    // decorations: DrawPane (main.cpp) turns each span into a click
    // region (RegisterClickRegionOnTop -> follow the link), and the scan
    // itself also emits the conceal/underline decorations from the same
    // walk. Rebuilt wholesale on every scan, the same "one provider
    // replaces its own entries" convention as org_image_rows above; kept
    // fresh regardless of whether concealment is on, since clicking a
    // link has to work whether or not its markup is hidden.
    struct OrgLinkSpan {
        int col_start = 0;    // raw markup's first column
        int col_end = 0;      // one past its last (exclusive), like Decoration
        std::string target;   // "https://...", "file:notes.org::*Head", "*Heading", "id:..."
        std::string display;  // what's drawn in its place: the description, or a tidied target
        // A `[[...]]` link, whose markup is concealed down to `display`.
        // False for a bare URL, which is already its own display text and
        // is only ever recolored/underlined, never replaced.
        bool bracketed = false;
    };
    std::unordered_map<int, std::vector<OrgLinkSpan>> org_link_spans;

    // Per-src-block language-server status (<leader>ots): the `#+begin_src`
    // row (0-based, matching OrgBlockCard::begin_row) -> what that block's
    // language server is doing, drawn as one line along the bottom edge of
    // the block's card. Populated by Lua's mep.org_lsp_status_scan
    // (kBuiltinOrgPolyglot, main.cpp), which is the only side that can see
    // the shadow files/clients/server registry the status describes;
    // rebuilt wholesale on every scan, the same "one provider replaces its
    // own entries" convention as org_image_rows above. Only ever populated
    // while the toggle is on -- the scan clears it and returns otherwise,
    // and, like every other org scan here, it only ever runs for the
    // buffer that is current when it fires, so a background pane's org
    // buffer keeps whatever it was last scanned with.
    std::unordered_map<int, OrgLspStatus> org_lsp_status_rows;

    /**
     * @brief Returns the number of lines currently in the buffer.
     * @return The line count.
     */
    int LineCount() const { return static_cast<int>(lines.size()); }
};

// The geometry of an inline-rendered org image -- its target width,
// its centering, and the visual slots it claims -- lives in org_doc.h
// (kOrgImageLineWidthChars / kOrgImageWidthFraction / OrgImageLayoutFor),
// reached from here through Editor::OrgImageLayoutForRow below. Unlike
// the fixed slot count this used to carry, the height is per-image data
// derived from the figure's own native pixel size (Buffer::OrgImageRender),
// so the four walkers that have to agree on a row's slot count all ask
// that one function rather than sharing a constant.

// How DrawPane draws an org headline of each depth (`* ` .. `**** `);
// anything deeper uses the last entry. `scale` multiplies both the font
// size and the per-column advance; `slots` is how many visual slots the
// row claims, which is what buys the room for a scale above ~1.1 --
// LineHeight() is only the font size plus 6px, so a headline confined to
// one slot can barely be drawn larger at all (measured: about 1.09x at
// the default font size, a difference not worth the machinery).
//
// A headline's slot count depends only on its depth -- never on whether
// the cursor is on it -- so moving the cursor through a document can't
// make its layout jump. The extra slot shows as space under the heading,
// which is also what gives an org file its document-like rhythm.
//
// Four separate walkers have to agree on any row whose slot count isn't
// 1 (DrawPane's row loop, its RowSlot converter, its org-card slot map,
// and Editor::UpdateScrollForPane) -- they all go through
// Editor::OrgHeadingExtraSlotsFor so there is one definition of this to
// keep in step, not four.
//
// The scaled draw also uses a *wider* advance per column, so the row's
// columns no longer line up with the fixed g_char_width grid every other
// per-column drawing site (the cursor, the selection, decorations) uses.
// DrawPane therefore falls back to the ordinary unscaled text for a
// headline the cursor is on or a selection covers -- the same
// reveal-to-edit rule the block cards and concealment already follow.
// The row keeps its slot count either way.
struct OrgHeadingStyle {
    float scale;
    int slots;
};
constexpr OrgHeadingStyle kOrgHeadingStyles[] = {
    {1.60f, 2},  // *
    {1.32f, 2},  // **
    {1.12f, 1},  // ***
    {1.00f, 1},  // **** and deeper
};

// One window onto a buffer: its own cursor, scroll position, and Visual
// selection anchor. Identified by a stable id (not a pointer) since the
// split tree it lives in gets restructured on every split/close.
struct Pane {
    int id = 0;
    int buffer_id = 0;
    CursorPos cursor;
    CursorPos visual_anchor;
    int scroll_row = 0;
    // <leader>otr: this pane shows an org buffer as the file's own text --
    // no concealment, no scaled headlines, no images/LaTeX/block cards/
    // laid-out tables. Per *pane* rather than per editor (the way the
    // eight ot* toggles beside it are) so the same file can be raw source
    // in one split and a rendered document in another; a split inherits
    // it from the pane it split off. Never read directly -- every gate
    // asks Editor::PaneOrgPlain(pane), which is also what makes it a
    // no-op on a buffer that isn't org.
    bool org_plain = false;
    // Set each frame by UpdateScrollForPane (called once per rendered pane
    // from main.cpp, the only place that knows pixel geometry) so H/M/L
    // have something to work with without editor.cpp needing to know
    // anything about rendering.
    int visible_lines = 1;
    // Also set each frame by DrawPane (main.cpp, via SetPaneTextCols): how
    // many monospace columns of text fit between this pane's gutter and its
    // right edge, regardless of :set wrap. Read back through
    // TextColsForBuffer / mep.buffer_text_cols so Lua-rendered buffers
    // (kBuiltinLanguageUiR's Help tab) can hard-wrap prose with hanging
    // indents to the pane's real width instead of a guessed one. 0 until
    // first drawn.
    int text_cols = 0;
    // Per-pane buffer tabs (NVIM_PARITY_PLAN.md Part III Phase 14): buffer
    // ids opened in *this* pane, cycled independently of sibling panes and
    // distinct from the top-level tab bar (Tab). Lazily (re)seeded from
    // `buffer_id` by Editor::EnsureBufferTabSeeded() wherever it might be
    // stale, rather than kept in sync at every `buffer_id` assignment site.
    std::vector<int> buffer_tabs;
    int buffer_tab_index = 0;

    // Full jumplist (Ctrl-O/Ctrl-I), per-window like Vim's own -- distinct
    // from Buffer::last_jump_from (the single-slot ``/'' mechanism), which
    // stays as-is. `jumplist_index` follows Vim's own list+index model:
    // it's the index of the entry Ctrl-I would go to next, so it normally
    // sits at jumplist.size() ("live", nothing to go forward to) and
    // decrements/increments as Ctrl-O/Ctrl-I are pressed. See PushJump/
    // JumpListBack/JumpListForward in editor.cpp for the exact semantics.
    std::vector<JumpEntry> jumplist;
    int jumplist_index = 0;

    // Last cursor.row Editor::UpdateScrollForPane saw (-1 = never run
    // yet). Lets it tell "the cursor itself moved a lot this frame" (G,
    // gg, a search, a counted motion) from "the cursor barely moved but
    // scroll_row suddenly needs to move a lot anyway" (stepping onto/off
    // an org inline image or LaTeX fragment, which claim many visual
    // slots for one buffer row -- OrgImageLayoutFor) -- see
    // UpdateScrollForPane's own comment for how this drives its
    // smoothing.
    int scroll_follow_last_cursor_row = -1;

    // Whole rows of view catch-up Editor::UpdateScrollForPane has
    // *earned* but not yet spent, and the GetTime() it last topped this
    // up at (-1 = never). Only ever nonzero while sliding through a
    // LaTeX fragment, the one catch-up that is still paced rather than
    // snapped -- see the pacing block in UpdateScrollForPane for why a
    // budget accrued over elapsed time is the only form of this that
    // isn't secretly a function of the display's refresh rate.
    double scroll_catchup_budget = 0.0;
    double scroll_catchup_last_time = -1.0;

    // Sub-row scroll offset (TODO.org "smooth scroll"): how many of
    // `scroll_row`'s own visual slots are scrolled off above the top of
    // the pane. Almost always 0 -- an ordinary row is one slot tall, so
    // there is nothing to be part-way through -- and nonzero only while
    // the view is sliding over a tall org inline image, which claims as
    // many slots as the figure is line-heights tall (OrgImageLayoutFor).
    // Editor::ScrollFigureStep advances it by one slot per j/k so a
    // figure taller than the pane scrolls past one line at a time instead
    // of being skipped whole by a single row step; DrawPane (main.cpp)
    // applies it once, as a shift of its whole slot grid, so none of the
    // four slot-counting walkers has to learn about a partial top row.
    int scroll_sub = 0;
    // The row `scroll_sub` was measured against. A sub-row offset only
    // means anything paired with the row it is an offset *into*, and
    // plenty of code moves `scroll_row` on its own (gg, a search, Ctrl-D,
    // a buffer switch -- every `scroll_row = 0` in editor.cpp), so
    // UpdateScrollForPane drops a stale offset rather than applying it to
    // whatever row the view landed on.
    int scroll_sub_row = -1;
    // The line of a rendered mepml \toc/\bibliography block the cursor is
    // on (Editor::VirtualLineStep): `virt_line` counts from the block's
    // first generated line and only means anything while the cursor is on
    // `virt_row` (UpdateScrollForPane forgets it once the cursor leaves).
    int virt_row = -1;
    int virt_line = 0;
    // The soft-wrap budget (DrawPane's own `wrap_cols`) as of this pane's
    // last render, recorded by UpdateScrollForPane. Key handling --
    // ScrollFigureStep and the mouse wheel -- has to count visual slots
    // too, and unlike the render path it has no pixel geometry of its own
    // to derive the budget from. 0 (wrap off) until first drawn, matching
    // main.cpp's own "wrap_cols <= 0 means wrap is off" convention.
    int wrap_cols = 0;
    // mod1+Shift+s (Editor::ToggleAllSidebars): a sidebar pane taken off
    // screen without leaving the split tree, so showing it again puts it
    // back exactly where it was even if the panes around it were split,
    // closed or resized meanwhile. Every layout pass skips hidden leaves
    // (VisibleSplitChildren), which is all that hiding is. Runtime only.
    bool hidden = false;
};

enum class SplitDir { Leaf, Horizontal, Vertical };

// A node in a tab's split-pane tree. Leaf nodes hold a Pane; Horizontal/
// Vertical nodes hold 2+ children laid out top-to-bottom or left-to-right.
struct SplitNode {
    SplitDir dir = SplitDir::Leaf;
    Pane pane;  // valid when dir == Leaf
    std::vector<std::unique_ptr<SplitNode>> children;  // valid otherwise
    // Each child's share of this node's extent along the split axis,
    // summing to 1.0, parallel to `children` (empty means "equal shares",
    // the default). Only ever populated by Editor::ResizeActivePane;
    // anything that changes `children.size()` (split/close/ApplyLayout)
    // leaves the old vector's size mismatched on purpose rather than
    // patching it up -- every reader (ComputeRects, ResizeActivePane's own
    // EnsureShares) treats a size mismatch as "equal shares", so a resize
    // struct simply reverts to equal the next time its own child count
    // changes instead of carrying stale ratios forward.
    std::vector<float> shares;
};

// Whether anything under `node` is on screen (some leaf not Pane::hidden).
bool SplitNodeVisible(const struct SplitNode *node);
// The children of split node `node` that are on screen, each with its
// share of the split axis. Every layout pass (Editor::ComputeRects,
// main.cpp's ComputePaneScreenRects and DrawPaneTree) lays out exactly
// these, so the three agree on hidden panes. With nothing hidden the
// shares are the node's own (`shares`, or equal) untouched; otherwise
// the visible children's shares are rescaled to fill the axis between
// them.
struct VisibleSplitChild {
    int index;    // into node->children
    float share;  // of the node's extent along its split axis
};
std::vector<VisibleSplitChild> VisibleSplitChildren(const struct SplitNode *node);

struct Tab {
    // Stable identity from Editor::next_tab_id_ (never an index: :tabdelete
    // shifts every later tab down a slot), so Lua state keyed by tab -- the
    // built-in per-tab terminal's tab -> buffer map (kBuiltinTabTerminal)
    // -- survives tabs being closed/reordered around it. Runtime-only,
    // like pane ids: a session restore hands the rebuilt tabs fresh ids.
    int id = 0;
    std::unique_ptr<SplitNode> root;
    int active_pane_id = 0;
    // Alt+M pane maximize (Editor::TogglePaneMaximize): the pane currently
    // maximized (-1 = none; pane ids start at 0), and every split's `shares` from just before
    // the first maximize (pre-order over the tree), restored by the toggle
    // back -- only if the tree still has the same shape (maximize_signature,
    // Editor's LayoutSignature), since a split/close since then makes the
    // saved sizes meaningless.
    int maximized_pane_id = -1;
    std::string maximize_signature;
    std::vector<std::vector<float>> maximize_saved_shares;
};

struct WorktreeEntry;  // workspace_git.h
class Json;            // json.h

// WORKSPACES_PLAN.md: one named group of tabs with its own root directory
// (a git worktree once Phase 6 lands, otherwise the project root) and its
// own set of buffers (Buffer::workspace_id). Identified by a stable id
// from Editor::next_workspace_id_ -- never an index, since workspaces can
// be reordered or closed underneath a buffer/terminal/agent that names one.
struct Workspace {
    int id = 0;
    std::string name;    // "main", "feat-login"; also the branch/dir name
    std::string root;    // absolute; worktree path or project root
    std::string branch;  // "" when not git-backed
    bool primary = false;   // the checkout itself: never a worktree, undeletable
    bool creating = false;  // `git worktree add` still running (drawn dimmed)
    // Phase 7: set from Lua's optional debounced `git status --porcelain`
    // poll (mep.opt.workspace_git_dirty); drawn as a `+` suffix. The `*`
    // suffix (modified buffers) is computed live instead, never from git.
    bool git_dirty = false;
    // Runtime only, never persisted: this workspace's tabs/panes came back
    // from the session file (Editor::RestoreWorkspaceLayout) rather than
    // being the single empty tab MakeWorkspace hands out, so the standard
    // default layout must not be stamped over them. Read from Lua through
    // mep.workspace_list()'s `layout_restored` field, which is what
    // mep.project_apply_default_layout_to_empty_workspaces skips on.
    bool layout_restored = false;
    std::vector<Tab> tabs;
    int active_tab = 0;
};

// One loaded project root (Editor::projects_). Only a bookmark before
// WORKSPACES_PLAN.md; now the top of the Project > Workspace > Tab nesting.
struct Project {
    int id = 0;
    std::string name;  // basename(root)
    std::string root;  // std::filesystem::canonical
    bool is_git = false;
    std::string git_toplevel;  // primary checkout's toplevel; == root normally
    std::vector<Workspace> workspaces;
    int active_workspace = 0;
};

// A pane's position within its tab, normalized to [0,1]. Derived purely
// from the split tree (every split divides its rect into equal shares),
// so directional pane navigation needs no pixel geometry from main.cpp.
struct PaneRect {
    int pane_id = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

class LuaEnv;

// One `:terminal`/`:term` pane's PTY-backed state (Part VI Phase 27+):
// keyed by the buffer id standing in for it in the split tree (a terminal
// pane's Buffer holds no real text -- DrawPane/DrawTerminalGrid render
// straight from `vterm` instead -- so this is where its actual content and
// process handle live). Editor owns these in `terminals_`; VTerm itself
// (vterm.h) is a self-contained VT100/ANSI emulator with no editor or
// job-system dependency, kept as a unique_ptr so this header doesn't need
// to include vterm.h.
struct TerminalSession {
    int buffer_id = 0;
    int job_id = 0;
    std::unique_ptr<VTerm> vterm;
    std::string title;      // argv[0], overridden by an OSC-title if the program sets one
    // Codex's prompt background is selected independently of the embedding
    // theme.  When enabled, DrawTerminalGrid leaves its ANSI backgrounds
    // transparent so the pane's theme background remains authoritative.
    bool ignore_ansi_backgrounds = false;
    // wasm build only: set by TerminalSpawn right after
    // mep_js_pty_connect_start() returns a slot id, cleared by
    // PollTerminals() once mep_js_pty_connect_status() reports ready or
    // failed. Writes/resizes sent while true are harmless no-ops (the
    // underlying WebSocket just isn't OPEN yet); output/exit polling is
    // skipped until it clears.
    bool connecting = false;
    bool exited = false;
    int exit_code = 0;
    // Lines scrolled back from the live tail (0 = viewing the live
    // screen); Shift+PageUp/PageDown adjust this without leaving
    // Mode::Terminal or interrupting keystroke forwarding.
    int scroll_offset = 0;
    int last_rows = 0, last_cols = 0;  // last size ResizePty/VTerm::Resize was called with

    // Live-grid pixel geometry, refreshed every frame by DrawPane on the
    // live-grid path. Lets HandleMouseWheel (editor.cpp) translate the
    // mouse position into a grid cell for wheel-forwarding without reaching
    // into main.cpp's per-frame globals; main.cpp's own mouse dispatch uses
    // its g_terminal_grid capture instead. cell_w/cell_h are the character
    // cell size; grid_x/grid_y the top-left pixel of cell (0,0).
    float grid_x = 0, grid_y = 0, cell_w = 0, cell_h = 0;
    int grid_cols = 0, grid_rows = 0;

    // Mouse text selection, in COMBINED-HISTORY coordinates: row indexes
    // the scrollback+live-grid continuum (the same space as
    // DrawTerminalGrid's combined_index), col is the grid column. Absolute
    // over history so the selection stays put as the view scrolls. anchor
    // is the fixed press point; head follows the drag. Inactive when
    // !sel_active.
    bool sel_active = false;
    int sel_anchor_row = 0, sel_anchor_col = 0;
    int sel_head_row = 0, sel_head_col = 0;

    // The elapsed-time readout for the last command mep ran here
    // (Editor::TerminalRunTimerStart): live while it runs, the total after.
    TermRunTimer run_timer;
};

// One image-viewer pane's decoded content, keyed by buffer id the same way
// TerminalSession is (see its own comment) -- an image buffer's
// Buffer::lines stays a dummy single empty line, real content lives here.
// ImageDoc (image_doc.h) is a raylib-free decoded RGBA8 pixel buffer, kept
// as a unique_ptr so this header doesn't need to include image_doc.h;
// main.cpp is the only place that turns it into a GPU Texture2D.
struct ImageSession {
    int buffer_id = 0;
    std::unique_ptr<ImageDoc> doc;
    // Top-left pixel of the visible viewport into the *scaled* (zoom
    // applied) image, panned by Editor::HandleImageInput and clamped
    // against the scaled image/viewport size by Editor::ResizeImageViewport.
    int pan_x = 0, pan_y = 0;
    // Last pane content size (pixels) DrawPane reported via
    // ResizeImageViewport -- what panning clamps against.
    int viewport_w = 0, viewport_h = 0;
    // 1.0 = the decoded image's native pixel size. +/- (Editor::
    // HandleImageInput) multiply/divide this by kImageZoomStep; = resets it
    // to whatever ZoomImageToFit computes so the whole image just fits the
    // current viewport.
    float zoom = 1.0f;
    // While true (the default), Editor::ResizeImageViewport recomputes
    // `zoom` every frame from the pane's current content size vs. the
    // image's native size, so the image always fits the pane and rescales
    // live as the pane is resized/split -- no stale zoom left over from a
    // previous, differently-sized pane. Editor::HandleImageInput's +/- (and
    // HandleMouseWheel's Ctrl-scroll) set this false and switch to manual
    // zoom, starting from whatever zoom was last computed so the image
    // doesn't jump; '=' sets it back to true, resuming auto-fit.
    bool fit_to_pane = true;
    // Bumped by Editor::OpenImageInPlace every time it (re-)decodes pixels
    // for this buffer id, including a same-path reopen -- GetOrLoadImageTexture
    // (main.cpp) caches its GPU upload keyed on this alongside buffer_id, so
    // a file that gets rewritten in place (the R language UI mode's current
    // figure, updated by further plotting on the same page rather than a
    // new one -- see kBuiltinLanguageUiR's mep_capture_plot) actually shows
    // its new pixels instead of the first upload forever, which is safe for
    // every OTHER image buffer (whose file the codebase already assumes
    // never changes post-decode) since this only moves for a buffer id that
    // was actually re-decoded.
    int decode_generation = 0;
    // Lua registry refs (Editor::CallLuaRef), 0 = none: when either is set,
    // DrawPane's image branch (main.cpp) draws a thin "<"/">" nav header
    // above the image instead of the plain filename-only header, letting a
    // caller (kBuiltinLanguageUiR's merged Plot pane) step through a
    // sequence of images without a separate picker UI. Purely
    // presentation/wiring -- stepping still means re-opening a different
    // path into this pane (mep.open) and re-applying these refs, same as
    // any other *InPlace buffer swap.
    int nav_prev_ref = 0;
    int nav_next_ref = 0;
    // Lua registry ref (Editor::CallLuaRef), 0 = none: when set, Shift+I
    // (Editor::HandleImageInput's char-press loop, alongside its 'e' ->
    // EnterImageEditor case) calls this instead of falling through to
    // whatever Shift+I would otherwise do for a plain image buffer (nothing,
    // today). kBuiltinFileTree's image-viewer toggle is the first caller,
    // pairing with its own buffer-scoped Shift+I hook on the tree buffer
    // (Editor::SetBufferOnImageToggle) to switch back to the tree pane.
    int return_ref = 0;
    // Ctrl-R toggle (Editor::HandleImageInput), mirroring PdfSession::
    // theme_colors/HtmlSession::theme_colors' own "recolor to match the
    // editor's color scheme" meaning and key -- DrawPane's image branch
    // (main.cpp) does the actual luminance recolor. Deliberately defaults
    // false here, UNLIKE those two: an arbitrary photo opened as a plain
    // image buffer shouldn't be forced through a luminance-to-theme-
    // gradient remap the way a mostly-text/diagram document (a PDF page,
    // rendered HTML) already is by default -- callers that DO want that
    // (kBuiltinLanguageUiR's merged Plot pane, whose images are R plots:
    // white background, black/colored lines, much closer in spirit to a
    // document page) opt in per-buffer via mep.image_set_theme/SetImageTheme
    // below rather than this flipping for everyone.
    bool theme_colors = false;
};

// Plain RGBA color (this header stays raylib-free, same reasoning as
// ImageDoc's own comment) -- main.cpp converts to/from raylib's Color at
// the point of use.
struct RgbaColor {
    unsigned char r = 0, g = 0, b = 0, a = 255;
    bool operator==(const RgbaColor &o) const { return r == o.r && g == o.g && b == o.b && a == o.a; }
};

// Tools the in-pane image editor's toolbar offers (IMAGE_EDITOR.md Phase
// 1, plus the selection/move tools added afterward). Pan needs no
// dedicated case in the paint-primitive code below -- it's handled
// entirely by main.cpp's drag tracking, the same as the middle-mouse-drag
// pan every tool gets for free. SelectRect/SelectEllipse/Lasso only ever
// populate an ImageEditorSession::selection (below); they never touch
// layer pixels directly -- ImageEditorDeleteSelection/MoveSelection do
// that, driven by the Delete key / a Move-tool drag.
enum class ImageEditorTool { Pencil, Eraser, Line, Rectangle, Ellipse, Bucket, Eyedropper, Pan, SelectRect, SelectEllipse, Lasso, Move };

// A selection region on an ImageEditorSession, in canvas (image) pixel
// coordinates -- None means no active selection. Rect/Ellipse store their
// bounding box as two unordered corners (x0,y0)-(x1,y1), same convention
// as ImageEditorCommitRect/Ellipse's own arguments; Lasso stores its
// traced path directly (open while still being dragged, implicitly
// closed -- first point connected back to last -- once committed).
// ImageEditorSelectionContains (editor.cpp) is the single per-pixel
// "is this point inside" test every kind funnels through.
enum class ImageEditorSelectionKind { None, Rect, Ellipse, Lasso };
struct ImageEditorSelection {
    ImageEditorSelectionKind kind = ImageEditorSelectionKind::None;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    std::vector<std::pair<int, int>> lasso_points;
};
// Bounding box of `sel`, clamped to [0, width) x [0, height) -- an empty
// (x1 < x0) box for an empty/None selection. Defined in editor.cpp; a
// free function (not an Editor:: method) since it's pure geometry with no
// Editor state to touch -- main.cpp's Move-tool drag preview calls this
// directly to know what rectangle to outline mid-drag.
void ImageEditorSelectionBounds(const ImageEditorSelection &sel, int width, int height, int &out_x0, int &out_y0, int &out_x1,
                                 int &out_y1);

// One layer of an in-pane image-editor session: a full-canvas RGBA8 pixel
// buffer plus display attributes. Always sized width*height*4 to match
// the owning ImageEditorSession -- resizing the canvas isn't supported
// yet (IMAGE_EDITOR.md Phase 2), so every layer in a session stays the
// same size for its whole lifetime.
struct ImageEditorLayer {
    std::string name;
    std::vector<unsigned char> pixels;  // row-major RGBA8, width*height*4 bytes
    bool visible = true;
    float opacity = 1.0f;
};

// One in-pane image-editor pane's state (IMAGE_EDITOR.md Phase 1), keyed
// by buffer id the same way ImageSession is. It can open over an image
// viewer (Editor::EnterImageEditor) or start with a blank canvas
// (Editor::NewImageEditorBuffer). Kept alive for the buffer's whole
// lifetime once opened (not destroyed on Esc back to Mode::Image) so
// undo history/layers survive toggling back and forth; `active` is what
// actually gates whether DrawPane shows the editor UI vs the plain
// viewer (see IsImageEditorActive).
struct ImageEditorSession {
    int buffer_id = 0;
    bool active = false;
    int width = 0, height = 0;
    std::vector<ImageEditorLayer> layers;
    int active_layer = 0;

    ImageEditorTool tool = ImageEditorTool::Pencil;
    int brush_size = 2;
    RgbaColor primary_color{0, 0, 0, 255};
    RgbaColor secondary_color{255, 255, 255, 255};
    // Most-recently-used swatches, newest first, deduplicated, capped at
    // kMaxImageEditorRecentColors (editor.cpp) by PushRecentColor.
    std::vector<RgbaColor> recent_colors;

    // Same pan/zoom semantics as ImageSession (its own comment above) --
    // panned in scaled-canvas pixels, clamped by Editor::
    // ResizeImageEditorViewport/ApplyImageEditorZoom.
    int pan_x = 0, pan_y = 0;
    int viewport_w = 0, viewport_h = 0;
    float zoom = 1.0f;

    // Snapshot-based undo/redo, mirroring OfficeSession/SheetSession's own
    // full-vector-copy convention (not diffs) -- one push per completed
    // stroke/shape/fill/layer-op (Editor::PushUndoImageEditor), never per
    // intermediate pixel write.
    std::vector<std::vector<ImageEditorLayer>> undo_stack, redo_stack;

    // In-progress paint stroke (mouse down -> up), tracked by main.cpp's
    // DrawPane and applied via Editor::ImageEditorStrokeTo: `stroking`
    // marks that PushUndoImageEditor has already fired for this stroke
    // (so a multi-frame drag pushes exactly one undo entry, not one per
    // frame), and last_x/last_y (canvas pixel coords, -1 = none yet) let
    // Pencil/Eraser interpolate a continuous line between frames instead
    // of leaving gaps when the mouse moves faster than one pixel/frame.
    bool stroking = false;
    int stroke_start_x = -1, stroke_start_y = -1;
    int last_x = -1, last_y = -1;

    bool show_grid = false;

    // The active selection (SelectRect/SelectEllipse/Lasso tools), if any
    // -- None means the whole layer is fair game for Move and Delete is a
    // no-op. Persists across tool switches (matching every mainstream
    // image editor: picking a different tool doesn't clear your
    // selection) until Deselect (Edit menu) or a new selection replaces
    // it.
    ImageEditorSelection selection;

    // Flattened (visibility/opacity-composited) pixels, recomputed by
    // Editor::ImageEditorComposite whenever `dirty` -- both main.cpp's
    // texture upload and SaveBuffer's PNG export read this instead of
    // re-compositing themselves.
    std::vector<unsigned char> composite;
    bool dirty = true;
};

// Tools the in-pane 3D modeler's toolbar offers (MODEL3D.md Phase 1).
// OrbitCam/PanCam camera manipulation and Move/Rotate/Scale's on-canvas drag
// are both handled by main.cpp's per-frame mouse-drag tracking (same
// convention as ImageEditorTool::Pan) -- this enum only selects *which*
// drag behavior is active, the same way ImageEditorTool does for painting.
enum class Model3DTool { Select, Move, Rotate, Scale, OrbitCam, PanCam };

// Sparse update for Editor::Model3DSetCamera -- each field is only applied
// if its `has_*` flag is set, so mep.model_camera_set/model.camera_set can
// change just the fields a caller actually passed without first reading the
// current camera back (the same "only touch what's given" convenience as a
// partial table update, not a full replace).
struct Model3DCameraParams {
    bool has_target = false;
    Vec3f target;
    bool has_yaw = false;
    float yaw = 0.0f;
    bool has_pitch = false;
    float pitch = 0.0f;
    bool has_distance = false;
    float distance = 0.0f;
    bool has_fov = false;
    float fov = 0.0f;
};

// Sparse update for Editor::Model3DSetLight (MULTILIGHT_ANIMATION_PLAN.md
// Part A) -- same "only touch what's given" shape as Model3DCameraParams
// above.
struct Model3DLightParams {
    bool has_type = false;
    LightType type = LightType::Directional;
    bool has_position = false;
    Vec3f position;
    bool has_direction = false;
    Vec3f direction;
    bool has_color = false;
    RgbaColorF color;
    bool has_intensity = false;
    float intensity = 1.0f;
    bool has_range = false;
    float range = 10.0f;
    bool has_visible = false;
    bool visible = true;
};

// Sparse per-object update for Editor::Model3DSetTransformsBatch -- one
// array element per object, only applying the has_* fields it sets, same
// convention as Model3DSetTransform's own flags. Lets an agent reposition
// many objects (each to a different transform) in a single call instead of
// one round-trip per object -- added after live dogfooding found a
// 22-call round-trip cost coloring/renaming an 11-object scene one object
// at a time.
struct Model3DTransformUpdate {
    int object_id = 0;
    bool has_position = false;
    Vec3f position;
    bool has_rotation = false;
    Vec3f rotation_deg;
    bool has_scale = false;
    Vec3f scale;
};

// Per-object update for Editor::Model3DSetMaterialsBatch -- same batching
// motivation as Model3DTransformUpdate above.
struct Model3DMaterialUpdate {
    int object_id = 0;
    RgbaColorF color;
};

// One in-pane 3D-modeler pane's state (MODEL3D.md Phase 1), keyed by buffer
// id the same way ImageEditorSession is -- opened directly by Editor::
// What a click does in Mode::CadSketch (plans/CAD_FEM_PLAN.md Part D.5).
// Each drawing tool collects the points it needs and then calls exactly
// one Editor::CadSketchAdd* method, so the tool state here is a click
// counter and nothing more.
enum class CadSketchTool {
    Select,
    Point,
    Line,       // two clicks, then chains from the last point
    Rectangle,  // two clicks (opposite corners), built as four constrained lines
    Circle,     // centre, then a point on the rim
    Arc,        // centre, start, end
};

// A 2D sketch open in a pane. Created by Editor::NewCadSketch, kept in
// Editor::cad_sketch_sessions_ for the buffer's lifetime -- the same
// lifetime rule as every other doc session map in this header.
//
// Deliberately free of any graphics type: `sketch` is plain CPU data
// (cad_sketch.h) and the view is stored as a centre and a scale rather
// than as a transform, so main.cpp owns the only code that turns sketch
// units into pixels.
struct CadSketchSession {
    int buffer_id = 0;
    cad::Sketch sketch;
    // Refreshed by every call that changes the sketch, so the status line
    // and the sidebar always describe the current state rather than the
    // state as of the last explicit solve.
    cad::SketchDiagnosis diagnosis;
    std::vector<cad::Sketch::Profile> profiles;

    // View. `pixels_per_unit` is the zoom; `view_centre` is the sketch
    // coordinate at the middle of the viewport.
    cad::Vec2d view_centre{0.0, 0.0};
    double pixels_per_unit = 48.0;
    int viewport_w = 0;
    int viewport_h = 0;
    // Cleared until the first frame that has both a viewport size and
    // something to look at, so a sketch built before the pane was ever
    // drawn still opens centred.
    bool view_fitted = false;

    CadSketchTool tool = CadSketchTool::Select;
    // Points clicked so far for a multi-click tool, in sketch units.
    std::vector<cad::Vec2d> pending;

    // The current selection. Points and entities are kept apart because
    // most constraints take one or the other, and a constraint applied to
    // the wrong sort is a mistake worth refusing rather than guessing at.
    std::vector<cad::SketchId> selected_points;
    std::vector<cad::SketchId> selected_entities;

    // Set while the mouse is dragging a point; cleared on release.
    cad::SketchId dragging = cad::kNoSketchId;

    bool construction = false;  // place new geometry as construction
    bool show_constraints = true;
    bool snap = true;
    double grid = 0.25;

    // Bumped whenever the geometry changes, so main.cpp can cache what it
    // draws without having to diff the sketch.
    int generation = 0;
    // Set by a solve that could not be satisfied, shown in the pane.
    std::string message;
};

// What the CAD pane is showing (plans/CAD_FEM_PLAN.md Part F.5).
enum class CadView { Shaded, Wireframe, Drawing };

// A CAD part open in a pane. Created by Editor::NewCad or by LoadFile's
// .mepcad/.step/.iges branch, kept in Editor::cad_sessions_ for the
// buffer's lifetime -- the same rule as every other doc session here.
//
// THE DOCUMENT IS THE FEATURE TREE and the body is derived from it. That
// is the whole difference between this pane and Mode::Model3D next door:
// there, the mesh *is* the document and editing means moving vertices;
// here the document is a list of operations and the geometry is what you
// get by replaying them. So `document` is what gets saved and undone, and
// `tessellation` is a cache that any change throws away.
//
// A part read from STEP or IGES has no tree -- those formats carry the
// faces and not the operations -- so `imported` holds the body directly
// and `document.tree` is empty. The pane says so rather than pretending,
// because "you cannot change the extrude distance of this part" is a
// thing the user needs told.
// A viewer (plans/CAD_FEM_PLAN.md Part L).
//
// A camera, a time, and a script. The script says what is in the scene
// at a given time; the pane lets you turn the scene about and scrub the
// time while it does.
//
// WHY THIS IS NOT THE CAD PANE. The CAD pane shows one document -- a
// feature tree and the body it builds -- and its sidebar is that tree. A
// viewer shows whatever a script puts in it, which is routinely several
// things at once and often nothing the kernel has ever heard of: a
// result coloured by a field, a mode at a phase, a probe marker, a
// caption. Making one pane serve both would mean a feature outliner
// beside a scene that has no features.
struct ViewerSession {
    int buffer_id = 0;

    // --- The scene ---------------------------------------------------
    view::Scene scene;
    // Bumped whenever the scene changes, so the pane knows its cached
    // picture is stale without comparing geometry.
    int generation = 0;

    // --- The camera --------------------------------------------------
    // The same idiom CadSession and Model3DSession use, so that turning
    // a part in one pane and a result in another feel like one program.
    Vec3f camera_target;
    float camera_yaw = -45.0f;
    float camera_pitch = 25.0f;
    float camera_distance = 10.0f;
    // Whether the automatic fit has run. A script that sets a yaw or a
    // distance has *not* said where to look: `view.camera{distance=6}`
    // means "six units back from whatever this is", and treating it as a
    // full camera specification left the target at the origin and the
    // scene half off the screen. Only a target pins the target.
    bool view_fitted = false;
    bool camera_target_pinned = false;
    bool camera_distance_pinned = false;

    // --- Time ----------------------------------------------------------
    double time_from = 0.0;
    double time_to = 1.0;
    double time = 0.0;
    bool playing = false;
    // Seconds of scene time per second of wall clock.
    double play_rate = 1.0;
    bool loop = true;

    // --- The script ------------------------------------------------------
    // The .lua bound to this viewer, if any, and the buffer it is open
    // in, so that saving it can rebuild the scene.
    std::string script_path;
    // A Lua registry reference to the on_frame callback, or -1. Owned by
    // LuaEnv, which is what releases it.
    int on_frame_ref = -1;
    // What the last run of the script said, error or otherwise.
    std::string message;
    // Set while the script is running, so a scene-building call knows
    // which viewer it belongs to without being told.
    bool running = false;

    // --- What the pane needs ----------------------------------------------
    int viewport_w = 0;
    int viewport_h = 0;
    bool show_legend = true;
    bool show_mesh_lines = true;
    // What was last drawn, so a frame that changes nothing costs nothing.
    int drawn_generation = -1;
    double drawn_time = 0.0;
    float drawn_yaw = 0.0f, drawn_pitch = 0.0f, drawn_distance = 0.0f;
    Vec3f drawn_target;
    int drawn_w = 0, drawn_h = 0;
    bool drawn_reduced = false;
};

struct CadSession {
    int buffer_id = 0;
    cad::CadDocument document;
    // Geometry read from a file that carries no tree. Empty for a part
    // built here.
    cad::Model imported;
    std::vector<cad::EntityId> imported_bodies;
    bool from_import = false;
    std::string source_path;

    // The mesh of whatever the document currently is, rebuilt on demand.
    cad::TessellationMesh tessellation;
    bool tessellation_valid = false;
    double volume = 0.0;
    int triangle_count = 0;

    // Orbit camera, in the same idiom Model3DSession uses so that the two
    // panes feel like one program.
    Vec3f camera_target;
    float camera_yaw = -45.0f;
    float camera_pitch = 30.0f;
    float camera_distance = 10.0f;
    // Whether the automatic fit has run. A script that sets a yaw or a
    // distance has *not* said where to look: `view.camera{distance=6}`
    // means "six units back from whatever this is", and treating it as a
    // full camera specification left the target at the origin and the
    // scene half off the screen. Only a target pins the target.
    bool view_fitted = false;
    bool camera_target_pinned = false;
    bool camera_distance_pinned = false;

    CadView view = CadView::Shaded;
    // Which feature the outliner has highlighted, or -1.
    int selected_feature = -1;
    // Features whose rebuild failed, for the outliner to mark. Filled by
    // every rebuild.
    std::vector<int> failed_features;

    int viewport_w = 0;
    int viewport_h = 0;
    // Bumped whenever the document changes, so main.cpp can cache.
    int generation = 0;
    std::string message;
};

// OpenModel3DInPlace (LoadFile's .obj/.gltf/.glb/.iqm/.vox/.m3d/.blend
// branch), never standalone. Kept alive in Editor::model3d_sessions_ for the
// buffer's whole lifetime once opened (never reaped), same lifetime rule as
// every other doc session map (images_, image_editors_, htmldocs_, ...).
//
// Deliberately raylib-free, same reasoning as every other *Session struct in
// this header: `scene` is plain CPU data (model3d_doc.h), and camera state
// is stored as yaw/pitch/distance/target rather than a raylib Camera3D.
// Unlike ImageEditorSession, there is no GPU-resource cache field here
// either -- following PdfSession/ImageEditorSession's own actual precedent
// (their GPU textures live in main.cpp's own g_image_editor_textures-style
// file-scope cache, keyed by buffer id, not inside the session struct), the
// per-mesh raylib Model cache lives in main.cpp, invalidated by `dirty`.
struct Model3DSession {
    int buffer_id = 0;
    Scene scene;

    // Set for the placeholder session created immediately by
    // OpenModel3DInPlace for a .blend source, while the actual conversion
    // runs on a background job (Editor::model3d_blend_jobs_) instead of
    // blocking the UI thread -- `scene` is empty and every editing
    // tool/gizmo is inert until this clears. DrawModel3DPane shows
    // `blend_import_status` centered in the viewport instead of the normal
    // sidebars/3D view while true. Always false for every other session
    // (a blank New scene, or any non-.blend import), which populate
    // `scene` synchronously the way they always have.
    bool blend_import_pending = false;
    std::string blend_import_status;

    // Orbit camera around `target`; main.cpp is the only place this turns
    // into a raylib Camera3D's position/target/up (yaw/pitch in degrees,
    // distance in scene units, matching a typical modeling-tool orbit rig).
    Vec3f camera_target;
    float camera_yaw = -45.0f;
    float camera_pitch = 30.0f;
    float camera_distance = 6.0f;
    float camera_fov = 45.0f;

    // Optional camera keyframe animation (ANIMATION_VIDEO_PLAN.md Phase 1).
    // Empty = no animation, today's behavior unaffected. Kept sorted by
    // `time` on every insert so Model3DSampleCameraAtTime can binary-search
    // for the bracketing pair. camera_yaw/pitch/distance/target/fov above
    // remain the *live* viewport camera -- Model3DAnimSetCameraTime writes
    // sampled values into those same fields for preview/scrub, it doesn't
    // replace them with a separate "playback camera".
    struct CameraKeyframe {
        float time = 0.0f;
        Vec3f target;
        float yaw = 0.0f;
        float pitch = 0.0f;
        float distance = 0.0f;
        float fov = 0.0f;
    };
    std::vector<CameraKeyframe> camera_keyframes;

    // Optional per-object keyframe animation (MULTILIGHT_ANIMATION_PLAN.md
    // Part B), mirroring camera_keyframes above exactly: session-only (not
    // saved to the glTF file, not part of undo/redo -- a deliberate choice,
    // not an oversight, matching camera animation's own scope), keyed by
    // Object3D::id (stable across undo/redo -- see Scene::AddObject/
    // next_object_id), each inner vector kept sorted by `time`. An object
    // with no entry here (the common case) is simply not animated --
    // Model3DSampleObjectAtTime falls back to its current live transform.
    struct ObjectKeyframe {
        float time = 0.0f;
        Vec3f position;
        Vec3f rotation_deg;
        Vec3f scale{1.0f, 1.0f, 1.0f};
    };
    std::unordered_map<int, std::vector<ObjectKeyframe>> object_keyframes;

    std::vector<int> selection;  // Object3D ids, in selection order
    Model3DTool tool = Model3DTool::Select;

    bool modified = false;
    // Snapshot-based undo/redo, same full-copy convention as
    // ImageEditorSession::undo_stack/redo_stack above (one push per
    // completed add/delete/transform/material op via Editor::
    // PushUndoModel3D, never per intermediate drag frame).
    std::vector<Scene> undo_stack, redo_stack;

    // In-progress object drag (mouse down -> up) on the Move/Rotate/Scale
    // tools, tracked by main.cpp's DrawPane the same way ImageEditorSession::
    // stroking tracks an in-progress paint stroke: `dragging` marks that
    // PushUndoModel3D has already fired for this drag (one undo entry per
    // drag, not per frame).
    bool dragging = false;

    int viewport_w = 0, viewport_h = 0;
    bool show_grid = true;
    bool wireframe = false;
    // GUI-parity toggles (CHESS_SET_BENCHMARK_PLAN.md follow-up): let a
    // user/agent A/B the live viewport's textured/lit look against a
    // flat-colored and/or unlit one without touching any object's own
    // material. show_textures=false makes SetModel3DObjectMaterial (main.cpp)
    // skip every texture map, falling back to each object's plain color;
    // unlit=true makes the renderer skip its lighting math entirely (see
    // gfx::SetUnlitMode). Both view-only, same as wireframe/show_grid --
    // never affect model.renderToImage unless that call's own params say so.
    bool show_textures = true;
    bool unlit = false;
    // When on, gizmo/free-drag Move/Scale/Rotate edits round their result to
    // a fixed grid/scale/angle step (main.cpp's kModel3DPosSnapStep etc.)
    // instead of the raw continuous drag value -- off by default to match
    // every prior Phase 1/1.5/1.6 drag behavior exactly.
    bool snap_enabled = false;

    // Bumped by any scene mutation. Currently write-only (no reader) --
    // NOT what actually gates the GPU mesh/texture cache rebuild (see
    // scene_generation below for that); kept for whatever future use
    // originally motivated it (mirrors ImageEditorSession::dirty's own
    // role gating its GPU texture re-upload, though that one *is* read).
    bool dirty = true;
    // A fresh, globally-unique value handed out every time `scene` is
    // wholesale-*replaced* (a new blank scene, a file import/reopen,
    // undo, redo) rather than merely edited in place -- NOT bumped by
    // ordinary per-field mutations (position/color/etc. edits), since
    // those never change mesh/texture *content*, only how existing
    // meshes are drawn. main.cpp's GetOrBuildModel3DMeshes/Textures
    // compare this (alongside a plain count check, kept as a fast-path)
    // to decide whether to re-upload -- added after a real, live-found
    // bug: reopening a saved file into an already-open buffer whose
    // previous scene happened to have the same mesh count silently kept
    // rendering the *old* scene's stale GPU-uploaded geometry, since a
    // count-only check can't distinguish "same scene, unchanged" from
    // "completely different scene, coincidentally same count" (see
    // MODEL3D_PLAN.md's account of this bug for the full story). Also
    // bumped by Phase 3 vertex-position edits (Model3DSetVertexPosition
    // and the interactive vertex drag) -- those change a MeshData's own
    // content in place without touching mesh/object *count* at all, the
    // one other case besides whole-scene-replacement the count check
    // can't see on its own.
    int scene_generation = 0;

    // --- Phase 3 vertex-level mesh editing ---
    // Independent of `tool`/`selection` above: those still mean what they
    // always did (which *object(s)* are selected, for the object-level
    // Select/Move/Rotate/Scale tools). When true, the viewport instead
    // shows and lets you drag individual vertices of the one selected
    // object (multi-object selection can't enter mesh-edit mode -- there's
    // no single mesh to show vertices of). Toggled by a dedicated tool-
    // sidebar button/hotkey, not one of the existing Model3DTool values,
    // since it layers *on top of* whichever object tool was last active
    // rather than replacing it (leaving mesh-edit mode returns to that).
    bool mesh_edit_mode = false;
    // Indices into the edited object's own MeshData::positions, in VERTEX
    // units (i.e. index i means floats [3i, 3i+3), not a raw float
    // offset) -- cleared whenever mesh_edit_mode is turned off or the
    // object selection changes.
    std::vector<int> vertex_selection;
};

// Samples `sess.camera_keyframes` at `time` (linear interpolation between
// the two bracketing keyframes; clamped to the first/last keyframe outside
// their time range) and returns the result as a keyframe-shaped value --
// does not mutate `sess`. A free function (not an Editor method) so both
// Editor::Model3DAnimSetCameraTime (editor.cpp, live preview/scrub) and
// Model3DRenderAnimationToVideoFile (main.cpp, ANIMATION_VIDEO_PLAN.md
// Phase 4, offline video export) share one implementation instead of
// duplicating the interpolation. Returns camera_target/yaw/pitch/distance/
// fov as they already are on `sess` (i.e. a no-op sample) if
// `camera_keyframes` is empty.
Model3DSession::CameraKeyframe Model3DSampleCameraAtTime(const Model3DSession &sess, float time);

// True world-space bounds of every object in `scene` (position/rotation/
// scale all applied to every mesh vertex), visible or not. Shared by
// Editor::Model3DFrameAll's own camera-fit math and, from main.cpp, the
// shadow-map pass's light-frustum fit (CHESS_REALISM_PLAN.md Phase 3) --
// one definition of "the whole scene's bounds" for both. Falls back to
// {-1,-1,-1}..{1,1,1} for an empty/meshless scene.
void ComputeSceneWorldBounds(const Scene &scene, Vec3f *out_min, Vec3f *out_max);

// Samples `sess.object_keyframes[object_id]` at `time`, mirroring
// Model3DSampleCameraAtTime exactly (linear interpolation between
// bracketing keyframes, clamped at the ends). If `object_id` has no
// keyframe track at all (the common case -- most objects are never
// animated), falls back to that object's *current live* transform
// straight out of `sess.scene` (a no-op sample), the same "empty track
// means unanimated" shape camera sampling already has. Returns a
// keyframe of all zeros (position/rotation 0, scale 1) if `object_id`
// doesn't exist in the scene at all.
Model3DSession::ObjectKeyframe Model3DSampleObjectAtTime(const Model3DSession &sess, int object_id, float time);

// Visual gap (screen pixels, unscaled by zoom) drawn between consecutive
// pages in the PDF viewer's continuous-scroll stack. Shared between
// Editor::HandlePdfInput's scroll-rebase math (when scroll_y has crossed
// far enough to cross a page boundary) and main.cpp's DrawPane (where it
// positions the next/previous page's texture) -- these two computations
// must agree exactly, or the page boundary rebase_scroll computes and the
// one DrawPane actually renders at drift apart into a visible jump/overlap.
inline constexpr float kPdfPageGapPx = 16.0f;

// Spreadsheet grid geometry lives in sheet_view.h now
// (kSheetRowHeaderW/kSheetColWidth/kSheetRowHeight, plus the clamps and
// steps), together with the functions that compute with it. It used to be
// three bare constants here, justified by sheet cells being fixed-size
// slots so that Editor::ResizeSheetViewport's scroll-follow could be plain
// integer division in this raylib-free file while main.cpp's renderer did
// the same division independently -- the kPdfPageGapPx "must agree
// exactly" convention above.
//
// That convention had in fact already failed: ResizeSheetViewport was
// handed the pane's whole content height while the renderer drew into
// that height minus the formula bar minus the column-letter row, so the
// editor believed in two or three rows that were never drawn and holding
// `j` walked the cursor off the bottom of the visible grid before
// scroll-follow reacted. Cells are no longer fixed-size anyway (per-column
// widths, per-row heights, a pane zoom, and rows a filter hides), so the
// geometry is now computed ONCE, by functions both sides call
// (SheetMeasurePane, SheetFollowCursor, SheetColOffsetX...), rather than
// twice by agreement. Scroll-follow is still done entirely in raylib-free
// code; the one quantity the model genuinely cannot measure, the font's
// line height, is pushed in by SetSheetFontMetrics.

// One PDF-viewer pane's state, keyed by buffer id the same way ImageSession
// is (see its comment) -- a PDF buffer's Buffer::lines is also a dummy
// single empty line. Unlike ImageDoc's fixed one-time decode, PdfDoc
// (pdf_doc.h) content must be *re-rendered* per page/zoom level.
//
// Supports zathura-style continuous vertical scrolling across page
// boundaries (not just panning within one page): `page` is the *anchor*
// page -- the one `scroll_y` is measured from the top of -- and a small
// virtualized window of rasters (anchor page, plus its immediate
// neighbors) is kept rendered at any time via Editor::
// EnsurePdfPagesRastered (one page per frame, anchor first -- see its
// comment), evicting anything outside a slightly wider +-3 keep band so
// short back-jumps stay instant. This keeps memory bounded regardless of
// document length (a 400-page PDF never holds more than ~7 rendered
// pages) while still letting h/j/k/l scroll smoothly through page
// boundaries instead of hard-cutting between pages.
// The parts of a PDF that every pane viewing the same file must agree on:
// the parsed document itself and the set of unsaved markup-annotation
// edits. Held by shared_ptr and pointed at by each viewing pane's
// PdfSession (below), keyed by buffer id in Editor::pdf_buffers_ -- the PDF
// analogue of how a text Buffer's `lines`/`modified` are shared while each
// Pane keeps its own cursor/scroll. This is what makes an annotation added
// in one window appear in the other, and what lets `:w` (a buffer-level
// operation) find the pending edits regardless of which pane is focused.
//
// The `doc` is safe to share across panes' render threads: PdfDoc's reads
// go through XrefTable's mutex-guarded object cache (pdf_xref.h), and the
// only unguarded mutable cache (PdfDoc::Impl::glyph_cache_) is touched
// exclusively on the main thread. Reloads (save / mep.pdf_reload) still
// join every pane's in-flight render_job before mutating the doc in place.
struct PdfBufferState {
    int buffer_id = 0;
    // Fit the whole page in the pane the next time a pane showing this
    // buffer knows its size (Editor::RequestPdfFitPage) -- a slide deck
    // the Run button just built, say, whose pane may not be drawn yet.
    bool fit_page_pending = false;
    // shared_ptr so a background render (PdfSession::render_job) holds its
    // own reference and an in-place reload can't free it under a worker.
    std::shared_ptr<PdfDoc> doc;
    // Annotations created this session but not yet written to the file, in
    // page point space. The file's own existing annotations are re-read per
    // page for drawing (PdfDoc::PageAnnots) and are NOT duplicated here;
    // `pending_annots` holds only the new ones, so a save
    // (PdfDoc::BytesWithAnnotChanges) appends exactly these. Cleared after a
    // successful save+reload (they become ordinary file annots).
    std::vector<pdfannots::PdfAnnot> pending_annots;
    // True while there are unsaved annotations -- gates `:w` and the
    // "modified" buffer flag.
    bool annots_dirty = false;
    // Edits to existing FILE annotations (from_file, src_obj>0, new contents/
    // colour) and deletions of file annotations -- applied on :w alongside
    // pending_annots. Session (pending) annots are edited/deleted in place in
    // pending_annots instead. All three clear after a successful save+reload.
    std::vector<pdfannots::PdfAnnot> annot_edits;
    std::vector<pdfwrite::AnnotDelete> annot_deletes;
    // Bumped on every change to the annotation set above. Each viewing
    // pane's PdfSession remembers the value it last rebuilt its raster
    // overlays against (last_annot_generation) and, when it falls behind,
    // re-derives them (Editor::EnsurePdfPagesRastered) -- so an annotation
    // created in one window shows up in the other on its next frame.
    int annot_generation = 0;
    // The `/` picker's results for what is typed in it so far
    // (Editor::PdfFind); accepting one makes them the pane's search.
    std::string find_query;
    std::vector<PdfTextMatch> find_matches;
    // True when there are unsaved annotation changes of any kind.
    bool HasUnsavedAnnots() const {
        return !pending_annots.empty() || !annot_edits.empty() || !annot_deletes.empty();
    }
    // The file as this document was last read from (or written to) it --
    // the PDF analogue of Buffer::disk, and what Editor::TickPdfAutoReload
    // compares against to notice that pdflatex (or anything else) rewrote
    // the file under an open viewer. Unstamped (valid == false) for a
    // buffer that has no readable file (the wasm build, a PDF handed over
    // as bytes); the watcher leaves those alone.
    DiskStamp disk;
    // A stamp seen on disk that differs from `disk`, and when it was first
    // seen (TickPdfAutoReload's clock, seconds). A compiler writes its
    // output over a stretch of time, so the first differing stamp is a
    // half-written file as often as not; the reload waits until the stamp
    // has held still for a moment (kPdfAutoReloadSettleSec) instead of
    // decoding whatever bytes happened to be there when it first looked.
    DiskStamp seen;
    double seen_at = 0.0;
};

struct PdfSession {
    int buffer_id = 0;
    int pane_id = 0;  // the pane this view belongs to (pdfs_ is keyed by it)
    // The shared per-buffer document + annotation state (above); every pane
    // viewing this buffer points at the same one.
    std::shared_ptr<PdfBufferState> shared;
    // Alias of shared->doc, kept as a direct member so the render/query
    // call sites read `doc` unchanged. shared_ptr: a background render
    // (render_job below) holds its own reference, so reloading the document
    // mid-render can't free it under the worker.
    std::shared_ptr<PdfDoc> doc;
    // Value of shared->annot_generation this pane last rebuilt its raster
    // overlays for; a mismatch (a sibling pane changed the annotation set)
    // triggers a RecomputePdfPageAnnots on the next EnsurePdfPagesRastered.
    int last_annot_generation = 0;
    int page = 0;  // 0-indexed anchor page
    // Vertical: device pixels (post-zoom, i.e. "on-screen" pixels) scrolled
    // into `page` from its top -- can transiently go negative or past the
    // anchor page's on-screen height; Editor::HandlePdfInput re-bases it
    // (adjusting `page`) back into range after every scroll. Horizontal:
    // same panning semantics as ImageSession, clamped against the anchor
    // page's on-screen width.
    float scroll_y = 0;
    int pan_x = 0;
    int viewport_w = 0, viewport_h = 0;
    // Multiplier on top of each cached raster's already-rasterized pixels
    // (NOT on a page's native point size -- see Editor::
    // EnsurePdfPagesRastered). 1.0 = display the last render as-is;
    // Editor::HandlePdfInput keeps this within roughly [0.5, 2.0] by
    // folding larger drifts into a fresh render at a new rendered_scale
    // instead, so text stays crisp. Because rendered_scale absorbs the
    // drift (rendered_scale *= zoom; zoom = 1), the on-screen size of any
    // page is unaffected by a rescale -- only scroll_y/pan_x need
    // reinterpreting across a *page* change, never across a rescale.
    float zoom = 1.0f;
    float rendered_scale = 0.0f;  // px per PDF point every cached raster below shares
    // When to fold `zoom` into `rendered_scale` and re-render, as
    // MonotonicSeconds(); 0 = nothing pending.
    //
    // The band `zoom` is allowed to drift inside is now a few percent
    // rather than [0.5, 2.0], so a page is a real render at the size it
    // is shown rather than a bilinear magnification of a fixed-144dpi
    // raster -- which on a high-density display was costing roughly half
    // the available detail, and blurred thin horizontal strokes
    // (fraction bars, radical overbars) worst of all. The re-render is
    // debounced through this deadline instead of happening per zoom
    // step, so holding +/- or spinning a wheel still scales cheaply on
    // the GPU while it is happening and renders once at the end.
    double zoom_settle_deadline = 0.0;
    // If false, pages render with PDFium's own colors (the PDF's actual
    // content); if true (the default), every rendered page is recolored to
    // match the editor's color scheme (ResolveHlGroup("Normal")/
    // ("NormalBg")) instead of white-paper-with-black-text. Toggled by
    // Ctrl-R (HandlePdfInput). The recoloring itself happens in main.cpp
    // at texture-upload time (see ThemedPdfChannel), not here -- this
    // struct stays raylib-free like ImageSession.
    bool theme_colors = true;

    // Lazily rendered, evicted down to {page-1, page, page+1} every frame
    // by Editor::EnsurePdfPagesRastered. Keyed by page index so it degrades
    // gracefully at document boundaries (no entry for page-1 at page 0).
    struct PageRaster {
        std::vector<unsigned char> rgba;
        int w = 0, h = 0;
        // Bumped whenever this specific page is (re)rendered (new page
        // entered the window, or a rescale invalidated every cached
        // raster). main.cpp's per-page texture cache compares this (and
        // theme_colors) against what it last uploaded.
        int generation = 0;
        // Device-pixel highlight rects for whichever of `search_matches`
        // land on this page, at this raster's own scale -- recomputed
        // alongside rgba (Editor::EnsurePdfPagesRastered) and whenever
        // search_matches itself changes (Editor::RunPdfSearch), so
        // main.cpp's draw code never needs to touch PdfDoc/PDFium itself.
        std::vector<PdfHighlightRect> highlights;
        // This page's own Link annotations (spec 12.5.6.5), device-pixel
        // converted at this raster's own scale -- computed once alongside
        // rgba/highlights above (Editor::EnsurePdfPagesRastered), not
        // every frame: unlike highlights (which only exist for whichever
        // pages currently have a search match), main.cpp's hint-system
        // collection (HINT_SYSTEM.md) would otherwise re-walk this page's
        // /Annots array from raw bytes every single frame a PDF pane with
        // links is on screen, for no benefit -- a link's own rect only
        // ever changes when the page is re-rastered anyway (a rescale),
        // exactly the same event that already invalidates `highlights`.
        std::vector<PdfLinkAnnot> links;
        // This page's markup annotations (existing /Highlight and /Text
        // from the file, plus any session-created ones targeting this
        // page), device-pixel converted at this raster's own scale --
        // computed alongside rgba/highlights/links in
        // Editor::EnsurePdfPagesRastered and redrawn by main.cpp's PDF
        // pane exactly like `highlights`. `pending_index >= 0` marks an
        // unsaved, session-created annotation (drawn with a selection
        // outline; the rest are already in the file).
        std::vector<PdfAnnotDraw> annots;
        // What a tagged PDF describes in words on this page (a figure's
        // alternative text, a formula's, a table's summary), in device
        // pixels like `links`: shown when the pointer rests on one.
        std::vector<PdfDescribedBox> described;
    };
    std::unordered_map<int, PageRaster> rasters;
    int next_raster_generation = 1;
    // The one page render in flight on a worker thread (Editor::
    // EnsurePdfPagesRastered): PdfDoc::RenderPage only reads the loaded
    // document, and a heavy page (a plotted mesh of tens of thousands of
    // paths) can take far longer than a frame -- rendered inline it froze
    // the UI mid-scroll. Collected on a later frame and dropped if the
    // document or render scale changed meanwhile.
    struct RenderResult {
        bool ok = false;
        std::vector<unsigned char> rgba;
        int w = 0, h = 0;
        std::string warning;
    };
    std::future<RenderResult> render_job;
    int render_job_page = -1;
    float render_job_scale = 0.0f;
    const PdfDoc *render_job_doc = nullptr;
    // Memoized PdfDoc::PageWidthPt/HeightPt results -- avoids repeated
    // FPDF_LoadPage/ClosePage round-trips for page-size queries the
    // scroll/rebase math needs every frame while actively scrolling.
    std::unordered_map<int, std::pair<double, double>> page_size_pt;

    // --- '/' text search (Editor::HandlePdfInput) ---
    // True while the user is typing a query after pressing '/' -- captures
    // all subsequent character/Backspace/Enter/Escape input instead of the
    // normal pan/zoom/page-nav keys (mirrors Mode::Command's own
    // input-capture shape, just scoped to this one PdfSession rather than
    // a separate Mode). search_input is the in-progress query text.
    bool search_active = false;
    std::string search_input;
    // The last *submitted* (Enter-confirmed) query; empty means no active
    // search / no highlights. Set together with search_matches by
    // Editor::RunPdfSearch.
    std::string search_query;
    std::vector<PdfTextMatch> search_matches;  // document-wide, in page order
    // Index into search_matches the last `n`/`p`/search-submit jumped to
    // (Editor::GotoPdfMatch); -1 if there's no current match (e.g. a
    // search with zero hits). Drawn more prominently than other matches.
    int search_current = -1;

    // --- 'g' go-to-page prompt (Mode::PdfNav, Editor::HandlePdfInput) ---
    // True while the user is typing a 1-indexed target page after pressing
    // 'g' in Mode::PdfNav -- captures digit/Backspace/Enter/Escape input
    // instead of the nav keys (same session-scoped input-capture shape as
    // search_active above). nav_goto_input is the in-progress digit string.
    bool nav_goto_active = false;
    std::string nav_goto_input;

    // Set once the first time any page reports missing/undecodable content
    // (PdfDoc::RenderPage's out_warning), so Editor::EnsurePdfPagesRastered
    // surfaces the blank-page diagnostic a single time per document instead
    // of re-Notifying every frame the same broken page stays on screen.
    bool content_warning_shown = false;

    // --- markup annotations (highlights + sticky notes) ---
    // The unsaved-annotation set (pending_annots / annot_edits /
    // annot_deletes / annots_dirty) is shared per-buffer, not per-pane -- it
    // lives in PdfBufferState (`shared`) so annotations added in one window
    // appear in every other window on the same file, and `:w` finds them
    // whichever pane is focused.

    // --- click-drag text selection (main.cpp's PDF pane) ---
    // A left-drag over the page selects text; the selection persists after
    // release until the next click or a highlight action consumes it.
    // Anchor/head are in device pixels at `rendered_scale` (zoom-invariant,
    // like the cached rasters), so a mid-drag zoom doesn't warp the anchor.
    bool selecting = false;               // a drag is currently in progress
    int sel_page = -1;                    // page the selection lives on (-1 = none)
    double sel_anchor_dx = 0, sel_anchor_dy = 0;  // drag anchor, device px @ rendered_scale
    // The drag's other end, kept for the same reason the anchor is: the
    // quads alone say where the selection was drawn but not which glyphs
    // it covered, and copying the selection has to resolve it back to
    // glyphs after the mouse has long since moved on.
    double sel_head_dx = 0, sel_head_dy = 0;
    std::vector<pdfannots::Quad> sel_quads;       // current selection, point space

    // --- vim caret (annotate mode) ---
    // A keyboard text caret over the page's text. h/l/j/k/w/b/e/0/$ move
    // it; `v` starts a visual selection anchored at visual_anchor_row/col,
    // extended to the caret (mirrored into sel_quads/sel_page for
    // drawing). -1 = no caret.
    //
    // The caret moves over `caret_rows` -- the page's glyphs grouped into
    // VISUAL lines in reading order (PdfDoc::PageTextRows: top to bottom,
    // and on a two-column page down the left column, then down the
    // right; see pdftext::GlyphRow) -- not over the
    // raw reading order in caret_glyphs, which a typesetter's content
    // stream orders however it likes and which interleaves a line with
    // its own subscripts and big operators. caret_row/caret_col is the
    // real position; caret_glyph is derived from it (the index into
    // caret_glyphs that pair names) so everything that only needs "which
    // glyph is the caret on" -- the caret's own drawing in main.cpp,
    // ResolveAnnotTargetAtCaret -- is unaffected by any of this.
    //
    // Every non-empty visual row is navigable, displayed equations
    // included. They were once left out -- their glyphs sit on several
    // baselines, so a caret stepping through one in raw left-to-right
    // order lurched up and down the page -- but that made an equation
    // unreachable altogether: unselectable, unyankable, and a click on one
    // snapped to the nearest line of prose. The lurching is now fixed
    // in the row's own glyph order instead (PageGlyphRows puts the
    // dominant baseline first and attaches each sub/superscript cluster
    // to the glyph it belongs to), so an equation reads left to right
    // like any other line. PdfTextRow::display_math still marks them,
    // for callers that want to treat them differently.
    int caret_page = -1;
    int caret_glyph = -1;
    std::vector<PdfGlyphBox> caret_glyphs;      // point-space glyphs for caret_page (loaded on demand)
    std::vector<std::vector<int>> caret_rows;   // navigable visual rows, indices into caret_glyphs
    int caret_row = -1, caret_col = -1;         // position within caret_rows
    bool visual_active = false;
    int visual_anchor_row = -1, visual_anchor_col = -1;
    // The page the visual selection was started on. A selection may run
    // across a page break -- a paragraph continuing overleaf is one
    // passage, and asking a model about half of it is not useful -- so
    // the anchor has to remember where it was while the caret moves on.
    int visual_anchor_page = -1;
    // The selection's quads per page, for a selection that spans more
    // than one. Empty for a mouse drag, which is single-page by nature
    // (the pointer is over one page at a time) and keeps using
    // sel_page/sel_quads below; the draw code prefers this when it has
    // anything in it.
    std::map<int, std::vector<pdfannots::Quad>> sel_quads_pages;
    // Mode-local leader: in annotate mode, <space> starts this (a which-key
    // style prefix); the next key is an annotation action (h/n/d/c/1-5/q).
    // Keeps annotate self-contained -- the global <space> leader stays for
    // normal PDF mode.
    bool annot_leader = false;

    // Active highlight colour, an index into Editor's kPdfHighlightPalette
    // (yellow/green/blue/pink/orange). New highlights use it; a palette
    // menu or annotate-mode key changes it.
    int active_color = 0;

    // --- edit / delete of annotations ---
    // A resolved reference to one annotation (session or file), used both
    // for the annotation currently under the mouse (hover_annot, refreshed
    // each frame by main.cpp's PDF pane for the active pane) and as the
    // target the note prompt applies to when editing/attaching.
    struct AnnotTarget {
        bool valid = false;
        int page = -1;
        bool from_file = false;
        int pending_index = -1;   // index into pending_annots when !from_file
        int src_obj = 0, src_gen = 0;  // file object when from_file
        int kind = 0;             // 0 highlight, 1 note
        std::string contents;     // current text (to prefill an edit prompt)
    };
    AnnotTarget hover_annot;       // annotation under the mouse this frame (else valid==false)
    AnnotTarget note_edit_target;  // set while the note prompt is editing/attaching (else standalone note)
    // (The annotation *edit* lists themselves -- annot_edits/annot_deletes,
    // plus pending_annots/annots_dirty above -- are shared per-buffer in
    // PdfBufferState (`shared`), not held here.)

    // --- annotate-mode note text entry ---
    // While true, keystrokes build up a sticky note's text (mirrors
    // search_active); Enter commits it via PdfAddNote at the current
    // selection/match, Escape cancels.
    bool note_input_active = false;
    std::string note_input;
    size_t note_caret = 0;  // byte offset of the insertion caret within note_input (UTF-8 boundary)
};

// One video-playback pane's state, keyed by buffer id the same way
// Image/PdfSession are (see their comments) -- a video buffer's
// Buffer::lines also stays a dummy single empty line, real content lives
// here. Plays back a `.mov` file written by mov::WriteMovFile
// (ANIMATION_VIDEO_PLAN.md Phase 4); `mov` is the demuxed frame index
// (parsed once at open, cheap -- see mov::OpenMovFile's own comment on
// not reading `mdat`), `path` is kept so individual frames can still be
// read lazily via mov::ReadMovFrameJpeg on demand.
//
// Decoded frames are cached windowed around `current_frame`, evicted
// outside that window every call to Editor::EnsureVideoFramesDecoded --
// the exact same lazy/bounded-memory shape as PdfSession::rasters +
// One \video(path) drawn inside a document (Editor::MepmlScan registers
// its row in Buffer::org_image_rows with `video` set; DrawPane, main.cpp,
// draws it), keyed by the file's resolved path so the same clip on several
// rows, or in several buffers, is decoded once. Two decoders: a Motion-
// JPEG .mov (mov_container.h, read a frame at a time as VideoSession does)
// and an MP4 through mp4::Player, whose threads decode H.264 and AAC from
// the file -- Editor::InlineVideoPoll takes what the clock has reached,
// paced by the audio device when the clip has sound (as YoutubePoll is),
// else by wall time. A clip that cannot be decoded keeps `error`, drawn
// in its place.
struct InlineVideo {
    std::string path;
    enum class Backend { None, Mov, Mp4 } backend = Backend::None;
    std::string error;  // why it cannot play; "" when it can
    int width = 0, height = 0;
    double duration = 0.0;  // seconds
    bool has_audio = false;
    long long stamp = 0;  // the file's write time when opened: a rewrite reopens it

    // .mov: the frame index `rgba` holds (-1: none yet).
    mov::MovFile mov;
    int mov_frame = -1;

    // .mp4: the player runs while the clip plays, and once at open to
    // fetch the first frame as its poster (`poster_pending`); it is
    // stopped and dropped when the clip pauses, so a document full of
    // clips keeps no decoder threads and no queued frames around.
    std::unique_ptr<mp4::Player> player;
    bool poster_pending = false;
    double start_sec = 0.0;  // where the player was last started
    gfx::AudioStream audio{};
    bool audio_open = false;
    bool audio_unavailable = false;
    int audio_rate = 0, audio_channels = 0;
    std::vector<int16_t> audio_scratch;
    double tail_started_at = 0.0, tail_clock = 0.0;  // the video's tail after the audio ends (see YoutubeSession)

    // Playback: `position` is the media time on screen; while playing
    // without audio it is wall_base + (now - wall_started_at).
    bool playing = false;
    bool ended = false;
    double position = 0.0;
    double wall_started_at = 0.0;
    double wall_base = 0.0;
    // A drag along the transport bar: the knob follows the mouse
    // (`scrub_to`) and the clip seeks there when the button is released
    // (an MP4 restarts its decoder on a seek, too much for every frame of
    // a drag).
    bool scrubbing = false;
    double scrub_to = 0.0;

    // The frame on screen (frame_w x frame_h RGBA); `frame_serial` bumps
    // whenever it changes, so main.cpp re-uploads only then.
    std::vector<uint8_t> rgba;
    int frame_w = 0, frame_h = 0;
    int frame_serial = 0;
};

// Editor::EnsurePdfPagesRastered, just windowed around a playhead moving
// through time instead of a page anchor moving through scroll position.
// Unlike a PDF page, a given frame index's decoded pixels never change
// (no zoom/theme to re-render for), so there's no PageRaster-style
// generation counter here -- a frame is either in the cache or it isn't.
struct VideoSession {
    int buffer_id = 0;
    std::string path;
    mov::MovFile mov;

    int current_frame = 0;
    bool playing = false;
    // gfx::GetTime()/current_frame snapshot taken whenever playback starts
    // (Editor::HandleVideoInput's Space toggle) -- Editor::
    // EnsureVideoFramesDecoded advances current_frame from elapsed
    // wallclock time relative to this snapshot each frame, rather than
    // incrementing a counter once per draw call (which would tie playback
    // speed to frame rate instead of real time).
    double play_started_wall_time = 0.0;
    int play_started_frame = 0;

    struct DecodedFrame {
        std::vector<unsigned char> rgba;
        int w = 0, h = 0;
    };
    std::unordered_map<int, DecodedFrame> frames;
};

// One music-player pane's state, keyed by buffer id the same way Video/
// ImageSession are (the buffer's Buffer::lines stays a dummy empty line;
// real content lives here). The pane drills an artist/album/song folder tree
// (`root` is the top the :music command opened; `cur_dir` is the level shown
// now, and the breadcrumb is their relative difference); metadata is purely
// the folder/file names, no ID3. Playback owns one gfx::Sound at a time
// (decoded to PCM16 by DecodeAudioFile). The playlist is the songs of the
// album a track was started from, held separately from the browse cursor so
// next/prev and end-of-track auto-advance keep working even as the user
// browses elsewhere in the tree.
struct MusicSession {
    int buffer_id = 0;
    std::string root;
    std::string cur_dir;

    // Browse view of cur_dir: directories first then songs, each sorted
    // alpha (populated by OpenMusicInPlace / directory navigation via
    // ListDirectory -- Editor::DirEntry is a nested type not visible here, so
    // its fields are copied into this flat struct). `selected` indexes into
    // `entries`; `scroll` is a pixel offset into the drawn list (clamped by
    // DrawMusicPane).
    struct Entry {
        std::string name;
        bool is_dir = false;
    };
    std::vector<Entry> entries;
    int selected = 0;
    float scroll = 0.0f;

    // Playback.
    gfx::Sound sound{};
    bool sound_loaded = false;
    bool playing = false;
    float volume = 0.8f;
    std::string cur_song_path;
    std::string cur_title;
    std::string cur_album;
    std::string cur_artist;
    double cur_duration = 0.0;  // seconds, for the transport readout
    // Song paths of the album the current track came from, + the index of
    // the playing one, for next/prev and auto-advance.
    std::vector<std::string> playlist;
    int playlist_index = -1;
};

// One YouTube-player pane's state, keyed by buffer id like MusicSession.
// A search and a resolve are InnerTube requests -- `curl` POSTs run as
// JobManager jobs whose callbacks run on the main thread (youtube_player.h);
// a resolve tries each of yt::PlayerClients() in turn until one hands out
// a playable format. Playback is an mp4::Player (mp4_player.h): its
// threads download and decode with mep's own demuxer and decoders, and
// YoutubePoll takes frames and PCM from its queues. Video is paced by the
// audio stream's played-seconds clock (gfx::AudioStreamPlayedSeconds),
// falling back to wall time when there is no audio device or track.
// `generation` bumps on every stop/start so a callback from a killed job
// can recognise itself as stale.
struct YoutubeSession {
    int buffer_id = 0;

    // --- Search ---
    std::string query;
    std::vector<yt::SearchResult> results;
    int selected = 0;
    float scroll = 0.0f;  // pixel offset into the result list (clamped by DrawYoutubePane)
    bool searching = false;
    int search_job = 0;
    std::string search_error;

    // Thumbnails (mqdefault JPEG per result, fetched one at a time with
    // curl and decoded with jpeg::Decode). `thumb_generation` bumps per
    // search so main.cpp drops the textures of a previous result set.
    struct Thumb {
        std::vector<unsigned char> rgba;
        int w = 0, h = 0;
        bool failed = false;
    };
    std::unordered_map<int, Thumb> thumbs;
    int thumb_generation = 0;
    int thumb_job = 0;
    int thumb_index = -1;
    std::string thumb_bytes;

    // --- Up next: YouTube's own autoplay for the playing video ---
    // Fetched from the next endpoint as soon as a video starts
    // (YoutubeFetchUpNext); `up_next[0]` is what YouTube would autoplay,
    // the rest its end-screen / related column. The end of a video (and
    // n on a track that came from here rather than the result list) plays
    // [0] -- YoutubeAutoplayNext -- so playback follows YouTube's trail
    // instead of marching down the search results. `played_ids` is the
    // recent history, kept out of the list so the trail doesn't loop.
    std::vector<yt::SearchResult> up_next;
    std::string up_next_for;  // the video id the list was fetched for
    int next_job = 0;
    Thumb up_next_thumb;  // [0]'s thumbnail, fetched ahead for the now-playing toast
    int up_next_thumb_job = 0;
    std::string up_next_thumb_bytes;
    std::vector<std::string> played_ids;

    // --- Now playing ---
    yt::StreamInfo info;
    bool info_valid = false;
    std::string now_url;  // watch URL of the current video
    std::string now_title;
    int now_result = -1;  // index into `results`, -1 when opened by URL
    // Channel and thumbnail of a track that came from `up_next` (a result
    // row's own are read from `results`/`thumbs` instead).
    std::string now_channel;
    Thumb now_thumb;
    bool resolving = false;
    int resolve_job = 0;
    size_t resolve_client = 0;  // index into yt::PlayerClients() being asked
    std::string resolve_out, resolve_err;
    std::string status;  // transient readout: "Resolving...", an error, ...
    int generation = 0;

    // --- Playback ---
    std::unique_ptr<mp4::Player> player;  // null until the first video plays
    std::vector<uint8_t> frame_rgba;  // the frame on screen (frame_w x frame_h RGBA)
    int frame_w = 0, frame_h = 0;
    int frame_serial = 0;  // bumps whenever frame_rgba changes (main.cpp re-uploads on change)
    long frames_shown = 0;  // frames taken since start_sec
    std::vector<int16_t> audio_scratch;  // PCM on its way from the player to the device
    gfx::AudioStream audio{};
    bool audio_open = false;
    bool audio_unavailable = false;  // no audio device: the clock runs on wall time
    int audio_rate = 0, audio_channels = 0;
    double start_sec = 0.0;  // where the player was started
    // Wall-clock fallback (no audio): media time = start_sec + wall_elapsed.
    double wall_started_at = 0.0;
    double wall_elapsed = 0.0;
    // Once the audio has run out (decoded to its end and the device queue
    // drained) the audio clock stands still -- short of the last pts by
    // the device's own latency, and short of the video's end whenever its
    // track runs a little longer -- so the final frames would never be
    // reached and the stream never counted as ended. From that moment
    // the clock runs on wall time instead: media time = tail_clock +
    // (now - tail_started_at). 0 = audio still going (YoutubePoll).
    double tail_started_at = 0.0;
    double tail_clock = 0.0;
    bool playing = false;   // a video is loaded and its decoders are running (or finished)
    bool paused = false;
    bool buffering = false;
    bool ended = false;
    float volume = 0.8f;
    bool muted = false;
    double position_sec = 0.0;  // last computed media time (readout + seek base)
    bool show_results = true;   // 'r' hides the result list (theater)
    // '?' shows the pane's own key-binding sheet over the video area (the
    // footer line along the bottom edge advertises it, the same way a
    // sidebar's does -- DrawYoutubePane). Escape/q/? close it again.
    bool show_help = false;
};

// One HTML-preview pane's state, keyed by buffer id the same way Image/
// PdfSession are (see their comments) -- an html buffer's Buffer::lines
// also stays a dummy single empty line, real content lives here as an
// HtmlDoc. Unlike PdfSession's paginated continuous-scroll, layout here is
// one continuous flow (main.cpp's own word-wrap pass, not cached here --
// see html_doc.h's own header on why layout stays out of the raylib-free
// doc model, and DrawPane's html branch for why recomputing it fresh every
// frame is fine at the page sizes this renderer targets); `scroll_y` is
// just a plain pixel offset into that flow, clamped by DrawPane against
// whatever total content height that frame's layout pass computed.
struct HtmlHistoryEntry {
    std::string origin;
    std::string source;
    // Keep the bytes rather than re-reading `source`: remote pages use
    // throwaway fetch files, and browser history should be a snapshot.
    std::string bytes;
};

struct JsRuntime;  // js_engine.h

// One visual line of a laid-out html page's text, for `/`: its words
// joined (whitespace collapsed to single spaces), and its box in page px
// (x from the content's left edge, y in HtmlSession::scroll_y's space).
// xs[i] is where byte i of `text` starts, and xs[text.size()] where the
// line ends, so a match inside it can be boxed.
struct HtmlTextLine {
    std::string text;
    float x = 0, y = 0, w = 0, h = 0;
    std::vector<float> xs;
};

// One occurrence of a `/` query on an html page: a box per line it spans
// (page px, same space as HtmlTextLine), plus the text around it for the
// picker and the match's byte range in that text.
struct HtmlMatch {
    struct Rect {
        float x, y, w, h;
    };
    std::vector<Rect> rects;
    std::string context;
    int hl_start = 0, hl_end = 0;
};

// Every occurrence of `query` in `lines`, top to bottom: case-insensitive
// (ASCII), with any run of whitespace in the query matching one space, and
// free to run from the end of one line onto the next.
// The first `context_limit` matches get their `context`.
std::vector<HtmlMatch> FindHtmlMatches(const std::vector<HtmlTextLine> &lines, const std::string &query,
                                       size_t context_limit = 0);
// How many results the `/` pickers list (and give a context snippet).
constexpr size_t kFindResultLimit = 2000;

struct HtmlSession {
    int buffer_id = 0;
    HtmlDoc doc;
    // Images without a size of their own are CSS px, scaled like the page's
    // lengths (HtmlLayoutCtx::image_scale) -- set for a mail message.
    bool css_px_images = false;
    // The path/URL this was opened from, for the pane header label and
    // for resolving a local <img src="relative/path"> against the page's
    // own directory (DrawPane's html branch) -- not necessarily the same
    // as Buffer::filename, which mep.browse_command may point at a throw-
    // away curl-fetched temp file for a remote URL (kBuiltinTextTools).
    std::string source;
    // The user-facing URL/path this page was actually opened *from* --
    // for a remote page `source` is a throwaway curl-fetched temp file
    // (a fresh one per fetch, see OpenHtmlInPlace's own comment), so
    // reload (mep.browse_reload, kBuiltinTextTools -- needs to know what
    // to re-fetch) and the address bar's own prefill (mep.browse_open_bar)
    // both read this instead. Equal to `source` for a plain local-file
    // open, where there's no such indirection.
    std::string origin;
    float scroll_y = 0;
    int viewport_w = 0, viewport_h = 0;
    // The (viewport width, dark) the CSS was last cascaded for, so DrawPane can
    // re-run ComputeStyles only when they change -- `@media` queries resolve
    // against the pane size (SetCssMediaContext), so a resize across a
    // breakpoint (or a light/dark toggle) has to re-style. -1 forces a first
    // pass. See Editor::RestyleHtmlForViewport.
    float styled_media_w = -1.0f;
    // Smooth-scroll destination a page's scrollIntoView asked for (negative =
    // no animation running); advanced toward each frame by
    // AdvanceHtmlScrollAnimation, cancelled by a user wheel.
    float scroll_anim_target = -1.0f;
    bool styled_media_dark = false;
    // Scrollable `position:fixed` panels (a nav sidebar), recorded each frame by
    // DrawPane with their on-screen rect and scroll range, so WheelScrollHtml
    // can route the wheel to the panel under the pointer (scrolling its own
    // node->fixed_scroll_y) instead of the page. `node` keys back to the DOM
    // element that owns the persistent scroll offset. Rebuilt every frame.
    struct FixedPanel {
        DomNode *node = nullptr;
        float x = 0, y = 0, w = 0, h = 0;  // screen rect
        float max_scroll = 0;
    };
    std::vector<FixedPanel> fixed_panels;
    // Multiplies the pane's base font size -- same +/-/= convention as
    // ImageSession::zoom/PdfSession::zoom (Editor::HandleHtmlInput).
    float zoom = 1.0f;
    // If true (the default, matching PdfSession::theme_colors' own
    // default), the editor's own color scheme takes over: DrawPane skips
    // every element's own background/border color, forces all text to
    // ResolveHlGroup("Normal"), and recolors local <img> textures the same
    // luminance-to-theme-gradient way PdfSession::theme_colors already
    // does for a PDF page (see ThemedPdfChannel's own comment) -- a
    // reading-mode default, not a color-accurate filter. If false, the
    // page renders with its own CSS colors/images instead, same as a real
    // browser. Toggled by Ctrl-R (Editor::HandleHtmlInput).
    bool theme_colors = true;
    // The omnibar: the URL strip DrawPane draws across the top of the
    // pane. Idle, it shows `origin` (plus the page title); `o`, Ctrl-L or a
    // click puts it in edit mode, where HandleHtmlInput routes typing into
    // `omnibar_text` instead of scrolling the page -- Enter hands the text
    // to the Lua :MepBrowseGo command (which normalizes "localhost:8000"
    // into a URL and navigates this pane), Escape abandons the edit.
    bool omnibar_active = false;
    // False for a page that is not a browser (a mail message rendered
    // in the mail pane): no omnibar is drawn, the page takes the pane.
    bool chrome = true;
    std::string omnibar_text;
    size_t omnibar_cursor = 0;   // byte offset into omnibar_text
    bool omnibar_select_all = false;  // a fresh edit starts with the URL selected: typing replaces it
    std::vector<HtmlHistoryEntry> history;
    size_t history_index = 0;
    // The page's scripts, still running: pumped once a frame so timers,
    // animation frames, promises and async functions make progress, and
    // handed the pane's clicks and keystrokes as DOM events. Declared after
    // `doc` on purpose -- it points into the tree and must be destroyed
    // first (and reset before `doc` is re-parsed).
    std::shared_ptr<JsRuntime> js;
    // The form field that owns the keyboard (clicked into); null otherwise.
    DomNode *focused_field = nullptr;
    // The block the pointer was last over (Editor::HoverHtmlNode); only
    // compared, never dereferenced -- the page may have removed it since.
    const DomNode *hover_node = nullptr;
    // --- `/` find in page (Editor::HandleHtmlInput, mep.html_search) ---
    // Only DrawPane has the layout, so `/` sets lines_request and the next
    // draw fills `lines` from that frame's runs and opens the picker
    // (Editor::SetHtmlLines). find_matches are the picker's results for
    // what is typed in it so far (Editor::HtmlFind); accepting one makes
    // them search_matches, highlighted, with search_current the one n/p
    // is on. All of it is cleared when the page changes.
    bool lines_request = false;
    std::vector<HtmlTextLine> lines;
    std::string find_query;
    std::vector<HtmlMatch> find_matches;
    std::string search_query;
    std::vector<HtmlMatch> search_matches;
    int search_current = -1;
    // What `lines` were laid out at. While a search is up, a draw that
    // finds any of these changed rebuilds them so the highlights follow
    // the text (Editor::HtmlLinesStale).
    float lines_zoom = 1.0f;
    int lines_view_w = 0;
    float lines_total_h = 0.0f;
};

// One WYSIWYG office-document pane's state, keyed by buffer id the same
// way Image/PdfSession are (see their comments) -- an office buffer's
// Buffer::lines also stays a dummy single empty line, real content lives
// here as an OfficeDoc. Unlike ImageDoc/PdfDoc, OfficeDoc is held *by
// value* rather than behind a unique_ptr: it's a plain data struct (see
// office_doc.h) with no opaque C-library handle to hide, so there's
// nothing gained by the extra indirection.
struct OfficeSession {
    int buffer_id = 0;
    OfficeDoc doc;
    // The file's own original bytes, kept from open time so a later save
    // (Phase 4 -- SaveDocx/OdtToMemory) doesn't need to re-read the file
    // from disk and can copy every untouched ZIP entry straight through
    // (mirrors how PdfDoc::Impl keeps its source bytes alive).
    std::vector<unsigned char> original_bytes;

    // Cursor position: paragraph index + a byte offset into that
    // paragraph's flat text -- deliberately word-wrap-*oblivious*, see
    // Mode::OfficeNormal's own comment for why this mirrors the main
    // buffer's own no-soft-wrap motion model rather than being a new
    // pattern.
    int cursor_para = 0, cursor_col = 0;

    // Visual-mode selection anchor (Mode::OfficeVisual); the selection
    // itself is always [min(anchor,cursor), max(anchor,cursor)) by
    // paragraph+col comparison, not stored separately.
    bool has_selection = false;
    int sel_anchor_para = 0, sel_anchor_col = 0;

    bool modified = false;
    // Snapshot-based undo/redo, mirroring Buffer::undo_stack/redo_stack's
    // own full-vector-copy convention exactly (not diffs) -- pushed once
    // per insert-session/operator/format-toggle, never per keystroke.
    std::vector<std::vector<DocParagraph>> undo_stack, redo_stack;

    int viewport_w = 0, viewport_h = 0;
    // Scroll position: index of the topmost paragraph currently drawn,
    // plus which of ITS word-wrapped visual lines to start at (in case a
    // single paragraph is taller than the viewport). Adjusted a paragraph
    // at a time to keep cursor_para in view, mirroring Pane::scroll_row's
    // own per-line adjustment -- not pixel-perfect sub-paragraph
    // scrolling if one paragraph is dramatically taller than the
    // viewport, an accepted v1 simplification.
    int scroll_para = 0;
    int scroll_line_in_para = 0;
    // Last cursor_para DrawPane's scroll-follow scan (main.cpp) saw (-1 =
    // never run yet) -- same "was this a deliberate far jump or an
    // incidental one" role as Pane::scroll_follow_last_cursor_row plays
    // for the plain text editor, driving the same per-frame catch-up cap
    // so a paragraph's anchored image/table (OfficeParagraphExtraHeight)
    // slides into view over a few frames instead of jumping in one.
    int scroll_follow_last_cursor_para = -1;

    // Zoom mirrors PdfSession::zoom/rendered_scale's own settle-band
    // pattern (see its comment): `zoom` is a residual multiplier that
    // HandleOfficeNormalInput keeps within a settled band, folding larger
    // drifts into base_font_pt instead -- kept per-session rather than
    // tied to the global g_font_size the way ImageSession/PdfSession's
    // zoom is also independent of it.
    float zoom = 1.0f;
    float base_font_pt = 15.0f;

    // Theme colours (Ctrl-R in HandleOfficeNormalInput, as in the PDF,
    // image, HTML and slide viewers; on by default): the page drawn as the
    // editor's -- its paper the theme's OfficePage, its text the theme's
    // Normal. Off, the page is the document as it prints: white paper,
    // black text (the runs' own colours and highlights apply either way).
    // Drawing only (DrawPane's office branch, main.cpp); the file keeps
    // its own look. Read or set from Lua as mep.office_theme.
    bool theme_colors = true;

    // Table-cell navigation (Editor::EnterOfficeTable/ExitOfficeTable/
    // MoveOfficeTableCell): -1 means "not currently inside a table",
    // otherwise an index into doc.tables. Deliberately separate from
    // cursor_para/cursor_col rather than reusing them for a cell address --
    // a table doesn't get its own paragraph-flow position (it's anchored
    // to one via DocParagraph::table_ref instead), so overloading
    // cursor_para/col to sometimes mean "row/col within this table" would
    // make every other piece of paragraph-cursor logic (word-wrap,
    // rendering, undo) need to know which meaning currently applies.
    int in_table_edit = -1;
    int table_cursor_row = 0, table_cursor_col = 0;
    // While editing one cell's text (i/a inside a table, mirroring
    // Mode::OfficeInsert's own paragraph-text editing) -- true means
    // char-by-char edits go to the cell at table_cursor_row/col instead of
    // a paragraph.
    bool table_cell_editing = false;
    // Byte offset into the cell currently being edited -- a table cell is
    // plain text (no spans), so this is a plain int cursor, not a
    // paragraph-style col that also has to account for spans.
    int table_cell_col = 0;

    // Word-wrap of the cursor's own paragraph, cached from the last time
    // DrawPane (main.cpp) rendered it -- editor.cpp is raylib-free and
    // can't word-wrap itself (needs MeasureTextEx), so
    // Editor::MoveOfficeCursorVisualLine (j/k's "move to the visual line
    // above/below", not just the prev/next paragraph) reads this
    // last-frame answer instead, via Editor::SetOfficeCursorWrapLines --
    // same "main.cpp computes, a plain setter bridges it into state here"
    // split ResizeOfficeViewport/SetOfficeScroll already establish for the
    // same underlying reason. cursor_wrap_lines_para guards against
    // trusting stale data left over from a different paragraph (e.g. right
    // after a jump that skipped a Draw cycle); callers must check it
    // against cursor_para before trusting cursor_wrap_lines.
    int cursor_wrap_lines_para = -1;
    std::vector<std::pair<int, int>> cursor_wrap_lines;  // [start,end) byte range per visual line
};

// One spreadsheet pane's state, keyed by buffer id the same way
// Image/Pdf/OfficeSession are -- a sheet buffer's Buffer::lines also
// stays a dummy single empty line, real content lives here as a
// Workbook. Held *by value* like OfficeDoc, for the same reason (a plain
// data struct, no opaque C-library handle to hide).
// Where the caret starts when a cell is opened for editing.
enum class SheetEditStart { AtStart, AtEnd, Replace };

struct SheetSession {
    int buffer_id = 0;
    Workbook wb;
    // Kept from open time so a later save doesn't need to re-read the
    // file from disk and can copy every untouched ZIP entry straight
    // through -- mirrors OfficeSession::original_bytes exactly.
    std::vector<unsigned char> original_bytes;

    int active_sheet = 0;
    int cursor_row = 0, cursor_col = 0;

    // Visual-mode selection anchor (Mode::SheetVisual) -- selects a
    // rectangular cell *range*, unlike OfficeSession's text span; the
    // range itself is always [min(anchor,cursor), max(anchor,cursor)] by
    // row/col comparison on each axis independently, not stored
    // separately.
    bool has_selection = false;
    int sel_anchor_row = 0, sel_anchor_col = 0;

    bool modified = false;
    // Snapshot-based undo/redo, mirroring OfficeSession's own full-copy
    // convention -- pushed once per edit commit, never per keystroke.
    std::vector<Workbook> undo_stack, redo_stack;

    // The grid box the renderer actually draws into: the pane minus the
    // formula bar. ResizeSheetViewport is handed this, NOT the pane's whole
    // content height -- passing the latter is what used to make the editor
    // believe in rows the renderer never drew (see the geometry note where
    // kSheetRowHeight used to live).
    int viewport_w = 0, viewport_h = 0;

    // Top-left visible cell -- unlike Office's vertical-only scroll_para,
    // a grid scrolls in both dimensions.
    //
    // scroll_disp is a *display* row index into SheetView::order, not a
    // sheet row: with a filter or a sort active the two differ, and the
    // name is deliberately not scroll_row any more so no caller can
    // quietly treat one as the other. cursor_row/cursor_col above stay
    // sheet coordinates throughout -- the data is what a cursor points at.
    //
    // Cells are no longer the fixed-size slots this comment used to
    // describe (per-column widths, per-row heights, a pane zoom, hidden
    // rows), so scroll-follow is no longer integer division. It is still
    // done entirely here in raylib-free code, and still needs no
    // main.cpp-side follow-up call the way ResizeOfficeViewport/
    // SetOfficeScroll do -- it is just a running sum now
    // (sheet_view.h's SheetFollowCursor), walking only the visible window
    // rather than the sheet, and the renderer calls the same function
    // instead of reimplementing it.
    int scroll_disp = 0, scroll_col = 0;

    // How this sheet is *shown* -- widths, heights, freeze, sort, filters,
    // and the derived display order. One per sheet, kept parallel to
    // wb.sheets exactly the way Workbook::xlsx_sheet_paths is, so each
    // sheet in a workbook keeps its own view instead of sharing one.
    // Deliberately NOT part of the undo snapshot below: sorting is not an
    // edit (it changes no cell), and an undo level carrying a 100k-row
    // derived order vector would cost more than the Workbook it describes.
    // Undo/redo marks the order stale instead -- an older Workbook can have
    // a smaller used range, so the order it was built from is genuinely
    // invalid afterwards.
    std::vector<SheetView> views;

    // The pane's magnification, multiplying cell sizes and the cell font
    // together. On the session rather than in SheetView because it belongs
    // to the pane, not the sheet: flipping between a workbook's sheets must
    // not change how big everything looks.
    float zoom = 1.0f;

    // The grid rectangle DrawPane last drew into (screen pixels), refreshed
    // every frame -- the same convention as KanbanSession/GanttSession::
    // content_x/y/w/h, and for the same reason: the mouse handler
    // (UpdateSheetMouseInteraction) runs after the draw pass and must not
    // recompute pane geometry for itself, since a second copy of that
    // arithmetic is exactly what drifted apart before.
    float grid_x = 0, grid_y = 0, grid_w = 0, grid_h = 0;

    // Live column/row edge drag. -1 when nothing is being dragged. The
    // start size is remembered so the drag tracks the pointer's total
    // offset rather than accumulating per-frame deltas, which would drift
    // whenever a frame is dropped.
    int resizing_col = -1, resizing_row = -1;
    float resize_start_mouse = 0;
    int resize_start_size = 0;
    // A body drag extends a Mode::SheetVisual range; the anchor is already
    // in sel_anchor_row/col.
    bool drag_selecting = false;

    // The open column-header dropdown's column, -1 when none. Single-open,
    // click-away-closes -- the same convention as main.cpp's
    // g_office_dropdown_open, but per session because the anchor column
    // belongs to this grid.
    int header_menu_col = -1;
    int header_menu_scroll = 0;
    // The checklist the menu shows: this column's distinct values, fetched
    // once when the menu opens (scanning them costs one EvaluateCell per
    // visible row, which is not a per-frame price), plus whether each is
    // ticked.
    std::vector<SheetValueCount> menu_values;
    std::vector<char> menu_checked;
    bool menu_values_truncated = false;

    // `/` find-in-grid: the last query, so n/N have something to repeat.
    std::string find_query;

    // A pending autofit, parked here for main.cpp's DrawPane to carry out
    // on its next frame: fitting a column to its content means measuring
    // text, which needs a font and a GL context that editor.cpp has
    // neither of. -1 means every column; >= 0 means that one.
    bool autofit_pending = false;
    int autofit_request = -1;
    // Same handshake for fitting row heights to their wrapped text, which
    // depends on the font's character width: -1 every row, >= 0 that one.
    // rowfit_reset says to put the heights back to the default instead.
    bool rowfit_pending = false;
    int rowfit_request = -1;

    // The in-cell editor as main.cpp last drew it, read back by the mouse
    // handler so a click inside the cell puts the caret under the pointer:
    // its box, the x where its text starts, the first character shown
    // (it scrolls once the text is wider than the pane), and the advance.
    float edit_box_x = 0, edit_box_y = 0, edit_box_w = 0, edit_box_h = 0;
    float edit_text_x = 0, edit_char_w = 0;
    int edit_first_char = 0;
    // The largest sheet row the grid drew last frame (0-based), so the
    // row-number gutter can be sized for it -- rows past the data are
    // numbered too, and scrolling there can add a digit.
    int last_row_drawn = 0;
    // `y` was pressed and waits for its second key: `yy` yanks the row,
    // `yl` the cell.
    bool pending_y = false;

    // Insert-mode live edit state (Mode::SheetInsert): editing the
    // current cell's text as a plain string, seeded from its `raw` on
    // entry, committed into the cell (SetCellRaw) on Enter/Escape --
    // mirrors the main Buffer's own insert-in-place editing, not
    // Office's per-paragraph span model (a cell has no rich-text
    // formatting to preserve across the edit).
    bool editing = false;
    std::string edit_buffer;
    int edit_cursor = 0;
};

// One presentation pane's state -- a .pptx/.odp open in the WYSIWYG slide
// editor -- keyed by buffer id like SheetSession, whose Buffer::lines is
// likewise a dummy: the deck lives here as a pres::Presentation (resolved
// and flat -- see pres_doc.h), and :w writes it back in the format its
// path names.
struct PresSession {
    int buffer_id = 0;
    pres::Presentation doc;
    int slide = 0;      // the slide on the canvas
    int selected = -1;  // the selected shape (an index into that slide's shapes), -1 for none
    // PresInsert's caret in the selected shape's text: a paragraph, and a
    // byte offset into its plain text (Paragraph::PlainText).
    int caret_para = 0, caret_off = 0;
    bool modified = false;
    // Full snapshots, one per committed edit (a drag, a typing session, a
    // command) -- pictures are shared_ptr'd, so a snapshot is cheap.
    std::vector<pres::Presentation> undo_stack, redo_stack;
    bool presenting = false;  // the slide fills the pane, no chrome (F5)
    // Theme colours (Ctrl-R, as in the PDF, image and HTML viewers; on by
    // default): the slides drawn in the editor's colours -- each colour's
    // lightness mapped onto the gradient from the theme's text colour to
    // its background -- rather than as printed. Drawing only; the file
    // keeps its own colours.
    bool theme_colors = true;
    // The command line was opened for maths from PresInsert (Ctrl-M, the
    // toolbar's maths button): :PresMath goes in at the caret, and typing
    // resumes after it.
    bool math_from_typing = false;
    bool has_clipboard = false;
    pres::Shape clipboard;
    // Which colour row the toolbar has open: 0 none, 1 fill, 2 text, 3 outline.
    int palette = 0;
    // Published by DrawPresPane each frame for the mouse: where the slide's
    // top-left corner is on screen and how many pixels an EMU is.
    float canvas_x = 0, canvas_y = 0, scale = 0;
    // A mouse drag on the canvas: moving the selection, or resizing it by
    // one of its eight handles (0..7 clockwise from the top-left corner).
    enum class Drag { None, Move, Resize };
    Drag drag = Drag::None;
    int drag_handle = -1;
    float drag_start_x = 0, drag_start_y = 0;
    pres::Shape drag_orig;
    bool drag_moved = false;
};

// One open Jupyter notebook's side model, keyed by buffer id (Editor::
// notebooks_). Unlike SheetSession this is NOT the document's storage:
// the buffer's own lines are the cell sources in percent format (see
// notebook_doc.h's top comment), so ordinary text editing/undo/search
// all apply. This holds what the text can't -- outputs, execution
// counts, ids, metadata (NotebookDoc) -- plus the kernel process and its
// run queue. `spans`/`trailing_slots` are a per-frame cache rebuilt from
// the text by Editor::NotebookRefresh (called from DrawPane before the
// scroll-follow pass) so DrawPane's row loop, its cursor lookup and
// Editor::UpdateScrollForPane all read one agreed "output block height
// after row R" answer (NotebookTrailingSlots) -- the same three-site
// invariant org inline images are under (OrgImageLayoutFor), just
// table-driven.
struct NotebookSession {
    int buffer_id = -1;
    // Ipynb: the buffer is percent-format text standing in for the JSON
    // file. Rmd: the buffer IS the file (saved verbatim); cells are its
    // knitr chunks, and outputs persist only to a cache outside it.
    NotebookFormat format = NotebookFormat::Ipynb;
    NotebookDoc doc;
    std::vector<NotebookCellSpan> spans;
    // Buffer row -> visual slots the code cell ending on that row claims
    // below itself for its output block (absent = 0).
    std::unordered_map<int, int> trailing_slots;
    int next_uid = 1;

    // One persistent kernel process per kernel *name* this notebook has
    // run a cell on (NotebookKernelSpec::Mode::Python/Protocol; a
    // Script-mode kernel has no resident process and no entry here),
    // started lazily by the first cell that picks it. `status` is the
    // human-readable state drawn in cell headers: "not started",
    // "starting", "idle", "busy", "dead". `generation` (drawn from the
    // session-wide spawn_generation counter) is captured by each spawn's
    // callbacks so a stale exit notification from a killed (restarted)
    // kernel can't clobber its replacement's state.
    struct KernelProc {
        int job = 0;   // JobManager id; 0 = none
        int generation = 0;
        bool ready = false;
        std::string status = "not started";
        std::string version;      // the interpreter's own version, from its "ready" message
        std::string last_error;   // last kernel-level stderr line / spawn failure, for the status line
        std::string spawn_path;   // $PATH it was started under: a later project environment can't reach it
    };
    std::map<std::string, KernelProc> kernels;
    int spawn_generation = 0;
    // Runs are strictly sequential across every kernel of the notebook
    // (one in-flight cell at a time, in run order, like Jupyter) -- so a
    // "run all" over mixed cells still executes top to bottom.
    std::deque<int> run_queue;  // cell uids waiting to run
    int running_uid = 0;        // cell whose reply is in flight, 0 = idle
    std::string running_kernel; // its kernel's name
    int running_request_id = 0;
    int running_job = 0;        // Script-mode: the per-cell process; 0 for a protocol kernel's request
    int next_request_id = 1;
    // In[N] is one shared sequence per notebook regardless of which
    // kernel ran the cell (what Jupyter shows too), so the editor counts
    // rather than trusting any one kernel's own counter.
    int next_execution_count = 1;
};

// Fixed Kanban card/column geometry (screen pixels, unscaled) -- shared
// between main.cpp's DrawKanban/UpdateKanbanMouseInteraction, same "must
// agree exactly" reasoning as kPdfPageGapPx above. (These really are
// fixed, unlike the sheet grid's -- a card is not user-resizable.)
inline constexpr int kKanbanColumnWidth = 260;
inline constexpr int kKanbanCardHeight = 64;
inline constexpr int kKanbanCardGap = 10;

// Gantt label-column width's *default* (screen pixels, unscaled) -- the
// user can drag it wider/narrower per-buffer afterward (GanttSession::
// label_col_w below). Row height isn't listed here at all: main.cpp's
// GanttRowHeight() derives it from the live font size instead of a fixed
// constant, so a row never clips its label regardless of zoom. Pixels-per-
// day is also not fixed (it's GanttSession::pixels_per_day, the user's
// zoom level).
inline constexpr int kGanttLabelColW = 220;

// Which overlay (if any) a .org buffer is currently being shown/edited
// through -- see org_doc.h's top comment for why this is a thin render/
// interaction overlay rather than an alternate storage model the way
// Sheet/Office/Pdf are. Absent from Editor::org_view_mode_ (the default
// map lookup) means Text -- the buffer's ordinary text-editing view.
enum class OrgViewMode { Text, Kanban, Gantt };

// One Kanban-board pane's state, keyed by buffer id (Editor::
// kanban_views_) the same way SheetSession is. `outline` is a disposable
// cache: every mutation method (Editor::KanbanSetCardColumn and friends)
// re-parses it from Buf().lines right after splicing the edited line(s)
// in, rather than patching it incrementally -- see org_doc.h's top
// comment for why.
struct KanbanSession {
    int buffer_id = 0;
    OrgOutline outline;
    int focused_column = 0;
    int focused_row = 0;

    // Mode::KanbanInsert live rename state -- mirrors SheetSession::
    // editing/edit_buffer/edit_cursor exactly (a card title is plain text,
    // nothing rich to preserve across the edit).
    bool editing = false;
    std::string edit_buffer;
    int edit_cursor = 0;
    int editing_headline_index = -1;

    // Press/move-threshold/release drag state, main.cpp's
    // UpdateKanbanMouseInteraction's own PaneDragState-style convention
    // (main.cpp:424-451's kind/threshold/start-pos shape), scoped per-
    // buffer here instead of one shared global since more than one pane
    // could show a Kanban view at once.
    bool dragging = false;
    int drag_headline_index = -1;
    float drag_start_x = 0, drag_start_y = 0;
    bool drag_threshold_passed = false;
    // True when this drag started from the "+ New Card" chip rather than an
    // existing card -- drag_headline_index is meaningless (-1) in that
    // case; DrawKanban draws a "New card" ghost instead of indexing
    // outline.headlines, and release creates the card via KanbanNewCard
    // (into drop_column) instead of moving one.
    bool drag_is_new_card = false;
    // A header drag is deliberately separate from a card/new-card drag:
    // its target is a gap between columns rather than a card row.
    bool drag_is_column = false;
    int drag_column_index = -1;
    int column_drop_slot = -1;
    // Live drop-target preview while dragging past the threshold -- only
    // committed (KanbanSetCardColumn/KanbanMoveCardBefore/KanbanNewCard) on
    // release.
    int drop_column = -1;
    int drop_row = -1;

    // The content area DrawKanban (main.cpp) most recently rendered this
    // board into -- refreshed every frame it's drawn, read back by
    // UpdateKanbanMouseInteraction (called afterward, once per frame, same
    // as main.cpp's own UpdatePaneMouseInteraction) so hit-testing a click/
    // drag never needs its own separate geometry computation.
    float content_x = 0, content_y = 0, content_w = 0, content_h = 0;
    // The "+ New Card" chip's own screen rect (same raylib-free float-quad
    // convention as content_x/y/w/h just above, not a Rectangle), same
    // refresh/read-back split -- UpdateKanbanMouseInteraction hit-tests a
    // press against it directly (a drag needs continuous IsMouseButtonDown
    // polling, not a RegisterClickRegion fire-once callback).
    float new_card_chip_x = 0, new_card_chip_y = 0, new_card_chip_w = 0, new_card_chip_h = 0;
};

// One Gantt-chart pane's state, keyed by buffer id (Editor::gantt_views_).
// Same disposable-outline-cache convention as KanbanSession.
struct GanttSession {
    int buffer_id = 0;
    OrgOutline outline;

    // Zoom (pixels drawn per calendar day) and pan (the day-ordinal --
    // OrgDayNumber's return value -- shown at the timeline's left edge).
    // ruler_scale only changes the calendar grid/labels; task placement
    // remains day-accurate at every scale.
    enum class RulerScale { Days, Months, Years };
    float pixels_per_day = 24.0f;
    long long anchor_day = 0;
    RulerScale ruler_scale = RulerScale::Days;
    int focused_row = 0;
    // Summary tasks can be folded without mutating the Org hierarchy.
    std::unordered_set<int> collapsed_headlines;
    bool pending_fold_command = false;  // leading `z` for Vim-style Gantt folds

    // Label column width, user-resizable by dragging the divider at
    // content_x + label_col_w (main.cpp's UpdateGanttMouseInteraction) --
    // starts at the old fixed kGanttLabelColW but is per-buffer mutable
    // from there on, unlike kGanttLabelColW itself.
    float label_col_w = static_cast<float>(kGanttLabelColW);
    bool resizing_label_col = false;

    enum class DragMode { Move, ResizeStart, ResizeEnd };
    bool dragging = false;
    int drag_headline_index = -1;
    DragMode drag_mode = DragMode::Move;
    float drag_start_x = 0;
    // Original (pre-drag) timestamps to diff the live mouse position
    // against every frame, and to fall back to if the drag is released
    // before crossing the drag threshold. drag_orig_deadline may be
    // !present (dragging a milestone's virtual right edge to create a
    // brand-new deadline) -- callers computing an "orig day" from it must
    // fall back to drag_orig_scheduled in that case (see DrawGantt's own
    // live-preview fallback).
    OrgTimestamp drag_orig_scheduled, drag_orig_deadline;

    // Mode::GanttInsert live rename state -- mirrors KanbanSession::
    // editing/edit_buffer/edit_cursor/editing_headline_index exactly (a
    // headline title is plain text here too).
    bool editing = false;
    std::string edit_buffer;
    int edit_cursor = 0;
    int editing_headline_index = -1;

    // Same purpose as KanbanSession::content_x/y/w/h above -- refreshed by
    // DrawGantt every frame, read back by UpdateGanttMouseInteraction.
    float content_x = 0, content_y = 0, content_w = 0, content_h = 0;
};

// Myers diff (NVIM_PARITY_PLAN.md Part IV Phase 17): the equivalent of
// Neovim's built-in vim.diff(), needed so git-gutter hunks don't have to
// shell `git diff` per keystroke. The actual implementation moved to the
// small, dependency-free text_diff.h (CRDT_PERFORMANCE_PLAN.md Phase 3
// extracted it so collab_session.cpp could reuse it without pulling in
// all of editor.cpp) -- these aliases
// keep every existing call site (Editor::GitGutterRefresh/GitStageHunk,
// mep.diff_lines in lua_env.cpp) unchanged.
#include "text_diff.h"
using DiffHunk = mep::diff::DiffHunk;
using mep::diff::MyersDiffHunks;

// mep_lsp_filetype/mep_lsp_abspath's own port (LUA_TO_CPP_PLAN.md Phase
// 5 side quest): pure string utilities -- a bare file extension, and a
// path resolved against the process cwd -- with *no* dependency on
// g_lsp_clients/JSON-RPC framing (the actual stateful LSP machinery,
// still Lua, its own future phase per this plan's coupling note). They
// merely happen to be defined inside kBuiltinLsp's source for proximity;
// dozens of call sites across the org cluster and elsewhere use them for
// plain filetype/path logic, so -- mirroring Org-0's own reasoning --
// they're ported and registered as bare globals (same exact names) here,
// unblocking those call sites without touching real LSP state at all.
/**
 * @brief Returns a file's extension-derived filetype tag, mirroring mep_lsp_filetype.
 * @param fname The filename to inspect.
 * @return The filetype string (typically the lowercased extension).
 */
std::string LspFiletype(const std::string &fname);
// Markdown by filetype ("md" or "markdown"), the two LspFiletype gives it.
bool IsMarkdownFiletype(const std::string &ft);
// A Markdown ATX heading's level (1-6), 0 for any other line; and the
// columns its `#`s and the blanks after them take, which a rendered heading
// hides (editor_mepml.cpp, beside their org and mepml counterparts).
int MdHeadingLevel(const std::string &line);
int MdHeadingMarkupLen(const std::string &line);
// A Markdown fenced code block's opener (`*fence` the backtick or tilde
// run, `*info` the info string after it), its closer, and the language an
// info string names (editor.cpp, beside Editor::MdConceal).
bool MdFenceOpenLine(const std::string &line, std::string *fence, std::string *info);
bool MdFenceCloseLine(const std::string &line, const std::string &fence);
std::string MdFenceLang(const std::string &info);
// A sheet's colour as a highlight group's name: the theme group it names,
// or the literal colour as "#rrggbb" (Editor::ResolveHighlight reads both).
std::string DocStyleHl(const mepml::style::Color &c);
/**
 * @brief Resolves a filename to an absolute path against the process's current working directory.
 * @param fname The filename or relative path to resolve.
 * @return The resolved absolute path.
 */
std::string LspAbspath(const std::string &fname);

// kBuiltinOrgRoam's own `title:lower():gsub('[^%w]+', '-'):gsub('^%-+',
// ''):gsub('%-+$', '')` port (mep.org_roam_new_note's filename slug):
// lowercase, every run of non-alphanumeric characters collapsed to a
// single '-', leading/trailing '-' stripped. No Editor state needed.
/**
 * @brief Slugifies an org-roam note title into a filename-safe form.
 * @param title The note title to slugify.
 * @return The lowercased title with non-alphanumeric runs collapsed to '-' and leading/trailing '-' stripped.
 */
std::string OrgRoamSlugify(const std::string &title);

// kBuiltinOrgExport's own ports (LUA_TO_CPP_PLAN.md Phase 5): the
// format-agnostic text utilities the export walk uses, none of which
// touch the Lua-configurable mep.org_export_marks table (which embeds a
// real Lua closure for `link` -- a user-customization point left
// alone, so mep_org_inline_convert itself, and the giant
// mep.org_export walk built on it, stay Lua). No Editor state needed.
//
// mep_org_export_heading's own port. `format` is "html"/"markdown"/
// anything else treated as ascii, matching the original's own
// if/elseif/else.
/**
 * @brief Renders an org headline as an exported heading in the given output format.
 * @param format The export format: "html", "markdown", or anything else treated as plain ascii.
 * @param level The headline's nesting level (number of leading '*'s).
 * @param title The headline's title text.
 * @return The formatted heading string.
 */
std::string OrgExportHeading(const std::string &format, int level, const std::string &title);
// mep_org_html_escape's own port (&/</> only, matching the original).
/**
 * @brief Escapes &, <, and > for safe inclusion in HTML output.
 * @param s The raw text to escape.
 * @return The HTML-escaped text.
 */
std::string OrgHtmlEscape(const std::string &s);
// mep_org_subtree_end_lines's own port: mep_org_subtree_end's own
// logic, operating on an arbitrary lines array (1-indexed `row`, same
// convention as the buffer-based original) instead of the live buffer
// -- the export walk resolves #+INCLUDE:/babel-result-splicing into a
// scratch array first, so subtree-skipping (:noexport:) needs a
// version that doesn't call mep.get_line/mep.line_count.
/**
 * @brief Finds the last row of the org subtree starting at `row`, operating on an arbitrary lines array.
 * @param lines The lines array to scan.
 * @param row The 1-indexed row of the subtree's headline.
 * @param todo_keywords The configured org TODO keywords, used to parse headlines correctly.
 * @return The 1-indexed row where the subtree ends.
 */
int OrgSubtreeEndLines(const std::vector<std::string> &lines, int row, const std::vector<std::string> &todo_keywords);
// mep_org_collect_macros's own port: every `#+MACRO: name body` line's
// name -> body-with-$N-placeholders.
/**
 * @brief Collects every `#+MACRO: name body` declaration in a buffer.
 * @param lines The buffer lines to scan.
 * @return A map from macro name to its body text (with $N placeholders).
 */
std::map<std::string, std::string> OrgCollectMacros(const std::vector<std::string> &lines);
// mep_org_expand_macro_line's own port: expands `{{{name(a,b)}}}` and
// `{{{name}}}` macro references against `macros` (from
// OrgCollectMacros), substituting each `$N` placeholder with the Nth
// comma-separated argument (1-indexed, "" if out of range). An
// undefined macro name is left as literal text.
/**
 * @brief Expands `{{{name(a,b)}}}`/`{{{name}}}` macro references in a line of text.
 * @param line The line of text containing macro references to expand.
 * @param macros The macro name-to-body map, as produced by OrgCollectMacros.
 * @return The line with every recognized macro reference substituted.
 */
std::string OrgExpandMacroLine(const std::string &line, const std::map<std::string, std::string> &macros);

// kBuiltinOrgBabel's own ports (LUA_TO_CPP_PLAN.md Phase 5): the block-
// detection parser and its direct dependencies -- pure buffer-scan/
// string-parsing, no async. This is a large (1174-line), heavily
// job/process/session-orchestration-and-closure-table-coupled block
// (a ~27-language descriptor table of Lua closures for var/print
// statement rendering and program-wrapping, real subprocess spawning
// for compile+run, REPL session management, results-block caching);
// per this plan's own note it needs its own multi-session budget.
// This first pass covers only what's cleanly portable without that
// machinery.
//
// mep_org_babel_should_wrap_main's own port. The `local`
// MEP_ORG_BABEL_WRAP_DEFAULT table (php='yes', every other wrap_main
// language defaults 'no') isn't Lua-configurable to begin with (it's
// chunk-private, no mep.* exposure), so hardcoding it here changes
// nothing observable.
/**
 * @brief Decides whether a babel source block's code should be wrapped in a `main` function before running.
 * @param lang_key The babel language key (e.g. "php").
 * @param args_str The block's raw header-args string.
 * @return True if the language/args combination calls for a main-wrapper.
 */
bool OrgBabelShouldWrapMain(const std::string &lang_key, const std::string &args_str);
// mep_org_babel_format_literal's own port: a bare integer/decimal
// passes through unquoted; anything else becomes a backslash/quote/
// newline/CR/tab-escaped double-quoted string literal.
/**
 * @brief Formats a raw babel `:var` value as a source-code literal.
 * @param raw The raw variable value text.
 * @return The value unquoted if it's a bare integer/decimal, otherwise an escaped double-quoted string literal.
 */
std::string OrgBabelFormatLiteral(const std::string &raw);
// mep_org_parse_vars's own port: `:var name=value` pairs (value is
// either a `"..."` string with `\"`/`\\` escapes, or a bare non-space
// token).
/**
 * @brief Parses a babel block's `:var name=value` header-arg pairs.
 * @param args_str The block's raw header-args string.
 * @return A map from variable name to its (possibly quoted) value text.
 */
std::map<std::string, std::string> OrgParseVars(const std::string &args_str);
// mep_org_parse_results's own port: the `:results` header-arg's
// space-separated mode keywords, as a set.
/**
 * @brief Parses a babel block's `:results` header-arg into its space-separated mode keywords.
 * @param args_str The block's raw header-args string.
 * @return The set of `:results` mode keywords present.
 */
std::set<std::string> OrgParseResults(const std::string &args_str);
// mep_org_src_block_at's own port: the #+begin_src/#+end_src block
// containing (or starting at) `row`, or not-found. Bare Lua global
// (`mep_org_src_block_at`, lua_env.cpp) -- kBuiltinOrgPolyglot (a
// separate DoString chunk) shares this exact name already.
struct OrgSrcBlock {
    bool found = false;
    int start_row = 0;
    int end_row = 0;
    bool has_lang = false;
    std::string lang;  // lowercased
    std::map<std::string, std::string> vars;
    bool has_tangle = false;
    std::string tangle;
    bool has_cache = false;
    std::string cache;
    bool has_file = false;
    std::string file;
    std::set<std::string> results_modes;
    // Every header argument that applies to this block, with the layers
    // org reads them from already merged in precedence order: a file-wide
    // `#+PROPERTY: header-args`, then `header-args:<lang>`, then the
    // affiliated `#+HEADER:` lines above the block, then the
    // `#+begin_src` line's own. Before this merge existed, execution saw
    // the `#+begin_src` line alone -- so an argument the block settings
    // popup had written onto a `#+HEADER:` line did nothing at all.
    std::string args_str;
    // Just the `#+begin_src` line's own arguments, for the few places
    // that must not see the inherited ones.
    std::string own_args_str;
    // The `#+begin_src` line verbatim: where the display switches
    // (`-n`/`+n`/`-r`/`-k`) live, which is not the argument region.
    std::string begin_line;
    // The block's `#+NAME:`, "" when it has none -- what `:post` and
    // `<<noweb>>` references address it by.
    std::string name;
    std::string body;
};

// --- Org block cards (org-modern style block rendering) ---------------
//
// One `:key value` header argument of an org block, with the row it was
// actually written on -- the same key can come from the `#+begin_src`
// line itself or from an affiliated `#+HEADER:` line above it, and the
// title bar draws them all together regardless of which.
struct OrgBlockOption {
    std::string key;    // without the leading colon ("tangle", "exports", "var")
    std::string value;  // "" for a bare flag key; quotes stripped
    int row = 0;
};

// One `#+begin_X ... #+end_X` block as the renderer draws it: a rounded
// card whose header (the affiliated keyword lines plus the `#+begin_X`
// line) is concealed behind a title bar built from these parsed pieces,
// and revealed again as raw text the moment the cursor enters it. See
// DrawPane (main.cpp) for the drawing half, Editor::OrgBlockCards for
// the scan.
struct OrgBlockCard {
    OrgCardLook look;
    // First affiliated-keyword row (`#+NAME:`/`#+CAPTION:`/`#+HEADER:`/
    // `#+ATTR_*`) attached to this block, or begin_row when it has none.
    int meta_row = 0;
    int begin_row = 0;
    // The `#+end_X` row, or -1 for a block still being typed (no closer
    // yet) -- the card then runs to the end of the buffer's last line and
    // is drawn without a bottom edge, rather than not at all.
    int end_row = -1;
    // Lowercased block word: "src", "example", "quote", "export", ...
    // Only "src" is a code chunk (drawn in the theme's accent); the rest
    // get the same card in a muted outline.
    std::string kind;
    bool is_src = false;
    std::string lang;   // src blocks only, as written ("python", "C++")
    std::string title;  // #+NAME:/#+CAPTION:/:title value, "" when absent
    // The kind chip's text when it isn't `lang`/`kind` ("Slide 3").
    std::string chip;
    std::vector<OrgBlockOption> options;
    // Display columns of the block's widest line, counted over every row
    // the card encloses (`#+NAME:`/`#+HEADER:` stack, `#+begin_`, body,
    // `#+end_`) -- not just the body, so a long header arg list can't
    // spill past the card's own right edge on the frame the cursor moves
    // onto it and reveals the raw line. DrawPane (main.cpp) sizes the card
    // to max(this, Editor::TextWidth()), clamped to the pane -- see its
    // own comment there. Codepoints, not bytes, since that's the unit
    // DrawLineFast advances its column grid by.
    int content_cols = 0;
    // No title bar and no floor: every row from begin_row to end_row is
    // content, drawn over a plain wash (a mepml document header -- its
    // `//?` lines are rendered in place, see Editor::MepmlScan).
    bool bare = false;
    // No card at all -- no title bar, wash or outline: its content is
    // drawn as it is, its header and floor rows left empty (a block's
    // output on a presented mepml slide, mepml::PresentationPage::outputs).
    bool plain = false;
    // A mepml box that ends with a mark (a proof's tombstone, or whatever
    // a style sheet gives its `::end`): the row of its `)` stays, for it.
    bool end_mark = false;
    // A mepml block whose program is running in a terminal inside its
    // results (Editor::MepmlTerminalStart): the bar shows a stop button.
    int term_run = -1;
    // A mepml card's own fold (Editor::RecomputeMepmlFolds): the row it
    // starts on, or -1 when the card has none. Closed, the card collapses
    // to its title bar on that row instead of dropping to plain text, and
    // the bar carries a minimize/restore button toggling it.
    int fold_row = -1;
};

// The play-button view of a card (OrgBlockPlayFor, org_doc.h). The two
// types sit on opposite sides of the org render split -- OrgBlockCard is
// the buffer scan's own output, OrgBlockPlayInput is what the pure,
// GL-free decision takes -- so the translation between them lives here
// rather than being spelled out again at its one call site in DrawPane.
/**
 * @brief Projects a scanned block card onto the header facts its play button is decided from.
 * @param card The block as Editor::OrgBlockCards parsed it.
 * @return The play button's input: kind, closedness, language and `:eval` value.
 */
inline OrgBlockPlayInput OrgBlockPlayInputOf(const OrgBlockCard &card) {
    OrgBlockPlayInput in;
    in.is_src = card.is_src;
    in.closed = card.end_row >= 0;
    in.lang = card.lang;
    // Last `:eval` wins, matching the precedence the options themselves
    // were merged under (a `#+begin_src` line's own args override the
    // `#+HEADER:` stack above it -- see Editor::OrgBlockCards).
    for (const OrgBlockOption &opt : card.options) {
        if (opt.key == "eval") in.eval_arg = opt.value;
    }
    return in;
}

// One row of the block settings popup (Mode::OrgBlockSettings): an
// option's spec (org_doc.h -- what it is and what input it takes) paired
// with what this block currently has for it, and the buffer row that
// value lives on. `row` is the `#+HEADER:` line an argument was written
// on when it came from one, so editing it writes it back where the user
// put it instead of shadowing it from the `#+begin_` line.
struct OrgBlockSettingRow {
    OrgHeaderArgSpec spec;
    // The value as written on the block, "" when the block doesn't set
    // this option at all. For a kSwitch row: "yes" or "".
    std::string value;
    // Where `value` was written, or -1 when the option is unset -- a new
    // value then goes on the block's own `#+begin_` line.
    int row = -1;
};

// The same popup, driving two different things. The widget below -- typed
// rows with inline dropdowns, number steppers, text fields, section
// headings and a per-row hint line -- was built for org block header args,
// and is exactly what a preferences panel wants, so mep's Settings panel
// reuses it rather than growing a second one. These neutral aliases are
// what the Settings side spells the shared types as; the org names stay
// because for org blocks they are the right names.
using SettingRowKind = OrgHeaderArgKind;
using SettingRowSpec = OrgHeaderArgSpec;
using SettingRow = OrgBlockSettingRow;

// Which of the two the popup is currently editing. Everything except
// "where a committed value goes" is identical between them, which is why
// one mode, one renderer and one input handler serve both.
enum class SettingsPanelSource {
    // Header arguments of an org block: a committed value is written into
    // the buffer, and the rows are re-read from the block afterwards.
    OrgBlock,
    MepmlBlock,
    // mep's own preferences: a committed value goes to a Lua callback,
    // which applies it and persists it. The rows are owned by whoever
    // opened the panel and are never re-derived from a buffer.
    MepSettings,
};

// mep_diag_wrap's own port (LUA_TO_CPP_PLAN.md Phase LSP): greedy word-
// wrap of `text` to `width` columns (mep.float_preview itself doesn't
// wrap). No Editor state needed. Always returns at least one line
// (an empty string for empty input, matching the original).
/**
 * @brief Greedily word-wraps text to a fixed column width.
 * @param text The text to wrap.
 * @param width The maximum column width per line.
 * @return The wrapped lines; always at least one, even for empty input.
 */
std::vector<std::string> LspDiagWrap(const std::string &text, int width);

// Org-mode "Phase Org-0" primitives (LUA_TO_CPP_PLAN.md): the headline
// parser + two buffer-scan helpers built on it are called from ~80 sites
// across the whole org-mode cluster (kBuiltinOrg and its 10 dependent
// blocks) as *bare Lua globals* -- not `mep.*` table members --
// `mep_org_parse_headline`/`mep_org_current_headline_row`/
// `mep_org_subtree_end`, defined with a bare `function` (no `local`) in
// kBuiltinOrg specifically so every other block's own separately-compiled
// DoString chunk can see them too (Lua globals, unlike locals, persist
// across chunks). Declared here so lua_env.cpp can register C
// replacements under those exact same bare-global names (lua_register,
// same idiom this file already uses for `print` -- see LuaEnv::LuaEnv) --
// every one of those ~80 call sites keeps working completely unchanged.
struct OrgHeadlineParse {
    bool is_headline = false;
    int level = 0;
    std::string todo;  // empty if has_todo is false
    bool has_todo = false;
    std::string priority;  // single letter, empty if has_priority is false
    bool has_priority = false;
    std::string title;
    std::string tags;  // colon-joined, e.g. "work:urgent"; empty if has_tags is false
    bool has_tags = false;
};

// mep_org_parse_headline's own port. `todo_keywords` is
// mep.org_todo_keywords' current value (Lua-configurable, so read fresh
// by the caller each call rather than cached here).
/**
 * @brief Parses a single line as an org headline, extracting its level, TODO state, priority, title, and tags.
 * @param line The line of text to parse.
 * @param todo_keywords The currently configured org TODO keywords to recognize.
 * @return The parsed headline fields; is_headline is false if `line` isn't a headline.
 */
OrgHeadlineParse ParseOrgHeadline(const std::string &line, const std::vector<std::string> &todo_keywords);

// A modal (vim-like) text editor: Normal/Insert/Visual/Command modes, a
// handful of motions and operators, undo/redo, buffers/panes/tabs, and a
// ":" command line that can dispatch into Lua. Does not attempt full Vim
// parity -- no registers, marks, text objects, macros, or regex search.
// Pane navigation is directional (NavigatePaneDirection), not just
// cycle-order, and reachable both via Ctrl-W h/j/k/l and mod1+h/j/k/l.
class Editor {
    // The :Mail pane's implementation (editor_mail.cpp) reaches into the
    // buffer/pane/prompt machinery the same way the in-class media panes do.
    friend struct MailUi;

public:
    /**
     * @brief Constructs a new Editor with its default initial state (a single empty scratch buffer/pane/tab).
     */
    Editor();
    // Declared (not defaulted here) purely so the compiler-generated body
    // -- which needs to destroy TerminalSession's std::unique_ptr<VTerm>
    // member, requiring VTerm's complete type -- is emitted in editor.cpp
    // (which includes vterm.h) rather than wherever an Editor happens to
    // be destroyed (main.cpp, which has no reason to know about VTerm at
    // all): the classic "incomplete type in unique_ptr" fix.
    /**
     * @brief Destroys the Editor. Defined out-of-line so members like TerminalSession's unique_ptr<VTerm> can be destroyed with complete types visible.
     */
    ~Editor();

    /**
     * @brief Stops every media pane this editor owns -- each music pane's
     * ALSA playback thread and each YouTube session's player threads and
     * jobs plus its audio stream. Idempotent.
     *
     * main() calls this on the way out instead of leaving it to ~Editor:
     * g_editor is a global, so its destructor runs during static
     * destruction, by which point JobManager's own function-local-static
     * singleton (which YoutubeTeardown has to reach to kill its resolve
     * job) may already be gone. Quitting with a video playing also has no
     * business keeping the sound going while mep saves its state and reaps
     * its children.
     */
    void ShutdownMedia();
    // Exactly one Editor exists for the process's whole lifetime (main.cpp's
    // g_editor global) and it owns a huge amount of non-trivially-copyable
    // state (buffers, panes, terminal sessions, the CollabSession
    // unique_ptr, ...) -- copying or moving it is never meaningful, so both
    // are disabled explicitly rather than left to compiler-generated
    // (and almost certainly wrong) defaults.
    Editor(const Editor &) = delete;
    Editor &operator=(const Editor &) = delete;
    Editor(Editor &&) = delete;
    Editor &operator=(Editor &&) = delete;

    /**
     * @brief Sets the Lua environment used for editor-Lua interop.
     * @param lua Pointer to the LuaEnv instance to use.
     */
    void SetLuaEnv(LuaEnv *lua) { lua_ = lua; }
    /**
     * @brief Returns the associated Lua environment.
     * @return Pointer to the current LuaEnv instance.
     */
    LuaEnv *Lua() const { return lua_; }

    // Reads raylib's input state directly and advances editor state by one
    // frame's worth of key events. Call once per frame.
    /**
     * @brief Reads raylib's input state and advances editor state by one frame's worth of key events.
     */
    void HandleInput();

    // Adjusts the given pane's scroll so its cursor stays visible within
    // `visible_lines` rows. Call once per frame for every rendered pane
    // (each may have a different height depending on the split layout).
    // `wrap_cols` is the pane's current soft-wrap budget in characters (see
    // Wrap()) -- 0 disables wrap-aware slot counting, matching main.cpp's
    // own "wrap_cols<=0 means wrap is off" convention. A row wider than
    // wrap_cols counts as multiple visual slots here, the same way a
    // closed fold or org inline image already does, so the cursor's own
    // wrapped row can't scroll itself half off-screen.
    /**
     * @brief Adjusts a pane's scroll offset so its cursor stays visible within its visible rows.
     * @param pane_id The id of the pane to adjust.
     * @param visible_lines The number of visual rows currently visible in the pane.
     * @param wrap_cols The pane's soft-wrap budget in characters; 0 disables wrap-aware slot counting.
     */
    void UpdateScrollForPane(int pane_id, int visible_lines, int wrap_cols = 0);

    // --- Smooth scroll over a tall org figure (TODO.org "smooth scroll") ---
    //
    // An org inline image claims as many visual slots as the figure is
    // drawn tall (OrgImageLayoutFor), routinely more than a pane holds,
    // yet it is still exactly one buffer row -- so plain j/k has nothing
    // to step through while going over it: one press takes the cursor
    // from above the figure to below it and the view jumps a screenful or
    // more to keep up. These three turn that row into something with a
    // middle: while the cursor is on it, j/k scroll the *view* by one
    // visual line per press (Pane::scroll_sub carries the part of a row
    // that is scrolled off), and the cursor only steps off the figure
    // once the edge it is travelling toward -- the figure's bottom going
    // down, its top going up -- has passed the middle of the pane, which
    // is where the caret conceptually rides while it is over a figure.
    /**
     * @brief Scrolls the focused pane one visual line over the tall org figure its cursor is on,
     * if it is on one and the figure's trailing edge has not yet passed the middle of the pane.
     * @param down True for a downward step (j), false for upward (k).
     * @return True if the key was consumed by scrolling; false to let it move the cursor normally.
     */
    bool ScrollFigureStep(bool down);
    /**
     * @brief Steps the cursor one line through the rendered mepml \toc/\bibliography block it is on.
     * @param down True for j, false for k.
     * @return 1 when the step stayed inside the block (the key is consumed), 0 when the cursor is on
     * a block's first/last line and the key should move off it normally, -1 when not on a block.
     */
    int VirtualLineStep(bool down);
    /**
     * @brief Steps the cursor from one tab of a mepml \tabs set into the next (or previous) one: j on
     * the last line of the shown tab shows the next tab, cursor on its first line; k on the first line
     * shows the previous tab, cursor on its last. Off in view mode (Buffer::mepml_view), where a click
     * on a title switches tabs and scrolling passes over the set, and on a set whose folds are open.
     * @param down True for a downward step (j, the wheel down), false for upward.
     * @return True if the step switched tabs (the key is consumed); false to move the cursor normally.
     */
    bool MepmlTabStep(bool down);
    /**
     * @brief The line of the rendered \toc/\bibliography block on a pane's cursor row the cursor is on.
     * @param pane The pane.
     * @param lines The block's line count.
     * @return The 0-based line, clamped to the block.
     */
    static int VirtualLineOf(const Pane &pane, int lines) {
        if (lines <= 0 || pane.virt_row != pane.cursor.row) return 0;
        return std::clamp(pane.virt_line, 0, lines - 1);
    }
    /**
     * @brief Jumps to the heading of the table-of-contents entry the cursor is on (Enter on a rendered \toc).
     * @return True when the cursor was on a TOC entry and moved.
     */
    bool VirtualLineActivate();
    /**
     * @brief Returns how many visual slots the org inline image on `row` claims, or 0 if that row
     * does not render as one (including when inline images are toggled off).
     * @param pane The pane whose text width the figure is laid out against.
     * @param buf The buffer `row` belongs to.
     * @param row The buffer row to test.
     * @return The figure's slot count, or 0 when the row is not a rendered figure.
     */
    int PaneFigureSlots(const Pane &pane, const Buffer &buf, int row) const;
    /**
     * @brief Counts the visual slots one buffer row occupies in a pane: 1 for an ordinary row, more
     * for an org image/LaTeX/wide-table row, a soft-wrapped row, an org headline or a notebook cell
     * with an output block.
     * @param pane The pane the row is rendered in (its text width and cursor row).
     * @param buf The buffer `row` belongs to.
     * @param row The buffer row to measure.
     * @param wrap_cols The pane's soft-wrap budget in characters; 0 disables wrap-aware counting.
     * @return The number of visual slots the row claims.
     */
    int PaneRowSlots(const Pane &pane, const Buffer &buf, int row, int wrap_cols) const;
    /**
     * @brief Returns the next row DrawPane would draw after `row`, skipping a closed fold's hidden
     * interior and a rendered LaTeX fragment's remaining source rows.
     * @param pane The pane being walked (its cursor row resolves the LaTeX reveal rule).
     * @param buf The buffer `row` belongs to.
     * @param row The row to step from.
     * @return The next drawn row (never <= `row`, so every walk terminates).
     */
    int PaneNextDrawnRow(const Pane &pane, const Buffer &buf, int row) const;
    /**
     * @brief Counts the visual slots the rows [from, to) take in a pane, walked the way the draw loop walks them (a closed fold's and a rendering's further rows are not drawn).
     * @param pane The pane the rows are rendered in.
     * @param buf The buffer they belong to.
     * @param from The first row.
     * @param to One past the last.
     * @param wrap_cols The pane's soft-wrap budget in characters; 0 disables wrap-aware counting.
     * @return The slots between the two rows' tops (negative moves inside a row of mepml columns included).
     */
    int PaneSlotsBetween(const Pane &pane, const Buffer &buf, int from, int to, int wrap_cols) const {
        int slots = 0;
        for (int r = from; r < to; r = PaneNextDrawnRow(pane, buf, r)) slots += PaneRowSlots(pane, buf, r, wrap_cols);
        return slots;
    }

    /**
     * @brief Returns the editor's current mode.
     * @return The current Mode.
     */
    Mode CurrentMode() const { return mode_; }
    // R (Replace mode): true while Mode::Insert should show "REPLACE" in
    // the status line instead of "INSERT" -- see replace_mode_'s own
    // comment for why this isn't a distinct Mode value.
    /**
     * @brief Returns whether Insert mode should currently be displayed as Replace mode.
     * @return True if Replace mode is active.
     */
    bool IsReplaceMode() const { return replace_mode_; }
    // :set number/nonumber -- whether main.cpp's renderer should draw a
    // line-number gutter.
    /**
     * @brief Returns whether the line-number gutter should be drawn.
     * @return True if line numbers are enabled (:set number).
     */
    bool ShowLineNumbers() const { return show_line_numbers_; }
    // :set relativenumber/norelativenumber -- whether each row's own
    // number is its distance from the cursor line rather than its
    // absolute line number. Independent of ShowLineNumbers() (real Vim
    // allows relativenumber with nonumber, showing "0" on the cursor
    // line) -- main.cpp's renderer reserves gutter space whenever
    // *either* is on, and shows the cursor line's own number as its
    // real absolute one (left-aligned, the Vim/Neovim "hybrid" look)
    // whenever this is on, matching the everyday "number relativenumber
    // together" setup this editor now defaults to.
    /**
     * @brief Returns whether line numbers should be shown relative to the cursor line.
     * @return True if relative numbering is enabled (:set relativenumber).
     */
    bool ShowRelativeNumbers() const { return show_relative_numbers_; }
    // :set cursorline/nocursorline -- whether main.cpp's renderer should
    // tint the active pane's cursor row with the "CursorLine" theme group.
    /**
     * @brief Returns whether the active pane's cursor row should be highlighted.
     * @return True if cursorline highlighting is enabled (:set cursorline).
     */
    bool ShowCursorLine() const { return show_cursorline_; }
    // :set wrap/nowrap -- whether main.cpp's renderer should soft-wrap a
    // row too wide for the pane onto extra visual rows (the buffer itself
    // still has exactly one logical line there; j/k and line numbering
    // stay row-based, matching real Vim's default 'wrap' behavior).
    /**
     * @brief Returns whether long lines should be soft-wrapped for display.
     * @return True if soft wrap is enabled (:set wrap).
     */
    bool Wrap() const { return wrap_; }
    // :set textwidth=N / tw=N (default 80) -- gq's hard reflow width, and
    // the width an org block card is drawn at when its own content is
    // narrower than that (DrawPane, main.cpp), so a page of short blocks
    // lines up on one edge instead of each card ending wherever its
    // longest line happens to.
    /**
     * @brief Returns the configured text width in columns (:set textwidth=N, default 80).
     * @return The text width in columns.
     */
    int TextWidth() const { return text_width_; }
    /**
     * @brief The `:set maxfps` frame cap, or 0 for uncapped (vsync-paced).
     * @return Frames per second ceiling; 0 means no ceiling.
     */
    int MaxFps() const { return max_fps_; }
    // Frames a second while idle (`:set idlefps`): after a moment with no
    // input or activity mep draws this often instead of at the display's
    // refresh rate, and any input wakes it at once. 0 = never throttle.
    int IdleFps() const { return idle_fps_; }
    // Where the last frame's time went (plans/PERFORMANCE_PLAN.md), filled
    // in by main.cpp's frame loop and read by mep.frame_stats() -- what
    // tools/bench_live.lua times frames with. Milliseconds; `work` is the
    // whole frame minus the buffer swap (which waits for vsync), so it is
    // the CPU cost of a frame rather than the display's refresh interval.
    struct FrameStats {
        double work_ms = 0;
        double hooks_ms = 0;
        double draw_ms = 0;
        double swap_ms = 0;
        unsigned long frames = 0;
    };
    const FrameStats &LastFrameStats() const { return frame_stats_; }
    void SetLastFrameStats(const FrameStats &s) { frame_stats_ = s; }
    // Something on screen is moving on its own (a video or viewer
    // playing): no idle throttling while it is.
    bool WantsFullFrameRate() const;
    // <leader>oti / mep.org_images_toggle -- whether main.cpp's renderer
    // should substitute a rendered texture for a Buffer::org_image_rows
    // row instead of its ordinary [[file:...]] text.
    /**
     * @brief Returns whether inline images should be rendered for org [[file:...]] links.
     * @return True if org inline image rendering is toggled on.
     */
    bool OrgImagesVisible() const { return org_images_visible_; }
    // <leader>otl / mep.org_latex_toggle -- whether main.cpp's renderer
    // should substitute a rendered texture for a Buffer::org_latex_rows row
    // instead of its ordinary math/LaTeX source text. Also consulted by
    // kBuiltinOrgLatex's own mep.org_latex_scan (Lua has no direct field
    // access), which no-ops (after clearing any stale rows/folds) while
    // this is off -- see Buffer::org_latex_rows' own comment for why, unlike
    // OrgImagesVisible(), this needs a real Lua-visible getter.
    /**
     * @brief Returns whether inline LaTeX/math fragments should be rendered as images.
     * @return True if org LaTeX rendering is toggled on.
     */
    bool OrgLatexVisible() const { return org_latex_visible_; }
    // <leader>otb / mep.org_block_cards_toggle -- whether DrawPane
    // (main.cpp) draws `#+begin_.../#+end_...` blocks as cards with a
    // concealed, rendered title bar. Defaults on, like the two toggles
    // above: it needs no external renderer, no scan to have run first,
    // and it degrades to plain text for anything it can't parse.
    /**
     * @brief Returns whether org blocks are drawn as cards with a rendered title bar.
     * @return True if org block-card rendering is toggled on.
     */
    bool OrgBlockCardsVisible() const { return org_block_cards_visible_; }
    // <leader>ots / mep.org_lsp_status_visible -- whether a `#+begin_src`
    // block's card carries a language-server status line along its bottom
    // edge (Buffer::org_lsp_status_rows). Like OrgLatexVisible() above
    // this needs a real Lua-visible getter rather than being consulted
    // only by the renderer: the scan that fills the registry lives in
    // Lua (kBuiltinOrgPolyglot), and it has to clear its rows and stop
    // polling the polyglot bridge while this is off rather than keep
    // producing state nothing draws. Defaults on -- the line is one row
    // of text inside space the card already reserves for `#+end_src`,
    // so it costs no layout and hides nothing.
    /**
     * @brief Returns whether org src blocks show a language-server status line.
     * @return True if org src-block LSP status rendering is toggled on.
     */
    bool OrgLspStatusVisible() const { return org_lsp_status_visible_; }
    // <leader>otm / mep.org_conceal_toggle -- whether org markup is
    // hidden behind what it marks up: `[[file:x][Notes]]` drawn as
    // `Notes`, `*bold*` as `bold`, a `|---+---|` rule as a drawn line.
    // Consulted by Editor::OrgLinkScan/OrgHighlightEmphasis (which emit
    // the virt_overlay decorations that do the hiding) and by DrawPane
    // (main.cpp) for the table rules it draws itself.
    //
    // Defaults on, like the image/LaTeX previews: this is the difference
    // between an org file that reads as a document and one that reads as
    // its own source code. The row the cursor is on is always exempt --
    // every scan skips it -- so the raw markup is one cursor move away
    // and there is never a construct you can see but not edit.
    /**
     * @brief Returns whether org markup (links, emphasis markers, table rules) is concealed behind what it marks up.
     * @return True if org concealment is on.
     */
    bool OrgConcealVisible() const { return org_conceal_visible_; }
    // <leader>oth / mep.org_heading_scale_toggle -- whether DrawPane
    // draws a headline's own text larger the shallower it is (see
    // kOrgHeadingStyles). Its own toggle rather than part of
    // OrgConcealVisible() above: size is the one piece of org rendering
    // that changes a row's *metrics* rather than which characters it
    // shows, so it's the one worth being able to turn off by itself.
    /**
     * @brief Returns whether org headlines are drawn at a size scaled to their depth.
     * @return True if scaled headline text is on.
     */
    bool OrgHeadingScaleVisible() const { return org_heading_scale_visible_; }
    // <leader>otc / mep.org_plain_cursor_line_toggle -- whether the row
    // the cursor is on renders as *nothing but its own raw characters*
    // in the Normal foreground: no syntax colors, no org emphasis faces
    // or conceal overlays, no link coloring, no inline `$..$` math
    // texture painted over it. Org buffers only, active pane only.
    //
    // A step past OrgConcealVisible()'s own cursor-row exemption, which
    // only un-hides markup: this also strips the *styling*, so what you
    // are editing is exactly what is in the file.
    //
    // A whole-row LaTeX preview *is* reverted, through
    // OrgLatexRenderForRow above -- across the fragment's whole source
    // range, not just its first row, since a `\[..\]` block's interior
    // rows are exactly the ones you edit its maths on. It costs the
    // shuffle every reveal costs (the rows below move by however many
    // slots the image claimed), which is the price of being able to edit
    // the fragment at all; the four walkers stay in agreement because
    // they all ask that one function rather than reading the registry
    // themselves. An inline image is deliberately NOT reverted: unlike a
    // formula, a photo is not something you edit through its own source
    // row, and at ~25 slots its reveal would shuffle a whole screenful
    // on every cursor move. <leader>oti still gets that raw source back.
    /**
     * @brief Returns whether the cursor's own row renders as plain, undecorated text in org buffers.
     * @return True if plain-cursor-line rendering is on.
     */
    bool OrgPlainCursorLineVisible() const { return org_plain_cursor_line_; }
    // <leader>otp / mep.org_latex_popup_toggle -- whether the formula the
    // cursor is in (its source revealed, to type in) also shows typeset
    // in a popup by it (DrawPane's math preview popup). Off: the source
    // alone, and nothing is rendered until the cursor leaves the formula.
    /**
     * @brief Returns whether the formula being edited is previewed in a popup.
     * @return True if the math preview popup is on.
     */
    bool OrgLatexPopupVisible() const { return org_latex_popup_; }
    /**
     * @brief Toggles the math preview popup.
     * @return The new state.
     */
    bool ToggleOrgLatexPopup() { return org_latex_popup_ = !org_latex_popup_; }
    // <leader>ota / mep.mepml_alt_popup_toggle -- whether hovering a
    // mepml block (or an inline formula) that carries an `\alttext()`
    // shows that text in a popup by it, in the rendered view and in a
    // presented slide alike (DrawPane's alt text popup).
    //
    // Off by default, unlike the rest of the rendering toggles: an alt
    // text is written for a screen reader, not for the person reading
    // the page, so popping it up wherever the mouse happens to rest is
    // noise over the document and -- mid-presentation, where the mouse
    // is parked over the slide -- a box over the slide itself. Turn it
    // on to proofread what the exports will say. The alt text's own
    // source rows still reveal under the cursor while editing, which is
    // the editing path this toggle does not touch.
    /**
     * @brief Returns whether a mepml alt text shows in a popup while the mouse is over the block it describes.
     * @return True if the alt text popup is on.
     */
    bool MepmlAltPopupVisible() const { return mepml_alt_popup_; }
    /**
     * @brief Toggles the mepml alt text popup.
     * @return The new state.
     */
    bool ToggleMepmlAltPopup() { return mepml_alt_popup_ = !mepml_alt_popup_; }
    // <leader>otw / mep.org_table_wrap_toggle -- whether an org table
    // renders from a layout fitted to the screen
    // (Buffer::org_table_wrap_rows) instead of from its own text: a
    // table too wide for `:set textwidth` with re-budgeted columns and
    // its long cells wrapped, a table whose link markup conceals with
    // its columns closed up to what they draw as. Defaults on, like the
    // rest of the org rendering; consulted both by
    // Editor::OrgTableWrapScan (which clears its rows and no-ops while
    // off, so the raw lines come back) and by every one of the four slot
    // walkers.
    /**
     * @brief Returns whether org tables render from a screen-fitted layout (wrapped cells, rendered-width columns).
     * @return True if laid-out table rendering is on.
     */
    bool OrgTableWrapVisible() const { return org_table_wrap_visible_; }
    /**
     * @brief The wrapped layout a table row draws as (Buffer::org_table_wrap_rows), if it has one.
     * @param buf The buffer.
     * @param row 0-based row.
     * @return The layout, or null: none, the toggle off, or (mepml) the row edited since it was laid out.
     */
    const Buffer::OrgTableWrapRow *TableWrapRowFor(const Buffer &buf, int row) const {
        if (!org_table_wrap_visible_ || buf.org_table_wrap_rows.empty()) return nullptr;
        const auto it = buf.org_table_wrap_rows.find(row);
        if (it == buf.org_table_wrap_rows.end() || it->second.lines.empty()) return nullptr;
        if (it->second.hashed && (row < 0 || row >= buf.LineCount() ||
                                  std::hash<std::string>{}(buf.lines[static_cast<size_t>(row)]) != it->second.text_hash))
            return nullptr;
        return &it->second;
    }
    // Active pane/buffer -- what most of the UI (statusline, blinking
    // cursor, Visual highlight) cares about.
    /**
     * @brief Returns the buffer shown by the active pane.
     * @return A const reference to the active buffer.
     */
    const Buffer &CurrentBuffer() const { return Buf(); }
    // The active pane's own buffer id -- CurPane() itself is private
    // (most of the editor reaches it as `this`'s own member, no need for
    // a public accessor), but a couple of lua_env.cpp bindings that
    // aren't Editor members (mep.html_current_origin/mep.html_reload)
    // need the raw id to key into htmldocs_ via GetHtml/ReloadHtmlBuffer.
    /**
     * @brief Returns the buffer id shown by the active pane.
     * @return The active pane's buffer id.
     */
    int CurrentBufferId() const { return CurPane().buffer_id; }
    // Buffer ids currently shown by a pane in the active tab's own split
    // layout, in that tab's leaf-traversal order (CollectLeafBuffers) --
    // what mep.pane_buffers() exposes for a Lua-side feature that wants
    // to "find an already-open terminal pane" (mirrors mep.nvim's
    // nvim_tabpage_list_wins()/nvim_win_get_buf combination).
    /**
     * @brief Lists the buffer ids currently shown by panes in the active tab.
     * @return Buffer ids in the active tab's leaf-traversal order.
     */
    std::vector<int> PaneBuffersInActiveTab() const;
    // Moves focus straight to whichever pane in the active tab already
    // shows buffer_id (false, no-op, if none does) -- unlike
    // NavigatePaneDirection's spatial hjkl, a direct jump by buffer
    // identity. NVIM_PARITY_PLAN.md Phase 27 gap: mep.run_file/
    // mep.repl_start open their output in a new split and focus it once,
    // on creation, but there was no way back to it (or back to the
    // source buffer) afterward short of manual hjkl.
    /**
     * @brief Moves focus to whichever pane in the active tab already shows the given buffer.
     * @param buffer_id The buffer id to search for.
     * @return True if a pane showing that buffer was found and focused, false otherwise.
     */
    bool FocusPaneShowingBuffer(int buffer_id);
    // The cross-workspace, cross-tab version of FocusPaneShowingBuffer:
    // switches to the workspace (and project) owning `buffer_id`, then to
    // the first tab of it with a pane holding that buffer -- visible, or
    // as a hidden buffer tab, which gets activated -- and focuses that
    // pane. Falls back to showing the buffer in the current pane when no
    // pane holds it at all. What the AI-agents sidebar's Enter does
    // (kBuiltinAiTerminal, main.cpp) to land on an agent's terminal.
    /**
     * @brief Switches workspace/tab/pane as needed to focus a pane holding the given buffer, showing it in the current pane as a last resort.
     * @param buffer_id The buffer id to jump to.
     * @return False only if the buffer id is invalid or its workspace can't be activated.
     */
    bool JumpToBuffer(int buffer_id);
    // JumpToBuffer's "show it, don't go there" sibling: brings `buffer_id`
    // to the front of whichever pane in the *active tab* holds it (as its
    // visible buffer already, or as a hidden buffer tab behind siblings)
    // without touching active_pane_id, the tab bar, the workspace or mode_
    // -- so the user keeps typing exactly where they were. No current-pane
    // fallback either: a buffer no pane holds simply isn't revealed (false)
    // rather than displacing whatever the user is looking at. `to_top`
    // additionally parks that pane's own cursor/scroll on line 1, for a
    // buffer whose whole content was just replaced (the language UI modes'
    // Help tab, where a stale cursor from the previous lookup would
    // otherwise scroll the new text off screen).
    /**
     * @brief Reveals a buffer in the pane that already holds it in the active tab, without moving focus or the cursor.
     * @param buffer_id The buffer id to bring to the front of its pane's buffer-tab strip.
     * @param to_top True to also reset that pane's cursor and scroll to the first line.
     * @return True if a pane in the active tab holds that buffer (it is now the visible one), false otherwise.
     */
    bool RevealBuffer(int buffer_id, bool to_top = false);
    /**
     * @brief Returns the workspace id a buffer belongs to (-1 for unscoped buffers or an invalid id).
     * @param buffer_id The buffer id.
     * @return The owning workspace's stable id, or -1.
     */
    int BufferWorkspaceId(int buffer_id) const {
        if (buffer_id < 0 || buffer_id >= static_cast<int>(buffers_.size())) return -1;
        return buffers_[static_cast<size_t>(buffer_id)].workspace_id;
    }
    // Whether `buffer_id` names a buffer that is still open: in range and
    // not soft-deleted (Buffer::deleted -- `:bd`, or its workspace being
    // closed or cleared). mep.buffer_valid.
    bool BufferIsLive(int buffer_id) const {
        return buffer_id >= 0 && buffer_id < static_cast<int>(buffers_.size()) && !buffers_[static_cast<size_t>(buffer_id)].deleted;
    }
    // Cursor row (0-indexed) of whichever pane in the active tab shows
    // buffer_id, without changing focus -- -1 if no pane shows it. Lets a
    // Lua consumer that keeps its own buffer id around (e.g.
    // kBuiltinStructure's split-pane source buffer) read that pane's live
    // cursor position for "is the cursor near this item" tracking even
    // while a different pane (or a sidebar) currently has focus, the way
    // mep.cursor()/GetCursorForLua only ever can for the *focused* pane.
    /**
     * @brief Returns the cursor row of whichever pane in the active tab shows the given buffer.
     * @param buffer_id The buffer id to look up.
     * @return The cursor row (0-indexed) of the pane showing that buffer, or -1 if none does.
     */
    int CursorRowForBuffer(int buffer_id) const;
    // Pane::text_cols of whichever pane in the active tab shows `buffer_id`
    // (the same lookup as CursorRowForBuffer), or 0 if none does / it has
    // never been drawn. SetPaneTextCols is DrawPane's per-frame setter.
    int TextColsForBuffer(int buffer_id) const;
    void SetPaneTextCols(int pane_id, int cols);
    // Same "does any pane in the active tab currently show this buffer"
    // lookup CursorRowForBuffer uses, exposed as a plain bool -- lets a
    // background job's callback (a terminal's PTY output feeding its
    // VTerm, see TerminalSpawn) check whether it's worth doing expensive
    // per-chunk work at all before doing it, rather than after.
    /**
     * @brief Reports whether any pane in the active tab currently shows the given buffer on screen.
     * @param buffer_id The buffer id to look up.
     * @return True if some pane in the active tab is currently displaying that buffer.
     */
    bool IsBufferOnScreen(int buffer_id) const;
    // Takes `buffer_id` off the active tab's screen without deleting it
    // (the buffer stays switchable back in, and anything it owns -- a
    // terminal's PTY, a YouTube pane's decoders -- keeps running): every
    // pane showing it moves to its next buffer tab; a pane with no other
    // tab closes, except the tab's last pane, which swaps in another
    // buffer instead. Returns true if some pane was showing it.
    bool HideBufferInActiveTab(int buffer_id);
    // Moves focus to whichever pane in the active tab's split layout is
    // topmost, then (among ties) leftmost -- PaneRect's y0 then x0. The
    // file tree's on_click calls this before mep.open so a click always
    // opens near the tree instead of in whatever pane happened to be
    // active before the sidebar took focus (e.g. the bottom pane of a
    // top/bottom split, if that's the one that was last edited).
    /**
     * @brief Moves focus to the topmost, then leftmost, pane in the active tab's split layout.
     */
    void FocusTopLeftPane();
    /**
     * @brief Returns the active pane's cursor position.
     * @return The current cursor row/column.
     */
    CursorPos Cursor() const { return CurPane().cursor; }
    /**
     * @brief Returns the active pane's current scroll row.
     * @return The topmost visible buffer row.
     */
    int ScrollRow() const { return CurPane().scroll_row; }
    /**
     * @brief Returns the in-progress ":" command-line text.
     * @return The current command-line buffer contents.
     */
    const std::string &CommandLine() const { return command_line_; }
    // The in-progress /{...} or ?{...} query, for the command bar to draw
    // while in Mode::SearchForward/SearchBackward (mirrors CommandLine()
    // above for Mode::Command).
    /**
     * @brief Returns the in-progress search query text.
     * @return The current forward/backward search query being typed.
     */
    const std::string &SearchQuery() const { return search_query_; }
    /**
     * @brief Returns the current status-line message.
     * @return The status message text.
     */
    const std::string &StatusMessage() const { return status_message_; }

    // --- Notifications (NVIM_PARITY_PLAN.md Part I Phase 6) ---
    // Single choke point every internal message should eventually funnel
    // through (mirrors mep.nvim hooking vim.notify once): records a
    // persistent history entry and updates the status line so existing
    // lightweight inline messages ("3 substitutions on 2 lines") keep
    // showing there. Only entries at or above NotifyToastMinLevel() (Warn
    // by default) also pop a toast (auto-dismissed after a per-level
    // timeout); the rest stay quiet and are surfaced by the unread badge on
    // the tab bar's Notifications button (UnreadNotifyCount) until the
    // history panel is viewed.
    enum class NotifyLevel { Debug = 0, Info = 1, Warn = 2, Error = 3 };
    // A small RGBA picture a toast can carry (the YouTube player's
    // next-track thumbnail): shared, since an entry is copied into both
    // the toast stack and the history.
    struct NotifyPreview {
        std::vector<unsigned char> rgba;
        int w = 0, h = 0;
    };
    struct NotifyEntry {
        int id = 0;
        std::string message;
        // Optional second, dimmer line under `message` (a track's
        // channel); the history panel folds it into the row's text.
        std::string subtitle;
        // Optional picture along the toast's left edge (main.cpp's
        // DrawToastStack draws a two-line card when either of these is
        // set); the history panel ignores it.
        std::shared_ptr<const NotifyPreview> preview;
        NotifyLevel level = NotifyLevel::Info;
        double created_at = 0.0;
        double expires_at = 0.0;  // 0 = never auto-dismiss
    };
    // The extras Notify's long form takes beyond message and level.
    struct NotifyOptions {
        std::string subtitle;
        std::shared_ptr<const NotifyPreview> preview;
        // Pop a toast even when `level` is below the toast threshold
        // (SetNotifyToastMinLevel) -- for an Info-level event the user
        // asked to be shown, like the player moving on to the next video.
        bool always_toast = false;
    };
    /**
     * @brief Pushes a notification: shows a toast, records it in history, and updates the status line.
     * @param msg The message text to show.
     * @param level The severity level, which controls toast duration and styling.
     */
    void Notify(const std::string &msg, NotifyLevel level = NotifyLevel::Info);
    /**
     * @brief Notify with extras: a subtitle line, a preview picture, and/or a toast regardless of level.
     */
    void Notify(const std::string &msg, NotifyLevel level, NotifyOptions opts);
    /**
     * @brief Sets the lowest level that still pops a toast; std::nullopt means no level ever does.
     * @param level The threshold (Warn by default), or std::nullopt to route everything to the history only.
     */
    void SetNotifyToastMinLevel(std::optional<NotifyLevel> level) { notify_toast_min_level_ = level; }
    /**
     * @brief Returns the lowest level that pops a toast, or std::nullopt when toasts are off.
     */
    std::optional<NotifyLevel> NotifyToastMinLevel() const { return notify_toast_min_level_; }
    /**
     * @brief Returns how many Info-or-higher entries arrived since the history panel was last viewed.
     */
    int UnreadNotifyCount() const;
    /**
     * @brief Returns the highest level among the unread entries (Debug when there are none).
     */
    NotifyLevel UnreadNotifyMaxLevel() const;
    /**
     * @brief Marks every history entry as read, clearing the unread badge.
     */
    void MarkNotificationsRead();
    /**
     * @brief Returns whether the Notifications panel is on screen, docked or hosted in a pane.
     */
    bool IsNotifyPanelVisible() const;
    // Called once per frame with the current wall-clock time (main.cpp's
    // GetTime()) to expire timed-out toasts -- editor.h/.cpp stay
    // raylib-free, so "now" is threaded in rather than queried here. Also
    // re-renders the Notifications panel (and marks everything read) when
    // an entry arrived while the panel is on screen, so it never shows a
    // stale list or badges something the user is already looking at.
    /**
     * @brief Expires toasts whose timeout has elapsed as of the given time and refreshes a visible Notifications panel.
     * @param now The current wall-clock time in seconds.
     */
    void PruneExpiredToasts(double now);
    /**
     * @brief Dismisses a single toast notification immediately.
     * @param id The id of the toast to dismiss.
     */
    void DismissToast(int id);
    /**
     * @brief Dismisses every currently visible toast notification.
     */
    void DismissAllToasts();
    /**
     * @brief Clears the persistent notification history.
     */
    void ClearNotifyHistory();
    /**
     * @brief Returns the currently visible toast notifications.
     * @return A const reference to the active toast list.
     */
    const std::vector<NotifyEntry> &Toasts() const { return toasts_; }
    /**
     * @brief Returns the full notification history.
     * @return A const reference to the notification history list.
     */
    const std::vector<NotifyEntry> &NotifyHistory() const { return notify_history_; }
    // :MepNotifyPanel -- a sidebar (Phase 7) view onto NotifyHistory(),
    // rebuilt from it each time this is called.
    /**
     * @brief Opens or closes the :MepNotifyPanel sidebar view of the notification history.
     */
    void ToggleNotifyHistoryPanel();
    /**
     * @brief Returns the Notifications SidebarInstance id, lazily creating it (empty) on first call.
     */
    int NotifySidebarId();
    /**
     * @brief Ensures the Notifications sidebar exists and its sections are fresh, then closes any
     * currently-docked view -- kBuiltinActivityBar's mep.notify_open_pane (Lua) does the actual
     * pane positioning/insertion afterward via mep.right_sidebar_position_pane +
     * mep.sidebar_open_pane(mep.notify_sidebar_id()), the same "ensure+render, place separately"
     * split as mep.activity_todo_panel/mep.sidebar_open_pane.
     */
    void RefreshNotifyPane();

    /**
     * @brief Returns whether the editor has requested the application quit.
     * @return True if the editor should quit.
     */
    bool ShouldQuit() const { return should_quit_; }
    // Polling-based buffer-change/save detection for Lua (mep.buffer_
    // change_epoch()/buffer_save_epoch()) -- a consumer stores the last
    // value it saw and re-runs its (possibly expensive) refresh only when
    // the value differs, checked once per frame via mep.on_frame rather
    // than a synchronous callback fired from inside the edit/save call
    // stack (which would risk re-entrant buffer mutation).
    /**
     * @brief Returns a counter incremented on every buffer change, for cheap polling-based change detection.
     * @return The current change epoch.
     */
    int ChangeEpoch() const { return change_epoch_; }
    /**
     * @brief Returns a counter incremented on every buffer save, for cheap polling-based save detection.
     * @return The current save epoch.
     */
    int SaveEpoch() const { return save_epoch_; }
    // Wall-clock seconds since program start, threaded in from main.cpp's
    // raylib GetTime() once per frame (editor.h/.cpp stay raylib-free, so
    // "now" is threaded in rather than queried here -- same pattern as
    // PruneExpiredToasts). mep.now() uses this rather than Lua's own
    // os.clock(), which measures CPU time, not wall-clock time -- under a
    // busy/idle-waiting render loop the two can drift apart enough to
    // make a debounce interval fire far later than intended.
    /**
     * @brief Sets the current wall-clock time, threaded in once per frame from main.cpp.
     * @param t The current wall-clock time in seconds.
     */
    void SetNow(double t) { now_ = t; }
    /**
     * @brief Returns the wall-clock time last set via SetNow.
     * @return The current time in seconds.
     */
    double Now() const { return now_; }
    // For the status line: the count typed so far (0 if none), so a
    // half-typed "3d" isn't invisible while it's pending.
    /**
     * @brief Returns the count prefix typed so far for a pending motion/operator.
     * @return The pending count, or 0 if none has been typed.
     */
    int PendingCount() const { return pending_count_; }
    // For the status line: the register named so far via "{a-z} (0 if
    // none), same reasoning as PendingCount above.
    /**
     * @brief Returns the register name typed so far via a pending "{a-z} prefix.
     * @return The pending register character, or 0 if none has been typed.
     */
    char PendingRegister() const { return pending_register_; }

    /**
     * @brief Returns whether a Visual-mode selection (charwise, linewise, or block) is currently active.
     * @return True if any Visual mode is active.
     */
    bool HasVisualSelection() const {
        return mode_ == Mode::Visual || mode_ == Mode::VisualLine || mode_ == Mode::VisualBlock;
    }
    /**
     * @brief Returns whether Visual Block mode is currently active.
     * @return True if the current mode is VisualBlock.
     */
    bool IsVisualBlock() const { return mode_ == Mode::VisualBlock; }
    // Returns the selection normalized so `start` <= `end` in buffer order.
    /**
     * @brief Computes the current Visual selection's start/end positions, normalized to buffer order.
     * @param start Output: the earlier of the two endpoints.
     * @param end Output: the later of the two endpoints.
     */
    void VisualRange(CursorPos &start, CursorPos &end) const;
    // Visual Block's rectangular extent: rows [top, bottom], columns
    // [left, right] (right is -1 if the block is in "to end of line on
    // each row" mode -- see block_to_eol_'s comment -- callers should
    // treat that as "the rest of the row", not a literal column).
    /**
     * @brief Computes Visual Block mode's rectangular extent.
     * @param top Output: the top row of the block.
     * @param bottom Output: the bottom row of the block.
     * @param left Output: the left column of the block.
     * @param right Output: the right column of the block, or -1 if the block extends to each row's end.
     */
    void VisualBlockRange(int &top, int &bottom, int &left, int &right) const;
    /**
     * @brief The Visual Block cursor's column for the block's extent: block_want_col_ while the cursor still sits where clamping it would land, else the cursor's own column.
     * @return The column the block's cursor-side edge uses.
     */
    int BlockCursorCol() const;
    // Read-only text of the current Visual selection (charwise/linewise
    // joined with '\n' between lines, blockwise one row's slice per line
    // same as a blockwise register's own text) -- "" if none is active.
    // Shares its extraction logic with YankRange, but writes no register
    // and pushes no undo state, so it's safe to call from anywhere purely
    // to *read* the selection (mep.visual_selection(), send-selection
    // features, ...). See also ExtractRangeText (private).
    /**
     * @brief Returns the text currently covered by the active Visual selection.
     * @return The selected text, or an empty string if no selection is active.
     */
    std::string CurrentVisualSelectionText() const;

    // --- Multi-pane/tab read access (for main.cpp's renderer) ---
    /**
     * @brief Returns the number of open tabs.
     * @return The tab count.
     */
    int TabCount() const { return static_cast<int>(Tabs().size()); }
    /**
     * @brief Returns the index of the currently active tab.
     * @return The active tab's index.
     */
    int ActiveTabIndex() const { return ActiveWorkspace().active_tab; }
    /**
     * @brief Returns the split-tree root of the active tab.
     * @return A const pointer to the active tab's root SplitNode.
     */
    const SplitNode *ActiveTabRoot() const { return ActiveTab().root.get(); }
    // Non-const sibling of ActiveTabRoot -- main.cpp's own per-frame pane-
    // geometry capture (mirroring DrawPaneTree's layout math) stashes raw
    // SplitNode* pointers for its border-drag hit-testing (SetPaneBorderShare
    // takes one directly), which needs mutable access; DrawPaneTree/drawing
    // itself stays on the const overload above, unchanged.
    /**
     * @brief Returns a mutable split-tree root of the active tab, for geometry capture that needs raw SplitNode pointers.
     * @return A pointer to the active tab's root SplitNode.
     */
    SplitNode *MutableActiveTabRoot() { return ActiveTab().root.get(); }
    /**
     * @brief Returns the id of the currently focused pane in the active tab.
     * @return The active pane's id.
     */
    int ActivePaneId() const { return ActiveTab().active_pane_id; }
    // --- Scroll-follows-the-mouse (hover targeting) --------------------
    //
    // Which window the mouse is currently over, refreshed once per frame
    // by main.cpp right before HandleInput() from its own per-pane /
    // per-sidebar pixel geometry (g_pane_screen_rects,
    // g_sidebar_panel_rects -- the one-frame-stale, populated-by-the-
    // previous-DrawEditor source every other mouse route here already
    // uses). Editor itself has no notion of pixels, hence the setter
    // rather than a hit test in here.
    //
    // HandleMouseWheel is the only consumer: a wheel/trackpad gesture
    // scrolls the window under the pointer even when that window is not
    // the focused one, and does so WITHOUT stealing focus -- the usual
    // desktop-wide "scroll wherever you point" behavior. Everything else
    // (keys, clicks) is untouched: clicking still focuses, typing still
    // goes to the focused pane.
    //
    // -1 in either field means "not over one of those this frame".
    /**
     * @brief Records which pane and which docked sidebar the mouse is over this frame, for wheel hover targeting.
     * @param pane_id The leaf pane under the pointer, or -1 if none.
     * @param sidebar_id The docked sidebar panel under the pointer, or -1 if none.
     */
    void SetWheelHoverTarget(int pane_id, int sidebar_id) {
        wheel_hover_pane_id_ = pane_id;
        wheel_hover_sidebar_id_ = sidebar_id;
    }
    /**
     * @brief Returns the stable id of the active tab (Tab::id), exposed to Lua as mep.current_tab_id().
     * @return The active tab's id.
     */
    int ActiveTabId() const { return ActiveTab().id; }
    // Same as ActiveTabRoot()/ActivePaneId() but for tab `index`
    // specifically (0 <= index < TabCount(), unchecked -- same contract as
    // every other accessor here) rather than always the active tab --
    // agent_rpc.cpp's state.dump walks every open tab, not just the one
    // currently in view.
    /**
     * @brief Returns the split-tree root of the tab at the given index.
     * @param index The tab index to look up (0 <= index < TabCount(), unchecked).
     * @return A const pointer to that tab's root SplitNode.
     */
    const SplitNode *TabRoot(int index) const { return Tabs()[static_cast<size_t>(index)].root.get(); }
    /**
     * @brief Returns the id of the active pane in the tab at the given index.
     * @param index The tab index to look up (0 <= index < TabCount(), unchecked).
     * @return That tab's active pane id.
     */
    int TabActivePaneId(int index) const { return Tabs()[static_cast<size_t>(index)].active_pane_id; }
    // --- Workspaces: lifecycle (WORKSPACES_PLAN.md Phase 2) ---
    // Creates an in-memory workspace in the active project with one empty
    // tab and returns its id, or -1 (status message set) if `name` is
    // invalid/duplicate. `root` empty = the project root; `branch` is
    // display-only. Does not switch to it.
    int WorkspaceNew(const std::string &name, const std::string &root, const std::string &branch);
    // Activates workspace `id` (in whichever loaded project holds it),
    // chdir()s to its root (decision 4) and bumps WorkspaceChangeEpoch().
    bool WorkspaceSwitch(int id);
    void WorkspaceNext();
    void WorkspacePrevious();
    // Refuses for the primary workspace, and (unless `force`) for one with
    // modified buffers; otherwise kills its terminals, soft-deletes its
    // buffers and activates the nearest neighbour. Phase 6's git worktree
    // removal wraps this (WorkspaceRemove).
    bool WorkspaceDelete(int id, bool force);
    // `:projectclear[!]` / <leader>pc: empties workspace `id` back to the
    // single-tab / single-pane / fresh-empty-buffer shape MakeWorkspace
    // gives a brand-new one -- kills its terminals and soft-deletes its
    // buffers (ReleaseWorkspaceResources) -- so mep.project_default_layout
    // (main.cpp) can rebuild the legacy readme/tree/terminal startup
    // layout on it. Refuses (unless `force`) while it has modified buffers.
    bool WorkspaceReset(int id, bool force);
    bool WorkspaceRename(int id, const std::string &name);
    // User-facing `:wsnew` entry: on a git project spawns `git worktree
    // add` asynchronously and materialises the workspace on success
    // (Phase 6); otherwise WorkspaceNew + WorkspaceSwitch immediately.
    // `attach_existing`: `:wsnew!` -- attach to an existing branch of the
    // same name instead of creating one.
    void WorkspaceCreate(const std::string &name, bool attach_existing);
    // User-facing `:wsdelete[!] [name]` entry: git worktree removal (Phase
    // 6) followed by WorkspaceDelete. Empty `arg` = the active workspace.
    void WorkspaceRemove(const std::string &arg, bool force);
    // "name" or 1-based index string -> workspace id in the active
    // project, -1 if neither matches.
    int ResolveWorkspaceArg(const std::string &arg) const;
    // --- Git worktrees (WORKSPACES_PLAN.md Phase 6; native only) ---
    // Async `git rev-parse --show-toplevel` then `git worktree list
    // --porcelain` for project `project_id`: sets Project::is_git/
    // git_toplevel, the primary workspace's branch, and adopts every
    // worktree under the derived worktree directory as a workspace
    // (decision 7). Called from main() at startup and by ProjectLoad.
    void ProjectDetectGit(int project_id);
    // `:wsadopt <path-or-branch>`: turns a hand-made worktree (one not
    // under the derived directory) into a workspace.
    void WorkspaceAdopt(const std::string &path_or_branch);
    // `:wsprune`: `git worktree prune`, then drops every workspace whose
    // directory has vanished.
    void WorkspacePrune();
    // mep.opt.worktree_dir: where new worktrees go instead of
    // `<parent>/<repo>.worktrees` (see DeriveWorktreeDir).
    void SetWorktreeDirOverride(const std::string &dir) { worktree_dir_override_ = dir; }
    // mep.opt.restore_workspaces / --no-session (Phase 10).
    void SetRestoreWorkspaces(bool on) { restore_workspaces_ = on; }
    bool RestoreWorkspaces() const { return restore_workspaces_ && session_enabled_; }
    // mep.opt.restore_layouts: whether opening a project rebuilds each
    // workspace's saved panes (true) or lays it out fresh with the default
    // readme/tree/terminal layout (false, the default).
    void SetRestoreLayouts(bool on) { restore_layouts_ = on; }
    bool RestoreLayouts() const { return restore_layouts_; }
    // `--no-session`: neither restore nor write the per-project session
    // file (tests and throwaway runs must never touch the real data dir).
    void SetSessionPersistence(bool on) { session_enabled_ = on; }
    bool SessionPersistence() const { return session_enabled_; }
    const std::string &WorktreeDirOverride() const { return worktree_dir_override_; }
    // The project a workspace belongs to, or nullptr.
    Project *ProjectOfWorkspace(int workspace_id);
    const Project *ProjectOfWorkspace(int workspace_id) const;

    // --- Projects (WORKSPACES_PLAN.md Phase 9) ---
    // Loads `root` (canonicalised) as a project and makes it active: an
    // already-loaded root is just switched to. A fresh project gets a
    // primary "main" workspace, Phase 10's saved state (if any and
    // RestoreWorkspaces()), and Phase 6's async git detection. Returns the
    // project id, or -1 if `root` isn't a directory. `restored` (optional)
    // reports whether saved state or an existing load supplied the layout,
    // so mep.project_open can skip its readme/terminal default layout.
    int ProjectLoad(const std::string &root, bool *restored = nullptr);
    bool ProjectSwitch(int id);
    // Refuses for the last loaded project and (unless `force`) when any
    // of its workspaces has unsaved buffers; saves its state first.
    bool ProjectClose(int id, bool force);
    void ProjectNext();
    void ProjectPrevious();
    // "name", 1-based index string, or an absolute root -> project id; -1.
    int ResolveProjectArg(const std::string &arg) const;
    // `mep --project <dir>` / $MEP_PROJECT: re-roots the bootstrap project
    // (before any file is opened) instead of loading a second one.
    bool RerootInitialProject(const std::string &root);

    // --- Persistence (WORKSPACES_PLAN.md Phase 10) ---
    // Writes `MepDataDir()/workspaces/<slug>-<hash>.json` for the project.
    bool SaveWorkspaceState(int project_id);
    void SaveAllWorkspaceState();
    // Best-effort restore (decision 10) of the workspace list and, per
    // workspace, its saved layout: missing files are skipped with a one-line
    // summary, vanished worktrees pruned, malformed JSON ignored, and a
    // workspace whose saved layout won't rebuild is left with its fresh
    // empty tab for the default layout to fill (see RestoreWorkspaceLayout).
    // `keep_primary_tabs`: leave the primary workspace alone entirely
    // (`mep <file>` already put something there). `restore_layouts`:
    // false restores the workspace list only, leaving every workspace with
    // its fresh empty tab so the default readme/tree/terminal layout is
    // applied (project open does this unless mep.opt.restore_layouts);
    // `:wsrestore` always passes true.
    bool RestoreWorkspaceState(int project_id, bool keep_primary_tabs, bool restore_layouts = true);
    // Folds alone, out of the same session file RestoreWorkspaceState
    // reads -- for the startup that deliberately does *not* restore a
    // layout (a bare `mep file.txt`, which leaves the pristine bootstrap
    // workspace alone so the dashboard still shows). A fold belongs to a
    // buffer, not to a pane, so there is no reason for it to share the
    // layout's fate.
    /**
     * @brief Reapplies only the saved folds for a project, touching no layout, tabs or cursors.
     * @param project_id The project whose session file to read.
     * @return True if a session file was read.
     */
    bool RestoreFoldsOnly(int project_id);
    // Rebuilds one workspace's saved tabs from `wj` (one element of the
    // session file's `workspaces` array): the split tree with its share
    // ratios, each pane's file, its background buffer tabs, cursor and
    // scroll position, and its terminals -- the inverse of SplitStateJson.
    // Returns false, having changed nothing, when the saved shape doesn't
    // validate (ValidWorkspaceStateTabs), which is the caller's cue to fall
    // back to the default layout for this workspace. Leaves the workspace
    // active (filling panes has to); `missing_files` is incremented once
    // per saved path that no longer exists, for the caller's one-line
    // summary.
    bool RestoreWorkspaceLayout(int workspace_id, const Json &wj, int *missing_files);
    // Per-frame: saves 500 ms after the last structural change
    // (workspace/tab/pane/buffer-in-pane changes; cursor moves don't count).
    void TickWorkspacePersistence(double now);
    std::string WorkspaceStateFile(const Project &project) const;
    bool WorkspaceHasModifiedBuffers(int id) const;
    // True when SaveBuffer can never succeed for this buffer no matter the
    // path: a terminal (its "content" is a throwaway normal-mode snapshot
    // of the grid -- EnterTerminalNormalMode), a PDF viewer, or a plain
    // image viewer with no image-editor session. Such a buffer's
    // `modified` flag is unclearable by :w/:wa, so it must not count as
    // "unsaved work" anywhere that would otherwise block forever
    // (WorkspaceHasModifiedBuffers) or fail forever (WriteAllModified).
    bool BufferUnsavable(int buffer_id) const;
    // "name1, name2, ... (+N more)" over the buffers that make
    // WorkspaceHasModifiedBuffers(id) true -- so an E37 refusal can say
    // *which* buffers need saving instead of leaving the user to hunt for
    // a [+] marker. Empty string when there are none.
    std::string WorkspaceModifiedBufferNames(int id) const;
    // A relative buffer path resolved against the directory the buffer was
    // reached from (Buffer::base_dir), else against its own workspace root
    // when that workspace isn't the active one; absolute paths and buffers
    // with neither pass through.
    std::string ResolveBufferPath(const Buffer &buf, const std::string &path) const;
    // Bumped on every switch/create/delete/rename so Lua's
    // mep.on_workspace_changed can poll it (same idiom as
    // BufferChangeEpoch/mep.on_buffer_changed).
    int WorkspaceChangeEpoch() const { return workspace_change_epoch_; }

    // --- Project / workspace read access (WORKSPACES_PLAN.md) ---
    /** @brief Returns the active project (there is always at least one). */
    const Project &ActiveProject() const { return projects_[static_cast<size_t>(active_project_)]; }
    Project &MutableActiveProject() { return projects_[static_cast<size_t>(active_project_)]; }
    /** @brief Returns the active workspace of the active project. */
    const Workspace &ActiveWorkspace() const {
        const Project &p = ActiveProject();
        return p.workspaces[static_cast<size_t>(p.active_workspace)];
    }
    Workspace &MutableActiveWorkspace() {
        Project &p = MutableActiveProject();
        return p.workspaces[static_cast<size_t>(p.active_workspace)];
    }
    /** @brief Workspace with stable id `id` in any loaded project, or nullptr. */
    const Workspace *FindWorkspace(int id) const;
    Workspace *FindWorkspace(int id);
    /** @brief Workspace named `name` in the active project, or nullptr. */
    const Workspace *FindWorkspaceByName(const std::string &name) const;
    int WorkspaceCount() const { return static_cast<int>(ActiveProject().workspaces.size()); }
    int ActiveWorkspaceIndex() const { return ActiveProject().active_workspace; }
    int ProjectCount() const { return static_cast<int>(projects_.size()); }
    int ActiveProjectIndex() const { return active_project_; }
    const Project &ProjectAt(int index) const { return projects_[static_cast<size_t>(index)]; }
    const Project *FindProject(int id) const;
    Project *FindProject(int id);
    /** @brief The active workspace's root directory (decision 4: == process cwd). */
    const std::string &ActiveRoot() const { return ActiveWorkspace().root; }
    // Decision 3: a buffer is visible from the active workspace when it is
    // scoped to it or unscoped (-1: dashboard, scratch). The workspace-
    // scoped readers (:bnext, :ls, the picker, agent buffer.list) filter
    // on this; global ones (:wa, :qa guard) deliberately don't.
    bool BufferInActiveWorkspace(int buffer_id) const {
        if (buffer_id < 0 || buffer_id >= static_cast<int>(buffers_.size())) return false;
        const int ws = buffers_[static_cast<size_t>(buffer_id)].workspace_id;
        return ws == -1 || ws == ActiveWorkspace().id;
    }
    /**
     * @brief Returns the buffer with the given id.
     * @param buffer_id The buffer id to look up.
     * @return A const reference to that buffer.
     */
    const Buffer &GetBuffer(int buffer_id) const { return buffers_[static_cast<size_t>(buffer_id)]; }

    // --- Terminal panes (`:terminal`/`:term`, Part VI Phase 27+) ---
    // main.cpp's DrawPane checks this to render straight from the
    // session's VTerm grid instead of the (unused, empty) Buffer text a
    // terminal pane's buffer_id still nominally points at.
    /**
     * @brief Returns whether the given buffer id is backed by a live terminal session.
     * @param buffer_id The buffer id to check.
     * @return True if the buffer is a terminal pane.
     */
    bool IsTerminalBuffer(int buffer_id) const;
    /**
     * @brief Returns the terminal session for the given buffer id, if any.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the TerminalSession, or nullptr if the buffer isn't a terminal.
     */
    const TerminalSession *GetTerminal(int buffer_id) const;
    // Writes `text` into a real terminal buffer's own PTY (mep.terminal_write,
    // the "send this line to whichever :terminal pane I designated"
    // primitive a Lua-side vim-slime-style feature needs) -- false if
    // `buffer_id` isn't a live terminal (never one, or already exited).
    /**
     * @brief Writes text into a terminal buffer's underlying PTY.
     * @param buffer_id The terminal buffer id to write to.
     * @param text The text to send to the PTY.
     * @return True if the buffer is a live terminal and the write was sent, false otherwise.
     */
    bool WriteToTerminalBuffer(int buffer_id, const std::string &text);
    /**
     * @brief Pastes text into a terminal buffer's PTY the way a clipboard paste would.
     *
     * Newlines go as CR, and the text is wrapped in ESC[200~ ... ESC[201~ when
     * the child enabled bracketed paste, so a line editor (Python's REPL,
     * readline) takes it literally instead of as typed keys. No Enter is sent.
     * @param buffer_id The terminal buffer id to paste into.
     * @param text The text to paste.
     * @return -1 if the buffer isn't a live terminal, 1 if the paste was bracketed, 0 if sent raw.
     */
    int PasteToTerminalBuffer(int buffer_id, const std::string &text);
    // The run timer (term_run_timer.h): mep.terminal_run_timer starts one
    // when Run types a command into a terminal, PollTerminals samples the
    // PTY's foreground each frame to notice the command ending, and DrawPane
    // shows TerminalRunTimerText in the pane's corner.
    /**
     * @brief Starts timing a command that was just written to a terminal buffer.
     * @param buffer_id The terminal buffer the command went to.
     * @param label The command, quoted in the finish message.
     * @return False when the buffer isn't a live terminal or its foreground can't be observed (Windows, wasm).
     */
    bool TerminalRunTimerStart(int buffer_id, const std::string &label);
    /**
     * @brief Removes a terminal's run-timer readout, running or finished.
     * @param buffer_id The terminal buffer id.
     */
    void TerminalRunTimerClear(int buffer_id);
    /**
     * @brief The run-timer readout to draw over a terminal pane.
     * @param buffer_id The terminal buffer id.
     * @param running Set to whether the command is still running (as opposed to a finished total).
     * @return The elapsed or total time, or empty when there is nothing to show.
     */
    std::string TerminalRunTimerText(int buffer_id, bool *running) const;
    /**
     * @brief Whether any terminal has a run being timed, so the frame loop keeps the readout ticking.
     * @return True while at least one run timer is live.
     */
    bool TerminalRunTimerActive() const;
    /**
     * @brief Seconds since a terminal's timed run was started.
     * @param buffer_id The terminal buffer id.
     * @return The live elapsed time, or 0 when no run is being timed there.
     */
    double TerminalRunTimerElapsed(int buffer_id) const;
    // Called once per frame by DrawPane with the terminal pane's current
    // character-cell size; no-ops if unchanged since the last call
    // (cheap to call unconditionally rather than threading a "did this
    // pane's pixel size change" flag down from main.cpp).
    /**
     * @brief Resizes a terminal pane's PTY and VTerm grid to match its current character-cell size.
     * @param buffer_id The terminal buffer id to resize.
     * @param rows The new number of terminal rows.
     * @param cols The new number of terminal columns.
     */
    void ResizeTerminal(int buffer_id, int rows, int cols);
    // Called once per frame from main.cpp's main loop, alongside
    // JobManager::Instance().PollAll() -- pumps buffered output for any
    // wasm-backed terminal session (see TerminalSpawn) into its VTerm; a
    // no-op on native builds, which get this for free via JobManager's
    // own callback-driven PollAll instead.
    /**
     * @brief Pumps buffered output for wasm-backed terminal sessions into their VTerm state; a no-op on native builds.
     */
    void PollTerminals();
    // Called once per frame right after PollTerminals: a terminal whose
    // shell process has exited is a dead PTY that can neither take input
    // (every SendTerminalKey is guarded by !exited) nor produce more
    // output, so its pane just traps focus in Terminal mode over a corpse.
    // Close it the way a terminal-emulator window closes when its shell
    // exits; if it was the last listed buffer, quit mep entirely (the
    // ":terminal as your whole session, type `exit` to leave" flow).
    void ReapExitedTerminals();
    // True if some non-deleted, listed buffer other than `except` holds
    // real content the user would want to land on -- a filename, unsaved
    // edits, or any non-empty text. An empty, unnamed, unmodified scratch
    // buffer counts as nothing (it's what a fresh mep or `:terminal` leaves
    // behind), so a terminal that is the only real thing open can still be
    // recognized as "the whole session" when its shell exits.
    bool AnyOtherRealBuffer(int except) const;

    // --- Image-viewer panes (opened via LoadFile for a png/jpg/bmp/gif
    // path -- see IsImagePath in image_doc.h) ---
    // main.cpp's DrawPane checks this to render the decoded texture instead
    // of the (unused, empty) Buffer text an image pane's buffer_id still
    // nominally points at.
    /**
     * @brief Returns whether the given buffer id is backed by a decoded image.
     * @param buffer_id The buffer id to check.
     * @return True if the buffer is an image pane.
     */
    bool IsImageBuffer(int buffer_id) const;
    /**
     * @brief Returns the image session for the given buffer id, if any.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the ImageSession, or nullptr if the buffer isn't an image pane.
     */
    const ImageSession *GetImage(int buffer_id) const;
    // Called once per frame by DrawPane with the pane's current content
    // pixel size; also re-clamps pan_x/pan_y in case the pane shrank since
    // the last call (mirrors ResizeTerminal's per-frame-refresh pattern).
    /**
     * @brief Updates an image pane's viewport size and re-clamps its pan offset.
     * @param buffer_id The image buffer id to resize.
     * @param w The new viewport width in pixels.
     * @param h The new viewport height in pixels.
     */
    void ResizeImageViewport(int buffer_id, int w, int h);
    // Sets (or clears, passing 0) the Lua function refs DrawPane's image
    // branch (main.cpp) calls when its "<"/">" nav-header chips are clicked
    // -- see ImageSession::nav_prev_ref/nav_next_ref's own comment. Used by
    // the R language UI mode (kBuiltinLanguageUiR) to merge its figure
    // picker into the image viewer itself: every time it points the pane at
    // a different figure file (mep.open), it re-applies these two refs to
    // the (possibly new, since a different filename is a different buffer
    // id) buffer, since a fresh ImageSession starts with neither set.
    /**
     * @brief Sets an image buffer's nav-header click targets (0 = none).
     * @param buffer_id The image buffer id to configure.
     * @param prev_ref Lua registry ref called when "<" is clicked, or 0 for none.
     * @param next_ref Lua registry ref called when ">" is clicked, or 0 for none.
     */
    void SetImageNav(int buffer_id, int prev_ref, int next_ref);
    // mep.image_set_return(buffer_id, fn): fn() called on Shift+I whenever
    // `buffer_id` is the active image buffer -- see ImageSession::return_ref's
    // own comment. kBuiltinFileTree's image-viewer toggle is the first
    // caller: switches the pane back to the file-tree buffer it was opened
    // from. Same re-apply-on-every-reopen need as SetImageNav above.
    /**
     * @brief Sets an image buffer's Shift+I callback (0 = none).
     * @param buffer_id The image buffer id to configure.
     * @param ref Lua registry ref called on Shift+I, or 0 for none.
     */
    void SetImageReturn(int buffer_id, int ref);
    // Sets an image buffer's default theme_colors state -- see
    // ImageSession::theme_colors' own comment for why this is opt-in per
    // buffer rather than a global default the way PdfSession/HtmlSession's
    // own theme_colors already are. Same re-apply-on-every-reopen need as
    // SetImageNav just above: a fresh ImageSession (a different filename is
    // a different buffer id) always starts false, so a caller wanting its
    // images themed by default (kBuiltinLanguageUiR's merged Plot pane)
    // calls this again each time it points the pane at a new file.
    /**
     * @brief Sets an image buffer's default theme_colors state (whether it renders recolored to
     * match the editor's color scheme, Ctrl-R-toggleable from there same as a PDF/HTML pane).
     * @param buffer_id The image buffer id to configure.
     * @param theme_colors The state to set.
     */
    void SetImageTheme(int buffer_id, bool theme_colors);
    /**
     * @brief Gets an image buffer's current theme-colors state.
     * @param buffer_id The image buffer to inspect.
     * @param theme_colors Receives the state when the buffer is an image.
     * @return True if `buffer_id` is an image buffer, false otherwise.
     */
    bool GetImageTheme(int buffer_id, bool &theme_colors) const;
    // Thin public wrapper so main.cpp's click-region lambdas (DrawPane's
    // image nav header, same idiom as DrawSidebarPaneContent's own
    // widget-click dispatch) can invoke a stored Lua ref without touching
    // the private `lua_` member directly.
    /**
     * @brief Calls a Lua registry ref with no arguments (a no-op if `ref` is 0).
     * @param ref The Lua registry ref to call.
     */
    void CallLuaRef(int ref);

    // --- In-pane image editor, opened via :MepDraw or 'e' on a
    // focused Mode::Image pane. Mirrors the
    // Image-viewer block above's shape, plus layer/tool/undo state main.cpp's
    // toolbar, layers sidebar, and canvas mouse-drag handling call directly
    // (same "moved to public since a toolbar button calls it from outside
    // the class" reasoning as UndoOffice/RedoOffice above). ---
    /**
     * @brief Returns whether the image editor is the active view for the given buffer id.
     * @param buffer_id The buffer id to check.
     * @return True if an ImageEditorSession exists for this buffer and is currently active.
     */
    bool IsImageEditorActive(int buffer_id) const;
    /**
     * @brief Returns the image-editor session for the given buffer id, if any.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the ImageEditorSession, or nullptr if none exists.
     */
    const ImageEditorSession *GetImageEditor(int buffer_id) const;
    /**
     * @brief Returns a mutable pointer to the image-editor session for the given buffer id.
     * @param buffer_id The buffer id to look up.
     * @return A mutable pointer to the ImageEditorSession, or nullptr if none exists.
     */
    ImageEditorSession *GetImageEditorMutable(int buffer_id);
    /**
     * @brief Opens (or re-activates) the image editor over the current pane's image buffer.
     */
    void EnterImageEditor();
    /**
     * @brief Leaves the image editor, returning the current pane to the plain image viewer.
     */
    void ExitImageEditor();
    /**
     * @brief Updates an image-editor pane's viewport size and re-clamps its pan offset.
     * @param buffer_id The image-editor buffer id to resize.
     * @param w The new viewport width in pixels.
     * @param h The new viewport height in pixels.
     */
    void ResizeImageEditorViewport(int buffer_id, int w, int h);
    /**
     * @brief Applies a new zoom level to an image-editor session, re-anchored on the viewport center.
     * @param sess The session to update.
     * @param new_zoom The target zoom factor.
     */
    void ApplyImageEditorZoom(ImageEditorSession &sess, float new_zoom);
    /**
     * @brief Snapshots the current buffer_id's image-editor layers onto its undo stack, clearing redo.
     */
    void PushUndoImageEditor(int buffer_id);
    // Records a pixel or layer edit and invalidates the flattened composite.
    void ImageEditorMarkModified(ImageEditorSession &sess);
    /**
     * @brief Undoes the last image-editor edit for the given buffer id.
     * @param buffer_id The image-editor buffer id to undo.
     */
    void UndoImageEditor(int buffer_id);
    /**
     * @brief Redoes the last undone image-editor edit for the given buffer id.
     * @param buffer_id The image-editor buffer id to redo.
     */
    void RedoImageEditor(int buffer_id);
    /**
     * @brief Records a color as most-recently-used in an image-editor session's swatch strip.
     * @param sess The session to update.
     * @param color The color to move to the front of recent_colors.
     */
    void ImageEditorPushRecentColor(ImageEditorSession &sess, RgbaColor color);
    /**
     * @brief Paints a brush-sized stroke segment between two canvas points on the active layer,
     * interpolating so a fast drag leaves no gaps.
     * @param sess The session to paint into.
     * @param x0 Segment start x, in canvas pixels.
     * @param y0 Segment start y, in canvas pixels.
     * @param x1 Segment end x, in canvas pixels.
     * @param y1 Segment end y, in canvas pixels.
     */
    void ImageEditorStrokeTo(ImageEditorSession &sess, int x0, int y0, int x1, int y1);
    /**
     * @brief Commits a straight line between two canvas points onto the active layer.
     * @param sess The session to paint into.
     * @param x0 Line start x, in canvas pixels.
     * @param y0 Line start y, in canvas pixels.
     * @param x1 Line end x, in canvas pixels.
     * @param y1 Line end y, in canvas pixels.
     */
    void ImageEditorCommitLine(ImageEditorSession &sess, int x0, int y0, int x1, int y1);
    /**
     * @brief Commits an axis-aligned rectangle (outline or filled) onto the active layer.
     * @param sess The session to paint into.
     * @param x0 One corner's x, in canvas pixels.
     * @param y0 One corner's y, in canvas pixels.
     * @param x1 The opposite corner's x, in canvas pixels.
     * @param y1 The opposite corner's y, in canvas pixels.
     * @param filled Whether to fill the rectangle instead of just outlining it.
     */
    void ImageEditorCommitRect(ImageEditorSession &sess, int x0, int y0, int x1, int y1, bool filled);
    /**
     * @brief Commits an axis-aligned ellipse (outline or filled), bounded by the given box, onto
     * the active layer.
     * @param sess The session to paint into.
     * @param x0 One corner of the bounding box's x, in canvas pixels.
     * @param y0 One corner of the bounding box's y, in canvas pixels.
     * @param x1 The opposite corner's x, in canvas pixels.
     * @param y1 The opposite corner's y, in canvas pixels.
     * @param filled Whether to fill the ellipse instead of just outlining it.
     */
    void ImageEditorCommitEllipse(ImageEditorSession &sess, int x0, int y0, int x1, int y1, bool filled);
    /**
     * @brief Flood-fills the 4-connected region matching the clicked pixel's color on the active
     * layer with the primary color.
     * @param sess The session to paint into.
     * @param x Seed point x, in canvas pixels.
     * @param y Seed point y, in canvas pixels.
     */
    void ImageEditorFloodFill(ImageEditorSession &sess, int x, int y);
    /**
     * @brief Samples the composited (visible layers, opacity-blended) color at a canvas point into
     * the session's primary color.
     * @param sess The session to sample from.
     * @param x Sample point x, in canvas pixels.
     * @param y Sample point y, in canvas pixels.
     */
    void ImageEditorPickColor(ImageEditorSession &sess, int x, int y);
    /**
     * @brief Clears (to transparent) every pixel of the active layer inside the current selection;
     * no-op if there's no selection.
     * @param sess The session to clear pixels in.
     */
    void ImageEditorDeleteSelection(ImageEditorSession &sess);
    /**
     * @brief Moves the active layer's selected pixels (or the whole layer, if there's no selection)
     * by (dx, dy) canvas pixels: cuts them from their original position (leaving transparency
     * behind) and pastes them at the offset position, shifting the selection itself to match.
     * @param sess The session to move pixels in.
     * @param dx Horizontal offset, in canvas pixels.
     * @param dy Vertical offset, in canvas pixels.
     */
    void ImageEditorMoveSelection(ImageEditorSession &sess, int dx, int dy);
    /**
     * @brief Recomputes an image-editor session's flattened `composite` buffer from its visible
     * layers, if `dirty`; no-op otherwise.
     * @param sess The session to recomposite.
     */
    void ImageEditorComposite(ImageEditorSession &sess);
    /**
     * @brief Adds a new blank (fully transparent) layer above the active layer and selects it.
     * @param buffer_id The image-editor buffer id to modify.
     */
    void ImageEditorAddLayer(int buffer_id);
    /**
     * @brief Deletes the active layer (refusing to delete the last remaining one).
     * @param buffer_id The image-editor buffer id to modify.
     */
    void ImageEditorDeleteLayer(int buffer_id);
    /**
     * @brief Duplicates the active layer, inserting the copy directly above it and selecting it.
     * @param buffer_id The image-editor buffer id to modify.
     */
    void ImageEditorDuplicateLayer(int buffer_id);
    /**
     * @brief Moves the active layer one slot up or down in the stacking order.
     * @param buffer_id The image-editor buffer id to modify.
     * @param delta +1 to move toward the top (later composited), -1 toward the bottom.
     */
    void ImageEditorMoveLayer(int buffer_id, int delta);
    /**
     * @brief Flattens an image-editor session's visible layers and writes the result as a PNG.
     * @param sess The session to export.
     * @param path Destination file path.
     * @return True on success; false (with status_message_ set) on a write or encode failure.
     */
    bool SaveImageEditorPng(ImageEditorSession &sess, const std::string &path);
    /**
     * @brief Creates a brand-new image-editor buffer headlessly (no source image file needed),
     * seeded with a single opaque layer filled with `fill`, and focuses the current pane on it.
     * Mirrors NewModel3DScene's own "no pane/file required" shape (CHESS_SET_BENCHMARK_PLAN.md
     * Phase 4) -- unlike EnterImageEditor, which always seeds from an already-open ImageDoc.
     * @param width Canvas width in pixels; must be > 0.
     * @param height Canvas height in pixels; must be > 0.
     * @param fill The starting color for the base layer.
     * @return The new buffer id, or -1 if width/height is invalid.
     */
    int NewImageEditorBuffer(int width, int height, RgbaColor fill);
    /**
     * @brief Selects which layer subsequent paints/fills apply to.
     * @param buffer_id The image-editor buffer id to modify.
     * @param layer_index The layer index to make active.
     * @return True on success; false if the buffer or layer index doesn't exist.
     */
    bool ImageEditorSetActiveLayer(int buffer_id, int layer_index);
    /**
     * @brief Renames one layer.
     * @param buffer_id The image-editor buffer id to modify.
     * @param layer_index The layer index to rename.
     * @param name The new name.
     * @return True on success; false if the buffer or layer index doesn't exist.
     */
    bool ImageEditorRenameLayer(int buffer_id, int layer_index, const std::string &name);
    /**
     * @brief Overwrites one layer's pixels (e.g. with a procedurally-generated texture from
     * image_procgen.h), pushing one undo entry first. If a selection is active, only pixels
     * inside it are overwritten -- the rest of the layer is left untouched, matching every other
     * paint operation's own selection-respecting behavior.
     * @param buffer_id The image-editor buffer id to modify.
     * @param layer_index The layer to overwrite, or -1 for the currently active layer.
     * @param pixels Row-major RGBA8 pixels, must be exactly width*height*4 bytes.
     * @return True on success; false if the buffer/layer doesn't exist or `pixels` is the wrong size.
     */
    bool ImageEditorApplyPixels(int buffer_id, int layer_index, const std::vector<unsigned char> &pixels);
    /**
     * @brief Box-blurs one layer in place (via image_procgen.h's BoxBlur), respecting the active
     * selection the same way ImageEditorApplyPixels does.
     * @param buffer_id The image-editor buffer id to modify.
     * @param layer_index The layer to blur, or -1 for the currently active layer.
     * @param radius Blur radius in pixels; must be > 0.
     * @return True on success; false if the buffer/layer doesn't exist or radius <= 0.
     */
    bool ImageEditorBlurLayer(int buffer_id, int layer_index, int radius);
    /**
     * @brief Looks up an image-editor buffer by id and writes its flattened composite to a PNG
     * file, wrapping GetImageEditorMutable + SaveImageEditorPng for RPC callers that only have a
     * buffer id (not a live ImageEditorSession&).
     * @param buffer_id The image-editor buffer id to export.
     * @param path Destination file path.
     * @return True on success; false if the buffer doesn't exist or the write/encode failed.
     */
    bool ImageEditorExportPng(int buffer_id, const std::string &path);

    // --- In-pane 3D modeler (MODEL3D.md), opened directly by LoadFile for
    // a .obj/.gltf/.glb/.iqm/.vox/.m3d/.blend path (Editor::
    // OpenModel3DInPlace) -- unlike the image editor there's no separate
    // viewer mode to enter from, see Mode::Model3D's own comment. Mutators
    // below are public for the same reason ImageEditor's own are: main.cpp's
    // toolbar/menubar/Outliner/Inspector and the Lua/RPC bindings
    // (lua_env.cpp's l_model_*, agent_rpc.cpp's model.* methods) all call
    // them directly. ---
    /**
     * @brief Returns whether the given buffer id is backed by a 3D-modeler scene.
     * @param buffer_id The buffer id to check.
     * @return True if a Model3DSession exists for this buffer.
     */
    bool IsModel3DBuffer(int buffer_id) const;
    /** @brief Whether a buffer holds a 2D sketch (plans/CAD_FEM_PLAN.md Part D.5). */
    bool IsCadSketchBuffer(int buffer_id) const;
    bool IsCadBuffer(int buffer_id) const;
    bool IsViewerBuffer(int buffer_id) const;
    /**
     * @brief Returns the 3D-modeler session for the given buffer id, if any.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the Model3DSession, or nullptr if none exists.
     */
    const Model3DSession *GetModel3D(int buffer_id) const;
    /**
     * @brief Returns a mutable pointer to the 3D-modeler session for the given buffer id.
     * @param buffer_id The buffer id to look up.
     * @return A mutable pointer to the Model3DSession, or nullptr if none exists.
     */
    Model3DSession *GetModel3DMutable(int buffer_id);
    /**
     * @brief Creates a fresh, empty 3D-modeler buffer (no source file) and switches the current
     * pane to it, landing in Mode::Model3D -- the "build from scratch" entry point (LoadFile's
     * import branch always requires an existing, successfully-parsed file, which a blank scene by
     * definition doesn't have).
     * @return The new buffer's id.
     */
    int NewModel3DScene();
    /**
     * @brief Updates a 3D-modeler pane's viewport size (for aspect ratio and screen-space picking).
     * @param buffer_id The 3D-modeler buffer id to resize.
     * @param w The new viewport width in pixels.
     * @param h The new viewport height in pixels.
     */
    // --- The 2D sketcher (plans/CAD_FEM_PLAN.md Part D) ----------------
    //
    // This block is the whole of Part D.5's API. Mode::CadSketch's key
    // handling, the mep.sketch_* Lua functions and the sketch.* agent-RPC
    // methods all call exactly these and nothing else, which is what the
    // plan means by building the interactive tool on the D.1-D.4 surface
    // with no logic of its own: a script and a keystroke take the same
    // path, so a sketch built either way is the same sketch.
    //
    // Every one that changes geometry re-solves and refreshes the
    // session's diagnosis and profiles, so a caller never has to remember
    // to. Ids are the sketch's own (cad_sketch.h), stable for the
    // session's lifetime.

    /** @brief Opens a new, empty sketch in the current pane. @return Its buffer id. */
    // --- Part F.5: the CAD part pane ------------------------------------
    //
    // The same rule as the sketcher below: every one of these is the only
    // way the pane changes anything, so the keys, the `mep.cad_*` Lua
    // functions and the `cad.*` agent-RPC methods all go through exactly
    // this surface and none of them can do something the others cannot.
    void HandleCadInput();
    void HandleViewerInput();
    int NewCad();
    const CadSession *GetCad(int buffer_id) const;
    /** @brief Mutable overload of GetCad. */
    CadSession *GetCadMutable(int buffer_id);
    void ResizeCadViewport(int buffer_id, int w, int h);

    // --- The viewer (plans/CAD_FEM_PLAN.md Part L) -----------------------
    std::string ViewerScriptArgument(const std::string &args) const;
    int NewViewer();
    const ViewerSession *GetViewer(int buffer_id) const;
    ViewerSession *GetViewerMutable(int buffer_id);
    void ResizeViewerViewport(int buffer_id, int w, int h);
    // Every camera move is one of these, and the mouse, the keyboard and
    // a script all go through them -- the rule Part F.5 set and Part L.1
    // keeps.
    void ViewerOrbit(int buffer_id, float yaw_delta, float pitch_delta);
    void ViewerZoom(int buffer_id, float factor);
    void ViewerPan(int buffer_id, float dx, float dy);
    void ViewerFrameAll(int buffer_id);
    // Time. Setting it runs the script's on_frame callback, which is
    // what makes the slider mean anything.
    void ViewerSetTimeRange(int buffer_id, double from, double to);
    void ViewerSetTime(int buffer_id, double time);
    void ViewerPlay(int buffer_id, bool playing);
    // Advances a playing viewer. Called once a frame from the draw loop.
    void ViewerTick(int buffer_id, double seconds);
    // The script.
    void ViewerBindScript(int buffer_id, const std::string &path);
    bool ViewerRunScript(int buffer_id);
    // Every viewer bound to this path, so saving the file can rebuild
    // them. Returns how many were run.
    int ViewerScriptSaved(const std::string &path);
    // Scene building, which the Lua and RPC surfaces both call.
    void ViewerClear(int buffer_id);
    view::Scene *ViewerScene(int buffer_id);
    void ViewerSceneChanged(int buffer_id);
    std::string ViewerSummary(int buffer_id) const;
    int ViewerRunningBuffer() const { return viewer_running_; }
    // Opens a .mepcad, .step/.stp or .iges/.igs in the current pane.
    bool OpenCadInPlace(const std::string &path);
    bool SaveCad(int buffer_id, const std::string &path);
    // Replays the tree and re-tessellates. Returns false if any feature
    // failed; the failures are in the session's `failed_features` and the
    // message in `message`, because a tree that stops dead at the first
    // failure is far more annoying than one that says which broke.
    bool CadRebuild(int buffer_id);
    // Adds a sketch feature holding the given sketch buffer's geometry,
    // which is how the sketcher and this pane meet.
    int CadAddSketchFrom(int buffer_id, int sketch_buffer_id, const std::string &name);
    int CadAddExtrude(int buffer_id, int sketch_feature, double distance, const std::string &combine,
                      const std::string &name);
    int CadAddRevolve(int buffer_id, int sketch_feature, int axis_entity, double angle,
                      const std::string &combine, const std::string &name);
    bool CadSetFeatureNumber(int buffer_id, int feature, const std::string &field, double value);
    bool CadSuppressFeature(int buffer_id, int feature, bool suppressed);
    bool CadRemoveFeature(int buffer_id, int feature);
    bool CadSelectFeature(int buffer_id, int feature);
    // Writes the current body out. `format` is one of step, stl, obj,
    // gltf, svg (a drawing view) or mepcad.
    bool CadExport(int buffer_id, const std::string &format, const std::string &path);
    void CadSetView(int buffer_id, const std::string &view);
    void CadOrbit(int buffer_id, float yaw_delta, float pitch_delta);
    void CadZoom(int buffer_id, float factor);
    // Slides the camera's target across the screen plane. `dx` and `dy`
    // are fractions of the viewport, not world units, because a pan is a
    // gesture on the screen and the world distance it corresponds to
    // depends on how far away the camera is -- which is the whole reason
    // this is a method rather than a field the caller writes.
    void CadPan(int buffer_id, float dx, float dy);
    void CadFrameAll(int buffer_id);
    // A one-line summary for the status line and for a script asking what
    // is in the pane.
    std::string CadSummary(int buffer_id) const;

    int NewCadSketch();
    /** @brief The sketch session for a buffer, or null if it is not a sketch buffer. */
    const CadSketchSession *GetCadSketch(int buffer_id) const;
    /** @brief Mutable overload of GetCadSketch. */
    CadSketchSession *GetCadSketchMutable(int buffer_id);
    /** @brief Records the pane's pixel size, for fit-to-view and hit testing. */
    void ResizeCadSketchViewport(int buffer_id, int w, int h);

    /** @brief Adds a free point. @return Its id, or -1 if not a sketch buffer. */
    int CadSketchAddPoint(int buffer_id, double x, double y, bool fixed);
    /** @brief Adds a line between two new points. @return The line's id, or -1. */
    int CadSketchAddLine(int buffer_id, double x0, double y0, double x1, double y1, bool construction);
    /** @brief Adds a line between two existing points. @return The line's id, or -1. */
    int CadSketchAddLineFromPoints(int buffer_id, int start_point, int end_point, bool construction);
    /** @brief Adds an arc about a centre, through a start and an end point. @return Its id, or -1. */
    int CadSketchAddArc(int buffer_id, double cx, double cy, double sx, double sy, double ex, double ey,
                        bool ccw, bool construction);
    /** @brief Adds a circle. @return Its id, or -1. */
    int CadSketchAddCircle(int buffer_id, double cx, double cy, double radius, bool construction);
    /** @brief Adds an ellipse. @return Its id, or -1. */
    int CadSketchAddEllipse(int buffer_id, double cx, double cy, double major, double minor, double rotation,
                            bool construction);
    /**
     * @brief Adds four lines and the constraints that make them a rectangle.
     *
     * Not sugar: a rectangle drawn as four loose lines is four lines, and
     * the user then has to apply eight constraints by hand to get what
     * they already drew. @return The ids of the four lines, or empty.
     */
    std::vector<int> CadSketchAddRectangle(int buffer_id, double x0, double y0, double x1, double y1,
                                           bool construction);

    /**
     * @brief Applies a constraint by name (see cad_sketch.h's ConstraintKindName).
     * @return The constraint's id, or -1 if the name or the arguments do not fit.
     */
    int CadSketchConstrain(int buffer_id, const std::string &kind, const std::vector<int> &points,
                           const std::vector<int> &entities, double value);
    /** @brief Removes a constraint and re-solves. */
    bool CadSketchRemoveConstraint(int buffer_id, int constraint_id);
    /** @brief Deletes an entity and any point only it used. */
    bool CadSketchDeleteEntity(int buffer_id, int entity_id);
    /** @brief Moves a point outright, without solving -- used while placing geometry. */
    bool CadSketchSetPoint(int buffer_id, int point_id, double x, double y);
    /** @brief Anchors or releases a point. */
    bool CadSketchSetPointFixed(int buffer_id, int point_id, bool fixed);
    /** @brief Marks an entity as construction geometry, or stops. */
    bool CadSketchSetConstruction(int buffer_id, int entity_id, bool construction);
    /** @brief Changes a dimensional constraint's value and re-solves. */
    bool CadSketchSetConstraintValue(int buffer_id, int constraint_id, double value);
    /** @brief Re-solves and refreshes the diagnosis and profiles. @return False if it could not be evaluated. */
    bool CadSketchSolve(int buffer_id);
    /**
     * @brief Drags a point toward a target, honouring the constraints.
     *
     * Moves along the sketch's free directions rather than pinning the
     * point, so a drag the constraints cannot follow exactly still gets
     * as far as it can -- see cad_constraint.h's DragPoint.
     */
    bool CadSketchDragPoint(int buffer_id, int point_id, double x, double y);
    /**
     * @brief Replaces the selection.
     *
     * Exposed rather than left to the mouse because a constraint is
     * applied to whatever is selected, and a script that can draw but
     * cannot select can only ever use the whole-sketch calls. It is also
     * what makes the keyboard flow testable without guessing pixels.
     * @return False if any id names geometry that is not there.
     */
    bool CadSketchSelect(int buffer_id, const std::vector<int> &points, const std::vector<int> &entities);
    /** @brief The current selection. */
    void CadSketchGetSelection(int buffer_id, std::vector<int> *points, std::vector<int> *entities) const;
    /** @brief The point or entity nearest a sketch-space position, within `radius`. */
    int CadSketchPick(int buffer_id, double x, double y, double radius, bool *is_point) const;
    /** @brief Centres and scales the view on the sketch's own extent. */
    void CadSketchFitView(int buffer_id);

    void ResizeModel3DViewport(int buffer_id, int w, int h);
    /**
     * @brief Snapshots the current buffer_id's scene onto its undo stack, clearing redo.
     * @param buffer_id The 3D-modeler buffer id to snapshot.
     */
    void PushUndoModel3D(int buffer_id);
    /**
     * @brief Undoes the last 3D-modeler edit for the given buffer id.
     * @param buffer_id The 3D-modeler buffer id to undo.
     */
    void UndoModel3D(int buffer_id);
    /**
     * @brief Redoes the last undone 3D-modeler edit for the given buffer id.
     * @param buffer_id The 3D-modeler buffer id to redo.
     */
    void RedoModel3D(int buffer_id);
    /**
     * @brief Adds a procedurally generated primitive object to the scene, pushing undo first.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param kind Which primitive to generate.
     * @return The new object's id, or -1 if buffer_id isn't a 3D-modeler buffer or kind is invalid.
     */
    int Model3DAddPrimitive(int buffer_id, PrimitiveKind kind);
    /**
     * @brief Adds a lathed/revolved object to the scene, pushing undo first (CHESS_SET_BENCHMARK_PLAN.md
     * Phase 2 -- the primitive missing for turned shapes like chess pieces).
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param profile Radius/height points (at least 2), revolved around the Y axis.
     * @param segments Angular divisions (must be >= 3).
     * @param cap_top Whether to fan-triangulate the top ring closed (a no-op if it's already a point).
     * @param cap_bottom Whether to fan-triangulate the bottom ring closed (same no-op case).
     * @return The new object's id, or -1 if buffer_id isn't a 3D-modeler buffer or the profile/segments
     * are invalid.
     */
    int Model3DAddLathe(int buffer_id, const std::vector<Vec2f> &profile, int segments, bool cap_top,
                         bool cap_bottom);
    /**
     * @brief Adds an object built from an arbitrary hand-authored vertex/triangle list, pushing undo
     * first (CHESS_SET_BENCHMARK_PLAN.md Phase 8 -- the escape hatch for geometry no primitive/lathe
     * combination can produce, e.g. a knight's asymmetric horse-head silhouette).
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param positions One entry per vertex.
     * @param indices Flat triangle list, 3 indices per triangle, each an index into `positions`.
     * @param name Object/mesh name shown in the Outliner.
     * @param texcoords Optional flat UV list, 2 floats/vertex; omit (empty) for a solid-color object.
     * @return The new object's id, or -1 if buffer_id isn't a 3D-modeler buffer or the mesh data is
     * invalid (empty, index count not a multiple of 3, an out-of-range index, or texcoords present
     * but not exactly 2 floats per vertex).
     */
    int Model3DAddCustomMesh(int buffer_id, const std::vector<Vec3f> &positions, const std::vector<unsigned int> &indices,
                              const std::string &name, const std::vector<float> &texcoords = {});
    /**
     * @brief Deletes an object from the scene, pushing undo first.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id to delete.
     * @param cascade If false (the default), direct children are un-parented (kept, `parent` set to
     * -1) rather than deleted -- the safer default when the caller only asked to remove one object. If
     * true, every transitive descendant (Scene::Descendants) is deleted too, a real "delete group and
     * everything in it."
     * @return True if the object existed and was deleted.
     */
    bool Model3DDeleteObject(int buffer_id, int object_id, bool cascade = false);
    /**
     * @brief Duplicates an object (same mesh, transform, and material) with a new id, pushing undo
     * first.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id to duplicate.
     * @param cascade If false (the default), only object_id itself is duplicated -- any children keep
     * pointing at the *original*, not the copy (matching how duplicating a non-group object has always
     * worked). If true, every transitive descendant (Scene::Descendants) is duplicated too, with the
     * copies re-parented to mirror the original hierarchy under the new copy of object_id -- a real
     * "duplicate this group and everything in it."
     * @return The new (top-level) object's id, or -1 if object_id doesn't exist.
     */
    int Model3DDuplicateObject(int buffer_id, int object_id, bool cascade = false);
    /**
     * @brief Sets an object's position/rotation/scale, pushing undo first. Each `has_*` flag gates
     * whether that field is applied, so a caller can update just one of the three.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id to update.
     * @param has_position Whether to apply `position`.
     * @param position New position, in scene units.
     * @param has_rotation Whether to apply `rotation_deg`.
     * @param rotation_deg New Euler XYZ rotation, in degrees.
     * @param has_scale Whether to apply `scale`.
     * @param scale New per-axis scale factors.
     * @return True if the object existed.
     */
    bool Model3DSetTransform(int buffer_id, int object_id, bool has_position, Vec3f position, bool has_rotation, Vec3f rotation_deg,
                              bool has_scale, Vec3f scale);
    /**
     * @brief Sets an object's base color and (optionally) basic-PBR roughness/metallic scalars,
     * pushing undo first.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id to update.
     * @param color New base color (0..1 floats).
     * @param has_roughness Whether `roughness` should be applied (false leaves the object's current
     * value untouched, same has_/value pairing convention as Model3DSetTransform's own params).
     * @param roughness New roughness scalar, clamped to [0,1] (CHESS_SET_BENCHMARK_PLAN.md Phase 1);
     * ignored unless `has_roughness`.
     * @param has_metallic Whether `metallic` should be applied.
     * @param metallic New metallic scalar, clamped to [0,1]; ignored unless `has_metallic`.
     * @return True if the object existed.
     */
    bool Model3DSetMaterial(int buffer_id, int object_id, RgbaColorF color, bool has_roughness = false,
                             float roughness = 0.0f, bool has_metallic = false, float metallic = 0.0f);
    /**
     * @brief Adds a light to a scene (MULTILIGHT_ANIMATION_PLAN.md Part A), pushing undo first.
     * Defaults match Light's own defaults (white, intensity 1, the Directional default direction
     * matching the renderer's old single hardcoded key light).
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param type Directional or Point.
     * @return The new light's id, or -1 if `buffer_id` isn't a 3D-modeler buffer.
     */
    int Model3DAddLight(int buffer_id, LightType type);
    /**
     * @brief Updates a light, applying only the fields `params` marks as set, pushing undo first.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param light_id The light id to update.
     * @param params Which fields to change and their new values.
     * @return True if the light existed.
     */
    bool Model3DSetLight(int buffer_id, int light_id, const Model3DLightParams &params);
    /**
     * @brief Removes a light from a scene, pushing undo first.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param light_id The light id to remove.
     * @return True if the light existed.
     */
    bool Model3DDeleteLight(int buffer_id, int light_id);
    /**
     * @brief Sets (or clears) one of an object's texture slots, pushing undo first. Loads `path` via
     * LoadTextureIntoScene (a pure CPU image decode, no GL context needed) and appends it to the
     * scene's texture list -- an existing Scene::textures entry is never reused/deduplicated even if
     * the same path was already loaded once. The albedo slot (the default `kind`) is sampled and then
     * tinted by the object's own Model3DSetMaterial color, matching the renderer's default shading
     * (texelColor * colDiffuse * lighting) and glTF's own baseColorTexture + baseColorFactor
     * semantics; the other 3 slots (CHESS_SET_BENCHMARK_PLAN.md Phase 1) feed the basic-PBR shading
     * terms instead (see kMeshFragmentSrc, backend_native_renderer3d.cpp).
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id to update.
     * @param path Path to an image file (PNG/JPG/BMP/...), or empty to clear the current texture in
     * that slot (falls back to the flat `color`/`roughness`/`metallic` scalar).
     * @param kind Which texture slot to set -- albedo/normal/roughness/metallic.
     * @return True if the object existed and (for a non-empty path) the image loaded successfully.
     */
    bool Model3DSetTexture(int buffer_id, int object_id, const std::string &path,
                            TextureMapKind kind = TextureMapKind::Albedo);
    /**
     * @brief Renames an object, pushing undo first.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id to rename.
     * @param name New display name.
     * @return True if the object existed.
     */
    bool Model3DRenameObject(int buffer_id, int object_id, const std::string &name);
    /**
     * @brief Toggles an object's visibility, pushing undo first.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id to update.
     * @param visible New visibility state.
     * @return True if the object existed.
     */
    bool Model3DSetVisible(int buffer_id, int object_id, bool visible);
    /**
     * @brief Replaces the current selection, silently dropping any id that doesn't exist. Not an
     * undoable edit (selection isn't part of the saved scene).
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_ids The object ids to select, in order.
     */
    void Model3DSetSelection(int buffer_id, const std::vector<int> &object_ids);
    /**
     * @brief Updates the orbit camera, applying only the fields `params` marks as set. Not an
     * undoable edit.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param params Which camera fields to change and their new values.
     */
    void Model3DSetCamera(int buffer_id, const Model3DCameraParams &params);
    /**
     * @brief Adds (or replaces, if one already exists at the same `time`) a camera keyframe,
     * keeping `camera_keyframes` sorted by time. Not an undoable edit -- animation state is cheap
     * to regenerate, unlike geometry.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param kf The keyframe to insert.
     */
    void Model3DAnimAddCameraKeyframe(int buffer_id, const Model3DSession::CameraKeyframe &kf);
    /**
     * @brief Removes every camera keyframe, turning the session back into an unanimated camera.
     * @param buffer_id The 3D-modeler buffer id to modify.
     */
    void Model3DAnimClearCamera(int buffer_id);
    /**
     * @brief Replaces any existing camera keyframes with an evenly-spaced full orbit around
     * `target`: yaw sweeps from `start_yaw` through `start_yaw + revolutions * 360` over
     * `duration` seconds at constant `pitch`/`distance`/`fov`.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param target Orbit center.
     * @param distance Orbit radius (camera distance from `target`).
     * @param pitch Constant camera pitch, in degrees.
     * @param fov Constant camera field of view, in degrees.
     * @param duration Total animation length, in seconds. Clamped to a small positive minimum.
     * @param start_yaw Starting yaw, in degrees.
     * @param revolutions Number of full 360-degree sweeps over `duration` (1 = "once around").
     */
    void Model3DAnimOrbitCamera(int buffer_id, Vec3f target, float distance, float pitch, float fov, float duration,
                                 float start_yaw = 0.0f, float revolutions = 1.0f);
    /**
     * @brief Samples `camera_keyframes` at `time` (linear interpolation between the bracketing
     * pair, clamped to the first/last keyframe outside that range) and writes the result into the
     * session's live camera_target/yaw/pitch/distance/fov, for preview/scrubbing. No-op if the
     * session has no keyframes.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param time Time to sample, in seconds.
     */
    void Model3DAnimSetCameraTime(int buffer_id, float time);
    /**
     * @brief Adds (or replaces, if one already exists at the same `time`) a keyframe on one
     * object's animation track, keeping it sorted by time. Not an undoable edit, mirroring
     * Model3DAnimAddCameraKeyframe's own choice.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object to animate. No-op if it doesn't exist in the scene.
     * @param kf The keyframe to insert.
     */
    void Model3DAnimAddObjectKeyframe(int buffer_id, int object_id, const Model3DSession::ObjectKeyframe &kf);
    /**
     * @brief Removes every keyframe from one object's animation track, turning it back into an
     * unanimated object.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object whose track to clear.
     */
    void Model3DAnimClearObjectKeyframes(int buffer_id, int object_id);
    /**
     * @brief Samples one object's animation track at `time` and writes the result into that
     * object's live position/rotation_deg/scale, for preview/scrubbing -- not undoable. Scrubbing
     * therefore changes what a `model.save` mid-scrub would capture, the same tradeoff camera
     * animation already has, just newly visible here since (unlike the camera) object transforms
     * are normally saved content. No-op if `object_id` has no keyframe track.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object to preview.
     * @param time Time to sample, in seconds.
     */
    void Model3DAnimSetObjectTime(int buffer_id, int object_id, float time);
    /**
     * @brief Convenience wrapper mirroring Model3DAnimOrbitCamera's role for objects: replaces the
     * object's keyframes with a simple two-keyframe linear move from `from` to `to` over `duration`
     * seconds (position only -- rotation/scale hold the object's current values throughout).
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object to move.
     * @param from Starting position (keyframe at t=0).
     * @param to Ending position (keyframe at t=duration).
     * @param duration Total move length, in seconds. Clamped to a small positive minimum.
     */
    void Model3DAnimMoveObject(int buffer_id, int object_id, Vec3f from, Vec3f to, float duration);
    /**
     * @brief Serializes a 3D-modeler session's scene as glTF and writes it to `path`.
     * @param sess The session to export.
     * @param path Destination file path.
     * @return True on success; false (with status_message_ set) on a write failure.
     */
    bool SaveModel3DFile(Model3DSession &sess, const std::string &path);
    /**
     * @brief Sets the grid/wireframe view toggles, applying only the fields given. Not an undoable
     * edit (view state isn't part of the saved scene) -- exposes what was previously only reachable
     * by clicking the tool sidebar's Grid/Wireframe buttons.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param has_show_grid Whether to apply `show_grid`.
     * @param show_grid New grid-visibility state.
     * @param has_wireframe Whether to apply `wireframe`.
     * @param wireframe New wireframe-rendering state.
     * @param has_show_textures Whether to apply `show_textures`.
     * @param show_textures New "sample each object's own texture maps" state (false falls back to
     * plain per-object colors, "Toggle Textures").
     * @param has_unlit Whether to apply `unlit`.
     * @param unlit New "skip lighting, output raw color" state ("Toggle Lighting").
     */
    void Model3DSetView(int buffer_id, bool has_show_grid, bool show_grid, bool has_wireframe, bool wireframe, bool has_snap,
                         bool snap, bool has_show_textures, bool show_textures, bool has_unlit, bool unlit);
    /**
     * @brief Reframes the orbit camera (target + distance) to fit the whole scene's true world
     * bounds (position/rotation/scale all accounted for) -- yaw/pitch are left as they are. Not an
     * undoable edit.
     * @param buffer_id The 3D-modeler buffer id to modify.
     */
    void Model3DFrameAll(int buffer_id);
    /**
     * @brief Applies a batch of per-object transform updates in one call, pushing one undo entry
     * per object updated (same granularity as calling Model3DSetTransform in a loop) -- added so an
     * agent positioning many objects doesn't need one round-trip per object.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param updates One update per object to touch; entries naming a nonexistent object_id are
     * silently skipped.
     * @return The number of updates actually applied.
     */
    int Model3DSetTransformsBatch(int buffer_id, const std::vector<Model3DTransformUpdate> &updates);
    /**
     * @brief Applies a batch of per-object material updates in one call. Same batching/undo
     * granularity as Model3DSetTransformsBatch.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param updates One color update per object to touch; entries naming a nonexistent object_id
     * are silently skipped.
     * @return The number of updates actually applied.
     */
    int Model3DSetMaterialsBatch(int buffer_id, const std::vector<Model3DMaterialUpdate> &updates);
    /**
     * @brief Deletes a batch of objects in one call. Same undo granularity as calling
     * Model3DDeleteObject in a loop (one entry per object actually deleted).
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_ids Object ids to delete; ids that don't exist are silently skipped.
     * @return The number of objects actually deleted.
     */
    int Model3DDeleteObjectsBatch(int buffer_id, const std::vector<int> &object_ids, bool cascade = false);
    /**
     * @brief Duplicates an object with its position mirrored across the given world axis through
     * the origin (and, for a simple single-axis rotation, its own rotation reflected to match --
     * see the .cpp for the exact Euler-angle caveat). Pushes undo once.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id to mirror.
     * @param axis Which axis to mirror across: 'x', 'y', or 'z'.
     * @return The new object's id, or -1 if object_id doesn't exist or axis is invalid.
     */
    int Model3DDuplicateMirrored(int buffer_id, int object_id, char axis);
    /**
     * @brief Duplicates an object `count - 1` times in an evenly-spaced ring around the given axis
     * (through the origin), rotating both each copy's position and its own rotation about that axis
     * by the same step angle -- e.g. 4 copies of an object offset from the origin on the X axis,
     * arrayed around Y, lands one at each 90-degree step, each still facing outward the same way
     * the original did. Pushes one undo entry per copy created (same granularity as calling
     * Model3DDuplicateObject in a loop).
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id to array (kept as-is; not counted in `count`).
     * @param count Total number of copies to create (not including the original).
     * @param axis Which axis to array around: 'x', 'y', or 'z'.
     * @return The new objects' ids, in order; empty if object_id doesn't exist, axis is invalid, or
     * count < 1.
     */
    std::vector<int> Model3DRadialArray(int buffer_id, int object_id, int count, char axis);
    /**
     * @brief Creates a new empty group node (no mesh -- Object3D::mesh_index -1, invisible in the
     * viewport) and parents every object in `object_ids` under it, pushing one undo entry (the group
     * creation) plus one more per reparented object -- same granularity as Model3DSetTransformsBatch's
     * own per-entry undo. The group's own position is the centroid of the objects being grouped, so
     * its on-screen gizmo/Outliner presence sits somewhere sensible rather than always at the origin.
     * Object3D::parent is purely an organizational/group-move link (Outliner nesting, and Move
     * gizmo/free-drag cascading to descendants) -- it is never composed into a child's own transform
     * matrix, so grouping an object does not change how it renders.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_ids The objects to group (already-grouped or nonexistent ids are skipped).
     * @return The new group object's id, or -1 if buffer_id isn't a 3D-modeler buffer or object_ids is
     * empty/contains no valid objects.
     */
    int Model3DGroupObjects(int buffer_id, const std::vector<int> &object_ids);
    /**
     * @brief Sets (or clears) one object's parent, pushing undo first.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id to reparent.
     * @param parent_id The new parent's object id, or -1 to clear (un-parent).
     * @return False (no-op) if object_id doesn't exist, parent_id is neither -1 nor an existing
     * object, parent_id == object_id, or parent_id is already a descendant of object_id (which would
     * create a cycle).
     */
    bool Model3DSetParent(int buffer_id, int object_id, int parent_id);
    /**
     * @brief Sets one vertex's local-space position on an object's mesh, pushing undo first.
     * Calls Scene::EnsureUniqueMesh first, so editing one instance of a mesh shared by several
     * objects (a radial array, a mirrored duplicate, a multi-object import) never deforms the
     * others -- the object is transparently given its own private copy of the mesh the first time
     * any of its vertices are edited.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to edit.
     * @param vertex_index Which vertex, in vertex units (not a raw float offset) -- must be in
     * [0, vertex_count) for the object's own mesh.
     * @param local_position The new local-space (pre-object-transform) position.
     * @return False (no-op) if object_id doesn't exist, has no mesh, or vertex_index is out of range.
     */
    bool Model3DSetVertexPosition(int buffer_id, int object_id, int vertex_index, Vec3f local_position);
    /**
     * @brief Deletes the given vertices (and every triangle referencing any of them -- see
     * MeshData::RemoveVertices) from an object's mesh, pushing undo first. Calls
     * Scene::EnsureUniqueMesh first, same sharing-safety as Model3DSetVertexPosition.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to edit.
     * @param vertex_indices Which vertices to remove, in vertex units. Out-of-range/duplicate entries
     * are harmless no-ops.
     * @return False (no-op, no undo pushed) if object_id doesn't exist or has no mesh; true otherwise,
     * even if `vertex_indices` ends up removing nothing (e.g. all out of range).
     */
    bool Model3DDeleteVertices(int buffer_id, int object_id, const std::vector<int> &vertex_indices);
    /**
     * @brief Welds the given vertices (see MeshData::MergeVertices) of an object's mesh into a single
     * vertex at their averaged position/normal/texcoord, dropping any triangle that becomes degenerate
     * as a result. Pushes undo first. Calls Scene::EnsureUniqueMesh first, same sharing-safety as
     * Model3DSetVertexPosition.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to edit.
     * @param vertex_indices Which vertices to merge together, in vertex units. Out-of-range/duplicate
     * entries are harmless no-ops; fewer than 2 distinct valid entries is a no-op (nothing to merge).
     * @return False (no-op, no undo pushed) if object_id doesn't exist or has no mesh; true otherwise,
     * even if `vertex_indices` doesn't resolve to at least 2 distinct valid vertices to merge.
     */
    bool Model3DMergeVertices(int buffer_id, int object_id, const std::vector<int> &vertex_indices);
    /**
     * @brief Recomputes an object's mesh's per-vertex normals from its current triangle geometry (see
     * MeshData::RecalculateNormals -- a "smooth" recalculation, averaging every adjacent triangle's own
     * normal). Pushes undo first. Calls Scene::EnsureUniqueMesh first, same sharing-safety as
     * Model3DSetVertexPosition. Has zero visible effect on this app's own rendering (raylib's default
     * shaders never reference vertex normals) -- exists purely to fix up normals left stale by vertex
     * edits (move/delete/merge) for tools that actually read them on export, e.g. Blender.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to recalculate.
     * @return False (no-op, no undo pushed) if object_id doesn't exist or has no mesh; true otherwise.
     */
    bool Model3DRecalculateNormals(int buffer_id, int object_id);
    /**
     * @brief Centroid-subdivides every triangle of an object's mesh whose all 3 corners are in
     * `vertex_indices` (see MeshData::SubdivideFaces). Pushes undo first. Calls Scene::EnsureUniqueMesh
     * first, same sharing-safety as Model3DSetVertexPosition.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to edit.
     * @param vertex_indices Vertices whose fully-covered triangles should be subdivided, in vertex units.
     * @return The newly-created centroid vertex indices (empty if object_id doesn't exist, has no mesh,
     * or no triangle was fully covered).
     */
    std::vector<int> Model3DSubdivideFaces(int buffer_id, int object_id, const std::vector<int> &vertex_indices);
    /**
     * @brief Extrudes the face formed by every triangle of an object's mesh whose all 3 corners are in
     * `vertex_indices`, by `distance` along that face's own geometrically-derived normal (see
     * MeshData::ExtrudeFaces for the full boundary-wall/connectivity behavior). Pushes undo first. Calls
     * Scene::EnsureUniqueMesh first, same sharing-safety as Model3DSetVertexPosition.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to edit.
     * @param vertex_indices Vertices whose fully-covered triangles form the face to extrude.
     * @param distance How far to extrude along the face's own normal (negative pushes inward).
     * @return The new "cap" vertex indices (empty if object_id doesn't exist, has no mesh, no triangle
     * was fully covered, or the selected face was degenerate).
     */
    std::vector<int> Model3DExtrudeFaces(int buffer_id, int object_id, const std::vector<int> &vertex_indices,
                                          float distance);
    /**
     * @brief Dissolves one vertex of an object's mesh -- removes it and patches the surrounding faces
     * back together where possible, falling back to a plain hole-leaving removal otherwise (see
     * MeshData::DissolveVertex for exactly when each path is taken). Pushes undo first. Calls
     * Scene::EnsureUniqueMesh first, same sharing-safety as Model3DSetVertexPosition.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to edit.
     * @param vertex_index Which vertex to dissolve, in vertex units.
     * @return False (no-op, no undo pushed) if object_id doesn't exist, has no mesh, or vertex_index is
     * out of range; true otherwise.
     */
    bool Model3DDissolveVertex(int buffer_id, int object_id, int vertex_index);
    /**
     * @brief Insets the face formed by every triangle of an object's mesh whose all 3 corners are in
     * `vertex_indices` -- every vertex the face uses is duplicated and moved toward the face group's own
     * centroid by `amount` (see MeshData::InsetFaces for the full boundary-wall behavior, shared with
     * Model3DExtrudeFaces). Pushes undo first. Calls Scene::EnsureUniqueMesh first, same sharing-safety
     * as Model3DSetVertexPosition.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to edit.
     * @param vertex_indices Vertices whose fully-covered triangles form the face to inset.
     * @param amount Fraction toward the centroid, clamped to [0,1] -- 0 is a degenerate zero-width
     * inset, 1 fully collapses the new cap onto the centroid.
     * @return The new cap vertex indices (empty if object_id doesn't exist, has no mesh, or no triangle
     * was fully covered).
     */
    std::vector<int> Model3DInsetFaces(int buffer_id, int object_id, const std::vector<int> &vertex_indices,
                                        float amount);
    /**
     * @brief Appends one new, isolated vertex to an object's mesh (see MeshData::AddVertex) -- no
     * triangle references it, so it won't render until connected via Model3DMakeFace or similar. Pushes
     * undo first. Calls Scene::EnsureUniqueMesh first, same sharing-safety as Model3DSetVertexPosition.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to add a vertex to.
     * @param local_position The new vertex's local-space (pre-object-transform) position.
     * @return The new vertex's index (in vertex units), or -1 if object_id doesn't exist or has no mesh.
     */
    int Model3DAddVertex(int buffer_id, int object_id, Vec3f local_position);
    /**
     * @brief Creates new triangle(s) of an object's mesh connecting existing vertices (see
     * MeshData::MakeFace) -- fan-triangulated from the first of `vertex_indices`. Pushes undo first.
     * Calls Scene::EnsureUniqueMesh first, same sharing-safety as Model3DSetVertexPosition.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to add a face to.
     * @param vertex_indices Vertices to connect, in the order to fan-triangulate from the first one.
     * @return False (no-op, no undo pushed) if object_id doesn't exist, has no mesh, or fewer than 3
     * distinct valid vertices remain after filtering; true otherwise.
     */
    bool Model3DMakeFace(int buffer_id, int object_id, const std::vector<int> &vertex_indices);
    /**
     * @brief Automatically welds every group of an object's mesh's vertices whose positions are all
     * mutually within `threshold` of each other (see MeshData::MergeByDistance -- Blender's own "Merge
     * by Distance"/"Remove Doubles"). Pushes undo first. Calls Scene::EnsureUniqueMesh first, same
     * sharing-safety as Model3DSetVertexPosition.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to weld.
     * @param threshold Max distance between two vertices for them to be welded, clamped to >= 0 (0
     * welds only exact/bit-identical position duplicates).
     * @return How many vertices were removed (0 if object_id doesn't exist, has no mesh, or nothing was
     * within threshold of anything else -- these aren't distinguishable from the return value alone).
     */
    int Model3DMergeByDistance(int buffer_id, int object_id, float threshold);
    /**
     * @brief Reverses every triangle's winding and negates every vertex normal of an object's mesh (see
     * MeshData::FlipNormals) -- the fix for geometry that renders inside-out. Pushes undo first. Calls
     * Scene::EnsureUniqueMesh first, same sharing-safety as Model3DSetVertexPosition.
     * @param buffer_id The 3D-modeler buffer id to modify.
     * @param object_id The object id whose mesh to flip.
     * @return False (no-op, no undo pushed) if object_id doesn't exist or has no mesh; true otherwise.
     */
    bool Model3DFlipNormals(int buffer_id, int object_id);
    /**
     * @brief Assigns a fresh scene_generation value to a session, without pushing undo or touching
     * anything else -- for main.cpp's interactive vertex drag, which (like the object gizmo drag)
     * mutates mesh data directly every frame rather than going through Model3DSetVertexPosition's own
     * per-call undo push, but still needs the GPU mesh cache to know the content changed each frame so
     * the drag is visible live (see Model3DSession::scene_generation's own comment).
     * @param buffer_id The 3D-modeler buffer id to bump.
     */
    void Model3DBumpSceneGeneration(int buffer_id);

    // --- PDF-viewer panes (opened via LoadFile for a .pdf path -- see
    // IsPdfPath in pdf_doc.h). Mirrors the Image-viewer block above; see
    // PdfSession's own comment for why it additionally owns a re-renderable
    // raster buffer instead of a fixed decode. ---
    /**
     * @brief Returns whether the given buffer id is backed by a PDF document.
     * @param buffer_id The buffer id to check.
     * @return True if the buffer is a PDF pane.
     */
    bool IsPdfBuffer(int buffer_id) const;
    // PDF view state (page/scroll/zoom/rasters) is PER PANE, keyed by pane
    // id -- so the same PDF opened in two windows scrolls/zooms to
    // different pages independently. GetPdf/GetPdfMutable look a session up
    // by *pane* id (not buffer id); the shared per-buffer document +
    // annotation-edit state lives in PdfBufferState (PdfBufferFor), so
    // annotations stay in sync across every pane viewing the same file.
    /**
     * @brief Returns the PDF session for the given pane id, if that pane is showing a PDF.
     * @param pane_id The pane id to look up.
     * @return A const pointer to the PdfSession, or nullptr if the pane isn't a PDF pane.
     */
    const PdfSession *GetPdf(int pane_id) const;
    // Mutable accessor (used by main.cpp's PDF pane to drive click-drag
    // text selection state, whose geometry is only known at draw time).
    PdfSession *GetPdfMutable(int pane_id);
    // The pane's current selection (the keyboard `v` one, else a
    // finished mouse drag) as readable text, and the 0-based page it is
    // on -- empty/-1 when nothing is selected. Public because
    // mep.pdf_selection hands both to Lua; see the definition
    // (editor.cpp) for which of the two selection sources wins.
    /**
     * @brief Returns the PDF pane's current selection as readable text, or "" when nothing is selected.
     */
    std::string PdfSelectionText(const PdfSession &sess) const;
    /**
     * @brief Returns the 0-based page the PDF pane's current selection is on, or -1 when nothing is selected.
     */
    int PdfSelectionPage(const PdfSession &sess) const;
    /**
     * @brief Copies the focused PDF pane's selection (what `y` does there); false when the pane isn't a PDF.
     */
    bool PdfYankCurrentSelection();
    /** @brief The passage Ask/Discuss/Claude act on: the live selection, else the highlight under the mouse or caret.
     *
     * Public for the same reason PdfSelectionText is: mep.pdf_selection hands the result to Lua, which is how
     * the :MepPdfAsk / :MepPdfDiscuss / :MepPdfClaude commands reach it. Both those commands and the K/A/C
     * keys resolve their passage through this one function on purpose -- the two surfaces disagreeing about
     * which passage is "the" passage is exactly the confusion this feature has already caused once.
     *
     * The highlight fallback exists because turning a selection into a highlight CONSUMES it
     * (PdfAnnotLeaderAction's `h` clears sel_quads and visual_active both), so "highlight a passage, then ask
     * about it" -- the obvious reading order -- used to find nothing selected and refuse. A highlight is the
     * most explicit statement of "this passage is the interesting one" a reader can make, which makes it
     * exactly the right thing to fall back to.
     *
     * Three sources, in descending order of how specifically the reader pointed at the passage:
     *   1. the live selection -- what they just made, and the most precise;
     *   2. the highlight under the mouse, else the one the caret sits inside;
     *   3. the NEWEST highlight on the page currently displayed.
     * Step 3 exists because steps 1 and 2 both need something positional: in a plain PDF pane there is no
     * caret at all, and the mouse is usually nowhere near the text, so highlighting a passage and then
     * pressing K found nothing even though the reader had just said exactly which passage they meant.
     *  @param sess The PDF pane.
     *  @param text Receives the passage.
     *  @param page Receives its 0-based page, or -1 when unknown.
     *  @param source If non-null, receives a short phrase naming which of the three sources was used --
     *         reported to the user so an answer about an unexpected passage is traceable rather than
     *         mysterious. Untouched when this returns false.
     *  @return False when there is no selection and no usable highlight (the caller reports that). */
    bool PdfAskPassage(PdfSession &sess, std::string *text, int *page, std::string *source = nullptr);
    // Lazily creates (or re-creates, if the pane now shows a different PDF)
    // this pane's PdfSession -- aliasing the shared per-buffer PdfDoc +
    // annotation state -- and returns it, or nullptr if buffer_id isn't a
    // PDF buffer. This is how a *second* pane opened on an already-loaded
    // PDF gets its own independent view state. Called from the draw/input
    // entry points before a pane's PdfSession is first used.
    PdfSession *EnsurePdfSession(int pane_id, int buffer_id);
    // The shared per-buffer PDF state (document + unsaved annotation edits),
    // keyed by buffer id -- the parts every pane viewing this PDF agrees on.
    PdfBufferState *PdfBufferFor(int buffer_id);
    const PdfBufferState *PdfBufferFor(int buffer_id) const;
    // Any live PdfSession for `buffer_id` (preferring the active pane's), or
    // nullptr -- for buffer-level Lua queries (outline / current page) that
    // don't name a specific pane.
    PdfSession *AnyPdfSessionForBuffer(int buffer_id);
    void PdfCaretPlaceAtDevice(int pane_id, int page, double dx, double dy);  // click-to-place the caret (called from main.cpp)
    // Where the annotate-mode caret is, for scripts and tests: the page,
    // its row and column in reading order, the glyph's point-space box,
    // and where that box sits on screen relative to the viewport's top
    // (so 0 <= screen_top and screen_bottom <= viewport_h means in view).
    struct PdfCaretReport {
        int page = -1, row = -1, col = -1, rows = 0;
        double left = 0, top = 0, right = 0, bottom = 0;  // point space, y up
        double screen_top = 0, screen_bottom = 0;         // px below the viewport's top edge
        double scroll_y = 0;                               // the anchor page's own scroll offset, px
        int viewport_h = 0;
        std::string text;  // the glyph under the caret
    };
    // The focused PDF pane's caret, or false when it has none (not a PDF
    // pane, not in annotate mode, or a page with no text).
    bool PdfCaretState(PdfCaretReport *out);
    // Applies one annotate-mode caret key to the focused PDF pane exactly
    // as typing it would: h/l/j/k/w/b/e/0/$ motions, g (gg) and G, and v.
    // False (and nothing done) outside annotate mode or for any other key.
    bool PdfCaretKey(int cp);
    // Highlight-colour palette accessors + setters (used by annotate mode,
    // the leader menu, `:pdfcolor`, and main.cpp's status label). The
    // active colour is per-session.
    int PdfHighlightColorCount() const;
    const char *PdfHighlightColorName(int index) const;
    void SetPdfHighlightColor(int index);
    bool SetPdfHighlightColorByName(const std::string &name);
    // LaTeX-in-notes: async tex->PNG render results, keyed by a hash of the
    // note text. main.cpp's margin-note drawing requests a render (marking
    // the key present with an empty value) and polls PdfNoteLatexPng each
    // frame; the mep.pdf_note_latex_done Lua binding fills in the PNG path
    // when the async job finishes. See kBuiltinPdfAnnot / mep_org_latex_render.
    void SetPdfNoteLatexPng(const std::string &key, const std::string &png);
    bool PdfNoteLatexRequested(const std::string &key) const;
    std::string PdfNoteLatexPng(const std::string &key) const;
    // Jumps `buffer_id`'s own PdfSession to `page` (clamped to the valid
    // page range), resetting vertical scroll to that page's top -- the
    // exact same effect as HandlePdfInput's own local `goto_page` lambda
    // (G/gg/PageDown/PageUp), extracted into a real method so the
    // Structure sidebar's PDF-outline click-to-jump (mep.pdf_goto_page,
    // lua_env.cpp) has something to call: those keys only ever run
    // in-place inside HandlePdfInput itself, with no standalone
    // "jump this session to page N" entry point until now. A no-op if
    // `buffer_id` isn't a PDF pane or has no pages.
    /**
     * @brief Jumps every pane viewing a PDF buffer to a given page.
     * @param buffer_id The PDF-backed buffer id to navigate.
     * @param page Target 0-based page index (clamped to the valid range).
     *
     * Buffer-scoped: moves ALL panes showing this document (the outline
     * sidebar's click-to-jump has no single pane in mind). Use
     * GotoPdfPagePane to move just one pane (`:N`, a link click).
     */
    void GotoPdfPage(int buffer_id, int page);
    // The `/` picker (mep.pdf_search, kBuiltinPickerSources): every
    // occurrence of `query` in buffer_id's PDF, kept on its PdfBufferState
    // as find_matches; nullptr if buffer_id isn't a PDF.
    const std::vector<PdfTextMatch> *PdfFind(int buffer_id, const std::string &query);
    // Accepting a result: find_matches become the pane's search, and it
    // jumps to match `index` (0-based), so n/p go on from there.
    void PdfGotoMatch(int buffer_id, int index);
    // Drops the pane's search and its highlights (Esc).
    void ClearPdfSearch(PdfSession &sess);
    // Jumps a single pane's PDF view to `page` (clamped), leaving sibling
    // panes on the same document where they were -- `:N` and in-document
    // link clicks, which act on the pane they were issued in.
    void GotoPdfPagePane(int pane_id, int page);
    // Pure geometry clamp only (mirrors ResizeImageViewport): re-clamps
    // pan_x against the anchor page's on-screen width. Never triggers a
    // re-render itself -- that's EnsurePdfPagesRastered's job, called
    // separately (every frame from DrawPane, after this). Keeping the
    // resize call side-effect-free avoids thrashing re-renders before
    // HandlePdfInput's own zoom-band logic has settled.
    /**
     * @brief Updates a PDF pane's viewport size and re-clamps its horizontal pan, without triggering a re-render.
     * @param pane_id The PDF pane id to resize.
     * @param w The new viewport width in pixels.
     * @param h The new viewport height in pixels.
     */
    void ResizePdfViewport(int pane_id, int w, int h);
    /**
     * @brief Sizes a PDF pane's current page to fit it whole (the `=` key), scrolled to that page's top-left.
     * @param sess The pane's PDF session; a no-op until its viewport size is known.
     */
    void FitPdfPage(PdfSession &sess);
    /**
     * @brief Fits the page of every pane showing `buffer_id`, now or, for one not yet drawn, once it knows its size.
     * @param buffer_id A PDF buffer (anything else is ignored).
     */
    void RequestPdfFitPage(int buffer_id);
    // Renders whichever of {page-1, page, page+1} aren't already cached at
    // the current rendered_scale (clearing the whole cache first if
    // rendered_scale changed since the last call), and evicts everything
    // outside that window. Called once per frame from DrawPane, before
    // reading pdfs_[...].rasters to draw -- cheap on a cache hit (the
    // common case), so safe to call unconditionally every frame rather
    // than only on state-change edges.
    /**
     * @brief Ensures the anchor page and its immediate neighbors are rasterized at the current scale, evicting the rest.
     * @param pane_id The PDF pane id to update.
     */
    void EnsurePdfPagesRastered(int pane_id);

    // --- Video-playback panes (opened via LoadFile for a `.mov` path
    // written by mov::WriteMovFile -- see ANIMATION_VIDEO_PLAN.md Phase
    // 5; IsMovPath, mov_container.h). Mirrors the Image-viewer block
    // above for the buffer-identity plumbing, and EnsurePdfPagesRastered
    // above for the windowed lazy-decode shape. ---
    /**
     * @brief Returns whether the given buffer id is backed by a video.
     * @param buffer_id The buffer id to check.
     * @return True if the buffer is a video pane.
     */
    bool IsVideoBuffer(int buffer_id) const;
    /**
     * @brief Returns the mutable video session for the given buffer id, if any -- mutable because
     * DrawPane's own scrub-bar/play-pause click handling (main.cpp) mutates it directly, the same
     * way Model3DSession's viewport-drag handling does.
     * @param buffer_id The buffer id to look up.
     * @return A pointer to the VideoSession, or nullptr if the buffer isn't a video pane.
     */
    VideoSession *GetVideoMutable(int buffer_id);
    // Mirrors OpenImageInPlace/OpenPdfInPlace's dedup-by-filename shape,
    // but (like OpenModel3DInPlace) reads the file itself via
    // mov::OpenMovFile rather than LoadFile pre-reading it into a
    // bytes-bridge -- mov::OpenMovFile is deliberately lazy (it never
    // reads `mdat`, see its own comment), so pre-reading the whole file
    // here would defeat that.
    void OpenVideoInPlace(const std::string &path);
    // Advances current_frame from elapsed wallclock time while playing
    // (see VideoSession::play_started_wall_time's own comment), decodes
    // whichever frames in a small window around current_frame aren't
    // already cached (mov::ReadMovFrameJpeg + jpeg::Decode), and evicts
    // anything outside that window. Called once per frame from DrawPane,
    // before reading video_sessions_[...].frames to draw -- same
    // "cheap on a cache hit, safe to call unconditionally" shape as
    // EnsurePdfPagesRastered.
    /**
     * @brief Advances playback and ensures nearby frames are decoded, evicting the rest.
     * @param buffer_id The video buffer id to update.
     */
    void EnsureVideoFramesDecoded(int buffer_id);
    // Space toggles play/pause; Left/Right step one frame (pausing first
    // if playing, like scrubbing in any ordinary video player); ':' and
    // the leader key are forwarded, matching Mode::Image/Pdf. See
    // Mode::Video's own comment.
    void HandleVideoInput();

    // --- Music-player panes (opened via the :music command). Mirrors the
    // Video block above for the buffer-identity plumbing; playback drives the
    // gfx audio facade (gfx::PlaySound etc.) with PCM decoded by
    // DecodeAudioFile (music_decode.h). ---
    /** @brief True if the buffer is a music-player pane. */
    bool IsMusicBuffer(int buffer_id) const;
    /** @brief Mutable music session for a buffer id (DrawMusicPane mutates it directly), or nullptr. */
    MusicSession *GetMusicMutable(int buffer_id);
    // Resolves `root` (an explicit path, else $MEP_MUSIC_DIR, else ~/Music),
    // creates an empty buffer, builds the MusicSession browsing that root in
    // place, and points the current pane at it -- mirrors OpenVideoInPlace.
    void OpenMusicInPlace(const std::string &root);
    // j/k move the list cursor; Enter/l drills into a folder or plays a song;
    // Backspace/h goes up a level (clamped at root); Space play/pause; n/p
    // next/prev; +/- volume; ':' and leader forwarded. Mirrors HandleVideoInput.
    void HandleMusicInput();
    // Reloads sess.entries from `dir` (directories first, then songs by
    // supported extension, each alpha) and resets the selection.
    void MusicLoadDir(MusicSession &sess, const std::string &dir);
    // Decodes `path` and starts playback, building `playlist` from the songs
    // in that file's own directory so next/prev/auto-advance work. Sets the
    // now-playing title/album/artist from the folder names.
    void MusicPlaySong(MusicSession &sess, const std::string &path);
    void MusicTogglePlay(MusicSession &sess);
    void MusicNext(MusicSession &sess);
    void MusicPrev(MusicSession &sess);
    void MusicSetVolume(MusicSession &sess, float volume);
    // Called each frame the pane is drawn: if a track finished on its own,
    // auto-advance to the next song in the playlist (stopping at album end).
    void MusicPollPlayback(int buffer_id);

    // --- YouTube-player panes (the :youtube command / tab-bar button).
    // Mirrors the Music block above for the buffer-identity plumbing;
    // see YoutubeSession for the async pipeline. ---
    bool IsYoutubeBuffer(int buffer_id) const;
    // The name a buffer that is not a document goes by in the chrome --
    // "YT" for the player's own buffer -- or "" for one that has no such
    // name and keeps its ordinary filename / [Scratch] / [No Name] label.
    // The player's buffer holds no text and is never saved, so without
    // this the status line and the pane's tab strip both call it
    // "[No Name]"; answering it in one place is what keeps those two (and
    // the pane-drag label) from disagreeing. The terminal's own richer
    // "[Terminal] <live title>" label (BufferLabelForLua, DrawPane's
    // header) predates this and stays where it is.
    std::string SpecialBufferName(int buffer_id) const;
    YoutubeSession *GetYoutubeMutable(int buffer_id);
    // Id of the (single) YouTube buffer in the active workspace, or -1.
    int YoutubeBufferId() const;
    // Opens the player in the current pane (reusing the workspace's
    // existing player buffer if there is one). `arg` is optional: a
    // watch URL / video id plays it, anything else is searched.
    void OpenYoutubeInPlace(const std::string &arg);
    // The tab-bar button / :MepYoutube / <leader>yt: hides the player if
    // one is on screen -- playback carries on unseen (YoutubePollOffscreen
    // keeps feeding it) -- else brings it (back) up in a vertical split
    // beside the current pane. Stopping is `q`/`x` in the pane or :bd.
    void ToggleYoutube();
    void HandleYoutubeInput();
    void YoutubeSearch(YoutubeSession &sess, const std::string &query);
    void YoutubePlayUrl(YoutubeSession &sess, const std::string &url, int result_index);
    void YoutubePlayResult(YoutubeSession &sess, int index);
    void YoutubeNext(YoutubeSession &sess);
    void YoutubePrev(YoutubeSession &sess);
    // Notification for the track that just took over -- the auto-advance
    // at the end of a video, and n/p. The player is routinely hidden and
    // playing in the background (ToggleYoutube), where the status-bar
    // now-playing pill says *what* is on but nothing announces a change
    // of its own. Info level, so by default it only reaches the history;
    // `toast` forces a toast with the track's thumbnail and channel
    // (NotifyOptions) -- the auto-advance uses it, since nothing the user
    // did caused that change, while n/p already have the user's attention.
    void YoutubeNotifyTrack(const YoutubeSession &sess, bool toast = false);
    void YoutubeStepTo(YoutubeSession &sess, int index);
    // Asks the next endpoint what follows the playing video (fills
    // YoutubeSession::up_next), then fetches the pick's thumbnail.
    void YoutubeFetchUpNext(YoutubeSession &sess);
    void YoutubeFetchUpNextThumb(YoutubeSession &sess);
    // Plays up_next[0] (YouTube's autoplay pick); false when there is no
    // list yet (the fetch failed or is still in flight).
    bool YoutubeAutoplayNext(YoutubeSession &sess);
    void YoutubeTogglePause(YoutubeSession &sess);
    void YoutubeSeekTo(YoutubeSession &sess, double sec);
    void YoutubeSeekBy(YoutubeSession &sess, double delta);
    void YoutubeSetVolume(YoutubeSession &sess, float volume);
    void YoutubeToggleMute(YoutubeSession &sess);
    // Kills the decoders (and the resolve, if any), closes the audio
    // stream, keeps the result list.
    void YoutubeStop(YoutubeSession &sess);
    void YoutubePromptSearch(YoutubeSession &sess);
    void YoutubePromptOpen(YoutubeSession &sess);
    // Once per frame from DrawYoutubePane: feeds the audio device, picks
    // the video frame that is due by the clock, detects end-of-stream
    // (auto-advancing through the result list).
    void YoutubePoll(int buffer_id);
    // Once per frame from the main loop: YoutubePoll for every player that
    // no pane in the active tab is drawing (hidden by ToggleYoutube, or
    // left in another tab), so a video keeps playing while out of sight.
    void YoutubePollOffscreen();

    // --- Videos drawn inside documents (mepml \video(path); see
    // InlineVideo). DrawPane reads the clip's frame and state through
    // InlineVideoFor and acts on its controls through the toggle/seek
    // calls; InlineVideosTick, once per frame from the main loop, keeps
    // every playing clip moving whether or not a pane draws it. ---
    /** @brief The clip at `path` (resolved), opened on first use or after the file changed; never null. */
    InlineVideo *InlineVideoFor(const std::string &path);
    /** @brief Play when paused or ended (from the start again), pause when playing. */
    void InlineVideoToggle(InlineVideo &v);
    /** @brief Moves to `sec` (clamped to the clip), keeping whether it plays. */
    void InlineVideoSeek(InlineVideo &v, double sec);
    /** @brief Advances the clip's clock and takes the frame (and audio) it has reached. */
    void InlineVideoPoll(InlineVideo &v);
    /** @brief Polls every clip that is playing or still fetching its poster. */
    void InlineVideosTick();
    /** @brief Forgets the clip at `path` (a run rewrote the file): the next draw reopens it. */
    void InlineVideoInvalidate(const std::string &path);
    /** @brief Plays or pauses the clip on (or nearest, within a few rows of) the cursor's row: the
     * keyboard's way to the picture's click (:MepmlVideoToggle). False when no clip is near. */
    bool MepmlVideoToggleAtCursor();
    /** @brief Once per frame: a video whose block holds the current pane's cursor shows its source
     * (its row leaves org_image_rows, and it pauses); the others are drawn. */
    void MepmlVideoRevealTick();
    // Duration of the loaded video in seconds (0 if unknown/live).
    double YoutubeDuration(const YoutubeSession &sess) const;

private:
    void YoutubeStartDecoders(YoutubeSession &sess, double start_sec);
    void YoutubeStartResolve(YoutubeSession &sess);
    void YoutubeFetchNextThumb(YoutubeSession &sess);
    double YoutubeClock(YoutubeSession &sess);
    void YoutubeTeardown(YoutubeSession &sess);

public:
    // --- Email (:Mail and friends; editor_mail.cpp, mail.h, mail_net.h).
    // The mail pane is an ordinary read-only text buffer (Vim motions all
    // work); its single-key commands go through TryBufferKeyHook, Enter
    // through MailActivate. One per workspace, like the YouTube player. ---
    bool IsMailBuffer(int buffer_id) const;
    // `:Mail [account] [folder]` -- opens (or re-shows) the mail pane in
    // the current pane; with no accounts yet it starts :MailSetup.
    void OpenMailInPlace(const std::string &args);
    // OpenMailInPlace's second half, once saved secrets are readable.
    void OpenMailNow(const std::string &args);
    // `:MailLog` -- opens mail/mail.log (setup and sign-in steps, errors).
    void MailShowLog();
    // `:MailLock` -- forgets every password/token held in memory and locks
    // the encrypted vault (the next mail action asks for its passphrase).
    void MailLock();
    // `:MailSetup` -- prompts for an address (provider presets fill the
    // servers in), a name and an app password, saves the account, stores
    // the password in the OS keychain and tests the connection.
    // With `args` "google"/"gmail" or "microsoft"/"outlook" it goes straight
    // to that provider's browser sign-in.
    void MailSetup(const std::string &args = "");
    // `:MailSignIn [account]` -- (re)does an account's browser sign-in
    // (Gmail/Outlook OAuth2): after a revoked or expired token, or to
    // move a password account over to it.
    void MailSignIn(const std::string &args);
    // `:MailCompose [to]` -- a new draft from the current account.
    void MailComposeCommand(const std::string &args);
    // `:MailSend` -- sends the draft in the current buffer, after a y/n
    // question unless `no_confirm` (`:MailSend!`).
    void MailSendCurrent(bool no_confirm = false);
    // `:MailAttach [path]` -- adds an Attach: line to the current draft.
    void MailAttach(const std::string &path);
    // `:MailDiscard` -- deletes the current draft and returns to the mail pane.
    void MailDiscard();
    // Once per frame from the main loop: periodic refresh of visible lists.
    void MailTick();
    // :bd of a mail buffer -- stops its jobs and drops its state.
    void MailTeardown(int buffer_id);
    // The mail pane's header line (folder, account, counts, progress);
    // empty for any other buffer.
    std::string MailPaneTitle(int buffer_id) const;
    // Enter in a mail buffer (Normal mode); true when handled.
    bool MailActivate();
    // A plain Normal-mode key in a mail buffer (`count` = any pending
    // count, 0 for none); true when it was a mail command and is consumed.
    bool MailHandleKey(int cp, int count);
    /**
     * @brief A key typed while a mail message shows as rendered HTML (an html pane): the mail
     * pane's own message keys (q, J/K, r, dd, v, i...) are handled here; anything else (j/k
     * scrolling, gg/G, :) is left to the html pane.
     * @return True when the key was the mail pane's -- the html view may be gone after it.
     */
    bool MailHtmlKey(int cp);
    /**
     * @brief A link clicked in a mail message's HTML: web links open in the system browser
     * (never in-pane), mailto: starts a draft, mep-mail: links are the pane's own controls.
     * @return False when `buffer_id` is not a mail pane (the html pane follows the link itself).
     */
    bool MailFollowLink(int buffer_id, const std::string &href);

    // True if `name`'s extension is a format DecodeAudioFile can play.
    static bool IsMusicFile(const std::string &name);

    // --- HTML-preview panes (opened via mep.html_open, kBuiltinTextTools
    // -- deliberately *not* reachable from LoadFile's extension dispatch,
    // see Mode::Html's own comment on why). Mirrors the Image-viewer block
    // above. ---
    /**
     * @brief Returns whether the given buffer id is backed by an HTML preview.
     * @param buffer_id The buffer id to check.
     * @return True if the buffer is an HTML preview pane.
     */
    bool IsHtmlBuffer(int buffer_id) const;
    /**
     * @brief Returns the HTML session for the given buffer id, if any.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the HtmlSession, or nullptr if the buffer isn't an HTML pane.
     */
    const HtmlSession *GetHtml(int buffer_id) const;
    // Re-cascades an HTML pane's CSS for the given viewport size / dark-mode if
    // they changed since the last pass (its `@media` queries depend on them --
    // SetCssMediaContext). A no-op on a stable-size pane after the first frame.
    // Called by DrawPane before laying the page out.
    void RestyleHtmlForViewport(int buffer_id, float viewport_w, float viewport_h, bool dark);
    // Mirrors the pane's live scroll/viewport into the page's HtmlDoc (what
    // getBoundingClientRect reads) and fires window `scroll`/`resize` events
    // when they change -- the scroll-spy feed. Call once per drawn frame,
    // before the restyle.
    void SyncHtmlViewportState(int buffer_id, float scroll_y, float view_w, float view_h);
    // Consumes a page's scrollIntoView request and eases scroll_y toward it
    // (`behavior: smooth`); clamped to [0, max_scroll]. Call after layout,
    // when max_scroll is known, just before ClampHtmlScroll.
    void AdvanceHtmlScrollAnimation(int buffer_id, float max_scroll, float dt);
    // Fixed-panel scroll registry (a scrollable sidebar). DrawPane clears then
    // re-adds each scrollable fixed panel's screen rect + scroll range every
    // frame; WheelScrollHtml calls ScrollHtmlFixedPanelAt first so a wheel over
    // a panel scrolls IT (its node->fixed_scroll_y, clamped) and the page is
    // left alone. Returns true when a panel consumed the wheel.
    void ClearHtmlFixedPanels(int buffer_id);
    void AddHtmlFixedPanel(int buffer_id, DomNode *node, float x, float y, float w, float h, float max_scroll);
    bool ScrollHtmlFixedPanelAt(float mouse_x, float mouse_y, float dy);
    // One-shot flag set by HandleHtmlInput's plain 'f' and drained once
    // per frame by main.cpp's UpdateDrawFrame right after HandleInput():
    // the hint system's whole state (g_hint_mode_active/g_hint_targets/
    // g_link_hint_rects, HINT_SYSTEM.md) is main.cpp-local, so the
    // html-mode key handler can only *ask* for hints, not open them.
    // Unlike the global mod1+f trigger, main.cpp answers this with
    // CollectLinkHintTargets(ActivePaneId()) -- the requesting pane's
    // visible links get labels, plus visible Help-sidebar rows when that
    // pane is a local help/ HTML page, not every widget on screen.
    // Reading it clears it. RequestLinkHints is the same ask from
    // outside the key handler (main.cpp's own "ui.hints" agent RPC).
    void RequestLinkHints() { link_hint_request_ = true; }
    bool TakeLinkHintRequest() {
        bool requested = link_hint_request_;
        link_hint_request_ = false;
        return requested;
    }
    // Pane picker (mep.pick_pane_open): the file tree's Enter-on-a-file
    // asks to open `path`, but leaves *which* pane it lands in up to the
    // user when the active tab has more than one candidate window. Like
    // TakeLinkHintRequest above, the picker's whole state
    // (g_pane_pick_active/g_pane_pick_targets, main.cpp) is main.cpp-local
    // per-frame pane geometry (g_pane_screen_rects), so lua_env can only
    // *ask* to open the picker, not build it; main.cpp answers this right
    // after HandleInput() (the same spot it answers TakeLinkHintRequest).
    // Reading it clears it and hands back the pending path.
    void RequestPanePick(const std::string &path) {
        pane_pick_request_ = true;
        pane_pick_path_ = path;
    }
    bool TakePanePickRequest(std::string *out) {
        if (!pane_pick_request_) return false;
        pane_pick_request_ = false;
        if (out) *out = pane_pick_path_;
        pane_pick_path_.clear();
        return true;
    }
    // Every live HTML session's buffer id (main.cpp's media playback sweep).
    std::vector<int> HtmlBufferIds() const;
    /**
     * @brief Updates an HTML preview pane's viewport size.
     * @param buffer_id The HTML buffer id to resize.
     * @param w The new viewport width in pixels.
     * @param h The new viewport height in pixels.
     */
    void ResizeHtmlViewport(int buffer_id, int w, int h);
    // Clamps scroll_y into [0, max_scroll] -- called from DrawPane's html
    // branch *after* that frame's own LayoutHtmlDoc call, since max_scroll
    // (total layout height minus viewport height) depends on real font
    // metrics this raylib-free file has no access to, the same reasoning
    // OfficeSession's own comment gives for why its scroll-follow math
    // lives in main.cpp instead of here.
    /**
     * @brief Clamps an HTML pane's vertical scroll offset to the current layout's valid range.
     * @param buffer_id The HTML buffer id to clamp.
     * @param max_scroll The maximum valid scroll offset (total layout height minus viewport height).
     */
    void ClampHtmlScroll(int buffer_id, float max_scroll);
    // Advances the page's <audio>/<video> clocks by `seconds` (DrawPane calls
    // this once per frame with GetFrameTime()); see AdvanceHtmlMediaClock.
    void AdvanceHtmlMedia(int buffer_id, double seconds);
    /** @brief Runs the page's due timers/animation frames/promise jobs for one frame; true when script ran. */
    bool PumpHtmlScripts(int buffer_id);
    /**
     * @brief Blocks while the page's scripts still have work queued: pumps until nothing is scheduled (or only slow background timers remain once the page has a verdict), or `budget_ms` elapses.
     * @return True when the page went idle within the budget.
     */
    bool SettleHtmlScripts(int buffer_id, int budget_ms);
    /**
     * @brief A primary click on a laid-out DOM node in the html pane: dispatches the DOM click (and its default action), focuses a text field for typing.
     * @param buffer_id The html buffer.
     * @param node The innermost node under the pointer (from this frame's layout).
     * @return False when a listener called preventDefault() -- the caller must then not follow an enclosing link.
     */
    bool ClickHtmlNode(int buffer_id, DomNode *node);
    /**
     * @brief The pointer is over `node` in the html pane (null: not over the page): it and its ancestors match :hover, nothing else does.
     * @param buffer_id The html buffer.
     * @param node The innermost block under the pointer (from this frame's layout).
     * @return True when that changed which elements are hovered -- styles were recomputed, so lay the page out again.
     */
    bool HoverHtmlNode(int buffer_id, DomNode *node);
    /** @brief The html buffer's keyboard-focused form field, or null. */
    const DomNode *HtmlFocusedField(int buffer_id) const;
    // Parses `bytes` (already-read HTML text) and opens it as a new
    // HtmlSession in the *current* pane (mirrors OpenImageInPlace/
    // OpenPdfInPlace exactly: dedup-by-`source` reuses an existing session
    // rather than re-parsing -- see this function's own .cpp comment for
    // why a re-fetched URL needs a fresh `source` string, not the same one
    // reused, to actually pick up new content). `source` is what
    // HtmlSession::source and the pane header end up showing; it's a
    // display/dedup key, not necessarily read from disk itself (the
    // caller already did that, or fetched it via curl into a temp file).
    // `origin` is HtmlSession::origin -- see its own comment.
    /**
     * @brief Parses HTML bytes and opens them as a new HtmlSession in the current pane, deduplicating by source.
     * @param origin The user-facing URL/path this page was opened from.
     * @param source The display/dedup key identifying where the bytes came from.
     * @param bytes Pointer to the raw HTML bytes to parse.
     * @param len Length of `bytes` in bytes.
     */
    void OpenHtmlInPlace(const std::string &origin, const std::string &source, const unsigned char *bytes,
                          size_t len);
    // Re-parses `bytes` INTO the existing HtmlSession at `buffer_id` --
    // unlike OpenHtmlInPlace, never creates a new buffer/session and never
    // does a dedup-by-source lookup; a hard in-place overwrite (fresh DOM,
    // scripts re-run, scroll reset to 0), used for both "reload this page"
    // (mep.browse_reload, kBuiltinTextTools -- same origin/source, fresh
    // bytes). Navigation to a different address is handled by
    // NavigateHtmlBuffer so it can retain browser history. A no-op
    // if `buffer_id` isn't a live HTML session.
    /**
     * @brief Re-parses HTML bytes into an existing HtmlSession in place, overwriting its DOM and resetting scroll.
     * @param buffer_id The buffer id of the existing HTML session to overwrite.
     * @param origin The user-facing URL/path this page was (re)opened from.
     * @param source The display/dedup key identifying where the bytes came from.
     * @param bytes Pointer to the raw HTML bytes to parse.
     * @param len Length of `bytes` in bytes.
     */
    void ReloadHtmlBuffer(int buffer_id, const std::string &origin, const std::string &source,
                           const unsigned char *bytes, size_t len);
    // Navigates an existing HTML pane, recording a new back/forward entry.
    void NavigateHtmlBuffer(int buffer_id, const std::string &origin, const std::string &source,
                            const unsigned char *bytes, size_t len);
    // Restores the previous (negative) or next (positive) HTML history entry.
    // Returns false when there is no entry in that direction.
    bool NavigateHtmlHistory(int buffer_id, int direction);
    /**
     * @brief Puts an html pane's omnibar into edit mode, prefilled with its current URL (selected).
     * @param buffer_id The html buffer whose omnibar to edit (no-op for any other buffer).
     */
    void BeginHtmlOmnibarEdit(int buffer_id);
    /** @brief The html session's page title, or "" when `buffer_id` isn't an html buffer. */
    std::string HtmlTitle(int buffer_id) const;
    // A mepml export's source-line tags (mepml::HtmlOptions::source_lines):
    // each element carrying data-line, with the 1-based lines it came from
    // and where the last layout put it (page px, the same space as
    // HtmlSession::scroll_y). Sorted by line; elements not laid out (hidden)
    // are left out. Empty for any other page.
    struct HtmlSourceLine {
        int line = 0, line_end = 0;
        float y = 0.0f, h = 0.0f;
    };
    /**
     * @brief The laid-out elements of an html pane that carry mepml source-line tags (data-line), sorted by line.
     * @param buffer_id The html buffer.
     * @return One entry per tagged, laid-out element; empty when `buffer_id` isn't an html buffer or the page has no tags.
     */
    std::vector<HtmlSourceLine> HtmlSourceLines(int buffer_id) const;
    /**
     * @brief Scrolls an html pane straight to page-space `y` (clamped to the page by the next frame's layout).
     * @param buffer_id The html buffer; no-op for any other buffer.
     * @param y Target scroll offset in page px.
     */
    void ScrollHtmlTo(int buffer_id, float y);
    // `/` line picker over an html page (see HtmlSession::lines_request).
    // Asks the next draw of buffer_id's pane for its text lines.
    void RequestHtmlLines(int buffer_id);
    // Whether buffer_id's pane asked for its lines (clears the request).
    bool TakeHtmlLinesRequest(int buffer_id);
    // Whether a search is up and `lines` no longer fit the page as this
    // draw laid it out (zoom, width or height changed).
    bool HtmlLinesStale(int buffer_id, float total_h) const;
    // Stores the lines a draw built: refinds the search on them, and opens
    // the picker (mep_html_search) if `/` asked for them.
    void SetHtmlLines(int buffer_id, std::vector<HtmlTextLine> lines, float total_h, bool open_picker);
    // The picker's results for `query` (find_matches); nullptr if
    // buffer_id isn't an html page.
    const std::vector<HtmlMatch> *HtmlFind(int buffer_id, const std::string &query);
    // Accepting a result: find_matches become the search, highlighted,
    // and it scrolls to match `index` (0-based).
    void HtmlGotoMatch(int buffer_id, int index);
    // n/p: the next (+1) / previous (-1) match, wrapping; 0 re-shows the current one.
    void HtmlStepMatch(HtmlSession &sess, int delta);
    // Drops the search and its highlights (Esc).
    void ClearHtmlSearch(HtmlSession &sess);
    // Re-decodes `bytes` INTO the existing PdfSession at `buffer_id` --
    // unlike OpenPdfInPlace, never creates a new buffer/session and never
    // does a dedup-by-filename lookup; a hard in-place overwrite (fresh
    // PdfDoc, raster/search-match caches cleared, page/scroll/pan reset to
    // the top). Filename never changes across a reload (unlike HTML's
    // origin/source), so unlike ReloadHtmlBuffer this takes no path
    // argument. Used by the run button (kBuiltinRunButton's org branch,
    // main.cpp) to refresh an already-open PDF preview after recompiling
    // the same output path -- mep.open's own dedup-by-filename lookup in
    // OpenPdfInPlace would otherwise just find and reuse the stale session
    // instead of re-reading the freshly recompiled bytes. A no-op if
    // `buffer_id` isn't a live PDF session, or if `bytes` fails to parse
    // (the stale session is left alone rather than being torn down).
    /**
     * @brief Re-decodes PDF bytes into an existing PdfSession in place, resetting page/scroll/search state.
     * @param buffer_id The buffer id of the existing PDF session to overwrite.
     * @param bytes Pointer to the raw PDF bytes to parse.
     * @param len Length of `bytes` in bytes.
     * @param keep_view Keep every viewing pane's page (clamped to the new page count), scroll, pan and zoom
     *        instead of resetting to the top -- what an automatic reload of a recompiled document wants, so
     *        the reader stays on the page they were proofreading.
     */
    void ReloadPdfBuffer(int buffer_id, const unsigned char *bytes, size_t len, bool keep_view = false);
    // Re-decodes `bytes` INTO the existing OfficeSession at `buffer_id` --
    // unlike OpenOfficeInPlace, never creates a new buffer/session and
    // never does a dedup-by-filename lookup; a hard in-place overwrite
    // (fresh OfficeDoc + original_bytes, cursor/selection/scroll/undo
    // reset). Same "refresh an already-open preview after recompiling the
    // same output path" role ReloadPdfBuffer/ReloadHtmlBuffer play for
    // their own formats (kBuiltinRunButton's org branch, main.cpp). `path`
    // is only needed to tell docx from odt (IsDocxPath/IsOdtPath) --
    // unlike ReloadHtmlBuffer's origin/source it isn't stored anywhere, so
    // callers just pass the same path the session was already opened
    // from. A no-op if `buffer_id` isn't a live office session, or if
    // `bytes` fails to parse (the stale session is left alone rather than
    // being torn down).
    /**
     * @brief Re-decodes office-document bytes into an existing OfficeSession in place, resetting cursor/scroll/undo state.
     * @param buffer_id The buffer id of the existing office session to overwrite.
     * @param path The file path (used only to distinguish docx from odt).
     * @param bytes Pointer to the raw document bytes to parse.
     * @param len Length of `bytes` in bytes.
     */
    void ReloadOfficeBuffer(int buffer_id, const std::string &path, const unsigned char *bytes, size_t len);
    // Converts `buffer_id` in place between the rendered HTML view and a
    // plain-text view of the same underlying file, keeping the same
    // buffer_id both ways (so :w/undo/the pane's tab all keep working
    // across the toggle) -- the pair behind the Ctrl-E/Ctrl-V view-toggle
    // (HandleHtmlInput/HandleNormalInput) and LoadFile's force_text
    // param. ConvertHtmlBufferToText re-reads the file from disk (an
    // HtmlSession only retains the parsed DOM, never the original source
    // text, so there's nothing "live" to convert from) and is a no-op if
    // buffer_id isn't currently an HTML buffer. ConvertTextBufferToHtml
    // parses the buffer's *current* in-memory lines instead of the disk
    // copy, so unsaved edits show up in the rendered view, and is a
    // no-op if buffer_id is already an HTML buffer. Both are pure data
    // conversions -- callers handle CurPane()/mode_/status_message_.
    /**
     * @brief Converts an HTML buffer to a plain-text view by re-reading the file from disk; no-op if not HTML.
     * @param buffer_id The buffer id to convert.
     */
    void ConvertHtmlBufferToText(int buffer_id);
    // --- SVG in the image viewer ---
    // An SVG opens rasterized in the image viewer (OpenImageInPlace); these
    // flip its buffer between that picture and its source text, the way
    // Ctrl-E / Ctrl-V do for an html page. To the picture renders the text
    // as saved, so a buffer with unsaved edits stays text (with a note).
    void ConvertSvgBufferToText(int buffer_id);
    bool ConvertTextBufferToSvg(int buffer_id);
    // :SvgViewToggle: -1 when the current buffer isn't an .svg file, else
    // 1 if it now shows the picture, 0 the source.
    int SvgToggleView();
    // The TrueType font SVG text is drawn in (main.cpp hands over the
    // office pane's Liberation Sans at startup); without one, text is left out.
    void SetSvgFont(const unsigned char *ttf, size_t len) {
        svg_font_ = ttf;
        svg_font_len_ = len;
    }
    /**
     * @brief Converts a plain-text buffer to a rendered HTML view by parsing its current in-memory lines.
     * @param buffer_id The buffer id to convert.
     */
    void ConvertTextBufferToHtml(int buffer_id);

    // --- WYSIWYG office-document panes (opened via LoadFile for a
    // .docx/.odt path -- see IsDocxPath/IsOdtPath in office_doc.h).
    // Mirrors the Image/PDF-viewer blocks above. ---
    /**
     * @brief Returns whether the given buffer is an open WYSIWYG office-document (.docx/.odt) session.
     * @param buffer_id The buffer id to check.
     * @return True if the buffer has an active OfficeSession.
     */
    bool IsOfficeBuffer(int buffer_id) const;
    /**
     * @brief Returns the OfficeSession for a buffer, if it is an office-document pane.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the OfficeSession, or nullptr if none exists.
     */
    const OfficeSession *GetOffice(int buffer_id) const;
    OfficeSession *GetOfficeMutable(int buffer_id);
    // Pure geometry setter (mirrors ResizePdfViewport): records
    // viewport_w/h only, no scroll-follow logic -- unlike the plain text
    // buffer, deciding whether cursor_para is currently visible needs
    // word-wrap info (how many *visual* lines each paragraph occupies at
    // the pane's width), which requires the loaded fonts/MeasureTextEx
    // this raylib-free file deliberately doesn't have access to. That
    // computation lives in main.cpp's DrawPane (which owns the fonts),
    // computed on-demand each frame scoped to whatever's actually visible
    // -- not cached here (see OfficeSession's own comment: only
    // ~viewport-height's worth of paragraphs are ever wrapped in a given
    // frame, not the whole document) -- which then calls SetOfficeScroll
    // below if the cursor has scrolled out of view.
    /**
     * @brief Records an office pane's viewport size only; no scroll-follow logic (that needs word-wrap info main.cpp computes).
     * @param buffer_id The office buffer id whose viewport changed.
     * @param w The new viewport width in pixels.
     * @param h The new viewport height in pixels.
     */
    void ResizeOfficeViewport(int buffer_id, int w, int h);
    // Toolbar click handler (main.cpp's office DrawPane branch,
    // Phase 5) -- the same bold/italic/underline toggle
    // HandleOfficeVisualInput's b/i/u keys perform, reachable from a
    // mouse click instead. With an active Visual selection, toggles over
    // it and drops back to OfficeNormal (matching the keybinding path
    // exactly); with no selection (clicked from OfficeNormal), toggles
    // just the single character at the cursor as a small but well-defined
    // fallback rather than a no-op -- no "sticky" insert-mode formatting
    // either way, consistent with the v1 exclusion.
    /**
     * @brief Toggles bold/italic/underline formatting over the active selection, or a single char at the cursor.
     * @param which The format to toggle ('b', 'i', or 'u').
     */
    void ToggleOfficeFormat(char which);
    // True if `which` (b/i/u) is "on" at the cursor (OfficeNormal) or
    // uniformly on across the current selection (OfficeVisual) -- drives
    // the toolbar button's pressed-look. Read-only, mirrors
    // ToggleFormatOverRange's own all-on check but without mutating
    // anything.
    /**
     * @brief Returns whether a format is "on" at the cursor, or uniformly on across the current selection.
     * @param which The format to check ('b', 'i', or 'u').
     * @return True if that format is currently active.
     */
    bool OfficeFormatActive(char which) const;
    // Non-boolean-field counterparts of ToggleOfficeFormat/OfficeFormatActive
    // -- same Visual-selection-vs-single-char-at-cursor dispatch, but a
    // toolbar dropdown/color swatch already knows the exact value to set
    // (no "detect uniform on/off, then flip" step), so these always set
    // rather than toggle. SetOfficeFontFamily/SetOfficeFontSizePt/
    // SetOfficeColor/SetOfficeHighlight go through SetFormatFieldOverRange;
    // ClearOfficeColor/ClearOfficeHighlight turn has_color/has_highlight
    // back off. ToggleOfficeSuperscript/ToggleOfficeSubscript are still a
    // genuine toggle (mirrors ToggleOfficeFormat's own on/off convention)
    // but need their own function since setting one must also clear the
    // other (mutually exclusive, unlike bold/italic/underline/strike).
    /**
     * @brief Sets the font family over the active selection, or at the cursor if no selection.
     * @param family The font family to apply.
     */
    void SetOfficeFontFamily(OfficeFontFamily family);
    /**
     * @brief Sets the font size (in points) over the active selection, or at the cursor if no selection.
     * @param pt The font size in points.
     */
    void SetOfficeFontSizePt(float pt);
    /**
     * @brief Sets the text color over the active selection, or at the cursor if no selection.
     * @param r Red channel (0-255).
     * @param g Green channel (0-255).
     * @param b Blue channel (0-255).
     */
    void SetOfficeColor(unsigned char r, unsigned char g, unsigned char b);
    /**
     * @brief Clears an explicit text color, reverting to the default, over the active selection or at the cursor.
     */
    void ClearOfficeColor();
    /**
     * @brief Sets the highlight (background) color over the active selection, or at the cursor if no selection.
     * @param r Red channel (0-255).
     * @param g Green channel (0-255).
     * @param b Blue channel (0-255).
     */
    void SetOfficeHighlight(unsigned char r, unsigned char g, unsigned char b);
    /**
     * @brief Clears an explicit highlight color over the active selection, or at the cursor if no selection.
     */
    void ClearOfficeHighlight();
    /**
     * @brief Toggles superscript over the active selection, or at the cursor; clears subscript if it was on.
     */
    void ToggleOfficeSuperscript();
    /**
     * @brief Toggles subscript over the active selection, or at the cursor; clears superscript if it was on.
     */
    void ToggleOfficeSubscript();
    // Paragraph-level (not span/char-range) setters: alignment and list
    // membership apply to every paragraph the Visual selection touches (or
    // just the cursor's own paragraph outside Visual mode), unlike the
    // span-level setters above. SetOfficeListKind toggles off (back to
    // ListKind::None) when the target paragraph(s) already uniformly have
    // `kind` -- lets one button/key double as both "make this a bulleted
    // list" and "un-bullet it", matching ToggleOfficeFormat's own
    // click-again-to-undo convention.
    /**
     * @brief Sets the paragraph alignment for every paragraph the Visual selection touches, or just the cursor's paragraph.
     * @param align The alignment to apply.
     */
    void SetOfficeAlignment(DocParagraph::Align align);
    /**
     * @brief Returns whether an alignment is uniformly active across the affected paragraph(s).
     * @param align The alignment to check.
     * @return True if that alignment is uniformly set.
     */
    bool OfficeAlignmentActive(DocParagraph::Align align) const;
    /**
     * @brief Sets the list kind for the affected paragraph(s), toggling back to None if already uniformly `kind`.
     * @param kind The list kind to apply (or remove, if already uniformly active).
     */
    void SetOfficeListKind(DocParagraph::ListKind kind);
    /**
     * @brief Returns whether a list kind is uniformly active across the affected paragraph(s).
     * @param kind The list kind to check.
     * @return True if that list kind is uniformly set.
     */
    bool OfficeListKindActive(DocParagraph::ListKind kind) const;
    // Inserts `utf8` (a special character, or any literal text) at the
    // cursor -- the toolbar's special-character-grid click handler; not
    // format-related at all, just ApplyInsertToParagraph plus cursor
    // advance, same as a typed character in Mode::OfficeInsert.
    /**
     * @brief Inserts literal text (e.g. a special character from the toolbar grid) at the cursor.
     * @param utf8 The UTF-8 text to insert.
     */
    void InsertOfficeText(const std::string &utf8);
    // Opens a native prompt (BeginPromptNative) for a LaTeX-subset math
    // expression, then inserts it as a new span with DocFormat::math set
    // (main.cpp's office DrawPane branch renders a math=true run via
    // LayoutMathExpression/DrawMathLayout instead of literal glyphs).
    /**
     * @brief Prompts for a LaTeX-subset math expression and inserts it as a math-formatted span at the cursor.
     */
    void InsertOfficeMath();
    // Opens two chained native prompts (rows, then cols), then inserts a
    // DocTable anchored to the paragraph at the cursor (OfficeDoc::tables
    // grows by one; the cursor paragraph's table_ref points at it). Cells
    // start empty.
    /**
     * @brief Prompts for a row and column count, then inserts an empty table anchored at the cursor's paragraph.
     */
    void InsertOfficeTablePrompt();
    // Opens a native prompt for a local image file path, decodes it
    // (ImageDoc::LoadFromMemory) to confirm it's a real image and capture
    // its pixel dimensions, then inserts a DocImage anchored the same way
    // InsertOfficeTablePrompt anchors a DocTable. Silently no-ops (a
    // status message, not a crash) if the path doesn't decode.
    /**
     * @brief Prompts for a local image file path, decodes it, and inserts it as an image anchored at the cursor.
     */
    void InsertOfficeImagePrompt();
    // Table-cell navigation/editing while OfficeSession::in_table_edit is
    // set (see that field's own comment) -- Tab/Shift-Tab or hjkl move
    // between cells, i/a edit the current cell's plain text, Escape exits
    // back to normal paragraph navigation. Called from
    // HandleOfficeNormalInput/HandleOfficeInsertInput once a table anchor
    // is the cursor paragraph's own table_ref and the user has entered it.
    /**
     * @brief Enters table-cell navigation/editing mode for the table anchored at the cursor's paragraph.
     * @param table_ref The table's index into OfficeDoc::tables.
     */
    void EnterOfficeTable(int table_ref);
    /**
     * @brief Exits table-cell editing, returning to normal paragraph navigation.
     */
    void ExitOfficeTable();
    /**
     * @brief Moves the current table-edit cell selection by the given row/column offset.
     * @param dr The row offset to move by.
     * @param dc The column offset to move by.
     */
    void MoveOfficeTableCell(int dr, int dc);
    // Sets scroll_para/scroll_line_in_para directly -- the one mutation
    // point main.cpp's word-wrap-aware "is the cursor still visible"
    // check (DrawPane) uses to scroll-follow the cursor, since that
    // check's own logic must live in main.cpp (see ResizeOfficeViewport's
    // comment) but the state it adjusts lives here.
    /**
     * @brief Sets an office pane's scroll position directly (the mutation point main.cpp's cursor-visibility check drives).
     * @param buffer_id The office buffer id to scroll.
     * @param scroll_para The paragraph index to scroll to.
     * @param scroll_line_in_para The visual line offset within that paragraph.
     */
    void SetOfficeScroll(int buffer_id, int scroll_para, int scroll_line_in_para);
    // Sets OfficeSession::scroll_follow_last_cursor_para directly -- same
    // reasoning/pairing as SetOfficeScroll just above (the value the scan
    // reacts to lives in main.cpp, the state itself lives here).
    /**
     * @brief Sets the last cursor paragraph the scroll-follow logic reacted to.
     * @param buffer_id The office buffer id to update.
     * @param cursor_para The paragraph index the cursor is currently in.
     */
    void SetOfficeScrollFollowCursorPara(int buffer_id, int cursor_para);
    // Jumps the cursor to the start of `para` (column 0, selection
    // cleared) -- the Outline panel's click-to-jump (main.cpp's
    // DrawOfficeSidePanels) needs this alongside SetOfficeScroll itself,
    // see its own comment (editor.cpp) for why moving only the scroll
    // position isn't enough.
    /**
     * @brief Jumps the cursor to the start of a paragraph, clearing any selection (used by the Outline panel's click-to-jump).
     * @param buffer_id The office buffer id to update.
     * @param para The paragraph index to jump the cursor to.
     */
    void SetOfficeCursorPara(int buffer_id, int para);
    // Sets OfficeSession::cursor_wrap_lines(_para) directly -- same
    // main.cpp-computes/editor.cpp-stores pairing as SetOfficeScroll just
    // above, feeding MoveOfficeCursorVisualLine (below) the word-wrap
    // geometry it can't compute itself. Called once per frame from
    // DrawPane, right where it already word-wraps the cursor's own
    // paragraph for rendering (main.cpp).
    /**
     * @brief Stores the current cursor paragraph's word-wrap geometry, feeding MoveOfficeCursorVisualLine.
     * @param buffer_id The office buffer id to update.
     * @param cursor_para The paragraph index the wrap geometry belongs to.
     * @param lines The wrapped line ranges (start, end) within that paragraph.
     */
    void SetOfficeCursorWrapLines(int buffer_id, int cursor_para, std::vector<std::pair<int, int>> lines);
    // Toolbar zoom +/- buttons (and now Ctrl-scroll, HandleMouseWheel's
    // Office branch): multiplies OfficeSession::zoom by `factor` (>1 to
    // grow, <1 to shrink), clamped to [0.5, 3.0] -- a plain direct
    // multiplier, not the "settle-band folding into base_font_pt" pattern
    // OfficeSession::zoom's own comment describes PdfSession using. No
    // pan to re-center (unlike ApplyImageZoom/ApplyPdfZoom): an office
    // pane's position is cursor_para/cursor_col-derived, not a separate
    // pan_x/pan_y, so zooming doesn't need to touch it.
    /**
     * @brief Multiplies the office pane's zoom level, clamped to [0.5, 3.0].
     * @param factor The multiplier to apply (greater than 1 to grow, less than 1 to shrink).
     */
    void SetOfficeZoom(float factor);
    // 'u'/Ctrl-R in Mode::OfficeNormal (and now the toolbar's Undo/Redo
    // buttons, main.cpp) -- mirror Undo()/Redo()'s own push-the-opposite-
    // stack-then-swap shape, operating on OfficeSession::undo_stack/
    // redo_stack instead of Buffer's. Moved up to this file's public
    // section (was private) since a toolbar button click, unlike a
    // keybinding, calls it from outside the class.
    /**
     * @brief Undoes the last office-document edit, popping OfficeSession::undo_stack and pushing to redo_stack.
     */
    void UndoOffice();
    /**
     * @brief Redoes the last undone office-document edit, popping OfficeSession::redo_stack and pushing to undo_stack.
     */
    void RedoOffice();

    // --- Spreadsheet panes (opened via LoadFile for a .xlsx/.ods/.csv
    // path -- see IsXlsxPath/IsOdsPath/IsCsvPath in sheet_doc.h). Mirrors
    // the Office-pane block above. ---
    /**
     * @brief Returns whether the given buffer is an open spreadsheet (.xlsx/.ods/.csv) session.
     * @param buffer_id The buffer id to check.
     * @return True if the buffer has an active SheetSession.
     */
    // --- Presentations (src/editor_pres.cpp) ---------------------------------
    bool IsPresBuffer(int buffer_id) const;
    const PresSession *GetPres(int buffer_id) const;
    PresSession *GetPresMutable(int buffer_id);
    // :PresNew [path] -- a new deck in a buffer of its own (named `path`
    // when given, else unnamed until :w).
    int NewPresentationBuffer(const std::string &path);
    // The selected shape (nullptr when none) and the current slide.
    pres::Shape *PresSelectedShape(PresSession &sess);
    pres::Slide *PresCurrentSlide(PresSession &sess);
    void PresPushUndo(PresSession &sess);
    void PresMarkModified(PresSession &sess);
    void PresUndo(PresSession &sess);
    void PresRedo(PresSession &sess);
    void PresGotoSlide(PresSession &sess, int slide);
    void PresSelect(PresSession &sess, int shape);
    // The topmost shape under a point on the slide (EMU), -1 for none.
    int PresShapeAt(const PresSession &sess, double x, double y) const;
    void PresAddSlide(PresSession &sess, bool duplicate);
    void PresDeleteSlide(PresSession &sess);
    void PresMoveSlide(PresSession &sess, int delta);
    void PresAddShape(PresSession &sess, pres::ShapeKind kind);
    bool PresInsertImage(PresSession &sess, const std::string &path);
    void PresDeleteShape(PresSession &sess);
    void PresDuplicateShape(PresSession &sess);
    void PresCopyShape(PresSession &sess);
    void PresPasteShape(PresSession &sess);
    // Moves the selected shape back or front in the drawing order.
    void PresRestack(PresSession &sess, int delta);
    // Formatting of the selected shape (all its text when not typing, the
    // caret's paragraph when typing): 'b' 'i' 'u' 's' toggle, sizes step.
    void PresToggleStyle(PresSession &sess, char which);
    void PresStepFontSize(PresSession &sess, double factor);
    void PresSetAlign(PresSession &sess, pres::Align align);
    void PresToggleBullets(PresSession &sess);
    // which: 1 fill, 2 text, 3 outline; "" clears.
    void PresSetColor(PresSession &sess, int which, const std::string &rgb);
    void PresSetBackground(PresSession &sess, const std::string &rgb);
    // Starts typing into the selected shape, the caret at its end (or at
    // a paragraph and offset).
    void PresBeginText(PresSession &sess, int para = -1, int off = -1);
    // :PresMath <tex> -- inline maths at the caret while typing; else the
    // selected equation's TeX replaced, or a new equation added.
    void PresMath(PresSession &sess, const std::string &tex);
    // Enter / double-click on an equation: its TeX on the command line.
    void PresEditEquation(PresSession &sess);
    // Stops typing (PresInsert -> PresNormal), the selection kept.
    void PresEndText(PresSession &sess);
    // Replaces the selected shape's text (one paragraph per line) -- for
    // Lua and the agent API.
    void PresSetShapeText(PresSession &sess, const std::string &text);
    bool PresExport(PresSession &sess, const std::string &path, std::string *error);
    void PresTogglePresenting(PresSession &sess);
    bool IsSheetBuffer(int buffer_id) const;
    /**
     * @brief Returns the SheetSession for a buffer, if it is a spreadsheet pane.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the SheetSession, or nullptr if none exists.
     */
    const SheetSession *GetSheet(int buffer_id) const;
    // Non-const sibling of GetSheet, mirroring GetGanttMutable's own
    // shape -- main.cpp's mouse handler (column/row edge drags,
    // click-to-select) and the view commands need to write the session,
    // not just read it.
    /**
     * @brief Returns the mutable SheetSession for a buffer, if it is a spreadsheet pane.
     * @param buffer_id The buffer id to look up.
     * @return A pointer to the SheetSession, or nullptr if none exists.
     */
    SheetSession *GetSheetMutable(int buffer_id);
    /**
     * @brief Returns the active sheet's view state for a buffer, growing the per-sheet view list if needed.
     * @param buffer_id The buffer id to look up.
     * @return A pointer to the SheetView, or nullptr if the buffer is not a spreadsheet pane.
     */
    SheetView *SheetViewMutable(int buffer_id);
    /**
     * @brief Returns the active sheet's view state for reading, with its display order brought up to date.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the SheetView, or nullptr if the buffer is not a spreadsheet pane.
     */
    const SheetView *SheetViewFor(int buffer_id);
    // main.cpp measures the rendered font and pushes the result in here
    // once per frame. The model cannot do it -- MeasureTextEx needs a GL
    // context -- but it needs the number, because a row shorter than its
    // own text clips it. Same "main.cpp computes, a plain setter bridges
    // it into raylib-free state" split as SetOfficeCursorWrapLines.
    /**
     * @brief Records the rendered line height of a sheet pane's cell font, so row heights can be floored by it.
     * @param buffer_id The spreadsheet buffer id.
     * @param line_height The font's line height in rendered (post-zoom) pixels.
     */
    void SetSheetFontMetrics(int buffer_id, float line_height, float char_width = 0.0f);
    // The spreadsheet view operations. Each is the single implementation
    // behind all three surfaces that offer it -- an ex-command, a <leader>
    // mapping, and the column-header menu -- so the three cannot drift
    // apart. None of them touches a Cell: sorting and filtering are
    // display state, and `:w` writes the file in its original order until
    // SheetApplyViewOrder is called deliberately.
    /**
     * @brief Sorts a sheet column in the view, leaving the cells untouched.
     * @param buffer_id The spreadsheet buffer id.
     * @param col Zero-based column to sort by; negative uses the cursor's column.
     * @param kind Text, numeric, or auto-detect.
     * @param descending Whether to reverse the order.
     */
    void SheetSortColumn(int buffer_id, int col, SheetSortKind kind, bool descending);
    /**
     * @brief Removes a sheet's sort, returning the display to the file's own row order.
     * @param buffer_id The spreadsheet buffer id.
     */
    void SheetSortClear(int buffer_id);
    /**
     * @brief Adds a row filter to a sheet's view, replacing any filter already on that column.
     * @param buffer_id The spreadsheet buffer id.
     * @param filter The predicate to add.
     */
    void SheetAddFilter(int buffer_id, const SheetFilter &filter);
    /**
     * @brief Removes a sheet's filters.
     * @param buffer_id The spreadsheet buffer id.
     * @param col Only clear this column's filter; -1 clears every filter.
     */
    void SheetClearFilters(int buffer_id, int col);
    /**
     * @brief Pins a sheet's leading rows and columns so they stay put while the rest scrolls.
     * @param buffer_id The spreadsheet buffer id.
     * @param rows Number of leading rows to pin; negative pins up to the cursor.
     * @param cols Number of leading columns to pin; negative pins up to the cursor.
     */
    void SheetFreeze(int buffer_id, int rows, int cols);
    /**
     * @brief Sets one sheet column's width, in unzoomed pixels.
     * @param buffer_id The spreadsheet buffer id.
     * @param col Zero-based column.
     * @param px Desired width; clamped to the supported range.
     */
    void SheetSetColumnWidth(int buffer_id, int col, int px);
    /**
     * @brief Sets one sheet row's height, in unzoomed pixels.
     * @param buffer_id The spreadsheet buffer id.
     * @param row Zero-based sheet row.
     * @param px Desired height; clamped to the supported range.
     */
    void SheetSetRowHeightPx(int buffer_id, int row, int px);
    /**
     * @brief Asks the renderer to size columns to their content on its next frame.
     * @param buffer_id The spreadsheet buffer id.
     * @param col Column to fit, or -1 for every column.
     */
    void SheetRequestAutofit(int buffer_id, int col);
    /**
     * @brief Asks the renderer to fit row heights to their wrapped text on its next frame.
     * @param buffer_id The spreadsheet buffer id.
     * @param row Row to fit, or -1 for every row.
     */
    void SheetRequestRowFit(int buffer_id, int row);
    /**
     * @brief Toggles wrapping every row: on fits each row's height to its wrapped text, off restores the default.
     * @param buffer_id The spreadsheet buffer id.
     */
    void SheetToggleWrap(int buffer_id);
    /**
     * @brief Shows a CSV opened as a grid as its plain text instead, in the same buffer.
     * @param buffer_id The spreadsheet buffer id.
     * @return False (with a status message) if the buffer is not a CSV grid.
     *
     * Unsaved grid edits carry over as the text they would be saved as;
     * the grid's view (widths, freeze, sort, zoom) is kept for the way back.
     */
    bool SheetShowAsText(int buffer_id);
    /**
     * @brief Shows a .csv text buffer as a grid again, parsing its current text.
     * @param buffer_id The text buffer id.
     * @return False (with a status message) if the buffer is not a .csv file.
     */
    bool SheetShowAsGrid(int buffer_id);
    /**
     * @brief Switches a .csv buffer between the grid and its plain text.
     * @param buffer_id The buffer id.
     */
    void SheetToggleText(int buffer_id);
    /**
     * @brief The sheet half of mod1+Shift+hjkl: sizes the cursor's column (left/right) or row (up/down).
     * @param direction "left" narrows, "right" widens, "up" shortens, "down" heightens.
     * @return False when the active pane is not a sheet, so the caller resizes the pane instead.
     *
     * In Visual mode every selected column or row is sized together.
     */
    bool SheetResizeStep(const std::string &direction);
    /**
     * @brief Yanks from the grid into the unnamed register (and the system clipboard).
     * @param buffer_id The spreadsheet buffer id.
     * @param what 'r' the cursor's row, 'c' the cursor's cell, 'v' the Visual selection.
     *
     * One cell yanks its value as plain text; anything larger yanks CSV records -- quoted and
     * escaped as `:w` would write them -- linewise, so `p` in a text buffer adds them as lines.
     */
    void SheetYank(int buffer_id, char what);
    /**
     * @brief Pastes the unnamed register into the grid at the cursor.
     * @param buffer_id The spreadsheet buffer id.
     *
     * Linewise text is read as CSV and fills a block of cells from the cursor down and right,
     * empty fields clearing their cells; anything else goes into the cursor's cell whole.
     */
    void SheetPaste(int buffer_id);
    /**
     * @brief Starts editing the cursor's cell in place (Mode::SheetInsert).
     * @param buffer_id The spreadsheet buffer id.
     * @param how Where the caret starts, or Replace to start from an empty value.
     */
    void SheetBeginEdit(int buffer_id, SheetEditStart how);
    /**
     * @brief Writes the cell being edited and returns to SheetNormal; a no-op when nothing is being edited.
     * @param buffer_id The spreadsheet buffer id.
     */
    void SheetCommitEdit(int buffer_id);
    /**
     * @brief Moves the in-cell editor's caret (a click inside the cell being edited).
     * @param buffer_id The spreadsheet buffer id.
     * @param byte_offset Byte offset into the edit text, snapped back to a character boundary.
     */
    void SheetSetEditCaret(int buffer_id, int byte_offset);
    /**
     * @brief Reports a column's statistics in the status line.
     * @param buffer_id The spreadsheet buffer id.
     * @param col Column to summarize; negative uses the cursor's column.
     */
    void SheetReportStats(int buffer_id, int col);
    /**
     * @brief Finds the next cell whose text contains a query and moves the cursor to it.
     * @param buffer_id The spreadsheet buffer id.
     * @param query Text to look for; empty repeats the last query.
     * @param forward Search direction.
     * @return True if a match was found.
     */
    bool SheetFind(int buffer_id, const std::string &query, bool forward);
    /**
     * @brief Rewrites a sheet's cells into the order the view is showing them in.
     * @param buffer_id The spreadsheet buffer id.
     * @param force Proceed even when a row holding a formula would move.
     * @return True if anything changed.
     */
    bool SheetApplyViewOrder(int buffer_id, bool force);
    /**
     * @brief Moves a sheet cursor to a clicked cell, optionally extending a Visual range to it.
     * @param buffer_id The spreadsheet buffer id.
     * @param row Zero-based sheet row that was clicked.
     * @param col Zero-based column that was clicked.
     * @param extend Extend the current selection instead of starting a new one (a drag).
     */
    void SheetSetCursorFromMouse(int buffer_id, int row, int col, bool extend);
    /**
     * @brief Multiplies a sheet pane's zoom by a factor, clamped to the supported range.
     * @param buffer_id The spreadsheet buffer id.
     * @param factor Factor to multiply by; below 1 zooms out.
     */
    void SheetZoomBy(int buffer_id, float factor);
    /**
     * @brief Resets a sheet pane's zoom to 1.0.
     * @param buffer_id The spreadsheet buffer id.
     */
    void SheetZoomReset(int buffer_id);

    // --- Jupyter notebook panes (notebook_doc.h) ------------------------
    /**
     * @brief Returns whether a buffer is an open .ipynb notebook (has a NotebookSession).
     * @param buffer_id The buffer id to check.
     * @return True if a notebook session exists for the buffer.
     */
    bool IsNotebookBuffer(int buffer_id) const;
    /**
     * @brief Returns the NotebookSession for a buffer, if it is a notebook pane.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the session, or nullptr if none exists.
     */
    const NotebookSession *GetNotebook(int buffer_id) const;
    /**
     * @brief Re-scans the buffer's cell markers into the session's span/output-slot
     * cache (and re-attaches the side model when the cell count changed). Called by
     * DrawPane once per frame before UpdateScrollForPane, so every slot-counting site
     * sees the same cell layout for the frame.
     * @param buffer_id The notebook buffer.
     * @return The refreshed session, or nullptr if the buffer isn't a notebook.
     */
    const NotebookSession *NotebookRefresh(int buffer_id);
    /**
     * @brief Visual slots (line-heights) drawn below buffer row `row` for a code cell's
     * output block, 0 for any other row or a non-notebook buffer.
     * @param buffer_id The buffer id.
     * @param row The buffer row.
     * @return The trailing slot count.
     */
    int NotebookTrailingSlots(int buffer_id, int row) const;
    /**
     * @brief Opens `json_text` (an .ipynb's contents) as a notebook buffer in the active
     * pane, converting its cells to percent-format text; on a parse failure falls back to
     * opening the file as plain text with an error in the status line.
     * @param path The notebook's path (becomes the buffer filename).
     * @param json_text The file's contents.
     */
    void OpenNotebookInPlace(const std::string &path, const std::string &json_text);
    /**
     * @brief Serializes a notebook buffer (current text + stored outputs) to `io_path`
     * as nbformat 4 JSON.
     * @param buffer_id The notebook buffer.
     * @param io_path The resolved path to write.
     * @param error Receives a reason on failure (may be null).
     * @return True on success.
     */
    bool SaveNotebook(int buffer_id, const std::string &io_path, std::string *error);
    /**
     * @brief Index (into the session's spans/cells) of the cell containing the active
     * pane's cursor, or -1 if the active buffer isn't a notebook or the cursor is above
     * the first cell.
     * @return The cell index or -1.
     */
    int NotebookCellAtCursor();
    /**
     * @brief Queues a code cell for execution, starting the kernel if needed. Clears its
     * previous outputs immediately (Jupyter's own behavior). Markdown/raw cells are ignored.
     * @param buffer_id The notebook buffer.
     * @param cell_index The cell index; -1 = the cell at the active pane's cursor.
     * @return True if the cell was queued (or already queued/running).
     */
    bool NotebookRunCell(int buffer_id, int cell_index);
    /**
     * @brief Queues every code cell of a notebook in document order.
     * @param buffer_id The notebook buffer.
     */
    void NotebookRunAll(int buffer_id);
    /**
     * @brief Runs the cell under the cursor; with `advance`, moves the cursor to the next
     * cell afterwards (creating one at the end if there is none, like Shift+Enter in
     * Jupyter); with `insert_below`, inserts a fresh code cell below and moves into it
     * (Alt+Enter).
     * @param advance Move to (or create) the following cell.
     * @param insert_below Insert a new cell below and move into it.
     */
    void NotebookRunCellAtCursor(bool advance, bool insert_below);
    /**
     * @brief Sends SIGINT to the notebook's kernel (KeyboardInterrupt in the running cell)
     * and drops the queued cells.
     * @param buffer_id The notebook buffer.
     */
    void NotebookInterrupt(int buffer_id);
    /**
     * @brief Kills the notebook's kernel (all state lost) and starts a fresh one.
     * @param buffer_id The notebook buffer.
     */
    void NotebookRestartKernel(int buffer_id);
    /**
     * @brief Clears the outputs and execution count of one cell, or of every cell.
     * @param buffer_id The notebook buffer.
     * @param cell_index The cell index; -1 = all cells.
     */
    void NotebookClearOutputs(int buffer_id, int cell_index);
    /**
     * @brief Inserts a new empty cell above/below `cell_index` in the active pane's
     * notebook buffer (an ordinary undoable text edit) and moves the cursor into it.
     * @param cell_index The reference cell; -1 = the cell at the cursor.
     * @param below True to insert below, false above.
     * @param type The new cell's type.
     * @return The new cell's index, or -1 if nothing was inserted.
     */
    int NotebookInsertCell(int cell_index, bool below, NotebookCellType type);
    /**
     * @brief Deletes a cell's marker and body from the active pane's notebook buffer
     * (undoable). A notebook left with no cells gets one empty code cell.
     * @param cell_index The cell index; -1 = the cell at the cursor.
     */
    void NotebookDeleteCell(int cell_index);
    /**
     * @brief Rewrites a cell's marker to change its type (code/markdown/raw); a cell leaving
     * Code loses its outputs.
     * @param cell_index The cell index; -1 = the cell at the cursor.
     * @param type The new type.
     */
    void NotebookSetCellType(int cell_index, NotebookCellType type);
    /**
     * @brief Swaps a cell with its neighbor (delta -1 = up, +1 = down), cursor following it.
     * @param cell_index The cell index; -1 = the cell at the cursor.
     * @param delta -1 or +1.
     */
    void NotebookMoveCell(int cell_index, int delta);
    /**
     * @brief Moves the active pane's cursor to the first body row of a cell (its marker row
     * when the body is empty).
     * @param cell_index The cell index (clamped to the valid range).
     * @return True if the cursor moved.
     */
    bool NotebookGotoCell(int cell_index);
    /**
     * @brief Sets the interpreter used to launch notebook kernels (default "python3").
     * @param command The executable name/path.
     */
    void SetNotebookPython(const std::string &command) { notebook_python_ = command; }
    // Where an .Rmd chunk's plots are written as it finishes, as knitr's
    // fig.path: a prefix relative to the document ("figures/" -> the
    // document's figures/<label>-<n>.png, knitr's own names). "" stops it.
    // mep.opt.notebook_fig_path.
    void SetNotebookFigPath(const std::string &prefix) { notebook_fig_path_ = prefix; }
    // The file output `out_index` of cell `cell_index` is exported to
    // (knitr's <fig.path><label>-<n>.png), "" when it has none (not an
    // image, not an .Rmd, or export is off).
    std::string NotebookFigurePath(int buffer_id, int cell_index, int out_index);
    // A click on a plot: writes it out (to NotebookFigurePath, else a
    // scratch file) and shows it in the image viewer, in a split to the
    // right that later clicks reuse.
    void NotebookOpenFigure(int buffer_id, int cell_index, int out_index);
    // The kernels offered in every code cell's dropdown (see
    // NotebookKernelSpec). Replaces the whole registry; specs whose
    // command can't be found on PATH are dropped so the dropdown only
    // lists kernels that can actually run here. Kernel processes already
    // running keep going under their old spec until restarted.
    // Also re-run (by kBuiltinNotebook) whenever $PATH changes, since a
    // project's direnv environment arrives after startup; queued cells
    // waiting on a kernel then run.
    void SetNotebookKernels(std::vector<NotebookKernelSpec> specs);
    const std::vector<NotebookKernelSpec> &NotebookKernels() const { return notebook_kernels_; }
    // The kernel a notebook's cells run on when they don't pick one
    // (NotebookDefaultKernel over the registry); "" for a non-notebook.
    std::string NotebookDefaultKernelName(int buffer_id) const;
    // The kernel cell `cell_index` (or the cursor's cell when < 0)
    // effectively runs on: its own metadata.kernel, else the default.
    // "" when the buffer isn't a notebook or the index is out of range.
    std::string NotebookCellKernelName(int buffer_id, int cell_index);
    // Records `name` as the cell's kernel (its metadata.kernel, saved with
    // the file) and re-highlights the buffer so the cell body picks up
    // the kernel's language. `name` need not be registered -- a file may
    // name a kernel this machine lacks; running such a cell reports it.
    bool NotebookSetCellKernel(int buffer_id, int cell_index, const std::string &name);
    // Resident process state for one kernel name of a notebook, or
    // nullptr when it has never been started (or is a Script kernel).
    const NotebookSession::KernelProc *NotebookKernelState(int buffer_id, const std::string &name) const;
    // Treesitter filetype key for the cell containing buffer row `row`
    // (a code cell's kernel language; "md" for markdown), or "" for none
    // -- what the syntax chunk asks per `# %%` marker row.
    std::string NotebookCellLanguageAtRow(int buffer_id, int row);
    // Returns the half-open source-row range and kernel language for the code
    // cell containing `row`. Used by the LSP bridge to expose one cell as a
    // virtual language-server document; false for markers, markdown, and
    // rows outside a notebook code cell.
    bool NotebookCellLspContext(int buffer_id, int row, int *first_row, int *end_row, std::string *language);
    /**
     * @brief Records the renderer's current monospace advance width and line height, in
     * pixels. DrawPane reports them every frame before NotebookRefresh and the scroll-follow
     * pass, so every height a texture is reserved room for -- a notebook image output block
     * (NotebookImageSlots), an org inline image (OrgImageLayoutFor) -- matches what actually
     * gets drawn at the current font size.
     * @param char_width The monospace advance width, in pixels.
     * @param line_height The line height, in pixels.
     */
    void SetRenderCharMetrics(double char_width, double line_height) {
        if (char_width > 0.0) render_char_width_ = char_width;
        if (line_height > 0.0) render_line_height_ = line_height;
    }
    double RenderCharAspect() const { return render_char_width_ / render_line_height_; }
    /**
     * @brief Shuts down a notebook buffer's kernel and forgets its session (called when the
     * buffer is deleted).
     * @param buffer_id The notebook buffer.
     */
    void NotebookCloseSession(int buffer_id);
    /**
     * @brief Attaches an R Markdown notebook session to an already-loaded .Rmd text
     * buffer (a no-op when it has one) and restores its cached outputs.
     * @param buffer_id The .Rmd buffer.
     */
    void OpenRmdSession(int buffer_id);
    // True for a notebook session over an .Rmd buffer (NotebookFormat::Rmd).
    bool IsRmdNotebook(int buffer_id) const;
    // The code chunk containing the active pane's cursor in an .Rmd
    // notebook (header, body or closing fence), else -1 -- what decides
    // whether Shift+Enter / C-c C-c run a chunk or keep their usual meaning.
    int NotebookRmdChunkAtCursor();
    // Writes (or, with no outputs left, removes) an .Rmd notebook's output
    // cache file. A no-op for .ipynb, whose outputs live in the file itself.
    void NotebookWriteOutputCache(int buffer_id);
    // Unlike ResizeOfficeViewport, this DOES do the full scroll-follow
    // job itself (see SheetSession::scroll_row's own comment for why --
    // fixed-size grid cells need no font measurement) -- records
    // viewport_w/h and clamps scroll_row/scroll_col so the cursor cell
    // stays visible, no main.cpp-side follow-up call needed.
    /**
     * @brief Refreshes a sheet pane's display order and clamps scroll_disp/scroll_col so the cursor cell stays visible.
     * @param buffer_id The spreadsheet buffer id whose viewport changed.
     * @param w The grid box width in pixels.
     * @param h The grid box height in pixels -- the pane's content height MINUS the formula bar, not the whole thing.
     *
     * `h` excluding the formula bar is the contract, not a detail: the
     * caller used to pass the pane's full content height while the
     * renderer drew into that height minus the bar minus the column-letter
     * row, and the resulting two-or-three-row disagreement let the cursor
     * walk off the bottom of the drawn grid before scroll-follow noticed.
     * Both sides now split the box with the same function
     * (SheetMeasurePane), so there is one answer rather than two.
     */
    void ResizeSheetViewport(int buffer_id, int w, int h);
    // Non-const on purpose, called directly from main.cpp's DrawPane
    // (which only ever sees a `const SheetSession*` via GetSheet) --
    // mirrors EnsurePdfPagesRastered's own shape: on-demand mutation of
    // cached state (here, EvaluateCell's memoized CellValue) driven by
    // what's actually being rendered, not a side effect a const accessor
    // could hide. Returns an Empty CellValue if buffer_id/row/col don't
    // resolve to a real cell.
    /**
     * @brief Evaluates (and memoizes) a spreadsheet cell's value, mutating the cached formula state on demand.
     * @param buffer_id The spreadsheet buffer id.
     * @param row The cell's row index.
     * @param col The cell's column index.
     * @return The cell's evaluated value, or an Empty CellValue if the coordinates don't resolve to a real cell.
     */
    CellValue EvaluateSheetCell(int buffer_id, int row, int col);

    // --- Kanban board / Gantt chart panes (opened via ":Kanban"/":Gantt"
    // on a .org buffer -- see IsOrgBuffer). Unlike every doc-type block
    // above, these do NOT store an alternate binary model that blocks the
    // ordinary text-save path -- Buf().lines stays the buffer's real,
    // saved org text throughout (see org_doc.h's top comment); ":w" needs
    // no Kanban/Gantt-specific code at all, and undo/redo is the ordinary
    // PushUndo()/Undo()/Redo() every ReplaceLinesForLua-based mutation
    // below already goes through -- no separate snapshot stack like
    // PushUndoSheet/PushUndoOffice. ---
    /**
     * @brief Returns whether the given buffer currently shows its org content as a Kanban board.
     * @param buffer_id The buffer id to check.
     * @return True if org_view_mode_ for this buffer is Kanban.
     */
    bool IsKanbanViewActive(int buffer_id) const;
    /**
     * @brief Returns whether the given buffer currently shows its org content as a Gantt chart.
     * @param buffer_id The buffer id to check.
     * @return True if org_view_mode_ for this buffer is Gantt.
     */
    bool IsGanttViewActive(int buffer_id) const;
    /**
     * @brief Returns the KanbanSession for a buffer, if a Kanban view is active for it.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the KanbanSession, or nullptr if none exists.
     */
    const KanbanSession *GetKanban(int buffer_id) const;
    // Non-const on purpose -- main.cpp's UpdateKanbanMouseInteraction
    // writes drag/focus/drop-target UI state directly (mirrors
    // EvaluateSheetCell's own non-const-for-main.cpp-driven-mutation
    // shape), reserving the Kanban*/Gantt* methods below for the actual
    // org-text-mutating actions.
    /**
     * @brief Returns a mutable KanbanSession for a buffer, for main.cpp to write drag/focus/drop-target UI state.
     * @param buffer_id The buffer id to look up.
     * @return A pointer to the KanbanSession, or nullptr if none exists.
     */
    KanbanSession *GetKanbanMutable(int buffer_id);
    // Terminal mouse dispatch surface, called each frame from main.cpp's
    // UpdateTerminalMouseInteraction / HandleMouseWheel (free functions that
    // reach VTerm state only through g_editor). All take a buffer id and
    // 0-based live-grid cells; selection coords are converted to combined
    // scrollback+grid history internally so a highlight survives scrolling.
    bool TerminalChildWantsMouse(int buffer_id);  // MouseTracking() != Off
    bool TerminalChildAnyMotion(int buffer_id);   // tracking is ButtonEvent or AnyMotion
    void SendTerminalMouseAt(int buffer_id, int button, int col, int row, bool pressed, bool motion);
    void SetTerminalGridGeometry(int buffer_id, float grid_x, float grid_y, float cell_w, float cell_h, int cols,
                                 int rows);
    void TerminalSelectionPress(int buffer_id, int grid_col, int grid_row);
    void TerminalSelectionDrag(int buffer_id, int grid_col, int grid_row);
    bool TerminalSelectionRelease(int buffer_id);  // true iff a non-empty selection was copied
    void TerminalScrollToLive(int buffer_id);      // snap the scrollback view to the live tail
    void TerminalPasteById(int buffer_id);         // middle-click paste entry point
    /**
     * @brief Returns the GanttSession for a buffer, if a Gantt view is active for it.
     * @param buffer_id The buffer id to look up.
     * @return A const pointer to the GanttSession, or nullptr if none exists.
     */
    const GanttSession *GetGantt(int buffer_id) const;
    /**
     * @brief Returns a mutable GanttSession for a buffer, for main.cpp to write UI state.
     * @param buffer_id The buffer id to look up.
     * @return A pointer to the GanttSession, or nullptr if none exists.
     */
    GanttSession *GetGanttMutable(int buffer_id);

    // Column keyword list a Kanban board renders/navigates -- the parsed
    // outline's todo_keywords then done_keywords concatenated, in that
    // order. A plain read helper over KanbanSession::outline, so main.cpp's
    // DrawKanban/UpdateKanbanMouseInteraction and
    // HandleKanbanNormalInput/HandleKanbanInsertInput don't each duplicate
    // the concatenation.
    /**
     * @brief Returns the ordered list of Kanban column keywords (todo_keywords then done_keywords).
     * @param buffer_id The Kanban buffer id.
     * @return The column keyword names, in board order.
     */
    std::vector<std::string> KanbanColumns(int buffer_id) const;
    // Document-order indices into KanbanSession::outline.headlines whose
    // todo_keyword matches KanbanColumns(buffer_id)[column_index] -- i.e.
    // "which cards are in this column, top to bottom".
    /**
     * @brief Returns document-order indices of headlines whose todo_keyword matches the given column.
     * @param buffer_id The Kanban buffer id.
     * @param column_index Index into KanbanColumns(buffer_id) naming the column to list.
     * @return Indices into KanbanSession::outline.headlines for the cards in that column, top to bottom.
     */
    std::vector<int> KanbanCardsInColumn(int buffer_id, int column_index) const;
    // Document-order indices into GanttSession::outline.headlines that
    // have a SCHEDULED date (see org_doc.h/the plan's documented v1 gap:
    // a headline with no SCHEDULED at all isn't shown in the Gantt view).
    /**
     * @brief Returns document-order indices of headlines that have a SCHEDULED date, for Gantt rendering.
     * @param buffer_id The Gantt buffer id.
     * @return Indices into GanttSession::outline.headlines with a SCHEDULED date.
     */
    std::vector<int> GanttRows(int buffer_id) const;

    // ":Kanban"/":Gantt" ex-command bodies: parses (or re-parses, if a
    // session already exists for this buffer) Buf().lines into a fresh
    // OrgOutline and switches org_view_mode_ for CurrentBufferId(). A
    // status-message no-op if the current buffer isn't IsOrgBuffer().
    /**
     * @brief ":Kanban" ex-command body: (re-)parses the current buffer as an org outline and switches it to Kanban view.
     */
    void OpenKanbanView();
    /**
     * @brief ":Gantt" ex-command body: (re-)parses the current buffer as an org outline and switches it to Gantt view.
     */
    void OpenGanttView();
    // ":Org"/":Text" ex-command body -- sets org_view_mode_ back to Text
    // for CurrentBufferId(); the cached KanbanSession/GanttSession (if any)
    // is left in place so toggling back in doesn't lose scroll/zoom state.
    /**
     * @brief ":Org"/":Text" ex-command body: switches the current buffer back to plain Text view.
     */
    void CloseOrgView();

    // Every method below performs exactly one PushUndo() + Buf().lines
    // splice (via ReplaceLinesForLua's own erase/insert+PushUndo shape, or
    // a direct equivalent for a same-buffer line *move*), then re-parses
    // `outline` from the fresh lines -- see org_doc.h's top comment for
    // why the parsed outline is always rebuilt, never incrementally
    // patched. All operate on CurPane().buffer_id via Buf(), same
    // convention as PushUndoSheet/ReplaceLinesForLua -- callers (main.cpp)
    // must ensure the relevant pane is focused first.
    /**
     * @brief Moves a Kanban card to a different column by rewriting its headline's todo_keyword.
     * @param headline_index Document-order index of the headline (card) to move.
     * @param new_keyword The target column's todo/done keyword.
     */
    void KanbanSetCardColumn(int headline_index, const std::string &new_keyword);
    // Moves headline_index's whole subtree to sit immediately before
    // before_headline_index's subtree (or to the end of the buffer if
    // before_headline_index < 0). A no-op if either index is out of range
    // or before_headline_index falls *within* headline_index's own
    // subtree (would corrupt the move).
    /**
     * @brief Moves a card's whole headline subtree to sit immediately before another card's subtree.
     * @param headline_index Document-order index of the headline (card) to move.
     * @param before_headline_index Index of the headline to insert before, or negative to move to buffer end.
     */
    void KanbanMoveCardBefore(int headline_index, int before_headline_index);
    /**
     * @brief Renames a Kanban card by rewriting its headline's title text.
     * @param headline_index Document-order index of the headline (card) to rename.
     * @param new_title The new title text.
     */
    void KanbanRenameCard(int headline_index, const std::string &new_title);
    // Appends "* <column_keyword> <title>" as a new top-level headline at
    // the end of the buffer (v1 gap: no attempt to infer nesting
    // placement -- see the plan's documented scope boundaries). Returns the
    // new headline's index into KanbanSession::outline.headlines (always
    // the last entry, since it's appended at end-of-file) so a caller (the
    // "+ New Card" drag-drop handler) can immediately open it for rename.
    /**
     * @brief Appends a new top-level headline (card) at the end of the buffer in the given column.
     * @param column_keyword The todo/done keyword naming the column to place the new card in.
     * @param title The new card's title text.
     * @return The new headline's index into KanbanSession::outline.headlines.
     */
    int KanbanNewCard(const std::string &column_keyword, const std::string &title);
    /**
     * @brief Deletes a Kanban card by removing its headline (and subtree) from the buffer.
     * @param headline_index Document-order index of the headline (card) to delete.
     */
    void KanbanDeleteCard(int headline_index);
    // Enters Mode::KanbanInsert targeting a just-created card with an empty
    // edit buffer -- same end state as HandleKanbanNormalInput's 'i' path,
    // but callable from main.cpp's drag-and-drop-create flow (which must
    // enter insert mode itself right on drop, not wait for a key event).
    /**
     * @brief Enters Mode::KanbanInsert with an empty edit buffer targeting a just-created card.
     * @param headline_index Document-order index of the new headline (card) to rename.
     */
    void KanbanBeginRenameNewCard(int headline_index);

    // Column management: all three rewrite the file's single "#+TODO:"
    // line (inserting one, defaulting to {"TODO"}/{"DONE"}, if the file
    // has none yet -- EnsureOrgTodoLine below).
    //
    // No-op + status_message_ if `name` already names a column. Otherwise
    // appends to the TODO side (a new mid-pipeline stage, before any DONE
    // keywords) and returns its column index (KanbanColumns' concatenated
    // ordering).
    /**
     * @brief Adds a new Kanban column (mid-pipeline TODO stage), rewriting the file's "#+TODO:" line.
     * @param name The new column's keyword name.
     * @return The new column's index in KanbanColumns' concatenated ordering; unchanged behavior (no-op) if `name` already exists.
     */
    int KanbanAddColumn(const std::string &name);
    // column_index into KanbanColumns' concatenated ordering. Rewrites
    // every headline currently in this column (todo_keyword == the old
    // name) to the new keyword, then the "#+TODO:" line itself -- both
    // must happen together or a headline's keyword token would no longer
    // match anything ParseOrgOutline recognizes.
    /**
     * @brief Renames a Kanban column, rewriting every card currently in it plus the file's "#+TODO:" line.
     * @param column_index Index into KanbanColumns' concatenated ordering naming the column to rename.
     * @param new_name The column's new keyword name.
     */
    void KanbanRenameColumn(int column_index, const std::string &new_name);
    // Moves a column to the gap `before_column` in KanbanColumns' current
    // ordering (0 = before the first column; size() = after the last).
    // The TODO/DONE split stays at its existing position in that ordering,
    // so moving a column across it also changes whether Org treats it as a
    // done keyword.
    /**
     * @brief Moves a Kanban column to a new position in the column ordering, possibly crossing the TODO/DONE split.
     * @param column_index Index of the column to move.
     * @param before_column Target gap to move it to (0 = before the first column; size() = after the last).
     */
    void KanbanMoveColumn(int column_index, int before_column);
    // No-op + status_message_ if the column still has cards (deliberately
    // not auto-migrated or destructive -- see the plan) or if deleting it
    // would leave zero columns.
    /**
     * @brief Deletes a Kanban column, unless it still has cards or deleting it would leave zero columns.
     * @param column_index Index of the column to delete.
     */
    void KanbanDeleteColumn(int column_index);

    // Shifts both SCHEDULED and DEADLINE (whichever are present) by
    // delta_days -- a drag on the bar's body, preserving its duration.
    /**
     * @brief Shifts a Gantt headline's SCHEDULED and DEADLINE dates (whichever are present) by the same offset, preserving duration.
     * @param headline_index Document-order index of the headline to shift.
     * @param delta_days Number of days to shift by (may be negative).
     */
    void GanttShiftHeadline(int headline_index, int delta_days);
    // Resizes one edge (is_deadline=false moves SCHEDULED, true moves
    // DEADLINE) to land on new_day (an OrgDayNumber-style day-ordinal) --
    // a drag on the bar's left/right edge, or (is_deadline=true on a
    // headline with no DEADLINE yet) dragging a milestone's virtual right
    // edge to create one from scratch. A no-op for a headline with no
    // SCHEDULED at all (nothing to anchor a resize against) or (when
    // is_deadline is false) if new_day would land at or after the
    // existing DEADLINE.
    /**
     * @brief Resizes one edge of a Gantt bar (SCHEDULED or DEADLINE) to a new day, e.g. via edge-drag.
     * @param headline_index Document-order index of the headline to resize.
     * @param is_deadline False to move SCHEDULED, true to move (or create) DEADLINE.
     * @param new_day The target day, as an OrgDayNumber-style day-ordinal.
     */
    void GanttSetHeadlineDate(int headline_index, bool is_deadline, long long new_day);
    // Rewrites/creates a :PROGRESS: property in the headline's immediate
    // property drawer. Used by GanttNormal's `p` prompt.
    /**
     * @brief Sets a Gantt headline's progress percentage by rewriting its :PROGRESS: property.
     * @param headline_index Document-order index of the headline to update.
     * @param progress The progress percentage to store.
     */
    void GanttSetHeadlineProgress(int headline_index, int progress);
    // Enters Mode::GanttInsert to rename headline_index's title inline --
    // double-click on its label (or 'i') in the Gantt view.
    /**
     * @brief Enters Mode::GanttInsert to rename a headline's title inline.
     * @param headline_index Document-order index of the headline to rename.
     */
    void GanttBeginRename(int headline_index);
    /**
     * @brief Renames a Gantt headline by rewriting its title text.
     * @param headline_index Document-order index of the headline to rename.
     * @param new_title The new title text.
     */
    void GanttRenameHeadline(int headline_index, const std::string &new_title);

    // --- Lua-facing API (called from lua_env.cpp bindings) ---
    /**
     * @brief Returns the text of one buffer line, for Lua's mep.get_line().
     * @param row The 0-indexed line number.
     * @return The line's text, or an empty string if out of range.
     */
    std::string GetLineForLua(int row) const;  // 0-indexed
    /**
     * @brief Replaces the text of one buffer line, for Lua's mep.set_line().
     * @param row The 0-indexed line number.
     * @param text The new text for that line.
     */
    void SetLineForLua(int row, const std::string &text);
    /**
     * @brief Returns the current buffer's line count, for Lua's mep.line_count().
     * @return The number of lines in the current buffer.
     */
    int LineCountForLua() const;
    // One TODO/FIXME/HACK/NOTE occurrence (kBuiltinTodo, main.cpp): the
    // first match of `keyword` on `row`, [col_start, col_end) 0-indexed
    // like Decoration's own fields. The scanning half of Lua's own
    // mep.todo_mark_buffer -- kBuiltinTodo maps each match's keyword to a
    // glyph/hl via mep.todoscan_keywords (still Lua, user-configurable)
    // and calls mep.deco_add; the buffer scan itself lives here.
    struct TodoMatch {
        int row = 0;
        int col_start = 0;
        int col_end = 0;
        std::string keyword;
    };
    /**
     * @brief Scans the current buffer for TODO/FIXME/HACK/NOTE-style keyword occurrences.
     * @return The matches found, each with its row, column range, and matched keyword.
     */
    std::vector<TodoMatch> TodoScanMatches() const;
    // DAP breakpoints (kBuiltinDap, main.cpp): toggles a breakpoint at the
    // cursor's line in the current file and keeps the gutter decorations
    // (a filled-circle sign) in sync -- the state (per-file line list) and
    // toggle logic that used to be a Lua local `mep_dap_breakpoints` table
    // + hand-rolled linear scan. Lines are 1-indexed throughout, matching
    // mep.cursor()'s own convention and DAP's own `linesStartAt1` wire
    // format -- kBuiltinDap's mep.dap_start reads them back via
    // DapBreakpointLines to build a setBreakpoints request, so this stays
    // 1-indexed rather than converting to this header's usual 0-indexed
    // convention.
    /**
     * @brief Toggles a DAP breakpoint at the cursor's line in the current file, syncing the gutter decoration.
     */
    void DapToggleBreakpoint();
    /**
     * @brief Returns the 1-indexed breakpoint lines currently set for a file.
     * @param filename The file path to look up breakpoints for.
     * @return The 1-indexed line numbers with an active breakpoint.
     */
    std::vector<int> DapBreakpointLines(const std::string &filename) const;
    // TermSend registry (kBuiltinTermSend, main.cpp): which terminal
    // buffer each "source" buffer's mod1+CR sends its lines/selection to.
    // TermsendRegister validates `target` is a live terminal buffer
    // itself (notifying and returning false if not, matching the old Lua
    // mep.termsend_register's own contract exactly); TermsendTarget
    // re-checks liveness on every read rather than caching, so a target
    // buffer that got closed/repurposed since registration correctly
    // reads back as "none" (0) without needing to be explicitly
    // unregistered first.
    /**
     * @brief Registers `target` as the terminal buffer that `source`'s mod1+CR sends lines/selection to.
     * @param source The source buffer id.
     * @param target The terminal buffer id to send to; must be a live terminal buffer.
     * @return True if registration succeeded, false (and notifies) if `target` isn't a live terminal buffer.
     */
    bool TermsendRegister(int source, int target);
    /**
     * @brief Returns the terminal buffer currently registered for a source buffer, re-checking liveness.
     * @param source The source buffer id to look up.
     * @return The registered terminal buffer id, or 0 if none is registered or it's no longer alive.
     */
    int TermsendTarget(int source) const;  // 0 = none registered/alive
    /**
     * @brief Unregisters any terminal-send target for a source buffer.
     * @param source The source buffer id to unregister.
     */
    void TermsendUnregister(int source);
    /**
     * @brief Returns the terminal buffers in the active tab's panes, as candidate termsend targets.
     * @return The candidate terminal buffer ids.
     */
    std::vector<int> TermsendCandidates() const;  // terminal buffers in the active tab's panes
    // Activity-bar Todo panel persistence (kBuiltinActivityBar, main.cpp).
    // Two backing formats, picked by `path`'s extension:
    //   - "*.org" (the default, the project's TODO.org): every keyworded
    //     headline is one item, and saving applies the panel's changes as
    //     surgical edits (OrgTodoListItems/OrgTodoListApply, org_doc.h) so
    //     notes, plain headlines and the "#+TODO:" line survive. If that
    //     file is open in a buffer, the buffer is the source of truth:
    //     loads read its live (possibly unsaved) lines, and saves edit the
    //     buffer (one undo step) and write it to disk only if it had no
    //     pending changes of its own -- the sidebar never silently saves
    //     the user's unrelated in-progress edits.
    //   - anything else: the panel's original "0|text\n"/"1|text\n" line
    //     format, whole-file rewrite, no escaping of embedded '|'/newlines
    //     (kept exactly for anyone still pointing mep.activity_todo_file
    //     at their old .mep_todos.txt).
    using ActivityTodoItem = OrgTodoItem;
    /**
     * @brief Loads the Activity-bar Todo panel's items from an org file (live buffer preferred) or a "0|text\n"-format file.
     * @param path The file path to read.
     * @return The loaded todo items, in file order.
     */
    std::vector<ActivityTodoItem> ActivityTodoLoad(const std::string &path) const;
    /**
     * @brief Writes the Activity-bar Todo panel's items back: minimal edits for an org file (through its open buffer, if any), whole-file rewrite otherwise.
     * @param path The file path to write.
     * @param items The todo items to persist, in order.
     */
    void ActivityTodoSave(const std::string &path, const std::vector<ActivityTodoItem> &items);
    // Todo sidebar edits beyond the checklist model (kBuiltinActivityBar's
    // Enter = clock start/stop and 'e' = retitle): org files only -- the
    // legacy "0|text" format has no headline to clock or retitle, so the
    // panel edits its items and ActivityTodoSaves those instead. All go
    // through the same live-buffer-else-file rule as ActivityTodoLoad/
    // ActivityTodoSave (ReadLinesForPath/WriteLinesForPath), over org_doc.h's
    // OrgClockStartLines/OrgClockStopLines/OrgTodoListRetitle.
    struct ActivityTodoClock {
        int line = -1;              // 0-based line of the clocked headline; -1 = no clock running
        std::string start_ts;       // the open CLOCK line's bracketed start body
        long long start_epoch = 0;  // that start as local-time Unix seconds (0 if unparsable)
        std::string title;          // the clocked headline's title (keyword/priority/tags stripped)
    };
    /**
     * @brief Reports the running clock in an org todo file, if any.
     * @param path The org file to scan (live buffer preferred).
     * @return The running clock; `line == -1` when none is open.
     */
    ActivityTodoClock ActivityTodoClockStatus(const std::string &path) const;
    /**
     * @brief Starts a clock under a headline of an org todo file (refused while another clock is open there).
     * @param path The org file to edit.
     * @param line The 0-based line of the headline to clock.
     * @return True if a CLOCK line was written.
     */
    bool ActivityTodoClockStart(const std::string &path, int line);
    /**
     * @brief Stops the running clock in an org todo file.
     * @param path The org file to edit.
     * @return The elapsed whole minutes, or -1 when no clock was open.
     */
    int ActivityTodoClockStop(const std::string &path);
    /**
     * @brief Retitles a keyworded headline of an org todo file, keeping its keyword, priority and tags.
     * @param path The org file to edit.
     * @param line The 0-based line of the headline.
     * @param text The new title.
     * @return True if the headline was rewritten.
     */
    bool ActivityTodoRetitle(const std::string &path, int line, const std::string &text);
    /**
     * @brief Tags a keyworded headline of an org todo file :ARCHIVE:, hiding it (and its subtree) from the panel.
     * @param path The org file to edit.
     * @param line The 0-based line of the headline.
     * @return True if the headline was rewritten.
     */
    bool ActivityTodoArchive(const std::string &path, int line);
    /**
     * @brief Moves a keyworded headline of an org todo file past its previous or next sibling, subtree and all.
     * @param path The org file to edit.
     * @param line The 0-based line of the headline to move.
     * @param delta -1 to swap with the previous sibling, +1 for the next.
     * @return The headline's line index after the move, or -1 if it couldn't move (no such sibling, or a stale/non-headline `line`).
     */
    int ActivityTodoMove(const std::string &path, int line, int delta);
    // Inverse of ReadLinesForPath, ActivityTodoSave's own write rule
    // factored out: an open buffer for `path` gets its lines replaced as
    // one undo step and is written to disk only if it had no pending
    // edits of its own; otherwise the file is rewritten directly.
    /**
     * @brief Writes a whole file's lines back, through its open buffer when there is one.
     * @param path The file to write.
     * @param updated The new full text, one entry per line.
     * @return True if the buffer was updated or the file written.
     */
    bool WriteLinesForPath(const std::string &path, const std::vector<std::string> &updated);
    // Activity-bar Tests panel: which lines of a test run's combined
    // stdout/stderr look like a failure (case-insensitive "fail"
    // substring), 1-indexed to match the original Lua's own ipairs index
    // (kBuiltinActivityBar's widget id is 'f' .. index).
    struct ActivityTestFailureLine {
        int index = 0;
        std::string line;
    };
    /**
     * @brief Finds which lines of a test run's combined output look like failures.
     * @param output The combined stdout/stderr lines of a test run.
     * @return The matching lines, 1-indexed, in file order.
     */
    std::vector<ActivityTestFailureLine> ActivityTestFailureLines(const std::vector<std::string> &output) const;
    // Syntax highlighting fallback lexer (kBuiltinSyntax, main.cpp): for a
    // filetype with no vendored Treesitter grammar, a hand-rolled per-line
    // scan (comment-prefix / quoted-string / number / keyword-list) over
    // the *current* buffer, adding decorations into `ns` directly --
    // ported from the Lua mep_syntax_scan_line + its per-line driver loop
    // in one pass rather than round-tripping each line's matches back
    // through a Lua table first. `keywords`/`comment_prefix` come from the
    // still-Lua-configurable mep.syntax_keywords[ft]/
    // mep.syntax_comment_prefix[ft] tables.
    /**
     * @brief Runs the hand-rolled fallback lexer over the current buffer for filetypes with no Treesitter grammar.
     * @param ns The decoration namespace to add highlights into.
     * @param keywords The filetype's configured keyword list.
     * @param comment_prefix The filetype's line-comment prefix.
     */
    void SyntaxHighlightFallback(int ns, const std::vector<std::string> &keywords, const std::string &comment_prefix);
    // A .csv shown as text: each column in its own colour (cycling), the
    // commas and quotes dimmed, so a column can be followed down the file
    // the way the grid shows it. Quote state carries across lines, so a
    // quoted field with a newline in it keeps its column's colour.
    void SyntaxHighlightCsv(int ns);
    // Org emphasis markup (*bold*//italic//_underline_/+strike+/=verbatim=/
    // ~code~) over the *current* buffer, added into `ns` -- ported from
    // the Lua mep_org_scan_emphasis + mep_syntax_highlight_org_emphasis
    // (kBuiltinSyntax, main.cpp), including their exact word-boundary
    // marker-open/close rules and the #+begin_X/#+end_X block skip (a
    // literal block's own '_'/'*' characters were never meant to be
    // reinterpreted as emphasis).
    /**
     * @brief Scans the current buffer for org emphasis markup and adds decorations for it.
     * @param ns The decoration namespace to add highlights into.
     */
    // With `only_rows`: re-run for just those rows (0-based), replacing
    // their decorations in `ns` -- for a cursor move, where only the row
    // the cursor left and the one it entered change (the cursor's row is
    // left unconcealed). Needs the full scan's per-row state for the text
    // as it is now; returns false (doing nothing) when that is stale.
    bool OrgHighlightEmphasis(int ns, const std::vector<int> *only_rows = nullptr);
    // Markdown (kBuiltinMarkdown, main.cpp), directly bound as the exact
    // same mep.* names the Lua functions they replace used to have (no
    // wrapper needed -- each is now fully self-contained in C++):
    // toggles a `- [ ]`/`- [x]`-style checkbox on the cursor's line,
    // notifying (like the original) if there isn't one there.
    /**
     * @brief Toggles a `- [ ]`/`- [x]`-style checkbox on the cursor's line, notifying if none is present.
     */
    void MdToggleCheckbox();
    // Recomputes every 'markdown'-provider fold (fenced code blocks +
    // heading-nesting) over the current buffer -- bound directly as
    // mep.md_fold.
    /**
     * @brief Recomputes every markdown fold (fenced code blocks and heading nesting) over the current buffer.
     */
    void MdComputeFolds();
    // GFM pipe-table align/insert-row/insert-col -- bound directly as
    // mep.md_table_align/mep.md_table_insert_row/mep.md_table_insert_col.
    // InsertRow/InsertCol both call MdTableAlign() themselves at the end,
    // matching the original Lua's own call chain.
    /**
     * @brief Aligns the GFM pipe table touching the cursor.
     */
    void MdTableAlign();
    /**
     * @brief Inserts a new row into the GFM pipe table at the cursor, then realigns it.
     */
    void MdTableInsertRow();
    /**
     * @brief Inserts a new column into the GFM pipe table at the cursor, then realigns it.
     */
    void MdTableInsertCol();
    // Link/emphasis concealment scan over the current buffer, adding
    // virt_overlay decorations into `ns` for every span found (skipping
    // fenced code blocks and the cursor's own line, which always renders
    // raw) -- the namespace's own create/clear and the auto/filetype
    // gating stay in kBuiltinMarkdown's mep.md_conceal (this is its
    // mep.md_conceal_scan call, once those checks pass).
    /**
     * @brief Scans the current buffer for markdown link/emphasis spans to conceal and adds overlay decorations for them.
     * @param ns The decoration namespace to add the concealment overlays into.
     */
    void MdConceal(int ns);
    // Completion (kBuiltinCompletion, main.cpp) -- only the pieces with
    // no LSP-state dependency: the two "add candidates" scans and the
    // final sort+cap. The LSP source itself, snippet-trigger source, and
    // the overall per-word-position dispatch all stay Lua (deep coupling
    // with kBuiltinLsp's/kBuiltinOrgPolyglot's own private state --
    // LUA_TO_CPP_PLAN.md's Phase LSP territory, not this one).
    //
    // Every buffer word (`[A-Za-z0-9_]+` run) longer than `prefix` and
    // starting with it, first-occurrence order, deduplicated *within this
    // scan only* -- the caller still needs to filter the result against
    // its own already-claimed (e.g. by a snippet trigger name) set itself.
    /**
     * @brief Finds every buffer word starting with `prefix` and longer than it, for completion candidates.
     * @param prefix The prefix text already typed before the cursor.
     * @return The matching words, in first-occurrence order, deduplicated within this scan.
     */
    std::vector<std::string> CompletionScanBufferWords(const std::string &prefix) const;
    // mep_completion_path_prefix's own port: does the text just before
    // `prefix` on `line` look like a filesystem path (`/`-triggered, a
    // leading-`.` dotfile/relative path, or inside a require(/import /
    // from  string) -- `col` is mep.cursor()'s own 1-indexed convention
    // (this only ever reads it, doesn't touch cursor state). Returns
    // found=false if it doesn't.
    struct CompletionPathPrefix {
        bool found = false;
        std::string dir;
        std::string base;
    };
    /**
     * @brief Checks whether the text just before `prefix` on `line` looks like a filesystem path.
     * @param prefix The completion prefix text already typed before the cursor.
     * @param col The 1-indexed cursor column (mep.cursor()'s convention).
     * @param line The full text of the current line.
     * @return The resolved directory/base if it looks like a path, with found=false otherwise.
     */
    CompletionPathPrefix CompletionPathPrefixFor(const std::string &prefix, int col, const std::string &line) const;
    // Snippet expansion + tabstop jumping (kBuiltinSnippetsParts, main.cpp) --
    // the template parser, the splice and the tabstop session state machine
    // live here in C++; the snippet *bodies themselves* (mep.snippets,
    // mep.autosnippets) stay Lua data, and mep.snippet_expand / the
    // autosnippet poller / the completion-accept hook (main.cpp) only
    // derive a body and the before/after text, then call SnippetSplice.
    //
    // Template syntax (one string per line): `$N`, `${N}`, `${N:default}`
    // (braces inside the default may nest, `\$` is a literal dollar),
    // `${N|a,b,c|}` a choice stop whose text cycles through a fixed list,
    // and `$0`/`${0}` the exit point. A number used twice makes the later
    // occurrences *mirrors* of the first: they copy its text live as it is
    // typed (`\begin{${1:env}}` ... `\end{$1}`). Without an explicit `$0`
    // the exit is just past the last character of the expansion.
    //
    // A position is tracked as live text, not a snapshot: every edit made
    // while a session is open (typing, Backspace, undo, a nested
    // expansion) is recovered by diffing the buffer against the copy taken
    // at the previous sync (SnippetSync), and each stop is moved through
    // that edit -- see SnippetMapPos for the gravity rules.
    struct SnipPos {
        int row = 0;  // 0-indexed buffer row
        int col = 0;  // byte column
        bool operator==(const SnipPos &o) const { return row == o.row && col == o.col; }
        bool operator<(const SnipPos &o) const { return row < o.row || (row == o.row && col < o.col); }
        bool operator<=(const SnipPos &o) const { return !(o < *this); }
    };
    // One contiguous replacement: [start, old_end) became [start, new_end).
    struct SnipEdit {
        SnipPos start, old_end, new_end;
    };
    struct SnippetStop {
        int num = 0;  // 0 = the exit point, always the session's last stop
        SnipPos s, e;
        std::vector<std::string> choices;  // non-empty = a choice stop
        int choice = 0;
    };
    struct SnippetMirror {
        int num = 0;
        SnipPos s, e;
    };
    // One expanded snippet. Sessions nest: expanding inside a stop pushes a
    // child whose exit leads back into that stop.
    struct SnippetSession {
        int buffer_id = -1;
        std::vector<SnippetStop> stops;  // ordered by num, the exit (num 0) last
        std::vector<SnippetMirror> mirrors;
        int index = 0;                   // into stops
        SnipPos region_s, region_e;      // the whole expansion
    };
    /**
     * @brief Splices an expanded snippet body into the buffer and jumps to its first tabstop.
     * @param row The 0-indexed row where body[0] lands.
     * @param before The text surrounding the trigger, to prepend before the first body line.
     * @param after The text surrounding the trigger, to append after the last body line.
     * @param body The snippet's template lines to splice in. Continuation lines get the
     *             leading whitespace of `before` prepended, so a multi-line body keeps the
     *             trigger line's indentation.
     */
    void SnippetSplice(int row, const std::string &before, const std::string &after,
                        const std::vector<std::string> &body);
    /**
     * @brief Moves to the tabstop `delta` positions from the current one in the innermost snippet.
     * @param delta The number of tabstops to move (1 = next, -1 = previous). Moving onto the
     *              exit point ends that session; moving back past a nested snippet's first
     *              stop returns to its parent.
     */
    void SnippetJump(int delta);
    /**
     * @brief Returns whether the cursor is inside a live snippet session (so Tab would jump).
     * @return True if a session's region contains the cursor; sessions the cursor has left are dropped.
     */
    bool SnippetActive();
    /**
     * @brief Tab/Shift-Tab inside a snippet: jumps if the cursor is in a live session.
     * @param back True for Shift-Tab (previous stop).
     * @return True if the key was consumed by a jump.
     */
    bool SnippetTabJump(bool back);
    /**
     * @brief Cycles the active choice stop's text through its list.
     * @param dir 1 for the next choice, -1 for the previous.
     * @return True if a choice stop was active and its text changed.
     */
    bool SnippetChoiceCycle(int dir);
    /**
     * @brief Returns whether the innermost session's current stop is a choice stop.
     * @return True while a choice stop is active.
     */
    bool SnippetChoiceActive();
    /**
     * @brief Re-derives every open session's stop positions from the edits made since the last sync.
     */
    void SnippetSync();
    /**
     * @brief Drops every snippet session and its decorations.
     */
    void SnippetClear();
    /**
     * @brief Maps a position through a replacement edit.
     * @param p The position before the edit.
     * @param ed The edit.
     * @param right_gravity Whether a position at an insertion point moves past the inserted text.
     * @return The position after the edit.
     */
    static SnipPos SnippetMapPos(SnipPos p, const SnipEdit &ed, bool right_gravity);
    /**
     * @brief Finds the single contiguous edit that turns `a` into `b`.
     * @param a The text before.
     * @param b The text after.
     * @param cursor_hint If non-null, the cursor in `b`; the edit is assumed to end there when ambiguous.
     * @param out The edit found.
     * @return False if `a` and `b` are identical.
     */
    static bool SnippetDiff(const std::vector<std::string> &a, const std::vector<std::string> &b,
                            const SnipPos *cursor_hint, SnipEdit *out);
    /**
     * @brief Parses snippet template lines into plain text plus stop/mirror positions.
     * @param body The template lines.
     * @param lines_out The expanded text, one string per template line.
     * @param stops_out The stops, positions relative to the body (row = template line).
     * @param mirrors_out The mirrors, positions relative to the body.
     */
    static void SnippetParse(const std::vector<std::string> &body, std::vector<std::string> *lines_out,
                             std::vector<SnippetStop> *stops_out, std::vector<SnippetMirror> *mirrors_out);
    /**
     * @brief Called before an Insert-mode key is processed: a selected placeholder is replaced by typing.
     * @param key The ProcessInsertKey key code.
     * @return True if the key was consumed (Backspace/Delete on a selected placeholder).
     */
    bool SnippetBeforeInsertKey(int key);
    /**
     * @brief Number of printable characters typed in Insert mode since startup.
     * @return The counter; the autosnippet poller watches it to see a keystroke that shrank the line.
     */
    long long InsertTypedCount() const { return insert_typed_count_; }
    // What mep.snippet_info() reports: the innermost session's current stop.
    struct SnippetInfo {
        int depth = 0;  // open sessions, 0 = none
        int num = 0;    // the current stop's $N
        SnipPos s, e;
        bool selected = false;  // its placeholder is selected (typing replaces it)
        bool choice = false;
    };
    /**
     * @brief Describes the innermost snippet session's current stop (after a sync).
     * @return The session depth and current stop; depth 0 when no snippet is open.
     */
    SnippetInfo SnippetInfoNow();
    // Picker file preview (kBuiltinPickerSources, main.cpp): reads up to
    // `max_lines` of `path` and sets it as the picker's preview pane text
    // (SetPickerPreview) -- mep_picker_preview_file's own port, including
    // its exact "(cannot open PATH)"/"..." truncation-marker messages.
    // Bound directly as mep.picker_preview_file.
    /**
     * @brief Reads up to `max_lines` of `path` and sets it as the picker's preview pane text.
     * @param path The file path to preview.
     * @param max_lines The maximum number of lines to read.
     */
    void PreviewFile(const std::string &path, int max_lines, bool visual = false);
    // File tree (kBuiltinFileTree, main.cpp): the recursive directory
    // walk (mep_tree_build_widgets' own traversal half, port of --
    // hidden/gitignore filtering, expand-state-driven recursion into
    // expanded directories, dirs-first-then-alpha ordering) flattened
    // into one depth-first row list in a single call, instead of the
    // original's recursive-with-side-effects Lua function. The
    // expand/gitignore *state* itself (mep_tree_expanded/mep_tree_ignored)
    // stays Lua -- it's mutated from widget on_click closures, which need
    // Lua refs regardless -- so it's passed in fresh each call rather
    // than mirrored onto Editor.
    struct FileTreeRow {
        std::string full_path;
        std::string name;
        bool is_dir = false;
        int depth = 0;
        bool expanded = false;  // only meaningful when is_dir
    };
    /**
     * @brief Builds the file tree's flattened, depth-first row list for `root`, honoring expand/hidden/ignore state.
     * @param root The root directory to walk.
     * @param expanded_paths The directory paths currently expanded in the tree.
     * @param show_hidden Whether hidden (dotfile) entries should be included.
     * @param ignored_relpaths Paths (relative to root) that gitignore filtering excludes.
     * @return The flattened rows, dirs-first-then-alpha, in depth-first order.
     */
    std::vector<FileTreeRow> BuildFileTreeRows(const std::string &root,
                                                const std::vector<std::string> &expanded_paths, bool show_hidden,
                                                const std::vector<std::string> &ignored_relpaths) const;
    // First of README.mepml/README.org/README.md/README.txt/README present
    // as a file (not a dir) directly in `dir` -- empty string if none
    // match. mep_project_readme_path's own port (kBuiltinFileTree).
    /**
     * @brief Finds the first README.mepml/README.org/README.md/README.txt/README file directly inside `dir`.
     * @param dir The directory to search (non-recursively).
     * @return The matching file's path, or an empty string if none match.
     */
    std::string ProjectReadmePath(const std::string &dir) const;
    // Colorizer (kBuiltinTextTools, main.cpp): scans the current buffer
    // for #RRGGBBAA/#RRGGBB/#RGB hex literals, rgb()/rgba() calls, and
    // CSS3/SVG named colors, adding a swatch decoration for each --
    // mep.colorize's own port, including its exact overlap-avoidance
    // order (8-hex claims first, 6-hex only if unclaimed, 3-hex only if
    // unclaimed and doesn't itself claim, rgb()/rgba() and named colors
    // both independent of the claim-tracking). Bound directly as
    // mep.colorize -- owns its own namespace create/clear, nothing left
    // in Lua to wrap.
    /**
     * @brief Scans the current buffer for hex/rgb()/rgba()/named color literals and adds a swatch decoration for each.
     */
    void Colorize();
    // URL detection (kBuiltinTextTools): the URL-shaped span scan
    // (mep.nvim's own MEP_URL_PATTERN) -- UrlUnderCursor bound directly
    // as mep.url_under_cursor (returns "" for none, matching the
    // original's nil); ListUrls is mep.list_urls_scan, still wrapped by
    // a thin Lua mep.list_urls that opens the picker over the result.
    /**
     * @brief Finds the URL-shaped span under the cursor, if any.
     * @return The URL text, or an empty string if the cursor isn't on one.
     */
    std::string UrlUnderCursor() const;
    /**
     * @brief Scans the current buffer for every URL-shaped span.
     * @return The list of URLs found, in buffer order.
     */
    std::vector<std::string> ListUrls() const;
    // Git gutter (kBuiltinGit, main.cpp) -- unlike earlier phases, this
    // one moves the *async orchestration itself* to C++, not just a
    // synchronous helper Lua calls into: JobManager::Spawn already takes
    // real std::function callbacks (see LUA_TO_CPP_PLAN.md's "async is
    // not actually the blocker" note), so `git show`'s on_exit runs pure
    // C++ -- no Lua ref stored or invoked anywhere in this path. State
    // (git_signs_, below -- one cached diff per buffer) moved off
    // Lua-local tables onto Editor for the same reason. `base` (a git revision -- HEAD, a
    // branch, a SHA) is still read from the Lua-configurable
    // mep.git_gutter_base each call rather than cached here, matching
    // this plan's usual "config stays Lua, passed in as a parameter"
    // convention -- kBuiltinGit's own mep.git_gutter_refresh is now a
    // one-line wrapper threading that global through.
    /**
     * @brief Asynchronously diffs the current buffer against `base` and refreshes the git gutter hunks.
     * @param base The git revision (a branch, HEAD, or a SHA) to diff against; empty means the index.
     */
    void GitGutterRefresh(const std::string &base);
    /**
     * @brief Asynchronously diffs one specific buffer against `base` and refreshes its git gutter hunks.
     * @param buffer_id The buffer to diff; ignored if it has no filename.
     * @param base The git revision to diff against; empty means the index.
     */
    void GitGutterRefreshBuffer(int buffer_id, const std::string &base);
    // Whether a buffer's own Buffer::lines actually hold the text of the
    // file it is named after -- false for every viewer pane, whose lines
    // are a dummy single empty line (or none at all) while the real
    // content lives in its own session (see SaveFile's own "an image/PDF
    // buffer's Buffer::lines is a dummy single empty line" guard, and
    // OpenHtmlInPlace, which clears them outright).
    //
    // Nothing that diffs a buffer against a revision of its file may run
    // on one of these: the two sides have nothing to do with each other.
    // The git gutter used to, and on a PDF tracked in git the result was
    // a ~20-second frame -- `git show HEAD:book.pdf` handed back 15MB of
    // binary, JobManager split it into 66,000 "lines", and MyersDiffHunks
    // was asked to diff all of them against one empty line.
    bool BufferHasFileText(int buffer_id) const;
    // The always-on driver behind mep.git_gutter_auto: called once per
    // frame, it re-diffs the *current* buffer only when something has
    // actually changed since its last diff (a different buffer is
    // focused, the text was edited, the base ref moved, the whole-line
    // tint was toggled) and never more often than kGitGutterDebounceSec,
    // since each recompute is a `git show` subprocess. The steady-state
    // cost when nothing changed is one hash lookup and two int compares
    // -- cheap enough to sit on the frame hook, which the old
    // mep.on_buffer_changed wiring was not: that fired only on edits, so
    // the gutter went stale the moment you switched buffers.
    /**
     * @brief Per-frame git-gutter driver: re-diffs the current buffer only when its cached diff is stale.
     * @param base The git revision to diff against.
     * @param line_hl Whether hunk rows also get a whole-line background tint.
     */
    void GitGutterTick(const std::string &base, bool line_hl);
    // Drops every buffer's cached diff so the next GitGutterTick
    // recomputes it -- for when the *repository* moved under the
    // unchanged buffer text (a commit, a checkout, a stage/unstage from
    // the git panel), which nothing in the buffer's own state reflects.
    /**
     * @brief Invalidates every buffer's cached git-gutter diff so the next tick recomputes it.
     */
    void GitGutterInvalidate();
    /**
     * @brief Removes every buffer's git-gutter marks and drops the cached diffs (`:MepGitGutter off`).
     */
    void GitGutterClear();
    /**
     * @brief Summarizes the current buffer's git hunks for a statusline.
     * @return "+a ~c -d" over the non-zero counts, or "" when the buffer has no hunks (or no diff at all).
     */
    std::string GitGutterSummary() const;
    // 1-indexed target row, or 0 if there are no hunks at all -- the
    // find-next/prev-hunk-relative-to-cursor half of mep.git_next_hunk/
    // mep.git_prev_hunk; the cursor move + opt-in preview-on-jump stay a
    // thin Lua wrapper (mep.git_hunk_preview_on_jump is a user-toggleable
    // global).
    /**
     * @brief Finds the git hunk after the cursor's current row.
     * @return The 1-indexed target row, or 0 if there are no hunks.
     */
    int GitNextHunkRow() const;
    /**
     * @brief Finds the git hunk before the cursor's current row.
     * @return The 1-indexed target row, or 0 if there are no hunks.
     */
    int GitPrevHunkRow() const;
    // The hunk-under-cursor's diff-format preview text ("(empty hunk)"
    // for a zero-line hunk, matching the original), or found=false if the
    // cursor isn't on a hunk -- kBuiltinGit's own mep.git_preview_hunk_text.
    /**
     * @brief Builds the diff-format preview text of the git hunk under the cursor.
     * @return The preview text ("(empty hunk)" for a zero-line hunk), with found=false if the cursor isn't on a hunk.
     */
    std::pair<bool, std::string> GitPreviewHunkText() const;
    // Reverts the hunk under the cursor's lines back to `base`'s version,
    // then re-runs GitGutterRefresh(base).
    /**
     * @brief Reverts the git hunk under the cursor back to `base`'s version and refreshes the gutter.
     * @param base The git revision to revert the hunk's lines back to.
     */
    void GitResetHunk(const std::string &base);
    // Builds a minimal single-hunk unified diff for the hunk under the
    // cursor and applies it with `git apply --cached --unidiff-zero -`
    // (JobManager::Spawn + WriteStdin + CloseStdin directly -- no Lua ref
    // needed for on_exit either). Bound directly as mep.git_stage_hunk,
    // no wrapper.
    /**
     * @brief Stages the git hunk under the cursor via `git apply --cached --unidiff-zero -`.
     */
    void GitStageHunk();
    // mep_org_current_headline_row's own port: the nearest headline at or
    // above `row` (1-indexed; 0 means "use the cursor's own row"), 0 if
    // none. mep_org_subtree_end's own port: the exclusive end of `row`'s
    // subtree (the next headline at level <= `row`'s own, or
    // line_count()+1) -- `row` must itself already be a valid headline
    // row, same undocumented precondition the original had (every real
    // call site already guarantees this by construction).
    /**
     * @brief Finds the nearest org headline at or above `row`.
     * @param row The 1-indexed row to search from (0 means the cursor's own row).
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     * @return The headline's 1-indexed row, or 0 if none is found.
     */
    int OrgCurrentHeadlineRow(int row, const std::vector<std::string> &todo_keywords) const;
    /**
     * @brief Finds the exclusive end row of the org subtree rooted at the headline on `row`.
     * @param row The 1-indexed row of a valid headline.
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     * @return The next headline row at or above `row`'s level, or line_count()+1 if none.
     */
    int OrgSubtreeEnd(int row, const std::vector<std::string> &todo_keywords) const;
    // kBuiltinOrgClock's own port (LUA_TO_CPP_PLAN.md Phase 5). Starts a
    // clock on the headline at/above the cursor: warns if one is already
    // running anywhere in the buffer, else inserts (or appends to an
    // existing) :LOGBOOK: drawer under that headline with an open
    // "CLOCK: [now]" line. mep.org_clock_effort stays a thin Lua wrapper
    // (it's just a one-line call into OrgPropertyGet + OrgCurrentHeadlineRow,
    // not worth its own binding).
    /**
     * @brief Starts an org clock on the headline at/above the cursor, warning if one is already running.
     */
    void OrgClockIn();
    // Finds the (first) open "CLOCK: [ts]" line in the buffer, closes it
    // with "--[now] =>  H:MM", and reports the duration.
    /**
     * @brief Closes the first open org clock line in the buffer and reports its duration.
     */
    void OrgClockOut();
    // Total clocked minutes across lines [a, b] (1-indexed, inclusive) --
    // mep_org_clock_minutes_in_range's own port.
    /**
     * @brief Totals the clocked minutes recorded across a range of lines.
     * @param a The 1-indexed start line, inclusive.
     * @param b The 1-indexed end line, inclusive.
     * @return The total clocked minutes in [a, b].
     */
    int OrgClockMinutesInRange(int a, int b) const;
    // One "indent + title  H:MM" entry per headline with clocked time,
    // used by kBuiltinOrgClock's thin mep.org_clock_table() wrapper to
    // build the mep.picker_open items list (picker itself stays Lua glue).
    /**
     * @brief Builds a "indent + title  H:MM" entry per headline with clocked time.
     * @return The clock table entries, for the clock table picker.
     */
    std::vector<std::string> OrgClockTableItems() const;
    // kBuiltinOrg's own mep.org_property_get/set/remove: reads/writes a
    // ":PROPERTIES: ... :END:" drawer entry under the headline at `row`
    // (<=0 means "use the nearest headline at/above the cursor", same
    // convention as OrgCurrentHeadlineRow). `key` is matched
    // case-insensitively, matching the original's `k:upper() ==
    // key:upper()`. Ported opportunistically while working the org
    // cluster (Phase 5): small, self-contained, and unblocks
    // mep.org_clock_effort/mep.org_drill_grade, which are otherwise thin
    // wrappers around a still-Lua property store.
    /**
     * @brief Reads a key's value from the :PROPERTIES: drawer under a headline.
     * @param row The 1-indexed headline row (<=0 means the nearest headline at/above the cursor).
     * @param key The property key to look up (matched case-insensitively).
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     * @return The property's value, with found=false if the key isn't present.
     */
    std::pair<bool, std::string> OrgPropertyGet(int row, const std::string &key,
                                                 const std::vector<std::string> &todo_keywords) const;
    /**
     * @brief Writes a key/value entry into the :PROPERTIES: drawer under a headline, creating it if needed.
     * @param row The 1-indexed headline row (<=0 means the nearest headline at/above the cursor).
     * @param key The property key to write (matched case-insensitively).
     * @param value The value to store.
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     */
    void OrgPropertySet(int row, const std::string &key, const std::string &value,
                         const std::vector<std::string> &todo_keywords);
    /**
     * @brief Removes a key's entry from the :PROPERTIES: drawer under a headline.
     * @param row The 1-indexed headline row (<=0 means the nearest headline at/above the cursor).
     * @param key The property key to remove (matched case-insensitively).
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     */
    void OrgPropertyRemove(int row, const std::string &key, const std::vector<std::string> &todo_keywords);
    // kBuiltinOrgDrill's own `mep_org_sm2` + `mep.org_drill_grade` port:
    // runs the SM-2 spaced-repetition update against the DRILL_EF/
    // DRILL_REPS/DRILL_INTERVAL properties on the headline at `row`
    // (quality 0-5), then persists the updated properties plus a
    // recomputed DRILL_DUE date. The rest of kBuiltinOrgDrill
    // (mep.org_drill_collect_due/mep.org_drill_review) stays Lua: it
    // reads *other* files off disk via the still-Lua
    // mep_org_read_file_lines (a deliberate "stays Lua" choice, see
    // kBuiltinOrgAgenda's own comment) and drives a ui_confirm/ui_select
    // dialog chain.
    /**
     * @brief Runs the SM-2 spaced-repetition update against a headline's drill properties and persists the result.
     * @param row The 1-indexed headline row.
     * @param quality The recall quality grade (0-5).
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     */
    void OrgDrillGrade(int row, int quality, const std::vector<std::string> &todo_keywords);
    // A buffer's own absolute path: its filename when that is already
    // absolute, else resolved against the directory it was reached from
    // (Buffer::base_dir), then the buffer's *own* workspace root
    // (ResolveBufferPath's rule -- see its comment), and only then the
    // process cwd. Deliberately not LspAbspath, which always uses the
    // process cwd: ChdirToActiveRoot moves that on every workspace switch,
    // so a document opened by a relative name would otherwise start
    // resolving its own relative paths against whichever project became
    // active last.
    /**
     * @brief Returns a buffer's absolute filesystem path, resolving a relative name against the directory it was reached from.
     * @param buf The buffer whose path to resolve.
     * @return The absolute path, or the raw filename if no base directory could be determined.
     */
    std::string BufferAbsolutePath(const Buffer &buf) const;
    // The directory the current document lives in -- the one org resolves
    // every relative path against (inline images, [[file:...]] links,
    // :file/:dir/:tangle header args, #+INCLUDE:, export output). Bare Lua
    // global mep_org_doc_dir() for the same reason as mep_org_resolve_path
    // below: several separate kBuiltin* DoString chunks need it.
    /**
     * @brief Returns the absolute directory containing the current buffer's file.
     * @return The directory path with no trailing slash ("/" for a file at the root), or "" if unknown.
     */
    std::string OrgDocumentDir() const;
    // The extension-less absolute path everything derived FROM the current
    // document is written to: its own directory (OrgDocumentDir) plus its
    // own basename with a trailing ".org" removed -- an export's .html/
    // .tex/.pdf/.odt, `mep.org_archive`'s _archive.org. Absolute, because
    // a relative one means one directory to io.open (mep's cwd) and a
    // different one to a job started in the document's directory (what
    // tectonic is handed), which only ever agreed by accident.
    /**
     * @brief Returns the current document's absolute path with a trailing ".org" removed.
     * @return The extension-less absolute base path.
     */
    std::string OrgDocumentBase() const;
    // mep_org_resolve_path's own port (LUA_TO_CPP_PLAN.md Phase 5):
    // resolves a link/header-arg path against the org file's own
    // directory (OrgDocumentDir), unless already absolute (a leading '/')
    // or ~-relative. Bare Lua global for the same reason as
    // Org-0/mep_lsp_*: kBuiltinOrgBabel (a separate DoString chunk)
    // reuses it for :file/:tangle header-arg resolution.
    /**
     * @brief Resolves a link/header-arg path against the current org file's own directory.
     * @param path The path to resolve (already-absolute or ~-relative paths pass through unchanged).
     * @return The resolved path.
     */
    std::string OrgResolvePath(const std::string &path) const;
    // kBuiltinOrgImages' own mep.org_image_scan port: rebuilds the
    // current buffer's image-row registry (SetOrgImageRow/
    // ClearOrgImageRows) from its [[file:...]] links -- same
    // [[target][description]] handling as mep.org_link_at_cursor, same
    // file:-prefix-only dispatch mep.org_link_follow uses. A link whose
    // resolved target doesn't exist on disk is skipped outright (see the
    // implementation's own comment, editor.cpp).
    /**
     * @brief Rebuilds the current buffer's image-row registry from its existing [[file:...]] link targets.
     */
    void OrgImageScan();

    // --- Org links: conceal, recolor, click (Buffer::org_link_spans) ---
    // One pass over the current buffer that both rebuilds
    // Buffer::org_link_spans (what DrawPane turns into click regions) and
    // emits this feature's decorations into `ns`: a Blue underline over
    // every link, plus -- while OrgConcealVisible() is on -- a
    // virt_overlay concealing `[[target][desc]]` down to just `desc`.
    // A bare `http(s)://` URL is registered and underlined but never
    // concealed: it already *is* its own display text.
    //
    // The row the cursor is on is deliberately left unconcealed (it still
    // registers its spans, so it stays clickable) -- the same
    // "rendered to read, raw to edit" bargain Editor::MdConceal and the
    // org block cards already make, so a link is always editable by just
    // putting the cursor on its line.
    /**
     * @brief Rebuilds the current buffer's org link registry and emits its conceal/underline decorations.
     * @param ns The decoration namespace to add this pass's decorations to.
     */
    // `only_rows`: as OrgHighlightEmphasis.
    bool OrgLinkScan(int ns, const std::vector<int> *only_rows = nullptr);
    /**
     * @brief Returns the org link spans registered for a row, or nullptr when the row has none.
     * @param buffer_id The buffer to look in.
     * @param row The 0-based row to look up.
     * @return The row's link spans in column order, or nullptr.
     */
    const std::vector<Buffer::OrgLinkSpan> *OrgLinkSpansForRow(int buffer_id, int row) const;
    // Follows the link `row`/`col` lands inside, exactly as if the cursor
    // were there and :MepOrgLinkFollow ran -- what a click on a link
    // dispatches to (DrawPane, main.cpp). Returns false (and moves
    // nothing) when that position isn't inside a registered link.
    /**
     * @brief Moves the cursor to a link at the given position and follows it.
     * @param row The 0-based row the link is on.
     * @param col The column that was clicked.
     * @return True if a link was found there and followed.
     */
    bool OrgFollowLinkAt(int row, int col);
    // The same follow, addressed by target instead of by column: a click
    // inside a table rendered wrapped (Buffer::org_table_wrap_rows) lands
    // on the *plan's* columns, which are nowhere near the stored line's,
    // so there is no column to hand OrgFollowLinkAt -- but the plan does
    // carry each link's target through the wrap (OrgTableWrapLink,
    // org_doc.h). Follows the first link on the row with that target;
    // two links to the same place are the same jump either way.
    /**
     * @brief Follows the first link on a row whose target matches, wherever its markup sits.
     * @param row The 0-based row the link is on.
     * @param target The link target to follow.
     * @return True if a link with that target was found on the row and followed.
     */
    bool OrgFollowLinkTargetOn(int row, const std::string &target);

    // --- Org tables: the drawn grid (DrawPane, main.cpp) ---
    // A run of consecutive `|`-delimited rows, parsed into what it takes
    // to draw a real grid over them: which columns carry a column rule,
    // which rows are `|---+---|` horizontal rules (drawn as a line, with
    // their dashes concealed), and where the header block ends.
    // Rescanned per call, the same cheap per-frame line walk OrgBlockCards
    // already does, and returned by reference out of a scratch vector
    // owned here so the renderer never owns the parse.
    struct OrgTableGrid {
        int start_row = 0, end_row = 0;   // inclusive
        int indent = 0;                    // column the leading '|' sits at
        int width = 0;                     // columns from `indent` to the trailing '|'
        std::vector<int> rule_cols;        // columns every body row carries a '|' at
        std::vector<int> sep_rows;         // rows that are a `|---+---|` rule
        int header_end_row = -1;           // last row above the first rule, -1 when the table has none
        // Rows of a wrapped table that stepped aside for the cursor or a
        // Visual selection (Buffer::org_table_wrap_rows) and so draw
        // their stored columns, which the rest of the grid's geometry is
        // no longer measured in. The renderer draws no wash, no column
        // rule and no horizontal rule on these -- raw text is what the
        // step-aside is for -- and every rule above and below simply
        // stops at them. Always empty for a table rendered as stored,
        // where the grid covers every row including the cursor's.
        std::vector<int> raw_rows;
        // A mepml table's colours (its element's computed style): `wash`
        // the colour its header and stripes are shades of, `border` and
        // `border_active` its outline, `rule` its grid lines. Unset (org's
        // tables): DrawPane's own.
        OrgCardLook look;
        OrgCardColor rule;
    };
    /**
     * @brief Scans a buffer for org tables and the geometry needed to draw a grid over each.
     * @param buffer_id The buffer to scan.
     * @return The tables found, in buffer order (empty for a non-org or non-existent buffer).
     */
    const std::vector<OrgTableGrid> &OrgTables(int buffer_id);
    // OrgTables' scan itself, into org_tables_ (see ScanOrgBlockCards).
    const std::vector<OrgTableGrid> &ScanOrgTables(int buffer_id);
    // The identity of a buffer's text, cheaply: what the per-frame scans
    // above are cached against. Equal keys mean the text has not changed
    // (an edit bumps change_epoch_ or moves the line count or byte total).
    struct BufferContentKey {
        int epoch = -1;
        size_t lines = 0;
        size_t bytes = 0;
        std::string filetype;
        bool operator==(const BufferContentKey &) const = default;
    };
    BufferContentKey ContentKeyOf(const Buffer &buf) const;
    // Resolves the document sheets for this frame (DocSheetStyle's own
    // per-frame step), so doc_sheet_styles_signature_ is current.
    void RefreshDocSheets() const;
    // mepml tables' grids, in *display* columns (Editor::MepmlTableLayout
    // aligns them at draw time), per buffer id; OrgTables hands these out
    // for a .mepml buffer so DrawPane's org grid pass draws them too.
    std::unordered_map<int, std::vector<OrgTableGrid>> mepml_table_grids_;
    // mepml code blocks and their results regions as block cards (so
    // DrawPane's org card pass draws them: tinted card, language chip,
    // options, play button), per buffer id, rebuilt by MepmlScan.
    std::unordered_map<int, std::vector<OrgBlockCard>> mepml_block_cards_;
    // MepmlParseCurrent's cache: one parse per buffer (and per with_imports
    // flag) for as long as its text is the same. An edit used to parse the
    // document five times over -- the scan, folds, code-block list for
    // syntax, maths fragments and spell-check spans each on its own
    // (plans/MEPML_PERFORMANCE_PLAN.md). Keyed on the text itself, compared
    // line by line (a memcmp's cost next to a parse), not on an edit
    // counter, so no mutation path can leave it stale. `reads` are the
    // files an \import pulled in and their mtimes (-1: unreadable); any
    // change re-parses.
    // How every element of a mepml document looks (docs/mepml-spec): the
    // style the sheets compute for each node of the document's element
    // tree, as the document is rendered (`rendered`) and where a line is
    // shown as its source (`source`: the cursor's row, or concealment
    // off). `inline_bg` is the background behind a node's text: its own,
    // or that of the inline it is inside (a highlight's, through the bold
    // it holds).
    struct MepmlNodeStyles {
        std::vector<mepml::style::Computed> rendered, source;
        std::vector<mepml::style::Color> inline_bg;
    };
    struct MepmlParseCache {
        bool valid = false;
        std::string file;
        std::vector<std::string> lines;
        std::vector<std::pair<std::string, long long>> reads;
        mepml::Document doc;
        bool spans_valid = false;  // `spans` is mepml::Highlight(doc), computed on first ask
        std::vector<mepml::Span> spans;
        // With the spans: the element tree their `path`s name, and each
        // block's node in it.
        mepml::ElementPaths paths;
        std::vector<int> block_nodes;
        // The style of each node of `paths` (MepmlStylesCurrent), for the
        // sheets of generation `styles_generation`; 0 = not computed.
        MepmlNodeStyles styles;
        unsigned long styles_generation = 0;
        std::string styles_signature;  // the sheet files they were computed from (MepmlSheets)
        // Styles of parts no span carries (a header line's `::key`), by
        // node and part, computed on first ask (MepmlPartStyle).
        std::map<std::pair<int, std::string>, mepml::style::Computed> part_styles;
        // Plain entry only: whether the text has an \import (or //? Import:).
        // Without one, expanding imports changes nothing, and the plain
        // parse answers for both flags -- one parse per edit, not two.
        bool has_imports = false;
        unsigned long generation = 0;  // new on every reparse (MepmlScan's patch check)
    };
    mutable std::unordered_map<int, MepmlParseCache> mepml_parse_cache_[2];
    // While a MepmlScan runs (MepmlScanMemo), the buffer's text and files
    // can't change, so the parse cache is validated once and the style
    // sheets collected once, not again for every styled span: each check
    // compares the whole buffer and stats every imported file, which made
    // a scan quadratic in the document (a 20k-line file took ~20 s).
    struct MepmlScanMemo {
        const Editor &ed;
        explicit MepmlScanMemo(const Editor &e) : ed(e) {
            if (ed.mepml_memo_depth_++ == 0) ed.MepmlMemoReset();
        }
        ~MepmlScanMemo() {
            if (--ed.mepml_memo_depth_ == 0) ed.MepmlMemoReset();
        }
    };
    void MepmlMemoReset() const {
        mepml_memo_buffer_ = -1;
        mepml_memo_entry_[0] = mepml_memo_entry_[1] = nullptr;
        mepml_memo_sheets_valid_ = false;
        mepml_memo_sheets_.clear();
        mepml_memo_sheet_sig_.clear();
    }
    mutable int mepml_memo_depth_ = 0;
    mutable int mepml_memo_buffer_ = -1;
    mutable MepmlParseCache *mepml_memo_entry_[2] = {nullptr, nullptr};
    mutable bool mepml_memo_sheets_valid_ = false;
    mutable std::vector<std::shared_ptr<const mepml::style::Sheet>> mepml_memo_sheets_;
    mutable std::string mepml_memo_sheet_sig_;
    mutable unsigned long mepml_parse_generation_ = 0;
    // Bumped to have every buffer's computed styles made again.
    unsigned long mepml_sheet_generation_ = 1;
    // Style sheet files as last read: MepmlSheets reads one again when its
    // modification time changes (so saving a sheet restyles the documents
    // that use it).
    struct MepmlSheetFileEntry {
        long long mtime = -2;
        std::shared_ptr<const mepml::style::Sheet> sheet;
        // Read (or found missing) at `mtime`: a missing sheet -- the usual
        // ~/.config/mep/mepml.mepss -- is not retried until its mtime changes.
        bool loaded = false;
    };
    mutable std::unordered_map<std::string, MepmlSheetFileEntry> mepml_sheet_files_;
    // Editor::DocSheetStyle's cache: computed styles for the element chains
    // the Org and Markdown scans ask about, keyed by chain and media, and
    // dropped when the sheets' signature changes.
    mutable std::unordered_map<std::string, mepml::style::Computed> doc_sheet_styles_;
    mutable std::string doc_sheet_styles_signature_;
    // DocSheetStyle runs once per styled span; within one drawn frame the
    // sheets cannot change, so they are resolved (stat'd) once per frame
    // and buffer rather than per span (plans/PERFORMANCE_PLAN.md R3).
    mutable unsigned long doc_sheets_frame_ = 0;
    mutable int doc_sheets_buffer_ = -1;
    mutable std::vector<std::shared_ptr<const mepml::style::Sheet>> doc_sheets_;
    // The namespaces the Org / Markdown document scans last emitted into
    // (emphasis-or-markdown, links), for DocConcealRunsRebuild.
    int doc_conceal_namespaces_[2] = {-1, -1};
    mutable std::set<int> mepml_glyphs_;
    mutable unsigned long mepml_glyph_generation_ = 0;
    std::shared_ptr<const mepml::style::Sheet> MepmlSheetFile(const std::string &path, std::string *signature) const;
    std::chrono::steady_clock::time_point mepml_sheets_checked_{};
    MepmlParseCache &MepmlCacheEntry(bool with_imports) const;
    MepmlParseCache &MepmlCacheEntryValidate(bool with_imports) const;  // MepmlCacheEntry without the scan memo
    // What the last full MepmlScan of a buffer was made from, so a scan
    // that differs only in the cursor's row can re-emit just the rows that
    // depend on it (MepmlScan's patch path). Moving the cursor re-ran the
    // whole scan -- every decoration in the document rebuilt, every image
    // stat'ed, every HTML result laid out -- 35 ms a row at 16k lines
    // (plans/MEPML_PERFORMANCE_PLAN.md).
    struct MepmlScanState {
        bool valid = false;
        const void *doc = nullptr;
        unsigned long generation = 0;
        int ns = -1;
        bool own_diagnostics = false, conceal = false, images = false;
        int text_width = 0, pane_cols = 0, buffer_cols = 0;
        int cur_row = -1;
        bool view = false;  // Buffer::mepml_view at the scan (the toggle takes a full scan)
        std::string sheet_signature;  // MepmlSheets' at the scan
        unsigned long table_math_gen = 0;  // Buffer::mepml_table_math_gen laid out for
        size_t deco_count = 0;  // the namespace's size after the scan: anything else touching it forces a full one
    };
    std::unordered_map<int, MepmlScanState> mepml_scan_state_;
    // MepmlParseReady's background parse, per buffer: a snapshot of the
    // lines parsed and highlighted (with imports too, when it has any) on
    // a worker thread, installed into mepml_parse_cache_ only if the
    // buffer still holds those lines when it finishes.
    struct MepmlAsyncResult {
        std::vector<std::string> lines;
        std::string file;
        mepml::Document plain;
        std::vector<mepml::Span> plain_spans;
        mepml::ElementPaths plain_paths;
        std::vector<int> plain_block_nodes;
        bool has_imports = false;
        mepml::Document imports;
        std::vector<mepml::Span> imports_spans;
        mepml::ElementPaths imports_paths;
        std::vector<int> imports_block_nodes;
        std::vector<std::pair<std::string, long long>> reads;
    };
    struct MepmlAsyncParse {
        bool running = false;
        std::future<MepmlAsyncResult> result;
    };
    std::unordered_map<int, MepmlAsyncParse> mepml_async_;
    // Aligns the table containing 0-based `row` on its pipes -- the same
    // rewrite :MepOrgTableAlign does, but for a row that isn't
    // necessarily the cursor's (and silently, with no "Not on a table
    // row" notification) so the frame hook can align a table the cursor
    // has just *left* without first having to move back into it.
    /**
     * @brief Aligns the org table containing a row, without moving or requiring the cursor.
     * @param row The 0-based row inside the table to align.
     * @return True if `row` was a table row and the table was rewritten.
     */
    bool OrgTableAlignAt(int row);
    // Realigns a table the cursor has just left, the way real org-mode
    // realigns on every move out of a field. Called once per frame (the
    // org rescan hook, kBuiltinOrgLinks): it remembers the row the cursor
    // was on last time and, when that row was part of a table the cursor
    // is no longer in, aligns that table. Deliberately on *leaving*
    // rather than on every keystroke inside the table -- realigning
    // mid-word would move the cursor's own column out from under the
    // text being typed.
    //
    // Two things keep this from writing to files nobody asked it to: the
    // table must have been *edited* while the cursor was in it (the undo
    // depth on the way in is compared with the depth on the way out --
    // scrolling through a ragged table in a file you only opened to read
    // changes nothing), and OrgTableAlignAt only rewrites the rows that
    // actually differ.
    /**
     * @brief Aligns the org table the cursor has just moved out of, if any.
     */
    void OrgTableAutoAlign();

    // Headline depth of a line: the count of leading `*` when followed by
    // a space, else 0. A forward onto org_doc.h's own OrgHeadlineLevel,
    // kept as an Editor member so DrawPane's row loop (main.cpp) reaches
    // it the same way it reaches every other org display helper here.
    /**
     * @brief Returns an org headline's depth (count of leading `*`), or 0 when the line isn't a headline.
     * @param line The line to measure.
     * @return The headline level (1-based), or 0.
     */
    static int OrgHeadlineLevelOf(const std::string &line);
    // Extra visual slots a headline row claims beyond the usual one, per
    // kOrgHeadingStyles. 0 for anything that isn't a headline, and for a
    // depth whose style asks for a single slot. Callers gate on their own
    // "this buffer is org and OrgHeadingScaleVisible()" check, which is
    // hoisted out of their per-row loops.
    /**
     * @brief Returns how many extra visual slots an org headline row claims beyond the usual one.
     * @param line The row's text.
     * @return 0 for a non-headline or a single-slot depth, else the extra slot count.
     */
    static int OrgHeadingExtraSlotsFor(const std::string &line);
    // kBuiltinOrgAgenda's own `mep_org_expand_glob` port: `*` within the
    // final path component only (no recursive `**`), matched via
    // ListDirectory -- entries without a `*` (or with no `/` at all)
    // pass through unchanged, same as the original.
    /**
     * @brief Expands a `*`-wildcard pattern (within the final path component only) against the filesystem.
     * @param pattern The glob pattern to expand.
     * @return The matching paths, or `pattern` unchanged if it has no wildcard in its final component.
     */
    std::vector<std::string> OrgAgendaExpandGlob(const std::string &pattern) const;
    // kBuiltinOrgAgenda's own `mep.org_agenda_collect` per-file core: one
    // entry per headline in `lines` (an already-disk-read file, `path`
    // its origin), pairing each with any SCHEDULED:/DEADLINE: planning
    // line immediately below it. The outer "for each configured agenda
    // file, read its lines, scan them" loop stays Lua -- reading a file
    // that isn't the live buffer stays on Lua's stdlib `io`, see
    // kBuiltinOrgAgenda's own comment (main.cpp) -- but this, the actual
    // per-line parsing work, doesn't need to.
    struct OrgAgendaEntry {
        std::string file;
        int line = 0;
        std::string todo;
        bool has_todo = false;
        std::string title;
        std::string tags;
        bool has_tags = false;
        std::string priority;
        bool has_priority = false;
        std::string scheduled;
        bool has_scheduled = false;
        std::string deadline;
        bool has_deadline = false;
    };
    /**
     * @brief Scans an already-read org file's lines for headlines and pairs each with any planning line below it.
     * @param lines The file's lines, already read from disk.
     * @param path The file's origin path, recorded on each entry.
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     * @return One agenda entry per headline found.
     */
    std::vector<OrgAgendaEntry> OrgAgendaScanLines(const std::vector<std::string> &lines, const std::string &path,
                                                    const std::vector<std::string> &todo_keywords) const;
    // kBuiltinOrgCapture's own `mep_org_expand_template` port: expands
    // org-capture's own small placeholder set (%U/%u -- inactive
    // timestamp with/without time, %T/%t -- active timestamp with/
    // without time, %a -- a `[[file:...]]` link to the current buffer,
    // %% -- literal '%') against a capture template string.
    /**
     * @brief Expands org-capture's placeholder set (%U/%u/%T/%t/%a/%%) against a capture template string.
     * @param tmpl The capture template text to expand.
     * @return The expanded template text.
     */
    std::string OrgExpandCaptureTemplate(const std::string &tmpl) const;
    // kBuiltinOrgCapture's own mep.org_refile port, same-buffer branch
    // only (see main.cpp's own comment on why the cross-file branch
    // stays Lua): moves the subtree at the headline the cursor is
    // currently on/inside to become the last child of `target_row`,
    // re-leveling every line's stars by the same delta the original's
    // own `reindent` closure computed. Returns the new 1-indexed cursor
    // row, or 0 if the cursor isn't on a headline.
    /**
     * @brief Moves the subtree at the cursor's headline to become the last child of `target_row`, re-leveling its stars.
     * @param target_row The 1-indexed row of the headline to refile under.
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     * @return The new 1-indexed cursor row, or 0 if the cursor isn't on a headline.
     */
    int OrgRefileMove(int target_row, const std::vector<std::string> &todo_keywords);
    // kBuiltinOrgLatex's own fragment-detection port (LUA_TO_CPP_PLAN.md
    // Phase 5). The scan itself lives in org_doc.cpp (OrgLatexScan) --
    // it is pure line analysis, so it belongs with the rest of the org
    // document model, where mep-org-doc-test can reach it; this is the
    // one-line "run it over the current buffer" wrapper.
    // Deliberately does *not* cover the actual render pipeline
    // (mep_org_latex_render's tectonic-compile -> pdftoppm-rasterize ->
    // cache -> callback chain, main.cpp): that's a substantial async
    // job-orchestration-and-caching subsystem in its own right, out of
    // proportion to port opportunistically here.
    /**
     * @brief Scans the current buffer for whole-row and prose-embedded LaTeX fragments.
     * @return Every LaTeX fragment found in the buffer (see OrgLatexScan, org_doc.h).
     */
    OrgLatexFragments OrgLatexScanFragments() const;
    // kBuiltinOrgBib's own hand-rolled BibTeX parser port
    // (LUA_TO_CPP_PLAN.md Phase 5): mep_org_bib_split_top_level/
    // mep_org_bib_expand_value/mep_org_bib_parse/
    // mep_org_bib_resolve_crossrefs, combined into one entry point.
    // Takes each already-disk-read .bib file's full text (reading .bib
    // files off disk stays Lua, same "headless file loading" convention
    // as kBuiltinOrgAgenda/kBuiltinOrgDrill's own read helpers), threads
    // the `@string{...}` macro table across all of them in order (a
    // macro must be defined before first use, matching real BibTeX,
    // including across files when the caller passes them in resolution
    // order), then resolves `crossref` fields once over the complete
    // combined entry set.
    struct OrgBibEntry {
        std::string type;
        std::string key;
        std::map<std::string, std::string> fields;
        size_t file_index = 0;
    };
    /**
     * @brief Parses BibTeX entries from already-read .bib file texts and resolves crossref fields across them.
     * @param file_texts The full text of each .bib file, in macro-resolution order.
     * @return The parsed and crossref-resolved bibliography entries.
     */
    std::vector<OrgBibEntry> OrgBibParseFiles(const std::vector<std::string> &file_texts,
                                              bool first_crossref = false) const;
    // kBuiltinOrgBib's own citation-recognition-at-cursor port: resolves
    // both modern org-cite (`[cite:@key]`, `[cite/style:@key1;@key2]`)
    // and legacy org-ref (`cite:key`, `citep:key`, ...) syntax under the
    // cursor to the same key list. Registered as a *bare global*
    // (`mep_org_bib_cite_at_cursor`, lua_env.cpp) -- kBuiltinOrgLinks'
    // own `mep.org_link_follow` (a separate DoString chunk) calls this
    // by that exact name, the same cross-chunk-sharing idiom Org-0/
    // mep_lsp_*/mep_org_resolve_path already use.
    struct OrgBibCiteSpan {
        int col_start;  // 1-indexed, inclusive
        int col_end;    // 1-indexed, inclusive
        std::vector<std::string> keys;
    };
    /**
     * @brief Resolves the org-cite or org-ref citation syntax under the cursor to its citation keys.
     * @return The cited keys found under the cursor, if any.
     */
    std::vector<std::string> OrgBibCiteAtCursor() const;
    // kBuiltinOrgRoam's own ports (LUA_TO_CPP_PLAN.md Phase 5): the
    // pure-computation pieces of the zettelkasten note-linking cluster.
    // Reading each note file off disk stays Lua (this cluster's usual
    // "headless file loading" convention), as does anything ending in a
    // picker/UI callback or touching a *different* file via
    // mep.pane_open -- these take an already-read lines array and do
    // the actual parsing/scanning.
    //
    // mep_org_roam_files' own port: every `.org` file directly inside
    // any of `dirs` (no recursion, matching the original).
    /**
     * @brief Finds every `.org` file directly inside any of `dirs` (no recursion).
     * @param dirs The directories to scan.
     * @return The matching file paths.
     */
    std::vector<std::string> OrgRoamFilesIn(const std::vector<std::string> &dirs) const;
    // mep_org_roam_title_of's own port: `#+TITLE:` (case-insensitive),
    // else the first headline's title, else not-found.
    /**
     * @brief Derives a roam note's title from its `#+TITLE:` line, else its first headline.
     * @param lines The note file's lines, already read from disk.
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     * @return The derived title, with found=false if neither a `#+TITLE:` nor a headline exists.
     */
    std::pair<bool, std::string> OrgRoamTitleOf(const std::vector<std::string> &lines,
                                                 const std::vector<std::string> &todo_keywords) const;
    // mep.org_roam_ensure_id's own port: the current buffer's own :ID:
    // property (scanned before the first headline), or a freshly
    // generated one inserted as a new :PROPERTIES: drawer at the top of
    // the buffer. ID generation uses C++'s own <random> rather than
    // Lua's math.random -- the ID is an opaque unique-enough string, not
    // a value any code depends on matching a specific PRNG stream, so
    // this doesn't change any observable contract.
    /**
     * @brief Returns the current buffer's roam :ID: property, generating and inserting a fresh one if absent.
     * @return The buffer's roam id.
     */
    std::string OrgRoamEnsureId();
    // mep.org_roam_backlinks' own scan port: every 1-indexed line in
    // `lines` containing a `[[id:<target_id>` substring (a plain
    // substring search, not a pattern) -- the sidebar widget
    // construction itself (with its on_click Lua closures) stays Lua.
    /**
     * @brief Finds every line containing a `[[id:<target_id>` link substring.
     * @param lines The lines to search.
     * @param target_id The roam id being linked to.
     * @return The 1-indexed matching line numbers.
     */
    std::vector<int> OrgRoamFindBacklinkLines(const std::vector<std::string> &lines,
                                               const std::string &target_id) const;
    // mep_org_roam_index's own per-file port: this file's own :ID:
    // (scanned the same way OrgRoamEnsureId's read-half does; a file
    // with none is left out of the index entirely, matching the
    // original), its title (OrgRoamTitleOf), and every deduplicated
    // `[[id:...]]` link target across all its lines. The outer
    // "for each roam file, read it, index it" loop and the graph's own
    // hop-BFS/edge-building stay Lua.
    struct OrgRoamFileIndexEntry {
        bool has_id = false;
        std::string id;
        bool has_title = false;
        std::string title;
        std::vector<std::string> links;
    };
    /**
     * @brief Indexes a roam file's own :ID:, title, and every deduplicated `[[id:...]]` link target it contains.
     * @param lines The file's lines, already read from disk.
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     * @return The file's index entry (has_id=false if it has no :ID:).
     */
    OrgRoamFileIndexEntry OrgRoamParseFileIndex(const std::vector<std::string> &lines,
                                                 const std::vector<std::string> &todo_keywords) const;
    // kBuiltinOrgLinks's own ports (LUA_TO_CPP_PLAN.md Phase 5): table
    // alignment, link/footnote/timestamp detection-at-cursor, and
    // timestamp insert/shift/planning-line edits -- all pure
    // current-buffer scan-and-edit, no async. Left in Lua: link_insert/
    // timestamp_set_repeater/timestamp_insert_range (each a ui_input
    // chain), org_store_link (sets Lua-side `mep.org_stored_link`
    // state), org_link_follow's dispatch (mep.pane_open for file:
    // targets) and org_link_highlight/org_timestamp_highlight (each a
    // scan feeding an mep.deco_add loop -- a reasonable next cut, not
    // done here).
    //
    // mep.org_table_align's own port: aligns the contiguous run of
    // table rows touching the cursor.
    /**
     * @brief Aligns the contiguous run of org table rows touching the cursor.
     */
    void OrgTableAlign();
    // mep.org_link_at_cursor's own port.
    struct OrgLinkAtCursorResult {
        bool found = false;
        std::string target;
        bool has_desc = false;
        std::string desc;
    };
    /**
     * @brief Finds the org link under the cursor, if any.
     * @return The link's target and optional description, with found=false if the cursor isn't on one.
     */
    OrgLinkAtCursorResult OrgLinkAtCursor() const;
    // mep_org_timestamp_at's own port: the active `<...>` or inactive
    // `[...]` org timestamp at `col` on `line`, if any.
    struct OrgTimestampMatch {
        bool found = false;
        int col_start = 0;  // 1-indexed, inclusive
        int col_end = 0;    // 1-indexed, inclusive
        std::string body;
        bool active = false;
    };
    /**
     * @brief Finds the active `<...>` or inactive `[...]` org timestamp at `col` on `line`, if any.
     * @param line The line text to search.
     * @param col The 1-indexed column to check.
     * @return The matched timestamp's span and text, with found=false if none is present at that column.
     */
    OrgTimestampMatch OrgTimestampAt(const std::string &line, int col) const;
    // mep.org_timestamp_insert's own port: inserts an active/inactive
    // today-timestamp at the cursor.
    /**
     * @brief Inserts a today-dated org timestamp at the cursor.
     * @param active Whether to insert an active `<...>` timestamp instead of an inactive `[...]` one.
     */
    void OrgTimestampInsert(bool active);
    // mep.org_timestamp_shift's own port: shifts the timestamp under
    // the cursor by `delta_days` calendar days, preserving any trailing
    // repeater/weekday-independent text.
    /**
     * @brief Shifts the org timestamp under the cursor by a number of calendar days, preserving any repeater text.
     * @param delta_days The number of calendar days to shift by (may be negative).
     */
    void OrgTimestampShift(int delta_days);
    // mep.org_footnote_jump's own port: jumps from a `[fn:name]`
    // reference under the cursor to its definition line (or, absent
    // one, the first other reference), or vice versa.
    /**
     * @brief Jumps between a `[fn:name]` reference under the cursor and its definition (or vice versa).
     */
    void OrgFootnoteJump();
    // mep.org_set_planning's own port: inserts or replaces a
    // SCHEDULED:/DEADLINE: planning line directly below the current
    // headline.
    /**
     * @brief Inserts or replaces a SCHEDULED:/DEADLINE: planning line directly below the current headline.
     * @param kind Which planning keyword to set ("SCHEDULED" or "DEADLINE").
     * @param todo_keywords The configured TODO keywords used to identify headlines.
     */
    void OrgSetPlanning(const std::string &kind, const std::vector<std::string> &todo_keywords);
    // mep_org_src_block_at's own port: see the OrgSrcBlock struct's own
    // comment (near OrgExpandMacroLine, above) for the full picture.
    /**
     * @brief Finds the org source block containing `row`, if any.
     * @param row The 1-indexed row to check.
     * @return The enclosing source block's info.
     */
    OrgSrcBlock OrgSrcBlockAt(int row) const;
    // kBuiltinLsp's own ports (LUA_TO_CPP_PLAN.md Phase LSP): the pure
    // buffer-scan/edit pieces, not the LSP request/response machinery
    // itself. That machinery (mep.lsp_request's callback -- a Lua ref,
    // via LuaEnv::CallRefWithJson) is the actual reason every real
    // feature here (hover/definition/references/rename/code-action/...)
    // stays Lua: each one *is* "build params, issue a request, handle
    // the response in a callback", and that callback is structurally a
    // Lua closure by the existing request API's own design, not
    // something a buffer-scan port can route around. `g_lsp_clients`/
    // `LspClientState` (lua_env.cpp) already *are* real C++ state (not
    // Lua tables) with real JobManager-callback-driven JSON-RPC framing
    // -- moving that map's storage onto Editor specifically, as this
    // plan's own coupling note suggested, wouldn't by itself unblock
    // porting any of the above; the callback-threading is the actual
    // obstacle, and it lives in `mep.lsp_request`'s own Lua-ref
    // signature regardless of where the client map lives. Left for a
    // future pass alongside a native (std::function-callback) request
    // path, if this cluster is revisited.
    //
    // mep_lsp_word_at_cursor's own port: the `[%w_]` word touching the
    // cursor on the current line, or not-found -- rename's own default
    // prefill.
    /**
     * @brief Finds the `[%w_]` word touching the cursor on the current line, for rename's default prefill.
     * @return The word text, with found=false if the cursor isn't touching a word.
     */
    std::pair<bool, std::string> LspWordAtCursor() const;
    // mep_lsp_apply_text_edit's own port: splices one LSP TextEdit
    // (0-indexed line/character range + replacement text) into the
    // current buffer, preserving the untouched prefix/suffix of the
    // range's first/last line.
    /**
     * @brief Splices one LSP TextEdit into the current buffer, preserving the untouched prefix/suffix text.
     * @param start_line The 0-indexed start line of the edit range.
     * @param start_char The 0-indexed start character of the edit range.
     * @param end_line The 0-indexed end line of the edit range.
     * @param end_char The 0-indexed end character of the edit range.
     * @param new_text The replacement text.
     */
    void LspApplyTextEdit(int start_line, int start_char, int end_line, int end_char, const std::string &new_text);
    // mep_lsp_apply_edits_current_buffer's own port: applies a batch of
    // TextEdits bottom-up (descending start position) so an
    // earlier-applied edit's line/column shift never invalidates a
    // later one still queued.
    struct LspTextEdit {
        int start_line = 0;
        int start_char = 0;
        int end_line = 0;
        int end_char = 0;
        std::string new_text;
    };
    /**
     * @brief Applies a batch of LSP TextEdits to the current buffer, bottom-up so earlier edits don't shift later ones.
     * @param edits The edits to apply.
     */
    void LspApplyEditsCurrentBuffer(std::vector<LspTextEdit> edits);
    // Replaces lines [start_row, end_row) (0-indexed, end exclusive) with
    // `lines` -- a general "splice" primitive (used first by Phase 17's
    // reset-hunk, generically useful for any future multi-line edit like
    // an LSP text edit or formatter output).
    /**
     * @brief Replaces a range of lines in the current buffer.
     * @param start_row The 0-indexed start row of the range to replace.
     * @param end_row The 0-indexed end row of the range, exclusive.
     * @param lines The replacement lines.
     */
    void ReplaceLinesForLua(int start_row, int end_row, const std::vector<std::string> &lines);
    // Replaces a specific buffer's *entire* content by id, regardless of
    // which pane/buffer is currently active (Part VI Phase 27: streaming
    // terminal/Run/REPL output into a background buffer the user isn't
    // necessarily looking at right now).
    /**
     * @brief Replaces a specific buffer's entire content by id, regardless of which pane is active.
     * @param buffer_id The id of the buffer to replace.
     * @param lines The new full content of the buffer.
     */
    void SetBufferLinesForLua(int buffer_id, const std::vector<std::string> &lines, bool reset_undo = false);

    // --- Participant-addressed editing (COLLAB_CURSORS_PLAN.md) ---
    // Same shape as ReplaceLinesForLua/SetLineForLua above, but take an
    // explicit buffer_id + position instead of implicitly targeting
    // CurPane()/Buf() -- used by agent-rpc connections and (eventually)
    // collaboration peers so a remote participant's own independent
    // cursor can be edited at without disturbing the local user's real
    // one, or whatever buffer they currently have open. Each bounds-
    // checks buffer_id (no-op on an invalid one) and pushes its own
    // per-buffer undo entry (PushUndoForBuffer), so the local user can
    // always `u`-undo a remote edit like any other change.
    //
    // InsertTextAt splices UTF-8 bytes at the supplied position without
    // applying the current pane's typed-text indentation rules.
    /**
     * @brief Inserts raw text as UTF-8 bytes into a specific buffer at an explicit position, pushing its own undo entry.
     * @param buffer_id The id of the buffer to edit.
     * @param at The position to insert the text at.
     * @param text The text to insert.
     * @return The cursor position after the inserted text.
     */
    CursorPos InsertTextAt(int buffer_id, CursorPos at, const std::string &text);
    /**
     * @brief Sets the full text of one line in a specific buffer, pushing its own undo entry.
     * @param buffer_id The id of the buffer to edit.
     * @param row The 0-indexed row to set.
     * @param text The new line text.
     */
    void SetLineAt(int buffer_id, int row, const std::string &text);
    /**
     * @brief Replaces a range of lines in a specific buffer, pushing its own undo entry.
     * @param buffer_id The id of the buffer to edit.
     * @param start_row The 0-indexed start row of the range to replace.
     * @param end_row The 0-indexed end row of the range, exclusive.
     * @param lines The replacement lines.
     */
    void ReplaceLinesAt(int buffer_id, int start_row, int end_row, const std::vector<std::string> &lines);
    // ClampCursor()'s logic, generalized to an explicit buffer_id/position
    // instead of CurPane()/mode_ -- deliberately simpler than ClampCursor
    // (no fold-awareness: a background participant's position doesn't
    // interact with fold state the way the local cursor's navigation
    // does; acceptable v1 scope limit, not a correctness bug).
    /**
     * @brief Clamps a position to valid bounds within a specific buffer, without fold-awareness.
     * @param buffer_id The id of the buffer to clamp against.
     * @param pos The position to clamp.
     * @return The clamped position.
     */
    CursorPos ClampPositionInBuffer(int buffer_id, CursorPos pos) const;
    // PushUndo() (editor.cpp), but for an explicit buffer_id instead of
    // Buf() -- Buffer::undo_stack is already per-buffer, so this is a
    // small, low-risk generalization, not a new undo model.
    /**
     * @brief Pushes an undo checkpoint for a specific buffer by id.
     * @param buffer_id The id of the buffer to push an undo checkpoint for.
     */
    void PushUndoForBuffer(int buffer_id);

    // Creates a new empty buffer *without* switching any pane to it (Part
    // VI Phase 27: a dedicated Run/REPL output buffer, populated via
    // SetBufferLinesForLua before the caller splits a pane and switches
    // it into view there).
    /**
     * @brief Creates a new empty buffer without switching any pane to it.
     * @return The new buffer's id.
     */
    int CreateBufferForLua() { return CreateEmptyBuffer(); }
    // Finds-or-creates a buffer for `path` *without* switching any pane to
    // it (same "don't disturb what the human is looking at" contract as
    // CreateBufferForLua above) -- a thin public wrapper around the
    // private FindOrCreateBuffer, for callers (agent_rpc.cpp's default-
    // cursor-position logic, COLLAB_CURSORS_PLAN.md) that need to resolve
    // a file to a buffer_id but must not touch the active pane/cursor.
    /**
     * @brief Finds or creates a buffer for `path` without switching any pane to it.
     * @param path The file path to resolve to a buffer.
     * @return The buffer's id.
     */
    int FindOrCreateBufferForLua(const std::string &path) { return FindOrCreateBuffer(path); }
    /** @brief mep.buffer_delete: public shim over BufferDeleteById. */
    void BufferDeleteForLua(int buffer_id, bool force) { BufferDeleteById(buffer_id, force); }
    // mep.fs_delete/mep.fs_rename (the file tree's d/r keys) call these
    // after a successful filesystem change so no open buffer keeps
    // pointing at the old path: otherwise FindOrCreateBuffer's dedup-by-
    // filename would hand the stale buffer (the deleted file's content)
    // back the next time a file of that same name is created and opened.
    // Both match `path` itself and, for a directory, everything under it.
    // Removal force-closes the buffers (the user already confirmed the
    // delete); rename retargets their filenames to the new location.
    void CloseBuffersForRemovedPath(const std::string &path);
    void RetargetBuffersForRenamedPath(const std::string &from, const std::string &to);
    /**
     * @brief Returns the number of open buffers.
     * @return The buffer count.
     */
    int BufferCountForLua() const { return static_cast<int>(buffers_.size()); }
    /**
     * @brief Returns a buffer's display label, with "[+]"/"[Terminal] " decoration as applicable.
     * @param buffer_id The id of the buffer to label.
     * @return The display label text.
     */
    std::string BufferLabelForLua(int buffer_id) const;
    /**
     * @brief Returns how a buffer's path should read in a list of open buffers: relative to its workspace root when it lives under it, absolute otherwise.
     * @param buf The buffer to name.
     * @return The display path (never decorated with "[+]"/"[Terminal] ").
     */
    std::string DisplayPathForBuffer(const Buffer &buf) const;
    // Raw filename (empty for a terminal buffer or an unsaved "[No Name]"
    // buffer) -- unlike BufferLabelForLua, no "[+]"/"[Terminal] " display
    // decoration, so callers needing the real path (e.g. LSP didClose's
    // buffer-closed sweep, kBuiltinLsp) can match it back to their own
    // filename-keyed state.
    /**
     * @brief Returns a buffer's raw filename, with no display decoration (empty for a terminal or unsaved buffer).
     * @param buffer_id The id of the buffer to look up.
     * @return The raw filename.
     */
    std::string BufferFilenameForLua(int buffer_id) const;
    // A buffer's document as a screen reader meets it (a11y_doc.h): a PDF
    // pane from its tags, a browser pane from its DOM, a mepml buffer from
    // its text as it stands (imports read), any other from its file where
    // there is a reader for that (docx, odt, rtf, md, org -- a11y_file.h).
    /**
     * @brief Builds the accessibility view of a buffer's document.
     * @param buffer_id The buffer.
     * @param out Receives the document.
     * @param error Receives why not, when this returns false.
     * @return False when the buffer holds nothing with an accessibility reader.
     */
    bool Accessibility(int buffer_id, a11y::Document *out, std::string *error) const;
    /**
     * @brief Sets a buffer's raw filename (display label and, for a plain text buffer, its `:w` target).
     * @param buffer_id The id of the buffer to rename.
     * @param name The new filename.
     */
    void SetBufferFilenameForLua(int buffer_id, const std::string &name);
    /**
     * @brief Sets whether a buffer opts out of the :set number/relativenumber gutter regardless of that global setting.
     * @param buffer_id The id of the buffer to change.
     * @param hide True to hide line numbers for this buffer.
     */
    void SetBufferHideLineNumbers(int buffer_id, bool hide);
    /**
     * @brief Sets whether a buffer opts out of :set wrap's soft-wrap regardless of that global setting.
     * @param buffer_id The id of the buffer to change.
     * @param no_wrap True to disable soft-wrap for this buffer.
     */
    void SetBufferNoWrap(int buffer_id, bool no_wrap);
    /**
     * @brief Sets whether a buffer is hidden from the buffer lists (see Buffer::unlisted).
     * @param buffer_id The id of the buffer to change.
     * @param unlisted True to keep the buffer out of the Buffers sidebar and the buffer picker.
     */
    void SetBufferUnlisted(int buffer_id, bool unlisted);
    /**
     * @brief Sets whether a buffer's cursor selects a whole row rather than a character (see Buffer::row_cursor).
     * @param buffer_id The id of the buffer to change.
     * @param row_cursor True to draw a full-width row tint instead of the per-character block cursor.
     */
    void SetBufferRowCursor(int buffer_id, bool row_cursor);
    /**
     * @brief Sets the one-line key hint drawn along the bottom of every pane showing a buffer (see Buffer::footer_hint).
     * @param buffer_id The id of the buffer to change.
     * @param text The hint text; empty removes the footer.
     * @param hl The highlight group to draw it in (empty = Comment).
     */
    void SetBufferFooter(int buffer_id, const std::string &text, const std::string &hl);
    /**
     * @brief Returns whether a buffer has unsaved changes.
     * @param buffer_id The id of the buffer to check.
     * @return True if modified; false if unmodified or `buffer_id` is out of range.
     */
    bool BufferModifiedForLua(int buffer_id) const;
    /**
     * @brief Switches the active pane to show a specific buffer.
     * @param buffer_id The id of the buffer to switch to.
     */
    void SwitchToBufferForLua(int buffer_id);
    /**
     * @brief Returns the names of every registered Lua command.
     * @return The list of command names.
     */
    std::vector<std::string> LuaCommandNames() const;
    /**
     * @brief Returns the active pane's cursor position via output parameters.
     * @param row Output parameter set to the cursor's row.
     * @param col Output parameter set to the cursor's column.
     */
    void GetCursorForLua(int *row, int *col) const;
    /**
     * @brief Sets the active pane's cursor position.
     * @param row The row to move the cursor to.
     * @param col The column to move the cursor to.
     */
    void SetCursorForLua(int row, int col);
    /**
     * @brief Inserts text at the cursor in the current buffer, as if typed.
     * @param text The text to insert.
     */
    void InsertTextForLua(const std::string &text);
    // Identical to pressing "c" on the current Visual selection
    // (DispatchVisualKey's own case 'c':) -- deletes it with the same
    // undo/register/cursor semantics as any other change, then leaves
    // mode_ in Insert with the cursor at the deletion point, ready for
    // InsertTextForLua to stream a replacement in. Falls back to
    // ApplyOperatorToSelectionOrCurrentLine's own no-selection behavior
    // ("cc" on the current line) if called outside Visual mode.
    /**
     * @brief Deletes the current Visual selection (as if "c" were pressed) and enters Insert mode at the deletion point, ready for streamed-in replacement text.
     */
    void ChangeVisualSelectionForLua();
    // The Lua equivalent of pressing <Esc>: leaves Insert (or Visual, if
    // still active) and returns to Normal mode. Used to hand control back
    // to Normal once a streamed-in AI replacement (ChangeVisualSelectionForLua
    // + repeated InsertTextForLua calls) finishes, mirroring what a human
    // typing the same replacement by hand would do when done.
    /**
     * @brief Leaves Insert or Visual mode and returns to Normal mode, as if <Esc> were pressed.
     */
    void EnterNormalForLua();
    // The Lua equivalent of pressing "i": pushes one undo checkpoint (same
    // as real Normal-mode 'i', DispatchNormalKey's own `case 'i':`) then
    // enters Insert mode. Used by speech-to-text to make dictated text
    // behave like the user typed it themselves -- one undo step per
    // dictation session -- when the buffer wasn't already in Insert mode
    // at the moment a transcript is ready to stream in.
    /**
     * @brief Pushes an undo checkpoint (as real Normal-mode "i" does) and enters Insert mode, so streamed-in dictated text behaves like the user typed it.
     */
    void EnterInsertForLua();
    /**
     * @brief Reports whether the editor is currently in Insert mode.
     * @return True if the current mode is Insert.
     */
    bool IsInsertModeForLua() const { return mode_ == Mode::Insert; }
    /**
     * @brief Sets the status line message shown to the user.
     * @param msg The message text.
     */
    void SetStatusMessage(const std::string &msg);
    /**
     * @brief Requests that the editor quit at the next opportunity.
     */
    void RequestQuit() { should_quit_ = true; }
    /**
     * @brief Registers a Lua-implemented editor command under a name.
     * @param name The command name.
     * @param lua_ref The Lua registry reference to invoke when the command runs.
     */
    void RegisterLuaCommand(const std::string &name, int lua_ref);
    // `description`: optional (empty = none), from mep.map's opts.desc --
    // recorded in mapping_descriptions_ (private, below) for
    // AllMappingDescriptions() to expose to the help picker.
    /**
     * @brief Registers a Lua-backed key mapping for Normal or Visual mode.
     * @param mode The mode the mapping applies to (only Normal, Visual, and VisualLine are supported; others are ignored).
     * @param key The key sequence to bind.
     * @param lua_ref The Lua registry reference to invoke when the key is pressed.
     * @param description Optional human-readable description shown in the help picker.
     */
    void RegisterLuaMapping(Mode mode, const std::string &key, int lua_ref, const std::string &description = "");
    // Every plain mep.map() binding that was given an opts.desc, for the
    // help picker's keybinding introspection (NVIM_PARITY_PLAN.md Phase
    // 25) -- separate from whichkey's own leader-sequence-only registry.
    struct MappingDescription {
        char mode;  // 'n' or 'v'
        std::string key;
        std::string description;
    };
    /**
     * @brief Returns every plain mep.map() binding that was given an opts.desc, for the help picker's keybinding introspection.
     * @return The list of mode/key/description entries.
     */
    std::vector<MappingDescription> AllMappingDescriptions() const;
    // Binds a single letter key under the mod1 modifier (see SetMod1) to a
    // Lua callback, globally across all modes. `key` is a bare letter
    // ("h") for mod1+letter, or "S-"/"C-"/"C-S-" prefixed ("S-h", "C-h",
    // "C-S-h") for mod1+Shift+letter / mod1+Ctrl+letter / mod1+Ctrl+Shift+
    // letter (whichever of Shift/Ctrl isn't already mod1 itself). "Tab"
    // takes the same prefixes. Overrides any prior mapping for that exact
    // key, including the startup defaults (mod1+v/s/h/j/k/l/S-h/j/k/l/
    // C-h/j/k/l/C-S-h/j/k/l/d/Tab/S-Tab/C-Tab/C-S-Tab).
    /**
     * @brief Binds a single letter key under the mod1 modifier to a Lua callback, globally across all modes, overriding any prior mapping for that exact key.
     * @param key A bare letter for mod1+letter, or "S-"/"C-"/"C-S-" prefixed for mod1+Shift+letter / mod1+Ctrl+letter / mod1+Ctrl+Shift+letter.
     * @param lua_ref The Lua registry reference to invoke when the key is pressed.
     * @param repeat Whether holding the key should keep re-firing it at the OS key-repeat rate (see HandleMod1Shortcuts) -- off by
     * default since most mod1 actions (split, close buffer, popout toggle, ...) aren't safe to repeat; resize_pane's S-h/j/k/l
     * bindings are the one default case that opts in.
     * @param normal_only When true the mapping only fires in Normal mode; in any other mode the key is left unconsumed, as if
     * unbound (mod1+b's border toggle is the default case that uses it).
     */
    void RegisterMod1Mapping(const std::string &key, int lua_ref, bool repeat = false, bool normal_only = false);
    // mep.map_g(key, fn): binds a single letter key after a leading "g"
    // in Normal mode (e.g. "d" for "gd") to a Lua callback -- for
    // g-prefixed actions mep's own built-in motions don't already claim
    // (gg/ge/gE/gu/gU/gJ/gv), since a bare mep.map only ever sees a
    // single already-unprefixed keystroke (RegisterLuaMapping's own doc
    // comment) and can't reach anything typed after a pending "g".
    /**
     * @brief Binds a single letter key after a leading "g" in Normal mode to a Lua callback.
     * @param key The letter following "g" (e.g. "d" for "gd").
     * @param lua_ref The Lua registry reference to invoke when the sequence is pressed.
     */
    void RegisterGMapping(const std::string &key, int lua_ref);
    // mep.map_g_visual(key, fn): same as RegisterGMapping, but consulted
    // from DispatchVisualKey's own pending_g_ handling instead -- Visual
    // mode's g-prefix dispatch is a separate function with its own
    // hardcoded gu/gU/gq/gg/ge/gE cases and never looks at g_mappings_
    // (see DispatchVisualKey), so a Normal-mode-only "gl" registered via
    // mep.map_g would silently no-op if typed while a Visual selection is
    // active -- this table is what lets e.g. "gl" replace-selection work
    // in Visual mode without colliding with Normal mode's own "gl".
    /**
     * @brief Binds a single letter key after a leading "g" in Visual mode to a Lua callback, separately from RegisterGMapping's Normal-mode table.
     * @param key The letter following "g" (e.g. "l" for "gl").
     * @param lua_ref The Lua registry reference to invoke when the sequence is pressed.
     */
    void RegisterVisualGMapping(const std::string &key, int lua_ref);
    // mep.map_bracket_prev(key, fn) / mep.map_bracket_next(key, fn):
    // same shape as RegisterGMapping, but for a leading "[" / "]"
    // instead of "g" (e.g. "e" for "[e"/"]e" LSP diagnostic navigation).
    // Kept as two separate tables/entry points (mirroring pending_g_'s
    // own single table) rather than one keyed by "[e"/"]e" strings, so
    // the consuming dispatch doesn't need to reconstruct which bracket
    // was pressed from state that's already been cleared by the time it
    // runs.
    /**
     * @brief Binds a single letter key after a leading "[" to a Lua callback (e.g. LSP diagnostic navigation).
     * @param key The letter following "[".
     * @param lua_ref The Lua registry reference to invoke when the sequence is pressed.
     */
    void RegisterBracketPrevMapping(const std::string &key, int lua_ref);
    /**
     * @brief Binds a single letter key after a leading "]" to a Lua callback (e.g. LSP diagnostic navigation).
     * @param key The letter following "]".
     * @param lua_ref The Lua registry reference to invoke when the sequence is pressed.
     */
    void RegisterBracketNextMapping(const std::string &key, int lua_ref);
    /**
     * @brief Sets which modifier key acts as mod1 for pane/window shortcuts.
     * @param name "alt" (default), "ctrl", "shift", or "super"/"cmd"/"meta".
     */
    void SetMod1(const std::string &name);
    // direction: "left"/"down"/"up"/"right". Moves focus to the pane best
    // positioned that way from the active one (most overlap along the
    // perpendicular axis, then closest); a no-op if there is none -- unless
    // a sidebar is docked on that edge and open, in which case focus steps
    // into it instead (the one focused last time if it's still open on
    // that edge, else the topmost of that edge's stack). Sidebars aren't
    // nodes in the split tree, so this is handled as a special case rather
    // than by extending FindNeighborPaneId's geometry: when called while a
    // sidebar is focused (Mode::Sidebar), the direction pointing back
    // toward the pane content blurs the sidebar (focus returns to whatever
    // pane was active, without closing it -- unlike q/mod1+d); up/down
    // step to the sidebar stacked above/below it in the same left/right
    // dock (see SidebarInstance::stack_share); other directions are a
    // no-op.
    /**
     * @brief Moves focus to the neighboring pane best positioned in a direction, or into a docked sidebar on that edge; a no-op if there is none.
     * @param direction "left"/"down"/"up"/"right".
     */
    void NavigatePaneDirection(const std::string &direction);
    // direction: "left"/"down"/"up"/"right". Moves the split boundary
    // between the active pane and its neighbor that way by `step` (a
    // fraction of the split's extent, kDefaultResizeStep if omitted/<=0).
    // Mirrors mep.nvim's mep.window.panes.resize: grows the active pane if
    // it has a neighbor in that direction, otherwise shrinks it against
    // whatever neighbor it does have on that axis (so opposite keys always
    // do opposite things); a no-op if the active pane is alone on that
    // axis. Walks up past split levels on the wrong axis (e.g. resizing
    // left/right skips over a Horizontal ancestor) to find the nearest one
    // that can actually satisfy the resize. When a sidebar is focused
    // instead of a pane, resizes that sidebar's fixed column/row size by a
    // few cells per call instead (on the axis matching its own dock edge --
    // `step` is ignored there, since it's a split-tree share fraction, not
    // a cell count; the whole dock follows, since same-edge sidebars share
    // one column), while up/down on a left/right-docked sidebar moves the
    // divider between it and the sidebar stacked next to it instead
    // (SetSidebarStackShares), with the same grow-against-next-else-shrink-
    // against-previous convention as panes.
    /**
     * @brief Grows or shrinks the active pane (or a focused sidebar) against its neighbor in a direction.
     * @param direction "left"/"down"/"up"/"right".
     * @param step Fraction of the split's extent to move the boundary by (kDefaultResizeStep if omitted/<=0); ignored for a focused sidebar.
     */
    void ResizeActivePane(const std::string &direction, float step = 0.0f);
    // Sets the active pane's share of its immediate parent split to an
    // absolute fraction (clamped to [kMinPaneShare, 1 - kMinPaneShare])
    // instead of nudging it by a step like ResizeActivePane -- only
    // meaningful when that parent has exactly two children (a no-op
    // otherwise), since a third sibling would leave it ambiguous which one
    // gives up the rest. Used by project_open to give the readme pane ~2/3
    // of the height and the terminal pane the remaining ~1/3. Exposed to
    // Lua as mep.pane_set_share().
    /**
     * @brief Sets the active pane's share of its immediate parent split to an absolute fraction; a no-op unless the parent has exactly two children.
     * @param fraction The desired share, clamped to [kMinPaneShare, 1 - kMinPaneShare].
     */
    void SetActivePaneShare(float fraction);

    // Adds a new full-width pane along the *bottom* of the active tab --
    // vim's `:botright split` -- by re-rooting the tab's split tree under
    // a Horizontal node whose children are [old root, new leaf], rather
    // than splitting the focused pane the way SplitCurrentPane does (which
    // would leave the new pane only as wide as that one pane inside a
    // vsplit). The new leaf shows `buffer_id` and becomes the active pane
    // (Terminal mode if it's a terminal, via SyncModeToActivePaneBuffer);
    // `share` is its fraction of the tab's height. Built for the per-tab
    // terminal toggle (kBuiltinTabTerminal), exposed to Lua as
    // mep.pane_split_bottom(). A no-op for an invalid/deleted buffer id.
    /**
     * @brief Opens a new full-width pane along the bottom of the active tab showing a buffer, and focuses it.
     * @param buffer_id The buffer the new pane shows (a no-op if invalid or deleted).
     * @param share The new pane's fraction of the tab's height, clamped to [kMinPaneShare, 1 - kMinPaneShare].
     */
    void SplitTabBottom(int buffer_id, float share);
    /**
     * @brief Opens a new full-height pane along the left of the active tab showing a buffer, and focuses it.
     * @param buffer_id The buffer the new pane shows (a no-op if invalid or deleted).
     * @param share The new pane's fraction of the tab's width, clamped to [kMinPaneShare, 1 - kMinPaneShare].
     */
    void SplitTabLeft(int buffer_id, float share);
    // SplitTabLeft's mirror image: re-roots the *whole tab* into [everything
    // else | new leaf] instead of splitting whichever single pane happens
    // to be focused (SplitPaneRight below does that instead) -- so the new
    // pane always spans the tab's full height along the right edge, however
    // deeply nested the pane the user was just in. Exposed to Lua as
    // mep.pane_split_right(); built for kBuiltinActivityBar's own right-
    // docked-sidebar-as-pane commands (Structure/Todo/Tests/Notifications/
    // AI Agents) to land beside each other the same way mep.pane_split_left
    // already lands kBuiltinGit/kBuiltinBuffers beside the file tree.
    /**
     * @brief Opens a new full-height pane along the right of the active tab showing a buffer, and focuses it.
     * @param buffer_id The buffer the new pane shows (a no-op if invalid or deleted).
     * @param share The new pane's fraction of the tab's width, clamped to [kMinPaneShare, 1 - kMinPaneShare].
     */
    void SplitTabRight(int buffer_id, float share);
    // Thin public wrapper around the private SplitCurrentPane(dir,
    // file_arg, new_pane_first=false) -- opens `file_arg` in a new
    // vertical-split pane to the *right* of the focused one (focused
    // afterward), the mirror image of `:vsplit`/mep.cmd('vsplit')'s own
    // vim-standard left default. Exposed to Lua as mep.vsplit_right();
    // built for the org-mode Run button's output preview
    // (kBuiltinRunButton, main.cpp).
    /**
     * @brief Opens a file in a new vertical-split pane to the right of the focused one, and focuses it.
     * @param file_arg The file to open in the new pane.
     */
    void SplitPaneRight(const std::string &file_arg) { SplitCurrentPane(SplitDir::Vertical, file_arg, false); }
    // Mirror of SplitPaneRight, one axis over: a new horizontal-split pane
    // *below* the focused one (focused afterward), instead of `:split`/
    // mep.cmd('split')'s own vim-standard above default. `file_arg` empty
    // duplicates the current buffer, same as a bare `:split`. Exposed to
    // Lua as mep.split_below(); built for stacking a newly opened paneable
    // sidebar (kBuiltinGit's mep.git_open_pane) *underneath* one that's
    // already there instead of pushing it down and taking its place at
    // the top.
    /**
     * @brief Opens a file (or duplicates the current buffer, if empty) in a new horizontal-split pane below the focused one, and focuses it.
     * @param file_arg The file to open in the new pane, or empty to duplicate the current buffer.
     */
    void SplitPaneBelow(const std::string &file_arg) { SplitCurrentPane(SplitDir::Horizontal, file_arg, false); }
    // Lua-facing FocusPaneById: reports whether `pane_id` was a real leaf
    // pane of the active tab (and so got focused) instead of silently
    // doing nothing, so a script can fall back to another target.
    /**
     * @brief Focuses a pane of the active tab by id, for Lua (mep.pane_focus()).
     * @param pane_id The pane to focus.
     * @return True if the pane exists in the active tab and is now focused, false (no-op) otherwise.
     */
    bool FocusPaneByIdForLua(int pane_id);

    // --- Mouse-driven pane/tab interaction (main.cpp's own per-frame hit-
    // testing against pane/border/tab-chip rects calls into these; there's
    // no Lua binding for any of them, this is chrome, not scriptable
    // editing state) ---
    //
    // Makes `pane_id` the active pane within the current tab (a no-op if
    // it isn't a real leaf pane in this tab) -- unlike NavigatePaneDirection,
    // jumps straight to an explicit target instead of walking a direction,
    // since a mouse click/drop already knows exactly which pane it landed
    // on. Used for "click any pane's header/tab chip to focus it" and by
    // the drag-and-drop methods below's own "you're now looking at where
    // you dropped it" convention.
    /**
     * @brief Makes a pane the active pane within the current tab, for mouse-driven focus.
     * @param pane_id The id of the pane to focus (a no-op if it isn't a real leaf pane in this tab).
     */
    void FocusPaneById(int pane_id);
    // Drag-and-drop "drop in the pane's center": moves buffer_id's tab out
    // of source_pane_id's buffer_tabs and into dest_pane_id's, then
    // focuses dest_pane_id. Mirrors PaneMoveBufferTabToNeighbor's exact
    // fixup/ClosePane-if-empty logic (erasing at the tab's own index, not
    // assuming it's the pane's currently-active tab -- a drag can start
    // from any chip, not just the focused one), parameterized by an
    // explicit destination pane id (resolved by mouse position) instead of
    // FindNeighborPaneId's direction-based lookup. Unlike that function,
    // this DOES move focus to the destination -- real drag-and-drop UX,
    // not a keyboard-driven move that deliberately leaves you in place.
    // A no-op if source_pane_id == dest_pane_id, buffer_id isn't actually
    // one of source's tabs, or either pane can't be found.
    /**
     * @brief Drag-and-drop "drop in the pane's center": moves a buffer's tab from one pane to another and focuses the destination.
     * @param source_pane_id The pane the tab is currently in.
     * @param buffer_id The id of the buffer whose tab is being moved.
     * @param dest_pane_id The pane the tab is moved into.
     */
    void MoveBufferTabToPane(int source_pane_id, int buffer_id, int dest_pane_id);
    // Drag-and-drop "drop on an edge": removes buffer_id from
    // source_pane_id (same fixup/ClosePane-if-empty as MoveBufferTabToPane
    // above), then splits dest_pane_id's own leaf node along `dir`
    // (Vertical = left/right, Horizontal = top/bottom -- matches
    // SplitCurrentPane's own axis convention), placing a *new* leaf for
    // buffer_id `before` (left/top) or after (right/bottom) dest's
    // existing content, mirroring SplitCurrentPane's exact node-mutation
    // shape. Focuses the new leaf. A no-op if source_pane_id ==
    // dest_pane_id or either pane can't be found.
    /**
     * @brief Drag-and-drop "drop on an edge": removes a buffer's tab from its source pane and splits the destination pane to hold it in a new leaf, which is focused.
     * @param source_pane_id The pane the tab is currently in.
     * @param buffer_id The id of the buffer whose tab is being moved.
     * @param dest_pane_id The pane whose leaf node is split to hold the new leaf.
     * @param dir The split axis (Vertical = left/right, Horizontal = top/bottom).
     * @param before Whether the new leaf is placed before (left/top) or after (right/bottom) the destination's existing content.
     */
    void SplitPaneWithBufferTab(int source_pane_id, int buffer_id, int dest_pane_id, SplitDir dir, bool before);
    // Drop target for a file dragged out of a sidebar (main.cpp's
    // PaneDragKind::FileDrop): opens `path` in pane `dest_pane_id` (center
    // zone, `split == false`) or in a fresh leaf split off that pane
    // (`dir`/`before` as in SplitPaneWithBufferTab). Goes through LoadFile
    // so images/PDFs/HTML/office files get their viewers exactly as `:e`
    // would; the new pane becomes the active one.
    void OpenFileInPane(int dest_pane_id, const std::string &path, bool split, SplitDir dir, bool before);
    void OpenFileToRight(const std::string &path, int keep_buffer = -1);
    bool CanInsertAtTextCursor() const;
    // OpenFileInPane's counterpart for a buffer that is already open: the
    // drop target for a row dragged out of the Buffers sidebar
    // (SidebarWidget::drag_buffer_id). Shows `buffer_id` in
    // `dest_pane_id` -- appended to that pane's own tab strip, like
    // MoveBufferTabToPane's destination half, except nothing is removed
    // from a source pane since a sidebar row was never a tab in the first
    // place -- or, with `split`, in a fresh `dir`/`before` leaf split off
    // it. Unlike routing through the path (LoadFile), this needs no file
    // at all, so terminals and scratch buffers drop like any other.
    void OpenBufferInPane(int dest_pane_id, int buffer_id, bool split, SplitDir dir, bool before);
    // "Show this buffer somewhere that isn't a navigator": opens
    // `buffer_id` in the active pane when that's an ordinary document
    // pane, and otherwise -- the active pane being the Buffers sidebar
    // itself, the file tree, git status, any other list you activate rows
    // in -- in the nearest non-navigator pane in `direction`
    // (FindNeighborPaneId's "left"/"right"/"up"/"down"), splitting the
    // active pane that way when there is no such neighbor. Without this,
    // a pane-hosted Buffers sidebar's own rows open *over* the sidebar,
    // replacing the list you were clicking in. Returns the pane the
    // buffer ended up in, or -1 if `buffer_id` isn't a live buffer.
    int OpenBufferBeside(int buffer_id, const std::string &direction);
    // Whether a pane showing `buffer_id` is a navigator rather than a
    // document: a sidebar rendered as a pane (Mode::SidebarPane), or a
    // list buffer that publishes a row->path drag resolver (the file
    // tree). Both are places you pick things *from*, never places to open
    // a picked thing *into* -- see OpenBufferBeside.
    bool IsNavigatorPaneBuffer(int buffer_id) const;
    // Border-drag resize: sets node->shares[child_index] to `new_share`
    // (clamped so both it and shares[child_index+1] stay >= kMinPaneShare),
    // taking the difference out of shares[child_index+1] so their combined
    // total is preserved -- the N-ary-sibling-aware analog of
    // SetActivePaneShare (which only ever touches a node with exactly 2
    // children, its own immediate parent). Calls EnsureShares itself, so
    // it's safe to call on a node whose shares aren't populated yet.
    /**
     * @brief Border-drag resize: sets a split child's share to a new value, taking the difference out of the next sibling so their combined total is preserved.
     * @param node The split node being resized.
     * @param child_index The index of the child whose share is being set.
     * @param new_share The desired share, clamped so both it and the next sibling's share stay >= kMinPaneShare.
     */
    void SetPaneBorderShare(SplitNode *node, int child_index, float new_share);
    // Ensures node->shares is populated (EnsureShares) and returns the
    // combined share of children[child_index] and [child_index+1] -- used
    // to capture a border-drag's fixed pair total at drag *start*, before
    // any dragging/SetPaneBorderShare call has happened yet. 0 if
    // child_index is out of range.
    /**
     * @brief Returns the combined share of two adjacent split children, captured at border-drag start before any resizing.
     * @param node The split node being resized.
     * @param child_index The index of the first of the two adjacent children (0 if out of range).
     * @return The pair's combined share.
     */
    float PaneBorderPairTotal(SplitNode *node, int child_index);

    // `args`: empty runs an interactive shell (the passwd db's login
    // shell, falling back to $SHELL then /bin/sh); non-empty is run as a
    // single command line via `shell -c args` (so `:terminal htop` works
    // the same way a real shell's own command-line-in-one-string does).
    // Attaches the terminal to the currently active pane -- a fresh buffer
    // stands in for it (see TerminalSession: the real content is the VTerm
    // grid, not that buffer's text) -- and enters Mode::Terminal
    // immediately, keys forwarding live to the child. Never splits: this
    // is what `:terminal`/`:term` runs, and callers wanting a terminal
    // beside something arrange the layout themselves first (e.g. the
    // built-in project_open's terminal-below-the-readme split, which needs
    // the new pane on the *bottom* rather than SplitCurrentPane's
    // above/left default). Exposed to Lua as mep.terminal_here().
    /**
     * @brief Attaches a terminal to the currently active pane in place, without splitting.
     * @param args Empty for an interactive shell, non-empty to run `shell -c args`.
     */
    void OpenTerminalInPlace(const std::string &args);
    // The argv form OpenTerminalInPlace itself builds on: runs `argv`
    // directly (execvp, no `$SHELL -c` in between -- so no shell quoting
    // for callers passing a multi-line argument like a system prompt) in
    // the currently active pane. `title` is what the pane's buffer tab
    // shows; empty falls back to argv[0]. Behind mep.terminal_here_argv.
    /**
     * @brief Attaches a terminal running `argv` directly (no shell wrapper) to the currently active pane in place.
     * @param argv Program and arguments; argv[0] is resolved via PATH.
     * @param title Buffer-tab title; empty uses argv[0].
     */
    void OpenTerminalInPlaceArgv(const std::vector<std::string> &argv, const std::string &title);

    // Also used directly by main.cpp to open a file passed on argv (native
    // builds only -- a no-op with a status message under Emscripten).
    // `force_text`: for an .html/.htm path, opens the plain-text view
    // instead of the rendered :Browse view -- the escape hatch behind the
    // literal `:e`/`:edit` ex-command (RunCommand), which is the only
    // caller that passes true. mep.open (Lua, the "just open this file,
    // default view" primitive every picker/sidebar/LSP jump uses instead
    // of `mep.cmd('e ' .. path)`) always passes false. See
    // ConvertHtmlBufferToText/ConvertTextBufferToHtml's own comments for
    // how an existing buffer for the same path gets reused across a
    // force_text mismatch instead of duplicated.
    /**
     * @brief Opens (or switches to) a buffer for a file path, resetting the pane's cursor/scroll as a fresh open.
     * @param path The file path to open.
     * @param force_text For an .html/.htm path, opens the plain-text view instead of the rendered :Browse view.
     */
    void LoadFile(const std::string &path, bool force_text = false);
    // Bare `:e`/`:e!` (RunCommand) -- re-reads the *current* buffer's own
    // file from disk in place, unlike LoadFile(path), which always opens
    // (or switches to) a buffer for a given path and resets the pane's
    // cursor/scroll as a fresh-open would. `force`: skip the unsaved-
    // changes guard (`:e!`), matching QuitCurrent/NewBuffer's own
    // force/E37 convention. Cursor position is preserved (clamped, in
    // case the file shrank) rather than reset to {0,0} -- reloading is
    // "refresh what's on disk", not "open a new file", and the classic
    // use case (an external tool regenerated this file, or `git checkout`
    // reverted it) is exactly the case where staying roughly in place
    // matters.
    /**
     * @brief Re-reads the current buffer's own file from disk in place, preserving the (clamped) cursor position.
     * @param force Skip the unsaved-changes guard (`:e!`).
     */
    void ReloadCurrentBuffer(bool force);
    // Startup-only cleanup for main()'s own `LoadFile(argv[1])` call:
    // every LoadFile branch acquires a buffer via FindOrCreateBuffer or
    // an OpenXInPlace helper, none of which special-case "there's
    // currently exactly one buffer and it's still the pristine, never-
    // edited one Editor::Editor() made" the way a real `vim file.txt`
    // reuses buffer 1 for the file named on its own command line -- so
    // opening a file this way always left that first buffer behind,
    // empty and reachable only by cycling into it via :bn/:bp. A no-op
    // unless buffer 0 is still exactly that pristine placeholder *and*
    // isn't the active buffer (i.e. LoadFile did create a new one to
    // switch to). Only safe to call this early in startup: it shifts
    // every remaining buffer's id down by one, and the active pane's own
    // buffer_id is the sole reference to any of them at this point (no
    // splits/tabs/terminals/other buffers exist yet to also fix up).
    /**
     * @brief Startup-only cleanup that removes the pristine placeholder buffer 0 left behind after main() opens a file via argv, shifting later buffer ids down by one.
     */
    void DropUnusedInitialBuffer();
    // Returns true on success; false (with a status message set) if the
    // path is empty or the write failed.
    /**
     * @brief Writes the current buffer's content to a file path.
     * @param path The file path to save to.
     * @param force Overwrite even when the file changed on disk under the buffer (`:w!`) -- see SaveBuffer.
     * @return True on success; false (with a status message set) if the path is empty or the write failed.
     */
    bool SaveFile(const std::string &path, bool force = false);

    // Directory listing shared by mep.list_dir (Lua, lua_env.cpp -- the
    // file-tree sidebar's data source) and command-line path completion
    // (UpdateCmdlineCompletion): native builds read the real filesystem;
    // wasm builds go through the same loopback bridge as LoadFile/SaveFile
    // (empty when not launched via `just run-wasm`). Entries aren't sorted or
    // filtered -- callers that want directories-first-then-alpha order
    // (both current callers do) sort the result themselves.
    struct DirEntry {
        std::string name;
        bool is_dir;
        // An opaque, monotonically-comparable last-write-time value (native
        // builds only -- always 0 under wasm) -- NOT a real epoch timestamp
        // (std::filesystem::file_time_type's own epoch is unspecified), only
        // meaningful for "did this change since I last looked" comparisons.
        // Added for the R language UI mode's figure poll (kBuiltinLanguageUiR,
        // main.cpp): a figure can now be rewritten in place (mep_capture_plot,
        // same filename) without the containing directory's entry *count*
        // changing, so detecting "did the currently-viewed one actually
        // change" needs this instead.
        double mtime = 0;
    };
    /**
     * @brief Lists the entries of a directory, unsorted and unfiltered.
     * @param path The directory path to list.
     * @return The directory's entries (native builds read the real filesystem; wasm builds go through the loopback bridge).
     */
    std::vector<DirEntry> ListDirectory(const std::string &path) const;

    // Persisted project-root bookmark list (mep.projects() picker, Phase
    // 16). Same native-vs-wasm-bridge split as ListDirectory: native reads/
    // writes $XDG_DATA_HOME/mep/projects.json directly; wasm routes through
    // the `just run-wasm` loopback bridge (empty/no-op without one, e.g. a bare
    // browser tab).
    /**
     * @brief Returns the persisted list of bookmarked project-root paths.
     * @return The bookmarked project paths.
     */
    std::vector<std::string> ListProjects() const;
    /**
     * @brief Adds a project-root path to the persisted bookmark list.
     * @param path The project path to add.
     */
    bool AddProject(const std::string &path);
    /**
     * @brief Removes a project-root path from the persisted bookmark list.
     * @param path The project path to remove.
     */
    void RemoveProject(const std::string &path);

    // --- Menu-facing API (called from main.cpp's menu bar actions) ---
    /**
     * @brief Undoes the last change, as if "u" were pressed.
     */
    void Undo();
    /**
     * @brief Redoes the last undone change, as if Ctrl-r were pressed.
     */
    void Redo();
    // Copy/Cut the current visual selection, or the current line if not in
    // Visual mode -- the same fallback a GUI menu's Copy/Cut needs when
    // there's no explicit selection.
    /**
     * @brief Copies the current Visual selection, or the current line if not in Visual mode, into the unnamed register.
     */
    void Copy();
    /**
     * @brief Cuts the current Visual selection, or the current line if not in Visual mode, into the unnamed register.
     */
    void Cut();
    /**
     * @brief Pastes the unnamed register's contents at the cursor.
     */
    void Paste();
    // System clipboard bridge (also behind mep.clipboard_get/set in
    // lua_env.cpp). Native builds go through raylib's GLFW clipboard (X11
    // CLIPBOARD selection, Wayland, Win32, Cocoa); the
    // wasm build goes through navigator.clipboard via mep_js_clipboard_*
    // (editor.cpp) and is best-effort there -- reads only see what a
    // paste event or a focus-time readText() managed to cache. Both are
    // no-ops before the window exists (IsWindowReady()), so nothing here
    // ever touches GLFW from a headless context. Reads normalize CRLF to
    // LF; an empty/unavailable clipboard reads as "".
    std::string SystemClipboardRead();
    void SystemClipboardWrite(const std::string &text);
    // Replaces the active pane's buffer with a single empty line. Refuses
    // (with a status message, like :q) if there are unsaved changes.
    /**
     * @brief Replaces the active pane's buffer with a single empty line.
     */
    void NewBuffer();
    // Opens the command line pre-filled with `prefix`, e.g. "e " for a
    // menu's Open action, so the user only has to type the filename.
    /**
     * @brief Opens the command line pre-filled with a prefix, for menu actions that only need the user to type the rest.
     * @param prefix The text to pre-fill the command line with.
     */
    void BeginCommand(const std::string &prefix);
    // Runs a command line as if the user typed ":<cmd>" and pressed Enter.
    /**
     * @brief Runs a command line as if the user typed ":<cmd>" and pressed Enter.
     * @param cmd The command text to run (without the leading colon).
     */
    void RunCommand(const std::string &cmd);

    // :CollabJoin / :CollabLeave. Collaboration follows the active text
    // buffer and merges remote CRDT operations at the next input frame.
    struct CollaborationPeerInfo { std::string id, name; int row = 0, col = 0; bool has_location = false; };
    /**
     * @brief Reports whether a :CollabJoin collaboration session is currently active.
     * @return True if collaboration is active.
     */
    bool CollaborationActive() const;
    /**
     * @brief Returns the remote human peers of the active collaboration session.
     * @return The current collaboration peers.
     */
    std::vector<CollaborationPeerInfo> CollaborationPeers() const;
    // Which buffer :CollabJoin is attached to (-1 if collaboration isn't
    // active) -- CollaborationPeerInfo itself carries no buffer identity
    // since collaboration is single-buffer; Participants() (below) is
    // what attaches this to each human peer for rendering.
    /**
     * @brief Returns the id of the buffer :CollabJoin is attached to.
     * @return The collaboration buffer id, or -1 if collaboration isn't active.
     */
    int CollaborationBufferId() const { return collaboration_buffer_id_; }

    // --- Participants (COLLAB_CURSORS_PLAN.md): a unified view of every
    // remote editor of this project -- human collaborators (:CollabJoin)
    // and connected AI agents (src/agent_rpc.cpp), for rendering a real
    // named/colored cursor per participant plus a tab-bar "who's here"
    // list. Pull-based (recomputed fresh each call, same pattern as
    // CollaborationPeers() itself, which this wraps for the Human half) --
    // no persisted list on Editor, nothing to keep push-synchronized.
    enum class ParticipantKind { Human, Agent };
    struct ParticipantInfo {
        std::string id, name;
        ParticipantKind kind = ParticipantKind::Human;
        int buffer_id = -1;
        int row = 0, col = 0;
        bool has_location = false;
        // Agent-only (always "" for a Human participant) -- "idle" |
        // "thinking" | "writing" | "awaiting_input" | "done", or "" if
        // the agent has never reported one. See agent_rpc.h's
        // AgentParticipant::status for where this comes from.
        std::string status;
        // Agent-only: the `:terminal` buffer the agent runs inside, -1 if
        // unknown (see AgentParticipant::terminal_buffer_id).
        int terminal_buffer_id = -1;
    };
    /**
     * @brief Returns a unified, freshly-recomputed view of every remote editor of this project: human collaborators and connected AI agents.
     * @return The current participants.
     */
    std::vector<ParticipantInfo> Participants() const;
    // Registers/updates a synthetic, locally-driven participant -- for a
    // Lua-side feature (e.g. mep.ai_send_buffer's streaming) that wants the
    // same tab-bar chip + in-buffer robot cursor a real socket-connected
    // mep-agent gets "for free", without actually going through
    // agent_rpc.cpp. Upserts by `id`; call again each streamed delta to
    // move the cursor. `status` follows the same agent status vocabulary
    // ParticipantInfo::status documents ("thinking"/"writing"/etc, or "").
    /**
     * @brief Registers or updates a synthetic, locally-driven participant, giving a Lua-side streaming feature its own tab-bar chip and in-buffer cursor.
     * @param id The participant's unique id (upserted by this key).
     * @param name The participant's display name.
     * @param buffer_id The id of the buffer the participant's cursor is in.
     * @param row The participant's cursor row.
     * @param col The participant's cursor column.
     * @param status The agent status vocabulary ("thinking"/"writing"/etc.), or "".
     */
    void SetLocalParticipant(const std::string &id, const std::string &name, int buffer_id, int row, int col, const std::string &status = "");
    // Removes a local participant added via SetLocalParticipant (e.g. once
    // a stream finishes or is cancelled) -- a no-op if `id` isn't one.
    /**
     * @brief Removes a local participant added via SetLocalParticipant.
     * @param id The id of the participant to remove (a no-op if `id` isn't one).
     */
    void ClearLocalParticipant(const std::string &id);
    // Moves the local user's own cursor to participant `id`'s last-known
    // position -- switching the active pane's buffer first if the
    // participant is somewhere else (an AI agent, unlike a human
    // collaborator, can be positioned in any buffer, not just the single
    // one :CollabJoin ever attaches to). Supersedes the old, narrower
    // JumpToCollaborator (single-buffer-only, no buffer-switch), which
    // this replaces -- click handlers for both the tab-bar participant
    // chips and the status-line collaboration chips now go through this
    // one function. Returns false (status_message_ explains why) if `id`
    // isn't a current participant or has no known location yet.
    /**
     * @brief Moves the local user's own cursor to a participant's last-known position, switching the active pane's buffer first if needed.
     * @param id The id of the participant to jump to.
     * @return False (with status_message_ explaining why) if `id` isn't a current participant or has no known location yet; true otherwise.
     */
    bool JumpToParticipant(const std::string &id);

    // --- Modal overlays (NVIM_PARITY_PLAN.md Part I Phase 3) ---
    // vim.ui.input/vim.ui.select/confirm-dialog equivalents: each takes
    // over input until confirmed/cancelled, restores whatever mode was
    // active before it opened, and invokes `on_done_ref` (a Lua function
    // registered via luaL_ref) exactly once, then unrefs it. Only one
    // overlay may be active at a time (mode_ already enforces that).
    //   Prompt:  on_done(text) on Enter, on_done() [nil] on Escape.
    //   Confirm: on_done(true/false) always (Escape counts as false).
    //   Select:  on_done(1-indexed index) on Enter, on_done() [nil] on Escape.
    /**
     * @brief Opens a vim.ui.input-equivalent modal text prompt, taking over input until confirmed or cancelled.
     * @param title The prompt's title text.
     * @param default_text The initial text pre-filled in the input.
     * @param on_done_ref A Lua function ref, called with the entered text on Enter or with nil on Escape, then unrefed.
     * @param masked Whether to render the input masked (e.g. for a password).
     */
    void BeginPrompt(const std::string &title, const std::string &default_text, int on_done_ref,
                      bool masked = false);
    // Same as BeginPrompt, but for a native C++ caller (a toolbar button's
    // own click handler in main.cpp, not Lua) that has no Lua function ref
    // to hand it -- HandlePromptInput calls `on_done` directly instead of
    // through lua_->CallRefWithString when this is set, and does NOT call
    // it on Escape (cancel), matching BeginPrompt's own on_done() case
    // simply being skipped rather than called with an empty string.
    /**
     * @brief Same as BeginPrompt, but for a native C++ caller with a std::function callback instead of a Lua ref; not invoked on Escape.
     * @param title The prompt's title text.
     * @param default_text The initial text pre-filled in the input.
     * @param on_done Callback invoked with the entered text on Enter.
     */
    void BeginPromptNative(const std::string &title, const std::string &default_text,
                            std::function<void(const std::string &)> on_done, bool masked = false);
    /**
     * @brief Opens a confirm-dialog-equivalent modal, taking over input until answered.
     * @param message The confirmation message text.
     * @param default_yes The default answer highlighted/used.
     * @param on_done_ref A Lua function ref, called with true/false (Escape counts as false), then unrefed.
     */
    void BeginConfirm(const std::string &message, bool default_yes, int on_done_ref);
    /**
     * @brief Opens a confirm-dialog-equivalent modal driven by a native C++ callback instead of a Lua ref.
     * @param message The confirmation message text.
     * @param default_yes The default answer used when the user presses Enter (Escape always counts as false).
     * @param on_done Callback invoked with the answer (true = yes, false = no/cancel).
     * @param danger When true, the overlay renders in red with a warning header (for irreversible/destructive actions).
     *
     * The native analogue of BeginConfirm, mirroring BeginPromptNative: lets
     * C++ flows (e.g. WorkspaceRemove's force-delete confirmation) gate an
     * action behind an explicit y/n without round-tripping through Lua.
     */
    void BeginConfirmNative(const std::string &message, bool default_yes,
                             std::function<void(bool)> on_done, bool danger = false);
    /**
     * @brief Opens a vim.ui.select-equivalent modal item picker, taking over input until confirmed or cancelled.
     * @param title The picker's title text.
     * @param items The selectable item labels, each of which may contain '\\n's the renderer draws as its own rows.
     * @param on_done_ref A Lua function ref, called with the 1-indexed chosen index on Enter or with nil on Escape, then unrefed.
     * @param on_key_ref Optional Lua function ref for keys the overlay itself does not use, called with (key, 1-indexed highlighted item); returning true keeps the overlay open. Unrefed with on_done_ref.
     */
    void BeginSelect(const std::string &title, std::vector<std::string> items, int on_done_ref, int on_key_ref = 0);
    // Preview: no callback -- purely informational (e.g. git-gutter's
    // hunk preview), dismissed by any keypress or a click, restoring
    // whatever mode was active before it opened. `text` may contain
    // embedded '\n's; the renderer splits and draws one line each.
    /**
     * @brief Opens a purely informational modal overlay (e.g. a git-gutter hunk preview), dismissed by any keypress or click.
     * @param title The preview's title text.
     * @param text The preview text, split on embedded '\n's for rendering.
     */
    void BeginPreview(const std::string &title, const std::string &text);
    // Replaces an open preview's text without touching the mode stack --
    // BeginPreview records the mode it is covering, so calling it again
    // over its own box would make dismissing restore into Preview and
    // strand the overlay. A no-op when no box is open, which is what
    // makes it safe to call from a streaming callback the user may have
    // already dismissed.
    /**
     * @brief Replaces the open preview overlay's text; a no-op when none is showing.
     * @param text The new preview text, split on embedded '\n's for rendering.
     */
    void UpdatePreview(const std::string &text);
    // One key a preview box answers to instead of being dismissed by:
    // pressing it closes the box and runs `on_action_ref`. For a box
    // that has somewhere further to go -- a short answer that can be
    // reopened as a full discussion -- so the next step is one keystroke
    // rather than dismiss-then-find-the-command. `hint` names it in the
    // box's own footer. Cleared when the box closes.
    /**
     * @brief Gives the open preview overlay one action key, which closes it and calls a Lua ref.
     * @param key_cp The character that triggers the action.
     * @param hint Short label for the box footer, e.g. "discuss".
     * @param on_action_ref A Lua function ref called after the box closes; unrefed when the box closes either way.
     */
    void SetPreviewAction(int key_cp, const std::string &hint, int on_action_ref);
    /**
     * @brief Returns the open preview overlay's action-key hint, or "" when it has no action key.
     */
    const std::string &PreviewActionHint() const { return preview_action_hint_; }
    /**
     * @brief Returns the open preview overlay's action key as a character, or 0 when it has none.
     */
    int PreviewActionKey() const { return preview_action_key_; }

    // Read access for main.cpp's renderer.
    /**
     * @brief Returns the active prompt overlay's title text.
     * @return The prompt title.
     */
    const std::string &PromptTitle() const { return prompt_title_; }
    /**
     * @brief Returns the active prompt overlay's current input text.
     * @return The prompt input text.
     */
    const std::string &PromptInput() const { return prompt_input_; }
    /**
     * @brief Returns the byte offset of the prompt overlay's insertion caret within PromptInput().
     * @return The caret byte offset (on a UTF-8 boundary).
     */
    size_t PromptCursor() const { return prompt_cursor_; }
    /**
     * @brief Reports whether the active prompt overlay renders its input masked.
     * @return True if the input is masked.
     */
    bool PromptMasked() const { return prompt_masked_; }
    /**
     * @brief Returns the active confirm overlay's message text.
     * @return The confirm message.
     */
    const std::string &ConfirmMessage() const { return confirm_message_; }
    /**
     * @brief Returns the active confirm overlay's default answer.
     * @return True if the default answer is yes.
     */
    bool ConfirmDefaultYes() const { return confirm_default_yes_; }
    /**
     * @brief Whether the active confirm is a destructive-action warning that should render in red.
     * @return True for a danger-styled confirm (e.g. force-deleting a workspace with unsaved work).
     */
    bool ConfirmDanger() const { return confirm_danger_; }
    /**
     * @brief Returns the active select overlay's title text.
     * @return The select title.
     */
    const std::string &SelectTitle() const { return select_title_; }
    /**
     * @brief Returns the active select overlay's item labels.
     * @return The select items.
     */
    const std::vector<std::string> &SelectItems() const { return select_items_; }
    /**
     * @brief Returns the active select overlay's currently highlighted item index.
     * @return The 0-indexed selected item index.
     */
    int SelectIndex() const { return select_index_; }
    /**
     * @brief Returns the active preview overlay's title text.
     * @return The preview title.
     */
    const std::string &PreviewTitle() const { return preview_title_; }
    /**
     * @brief Returns whether a float_preview box is currently showing (mode is Preview).
     */
    bool IsPreviewOpen() const { return mode_ == Mode::Preview; }
    /**
     * @brief Dismisses the float_preview box if one is showing; a no-op otherwise.
     */
    void ClosePreview();
    // The leader key pressed over a preview box closes it AND starts the
    // which-key sequence (HandlePreviewInput), remembering the closed box's
    // title here until that sequence fires or is cancelled -- so a toggle
    // binding (<leader>bi, kBuiltinBuffers' mep.buffer_info_toggle) can tell
    // "the user is closing me" from "open me" instead of reopening the box
    // the same keystrokes just dismissed.
    /**
     * @brief Returns the title of the preview box the in-progress leader sequence dismissed, or "" if none.
     */
    const std::string &PreviewClosedByLeader() const { return preview_closed_by_leader_; }
    /**
     * @brief Returns the active preview overlay's text.
     * @return The preview text.
     */
    const std::string &PreviewText() const { return preview_text_; }

    // --- Theme engine (NVIM_PARITY_PLAN.md Part II Phase 9) ---
    // Applies a registered palette by name; false (no-op) if `name` isn't
    // registered. main.cpp's ResolveHlGroup() reads the resulting group
    // map -- everything colored through a named highlight group repaints
    // automatically on the next frame, nothing needs to be told. The one
    // exception is content baked into a cached GPU texture at draw time
    // (the PDF viewer's theme-colored recoloring, see ThemedPdfChannel in
    // main.cpp) -- that can't "just repaint" from a color lookup alone, so
    // ApplyTheme also bumps ThemeEpoch() for exactly that kind of cache to
    // key its own invalidation off of.
    /**
     * @brief Applies a registered theme palette by name, bumping ThemeEpoch() so caches that bake in resolved colors can invalidate.
     * @param name The registered theme's name.
     * @return True if applied; false (a no-op) if `name` isn't registered.
     */
    bool ApplyTheme(const std::string &name);
    /**
     * @brief Returns the currently applied theme's name.
     * @return The current theme name.
     */
    const std::string &CurrentThemeName() const { return current_theme_name_; }
    /**
     * @brief Returns the names of every registered theme.
     * @return The list of theme names.
     */
    std::vector<std::string> ThemeNames() const;
    // Bumped every time ApplyTheme actually changes current_theme_groups_.
    // Exists for caches that bake a ResolveHighlight-derived color into
    // something more expensive to redo than a per-frame redraw (currently
    // just the PDF viewer's recolored page textures) -- comparing this
    // catches a theme change even when nothing else about the cached
    // content changed, which comparing only *that* content's own version
    // (e.g. a PDF page's raster generation) would miss entirely.
    /**
     * @brief Returns a counter bumped every time ApplyTheme actually changes the active theme, for caches that bake in resolved colors to key invalidation off of.
     * @return The current theme epoch.
     */
    int ThemeEpoch() const { return theme_epoch_; }
    // Exact-name lookup into the active theme's built group map; returns
    // false if `name` isn't a known group (caller decides the fallback --
    // main.cpp's ResolveHlGroup falls back to its substring heuristic so
    // ad hoc decoration hl_group names keep working un-migrated).
    /**
     * @brief Looks up a highlight group's color in the active theme by exact name.
     * @param name The highlight group name.
     * @param out Output parameter set to the resolved color on success.
     * @return True if `name` is a known group; false otherwise (caller decides the fallback).
     */
    bool ResolveHighlight(const std::string &name, ThemeColor *out) const;
    // Raw palette lookup by theme name (not necessarily the active theme) --
    // for previews that want to show a theme's colors without switching the
    // whole app to it, e.g. the colorscheme picker's swatch preview. Returns
    // false if `name` isn't a registered theme.
    /**
     * @brief Looks up a registered theme's raw palette by name, without switching the active theme.
     * @param name The theme's name.
     * @param out Output parameter set to the theme's palette on success.
     * @return True if `name` is a registered theme; false otherwise.
     */
    bool ThemePalette(const std::string &name, Palette *out) const;
    // Resolves a VTermCell's fg color to a concrete ThemeColor -- shared by
    // main.cpp's VTermColorToRaylib (the live :terminal pane's own per-
    // frame render, which just wraps this and converts to a raylib Color)
    // and EnterTerminalNormalMode (which needs the exact same resolution
    // once, up front, to snapshot into Decorations that outlive the live
    // TerminalSession's own per-cell data). Defined here rather than
    // vterm.h/.cpp since it needs ResolveHighlight for the Default case
    // (defer to mep's own active theme) -- vterm.h itself stays free of
    // any such dependency, per its own header comment.
    /**
     * @brief Resolves a VTermColor (foreground or background) to a concrete ThemeColor, deferring to the active theme for the Default case.
     * @param c The terminal color to resolve.
     * @param is_fg Whether `c` is a foreground color (as opposed to background).
     * @return The resolved theme color.
     */
    ThemeColor ResolveVTermColor(const VTermColor &c, bool is_fg) const;

    // --- Decorations (NVIM_PARITY_PLAN.md Part I Phase 4) ---
    // Returns a stable id for `name`, creating one on first use (mirrors
    // nvim_create_namespace: idempotent by name).
    /**
     * @brief Returns a stable namespace id for a name, creating one on first use.
     * @param name The namespace name.
     * @return The namespace's id (idempotent by name, mirrors nvim_create_namespace).
     */
    int CreateNamespace(const std::string &name);
    // Clears/adds operate on the *current* buffer -- the common case for
    // every planned consumer (colorizer, todoscan, git gutter, ...), which
    // all recompute against whatever buffer they're attached to.
    /**
     * @brief Clears every decoration in a namespace within the current buffer.
     * @param ns The namespace id to clear.
     */
    void ClearNamespace(int ns);
    /**
     * @brief Adds a decoration to a namespace within the current buffer.
     * @param ns The namespace id to add to.
     * @param deco The decoration to add.
     * @return The added decoration's id.
     */
    int AddDecoration(int ns, Decoration deco);
    /**
     * @brief Reserves room for `extra` more decorations in `ns` (current buffer), ahead of a batch of AddDecoration calls.
     * @param ns The namespace.
     * @param extra How many are about to be added.
     */
    void ReserveDecorations(int ns, size_t extra) {
        std::vector<Decoration> &v = Buf().decorations[ns];
        v.reserve(v.size() + extra);
    }

    // --- Spell checking (src/spell.h) -------------------------------------
    // Loads the bundled wordlist (`dict_path`) and the user's personal
    // spellfiles (`good_path`/`wrong_path`, either may be empty). Called once
    // from main.cpp at startup with paths resolved via DashboardAssetPath /
    // DefaultPersonalPaths. Returns true if the wordlist loaded.
    bool SpellLoad(const std::string &dict_path, const std::string &good_path,
                   const std::string &wrong_path);
    bool SpellReady() const { return spell_.ready(); }
    bool SpellIsBad(const std::string &word) const { return spell_.IsMisspelled(word); }
    std::vector<std::string> SpellSuggest(const std::string &word) const { return spell_.Suggest(word); }
    void SpellAddGood(const std::string &word) { spell_.AddGood(word); }
    void SpellAddWrong(const std::string &word) { spell_.AddWrong(word); }
    bool SpellEnabled() const { return spell_enabled_; }
    void SetSpellEnabled(bool on) { spell_enabled_ = on; }
    // Replaces every misspelled word in the current visual selection with its
    // top suggestion, in one undo step; returns how many were changed. A no-op
    // (returns 0) if there is no selection or the checker isn't ready.
    int FixSpellingInVisualSelection();
    // The buffer's literal (non-prose) spans -- an org buffer's code
    // blocks, literal-output rows and inline `=verbatim=`/`~code~` spans
    // (OrgLiteralSpans, org_doc.h). Empty for every other filetype, so
    // nothing else pays for the scan. Read by every spell path that acts
    // in bulk rather than on a word the user pointed at: the squiggle
    // pass and the misspelling jumps (via mep.org_literal_spans,
    // kBuiltinSpell) and the fix-the-whole-selection command below.
    std::vector<OrgLiteralSpan> BufferLiteralSpans() const;
    // Replaces the misspelled word under the cursor with its top suggestion,
    // in one undo step; returns 1 if a word was changed, else 0.
    int FixSpellingWordUnderCursor();

    // Flattened view across every namespace in the current buffer, for
    // main.cpp's per-line rendering pass.
    /**
     * @brief Returns a flattened view across every namespace's decorations in the current buffer.
     * @return The current buffer's decorations, keyed by namespace id.
     */
    const std::unordered_map<int, std::vector<Decoration>> &CurrentBufferDecorations() const;
    // One highlight span a namespace should hold on some row (the row is
    // implied by where it sits in ReconcileNamespaceRows' `spans`).
    struct RowSpanDeco {
        int col_start = 0;
        int col_end = 0;
        const std::string *hl_group = nullptr;
    };
    /**
     * @brief Makes namespace `ns` of the current buffer hold exactly the given highlight spans, touching only the
     * rows whose spans differ: one pass compares each row's decorations (in draw order) with the wanted ones, and
     * only mismatched rows are removed and re-added. Replaces "clear the namespace, add everything" for callers that
     * recompute a whole buffer's spans but usually change a few rows (plans/PERFORMANCE_PLAN.md 2.2).
     * @param ns The namespace; it must hold only spans written this way (plain row/column/hl_group decorations).
     * @param spans Every wanted span, row-major.
     * @param row_start row_start[r]..row_start[r+1] index row r's spans; its size is the buffer's row count + 1.
     * @return The number of rows rewritten.
     */
    int ReconcileNamespaceRows(int ns, const std::vector<RowSpanDeco> &spans, const std::vector<uint32_t> &row_start);
    /**
     * @brief Clears every decoration in a namespace within a specific buffer.
     * @param buffer_id The id of the buffer to clear decorations in.
     * @param ns The namespace id to clear.
     */
    void ClearNamespaceInBuffer(int buffer_id, int ns);
    /**
     * @brief Adds a decoration to a namespace within a specific buffer.
     * @param buffer_id The id of the buffer to add the decoration to.
     * @param ns The namespace id to add to.
     * @param deco The decoration to add.
     * @return The added decoration's id.
     */
    int AddDecorationToBuffer(int buffer_id, int ns, Decoration deco);

    // --- Folding (NVIM_PARITY_PLAN.md Part I Phase 5) ---
    // za-equivalent: toggles the innermost fold containing the cursor's
    // row, if any.
    /**
     * @brief Toggles the innermost fold containing the cursor's row, if any (za-equivalent).
     */
    void ToggleFoldAtCursor();
    // Toggles the innermost fold containing `row` directly, without moving
    // the cursor there first -- used by the gutter fold-marker click
    // dispatch (main.cpp's DrawPane), which knows the clicked buffer row
    // but shouldn't relocate the cursor just to toggle a fold near it.
    /**
     * @brief Toggles the innermost fold containing a row, without moving the cursor there first.
     * @param row The row to toggle the fold at.
     */
    void ToggleFoldAtRow(int row);
    /**
     * @brief Toggles the fold that starts exactly at a row (the widest, if several do).
     * @param row The fold's start row.
     *
     * A mepml card's minimize button, which names its fold by start row
     * rather than by a row somewhere inside it.
     */
    void ToggleFoldStartingAt(int row);
    /**
     * @brief Creates a new fold over a row range in the current buffer.
     * @param start_row The fold's start row.
     * @param end_row The fold's end row.
     * @param closed Whether the fold starts closed.
     * @param provider Tag identifying what created the fold, for later bulk-clearing via ClearFoldsFromProvider.
     */
    void CreateFold(int start_row, int end_row, bool closed, const std::string &provider = "manual");
    /**
     * @brief Restores the fold list to the invariants every fold consumer assumes.
     * @param buf The buffer whose fold list to repair.
     *
     * Three of them, and a fold set violating any one reads to the user
     * as "the fold broke and I can't open it":
     *
     * 1. Every range lies inside the file. A stale end_row past EOF makes
     *    DrawPane skip the whole rest of the buffer (it jumps the row
     *    cursor to end_row, which then fails the loop bound), so the text
     *    below the fold is simply gone with no summary row to click.
     * 2. No two folds share a range. `zf` over the same lines twice used
     *    to stack two identical folds, and since za/zo open exactly one
     *    level per press, the second one kept the rows hidden -- the fold
     *    looked like it refused to open.
     * 3. Folds nest, never cross. DrawPane only collapses a fold at its
     *    *start* row and then skips to its end, so given [10,50] and
     *    [20,60] it draws the first, jumps to 51, and never reaches row
     *    20 -- yet IsRowHiddenByFold still calls rows 51-60 hidden. The
     *    result is rows that render as ordinary text but refuse the
     *    cursor, belonging to a fold with no summary line anywhere to
     *    open it from. A crossing pair is merged by widening the earlier
     *    fold to cover the later one, which nests them without losing
     *    either range (clipping the inner one instead can erase a fold
     *    the user made by hand).
     */
    static void NormalizeFolds(Buffer &buf);
    /**
     * @brief Normalizes `buf`'s folds only if the line count changed since the last pass.
     * @param buf The buffer to check.
     *
     * The cheap per-frame guard over the mutation paths that don't call
     * ShiftFoldsForLineEdit -- see Buffer::folds_normalized_line_count.
     */
    static void NormalizeFoldsIfStale(Buffer &buf);
    // Removes every fold tagged with `provider` (a provider recomputing
    // its folds calls this before re-adding, mirroring the decoration
    // namespace clear-and-replace pattern).
    /**
     * @brief Removes every fold tagged with a given provider.
     * @param provider The provider tag to clear folds for.
     */
    void ClearFoldsFromProvider(const std::string &provider);
    // zo/zO and zc/zC: open or close the folds containing `row`. One level
    // per press when `recursive` is false -- the outermost *closed* fold
    // opens first, the innermost *open* one closes first, so repeated
    // presses walk in and out of a nest a level at a time -- or every fold
    // containing the row at once when it's true.
    /**
     * @brief Opens the folds containing a row: the outermost closed one (zo), or all of them (zO).
     * @param row The row to open folds at.
     * @param recursive Whether to open every containing fold rather than one level.
     */
    void OpenFoldsAtRow(int row, bool recursive);
    /**
     * @brief Closes the folds containing a row: the innermost open one (zc), or all of them (zC).
     * @param row The row to close folds at.
     * @param recursive Whether to close every containing fold rather than one level.
     */
    void CloseFoldsAtRow(int row, bool recursive);
    /**
     * @brief zA: opens every fold containing a row if any is closed, else closes them all.
     * @param row The row to toggle folds at.
     */
    void ToggleFoldsAtRowRecursive(int row);
    // zd/zD: remove the fold itself, not just its collapsed state. A fold
    // a provider owns (org headlines, `{{{` markers, ...) can be rebuilt
    // by that provider's next recompute -- the same caveat vim's own zd
    // carries outside foldmethod=manual.
    /**
     * @brief Deletes the innermost fold containing a row (zd), or every fold containing it (zD).
     * @param row The row to delete folds at.
     * @param recursive Whether to delete every containing fold rather than only the innermost.
     */
    void DeleteFoldAtRow(int row, bool recursive);
    /**
     * @brief zE: deletes every fold in the current buffer and suppresses the lazy provider rebuild until zx.
     */
    void DeleteAllFolds();
    /**
     * @brief zv: opens just enough folds that the cursor's row is no longer hidden inside a closed one.
     * @param row The row to reveal.
     */
    void OpenFoldsToRevealRow(int row);
    /**
     * @brief zj: the start row of the first fold starting below `row`.
     * @param row The row to search from.
     * @return That start row, or -1 when no fold starts below `row`.
     */
    int NextFoldStartRow(int row) const;
    /**
     * @brief zk: the end row of the last fold ending above `row`.
     * @param row The row to search from.
     * @return That end row, or -1 when no fold ends above `row`.
     */
    int PrevFoldEndRow(int row) const;
    /**
     * @brief zi/zn/zN: turns folding off (every fold forced open, collapsed rows remembered) or back on.
     * @param enabled Whether folding is enabled.
     */
    void SetFoldsEnabled(bool enabled);
    /**
     * @brief Whether folding is enabled for the current buffer ('foldenable').
     * @return True unless zi/zn turned it off.
     */
    bool FoldsEnabled() const { return Buf().fold_enabled; }
    // The lazy rebuild the z-commands run before touching folds: org,
    // mepml and marker folds have no watcher recomputing them on every
    // keystroke, so they are brought up to date at the moment one is
    // about to be used. A no-op while zE's suppression is in force, and
    // anything it rebuilds is forced open while folding is disabled, so a
    // recompute can't quietly re-collapse rows behind 'nofoldenable'.
    /**
     * @brief Rebuilds the lazily-computed fold providers (org, mepml, marker) for the current buffer.
     */
    void RecomputeLazyFoldProviders();
    /**
     * @brief zx: lifts zE's suppression, rebuilds the lazy fold providers and reveals the cursor's row.
     */
    void UpdateFolds();
    // After a command that closes folds, the cursor can be left on a row
    // that is now hidden -- which draws the caret on some unrelated
    // visible line further down. Vim parks it on the fold's own summary
    // line instead; so does this. Only the keyboard fold commands call
    // it: a gutter click deliberately leaves the cursor alone (see
    // ToggleFoldAtRow).
    /**
     * @brief Moves the cursor to the summary row of the closed fold hiding it, if one now does.
     */
    void SnapCursorOutOfClosedFold();
    // Resolves caret_delay_sec_/caret_rate_ (either an explicit :set
    // value or 0 for "inherit the OS") into the delay and interval
    // HandleNormalInput's motion timer actually runs on.
    /**
     * @brief Computes the motion-repeat delay and interval from the :set options and the OS's own rate.
     * @param delay_sec Out: seconds a motion key must be held before the caret starts repeating.
     * @param interval_sec Out: seconds between repeats once it has started.
     */
    void ResolveCaretRepeat(double *delay_sec, double *interval_sec) const;
    // Where an o/O-style line insertion should land when the cursor sits
    // on (or inside) a closed fold: after the whole fold rather than into
    // its hidden interior, and before it rather than into the middle of
    // it. Outermost closed fold wins, so a nest opens outside all of it,
    // as in vim. Plain `row` when no closed fold covers it.
    /**
     * @brief The row an opened line should follow or precede, skipping past a closed fold at the cursor.
     * @param row The cursor's row.
     * @param below True for o (after the fold), false for O (before it).
     * @return The fold's end row (below) or start row (above), or `row` when no closed fold covers it.
     */
    int FoldAwareOpenRow(int row, bool below) const;
    // The `z` prefix's pending state, for the fold hint panel to render
    // against (main.cpp's DrawFoldPrefixOverlay): whether a `z` is
    // waiting for its second key, and since when.
    /**
     * @brief Whether a `z` prefix is waiting for its second key.
     * @return True between the `z` keystroke and the command key that resolves it.
     */
    bool FoldPrefixPending() const { return pending_z_; }
    /**
     * @brief When the pending `z` prefix was typed, in gfx::GetTime() seconds.
     * @return The timestamp of the `z` keystroke.
     */
    double FoldPrefixPendingSince() const { return pending_z_since_; }
    // True (and *fold_start_row set) if `row` is hidden inside a closed
    // fold -- i.e. inside one but not that fold's own start row, which
    // stays visible as the fold's summary line.
    /**
     * @brief Reports whether a row is hidden inside a closed fold.
     * @param row The row to check.
     * @param fold_start_row Output parameter set to the containing fold's start row when hidden.
     * @return True if `row` is hidden inside a closed fold.
     */
    bool IsRowHiddenByFold(int row, int *fold_start_row) const;
    /**
     * @brief Moves every pane's cursor off a row hidden inside one of this buffer's closed folds.
     * @param buffer_id The buffer whose panes to fix up.
     *
     * ClampCursor does this for the focused pane after every motion, which
     * leaves two gaps: a pane in a background tab whose fold was closed
     * from somewhere else, and a session restore -- which puts each pane's
     * saved cursor back *before* it applies the file's folds, deliberately,
     * so that applying them cannot move the cursor. A cursor on a hidden
     * row is drawn on the next visible line instead of its own, so the
     * caret sits a line off its text until something moves it.
     */
    void SnapPaneCursorsOutOfClosedFolds(int buffer_id);
    /**
     * @brief Returns the current buffer's folds.
     * @return The current buffer's fold list.
     */
    const std::vector<Fold> &CurrentBufferFolds() const { return Buf().folds; }
    // j/k (ResolveMotion) step by *displayed* lines, not buffer rows: a
    // closed fold's hidden interior counts as a single line no matter how
    // many rows it spans. `dir` is +1 (down) or -1 (up).
    /**
     * @brief Steps a row by one displayed line, treating a closed fold's hidden interior as a single line.
     * @param row The starting row.
     * @param dir The step direction: +1 (down) or -1 (up).
     * @return The resulting row.
     */
    int StepVisibleRow(int row, int dir) const;

    // Org-mode headline folding (za/zm/zr/zR/zM): rebuilds the current
    // buffer's provider="org" folds from its `*`/`**`/... headline
    // structure. Cheap enough to call before every z-command rather than
    // hook every edit site -- see the .cpp definition for the exact
    // matching rule that preserves open/closed state across a recompute.
    /**
     * @brief Rebuilds the current buffer's provider="org" folds from its headline structure, preserving open/closed state across the recompute.
     */
    void RecomputeOrgFolds();
    /**
     * @brief Reports whether the current buffer is an org-mode buffer.
     * @return True if the current buffer is org-mode.
     */
    bool IsOrgBuffer() const;
    /**
     * @brief Reports whether the current buffer is a mepml document.
     * @return True if the current buffer's file ends in ".mepml".
     */
    bool IsMepmlBuffer() const;

    // --- mepml (src/mepml_doc.h; implementation in editor_mepml.cpp) ---
    //
    // Heading lookups shared by org and mepml, for the renderers that draw
    // a heading larger than body text (DrawPane's row loop, its cursor-Y
    // walk, its closed-fold summary, and UpdateScrollForPane through
    // PaneRowSlots). Org answers from the line itself (OrgHeadlineLevel);
    // mepml from the registry its scan keeps (Buffer::mepml_heading_rows),
    // re-checked against the line so a row edited since the last scan
    // never keeps a stale heading.
    /**
     * @brief Returns the heading depth of a buffer row for org or mepml buffers, or 0.
     * @param buf The buffer.
     * @param row 0-based row.
     * @return 1-based heading level, or 0 when the row is not a heading.
     */
    static int HeadingLevelForRow(const Buffer &buf, int row);
    /**
     * @brief Returns the extra display slots a heading of `level` claims (kOrgHeadingStyles).
     * @param level 1-based heading level (0 = not a heading).
     * @return Extra slots beyond the row's own one.
     */
    static int HeadingExtraSlotsForLevel(int level);
    /**
     * @brief The size and display slots of the heading on `row`: org's by its depth (kOrgHeadingStyles), mepml's as its style sheets say.
     * @return {1, 1} for a row that is not a heading.
     */
    static OrgHeadingStyle HeadingStyleForRow(const Buffer &buf, int row);
    /**
     * @brief The extra display slots the heading on `row` claims (HeadingStyleForRow's, less the row's own); 0 for any other row.
     */
    static int HeadingExtraSlotsForRow(const Buffer &buf, int row);
    /**
     * @brief Returns the bytes of heading markup the render hides at the start of a row (org stars / mepml `>`s plus the following space), or 0.
     * @param buf The buffer.
     * @param row 0-based row.
     * @return Prefix length to hide.
     */
    static int HeadingHideLenForRow(const Buffer &buf, int row);
    /**
     * @brief Returns the indent, in columns, drawn in place of a hidden heading prefix (level - 1), or 0.
     * @param buf The buffer.
     * @param row 0-based row.
     * @return Indent width in columns.
     */
    static int HeadingIndentColsForRow(const Buffer &buf, int row);
    /**
     * @brief Returns the empty slots drawn above a row whose text is taller than a line (mepml's scaled runs), so it can share a baseline with the rest of the row.
     * @param buf The buffer.
     * @param row 0-based row.
     * @param text_cols The pane's text width in columns (Pane::text_cols): a mepml tab strip too long for it wraps onto lines of headroom; 0 when unknown (never drawn).
     * @return Slots of headroom above the row's text; 0 for ordinary rows and closed-fold summaries. A row of mepml columns moves its rows by slots here too (Buffer::mepml_col_pad), which may be negative: back up to the row's top for the next column.
     */
    int RowTopPadSlots(const Buffer &buf, int row, int text_cols) const;
    // (The headroom alone, without a row of columns' moves: Buffer::mepml_col_pad.)
    int RowHeadroomSlots(const Buffer &buf, int row, int text_cols) const;
    /**
     * @brief Lays a mepml tab strip's chips (` title `, one column apart) out in lines no wider than `cols`, a chip starting a new line where it would not fit on the last.
     * @param row The strip (Buffer::mepml_tab_rows).
     * @param cols The width available, in columns; 0 or less keeps them all on one line.
     * @return The line (0 first) each title's chip is drawn on; the strip is back() + 1 lines tall.
     */
    static std::vector<int> MepmlTabStripLines(const Buffer::MepmlTabRow &row, int cols);
    /**
     * @brief The sets of tabs whose strip is pinned over the top of a view starting at `top_row`: the strip has scrolled off above it while the view is still inside the shown tab (DrawPane draws them there).
     * @param buf The buffer.
     * @param top_row The first row the view draws (Pane::scroll_row).
     * @return Each pinned set's strip row (Buffer::mepml_tab_rows) and the row of the rule under its shown tab, outer sets first.
     */
    static std::vector<std::pair<int, int>> MepmlTabPins(const Buffer &buf, int top_row);
    /**
     * @brief Lays out the buffer's rows of columns (mepml's \columns) for a pane: which are set side by side, where each of their rows is drawn and by how many slots (Buffer::mepml_col_place, mepml_col_pad).
     * @param pane The pane about to be measured or drawn.
     * @param buf The buffer it shows.
     * @param wrap_cols The pane's soft-wrap budget in characters; 0 without wrapping.
     */
    void MepmlColumnsPlace(const Pane &pane, const Buffer &buf, int wrap_cols) const;
    /**
     * @brief The text columns a row has: its column's when it is in one set side by side, else `cols`.
     * @param buf The buffer.
     * @param row 0-based row.
     * @param cols The pane's own width in columns.
     * @return The columns the row's text, picture or wrapping has.
     */
    int MepmlRowCols(const Buffer &buf, int row, int cols) const {
        if (buf.mepml_col_place.empty()) return cols;
        const auto it = buf.mepml_col_place.find(row);
        return it == buf.mepml_col_place.end() ? cols : std::min(cols, it->second.w_cols);
    }
    // How far a row's inline maths reaches past its line, in whole slots:
    // drawn 1:1 on the prose's baseline, a fraction or an \underbrace is
    // taller than a line, and the rows around it move apart to make room
    // rather than the formula being shrunk. `top` joins RowTopPadSlots;
    // `bottom` is room under the row (RowMathExtraSlots).
    struct InlineMathPad {
        int top = 0, bottom = 0;
    };
    /**
     * @brief The slots a row's inline maths overhangs its line by, above and below.
     * @param buf The buffer.
     * @param row 0-based row.
     * @return The overhang in whole slots; zero for a row with no inline maths or none taller than a line.
     */
    InlineMathPad InlineMathPadFor(const Buffer &buf, int row) const;
    /**
     * @brief The slots a text row adds for its inline maths besides its top padding: the room under it, and,
     * when it soft-wraps, the same room around every wrapped line (each is drawn RowLinePitchSlots apart).
     * @param buf The buffer.
     * @param row 0-based row.
     * @param sublines The visual lines the row wraps onto.
     * @param wrap_cols Columns per wrapped line (<=0: no soft-wrap).
     * @param cursor_row The pane's cursor row (its maths may show as source, Editor::OrgLatexInlineRevealed).
     * @return Extra slots to count for the row.
     */
    int RowMathExtraSlots(const Buffer &buf, int row, int sublines, int wrap_cols, int cursor_row) const;
    /**
     * @brief Slots from one wrapped line of a row to the next: 1, plus the row's inline-maths room above and below.
     * @param buf The buffer.
     * @param row 0-based row.
     * @return The pitch in slots.
     */
    int RowLinePitchSlots(const Buffer &buf, int row) const;
    /**
     * @brief Where an inline maths render's top edge is drawn, in pixels below its line's top (negative when it
     * rises above the line): its baseline on the prose's, or centred when its baseline is unknown.
     * @param span The span.
     * @return The offset in pixels.
     */
    float InlineMathTopOffset(const Buffer::OrgLatexInlineSpan &span) const;
    // Where one picture of a mepml table row is drawn, in pixels: `x` from
    // the text column's left edge, `y` from the top of the row's headroom.
    struct MepmlCellImageBox {
        const Buffer::MepmlTableImage *image = nullptr;
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    };
    /**
     * @brief Lays out the pictures in a mepml table row's cells (Buffer::mepml_table_images).
     * @param buf The buffer.
     * @param row 0-based row.
     * @param out Receives each picture's box when non-null.
     * @return The slots of headroom the pictures take above the row; 0 when the row has none
     * (or images/concealment are off, or the row changed since the scan).
     */
    int MepmlTableImageBoxes(const Buffer &buf, int row, std::vector<MepmlCellImageBox> *out) const;
    /**
     * @brief The generated content (\toc / \bibliography) a row draws as, or nullptr when it draws its own text (no such content, concealment off, or a closed fold on it).
     * @param buf The buffer.
     * @param row 0-based row.
     * @param cursor_row Unused: the block is drawn under the cursor too, like an image (kept so every walker passes the same arguments as for LaTeX rows).
     * @return The block, or nullptr.
     */
    const Buffer::MepmlVirtualBlock *MepmlVirtualBlockForRow(const Buffer &buf, int row, int cursor_row) const;
    /**
     * @brief Re-parses the current mepml buffer and emits its styling/concealment decorations into `ns`, refreshing its heading, image and link registries.
     * @param ns Decoration namespace (the caller clears it first).
     * @param own_diagnostics Draw the parser's own diagnostics; false while a language server (mep-mepml-lsp) publishes them, so they are not drawn twice.
     */
    void MepmlScan(int ns, bool own_diagnostics = true);
    // --- Terminals inside mepml results ----------------------------------
    // An `exec` code block (or a shell block with results=terminal) runs its
    // command in a pseudo-terminal whose screen is drawn inside the block's
    // results card while it runs; Enter or a click hands it the keyboard
    // (Ctrl-\ Ctrl-N gives it back), and when the program ends its final
    // screen is written into the results as text.
    /**
     * @brief Starts the code block whose ``` fence is on `fence_row` running in a terminal inside its results.
     * @param buffer_id The mepml buffer.
     * @param fence_row The block's opening fence row (0-based).
     * @param argv The program to run instead of the block's own command (results=exec: what babel prepared or compiled from the block), or null.
     * @param temp_files Files to delete once that program is done (its source, its binary), or when it cannot start.
     * @return The run's id, or -1 (with a status message) when it cannot start.
     */
    int MepmlTerminalStart(int buffer_id, int fence_row, const std::vector<std::string> *argv = nullptr,
                           const std::vector<std::string> &temp_files = {}, double started_at = 0.0);
    /**
     * @brief Stops a running block: SIGTERM to its process group, SIGKILL if already asked once.
     * @param run_id The run.
     * @return True when there was such a run.
     */
    bool MepmlTerminalStop(int run_id);
    /**
     * @brief The run whose block (fence to results end) covers `row` of the current buffer, or -1.
     */
    int MepmlTerminalRunAt(int row) const;
    /**
     * @brief Sends the keyboard to a run's terminal (Terminal mode, for that terminal) until Ctrl-\ Ctrl-N.
     * @return True when the run is live.
     */
    bool MepmlTerminalFocus(int run_id);
    /**
     * @brief The session of a run, for drawing; nullptr when there is no such run.
     */
    const TerminalSession *MepmlTerminalSession(int run_id) const;
    /**
     * @brief The run whose terminal has the keyboard, or -1.
     */
    int MepmlTerminalFocused() const { return mode_ == Mode::Terminal ? mepml_term_focus_ : -1; }
    /**
     * @brief Once per frame: writes each finished run's final screen into its block's results, and forgets it.
     */
    void MepmlTerminalsTick();
    // --- The presentation view of a mepml deck ------------------------------
    // One slide at a time, drawn by the ordinary mepml renderer from a
    // generated page (mepml::PresentationPages: export-like -- results, not
    // code, unless the document says otherwise; no options, comments or
    // markers) in a view buffer shown in the pane the deck was in. No cursor
    // is drawn and nothing under it is revealed until caret mode (c) is on.
    // Two modes: `fill` gives the pane the whole editor area (pane zoom),
    // `full` also takes the window full screen, hides every piece of chrome
    // and sets the text large enough to read across a room. Keys while
    // presenting: l/Right/Down/Space/PageDown/Enter next, h/Left/Up/
    // Backspace/PageUp previous, g/G first/last, f switches fill <-> full,
    // +/-/0 text size, c caret mode (Esc leaves it), r rebuilds from the
    // source, q/Esc stop, `:` a command line.
    /**
     * @brief Starts presenting the current mepml buffer's slides, from the slide the cursor is on.
     * @param fullscreen True for full-screen mode, false for fill mode.
     * @param error Set to why nothing was started (not a mepml buffer, no slides).
     * @return True when the presentation started (or switched mode, when one is running).
     */
    bool MepmlPresentStart(bool fullscreen, std::string *error);
    /**
     * @brief Ends the presentation: the pane shows the source again, at the slide last shown.
     */
    void MepmlPresentStop();
    bool MepmlPresentActive() const { return present_.active; }
    /**
     * @brief Full-screen mode is on (the window and chrome are the presentation's).
     */
    bool MepmlPresentFullscreen() const { return present_.active && present_.fullscreen; }
    /**
     * @brief Whether `pane_id` is the pane presenting, showing `buffer_id` (the view): DrawPane draws it as a slide.
     */
    bool IsMepmlPresentPane(int pane_id, int buffer_id) const {
        return present_.active && pane_id == present_.pane_id && buffer_id == present_.view_buffer;
    }
    bool MepmlPresentCaret() const { return present_.active && present_.caret; }
    /**
     * @brief Whether the presented slide may be drawn: false while its maths is still rendering (DrawPane blanks it rather than show TeX source).
     */
    bool MepmlPresentShowing() const { return !present_.active || present_.caret || present_.revealed; }
    /**
     * @brief Shows page `page` (0-based, clamped).
     */
    void MepmlPresentGoto(int page);
    int MepmlPresentPage() const { return present_.page; }
    int MepmlPresentPageCount() const { return static_cast<int>(present_.pages.size()); }
    /**
     * @brief Switches between fill and full-screen mode while presenting.
     */
    void MepmlPresentSetFullscreen(bool on);
    /**
     * @brief Turns caret mode on (a cursor, vim motions, yanking) or off.
     */
    void MepmlPresentSetCaret(bool on);
    /**
     * @brief Moves a presented slide's view by `slots` visual lines (negative = back up), for a
     * slide taller than the pane (text made larger with +); no further than its last line at the
     * bottom.
     * @return True when the view is the presentation's to scroll (no caret mode).
     */
    bool MepmlPresentScroll(int slots);
    /**
     * @brief How much of the presented slide the pane shows, in visual lines (as of the last frame).
     * @return True when the slide is taller than the pane.
     */
    bool MepmlPresentOverflow(int *top, int *visible, int *total) const {
        if (top) *top = present_.scroll_top;
        if (visible) *visible = present_.scroll_visible;
        if (total) *total = present_.scroll_total;
        return present_.active && !present_.caret && present_.scroll_total > present_.scroll_visible;
    }
    /**
     * @brief Re-reads the source buffer (and its imports) into pages, keeping the slide shown.
     */
    void MepmlPresentRebuild();
    /**
     * @brief The presentation's keys (HandleInput, ahead of Normal mode's own).
     * @return True when the keys this frame were the presentation's.
     */
    bool HandleMepmlPresentInput();
    /**
     * @brief Once per frame: follows edits to the source, undoes edits to the view, ends the presentation when its pane moved on.
     */
    void MepmlPresentTick();
    /**
     * @brief The maths of every page to render ahead of time, once per change (kBuiltinMepml's frame hook hands it to the LaTeX renderer).
     * @return {TeX body as the preview renders it, text size in px to render it for}, the slide shown first, then the ones after it; empty when nothing new is wanted.
     */
    std::vector<std::pair<std::string, float>> MepmlPresentTakeWarm();
    /**
     * @brief Runs code blocks the slide shows, in the document (C-c C-c while presenting): the one at `view_row` of the slide, or with -1 every one on it.
     * @return True when at least one run was started.
     */
    bool MepmlPresentRunBlocks(int view_row);
    /**
     * @brief The fence row its block has in its document now, for a running terminal or GUI run; -1 when it has none.
     */
    int MepmlPresentSourceFence(int run_id) const;
    /**
     * @brief The running terminal or GUI run of the source block whose fence is `fence`, or -1.
     */
    int MepmlPresentRunningAt(int fence) const;
    /**
     * @brief Starts the source blocks with these fences (the source current just while each starts).
     */
    void MepmlPresentStartFences(const std::vector<int> &fences);
    /**
     * @brief Starts the shown slide's live blocks (web pages, apps) that are not running yet.
     */
    void MepmlPresentAutoStart();
    // --- GUI programs inside mepml results ---------------------------------
    // An `exec-gui` block (or results=exec-gui) runs a program whose own
    // window is shown inside the block's results (gui_embed.h: an X11
    // window reparented into mep's). Its run shares the terminal runs' ids,
    // so the stop button, C-c C-k, Enter and a click treat both alike.
    /**
     * @brief Tells the editor which native window it lives in, so programs can be embedded into it (main(), once the window exists).
     * @param handle gfx::GetNativeWindowHandle()'s value.
     */
    void SetNativeWindowHandle(void *handle) { native_window_handle_ = handle; }
    /**
     * @brief Starts the code block whose fence is on `fence_row` as a program whose window is shown in its results.
     * @param buffer_id The mepml buffer.
     * @param fence_row The block's opening fence row (0-based).
     * @param argv The program (results=exec-gui: what babel prepared), or null to run the block's body as a command line.
     * @param temp_files Files to delete once the program is done.
     * @return The run's id, or -1 (with a status message) when it cannot start.
     */
    int MepmlGuiStart(int buffer_id, int fence_row, const std::vector<std::string> *argv = nullptr,
                      const std::vector<std::string> &temp_files = {}, double started_at = 0.0);
    /**
     * @brief Shows a results=web block's page in mep's own web view (the one :Browser uses), in its results.
     * @param buffer_id The mepml buffer.
     * @param fence_row The block's opening fence row (0-based).
     * @param url The page to load, or "" to load the first http(s) address `server_argv` prints.
     * @param server_argv The web app's command line (what babel prepared), empty for a plain page; it is stopped with the run.
     * @param temp_files Files to delete once the run is done.
     * @return The run's id, or -1 (with a status message) when it cannot start.
     */
    int MepmlWebStart(int buffer_id, int fence_row, const std::string &url, const std::vector<std::string> &server_argv,
                      const std::vector<std::string> &temp_files = {}, double started_at = 0.0);
    /**
     * @brief Whether `run_id` is a GUI run (not a terminal one).
     */
    bool MepmlIsGuiRun(int run_id) const { return mepml_guis_.count(run_id) != 0; }
    struct MepmlGuiView {
        std::string status;  // what to draw while there is no window ("starting xclock...")
        int cols = 0;        // its width in columns (cols=, else the text width)
        bool shown = false;  // its window is adopted (the draw leaves the area to it)
        bool focused = false;
    };
    /**
     * @brief What the draw needs to know about a GUI run; false when there is no such run.
     */
    bool MepmlGuiViewOf(int run_id, MepmlGuiView *out) const;
    /**
     * @brief Puts a GUI run's window where its results are drawn this frame (pixels in mep's window).
     * @param run_id The run.
     * @param full Its whole area.
     * @param clip The part of mep's window it may cover (the pane's text area).
     */
    void MepmlGuiPlace(int run_id, const mep::gui_embed::Rect &full, const mep::gui_embed::Rect &clip);
    /**
     * @brief After a frame is drawn: hides every GUI run nothing placed, and pushes the changes to the windowing system.
     */
    void MepmlGuisEndFrame();
    /**
     * @brief Once per frame (from MepmlTerminalsTick): finds windows, takes the keyboard back when asked, and writes each ended program's results.
     */
    void MepmlGuisTick();

    // --- :exec panes (editor_exec.cpp) ----------------------------------
    // `:exec firefox` runs a program and shows its window as a pane, the
    // way an exec-gui block shows one in a document (gui_embed.h does the
    // windowing). The command is run directly when it is a plain command
    // line, through /bin/sh when it uses the shell; a name that is not on
    // PATH may be an application (Backend::ResolveApplication: "firefox" on
    // macOS is Firefox.app). A program that hands its window to a copy of
    // itself already running (a browser usually does) gets that window.
    /**
     * @brief Runs a program and shows its window in the current pane.
     * @param args The command line as typed after :exec.
     */
    void OpenExecInPlace(const std::string &args);
    // :Browser -- a web page in the current pane, shown by the platform's
    // WebKit (gui_embed.h's WebView) as a view inside mep's window rather
    // than mep's own HTML renderer (:Browse) or a window of its own
    // (:BrowseExternal). It is an :exec pane whose "program" is that view:
    // placing it, the keyboard and :bd work the same.
    /**
     * @brief Opens a web view in the current pane.
     * @param target What to load (WebView::Load's terms); "" opens a blank page with the address bar ready for typing.
     * @param error Set to why, when false is returned (the status line says it too).
     * @return False where there is no WebKit view to open.
     */
    bool OpenBrowserInPlace(const std::string &target, std::string *error = nullptr);
    /**
     * @brief Acts on the current pane's web view: "back", "forward", "reload", "address" (edit the address), "go" with `arg`, or "theme" with `arg` "on", "off" or "" (toggle: the page in mep's colours or its own).
     * @return False when the current pane is not a :Browser pane.
     */
    bool BrowserAction(const std::string &action, const std::string &arg = "");
    /** @brief The current pane's web page URL, or false when it is not a :Browser pane. */
    bool BrowserUrl(std::string *url);
    /** @brief True if the buffer is an :exec pane. */
    bool IsExecAppBuffer(int buffer_id) const;
    struct ExecAppView {
        std::string status;  // what to draw while there is no window
        bool shown = false;  // its window is adopted (the draw leaves the area to it)
        bool focused = false;
    };
    /** @brief What DrawPane needs to know about an :exec pane; false when the buffer is not one. */
    bool ExecAppViewOf(int buffer_id, ExecAppView *out) const;
    /** @brief Where DrawPane shows the program's window this frame (see EmbeddedWindow::Place). */
    void ExecAppPlace(int buffer_id, const mep::gui_embed::Rect &full, const mep::gui_embed::Rect &clip);
    /** @brief Hands an :exec pane's program the keyboard (a click on it, Enter, i). */
    void ExecAppFocus(int buffer_id);
    /** @brief Starts an :exec pane's program again once it has ended (r). */
    void ExecAppRestart(int buffer_id);
    /** @brief Stops the program of an :exec pane whose buffer is being deleted (it finishes closing in the background). */
    void ExecAppClose(int buffer_id);
    /** @brief An :exec pane's program, null when the buffer has none (for drawing a window mep draws itself). */
    mep::gui_embed::EmbeddedApp *ExecAppOf(int buffer_id);
    /** @brief A GUI run's program, null when there is no such run (for drawing a window mep draws itself). */
    mep::gui_embed::EmbeddedApp *MepmlGuiAppOf(int run_id);
    // Where a window mep draws itself was on screen, and the pointer's
    // dealings with it (HandleEmbeddedPointer).
    struct EmbeddedPointerState {
        mep::gui_embed::Rect clip;  // the part of mep's window it may cover
        bool placed_now = false;    // placed during the frame being drawn
        bool visible = false;       // placed during the last frame drawn
        int x = -1, y = -1;         // the pointer, last passed on
        int held = 0;               // buttons pressed on it and not yet let go (bit per button)
        float wheel_x = 0.0f, wheel_y = 0.0f;  // wheel movement short of a whole notch
    };
    /**
     * @brief Passes the pointer to the programs whose windows mep draws itself (EmbeddedWindow::DrawnByMep).
     * @param wheel This frame's wheel movement.
     * @return True when the wheel went to a program (and must not scroll anything else).
     */
    bool HandleEmbeddedPointer(gfx::Vector2 wheel);
    /**
     * @brief Passes the keys to the program holding the keyboard, when mep draws its window itself -- after mep's own
     * chords (mod1, tabs) have had their turn. Ctrl-\ takes the keyboard back.
     * @return True when the keys were the program's.
     */
    bool HandleEmbeddedKeys();
    // Enter/i focus, r restart, ':' and the leader -- see Mode::ExecApp.
    void HandleExecAppInput();
    // Once per frame, from MepmlGuisTick (the same backend Pump) and
    // MepmlGuisEndFrame (before its Flush).
    void ExecAppsTick(bool allow_unowned);
    void ExecAppsEndFrame();
    // How many :exec programs are still waiting for their window (the
    // unowned-window rule in MepmlGuisTick counts these too).
    int ExecAppsWaiting() const;
    /**
     * @brief Rebuilds provider="mepml" folds (heading sections, code blocks, citations, comment runs), keeping each fold's open/closed state.
     */
    void RecomputeMepmlFolds();
    /**
     * @brief Rebuilds provider="mepml-tabs" folds: each \tabs set shows one tab (Buffer::mepml_tab_active), the others folded into its tab strip and the rule under it (Buffer::mepml_tab_rows).
     */
    void RecomputeMepmlTabFolds();
    /**
     * @brief Shows tab `tab` of the current mepml buffer's \tabs set number `set` (0 the first), folding the others away.
     * @param set The set's place among the document's sets.
     * @param tab The tab's place in its set; out of range wraps around.
     * @return Whether there is such a set.
     */
    bool MepmlSelectTab(int set, int tab);
    /**
     * @brief Shows the next (`delta` 1) or previous (-1) tab of the \tabs set the cursor is in, or the nearest one below it.
     * @param delta How many tabs to move by.
     * @return The title of the tab now shown, or "" when there is no set of tabs to switch.
     */
    std::string MepmlCycleTab(int delta);
    /**
     * @brief Parses the current buffer as mepml, resolving \import relative to its file -- cached per buffer
     * (mepml_parse_cache_), so every per-edit consumer shares one parse of the same text.
     * @param with_imports Expand \import directives (reads files).
     * @return The parsed document; valid until the next call for this buffer and flag sees different text.
     */
    const mepml::Document &MepmlParseCurrent(bool with_imports) const;
    /**
     * @brief A fresh parse of `buf` (not the cache), with its imports and its code blocks' included files read when it has any -- for a run's results, which must find the block by the code the run started from.
     * @param buf The buffer; its filename resolves the paths.
     * @return The document.
     */
    mepml::Document MepmlParseBuffer(const Buffer &buf) const;

    // --- Include blocks and their files (mepml::IncludeSyncEdits) ---
    //
    // In the editor, a block with `include=path` on its fence holds the
    // file's lines between its fences: they draw, run and edit like any
    // other code. MepmlFillIncludes puts them there as the document is
    // read; MepmlSyncIncludesOut writes a block's edited lines back to its
    // file as the document is saved, and MepmlLinesForDisk leaves them out
    // of what the document's own file gets, so on disk a document carries
    // only the option. Saving a file re-fills the open documents that
    // include it (MepmlResyncIncludersOf); a block edited since its file
    // changed keeps its lines, and the save says so.
    /**
     * @brief Fills (or refreshes) the include blocks of a mepml buffer being read from disk straight in its lines: no undo, not a modification.
     * @param buf The buffer, not necessarily installed yet; its include state is reset.
     * @param path The document's path, which its includes resolve against.
     * @return Whether any block's lines changed.
     */
    bool MepmlFillIncludes(Buffer &buf, const std::string &path);
    /**
     * @brief Brings a live mepml buffer's include blocks up to date with their files, through the undo stack, keeping the panes' cursors on their text and the buffer's modified flag as it was.
     * @param buffer_id The buffer.
     * @return Whether any block's lines changed.
     */
    bool MepmlSyncIncludesIn(int buffer_id);
    /**
     * @brief Writes a mepml buffer's edited include blocks to their files, the save's first step; a block whose file changed under its edits is left alone and noted.
     * @param buffer_id The buffer.
     * @param notes What the save should say: files written, blocks refreshed, conflicts.
     * @return Whether any file was written.
     */
    bool MepmlSyncIncludesOut(int buffer_id, std::vector<std::string> *notes);
    /**
     * @brief The lines the document's own file gets: `buf.lines` without the bodies of the include blocks that hold their file's lines (a block whose lines differ from its file's keeps them, so nothing is lost).
     * @param buf The buffer.
     * @return The lines to write.
     */
    std::vector<std::string> MepmlLinesForDisk(const Buffer &buf) const;
    /**
     * @brief After a file was written: brings every other open mepml document's include blocks up to date (MepmlSyncIncludesIn), so one that takes lines from it shows them.
     * @param saved_buffer_id The buffer just saved, left alone.
     */
    void MepmlResyncIncludersOf(int saved_buffer_id);
    /**
     * @brief ReplaceLinesAt for an include block's rows, with every pane's cursor in this buffer moved past the change so it stays on its text.
     * @param buffer_id The buffer.
     * @param row The first row replaced.
     * @param row_end One past the last row replaced.
     * @param lines The replacement.
     */
    void MepmlReplaceRows(int buffer_id, int row, int row_end, const std::vector<std::string> &lines);
    /**
     * @brief mepml::Highlight of MepmlParseCurrent(with_imports), cached with it.
     * @param with_imports Which cached parse to highlight.
     * @return The spans; valid as long as MepmlParseCurrent's result is.
     */
    const std::vector<mepml::Span> &MepmlSpansCurrent(bool with_imports) const;
    /**
     * @brief The computed style of every element of the current mepml buffer (see MepmlNodeStyles), cached with its spans.
     * @param with_imports As MepmlParseCurrent.
     * @return The styles, indexed by Span::path / Span::source_path.
     */
    const MepmlNodeStyles &MepmlStylesCurrent(bool with_imports) const;
    /**
     * @brief Each block's node in the element tree (parallel to MepmlParseCurrent(with_imports).blocks; -1 for an imported block).
     */
    const std::vector<int> &MepmlBlockNodesCurrent(bool with_imports) const;
    /**
     * @brief What the current buffer is a piece of, when it is the presentation view's page: its slide (and whether it is the title page).
     * @return False for any other buffer.
     */
    bool MepmlPresentContext(mepml::HighlightContext *out) const;
    /**
     * @brief Every non-ASCII character mepml style sheets' generated text (`content`) has used, for the renderer to have glyphs for.
     */
    const std::set<int> &MepmlGlyphs() const { return mepml_glyphs_; }
    /** @brief Changes whenever MepmlGlyphs() gains a character. */
    unsigned long MepmlGlyphGeneration() const { return mepml_glyph_generation_; }
    /**
     * @brief The computed style of `part` of the element at `node` of the current mepml buffer's tree (with its imports), as rendered.
     */
    const mepml::style::Computed &MepmlPartStyle(int node, const std::string &part) const;
    /**
     * @brief The computed style of the last of `chain`, each element a child of the one before it and the first a child of `node`.
     */
    const mepml::style::Computed &MepmlChainStyle(int node, const std::vector<mepml::Element> &chain) const;
    /**
     * @brief The computed style of the element at `node` itself while it is in `state` (":active": the cursor is in it).
     */
    mepml::style::Computed MepmlStateStyle(int node, const char *state) const;
    /**
     * @brief Gives generated lines (a caption, an alt text, a table of contents, a bibliography) the look the sheets compute for them.
     * @param lines The lines; each span's `hl` and bold/italic are set.
     * @param node The node of the block they belong to.
     * @param under The element the text is in when it is not the block itself (a `caption`, an `alt-text`); nullptr otherwise.
     * @param titled The first line is the block's `::title` ("Contents").
     */
    void MepmlStyleRendered(std::vector<mepml::RenderedLine> *lines, int node, const mepml::Element *under, bool titled) const;
    /**
     * @brief The style sheets that apply to the current mepml buffer, in cascade order.
     */
    std::vector<std::shared_ptr<const mepml::style::Sheet>> MepmlSheets(std::string *signature = nullptr) const;
    std::vector<std::shared_ptr<const mepml::style::Sheet>> MepmlSheetsCollect(std::string *signature) const;  // MepmlSheets without the scan memo
    /**
     * @brief Whether a style sheet of the current mepml buffer changed on disk since its last scan (checked a few times a second).
     */
    bool MepmlStylesStale();
    /**
     * @brief Whether the current mepml buffer's parse is ready without parsing on this thread: small buffers
     * always are (they parse in place when asked); a large one is once a background parse of its current
     * text has finished, and asking starts one. Edit hooks that read the parse ask first and retry on a
     * later frame, so typing in a large document never waits on its parse (plans/MEPML_PERFORMANCE_PLAN.md).
     * @return True if MepmlParseCurrent/MepmlSpansCurrent will answer from the cache (or cheaply).
     */
    bool MepmlParseReady();
    /**
     * @brief Parses the current buffer as an export sees it: imports expanded, user commands, \when and \raw resolved.
     * @param tags What the export is (mepml::ExportTags), e.g. {"pdf", "beamer", "tex", "latex", "slides"}.
     * @return The parsed, expanded document (mepml::ParseForExport).
     */
    mepml::Document MepmlParseForExport(const std::vector<std::string> &tags) const;
    /**
     * @brief The current buffer's file as an absolute path (empty for an unnamed buffer).
     * @return The path; relative image and \import paths resolve against its directory.
     */
    std::string MepmlCurrentFile() const;
    /**
     * @brief The summary a closed fold starting at `row` shows in place of its raw first line (a mepml document header).
     * @param buf The buffer being drawn.
     * @param row The fold's first row.
     * @param cursor_row The pane cursor's row (-1 for an inactive pane): that row is shown raw.
     * @return The summary, or nullptr to draw the row itself.
     */
    const Buffer::MepmlFoldSummary *MepmlFoldSummaryForRow(const Buffer &buf, int row, int cursor_row) const;
    /**
     * @brief Folds every document header (run of `//?` lines) in the current mepml buffer, or unfolds them all if they already are.
     * @return 1 when the headers are now folded, 0 when unfolded, -1 when the buffer has no foldable header.
     */
    int MepmlToggleHeaderFolds();
    /**
     * @brief Flips the current mepml buffer between rendered and raw (tree-sitter coloured text only, Buffer::mepml_raw).
     * @return The new state: true when the buffer now shows raw text.
     */
    bool MepmlToggleRaw();
    /**
     * @brief Whether a buffer shows its mepml as raw text (Buffer::mepml_raw); false for an unknown id.
     * @param buffer_id The buffer.
     * @return The flag.
     */
    bool MepmlRaw(int buffer_id) const;
    /**
     * @brief Flips the current mepml buffer's view mode (Buffer::mepml_view): rendered on every row, the cursor's included. Turning it on also turns raw text off.
     * @return The new state: true when the buffer is now in view mode.
     */
    bool MepmlToggleView();
    /**
     * @brief Whether a buffer is in mepml view mode (Buffer::mepml_view); false for an unknown id.
     * @param buffer_id The buffer.
     * @return The flag.
     */
    bool MepmlView(int buffer_id) const;
    /**
     * @brief The style the document sheets (mep's default, then the user's ~/.config/mep/mepml.mepss) compute for the last element of `chain`, each inside the one before, under media {"editor", "screen", `media`}. For an Org or Markdown buffer, whose constructs map onto mepml's element vocabulary (`bold`, `heading[level=2]`, `list-item::marker` ...) so one sheet defines every format's look. Cached per chain until a sheet changes.
     * @param chain The elements from the outermost down (the document root is implied).
     * @param media The buffer's own media tag ("org", "md"), "" for none.
     * @return The computed style.
     */
    const mepml::style::Computed &DocSheetStyle(const std::vector<mepml::Element> &chain, const std::string &media) const;
    // The pieces of an Org or Markdown document that are drawn from the
    // sheet the way mepml's are (editor.cpp, beside Editor::OrgHighlightEmphasis).
    struct DocListMarkerArgs {
        bool conceal = false;      // replace the marker by the sheet's `content` (else colour it)
        bool star_bullets = false; // `* ` at the margin is a bullet (Markdown), not a headline (Org)
        std::string media;         // "org" / "md"
    };
    /**
     * @brief Decorates the list marker of `line` (row `row`) as `list-item::marker` says: its content and colour, and a checked item's strike-through.
     */
    void DocListMarkerDecorations(int ns, int row, const std::string &line, const DocListMarkerArgs &a);
    /**
     * @brief Decorates a horizontal rule's markup at [col_start, col_end) as the sheet's `rule`: its content repeated across, in its colour.
     */
    void DocRuleDecorations(int ns, int row, int col_start, int col_end, bool conceal, const std::string &media);
    /**
     * @brief Records a heading's size and look from `heading[level=N]` (Buffer::mepml_heading_scale / mepml_heading_look) for the scaled row DrawPane draws.
     */
    void DocHeadingStyle(Buffer &buf, int row, int level, const std::string &media);
    /**
     * @brief A card's colours for a block of an Org or Markdown document, as the sheet gives `element` (`code[lang=python]`, `results`): its paper, outline, `:active` outline, `::header` band and `::label` chip -- what Editor::MepmlBuildCards computes for a mepml block.
     */
    OrgCardLook DocCardLook(const mepml::Element &element, const std::string &media) const;
    /**
     * @brief A table grid's colours for an Org or Markdown table, as the sheet gives `table` (its `background`, `border-color`, `:active` and `::rule`), written into `grid`.
     */
    void DocTableLook(OrgTableGrid *grid, const std::string &media) const;
    /**
     * @brief Rebuilds Buffer::mepml_row_conceal for the current Org or Markdown buffer from the overlays its scans emitted, so Editor::WrapLenForRow wraps a row at its drawn length.
     */
    void DocConcealRunsRebuild();
    // DocConcealRunsRebuild for some rows only (the others' runs stand).
    void DocConcealRunsRebuildRows(const std::vector<int> &rows);
    // The full Org scans' per-row state (OrgHighlightEmphasis/OrgLinkScan
    // `only_rows`): whether a row is literal block text (skipped), inside a
    // box, or prose -- valid for the text identified by `key`.
    struct OrgRowScanState {
        BufferContentKey key;
        int buffer_id = -1;
        std::vector<unsigned char> emphasis;  // 0 prose, 1 skipped, 2 inside a box
        std::vector<unsigned char> links;     // 0 scanned, 1 skipped
        bool emphasis_valid = false;
        bool links_valid = false;
    };
    OrgRowScanState org_row_scan_;
    /**
     * @brief Flips the current .html/.htm buffer between its rendered browser view and its source text (Editor::ConvertHtmlBufferToText / ConvertTextBufferToHtml), keeping the buffer id -- :HtmlViewToggle, <leader>bv.
     * @return 1 now rendered, 0 now source text, -1 when the current buffer is not an HTML file.
     */
    int HtmlToggleView();
    /**
     * @brief Whether a buffer's mepml document is a presentation (Buffer::mepml_presentation); false for an unknown id.
     * @param buffer_id The buffer.
     * @return The flag.
     */
    bool MepmlIsPresentation(int buffer_id) const;
    /**
     * @brief Replaces (or inserts) the results region of the code block whose opening fence is on `fence_row`, in any buffer.
     * @param buffer_id Target buffer.
     * @param fence_row 0-based row of the block's ``` line.
     * @param code The block body the output came from; the splice is refused if the block has changed since.
     * @param output Program output ('\n'-separated).
     * @param run_key Optional execution snapshot; also checks the execution options and composed source.
     * @return True if the results were written.
     */
    bool MepmlSpliceResults(int buffer_id, int fence_row, const std::string &code, const std::string &output,
                            const std::string &run_key = {});
    /**
     * @brief The current mepml buffer's math, as fragments for the LaTeX preview (OrgLatexScanFragments dispatches here for .mepml).
     * @return Display-math blocks and inline fragments, rows/cols 1-based.
     */
    OrgLatexFragments MepmlLatexFragments() const;
    /**
     * @brief The current mepml buffer's literal (non-prose) spans -- code, results, verbatim, maths, metadata, directives, link targets and markup -- for the spell checker to skip.
     * @return Spans with 1-based rows and 1-based half-open columns, like OrgLiteralSpans.
     */
    std::vector<OrgLiteralSpan> MepmlLiteralSpans() const;
    /**
     * @brief Rebuilds the current buffer's mepml block cards (code blocks and their results regions) for DrawPane's card pass.
     * @param doc The parsed buffer.
     */
    void MepmlBuildCards(const mepml::Document &doc);
    /**
     * @brief Widens the current buffer's mepml result cards to what they draw (laid-out tables included), then gives each code card and its results card the wider of the two widths.
     *
     * Runs after MepmlTableLayout, whose grids it measures.
     */
    void MepmlFitCards();
    /**
     * @brief Draws mepml tables as aligned grids without touching the text: every pipe becomes a `│` overlay carrying its cell's padding (computed from the cells' concealed widths), and a GFM row's missing outer pipes are drawn on its edge characters, source whitespace around cells is hidden, and the |---| row becomes a ├─┼─┤ rule.
     * @param doc The parsed buffer.
     * @param spans mepml::Highlight(doc), already computed by the caller.
     * @param rows The table rows to lay out (every row but the cursor's, while concealing).
     * @param edge_markup Concealed markup, as (row, column), at the open edge of a GFM row (one without that outer pipe): the missing pipe is drawn in its place, and the caller has not drawn it.
     * @param ns Decoration namespace.
     * @param only_tables When given, lay out only the tables starting at these rows (MepmlScan's patch).
     */
    void MepmlTableLayout(const mepml::Document &doc, const std::vector<mepml::Span> &spans,
                          const std::unordered_set<int> &rows, const std::set<std::pair<int, int>> &edge_markup,
                          int ns, const std::unordered_set<int> *only_tables = nullptr);
    // Marker folding (za/zm/zr/zR/zM), enabled by default for every
    // filetype: rebuilds provider="marker" folds from literal `{{{`/`}}}`
    // text markers (vim's classic foldmethod=marker), same lazy
    // recompute-before-every-z-command pattern as RecomputeOrgFolds above
    // -- see the .cpp definition for the nesting/matching rule.
    /**
     * @brief Rebuilds the current buffer's provider="marker" folds from literal `{{{`/`}}}` text markers.
     */
    void RecomputeMarkerFolds();
    // zM/zR: force every fold in the current buffer open or closed, and
    // snap fold_level to the corresponding extreme (0 or the deepest
    // nesting present).
    /**
     * @brief Forces every fold in the current buffer open or closed, snapping fold_level to the corresponding extreme.
     * @param closed Whether to close (true) or open (false) every fold.
     */
    void SetAllFoldsClosed(bool closed);
    // zm/zr: vim's "one level more/less" fold stepping. `delta` is +1
    // (zr, open a level) or -1 (zm, close a level); see Buffer::fold_level
    // for what the stored level means between calls.
    /**
     * @brief Steps the current buffer's fold level by one level more/less open.
     * @param delta +1 to open a level (zr) or -1 to close a level (zm).
     */
    void AdjustFoldLevel(int delta);

    // --- Org inline images (<leader>oti / mep.org_images_toggle) ---
    // Registers/replaces the resolved image path for `row` in the current
    // buffer's org_image_rows -- called once per match by OrgImageScan
    // (and by Lua's mep.buf_set_image_row), mirroring CreateFold's "one
    // call per range" shape rather than taking a whole replacement map
    // at once. The file's native pixel size comes along for the ride,
    // sniffed from its header here (mtime-cached in editor.cpp, so a
    // rescan of an unchanged file costs a stat) because every slot-
    // counting site downstream needs it -- see Buffer::OrgImageRender.
    /**
     * @brief Registers or replaces the resolved image path for a row in the current buffer's org_image_rows.
     * @param row The row the image reference is on.
     * @param path The resolved image file path.
     */
    void SetOrgImageRow(int row, const std::string &path);
    // The same for a mepml \video(path) (or a code block's video result):
    // the row draws the clip (InlineVideo) with a transport bar under it,
    // sized from the clip's own dimensions once the file is opened.
    void SetOrgVideoRow(int row, const std::string &path, int reveal_first = -1, int reveal_last = -1);
    // Corrects a registered row's recorded pixel size in `buffer_id`
    // without re-resolving its path -- DrawPane's own escape hatch for
    // the one case the scan can't see: an image file regenerated in
    // place (a re-run org-babel `:file` block) at a different size, with
    // no buffer edit of its own to trigger a rescan. The renderer
    // notices when the texture it just loaded disagrees with the
    // registry and files the correction here; the next frame lays the
    // row out at the new size.
    /**
     * @brief Updates the recorded native pixel size of an already-registered org image row.
     * @param buffer_id The buffer holding the row.
     * @param row The row to correct.
     * @param px_w The image's true pixel width.
     * @param px_h The image's true pixel height.
     */
    void SetOrgImageRowSize(int buffer_id, int row, int px_w, int px_h);
    /**
     * @brief Lays out one registered org image row: its drawn size, centering offset and
     * reserved line-heights, using the renderer's last-reported font metrics.
     * @param img The row's registry entry.
     * @param avail_cols The pane's text width in columns (Pane::text_cols).
     * @return The layout every slot-counting site must agree on.
     */
    OrgImageLayout OrgImageLayoutForRow(const Buffer::OrgImageRender &img, int avail_cols) const {
        OrgImageLayout lay = ::OrgImageLayoutFor(img.width, img.height, static_cast<float>(render_char_width_),
                                                 static_cast<float>(render_line_height_), avail_cols, text_width_);
        // A video's transport bar takes the row under its picture (the
        // picture itself keeps `height`; the bar is one line tall).
        if (img.video) lay.slots += 1;
        return lay;
    }
    // Clears every entry -- called by mep.org_image_scan() before
    // rescanning, mirroring ClearFoldsFromProvider's clear-and-replace
    // pattern (there's only ever one "provider" of these, so no provider
    // tag is needed the way folds have one).
    /**
     * @brief Clears every registered org inline-image row entry in the current buffer.
     */
    void ClearOrgImageRows();
    // <leader>oti: flips org_images_visible_ and returns the new state (so
    // the Lua-side wrapper can notify the user and, if newly visible,
    // trigger an immediate mep.org_image_scan() rather than waiting for
    // the next debounced buffer-changed tick).
    /**
     * @brief Toggles org inline-image rendering visibility.
     * @return The new visibility state.
     */
    bool ToggleOrgImages();

    // --- Org block cards (<leader>otb / mep.org_block_cards_toggle) ---
    // Every `#+begin_X ... #+end_X` block in `buffer_id`, parsed for the
    // title bar DrawPane (main.cpp) draws in place of its concealed
    // header. Rescanned on each call (a cheap `#+` line-prefix walk, the
    // same per-frame shape NotebookRefresh and FindScopeGuides already
    // use) and returned by reference out of a scratch vector owned here,
    // so the renderer never has to own the parse.
    /**
     * @brief Scans a buffer for org `#+begin_.../#+end_...` blocks and their parsed header pieces.
     * @param buffer_id The buffer to scan.
     * @return The blocks found, in buffer order (empty for a non-existent buffer).
     */
    const std::vector<OrgBlockCard> &OrgBlockCards(int buffer_id);
    // OrgBlockCards' scan itself, into org_block_cards_ (OrgBlockCards
    // caches its result per buffer and calls this only when stale).
    const std::vector<OrgBlockCard> &ScanOrgBlockCards(int buffer_id);
    // <leader>otb: flips org_block_cards_visible_ and returns the new
    // state, same shape as ToggleOrgImages above.
    /**
     * @brief Toggles org block-card rendering.
     * @return The new visibility state.
     */
    bool ToggleOrgBlockCards();

    // --- Org block settings popup (a card's gear button, <leader>os) ---
    // The block's header arguments, opened as a modal list of typed
    // rows (Mode::OrgBlockSettings). Every committed edit is written
    // into the buffer immediately -- one undo entry per option changed
    // -- so the popup and the text never disagree about what the block
    // says, and closing it is just closing it.
    /**
     * @brief Opens the settings popup for the block starting at `begin_row` of the active buffer.
     * @param begin_row The block's `#+begin_` row (an OrgBlockCard::begin_row).
     */
    void BeginOrgBlockSettings(int begin_row);
    /** @brief Opens the SAME popup on mep's own preferences instead of an org block's header args.
     *
     * Identical widget, keys and renderer as BeginOrgBlockSettings -- the only difference is where a
     * committed value goes: a Lua callback rather than the buffer. Backs mep.settings_open().
     *  @param rows The rows to show, each already carrying its option's current value. Opening with no
     *         rows is a no-op: the popup would have nothing to edit.
     *  @param title The popup's title line.
     *  @param on_change_ref Lua registry ref of an on_change(key, value) function, or 0 for none. Takes
     *         ownership of the ref: it is released when the popup closes.
     */
    void BeginSettingsPanel(std::vector<SettingRow> rows, const std::string &title, int on_change_ref);
    /** @brief Whether the shared settings popup is currently editing mep's preferences rather than an org block.
     *  @return True only while a Settings session is open (see SettingsPanelSource). */
    bool InSettingsPanel() const { return settings_source_ == SettingsPanelSource::MepSettings; }
    // Ends a Settings session: releases the on_change ref and puts the
    // shared popup back on its org-block default. Called from EVERY path
    // that leaves the popup -- there are four, three of which call
    // RestoreFromOverlay directly rather than going through
    // CloseOrgBlockSettings, which is how the first version of this leaked
    // the source: after a Settings popup, the next org block's committed
    // value was still being routed to the Settings callback instead of
    // into the buffer. Also called when an org popup OPENS, so an entry
    // point fully establishes its own state rather than trusting the last
    // close to have tidied up. Idempotent.
    void EndSettingsPanelSession();
    /**
     * @brief Opens the settings popup for the block the cursor is in (`:MepOrgBlockSettings`, <leader>os).
     * @return True when a block was found and the popup opened; false (with a toast) otherwise.
     */
    bool OpenOrgBlockSettingsAtCursor();
    /**
     * @brief The settings popup's rows, in display order.
     * @return The rows (empty when the popup isn't open).
     */
    const std::vector<OrgBlockSettingRow> &OrgSettingsRows() const { return org_settings_rows_; }
    /**
     * @brief The settings popup's title line ("python block settings").
     * @return The title.
     */
    const std::string &OrgSettingsTitle() const { return org_settings_title_; }
    /**
     * @brief Which row the popup's cursor is on.
     * @return The focused row index.
     */
    int OrgSettingsIndex() const { return org_settings_index_; }
    /**
     * @brief Whether the focused row's value is being edited rather than merely focused.
     * @return True while editing.
     */
    bool OrgSettingsEditing() const { return org_settings_editing_; }
    /**
     * @brief The staged value of the row being edited (what the popup draws in its field).
     * @return The in-progress value; "" when nothing is being edited.
     */
    const std::string &OrgSettingsPending() const { return org_settings_pending_; }
    /**
     * @brief The caret's byte offset within the staged value of a text row being edited.
     * @return The offset; always within OrgSettingsPending()'s bounds.
     */
    size_t OrgSettingsPendingCursor() const { return org_settings_pending_cursor_; }
    /**
     * @brief Records how the wide text field being edited is wrapped, as the panel just drew it.
     * @param lines (start, length) byte ranges of OrgSettingsPending(), one per drawn line.
     *
     * Up/Down in that field move the caret between these lines; only the renderer knows the
     * box's width, so it hands its wrap back each frame.
     */
    void SetOrgSettingsWideLines(std::vector<std::pair<size_t, size_t>> lines) {
        org_settings_wide_lines_ = std::move(lines);
    }
    /**
     * @brief Which choice the open drop-down's highlight is on.
     * @return The index into the focused row's `choices`; -1 when no list is open, and also
     *         when one is open but its filter matches nothing.
     */
    int OrgSettingsListIndex() const { return org_settings_list_index_; }
    /**
     * @brief The text narrowing the open drop-down's list.
     * @return The filter; "" when nothing has been typed (or no list is open).
     */
    const std::string &OrgSettingsListFilter() const { return org_settings_list_filter_; }
    /**
     * @brief Whether a drop-down list is open over the panel.
     * @return True while one is open, which is the state the renderer draws a second float for.
     */
    bool OrgSettingsListOpen() const { return org_settings_list_open_; }
    /**
     * @brief Moves the popup's cursor to a row (the mouse path; the keyboard goes through j/k).
     * @param index The row to focus; out-of-range values are ignored.
     * @param begin_edit True to start editing that row as well, as a click on its value does.
     */
    void OrgSettingsSelect(int index, bool begin_edit);
    /**
     * @brief Commits one choice of the open drop-down and closes it (the mouse path for a list entry).
     * @param choice_index The index into the focused row's `choices` to commit; out-of-range closes
     *        the list unchanged, restoring a previewed value.
     */
    void OrgSettingsListChoose(int choice_index);
    /**
     * @brief Closes the settings popup, committing whatever value was being edited.
     */
    void CloseOrgBlockSettings();
    // Clicking a card's play button (DrawPane, main.cpp): runs the src
    // block that starts on `begin_row` (0-based, an OrgBlockCard::
    // begin_row) in the *active* pane's buffer -- the caller focuses the
    // clicked pane first, exactly as an org link click does.
    //
    // Both halves matter. The cursor moves into the block because every
    // piece of the babel path downstream of here is "at the cursor"
    // (mep_org_src_block_at, and the #+RESULTS: insertion that follows
    // it), and it lands on the block's *first body row* rather than on
    // `#+begin_src` itself so the card keeps its header concealed -- the
    // button the user just clicked stays under their pointer instead of
    // vanishing behind the revealed raw line.
    /**
     * @brief Runs the org-babel src block beginning at a row, moving the cursor into it first.
     * @param begin_row The block's `#+begin_src` row (0-based) in the active pane's buffer.
     */
    void RunOrgBabelBlockAt(int begin_row);

    // --- Org src-block LSP status (<leader>ots / mep.org_lsp_status_toggle) ---
    // Registers/replaces one `#+begin_src` block's language-server status
    // in the current buffer's org_lsp_status_rows, keyed by the block's
    // own `#+begin_src` row -- called once per block by Lua's
    // mep.org_lsp_status_scan (kBuiltinOrgPolyglot, main.cpp), the same
    // "one call per match" shape SetOrgImageRow and SetOrgLatexRow use.
    /**
     * @brief Registers or replaces one org src block's language-server status.
     * @param row The block's `#+begin_src` row (0-based).
     * @param status What that block's server is doing, and what it has reported.
     */
    void SetOrgLspStatusRow(int row, const OrgLspStatus &status);
    // Drops every registered status in the current buffer -- the scan
    // calls this before refilling (and instead of refilling, when the
    // toggle is off), so a block that stopped existing, or a whole
    // registry the toggle just turned off, leaves nothing stale behind.
    /**
     * @brief Clears the current buffer's whole org src-block LSP status registry.
     */
    void ClearOrgLspStatusRows();
    // The status DrawPane (main.cpp) should draw along a block card's
    // bottom edge, or nullptr for a block with none registered (a
    // non-src block, one the scan hasn't reached yet, or the toggle
    // being off).
    /**
     * @brief Looks up the registered language-server status for a src block's `#+begin_src` row.
     * @param buf The buffer the block lives in.
     * @param row The block's `#+begin_src` row (0-based).
     * @return The status, or nullptr when the row has none.
     */
    const OrgLspStatus *OrgLspStatusForRow(const Buffer &buf, int row) const;
    // <leader>ots: flips org_lsp_status_visible_ and returns the new
    // state, same shape as ToggleOrgBlockCards above.
    /**
     * @brief Toggles org src-block LSP status rendering.
     * @return The new visibility state.
     */
    bool ToggleOrgLspStatus();

    // --- Org LaTeX/math-mode rendering (<leader>otl / mep.org_latex_toggle) ---
    // Registers/replaces the rendered-PNG path, slot count, and last raw
    // source row (see Buffer::OrgLatexRender) for `row` -- called once per
    // fragment by Lua's mep.org_latex_scan() (kBuiltinOrgLatex, main.cpp),
    // mirroring SetOrgImageRow's "one call per match" shape. `end_row ==
    // row` for a single-line fragment.
    /**
     * @brief Registers or replaces the rendered LaTeX PNG for a source row range in the current buffer.
     * @param row The fragment's start row.
     * @param path The rendered PNG file path.
     * @param slots The rendered image's slot count (Buffer::OrgLatexRender).
     * @param end_row The fragment's end row (equal to `row` for a single-line fragment).
     */
    void SetOrgLatexRow(int row, const std::string &path, int slots, int end_row);
    // The whole-row LaTeX preview that should actually be *drawn* for
    // `row` -- the single answer all four slot walkers (DrawPane's draw
    // loop, its cursor-Y lookup and its org-card walk, all main.cpp, plus
    // UpdateScrollForPane below) ask, so they cannot disagree about how
    // many slots a row claims.
    //
    // nullptr when the toggle is off, when nothing is registered at `row`,
    // or when `cursor_row` lands anywhere in [row, end_row] -- the
    // fragment's own raw source rows. That last case is the reveal rule:
    // the fragment you are editing shows its LaTeX source, the same
    // "never hide what is under the caret" bargain OrgConcealVisible()'s
    // cursor-row exemption and OrgPlainCursorLineVisible() already make,
    // and without which a multi-line `\[..\]` block was not merely
    // un-editable but actively wrong: the interior rows are skipped by
    // every walker, so a cursor stepped onto one was *drawn* on the row
    // below the image while the status line said it was inside the block.
    // `cursor_row` is the rendering pane's own cursor row -- the pane's,
    // not the *focused* pane's, since UpdateScrollForPane knows only the
    // pane it was handed and all four walkers have to answer alike. A
    // negative value disables the reveal outright.
    /**
     * @brief Returns the whole-row LaTeX render to draw for `row`, or nullptr when there is none or the cursor is inside the fragment's own source rows.
     * @param buf The buffer to look `row` up in.
     * @param row The buffer row to look up.
     * @param cursor_row The rendering pane's cursor row, or a negative value to disable the reveal.
     * @param pane_plain The pane's plain-text state (Editor::PaneOrgPlain): true renders nothing at all.
     * @return The registered render, or nullptr.
     */
    const Buffer::OrgLatexRender *OrgLatexRenderForRow(const Buffer &buf, int row, int cursor_row,
                                                      bool pane_plain) const;
    /**
     * @brief The drawn render (an org LaTeX fragment or a mepml html result) whose skipped source rows include `row` -- a row DrawPane never draws on its own.
     * @param pane The pane (its cursor decides whether a render is revealed).
     * @param buf The pane's buffer.
     * @param row A row strictly after a render's first row and up to its end_row.
     * @param start Set to the render's own first row when one is found.
     * @return The render, or nullptr when `row` is an ordinary row.
     */
    const Buffer::OrgLatexRender *RenderContaining(const Pane &pane, const Buffer &buf, int row, int *start) const;
    /**
     * @brief Installs the measure a mepml html result is laid out with (main.cpp: mep's HTML engine and fonts).
     * @param fn fn(html, base_dir, width_cols) -> the rows the rendered markup is tall.
     */
    void SetHtmlMeasureHook(std::function<int(const std::string &, const std::string &, int)> fn) { html_measure_ = std::move(fn); }
    // Clears every entry -- called by mep.org_latex_scan() before
    // rescanning (and when the toggle turns off), mirroring
    // ClearOrgImageRows.
    /**
     * @brief Clears every registered org LaTeX render entry in the current buffer.
     */
    void ClearOrgLatexRows();
    // <leader>otl: flips org_latex_visible_ and returns the new state, same
    // shape as ToggleOrgImages.
    /**
     * @brief Toggles org LaTeX/math-mode rendering visibility.
     * @return The new visibility state.
     */
    bool ToggleOrgLatex();
    // <leader>otm: flips org_conceal_visible_ and returns the new state,
    // same shape as ToggleOrgImages.
    /**
     * @brief Toggles org markup concealment.
     * @return The new state.
     */
    bool ToggleOrgConceal();
    // <leader>oth: flips org_heading_scale_visible_ and returns the new
    // state, same shape as ToggleOrgImages.
    /**
     * @brief Toggles depth-scaled org headline text.
     * @return The new state.
     */
    bool ToggleOrgHeadingScale();
    // <leader>otr: flips the *active pane's* Pane::org_plain and returns
    // the new state (true = plain text). Unlike every toggle around it
    // this is per pane, not per editor -- see Pane::org_plain.
    /**
     * @brief Toggles plain-text (unrendered) display of org buffers in the active pane.
     * @return The new state; true means the pane now shows raw org text.
     */
    bool ToggleOrgPlainPane();
    /**
     * @brief Returns whether the active pane shows org buffers as plain text.
     * @return True if the active pane is in plain-text mode.
     */
    bool OrgPlainActivePane() const;
    // The one question every org render gate asks: does `pane` draw its
    // buffer as plain text? False for a buffer that isn't org, so a pane
    // left in plain mode and then pointed at a .cpp file renders it
    // exactly as it always did. Cheap enough to ask per row (a filetype
    // sniff), which is what the slot walkers do.
    /**
     * @brief Returns whether `pane` renders its (org) buffer as plain text.
     * @param pane The pane to ask about.
     * @return True if the pane is in plain-text mode and its buffer is an org buffer.
     */
    bool PaneOrgPlain(const Pane &pane) const;
    // <leader>otc: flips org_plain_cursor_line_ and returns the new
    // state, same shape as ToggleOrgImages.
    /**
     * @brief Toggles the plain (undecorated) rendering of the cursor's own row in org buffers.
     * @return The new state.
     */
    bool ToggleOrgPlainCursorLine();
    // <leader>otw: flips org_table_wrap_visible_ and returns the new
    // state, same shape as ToggleOrgImages.
    /**
     * @brief Toggles wrapped rendering of over-wide org tables.
     * @return The new state.
     */
    bool ToggleOrgTableWrap();
    // Rebuilds Buffer::org_table_wrap_rows for the current buffer: every
    // org table whose aligned width would run past `:set textwidth` gets
    // the re-budgeted, cell-wrapped layout PlanOrgTableWrap works out
    // (org_doc.h), stored as the lines the renderer draws in place of
    // that row's own text. Tables that already fit register nothing, so
    // a narrow table renders exactly as it always did.
    //
    // Called from the same per-frame org hook as OrgTableAutoAlign
    // (kBuiltinOrgLinks, main.cpp) plus on_buffer_changed, because it is
    // cursor-driven as well as edit-driven: the table the cursor is
    // inside is deliberately left unwrapped so it can be edited against
    // its own real columns, so entering or leaving a table has to
    // rescan. Cheap enough for that -- one line walk plus a wrap of the
    // tables that are actually too wide.
    /**
     * @brief Rescans the current buffer's org tables and rebuilds the wrapped display layout for the over-wide ones.
     * @param force Re-plan even when nothing the layout depends on appears to have changed (pass true after an edit).
     */
    void OrgTableWrapScan(bool force = false);
    // A table's layout plans each formula at its render's width, and
    // renders land a frame or more after the scan that wanted them (or
    // are cleared and re-registered by mep.org_latex_scan): set when one
    // does on a table row, so the next frame plans that table again.
    /**
     * @brief Returns whether an inline maths render landed on a table row since the current buffer's layout was planned.
     * @return True if OrgTableWrapScan should run again.
     */
    bool OrgTableWrapStale();
    /**
     * @brief A fingerprint of the inline maths on the rows of the tables the last OrgTableWrapScan planned.
     * @return Equal to the last plan's own while nothing it was laid out around has changed.
     */
    size_t OrgTableMathSignature() const;
    // Appends one inline-math span (see Buffer::OrgLatexInlineSpan) for
    // `row` -- called once per match by mep_org_latex_register_inline
    // (kBuiltinOrgLatex). Appends rather than replaces (unlike
    // SetOrgLatexRow) since a single row can carry more than one inline
    // fragment ("$x$ and $y$ are related").
    /**
     * @brief Appends one inline-math LaTeX span for a row in the current buffer (a row may carry more than one).
     * @param row The row the inline fragment is on.
     * @param col_start The fragment's start column.
     * @param col_end The fragment's end column.
     * @param path The rendered PNG file path.
     * @param first_row The fragment's first source row (-1: just `row`).
     * @param last_row The fragment's last source row (-1: just `row`).
     */
    // Columns an inline maths render at `path` takes on the drawn grid
    // (DrawPane's OrgLatexInlineCols, from the image's size); -1 when the
    // image cannot be read.
    int LatexInlineDrawCols(const std::string &path) const;
    // The length soft-wrap measures a row by: a laid-out mepml table row's
    // drawn width; any other row's length as DrawPane draws it, with its
    // inline maths at their renders' widths and (mepml) its concealed
    // markup collapsed -- its raw length when it is the cursor's, which
    // shows its source. Every walker that counts a row's slots
    // (UpdateScrollForPane, DrawPane's draw loop, RowSlot, PaneRowSlots,
    // the notebook prefix) goes through this, so they agree.
    /**
     * @brief The length soft-wrap measures a row by.
     * @param buf The buffer.
     * @param row 0-based row.
     * @param cursor_row The pane's cursor row (shown as source), -1 for none.
     * @return The row's length in columns.
     */
    int WrapLenForRow(const Buffer &buf, int row, int cursor_row) const;
    // Whether a mepml table's inline maths rendered at another width than
    // the table was laid out for: mepml_render must run again.
    bool MepmlTablesStale();
    void AddOrgLatexInlineSpan(int row, int col_start, int col_end, const std::string &path, int first_row = -1,
                               int last_row = -1, size_t identity = 0);
    /**
     * @brief A fragment's identity as a span records it: its source with the render's size and backend.
     * @param variant The render's size and backend, as mep.org_latex_scan words them.
     * @param body The fragment's source, delimiters included.
     * @return The hash Buffer::OrgLatexInlineSpan::identity holds for it.
     */
    static size_t OrgLatexFragmentIdentity(const std::string &variant, const std::string &body);
    // The scan behind mep.org_latex_scan, without the part that undid
    // itself: every inline fragment whose render is already registered
    // exactly where it now is -- same rows, columns, source and render
    // variant, the cursor not on it -- keeps its spans, and only the rest
    // are handed back to be rendered. Every other span is dropped (an
    // edited formula, one gone, one the cursor stepped onto). A mepml
    // buffer, whose layout keys off its spans being registered afresh,
    // gets the whole set every time, as before.
    /**
     * @brief Scans the current buffer's LaTeX and keeps the inline renders that are still right.
     * @param cursor_row 0-based row whose fragments show their source (they are returned, not kept), or -1.
     * @param variant The render size and backend (see OrgLatexFragmentIdentity).
     * @return Every block fragment, and the inline fragments that still need registering.
     */
    OrgLatexFragments OrgLatexScanDelta(int cursor_row, const std::string &variant);
    /**
     * @brief Whether an inline-math span shows its raw source rather than its render: the plain-cursor-line
     * rule, applied across the fragment's whole row range so a multi-line fragment is revealed as a unit. Never
     * in mepml view mode (Buffer::mepml_view).
     * @param buf The buffer the span is in.
     * @param span The span (on row `row`).
     * @param row The row the span is on.
     * @param cursor_row The active pane's cursor row, or -1 for an inactive pane.
     * @return True if the span's source is revealed.
     */
    bool OrgLatexInlineRevealed(const Buffer &buf, const Buffer::OrgLatexInlineSpan &span, int row, int cursor_row) const;
    // Clears every entry -- called by mep.org_latex_scan() before
    // rescanning (and when the toggle turns off).
    /**
     * @brief Clears every registered org LaTeX inline-math span in the current buffer.
     */
    void ClearOrgLatexInlineSpans();
    /**
     * @brief Sets the math preview popup's fragment (Buffer::org_latex_preview) in the current buffer.
     * @param first_row The fragment's first row (0-indexed).
     * @param last_row The fragment's last row (0-indexed, inclusive).
     * @param col The display column the popup lines up with.
     * @param path The rendered PNG, or nullptr to keep the one already set.
     * @param path_tex The source `path` was rendered from, or nullptr to keep it.
     * @param tex The fragment's current source, or nullptr to keep it.
     */
    void SetOrgLatexPreview(int first_row, int last_row, int col, const std::string *path,
                            const std::string *path_tex = nullptr, const std::string *tex = nullptr);
    /**
     * @brief Clears the current buffer's math preview popup fragment.
     */
    void ClearOrgLatexPreview();

    // --- Sidebar/panel widget (NVIM_PARITY_PLAN.md Part I Phase 7) ---
    /**
     * @brief Creates a new sidebar panel widget.
     * @param title The sidebar's title text.
     * @param position The dock edge to attach the sidebar to.
     * @param size The sidebar's fixed size in cells along its dock axis.
     * @param tab_group Non-empty to merge this sidebar with every other open sidebar sharing the
     * same group string (and position) into one tabbed stack slot; "" (default) keeps it standalone.
     * @return The new sidebar's id.
     */
    int CreateSidebar(const std::string &title, const std::string &position, int size, const std::string &tab_group = "");
    /**
     * @brief Sets a sidebar's section/widget content, replacing whatever it had.
     * @param id The id of the sidebar to update.
     * @param sections The new section content.
     */
    void SetSidebarSections(int id, std::vector<SidebarSection> sections);
    /**
     * @brief Opens a sidebar, optionally focusing it.
     * @param id The id of the sidebar to open.
     * @param focus Whether to also move focus into the sidebar.
     */
    void OpenSidebar(int id, bool focus);
    /**
     * @brief Closes a sidebar.
     * @param id The id of the sidebar to close.
     */
    void CloseSidebar(int id);
    /**
     * @brief Toggles a sidebar open or closed, optionally focusing it when opened.
     * @param id The id of the sidebar to toggle.
     * @param focus Whether to focus the sidebar when it becomes open.
     */
    void ToggleSidebar(int id, bool focus);
    /**
     * @brief Reports whether a sidebar is currently open.
     * @param id The id of the sidebar to check.
     * @return True if the sidebar is open.
     */
    bool IsSidebarOpen(int id) const;
    // Dock helpers for the "same edge => one merged column" layout (see
    // SidebarInstance::stack_share): the open sidebars docked on an edge in
    // registration order (= top-to-bottom stacking order for left/right),
    // and the column size that edge's dock renders at -- the largest
    // `size` among its open members (SetSidebarSize keeps them equal, so
    // in practice they agree; the max is just the tie-break when a
    // sidebar created with a different size is opened into an existing
    // dock and hasn't been resized yet).
    /**
     * @brief Lists the open sidebars docked on an edge, in registration (stacking) order.
     * @param position "left"/"right"/"top"/"bottom".
     * @return The open sidebars' ids, top-to-bottom for a left/right dock.
     */
    std::vector<int> OpenSidebarIdsOn(const std::string &position) const;
    /**
     * @brief Returns the cell size the merged dock on an edge renders at.
     * @param position "left"/"right"/"top"/"bottom".
     * @return The largest `size` among the edge's open sidebars, or 0 if none is open.
     */
    int DockSize(const std::string &position) const;
    // Tab-group helpers (SidebarInstance::tab_group): OpenSidebarIdsOn
    // above collapses every open member of a group into ONE representative
    // id (TabGroupActiveId's answer) so the rest of the stacking/layout
    // code never has to know grouping exists; these three give DrawSidebars
    // (the group tab strip itself) and its click handler the rest of what
    // they need -- the full open membership to draw as chips, and a way to
    // change which member is active when one is clicked.
    /**
     * @brief Lists every OPEN sidebar sharing a tab_group and position, in registration order.
     * @param group The tab_group string to match.
     * @param position "left"/"right"/"top"/"bottom".
     * @return The matching open sidebars' ids.
     */
    std::vector<int> OpenSidebarIdsInGroup(const std::string &group, const std::string &position) const;
    /**
     * @brief Resolves which member of a tab_group is currently shown.
     * @param group The tab_group string to resolve.
     * @param position "left"/"right"/"top"/"bottom".
     * @return The explicitly-selected member if it's still open, else the first open member, else 0.
     */
    int TabGroupActiveId(const std::string &group, const std::string &position) const;
    /**
     * @brief Selects which member of a tab_group is shown (a group tab-strip chip click).
     * @param group The tab_group string.
     * @param id The member sidebar id to make active.
     */
    void SetTabGroupActive(const std::string &group, int id);
    /**
     * @brief Splits the combined height of two vertically adjacent stacked sidebars between them.
     * @param upper_id The sidebar drawn above the divider.
     * @param lower_id The sidebar drawn below it.
     * @param upper_fraction The upper sidebar's share of the pair's combined height, clamped to [0.1, 0.9].
     */
    void SetSidebarStackShares(int upper_id, int lower_id, float upper_fraction);
    // Reorders a left/right dock's vertical stack: swaps `id` with the
    // open sidebar stacked directly above ("up") or below ("down") it on
    // the same edge. Stacking order IS registration order in sidebars_
    // (OpenSidebarIdsOn/DrawSidebars both walk it top-to-bottom), so this
    // swaps the two SidebarInstance entries in place -- every consumer
    // that derives layout from that order (the renderer, mod1+j/k stack
    // navigation, mod1+Shift+j/k divider resizing) follows automatically
    // with no separate order field to keep in sync. Each sidebar keeps
    // its own stack_share, so a taller sidebar stays taller after the
    // swap. Focus is untouched: a focused sidebar stays focused (with the
    // same cursor row) at its new slot, which is what mod1+Ctrl+j/k rely
    // on (PaneMoveBufferTabToNeighbor's Mode::Sidebar branch). A no-op for
    // an unknown/closed id, a top/bottom-docked sidebar, at either end of
    // the stack, or for a non-vertical direction.
    /**
     * @brief Swaps a sidebar with its neighbor above or below in the same left/right dock stack; a no-op if there is none.
     * @param id The sidebar to move.
     * @param direction "up" or "down".
     * @return True if the stack order changed.
     */
    bool SwapSidebarInStack(int id, const std::string &direction);
    /**
     * @brief Returns every currently registered sidebar instance.
     * @return The sidebar instances.
     */
    const std::vector<SidebarInstance> &Sidebars() const { return sidebars_; }
    /**
     * @brief Returns the id of the currently focused sidebar.
     * @return The focused sidebar's id, or 0 if none is focused.
     */
    int FocusedSidebarId() const { return focused_sidebar_id_; }
    /**
     * @brief Returns the currently focused sidebar's cursor row.
     * @return The sidebar cursor position.
     */
    int SidebarCursor() const { return sidebar_cursor_; }
    /**
     * @brief Returns the currently focused Mode::SidebarPane pane's cursor row.
     * @return The sidebar-pane cursor position.
     */
    int SidebarPaneCursor() const { return sidebar_pane_cursor_; }
    // Section-header/widget rows in display order -- one section header
    // line, then (if not collapsed) one line per widget, repeated per
    // section. Returns {} for an unknown id.
    /**
     * @brief Flattens a sidebar's sections/widgets into display-order rows (one section header line, then one per widget if not collapsed).
     * @param id The id of the sidebar to flatten.
     * @return The sidebar's display rows, or {} for an unknown id.
     */
    std::vector<SidebarLine> FlattenSidebar(int id) const;
    /**
     * @brief Looks up a sidebar instance by id.
     * @param id The id of the sidebar to look up.
     * @return The sidebar instance, or nullptr if `id` is unknown.
     */
    const SidebarInstance *FindSidebar(int id) const;
    /**
     * @brief Registers a Lua callback for keypresses while a sidebar is focused.
     * @param id The id of the sidebar to register the callback on.
     * @param lua_ref The Lua registry reference to invoke on a keypress.
     */
    void SetSidebarOnKey(int id, int lua_ref);
    // mep.sidebar_set_help: the sidebar-specific keys its `?` view lists.
    void SetSidebarHelp(int id, std::vector<std::pair<std::string, std::string>> keys);
    // Flips sidebar `id` between its sections and its `?` key-binding view
    // (`?` while it's focused, or mep.sidebar_toggle_help), saving/restoring
    // the cursor -- the pane-hosted one when the focused pane shows `id`
    // (Mode::SidebarPane), the docked one otherwise.
    void ToggleSidebarHelp(int id);
    bool SidebarHelpOpen(int id) const {
        const SidebarInstance *sb = FindSidebar(id);
        return sb && sb->help_open;
    }
    /**
     * @brief Registers a Lua callback that supplies the popout preview for a sidebar (see SidebarInstance::on_preview_ref).
     * @param id The id of the sidebar to register the callback on.
     * @param lua_ref The Lua registry reference to invoke with the cursor widget's id whenever it changes while popped out.
     */
    void SetSidebarOnPreview(int id, int lua_ref);
    /** @brief Sets a sidebar's tab strip (see SidebarInstance::tabs); `active` is 0-based and clamped. */
    void SetSidebarTabs(int id, std::vector<std::string> tabs, int active);
    /** @brief Registers the Lua callback fired with the new 1-based index whenever a sidebar's active tab changes. */
    void SetSidebarOnTab(int id, int lua_ref);
    /** @brief Switches sidebar `id` to tab `index` (0-based, wrapped), resets its cursor/scroll and fires on_tab_ref; a no-op without tabs. */
    void SelectSidebarTab(int id, int index);
    int SidebarActiveTab(int id) const;

    // --- Floating editable pane (mep.float_open) ---
    // A real Pane hosting an ordinary buffer, drawn centered over
    // everything (main.cpp's DrawFloatPane) and holding the cursor while
    // open: CurPane() resolves to it, so every Normal/Insert/Visual/
    // Command path (and the status line, :w, the mouse wheel) works on it
    // exactly as on a docked pane. It is not part of any tab's split tree
    // -- the tab's own active_pane_id is left alone underneath -- so
    // closing it (Escape with nothing pending unless the float opted out
    // of that with escape_dismiss=false, :q/:close/:wq, the
    // header's x, a click outside the box) simply drops the node and
    // returns focus to wherever it came from: the sidebar row it was
    // opened from (the Todo panel's 'e') or the tab's active pane. Any
    // pane-tree operation (split, pane navigation, buffer delete) closes
    // it first rather than acting "through" it. First consumer: the Todo
    // sidebar's 'e', which opens TODO.org itself at the headline instead
    // of a one-line title prompt.
    /**
     * @brief Opens `path` in a floating pane with the cursor on `row` (0-based), replacing any open float.
     * @param save_on_close Whether closing the float writes the buffer if it was modified.
     * @param on_close_ref Lua function ref called once on close with `true` if the buffer was written by that close (0 = none); released afterwards.
     * @param escape_dismiss Whether a "nothing pending" Escape dismisses the float (default true). False is for a float
     * whose typed content is worth protecting from a stray Escape -- the git commit message, where mod1+d (or :bd) is
     * the deliberate abort and ZZ the deliberate confirm.
     * @return true if the float opened.
     */
    bool OpenFloatPane(const std::string &path, int row, bool save_on_close, int on_close_ref = 0,
                       bool escape_dismiss = true);
    /**
     * @brief Closes the floating pane, restoring the prior focus.
     * @param force_write When true, writes the buffer unconditionally (ignoring save_on_close and whether it was
     * modified) -- the ZZ "confirm" chord (DispatchNormalKey) uses this so a float opened with save_on_close=false
     * (an implicit dismiss like Escape/:q/clicking away discards) can still be explicitly confirmed. Otherwise
     * writes only if save_on_close was set and the buffer was modified, same as before this param existed.
     */
    void CloseFloatPane(bool force_write = false);
    bool IsFloatPaneOpen() const { return float_node_ != nullptr; }
    const Pane &FloatPane() const { return float_node_->pane; }
    int FloatPaneId() const { return float_node_ ? float_node_->pane.id : -1; }
    /** @brief Closes the float if the tab/workspace it was opened over is no longer active or its buffer was deleted. */
    void ValidateFloatPane();

    // --- Sidebar popout (mod1+m) ---
    // A focused sidebar can be "popped out" into a large centered float
    // (main.cpp's DrawSidebarPopout, sized like the picker overlay): the
    // same flattened rows on the left, driven by the very same
    // HandleSidebarInput/FocusSidebarRow/ActivateSidebarLine paths as the
    // docked panel (so every consumer's on_key bindings keep working
    // untouched), plus a preview column on the right fed by the sidebar's
    // on_preview_ref. The docked panel stays where it is underneath (the
    // pane layout doesn't reflow for what's meant to be a temporary
    // zoom); Escape/q/mod1+m/a click outside the box collapse the popout
    // back to it, and anything that takes focus away from the sidebar
    // (mod1+hjkl into the panes, opening a file, CloseSidebar) implicitly
    // ends it -- SidebarPopoutActive() is false the moment the popped-out
    // sidebar is no longer the focused one.
    /**
     * @brief Pops the focused sidebar out into the large centered float, or collapses it back if it already is.
     * @param id The sidebar to toggle, or 0 for whichever sidebar currently has focus; a no-op unless that sidebar is focused.
     */
    void ToggleSidebarPopout(int id = 0);
    /**
     * @brief Pops a sidebar out into the large centered float; a no-op unless it is the focused sidebar.
     * @param id The id of the sidebar to pop out.
     */
    void OpenSidebarPopout(int id);
    /**
     * @brief Collapses the popped-out sidebar (if any) back to its docked panel, keeping its focus and cursor.
     */
    void CloseSidebarPopout();
    // Open `id` focused and popped out with no docked column behind it
    // (SidebarInstance::popout_only). An already docked-open sidebar is
    // just popped out as usual and stays docked afterwards.
    void OpenSidebarPopoutOnly(int id);
    /**
     * @brief Reports whether a sidebar popout is currently showing.
     * @return True if a sidebar is popped out and still has input focus.
     */
    bool SidebarPopoutActive() const {
        if (sidebar_popout_id_ == 0 || focused_sidebar_id_ != sidebar_popout_id_) return false;
        if (mode_ == Mode::Sidebar) return true;
        // A prompt/confirm opened from the popout (mep.ui_input/ui_confirm
        // from its on_key: a file explorer asking for a name or a yes) is
        // drawn over it and hands focus back when done -- the popout stays
        // up underneath instead of being taken as abandoned and closed.
        return (mode_ == Mode::Prompt || mode_ == Mode::Confirm) && overlay_previous_mode_ == Mode::Sidebar;
    }
    /**
     * @brief Returns the id of the popped-out sidebar.
     * @return The sidebar id, or 0 if none is popped out.
     */
    int SidebarPopoutId() const { return sidebar_popout_id_; }
    // Fires the popped-out sidebar's on_preview_ref if the widget under
    // its cursor changed since the last call (or its sections were
    // replaced, or the popout just opened). Called once per frame by
    // DrawSidebarPopout, the same call-shape as UpdateScrollForSidebar --
    // a per-frame diff rather than hooks on every cursor-moving path
    // (keys, wheel, clicks, SetSidebarSections re-populating the rows), so
    // none of those can forget to refresh it.
    /**
     * @brief Re-requests the popout preview from the sidebar's on_preview callback if the cursor's widget changed.
     */
    void RefreshSidebarPopoutPreview();
    /**
     * @brief Sets the text shown in the popout's preview column (mep.sidebar_set_preview).
     * @param text The preview text ("" hides the column's content); '\n'-separated lines.
     * @param spans Optional per-span highlight groups, same shape as the picker preview's.
     * @param title Optional caption drawn above the preview (a path, a diff command, ...).
     * @param current_row Optional 0-indexed preview line to tint as "the row this widget refers to", or -1 for none.
     */
    void SetSidebarPopoutPreview(const std::string &text, std::vector<PickerHlSpan> spans = {},
                                 const std::string &title = "", int current_row = -1) {
        sidebar_popout_preview_text_ = text;
        sidebar_popout_preview_spans_ = std::move(spans);
        sidebar_popout_preview_title_ = title;
        sidebar_popout_preview_current_row_ = current_row;
        sidebar_popout_preview_scroll_ = 0;
    }
    /**
     * @brief Sets (or, with `on` false, removes) a popped-out sidebar's left parent column (SidebarInstance::parent_column).
     * @param id The sidebar id.
     * @param on Whether the column is shown at all.
     * @param text '\n'-separated lines.
     * @param spans Per-span highlight groups, same shape as the preview's.
     * @param title Caption drawn above the lines.
     * @param current_row 0-indexed line to tint and keep in view, or -1.
     */
    void SetSidebarParentColumn(int id, bool on, const std::string &text, std::vector<PickerHlSpan> spans,
                                const std::string &title, int current_row) {
        SidebarInstance *sb = FindSidebarMut(id);
        if (!sb) return;
        sb->parent_column = on;
        sb->parent_text = on ? text : std::string();
        sb->parent_spans = on ? std::move(spans) : std::vector<PickerHlSpan>{};
        sb->parent_title = on ? title : std::string();
        sb->parent_current_row = on ? current_row : -1;
    }
    const std::string &SidebarPopoutPreview() const { return sidebar_popout_preview_text_; }
    const std::vector<PickerHlSpan> &SidebarPopoutPreviewSpans() const { return sidebar_popout_preview_spans_; }
    const std::string &SidebarPopoutPreviewTitle() const { return sidebar_popout_preview_title_; }
    int SidebarPopoutPreviewCurrentRow() const { return sidebar_popout_preview_current_row_; }
    int SidebarPopoutPreviewScroll() const { return sidebar_popout_preview_scroll_; }
    /**
     * @brief Scrolls the popout preview column by `delta` raw lines (mod1+j/k while popped out), clamped in range.
     * @param delta Lines to scroll; positive scrolls down.
     */
    void ScrollSidebarPopoutPreview(int delta);
    // Lines of `path` for a preview: the live (possibly unsaved) buffer's
    // lines if that file is open in one, else read from disk -- the same
    // "an open buffer is the source of truth" rule ActivityTodoLoad uses.
    // Bound as mep.read_lines.
    /**
     * @brief Reads a file's lines, preferring an open buffer's live contents over the on-disk copy.
     * @param path The file path to read.
     * @param max_lines Stop after this many lines (<= 0 for no cap); a trailing "..." marker is appended when truncated.
     * @param out Receives the lines.
     * @return False if the file is neither open nor readable.
     */
    bool ReadLinesForPath(const std::string &path, int max_lines, std::vector<std::string> *out) const;
    // The `id` string of the widget at the sidebar's current cursor line,
    // or "" if the cursor is on a section header (or the sidebar/cursor is
    // invalid) -- what a Phase 15-style on_key handler uses to know which
    // row a key like "rename" or "delete" applies to.
    /**
     * @brief Returns the widget id at a sidebar's current cursor line.
     * @param id The id of the sidebar to query.
     * @return The widget id, or "" if the cursor is on a section header or the sidebar/cursor is invalid.
     */
    std::string SidebarCursorWidgetId(int id) const;
    // Mouse click-through (main.cpp's own row/border hit-testing calls
    // into these -- see SidebarWidget's own header, which flagged this as
    // a deliberate follow-up): FocusSidebarRow focuses `id` and moves its
    // cursor to `line_index` (clamped in range) -- a single click's whole
    // job, mirroring OpenSidebar's own focus bookkeeping exactly, just
    // without forcing sidebar_cursor_ back to 0. ActivateSidebarLine runs
    // whatever `line_index` itself would do on Enter (toggle a section
    // header's collapsed state, or fire a widget's on_click_ref) --
    // shared by HandleSidebarInput's own Enter handling and a mouse
    // double-click, both just resolving to "activate the line at index N"
    // by a different route.
    /**
     * @brief Focuses a sidebar and moves its cursor to a clamped line index, for a mouse click.
     * @param id The id of the sidebar to focus.
     * @param line_index The line index to move the cursor to (clamped in range).
     */
    void FocusSidebarRow(int id, int line_index);
    // The widget id of flattened line `line_index` of sidebar `id` ("" for
    // a section header or out-of-range line). The file tree and git
    // sidebars use the file path as the id, which is what main.cpp's
    // drag-a-file-onto-a-pane gesture keys off.
    std::string SidebarLineWidgetId(int id, int line_index) const;
    // SidebarWidget::drag_buffer_id of that same line -- -1 for a section
    // header, an out-of-range line, or a widget that doesn't stand for an
    // already-open buffer. A row carrying one is draggable onto a pane
    // whether or not it also names a file on disk.
    int SidebarLineDragBufferId(int id, int line_index) const;
    // SidebarInstance::activate_on_double_click (see its own comment):
    // whether this sidebar's pane-hosted rows want the docked path's
    // select-then-double-click-activates behavior.
    void SetSidebarDoubleClickActivate(int id, bool enabled);
    bool SidebarActivatesOnDoubleClick(int id) const;
    // Generic "drag a row out of this ordinary buffer onto a pane" hook
    // (PANE_DRAG_RESTORE: restores the drag-and-drop file open gesture for
    // the file tree now that it's a real Buffer instead of a SidebarInstance
    // -- g_sidebar_row_rects/SidebarLineWidgetId above only ever covered
    // docked sidebar rows). mep.buffer_set_drag_resolver(buffer_id, fn)
    // registers `fn`; BufferHasDragResolver is the cheap per-frame check
    // DrawPane's own row loop uses to decide whether to bother pushing a
    // hit-rect for a given row at all (every ordinary source buffer has no
    // resolver and pays nothing), and BufferDragPathForRow calls `fn(row)`
    // (0-based, same as every other buffer-row index in this codebase) only
    // when a mouse-down actually lands on one of those rects -- returning
    // "" (fn returned nil, errored, or isn't registered) means that row
    // isn't draggable.
    void SetBufferDragResolver(int buffer_id, int lua_ref);
    bool BufferHasDragResolver(int buffer_id) const;
    std::string BufferDragPathForRow(int buffer_id, int row);
    /**
     * @brief Activates the sidebar line at an index, as Enter would (toggling a section header's collapsed state or firing a widget's on_click).
     * @param id The id of the sidebar containing the line.
     * @param line_index The line index to activate.
     */
    void ActivateSidebarLine(int id, int line_index);
    /**
     * @brief Fires a sidebar widget's trailing_on_click_ref (its right-aligned per-row action, e.g. a delete "x"), if the line at this index has one.
     * @param id The id of the sidebar containing the line.
     * @param line_index The line index whose trailing action to fire.
     */
    void ActivateSidebarLineTrailing(int id, int line_index);
    /**
     * @brief Opens (creating its backing buffer on first use) a sidebar's content as a tabbed
     * buffer in the focused pane, the way mep.open/mep.pane_open opens a file -- see
     * sidebar_pane_buffers_'s own comment.
     * @param sidebar_id The id of the sidebar to open as a pane buffer, or 0 (default) for
     * whichever sidebar currently holds keyboard focus (Mode::Sidebar) -- mirrors
     * ToggleSidebarPopout's own id=0 default, and is what mod1+o (kDefaultMod1Bindings) uses so
     * the action works uniformly for any docked sidebar regardless of dock edge.
     */
    void SidebarOpenPane(int sidebar_id = 0);
    /**
     * @brief Returns whether the given buffer id is a sidebar-view buffer (mep.sidebar_open_pane).
     * @param buffer_id The buffer id to check.
     * @return True if the buffer renders a sidebar's content (Mode::SidebarPane).
     */
    bool IsSidebarPaneBuffer(int buffer_id) const;
    /**
     * @brief Resolves which sidebar a sidebar-view buffer renders.
     * @param buffer_id The buffer id to look up.
     * @return The bound SidebarInstance's id, or 0 if `buffer_id` isn't a sidebar-view buffer.
     */
    int SidebarIdForPaneBuffer(int buffer_id) const;
    /**
     * @brief Moves a pane-hosted sidebar-view's row cursor to a clamped line index, for a mouse
     * click -- Mode::SidebarPane's analog of FocusSidebarRow, but without any of that one's
     * docked-focus bookkeeping (mode_/focused_sidebar_id_/overlay_previous_mode_).
     * @param sidebar_id The id of the sidebar being viewed.
     * @param line_index The line index to move the cursor to (clamped in range).
     */
    void FocusSidebarPaneRow(int sidebar_id, int line_index);
    /**
     * @brief Per-frame input handling for a focused Mode::SidebarPane pane: j/k/gg/G move the row
     * cursor, Enter activates it, mirroring HandleSidebarInput's own docked-sidebar navigation.
     */
    void HandleSidebarPaneInput();
    // Adjusts sidebar `id`'s scroll_offset so its cursor stays visible
    // within `visible_lines` rows, and clamps it back in range if the
    // sidebar's own content shrank (a collapsed section, a deleted file).
    // Call once per frame for every *open* sidebar (main.cpp's DrawSidebars,
    // which alone knows each one's rendered height) -- mirrors
    // UpdateScrollForPane's contract exactly, just without that one's
    // fold/wrap/org-image slot-counting: every sidebar row is exactly one
    // line tall, so plain index arithmetic is enough.
    /**
     * @brief Adjusts a sidebar's scroll offset so its cursor stays visible within a given viewport height, clamping it if content shrank.
     * @param id The id of the sidebar to update.
     * @param visible_lines The sidebar's currently rendered height, in lines.
     */
    void UpdateScrollForSidebar(int id, int visible_lines);
    // Absolute cell-count resize (border-drag's own per-frame update) --
    // the mouse-driven sibling of ResizeActivePane's Mode::Sidebar branch,
    // which only ever nudges by a fixed step. Clamped to the same minimum
    // that branch's own local kSidebarMinSize enforces (kept as a literal
    // here rather than a shared constant -- see this .cpp's own comment).
    /**
     * @brief Sets a sidebar's fixed size to an absolute cell count, for mouse border-drag resizing.
     * @param id The id of the sidebar to resize.
     * @param size The desired size in cells, clamped to a minimum.
     */
    void SetSidebarSize(int id, int size);
    // See SidebarInstance::wrap_cols -- called by the two sidebar draw
    // paths (main.cpp) with the column count they are drawing at.
    void SetSidebarWrapCols(int id, int cols);

    // --- Fuzzy picker (NVIM_PARITY_PLAN.md Part I Phase 8) ---
    // Opens the picker over `items` (a *static* list -- a Lua-side
    // dynamic/async source re-populates it live via SetPickerItems as
    // results stream in, e.g. from a ripgrep job). on_query_change_ref
    // (may be 0/none) fires on every query edit, letting such a source
    // notice and re-search; on_select_ref fires once, with the chosen
    // item's `data` string on Enter or no args [nil] on Escape.
    // on_key_ref (may be 0/none) fires with a 1-char string on Ctrl+<letter>
    // for any letter besides N/P (already reserved for next/prev), so a
    // picker can offer its own shortcuts (e.g. mep.projects()'s Ctrl-A for
    // "add current directory", the same action as selecting that row).
    // on_select_change_ref (may be 0/none) fires with the newly-highlighted
    // item's `data` string every time the effective selection changes --
    // arrow/Ctrl-N/Ctrl-P navigation, or the query narrowing to a different
    // top match -- *before* Enter/Escape commit or cancel it. This is what
    // lets a picker like mep.themes() live-preview each candidate as the
    // cursor moves over it, not just on final selection.
    // `raw_results`: skip Phase 8's own client-side FuzzyScore re-filter
    // in PickerFilteredResults() and show `picker_items_` exactly as the
    // source provided them (NVIM_PARITY_PLAN.md Phase 8's "async
    // get_items(query, callback)" gap, closed for the one consumer that
    // actually needs it: mep.live_grep). A dynamic source that already
    // filtered server-side (ripgrep matching its own regex query) would
    // otherwise get its results double-filtered by a *different*
    // matching algorithm (fuzzy-subsequence) that can legitimately hide
    // a real regex match whose special characters (`.`, `*`, ...) don't
    // literally appear in the matched line. Static sources (find_files,
    // buffers, commands, ...) leave this false and keep today's
    // client-side fuzzy filtering exactly as before.
    /**
     * @brief Opens the fuzzy picker overlay over a list of items, taking over input until an item is chosen or cancelled.
     * @param title The picker's title text.
     * @param items The initial (possibly later replaced via SetPickerItems) item list.
     * @param on_select_ref Lua ref invoked with the chosen item's `data` string on Enter, or no args on Escape; unrefed either way.
     * @param on_query_change_ref Lua ref (may be 0/none) invoked on every query edit, for a dynamic source to re-search.
     * @param on_key_ref Lua ref (may be 0/none) invoked with a 1-char string on Ctrl+<letter> for a picker-specific shortcut.
     * @param on_select_change_ref Lua ref (may be 0/none) invoked with the newly-highlighted item's `data` string whenever the effective selection changes.
     * @param raw_results Whether to show `picker_items_` exactly as provided, skipping the client-side fuzzy re-filter.
     */
    void OpenPicker(const std::string &title, std::vector<PickerItem> items, int on_select_ref,
                     int on_query_change_ref, int on_key_ref = 0, int on_select_change_ref = 0,
                     bool raw_results = false);
    /**
     * @brief Closes the picker overlay, leaving its registered Lua callback refs for the caller to invoke/unref.
     */
    void ClosePicker();
    // Unlike bare ClosePicker() (which only flips picker_open_/mode_,
    // leaving ref cleanup to the caller -- HandlePickerInput's Escape/Enter
    // paths need the refs to still be valid *after* closing so they can
    // invoke on_select_ref first), this also unrefs all of the picker's
    // registered Lua callbacks. For callers like mep.picker_close() that
    // just want the picker gone without running any of them.
    /**
     * @brief Closes the picker overlay and unrefs all of its registered Lua callbacks without invoking any of them.
     */
    void ClosePickerDiscardingCallbacks();
    /**
     * @brief Replaces the open picker's item list, for a dynamic source streaming in results.
     * @param items The new item list.
     */
    void SetPickerItems(std::vector<PickerItem> items);
    /**
     * @brief Reports whether the picker overlay is currently open.
     * @return True if the picker is open.
     */
    bool IsPickerOpen() const { return picker_open_; }
    /**
     * @brief Returns the open picker's title text.
     * @return The picker title.
     */
    const std::string &PickerTitle() const { return picker_title_; }
    /**
     * @brief Returns the open picker's own key hint (mep.picker_set_hint), shown in its footer.
     * @return The hint text; empty if the picker set none.
     */
    const std::string &PickerHint() const { return picker_hint_; }
    /**
     * @brief Sets the open picker's own key hint, drawn in its footer ahead of the standard keys.
     * @param hint The hint text, e.g. "C-a: add current dir"; cleared by the next OpenPicker.
     */
    void SetPickerHint(const std::string &hint, bool replace_standard = false) {
        picker_hint_ = hint;
        picker_hint_replaces_standard_ = replace_standard;
    }
    /**
     * @brief Whether the picker's own hint should be shown alone, without the standard "Enter: select..." suffix.
     */
    bool PickerHintReplacesStandard() const { return picker_hint_replaces_standard_; }
    /**
     * @brief Returns the open picker's current query text.
     * @return The picker query.
     */
    const std::string &PickerQuery() const { return picker_query_; }
    /**
     * @brief Returns the open picker's currently highlighted result index.
     * @return The selected index.
     */
    int PickerSelected() const { return picker_selected_; }
    /**
     * @brief Sets the open picker's highlighted row (0-indexed into the filtered results), clamped to range.
     * @param idx Desired 0-indexed selection.
     */
    void SetPickerSelected(int idx) {
        int max_idx = static_cast<int>(PickerFilteredResults().size()) - 1;
        picker_selected_ = std::max(0, std::min(idx, max_idx));
    }
    // mep.picker_set_query: replaces the open picker's query text (e.g. the
    // add-project-by-path picker's Tab completion) and resets the highlight
    // to the top row. Does not fire on_query_change -- the caller already
    // knows the new query and refreshes its own items.
    /**
     * @brief Replaces the open picker's query text and resets the selection to the first row.
     * @param query The new query text.
     */
    void SetPickerQuery(const std::string &query) {
        picker_query_ = query;
        picker_selected_ = 0;
    }
    // Items scoring < 0 (no match) are dropped, the rest sorted by score
    // desc. Cached until the query or the item list changes -- it's asked
    // for several times a frame, and scoring a large list (Find Files) every
    // frame is not free. Returns `picker_items_` verbatim, unfiltered/
    // unsorted, when the picker was opened with raw_results (see OpenPicker
    // above).
    /**
     * @brief Returns the picker's items filtered and sorted by fuzzy match score against the current query.
     * @return The filtered, score-sorted items, or `picker_items_` verbatim when opened with raw_results.
     */
    const std::vector<PickerItem> &PickerFilteredResults() const;

    // --- Picker preview pane (NVIM_PARITY_PLAN.md Phase 8 gap, closed) ---
    // mep.picker_set_preview(text): a source (e.g. find_files' on_select_
    // change callback, reading the highlighted file) sets the text shown
    // in a second column beside the results list; main.cpp's
    // DrawPickerOverlay only draws that column, and only widens the box
    // for it, when this is non-empty. Cleared on every OpenPicker() so a
    // *later* unrelated picker doesn't inherit a stale preview from
    // whatever was open before it. `spans` is optional Treesitter-backed
    // syntax highlighting over the preview text (PickerHlSpan above,
    // `row` indexing SplitLines(text)) -- defaults empty for every
    // existing plain-text preview source.
    /**
     * @brief Sets the text (and optional syntax highlight spans) shown in the picker's preview column, resetting its scroll.
     * @param text The preview text to show.
     * @param spans Optional Treesitter-backed highlight spans over the preview text.
     * @param glyph Optional symbol drawn above the preview text at a larger size.
     */
    void SetPickerPreview(const std::string &text, std::vector<PickerHlSpan> spans = {}, const std::string &glyph = {}) {
        ClearPickerFilePreview();
        picker_preview_text_ = text;
        picker_preview_glyph_ = glyph;
        picker_preview_spans_ = std::move(spans);
        picker_preview_scroll_ = 0;
    }
    // A preview column that shows the document itself instead of text:
    // the `/` pickers of the PDF and html viewers point it at one of their
    // results (mep.pdf_preview_match / mep.html_preview_match), and
    // DrawPickerOverlay renders that page around it with the match marked.
    // Cleared on every OpenPicker(), like the text preview.
    struct PickerDocPreview {
        enum Kind { kNone, kPdf, kHtml };
        Kind kind = kNone;
        int buffer_id = -1;
        int pane_id = -1;  // the PDF pane whose colors the page is drawn in
        int index = -1;    // into find_matches
    };
    void SetPickerDocPreview(PickerDocPreview::Kind kind, int buffer_id, int index);
    const PickerDocPreview &GetPickerDocPreview() const { return picker_doc_preview_; }

    // --- File preview float (editor_file_preview.cpp) ---
    // A small box beside a pane showing what the row under its cursor
    // refers to: the file tree (kBuiltinFileTree) shows a text file's first
    // lines, an image, or a PDF's first page as you move through it. Drawn
    // by DrawFilePreviewFloat (main.cpp) only while `anchor_buffer` is the
    // focused pane's buffer in Normal mode, so it never covers the editor
    // once you leave the tree.
    struct FilePreview {
        enum class Kind { None, Text, Image };
        Kind kind = Kind::None;
        int anchor_buffer = -1;
        std::string title;
        // Kind::Text: the lines to show (a message such as "binary file" is
        // just text with no spans).
        std::string text;
        std::vector<PickerHlSpan> spans;
        // Kind::Image: decoded only once the cursor has rested on the row
        // (pending_path set until then), so holding j over a folder of PDFs
        // does not render every one of them on the way past.
        std::string pending_path;
        double requested_at = 0;
        std::vector<unsigned char> rgba;
        int w = 0, h = 0;
        std::string info;         // "1920 x 1080", "PDF, 12 pages", or why it failed
        unsigned generation = 0;  // bumped whenever rgba changes (texture re-upload)
    };
    /**
     * @brief Shows text in the file preview float beside the pane showing `anchor_buffer`.
     * @param anchor_buffer The buffer whose pane the float sits beside.
     * @param title Caption (the file name).
     * @param text The lines to show.
     * @param spans Optional highlight spans over `text` (mep.picker_set_preview's shape).
     */
    void SetFilePreviewText(int anchor_buffer, const std::string &title, const std::string &text,
                            std::vector<PickerHlSpan> spans);
    /**
     * @brief Shows an image (or a PDF's first page) in the file preview float, decoded once the cursor rests.
     * @param anchor_buffer The buffer whose pane the float sits beside.
     * @param title Caption (the file name).
     * @param path The image or PDF file.
     */
    void SetFilePreviewVisual(int anchor_buffer, const std::string &title, const std::string &path);
    /**
     * @brief Hides the file preview float.
     */
    void ClearFilePreview();
    /**
     * @brief Decodes a pending image/PDF preview once its request is old enough; called every frame.
     */
    void TickFilePreview();
    /**
     * @brief Returns the file preview float's current content.
     * @return The preview (kind None when hidden).
     */
    const FilePreview &GetFilePreview() const { return file_preview_; }
    const FilePreview &GetPickerFilePreview() const { return picker_file_preview_; }
    /**
     * @brief Classifies a path for the file preview: "dir", "image", "pdf", "binary", "text" or "missing".
     * @param path The path to classify.
     * @return The kind name.
     */
    static std::string FilePreviewKind(const std::string &path);
    /**
     * @brief Returns the picker's current preview text.
     * @return The preview text, empty if no preview is set.
     */
    const std::string &PickerPreview() const { return picker_preview_text_; }
    const std::string &PickerPreviewGlyph() const { return picker_preview_glyph_; }
    /**
     * @brief Returns the picker preview's syntax highlight spans.
     * @return The preview's highlight spans.
     */
    const std::vector<PickerHlSpan> &PickerPreviewSpans() const { return picker_preview_spans_; }
    /**
     * @brief Returns the picker preview column's current scroll offset.
     * @return The preview scroll offset.
     */
    int PickerPreviewScroll() const { return picker_preview_scroll_; }

    // --- Picker tab strip (mep.picker_set_tabs) ---
    // A multi-view picker (kBuiltinRunners' command-runner picker is the
    // first) swaps its own items per tab from Lua and uses this only for
    // the strip DrawPickerOverlay draws above the prompt; Tab/Shift-Tab
    // reach the picker's on_key callback as "<Tab>"/"<S-Tab>". Cleared on
    // every OpenPicker() so an unrelated picker never inherits a strip.
    /**
     * @brief Sets the picker's tab-strip labels and active tab; switching to a different tab clears the query.
     * @param tabs Tab labels, left to right (empty hides the strip).
     * @param active 0-indexed active tab.
     */
    void SetPickerTabs(std::vector<std::string> tabs, int active) {
        if (active != picker_active_tab_) {
            picker_query_.clear();
            picker_selected_ = 0;
        }
        picker_tabs_ = std::move(tabs);
        picker_active_tab_ = active;
    }
    /**
     * @brief Returns the picker's tab-strip labels.
     * @return The tab labels, empty when the picker has no tabs.
     */
    const std::vector<std::string> &PickerTabs() const { return picker_tabs_; }
    /**
     * @brief Returns the picker's active tab.
     * @return The 0-indexed active tab.
     */
    int PickerActiveTab() const { return picker_active_tab_; }

    // --- Roam backlink-graph view (NVIM_PARITY_PLAN.md Phase 37's flagged
    // "no fuzzy backlink-graph visualization" gap, closed) ---
    // `nodes[0]` must be the note the view was opened on (hop 0); the rest
    // are placed by `hop` into concentric rings (see RoamGraphNode) around
    // it, evenly spaced by angle within their own ring -- computed once
    // here and left in `roam_graph_nodes_` for main.cpp's draw to consume,
    // not recomputed per frame. `on_select_ref`, like OpenPicker's
    // on_select, is called with the chosen node's `path` on Enter, or with
    // no argument on Escape (mirrors mep.picker_open's nil-on-cancel
    // convention) -- then unref'd either way by HandleRoamGraphInput.
    /**
     * @brief Opens the roam backlink-graph overlay, laying out nodes into concentric hop-rings around the anchor note.
     * @param title The graph view's title text.
     * @param nodes The graph's nodes; nodes[0] must be the note the view was opened on (hop 0).
     * @param edges The graph's edges between nodes.
     * @param on_select_ref Lua ref invoked with the chosen node's `path` on Enter, or no args on Escape; unrefed either way.
     */
    void OpenRoamGraph(const std::string &title, std::vector<RoamGraphNode> nodes,
                        std::vector<RoamGraphEdge> edges, int on_select_ref);
    // Unlike bare mode restore, this also unrefs on_select_ref without
    // calling it -- for mep.roam_graph_close() wanting the view gone with
    // no callback fired (mirrors ClosePickerDiscardingCallbacks).
    /**
     * @brief Closes the roam graph overlay and unrefs its on_select callback without invoking it.
     */
    void CloseRoamGraphDiscardingCallback();
    /**
     * @brief Reports whether the roam graph overlay is currently open.
     * @return True if the roam graph is open.
     */
    bool IsRoamGraphOpen() const { return roam_graph_open_; }
    /**
     * @brief Returns the open roam graph's title text.
     * @return The graph title.
     */
    const std::string &RoamGraphTitle() const { return roam_graph_title_; }
    /**
     * @brief Returns the open roam graph's nodes.
     * @return The graph nodes.
     */
    const std::vector<RoamGraphNode> &RoamGraphNodes() const { return roam_graph_nodes_; }
    /**
     * @brief Returns the open roam graph's edges.
     * @return The graph edges.
     */
    const std::vector<RoamGraphEdge> &RoamGraphEdges() const { return roam_graph_edges_; }
    /**
     * @brief Returns the roam graph's current fuzzy-filter query text.
     * @return The graph query.
     */
    const std::string &RoamGraphQuery() const { return roam_graph_query_; }
    /**
     * @brief Returns the roam graph's currently selected node index.
     * @return The selected node index.
     */
    int RoamGraphSelected() const { return roam_graph_selected_; }
    // Indices into RoamGraphNodes() that currently match the fuzzy filter
    // (FuzzyScore against each node's title, reusing Phase 8's scorer --
    // the plan's own suggestion to reuse the picker's fuzzy-match
    // convention). Node 0 (the center note) always matches regardless of
    // query, so the anchor never disappears. Empty query matches every
    // node. main.cpp's draw dims/greys out any node *not* in this set
    // instead of removing it, so the ring layout (and the edges into/out
    // of a dimmed node) stays legible instead of reflowing every
    // keystroke -- the "narrows which nodes are... highlighted" half of
    // the plan's requirement, not the "shown" half, a deliberate choice
    // documented in NVIM_PARITY_PLAN.md.
    /**
     * @brief Returns the indices of roam graph nodes currently matching the fuzzy query, for dimming the rest without reflowing the ring layout.
     * @return The matching node indices; node 0 (the anchor) always matches, and an empty query matches every node.
     */
    std::vector<int> RoamGraphFilteredIndices() const;

    // --- Whichkey (NVIM_PARITY_PLAN.md Part II Phase 11) ---
    /**
     * @brief Sets which key acts as the leader for which-key leader sequences.
     * @param key The new leader key.
     */
    void SetLeaderKey(char key) { leader_key_ = key; }
    /**
     * @brief Registers a leader-key sequence bound to a Lua callback, for the which-key overlay.
     * @param sequence The key sequence following the leader key.
     * @param description Human-readable description shown in the which-key overlay.
     * @param lua_ref The Lua registry reference to invoke when the sequence is completed.
     * @param icon Optional Nerd Font codepoint shown before the key.
     * @param icon_hl Optional highlight group used to color the icon.
     */
    void RegisterWhichKey(const std::string &sequence, const std::string &description, int lua_ref, int icon = 0,
                          const std::string &icon_hl = "");
    // Enters Mode::WhichKey with an empty prefix -- called when the leader
    // key is pressed in Normal mode (see the char-dispatch loop).
    /**
     * @brief Enters Mode::WhichKey with an empty prefix, opening the which-key overlay.
     */
    void TriggerWhichKey();
    /**
     * @brief Returns the which-key overlay's currently typed prefix.
     * @return The current prefix text.
     */
    const std::string &WhichKeyPrefix() const { return whichkey_prefix_; }
    // Bindings whose sequence starts with the current prefix, each paired
    // with the sequence's remainder (what's still left to type) -- the raw
    // leaf list HandleWhichKeyInput's exact-match/dead-end checks use.
    /**
     * @brief Returns every registered which-key binding whose sequence starts with the current prefix, paired with its remaining text.
     * @return The matching sequence/remainder pairs.
     */
    std::vector<std::pair<std::string, std::string>> WhichKeyMatches() const;
    // mep.leader_group(prefix, label[, icon[, icon_hl]]): names a group of bindings that
    // share `prefix` (e.g. "o" -> "org") so DrawWhichKeyOverlay can show
    // one collapsed, icon-decorated "icon  o  org" row instead of every leaf under it spelled
    // out in full -- real which-key.nvim requires the same explicit
    // per-group naming (there's no reliable way to auto-derive "org" from
    // a mix of "Org: ..."/"Org-roam: ..." descriptions in general).
    /**
     * @brief Names a group of which-key bindings sharing a prefix, so the overlay can show one collapsed row for them.
     * @param prefix The shared key sequence prefix.
     * @param label The group's display label.
     * @param icon Optional Nerd Font codepoint shown before the key.
     * @param icon_hl Optional highlight group used to color the icon.
     */
    void RegisterWhichKeyGroup(const std::string &prefix, const std::string &label, int icon = 0,
                               const std::string &icon_hl = "") {
        whichkey_groups_[NormalizeWhichKeySequence(prefix)] = {label, icon, icon_hl};
    }
    // Leader sequences are stored one byte per key. Enter is the one
    // non-printable key HandleWhichKeyInput accepts (so a binding like
    // <leader>a<CR> can exist); it's kept as a literal '\r' internally,
    // while Lua callers spell it "<CR>" (also "<cr>", "<Return>",
    // "<Enter>") the way vim does. These two convert between the spellings.
    /**
     * @brief Converts a Lua-facing leader sequence ("a<CR>") to the internal one-byte-per-key form ("a\r").
     * @param seq The sequence as written in mep.leader_map/mep.leader_group.
     * @return The normalized sequence.
     */
    static std::string NormalizeWhichKeySequence(const std::string &seq);
    /**
     * @brief Converts an internal leader sequence back to its display form, spelling Enter as "<CR>".
     * @param seq A sequence (or sequence suffix/prefix) in the internal form.
     * @return The human-readable form.
     */
    static std::string WhichKeySequenceDisplay(const std::string &seq);
    // What DrawWhichKeyOverlay actually lists: WhichKeyMatches() bucketed
    // by their next character, collapsed to one labeled row per explicitly
    // registered group. This also lets a single two-key command (e.g. yy)
    // retain a useful named hierarchy. Unnamed buckets fall through to
    // listing their leaf/leaves exactly as before.
    /**
     * @brief Buckets the current which-key matches by their next character, collapsing explicitly labeled buckets into a single row.
     * @return The display rows to render in the which-key overlay.
     */
    std::vector<WhichKeyDisplayEntry> WhichKeyDisplayEntries() const;
    // Every registered leader-sequence binding, unfiltered by any typed
    // prefix -- the leader-sequence half of the keybinding-introspection
    // picker (mep.leader_bindings(), NVIM_PARITY_PLAN.md Phase 25), the
    // other half being AllMappingDescriptions() (above) for plain
    // mep.map() bindings.
    /**
     * @brief Returns every registered leader-sequence binding, unfiltered by any typed prefix.
     * @return All which-key bindings.
     */
    const std::vector<WhichKeyBinding> &AllWhichKeyBindings() const { return whichkey_bindings_; }

    // --- Dashboard/scratch/zen (NVIM_PARITY_PLAN.md Part III Phase 12) ---
    // True exactly when the dashboard should render: single project whose
    // every workspace (the bootstrap one plus any auto-adopted git
    // worktrees) is one tab / one pane on an untouched buffer (empty,
    // unmodified, no filename), and no other buffer has been touched
    // either -- recomputed fresh each frame rather than cached, so it
    // disappears the instant any of that stops being true.
    bool ShouldShowDashboard() const;
    // The dashboard is still Normal mode, but its two action lines use a
    // virtual cursor so j/k cannot leave the actionable part of the view.
    int DashboardSelection() const { return dashboard_selection_; }
    void MoveDashboardSelection(int delta);
    void ActivateDashboardSelection();
    // Activates an action by its displayed single-letter dashboard shortcut.
    // Returns false when `shortcut` is not a dashboard action.
    bool ActivateDashboardShortcut(char shortcut);
    // Finds the existing scratch buffer if one exists in this session,
    // otherwise creates one; switches the current pane to it either way.
    void OpenScratchBuffer();
    void ToggleZenMode() { zen_mode_ = !zen_mode_; }
    // The top File/Edit/Window/Help bar, hidden by default and summoned
    // by tapping mod1 (Alt) on its own -- the same gesture Windows/GTK
    // apps use for a hidden menu bar. Unlike zen mode this is only that
    // one row: the tab bar, sidebars and status line stay put, and the
    // pane area simply grows into the freed pixels (main.cpp's
    // menu_bar_height). Also reachable from Lua as mep.menubar_toggle()/
    // mep.menubar_visible()/mep.menubar_set_visible(on), so a config that
    // wants the bar up all the time can just say so in init.lua.
    bool IsMenuBarVisible() const { return menu_bar_visible_; }
    // The tab bar under it and the status line at the foot, each shown by
    // default and hidden on request (<leader>ub / <leader>us,
    // mep.tabbar_toggle() / mep.statusbar_toggle()); zen mode hides both
    // whatever these say. The pane area grows into what they free.
    bool IsTabBarVisible() const { return tab_bar_visible_; }
    void SetTabBarVisible(bool visible) { tab_bar_visible_ = visible; }
    bool IsStatusBarVisible() const { return status_bar_visible_; }
    void SetStatusBarVisible(bool visible) { status_bar_visible_ = visible; }
    // The per-pane header strip above every pane's buffer (filename /
    // breadcrumb / buffer tabs / split+close buttons, main.cpp's DrawPane),
    // shown by default; mod1+t / :MepPaneBar / mep.panebar_toggle() hide it
    // for all panes at once and each pane's content grows into the space.
    bool IsPaneBarVisible() const { return pane_bar_visible_; }
    void SetPaneBarVisible(bool visible) { pane_bar_visible_ = visible; }
    void ToggleMenuBar() { SetMenuBarVisible(!menu_bar_visible_); }
    // The whole "border" at once -- menu bar, tab bar and status line
    // (mod1+b in Normal mode, mep.border_toggle()). Hides all three if any
    // is showing, otherwise shows all three.
    void ToggleBorder() {
        bool show = !menu_bar_visible_ && !tab_bar_visible_ && !status_bar_visible_;
        SetMenuBarVisible(show);
        SetTabBarVisible(show);
        SetStatusBarVisible(show);
    }
    void SetMenuBarVisible(bool visible);
    // Whether a *bare* mod1 tap (ConsumeMod1Tap) toggles the menu bar. Off
    // by default: a stray Alt press flipping the bar is more annoying than
    // the gesture is useful, so the toggle lives on an explicit binding
    // instead (<leader>m / :Menu, kBuiltinMenubarBindings in main.cpp).
    // Call mep.menubar_tap_toggle_set(true) from Lua to restore the old
    // GTK/Windows-style gesture; mep.menubar_tap_toggle_enabled() reads it.
    bool MenuBarTapToggleEnabled() const { return menu_bar_tap_toggle_; }
    void SetMenuBarTapToggle(bool on) { menu_bar_tap_toggle_ = on; }
    // The two physical keys mod1 currently maps to (both Alts by
    // default). False if mod1_ has no key pair, in which case neither
    // output is written.
    bool Mod1KeyPair(gfx::Key *left, gfx::Key *right) const;
    /**
     * @brief Returns the display name of whichever modifier is currently mod1 ("Alt", "Ctrl", "Shift" or "Super").
     * @return The modifier's name, capitalised for display.
     */
    std::string Mod1Name() const;
    // Polled once per frame (main.cpp's input step, before anything else
    // looks at mod1) to recognise a *bare* mod1 tap: mod1 pressed and
    // released with nothing else in between. Returns true on the frame
    // that completes one. See the implementation for what disqualifies a
    // press from counting.
    bool ConsumeMod1Tap();
    // Switches SheetSession::active_sheet by one, wrapping around at
    // either end (Ctrl-PageDown/Ctrl-PageUp -- Excel's own convention for
    // this) -- undo/redo stay per-workbook, not per-sheet, so this doesn't
    // touch undo_stack/redo_stack at all, just re-clamps the cursor into
    // the newly-active sheet's used range via the same helper Undo/
    // RedoSheet's own post-swap clamp uses. Public (unlike Push/Undo/
    // RedoSheet just above private:) so mep.sheet_next/prev (lua_env.cpp)
    // and the :MepNextSheet/:MepPrevSheet ex-commands can call it.
    void NextSheet();
    void PrevSheet();
    bool IsZenMode() const { return zen_mode_; }
    bool IsSttRecording() const { return stt_recording_; }
    void SetSttRecording(bool v) { stt_recording_ = v; }

    // Pane zoom (<leader>zz): non-destructively renders just the active
    // pane full-screen in place of the whole split tree -- unlike :only,
    // the other panes' SplitNode structure is untouched, so toggling back
    // restores the exact layout. Stores the zoomed pane's id rather than a
    // plain bool so switching tabs/panes away from it "pauses" the zoom
    // (ZoomedPaneId() no longer matches ActivePaneId(), main.cpp's
    // DrawEditor falls back to the normal tree) without needing to be told
    // about every navigation command; switching back re-applies it.
    // Re-toggling while a *different* pane is now active zooms that one
    // instead of unzooming the stale target.
    // Alt+M: maximizes the active pane within the split tree -- every split
    // on its path from the root gives it all the room, squeezing every
    // other pane to kMinPaneShare (the floor manual resizing stops at),
    // unlike <leader>zz's TogglePaneZoom, which hides them -- or, pressed
    // again in the maximized pane, restores the layout saved when it was
    // first maximized (Tab::maximize_saved_shares). Pressed in a different
    // pane while one is maximized, maximizes that one instead, keeping the
    // original saved layout for the eventual restore.
    void TogglePaneMaximize();
    // mod1+Shift+s: hides every sidebar at once -- each sidebar pane in
    // every tab (IsNavigatorPaneBuffer: the file tree, git, Structure,
    // Tests, Buffers, ...) via Pane::hidden, plus any docked sidebar --
    // and the next call shows them all again where they were. A tab made
    // only of sidebar panes keeps them (something has to be on screen).
    // Returns false when there was nothing to hide.
    bool ToggleAllSidebars();
    bool SidebarsHidden() const { return sidebars_hidden_; }
    // Called once a frame before layout: focusing a hidden pane (reopening
    // that sidebar by its own command, mep.pane_focus_buffer, ...) shows
    // it again in place rather than leaving the cursor somewhere unseen.
    void RevealActivePaneIfHidden();
    bool IsPaneMaximized() const;
    void TogglePaneZoom() { zoomed_pane_id_ = (zoomed_pane_id_ == ActivePaneId()) ? -1 : ActivePaneId(); }
    int ZoomedPaneId() const { return zoomed_pane_id_; }

    // --- Hints (NVIM_PARITY_PLAN.md Part III Phase 13) ---
    // Enters Mode::HintChar, awaiting the character to search for.
    void BeginHints();
    bool IsHintActive() const { return mode_ == Mode::HintChar || mode_ == Mode::HintLabel; }
    const std::vector<HintMatch> &HintMatches() const { return hint_matches_; }
    const std::string &HintTyped() const { return hint_typed_; }

    // --- Quick jump (TODO.org "quickjump capability") ---
    // Enters Mode::QuickJump (bound to `s` by kBuiltinQuickJump, main.cpp;
    // mep.quick_jump() from Lua). The user types a query; every match in
    // the current pane's visible rows gets a one-key label, typing that
    // key jumps there. See the implementation's own comment in editor.cpp.
    void BeginQuickJump();
    bool IsQuickJumpActive() const { return mode_ == Mode::QuickJump; }
    // The current matches across every visible text pane (active pane
    // first, nearest-to-cursor within it; `label` is empty for
    // a match that didn't get one) and the query typed so far, for
    // DrawPane's dim/highlight/label pass and the command line's prompt.
    const std::vector<QuickJumpMatch> &QuickJumpMatches() const { return quickjump_matches_; }
    const std::string &QuickJumpQuery() const { return quickjump_query_; }
    // Scripting surface (mep.quick_jump(query) / mep.quick_jump_pick, lua_env.cpp):
    // feed characters exactly as if typed (a label picks, anything else
    // narrows; stops once a jump ends the mode), or pick a label directly.
    void QuickJumpFeed(const std::string &text);
    bool QuickJumpPick(const std::string &label);

    // Whether the user's configured mod1 modifier (mod1_/mep.set_mod1,
    // see its own comment near HandleMod1Shortcuts) is currently held --
    // public (unlike mod1_/ModKey themselves) so main.cpp's own
    // mod1+f-triggered hint system (HINT_SYSTEM.md, distinct from the
    // buffer-text hints just above) can gate on the exact same modifier
    // every mep.map_mod1 binding already does, without duplicating
    // mod1_'s own Alt/Control/Shift/Super switch here.
    bool IsMod1Down() const;

    // --- Window tiling-manager layer (NVIM_PARITY_PLAN.md Part III Phase 14) ---
    // Directional focus already existed pre-Phase-14 (NavigatePaneDirection,
    // bound as mep.nav_pane) -- nothing new needed there.
    //
    // Per-pane buffer tabs: opens `path` as a new tab within the *current*
    // pane (find-or-create the buffer, insert after the current tab).
    void PaneOpenBufferInTab(const std::string &path);
    /**
     * @brief Adds an already-open buffer as a new buffer tab in the focused pane, right after the active tab, and switches to it.
     * @param buffer_id The buffer to show; out-of-range ids are ignored.
     */
    void PaneOpenBufferIdInTab(int buffer_id);
    void PaneNextBufferTab();
    void PanePrevBufferTab();
    // Reorders the focused pane's own tab strip: moves the ACTIVE buffer
    // tab `delta` places along it (wrapping at both ends) and leaves that
    // same buffer active, so mod1+Ctrl+Tab / mod1+Ctrl+Shift+Tab are to
    // PaneNextBufferTab/PanePrevBufferTab what mod1+Ctrl+hjkl is to
    // mod1+hjkl -- move the thing I'm looking at, don't move me.
    // Distinct from PaneMoveBufferTabToNeighbor, which moves the buffer
    // out to a different *pane*. Exposed to Lua as mep.pane_reorder_buffer.
    void MovePaneBufferTab(int delta);
    // Click-to-switch (same reasoning as GoToTab): jumps directly to buffer
    // tab `index` in the current pane, unlike PaneNextBufferTab/
    // PanePrevBufferTab's relative stepping -- DrawPane's own per-pane
    // buffer-tab strip calls this for an immediate response. Only ever
    // registered as a click handler while that pane is the active one (see
    // DrawPane), so CurPane() always resolves back to the same pane the
    // click was drawn on.
    void GoToPaneBufferTab(int index);
    // Removes the current pane's active buffer tab; closes the pane itself
    // (existing ClosePane()) once its last tab is removed.
    void PaneCloseBufferTab();
    // The pane header's own close 'x' (DrawPane, main.cpp): removes the
    // current pane's active buffer tab exactly like PaneCloseBufferTab
    // (closing the pane once its last tab goes), THEN soft-deletes that
    // buffer out of every other pane still showing it (BufferDeleteById,
    // the `:bd` machinery) -- so the click both closes the tab and drops
    // the buffer from buffer_list/bnext/bprev, rather than leaving it
    // lingering as a hidden buffer the way PaneCloseBufferTab alone does.
    // Refuses (E37 in the status line, nothing changes) when the buffer
    // has unsaved changes, same guard as :bd without '!'. On the very
    // last window ClosePane can't remove the pane, so the pane instead
    // ends up showing BufferDeleteById's fallback buffer.
    void PaneCloseBufferTabAndDelete();
    // Moves the current pane's active buffer tab to the nearest pane in
    // `direction` (reuses NavigatePaneDirection's neighbor search); a no-op
    // if there's no pane that way. When a sidebar is focused instead of a
    // pane (Mode::Sidebar), the same mod1+Ctrl+j/k keys move that sidebar
    // itself instead: swaps it with the one stacked above/below it in its
    // left/right dock (SwapSidebarInStack), leaving it focused so the
    // cursor travels with it -- the sidebar analogue of "move the thing
    // I'm looking at that way", the way ResizeActivePane's Mode::Sidebar
    // branch is the analogue for mod1+Shift+hjkl. Left/right (and anything
    // on a top/bottom dock) is a no-op there.
    void PaneMoveBufferTabToNeighbor(const std::string &direction);
    // Swaps the focused pane with its nearest neighbor in `direction`
    // (the same neighbor search mod1+hjkl navigates by): the two exchange
    // places in the layout, each taking over the other's slot and size,
    // and focus stays on the pane that moved -- so mod1+Ctrl+Shift+j
    // sends the pane you are in below the one that was under it, cursor
    // and all, and pressing it again keeps going. A no-op when there is
    // no pane that way, or while a sidebar (not a pane) has focus.
    // Exposed to Lua as mep.swap_pane. Compare PaneMoveBufferTabToNeighbor
    // (mod1+Ctrl+hjkl), which moves one BUFFER into an existing pane and
    // leaves the panes themselves where they are.
    void SwapPaneDirection(const std::string &direction);
    std::vector<int> CurrentPaneBufferTabs() const { return CurPane().buffer_tabs; }
    int CurrentPaneBufferTabIndex() const { return CurPane().buffer_tab_index; }

    // --- Completion engine (NVIM_PARITY_PLAN.md Part V Phase 22) ---
    // Genuinely new UI (mep had no completion infra to plug sources into):
    // a passive popup that coexists with Insert mode rather than stealing
    // it -- HandleInsertInput intercepts only Ctrl-N/Ctrl-P/Tab/Enter/
    // Escape while it's open; every other key (including ordinary typing)
    // still reaches normal insert handling, and re-triggers
    // UpdateCompletionPopup() afterward so the list stays live as you type
    // (the plan's "debounced auto-trigger" -- recomputed once per
    // keystroke against a single buffer is cheap enough that no separate
    // timer/thread was needed to keep it feeling instant).
    // mep.set_completion_source(fn): fn(prefix) -> array of candidate
    // items, called after each insert-mode edit with the word prefix
    // immediately before the cursor (empty string closes the popup unless
    // it's a dot-trigger, see UpdateCompletionPopup). Each item is either
    // a plain string (kind/detail/doc left blank, for backward
    // compatibility with a custom source that predates this) or a table
    // {text=, kind=, detail=, doc=} -- kind is a short source tag ("lsp",
    // "file", "snippet", "buffer") shown as a badge in the popup; detail/
    // doc (LSP CompletionItem.detail/.documentation, usually a type
    // signature and a docstring) drive the side info panel next to it.
    void SetCompletionSourceRef(int lua_ref) { completion_source_ref_ = lua_ref; }
    bool IsCompletionOpen() const { return completion_open_; }
    const std::vector<CompletionCandidate> &CompletionItems() const { return completion_items_; }
    int CompletionSelected() const { return completion_selected_; }
    // mep.set_completion_accept_hook(fn): fn(text) called (Phase 23
    // LSP-snippet gap) right after AcceptCompletion splices `text` into the
    // buffer verbatim, with the cursor already left at the end of it (so the
    // hook can read mep.cursor()/mep.get_line() itself to find the span it
    // just wrote). A Lua-side hook can look `text` up against whatever
    // per-item metadata it cached (e.g. an LSP CompletionItem's
    // insertTextFormat) and, if it turns out to have been a Snippet-format
    // item, delete that raw span and re-expand it through
    // mep.snippet_expand's own tabstop engine instead of leaving literal
    // `$1`-style placeholder syntax sitting in the buffer. A no-op (word
    // stays as plain inserted text) for every other completion source,
    // which never sets this hook up to care.
    void SetCompletionAcceptHookRef(int lua_ref) { completion_accept_hook_ref_ = lua_ref; }
    // mep.set_completion_resolve_hook(fn): fn(text) -> {detail=, doc=} or
    // nil. Most LSP items arrive from textDocument/completion nearly
    // empty (pyright, e.g., sends label/kind/sortText/data only) -- detail/
    // documentation are usually filled in lazily via a follow-up
    // completionItem/resolve request. DrawCompletionDetailPanel (main.cpp)
    // calls this once per frame it's drawing the panel for a given item
    // that had no detail/doc in CompletionItems()' own snapshot; a Lua
    // hook can kick off (or check on) that async resolve itself and
    // return nil until the response lands, same "poll every frame, cheap
    // since it's only ever the one selected item" shape as
    // Editor::MaybeDismissHover.
    void SetCompletionResolveHookRef(int lua_ref) { completion_resolve_hook_ref_ = lua_ref; }
    // Calls the resolve hook (if set) for `text`; returns false (detail/
    // doc untouched) if there's no hook or it returned nil this frame.
    bool CompletionResolveInfo(const std::string &text, std::string *detail, std::string *doc) const;
    // mep.set_insert_tab_hook(fn): fn(shift) -> bool, asked on every
    // Insert-mode Tab/Shift-Tab press that the completion popup doesn't
    // already claim (see HandleInsertInput) -- Phase 23's tabstop-cycling
    // gap: previously Tab/Shift-Tab had no editor-wide binding at all
    // (only the explicit :MepSnippetNext/:MepSnippetPrev commands), so a
    // snippet mid-expansion couldn't be advanced with the key every other
    // snippet-capable editor uses. Returning true tells HandleInsertInput
    // the key was consumed (kBuiltinSnippetsParts' hook jumps the tabstop and
    // returns true only while mep_snippet_state is active); returning
    // false leaves Tab a no-op, same as before this hook existed, since
    // Insert mode has no other built-in Tab behavior to fall back to.
    void SetInsertTabHookRef(int lua_ref) { insert_tab_hook_ref_ = lua_ref; }
    // mep.set_completion_keyword_triggers(filetype, words): statement-
    // leading keywords after which UpdateCompletionPopup queries the
    // source no matter how little has been typed -- `import <here>` and
    // `from os import <here>` want the module/member list with an empty
    // prefix, where the ordinary 2+-character rule would never fire.
    // Matched against the *first word of the cursor's line* rather than
    // the token immediately before the cursor, which is what the Python
    // server's own context detection does too (BuildContext,
    // python_lsp.cpp): one rule then covers `import <here>`, `import o`,
    // `import os, sy` and `from os.path import jo` alike.
    //
    // Per filetype, and empty for a filetype nothing registered, so this
    // never loosens the trigger rule for a language whose server has no
    // such statement form. The list lives in Lua (kBuiltinCompletion) so
    // init.lua can extend it; nothing here hardcodes a language.
    void SetCompletionKeywordTriggers(const std::string &filetype, std::vector<std::string> words);
    // mep.completion_invalidate(): forget UpdateCompletionPopup's
    // "already queried this prefix" throttle, so the next frame asks the
    // source again at an unchanged cursor. What an async completion
    // source calls when a response finally lands (kBuiltinCompletion's
    // textDocument/completion handler): the throttle exists to stop a
    // per-frame rescan, but it also meant a response arriving after the
    // keystroke that requested it was only ever merged in on the *next*
    // keystroke -- so a list with no local candidates to show in the
    // meantime (a bare `np.`, or `import `) never appeared at all.
    void InvalidateCompletionQuery();

    // --- Inline suggestion / "ghost text" (Copilot, kBuiltinCopilot) ---
    // A whole multi-line completion shown *in place*, dimmed, as if it
    // were already typed -- distinct from the completion popup above,
    // which is a list of short candidate words in a bordered box. The two
    // coexist: the popup owns Tab whenever it's open (unchanged), and the
    // ghost only claims Tab on the frames it isn't.
    //
    // The suggestion is anchored to the exact (row, col) it was requested
    // for. Anything that moves the cursor off that spot -- typing,
    // arrowing, leaving Insert -- makes InlineSuggestionVisible() false
    // without any Lua-side bookkeeping, so a stale suggestion from an
    // in-flight request that landed two keystrokes late can never be
    // drawn against text it wasn't computed from, and can never be
    // accepted into the wrong place.
    //
    // `text` is what remains to be inserted at the anchor (the Lua side
    // has already trimmed whatever prefix of the LSP item's insertText
    // the user had typed by then -- see mep_copilot_ghost_for in
    // kBuiltinCopilot); embedded '\n' are real line breaks.
    void SetInlineSuggestion(const std::string &text, int row, int col);
    void ClearInlineSuggestion();
    const std::string &InlineSuggestionText() const { return inline_suggestion_; }
    // True only when there's a suggestion, the buffer/cursor still sit
    // exactly where it was requested, and Insert mode is active.
    bool InlineSuggestionVisible() const;
    // Splices the whole suggestion in at the cursor (one undo step),
    // leaving the cursor at its end; no-op unless InlineSuggestionVisible().
    // Returns true if something was inserted.
    bool AcceptInlineSuggestion();
    // Copilot's partial-accept: takes just the next word (or, for
    // `whole_line`, up to the first line break) of the suggestion and
    // keeps the rest showing, re-anchored at the new cursor. Returns the
    // number of UTF-16 code units accepted so far -- what the language
    // server's textDocument/didPartiallyAcceptCompletion wants as
    // `acceptedLength` -- or 0 if nothing was accepted.
    int AcceptInlineSuggestionPartial(bool whole_line);
    // mep.set_inline_suggestion_accept_hook(fn): fn(accepted_length) once
    // per accept, after the text has landed. accepted_length is 0 for a
    // full accept and the UTF-16 prefix length for a partial one, which
    // is exactly the split kBuiltinCopilot needs to pick between the
    // server's didAcceptCompletionItem command and its
    // didPartiallyAcceptCompletion notification.
    void SetInlineSuggestionAcceptHookRef(int lua_ref) { inline_suggestion_accept_hook_ref_ = lua_ref; }

    // mep.buffer_set_on_enter(buffer_id, fn): fn() called instead of
    // whatever bare Enter/KP_Enter already does in Normal mode -- nothing,
    // today; unlike Insert mode's CR this editor has never bound Normal
    // mode's own Enter to a motion the way real Vim's "+"/CR is, so
    // intercepting it here doesn't take anything away -- whenever the
    // active pane's buffer is `buffer_id`. One callback per buffer (a
    // re-registration replaces it) -- kBuiltinFileTree's sidebar tree and
    // its oil-style directory buffers each claim Enter at the same time as
    // kBuiltinStructure's split pane. kBuiltinStructure's structure-split pane (main.cpp) is the first
    // caller -- lets <CR> jump to the entry under the cursor there the
    // same way ActivateSidebarLine already does for the full-sidebar
    // version (HandleSidebarInput), instead of requiring :MepStructureSplit
    // to be re-run from inside the pane.
    void SetBufferOnEnter(int buffer_id, int lua_ref) { SetBufferHookRef(&enter_hook_refs_, buffer_id, lua_ref); }

    // mep.buffer_set_on_write(buffer_id, fn): fn() called by SaveBuffer
    // instead of writing `buffer_id`'s lines to disk -- lets a Lua-managed
    // buffer whose content isn't really file text (kBuiltinFileTree's
    // editable tree view is the first caller: its lines are a directory
    // listing, `:w` diffs them against the last snapshot and applies
    // fs_rename/fs_delete/fs_mkdir/fs_create_file) claim `:w`/`:wq`/`ZZ`
    // with no real save to fall back to. Returning false rejects the save
    // and keeps the buffer modified. A successful hook clears the modified
    // flag and advances the save epoch.
    // One callback per buffer, same as SetBufferOnEnter above.
    void SetBufferOnWrite(int buffer_id, int lua_ref) { SetBufferHookRef(&write_hook_refs_, buffer_id, lua_ref); }

    // mep.buffer_set_on_image_toggle(buffer_id, fn): fn() called instead of
    // Normal mode's builtin 'I' (insert at first non-blank) whenever the
    // active pane's buffer is `buffer_id` -- lets a Lua-managed buffer claim
    // Shift+I for its own purpose (kBuiltinFileTree's file tree is the first
    // caller: toggling into an image-viewer pane for the tree's root
    // directory) without shadowing 'I' anywhere else. One callback per
    // buffer, same as SetBufferOnEnter/SetBufferOnWrite above.
    void SetBufferOnImageToggle(int buffer_id, int lua_ref) {
        SetBufferHookRef(&image_toggle_hook_refs_, buffer_id, lua_ref);
    }

    // mep.buffer_set_on_key(buffer_id, fn): fn(key) is offered each plain
    // Normal-mode keypress (one ASCII character) while the active pane's
    // buffer is `buffer_id` and nothing (operator, count, g/z/[ prefix,
    // register) is pending; a truthy return swallows the key, otherwise the
    // builtin command runs as usual. The leader key is always checked
    // first so whichkey still works. kBuiltinFileTree's sidebar tree is the
    // first caller: single-key a/r/d/... file operations, and swallowing
    // every editing key so the tree's text can't be modified in place (the
    // oil-style editable directory view is a separate buffer). A bare
    // Normal-mode Escape is offered too, as "\x1b" (return false to keep
    // its usual meaning). lua_ref 0 clears it. One callback per buffer,
    // same as SetBufferOnEnter above.
    void SetBufferOnKey(int buffer_id, int lua_ref) { SetBufferHookRef(&key_hook_refs_, buffer_id, lua_ref); }

    // mep.set_on_directory_open(fn): fn(path) called by LoadFile whenever
    // the path it was asked to open (":e"/"mep.open", either one -- both
    // funnel through LoadFile) turns out to be a directory, instead of the
    // usual "file doesn't exist yet" empty-buffer fallback. Unlike the
    // buffer-scoped hooks above, this fires before any buffer/pane exists
    // for the path, so it's a single global slot (same shape as
    // SetInsertTabHookRef) rather than buffer-scoped -- kBuiltinFileTree's
    // mep.tree_open_in_pane is the first (and, so far, only) caller.
    void SetDirectoryOpenHookRef(int lua_ref) { directory_open_hook_ref_ = lua_ref; }
    // mep.set_on_quit_unsaved(fn): fn(scope) where scope is "all" (:qa) or
    // "current" (:q). QuitAll/QuitCurrent hand off to it when they hit
    // unsaved buffers, so the save/discard popup replaces the bare E37.
    void SetQuitUnsavedHookRef(int lua_ref) { quit_unsaved_hook_ref_ = lua_ref; }
    // {buffer id, display name} for every IsUnsavedForQuit buffer -- backs
    // mep.unsaved_buffers(), the source list for the save/discard popup.
    std::vector<std::pair<int, std::string>> UnsavedBufferList() const;
    // Save buffer `id` to its own filename (mep.buffer_save). Returns false
    // (with an E32/E141 status) on an unnamed buffer or a write error, so
    // the popup can leave it in the list instead of silently dropping it.
    // `force` is SaveBuffer's own staleness override -- the quit popup
    // passes it only after telling the user the file changed on disk and
    // being told to overwrite anyway.
    bool SaveBufferById(int buffer_id, bool force = false);

    // --- Files that changed underneath their buffers ------------------------
    // The half of the no-filesystem-watcher problem (see DiskStamp) that
    // SaveBuffer's guard cannot solve on its own: the guard stops mep
    // *destroying* newer bytes, but a buffer still sits there showing text
    // the file no longer has, which is the "I pulled and the changes never
    // appeared" half of the same report. These let the git integration say
    // "the working tree just moved, re-read what you can" at the one moment
    // it knows that happened.

    /** @brief Re-reads any open PDF whose file was rewritten on disk and has held still since (`:set pdfautoreload`).
     *  Called once per frame (Editor::HandleInput); it stat()s the open PDFs' files a few times a second, and a
     *  file whose stamp has differed from the loaded one for kPdfAutoReloadSettleSec without changing further is
     *  decoded in place with every pane's page/scroll/zoom kept (ReloadPdfBuffer with keep_view) -- so a LaTeX
     *  document recompiled beside mep refreshes in the viewer on its own. A half-written file (the compiler
     *  still writing) only restarts the wait; a file that vanished is left alone until it is back.
     *  @param now The frame's clock in seconds (gfx::GetTime; a test passes its own). */
    void TickPdfAutoReload(double now);
    /** @brief The `:set pdfautoreload` option: whether open PDFs follow their files on disk (default on). */
    bool PdfAutoReload() const { return pdf_auto_reload_; }
    /** @brief Whether `buffer_id`'s file has been rewritten on disk since the buffer last read or wrote it.
     *  @param buffer_id The buffer to check.
     *  @return True only for a stamped, file-backed text buffer whose on-disk stamp now differs; false when
     *          unknown (never stamped, no filename, deleted, or a non-text buffer), so a caller never acts on a guess. */
    bool BufferChangedOnDisk(int buffer_id) const;

    /** @brief Whether this buffer's `lines` really are its file's bytes, i.e. a plain-text buffer.
     *  @param buffer_id The buffer to check.
     *  @return False for every buffer whose `lines` are a rendering of something else (terminal, image, PDF,
     *          CAD, 3D, presentation, spreadsheet, office, notebook, mepml present view, write-hook), for which
     *          both re-reading as text and stamping a file are meaningless. */
    bool BufferTextIsFileBytes(int buffer_id) const;

    /** @brief Re-reads one buffer's file from disk in place, keeping every pane's (clamped) cursor and its folds/marks.
     *  @param buffer_id The buffer to re-read.
     *  @param force Re-read even when the buffer has unsaved changes (they go to undo, recoverable with `u`).
     *  @return True when the file was read and the buffer replaced; false if the buffer is unsuitable
     *          (no filename, deleted, not plain text), unreadable, or modified without `force`. */
    bool ReloadBufferFromDisk(int buffer_id, bool force = false);

    /** @brief Re-reads every unmodified buffer under `root` whose file changed on disk -- what to call after a
     *         command that rewrites the working tree (`git pull`, `checkout`, `stash apply`, a reverted file).
     *  @param root Directory whose buffers to consider; a buffer outside it is left alone. Empty means every buffer.
     *  @param conflicts If non-null, receives the display name of each buffer that changed on disk but was NOT
     *         reloaded because it has unsaved edits -- the set the caller must tell the user about, since those
     *         are exactly the buffers whose next save would otherwise have been the data-loss case.
     *  @return How many buffers were reloaded. */
    int ReloadChangedBuffersUnder(const std::string &root, std::vector<std::string> *conflicts = nullptr);
    // mep.read_disk_lines(path): the on-disk contents of `path`, always read
    // fresh from the file -- unlike ReadLinesForPath/mep.read_lines, which
    // return an already-open buffer's live (unsaved) lines instead. The
    // save/discard popup diffs against this to mark which lines a buffer has
    // changed since it was last written.
    bool ReadDiskLines(const std::string &path, std::vector<std::string> *out) const;

    // --- Command-line completion (`:` command bar) -----------------------
    // Same Tab/Ctrl-N/Ctrl-P/Enter/Escape shape as the Insert-mode popup
    // above, reusing PickerItem and (in main.cpp) DrawCompletionPopup, but
    // driven from HandleCommandInput rather than HandleInsertInput and
    // sourced from built-in/Lua command names or filesystem paths instead
    // of a Lua completion-source callback.
    bool IsCmdlineCompletionOpen() const { return cmdline_completion_open_; }
    const std::vector<PickerItem> &CmdlineCompletionItems() const { return cmdline_completion_items_; }
    int CmdlineCompletionSelected() const { return cmdline_completion_selected_; }

    // Rebuilds the active tab's *entire* split tree into one of a few
    // one-shot automatic layouts, over whatever panes currently exist
    // (existing pane ids/buffers/cursors are preserved, just re-parented):
    // "master-left"/"master-right"/"master-top"/"master-bottom" (one big
    // pane + an equal-share stack of the rest), "grid" (near-square rows x
    // cols), "grid-h"/"grid-v" (one row / one column of equal shares), or
    // "spiral" (each pane takes half of what's left, alternating axis --
    // the classic dwm/i3 fibonacci layout). Unknown `kind` is a no-op.
    void ApplyLayout(const std::string &kind);

    // --- Statusline widget hook (Part II Phase 11) ---
    // `ref` is called with no args each frame and expected to return an
    // array of {text=, hl=} segments (LuaEnv::CallRefForWidgets); main.cpp
    // falls back to its built-in status line format when this is 0/unset.
    void SetStatuslineRef(int ref) { statusline_ref_ = ref; }
    int StatuslineRef() const { return statusline_ref_; }

    // --- Active-todo status-bar widget (kBuiltinActivityBar) ---
    // What the bottom bar's todo chip shows: the clocked-in todo's title
    // and a live elapsed timer (main.cpp computes it from `start_epoch`
    // each frame), or "[No active TODO]" when nothing is set. Pushed from
    // Lua (mep.active_todo_set) whenever the Todo sidebar's clock state
    // is re-derived from TODO.org, never scanned from here.
    void SetActiveTodo(const std::string &text, long long start_epoch) {
        active_todo_ = true;
        active_todo_text_ = text;
        active_todo_start_epoch_ = start_epoch;
    }
    void ClearActiveTodo() {
        active_todo_ = false;
        active_todo_text_.clear();
        active_todo_start_epoch_ = 0;
    }
    bool HasActiveTodo() const { return active_todo_; }
    const std::string &ActiveTodoText() const { return active_todo_text_; }
    long long ActiveTodoStartEpoch() const { return active_todo_start_epoch_; }

    // --- Pomodoro status-bar widget ---
    // A plain work/break countdown chip, docked just left of the Todo
    // chip (main.cpp's DrawEditor). Unlike the Todo chip this needs no
    // Lua interop (nothing outside main.cpp's own click handler and
    // per-frame rollover check touches it), so it's plain C++ state.
    enum class PomodoroPhase { Idle, Work, Break };

    void PomodoroTogglePause() {
        long long now = static_cast<long long>(std::time(nullptr));
        if (pomodoro_phase_ == PomodoroPhase::Idle) {
            pomodoro_phase_ = PomodoroPhase::Work;
            pomodoro_running_ = true;
            pomodoro_end_epoch_ = now + pomodoro_work_secs_;
        } else if (pomodoro_running_) {
            pomodoro_remaining_secs_ = std::max<long long>(0, pomodoro_end_epoch_ - now);
            pomodoro_running_ = false;
        } else {
            pomodoro_end_epoch_ = now + pomodoro_remaining_secs_;
            pomodoro_running_ = true;
        }
    }
    // Advances Work<->Break once the current phase's countdown reaches
    // zero. Called once per frame from DrawEditor, right before the chip
    // reads phase/seconds-left, so there's no separate ticking callback.
    void PomodoroCheckRollover() {
        if (!pomodoro_running_) return;
        long long now = static_cast<long long>(std::time(nullptr));
        if (now < pomodoro_end_epoch_) return;
        bool was_work = pomodoro_phase_ == PomodoroPhase::Work;
        pomodoro_phase_ = was_work ? PomodoroPhase::Break : PomodoroPhase::Work;
        pomodoro_end_epoch_ = now + (was_work ? pomodoro_break_secs_ : pomodoro_work_secs_);
        Notify(was_work ? "Pomodoro: break time" : "Pomodoro: back to work", NotifyLevel::Info);
    }
    PomodoroPhase PomodoroCurrentPhase() const { return pomodoro_phase_; }
    bool PomodoroRunning() const { return pomodoro_running_; }
    long long PomodoroSecondsLeft() const {
        if (pomodoro_phase_ == PomodoroPhase::Idle) return pomodoro_work_secs_;
        if (!pomodoro_running_) return pomodoro_remaining_secs_;
        long long now = static_cast<long long>(std::time(nullptr));
        return std::max<long long>(0, pomodoro_end_epoch_ - now);
    }

    // --- Direnv status-bar widget (kBuiltinDirenv) ---
    // Whether the active project's direnv-exported environment is
    // currently applied to this process. Same shape as the active-todo
    // chip above: Lua owns all the real logic (running `direnv export
    // json`, mep.setenv-ing the results, reverting them on toggle-off),
    // this is just the flag its bottom-bar chip reads and the click
    // handler flips indirectly via mep.direnv_toggle().
    void SetDirenvActive(bool active) { direnv_active_ = active; }
    bool DirenvActive() const { return direnv_active_; }
    // Whether a `direnv export` for the active project is in flight (the
    // first one for a flake builds it: minutes). Notebook runs wait for it
    // rather than starting a kernel from mep's own PATH -- which, for a
    // project whose R or Python only exists inside its flake, has no such
    // kernel at all, or has a system one without the project's packages.
    // Clearing it re-checks which kernels exist and starts what waited.
    void SetDirenvPending(bool pending);
    bool DirenvPending() const { return direnv_pending_; }

    // --- Winbar breadcrumb click hook (Part II Phase 11 click-dispatch gap) ---
    // The per-pane header (main.cpp's DrawPane) renders the active buffer's
    // path as clickable breadcrumb segments -- this is mep's winbar
    // equivalent, just not (yet) a separate Lua-configurable widget row.
    // `ref`, if set, is called with the clicked directory segment's path
    // (e.g. "src" or "src/lua") on click; main.cpp's default handler (mep.
    // winbar_navigate, kBuiltinPickerSources) opens a file picker scoped to
    // that directory. 0/unset means breadcrumb segments render but clicks
    // on them do nothing.
    void SetWinbarClickRef(int ref) { winbar_click_ref_ = ref; }
    int WinbarClickRef() const { return winbar_click_ref_; }

    // Click-to-switch (Phase 11 click-dispatch gap): jump directly to tab
    // `index` (clamped into range), unlike TabNext/TabPrevious's relative
    // stepping -- public (unlike those two, invoked only via ex-commands
    // through RunCommand) because DrawTabBar's click handler calls it
    // directly for an immediate response, the same reasoning as
    // ToggleFoldAtRow below.
    void GoToTab(int index);

    // Same reasoning as GoToTab above: public because DrawTabBar's '+'/'x'
    // buttons (and HandleTabShortcuts' Ctrl-T) call these directly, unlike
    // TabNext/TabPrevious which only ever run through ex-commands.
    void TabNew(const std::string &file_arg);
    /**
     * @brief Opens a new tab page (right after the active one) whose single pane shows an existing buffer, and focuses it.
     * @param buffer_id The buffer to show; out-of-range ids are ignored.
     */
    void TabNewWithBuffer(int buffer_id);
    void TabDelete();

    // --- Hover tooltip (NVIM_PARITY_PLAN.md Phase 3 gap, closed) ---
    // A small non-modal floating window anchored near the cursor -- unlike
    // Prompt/Confirm/Select/Preview above, this does *not* change `mode_`
    // or steal input (mirrors DrawCompletionPopup's "coexists with the
    // active mode" shape, Phase 22): it's just an overlay main.cpp draws
    // on top of whatever mode is active whenever IsHoverOpen() is true.
    // Auto-dismiss-on-move (the plan's literal wording): the cursor
    // position at the moment ShowHover() was called is snapshotted; the
    // very next HandleInput() call where the cursor no longer matches (or
    // Normal mode was left, or Escape was pressed) closes it. Checked once
    // per frame from the top of HandleInput() via MaybeDismissHover().
    // `sticky` marks a popup whose whole point is to stay up *while
    // typing*: the LSP parameter hint (mep.lsp_signature_help's
    // auto-trigger). The auto-dismiss rules above would kill one
    // instantly -- Insert mode is not Mode::Normal, and every keystroke
    // moves the cursor off the snapshotted anchor -- so a hint opened
    // mid-call used to live exactly one frame. A sticky popup instead
    // survives Insert mode and cursor movement; Escape still closes it,
    // so does leaving the Normal/Insert pair (a visual selection, the
    // command line, a picker: a hint anchored to a cursor nobody is
    // typing at is just clutter), and so does whoever opened it calling
    // mep.hover_close once the cursor leaves the argument list.
    // width=0 sizes to content; otherwise it is the requested column limit.
    // formatted_width is the budget used for the current text. Ownership of
    // reflow_ref transfers here; it is called when that available budget changes.
    void ShowHover(const std::string &title, const std::string &text, bool sticky = false,
                   const std::vector<PickerHlSpan> &spans = {}, int width = 0, int formatted_width = 0,
                   int reflow_ref = 0);
    void CloseHover();
    bool IsHoverOpen() const { return hover_open_; }
    bool IsHoverSticky() const { return hover_open_ && hover_sticky_; }
    const std::string &HoverTitle() const { return hover_title_; }
    const std::string &HoverText() const { return hover_text_; }
    int HoverWidth() const { return hover_width_; }  // 0 = size to content
    int HoverFormattedWidth() const { return hover_formatted_width_; }
    int HoverReflowRef() const { return hover_reflow_ref_; }
    const std::vector<PickerHlSpan> &HoverLineSpans(int row) const {
        static const std::vector<PickerHlSpan> empty;
        auto it = hover_spans_.find(row);
        return it == hover_spans_.end() ? empty : it->second;
    }

    // --- Hover focus (see Mode::HoverFocus's own comment) ---
    // No-op if hover isn't currently open.
    void EnterHoverFocus();
    int HoverFocusRow() const { return hover_focus_row_; }
    int HoverFocusCol() const { return hover_focus_col_; }
    int HoverFocusScroll() const { return hover_focus_scroll_; }
    void SetHoverVisibleRows(int rows);
    bool HoverFocusSelecting() const { return hover_focus_selecting_; }
    bool HoverFocusSelectLinewise() const { return hover_focus_select_linewise_; }
    int HoverFocusSelectAnchorRow() const { return hover_focus_select_anchor_row_; }
    int HoverFocusSelectAnchorCol() const { return hover_focus_select_anchor_col_; }

private:
    void JoinCollaboration(const std::string &url, const std::string &name);
    void LeaveCollaboration();
    void TickCollaboration();
    // Closes an open hover tooltip once the cursor has moved away from
    // where it was when ShowHover() opened it, or the mode is no longer
    // Normal, or Escape was just pressed. Called at the top of
    // HandleInput(), before dispatching to the active mode's handler.
    void MaybeDismissHover();
    void HandleNormalInput();
    // The per-character body of HandleNormalInput's own GetCharPressed()
    // drain loop, factored out so HandleNormalInput's bare-hjkl fast path
    // (see its own comment) can invoke the exact same leader-key/Lua-
    // mapping/ProcessNormalKey handling a queued character would have
    // gotten, without duplicating it.
    void HandleNormalChar(int cp, bool no_pending_state);
    void HandleInsertInput();
    void HandleVisualInput();
    void HandleCommandInput();
    // Shared by Mode::SearchForward/SearchBackward -- text editing is
    // identical to HandleCommandInput's, only what Enter does differs
    // (run a search instead of ExecuteCommandLine), so this is its own
    // small function rather than threading a "which mode" flag through
    // HandleCommandInput itself.
    void HandleSearchInput();
    void HandlePromptInput();
    void HandleConfirmInput();
    void HandleSelectInput();
    void HandlePreviewInput();
    void HandleOrgBlockSettingsInput();
    // Writes `value` for row `index` into the buffer (one PushUndo) and
    // rereads every row from the block afterwards, so the popup always
    // shows what the file now says.
    void OrgSettingsApply(int index, const std::string &value);
    // Applies `value` for row `index` WITHOUT persisting it and without
    // moving the row off what it still holds: the drop-down's live
    // preview, so moving the highlight over 20 colour schemes re-tints
    // the UI 20 times but writes settings.json none. Only the Settings
    // panel has anywhere to send this (the Lua callback's third
    // argument); for an org block there is nothing to preview into, so
    // it is a no-op there.
    void OrgSettingsPreview(int index, const std::string &value);
    // Opens the focused row's drop-down, highlighting whatever it
    // currently holds. A no-op on a row that isn't a list_popup one.
    void OrgSettingsListOpenAtFocus();
    // Closes the open drop-down. `commit` writes the highlighted choice
    // (or, with allow_custom and a filter matching nothing, the filter
    // text); otherwise the row keeps the value it had and a previewed
    // one is put back.
    void OrgSettingsListClose(bool commit);
    // Moves the open drop-down's highlight by `direction` over the
    // choices the filter leaves visible, previewing each as it lands.
    void OrgSettingsListStep(int direction);
    // Pulls the open drop-down's highlight onto the first visible choice
    // when the filter has just hidden the one it was on, and leaves it
    // alone when it has not -- so typing narrows the list without the
    // highlight jumping off a choice that is still there. Previews
    // wherever it lands. With nothing matching at all the highlight goes
    // to -1, which is the state allow_custom commits the filter from.
    void OrgSettingsListClampToFilter();
    // The choices the open drop-down's filter leaves visible, as indices
    // into the focused row's `choices`. The whole list when no filter has
    // been typed.
    std::vector<int> OrgSettingsListMatches() const;
    // Rebuilds org_settings_rows_ from the block the popup was opened
    // on, keeping the focused row. Closes the popup if the block is gone
    // (the buffer was edited underneath it).
    void OrgSettingsReload();
    void BeginMepmlBlockSettings(int fence_row);
    void MepmlSettingsReload();
    void MepmlSettingsApply(int index, const std::string &value);
    // Commits the staged value of the row being edited and returns to
    // row navigation. A no-op when nothing is being edited.
    void OrgSettingsCommitEdit();
    void HandleHoverFocusInput();
    void HandleSidebarInput();
    // Input while sidebar `id` shows its `?` key-binding view: j/k/gg/G/
    // arrows scroll it, Escape/?/q go back, everything else is swallowed
    // (so e.g. the git panel's `s` can't stage a file behind the help).
    void HandleSidebarHelpInput(int id, bool escape);
    void HandlePickerInput();
    void HandleRoamGraphInput();
    void HandleWhichKeyInput();
    void HandleHintCharInput();
    void HandleHintLabelInput();
    void HandleQuickJumpInput();
    void RecomputeQuickJumpMatches();
    void QuickJumpTo(const QuickJumpMatch &m);
    bool IsQuickJumpTextBuffer(int buffer_id) const;
    bool QuickJumpTypeChar(char c);  // true once the mode has ended (a jump happened)
    void HandleTerminalInput();
    TerminalSession *FindTerminal(int buffer_id);
    // Encodes one keypress as the bytes a real terminal would send for it
    // (arrows/Home/End/Delete/function keys as CSI or SS3 escape
    // sequences depending on term->ApplicationCursorKeys(), Ctrl+letter as
    // a C0 control code, everything else verbatim) and writes it to the
    // session's PTY. Split out of HandleTerminalInput so the Ctrl-\ Ctrl-N
    // exit chord (which must NOT forward its first half if the
    // second key turns out not to be Ctrl-N) can buffer one key before
    // deciding whether to call this.
    void SendTerminalKey(const TerminalSession &sess, gfx::Key key, int codepoint, bool ctrl, bool shift = false);
    // Encodes a mouse event as an xterm report (SGR 1006 when the child
    // enabled it via DECSET, else legacy X10) and forwards it to the child
    // over the PTY. button: 0=left, 1=middle, 2=right, 64=wheel-up,
    // 65=wheel-down. col/row are 0-based live-grid cells. `pressed`
    // distinguishes press (M) from release (m) in SGR; ignored for wheel.
    // `motion` sets the +32 drag/motion bit. No-op unless the child has
    // enabled mouse tracking (MouseTracking()!=Off).
    void SendTerminalMouse(const TerminalSession &sess, int button, int col, int row, bool pressed, bool motion);
    // Ctrl-\ Ctrl-N (Neovim's terminal-normal chord): snapshots the
    // session's current VTerm scrollback+grid into CurPane()'s own buffer
    // (see the comment above the definition for why this is a snapshot,
    // not a live view) and drops to Mode::Normal, so every existing
    // Normal-mode facility -- hjkl/word motions, Ctrl-W pane commands,
    // Visual-mode selection + yank, search, `:` commands -- works against
    // real terminal text with no new input-handling code of its own.
    void EnterTerminalNormalMode(TerminalSession &sess);
    // Platform split for a terminal session's actual process transport:
    // native uses JobManager/Job's existing PTY plumbing (forkpty(),
    // already used by mep.term_start); wasm has no subprocess/PTY concept
    // in-browser at all, so it instead tunnels to launcher/serve.ts's
    // `/pty` WebSocket endpoint, which spawns the real process
    // server-side (Deno.Command, piped stdio -- not a real PTY either,
    // just the least-bad approximation available; see the comment above
    // TerminalSpawn's wasm branch in editor.cpp). Both branches populate
    // sess.job_id with whatever opaque id that platform's backend uses,
    // and PollTerminals() is where the wasm branch's otherwise-passive
    // WebSocket delivery gets pumped into the session's VTerm once per
    // frame (native gets this for free via JobManager::PollAll's
    // callback, already wired elsewhere).
    void TerminalSpawn(TerminalSession &sess, const std::vector<std::string> &argv);
    void TerminalWrite(const TerminalSession &sess, const std::string &bytes);
    void TerminalResizeBackend(const TerminalSession &sess, int cols, int rows);
    // Extracts the active mouse selection's text (stream/line-wrapping
    // semantics, trailing blanks trimmed per line) and copies it to the
    // unnamed register + system clipboard. No-op if no selection is active.
    void TerminalCopySelection(int buffer_id);
    // Pastes the unnamed register into the child, wrapped in bracketed-paste
    // markers when the child enabled DECSET 2004. Shared by Ctrl-Shift-V and
    // middle-click paste. Newlines are sent as CR (the Enter convention).
    void TerminalPaste(TerminalSession &sess);
    // h/j/k/l and arrow keys pan; ':' and the leader key are forwarded
    // (EnterCommand/TriggerWhichKey) so the command line and whichkey/
    // leader mappings keep working; everything else is a no-op -- there's
    // no text to insert/operate on. See Mode::Image's own comment.
    void HandleImageInput();
    // Center-anchored zoom (clamped, re-centers pan on whatever image
    // point was at the viewport's center so it stays put) -- extracted
    // from HandleImageInput's own local apply_zoom lambda so
    // HandleMouseWheel's Image branch (Ctrl-scroll) can reuse the exact
    // same math instead of duplicating it, same reasoning as
    // RebasePdfScroll/ClampPdfPanX's own extraction.
    void ApplyImageZoom(ImageSession &sess, float new_zoom);
    // Tool hotkeys ('p'/'e'/'l'/'r'/'o'/'b'/'k' select Pencil/Eraser/Line/
    // Rectangle/ellipse(O)/Bucket/pick(K), '['/']' shrink/grow the brush,
    // 'u'/Ctrl-R undo/redo, +/-/= zoom, Esc leaves back to Mode::Image);
    // ':' and the leader key are forwarded same as HandleImageInput. Mouse
    // painting itself is NOT handled here -- see Mode::ImageEditor's own
    // comment for why that lives in main.cpp's DrawPane instead.
    void HandleImageEditorInput();
    // Same Ctrl-scroll-zooms-else-pans shape as WheelScrollImage, operating
    // on ImageEditorSession instead of ImageSession.
    void WheelScrollImageEditor(float dx, float dy);
    // Tool hotkeys ('v' Select/'g' Move/'r' Rotate/'s' Scale, Tab cycles
    // OrbitCam/PanCam, 'u'/Ctrl-R undo/redo, Delete deletes the selection,
    // Ctrl-D duplicates it, 'a' opens the Add-primitive menu); ':' and the
    // leader key are forwarded same as HandleImageEditorInput. Camera drag
    // and object-gizmo dragging are NOT handled here -- see Mode::Model3D's
    // own comment for why that lives in main.cpp's DrawPane instead.
    void HandleModel3DInput();
    void HandleCadSketchInput();
    // Same Ctrl-scroll-zooms-else-orbits-nothing shape isn't quite right for
    // a 3D camera -- plain scroll dollies the camera in/out (changes
    // camera_distance); there's no 2D pan axis to scroll along the way
    // WheelScrollImageEditor's dx/dy do, so dx is ignored.
    void WheelScrollModel3D(float dx, float dy);
    // Finds-or-creates the buffer for `path` (same filename dedup FindOr-
    // CreateBuffer/OpenImageInPlace use). A non-.blend source imports and
    // registers its Model3DSession synchronously via LoadModel3DFile, same
    // as always. A .blend source goes through mep's own reader
    // (LoadBlendFile, model3d_blend_import.h) the same synchronous way,
    // unless mep.opt.blend_importer selects the Blender CLI ('blender',
    // or 'auto' after the builtin reader failed). The CLI path
    // instead registers a placeholder session
    // (Model3DSession::blend_import_pending = true, empty scene) right
    // away and starts the Blender conversion on a background JobManager
    // job (Model3DFinishBlendImport below completes it from PollAll(), not
    // this call) -- so opening a .blend file never blocks the UI thread
    // for the several seconds a real Blender invocation takes, unlike the
    // old ConvertBlendToGltf-then-import call this replaced. Called from
    // LoadFile, native-only (no wasm bytes-bridge path -- raylib's
    // LoadModel needs a real filesystem path, and JobManager itself is
    // POSIX-only). Leaves CurPane()'s buffer switched to it either way
    // (immediately for the placeholder case too, so the pane is visible
    // while it converts); on a synchronous failure (bad non-.blend file,
    // or Blender missing/failing to even start), sets status_message_ and
    // leaves the current pane untouched.
    void OpenModel3DInPlace(const std::string &path);
    // Shared tail of OpenModel3DInPlace's non-.blend path and
    // Model3DFinishBlendImport's success path: builds the actual
    // Model3DSession from an already-loaded `scene` (fits the camera,
    // bumps scene_generation, registers it). Deliberately does NOT touch
    // CurPane() -- OpenModel3DInPlace's own synchronous non-.blend caller
    // does that itself right after, but Model3DFinishBlendImport must not
    // (see its own comment: that call can land long after the user has
    // navigated elsewhere). `buffer_id` must already be a valid buffer
    // (created by the caller); this never creates one itself.
    void Model3DFinishOpen(int buffer_id, Scene scene);
    // JobManager::Callbacks::on_exit for a .blend conversion started by
    // OpenModel3DInPlace: on success, imports the resulting .glb via
    // LoadModel3DFile and calls Model3DFinishOpen; on failure (Blender
    // exited non-zero, or produced no .glb), just clears blend_import_
    // pending. Either way reports the outcome via Notify(), not
    // status_message_ -- this fires from a background job's completion,
    // possibly well after the user's own :e/mep_file_open call returned
    // and after they may have switched to a different pane/buffer, so a
    // direct status_message_ write could get instantly overwritten or show
    // up attached to unrelated work; CurPane() is likewise never touched
    // here; blend_import_pending being cleared either way is what makes
    // DrawModel3DPane stop showing the "Converting..." overlay next time
    // the user does look at this pane (rendering the finished scene, or,
    // on failure, the same empty scene a source that failed to parse would
    // leave behind). No-ops if the buffer/session vanished (closed) or was
    // replaced by something else in the meantime -- mirrors the "pruned/
    // closed meanwhile" guard every other JobManager on_exit callback in
    // this file already uses.
    void Model3DFinishBlendImport(int buffer_id, const std::string &original_path, const std::string &script_path,
                                   const std::string &glb_path, int exit_code, const std::string &child_output);
    // Finds-or-creates the buffer for `path` (same filename dedup
    // FindOrCreateBuffer uses) and, on a new open, decodes `bytes` via
    // ImageDoc and registers the ImageSession. Called from LoadFile once it
    // has read the file's raw bytes (native ifstream or the wasm
    // mep_js_read_file_binary bridge -- see the comment above that
    // function). Leaves CurPane()'s buffer switched to it on success; on a
    // decode failure, sets status_message_ and leaves the current pane
    // untouched.
    void OpenImageInPlace(const std::string &path, const unsigned char *bytes, size_t len);
    // Decodes a file for the image viewer into `doc`: the in-house codecs
    // for PNG/JPEG/BMP/GIF, svg_raster for an SVG, and ffmpeg (when it is
    // installed) for the other formats IsConvertedImagePath names. False,
    // with `*error` set, when it can't.
    bool DecodeViewerImage(const std::string &path, const unsigned char *bytes, size_t len, ImageDoc &doc,
                           std::string *error);
    // Same shape as HandleImageInput (h/j/k/l + arrows scroll vertically/
    // pan horizontally, ':'/leader forwarded, everything else a no-op)
    // plus +/-/= zoom (HtmlSession::zoom, same convention as ImageSession's
    // own), 'r' reload and 'o' open-address-bar (both dispatch to a
    // registered Lua command, MepBrowseReload/MepBrowseOpen -- the actual
    // curl-fetch-if-remote logic lives in Lua, kBuiltinTextTools). No page
    // concept to navigate (Ctrl-f/gg/G etc, unlike HandlePdfInput) -- an
    // HTML page is one continuous flow. Plain 'f' requests Vimium-style
    // link hints for this pane only (TakeLinkHintRequest below).
    void HandleHtmlInput();
    // Shared by OpenHtmlInPlace's create-branch and ReloadHtmlBuffer:
    // (re)parses `bytes` into `sess` (fresh HtmlDoc, scripts re-run,
    // scroll reset to 0) and sets its origin/source.
    void PopulateHtmlSession(HtmlSession &sess, const std::string &origin, const std::string &source,
                              const unsigned char *bytes, size_t len);
    // Same shape as HandleImageInput, plus: h/j/k/l + arrows scroll
    // continuously (h/l pan horizontally within the anchor page; j/k
    // scroll vertically, crossing page boundaries smoothly rather than
    // hard-cutting -- see PdfSession's own comment). Ctrl-f/Ctrl-b/
    // PageDown/PageUp jump a full page, gg/G to the first/last (reusing
    // pending_g_ -- see OpenPdfInPlace's reset of it). +/-/= zoom like
    // HandleImageInput's apply_zoom, folding drift into rendered_scale
    // (clearing the raster cache) when it leaves its settled band.
    // Ctrl-R toggles PdfSession::theme_colors. '/' opens the find picker
    // (mep_pdf_search -> PdfFind/PdfGotoMatch; the in-pane
    // HandlePdfSearchInput prompt is only the fallback without the Lua
    // side); while a search is up n/p (and N/P) jump to the next/previous
    // match (GotoPdfMatch) and Escape clears it (ClearPdfSearch).
    // Serves both Mode::Pdf and Mode::PdfNav (see the enum): 'n' with no
    // search up enters PdfNav, which adds count-prefixed Space/Shift-Space page jumps
    // (reusing pending_count_), a 'g' go-to-page prompt (delegates to
    // HandlePdfNavGotoInput while sess.nav_goto_active), d/u half-page,
    // f/b full-page, and Escape back to Mode::Pdf.
    void HandlePdfInput();
    // While sess.search_active: captures Escape (cancel, discarding
    // search_input but leaving any prior completed search's highlights
    // alone), Enter (submit -- runs RunPdfSearch and jumps to the first
    // match at/after the current page via GotoPdfMatch), Backspace, and
    // all other character input into sess.search_input, instead of the
    // normal pan/zoom/page-nav keys HandlePdfInput handles otherwise.
    void HandlePdfSearchInput(PdfSession &sess);
    // Captures keystrokes for the annotate-mode sticky-note text prompt
    // (PdfSession::note_input_active), committing on Enter via PdfAddNote.
    void HandlePdfNoteInput(PdfSession &sess);
    // While sess.nav_goto_active (Mode::PdfNav's 'g' prompt): captures
    // Escape (cancel the prompt only -- stays in Mode::PdfNav, mirroring
    // HandlePdfSearchInput's cancel), Enter (jump to the typed 1-indexed
    // page, clamped; empty input cancels), Backspace, and digit input into
    // sess.nav_goto_input. All other characters are ignored.
    void HandlePdfNavGotoInput(PdfSession &sess);
    // Case-insensitive document-wide search (PdfDoc::Search) for `query`,
    // replacing sess.search_query/search_matches and resetting
    // search_current to -1 (caller -- HandlePdfSearchInput or a
    // freshly-changed query -- is responsible for calling GotoPdfMatch to
    // pick an actual current match afterward). Also refreshes `highlights`
    // on every currently-cached page raster (RecomputePdfPageHighlights)
    // so already-rendered pages don't need a full re-render just because
    // the search changed.
    void RunPdfSearch(PdfSession &sess, const std::string &query);
    // Recomputes PageRaster::highlights for every page currently in
    // sess.rasters from sess.search_matches -- called by RunPdfSearch
    // (query changed) and by EnsurePdfPagesRastered for a page that just
    // entered the render window (its raster is new, so it has no
    // highlights yet even if a search was already active).
    void RecomputePdfPageHighlights(PdfSession &sess);
    // Recomputes PageRaster::annots (markup-annotation overlays) for every
    // cached page from the file's own /Annots plus sess.pending_annots --
    // called when a session annotation is created/removed so the change
    // shows without waiting for the page to be re-rastered.
    void RecomputePdfPageAnnots(PdfSession &sess);
    // Appends a session-created markup annotation to `sess`, marks the
    // buffer modified, and refreshes the on-screen overlays. `:w` then
    // writes all pending annotations into the file's /Annots.
    void AddPendingPdfAnnot(PdfSession &sess, int buffer_id, pdfannots::PdfAnnot a);
    // `:pdfannotate` -- enters Mode::PdfAnnotate on the active PDF pane.
    void EnterPdfAnnotateMode();
    // `:pdfnote` with no argument -- opens the in-pane sticky-note text
    // prompt (PdfSession::note_input_active).
    void PdfNotePrompt();
    // Applies note text to an existing annotation (edit/attach); PdfDeleteTarget
    // deletes the annotation under the mouse OR under the vim caret (a highlight
    // + its note).
    void ApplyPdfNoteToTarget(PdfSession &sess, const PdfSession::AnnotTarget &t, const std::string &text);
    void PdfDeleteTarget();
    // Resolve which annotation an edit/delete acts on: the one under the mouse
    // (hover_annot) if any, else the highlight whose region contains the vim
    // caret glyph. ResolveAnnotTargetAtCaret returns an invalid target when the
    // caret isn't inside any highlight on its page.
    PdfSession::AnnotTarget ActiveAnnotTarget(PdfSession &sess);
    PdfSession::AnnotTarget ResolveAnnotTargetAtCaret(PdfSession &sess);
    /** @brief The most recently made session highlight on one page -- PdfAskPassage's last-resort passage.
     *
     * Session (pending) highlights only, newest first, which is the same order ResolveAnnotTargetAtCaret
     * scans them in (they draw on top). Deliberately NOT file highlights: PdfDoc::PageAnnots has no
     * meaningful "newest", and a highlight made in a previous session is not "the one I just made".
     *  @param sess The PDF pane.
     *  @param page The 0-based page to search; pass the page on screen, never another one.
     *  @return A valid highlight target, or an invalid one when the page has no session highlight. */
    PdfSession::AnnotTarget NewestPendingHighlightOnPage(PdfSession &sess, int page) const;
    // --- vim caret (annotate mode) ---
    void LoadCaretGlyphs(PdfSession &sess, int page);   // (re)load caret_glyphs/caret_rows for `page`, reset caret to its first glyph
    void SyncPdfCaretGlyph(PdfSession &sess);           // re-derive caret_glyph from caret_row/caret_col (clamping the latter)
    void PdfCaretMove(PdfSession &sess, int cp);         // h/l/j/k/w/b/e/0/$ motion (cp is the key char)
    void PdfCaretToggleVisual(PdfSession &sess);         // `v`: start/stop a visual selection at the caret
    void PdfAnnotLeaderAction(PdfSession &sess, int cp); // dispatch an annotate <space>-leader action key
    void PdfCaretUpdateVisual(PdfSession &sess);         // recompute sel_quads from anchor..caret
    void PdfCaretEnsureVisible(PdfSession &sess);        // auto-scroll so the caret stays in view
    // Puts the caret on the first row, in reading order, that is on screen
    // (loading the anchor page's rows if needed) without moving the view.
    // Returns false when the anchor page has no text to stand on.
    bool PdfCaretPlaceInView(PdfSession &sess);
    // Whether any of the caret's glyph is inside the viewport.
    bool PdfCaretOnScreen(PdfSession &sess);
    void PdfYankSelection(PdfSession &sess);             // `y`: copy the selection, leaving it selected
    /** @brief Returns the text a highlight annotation covers, by hit-testing the page's glyphs against its quads.
     *  @param sess The PDF pane.
     *  @param t The annotation to read; anything but a highlight (kind 0) returns "".
     *  @return The readable text under the highlight, or "" when `t` is invalid, not a highlight, or cannot be located. */
    std::string PdfTextUnderAnnot(PdfSession &sess, const PdfSession::AnnotTarget &t);
    // `K` / `A` / `C`: ask a model about the selection -- a short answer
    // in a popup, a discussion in the AI Agent sidebar, or handed to
    // Claude Code in a pane. `how` is that key. The request itself
    // belongs to Lua (kBuiltinPdfAi), which is where mep's model client
    // already lives; this only decides what passage to send.
    void PdfAskAboutSelection(PdfSession &sess, int how);
    // `:pdfsearch <text>` -- runs a PDF text search and jumps to the first
    // match (a command-line entry point to the same RunPdfSearch the '/'
    // prompt drives).
    void PdfSearchCommand(const std::string &query);
    // `:pdfhighlight` -- highlights the current search match on the active
    // PDF pane (a no-op with a status message if there's no current match).
    void PdfHighlightCurrentMatch();
    // `:pdfnote <text>` -- adds a sticky note on the active PDF pane,
    // anchored to the current search match if one exists, else the page's
    // top-left.
    void PdfAddNote(const std::string &text);
    // Jumps to search_matches[index] (wrapping around either end so N/P
    // cycle through the whole document): sets page/pan_x/scroll_y so the
    // match is in view (vertically centered where possible), and updates
    // search_current. No-op if search_matches is empty.
    void GotoPdfMatch(PdfSession &sess, int index);
    // Mirrors OpenImageInPlace exactly (dedup-by-filename, decode, register
    // the session, explicit pending_g_ reset to avoid gg/G leakage from
    // whatever mode was active before opening this PDF). Doesn't render
    // anything itself -- EnsurePdfPagesRastered (called from DrawPane
    // every frame, including the first) handles that lazily.
    void OpenPdfInPlace(const std::string &path, const unsigned char *bytes, size_t len);
    // Looks up (and memoizes into sess.page_size_pt) a page's point-space
    // size -- PdfPageSizePt(sess, i) -- and its resulting on-screen pixel
    // height at the session's current rendered_scale/zoom --
    // PdfPageScreenHeightPx(sess, i). Used by both EnsurePdfPagesRastered
    // (which pages are in the {page-1,page,page+1} window) and
    // HandlePdfInput's scroll-rebase math (crossing a page boundary needs
    // to know how tall the page just scrolled past/into is).
    std::pair<double, double> PdfPageSizePt(PdfSession &sess, int page_index);
    float PdfPageScreenHeightPx(PdfSession &sess, int page_index);
    // Crosses `page` forward/backward as scroll_y drifts past the current
    // anchor page's on-screen bounds, re-basing scroll_y relative to the
    // new anchor each time -- extracted from HandlePdfInput's own local
    // lambda of the same name so HandleMouseWheel's Pdf branch can reuse
    // the exact same page-boundary-crossing math instead of duplicating
    // it. See HandlePdfInput's call site for the original comment.
    void RebasePdfScroll(PdfSession &sess);
    // Clamps pan_x against the anchor page's on-screen width at the
    // current zoom/rendered_scale -- same extraction reasoning as
    // RebasePdfScroll.
    void ClampPdfPanX(PdfSession &sess);
    // Folds zoom drift outside its settled band into rendered_scale
    // (clearing the raster cache so cached pages re-render crisp at the
    // new resolution) -- extracted from HandlePdfInput's own local
    // settle_zoom lambda, same reasoning as RebasePdfScroll's own
    // extraction above.
    void SettlePdfZoom(PdfSession &sess);
    void ApplyPdfRescale(PdfSession &sess);
    // Center-anchored zoom (same shape as ApplyImageZoom, centered on
    // (pan_x, scroll_y) instead of (pan_x, pan_y) since a PDF pane
    // scrolls vertically through scroll_y rather than a separate pan_y)
    // -- extracted from HandlePdfInput's own local apply_zoom lambda so
    // HandleMouseWheel's Pdf branch (Ctrl-scroll) can reuse it.
    void ApplyPdfZoom(PdfSession &sess, float new_zoom);
    // j/k (and Insert-mode Up/Down)'s shared motion: moves within the
    // cursor's *visual* (word-wrapped) line when OfficeSession::
    // cursor_wrap_lines has fresh data for the current paragraph (dir -1 =
    // up/k, +1 = down/j), preserving cursor_col's offset into that line the
    // way column motion normally preserves screen column; otherwise (the
    // paragraph's own first/last visual line, or no fresh cache yet) falls
    // back to stepping to the prev/next *paragraph*, clamping cursor_col
    // the same way the old paragraph-only motion always did. Returns true
    // if it crossed into a different paragraph, so HandleOfficeNormalInput
    // can still do its own table-auto-entry check on that transition (see
    // its old goto_para lambda) -- Visual/Insert callers ignore it, exactly
    // matching their own pre-existing goto_para/Up/Down behavior, which
    // never auto-entered a table either. h/l don't need an equivalent: they
    // already move cursor_col one byte at a time regardless of visual line
    // boundaries, which already reads as normal cross-wrap motion.
    bool MoveOfficeCursorVisualLine(OfficeSession *sess, int dir);
    // ':' and the leader key are forwarded exactly like HandlePdfInput.
    // 'i'/'a' enter Mode::OfficeInsert (PushUndoOffice snapshotting first,
    // vim's own "one undo per insert session" convention), 'v' enters
    // Mode::OfficeVisual.
    void HandleOfficeNormalInput();
    // Char insert, Enter (SplitParagraphAt), Backspace/Delete
    // (ApplyDeleteToParagraph within a paragraph, MergeParagraphs across a
    // paragraph boundary) -- mirrors HandleInsertInput's GetKeyPressed()-
    // for-Escape/Enter/Backspace-then-GetCharPressed()-for-typing split,
    // but operates on OfficeSession/DocParagraph instead of Buffer, so it
    // doesn't go through ProcessInsertKey (tightly coupled to
    // CursorPos/Buffer -- dot-repeat/macro recording, which that owns,
    // isn't in v1 scope for Office anyway, matching Visual-mode operations'
    // own noted scope-out in VIM_PARITY_PLAN.md's Phase 9).
    void HandleOfficeInsertInput();
    // Selection is [min(anchor,cursor), max(anchor,cursor)) by
    // paragraph+col comparison (OfficeSession::has_selection/sel_anchor_*).
    // b/i/u toggle bold/italic/underline over the selection
    // (ToggleFormatOverRange) and return to OfficeNormal, matching vim's
    // own "operator over a Visual selection returns to Normal" convention;
    // hjkl/gg/G extend the selection using the same motions as
    // HandleOfficeNormalInput.
    void HandleOfficeVisualInput();
    // Snapshot-based undo push (mirrors PushUndo()'s own call-site
    // convention -- once per insert-session/operator, never per
    // keystroke): copies doc.paragraphs onto undo_stack and clears
    // redo_stack. Called on entering Mode::OfficeInsert and before a
    // Visual-mode format toggle.
    void PushUndoOffice();
    // Shared by SetOfficeFontFamily/SetOfficeFontSizePt/SetOfficeColor/
    // ClearOfficeColor/SetOfficeHighlight/ClearOfficeHighlight/
    // ToggleOfficeSuperscript/ToggleOfficeSubscript -- the same Visual-
    // selection-vs-single-char-at-cursor dispatch ToggleOfficeFormat does
    // inline (editor.cpp), factored out once rather than repeated per
    // setter. Calls PushUndoOffice, applies `apply` to the current
    // buffer's OfficeSession via SetFormatFieldOverRange, and returns to
    // OfficeNormal if a Visual selection was consumed -- a no-op if the
    // active pane isn't an office buffer or has no paragraphs.
    void ApplyOfficeFormatFieldOverSelection(const std::function<void(DocFormat &)> &apply);
    // Read-only sample (cursor, or a Visual selection's first character)
    // of superscript/subscript state -- shared by ToggleOfficeSuperscript/
    // ToggleOfficeSubscript (decide on vs. off before applying) exactly
    // the way OfficeFormatActive's own inline sampling logic works for
    // bold/italic/underline/strike, factored out here since two callers
    // need the identical read.
    bool OfficeSuperscriptActiveInternal(bool super) const;
    // Mirrors OpenPdfInPlace exactly (dedup-by-filename, decode, register
    // the session, explicit pending_g_ reset). Keeps a copy of `bytes` in
    // the new session's original_bytes for a future save (Phase 4) to
    // copy untouched ZIP entries from.
    void OpenOfficeInPlace(const std::string &path, const unsigned char *bytes, size_t len);
    // Ensures `views` has one entry per sheet, and that active_sheet is in
    // range -- called before anything reads a view rather than at load
    // time only, since a session can also arrive via an undo swap.
    /**
     * @brief Ensures a session has one SheetView per sheet in its workbook.
     * @param sess The session to fix up.
     */
    void EnsureSheetViews(SheetSession &sess);
    // The cursor must always sit on a row the view actually displays --
    // `i`/`a` seed the edit buffer from cursor_row/cursor_col and commit
    // straight back there, so a cursor left on a row a filter hid would
    // silently edit a cell that is not on screen.
    /**
     * @brief Moves a sheet cursor onto a visible row if the display order no longer shows the one it is on.
     * @param sess The session whose cursor to re-snap.
     */
    void ReclampSheetCursor(SheetSession &sess);
    /**
     * @brief Moves a sheet session's cursor by a number of display rows, skipping rows the view hides.
     * @param sess The session whose cursor to move.
     * @param view The active sheet's view, supplying the display order.
     * @param delta Display rows to move by; negative moves up.
     */
    void MoveSheetCursorRows(SheetSession &sess, SheetView &view, int delta);
    /**
     * @brief Widens or narrows a sheet column by one step (Alt+Left/Right).
     * @param buffer_id The spreadsheet buffer id.
     * @param delta Unzoomed pixels to add; negative narrows.
     * @param all_cols Apply to every column in the used range instead of the cursor's.
     */
    void SheetStepColWidth(int buffer_id, int delta, bool all_cols);
    /**
     * @brief Makes a sheet row taller or shorter by one step (Alt+Up/Down).
     * @param buffer_id The spreadsheet buffer id.
     * @param delta Unzoomed pixels to add; negative shortens.
     * @param all_rows Apply to every row in the used range instead of the cursor's.
     */
    void SheetStepRowHeight(int buffer_id, int delta, bool all_rows);
    // 2D grid navigation: hjkl/arrows move the active cell one row/col --
    // rows through the *display* order, so a filter's hidden rows are
    // stepped over rather than landed on; gg/G jump to the first/last row
    // shown (not Sheet::max_row, which a sort or filter can put anywhere)
    // and 0/$ to the first/last used column. Alt+arrows resize the
    // cursor's column/row instead of moving, and `+`/`-`/`=` zoom the
    // grid, matching the image and PDF panes. ':' and the leader key are
    // forwarded exactly like HandleOfficeNormalInput. 'i'/'a' enter
    // Mode::SheetInsert seeded with the current cell's raw text
    // (PushUndoSheet first); 'v' enters Mode::SheetVisual; 'u'/Ctrl-R
    // undo/redo; a clear-cell/range key (Delete, or a dd-equivalent)
    // blanks the current cell or Visual selection via SetCellRaw(...,"").
    void HandleSheetNormalInput();
    // Edits SheetSession::edit_buffer as a plain string (no rich-text
    // spans to preserve -- a cell's raw text is either a literal or a
    // formula, nothing in between); Enter/Escape commits it into the
    // cell via SetCellRaw and exits to SheetNormal, Enter additionally
    // moving the cursor down one row (a real spreadsheet's own "Enter
    // commits and advances" convention, distinct from Office/the main
    // buffer's Insert-mode Escape/Enter handling).
    void HandleSheetInsertInput();
    // Selection is [min(anchor,cursor), max(anchor,cursor)] independently
    // on each axis (SheetSession::has_selection/sel_anchor_row/col) -- a
    // rectangular cell range, not a text span. hjkl extend it; a
    // clear-range key blanks every cell in it.
    void HandleSheetVisualInput();
    // Snapshot-based undo push (mirrors PushUndoOffice's own convention):
    // copies wb onto undo_stack and clears redo_stack. Called once per
    // edit commit (entering SheetInsert, or a Visual-mode clear), never
    // per keystroke.
    void PushUndoSheet();
    void UndoSheet();
    void RedoSheet();
    // Mirrors OpenOfficeInPlace exactly (dedup-by-filename, decode,
    // register the session, explicit pending_g_ reset). Keeps a copy of
    // `bytes` in the new session's original_bytes for a future save to
    // copy untouched ZIP entries from (xlsx/ods only -- csv has no
    // container to copy through).
    void OpenSheetInPlace(const std::string &path, const unsigned char *bytes, size_t len);
    // hjkl/arrows move focus across columns/cards (columns = the parsed
    // outline's todo_keywords then done_keywords, in that order); ':' and
    // the leader key are forwarded exactly like HandleSheetNormalInput.
    // Enter/'i' seeds KanbanSession::edit_buffer from the focused card's
    // title and enters Mode::KanbanInsert; 'n' prompts for a new card's
    // title (Mode::Prompt) and appends it via KanbanNewCard; 'x'/'dd'
    // deletes the focused card's subtree via KanbanDeleteCard.
    void HandleKanbanNormalInput();
    // Mirrors HandleSheetInsertInput's plain-string edit_buffer editing;
    // Enter commits via KanbanRenameCard and returns to KanbanNormal,
    // Escape discards.
    void HandleKanbanInsertInput();
    // If Buf().lines has no "#+TODO:" line yet (FindOrgTodoLineIndex
    // returns -1), inserts FormatTodoLine({"TODO"}, {"DONE"}) at line 0 --
    // the same implicit default ParseOrgOutline already falls back to when
    // parsing a file with none -- and reparses the current Kanban session's
    // outline, so KanbanAddColumn/RenameColumn/DeleteColumn can all assume
    // the line exists. A no-op if it already does.
    void EnsureOrgTodoLine();
    // Up/down moves the focused row (one per outline headline with a
    // SCHEDULED date); left/right pans GanttSession::anchor_day; +/- zooms
    // pixels_per_day; 't' cycles the day/month/year ruler grid; double-click
    // (or 'i') on a row's label enters
    // GanttInsert. ':' and the leader key are forwarded. Bar/edge dragging
    // (main.cpp's UpdateGanttMouseInteraction calling GanttShiftHeadline/
    // GanttSetHeadlineDate) and direct timeline clicks reschedule/resize.
    void HandleGanttNormalInput();
    // Mirrors HandleKanbanInsertInput's plain-string edit_buffer editing;
    // Enter commits via GanttRenameHeadline and returns to GanttNormal,
    // Escape discards.
    void HandleGanttInsertInput();
    // Sets mode_ to Mode::Image if the active pane's buffer is image-backed,
    // or drops Mode::Image back to Mode::Normal if it just stopped being
    // so -- called from every site that can change which buffer/pane is
    // active (NavigatePaneDirection, buffer/tab switching, pane close) so
    // plain hjkl always means the right thing for whatever's now focused.
    // Independent of the analogous Mode::Terminal <-> Mode::Normal checks
    // already at each of those sites (untouched by this).
    void SyncModeToActivePaneBuffer();
    SidebarInstance *FindSidebarMut(int id);
    // Shared cleanup for all three overlay modes: restores
    // overlay_previous_mode_. Callers invoke+unref the Lua callback
    // themselves first (the three modes each pass different argument
    // shapes to it).
    void RestoreFromOverlay();
    // Checked first, before mode dispatch: mod1+<letter> is global. Returns
    // true if a mapping fired (mode handlers are skipped that frame).
    bool HandleMod1Shortcuts();
    // mod1+j/k scrolls the picker's preview column instead of the ordinary
    // mod1+j/k pane-nav mapping while a picker with an active preview is
    // open -- see HandleMod1Shortcuts' own Mode::Picker special-case,
    // mirroring its existing Mode::Sidebar one. Clamped to
    // [0, line_count-1] so it can't scroll into nothing but also can't
    // scroll past the last line ever coming back into view.
    void ScrollPickerPreview(int delta);
    // Checked alongside HandleMod1Shortcuts, same reasoning: Ctrl-T (new
    // tab), Ctrl-Tab / Ctrl-Shift-Tab (next / previous tab) and
    // Alt-1..Alt-9 (switch to workspace by number) are fixed, global
    // shortcuts independent of whatever mod1_ is currently configured to
    // (mod1 only ever scans letters/Tab, never digits -- see
    // HandleMod1Shortcuts), so they can't just be mod1 mappings themselves.
    bool HandleTabShortcuts();
    void MoveActiveBufferToNewTab();
    void TabNewWithPane(Pane pane);

    bool DispatchNormalKey(int codepoint);
    bool TryLuaMapping(Mode mode, const std::string &key);

    // --- Repeat (`.`) & macros -------------------------------------------
    // Encoding for the non-printable keys that can appear inside a recorded
    // Insert-mode session (`last_change_keys_`/a macro buffer): printable
    // characters are stored as their own positive codepoint (as
    // GetCharPressed() yields), these small negative sentinels cover the
    // rest. Never passed to DispatchNormalKey (which rejects <= 0 anyway --
    // Normal-mode replay only ever contains plain printable keys); consumed
    // by ProcessInsertKey, and by PlayMacro's own Normal-mode special-casing
    // for the handful of commands (Escape to cancel, Ctrl-R, Ctrl-W) that
    // live outside DispatchNormalKey entirely.
    enum ReplayKey {
        kReplayEscape = -1,
        kReplayEnter = -2,
        kReplayBackspace = -3,
        kReplayDelete = -4,
        kReplayCtrlR = -5,
        kReplayCtrlW = -6,
        // Insert-mode-only editing chords (Phase 8) -- kept distinct from
        // Normal-mode's kReplayCtrlW above (pane-command prefix) even
        // though both start from the same physical Ctrl-W, since they mean
        // completely different things and only one is ever valid depending
        // on mode_ at replay time.
        kReplayInsertCtrlW = -7,
        kReplayInsertCtrlU = -8,
        // Ctrl-V (Visual Block entry): unlike every other printable Visual-
        // mode key, real input reaches it via HandleNormalInput's
        // GetKeyPressed()-queue Ctrl-combo scan (no char event while Ctrl is
        // held -- see that function's own comment), not GetCharPressed(), so
        // it has no natural printable-codepoint encoding of its own. Routed
        // through ProcessNormalKey with this sentinel (which special-cases
        // it ahead of DispatchNormalKey, itself never seeing it) so it
        // participates in `.`/macro recording exactly like plain 'v'/'V'
        // already did.
        kReplayCtrlV = -9,
    };
    // Normal-mode key entry point used by both real input (HandleNormalInput)
    // and replay (RepeatLastChange/PlayMacro): wraps DispatchNormalKey with
    // the bookkeeping that decides what becomes the next `.`-repeatable
    // change and what gets appended to an in-progress macro recording.
    void ProcessNormalKey(int codepoint);
    // Insert-mode equivalent of ProcessNormalKey, driving InsertChar/
    // InsertNewline/Backspace/DeleteForward/EnterNormal from either a real
    // keystroke or a replayed one (see ReplayKey above).
    void ProcessInsertKey(int key);
    // Visual-mode (Visual/VisualLine/VisualBlock) equivalent of
    // ProcessNormalKey/ProcessInsertKey: wraps DispatchVisualKey (the actual
    // per-key body formerly inlined in HandleVisualInput's own loop) with
    // the same macro/`.`-repeat bookkeeping. A Visual "change" spans every
    // key from mode entry (v/V/Ctrl-V, already recorded by ProcessNormalKey
    // -- see IsMidNormalCommand's Visual-mode carve-out below) through the
    // operator that finally commits it, so unlike Normal mode's "one
    // top-level key = one command" boundary, this doesn't reset
    // change_scratch_ at the start of every call; it only *finalizes* it,
    // and only at two points: (1) an operator that exits back to Normal
    // (d/x/y/~/u/U -- c and Visual Block I/A go to Insert instead, deferred
    // to ProcessInsertKey's own Escape-triggered commit, same as Normal-mode
    // `c{motion}`), detected as "we're in Normal mode with nothing else
    // pending right after this key's dispatch"; (2) '>'/'<', which
    // deliberately keep you in Visual mode afterward (see their own case in
    // DispatchVisualKey) so further presses can indent again -- detected as
    // "this exact keystroke edited the buffer and we're still in Visual
    // mode afterward" (the only way that combination happens), which
    // commits *without* clearing change_scratch_/change_recording_active_,
    // so a later `.` of an in-progress multi-`>` session replays the whole
    // accumulated sequence rather than just the last bare '>'.
    void ProcessVisualKey(int key);
    // The actual per-key Visual-mode dispatch (register/count/find/g-prefix/
    // text-object/motion resolution, then the d/x/y/~/c/u/U/>/</I/A/o
    // switch) -- called once per key by ProcessVisualKey. Every `codepoint`
    // must be a plain printable 1-127 char, same restriction DispatchNormalKey
    // has (no ReplayKey sentinels -- Escape is handled by HandleVisualInput
    // itself before the char loop, same as Normal mode's own bare Escape).
    void DispatchVisualKey(int codepoint);
    // True while any pending_* state means the *next* key is a continuation
    // of an in-progress command rather than the start of a new one --
    // shared by ProcessNormalKey's "did a command just finish" check and by
    // the real Escape handler / CancelPendingNormalState.
    bool IsMidNormalCommand() const;
    // True while the next Normal-mode key is a literal argument to a
    // command already in progress (r{char}, m{a-z}, `{mark}, z{x}, q{reg},
    // @{reg}, ...) -- such a key must never be taken by the leader key or
    // a Lua mapping (`rs` replacing with 's', not launching mep.quick_jump).
    // Narrower than IsMidNormalCommand: a pending count/register still
    // lets the next key start a mapped command.
    bool AwaitingNormalArgKey() const;
    // Resets every pending_* flag to "nothing in progress", shared by the
    // real Escape key handler and by a replayed kReplayEscape.
    void CancelPendingNormalState();
    // `.`: re-runs the last recorded change (see last_change_keys_) via
    // ProcessNormalKey/ProcessInsertKey, exactly as if it were typed again.
    // `override_count`, if nonzero, replaces any count recorded at the
    // front of the change (or is prepended, if the original had none) --
    // matching Vim's "a count given to `.` replaces the original count."
    void RepeatLastChange(int override_count);
    void StartMacroRecording(char reg);
    void StopMacroRecording();
    // @{reg} / @@: replays a previously recorded macro `count` times.
    void PlayMacro(char reg, int count);

    // r{char}: overwrites `count` characters starting at the cursor with
    // `char` (a no-op if the line doesn't have `count` characters left from
    // the cursor -- matching Vim, which refuses rather than running past
    // the end of the line). Distinct from ReplaceChar below (R's per-
    // keystroke overwrite) despite the similar name.
    void ReplaceCharsAtCursor(int codepoint, int count);
    void ReplaceVisualSelection(int codepoint);
    // R (Replace mode): overwrites the character under the cursor instead
    // of inserting before it, remembering what was overwritten (or that
    // there was nothing there, i.e. this keystroke extended the line) on
    // replace_overwritten_ so ReplaceBackspace can restore it.
    void ReplaceChar(int codepoint);
    void ReplaceBackspace();
    // Ctrl-W/Ctrl-U while in Insert or Replace mode.
    void DeleteWordBeforeCursorInInsert();
    void DeleteToLineStartInInsert();

    void EnterInsert();
    void EnterNormal();
    void EnterVisual(bool linewise);
    void EnterVisualBlock();
    // y/d/x over the current Visual Block selection -- op is 'y' or 'd'
    // ('x' in Visual mode is already routed to 'd' by the caller, same as
    // charwise/linewise Visual). Yanks into a blockwise register either
    // way (Vim's own delete-is-also-a-yank behavior, same as every other
    // delete in mep).
    void ApplyVisualBlockOperator(char op);
    // I (at the block's left edge) / A (at its right edge, or at each
    // row's own actual end if the block was extended with $ -- see
    // block_to_eol_). Pads short rows with spaces up to the insert column
    // first if needed (A past a short line), matching Vim.
    void EnterVisualBlockInsert(bool at_end);
    // Replicates block_insert_typed_ onto every row of the block below the
    // first, called from ProcessInsertKey when a block-insert session's
    // Escape closes it. A no-op if nothing was actually typed.
    void FinishVisualBlockInsert();
    // Blockwise counterpart to InsertCharwiseTextAt, used by PasteAfter/
    // PasteBefore when the register being pasted is blockwise: inserts
    // `block`'s rows starting at `at`, one per buffer row below it,
    // extending the buffer with blank lines if the block reaches past the
    // last line. `before`: true for P-style (insert starting at `at.col`
    // itself), false for p-style (starting one column after).
    void PasteBlockAt(CursorPos at, const std::vector<std::string> &block, bool before);
    // Lands the current pane on one jumplist entry (see PushJump/
    // JumpListBack/JumpListForward): switches CurPane().buffer_id first if
    // the entry belongs to a different buffer than the one currently
    // shown, then sets and clamps the cursor -- same shape as
    // SwitchToBufferForLua's own buffer-switch-then-clamp pattern.
    void GoToJumpEntry(const JumpEntry &entry);
    void EnterCommand();
    void EnterSearch(bool forward);
    // Live-updates the "__mep_incsearch" decoration namespace (VIM_PARITY_
    // PLAN.md Phase 4's incsearch stretch item) from the in-progress
    // search_query_: previews the cursor at the next match of the
    // in-progress query from search_anchor_ (restoring the cursor to
    // search_anchor_ first, so each keystroke re-searches from the same
    // origin rather than drifting off the previous keystroke's preview
    // position) and highlights it with the "IncSearch" hl group, or shows
    // nothing if the query is empty or has no match. Called after every
    // keystroke HandleSearchInput processes; also responsible for clearing
    // the namespace and restoring the cursor when the caller (Escape/Enter)
    // is done with the preview.
    void UpdateIncSearch();

    // Plain substring search (no regex -- see VIM_PARITY_PLAN.md's Phase 4
    // stretch item) for `pattern`, one occurrence in the given direction
    // from `from`, *exclusive* of `from` itself (so repeating a search at
    // a match doesn't just find the same spot again). Returns false if
    // `pattern` doesn't occur anywhere on the line(s) searched.
    // find/rfind that respect `:set ignorecase` (ignore_case_) -- used by
    // SearchOnce/ExSubstitute/ExGlobal instead of calling the std::string
    // methods directly, so all three honor the same option automatically.
    size_t CiFind(const std::string &hay, const std::string &needle, size_t from) const;
    size_t CiRfind(const std::string &hay, const std::string &needle, size_t limit) const;
    bool SearchOnce(const std::string &pattern, CursorPos from, bool forward, CursorPos *result) const;
    // SearchOnce from the cursor, wrapping around the whole buffer (and
    // setting `*wrapped`) if not found without wrapping.
    bool FindNext(const std::string &pattern, bool forward, CursorPos *result, bool *wrapped) const;
    // Moves the cursor to the next match of last_search_ in the given
    // direction (which n/N may flip relative to how the search was
    // originally typed), setting a wrap-around or "not found" status
    // message the way Vim does.
    void PerformSearch(bool forward);
    // */#: search for the word under the cursor (plain text, not
    // \<word\>-bounded regex -- see the SearchOnce note above).
    void SearchWordUnderCursor(bool forward);

    // Resolves a mark motion: `cmd` is '`' (exact position, exclusive
    // charwise as an operator target) or '\'' (first non-blank of the
    // mark's line, linewise); `mark` is the mark letter, or `cmd` itself
    // again for the special "previous jump position" mark (`` `` ``/
    // `''`). Returns false if the mark isn't set (or there's no previous
    // jump yet).
    bool ResolveMark(char cmd, char mark, CursorPos *target, bool *linewise) const;
    // Records `pos` as the current buffer's "previous jump position" --
    // call with the cursor's position *before* moving it, from every
    // "big jump" (G, gg, a search, a mark jump) so ``/'' has somewhere to
    // return to. Also pushes onto the current pane's full jumplist (see
    // PushJump) -- the two mechanisms are recorded together since they
    // fire from exactly the same set of "big jump" call sites, but kept as
    // separate storage (has_last_jump/last_jump_from vs. Pane::jumplist)
    // rather than rebuilding ``/'' on top of the jumplist, per
    // VIM_PARITY_PLAN.md's "don't replace the existing mechanism" note.
    void RecordJumpFrom(CursorPos pos);

    // Full jumplist (Ctrl-O/Ctrl-I), Vim's list+index model: pushes `pos`
    // (in buffer `buffer_id`) onto the current pane's jumplist, truncating
    // any forward ("Ctrl-I-able") history past the current index first,
    // same as a new undo-able edit truncates redo history.
    void PushJump(CursorPos pos, int buffer_id);
    // Ctrl-O / Ctrl-I: step backward/forward through the current pane's
    // jumplist, switching buffers if the landed-on entry belongs to a
    // different one. No-ops at either end of the list, matching Vim's
    // silent (bell-only) behavior there.
    void JumpListBack();
    void JumpListForward();

    // Ctrl-C Ctrl-C in a .org buffer: runs the same org-babel
    // "execute the source block at the cursor" machinery :MepOrgBabelExecute
    // already calls (mep.org_babel_execute(), registered by src/main.cpp's
    // embedded Lua) -- looked up in lua_commands_ (the same registry the
    // ':' command-line's own Lua-command fallback consults) and invoked
    // directly, rather than constructing and feeding a literal
    // ":MepOrgBabelExecute" string through the full command-line parser.
    // A no-op in a non-.org buffer, or (mep_org_src_block_at's own
    // existing "nil if not in a block" handling) when the cursor isn't
    // actually inside a #+begin_src block -- neither case is re-checked
    // here, avoiding a second copy of that logic in C++.
    void TryRunOrgBabelAtCursor();

    // Ctrl-C Ctrl-E <format_key>: dispatches to whichever MepOrgExport*
    // Lua command `format_key` selects (see the .cpp for the exact
    // letter->command mapping), the same lua_commands_ lookup +
    // CallRefWithString pattern TryRunOrgBabelAtCursor uses just above.
    // A no-op in a non-.org buffer or for an unrecognized letter --
    // silently absorbed rather than erroring, matching how an
    // unrecognized key after pending_ctrl_w_/pending_g_ is also just
    // dropped.
    void TryRunOrgExport(char format_key);

    // Shifts every mark in the current buffer to account for `count` lines
    // having been inserted (count > 0) or removed (count < 0, |count| lines
    // gone) starting at row `at_row` -- call *after* the underlying
    // Buf().lines.insert/erase so LineCount() already reflects the new
    // state. A mark pointing strictly inside a deleted range clamps to
    // `at_row` rather than going stale or out of bounds (VIM_PARITY_PLAN.md
    // Phase 5's noted stretch goal: marks otherwise just sit at their
    // original {row, col} snapshot and drift out from under the text).
    void ShiftMarksForLineEdit(int at_row, int count);
    /**
     * @brief Shifts a named buffer's marks for a line insert/delete, rather than the active one's.
     * @param buf The buffer whose marks to move.
     * @param at_row The row lines were inserted at / removed from.
     * @param count Lines inserted (positive) or removed (negative).
     *
     * The by-id editing paths need this for the same reason the folds do
     * (see the ShiftFoldsForLineEdit overload below): ReplaceLinesAt,
     * ReplaceLinesForLua -- which every Org command is built on -- and
     * InsertTextAt all change the line count without going through
     * Buf().
     */
    void ShiftMarksForLineEdit(Buffer &buf, int at_row, int count);
    /**
     * @brief Shifts a buffer's marks after its whole line vector was swapped for another.
     * @param buf The buffer, with `lines` already holding the new text.
     * @param before The line vector that was just replaced.
     *
     * Undo and redo, recovered the same way ShiftFoldsForTextSwap does
     * it: the first row the two versions disagree on, and the line-count
     * difference as the edit there. Without it, deleting lines and
     * undoing left every mark below the deletion that many rows above
     * its own text -- so `a jumped somewhere the user never set it,
     * and so did every jump, change-list and visual-reselect position
     * built on the same marks.
     */
    void ShiftMarksForTextSwap(Buffer &buf, const std::vector<std::string> &before);

    // Same idea as ShiftMarksForLineEdit, but for Buf().folds' row ranges
    // (org src-block/headline folds included). Without this, a fold's
    // start_row/end_row only gets corrected the next time a z-fold command
    // runs RecomputeOrgFolds(); any edit in between leaves it pointing at
    // the wrong rows, which made j/k appear to stick or need a second
    // press right at a now-misaligned block boundary.
    void ShiftFoldsForLineEdit(int at_row, int count);
    /**
     * @brief Shifts a named buffer's folds for a line insert/delete, rather than the active one's.
     * @param buf The buffer whose folds to move.
     * @param at_row The row lines were inserted at / removed from.
     * @param count Lines inserted (positive) or removed (negative).
     *
     * Every path that edits a buffer by id rather than through Buf()
     * needs this: ReplaceLinesAt/ReplaceLinesForLua (which the whole
     * org-mode family of commands is built on -- logbook entries,
     * property drawers, subtree promotion, TODO cycling -- plus Lua's
     * mep.set_lines and mepml's result blocks), and InsertTextAt. None
     * of them shifted folds, so any one of them that changed the line
     * count left every fold below it pointing that many rows off the
     * text it was made for.
     */
    void ShiftFoldsForLineEdit(Buffer &buf, int at_row, int count);
    /**
     * @brief Shifts a buffer's folds after its whole line vector was swapped for another.
     * @param buf The buffer, with `lines` already holding the new text.
     * @param before The line vector that was just replaced.
     *
     * Undo and redo don't present as an (at_row, count) edit -- they
     * replace the text outright -- so the shift is recovered by finding
     * the first row the two versions disagree on and treating the line-
     * count difference as an insert/delete there. For the contiguous
     * insert or delete an undo almost always is, that is exactly the
     * edit that was undone, run backwards.
     *
     * This is the "folds became offset" bug: deleting four lines shifted
     * the folds up correctly, and undoing it put the four lines back
     * without putting the folds back, so every fold below the deletion
     * sat four rows above its own text from then on.
     */
    void ShiftFoldsForTextSwap(Buffer &buf, const std::vector<std::string> &before);
    /**
     * @brief Moves a buffer's folds across a replaced run of lines, by each fold's own text where it can.
     * @param buf The buffer, with `lines` already holding the new text.
     * @param anchors One anchor per fold, taken *before* the edit (FoldAnchorsFor).
     * @param at_row The first row of the replaced run.
     * @param removed How many lines the run had.
     * @param inserted How many lines replaced them.
     *
     * The two-step arithmetic this grew out of (the delete, then the
     * insert) cannot answer for a replacement that covers a fold whole --
     * and :Format rewrites an entire file as exactly that, so every fold
     * in it simply disappeared. Looking each fold up by its own first and
     * last line instead survives that (and a reformat that moved it), and
     * falls back to the arithmetic when the fold's own text is what got
     * rewritten. See ShiftFoldListForReplace in folds.h for the rule.
     */
    void ShiftFoldsForReplace(Buffer &buf, const std::vector<FoldAnchor> &anchors, int at_row, int removed,
                              int inserted);

    // Same idea as ShiftMarksForLineEdit/ShiftFoldsForLineEdit, but for the
    // current buffer's decorations (every namespace: syntax highlighting,
    // spell squiggles, LSP diagnostics, colorizer swatches, git gutter, ...).
    // Each Decoration carries an absolute `row`; without this a line
    // inserted/removed above a decoration leaves every decoration below it
    // pointing at the wrong line, so syntax colors land on the wrong (or a
    // now-blank) row and read as uncolored until the next debounced
    // mep.syntax_highlight() rebuild catches up -- the "text reverts to white
    // while I delete lines" symptom. Shifting here keeps colors glued to
    // their text through an edit, independent of that rebuild's timing.
    // Decorations that lived on a deleted line are dropped (their text is
    // gone); a later rebuild re-adds whatever the new content warrants. Call
    // *after* the underlying Buf().lines.insert/erase, same as the two above.
    void ShiftDecorationsForLineEdit(int at_row, int count);

    int LineLen(int row) const;
    void ClampCursor();

    void InsertChar(int codepoint);
    // auto_indent (interactive Enter only, not paste/streamed text) gives the
    // new line the leading whitespace mepindent::ComputeNewlineIndent derives
    // from the split line and the buffer's filetype. Inserted straight into the
    // buffer rather than as recorded keystrokes, so macro/`.`-repeat re-derive
    // it from context instead of double-applying it.
    void InsertNewline(bool auto_indent = false);
    // Called after a ':' is typed in Insert mode: if the current line is a
    // Python else/elif/except/finally clause, snap its indentation one level
    // out (mepindent::ReindentDedentKeyword). No-op otherwise.
    void ReindentDedentClause();
    // Insert-mode Backspace/Delete. In a line's leading whitespace both eat a
    // whole soft tab per press while `:set smarttab` is on (smart_tab_) -- mep
    // indents with four spaces, and taking them out should cost one press, not
    // four -- and a single character everywhere else.
    void Backspace();
    void DeleteForward();

    void PushUndo();
    // PushUndo for a given buffer (PushUndo is PushUndoIn(Buf())).
    void PushUndoIn(Buffer &buf);

    // Notebook internals (see the public Notebook* block above).
    NotebookSession *GetNotebookMutable(int buffer_id);
    // The session's cells read off its buffer: `# %%` markers or knitr chunks.
    std::vector<NotebookCellSpan> NotebookScan(const NotebookSession &sess) const;
    // Rmd: each code cell runs on the kernel its chunk engine names.
    void NotebookApplyRmdKernels(NotebookSession &sess);
    std::string NotebookOutputCachePath(int buffer_id) const;
    int NotebookInsertRmdChunk(int cell_index, bool below);
    void NotebookSyncFromText(NotebookSession &sess);
    void NotebookRebuildSlotCache(NotebookSession &sess);
    // Starts (if needed) the resident process for a Python/Protocol
    // kernel and returns its state; nullptr for an unregistered name or a
    // Script kernel (which has no resident process).
    NotebookSession::KernelProc *NotebookEnsureKernel(NotebookSession &sess, const std::string &kernel_name);
    void NotebookPumpQueue(NotebookSession &sess);
    void NotebookHandleKernelLine(int buffer_id, const std::string &kernel_name, int generation, const std::string &line);
    void NotebookKernelExited(int buffer_id, const std::string &kernel_name, int generation, int code);
    // Script-mode per-cell process callbacks, matched to the in-flight
    // request by (uid, request_id) so a cell re-run after a kill can't
    // receive the old process's tail.
    void NotebookScriptOutput(int buffer_id, int uid, int request_id, const char *stream, const std::string &line);
    void NotebookScriptExited(int buffer_id, int uid, int request_id, int code);
    void NotebookFinishRunning(NotebookSession &sess, NotebookCell &cell);
    void NotebookFailRunning(NotebookSession &sess, const std::string &reason);
    void NotebookFailRunningCell(NotebookCell &cell, const std::string &reason);
    void NotebookExportFigures(NotebookSession &sess, const NotebookCell &cell);
    // "<doc dir>/<fig.path><label>-": a chunk's figure names minus the
    // plot number and ".png"; "" when its plots aren't exported.
    std::string NotebookFigureBase(int buffer_id, int cell_index);
    void NotebookKillKernels(NotebookSession &sess);
    std::string NotebookKernelCwd(int buffer_id);
    std::string notebook_python_ = "python3";
    std::string notebook_fig_path_ = "figures/";
    int notebook_figure_pane_id_ = -1;   // the split NotebookOpenFigure opened, reused while it lives
    std::unordered_set<std::string> notebook_exported_figures_;   // files NotebookExportFigures wrote: the only ones it removes
    // Kernel registry (SetNotebookKernels). Starts with just the built-in
    // python3 kernel so a notebook works before kBuiltinNotebook's Lua
    // has pushed mep.opt.notebook_kernels.
    std::vector<NotebookKernelSpec> notebook_kernels_ = {
        {"python3", "Python 3", "py", {}, NotebookKernelSpec::Mode::Python}};
    // Every kernel configured, runnable here or not: tells "R isn't on
    // PATH" apart from a kernel name nobody registered.
    std::vector<NotebookKernelSpec> notebook_kernels_configured_;
    // The renderer's current font metrics (SetRenderCharMetrics), in
    // pixels. Defaults match the built-in font at its default size so
    // anything measuring a texture's reserved height before the first
    // frame is drawn (and the headless tests, which never draw one)
    // still gets a sane answer.
    double render_char_width_ = kNotebookDefaultCharAspect * 22.0;
    double render_line_height_ = 22.0;
    // See SetHtmlMeasureHook; unset (a headless build, a test) leaves html
    // results as their source text.
    std::function<int(const std::string &, const std::string &, int)> html_measure_;

    // Shared by Visual mode's d/x/y and the menu-bar Copy/Cut: operates on
    // the current selection, or the current line if there is none.
    void ApplyOperatorToSelectionOrCurrentLine(char op);

    // Returns the raw pending count (0 if none was typed) and resets it.
    // 0 vs. unset matters: e.g. bare `G` goes to the last line but `5G`
    // goes to line 5, so callers that treat the count as an absolute line
    // number (G, gg) need to distinguish "no count" from "count of 1"
    // themselves, while callers that just repeat a motion N times can use
    // std::max(1, TakeRawCount()).
    int TakeRawCount();

    // Returns the pending register spec (0 = none typed, meaning
    // "unnamed") and whether it was uppercase (append), resetting both.
    void TakeRegisterSpec(char *name, bool *append);
    // Register `name` if nonzero, else the unnamed register. "+ and "*
    // (the system clipboard) both resolve to the unnamed register: mep
    // keeps the unnamed register and the system clipboard in lockstep
    // (Vim's `clipboard=unnamedplus`), so the three are one and the same
    // -- see SyncUnnamedToSystemClipboard / PullSystemClipboard.
    Register &RegisterFor(char name);

    // Pushes the unnamed register's current text to the system clipboard.
    // Called after every write to registers_['"'] (YankRange,
    // ApplyVisualBlockOperator, the hover-doc yank) -- the one place the
    // "unnamed == system clipboard" invariant is maintained from mep's
    // side. Remembers what it pushed (clipboard_synced_text_) so
    // PullSystemClipboard can tell "still ours" from "changed elsewhere".
    void SyncUnnamedToSystemClipboard();
    // The other direction: if the system clipboard holds something other
    // than what mep last pushed (i.e. another app copied since), replace
    // the unnamed register with it -- charwise, or linewise when the text
    // ends in a newline, the same heuristic Vim applies to "* / "+.
    // Called before every read of the unnamed register (p/P, Ctrl-R,
    // Ctrl-Shift-V, terminal paste). A no-op when the clipboard is empty
    // or unchanged, so a blockwise/linewise yank made in mep keeps its
    // shape across a round-trip.
    void PullSystemClipboard();
    // Text of register `name` for an Insert/cmdline-mode Ctrl-R: pulls the
    // system clipboard first when `name` resolves to the unnamed register,
    // and normalizes an uppercase name to its lowercase register. Returns
    // "" for a name that isn't a register mep knows.
    std::string RegisterTextForPaste(int name);
    // Feeds `text` through ProcessInsertKey one codepoint at a time ('\n'
    // as kReplayEnter), i.e. "as if typed": it lands in macro/`.` recording
    // like ordinary typing, and picks up InsertNewline's auto-indent the
    // same way Vim's own Ctrl-R (not Ctrl-R Ctrl-O) does. Used by Insert-
    // mode Ctrl-R {reg} and Ctrl-Shift-V.
    void InsertTextAsTyped(const std::string &text);

    // Resolves a single-key motion (everything in Phase 1 of
    // VIM_PARITY_PLAN.md except the multi-key f/F/t/T and g-prefixed ones,
    // which DispatchNormalKey handles inline since they need an extra
    // pending state of their own). Shared between standalone motion
    // dispatch (moves the real cursor) and operator-pending dispatch
    // (computes a target from a hypothetical start) so the two, and Visual
    // mode's own motion handling, can't drift out of sync. Returns false
    // for an unrecognized key. `inclusive` is set true for motions where,
    // as an operator target, the character *under* `target` should be
    // included (e.g. `e`) rather than excluded (the default, e.g. `w`).
    bool ResolveMotion(char c, CursorPos from, int count, CursorPos *target, bool *linewise, bool *inclusive) const;

    // Resolves f/F/t/T: find `ch` on the current line, `count`'th
    // occurrence, in the direction implied by `cmd`. Returns false if
    // there's no such occurrence (the find fails and any pending operator
    // is cancelled, matching Vim).
    bool ResolveFind(char cmd, CursorPos from, char ch, int count, CursorPos *target) const;

    // Resolves a text object: `scope` is 'i' (inner) or 'a' (around),
    // `obj` names the object itself (w/W/"/'/`/(/)/b/{/}/B/[/]/</>/p).
    // Returns false for an unrecognized or unmatched object (e.g. `di"` on
    // a line with no quotes) -- callers should then leave the buffer
    // untouched, matching Vim's "operator just cancels" behavior.
    // Paragraph objects honor count; other objects currently consume it
    // without extending their range.
    bool ResolveTextObject(char scope, char obj, CursorPos cursor, CursorPos *start, CursorPos *end,
                            bool *linewise, int count = 1) const;
    void WordObjectRange(CursorPos cursor, bool around, bool big, CursorPos *start, CursorPos *end) const;
    bool QuoteObjectRange(CursorPos cursor, char quote, bool around, CursorPos *start, CursorPos *end) const;
    bool BracketObjectRange(CursorPos cursor, char open_c, char close_c, bool around, CursorPos *start,
                             CursorPos *end) const;
    bool ParagraphObjectRange(CursorPos cursor, bool around, CursorPos *start, CursorPos *end,
                              int count = 1, int direction = 1) const;
    // Finds the bracket pair enclosing (or, if the cursor sits exactly on
    // one, starting at) `cursor`, honoring nesting depth. Shared by %'s
    // motion (which searches forward from the cursor for the *nearest*
    // bracket rather than the *enclosing* one, so doesn't use this) and by
    // BracketObjectRange above.
    bool FindEnclosingBracketPair(CursorPos cursor, char open_c, char close_c, CursorPos *open_pos,
                                   CursorPos *close_pos) const;

    // Motion primitives. `linewise` is set to true when the motion should
    // be treated as a whole-line range by an operator (gg/G/j/k).
    // word (alnum/'_' runs and punctuation runs are separate words) vs.
    // WORD (only whitespace separates words) both cross line boundaries at
    // end/start of line, matching Vim.
    CursorPos MoveWordForward(CursorPos from) const;
    CursorPos MoveWordBackward(CursorPos from) const;
    CursorPos MoveWORDForward(CursorPos from) const;
    CursorPos MoveWORDBackward(CursorPos from) const;
    // `big` selects WORD- vs word-boundaries for `e`/`ge`.
    CursorPos MoveWordEndForward(CursorPos from, bool big) const;
    CursorPos MoveWordEndBackward(CursorPos from, bool big) const;
    CursorPos FirstNonBlank(int row) const;
    CursorPos MoveParagraphForward(CursorPos from) const;
    CursorPos MoveParagraphBackward(CursorPos from) const;
    // ( / ): sentence motions. Vim's sentence definition: a sentence ends
    // at '.', '!', or '?', optionally followed by any number of closing
    // ')', ']', '"', '\'' characters, followed by end-of-line or a space/
    // tab -- landing on the first non-blank character of the next
    // sentence. A blank line is also a sentence (and paragraph) boundary.
    // Modeled directly on MoveParagraphForward/Backward above (same
    // row/col walking style, same count-handling in ResolveMotion).
    CursorPos MoveSentenceForward(CursorPos from) const;
    CursorPos MoveSentenceBackward(CursorPos from) const;
    // Shared scan used by both directions above: finds the start of the
    // next sentence at-or-after `from` (the boundary-matching pattern is
    // awkward to scan right-to-left but trivial left-to-right, so
    // MoveSentenceBackward walks this forward from the top of the buffer
    // instead of implementing a separate backward matcher).
    CursorPos NextSentenceStart(CursorPos from) const;
    CursorPos MoveMatchingBracket(CursorPos from) const;

    // Applies operator `op` ('d', 'y', 'c', 'u'/'U' for gu/gU, '>'/'<' for
    // indent/dedent, or 'q' for gq) over the half-open charwise range
    // [start, end) on a single line (or spanning lines), or the inclusive
    // line range [start.row, end.row] when `linewise` is true ('>'/'<'/'q'
    // always treat it as a line range regardless of `linewise`, matching
    // Vim).
    void ApplyOperator(char op, CursorPos start, CursorPos end, bool linewise);
    void DeleteRange(CursorPos start, CursorPos end, bool linewise);
    // Writes into register `reg_name` (0 = unnamed) -- replacing its
    // contents, or appending if `append` (Vim's "A vs. "a) -- and mirrors
    // the final result into the unnamed register too, exactly as Vim does
    // regardless of which named register (if any) was targeted.
    void YankRange(CursorPos start, CursorPos end, bool linewise, char reg_name = 0, bool append = false);
    // Shared charwise/linewise substring-joining logic behind both
    // YankRange and the public CurrentVisualSelectionText() -- factored
    // out so the two can't silently diverge. `end` follows YankRange's
    // own convention: exclusive column for charwise, inclusive row for
    // linewise.
    std::string ExtractRangeText(CursorPos start, CursorPos end, bool linewise) const;
    // Per-character case transform over a range shaped the same way as
    // DeleteRange/YankRange above. `mode`: 'u' lowercase, 'U' uppercase,
    // '~' toggle.
    void ApplyCaseChange(CursorPos start, CursorPos end, bool linewise, char mode);
    // Indents (levels > 0) or dedents (levels < 0) lines [start_row,
    // end_row] by |levels| shiftwidths (a fixed 4 spaces -- no
    // 'shiftwidth'/'expandtab'/tabstop configuration).
    void IndentLines(int start_row, int end_row, int levels);
    // gc (Visual mode): comments out lines [start_row, end_row], or
    // uncomments them when every non-blank line in the range is already
    // commented -- commentary.vim's own toggle, applied to the whole
    // range at once rather than line by line. The marker comes from the
    // buffer's file extension (a fixed table in editor.cpp, covering
    // line-comment languages plus the few whose only single-line form is
    // a block comment); a filetype with no known marker is left untouched
    // with a status message saying so. Blank lines are skipped, and the
    // added markers all line up on the range's smallest indent so the
    // block keeps its shape.
    void ToggleCommentLines(int start_row, int end_row);
    // gq: reflows [start_row, end_row] to wrap at text_width_ columns
    // (":set textwidth="/"tw=", default 80), one blank-line-delimited
    // paragraph at a time, reusing each paragraph's first line's indent
    // for every wrapped line.
    void FormatLines(int start_row, int end_row);
    // J/gJ: joins [count, or 2 if unset] lines starting at the cursor.
    // with_space controls whether a single space is inserted at the join
    // point (J) or not (gJ); leading whitespace on each joined-in line is
    // stripped either way.
    void JoinLines(int count, bool with_space);
    // Ctrl-J/Ctrl-K: moves rows [first, last] by `delta` rows (down when
    // positive), as far as the buffer allows, carrying the cursor (and a
    // Visual selection) with the moved lines. Returns how far they moved.
    int MoveLines(int first, int last, int delta);
    // The Normal/Visual entry point: the cursor's line, or the selected rows.
    void MoveLinesAtCursor(int delta);
    // Splices possibly-multi-line `text` into the buffer at `pos`; returns
    // the position just past the inserted text. Shared by PasteAfter/
    // PasteBefore's charwise branch.
    CursorPos InsertCharwiseTextAt(CursorPos pos, const std::string &text);
    void PasteAfter(int count = 1, char reg_name = 0);
    void PasteBefore(int count = 1, char reg_name = 0);

    // `:set pasteindent` (paste_indent_) needs to know what indent a paste is
    // landing on: row `row`'s own indent, for every kind of paste -- whole
    // lines before (`P`) or after (`p`) it, a charwise p/P spliced into it, and
    // an Insert-mode paste at the cursor alike. That is Vim's `]p` rule, and
    // deliberately NOT "the indent a new line there would get"
    // (mepindent::ComputeNewlineIndent): that would land a body pasted under a
    // Python `def foo():` inside it, but it would also silently shift `yyp` --
    // duplicating a line that ends in ':' one level deeper, and one that starts
    // with `return` one level out. Aligning with the line you paste onto is the
    // rule that never rewrites a duplicate.
    //
    // Emphatically the whole row's indent rather than just the whitespace
    // *before the insertion point*, which is what this used to answer for a
    // spliced paste: a cursor anywhere inside a line's indent (column 0 of an
    // indented line -- a mouse click, `0`, arrowing down a column -- is the
    // everyday case) then made the target one or two stray spaces instead of
    // the line's real indent, and the whole block came in that far from the
    // margin. mepindent::PasteSpliceCol is the other half of that fix.
    //
    // It never looks past the row it is given, so a paste on a blank line goes
    // to that line's own column.
    std::string PasteTargetIndent(int row) const;
    // mepindent::ReindentPastedText while `:set pasteindent` is on (the
    // default), `text` byte for byte while it is off -- the one place every
    // paste path asks the question, so the option can't be honored in one and
    // forgotten in another.
    std::string ReindentedForPaste(const std::string &text, const std::string &target_indent,
                                   bool indent_first_line) const;

    // Ctrl-D/Ctrl-U (half a screen) and Ctrl-F/Ctrl-B (a full screen):
    // scroll the current pane, carrying the cursor along by the same
    // number of lines so it stays at roughly the same screen row.
    void ScrollHalfPage(bool down);
    void ScrollFullPage(bool down);
    // zz/zt/zb: reposition the view so the cursor's line ends up
    // centered/at the top/at the bottom, without moving the cursor itself.
    void ScrollCursorTo(char where);

    // Mouse-wheel/trackpad scrolling, dispatched once per frame from
    // HandleInput() (before the mode-specific handler, so it applies
    // regardless of which sub-mode the current content type is in --
    // e.g. OfficeNormal/Insert/Visual all get the same office scroll
    // behavior). `dx`/`dy` are this frame's raw GetMouseWheelMoveV()
    // components -- fractional for a trackpad's smooth scroll, closer to
    // +/-1 per notch for a real mouse wheel. Every content type reuses
    // whatever single-step primitive its own keyboard handler already
    // uses (StepVisibleRow, goto_page, pan clamps, etc.) so wheel
    // scrolling can never drift out of sync with keyboard scrolling.
    void HandleMouseWheel(float dx, float dy);
    // The mode_-driven switch HandleMouseWheel used to *be*, split out so
    // the hover-targeting wrapper above can run it against a pane that
    // isn't the focused one (see SetWheelHoverTarget). Reads mode_ and
    // CurPane() exactly as before -- the wrapper retargets both for the
    // duration of the call and puts them back afterwards, so every
    // WheelScroll* below keeps its single "whatever is current" source of
    // truth rather than each growing a pane_id parameter.
    void DispatchMouseWheel(float dx, float dy);
    // What mode_ would be if focus landed on a pane showing `buffer_id` --
    // the same buffer-type ladder SyncModeToActivePaneBuffer walks, minus
    // its side effects (that one resets sidebar_pane_cursor_, resumes
    // PdfAnnotate, etc., none of which may happen to a window the user is
    // merely pointing at). Only ever used to pick which WheelScroll*
    // applies, so it always answers with a content type's *normal* mode --
    // an insert/visual sub-mode scrolls identically anyway.
    Mode WheelModeForBuffer(int buffer_id) const;
    // Whether a wheel gesture is allowed to retarget to the hovered window
    // at all. False while a modal overlay owns input (the command line, a
    // picker, a prompt, whichkey, hint/quickjump labels ...): those draw
    // over the panes, so the pane under the pointer isn't meaningfully
    // "the window you're pointing at", and they already swallow the wheel
    // today via DispatchMouseWheel's own `default:` case.
    bool WheelHoverRetargetAllowed() const;

    // --- Pane::scroll_sub plumbing (ScrollFigureStep's own helpers) -----
    //
    // Everything below counts in *visual slots* (line-heights) measured
    // from the view's top edge, which is (scroll_row, scroll_sub): the
    // top row's own first `scroll_sub` slots are above the pane. They
    // walk the buffer one drawn row at a time exactly the way DrawPane's
    // row loop and its cursor-Y lookup do (main.cpp), so a closed fold or
    // a multi-row LaTeX fragment costs the one slot it is drawn as rather
    // than its raw row span.
    /**
     * @brief Returns where `row`'s top edge sits relative to a pane's top edge, in visual slots
     * (negative above it). The walk stops once past +/-`cap`, so a far-off row costs a bounded
     * walk; the result is then only known to be beyond `cap` in that direction.
     * @param pane The pane whose scroll position the offset is measured from.
     * @param buf The buffer `row` belongs to.
     * @param row The buffer row to locate.
     * @param wrap_cols The pane's soft-wrap budget in characters; 0 disables wrap-aware counting.
     * @param cap The magnitude to stop walking at. The result is not clamped to it.
     * @return The slot offset of `row`'s top edge from the pane's own top edge.
     */
    int PaneSlotOffsetOfRow(const Pane &pane, const Buffer &buf, int row, int wrap_cols, int cap) const;
    /**
     * @brief Returns the previous row DrawPane would draw before `row`, rewinding into a closed
     * fold's start row or a rendered LaTeX fragment's start row when the step lands inside one.
     * @param pane The pane being walked (its cursor row resolves the LaTeX reveal rule).
     * @param buf The buffer `row` belongs to.
     * @param row The row to step from.
     * @return The previous drawn row, or 0 at the top of the buffer.
     */
    int PanePrevDrawnRow(const Pane &pane, const Buffer &buf, int row) const;
    /**
     * @brief Moves a pane's view by `slots` visual lines (negative = back up), walking through a
     * tall row's own slots via Pane::scroll_sub and stopping at either end of the buffer.
     * @param pane The pane to scroll.
     * @param buf The pane's buffer.
     * @param slots How many visual lines to move; negative scrolls back.
     * @param wrap_cols The pane's soft-wrap budget in characters; 0 disables wrap-aware counting.
     * @return True if the view moved at all.
     */
    bool ScrollPaneBySlots(Pane &pane, const Buffer &buf, int slots, int wrap_cols);
    /**
     * @brief Sets a pane's view top to `row` plus `sub` scrolled-off slots, keeping
     * Pane::scroll_sub_row paired with it.
     * @param pane The pane to reposition.
     * @param row The row to put at the top of the pane.
     * @param sub How many of that row's own leading slots are scrolled off above the pane.
     */
    void SetPaneScrollTop(Pane &pane, int row, int sub);

    // Accumulates fractional wheel input into whole-unit steps for a
    // content type whose scroll position is fundamentally discrete (a
    // text/paragraph/grid row or column, not a pixel offset) -- without
    // this, most individual trackpad-scroll frames contribute less than
    // one line and would otherwise round away to nothing, making a slow
    // two-finger swipe feel unresponsive. `accum` is one of the
    // wheel_accum_*_ members below; `delta` is the raw wheel component;
    // `units_per_notch` is how many rows/cols one full mouse-wheel notch
    // (a delta of 1.0) should move. Returns the (possibly zero) whole
    // number of steps to apply this frame and leaves the leftover
    // fraction in `accum` for next frame.
    int WheelSteps(float &accum, float delta, float units_per_notch);
    void WheelScrollTextBuffer(float dx, float dy);
    void WheelScrollOffice(float dx, float dy);
    void WheelScrollSheet(float dx, float dy);
    void WheelScrollPdf(float dx, float dy);
    void WheelScrollImage(float dx, float dy);
    void WheelScrollHtml(float dx, float dy);
    void WheelScrollTerminal(float dy);
    // Scrolls the focused sidebar's scroll_offset directly (not the
    // cursor -- same "wheel pans the view, arrow keys/j/k move the
    // cursor" split every other WheelScroll* above already follows).
    // Clamped only against total row count here; the real bound
    // (total - visible_lines) gets applied next frame by
    // UpdateScrollForSidebar, the same lag ScrollHalfPage/ScrollFullPage's
    // own doc comment already accepts for pane scrolling.
    void WheelScrollSidebar(float dy);
    // Shared body of WheelScrollSidebar/WheelScrollSidebarPane, also
    // called directly by HandleMouseWheel for a sidebar the mouse is
    // merely hovering over (a sidebar is a window too, and docked
    // sidebars sit outside every pane rect so hover targeting has to name
    // them separately -- see SetWheelHoverTarget).
    void WheelScrollSidebarById(int sidebar_id, float dy);
    // Same as WheelScrollSidebar, for Mode::SidebarPane's pane-hosted view
    // (SidebarIdForPaneBuffer(CurPane().buffer_id) instead of
    // focused_sidebar_id_) -- shares its scroll_offset field and wheel_accum_
    // sidebar_ accumulator since the two modes are never active at once.
    void WheelScrollSidebarPane(float dy);
    // Fractional-notch carry-over for each discrete-stepping content
    // type's WheelScroll* above -- see WheelSteps' own comment. Pixel-
    // based content (Pdf/Image/Html scroll_y/pan_x/pan_y) needs no
    // accumulator since it can apply a fractional wheel delta directly.
    float wheel_accum_text_row_ = 0.0f, wheel_accum_text_col_ = 0.0f;
    float wheel_accum_office_para_ = 0.0f, wheel_accum_office_col_ = 0.0f;
    float wheel_accum_sheet_row_ = 0.0f, wheel_accum_sheet_col_ = 0.0f;
    float wheel_accum_term_ = 0.0f;
    float wheel_accum_sidebar_ = 0.0f;
    // Hover targets for this frame's wheel gesture -- see
    // SetWheelHoverTarget's own comment. Not persisted with a session:
    // main.cpp rewrites both every frame.
    int wheel_hover_pane_id_ = -1;
    int wheel_hover_sidebar_id_ = -1;
    // Ctrl-A/Ctrl-X: adds `delta` (negative for Ctrl-X) to the first
    // number at or after the cursor on the current line, preserving
    // leading-zero padding the way Vim's default nrformats does, and
    // leaving the cursor on the number's last digit. A no-op if the line
    // has no number from the cursor onward.
    void IncrementNumberAtCursor(long long delta);

    void ExecuteCommandLine(const std::string &cmd);
    // :normal/:norm {keys} -- runs `keys` as literal Normal-mode input via
    // the same ProcessNormalKey/ProcessInsertKey path real keystrokes use
    // (see Phase 7's repeat/macro machinery), so it composes with counts,
    // operators, registers, etc. for free. If `keys` leaves Insert mode
    // open (no closing Escape) or Visual mode active, closes it out at the
    // end, matching Vim. Doesn't support entering/driving Visual mode
    // itself: HandleVisualInput is a separate dispatch loop not wired into
    // Process*Key (see Phase 9's "known gap" note), so a `:normal v...`
    // sequence enters Visual via 'v' but the keys after it are dropped and
    // Visual mode is closed back out rather than acted on.
    void RunNormalKeys(const std::string &keys);

    // Ex-command range/address parsing, shared by :s/:g/:v/:d/:y/:m/:t.
    // `pos` is advanced past whatever was consumed; returns false (leaving
    // `pos` untouched) when nothing at `pos` looks like an address/range at
    // all, so callers can cleanly fall back to the legacy name/args dispatch
    // for ordinary commands (":w", ":tabnew", ...) that happen to start with
    // a letter one of the range-taking commands also uses (":sp"/":vs" vs.
    // ":s"/":v", ":tabnew" vs. ":t").
    bool ParseExAddress(const std::string &cmd, size_t &pos, int *row) const;
    bool ParseExRange(const std::string &cmd, size_t &pos, int *start_row, int *end_row) const;
    // :s/:pattern/replacement/[g] over lines [start_row, end_row] (0-indexed,
    // inclusive). Plain substring match, same as Phase 4's search -- no
    // regex, so no backreferences in `replacement` either.
    void ExSubstitute(int start_row, int end_row, const std::string &pattern, const std::string &replacement,
                       bool global_flag);
    // :g/pattern/{cmd} (invert=false) or :v/pattern/{cmd} / :g!/pattern/{cmd}
    // (invert=true), over lines [start_row, end_row]. Snapshots matching row
    // indices up front, then runs `subcmd` (via a recursive
    // ExecuteCommandLine call) on each with the cursor positioned there,
    // tracking the running line-count delta so later snapshotted rows still
    // land correctly after earlier ones insert/delete lines.
    void ExGlobal(int start_row, int end_row, bool invert, const std::string &pattern, const std::string &subcmd);
    // :m{addr} (move, is_copy=false) / :t{addr} a.k.a. :co (copy,
    // is_copy=true). `dest_row` is 0-indexed "insert after this row";
    // -1 means "insert before row 0" (Vim's address 0 for these two
    // commands specifically).
    void ExMoveOrCopy(int start_row, int end_row, int dest_row, bool is_copy);

    // :q/:q!  -- close the active pane, or quit the application if it's the
    // only pane left anywhere (matching Vim: :q on the last window quits).
    // Refuses (unless force) when the active buffer has unsaved changes.
    void QuitCurrent(bool force);
    // :qa/:qa!  -- quit unconditionally, refusing (unless force) if any
    // buffer anywhere has unsaved changes.
    void QuitAll(bool force);
    bool IsOnlyPaneOverall() const;
    bool AnyBufferModified() const;
    // Index into buffers_ of the first buffer :qa would refuse to quit over
    // (modified, not deleted, actually savable), or -1 if none. Shares the
    // exact skip set with AnyBufferModified so the two never disagree.
    int FirstModifiedBufferId() const;
    // The one predicate the whole quit machinery (FirstModifiedBufferId,
    // AnyBufferModified, the unsaved-buffers popup) agrees on: this buffer
    // holds unsaved changes a normal save could clear -- modified, not
    // deleted, and not BufferUnsavable (terminal/PDF/image sessions carry a
    // `modified` flag nothing can clear). Keeping every site on this one
    // method is what stops the recurring "invisible unsavable buffer blocks
    // :qa forever" class of bug.
    bool IsUnsavedForQuit(int buffer_id) const;
    // :wa  -- writes every modified buffer that has a filename. Returns
    // true only if all modified buffers were written (used to gate :wqa).
    bool WriteAllModified();
    // `force`: write even when StatDiskStamp(path) no longer matches
    // Buffer::disk, i.e. when the file was rewritten under this buffer
    // since it was read or last written. Without it such a write is
    // REFUSED (E13, nothing touched), because performing it is silent data
    // loss -- it truncates away whatever arrived in the file and leaves
    // git reporting "Already up to date" over a reverted working tree.
    // That was the reported bug. `:w!` is the deliberate override.
    bool SaveBuffer(Buffer &buf, const std::string &path, bool force = false);
    // SaveBuffer's actual writer, per buffer kind (text, image-editor PNG,
    // PDF annotations, 3D, deck, spreadsheet, office, notebook). Split out
    // so the staleness guard and the re-stamp that follows a successful
    // write each live in exactly one place instead of being repeated down
    // every one of this function's returns. Call SaveBuffer, not this.
    bool WriteBufferToPath(Buffer &buf, const std::string &path);
    // `:set pyindent`: re-indents a py/pyi buffer in place, one undo entry, on
    // its way out to disk (called by SaveBuffer before it writes, so the file
    // and the buffer on screen never disagree). A no-op -- false, nothing
    // pushed, nothing marked modified -- for every other filetype, when the
    // option is off, when the indentation is already right, and whenever
    // pyfmt::RealignIndent refuses the file (a tokenizer error, or its own
    // verification failing): a save must never be the thing that mangles a
    // buffer, so "can't do this safely" always means "leave it exactly alone".
    /**
     * @brief Re-indents a Python buffer onto mep's 4-space indent grid in place, as one undoable change.
     * @param buffer_id The id of the buffer to re-indent.
     * @return True if the buffer's text actually changed.
     */
    bool RealignPythonIndent(int buffer_id);

    // --- Buffer/pane/tab plumbing ---
    Buffer &Buf() { return buffers_[static_cast<size_t>(CurPane().buffer_id)]; }
    const Buffer &Buf() const { return buffers_[static_cast<size_t>(CurPane().buffer_id)]; }
    Pane &CurPane();
    const Pane &CurPane() const;
    SplitNode *FindNode(SplitNode *node, int pane_id) const;
    // One leaf of a session file's split tree, recorded while the tree is
    // being rebuilt and applied afterwards: LoadFile/OpenTerminalInPlace
    // both fill the *active* pane, so there has to be a whole installed
    // tree for them to be active in before any content can be loaded.
    struct PendingPaneRestore {
        int pane_id = 0;           // freshly allocated (next_pane_id_)
        int saved_pane_id = -1;    // as written last run; maps `active_pane`
        int placeholder_buffer = -1;
        // "file" | "terminal" | "empty" as written, plus "directory" --
        // derived at restore time for a saved path that turns out to be a
        // directory, i.e. a file-tree/navigator pane (see
        // DirectoryPaneBuffer). Never a kind the session file itself holds,
        // so no format version rides on it.
        std::string kind;
        std::string file;          // relative to the workspace root
        std::vector<std::string> buffer_tabs;
        int cursor_row = 0;
        int cursor_col = 0;
        int scroll_row = 0;
    };
    // Rebuilds the structure of one saved split node (fresh pane ids, one
    // placeholder empty buffer per leaf scoped to `workspace_id`), pushing
    // a PendingPaneRestore per leaf. Infallible: RestoreWorkspaceLayout
    // validates the whole tree first.
    std::unique_ptr<SplitNode> BuildSplitFromState(const Json &node, int workspace_id, const std::string &root,
                                                   const std::map<std::string, int> &tree_buffers,
                                                   std::vector<PendingPaneRestore> *pending);
    // Loads one rebuilt pane's content, with that pane focused.
    // `tree_buffers` maps an already-materialized directory to its buffer
    // (see DirectoryPaneBuffer), for the "directory" kind.
    void ApplyPaneRestore(const PendingPaneRestore &pending, const std::string &root,
                          const std::map<std::string, int> &tree_buffers, int *missing_files);
    // The buffer a file-tree pane rooted at `dir` shows, running the
    // on_directory_open hook once to create it if nothing has yet.
    int DirectoryPaneBuffer(const std::string &dir);
    // Called just before a workspace's tabs are replaced by a restore:
    // kills terminals whose pane is about to stop existing and drops the
    // untouched placeholder buffer a fresh workspace comes with, while
    // leaving every real buffer in the list.
    void ReleaseDiscardedPaneResources(int workspace_id);
    void CollectLeaves(const SplitNode *node, std::vector<int> &ids) const;
    // Same traversal as CollectLeaves, collecting each leaf's own
    // buffer_id instead of its pane id -- PaneBuffersInActiveTab's own
    // helper.
    void CollectLeafBuffers(const SplitNode *node, std::vector<int> &ids) const;
    // Same traversal again, stopping at the first leaf showing buffer_id
    // and returning its pane id (-1 if none) -- FocusPaneShowingBuffer's
    // own helper.
    int FindPaneIdForBuffer(const SplitNode *node, int buffer_id) const;
    // Shared by NavigatePaneDirection and PaneMoveBufferTabToNeighbor: the
    // best-overlap-then-nearest pane id in `direction` from `from_pane_id`,
    // or -1 if none.
    int FindNeighborPaneId(int from_pane_id, const std::string &direction) const;
    // Shared by ResizeActivePane: appends (node, child_index) for every
    // Split node on the path from `node` down to the leaf holding
    // `pane_id`, root first. Returns false (path left as-is) if `pane_id`
    // isn't found under `node`.
    bool FindPathToPane(SplitNode *node, int pane_id, std::vector<std::pair<SplitNode *, int>> &path) const;
    // Resets `node->shares` to N equal entries if it isn't already exactly
    // one per child (see SplitNode::shares).
    static void EnsureShares(SplitNode *node);
    void EnsureBufferTabSeeded(Pane &p) const;
    // Shared by MoveBufferTabToPane/SplitPaneWithBufferTab: removes
    // buffer_id from source_pane_id's own buffer_tabs (fixing up
    // buffer_tab_index/buffer_id, ClosePane()-ing source_pane_id if that
    // was its last tab) -- see its own .cpp comment for the exact
    // erase-at-the-tab's-own-index fixup rules. Returns false if buffer_id
    // isn't actually one of source_pane_id's tabs.
    bool RemoveBufferTabFromPane(int source_pane_id, int buffer_id);
    // Rebuilds a leaf's Pane list into a fresh tree per ApplyLayout's `kind`.
    std::unique_ptr<SplitNode> BuildSpiralLayout(const std::vector<Pane> &panes, bool horizontal_next) const;
    void UpdateCompletionPopup();
    void CompletionNext();
    /**
     * @brief Closes the completion menu and keeps it shut at the current word.
     */
    void DismissCompletionPopup();
    /**
     * @brief Opens the completion menu at the cursor regardless of how much has been typed.
     */
    void ForceCompletionPopup();
    /**
     * @brief Whether the current buffer is a prose/math note (org, tex, markdown).
     * @return True for those filetypes, which use the separate snippet/menu key model.
     */
    bool IsNoteBuffer() const;
    void CompletionPrev();
    void AcceptCompletion();

    void UpdateCmdlineCompletion();
    void CmdlineCompletionNext();
    void CmdlineCompletionPrev();
    void AcceptCmdlineCompletion();
    // Removes the leaf pane `pane_id` from within *node_ptr, collapsing any
    // Split node left with only one child into that child. Returns true if
    // found and removed. Must be called with a Split node, not a Leaf --
    // callers handle the "closing the tab's only pane" case separately.
    bool RemovePaneNode(std::unique_ptr<SplitNode> &node_ptr, int pane_id);
    int CreateEmptyBuffer();
    // Returns the id of the buffer for `path`, reusing an already-open
    // buffer with the same filename if there is one. Reads the file if it
    // exists; if it doesn't, starts a new empty buffer named `path` (same
    // as Vim: ":e newfile.txt" is how you create a file, it's not an
    // error). Returns -1 (with a status message set) only on an actual
    // error -- e.g. no filesystem at all under Emscripten. If not null,
    // `existed` is set to whether the file was found on disk.
    int FindOrCreateBuffer(const std::string &path, bool *existed = nullptr);
    // Read-only cousin of FindOrCreateBuffer for ActivityTodoLoad/Save:
    // the id of the live (non-deleted, non-terminal) buffer whose file is
    // `path`, comparing absolute normalized paths so "TODO.org" opened
    // from the cwd matches the panel's absolute default, across every
    // workspace (a worktree's own TODO.org is a different absolute path
    // anyway). -1 if the file isn't open.
    int FindOpenBufferForPath(const std::string &path) const;

    // `new_pane_first`: true (default, every existing caller -- :split/
    // :vsplit, the mod1 split shortcuts) puts the new pane above/left of
    // the original, matching vim's own default splitbelow/splitright-off
    // behavior; false puts it below/right instead (the new pane is still
    // the one focused either way). Used by the org-mode Run button
    // (kBuiltinRunButton, main.cpp) so its output preview opens to the
    // right of the org buffer instead of shoving it rightward.
    void SplitCurrentPane(SplitDir dir, const std::string &file_arg, bool new_pane_first = true);
    void ClosePane();
    void CyclePane(int delta);
    void TabNext();
    void TabPrevious();
    // :bnext/:bn, :bprevious/:bp/:bprev -- cycle CurPane()'s own buffer_id
    // through the flat, ids-are-indices buffers_ vector (SwitchToBufferForLua's
    // own indexing, also what mep.buffer_list()/mep.buffer_switch use),
    // wrapping at either end and skipping any buffer `:bd`/`:bdelete`
    // (BufferDelete, below) has soft-deleted -- buffers_ itself only ever
    // grows (unlike TabNext/TabPrevious's Tabs(), which can shrink via
    // :tabdelete), so this is a live filter over a stable index space,
    // not wrap arithmetic around a since-removed id.
    void BufferNext();
    void BufferPrevious();
    // :bd/:bdelete, :bd!/:bdelete! -- see Buffer::deleted's own comment
    // for why this soft-deletes (marks CurPane()'s own buffer hidden from
    // buffer_list/bnext/bprev and closes it out of every pane/tab
    // currently showing it, falling back to another open buffer or a
    // fresh empty one) rather than actually erasing from buffers_.
    // `force`: skip the unsaved-changes guard (`:bd!`), same E37
    // convention as QuitCurrent/NewBuffer/ReloadCurrentBuffer.
    void BufferDelete(bool force);
    // BufferDelete's actual body, on an explicit buffer id instead of
    // CurPane()'s -- for PaneCloseBufferTabAndDelete, which has already
    // moved CurPane() off the buffer it wants gone by the time it deletes.
    void BufferDeleteById(int target, bool force);
    // Fills `out` with the normalized rect of every pane in *node's subtree.
    void ComputeRects(const SplitNode *node, float x0, float y0, float x1, float y1,
                       std::vector<PaneRect> &out) const;

    std::vector<Buffer> buffers_;
    // Keyed by buffer_id -- one entry per open `:terminal` pane, kept even
    // after the process exits (so its scrollback stays viewable) until
    // the pane itself closes.
    std::unordered_map<int, TerminalSession> terminals_;
    // Terminals running inside mepml results (MepmlTerminalStart), kept
    // apart from terminals_: these belong to a block, not to a buffer of
    // their own, so nothing that treats a terminal buffer specially
    // (IsTerminalBuffer, ReapExitedTerminals) may see them.
    struct MepmlTermRun {
        TerminalSession sess;
        double started_at = 0.0;  // steady-clock seconds, including babel preparation when supplied
        int buffer_id = -1;
        std::string code;   // the block's command: finds the block again after edits
        int fence_row = -1;  // last known (MepmlScan keeps it current)
        int results_end = -1;
        int rows = 16, cols = 80;
        int stops = 0;  // stop requests so far (the second one kills outright)
        // A full-screen program's last frame (its alternate screen, which
        // is gone once it exits): the results if its main screen is empty.
        std::vector<std::string> alt_snapshot;
        std::vector<std::string> temp_files;  // results=exec: the program's source/binary
    };
    std::map<int, MepmlTermRun> mepml_terms_;
    // The presentation (MepmlPresentStart), and what it changed that its
    // end puts back.
    struct MepmlPresentState {
        bool active = false;
        bool fullscreen = false;
        bool caret = false;
        int source_buffer = -1;
        int view_buffer = -1;
        int pane_id = -1;
        int page = 0;
        std::vector<mepml::PresentationPage> pages;
        std::vector<std::string> source_lines;  // what `pages` were built from
        // The document's style sheets (its `//? Style:` lines, resolved):
        // the view's pages have no header of their own to name them.
        std::vector<std::string> sheet_paths;
        std::vector<std::string> inline_sheets;  // ... and its `\raw(style, ...)` blocks' texts
        std::vector<std::string> view_lines;    // what the view buffer should hold
        double next_source_check = 0.0;
        CursorPos source_cursor;
        int source_scroll = 0;
        int saved_zoomed_pane = -1;
        bool saved_zen = false;
        float saved_font_px = 0.0f;  // 0: the font was never changed
        bool autofit = false;        // full screen sizes the text to the screen
        int fit_w = -1, fit_h = -1;  // the screen size it was last sized for
        float fit_px = 0.0f;         // the text size that screen gets; a slide too full for it gets less
        float seen_px = 0.0f;        // the text size of the last frame MepmlPresentTick saw
        int wrap_cols = 0;           // the pane's text width the pages were filled to
        // Full screen: the size each slide visited settled at (smaller than
        // fit_px when it had to shrink), so going back to it is instant.
        std::map<int, float> page_px;
        std::set<int> settled;  // pages measured at their page_px and found to fit
        // Every page's maths is rendered ahead (MepmlPresentTakeWarm):
        // set when that list changes (a start, a new text size, an edit).
        bool warm_pending = false;
        // Live blocks (web pages, apps) the presentation started itself on
        // showing their slide, by source fence: its end stops them.
        std::set<int> auto_started;
        // A slide is shown only once it is ready -- every formula on it
        // rendered and, full screen, its size settled -- so its TeX source
        // is never on screen; until then the slide area is blank
        // (MepmlPresentShowing), for at most kPresentRevealWait seconds.
        bool revealed = true;
        double reveal_deadline = 0.0;
        int timed_out_page = -1;  // a page shown anyway (a formula that fails to compile)
        bool fit_checked = false;  // full screen: this page was measured and fits
        // Where the view is on a slide taller than the pane, in visual
        // lines (MepmlPresentPlaceScroll, once a frame).
        int scroll_top = 0, scroll_visible = 0, scroll_total = 0;
        std::vector<int> need_rows;                   // display formulas' first rows (org_latex_rows keys)
        std::vector<std::pair<int, int>> need_inline;  // inline formulas' (row, col_start)
    };
    MepmlPresentState present_;
    void MepmlPresentShowPage(bool keep_cursor = false);
    bool MepmlPresentMathReady() const;
    void MepmlPresentKey(int ch);  // f, r, q, + = - 0: the presentation's own keys
    void MepmlPresentUpdateReveal();
    void MepmlPresentApplyFullscreen(bool on);
    // Without a cursor the view's place is the presentation's own
    // (UpdateScrollForPane, instead of following the cursor).
    void MepmlPresentPlaceScroll(Pane &pane, const Buffer &buf, int wrap_cols, int move);
    int next_mepml_term_ = 1;
    // GUI runs (MepmlGuiStart). The backend is declared first so that it
    // outlives every run's window.
    void *native_window_handle_ = nullptr;
    std::unique_ptr<mep::gui_embed::Backend> gui_backend_;
    // Releases the keyboard of the program mep draws itself, back to mep.
    void ReleaseDrawnAppKeyboard();
    // Creates gui_backend_ on first use, telling it which chords are mep's.
    void EnsureGuiBackend();
    // Whether a chord is one of mep's mod1 mappings (Backend::SetReservedChords's terms), and running it.
    bool IsReservedChord(const std::string &key, unsigned mods) const;
    void RunReservedChord(const std::string &key, unsigned mods);
    unsigned Mod1Bit() const;  // mod1_ as a gui_embed::KeyMod bit
    struct MepmlGuiRun {
        std::unique_ptr<mep::gui_embed::EmbeddedApp> app;
        double started_at = 0.0;
        int buffer_id = -1;
        std::string code;   // finds the block again after edits
        int fence_row = -1;
        int results_end = -1;
        int rows = 20, cols = 0;
        std::string label;          // the command, for "starting ..."
        bool web = false;           // results=web: stopping is how it normally ends
        std::string snapshot_path;  // where its last picture is saved (absolute), "" = nowhere
        std::string snapshot_ref;   // ... and how the results name it
        std::vector<std::string> temp_files;
        mep::gui_embed::Rect placed;  // this frame's area (a click outside it takes the keyboard back)
        EmbeddedPointerState pointer;      // (a window mep draws itself)
        // results=web shown in mep's own web view (MepmlWebStart): the view
        // (owned by `app`), and the server whose address it waits for.
        mep::gui_embed::WebView *web_view = nullptr;
        int server_job = 0;                   // JobManager id, 0 = none (or ended)
        bool server_url = false;              // the view was pointed at the address it printed
        std::string server_failure;           // why the page never showed ("" = it did, or still might)
        std::vector<std::string> server_log;  // what the server printed (the last lines)
    };
    std::map<int, MepmlGuiRun> mepml_guis_;
    // MepmlGuiStart and MepmlWebStart: `web_url` non-null shows a web view
    // (loading *web_url, or what `server_argv` prints) instead of starting
    // `argv` as a program with a window of its own.
    int MepmlGuiStartImpl(int buffer_id, int fence_row, const std::vector<std::string> *argv,
                          const std::vector<std::string> &temp_files, const std::string *web_url,
                          const std::vector<std::string> *server_argv, double started_at);
    /** @brief A web run's server printed `line` (MepmlWebStart): the first http(s) address in it is loaded. */
    void MepmlWebServerLine(int run_id, const std::string &line);
    /** @brief A web run's server ended: before it named an address, the run ends too, with its output. */
    void MepmlWebServerExit(int run_id, int code);
    // :exec panes, keyed by buffer id (editor_exec.cpp).
    struct ExecAppSession {
        std::unique_ptr<mep::gui_embed::EmbeddedApp> app;
        std::string label;              // the command as typed, for the pane and its tab
        std::vector<std::string> argv;  // what is run (r runs it again)
        std::string handoff_exe;        // the program, for a handed-off window ("" = run through the shell)
        std::string cwd;
        mep::gui_embed::Rect placed;    // this frame's area (a click outside it takes the keyboard back)
        bool focus_when_shown = true;   // hands it the keyboard the first time its window shows
        EmbeddedPointerState pointer;        // (a window mep draws itself)
        bool web = false;               // a :Browser pane: app is a WebView of mep's own, not a program
        std::string web_url;            // ... and where it is (r opens it again there)
        bool web_theme = true;          // ... drawn in mep's colours (Ctrl-R, :BrowserTheme)
        int web_theme_epoch = -1;       // the ThemeEpoch() it was last given (-1: not yet)
    };
    // (Re)creates a :Browser pane's web view, at sess.web_url.
    bool StartBrowserApp(ExecAppSession &sess, std::string *error);
    mep::gui_embed::WebView *BrowserOf(int buffer_id);
    // Hands a :Browser pane's view the current theme, when it (or the
    // pane's theme on/off) has changed since it was last given one.
    // mep's colours for a web view; `recolor` false leaves the page its own (only the address bar follows mep's).
    mep::gui_embed::WebView::Theme BrowserTheme(bool recolor);
    void SyncBrowserTheme(ExecAppSession &sess, mep::gui_embed::WebView &view);
    std::map<int, ExecAppSession> exec_apps_;
    int exec_app_focus_ = -1;  // the :exec buffer whose program holds the keyboard, or -1
    // Programs of deleted :exec buffers, asked to close and given until the
    // deadline to do it (one may ask about unsaved work) before they go.
    std::vector<std::pair<std::unique_ptr<mep::gui_embed::EmbeddedApp>, double>> exec_apps_closing_;
    int mepml_gui_focus_ = -1;  // the GUI run holding the keyboard, or -1
    int mepml_term_focus_ = -1;  // the run the keyboard goes to while mode_ is Terminal
    // Keyed by buffer_id -- one entry per open image-viewer pane. Unlike
    // terminals_, never reaped: an image buffer has no live process to
    // outlive its pane, and (like every other Buffer) staying reachable
    // from the buffer picker/`:buffers` after its last pane closes matches
    // how a closed text buffer's entry in buffers_ also just keeps existing.
    std::unordered_map<int, ImageSession> images_;
    std::unordered_map<int, ImageEditorSession> image_editors_;
    // Keyed by buffer_id -- one entry per open in-pane 3D-modeler pane
    // (MODEL3D.md), same never-reaped lifetime reasoning as images_ above.
    std::unordered_map<int, Model3DSession> model3d_sessions_;
    std::unordered_map<int, CadSketchSession> cad_sketch_sessions_;
    std::unordered_map<int, CadSession> cad_sessions_;
    std::unordered_map<int, ViewerSession> viewer_sessions_;
    // The viewer a running script belongs to, so that mep.view_* can
    // default to it. -1 when no script is running.
    int viewer_running_ = -1;
    // PDF view state keyed by PANE id -- one entry per pane showing a PDF,
    // so the same file open in two windows scrolls/zooms independently
    // (unlike images_ et al., which are keyed by buffer id and therefore
    // mirror across panes). Never reaped except on ClosePane; a stale entry
    // from a closed pane is harmless (pane ids are monotonic, never reused,
    // and EnsurePdfSession re-checks buffer_id anyway).
    std::unordered_map<int, PdfSession> pdfs_;
    // Shared per-buffer PDF state (document + unsaved annotations), keyed by
    // buffer id -- what the pane sessions above alias and agree on. Its
    // presence is also what IsPdfBuffer tests. Same never-reaped lifetime
    // reasoning as images_.
    std::unordered_map<int, std::shared_ptr<PdfBufferState>> pdf_buffers_;
    // Records the on-disk stamp of `bs`'s file as the bytes just loaded into
    // it (PdfBufferState::disk) -- after OpenPdfInPlace, ReloadPdfBuffer and
    // the annotation save, the three places the document and the file are
    // known to agree. Clears any half-seen change.
    void StampPdfBuffer(PdfBufferState &bs);
    // The resolved path of a PDF buffer's file ("" if it has none).
    std::string PdfBufferPath(int buffer_id) const;
    // When TickPdfAutoReload last stat()ed the open PDFs (its own clock).
    double pdf_watch_checked_ = -1.0;
    // note-text hash -> rendered LaTeX PNG path ("" while still rendering);
    // see SetPdfNoteLatexPng and kBuiltinPdfAnnot.
    std::unordered_map<std::string, std::string> pdf_note_latex_png_;
    // Keyed by buffer_id -- one entry per open video-playback pane, same
    // never-reaped lifetime reasoning as images_ above.
    std::unordered_map<int, VideoSession> video_sessions_;
    // Keyed by resolved path -- the clips mepml documents draw in place
    // (InlineVideoFor). Dropped when a run rewrites the file
    // (InlineVideoInvalidate); otherwise kept, a paused clip holding only
    // its frame.
    std::unordered_map<std::string, InlineVideo> inline_videos_;
    // Keyed by buffer_id -- one entry per open music-player pane. Unlike the
    // maps above these ARE torn down (the loaded gfx::Sound is unloaded) when
    // the buffer closes, see the erase site in CloseBuffer/DeleteBuffer.
    std::unordered_map<int, MusicSession> music_sessions_;
    std::unordered_map<int, YoutubeSession> youtube_sessions_;
    // :Mail -- accounts, cached folders, the mail panes and open drafts.
    MailState mail_;
    // Keyed by buffer_id -- one entry per open HTML-preview pane, same
    // never-reaped lifetime reasoning as images_ above.
    std::unordered_map<int, HtmlSession> htmldocs_;
    // Keyed by buffer_id -- one entry per open WYSIWYG office-document
    // pane, same never-reaped lifetime reasoning as images_ above.
    std::unordered_map<int, OfficeSession> officedocs_;
    // Keyed by buffer_id -- one entry per open spreadsheet pane, same
    // never-reaped lifetime reasoning as images_ above.
    std::unordered_map<int, SheetSession> sheetdocs_;
    // What a CSV's grid looked like when it was switched to plain text
    // (SheetShowAsText), so switching back restores its widths, freeze,
    // sort, filters and zoom instead of starting over. Keyed by buffer id.
    struct SheetTextStash {
        std::vector<SheetView> views;
        float zoom = 1.0f;
        int cursor_col = 0;
    };
    std::unordered_map<int, SheetTextStash> sheet_text_stash_;
    std::unordered_map<int, PresSession> presdocs_;
    void HandlePresNormalInput();
    void HandlePresInsertInput();
    void OpenPresInPlace(const std::string &path);
    // PresInsert's text editing on the selected shape.
    void PresInsertText(PresSession &sess, const std::string &text);
    void PresBackspace(PresSession &sess, bool forward);
    void PresSplitParagraph(PresSession &sess);
    void WheelPres(float dy);
    float wheel_accum_pres_ = 0;
    // Keyed by buffer_id -- one entry per open Jupyter notebook pane; erased
    // (and its kernel killed) by NotebookCloseSession when the buffer is :bd'd.
    std::unordered_map<int, NotebookSession> notebooks_;
    // Which overlay (if any) each .org buffer is currently being shown
    // through -- absent means Text (see OrgViewMode's own comment).
    // Deliberately separate from kanban_views_/gantt_views_'s own
    // presence: a buffer can accumulate a cached KanbanSession AND a
    // cached GanttSession (the user toggled through both at some point)
    // while only one, or neither, is the buffer's *active* view.
    std::unordered_map<int, OrgViewMode> org_view_mode_;
    // Keyed by buffer_id -- one cached parsed-outline+UI-state entry per
    // .org buffer that's ever been shown as a Kanban board, same never-
    // reaped lifetime reasoning as images_ above (kept even while
    // org_view_mode_ has since switched back to Text, so toggling back in
    // doesn't lose scroll/focus state).
    std::unordered_map<int, KanbanSession> kanban_views_;
    // Same as kanban_views_, for the Gantt-chart view.
    std::unordered_map<int, GanttSession> gantt_views_;
    // Ctrl-\ Ctrl-N (the exit-terminal-mode chord, matching Vim/Neovim's
    // own convention) needs one key of lookahead: a bare Ctrl-\ has to
    // reach the child (some programs bind it, e.g. SIGQUIT) unless the
    // *next* key turns out to be Ctrl-N. True while that first half is
    // still pending a decision.
    bool terminal_pending_ctrl_bs_ = false;
    // WORKSPACES_PLAN.md decision 1: the tab list lives on the active
    // workspace of the active project; Tabs()/ActiveTab() below are the
    // shims every former `tabs_`/`active_tab_` site now goes through.
    std::vector<Project> projects_;
    int active_project_ = 0;
    int next_workspace_id_ = 1;
    int next_project_id_ = 1;
    // Global (not per workspace) so agent-rpc's bare pane ids stay unique
    // across the whole editor.
    int next_pane_id_ = 0;
    // Same global-uniqueness argument as next_pane_id_ (Tab::id's comment).
    int next_tab_id_ = 1;
    std::vector<Tab> &Tabs() { return MutableActiveWorkspace().tabs; }
    const std::vector<Tab> &Tabs() const { return ActiveWorkspace().tabs; }
    Tab &ActiveTab() { return Tabs()[static_cast<size_t>(ActiveWorkspace().active_tab)]; }
    const Tab &ActiveTab() const { return Tabs()[static_cast<size_t>(ActiveWorkspace().active_tab)]; }
    // Creates the one Project/Workspace the editor starts with (the
    // process cwd, workspace "main"); ProjectLoad (Phase 9) re-roots it.
    void BootstrapInitialProject();
    // Builds a one-empty-tab Workspace (not yet inserted anywhere).
    Workspace MakeWorkspace(const std::string &name, const std::string &root, const std::string &branch);
    // WorkspaceNew for a specific (not necessarily active) project.
    int WorkspaceNewIn(Project &project, const std::string &name, const std::string &root, const std::string &branch);
    static const Workspace *FindWorkspaceByNameIn(const Project &project, const std::string &name);
    // Phase 6: folds a parsed `git worktree list` into project
    // `project_id`'s workspaces (see ProjectDetectGit).
    void AdoptWorktrees(int project_id, const std::vector<WorktreeEntry> &entries);
    std::string worktree_dir_override_;
    bool restore_workspaces_ = true;
    bool restore_layouts_ = false;
    // Zero-based virtual cursor for the startup dashboard's action rows.
    // It deliberately is not the empty buffer's real cursor.
    int dashboard_selection_ = 0;
    bool session_enabled_ = true;
    // Kills a workspace's terminals and soft-deletes its buffers (shared by
    // WorkspaceDelete and ProjectClose).
    void ReleaseWorkspaceResources(int workspace_id);
    // ShouldShowDashboard()'s single-workspace/tab/pane/untouched-buffer
    // check, generalized to any (not necessarily active) project -- lets
    // ProjectLoad tell "already loaded, but never given a layout" (still
    // sitting on the dashboard) from "already loaded with real content",
    // since only the latter should skip mep.project_open's default layout.
    bool ProjectIsPristine(const Project &project) const;
    // An untouched empty buffer / a single-tab, single-leaf workspace
    // showing one (the shared pieces of the two checks above).
    bool BufferIsPristine(int buffer_id) const;
    bool WorkspaceIsPristine(const Workspace &ws) const;
    Json WorkspaceStateJson(const Project &project) const;
    Json SplitStateJson(const Workspace &ws, const SplitNode &node) const;
    // The folds of every file open in one workspace, for the session file:
    // an array of {buffer, ranges}. Per workspace rather than per pane
    // because a fold belongs to a *buffer* -- two panes showing the same
    // file share one set, and a file sitting in a pane's background tab
    // has folds worth keeping too.
    /**
     * @brief Serializes the worth-saving folds of every file open in a workspace.
     * @param ws The workspace whose buffers to walk.
     * @return An array of {buffer, ranges} objects; empty when nothing is folded.
     */
    Json WorkspaceFoldsJson(const Workspace &ws) const;
    /**
     * @brief Reapplies the folds a session file saved for a workspace, to whichever of its files are now open.
     * @param wj The saved workspace object.
     * @param root The workspace root saved paths are relative to.
     */
    void RestoreWorkspaceFolds(const Json &wj, const std::string &root);
    // Every fold a session file had for this project, keyed by resolved
    // absolute path -- read once by RestoreWorkspaceFolds and kept for
    // the whole session, because a file's folds have to survive two
    // things the open-buffer-only restore could not:
    //
    // - Being opened *later*. Restore runs once at startup, so a file
    //   reached afterwards (the tree, :e, the picker, a second pane)
    //   found no folds at all -- which for the common `mep` -> dashboard
    //   -> open-a-file flow meant folds never came back, full stop.
    //   FindOrCreateBuffer consults this map for every file it opens.
    // - Not being opened at all. WorkspaceFoldsJson walks live buffers,
    //   so the next quit used to overwrite the session file with only
    //   what happened to be open -- silently discarding the folds of
    //   every other file in the project. Entries here are written back
    //   out alongside the live ones.
    struct SavedFolds {
        // Which workspace's entry to write it back under, by root rather
        // than by name: names repeat across projects ("main" in every
        // one), and the map outlives a project switch, so matching by
        // name would file one project's saved folds into another
        // project's session file. Roots are what the session file stores
        // for each workspace, so this round-trips exactly.
        std::string workspace_root;
        // Each fold with the text it was made over (FoldAnchor, folds.h).
        // Rows alone are only true of the version of the file they were
        // taken from, and between a quit and the next open the file may
        // have been edited by anything at all -- another editor, a
        // formatter, an agent in a terminal pane, a `git pull`. Applying
        // the rows regardless is what put every fold a few lines above
        // its own function on reopen; the anchors are what
        // ApplySavedFolds finds the real rows with (and what tells it to
        // drop a fold whose text is gone rather than leave it over
        // somebody else's).
        std::vector<AnchoredFold> folds;
    };
    std::unordered_map<std::string, SavedFolds> saved_folds_;
    /**
     * @brief Applies any session-saved folds for a freshly opened buffer's path.
     * @param buf The buffer, with its lines already read (ranges are validated against them).
     */
    void ApplySavedFolds(Buffer &buf);
    /**
     * @brief Brings saved_folds_ up to date with what this project's open buffers actually hold.
     * @param project The project whose workspaces scope the buffers being walked.
     *
     * Run just before a save, so the map stays the session's live record
     * rather than a frozen copy of what the file said at startup. Without
     * it, zE or zd would be undone by the next :bd + :e -- the deleted
     * folds would come straight back out of the startup snapshot.
     */
    void RefreshSavedFoldsFromBuffers(const Project &project);
    uint64_t LayoutFingerprint() const;
    uint64_t last_layout_fingerprint_ = 0;
    double layout_dirty_since_ = -1.0;
    bool layout_dirty_ = false;
    bool persistence_primed_ = false;
    // Decision 4: process cwd == active workspace root, re-applied on
    // every switch. No-op on the wasm build.
    void ChdirToActiveRoot();
    // Shared tail of every workspace/project activation: leaves Terminal
    // mode, re-syncs the mode to the newly visible pane, bumps the epoch.
    void AfterWorkspaceActivated();
    int workspace_change_epoch_ = 0;

    // Namespace name -> id, global (not per-buffer) so the same name
    // always maps to the same id everywhere, mirroring nvim_create_namespace.
    std::unordered_map<std::string, int> namespace_ids_;
    int next_namespace_id_ = 1;

    // Dependency-free spell checker (src/spell.h). Loaded once at startup from
    // the bundled wordlist + the user's personal spellfiles (SpellLoad, called
    // from main.cpp). The squiggle decorations and leader-key correction UI
    // live in the kBuiltinSpell Lua module (main.cpp), which reaches this
    // through the mep.spell_* bindings (lua_env.cpp); the two range-aware fix
    // helpers below stay in C++ so they share the undo stack and word
    // tokenizer. spell_enabled_ gates whether the Lua hook draws squiggles.
    spell::SpellChecker spell_;
    bool spell_enabled_ = true;
    // Corrects misspellings whose start is in [a, b) on `row` (caller pushes
    // one undo entry first). Shared by the two public fix helpers.
    int FixSpellingInLineSpan(int row, int a, int b, const std::vector<OrgLiteralSpan> &literal);

    // Theme engine state. current_theme_groups_ is rebuilt (BuildHighlightGroups
    // in editor.cpp) whenever ApplyTheme() succeeds; main.cpp's ResolveHlGroup
    // reads it every frame rather than caching, so it's always current.
    std::string current_theme_name_;
    std::unordered_map<std::string, ThemeColor> current_theme_groups_;
    int theme_epoch_ = 0;  // bumped by ApplyTheme; see ThemeEpoch()'s own comment

    Mode mode_ = Mode::Normal;
    // R (Replace mode): true while Mode::Insert should overwrite instead of
    // insert. Kept as a flag on top of Mode::Insert rather than a distinct
    // Mode value, since every other mode check in the codebase only cares
    // about "is this Insert-like" -- reset on EnterInsert()/EnterNormal().
    bool replace_mode_ = false;
    // Per-keystroke record of what ReplaceChar overwrote, in typing order,
    // so ReplaceBackspace can restore characters one at a time; '\0' marks
    // a keystroke that extended the line rather than overwriting anything
    // (Backspace there removes it instead of "restoring" a character).
    std::vector<char> replace_overwritten_;

    // Insert-mode Ctrl-O (distinct from Normal-mode Ctrl-O's jumplist --
    // Vim itself disambiguates the two purely by which mode you're in when
    // you press it): drops into Mode::Normal for exactly one command, then
    // hops back to Insert automatically. Set when Ctrl-O is pressed in
    // Insert; ProcessNormalKey checks it after every dispatched key (the
    // same "is a command still mid-flight" test it already uses for change
    // recording) and flips back once the one command has actually finished.
    bool insert_one_shot_normal_ = false;
    // Remembers whether Replace mode (`R`) was active before the one-shot
    // started, since EnterNormal() unconditionally clears replace_mode_ --
    // restored when hopping back to Insert so `R<C-o>...` resumes as Replace,
    // not plain Insert.
    bool insert_one_shot_was_replace_ = false;

    // --- Modal overlay state (Prompt/Confirm/Select) ---
    Mode overlay_previous_mode_ = Mode::Normal;
    std::string prompt_title_, prompt_input_;
    // Insertion caret for prompt_input_, a byte offset kept on UTF-8
    // boundaries (like HandlePdfNoteInput's note_caret), so Left/Right/Home/
    // End/Delete edit mid-string instead of only appending at the end. Set to
    // the end of the default text by BeginPrompt/BeginPromptNative.
    size_t prompt_cursor_ = 0;
    int prompt_callback_ref_ = 0;
    // Set only by BeginPromptNative; HandlePromptInput checks this first
    // (and clears it right after, whichever branch fires) so a *later*
    // BeginPrompt(Lua-ref) call reusing the same overlay doesn't
    // accidentally also invoke a stale native callback from an earlier one.
    std::function<void(const std::string &)> prompt_native_callback_;
    // Masked/hidden-echo input (e.g. an API key prompt): the real typed
    // text still lives in prompt_input_ (and is what on_done_ref receives
    // unchanged) -- only main.cpp's DrawPromptOverlay renders '*' in its
    // place when this is set. See mep.ui_input's opts.masked/opts.password.
    bool prompt_masked_ = false;
    std::string confirm_message_;
    bool confirm_default_yes_ = false;
    // Destructive-action confirm: DrawConfirmOverlay renders the box red with
    // a warning header so the user can't gloss over an irreversible delete.
    bool confirm_danger_ = false;
    int confirm_callback_ref_ = 0;
    // Set only by BeginConfirmNative; HandleConfirmInput fires this in place
    // of confirm_callback_ref_ and clears it right after (either branch), so
    // a later BeginConfirm(Lua-ref) reusing the overlay can't re-invoke a
    // stale native callback. Mirrors prompt_native_callback_.
    std::function<void(bool)> confirm_native_callback_;
    std::string select_title_;
    std::vector<std::string> select_items_;
    int select_index_ = 0;
    int select_callback_ref_ = 0;
    // mep.ui_select's opts.on_key: every printable key the overlay does
    // not already spend on navigation (j/k, Ctrl-N/Ctrl-P, arrows) or on
    // Enter/Escape is handed to this ref along with the highlighted item's
    // own index, so a caller can hang extra actions off the list without
    // the overlay needing to know what they are (the LSP diagnostics
    // popup's "y" = copy this message to the clipboard is the first).
    // The overlay stays open across one; it is unrefed alongside
    // select_callback_ref_ so a cancelled select leaks neither.
    int select_on_key_ref_ = 0;
    std::string preview_title_, preview_text_;
    // The one key this preview answers to rather than closing on -- see
    // SetPreviewAction. 0 when it has none.
    int preview_action_key_ = 0;
    std::string preview_action_hint_;
    int preview_action_ref_ = 0;

    // --- Org block settings popup (Mode::OrgBlockSettings) ---
    std::vector<OrgBlockSettingRow> org_settings_rows_;
    std::string org_settings_title_;
    // Which thing the popup is editing -- see SettingsPanelSource. Reset to
    // OrgBlock when the popup closes, so a stale Settings session can never
    // make an org block's committed value go to a dead Lua ref.
    SettingsPanelSource settings_source_ = SettingsPanelSource::OrgBlock;
    // MepSettings only: the on_change(key, value) callback, as a Lua
    // registry ref. 0 = none. Released in CloseOrgBlockSettings.
    int settings_change_ref_ = 0;
    // The block the popup is editing. The buffer id is kept so an edit
    // can never land in a different buffer than the one the gear was
    // clicked on, and the `#+begin_` row is where a new argument goes
    // (and what the rows are reread from).
    int org_settings_buffer_ = -1;
    int org_settings_begin_row_ = -1;
    int org_settings_index_ = 0;
    // --- The open drop-down (a list_popup row entered with Enter) ------
    // Which choice the highlight is on, and the typed text narrowing the
    // list. -1 means no list is open, which is what distinguishes a
    // list_popup row being edited from every other kind of row being
    // edited -- the two states share org_settings_editing_.
    int org_settings_list_index_ = -1;
    // Whether a list is up at all, which is NOT "index >= 0": a filter
    // that matches nothing leaves an open list with no highlight (the
    // state allow_custom commits from), and that list still has to own
    // Escape and Enter.
    bool org_settings_list_open_ = false;
    std::string org_settings_list_filter_;
    // What the row held when the list opened, so cancelling can put back
    // a value that live_preview already applied to the whole UI.
    std::string org_settings_list_before_;
    // Editing the focused row's value rather than just sitting on it:
    // j/k then step a number or cycle a dropdown instead of moving, and
    // typing goes into the field.
    bool org_settings_editing_ = false;
    // The staged value while editing -- written to the buffer only when
    // the edit is committed (Enter/Escape), so one option changed is one
    // undo entry rather than one per keystroke.
    std::string org_settings_pending_;
    // The caret within org_settings_pending_, in bytes, for a text row.
    // Text rows used to only append and backspace from the end, which a
    // one-word filename survives and a paragraph of prompt does not.
    size_t org_settings_pending_cursor_ = 0;
    std::vector<std::pair<size_t, size_t>> org_settings_wide_lines_;  // see SetOrgSettingsWideLines
    // The block's whole `:results` value as last read, which the four
    // facet rows share: each of them owns one word of it, so writing one
    // means recomposing the value the other three are still reading
    // (OrgResultsWithFacet, org_doc.h).
    std::string org_settings_results_;

    std::vector<SidebarInstance> sidebars_;
    int next_sidebar_id_ = 1;
    // See SetBufferDragResolver/BufferDragPathForRow's own comment above.
    std::unordered_map<int, int> buffer_drag_resolvers_;
    // Which member id is showing for each non-empty SidebarInstance::tab_group
    // in use -- keyed by the group string itself (not position; a group name
    // is expected to be used on one edge at a time, same as any other Lua-
    // chosen sidebar id/title). Missing entry, or one naming a since-closed
    // member, means TabGroupActiveId falls back to the first open member.
    std::map<std::string, int> tab_group_active_;
    int focused_sidebar_id_ = 0;  // 0 = none
    int sidebar_cursor_ = 0;      // index into the focused sidebar's flattened line list
    // mep.sidebar_open_pane's buffer_id -> SidebarInstance::id -- a pane
    // showing one of these keys renders/navigates that sidebar's content
    // (Mode::SidebarPane, IsSidebarPaneBuffer/SidebarIdForPaneBuffer) the
    // same way images_/model3d_ etc. mark their own buffer ids as special.
    // Separate from sidebar_cursor_/focused_sidebar_id_ above (those are
    // Mode::Sidebar's docked-focus state) so a docked sidebar and a pane-
    // hosted one can each hold their own row cursor without fighting over
    // one slot.
    std::unordered_map<int, int> sidebar_pane_buffers_;
    int sidebar_pane_cursor_ = 0;  // index into the active sidebar-pane buffer's flattened line list
    // Floating pane (OpenFloatPane): the leaf node itself (null = none),
    // the sidebar row focus returns to on close (0 = none), the
    // workspace/tab it was opened over (ValidateFloatPane closes it when
    // either changes underneath), and the close-time save policy.
    std::unique_ptr<SplitNode> float_node_;
    int float_return_sidebar_id_ = 0;
    int float_return_sidebar_row_ = 0;
    int float_workspace_id_ = 0;
    int float_tab_index_ = 0;
    bool float_save_on_close_ = false;
    int float_on_close_ref_ = 0;
    // Whether a bare Escape dismisses this float (OpenFloatPane's
    // escape_dismiss). False for the git commit message float: a stray
    // Escape there would throw away a message that was just typed, so
    // aborting it is deliberate (mod1+d / :bd), as committing already was
    // (ZZ).
    bool float_escape_dismiss_ = true;
    // Popout (see ToggleSidebarPopout): which sidebar is popped out (0 =
    // none), and the single preview slot it shows -- one slot, not
    // per-instance, since only one sidebar can be popped out at a time.
    int sidebar_popout_id_ = 0;
    // Identity of the row the preview was last requested for (kind +
    // widget id, see RefreshSidebarPopoutPreview) and a force-refresh
    // flag set when the popout opens or the sidebar's sections change.
    std::string sidebar_popout_preview_key_;
    bool sidebar_popout_preview_dirty_ = false;
    std::string sidebar_popout_preview_title_, sidebar_popout_preview_text_;
    std::vector<PickerHlSpan> sidebar_popout_preview_spans_;
    int sidebar_popout_preview_current_row_ = -1;
    int sidebar_popout_preview_scroll_ = 0;

    bool picker_open_ = false;
    std::string picker_title_;
    std::string picker_hint_;
    bool picker_hint_replaces_standard_ = false;
    std::string picker_query_;
    std::vector<PickerItem> picker_items_;
    // PickerFilteredResults() cache: valid while picker_items_generation_
    // and the query match what it was computed from.
    unsigned picker_items_generation_ = 0;
    mutable unsigned picker_filtered_generation_ = ~0u;
    mutable std::string picker_filtered_query_;
    mutable std::vector<PickerItem> picker_filtered_;
    int picker_selected_ = 0;
    int picker_on_select_ref_ = 0;
    int picker_on_query_change_ref_ = 0;
    int picker_on_key_ref_ = 0;
    int picker_on_select_change_ref_ = 0;
    bool picker_raw_results_ = false;
    std::string picker_preview_text_;
    std::string picker_preview_glyph_;
    std::vector<PickerHlSpan> picker_preview_spans_;
    // First preview line drawn (mod1+j/k, see HandleMod1Shortcuts) --
    // reset to 0 by SetPickerPreview so switching the highlighted result
    // doesn't leave a later item's preview scrolled to wherever the
    // previous one happened to be.
    int picker_preview_scroll_ = 0;
    const unsigned char *svg_font_ = nullptr;
    size_t svg_font_len_ = 0;
    PickerDocPreview picker_doc_preview_;
    FilePreview file_preview_;
    FilePreview picker_file_preview_;
    void ClearPickerFilePreview();
    void RequestFilePreview(FilePreview &preview, const std::string &path);
    void DecodeFilePreview(FilePreview &preview);
    // Recently decoded preview pictures, newest last, so moving back over a
    // row is instant. Keyed by path + mtime.
    struct FilePreviewCacheEntry {
        std::string path;
        long long mtime = 0;
        std::vector<unsigned char> rgba;
        int w = 0, h = 0;
        std::string info;
    };
    std::vector<FilePreviewCacheEntry> file_preview_cache_;
    std::vector<std::string> picker_tabs_;
    int picker_active_tab_ = 0;

    bool roam_graph_open_ = false;
    std::string roam_graph_title_;
    std::vector<RoamGraphNode> roam_graph_nodes_;
    std::vector<RoamGraphEdge> roam_graph_edges_;
    std::string roam_graph_query_;
    int roam_graph_selected_ = 0;
    int roam_graph_on_select_ref_ = 0;

    std::vector<WhichKeyBinding> whichkey_bindings_;
    char leader_key_ = ' ';
    std::string whichkey_prefix_;
    // Sequence prefix (e.g. "o", "oe") -> group metadata, registered via
    // mep.leader_group -- WhichKeyDisplayEntries' own lookup table.
    std::unordered_map<std::string, WhichKeyGroup> whichkey_groups_;
    int statusline_ref_ = 0;
    bool active_todo_ = false;
    std::string active_todo_text_;
    long long active_todo_start_epoch_ = 0;
    PomodoroPhase pomodoro_phase_ = PomodoroPhase::Idle;
    bool pomodoro_running_ = false;
    long long pomodoro_end_epoch_ = 0;
    long long pomodoro_remaining_secs_ = 0;
    int pomodoro_work_secs_ = 25 * 60;
    int pomodoro_break_secs_ = 5 * 60;
    bool direnv_active_ = false;
    bool direnv_pending_ = false;
    int winbar_click_ref_ = 0;
    bool zen_mode_ = false;
    // See IsMenuBarVisible. Off by default -- the editor starts with the
    // tab bar at the top edge and the menu bar is summoned when wanted.
    // What keeps that from being a hidden feature is the dashboard, which
    // spells the gesture out on the empty-workspace screen every session
    // starts on (DrawDashboard, main.cpp).
    bool menu_bar_visible_ = false;
    bool tab_bar_visible_ = true;
    bool status_bar_visible_ = true;
    bool pane_bar_visible_ = true;
    // See MenuBarTapToggleEnabled. Off by default so a bare Alt tap no
    // longer flips the menu bar; the explicit <leader>m / :Menu binding
    // replaces it.
    bool menu_bar_tap_toggle_ = false;
    // ConsumeMod1Tap's state machine. `armed` means mod1 has gone down and
    // nothing has disqualified the press yet; `down_at` is when, so a mod1
    // held open as a modifier (or across an alt-tab the WM swallowed)
    // times out instead of toggling on release.
    bool mod1_tap_armed_ = false;
    double mod1_tap_down_at_ = 0.0;
    int zoomed_pane_id_ = -1;  // see TogglePaneZoom/ZoomedPaneId
    // ToggleAllSidebars: whether sidebars are currently hidden, and the
    // docked sidebars it closed (to reopen on the way back).
    bool sidebars_hidden_ = false;
    std::vector<int> sidebars_hidden_docked_;
    // Speech-to-text recording indicator (Lua-driven, see mep.stt_toggle):
    // purely a display flag for DrawTabBar's mic icon -- the actual
    // recording process/job lives entirely in Lua, this just tells the
    // tab bar whether to show it. Deliberately independent of
    // ParticipantInfo/local_participants_ (not an AI-participant chip).
    bool stt_recording_ = false;

    std::vector<HintMatch> hint_matches_;
    std::string hint_typed_;

    std::vector<QuickJumpMatch> quickjump_matches_;
    std::string quickjump_query_;

    int completion_source_ref_ = 0;
    int completion_accept_hook_ref_ = 0;
    int completion_resolve_hook_ref_ = 0;
    int insert_tab_hook_ref_ = 0;
    // Called at the end of every Insert-mode input frame: keeps a
    // suggestion alive while the user types the very characters it was
    // going to insert (the "type along with the ghost" behavior every
    // Copilot client has), trimming what was typed off its front and
    // re-anchoring it at the new cursor; clears it the moment what was
    // typed stops matching, or the cursor leaves the anchor row/buffer.
    void ReanchorInlineSuggestionAfterEdit();
    int inline_suggestion_accept_hook_ref_ = 0;
    // --- Inline suggestion state (see SetInlineSuggestion above) ---
    // Empty string == no suggestion; the anchor is only meaningful when
    // it isn't.
    std::string inline_suggestion_;
    int inline_suggestion_row_ = -1;
    int inline_suggestion_col_ = -1;
    // The buffer the suggestion was computed against. Without this, a
    // suggestion requested in one buffer would still be "visible" after a
    // buffer switch that happened to leave the cursor on the same
    // (row, col) -- rare, but it would splice one file's code into
    // another's.
    int inline_suggestion_buffer_ = -1;
    // Running total of UTF-16 code units of inline_suggestion_'s *original*
    // text already accepted via AcceptInlineSuggestionPartial. The language
    // server's didPartiallyAcceptCompletion wants a length measured from
    // the start of the original insertText, not the length of this one
    // word, so each partial accept has to add to what came before it.
    int inline_suggestion_accepted_ = 0;
    // buffer_id -> Lua registry ref; see SetBufferOnEnter/SetBufferOnWrite/
    // SetBufferOnImageToggle/SetBufferOnKey's own comments above.
    std::unordered_map<int, int> enter_hook_refs_;
    std::unordered_map<int, int> write_hook_refs_;
    std::unordered_map<int, int> image_toggle_hook_refs_;
    std::unordered_map<int, int> key_hook_refs_;
    static void SetBufferHookRef(std::unordered_map<int, int> *hooks, int buffer_id, int lua_ref) {
        if (lua_ref == 0) hooks->erase(buffer_id);
        else (*hooks)[buffer_id] = lua_ref;
    }
    static int BufferHookRef(const std::unordered_map<int, int> &hooks, int buffer_id) {
        auto it = hooks.find(buffer_id);
        return it == hooks.end() ? 0 : it->second;
    }
    // True when `buffer_id` has a SetBufferOnKey filter -- such a buffer
    // (kBuiltinFileTree's sidebar tree) is a read-only view, so HandleInput
    // keeps Insert/Visual mode out of it and Normal mode refuses the Ctrl
    // edits the filter never sees.
    bool IsKeyFilteredBuffer(int buffer_id) const { return BufferHookRef(key_hook_refs_, buffer_id) != 0; }
    // Offers `cp` to the active buffer's SetBufferOnKey hook when no Normal-
    // mode command is mid-flight (a bare pending count is fine -- it's
    // dropped if the hook swallows the key); true = swallowed.
    bool TryBufferKeyHook(int cp);
    // See SetDirectoryOpenHookRef's own comment above.
    int directory_open_hook_ref_ = 0;
    // See SetQuitUnsavedHookRef's own comment above.
    int quit_unsaved_hook_ref_ = 0;
    bool completion_open_ = false;
    std::vector<CompletionCandidate> completion_items_;
    int completion_selected_ = 0;
    // The user moved through the menu (Ctrl-N/Ctrl-P) since it opened: in
    // a note buffer Enter accepts only then.
    bool completion_user_selected_ = false;
    // Ctrl-N/Ctrl-E opened the menu at this row/word start (-1 = not forced).
    int completion_force_row_ = -1;
    int completion_force_start_ = 0;
    int completion_word_start_col_ = 0;
    // UpdateCompletionPopup's own throttle state -- see its definition
    // (editor.cpp) for why: without this, it re-runs the completion
    // source (an O(buffer size) Lua scan for the default word-based
    // source) every single frame Insert mode is active with a 2+ char
    // prefix, not just on frames where a character was actually typed.
    // "\x01" (not a valid word-prefix -- always either empty for a dot/
    // member-access trigger or >=2 chars otherwise -- see
    // UpdateCompletionPopup) marks "no query yet", distinct from either.
    std::string completion_last_query_prefix_ = "\x01";
    double completion_last_query_time_ = -1e18;
    // Where Escape dismissed the popup, so InvalidateCompletionQuery's
    // re-query can't immediately undo that dismissal when a late async
    // response lands on the very word the user just waved away. Cleared
    // the moment the query position or prefix changes -- dismissing one
    // word must not suppress the next.
    bool completion_dismissed_ = false;
    std::string completion_dismissed_prefix_;
    int completion_dismissed_row_ = -1;
    int completion_dismissed_start_ = -1;
    // Filetype (LspFiletype's tag: "py", "r", ...) -> statement-leading
    // keywords after which a completion query is worth running before
    // anything has been typed. See SetCompletionKeywordTriggers.
    std::map<std::string, std::vector<std::string>> completion_keyword_triggers_;
    /**
     * @brief Reports whether `line` begins with a keyword that triggers completion for the current buffer's filetype.
     * @param line The line the cursor is on.
     * @return True when the popup should query regardless of how little has been typed.
     */
    bool CompletionKeywordTriggerActive(const std::string &line) const;

    bool cmdline_completion_open_ = false;
    std::vector<PickerItem> cmdline_completion_items_;
    int cmdline_completion_selected_ = 0;
    int cmdline_completion_word_start_ = 0;

    // --- Hover tooltip state (see ShowHover/MaybeDismissHover above) ---
    bool hover_open_ = false;
    std::string hover_title_;
    std::string hover_text_;
    int hover_width_ = 0, hover_formatted_width_ = 0;
    int hover_reflow_ref_ = 0;
    std::unordered_map<int, std::vector<PickerHlSpan>> hover_spans_;
    CursorPos hover_anchor_pos_{};
    // See ShowHover's `sticky` parameter: suppresses the move/mode
    // auto-dismiss for a popup that has to outlive typing.
    bool hover_sticky_ = false;

    // --- Hover focus state (see Mode::HoverFocus's own comment) ---
    // row_/col_ index into hover_text_ split on '\n', vim-normal-mode-caret
    // style (col clamped to the last character, not one-past-the-end).
    int hover_focus_row_ = 0, hover_focus_col_ = 0;
    // First visible display line, scrolled by keyboard navigation and
    // clamped to the actual row budget supplied by the renderer.
    int hover_focus_scroll_ = 0;
    int hover_visible_rows_ = kHoverFocusVisibleRows;
    bool hover_focus_pending_g_ = false, hover_focus_pending_y_ = false;
    bool hover_focus_selecting_ = false, hover_focus_select_linewise_ = false;
    int hover_focus_select_anchor_row_ = 0, hover_focus_select_anchor_col_ = 0;

    std::string command_line_;
    std::string status_message_;

    std::unique_ptr<mep::collab::CollabSession> collaboration_;
    int collaboration_buffer_id_ = -1;

    // Local (non-socket) participants -- see SetLocalParticipant. Small and
    // short-lived (one entry per in-flight Lua-driven AI stream), so a
    // linear vector keyed by id is fine.
    std::vector<ParticipantInfo> local_participants_;

    // --- Notification state ---
    std::vector<NotifyEntry> toasts_;
    std::vector<NotifyEntry> notify_history_;
    int next_notify_id_ = 1;
    // Cached from the most recent PruneExpiredToasts(now) call (once per
    // frame, before input handling) so Notify() -- called from all over,
    // including Lua callbacks with no time value of their own -- has a
    // "now" to stamp entries with without editor.h/.cpp needing to touch
    // raylib's clock directly.
    double last_notify_now_ = 0.0;
    int notify_sidebar_id_ = 0;
    // Lowest level that still pops a toast (SetNotifyToastMinLevel / Lua's
    // mep.notify_toast_level); nullopt = toasts off entirely.
    std::optional<NotifyLevel> notify_toast_min_level_ = NotifyLevel::Warn;
    // Newest entry id the user has seen in the history panel -- entries
    // with a greater id are "unread" (UnreadNotifyCount) and badge the tab
    // bar's Notifications button.
    int notify_seen_id_ = 0;
    std::string preview_closed_by_leader_;  // see PreviewClosedByLeader
    // Set by Notify(); PruneExpiredToasts re-renders the panel's sections
    // next frame when it's visible, rather than Notify() doing so inline
    // (it's called from everywhere, including mid-draw hooks).
    bool notify_pane_dirty_ = false;
    static constexpr size_t kMaxNotifyHistory = 200;
    static constexpr int kMaxVisibleToasts = 5;

    // The in-progress /{...} or ?{...} query (Mode::SearchForward/
    // SearchBackward); last_search_/last_search_forward_ hold the most
    // recently *confirmed* search (survives leaving search mode, used by
    // n/N/*/#), separate from search_query_ the same way command_line_
    // doesn't need to remember past commands.
    std::string search_query_;
    std::string last_search_;
    bool last_search_forward_ = true;
    // The cursor position when the current /{...} or ?{...} prompt was
    // opened (EnterSearch) -- both the origin incsearch previews matches
    // from and what Escape restores the cursor to on cancel. Also doubles
    // as the range start for a search used as an operator motion
    // (`d/foo<Enter>`) when no operator is pending, mirroring
    // pending_op_start_ for the case where one is.
    CursorPos search_anchor_;

    // :set options (Phase 11) -- deliberately a small, fixed set of plain
    // bools rather than a general options table, matching the plan's own
    // "a small, real set of options mep can actually honor" scope.
    // text_width_ is the one numeric exception (":set textwidth=N"/"tw=N"),
    // for gq's ApplyOperator('q', ...) -> FormatLines wrap width.
    bool ignore_case_ = false;
    bool wrapscan_ = true;
    // `:set pdfautoreload` -- open PDFs follow their files (TickPdfAutoReload).
    bool pdf_auto_reload_ = true;
    int text_width_ = 80;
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
    double caret_delay_sec_ = 0.0;
    double caret_rate_ = 0.0;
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
    int max_fps_ = 0;
    int idle_fps_ = 10;
    // :set pasteindent/nopasteindent (default on) -- whether a multi-line paste
    // is re-aligned onto the indent of wherever it lands (PasteAfter/
    // PasteBefore, and the Insert-mode paste through InsertTextAsTyped) instead
    // of arriving with the indentation of wherever it was copied from. The
    // block's own internal shape is kept either way; see
    // mepindent::ReindentPastedText. Off = the old byte-for-byte paste.
    bool paste_indent_ = true;
    // :set pyindent/nopyindent (default on) -- whether saving a Python buffer
    // first re-indents it onto mep's own 4-space grid (RealignPythonIndent ->
    // pyfmt::RealignIndent). This is the other half of `:set pasteindent`: a
    // paste keeps the shape it was copied with, so a block from a 2-space or
    // tab-indented source lands correctly positioned but internally ragged,
    // and nothing put that right short of reformatting the whole file with
    // `gf`. Indentation only -- quoting, spacing and line breaks are `gf`'s
    // business, not a save's.
    bool py_indent_ = true;
    // :set smarttab/nosmarttab (default on) -- whether one Backspace/Delete
    // press in a line's leading whitespace eats a whole soft tab (kShift
    // columns, back to / up to the nearest tab stop) instead of one space.
    // See mepindent::IndentBackspaceWidth / IndentDeleteWidth.
    bool smart_tab_ = true;
    // :set wrap/nowrap -- whether a buffer row wider than the pane soft-
    // wraps onto extra *visual* rows (main.cpp's DrawPane) instead of
    // running off the right edge. Distinct from text_width_/gq's hard
    // reflow: this never touches buffer content, and the extra visual
    // rows a wrapped row claims are never their own line number (mirrors
    // how a closed fold or org inline image already claims more than one
    // visual slot for one buffer row -- see Wrap()'s own comment).
    bool wrap_ = true;
    // On by default (hybrid "number relativenumber"), unlike every other
    // :set option here -- a plain, unmodified mep should already look
    // like a real editor's default layout (line numbers + a gutter for
    // git/LSP/DAP signs, see ShowRelativeNumbers' own comment) rather
    // than needing an init.lua just to turn on what most users expect.
    bool show_line_numbers_ = true;
    bool show_relative_numbers_ = true;
    bool show_cursorline_ = true;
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
    bool org_images_visible_ = true;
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
    bool org_latex_visible_ = true;
    // Wrapped rendering of over-wide org tables (<leader>otw,
    // Editor::OrgTableWrapVisible()) -- same shape as the flags around
    // it, and like org_latex_visible_ the registry it gates
    // (Buffer::org_table_wrap_rows) is only ever populated while it is
    // on, since those rows are the only thing standing in for the raw
    // table text.
    bool org_table_wrap_visible_ = true;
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
    int org_table_wrap_buffer_ = -1;
    int org_table_wrap_cursor_row_ = -2;  // -2 = nothing planned yet
    int org_table_wrap_sel_lo_ = -1;
    int org_table_wrap_sel_hi_ = -1;
    bool org_table_wrap_math_stale_ = false;  // see OrgTableWrapStale
    size_t org_table_wrap_math_sig_ = 0;       // OrgTableMathSignature() as last planned
    std::vector<char> org_table_wrap_math_rows_;  // rows of the tables last planned (1 = a table row)
    // Org markup concealment / scaled headlines (<leader>otm, <leader>oth):
    // see OrgConcealVisible()/OrgHeadingScaleVisible() for what each gates
    // and why both start on.
    bool org_conceal_visible_ = true;
    bool org_heading_scale_visible_ = true;
    // Scratch for OrgTables() -- reused across calls (one scan per pane
    // per frame), exactly like org_block_cards_ below.
    std::vector<OrgTableGrid> org_tables_;
    // OrgTableAutoAlign's memory of where the cursor was on the previous
    // frame: -1 until the first call, and reset whenever the active
    // buffer changes so a row index from one file can't be applied to
    // another.
    int org_table_last_row_ = -1;
    int org_table_last_buffer_ = -1;
    // Buffer::undo_stack's depth when the cursor entered the table it is
    // currently in -- compared on the way out, so a table is only ever
    // rewritten after a real edit, never after a read-only visit.
    int org_table_entry_undo_depth_ = 0;
    // Org block cards (<leader>otb / mep.org_block_cards_toggle): see
    // OrgBlockCardsVisible()'s own comment for why this one starts on.
    bool org_block_cards_visible_ = true;
    // Org src-block LSP status (<leader>ots / mep.org_lsp_status_toggle):
    // see OrgLspStatusVisible() for why this one starts on too.
    bool org_lsp_status_visible_ = true;
    // Plain cursor line (<leader>otc): see OrgPlainCursorLineVisible()'s
    // own comment. On by default -- the raw text of the row being edited
    // is what an editor should show.
    bool org_plain_cursor_line_ = true;
    // The math preview popup (<leader>otp): see OrgLatexPopupVisible().
    bool org_latex_popup_ = true;
    // The mepml alt text popup (<leader>ota): see MepmlAltPopupVisible()
    // for why this is the one rendering toggle that starts off.
    bool mepml_alt_popup_ = false;
    // Scratch for OrgBlockCards() -- reused across calls (one scan per
    // pane per frame) instead of returning a fresh vector each time.
    std::vector<OrgBlockCard> org_block_cards_;
    // OrgBlockCards / OrgTables, per buffer, across frames: DrawPane asks
    // for both every frame (cards twice), and rescanning a 20k-line Org
    // file each time was most of an idle frame (plans/PERFORMANCE_PLAN.md
    // R6). Reused while the text and everything else the scan reads agree.
    struct OrgCardsCache {
        BufferContentKey key;
        std::string sheets;  // doc_sheet_styles_signature_ (the cards' looks)
        int theme = -1;
        bool rmd_notebook = false;
        std::vector<OrgBlockCard> cards;
    };
    std::unordered_map<int, OrgCardsCache> org_cards_cache_;
    struct OrgTablesCache {
        BufferContentKey key;
        size_t wrap_signature = 0;  // Buffer::org_table_wrap_rows, which the grids are measured against
        std::vector<OrgTableGrid> tables;
    };
    std::unordered_map<int, OrgTablesCache> org_tables_cache_;

    // Command-line/search history (Phase 11) -- Up/Down browse
    // command_history_/search_history_ from most-recent backward.
    // *_index_ == -1 means "not currently browsing" (fresh typing);
    // otherwise it's the index into the history vector currently shown.
    // *_saved_ holds whatever was typed before Up was first pressed, so
    // Down can walk back past the newest entry to it instead of "".
    std::vector<std::string> command_history_;
    int cmd_history_index_ = -1;
    std::string cmd_history_saved_;
    std::vector<std::string> search_history_;
    int search_history_index_ = -1;
    std::string search_history_saved_;

    // Keyed by register name: 'a'-'z' for named registers, '"' for the
    // unnamed register (what plain y/d/p use when no "{reg} was given --
    // it always mirrors the most recent yank/delete, matching Vim).
    // Numbered ("0-"9) and special ("%) registers are a documented stretch
    // goal in VIM_PARITY_PLAN.md, not implemented.
    std::unordered_map<char, Register> registers_;
    // What SyncUnnamedToSystemClipboard last pushed to the system
    // clipboard -- PullSystemClipboard compares against this to detect an
    // external copy (see both methods' comments above).
    std::string clipboard_synced_text_;
    // Insert-mode Ctrl-R seen, waiting for the register name that follows
    // (HandleInsertInput). Cancelled by any non-character key.
    bool insert_pending_ctrl_r_ = false;
    // Same, for the ':' command line and '/' '?' search prompts
    // (HandleCommandInput / HandleSearchInput) -- one flag serves both
    // since the two modes are mutually exclusive.
    bool prompt_pending_ctrl_r_ = false;
    // "{a-z}/"{A-Z} seen before an operator or p/P: which register it
    // should use (0 = none typed, meaning "unnamed"), and whether it was
    // uppercase (append to the existing contents rather than replace).
    // Set by the '"' prefix handling in DispatchNormalKey and consumed
    // (via TakeRegisterSpec) at the point the operator/paste actually
    // runs, so it survives an intervening count/motion/text-object the
    // same way pending_op_ does.
    bool awaiting_register_name_ = false;
    char pending_register_ = 0;
    bool pending_register_append_ = false;

    // Operator pending a motion (e.g. 'd' waiting for 'w'/'$'/'d'...). 0 if
    // none pending.
    char pending_op_ = 0;
    CursorPos pending_op_start_;
    // Count typed before the operator itself (e.g. the "2" in "2d3w"),
    // captured via TakeRawCount() when pending_op_ is set, separately from
    // whatever count precedes the motion that completes it -- Vim
    // multiplies the two together.
    int pending_op_count_ = 0;
    // 'g' waiting for a second key (gg / ge / gE).
    bool pending_g_ = false;
    bool link_hint_request_ = false;  // see TakeLinkHintRequest
    bool pane_pick_request_ = false;  // see TakePanePickRequest
    std::string pane_pick_path_;      // path the pane picker will open once a window is chosen
    // '[' / ']' waiting for a second key -- Lua-registered only
    // (mep.map_bracket_prev/mep.map_bracket_next, e.g. "[e"/"]e" for LSP
    // diagnostic navigation); mep has no built-in bracket motion of its
    // own beyond the unrelated i[/a[ text objects (pending_textobj_scope_).
    bool pending_bracket_prev_ = false;
    bool pending_bracket_next_ = false;
    // 'f'/'F'/'t'/'T' waiting for the target character.
    char pending_find_ = 0;
    // 'i' or 'a' waiting for the object key (w, ", (, p, ...) -- set after
    // an operator (or in Visual mode) when the next key is 'i'/'a', 0
    // otherwise. Kept separate from pending_find_/pending_g_ since it can
    // co-occur with a pending operator the same way those do.
    char pending_textobj_scope_ = 0;
    // Retain the active end after `o` even for a one-line paragraph,
    // whose linewise anchor and cursor can have identical coordinates.
    int visual_direction_ = 1;
    // For ';' and ',' to repeat the last f/F/t/T.
    char last_find_cmd_ = 0;
    char last_find_char_ = 0;
    // '`'/'\'' waiting for the mark letter (a jump *target*, so -- like
    // pending_find_ -- checked whether or not an operator is pending:
    // `` `a `` moves, `` d`a `` deletes to it).
    char pending_mark_jump_ = 0;
    // 'm' waiting for the mark letter to *set*. Kept separate from
    // pending_mark_jump_: unlike ` and ', m is never an operator target.
    bool pending_mark_set_ = false;
    // Ctrl-W waiting for a second key (window commands: w/W/c/s/v).
    bool pending_ctrl_w_ = false;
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
    bool pending_ctrl_c_ = false;
    double pending_ctrl_c_time_ = 0.0;
    // Ctrl-C Ctrl-E waiting for the export-format letter (h/p/o/m/a --
    // TryRunOrgExport's own switch has the exact mapping). Unlike
    // pending_ctrl_c_ above, this final key is a bare, unmodified letter
    // -- back to the ordinary pending_g_/pending_ctrl_w_ shape, consumed
    // via HandleNormalChar's char loop with no timeout needed.
    bool pending_org_export_ = false;
    // 'z' waiting for a second key (scroll commands: z/t/b).
    bool pending_z_ = false;
    // When pending_z_ was last set, in gfx::GetTime() seconds: the fold
    // hint panel (DrawFoldPrefixOverlay, main.cpp) only appears once the
    // prefix has been held a moment, so typing "zc" at speed never
    // flashes a panel on screen, while pausing on `z` explains itself.
    double pending_z_since_ = 0.0;
    // 'Z' waiting for a second key -- only ZZ is implemented (a float
    // pane's "confirm" chord, see CloseFloatPane's force_write param and
    // DispatchNormalKey); real vim's other Z-command, ZQ (discard and
    // quit), has no mep equivalent yet. A bare Z outside a float, or Z
    // followed by anything but a second Z, is silently swallowed.
    bool pending_capital_z_ = false;
    // Per-key state for HandleNormalInput's motion-repeat timer (see its
    // own comment for the wasm/webview lag the hjkl half originally
    // existed to fix). Index: 0=h, 1=j, 2=k, 3=l, 4=Left, 5=Down, 6=Up,
    // 7=Right -- the arrows run through the same timer as the letters so
    // one :set caretdelay/caretrate governs both. They differ only in
    // where the *initial* press comes from: a letter arrives as a
    // gfx::GetCharPressed() codepoint, an arrow (which never produces a
    // char event) as gfx::IsKeyPressed.
    struct MotionRepeatState {
        // GetTime() this key was last observed to go down (IsKeyDown
        // false -> true), or -1 while it's up. A *duration* below some
        // threshold is deliberately not enough on its own to call this a
        // "hold" -- see HandleNormalInput's own comment on why -- this
        // only becomes meaningful once (now - down_since) clears
        // kMotionHoldConfirmSec.
        double down_since = -1.0;
        // GetTime() until which a queued repeat of this key should be
        // discarded rather than acted on -- extended every frame the key
        // is down and the hold is confirmed, so it's always fresh at the
        // moment of release; left alone (not reset) once release starts
        // it counting down, so a late-arriving stale notification within
        // that window gets discarded even though the key itself has
        // already gone back up.
        double discard_until = -1.0;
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
        double last_move_time_ = -1.0;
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
        bool queue_moved_since_down_ = false;
    };
    MotionRepeatState motion_repeat_[8];
    // Accumulates digits typed before a command (e.g. the "5" in "5j");
    // 0 means no count was typed. See TakeRawCount().
    int pending_count_ = 0;
    // 'q' waiting for the register letter to start recording into.
    bool pending_macro_record_ = false;
    // '@' waiting for the register letter (or a second '@' for "last
    // played") to replay.
    bool awaiting_macro_play_ = false;
    // 'r' waiting for the replacement character; the count (default 1) is
    // read at the 'r' keypress itself, same as most operators.
    bool pending_replace_ = false;
    int pending_replace_count_ = 0;

    // --- Repeat (`.`) state ------------------------------------------------
    // The most recently committed repeatable change, in the same key
    // encoding as ReplayKey/ProcessNormalKey/ProcessInsertKey use -- empty
    // until the first change. Only ever replaced wholesale (never edited in
    // place) by ProcessNormalKey/ProcessInsertKey once a change completes.
    std::vector<int> last_change_keys_;
    // In-progress accumulation for the change currently being typed;
    // committed into last_change_keys_ once it completes *and* it actually
    // edited the buffer (change_had_edit_), discarded otherwise (a bare
    // motion, a cancelled operator, a search, ...).
    std::vector<int> change_scratch_;
    bool change_recording_active_ = false;
    bool change_had_edit_ = false;
    // Bumped by PushUndo() -- used instead of comparing undo_stack sizes
    // directly, since that stack is capped (kMaxUndo) and silently stops
    // growing once full, which would otherwise make a real edit look like a
    // no-op change.
    int change_epoch_ = 0;
    // Bumped by SaveBuffer() -- lets Lua-side debounced "on save" consumers
    // (Phase 24 symbols refresh, etc.) detect a save via polling, the same
    // pattern as change_epoch_ above, without needing a synchronous
    // callback dispatched from inside the save call stack.
    int save_epoch_ = 0;
    double now_ = 0.0;
    // Set only while RepeatLastChange's own replay loop is running, so a
    // change replayed by `.` doesn't re-record itself as a *new* last
    // change (keeping a `.`-given count override from silently becoming
    // "sticky" for later bare `.` presses) and doesn't get appended into an
    // in-progress macro recording a second time (the literal '.' keystroke
    // that triggered the replay was already recorded by the outer call).
    bool replaying_change_ = false;

    // Set while InsertTextAsTyped is splicing pasted/register text through
    // ProcessInsertKey: a paste carries its own indentation, so the newline
    // auto-indent and the else/elif/except/finally re-align must NOT fire
    // (they would double-indent the paste). Macro/`.`-repeat replays don't set
    // this -- there, recomputing the indent from context is exactly right.
    bool suppress_type_indent_ = false;

    // --- Macro state ---------------------------------------------------
    // q{a-z}/q{A-Z}: recorded keystrokes (ReplayKey encoding, same as
    // last_change_keys_ above), keyed by lowercase register letter --
    // mep's own choice, not literally Vim's registers_ (those hold yanked
    // *text*, not a keystroke sequence; sharing storage would need a
    // variant type for little real benefit here).
    std::unordered_map<char, std::vector<int>> macros_;
    bool recording_macro_ = false;
    char recording_macro_reg_ = 0;
    std::vector<int> macro_recording_buffer_;
    char last_played_macro_ = 0;  // for @@
    // Set only while PlayMacro's own replay loop is running -- same
    // "don't record your own replay" purpose as replaying_change_, but for
    // macro_recording_buffer_ instead: a macro that calls another macro via
    // "@x" records the literal "@x", not x's expansion (matching Vim: what
    // gets replayed re-resolves live at playback time, e.g. if register x
    // is later redefined). Deliberately does *not* suppress last_change_
    // keys_ bookkeeping -- a change made during macro playback should
    // still become the next `.`-repeatable change, same as if it had been
    // typed directly.
    bool replaying_macro_ = false;
    int macro_replay_depth_ = 0;

    // gv: the mode/anchor/cursor of the Visual selection last exited (by
    // Escape or an operator), captured in EnterNormal(). Global rather
    // than per-buffer/per-pane -- a small simplification versus Vim's
    // per-window memory.
    bool has_last_visual_ = false;
    bool last_visual_linewise_ = false;
    CursorPos last_visual_anchor_;
    CursorPos last_visual_cursor_;

    // --- Visual Block state (Phase 9) ---------------------------------
    // Set by '$' while in Mode::VisualBlock: the block's right edge
    // becomes "each row's own actual end" (a ragged right edge) instead of
    // a fixed column, matching Vim. Cleared on entering a fresh Visual
    // Block selection and by any other motion that changes the column
    // extent (approximates Vim's "sticky $" -- not a byte-for-byte match
    // of every edge case Vim handles, but the common one).
    bool block_to_eol_ = false;
    // The cursor's wanted column in Mode::VisualBlock (Vim's curswant):
    // j/k across a shorter line clamp the cursor, but the block keeps its
    // width. Only trusted while the cursor still sits where clamping this
    // column would put it (see BlockCursorCol), so a cursor moved by
    // anything else falls back to its own column.
    int block_want_col_ = 0;
    // Block-insert (I/A) in progress: which rows/column to replicate
    // block_insert_typed_ onto once Escape closes the Insert session (see
    // FinishVisualBlockInsert).
    bool block_insert_active_ = false;
    int block_insert_top_ = 0;
    int block_insert_bottom_ = 0;
    int block_insert_col_ = 0;
    bool block_insert_eol_ = false;
    std::string block_insert_typed_;

    static constexpr size_t kMaxUndo = 200;
    FrameStats frame_stats_;
    static constexpr size_t kMaxJumplist = 100;
    // ResizeActivePane's default step when the caller doesn't pass one:
    // 5% of the split's extent per call, and the floor either side of a
    // resize is clamped to so neither pane can be squeezed to nothing.
    static constexpr float kDefaultResizeStep = 0.05f;
    static constexpr float kMinPaneShare = 0.05f;
    // Max gap (wall-clock seconds, see Now()) between the two Ctrl-C
    // presses of a Ctrl-C Ctrl-C chord -- see pending_ctrl_c_'s own
    // comment for why a timeout, not a "next key clears it" rule.
    static constexpr double kCtrlCChordTimeoutSec = 0.6;

    bool should_quit_ = false;

    enum class ModKey { Alt, Control, Shift, Super };
    ModKey mod1_ = ModKey::Alt;

    LuaEnv *lua_ = nullptr;
    std::unordered_map<std::string, int> lua_commands_;         // name -> lua ref
    // DapToggleBreakpoint/DapBreakpointLines state: filename -> insertion-
    // ordered 1-indexed line list. Gutter decorations live in the
    // CreateNamespace("dap") namespace -- CreateNamespace is idempotent
    // by name, so no separate cached id is needed here.
    std::unordered_map<std::string, std::vector<int>> dap_breakpoints_;
    std::unordered_map<int, int> termsend_targets_;  // source buffer id -> target (terminal) buffer id
    // GitGutterRefresh/GitNextHunkRow/GitPrevHunkRow/GitPreviewHunkText/
    // GitResetHunk/GitStageHunk state, per buffer: the most recently
    // computed hunks and the diff base's own line content (1-indexed
    // DiffHunk fields index into base_lines 1-based, i.e.
    // base_lines[i-1]). Per buffer rather than one global set because
    // every consumer of it is cursor-relative -- with a single shared
    // set, splitting the window or switching buffers left ]c/hunk
    // preview/stage/reset acting on whichever file happened to be
    // diffed last, against the cursor of a different one.
    struct GitSignState {
        std::vector<DiffHunk> hunks;
        std::vector<std::string> base_lines;
        std::string base;          // the revision `hunks` was computed against
        std::string filename;      // the buffer's path at spawn time, to catch a reused buffer id
        int change_epoch = -1;     // ChangeEpoch() when the diff was spawned
        bool line_hl = false;      // whole-line tint setting the decorations were built with
        bool pending = false;      // a `git show` for this buffer is in flight
        bool valid = false;        // false = no usable diff (not a repo, bad ref, git missing)
        double last_run = 0.0;     // Now() of the last spawn, for the debounce
    };
    std::unordered_map<int, GitSignState> git_signs_;
    // vim-gitgutter's `highlight_lines`: tint every hunk row's background
    // as well as marking it in the sign column. Off by default (gitsigns'
    // own default too) -- pushed here from mep.git_gutter_line_hl through
    // GitGutterTick, which invalidates every cached diff when it flips so
    // the change shows up without waiting for the next edit.
    bool git_gutter_line_hl_ = false;
    // Minimum seconds between two `git show` spawns for the same buffer.
    static constexpr double kGitGutterDebounceSec = 0.4;
    // The same, for a buffer whose last diff produced nothing usable --
    // see GitGutterTick.
    static constexpr double kGitGutterRetrySec = 5.0;
    /**
     * @brief Returns the current buffer's cached git-gutter diff, or nullptr if it has none.
     */
    const GitSignState *CurGitSigns() const;
    // Pointer into the current buffer's hunks, valid only until the next
    // refresh of that buffer -- every caller uses it immediately.
    const DiffHunk *GitHunkAtCursor() const;
    // Snippet sessions, innermost last -- see SnippetSession's own comment.
    std::vector<SnippetSession> snip_stack_;
    // The session buffer's text as of the last SnippetSync: the next sync
    // diffs against it to find what changed.
    std::vector<std::string> snip_snapshot_;
    // The current stop's placeholder is "selected": the next typed
    // character replaces it, Backspace/Delete remove it (SnippetBeforeInsertKey).
    bool snip_select_pending_ = false;
    int snip_ns_ = -1;  // decoration namespace: placeholder highlight + choice hint
    long long insert_typed_count_ = 0;
    // Private helpers for the session engine above.
    void SnippetApplyEdit(const SnipEdit &ed);
    void SnippetReplaceRange(SnipPos s, SnipPos e, const std::string &text, SnippetStop *target,
                             SnippetMirror *mirror_target);
    std::string SnippetRangeText(SnipPos s, SnipPos e) const;
    void SnippetGoToStop(int index);
    void SnippetUpdateMirrors();
    void SnippetRefreshDecorations();
    void SnippetTakeSnapshot();
    bool SnippetPosValid(SnipPos p) const;
    std::unordered_map<std::string, int> normal_mappings_;      // key -> lua ref
    std::unordered_map<std::string, int> visual_mappings_;      // key -> lua ref
    // repeat: see RegisterMod1Mapping's own doc -- whether HandleMod1Shortcuts
    // should keep re-firing this one while the key is held, at the OS
    // key-repeat rate, instead of only on the initial press. normal_only:
    // skipped (left unconsumed) outside Mode::Normal.
    struct Mod1Mapping {
        int lua_ref = 0;
        bool repeat = false;
        bool normal_only = false;
    };
    std::unordered_map<std::string, Mod1Mapping> mod1_mappings_;  // key -> mapping
    std::unordered_map<std::string, int> g_mappings_;            // g-prefixed key -> lua ref
    std::unordered_map<std::string, int> visual_g_mappings_;     // Visual-mode g-prefixed key -> lua ref (see RegisterVisualGMapping)
    std::unordered_map<std::string, int> bracket_prev_mappings_;  // [-prefixed key -> lua ref
    std::unordered_map<std::string, int> bracket_next_mappings_;  // ]-prefixed key -> lua ref
    // Optional human-readable description for a mep.map() binding, keyed
    // by "<mode-char>:<key>" (e.g. "n:gcc", "v:gc") so Normal/Visual
    // mappings of the same key text can't collide. Populated only when
    // the caller passes opts.desc -- entirely separate from whichkey's
    // own WhichKeyBinding registry (leader-sequence only), this is the
    // *general* mep.map registry AllMappingDescriptions() (public, above)
    // exposes for the help picker's keybinding introspection
    // (NVIM_PARITY_PLAN.md Phase 25).
    std::unordered_map<std::string, std::string> mapping_descriptions_;
};

#endif  // MEP_EDITOR_H
