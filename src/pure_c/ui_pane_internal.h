#ifndef MEP_PURE_C_UI_PANE_INTERNAL_H
#define MEP_PURE_C_UI_PANE_INTERNAL_H

// Shared layout and drawing state for the pane rendering passes.

#include "ui_state.h"

// What DrawPane has worked out about the pane before it draws anything:
// its rect, its buffer and every session the buffer may have, and the
// header metrics. Built once per DrawPane call (after the header colour
// is final) and handed to the pieces DrawPane is split into, which bind
// the members they use to locals of the same names.
// (C++ `const Pane &pane` / `const Buffer &buf` are pointers here.)
typedef struct PaneFrame {
    const Pane *pane;
    float x;
    float y;
    float w;
    float h;
    bool is_active;
    bool presenting;
    GfxColor page_bg;
    int line_height;
    int bar_unit;
    int header_h;
    float font_size;
    const Buffer *buf;
    GfxColor header_bg;
    const EditorTerminalSession *term_sess;
    const ImageSession *img_sess;
    ImageEditorSession *imgedit_sess;
    bool imgedit_active;
    const PdfSession *pdf_sess;
    VideoSession *video_sess;
    MusicSession *music_sess;
    YoutubeSession *youtube_sess;
    Model3DSession *model3d_sess;
    int sidebar_pane_id;
    const OfficeSession *office_sess;
    const SheetSession *sheet_sess;
    const HtmlSession *html_sess;
    const KanbanSession *kanban_sess;
    const GanttSession *gantt_sess;
} PaneFrame;

// DrawPane's header: the filename label or per-pane buffer-tab strip,
// session labels, and the docked header controls.
void DrawPaneHeader(const PaneFrame *pf);
// DrawPane's PDF content (pdf_sess with pages).
void DrawPdfContent(const PaneFrame *pf, float content_y, float content_h);
// DrawPane's office-document content (office_sess).
void DrawOfficeContent(const PaneFrame *pf, float content_y, float content_h);
// DrawPane's spreadsheet content (sheet_sess).
void DrawSheetContent(const PaneFrame *pf, float content_y, float content_h);
void DrawHtmlPaneContent(const PaneFrame *pf, float content_y, float content_h);

// --- DrawTextPane's shared state (C++ lines 3595-3736) ---------------------

typedef struct NbCellBox {
    GfxRectangle rect;
    NbCellType type;
    bool active;
} NbCellBox;
typedef ARRAY(NbCellBox) NbCellBoxList;

// Defaults: all zero/false/NULL (C++ default member initializers).
typedef struct OrgCardBox {
    GfxRectangle rect;
    GfxRectangle header; // the meta/`#+begin_` band the title bar replaces
    GfxRectangle footer; // the `#+end_` row, blanked to the card's floor
    bool conceal_header;
    bool conceal_footer;
    bool active; // the cursor is somewhere inside this block
    bool is_src;
    // Collapsed by its own fold (OrgBlockCard::fold_row): the whole
    // box is the title bar, over the fold's one summary row.
    bool folded;
    int folded_rows;
    const OrgBlockCard *card;
    // Inside a mepml slide's card: that card's right edge and wash,
    // laid back over whatever this one paints opaque.
    float slide_right;
    GfxColor slide_wash; // {0, 0, 0, 0}
} OrgCardBox;
typedef ARRAY(OrgCardBox) OrgCardBoxList;

// Owns `text` (OrgCardEolTextListFree frees a list of them).
typedef struct OrgCardEolText {
    size_t box; // index into org_card_boxes
    Str text;
    GfxColor color;
    float y;        // the row's own top edge, not the card's
    bool on_header; // header band (vs. the `#+end_` footer row): which wash the fallback band uses
} OrgCardEolText;
typedef ARRAY(OrgCardEolText) OrgCardEolTextList;
static inline void OrgCardEolTextListFree(OrgCardEolTextList *l) {
    for (size_t i = 0; i < l->len; i++)
        str_free(&l->items[i].text);
    array_free(l);
}

// Defaults: all zero/false.
typedef struct OrgTableRule {
    GfxRectangle rect;
    bool horizontal;
    // Horizontal rules only: the band wash to lay back over the
    // opaque cover that hides the `|---+---|` dashes, and which of
    // the box's corners that band sits in (a table can both begin
    // and end on a rule row).
    GfxColor wash;
    bool round_top, round_bot;
    // The rule's own colour when its table gives one (a mepml
    // `table::rule`).
    bool colored;
    GfxColor color;
} OrgTableRule;
typedef ARRAY(OrgTableRule) OrgTableRuleList;

// Defaults: all zero/false.
typedef struct OrgTableConceal {
    GfxRectangle rect;
    GfxColor wash;
    bool round_top, round_bot;
    bool inset_l, inset_r; // which end of the band meets a rounded corner
} OrgTableConceal;
typedef ARRAY(OrgTableConceal) OrgTableConcealList;

// Defaults: all zero/false.
typedef struct OrgTableBox {
    GfxRectangle rect;
    bool active; // the cursor is inside this table: a brighter border, as a card gets
} OrgTableBox;

// std::pair<size_t, bool> (org_card_concealed_rows' value).
typedef struct OrgCardConcealedRow {
    size_t first;
    bool second;
} OrgCardConcealedRow;

typedef ARRAY(GfxColor) UiPaneColorList;             // std::vector<gfx::Color>
// A row's highlight spans (HighlightRow) in its decoration list: an inert
// Decoration with this id, standing where they paint. ui_pane_next_deco
// gives them one at a time.
enum { UI_PANE_SPANS_ID = -2 };
typedef struct UiPaneSpans {
    Decoration at;
    const DecorationList *list;
    const HighlightRow *row;
} UiPaneSpans;

typedef ARRAY(const Decoration *) UiPaneDecoPtrList; // std::vector<const Decoration *>

// C++ `static const std::vector<const Decoration *> kNoDecos;`
typedef struct UiPaneDecoWalk {
    size_t next, span;
    Decoration scratch;
} UiPaneDecoWalk;

/** @brief The list's next decoration in painting order (valid until the next call), or NULL. */
static inline const Decoration *ui_pane_next_deco(const UiPaneDecoPtrList *list, UiPaneDecoWalk *walk) {
    while (walk->next < list->len) {
        const Decoration *d = list->items[walk->next];
        if (d->id != UI_PANE_SPANS_ID) {
            ++walk->next;
            return d;
        }
        const UiPaneSpans *spans = (const UiPaneSpans *)(const void *)d;
        if (walk->span < spans->row->len) {
            walk->scratch = editor_decorations_span(spans->list, d->row, &spans->row->items[walk->span++]);
            return &walk->scratch;
        }
        walk->span = 0;
        ++walk->next;
    }
    return NULL;
}

static const UiPaneDecoPtrList kNoDecos = {0};

// DrawTextPane's state shared between its phases (TextPaneLayout,
// CollectOrgOverlays, DrawTextRows, DrawTextPostPasses). Each phase binds
// the members it uses to references of the original local names.
//
// C mapping: `const Pane &pane` / `const Buffer &buf` are pointers;
// ScopeGuideView -> const UiScopeGuideList * (NULL = empty). The maps are
// IntMaps (int keys; a pointer key is (uint64_t)(uintptr_t)ptr); each
// comment names the value type. ORDER: the C++ unordered_maps/sets iterate
// in libstdc++ order, the IntMaps in insertion order: whoever iterates one
// where order shows in output must note it. Initialise with
// TEXT_PANE_CTX_INIT (then set pane/buf) and free with TextPaneCtxFree.
typedef struct TextPaneCtx {
    float x;
    float y;
    float w;
    float h;
    bool is_active;
    bool presenting;
    GfxColor page_bg;
    int line_height;
    float content_y;
    float content_h;
    const Pane *pane;
    const Buffer *buf;
    // Captured inside the is_active cursor block below, consumed after
    // EndScissorMode() -- see the hover-tooltip comment down there.
    float hover_cursor_x;
    float hover_cursor_y;
    float hover_cursor_row_top;
    bool hover_cursor_valid;
    // Columns an insertion (Decoration::virt_insert) on the cursor's row
    // pushes its text right by, ahead of the cursor: set by the row loop,
    // applied to the caret drawn after it from the raw column.
    int cursor_insert_shift;
    bool hover_cursor_prefer_above;
    int visible_lines;
    bool draw_footer;
    float number_w;
    float text_x;
    int wrap_cols;
    const NotebookSession *nb_sess;
    int draw_first_row;
    int draw_first_slot;
    const UiScopeGuideList *all_scope_guides; // ScopeGuideView (NULL = empty)
    NbCellBoxList nb_cell_boxes;
    bool has_selection;
    bool linewise_selection;
    bool block_selection;
    CursorPos sel_start;
    CursorPos sel_end;
    int block_top;
    int block_bottom;
    int block_left;
    int block_right;
    OrgCardBoxList org_card_boxes;
    OrgCardEolTextList org_card_eol_texts;
    IntMap org_card_concealed_rows; // int -> OrgCardConcealedRow
    IntMap org_card_folded_rows;    // unordered_set<int>: int -> char (unused)
    IntMap org_card_row_wash;       // int -> UiPaneColorList (owned)
    OrgTableRuleList org_table_rules;
    OrgTableConcealList org_table_conceals;
    IntMap org_table_boxes;  // const OrgTableGrid * -> OrgTableBox
    IntMap org_table_of_row; // int -> const OrgTableGrid *
    IntMap org_table_stripe; // int -> int
    float org_table_corner;
    bool is_org_buffer;
    bool is_mepml_buffer;
    bool is_heading_buffer;
    bool org_plain;
    bool show_org_images;
    bool show_org_latex;
    bool show_org_conceal;
    bool show_org_head_scale;
    bool show_org_table_wrap;
    int latex_cursor_row;
    UiScopeGuideList scope_guides;
    IntMap decos_by_row; // int -> UiPaneDecoPtrList (owned)
    ARRAY(UiPaneSpans *) span_blocks; // what the lists' spans entries point at (owned)
    int row;
    float pane_text_x_left;
    float pane_w;
    int pane_wrap_cols;
    float text_x_left;
    bool row_clipped;
    float cursor_row_shift;
    GfxVector2 alt_mouse;
    int alt_hover_row;
    int alt_hover_col;
} TextPaneCtx;

#define TEXT_PANE_CTX_INIT                                                                                             \
    {.org_card_concealed_rows = UI_INTMAP_INIT(OrgCardConcealedRow),                                                   \
     .org_card_folded_rows = UI_INTMAP_INIT(char),                                                                     \
     .org_card_row_wash = UI_INTMAP_INIT(UiPaneColorList),                                                             \
     .org_table_boxes = UI_INTMAP_INIT(OrgTableBox),                                                                   \
     .org_table_of_row = UI_INTMAP_INIT(const OrgTableGrid *),                                                         \
     .org_table_stripe = UI_INTMAP_INIT(int),                                                                          \
     .decos_by_row = UI_INTMAP_INIT(UiPaneDecoPtrList)}

// What ~TextPaneCtx did: frees every owned list and map.
static inline void TextPaneCtxFree(TextPaneCtx *tp) {
    array_free(&tp->nb_cell_boxes);
    array_free(&tp->org_card_boxes);
    OrgCardEolTextListFree(&tp->org_card_eol_texts);
    intmap_free(&tp->org_card_concealed_rows);
    intmap_free(&tp->org_card_folded_rows);
    for (size_t i = 0; i < intmap_len(&tp->org_card_row_wash); i++)
        array_free((UiPaneColorList *)intmap_value_at(&tp->org_card_row_wash, i));
    intmap_free(&tp->org_card_row_wash);
    array_free(&tp->org_table_rules);
    array_free(&tp->org_table_conceals);
    intmap_free(&tp->org_table_boxes);
    intmap_free(&tp->org_table_of_row);
    intmap_free(&tp->org_table_stripe);
    array_free(&tp->scope_guides);
    for (size_t i = 0; i < intmap_len(&tp->decos_by_row); i++)
        array_free((UiPaneDecoPtrList *)intmap_value_at(&tp->decos_by_row, i));
    intmap_free(&tp->decos_by_row);
    for (size_t i = 0; i < tp->span_blocks.len; i++) free(tp->span_blocks.items[i]);
    array_free(&tp->span_blocks);
}

// ---------------------------------------------------------------------------
// Text rendering phases share state for the duration of a single pane draw.
int TextPaneRowSlot(const TextPaneCtx *tp, int target);
void TextPaneUnclipRow(TextPaneCtx *tp);
void TextPaneCoverCardWash(TextPaneCtx *tp, int row, float x, float y, float w, float h);
void TextPaneDrawOrgTableBand(TextPaneCtx *tp, GfxRectangle b, bool round_top, bool round_bot, bool inset_l,
                              bool inset_r, GfxColor c);
void TextPaneDrawTabStrip(TextPaneCtx *tp, const MepmlTabRow *tr, float top, float left, const EdIntList *lines);
void TextPaneLayout(TextPaneCtx *tp);
void CollectOrgOverlays(TextPaneCtx *tp);
typedef struct TextRowLayout {
    float ly, row_block_y;
    int row_block_h, row_body_h, row_pitch, row_wrap_cols, row_wrap_slots;
    InlineMathPad row_math_pad;
    const OrgTableWrapRow *tbl_wrap;
    bool tbl_wrap_runs, plain_row, row_in_column, row_bg_plain, ghost;
    int latex_reveal_cursor;
} TextRowLayout;
void TextPaneLineNumber(const TextPaneCtx *tp, bool row_in_column, int num_row, float num_ly);
int TextPaneDrawLine(TextPaneCtx *tp, const TextRowLayout *layout);
void DrawTextRows(TextPaneCtx *tp);
GfxColor TextPaneCardColor(OrgCardColor c, GfxColor fallback);
void TextPaneDrawCards(TextPaneCtx *tp);
void DrawTextPostPasses(TextPaneCtx *tp);

#endif // MEP_PURE_C_UI_PANE_INTERNAL_H
