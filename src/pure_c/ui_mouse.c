#include "ui_state.h"

static void begin_sidebar_drag(GfxVector2 mouse, int sidebar, int line, int source_pane) {
    Str path = ed_sidebar_line_widget_id(&g_editor, sidebar, line);
    int buffer = ed_sidebar_line_drag_buffer_id(&g_editor, sidebar, line);
    if (buffer >= 0 || (path.len && fs_is_file(str_cstr(&path)))) {
        g_pane_drag.kind = PANE_DRAG_FILE_DROP;
        g_pane_drag.start_pos = mouse;
        g_pane_drag.threshold_passed = false;
        g_pane_drag.dragged_drop_buffer_id = buffer;
        if (buffer >= 0) g_pane_drag.dragged_label = ed_buffer_label_for_lua(&g_editor, buffer);
        else str_set(&g_pane_drag.dragged_path, str_view(&path));
        g_pane_drag.source_pane_id = source_pane;
        g_pane_drag.target_pane_id = -1;
    }
    str_free(&path);
}

void DispatchChromeClicks(void) {
    if (!gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) return;
    EditorMode mode = ed_current_mode(&g_editor);
    if (IsModalOverlayMode(mode) && mode != EDITOR_MODE_SIDEBAR) return;
    GfxVector2 mouse = gfx_get_mouse_position();
    for (size_t t_i = 0; t_i < g_sidebar_tab_rects.len; ++t_i) {
const SidebarTabRect t = g_sidebar_tab_rects.items[t_i];
        if (!PointInRect(mouse, &t.rect)) continue;
        if (!(mode == EDITOR_MODE_SIDEBAR && ed_focused_sidebar_id(&g_editor) == t.sidebar_id)) ed_focus_sidebar_row(&g_editor, t.sidebar_id, 0);
        ed_select_sidebar_tab(&g_editor, t.sidebar_id, t.tab_index);
        return;
    }
    for (size_t t_i = 0; t_i < g_sidebar_group_tab_rects.len; ++t_i) {
const SidebarGroupTabRect t = g_sidebar_group_tab_rects.items[t_i];
        if (!PointInRect(mouse, &t.rect)) continue;
        ed_set_tab_group_active(&g_editor, str_view(&t.group), t.member_id);
        if (!(mode == EDITOR_MODE_SIDEBAR && ed_focused_sidebar_id(&g_editor) == t.member_id)) ed_focus_sidebar_row(&g_editor, t.member_id, 0);
        return;
    }
    if (ed_sidebar_popout_active(&g_editor)) {
        if (!PointInRect(mouse, &g_sidebar_popout_rect)) ed_close_sidebar_popout(&g_editor);
        return;
    }
    if (ed_is_float_pane_open(&g_editor) && !PointInRect(mouse, &g_float_pane_rect)) {
        ed_close_float_pane(&g_editor, false);
        return;
    }
    if (g_notebook_kernel_menu_buffer != -1 && !PointInRect(mouse, &g_notebook_kernel_menu_rect)) {
        g_notebook_kernel_menu_buffer = -1;
        g_notebook_kernel_menu_cell = -1;
        g_notebook_kernel_menu_rect = (GfxRectangle){0};
    }
    if (g_org_block_menu_pane != -1 && !PointInRect(mouse, &g_org_block_menu_rect) &&
        !PointInRect(mouse, &g_org_block_menu_anchor)) {
        g_org_block_menu_pane = -1;
        g_org_block_menu_rect = (GfxRectangle){0};
    }
    if (g_org_export_menu_pane != -1 && !PointInRect(mouse, &g_org_export_menu_rect) &&
        !PointInRect(mouse, &g_org_export_menu_anchor)) {
        g_org_export_menu_pane = -1;
        g_org_export_menu_rect = (GfxRectangle){0};
    }
    if (g_youtube_mini_open && !PointInRect(mouse, &g_youtube_mini_rect) && !PointInRect(mouse, &g_youtube_mini_anchor)) {
        g_youtube_mini_open = false;
        g_youtube_mini_rect = (GfxRectangle){0};
    }
    if (g_youtube_pip_focused && !PointInRect(mouse, &g_youtube_pip_rect)) g_youtube_pip_focused = false;
    for (size_t i = 0; i < g_ui_click_regions.len; i++) {
        const UiClickRegion r = g_ui_click_regions.items[i];
        if (PointInRect(mouse, &r.rect)) {
            ui_action_run(r.action);
            return;
        }
    }
}
void UpdateWheelHoverTarget(void) {
    const GfxVector2 mouse = gfx_get_mouse_position();
    int pane_id = -1, sidebar_id = -1;
    for (size_t pr_i = 0; pr_i < g_pane_screen_rects.len; ++pr_i) {
const PaneScreenRect pr = g_pane_screen_rects.items[pr_i];
        if (PointInRect(mouse, &pr.rect)) {
            pane_id = pr.pane_id;
            break;
        }
    }
    if (pane_id < 0) {
        for (size_t panel_i = 0; panel_i < g_sidebar_panel_rects.len; ++panel_i) {
const SidebarPanelRect panel = g_sidebar_panel_rects.items[panel_i];
            if (PointInRect(mouse, &panel.rect)) {
                sidebar_id = panel.sidebar_id;
                break;
            }
        }
    }
    ed_set_wheel_hover_target(&g_editor, pane_id, sidebar_id);
}
void UpdatePaneMouseInteraction(void) {
    EditorMode mode = ed_current_mode(&g_editor);
    if (IsModalOverlayMode(mode) && mode != EDITOR_MODE_SIDEBAR) {
        PaneDragStateReset(&g_pane_drag);
        gfx_set_mouse_cursor(GFX_MOUSE_CURSOR_DEFAULT);
        return;
    }
    GfxVector2 mouse = gfx_get_mouse_position();
    GfxMouseCursor want_cursor = GFX_MOUSE_CURSOR_DEFAULT;
    if (g_pane_drag.kind == PANE_DRAG_NONE) {
        bool over_border = false;
        for (size_t b_i = 0; b_i < g_pane_border_rects.len; ++b_i) {
const PaneBorderRect b = g_pane_border_rects.items[b_i];
            if (PointInRect(mouse, &b.grab_rect)) {
                over_border = true;
                want_cursor = b.vertical ? GFX_MOUSE_CURSOR_RESIZE_EW : GFX_MOUSE_CURSOR_RESIZE_NS;
                break;
            }
        }
        if (!over_border) {
            for (size_t sb_i = 0; sb_i < g_sidebar_border_rects.len; ++sb_i) {
const SidebarBorderRect sb = g_sidebar_border_rects.items[sb_i];
                if (PointInRect(mouse, &sb.grab_rect)) {
                    over_border = true;
                    want_cursor = sb.horizontal ? GFX_MOUSE_CURSOR_RESIZE_EW : GFX_MOUSE_CURSOR_RESIZE_NS;
                    break;
                }
            }
        }
        if (!over_border) {
            for (size_t st_i = 0; st_i < g_sidebar_stack_rects.len; ++st_i) {
const SidebarStackRect st = g_sidebar_stack_rects.items[st_i];
                if (PointInRect(mouse, &st.grab_rect)) {
                    over_border = true;
                    want_cursor = GFX_MOUSE_CURSOR_RESIZE_NS;
                    break;
                }
            }
        }
        if (!over_border) {
            for (size_t c_i = 0; c_i < g_pane_tab_chip_rects.len; ++c_i) {
const PaneTabChipRect c = g_pane_tab_chip_rects.items[c_i];
                if (PointInRect(mouse, &c.rect)) {
                    want_cursor = GFX_MOUSE_CURSOR_POINTING_HAND;
                    break;
                }
            }
        }
        if (!over_border && want_cursor == GFX_MOUSE_CURSOR_DEFAULT) {
            for (size_t r_i = 0; r_i < g_sidebar_row_rects.len; ++r_i) {
const SidebarRowRect r = g_sidebar_row_rects.items[r_i];
                if (PointInRect(mouse, &r.rect)) {
                    want_cursor = GFX_MOUSE_CURSOR_POINTING_HAND;
                    break;
                }
            }
        }
        if (!over_border && want_cursor == GFX_MOUSE_CURSOR_DEFAULT) {
            for (size_t i = 0; i < g_ui_click_regions.len; i++) {
                const UiClickRegion region = g_ui_click_regions.items[i];
                if (PointInRect(mouse, &region.rect)) {
                    want_cursor = GFX_MOUSE_CURSOR_POINTING_HAND;
                    break;
                }
            }
        }
        if (gfx_is_mouse_button_pressed(GFX_MOUSE_BUTTON_LEFT)) {
            for (size_t b_i = 0; b_i < g_pane_border_rects.len; ++b_i) {
const PaneBorderRect b = g_pane_border_rects.items[b_i];
                if (!PointInRect(mouse, &b.grab_rect)) continue;
                g_pane_drag.kind = PANE_DRAG_BORDER_RESIZE;
                g_pane_drag.start_pos = mouse;
                g_pane_drag.threshold_passed = false;
                g_pane_drag.border_node = b.node;
                g_pane_drag.border_child_index = b.child_index;
                g_pane_drag.border_vertical = b.vertical;
                g_pane_drag.border_pair_total = ed_pane_border_pair_total(&g_editor, b.node, b.child_index);
                g_pane_drag.border_pair_rect = b.pair_rect;
                break;
            }
            if (g_pane_drag.kind == PANE_DRAG_NONE) {
                for (size_t sb_i = 0; sb_i < g_sidebar_border_rects.len; ++sb_i) {
const SidebarBorderRect sb = g_sidebar_border_rects.items[sb_i];
                    if (!PointInRect(mouse, &sb.grab_rect)) continue;
                    g_pane_drag.kind = PANE_DRAG_SIDEBAR_RESIZE;
                    g_pane_drag.start_pos = mouse;
                    g_pane_drag.threshold_passed = false;
                    g_pane_drag.sidebar_id = sb.sidebar_id;
                    g_pane_drag.sidebar_horizontal = sb.horizontal;
                    g_pane_drag.sidebar_sign = sb.sign;
                    g_pane_drag.sidebar_size_start = 0;
                    const SidebarInstance *inst = ed_find_sidebar(&g_editor, sb.sidebar_id);
if (inst) g_pane_drag.sidebar_size_start = inst->size;
                    g_pane_drag.sidebar_mouse_start = sb.horizontal ? mouse.x : mouse.y;
                    break;
                }
            }
            if (g_pane_drag.kind == PANE_DRAG_NONE) {
                for (size_t st_i = 0; st_i < g_sidebar_stack_rects.len; ++st_i) {
const SidebarStackRect st = g_sidebar_stack_rects.items[st_i];
                    if (!PointInRect(mouse, &st.grab_rect)) continue;
                    g_pane_drag.kind = PANE_DRAG_SIDEBAR_STACK_RESIZE;
                    g_pane_drag.start_pos = mouse;
                    g_pane_drag.threshold_passed = false;
                    g_pane_drag.stack_upper_id = st.upper_id;
                    g_pane_drag.stack_lower_id = st.lower_id;
                    g_pane_drag.stack_pair_top = st.pair_top;
                    g_pane_drag.stack_pair_h = st.pair_h;
                    break;
                }
            }
            if (g_pane_drag.kind == PANE_DRAG_NONE) {
                for (size_t c_i = 0; c_i < g_pane_tab_chip_rects.len; ++c_i) {
const PaneTabChipRect c = g_pane_tab_chip_rects.items[c_i];
                    if (!PointInRect(mouse, &c.rect)) continue;
                    g_pane_drag.kind = PANE_DRAG_TAB_MOVE;
                    g_pane_drag.start_pos = mouse;
                    g_pane_drag.threshold_passed = false;
                    g_pane_drag.source_pane_id = c.pane_id;
                    g_pane_drag.dragged_buffer_id = c.buffer_id;
                    g_pane_drag.target_pane_id = -1;
                    break;
                }
            }
            if (g_pane_drag.kind == PANE_DRAG_NONE) {
                for (size_t r_i = 0; r_i < g_sidebar_row_rects.len; ++r_i) {
const SidebarRowRect r = g_sidebar_row_rects.items[r_i];
                    if (!PointInRect(mouse, &r.rect)) continue;
                    {
                        begin_sidebar_drag(mouse, r.sidebar_id, r.line_index, -1);
                    }
                    double now = gfx_get_time();
                    bool is_double = g_last_sidebar_click_id == r.sidebar_id && g_last_sidebar_click_row == r.line_index &&
                                      (now - g_last_sidebar_click_time) < kDoubleClickThresholdSec;
                    ed_focus_sidebar_row(&g_editor, r.sidebar_id, r.line_index);
                    if (is_double) {
                        ed_activate_sidebar_line(&g_editor, r.sidebar_id, r.line_index);
                        g_last_sidebar_click_time = -1.0;
                        g_last_sidebar_click_id = -1;
                        g_last_sidebar_click_row = -1;
                    } else {
                        g_last_sidebar_click_time = now;
                        g_last_sidebar_click_id = r.sidebar_id;
                        g_last_sidebar_click_row = r.line_index;
                    }
                    break;
                }
            }
            if (g_pane_drag.kind == PANE_DRAG_NONE) {
                for (size_t r_i = 0; r_i < g_sidebar_pane_row_rects.len; ++r_i) {
const SidebarPaneRowRect r = g_sidebar_pane_row_rects.items[r_i];
                    if (!PointInRect(mouse, &r.rect)) continue;
                    begin_sidebar_drag(mouse, r.sidebar_id, r.line_index, r.pane_id);
                    break;
                }
            }
            if (g_pane_drag.kind == PANE_DRAG_NONE) {
                for (size_t r_i = 0; r_i < g_buffer_drag_row_rects.len; ++r_i) {
const BufferRowRect r = g_buffer_drag_row_rects.items[r_i];
                    if (!PointInRect(mouse, &r.rect)) continue;
                    Str path = ed_buffer_drag_path_for_row(&g_editor, r.buffer_id, r.row);
                    
                    if (path.len && fs_is_file(str_cstr(&path))) {
                        g_pane_drag.kind = PANE_DRAG_FILE_DROP;
                        g_pane_drag.start_pos = mouse;
                        g_pane_drag.threshold_passed = false;
                        g_pane_drag.dragged_path = path; path = (Str){0};
                        g_pane_drag.source_pane_id = -1;
                        g_pane_drag.target_pane_id = -1;
                    }
                    str_free(&path); break;
                }
            }
        }
    } else if (gfx_is_mouse_button_down(GFX_MOUSE_BUTTON_LEFT)) {
        if (!g_pane_drag.threshold_passed) {
            float dx = mouse.x - g_pane_drag.start_pos.x, dy = mouse.y - g_pane_drag.start_pos.y;
            if (dx * dx + dy * dy > kPaneDragThresholdPx * kPaneDragThresholdPx) g_pane_drag.threshold_passed = true;
        }
        if (g_pane_drag.threshold_passed) {
            if (g_pane_drag.kind == PANE_DRAG_BORDER_RESIZE) {
                want_cursor = g_pane_drag.border_vertical ? GFX_MOUSE_CURSOR_RESIZE_EW : GFX_MOUSE_CURSOR_RESIZE_NS;
                const GfxRectangle r = g_pane_drag.border_pair_rect;
                float frac = g_pane_drag.border_vertical ? (mouse.x - r.x) / r.width : (mouse.y - r.y) / r.height;
                ed_set_pane_border_share(&g_editor, g_pane_drag.border_node, g_pane_drag.border_child_index,
                                             fminf(1.0f,fmaxf(0.0f,frac)) * g_pane_drag.border_pair_total);
            } else if (g_pane_drag.kind == PANE_DRAG_SIDEBAR_RESIZE) {
                want_cursor = g_pane_drag.sidebar_horizontal ? GFX_MOUSE_CURSOR_RESIZE_EW : GFX_MOUSE_CURSOR_RESIZE_NS;
                float mouse_now = g_pane_drag.sidebar_horizontal ? mouse.x : mouse.y;
                float delta_px = (mouse_now - g_pane_drag.sidebar_mouse_start) * (float)(g_pane_drag.sidebar_sign);
                float unit = g_pane_drag.sidebar_horizontal ? g_char_width : (float)(LineHeight());
                int new_size = g_pane_drag.sidebar_size_start + (int)(lroundf(delta_px / unit));
                ed_set_sidebar_size(&g_editor, g_pane_drag.sidebar_id, new_size);
            } else if (g_pane_drag.kind == PANE_DRAG_SIDEBAR_STACK_RESIZE) {
                want_cursor = GFX_MOUSE_CURSOR_RESIZE_NS;
                const float frac = g_pane_drag.stack_pair_h > 0.0f ? (mouse.y - g_pane_drag.stack_pair_top) / g_pane_drag.stack_pair_h : 0.5f;
                ed_set_sidebar_stack_shares(&g_editor, g_pane_drag.stack_upper_id, g_pane_drag.stack_lower_id, frac);
            } else if (g_pane_drag.kind == PANE_DRAG_TAB_MOVE || g_pane_drag.kind == PANE_DRAG_FILE_DROP) {
                want_cursor = GFX_MOUSE_CURSOR_POINTING_HAND;
                g_pane_drag.target_pane_id = -1;
                for (size_t p_i = 0; p_i < g_pane_screen_rects.len; ++p_i) {
const PaneScreenRect p = g_pane_screen_rects.items[p_i];
                    if (PointInRect(mouse, &p.rect)) {
                        g_pane_drag.target_pane_id = p.pane_id;
                        g_pane_drag.drop_zone = ComputePaneDropZone(mouse, &p.rect);
                        break;
                    }
                }
            }
        }
    } else if (gfx_is_mouse_button_released(GFX_MOUSE_BUTTON_LEFT)) {
        if (g_pane_drag.threshold_passed && g_pane_drag.kind == PANE_DRAG_FILE_DROP &&
            g_pane_drag.target_pane_id >= 0) {
            const bool center = g_pane_drag.drop_zone == PANE_DROP_ZONE_CENTER;
            bool side = g_pane_drag.drop_zone == PANE_DROP_ZONE_LEFT || g_pane_drag.drop_zone == PANE_DROP_ZONE_RIGHT;
            bool before = g_pane_drag.drop_zone == PANE_DROP_ZONE_LEFT || g_pane_drag.drop_zone == PANE_DROP_ZONE_TOP;
            const bool onto_self = center && g_pane_drag.source_pane_id >= 0 &&
                                   g_pane_drag.source_pane_id == g_pane_drag.target_pane_id;
            if (!onto_self) {
                if (g_pane_drag.dragged_drop_buffer_id >= 0) {
                    ed_open_buffer_in_pane(&g_editor, g_pane_drag.target_pane_id, g_pane_drag.dragged_drop_buffer_id, !center,
                                              side ? SPLIT_VERTICAL : SPLIT_HORIZONTAL, before);
                } else {
                    ed_open_file_in_pane(&g_editor, g_pane_drag.target_pane_id, str_view(&g_pane_drag.dragged_path), !center,
                                            side ? SPLIT_VERTICAL : SPLIT_HORIZONTAL, before);
                }
            }
        }
        if (g_pane_drag.threshold_passed && g_pane_drag.kind == PANE_DRAG_TAB_MOVE &&
            g_pane_drag.target_pane_id >= 0) {
            if (g_pane_drag.drop_zone == PANE_DROP_ZONE_CENTER) {
                ed_move_buffer_tab_to_pane(&g_editor, g_pane_drag.source_pane_id, g_pane_drag.dragged_buffer_id,
                                              g_pane_drag.target_pane_id);
            } else {
                bool side = g_pane_drag.drop_zone == PANE_DROP_ZONE_LEFT || g_pane_drag.drop_zone == PANE_DROP_ZONE_RIGHT;
                bool before = g_pane_drag.drop_zone == PANE_DROP_ZONE_LEFT || g_pane_drag.drop_zone == PANE_DROP_ZONE_TOP;
                ed_split_pane_with_buffer_tab(&g_editor, g_pane_drag.source_pane_id, g_pane_drag.dragged_buffer_id,
                                                 g_pane_drag.target_pane_id, side ? SPLIT_VERTICAL : SPLIT_HORIZONTAL,
                                                 before);
            }
        }
        PaneDragStateReset(&g_pane_drag);
    }
    gfx_set_mouse_cursor(want_cursor);
}
