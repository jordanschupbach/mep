#ifndef MEP_UI_CLICK_H
#define MEP_UI_CLICK_H

// Click regions (the "click dispatch on widgets" gap): rebuilt fresh every
// frame by whichever Draw* functions render a clickable region (tab bar,
// gutter fold markers, pane header breadcrumb) alongside their normal
// drawing, then consumed once by DispatchChromeClicks right after
// DrawEditor -- one frame of lag between "drawn here" and "clickable here"
// (identical to the g_menu_starts/g_menu_widths cache), imperceptible at
// interactive framerates. Deliberately *not* a generic Lua-facing "widget"
// abstraction -- this wires real clicks onto the existing hardcoded
// tab/gutter/pane-header rendering.
//
// A region's action is a UiAction: a function, its context and the
// context's reference count. The registry owns one reference per region
// and drops it when the regions are cleared at the start of the next
// frame; something that keeps an action past that (a link-hint target)
// takes its own reference with ui_action_copy.

#include <stdbool.h>
#include <stddef.h>

#include "base/array.h"
#include "base/str.h"
#include "gfx/types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct UiAction {
    void (*fn)(void *ctx);
    void *ctx;
    // Both NULL for a context nobody owns (static data, or none).
    void (*retain)(void *ctx);
    void (*release)(void *ctx);
} UiAction;

/** @brief Runs `a`, holding a reference for the duration (the action may clear the regions). */
void ui_action_run(UiAction a);
/** @brief Another reference to `a`'s context; release it with ui_action_release. */
UiAction ui_action_copy(UiAction a);
/** @brief Drops `*a`'s reference and empties it. */
void ui_action_release(UiAction *a);
/**
 * @brief An action whose context is a reference-counted heap copy of `size` bytes at `data`.
 * @param fn Called with the copy (freed when the last reference goes).
 */
UiAction ui_action_with_data(void (*fn)(void *ctx), const void *data, size_t size);

typedef struct UiClickRegion {
    GfxRectangle rect;
    UiAction action;
} UiClickRegion;
typedef ARRAY(UiClickRegion) UiClickRegions;

// This frame's regions, in dispatch order (first match wins).
extern UiClickRegions g_ui_click_regions;

/** @brief Appends a region; the registry takes over the caller's reference to `action`. */
void ui_click_register(GfxRectangle rect, UiAction action);
/** @brief Same, ahead of every region registered so far (controls drawn over the pane-wide fallback). */
void ui_click_register_on_top(GfxRectangle rect, UiAction action);
/** @brief Drops every region and its action reference. */
void ui_click_clear(void);

// The agent socket's synthetic-input steps (ui.mouse_click, ui.mouse_drag,
// ui.key_press, ui.type_text), applied one per real frame -- see
// ui_state.h's DrainUiInputQueueOneStep for why one per frame.
typedef enum UiInputStepKind {
    UI_INPUT_MOUSE_BUTTON,  // agent_ui_mouse_button(x, y, button, down)
    UI_INPUT_MOUSE_MOVE,    // agent_ui_mouse_move(x, y)
    UI_INPUT_KEY,           // agent_ui_key_event(key, down)
    UI_INPUT_CHAR,          // agent_ui_type_char(ch)
} UiInputStepKind;
typedef struct UiInputStep {
    UiInputStepKind kind;
    int x, y, button;
    bool down;
    char ch;
    Str key;
} UiInputStep;

void ui_input_queue_mouse_button(int x, int y, int button, bool down);
void ui_input_queue_mouse_move(int x, int y);
void ui_input_queue_key(StrView key, bool down);
void ui_input_queue_char(char ch);
bool ui_input_queue_empty(void);
/** @brief Removes the oldest step and applies it (nothing when empty). */
void ui_input_queue_run_one(void);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <functional>
#include <utility>

namespace ui_click_shim {
// A std::function boxed as a reference-counted UiAction context.
struct Box {
    int refs;
    std::function<void()> fn;
};
inline void Call(void *ctx) { static_cast<Box *>(ctx)->fn(); }
inline void Retain(void *ctx) { ++static_cast<Box *>(ctx)->refs; }
inline void Release(void *ctx) {
    Box *box = static_cast<Box *>(ctx);
    if (--box->refs == 0) delete box;
}
}  // namespace ui_click_shim

/** @brief Boxes `fn` as a UiAction holding one reference. */
inline UiAction UiActionFromFunction(std::function<void()> fn) {
    auto *box = new ui_click_shim::Box{1, std::move(fn)};
    return UiAction{ui_click_shim::Call, box, ui_click_shim::Retain, ui_click_shim::Release};
}

// A UiAction reference with C++ value semantics (copies retain), for
// storing an action inside a C++ closure.
class UiActionRef {
public:
    explicit UiActionRef(UiAction a) : a_(ui_action_copy(a)) {}
    UiActionRef(const UiActionRef &o) : a_(ui_action_copy(o.a_)) {}
    UiActionRef &operator=(const UiActionRef &o) {
        if (this != &o) {
            UiAction n = ui_action_copy(o.a_);
            ui_action_release(&a_);
            a_ = n;
        }
        return *this;
    }
    ~UiActionRef() { ui_action_release(&a_); }
    void operator()() const { ui_action_run(a_); }

private:
    UiAction a_;
};
#endif

#endif  // MEP_UI_CLICK_H
