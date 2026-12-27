// The mepml scan (editor_mepml.h): a parsed document turned into the
// current buffer's decorations and the registries DrawPane reads --
// headings, captions and alt texts, generated lists, links, images,
// tables laid out on a grid (wrapped when wider than the pane), block
// cards, fold summaries, conceal runs. Everything the document says is
// the parser's (mepml_doc.h); how each part looks is the style sheets'
// (editor_mepml_current_styles). Editor state the scan reads or fills
// outside this file -- the runs, the presentation, the link and
// wrapped-row registries -- goes through the host calls
// (pure_c/editor_mepml_impl.c).

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/str.h"
#include "editor_buffer_core.h"
#include "editor_decoration.h"
#include "editor_mepml.h"
#include "editor_mepml_present.h"
#include "editor_mepml_runs.h"
#include "editor_mepml_render.h"
#include "editor_org_cards.h"
#include "editor_org_render.h"
#include "editor_state.h"
#include "org_doc.h"

// --- The current buffer's link and laid-out-row registries ---

static void mscan_links_clear(EditorState *editor) { editor_org_link_spans_clear(editor_mepml_host_buffer(editor)); }

static void mscan_link_add(EditorState *editor, int row, int col_start, int col_end, StrView target, StrView display,
                           bool bracketed) {
    OrgDocLinkSpan *sp = editor_org_link_span_add(editor_mepml_host_buffer(editor), row);
    sp->col_start = col_start;
    sp->col_end = col_end;
    str_set(&sp->target, target);
    str_set(&sp->display, display);
    sp->bracketed = bracketed;
}

static void mscan_wrap_rows_clear(EditorState *editor) { editor_org_table_wrap_rows_clear(editor_mepml_host_buffer(editor)); }

static void mscan_wrap_row_erase(EditorState *editor, int row) {
    editor_org_row_map_remove(&editor_mepml_host_buffer(editor)->org_table_wrap_rows, row, org_table_wrap_row_entry_free);
}

// Sets row `row`'s layout (for its current text).
static void mscan_wrap_row_set(EditorState *editor, int row, const EditorMepmlWrapRow *w) {
    BufferCore *buf = editor_mepml_host_buffer(editor);
    OrgTableWrapRow entry;
    org_table_wrap_row_init(&entry);
    array_reserve(&entry.lines, w->lines.len);
    for (size_t i = 0; i < w->lines.len; i++) {
        OrgDocTableWrapLine *l = &entry.lines.items[entry.lines.len++];
        org_table_wrap_line_init(l);
        str_set(&l->text, str_view(&w->lines.items[i]));
    }
    entry.indent = w->indent;
    entry.width = w->width;
    for (size_t i = 0; i < w->ncaret; i++) array_push(&entry.caret, w->caret[i]);
    array_reserve(&entry.runs, w->runs.len);
    for (size_t i = 0; i < w->runs.len; i++) {
        const EditorMepmlWrapRun *c = &w->runs.items[i];
        OrgDocTableWrapRun *r = &entry.runs.items[entry.runs.len++];
        org_table_wrap_run_init(r);
        r->src_start = c->src_start;
        r->src_end = c->src_end;
        r->line = c->line;
        r->col_start = c->col_start;
        r->col_end = c->col_end;
        r->verbatim = c->verbatim;
        str_set(&r->math, str_view(&c->math));
        r->math_height = c->math_height;
        r->math_baseline = c->math_baseline;
    }
    entry.hashed = true;
    entry.text_hash = editor_org_table_wrap_hash(str_view(&buf->lines.items[row]));
    editor_org_table_wrap_row_set(buf, row, &entry);
}

static bool mscan_wrap_rows_hashed(const EditorState *editor) {
    const IntMap *rows = &editor_mepml_host_current_core(editor)->org_table_wrap_rows;
    for (size_t i = 0; i < rows->core.len; i++)
        if (((const OrgTableWrapRowEntry *)intmap_value_at(rows, i))->value.hashed) return true;
    return false;
}

bool editor_mepml_link_at(const EditorState *editor, int row, int col, Str *target) {
    const OrgDocLinkSpanArray *spans = editor_org_link_spans_at(editor_mepml_host_current_core(editor), row);
    for (size_t i = 0; spans && i < spans->len; i++) {
        if (col >= spans->items[i].col_start && col < spans->items[i].col_end) {
            str_set(target, str_view(&spans->items[i].target));
            return true;
        }
    }
    return false;
}

// The largest a scaled run is drawn inside a table cell (a grid's band is one line tall).
#define MSCAN_TABLE_MAX_SCALE 1.25f

// --- Small helpers ------------------------------------------------------------------

// Sets of ints (IntMap of bool), keyed by skey() or by a (row, col) pair.
static void mscan_set_init(IntMap *m) { intmap_init(m, sizeof(bool)); }
static uint64_t mscan_key(int v) { return (uint64_t)(int64_t)v; }
static uint64_t mscan_pair(int a, int b) { return ((uint64_t)(uint32_t)a << 32) | (uint64_t)(uint32_t)b; }
static void mscan_set_add(IntMap *m, uint64_t k) { *(bool *)intmap_put(m, k, NULL) = true; }
static bool mscan_set_has(const IntMap *m, uint64_t k) { return intmap_len(m) > 0 && intmap_get(m, k) != NULL; }

static StrView mscan_line(const BufferCore *buf, int row) { return str_view(&buf->lines.items[row]); }

static int mscan_codepoints(StrView s) {
    int n = 0;
    for (size_t i = 0; i < s.len; i++)
        if (((unsigned char)s.ptr[i] & 0xC0) != 0x80) ++n;
    return n;
}

// s.substr(a, b - a) with the bounds kept inside s.
static StrView mscan_sub(StrView s, int a, int b) {
    if (a < 0) a = 0;
    if ((size_t)a > s.len) a = (int)s.len;
    if (b < a) b = a;
    if ((size_t)b > s.len) b = (int)s.len;
    return sv_make(s.ptr + a, (size_t)(b - a));
}

static float mscan_clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static int mscan_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int mscan_max(int a, int b) { return a > b ? a : b; }
static int mscan_min(int a, int b) { return a < b ? a : b; }

// Columns DrawPane reserves for a run drawn at `scale` (Decoration::virt_scale).
static int mscan_styled_cols(int codepoints, float scale) {
    const int c = (int)ceilf((float)codepoints * scale - 1e-3f);
    return c > 1 ? c : 1;
}

static bool mscan_is_blank(char c) { return c == ' ' || c == '\t'; }

// The first byte at or after `from` that is not a space or tab, or s.len.
static size_t mscan_skip_blank(StrView s, size_t from) {
    while (from < s.len && mscan_is_blank(s.ptr[from])) ++from;
    return from;
}

static bool mscan_has_ink_after(StrView s, int col) {
    return mscan_skip_blank(s, col < 0 ? 0 : (size_t)col) < s.len;
}

static void mscan_repeat(Str *out, const char *glyph, int n) {
    for (int i = 0; i < n; ++i) str_append_cstr(out, glyph);
}

static void mscan_spaces(Str *out, int n) {
    for (int i = 0; i < n; ++i) str_push(out, ' ');
}

static const MepmlComputed *mscan_plain_style(void) {
    static MepmlComputed plain;
    static bool made = false;
    if (!made) {
        mepml_computed_init(&plain);
        made = true;
    }
    return &plain;
}

static int mscan_block_node(const EditorMepmlParse *e, size_t bi) {
    return bi < e->block_nodes.len ? e->block_nodes.items[bi] : -1;
}

// The rendered style of node `node` of entry `e`, or NULL.
static const MepmlComputed *mscan_rendered(const EditorMepmlParse *e, int node) {
    return node >= 0 && (size_t)node < e->styles_rendered.len ? &e->styles_rendered.items[node] : NULL;
}

static void mscan_hl(const MepmlColor *c, Str *out) { editor_mepml_style_hl(c, out); }

// A style's colour as a highlight group, or `fallback`.
static void mscan_hl_or(const MepmlComputed *st, const char *fallback, Str *out) {
    if (st->has_color) mscan_hl(&st->color, out);
    else str_set(out, sv_from_cstr(fallback));
}

// A decoration on `row` over [cs, ce) and nothing else.
static Decoration mscan_deco(int row, int cs, int ce) {
    Decoration d;
    editor_decoration_init(&d);
    d.row = row;
    d.col_start = cs;
    d.col_end = ce;
    return d;
}

// What a span occupies once concealed -- the same arithmetic DrawPane's
// collapse does: hidden markup is 0, a replacement its own codepoints, a
// scaled run mscan_styled_cols(). `max_scale` caps runs the way table cells
// do. `st` is the span's computed style.
static int mscan_concealed_width(const MepmlSpan *sp, StrView line, float max_scale, const MepmlComputed *st) {
    const int cp = mscan_codepoints(mscan_sub(line, sp->col_start, sp->col_end));
    if (sp->markup) return mscan_codepoints(str_view(&sp->replace));
    float k = mscan_clampf(st->font_size, 0.5f, 3.0f);
    if (max_scale < k) k = max_scale;
    if ((k != 1.0f || st->font_family.len > 0) && !(sp->style & (MEPML_STYLE_MATH | MEPML_STYLE_COMMENT)))
        return mscan_styled_cols(cp, k);
    return cp;
}

// Where a span on a table row sits among the row's spans (by_line).
typedef struct MscanRowSpans {
    IntMap index;  // row -> slot in `lists`
    struct {
        MepmlInts *items;
        size_t len, cap;
    } lists;
} MscanRowSpans;

static void mscan_row_spans_free(MscanRowSpans *r) {
    for (size_t i = 0; i < r->lists.len; i++) free(r->lists.items[i].items);
    array_free(&r->lists);
    intmap_free(&r->index);
}

static const MepmlInts *mscan_row_spans_get(const MscanRowSpans *r, int row) {
    if (intmap_len(&r->index) == 0) return NULL;
    const size_t *slot = intmap_get(&r->index, mscan_key(row));
    return slot ? &r->lists.items[*slot] : NULL;
}

static void mscan_row_spans_add(MscanRowSpans *r, int row, int span) {
    bool added = false;
    size_t *slot = intmap_put(&r->index, mscan_key(row), &added);
    if (added) {
        *slot = r->lists.len;
        MepmlInts empty = {NULL, 0, 0};
        array_push(&r->lists, empty);
    }
    array_push(&r->lists.items[*slot], span);
}

// The table grids and block cards of buffer `buffer_id`, created on ask.
static OrgTableGridList *mscan_grids(EditorState *editor, int buffer_id, bool create) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    if (!s->table_grids.core.value_size) intmap_init(&s->table_grids, sizeof(OrgTableGridList *));
    OrgTableGridList **slot = intmap_get(&s->table_grids, mscan_key(buffer_id));
    if (slot || !create) return slot ? *slot : NULL;
    slot = intmap_put(&s->table_grids, mscan_key(buffer_id), NULL);
    *slot = xcalloc(1, sizeof **slot);
    return *slot;
}

static OrgBlockCardList *mscan_cards(EditorState *editor, int buffer_id, bool create) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    if (!s->block_cards.core.value_size) intmap_init(&s->block_cards, sizeof(OrgBlockCardList *));
    OrgBlockCardList **slot = intmap_get(&s->block_cards, mscan_key(buffer_id));
    if (slot || !create) return slot ? *slot : NULL;
    slot = intmap_put(&s->block_cards, mscan_key(buffer_id), NULL);
    *slot = xcalloc(1, sizeof **slot);
    return *slot;
}

// Drops buffer `buffer_id`'s grids and cards (none, rather than empty).
static void mscan_layout_erase(EditorState *editor, int buffer_id) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    OrgTableGridList *g = NULL;
    if (s->table_grids.core.value_size && intmap_remove(&s->table_grids, mscan_key(buffer_id), &g)) {
        org_table_grid_list_free(g);
        free(g);
    }
    OrgBlockCardList *c = NULL;
    if (s->block_cards.core.value_size && intmap_remove(&s->block_cards, mscan_key(buffer_id), &c)) {
        org_block_cards_free(c);
        free(c);
    }
}

const OrgTableGridList *editor_mepml_table_grids(const EditorState *editor, int buffer_id) {
    const EditorMepmlStyles *s = editor->mepml_styles_;
    if (!s || !s->table_grids.core.value_size) return NULL;
    OrgTableGridList **slot = intmap_get(&s->table_grids, mscan_key(buffer_id));
    return slot ? *slot : NULL;
}

const OrgBlockCardList *editor_mepml_block_cards(const EditorState *editor, int buffer_id) {
    const EditorMepmlStyles *s = editor->mepml_styles_;
    if (!s || !s->block_cards.core.value_size) return NULL;
    OrgBlockCardList **slot = intmap_get(&s->block_cards, mscan_key(buffer_id));
    return slot ? *slot : NULL;
}

void editor_mepml_layout_free(EditorMepmlStyles *s) {
    for (size_t i = 0; s->table_grids.core.value_size && i < intmap_len(&s->table_grids); i++) {
        OrgTableGridList *g = *(OrgTableGridList **)intmap_value_at(&s->table_grids, i);
        org_table_grid_list_free(g);
        free(g);
    }
    if (s->table_grids.core.value_size) intmap_free(&s->table_grids);
    for (size_t i = 0; s->block_cards.core.value_size && i < intmap_len(&s->block_cards); i++) {
        OrgBlockCardList *c = *(OrgBlockCardList **)intmap_value_at(&s->block_cards, i);
        org_block_cards_free(c);
        free(c);
    }
    if (s->block_cards.core.value_size) intmap_free(&s->block_cards);
}

void editor_mepml_run_refs_free(EditorMepmlRunRefs *refs) {
    for (size_t i = 0; i < refs->len; i++) str_free(&refs->items[i].code);
    array_free(refs);
}

// Builds the current buffer's cards into its storage (MepmlBuildCards).
static void mscan_build_cards(EditorState *editor, int buffer_id) {
    const EditorMepmlParse *e = editor_mepml_current_spans(editor, true);
    OrgBlockCardList list = {NULL, 0, 0};
    editor_mepml_build_cards(editor, &e->doc, &list);
    OrgBlockCardList *cards = mscan_cards(editor, buffer_id, true);
    org_block_cards_free(cards);
    *cards = list;
}

// Widens the current buffer's cards to its tables (MepmlFitCards).
static void mscan_fit_cards(EditorState *editor, BufferCore *buf, int buffer_id) {
    OrgBlockCardList *cards = mscan_cards(editor, buffer_id, false);
    if (!cards) return;
    const OrgTableGridList *grids = mscan_grids(editor, buffer_id, false);
    editor_mepml_fit_cards(buf, cards->items, cards->len, grids ? grids->items : NULL, grids ? grids->len : 0);
}

// --- Styled generated lines ------------------------------------------------------------

void editor_mepml_style_rendered(EditorState *editor, MepmlRenderedLines *lines, int node, const MepmlElement *under,
                                 bool titled) {
    const EditorMepmlParse *c = editor_mepml_current_spans(editor, true);
    if (node < 0 || (size_t)node >= c->paths.nodes.len) return;
    MepmlElement own;
    mepml_element_init(&own);
    mepml_element_copy(&own, &c->paths.nodes.items[node].element);
    for (size_t li = 0; li < lines->len; ++li) {
        MepmlRenderedLine *line = &lines->items[li];
        for (size_t si = 0; si < line->spans.len; ++si) {
            MepmlRenderedSpan *sp = &line->spans.items[si];
            // What the span is, from what its flags say of it.
            MepmlElement chain[10];
            size_t n = 0;
            if (under) {
                mepml_element_init(&chain[n]);
                mepml_element_copy(&chain[n++], under);
            }
            if (titled && li == 0) {
                mepml_element_part(&own, SV_LIT("title"), &chain[n++]);
            } else if (sp->style & MEPML_STYLE_HEADING) {
                Str level = STR_INIT;
                str_appendf(&level, "%d", sp->heading_level);
                mepml_element_make_attr(&chain[n++], SV_LIT("heading"), SV_LIT("level"), str_view(&level));
                str_free(&level);
            } else if (under && (sp->style & MEPML_STYLE_DIRECTIVE)) {
                mepml_element_part(under, SV_LIT("label"), &chain[n++]);  // "Figure 1:"
            } else {
                static const struct {
                    uint32_t flag;
                    const char *name;
                } kKinds[] = {{MEPML_STYLE_COMMENT, "comment"}, {MEPML_STYLE_BOLD, "bold"},     {MEPML_STYLE_ITALIC, "italic"},
                              {MEPML_STYLE_MONO, "mono"},       {MEPML_STYLE_VERBATIM, "verbatim"}, {MEPML_STYLE_MATH, "math"},
                              {MEPML_STYLE_LINK, "link"},       {MEPML_STYLE_CITE, "cite"}};
                for (size_t k = 0; k < sizeof kKinds / sizeof kKinds[0]; k++)
                    if (sp->style & kKinds[k].flag) mepml_element_make(&chain[n++], sv_from_cstr(kKinds[k].name));
            }
            const MepmlComputed *st = editor_mepml_chain_style(editor, node, chain, n);
            for (size_t k = 0; k < n; k++) mepml_element_free(&chain[k]);
            if (st->has_color) mscan_hl(&st->color, &sp->hl);
            else str_set(&sp->hl, SV_LIT("Normal"));
            sp->style = (sp->style & ~(uint32_t)(MEPML_STYLE_BOLD | MEPML_STYLE_ITALIC)) | (st->bold ? MEPML_STYLE_BOLD : 0u) |
                        (st->italic ? MEPML_STYLE_ITALIC : 0u);
        }
    }
    mepml_element_free(&own);
}

// --- Tables ---------------------------------------------------------------------------

// A row's cells, split exactly as the parser splits them, and which of its
// outer pipes it has: a GitHub-flavoured Markdown row may leave either out
// (`a | b`), and the layout then draws the missing one.
typedef struct MscanShape {
    MepmlIntPairs cells;  // [begin, end) byte ranges
    bool lead, trail;
    int first;  // byte column of the leading pipe, or of the first cell
} MscanShape;

static void mscan_shape_of(StrView line, MscanShape *r) {
    memset(r, 0, sizeof *r);
    mepml_table_cells(line, &r->cells);
    if (r->cells.len == 0) return;
    const int b0 = r->cells.items[0].first, e1 = r->cells.items[r->cells.len - 1].second;
    r->lead = b0 > 0 && line.ptr[b0 - 1] == '|';
    r->trail = e1 < (int)line.len && line.ptr[e1] == '|';
    r->first = r->lead ? b0 - 1 : b0;
}

// An inline formula on a table row as drawn: its render's own columns.
typedef struct MscanMathRun {
    int col_start, col_end, cols;
    const OrgLatexInlineSpan *span;
} MscanMathRun;
typedef ARRAY(MscanMathRun) MscanMathRuns;

// Measured as if the cursor were elsewhere (its row's maths at their
// render's width too), so the grid doesn't shift as it moves.
static void mscan_math_runs(const EditorState *editor, const BufferCore *buf, int row, MscanMathRuns *out) {
    out->len = 0;
    if (!editor->org_latex_visible_) return;
    const OrgLatexInlineRowEntry *e = editor_org_row_map_get(&buf->org_latex_inline, row);
    if (!e) return;
    for (size_t i = 0; i < e->value.len; i++) {
        const OrgLatexInlineSpan *sp = &e->value.items[i];
        if (sp->col_end <= sp->col_start) continue;
        // A fragment's continuation row draws nothing (its render is on the row it starts on).
        const int cols = sp->path.len == 0 ? 0 : editor_org_latex_inline_draw_cols(editor, str_view(&sp->path));
        if (cols >= 0) {
            MscanMathRun m = {sp->col_start, sp->col_end, cols, sp};
            array_push(out, m);
        }
    }
}

static bool mscan_in_math(const MscanMathRuns *maths, int a, int b) {
    for (size_t i = 0; i < maths->len; i++)
        if (a >= maths->items[i].col_start && b <= maths->items[i].col_end) return true;
    return false;
}

typedef struct MscanCell {
    int ws_start, cs, ce, ws_end;  // segment [ws_start, ws_end), content [cs, ce)
    int width;
    Str image;  // a picture cell's resolved path (`\image(...)`)
} MscanCell;
typedef ARRAY(MscanCell) MscanCells;

static void mscan_cells_free(MscanCells *c) {
    for (size_t i = 0; i < c->len; i++) str_free(&c->items[i].image);
    array_free(c);
}

// The (row, col_start) -> what the scan drew there, built on first ask.
typedef struct MscanShown {
    bool built;
    IntMap text;  // Str by mscan_pair(row, col)
} MscanShown;

static const Str *mscan_shown_for(MscanShown *shown, const BufferCore *buf, int ns, const IntMap *table_rows,
                                  const MepmlSpan *sp) {
    if (!shown->built) {
        shown->built = true;
        const DecorationList *ds = editor_decorations_find(&buf->decorations, ns);
        for (size_t i = 0; ds && i < ds->len; i++) {
            const Decoration *d = &ds->items[i];
            if (!d->virt_overlay || d->col_end <= d->col_start || !mscan_set_has(table_rows, mscan_key(d->row))) continue;
            bool added = false;
            Str *t = intmap_put(&shown->text, mscan_pair(d->row, d->col_start), &added);
            if (added) str_init(t);
            str_set(t, str_view(&d->virt_text));
        }
    }
    if (intmap_len(&shown->text) == 0) return NULL;
    return intmap_get(&shown->text, mscan_pair(sp->line, sp->col_start));
}

static void mscan_shown_free(MscanShown *shown) {
    for (size_t i = 0; i < intmap_len(&shown->text); i++) str_free(intmap_value_at(&shown->text, i));
    intmap_free(&shown->text);
}

// Where a formula's render sits against the prose's line (pixels from the
// line's top to the render's), for its baseline to sit on the text's
// (ed_inline_math_top_offset).
static float mscan_inline_math_top(const EditorState *editor, int height, float baseline) {
    const double lh = editor->render_line_height_;
    if (baseline < 0.0f) return (float)((lh - (double)height) / 2.0);
    // The prose's baseline: g_font is baked so its ascent-to-descent span
    // is the font size, and JetBrains Mono's ascent is 1020 of those 1320
    // units; the line's 6px of leading sit under the text.
    const double kTextAscentEm = 1020.0 / 1320.0;
    const double text_baseline = kTextAscentEm * (lh - 6.0);
    return (float)(text_baseline - (double)baseline);
}

// Everything one table's layout reads (editor_mepml_table_layout's per-table state).
typedef struct MscanTable {
    EditorState *editor;
    BufferCore *buf;
    int ns, n;
    const MepmlBlock *b;
    const MepmlSpans *spans;
    const MscanRowSpans *by_line;
    const IntMap *rows;         // rows laid out (not the cursor's)
    const IntMap *edge_markup;  // (row, col_start) of markup on a GFM row's open edge
    const IntMap *table_rows;
    MscanShown *shown;
    int body_end;
    MscanShape *shapes;  // by row - b->line_start, through body_end
    bool *shaped;
    MscanCells *cells;   // likewise
    bool *celled;        // rows with cells
    MepmlInts widths;
    int table_indent;
    bool wrapped;
} MscanTable;

static const MscanShape *mscan_table_shape(const MscanTable *t, int row) {
    static const MscanShape kNoShape;
    const int i = row - t->b->line_start;
    return i >= 0 && row <= t->body_end && t->shaped[i] ? &t->shapes[i] : &kNoShape;
}

static const MscanCells *mscan_table_cells(const MscanTable *t, int row) {
    static const MscanCells kNoCells;
    const int i = row - t->b->line_start;
    return i >= 0 && row <= t->body_end ? &t->cells[i] : &kNoCells;
}

// (A row of the wrapped table that is drawn from that layout.)
static bool mscan_table_wraps(const MscanTable *t, int row) {
    if (!t->wrapped || row == t->b->separator_line) return false;
    const int i = row - t->b->line_start;
    return i >= 0 && row <= t->body_end && t->shaped[i] && t->shapes[i].cells.len > 0;
}

static MepmlAlign mscan_align_of(const MepmlBlock *b, size_t k) {
    return k < b->aligns.len ? b->aligns.items[k] : MEPML_ALIGN_DEFAULT;
}

static void mscan_table_add(const MscanTable *t, Decoration *d) {
    if (d->row < 0 || d->row >= t->n || d->col_end <= d->col_start) {
        editor_decoration_free(d);
        return;
    }
    editor_buffer_add_decoration(t->buf, t->ns, d);
    editor_decoration_free(d);
}

// A piece of a wrapped cell's drawn text: bytes [sa, sb) of the row drawn
// as bytes [da, db) of the cell's text.
typedef struct MscanPiece {
    int sa, sb, da, db;
    bool verbatim;
    const OrgLatexInlineSpan *math;
} MscanPiece;
// A word as the wrap placed it: from byte `d` of the drawn text, at byte
// `out` of its line.
typedef struct MscanChunk {
    int d, len, line, out;
} MscanChunk;
typedef struct MscanCellLayout {
    ARRAY(MscanPiece) pieces;
    StrList lines;
    ARRAY(MscanChunk) chunks;
} MscanCellLayout;
typedef struct MscanItem {
    int a, b;
    Str text;
    const OrgLatexInlineSpan *math;
} MscanItem;

// Stands in a cell's text for one column of a formula's render while it is
// wrapped (not a space: the columns stay together), and is drawn blank.
#define MSCAN_MATH_BLANK '\x01'

static OrgTableWrapPos mscan_shown_at(const StrList *lines, int ln, int byte) {
    StrView t = str_view(&lines->items[ln]);
    size_t upto = byte < 0 ? 0 : (size_t)byte;
    if (upto > t.len) upto = t.len;
    OrgTableWrapPos p;
    p.line = ln;
    p.col = mscan_codepoints(sv_make(t.ptr, upto));
    return p;
}

static void mscan_put_piece(MscanCellLayout *cell, Str *drawn, int sa, int sb, StrView text, bool verbatim,
                            const OrgLatexInlineSpan *math) {
    if (sb <= sa) return;
    MscanPiece pc = {sa, sb, (int)drawn->len, (int)(drawn->len + text.len), verbatim, math};
    array_push(&cell->pieces, pc);
    str_append(drawn, text);
}

// One row of a table laid out wrapped: each cell's text as it is drawn
// (`concealed`: markup stood down to what the scan shows in its place, a
// formula to its render; otherwise the source as typed), wrapped to its
// column, the cells side by side. The row's decorations are not redone for
// it: the runs say which bytes of the row each drawn run is, and DrawPane
// colours the layout from them.
static void mscan_wrap_row(MscanTable *t, int row, bool concealed) {
    EditorState *editor = t->editor;
    const BufferCore *buf = t->buf;
    const StrView line = mscan_line(buf, row);
    const MscanShape *shape = mscan_table_shape(t, row);
    const MscanCells *cs = mscan_table_cells(t, row);
    const size_t ncols = t->widths.len;
    const int *widths = t->widths.items;
    MscanCellLayout *lay = xcalloc(ncols ? ncols : 1, sizeof *lay);
    MscanMathRuns maths = {NULL, 0, 0};
    if (concealed) mscan_math_runs(editor, buf, row, &maths);
    size_t height = 1;
    for (size_t k = 0; k < ncols && k < cs->len; ++k) {
        const MscanCell *c = &cs->items[k];
        MscanCellLayout *cell = &lay[k];
        Str drawn = STR_INIT;
        // (A picture cell's `\image(...)` is hidden: its picture is drawn above the row.)
        if (!(concealed && c->image.len > 0)) {
            ARRAY(MscanItem) items = {NULL, 0, 0};
            if (concealed) {
                // A formula: the columns its render is drawn over, kept together as one word.
                for (size_t m = 0; m < maths.len; m++) {
                    const MscanMathRun *mr = &maths.items[m];
                    if (mr->col_start < c->cs || mr->col_end > c->ce) continue;
                    MscanItem it = {mr->col_start, mr->col_end, STR_INIT, mr->span};
                    const int blanks = mscan_clampi(mr->cols, 0, mscan_max(1, widths[k]));
                    for (int i = 0; i < blanks; i++) str_push(&it.text, MSCAN_MATH_BLANK);
                    array_push(&items, it);
                }
                const MepmlInts *on_row = mscan_row_spans_get(t->by_line, row);
                for (size_t i = 0; on_row && i < on_row->len; i++) {
                    const MepmlSpan *sp = &t->spans->items[on_row->items[i]];
                    if (!sp->markup || sp->col_start < c->cs || sp->col_end > c->ce) continue;
                    if (mscan_in_math(&maths, sp->col_start, sp->col_end)) continue;
                    const Str *shown = mscan_shown_for(t->shown, buf, t->ns, t->table_rows, sp);
                    if (shown) {
                        MscanItem it = {sp->col_start, sp->col_end, str_from(str_view(shown)), NULL};
                        array_push(&items, it);
                    } else if (mscan_set_has(t->edge_markup, mscan_pair(row, sp->col_start))) {
                        MscanItem it = {sp->col_start, sp->col_end, str_from(str_view(&sp->replace)), NULL};
                        array_push(&items, it);
                    }
                }
                // (Stable: by where each starts.)
                for (size_t i = 1; i < items.len; i++) {
                    MscanItem x = items.items[i];
                    size_t j = i;
                    while (j > 0 && items.items[j - 1].a > x.a) {
                        items.items[j] = items.items[j - 1];
                        --j;
                    }
                    items.items[j] = x;
                }
            }
            int pos = c->cs;
            for (size_t i = 0; i < items.len; i++) {
                const MscanItem *it = &items.items[i];
                if (it->a < pos) continue;
                mscan_put_piece(cell, &drawn, pos, it->a, mscan_sub(line, pos, it->a), true, NULL);
                mscan_put_piece(cell, &drawn, it->a, it->b, str_view(&it->text), false, it->math);
                pos = it->b;
            }
            mscan_put_piece(cell, &drawn, pos, c->ce, mscan_sub(line, pos, mscan_max(pos, c->ce)), true, NULL);
            for (size_t i = 0; i < items.len; i++) str_free(&items.items[i].text);
            array_free(&items);
        }
        org_table_wrap_cell(str_view(&drawn), widths[k], &cell->lines);
        // Where each word went: the wrap drops the spaces it breaks on and
        // keeps the words in order.
        size_t p = 0;
        for (size_t li = 0; li < cell->lines.len; ++li) {
            const StrView tl = str_view(&cell->lines.items[li]);
            for (size_t q = 0; q < tl.len;) {
                if (tl.ptr[q] == ' ') {
                    ++q;
                    continue;
                }
                size_t r = sv_find_char(tl, ' ', q);
                if (r == (size_t)-1 || r > tl.len) r = tl.len;
                while (p < drawn.len && mscan_is_blank(drawn.ptr[p])) ++p;
                MscanChunk ch = {(int)p, (int)(r - q), (int)li, (int)q};
                array_push(&cell->chunks, ch);
                p += r - q;
                q = r;
            }
        }
        for (size_t li = 0; li < cell->lines.len; ++li) {
            Str *tl = &cell->lines.items[li];
            for (size_t i = 0; i < tl->len; i++)
                if (tl->ptr[i] == MSCAN_MATH_BLANK) tl->ptr[i] = ' ';
        }
        if (cell->lines.len > height) height = cell->lines.len;
        str_free(&drawn);
    }
    // A formula taller than a line is drawn at its size: the line it is on
    // gets empty lines above and below for it, the room
    // ed_inline_math_pad_for makes around an unwrapped row.
    int *pad_top = xcalloc(height, sizeof *pad_top);
    int *pad_bottom = xcalloc(height, sizeof *pad_bottom);
    const double lh = editor->render_line_height_;
    if (lh > 0.0) {
        for (size_t k = 0; k < ncols; ++k) {
            const MscanCellLayout *cell = &lay[k];
            for (size_t pi = 0; pi < cell->pieces.len; pi++) {
                const MscanPiece *pc = &cell->pieces.items[pi];
                if (!pc->math || pc->math->path.len == 0 || pc->math->height <= 0) continue;
                // (Drawn to its columns: smaller, where they are fewer than it is wide.)
                int as_height = pc->math->height;
                float as_baseline = pc->math->baseline;
                const double room = (double)(pc->db - pc->da) * editor->render_char_width_;
                if (pc->math->width > 0 && room > 0.0 && room < (double)pc->math->width) {
                    const double kk = room / (double)pc->math->width;
                    as_height = (int)ceil((double)as_height * kk);
                    if (as_baseline >= 0.0f) as_baseline = (float)((double)as_baseline * kk);
                }
                for (size_t ci = 0; ci < cell->chunks.len; ci++) {
                    const MscanChunk *ch = &cell->chunks.items[ci];
                    if (ch->d + ch->len <= pc->da || ch->d >= pc->db) continue;
                    const double top = (double)mscan_inline_math_top(editor, as_height, as_baseline);
                    const double slack = 0.25 * lh;
                    const double over_top = -top, over_bottom = top + (double)as_height - lh;
                    const int st = over_top > slack ? (int)ceil((over_top - slack) / lh) : 0;
                    const int sb = over_bottom > slack ? (int)ceil((over_bottom - slack) / lh) : 0;
                    const size_t l = (size_t)ch->line;
                    if (st > pad_top[l]) pad_top[l] = st;
                    if (sb > pad_bottom[l]) pad_bottom[l] = sb;
                    break;
                }
            }
        }
    }
    int *at = xcalloc(height, sizeof *at);  // the drawn line each of the row's lines is
    int total = 0;
    for (size_t l = 0; l < height; ++l) {
        total += pad_top[l];
        at[l] = total;
        total += 1 + pad_bottom[l];
    }
    EditorMepmlWrapRow entry;
    memset(&entry, 0, sizeof entry);
    for (int i = 0; i < total; i++) strlist_push(&entry.lines, SV_LIT(""));
    entry.indent = t->table_indent;
    entry.width = 1;
    int *rule_cols = xmalloc((ncols + 1) * sizeof *rule_cols);
    rule_cols[0] = t->table_indent;
    for (size_t k = 0; k < ncols; ++k) {
        entry.width += widths[k] + 3;
        rule_cols[k + 1] = rule_cols[k] + widths[k] + 3;
    }
    // (Blank where the pipes are: the grid pass draws the rules.)
    int *cell_at = xcalloc((ncols ? ncols : 1) * height, sizeof *cell_at);  // the byte each cell's text starts at
    for (size_t l = 0; l < height; ++l) {
        Str text = STR_INIT;
        mscan_spaces(&text, t->table_indent);
        for (size_t k = 0; k < ncols; ++k) {
            str_append_cstr(&text, "  ");
            const StrView cell_text = l < lay[k].lines.len ? str_view(&lay[k].lines.items[l]) : SV_LIT("");
            const int pad = mscan_max(0, widths[k] - mscan_codepoints(cell_text));
            const MepmlAlign al = mscan_align_of(t->b, k);
            const int before = al == MEPML_ALIGN_RIGHT ? pad : al == MEPML_ALIGN_CENTER ? pad / 2 : 0;
            mscan_spaces(&text, before);
            cell_at[k * height + l] = (int)text.len;
            str_append(&text, cell_text);
            mscan_spaces(&text, pad - before + 1);
        }
        str_free(&entry.lines.items[at[l]]);
        entry.lines.items[at[l]] = text;
    }
    size_t *run_first = xcalloc(ncols ? ncols : 1, sizeof *run_first);  // each cell's runs, [first, last)
    size_t *run_last = xcalloc(ncols ? ncols : 1, sizeof *run_last);
    for (size_t k = 0; k < ncols; ++k) {
        run_first[k] = entry.runs.len;
        for (size_t pi = 0; pi < lay[k].pieces.len; pi++) {
            const MscanPiece *pc = &lay[k].pieces.items[pi];
            bool first_of_piece = true;
            for (size_t ci = 0; ci < lay[k].chunks.len; ci++) {
                const MscanChunk *ch = &lay[k].chunks.items[ci];
                const int lo = mscan_max(pc->da, ch->d), hi = mscan_min(pc->db, ch->d + ch->len);
                if (hi <= lo) continue;
                EditorMepmlWrapRun r;
                memset(&r, 0, sizeof r);
                r.math_baseline = -1.0f;
                r.line = at[ch->line];
                r.col_start = cell_at[k * height + (size_t)ch->line] + ch->out + (lo - ch->d);
                r.col_end = r.col_start + (hi - lo);
                r.verbatim = pc->verbatim;
                r.src_start = pc->verbatim ? pc->sa + (lo - pc->da) : pc->sa;
                r.src_end = pc->verbatim ? pc->sa + (hi - pc->da) : pc->sb;
                if (pc->math) {
                    str_set(&r.math, str_view(&pc->math->path));
                    r.math_height = pc->math->height;
                    r.math_baseline = pc->math->baseline;
                }
                // Words of one piece side by side are one run, the space between them with it.
                if (!first_of_piece && entry.runs.len > 0) {
                    EditorMepmlWrapRun *prev = &array_last(&entry.runs);
                    if (prev->line == r.line && prev->col_end + 1 == r.col_start &&
                        (!pc->verbatim || prev->src_end + 1 == r.src_start)) {
                        prev->col_end = r.col_end;
                        prev->src_end = r.src_end;
                        str_free(&r.math);
                        continue;
                    }
                }
                first_of_piece = false;
                array_push(&entry.runs, r);
            }
        }
        run_last[k] = entry.runs.len;
    }
    // Where each byte of the row is drawn: in its run; a byte that is not
    // drawn (padding, concealed markup, a space the wrap broke on) just past
    // what is before it; a pipe on its rule.
    entry.ncaret = line.len + 1;
    entry.caret = xmalloc(entry.ncaret * sizeof *entry.caret);
    for (size_t i = 0; i < entry.ncaret; i++) {
        entry.caret[i].line = at[0];
        entry.caret[i].col = t->table_indent;
    }
    for (int bb = 0; bb < shape->first && bb < (int)line.len; ++bb) {
        entry.caret[bb].line = at[0];
        entry.caret[bb].col = mscan_min(t->table_indent, mscan_codepoints(sv_make(line.ptr, (size_t)bb)));
    }
    OrgTableWrapPos here;
    here.line = at[0];
    here.col = t->table_indent;
    for (size_t k = 0; k < cs->len && k < ncols; ++k) {
        const MscanCell *c = &cs->items[k];
        if (c->ws_start > 0 && line.ptr[c->ws_start - 1] == '|') {
            entry.caret[c->ws_start - 1].line = at[0];
            entry.caret[c->ws_start - 1].col = rule_cols[k];
        }
        here.line = at[0];
        here.col = rule_cols[k] + 2;
        size_t ri = run_first[k];
        const size_t rend = run_last[k];
        if (ri < rend) here = mscan_shown_at(&entry.lines, entry.runs.items[ri].line, entry.runs.items[ri].col_start);
        for (int bb = c->ws_start; bb < c->ws_end && bb < (int)line.len; ++bb) {
            while (ri < rend && entry.runs.items[ri].src_end <= bb) {
                here = mscan_shown_at(&entry.lines, entry.runs.items[ri].line, entry.runs.items[ri].col_end);
                ++ri;
            }
            if (ri < rend && entry.runs.items[ri].src_start <= bb) {
                const EditorMepmlWrapRun *r = &entry.runs.items[ri];
                entry.caret[bb] = mscan_shown_at(&entry.lines, r->line, r->verbatim ? r->col_start + (bb - r->src_start) : r->col_start);
            } else {
                entry.caret[bb] = here;
            }
        }
        while (ri < rend && entry.runs.items[ri].src_end <= (int)line.len + 1) {
            here = mscan_shown_at(&entry.lines, entry.runs.items[ri].line, entry.runs.items[ri].col_end);
            ++ri;
        }
    }
    // The closing pipe, and past the end of the row.
    const int last = shape->cells.items[shape->cells.len - 1].second;
    if (shape->trail) {
        entry.caret[last].line = at[0];
        entry.caret[last].col = rule_cols[ncols];
        for (size_t bb = (size_t)last + 1; bb <= line.len; ++bb) {
            entry.caret[bb].line = at[0];
            entry.caret[bb].col = rule_cols[ncols] + 1;
        }
    } else {
        for (size_t bb = (size_t)last; bb <= line.len; ++bb) entry.caret[bb] = here;
    }
    mscan_wrap_row_set(editor, row, &entry);

    strlist_free(&entry.lines);
    free(entry.caret);
    for (size_t i = 0; i < entry.runs.len; i++) str_free(&entry.runs.items[i].math);
    array_free(&entry.runs);
    free(run_first);
    free(run_last);
    free(cell_at);
    free(rule_cols);
    free(at);
    free(pad_top);
    free(pad_bottom);
    for (size_t k = 0; k < ncols; k++) {
        array_free(&lay[k].pieces);
        strlist_free(&lay[k].lines);
        array_free(&lay[k].chunks);
    }
    free(lay);
    array_free(&maths);
}

// The columns of a set of \columns block `blk` in `total` columns.
static void mscan_columns_widths(const MepmlColumnsBlock *blk, int total, int gap, MepmlInts *out) {
    int *percents = xmalloc((blk->columns.len ? blk->columns.len : 1) * sizeof *percents);
    for (size_t k = 0; k < blk->columns.len; k++) percents[k] = blk->columns.items[k].percent;
    out->len = 0;
    mepml_column_cols(percents, blk->columns.len, total, gap, out);
    free(percents);
}

// The columns' widths in the budget, those with a `floor` held at it and
// the rest sharing what they leave (PlanOrgTableWrap's split).
static void mscan_plan_cols(const MepmlInts *widths, const int *floor, int budget, int indent, MepmlInts *out) {
    out->len = 0;
    for (size_t k = 0; k < widths->len; k++) array_push(out, widths->items[k]);
    OrgDocTableCells natural;
    memset(&natural, 0, sizeof natural);
    MepmlSizes free_cols = {NULL, 0, 0};
    int rest = budget;
    for (size_t k = 0; k < widths->len; ++k) {
        if (floor[k] > 0) {
            out->items[k] = floor[k];
            rest -= floor[k] + 3;
        } else {
            Str x = STR_INIT;
            for (int i = 0; i < widths->items[k]; i++) str_push(&x, 'x');
            strlist_push(&natural.cells, str_view(&x));
            str_free(&x);
            array_push(&free_cols, k);
        }
    }
    if (free_cols.len > 0) {
        OrgDocTableWrapPlan plan;
        memset(&plan, 0, sizeof plan);
        org_plan_table_wrap(&natural, 1, rest, indent, &plan);
        for (size_t i = 0; i < free_cols.len && i < plan.col_widths.len; ++i) {
            const size_t k = free_cols.items[i];
            out->items[k] = mscan_min(widths->items[k], plan.col_widths.items[i]);
        }
        org_table_wrap_plan_free(&plan);
    }
    org_table_cells_free(&natural);
    array_free(&free_cols);
}

static bool mscan_fits(const MepmlInts *cols, int indent, int budget) {
    int sum = indent + 1;
    for (size_t k = 0; k < cols->len; k++) sum += cols->items[k] + 3;
    return sum <= budget;
}

static bool mscan_ints_equal(const MepmlInts *a, const MepmlInts *b) {
    return a->len == b->len && (a->len == 0 || memcmp(a->items, b->items, a->len * sizeof *a->items) == 0);
}

static void mscan_ints_set(MepmlInts *dst, const MepmlInts *src) {
    dst->len = 0;
    for (size_t i = 0; i < src->len; i++) array_push(dst, src->items[i]);
}

static void mscan_grow_to(MepmlInts *v, size_t n) {
    while (v->len < n) array_push(v, 0);
}

// Lays out the current buffer's tables: each on
// a grid of its columns' widths (re-budgeted and cell-wrapped when wider
// than the pane), its pipes drawn as the grid's rules. `rows` the rows
// laid out (every table row but the cursor's), `edge_markup` concealed
// markup at a GFM row's open edge; `only_tables` (a patch) the tables'
// first rows to lay out, NULL for all.
static void mscan_table_layout(EditorState *editor, int buffer_id, const EditorMepmlParse *entry, const IntMap *rows,
                               const IntMap *edge_markup, int ns, const IntMap *only_tables) {
    BufferCore *buf = editor_mepml_host_buffer(editor);
    const MepmlDocument *doc = &entry->doc;
    const MepmlSpans *spans = &entry->spans;
    const int n = (int)buf->lines.len;
    const bool pictures = editor->org_images_visible_;
    int pane_cols = 0, buffer_cols = 0;
    editor_mepml_host_pane_cols(editor, &pane_cols, &buffer_cols);
    // Every table row's spans -- the cursor's too: its columns are measured
    // concealed like the rest, so the grid keeps its size when the cursor
    // steps onto a row and only that row shows its source.
    IntMap table_rows;
    mscan_set_init(&table_rows);
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->origin.len == 0 && b->kind == MEPML_BLOCK_TABLE && (!only_tables || mscan_set_has(only_tables, mscan_key(b->line_start))))
            for (int row = b->line_start; row <= b->line_end; ++row) mscan_set_add(&table_rows, mscan_key(row));
    }
    MscanRowSpans by_line;
    memset(&by_line, 0, sizeof by_line);
    intmap_init(&by_line.index, sizeof(size_t));
    for (size_t i = 0; i < spans->len; i++)
        if (mscan_set_has(&table_rows, mscan_key(spans->items[i].line))) mscan_row_spans_add(&by_line, spans->items[i].line, (int)i);
    EditorMepmlParse *styled = editor_mepml_current_styles(editor, true);
    MscanShown shown;
    shown.built = false;
    intmap_init(&shown.text, sizeof(Str));
    MscanMathRuns maths = {NULL, 0, 0};

    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->origin.len > 0 || b->kind != MEPML_BLOCK_TABLE) continue;
        // The scan's patch lays out only the tables the cursor left or entered.
        if (only_tables && !mscan_set_has(only_tables, mscan_key(b->line_start))) continue;
        int body_end = b->line_end;
        if (b->caption_line >= 0) body_end = mscan_min(body_end, b->caption_line - 1);
        if (b->alt_line >= 0) body_end = mscan_min(body_end, b->alt_line - 1);
        if (b->rows_end >= 0) body_end = mscan_min(body_end, b->rows_end);
        // This table's record of its maths' widths starts afresh.
        editor_mepml_table_math_cols_drop_rows(buf, b->line_start, body_end);

        MscanTable t;
        memset(&t, 0, sizeof t);
        t.editor = editor;
        t.buf = buf;
        t.ns = ns;
        t.n = n;
        t.b = b;
        t.spans = spans;
        t.by_line = &by_line;
        t.rows = rows;
        t.edge_markup = edge_markup;
        t.table_rows = &table_rows;
        t.shown = &shown;
        t.body_end = body_end;
        const size_t nrows = body_end >= b->line_start ? (size_t)(body_end - b->line_start + 1) : 0;
        t.shapes = xcalloc(nrows ? nrows : 1, sizeof *t.shapes);
        t.shaped = xcalloc(nrows ? nrows : 1, sizeof *t.shaped);
        t.cells = xcalloc(nrows ? nrows : 1, sizeof *t.cells);
        t.celled = xcalloc(nrows ? nrows : 1, sizeof *t.celled);
        MepmlInts unbreakable = {NULL, 0, 0};  // each column's widest formula: no narrower than that
        for (int row = b->line_start; row <= body_end && row < n; ++row) {
            const size_t ri = (size_t)(row - b->line_start);
            const StrView line = mscan_line(buf, row);
            mscan_shape_of(line, &t.shapes[ri]);
            t.shaped[ri] = true;
            const MscanShape *shape = &t.shapes[ri];
            if (row == b->separator_line || shape->cells.len == 0) continue;
            for (size_t k = 0; k < shape->cells.len; ++k) {
                const int ws = shape->cells.items[k].first, we = shape->cells.items[k].second;
                MscanCell c = {ws, ws, we, we, 0, STR_INIT};
                while (c.cs < c.ce && mscan_is_blank(line.ptr[c.cs])) ++c.cs;
                while (c.ce > c.cs && mscan_is_blank(line.ptr[c.ce - 1])) --c.ce;
                // A picture cell has no text of its own on the grid: its column
                // is sized for the picture below, on every row (the cursor's
                // too, so the grid never shifts under it).
                Str img = STR_INIT;
                if (pictures && mepml_result_image_path(mscan_sub(line, c.cs, c.ce), &img, NULL)) {
                    Str resolved = STR_INIT;
                    editor_mepml_host_resolve_path(editor, str_view(&img), &resolved);
                    if (fs_exists(str_cstr(&resolved))) {
                        c.image = resolved;
                        str_init(&resolved);
                    }
                    str_free(&resolved);
                }
                str_free(&img);
                // Width measured from the concealed spans -- on the cursor's
                // row too, which draws as typed and may overrun its cell
                // rather than widen the grid under it.
                const MepmlInts *on_row = mscan_row_spans_get(&by_line, row);
                if (c.image.len > 0) {
                    c.width = 0;
                } else if (on_row) {
                    mscan_math_runs(editor, buf, row, &maths);
                    for (size_t i = 0; i < on_row->len; i++) {
                        const MepmlSpan *sp = &spans->items[on_row->items[i]];
                        if (sp->col_start >= c.cs && sp->col_end <= c.ce && !mscan_in_math(&maths, sp->col_start, sp->col_end)) {
                            const MepmlComputed *st = mscan_rendered(styled, sp->path);
                            c.width += mscan_concealed_width(sp, line, MSCAN_TABLE_MAX_SCALE, st ? st : mscan_plain_style());
                        }
                    }
                    for (size_t m = 0; m < maths.len; m++) {
                        const MscanMathRun *mr = &maths.items[m];
                        if (mr->col_start < c.cs || mr->col_end > c.ce) continue;
                        c.width += mr->cols;
                        mscan_grow_to(&unbreakable, k + 1);
                        if (mr->cols > unbreakable.items[k]) unbreakable.items[k] = mr->cols;
                    }
                    // Every fragment in the row, rendered or not yet.
                    for (size_t i = 0; i < on_row->len; i++) {
                        const MepmlSpan *sp = &spans->items[on_row->items[i]];
                        if (!(sp->style & MEPML_STYLE_MATH) || sp->markup) continue;
                        int used = -1;
                        int start = sp->col_start;
                        for (size_t m = 0; m < maths.len; m++)
                            if (sp->col_start >= maths.items[m].col_start && sp->col_end <= maths.items[m].col_end) {
                                used = maths.items[m].cols;
                                start = maths.items[m].col_start;
                            }
                        if (used < 0) {
                            // Unrendered: keyed by where its fragment (with its
                            // opening `$` or `\(`) starts.
                            start = sp->col_start;
                            while (start > 0 && (line.ptr[start - 1] == '$' || line.ptr[start - 1] == '(' || line.ptr[start - 1] == '\\'))
                                --start;
                        }
                        editor_mepml_table_math_cols_set(buf, row, start, used);
                    }
                } else {
                    c.width = mscan_codepoints(mscan_sub(line, c.cs, c.ce));
                }
                mscan_grow_to(&t.widths, k + 1);
                if (c.width > t.widths.items[k]) t.widths.items[k] = c.width;
                array_push(&t.cells[ri], c);
                t.celled[ri] = true;
            }
        }
        if (t.widths.len == 0) goto next_table;
        // Picture columns share what the text width leaves once the text
        // columns and the pipes have theirs.
        {
            bool *picture_col = xcalloc(t.widths.len, sizeof *picture_col);
            int npic = 0;
            for (size_t ri = 0; ri < nrows; ri++)
                for (size_t k = 0; t.celled[ri] && k < t.cells[ri].len; ++k)
                    if (t.cells[ri].items[k].image.len > 0 && !picture_col[k]) {
                        picture_col[k] = true;
                        ++npic;
                    }
            if (npic > 0) {
                int avail = editor_text_width_effective(editor);
                if (pane_cols > 8) avail = mscan_min(avail, pane_cols - 2);
                const MscanShape *s0 = mscan_table_shape(&t, b->line_start);
                int used = 1 + 3 * (int)t.widths.len;
                if (s0->cells.len > 0) used += mscan_codepoints(mscan_sub(mscan_line(buf, b->line_start), 0, s0->first));
                for (size_t k = 0; k < t.widths.len; ++k)
                    if (!picture_col[k]) used += t.widths.items[k];
                const int kMinPictureCols = 8;
                // ...but no wider than half the text: a lone picture column
                // is a thumbnail beside its row, not a figure.
                const int share = mscan_max(kMinPictureCols, mscan_min((avail - used) / npic, avail / 2));
                for (size_t k = 0; k < t.widths.len; ++k)
                    if (picture_col[k]) t.widths.items[k] = mscan_max(t.widths.items[k], share);
            }
            free(picture_col);
        }
        // A table wider than the pane has columns: re-budgeted to fit (the
        // widest give way first) and every cell wraps inside its own -- on
        // the cursor's row too, which shows its source in the same columns.
        {
            const MscanShape *s0 = mscan_table_shape(&t, b->line_start);
            t.table_indent = s0->cells.len == 0 ? 0 : mscan_codepoints(mscan_sub(mscan_line(buf, b->line_start), 0, s0->first));
        }
        if (editor->org_table_wrap_visible_ && editor->wrap_ && !buf->no_wrap) {
            // (A column short of the pane's, so the outline's right edge is in view.)
            int budget = pane_cols - 1;
            // (In a column set beside others, that column's.)
            for (size_t bk = 0; bk < buf->mepml_columns.len; bk++) {
                const MepmlColumnsBlock *blk = &buf->mepml_columns.items[bk];
                if (b->line_start <= blk->start_row || b->line_start >= blk->end_row) continue;
                MepmlInts cols = {NULL, 0, 0};
                mscan_columns_widths(blk, mscan_max(1, pane_cols - 1), 2, &cols);
                for (size_t k = 0; k < blk->columns.len && k < cols.len; ++k)
                    if (b->line_start >= blk->columns.items[k].first_row && b->line_start <= blk->columns.items[k].last_row)
                        budget = mscan_min(budget, cols.items[k]);
                free(cols.items);
            }
            int total = t.table_indent + 1;
            for (size_t k = 0; k < t.widths.len; k++) total += t.widths.items[k] + 3;
            if (budget >= 8 && total > budget) {
                int *floor = xcalloc(t.widths.len, sizeof *floor);
                MepmlInts plain = {NULL, 0, 0}, planned = {NULL, 0, 0};
                mscan_plan_cols(&t.widths, floor, budget, t.table_indent, &plain);
                // A formula is not broken across lines: its column is no
                // narrower than it, while the others can make up for that
                // (where they cannot, it is drawn smaller, to its column).
                mscan_ints_set(&planned, &plain);
                for (size_t pass = 0; pass < t.widths.len; ++pass) {
                    bool grew = false;
                    for (size_t k = 0; k < t.widths.len && k < unbreakable.len; ++k) {
                        if (floor[k] > 0 || unbreakable.items[k] <= planned.items[k]) continue;
                        floor[k] = mscan_min(unbreakable.items[k], t.widths.items[k]);
                        grew = true;
                    }
                    if (!grew) break;
                    mscan_plan_cols(&t.widths, floor, budget, t.table_indent, &planned);
                }
                if (!mscan_fits(&planned, t.table_indent, budget)) mscan_ints_set(&planned, &plain);
                if (mscan_fits(&planned, t.table_indent, budget) && !mscan_ints_equal(&planned, &t.widths)) {
                    t.wrapped = true;
                    mscan_ints_set(&t.widths, &planned);
                }
                free(floor);
                free(plain.items);
                free(planned.items);
            }
        }
        // The grid DrawPane's org table pass draws (outline, header wash,
        // zebra stripes, rules), in the display columns the layout below
        // puts every pipe at.
        {
            OrgTableGrid g;
            org_table_grid_init(&g);
            g.start_row = b->line_start;
            g.end_row = mscan_min(body_end, n - 1);
            g.indent = t.table_indent;
            int col = g.indent;
            array_push(&g.rule_cols, col);
            for (size_t k = 0; k < t.widths.len; k++) {
                col += t.widths.items[k] + 3;
                array_push(&g.rule_cols, col);
            }
            g.width = col - g.indent + 1;
            if (b->separator_line >= 0) {
                array_push(&g.sep_rows, b->separator_line);
                g.header_end_row = b->separator_line - 1;
            }
            for (int row = g.start_row; row <= g.end_row; ++row)
                if (!mscan_set_has(rows, mscan_key(row)) && !mscan_table_wraps(&t, row)) array_push(&g.raw_rows, row);
            // Its colours are the table element's: `background` the hue of
            // its header and stripes, `border-color` (and `:active`'s) its
            // outline, `table::rule`'s `color` its grid lines.
            {
                const int node = mscan_block_node(styled, bi);
                const MepmlComputed *ts = mscan_rendered(editor_mepml_current_styles(editor, true), node);
                if (ts) {
                    editor_mepml_card_color_of(&ts->background, &g.look.wash);
                    editor_mepml_card_color_of(&ts->border_color, &g.look.border);
                    MepmlComputed active;
                    mepml_computed_init(&active);
                    editor_mepml_state_style(editor, node, SV_LIT(":active"), &active);
                    editor_mepml_card_color_of(&active.border_color, &g.look.border_active);
                    mepml_computed_free(&active);
                    const MepmlComputed *rs = editor_mepml_part_style(editor, node, SV_LIT("rule"));
                    if (rs->has_color) editor_mepml_card_color_of(&rs->color, &g.rule);
                }
            }
            OrgTableGridList *grids = mscan_grids(editor, buffer_id, true);
            array_push(grids, g);
            const OrgTableGrid *gp = &array_last(grids);
            // Soft-wrap measures the laid-out rows by the grid they draw
            // across (ed_wrap_len_for_row); the cursor's raw row by its text.
            for (int row = gp->start_row; row <= gp->end_row; ++row) {
                if (mscan_set_has(rows, mscan_key(row)) && !mscan_table_wraps(&t, row))
                    ((MepmlRowIntEntry *)editor_org_row_map_put(&buf->mepml_table_row_cols, row, sizeof(MepmlRowIntEntry),
                                                                mepml_row_int_entry_init, NULL))
                        ->value = gp->indent + gp->width;
                else
                    editor_org_row_map_remove(&buf->mepml_table_row_cols, row, mepml_row_plain_entry_free);
            }
            // Each picture in its cell's content box (after the `| `).
            for (size_t ri = 0; ri < nrows; ri++) {
                if (!t.celled[ri]) continue;
                const int row = b->line_start + (int)ri;
                MepmlTableImageRow pics;
                mepml_table_image_row_init(&pics);
                int at = gp->indent;
                for (size_t k = 0; k < t.cells[ri].len && k < t.widths.len; ++k) {
                    const MscanCell *c = &t.cells[ri].items[k];
                    if (c->image.len > 0) {
                        MepmlTableImage img;
                        mepml_table_image_init(&img);
                        str_set(&img.path, str_view(&c->image));
                        editor_org_image_pixel_size(str_view(&img.path), &img.width, &img.height);
                        img.col = at + 2;
                        img.cols = t.widths.items[k];
                        array_push(&pics.cells, img);
                    }
                    at += t.widths.items[k] + 3;
                }
                if (pics.cells.len == 0) {
                    mepml_table_image_row_free(&pics);
                    continue;
                }
                pics.text_hash = editor_mepml_text_hash(mscan_line(buf, row));
                MepmlTableImageRowEntry *e = editor_org_row_map_put(&buf->mepml_table_images, row, sizeof(MepmlTableImageRowEntry),
                                                                    mepml_table_image_row_entry_init, NULL);
                mepml_table_image_row_free(&e->value);
                e->value = pics;
            }
        }

        for (int row = b->line_start; row <= body_end && row < n; ++row) {
            if (mscan_table_wraps(&t, row)) {
                mscan_wrap_row(&t, row, mscan_set_has(rows, mscan_key(row)));
                continue;
            }
            if (!mscan_set_has(rows, mscan_key(row))) continue;
            const StrView line = mscan_line(buf, row);
            const MscanShape *shape = mscan_table_shape(&t, row);
            if (shape->cells.len == 0) continue;
            if (row == b->separator_line) {
                // Blank: the grid pass draws the rule across the table.
                Decoration d = mscan_deco(row, shape->first, (int)line.len);
                str_push(&d.virt_text, ' ');
                for (size_t k = 0; k < t.widths.len; ++k) mscan_spaces(&d.virt_text, t.widths.items[k] + 3);
                d.virt_overlay = true;
                str_set(&d.virt_text_hl, SV_LIT("Comment"));
                d.priority = 10;
                mscan_table_add(&t, &d);
                continue;
            }
            const MscanCells *cs = mscan_table_cells(&t, row);
            const size_t nw = t.widths.len;
            // Padding each cell needs before / after its content.
            int *before = xcalloc(nw, sizeof *before);
            int *after = xcalloc(nw, sizeof *after);
            for (size_t k = 0; k < nw; ++k) {
                const int pad = t.widths.items[k] - (k < cs->len ? cs->items[k].width : 0);
                switch (mscan_align_of(b, k)) {
                    case MEPML_ALIGN_RIGHT: before[k] = pad; break;
                    case MEPML_ALIGN_CENTER:
                        before[k] = pad / 2;
                        after[k] = pad - pad / 2;
                        break;
                    default: after[k] = pad; break;
                }
            }
            const MepmlInts *on_row = mscan_row_spans_get(&by_line, row);
            // One pipe before each cell and one after the last: `k` is the
            // boundary before cell k (k == cells: after the last one).
            const size_t nb = shape->cells.len + 1;
            for (size_t k = 0; k < nb; ++k) {
                Str text = STR_INIT;
                if (k > 0 && k - 1 < nw) {
                    mscan_spaces(&text, after[k - 1]);
                    str_push(&text, ' ');
                }
                // Blank: the grid pass draws the column rules and the outline
                // at exactly these columns, as unbroken lines.
                str_push(&text, ' ');
                if (k < cs->len) {
                    str_push(&text, ' ');
                    mscan_spaces(&text, before[k]);
                }
                // A short row: draw its missing cells after the last pipe.
                if (k + 1 == nb)
                    for (size_t m = cs->len; m < nw; ++m) {
                        str_push(&text, ' ');
                        mscan_spaces(&text, t.widths.items[m]);
                        str_append_cstr(&text, "  ");
                    }
                Decoration d = mscan_deco(row, 0, 0);
                d.virt_overlay = true;
                str_set(&d.virt_text_hl, SV_LIT("Comment"));
                d.priority = 10;
                const bool real = (k > 0 && k + 1 < nb) || (k == 0 && shape->lead) || (k + 1 == nb && shape->trail);
                if (real) {
                    d.col_start = k == 0 ? shape->first : shape->cells.items[k - 1].second;
                    d.col_end = d.col_start + 1;
                    str_set(&d.virt_text, str_view(&text));
                    str_free(&text);
                    mscan_table_add(&t, &d);
                    continue;
                }
                // A GFM row without this outer pipe: it is drawn on the cell's
                // first (or last) character, which the overlay then repeats in
                // the text's own colour -- unless that character belongs to
                // something drawn its own way, when the row keeps its raw edge.
                const MscanCell *c = NULL;
                if (k == 0 && cs->len > 0) c = &cs->items[0];
                if (k + 1 == nb && k > 0 && k - 1 < cs->len) c = &cs->items[k - 1];
                if (!c || c->ce <= c->cs || c->image.len > 0) {
                    str_free(&text);
                    editor_decoration_free(&d);
                    continue;
                }
                // Markup on that edge (the render pass left it to us): the
                // pipe takes its place, beside whatever it is replaced by.
                const MepmlSpan *edge = NULL;
                for (size_t i = 0; on_row && i < on_row->len; i++) {
                    const MepmlSpan *sp = &spans->items[on_row->items[i]];
                    if (mscan_set_has(edge_markup, mscan_pair(row, sp->col_start)) && (k == 0 ? sp->col_start == c->cs : sp->col_end == c->ce))
                        edge = sp;
                }
                if (edge) {
                    d.col_start = edge->col_start;
                    d.col_end = edge->col_end;
                    if (k == 0) {
                        str_set(&d.virt_text, str_view(&text));
                        str_append(&d.virt_text, str_view(&edge->replace));
                    } else {
                        str_set(&d.virt_text, str_view(&edge->replace));
                        str_append(&d.virt_text, str_view(&text));
                    }
                    str_free(&text);
                    mscan_table_add(&t, &d);
                    continue;
                }
                const int at = k == 0 ? c->cs : c->ce - 1;
                int start = at;
                while (k != 0 && start > c->cs && ((unsigned char)line.ptr[start] & 0xc0) == 0x80) --start;
                const unsigned char lead = (unsigned char)line.ptr[start];
                int len = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
                len = mscan_min(len, (int)line.len - start);
                bool claimed = false;
                for (size_t i = 0; on_row && i < on_row->len; i++) {
                    const MepmlSpan *sp = &spans->items[on_row->items[i]];
                    if ((sp->markup || (sp->style & (MEPML_STYLE_MATH | MEPML_STYLE_DIRECTIVE))) && sp->col_start < start + len &&
                        sp->col_end > start)
                        claimed = true;
                }
                if (claimed) {
                    str_free(&text);
                    editor_decoration_free(&d);
                    continue;
                }
                const StrView ch = sv_make(line.ptr + start, (size_t)len);
                d.col_start = start;
                d.col_end = start + len;
                if (k == 0) {
                    str_set(&d.virt_text, str_view(&text));
                    str_append(&d.virt_text, ch);
                } else {
                    str_set(&d.virt_text, ch);
                    str_append(&d.virt_text, str_view(&text));
                }
                str_clear(&d.virt_text_hl);
                str_free(&text);
                mscan_table_add(&t, &d);
            }
            // Past a missing trailing pipe, the row's own trailing spaces.
            if (!shape->trail && shape->cells.items[shape->cells.len - 1].second < (int)line.len) {
                Decoration d = mscan_deco(row, shape->cells.items[shape->cells.len - 1].second, (int)line.len);
                d.virt_overlay = true;
                d.conceal = true;
                d.priority = 10;
                mscan_table_add(&t, &d);
            }
            // The source's own spacing around each cell is replaced by the
            // padding above, so it is hidden -- as is a picture cell's
            // `\image(...)`, the picture being drawn above the row.
            for (size_t ci = 0; ci < cs->len; ci++) {
                const MscanCell *c = &cs->items[ci];
                if (c->image.len > 0) {
                    Decoration d = mscan_deco(row, c->cs, c->ce);
                    d.virt_overlay = true;
                    d.conceal = true;
                    d.priority = 10;
                    mscan_table_add(&t, &d);
                }
                const int ranges[2][2] = {{c->ws_start, c->cs}, {c->ce, c->ws_end}};
                for (int r = 0; r < 2; r++) {
                    if (ranges[r][1] <= ranges[r][0]) continue;
                    Decoration d = mscan_deco(row, ranges[r][0], ranges[r][1]);
                    d.virt_overlay = true;
                    d.conceal = true;
                    d.priority = 10;
                    mscan_table_add(&t, &d);
                }
            }
            free(before);
            free(after);
        }
    next_table:
        for (size_t ri = 0; ri < nrows; ri++) {
            free(t.shapes[ri].cells.items);
            mscan_cells_free(&t.cells[ri]);
        }
        free(t.shapes);
        free(t.shaped);
        free(t.cells);
        free(t.celled);
        free(t.widths.items);
        free(unbreakable.items);
    }
    array_free(&maths);
    mscan_shown_free(&shown);
    mscan_row_spans_free(&by_line);
    intmap_free(&table_rows);
}

bool editor_mepml_tables_stale(EditorState *editor) {
    if (!editor_mepml_host_is_mepml_buffer(editor)) return false;
    if (editor_mepml_host_styles_stale(editor)) return true;
    const int buffer_id = editor_mepml_host_current_buffer(editor);
    const EditorMepmlScanState *st = editor_mepml_scan_state_find(editor, buffer_id);
    if (!st || !st->valid) return false;
    const BufferCore *buf = editor_mepml_host_current_core(editor);
    if (st->table_math_gen != buf->mepml_table_math_gen) return true;
    // The pane has other columns than the tables were laid out for: one
    // wrapped to the old width, or one that no longer fits the new.
    int cols = 0, buffer_cols = 0;
    editor_mepml_host_pane_cols(editor, &cols, &buffer_cols);
    if (cols == st->pane_cols || !editor->org_table_wrap_visible_) return false;
    if (mscan_wrap_rows_hashed(editor)) return true;
    const OrgTableGridList *grids = editor_mepml_table_grids(editor, buffer_id);
    for (size_t i = 0; grids && i < grids->len; i++)
        if (grids->items[i].indent + grids->items[i].width > cols) return true;
    return false;
}

// --- The scan -------------------------------------------------------------------------

// The rows a cursor on `row` reveals as a unit: every row of a caption or
// an alt text it is in, and of a formula spanning lines.
static void mscan_reveal(IntMap *out, int row, int first, int last) {
    if (first >= 0 && row >= first && row <= last)
        for (int r = first; r <= last; ++r) mscan_set_add(out, mscan_key(r));
}

static void mscan_reveal_math(IntMap *out, int row, const MepmlBlock *b, const MepmlInlines *ins) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_MATH)
            mscan_reveal(out, row, mepml_block_offset_to_pos(b, x->start).line, mepml_block_offset_to_pos(b, x->end).line);
        else
            mscan_reveal_math(out, row, b, &x->children);
    }
}

static void mscan_revealed(const MepmlDocument *d, int row, IntMap *out) {
    for (size_t bi = 0; bi < d->blocks.len; bi++) {
        const MepmlBlock *b = &d->blocks.items[bi];
        if (b->origin.len > 0) continue;
        mscan_reveal(out, row, b->caption_line, b->caption_line_end);
        mscan_reveal(out, row, b->alt_line, b->alt_line_end);
        if (b->kind == MEPML_BLOCK_MATH_BLOCK) {
            int end = b->line_end;
            if (b->caption_line >= 0) end = mscan_min(end, b->caption_line - 1);
            if (b->alt_line >= 0) end = mscan_min(end, b->alt_line - 1);
            mscan_reveal(out, row, b->line_start, end);
        }
        mscan_reveal_math(out, row, b, &b->inlines);
        for (size_t i = 0; i < b->items.len; i++) mscan_reveal_math(out, row, b, &b->items.items[i].content);
    }
}

void editor_mepml_header_runs(const MepmlDocument *doc, EditorMepmlHeaderRuns *runs) {
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->origin.len > 0 || b->kind != MEPML_BLOCK_META) continue;
        if (runs->len > 0 && array_last(runs).last + 1 == b->line_start) {
            array_last(runs).last = b->line_end;
        } else {
            EditorMepmlHeaderRun r = {b->line_start, b->line_end, {NULL, 0, 0}};
            array_push(runs, r);
        }
        array_push(&array_last(runs).entries, bi);
    }
}

void editor_mepml_header_runs_free(EditorMepmlHeaderRuns *runs) {
    for (size_t i = 0; i < runs->len; i++) free(runs->items[i].entries.items);
    array_free(runs);
}

// Where a `//? Key: value` line's value starts (the line's end when it has
// none); false for a line that is not one.
static bool mscan_meta_value_start(StrView line, int *value_start) {
    const size_t a = mscan_skip_blank(line, 0);
    if (a >= line.len || !sv_starts_with(sv_tail(line, a), SV_LIT("//?"))) return false;
    const size_t colon = sv_find_char(line, ':', a + 3);
    size_t v = colon == SV_NPOS ? line.len : colon + 1;
    v = mscan_skip_blank(line, v);
    *value_start = (int)v;
    return true;
}

// The code block a run belongs to: the one with its command whose fence is
// nearest where the run last saw it (edits above move it).
static const MepmlBlock *mscan_block_for_run(const MepmlDocument *doc, StrView code, int fence_row) {
    const MepmlBlock *best = NULL;
    int best_d = 1 << 30;
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->origin.len > 0 || b->kind != MEPML_BLOCK_CODE || !sv_eq(str_view(&b->code), code)) continue;
        const int d = abs(b->code_line_start - 1 - fence_row);
        if (d < best_d) {
            best_d = d;
            best = b;
        }
    }
    return best;
}

// std::filesystem::path(file).parent_path() for an absolute file; "." for none.
static void mscan_base_dir(StrView file, Str *out) {
    str_clear(out);
    if (file.len == 0) {
        str_set(out, SV_LIT("."));
        return;
    }
    size_t cut = file.len;
    while (cut > 0 && file.ptr[cut - 1] != '/'
#ifdef _WIN32
           && file.ptr[cut - 1] != '\\'
#endif
    )
        --cut;
    // (Without its own separators, except a root's.)
    size_t end = cut;
    while (end > 1 && (file.ptr[end - 1] == '/'
#ifdef _WIN32
                       || file.ptr[end - 1] == '\\'
#endif
                       ))
        --end;
    str_set(out, sv_make(file.ptr, end));
}

// The decorations of namespace `ns` on rows in `rows` removed (in order).
static void mscan_drop_rows(BufferCore *buf, int ns, const IntMap *rows) {
    DecorationList *v = editor_decorations_find(&buf->decorations, ns);
    if (!v) return;
    size_t w = 0;
    for (size_t i = 0; i < v->len; i++) {
        if (mscan_set_has(rows, mscan_key(v->items[i].row))) {
            editor_decoration_free(&v->items[i]);
            continue;
        }
        v->items[w++] = v->items[i];
    }
    v->len = w;
    v->indexed = false;
}

typedef struct MscanScan {
    EditorState *editor;
    BufferCore *buf;
    int ns, n, buffer_id;
    bool patch;
    IntMap patch_rows;
} MscanScan;

static bool mscan_in_scope(const MscanScan *s, int row) { return !s->patch || mscan_set_has(&s->patch_rows, mscan_key(row)); }

// The scan's own add: clamped to the row, and above the grammar's captures
// (the 'syntax' namespace) wherever both colour the same span.
static void mscan_add(const MscanScan *s, Decoration *d) {
    if (d->row < 0 || d->row >= s->n) {
        editor_decoration_free(d);
        return;
    }
    const int len = (int)s->buf->lines.items[d->row].len;
    d->col_start = mscan_clampi(d->col_start, 0, len);
    d->col_end = mscan_clampi(d->col_end, d->col_start, len);
    if (d->col_end <= d->col_start && !d->whole_line) {
        editor_decoration_free(d);
        return;
    }
    if (d->priority == 0) d->priority = 2;
    editor_buffer_add_decoration(s->buf, s->ns, d);
    editor_decoration_free(d);
}

static void mscan_links(MscanScan *s, const MepmlBlock *b, const MepmlInlines *ins) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_LINK) {
            const MepmlPos p = mepml_block_offset_to_pos(b, x->start), q = mepml_block_offset_to_pos(b, x->end);
            if (p.line == q.line)
                mscan_link_add(s->editor, p.line, p.col, q.col, str_view(&x->arg),
                                           mscan_sub(str_view(&b->text), x->inner_start, x->inner_end), true);
        }
        mscan_links(s, b, &x->children);
    }
}

static void mscan_alt_walk(MscanScan *s, const MepmlBlock *b, const MepmlInlines *ins) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind == MEPML_INLINE_MATH && x->alt.len > 0) {
            const MepmlPos p = mepml_block_offset_to_pos(b, x->start), q = mepml_block_offset_to_pos(b, x->end);
            if (p.line >= 0 && q.line >= p.line && q.line < s->n)
                editor_mepml_alt_note_add(s->buf, p.line, q.line, -1, -1, str_view(&x->alt), p.col, q.col);
        }
        mscan_alt_walk(s, b, &x->children);
    }
}

// The text columns a row has where it is in a set of columns, else `cols`.
static int mscan_column_cols(const BufferCore *buf, int pane_cols, int row, int cols) {
    for (size_t i = 0; i < buf->mepml_columns.len; i++) {
        const MepmlColumnsBlock *blk = &buf->mepml_columns.items[i];
        if (row <= blk->start_row || row >= blk->end_row) continue;
        MepmlInts widths = {NULL, 0, 0};
        mscan_columns_widths(blk, mscan_max(1, pane_cols - 1), 2, &widths);
        for (size_t k = 0; k < blk->columns.len; ++k)
            if (row >= blk->columns.items[k].first_row && row <= blk->columns.items[k].last_row) {
                const int w = k < widths.len ? widths.items[k] : 0;
                free(widths.items);
                return mscan_min(cols, w);
            }
        free(widths.items);
    }
    return cols;
}

static void mscan_html_row(MscanScan *s, int row, OrgLatexRender *r) {
    OrgLatexRowEntry *e =
        editor_org_row_map_put(&s->buf->mepml_html_rows, row, sizeof(OrgLatexRowEntry), org_latex_row_entry_init, NULL);
    org_latex_render_move(&e->value, r);
}

static void mscan_columns_build(BufferCore *buf, const MepmlDocument *doc) {
    for (size_t i = 0; i < buf->mepml_columns.len; i++) mepml_columns_block_free(&buf->mepml_columns.items[i]);
    buf->mepml_columns.len = 0;
    editor_org_row_map_clear(&buf->mepml_col_place, mepml_row_plain_entry_free);
    editor_org_row_map_clear(&buf->mepml_col_pad, mepml_row_plain_entry_free);
    MepmlColumnsBlock cur;
    mepml_columns_block_init(&cur);
    int depth = 0;  // the containers open inside (and counting) the row: 0 outside one
    bool sound = true;
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->origin.len > 0) continue;
        const bool opens = (b->kind == MEPML_BLOCK_BOX_BEGIN && !b->box_closed) || b->kind == MEPML_BLOCK_LAYOUT_BEGIN;
        const bool closes = b->kind == MEPML_BLOCK_BOX_END || b->kind == MEPML_BLOCK_LAYOUT_END;
        if (b->kind == MEPML_BLOCK_SLIDE_BEGIN || b->kind == MEPML_BLOCK_SLIDE_END) {
            depth = 0;  // (a row left open ends with its slide: not laid out)
            continue;
        }
        if (depth == 0) {
            if (b->kind == MEPML_BLOCK_LAYOUT_BEGIN && sv_eq_cstr(str_view(&b->keyword), "columns")) {
                mepml_columns_block_free(&cur);
                mepml_columns_block_init(&cur);
                cur.start_row = b->line_start;
                depth = 1;
                sound = true;
            }
            continue;
        }
        if (depth == 1 && !closes) {
            if (b->kind == MEPML_BLOCK_LAYOUT_BEGIN && sv_eq_cstr(str_view(&b->keyword), "column")) {
                MepmlColumn c = {b->line_start, 0, mepml_column_percent(b)};
                array_push(&cur.columns, c);
            } else {
                sound = false;
            }
        }
        if (depth >= 2 && (b->kind == MEPML_BLOCK_PARAGRAPH || b->kind == MEPML_BLOCK_LIST))
            for (int r = b->line_start; r <= b->line_end; ++r) array_push(&cur.prose_rows, r);
        if (opens) ++depth;
        if (closes) {
            --depth;
            if (depth == 1 && cur.columns.len > 0) array_last(&cur.columns).last_row = b->line_end;
            if (depth == 0) {
                cur.end_row = b->line_end;
                if (sound && cur.columns.len >= 2) {
                    MepmlColumnsBlock copy;
                    mepml_columns_block_init(&copy);
                    mepml_columns_block_copy(&copy, &cur);
                    array_push(&buf->mepml_columns, copy);
                }
            }
        }
    }
    mepml_columns_block_free(&cur);
}

// The registries of a full scan: headings, alignment, captions and alt
// texts, links, generated lists, images, HTML and SVG results.
static void mscan_registries(MscanScan *s, const EditorMepmlParse *entry, bool conceal, int pane_cols) {
    EditorState *editor = s->editor;
    BufferCore *buf = s->buf;
    const MepmlDocument *doc = &entry->doc;
    const int n = s->n;
    const int text_width = editor_text_width_effective(editor);
    StrList block_labels = {NULL, 0, 0};
    mepml_block_labels(doc, &block_labels);
    Str file = STR_INIT, base_dir = STR_INIT;
    editor_mepml_absolute_file(str_view(&buf->filename), &file);
    mscan_base_dir(str_view(&file), &base_dir);
    const bool measure = editor_mepml_host_can_measure_html(editor);
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->origin.len > 0) continue;
        if (b->kind == MEPML_BLOCK_HEADING) {
            ((MepmlRowIntEntry *)editor_org_row_map_put(&buf->mepml_heading_rows, b->line_start, sizeof(MepmlRowIntEntry),
                                                        mepml_row_int_entry_init, NULL))
                ->value = b->level;
            // Its size is its element's font-size.
            const EditorMepmlParse *e = editor_mepml_current_styles(editor, true);
            const MepmlComputed *hs = mscan_rendered(e, mscan_block_node(e, bi));
            if (hs) {
                ((MepmlRowFloatEntry *)editor_org_row_map_put(&buf->mepml_heading_scale, b->line_start, sizeof(MepmlRowFloatEntry),
                                                              mepml_row_float_entry_init, NULL))
                    ->value = mscan_clampf(hs->font_size, 0.5f, 3.0f);
                MepmlHeadingLook look;
                mepml_heading_look_init(&look);
                look.bold = hs->bold;
                look.italic = hs->italic;
                look.align = hs->text_align == MEPML_TALIGN_CENTER ? 1 : hs->text_align == MEPML_TALIGN_RIGHT ? 2 : 0;
                look.underline = hs->underline;
                look.strike = hs->strike;
                if (hs->has_decoration_color) mscan_hl(&hs->decoration_color, &look.line_hl);
                else if (hs->has_color) mscan_hl(&hs->color, &look.line_hl);
                if (look.bold || look.italic || look.align || look.underline || look.strike) {
                    MepmlHeadingLookEntry *le = editor_org_row_map_put(&buf->mepml_heading_look, b->line_start,
                                                                       sizeof(MepmlHeadingLookEntry), mepml_heading_look_entry_init, NULL);
                    mepml_heading_look_free(&le->value);
                    le->value = look;
                } else {
                    mepml_heading_look_free(&look);
                }
            }
        }
        // Running text is set the way its element's text-align says.
        if (b->kind == MEPML_BLOCK_PARAGRAPH || b->kind == MEPML_BLOCK_ABSTRACT || b->kind == MEPML_BLOCK_CALLOUT ||
            b->kind == MEPML_BLOCK_LIST) {
            const EditorMepmlParse *e = editor_mepml_current_styles(editor, true);
            const MepmlComputed *ts = mscan_rendered(e, mscan_block_node(e, bi));
            if (ts) {
                const int align = ts->text_align == MEPML_TALIGN_CENTER ? 1 : ts->text_align == MEPML_TALIGN_RIGHT ? 2 : 0;
                for (int r = b->line_start; align != 0 && r <= b->line_end && r < (int)buf->lines.len; ++r) {
                    // (Not a line that only opens or closes the block: `\abstract(`, `)`.)
                    const StrView text = mscan_line(buf, r);
                    size_t last = text.len;
                    while (last > 0 && mscan_is_blank(text.ptr[last - 1])) --last;
                    if (last == 0) continue;
                    --last;
                    if (text.ptr[last] == '(' || mscan_skip_blank(text, 0) == last) continue;
                    ((MepmlRowIntEntry *)editor_org_row_map_put(&buf->mepml_row_align, r, sizeof(MepmlRowIntEntry),
                                                                mepml_row_int_entry_init, NULL))
                        ->value = align;
                }
            }
        }
        // A caption and an alt text draw as their text wrapped to the text
        // width in place of their source rows -- centred under a figure;
        // the alt text small. Their raw rows come back while the cursor is
        // in them (OrgLatexRenderForRow).
        if (conceal && (b->caption_line >= 0 || b->alt_line >= 0)) {
            const bool centred = mepml_is_figure(b) || (b->kind == MEPML_BLOCK_CODE && b->result_images.len > 0);
            int width = text_width;
            if (pane_cols > 8) width = mscan_min(width, pane_cols - 1);
            width = mscan_column_cols(buf, pane_cols, b->caption_line >= 0 ? b->caption_line : b->alt_line, width);
            // Their look is their elements' (`caption`, its `::label`,
            // `alt-text`), as the sheets compute it under this block.
            const int owner = mscan_block_node(editor_mepml_current_spans(editor, true), bi);
            if (b->caption_line >= 0) {
                const char *of = "code";
                if (mepml_is_figure(b) || b->result_images.len > 0) of = "figure";
                else if (b->kind == MEPML_BLOCK_TABLE) of = "table";
                else if (b->kind == MEPML_BLOCK_MATH_BLOCK) of = "math";
                MepmlElement caption;
                mepml_element_init(&caption);
                mepml_element_make_attr(&caption, SV_LIT("caption"), SV_LIT("of"), sv_from_cstr(of));
                // "Figure 3": the number is the document's, the word round it
                // the sheets' (`caption::label { content: "Fig. %n" }`).
                Str label = STR_INIT;
                if (bi < block_labels.len) str_set(&label, str_view(&block_labels.items[bi]));
                if (label.len > 0 && owner >= 0) {
                    MepmlElement chain[2];
                    mepml_element_init(&chain[0]);
                    mepml_element_copy(&chain[0], &caption);
                    mepml_element_part(&caption, SV_LIT("label"), &chain[1]);
                    const MepmlComputed *ls = editor_mepml_chain_style(editor, owner, chain, 2);
                    mepml_element_free(&chain[0]);
                    mepml_element_free(&chain[1]);
                    size_t digits = label.len;
                    while (digits > 0 && label.ptr[digits - 1] >= '0' && label.ptr[digits - 1] <= '9') --digits;
                    // (digits: one past the last non-digit; 0 = none)
                    if (ls->has_content && digits > 0 && digits < label.len) {
                        Str expanded = STR_INIT;
                        mepml_style_expand_content(str_view(&ls->content), sv_tail(str_view(&label), digits), sv_from_cstr(of),
                                                   SV_LIT(""), &expanded);
                        str_free(&label);
                        label = expanded;
                    }
                }
                MepmlRenderedLines lines = {NULL, 0, 0};
                mepml_render_caption(doc, b, str_view(&label), width, centred, &lines);
                editor_mepml_style_rendered(editor, &lines, owner, &caption, false);
                if (lines.len > 0 && b->caption_line >= 0 && b->caption_line_end >= b->caption_line && b->caption_line_end < n) {
                    OrgLatexRender r;
                    org_latex_render_init(&r);
                    r.styled = lines;
                    r.styled_scale = 1.0f;
                    r.end_row = b->caption_line_end;
                    r.slots = (int)lines.len;
                    mscan_html_row(s, b->caption_line, &r);
                    org_latex_render_free(&r);
                } else {
                    mepml_rendered_lines_free(&lines);
                }
                str_free(&label);
                mepml_element_free(&caption);
            }
            // An alt text takes no room on the page: its rows collapse to
            // nothing, and while the cursor is on the block it describes it
            // shows in a popup by the block (Buffer::mepml_alt_notes).
            if (b->alt_line >= 0 && b->alt_line_end >= b->alt_line && b->alt_line_end < n) {
                OrgLatexRender gone;
                org_latex_render_init(&gone);
                gone.slots = 0;
                gone.end_row = b->alt_line_end;
                mscan_html_row(s, b->alt_line, &gone);
                org_latex_render_free(&gone);
                editor_mepml_alt_note_add(buf, b->line_start, b->line_end, b->alt_line, b->alt_line_end, str_view(&b->alt), -1, -1);
                // Its source, under the cursor, stays on one line too.
                for (int row = b->alt_line; row <= b->alt_line_end; ++row)
                    ((MepmlRowFlagEntry *)editor_org_row_map_put(&buf->mepml_single_line_rows, row, sizeof(MepmlRowFlagEntry),
                                                                 mepml_row_flag_entry_init, NULL))
                        ->value = true;
            }
        }
        // An imported file's path (`\import(path)` or a header `//? Import:
        // path`) is a link to it.
        if ((b->kind == MEPML_BLOCK_IMPORT || (b->kind == MEPML_BLOCK_META && sv_eq_ignore_ascii_case(str_view(&b->keyword), SV_LIT("import")))) &&
            b->line_start >= 0 && b->line_start < (int)buf->lines.len) {
            const StrView line = mscan_line(buf, b->line_start);
            StrView target = str_view(&b->value);
            const size_t a = mscan_skip_blank(target, 0);
            size_t z = target.len;
            while (z > a && mscan_is_blank(target.ptr[z - 1])) --z;
            target = sv_make(target.ptr + a, z - a);
            const size_t from = b->kind == MEPML_BLOCK_IMPORT ? sv_find_any(line, "{(", 0) : sv_find_char(line, ':', 0);
            const size_t at = target.len == 0 || from == SV_NPOS ? SV_NPOS : sv_find(line, target, from);
            if (at != SV_NPOS)
                mscan_link_add(editor, b->line_start, (int)at, (int)(at + target.len), target, target, false);
        }
        // So is the file a code block includes (`include=path` on its fence).
        if (b->kind == MEPML_BLOCK_CODE && b->code_line_start >= 1 && b->code_line_start - 1 < (int)buf->lines.len) {
            MepmlIncludeSpec spec;
            memset(&spec, 0, sizeof spec);
            mepml_include_of(b, &spec);
            const int fence_row = b->code_line_start - 1;
            const StrView line = mscan_line(buf, fence_row);
            const size_t at = spec.path.len == 0 ? SV_NPOS : sv_find(line, str_view(&spec.path), 0);
            if (at != SV_NPOS)
                mscan_link_add(editor, fence_row, (int)at, (int)(at + spec.path.len), str_view(&spec.path),
                                           str_view(&spec.path), false);
            mepml_include_spec_free(&spec);
        }
        if (b->kind == MEPML_BLOCK_TABLE_OF_CONTENTS || b->kind == MEPML_BLOCK_BIBLIOGRAPHY) {
            MepmlVirtualBlock vb;
            mepml_virtual_block_init(&vb);
            const int width = mscan_max(20, text_width);
            if (b->kind == MEPML_BLOCK_TABLE_OF_CONTENTS) mepml_render_toc(doc, width, &vb.lines);
            else mepml_render_bibliography(doc, width, &vb.lines);
            const int vnode = mscan_block_node(editor_mepml_current_spans(editor, true), bi);
            editor_mepml_style_rendered(editor, &vb.lines, vnode, NULL, true);
            // The card behind the list: the element's background and outline.
            const MepmlComputed *vs = mscan_rendered(editor_mepml_current_styles(editor, true), vnode);
            if (vs) {
                editor_mepml_card_color_of(&vs->background, &vb.wash);
                editor_mepml_card_color_of(&vs->border_color, &vb.border);
            }
            vb.text_hash = editor_mepml_text_hash(mscan_line(buf, b->line_start));
            // Folded, it reads as its title and a count.
            MepmlFoldSummary sum;
            mepml_fold_summary_init(&sum);
            if (vb.lines.len > 0) str_set(&sum.title, str_view(&vb.lines.items[0].text));
            str_set(&sum.title_hl, SV_LIT("OrgHeadlineLevel2"));
            sum.keep_under_cursor = true;
            sum.text_hash = vb.text_hash;
            size_t count = doc->cite_order.len;
            const char *noun = count == 1 ? "reference" : "references";
            if (b->kind == MEPML_BLOCK_TABLE_OF_CONTENTS) {
                count = 0;
                for (size_t hi = 0; hi < doc->blocks.len; hi++)
                    if (doc->blocks.items[hi].kind == MEPML_BLOCK_HEADING && doc->blocks.items[hi].origin.len == 0) ++count;
                noun = count == 1 ? "heading" : "headings";
            }
            str_appendf(&sum.detail, "  \xe2\x80\xa2 %zu %s", count, noun);
            MepmlFoldSummaryEntry *fe = editor_org_row_map_put(&buf->mepml_fold_summaries, b->line_start, sizeof(MepmlFoldSummaryEntry),
                                                              mepml_fold_summary_entry_init, NULL);
            mepml_fold_summary_free(&fe->value);
            fe->value = sum;
            MepmlVirtualBlockEntry *ve = editor_org_row_map_put(&buf->mepml_virtual_rows, b->line_start, sizeof(MepmlVirtualBlockEntry),
                                                               mepml_virtual_block_entry_init, NULL);
            mepml_virtual_block_free(&ve->value);
            ve->value = vb;
        }
        if ((b->kind == MEPML_BLOCK_IMAGE || b->kind == MEPML_BLOCK_VIDEO) && b->value.len > 0) {
            Str resolved = STR_INIT;
            editor_mepml_host_resolve_path(editor, str_view(&b->value), &resolved);
            if (fs_exists(str_cstr(&resolved))) {
                // (A video draws its clip, with a transport bar, where a picture would be.)
                if (b->kind == MEPML_BLOCK_VIDEO)
                    editor_org_set_video_row(editor, buf, b->line_start, str_view(&resolved), b->line_start, b->line_end);
                else
                    editor_org_set_image_row(buf, b->line_start, str_view(&resolved));
            }
            str_free(&resolved);
        }
        // SVG and HTML written in the document: its lines draw as the
        // rendered markup, at the height it lays out to.
        if ((b->kind == MEPML_BLOCK_SVG || b->kind == MEPML_BLOCK_HTML) && measure && b->code_line_end >= b->code_line_start &&
            b->code_line_end < n) {
            OrgLatexRender r;
            org_latex_render_init(&r);
            // (An SVG is a figure: centred, as an image is, over its caption.)
            if (b->kind == MEPML_BLOCK_SVG) {
                str_set(&r.html, SV_LIT("<div style=\"text-align:center\">"));
                str_append(&r.html, str_view(&b->code));
                str_append_cstr(&r.html, "</div>");
            } else {
                str_set(&r.html, str_view(&b->code));
            }
            str_set(&r.base_dir, str_view(&base_dir));
            r.end_row = b->code_line_end;
            r.html_cols = mscan_column_cols(buf, pane_cols, b->code_line_start, text_width);
            if (pane_cols > 8) r.html_cols = mscan_min(r.html_cols, pane_cols - 3);
            r.slots = mscan_max(1, editor_mepml_host_html_measure(editor, str_view(&r.html), str_view(&r.base_dir), r.html_cols));
            mscan_html_row(s, b->code_line_start, &r);
            org_latex_render_free(&r);
        }
        // HTML a code block produced (`results=html`): its result lines
        // draw as the rendered markup, at the height it lays out to.
        if (b->kind == MEPML_BLOCK_CODE && sv_eq_cstr(str_view(&b->result_format), "html") && measure &&
            b->result_line_end > b->result_line_start + 1) {
            OrgLatexRender r;
            org_latex_render_init(&r);
            for (size_t k = 0; k < b->result_lines.len; ++k) {
                if (k) str_push(&r.html, '\n');
                str_append(&r.html, str_view(&b->result_lines.items[k]));
            }
            str_set(&r.base_dir, str_view(&base_dir));
            r.end_row = b->result_line_end - 1;
            // The text width, or the pane's when that is narrower.
            r.html_cols = text_width;
            if (pane_cols > 8) r.html_cols = mscan_min(r.html_cols, pane_cols - 3);
            r.slots = mscan_max(1, editor_mepml_host_html_measure(editor, str_view(&r.html), str_view(&r.base_dir), r.html_cols));
            mscan_html_row(s, b->result_line_start + 1, &r);
            org_latex_render_free(&r);
        }
        // Figures a code block produced (`// \image(...)` result lines) are
        // drawn on their own rows inside the results card.
        for (size_t i = 0; i < b->result_images.len; i++) {
            const MepmlLineText *img = &b->result_images.items[i];
            Str resolved = STR_INIT;
            editor_mepml_host_resolve_path(editor, str_view(&img->text), &resolved);
            if (fs_exists(str_cstr(&resolved))) {
                // (A `// \video(...)` result plays in place.)
                if (mepml_is_video_path(str_view(&img->text)))
                    editor_org_set_video_row(editor, buf, img->line, str_view(&resolved), b->line_start, b->line_end);
                else
                    editor_org_set_image_row(buf, img->line, str_view(&resolved));
            }
            str_free(&resolved);
        }
        mscan_links(s, b, &b->inlines);
        mscan_links(s, b, &b->caption_inlines);
        for (size_t i = 0; i < b->items.len; i++) mscan_links(s, b, &b->items.items[i].content);
        for (size_t r = 0; r < b->rows.len; r++)
            for (size_t c = 0; c < b->rows.items[r].len; c++) mscan_links(s, b, &b->rows.items[r].items[c].content);
    }
    strlist_free(&block_labels);
    str_free(&file);
    str_free(&base_dir);
}

// What a slide's opener reads after "Slide N": its first heading.
static StrView mscan_slide_title(const MepmlSlides *slides, int number) {
    StrView title = SV_LIT("");
    bool found = false;
    for (size_t i = 0; i < slides->len; i++)
        if (slides->items[i].number == number) {
            title = str_view(&slides->items[i].title);
            found = true;
        }
    (void)found;
    return title;
}

static void mscan_theme_rgb(uint32_t literal, ThemeColor *out) {
    out->r = (unsigned char)((literal >> 16) & 0xff);
    out->g = (unsigned char)((literal >> 8) & 0xff);
    out->b = (unsigned char)(literal & 0xff);
    out->a = 255;
}

// Byte offset -> display column (codepoints), for the has_fg_color path,
// which alone among decoration kinds takes columns rather than bytes.
static int mscan_byte_to_column(StrView line, int byte) {
    int col = 0;
    const int n = mscan_min(byte, (int)line.len);
    for (int i = 0; i < n; ++i)
        if (((unsigned char)line.ptr[i] & 0xC0) != 0x80) ++col;
    return col;
}

// One span's decorations (the scan's per-span pass).
typedef struct MscanSpanPass {
    const EditorMepmlParse *styles;
    const MepmlElementPaths *paths;
    const IntMap *revealed_rows, *table_rows, *table_layout_rows, *table_edge_markup, *citation_rows;
    const MepmlSlides *slides;
    int cur_row;
    bool conceal;
    int text_width, buffer_cols;
} MscanSpanPass;

static void mscan_span(MscanScan *s, const MscanSpanPass *p, const MepmlSpan *sp) {
    EditorState *editor = s->editor;
    BufferCore *buf = s->buf;
    const StrView line = mscan_line(buf, sp->line);
    const bool on_cursor = sp->line == p->cur_row || mscan_set_has(p->revealed_rows, mscan_key(sp->line));
    const bool heading_row = editor_org_row_map_get(&buf->mepml_heading_rows, sp->line) != NULL;
    const bool hide = p->conceal && !on_cursor && !heading_row;
    const bool in_table = mscan_set_has(p->table_rows, mscan_key(sp->line));

    // A line shown as its source (the cursor's, or every line with
    // concealment off) is styled as source: its markup is `::markup`.
    const bool source = !p->conceal || on_cursor;
    const int node = source ? sp->source_path : sp->path;
    const bool has_node = node >= 0 && (size_t)node < p->styles->styles_rendered.len;
    const MepmlComputed *st = !has_node ? mscan_plain_style()
                              : source  ? &p->styles->styles_source.items[node]
                                        : &p->styles->styles_rendered.items[node];
    Str hl = STR_INIT;
    if (st->has_color) mscan_hl(&st->color, &hl);
    // The author's own \color(): drawn as a literal colour, as it was before
    // sheets (unless something inside it has a colour of its own).
    uint32_t literal = 0;
    const bool literal_color = sp->color.len > 0 && mepml_parse_color(str_view(&sp->color), &literal) && st->has_color &&
                               st->color.kind == MEPML_COLOR_RGB && st->color.rgb == literal;

    // Inside a table the grid's band is one line tall, so a run is capped
    // at what fits a line rather than given headroom.
    const float full_scale = mscan_clampf(st->font_size, 0.5f, 3.0f);
    const float scale = in_table && full_scale > MSCAN_TABLE_MAX_SCALE ? MSCAN_TABLE_MAX_SCALE : full_scale;
    const StrView family = str_view(&st->font_family);
    const bool styled = !sp->markup && (scale != 1.0f || family.len > 0) && !heading_row &&
                        !(sp->style & (MEPML_STYLE_CODE | MEPML_STYLE_RESULT | MEPML_STYLE_MATH | MEPML_STYLE_COMMENT));
    if (styled && scale > 1.0f && !in_table) {
        MepmlRowScaleEntry *rs = editor_org_row_map_put(&buf->mepml_row_scale, sp->line, sizeof(MepmlRowScaleEntry),
                                                        mepml_row_scale_entry_init, NULL);
        if (scale > rs->value.scale) rs->value.scale = scale;
        rs->value.text_hash = editor_mepml_text_hash(line);
    }
    const bool layout_row = mscan_set_has(p->table_layout_rows, mscan_key(sp->line));
    if ((sp->style & MEPML_STYLE_TABLE_RULE) && layout_row) goto done;
    if (mscan_set_has(p->table_edge_markup, mscan_pair(sp->line, sp->col_start))) goto done;
    // A picture cell's `\image(...)`: the table layout hides it and the
    // picture is drawn above the row.
    if ((sp->style & MEPML_STYLE_TABLE) && (sp->style & MEPML_STYLE_DIRECTIVE) && sp->target.len > 0 && layout_row &&
        editor->org_images_visible_)
        goto done;
    // Rows whose inner structure the tree-sitter grammar colours better
    // than one flat colour could keep its captures.
    if ((sp->style & MEPML_STYLE_META) || ((sp->style & MEPML_STYLE_CODE) && (sp->style & MEPML_STYLE_DIRECTIVE)) ||
        mscan_set_has(p->citation_rows, mscan_key(sp->line)))
        goto done;

    if (sp->markup) {
        if (hide && !(sp->style & MEPML_STYLE_HEADING)) {
            Decoration d = mscan_deco(sp->line, sp->col_start, sp->col_end);
            d.virt_overlay = true;
            d.priority = 10;
            // What stands in for the markup: the sheet's `content` for this
            // part where it gives one, else what the document itself
            // supplies (a citation's label, a footnote's number).
            Str replace = STR_INIT;
            str_set(&replace, str_view(&sp->replace));
            if (st->has_content) {
                Str number = STR_INIT, text = STR_INIT;
                str_appendf(&number, "%d", sp->number);
                mepml_style_expand_content(str_view(&st->content), str_view(&number),
                                           (sp->style & MEPML_STYLE_CALLOUT) ? str_view(&sp->callout) : str_view(&sp->target),
                                           SV_LIT(""), &text);
                if (sp->style & MEPML_STYLE_LIST_MARKER) {
                    // (The item's indent, the marker, a space.)
                    const StrView rep = str_view(&sp->replace);
                    size_t indent = 0;
                    while (indent < rep.len && rep.ptr[indent] == ' ') ++indent;
                    if (indent == rep.len) indent = 0;
                    str_clear(&replace);
                    mscan_spaces(&replace, (int)indent);
                    str_append(&replace, str_view(&text));
                    str_push(&replace, ' ');
                } else if (sp->style & MEPML_STYLE_BOX) {
                    if (sv_eq_cstr(str_view(&p->paths->nodes.items[node].element.part), "label")) {
                        // The opener keeps what joins it to the title or the
                        // text (": " / ". "); the full stop after a title is the
                        // label's too, and stays as it is.
                        Str own = STR_INIT;
                        mepml_box_label(str_view(&sp->target), &own);
                        const StrView rep = str_view(&sp->replace);
                        if (sv_starts_with(rep, str_view(&own))) {
                            str_set(&replace, str_view(&text));
                            str_append(&replace, sv_tail(rep, own.len));
                        } else {
                            str_set(&replace, rep);
                        }
                        str_free(&own);
                    } else {
                        str_set(&replace, sp->block_end ? SV_LIT("") : SV_LIT(" "));
                        str_append(&replace, str_view(&text));
                    }
                } else if (sp->style & MEPML_STYLE_ABSTRACT) {
                    const StrView rep = str_view(&sp->replace);
                    const bool run_in = rep.len >= 2 && sv_ends_with(rep, SV_LIT(". "));
                    str_set(&replace, str_view(&text));
                    if (run_in) str_append_cstr(&replace, ". ");
                } else if (!(sp->style & MEPML_STYLE_RULE)) {
                    str_set(&replace, str_view(&text));
                }
                str_free(&number);
                str_free(&text);
            }
            const int rule_cols =
                (p->buffer_cols > 0 ? mscan_min(p->text_width, p->buffer_cols - 1) : p->text_width) - sp->col_start;
            if ((sp->style & MEPML_STYLE_RULE) && sp->replace.len == 0) {
                // Across the text width (never wider than the pane), as a rule
                // on paper runs across the page.
                const int rule_width = mscan_max(sp->col_end - sp->col_start, rule_cols);
                mscan_repeat(&d.virt_text, st->has_content && st->content.len > 0 ? str_cstr(&st->content) : "\xe2\x94\x80",
                             rule_width);
            } else if (sp->style & MEPML_STYLE_TABLE_RULE) {
                // `|` -> `│`, and the |---| separator row drawn as a rule --
                // same width, so the columns never move.
                const StrView raw = mscan_sub(line, sp->col_start, sp->col_end);
                for (size_t i = 0; i < raw.len; i++) {
                    const char c = raw.ptr[i];
                    if (c == '|') str_append_cstr(&d.virt_text, "\xe2\x94\x82");
                    else if (c == '-' || c == ':' || c == '=') str_append_cstr(&d.virt_text, "\xe2\x94\x80");
                    else str_push(&d.virt_text, c);
                }
            } else {
                str_set(&d.virt_text, str_view(&replace));
                d.conceal = replace.len == 0;
            }
            str_set(&d.virt_text_hl, hl.len == 0 ? SV_LIT("Comment") : str_view(&hl));
            d.bold = st->bold && replace.len > 0;
            d.italic = st->italic && replace.len > 0;
            // A slide's opener and closer: rules across the text, the opener's
            // labelled "Slide N: title". A trailing comment keeps its place,
            // so then the rule stops short.
            if (sp->style & MEPML_STYLE_SLIDE) {
                const bool alone = !mscan_has_ink_after(line, sp->col_end);
                Str label = STR_INIT;
                if (replace.len > 0) {
                    str_append_cstr(&label, "\xe2\x94\x80\xe2\x94\x80 ");
                    str_append(&label, str_view(&replace));
                    const StrView title = mscan_slide_title(p->slides, sp->number);
                    if (title.len > 0) {
                        str_append_cstr(&label, ": ");
                        str_append(&label, title);
                    }
                    str_push(&label, ' ');
                }
                str_set(&d.virt_text, str_view(&label));
                if (alone) mscan_repeat(&d.virt_text, "\xe2\x94\x80", mscan_max(3, rule_cols - mscan_codepoints(str_view(&label))));
                d.conceal = false;
                str_free(&label);
                str_free(&replace);
                mscan_add(s, &d);
                goto done;
            }
            // An abstract's label: centred (text-align) when it has its line
            // to itself, the way a paper sets it.
            if ((sp->style & MEPML_STYLE_ABSTRACT) && replace.len > 0 && st->text_align == MEPML_TALIGN_CENTER &&
                sv_find(str_view(&replace), SV_LIT(". "), 0) == SV_NPOS && !mscan_has_ink_after(line, sp->col_end)) {
                str_clear(&d.virt_text);
                mscan_spaces(&d.virt_text, mscan_max(0, (p->text_width - mscan_codepoints(str_view(&replace))) / 2));
                str_append(&d.virt_text, str_view(&replace));
            }
            // A box's end mark (a proof's tombstone), where its `)` was on a
            // line of its own: at the right edge.
            if ((sp->style & MEPML_STYLE_BOX) && sp->block_end && replace.len > 0) {
                str_clear(&d.virt_text);
                mscan_spaces(&d.virt_text, mscan_max(0, rule_cols - 1 - mscan_codepoints(str_view(&replace))));
                str_append(&d.virt_text, str_view(&replace));
            }
            str_free(&replace);
            mscan_add(s, &d);
        } else {
            Decoration d = mscan_deco(sp->line, sp->col_start, sp->col_end);
            str_set(&d.hl_group, hl.len == 0 ? SV_LIT("Comment") : str_view(&hl));
            d.bold = st->bold;
            d.italic = st->italic;
            mscan_add(s, &d);
        }
        goto done;
    }

    {
        // Scaled / other-face text: the run is replaced by itself drawn at
        // its real size and face (Decoration::virt_scale/virt_family),
        // carrying every style it has, so nothing else is drawn over it.
        const MepmlColor *bg = has_node ? &p->styles->inline_bg.items[node] : &mscan_plain_style()->background;
        Str deco_hl = STR_INIT;
        if (st->has_decoration_color) mscan_hl(&st->decoration_color, &deco_hl);
        if (styled && hide) {
            Decoration d = mscan_deco(sp->line, sp->col_start, sp->col_end);
            d.virt_overlay = true;
            str_set(&d.virt_text, mscan_sub(line, sp->col_start, sp->col_end));
            d.virt_scale = scale;
            str_set(&d.virt_family, family);
            d.virt_raise = st->vertical_align == MEPML_VALIGN_SUPER ? 0.38f : st->vertical_align == MEPML_VALIGN_SUB ? -0.2f : 0.0f;
            d.priority = 10;
            d.bold = st->bold;
            d.italic = st->italic;
            d.underline = st->underline;
            d.strikethrough = st->strike;
            if (literal_color) {
                d.has_fg_color = true;
                mscan_theme_rgb(literal, &d.fg_color);
            }
            str_set(&d.virt_text_hl, hl.len == 0 || literal_color ? SV_LIT("Normal") : str_view(&hl));
            mscan_add(s, &d);
            if (bg->kind != MEPML_COLOR_NONE) {
                Decoration h = mscan_deco(sp->line, sp->col_start, sp->col_end);
                mscan_hl(bg, &h.hl_group);
                h.bg_fill = true;
                h.priority = -5;
                mscan_add(s, &h);
            }
            str_free(&deco_hl);
            goto done;
        }

        // Content.
        if (literal_color) {
            Decoration d = mscan_deco(sp->line, mscan_byte_to_column(line, sp->col_start), mscan_byte_to_column(line, sp->col_end));
            d.has_fg_color = true;
            mscan_theme_rgb(literal, &d.fg_color);
            mscan_add(s, &d);
            str_clear(&hl);
        } else if (hl.len > 0) {
            Decoration d = mscan_deco(sp->line, sp->col_start, sp->col_end);
            str_set(&d.hl_group, str_view(&hl));
            mscan_add(s, &d);
        }
        if (bg->kind != MEPML_COLOR_NONE) {
            Decoration d = mscan_deco(sp->line, sp->col_start, sp->col_end);
            mscan_hl(bg, &d.hl_group);
            d.bg_fill = true;
            d.priority = -5;  // under every other style on the span
            mscan_add(s, &d);
        }
        const StrView style_hl = hl.len == 0 ? SV_LIT("Normal") : str_view(&hl);
        if (st->bold) {
            Decoration d = mscan_deco(sp->line, sp->col_start, sp->col_end);
            d.bold = true;
            str_set(&d.hl_group, style_hl);
            mscan_add(s, &d);
        }
        if (st->italic) {
            Decoration d = mscan_deco(sp->line, sp->col_start, sp->col_end);
            d.italic = true;
            str_set(&d.hl_group, style_hl);
            mscan_add(s, &d);
        }
        if (st->underline) {
            Decoration d = mscan_deco(sp->line, sp->col_start, sp->col_end);
            d.underline = true;
            str_set(&d.hl_group, style_hl);
            mscan_add(s, &d);
        }
        if (st->strike) {
            Decoration d = mscan_deco(sp->line, sp->col_start, sp->col_end);
            d.strikethrough = true;
            str_set(&d.hl_group, deco_hl.len == 0 ? style_hl : str_view(&deco_hl));
            mscan_add(s, &d);
        }
        str_free(&deco_hl);
    }
done:
    str_free(&hl);
}

// A piece of a header line drawn in its part's look.
typedef struct MscanMetaPiece {
    int from, to;
    StrView text;
    const char *part, *fallback;
} MscanMetaPiece;

// One header run's decorations and fold summary (the scan's document
// header pass): the title large and bold, a subtitle under it, every other
// key as a muted label in a column of its own with its value beside it.
static void mscan_header(MscanScan *s, const MepmlDocument *doc, const EditorMepmlParse *styles, const EditorMepmlHeaderRun *run,
                         bool conceal, int cur_row) {
    EditorState *editor = s->editor;
    BufferCore *buf = s->buf;
    int label_w = 0;
    for (size_t i = 0; i < run->entries.len; i++) {
        const MepmlBlock *e = &doc->blocks.items[run->entries.items[i]];
        const StrView k = str_view(&e->keyword);
        if (!sv_eq_ignore_ascii_case(k, SV_LIT("title")) && !sv_eq_ignore_ascii_case(k, SV_LIT("subtitle")))
            label_w = mscan_max(label_w, mscan_codepoints(k));
    }
    StrView title = SV_LIT("");
    bool has_title = false;
    int options = 0;
    StrList others = {NULL, 0, 0};
    float title_scale = 1.0f;
    for (size_t i = 0; i < run->entries.len; i++) {
        const size_t bi = run->entries.items[i];
        const MepmlBlock *e = &doc->blocks.items[bi];
        Str k = STR_INIT;
        str_set(&k, str_view(&e->keyword));
        str_ascii_lower(&k);
        if (sv_eq_cstr(str_view(&k), "title")) {
            const MepmlComputed *ms = mscan_rendered(styles, mscan_block_node(styles, bi));
            title_scale = mscan_clampf((ms ? ms : mscan_plain_style())->font_size, 0.5f, 3.0f);
            title = str_view(&e->value);
            has_title = true;
        } else if (sv_eq_cstr(str_view(&k), "option")) {
            ++options;
        } else if (sv_eq_cstr(str_view(&k), "subtitle") || sv_eq_cstr(str_view(&k), "author") || sv_eq_cstr(str_view(&k), "date") ||
                   sv_eq_cstr(str_view(&k), "import")) {
            strlist_push(&others, str_view(&e->value));
        } else {
            strlist_push(&others, str_view(&k));
        }
        str_free(&k);
    }
    // Folded, the header reads as its title and a muted tally.
    if (run->last > run->first) {
        MepmlFoldSummary sum;
        mepml_fold_summary_init(&sum);
        if (!has_title || title.len == 0) {
            const MepmlBlock *e0 = &doc->blocks.items[run->entries.items[0]];
            str_set(&sum.title, str_view(&e0->keyword));
            str_append_cstr(&sum.title, ": ");
            str_append(&sum.title, str_view(&e0->value));
            sum.title_scale = 1.0f;
        } else {
            str_set(&sum.title, title);
            sum.title_scale = title_scale;
        }
        if (options > 0) {
            Str o = STR_INIT;
            str_appendf(&o, "%d%s", options, options == 1 ? " option" : " options");
            str_append_cstr(&sum.detail, "  \xe2\x80\xa2 ");
            str_append(&sum.detail, str_view(&o));
            str_free(&o);
        }
        for (size_t i = 0; i < others.len; i++)
            if (others.items[i].len > 0) {
                str_append_cstr(&sum.detail, "  \xe2\x80\xa2 ");
                str_append(&sum.detail, str_view(&others.items[i]));
            }
        sum.text_hash = editor_mepml_text_hash(mscan_line(buf, run->first));
        MepmlFoldSummaryEntry *fe = editor_org_row_map_put(&buf->mepml_fold_summaries, run->first, sizeof(MepmlFoldSummaryEntry),
                                                          mepml_fold_summary_entry_init, NULL);
        mepml_fold_summary_free(&fe->value);
        fe->value = sum;
    }
    strlist_free(&others);
    if (!conceal) return;
    for (size_t i = 0; i < run->entries.len; i++) {
        const size_t bi = run->entries.items[i];
        const MepmlBlock *e = &doc->blocks.items[bi];
        const int node = mscan_block_node(styles, bi);
        const int row = e->line_start;
        if (row < 0 || row >= s->n) continue;
        const StrView line = mscan_line(buf, row);
        int value_start = 0;
        if (!mscan_meta_value_start(line, &value_start)) continue;
        const StrView k = str_view(&e->keyword);
        const int len = (int)line.len;
        const StrView value = sv_tail(line, (size_t)value_start);
        if (sv_eq_ignore_ascii_case(k, SV_LIT("title")) || sv_eq_ignore_ascii_case(k, SV_LIT("subtitle"))) {
            const MepmlComputed *ms = mscan_rendered(styles, node);
            if (!ms) ms = mscan_plain_style();
            const float scale = mscan_clampf(ms->font_size, 0.5f, 3.0f);
            // The padding a scaled row needs above it, whether or not the
            // cursor is on it (so moving onto it doesn't jump).
            if (scale > 1.0f && value.len > 0) {
                MepmlRowScaleEntry *rs = editor_org_row_map_put(&buf->mepml_row_scale, row, sizeof(MepmlRowScaleEntry),
                                                                mepml_row_scale_entry_init, NULL);
                if (scale > rs->value.scale) rs->value.scale = scale;
                rs->value.text_hash = editor_mepml_text_hash(line);
            }
            if (row == cur_row) continue;
            Decoration pre = mscan_deco(row, 0, value_start);
            pre.virt_overlay = true;
            pre.conceal = true;
            pre.priority = 10;
            mscan_add(s, &pre);
            if (value.len == 0) continue;
            Decoration v = mscan_deco(row, value_start, len);
            v.virt_overlay = true;
            str_set(&v.virt_text, value);
            v.virt_scale = scale;
            v.bold = ms->bold;
            v.italic = ms->italic;
            mscan_hl_or(ms, "Normal", &v.virt_text_hl);
            v.priority = 10;
            mscan_add(s, &v);
            continue;
        }
        if (row == cur_row) continue;
        // `//? Key: ` becomes the key, padded so every value in the header
        // starts in the same column.
        Decoration label = mscan_deco(row, 0, value_start);
        label.virt_overlay = true;
        str_set(&label.virt_text, k);
        mscan_spaces(&label.virt_text, label_w - mscan_codepoints(k) + 2);
        const MepmlComputed *key_style = editor_mepml_part_style(editor, node, SV_LIT("key"));
        mscan_hl_or(key_style, "Comment", &label.virt_text_hl);
        label.bold = key_style->bold;
        label.italic = key_style->italic;
        label.priority = 10;
        mscan_add(s, &label);
        if (value.len == 0) continue;
        const size_t eq = sv_find_char(value, '=', 0);
        MscanMetaPiece pieces[3];
        int npieces = 0;
        if (sv_eq_ignore_ascii_case(k, SV_LIT("option")) && eq != SV_NPOS && eq > 0) {
            size_t name_end = eq;
            while (name_end > 0 && value.ptr[name_end - 1] == ' ') --name_end;
            size_t vs = eq + 1;
            while (vs < value.len && value.ptr[vs] == ' ') ++vs;
            const int at = value_start;
            pieces[npieces++] = (MscanMetaPiece){at, at + (int)eq, sv_make(value.ptr, name_end), "name", "Normal"};
            pieces[npieces++] = (MscanMetaPiece){at + (int)eq, at + (int)vs, SV_LIT(" = "), "markup", "Comment"};
            if (vs < value.len)
                pieces[npieces++] = (MscanMetaPiece){at + (int)vs, len, sv_tail(value, vs), "value", "Normal"};
        } else {
            pieces[npieces++] = (MscanMetaPiece){value_start, len, value, "value", "Normal"};
        }
        for (int pi = 0; pi < npieces; pi++) {
            const MepmlComputed *ps = editor_mepml_part_style(editor, node, sv_from_cstr(pieces[pi].part));
            Decoration d = mscan_deco(row, pieces[pi].from, pieces[pi].to);
            d.virt_overlay = true;
            str_set(&d.virt_text, pieces[pi].text);
            mscan_hl_or(ps, pieces[pi].fallback, &d.virt_text_hl);
            d.bold = ps->bold;
            d.italic = ps->italic;
            d.priority = 10;
            mscan_add(s, &d);
        }
    }
}

static void mscan_row_maps_clear(BufferCore *buf) {
    editor_org_row_map_clear(&buf->mepml_heading_rows, mepml_row_plain_entry_free);
    editor_org_row_map_clear(&buf->mepml_heading_scale, mepml_row_plain_entry_free);
    editor_org_row_map_clear(&buf->mepml_heading_look, mepml_heading_look_entry_free);
    editor_org_row_map_clear(&buf->mepml_row_align, mepml_row_plain_entry_free);
    org_card_color_free(&buf->mepml_page_bg);
    org_card_color_init(&buf->mepml_page_bg);
    editor_org_row_map_clear(&buf->mepml_row_scale, mepml_row_plain_entry_free);
    editor_org_row_map_clear(&buf->mepml_table_images, mepml_table_image_row_entry_free);
    editor_org_row_map_clear(&buf->mepml_table_row_cols, mepml_row_plain_entry_free);
}

// The scan proper; returns whether the buffer's grids or cards changed.
static bool mscan_run(EditorState *editor, int ns, bool own_diagnostics) {
    BufferCore *buf = editor_mepml_host_buffer(editor);
    const int buffer_id = editor_mepml_host_current_buffer(editor);
    const bool presenting = editor_mepml_presenting(editor);
    const bool is_mepml = editor_mepml_host_is_mepml_buffer(editor);
    // A document just opened: its folds are built now, rather than lazily by
    // the first fold command, so the code its exports leave out starts out
    // folded (BufferCore::mepml_folds_seeded).
    if (!buf->mepml_folds_seeded && !presenting) {
        editor_mepml_recompute_folds(editor);
    } else if (is_mepml && !presenting) {
        // Tabs written, removed or retitled since their folds were built:
        // built again, so a set shows as tabs as soon as it is closed.
        EditorMepmlTabSets sets = {NULL, 0, 0};
        editor_mepml_tab_sets(&editor_mepml_parse_entry(editor, buffer_id, buf, false)->doc, &sets);
        const uint64_t sig = editor_mepml_tabs_sig(&sets);
        editor_mepml_tab_sets_free(&sets);
        if (sig != buf->mepml_tabs_sig) editor_mepml_recompute_tab_folds(editor);
    }
    int pane_buffer = -1, cur_row = 0;
    editor_mepml_host_pane_cursor(editor, &pane_buffer, &cur_row);
    // View mode (BufferCore::mepml_view): no row is the cursor's, so
    // nothing below puts source back for it.
    if (buf->mepml_view) cur_row = -1;
    const bool conceal = editor->org_conceal_visible_;

    // Patch or full. A scan that differs from the last full one only in the
    // cursor's row (same parse, same toggles and widths, nothing else
    // having touched the namespace) re-emits just the rows that depend on
    // the cursor. A table or a document header holding the cursor takes
    // the full scan; so does a buffer with a running terminal or program
    // window, whose results rows the full scan follows.
    EditorMepmlScanState *state = editor_mepml_scan_state(editor, buffer_id);
    EditorMepmlParse *entry = is_mepml ? editor_mepml_parse_entry(editor, buffer_id, buf, true) : NULL;
    const int text_width = editor_text_width_effective(editor);
    int pane_cols = 0, buffer_cols = 0;
    editor_mepml_host_pane_cols(editor, &pane_cols, &buffer_cols);
    const bool images = editor->org_images_visible_;
    Str sheet_signature = STR_INIT;
    if (entry) {
        EditorMepmlSheetList sheets = {NULL, 0, 0};
        editor_mepml_sheets(editor, &sheets, &sheet_signature);
        editor_mepml_sheet_list_free(&sheets);
    }
    const DecorationList *existing = editor_decorations_find(&buf->decorations, ns);
    const bool same_inputs = entry && state->valid && state->doc == entry && state->generation == entry->generation &&
                             state->ns == ns && state->own_diagnostics == own_diagnostics && state->conceal == conceal &&
                             state->images == images && state->text_width == text_width && state->pane_cols == pane_cols &&
                             state->buffer_cols == buffer_cols && state->table_math_gen == buf->mepml_table_math_gen &&
                             sv_eq(str_view(&state->sheet_signature), str_view(&sheet_signature)) &&
                             state->view == buf->mepml_view && existing && existing->len == state->deco_count && !buf->mepml_raw;
    MscanScan s;
    memset(&s, 0, sizeof s);
    s.editor = editor;
    s.buf = buf;
    s.ns = ns;
    s.buffer_id = buffer_id;
    s.patch = same_inputs && state->cur_row != cur_row;
    mscan_set_init(&s.patch_rows);
    IntMap patch_tables;
    mscan_set_init(&patch_tables);
    bool changed = false;
    EditorMepmlRunRefs runs = {NULL, 0, 0};
    editor_mepml_run_refs(editor, &runs);
    const int present_source = presenting ? editor_mepml_present(editor)->source_buffer : -1;
    bool runs_here = false;
    for (size_t i = 0; i < runs.len; i++) {
        if (runs.items[i].buffer_id == buffer_id) runs_here = true;
        // (a presented slide shows the document's windows)
        if (runs.items[i].gui && presenting && runs.items[i].buffer_id == present_source) runs_here = true;
    }
    EditorMepmlShownList shown = {NULL, 0, 0};
    MepmlLineTexts alts = {NULL, 0, 0};
    MepmlSlides slides = {NULL, 0, 0};
    EditorMepmlHeaderRuns header_runs = {NULL, 0, 0};
    IntMap revealed_rows, citation_rows, table_layout_rows, table_rows, table_edge_markup;
    mscan_set_init(&revealed_rows);
    mscan_set_init(&citation_rows);
    mscan_set_init(&table_layout_rows);
    mscan_set_init(&table_rows);
    mscan_set_init(&table_edge_markup);
    // Nothing it depends on has changed -- which is often: the edit hooks
    // fire on the change epoch, which most keys bump, motions included.
    if (same_inputs && state->cur_row == cur_row && !runs_here) goto out;
    if (runs_here) s.patch = false;
    if (s.patch) {
        const MepmlDocument *d = &entry->doc;
        editor_mepml_header_runs(d, &header_runs);
        for (size_t i = 0; i < header_runs.len; i++) {
            const int first = header_runs.items[i].first, last = header_runs.items[i].last;
            if ((state->cur_row >= first && state->cur_row <= last) || (cur_row >= first && cur_row <= last)) s.patch = false;
        }
        editor_mepml_header_runs_free(&header_runs);
        if (s.patch) {
            mscan_revealed(d, state->cur_row, &s.patch_rows);
            mscan_revealed(d, cur_row, &s.patch_rows);
            mscan_set_add(&s.patch_rows, mscan_key(state->cur_row));
            mscan_set_add(&s.patch_rows, mscan_key(cur_row));
            // A table lays out around the cursor's row, so a table the cursor
            // left or entered is re-laid out whole.
            for (size_t bi = 0; bi < d->blocks.len; bi++) {
                const MepmlBlock *b = &d->blocks.items[bi];
                if (b->origin.len > 0 || b->kind != MEPML_BLOCK_TABLE) continue;
                if (!((state->cur_row >= b->line_start && state->cur_row <= b->line_end) ||
                      (cur_row >= b->line_start && cur_row <= b->line_end)))
                    continue;
                mscan_set_add(&patch_tables, mscan_key(b->line_start));
                for (int r = b->line_start; r <= b->line_end; ++r) mscan_set_add(&s.patch_rows, mscan_key(r));
            }
            mscan_drop_rows(buf, ns, &s.patch_rows);
        }
    }

    if (!s.patch) {
        editor_decorations_remove(&buf->decorations, ns);
        mscan_row_maps_clear(buf);
        if (is_mepml) mscan_wrap_rows_clear(editor);  // (its tables laid out wrapped)
        editor_org_row_map_clear(&buf->mepml_virtual_rows, mepml_virtual_block_entry_free);
        editor_org_row_map_clear(&buf->mepml_fold_summaries, mepml_fold_summary_entry_free);
        editor_org_row_map_clear(&buf->mepml_html_rows, org_latex_row_entry_free);
        editor_org_row_map_clear(&buf->mepml_single_line_rows, mepml_row_plain_entry_free);
        for (size_t i = 0; i < buf->mepml_alt_notes.len; i++) mepml_alt_note_free(&buf->mepml_alt_notes.items[i]);
        buf->mepml_alt_notes.len = 0;
        mscan_layout_erase(editor, buffer_id);
        changed = true;
        state->valid = false;
        if (!is_mepml) goto out;
        editor_org_clear_image_rows(buf);
        mscan_links_clear(editor);
        // Raw (BufferCore::mepml_raw): everything above cleared, nothing put
        // back -- the grammar's colours are all that is left.
        if (buf->mepml_raw) goto out;
    }
    {
        const MepmlDocument *doc = &entry->doc;
        buf->mepml_presentation = mepml_is_presentation(doc);
        // Rows of columns (\columns): each one's lines and its columns'.
        if (!s.patch) mscan_columns_build(buf, doc);
        s.n = (int)buf->lines.len;
        const int n = s.n;
        const bool page = editor_mepml_present_page_of(editor, &shown, &alts);
        if (!s.patch) {
            // A presented page's paper: its slide's `background`.
            MepmlHighlightContext ctx;
            ctx.title_page = false;
            mepml_element_init(&ctx.container);
            if (editor_mepml_present_context(editor, &ctx)) {
                editor_mepml_current_spans(editor, true);  // (the tree the chain hangs from)
                const MepmlComputed *pst = editor_mepml_chain_style(editor, 0, &ctx.container, 1);
                if (pst->background.kind != MEPML_COLOR_NONE) {
                    buf->mepml_page_bg.set = true;
                    mscan_hl(&pst->background, &buf->mepml_page_bg.hl);
                    buf->mepml_page_bg.alpha = pst->background.alpha;
                }
            }
            mepml_element_free(&ctx.container);
            // Terminals and programs running in this buffer's blocks: follow
            // each to its block, and give its results rows its screen.
            for (size_t i = 0; i < runs.len; i++) {
                const EditorMepmlRunRef *run = &runs.items[i];
                if (run->buffer_id != buffer_id) continue;
                const MepmlBlock *b = mscan_block_for_run(doc, str_view(&run->code), run->fence_row);
                if (!b) continue;
                editor_mepml_run_follow(editor, run->id, run->gui, b->code_line_start - 1, b->result_line_end);
                if (b->result_line_start >= 0 && b->result_line_end > b->result_line_start + 1) {
                    OrgLatexRender r;
                    org_latex_render_init(&r);
                    r.term_run = run->id;  // (ids are shared by terminal and program runs)
                    r.end_row = b->result_line_end - 1;
                    r.slots = run->rows;
                    mscan_html_row(&s, b->result_line_start + 1, &r);
                    org_latex_render_free(&r);
                }
            }
            // A presented slide: a program running in the document's block
            // shows its window under the slide's output fence for that block.
            if (page) {
                for (size_t i = 0; i < runs.len; i++) {
                    const EditorMepmlRunRef *run = &runs.items[i];
                    if (!run->gui || run->buffer_id != present_source) continue;
                    const int fence = editor_mepml_present_source_fence(editor, run->id);
                    for (size_t si = 0; si < shown.len; si++) {
                        if (shown.items[si].source_fence != fence || shown.items[si].live_fence < 0) continue;
                        const int view_fence = shown.items[si].live_fence + 1;  // the view's first row is the cursor's blank
                        for (size_t bi = 0; bi < doc->blocks.len; bi++) {
                            const MepmlBlock *b = &doc->blocks.items[bi];
                            if (b->kind != MEPML_BLOCK_CODE || b->code_line_start - 1 != view_fence) continue;
                            if (b->code_line_end < b->code_line_start) continue;
                            OrgLatexRender r;
                            org_latex_render_init(&r);
                            r.term_run = run->id;
                            r.end_row = b->code_line_end;
                            r.slots = run->rows;
                            mscan_html_row(&s, b->code_line_start, &r);
                            org_latex_render_free(&r);
                        }
                    }
                }
            }
            mscan_registries(&s, entry, conceal, pane_cols);
        }

        const EditorMepmlParse *spans_entry = editor_mepml_current_spans(editor, true);
        const MepmlSpans *spans = &spans_entry->spans;
        mscan_revealed(doc, cur_row, &revealed_rows);
        if (!s.patch) mscan_build_cards(editor, buffer_id);
        // The file's own line numbers down an include block's rows, so a
        // `lines=` range can be read off the block.
        for (size_t bi = 0; bi < doc->blocks.len; bi++) {
            const MepmlBlock *b = &doc->blocks.items[bi];
            if (b->origin.len > 0 || b->kind != MEPML_BLOCK_CODE || b->include.len == 0 || b->include_first < 1 ||
                b->code_line_end < b->code_line_start)
                continue;
            const int last_no = b->include_first + (b->code_line_end - b->code_line_start);
            Str digits = STR_INIT;
            str_appendf(&digits, "%d", last_no);
            const size_t width = digits.len;
            str_free(&digits);
            for (int r = b->code_line_start; r <= b->code_line_end && r < n; ++r) {
                if (!mscan_in_scope(&s, r)) continue;
                Str num = STR_INIT;
                str_appendf(&num, "%d", b->include_first + (r - b->code_line_start));
                Decoration d = mscan_deco(r, 0, 0);
                d.virt_overlay = true;
                d.virt_insert = true;
                mscan_spaces(&d.virt_text, (int)(width > num.len ? width - num.len : 0));
                str_append(&d.virt_text, str_view(&num));
                str_append_cstr(&d.virt_text, " \xe2\x94\x82 ");
                str_set(&d.virt_text_hl, SV_LIT("LineNr"));
                d.priority = 10;
                editor_buffer_add_decoration(buf, ns, &d);
                editor_decoration_free(&d);
                str_free(&num);
            }
        }
        for (size_t bi = 0; bi < doc->blocks.len; bi++) {
            const MepmlBlock *b = &doc->blocks.items[bi];
            if (b->origin.len == 0 && b->kind == MEPML_BLOCK_CITATION)
                for (int row = b->line_start; row <= b->line_end; ++row) mscan_set_add(&citation_rows, mscan_key(row));
        }
        // Inline formulas' alt texts (`\(x\)\alttext(...)`), each over its own source.
        if (!s.patch && conceal) {
            for (size_t bi = 0; bi < doc->blocks.len; bi++) {
                const MepmlBlock *b = &doc->blocks.items[bi];
                if (b->origin.len > 0) continue;
                mscan_alt_walk(&s, b, &b->inlines);
                mscan_alt_walk(&s, b, &b->caption_inlines);
                for (size_t i = 0; i < b->items.len; i++) mscan_alt_walk(&s, b, &b->items.items[i].content);
                for (size_t r = 0; r < b->rows.len; r++)
                    for (size_t c = 0; c < b->rows.items[r].len; c++) mscan_alt_walk(&s, b, &b->rows.items[r].items[c].content);
            }
        }
        // A presented slide's alt texts: their lines are not on the page, so
        // each is hung on the block that ends where what it describes does.
        if (!s.patch && conceal && page) {
            for (size_t i = 0; i < alts.len; i++) {
                const int row = alts.items[i].line + 1;  // (the view's lines start with a blank one)
                for (size_t bi = 0; bi < doc->blocks.len; bi++) {
                    const MepmlBlock *b = &doc->blocks.items[bi];
                    if (b->origin.len > 0 || row < b->line_start || row > b->line_end) continue;
                    editor_mepml_alt_note_add(buf, b->line_start, b->line_end, -1, -1, str_view(&alts.items[i].text), -1, -1);
                    break;
                }
            }
        }
        // Slide titles (their first heading), for the "Slide N" rule.
        mepml_slides(doc, n, &slides);
        for (size_t bi = 0; bi < doc->blocks.len; bi++) {
            const MepmlBlock *b = &doc->blocks.items[bi];
            if (b->origin.len > 0 || b->kind != MEPML_BLOCK_TABLE) continue;
            for (int row = b->line_start; row <= (b->rows_end >= 0 ? b->rows_end : b->line_end); ++row) {
                if ((b->caption_line >= 0 && row >= b->caption_line && row <= b->caption_line_end) ||
                    (b->alt_line >= 0 && row >= b->alt_line && row <= b->alt_line_end))
                    continue;
                mscan_set_add(&table_rows, mscan_key(row));
                if (conceal && row != cur_row) mscan_set_add(&table_layout_rows, mscan_key(row));
            }
        }
        // Concealed markup right at the open edge of a GFM row -- `~setosa~
        // | 1.46` has no leading pipe to draw it on -- is left to the table
        // layout, which draws the missing pipe in the markup's place.
        for (size_t i = 0; i < spans->len; i++) {
            const MepmlSpan *sp = &spans->items[i];
            if (!mscan_in_scope(&s, sp->line)) continue;
            if (!sp->markup || (sp->style & (MEPML_STYLE_MATH | MEPML_STYLE_DIRECTIVE)) ||
                !mscan_set_has(&table_layout_rows, mscan_key(sp->line)))
                continue;
            const StrView line = mscan_line(buf, sp->line);
            MepmlIntPairs cells = {NULL, 0, 0};
            mepml_table_cells(line, &cells);
            if (cells.len > 0) {
                int first = cells.items[0].first, last = cells.items[cells.len - 1].second;
                const bool lead = first > 0 && line.ptr[first - 1] == '|';
                const bool trail = last < (int)line.len && line.ptr[last] == '|';
                while (first < last && mscan_is_blank(line.ptr[first])) ++first;
                while (last > first && mscan_is_blank(line.ptr[last - 1])) --last;
                if ((!lead && sp->col_start == first) || (!trail && sp->col_end == last))
                    mscan_set_add(&table_edge_markup, mscan_pair(sp->line, sp->col_start));
            }
            free(cells.items);
        }

        // How each span looks is the style the sheets compute for its element
        // (docs/mepml-spec/rendering.md): nothing below decides a colour, a
        // weight, a size or a generated word of its own.
        const EditorMepmlParse *styles = editor_mepml_current_styles(editor, true);
        MscanSpanPass pass;
        pass.styles = styles;
        pass.paths = &editor_mepml_current_spans(editor, true)->paths;
        pass.revealed_rows = &revealed_rows;
        pass.table_rows = &table_rows;
        pass.table_layout_rows = &table_layout_rows;
        pass.table_edge_markup = &table_edge_markup;
        pass.citation_rows = &citation_rows;
        pass.slides = &slides;
        pass.cur_row = cur_row;
        pass.conceal = conceal;
        pass.text_width = text_width;
        pass.buffer_cols = buffer_cols;
        for (size_t i = 0; i < spans->len; i++) {
            const MepmlSpan *sp = &spans->items[i];
            if (sp->line < 0 || sp->line >= n || !mscan_in_scope(&s, sp->line)) continue;
            mscan_span(&s, &pass, sp);
        }

        if (!s.patch) {
            if (conceal) mscan_table_layout(editor, buffer_id, spans_entry, &table_layout_rows, &table_edge_markup, ns, NULL);
            mscan_fit_cards(editor, buf, buffer_id);
        } else if (intmap_len(&patch_tables) > 0 && conceal) {
            // Replace just these tables' grids and picture rows.
            OrgTableGridList *grids = mscan_grids(editor, buffer_id, true);
            size_t w = 0;
            for (size_t i = 0; i < grids->len; i++) {
                if (mscan_set_has(&patch_tables, mscan_key(grids->items[i].start_row))) {
                    org_table_grid_free(&grids->items[i]);
                    continue;
                }
                grids->items[w++] = grids->items[i];
            }
            grids->len = w;
            for (size_t bi = 0; bi < doc->blocks.len; bi++) {
                const MepmlBlock *b = &doc->blocks.items[bi];
                if (b->origin.len == 0 && b->kind == MEPML_BLOCK_TABLE && mscan_set_has(&patch_tables, mscan_key(b->line_start)))
                    for (int r = b->line_start; r <= b->line_end; ++r) {
                        editor_org_row_map_remove(&buf->mepml_table_images, r, mepml_table_image_row_entry_free);
                        mscan_wrap_row_erase(editor, r);
                    }
            }
            mscan_table_layout(editor, buffer_id, spans_entry, &table_layout_rows, &table_edge_markup, ns, &patch_tables);
            mscan_fit_cards(editor, buf, buffer_id);
            changed = true;
        }

        // Callouts get a coloured bar in the sign column on every line.
        for (size_t bi = 0; bi < doc->blocks.len; bi++) {
            const MepmlBlock *b = &doc->blocks.items[bi];
            if (b->origin.len > 0 || b->kind != MEPML_BLOCK_CALLOUT) continue;
            // The bar is the callout's own colour.
            const MepmlComputed *cs = mscan_rendered(styles, mscan_block_node(styles, bi));
            Str bar = STR_INIT;
            if (cs && cs->has_color) mscan_hl(&cs->color, &bar);
            else str_set(&bar, SV_LIT("Blue"));
            for (int row = b->line_start; row <= b->line_end; ++row) {
                if (!mscan_in_scope(&s, row)) continue;
                Decoration d = mscan_deco(row, 0, 0);
                d.whole_line = true;
                str_set(&d.sign_shape, SV_LIT("bar"));
                str_set(&d.sign_hl, str_view(&bar));
                mscan_add(&s, &d);
            }
            str_free(&bar);
        }

        // Document headers (runs of `//?` lines). The card behind them comes
        // from the block cards; the cursor's row shows its raw line. (Never
        // holds the cursor in a patch; its fold summaries are the full scan's.)
        if (!s.patch) {
            editor_mepml_header_runs(doc, &header_runs);
            for (size_t i = 0; i < header_runs.len; i++) mscan_header(&s, doc, styles, &header_runs.items[i], conceal, cur_row);
        }

        // Diagnostics: an underline on the offending columns; the message
        // itself only on the cursor's row, where it is being asked about.
        for (size_t i = 0; own_diagnostics && i < doc->diagnostics.len; i++) {
            const MepmlDiagnostic *dg = &doc->diagnostics.items[i];
            if (dg->line < 0 || dg->line >= n || !mscan_in_scope(&s, dg->line)) continue;
            const char *group = dg->severity == MEPML_SEVERITY_ERROR ? "Error" : "Warn";
            Decoration u = mscan_deco(dg->line, dg->col_start, mscan_max(dg->col_end, dg->col_start + 1));
            u.underline = true;
            str_set(&u.hl_group, sv_from_cstr(group));
            mscan_add(&s, &u);
            if (dg->line == cur_row) {
                Decoration m = mscan_deco(dg->line, 0, 0);
                str_set(&m.virt_text, SV_LIT("  "));
                str_append(&m.virt_text, str_view(&dg->message));
                str_set(&m.virt_text_hl, sv_from_cstr(group));
                m.virt_text_eol = true;
                editor_buffer_add_decoration(buf, ns, &m);
                editor_decoration_free(&m);
            }
        }

        // What each row conceals (BufferCore::mepml_row_conceal), as DrawPane
        // will collapse it: the overlays that stand a span down to its
        // replacement.
        {
            if (!s.patch) editor_org_row_map_clear(&buf->mepml_row_conceal, mepml_conceal_entry_free);
            for (size_t i = 0; i < intmap_len(&s.patch_rows); i++)
                editor_org_row_map_remove(&buf->mepml_row_conceal, (int)(int64_t)intmap_key_at(&s.patch_rows, i),
                                          mepml_conceal_entry_free);
            IntMap unmeasured;
            mscan_set_init(&unmeasured);
            const DecorationList *found = editor_decorations_find(&buf->decorations, ns);
            for (size_t i = 0; found && i < found->len; i++) {
                const Decoration *d = &found->items[i];
                if (!mscan_in_scope(&s, d->row)) continue;
                if (d->whole_line || !d->virt_overlay || (d->virt_text.len == 0 && !d->conceal) || d->virt_text_eol) continue;
                if (d->col_end <= d->col_start) continue;
                if (d->virt_family.len > 0) {
                    mscan_set_add(&unmeasured, mscan_key(d->row));
                    continue;
                }
                int cp = mscan_codepoints(str_view(&d->virt_text));
                if (d->virt_scale != 1.0f) cp = mscan_styled_cols(cp, d->virt_scale);
                editor_mepml_conceal_add(buf, d->row, d->col_start, d->col_end, cp);
            }
            for (size_t i = 0; i < intmap_len(&unmeasured); i++)
                editor_org_row_map_remove(&buf->mepml_row_conceal, (int)(int64_t)intmap_key_at(&unmeasured, i),
                                          mepml_conceal_entry_free);
            intmap_free(&unmeasured);
            for (size_t i = 0; i < intmap_len(&buf->mepml_row_conceal); i++) {
                const int row = ((const MepmlConcealEntry *)intmap_value_at(&buf->mepml_row_conceal, i))->row;
                if (mscan_in_scope(&s, row)) editor_mepml_conceal_sort_row(buf, row);
            }
        }

        EditorMepmlParse *now = editor_mepml_parse_entry(editor, buffer_id, buf, true);
        state->valid = true;
        state->doc = now;
        state->generation = now->generation;
        state->ns = ns;
        state->own_diagnostics = own_diagnostics;
        state->conceal = conceal;
        state->images = images;
        state->text_width = text_width;
        state->pane_cols = pane_cols;
        state->buffer_cols = buffer_cols;
        state->cur_row = cur_row;
        state->view = buf->mepml_view;
        state->table_math_gen = buf->mepml_table_math_gen;
        str_set(&state->sheet_signature, str_view(&sheet_signature));
        const DecorationList *after = editor_decorations_find(&buf->decorations, ns);
        state->deco_count = after ? after->len : 0;
    }
out:
    str_free(&sheet_signature);
    intmap_free(&s.patch_rows);
    intmap_free(&patch_tables);
    editor_mepml_run_refs_free(&runs);
    array_free(&shown);
    mepml_line_texts_free(&alts);
    mepml_slides_free(&slides);
    editor_mepml_header_runs_free(&header_runs);
    intmap_free(&revealed_rows);
    intmap_free(&citation_rows);
    intmap_free(&table_layout_rows);
    intmap_free(&table_rows);
    intmap_free(&table_edge_markup);
    return changed;
}

void editor_mepml_scan(EditorState *editor, int ns, bool own_diagnostics) {
    editor_mepml_memo_enter(editor);
    const bool changed = mscan_run(editor, ns, own_diagnostics);
    editor_mepml_memo_leave(editor);
    if (changed) editor_mepml_host_layout_changed(editor, editor_mepml_host_current_buffer(editor));
}

// --- Columns ----------------------------------------------------------------------------

// Whether row `row`'s text starts (after blanks) with `what`.
static bool mscan_row_starts(const BufferCore *buf, int row, const char *what) {
    const StrView l = mscan_line(buf, row);
    const size_t at = mscan_skip_blank(l, 0);
    return at < l.len && sv_starts_with(sv_tail(l, at), sv_from_cstr(what));
}

void editor_mepml_columns_place(const EditorState *editor, BufferCore *buf, int pane_cols, int cursor_row, bool plain,
                                const EditorMepmlPaneRows *rows) {
    editor_org_row_map_clear(&buf->mepml_col_place, mepml_row_plain_entry_free);
    editor_org_row_map_clear(&buf->mepml_col_pad, mepml_row_plain_entry_free);
    // (As written -- raw, plain, or with concealment off -- the source is
    // shown line under line.)
    if (buf->mepml_columns.len == 0 || buf->mepml_raw || plain || !editor->org_conceal_visible_) return;
    const int kGap = 2, kNarrowest = 12;
    const int total = pane_cols - 1;
    const int line_count = (int)buf->lines.len;
    for (size_t bk = 0; bk < buf->mepml_columns.len; bk++) {
        const MepmlColumnsBlock *blk = &buf->mepml_columns.items[bk];
        // The block as it was scanned (an edit since may have moved it).
        if (blk->start_row < 0 || blk->end_row >= line_count || !mscan_row_starts(buf, blk->start_row, "\\columns(") ||
            !mscan_row_starts(buf, blk->end_row, ")"))
            continue;
        // The cursor in it: shown as written, one column after another.
        if (cursor_row >= blk->start_row && cursor_row <= blk->end_row) continue;
        // (A closed fold is one line where it is: fine inside one column,
        // not across the lines the layout hangs on.)
        bool sound = true;
        for (size_t fi = 0; fi < buf->folds.len; fi++) {
            const FoldSpan *f = &buf->folds.items[fi];
            if (!f->closed || f->start_row > blk->end_row || f->end_row < blk->start_row) continue;
            bool inside = false;
            for (size_t k = 0; k < blk->columns.len; k++)
                inside = inside || (f->start_row > blk->columns.items[k].first_row && f->end_row < blk->columns.items[k].last_row);
            sound = sound && inside;
        }
        int next = blk->start_row + 1;
        for (size_t k = 0; k < blk->columns.len; k++) {
            const MepmlColumn *c = &blk->columns.items[k];
            if (c->first_row != next || c->last_row < c->first_row || c->last_row >= blk->end_row ||
                !mscan_row_starts(buf, c->first_row, "\\column(") || !mscan_row_starts(buf, c->last_row, ")"))
                sound = false;
            next = c->last_row + 1;
        }
        if (!sound || next != blk->end_row) continue;
        MepmlInts widths = {NULL, 0, 0};
        mscan_columns_widths(blk, total, kGap, &widths);
        int narrowest = widths.len ? widths.items[0] : 0;
        for (size_t k = 1; k < widths.len; k++) narrowest = mscan_min(narrowest, widths.items[k]);
        if (widths.len == 0 || narrowest < kNarrowest) {
            free(widths.items);
            continue;
        }
        int x = 0;
        for (size_t k = 0; k < blk->columns.len; ++k) {
            for (int r = blk->columns.items[k].first_row; r <= blk->columns.items[k].last_row; ++r) {
                MepmlColumnPlaceEntry *pl = editor_org_row_map_put(&buf->mepml_col_place, r, sizeof(MepmlColumnPlaceEntry),
                                                                   mepml_column_place_entry_init, NULL);
                pl->value.x_cols = x;
                pl->value.w_cols = widths.items[k];
                pl->value.block_start = blk->start_row;
                pl->value.block_end = blk->end_row;
                pl->value.drawn_cols = -1;
            }
            x += widths.items[k] + kGap;
        }
        for (size_t i = 0; i < blk->prose_rows.len; i++) {
            const int r = blk->prose_rows.items[i];
            MepmlColumnPlaceEntry *pl = editor_org_row_map_get(&buf->mepml_col_place, r);
            if (pl) pl->value.drawn_cols = mepml_prose_columns(mscan_line(buf, r));
        }
        // Each column's height, walked the way every slot walker walks.
        // (All of them before any move is set: a move is part of what a row
        // measures.)
        int *heights = xcalloc(blk->columns.len, sizeof *heights);
        for (size_t k = 0; k < blk->columns.len; k++) {
            int h = 0;
            for (int r = blk->columns.items[k].first_row; r <= blk->columns.items[k].last_row; r = rows->next_row(rows->ctx, r))
                h += rows->row_slots(rows->ctx, r);
            heights[k] = h;
        }
        for (size_t k = 0; k + 1 < blk->columns.len; ++k)
            ((MepmlRowIntEntry *)editor_org_row_map_put(&buf->mepml_col_pad, blk->columns.items[k + 1].first_row,
                                                        sizeof(MepmlRowIntEntry), mepml_row_int_entry_init, NULL))
                ->value = -heights[k];
        int tallest = heights[0];
        for (size_t k = 1; k < blk->columns.len; k++) tallest = mscan_max(tallest, heights[k]);
        const int last_h = heights[blk->columns.len - 1];
        if (tallest != last_h)
            ((MepmlRowIntEntry *)editor_org_row_map_put(&buf->mepml_col_pad, blk->end_row, sizeof(MepmlRowIntEntry),
                                                        mepml_row_int_entry_init, NULL))
                ->value = tallest - last_h;
        // (The closing line is part of the row of columns, at full width: a
        // view whose top is there still draws the columns above it.)
        MepmlColumnPlaceEntry *end = editor_org_row_map_put(&buf->mepml_col_place, blk->end_row, sizeof(MepmlColumnPlaceEntry),
                                                            mepml_column_place_entry_init, NULL);
        end->value.x_cols = 0;
        end->value.w_cols = total;
        end->value.block_start = blk->start_row;
        end->value.block_end = blk->end_row;
        end->value.drawn_cols = -1;
        free(heights);
        free(widths.items);
    }
}
