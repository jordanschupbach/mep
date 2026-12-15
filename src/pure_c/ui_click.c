#include "ui_state.h"
#include "frame_activity.h"

void RegisterClickRegion(GfxRectangle rect, UiAction action) { ui_click_register(rect, action); }

void RegisterClickRegionOnTop(GfxRectangle rect, UiAction action) { ui_click_register_on_top(rect, action); }

void DrainUiInputQueueOneStep(void) {
    if (ui_input_queue_empty()) return;
    activity_note();
    ui_input_queue_run_one();
}

bool PointInRect(GfxVector2 p, const GfxRectangle *r) {
    return p.x >= r->x && p.x < r->x + r->width && p.y >= r->y && p.y < r->y + r->height;
}
