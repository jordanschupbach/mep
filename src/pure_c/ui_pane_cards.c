#include "ui_pane_internal.h"

typedef enum { CARD_FOLD, CARD_RUN, CARD_STOP, CARD_SETTINGS } CardAction;
typedef struct {
    CardAction action;
    int pane, row;
} CardClick;
static void card_click(void *data) {
    CardClick *c = data;
    if (c->action != CARD_STOP) ed_focus_pane_by_id(&g_editor, c->pane);
    switch (c->action) {
        case CARD_FOLD: ed_toggle_fold_starting_at(&g_editor, c->row); break;
        case CARD_RUN: ed_run_org_babel_block_at(&g_editor, c->row); break;
        case CARD_STOP: ed_mepml_terminal_stop(&g_editor, c->row); break;
        case CARD_SETTINGS: ed_begin_org_block_settings(&g_editor, c->row); break;
    }
}
static void card_button(GfxRectangle rect, CardAction action, int pane, int row) {
    CardClick click = {action, pane, row};
    RegisterClickRegionOnTop(rect, ui_action_with_data(card_click, &click, sizeof click));
}
static void clear_overflow(const TextPaneCtx *tp, const OrgCardBox cb, GfxRectangle band) {
    float x = tp->x, w = tp->w;
    GfxColor page_bg = tp->page_bg;
    const float from = cb.rect.x + cb.rect.width;
    const float to = x + w - 2.0f;
    if (to <= from) return;
    gfx_draw_rectangle((int)(from), (int)(band.y), (int)(to - from), (int)(band.height), page_bg);
    if (cb.slide_right > from) {
        gfx_draw_rectangle((int)(from), (int)(band.y), (int)(cb.slide_right - from), (int)(band.height), cb.slide_wash);
    }
}
static void slide_under(const OrgCardBox cb, GfxRectangle band) {
    if (cb.slide_right <= 0.0f) return;
    gfx_draw_rectangle((int)(band.x), (int)(band.y), (int)(band.width), (int)(band.height), cb.slide_wash);
}
static void blank_band(TextPaneCtx *tp, GfxRectangle band, int row) {
    gfx_draw_rectangle((int)band.x, (int)band.y, (int)band.width, (int)band.height, tp->page_bg);
    TextPaneCoverCardWash(tp, row, band.x, band.y, band.width, band.height);
}
static bool fits(float cx, float right_limit, float left, float text_y, bool *full, float width) {
    if (cx + width <= right_limit) return true;
    *full = true;
    const float ell_w = g_char_width * 3.0f;
    const float ell_x = fminf(cx, right_limit - ell_w);
    if (ell_x >= left) {
        gfx_draw_text_ex(g_font, "...", (GfxVector2){ell_x, text_y}, g_font_size, 0, ResolveHlGroup(SV_LIT("MutedFg")));
    }
    return false;
}

// Truncate by display column and leave room for the ellipsis.
static float fit_label(Str *s, float avail) {
    float width = gfx_measure_text_ex(g_font, str_cstr(s), g_font_size, 0).x;
    if (width <= avail) return width;
    float ell = gfx_measure_text_ex(g_font, "...", g_font_size, 0).x;
    int cols = ByteOffsetToColumn(str_view(s), (int)s->len);
    while (cols > 0) {
        str_truncate(s, ColumnToByteOffset(str_view(s), --cols));
        width = gfx_measure_text_ex(g_font, str_cstr(s), g_font_size, 0).x;
        if (width + ell <= avail) {
            str_append(s, SV_LIT("..."));
            return width + ell;
        }
    }
    str_clear(s);
    return 0;
}

void TextPaneDrawCards(TextPaneCtx *tp) {
    const Pane *pane = tp->pane;
    const Buffer *buf = tp->buf;
    float x = tp->x, w = tp->w, text_x = tp->text_x;
    int line_height = tp->line_height;
    bool presenting = tp->presenting;
    GfxColor page_bg = tp->page_bg;
    // Nested cards paint first so the enclosing slide can restore its outline.
    for (int pass = 0; pass < 2; ++pass)
        for (size_t ci = 0; ci < tp->org_card_boxes.len; ++ci) {
            const OrgCardBox cb = tp->org_card_boxes.items[ci];
            const OrgBlockCard *card = cb.card;
            bool cb_slide = sv_eq_cstr(str_view(&card->kind), "slide");
            if (cb_slide != (pass == 1)) continue;
            const GfxColor accent = ResolveHlGroup(SV_LIT("Accent"));
            const GfxColor own_card_wash = cb.is_src  ? gfx_fade(ResolveHlGroup(SV_LIT("Accent")), 0.10f)
                                           : cb_slide ? cb.slide_wash
                                                      : gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.08f);
            const GfxColor card_wash = card->bare ? own_card_wash : TextPaneCardColor(card->look.wash, own_card_wash);
            const GfxColor header_wash =
                TextPaneCardColor(card->look.band, cb.is_src  ? gfx_fade(ResolveHlGroup(SV_LIT("Accent")), 0.20f)
                                                   : cb_slide ? gfx_fade(ResolveHlGroup(SV_LIT("Cyan")), 0.16f)
                                                              : gfx_fade(ResolveHlGroup(SV_LIT("Comment")), 0.16f));
            const GfxColor opaque_bg = page_bg;
            const float card_rr = fminf(1.0f, 14.0f / fmaxf(1.0f, fminf(cb.rect.width, cb.rect.height)));
            float play_left = 0.0f;
            if (card->plain) {
                if (cb.conceal_header) blank_band(tp, cb.header, card->begin_row);
                if (cb.conceal_footer) blank_band(tp, cb.footer, card->end_row);
                continue;
            }
            if (cb.conceal_header) {
                clear_overflow(tp, cb, cb.header);
                gfx_draw_rectangle((int)(cb.header.x), (int)(cb.header.y), (int)(cb.header.width),
                                   (int)(cb.header.height), opaque_bg);
                slide_under(cb, cb.header);
                gfx_draw_rectangle((int)(cb.header.x), (int)(cb.header.y), (int)(cb.header.width),
                                   (int)(cb.header.height), header_wash);
                if (!cb.folded) {
                    gfx_draw_rectangle((int)(cb.header.x), (int)(cb.header.y + cb.header.height - 1.0f),
                                       (int)(cb.header.width), 1, gfx_fade(accent, cb.is_src ? 0.45f : 0.25f));
                }
                const float bar_y = cb.header.y;
                const float text_y = bar_y + ((float)(line_height)-g_font_size) / 2.0f;
                const float chip_h = fmaxf(8.0f, (float)(line_height)-5.0f);
                const float chip_y = bar_y + ((float)(line_height)-chip_h) / 2.0f;
                float right_limit = cb.header.x + cb.header.width - 8.0f;

                const OrgDocBlockPlayInput play_in = OrgBlockPlayInputOf(card);
                const OrgDocBlockPlay play = org_block_play_for(&play_in);
                if (card->fold_row >= 0 && card->end_row >= 0 && !presenting) {
                    const float min_w = fmaxf(20.0f, chip_h + 4.0f);
                    const GfxRectangle min_rect = {right_limit - min_w, chip_y, min_w, chip_h};
                    if (min_rect.x >= cb.header.x + 9.0f + g_char_width * 3.0f) {
                        const GfxColor min_c = TextPaneCardColor(card->look.button, ResolveHlGroup(SV_LIT("MutedFg")));
                        const bool min_hover = PointInRect(gfx_get_mouse_position(), &min_rect);
                        gfx_draw_rectangle_rounded(min_rect, 0.5f, 6, gfx_fade(min_c, min_hover ? 0.35f : 0.12f));
                        gfx_draw_rectangle_rounded_lines_ex(min_rect, 0.5f, 6, 1.0f, gfx_fade(min_c, 0.55f));
                        const float arm = roundf(chip_h * 0.44f);
                        const float thick = fmaxf(2.0f, roundf(chip_h * 0.12f));
                        const float mcx = roundf(min_rect.x + min_rect.width / 2.0f);
                        const float mcy = roundf(min_rect.y + min_rect.height / 2.0f);
                        const GfxColor glyph_c = min_hover ? ResolveHlGroup(SV_LIT("Normal")) : min_c;
                        gfx_draw_rectangle((int)(mcx - arm / 2.0f), (int)(mcy - thick / 2.0f), (int)(arm), (int)(thick),
                                           glyph_c);
                        if (cb.folded) {
                            gfx_draw_rectangle((int)(mcx - thick / 2.0f), (int)(mcy - arm / 2.0f), (int)(thick),
                                               (int)(arm), glyph_c);
                        }
                        if (min_hover) {

                            str_set(&g_pane_control_tooltip_text,
                                    cb.folded ? SV_LIT("Expand this block (za)") : SV_LIT("Minimize this block (za)"));
                            g_pane_control_tooltip_anchor =
                                (GfxRectangle){min_rect.x, min_rect.y, min_rect.width, (float)(line_height)};
                        }

                        card_button(min_rect, CARD_FOLD, pane->id, card->fold_row);
                        right_limit = min_rect.x - 6.0f;
                        play_left = min_rect.x;
                    }
                }
                if (card->term_run >= 0) {
                    const float stop_w = fmaxf(20.0f, chip_h + 4.0f);
                    const GfxRectangle stop_rect = {right_limit - stop_w, chip_y, stop_w, chip_h};
                    if (stop_rect.x >= cb.header.x + 9.0f + g_char_width * 3.0f) {
                        const GfxColor red = ResolveHlGroup(SV_LIT("Red"));
                        const bool stop_hover = PointInRect(gfx_get_mouse_position(), &stop_rect);
                        gfx_draw_rectangle_rounded(stop_rect, 0.5f, 6, gfx_fade(red, stop_hover ? 0.35f : 0.14f));
                        gfx_draw_rectangle_rounded_lines_ex(stop_rect, 0.5f, 6, 1.0f, gfx_fade(red, 0.75f));
                        const float side = chip_h * 0.38f;
                        gfx_draw_rectangle((int)(stop_rect.x + (stop_rect.width - side) / 2.0f),
                                           (int)(stop_rect.y + (stop_rect.height - side) / 2.0f), (int)(side),
                                           (int)(side), red);
                        if (stop_hover) {

                            str_set(&g_pane_control_tooltip_text, SV_LIT("Stop the program (C-c C-k)"));
                            g_pane_control_tooltip_anchor =
                                (GfxRectangle){stop_rect.x, stop_rect.y, stop_rect.width, (float)(line_height)};
                        }

                        card_button(stop_rect, CARD_STOP, pane->id, card->term_run);
                        right_limit = stop_rect.x - 8.0f;
                        play_left = stop_rect.x;
                    }
                }
                if (play != ORG_BLOCK_PLAY_HIDDEN && card->term_run < 0 && !presenting) {
                    const float play_w = fmaxf(20.0f, chip_h + 4.0f);
                    const GfxRectangle play_rect = {right_limit - play_w, chip_y, play_w, chip_h};
                    if (play_rect.x >= cb.header.x + 9.0f + g_char_width * 3.0f) {
                        const bool play_ready = play == ORG_BLOCK_PLAY_READY;
                        const GfxColor play_c = play_ready ? TextPaneCardColor(card->look.button, accent)
                                                           : ResolveHlGroup(SV_LIT("MutedFg"));
                        const bool play_hover = PointInRect(gfx_get_mouse_position(), &play_rect);
                        gfx_draw_rectangle_rounded(play_rect, 0.5f, 6, gfx_fade(play_c, play_hover ? 0.35f : 0.12f));
                        gfx_draw_rectangle_rounded_lines_ex(play_rect, 0.5f, 6, 1.0f,
                                                            gfx_fade(play_c, play_ready ? 0.75f : 0.45f));
                        const float tri_h = chip_h * 0.46f;
                        const float tri_w = tri_h * 0.88f;
                        const float tri_cx = play_rect.x + play_rect.width / 2.0f - tri_w * 0.15f;
                        const float tri_cy = play_rect.y + play_rect.height / 2.0f;
                        gfx_draw_triangle((GfxVector2){tri_cx - tri_w / 2.0f, tri_cy - tri_h / 2.0f},
                                          (GfxVector2){tri_cx - tri_w / 2.0f, tri_cy + tri_h / 2.0f},
                                          (GfxVector2){tri_cx + tri_w / 2.0f, tri_cy}, play_c);
                        if (play_hover) {

                            org_block_play_hint(&play_in, &g_pane_control_tooltip_text);
                            g_pane_control_tooltip_anchor =
                                (GfxRectangle){play_rect.x, play_rect.y, play_rect.width, (float)(line_height)};
                        }

                        card_button(play_rect, CARD_RUN, pane->id, card->begin_row);
                        right_limit = play_rect.x - 8.0f;
                        play_left = play_rect.x;
                    }
                }
                if (org_block_has_settings(str_view(&card->kind))) {
                    const float gear_w = fmaxf(20.0f, chip_h + 4.0f);
                    const GfxRectangle gear_rect = {right_limit - gear_w, chip_y, gear_w, chip_h};
                    if (gear_rect.x >= cb.header.x + 9.0f + g_char_width * 3.0f) {
                        const GfxColor gear_c = ResolveHlGroup(SV_LIT("MutedFg"));
                        const bool gear_hover = PointInRect(gfx_get_mouse_position(), &gear_rect);
                        gfx_draw_rectangle_rounded(gear_rect, 0.5f, 6, gfx_fade(gear_c, gear_hover ? 0.35f : 0.12f));
                        gfx_draw_rectangle_rounded_lines_ex(gear_rect, 0.5f, 6, 1.0f, gfx_fade(gear_c, 0.55f));

                        StrView gear_icon = SV_LIT("\uf013");
                        const float icon_size = fminf(g_font_size, chip_h);
                        const float icon_w = MeasureUiText(gear_icon, icon_size);
                        DrawUiText(gear_icon,
                                   (GfxVector2){gear_rect.x + (gear_rect.width - icon_w) / 2.0f,
                                                gear_rect.y + (gear_rect.height - icon_size) / 2.0f},
                                   icon_size, gear_c, false);
                        if (gear_hover) {

                            const char *what =
                                card->is_src ? (card->lang.len ? str_cstr(&card->lang) : "src") : str_cstr(&card->kind);
                            str_clear(&g_pane_control_tooltip_text);
                            str_appendf(&g_pane_control_tooltip_text, "Settings for this %s block (%s)", what,
                                        tp->is_mepml_buffer ? "<leader>kS" : "<leader>os");
                            g_pane_control_tooltip_anchor =
                                (GfxRectangle){gear_rect.x, gear_rect.y, gear_rect.width, (float)(line_height)};
                        }

                        card_button(gear_rect, CARD_SETTINGS, pane->id, card->begin_row);
                        right_limit = gear_rect.x - 6.0f;
                        play_left = gear_rect.x;
                    }
                }
                float cx = cb.header.x + 9.0f;
                bool bar_full = false; // `fits` has drawn its ellipsis: nothing more goes on the bar

                const char *kind_text = card->chip.len ? str_cstr(&card->chip)
                                        : card->is_src ? (card->lang.len ? str_cstr(&card->lang)
                                                          : presenting   ? "output"
                                                                         : "src")
                                                       : str_cstr(&card->kind);
                const float kind_w = gfx_measure_text_ex(g_font, kind_text, g_font_size, 0).x + 14.0f;
                if (fits(cx, right_limit, cb.header.x, text_y, &bar_full, kind_w)) {
                    const GfxRectangle chip = {cx, chip_y, kind_w, chip_h};
                    gfx_draw_rectangle_rounded(
                        chip, 0.5f, 6,
                        TextPaneCardColor(card->look.chip, cb.is_src  ? accent
                                                           : cb_slide ? ResolveHlGroup(SV_LIT("Cyan"))
                                                                      : ResolveHlGroup(SV_LIT("Border"))));
                    gfx_draw_text_ex(g_font, kind_text, (GfxVector2){cx + 7.0f, text_y}, g_font_size, 0,
                                     TextPaneCardColor(card->look.chip_text, ResolveHlGroup(SV_LIT("NormalBg"))));
                    cx += kind_w + 8.0f;
                    if (card->title.len && !(cb_slide && !cb.folded)) {
                        const float title_w = gfx_measure_text_ex(g_font, str_cstr(&card->title), g_font_size, 0).x;
                        if (fits(cx, right_limit, cb.header.x, text_y, &bar_full, title_w + 8.0f)) {
                            const GfxColor title_col =
                                TextPaneCardColor(card->look.title, ResolveHlGroup(SV_LIT("Normal")));
                            gfx_draw_text_ex(g_font, str_cstr(&card->title), (GfxVector2){cx, text_y}, g_font_size, 0,
                                             title_col);
                            gfx_draw_text_ex(g_font, str_cstr(&card->title), (GfxVector2){cx + 1.0f, text_y},
                                             g_font_size, 0, title_col);
                            cx += title_w + 12.0f;
                        }
                    }

                    for (size_t oi = 0; oi < card->options.len; ++oi) {
                        const OrgBlockOption *opt = &card->options.items[oi];
                        Str key_text = str_printf(":%s", str_cstr(&opt->key));
                        Str val_text = opt->value.len > 24
                                           ? str_printf(" ...%s", str_cstr(&opt->value) + opt->value.len - 21)
                                           : str_printf(" %s", str_cstr(&opt->value));
                        float key_w = gfx_measure_text_ex(g_font, str_cstr(&key_text), g_font_size, 0).x;
                        float val_w =
                            opt->value.len ? gfx_measure_text_ex(g_font, str_cstr(&val_text), g_font_size, 0).x : 0;
                        float opt_w = key_w + val_w + 12;
                        if (!fits(cx, right_limit, cb.header.x, text_y, &bar_full, opt_w)) {
                            str_free(&key_text);
                            str_free(&val_text);
                            break;
                        }
                        const GfxRectangle chip_rect = {cx, chip_y, opt_w, chip_h};
                        const GfxColor option_c =
                            TextPaneCardColor(card->look.option, cb.is_src ? accent : ResolveHlGroup(SV_LIT("Border")));
                        gfx_draw_rectangle_rounded(chip_rect, 0.5f, 6,
                                                   gfx_fade(card->look.option.set ? option_c : accent, 0.07f));
                        gfx_draw_rectangle_rounded_lines_ex(chip_rect, 0.5f, 6, 1.0f, gfx_fade(option_c, 0.55f));
                        gfx_draw_text_ex(g_font, str_cstr(&key_text), (GfxVector2){cx + 6.0f, text_y}, g_font_size, 0,
                                         TextPaneCardColor(card->look.option,
                                                           cb.is_src ? accent : ResolveHlGroup(SV_LIT("MutedFg"))));
                        if (opt->value.len) {
                            gfx_draw_text_ex(
                                g_font, str_cstr(&val_text) + 1, (GfxVector2){cx + 6.0f + key_w + g_char_width, text_y},
                                g_font_size, 0,
                                TextPaneCardColor(card->look.header_text, ResolveHlGroup(SV_LIT("Normal"))));
                        }
                        cx += opt_w + 6.0f;

                        str_free(&key_text);
                        str_free(&val_text);
                    }
                    if (cb.folded && cb.folded_rows > 0 && !bar_full) {
                        char tally[48];
                        snprintf(tally, sizeof tally, "%d %s", cb.folded_rows, cb.folded_rows == 1 ? "line" : "lines");
                        const float tally_w = gfx_measure_text_ex(g_font, tally, g_font_size, 0).x;
                        if (cx + tally_w <= right_limit) {
                            gfx_draw_text_ex(g_font, tally, (GfxVector2){cx + 2.0f, text_y}, g_font_size, 0,
                                             ResolveHlGroup(SV_LIT("Comment")));
                        }
                    }
                }
            }
            if (cb.conceal_footer) {
                clear_overflow(tp, cb, cb.footer);
                gfx_draw_rectangle((int)(cb.footer.x), (int)(cb.footer.y), (int)(cb.footer.width),
                                   (int)(cb.footer.height), opaque_bg);
                slide_under(cb, cb.footer);
                gfx_draw_rectangle((int)(cb.footer.x), (int)(cb.footer.y), (int)(cb.footer.width),
                                   (int)(cb.footer.height), card_wash);
                const OrgLspStatus *lsp = cb.is_src ? ed_org_lsp_status_for_row(&g_editor, buf, card->begin_row) : NULL;
                if (lsp != NULL) {
                    const float rule_x = cb.footer.x + 8.0f;
                    const float rule_w = fmaxf(0.0f, cb.footer.width - 16.0f);
                    gfx_draw_rectangle((int)(rule_x), (int)(cb.footer.y), (int)(rule_w), 1, gfx_fade(accent, 0.35f));

                    OrgDocLspStatus status = org_lsp_status_view(lsp);
                    OrgDocLspStatusTone tone = org_lsp_status_tone_of(&status);
                    GfxColor tone_c = ResolveHlGroup(SV_LIT("MutedFg"));
                    if (tone == ORG_LSP_TONE_ERROR)
                        tone_c = ResolveHlGroup(SV_LIT("Error"));
                    else if (tone == ORG_LSP_TONE_WARN)
                        tone_c = ResolveHlGroup(SV_LIT("Warn"));
                    else if (tone == ORG_LSP_TONE_OK)
                        tone_c = ResolveHlGroup(SV_LIT("Green"));
                    const float dot_r = fmaxf(2.0f, g_font_size * 0.16f);
                    const float dot_cx = cb.footer.x + 10.0f + dot_r;
                    gfx_draw_circle((int)(dot_cx), (int)(cb.footer.y + cb.footer.height / 2.0f), dot_r, tone_c);
                    const float sx = dot_cx + dot_r + 6.0f;
                    const float s_limit = cb.footer.x + cb.footer.width - 8.0f;

                    Str s_text = {0};
                    org_format_lsp_status(&status, &s_text);
                    fit_label(&s_text, s_limit - sx);
                    if (s_text.len) {
                        const float s_y = cb.footer.y + (cb.footer.height - g_font_size) / 2.0f;
                        gfx_draw_text_ex(g_font, str_cstr(&s_text), (GfxVector2){sx, s_y}, g_font_size, 0,
                                         tone == ORG_LSP_TONE_ERROR || tone == ORG_LSP_TONE_WARN
                                             ? tone_c
                                             : ResolveHlGroup(SV_LIT("MutedFg")));
                    }

                    str_free(&s_text);
                }
            }
            const char *bare_hl = sv_eq_cstr(str_view(&card->kind), "abstract") ? "Cyan" : "Purple";
            GfxColor border = card->bare  ? gfx_fade(ResolveHlGroup(sv_from_cstr(bare_hl)),
                                                    cb.active                                  ? 0.8f
                                                     : sv_eq_cstr(str_view(&card->kind), "box") ? 0.3f
                                                                                                : 0.4f)
                              : cb.is_src ? (cb.active ? accent : gfx_fade(accent, 0.55f))
                              : cb_slide  ? gfx_fade(ResolveHlGroup(SV_LIT("Cyan")), cb.active ? 0.85f : 0.5f)
                                          : gfx_fade(ResolveHlGroup(SV_LIT("Border")), cb.active ? 1.0f : 0.7f);
            border = TextPaneCardColor(cb.active ? card->look.border_active : card->look.border, border);
            gfx_draw_rectangle_rounded_lines_ex(cb.rect, card_rr, 6, cb.active ? 2.0f : 1.0f, border);
            if (card->look.stripe.hl.len && cb.rect.height > 8.0f) {
                const float stripe_w =
                    fmaxf(2.0f, fminf(roundf(g_char_width * 0.35f), floorf(text_x - cb.rect.x - 3.0f)));
                gfx_draw_rectangle_rounded(
                    (GfxRectangle){cb.rect.x + 1.0f, cb.rect.y + 1.0f, stripe_w, cb.rect.height - 2.0f}, 0.5f, 4,
                    TextPaneCardColor(card->look.stripe, ResolveHlGroup(sv_from_cstr(bare_hl))));
            }
            bool restroke_outline = false; // set by the in-card fallback below, which paints over the card's top edge

            for (size_t ei = 0; ei < tp->org_card_eol_texts.len; ++ei) {
                const OrgCardEolText et = tp->org_card_eol_texts.items[ei];
                if (et.box != ci) continue;
                const float limit = x + w - (float)(kMarginX);
                const float card_right = cb.rect.x + cb.rect.width;
                float ex = card_right + g_char_width;
                const bool after_border = ex + gfx_measure_text_ex(g_font, "...", g_font_size, 0).x < limit;
                float avail = limit - ex;
                const float inner_right = (et.on_header && play_left > 0.0f) ? (play_left - 6.0f) : (card_right - 8.0f);
                if (!after_border) {
                    avail = fmaxf(0.0f, inner_right - (cb.rect.x + 8.0f));
                    avail = fminf(avail, cb.rect.width * 0.5f); // never more than the bar's right half
                }
                if (avail < g_char_width * 4.0f) continue; // nowhere to put it; the gutter badge still marks the row

                Str et_text = str_from(str_view(&et.text));
                float tw = fit_label(&et_text, avail);
                if (!et_text.len) {
                    str_free(&et_text);
                    continue;
                }
                if (!after_border) {
                    ex = inner_right - tw;
                    const GfxRectangle owner = et.on_header ? cb.header : cb.footer;
                    const float band_top = fmaxf(et.y, owner.y);
                    const float band_bottom = fminf(et.y + (float)(line_height), owner.y + owner.height);
                    const GfxRectangle band = {ex - 6.0f, band_top, tw + 12.0f, band_bottom - band_top};
                    if (band.height <= 0) {
                        str_free(&et_text);
                        continue;
                    }
                    gfx_draw_rectangle((int)(band.x), (int)(band.y), (int)(band.width), (int)(band.height), opaque_bg);
                    gfx_draw_rectangle((int)(band.x), (int)(band.y), (int)(band.width), (int)(band.height),
                                       et.on_header ? header_wash : card_wash);
                    if (et.on_header) {
                        gfx_draw_rectangle((int)(band.x), (int)(cb.header.y + cb.header.height - 1.0f),
                                           (int)(band.width), 1, gfx_fade(accent, cb.is_src ? 0.45f : 0.25f));
                    }
                    restroke_outline = true;
                }
                gfx_draw_text_ex(g_font, str_cstr(&et_text), (GfxVector2){ex, et.y}, g_font_size, 0, et.color);

                str_free(&et_text);
            }
            if (restroke_outline) {
                gfx_draw_rectangle_rounded_lines_ex(cb.rect, card_rr, 6, cb.active ? 2.0f : 1.0f, border);
            }
        }
}
