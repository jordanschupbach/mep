// HTML-preview panes: the session store, page loading and script start-up,
// history, form fields, the omnibar, `/` find in page and the Html-mode
// keys. See editor_html.h.

#include "editor_html.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "base/thread.h"
#include "editor_state.h"
#include "editor_theme.h"
#include "gfx/input.h"
#include "gfx/platform.h"
#include "http_client.h"
#include "js_engine.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten/em_js.h>
char *mep_js_read_file(const char *path_ptr) EM_IMPORT(mep_js_read_file);
#endif

static const float kWheelPixelsPerNotch = 50.0f;
static const float kWheelZoomStepPerNotch = 1.25f;

// std::min / std::max / std::clamp, operand order and all (NaN and -0.0
// come out as they did).
static float min_f(float a, float b) { return b < a ? b : a; }
static float max_f(float a, float b) { return a < b ? b : a; }
static float clamp_f(float v, float lo, float hi) { return v < lo ? lo : hi < v ? hi : v; }

static bool is_utf8_cont(char c) { return ((unsigned char)c & 0xC0) == 0x80; }

static bool tag_is(const DomNode *n, const char *tag) { return sv_eq_cstr(str_view(&n->tag), tag); }

// The same bytes the C++ original built by hand: no range checks, so a code
// point past U+10FFFF (or a surrogate) still yields its 4 (or 3) bytes.
static void push_utf8(Str *s, unsigned cp) {
    if (cp < 0x80) {
        str_push(s, (char)cp);
    } else if (cp < 0x800) {
        str_push(s, (char)(unsigned char)(0xC0 | (cp >> 6)));
        str_push(s, (char)(unsigned char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        str_push(s, (char)(unsigned char)(0xE0 | (cp >> 12)));
        str_push(s, (char)(unsigned char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(s, (char)(unsigned char)(0x80 | (cp & 0x3F)));
    } else {
        str_push(s, (char)(unsigned char)(0xF0 | (cp >> 18)));
        str_push(s, (char)(unsigned char)(0x80 | ((cp >> 12) & 0x3F)));
        str_push(s, (char)(unsigned char)(0x80 | ((cp >> 6) & 0x3F)));
        str_push(s, (char)(unsigned char)(0x80 | (cp & 0x3F)));
    }
}

static void drain_chars(void) {
    while (gfx_get_char_pressed() > 0) {
    }
}

static bool held(GfxKey key) { return gfx_is_key_pressed(key) || gfx_is_key_pressed_repeat(key); }

// --- Value types --------------------------------------------------------------------

void html_history_entry_init(HtmlHistoryEntry *e) { memset(e, 0, sizeof *e); }

void html_history_entry_free(HtmlHistoryEntry *e) {
    str_free(&e->origin);
    str_free(&e->source);
    str_free(&e->bytes);
}

void html_history_entry_copy(HtmlHistoryEntry *dst, const HtmlHistoryEntry *src) {
    str_set(&dst->origin, str_view(&src->origin));
    str_set(&dst->source, str_view(&src->source));
    str_set(&dst->bytes, str_view(&src->bytes));
}

static void history_clear(HtmlHistoryList *h) {
    for (size_t i = 0; i < h->len; i++) html_history_entry_free(&h->items[i]);
    h->len = 0;
}

static void history_push(HtmlHistoryList *h, StrView origin, StrView source, StrView bytes) {
    HtmlHistoryEntry e;
    html_history_entry_init(&e);
    str_set(&e.origin, origin);
    str_set(&e.source, source);
    str_set(&e.bytes, bytes);
    array_push(h, e);
}

void html_text_line_init(HtmlTextLine *l) { memset(l, 0, sizeof *l); }

void html_text_line_free(HtmlTextLine *l) {
    str_free(&l->text);
    array_free(&l->xs);
    html_text_line_init(l);
}

void html_text_line_copy(HtmlTextLine *dst, const HtmlTextLine *src) {
    str_set(&dst->text, str_view(&src->text));
    dst->x = src->x;
    dst->y = src->y;
    dst->w = src->w;
    dst->h = src->h;
    dst->xs.len = 0;
    array_reserve(&dst->xs, src->xs.len);
    if (src->xs.len) memcpy(dst->xs.items, src->xs.items, src->xs.len * sizeof(float));
    dst->xs.len = src->xs.len;
}

void html_text_line_list_free(HtmlTextLineList *l) {
    for (size_t i = 0; i < l->len; i++) html_text_line_free(&l->items[i]);
    array_free(l);
}

void html_match_init(HtmlMatch *m) { memset(m, 0, sizeof *m); }

void html_match_free(HtmlMatch *m) {
    array_free(&m->rects);
    str_free(&m->context);
    html_match_init(m);
}

void html_match_copy(HtmlMatch *dst, const HtmlMatch *src) {
    dst->rects.len = 0;
    array_reserve(&dst->rects, src->rects.len);
    if (src->rects.len) memcpy(dst->rects.items, src->rects.items, src->rects.len * sizeof(HtmlMatchRect));
    dst->rects.len = src->rects.len;
    str_set(&dst->context, str_view(&src->context));
    dst->hl_start = src->hl_start;
    dst->hl_end = src->hl_end;
}

void html_match_list_clear(HtmlMatchList *l) {
    for (size_t i = 0; i < l->len; i++) html_match_free(&l->items[i]);
    l->len = 0;
}

void html_match_list_free(HtmlMatchList *l) {
    html_match_list_clear(l);
    array_free(l);
}

static void match_list_assign(HtmlMatchList *dst, const HtmlMatchList *src) {
    html_match_list_clear(dst);
    array_reserve(dst, src->len);
    for (size_t i = 0; i < src->len; i++) {
        html_match_init(&dst->items[i]);
        html_match_copy(&dst->items[i], &src->items[i]);
    }
    dst->len = src->len;
}

// --- `/` matching -------------------------------------------------------------------

// The text around [pos, end) of `text` for a result list: ~16 bytes
// before and ~100 after, cut at a space near the edge where there is one,
// with an ellipsis where the text goes on. Same shape as the PDF
// search's snippets.
static void match_context(StrView text, size_t pos, size_t end, HtmlMatch *m) {
    const size_t kBefore = 16, kAfter = 100;
    size_t from = pos > kBefore ? pos - kBefore : 0;
    size_t to = end + kAfter < text.len ? end + kAfter : text.len;
    if (from > 0) {
        const size_t sp = sv_find_char(text, ' ', from);
        if (sp != SV_NPOS && sp < pos) from = sp + 1;
        while (from < pos && is_utf8_cont(text.ptr[from])) ++from;
    }
    if (to < text.len) {
        // std::string::rfind(' ', to): the last space at or before `to`.
        size_t sp = SV_NPOS;
        for (size_t i = to + 1; i > 0; i--) {
            if (text.ptr[i - 1] == ' ') {
                sp = i - 1;
                break;
            }
        }
        if (sp != SV_NPOS && sp >= end) to = sp;
        while (to > end && to < text.len && is_utf8_cont(text.ptr[to])) --to;
    }
    const size_t lead = from > 0 ? 3 : 0;
    str_clear(&m->context);
    if (lead) str_append(&m->context, SV_LIT("..."));
    str_append(&m->context, sv_make(text.ptr + from, to - from));
    if (to < text.len) str_append(&m->context, SV_LIT("..."));
    m->hl_start = (int)(lead + (pos - from));
    m->hl_end = (int)(lead + (end - from));
}

void editor_html_find_matches(const HtmlTextLine *lines, size_t line_count, StrView query, size_t context_limit,
                              HtmlMatchList *out) {
    // Whitespace in the query: one space, none at either end.
    Str q = STR_INIT;
    for (size_t i = 0; i < query.len; i++) {
        const char c = query.ptr[i];
        const bool ws = c == ' ' || c == '\t' || c == '\n' || c == '\r';
        if (ws) {
            if (q.len && q.ptr[q.len - 1] != ' ') str_push(&q, ' ');
        } else {
            str_push(&q, (char)tolower((unsigned char)c));
        }
    }
    while (q.len && q.ptr[q.len - 1] == ' ') str_truncate(&q, q.len - 1);
    if (!q.len) {
        str_free(&q);
        return;
    }
    // The page's lines as one text, a space between each, so a phrase can
    // wrap from one line onto the next.
    Str text = STR_INIT;
    size_t *starts = line_count ? (size_t *)xmalloc(xmul(line_count, sizeof(size_t))) : NULL;
    for (size_t i = 0; i < line_count; i++) {
        if (text.len) str_push(&text, ' ');
        starts[i] = text.len;
        str_append(&text, str_view(&lines[i].text));
    }
    Str lower = STR_INIT;
    str_set(&lower, str_view(&text));
    for (size_t i = 0; i < lower.len; i++) lower.ptr[i] = (char)tolower((unsigned char)lower.ptr[i]);
    const size_t first = out->len;
    size_t pos = 0;
    while ((pos = sv_find(str_view(&lower), str_view(&q), pos)) != SV_NPOS) {
        const size_t end = pos + q.len;
        HtmlMatch m;
        html_match_init(&m);
        // The first line starting after `pos`, then back one: the line it begins on.
        size_t li = 0;
        {
            size_t lo = 0, hi = line_count;
            while (lo < hi) {
                const size_t mid = lo + (hi - lo) / 2;
                if (pos < starts[mid]) hi = mid;
                else lo = mid + 1;
            }
            li = lo;
        }
        li = li > 0 ? li - 1 : 0;
        for (; li < line_count && starts[li] < end; ++li) {
            const HtmlTextLine *l = &lines[li];
            const size_t a = (pos > starts[li] ? pos : starts[li]) - starts[li];
            const size_t line_end = starts[li] + l->text.len;
            const size_t b = (line_end < end ? line_end : end) - starts[li];
            if (b <= a || l->xs.len != l->text.len + 1) continue;
            HtmlMatchRect r = {l->xs.items[a], l->y, l->xs.items[b] - l->xs.items[a], l->h};
            array_push(&m.rects, r);
        }
        if (m.rects.len) {
            if (out->len - first < context_limit) match_context(str_view(&text), pos, end, &m);
            array_push(out, m);
        } else {
            html_match_free(&m);
        }
        pos = end;
    }
    free(starts);
    str_free(&lower);
    str_free(&text);
    str_free(&q);
}

// --- Session store ------------------------------------------------------------------

struct EditorHtmlScriptSinks {
    Str source;  // for the error lines
};

static void page_console(void *ctx, StrView line) {
    (void)ctx;
    Str s = str_from(line);
    fprintf(stderr, "[page-console] %s\n", str_cstr(&s));
    str_free(&s);
}

static void page_script_error(void *ctx, StrView line) {
    const EditorHtmlScriptSinks *sinks = (const EditorHtmlScriptSinks *)ctx;
    Str s = str_from(line);
    fprintf(stderr, "[page-script-error] %s: %s\n", str_cstr(&sinks->source), str_cstr(&s));
    str_free(&s);
}

void editor_html_session_stop_scripts(HtmlSession *sess) {
    js_runtime_free(sess->js);
    sess->js = NULL;
    if (sess->js_sinks) {
        str_free(&sess->js_sinks->source);
        free(sess->js_sinks);
        sess->js_sinks = NULL;
    }
}

static void session_init(HtmlSession *s, int buffer_id) {
    memset(s, 0, sizeof *s);
    s->buffer_id = buffer_id;
    html_doc_init(&s->doc);
    s->styled_media_w = -1.0f;
    s->scroll_anim_target = -1.0f;
    s->zoom = 1.0f;
    s->theme_colors = true;
    s->chrome = true;
    s->search_current = -1;
    s->lines_zoom = 1.0f;
}

static void free_session(HtmlSession *s) {
    // The runtime points into the doc: it goes first.
    editor_html_session_stop_scripts(s);
    html_doc_free(&s->doc);
    str_free(&s->source);
    str_free(&s->origin);
    array_free(&s->fixed_panels);
    str_free(&s->omnibar_text);
    history_clear(&s->history);
    array_free(&s->history);
    html_text_line_list_free(&s->lines);
    str_free(&s->find_query);
    html_match_list_free(&s->find_matches);
    str_free(&s->search_query);
    html_match_list_free(&s->search_matches);
    free(s);
}

HtmlSession *editor_html_find(const EditorState *editor, int buffer_id) {
    if (!editor->htmldocs_.core.value_size) return NULL;
    HtmlSession **slot = (HtmlSession **)intmap_get(&editor->htmldocs_, (uint64_t)(int64_t)buffer_id);
    return slot ? *slot : NULL;
}

size_t editor_html_count(const EditorState *editor) { return intmap_len(&editor->htmldocs_); }

const HtmlSession *editor_html_at(const EditorState *editor, size_t index) {
    HtmlSession **slot = (HtmlSession **)intmap_value_at(&editor->htmldocs_, index);
    return slot ? *slot : NULL;
}

HtmlSession *editor_html_session_ensure(EditorState *editor, int buffer_id) {
    HtmlSession *found = editor_html_find(editor, buffer_id);
    if (found) return found;
    HtmlSession *s = (HtmlSession *)xmalloc(sizeof *s);
    session_init(s, buffer_id);
    IntMap *map = &editor->htmldocs_;
    if (!map->core.value_size) intmap_init(map, sizeof(HtmlSession *));
    bool added;
    HtmlSession **slot = (HtmlSession **)intmap_put(map, (uint64_t)(int64_t)buffer_id, &added);
    *slot = s;
    return s;
}

bool editor_html_session_remove(EditorState *editor, int buffer_id) {
    if (!editor->htmldocs_.core.value_size) return false;
    HtmlSession *s = NULL;
    if (!intmap_remove(&editor->htmldocs_, (uint64_t)(int64_t)buffer_id, &s)) return false;
    free_session(s);
    return true;
}

void editor_html_free_all(EditorState *editor) {
    IntMap *map = &editor->htmldocs_;
    if (!map->core.value_size) return;
    for (size_t i = 0; i < intmap_len(map); i++) free_session(*(HtmlSession **)intmap_value_at(map, i));
    intmap_free(map);
}

static int cmp_int(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = *(const int *)a, y = *(const int *)b;
    return x < y ? -1 : x > y;
}

void editor_html_buffer_ids(const EditorState *editor, EditorHtmlIdList *out) {
    const size_t first = out->len;
    for (size_t i = 0; i < editor_html_count(editor); i++) array_push(out, editor_html_at(editor, i)->buffer_id);
    sort_stable(out->items + first, out->len - first, sizeof(int), cmp_int, NULL);
}

// --- Per-frame state ----------------------------------------------------------------

void editor_html_restyle_for_viewport(EditorState *editor, int buffer_id, float viewport_w, float viewport_h, bool dark) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return;
    // Re-cascade when the pane's size/theme changed OR a script mutated a class/
    // style/attribute this frame (js_take_html_style_dirty, coalesced + cleared) --
    // the latter is what makes `body.classList.toggle('nav-open')` reactively
    // apply its `.nav-open`-keyed rules (e.g. sliding the off-canvas drawer in).
    const bool dirty = js_take_html_style_dirty();
    if (!dirty && sess->styled_media_w == viewport_w && sess->styled_media_dark == dark) return;
    html_set_css_media_context(viewport_w, viewport_h, dark);
    html_compute_styles(&sess->doc);
    sess->styled_media_w = viewport_w;
    sess->styled_media_dark = dark;
}

void editor_html_sync_viewport_state(EditorState *editor, int buffer_id, float scroll_y, float view_w, float view_h) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return;
    const bool scrolled = sess->doc.view_scroll_y != scroll_y;
    const bool resized = sess->doc.view_w != view_w || sess->doc.view_h != view_h;
    sess->doc.view_scroll_y = scroll_y;
    sess->doc.view_w = view_w;
    sess->doc.view_h = view_h;
    if (sess->js && js_scripts_have_listeners(sess->js)) {
        if (scrolled) js_scripts_dispatch_window_event(sess->js, SV_LIT("scroll"));
        if (resized) js_scripts_dispatch_window_event(sess->js, SV_LIT("resize"));
    }
}

void editor_html_advance_scroll_animation(EditorState *editor, int buffer_id, float max_scroll, float dt) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return;
    if (sess->doc.scroll_request_y >= 0.0f) {
        // Land the section just under the top edge, matching the site's own
        // ACTIVE_OFFSET band so the scroll-spy immediately marks it active.
        sess->scroll_anim_target = clamp_f(sess->doc.scroll_request_y - 12.0f, 0.0f, max_scroll);
        sess->doc.scroll_request_y = -1.0f;
    }
    if (sess->scroll_anim_target < 0.0f) return;
    const float target = clamp_f(sess->scroll_anim_target, 0.0f, max_scroll);
    // Exponential ease-out (~0.3s to settle), snapping at the end.
    const float alpha = 1.0f - expf(-dt / 0.1f);
    sess->scroll_y += (target - sess->scroll_y) * alpha;
    if (fabsf(target - sess->scroll_y) < 1.0f) {
        sess->scroll_y = target;
        sess->scroll_anim_target = -1.0f;
    }
}

void editor_html_clear_fixed_panels(EditorState *editor, int buffer_id) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (sess) sess->fixed_panels.len = 0;
}

void editor_html_add_fixed_panel(EditorState *editor, int buffer_id, DomNode *node, float x, float y, float w, float h,
                                 float max_scroll) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess || max_scroll <= 0.0f) return;  // only overflowing panels are scrollable
    EditorHtmlFixedPanel p = {node, x, y, w, h, max_scroll};
    array_push(&sess->fixed_panels, p);
}

bool editor_html_scroll_fixed_panel_at(EditorState *editor, float mouse_x, float mouse_y, float dy) {
    HtmlSession *sess = editor_html_find(editor, editor_html_host_current_buffer(editor));
    if (!sess || dy == 0.0f) return false;
    // Later panels paint over earlier ones, so hit-test back to front.
    for (size_t i = sess->fixed_panels.len; i > 0; i--) {
        const EditorHtmlFixedPanel *p = &sess->fixed_panels.items[i - 1];
        if (!p->node) continue;
        if (mouse_x < p->x || mouse_x > p->x + p->w || mouse_y < p->y || mouse_y > p->y + p->h) continue;
        p->node->fixed_scroll_y = clamp_f(p->node->fixed_scroll_y - dy * kWheelPixelsPerNotch, 0.0f, p->max_scroll);
        return true;
    }
    return false;
}

void editor_html_resize_viewport(EditorState *editor, int buffer_id, int w, int h) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return;
    sess->viewport_w = w;
    sess->viewport_h = h;
}

void editor_html_clamp_scroll(EditorState *editor, int buffer_id, float max_scroll) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return;
    sess->scroll_y = clamp_f(sess->scroll_y, 0.0f, max_scroll);
}

void editor_html_advance_media(EditorState *editor, int buffer_id, double seconds) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (sess) html_advance_media_clock(&sess->doc, seconds);
}

bool editor_html_pump_scripts(EditorState *editor, int buffer_id) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess || !sess->js) return false;
    return js_pump_scripts(sess->js);
}

bool editor_html_settle_scripts(EditorState *editor, int buffer_id, int budget_ms) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess || !sess->js) return true;
    const int64_t start = time_monotonic_ns();
    for (;;) {
        js_pump_scripts(sess->js);
        const double wake = js_scripts_next_wake_ms(sess->js);
        if (wake < 0) return true;
        // A self-testing page announces it is still working in its title.
        const bool running = sv_starts_with(str_view(&sess->doc.title), SV_LIT("RUNNING"));
        if (!running && wake > 1500) return true;
        if ((time_monotonic_ns() - start) / 1000000 > budget_ms) return false;
        thread_sleep_ms((uint32_t)(long)(16.0 < wake ? 16.0 : wake));
    }
}

const DomNode *editor_html_focused_field(const EditorState *editor, int buffer_id) {
    const HtmlSession *sess = editor_html_find(editor, buffer_id);
    return sess ? sess->focused_field : NULL;
}

// --- Form fields, clicks, hover -----------------------------------------------------

static bool is_text_field(const DomNode *node) {
    if (!node || node->type != DOM_ELEMENT) return false;
    if (tag_is(node, "textarea")) return true;
    if (!tag_is(node, "input")) return false;
    const Str *type = dom_attr(node, "type");
    if (!type) return true;
    static const char *const kTextTypes[] = {"", "text", "search", "email", "url", "tel", "password", "number"};
    for (size_t i = 0; i < sizeof kTextTypes / sizeof kTextTypes[0]; i++)
        if (sv_eq_cstr(str_view(type), kTextTypes[i])) return true;
    return false;
}

static DomNode *find_element_by_id(DomNode *node, StrView id) {
    if (!node) return NULL;
    if (node->type == DOM_ELEMENT) {
        const Str *v = dom_attr(node, "id");
        if (v && sv_eq(str_view(v), id)) return node;
    }
    for (size_t i = 0; i < node->children.len; i++) {
        DomNode *found = find_element_by_id(node->children.items[i], id);
        if (found) return found;
    }
    return NULL;
}

static void clear_focus(DomNode *node) {
    if (!node) return;
    node->interaction_focus = false;
    for (size_t i = 0; i < node->children.len; i++) clear_focus(node->children.items[i]);
}

static DomNode *first_control(DomNode *at) {
    for (size_t i = 0; i < at->children.len; i++) {
        DomNode *child = at->children.items[i];
        if (tag_is(child, "input") || tag_is(child, "select") || tag_is(child, "textarea") || tag_is(child, "button")) return child;
        DomNode *found = first_control(child);
        if (found) return found;
    }
    return NULL;
}

static void collect_options(DomNode *at, DomNodePtrList *out) {
    for (size_t i = 0; i < at->children.len; i++) {
        DomNode *child = at->children.items[i];
        if (tag_is(child, "option")) array_push(out, child);
        else collect_options(child, out);
    }
}

static void dispatch(HtmlSession *sess, DomNode *node, const char *type, bool bubbles) {
    js_scripts_dispatch_event(sess->js, node, sv_from_cstr(type), bubbles);
}

bool editor_html_click_node(EditorState *editor, int buffer_id, DomNode *node) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess || !node) return true;
    // Leaving a text field commits it: `change` fires on blur, as in a browser.
    if (sess->focused_field && sess->focused_field != node) {
        DomNode *left = sess->focused_field;
        sess->focused_field = NULL;
        left->interaction_focus = false;
        if (sess->js) {
            dispatch(sess, left, "change", true);
            dispatch(sess, left, "blur", false);
        }
    }
    // A <label> forwards its click to the control it labels.
    DomNode *target = node;
    for (DomNode *cur = node; cur; cur = cur->parent) {
        if (!tag_is(cur, "label")) continue;
        DomNode *control = first_control(cur);
        if (control) target = control;
        // <label for="id">: the control is wherever that id is.
        const Str *for_id = dom_attr(cur, "for");
        if (for_id && for_id->len) {
            DomNode *by_id = find_element_by_id(sess->doc.root, str_view(for_id));
            if (by_id) target = by_id;
        }
        break;
    }
    if (is_text_field(target) && !dom_has_attr(target, "disabled") && !dom_has_attr(target, "readonly")) {
        clear_focus(sess->doc.root);
        target->interaction_focus = true;
        sess->focused_field = target;
        if (sess->js) dispatch(sess, target, "focus", false);
    }
    if (tag_is(target, "select") && !dom_has_attr(target, "disabled")) {
        // No popup list yet: each click steps to the next option.
        DomNodePtrList options = {NULL, 0, 0};
        collect_options(target, &options);
        if (options.len) {
            size_t current = 0;
            for (size_t i = 0; i < options.len; ++i) {
                const Str *live = dom_attr(options.items[i], "\x01selected");
                if (live ? sv_eq_cstr(str_view(live), "1") : dom_has_attr(options.items[i], "selected")) current = i;
            }
            const size_t next = (current + 1) % options.len;
            for (size_t i = 0; i < options.len; ++i)
                umap_set(&options.items[i]->attrs, SV_LIT("\x01selected"), i == next ? SV_LIT("1") : SV_LIT("0"));
            const Str *value = dom_attr(options.items[next], "value");
            Str text = STR_INIT;
            const DomNode *opt = options.items[next];
            for (size_t i = 0; i < opt->children.len; i++)
                if (opt->children.items[i]->type == DOM_TEXT) str_append(&text, str_view(&opt->children.items[i]->text));
            str_set(&target->form_value, value ? str_view(value) : str_view(&text));
            str_free(&text);
        }
        array_free(&options);
    }
    if (!sess->js) {
        // A static page still gets the control's own behaviour.
        const Str *type = dom_attr(target, "type");
        if (tag_is(target, "input") && type && sv_eq_cstr(str_view(type), "checkbox")) target->form_checked = !target->form_checked;
        if (tag_is(target, "input") && type && sv_eq_cstr(str_view(type), "radio")) html_check_radio(target);
        // :checked rules (a CSS-only tab strip) follow the new state.
        html_compute_styles(&sess->doc);
        return true;
    }
    const bool proceed = js_scripts_click(sess->js, target);
    if (tag_is(target, "select")) {
        dispatch(sess, target, "input", true);
        dispatch(sess, target, "change", true);
    }
    return proceed;
}

typedef struct HoverWalk {
    const DomNodePtrList *chain;
    bool changed;
} HoverWalk;

static void hover_walk(HoverWalk *w, DomNode *cur) {
    if (!cur) return;
    bool want = false;
    for (size_t i = 0; i < w->chain->len && !want; i++) want = w->chain->items[i] == cur;
    if (cur->interaction_hover != want) {
        cur->interaction_hover = want;
        w->changed = true;
    }
    for (size_t i = 0; i < cur->children.len; i++) hover_walk(w, cur->children.items[i]);
    if (cur->shadow_root) hover_walk(w, cur->shadow_root);
}

bool editor_html_hover_node(EditorState *editor, int buffer_id, DomNode *node) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return false;
    if (sess->hover_node == node) return false;
    sess->hover_node = node;
    DomNodePtrList chain = {NULL, 0, 0};
    for (DomNode *cur = node; cur; cur = cur->parent) array_push(&chain, cur);
    HoverWalk w = {&chain, false};
    hover_walk(&w, sess->doc.root);
    array_free(&chain);
    if (w.changed) html_compute_styles(&sess->doc);
    return w.changed;
}

// --- Pages --------------------------------------------------------------------------

// The DOM/JS layer reaches the network only through this hook (see
// html_set_url_fetcher, html_doc.h): plain sockets for http://, a curl
// subprocess for https:// (http_client.h).
static void fetch_url(void *ctx, StrView url, HtmlFetchResponse *out) {
    (void)ctx;
    Str u = str_from(url);
    HttpReply reply;
    http_reply_init(&reply);
    http_get(str_cstr(&u), 10000, &reply);
    str_free(&u);
    if (reply.ok) {
        out->status = reply.status;
        http_reply_content_type(&reply, &out->content_type);
        str_set(&out->url, str_view(&reply.url));
        str_set(&out->body, str_view(&reply.body));
    }
    str_set(&out->error, str_view(&reply.error));
    http_reply_free(&reply);
}

static void parent_dir(StrView path, StrView *out) {
    StrView name;
    path_split_parent(path, out, &name);
}

// Parses `bytes` into `sess`'s DOM and starts its scripts -- shared by
// opening a page (a fresh session), reload, navigation and history. A
// failing script can't leave the DOM half-mutated in a way that matters
// here (see js_engine.h).
static void populate_session(EditorState *editor, HtmlSession *sess, StrView origin_in, StrView source_in,
                             const unsigned char *bytes, size_t len) {
    // Copies: the views may point into the session being repopulated.
    Str origin = str_from(origin_in), source = str_from(source_in);
    str_set(&sess->origin, str_view(&origin));
    str_set(&sess->source, str_view(&source));
    editor_html_session_stop_scripts(sess);  // the old page's runtime points into the tree being replaced
    for (size_t i = 0; i < sess->lines.len; i++) html_text_line_free(&sess->lines.items[i]);
    sess->lines.len = 0;
    str_clear(&sess->find_query);
    html_match_list_clear(&sess->find_matches);
    html_match_list_clear(&sess->search_matches);
    sess->search_current = -1;
    str_clear(&sess->search_query);
    sess->lines_request = false;
    sess->focused_field = NULL;
    sess->hover_node = NULL;
    html_doc_free(&sess->doc);
    html_doc_init(&sess->doc);
    html_parse(sv_make((const char *)bytes, len), &sess->doc, true, true);
    const bool remote_origin = sv_starts_with(str_view(&origin), SV_LIT("http://")) || sv_starts_with(str_view(&origin), SV_LIT("https://"));
    static bool fetcher_installed = false;
    if (!fetcher_installed) {
        html_set_url_fetcher(fetch_url, NULL);
        fetcher_installed = true;
    }
    // Seed the media context's color-scheme from the editor theme BEFORE any
    // page script runs: the standard theme-restore head script asks
    // `matchMedia('(prefers-color-scheme: dark)')` on its very first line,
    // and must see the answer a real browser on this desktop would give.
    {
        ThemeColor nb = {0, 0, 0, 255};
        const bool ui_dark = !editor_theme_resolve(editor, SV_LIT("NormalBg"), &nb) ||
                             (0.299 * nb.r + 0.587 * nb.g + 0.114 * nb.b) < 128.0;
        html_set_css_media_context(1280.0f, 800.0f, ui_dark);  // dims refined by the first drawn frame
    }
    StrView dir;
    parent_dir(str_view(&source), &dir);
    if (remote_origin) {
        // A page that came over http(s) renders with its OWN colors and
        // stylesheets, like a real browser -- the reading-mode theme recolor
        // stays the default only for local documents (rendered help/org).
        // Ctrl-R still toggles either way.
        sess->theme_colors = false;
        // A page that came over http(s) loads its stylesheets and scripts
        // from there too, resolved against its own URL, before its scripts
        // run -- without this a served page is unstyled and inert.
        str_set(&sess->doc.document_url, str_view(&origin));
        html_load_remote_resources(&sess->doc, str_view(&origin));
    } else {
        str_set(&sess->doc.document_url, SV_LIT("file://"));
        str_append(&sess->doc.document_url, str_view(&source));
        html_load_local_resources(&sess->doc, dir);
    }
    // Local <audio>/<video> sources are decoded before scripts so
    // `duration`/`readyState` are already meaningful to inline code.
    html_load_media(&sess->doc, dir);
    // A PAGE's own script problems are the page author's business, not the
    // person browsing: real browsers put them in the devtools console, never
    // in browser chrome. Log them for debugging instead of raising an error
    // toast over the pane. Console messages likewise stay out of the
    // notification stream.
    EditorHtmlScriptSinks *sinks = (EditorHtmlScriptSinks *)xmalloc(sizeof *sinks);
    sinks->source = source;  // moved
    source = (Str)STR_INIT;
    sess->js_sinks = sinks;
    sess->js = js_start_scripts(&sess->doc, page_console, NULL, page_script_error, sinks);
    sess->scroll_y = 0;
    sess->hover_node = NULL;  // the previous page's DOM is gone
    sess->omnibar_active = false;
    str_free(&origin);
    str_free(&source);
}

// Dedup is by `source`, not by Buffer::filename the way the image/PDF opens
// dedup by their own path -- for a real local .html file they're the same
// string anyway, but mep.browse_command (kBuiltinTextTools) fetches a remote
// URL to a fresh temp file per open specifically so this dedup can never
// mistake stale cached content for a re-fetch. An existing session is reused
// as-is rather than re-parsed. (When two sessions share a source -- possible
// after a reload or navigation -- the lowest buffer id wins; the C++ map's
// pick was its unspecified iteration order.)
void editor_html_open_in_place(EditorState *editor, StrView origin, StrView source, const unsigned char *bytes, size_t len) {
    int buffer_id = -1;
    for (size_t i = 0; i < editor_html_count(editor); i++) {
        const HtmlSession *s = editor_html_at(editor, i);
        if (sv_eq(str_view(&s->source), source) && (buffer_id < 0 || s->buffer_id < buffer_id)) buffer_id = s->buffer_id;
    }
    // A plain-text buffer may already exist for this exact path (the
    // Ctrl-E/Ctrl-V view toggle, or `:e` force_text) -- reuse it instead of
    // pushing a second buffer with the same filename.
    if (buffer_id < 0) buffer_id = editor_html_host_find_buffer(editor, source);
    if (buffer_id < 0) buffer_id = editor_html_host_create_buffer(editor, source);
    if (!editor_html_find(editor, buffer_id)) {
        if (editor_html_host_modified(editor, buffer_id)) {
            editor_html_convert_to_html(editor, buffer_id);
            editor_html_host_show_buffer(editor, buffer_id);
            editor_html_host_sync_mode(editor);
            return;
        }
        StrList none = STRLIST_INIT;
        editor_html_host_set_lines(editor, buffer_id, &none);
        // Built in its final home: the page's live script runtime keeps
        // pointers into sess->doc, so the session must never be moved.
        HtmlSession *sess = editor_html_session_ensure(editor, buffer_id);
        populate_session(editor, sess, origin, source, bytes, len);
        history_push(&sess->history, origin, source, sv_make((const char *)bytes, len));
    }
    editor_html_host_show_buffer(editor, buffer_id);
    editor->pending_g_ = false;  // avoid gg/G leakage from whatever mode preceded this
    str_clear(&editor->status_message_);
    editor_html_host_sync_mode(editor);
}

// Reload (mep.browse_reload) and address-bar navigation (mep.browse_open_bar)
// both funnel through here. No dedup and no pane switch: `buffer_id` must
// already be a live html session, or this is a silent no-op (the pane could
// have been closed while a slow fetch ran).
void editor_html_reload_buffer(EditorState *editor, int buffer_id, StrView origin, StrView source, const unsigned char *bytes,
                               size_t len) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return;
    if (editor_html_host_modified(editor, buffer_id)) {
        str_set(&editor->status_message_, SV_LIT("Save the HTML source before navigating"));
        return;
    }
    editor_html_host_set_filename(editor, buffer_id, source);
    populate_session(editor, sess, origin, source, bytes, len);
}

void editor_html_navigate_buffer(EditorState *editor, int buffer_id, StrView origin, StrView source, const unsigned char *bytes,
                                 size_t len) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return;
    if (editor_html_host_modified(editor, buffer_id)) {
        str_set(&editor->status_message_, SV_LIT("Save the HTML source before navigating"));
        return;
    }
    if (sess->history.len) {
        for (size_t i = sess->history_index + 1; i < sess->history.len; i++) html_history_entry_free(&sess->history.items[i]);
        sess->history.len = sess->history_index + 1;
    }
    history_push(&sess->history, origin, source, sv_make((const char *)bytes, len));
    sess->history_index = sess->history.len - 1;
    editor_html_host_set_filename(editor, buffer_id, source);
    populate_session(editor, sess, origin, source, bytes, len);
}

bool editor_html_navigate_history(EditorState *editor, int buffer_id, int direction) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess || editor_html_host_modified(editor, buffer_id) || direction == 0 || !sess->history.len) return false;
    if ((direction < 0 && sess->history_index == 0) || (direction > 0 && sess->history_index + 1 >= sess->history.len)) return false;
    sess->history_index = (size_t)((int)sess->history_index + (direction < 0 ? -1 : 1));
    const HtmlHistoryEntry *entry = &sess->history.items[sess->history_index];
    editor_html_host_set_filename(editor, buffer_id, str_view(&entry->source));
    populate_session(editor, sess, str_view(&entry->origin), str_view(&entry->source), (const unsigned char *)entry->bytes.ptr,
                     entry->bytes.len);
    return true;
}

void editor_html_begin_omnibar_edit(EditorState *editor, int buffer_id) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return;
    sess->omnibar_active = true;
    str_set(&sess->omnibar_text, str_view(&sess->origin));
    sess->omnibar_cursor = sess->omnibar_text.len;
    sess->omnibar_select_all = true;
}

StrView editor_html_title(const EditorState *editor, int buffer_id) {
    const HtmlSession *sess = editor_html_find(editor, buffer_id);
    return sess ? str_view(&sess->doc.title) : SV_LIT("");
}

static void source_lines_walk(const DomNode *n, EditorHtmlSourceLineList *out) {
    if (n->type != DOM_ELEMENT) return;
    const Str *at = dom_attr(n, "data-line");
    if (at && n->layout_h > 0.0f) {
        EditorHtmlSourceLine s;
        s.line = atoi(str_cstr(at));
        const Str *end = dom_attr(n, "data-line-end");
        s.line_end = end ? atoi(str_cstr(end)) : s.line;
        s.y = n->layout_y;
        s.h = n->layout_h;
        if (s.line > 0) array_push(out, s);
    }
    for (size_t i = 0; i < n->children.len; i++) source_lines_walk(n->children.items[i], out);
}

static int cmp_source_line(const void *a, const void *b, void *ctx) {
    (void)ctx;
    const int x = ((const EditorHtmlSourceLine *)a)->line, y = ((const EditorHtmlSourceLine *)b)->line;
    return x < y ? -1 : x > y;
}

void editor_html_source_lines(const EditorState *editor, int buffer_id, EditorHtmlSourceLineList *out) {
    const HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess || !sess->doc.root) return;
    const size_t first = out->len;
    source_lines_walk(sess->doc.root, out);
    sort_stable(out->items + first, out->len - first, sizeof(EditorHtmlSourceLine), cmp_source_line, NULL);
}

void editor_html_scroll_to(EditorState *editor, int buffer_id, float y) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return;
    // A jump, not scrollIntoView's glide: that only advances on frames mep
    // actually draws, and an idle editor stops drawing partway there.
    sess->scroll_y = max_f(0.0f, y);
    sess->scroll_anim_target = -1.0f;
}

// Lines as the C++ SplitIntoLines cut them: '\n'-separated, a '\r' before
// the '\n' dropped, no empty last line for a trailing newline.
static void split_lines(StrView content, StrList *out) {
    size_t start = 0;
    while (start < content.len) {
        const size_t nl = sv_find_char(content, '\n', start);
        if (nl == SV_NPOS) {
            strlist_push(out, sv_tail(content, start));
            break;
        }
        StrView line = sv_make(content.ptr + start, nl - start);
        if (line.len && line.ptr[line.len - 1] == '\r') line.len--;
        strlist_push(out, line);
        start = nl + 1;
    }
}

void editor_html_convert_to_text(EditorState *editor, int buffer_id) {
    if (!editor_html_find(editor, buffer_id)) return;
    // A preview of unsaved source keeps the buffer's original lines and undo history.
    if (editor_html_host_modified(editor, buffer_id)) {
        editor_html_session_remove(editor, buffer_id);
        editor->change_epoch_++;
        return;
    }
    Str path = STR_INIT;
    editor_html_host_filename(editor, buffer_id, &path);
    StrList lines = STRLIST_INIT;
#if defined(__EMSCRIPTEN__)
    char *result = mep_js_read_file(str_cstr(&path));
    StrView res = sv_from_cstr(result);
    if (sv_starts_with(res, SV_LIT("OK\n"))) split_lines(sv_tail(res, 3), &lines);
    free(result);
#else
    Str content = STR_INIT;
    if (fs_read_file(str_cstr(&path), &content)) split_lines(str_view(&content), &lines);
    str_free(&content);
#endif
    str_free(&path);
    editor_html_session_remove(editor, buffer_id);
    editor_html_host_set_lines(editor, buffer_id, &lines);
    strlist_free(&lines);
    // Bumps mep.buffer_change_epoch() so the polling mep.on_buffer_changed
    // hooks (syntax highlighting, colorizer, folds, ...) notice this buffer
    // now has real content -- the buffer id and filename are unchanged
    // across the toggle, and this bypasses the normal edit path (no undo
    // entry: this isn't a user edit).
    editor->change_epoch_++;
}

void editor_html_convert_to_html(EditorState *editor, int buffer_id) {
    if (editor_html_find(editor, buffer_id)) return;
    Str content = STR_INIT, path = STR_INIT;
    editor_html_host_text(editor, buffer_id, &content);
    editor_html_host_filename(editor, buffer_id, &path);
    HtmlSession *sess = editor_html_session_ensure(editor, buffer_id);  // in place: see editor_html_open_in_place
    populate_session(editor, sess, str_view(&path), str_view(&path), (const unsigned char *)content.ptr, content.len);
    history_push(&sess->history, str_view(&path), str_view(&path), str_view(&content));
    if (!editor_html_host_modified(editor, buffer_id)) {
        StrList none = STRLIST_INIT;
        editor_html_host_set_lines(editor, buffer_id, &none);
    }
    str_free(&content);
    str_free(&path);
    // See editor_html_convert_to_text on this bump.
    editor->change_epoch_++;
}

int editor_html_toggle_view(EditorState *editor) {
    // :HtmlViewToggle (<leader>bv): the same pair Ctrl-E / Ctrl-V drive
    // from the keyboard, as a command -- the HTML counterpart of
    // :MepmlViewToggle, :OrgViewToggle and :MarkdownViewToggle.
    const int buffer_id = editor_html_host_current_buffer(editor);
    if (buffer_id < 0 || (size_t)buffer_id >= editor->buffers_.len) return -1;
    Str path = STR_INIT;
    editor_html_host_filename(editor, buffer_id, &path);
    const bool html_file = html_is_path(str_view(&path));
    str_free(&path);
    if (!html_file) return -1;
    const bool rendered = editor_html_find(editor, buffer_id) != NULL;
    if (rendered) editor_html_convert_to_text(editor, buffer_id);
    else editor_html_convert_to_html(editor, buffer_id);
    editor_html_host_show_buffer(editor, -1);
    str_clear(&editor->status_message_);
    editor_html_host_sync_mode(editor);
    return rendered ? 0 : 1;
}

// --- `/` find in page ---------------------------------------------------------------

void editor_html_request_lines(EditorState *editor, int buffer_id) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (sess) sess->lines_request = true;
}

bool editor_html_take_lines_request(EditorState *editor, int buffer_id) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess || !sess->lines_request) return false;
    sess->lines_request = false;
    return true;
}

bool editor_html_lines_stale(const EditorState *editor, int buffer_id, float total_h) {
    const HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess || !sess->search_matches.len) return false;
    return sess->lines_zoom != sess->zoom || sess->lines_view_w != sess->viewport_w || sess->lines_total_h != total_h;
}

void editor_html_set_lines(EditorState *editor, int buffer_id, HtmlTextLineList *lines, float total_h, bool open_picker) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) {
        html_text_line_list_free(lines);
        return;
    }
    html_text_line_list_free(&sess->lines);
    sess->lines = *lines;
    *lines = (HtmlTextLineList){NULL, 0, 0};
    sess->lines_zoom = sess->zoom;
    sess->lines_view_w = sess->viewport_w;
    sess->lines_total_h = total_h;
    html_match_list_clear(&sess->find_matches);
    // The same search on the relaid-out text, still on the same match.
    if (sess->search_query.len) {
        html_match_list_clear(&sess->search_matches);
        editor_html_find_matches(sess->lines.items, sess->lines.len, str_view(&sess->search_query), 0, &sess->search_matches);
        const int n = (int)sess->search_matches.len;
        sess->search_current = n == 0 ? -1 : (n - 1 < sess->search_current ? n - 1 : sess->search_current);
    }
    if (open_picker) editor_html_host_open_search(editor, buffer_id);
}

const HtmlMatchList *editor_html_find_text(EditorState *editor, int buffer_id, StrView query) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return NULL;
    Str q = str_from(query);  // `query` may be find_query itself
    str_set(&sess->find_query, str_view(&q));
    str_free(&q);
    html_match_list_clear(&sess->find_matches);
    editor_html_find_matches(sess->lines.items, sess->lines.len, str_view(&sess->find_query), EDITOR_HTML_FIND_RESULT_LIMIT,
                             &sess->find_matches);
    return &sess->find_matches;
}

void editor_html_step_match(EditorState *editor, HtmlSession *sess, int delta) {
    const int n = (int)sess->search_matches.len;
    if (n == 0) return;
    sess->search_current = sess->search_current < 0 ? 0 : (((sess->search_current + delta) % n) + n) % n;
    const HtmlMatch *m = &sess->search_matches.items[sess->search_current];
    const HtmlMatchRect *r = &m->rects.items[0];
    str_clear(&editor->status_message_);
    str_appendf(&editor->status_message_, "[%d/%d] ", sess->search_current + 1, n);
    str_append(&editor->status_message_, str_view(&sess->search_query));
    // Centre the match in the pane; the next draw's clamp keeps it on the page.
    sess->scroll_y = max_f(0.0f, r->y + r->h / 2.0f - (float)sess->viewport_h / 2.0f);
    sess->scroll_anim_target = -1.0f;
}

void editor_html_goto_match(EditorState *editor, int buffer_id, int index) {
    HtmlSession *sess = editor_html_find(editor, buffer_id);
    if (!sess) return;
    if (index < 0 || index >= (int)sess->find_matches.len) return;
    match_list_assign(&sess->search_matches, &sess->find_matches);
    sess->search_current = index;
    str_set(&sess->search_query, str_view(&sess->find_query));
    editor_html_step_match(editor, sess, 0);
}

void editor_html_clear_search(EditorState *editor, HtmlSession *sess) {
    str_clear(&editor->status_message_);
    str_clear(&sess->search_query);
    html_match_list_clear(&sess->search_matches);
    sess->search_current = -1;
}

// --- Keys and wheel -----------------------------------------------------------------

static size_t prev_boundary(const Str *text, size_t at) {
    if (at == 0) return at;
    at--;
    while (at > 0 && is_utf8_cont(text->ptr[at])) at--;
    return at;
}

static size_t next_boundary(const Str *text, size_t at) {
    if (at >= text->len) return text->len;
    at++;
    while (at < text->len && is_utf8_cont(text->ptr[at])) at++;
    return at;
}

static void clipboard_text(Str *out) {
    size_t len = 0;
    char *p = gfx_get_clipboard_text(&len);
    if (p) str_append_n(out, p, len);
    free(p);
}

static DomNode *find_script_focused(DomNode *n) {
    if (n->interaction_focus && is_text_field(n)) return n;
    for (size_t i = 0; i < n->children.len; i++) {
        DomNode *found = find_script_focused(n->children.items[i]);
        if (found) return found;
    }
    return NULL;
}

// A focused form field owns the keyboard the way the omnibar does:
// characters edit its value and raise `input` (what frameworks listen to),
// Enter submits the enclosing form, Escape/Tab leave the field.
static void field_input(HtmlSession *sess, bool ctrl) {
    DomNode *field = sess->focused_field;
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE) || gfx_is_key_pressed(GFX_KEY_TAB)) {
        drain_chars();
        field->interaction_focus = false;
        sess->focused_field = NULL;
        if (sess->js) {
            dispatch(sess, field, "change", true);
            dispatch(sess, field, "blur", false);
        }
        return;
    }
    Str *value = &field->form_value;
    if (held(GFX_KEY_BACKSPACE) && value->len) {
        size_t at = value->len - 1;
        while (at > 0 && is_utf8_cont(value->ptr[at])) at--;
        str_truncate(value, at);
        if (sess->js) dispatch(sess, field, "input", true);
    }
    if (ctrl && gfx_is_key_pressed(GFX_KEY_U)) {
        str_clear(value);
        if (sess->js) dispatch(sess, field, "input", true);
    }
    if (ctrl && gfx_is_key_pressed(GFX_KEY_V)) {
        clipboard_text(value);
        if (sess->js) dispatch(sess, field, "input", true);
    }
    if (gfx_is_key_pressed(GFX_KEY_ENTER) || gfx_is_key_pressed(GFX_KEY_KP_ENTER)) {
        drain_chars();
        if (tag_is(field, "textarea")) {
            str_push(value, '\n');
            if (sess->js) dispatch(sess, field, "input", true);
            return;
        }
        if (sess->js) {
            dispatch(sess, field, "change", true);
            for (DomNode *form = field->parent; form; form = form->parent) {
                if (tag_is(form, "form")) {
                    dispatch(sess, form, "submit", true);
                    break;
                }
            }
        }
        return;
    }
    bool typed = false;
    for (int codepoint = gfx_get_char_pressed(); codepoint > 0; codepoint = gfx_get_char_pressed()) {
        if (ctrl || codepoint < 0x20) continue;
        push_utf8(value, (unsigned)codepoint);
        typed = true;
    }
    if (typed && sess->js) dispatch(sess, field, "input", true);
}

// Omnibar edit mode owns the keyboard: printable characters insert at the
// caret, the usual line-editing keys move/delete, Enter navigates (through
// the Lua :MepBrowseGo command, which normalizes the text --
// "localhost:8000" -> http://localhost:8000 -- and loads it into this
// pane), Escape abandons.
static void omnibar_input(EditorState *editor, HtmlSession *sess, bool ctrl) {
    Str *text = &sess->omnibar_text;
    size_t *caret = &sess->omnibar_cursor;
    if (*caret > text->len) *caret = text->len;
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        sess->omnibar_active = false;
        drain_chars();
        return;
    }
    if (gfx_is_key_pressed(GFX_KEY_ENTER) || gfx_is_key_pressed(GFX_KEY_KP_ENTER)) {
        Str target = str_from(str_view(text));
        sess->omnibar_active = false;
        drain_chars();
        if (target.len) editor_html_host_run_command(editor, "MepBrowseGo", str_view(&target));
        str_free(&target);
        return;  // `sess` may have been repopulated by the navigation
    }
    if (ctrl && gfx_is_key_pressed(GFX_KEY_V)) {
        Str clip = STR_INIT, pasted = STR_INIT;
        clipboard_text(&clip);
        for (size_t i = 0; i < clip.len; i++)
            if (clip.ptr[i] != '\n' && clip.ptr[i] != '\r') str_push(&pasted, clip.ptr[i]);
        str_free(&clip);
        if (sess->omnibar_select_all) {
            str_clear(text);
            *caret = 0;
        }
        str_insert(text, *caret, str_view(&pasted));
        *caret += pasted.len;
        str_free(&pasted);
        sess->omnibar_select_all = false;
    } else if (ctrl && gfx_is_key_pressed(GFX_KEY_U)) {
        str_erase(text, 0, *caret);
        *caret = 0;
        sess->omnibar_select_all = false;
    } else if (ctrl && gfx_is_key_pressed(GFX_KEY_A)) {
        sess->omnibar_select_all = true;
        *caret = text->len;
    } else if (held(GFX_KEY_BACKSPACE)) {
        if (sess->omnibar_select_all) {
            str_clear(text);
            *caret = 0;
        } else if (*caret > 0) {
            const size_t from = prev_boundary(text, *caret);
            str_erase(text, from, *caret - from);
            *caret = from;
        }
        sess->omnibar_select_all = false;
    } else if (held(GFX_KEY_DELETE)) {
        if (sess->omnibar_select_all) {
            str_clear(text);
            *caret = 0;
        } else if (*caret < text->len) {
            str_erase(text, *caret, next_boundary(text, *caret) - *caret);
        }
        sess->omnibar_select_all = false;
    } else if (held(GFX_KEY_LEFT)) {
        *caret = sess->omnibar_select_all ? 0 : prev_boundary(text, *caret);
        sess->omnibar_select_all = false;
    } else if (held(GFX_KEY_RIGHT)) {
        *caret = sess->omnibar_select_all ? text->len : next_boundary(text, *caret);
        sess->omnibar_select_all = false;
    } else if (gfx_is_key_pressed(GFX_KEY_HOME)) {
        *caret = 0;
        sess->omnibar_select_all = false;
    } else if (gfx_is_key_pressed(GFX_KEY_END)) {
        *caret = text->len;
        sess->omnibar_select_all = false;
    }
    if (!ctrl) {
        for (int ch = gfx_get_char_pressed(); ch > 0; ch = gfx_get_char_pressed()) {
            if (ch < 32) continue;
            if (sess->omnibar_select_all) {
                str_clear(text);
                *caret = 0;
                sess->omnibar_select_all = false;
            }
            Str utf8 = STR_INIT;
            push_utf8(&utf8, (unsigned)ch);
            str_insert(text, *caret, str_view(&utf8));
            *caret += utf8.len;
            str_free(&utf8);
        }
    } else {
        drain_chars();
    }
}

typedef ARRAY(int) IntList;
typedef ARRAY(GfxKey) KeyList;

static bool int_list_has(const IntList *l, int v) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i] == v) return true;
    return false;
}

static bool key_list_has(const KeyList *l, GfxKey v) {
    for (size_t i = 0; i < l->len; i++)
        if (l->items[i] == v) return true;
    return false;
}

static bool has_source_lines(const EditorState *editor, int buffer_id) {
    EditorHtmlSourceLineList lines = {NULL, 0, 0};
    editor_html_source_lines(editor, buffer_id, &lines);
    const bool any = lines.len > 0;
    array_free(&lines);
    return any;
}

static const struct {
    GfxKey key;
    const char *name;
} kNamedKeys[] = {{GFX_KEY_LEFT, "ArrowLeft"}, {GFX_KEY_RIGHT, "ArrowRight"}, {GFX_KEY_UP, "ArrowUp"},   {GFX_KEY_DOWN, "ArrowDown"},
                  {GFX_KEY_PAGE_UP, "PageUp"}, {GFX_KEY_PAGE_DOWN, "PageDown"}, {GFX_KEY_HOME, "Home"}, {GFX_KEY_END, "End"},
                  {GFX_KEY_BACKSPACE, "Backspace"}, {GFX_KEY_ENTER, "Enter"},  {GFX_KEY_TAB, "Tab"},    {GFX_KEY_ESCAPE, "Escape"}};

// Hands this frame's named keys and characters to the page's body as
// keydowns; the ones a listener cancelled land in page_keys / page_chars.
static void page_keys_dispatch(EditorState *editor, HtmlSession *sess, bool shift, const IntList *chars, IntList *page_chars,
                               KeyList *page_keys) {
    const bool alt = gfx_is_key_down(GFX_KEY_LEFT_ALT) || gfx_is_key_down(GFX_KEY_RIGHT_ALT);
    DomNode *target = sess->doc.root;
    for (size_t i = 0; i < sess->doc.root->children.len; i++) {
        DomNode *child = sess->doc.root->children.items[i];
        if (!tag_is(child, "html")) continue;
        target = child;
        for (size_t k = 0; k < child->children.len; k++)
            if (tag_is(child->children.items[k], "body")) target = child->children.items[k];
    }
    for (size_t i = 0; i < sizeof kNamedKeys / sizeof kNamedKeys[0]; i++) {
        const StrView name = sv_from_cstr(kNamedKeys[i].name);
        if (held(kNamedKeys[i].key) && !js_scripts_dispatch_key(sess->js, target, SV_LIT("keydown"), name, name, shift, false, alt))
            array_push(page_keys, kNamedKeys[i].key);
    }
    for (size_t i = 0; i < chars->len; i++) {
        const int ch = chars->items[i];
        if (ch == ':' || ch == (int)editor->leader_key_) continue;
        Str key = STR_INIT, code = STR_INIT;
        const unsigned cp = (unsigned)ch;
        push_utf8(&key, cp);
        if (cp < 0x80 && isalpha(ch)) {
            str_append(&code, SV_LIT("Key"));
            str_push(&code, (char)toupper(ch));
        } else if (cp < 0x80 && isdigit(ch)) {
            str_append(&code, SV_LIT("Digit"));
            str_push(&code, (char)ch);
        } else if (ch == ' ') {
            str_append(&code, SV_LIT("Space"));
        }
        if (!js_scripts_dispatch_key(sess->js, target, SV_LIT("keydown"), str_view(&key), str_view(&code), shift, false, alt))
            array_push(page_chars, ch);
        str_free(&key);
        str_free(&code);
    }
}

static void viewer_keys(EditorState *editor, HtmlSession *sess, bool ctrl, bool shift, const IntList *chars, const IntList *page_chars,
                        const KeyList *page_keys) {
    const float kScrollStep = 60.0f;
    const int cur = editor_html_host_current_buffer(editor);
    if (shift && held(GFX_KEY_H) && !int_list_has(page_chars, 'H')) editor_html_navigate_history(editor, cur, -1);
    if (shift && held(GFX_KEY_L) && !int_list_has(page_chars, 'L')) editor_html_navigate_history(editor, cur, 1);
    if ((held(GFX_KEY_J) && !int_list_has(page_chars, 'j')) || (held(GFX_KEY_DOWN) && !key_list_has(page_keys, GFX_KEY_DOWN)))
        sess->scroll_y += kScrollStep;
    if ((held(GFX_KEY_K) && !int_list_has(page_chars, 'k')) || (held(GFX_KEY_UP) && !key_list_has(page_keys, GFX_KEY_UP)))
        sess->scroll_y = max_f(0.0f, sess->scroll_y - kScrollStep);
    if ((ctrl && held(GFX_KEY_D)) || (held(GFX_KEY_PAGE_DOWN) && !key_list_has(page_keys, GFX_KEY_PAGE_DOWN)))
        sess->scroll_y += (float)sess->viewport_h * 0.5f;
    if ((ctrl && held(GFX_KEY_U)) || (held(GFX_KEY_PAGE_UP) && !key_list_has(page_keys, GFX_KEY_PAGE_UP)))
        sess->scroll_y = max_f(0.0f, sess->scroll_y - (float)sess->viewport_h * 0.5f);
    // Mirrors PdfSession::theme_colors' own Ctrl-R toggle: the editor's color
    // scheme takes over. The recoloring itself is the draw's; this flips the flag.
    if (ctrl && gfx_is_key_pressed(GFX_KEY_R)) sess->theme_colors = !sess->theme_colors;
    // Ctrl-E: escape hatch to the plain-text view of this same file (the
    // opposite of Normal mode's Ctrl-V on an .html buffer). The session is
    // gone after this, so nothing below may touch it.
    if (ctrl && gfx_is_key_pressed(GFX_KEY_E)) {
        editor_html_convert_to_text(editor, cur);
        editor_html_host_show_buffer(editor, -1);
        str_clear(&editor->status_message_);
        editor_html_host_sync_mode(editor);
        return;
    }
    // ':' and the leader key still work while parked on an html pane, same as
    // every other flat single-mode viewer; +/-/= zoom; 'r'/'o' dispatch to the
    // Lua MepBrowseReload command / the omnibar; gg/G top/bottom (G's
    // scroll_y is an unclamped sentinel: the draw's own clamp lands it on
    // the true bottom); 'f' asks the UI for link hints scoped to this pane;
    // '/' find in page, n/p step through its matches. Every other printable
    // key is a deliberate no-op. Escape drops the `/` search's highlights
    // (a page that listens for Escape got it first).
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE) && sess->search_matches.len) editor_html_clear_search(editor, sess);
    for (size_t i = 0; i < chars->len; i++) {
        const int cp = chars->items[i];
        if (int_list_has(page_chars, cp)) continue;
        if (cp == 'g') {
            if (editor->pending_g_) {
                editor->pending_g_ = false;
                sess->scroll_y = 0.0f;
            } else {
                editor->pending_g_ = true;
            }
        } else if (cp == 'G') {
            editor->pending_g_ = false;
            sess->scroll_y = FLT_MAX;
        } else {
            editor->pending_g_ = false;
            if (cp == ':') {
                editor_html_host_enter_command(editor);
                return;  // mode_ is no longer Html -- stop draining as this mode
            } else if (cp == (int)editor->leader_key_ && editor_html_host_which_key(editor)) {
                return;
            } else if (cp == '+') {
                sess->zoom = min_f(3.0f, sess->zoom + 0.1f);
            } else if (cp == '-') {
                sess->zoom = max_f(0.3f, sess->zoom - 0.1f);
            } else if (cp == '=') {
                // A mepml export's page (its elements carry source-line tags)
                // lines its source buffer up with the middle of the pane
                // instead (MepmlSyncFromHtml, kBuiltinMepml) -- the other half
                // of `=` in the mepml buffer. Elsewhere `=` resets the zoom.
                if (editor_html_host_has_command(editor, "MepmlSyncFromHtml") && has_source_lines(editor, cur)) {
                    editor_html_host_run_command(editor, "MepmlSyncFromHtml", SV_LIT(""));
                    return;  // the sync may have moved focus
                }
                sess->zoom = 1.0f;
            } else if (cp == 'r') {
                editor_html_host_run_command(editor, "MepBrowseReload", SV_LIT(""));
            } else if (cp == 'o') {
                editor_html_begin_omnibar_edit(editor, cur);
                drain_chars();
                return;
            } else if (cp == 'f') {
                editor->link_hint_request_ = true;
            } else if (cp == '/') {
                // Find in page: only the draw knows where the text is, so this
                // asks it; the next frame opens the picker (editor_html_set_lines).
                sess->lines_request = true;
            } else if (cp == 'n' || cp == 'N') {
                editor_html_step_match(editor, sess, 1);
            } else if (cp == 'p' || cp == 'P') {
                editor_html_step_match(editor, sess, -1);
            }
        }
    }
}

void editor_html_handle_input(EditorState *editor) {
    // This mode reads keys with gfx_is_key_pressed and never takes them off
    // the gfx_get_key_pressed() queue, so they would pile up there and reach
    // whatever reads it next -- the `/` picker opened on a stale Escape and
    // shut again at once. Emptied every frame instead.
    while (gfx_get_key_pressed() != GFX_KEY_NONE) {
    }
    const int cur = editor_html_host_current_buffer(editor);
    HtmlSession *sess = editor_html_find(editor, cur);
    if (!sess) {
        editor->mode_ = EDITOR_MODE_NORMAL;
        return;
    }
    const bool ctrl = gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
    const bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);

    // Page-first global shortcuts: modifier chords and Escape reach the
    // page's document-level keydown listeners BEFORE mep's own html-mode
    // bindings, the way a real browser lets Ctrl+K open a site's search
    // overlay. Only chords + Escape are forwarded -- plain letters stay
    // editor keys (j/k scroll, f link hints). A listener that calls
    // preventDefault() consumes the key entirely.
    if (sess->js && !sess->omnibar_active && sess->doc.root) {
        DomNode *doc_target = sess->doc.root;
        if (ctrl) {
            for (int i = 0; i < 26; ++i) {
                if (!gfx_is_key_pressed((GfxKey)(GFX_KEY_A + i))) continue;
                const char name = (char)('a' + i);
                if (!js_scripts_dispatch_key_event(sess->js, doc_target, SV_LIT("keydown"), sv_make(&name, 1), ctrl, shift, false, false))
                    return;
                break;
            }
        } else if (gfx_is_key_pressed(GFX_KEY_ESCAPE) && js_scripts_have_listeners(sess->js)) {
            if (!js_scripts_dispatch_key_event(sess->js, doc_target, SV_LIT("keydown"), SV_LIT("Escape"), ctrl, shift, false, false)) {
                drain_chars();
                return;
            }
        }
    }

    // A page script can move focus itself (a search overlay focuses its input
    // right after Ctrl+K opens it): adopt any script-focused text field as
    // this session's keyboard owner, exactly as a click on it would have; and
    // release it again when a script blurs it, or plain letters would keep
    // editing an invisible field.
    if (sess->focused_field && !sess->focused_field->interaction_focus) sess->focused_field = NULL;
    if (!sess->focused_field && sess->doc.root) sess->focused_field = find_script_focused(sess->doc.root);

    if (sess->focused_field && !sess->omnibar_active) {
        field_input(sess, ctrl);
        return;
    }
    if (sess->omnibar_active) {
        omnibar_input(editor, sess, ctrl);
        return;
    }
    // A mail message rendered as HTML: Ctrl-E flips it back to text (the
    // mail pane's `v`), and its keys reach the mail pane first.
    if (editor_html_host_is_mail(editor, cur)) {
        if (ctrl && gfx_is_key_pressed(GFX_KEY_E)) {
            drain_chars();
            editor_html_host_mail_key(editor, 'v');
            return;
        }
    }
    // Ctrl-L, the browser convention, joins 'o' as a way into the omnibar.
    if (ctrl && sess->chrome && gfx_is_key_pressed(GFX_KEY_L)) {
        editor_html_begin_omnibar_edit(editor, cur);
        drain_chars();
        return;
    }
    // The page sees a keystroke first, as in a browser: a `keydown` at its
    // body, and a key a listener calls preventDefault() on is the page's
    // (a slideshow's h/l or arrows) -- the viewer's own binding for it
    // below is skipped. Ctrl chords, ':' and the leader stay the editor's.
    IntList chars = {NULL, 0, 0}, page_chars = {NULL, 0, 0};
    KeyList page_keys = {NULL, 0, 0};
    for (int ch = gfx_get_char_pressed(); ch > 0; ch = gfx_get_char_pressed()) array_push(&chars, ch);
    bool done = false;
    if (!ctrl && editor_html_host_is_mail(editor, cur)) {
        for (size_t i = 0; i < chars.len && !done; i++)
            done = editor_html_host_mail_key(editor, chars.items[i]);  // the mail pane's key: its html view may be gone now
    }
    if (!done && sess->js && !ctrl && js_scripts_have_listeners(sess->js)) {
        page_keys_dispatch(editor, sess, shift, &chars, &page_chars, &page_keys);
        // A listener may have navigated or replaced the page.
        sess = editor_html_find(editor, editor_html_host_current_buffer(editor));
        done = sess == NULL;
    }
    if (!done) viewer_keys(editor, sess, ctrl, shift, &chars, &page_chars, &page_keys);
    array_free(&chars);
    array_free(&page_chars);
    array_free(&page_keys);
}

void editor_html_wheel_scroll(EditorState *editor, float dx, float dy) {
    (void)dx;  // no horizontal scroll model for html -- the keys only bind j/k
    HtmlSession *sess = editor_html_find(editor, editor_html_host_current_buffer(editor));
    if (!sess) return;
    // Ctrl-scroll zooms instead of scrolling -- same +/-/= range as the keys.
    if ((gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL)) && dy != 0.0f) {
        sess->zoom = clamp_f(sess->zoom * powf(kWheelZoomStepPerNotch, dy), 0.3f, 3.0f);
        return;
    }
    // A wheel over a scrollable fixed panel (a nav sidebar) scrolls the panel,
    // not the page -- exactly like a browser. The panel rects come from the
    // previous frame's draw (a frame's lag is imperceptible).
    const GfxVector2 mouse = gfx_get_mouse_position();
    if (editor_html_scroll_fixed_panel_at(editor, mouse.x, mouse.y, dy)) return;
    if (dy != 0.0f) {
        sess->scroll_anim_target = -1.0f;  // a user wheel wins over a running scrollIntoView glide
        sess->scroll_y = max_f(0.0f, sess->scroll_y + (-dy * kWheelPixelsPerNotch));
    }
}
