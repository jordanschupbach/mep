#include "ui_pane_internal.h"
#include "base/mem.h"

typedef struct {
    int start, count;
} RowSlot;
typedef struct {
    int first, last, content_cols;
    bool slide;
    GfxColor wash;
} SlideSpan;
typedef struct {
    float left, limit, inset, text;
} CardBounds;

static float card_right_for(CardBounds b, int content_cols) {
    int cols = ed_text_width(&g_editor);
    if (content_cols > cols) cols = content_cols;
    return fminf(b.limit, b.text + (float)cols * g_char_width + b.inset);
}
static void card_in_column(CardBounds b, const Buffer *buf, int first_row, GfxRectangle *rect) {
    const MepmlColumnPlaceEntry *pl = editor_org_row_map_get(&buf->mepml_col_place, first_row);
    if (!pl || pl->value.block_end == first_row) return;
    float shift = (float)pl->value.x_cols * g_char_width;
    rect->x = b.left + shift;
    rect->width = fminf(b.limit, b.text + shift + (float)pl->value.w_cols * g_char_width + b.inset) - rect->x;
}
GfxColor TextPaneCardColor(OrgCardColor c, GfxColor fallback) {
    if (!c.set) return fallback;
    return c.hl.len ? gfx_fade(ResolveHlGroup(str_view(&c.hl)), c.alpha) : (GfxColor){0};
}
static bool row_edge(const TextPaneCtx *tp, const IntMap *slots, int row, bool bottom, float *out) {
    const RowSlot *slot = intmap_get(slots, (uint64_t)row);
    if (!slot) return false;
    *out = tp->content_y + (float)((slot->start + (bottom ? slot->count : 0)) * tp->line_height);
    return true;
}
static int first_nonblank(const Buffer *buf, int row) {
    const char *s = str_cstr(&buf->lines.items[row]);
    return (unsigned char)s[strspn(s, " \t")];
}
static int overlay_max(int a, int b) {
    return a > b ? a : b;
}
static int overlay_min(int a, int b) {
    return a < b ? a : b;
}

static void add_row_deco(TextPaneCtx *tp, const Decoration *d) {
    bool fresh;
    UiPaneDecoPtrList *row = intmap_put(&tp->decos_by_row, (uint64_t)d->row, &fresh);
    if (fresh) *row = (UiPaneDecoPtrList){0};
    // Insert after equal priorities to preserve namespace and source order.
    // (Nearly always the end; a very long line has 100,000 of them.)
    size_t lo = 0, hi = row->len;
    if (hi && row->items[hi - 1]->priority <= d->priority) lo = hi;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (row->items[mid]->priority <= d->priority)
            lo = mid + 1;
        else
            hi = mid;
    }
    array_insert(row, lo, d);
}

void CollectOrgOverlays(TextPaneCtx *tp) {
    const Pane *pane = tp->pane;
    const Buffer *buf = tp->buf;
    tp->has_selection = tp->is_active && ed_has_visual_selection(&g_editor);
    tp->linewise_selection = ed_current_mode(&g_editor) == EDITOR_MODE_VISUAL_LINE;
    tp->block_selection = ed_current_mode(&g_editor) == EDITOR_MODE_VISUAL_BLOCK;
    if (tp->block_selection)
        ed_visual_block_range(&g_editor, &tp->block_top, &tp->block_bottom, &tp->block_left, &tp->block_right);
    else if (tp->has_selection)
        ed_visual_range(&g_editor, &tp->sel_start, &tp->sel_end);
    tp->org_table_corner = 6;
    Str ft = LspFiletype(str_view(&buf->filename));
    tp->is_org_buffer = sv_eq_cstr(str_view(&ft), "org");
    tp->is_mepml_buffer = sv_eq_cstr(str_view(&ft), "mepml");
    tp->is_heading_buffer = tp->is_org_buffer || tp->is_mepml_buffer || IsMarkdownFiletype(str_view(&ft));
    str_free(&ft);
    tp->latex_cursor_row = pane->cursor.row;
    tp->org_plain = ed_pane_org_plain(&g_editor, pane);
    tp->show_org_images = ed_org_images_visible(&g_editor) && !tp->org_plain;
    tp->show_org_latex = ed_org_latex_visible(&g_editor) && !tp->org_plain;
    const bool show_org_cards = ed_org_block_cards_visible(&g_editor) && !tp->org_plain;
    tp->show_org_conceal = ed_org_conceal_visible(&g_editor) && !tp->org_plain;
    tp->show_org_head_scale = ed_org_heading_scale_visible(&g_editor) && !tp->org_plain;
    tp->show_org_table_wrap = ed_org_table_wrap_visible(&g_editor) && !tp->org_plain;
    if (tp->is_heading_buffer && !tp->org_plain) {

        const OrgTableGridList *tables = ed_org_tables(&g_editor, pane->buffer_id);
        for (size_t i = 0; i < tables->len; ++i) {
            const OrgTableGrid *t = &tables->items[i];
            int body = 0;
            for (int r = t->start_row; r <= t->end_row; ++r) {
                *(const OrgTableGrid **)intmap_put(&tp->org_table_of_row, (uint64_t)r, NULL) = t;
                bool hdr = t->header_end_row >= 0 && r <= t->header_end_row;
                bool sep = false;
                for (size_t k = 0; k < t->sep_rows.len; ++k)
                    if (t->sep_rows.items[k] == r) {
                        sep = true;
                        break;
                    }
                if (!hdr && !sep) *(int *)intmap_put(&tp->org_table_stripe, (uint64_t)r, NULL) = body++ % 2;
            }
        }
    }
    if (show_org_cards && tp->is_heading_buffer) {
        IntMap positions = UI_INTMAP_INIT(RowSlot);
        int walk_last_row = tp->draw_first_row - 1; // the last row the walk reached (a fold's whole range)
        {
            int vslot = tp->draw_first_slot;
            for (int r = tp->draw_first_row;
                 r < (int)buf->lines.len &&
                 (vslot < tp->visible_lines || editor_org_row_map_get(&buf->mepml_col_place, r));) {
                const FoldSpan *f = NULL;

                for (size_t fi = 0; fi < buf->folds.len; ++fi) {
                    const FoldSpan *fold = &buf->folds.items[fi];
                    if (fold->closed && fold->start_row == r && (!f || fold->end_row > f->end_row)) f = fold;
                }
                const int row_cols = ed_mepml_row_cols(&g_editor, buf, r, pane->text_cols);
                const int row_wrap = tp->wrap_cols > 0 ? ed_mepml_row_cols(&g_editor, buf, r, tp->wrap_cols) : 0;

                const OrgImageRowEntry *img = editor_org_row_map_get(&buf->org_image_rows, r);
                const MepmlVirtualBlock *vb = ed_mepml_virtual_block_for_row(&g_editor, buf, r, tp->latex_cursor_row);
                const OrgLatexRender *latex =
                    ed_org_latex_render_for_row(&g_editor, buf, r, tp->latex_cursor_row, tp->org_plain);
                const OrgTableWrapRow *tw = tp->show_org_table_wrap ? ed_table_wrap_row_for(&g_editor, buf, r) : NULL;
                int slots = 1;
                int next = r + 1;
                if (f) {
                    next = f->end_row + 1;
                    slots +=
                        ed_row_top_pad_slots(&g_editor, buf, r, pane->text_cols); // a folded mepml header's large title
                } else if (tp->show_org_images && img) {
                    slots = ed_org_image_layout_for_row(&g_editor, &img->value, row_cols).slots;
                } else if (latex != NULL) {
                    slots = latex->slots;
                    next = latex->end_row + 1;

                } else if (vb) {
                    slots = (int)(vb->lines.len);
                } else if (tw != NULL) {
                    slots = (int)(tw->lines.len) + ed_row_top_pad_slots(&g_editor, buf, r, pane->text_cols);
                } else {
                    if (row_wrap > 0) {
                        int len = ed_wrap_len_for_row(&g_editor, buf, r, pane->cursor.row);
                        slots = overlay_max(1, (len + row_wrap - 1) / row_wrap);
                    }
                    slots += ed_row_math_extra_slots(&g_editor, buf, r, slots, row_wrap,
                                                     tp->latex_cursor_row); // inline maths' room
                    slots += tp->nb_sess ? ed_notebook_trailing_slots(&g_editor, pane->buffer_id, r) : 0;
                    if (tp->show_org_head_scale) {
                        slots += ed_heading_extra_slots_for_row(buf, r);
                    }
                    slots += ed_row_top_pad_slots(&g_editor, buf, r, pane->text_cols);
                }

                *(RowSlot *)intmap_put(&positions, (uint64_t)r, NULL) = (RowSlot){vslot, slots};
                vslot += slots;
                walk_last_row = next - 1;
                r = next;
            }
        }
        int sel_lo = -1, sel_hi = -1;
        if (tp->block_selection) {
            sel_lo = tp->block_top;
            sel_hi = tp->block_bottom;
        } else if (tp->has_selection) {
            sel_lo = tp->sel_start.row;
            sel_hi = tp->sel_end.row;
        }
        const float card_left =
            fminf(tp->text_x + g_char_width * 2.0f, fmaxf(tp->x + 3.0f, tp->text_x - g_char_width * 0.5f));
        const float card_limit_right = tp->x + tp->w - (float)(kMarginX + 4);
        const float card_inset = fmaxf(0.0f, tp->text_x - card_left);

        CardBounds bounds = {card_left, card_limit_right, card_inset, tp->text_x};
        GfxColor default_slide_wash = gfx_fade(ResolveHlGroup(SV_LIT("Cyan")), 0.06f);
        ARRAY(SlideSpan) slide_spans = {0};
        const OrgBlockCardList *cards = ed_org_block_cards(&g_editor, pane->buffer_id);
        for (size_t i = 0; i < cards->len; ++i) {
            const OrgBlockCard *card = &cards->items[i];
            bool slide = sv_eq_cstr(str_view(&card->kind), "slide");
            if ((slide || sv_eq_cstr(str_view(&card->kind), "box")) && card->end_row >= 0)
                array_push(&slide_spans, ((SlideSpan){card->begin_row, card->end_row, card->content_cols, slide,
                                                      TextPaneCardColor(card->look.wash, default_slide_wash)}));
        }
        const float slide_nest = fmaxf(3.0f, roundf(card_inset * 0.5f));

        for (size_t i = 0; i < cards->len; ++i) {
            const OrgBlockCard *card = &cards->items[i];
            if (card->meta_row > walk_last_row || (card->end_row >= 0 && card->end_row < tp->draw_first_row)) continue;
            const bool is_slide = sv_eq_cstr(str_view(&card->kind), "slide");
            GfxColor slide_wash =
                is_slide ? TextPaneCardColor(card->look.wash, default_slide_wash) : default_slide_wash;
            float nest = 0.0f, nest_right = 0.0f;
            if (!is_slide) {
                int depth = 0;

                for (size_t si = 0; si < slide_spans.len; ++si) {
                    SlideSpan sp = slide_spans.items[si];
                    if (card->meta_row <= sp.first || card->meta_row >= sp.last) continue;
                    ++depth;
                    if (sp.slide) {
                        nest_right = card_right_for(bounds, sp.content_cols);
                        slide_wash = sp.wash;
                    }
                }
                nest = slide_nest * (float)(depth);
            }
            const int last_row = card->end_row >= 0 ? card->end_row : (int)buf->lines.len - 1;
            if (last_row < tp->draw_first_row) continue;
            bool skip = false;
            const FoldSpan *own_fold = NULL;

            for (size_t fi = 0; fi < buf->folds.len; ++fi) {
                const FoldSpan *fold = &buf->folds.items[fi];
                if (!fold->closed || fold->start_row > last_row || fold->end_row < card->meta_row) continue;
                if (card->fold_row >= 0 && card->end_row >= 0 && fold->start_row == card->fold_row &&
                    fold->end_row >= card->end_row) {
                    own_fold = fold;
                    continue;
                }
                if ((is_slide || sv_eq_cstr(str_view(&card->kind), "box")) && fold->start_row > card->begin_row &&
                    fold->end_row < card->end_row)
                    continue;
                skip = true;
                break;
            }
            if (skip) continue;
            if (own_fold != NULL) {

                const RowSlot *st = intmap_get(&positions, (uint64_t)own_fold->start_row);
                if (!st) continue;
                float top = tp->content_y + (float)(st->start * tp->line_height) + 1;
                float bottom = tp->content_y + (float)((st->start + st->count) * tp->line_height) - 1;
                if (bottom <= top + 2.0f) continue;
                OrgCardBox box = {0};
                box.card = card;
                box.is_src = card->is_src;
                box.folded = true;
                box.folded_rows = own_fold->end_row - own_fold->start_row + 1;
                box.slide_right = nest_right;
                box.slide_wash = slide_wash;
                box.rect =
                    (GfxRectangle){card_left + nest, top,
                                   card_right_for(bounds, card->content_cols) - card_left - 2.0f * nest, bottom - top};
                card_in_column(bounds, buf, own_fold->start_row, &box.rect);
                box.active =
                    tp->is_active && pane->cursor.row >= own_fold->start_row && pane->cursor.row <= own_fold->end_row;
                box.header = box.rect;
                box.conceal_header = true;
                const float rr = fminf(1.0f, 14.0f / fmaxf(1.0f, fminf(box.rect.width, box.rect.height)));
                gfx_draw_rectangle_rounded(
                    box.rect, rr, 6,
                    TextPaneCardColor(card->look.wash, card->is_src ? gfx_fade(ResolveHlGroup(SV_LIT("Accent")), 0.10f)
                                                       : is_slide
                                                           ? slide_wash
                                                           : gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.08f)));

                *(char *)intmap_put(&tp->org_card_folded_rows, (uint64_t)own_fold->start_row, NULL) = 1;
                array_push(&tp->org_card_boxes, box);
                continue;
            }
            if (!is_slide && !sv_eq_cstr(str_view(&card->kind), "box") && (tp->show_org_images || tp->show_org_latex)) {
                for (int r = card->meta_row; r <= last_row && !skip; r++) {
                    if (tp->show_org_images && !tp->is_mepml_buffer && editor_org_row_map_get(&buf->org_image_rows, r))
                        skip = true;
                    const OrgLatexRender *lr =
                        ed_org_latex_render_for_row(&g_editor, buf, r, tp->latex_cursor_row, tp->org_plain);
                    if (lr != NULL && !lr->html.len && lr->term_run < 0) skip = true;
                }
            }
            if (skip) continue;
            float top = 0.0f;
            if (!row_edge(tp, &positions, card->meta_row, false, &top)) {
                if (card->meta_row < tp->draw_first_row)
                    top = tp->content_y - (float)(tp->line_height);
                else
                    continue;
            }
            float bottom = 0.0f;
            if (!row_edge(tp, &positions, last_row, true, &bottom))
                bottom = tp->content_y + tp->content_h + (float)(tp->line_height);
            int wash_last = last_row;
            if (sv_eq_cstr(str_view(&card->kind), "box") && !card->end_mark && card->end_row > card->begin_row) {

                int floor_row = card->end_row;
                if (first_nonblank(buf, card->end_row) == ')') {
                    --floor_row;
                    while (floor_row > card->begin_row && !first_nonblank(buf, floor_row))
                        --floor_row;
                }
                const bool cursor_below =
                    tp->is_active && pane->cursor.row > floor_row && pane->cursor.row <= card->end_row;
                int floor_anchor = floor_row;
                const OrgLatexRender *floor_render = NULL;

                for (size_t k = 0; k < intmap_len(&buf->org_latex_rows); ++k) {
                    const OrgLatexRowEntry *kv = intmap_value_at(&buf->org_latex_rows, k);
                    if (kv->row > floor_row || kv->value.end_row < floor_row) continue;
                    floor_render =
                        ed_org_latex_render_for_row(&g_editor, buf, kv->row, tp->latex_cursor_row, tp->org_plain);
                    if (floor_render != NULL) floor_anchor = kv->row;
                    break;
                }
                float floor_bottom = 0.0f;
                if (floor_row < card->end_row && !cursor_below &&
                    row_edge(tp, &positions, floor_anchor, true, &floor_bottom)) {
                    const GfxTexture2D *tex = floor_render != NULL && !floor_render->html.len &&
                                                      !floor_render->styled.len && floor_render->term_run < 0
                                                  ? GetOrLoadOrgLatexTexture(str_view(&floor_render->path))
                                                  : NULL;
                    float pic_top = 0.0f;
                    if (tex != NULL && tex->height > 0 && row_edge(tp, &positions, floor_anchor, false, &pic_top)) {
                        const float slot_h = (float)(tp->line_height) * (float)(floor_render->slots);
                        const float avail_w = fmaxf(40.0f, tp->w - (tp->text_x - tp->x) - kMarginX);
                        const float scale =

                            fminf(1, fminf(avail_w / (float)tex->width, slot_h / (float)tex->height));
                        floor_bottom = fminf(floor_bottom, pic_top + (float)(tex->height) * scale);
                    }
                    bottom = fminf(bottom, floor_bottom + roundf((float)(tp->line_height) * 0.3f));
                    wash_last = floor_row;
                }
            }
            top += 1.0f;
            bottom -= 1.0f;
            if (bottom <= top + 2.0f) continue;
            OrgCardBox box = {0};
            box.card = card;
            box.is_src = card->is_src;
            const float card_right = card_right_for(bounds, card->content_cols);
            box.rect = (GfxRectangle){card_left + nest, top, card_right - card_left - 2.0f * nest, bottom - top};
            card_in_column(bounds, buf, card->meta_row, &box.rect);
            box.slide_right = nest_right;
            box.slide_wash = slide_wash;
            box.active = tp->is_active && pane->cursor.row >= card->meta_row && pane->cursor.row <= last_row;
            float header_bottom = 0.0f;
            if (!card->bare && row_edge(tp, &positions, card->begin_row, true, &header_bottom)) {
                const bool cursor_in_header = tp->is_active && !buf->mepml_view && pane->cursor.row >= card->meta_row &&
                                              pane->cursor.row <= card->begin_row;
                const bool sel_in_header = sel_lo >= 0 && sel_lo <= card->begin_row && sel_hi >= card->meta_row;
                box.header = (GfxRectangle){box.rect.x, box.rect.y, box.rect.width, header_bottom - box.rect.y - 1.0f};
                box.conceal_header = box.header.height > 1.0f && !cursor_in_header && !sel_in_header;
            }
            float footer_top = 0.0f, footer_bottom = 0.0f;
            if (!card->bare && card->end_row >= 0 && row_edge(tp, &positions, card->end_row, false, &footer_top) &&
                row_edge(tp, &positions, card->end_row, true, &footer_bottom)) {
                const bool cursor_on_end = tp->is_active && !buf->mepml_view && pane->cursor.row == card->end_row;
                const bool sel_on_end = sel_lo >= 0 && sel_lo <= card->end_row && sel_hi >= card->end_row;
                box.footer = (GfxRectangle){box.rect.x, footer_top, box.rect.width, footer_bottom - footer_top - 1.0f};
                box.conceal_footer = box.footer.height > 1.0f && !cursor_on_end && !sel_on_end;
            }
            const float rr = fminf(1.0f, 14.0f / fmaxf(1.0f, fminf(box.rect.width, box.rect.height)));
            const GfxColor wash = TextPaneCardColor(
                card->look.wash,
                card->bare     ? gfx_fade(ResolveHlGroup(sv_eq_cstr(str_view(&card->kind), "abstract") ? SV_LIT("Cyan")
                                                                                                       : SV_LIT("Purple")),
                                      sv_eq_cstr(str_view(&card->kind), "box") ? 0.09f : 0.07f)
                : card->is_src ? gfx_fade(ResolveHlGroup(SV_LIT("Accent")), 0.10f)
                : is_slide     ? slide_wash
                               : gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.08f));
            if (!card->plain) {
                gfx_draw_rectangle_rounded(box.rect, rr, 6, wash);

                for (int r = card->meta_row; r <= wash_last; ++r) {
                    bool fresh;
                    UiPaneColorList *colors = intmap_put(&tp->org_card_row_wash, (uint64_t)r, &fresh);
                    if (fresh) *colors = (UiPaneColorList){0};
                    array_push(colors, wash);
                }
            }
            if (box.conceal_header)
                for (int r = card->meta_row; r <= card->begin_row; ++r)
                    *(OrgCardConcealedRow *)intmap_put(&tp->org_card_concealed_rows, (uint64_t)r, NULL) =
                        (OrgCardConcealedRow){tp->org_card_boxes.len, true};
            if (box.conceal_footer && card->end_row >= 0)
                *(OrgCardConcealedRow *)intmap_put(&tp->org_card_concealed_rows, (uint64_t)card->end_row, NULL) =
                    (OrgCardConcealedRow){tp->org_card_boxes.len, false};
            array_push(&tp->org_card_boxes, box);
        }
        intmap_free(&positions);
        array_free(&slide_spans);
    }
    int deco_row_end = tp->draw_first_row;
    IntMap ends = UI_INTMAP_INIT(int);
    for (size_t i = 0; i < buf->folds.len; ++i) {
        const FoldSpan *f = &buf->folds.items[i];
        if (!f->closed) continue;
        bool fresh;
        int *end = intmap_put(&ends, (uint64_t)f->start_row, &fresh);
        if (fresh || *end < f->end_row) *end = f->end_row;
    }
    int line_count = (int)buf->lines.len;
    for (int slot = 0; deco_row_end < line_count && slot < tp->visible_lines + 2; ++slot) {
        int *end = intmap_get(&ends, (uint64_t)deco_row_end);
        if (end) {
            deco_row_end = *end + 1;
            continue;
        }
        const OrgLatexRender *lr =
            ed_org_latex_render_for_row(&g_editor, buf, deco_row_end, tp->latex_cursor_row, tp->org_plain);
        if (lr) deco_row_end = overlay_max(deco_row_end, lr->end_row);
        ++deco_row_end;
    }
    intmap_free(&ends);
    for (size_t i = 0; i < buf->mepml_columns.len; ++i) {
        const MepmlColumnsBlock blk = buf->mepml_columns.items[i];
        if (blk.start_row < deco_row_end && blk.end_row >= tp->draw_first_row &&
            editor_org_row_map_get(&buf->mepml_col_place, blk.start_row + 1))
            deco_row_end =
                overlay_min(line_count, overlay_max(deco_row_end, blk.end_row + 1) + (blk.end_row - blk.start_row));
    }

    if (tp->all_scope_guides)
        for (size_t i = 0; i < tp->all_scope_guides->len; ++i) {
            UiScopeGuide g = tp->all_scope_guides->items[i];
            if (g.close_row > tp->draw_first_row && g.open_row < deco_row_end) array_push(&tp->scope_guides, g);
        }
    for (size_t ns = 0; ns < intmap_len(&buf->decorations); ++ns) {
        DecorationList *list = editor_decorations_at(&buf->decorations, ns);
        const int first = tp->draw_first_row, end = deco_row_end;
        const int span_end = overlay_min(end, (int)list->span_rows);
        if (first < span_end) {
            UiPaneSpans *block = xcalloc((size_t)(span_end - first), sizeof *block);
            array_push(&tp->span_blocks, block);
            for (int row = first; row < span_end; ++row, ++block) {
                if (!list->spans[row].len) continue;
                *block = (UiPaneSpans){.at = {.id = UI_PANE_SPANS_ID, .row = row}, .list = list, .row = &list->spans[row]};
                add_row_deco(tp, &block->at);
            }
        }
        for (size_t di = editor_decorations_next_in_rows(list, 0, first, end); di < list->len;
             di = editor_decorations_next_in_rows(list, di + 1, first, end)) {
            const Decoration *d = &list->items[di];
            if (tp->org_plain && (d->virt_overlay || d->conceal)) continue;
            add_row_deco(tp, d);
        }
    }
}
