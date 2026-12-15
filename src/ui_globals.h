#ifndef MEP_UI_GLOBALS_H
#define MEP_UI_GLOBALS_H

// The driver's plain-value globals (fonts, flags, sizes, popup anchors,
// per-frame rects and scroll/drag scalars): C variables, defined in
// ui_globals.c, that main.cpp and the ui_*.cpp files share (C migration
// Stage 11, `ui_state.h` to C). The globals with container types are
// still C++ and live in ui_state.h.

#include <stdbool.h>

#include "base/defaults.h"
#include "base/str.h"
#include "gfx/types.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_UI_STR mep_cxx::StrField
extern "C" {
#else
#define MEP_UI_STR Str
#endif

#define UI_DEFAULT_FONT_SIZE 33.75f

// The editor, for C code that needs EditorState (theme lookups, sessions).
// Set first thing in main(); g_editor itself is a C++ object.
struct EditorState;
extern struct EditorState *g_ui_editor;

// Struct-typed state. Their C++ default member initializers (MEP_DEFAULT)
// are what `T{}` resets to; the C definitions in ui_globals.c spell the
// same values out.

// Where the focused row-cursor pane (the file tree) drew its cursor row this
// frame -- recorded by DrawPane, read by DrawFilePreviewFloat to put the
// preview box level with the row it previews. pane_id -1: not drawn.
typedef struct RowCursorAnchor {
    int pane_id MEP_DEFAULT(-1);
    float y MEP_DEFAULT(0);
} RowCursorAnchor;
extern RowCursorAnchor g_row_cursor_anchor;

// Scrollbar drag state -- same "global struct, threshold-free since a
// scrollbar thumb has no click-vs-drag ambiguity" idiom as g_pane_drag,
// but kept separate: dragging a scroll position is a different action
// shape (target a fraction, not resize a split/sidebar) from anything
// PaneDragState already models.
typedef struct OfficeScrollDragState {
    bool active MEP_DEFAULT(false);
    float grab_offset_y MEP_DEFAULT(0.0f);  // mouse.y - thumb.y at drag start, kept constant through the drag
} OfficeScrollDragState;
extern OfficeScrollDragState g_office_scroll_drag;

// Orbit/pan camera drag, grabbed at mouse-down -- same shape as
// ImageEditorPanDragState above, but tracking yaw/pitch/target instead of
// pixel pan offsets.
// The CAD pane's camera drag (Part L.1). A separate one from the 3D
// modeller's below rather than a shared one, because the two panes can
// both be on screen and a drag belongs to the pane it started in -- which
// the buffer id is what records.
typedef struct CadCameraDragState {
    bool active MEP_DEFAULT(false);
    bool panning MEP_DEFAULT(false);  // false = orbiting
    int buffer_id MEP_DEFAULT(-1);
    float last_x MEP_DEFAULT(0.0f), last_y MEP_DEFAULT(0.0f);
} CadCameraDragState;
extern CadCameraDragState g_cad_camera_drag;

// Rectangle (rubber-band) multi-vertex selection: started whenever a
// mesh-edit-mode mouse-down misses every vertex, instead of immediately
// clearing the selection -- a plain click (drag distance under
// kModel3DBoxSelectMinPx) still clears/no-ops exactly like before, but a
// real drag instead selects every vertex whose on-screen projection falls
// inside the box on release. Coordinates are viewport-local (same space as
// `local_mouse`), not screen-absolute, so the box is agnostic to where the
// pane itself sits on screen.
typedef struct Model3DVertexBoxSelectState {
    bool active MEP_DEFAULT(false);
    int buffer_id MEP_DEFAULT(0);
    float start_x MEP_DEFAULT(0), start_y MEP_DEFAULT(0);
} Model3DVertexBoxSelectState;
extern Model3DVertexBoxSelectState g_model3d_vertex_box_select;

// The active-pane terminal's live-grid rect + cell geometry this frame,
// captured in DrawPane's term_sess branch (live-grid path only) and
// consumed by UpdateTerminalMouseInteraction to hit-test and translate the
// mouse into a grid cell. buffer_id < 0 means no interactive terminal grid
// was drawn this frame (Ctrl-\ Ctrl-N snapshot, or no terminal focused) --
// the same stale-guard style as g_pane_border_rects.
typedef struct TerminalGridCapture {
    int buffer_id MEP_DEFAULT(-1);
    bool is_active MEP_DEFAULT(false);
    float grid_x MEP_DEFAULT(0), grid_y MEP_DEFAULT(0);  // top-left pixel of cell (0,0)
    float cell_w MEP_DEFAULT(0), cell_h MEP_DEFAULT(0);
    int cols MEP_DEFAULT(0), rows MEP_DEFAULT(0);
} TerminalGridCapture;
extern TerminalGridCapture g_terminal_grid;

typedef struct ViewerDragState {
    bool active MEP_DEFAULT(false);
    bool panning MEP_DEFAULT(false);
    bool scrubbing MEP_DEFAULT(false);
    int buffer_id MEP_DEFAULT(-1);
    float last_x MEP_DEFAULT(0.0f), last_y MEP_DEFAULT(0.0f);
} ViewerDragState;
extern ViewerDragState g_viewer_drag;

extern GfxFont g_font;
extern float g_font_size;
extern float g_char_width;
#if !defined(__EMSCRIPTEN__)
// False for `--no-session`, which must not touch the real data dir at all
// (tests spawn mep with it) -- read straight from argv before the window
// opens, since all of this is needed before main()'s own argument loop runs.
extern bool g_window_state_persist;
extern bool g_window_state_primed;
// When the state last stopped changing, so a resize or a zoom burst is not
// written a frame at a time.
extern double g_window_state_settled_since;
#endif
// Nerd Font icon glyphs (Private Use Area codepoints), reloaded alongside
// g_font at the same size in ApplyFontSize -- a *separate* font rather
// than folding these into g_font's own atlas, since g_font is loaded with
// no explicit codepoint list (LoadFontFromMemory's default ASCII 32..126
// range) and raylib bakes one atlas per LoadFontFromMemory call from one
// font file; there's no "add more glyphs from a second file" API. Backing
// data is icon_font_data.h, a pyftsubset subset of Symbols Nerd Font Mono
// covering kIconCodepointRanges/kIconCodepointExtras below -- the full
// font is ~10,000 glyphs/2.5MB; this subset is ~2,600 glyphs/~1.1MB.
extern GfxFont g_icon_font;
// Fourth-tier fallback font, below g_icon_font and g_symbol_font -- for
// emoji, which none of the other embedded fonts have any coverage of at
// all (JetBrains Mono, Symbols Nerd Font Mono, and Noto Sans Symbols 2
// each map zero codepoints above U+1F000; starship's default deno module
// prompt-emitting U+1F995 into :terminal was the motivating case).
// Backing data (emoji_font_data.h) is a pyftsubset subset of MONOCHROME
// Noto Emoji -- see that header for why not NotoColorEmoji.
extern GfxFont g_emoji_font;
// Third-tier fallback font, below g_font/g_terminal_font (JetBrains Mono)
// and g_icon_font (Symbols Nerd Font Mono) -- for ordinary (non-PUA)
// Unicode symbols that are in *neither* of those. Found empirically, not
// speculatively: a real captured Claude Code TUI session running inside
// :terminal used U+23F5 (doubled, its "auto mode on" indicator) and
// U+2733, and `fc-query --format='%{charset}\n'` against both embedded
// fonts confirmed neither has either codepoint at all -- widening their
// requested codepoint list can't fix a glyph the source font simply
// doesn't contain. Backing data (symbol_font_data.h) is a pyftsubset
// subset of Noto Sans Symbols 2 covering Miscellaneous Symbols/Dingbats/
// media-control-symbols plus the full Braille Patterns block (CLI
// spinner glyphs, absent from every other embedded font) -- broad
// enough to also preempt likely-similar future gaps (star/weather/
// card-suit/media-transport glyphs some other TUI reaches for) without
// embedding the much larger full Noto Sans Symbols family.
extern GfxFont g_symbol_font;
// Same "separate atlas, same reload point" pattern as g_icon_font just
// above, for LaTeX-math rendering (main.cpp's own HTML-pane math layout,
// further down): g_font's baked set is ASCII-only, and Greek letters/math
// operators aren't in it. Baked from the *same* embedded TTF
// (kJetBrainsMonoRegularTtf) rather than a second font file, just with a
// wider explicit codepoint list -- JetBrains Mono already covers this
// range, no new embed needed. Kept separate from g_font itself (rather
// than widening g_font's own bake) specifically so g_glyph_index's
// ASCII-only fast path (see its own comment, just above ApplyFontSize)
// never has to change.
extern GfxFont g_math_font;
// The serif tier of the LaTeX-math typesetter, from the same embedded
// Liberation faces the office panes use. Maths is set in a serif with real
// italics -- which is what a reader recognises as an equation rather than
// as a line of code -- so a variable draws from the italic face and an
// operator, a digit or a \text run from the upright one, with g_math_font
// above kept only as the fallback for the symbols Liberation Serif has no
// glyph for (kMathSerifCodepoints says which is which). Baked once at
// startup at a fixed oversampled size rather than per-zoom like
// g_math_font: math font sizes come from the *document* (an HTML page's
// CSS, an org heading's scale), not from the UI font size, so there is no
// single size to track.
extern GfxFont g_math_serif_font;
extern GfxFont g_math_serif_italic_font;
extern GfxFont g_math_serif_bold_font;
// RequestTextGlyph added a codepoint; the frame loop re-bakes g_math_font
// once, between frames, rather than mid-draw.
extern bool g_math_rebake_pending;
// Same "separate atlas, same reload point" pattern as g_icon_font/
// g_math_font above -- for VTerm cell rendering (DrawTerminalGrid,
// further down). A real shell prompt (starship et al., already the
// motivating case for TERM=xterm-256color -- see Editor::TerminalSpawn's
// own comment) and most full-screen TUIs lean heavily on box-drawing/
// block-element glyphs for borders and progress bars, general-purpose
// arrows/punctuation, and Powerline's own separator glyphs for prompt
// segments -- none of which are in g_font's ASCII-only bake, so every
// cell using one silently drew as a blank/missing-glyph box: unlike
// plain scrolling text, a full-screen program repaints its *entire*
// UI chrome out of these on every redraw, so the effect wasn't a rare
// missing character here and there, it was borders, spinners, and
// prompt segments looking broken or invisible throughout the whole
// pane. Confirmed present in the embedded JetBrains Mono TTF via
// `fc-query --format='%{charset}\n'` before adding each range below --
// requesting a codepoint the font doesn't actually have is harmless
// (raylib just skips it), but there's no point bloating the atlas with
// ranges verified absent (Braille patterns U+2800-28FF, used by some
// spinner styles, are NOT in this font at all -- covered instead by
// g_symbol_font's Noto Sans Symbols 2 subset, which has the whole
// block; TerminalCellFont's symbol tier picks them up).
extern GfxFont g_terminal_font;
// The 4 Liberation Sans weight/style variants for WYSIWYG office panes
// (Editor::OfficeSession) -- unlike g_font, these are loaded once at a
// fixed oversampled base size and never reloaded, since office text is
// drawn at many different sizes in the same frame (body text, several
// heading levels, per-session zoom) rather than one global size the way
// the main buffer's g_font_size is; raylib's DrawTextEx scales a baked
// atlas to any requested size, just like drawing g_font at other sizes
// already does elsewhere (e.g. MenuFontSize()).
extern GfxFont g_office_font_regular;
extern GfxFont g_office_font_bold;
extern GfxFont g_office_font_italic;
extern GfxFont g_office_font_bolditalic;
// Liberation Serif/Mono: the other 2 selectable font families
// (DocFormat::font_family, office_doc.h) -- real, distinct glyph atlases
// (office_font_data_serif.h/office_font_data_mono.h), same OFL-licensed
// family and baking convention as the Sans set above, not just a stored
// label with no visual effect.
extern GfxFont g_office_font_serif_regular;
extern GfxFont g_office_font_serif_bold;
extern GfxFont g_office_font_serif_italic;
extern GfxFont g_office_font_serif_bolditalic;
extern GfxFont g_office_font_mono_regular;
extern GfxFont g_office_font_mono_bold;
extern GfxFont g_office_font_mono_italic;
extern GfxFont g_office_font_mono_bolditalic;
extern int g_open_menu;
extern bool g_show_help_overlay;
// Set by DrawPane (for the active pane only) when a hover tooltip should be
// shown, then actually drawn once by the caller after the whole pane tree
// finishes -- see the hover-tooltip comment on DrawPane's own hover block.
extern bool g_hover_popup_pending;
extern float g_hover_popup_x;
extern float g_hover_popup_y;
// The top of the cursor's own row (g_hover_popup_y is its bottom), plus
// whether the popup should prefer growing upward off of it. Only the
// Insert-mode parameter hint asks: the completion list is already drawn
// just below the cursor, and this popup is drawn after it (deliberately,
// see its call site), so a hint left below would paint straight over the
// candidate list it is supposed to be read alongside.
extern float g_hover_popup_row_top;
extern bool g_hover_popup_prefer_above;
extern int g_office_dropdown_open;
// Which pane's Run-button "Setup" dropdown (DrawPane's header controls,
// RUNBUTTON_PLAN) is open, keyed by Pane::id -- same single-int, no-
// click-away-close convention as g_office_dropdown_open just above (one
// "Setup..." item, so a bespoke Menu/MenuItem instance would be pure
// overhead). -1 = none. g_run_button_menu_anchor is that pane's Run
// button rect as of the frame the dropdown was opened (or last redrawn),
// so DrawRunButtonMenu can anchor just below it without DrawPane having
// to hand geometry back some other way.
extern int g_run_button_menu_pane;
extern GfxRectangle g_run_button_menu_anchor;
// Which notebook code cell's kernel dropdown is open (DrawPane's cell
// header). buffer id + 0-based cell index identify the cell; -1/-1 = none.
// Same single-target, no-modal-mode convention as g_run_button_menu_pane
// above. The anchor is the kernel chip's screen rect as of the frame it
// was opened/last redrawn, so DrawNotebookKernelMenu can drop the list
// right below it.
extern int g_notebook_kernel_menu_buffer;
extern int g_notebook_kernel_menu_cell;
extern GfxRectangle g_notebook_kernel_menu_anchor;
extern GfxRectangle g_notebook_kernel_menu_rect;
// Which pane's org insert-block dropdown (DrawPane's header controls --
// the code-block button next to Run) is open, keyed by Pane::id; -1 =
// none. Same single-target convention as the two menus above. The anchor
// is that button's rect as of the frame it was last drawn (refreshed
// every frame rather than only on the opening click, so the list stays
// glued to the button when a split resizes underneath it); the rect is
// the dropdown's own bounds, for the click-away-closes test in
// DispatchChromeClicks -- which deliberately spares the anchor too, so a
// second click on the button toggles the menu shut instead of closing it
// and having the button's own region reopen it in the same click.
extern int g_org_block_menu_pane;
extern GfxRectangle g_org_block_menu_anchor;
extern GfxRectangle g_org_block_menu_rect;
// Set by DrawPane while the *owning* pane draws that button, and cleared
// by DrawOrgInsertBlockMenu (which runs after every pane, once per frame)
// as it reads it: an open menu whose button wasn't drawn this frame has
// nothing left to hang off -- the pane was closed or zoomed away, its
// buffer was switched to a non-org one, a viewer session took the buffer
// over, the tab strip got too narrow for the controls -- so the menu
// closes itself instead of floating over whatever replaced it.
extern bool g_org_block_button_drawn;
// The org *export* button's dropdown, immediately left of the insert-block
// button in the same pane header -- identical state shape and identical
// lifetime rules (see the three globals just above, and DrawPaneHeaderMenu
// which is the shared body both dropdowns are drawn by). Kept as its own
// set rather than one "which org header menu is open" enum because the two
// buttons sit side by side: clicking one while the other is open must open
// it, and a single shared slot plus DispatchChromeClicks' spare-the-anchor
// rule would have the outgoing menu's dismissal and the incoming button's
// toggle fight over the same click.
extern int g_org_export_menu_pane;
extern GfxRectangle g_org_export_menu_anchor;
extern GfxRectangle g_org_export_menu_rect;
extern bool g_org_export_button_drawn;
// Docs-style status line's zoom-slider drag state -- same "continuous drag,
// handled directly where it's drawn rather than via a separate Update*"
// shape as the slider itself (self-contained, unlike the scrollbar which
// needed this frame's DrawPane geometry so it lives in a sibling Update*
// function instead).
extern bool g_office_zoom_drag;
// Outline (left) / Format-Insert (right) panel open/tab state -- plain
// globals, same "one office pane in view at a time" convention as
// g_office_dropdown_open, rather than per-buffer OfficeSession fields:
// this is transient UI chrome state, not document state worth persisting
// per buffer.
extern bool g_office_outline_open;
extern bool g_office_format_open;
extern int g_office_format_tab;  // 0 = Format, 1 = Insert
// --- In-pane image editor (IMAGE_EDITOR.md) UI chrome state -- plain
// globals, same "one pane in view at a time, transient chrome rather than
// per-buffer session state" convention as the office block above. ---
// Which menubar dropdown (File=0/Edit=1/Layer=2/View=3) is open.
extern int g_imgedit_dropdown_open;
// HSV color-picker popup, opened by clicking the primary/secondary swatch.
extern bool g_imgedit_picker_open;
extern int g_imgedit_picker_target;  // 0 = primary, 1 = secondary
// --- In-pane 3D modeler (MODEL3D.md) UI chrome state -- same "plain
// globals, one pane in view at a time" convention as the image-editor block
// above. ---
extern int g_model3d_dropdown_open;  // which menubar dropdown (File=0/Edit=1/Add=2/View=3) is open
// One reusable default material for every DrawMesh call -- its albedo color
// is overwritten per-object right before each draw (see DrawModel3DPane),
// which is enough to tint an untextured mesh under raylib's default shader.
// Its albedo *texture* is likewise overwritten per-object: an object with a
// Phase 3 texture binds its own GPU texture; one with none is reset back to
// `g_model3d_default_white_texture` (captured once, right after
// LoadMaterialDefault() first sets it) so a textured object drawn earlier
// in the same frame can't leak its texture onto a later untextured one.
extern GfxMaterial g_model3d_default_material;
extern bool g_model3d_default_material_loaded;
extern GfxTexture2D g_model3d_default_white_texture;
extern GfxRectangle g_pane_control_tooltip_anchor;
// Deferred tooltip for DrawPane's header controls (play/split/close): set
// by whichever DrawPane call finds its own hover this frame, drawn once
// after the whole pane tree so it always paints over every pane rather
// than risking a later sibling pane's DrawPane call overwriting it (same
// "collect during traversal, draw once at the end" idiom as
// g_ui_click_regions itself). Empty text = nothing to draw. (C++ sees a
// StrField over the same Str.)
extern MEP_UI_STR g_pane_control_tooltip_text;
extern bool g_hint_mode_active;
extern bool g_pane_pick_active;
// Double-click detection state for sidebar rows -- GLFW/raylib has no
// built-in notion of a double-click, so this is the same "two presses
// within a short wall-clock window" idiom Editor::pending_ctrl_c_ already
// uses for its own Ctrl-C Ctrl-C chord (see its own header comment for
// why a timeout, not "next event clears it", is the right tool once
// timing rather than an intervening keystroke is what distinguishes the
// two cases).
extern double g_last_sidebar_click_time;
extern int g_last_sidebar_click_id;
extern int g_last_sidebar_click_row;
// Same double-click idiom, for double-clicking a Gantt row's label to
// rename it in place (UpdateGanttMouseInteraction). Keyed by headline
// index rather than a (sidebar id, row) pair since only one Gantt view is
// ever being interacted with at a time.
extern double g_last_gantt_click_time;
extern int g_last_gantt_click_headline;
// Which Kanban column (if any) has its "..." rename/delete popup open --
// (buffer_id, column_index) so two panes each showing a different board
// can't cross-talk through a single shared index, mirroring
// g_office_dropdown_open's single-open-popup convention otherwise.
extern int g_kanban_col_menu_buffer;
extern int g_kanban_col_menu_col;
extern int g_clean_gantt_export_buffer;
// raylib's GetGlyphIndex(font, codepoint) -- called by DrawTextEx once and
// then again inside DrawTextCodepoint, so twice per character drawn -- is a
// linear scan over every loaded glyph (95 of them here: the default ASCII
// 32..126 set LoadFontFromMemory falls back to when given no explicit
// codepoint list). Paid on every visible character of every line, every
// frame, that's the single largest per-frame cost in the app once a pane
// has any real amount of text in it, and it's what made typing feel
// laggy: the editor was never more than a frame behind a keystroke, but
// frames themselves were slow enough (compounded by the software-rendered
// GL launcher/serve.ts forces WebKitGTK into) that bursts of fast typing
// visibly fell behind. Cached once here into a flat array so the hot
// per-character draw path (DrawLineFast below) is an O(1) lookup instead.
extern int g_glyph_index[95];
// The screen band a pane's rows are being drawn into (DrawPane sets it
// around its row loop): wrap pieces wholly outside it are skipped, so a
// 1 MB soft-wrapped line no longer draws its ~9k off-screen slices every
// frame (plans/PERFORMANCE_PLAN.md 3.4). Unbounded outside a pane's rows.
extern float g_wrap_cull_top;
extern float g_wrap_cull_bottom;
extern double g_font_settle_deadline;  // 0 = no re-bake pending
extern bool g_font_settle_bake_started;  // settle-triggered icon+emoji bake is in flight
// Whether the popup was already on screen *before* this frame. The click
// that opens the popup (a card's gear button) is dispatched earlier in
// the same frame this overlay first draws in, and IsMouseButtonPressed
// is still true for the rest of it -- without this, that one click would
// be seen a second time here, by whichever row happened to be under the
// pointer. Reset at the draw call site whenever the popup isn't up.
extern bool g_org_settings_overlay_armed;
// File preview float (Editor::FilePreview, editor_file_preview.cpp): a
// compact box beside the focused file tree showing the row under its
// cursor -- a text file's first lines, an image, a PDF's first page. Kept
// small on purpose (at most ~40% of the screen across, ~45% down) and
// level with the cursor row, on whichever side of the tree has room.
extern GfxTexture2D g_file_preview_tex;
extern unsigned g_file_preview_tex_gen;
extern GfxTexture2D g_picker_file_preview_tex;
extern unsigned g_picker_file_preview_tex_gen;
// Sidebar popout (mod1+m, Editor::ToggleSidebarPopout): the focused
// sidebar zoomed into a picker-sized centered float -- its flattened rows
// on the left (the exact same FlattenSidebar rows, cursor, scroll_offset
// and row hit-rects the docked panel uses, so every key/click behaves
// identically in both views) and, when the sidebar registered an
// on_preview source (mep.sidebar_set_on_preview), a preview column on the
// right: file contents for the file tree, `git diff` for git status, the
// org subtree for a todo, the definition's source for a structure item.
// The docked panel keeps drawing underneath (dimmed by DrawFloatFrame's
// overlay) so the pane layout doesn't reflow for a temporary zoom.
//
// Modal for the mouse while up: the interaction rects DrawPaneTree/
// DrawSidebars/DrawTabBar registered this frame are dropped so only the
// float's own rows (re-registered below) respond, and DispatchChromeClicks
// collapses the popout on a click outside its box.
extern GfxRectangle g_sidebar_popout_rect;
// The floating editable pane (Editor::OpenFloatPane; the Todo sidebar's
// 'e'): DrawFloatFrame's centered box at the popout/picker overlays' own
// 80%/80% footprint, with an ordinary DrawPane inside it -- header,
// gutter, cursor, wrap and scroll all exactly as a docked pane's, since
// it *is* a Pane (CurPane() resolves to it while open). Modal for the
// mouse the same way DrawSidebarPopout is: every click region/geometry
// the docked chrome registered this frame is dropped first, so only the
// float's own header buttons and body remain clickable, and
// DispatchChromeClicks treats a click outside the box as dismiss.
extern GfxRectangle g_float_pane_rect;
// Status-bar now-playing pill (DrawFrame's status line): the title is far
// wider than a chip, so it scrolls through a fixed window. The marquee is
// phased off a start time rather than a per-frame offset so it is
// frame-rate independent and restarts at the title's first character
// whenever the track changes. (C++ sees a StrField over the same Str.)
extern MEP_UI_STR g_youtube_chip_title;
extern double g_youtube_chip_title_since;
// The pill's right-click miniplayer (DrawYoutubeMiniplayer): a small
// floating player -- the live picture plus a one-row transport -- popped
// up above the pill, for peeking at a hidden player (ToggleYoutube) or
// one scrolled out of view without bringing its pane back. Same
// single-open, non-modal, click-away-closes convention as
// g_notebook_kernel_menu_buffer: `g_youtube_mini_anchor` is the pill's
// own rect (refreshed every frame the pill draws, since its width moves
// with the time readout), `g_youtube_mini_rect` the popup's, and
// `g_youtube_mini_pill_drawn` is the pill telling the popup it is still
// there this frame -- the popup folds up by itself when the track ends
// or the status bar goes away, instead of floating over nothing.
extern bool g_youtube_mini_open;
extern GfxRectangle g_youtube_mini_anchor;
extern GfxRectangle g_youtube_mini_rect;
extern bool g_youtube_mini_pill_drawn;
// The floating always-on-top viewer (DrawYoutubePip, opened from the
// miniplayer's own button): just the picture, drawn after every pane,
// sidebar, dropdown and toast, moved with a mod1(Alt)+left drag, closed
// with its button or mod1+d (playback carries on, like hiding the pane).
// A click on it gives it keyboard focus (HandleYoutubePipInput then eats
// the keys until Escape or a click elsewhere); the rect is remembered
// across close/reopen, zero width = not placed yet.
extern bool g_youtube_pip_open;
extern bool g_youtube_pip_focused;
extern GfxRectangle g_youtube_pip_rect;
extern bool g_youtube_pip_dragging;
extern GfxVector2 g_youtube_pip_drag_offset;
// mod1+right drag resizes it (16:9 kept, top-left corner anchored):
// the press point and the width at the press.
extern bool g_youtube_pip_resizing;
extern GfxVector2 g_youtube_pip_resize_from;
extern float g_youtube_pip_resize_w0;
// Resolves a CSS length to layout pixels. `rem_px` is the document's root font
// size in layout pixels (ctx.base_font_size: the editor font, times pane zoom
// for the browser pane). CSS `px` values scale by rem_px/16 -- pages are
// authored against the browser default of 1rem = 16px, so this keeps their
// px-to-text proportions at mep's font size and zoom, exactly how browser zoom
// scales px lengths. Raw px against ~2x-of-16px text made a `width:220px`
// sidebar hold about half the words a real browser fits (labels truncated) and
// px columns wrap far too early.
// The viewport vw/vh units resolve against, set from the layout ctx at the
// top of every LayoutHtmlDoc pass (0x0 for the mepml block renderer, which
// has no scrolling viewport -- a vh length there resolves to 0, i.e. behaves
// as if unset). File-scope rather than threaded through every ResolveCssLength
// call site, matching g_font_size's own precedent; layout runs only on the
// main thread.
extern float g_css_viewport_w;
extern float g_css_viewport_h;
// Top-left of the primary-color swatch, drawn at the bottom of the left
// tool sidebar by DrawImageEditorPane, remembered across the frame so the
// color-picker popup (drawn after the canvas, at the bottom of the same
// function) can anchor itself off it without threading the rect through
// as a parameter.
extern float g_imgedit_swatch_x;
extern float g_imgedit_swatch_y;
// The pane being drawn's theme-colours state (PresSession::theme_colors),
// set by DrawPresPane: while on, every colour of a slide goes through
// PresTheme -- its lightness placed on the gradient from the theme's text
// colour to its background, as the PDF viewer recolours a page.
extern bool g_pres_themed;
extern GfxColor g_pres_theme_fg;
extern GfxColor g_pres_theme_bg;
extern GfxRectangle g_pres_toolbar_rect;  // (for the pane's catch-all click exclusion)
extern double g_pres_last_click_time;
extern int g_pres_last_click_shape;
// The buffer-swap part of the last DrawEditor (EndDrawing, which blocks on
// vsync), so the frame stats can report CPU work without it.
extern double g_frame_swap_ms;
// Same shape as UpdateKanbanMouseInteraction, for a Gantt bar's body
// (Move), either edge (ResizeStart/ResizeEnd), or -- for a milestone with
// no DEADLINE yet -- the last edge_zone px of its 40px virtual hit-box,
// which starts a ResizeEnd drag that *creates* one (GanttSetHeadlineDate
// already writes a brand-new DEADLINE: line for this case; DrawGantt's own
// live-preview math already falls back to drag_orig_scheduled when
// drag_orig_deadline is absent, mirrored below at release time). Unlike
// Kanban's column/row snap-to-slot drop, the live delta is continuous
// pixels-to-days (rounded), matching DrawGantt's own live preview math
// exactly so the bar never visibly jumps at release.
// The spreadsheet grid's mouse: column/row edge drags to resize, a
// double-click on an edge to autofit, a click to put the cursor on a cell,
// a drag to select a range, and a click on a column header to open its
// menu. Modelled on UpdateGanttMouseInteraction below, which already does
// the divider-drag half of this for the Gantt label column: a 4px grab
// zone, a latch on the session, and a clamped assignment while the button
// is held.
//
// Everything here reads the slots BuildSheetSlots produced, never its own
// idea of where a cell is -- which is what makes a click land on the cell
// it visibly points at even with per-column widths, a zoom, frozen bands
// and a filtered display order all in play at once.
extern double g_sheet_last_edge_click_time;
extern int g_sheet_last_edge_click_col;
extern int g_sheet_last_edge_click_row;

// Two presses on the same target closer together than this are a double-click.
#define UI_DOUBLE_CLICK_THRESHOLD_SEC 0.4

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_GLOBALS_H
