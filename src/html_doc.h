#ifndef MEP_HTML_DOC_H
#define MEP_HTML_DOC_H

#include <stdbool.h>
#include <stddef.h>

#include "base/defaults.h"
#include "base/mem.h"
#include "base/str.h"
#include "base/umap.h"

// Deliberately raylib-free (same reasoning as office_doc.h/image_doc.h/
// pdf_doc.h): parsing and the DOM/computed-style model are pure CPU-side
// data structures, usable/testable without a GL context -- main.cpp is the
// only place that turns a laid-out node tree into word-wrapped, positioned
// text (see its own comment on why word-wrap specifically isn't baked in
// here, mirroring OfficeDoc's paragraphs-not-lines split).
//
// A hand-rolled, intentionally minimal HTML+CSS renderer -- not a spec-
// compliant browser engine. No flexbox/grid, no floats, no positioning
// (absolute/fixed/relative), no external stylesheets or scripts (<link
// rel=stylesheet>, <script src>), no forms/inputs, no tables, no cascade
// specificity beyond "tag < class/id selector < inline style, later rule
// wins a tie within the same bucket". Rendering resolves the generic
// sans-serif/serif/monospace CSS families to embedded faces at varying
// sizes. Remote <img> is out of
// scope entirely (no network fetch for anything but the page itself, and
// that's the caller's job -- see mep.browse_command, kBuiltinTextTools);
// a local-file <img src> is supported. See js_engine.h for the paired
// (also intentionally tiny) JS interpreter this hands its DOM tree to.
//
// One struct for both languages (C_MIGRATION_PLAN.md): the DOM is a live
// tree that scripts mutate and that C++ callers (main.cpp's layout and
// paint, the editor, the exporters) read and edit field by field, and a
// node's identity matters (scripts hold node pointers, layout stamps
// boxes onto them). So C++ uses these very structs: C sees Str / UMap /
// {items,len,cap} arrays / owned pointers / C enums, C++ sees the
// base/cxx_fields.h wrappers with the same layout (MEP_HTML_FIELD below)
// and the old enum classes, so `node->attrs["id"]`, `n->style.bold` and
// `parent->children.push_back(std::make_unique<DomNode>())` read as they
// did. Structs that own memory get C++ constructors/destructors (declared
// under __cplusplus, defined in the shim at the bottom) that call the C
// init/copy/free functions, so the C side owns every allocation either
// way. Ownership is unchanged from the C++ original: a node owns its
// children and shadow root; detached nodes are owned by their document.

#ifdef __cplusplus
#include "base/cxx_fields.h"

enum class DomNodeType : int { Element, Text };

// The small generic-family set the in-pane renderer can resolve without
// fetching web fonts.  Unknown author-specified families intentionally fall
// back to Sans, matching the browser convention of trying the next generic
// family rather than making text disappear.
enum class HtmlFontFamily : int { Sans, Serif, Mono };
enum class HtmlTextAlign : int { Left, Center, Right, Justify };
enum class HtmlWhiteSpace : int { Normal, Pre, NoWrap };
enum class HtmlVerticalAlign : int { Unset, Top, Middle, Bottom };
// What an element is to table layout: <table>/<tr>/<td>... by tag, or a
// display:table/table-row/table-cell box (how HTML email builds columns
// out of divs).
enum class HtmlTableRole : int { None, Table, RowGroup, Row, Cell };
// CSS `position`. Only Fixed is laid out out-of-flow by main.cpp today (a
// pinned viewport panel -- the standard left/right sidebar); Sticky is treated
// like Fixed; Static/Relative/Absolute all lay out in normal flow (Relative's
// own offset and true Absolute containing-block positioning aren't modelled).
enum class CssPosition : int { Static, Relative, Absolute, Fixed, Sticky };

#define MEP_HTML_FIELD(cxx, c) cxx
#else
#define MEP_HTML_FIELD(cxx, c) c
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum DomType { DOM_ELEMENT, DOM_TEXT } DomType;
typedef enum HtmlFamily { HTML_FAMILY_SANS, HTML_FAMILY_SERIF, HTML_FAMILY_MONO } HtmlFamily;
typedef enum HtmlAlign { HTML_ALIGN_LEFT, HTML_ALIGN_CENTER, HTML_ALIGN_RIGHT, HTML_ALIGN_JUSTIFY } HtmlAlign;
typedef enum HtmlWs { HTML_WS_NORMAL, HTML_WS_PRE, HTML_WS_NOWRAP } HtmlWs;
typedef enum HtmlVAlign { HTML_VALIGN_UNSET, HTML_VALIGN_TOP, HTML_VALIGN_MIDDLE, HTML_VALIGN_BOTTOM } HtmlVAlign;
typedef enum HtmlTableKind {
    HTML_TABLE_NONE,
    HTML_TABLE_TABLE,
    HTML_TABLE_ROW_GROUP,
    HTML_TABLE_ROW,
    HTML_TABLE_CELL,
} HtmlTableKind;
typedef enum CssPositionKind { CSS_POS_STATIC, CSS_POS_RELATIVE, CSS_POS_ABSOLUTE, CSS_POS_FIXED, CSS_POS_STICKY } CssPositionKind;
typedef enum CssUnit { CSS_UNIT_PX, CSS_UNIT_PERCENT, CSS_UNIT_EM, CSS_UNIT_REM, CSS_UNIT_VW, CSS_UNIT_VH } CssUnit;
typedef enum CssTextTransform { CSS_TT_NONE, CSS_TT_UPPER, CSS_TT_LOWER, CSS_TT_CAPITALIZE } CssTextTransform;
typedef enum CanvasCommandKind {
    CANVAS_FILL_RECT,
    CANVAS_STROKE_RECT,
    CANVAS_CLEAR_RECT,
    CANVAS_STROKE_PATH,
    CANVAS_FILL_PATH,
    CANVAS_FILL_TEXT,
    CANVAS_IMAGE_DATA,
} CanvasCommandKind;

// Plain growable arrays (std::vector<float/unsigned/unsigned char> to C++).
typedef struct HtmlFloatList {
    float *items;
    size_t len, cap;
} HtmlFloatList;
typedef struct HtmlUintList {
    unsigned *items;
    size_t len, cap;
} HtmlUintList;
typedef struct HtmlByteList {
    unsigned char *items;
    size_t len, cap;
} HtmlByteList;

// A compact, renderer-independent display list for a canvas element.  The
// JavaScript binding records commands here; main.cpp replays them into the
// page's raylib render pass.  Keeping it on the DOM node means a canvas has
// browser-like persistent pixels across layout frames instead of disappearing
// whenever the preview is redrawn.
typedef struct CanvasGradientStop {
    float offset MEP_DEFAULT(0.0f);
    unsigned char r MEP_DEFAULT(0), g MEP_DEFAULT(0), b MEP_DEFAULT(0), a MEP_DEFAULT(255);
} CanvasGradientStop;

typedef struct CanvasGradientStopList {
    CanvasGradientStop *items;
    size_t len, cap;
} CanvasGradientStopList;

// A CanvasGradient's geometry in canvas coordinates. Commands copy the
// gradient active at record time, so a later addColorStop() can't retro-
// actively recolor pixels already "painted" -- the same snapshot semantics
// a real bitmap canvas has.
typedef struct CanvasGradient {
#ifdef __cplusplus
    CanvasGradient();
    CanvasGradient(const CanvasGradient &o);
    CanvasGradient &operator=(const CanvasGradient &o);
    ~CanvasGradient();
#endif
    bool present;
    bool radial;
    float x0, y0, r0, x1, y1, r1;
    MEP_HTML_FIELD(mep_cxx::ListField<CanvasGradientStop>, CanvasGradientStopList) stops;
} CanvasGradient;

typedef struct CanvasCommand {
#ifdef __cplusplus
    enum class Kind : int { FillRect, StrokeRect, ClearRect, StrokePath, FillPath, FillText, ImageData };
    CanvasCommand();
    CanvasCommand(const CanvasCommand &o);
    CanvasCommand &operator=(const CanvasCommand &o);
    ~CanvasCommand();
#endif
    MEP_HTML_FIELD(Kind, CanvasCommandKind) kind;
    float x, y, w, h;
    unsigned char r, g, b, a;  // flat paint (globalAlpha already applied)
    CanvasGradient gradient;   // when present, overrides r/g/b (see CanvasGradientColorAt)
    float line_width;
    float font_size;  // FillText: canvas-space font size, 0 = renderer default
    // Path geometry, already transformed by the CTM current at record time.
    MEP_HTML_FIELD(mep_cxx::ListField<float>, HtmlFloatList) points;
    // FillPath: index triples into `points`, wound for raylib's DrawTriangle
    // (see SvgShape::triangles in svg_doc.h for the convention).
    MEP_HTML_FIELD(mep_cxx::ListField<unsigned>, HtmlUintList) triangles;
    MEP_HTML_FIELD(mep_cxx::StrField, Str) text;
    MEP_HTML_FIELD(mep_cxx::ListField<unsigned char>, HtmlByteList) pixels;
} CanvasCommand;

typedef struct CanvasCommandList {
    CanvasCommand *items;
    size_t len, cap;
} CanvasCommandList;

/** @brief A zeroed gradient (no stops); canvas_gradient_free releases it. */
void canvas_gradient_init(CanvasGradient *g);
void canvas_gradient_free(CanvasGradient *g);
/** @brief Deep copy of `src` into `dst` (initialised); `dst` may hold data already. */
void canvas_gradient_assign(CanvasGradient *dst, const CanvasGradient *src);
/** @brief A FillRect command with opaque black paint, line width 1, no geometry. */
void canvas_command_init(CanvasCommand *c);
void canvas_command_free(CanvasCommand *c);
void canvas_command_assign(CanvasCommand *dst, const CanvasCommand *src);

// Evaluates `gradient` at a canvas-space point: linear gradients project
// onto the axis, radial ones use the distance from the inner circle's
// center normalized by the outer radius (concentric approximation). Stops
// are interpolated in straight RGBA. Returns false if there are no stops.
bool canvas_gradient_color_at(const CanvasGradient *gradient, float x, float y, unsigned char *r, unsigned char *g,
                              unsigned char *b, unsigned char *a);

// A CSS length kept unresolved until layout, where the containing block and
// effective font size are available. `auto_value` is meaningful for margins;
// other properties simply treat it as their normal automatic value.
typedef struct CssLength {
#ifdef __cplusplus
    enum class Unit : int { Px, Percent, Em, Rem, Vw, Vh };
#endif
    bool set MEP_DEFAULT(false);
    bool auto_value MEP_DEFAULT(false);
    float value MEP_DEFAULT(0.0f);
    MEP_HTML_FIELD(Unit, CssUnit) unit MEP_DEFAULT(Unit::Px);
} CssLength;

typedef struct CssEdges {
    CssLength top, right, bottom, left;
} CssEdges;

// One edge of a CSS border (border-top/-right/-bottom/-left, or the
// border shorthand applying the same value to all four) -- style
// keywords (solid/dashed/...) are parsed but not distinguished, every
// border always draws as a solid line (matches this file's own "not
// spec-compliant" scope, html_doc.c's apply_declarations). Borders
// never inherit (real CSS doesn't either), so these default to absent
// on every node the way html_compute_styles' walk already resets
// most non-inherited fields. (ComputedStyle::BorderEdge to C++.)
typedef struct HtmlBorderEdge {
    // Drawn: a style (solid, dashed...) and a nonzero width, the two
    // set apart by the longhands (border-style / border-width).
    bool present MEP_DEFAULT(false);
    bool styled MEP_DEFAULT(false);
    bool clear MEP_DEFAULT(false);  // color: transparent
    float width_px MEP_DEFAULT(1.0f);
    unsigned char r MEP_DEFAULT(0), g MEP_DEFAULT(0), b MEP_DEFAULT(0);
} HtmlBorderEdge;

struct DomNode;

// Every property CSS could plausibly set, already resolved (inherited from
// the parent, then the UA default for this tag, then <style> block rules,
// then the inline style="" attribute, each layer only overriding what it
// actually specifies) -- html_compute_styles (below) is the only thing that
// produces one of these; nothing else in this file mutates `style` on a
// node after that pass. `display_none` aside, none of this says anything
// about *position* -- that's main.cpp's word-wrap layout pass, driven by
// `block` (own line) vs inline (flows with surrounding text) and the
// heading/list bookkeeping below.
typedef struct ComputedStyle {
#ifdef __cplusplus
    using BorderEdge = HtmlBorderEdge;
    enum class TextTransform : int { None, Upper, Lower, Capitalize };
    ComputedStyle();
    ComputedStyle(const ComputedStyle &o);
    ComputedStyle &operator=(const ComputedStyle &o);
    ~ComputedStyle();
    bool Invisible() const { return visibility_hidden || faded; }
#endif
    bool display_none;
    // Laid out (takes its space) but not painted: `visibility: hidden`
    // inherits and a descendant's `visibility: visible` shows it again;
    // `opacity: 0` (opacity_zero, this element's own) hides the whole
    // subtree, which nothing below can undo (faded).
    bool visibility_hidden;
    bool opacity_zero;
    bool faded;
    bool block;  // false = inline (flows with surrounding text)
    // display:inline-block (or inline-table): flows like a word, but as one
    // box laid out as a block inside (main.cpp's HtmlCollectInlineChild) --
    // side-by-side email columns, padded button links. Implies !block.
    bool inline_block;
    MEP_HTML_FIELD(HtmlTableRole, HtmlTableKind) table_role;
    bool bold;
    bool italic;
    bool underline;
    bool strikethrough;
    bool monospace;  // <code>/<pre> -- purely cosmetic here (everything's monospace already), kept for a future proportional-font pass
    MEP_HTML_FIELD(HtmlFontFamily, HtmlFamily) font_family;
    MEP_HTML_FIELD(HtmlTextAlign, HtmlAlign) text_align;
    MEP_HTML_FIELD(HtmlWhiteSpace, HtmlWs) white_space;
    // `vertical-align` (or a cell's/row's `valign`), acted on only for
    // table cells (HtmlLayoutTable): Unset there means the row's, else
    // middle -- a browser's default. Does not inherit.
    MEP_HTML_FIELD(HtmlVerticalAlign, HtmlVAlign) vertical_align;
    // HTML's align="center"/"right" (on a cell, div, p...) also places the
    // block-level boxes inside, a narrower table above all -- what CSS
    // text-align does not (a browser's -webkit-center). Inherits with
    // text_align; any CSS text-align resets it.
    MEP_HTML_FIELD(HtmlTextAlign, HtmlAlign) block_align;
    // A positive unitless value is a multiplier of the resolved font size;
    // otherwise line_height_length carries a CSS px/em/rem/% length.
    float line_height_multiplier;
    CssLength line_height_length, letter_spacing;
    bool preserve_whitespace;  // <pre> -- layout skips word-wrap/whitespace-collapse for this node's own text
    bool has_color;
    unsigned char color_r, color_g, color_b;
    bool has_bg;
    // bg_a carries an rgba() background's alpha times the element's own CSS
    // `opacity` -- what makes a dimming backdrop (`rgba(0,0,0,.45)`, faded in
    // by `opacity: 0 -> 1`) translucent instead of an opaque black sheet.
    unsigned char bg_r, bg_g, bg_b, bg_a;
    // CSS `opacity` (0..1). Only applied to backgrounds (an opacity:0 element
    // with visible TEXT would need full compositing); it also gates
    // pointer-visibility of fixed panels like the backdrop.
    float opacity;
    // `transition: transform <dur>` -- the only transition modelled: a fixed
    // panel's translate animates toward its target over this many seconds
    // (the off-canvas drawer's slide). 0 = jump instantly.
    float transition_transform_s;
    HtmlBorderEdge border_top, border_right, border_bottom, border_left;
    // CSS box-model lengths. They intentionally retain their units here:
    // percentages need the containing block width and em needs this node's
    // resolved font size, neither of which the DOM/style pass knows.
    CssEdges margin, padding;
    CssLength width, height, min_width, min_height, max_width, max_height;
    bool border_box;  // false = content-box (the CSS default)
    // Multiplier on the pane's base font size -- 1.0 for body text, >1 for
    // headings (h1 largest), <1 never used in the UA defaults but a
    // <style> rule can still set one. Inherits from the parent (matching
    // real CSS -- a <span> with no font-size of its own renders at its
    // parent's computed size, not the root's) unless this tag has its own
    // distinctive UA default (tag_defaults, html_doc.c -- headings only),
    // or a CSS rule/inline style sets it directly; see walk_and_style's own
    // comment for the exact condition.
    float font_scale;
    // "max-width: Nem" + a horizontal "auto" margin (the "margin: ... auto"
    // or explicit margin-left/right:auto idiom) -- the standard way a real
    // page centers a readable column narrower than the viewport, most
    // commonly on <body> itself (this file's own kBuiltinOrgExport output
    // does exactly this). `max_width_em` is a multiple of *this element's
    // own* resolved font size (font_scale × the pane's base size), same
    // "resolve against ctx at layout time" convention font_scale itself
    // uses -- only main.cpp's layout pass can turn it into actual pixels.
    // Percentage/other units aren't supported (silently ignored, matching
    // this file's own tolerance convention); neither field inherits (real
    // CSS doesn't either).
    bool has_max_width;
    float max_width_em;
    bool margin_h_auto;
    // CSS positioning. `position` and its offsets do not inherit (real CSS
    // doesn't either) -- they reset to the defaults here on every node. Only
    // Fixed/Sticky are acted on by the layout pass (main.cpp): the element is
    // pulled out of normal flow and painted pinned to the pane viewport at
    // (pos_left/pos_right, pos_top/pos_bottom) with its own `width`. `overflow`
    // (hidden/auto/scroll on any axis) sets overflow_clip so the layout clips
    // that box's content to its bounds -- what keeps a fixed sidebar's long
    // labels from spilling past its width, matching a browser's overflow.
    MEP_HTML_FIELD(CssPosition, CssPositionKind) position;
    CssLength pos_top, pos_right, pos_bottom, pos_left;
    bool overflow_clip;
    // `text-overflow: ellipsis` -- a clipped, non-wrapping box (typically a nav
    // label) whose text is too wide gets its tail replaced with an ellipsis
    // rather than hard-cut at the clip edge. Acted on for fixed-panel content by
    // main.cpp's LayoutFixedElement. Does not inherit (real CSS doesn't either).
    bool text_overflow_ellipsis;
    // CSS `transform` -- only the translate family is modelled
    // (translateX/translateY/translate(x,y)), which is what the off-canvas
    // sidebar idiom needs: translateX(-100%) slides a fixed panel off by its own
    // width, translateX(0) brings it back. Percentages resolve against the
    // element's own box at layout time, so they stay as CssLength. Other
    // functions (scale/rotate/...) are ignored. Applied to position:fixed
    // elements by main.cpp's LayoutFixedElement; does not inherit.
    bool has_transform;
    CssLength transform_x, transform_y;
    // CSS generated content: the decoded string value of a matching
    // `::before`/`::after` rule's `content` property (already unescaped to
    // UTF-8; empty = none). Only plain string values are modelled -- no
    // counters/attr()/url(). The layout pass renders content_before ahead of
    // the element's own children and content_after behind them; an icon-only
    // control (the classic collapse-caret <button>) is visible and clickable
    // through exactly this. Does not inherit (real CSS pseudo-elements
    // don't either).
    MEP_HTML_FIELD(mep_cxx::StrField, Str) content_before;
    MEP_HTML_FIELD(mep_cxx::StrField, Str) content_after;
    // display:flex/inline-flex bookkeeping. Real flex layout isn't modelled;
    // html_compute_styles approximates a ROW-direction flex container by flowing its
    // element children inline on one line (the `.nav-row` toggle+label idiom),
    // while a column container keeps normal block stacking (which already
    // looks like flex-direction:column). Non-inherited.
    bool flex_container;
    bool flex_column;
    // `flex-wrap: wrap` on a container, and an item whose `flex-basis` (or
    // the `flex` shorthand's last value) is 100%: in a wrapping row such an
    // item takes a whole line, so it stays a block rather than flowing
    // inline (the tab-strip idiom: labels in a row, the panel below them).
    bool flex_wrap;
    bool flex_full_basis;
    // `order`: a row flex container lays its children out in ascending
    // order, equal values keeping document order (main.cpp's HtmlLayoutBlock).
    int flex_order;
    // Flex alignment -- only the `center` value is modelled, and only
    // main.cpp's LayoutFixedElement acts on it (centering an icon button's
    // glyph inside its fixed box). Non-inherited.
    bool align_items_center;
    bool justify_content_center;
    // Rounded corners: the border-radius shorthand's FIRST value (per-corner
    // radii aren't modelled). Purely painterly -- resolved and stored on the
    // bg/border rects at layout time, drawn with DrawRectangleRounded.
    CssLength border_radius;
    // Drop shadow: box-shadow's blur radius and color (offsets/spread/inset
    // ignored -- close enough for the "soft card" look). Painted as a few
    // concentric translucent rounded rects behind the element's background.
    bool has_shadow;
    CssLength shadow_blur;
    unsigned char shadow_r, shadow_g, shadow_b, shadow_a;
    // text-transform -- INHERITS (a child resets it with `none`, exactly how
    // the site's .toc-count opts back out of its header's uppercase).
    MEP_HTML_FIELD(TextTransform, CssTextTransform) text_transform;
    // CSS multi-column (`columns: N` / `column-count: N`); 0 = normal flow.
    // main.cpp lays each child block out whole into the shortest column
    // (which is also what the site's break-inside:avoid asks for).
    int column_count;
    CssLength column_gap;  // unset = the CSS `normal` default (1em)
    bool border_collapse;  // table only: shared grid lines, not doubled per-cell edges
    // Block-level vertical spacing, in *lines* (not px -- main.cpp's
    // layout pass multiplies by whatever line height it's using for that
    // node's own font_scale), before/after this element's own content.
    int margin_top_lines, margin_bottom_lines;
    // List nesting depth (0 = not inside a list) -- indents <li> content
    // and picks its marker; a bare block element's own indent is always 0
    // (no general text-indent support).
    int list_depth;
    bool is_list_item;
    bool ordered_list_item;  // marker is "N." vs a bullet
    int list_item_index;     // 1-based position within its <ol>, for ordered markers
    // `list-style: none` / `list-style-type: none` -- suppress the bullet/
    // number marker on this list's items. Inherits like real CSS (setting
    // it on the <ul>/<ol> applies to every <li> inside), so main.cpp's
    // marker code can read it straight off the <li>'s own cascaded style.
    // A common pattern for nav menus / any list styled as plain rows.
    bool list_marker_none;
    // The nearest enclosing <a href>'s own href value, inherited down to
    // every descendant the same way color/bold/etc. do -- lets main.cpp's
    // word-splitting layout (which only ever sees a leaf text/img/etc.
    // node's own cascaded style, never walks back up to find an <a>
    // ancestor itself) stamp each laid-out run with the link it belongs
    // to, for the hint system's link-jump targets (HINT_SYSTEM.md). Empty
    // when not inside a link. A nested `<a>` (invalid HTML, but tolerated
    // like every other malformed-markup case this renderer sees) simply
    // overrides its ancestor's href for its own subtree, same as any other
    // cascaded property a descendant re-specifies.
    MEP_HTML_FIELD(mep_cxx::StrField, Str) link_href;
    // The <a> element link_href came from (null when link_href is empty)
    // -- an identity key so main.cpp can group multiple runs belonging to
    // the SAME anchor (e.g. "click <b>here</b> now") into one merged hint
    // target instead of one per run, and tell apart two distinct <a>
    // elements that happen to share the same href text (grouping by the
    // href *string* alone would wrongly merge those into a single
    // hint box spanning both, since they're indistinguishable by text).
    const struct DomNode *link_node;
} ComputedStyle;

/** @brief The defaults every node starts from (block, font_scale 1, opaque bg alpha, ...). */
void html_style_init(ComputedStyle *s);
void html_style_free(ComputedStyle *s);
/** @brief Deep copy of `src` into `dst` (initialised). */
void html_style_assign(ComputedStyle *dst, const ComputedStyle *src);

typedef struct DomNode DomNode;

// A node's children, in order; the node owns them (std::vector<std::
// unique_ptr<DomNode>> to C++). Pointers stay stable: only the array of
// pointers moves.
typedef struct DomNodeList {
    DomNode **items;
    size_t len, cap;
} DomNodeList;

// Borrowed node pointers (query results).
typedef struct DomNodePtrList {
    DomNode **items;
    size_t len, cap;
} DomNodePtrList;

struct DomNode {
#ifdef __cplusplus
    DomNode();
    DomNode(const DomNode &) = delete;
    DomNode &operator=(const DomNode &) = delete;
    ~DomNode();
    static void *operator new(size_t size) { return xmalloc(size); }
    static void operator delete(void *p) { free(p); }
    /**
     * @brief Returns this node's "id" attribute value, or an empty string if it has none.
     * @return The "id" attribute value, or a shared empty string if absent.
     */
    const mep_cxx::StrField &Id() const;
    /**
     * @brief Returns this node's "class" attribute value, or an empty string if it has none.
     * @return The "class" attribute value, or a shared empty string if absent.
     */
    const mep_cxx::StrField &Class() const;
#endif
    MEP_HTML_FIELD(DomNodeType, DomType) type;
    MEP_HTML_FIELD(mep_cxx::StrField, Str) tag;   // lowercase; empty for Text nodes
    MEP_HTML_FIELD(mep_cxx::StrField, Str) text;  // Text node content verbatim (whitespace-collapsed at layout time, not here -- see main.cpp)
    // In std::unordered_map order (base/umap.h): outerHTML serializes it.
    MEP_HTML_FIELD(mep_cxx::UMapField, UMap) attrs;
    MEP_HTML_FIELD(mep_cxx::OwnedPtrList<DomNode>, DomNodeList) children;
    // A host-owned shadow root.  It is intentionally separate from light DOM
    // children so DOM APIs retain both trees while layout renders the shadow
    // subtree when present.
    MEP_HTML_FIELD(mep_cxx::OwnedPtr<DomNode>, DomNode *) shadow_root;
    // Non-owning; valid for the node's whole lifetime since nothing in
    // this file or js_engine ever frees a node a script can still reach
    // (a node a script drops from the tree is parked on its document's
    // detached_nodes, never freed, so parent pointers into the surrounding
    // tree stay valid across a script mutation).
    struct DomNode *parent;
    ComputedStyle style;

    // Form/details state is DOM-owned rather than reconstructed by layout.
    // This makes the initial HTML attributes observable now and gives the
    // future input/event layer stable state to mutate.
    MEP_HTML_FIELD(mep_cxx::StrField, Str) form_value;
    bool form_checked;
    bool form_disabled;
    bool details_open;
    // Independent scroll offset (px) of a `position:fixed`/sticky panel whose
    // content overflows its box -- a scrollable sidebar. Lives on the node (not
    // the per-frame HtmlFixedLayer) so it survives relayout; driven by the wheel
    // when the pointer is over the panel (main.cpp records the panel rects;
    // Editor::WheelScrollHtml routes the wheel here instead of the page).
    float fixed_scroll_y;
    // Laid-out border box in page-content coordinates, stamped by main.cpp's
    // HtmlLayoutBlock on every layout pass (for a node inside a fixed panel
    // these are the panel's local coordinates). What getBoundingClientRect
    // and scrollIntoView read; viewport-relative conversion subtracts
    // HtmlDoc::view_scroll_y.
    float layout_x, layout_y, layout_w, layout_h;
    // Animated translateX state for a fixed panel with `transition: transform`
    // (the off-canvas drawer): the CURRENT offset in px, advanced toward the
    // cascade's target each frame by main.cpp's LayoutFixedElement. On the
    // node (not the per-frame layer) so it survives relayout, like
    // fixed_scroll_y above.
    float anim_translate_x;
    bool anim_translate_init;
    bool interaction_hover;
    bool interaction_focus;
    bool interaction_active;
    bool media_paused;
    bool media_muted;
    double media_current_time;
    double media_volume;
    // Filled by html_load_media from the resolved local source: duration in
    // seconds and HTMLMediaElement.readyState (0 = HAVE_NOTHING, 4 =
    // HAVE_ENOUGH_DATA). `media_error` is non-empty when the source could
    // not be decoded (unsupported container/codec, missing file).
    double media_duration;
    bool media_ended;
    int media_ready_state;
    MEP_HTML_FIELD(mep_cxx::StrField, Str) media_error;
    MEP_HTML_FIELD(mep_cxx::StrField, Str) media_source_path;  // resolved local path, "" for remote/none

    // Canvas's coordinate space is separate from its CSS layout size.  These
    // are initialized from width/height attributes (or the HTML defaults)
    // and the command list is populated by CanvasRenderingContext2D.
    int canvas_width;
    int canvas_height;
    MEP_HTML_FIELD(mep_cxx::ListField<CanvasCommand>, CanvasCommandList) canvas_commands;
};

/** @brief A fresh element node (empty tag), as `std::make_unique<DomNode>()` made. */
DomNode *dom_node_new(void);
/** @brief A fresh node of `type` with `tag` (elements) or `text` (text nodes) set. */
DomNode *dom_node_new_element(StrView tag);
DomNode *dom_node_new_text(StrView text);
void dom_node_init(DomNode *n);
/** @brief Frees everything `n` owns (its subtree included), leaving `n` itself. */
void dom_node_destroy(DomNode *n);
/** @brief dom_node_destroy, then frees `n`. NULL is a no-op. */
void dom_node_free(DomNode *n);
/** @brief Appends `child` (owned from now on) to `parent`'s children; does not set child->parent. */
void dom_node_list_push(DomNodeList *list, DomNode *child);
void dom_node_list_insert(DomNodeList *list, size_t index, DomNode *child);
/** @brief Removes index `i` from the list and returns the node, still allocated (ownership passes to the caller). */
DomNode *dom_node_list_take(DomNodeList *list, size_t i);
/** @brief Frees every node in the list and empties it. */
void dom_node_list_clear(DomNodeList *list);
void dom_node_list_free(DomNodeList *list);
/** @brief The "id" / "class" attribute, or the empty view. */
StrView dom_node_id(const DomNode *n);
StrView dom_node_class(const DomNode *n);
/** @brief The attribute's value, or NULL. */
const Str *dom_attr(const DomNode *n, const char *name);
bool dom_has_attr(const DomNode *n, const char *name);

// Where each <script> came from (HtmlDoc::ScriptInfo to C++).
typedef struct HtmlScriptInfo {
#ifdef __cplusplus
    HtmlScriptInfo();
    HtmlScriptInfo(bool module, std::string_view script_url);
    HtmlScriptInfo(const HtmlScriptInfo &o);
    HtmlScriptInfo &operator=(const HtmlScriptInfo &o);
    ~HtmlScriptInfo();
#endif
    bool is_module;
    MEP_HTML_FIELD(mep_cxx::StrField, Str) url;  // absolute URL of an external script; empty for an inline one
} HtmlScriptInfo;

typedef struct HtmlScriptInfoList {
    HtmlScriptInfo *items;
    size_t len, cap;
} HtmlScriptInfoList;

// html_compute_styles' collected-rule cache (html_doc.c-private).
typedef struct HtmlCssRuleCache HtmlCssRuleCache;

typedef struct HtmlDoc {
#ifdef __cplusplus
    using ScriptInfo = HtmlScriptInfo;
    HtmlDoc();
    HtmlDoc(const HtmlDoc &) = delete;
    HtmlDoc &operator=(const HtmlDoc &) = delete;
    HtmlDoc(HtmlDoc &&o) noexcept;
    HtmlDoc &operator=(HtmlDoc &&o) noexcept;
    ~HtmlDoc();
#endif
    MEP_HTML_FIELD(mep_cxx::OwnedPtr<DomNode>, DomNode *) root;  // synthetic node wrapping the whole document; never null after a successful parse
    // html_parse turns \(..\) / $..$ spans into <math> (org/markdown exports
    // carry TeX that way). Off for content where a '$' is just a dollar --
    // an email's "$50 - $100 an hour".
    bool extract_math;
    // The hosting pane's live view state, synced every frame by the editor
    // (Editor::SyncHtmlViewportState): current scroll offset and viewport
    // size in layout px. getBoundingClientRect converts layout coordinates
    // to viewport space with these; window `scroll`/`resize` events fire
    // when they change.
    float view_scroll_y, view_w, view_h;
    // A script asked to scroll the page (element.scrollIntoView): the target
    // page-space y to bring to the top band, or a negative sentinel for
    // "no request". The editor consumes it each frame and animates toward it
    // (the smooth-scroll behavior pages ask for).
    float scroll_request_y;
    // html_compute_styles' collected-rule cache (opaque here). Keyed by a
    // fingerprint of every <style> text plus the @media context version, so
    // script-injected styles and media flips invalidate it automatically
    // while the common cascade (a class toggle) skips re-parsing the whole
    // stylesheet.
    HtmlCssRuleCache *css_rules_cache;
    size_t css_rules_key;
    MEP_HTML_FIELD(mep_cxx::StrField, Str) title;  // <title> text, "" if absent -- kept denormalized (not re-walked from the tree) since js_engine's document.title can rewrite it directly

    // Every <script> element's own text content, in document order, *not*
    // yet executed -- js_engine runs these once, after the DOM finishes
    // parsing, in one shared global scope (real multi-<script> pages rely
    // on exactly that: a later block seeing an earlier one's globals).
    // External <script src> is out of scope entirely (never populated).
    MEP_HTML_FIELD(mep_cxx::StrListField, StrList) scripts;
    // Parallel to `scripts`: what kind each one is and where it came from.
    // A classic script runs in document order in the shared global scope; a
    // module (<script type="module">) runs after them, in its own scope, with
    // `url` as the base its import specifiers resolve against. Shorter than
    // `scripts` (or empty) means "all classic, at the document's URL".
    MEP_HTML_FIELD(mep_cxx::ListField<HtmlScriptInfo>, HtmlScriptInfoList) script_info;
    // Nodes made through document.createElement/createTextNode remain here
    // until insertion. This gives detached DOM wrappers stable ownership.
    MEP_HTML_FIELD(mep_cxx::OwnedPtrList<DomNode>, DomNodeList) detached_nodes;
    // Base directory for local subresources, assigned by session/resource
    // loading. Empty means page-side fetch has no local origin to resolve.
    MEP_HTML_FIELD(mep_cxx::StrField, Str) resource_base_dir;
    // The document's own absolute URL when it came over the network
    // (http:// or https://) -- the base a relative href/src/fetch()
    // resolves against and the origin page-side requests are confined to.
    // Empty for a local file, where resource_base_dir plays that role.
    MEP_HTML_FIELD(mep_cxx::StrField, Str) resource_base_url;
    // What window.location reports: resource_base_url for a network
    // document, a file:// URL for a local one. Set by the session before
    // scripts run; pushState/replaceState then move it in-interpreter.
    MEP_HTML_FIELD(mep_cxx::StrField, Str) document_url;
    // Interpreter-private, document-lifetime state for JS listener
    // registries, freed with the document through js_event_state_free.
    // Kept opaque here so the DOM model remains independent of the JS
    // runtime's value/object implementation.
    void *js_event_state;
    void (*js_event_state_free)(void *state);
} HtmlDoc;

void html_doc_init(HtmlDoc *doc);
void html_doc_free(HtmlDoc *doc);
/** @brief Frees js_event_state (if any) and clears it. */
void html_doc_reset_js_event_state(HtmlDoc *doc);

// Renderer-independent accessibility projection.  The editor can later map
// this to its platform accessibility bridge without reinterpreting HTML or
// ARIA at every call site. (AccessibleNode to C++.)
typedef struct HtmlA11yNode HtmlA11yNode;
typedef struct HtmlA11yNodeList {
    HtmlA11yNode *items;
    size_t len, cap;
} HtmlA11yNodeList;
struct HtmlA11yNode {
    Str role;
    Str name;
    Str description;
    bool disabled;
    bool checked;
    HtmlA11yNodeList children;
};
void html_a11y_node_free(HtmlA11yNode *n);

// Parses `html` (already-decoded UTF-8 text, not raw bytes -- the caller
// owns any charset sniffing/decoding, none attempted here) into `out`.
// Tolerant like every other Load*FromMemory in this codebase (PdfDoc,
// LoadDocxFromMemory, ...): malformed markup degrades gracefully (an
// unclosed tag auto-closes at the nearest ancestor that matches, or at
// end-of-document; an unrecognized tag is still parsed as a generic
// inline container rather than rejected) instead of failing the whole
// parse. Always succeeds -- there's no ill-formed input this bails out on,
// only ones it does something reasonable-but-imperfect with, so unlike
// LoadDocxFromMemory there's no bool/error out-param.
/**
 * @brief Parses HTML markup into a DOM tree, extracts math spans, and computes styles, always succeeding (tolerant of malformed markup).
 * @param html Already-decoded UTF-8 HTML text to parse.
 * @param out Destination document; its root/title/scripts are reset and repopulated.
 * @param full_document When true (a page), missing <html>/<body> wrappers are synthesized the
 * way a browser's parser does (document.body always exists). Pass false for markup fragments
 * (innerHTML/insertAdjacentHTML), whose nodes graft into an existing tree unwrapped.
 * @param compute_styles When false, skip the CSS cascade (html_compute_styles): for callers that only
 * walk the DOM's tags, attributes and text (the LaTeX exporter, mepml's HTML importer), where the
 * cascade was ~40% of the parse and every node's `style` would go unread.
 */
void html_parse(StrView html, HtmlDoc *out, bool full_document, bool compute_styles);

// Walks `doc->root`, resolving every node's `style` per this file's own
// header comment (inherit from parent, then this tag's UA default, then
// any matching <style> block rule, then this node's own inline style=
// attribute). Called once by html_parse itself (so a fresh parse is
// immediately ready to lay out) and again by js_engine after a script
// finishes running, in case it touched anything the *inherited* properties
// depend on (textContent doesn't, since it never changes a node's tag/
// attrs/position -- but re-running this is cheap enough for the doc sizes
// this renderer targets that it's not worth tracking whether that
// happened).
/**
 * @brief Resolves the computed `style` of every node in `doc->root` by cascading inheritance, tag defaults, `<style>` block rules, and inline `style=` attributes.
 * @param doc Document whose tree gets its `style` fields (re)computed in place.
 */
void html_compute_styles(HtmlDoc *doc);

// Checks a radio input and unchecks the others of its group (same `name`,
// same <form>, or the document when it has none), as clicking one does.
void html_check_radio(DomNode *radio);

// Sets the viewport size and dark-mode preference that `@media` queries are
// evaluated against by the NEXT html_compute_styles call (min/max-width, min/max-
// height, prefers-color-scheme). Without this a page's mobile `max-width` rules
// and desktop `min-width` rules would all apply at once. main.cpp calls it with
// the browser pane's own size before re-styling on resize/theme change.
void html_set_css_media_context(float viewport_w, float viewport_h, bool dark);

/**
 * @brief Evaluates one media-query string against the current media context (html_set_css_media_context)
 * -- what window.matchMedia answers with. Unknown queries match, same as the @media gate.
 */
bool html_css_eval_media_query(StrView query);

// Selector helpers shared by the DOM binding. They use the same parser and
// matcher as the CSS cascade, preventing querySelector from drifting away
// from what a stylesheet actually matches.
DomNode *html_query_selector(DomNode *root, StrView selector);
/** @brief Appends every match, in document order, to `out`. */
void html_query_selector_all(DomNode *root, StrView selector, DomNodePtrList *out);

// Produces the document's semantic accessibility tree, respecting explicit
// ARIA roles/labels and native HTML control semantics. `out` is
// overwritten; free it with html_a11y_node_free.
void html_build_accessibility_tree(const HtmlDoc *doc, HtmlA11yNode *out);

// Resolves every <audio>/<video> element's local source (its own `src` or
// the first <source src>) against `base_dir`, decodes what the in-tree
// media pipeline supports (PCM16 RIFF/WAVE via wav_doc.c today) to learn
// its duration, and records readyState/error on the node. Remote sources
// are left unloaded (Part IV networking is where fetching would land).
// Called once per parse, before scripts run, so `duration` is observable.
void html_load_media(HtmlDoc *doc, StrView base_dir);

// Resolves only local relative/absolute `<link rel="stylesheet">` and
// `<script src>` assets against `base_dir`. Remote URI resources are never
// fetched here. Linked styles are folded into the DOM and scripts are
// rebuilt in document order alongside inline scripts.
void html_load_local_resources(HtmlDoc *doc, StrView base_dir);

// One fetched network resource, as the page-facing layers need it
// (HtmlFetchResult to C++).
typedef struct HtmlFetchResponse {
    int status;        // HTTP status; 0 = transport failure
    Str content_type;  // media type without parameters, lower-cased
    Str url;           // final URL after redirects
    Str body;
    Str error;  // set when status == 0
} HtmlFetchResponse;
void html_fetch_response_init(HtmlFetchResponse *r);
void html_fetch_response_free(HtmlFetchResponse *r);

// The process-wide hook this DOM/JS layer uses to reach the network,
// installed by the host (the editor wires it to http_client.h's HttpGet;
// the headless ladder test does the same). Keeping it a hook is what lets
// html_doc/js_engine stay free of sockets and subprocesses -- with none
// installed, network subresources and page-side fetch() of a URL simply
// fail, exactly as they did before networking existed. Blocking by
// contract: the caller has the bytes when it returns. `out` arrives
// initialised (html_fetch_response_init).
typedef void (*HtmlUrlFetchFn)(void *ctx, StrView url, HtmlFetchResponse *out);
/** @brief Installs (fn non-NULL) or removes (fn NULL) the hook. */
void html_set_url_fetcher(HtmlUrlFetchFn fn, void *ctx);
bool html_have_url_fetcher(void);
/** @brief Fetches through the hook; false (out untouched) when none is installed. */
bool html_fetch_url(StrView url, HtmlFetchResponse *out);

// The network counterpart of html_load_local_resources, for a document whose
// own URL is `base_url`: every `<link rel="stylesheet" href>` and
// `<script src>` is resolved against it, fetched through the installed
// hook (only a 200 counts) and folded in the same way -- styles
// into the DOM, scripts rebuilt in document order alongside inline ones.
// Sets doc->resource_base_url. Cross-origin subresources are allowed, as in
// a browser; it is page-side fetch()/XHR that stays same-origin.
void html_load_remote_resources(HtmlDoc *doc, StrView base_url);

// Advances every playing media element's clock by `seconds`; clamps at the
// duration, honoring `loop`, and flips paused/ended at the end. The editor
// calls this once per frame for the visible page.
void html_advance_media_clock(HtmlDoc *doc, double seconds);

// True if `path`'s extension is .html or .htm (case-insensitive) -- same
// convention as IsDocxPath/IsImagePath/etc. (office_doc.h and friends).
/**
 * @brief Checks whether a path's extension is .html or .htm, case-insensitively.
 * @param path File path to check.
 * @return True if `path` ends in .html or .htm (any case).
 */
bool html_is_path(StrView path);

#ifdef __cplusplus
}
#endif

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#ifdef __cplusplus
#include <functional>
#include <memory>
#include <string>
#include <vector>

static_assert(sizeof(DomNodeType) == sizeof(DomType), "DomNodeType must match DomType");
static_assert(static_cast<int>(DomNodeType::Text) == DOM_TEXT, "DomNodeType must match DomType");
static_assert(sizeof(HtmlFontFamily) == sizeof(HtmlFamily) && static_cast<int>(HtmlFontFamily::Mono) == HTML_FAMILY_MONO, "HtmlFontFamily");
static_assert(sizeof(HtmlTextAlign) == sizeof(HtmlAlign) && static_cast<int>(HtmlTextAlign::Justify) == HTML_ALIGN_JUSTIFY, "HtmlTextAlign");
static_assert(sizeof(HtmlWhiteSpace) == sizeof(HtmlWs) && static_cast<int>(HtmlWhiteSpace::NoWrap) == HTML_WS_NOWRAP, "HtmlWhiteSpace");
static_assert(sizeof(HtmlVerticalAlign) == sizeof(HtmlVAlign) && static_cast<int>(HtmlVerticalAlign::Bottom) == HTML_VALIGN_BOTTOM, "HtmlVerticalAlign");
static_assert(sizeof(HtmlTableRole) == sizeof(HtmlTableKind) && static_cast<int>(HtmlTableRole::Cell) == HTML_TABLE_CELL, "HtmlTableRole");
static_assert(sizeof(CssPosition) == sizeof(CssPositionKind) && static_cast<int>(CssPosition::Sticky) == CSS_POS_STICKY, "CssPosition");
static_assert(sizeof(CssLength::Unit) == sizeof(CssUnit) && static_cast<int>(CssLength::Unit::Vh) == CSS_UNIT_VH, "CssLength::Unit");
static_assert(sizeof(ComputedStyle::TextTransform) == sizeof(CssTextTransform) &&
                  static_cast<int>(ComputedStyle::TextTransform::Capitalize) == CSS_TT_CAPITALIZE,
              "TextTransform");
static_assert(sizeof(CanvasCommand::Kind) == sizeof(CanvasCommandKind) &&
                  static_cast<int>(CanvasCommand::Kind::ImageData) == CANVAS_IMAGE_DATA,
              "CanvasCommand::Kind");
static_assert(sizeof(mep_cxx::ListField<float>) == sizeof(HtmlFloatList), "ListField must match HtmlFloatList");
static_assert(sizeof(mep_cxx::OwnedPtrList<DomNode>) == sizeof(DomNodeList), "OwnedPtrList must match DomNodeList");

inline CanvasGradient::CanvasGradient() { canvas_gradient_init(this); }
inline CanvasGradient::CanvasGradient(const CanvasGradient &o) {
    canvas_gradient_init(this);
    canvas_gradient_assign(this, &o);
}
inline CanvasGradient &CanvasGradient::operator=(const CanvasGradient &o) {
    canvas_gradient_assign(this, &o);
    return *this;
}
inline CanvasGradient::~CanvasGradient() { canvas_gradient_free(this); }

inline CanvasCommand::CanvasCommand() { canvas_command_init(this); }
inline CanvasCommand::CanvasCommand(const CanvasCommand &o) {
    canvas_command_init(this);
    canvas_command_assign(this, &o);
}
inline CanvasCommand &CanvasCommand::operator=(const CanvasCommand &o) {
    canvas_command_assign(this, &o);
    return *this;
}
inline CanvasCommand::~CanvasCommand() { canvas_command_free(this); }

inline ComputedStyle::ComputedStyle() { html_style_init(this); }
inline ComputedStyle::ComputedStyle(const ComputedStyle &o) {
    html_style_init(this);
    html_style_assign(this, &o);
}
inline ComputedStyle &ComputedStyle::operator=(const ComputedStyle &o) {
    html_style_assign(this, &o);
    return *this;
}
inline ComputedStyle::~ComputedStyle() { html_style_free(this); }

inline DomNode::DomNode() { dom_node_init(this); }
inline DomNode::~DomNode() { dom_node_destroy(this); }
inline const mep_cxx::StrField &DomNode::Id() const {
    static const mep_cxx::StrField kEmpty{};
    auto it = attrs.find("id");
    return it == attrs.end() ? kEmpty : it->second;
}
inline const mep_cxx::StrField &DomNode::Class() const {
    static const mep_cxx::StrField kEmpty{};
    auto it = attrs.find("class");
    return it == attrs.end() ? kEmpty : it->second;
}

inline HtmlScriptInfo::HtmlScriptInfo() : is_module(false) { str_init(url.c()); }
inline HtmlScriptInfo::HtmlScriptInfo(bool module, std::string_view script_url) : is_module(module) {
    str_init(url.c());
    url = script_url;
}
inline HtmlScriptInfo::HtmlScriptInfo(const HtmlScriptInfo &o) : is_module(o.is_module) {
    str_init(url.c());
    url = o.url;
}
inline HtmlScriptInfo &HtmlScriptInfo::operator=(const HtmlScriptInfo &o) {
    is_module = o.is_module;
    url = o.url;
    return *this;
}
inline HtmlScriptInfo::~HtmlScriptInfo() { str_free(url.c()); }

inline HtmlDoc::HtmlDoc() { html_doc_init(this); }
inline HtmlDoc::HtmlDoc(HtmlDoc &&o) noexcept {
    std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(HtmlDoc));
    html_doc_init(&o);
}
inline HtmlDoc &HtmlDoc::operator=(HtmlDoc &&o) noexcept {
    if (this != &o) {
        html_doc_free(this);
        std::memcpy(static_cast<void *>(this), static_cast<const void *>(&o), sizeof(HtmlDoc));
        html_doc_init(&o);
    }
    return *this;
}
inline HtmlDoc::~HtmlDoc() { html_doc_free(this); }

struct AccessibleNode {
    std::string role;
    std::string name;
    std::string description;
    bool disabled = false;
    bool checked = false;
    std::vector<AccessibleNode> children;
};

inline bool CanvasGradientColorAt(const CanvasGradient &gradient, float x, float y, unsigned char &r, unsigned char &g,
                                  unsigned char &b, unsigned char &a) {
    return canvas_gradient_color_at(&gradient, x, y, &r, &g, &b, &a);
}
inline void ParseHtml(const std::string &html, HtmlDoc &out, bool full_document = true, bool compute_styles = true) {
    html_parse(sv_make(html.data(), html.size()), &out, full_document, compute_styles);
}
inline void ComputeStyles(HtmlDoc &doc) { html_compute_styles(&doc); }
inline void CheckHtmlRadio(DomNode *radio) { html_check_radio(radio); }
inline void SetCssMediaContext(float viewport_w, float viewport_h, bool dark) { html_set_css_media_context(viewport_w, viewport_h, dark); }
inline bool CssEvalMediaQuery(const std::string &query) { return html_css_eval_media_query(sv_make(query.data(), query.size())); }
inline DomNode *QuerySelector(DomNode *root, const std::string &selector) {
    return html_query_selector(root, sv_make(selector.data(), selector.size()));
}
inline std::vector<DomNode *> QuerySelectorAll(DomNode *root, const std::string &selector) {
    DomNodePtrList l = {nullptr, 0, 0};
    html_query_selector_all(root, sv_make(selector.data(), selector.size()), &l);
    std::vector<DomNode *> out(l.items, l.items + l.len);
    free(l.items);
    return out;
}
namespace html_shim {
inline std::string Std(const Str &s) { return std::string(str_cstr(&s), s.len); }
inline AccessibleNode FromC(const HtmlA11yNode &n) {
    AccessibleNode o;
    o.role = Std(n.role);
    o.name = Std(n.name);
    o.description = Std(n.description);
    o.disabled = n.disabled;
    o.checked = n.checked;
    o.children.reserve(n.children.len);
    for (size_t i = 0; i < n.children.len; i++) o.children.push_back(FromC(n.children.items[i]));
    return o;
}
}  // namespace html_shim
inline AccessibleNode BuildAccessibilityTree(const HtmlDoc &doc) {
    HtmlA11yNode n;
    html_build_accessibility_tree(&doc, &n);
    AccessibleNode o = html_shim::FromC(n);
    html_a11y_node_free(&n);
    return o;
}
inline void LoadHtmlMedia(HtmlDoc &doc, const std::string &base_dir) { html_load_media(&doc, sv_make(base_dir.data(), base_dir.size())); }
inline void LoadLocalHtmlResources(HtmlDoc &doc, const std::string &base_dir) {
    html_load_local_resources(&doc, sv_make(base_dir.data(), base_dir.size()));
}

struct HtmlFetchResult {
    int status = 0;            // HTTP status; 0 = transport failure
    std::string content_type;  // media type without parameters, lower-cased
    std::string url;           // final URL after redirects
    std::string body;
    std::string error;  // set when status == 0
};
using HtmlUrlFetcher = std::function<HtmlFetchResult(const std::string &url)>;
namespace html_shim {
inline HtmlUrlFetcher &FetcherSlot() {
    static HtmlUrlFetcher fetcher;
    return fetcher;
}
inline void FetchThunk(void *, StrView url, HtmlFetchResponse *out) {
    HtmlFetchResult r = FetcherSlot()(std::string(url.ptr ? url.ptr : "", url.len));
    out->status = r.status;
    str_set(&out->content_type, sv_make(r.content_type.data(), r.content_type.size()));
    str_set(&out->url, sv_make(r.url.data(), r.url.size()));
    str_set(&out->body, sv_make(r.body.data(), r.body.size()));
    str_set(&out->error, sv_make(r.error.data(), r.error.size()));
}
}  // namespace html_shim
inline void SetHtmlUrlFetcher(HtmlUrlFetcher fetcher) {
    html_shim::FetcherSlot() = std::move(fetcher);
    html_set_url_fetcher(html_shim::FetcherSlot() ? html_shim::FetchThunk : nullptr, nullptr);
}
// The installed hook, whichever language installed it (empty when none).
inline const HtmlUrlFetcher &GetHtmlUrlFetcher() {
    static const HtmlUrlFetcher none;
    static const HtmlUrlFetcher via_c = [](const std::string &url) {
        HtmlFetchResponse r;
        html_fetch_response_init(&r);
        html_fetch_url(sv_make(url.data(), url.size()), &r);
        HtmlFetchResult out;
        out.status = r.status;
        out.content_type.assign(r.content_type.ptr ? r.content_type.ptr : "", r.content_type.len);
        out.url.assign(r.url.ptr ? r.url.ptr : "", r.url.len);
        out.body.assign(r.body.ptr ? r.body.ptr : "", r.body.len);
        out.error.assign(r.error.ptr ? r.error.ptr : "", r.error.len);
        html_fetch_response_free(&r);
        return out;
    };
    if (html_shim::FetcherSlot()) return html_shim::FetcherSlot();
    return html_have_url_fetcher() ? via_c : none;
}
inline void LoadRemoteHtmlResources(HtmlDoc &doc, const std::string &base_url) {
    html_load_remote_resources(&doc, sv_make(base_url.data(), base_url.size()));
}
inline void AdvanceHtmlMediaClock(HtmlDoc &doc, double seconds) { html_advance_media_clock(&doc, seconds); }
inline bool IsHtmlPath(const std::string &path) { return html_is_path(sv_make(path.data(), path.size())); }
#endif

#endif
