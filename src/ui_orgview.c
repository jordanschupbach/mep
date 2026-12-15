// Org Kanban board and Gantt chart panes, their exports, and the roam
// backlink-graph overlay. See ui_orgview.h.

#include "ui_orgview.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "base/fs.h"
#include "base/mem.h"
#include "editor_bridge.h"
#include "editor_notify.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "gfx/renderer2d.h"
#include "gfx/text.h"
#include "gfx/vecmath.h"
#include "ui_click.h"
#include "ui_globals.h"
#include "ui_overlays.h"
#include "ui_text.h"

static GfxColor orgview_hl(const char *group) { return ui_resolve_hl_group(sv_from_cstr(group)); }

// std::max / std::min with their operand order, and libstdc++'s std::clamp
// (min(max(v, lo), hi); it asserts lo <= hi, which this does not).
static float orgview_maxf(float a, float b) { return (a < b) ? b : a; }
static float orgview_minf(float a, float b) { return (b < a) ? b : a; }
static float orgview_clampf(float v, float lo, float hi) { return orgview_minf(orgview_maxf(v, lo), hi); }
static int orgview_maxi(int a, int b) { return (a < b) ? b : a; }
static int orgview_mini(int a, int b) { return (b < a) ? b : a; }
static int orgview_clampi(int v, int lo, int hi) { return orgview_mini(orgview_maxi(v, lo), hi); }

// PointInRect (ui_click.cpp): half-open on the right/bottom edges.
static bool orgview_point_in_rect(GfxVector2 p, GfxRectangle r) {
    return p.x >= r.x && p.x < r.x + r.width && p.y >= r.y && p.y < r.y + r.height;
}

static const OrgDocHeadline *orgview_headline(const OrgDocOutline *outline, int index) {
    return &outline->headlines.items[(size_t)index];
}

static long long orgview_day(const OrgDocTimestamp *ts) { return org_day_number(ts->year, ts->month, ts->day); }

// A fresh EditorOrgHost per edit, as each Editor::Kanban*/Gantt* method built one.
static EditorOrgHost orgview_host(void) {
    EditorOrgHost host;
    editor_orgview_host(g_ui_editor, &host);
    return host;
}

// The view of a Str as a C string for drawing.
static const char *orgview_cstr(const Str *s) { return str_cstr(s); }

int ui_gantt_row_height(void) { return (int)(g_font_size * 2.0f) + 16; }

void ui_gantt_date_label(const OrgDocTimestamp *date, Str *out) {
    str_clear(out);
    if (!date->present) return;
    char buf[16];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d", date->year, date->month, date->day);
    str_append_cstr(out, buf);
}

static void orgview_append_date_label(Str *out, const OrgDocTimestamp *date) {
    Str label = STR_INIT;
    ui_gantt_date_label(date, &label);
    str_append(out, str_view(&label));
    str_free(&label);
}

const char *ui_gantt_ruler_scale_name(EditorGanttRulerScale scale) {
    switch (scale) {
        case EDITOR_GANTT_DAYS: return "Days";
        case EDITOR_GANTT_MONTHS: return "Months";
        case EDITOR_GANTT_YEARS: return "Years";
    }
    return "Days";
}

int ui_gantt_ruler_height(const GanttSession *sess) {
    // Month cells need a dedicated year band above their labels; the other
    // scales retain the compact one-line ruler.
    return ui_pane_header_height() * (sess->ruler_scale == EDITOR_GANTT_MONTHS ? 2 : 1);
}

const char *ui_gantt_month_abbrev(int month) {
    static const char *const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    return month >= 1 && month <= 12 ? kMonths[month - 1] : "";
}

long long ui_gantt_today_day(void) {
    const time_t now = time(NULL);
    const struct tm *local = localtime(&now);
    return local ? org_day_number(local->tm_year + 1900, local->tm_mon + 1, local->tm_mday) : 0;
}

// std::filesystem::path::replace_extension() on the filename: drops the
// last component's extension (from its last '.', unless that is its first
// byte, or the component is "." or "..").
static size_t orgview_stem_len(StrView path) {
    const StrView base = path_basename(path);
    if (sv_eq_cstr(base, ".") || sv_eq_cstr(base, "..")) return path.len;
    const size_t dot = sv_rfind_char(base, '.');
    if (dot == SV_NPOS || dot == 0) return path.len;
    return (size_t)(base.ptr - path.ptr) + dot;
}

void ui_gantt_export_path(int buffer_id, const char *extension, Str *out) {
    Str filename = STR_INIT;
    editor_buffer_filename(g_ui_editor, buffer_id, &filename);
    if (filename.len == 0) str_set(&filename, SV_LIT("gantt"));
    const StrView name = str_view(&filename);
    str_clear(out);
    str_append(out, sv_make(name.ptr, orgview_stem_len(name)));
    str_append_cstr(out, ".gantt.");
    str_append_cstr(out, extension);
    str_free(&filename);
}

void ui_svg_escape(StrView text, Str *out) {
    for (size_t i = 0; i < text.len; i++) {
        const char c = text.ptr[i];
        switch (c) {
            case '&': str_append_cstr(out, "&amp;"); break;
            case '<': str_append_cstr(out, "&lt;"); break;
            case '>': str_append_cstr(out, "&gt;"); break;
            case '"': str_append_cstr(out, "&quot;"); break;
            default: str_push(out, c); break;
        }
    }
}

void ui_svg_color(GfxColor color, char out[8]) { snprintf(out, 8, "#%02x%02x%02x", color.r, color.g, color.b); }

// The SVG writer's numbers: an ostream's default float formatting is
// printf's %g of the value as a double (checked on 5.6M floats).
static void svg_f(Str *o, float v) { str_appendf(o, "%g", (double)v); }
static void svg_i(Str *o, long long v) { str_appendf(o, "%lld", v); }
static void svg_s(Str *o, const char *s) { str_append_cstr(o, s); }
static void svg_c(Str *o, GfxColor color) {
    char buf[8];
    ui_svg_color(color, buf);
    str_append_cstr(o, buf);
}

// The row (index into rows) of the last row whose headline has :ID: `id`
// (the std::unordered_map id -> headline the C++ built kept the last), or -1.
static int orgview_row_with_id(const OrgDocOutline *outline, const int *rows, size_t row_count, StrView id) {
    for (size_t ri = row_count; ri-- > 0;) {
        const Str *hid = &orgview_headline(outline, rows[ri])->id;
        if (hid->len > 0 && sv_eq(str_view(hid), id)) return (int)ri;
    }
    return -1;
}

// Writes the currently visible Gantt canvas as editable SVG. It deliberately
// uses the session's rendered viewport (rather than inventing pagination), so
// exported grid lines, scale and labels match exactly what the user sees.
bool ui_gantt_export_svg(int buffer_id, const char *path) {
    const GanttSession *sess = editor_gantt_find(g_ui_editor, buffer_id);
    if (!sess || sess->content_w <= 0 || sess->content_h <= 0) return false;
    const int width = (int)sess->content_w, height = (int)sess->content_h;
    const float label_w = sess->label_col_w;
    const float timeline_w = orgview_maxf(0.0f, sess->content_w - label_w);
    const float ruler_h = (float)ui_gantt_ruler_height(sess);
    const int row_h = ui_gantt_row_height();
    const GfxColor bg = orgview_hl("NormalBg"), border = orgview_hl("Border"), accent = orgview_hl("Accent");
    const GfxColor normal = orgview_hl("Normal"), comment = orgview_hl("Comment");
    Str o = STR_INIT;
    svg_s(&o, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"");
    svg_i(&o, width);
    svg_s(&o, "\" height=\"");
    svg_i(&o, height);
    svg_s(&o, "\" viewBox=\"0 0 ");
    svg_i(&o, width);
    svg_s(&o, " ");
    svg_i(&o, height);
    svg_s(&o, "\"><rect width=\"100%\" height=\"100%\" fill=\"");
    svg_c(&o, bg);
    svg_s(&o, "\"/>\n");
    const int visible_days = orgview_maxi(1, (int)(timeline_w / sess->pixels_per_day) + 2);
    for (int i = 0; i < visible_days; ++i) {
        int yy, mm, dd;
        org_date_from_day_number(sess->anchor_day + i, &yy, &mm, &dd);
        const bool month = dd == 1, year = month && mm == 1;
        const bool show = sess->ruler_scale == EDITOR_GANTT_DAYS || (sess->ruler_scale == EDITOR_GANTT_MONTHS && month) ||
                          (sess->ruler_scale == EDITOR_GANTT_YEARS && year);
        if (!show) continue;
        const float gx = label_w + (float)i * sess->pixels_per_day;
        svg_s(&o, "<path d=\"M ");
        svg_f(&o, gx);
        svg_s(&o, " ");
        svg_f(&o, ruler_h);
        svg_s(&o, " V ");
        svg_i(&o, height);
        svg_s(&o, "\" stroke=\"");
        svg_c(&o, sess->ruler_scale == EDITOR_GANTT_DAYS ? border : accent);
        svg_s(&o, "\"/>\n");
        char label[16] = {0};
        if (sess->ruler_scale == EDITOR_GANTT_DAYS && sess->pixels_per_day > 14.0f) snprintf(label, sizeof(label), "%02d", dd);
        if (sess->ruler_scale == EDITOR_GANTT_MONTHS) snprintf(label, sizeof(label), "%04d-%02d", yy, mm);
        if (sess->ruler_scale == EDITOR_GANTT_YEARS) snprintf(label, sizeof(label), "%04d", yy);
        if (*label) {
            svg_s(&o, "<text x=\"");
            svg_f(&o, gx + 2);
            svg_s(&o, "\" y=\"");
            svg_f(&o, ruler_h - 7);
            svg_s(&o, "\" font-family=\"monospace\" font-size=\"12\" fill=\"");
            svg_c(&o, comment);
            svg_s(&o, "\">");
            svg_s(&o, label);
            svg_s(&o, "</text>\n");
        }
    }
    svg_s(&o, "<path d=\"M ");
    svg_f(&o, label_w);
    svg_s(&o, " ");
    svg_f(&o, ruler_h);
    svg_s(&o, " H ");
    svg_i(&o, width);
    svg_s(&o, "\" stroke=\"");
    svg_c(&o, border);
    svg_s(&o, "\"/><path d=\"M ");
    svg_f(&o, label_w);
    svg_s(&o, " 0 V ");
    svg_i(&o, height);
    svg_s(&o, "\" stroke=\"");
    svg_c(&o, border);
    svg_s(&o, "\"/>\n");
    OrgIntArray rows = ARRAY_INIT;
    editor_gantt_rows(sess, &rows);
    const OrgDocOutline *outline = &sess->outline;
    for (size_t ti = 0; ti < rows.len; ti++) {
        const int target_hi = rows.items[ti];
        const OrgDocHeadline *target = orgview_headline(outline, target_hi);
        for (size_t bi = 0; bi < target->blockers.len; bi++) {
            const int source_row = orgview_row_with_id(outline, rows.items, rows.len, str_view(&target->blockers.items[bi]));
            if (source_row < 0) continue;
            const OrgDocHeadline *source = orgview_headline(outline, rows.items[source_row]);
            const long long source_end = source->deadline.present ? orgview_day(&source->deadline) : orgview_day(&source->scheduled);
            const long long target_start = orgview_day(&target->scheduled);
            const float sx = label_w + (float)(source_end - sess->anchor_day) * sess->pixels_per_day;
            const float tx = label_w + (float)(target_start - sess->anchor_day) * sess->pixels_per_day;
            const float sy = ruler_h + (float)source_row * (float)row_h + (float)row_h / 2.0f;
            const float ty = ruler_h + (float)ti * (float)row_h + (float)row_h / 2.0f;
            const float bend = orgview_maxf(sx + 12.0f, tx - 12.0f);
            svg_s(&o, "<path d=\"M ");
            svg_f(&o, sx);
            svg_s(&o, " ");
            svg_f(&o, sy);
            svg_s(&o, " H ");
            svg_f(&o, bend);
            svg_s(&o, " V ");
            svg_f(&o, ty);
            svg_s(&o, " H ");
            svg_f(&o, tx);
            svg_s(&o, "\" fill=\"none\" stroke=\"");
            svg_c(&o, accent);
            svg_s(&o, "\" stroke-width=\"2\"/>\n");
            svg_s(&o, "<path d=\"M ");
            svg_f(&o, tx);
            svg_s(&o, " ");
            svg_f(&o, ty);
            svg_s(&o, " L ");
            svg_f(&o, tx - 7);
            svg_s(&o, " ");
            svg_f(&o, ty - 4);
            svg_s(&o, " L ");
            svg_f(&o, tx - 7);
            svg_s(&o, " ");
            svg_f(&o, ty + 4);
            svg_s(&o, " Z\" fill=\"");
            svg_c(&o, accent);
            svg_s(&o, "\"/>\n");
        }
    }
    Str dates = STR_INIT;
    for (size_t ri = 0; ri < rows.len; ++ri) {
        const OrgDocHeadline *hd = orgview_headline(outline, rows.items[ri]);
        const float row_y = ruler_h + (float)ri * (float)row_h;
        const long long start = orgview_day(&hd->scheduled);
        const float bar_x = label_w + (float)(start - sess->anchor_day) * sess->pixels_per_day;
        const float bar_w = hd->deadline.present
                                ? orgview_maxf(4.0f, (float)(orgview_day(&hd->deadline) - start) * sess->pixels_per_day)
                                : 8.0f;
        str_clear(&dates);
        str_append_cstr(&dates, "Start ");
        orgview_append_date_label(&dates, &hd->scheduled);
        if (hd->deadline.present) {
            str_append_cstr(&dates, "  →  Due ");
            orgview_append_date_label(&dates, &hd->deadline);
        } else {
            str_append_cstr(&dates, "  →  Due —");
        }
        svg_s(&o, "<text x=\"6\" y=\"");
        svg_f(&o, row_y + 16);
        svg_s(&o, "\" font-family=\"monospace\" font-size=\"14\" fill=\"");
        svg_c(&o, normal);
        svg_s(&o, "\">");
        ui_svg_escape(str_view(&hd->title), &o);
        svg_s(&o, "</text><text x=\"6\" y=\"");
        svg_f(&o, row_y + 31);
        svg_s(&o, "\" font-family=\"monospace\" font-size=\"11\" fill=\"");
        svg_c(&o, comment);
        svg_s(&o, "\">");
        ui_svg_escape(str_view(&dates), &o);
        svg_s(&o, "</text>\n");
        svg_s(&o, "<rect x=\"");
        svg_f(&o, bar_x);
        svg_s(&o, "\" y=\"");
        svg_f(&o, row_y + 5);
        svg_s(&o, "\" width=\"");
        svg_f(&o, bar_w);
        svg_s(&o, "\" height=\"");
        svg_i(&o, row_h - 10);
        svg_s(&o, "\" rx=\"2\" fill=\"");
        svg_c(&o, hd->is_done_keyword ? comment : accent);
        svg_s(&o, "\"/>\n");
    }
    svg_s(&o, "</svg>\n");
    const bool ok = fs_write_file(path, str_view(&o));
    str_free(&dates);
    array_free(&rows);
    str_free(&o);
    return ok;
}

bool ui_export_jpeg_pdf(GfxImage image, const char *path) {
    // ExportImageToMemory in raylib 5 only implements PNG, even when the
    // regular file exporter supports JPEG. Use a short-lived JPEG next to
    // the destination and embed its bytes in the PDF, then remove it.
    Str jpeg_path = str_from_cstr(path);
    str_append_cstr(&jpeg_path, ".mep-export.jpg");
    if (!gfx_export_image(image, str_cstr(&jpeg_path))) {
        str_free(&jpeg_path);
        return false;
    }
    Str jpeg = STR_INIT;
    if (!fs_read_file(str_cstr(&jpeg_path), &jpeg)) str_clear(&jpeg);
    fs_remove(str_cstr(&jpeg_path));
    str_free(&jpeg_path);
    if (jpeg.len == 0) {
        str_free(&jpeg);
        return false;
    }
    const int bytes = (int)jpeg.len;
    const int width = image.width, height = image.height;
    Str objects = STR_INIT;
    long long offsets[5];
    size_t offset_count = 0;
    // One numbered PDF object, its byte offset recorded for the xref table.
#define ORGVIEW_PDF_OBJECT(id, ...)                       \
    do {                                                  \
        offsets[offset_count++] = (long long)objects.len; \
        str_appendf(&objects, "%d 0 obj\n", (id));        \
        str_appendf(&objects, __VA_ARGS__);               \
        str_append_cstr(&objects, "\nendobj\n");          \
    } while (0)
    ORGVIEW_PDF_OBJECT(1, "%s", "<< /Type /Catalog /Pages 2 0 R >>");
    ORGVIEW_PDF_OBJECT(2, "%s", "<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    ORGVIEW_PDF_OBJECT(3, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %d %d] /Resources << /XObject << /Im0 4 0 R >> >> /Contents 5 0 R >>",
                       width, height);
    offsets[offset_count++] = (long long)objects.len;
    str_appendf(&objects,
                "4 0 obj\n<< /Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /DeviceRGB /BitsPerComponent 8 "
                "/Filter /DCTDecode /Length %d >>\nstream\n",
                width, height, bytes);
    str_append_n(&objects, jpeg.ptr, (size_t)bytes);
    str_append_cstr(&objects, "\nendstream\nendobj\n");
    // The JPEG stream emitted by raylib is already oriented for PDF image
    // painting; using a positive Y scale avoids vertically flipping it.
    Str content = str_printf("q\n%d 0 0 %d 0 0 cm\n/Im0 Do\nQ\n", width, height);
    ORGVIEW_PDF_OBJECT(5, "<< /Length %zu >>\nstream\n%sendstream", content.len, str_cstr(&content));
#undef ORGVIEW_PDF_OBJECT
    static const char kHeader[] = "%PDF-1.4\n";
    const long long header_len = (long long)(sizeof(kHeader) - 1);
    Str out = STR_INIT;
    str_append_cstr(&out, kHeader);
    str_append(&out, str_view(&objects));
    const long long xref = header_len + (long long)objects.len;
    str_append_cstr(&out, "xref\n0 6\n0000000000 65535 f \n");
    for (size_t i = 0; i < offset_count; i++) str_appendf(&out, "%010lld 00000 n \n", offsets[i] + header_len);
    str_append_cstr(&out, "trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n");
    str_appendf(&out, "%lld", xref);
    // Written through an ostream, so the "%%" is literal.
    str_append_cstr(&out, "\n%%EOF\n");
    const bool ok = fs_write_file(path, str_view(&out));
    str_free(&out);
    str_free(&content);
    str_free(&objects);
    str_free(&jpeg);
    return ok;
}

void ui_gantt_export_raster(int buffer_id, const char *extension) {
    const GanttSession *sess = editor_gantt_find(g_ui_editor, buffer_id);
    if (!sess) return;
    GfxImage image = gfx_load_image_from_screen();
    gfx_image_crop(&image, (GfxRectangle){sess->content_x, sess->content_y, sess->content_w, sess->content_h});
    Str path = STR_INIT;
    ui_gantt_export_path(buffer_id, extension, &path);
    const bool ok = strcmp(extension, "pdf") == 0 ? ui_export_jpeg_pdf(image, str_cstr(&path))
                                                  : gfx_export_image(image, str_cstr(&path));
    gfx_unload_image(image);
    Str msg = str_from_cstr(ok ? "Exported Gantt to " : "Gantt export failed: ");
    str_append(&msg, str_view(&path));
    editor_status_set(g_ui_editor, str_view(&msg));
    str_free(&msg);
    str_free(&path);
}

// --- Roam backlink graph -----------------------------------------------------
//
// Roam backlink-graph view (NVIM_PARITY_PLAN.md Phase 37's flagged "no
// fuzzy backlink-graph visualization" gap, closed). A real 2D node-link
// diagram, but a deliberately scoped-down one: a deterministic ring
// layout, not a force-directed physics simulation -- see the writeup above
// Editor::OpenRoamGraph in editor.cpp and NVIM_PARITY_PLAN.md's Phase 37
// section for why. Hop 0 (the note the view opened on) sits dead center;
// hop-1 nodes (its direct links + direct backlinks) ring it at radius r1;
// hop-2 nodes (links/backlinks of those) ring it at radius r2. Recomputed
// fresh every frame -- node counts here are small (a few dozen at most,
// per the Lua side's hop-2 cap), so there's no need to cache it.

void ui_roam_graph_positions(const int *hops, size_t count, float cx, float cy, float r1, float r2, GfxVector2 *pos) {
    const float kTwoPi = 6.28318530718f;
    size_t hop1 = 0, hop2 = 0;
    for (size_t i = 0; i < count; i++) {
        pos[i] = (GfxVector2){cx, cy};
        if (hops[i] == 1) hop1++;
        else if (hops[i] >= 2) hop2++;
    }
    size_t k1 = 0, k2 = 0;
    for (size_t i = 0; i < count; i++) {
        if (hops[i] == 1) {
            const float ang = kTwoPi * (float)k1++ / (float)hop1;
            pos[i] = (GfxVector2){cx + r1 * cosf(ang), cy + r1 * sinf(ang)};
        } else if (hops[i] >= 2) {
            const float ang = kTwoPi * (float)k2++ / (float)hop2;
            pos[i] = (GfxVector2){cx + r2 * cosf(ang), cy + r2 * sinf(ang)};
        }
    }
}

void ui_roam_graph_draw_overlay(void) {
    EditorState *ed = g_ui_editor;
    const int box_w = orgview_mini(gfx_get_screen_width() - 60, 1100);
    const int box_h = orgview_mini(gfx_get_screen_height() - 60, 780);
    const UiFloatFrame f = ui_float_frame(box_w, box_h, editor_roam_graph_title(ed), -1, true);

    Str prompt_line = str_from_cstr("/ ");
    {
        Str query = STR_INIT;
        editor_roam_graph_query(ed, &query);
        str_append(&prompt_line, str_view(&query));
        str_free(&query);
    }
    gfx_draw_text_ex(g_font, str_cstr(&prompt_line), (GfxVector2){f.content_x, f.content_y}, g_font_size, 0, orgview_hl("Normal"));
    {
        const float cx = f.content_x + gfx_measure_text_ex(g_font, str_cstr(&prompt_line), g_font_size, 0).x;
        gfx_draw_rectangle((int)cx, (int)f.content_y, 2, (int)g_font_size, orgview_hl("Normal"));
    }
    str_free(&prompt_line);
    const float divider_y = f.content_y + g_font_size + 6;
    gfx_draw_line(f.box_x + 4, (int)divider_y, f.box_x + f.box_w - 4, (int)divider_y, orgview_hl("PickerBorder"));

    const size_t count = editor_roam_graph_node_count(ed);
    if (count == 0) {
        gfx_draw_text_ex(g_font, "-- no linked notes --", (GfxVector2){f.content_x, divider_y + 14}, g_font_size, 0,
                         orgview_hl("Comment"));
        return;
    }

    const float area_top = divider_y + 8;
    const float area_bottom = (float)(f.box_y + f.box_h) - 10;
    const float area_left = (float)f.box_x + 10;
    const float area_right = (float)(f.box_x + f.box_w) - 10;
    const float cx = (area_left + area_right) / 2.0f;
    const float cy = (area_top + area_bottom) / 2.0f;
    float max_r = orgview_minf(area_right - area_left, area_bottom - area_top) / 2.0f - 40.0f;
    max_r = orgview_maxf(max_r, 60.0f);
    const float r1 = max_r * 0.5f;
    const float r2 = max_r;

    int *hops = xmalloc(count * sizeof *hops);
    for (size_t i = 0; i < count; i++) hops[i] = editor_roam_graph_node_hop(ed, i);
    GfxVector2 *pos = xmalloc(count * sizeof *pos);
    ui_roam_graph_positions(hops, count, cx, cy, r1, r2, pos);
    int *filtered = xmalloc(count * sizeof *filtered);
    const size_t filtered_count = editor_roam_graph_filtered(ed, filtered);
    bool *visible = xcalloc(count, sizeof *visible);
    for (size_t k = 0; k < filtered_count; k++) visible[(size_t)filtered[k]] = true;
    int selected_idx = -1;
    if (ed->roam_graph_selected_ >= 0 && ed->roam_graph_selected_ < (int)filtered_count) {
        selected_idx = filtered[(size_t)ed->roam_graph_selected_];
    }

    // Edges first, so nodes/labels draw on top of them.
    const GfxColor edge_color = orgview_hl("PickerBorder");
    const GfxColor edge_dim = gfx_fade(edge_color, 0.25f);
    const size_t edge_count = editor_roam_graph_edge_count(ed);
    for (size_t k = 0; k < edge_count; k++) {
        int a, b;
        editor_roam_graph_edge(ed, k, &a, &b);
        if (a < 0 || a >= (int)count || b < 0 || b >= (int)count) continue;
        const bool both_visible = visible[(size_t)a] && visible[(size_t)b];
        gfx_draw_line_ex(pos[(size_t)a], pos[(size_t)b], both_visible ? 1.6f : 1.0f, both_visible ? edge_color : edge_dim);
    }

    const GfxColor normal_c = orgview_hl("Normal");
    const GfxColor center_c = orgview_hl("PickerTitle");
    const GfxColor dim_c = orgview_hl("Comment");
    const GfxColor select_c = orgview_hl("PickerSelected");
    const GfxColor border_c = orgview_hl("FloatBorder");
    const float label_size = orgview_maxf(10.0f, g_font_size * 0.8f);

    // The fuzzy filter narrows which nodes are *highlighted* rather than
    // which are drawn at all (see RoamGraphFilteredIndices' own comment):
    // a node that doesn't match the current query dims to `dim_c` instead
    // of disappearing, so the ring layout (and the edges touching it)
    // stays legible as you type instead of reflowing every keystroke.
    Str label = STR_INIT;
    for (size_t i = 0; i < count; i++) {
        const bool is_center = hops[i] == 0;
        const bool is_visible = visible[i];
        const float radius = is_center ? 10.0f : (hops[i] == 1 ? 7.0f : 5.0f);
        const GfxColor fill = !is_visible ? dim_c : (is_center ? center_c : normal_c);
        if ((int)i == selected_idx) gfx_draw_circle_v(pos[i], radius + 5.0f, gfx_fade(select_c, 0.85f));
        gfx_draw_circle_v(pos[i], radius, fill);
        gfx_draw_circle_lines((int)pos[i].x, (int)pos[i].y, radius, border_c);

        const StrView title = editor_roam_graph_node_title(ed, i);
        str_set(&label, title.len == 0 ? editor_roam_graph_node_path(ed, i) : title);
        if (label.len > 22) {
            str_truncate(&label, 21);
            str_append_cstr(&label, "...");
        }
        const GfxVector2 msz = gfx_measure_text_ex(g_font, str_cstr(&label), label_size, 0);
        const GfxVector2 lp = {pos[i].x - msz.x / 2.0f, pos[i].y + radius + 3.0f};
        const GfxColor text_c = !is_visible ? dim_c : ((int)i == selected_idx ? select_c : normal_c);
        gfx_draw_text_ex(g_font, str_cstr(&label), lp, label_size, 0, text_c);
    }
    str_free(&label);
    free(visible);
    free(filtered);
    free(pos);
    free(hops);
}

// --- Click actions -------------------------------------------------------------

typedef enum OrgViewAct {
    ORGVIEW_ADD_COLUMN,
    ORGVIEW_COLUMN_MENU,
    ORGVIEW_RENAME_COLUMN,
    ORGVIEW_DELETE_COLUMN,
    ORGVIEW_KANBAN_CARD,
    ORGVIEW_KANBAN_BACKGROUND,
    ORGVIEW_GANTT_ROW,
    ORGVIEW_GANTT_BACKGROUND,
} OrgViewAct;

// A click action's context; a column rename carries the column's name
// (NUL-terminated) right after it.
typedef struct OrgViewActCtx {
    OrgViewAct act;
    int pane_id, column, row;
} OrgViewActCtx;

static void orgview_add_column_done(void *ctx, StrView name) {
    (void)ctx;
    if (name.len == 0) return;
    const EditorOrgHost host = orgview_host();
    editor_kanban_add_column(g_ui_editor, &host, name);
}

static void orgview_rename_column_done(void *ctx, StrView name) {
    if (name.len == 0) return;
    const EditorOrgHost host = orgview_host();
    editor_kanban_rename_column(g_ui_editor, &host, (int)(intptr_t)ctx, name);
}

static void orgview_close_column_menu(void) {
    g_kanban_col_menu_buffer = -1;
    g_kanban_col_menu_col = -1;
}

static void orgview_run(void *ctx) {
    const OrgViewActCtx *c = ctx;
    EditorState *ed = g_ui_editor;
    editor_pane_focus(ed, c->pane_id);
    switch (c->act) {
        case ORGVIEW_ADD_COLUMN: {
            // Adds the entered name as a new kanban column, unless the prompt was left empty.
            const EditorPromptCallback cb = {orgview_add_column_done, NULL, NULL};
            editor_prompt_begin_native(ed, "New column name", "", cb);
            break;
        }
        case ORGVIEW_COLUMN_MENU: {
            const int buffer_id = editor_current_buffer_id(ed);
            if (g_kanban_col_menu_buffer == buffer_id && g_kanban_col_menu_col == c->column) {
                orgview_close_column_menu();
            } else {
                g_kanban_col_menu_buffer = buffer_id;
                g_kanban_col_menu_col = c->column;
            }
            break;
        }
        case ORGVIEW_RENAME_COLUMN: {
            orgview_close_column_menu();
            // Renames the column to the entered text, unless the prompt was left empty.
            const EditorPromptCallback cb = {orgview_rename_column_done, (void *)(intptr_t)c->column, NULL};
            editor_prompt_begin_native(ed, "Rename column", (const char *)(c + 1), cb);
            break;
        }
        case ORGVIEW_DELETE_COLUMN: {
            orgview_close_column_menu();
            const EditorOrgHost host = orgview_host();
            editor_kanban_delete_column(ed, &host, c->column);
            break;
        }
        case ORGVIEW_KANBAN_CARD: {
            KanbanSession *s = editor_kanban_find(ed, editor_current_buffer_id(ed));
            if (s) {
                s->focused_column = c->column;
                s->focused_row = c->row;
            }
            break;
        }
        case ORGVIEW_KANBAN_BACKGROUND: orgview_close_column_menu(); break;
        case ORGVIEW_GANTT_ROW: {
            GanttSession *s = editor_gantt_find(ed, editor_current_buffer_id(ed));
            if (s) s->focused_row = c->row;
            break;
        }
        case ORGVIEW_GANTT_BACKGROUND: break;
    }
}

static void orgview_register(GfxRectangle rect, OrgViewAct act, int pane_id, int column, int row) {
    const OrgViewActCtx c = {act, pane_id, column, row};
    ui_click_register(rect, ui_action_with_data(orgview_run, &c, sizeof c));
}

static void orgview_register_named(GfxRectangle rect, OrgViewAct act, int pane_id, int column, StrView name) {
    const size_t size = sizeof(OrgViewActCtx) + name.len + 1;
    OrgViewActCtx *c = xcalloc(1, size);
    c->act = act;
    c->pane_id = pane_id;
    c->column = column;
    c->row = 0;
    if (name.len) memcpy(c + 1, name.ptr, name.len);
    ui_click_register(rect, ui_action_with_data(orgview_run, c, size));
    free(c);
}

// --- Kanban board / Gantt chart panes ---------------------------------------
//
// Rendering only -- these never mutate KanbanSession/GanttSession's outline
// or the buffer's lines directly (aside from the content_x/y/w/h geometry
// cache they refresh every frame for ui_kanban_update_mouse/
// ui_gantt_update_mouse, called once per frame from the same site
// UpdatePaneMouseInteraction() is). A card/bar click that doesn't cross the
// drag threshold registers its own plain click region (focus + set focused
// card/row); an actual drag past the threshold is entirely the update
// functions' job, since they alone see mouse state across frames.

void ui_kanban_draw(int pane_id, int buffer_id, float x, float y, float w, float h, bool is_active) {
    EditorState *ed = g_ui_editor;
    KanbanSession *sess = editor_kanban_find(ed, buffer_id);
    if (!sess) return;
    sess->content_x = x;
    sess->content_y = y;
    sess->content_w = w;
    sess->content_h = h;

    StrList columns = STRLIST_INIT;
    editor_kanban_columns(sess, &columns);
    gfx_begin_scissor_mode((int)x, (int)y, (int)w, (int)h);
    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, orgview_hl("NormalBg"));
    const int header_h = ui_pane_header_height();
    // A toolbar row above the per-column headers -- "+ New Card" (a
    // draggable chip, hit-tested directly by ui_kanban_update_mouse rather
    // than a click region, since a drag needs continuous button-down
    // polling) and "+ Column" (a plain click). Pushes everything below down
    // by one extra header_h; ui_kanban_update_mouse mirrors this offset.
    gfx_draw_rectangle((int)x, (int)y, (int)w, header_h, orgview_hl("MenuBar"));
    sess->new_card_chip_x = x + 8;
    sess->new_card_chip_y = y + 4;
    sess->new_card_chip_w = 120;
    sess->new_card_chip_h = (float)header_h - 8;
    const bool new_card_being_dragged = sess->dragging && sess->drag_threshold_passed && sess->drag_is_new_card;
    if (!new_card_being_dragged) {
        const GfxRectangle chip_rect = {sess->new_card_chip_x, sess->new_card_chip_y, sess->new_card_chip_w, sess->new_card_chip_h};
        gfx_draw_rectangle_rec(chip_rect, orgview_hl("CursorLine"));
        gfx_draw_rectangle_lines_ex(chip_rect, 1, orgview_hl("Border"));
        gfx_draw_text_ex(g_font, "+ New Card", (GfxVector2){chip_rect.x + 6, chip_rect.y + 3}, g_font_size * 0.9f, 0,
                         orgview_hl("Normal"));
    }
    const GfxRectangle add_col_rect = {sess->new_card_chip_x + sess->new_card_chip_w + 8, y + 4, 90, (float)header_h - 8};
    gfx_draw_rectangle_rec(add_col_rect, orgview_hl("CursorLine"));
    gfx_draw_rectangle_lines_ex(add_col_rect, 1, orgview_hl("Border"));
    gfx_draw_text_ex(g_font, "+ Column", (GfxVector2){add_col_rect.x + 6, add_col_rect.y + 3}, g_font_size * 0.9f, 0,
                     orgview_hl("Normal"));
    // Focuses this pane and prompts for a new column name, adding it to the board on confirm.
    orgview_register(add_col_rect, ORGVIEW_ADD_COLUMN, pane_id, 0, 0);

    const float col_header_y = y + (float)header_h;
    float col_x = x;
    OrgIntArray cards = ARRAY_INIT;
    Str text = STR_INIT;
    for (int ci = 0; ci < (int)columns.len; ci++) {
        const float col_w = (float)UI_KANBAN_COLUMN_WIDTH;
        cards.len = 0;
        editor_kanban_cards_in_column(sess, ci, &cards);

        const bool column_being_dragged =
            sess->dragging && sess->drag_threshold_passed && sess->drag_is_column && sess->drag_column_index == ci;
        gfx_draw_rectangle((int)col_x, (int)col_header_y, (int)col_w - 4, header_h,
                           orgview_hl(column_being_dragged ? "CursorLine" : "MenuBar"));
        const Str *col_name = &columns.items[(size_t)ci];
        str_set(&text, str_view(col_name));
        str_appendf(&text, " (%zu)", cards.len);
        gfx_begin_scissor_mode((int)col_x, (int)col_header_y, (int)col_w - 24, header_h);
        gfx_draw_text_ex(g_font, str_cstr(&text), (GfxVector2){col_x + 6, col_header_y + 4}, g_font_size, 0, orgview_hl("Normal"));
        gfx_end_scissor_mode();
        if (ci > 0) gfx_draw_line((int)col_x, (int)y, (int)col_x, (int)(y + h), orgview_hl("Border"));
        // Column menu ("..." -> Rename/Delete).
        const GfxRectangle kebab_rect = {col_x + col_w - 24, col_header_y + 4, 18, (float)header_h - 8};
        gfx_draw_text_ex(g_font, "...", (GfxVector2){kebab_rect.x + 2, kebab_rect.y}, g_font_size, 0, orgview_hl("Comment"));
        // Focuses this pane and toggles the rename/delete popup menu for this column.
        orgview_register(kebab_rect, ORGVIEW_COLUMN_MENU, pane_id, ci, 0);
        if (g_kanban_col_menu_buffer == buffer_id && g_kanban_col_menu_col == ci) {
            const int item_h = ui_menu_item_height();
            const GfxRectangle popup_rect = {col_x, col_header_y + (float)header_h, 130, (float)item_h * 2};
            gfx_draw_rectangle_rec(popup_rect, orgview_hl("MenuBar"));
            gfx_draw_rectangle_lines_ex(popup_rect, 1, orgview_hl("Border"));
            const GfxRectangle rename_row = {col_x, col_header_y + (float)header_h, 130, (float)item_h};
            const GfxRectangle delete_row = {col_x, col_header_y + (float)(header_h + item_h), 130, (float)item_h};
            gfx_draw_text_ex(g_font, "Rename", (GfxVector2){rename_row.x + 8, rename_row.y + 4}, g_font_size, 0, orgview_hl("Normal"));
            gfx_draw_text_ex(g_font, "Delete", (GfxVector2){delete_row.x + 8, delete_row.y + 4}, g_font_size, 0, orgview_hl("Normal"));
            // Closes the column menu and prompts to rename this column, applying the new name on confirm.
            orgview_register_named(rename_row, ORGVIEW_RENAME_COLUMN, pane_id, ci, str_view(col_name));
            // Closes the column menu and deletes this column.
            orgview_register(delete_row, ORGVIEW_DELETE_COLUMN, pane_id, ci, 0);
        }

        float card_y = y + (float)(header_h * 2) + UI_KANBAN_CARD_GAP;
        for (int ri = 0; ri < (int)cards.len; ri++) {
            const int hi = cards.items[(size_t)ri];
            const OrgDocHeadline *hd = orgview_headline(&sess->outline, hi);
            const bool is_focused =
                is_active && ci == sess->focused_column && ri == sess->focused_row && ed->mode_ == EDITOR_MODE_KANBAN_NORMAL;
            const bool is_being_dragged = sess->dragging && sess->drag_threshold_passed && sess->drag_headline_index == hi;

            const GfxRectangle card_rect = {col_x + 4, card_y, col_w - 12, (float)UI_KANBAN_CARD_HEIGHT};
            if (!is_being_dragged) {
                gfx_draw_rectangle_rec(card_rect, orgview_hl(is_focused ? "Visual" : "CursorLine"));
                if (is_focused) gfx_draw_rectangle_lines_ex(card_rect, 2, orgview_hl("BorderActive"));

                const bool editing_this =
                    sess->editing && sess->editing_headline_index == hi && ed->mode_ == EDITOR_MODE_KANBAN_INSERT;
                const Str *title_text = editing_this ? &sess->edit_buffer : &hd->title;
                Str prio = STR_INIT;
                if (hd->priority) str_appendf(&prio, "[#%c] ", hd->priority);
                str_set(&text, str_view(&prio));
                str_append(&text, str_view(title_text));
                // Clipped to the card's own rect -- a title longer than the
                // column is wide would otherwise bleed into the next
                // column rather than just being cut off.
                gfx_begin_scissor_mode((int)card_rect.x, (int)card_rect.y, (int)card_rect.width, (int)card_rect.height);
                gfx_draw_text_ex(g_font, str_cstr(&text), (GfxVector2){card_rect.x + 6, card_rect.y + 4}, g_font_size, 0,
                                 orgview_hl("Normal"));
                if (hd->tags.len > 0) {
                    str_clear(&text);
                    for (size_t t = 0; t < hd->tags.len; t++) {
                        str_push(&text, ':');
                        str_append(&text, str_view(&hd->tags.items[t]));
                    }
                    str_push(&text, ':');
                    gfx_draw_text_ex(g_font, str_cstr(&text), (GfxVector2){card_rect.x + 6, card_rect.y + 4 + g_font_size + 4},
                                     g_font_size * 0.85f, 0, orgview_hl("Comment"));
                }
                if (editing_this && is_active) {
                    const size_t cursor = (size_t)sess->edit_cursor;
                    const size_t n = sess->edit_buffer.len < cursor ? sess->edit_buffer.len : cursor;
                    str_set(&text, str_view(&prio));
                    str_append(&text, sv_make(sess->edit_buffer.ptr, n));
                    const float cx = card_rect.x + 6 + gfx_measure_text_ex(g_font, str_cstr(&text), g_font_size, 0).x;
                    gfx_draw_rectangle((int)cx, (int)(card_rect.y + 4), 2, (int)g_font_size, orgview_hl("Normal"));
                }
                gfx_end_scissor_mode();
                str_free(&prio);

                // Focuses this pane and sets the focused column/row to this card.
                orgview_register(card_rect, ORGVIEW_KANBAN_CARD, pane_id, ci, ri);
            }
            card_y += UI_KANBAN_CARD_HEIGHT + UI_KANBAN_CARD_GAP;
        }

        // Drop-target preview strip while a card is dragged over this column.
        if (sess->dragging && sess->drag_threshold_passed && !sess->drag_is_column && sess->drop_column == ci) {
            const float preview_y = y + (float)(header_h * 2 + UI_KANBAN_CARD_GAP) +
                                    (float)(sess->drop_row * (UI_KANBAN_CARD_HEIGHT + UI_KANBAN_CARD_GAP)) -
                                    (float)UI_KANBAN_CARD_GAP / 2.0f;
            gfx_draw_rectangle((int)(col_x + 4), (int)preview_y, (int)(col_w - 12), 3, orgview_hl("Accent"));
        }

        col_x += col_w;
    }
    str_free(&text);
    array_free(&cards);

    // A column target is a gap, not another column: the vertical marker
    // makes it unambiguous whether the release will insert before or after
    // the header under the pointer.
    if (sess->dragging && sess->drag_threshold_passed && sess->drag_is_column && sess->column_drop_slot >= 0 &&
        sess->column_drop_slot <= (int)columns.len) {
        const float marker_x = x + (float)(sess->column_drop_slot * UI_KANBAN_COLUMN_WIDTH);
        gfx_draw_rectangle((int)marker_x - 2, (int)col_header_y, 4, header_h, orgview_hl("Accent"));
    }

    // The dragged card (or new-card ghost) itself, following the live mouse
    // position.
    if (sess->dragging && sess->drag_threshold_passed && !sess->drag_is_column) {
        const char *ghost_title = "New card";
        bool have_title = sess->drag_is_new_card;
        if (!have_title && sess->drag_headline_index >= 0 && sess->drag_headline_index < (int)sess->outline.headlines.len) {
            ghost_title = str_cstr(&orgview_headline(&sess->outline, sess->drag_headline_index)->title);
            have_title = true;
        }
        if (have_title) {
            const GfxVector2 mouse = gfx_get_mouse_position();
            const GfxRectangle card_rect = {mouse.x - 20, mouse.y - 12, (float)UI_KANBAN_COLUMN_WIDTH - 12,
                                            (float)UI_KANBAN_CARD_HEIGHT};
            gfx_draw_rectangle_rec(card_rect, orgview_hl("Visual"));
            gfx_draw_rectangle_lines_ex(card_rect, 2, orgview_hl("Accent"));
            gfx_begin_scissor_mode((int)card_rect.x, (int)card_rect.y, (int)card_rect.width, (int)card_rect.height);
            gfx_draw_text_ex(g_font, ghost_title, (GfxVector2){card_rect.x + 6, card_rect.y + 4}, g_font_size, 0, orgview_hl("Normal"));
            gfx_end_scissor_mode();
        }
    }
    if (sess->dragging && sess->drag_threshold_passed && sess->drag_is_column && sess->drag_column_index >= 0 &&
        sess->drag_column_index < (int)columns.len) {
        const GfxVector2 mouse = gfx_get_mouse_position();
        const GfxRectangle header_ghost = {mouse.x - 20, mouse.y - (float)header_h / 2, (float)UI_KANBAN_COLUMN_WIDTH - 4,
                                           (float)header_h};
        gfx_draw_rectangle_rec(header_ghost, orgview_hl("Visual"));
        gfx_draw_rectangle_lines_ex(header_ghost, 2, orgview_hl("Accent"));
        gfx_draw_text_ex(g_font, orgview_cstr(&columns.items[(size_t)sess->drag_column_index]),
                         (GfxVector2){header_ghost.x + 6, header_ghost.y + 4}, g_font_size, 0, orgview_hl("Normal"));
    }

    // Lowest-priority fallback: focus the pane and dismiss any open column
    // menu on a click that missed everything more specific above
    // (registered last, so first-match-wins ordering still gives every
    // card/button/popup-row its own click priority -- see DrawPane's own
    // kanban_or_gantt_active exclusion comment for why the generic
    // pane-body catch-all is skipped there instead of double-registering).
    orgview_register((GfxRectangle){x, y, w, h}, ORGVIEW_KANBAN_BACKGROUND, pane_id, 0, 0);

    gfx_end_scissor_mode();
    strlist_free(&columns);
}

void ui_gantt_draw_dependencies(const GanttSession *sess, const int *rows, size_t row_count, float timeline_x, float y,
                                int row_h, float ruler_h) {
    const GfxColor arrow_color = gfx_fade(orgview_hl("Accent"), 0.8f);
    for (size_t ti = 0; ti < row_count; ti++) {
        const OrgDocHeadline *target = orgview_headline(&sess->outline, rows[ti]);
        for (size_t bi = 0; bi < target->blockers.len; bi++) {
            const int source_row = orgview_row_with_id(&sess->outline, rows, row_count, str_view(&target->blockers.items[bi]));
            if (source_row < 0) continue;  // dependency outside this Gantt view
            const OrgDocHeadline *source = orgview_headline(&sess->outline, rows[source_row]);
            const long long source_end = source->deadline.present ? orgview_day(&source->deadline) : orgview_day(&source->scheduled);
            const long long target_start = orgview_day(&target->scheduled);
            const float sx = timeline_x + (float)(source_end - sess->anchor_day) * sess->pixels_per_day;
            const float tx = timeline_x + (float)(target_start - sess->anchor_day) * sess->pixels_per_day;
            const float sy = y + ruler_h + (float)(source_row * row_h) + (float)row_h / 2.0f;
            const float ty = y + ruler_h + (float)((int)ti * row_h) + (float)row_h / 2.0f;
            const float bend = orgview_maxf(sx + 12.0f, tx - 12.0f);
            gfx_draw_line_ex((GfxVector2){sx, sy}, (GfxVector2){bend, sy}, 2, arrow_color);
            gfx_draw_line_ex((GfxVector2){bend, sy}, (GfxVector2){bend, ty}, 2, arrow_color);
            gfx_draw_line_ex((GfxVector2){bend, ty}, (GfxVector2){tx, ty}, 2, arrow_color);
            gfx_draw_triangle((GfxVector2){tx, ty}, (GfxVector2){tx - 7, ty - 4}, (GfxVector2){tx - 7, ty + 4}, arrow_color);
        }
    }
}

// The date fields of a timestamp (what the bars are drawn from).
typedef struct OrgViewDate {
    bool present;
    int year, month, day;
} OrgViewDate;

static OrgViewDate orgview_date(const OrgDocTimestamp *ts) {
    const OrgViewDate d = {ts->present, ts->year, ts->month, ts->day};
    return d;
}

static OrgViewDate orgview_shifted(const OrgDocTimestamp *ts, int delta_days) {
    OrgDocTimestamp out;
    org_timestamp_init(&out);
    org_shift_timestamp(ts, delta_days, &out);
    const OrgViewDate d = orgview_date(&out);
    org_timestamp_free(&out);
    return d;
}

static bool orgview_has_children(const OrgDocOutline *outline, int hi) {
    for (size_t i = 0; i < outline->headlines.len; i++) {
        if (outline->headlines.items[i].parent_index == hi) return true;
    }
    return false;
}

void ui_gantt_draw(int pane_id, int buffer_id, float x, float y, float w, float h, bool is_active) {
    EditorState *ed = g_ui_editor;
    GanttSession *sess = editor_gantt_find(ed, buffer_id);
    if (!sess) return;
    sess->content_x = x;
    sess->content_y = y;
    sess->content_w = w;
    sess->content_h = h;

    OrgIntArray rows = ARRAY_INIT;
    editor_gantt_rows(sess, &rows);
    gfx_begin_scissor_mode((int)x, (int)y, (int)w, (int)h);
    gfx_draw_rectangle((int)x, (int)y, (int)w, (int)h, orgview_hl("NormalBg"));

    const float label_w = sess->label_col_w;
    const float timeline_x = x + label_w;
    const float timeline_w = orgview_maxf(0.0f, w - label_w);
    const float ruler_h = (float)ui_gantt_ruler_height(sess);
    const int row_h = ui_gantt_row_height();

    const int visible_days = orgview_maxi(1, (int)(timeline_w / sess->pixels_per_day) + 2);
    if (sess->ruler_scale == EDITOR_GANTT_MONTHS) {
        int anchor_year, anchor_month, anchor_date;
        org_date_from_day_number(sess->anchor_day, &anchor_year, &anchor_month, &anchor_date);
        const long long last_day = sess->anchor_day + visible_days;
        long long month_start = org_day_number(anchor_year, anchor_month, 1);
        for (int yy = anchor_year, mm = anchor_month; month_start <= last_day;) {
            int next_year = yy, next_month = mm + 1;
            if (next_month == 13) {
                next_month = 1;
                next_year++;
            }
            const long long next_start = org_day_number(next_year, next_month, 1);
            const float gx = timeline_x + (float)(month_start - sess->anchor_day) * sess->pixels_per_day;
            const float next_x = timeline_x + (float)(next_start - sess->anchor_day) * sess->pixels_per_day;
            gfx_draw_line((int)gx, (int)y, (int)gx, (int)(y + h), orgview_hl("Accent"));
            const char *month_name = ui_gantt_month_abbrev(mm);
            const float month_text_w = gfx_measure_text_ex(g_font, month_name, g_font_size * 0.8f, 0).x;
            gfx_draw_text_ex(g_font, month_name,
                             (GfxVector2){(gx + next_x - month_text_w) / 2.0f, y + (float)ui_pane_header_height() + 4},
                             g_font_size * 0.8f, 0, orgview_hl("Comment"));
            yy = next_year;
            mm = next_month;
            month_start = next_start;
        }
        // The year-cell loop starts one January before the viewport, so a
        // partially visible current year still gets a centered label.
        for (int yy = anchor_year; org_day_number(yy, 1, 1) <= last_day; ++yy) {
            const long long year_start = org_day_number(yy, 1, 1), next_year_start = org_day_number(yy + 1, 1, 1);
            const float gx = timeline_x + (float)(year_start - sess->anchor_day) * sess->pixels_per_day;
            const float next_x = timeline_x + (float)(next_year_start - sess->anchor_day) * sess->pixels_per_day;
            char year_text[8];
            snprintf(year_text, sizeof(year_text), "%04d", yy);
            const float year_text_w = gfx_measure_text_ex(g_font, year_text, g_font_size * 0.8f, 0).x;
            gfx_draw_text_ex(g_font, year_text, (GfxVector2){(gx + next_x - year_text_w) / 2.0f, y + 4}, g_font_size * 0.8f, 0,
                             orgview_hl("Comment"));
        }
        gfx_draw_line((int)timeline_x, (int)(y + (float)ui_pane_header_height()), (int)(x + w),
                      (int)(y + (float)ui_pane_header_height()), orgview_hl("Border"));
    } else {
        for (int i = 0; i < visible_days; i++) {
            const long long day = sess->anchor_day + i;
            const float gx = timeline_x + (float)i * sess->pixels_per_day;
            int yy, mm, dd;
            org_date_from_day_number(day, &yy, &mm, &dd);
            const bool year_boundary = dd == 1 && mm == 1;
            const bool draw_gridline = sess->ruler_scale == EDITOR_GANTT_DAYS || year_boundary;
            if (!draw_gridline) continue;
            gfx_draw_line((int)gx, (int)(y + ruler_h), (int)gx, (int)(y + h),
                          orgview_hl(sess->ruler_scale == EDITOR_GANTT_DAYS ? "Border" : "Accent"));
            if (sess->ruler_scale == EDITOR_GANTT_DAYS && sess->pixels_per_day > 14.0f) {
                char buf[8];
                snprintf(buf, sizeof(buf), "%02d", dd);
                gfx_draw_text_ex(g_font, buf, (GfxVector2){gx + 2, y + 4}, g_font_size * 0.8f, 0, orgview_hl("Comment"));
            } else if (sess->ruler_scale == EDITOR_GANTT_YEARS) {
                char buf[8];
                snprintf(buf, sizeof(buf), "%04d", yy);
                gfx_draw_text_ex(g_font, buf, (GfxVector2){gx + 2, y + 4}, g_font_size * 0.8f, 0, orgview_hl("Comment"));
            }
        }
    }
    // Label/timeline divider -- draggable (ui_gantt_update_mouse) to resize
    // label_col_w, drawn a bit heavier than the plain day-gridlines above so
    // it reads as a handle.
    gfx_draw_line((int)timeline_x, (int)(y + ruler_h), (int)(x + w), (int)(y + ruler_h), orgview_hl("Border"));
    const long long today = ui_gantt_today_day();
    const float today_x = timeline_x + (float)(today - sess->anchor_day) * sess->pixels_per_day;
    if (today_x >= timeline_x && today_x <= x + w) {
        const GfxColor today_color = orgview_hl("Red");
        gfx_draw_rectangle((int)today_x - 1, (int)y, 3, (int)h, gfx_fade(today_color, 0.85f));
        gfx_draw_text_ex(g_font, "Today", (GfxVector2){today_x + 4, y + 4}, g_font_size * 0.7f, 0, today_color);
    }
    const bool divider_hot = sess->resizing_label_col;
    gfx_draw_rectangle((int)timeline_x - 1, (int)y, divider_hot ? 3 : 1, (int)h, orgview_hl(divider_hot ? "Accent" : "Border"));

    // Draw below bars/labels so dependency arrows stay visible in the open
    // chart space but never cover a task's own interval or text.
    ui_gantt_draw_dependencies(sess, rows.items, rows.len, timeline_x, y, row_h, ruler_h);

    Str label = STR_INIT, date_range = STR_INIT;
    for (int ri = 0; ri < (int)rows.len; ri++) {
        const int hi = rows.items[(size_t)ri];
        const OrgDocHeadline *hd = orgview_headline(&sess->outline, hi);
        const float row_y = y + ruler_h + (float)(ri * row_h);
        const bool is_group = orgview_has_children(&sess->outline, hi);
        const bool is_focused = g_clean_gantt_export_buffer != buffer_id && is_active && ri == sess->focused_row &&
                                (ed->mode_ == EDITOR_MODE_GANTT_NORMAL || ed->mode_ == EDITOR_MODE_GANTT_INSERT);
        if (is_focused) gfx_draw_rectangle((int)x, (int)row_y, (int)w, row_h, orgview_hl("CursorLine"));

        const bool editing_this = sess->editing && sess->editing_headline_index == hi && ed->mode_ == EDITOR_MODE_GANTT_INSERT;
        const float indent = (float)orgview_maxi(0, hd->level - 1) * 14.0f;
        str_set(&label, is_group ? (editor_org_intset_has(&sess->collapsed_headlines, hi) ? SV_LIT("+ ") : SV_LIT("- "))
                                 : SV_LIT("  "));
        str_append(&label, str_view(editing_this ? &sess->edit_buffer : &hd->title));
        gfx_begin_scissor_mode((int)x, (int)row_y, (int)label_w, row_h);
        gfx_draw_text_ex(g_font, str_cstr(&label), (GfxVector2){x + 6 + indent, row_y + 4}, g_font_size, 0, orgview_hl("Normal"));
        if (is_group) {
            gfx_draw_text_ex(g_font, str_cstr(&label), (GfxVector2){x + 7 + indent, row_y + 4}, g_font_size, 0, orgview_hl("Normal"));
        }
        str_set(&date_range, SV_LIT("Start "));
        orgview_append_date_label(&date_range, &hd->scheduled);
        if (hd->deadline.present) {
            str_append_cstr(&date_range, "  →  Due ");
            orgview_append_date_label(&date_range, &hd->deadline);
        } else {
            str_append_cstr(&date_range, "  →  Due —");
        }
        if (hd->assignee.len > 0) {
            str_append_cstr(&date_range, "  |  ");
            str_append(&date_range, str_view(&hd->assignee));
        }
        str_appendf(&date_range, "  |  %d%%", hd->progress);
        gfx_draw_text_ex(g_font, str_cstr(&date_range), (GfxVector2){x + 6 + indent, row_y + g_font_size + 7}, g_font_size * 0.78f, 0,
                         orgview_hl("Comment"));
        if (editing_this && is_active) {
            str_clear(&label);
            for (size_t k = 0; k < (size_t)orgview_maxi(0, hd->level - 1) * 2; k++) str_push(&label, ' ');
            const size_t cursor = (size_t)sess->edit_cursor;
            const size_t n = sess->edit_buffer.len < cursor ? sess->edit_buffer.len : cursor;
            str_append(&label, sv_make(sess->edit_buffer.ptr, n));
            const float cx = x + 6 + gfx_measure_text_ex(g_font, str_cstr(&label), g_font_size, 0).x;
            gfx_draw_rectangle((int)cx, (int)(row_y + 4), 2, (int)g_font_size, orgview_hl("Normal"));
        }
        gfx_end_scissor_mode();

        const bool being_dragged = sess->dragging && sess->drag_headline_index == hi;
        OrgViewDate live_scheduled = orgview_date(&hd->scheduled), live_deadline = orgview_date(&hd->deadline);
        if (being_dragged) {
            // Live preview follows the mouse -- computed the same way
            // ui_gantt_update_mouse commits it on release, so the bar never
            // visibly "snaps" at drop time.
            const float dx = gfx_get_mouse_position().x - sess->drag_start_x;
            const int delta_days = (int)lroundf(dx / sess->pixels_per_day);
            if (sess->drag_mode == EDITOR_GANTT_DRAG_MOVE) {
                live_scheduled = orgview_shifted(&sess->drag_orig_scheduled, delta_days);
                if (sess->drag_orig_deadline.present) live_deadline = orgview_shifted(&sess->drag_orig_deadline, delta_days);
            } else if (sess->drag_mode == EDITOR_GANTT_DRAG_RESIZE_START) {
                live_scheduled = orgview_shifted(&sess->drag_orig_scheduled, delta_days);
            } else {
                const OrgDocTimestamp *base =
                    sess->drag_orig_deadline.present ? &sess->drag_orig_deadline : &sess->drag_orig_scheduled;
                live_deadline = orgview_shifted(base, delta_days);
            }
        }

        const long long start_day = org_day_number(live_scheduled.year, live_scheduled.month, live_scheduled.day);
        const float bar_x = timeline_x + (float)(start_day - sess->anchor_day) * sess->pixels_per_day;
        const GfxColor bar_color = hd->is_done_keyword ? orgview_hl("Comment") : orgview_hl("Accent");

        if (live_deadline.present) {
            const long long end_day = org_day_number(live_deadline.year, live_deadline.month, live_deadline.day);
            const float bar_w = orgview_maxf(4.0f, (float)(end_day - start_day) * sess->pixels_per_day);
            const GfxRectangle bar_rect = {bar_x, row_y + ((float)row_h - UI_GANTT_BAR_HEIGHT) / 2.0f, bar_w, UI_GANTT_BAR_HEIGHT};
            gfx_draw_rectangle_rounded(bar_rect, 0.45f, 6, gfx_fade(bar_color, 0.35f));
            if (hd->progress > 0) {
                GfxRectangle completed = bar_rect;
                completed.width = orgview_maxf(2.0f, bar_rect.width * (float)hd->progress / 100.0f);
                gfx_draw_rectangle_rounded(completed, 0.45f, 6, bar_color);
            }
            gfx_draw_rectangle_rounded_lines(bar_rect, 0.45f, 6, is_group ? orgview_hl("Normal") : bar_color);
            if (is_focused) gfx_draw_rectangle_rounded_lines_ex(bar_rect, 0.45f, 6, 2, orgview_hl("BorderActive"));
            if (bar_w >= 44.0f) {
                char progress[24];
                snprintf(progress, sizeof(progress), "%d%%", hd->progress);
                gfx_draw_text_ex(g_font, progress, (GfxVector2){bar_rect.x + 5, bar_rect.y - 2}, g_font_size * 0.58f, 0,
                                 orgview_hl("Normal"));
            }
            // Focuses this pane and sets the focused Gantt row to this task's bar.
            if (!being_dragged) orgview_register(bar_rect, ORGVIEW_GANTT_ROW, pane_id, 0, ri);
        } else if (hd->effort.present) {
            // Effort-only duration -- read-only in v1 (documented gap: no
            // drag-resize since editing "H:MM" isn't supported yet).
            const GfxRectangle bar_rect = {bar_x, row_y + ((float)row_h - UI_GANTT_BAR_HEIGHT) / 2.0f, 40, UI_GANTT_BAR_HEIGHT};
            gfx_draw_rectangle_rounded(bar_rect, 0.45f, 6, gfx_fade(bar_color, 0.6f));
        } else {
            // Milestone: SCHEDULED only, no duration info at all -- a
            // small filled circle (DrawCircle, not a hand-rolled diamond
            // via DrawTriangleFan: raylib's triangle winding-order
            // requirement made an earlier version of this invisible),
            // matching org-mode gantt exporters' own convention for a
            // zero-length task.
            const float cy = row_y + (float)row_h / 2.0f;
            gfx_draw_circle((int)bar_x, (int)cy, 6.0f, bar_color);
            // Focuses this pane and sets the focused Gantt row to this milestone.
            if (!being_dragged) orgview_register((GfxRectangle){bar_x - 6, cy - 6, 12, 12}, ORGVIEW_GANTT_ROW, pane_id, 0, ri);
        }
    }
    str_free(&date_range);
    str_free(&label);
    array_free(&rows);

    // Focuses this pane on a click that missed every row's bar/milestone.
    orgview_register((GfxRectangle){x, y, w, h}, ORGVIEW_GANTT_BACKGROUND, pane_id, 0, 0);

    gfx_end_scissor_mode();
}

// --- Mouse ------------------------------------------------------------------

// Drives KanbanSession's own press/move-threshold/release drag state
// (scoped per-buffer inside the session itself -- see KanbanSession's own
// comment for why) every frame the Kanban view is the focused pane's active
// mode. Hit-testing uses the exact same column-width/card-height layout
// constants ui_kanban_draw lays cards out with, against
// KanbanSession::content_x/y/w/h (refreshed every frame it runs), so the
// two can never drift apart.
void ui_kanban_update_mouse(void) {
    EditorState *ed = g_ui_editor;
    if (ed->mode_ != EDITOR_MODE_KANBAN_NORMAL) return;
    const int buffer_id = editor_current_buffer_id(ed);
    KanbanSession *sess = editor_kanban_find(ed, buffer_id);
    if (!sess || sess->content_w <= 0 || sess->content_h <= 0) return;
    const GfxVector2 mouse = gfx_get_mouse_position();
    const GfxRectangle content = {sess->content_x, sess->content_y, sess->content_w, sess->content_h};
    const int header_h = ui_pane_header_height();

    // A card area row's top, in Y offset from content_y -- two header_h
    // rows (the toolbar + the per-column headers) plus the card gap, must
    // match ui_kanban_draw's own `card_y = y + header_h * 2 + gap` exactly.
    const float card_area_top = (float)header_h * 2.0f + UI_KANBAN_CARD_GAP;

    if (!sess->dragging) {
        if (!gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT) || !orgview_point_in_rect(mouse, content)) return;
        const GfxRectangle chip_rect = {sess->new_card_chip_x, sess->new_card_chip_y, sess->new_card_chip_w, sess->new_card_chip_h};
        if (sess->new_card_chip_w > 0 && orgview_point_in_rect(mouse, chip_rect)) {
            sess->dragging = true;
            sess->drag_is_new_card = true;
            sess->drag_headline_index = -1;
            sess->drag_start_x = mouse.x;
            sess->drag_start_y = mouse.y;
            sess->drag_threshold_passed = false;
            sess->drop_column = -1;
            sess->drop_row = 0;
            return;
        }
        StrList columns = STRLIST_INIT;
        editor_kanban_columns(sess, &columns);
        const size_t column_count = columns.len;
        strlist_free(&columns);
        const int col_i = (int)((mouse.x - sess->content_x) / UI_KANBAN_COLUMN_WIDTH);
        if (col_i < 0 || col_i >= (int)column_count) return;
        const float rel_content_y = mouse.y - sess->content_y;
        // Start column drags only from the header label, never from its
        // kebab menu (which remains an ordinary click target).
        if (rel_content_y >= (float)header_h && rel_content_y < (float)(header_h * 2) &&
            mouse.x < sess->content_x + (float)((col_i + 1) * UI_KANBAN_COLUMN_WIDTH) - 24) {
            sess->dragging = true;
            sess->drag_is_column = true;
            sess->drag_column_index = col_i;
            sess->drag_start_x = mouse.x;
            sess->drag_start_y = mouse.y;
            sess->drag_threshold_passed = false;
            sess->column_drop_slot = col_i;
            return;
        }
        OrgIntArray cards = ARRAY_INIT;
        editor_kanban_cards_in_column(sess, col_i, &cards);
        const float rel_y = mouse.y - sess->content_y - card_area_top;
        const int row_i = (int)(rel_y / (UI_KANBAN_CARD_HEIGHT + UI_KANBAN_CARD_GAP));
        const float card_top = card_area_top + (float)(row_i * (UI_KANBAN_CARD_HEIGHT + UI_KANBAN_CARD_GAP));
        const float rel_y_in_card = mouse.y - sess->content_y - card_top;
        if (row_i < 0 || row_i >= (int)cards.len || rel_y_in_card < 0 || rel_y_in_card > UI_KANBAN_CARD_HEIGHT) {
            array_free(&cards);
            return;
        }
        sess->dragging = true;
        sess->drag_is_new_card = false;
        sess->drag_headline_index = cards.items[(size_t)row_i];
        sess->drag_start_x = mouse.x;
        sess->drag_start_y = mouse.y;
        sess->drag_threshold_passed = false;
        sess->drop_column = col_i;
        sess->drop_row = row_i;
        array_free(&cards);
        return;
    }

    const float kDragThresholdPx = 4.0f;
    if (!sess->drag_threshold_passed) {
        const float dx = mouse.x - sess->drag_start_x, dy = mouse.y - sess->drag_start_y;
        if (dx * dx + dy * dy > kDragThresholdPx * kDragThresholdPx) sess->drag_threshold_passed = true;
    }
    if (sess->drag_threshold_passed) {
        StrList columns = STRLIST_INIT;
        editor_kanban_columns(sess, &columns);
        const int column_count = (int)columns.len;
        strlist_free(&columns);
        if (sess->drag_is_column) {
            // Snap to the nearest column edge. The resulting slot is in the
            // pre-move order, exactly what editor_kanban_move_column accepts.
            const float relative_x = mouse.x - sess->content_x;
            sess->column_drop_slot = orgview_clampi(
                (int)floorf((relative_x + UI_KANBAN_COLUMN_WIDTH / 2.0f) / UI_KANBAN_COLUMN_WIDTH), 0, column_count);
        } else {
            const int col_i = orgview_clampi((int)((mouse.x - sess->content_x) / UI_KANBAN_COLUMN_WIDTH), 0, column_count - 1);
            OrgIntArray cards = ARRAY_INIT;
            editor_kanban_cards_in_column(sess, col_i, &cards);
            const float rel_y = mouse.y - sess->content_y - card_area_top + (UI_KANBAN_CARD_HEIGHT + UI_KANBAN_CARD_GAP) / 2.0f;
            const int row_i = orgview_clampi((int)(rel_y / (UI_KANBAN_CARD_HEIGHT + UI_KANBAN_CARD_GAP)), 0, (int)cards.len);
            sess->drop_column = col_i;
            sess->drop_row = row_i;
            array_free(&cards);
        }
    }

    if (gfx_is_mouse_button_released(GFX_MOUSE_BUTTON_LEFT)) {
        StrList columns = STRLIST_INIT;
        editor_kanban_columns(sess, &columns);
        if (sess->drag_threshold_passed && sess->drag_is_column) {
            const EditorOrgHost host = orgview_host();
            editor_kanban_move_column(ed, &host, sess->drag_column_index, sess->column_drop_slot);
        } else if (sess->drag_threshold_passed && sess->drag_is_new_card && sess->drop_column >= 0 &&
                   sess->drop_column < (int)columns.len) {
            const EditorOrgHost host = orgview_host();
            const int hi = editor_kanban_new_card(ed, &host, str_view(&columns.items[(size_t)sess->drop_column]), SV_LIT("New card"));
            if (hi >= 0) {
                const EditorOrgHost host2 = orgview_host();
                editor_kanban_begin_rename_new_card(ed, &host2, hi);
            }
        } else if (sess->drag_threshold_passed && !sess->drag_is_new_card && sess->drag_headline_index >= 0 &&
                   sess->drag_headline_index < (int)sess->outline.headlines.len && sess->drop_column >= 0) {
            const int hi = sess->drag_headline_index;
            const StrView old_keyword = str_view(&orgview_headline(&sess->outline, hi)->todo_keyword);
            const StrView new_keyword =
                (sess->drop_column < (int)columns.len) ? str_view(&columns.items[(size_t)sess->drop_column]) : old_keyword;
            if (!sv_eq(new_keyword, old_keyword)) {
                // Cross-column drop: changes status only -- the card's
                // position within its new column follows natural document
                // order rather than the exact drop_row (a documented v1
                // simplification; only a same-column drag gets an exact
                // reorder, just below).
                const EditorOrgHost host = orgview_host();
                editor_kanban_set_card_column(ed, &host, hi, new_keyword);
            } else {
                OrgIntArray cards = ARRAY_INIT;
                editor_kanban_cards_in_column(sess, sess->drop_column, &cards);
                int before;
                if (sess->drop_row >= 0 && sess->drop_row < (int)cards.len) {
                    before = cards.items[(size_t)sess->drop_row];
                } else if (cards.len > 0 && cards.items[cards.len - 1] + 1 < (int)sess->outline.headlines.len) {
                    // Dropped past this column's last card: land right
                    // after it (the next headline in *document* order,
                    // regardless of its own column) rather than jumping to
                    // the very end of the file -- the move's own -1 case
                    // is reserved for "there's nothing after it at all".
                    before = cards.items[cards.len - 1] + 1;
                } else {
                    before = -1;
                }
                array_free(&cards);
                if (before != hi) {
                    const EditorOrgHost host = orgview_host();
                    editor_kanban_move_card_before(ed, &host, hi, before);
                }
            }
        }
        strlist_free(&columns);
        sess->dragging = false;
        sess->drag_is_new_card = false;
        sess->drag_is_column = false;
        sess->drag_headline_index = -1;
        sess->drag_column_index = -1;
        sess->drag_threshold_passed = false;
        sess->drop_column = -1;
        sess->drop_row = -1;
        sess->column_drop_slot = -1;
    }
}

void ui_gantt_update_mouse(void) {
    EditorState *ed = g_ui_editor;
    if (ed->mode_ != EDITOR_MODE_GANTT_NORMAL) return;
    const int buffer_id = editor_current_buffer_id(ed);
    GanttSession *sess = editor_gantt_find(ed, buffer_id);
    if (!sess || sess->content_w <= 0 || sess->content_h <= 0) return;
    const GfxVector2 mouse = gfx_get_mouse_position();
    const GfxRectangle content = {sess->content_x, sess->content_y, sess->content_w, sess->content_h};
    const float label_w = sess->label_col_w;
    const float divider_x = sess->content_x + label_w;
    const float ruler_h = (float)ui_gantt_ruler_height(sess);
    const int row_h = ui_gantt_row_height();

    // The label/timeline divider takes priority over everything else --
    // resizing it while a bar happens to sit right at that x would
    // otherwise be ambiguous.
    if (sess->resizing_label_col) {
        gfx_set_mouse_cursor(GFX_MOUSE_CURSOR_RESIZE_EW);
        if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
            sess->label_col_w = orgview_clampf(mouse.x - sess->content_x, 80.0f, sess->content_w - 120.0f);
        } else {
            sess->resizing_label_col = false;
        }
        return;
    }
    if (!sess->dragging && orgview_point_in_rect(mouse, content) && fabsf(mouse.x - divider_x) <= 4.0f &&
        mouse.y >= sess->content_y + ruler_h) {
        gfx_set_mouse_cursor(GFX_MOUSE_CURSOR_RESIZE_EW);
        if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
            sess->resizing_label_col = true;
            return;
        }
    }

    if (!sess->dragging) {
        const bool left_pressed = gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT);
        const bool right_pressed = gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT);
        if ((!left_pressed && !right_pressed) || !orgview_point_in_rect(mouse, content)) return;
        if (mouse.y < sess->content_y + ruler_h) return;
        OrgIntArray rows = ARRAY_INIT;
        editor_gantt_rows(sess, &rows);
        const int row_i = (int)((mouse.y - sess->content_y - ruler_h) / (float)row_h);
        const bool in_rows = row_i >= 0 && row_i < (int)rows.len;
        const int hi = in_rows ? rows.items[(size_t)row_i] : -1;
        array_free(&rows);
        if (!in_rows) return;

        // A click in the label column (left of the divider): double-click
        // renames the row inline, otherwise it's just a focus click --
        // either way it's not a bar drag, so handle and return.
        if (mouse.x < divider_x) {
            if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT)) return;
            const bool has_children = orgview_has_children(&sess->outline, hi);
            const float toggle_right =
                sess->content_x + 6 + (float)orgview_maxi(0, orgview_headline(&sess->outline, hi)->level - 1) * 14.0f + 14;
            if (has_children && mouse.x <= toggle_right) {
                if (editor_org_intset_has(&sess->collapsed_headlines, hi)) editor_org_intset_remove(&sess->collapsed_headlines, hi);
                else editor_org_intset_add(&sess->collapsed_headlines, hi);
                return;
            }
            const double now = gfx_get_time();
            const bool is_double =
                g_last_gantt_click_headline == hi && (now - g_last_gantt_click_time) < UI_DOUBLE_CLICK_THRESHOLD_SEC;
            sess->focused_row = row_i;
            if (is_double) {
                const EditorOrgHost host = orgview_host();
                editor_gantt_begin_rename(ed, &host, hi);
                g_last_gantt_click_time = -1.0;
                g_last_gantt_click_headline = -1;
            } else {
                g_last_gantt_click_time = now;
                g_last_gantt_click_headline = hi;
            }
            return;
        }

        const OrgDocHeadline *hd = orgview_headline(&sess->outline, hi);
        const long long start_day = orgview_day(&hd->scheduled);
        const long long clicked_day = sess->anchor_day + (long long)floorf((mouse.x - divider_x) / sess->pixels_per_day);
        sess->focused_row = row_i;
        // Right-click is a direct deadline picker, including for a
        // milestone with no deadline yet. The editor primitive validates
        // that it remains after the scheduled start date.
        if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_RIGHT)) {
            const EditorOrgHost host = orgview_host();
            editor_gantt_set_headline_date(ed, &host, hi, /*is_deadline=*/true, clicked_day);
            return;
        }
        const float bar_x = divider_x + (float)(start_day - sess->anchor_day) * sess->pixels_per_day;
        float bar_w = 40.0f;
        if (hd->deadline.present) {
            const long long end_day = orgview_day(&hd->deadline);
            bar_w = orgview_maxf(4.0f, (float)(end_day - start_day) * sess->pixels_per_day);
        }
        // A left-click anywhere on a row's timeline directly chooses its
        // scheduled start. Starting on the existing bar still enters the
        // drag path below, so a horizontal drag continues to move/resize it.
        if (mouse.x < bar_x - 6 || mouse.x > bar_x + bar_w + 6) {
            const EditorOrgHost host = orgview_host();
            editor_gantt_set_headline_date(ed, &host, hi, /*is_deadline=*/false, clicked_day);
            return;
        }
        const float edge_zone = orgview_minf(8.0f, bar_w / 3.0f);
        sess->dragging = true;
        sess->drag_headline_index = hi;
        sess->drag_start_x = mouse.x;
        org_timestamp_copy(&sess->drag_orig_scheduled, &hd->scheduled);
        org_timestamp_copy(&sess->drag_orig_deadline, &hd->deadline);
        if (mouse.x >= bar_x + bar_w - edge_zone) {
            // Right edge, whether or not a DEADLINE exists yet -- with none
            // yet, this is how one gets created (see the set-date edit).
            sess->drag_mode = EDITOR_GANTT_DRAG_RESIZE_END;
        } else if (hd->deadline.present && mouse.x <= bar_x + edge_zone) {
            sess->drag_mode = EDITOR_GANTT_DRAG_RESIZE_START;
        } else {
            sess->drag_mode = EDITOR_GANTT_DRAG_MOVE;
        }
        return;
    }

    if (gfx_is_mouse_button_released(GFX_MOUSE_BUTTON_LEFT)) {
        const float kDragThresholdPx = 4.0f;
        const bool threshold_passed = fabsf(mouse.x - sess->drag_start_x) > kDragThresholdPx;
        if (threshold_passed && sess->drag_headline_index >= 0) {
            const int delta_days = (int)lroundf((mouse.x - sess->drag_start_x) / sess->pixels_per_day);
            if (delta_days != 0) {
                if (sess->drag_mode == EDITOR_GANTT_DRAG_MOVE) {
                    const EditorOrgHost host = orgview_host();
                    editor_gantt_shift_headline(ed, &host, sess->drag_headline_index, delta_days);
                } else {
                    // ResizeEnd falls back to drag_orig_scheduled when no
                    // DEADLINE existed at drag-start (creating one from
                    // scratch) -- drag_orig_deadline would otherwise be an
                    // absent/zeroed timestamp (day 0), matching
                    // ui_gantt_draw's own live-preview fallback so the bar
                    // never jumps.
                    const OrgDocTimestamp *orig =
                        (sess->drag_mode == EDITOR_GANTT_DRAG_RESIZE_START)
                            ? &sess->drag_orig_scheduled
                            : (sess->drag_orig_deadline.present ? &sess->drag_orig_deadline : &sess->drag_orig_scheduled);
                    const long long orig_day = orgview_day(orig);
                    const EditorOrgHost host = orgview_host();
                    editor_gantt_set_headline_date(ed, &host, sess->drag_headline_index,
                                                   sess->drag_mode == EDITOR_GANTT_DRAG_RESIZE_END, orig_day + delta_days);
                }
            }
        } else if (sess->drag_headline_index >= 0) {
            // A short left click on an existing bar is the direct start-date
            // picker counterpart to the right-click deadline picker above.
            const long long clicked_day =
                sess->anchor_day + (long long)floorf((sess->drag_start_x - divider_x) / sess->pixels_per_day);
            const EditorOrgHost host = orgview_host();
            editor_gantt_set_headline_date(ed, &host, sess->drag_headline_index, /*is_deadline=*/false, clicked_day);
        }
        sess->dragging = false;
        sess->drag_headline_index = -1;
    }
}
