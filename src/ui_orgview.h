#ifndef MEP_UI_ORGVIEW_H
#define MEP_UI_ORGVIEW_H

// Org Kanban board and Gantt chart panes (drawing, their mouse
// interaction, the Gantt SVG/PNG/PDF exports) and the roam backlink-graph
// overlay. The board/chart models are editor_orgview.h's; the roam graph's
// model is still the C++ Editor's, read through editor_bridge.h.

#include <stdbool.h>

#include "base/str.h"
#include "editor_orgview.h"
#include "gfx/types.h"
#include "org_doc.h"

#ifdef __cplusplus
extern "C" {
#endif

// Fixed Kanban card/column geometry (screen pixels, unscaled), shared by
// the board's drawing and its mouse hit-testing, which must agree exactly.
#define UI_KANBAN_COLUMN_WIDTH 260
#define UI_KANBAN_CARD_HEIGHT 64
#define UI_KANBAN_CARD_GAP 10

#define UI_GANTT_BAR_HEIGHT 12.0f

/** @brief One Gantt row's height: a title line plus a date-range line, from the live font size. */
int ui_gantt_row_height(void);
/** @brief "YYYY-MM-DD" for a present timestamp, "" otherwise (replaces `out`). */
void ui_gantt_date_label(const OrgDocTimestamp *date, Str *out);
/** @brief "Days", "Months" or "Years". */
const char *ui_gantt_ruler_scale_name(EditorGanttRulerScale scale);
/** @brief The ruler's height: doubled for the Months scale's year band. */
int ui_gantt_ruler_height(const GanttSession *sess);
/** @brief "Jan".."Dec" for 1..12, "" otherwise. */
const char *ui_gantt_month_abbrev(int month);
/** @brief Today as an org day number (0 if the local time is unavailable). */
long long ui_gantt_today_day(void);
/** @brief "<filename without extension>.gantt.<extension>" ("gantt.<extension>" for an unnamed buffer). */
void ui_gantt_export_path(int buffer_id, const char *extension, Str *out);
/** @brief Appends `text` XML-escaped (&, <, >, "). */
void ui_svg_escape(StrView text, Str *out);
/** @brief "#rrggbb" (alpha dropped) into `out` (8 bytes). */
void ui_svg_color(GfxColor color, char out[8]);
/** @brief Writes the visible Gantt viewport as an SVG file. */
bool ui_gantt_export_svg(int buffer_id, const char *path);
/** @brief Writes `image` as a one-page PDF holding it as a JPEG XObject. */
bool ui_export_jpeg_pdf(GfxImage image, const char *path);
/** @brief Captures the chart's content rect from the screen and writes it as PNG/JPEG/PDF, with a status message. */
void ui_gantt_export_raster(int buffer_id, const char *extension);

/** @brief The roam graph's ring layout: hop 0 centred, hop 1 on radius r1, hop 2+ on r2 (`pos` has `count` entries). */
void ui_roam_graph_positions(const int *hops, size_t count, float cx, float cy, float r1, float r2, GfxVector2 *pos);
void ui_roam_graph_draw_overlay(void);

void ui_kanban_draw(int pane_id, int buffer_id, float x, float y, float w, float h, bool is_active);
void ui_gantt_draw_dependencies(const GanttSession *sess, const int *rows, size_t row_count, float timeline_x, float y,
                                int row_h, float ruler_h);
void ui_gantt_draw(int pane_id, int buffer_id, float x, float y, float w, float h, bool is_active);
void ui_kanban_update_mouse(void);
void ui_gantt_update_mouse(void);

#ifdef __cplusplus
}
#endif

#endif  // MEP_UI_ORGVIEW_H
