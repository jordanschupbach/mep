#include "editor.h"
#include "editor_view.h"

int editor_view_host_action(EditorState *ed, EditorViewAction action, int a, int b) {
    (void)b;
    switch (action) {
            case VIEW_A_TICK_COLLABORATION: ed_tick_collaboration(ed); break;
            case VIEW_A_DISMISS_HOVER: ed_maybe_dismiss_hover(ed); break;
            case VIEW_A_ENTER_NORMAL: ed_enter_normal(ed); break;
            case VIEW_A_EMBEDDED_KEYS: return ed_handle_embedded_keys(ed);
            case VIEW_A_MEPML_PRESENT_KEYS: return ed_handle_mepml_present_input(ed);
            case VIEW_A_MAIL_HTML: return ed_is_mail_buffer(ed, ed_cur_pane(ed)->buffer_id) && ed_is_html_buffer(ed, ed_cur_pane(ed)->buffer_id);
            case VIEW_A_MEPML_PRESENT_SCROLL: return ed_mepml_present_scroll(ed, a);
            case VIEW_A_MEPML_TAB_STEP: return ed_mepml_tab_step(ed, a != 0);
            case VIEW_A_SIDEBAR_FOR_PANE: return ed_sidebar_id_for_pane_buffer(ed, a);
            case VIEW_A_IS_SIDEBAR_PANE: return ed_is_sidebar_pane_buffer(ed, a);
            case VIEW_A_SAVE_WORKSPACES: ed_save_all_workspace_state(ed); break;
        }
        return 0;
}

void editor_view_host_mode_input(EditorState *ed, EditorMode mode) {
    (void)mode;
    switch (ed->mode_) {
            case EDITOR_MODE_NORMAL:
                ed_handle_normal_input(ed);  // (editor_view.c calls editor_normal_input itself)
                break;
            case EDITOR_MODE_INSERT:
                ed_handle_insert_input(ed);
                break;
            case EDITOR_MODE_VISUAL:
            case EDITOR_MODE_VISUAL_LINE:
            case EDITOR_MODE_VISUAL_BLOCK:
                ed_handle_visual_input(ed);
                break;
            case EDITOR_MODE_COMMAND:
                ed_handle_command_input(ed);
                break;
            case EDITOR_MODE_SEARCH_FORWARD:
            case EDITOR_MODE_SEARCH_BACKWARD:
                ed_handle_search_input(ed);
                break;
            case EDITOR_MODE_PROMPT:
                ed_handle_prompt_input(ed);
                break;
            case EDITOR_MODE_CONFIRM:
                ed_handle_confirm_input(ed);
                break;
            case EDITOR_MODE_SELECT:
                ed_handle_select_input(ed);
                break;
            case EDITOR_MODE_PREVIEW:
                ed_handle_preview_input(ed);
                break;
            case EDITOR_MODE_ORG_BLOCK_SETTINGS:
                ed_handle_org_block_settings_input(ed);
                break;
            case EDITOR_MODE_SIDEBAR:
                ed_handle_sidebar_input(ed);
                break;
            case EDITOR_MODE_PICKER:
                ed_handle_picker_input(ed);
                break;
            case EDITOR_MODE_ROAM_GRAPH:
                ed_handle_roam_graph_input(ed);
                break;
            case EDITOR_MODE_WHICH_KEY:
                ed_handle_which_key_input(ed);
                break;
            case EDITOR_MODE_HINT_CHAR:
                ed_handle_hint_char_input(ed);
                break;
            case EDITOR_MODE_HINT_LABEL:
                ed_handle_hint_label_input(ed);
                break;
            case EDITOR_MODE_QUICK_JUMP:
                ed_handle_quick_jump_input(ed);
                break;
            case EDITOR_MODE_TERMINAL:
                ed_handle_terminal_input(ed);
                break;
            case EDITOR_MODE_IMAGE:
                ed_handle_image_input(ed);
                break;
            case EDITOR_MODE_IMAGE_EDITOR:
                ed_handle_image_editor_input(ed);
                break;
            case EDITOR_MODE_MODEL3_D:
                ed_handle_model3_d_input(ed);
                break;
            case EDITOR_MODE_CAD_SKETCH:
                ed_handle_cad_sketch_input(ed);
                break;
            case EDITOR_MODE_CAD:
                ed_handle_cad_input(ed);
                break;
            case EDITOR_MODE_VIEWER:
                ed_handle_viewer_input(ed);
                break;
            case EDITOR_MODE_PDF:
            case EDITOR_MODE_PDF_NAV:
            case EDITOR_MODE_PDF_ANNOTATE:
                ed_handle_pdf_input(ed);
                break;
            case EDITOR_MODE_VIDEO:
                ed_handle_video_input(ed);
                break;
            case EDITOR_MODE_MUSIC:
                ed_handle_music_input(ed);
                break;
            case EDITOR_MODE_EXEC_APP:
                ed_handle_exec_app_input(ed);
                break;
            case EDITOR_MODE_YOUTUBE:
                ed_handle_youtube_input(ed);
                break;
            case EDITOR_MODE_HTML:
                ed_handle_html_input(ed);
                break;
            case EDITOR_MODE_SIDEBAR_PANE:
                ed_handle_sidebar_pane_input(ed);
                break;
            case EDITOR_MODE_OFFICE_NORMAL:
                ed_handle_office_normal_input(ed);
                break;
            case EDITOR_MODE_OFFICE_INSERT:
                ed_handle_office_insert_input(ed);
                break;
            case EDITOR_MODE_OFFICE_VISUAL:
                ed_handle_office_visual_input(ed);
                break;
            case EDITOR_MODE_SHEET_NORMAL:
                ed_handle_sheet_normal_input(ed);
                break;
            case EDITOR_MODE_SHEET_INSERT:
                ed_handle_sheet_insert_input(ed);
                break;
            case EDITOR_MODE_SHEET_VISUAL:
                ed_handle_sheet_visual_input(ed);
                break;
            case EDITOR_MODE_PRES_NORMAL:
                ed_handle_pres_normal_input(ed);
                break;
            case EDITOR_MODE_PRES_INSERT:
                ed_handle_pres_insert_input(ed);
                break;
            case EDITOR_MODE_KANBAN_NORMAL:
                ed_handle_kanban_normal_input(ed);
                break;
            case EDITOR_MODE_KANBAN_INSERT:
                ed_handle_kanban_insert_input(ed);
                break;
            case EDITOR_MODE_GANTT_NORMAL:
                ed_handle_gantt_normal_input(ed);
                break;
            case EDITOR_MODE_GANTT_INSERT:
                ed_handle_gantt_insert_input(ed);
                break;
            case EDITOR_MODE_HOVER_FOCUS:
                ed_handle_hover_focus_input(ed);
                break;
        }

}

bool editor_view_host_embedded_pointer(EditorState *e, float wheel_x, float wheel_y) {
    return ed_handle_embedded_pointer(e, (GfxVector2){wheel_x, wheel_y});
}

void editor_view_host_wheel_sidebar(EditorState *e, int id, float dy) {
    ed_wheel_scroll_sidebar_by_id(e, id, dy);
}
