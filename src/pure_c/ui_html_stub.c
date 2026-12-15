// HTML pane rendering is excluded from the C sprint build. The shared
// picker still references its preview hook.
#include "ui_state.h"

void ui_html_draw_picker_preview(float x, float y, float width, float height) {
    (void)x;
    (void)y;
    (void)width;
    (void)height;
}

void NavigateHtmlLink(int buffer_id, StrView href) {
    (void)buffer_id;
    (void)href;
    ed_html_toggle_view(&g_editor);
}

void DispatchHtmlLinkClicks(void) {
    // No HTML pane can register a click rectangle in this build.
}
