// Transient popups. See ui_popups.h.

#include "ui_popups.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "editor_bridge.h"
#include "editor_picker.h"
#include "editor_state.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "gfx/vecmath.h"
#include "python_doc_format.h"
#include "ui_globals.h"
#include "ui_media.h"
#include "ui_overlays.h"
#include "ui_text.h"

static GfxColor pp_hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }
// std::max / std::min with their operand order (the first argument wins a tie).
static int pp_maxi(int a, int b) { return (a < b) ? b : a; }
static int pp_mini(int a, int b) { return (b < a) ? b : a; }
static float pp_maxf(float a, float b) { return (a < b) ? b : a; }
static float pp_minf(float a, float b) { return (b < a) ? b : a; }
static size_t pp_minz(size_t a, size_t b) { return (b < a) ? b : a; }
// std::clamp(v, lo, hi).
static int pp_clampi(int v, int lo, int hi) { return (v < lo) ? lo : (hi < v) ? hi : v; }

// `v` measured / drawn as the C string a std::string's c_str() was (up to
// its first NUL).
static float pp_measure(StrView v, float size) {
    Str s = str_from(v);
    const float w = gfx_measure_text_ex(g_font, str_cstr(&s), size, 0).x;
    str_free(&s);
    return w;
}
static void pp_draw(StrView v, GfxVector2 pos, float size, GfxColor tint) {
    Str s = str_from(v);
    gfx_draw_text_ex(g_font, str_cstr(&s), pos, size, 0, tint);
    str_free(&s);
}
static StrView pp_sub(StrView v, size_t pos, size_t len) {
    if (pos > v.len) pos = v.len;
    if (len > v.len - pos) len = v.len - pos;
    return sv_make(v.ptr ? v.ptr + pos : "", len);
}

// SplitLines: `text` cut at every '\n' (always at least one line, the last
// one after the final newline, possibly empty).
typedef ARRAY(StrView) PpLines;
static void pp_split_lines(StrView text, PpLines *out) {
    size_t start = 0;
    for (;;) {
        const char *nl = text.len > start ? memchr(text.ptr + start, '\n', text.len - start) : NULL;
        if (!nl) {
            array_push(out, sv_make(text.ptr ? text.ptr + start : "", text.len - start));
            break;
        }
        const size_t at = (size_t)(nl - text.ptr);
        array_push(out, sv_make(text.ptr + start, at - start));
        start = at + 1;
    }
}

// --- Toasts ------------------------------------------------------------

GfxColor ui_notify_level_color(EditorNotifyLevel level) {
    switch (level) {
        case EDITOR_NOTIFY_ERROR: return pp_hl("Error");
        case EDITOR_NOTIFY_WARN: return pp_hl("Warn");
        case EDITOR_NOTIFY_INFO: return pp_hl("Info");
        case EDITOR_NOTIFY_DEBUG: return pp_hl("Debug");
    }
    return pp_hl("Normal");
}

const char *ui_notify_level_glyph(EditorNotifyLevel level) {
    // Nerd Font icon glyphs (g_icon_font, see ui_draw_text): g_font's own
    // atlas is ASCII-only, so a Unicode symbol drawn through it is tofu.
    switch (level) {
        case EDITOR_NOTIFY_ERROR: return "\xef\x81\x97";  // U+F057 nf-fa-times_circle
        case EDITOR_NOTIFY_WARN: return "\xef\x81\xb1";   // U+F071 nf-fa-exclamation_triangle
        case EDITOR_NOTIFY_INFO: return "\xef\x81\x9a";   // U+F05A nf-fa-info_circle
        case EDITOR_NOTIFY_DEBUG: return "\xef\x86\x88";  // U+F188 nf-fa-bug
    }
    return "";
}

// GPU copies of toast previews (EditorNotifyEntry.preview), keyed by entry
// id; uploaded on first draw, dropped once the toast is gone.
static IntMap g_toast_preview_textures;  // toast id -> GfxTexture2D
static bool g_toast_preview_textures_ready;

static bool pp_toast_has_preview(const EditorNotifyList *toasts, int id) {
    bool live = false;
    for (size_t i = 0; i < toasts->len; i++) live = live || (toasts->items[i].id == id && toasts->items[i].preview);
    return live;
}

void ui_toast_stack_draw(void) {
    EditorState *ed = g_ui_editor;
    const EditorNotifyList *toasts = &ed->toasts_;
    if (!g_toast_preview_textures_ready) {
        intmap_init(&g_toast_preview_textures, sizeof(GfxTexture2D));
        g_toast_preview_textures_ready = true;
    }
    for (size_t i = 0; i < intmap_len(&g_toast_preview_textures);) {
        const int id = (int)(int64_t)intmap_key_at(&g_toast_preview_textures, i);
        if (pp_toast_has_preview(toasts, id)) {
            i++;
            continue;
        }
        const GfxTexture2D tex = *(const GfxTexture2D *)intmap_value_at(&g_toast_preview_textures, i);
        if (tex.id != 0) gfx_unload_texture(tex);
        intmap_remove(&g_toast_preview_textures, (uint64_t)(int64_t)id, NULL);  // moves the last entry to i
    }
    if (toasts->len == 0) return;
    const int screen_w = gfx_get_screen_width();
    const float font_size = ui_menu_font_size();
    const float small = roundf(font_size * 0.85f);
    float y = 8.0f;
    for (size_t k = toasts->len; k-- > 0;) {
        const EditorNotifyEntry *it = &toasts->items[k];
        const bool rich = it->subtitle.len != 0 || it->preview;
        if (!rich) {
            Str text = str_from_cstr(ui_notify_level_glyph(it->level));
            str_append_cstr(&text, "  ");
            str_append(&text, str_view(&it->message));
            const float text_w = ui_measure_text(str_view(&text), font_size);
            const float box_w = text_w + 24;
            const float box_h = font_size + 14;
            const float x = (float)screen_w - box_w - 10;
            gfx_draw_rectangle((int)x, (int)y, (int)box_w, (int)box_h, pp_hl("FloatBg"));
            gfx_draw_rectangle_lines((int)x, (int)y, (int)box_w, (int)box_h, ui_notify_level_color(it->level));
            ui_draw_text(str_view(&text), (GfxVector2){x + 12, y + 7}, font_size, pp_hl("Normal"), false);
            str_free(&text);
            y += box_h + 6;
            continue;
        }
        // Card: picture (16:9, two text lines tall) | glyph + message / subtitle.
        const float pad = 10.0f;
        const float text_h = font_size + 4.0f + small;
        const float box_h = roundf(text_h + 2.0f * pad);
        const float pic_h = box_h - 2.0f * pad;
        float pic_w = 0.0f;
        GfxTexture2D tex = {0};
        if (it->preview && it->preview->w > 0 && it->preview->h > 0 && it->preview->size != 0) {
            GfxTexture2D *found = (GfxTexture2D *)intmap_get(&g_toast_preview_textures, (uint64_t)(int64_t)it->id);
            if (!found) {
                GfxImage img = {0};
                img.data = (void *)(uintptr_t)it->preview->rgba;
                img.width = it->preview->w;
                img.height = it->preview->h;
                img.mipmaps = 1;
                img.format = GFX_PIXEL_FORMAT_R8G8B8A8;
                const GfxTexture2D loaded = gfx_load_texture_from_image(img);
                found = (GfxTexture2D *)intmap_put(&g_toast_preview_textures, (uint64_t)(int64_t)it->id, NULL);
                *found = loaded;
            }
            tex = *found;
            if (tex.id != 0) pic_w = roundf(pic_h * (float)tex.width / (float)tex.height);
        }
        Str glyph = str_from_cstr(ui_notify_level_glyph(it->level));
        str_append_cstr(&glyph, "  ");
        const float glyph_w = ui_measure_text(str_view(&glyph), font_size);
        // Keep the card to a sane width: the title gets an ellipsis past
        // about a third of the screen rather than running the card across
        // the whole top edge.
        const float max_text_w = pp_maxf(160.0f, pp_minf(420.0f, (float)screen_w * 0.35f));
        Str title = STR_INIT, sub = STR_INIT;
        ui_media_youtube_fit_text(str_view(&it->message), max_text_w - glyph_w, font_size, &title);
        ui_media_youtube_fit_text(str_view(&it->subtitle), max_text_w - glyph_w, small, &sub);
        const float text_w = pp_maxf(glyph_w + ui_measure_text(str_view(&title), font_size),
                                     glyph_w + ui_measure_text(str_view(&sub), small));
        const float box_w = pad + (pic_w > 0.0f ? pic_w + pad : 0.0f) + text_w + pad + 2.0f;
        const float x = (float)screen_w - box_w - 10;
        gfx_draw_rectangle((int)x, (int)y, (int)box_w, (int)box_h, pp_hl("FloatBg"));
        gfx_draw_rectangle_lines((int)x, (int)y, (int)box_w, (int)box_h, ui_notify_level_color(it->level));
        float tx = x + pad;
        if (pic_w > 0.0f) {
            const GfxRectangle src = {0, 0, (float)tex.width, (float)tex.height};
            const GfxRectangle dst = {tx, y + pad, pic_w, pic_h};
            const GfxColor white = GFX_WHITE_INIT;
            gfx_draw_texture_pro(tex, src, dst, (GfxVector2){0, 0}, 0.0f, white);
            tx += pic_w + pad;
        }
        const float ty = y + pad;
        ui_draw_text(str_view(&glyph), (GfxVector2){tx, ty}, font_size, ui_notify_level_color(it->level), false);
        ui_draw_text(str_view(&title), (GfxVector2){tx + glyph_w, ty}, font_size, pp_hl("Normal"), false);
        if (sub.len != 0)
            ui_draw_text(str_view(&sub), (GfxVector2){tx + glyph_w, ty + font_size + 4.0f}, small, pp_hl("MutedFg"), false);
        str_free(&glyph);
        str_free(&title);
        str_free(&sub);
        y += box_h + 6;
    }
}

// --- Completion popup ------------------------------------------------------

const char *ui_completion_kind_badge(StrView kind) {
    if (sv_eq_cstr(kind, "lsp")) return "lsp ";
    if (sv_eq_cstr(kind, "file")) return "file";
    if (sv_eq_cstr(kind, "snippet")) return "snip";
    if (sv_eq_cstr(kind, "buffer")) return "buf ";
    if (sv_eq_cstr(kind, "latex")) return "tex ";
    return "    ";
}

// `raw` cut into pieces of at most `max_chars` bytes, appended to `out`.
static void pp_cut(StrView raw, size_t max_chars, PpLines *out) {
    size_t pos = 0;
    while (pos < raw.len) {
        const size_t take = pp_minz(raw.len - pos, max_chars);
        array_push(out, pp_sub(raw, pos, take));
        pos += take;
    }
}

// The side panel with the selected LSP item's detail (a signature) and doc,
// to the right of the completion box or flipped to its left; plain
// wrapping, no markdown. Items that arrived without either fall back to the
// Lua resolve hook (completionItem/resolve), polled while drawn.
static void pp_completion_detail_panel(int box_x, int box_y, int box_w, StrView text, StrView kind, StrView detail_in,
                                       StrView doc_in) {
    if (!sv_eq_cstr(kind, "lsp")) return;
    EditorState *ed = g_ui_editor;
    Str resolved_detail = STR_INIT, resolved_doc = STR_INIT;
    StrView detail = detail_in, doc = doc_in;
    if (detail.len == 0 && doc.len == 0) {
        if (!editor_completion_resolve_info(ed, text, &resolved_detail, &resolved_doc)) {
            str_free(&resolved_detail);
            str_free(&resolved_doc);
            return;
        }
        detail = str_view(&resolved_detail);
        doc = str_view(&resolved_doc);
        if (detail.len == 0 && doc.len == 0) {
            str_free(&resolved_detail);
            str_free(&resolved_doc);
            return;
        }
    }
    const float font_size = g_font_size;
    const int line_h = (int)font_size + 4;
    const int panel_w = pp_mini(gfx_get_screen_width() / 2, 640);
    const int max_chars_per_line = pp_maxi(20, (int)((float)(panel_w - 20) / g_char_width));
    PpLines lines = {0}, raws = {0};
    int detail_line_count = 0;
    if (detail.len != 0) {
        pp_split_lines(detail, &raws);
        for (size_t r = 0; r < raws.len; r++) {
            if (raws.items[r].len == 0) array_push(&lines, raws.items[r]);  // the do-while's one empty piece
            else pp_cut(raws.items[r], (size_t)max_chars_per_line, &lines);
        }
        detail_line_count = (int)lines.len;
        if (doc.len != 0) array_push(&lines, sv_make("", 0));
    }
    raws.len = 0;
    pp_split_lines(doc, &raws);
    for (size_t r = 0; r < raws.len; r++) {
        if (raws.items[r].len == 0) {
            array_push(&lines, sv_make("", 0));
            continue;
        }
        pp_cut(raws.items[r], (size_t)max_chars_per_line, &lines);
    }
    const int max_rows = pp_mini((int)lines.len, 16);
    const int panel_h = max_rows * line_h + 12;
    int panel_x = box_x + box_w + 4;
    if (panel_x + panel_w > gfx_get_screen_width()) panel_x = box_x - panel_w - 4;
    if (panel_x >= 0) {  // else no room on either side: skip rather than overlap the completion box
        const int panel_y = pp_mini(box_y, gfx_get_screen_height() - panel_h);
        gfx_draw_rectangle(panel_x, panel_y, panel_w, panel_h, pp_hl("Picker"));
        gfx_draw_rectangle_lines(panel_x, panel_y, panel_w, panel_h, pp_hl("PickerBorder"));
        for (int i = 0; i < max_rows; i++) {
            const GfxColor c = (i < detail_line_count) ? pp_hl("PickerTitle") : pp_hl("Normal");
            pp_draw(lines.items[i], (GfxVector2){(float)(panel_x + 8), (float)(panel_y + 6 + i * line_h)}, font_size, c);
        }
    }
    array_free(&lines);
    array_free(&raws);
    str_free(&resolved_detail);
    str_free(&resolved_doc);
}

void ui_completion_popup_draw(float x, float y) {
    EditorState *ed = g_ui_editor;
    const size_t count = editor_completion_item_count(ed);
    if (count == 0) return;
    const float font_size = g_font_size;
    const int line_h = (int)font_size + 4;
    const float badge_w = gfx_measure_text_ex(g_font, "snip ", font_size, 0).x;
    float max_w = 60;
    for (size_t i = 0; i < count; i++)
        max_w = pp_maxf(max_w, gfx_measure_text_ex(g_font, editor_completion_item_text(ed, i), font_size, 0).x);
    const int box_w = (int)(badge_w + max_w) + 16;
    const int max_rows = pp_mini((int)count, 8);
    const int box_h = max_rows * line_h + 6;
    if (x + (float)box_w > (float)gfx_get_screen_width()) x = (float)(gfx_get_screen_width() - box_w);
    gfx_draw_rectangle((int)x, (int)y, box_w, box_h, pp_hl("Picker"));
    gfx_draw_rectangle_lines((int)x, (int)y, box_w, box_h, pp_hl("PickerBorder"));
    const int selected = ed->completion_selected_;
    const int start = pp_maxi(0, pp_mini(selected - max_rows + 1, (int)count - max_rows));
    Str text = STR_INIT, kind = STR_INIT, detail = STR_INIT, doc = STR_INIT;
    for (int i = start; i < (int)count && i < start + max_rows; i++) {
        const float ry = y + 3 + (float)((i - start) * line_h);
        if (i == selected) gfx_draw_rectangle((int)x + 1, (int)ry, box_w - 2, line_h, pp_hl("PickerSelected"));
        editor_completion_item(ed, (size_t)i, &text, &kind, &detail, &doc);
        gfx_draw_text_ex(g_font, ui_completion_kind_badge(str_view(&kind)), (GfxVector2){x + 6, ry}, font_size, 0,
                         pp_hl("Comment"));
        gfx_draw_text_ex(g_font, str_cstr(&text), (GfxVector2){x + 6 + badge_w, ry}, font_size, 0, pp_hl("Normal"));
    }
    // (An out-of-range selection indexed past the list in HEAD; it draws no panel.)
    if (selected >= 0 && (size_t)selected < count) {
        editor_completion_item(ed, (size_t)selected, &text, &kind, &detail, &doc);
        pp_completion_detail_panel((int)x, (int)y, box_w, str_view(&text), str_view(&kind), str_view(&detail),
                                   str_view(&doc));
    }
    str_free(&text);
    str_free(&kind);
    str_free(&detail);
    str_free(&doc);
}

// --- Hover popup -----------------------------------------------------------

// gfx_get_codepoint_next at byte `at` of `line`, reading it as the
// NUL-terminated std::string it was (the decoder looks up to four bytes
// ahead).
static int pp_codepoint_bytes(StrView line, size_t at) {
    int bytes = 0;
    if (at + 4 <= line.len) {
        gfx_get_codepoint_next(line.ptr + at, &bytes);
    } else {
        char buf[8] = {0};
        memcpy(buf, line.ptr + at, line.len - at);
        gfx_get_codepoint_next(buf, &bytes);
    }
    return bytes;
}

size_t ui_hover_byte_at_column(StrView line, int column, size_t start) {
    size_t byte = start;
    for (int col = 0; byte < line.len && col < column; col++) {
        const int bytes = pp_codepoint_bytes(line, byte);
        byte += (size_t)pp_maxi(1, bytes);
    }
    return pp_minz(byte, line.len);
}

// One hover row: `text` (bytes from `byte_offset` of raw row `row`) coloured
// by that row's spans.
static void pp_hover_line(StrView text, int row, int byte_offset, float x, float y) {
    EditorState *ed = g_ui_editor;
    size_t span_count = 0;
    const PickerHlSpan *spans = editor_hover_line_spans(ed, row, &span_count);
    const GfxColor normal = pp_hl("Normal");
    GfxColor *colors = text.len ? (GfxColor *)xmalloc(text.len * sizeof(GfxColor)) : NULL;
    for (size_t i = 0; i < text.len; i++) colors[i] = normal;
    for (size_t k = 0; k < span_count; k++) {
        const PickerHlSpan *s = &spans[k];
        if (s->bg) continue;
        const GfxColor c = ui_resolve_hl_group(str_view(&s->hl_group));
        const int cs = pp_maxi(0, s->col_start - byte_offset);
        const int ce = pp_mini((int)text.len, s->col_end - byte_offset);
        for (int i = cs; i < ce; i++) colors[i] = c;
    }
    ui_picker_draw_colored_run(text, colors, 0, text.len, x, y);
    free(colors);
}

// The focused hover (Mode::HoverFocus): one raw '\n'-split line per row so
// the rows line up with HoverFocusRow, a caret, a Visual-style selection
// and a key hint. A wider line is clipped, or (fixed width) panned to keep
// the caret visible.
static void pp_hover_focused(float x, float y, StrView title, StrView text) {
    EditorState *ed = g_ui_editor;
    const float font_size = g_font_size;
    const int line_h = (int)font_size + 4;
    const int screen_max_w = pp_maxi(20, gfx_get_screen_width() - 40);
    const bool fixed = ed->hover_width_ > 0;
    const int fixed_cols = fixed ? python_doc_columns(ed->hover_width_, gfx_get_screen_width(), g_char_width) : 0;
    const int max_chars_per_line =
        fixed ? fixed_cols : pp_maxi(20, (int)((float)(screen_max_w - 20) / g_char_width));
    const int title_h = title.len == 0 ? 0 : (int)ui_menu_font_size() + 6;
    const float hint_size = pp_maxf(10.0f, font_size - 4);
    const int hint_h = (int)hint_size + 8;
    const int row_cap = pp_mini(EDITOR_HOVER_FOCUS_VISIBLE_ROWS,
                                pp_maxi(1, (gfx_get_screen_height() - title_h - hint_h - 50) / pp_maxi(1, line_h)));
    editor_hover_set_visible_rows(ed, row_cap);
    PpLines lines = {0};
    pp_split_lines(text, &lines);
    const int total = (int)lines.len;
    const int cursor_row = pp_maxi(0, pp_mini(ed->hover_focus_row_, total - 1));
    const int cursor_col = ed->hover_focus_col_;
    const int scroll = pp_maxi(0, pp_mini(ed->hover_focus_scroll_, total - 1));
    const int visible = pp_maxi(1, pp_mini(total - scroll, row_cap));
    const bool selecting = ed->hover_focus_selecting_;
    const bool sel_linewise = ed->hover_focus_select_linewise_;
    int sel_r0 = ed->hover_focus_select_anchor_row_, sel_c0 = ed->hover_focus_select_anchor_col_;
    int sel_r1 = cursor_row, sel_c1 = cursor_col;
    if (selecting && (sel_r0 > sel_r1 || (sel_r0 == sel_r1 && sel_c0 > sel_c1))) {
        int t = sel_r0;
        sel_r0 = sel_r1;
        sel_r1 = t;
        t = sel_c0;
        sel_c0 = sel_c1;
        sel_c1 = t;
    }
    float max_w = title.len == 0 ? 0.0f : pp_measure(title, ui_menu_font_size());
    for (int i = 0; i < visible; i++) {
        const StrView line = lines.items[scroll + i];
        max_w = pp_maxf(max_w, pp_measure(pp_sub(line, 0, ui_hover_byte_at_column(line, max_chars_per_line, 0)), font_size));
    }
    const char *hint = "hjkl move  v/V select  y yank  Esc back, Esc Esc/q close";
    max_w = pp_maxf(max_w, gfx_measure_text_ex(g_font, hint, hint_size, 0).x);
    const int box_w = pp_mini(screen_max_w, fixed ? (int)ceilf((float)fixed_cols * g_char_width) + 20 : (int)max_w + 20);
    if (gfx_measure_text_ex(g_font, hint, hint_size, 0).x > (float)(box_w - 16)) hint = "hjkl move  v select  y yank  q close";
    const int box_h = title_h + visible * line_h + hint_h + 10;
    if (x + (float)box_w > (float)gfx_get_screen_width()) x = (float)(gfx_get_screen_width() - box_w);
    if (x < 0) x = 0;
    if (y + (float)box_h > (float)gfx_get_screen_height()) y = pp_maxf(0.0f, y - (float)box_h - (float)line_h);
    gfx_draw_rectangle((int)x, (int)y, box_w, box_h, pp_hl("Picker"));
    gfx_draw_rectangle_lines((int)x, (int)y, box_w, box_h, pp_hl("PickerBorder"));
    gfx_begin_scissor_mode((int)x + 1, (int)y + 1, box_w - 2, box_h - 2);
    float ty = y + 5;
    if (title.len != 0) {
        pp_draw(title, (GfxVector2){x + 8, ty}, ui_menu_font_size(), pp_hl("PickerTitle"));
        ty += (float)title_h;
    }
    for (int i = 0; i < visible; i++) {
        const int r = scroll + i;
        const StrView raw = lines.items[r];
        // Long code stays intact in the help buffer. Pan the focused row to
        // keep its caret visible, instead of changing an example's source.
        size_t start = 0;
        if (fixed && r == cursor_row) {
            int caret_column = 0;
            for (size_t b = 0; b < raw.len && b < (size_t)cursor_col; caret_column++) b = ui_hover_byte_at_column(raw, 1, b);
            start = ui_hover_byte_at_column(raw, pp_maxi(0, caret_column - max_chars_per_line + 1), 0);
        }
        const size_t end = ui_hover_byte_at_column(raw, max_chars_per_line, start);
        // A copy, so the decoder below sees it end where the std::string substr did.
        Str disp_s = str_from(pp_sub(raw, start, end - start));
        const StrView disp = str_view(&disp_s);
        const float ry = ty + (float)(i * line_h);
        if (selecting && r >= sel_r0 && r <= sel_r1) {
            int a = 0, b = (int)disp.len;
            if (!sel_linewise) {
                if (r == sel_r0) a = pp_clampi(sel_c0 - (int)start, 0, b);
                if (r == sel_r1) b = pp_clampi(sel_c1 + 1 - (int)start, 0, (int)disp.len);
            }
            if (b > a) {
                const float hx = x + 8 + pp_measure(pp_sub(disp, 0, (size_t)a), font_size);
                const float selected_w = pp_measure(pp_sub(disp, (size_t)a, (size_t)(b - a)), font_size);
                gfx_draw_rectangle((int)hx, (int)ry, (int)selected_w, line_h, gfx_fade(pp_hl("PickerSelected"), 0.6f));
            }
        }
        pp_hover_line(disp, r, (int)start, x + 8, ry);
        if (r == cursor_row) {
            const size_t caret = (size_t)pp_clampi(cursor_col - (int)start, 0, (int)disp.len);
            const float cx = x + 8 + pp_measure(pp_sub(disp, 0, caret), font_size);
            const GfxColor cursor_bg = pp_hl("Normal");
            gfx_draw_rectangle((int)cx, (int)ry, (int)g_char_width, line_h,
                               (GfxColor){cursor_bg.r, cursor_bg.g, cursor_bg.b, 180});
            if (caret < disp.len) {
                const StrView ch = pp_sub(disp, caret, ui_hover_byte_at_column(disp, 1, caret) - caret);
                pp_draw(ch, (GfxVector2){cx, ry}, font_size, pp_hl("NormalBg"));
            }
        }
        str_free(&disp_s);
    }
    gfx_draw_text_ex(g_font, hint, (GfxVector2){x + 8, ty + (float)(visible * line_h) + 4}, hint_size, 0, pp_hl("Comment"));
    gfx_end_scissor_mode();
    array_free(&lines);
}

// One display row of the passive hover: its text and where it came from
// (raw row, byte offset; row -1 for the "more" note).
typedef struct PpHoverRow {
    StrView text;
    int row, offset;
} PpHoverRow;
typedef ARRAY(PpHoverRow) PpHoverRows;

void ui_hover_popup_draw(float x, float y, float row_top, bool prefer_above) {
    EditorState *ed = g_ui_editor;
    if (!ed->hover_open_) return;
    if (ed->hover_width_ > 0 && ed->hover_reflow_ref_ != 0) {
        const int columns = python_doc_columns(ed->hover_width_, gfx_get_screen_width(), g_char_width);
        if (columns != ed->hover_formatted_width_) editor_hover_reflow(ed, columns);
    }
    StrView title, text;
    editor_hover_texts(ed, &title, &text);
    if (ed->mode_ == EDITOR_MODE_HOVER_FOCUS) {
        pp_hover_focused(x, y, title, text);
        return;
    }
    const float font_size = g_font_size;
    const int line_h = (int)font_size + 4;
    // A single unbroken paragraph (the common one-line LSP hover) is wrapped
    // to a comfortable reading width; content with real newlines is left
    // unwrapped up to the screen edge, so the box fits its widest line.
    const bool has_real_newlines = text.len != 0 && memchr(text.ptr, '\n', text.len) != NULL;
    const int screen_max_w = pp_maxi(20, gfx_get_screen_width() - 40);
    const bool fixed = ed->hover_width_ > 0;
    const int fixed_cols = fixed ? python_doc_columns(ed->hover_width_, gfx_get_screen_width(), g_char_width) : 0;
    const int max_box_w = fixed ? pp_mini(screen_max_w, (int)ceilf((float)fixed_cols * g_char_width) + 20)
                          : has_real_newlines ? screen_max_w
                                              : pp_mini(screen_max_w, 640);
    const int max_chars_per_line = pp_maxi(20, (int)((float)(max_box_w - 20) / g_char_width));
    PpLines raws = {0};
    PpHoverRows wrapped = {0};
    pp_split_lines(text, &raws);
    int raw_row = 0;
    for (size_t k = 0; k < raws.len; k++) {
        const StrView raw_line = raws.items[k];
        if (fixed || raw_line.len == 0) {
            array_push(&wrapped, ((PpHoverRow){raw_line, raw_row++, 0}));
            continue;
        }
        size_t pos = 0;
        while (pos < raw_line.len) {
            const size_t take = pp_minz(raw_line.len - pos, (size_t)max_chars_per_line);
            array_push(&wrapped, ((PpHoverRow){pp_sub(raw_line, pos, take), raw_row, (int)pos}));
            pos += take;
        }
        raw_row++;
    }
    // Up to 40 rows (fewer on a short window); a longer text ends with a row
    // saying how much is hidden and how to read the rest.
    const int fit_rows = pp_maxi(4, (gfx_get_screen_height() - 60) / pp_maxi(1, line_h) - 2);
    const int row_cap = pp_mini(40, fit_rows);
    Str more = STR_INIT;
    if ((int)wrapped.len > row_cap) {
        const int hidden = (int)wrapped.len - (row_cap - 1);
        wrapped.len = (size_t)(row_cap - 1);
        if (fixed) str_appendf(&more, "... %d more (K K to scroll)", hidden);
        else str_appendf(&more, "... %d more line%s (press K twice more to scroll)", hidden, hidden == 1 ? "" : "s");
        array_push(&wrapped, ((PpHoverRow){str_view(&more), -1, 0}));
    }
    const int max_rows = (int)wrapped.len;
    float max_w = title.len == 0 ? 0.0f : pp_measure(title, ui_menu_font_size());
    for (int i = 0; i < max_rows; i++) max_w = pp_maxf(max_w, pp_measure(wrapped.items[i].text, font_size));
    const int box_w = fixed ? max_box_w : pp_mini(max_box_w, (int)max_w + 20);
    const int title_h = title.len == 0 ? 0 : (int)ui_menu_font_size() + 6;
    const int box_h = title_h + max_rows * line_h + 10;
    if (x + (float)box_w > (float)gfx_get_screen_width()) x = (float)(gfx_get_screen_width() - box_w);
    if (x < 0) x = 0;
    // Below the cursor unless there is no room (then above, like the
    // command-line list); `prefer_above` (the parameter hint) reverses that
    // so the space below stays the completion list's.
    if (prefer_above && row_top - (float)box_h >= 0.0f) {
        y = row_top - (float)box_h;
    } else if (y + (float)box_h > (float)gfx_get_screen_height()) {
        y = pp_maxf(0.0f, y - (float)box_h - (float)line_h);
    }
    gfx_draw_rectangle((int)x, (int)y, box_w, box_h, pp_hl("Picker"));
    gfx_draw_rectangle_lines((int)x, (int)y, box_w, box_h, pp_hl("PickerBorder"));
    gfx_begin_scissor_mode((int)x + 1, (int)y + 1, box_w - 2, box_h - 2);
    float ty = y + 5;
    if (title.len != 0) {
        pp_draw(title, (GfxVector2){x + 8, ty}, ui_menu_font_size(), pp_hl("PickerTitle"));
        ty += (float)title_h;
    }
    for (int i = 0; i < max_rows; i++) {
        const PpHoverRow *w = &wrapped.items[i];
        pp_hover_line(w->text, w->row, w->offset, x + 8, ty + (float)(i * line_h));
    }
    gfx_end_scissor_mode();
    array_free(&raws);
    array_free(&wrapped);
    str_free(&more);
}

// --- Command-line completion popup -----------------------------------------

void ui_cmdline_completion_popup_draw(float x, float bottom_y) {
    EditorState *ed = g_ui_editor;
    const size_t count = editor_picker_items_count(ed, true);
    if (count == 0) return;
    const float font_size = g_font_size;
    const int line_h = (int)font_size + 4;
    Str display = STR_INIT, data = STR_INIT, key = STR_INIT;
    float max_w = 60;
    for (size_t i = 0; i < count; i++) {
        editor_picker_item(ed, true, i, &display, &data, &key);
        max_w = pp_maxf(max_w, gfx_measure_text_ex(g_font, str_cstr(&display), font_size, 0).x);
    }
    const int box_w = (int)max_w + 16;
    const int max_rows = pp_mini((int)count, 8);
    const int box_h = max_rows * line_h + 6;
    if (x + (float)box_w > (float)gfx_get_screen_width()) x = (float)(gfx_get_screen_width() - box_w);
    const float y = bottom_y - (float)box_h;
    gfx_draw_rectangle((int)x, (int)y, box_w, box_h, pp_hl("Picker"));
    gfx_draw_rectangle_lines((int)x, (int)y, box_w, box_h, pp_hl("PickerBorder"));
    const int selected = ed->cmdline_completion_selected_;
    const int start = pp_maxi(0, pp_mini(selected - max_rows + 1, (int)count - max_rows));
    for (int i = start; i < (int)count && i < start + max_rows; i++) {
        const float ry = y + 3 + (float)((i - start) * line_h);
        if (i == selected) gfx_draw_rectangle((int)x + 1, (int)ry, box_w - 2, line_h, pp_hl("PickerSelected"));
        editor_picker_item(ed, true, (size_t)i, &display, &data, &key);
        gfx_draw_text_ex(g_font, str_cstr(&display), (GfxVector2){x + 6, ry}, font_size, 0, pp_hl("Normal"));
    }
    str_free(&display);
    str_free(&data);
    str_free(&key);
}
