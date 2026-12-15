#ifndef MEP_EDITOR_DECORATION_H
#define MEP_EDITOR_DECORATION_H

#include "base/array.h"
#include "base/map.h"
#include "editor_theme.h"

#ifdef __cplusplus
#include "base/cxx_fields.h"
#define MEP_DECO_FIELD(cxx, c) cxx
#else
#define MEP_DECO_FIELD(cxx, c) c
#endif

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
#ifdef __cplusplus
    Decoration();
    ~Decoration();
    Decoration(const Decoration &other);
    Decoration &operator=(const Decoration &other);
    Decoration(Decoration &&other) noexcept;
    Decoration &operator=(Decoration &&other) noexcept;
#endif
    int id;
    int row;
    // Highlight span [col_start, col_end); ignored if whole_line is set.
    int col_start;
    int col_end;
    bool whole_line;
    MEP_DECO_FIELD(mep_cxx::StrField, Str) hl_group;  // empty = no highlight span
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
    bool bold;
    bool italic;
    bool strikethrough;
    // Virtual text: inline (drawn before col_start, doesn't touch the
    // buffer) or overlay (drawn *instead of* [col_start, col_start+len)).
    MEP_DECO_FIELD(mep_cxx::StrField, Str) virt_text;
    MEP_DECO_FIELD(mep_cxx::StrField, Str) virt_text_hl;
    bool virt_overlay;
    // An overlay over nothing: with virt_overlay, `virt_text` is drawn
    // before col_start and the row's own text from there on moves right
    // by its width (col_end is ignored). What a prefix that must not cover
    // the text needs -- the file's line numbers down an include block
    // (Editor::MepmlScan) -- where a plain virt_text paints over it.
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
    MEP_DECO_FIELD(mep_cxx::StrField, Str) sign;  // gutter glyph; empty = none. Multi-byte UTF-8 (a
                        // Nerd Font icon glyph) is valid here, not just a
                        // single ASCII char -- main.cpp's DrawUiText is
                        // what actually renders it.
    MEP_DECO_FIELD(mep_cxx::StrField, Str) sign_hl;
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
    // bake; see kIconCodepointRanges/kSymbolCodepointRanges, main.cpp),
    // so asking for them by text would draw blanks -- rectangles get the
    // same look with no font coverage to depend on.
    MEP_DECO_FIELD(mep_cxx::StrField, Str) sign_shape;
    int priority;
    // Colorizer swatch (Part III Phase 13): a literal RGB drawn as a small
    // filled square at col_start, bypassing the named-highlight-group
    // system entirely -- the whole point is showing the *exact* parsed
    // color, not its nearest theme role.
    bool has_swatch;
    ThemeColor swatch_color;
    // The colour itself behind [col_start, col_end), opaque, with the
    // text over it in black or white as reads better (Editor::Colorize:
    // a `#rrggbb`, `rgb()` or CSS colour name drawn in its own colour).
    bool has_bg_color;
    ThemeColor bg_color;
    // Literal RGB text-color override, bypassing the named hl_group lookup
    // entirely -- distinct from has_swatch/swatch_color (which draws a
    // small square *next to* col_start, not a text recolor). Used by
    // Editor::EnterTerminalNormalMode to carry a snapshotted terminal
    // cell's actual ANSI color, which (256-color/truecolor especially)
    // doesn't map onto any of the theme's own named roles the way
    // hl_group's other consumers (syntax highlighting, diagnostics) do.
    bool has_fg_color;
    ThemeColor fg_color;
    // Pure concealment (mepml, Editor::MepmlScan): together with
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
    // (Editor::RowTopPadSlots) when the text is taller than a line.
    float virt_scale;
    MEP_DECO_FIELD(mep_cxx::StrField, Str) virt_family;
    // Vertical shift of such a run, in body ems (positive = up): mepml's
    // ^superscript^ and ,,subscript,, are small runs raised / lowered.
    float virt_raise;
} Decoration;

#undef MEP_DECO_FIELD

typedef ARRAY(Decoration) DecorationList;

#ifdef __cplusplus
extern "C" {
#endif

void editor_decoration_init(Decoration *decoration);
void editor_decoration_free(Decoration *decoration);
void editor_decoration_copy(Decoration *decoration, const Decoration *source);
void editor_decoration_move(Decoration *decoration, Decoration *source);

DecorationList *editor_decorations_find(const IntMap *namespaces, int id);
DecorationList *editor_decorations_get(IntMap *namespaces, int id);
DecorationList *editor_decorations_at(const IntMap *namespaces, size_t index);
void editor_decorations_remove(IntMap *namespaces, int id);
void editor_decorations_free(IntMap *namespaces);
void editor_decorations_copy(IntMap *target, const IntMap *source);
void editor_decorations_shift(IntMap *namespaces, int at_row, int count, int line_count);

#ifdef __cplusplus
}

inline Decoration::Decoration() { editor_decoration_init(this); }
inline Decoration::~Decoration() { editor_decoration_free(this); }
inline Decoration::Decoration(const Decoration &other) : Decoration() { editor_decoration_copy(this, &other); }
inline Decoration &Decoration::operator=(const Decoration &other) {
    editor_decoration_copy(this, &other);
    return *this;
}
inline Decoration::Decoration(Decoration &&other) noexcept : Decoration() { editor_decoration_move(this, &other); }
inline Decoration &Decoration::operator=(Decoration &&other) noexcept {
    editor_decoration_move(this, &other);
    return *this;
}

using DecorationRows = mep_cxx::ListField<Decoration>;
static_assert(sizeof(DecorationRows) == sizeof(DecorationList));

struct DecorationNamespaces {
    IntMap map;
    size_t size() const { return intmap_len(&map); }
    const DecorationRows *find(int id) const {
        return reinterpret_cast<const DecorationRows *>(editor_decorations_find(&map, id));
    }
    const DecorationRows &at_index(size_t i) const {
        return *reinterpret_cast<const DecorationRows *>(editor_decorations_at(&map, i));
    }
    DecorationRows &operator[](int id) {
        return *reinterpret_cast<DecorationRows *>(editor_decorations_get(&map, id));
    }
    size_t count(int id) const { return find(id) ? 1u : 0u; }
    void erase(int id) { editor_decorations_remove(&map, id); }
};
static_assert(sizeof(DecorationNamespaces) == sizeof(IntMap));
#endif

#endif
