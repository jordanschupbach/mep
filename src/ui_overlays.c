// Modal overlays. See ui_overlays.h.

#include "ui_overlays.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/mem.h"
#include "base/str.h"
#include "editor_bridge.h"
#include "editor_org.h"
#include "editor_state.h"
#include "editor_theme.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "gfx/vecmath.h"
#include "org_doc.h"
#include "ui_geometry.h"
#include "ui_globals.h"
#include "ui_pdf.h"
#include "ui_text.h"

UiFloatFrame ui_float_frame(int w, int h, StrView title, int top_y, bool dim_background) {
    const int screen_w = gfx_get_screen_width();
    const int screen_h = gfx_get_screen_height();
    if (dim_background) gfx_draw_rectangle(0, 0, screen_w, screen_h, ui_resolve_hl_group(sv_from_cstr("Overlay")));
    const int box_x = (screen_w - w) / 2;
    const int box_y = top_y >= 0 ? top_y : (screen_h - h) / 2;
    gfx_draw_rectangle(box_x, box_y, w, h, ui_resolve_hl_group(sv_from_cstr("FloatBg")));
    gfx_draw_rectangle_lines(box_x, box_y, w, h, ui_resolve_hl_group(sv_from_cstr("FloatBorder")));
    float content_y = (float)(box_y + 10);
    const float title_size = ui_menu_font_size();
    if (title.len > 0) {
        gfx_draw_text_ex(g_font, title.ptr, (GfxVector2){(float)(box_x + 14), content_y}, title_size, 0,
                         ui_resolve_hl_group(sv_from_cstr("PickerTitle")));
        content_y += title_size + 8;
    }
    const UiFloatFrame f = {box_x, box_y, w, h, (float)(box_x + 14), content_y};
    return f;
}

static GfxColor ov_hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }
// std::max / std::min with their operand order (the first argument wins a tie).
static int ov_maxi(int a, int b) { return (a < b) ? b : a; }
static int ov_mini(int a, int b) { return (b < a) ? b : a; }
static float ov_maxf(float a, float b) { return (a < b) ? b : a; }

// `v` measured / drawn as the C string the std::string's c_str() was (up to
// its first NUL).
static float ov_measure(StrView v, float size) {
    Str s = str_from(v);
    const float w = gfx_measure_text_ex(g_font, str_cstr(&s), size, 0).x;
    str_free(&s);
    return w;
}
static void ov_draw(StrView v, GfxVector2 pos, float size, GfxColor tint) {
    Str s = str_from(v);
    gfx_draw_text_ex(g_font, str_cstr(&s), pos, size, 0, tint);
    str_free(&s);
}

// SplitLines: `text` cut at every '\n' (always at least one line, the last
// one after the final newline, possibly empty).
typedef ARRAY(StrView) OvLines;
static void ov_split_lines(StrView text, OvLines *out) {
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

void ui_prompt_overlay_draw(void) {
    EditorState *ed = g_ui_editor;
    // 560 wide unless the title needs more (mep.termsend_configure's
    // "terminals here: ..." list), up to the same screen margin every float
    // keeps.
    const StrView title = editor_prompt_title(ed);
    const float title_w = ov_measure(title, ui_menu_font_size());
    int box_w = ov_maxi(560, (int)title_w + 40);
    box_w = ov_mini(gfx_get_screen_width() - 80, box_w);
    Str title_z = str_from(title);
    const UiFloatFrame f = ui_float_frame(box_w, (int)g_font_size + 60, str_view(&title_z), -1, true);
    str_free(&title_z);
    const StrView real = editor_prompt_input(ed);
    // Masked prompts (mep.ui_input's opts.masked/opts.password) render one
    // '*' per byte; the real text is untouched.
    Str line = STR_INIT;
    if (ed->prompt_masked_) {
        for (size_t i = 0; i < real.len; i++) str_push(&line, '*');
    } else {
        str_set(&line, real);
    }
    gfx_draw_text_ex(g_font, str_cstr(&line), (GfxVector2){f.content_x, f.content_y}, g_font_size, 0, ov_hl("Normal"));
    // The caret at the insertion cursor (one '*' per byte keeps it aligned
    // with the real byte cursor when masked).
    const size_t caret = ed->prompt_cursor_ < line.len ? ed->prompt_cursor_ : line.len;
    const float cx = f.content_x + ov_measure(sv_make(str_cstr(&line), caret), g_font_size);
    gfx_draw_rectangle((int)cx, (int)f.content_y, 2, (int)g_font_size, ov_hl("Normal"));
    str_free(&line);
}

void ui_confirm_overlay_draw(void) {
    EditorState *ed = g_ui_editor;
    const StrView msg_view = editor_confirm_message(ed);
    Str msg = str_from(msg_view);
    const bool danger = ed->confirm_danger_;
    // Danger confirms (irreversible deletes) gain a red "WARNING" header.
    // ASCII only: the embedded fonts lack U+26A0 and U+2014.
    const char *header = "!! WARNING - THIS CANNOT BE UNDONE !!";
    const float header_size = ui_menu_font_size();
    float content_w = gfx_measure_text_ex(g_font, str_cstr(&msg), g_font_size, 0).x;
    if (danger) content_w = ov_maxf(content_w, gfx_measure_text_ex(g_font, header, header_size, 0).x);
    int box_w = ov_mini(gfx_get_screen_width() - 80, (int)content_w + 60);
    box_w = ov_maxi(box_w, 260);
    const int header_h = danger ? (int)header_size + 12 : 0;
    const UiFloatFrame f = ui_float_frame(box_w, (int)g_font_size * 2 + 50 + header_h, sv_make("", 0), -1, true);
    float y = f.content_y;
    if (danger) {
        // A doubled red border over the default one.
        gfx_draw_rectangle_lines(f.box_x, f.box_y, f.box_w, f.box_h, ov_hl("Error"));
        gfx_draw_rectangle_lines(f.box_x + 1, f.box_y + 1, f.box_w - 2, f.box_h - 2, ov_hl("Error"));
        gfx_draw_text_ex(g_font, header, (GfxVector2){f.content_x, y}, header_size, 0, ov_hl("Error"));
        y += header_size + 12;
    }
    gfx_draw_text_ex(g_font, str_cstr(&msg), (GfxVector2){f.content_x, y}, g_font_size, 0, ov_hl(danger ? "Error" : "Normal"));
    const char *hint = ed->confirm_default_yes_ ? "[y]es / [n]o (Enter = yes, Esc = no)" : "[y]es / [n]o (Enter = no, Esc = no)";
    const float hint_size = ui_menu_font_size();
    gfx_draw_text_ex(g_font, hint, (GfxVector2){f.content_x, y + g_font_size + 10}, hint_size, 0, ov_hl("Comment"));
    str_free(&msg);
}

void ui_select_overlay_draw(void) {
    EditorState *ed = g_ui_editor;
    const size_t nitems = editor_select_item_count(ed);
    const float font_size = g_font_size;
    const int line_h = (int)font_size + 6;
    // An item may carry embedded '\n's (mep.ui_select's contract): each is
    // another *row* of the same item, so the list is laid out in rows while
    // selection stays per item.
    OvLines lines = ARRAY_INIT;
    size_t *first_line = xmalloc((nitems + 1) * sizeof *first_line);  // item i's rows: [first_line[i], first_line[i+1])
    const StrView title = editor_select_title(ed);
    float max_w = ov_measure(title, ui_menu_font_size());
    for (size_t i = 0; i < nitems; i++) {
        first_line[i] = lines.len;
        ov_split_lines(editor_select_item(ed, i), &lines);
        for (size_t j = first_line[i]; j < lines.len; j++) max_w = ov_maxf(max_w, ov_measure(lines.items[j], font_size));
    }
    first_line[nitems] = lines.len;
    const int total_rows = (int)lines.len;
    const int box_w = ov_mini(gfx_get_screen_width() - 80, (int)max_w + 60);
    // The frame draws its title inside the box, so the title's row comes
    // out of the height budget too.
    const int title_h = title.len == 0 ? 0 : (int)ui_menu_font_size() + 8;
    const int max_rows = ov_maxi(1, (gfx_get_screen_height() - 80 - 60 - title_h) / line_h);
    const int visible_rows = ov_mini(total_rows, max_rows);
    const int box_h = visible_rows * line_h + 60 + title_h;
    Str title_z = str_from(title);
    const UiFloatFrame f = ui_float_frame(box_w, box_h, str_view(&title_z), -1, true);
    str_free(&title_z);
    const int sel = ed->select_index_;
    // Where the highlighted item starts, and the first row drawn so that
    // item is on screen -- recomputed from `sel` every frame.
    int sel_row = 0;
    for (int i = 0; i < sel && i < (int)nitems; i++) sel_row += (int)(first_line[i + 1] - first_line[i]);
    const int sel_h = sel >= 0 && sel < (int)nitems ? (int)(first_line[sel + 1] - first_line[sel]) : 1;
    int first_row = 0;
    if (sel_row + sel_h > visible_rows) first_row = sel_row + sel_h - visible_rows;
    if (first_row > sel_row) first_row = sel_row;
    int row = 0;
    for (size_t i = 0; i < nitems; i++) {
        const int nrows = (int)(first_line[i + 1] - first_line[i]);
        if ((int)i == sel) {
            const int top = ov_maxi(row, first_row);
            const int bottom = ov_mini(row + nrows, first_row + visible_rows);
            if (bottom > top) {
                const float y = f.content_y + (float)(top - first_row) * (float)line_h;
                gfx_draw_rectangle(f.box_x + 6, (int)y - 1, f.box_w - 12, (bottom - top) * line_h, ov_hl("PickerSelected"));
            }
        }
        for (size_t j = first_line[i]; j < first_line[i + 1]; j++, row++) {
            if (row < first_row || row >= first_row + visible_rows) continue;
            const float y = f.content_y + (float)(row - first_row) * (float)line_h;
            ov_draw(lines.items[j], (GfxVector2){f.content_x, y}, font_size, ov_hl("Normal"));
        }
    }
    free(first_line);
    array_free(&lines);
}

// The docked panels' bottom margin: just above the status/command bars
// (zen mode hides the status bar but keeps the command line).
static int ov_docked_bottom_margin(const EditorState *ed) {
    const int line_height = ui_line_height();
    const int command_bar_height = line_height;
    const int status_bar_height = ed->zen_mode_ || !ed->status_bar_visible_ ? 0 : line_height;
    return command_bar_height + status_bar_height + 8;
}

void ui_whichkey_overlay_draw(void) {
    EditorState *ed = g_ui_editor;
    StrList keys = STRLIST_INIT, labels = STRLIST_INIT, icons = STRLIST_INIT, icon_hls = STRLIST_INIT;
    editor_whichkey_entries(ed, &keys, &labels, &icons, &icon_hls);
    const size_t n = keys.len;
    const float font_size = g_font_size;
    const int line_h = (int)font_size + 6;

    const int screen_w = gfx_get_screen_width();
    const int screen_h = gfx_get_screen_height();
    const int margin_x = 40;
    const int box_w = ov_maxi(screen_w - margin_x * 2, 200);

    // "<Space>" is a non-empty literal prefix, so the title is never empty.
    Str title = STR_INIT;
    editor_whichkey_title(ed, &title);
    const float title_size = ui_menu_font_size();
    const int title_h = (int)title_size + 8;

    // Flow entries into as many columns as fit (which-key.nvim's grid).
    int item_w = 0;
    Str line = STR_INIT;
    for (size_t i = 0; i < n; i++) {
        str_clear(&line);
        if (icons.items[i].len != 0) {
            str_append(&line, str_view(&icons.items[i]));
            str_push(&line, ' ');
        }
        str_append(&line, str_view(&keys.items[i]));
        str_append_cstr(&line, "  ");
        str_append(&line, str_view(&labels.items[i]));
        item_w = ov_maxi(item_w, (int)ui_measure_text(str_view(&line), font_size));
    }
    str_free(&line);
    item_w += 28;
    const int content_w = box_w - 28;
    const int columns = ov_maxi(1, item_w > 0 ? content_w / item_w : 1);
    const int rows = n == 0 ? 1 : ((int)n + columns - 1) / columns;
    int box_h = ov_mini(screen_h - 80, rows * line_h + title_h + 20);
    box_h = ov_maxi(box_h, line_h + 20 + title_h);

    const int bottom_margin = ov_docked_bottom_margin(ed);
    gfx_draw_rectangle(0, 0, screen_w, screen_h, ov_hl("Overlay"));
    const int box_x = (screen_w - box_w) / 2;
    const int box_y = screen_h - bottom_margin - box_h;
    gfx_draw_rectangle(box_x, box_y, box_w, box_h, ov_hl("FloatBg"));
    gfx_draw_rectangle_lines(box_x, box_y, box_w, box_h, ov_hl("FloatBorder"));

    const float content_x = (float)(box_x + 14);
    float content_y = (float)(box_y + 10);
    gfx_draw_text_ex(g_font, str_cstr(&title), (GfxVector2){content_x, content_y}, title_size, 0, ov_hl("PickerTitle"));
    content_y += title_size + 8;
    for (size_t i = 0; i < n; i++) {
        const int col = (int)i % columns;
        const int row = (int)i / columns;
        float x = content_x + (float)col * (float)item_w;
        const float y = content_y + (float)row * (float)line_h;
        if (icons.items[i].len != 0) {
            const GfxColor tint = icon_hls.items[i].len == 0 ? ov_hl("Accent") : ui_resolve_hl_group(str_view(&icon_hls.items[i]));
            ui_draw_text(str_view(&icons.items[i]), (GfxVector2){x, y}, font_size, tint, false);
            x += ui_measure_text(str_view(&icons.items[i]), font_size) + 6.0f;
        }
        ui_draw_text(str_view(&keys.items[i]), (GfxVector2){x, y}, font_size, ov_hl("PickerTitle"), false);
        x += ui_measure_text(str_view(&keys.items[i]), font_size) + 16.0f;
        ui_draw_text(str_view(&labels.items[i]), (GfxVector2){x, y}, font_size, ov_hl("Normal"), false);
    }
    str_free(&title);
    strlist_free(&keys);
    strlist_free(&labels);
    strlist_free(&icons);
    strlist_free(&icon_hls);
}

typedef struct OvFoldHint {
    const char *key;
    const char *label;
} OvFoldHint;

void ui_fold_prefix_overlay_draw(void) {
    EditorState *ed = g_ui_editor;
    // Normal mode's z surface, in the order they're worth learning. Labels
    // stay under ~14 characters: the widest entry sizes every column.
    static const OvFoldHint kNormalHints[] = {
        {"za", "toggle"},         {"zA", "toggle all"},     {"zo", "open a level"},
        {"zO", "open all here"},  {"zc", "close a level"},  {"zC", "close all here"},
        {"zv", "reveal cursor"},  {"zR", "open every"},     {"zM", "close every"},
        {"zr", "level less"},     {"zm", "level more"},     {"zF", "fold N lines"},
        {"zd", "delete"},         {"zD", "delete all here"},{"zE", "delete every"},
        {"zj", "next fold"},      {"zk", "prev fold"},      {"zi", "folding off/on"},
        {"zx", "rebuild folds"},  {"zz", "view: center"},   {"zt", "view: top"},
        {"zb", "view: bottom"},
    };
    // Visual mode resolves the prefix through its own dispatch, which only
    // implements zf.
    static const OvFoldHint kVisualHints[] = {
        {"zf", "fold the selection"},
    };
    const bool visual = ed->mode_ == EDITOR_MODE_VISUAL || ed->mode_ == EDITOR_MODE_VISUAL_LINE || ed->mode_ == EDITOR_MODE_VISUAL_BLOCK;
    const OvFoldHint *hints = visual ? kVisualHints : kNormalHints;
    const size_t hint_count = visual ? sizeof kVisualHints / sizeof kVisualHints[0] : sizeof kNormalHints / sizeof kNormalHints[0];

    // The menu font: smaller text flows into four columns and keeps the
    // panel to a few rows.
    const float font_size = ui_menu_font_size();
    const int line_h = (int)font_size + 6;
    const int screen_w = gfx_get_screen_width();
    const int screen_h = gfx_get_screen_height();
    const int margin_x = 40;
    const int box_w = ov_maxi(screen_w - margin_x * 2, 200);

    const char *title = visual ? "z  (Visual)  folds" : "z  folds";
    const float title_size = ui_menu_font_size();
    const int title_h = (int)title_size + 8;

    int item_w = 0;
    Str line = STR_INIT;
    for (size_t i = 0; i < hint_count; i++) {
        str_clear(&line);
        str_append_cstr(&line, hints[i].key);
        str_append_cstr(&line, "  ");
        str_append_cstr(&line, hints[i].label);
        item_w = ov_maxi(item_w, (int)ui_measure_text(str_view(&line), font_size));
    }
    str_free(&line);
    item_w += 18;
    const int content_w = box_w - 28;
    const int columns = ov_maxi(1, item_w > 0 ? content_w / item_w : 1);
    const int rows = ((int)hint_count + columns - 1) / columns;
    const int box_h = ov_mini(screen_h - 80, rows * line_h + title_h + 20);

    const int bottom_margin = ov_docked_bottom_margin(ed);
    const int box_x = (screen_w - box_w) / 2;
    const int box_y = screen_h - bottom_margin - box_h;
    gfx_draw_rectangle(box_x, box_y, box_w, box_h, ov_hl("FloatBg"));
    gfx_draw_rectangle_lines(box_x, box_y, box_w, box_h, ov_hl("FloatBorder"));
    // The same accent rule a folded row wears.
    gfx_draw_rectangle(box_x, box_y, UI_FOLD_PANEL_EDGE_WIDTH, box_h, ov_hl("FoldedEdge"));

    const float content_x = (float)(box_x + 14);
    float content_y = (float)(box_y + 10);
    gfx_draw_text_ex(g_font, title, (GfxVector2){content_x, content_y}, title_size, 0, ov_hl("PickerTitle"));
    content_y += title_size + 8;
    for (size_t i = 0; i < hint_count; i++) {
        const int col = (int)i % columns;
        const int row = (int)i / columns;
        float ix = content_x + (float)col * (float)item_w;
        const float iy = content_y + (float)row * (float)line_h;
        ui_draw_text(sv_from_cstr(hints[i].key), (GfxVector2){ix, iy}, font_size, ov_hl("FoldedEdge"), false);
        ix += ui_measure_text(sv_from_cstr(hints[i].key), font_size) + 16.0f;
        ui_draw_text(sv_from_cstr(hints[i].label), (GfxVector2){ix, iy}, font_size, ov_hl("Normal"), false);
    }
}

static Str g_help_overlay_text;

void ui_show_overlay(StrView text) {
    str_set(&g_help_overlay_text, text);
    g_show_help_overlay = true;
}

void ui_help_overlay_draw(void) {
    const int screen_w = gfx_get_screen_width();
    const int screen_h = gfx_get_screen_height();
    gfx_draw_rectangle(0, 0, screen_w, screen_h, ov_hl("Overlay"));

    OvLines lines = ARRAY_INIT;
    ov_split_lines(str_view(&g_help_overlay_text), &lines);
    const float font_size = g_font_size;
    const int line_h = (int)font_size + 6;

    float max_w = 0;
    for (size_t i = 0; i < lines.len; i++) max_w = ov_maxf(max_w, ov_measure(lines.items[i], font_size));

    const int box_w = ov_mini(screen_w - 40, (int)max_w + 40);
    const int box_h = ov_mini(screen_h - 40, (int)lines.len * line_h + 50);
    const int box_x = (screen_w - box_w) / 2;
    const int box_y = (screen_h - box_h) / 2;

    gfx_draw_rectangle(box_x, box_y, box_w, box_h, ov_hl("FloatBg"));
    gfx_draw_rectangle_lines(box_x, box_y, box_w, box_h, ov_hl("FloatBorder"));

    for (size_t i = 0; i < lines.len; i++) {
        const float y = (float)(box_y + 16) + (float)i * (float)line_h;
        ov_draw(lines.items[i], (GfxVector2){(float)(box_x + 18), y}, font_size, ov_hl("Normal"));
    }
    array_free(&lines);

    const char *hint = "Press Escape or click to close";
    const float hint_size = ui_menu_font_size();
    const float hint_w = gfx_measure_text_ex(g_font, hint, hint_size, 0).x;
    gfx_draw_text_ex(g_font, hint, (GfxVector2){(float)(box_x + box_w) - hint_w - 14, (float)(box_y + box_h) - hint_size - 10.0f},
                     hint_size, 0, ov_hl("Comment"));
}

// --- Org block settings popup (Mode::OrgBlockSettings) -------------------
//
// One row per header argument the focused block can take, each drawn as
// the kind of input it actually is: a dropdown, a number, a text field or
// a bare `-n`-style switch. The rows come from EditorState::
// org_settings_rows_ (editor_org.h) -- copied at the start of the frame, as
// Editor::OrgSettingsRows did, so a click that reloads them mid-draw does
// not pull them out from under the loop; all this does is draw them and
// let the mouse pick one.

static bool ov_point_in_rect(GfxVector2 p, GfxRectangle r) {
    return p.x >= r.x && p.x < r.x + r.width && p.y >= r.y && p.y < r.y + r.height;
}
static float ov_minf(float a, float b) { return (b < a) ? b : a; }
// v.substr(start, len) for an in-range `start` (no arithmetic on a NULL view).
static StrView ov_sub(StrView v, size_t start, size_t len) { return len == 0 ? sv_make("", 0) : sv_make(v.ptr + start, len); }

typedef ARRAY(EditorSettingRow) OvSettingRows;

static void ov_setting_rows_copy(OvSettingRows *out, const EditorSettingRowList *rows) {
    array_reserve(out, rows->len);
    for (size_t i = 0; i < rows->len; i++) {
        EditorSettingRow row;
        org_header_arg_spec_copy(&row.spec, &rows->items[i].spec);
        row.value = str_from(str_view(&rows->items[i].value));
        row.row = rows->items[i].row;
        array_push(out, row);
    }
}
static void ov_setting_rows_free(OvSettingRows *rows) {
    for (size_t i = 0; i < rows->len; i++) {
        org_header_arg_spec_free(&rows->items[i].spec);
        str_free(&rows->items[i].value);
    }
    array_free(rows);
}

// How one settings row's value shows: a placeholder for an option the
// block doesn't set, and a choice's display label rather than its value
// (`Claude Opus 5`, not `claude-opus-5`) when it has one.
static StrView ov_setting_value_text(const OrgDocHeaderArgSpec *spec, StrView value) {
    if (spec->kind == ORG_HEADER_ARG_SWITCH) return value.len == 0 ? SV_LIT("off") : SV_LIT("on");
    if (value.len == 0) return SV_LIT("--");
    for (size_t i = 0; i < spec->choices.len && i < spec->choice_labels.len; i++) {
        if (sv_eq(str_view(&spec->choices.items[i]), value) && spec->choice_labels.items[i].len != 0) {
            return str_view(&spec->choice_labels.items[i]);
        }
    }
    return value;
}

// (start, length) byte ranges, two size_ts each.
typedef ARRAY(size_t) OvRanges;

// Wraps `text` to `cols` columns as byte ranges that partition it exactly
// -- no character dropped, none added -- breaking after the last space that
// fits so the ranges stay contiguous and a caret offset maps to a position.
// Always at least one (empty) range.
static void ov_wrap_settings_text(StrView text, size_t cols, OvRanges *out) {
    const size_t n = text.len;
    size_t start = 0;
    while (start < n) {
        size_t end = (start + cols < n) ? start + cols : n;
        if (end < n) {
            size_t brk = SV_NPOS;
            for (size_t i = end + 1; i-- > 0;) {
                if (text.ptr[i] == ' ') {
                    brk = i;
                    break;
                }
            }
            if (brk != SV_NPOS && brk >= start) end = brk + 1;
        }
        if (end <= start) end = (start + cols < n) ? start + cols : n;  // one word longer than the box
        array_push(out, start);
        array_push(out, end - start);
        start = end;
    }
    if (out->len == 0) {
        array_push(out, (size_t)0);
        array_push(out, (size_t)0);
    }
}

// One entry of an open drop-down: a group heading or a choice.
typedef struct OvListEntry {
    bool heading;
    int choice;  // index into the row's `choices`; -1 for a heading
    StrView text;
} OvListEntry;
typedef ARRAY(OvListEntry) OvListEntries;

// The visible entries of a row's open drop-down, headings included; a
// heading only when one of its choices survived the filter.
static void ov_settings_list_entries(const OrgDocHeaderArgSpec *spec, StrView filter, OvListEntries *out) {
    array_reserve(out, spec->choices.len + 4);
    StrView shown_group = SV_LIT("");
    StrView current_group = SV_LIT("");
    for (size_t i = 0; i < spec->choices.len; i++) {
        const StrView value = str_view(&spec->choices.items[i]);
        const StrView label = (i < spec->choice_labels.len && spec->choice_labels.items[i].len != 0)
                                  ? str_view(&spec->choice_labels.items[i])
                                  : (value.len == 0 ? SV_LIT("--") : value);
        if (i < spec->choice_groups.len && spec->choice_groups.items[i].len != 0) {
            current_group = str_view(&spec->choice_groups.items[i]);
        }
        if (!org_settings_filter_match(value, filter) && !org_settings_filter_match(label, filter)) continue;
        if (!sv_eq(current_group, shown_group)) {
            if (current_group.len != 0) array_push(out, ((OvListEntry){true, -1, current_group}));
            shown_group = current_group;
        }
        array_push(out, ((OvListEntry){false, (int)i, label}));
    }
}

// One settings row's open drop-down: the choices, with their group
// headings, in a box anchored under the row's own value field -- a box of
// its own rather than Mode::Picker, whose single saved mode would trap
// Escape. `armed` is false on the frame the list opened, so the click that
// opened it isn't also a choice.
static void ov_settings_dropdown(EditorState *ed, const EditorSettingRow *row, UiFloatFrame f, float anchor_y,
                                 float field_w, int line_h, float font_size, float hint_size, bool armed) {
    Str filter = str_from(str_view(&ed->org_settings_list_filter_));
    OvListEntries entries = ARRAY_INIT;
    ov_settings_list_entries(&row->spec, str_view(&filter), &entries);
    const int highlight = ed->org_settings_list_index_;

    // Wide enough for the longest entry (plus the checkmark column), never
    // narrower than the field it hangs off.
    float list_w = field_w;
    for (size_t i = 0; i < entries.len; i++) {
        list_w = ov_maxf(list_w, ov_measure(entries.items[i].text, font_size) + 4.0f * g_char_width);
    }
    Str note = STR_INIT;
    if (entries.len == 0) {
        if (row->spec.allow_custom && filter.len != 0) {
            str_append_cstr(&note, "Enter uses \"");
            str_append(&note, str_view(&filter));
            str_append_cstr(&note, "\" as typed");
        } else {
            str_append_cstr(&note, "no match");
        }
    }
    if (note.len != 0) list_w = ov_maxf(list_w, ov_measure(str_view(&note), hint_size) + 2.0f * g_char_width);
    Str shown_filter = STR_INIT;
    if (filter.len != 0) {
        str_push(&shown_filter, '/');
        str_append(&shown_filter, str_view(&filter));
        list_w = ov_maxf(list_w, ov_measure(str_view(&shown_filter), hint_size) + 2.0f * g_char_width);
    }
    list_w = ov_minf(list_w, (float)(gfx_get_screen_width() - 40));

    const int header_h = filter.len == 0 ? 0 : (int)hint_size + 6;
    const int note_h = note.len == 0 ? 0 : (int)hint_size + 6;
    const int screen_h = gfx_get_screen_height();
    // Room below the row, else above it (DrawPaneHeaderMenu's flip).
    const int pad = 10;
    const int chrome = header_h + note_h + 2 * pad;
    const int room_below = screen_h - (int)anchor_y - 20;
    const int rows_below = ov_maxi(0, (room_below - chrome) / line_h);
    const int row_top = (int)anchor_y - line_h;  // the focused row's own top edge
    const int rows_above = ov_maxi(0, (row_top - 20 - chrome) / line_h);
    const bool below = rows_below >= (int)entries.len || rows_below >= rows_above;
    const int visible = ov_maxi(1, ov_mini((int)entries.len, below ? rows_below : rows_above));
    const int list_h = visible * line_h + chrome;
    // Right-aligned with the value column.
    const float right = (float)(f.box_x + f.box_w) - 20.0f;
    int list_x = (int)(right - list_w);
    list_x = ov_maxi(10, ov_mini(list_x, gfx_get_screen_width() - (int)list_w - 10));
    const int list_y = below ? (int)anchor_y : row_top - list_h;

    gfx_draw_rectangle(list_x, list_y, (int)list_w, list_h, ov_hl("FloatBg"));
    gfx_draw_rectangle_lines(list_x, list_y, (int)list_w, list_h, ov_hl("Accent"));

    float y = (float)(list_y + pad);
    if (filter.len != 0) {
        ov_draw(str_view(&shown_filter), (GfxVector2){(float)list_x + g_char_width, y}, hint_size, ov_hl("Accent"));
        y += hint_size + 6.0f;
    }

    // Scrolled to keep the highlight visible, derived from it each frame.
    int highlight_entry = 0;
    for (size_t i = 0; i < entries.len; i++) {
        if (!entries.items[i].heading && entries.items[i].choice == highlight) {
            highlight_entry = (int)i;
            break;
        }
    }
    int first = 0;
    if (highlight_entry >= visible) first = highlight_entry - visible + 1;

    const GfxVector2 mouse = gfx_get_mouse_position();
    const bool clicked = armed && gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT);
    for (int i = first; i < (int)entries.len && i < first + visible; i++) {
        const OvListEntry *entry = &entries.items[i];
        const GfxRectangle entry_rect = {(float)list_x + 2.0f, y - 1.0f, list_w - 4.0f, (float)line_h};
        if (entry->heading) {
            ov_draw(entry->text, (GfxVector2){(float)list_x + g_char_width, y}, font_size, ov_hl("Comment"));
            y += (float)line_h;
            continue;
        }
        if (entry->choice == highlight) {
            gfx_draw_rectangle((int)entry_rect.x, (int)entry_rect.y, (int)entry_rect.width, (int)entry_rect.height,
                               ov_hl("PickerSelected"));
        }
        // "*" on what the row actually holds ("*" rather than a check mark:
        // g_font has no U+2713).
        const bool is_current = sv_eq(str_view(&row->spec.choices.items[entry->choice]), str_view(&row->value));
        Str text = str_from_cstr(is_current ? "* " : "  ");
        str_append(&text, entry->text);
        ov_draw(str_view(&text), (GfxVector2){(float)list_x + 2.0f * g_char_width, y}, font_size,
                ov_hl(is_current ? "Accent" : "Normal"));
        str_free(&text);
        if (clicked && ov_point_in_rect(mouse, entry_rect)) editor_org_settings_list_choose_ui(ed, entry->choice);
        y += (float)line_h;
    }
    if (note.len != 0) {
        ov_draw(str_view(&note), (GfxVector2){(float)list_x + g_char_width, y + 2.0f}, hint_size, ov_hl("MutedFg"));
    }
    str_free(&shown_filter);
    str_free(&note);
    array_free(&entries);
    str_free(&filter);
}

// One entry of the popup's list: a section heading or an option row; a
// wide_text row is `lines` line_h's tall (label + wrapped box + border).
typedef struct OvSettingsEntry {
    bool heading;
    int row;  // index into the rows, -1 for a heading
    StrView text;
    int lines;
} OvSettingsEntry;
typedef ARRAY(OvSettingsEntry) OvSettingsEntries;

// Whether entry `i` can be drawn with `used` lines already spent (a heading
// only when its first row fits under it too).
static bool ov_settings_entry_fits(const OvSettingsEntries *entries, int i, int used, int budget_lines) {
    int need = entries->items[i].lines;
    if (entries->items[i].heading && i + 1 < (int)entries->len) need += entries->items[i + 1].lines;
    return used == 0 || used + need <= budget_lines;
}

static const char *ov_settings_keys(const EditorSettingRow *focused, bool list_open, bool editing, const char *nav_keys) {
    // Escape means something different in an open list, so the footer
    // says so outright.
    if (list_open) {
        return focused->spec.allow_custom ? "Ctrl-N/P move   type to filter or name   Enter choose   Esc cancel"
                                          : "Ctrl-N/P move   type to filter   Enter choose   Esc cancel";
    }
    if (!editing) return nav_keys;
    switch (focused->spec.kind) {
        case ORG_HEADER_ARG_NUMBER: return "j/k -/+   digits type a value   Enter/Esc done";
        case ORG_HEADER_ARG_TEXT: return "type to edit   arrows/Home/End move   Enter/Esc done";
        default: return "j/k or Ctrl-N/Ctrl-P cycle   Enter/Esc done";
    }
}

// A wide_text row: label above, then the prose in a box across the panel,
// the label alone highlighted; the caret lands on whichever wrapped line
// contains its byte offset.
static void ov_settings_wide_row(EditorState *ed, const EditorSettingRow *row, int index, UiFloatFrame f, float y,
                                 GfxRectangle row_rect, bool focused, bool active, StrView src, const OvRanges *wrapped,
                                 float wide_text_w, int line_h, float font_size, bool clicked, GfxVector2 mouse) {
    const GfxColor accent = ov_hl("Accent");
    const GfxRectangle label_rect = {row_rect.x, y - 1.0f, row_rect.width, (float)line_h};
    if (focused) {
        gfx_draw_rectangle((int)label_rect.x, (int)label_rect.y, (int)label_rect.width, (int)label_rect.height,
                           ov_hl("PickerSelected"));
    }
    ov_draw(str_view(&row->spec.label), (GfxVector2){f.content_x, y}, font_size, ov_hl("Normal"));
    const size_t wrapped_count = wrapped->len / 2;
    const int body_lines = ov_maxi(2, (int)wrapped_count);
    const GfxRectangle box = {f.content_x - 6.0f, y + (float)line_h - 1.0f, wide_text_w + 12.0f,
                              (float)(body_lines * line_h) + 4.0f};
    gfx_draw_rectangle_rounded(box, 0.08f, 6, gfx_fade(accent, active ? 0.18f : 0.07f));
    gfx_draw_rectangle_rounded_lines_ex(box, 0.08f, 6, 1.0f, gfx_fade(active ? accent : ov_hl("Border"), active ? 0.9f : 0.5f));
    const bool unset = src.len == 0;
    const size_t cursor = ed->org_settings_pending_cursor_;
    const size_t caret = cursor < src.len ? cursor : src.len;
    int caret_line = 0;
    float caret_x = 0.0f;
    for (size_t w = 0; w < wrapped_count; w++) {
        const size_t wstart = wrapped->items[2 * w];
        const size_t wlen = wrapped->items[2 * w + 1];
        ov_draw(ov_sub(src, wstart, wlen), (GfxVector2){f.content_x, box.y + 3.0f + (float)w * (float)line_h},
                font_size, ov_hl(unset ? "MutedFg" : "Normal"));
        // `<=` on the end so a caret at the very end lands on the last line;
        // later lines overwrite it (after a trailing space).
        if (active && caret >= wstart && caret <= wstart + wlen) {
            caret_line = (int)w;
            caret_x = ov_measure(ov_sub(src, wstart, caret - wstart), font_size);
        }
    }
    if (active) {
        gfx_draw_rectangle((int)(f.content_x + caret_x), (int)(box.y + 3.0f + (float)caret_line * (float)line_h), 2,
                           (int)font_size, accent);
    }
    if (clicked && ov_point_in_rect(mouse, row_rect)) editor_org_settings_select_ui(ed, index, true);
}

// A one-line row: label, then the value field right-aligned in the box
// (arrows for a dropdown/switch, one down arrow for a list_popup row, a
// caret while a text/number field is edited).
static void ov_settings_field_row(EditorState *ed, const EditorSettingRow *row, int index, UiFloatFrame f, float y,
                                  GfxRectangle row_rect, bool focused, bool active, StrView pending, float field_w,
                                  float arrow_w, int line_h, float font_size, bool clicked, GfxVector2 mouse) {
    const GfxColor accent = ov_hl("Accent");
    if (focused) {
        gfx_draw_rectangle((int)row_rect.x, (int)row_rect.y, (int)row_rect.width, (int)row_rect.height,
                           ov_hl("PickerSelected"));
    }
    ov_draw(str_view(&row->spec.label), (GfxVector2){f.content_x, y}, font_size, ov_hl("Normal"));
    const float field_x = (float)(f.box_x + f.box_w) - field_w - 20.0f;
    const GfxRectangle field = {field_x, y - 1.0f, field_w, (float)line_h - 2.0f};
    gfx_draw_rectangle_rounded(field, 0.35f, 6, gfx_fade(accent, active ? 0.18f : 0.07f));
    gfx_draw_rectangle_rounded_lines_ex(field, 0.35f, 6, 1.0f,
                                        gfx_fade(active ? accent : ov_hl("Border"), active ? 0.9f : 0.5f));
    // While a drop-down is open the field keeps showing the committed value.
    const StrView shown =
        ov_setting_value_text(&row->spec, (active && !row->spec.list_popup) ? pending : str_view(&row->value));
    const bool unset = sv_eq(shown, SV_LIT("--"));
    ov_draw(shown, (GfxVector2){field.x + arrow_w + 8.0f, y}, font_size, ov_hl(unset ? "MutedFg" : "Normal"));
    const bool cycles = row->spec.kind == ORG_HEADER_ARG_CHOICE || row->spec.kind == ORG_HEADER_ARG_SWITCH;
    if (row->spec.list_popup) {
        const GfxColor arrow = gfx_fade(ov_hl("MutedFg"), focused ? 1.0f : 0.6f);
        gfx_draw_text_ex(g_font, "v", (GfxVector2){field.x + field.width - arrow_w - 4.0f, y}, font_size, 0, arrow);
    } else if (cycles) {
        const GfxColor arrow = gfx_fade(ov_hl("MutedFg"), focused ? 1.0f : 0.6f);
        gfx_draw_text_ex(g_font, "<", (GfxVector2){field.x + 6.0f, y}, font_size, 0, arrow);
        gfx_draw_text_ex(g_font, ">", (GfxVector2){field.x + field.width - arrow_w - 4.0f, y}, font_size, 0, arrow);
    } else if (active) {
        const size_t cursor = ed->org_settings_pending_cursor_;
        const StrView upto = ov_sub(pending, 0, pending.len < cursor ? pending.len : cursor);
        const float cx = field.x + arrow_w + 8.0f + ov_measure(upto, font_size) + 1.0f;
        gfx_draw_rectangle((int)cx, (int)y, 2, (int)font_size, accent);
    }
    // A click on the row focuses it, a click on its value opens it --
    // handled here since a modal overlay mode stops g_ui_click_regions.
    if (clicked && ov_point_in_rect(mouse, row_rect)) {
        editor_org_settings_select_ui(ed, index, ov_point_in_rect(mouse, field));
    }
}

void ui_org_settings_overlay_draw(void) {
    EditorState *ed = g_ui_editor;
    const bool armed = g_org_settings_overlay_armed;
    g_org_settings_overlay_armed = true;
    OvSettingRows rows = ARRAY_INIT;
    ov_setting_rows_copy(&rows, &ed->org_settings_rows_);
    if (rows.len == 0) {
        ov_setting_rows_free(&rows);
        return;
    }
    const float font_size = g_font_size;
    const int line_h = (int)font_size + 6;
    const int sel = ov_maxi(0, ov_mini(ed->org_settings_index_, (int)rows.len - 1));
    const bool editing = ed->org_settings_editing_;
    Str pending = str_from(str_view(&ed->org_settings_pending_));
    const bool list_open = ed->org_settings_list_open_;

    // The list, with each section's heading as a row of its own.
    OvSettingsEntries entries = ARRAY_INIT;
    array_reserve(&entries, rows.len + 8);
    float label_w = 0.0f;
    float value_w = 0.0f;
    for (size_t i = 0; i < rows.len; i++) {
        const EditorSettingRow *row = &rows.items[i];
        if (row->spec.section.len != 0) array_push(&entries, ((OvSettingsEntry){true, -1, str_view(&row->spec.section), 1}));
        array_push(&entries, ((OvSettingsEntry){false, (int)i, str_view(&row->spec.label), 1}));
        label_w = ov_maxf(label_w, ov_measure(str_view(&row->spec.label), font_size));
        // A wide row's value never sits in the value column.
        if (row->spec.wide_text) continue;
        value_w = ov_maxf(value_w, ov_measure(ov_setting_value_text(&row->spec, str_view(&row->value)), font_size));
    }
    // What the focused option does, and what the keys do right now; the
    // box is sized against the longest key help whichever is showing.
    const EditorSettingRow *focused_row = &rows.items[sel];
    const StrView hint = str_view(&focused_row->spec.hint);
    const char *nav_keys = "j/k move   Enter/i edit   Ctrl-N/Ctrl-P change   d clear   q close";
    const char *keys = ov_settings_keys(focused_row, list_open, editing, nav_keys);
    const float hint_size = ui_menu_font_size();
    // The value column: the widest value and the widest choice it could be
    // cycled to (list_popup and wide rows excluded), and a minimum.
    for (size_t r = 0; r < rows.len; r++) {
        const EditorSettingRow *row = &rows.items[r];
        if (row->spec.list_popup || row->spec.wide_text) continue;
        for (size_t c = 0; c < row->spec.choices.len; c++) {
            value_w = ov_maxf(value_w, ov_measure(str_view(&row->spec.choices.items[c]), font_size));
        }
    }
    value_w = ov_maxf(value_w, g_char_width * 14.0f);
    const float arrow_w = g_char_width * 2.0f;
    const float field_w = value_w + 2.0f * arrow_w + 16.0f;
    float box_w = label_w + field_w + 56.0f;
    box_w = ov_maxf(box_w, ov_measure(hint, hint_size) + 72.0f);
    box_w = ov_maxf(box_w, gfx_measure_text_ex(g_font, nav_keys, hint_size, 0).x + 72.0f);
    box_w = ov_maxf(box_w, gfx_measure_text_ex(g_font, keys, hint_size, 0).x + 72.0f);
    box_w = ov_minf(box_w, (float)(gfx_get_screen_width() - 80));

    // Wide rows' prose, wrapped at the width it is drawn (needs box_w).
    const float wide_text_w = box_w - 72.0f;
    const int wide_cols = ov_maxi(16, (int)(wide_text_w / ov_maxf(1.0f, g_char_width)));
    OvRanges *wide_wrapped = xcalloc(rows.len, sizeof *wide_wrapped);
    StrView *wide_source = xcalloc(rows.len, sizeof *wide_source);
    for (size_t e = 0; e < entries.len; e++) {
        OvSettingsEntry *entry = &entries.items[e];
        if (entry->heading || entry->row < 0) continue;
        const EditorSettingRow *row = &rows.items[entry->row];
        if (!row->spec.wide_text) continue;
        const bool active = entry->row == sel && editing;
        // Wrapped from what is on screen, so the box follows the edit.
        wide_source[entry->row] = active ? str_view(&pending) : str_view(&row->value);
        OvRanges *wrapped = &wide_wrapped[entry->row];
        array_clear(wrapped);
        ov_wrap_settings_text(wide_source[entry->row], (size_t)wide_cols, wrapped);
        if (active) editor_org_settings_set_wide_lines(ed, wrapped->items, wrapped->len / 2);
        const int body = ov_maxi(2, (int)(wrapped->len / 2));
        entry->lines = 1 + body + 1;
    }

    const int title_h = (int)ui_menu_font_size() + 8;
    const int footer_h = 2 * (int)hint_size + 14;
    int total_lines = 0;
    for (size_t e = 0; e < entries.len; e++) total_lines += entries.items[e].lines;
    const int max_lines = ov_maxi(1, (gfx_get_screen_height() - 80 - 60 - title_h - footer_h) / line_h);
    const int budget_lines = ov_mini(total_lines, max_lines);

    // Scrolled (in lines) to keep the focused option fully visible.
    int sel_entry = 0;
    for (size_t e = 0; e < entries.len; e++) {
        if (entries.items[e].row == sel) {
            sel_entry = (int)e;
            break;
        }
    }
    int first = 0;
    for (;;) {
        int used = 0;
        for (int i = first; i <= sel_entry; i++) used += entries.items[i].lines;
        if (used <= budget_lines || first >= sel_entry) break;
        first++;
    }
    int fitted_lines = 0;
    for (int i = first; i < (int)entries.len; i++) {
        if (!ov_settings_entry_fits(&entries, i, fitted_lines, budget_lines)) break;
        fitted_lines += entries.items[i].lines;
    }
    const int visible_lines = ov_maxi(1, fitted_lines);
    const int box_h = visible_lines * line_h + 60 + title_h + footer_h;
    const UiFloatFrame f = ui_float_frame((int)box_w, box_h, str_view(&ed->org_settings_title_), -1, true);

    const GfxVector2 mouse = gfx_get_mouse_position();
    const bool clicked = armed && gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT);
    float focused_row_y = f.content_y;
    float focused_row_h = (float)line_h;
    int drawn_lines = 0;
    for (int i = first; i < (int)entries.len; i++) {
        const OvSettingsEntry *entry = &entries.items[i];
        if (!ov_settings_entry_fits(&entries, i, drawn_lines, budget_lines)) break;
        const float y = f.content_y + (float)drawn_lines * (float)line_h;
        drawn_lines += entry->lines;
        if (entry->heading) {
            ov_draw(entry->text, (GfxVector2){f.content_x, y}, font_size, ov_hl("Comment"));
            continue;
        }
        const EditorSettingRow *row = &rows.items[entry->row];
        const bool focused = entry->row == sel;
        const GfxRectangle row_rect = {(float)f.box_x + 6.0f, y - 1.0f, (float)f.box_w - 12.0f,
                                       (float)(entry->lines * line_h)};
        if (focused) {
            focused_row_y = y;
            focused_row_h = (float)(entry->lines * line_h);
        }
        const bool active = focused && editing;
        if (row->spec.wide_text) {
            ov_settings_wide_row(ed, row, entry->row, f, y, row_rect, focused, active, wide_source[entry->row],
                                 &wide_wrapped[entry->row], wide_text_w, line_h, font_size, clicked, mouse);
            continue;
        }
        ov_settings_field_row(ed, row, entry->row, f, y, row_rect, focused, active, str_view(&pending), field_w,
                              arrow_w, line_h, font_size, clicked, mouse);
    }
    const float footer_y = f.content_y + (float)visible_lines * (float)line_h + 6.0f;
    ov_draw(hint, (GfxVector2){f.content_x, footer_y}, hint_size, ov_hl("Comment"));
    gfx_draw_text_ex(g_font, keys, (GfxVector2){f.content_x, footer_y + hint_size + 4.0f}, hint_size, 0, ov_hl("MutedFg"));

    if (list_open) {
        ov_settings_dropdown(ed, focused_row, f, focused_row_y + focused_row_h, field_w, line_h, font_size, hint_size,
                             armed);
    }
    for (size_t r = 0; r < rows.len; r++) array_free(&wide_wrapped[r]);
    free(wide_wrapped);
    free(wide_source);
    array_free(&entries);
    str_free(&pending);
    ov_setting_rows_free(&rows);
}

// --- Read-only preview float (Mode::Preview) ------------------------------
//
// git-gutter's "preview hunk", mep.float_preview: the float frame sized to
// its text, dismissed by any key or click (Editor::HandlePreviewInput).
// '+'/'-' lines get the git gutter's Add/Red groups.

void ui_preview_overlay_draw(void) {
    EditorState *ed = g_ui_editor;
    StrView title, text, action_hint;
    editor_preview_texts(ed, &title, &text, &action_hint);
    OvLines lines = ARRAY_INIT;
    ov_split_lines(text, &lines);
    const float font_size = g_font_size;
    const int line_h = (int)font_size + 6;
    float max_w = ov_measure(title, ui_menu_font_size());
    for (size_t i = 0; i < lines.len; i++) max_w = ov_maxf(max_w, ov_measure(lines.items[i], font_size));
    int box_w = ov_mini(gfx_get_screen_width() - 80, (int)max_w + 40);
    box_w = ov_maxi(box_w, 260);
    const float hint_size = ui_menu_font_size();
    // The frame's own title row and the hint's row are both in the budget.
    const int title_h = title.len == 0 ? 0 : (int)ui_menu_font_size() + 8;
    const int box_h =
        ov_mini(gfx_get_screen_height() - 80, 10 + title_h + (int)lines.len * line_h + (int)hint_size + 24);
    const UiFloatFrame f = ui_float_frame(box_w, box_h, title, -1, true);
    for (size_t i = 0; i < lines.len; i++) {
        const float y = f.content_y + (float)i * (float)line_h;
        const StrView line = lines.items[i];
        GfxColor color = ov_hl("Normal");
        if (line.len != 0 && line.ptr[0] == '+') {
            color = ov_hl("Add");
        } else if (line.len != 0 && line.ptr[0] == '-') {
            color = ov_hl("Red");
        }
        ov_draw(line, (GfxVector2){f.content_x, y}, font_size, color);
    }
    array_free(&lines);
    // A box with an action key says so.
    Str hint = STR_INIT;
    if (action_hint.len == 0) {
        str_append_cstr(&hint, "Press any key to close");
    } else {
        str_push(&hint, (char)ed->preview_action_key_);
        str_append_cstr(&hint, "  ");
        str_append(&hint, action_hint);
        str_append_cstr(&hint, "    any other key closes");
    }
    const float hint_w = ov_measure(str_view(&hint), hint_size);
    ov_draw(str_view(&hint),
            (GfxVector2){(float)(f.box_x + f.box_w) - hint_w - 14, (float)f.box_y + (float)f.box_h - hint_size - 10.0f},
            hint_size, ov_hl("Comment"));
    str_free(&hint);
}

// --- Picker text colouring --------------------------------------------------

void ui_picker_line_colors(StrView text, const PickerHlSpan *spans, size_t span_count, int row, GfxColor default_color,
                           GfxColor *colors) {
    for (size_t i = 0; i < text.len; i++) colors[i] = default_color;
    for (size_t k = 0; k < span_count; k++) {
        const PickerHlSpan *s = &spans[k];
        if (row >= 0 && s->row != row) continue;
        if (s->bg) continue;
        const GfxColor c = ui_resolve_hl_group(str_view(&s->hl_group));
        const int cs = ov_maxi(0, s->col_start);
        const int ce = ov_mini((int)text.len, s->col_end);
        for (int i = cs; i < ce; i++) colors[i] = c;
    }
}

static bool ov_color_eq(GfxColor a, GfxColor b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }

float ui_picker_draw_colored_run(StrView text, const GfxColor *colors, size_t start, size_t len, float x, float y) {
    float cx = x;
    size_t i = start;
    const size_t end = start + len;
    while (i < end) {
        size_t j = i + 1;
        while (j < end && ov_color_eq(colors[j], colors[i])) j++;
        const StrView run = ov_sub(text, i, j - i);
        ov_draw(run, (GfxVector2){cx, y}, g_font_size, colors[i]);
        cx += ov_measure(run, g_font_size);
        i = j;
    }
    return cx;
}

// The per-byte colours of `text` over the spans of `row` (-1: all of them).
static GfxColor *ov_line_colors(StrView text, const PickerHlSpan *spans, size_t span_count, int row) {
    GfxColor *colors = xmalloc((text.len > 0 ? text.len : 1) * sizeof *colors);
    ui_picker_line_colors(text, spans, span_count, row, ov_hl("Normal"), colors);
    return colors;
}

static bool ov_spans_have_row(const PickerHlSpan *spans, size_t span_count, int row) {
    for (size_t k = 0; k < span_count; k++) {
        if (spans[k].row == row) return true;
    }
    return false;
}

// --- File preview floats ------------------------------------------------------

typedef struct OvFilePreview {
    int kind;  // 0 none, 1 text, 2 image
    int anchor_buffer;
    StrView title, text, pending_path, info;
    const PickerHlSpan *spans;
    size_t span_count;
    const unsigned char *rgba;
    size_t rgba_len;
    int w, h;
    unsigned generation;
} OvFilePreview;

static OvFilePreview ov_file_preview(bool picker) {
    OvFilePreview fp;
    fp.kind = editor_file_preview_view(g_ui_editor, picker, &fp.anchor_buffer, &fp.title, &fp.text, &fp.pending_path,
                                       &fp.info, &fp.spans, &fp.span_count, &fp.rgba, &fp.rgba_len, &fp.w, &fp.h,
                                       &fp.generation);
    return fp;
}

// GPU copy of the picture, re-uploaded only when it changes.
static void ov_sync_file_preview_texture(const OvFilePreview *fp, GfxTexture2D *texture, unsigned *generation) {
    if (fp->generation == *generation) return;
    *generation = fp->generation;
    if (texture->id != 0) gfx_unload_texture(*texture);
    *texture = (GfxTexture2D){0, 0, 0, 1, 0};
    if (fp->kind == 2 && fp->rgba_len != 0 && fp->w > 0 && fp->h > 0) {
        GfxImage img = {0};
        img.data = (void *)fp->rgba;
        img.width = fp->w;
        img.height = fp->h;
        img.mipmaps = 1;
        img.format = GFX_PIXEL_FORMAT_R8G8B8A8;
        *texture = gfx_load_texture_from_image(img);
    }
}

// The file tree's preview float, beside the active pane, level with the
// row it previews (g_row_cursor_anchor); text (tabs as one column) or a
// picture scaled to fit (small ones up to 4x).
void ui_file_preview_float_draw(void) {
    EditorState *ed = g_ui_editor;
    editor_file_preview_tick(ed);
    const OvFilePreview picker_fp = ov_file_preview(true);
    ov_sync_file_preview_texture(&picker_fp, &g_picker_file_preview_tex, &g_picker_file_preview_tex_gen);
    const OvFilePreview fp = ov_file_preview(false);
    ov_sync_file_preview_texture(&fp, &g_file_preview_tex, &g_file_preview_tex_gen);
    const RowCursorAnchor anchor = g_row_cursor_anchor;
    g_row_cursor_anchor = (RowCursorAnchor){-1, 0};
    if (fp.kind == 0) return;
    if (ed->mode_ != EDITOR_MODE_NORMAL || editor_current_buffer_id(ed) != fp.anchor_buffer) return;
    const int pane_id = editor_active_pane_id(ed);
    const GfxRectangle *pane_rect = NULL;
    for (size_t i = 0; i < g_pane_screen_rects.len; i++) {
        if (g_pane_screen_rects.items[i].pane_id == pane_id) pane_rect = &g_pane_screen_rects.items[i].rect;
    }
    if (!pane_rect) return;

    const float screen_w = (float)gfx_get_screen_width();
    const float screen_h = (float)gfx_get_screen_height();
    const float pad = 8.0f;
    const float gap = 6.0f;
    const float font_size = g_font_size;
    const float line_h = font_size + 4.0f;
    const float cap_size = ui_menu_font_size();
    const float cap_h = cap_size + 8.0f;
    // Room either side of the tree; the preview goes where there is more.
    const float room_right = screen_w - (pane_rect->x + pane_rect->width) - gap - 8.0f;
    const float room_left = pane_rect->x - gap - 8.0f;
    const bool on_right = room_right >= room_left;
    const float room = ov_maxf(room_right, room_left);
    const float max_w = ov_minf(room, ov_maxf(240.0f, ov_minf(screen_w * 0.42f, 72.0f * g_char_width + 2.0f * pad)));
    const float max_h = ov_maxf(6.0f * line_h, screen_h * 0.45f);
    if (max_w < 120.0f) return;

    const StrView info = fp.kind == 2 ? (fp.info.len != 0 ? fp.info : (fp.rgba_len == 0 ? SV_LIT("loading...") : SV_LIT("")))
                                      : SV_LIT("");
    const float title_w = ov_measure(fp.title, cap_size);
    const float info_w = info.len == 0 ? 0.0f : ov_measure(info, cap_size) + 16.0f;
    float box_w = ov_minf(max_w, title_w + info_w + 2.0f * pad);
    float box_h = cap_h + 2.0f * pad;

    StrList lines = {NULL, 0, 0};
    float img_w = 0, img_h = 0;
    if (fp.kind == 1) {
        OvLines views = ARRAY_INIT;
        ov_split_lines(fp.text, &views);
        while (views.len != 0 && views.items[views.len - 1].len == 0) views.len--;
        const int max_rows = ov_maxi(1, (int)((max_h - cap_h - 2.0f * pad) / line_h));
        if ((int)views.len > max_rows) views.len = (size_t)max_rows;
        size_t longest = 0;
        for (size_t i = 0; i < views.len; i++) {
            strlist_push(&lines, views.items[i]);
            Str *l = &lines.items[lines.len - 1];
            for (size_t b = 0; b < l->len; b++) {
                if (l->ptr[b] == '\t') l->ptr[b] = ' ';  // one column per byte keeps spans aligned
            }
            if (longest < l->len) longest = l->len;
        }
        array_free(&views);
        box_w = ov_minf(max_w, ov_maxf(box_w, (float)longest * g_char_width + 2.0f * pad + 4.0f));
        box_h += (float)(lines.len > 1 ? lines.len : 1) * line_h;
    } else if (g_file_preview_tex.id != 0) {
        const float avail_w = max_w - 2.0f * pad;
        const float avail_h = max_h - cap_h - 2.0f * pad;
        // std::min({...}): the first of the smallest.
        float scale = avail_w / (float)fp.w;
        if (avail_h / (float)fp.h < scale) scale = avail_h / (float)fp.h;
        if (4.0f < scale) scale = 4.0f;
        img_w = floorf((float)fp.w * scale);
        img_h = floorf((float)fp.h * scale);
        box_w = ov_minf(max_w, ov_maxf(box_w, img_w + 2.0f * pad));
        box_h += img_h;
    }
    box_w = ov_maxf(box_w, ov_minf(max_w, 160.0f));

    const float box_x = on_right ? pane_rect->x + pane_rect->width + gap : pane_rect->x - gap - box_w;
    const float want_y = anchor.pane_id == pane_id ? anchor.y - pad : pane_rect->y;
    const float hi = ov_maxf(4.0f, screen_h - box_h - line_h * 2.0f);
    const float box_y = want_y < 4.0f ? 4.0f : (hi < want_y ? hi : want_y);

    gfx_draw_rectangle((int)box_x, (int)box_y, (int)box_w, (int)box_h, ov_hl("FloatBg"));
    gfx_draw_rectangle_lines((int)box_x, (int)box_y, (int)box_w, (int)box_h, ov_hl("PickerBorder"));
    gfx_begin_scissor_mode((int)box_x + 1, (int)box_y + 1, (int)box_w - 2, (int)box_h - 2);
    const float cx = box_x + pad;
    float cy = box_y + pad;
    ov_draw(fp.title, (GfxVector2){cx, cy}, cap_size, ov_hl("SidebarTitle"));
    if (info.len != 0) {
        const float iw = ov_measure(info, cap_size);
        ov_draw(info, (GfxVector2){ov_maxf(cx + title_w + 16.0f, box_x + box_w - pad - iw), cy}, cap_size, ov_hl("Comment"));
    }
    cy += cap_h;
    gfx_draw_line((int)box_x + 1, (int)cy - 4, (int)(box_x + box_w) - 1, (int)cy - 4, ov_hl("PickerBorder"));
    if (fp.kind == 1) {
        const size_t max_chars = (size_t)ov_maxf(1.0f, (box_w - 2.0f * pad) / g_char_width);
        for (size_t i = 0; i < lines.len; i++) {
            const StrView line = str_view(&lines.items[i]);
            const float ly = cy + (float)i * line_h;
            if (line.len == 0) continue;
            const size_t take = line.len < max_chars ? line.len : max_chars;
            if (ov_spans_have_row(fp.spans, fp.span_count, (int)i)) {
                GfxColor *colors = ov_line_colors(line, fp.spans, fp.span_count, (int)i);
                ui_picker_draw_colored_run(line, colors, 0, take, cx, ly);
                free(colors);
            } else {
                ov_draw(ov_sub(line, 0, take), (GfxVector2){cx, ly}, font_size, ov_hl("Normal"));
            }
        }
        if (lines.len == 0) gfx_draw_text_ex(g_font, "(empty)", (GfxVector2){cx, cy}, font_size, 0, ov_hl("Comment"));
    } else if (g_file_preview_tex.id != 0) {
        const float ix = box_x + floorf((box_w - img_w) * 0.5f);
        const GfxRectangle src = {0, 0, (float)g_file_preview_tex.width, (float)g_file_preview_tex.height};
        gfx_draw_texture_pro(g_file_preview_tex, src, (GfxRectangle){ix, cy, img_w, img_h}, (GfxVector2){0, 0}, 0.0f,
                             (GfxColor)GFX_WHITE_INIT);
    }
    gfx_end_scissor_mode();
    strlist_free(&lines);
}

// --- The fuzzy picker (Mode::Picker) ------------------------------------------
//
// Prompt line, live-filtered results and, when there is one, a preview
// column (0.38 split, like mep.nvim's ui.lua): a document page (PDF/HTML),
// the picked file's picture, the colorscheme swatches, or the source's
// text preview (mep.picker_set_preview) with its spans, scrolled by
// mod1+j/k in raw lines.

static void ov_picker_doc_preview(float px, float py, float pw, float ph) {
    int buffer_id = -1;
    int pane_id = -1;
    int index = -1;
    const int kind = editor_picker_doc_preview(g_ui_editor, &buffer_id, &pane_id, &index);
    if (kind == 2) {
        ui_html_draw_picker_preview(px, py, pw, ph);
    } else if (kind == 1) {
        ui_pdf_draw_picker_preview(buffer_id, pane_id, index, px, py, pw, ph);
    }
}

// The palette roles the swatch column lists, in order.
static void ov_picker_swatches(const EditorState *ed, int selected, size_t result_count, float px, float list_y,
                               int line_h) {
    Str theme_name = STR_INIT;
    if (selected >= 0 && selected < (int)result_count) {
        Str display = STR_INIT;
        Str key = STR_INIT;
        editor_picker_item(ed, false, (size_t)selected, &display, &theme_name, &key);
        str_free(&display);
        str_free(&key);
    }
    const EditorPalette *pal = editor_theme_find(str_view(&theme_name));
    str_free(&theme_name);
    if (!pal) {
        gfx_draw_text_ex(g_font, "-- no preview --", (GfxVector2){px, list_y}, g_font_size, 0, ov_hl("Comment"));
        return;
    }
    const struct {
        const char *label;
        ThemeColor color;
    } rows[] = {
        {"bg", pal->bg},         {"fg", pal->fg},         {"red", pal->red},       {"green", pal->green},
        {"yellow", pal->yellow}, {"blue", pal->blue},     {"purple", pal->purple}, {"cyan", pal->cyan},
        {"orange", pal->orange}, {"border", pal->border}, {"accent", pal->accent},
    };
    const int swatch_size = (int)g_font_size;
    for (int i = 0; i < (int)(sizeof(rows) / sizeof(rows[0])); i++) {
        const float ry = list_y + (float)(i * line_h);
        const ThemeColor c = rows[i].color;
        gfx_draw_rectangle((int)px, (int)ry, swatch_size, swatch_size, (GfxColor){c.r, c.g, c.b, c.a});
        gfx_draw_rectangle_lines((int)px, (int)ry, swatch_size, swatch_size, ov_hl("PickerBorder"));
        char label[64];
        snprintf(label, sizeof(label), "#%02X%02X%02X  %s", c.r, c.g, c.b, rows[i].label);
        gfx_draw_text_ex(g_font, label, (GfxVector2){px + (float)swatch_size + 8, ry + ((float)swatch_size - g_font_size) / 2.0f},
                         g_font_size, 0, ov_hl("Normal"));
    }
}

static void ov_picker_text_preview(const EditorState *ed, StrView preview_text, StrView preview_glyph, float px,
                                   float list_y, int preview_w, int content_bottom, int line_h) {
    float text_y = list_y;
    if (preview_glyph.len != 0) {
        const float glyph_size = g_font_size * 2.8f;
        ui_draw_text(preview_glyph, (GfxVector2){px, list_y}, glyph_size, ov_hl("Normal"), false);
        text_y += glyph_size + 10.0f;
    }
    const int max_chars = ov_maxi(10, (int)((float)preview_w / g_char_width));
    int row = 0;
    const int max_preview_rows = (int)(((float)content_bottom - text_y) / (float)line_h);
    OvLines preview_lines = ARRAY_INIT;
    ov_split_lines(preview_text, &preview_lines);
    const int scroll = ov_mini(ed->picker_preview_scroll_, ov_maxi(0, (int)preview_lines.len - 1));
    size_t span_count = 0;
    const PickerHlSpan *spans = editor_picker_preview_spans(ed, &span_count);
    for (size_t li = (size_t)scroll; li < preview_lines.len; li++) {
        const StrView raw_line = preview_lines.items[li];
        if (row >= max_preview_rows) break;
        if (raw_line.len == 0) {
            row++;
            continue;
        }
        const bool has_line_spans = ov_spans_have_row(spans, span_count, (int)li);
        GfxColor *line_colors = has_line_spans ? ov_line_colors(raw_line, spans, span_count, (int)li) : NULL;
        size_t pos = 0;
        while (pos < raw_line.len && row < max_preview_rows) {
            const size_t rest = raw_line.len - pos;
            const size_t take = rest < (size_t)max_chars ? rest : (size_t)max_chars;
            const float ry = text_y + (float)(row * line_h);
            if (has_line_spans) {
                // Background spans first, clipped to this wrapped piece.
                for (size_t k = 0; k < span_count; k++) {
                    const PickerHlSpan *sp = &spans[k];
                    if (sp->row != (int)li || !sp->bg) continue;
                    const size_t sa = (size_t)ov_maxi(0, sp->col_start);
                    const size_t sb = (size_t)ov_maxi(0, sp->col_end);
                    const size_t a = pos < sa ? sa : pos;
                    const size_t b = sb < pos + take ? sb : pos + take;
                    if (b <= a) continue;
                    const float x0 = px + ov_measure(ov_sub(raw_line, pos, a - pos), g_font_size);
                    const float w = ov_measure(ov_sub(raw_line, a, b - a), g_font_size);
                    gfx_draw_rectangle((int)x0, (int)ry, (int)w, line_h,
                                       gfx_fade(ui_resolve_hl_group(str_view(&sp->hl_group)), 0.28f));
                }
                ui_picker_draw_colored_run(raw_line, line_colors, pos, take, px, ry);
            } else {
                ov_draw(ov_sub(raw_line, pos, take), (GfxVector2){px, ry}, g_font_size, ov_hl("Normal"));
            }
            pos += take;
            row++;
        }
        free(line_colors);
    }
    array_free(&preview_lines);
}

void ui_picker_overlay_draw(void) {
    EditorState *ed = g_ui_editor;
    Str title = STR_INIT, own_hint = STR_INIT, query = STR_INIT, preview_text = STR_INIT, preview_glyph = STR_INIT;
    StrList tabs = {NULL, 0, 0};
    editor_picker_strings(ed, &title, &own_hint, &query, &preview_text, &preview_glyph, &tabs);
    const size_t result_count = editor_picker_items_count(ed, false);
    const int selected = ed->picker_selected_;
    int doc_buffer = -1, doc_pane = -1, doc_index = -1;
    const bool doc_preview = editor_picker_doc_preview(ed, &doc_buffer, &doc_pane, &doc_index) != 0;
    const OvFilePreview file = ov_file_preview(true);
    const bool visual_preview = file.kind == 2;
    const bool swatches = sv_eq(str_view(&title), SV_LIT("Colorscheme"));
    const bool has_preview = preview_text.len != 0 || preview_glyph.len != 0 || swatches || doc_preview || visual_preview;
    // 80% of the window each way, with floors for a small one.
    const int box_w = ov_maxi(400, (int)((float)gfx_get_screen_width() * 0.8f));
    const int box_h = ov_maxi(300, (int)((float)gfx_get_screen_height() * 0.8f));
    UiFloatFrame f = ui_float_frame(box_w, box_h, str_view(&title), -1, true);

    // Key hint footer, bottom-right: the picker's own keys ahead of the
    // standard ones, on one line when it fits, the picker's own above
    // otherwise (or alone when it replaces the standard ones).
    const float hint_size = ui_menu_font_size();
    StrList hint_lines = {NULL, 0, 0};
    {
        Str standard = str_from_cstr("Enter: select   Esc: close   C-n/C-p: move");
        if (has_preview) str_append_cstr(&standard, "   mod1+j/k: scroll preview");
        if (own_hint.len != 0 && ed->picker_hint_replaces_standard_) {
            strlist_push(&hint_lines, str_view(&own_hint));
        } else {
            Str joined = STR_INIT;
            if (own_hint.len != 0) {
                str_append(&joined, str_view(&own_hint));
                str_append_cstr(&joined, "   ");
            }
            str_append(&joined, str_view(&standard));
            if (own_hint.len == 0 || ov_measure(str_view(&joined), hint_size) <= (float)(f.box_w - 28)) {
                strlist_push(&hint_lines, str_view(&joined));
            } else {
                strlist_push(&hint_lines, str_view(&own_hint));
                strlist_push(&hint_lines, str_view(&standard));
            }
            str_free(&joined);
        }
        str_free(&standard);
    }
    const int hint_line_h = (int)hint_size + 4;
    const int content_bottom = f.box_y + f.box_h - (int)hint_lines.len * hint_line_h - 12;
    for (size_t i = 0; i < hint_lines.len; i++) {
        const StrView line = str_view(&hint_lines.items[i]);
        const float hw = ov_measure(line, hint_size);
        const float hy = (float)(content_bottom + 4 + (int)i * hint_line_h);
        ov_draw(line, (GfxVector2){(float)(f.box_x + f.box_w) - hw - 14, hy}, hint_size, ov_hl("Comment"));
    }
    strlist_free(&hint_lines);

    // Tab strip (mep.picker_set_tabs): one row above the prompt.
    if (tabs.len != 0) {
        float tx = f.content_x;
        for (int i = 0; i < (int)tabs.len; i++) {
            Str label = str_from_cstr(" ");
            str_append(&label, str_view(&tabs.items[i]));
            str_push(&label, ' ');
            const float w = ov_measure(str_view(&label), g_font_size);
            const bool active = i == ed->picker_active_tab_;
            if (active) {
                gfx_draw_rectangle((int)tx, (int)f.content_y - 2, (int)w, (int)g_font_size + 4, ov_hl("PickerSelected"));
            }
            ov_draw(str_view(&label), (GfxVector2){tx, f.content_y}, g_font_size, ov_hl(active ? "Normal" : "Comment"));
            str_free(&label);
            tx += w + 6;
        }
        const char *tab_hint = "Tab / S-Tab";
        const float hw = gfx_measure_text_ex(g_font, tab_hint, g_font_size, 0).x;
        gfx_draw_text_ex(g_font, tab_hint, (GfxVector2){(float)(f.box_x + f.box_w) - hw - 12, f.content_y}, g_font_size, 0,
                         ov_hl("Comment"));
        f.content_y += g_font_size + 10;
    }

    Str prompt_line = str_from_cstr("> ");
    str_append(&prompt_line, str_view(&query));
    ov_draw(str_view(&prompt_line), (GfxVector2){f.content_x, f.content_y}, g_font_size, ov_hl("Normal"));
    {
        const float cx = f.content_x + ov_measure(str_view(&prompt_line), g_font_size);
        gfx_draw_rectangle((int)cx, (int)f.content_y, 2, (int)g_font_size, ov_hl("Normal"));
    }
    str_free(&prompt_line);
    gfx_draw_line(f.box_x + 4, (int)(f.content_y + g_font_size + 6), f.box_x + f.box_w - 4,
                  (int)(f.content_y + g_font_size + 6), ov_hl("PickerBorder"));

    const int list_w = has_preview ? (int)(((float)(f.box_x + f.box_w) - f.content_x) * 0.38f)
                                   : (f.box_x + f.box_w) - (int)f.content_x - 4;
    const float list_y = f.content_y + g_font_size + 14;
    const int line_h = (int)g_font_size + 4;
    const int max_rows = ov_maxi(1, (int)(((float)content_bottom - list_y) / (float)line_h));
    const int start = ov_maxi(0, selected - max_rows + 1);
    gfx_begin_scissor_mode(f.box_x, (int)list_y - 2, list_w, content_bottom - (int)list_y);
    Str display = STR_INIT, data = STR_INIT, key = STR_INIT;
    for (int i = start; i < (int)result_count && i < start + max_rows; i++) {
        const float ry = list_y + (float)((i - start) * line_h);
        if (i == selected) gfx_draw_rectangle(f.box_x + 4, (int)ry - 1, list_w - 8, line_h, ov_hl("PickerSelected"));
        editor_picker_item(ed, false, (size_t)i, &display, &data, &key);
        size_t span_count = 0;
        const PickerHlSpan *spans = editor_picker_item_spans(ed, false, (size_t)i, &span_count);
        const StrView shown = str_view(&display);
        if (span_count == 0) {
            const GfxVector2 pos = {f.content_x, ry};
            bool wide = false;
            for (size_t b = 0; b < shown.len; b++) {
                if ((unsigned char)shown.ptr[b] >= 0x80) {
                    wide = true;
                    break;
                }
            }
            if (wide) {
                ui_draw_text(shown, pos, g_font_size, ov_hl("Normal"), false);
            } else {
                ov_draw(shown, pos, g_font_size, ov_hl("Normal"));
            }
        } else {
            GfxColor *colors = ov_line_colors(shown, spans, span_count, -1);
            ui_picker_draw_colored_run(shown, colors, 0, shown.len, f.content_x, ry);
            free(colors);
        }
    }
    str_free(&display);
    str_free(&data);
    str_free(&key);
    if (result_count == 0) {
        gfx_draw_text_ex(g_font, "-- no matches --", (GfxVector2){f.content_x, list_y}, g_font_size, 0, ov_hl("Comment"));
    }
    gfx_end_scissor_mode();

    if (has_preview) {
        const int div_x = f.box_x + list_w + 6;
        gfx_draw_line(div_x, (int)list_y - 4, div_x, content_bottom - 6, ov_hl("PickerBorder"));
        // The " Preview " caption mep.nvim's preview window carries, at the
        // prompt's row.
        gfx_draw_text_ex(g_font, "Preview", (GfxVector2){(float)(div_x + 10), f.content_y}, g_font_size, 0, ov_hl("Comment"));
        const float px = (float)(div_x + 10);
        const int preview_w = (f.box_x + f.box_w) - div_x - 20;
        gfx_begin_scissor_mode(div_x, (int)list_y - 2, preview_w + 20, content_bottom - (int)list_y);
        if (doc_preview) {
            ov_picker_doc_preview((float)(div_x + 4), list_y - 2.0f, (float)(preview_w + 12), (float)content_bottom - list_y);
        } else if (visual_preview) {
            const StrView info = file.pending_path.len == 0 ? file.info : SV_LIT("Loading preview\xe2\x80\xa6");
            ov_draw(info, (GfxVector2){px, list_y}, g_font_size, ov_hl("Comment"));
            const GfxTexture2D tex = g_picker_file_preview_tex;
            const float top = list_y + (float)line_h;
            const float available_height = (float)content_bottom - top - 8.0f;
            if (tex.id != 0 && available_height > 0.0f) {
                const float width = (float)tex.width;
                const float height = (float)tex.height;
                float scale = 1.0f;
                if ((float)preview_w / width < scale) scale = (float)preview_w / width;
                if (available_height / height < scale) scale = available_height / height;
                const GfxRectangle src = {0, 0, width, height};
                const GfxRectangle dst = {px + ((float)preview_w - width * scale) / 2.0f, top, width * scale, height * scale};
                gfx_draw_texture_pro(tex, src, dst, (GfxVector2){0, 0}, 0.0f, (GfxColor)GFX_WHITE_INIT);
            }
        } else if (swatches) {
            ov_picker_swatches(ed, selected, result_count, px, list_y, line_h);
        } else {
            ov_picker_text_preview(ed, str_view(&preview_text), str_view(&preview_glyph), px, list_y, preview_w,
                                   content_bottom, line_h);
        }
        gfx_end_scissor_mode();
    }
    str_free(&title);
    str_free(&own_hint);
    str_free(&query);
    str_free(&preview_text);
    str_free(&preview_glyph);
    strlist_free(&tabs);
}
