#ifndef MEP_HTML_DOC_H
#define MEP_HTML_DOC_H

#include <stdbool.h>
#include <stddef.h>

#include "base/mem.h"
#include "base/str.h"
#include "base/umap.h"

// Deliberately raylib-free (same reasoning as office_doc.h/image_doc.h/
// pdf_doc.h): parsing and the DOM/computed-style model are pure CPU-side
// data structures, usable/testable without a GL context -- the layout pass
// (pure_c/ui_html_*.c) is the only place that turns a laid-out node tree
// into word-wrapped, positioned text (see its own comment on why word-wrap
// specifically isn't baked in here, mirroring OfficeDoc's paragraphs-not-lines split).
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
// The DOM is a live tree that scripts mutate and that the layout and
// paint pass (pure_c/ui_html_*.c), the editor and the exporters read and
// edit field by field, and a node's identity matters (scripts hold node
// pointers, layout stamps boxes onto them). Structs that own memory have C init/copy/free
// functions. A node owns its children and shadow root; detached nodes are
// owned by their document.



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

// Plain growable arrays (float / unsigned / unsigned char).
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
// JavaScript binding records commands here; ui_html_paint.c replays them into the
// page's raylib render pass.  Keeping it on the DOM node means a canvas has
// browser-like persistent pixels across layout frames instead of disappearing
// whenever the preview is redrawn.
typedef struct CanvasGradientStop {
    float offset /* default: 0.0f */;
    unsigned char r /* default: 0 */, g /* default: 0 */, b /* default: 0 */, a /* default: 255 */;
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
    bool present;
    bool radial;
    float x0, y0, r0, x1, y1, r1;
    CanvasGradientStopList stops;
} CanvasGradient;

typedef struct CanvasCommand {
    CanvasCommandKind kind;
    float x, y, w, h;
    unsigned char r, g, b, a;  // flat paint (globalAlpha already applied)
    CanvasGradient gradient;   // when present, overrides r/g/b (see CanvasGradientColorAt)
    float line_width;
    float font_size;  // FillText: canvas-space font size, 0 = renderer default
    // Path geometry, already transformed by the CTM current at record time.
    HtmlFloatList points;
    // FillPath: index triples into `points`, wound for raylib's DrawTriangle
    // (see SvgShape::triangles in svg_doc.h for the convention).
    HtmlUintList triangles;
    Str text;
    HtmlByteList pixels;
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
    bool set /* default: false */;
    bool auto_value /* default: false */;
    float value /* default: 0.0f */;
    CssUnit unit /* default: Unit::Px */;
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
// most non-inherited fields.
typedef struct HtmlBorderEdge {
    // Drawn: a style (solid, dashed...) and a nonzero width, the two
    // set apart by the longhands (border-style / border-width).
    bool present /* default: false */;
    bool styled /* default: false */;
    bool clear /* default: false */;  // color: transparent
    float width_px /* default: 1.0f */;
    unsigned char r /* default: 0 */, g /* default: 0 */, b /* default: 0 */;
} HtmlBorderEdge;

struct DomNode;

// Every property CSS could plausibly set, already resolved (inherited from
// the parent, then the UA default for this tag, then <style> block rules,
// then the inline style="" attribute, each layer only overriding what it
// actually specifies) -- html_compute_styles (below) is the only thing that
// produces one of these; nothing else in this file mutates `style` on a
// node after that pass. `display_none` aside, none of this says anything
// about *position* -- that's the word-wrap layout pass, driven by
// `block` (own line) vs inline (flows with surrounding text) and the
// heading/list bookkeeping below.
typedef struct ComputedStyle {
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
    // box laid out as a block inside (HtmlCollectInlineChild) --
    // side-by-side email columns, padded button links. Implies !block.
    bool inline_block;
    HtmlTableKind table_role;
    bool bold;
    bool italic;
    bool underline;
    bool strikethrough;
    bool monospace;  // <code>/<pre> -- purely cosmetic here (everything's monospace already), kept for a future proportional-font pass
    HtmlFamily font_family;
    HtmlAlign text_align;
    HtmlWs white_space;
    // `vertical-align` (or a cell's/row's `valign`), acted on only for
    // table cells (HtmlLayoutTable): Unset there means the row's, else
    // middle -- a browser's default. Does not inherit.
    HtmlVAlign vertical_align;
    // HTML's align="center"/"right" (on a cell, div, p...) also places the
    // block-level boxes inside, a narrower table above all -- what CSS
    // text-align does not (a browser's -webkit-center). Inherits with
    // text_align; any CSS text-align resets it.
    HtmlAlign block_align;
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
    // uses -- only the layout pass can turn it into actual pixels.
    // Percentage/other units aren't supported (silently ignored, matching
    // this file's own tolerance convention); neither field inherits (real
    // CSS doesn't either).
    bool has_max_width;
    float max_width_em;
    bool margin_h_auto;
    // CSS positioning. `position` and its offsets do not inherit (real CSS
    // doesn't either) -- they reset to the defaults here on every node. Only
    // Fixed/Sticky are acted on by the layout pass (pure_c/ui_html_*.c): the element is
    // pulled out of normal flow and painted pinned to the pane viewport at
    // (pos_left/pos_right, pos_top/pos_bottom) with its own `width`. `overflow`
    // (hidden/auto/scroll on any axis) sets overflow_clip so the layout clips
    // that box's content to its bounds -- what keeps a fixed sidebar's long
    // labels from spilling past its width, matching a browser's overflow.
    CssPositionKind position;
    CssLength pos_top, pos_right, pos_bottom, pos_left;
    bool overflow_clip;
    // `text-overflow: ellipsis` -- a clipped, non-wrapping box (typically a nav
    // label) whose text is too wide gets its tail replaced with an ellipsis
    // rather than hard-cut at the clip edge. Acted on for fixed-panel content by
    // LayoutFixedElement. Does not inherit (real CSS doesn't either).
    bool text_overflow_ellipsis;
    // CSS `transform` -- only the translate family is modelled
    // (translateX/translateY/translate(x,y)), which is what the off-canvas
    // sidebar idiom needs: translateX(-100%) slides a fixed panel off by its own
    // width, translateX(0) brings it back. Percentages resolve against the
    // element's own box at layout time, so they stay as CssLength. Other
    // functions (scale/rotate/...) are ignored. Applied to position:fixed
    // elements by LayoutFixedElement; does not inherit.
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
    Str content_before;
    Str content_after;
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
    // order, equal values keeping document order (HtmlLayoutBlock).
    int flex_order;
    // Flex alignment -- only the `center` value is modelled, and only
    // LayoutFixedElement acts on it (centering an icon button's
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
    CssTextTransform text_transform;
    // CSS multi-column (`columns: N` / `column-count: N`); 0 = normal flow.
    // The layout pass lays each child block out whole into the shortest column
    // (which is also what the site's break-inside:avoid asks for).
    int column_count;
    CssLength column_gap;  // unset = the CSS `normal` default (1em)
    bool border_collapse;  // table only: shared grid lines, not doubled per-cell edges
    // Block-level vertical spacing, in *lines* (not px -- the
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
    // it on the <ul>/<ol> applies to every <li> inside), so the layout
    // pass's marker code can read it straight off the <li>'s own cascaded style.
    // A common pattern for nav menus / any list styled as plain rows.
    bool list_marker_none;
    // The nearest enclosing <a href>'s own href value, inherited down to
    // every descendant the same way color/bold/etc. do -- lets the
    // word-splitting layout (which only ever sees a leaf text/img/etc.
    // node's own cascaded style, never walks back up to find an <a>
    // ancestor itself) stamp each laid-out run with the link it belongs
    // to, for the hint system's link-jump targets (HINT_SYSTEM.md). Empty
    // when not inside a link. A nested `<a>` (invalid HTML, but tolerated
    // like every other malformed-markup case this renderer sees) simply
    // overrides its ancestor's href for its own subtree, same as any other
    // cascaded property a descendant re-specifies.
    Str link_href;
    // The <a> element link_href came from (null when link_href is empty)
    // -- an identity key so the layout pass can group multiple runs belonging to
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

// A node's children, in order; the node owns them (an array of owned
// pointers). Pointers stay stable: only the array of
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
    DomType type;
    Str tag;   // lowercase; empty for Text nodes
    Str text;  // Text node content verbatim (whitespace-collapsed at layout time, not here -- see main.cpp)
    // In std::unordered_map order (base/umap.h): outerHTML serializes it.
    UMap attrs;
    DomNodeList children;
    // A host-owned shadow root.  It is intentionally separate from light DOM
    // children so DOM APIs retain both trees while layout renders the shadow
    // subtree when present.
    DomNode * shadow_root;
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
    Str form_value;
    bool form_checked;
    bool form_disabled;
    bool details_open;
    // Independent scroll offset (px) of a `position:fixed`/sticky panel whose
    // content overflows its box -- a scrollable sidebar. Lives on the node (not
    // the per-frame HtmlFixedLayer) so it survives relayout; driven by the wheel
    // when the pointer is over the panel (the layout pass records the panel
    // rects; ed_wheel_scroll_html routes the wheel here instead of the page).
    float fixed_scroll_y;
    // Laid-out border box in page-content coordinates, stamped by
    // HtmlLayoutBlock on every layout pass (for a node inside a fixed panel
    // these are the panel's local coordinates). What getBoundingClientRect
    // and scrollIntoView read; viewport-relative conversion subtracts
    // HtmlDoc::view_scroll_y.
    float layout_x, layout_y, layout_w, layout_h;
    // Animated translateX state for a fixed panel with `transition: transform`
    // (the off-canvas drawer): the CURRENT offset in px, advanced toward the
    // cascade's target each frame by LayoutFixedElement. On the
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
    Str media_error;
    Str media_source_path;  // resolved local path, "" for remote/none

    // Canvas's coordinate space is separate from its CSS layout size.  These
    // are initialized from width/height attributes (or the HTML defaults)
    // and the command list is populated by CanvasRenderingContext2D.
    int canvas_width;
    int canvas_height;
    CanvasCommandList canvas_commands;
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

// Where each <script> came from.
typedef struct HtmlScriptInfo {
    bool is_module;
    Str url;  // absolute URL of an external script; empty for an inline one
} HtmlScriptInfo;

typedef struct HtmlScriptInfoList {
    HtmlScriptInfo *items;
    size_t len, cap;
} HtmlScriptInfoList;

// html_compute_styles' collected-rule cache (html_doc.c-private).
typedef struct HtmlCssRuleCache HtmlCssRuleCache;

typedef struct HtmlDoc {
    DomNode * root;  // synthetic node wrapping the whole document; never null after a successful parse
    // html_parse turns \(..\) / $..$ spans into <math> (org/markdown exports
    // carry TeX that way). Off for content where a '$' is just a dollar --
    // an email's "$50 - $100 an hour".
    bool extract_math;
    // The hosting pane's live view state, synced every frame by the editor
    // (ed_sync_html_viewport_state): current scroll offset and viewport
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
    Str title;  // <title> text, "" if absent -- kept denormalized (not re-walked from the tree) since js_engine's document.title can rewrite it directly

    // Every <script> element's own text content, in document order, *not*
    // yet executed -- js_engine runs these once, after the DOM finishes
    // parsing, in one shared global scope (real multi-<script> pages rely
    // on exactly that: a later block seeing an earlier one's globals).
    // External <script src> is out of scope entirely (never populated).
    StrList scripts;
    // Parallel to `scripts`: what kind each one is and where it came from.
    // A classic script runs in document order in the shared global scope; a
    // module (<script type="module">) runs after them, in its own scope, with
    // `url` as the base its import specifiers resolve against. Shorter than
    // `scripts` (or empty) means "all classic, at the document's URL".
    HtmlScriptInfoList script_info;
    // Nodes made through document.createElement/createTextNode remain here
    // until insertion. This gives detached DOM wrappers stable ownership.
    DomNodeList detached_nodes;
    // Base directory for local subresources, assigned by session/resource
    // loading. Empty means page-side fetch has no local origin to resolve.
    Str resource_base_dir;
    // The document's own absolute URL when it came over the network
    // (http:// or https://) -- the base a relative href/src/fetch()
    // resolves against and the origin page-side requests are confined to.
    // Empty for a local file, where resource_base_dir plays that role.
    Str resource_base_url;
    // What window.location reports: resource_base_url for a network
    // document, a file:// URL for a local one. Set by the session before
    // scripts run; pushState/replaceState then move it in-interpreter.
    Str document_url;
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
// ARIA at every call site.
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
// and desktop `min-width` rules would all apply at once. editor_html.c calls it with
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

// One fetched network resource, as the page-facing layers need it.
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

#endif
