#ifndef MEP_JS_ENGINE_H
#define MEP_JS_ENGINE_H

#include <stdbool.h>

#include "base/str.h"

// A tiny, intentionally non-spec-compliant tree-walking JS interpreter --
// see js_engine_internal.h and js_interp.c for the scope/exclusion list.
// Not a JIT, not V8/JSC-class; built to run small hand-written scripts
// against a page's DOM (a getElementById + textContent mutation is the
// typical use case), not real-world JS-heavy sites or frameworks.

struct HtmlDoc;
struct DomNode;

/** @brief Receives one line of script output (a console.log call, or an error report). */
typedef void (*JsLineFn)(void *ctx, StrView line);

// Executes every script in doc->scripts (in document order, one shared
// global scope across all of them -- a later block sees an earlier one's
// globals, matching real multi-<script>-tag pages) against doc's own DOM
// tree. on_console_log fires once per console.log(...) call with its
// arguments already stringified and space-joined; on_error fires once per
// script that fails to parse or throws while running, with a message that
// includes enough of the script's own text to locate the problem -- a
// failing script doesn't stop the rest of doc->scripts from running, and
// never leaves doc's tree in a half-mutated state beyond whatever it
// legitimately changed before the failure. Safe to call on a doc with an
// empty scripts list (a no-op). Styles are recomputed (html_compute_styles)
// once the scripts have run.
/**
 * @brief Runs every script in doc->scripts in document order against doc's DOM, sharing one global scope across all of them.
 * @param doc The document whose scripts are executed and whose DOM tree they may read/mutate.
 * @param on_console_log Invoked (with log_ctx) once per console.log(...) call with its arguments already stringified and space-joined.
 * @param on_error Invoked (with error_ctx) once per script that fails to parse or throws while running, with a message locating the problem.
 */
void js_run_scripts(struct HtmlDoc *doc, JsLineFn on_console_log, void *log_ctx, JsLineFn on_error, void *error_ctx);

// ---- a page whose scripts keep running -------------------------------------
// js_run_scripts above is one-shot: when it returns, pending timers, promise
// reactions and event listeners are gone. A browser pane instead keeps the
// runtime and pumps it every frame, so setTimeout/setInterval/
// requestAnimationFrame callbacks, async functions and event handlers all
// run for as long as the page is open.
typedef struct JsRuntime JsRuntime;

/**
 * @brief Runs the document's scripts like js_run_scripts, fires DOMContentLoaded and load, and returns the live runtime.
 * @param doc The document; must outlive the returned runtime and must not be moved or re-parsed while it is alive.
 * @param on_console_log Receives each console.log line; it and its ctx must outlive the runtime.
 * @param on_error Receives parse errors and uncaught exceptions from scripts, timers, events and promise jobs (same lifetime rule).
 * @return The runtime to pump; free it (js_runtime_free) before replacing `doc`'s tree.
 */
JsRuntime *js_start_scripts(struct HtmlDoc *doc, JsLineFn on_console_log, void *log_ctx, JsLineFn on_error, void *error_ctx);
/** @brief Frees the runtime and everything only it kept alive. NULL is a no-op. */
void js_runtime_free(JsRuntime *runtime);

/** @brief Runs every due timer/animation-frame callback and promise job; true when script ran (styles are recomputed, relayout needed). */
bool js_pump_scripts(JsRuntime *runtime);

/** @brief Milliseconds until the runtime next has work (0 = now), or a negative value when nothing is scheduled. */
double js_scripts_next_wake_ms(const JsRuntime *runtime);

/** @brief A user click on `node`: the click event with capture/bubble, then the default action (checkbox toggle, form submit). False when a listener cancelled it (so the host must not follow the link either). */
bool js_scripts_click(JsRuntime *runtime, struct DomNode *node);

/** @brief Dispatches a synthetic event (`input`, `change`, `submit`, ...) at `node`; false when a listener called preventDefault(). */
bool js_scripts_dispatch_event(JsRuntime *runtime, struct DomNode *node, StrView type, bool bubbles);

/** @brief A user keystroke: a bubbling, cancelable KeyboardEvent (`keydown`/`keyup`) at `node` carrying `key`/`code`; false when a listener called preventDefault() (the host then skips its own binding for the key). */
bool js_scripts_dispatch_key(JsRuntime *runtime, struct DomNode *node, StrView type, StrView key, StrView code, bool shift, bool ctrl, bool alt);

/**
 * @brief Dispatches a synthetic keyboard event (keydown/keyup) at `node` with the `key` string
 * and modifier flags pages read (`e.ctrlKey && e.key === 'k'` global shortcuts).
 * @return False when a listener called preventDefault() (the host should swallow the key).
 */
bool js_scripts_dispatch_key_event(JsRuntime *runtime, struct DomNode *node, StrView type, StrView key, bool ctrl, bool shift, bool alt, bool meta);

/**
 * @brief Dispatches a synthetic event (scroll/resize) directly at the window object -- what a
 * page's `window.addEventListener('scroll', ...)` scroll-spy listens for.
 */
void js_scripts_dispatch_window_event(JsRuntime *runtime, StrView type);

/** @brief Whether the page registered any event listener at all (lets a host skip dispatch work for static pages). */
bool js_scripts_have_listeners(JsRuntime *runtime);

// Set true whenever script code mutates something that can change the CSS
// cascade -- a class (classList/className), id, style, or any other attribute --
// so the host can re-run html_compute_styles. Coarse and coalesced: the host
// reads and clears it once per frame (see ed_restyle_html_for_viewport), so
// e.g. a `body.classList.toggle('nav-open')` click reactively re-styles the page
// (a CSS rule keyed on `.nav-open` only takes effect after a re-cascade).
// Module-global because the mutation sites (js_set_prop / classList) have no
// HtmlDoc handle; single-threaded, so one flag is fine.
/** @brief Marks the style cascade dirty after a script DOM-attribute mutation. */
void js_mark_html_style_dirty(void);
/** @brief Returns whether a style-affecting mutation happened since the last call, clearing the flag. */
bool js_take_html_style_dirty(void);

#endif
