// Click regions: the per-frame registry DispatchChromeClicks consumes. See
// ui_click.h.

#include "ui_click.h"

#include <string.h>

#include "agent_ui_input.h"
#include "base/mem.h"

UiClickRegions g_ui_click_regions = ARRAY_INIT;

void ui_action_run(UiAction a) {
    if (a.fn == NULL) return;
    if (a.retain) a.retain(a.ctx);
    a.fn(a.ctx);
    if (a.release) a.release(a.ctx);
}

UiAction ui_action_copy(UiAction a) {
    if (a.retain) a.retain(a.ctx);
    return a;
}

void ui_action_release(UiAction *a) {
    if (a->release) a->release(a->ctx);
    memset(a, 0, sizeof *a);
}

// The reference count sits in front of the copied data, padded to the
// strictest alignment so the data itself is aligned for any type.
typedef union UiActionBoxHeader {
    size_t refs;
    max_align_t align;
} UiActionBoxHeader;

static void ui_action_box_retain(void *ctx) { ((UiActionBoxHeader *)ctx - 1)->refs++; }

static void ui_action_box_release(void *ctx) {
    UiActionBoxHeader *h = (UiActionBoxHeader *)ctx - 1;
    if (--h->refs == 0) free(h);
}

UiAction ui_action_with_data(void (*fn)(void *ctx), const void *data, size_t size) {
    UiActionBoxHeader *h = xmalloc(sizeof *h + size);
    h->refs = 1;
    if (size) memcpy(h + 1, data, size);
    const UiAction a = {fn, h + 1, ui_action_box_retain, ui_action_box_release};
    return a;
}

void ui_click_register(GfxRectangle rect, UiAction action) {
    const UiClickRegion region = {rect, action};
    array_push(&g_ui_click_regions, region);
}

void ui_click_register_on_top(GfxRectangle rect, UiAction action) {
    const UiClickRegion region = {rect, action};
    array_insert(&g_ui_click_regions, 0, region);
}

void ui_click_clear(void) {
    // Taken out of the registry before the releases run, so an action
    // context's destructor that registers or clears sees a consistent
    // (empty) registry.
    UiClickRegions old = g_ui_click_regions;
    memset(&g_ui_click_regions, 0, sizeof g_ui_click_regions);
    for (size_t i = 0; i < old.len; i++) ui_action_release(&old.items[i].action);
    // Keep the buffer: the registry refills to about the same size every frame.
    old.len = 0;
    if (g_ui_click_regions.items == NULL) {
        g_ui_click_regions = old;
    } else {
        array_free(&old);
    }
}

typedef ARRAY(UiInputStep) UiInputSteps;
static UiInputSteps g_input_steps;  // [g_input_head, len) are pending
static size_t g_input_head;

static void push_step(UiInputStep step) {
    if (g_input_head == g_input_steps.len) {
        // Drained: reuse the buffer from the start.
        g_input_steps.len = 0;
        g_input_head = 0;
    }
    array_push(&g_input_steps, step);
}

void ui_input_queue_mouse_button(int x, int y, int button, bool down) {
    const UiInputStep step = {UI_INPUT_MOUSE_BUTTON, x, y, button, down, 0, STR_INIT};
    push_step(step);
}

void ui_input_queue_mouse_move(int x, int y) {
    const UiInputStep step = {UI_INPUT_MOUSE_MOVE, x, y, 0, false, 0, STR_INIT};
    push_step(step);
}

void ui_input_queue_key(StrView key, bool down) {
    const UiInputStep step = {UI_INPUT_KEY, 0, 0, 0, down, 0, str_from(key)};
    push_step(step);
}

void ui_input_queue_char(char ch) {
    const UiInputStep step = {UI_INPUT_CHAR, 0, 0, 0, false, ch, STR_INIT};
    push_step(step);
}

bool ui_input_queue_empty(void) { return g_input_head == g_input_steps.len; }

void ui_input_queue_run_one(void) {
    if (ui_input_queue_empty()) return;
    UiInputStep step = g_input_steps.items[g_input_head++];
    switch (step.kind) {
        case UI_INPUT_MOUSE_BUTTON:
            agent_ui_mouse_button(step.x, step.y, step.button, step.down);
            break;
        case UI_INPUT_MOUSE_MOVE:
            agent_ui_mouse_move(step.x, step.y);
            break;
        case UI_INPUT_KEY:
            (void)agent_ui_key_event(str_view(&step.key), step.down);
            break;
        case UI_INPUT_CHAR:
            (void)agent_ui_type_char(step.ch);
            break;
    }
    str_free(&step.key);
}
