#include "ui_pane_internal.h"
#include "editor_bridge.h"
#include <stdlib.h>

static int max_int(int a, int b) {
    return a > b ? a : b;
}
static int min_int(int a, int b) {
    return a < b ? a : b;
}
static int clamp_row(int row, int rows) {
    return max_int(0, min_int(row, rows));
}
static float notebook_top(const TextPaneCtx *tp, const int *prefix, int scroll, int rows, int row) {
    return tp->content_y + (float)(prefix[clamp_row(row, rows)] - prefix[scroll]) * (float)tp->line_height;
}

void TextPaneLayout(TextPaneCtx *tp) {
    const Pane *pane = tp->pane;
    const Buffer *buf = tp->buf;
    tp->visible_lines = max_int(1, (int)(tp->content_h / (float)(tp->line_height)));

    // Buffer::footer_hint takes the bottom row away from the text (drawn
    // after the rows below), so the cursor can never scroll under it.
    tp->draw_footer = buf->footer_hint.len && tp->visible_lines > 1;
    if (tp->draw_footer) tp->visible_lines--;

    // Sign column: one character wide, *always* reserved (unlike
    // tp->number_w below) for git/LSP-diagnostic/DAP-breakpoint/todo signs
    // (Decoration::sign, set via mep.deco_add) and fold markers, so
    // those stay visible even with both :set number and :set
    // relativenumber off. Previously this whole gutter only existed at
    // all once :set number had reserved it, so every sign-producing
    // feature was invisible unless line numbers happened to be on too.
    // (A presented slide has no gutter at all: no git or diagnostic signs.)
    float sign_w = tp->presenting ? 0.0f : g_char_width;
    // :set number/relativenumber -- a right-aligned gutter wide enough
    // for the buffer's largest line number plus one trailing space,
    // drawn once here and used to shift every other tp->x-coordinate below
    // (selection highlight, cursor, and the line text itself) rather
    // than threading it through each of them individually.
    tp->number_w = 0.0f;
    if ((ed_show_line_numbers(&g_editor) || ed_show_relative_numbers(&g_editor)) && !buf->hide_line_numbers) {
        int digits = 1;
        for (int n = (int)buf->lines.len; n >= 10; n /= 10)
            digits++;
        tp->number_w = (float)(digits + 1) * g_char_width;
    }
    float gutter_w = sign_w + tp->number_w;
    tp->text_x = tp->x + kMarginX + gutter_w;

    // :set wrap/nowrap -- how many monospace columns of text fit between
    // the gutter and the pane's right edge, i.e. the soft-wrap budget for
    // every plain text row below. 0 means "wrap is off": every column-
    // wrapping helper below (WrapPos/ForEachWrapPiece, further down this
    // file) already treats <=0 as "draw this row/span as one unwrapped
    // piece", which is exactly the pre-wrap-feature behavior -- so nothing
    // downstream needs a separate "is wrap on" branch of its own. Computed
    // up here (moved ahead of its old position further down) so it can
    // reach Editor::UpdateScrollForPane, which needs the same budget to
    // keep the cursor's own wrapped row from scrolling half off-screen.
    tp->wrap_cols = 0;
    if (ed_wrap(&g_editor) && !buf->no_wrap) {
        float avail_w = tp->x + tp->w - tp->text_x - kMarginX;
        tp->wrap_cols = max_int(1, (int)(avail_w / g_char_width));
    }

    // Jupyter notebook buffer (Editor::notebooks_): rescans the cell
    // markers and rebuilds the per-row output-block heights FIRST, so
    // UpdateScrollForPane just below, this pane's row loop, and its
    // RowSlot cursor lookup all see one agreed layout for this frame
    // (Editor::NotebookTrailingSlots). nullptr for every other buffer.
    ed_set_render_char_metrics(&g_editor, (double)(g_char_width), (double)(tp->line_height));
    tp->nb_sess = ed_notebook_refresh(&g_editor, pane->buffer_id);

    // Pane::text_cols: the same column budget, but reported whether or not
    // wrap is on (Lua's own hard-wrapping readers want the width either way).
    ed_set_pane_text_cols(&g_editor, pane->id,
                          max_int(1, (int)((tp->x + tp->w - tp->text_x - kMarginX) / g_char_width)));
    // mepml's rows of columns (\columns), laid out for this pane before
    // anything measures a row: which are set side by side, and where
    // (Buffer::mepml_col_place / mepml_col_pad).
    ed_mepml_columns_place(&g_editor, pane, buf, tp->wrap_cols);
    ed_update_scroll_for_pane(&g_editor, pane->id, tp->visible_lines, tp->wrap_cols);
    // A view whose top row is inside a row of columns set side by side
    // starts drawing at that row's first line, above the pane: the other
    // columns' rows beside the top one are on screen too. Every walker
    // below starts from here rather than from pane->scroll_row.
    tp->draw_first_row = pane->scroll_row;
    tp->draw_first_slot = 0;
    const MepmlColumnPlaceEntry *pl = editor_org_row_map_get(&buf->mepml_col_place, pane->scroll_row);
    if (pl && pl->value.block_start < pane->scroll_row) {
        tp->draw_first_row = pl->value.block_start;
        tp->draw_first_slot =
            -ed_pane_slots_between(&g_editor, pane, buf, tp->draw_first_row, pane->scroll_row, tp->wrap_cols);
    }
    gfx_begin_scissor_mode((int)(tp->x), (int)(tp->content_y), (int)(tp->w), (int)(tp->content_h));

    // Sub-row scroll offset (Pane::scroll_sub, set by
    // Editor::ScrollFigureStep): how many of the top row's own visual
    // slots are scrolled off above the pane-> Nonzero only part-way
    // through a tall org figure -- and rather than teach each of the
    // walkers below about a partial top row, it is applied once, here, as
    // a shift of the whole slot grid they share: tp->content_y moves up by
    // that many line-heights while tp->content_h grows by the same amount, so
    // `tp->content_y + tp->content_h` -- the bottom edge every off-screen cull
    // below compares against -- doesn't move, and tp->visible_lines grows to
    // match so the row loop keeps drawing down to that same last pixel.
    // The scissor above was begun from the *unshifted* tp->content_y, so the
    // figure's scrolled-off part is clipped rather than spilling up into
    // the pane header.
    if (pane->scroll_sub > 0) {
        const float sub_px = (float)(pane->scroll_sub * tp->line_height);
        tp->content_y -= sub_px;
        tp->content_h += sub_px;
        tp->visible_lines += pane->scroll_sub;
    }

    // Scope guides are derived from the buffer rather than its syntax
    // decorations, so they work in every text mode (including a filetype
    // which has no tree-sitter query).  They are painted with row
    // backgrounds, before text/selection, and their tp->x position stays at
    // the closing delimiter's column for the full multi-line scope.
    Str filetype = {0};
    editor_lsp_filetype(str_cstr(&buf->filename), &filetype);
    tp->all_scope_guides =
        ScopeGuidesCached(pane->buffer_id, &buf->lines, str_view(&filetype), ed_change_epoch(&g_editor));
    str_free(&filetype);
    if (tp->nb_sess) {
        const int nb_rows = (int)buf->lines.len;
        // Each row's slots exactly as the row loop below spends them
        // (Editor::PaneRowSlots, the count the scroll walkers share): a
        // markdown heading's headroom, a rendered formula's rows and the
        // like included -- counting only wrap + outputs here put every
        // card below an .Rmd's `## heading` a row too high. Rows the loop
        // doesn't draw (inside a closed fold or a rendering) take none.
        int *slot_prefix = calloc((size_t)nb_rows + 1, sizeof(int));
        if (!slot_prefix) return;
        for (int r = 0; r < nb_rows;) {
            const int next = max_int(r + 1, min_int(nb_rows, ed_pane_next_drawn_row(&g_editor, pane, buf, r)));
            const int slots = ed_pane_row_slots(&g_editor, pane, buf, r, tp->wrap_cols);
            for (int k = r + 1; k <= next; k++)
                slot_prefix[(size_t)(k)] = slot_prefix[(size_t)(r)] + (k == next ? slots : 0);
            r = next;
        }
        const int scroll_clamped = clamp_row(pane->scroll_row, nb_rows);
        const int nb_cursor_cell =
            tp->is_active ? nb_span_at_row(tp->nb_sess->spans.items, tp->nb_sess->spans.len, pane->cursor.row) : -1;
        const int nspans = (int)(tp->nb_sess->spans.len);
        const bool nb_rmd = tp->nb_sess->format == NB_FORMAT_RMD;
        for (int i = 0; i < nspans; i++) {
            const NbCellSpan sp = tp->nb_sess->spans.items[(size_t)(i)];
            // An .Rmd is a document with chunks in it, not a stack of
            // cells: only the chunks get a card, the prose reads as prose.
            if (nb_rmd && sp.type != NB_CELL_CODE) continue;
            const int mrow = sp.marker_row >= 0 ? sp.marker_row : sp.first_row;
            int next_mrow = nb_rows;
            if (nb_rmd) {
                next_mrow = nb_span_last_row(&sp) + 1; // through the closing fence and its outputs
            } else if (i + 1 < nspans) {
                const NbCellSpan nx = tp->nb_sess->spans.items[(size_t)(i + 1)];
                next_mrow = nx.marker_row >= 0 ? nx.marker_row : nx.first_row;
            }
            const float top = notebook_top(tp, slot_prefix, scroll_clamped, nb_rows, mrow) + 2.0f;
            // End the card short of the next marker so the blank separator
            // line between cells becomes a visible gutter between cards,
            // rather than the cards butting together into one striped slab.
            // (An .Rmd card ends exactly where its chunk does.)
            float bottom = nb_rmd ? notebook_top(tp, slot_prefix, scroll_clamped, nb_rows, next_mrow) - 2.0f
                                  : notebook_top(tp, slot_prefix, scroll_clamped, nb_rows, next_mrow) -
                                        ((float)(tp->line_height) * 0.5f + 4.0f);
            if (bottom < top + (float)(tp->line_height)) bottom = top + (float)(tp->line_height);
            if (bottom < tp->content_y || top > tp->content_y + tp->content_h) continue; // fully off-screen
            // Left edge sits just right of the line-number gutter (keyed off
            // tp->text_x) so the card doesn't bleed over the numbers; clamped so
            // it can't cross to the right of the text either.
            const float nb_box_left =
                fminf(tp->text_x + g_char_width * 2.0f, fmaxf(tp->x + 3.0f, tp->text_x - g_char_width * 0.5f));
            // Leave the pane's normal horizontal breathing room plus four
            // pixels on the right, so the outline is clearly distinct from
            // the pane border.
            const float nb_box_right = tp->x + tp->w - (float)(kMarginX + 4);
            const GfxRectangle box = {nb_box_left, top, nb_box_right - nb_box_left, bottom - top};
            GfxColor fill;
            if (sp.type == NB_CELL_MARKDOWN)
                fill = gfx_fade(ResolveHlGroup(SV_LIT("Purple")), 0.10f);
            else if (sp.type == NB_CELL_CODE)
                fill = gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.07f);
            else
                fill = gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.04f);
            const float rr = fminf(1.0f, 16.0f / fmaxf(1.0f, fminf(box.width, box.height)));
            gfx_draw_rectangle_rounded(box, rr, 5, fill);
            array_push(&tp->nb_cell_boxes, ((NbCellBox){box, sp.type, i == nb_cursor_cell}));
        }
        free(slot_prefix);
    }
}
