#ifndef MEP_PURE_C_UI_STATE_H
#define MEP_PURE_C_UI_STATE_H

// Pure-C build only (plans/PURE_C_SPRINT_PLAN.md S3, W1b): the C version of
// src/ui_state.h, the frame loop's shared header. It declares the types,
// constants, globals and functions that src/pure_c/main.c and the
// src/pure_c/ui_*.c files (the translations of src/main.cpp and
// src/ui_*.cpp, which were `namespace mep_ui`) use from one another.
// Because `#include "ui_state.h"` searches the including file's directory
// first, a .c file in src/pure_c/ gets this header, never the C++ one.
//
// How to read it
// --------------
// - Most of the driver's globals (fonts, flags, sizes, per-frame rects,
//   ~180 of them) were already C: they are in src/ui_globals.h, defined in
//   src/ui_globals.c, and this header includes it. The globals declared
//   below are the ones that were still C++ in ui_state.h (container- or
//   struct-typed), plus g_editor. They are DEFINED in main.c, in the order
//   given here (main.cpp's order). Each one says what it starts as.
// - Every prototype is tagged `// <file>`: the C++ file that holds the body,
//   so whoever translates that file into src/pure_c/<file>.c defines it.
//   `static inline` functions here were C++ inline shims over C code that
//   already exists (ui_text.c, ui_office.c, ...); they need no translation.
// - Type mapping: std::string param -> StrView; std::string return -> Str
//   (caller frees); T & -> T *; const T & -> const T *; std::vector<T> ->
//   an ARRAY typedef (TList); std::function / lambdas -> UiAction (below);
//   unordered_map keyed by an int or a pointer -> IntMap (base/map.h; a
//   pointer key is (uint64_t)(uintptr_t)ptr); shared_ptr / unique_ptr ->
//   an owning pointer; Mode -> EditorMode; Editor::NotifyLevel ->
//   EditorNotifyLevel; ThemeColor stays ThemeColor; gfx::X -> GfxX;
//   Buffer::OrgImageRender -> OrgImageRender; Buffer::OrgLatexRender ->
//   OrgLatexRender; PdfSession::PageRaster -> PdfPageRaster;
//   GanttSession::RulerScale -> EditorGanttRulerScale; DocParagraph ->
//   OfficePara; DocImage -> OfficeImage; OfficeDoc -> OfficeDocument;
//   NotebookOutput -> NbOutput; mepml::RenderedLine -> MepmlRenderedLine;
//   mepml::MathPicture -> MepmlMathPicture; mep::gui_embed::Rect ->
//   GuiEmbedRect; HtmlTextAlign -> HtmlAlign (HtmlTextAlign::Left ->
//   HTML_ALIGN_LEFT, ...); WindowState -> PersistWindowState (typedef
//   below); BufferLineField -> StrList; theme::Ramp -> ThemeRamp.
//   Editor types the editor contract (src/pure_c/editor.h) supplies by
//   their C++ names: EditorState, Pane, SplitNode, SidebarInstance,
//   SidebarLine, CompletionCandidate, ExecAppView, PickerDocPreview.
// - C++ default arguments are listed as `// defaults: x = 1`; C callers pass
//   them explicitly.
//
// Renames (C++ name -> C name)
// ----------------------------
// No UI function name collides with a C symbol of the build (the gfx layer's
// C API is gfx_*; DrawRectangle & co. exist only in C++), so every name is
// kept, except these, which were overloads or nested names:
//   IsEmojiCodepoint(long) [ui_html.cpp]     -> HtmlIsEmojiCodepoint(long)
//       (IsEmojiCodepoint(int), the inline over ui_is_emoji_codepoint,
//        keeps the name)
//   LayoutMathExpression(latex, size)          -> LayoutMathExpression(latex,
//       size, false, out): one function, the 2-argument overload is display
//       = false
//   ui_office_shim::Take                       -> gone (C callers get the
//       C list directly)
//   kIconCodepointRanges / kIconCodepointExtras / kEmojiCodepointRanges /
//   kSymbolCodepointRanges / kMathCodepoints / kOfficeSpecialChars (C++
//   views) -> use the C tables ui_icon_codepoint_ranges[_count],
//   ui_icon_codepoint_extras[_count], ui_emoji_codepoint_ranges[_count],
//   ui_symbol_codepoint_ranges[_count], ui_math_codepoints[_count],
//   ui_office_special_chars[_count] (ui_text.h) directly.
//   ScopeGuideView -> const UiScopeGuideList * (ScopeGuide = UiScopeGuide)
//   FloatFrame -> UiFloatFrame (typedef kept), OfficeWrapLine ->
//   EditorOfficeWrapLine (typedef kept), ThemedPdfRamp -> ThemeRamp
//   (typedef kept), MathLayoutResult -> UiMathLayout (typedef kept).
//
// Enum class mappings: see PaneDropZone and PaneDragKind below.
//
// Closures
// --------
// Every stored C++ std::function<void()> (MenuItem::action,
// HintTarget::action, the click regions) is a UiAction (ui_click.h): a
// function, its context, and optional retain/release for a reference-
// counted context. A lambda with no captures becomes
// `(UiAction){fn, NULL, NULL, NULL}`; one with captures becomes
// `ui_action_with_data(fn, &captures, sizeof captures)` (a refcounted heap
// copy; captured Strs must be owned by something that outlives it, or the
// captures struct must hold plain values only). Whoever holds a UiAction
// owns one reference and drops it with ui_action_release; RegisterClickRegion
// takes over the caller's reference. A callback that is called right away
// (ForEachWrapPiece) is a function pointer plus `void *ctx`
// (base/closure.h's convention).
//
// Runtime initialisation
// ----------------------
// All globals below have constant initializers (the *_INIT macros spell
// out C++'s default member initializers) except g_editor, whose C++
// constructor ran before main(). main.c defines ui_state_init_globals(),
// which main() calls first thing; it must construct g_editor (the editor
// contract's EditorState constructor) and set g_ui_editor = &g_editor
// (ui_globals.h), as main.cpp's main() did.

#ifdef __cplusplus
#error "pure_c/ui_state.h is C only; C++ uses src/ui_state.h"
#endif

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <ctype.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#elif defined(_WIN32)
#include <process.h>  // _exit, for the fast quit at the end of main()
#else
#include <unistd.h>  // _exit, for the fast quit at the end of main()
#if defined(__APPLE__)
#include <mach-o/dyld.h>  // _NSGetExecutablePath, for DashboardAssetPath
#endif
#endif

#include "base/array.h"
#include "base/closure.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/str.h"
#include "base/umap.h"
#include "editor.h"  // src/pure_c/editor.h: EditorState, the ed_* API, the editor's C types
#include "frame_activity.h"
#include "agent_rpc.h"
#include "agent_ui_input.h"
#include "builtin_lua.h"
#include "gfx/audio.h"
#include "gfx/backend_native.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/truetype.h"
#include "gfx/renderer3d.h"
#include "gfx/text.h"
#include "gfx/types.h"
#include "gfx/vecmath.h"
#include "theme_recolor.h"
#include "platform_compat.h"
#include "fem_movie.h"
#include "formula.h"
#include "html_doc.h"
#include "editor_html.h"
#include "url_util.h"
#include "svg_doc.h"
#include "svg_raster.h"
#include "job.h"
#include "cad_fem_api.h"
#include "lua_env.h"
#include "math_tex.h"
#include "mepml_doc.h"     // MepmlRenderedLine (mepml_convert.h is C++ only)
#include "mepml_slides.h"  // MepmlMathPicture
#include "notebook_doc.h"
#include "org_doc.h"
#include "editor_org_render.h"
#include "tcp_client.h"
#include "sheet_doc.h"
#include "sheet_view.h"
#include "vterm.h"
#include "image_doc.h"
#include "image_procgen.h"
#include "jpeg_codec.h"
#include "model3d_blend_import.h"
#include "model3d_doc.h"
#include "mov_container.h"
#include "pdf_doc.h"
#include "office_doc.h"
#include "gui_embed.h"
#include "hover_highlight_lua.h"
#include "python_doc_format.h"
#include "persist.h"
#include "reference_manager.h"
#include "symbol_picker.h"
#include "ui_click.h"
#include "ui_geometry.h"
#include "ui_globals.h"
#include "ui_imgedit.h"
#include "ui_math.h"
#include "ui_media.h"
#include "ui_cad.h"
#include "ui_model3d.h"
#include "ui_office.h"
#include "ui_orgview.h"
#include "ui_overlays.h"
#include "ui_parse.h"
#include "ui_pdf.h"
#include "ui_pres.h"
#include "ui_sheet.h"
#include "ui_terminal.h"
#include "ui_text.h"
#include "ui_textures.h"

// ===========================================================================
// Constants
// ===========================================================================

// The size mep opens at the very first time, before there is a saved state
// to reopen with (see g_window_state below).
enum { kInitialWidth = 1000, kInitialHeight = 650 };

#define kDefaultFontSize UI_DEFAULT_FONT_SIZE
#define kMinFontSize UI_MIN_FONT_SIZE
#define kMaxFontSize UI_MAX_FONT_SIZE
#define kFontSizeStep UI_FONT_SIZE_STEP
#define kMarginX 8
// How long a `z` has to sit unresolved before its hint panel appears
// (DrawFoldPrefixOverlay), and the accent rule down that panel's edge.
#define kFoldHintDelay 0.45
enum { kFoldPanelEdgeWidth = UI_FOLD_PANEL_EDGE_WIDTH };
#define kMenuPaddingX 14
#define kMenuItemPaddingX 16

// Ceiling on the icon font's *bake* size (see src/ui_state.h for why).
enum { kMaxIconFontBakePx = UI_MAX_ICON_FONT_BAKE_PX };
#if !defined(__EMSCRIPTEN__)
enum { kFontTtfDefaultCharsPadding = UI_FONT_TTF_DEFAULT_CHARS_PADDING };
#endif

// The Liberation Serif subset of the math codepoints (UI_MATH_SERIF_CODEPOINTS
// in ui_math.h).
static const int kMathSerifCodepoints[] = {UI_MATH_SERIF_CODEPOINTS};

// Which office-toolbar dropdown/popup is open (g_office_dropdown_open,
// ui_globals.h): -1 = none, otherwise one of these.
enum {
    kOfficeDropdownFontFamily = 1,
    kOfficeDropdownFontSize,
    kOfficeDropdownTextColor,
    kOfficeDropdownHighlight,
    kOfficeDropdownSpecialChars,
};

#define kOfficeRailW UI_OFFICE_RAIL_W
#define kOfficeOutlineW UI_OFFICE_OUTLINE_W
#define kOfficeFormatW UI_OFFICE_FORMAT_W
#define kOfficeFooterH UI_OFFICE_FOOTER_H
#define kImgEditMenubarH UI_IMGEDIT_MENUBAR_H
#define kImgEditToolbarH UI_IMGEDIT_TOOLBAR_H
#define kImgEditSidebarW UI_IMGEDIT_SIDEBAR_W
#define kImgEditToolSidebarW UI_IMGEDIT_TOOL_SIDEBAR_W
#define kModel3DMenubarH UI_MODEL3D_MENUBAR_H
#define kModel3DToolSidebarW UI_MODEL3D_TOOL_SIDEBAR_W
#define kModel3DSidebarW UI_MODEL3D_SIDEBAR_W
// Height of DrawVideoPane's transport bar.
#define kVideoTransportH UI_VIDEO_TRANSPORT_H

enum { kSheetMenuValueCap = UI_SHEET_MENU_VALUE_CAP, kSheetMenuRowScanCap = UI_SHEET_MENU_ROW_SCAN_CAP };

// Pixel gap left between sibling panes on either side of a split; shared by
// ComputePaneScreenRects and DrawPaneTree, which must stay in lockstep.
#define kPaneGapPx 5.0f
// The band around a pane or sidebar border the mouse can grab to resize it.
#define kBorderGrabPx (3.0f * kPaneGapPx)

#define kDoubleClickThresholdSec UI_DOUBLE_CLICK_THRESHOLD_SEC
#define kPaneDragThresholdPx 4.0f
#define kFontRebakeSettleSeconds UI_FONT_REBAKE_SETTLE_SECONDS

#define kOfficeSpecialCharCount ((int)ui_office_special_chars_count)

#define kMathBaselineRatio UI_MATH_BASELINE_RATIO  // top of the em box to the baseline
#define kMathAxisRatio UI_MATH_AXIS_RATIO          // baseline up to the math axis

#define kViewerTimelineH UI_VIEWER_TIMELINE_H
enum { kModel3DDefaultSupersample = UI_MODEL3D_DEFAULT_SUPERSAMPLE };

// mepml html results: padding around a `results=html` block's drawn markup.
#define kMepmlHtmlPad 8.0f

// The languages DrawPane's org insert-block button offers, in menu order
// (see src/ui_state.h).
typedef struct OrgBlockLanguage {
    const char *label;
    const char *tag;
} OrgBlockLanguage;
static const OrgBlockLanguage kOrgBlockLanguages[] = {
    {"Python", "python"},         {"R", "r"},       {"C", "c"},      {"C++", "cpp"},
    {"Rust", "rust"},             {"Go", "go"},     {"Lua", "lua"},  {"JavaScript", "javascript"},
    {"TypeScript", "typescript"}, {"Java", "java"}, {"Shell", "sh"}, {"Julia", "julia"},
};
#define kOrgBlockOtherLabel "Other language..."

// The formats DrawPane's org export button offers, in menu order.
typedef struct OrgExportFormat {
    const char *label;
    const char *format;
} OrgExportFormat;
static const OrgExportFormat kOrgExportFormats[] = {
    {"HTML", "html"},         {"PDF", "pdf"},     {"ODT", "odt"},
    {"Markdown", "markdown"}, {"LaTeX", "latex"}, {"ASCII text", "ascii"},
};

// Home-row-first hint label pool (see src/ui_state.h for why every label in
// one collection has the same width).
static const char kUiHintLabelPool[] = "asdfghjklqwertyuiopzxcvbnm";
enum { kUiHintPoolSize = 26 };

// An IntMap with a constant initializer (what intmap_init does), for the
// map-typed globals: `IntMap g = UI_INTMAP_INIT(ValueType);`.
#define UI_INTMAP_INIT(T) {.core = {.value_size = sizeof(T), .int_keys = true}}

typedef ARRAY(float) UiFloatList;

// ===========================================================================
// Types
// ===========================================================================

// persist.h's C++ WindowState is its C PersistWindowState (same fields:
// width, height, maximized, font_size).
typedef PersistWindowState WindowState;

typedef ThemeRamp ThemedPdfRamp;
typedef UiFloatFrame FloatFrame;
typedef EditorOfficeWrapLine OfficeWrapLine;
typedef UiScopeGuide ScopeGuide;

// MathLayoutResult was a C++ RAII wrapper of UiMathLayout. In C it is the
// struct itself: all-zero (or ui_math_layout_init) is empty, copy with
// ui_math_layout_copy, free with ui_math_layout_free.
typedef UiMathLayout MathLayoutResult;

// --- Menus -----------------------------------------------------------------
typedef struct MenuItem {
    Str label;
    UiAction action;  // was std::function<void()>
} MenuItem;
typedef ARRAY(MenuItem) MenuItemList;
typedef struct Menu {
    Str label;
    MenuItemList items;
} Menu;
typedef ARRAY(Menu) MenuList;

// One row of a pane-header dropdown (DrawPaneHeaderMenu). Default: dim = false.
typedef struct PaneHeaderMenuItem {
    Str label;
    Str command;
    bool dim;
} PaneHeaderMenuItem;
typedef ARRAY(PaneHeaderMenuItem) PaneHeaderMenuItemList;

// --- Per-frame hit rects ---------------------------------------------------
// One GROUP tab-strip chip's rect this frame (DrawSidebars).
typedef struct SidebarGroupTabRect {
    Str group;
    int member_id;
    GfxRectangle rect;
} SidebarGroupTabRect;
typedef ARRAY(SidebarGroupTabRect) SidebarGroupTabRectList;

// One visible hyperlink target this frame (DrawPane's PDF/HTML branches).
// Default: target_page = -1 (LINK_HINT_RECT_INIT).
typedef struct LinkHintRect {
    int pane_id;
    int buffer_id;
    GfxRectangle rect;
    bool is_pdf;
    int target_page;
    Str uri;
} LinkHintRect;
typedef ARRAY(LinkHintRect) LinkHintRectList;
#define LINK_HINT_RECT_INIT {.target_page = -1}

// Where each laid-out piece of an html pane's DOM landed on screen this frame.
typedef struct HtmlClickRect {
    int pane_id;
    int buffer_id;
    GfxRectangle rect;
    DomNode *node;
    Str link_href;  // the enclosing <a href>, followed unless the click is cancelled
} HtmlClickRect;
typedef ARRAY(HtmlClickRect) HtmlClickRectList;

// One hint target (HINT_SYSTEM.md). Owns `label` and one reference to
// `action` (HintTargetFree drops both).
typedef struct HintTarget {
    GfxRectangle rect;
    Str label;
    UiAction action;  // was std::function<void()>
} HintTarget;
typedef ARRAY(HintTarget) HintTargetList;

// Pane picker target: `label` is a single lowercase letter.
typedef struct PanePickTarget {
    int pane_id;
    Str label;
} PanePickTarget;
typedef ARRAY(PanePickTarget) PanePickTargetList;

// Raster Gantt export captured on the frame after its button click.
// Default: buffer_id = -1 (PENDING_GANTT_RASTER_EXPORT_INIT).
typedef struct PendingGanttRasterExport {
    int buffer_id;
    Str format;
} PendingGanttRasterExport;
#define PENDING_GANTT_RASTER_EXPORT_INIT {.buffer_id = -1, .format = STR_INIT}

// --- Pane drag -------------------------------------------------------------
// enum class PaneDropZone { Center, Left, Right, Top, Bottom }:
//   PaneDropZone::Center -> PANE_DROP_ZONE_CENTER, ::Left -> _LEFT, ...
typedef enum PaneDropZone {
    PANE_DROP_ZONE_CENTER,
    PANE_DROP_ZONE_LEFT,
    PANE_DROP_ZONE_RIGHT,
    PANE_DROP_ZONE_TOP,
    PANE_DROP_ZONE_BOTTOM,
} PaneDropZone;

// enum class PaneDragKind { None, TabMove, BorderResize, SidebarResize,
// SidebarStackResize, FileDrop }:
//   PaneDragKind::None -> PANE_DRAG_NONE, ::TabMove -> PANE_DRAG_TAB_MOVE,
//   ::BorderResize -> PANE_DRAG_BORDER_RESIZE, ::SidebarResize ->
//   PANE_DRAG_SIDEBAR_RESIZE, ::SidebarStackResize ->
//   PANE_DRAG_SIDEBAR_STACK_RESIZE, ::FileDrop -> PANE_DRAG_FILE_DROP
typedef enum PaneDragKind {
    PANE_DRAG_NONE,
    PANE_DRAG_TAB_MOVE,
    PANE_DRAG_BORDER_RESIZE,
    PANE_DRAG_SIDEBAR_RESIZE,
    PANE_DRAG_SIDEBAR_STACK_RESIZE,
    PANE_DRAG_FILE_DROP,
} PaneDragKind;

// See src/ui_state.h for each field. Defaults are PANE_DRAG_STATE_INIT; the
// C++ `g_pane_drag = PaneDragState{}` reset is PaneDragStateReset(&g_pane_drag).
typedef struct PaneDragState {
    PaneDragKind kind;
    GfxVector2 start_pos;
    bool threshold_passed;

    // TabMove fields (target_pane_id/drop_zone shared with FileDrop).
    int source_pane_id;
    int dragged_buffer_id;
    int target_pane_id;
    PaneDropZone drop_zone;

    // FileDrop fields.
    Str dragged_path;
    int dragged_drop_buffer_id;
    Str dragged_label;

    // BorderResize fields.
    SplitNode *border_node;
    int border_child_index;
    bool border_vertical;
    float border_pair_total;
    GfxRectangle border_pair_rect;

    // SidebarResize fields.
    int sidebar_id;
    bool sidebar_horizontal;
    int sidebar_sign;
    int sidebar_size_start;
    float sidebar_mouse_start;

    // SidebarStackResize fields.
    int stack_upper_id;
    int stack_lower_id;
    float stack_pair_top;
    float stack_pair_h;
} PaneDragState;
#define PANE_DRAG_STATE_INIT                                                                                     \
    {.kind = PANE_DRAG_NONE, .target_pane_id = -1, .drop_zone = PANE_DROP_ZONE_CENTER, .dragged_path = STR_INIT, \
     .dragged_drop_buffer_id = -1, .dragged_label = STR_INIT, .border_node = NULL, .sidebar_sign = 1}

// --- HTML-preview pane layout (ui_html.c) ----------------------------------
// All of these default to zero (C++ `= 0` / `= nullptr` / `= ""` / `{}`)
// except HtmlLayoutCtx (HTML_LAYOUT_CTX_INIT). Str fields are owned;
// HtmlLayoutFree frees a whole layout.
typedef struct HtmlRun {
    float x, y;
    float font_size;
    Str text;
    GfxColor color;
    bool bold, italic, underline, strikethrough;
    Str link_href;  // see HtmlPendingWord::link_href
    const DomNode *link_node;
    DomNode *node;  // the element this text belongs to: the target of a click on it
    // NULL retains the legacy JetBrains Mono fallback.
    const GfxFont *font;
    float letter_spacing;
} HtmlRun;
typedef ARRAY(HtmlRun) HtmlRunList;

typedef struct HtmlRule {
    float x, y, w;
} HtmlRule;
typedef ARRAY(HtmlRule) HtmlRuleList;

typedef struct HtmlImageRun {
    float x, y, w, h;
    Str path;
    Str link_href;  // see HtmlPendingWord::link_href
    const DomNode *link_node;
} HtmlImageRun;
typedef ARRAY(HtmlImageRun) HtmlImageRunList;

// `layout` is owned (ui_math_layout_free).
typedef struct HtmlMathRun {
    float x, y;
    GfxColor color;
    MathLayoutResult layout;
} HtmlMathRun;
typedef ARRAY(HtmlMathRun) HtmlMathRunList;

typedef struct HtmlCanvasRun {
    float x, y, w, h;
    const DomNode *node;
} HtmlCanvasRun;
typedef ARRAY(HtmlCanvasRun) HtmlCanvasRunList;

typedef struct HtmlSvgRun {
    float x, y, w, h;
    const DomNode *node;
} HtmlSvgRun;
typedef ARRAY(HtmlSvgRun) HtmlSvgRunList;

typedef struct HtmlBgRect {
    float x, y, w, h;
    GfxColor color;
    float radius;
    float shadow_blur;  // 0 = no shadow
    GfxColor shadow;
    const DomNode *owner;
} HtmlBgRect;
typedef ARRAY(HtmlBgRect) HtmlBgRectList;

typedef struct HtmlBorderRect {
    float x, y, w, h;
    float top_w, right_w, bottom_w, left_w;
    GfxColor top_c, right_c, bottom_c, left_c;
    float radius;
    const DomNode *owner;  // see HtmlBgRect::owner
} HtmlBorderRect;
typedef ARRAY(HtmlBorderRect) HtmlBorderRectList;

struct HtmlLayout;

// A `position: fixed` (or sticky) element pulled out of normal flow. Was
// held by shared_ptr, as was its `content`; both are single-owner in
// practice (moved, never shared), so they are owning pointers here.
typedef struct HtmlFixedLayer {
    float x, y, w, h;
    bool clip;
    bool has_bg;
    GfxColor bg;
    float content_h;
    float radius;
    float shadow_blur;
    GfxColor shadow;
    DomNode *node;
    struct HtmlLayout *content;  // owned (was std::shared_ptr<HtmlLayout>)
} HtmlFixedLayer;
typedef ARRAY(HtmlFixedLayer *) HtmlFixedLayerPtrList;  // each owned (was vector<shared_ptr<HtmlFixedLayer>>)

typedef struct HtmlHitBox {
    float x, y, w, h;
    DomNode *node;
} HtmlHitBox;
typedef ARRAY(HtmlHitBox) HtmlHitBoxList;

typedef struct HtmlLayout {
    HtmlRunList runs;
    HtmlHitBoxList boxes;
    HtmlRuleList rules;
    HtmlImageRunList images;
    HtmlMathRunList math_runs;
    HtmlCanvasRunList canvases;
    HtmlSvgRunList svgs;
    HtmlBgRectList backgrounds;
    HtmlBorderRectList borders;
    HtmlFixedLayerPtrList fixed_layers;
    float total_height;
    float pending_margin_bottom;
} HtmlLayout;

// The layout context. Passed by pointer and copied by value to make child
// contexts (`HtmlLayoutCtx child = *ctx; child.layout_width = ...`), so
// `base_dir` is BORROWED (it was a std::string): whoever builds a ctx keeps
// that string alive while the ctx is in use.
typedef struct HtmlLayoutCtx {
    float layout_width;
    float base_font_size;
    GfxColor default_color;
    StrView base_dir;  // default ""
    float zoom;        // default 1.0f
    HtmlAlign text_align;  // default HTML_ALIGN_LEFT
    bool no_wrap;
    float viewport_w, viewport_h;
    bool in_fixed_subtree;
    float content_left;
    HtmlAlign block_align;  // default HTML_ALIGN_LEFT
    const DomNode *presized;
    float image_scale;
} HtmlLayoutCtx;
#define HTML_LAYOUT_CTX_INIT                                                                                   \
    {.base_dir = {"", 0}, .zoom = 1.0f, .text_align = HTML_ALIGN_LEFT, .block_align = HTML_ALIGN_LEFT, \
     .presized = NULL}

// One word (or inline image / math span / inline-block) waiting to be laid
// out on a line. All fields default to zero/empty. Owns its Strs, `math`
// and `box_layout` (HtmlPendingWordFree).
typedef struct HtmlPendingWord {
    Str text;  // "\n" is a sentinel forced line break (from <br>), never real text
    float font_size;
    GfxColor color;
    bool bold, italic, underline, strikethrough;
    bool is_image;
    Str image_path;
    float image_w, image_h;
    bool is_math;
    MathLayoutResult math;
    float fixed_advance;
    bool glue_prev;
    bool tight;
    bool trailing_space;
    Str link_href;
    const DomNode *link_node;
    const GfxFont *font;
    float line_height;
    float letter_spacing;
    bool no_wrap;
    DomNode *node;  // innermost element that produced this word (click target)
    DomNode *box;
    float box_w, box_h;
    HtmlLayout *box_layout;  // owned (was std::shared_ptr<HtmlLayout>); NULL = none
} HtmlPendingWord;
typedef ARRAY(HtmlPendingWord) HtmlPendingWordList;

// Per-line cursor state HtmlLayoutPreNode mutates. All fields default to 0/false.
typedef struct HtmlPreCursor {
    float x;
    int line_index;
    float indent_x;
    float start_y;
    float font_size;
    float line_h;
    bool stripped_leading_newline;
} HtmlPreCursor;

// <audio> playback bridge, per element (g_html_media_playback). Zero default.
typedef struct HtmlMediaPlayback {
    GfxSound sound;
    bool loaded, failed, playing;
} HtmlMediaPlayback;

// Borrowed `const DomNode *` list (HtmlCollectMediaNodes's output).
typedef ARRAY(const DomNode *) HtmlConstNodeList;

// The picture of a program mep draws itself (g_embedded_frames). Zero default.
typedef struct EmbeddedFrameTexture {
    GfxTexture2D tex;
    uint64_t version;
    double used;
} EmbeddedFrameTexture;

// A rotated SVG text shape (HtmlRotatedSvgText). Zero default.
typedef struct HtmlSvgTextTexture {
    GfxTexture2D tex;
    int left, top;
} HtmlSvgTextTexture;

// ===========================================================================
// Globals (defined in main.c, in this order)
// ===========================================================================

// C++ `Editor g_editor;` -- constructed by ui_state_init_globals().
extern EditorState g_editor;
#if !defined(__EMSCRIPTEN__)
// The window size and zoom to reopen with next run (persist.h's window.json).
// Initial values:
//   g_window_state         = {kInitialWidth, kInitialHeight, true, kDefaultFontSize}
//   g_window_state_written = {0}
//   g_window_state_last    = {0}
extern WindowState g_window_state;
extern WindowState g_window_state_written;
extern WindowState g_window_state_last;
#endif
// The rest start empty: lists ARRAY_INIT, strings STR_INIT, the maps
// UI_INTMAP_INIT(<value type>), the structs their *_INIT macro.
extern MenuList g_menus;
// Cached output of RecomputeMenuLabelLayout.
extern UiFloatList g_menu_starts;
extern UiFloatList g_menu_widths;
extern SidebarGroupTabRectList g_sidebar_group_tab_rects;
extern LinkHintRectList g_link_hint_rects;
extern HtmlClickRectList g_html_click_rects;
extern HintTargetList g_hint_targets;
extern Str g_hint_typed;
extern PanePickTargetList g_pane_pick_targets;
extern Str g_pane_pick_path;  // the file to open once a window is chosen
extern PendingGanttRasterExport g_pending_gantt_raster_export;  // = PENDING_GANTT_RASTER_EXPORT_INIT
extern PaneDragState g_pane_drag;                               // = PANE_DRAG_STATE_INIT
// GPU copies of toast previews, keyed by NotifyEntry id: int -> GfxTexture2D
// (= UI_INTMAP_INIT(GfxTexture2D)).
extern IntMap g_toast_preview_textures;
// Max-content widths memoized for one LayoutHtmlDoc pass: const DomNode * ->
// float (= UI_INTMAP_INIT(float)).
extern IntMap g_html_max_content;
// const DomNode * -> HtmlMediaPlayback (= UI_INTMAP_INIT(HtmlMediaPlayback)).
extern IntMap g_html_media_playback;
// const void * (the program) -> EmbeddedFrameTexture
// (= UI_INTMAP_INIT(EmbeddedFrameTexture)).
extern IntMap g_embedded_frames;

// main.c: constructs g_editor and sets g_ui_editor = &g_editor. Called first
// thing in main(), before anything else touches either.
void ui_state_init_globals(void);  // main.cpp (new)

// ===========================================================================
// Small helpers for the owned structs above (header-only; what the C++
// destructors and `= T{}` resets did)
// ===========================================================================

static inline void MenuItemFree(MenuItem *m) {
    str_free(&m->label);
    ui_action_release(&m->action);
}
static inline void HintTargetFree(HintTarget *t) {
    str_free(&t->label);
    ui_action_release(&t->action);
}
static inline void PaneDragStateReset(PaneDragState *s) {
    str_free(&s->dragged_path);
    str_free(&s->dragged_label);
    const PaneDragState fresh = PANE_DRAG_STATE_INIT;
    *s = fresh;
}

// ===========================================================================
// Functions
// ===========================================================================

// --- main.cpp ----------------------------------------------------------------
#if !defined(__EMSCRIPTEN__)
bool SameWindowState(const WindowState *a, const WindowState *b);  // main.cpp
// Tracks the window's size, maximized state and zoom, and writes window.json.
void TickWindowStatePersistence(void);  // main.cpp
#endif
void UpdateDrawFrame(void);  // main.cpp
#if !defined(__EMSCRIPTEN__)
Str ConfigFilePath(void);  // main.cpp
#endif

// Host hooks: global (non-mep_ui) functions main.cpp defines for the editor
// core (editor_mepml.cpp, lua_env), which declares them itself. The C editor
// port must declare them with exactly these C signatures.
float GetCharWidthPx(void);                                  // main.cpp
float GetFontSizePx(void);                                   // main.cpp
bool MathRenderFastPng(StrView body, float px, StrView path);  // main.cpp
void SetFontSizePx(float px);                                // main.cpp
void InvalidateOrgInlineImageTexture(StrView path);          // main.cpp
// main.cpp's other file-scope functions and globals (g_trace_log_file,
// MepTraceLogCallback, SetUpTraceLogFile, UiScreenshot, UiButtonNumber,
// RegisterUiAutomationMethods, RegisterModel3DAgentMethods, RunHeadless*,
// the Headless* helpers) are used only by main.cpp: main.c makes them
// static and needs no declaration here.

// --- ui_text.cpp -------------------------------------------------------------
bool IsCommandLineMode(EditorMode m);  // ui_text.cpp
GfxColor ToRaylib(ThemeColor c);       // ui_text.cpp
// The lines of `text` split on '\n' (always at least one); caller frees.
StrList SplitLines(StrView text);  // ui_text.cpp
Str Basename(StrView path);        // ui_text.cpp
void DrawRenderedLine(const MepmlRenderedLine *l, float x, float y, float scale);  // ui_text.cpp
// ui_text.cpp also defines the C-facing `void ui_recompute_menu_label_layout(void)`
// (declared in ui_text.h): it calls RecomputeMenuLabelLayout().

// --- ui_click.cpp ------------------------------------------------------------
// Takes over the caller's reference to `action` (was std::function<void()>).
void RegisterClickRegion(GfxRectangle rect, UiAction action);       // ui_click.cpp
void RegisterClickRegionOnTop(GfxRectangle rect, UiAction action);  // ui_click.cpp
void DrainUiInputQueueOneStep(void);                                // ui_click.cpp
bool PointInRect(GfxVector2 p, const GfxRectangle *r);              // ui_click.cpp

// --- ui_menus.cpp ------------------------------------------------------------
void BuildMenus(void);                    // ui_menus.cpp
void RecomputeMenuLabelLayout(void);      // ui_menus.cpp
float DropdownWidth(const Menu *menu);    // ui_menus.cpp
bool HandleMenuInput(void);               // ui_menus.cpp
void DrawMenuBar(void);                   // ui_menus.cpp
void DrawRunButtonMenu(void);             // ui_menus.cpp
void DrawNotebookKernelMenu(void);        // ui_menus.cpp
void DrawPaneHeaderMenu(int *menu_pane, const GfxRectangle *anchor, GfxRectangle *rect, bool *button_drawn,
                        const PaneHeaderMenuItemList *items);  // ui_menus.cpp
void DrawOrgInsertBlockMenu(void);        // ui_menus.cpp
void DrawOrgExportMenu(void);             // ui_menus.cpp

// --- ui_popups.cpp -----------------------------------------------------------
GfxColor NotifyLevelColor(EditorNotifyLevel level);  // ui_popups.cpp
Str NotifyLevelGlyph(EditorNotifyLevel level);       // ui_popups.cpp
void DrawToastStack(void);                           // ui_popups.cpp
const char *CompletionKindBadge(StrView kind);       // ui_popups.cpp
void DrawCompletionDetailPanel(int box_x, int box_y, int box_w, int box_h /* unused */,
                               const CompletionCandidate *item);  // ui_popups.cpp
void DrawCompletionPopup(float x, float y);                       // ui_popups.cpp
void DrawHoverLine(StrView text, int row, int byte_offset, float x, float y);  // ui_popups.cpp
// defaults: start = 0
size_t HoverByteAtColumn(StrView line, int column, size_t start);              // ui_popups.cpp
void DrawHoverPopupFocused(float x, float y, StrView title, StrView text);    // ui_popups.cpp
void DrawHoverPopup(float x, float y, float row_top, bool prefer_above);      // ui_popups.cpp
void DrawCmdlineCompletionPopup(float x, float bottom_y);                     // ui_popups.cpp

// --- ui_sidebars.cpp ---------------------------------------------------------
void DrawSidebarRow(const SidebarLine *line, GfxVector2 pos, float font_size, GfxColor tint, int line_h,
                    float avail_w);                                                       // ui_sidebars.cpp
float DrawSidebarTabStrip(const SidebarInstance *sb, float x, float y, float font_size);  // ui_sidebars.cpp
Str SidebarFooterHint(const SidebarInstance *sb);                                         // ui_sidebars.cpp
void DrawSidebarFooter(const SidebarInstance *sb, float x, float w, float bottom, int line_h);  // ui_sidebars.cpp
void DrawSidebars(void);                                                                  // ui_sidebars.cpp
void DrawSidebarPopout(void);                                                             // ui_sidebars.cpp
void DrawSidebarPaneContent(const Pane *pane, int sidebar_id, float x, float y, float w, float h,
                            bool is_active);  // ui_sidebars.cpp

// --- ui_layout.cpp -----------------------------------------------------------
PaneDropZone ComputePaneDropZone(GfxVector2 mouse, const GfxRectangle *rect);  // ui_layout.cpp
void ComputePaneScreenRects(SplitNode *node, float x, float y, float w, float h);  // ui_layout.cpp
void DrawPaneDragOverlay(void);  // ui_layout.cpp
void DrawFloatPane(void);        // ui_layout.cpp
const SplitNode *FindLeafNodeById(const SplitNode *node, int pane_id);  // ui_layout.cpp
void DrawPaneTree(const SplitNode *node, float x, float y, float w, float h, int active_pane_id);  // ui_layout.cpp
void DrawSimpleTooltip(StrView text, float anchor_x, float below_y, float row_h);  // ui_layout.cpp
void DrawTabBar(int y);                                                             // ui_layout.cpp
Str DashboardAssetPath(const char *filename);                                       // ui_layout.cpp
const GfxTexture2D *DashboardLogoTexture(bool light_theme);                         // ui_layout.cpp
void DrawDashboard(float x, float y, float w, float h);                             // ui_layout.cpp
// One full editor frame: chrome, the pane tree or dashboard, sidebars and
// every modal overlay/toast.
void DrawEditor(void);  // ui_layout.cpp

// --- ui_pane.cpp -------------------------------------------------------------
void DrawPane(const Pane *pane, float x, float y, float w, float h, bool is_active);  // ui_pane.cpp
void DrawPaneBorder(float x, float y, float w, float h, bool is_active);             // ui_pane.cpp
void DrawRobotIcon(GfxVector2 pos, float size, GfxColor color);                      // ui_pane.cpp
void DrawMicIcon(GfxVector2 pos, float size, GfxColor color);                        // ui_pane.cpp
void DrawAgentStatusBadge(GfxVector2 center, float radius, StrView status);          // ui_pane.cpp
bool RunButtonSupportsExtension(StrView ext);                                        // ui_pane.cpp
void DrawNotebookToolbar(const Pane *pane, float x, float ty, float w, float th);     // ui_pane.cpp
void DrawMepmlTerminal(int run_id, float x, float y, float h);                       // ui_pane.cpp
void DrawEmbeddedFrame(GuiEmbedApp *app, const GuiEmbedRect *full, const GfxRectangle *clip);  // ui_pane.cpp
void DrawMepmlGui(int run_id, float x, float y, float w, float h, const GfxRectangle *clip);   // ui_pane.cpp
void DrawExecAppPane(const Pane *pane, const ExecAppView *view, float x, float y, float w, float h);  // ui_pane.cpp

// --- ui_input.cpp ------------------------------------------------------------
bool IsModalOverlayMode(EditorMode m);      // ui_input.cpp
bool ModeAllowsHintTrigger(EditorMode m);   // ui_input.cpp
int UiHintLabelWidthFor(size_t target_count);  // ui_input.cpp
Str UiHintLabelForIndex(int i, int width);     // ui_input.cpp
void NavigateHtmlLink(int buffer_id, StrView href);  // ui_input.cpp
void DispatchHtmlLinkClicks(void);                   // ui_input.cpp
// The returned target owns its label and one action reference (HintTargetFree).
HintTarget HintTargetForLink(const LinkHintRect *link);  // ui_input.cpp
GfxRectangle HintBadgeRect(const HintTarget *t);         // ui_input.cpp
void AssignHintLabels(HintTargetList *targets);          // ui_input.cpp
void CollectHintTargets(void);                           // ui_input.cpp
void CollectLinkHintTargets(int pane_id);                // ui_input.cpp
void CancelHintMode(void);                               // ui_input.cpp
bool HintModeTypeChar(int cp);                           // ui_input.cpp
bool HandleHintModeInput(void);                          // ui_input.cpp
void DrawHintOverlay(void);                              // ui_input.cpp
void CancelPanePick(void);                               // ui_input.cpp
bool HandlePanePickInput(void);                          // ui_input.cpp
void DrawPanePickOverlay(void);                          // ui_input.cpp
void DispatchChromeClicks(void);                         // ui_input.cpp
void UpdateWheelHoverTarget(void);                       // ui_input.cpp
void UpdatePaneMouseInteraction(void);                   // ui_input.cpp

// --- ui_html.cpp -------------------------------------------------------------
// (The HTML/web pane is on the sprint's cut list; the mepml `results=html`
// renderer shares this layout engine. Whoever owns ui_html.c decides which
// of these become stubs.)
float HtmlLineHeight(float font_size);  // ui_html.cpp
// Appends `from` to `to` shifted by (dx, dy). `from` is moved from: left
// empty (its lists' contents now belong to `to`); the caller still frees it.
void HtmlAppendShifted(HtmlLayout *to, HtmlLayout *from, float dx, float dy);  // ui_html.cpp
float ResolveCssLength(const CssLength *length, float font_size, float containing_width, float rem_px);  // ui_html.cpp
GfxColor HtmlResolveColor(const ComputedStyle *s, const HtmlLayoutCtx *ctx);  // ui_html.cpp
Str CachedRemoteImagePath(StrView url);                                       // ui_html.cpp
Str ResolveHtmlImagePath(StrView src, StrView base_dir);                      // ui_html.cpp
// (took its std::string by value)
Str SubstituteHtmlIconGlyphs(StrView text);  // ui_html.cpp
// C++ IsEmojiCodepoint(long) (an overload of the inline IsEmojiCodepoint(int)).
bool HtmlIsEmojiCodepoint(long cp);  // ui_html.cpp
void HtmlCollectTextWords(StrView raw_text, const ComputedStyle *style, const HtmlLayoutCtx *ctx,
                          HtmlPendingWordList *out);  // ui_html.cpp
void HtmlCollectInlineChild(DomNode *c, const ComputedStyle *parent_style, const HtmlLayoutCtx *ctx,
                            HtmlPendingWordList *out);  // ui_html.cpp
float HtmlFlushWords(HtmlPendingWordList *words, float indent_x, float cursor_y, const HtmlLayoutCtx *ctx,
                     HtmlLayout *out);  // ui_html.cpp
void HtmlCollectRawText(DomNode *node, Str *out);  // ui_html.cpp
void HtmlLayoutPreNode(DomNode *node, const ComputedStyle *style, HtmlPreCursor *cur, const HtmlLayoutCtx *ctx,
                       HtmlLayout *out);  // ui_html.cpp
void HtmlLayoutPreformatted(DomNode *node, float indent_x, float *cursor_y, const HtmlLayoutCtx *ctx,
                            HtmlLayout *out);  // ui_html.cpp
void HtmlLayoutBlock(DomNode *node, float indent_x, float *cursor_y, const HtmlLayoutCtx *ctx,
                     HtmlLayout *out);  // ui_html.cpp
void HtmlLayoutBlockContent(DomNode *node, float indent_x, float *cursor_y, const HtmlLayoutCtx *ctx,
                            HtmlLayout *out);  // ui_html.cpp
void LayoutFixedElement(DomNode *node, const HtmlLayoutCtx *ctx, HtmlLayout *root_out);  // ui_html.cpp
// Borrowed row pointers; the caller frees the list (array_free).
DomNodePtrList HtmlTableRows(const DomNode *table);  // ui_html.cpp
bool HtmlIsCell(const DomNode *n);                   // ui_html.cpp
const DomNode *HtmlCellTable(const DomNode *cell);   // ui_html.cpp
void HtmlCellPadding(const DomNode *cell, const HtmlLayoutCtx *ctx, float *l, float *r, float *t,
                     float *b);  // ui_html.cpp
float HtmlCellFixedWidth(const DomNode *cell, float table_w, float pad_lr, const HtmlLayoutCtx *ctx);  // ui_html.cpp
float HtmlMaxContentWidth(const DomNode *node, const HtmlLayoutCtx *ctx);  // ui_html.cpp
void HtmlLayoutTable(DomNode *table, float content_x, float *cursor_y, const HtmlLayoutCtx *ctx,
                     HtmlLayout *out);  // ui_html.cpp
const GfxFont *HtmlFontFor(const ComputedStyle *style);  // ui_html.cpp
void HtmlCollectMediaNodes(const DomNode *node, HtmlConstNodeList *out);  // ui_html.cpp
void SyncHtmlMediaPlayback(void);                                         // ui_html.cpp
// Returned by value; the caller frees it with HtmlLayoutFree.
HtmlLayout LayoutHtmlDoc(const HtmlDoc *doc, const HtmlLayoutCtx *ctx);  // ui_html.cpp
// Caller owns the list (and each line's strings, as editor_html.h says).
HtmlTextLineList HtmlLayoutTextLines(const HtmlLayout *layout);  // ui_html.cpp
void DrawHtmlMatches(const HtmlMatchList *matches, int current, float ox, float oy, float clip_top,
                     float clip_bottom);                       // ui_html.cpp
void DrawHtmlRun(float x, float y, const HtmlRun *run);       // ui_html.cpp
float DrawHtmlOmnibar(const Pane *pane, const HtmlSession *sess, float x, float y, float w, bool is_active);  // ui_html.cpp
void PaintHtmlLayout(const HtmlLayout *layout, const HtmlLayoutCtx *ctx, float x, float pad, float top,
                     float content_y, float content_h, bool theme, int pane_id, int buffer_id,
                     bool interactive);  // ui_html.cpp
float HtmlRoundness(float radius_px, float w, float h);  // ui_html.cpp
void DrawHtmlShadow(float x, float y, float w, float h, float radius_px, float blur_px, GfxColor color);  // ui_html.cpp
// Cached per (base_dir, html); the cache owns the document.
void ClearHtmlRemoteImages(void);
void ClearHtmlSvgLabels(void);
void ClearMepmlHtmlCache(void);
const HtmlDoc *MepmlHtmlDoc(StrView html, StrView base_dir);  // ui_html.cpp
// The returned ctx borrows `base_dir` (see HtmlLayoutCtx).
HtmlLayoutCtx MepmlHtmlCtx(StrView base_dir, int cols);  // ui_html.cpp
int MeasureMepmlHtml(StrView html, StrView base_dir, int cols);  // ui_html.cpp
void DrawMepmlHtmlResult(const OrgLatexRender *render, float x, float y, float h);  // ui_html.cpp
const HtmlSvgTextTexture *HtmlRotatedSvgText(const SvgShape *shape);  // ui_html.cpp
void DrawHtmlPickerPreview(const PickerDocPreview *dp, float px, float py, float pw, float ph);  // ui_html.cpp
// ui_html.cpp also defines the C-facing
// `void ui_html_draw_picker_preview(float px, float py, float pw, float ph)`
// (declared in ui_overlays.h).
// New in C (what the C++ destructors did); ui_html.c defines them.
void HtmlLayoutFree(HtmlLayout *layout);          // ui_html.cpp (new): frees everything, leaves it empty
void HtmlPendingWordFree(HtmlPendingWord *word);  // ui_html.cpp (new)

// ===========================================================================
// Inline shims over existing C code (no translation needed)
// ===========================================================================

static inline int IconFontBaseSize(void) { return ui_icon_font_base_size(); }
static inline bool IsIconCodepoint(int cp) { return ui_is_icon_codepoint(cp); }
static inline bool IsEmojiCodepoint(int cp) { return ui_is_emoji_codepoint(cp); }
static inline bool IsSymbolCodepoint(int cp) { return ui_is_symbol_codepoint(cp); }
static inline bool IsMathCodepoint(int cp) { return ui_is_math_codepoint(cp); }
static inline void AddMathExtraCodepoint(int cp) { ui_add_math_extra_codepoint(cp); }
static inline void RequestTextGlyph(int cp) { ui_request_text_glyph(cp); }
#if !defined(__EMSCRIPTEN__)
static inline void StartFontBakesAsync(int base_size) { ui_start_font_bakes_async(base_size); }
#endif

static inline ThemedPdfRamp MakeThemedPdfRamp(GfxColor fg, GfxColor bg) {
    ThemedPdfRamp ramp;
    theme_ramp_make(&ramp, fg.r, fg.g, fg.b, bg.r, bg.g, bg.b);
    return ramp;
}

// --- Spreadsheet grid slots (ui_sheet.h) ---
static inline void OpenSheetColumnMenu(int buffer_id, int col) { ui_sheet_open_column_menu(buffer_id, col); }
static inline void ApplySheetColumnMenuFilter(int buffer_id) { ui_sheet_apply_column_menu_filter(buffer_id); }
// `rows`/`cols` must start empty (C++ assigned into its vectors); caller frees.
static inline void BuildSheetSlots(const SheetSession *sess, const SheetView *view, const SheetGeom *geom,
                                   const SheetPaneMetrics *metrics, float grid_x, float grid_y, float grid_w,
                                   float grid_h, SheetRowSlotList *rows, SheetColSlotList *cols) {
    ui_sheet_build_slots(sess, view, geom, metrics, grid_x, grid_y, grid_w, grid_h, rows, cols);
}

// --- Text metrics and drawing (ui_text.h) ---
static inline int LineHeight(void) { return ui_line_height(); }
static inline int MenuBarHeight(void) { return ui_menu_bar_height(); }
static inline int MenuItemHeight(void) { return ui_menu_item_height(); }
static inline float MenuFontSize(void) { return ui_menu_font_size(); }
static inline int TabBarHeight(void) { return ui_tab_bar_height(); }
static inline int PaneHeaderHeight(void) { return ui_pane_header_height(); }
static inline GfxColor ResolveHlGroup(StrView name) { return ui_resolve_hl_group(name); }
// defaults: measure_only = false
static inline float DrawUiText(StrView text, GfxVector2 pos, float font_size, GfxColor tint, bool measure_only) {
    return ui_draw_text(text, pos, font_size, tint, measure_only);
}
static inline float MeasureUiText(StrView text, float font_size) { return ui_measure_text(text, font_size); }
static inline float DrawUiTextSpans(StrView text, GfxVector2 pos, float font_size, GfxColor tint,
                                    const PickerHlSpanList *spans) {
    return ui_draw_text_spans(text, pos, font_size, tint, spans->items, spans->len);
}
static inline void BakeMathFont(void) { ui_bake_math_font(); }
static inline void ApplyFontSize(float size) { ui_apply_font_size(size); }
static inline void LoadOfficeFonts(void) { ui_load_office_fonts(); }
static inline void LoadMathFonts(void) { ui_load_math_fonts(); }
static inline const GfxFont *BufferGlyphFont(int cp) { return ui_buffer_glyph_font(cp); }
// defaults: char_w = 0.0f
static inline void DrawLineFast(StrView line, float x, float y, float font_size, GfxColor tint, float char_w) {
    ui_draw_line_fast(line, x, y, font_size, tint, char_w);
}
static inline GfxVector2 WrapPos(int col, int wrap_cols, float text_x, float base_ly, int line_height) {
    return ui_wrap_pos(col, wrap_cols, text_x, base_ly, line_height);
}
static inline const UiScopeGuideList *ScopeGuidesCached(int buffer_id, const StrList *lines, StrView filetype,
                                                        int change_epoch) {
    return ui_scope_guides_cached(buffer_id, lines, filetype, change_epoch);
}
static inline size_t ColumnToByteOffset(StrView line, int col) { return ui_column_to_byte_offset(line, col); }
static inline int ByteOffsetToColumn(StrView line, int byte_offset) {
    return ui_byte_offset_to_column(line, byte_offset);
}
static inline void PreviewFontSize(float size) { ui_preview_font_size(size); }
static inline void PollFontRebake(void) { ui_poll_font_rebake(); }
static inline void HandleFontSizeShortcuts(void) { ui_handle_font_size_shortcuts(); }
static inline void DrawGridText(StrView text, float x, float y, GfxColor color, bool bold) {
    ui_draw_grid_text(text, x, y, color, bold);
}
static inline const GfxFont *StyledRunFont(StrView family, bool bold, bool italic) {
    return ui_styled_run_font(family, bold, italic);
}
static inline int StyledRunCols(StrView text, float scale, StrView family, bool bold, bool italic) {
    return ui_styled_run_cols(text, scale, family, bold, italic);
}
static inline void DrawStyledRun(StrView text, float x, float y, int cols, float scale, StrView family, bool bold,
                                 bool italic, float raise, GfxColor color) {
    ui_draw_styled_run(text, x, y, cols, scale, family, bold, italic, raise, color);
}
static inline void DrawItalicColumns(StrView text, float x, float y, GfxColor color) {
    ui_draw_italic_columns(text, x, y, color);
}

// Calls draw(ctx, y, x0, x1, piece_col_start, piece_col_end) once per visual
// row the column range [col_a, col_b) touches under soft-wrap (the C++
// template's callable is `draw` + `ctx`).
typedef void (*WrapPieceFn)(void *ctx, float y, float x0, float x1, int piece_col_start, int piece_col_end);
static inline void ForEachWrapPiece(int col_a, int col_b, int wrap_cols, float text_x, float base_ly,
                                    int line_height, WrapPieceFn draw, void *ctx) {
    if (col_b <= col_a) return;
    if (wrap_cols <= 0) {
        draw(ctx, base_ly, text_x + (float)col_a * g_char_width, text_x + (float)col_b * g_char_width, col_a, col_b);
        return;
    }
    int c = col_a;
    // Straight to the first sub-row that reaches the visible band.
    if (line_height > 0 && base_ly + (float)((c / wrap_cols + 1) * line_height) < g_wrap_cull_top) {
        const int first_sub = (int)((g_wrap_cull_top - base_ly) / (float)line_height);
        if (first_sub * wrap_cols > c) c = first_sub * wrap_cols;
    }
    while (c < col_b) {
        int sub = c / wrap_cols;
        if (base_ly + (float)(sub * line_height) > g_wrap_cull_bottom) break;
        int piece_end = col_b < (sub + 1) * wrap_cols ? col_b : (sub + 1) * wrap_cols;
        float x0 = text_x + (float)(c - sub * wrap_cols) * g_char_width;
        float x1 = text_x + (float)(piece_end - sub * wrap_cols) * g_char_width;
        draw(ctx, base_ly + (float)(sub * line_height), x0, x1, c, piece_end);
        c = piece_end;
    }
}

// --- Org views (ui_orgview.h) ---
static inline const char *GanttRulerScaleName(EditorGanttRulerScale scale) { return ui_gantt_ruler_scale_name(scale); }
// Caller frees the result.
static inline Str GanttExportPath(int buffer_id, const char *extension) {
    Str out = STR_INIT;
    ui_gantt_export_path(buffer_id, extension, &out);
    return out;
}
static inline bool ExportGanttSvg(int buffer_id, StrView path) {
    Str p = str_from(path);
    const bool ok = ui_gantt_export_svg(buffer_id, str_cstr(&p));
    str_free(&p);
    return ok;
}
static inline void ExportGanttRaster(int buffer_id, const char *extension) { ui_gantt_export_raster(buffer_id, extension); }
static inline void DrawKanban(const Pane *pane, float x, float y, float w, float h, bool is_active) {
    ui_kanban_draw(pane->id, pane->buffer_id, x, y, w, h, is_active);
}
static inline void DrawGantt(const Pane *pane, float x, float y, float w, float h, bool is_active) {
    ui_gantt_draw(pane->id, pane->buffer_id, x, y, w, h, is_active);
}
static inline void DrawRoamGraphOverlay(void) { ui_roam_graph_draw_overlay(); }
static inline void UpdateKanbanMouseInteraction(void) { ui_kanban_update_mouse(); }
static inline void UpdateGanttMouseInteraction(void) { ui_gantt_update_mouse(); }

// --- Office (ui_office.h) ---
static inline GfxFont *OfficeFontFor(const DocFormat *fmt) { return ui_office_font_for(fmt); }
static inline float OfficeHeadingMultiplier(int heading_level) { return ui_office_heading_multiplier(heading_level); }
// `out` must start empty; caller frees (array_free).
static inline void WordWrapOfficeParagraph(const OfficePara *p, float max_width, float font_size,
                                           EditorOfficeWrapLines *out) {
    ui_office_word_wrap(p, max_width, font_size, out);
}
static inline float OfficeParagraphExtraHeight(const OfficeDocument *doc, const OfficePara *para, float max_width,
                                               float body_size) {
    return ui_office_para_extra_height(doc, para, max_width, body_size);
}
// `runs` must start empty; caller frees.
static inline void BuildOfficeFormatRuns(const OfficePara *p, int a, int b, OfficeFormatRunList *runs) {
    ui_office_format_runs(p, a, b, runs);
}
static inline void BuildOfficeDisplayRuns(const OfficePara *p, int a, int b, bool reveal_active_source,
                                          int cursor_col, OfficeFormatRunList *runs) {
    ui_office_display_runs(p, a, b, reveal_active_source, cursor_col, runs);
}
static inline void DrawOfficeSidePanels(float pane_x, float pane_w, float content_y, float content_h, int buffer_id,
                                        const OfficeSession *office_sess, float *ocx, float *ocw) {
    ui_office_draw_side_panels(pane_x, pane_w, content_y, content_h, buffer_id, office_sess, ocx, ocw);
}
static inline void UpdateOfficeScrollbarInteraction(void) { ui_office_update_scrollbar(); }

// --- Overlays (ui_overlays.h) ---
static inline void ShowOverlay(StrView text) { ui_show_overlay(text); }
// defaults: top_y = -1, dim_background = true
static inline FloatFrame DrawFloatFrame(int w, int h, StrView title, int top_y, bool dim_background) {
    return ui_float_frame(w, h, title, top_y, dim_background);
}
static inline void DrawPromptOverlay(void) { ui_prompt_overlay_draw(); }
static inline void DrawConfirmOverlay(void) { ui_confirm_overlay_draw(); }
static inline void DrawSelectOverlay(void) { ui_select_overlay_draw(); }
static inline void DrawOrgBlockSettingsOverlay(void) { ui_org_settings_overlay_draw(); }
static inline void DrawPreviewOverlay(void) { ui_preview_overlay_draw(); }
// `colors` has text.len entries (the C++ returned a vector of that size).
static inline void PickerLineColors(StrView text, const PickerHlSpanList *spans, GfxColor default_color,
                                    GfxColor *colors) {
    ui_picker_line_colors(text, spans->items, spans->len, -1, default_color, colors);
}
static inline float DrawPickerColoredRun(StrView text, const GfxColor *colors, size_t start, size_t len, float x,
                                         float y) {
    return ui_picker_draw_colored_run(text, colors, start, len, x, y);
}
static inline void DrawFilePreviewFloat(void) { ui_file_preview_float_draw(); }
static inline void ReleasePickerDocPreview(void) { ui_pdf_release_picker_preview(); }
static inline void DrawPickerOverlay(void) { ui_picker_overlay_draw(); }
static inline void DrawWhichKeyOverlay(void) { ui_whichkey_overlay_draw(); }
static inline void DrawFoldPrefixOverlay(void) { ui_fold_prefix_overlay_draw(); }
static inline void DrawHelpOverlay(void) { ui_help_overlay_draw(); }

// --- Terminal (ui_terminal.h) ---
static inline GfxColor VTermColorToRaylib(const VTermColor *c, bool is_fg) { return ui_vterm_color(c, is_fg); }
// `ch` is the cell's UTF-8 text, NUL-terminated (C++ took a std::string and
// passed c_str()).
static inline const GfxFont *TerminalCellFont(const char *ch) { return ui_terminal_cell_font(ch); }
static inline void DrawTerminalRunTimer(int buffer_id, float right, float top, float band_h, float min_x) {
    ui_draw_terminal_run_timer(buffer_id, right, top, band_h, min_x);
}
static inline void DrawTerminalGrid(const EditorTerminalSession *sess, float x, float y, float w, float h) {
    ui_draw_terminal_grid(sess, x, y, w, h);
}
static inline void UpdateTerminalMouseInteraction(void) { ui_update_terminal_mouse(); }

// --- Texture caches (ui_textures.h) ---
static inline GfxTexture2D GetOrLoadImageTexture(int buffer_id, const ImageSession *sess) {
    return ui_textures_image(buffer_id, sess);
}
static inline GfxTexture2D GetOrLoadImageEditorTexture(int buffer_id, ImageEditorSession *sess) {
    return ui_textures_image_editor(buffer_id, sess);
}
static inline GfxTexture2D *GetOrLoadOfficeImageTexture(int buffer_id, int image_ref, const OfficeImage *img) {
    return ui_textures_office_image(buffer_id, image_ref, (const unsigned char *)img->bytes.ptr, img->bytes.len);
}
static inline GfxTexture2D *GetOrLoadOrgInlineImageTexture(StrView path) { return ui_textures_org_inline_image(path); }
static inline const GfxTexture2D *GetOrLoadNotebookImageTexture(const NbOutput *out) {
    return ui_textures_notebook_image(str_view(&out->image_png), str_view(&out->image_key));
}
static inline GfxTexture2D *GetOrLoadDataUriImageTexture(StrView uri) { return ui_textures_data_uri_image(uri); }
static inline GfxTexture2D *GetOrLoadThemedDataUriImageTexture(StrView uri) {
    return ui_textures_themed_data_uri_image(uri);
}
static inline void EvictOrgInlineImageTexture(StrView path) { ui_textures_evict_org_inline_image(path); }
static inline GfxTexture2D *GetOrLoadThemedHtmlImageTexture(StrView path) { return ui_textures_themed_html_image(path); }
static inline GfxTexture2D *GetOrLoadOrgLatexTexture(StrView path) { return ui_textures_org_latex(path); }
static inline GfxTexture2D GetOrUpdatePdfPageTexture(int pane_id, int page_index, const PdfPageRaster *raster,
                                                     bool theme_colors) {
    return ui_textures_pdf_page(pane_id, page_index, raster, theme_colors);
}
static inline void PrunePdfPageTextures(int pane_id, const PdfSession *sess) { ui_textures_prune_pdf_pages(pane_id, sess); }

// --- Media (ui_media.h) ---
static inline void DrawInlineVideoRow(const OrgImageRender *img, const OrgImageLayout *lay, float text_x, float ly,
                                      int line_height, bool is_active) {
    ui_media_draw_inline_video_row(img, lay, text_x, ly, line_height, is_active);
}
static inline void DrawVideoPane(const Pane *pane, VideoSession *sess, float x, float y, float w, float h,
                                 bool is_active) {
    ui_media_draw_video_pane(pane->id, pane->buffer_id, sess, x, y, w, h, is_active);
}
static inline void DrawMusicPane(const Pane *pane, MusicSession *sess, float x, float y, float w, float h,
                                 bool is_active) {
    ui_media_draw_music_pane(pane->id, pane->buffer_id, sess, x, y, w, h, is_active);
}
// Caller frees the result.
static inline Str YoutubeUiText(StrView s) {
    Str out = STR_INIT;
    ui_media_youtube_ui_text(s, &out);
    return out;
}
static inline Str YoutubeFitText(StrView s, float max_w, float font_size) {
    Str out = STR_INIT;
    ui_media_youtube_fit_text(s, max_w, font_size, &out);
    return out;
}
static inline void DrawYoutubePane(const Pane *pane, YoutubeSession *sess, float x, float y, float w, float h,
                                   bool is_active) {
    ui_media_draw_youtube_pane(pane->id, pane->buffer_id, sess, x, y, w, h, is_active);
}
static inline void DrawYoutubeMiniplayer(void) { ui_media_draw_youtube_miniplayer(); }
static inline void CloseYoutubePip(void) { ui_media_close_youtube_pip(); }
static inline void DrawYoutubePip(void) { ui_media_draw_youtube_pip(); }
static inline bool HandleYoutubePipInput(void) { return ui_media_handle_youtube_pip_input(); }

// --- Mini LaTeX math (ui_math.h) ---
static inline void BindMathFonts(void) {
    ui_math_bind_fonts(&g_math_font, &g_math_serif_font, &g_math_serif_italic_font, &g_math_serif_bold_font);
}
// Caller frees the result.
static inline Str StripMathDelimiters(StrView body, bool *display) { return ui_math_strip_delimiters(body, display); }
// Lays `latex` out into `out` (freed first; must be initialized, e.g. zeroed).
// The C++ 2-argument overload is display = false.
static inline void LayoutMathExpression(StrView latex, float font_size, bool display, MathLayoutResult *out) {
    BindMathFonts();
    ui_math_layout_free(out);
    ui_math_layout_expression(latex, font_size, display, out);
}
static inline void DrawMathLayout(float x, float y, const MathLayoutResult *m, GfxColor color) {
    BindMathFonts();
    ui_math_draw(x, y, m, color);
}
// `out->png` receives the PNG bytes (set, not appended).
static inline bool RenderMathPicture(StrView tex, bool display, double pt, MepmlMathPicture *out) {
    BindMathFonts();
    unsigned char *png = NULL;
    size_t len = 0;
    double w_pt = 0, h_pt = 0;
    if (!ui_math_render_picture(tex, display, pt, &png, &len, &w_pt, &h_pt)) return false;
    str_set(&out->png, sv_make((const char *)png, len));
    free(png);
    out->width_pt = w_pt;
    out->height_pt = h_pt;
    return true;
}
static inline bool RenderMathFastPng(StrView body, float px, StrView path) {
    BindMathFonts();
    Str p = str_from(path);
    const bool ok = ui_math_render_fast_png(body, px, str_cstr(&p));
    str_free(&p);
    return ok;
}

// --- Image editor, CAD, 3D modeler, presentations, PDF (ui_imgedit/cad/model3d/pres/pdf.h) ---
static inline const char *ImageEditorToolName(ImageEditorTool tool) { return ui_imgedit_tool_name(tool); }
static inline void DrawViewerPane(const Pane *pane, ViewerSession *sess, float x, float y, float w, float h,
                                  bool is_active) {
    ui_cad_draw_viewer_pane(pane->buffer_id, sess, x, y, w, h, is_active);
}
static inline void DrawCadPane(const Pane *pane, CadSession *sess, float x, float y, float w, float h, bool is_active) {
    ui_cad_draw_part_pane(pane->buffer_id, sess, x, y, w, h, is_active);
}
static inline void DrawCadSketchPane(const Pane *pane, CadSketchSession *sess, float x, float y, float w, float h,
                                     bool is_active) {
    ui_cad_draw_sketch_pane(pane->buffer_id, sess, x, y, w, h, is_active);
}
static inline void DrawImageEditorPane(const Pane *pane, ImageEditorSession *sess, float x, float y, float w, float h,
                                       bool is_active) {
    ui_imgedit_draw_pane(pane->id, pane->buffer_id, sess, x, y, w, h, is_active);
}
static inline bool Model3DRenderToImageFile(int buffer_id, StrView path, int width, int height, bool transparent,
                                            bool show_grid, bool wireframe, bool show_textures, bool unlit,
                                            int supersample) {
    Str p = str_from(path);
    const bool ok = ui_model3d_render_to_image_file(buffer_id, str_cstr(&p), width, height, transparent, show_grid,
                                                    wireframe, show_textures, unlit, supersample);
    str_free(&p);
    return ok;
}
// On failure `out_error` (may be NULL) is set to the error text.
static inline bool Model3DRenderAnimationToVideoFile(int buffer_id, StrView path, int fps, int width, int height,
                                                     int quality, bool show_grid, bool wireframe, bool show_textures,
                                                     bool unlit, int supersample, Str *out_error) {
    Str p = str_from(path);
    Str e = STR_INIT;
    const bool ok = ui_model3d_render_animation_to_video_file(buffer_id, str_cstr(&p), fps, width, height, quality,
                                                              show_grid, wireframe, show_textures, unlit, supersample,
                                                              &e);
    if (!ok && out_error) str_set(out_error, str_view(&e));
    str_free(&e);
    str_free(&p);
    return ok;
}
static inline void DrawModel3DPane(const Pane *pane, Model3DSession *sess, float x, float y, float w, float h,
                                   bool is_active) {
    ui_model3d_draw_pane(pane->id, pane->buffer_id, sess, x, y, w, h, is_active);
}
static inline void DrawPdfPickerPreview(const PickerDocPreview *dp, float px, float py, float pw, float ph) {
    ui_pdf_draw_picker_preview(dp->buffer_id, dp->pane_id, dp->index, px, py, pw, ph);
}
static inline void DrawPresPane(const Pane *pane, PresSession *sess, float x, float y, float w, float h,
                                bool is_active) {
    ui_pres_draw_pane(pane->id, pane->buffer_id, sess, x, y, w, h, is_active);
}

// --- Sheets (ui_sheet.h) ---
static inline void UpdateSheetMouseInteraction(void) { ui_sheet_update_mouse(); }

#endif  // MEP_PURE_C_UI_STATE_H
