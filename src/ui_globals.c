// The driver's plain-value globals. See ui_globals.h.

#include "ui_globals.h"

#include <stddef.h>

GfxFont g_font;
float g_font_size = UI_DEFAULT_FONT_SIZE;
float g_char_width = 0;
#if !defined(__EMSCRIPTEN__)
bool g_window_state_persist = true;
bool g_window_state_primed = false;
double g_window_state_settled_since = 0.0;
#endif
GfxFont g_icon_font;
GfxFont g_emoji_font;
GfxFont g_symbol_font;
GfxFont g_math_font;
GfxFont g_math_serif_font;
GfxFont g_math_serif_italic_font;
GfxFont g_math_serif_bold_font;
bool g_math_rebake_pending = false;
GfxFont g_terminal_font;
GfxFont g_office_font_regular;
GfxFont g_office_font_bold;
GfxFont g_office_font_italic;
GfxFont g_office_font_bolditalic;
GfxFont g_office_font_serif_regular;
GfxFont g_office_font_serif_bold;
GfxFont g_office_font_serif_italic;
GfxFont g_office_font_serif_bolditalic;
GfxFont g_office_font_mono_regular;
GfxFont g_office_font_mono_bold;
GfxFont g_office_font_mono_italic;
GfxFont g_office_font_mono_bolditalic;
int g_open_menu = -1;
bool g_show_help_overlay = false;
bool g_hover_popup_pending = false;
float g_hover_popup_x = 0, g_hover_popup_y = 0;
float g_hover_popup_row_top = 0;
bool g_hover_popup_prefer_above = false;
int g_office_dropdown_open = -1;
int g_run_button_menu_pane = -1;
GfxRectangle g_run_button_menu_anchor;
int g_notebook_kernel_menu_buffer = -1;
int g_notebook_kernel_menu_cell = -1;
GfxRectangle g_notebook_kernel_menu_anchor;
GfxRectangle g_notebook_kernel_menu_rect;
int g_org_block_menu_pane = -1;
GfxRectangle g_org_block_menu_anchor;
GfxRectangle g_org_block_menu_rect;
bool g_org_block_button_drawn = false;
int g_org_export_menu_pane = -1;
GfxRectangle g_org_export_menu_anchor;
GfxRectangle g_org_export_menu_rect;
bool g_org_export_button_drawn = false;
bool g_office_zoom_drag = false;
bool g_office_outline_open = false;
bool g_office_format_open = false;
int g_office_format_tab = 0;  // 0 = Format, 1 = Insert
int g_imgedit_dropdown_open = -1;
bool g_imgedit_picker_open = false;
int g_imgedit_picker_target = 0;  // 0 = primary, 1 = secondary
int g_model3d_dropdown_open = -1;  // which menubar dropdown (File=0/Edit=1/Add=2/View=3) is open
GfxMaterial g_model3d_default_material;
bool g_model3d_default_material_loaded = false;
GfxTexture2D g_model3d_default_white_texture;
GfxRectangle g_pane_control_tooltip_anchor;
Str g_pane_control_tooltip_text = STR_INIT;
Str g_youtube_chip_title = STR_INIT;
bool g_hint_mode_active = false;
bool g_pane_pick_active = false;
double g_last_sidebar_click_time = -1.0;
int g_last_sidebar_click_id = -1;
int g_last_sidebar_click_row = -1;
double g_last_gantt_click_time = -1.0;
int g_last_gantt_click_headline = -1;
int g_kanban_col_menu_buffer = -1;
int g_kanban_col_menu_col = -1;
int g_clean_gantt_export_buffer = -1;
int g_glyph_index[95] = {0};
float g_wrap_cull_top = -1e30f;
float g_wrap_cull_bottom = 1e30f;
double g_font_settle_deadline = 0.0;  // 0 = no re-bake pending
bool g_font_settle_bake_started = false;  // settle-triggered icon+emoji bake is in flight
bool g_org_settings_overlay_armed = false;
GfxTexture2D g_file_preview_tex;
unsigned g_file_preview_tex_gen = ~0u;
GfxTexture2D g_picker_file_preview_tex;
unsigned g_picker_file_preview_tex_gen = ~0u;
GfxRectangle g_sidebar_popout_rect;
GfxRectangle g_float_pane_rect;
double g_youtube_chip_title_since = 0.0;
bool g_youtube_mini_open = false;
GfxRectangle g_youtube_mini_anchor;
GfxRectangle g_youtube_mini_rect;
bool g_youtube_mini_pill_drawn = false;
bool g_youtube_pip_open = false;
bool g_youtube_pip_focused = false;
GfxRectangle g_youtube_pip_rect;
bool g_youtube_pip_dragging = false;
GfxVector2 g_youtube_pip_drag_offset;
bool g_youtube_pip_resizing = false;
GfxVector2 g_youtube_pip_resize_from;
float g_youtube_pip_resize_w0 = 0.0f;
float g_css_viewport_w = 0.0f, g_css_viewport_h = 0.0f;
float g_imgedit_swatch_x = 0.0f;
float g_imgedit_swatch_y = 0.0f;
bool g_pres_themed = false;
GfxColor g_pres_theme_fg, g_pres_theme_bg;
GfxRectangle g_pres_toolbar_rect;  // (for the pane's catch-all click exclusion)
double g_pres_last_click_time = -10.0;
int g_pres_last_click_shape = -2;
double g_frame_swap_ms = 0;
double g_sheet_last_edge_click_time = -1.0;
int g_sheet_last_edge_click_col = -2;
int g_sheet_last_edge_click_row = -2;
RowCursorAnchor g_row_cursor_anchor = {.pane_id = -1, .y = 0};
OfficeScrollDragState g_office_scroll_drag = {.active = false, .grab_offset_y = 0.0f};
CadCameraDragState g_cad_camera_drag = {.active = false, .panning = false, .buffer_id = -1, .last_x = 0.0f, .last_y = 0.0f};
Model3DVertexBoxSelectState g_model3d_vertex_box_select = {.active = false, .buffer_id = 0, .start_x = 0, .start_y = 0};
TerminalGridCapture g_terminal_grid = {.buffer_id = -1, .is_active = false, .grid_x = 0, .grid_y = 0, .cell_w = 0, .cell_h = 0, .cols = 0, .rows = 0};
ViewerDragState g_viewer_drag = {.active = false, .panning = false, .scrubbing = false, .buffer_id = -1, .last_x = 0.0f, .last_y = 0.0f};
struct EditorState *g_ui_editor = NULL;
