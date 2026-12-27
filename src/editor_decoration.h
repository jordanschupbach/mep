#ifndef MEP_EDITOR_DECORATION_H
#define MEP_EDITOR_DECORATION_H

#include "base/array.h"
#include "base/map.h"
#include "editor_theme.h"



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
typedef struct Decoration {
    int id;
    int row;
    // Highlight span [col_start, col_end); ignored if whole_line is set.
    int col_start;
    int col_end;
    bool whole_line;
    Str hl_group;  // empty = no highlight span
    // Draw a thin underline under [col_start, col_end) instead of
    // recoloring the span's text (NVIM_PARITY_PLAN.md Phase 21 gap: LSP
    // diagnostics want to mark the exact affected columns the way a
    // squiggly underline would, not tint the whole span/line). When set,
    // hl_group still supplies the underline's color but no longer swaps
    // the text's foreground -- ignored if whole_line is set or the span
    // is empty. Distinct from VTermCell::underline (src/vterm.h), which
    // is terminal-emulator cell state, not an editor decoration.
    bool underline;
    // Org emphasis (*bold*/\/italic\//+strike+, kBuiltinOrg): the editor's
    // single monospace font (g_font, pure_c/main.c) has no real bold/italic
    // face, so these are faked at draw time -- bold as a double-draw
    // offset by 1px, italic as an rlgl shear transform around the same
    // DrawTextEx call recoloring already uses, both drawn over
    // [col_start, col_end) the same way hl_group's own text-recolor
    // redraw is (see DrawPane, pure_c/ui_pane_3.c) -- ignored if whole_line is set
    // or the span is empty, same as underline. strikethrough is a plain
    // line through the span's vertical middle, the same primitive
    // underline already uses just at a different y, and the one style
    // here with a *real* (non-faked) equivalent already elsewhere in this
    // codebase -- see OfficeFontFor's own comment (pure_c/ui_pane_office.c) on why the
    // docx/office viewer draws it as an overlay line too rather than a
    // font variant.
    bool bold;
    bool italic;
    bool strikethrough;
    // Virtual text: inline (drawn before col_start, doesn't touch the
    // buffer) or overlay (drawn *instead of* [col_start, col_start+len)).
    Str virt_text;
    Str virt_text_hl;
    bool virt_overlay;
    // An overlay over nothing: with virt_overlay, `virt_text` is drawn
    // before col_start and the row's own text from there on moves right
    // by its width (col_end is ignored). What a prefix that must not cover
    // the text needs -- the file's line numbers down an include block
    // (ed_mepml_scan) -- where a plain virt_text paints over it.
    bool virt_insert;
    // Anchors virt_text to just past the *end of this row's own text*
    // (buf.lines[row].size()) instead of col_start -- for an annotation
    // that describes the whole line (e.g. a diagnostic message) rather
    // than concealing/replacing a specific span the way virt_overlay's
    // col_start-anchored text does. Without this, a line-describing
    // virt_text drawn at its diagnostic's own (usually mid-line) column
    // paints directly over whatever real buffer text follows it, with no
    // background cover -- confirmed exactly this bug report ("diagnostic
    // text shows up overtop of the text") before this field existed.
    bool virt_text_eol;
    Str sign;  // gutter glyph; empty = none. Multi-byte UTF-8 (a
                        // Nerd Font icon glyph) is valid here, not just a
                        // single ASCII char -- DrawUiText is
                        // what actually renders it.
    Str sign_hl;
    // Draws a small filled shape (sign_hl's own color) behind `sign` in
    // the gutter instead of just plain colored text -- a "badge" look,
    // so a signal reads as a marked-up symbol rather than as one more
    // character in the margin. `sign_shape` picks the outline here
    // ("triangle" for a hazard sign, a disc otherwise) instead of
    // replacing `sign` the way it does on its own; the diagnostics
    // renderer uses the pair to say a severity with a shape and a glyph
    // rather than with a color alone (mep.lsp_render_diagnostics).
    bool sign_badge;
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
    // bake; see ui_icon_codepoint_ranges, ui_text.c),
    // so asking for them by text would draw blanks -- rectangles get the
    // same look with no font coverage to depend on.
    Str sign_shape;
    int priority;
    // Colorizer swatch (Part III Phase 13): a literal RGB drawn as a small
    // filled square at col_start, bypassing the named-highlight-group
    // system entirely -- the whole point is showing the *exact* parsed
    // color, not its nearest theme role.
    bool has_swatch;
    ThemeColor swatch_color;
    // The colour itself behind [col_start, col_end), opaque, with the
    // text over it in black or white as reads better (ed_colorize:
    // a `#rrggbb`, `rgb()` or CSS colour name drawn in its own colour).
    bool has_bg_color;
    ThemeColor bg_color;
    // Literal RGB text-color override, bypassing the named hl_group lookup
    // entirely -- distinct from has_swatch/swatch_color (which draws a
    // small square *next to* col_start, not a text recolor). Used by
    // ed_enter_terminal_normal_mode to carry a snapshotted terminal
    // cell's actual ANSI color, which (256-color/truecolor especially)
    // doesn't map onto any of the theme's own named roles the way
    // hl_group's other consumers (syntax highlighting, diagnostics) do.
    bool has_fg_color;
    ThemeColor fg_color;
    // Pure concealment (mepml, ed_mepml_scan): together with
    // virt_overlay and an empty virt_text, hides [col_start, col_end)
    // outright -- DrawPane collapses the columns exactly as it does for a
    // replacement-text overlay, just with nothing drawn in their place.
    // This is what lets nested markup (`*~x~*`, `\color{red}{*x*}`) hide
    // each delimiter on its own while the text between keeps every
    // decoration of its own; one whole-span overlay carrying the inner
    // text as its replacement (org's way) can only carry one style.
    bool conceal;
    // Tints [col_start, col_end)'s background with hl_group's colour at a
    // low alpha, under the text (mepml's `=highlight=`).
    bool bg_fill;
    // A concealing overlay's replacement drawn at a different size and/or
    // face than the editor's own (mepml's >big< / <small> / \fs{} / \f{}):
    // DrawPane reserves ceil(codepoints * virt_scale) columns for it --
    // deterministic, so the scan can lay out table columns without font
    // metrics -- and draws the text bottom-aligned with the row's body
    // text at g_font_size * virt_scale, from `virt_family` ("" = the
    // editor face, "sans", "serif" or "mono" = the embedded Liberation
    // faces), squeezed horizontally if a proportional face runs wider
    // than its reserved columns. The row reserves headroom above it
    // (ed_row_top_pad_slots) when the text is taller than a line.
    float virt_scale;
    Str virt_family;
    // Vertical shift of such a run, in body ems (positive = up): mepml's
    // ^superscript^ and ,,subscript,, are small runs raised / lowered.
    float virt_raise;
} Decoration;


// A plain coloured span: what a highlighter gives each token of a document,
// hundreds of thousands in a large file. Kept apart from Decoration, which is
// some twenty times the size.
typedef struct HighlightSpan {
    int col_start, col_end;
    uint32_t group;  // in the list's `groups`
} HighlightSpan;

typedef struct HighlightRow {
    HighlightSpan *items;
    size_t len;
} HighlightRow;

typedef struct EditorSyntaxSpan {
    int col_start, col_end;
    StrView group;
} EditorSyntaxSpan;

// One namespace's decorations, in the order they were added. The first three
// fields are an ARRAY(Decoration); the rest answers "which are on these rows"
// without reading every (large) Decoration, and is made again on the first
// question after editor_decorations_get handed the list out to be changed.
typedef struct DecorationList {
    Decoration *items;
    size_t len, cap;
    bool indexed;
    bool ordered;  // rows never decrease along the list
    int *rows;     // each item's row, when they are not ordered
    // The document's highlighting by row, painted before `items` as if each
    // span were a Decoration of priority 0 with only a hl_group.
    HighlightRow *spans;
    size_t span_rows;
    StrList groups;
    uint64_t version;       // changes whenever the list may have
    uint64_t span_version;  // changes whenever the spans do; 0 = none set yet
} DecorationList;

void editor_decoration_init(Decoration *decoration);
void editor_decoration_free(Decoration *decoration);
void editor_decoration_copy(Decoration *decoration, const Decoration *source);
void editor_decoration_move(Decoration *decoration, Decoration *source);

DecorationList *editor_decorations_find(const IntMap *namespaces, int id);
/**
 * @brief Makes `spans` (row r's are [row_start[r], row_start[r + 1])) the list's whole content.
 * @return How many rows changed; the others are left as they are.
 */
int editor_decorations_set_spans(DecorationList *list, const EditorSyntaxSpan *spans, const uint32_t *row_start,
                                 size_t rows);
/** @brief `span` as a Decoration on `row`. Its hl_group is the list's own: do not free or keep it. */
Decoration editor_decorations_span(const DecorationList *list, int row, const HighlightSpan *span);
/** @brief The list, created when missing, to be changed now (a pointer kept across a query must not be written through). */
DecorationList *editor_decorations_get(IntMap *namespaces, int id);
DecorationList *editor_decorations_at(const IntMap *namespaces, size_t index);
/**
 * @brief The next decoration at or after index `from` whose row is in [first_row, end_row), or list->len.
 * Walking `for (i = next(list, 0, ..); i < list->len; i = next(list, i + 1, ..))` visits them in list order.
 */
size_t editor_decorations_next_in_rows(DecorationList *list, size_t from, int first_row, int end_row);
void editor_decorations_remove(IntMap *namespaces, int id);
void editor_decorations_free(IntMap *namespaces);
void editor_decorations_copy(IntMap *target, const IntMap *source);
void editor_decorations_shift(IntMap *namespaces, int at_row, int count, int line_count);

#endif
