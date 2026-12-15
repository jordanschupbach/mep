// :terminal panes: the cell grid, the run-timer pill and mouse handling.
// See ui_terminal.h.

#include "ui_terminal.h"

#include <stdint.h>
#include <string.h>

#include "base/str.h"
#include "base/thread.h"
#include "editor_bridge.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "ui_click.h"
#include "ui_globals.h"
#include "ui_text.h"

// The colour math (Default -> the theme, Indexed -> the xterm palette and
// cube, Rgb -> itself) is editor_term_resolve_color's.
GfxColor ui_vterm_color(const VTermColor *c, bool is_fg) {
    const ThemeColor tc = editor_term_resolve_color(g_ui_editor, c, is_fg);
    const GfxColor out = {tc.r, tc.g, tc.b, tc.a};
    return out;
}

// Nerd Font icons and symbols route to their own fonts (see g_symbol_font's
// and g_emoji_font's comments); everything else is g_terminal_font.
const GfxFont *ui_terminal_cell_font(const char *ch) {
    int cp_size = 0;
    const int cp = gfx_get_codepoint_next(ch, &cp_size);
    if (ui_is_icon_codepoint(cp)) return &g_icon_font;
    if (ui_is_symbol_codepoint(cp)) return &g_symbol_font;
    if (ui_is_emoji_codepoint(cp)) return &g_emoji_font;
    return &g_terminal_font;
}

static GfxColor hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }

// The pill's click dismisses a finished total. The buffer id rides in the
// context pointer itself, which nobody owns.
static void terminal_run_timer_dismiss(void *ctx) {
    editor_term_timer_clear(editor_term_find(g_ui_editor, (int)(intptr_t)ctx));
}

// Live elapsed time while the command mep ran there is still going, the
// total once it has finished (it stays until the next run; clicking the
// pill dismisses it). DrawPane puts it in the pane's header beside the
// controls, or in the grid's top-right corner when the pane bar is hidden.
void ui_draw_terminal_run_timer(int buffer_id, float right, float top, float band_h, float min_x) {
    bool running = false;
    Str time_text;
    str_init(&time_text);
    editor_term_timer_text(editor_term_find(g_ui_editor, buffer_id), (double)time_monotonic_ns() / 1e9, &time_text,
                           &running);
    if (time_text.len == 0) {
        str_free(&time_text);
        return;
    }
    const float font_size = ui_menu_font_size();
    Str text;
    str_init(&text);
    str_push_codepoint(&text, running ? 0xf017u : 0xf00cu);
    str_append_cstr(&text, "  ");
    str_append(&text, str_view(&time_text));
    str_free(&time_text);
    const float pill_w = ui_measure_text(str_view(&text), font_size) + 14.0f;
    const float tall = band_h - 2.0f, natural = font_size + 6.0f;
    const float pill_h = natural < tall ? natural : tall;  // std::min(band_h - 2, font_size + 6)
    const GfxRectangle pill = {right - pill_w, top + (band_h - pill_h) / 2.0f, pill_w, pill_h};
    if (pill.x < min_x) {  // a pane too narrow to hold it
        str_free(&text);
        return;
    }
    gfx_draw_rectangle_rounded(pill, 0.3f, 4, hl(running ? "PomodoroWork" : "PomodoroIdle"));
    const GfxVector2 at = {pill.x + 7.0f, pill.y + (pill_h - font_size) / 2.0f};
    ui_draw_text(str_view(&text), at, font_size, hl("StatusLineFg"), false);
    str_free(&text);
    const UiAction clear = {terminal_run_timer_dismiss, (void *)(intptr_t)buffer_id, NULL, NULL};
    ui_click_register_on_top(pill, clear);
}

static void draw_cell_rect(float cx, float ry, float cell_w, float lh, GfxColor color) {
    gfx_draw_rectangle((int)cx, (int)ry, (int)cell_w + 1, (int)lh, color);
}

// Rows of the combined scrollback + live screen, offset by
// sess->scroll_offset: per-cell background, glyph, bold, underline, the
// selection, and the cursor when at the live position. `w` only sized
// cells in the C++ original and is unused.
void ui_draw_terminal_grid(const EditorTerminalSession *sess, float x, float y, float w, float h) {
    (void)w;
    const Vt *term = sess->vterm;
    if (!term) return;
    const int rows = vt_rows(term), cols = vt_cols(term);
    const float cw = g_char_width, lh = (float)ui_line_height();

    const int sb_lines = vt_scrollback_lines(term);
    const bool has_sel = sess->sel_active;
    int sel_r0 = sess->sel_anchor_row, sel_c0 = sess->sel_anchor_col;
    int sel_r1 = sess->sel_head_row, sel_c1 = sess->sel_head_col;
    if (sel_r0 > sel_r1 || (sel_r0 == sel_r1 && sel_c0 > sel_c1)) {
        int t = sel_r0;
        sel_r0 = sel_r1;
        sel_r1 = t;
        t = sel_c0;
        sel_c0 = sel_c1;
        sel_c1 = t;
    }
    const GfxColor sel_bg = hl("Visual");
    for (int r = 0; r < rows; r++) {
        const float ry = y + (float)r * lh;
        if (ry + lh < y || ry > y + h) continue;
        const int combined_index = sb_lines - sess->scroll_offset + r;
        for (int c = 0; c < cols; c++) {
            const VTermCell *cell;
            // VTermCell's defaults: a blank, default-coloured, one-column cell.
            VTermCell blank_fallback;
            memset(&blank_fallback, 0, sizeof blank_fallback);
            blank_fallback.ch[0] = ' ';
            blank_fallback.width = 1;
            if (combined_index < 0) {
                cell = &blank_fallback;
            } else if (combined_index < sb_lines) {
                cell = vt_scrollback_at(term, combined_index, c);
            } else {
                cell = vt_at(term, combined_index - sb_lines, c);
            }
            if (cell->width == 0) continue;
            const float cell_w = cell->width == 2 ? cw * 2 : cw;
            const float cx = x + (float)c * cw;
            const VTermColor *fg_c = cell->reverse ? &cell->bg : &cell->fg;
            const VTermColor *bg_c = cell->reverse ? &cell->fg : &cell->bg;
            const GfxColor bg = ui_vterm_color(bg_c, false);
            GfxColor fg = ui_vterm_color(fg_c, true);
            if (cell->faint) {
                const GfxColor dim = {(unsigned char)(fg.r / 2), (unsigned char)(fg.g / 2), (unsigned char)(fg.b / 2), fg.a};
                fg = dim;
            }
            const bool selected = has_sel && (combined_index > sel_r0 || (combined_index == sel_r0 && c >= sel_c0)) &&
                                  (combined_index < sel_r1 || (combined_index == sel_r1 && c <= sel_c1));
            if (selected) {
                draw_cell_rect(cx, ry, cell_w, lh, sel_bg);
            } else if (!sess->ignore_ansi_backgrounds && (bg_c->kind != VTERM_COLOR_DEFAULT || cell->reverse)) {
                draw_cell_rect(cx, ry, cell_w, lh, bg);
            }
            if (strcmp(cell->ch, " ") != 0 && cell->ch[0]) {
                const GfxFont *cell_font = ui_terminal_cell_font(cell->ch);
                const GfxVector2 at = {cx, ry};
                gfx_draw_text_ex(*cell_font, cell->ch, at, g_font_size, 0, fg);
                if (cell->bold) {
                    const GfxVector2 at1 = {cx + 1, ry};
                    gfx_draw_text_ex(*cell_font, cell->ch, at1, g_font_size, 0, fg);
                }
            }
            if (cell->underline) gfx_draw_rectangle((int)cx, (int)(ry + lh - 2), (int)cell_w, 1, fg);
        }
    }

    if (sess->scroll_offset == 0 && vt_cursor_visible(term) && !sess->exited) {
        const float cx = x + (float)vt_cursor_col(term) * cw;
        const float cy = y + (float)vt_cursor_row(term) * lh;
        const VTermCell *under = vt_at(term, vt_cursor_row(term), vt_cursor_col(term));
        const float cursor_w = under->width == 2 ? cw * 2 : cw;
        const GfxColor cursor_bg = hl("Normal");
        const GfxColor cursor = {cursor_bg.r, cursor_bg.g, cursor_bg.b, 180};
        gfx_draw_rectangle((int)cx, (int)cy, (int)cursor_w, (int)lh, cursor);
        if (strcmp(under->ch, " ") != 0 && under->ch[0]) {
            const GfxVector2 at = {cx, cy};
            gfx_draw_text_ex(*ui_terminal_cell_font(under->ch), under->ch, at, g_font_size, 0, hl("NormalBg"));
        }
    }
}

// std::clamp(v, lo, hi), comparison order kept.
static int clamp_int(int v, int lo, int hi) { return v < lo ? lo : hi < v ? hi : v; }

static bool point_in_rect(GfxVector2 p, GfxRectangle r) {
    return p.x >= r.x && p.x < r.x + r.width && p.y >= r.y && p.y < r.y + r.height;
}

static EditorTerminalSession *terminal(int buffer_id) { return editor_term_find(g_ui_editor, buffer_id); }

static void send_mouse_at(int buffer_id, int button, int col, int row, bool pressed, bool motion) {
    const EditorTerminalSession *sess = terminal(buffer_id);
    if (sess && !sess->exited) editor_term_send_mouse(sess, button, col, row, pressed, motion);
}

void ui_update_terminal_mouse(void) {
    static bool forwarding = false;  // a press was forwarded to the child; awaiting drag/release
    static int forward_button = 0;
    static int last_fwd_col = -1, last_fwd_row = -1;
    static bool selecting = false;  // a local text-selection drag is in progress

    const TerminalGridCapture *g = &g_terminal_grid;
    if (g_ui_editor->mode_ != EDITOR_MODE_TERMINAL || g->buffer_id < 0 || !g->is_active || g->cell_w <= 0 ||
        g->cell_h <= 0) {
        forwarding = false;
        selecting = false;
        return;
    }

    const GfxVector2 m = gfx_get_mouse_position();
    const GfxRectangle grid = {g->grid_x, g->grid_y, g->cell_w * (float)g->cols, g->cell_h * (float)g->rows};
    const bool in_grid = point_in_rect(m, grid);
    const int col = clamp_int((int)((m.x - g->grid_x) / g->cell_w), 0, g->cols - 1);
    const int row = clamp_int((int)((m.y - g->grid_y) / g->cell_h), 0, g->rows - 1);

    if (forwarding) {
        const bool down = (forward_button == 0 && gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) ||
                          (forward_button == 1 && gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_MIDDLE)) ||
                          (forward_button == 2 && gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_RIGHT));
        if (down) {
            const VtMouseTracking tracking = editor_term_mouse_tracking(terminal(g->buffer_id));
            const bool any_motion = tracking == VT_MOUSE_BUTTON_EVENT || tracking == VT_MOUSE_ANY_MOTION;
            if (any_motion && (col != last_fwd_col || row != last_fwd_row)) {
                send_mouse_at(g->buffer_id, forward_button, col, row, true, true);
                last_fwd_col = col;
                last_fwd_row = row;
            }
        } else {
            send_mouse_at(g->buffer_id, forward_button, col, row, false, false);
            forwarding = false;
        }
        return;
    }
    if (selecting) {
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
            EditorTerminalSession *sess = terminal(g->buffer_id);
            if (sess) editor_term_selection_drag(sess, col, row);
        } else {
            // Copies a non-empty selection into the unnamed register.
            editor_term_selection_release_by_id(g_ui_editor, g->buffer_id);
            selecting = false;
        }
        return;
    }

    const bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
    const bool forward = editor_term_mouse_tracking(terminal(g->buffer_id)) != VT_MOUSE_OFF && !shift;

    if (forward) {
        int btn = -1;
        if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT))
            btn = 0;
        else if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE))
            btn = 1;
        else if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT))
            btn = 2;
        if (btn >= 0 && in_grid) {
            EditorTerminalSession *sess = terminal(g->buffer_id);
            if (sess) sess->scroll_offset = 0;  // snap to the live tail
            send_mouse_at(g->buffer_id, btn, col, row, true, false);
            forwarding = true;
            forward_button = btn;
            last_fwd_col = col;
            last_fwd_row = row;
        }
        return;
    }

    if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_MIDDLE) && in_grid) {
        editor_term_paste_by_id(g_ui_editor, g->buffer_id);
        return;
    }
    if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT) && in_grid) {
        EditorTerminalSession *sess = terminal(g->buffer_id);
        if (sess) editor_term_selection_press(sess, col, row);
        selecting = true;
    }
}
