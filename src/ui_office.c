// Office pane fonts, word-wrap, format runs, side panels and scrollbar. See
// ui_office.h.

#include "ui_office.h"

#include <stdint.h>

#include "base/str.h"
#include "editor_bridge.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "ui_click.h"
#include "ui_globals.h"
#include "ui_text.h"

OfficeStatusInfo g_office_status = {
    .valid = false,
    .buffer_id = 0,
    .word_count = 0,
    .page_estimate = 1,
    .page_total_estimate = 1,
    .zoom = 1.0f,
    .scroll_fraction = 0.0f,
    .visible_fraction = 1.0f,
    .total_height = 0.0f,
    .max_width = 0.0f,
    .body_size = 0.0f,
};

static GfxColor office_hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }

// std::max / std::min with their operand order (the first argument wins a tie).
static int office_maxi(int a, int b) { return (a < b) ? b : a; }
static int office_mini(int a, int b) { return (b < a) ? b : a; }
// std::clamp(v, lo, hi): a NaN `v` passes through.
static float office_clampf(float v, float lo, float hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }
static int office_clampi(int v, int lo, int hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }

GfxFont *ui_office_font_for(const DocFormat *fmt) {
    if (fmt->font_family == DOC_FONT_SERIF) {
        if (fmt->bold && fmt->italic) return &g_office_font_serif_bolditalic;
        if (fmt->bold) return &g_office_font_serif_bold;
        if (fmt->italic) return &g_office_font_serif_italic;
        return &g_office_font_serif_regular;
    }
    if (fmt->font_family == DOC_FONT_MONO) {
        if (fmt->bold && fmt->italic) return &g_office_font_mono_bolditalic;
        if (fmt->bold) return &g_office_font_mono_bold;
        if (fmt->italic) return &g_office_font_mono_italic;
        return &g_office_font_mono_regular;
    }
    if (fmt->bold && fmt->italic) return &g_office_font_bolditalic;
    if (fmt->bold) return &g_office_font_bold;
    if (fmt->italic) return &g_office_font_italic;
    return &g_office_font_regular;
}

float ui_office_heading_multiplier(int heading_level) {
    switch (heading_level) {
        case 1: return 1.8f;
        case 2: return 1.5f;
        case 3: return 1.3f;
        case 4: return 1.15f;
        default: return heading_level > 0 ? 1.1f : 1.0f;
    }
}

// The format at byte `col` of `p` (office_format_at over its spans).
static DocFormat office_format_at_col(const OfficePara *p, int col) {
    DocFormat f;
    doc_format_init(&f);
    office_format_at(p->spans.items, p->spans.len, col, &f);
    return f;
}

static void office_wrap_push(EditorOfficeWrapLines *out, int start, int end) {
    const EditorOfficeWrapLine line = {start, end};
    array_push(out, line);
}

// The pixel width of the token/tab spanning [s, e) in its formatted font.
static float office_token_width(const OfficePara *p, int s, int e, float font_size, Str *scratch) {
    const char *text = str_cstr(&p->text);
    if (e == s + 1 && text[s] == '\t') {
        const DocFormat fmt = office_format_at_col(p, s);
        return gfx_measure_text_ex(*ui_office_font_for(&fmt), " ", font_size, 0).x * 4.0f;
    }
    const DocFormat fmt = office_format_at_col(p, s);
    str_set(scratch, sv_make(text + s, (size_t)(e - s)));
    return gfx_measure_text_ex(*ui_office_font_for(&fmt), str_cstr(scratch), font_size, 0).x;
}

void ui_office_word_wrap(const OfficePara *p, float max_width, float font_size, EditorOfficeWrapLines *out) {
    out->len = 0;
    const char *text = str_cstr(&p->text);
    const int n = (int)p->text.len;
    if (max_width < 1.0f) max_width = 1.0f;
    if (n == 0) {
        office_wrap_push(out, 0, 0);
        return;
    }
    Str scratch = STR_INIT;
    int line_start = 0;
    float cur_width = 0.0f;
    int i = 0;
    while (i < n) {
        const unsigned char c = (unsigned char)text[i];
        if (c == '\n') {
            office_wrap_push(out, line_start, i);
            line_start = i + 1;
            cur_width = 0.0f;
            i++;
            continue;
        }
        int tok_end;
        if (c == ' ' || c == '\t') {
            tok_end = i + 1;
        } else {
            tok_end = i;
            while (tok_end < n) {
                const unsigned char tc = (unsigned char)text[tok_end];
                if (tc == ' ' || tc == '\t' || tc == '\n') break;
                tok_end++;
            }
        }
        const float w = office_token_width(p, i, tok_end, font_size, &scratch);
        const bool is_ws = (c == ' ' || c == '\t');
        if (cur_width + w > max_width && i > line_start) {
            if (is_ws) {
                // Drops the whitespace token that would have overflowed --
                // it's simply consumed, not carried to the next line
                // (matches the ordinary "trailing space vanishes at a
                // wrap point" convention).
                office_wrap_push(out, line_start, i);
                line_start = tok_end;
                cur_width = 0.0f;
                i = tok_end;
                continue;
            }
            office_wrap_push(out, line_start, i);
            line_start = i;
            cur_width = 0.0f;
        }
        cur_width += w;
        i = tok_end;
    }
    office_wrap_push(out, line_start, n);
    str_free(&scratch);
}

float ui_office_para_extra_height(const OfficeDocument *doc, const OfficePara *para, float max_width, float body_size) {
    float extra = 0.0f;
    if (para->table_ref >= 0 && para->table_ref < (int)doc->tables.len) {
        const OfficeTable *tbl = &doc->tables.items[para->table_ref];
        const float cell_font = body_size * 0.85f;
        const float cell_h = cell_font + 12.0f;
        extra += cell_h * (float)tbl->rows + 8.0f;
    }
    if (para->image_ref >= 0 && para->image_ref < (int)doc->images.len) {
        const OfficeImage *img = &doc->images.items[para->image_ref];
        if (img->natural_w > 0 && img->natural_h > 0) {
            const float draw_w = (float)img->natural_w;
            float draw_h = (float)img->natural_h;
            if (draw_w > max_width) draw_h *= max_width / draw_w;
            extra += draw_h + 8.0f;
        }
    }
    return extra;
}

static void office_run_push(OfficeFormatRunList *out, int start, int end, const DocFormat *fmt, bool dollar) {
    OfficeFormatRun run;
    run.start = start;
    run.end = end;
    run.fmt = *fmt;
    run.dollar_delimited_math = dollar;
    array_push(out, run);
}

void ui_office_format_runs(const OfficePara *p, int a, int b, OfficeFormatRunList *out) {
    DocFormat plain;
    doc_format_init(&plain);
    int pos = a;
    for (size_t k = 0; k < p->spans.len; k++) {
        const DocSpan *sp = &p->spans.items[k];
        if (sp->end <= a) continue;
        if (sp->start >= b) break;
        const int s = office_maxi(sp->start, a);
        const int e = office_mini(sp->end, b);
        if (s > pos) office_run_push(out, pos, s, &plain, false);
        if (e > s) office_run_push(out, s, e, &sp->fmt, false);
        pos = office_maxi(pos, e);
    }
    if (pos < b) office_run_push(out, pos, b, &plain, false);
}

void ui_office_display_runs(const OfficePara *p, int a, int b, bool reveal_active_source, int cursor_col,
                            OfficeFormatRunList *out) {
    OfficeFormatRunList bases = ARRAY_INIT;
    ui_office_format_runs(p, a, b, &bases);
    const char *t = str_cstr(&p->text);
    for (size_t k = 0; k < bases.len; k++) {
        const OfficeFormatRun base = bases.items[k];
        if (base.fmt.math) {
            array_push(out, base);
            continue;
        }
        int pos = base.start;
        while (pos < base.end) {
            int open = -1;
            for (int i = pos; i < base.end; ++i) {
                if (t[i] != '$' || (i > base.start && t[i - 1] == '\\')) continue;
                if ((i + 1 < base.end && t[i + 1] == '$') || (i > base.start && t[i - 1] == '$')) continue;
                open = i;
                break;
            }
            if (open < 0) {
                if (pos < base.end) office_run_push(out, pos, base.end, &base.fmt, false);
                break;
            }
            int close = -1;
            for (int i = open + 1; i < base.end; ++i) {
                if (t[i] != '$' || t[i - 1] == '\\') continue;
                if ((i + 1 < base.end && t[i + 1] == '$') || t[i - 1] == '$') continue;
                close = i;
                break;
            }
            if (close < 0) {
                office_run_push(out, pos, base.end, &base.fmt, false);
                break;
            }
            if (open > pos) office_run_push(out, pos, open, &base.fmt, false);
            // Cursor at either delimiter counts as being inside the chunk;
            // this makes it possible to correct/remove the delimiters too.
            if (reveal_active_source && cursor_col >= open && cursor_col <= close + 1) {
                office_run_push(out, open, close + 1, &base.fmt, false);
            } else {
                DocFormat math_format = base.fmt;
                math_format.math = true;
                office_run_push(out, open + 1, close, &math_format, true);
            }
            pos = close + 1;
        }
    }
    array_free(&bases);
}

// ---- Side panels -------------------------------------------------------

typedef void (*OfficeRailGlyph)(GfxVector2 c, GfxColor color);

// Draws one rounded icon button on the office side rail at vertical center
// `cy`, highlighting it if active or hovered, painting its glyph and
// registering `on_click` (when there is one) as its click handler.
static void office_rail_icon(GfxRectangle rail, float cy, bool active, OfficeRailGlyph draw, void (*on_click)(void *)) {
    const GfxRectangle hit = {rail.x + 4.0f, cy - 14.0f, rail.width - 8.0f, 28.0f};
    const GfxVector2 mouse = gfx_get_mouse_position();
    const bool hovered = gfx_check_collision_point_rec(mouse, hit);
    if (active) gfx_draw_rectangle_rounded(hit, 0.3f, 6, office_hl("AccentTint"));
    else if (hovered) gfx_draw_rectangle_rounded(hit, 0.3f, 6, office_hl("CursorLine"));
    const GfxColor color = active ? office_hl("Accent") : office_hl("MutedFg");
    const GfxVector2 c = {rail.x + rail.width / 2.0f, cy};
    draw(c, color);
    if (on_click) {
        const UiAction a = {on_click, NULL, NULL, NULL};
        ui_click_register(hit, a);
    }
}

// A little "page with lines" glyph (the Outline toggle).
static void office_glyph_outline(GfxVector2 c, GfxColor color) {
    const GfxRectangle page = {c.x - 7.0f, c.y - 9.0f, 14.0f, 18.0f};
    gfx_draw_rectangle_lines_ex(page, 1.3f, color);
    for (int i = 0; i < 3; i++) {
        const float ly = page.y + 4.0f + (float)i * 4.5f;
        gfx_draw_line_ex((GfxVector2){page.x + 2.5f, ly}, (GfxVector2){page.x + page.width - 2.5f, ly}, 1.1f, color);
    }
}

// A magnifying glass (decorative).
static void office_glyph_search(GfxVector2 c, GfxColor color) {
    gfx_draw_circle_lines((int)(c.x - 2.0f), (int)(c.y - 2.0f), 5.0f, color);
    gfx_draw_line_ex((GfxVector2){c.x + 1.5f, c.y + 1.5f}, (GfxVector2){c.x + 6.0f, c.y + 6.0f}, 1.4f, color);
}

// A small bordered flag shape (decorative).
static void office_glyph_comment(GfxVector2 c, GfxColor color) {
    const GfxRectangle rb = {c.x - 5.0f, c.y - 8.0f, 10.0f, 16.0f};
    gfx_draw_rectangle_lines_ex(rb, 1.2f, color);
    gfx_draw_triangle((GfxVector2){rb.x + rb.width, rb.y + rb.height}, (GfxVector2){rb.x, rb.y + rb.height},
                      (GfxVector2){rb.x + rb.width / 2.0f, rb.y + rb.height - 6.0f}, office_hl("MenuBar"));
}

// A circle with hour/minute hands (decorative).
static void office_glyph_clock(GfxVector2 c, GfxColor color) {
    gfx_draw_circle_lines((int)c.x, (int)c.y, 7.0f, color);
    gfx_draw_line_ex(c, (GfxVector2){c.x, c.y - 4.0f}, 1.2f, color);
    gfx_draw_line_ex(c, (GfxVector2){c.x + 3.0f, c.y}, 1.2f, color);
}

// Two concentric circles (decorative).
static void office_glyph_target(GfxVector2 c, GfxColor color) {
    gfx_draw_circle_lines((int)c.x, (int)c.y, 7.0f, color);
    gfx_draw_circle_lines((int)c.x, (int)c.y, 3.0f, color);
}

static void office_toggle_outline(void *ctx) {
    (void)ctx;
    g_office_outline_open = !g_office_outline_open;
}

static void office_close_outline(void *ctx) {
    (void)ctx;
    g_office_outline_open = false;
}

static void office_close_format(void *ctx) {
    (void)ctx;
    g_office_format_open = false;
}

// Switches the Format panel to the tab in ctx (0 = Format, 1 = Insert).
static void office_select_format_tab(void *ctx) { g_office_format_tab = (int)(intptr_t)ctx; }

// Toggles the character format named by ctx ('b', 'i', 'u', 's') on the selection.
static void office_toggle_format_action(void *ctx) { editor_office_toggle_format(g_ui_editor, (char)(intptr_t)ctx); }

// Sets the current paragraph's alignment to the DocAlign in ctx.
static void office_set_alignment_action(void *ctx) { editor_office_set_alignment(g_ui_editor, (DocAlign)(intptr_t)ctx); }

static void office_insert_image_action(void *ctx) {
    (void)ctx;
    editor_office_insert_image_prompt(g_ui_editor);
}

static void office_insert_table_action(void *ctx) {
    (void)ctx;
    editor_office_insert_table_prompt(g_ui_editor);
}

static void office_insert_math_action(void *ctx) {
    (void)ctx;
    editor_office_insert_math_prompt(g_ui_editor);
}

typedef struct OfficeOutlineJump {
    int buffer_id;
    int para;
} OfficeOutlineJump;

// Clicking an outline row moves the office cursor to that heading paragraph
// and scrolls the document to it.
static void office_outline_jump(void *ctx) {
    const OfficeOutlineJump *j = ctx;
    editor_office_set_cursor_para(g_ui_editor, j->buffer_id, j->para);
    editor_office_set_scroll(g_ui_editor, j->buffer_id, j->para, 0);
}

// A heading's outline label, trimmed a byte at a time to fit `avail` pixels.
static void office_outline_label(const OfficePara *para, float fsize, float avail, Str *text) {
    if (para->text.len == 0) {
        str_set(text, sv_from_cstr("(untitled heading)"));
    } else {
        str_set(text, str_view(&para->text));
    }
    while (text->len > 0 && gfx_measure_text_ex(g_font, str_cstr(text), fsize, 0).x > avail) str_truncate(text, text->len - 1);
}

typedef void (*OfficeButtonGlyph)(GfxRectangle rect, GfxColor color, int arg);

// Draws one square icon button in a horizontal row of the Format panel at
// `*bx`, highlighting it if active or hovered, painting its icon, registering
// `on_click` and advancing `*bx` past it.
static void office_icon_row_btn(float *bx, float py, bool active, float w, OfficeButtonGlyph draw, int arg, UiAction on_click) {
    const GfxRectangle rect = {*bx, py, w, 28.0f};
    const GfxVector2 mouse = gfx_get_mouse_position();
    const bool hovered = gfx_check_collision_point_rec(mouse, rect);
    if (active) gfx_draw_rectangle_rounded(rect, 0.25f, 6, office_hl("AccentTint"));
    else if (hovered) gfx_draw_rectangle_rounded(rect, 0.25f, 6, office_hl("CursorLine"));
    const GfxColor color = active ? office_hl("Accent") : office_hl("Normal");
    draw(rect, color, arg);
    ui_click_register(rect, on_click);
    *bx += w + 4.0f;
}

static const char *const kOfficeStyleLetters[] = {"B", "I", "U", "S"};

// The button's single-letter glyph (B/I/U/S, by index), centered in its rect.
static void office_glyph_letter(GfxRectangle rect, GfxColor color, int index) {
    const char *ch = kOfficeStyleLetters[index];
    const GfxVector2 ts = gfx_measure_text_ex(g_font, ch, g_font_size, 0);
    gfx_draw_text_ex(g_font, ch, (GfxVector2){rect.x + (rect.width - ts.x) / 2.0f, rect.y + (rect.height - g_font_size) / 2.0f},
                     g_font_size, 0, color);
}

// A small left/center/right/justify text-line icon for alignment kind 0..3.
static void office_glyph_align(GfxRectangle rect, GfxColor color, int kind) {
    const float pad = rect.width * 0.22f;
    const float full = rect.width - 2.0f * pad, bar_h = 2.0f;
    const float gap = (rect.height - 4.0f * bar_h) / 5.0f;
    const float widths[4] = {full, full * 0.62f, full, full * 0.8f};
    for (int i = 0; i < 4; i++) {
        const float bw = (kind == 3) ? full : widths[i];
        const float by = rect.y + gap * (float)(i + 1) + bar_h * (float)i;
        float bx0 = rect.x + pad;
        if (kind == 1) bx0 = rect.x + (rect.width - bw) / 2.0f;
        else if (kind == 2) bx0 = rect.x + rect.width - pad - bw;
        gfx_draw_rectangle((int)bx0, (int)by, (int)bw, (int)bar_h, color);
    }
}

// Draws a small muted section heading in the Format panel and advances `*py` past it.
static void office_section_label(GfxRectangle panel, float *py, const char *label) {
    gfx_draw_text_ex(g_font, label, (GfxVector2){panel.x + 14.0f, *py}, g_font_size * 0.85f, 0, office_hl("MutedFg"));
    *py += g_font_size * 0.85f + 8.0f;
}

static void office_draw_outline_panel(float ocx, float content_y, float content_h, int buffer_id, const OfficeSession *office_sess) {
    const GfxRectangle panel = {ocx, content_y, UI_OFFICE_OUTLINE_W, content_h};
    gfx_draw_rectangle((int)panel.x, (int)panel.y, (int)panel.width, (int)panel.height, office_hl("OfficePage"));
    gfx_draw_line_ex((GfxVector2){panel.x + panel.width, panel.y}, (GfxVector2){panel.x + panel.width, panel.y + panel.height}, 1.0f,
                     office_hl("Border"));
    float py = panel.y + 10.0f;
    gfx_draw_text_ex(g_font, "Outline", (GfxVector2){panel.x + 14.0f, py}, ui_menu_font_size(), 0, office_hl("Normal"));
    const GfxRectangle close_rect = {panel.x + panel.width - 28.0f, py - 2.0f, 20.0f, 20.0f};
    const GfxVector2 cc = {close_rect.x + close_rect.width / 2.0f, close_rect.y + close_rect.height / 2.0f};
    gfx_draw_line_ex((GfxVector2){cc.x - 4.0f, cc.y - 4.0f}, (GfxVector2){cc.x + 4.0f, cc.y + 4.0f}, 1.3f, office_hl("MutedFg"));
    gfx_draw_line_ex((GfxVector2){cc.x - 4.0f, cc.y + 4.0f}, (GfxVector2){cc.x + 4.0f, cc.y - 4.0f}, 1.3f, office_hl("MutedFg"));
    // Closes the Outline panel.
    ui_click_register(close_rect, (UiAction){office_close_outline, NULL, NULL, NULL});
    py += ui_menu_font_size() + 12.0f;
    // Search box: visual only in this pass -- filtering headings by
    // typed text would need its own text-input focus mode (mirroring
    // Mode::Prompt), a larger addition deferred out of this restyle.
    const GfxRectangle search = {panel.x + 12.0f, py, panel.width - 24.0f, 26.0f};
    gfx_draw_rectangle_rounded(search, 0.3f, 6, office_hl("MenuBar"));
    gfx_draw_text_ex(g_font, "Search document", (GfxVector2){search.x + 8.0f, search.y + 5.0f}, g_font_size * 0.8f, 0,
                     office_hl("MutedFg"));
    py += search.height + 10.0f;

    gfx_begin_scissor_mode((int)panel.x, (int)py, (int)panel.width, (int)(panel.y + panel.height - py));
    if (office_sess) {
        const OfficeDocument *doc = &office_sess->doc;
        g_office_status.outline_rows.len = 0;
        int active_heading_para = -1;
        const float row_h = g_font_size + 12.0f;
        float ry = py;
        Str text = STR_INIT;
        for (int pi = 0; pi < (int)doc->paragraphs.len; pi++) {
            const OfficePara *para = &doc->paragraphs.items[pi];
            if (para->heading_level <= 0) continue;
            if (pi <= office_sess->cursor_para) active_heading_para = pi;
            const GfxRectangle row = {panel.x, ry, panel.width, row_h};
            const float indent = 14.0f + (float)(para->heading_level - 1) * 14.0f;
            const float fsize = g_font_size * (para->heading_level == 1 ? 0.95f : 0.85f);
            // The trim only measured here; the label is drawn in the second pass.
            office_outline_label(para, fsize, panel.width - indent - 12.0f, &text);
            const OfficeOutlineJump jump = {buffer_id, pi};
            ui_click_register(row, ui_action_with_data(office_outline_jump, &jump, sizeof jump));
            const UiOfficeOutlineRow entry = {pi, row};
            array_push(&g_office_status.outline_rows, entry);
            ry += row_h;
        }
        // Highlight pass: now that active_heading_para is known, redraw
        // just that row's background before its text -- simplest way to
        // avoid a second full doc scan only to find the same index.
        for (size_t k = 0; k < g_office_status.outline_rows.len; k++) {
            const UiOfficeOutlineRow *entry = &g_office_status.outline_rows.items[k];
            if (entry->para != active_heading_para) continue;
            gfx_draw_rectangle_rec(entry->row, office_hl("AccentTint"));
        }
        ry = py;
        for (int pi = 0; pi < (int)doc->paragraphs.len; pi++) {
            const OfficePara *para = &doc->paragraphs.items[pi];
            if (para->heading_level <= 0) continue;
            const float indent = 14.0f + (float)(para->heading_level - 1) * 14.0f;
            const float fsize = g_font_size * (para->heading_level == 1 ? 0.95f : 0.85f);
            office_outline_label(para, fsize, panel.width - indent - 12.0f, &text);
            const GfxColor tc = (pi == active_heading_para) ? office_hl("Accent") : office_hl("Normal");
            gfx_draw_text_ex(g_font, str_cstr(&text), (GfxVector2){panel.x + indent, ry + (row_h - fsize) / 2.0f}, fsize, 0, tc);
            ry += row_h;
        }
        str_free(&text);
    }
    gfx_end_scissor_mode();
}

static void office_draw_format_panel(float ocx, float ocw, float content_y, float content_h, const OfficeSession *office_sess) {
    const GfxRectangle panel = {ocx + ocw - UI_OFFICE_FORMAT_W, content_y, UI_OFFICE_FORMAT_W, content_h};
    gfx_draw_rectangle((int)panel.x, (int)panel.y, (int)panel.width, (int)panel.height, office_hl("OfficePage"));
    gfx_draw_line_ex((GfxVector2){panel.x, panel.y}, (GfxVector2){panel.x, panel.y + panel.height}, 1.0f, office_hl("Border"));
    float py = panel.y + 10.0f;
    const float tab_w = 70.0f, tab_h = 26.0f;
    for (int t = 0; t < 2; t++) {
        const GfxRectangle tab = {panel.x + 14.0f + (float)t * (tab_w + 6.0f), py, tab_w, tab_h};
        const bool active = g_office_format_tab == t;
        if (active) gfx_draw_rectangle_rounded(tab, 0.3f, 6, office_hl("AccentTint"));
        const char *label = t == 0 ? "Format" : "Insert";
        const GfxVector2 ts = gfx_measure_text_ex(g_font, label, g_font_size * 0.85f, 0);
        gfx_draw_text_ex(g_font, label, (GfxVector2){tab.x + (tab.width - ts.x) / 2.0f, tab.y + (tab.height - ts.y * 0.85f) / 2.0f},
                         g_font_size * 0.85f, 0, active ? office_hl("Accent") : office_hl("Normal"));
        ui_click_register(tab, (UiAction){office_select_format_tab, (void *)(intptr_t)t, NULL, NULL});
    }
    const GfxRectangle close_rect = {panel.x + panel.width - 28.0f, py - 2.0f, 20.0f, 20.0f};
    const GfxVector2 cc = {close_rect.x + close_rect.width / 2.0f, close_rect.y + close_rect.height / 2.0f};
    gfx_draw_line_ex((GfxVector2){cc.x - 4.0f, cc.y - 4.0f}, (GfxVector2){cc.x + 4.0f, cc.y + 4.0f}, 1.3f, office_hl("MutedFg"));
    gfx_draw_line_ex((GfxVector2){cc.x - 4.0f, cc.y + 4.0f}, (GfxVector2){cc.x + 4.0f, cc.y - 4.0f}, 1.3f, office_hl("MutedFg"));
    // Closes the Format/Insert panel.
    ui_click_register(close_rect, (UiAction){office_close_format, NULL, NULL, NULL});
    py += tab_h + 14.0f;

    if (g_office_format_tab == 0) {
        office_section_label(panel, &py, "Text");
        float bx = panel.x + 14.0f;
        static const char kWhich[] = {'b', 'i', 'u', 's'};
        for (int k = 0; k < 4; k++) {
            const char which = kWhich[k];
            // Clicking toggles that character formatting on the current selection.
            office_icon_row_btn(&bx, py, office_sess && editor_office_format_active(g_ui_editor, which), 28.0f, office_glyph_letter, k,
                                (UiAction){office_toggle_format_action, (void *)(intptr_t)which, NULL, NULL});
        }
        py += 28.0f + 16.0f;

        office_section_label(panel, &py, "Paragraph");
        bx = panel.x + 14.0f;
        static const DocAlign kAligns[] = {DOC_ALIGN_LEFT, DOC_ALIGN_CENTER, DOC_ALIGN_RIGHT, DOC_ALIGN_JUSTIFY};
        for (int kind = 0; kind < 4; kind++) {
            const DocAlign align = kAligns[kind];
            // Clicking sets the current paragraph's alignment.
            office_icon_row_btn(&bx, py, office_sess && editor_office_alignment_active(g_ui_editor, align), 28.0f, office_glyph_align, kind,
                                (UiAction){office_set_alignment_action, (void *)(intptr_t)align, NULL, NULL});
        }
        py += 28.0f + 16.0f;

        office_section_label(panel, &py, "Page");
        const GfxRectangle margins = {panel.x + 14.0f, py, panel.width - 28.0f, 26.0f};
        gfx_draw_rectangle_rounded(margins, 0.2f, 6, office_hl("MenuBar"));
        gfx_draw_text_ex(g_font, "Margins: Normal", (GfxVector2){margins.x + 8.0f, margins.y + 5.0f}, g_font_size * 0.8f, 0,
                         office_hl("MutedFg"));
        py += margins.height + 8.0f;
        gfx_draw_text_ex(g_font, "Page color", (GfxVector2){panel.x + 14.0f, py + 5.0f}, g_font_size * 0.8f, 0, office_hl("MutedFg"));
        const GfxRectangle swatch = {panel.x + panel.width - 42.0f, py, 28.0f, 18.0f};
        gfx_draw_rectangle_rec(swatch, office_hl("OfficePage"));
        gfx_draw_rectangle_lines_ex(swatch, 1.0f, office_hl("Border"));
    } else {
        office_section_label(panel, &py, "Insert");
        static const struct {
            const char *label;
            void (*action)(void *);
        } kItems[] = {
            {"Image", office_insert_image_action},     // opens the insert-image prompt
            {"Table", office_insert_table_action},     // opens the insert-table prompt
            {"Equation", office_insert_math_action},   // inserts a math/equation block
        };
        for (size_t k = 0; k < sizeof kItems / sizeof kItems[0]; k++) {
            const GfxRectangle row = {panel.x + 12.0f, py, panel.width - 24.0f, 30.0f};
            const GfxVector2 mouse = gfx_get_mouse_position();
            if (gfx_check_collision_point_rec(mouse, row)) gfx_draw_rectangle_rounded(row, 0.2f, 6, office_hl("CursorLine"));
            gfx_draw_text_ex(g_font, kItems[k].label, (GfxVector2){row.x + 10.0f, row.y + (row.height - g_font_size) / 2.0f}, g_font_size, 0,
                             office_hl("Normal"));
            ui_click_register(row, (UiAction){kItems[k].action, NULL, NULL, NULL});
            py += row.height + 4.0f;
        }
    }
}

void ui_office_draw_side_panels(float pane_x, float pane_w, float content_y, float content_h, int buffer_id,
                                const OfficeSession *office_sess, float *ocx, float *ocw) {
    *ocx = pane_x;
    *ocw = pane_w;

    // --- Left: icon rail (always shown for an office pane) ---
    const GfxRectangle rail = {*ocx, content_y, UI_OFFICE_RAIL_W, content_h};
    gfx_draw_rectangle((int)rail.x, (int)rail.y, (int)rail.width, (int)rail.height, office_hl("MenuBar"));
    gfx_draw_line_ex((GfxVector2){rail.width, rail.y}, (GfxVector2){rail.width, rail.y + rail.height}, 1.0f, office_hl("Border"));

    // Outline toggle. The only functional icon on this rail; the rest below
    // are drawn for visual fidelity with the reference design but
    // intentionally not wired to anything yet (no on_click), same documented
    // tradeoff as the format panel's margins/page-color controls.
    office_rail_icon(rail, rail.y + 30.0f, g_office_outline_open, office_glyph_outline, office_toggle_outline);
    office_rail_icon(rail, rail.y + 72.0f, false, office_glyph_search, NULL);
    office_rail_icon(rail, rail.y + 108.0f, false, office_glyph_comment, NULL);
    office_rail_icon(rail, rail.y + 144.0f, false, office_glyph_clock, NULL);
    office_rail_icon(rail, rail.y + rail.height - 26.0f, false, office_glyph_target, NULL);
    *ocx += UI_OFFICE_RAIL_W;
    *ocw -= UI_OFFICE_RAIL_W;

    // --- Outline panel (left, when toggled open) ---
    if (g_office_outline_open && *ocw - UI_OFFICE_OUTLINE_W > 100.0f) {
        office_draw_outline_panel(*ocx, content_y, content_h, buffer_id, office_sess);
        *ocx += UI_OFFICE_OUTLINE_W;
        *ocw -= UI_OFFICE_OUTLINE_W;
    }

    // --- Format/Insert panel (right, when toggled open) ---
    if (g_office_format_open && *ocw - UI_OFFICE_FORMAT_W > 100.0f) {
        office_draw_format_panel(*ocx, *ocw, content_y, content_h, office_sess);
        *ocw -= UI_OFFICE_FORMAT_W;
    }
}

// Converts a target 0..1 fraction of the document's total wrapped height
// into a (scroll_para, scroll_line_in_para) pair by walking paragraphs from
// the top -- the inverse of DrawPane's own height-at-scroll accumulation,
// reusing the same cached max_width/body_size layout inputs
// (g_office_status) so both walks agree.
static void office_scroll_to_fraction(const OfficeSession *office_sess, float fraction) {
    fraction = office_clampf(fraction, 0.0f, 1.0f);
    const float target_h = fraction * g_office_status.total_height;
    const OfficeDocument *doc = &office_sess->doc;
    const int para_count = (int)doc->paragraphs.len;
    float acc = 0.0f;
    EditorOfficeWrapLines lines = {NULL, 0, 0};
    for (int pi = 0; pi < para_count; pi++) {
        const OfficePara *para = &doc->paragraphs.items[pi];
        const float size = g_office_status.body_size * ui_office_heading_multiplier(para->heading_level);
        const float plh = size * 1.35f;
        ui_office_word_wrap(para, g_office_status.max_width, size, &lines);
        const int line_count = office_maxi(1, (int)lines.len);
        const float para_h = plh * (float)line_count + ui_office_para_extra_height(doc, para, g_office_status.max_width, g_office_status.body_size);
        if (acc + para_h > target_h || pi == para_count - 1) {
            const int line = office_clampi((int)((target_h - acc) / plh), 0, line_count - 1);
            editor_office_set_scroll(g_ui_editor, g_office_status.buffer_id, pi, line);
            break;
        }
        acc += para_h;
    }
    array_free(&lines);
}

void ui_office_update_scrollbar(void) {
    if (!g_office_status.valid) {
        g_office_scroll_drag.active = false;
        return;
    }
    const OfficeSession *office_sess = editor_office_find(g_ui_editor, g_office_status.buffer_id);
    if (!office_sess || office_sess->doc.paragraphs.len == 0) {
        g_office_scroll_drag.active = false;
        return;
    }
    const GfxRectangle track = g_office_status.track;
    const GfxRectangle thumb = g_office_status.thumb;
    const GfxVector2 mouse = gfx_get_mouse_position();

    if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
        if (gfx_check_collision_point_rec(mouse, thumb)) {
            g_office_scroll_drag.active = true;
            g_office_scroll_drag.grab_offset_y = mouse.y - thumb.y;
        } else if (gfx_check_collision_point_rec(mouse, track)) {
            const float target_top_y = mouse.y - thumb.height * 0.5f;
            const float fraction = (track.height > thumb.height) ? (target_top_y - track.y) / (track.height - thumb.height) : 0.0f;
            office_scroll_to_fraction(office_sess, fraction);
        }
    }
    if (g_office_scroll_drag.active) {
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
            const float new_top_y = mouse.y - g_office_scroll_drag.grab_offset_y;
            const float fraction = (track.height > thumb.height) ? (new_top_y - track.y) / (track.height - thumb.height) : 0.0f;
            office_scroll_to_fraction(office_sess, fraction);
        } else {
            g_office_scroll_drag.active = false;
        }
    }
}
