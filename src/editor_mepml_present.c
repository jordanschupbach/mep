// A mepml document presented as slides (editor_mepml_present.h).

#include "editor_mepml_present.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/map.h"
#include "base/mem.h"
#include "editor_buffer_core.h"
#include "editor_mepml_runs.h"
#include "editor_org_render.h"
#include "editor_state.h"
#include "gfx/input.h"
#include "gfx/platform.h"

// The view's first row is left blank: the cursor waits there while
// presenting, where it reveals nothing, and it is the slide's top margin.
#define EDITOR_MEPML_PRESENT_PARK_ROW 0
// Full-screen text is sized so that this many rows and columns fill the
// screen -- a slide written for a 16:9 Beamer frame fits, and reads across
// a room.
#define EDITOR_MEPML_PRESENT_ROWS 22.0f
#define EDITOR_MEPML_PRESENT_COLS 64.0f
#define EDITOR_MEPML_PRESENT_FONT_STEP 1.1f
// The longest a slide stays blank waiting for its maths (one that fails
// to compile never arrives).
#define EDITOR_MEPML_PRESENT_REVEAL_WAIT 5.0
// kCtrlCChordTimeoutSec (pure_c/editor_core_types.h).
#define EDITOR_MEPML_PRESENT_CTRL_C_TIMEOUT 0.6

// --- State -------------------------------------------------------------------------------

static void editor_mepml_present_init(EditorMepmlPresent *p) {
    memset(p, 0, sizeof *p);
    p->source_buffer = p->view_buffer = p->pane_id = -1;
    p->saved_zoomed_pane = -1;
    p->fit_w = p->fit_h = -1;
    p->revealed = true;
    p->timed_out_page = -1;
}

static void editor_mepml_present_clear(EditorMepmlPresent *p) {
    mepml_presentation_pages_free(&p->pages);
    strlist_free(&p->source_lines);
    strlist_free(&p->sheet_paths);
    strlist_free(&p->inline_sheets);
    strlist_free(&p->view_lines);
    array_free(&p->page_px);
    array_free(&p->settled);
    array_free(&p->auto_started);
    array_free(&p->need_rows);
    array_free(&p->need_inline);
    editor_mepml_present_init(p);
}

void editor_mepml_present_free(EditorMepmlStyles *s) {
    if (!s->present) return;
    editor_mepml_present_clear(s->present);
    free(s->present);
    s->present = NULL;
}

const EditorMepmlPresent *editor_mepml_present(const EditorState *editor) {
    static EditorMepmlPresent none;
    static bool none_ready = false;
    const EditorMepmlStyles *s = editor->mepml_styles_;
    if (s && s->present) return s->present;
    if (!none_ready) {
        editor_mepml_present_init(&none);
        none_ready = true;
    }
    return &none;
}

static EditorMepmlPresent *editor_mepml_present_mut(EditorState *editor) {
    EditorMepmlStyles *s = editor_mepml_styles(editor);
    if (!s->present) {
        s->present = xmalloc(sizeof *s->present);
        editor_mepml_present_init(s->present);
    }
    return s->present;
}

// The state only while presenting (NULL otherwise): what most calls start with.
static EditorMepmlPresent *editor_mepml_present_live(EditorState *editor) {
    EditorMepmlStyles *s = editor->mepml_styles_;
    return s && s->present && s->present->active ? s->present : NULL;
}

static void editor_mepml_present_status(EditorState *editor, StrView text) { str_set(&editor->status_message_, text); }

static int editor_mepml_present_clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static bool editor_mepml_ints_has(const MepmlInts *s, int v) {
    for (size_t i = 0; i < s->len; i++)
        if (s->items[i] == v) return true;
    return false;
}

// std::set<int>::insert.
static void editor_mepml_ints_insert(MepmlInts *s, int v) {
    size_t at = 0;
    while (at < s->len && s->items[at] < v) at++;
    if (at < s->len && s->items[at] == v) return;
    array_push(s, 0);
    memmove(&s->items[at + 1], &s->items[at], (s->len - 1 - at) * sizeof s->items[0]);
    s->items[at] = v;
}

static void editor_mepml_ints_erase(MepmlInts *s, int v) {
    for (size_t i = 0; i < s->len; i++)
        if (s->items[i] == v) {
            memmove(&s->items[i], &s->items[i + 1], (s->len - i - 1) * sizeof s->items[0]);
            s->len--;
            return;
        }
}

static const float *editor_mepml_page_px_find(const EditorMepmlPresent *p, int page) {
    for (size_t i = 0; i < p->page_px.len; i++)
        if (p->page_px.items[i].page == page) return &p->page_px.items[i].px;
    return NULL;
}

static void editor_mepml_page_px_set(EditorMepmlPresent *p, int page, float px) {
    size_t at = 0;
    while (at < p->page_px.len && p->page_px.items[at].page < page) at++;
    if (at < p->page_px.len && p->page_px.items[at].page == page) {
        p->page_px.items[at].px = px;
        return;
    }
    const EditorMepmlPagePx e = {page, px};
    array_push(&p->page_px, e);
    memmove(&p->page_px.items[at + 1], &p->page_px.items[at], (p->page_px.len - 1 - at) * sizeof p->page_px.items[0]);
    p->page_px.items[at] = e;
}

static bool editor_mepml_strlist_eq(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++)
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    return true;
}

static void editor_mepml_strlist_assign(StrList *dst, const StrList *src) {
    StrList copy = STRLIST_INIT;
    for (size_t i = 0; i < src->len; i++) strlist_push(&copy, str_view(&src->items[i]));
    strlist_free(dst);
    *dst = copy;
}

static StrView *editor_mepml_present_views(const StrList *l) {
    StrView *v = xmalloc(xmul(l->len + 1, sizeof *v));
    for (size_t i = 0; i < l->len; i++) v[i] = str_view(&l->items[i]);
    return v;
}

static bool editor_mepml_present_here(const EditorState *editor, const EditorMepmlPresent *p, EditorMepmlPaneInfo *pane) {
    editor_mepml_host_cur_pane(editor, pane);
    return pane->id == p->pane_id && pane->buffer_id == p->view_buffer;
}

// The document's style sheets and inline sheets, from `doc` (parsed as `file`).
static void editor_mepml_present_sheets(EditorMepmlPresent *p, const MepmlDocument *doc, StrView file) {
    strlist_free(&p->sheet_paths);
    Str path = STR_INIT;
    for (size_t i = 0; i < doc->styles.len; i++) {
        const MepmlStyleRef *ref = &doc->styles.items[i];
        mepml_resolve_path(ref->base.len ? str_view(&ref->base) : file, str_view(&ref->path), &path);
        strlist_push(&p->sheet_paths, str_view(&path));
    }
    str_free(&path);
    strlist_free(&p->inline_sheets);
    mepml_inline_style_sheets(doc, &p->inline_sheets);
}

static void editor_mepml_present_pages_of(StrView file, const StrList *lines, int wrap, MepmlPresentationPages *out) {
    const MepmlReader reader = {editor_mepml_read_file_lines, NULL};
    StrView *v = editor_mepml_present_views(lines);
    mepml_presentation_pages(file, v, lines->len, &reader, wrap, out);
    free(v);
}

// --- Start, stop ---------------------------------------------------------------------------

static void editor_mepml_present_apply_fullscreen(EditorState *editor, EditorMepmlPresent *p, bool on);
static void editor_mepml_present_auto_start(EditorState *editor);

bool editor_mepml_present_start(EditorState *editor, bool fullscreen, Str *error) {
    if (editor_mepml_present_live(editor)) {
        editor_mepml_present_set_fullscreen(editor, fullscreen);
        return true;
    }
    if (!editor_mepml_host_is_mepml_buffer(editor)) {
        if (error) str_set(error, SV_LIT("Not a mepml document"));
        return false;
    }
    EditorMepmlPaneInfo pane;
    editor_mepml_host_cur_pane(editor, &pane);
    const int source = editor_mepml_host_current_buffer(editor);
    BufferCore *src = editor_mepml_host_buffer_at(editor, source);
    const int wrap = pane.text_cols - 1 > 0 ? pane.text_cols - 1 : 0;
    Str file = STR_INIT;
    editor_mepml_absolute_file(str_view(&src->filename), &file);
    MepmlPresentationPages pages = {NULL, 0, 0};
    editor_mepml_present_pages_of(str_view(&file), &src->lines, wrap, &pages);
    if (pages.len == 0) {
        if (error) str_set(error, SV_LIT("No slides: a presentation's slides are \\slide( ... ) blocks"));
        mepml_presentation_pages_free(&pages);
        str_free(&file);
        return false;
    }
    EditorMepmlPresent *p = editor_mepml_present_mut(editor);
    editor_mepml_present_clear(p);
    {
        const struct EditorMepmlParse *e = editor_mepml_parse_entry(editor, source, src, true);
        editor_mepml_present_sheets(p, &e->doc, str_view(&file));
    }
    p->active = true;
    p->source_buffer = source;
    p->pane_id = pane.id;
    editor_mepml_strlist_assign(&p->source_lines, &src->lines);
    p->wrap_cols = wrap;
    p->pages = pages;
    p->source_cursor_row = pane.cursor_row;
    p->source_cursor_col = pane.cursor_col;
    p->source_scroll = pane.scroll_row;
    p->saved_zoomed_pane = editor->zoomed_pane_id_;
    p->saved_zen = editor->zen_mode_;
    // Start at the slide the cursor is on (the title page before the first).
    for (size_t i = 0; i < p->pages.len; ++i)
        if (p->pages.items[i].source_line >= 0 && p->pages.items[i].source_line <= pane.cursor_row) p->page = (int)i;

    // The view: a buffer beside the source (relative pictures resolve the
    // same), hidden by its dot, never written.
    Str view_name = STR_INIT;
    {
        const StrView f = str_view(&file);
        size_t slash = f.len;
        while (slash > 0 && f.ptr[slash - 1] != '/') slash--;
        const StrView name = sv_make(f.ptr + slash, f.len - slash);
        StrView stem = name;
        if (!sv_eq(name, SV_LIT(".")) && !sv_eq(name, SV_LIT(".."))) {
            size_t dot = name.len;
            while (dot > 0 && name.ptr[dot - 1] != '.') dot--;
            if (dot > 1) stem = sv_make(name.ptr, dot - 1);
        }
        // parent_path(): the directory, its trailing separators dropped (but "/" kept).
        if (slash > 0) {
            size_t end = slash - 1;
            while (end > 0 && f.ptr[end - 1] == '/') end--;
            str_set(&view_name, sv_make(f.ptr, end ? end : 1));
            if (view_name.ptr[view_name.len - 1] != '/') str_push(&view_name, '/');
        }
        str_push(&view_name, '.');
        str_append(&view_name, stem);
        str_append_cstr(&view_name, ".present.mepml");
    }
    int view = -1;
    for (int i = 0;; ++i) {
        const BufferCore *b = editor_mepml_host_buffer_at(editor, i);
        if (!b) break;
        if (b->mepml_present_view && sv_eq(str_view(&b->filename), str_view(&view_name))) view = i;
    }
    if (view < 0) view = editor_mepml_host_create_empty_buffer(editor);
    src = editor_mepml_host_buffer_at(editor, source);
    BufferCore *vb = editor_mepml_host_buffer_at(editor, view);
    str_set(&vb->filename, str_view(&view_name));
    vb->mepml_present_view = true;
    vb->deleted = false;
    vb->hide_line_numbers = true;
    vb->workspace_id = src->workspace_id;
    p->view_buffer = view;
    str_free(&view_name);
    str_free(&file);

    editor_mepml_host_pane_set_buffer(editor, view);
    editor->zoomed_pane_id_ = p->pane_id;
    p->warm_pending = true;
    editor_mepml_present_show_page(editor, false);
    if (fullscreen) editor_mepml_present_apply_fullscreen(editor, p, true);
    editor_mepml_host_sync_mode(editor);
    editor->mode_ = EDITOR_MODE_NORMAL;
    editor_mepml_present_auto_start(editor);
    str_set(&editor->status_message_,
            SV_LIT("Presenting: h/l (or C-n/C-p, arrows) change slide, +/- text size, j/k scroll, n for normal mode, C-c "
                   "C-c runs code, f "));
    str_append(&editor->status_message_, fullscreen ? SV_LIT("to leave full screen") : SV_LIT("for full screen"));
    str_append_cstr(&editor->status_message_, ", q to stop");
    return true;
}

void editor_mepml_present_stop(EditorState *editor) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p) return;
    // The web pages and apps it started itself stop with it (each leaves
    // its picture as its block's results).
    for (size_t i = 0; i < p->auto_started.len; i++) {
        const int run = editor_mepml_present_running_at(editor, p->auto_started.items[i]);
        if (run >= 0) editor_mepml_run_stop(editor, run);
    }
    if (p->fullscreen) gfx_set_window_fullscreen(false);
    if (p->saved_font_px > 0.0f) editor_mepml_host_set_font_px(p->saved_font_px);
    editor->zen_mode_ = p->saved_zen;
    editor->zoomed_pane_id_ = p->saved_zoomed_pane;
    // Back to the source, at the slide last shown.
    const int page_line = p->pages.len == 0 ? -1 : p->pages.items[p->page].source_line;
    const int pane_id = p->pane_id, source = p->source_buffer, view = p->view_buffer;
    const int cursor_row = p->source_cursor_row, cursor_col = p->source_cursor_col, scroll = p->source_scroll;
    editor_mepml_present_clear(p);
    EditorMepmlPaneInfo pane;
    editor_mepml_host_cur_pane(editor, &pane);
    if (pane.id != pane_id) {
        editor_mepml_host_focus_pane(editor, pane_id);
        editor_mepml_host_cur_pane(editor, &pane);
    }
    if (editor_mepml_host_buffer_at(editor, source) && source >= 0 && pane.buffer_id == view) {
        editor_mepml_host_pane_set_buffer(editor, source);
        if (page_line >= 0) {
            editor_mepml_host_pane_set_cursor(editor, page_line, 0);
            editor_mepml_host_pane_set_scroll_row(editor, page_line);
        } else {
            editor_mepml_host_pane_set_cursor(editor, cursor_row, cursor_col);
            editor_mepml_host_pane_set_scroll_row(editor, scroll);
        }
        editor_mepml_host_clamp_cursor(editor);
    }
    BufferCore *vb = editor_mepml_host_buffer_at(editor, view);
    if (vb) {
        strlist_free(&vb->lines);
        strlist_push(&vb->lines, SV_LIT(""));
        vb->deleted = true;
    }
    editor_mepml_host_sync_mode(editor);
    editor->mode_ = EDITOR_MODE_NORMAL;
    str_clear(&editor->status_message_);
}

// --- The page shown ------------------------------------------------------------------------

void editor_mepml_present_show_page(EditorState *editor, bool keep_cursor) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p || p->pages.len == 0) return;
    p->page = editor_mepml_present_clampi(p->page, 0, (int)p->pages.len - 1);
    StrList lines = STRLIST_INIT;
    strlist_push(&lines, SV_LIT(""));
    const StrList *page_lines = &p->pages.items[p->page].lines;
    for (size_t i = 0; i < page_lines->len; i++) strlist_push(&lines, str_view(&page_lines->items[i]));
    editor_mepml_strlist_assign(&p->view_lines, &lines);
    BufferCore *vb = editor_mepml_host_buffer_at(editor, p->view_buffer);
    strlist_free(&vb->lines);
    vb->lines = lines;
    vb->modified = false;
    editor_mepml_host_view_reset(editor, p->view_buffer);
    // Tells the buffer-change hooks (the mepml render, highlighting).
    editor->change_epoch_++;
    // What has to be rendered before the slide may show.
    p->need_rows.len = 0;
    p->need_inline.len = 0;
    {
        StrView *v = editor_mepml_present_views(&vb->lines);
        MepmlDocument doc;
        mepml_document_init(&doc);
        mepml_parse(v, vb->lines.len, false, &doc);
        free(v);
        OrgDocLatexFragments frags;
        memset(&frags, 0, sizeof frags);
        editor_mepml_latex_fragments_of(&doc, &vb->lines, &frags);
        for (size_t i = 0; i < frags.blocks.len; i++) array_push(&p->need_rows, frags.blocks.items[i].start_row - 1);
        for (size_t i = 0; i < frags.inlines.len; i++) {
            const OrgDocLatexInline *f = &frags.inlines.items[i];
            if (f->parts.len == 0) continue;
            const MepmlIntPair need = {f->parts.items[0].row - 1, f->parts.items[0].col_start - 1};
            array_push(&p->need_inline, need);
        }
        org_latex_fragments_free(&frags);
        mepml_document_free(&doc);
    }
    EditorMepmlPaneInfo pane;
    if (editor_mepml_present_here(editor, p, &pane)) {
        if (p->caret && keep_cursor) {
            editor_mepml_host_clamp_cursor(editor);  // the same slide again (its source changed): the cursor stays put
        } else {
            const int last = (int)vb->lines.len - 1;
            if (p->caret)
                editor_mepml_host_pane_set_cursor(editor, EDITOR_MEPML_PRESENT_PARK_ROW + 1 < last ? EDITOR_MEPML_PRESENT_PARK_ROW + 1 : last, 0);
            else
                editor_mepml_host_pane_set_cursor(editor, EDITOR_MEPML_PRESENT_PARK_ROW, 0);
            // The same slide again keeps its place (MepmlPresentScroll);
            // another starts at its top.
            if (p->caret || !keep_cursor) editor_mepml_host_pane_scroll_top(editor, 0, 0);
        }
        // Render now rather than from next frame's hooks: formulas already
        // in the cache are then on the slide in the very frame it appears.
        editor_mepml_host_lua_do(editor, "if mep.mepml_render then mep.mepml_render() end "
                                         "if mep.org_latex_scan then mep.org_latex_scan() end");
    }
    editor_mepml_present_update_reveal(editor);
}

bool editor_mepml_present_math_ready(const EditorState *editor) {
    if (!editor->org_latex_visible_) return true;
    const EditorMepmlPresent *p = editor_mepml_present(editor);
    const BufferCore *vb = editor_mepml_host_buffer_at((EditorState *)(uintptr_t)editor, p->view_buffer);
    for (size_t i = 0; i < p->need_rows.len; i++)
        if (!editor_org_row_map_get(&vb->org_latex_rows, p->need_rows.items[i])) return false;
    for (size_t i = 0; i < p->need_inline.len; i++) {
        const OrgLatexInlineRowEntry *e = editor_org_row_map_get(&vb->org_latex_inline, p->need_inline.items[i].first);
        if (!e) return false;
        bool found = false;
        for (size_t k = 0; k < e->value.len; k++)
            found = found || (e->value.items[k].col_start == p->need_inline.items[i].second && e->value.items[k].path.len);
        if (!found) return false;
    }
    return true;
}

void editor_mepml_present_update_reveal(EditorState *editor) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p) return;
    const double now = gfx_get_time();
    bool ready = editor_mepml_present_math_ready(editor);
    // Full screen also waits for the size the slide fits at (known at once
    // for a slide shown before).
    if (ready && p->fullscreen && p->autofit) ready = p->fit_checked;
    if (p->timed_out_page == p->page) ready = true;
    if (ready) {
        p->revealed = true;
        return;
    }
    if (p->revealed) {
        p->revealed = false;
        p->reveal_deadline = now + EDITOR_MEPML_PRESENT_REVEAL_WAIT;
    } else if (now >= p->reveal_deadline) {
        p->timed_out_page = p->page;
        p->revealed = true;
    }
}

void editor_mepml_present_goto(EditorState *editor, int page) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p) return;
    page = editor_mepml_present_clampi(page, 0, (int)p->pages.len - 1);
    if (page == p->page) return;
    p->page = page;
    // Every slide starts the way the presentation does: no cursor.
    if (p->caret) {
        p->caret = false;
        if (editor->mode_ != EDITOR_MODE_COMMAND) editor->mode_ = EDITOR_MODE_NORMAL;
    }
    p->fit_checked = editor_mepml_ints_has(&p->settled, page);
    p->timed_out_page = -1;
    // Each slide starts from the screen's text size (the last may have
    // needed less, the tick).
    if (p->fullscreen && p->autofit && p->fit_px > 0.0f) {
        const float *known = editor_mepml_page_px_find(p, page);
        const float px = known ? *known : p->fit_px;
        if (editor_mepml_host_font_px() != px) editor_mepml_host_set_font_px(px);
    }
    editor_mepml_present_show_page(editor, false);
    editor_mepml_present_auto_start(editor);
}

static void editor_mepml_present_apply_fullscreen(EditorState *editor, EditorMepmlPresent *p, bool on) {
    p->fullscreen = on;
    p->page_px.len = 0;
    p->settled.len = 0;
    p->fit_checked = false;
    p->warm_pending = true;
    editor->zen_mode_ = on ? true : p->saved_zen;
    gfx_set_window_fullscreen(on);
    if (on) {
        // The text is sized by the tick, from the screen once the window
        // has become full screen (a frame or two from now).
        if (p->saved_font_px <= 0.0f) p->saved_font_px = editor_mepml_host_font_px();
        p->autofit = true;
        p->fit_w = p->fit_h = -1;
    } else if (p->saved_font_px > 0.0f) {
        editor_mepml_host_set_font_px(p->saved_font_px);
        p->saved_font_px = 0.0f;
    }
}

void editor_mepml_present_set_fullscreen(EditorState *editor, bool on) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p || on == p->fullscreen) return;
    editor_mepml_present_apply_fullscreen(editor, p, on);
}

void editor_mepml_present_set_caret(EditorState *editor, bool on) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p) return;
    p->caret = on;
    EditorMepmlPaneInfo pane;
    if (editor_mepml_present_here(editor, p, &pane)) {
        const BufferCore *vb = editor_mepml_host_buffer_at(editor, p->view_buffer);
        const int last = (int)vb->lines.len - 1;
        if (on)
            editor_mepml_host_pane_set_cursor(editor, EDITOR_MEPML_PRESENT_PARK_ROW + 1 < last ? EDITOR_MEPML_PRESENT_PARK_ROW + 1 : last, 0);
        else
            editor_mepml_host_pane_set_cursor(editor, EDITOR_MEPML_PRESENT_PARK_ROW, 0);
        if (!on) editor_mepml_host_pane_scroll_top(editor, 0, 0);
    }
    editor->mode_ = EDITOR_MODE_NORMAL;
    editor_mepml_present_status(
        editor, on ? SV_LIT("Normal mode on the slide: move and yank as usual, C-c C-c runs the block under the cursor, P to present")
                   : SV_LIT(""));
}

bool editor_mepml_present_scroll(EditorState *editor, int slots) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    EditorMepmlPaneInfo pane;
    if (!p || p->caret || !editor_mepml_present_here(editor, p, &pane)) return false;
    editor_mepml_host_present_place_scroll(editor, slots);
    return true;
}

bool editor_mepml_present_place(EditorState *editor, const EditorMepmlPlacedRow *rows, size_t n, int top, int total, int visible,
                                int move, int *row, int *sub) {
    EditorMepmlPresent *p = editor_mepml_present_mut(editor);
    // The slide's last line goes no higher than the pane's.
    if (visible < 1) visible = 1;
    const int want = editor_mepml_present_clampi(top + move, 0, total - visible > 0 ? total - visible : 0);
    bool found = false;
    // The first row over that line is the view's top one (in a set of
    // columns: the leftmost that reaches so far down).
    for (size_t i = 0; i < n; i++) {
        if (want < rows[i].top || want >= rows[i].top + rows[i].slots) continue;
        *row = rows[i].row;
        *sub = want - rows[i].top;
        found = true;
        break;
    }
    p->scroll_top = want;
    p->scroll_visible = visible;
    p->scroll_total = total;
    return found;
}

void editor_mepml_present_rebuild(EditorState *editor) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p) return;
    const BufferCore *src = editor_mepml_host_buffer_at(editor, p->source_buffer);
    Str file = STR_INIT;
    editor_mepml_absolute_file(str_view(&src->filename), &file);
    MepmlPresentationPages pages = {NULL, 0, 0};
    editor_mepml_present_pages_of(str_view(&file), &src->lines, p->wrap_cols, &pages);
    editor_mepml_strlist_assign(&p->source_lines, &src->lines);
    {
        const MepmlReader reader = {editor_mepml_read_file_lines, NULL};
        StrView *v = editor_mepml_present_views(&src->lines);
        MepmlDocument written;
        mepml_document_init(&written);
        mepml_parse_with_imports(str_view(&file), v, src->lines.len, &reader, &written);
        free(v);
        editor_mepml_present_sheets(p, &written, str_view(&file));
        mepml_document_free(&written);
    }
    str_free(&file);
    if (pages.len == 0) {  // every slide gone mid-edit: keep what is shown
        mepml_presentation_pages_free(&pages);
        return;
    }
    // Stay on the same slide: by its number, else by position.
    const int was = p->pages.items[p->page].number;
    int page = p->page < (int)pages.len - 1 ? p->page : (int)pages.len - 1;
    for (size_t i = 0; i < pages.len; ++i)
        if (pages.items[i].number == was) page = (int)i;
    const bool same = page == p->page;
    mepml_presentation_pages_free(&p->pages);
    p->pages = pages;
    p->page = page;
    editor_mepml_present_show_page(editor, same);
}

// --- The frame's tick ----------------------------------------------------------------------

void editor_mepml_present_tick(EditorState *editor) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p) return;
    EditorMepmlPaneInfo pane;
    editor_mepml_host_cur_pane(editor, &pane);
    const bool here = pane.id == p->pane_id;
    // The pane went on to show something else (:e, :b): the presentation
    // is over, without taking the pane back.
    if (here && pane.buffer_id != p->view_buffer) {
        editor_mepml_present_stop(editor);
        editor_mepml_host_pane_set_buffer(editor, pane.buffer_id);
        editor_mepml_host_pane_set_cursor(editor, pane.cursor_row, pane.cursor_col);
        editor_mepml_host_pane_set_scroll_row(editor, pane.scroll_row);
        editor_mepml_host_clamp_cursor(editor);
        editor_mepml_host_sync_mode(editor);
        return;
    }
    const BufferCore *source = editor_mepml_host_buffer_at(editor, p->source_buffer);
    if (!source || source->deleted) {
        editor_mepml_present_stop(editor);
        return;
    }
    BufferCore *vb = editor_mepml_host_buffer_at(editor, p->view_buffer);
    if (!editor_mepml_strlist_eq(&vb->lines, &p->view_lines)) {
        // An edit in caret mode: the view is the deck's, not a draft.
        editor_mepml_strlist_assign(&vb->lines, &p->view_lines);
        vb->modified = false;
        editor->change_epoch_++;
        if (editor->mode_ == EDITOR_MODE_INSERT) editor->mode_ = EDITOR_MODE_NORMAL;
        if (here) editor_mepml_host_clamp_cursor(editor);
        editor_mepml_present_status(editor, SV_LIT("The slides are read-only here: edit the source (q leaves the presentation)"));
        editor_mepml_host_cur_pane(editor, &pane);
    }
    // Without caret mode nothing moves the cursor off its blank row (a
    // click, a drag): it would reveal the source under it. (The view is
    // moved by MepmlPresentScroll alone.)
    if (here && !p->caret && pane.buffer_id == p->view_buffer &&
        (pane.cursor_row != EDITOR_MEPML_PRESENT_PARK_ROW || pane.cursor_col != 0)) {
        editor_mepml_host_pane_set_cursor(editor, EDITOR_MEPML_PRESENT_PARK_ROW, 0);
        if (editor->mode_ == EDITOR_MODE_VISUAL || editor->mode_ == EDITOR_MODE_VISUAL_LINE || editor->mode_ == EDITOR_MODE_VISUAL_BLOCK)
            editor->mode_ = EDITOR_MODE_NORMAL;
    }
    // Full screen: the text sized to the screen, again whenever it changes
    // size, until +/- says otherwise.
    bool sized = false;
    if (p->fullscreen && p->autofit) {
        const int w = gfx_get_screen_width(), h = gfx_get_screen_height();
        if ((w != p->fit_w || h != p->fit_h) && w > 0 && h > 0) {
            p->fit_w = w;
            p->fit_h = h;
            const float by_h = (float)h / EDITOR_MEPML_PRESENT_ROWS - 6.0f;
            const float by_w = (float)w / (EDITOR_MEPML_PRESENT_COLS * 0.6f);
            p->fit_px = by_w < by_h ? by_w : by_h;
            editor_mepml_host_set_font_px(p->fit_px);
            p->page_px.len = 0;
            p->settled.len = 0;
            p->fit_checked = false;
            p->warm_pending = true;
            sized = true;
        }
    }
    // Prose is filled to the pane's width: again when that changes (the
    // text size, full screen, the window).
    editor_mepml_host_cur_pane(editor, &pane);
    if (here && pane.text_cols > 1 && pane.text_cols - 1 != p->wrap_cols) {
        p->wrap_cols = pane.text_cols - 1;
        editor_mepml_present_rebuild(editor);
        sized = true;
    }
    // A slide taller than the screen at that size gets smaller text, a
    // step a frame (once the last step's layout has been drawn), down to
    // half. Only ever smaller: a formula whose picture arrives late still
    // gets its room.
    if (editor_mepml_host_font_px() != p->seen_px) {
        p->seen_px = editor_mepml_host_font_px();
        sized = true;  // the pane has not been drawn at this size yet
    }
    editor_mepml_host_cur_pane(editor, &pane);
    if (!sized && here && p->fullscreen && p->autofit && p->fit_px > 0.0f && pane.buffer_id == p->view_buffer &&
        editor_mepml_present_math_ready(editor)) {
        const int slots = editor_mepml_host_present_slots(editor);
        if (slots > pane.visible_lines && editor_mepml_host_font_px() > p->fit_px * 0.5f) {
            editor_mepml_host_set_font_px(editor_mepml_host_font_px() / 1.08f);
            editor_mepml_page_px_set(p, p->page, editor_mepml_host_font_px());
        } else if (!p->fit_checked) {
            p->fit_checked = true;
            editor_mepml_page_px_set(p, p->page, editor_mepml_host_font_px());
            editor_mepml_ints_insert(&p->settled, p->page);
        }
    }
    editor_mepml_present_update_reveal(editor);
    // Follow the source (a block that finished running, an edit in
    // another pane) a couple of times a second.
    const double now = gfx_get_time();
    if (now >= p->next_source_check) {
        p->next_source_check = now + 0.5;
        source = editor_mepml_host_buffer_at(editor, p->source_buffer);
        if (!editor_mepml_strlist_eq(&source->lines, &p->source_lines)) {
            editor_mepml_present_rebuild(editor);
            p->warm_pending = true;
        }
    }
}

// --- Keys ----------------------------------------------------------------------------------

static bool editor_mepml_present_held(GfxKey k) { return gfx_is_key_pressed(k) || gfx_is_key_pressed_repeat(k); }

static void editor_mepml_present_drain_chars(void) {
    while (gfx_get_char_pressed() > 0) {
    }
}

bool editor_mepml_present_handle_input(EditorState *editor) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    EditorMepmlPaneInfo pane;
    if (!p || !editor_mepml_present_here(editor, p, &pane)) return false;
    const bool ctrl = gfx_is_key_down(GFX_KEY_LEFT_CONTROL) || gfx_is_key_down(GFX_KEY_RIGHT_CONTROL);
    const bool alt = gfx_is_key_down(GFX_KEY_LEFT_ALT) || gfx_is_key_down(GFX_KEY_RIGHT_ALT);
    if (p->caret) {
        // (Ctrl-n / Ctrl-p come off the key queue in Normal mode, which
        // reads every Ctrl combination from it: HandleNormalInput.)
        // The presentation's own keys still work with a cursor (they are
        // the presentation's, not vim's, while presenting): f, + = - 0, r
        // and q. Read off the key state -- the typed-character queue
        // belongs to Normal mode, which would then see nothing.
        if (!ctrl && !alt) {
            const bool shift = gfx_is_key_down(GFX_KEY_LEFT_SHIFT) || gfx_is_key_down(GFX_KEY_RIGHT_SHIFT);
            int key = 0;
            if (gfx_is_key_pressed(GFX_KEY_F) && !shift) key = 'f';
            else if (editor_mepml_present_held(GFX_KEY_EQUAL)) key = shift ? '+' : '=';
            else if (editor_mepml_present_held(GFX_KEY_MINUS) && !shift) key = '-';
            else if (gfx_is_key_pressed(GFX_KEY_ZERO) && !shift) key = '0';
            else if (gfx_is_key_pressed(GFX_KEY_R) && !shift) key = 'r';
            else if (gfx_is_key_pressed(GFX_KEY_Q) && !shift) key = 'q';
            if (key != 0) {
                editor_mepml_present_drain_chars();
                editor_mepml_present_key(editor, key);
                return true;
            }
        }
        // Normal mode's own keys: C-c C-c runs the block under the cursor
        // (TryRunOrgBabelAtCursor), and P goes back to presenting (its
        // typed character is Normal mode's, HandleNormalInput).
        return false;
    }
    // Ctrl combinations come off the key queue, as Normal mode reads them
    // (a key-down poll misses them on a slow frame): Ctrl-n / Ctrl-p step
    // through the slides, Ctrl-d / Ctrl-u move half a screen down / up a
    // slide taller than it, and C-c C-c runs every code block the slide shows.
    if (ctrl && !alt) {
        int ctrl_step = 0;
        bool ours = false;
        const int half = pane.visible_lines / 2 > 1 ? pane.visible_lines / 2 : 1;
        for (GfxKey key = gfx_get_key_pressed(); key != GFX_KEY_NONE; key = gfx_get_key_pressed()) {
            if (key == GFX_KEY_N) {
                ctrl_step = 1;
                ours = true;
            } else if (key == GFX_KEY_P) {
                ctrl_step = -1;
                ours = true;
            } else if (key == GFX_KEY_D) {
                editor_mepml_present_scroll(editor, half);
                ours = true;
            } else if (key == GFX_KEY_U) {
                editor_mepml_present_scroll(editor, -half);
                ours = true;
            } else if (key == GFX_KEY_C) {
                ours = true;
                if (editor->pending_ctrl_c_ && (editor->now_ - editor->pending_ctrl_c_time_) < EDITOR_MEPML_PRESENT_CTRL_C_TIMEOUT) {
                    editor->pending_ctrl_c_ = false;
                    editor_mepml_present_run_blocks(editor, -1);
                } else {
                    editor->pending_ctrl_c_ = true;
                    editor->pending_ctrl_c_time_ = editor->now_;
                }
            }
        }
        if (editor_mepml_present_held(GFX_KEY_N) && !ours) {  // held down: repeat
            ctrl_step = 1;
            ours = true;
        }
        if (editor_mepml_present_held(GFX_KEY_P) && !ours) {
            ctrl_step = -1;
            ours = true;
        }
        if (ctrl_step != 0) {
            p = editor_mepml_present_live(editor);
            if (p) editor_mepml_present_goto(editor, p->page + ctrl_step);
        }
        editor_mepml_present_drain_chars();
        if (ours) return true;
    }
    if (ctrl || alt) return false;  // window/pane chords still work
    int step = 0;
    if (editor_mepml_present_held(GFX_KEY_RIGHT) || editor_mepml_present_held(GFX_KEY_DOWN) ||
        editor_mepml_present_held(GFX_KEY_PAGE_DOWN) || editor_mepml_present_held(GFX_KEY_ENTER) ||
        editor_mepml_present_held(GFX_KEY_KP_ENTER))
        step = 1;
    if (editor_mepml_present_held(GFX_KEY_LEFT) || editor_mepml_present_held(GFX_KEY_UP) ||
        editor_mepml_present_held(GFX_KEY_PAGE_UP) || editor_mepml_present_held(GFX_KEY_BACKSPACE))
        step = -1;
    if (gfx_is_key_pressed(GFX_KEY_HOME)) editor_mepml_present_goto(editor, 0);
    if (gfx_is_key_pressed(GFX_KEY_END)) editor_mepml_present_goto(editor, (int)editor_mepml_present(editor)->pages.len - 1);
    if (gfx_is_key_pressed(GFX_KEY_ESCAPE)) {
        editor_mepml_present_stop(editor);
        return true;
    }
    int ch = 0;
    while ((ch = gfx_get_char_pressed()) > 0) {
        switch (ch) {
            case ' ':
            case 'l': step = 1; break;
            case 'h': step = -1; break;
            // j / k: down / up a slide taller than the screen (larger text).
            case 'j': editor_mepml_present_scroll(editor, 1); break;
            case 'k': editor_mepml_present_scroll(editor, -1); break;
            // n: normal mode -- the cursor on the slide, at its first
            // character, and vim's keys (P comes back).
            case 'n':
                editor_mepml_present_set_caret(editor, true);
                editor_mepml_present_drain_chars();
                return true;
            case 'g': editor_mepml_present_goto(editor, 0); break;
            case 'G': editor_mepml_present_goto(editor, (int)editor_mepml_present(editor)->pages.len - 1); break;
            case 'f':
            case 'r':
            case '+':
            case '=':
            case '-':
            case '0': editor_mepml_present_key(editor, ch); break;
            case 'q':
                editor_mepml_present_key(editor, ch);
                editor_mepml_present_drain_chars();
                return true;
            case ':':
                editor_mepml_host_enter_command(editor);
                editor_mepml_present_drain_chars();
                return true;
            default: break;
        }
        if (!editor_mepml_present_live(editor)) return true;
    }
    p = editor_mepml_present_live(editor);
    if (step != 0 && p) editor_mepml_present_goto(editor, p->page + step);
    return true;
}

void editor_mepml_present_key(EditorState *editor, int ch) {
    EditorMepmlPresent *p = editor_mepml_present_mut(editor);
    switch (ch) {
        case 'f': editor_mepml_present_set_fullscreen(editor, !p->fullscreen); break;
        case 'r': editor_mepml_present_rebuild(editor); break;
        case 'q': editor_mepml_present_stop(editor); break;
        case '+':
        case '=':
        case '-':
        case '0':
            if (p->saved_font_px <= 0.0f) p->saved_font_px = editor_mepml_host_font_px();
            p->autofit = false;
            p->page_px.len = 0;
            p->settled.len = 0;
            p->warm_pending = true;
            if (ch == '0') {
                // Back to the size before the presentation, or in full
                // screen to the size that fits it.
                p->autofit = p->fullscreen;
                p->fit_w = p->fit_h = -1;
                if (!p->fullscreen) editor_mepml_host_set_font_px(p->saved_font_px);
            } else {
                editor_mepml_host_set_font_px(ch == '-' ? editor_mepml_host_font_px() / EDITOR_MEPML_PRESENT_FONT_STEP
                                                        : editor_mepml_host_font_px() * EDITOR_MEPML_PRESENT_FONT_STEP);
            }
            break;
        default: break;
    }
}

// --- Running blocks from a slide -----------------------------------------------------------------

int editor_mepml_present_source_fence(const EditorState *editor, int run_id) {
    StrView code = SV_LIT("");
    int code_fence = -1, buffer = -1;
    const EditorMepmlGuiRun *g = editor_mepml_gui_run(editor, run_id);
    const EditorMepmlTermRun *t = g ? NULL : editor_mepml_term_run(editor, run_id);
    if (g) {
        code = str_view(&g->code);
        code_fence = g->fence_row;
        buffer = g->buffer_id;
    } else if (t) {
        code = str_view(&t->code);
        code_fence = t->fence_row;
        buffer = t->buffer_id;
    }
    const BufferCore *buf = editor_mepml_host_buffer_at((EditorState *)(uintptr_t)editor, buffer);
    if (!buf) return -1;
    // Where its block is now (the document may have changed above it).
    MepmlDocument doc;
    mepml_document_init(&doc);
    editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
    const MepmlBlock *blk = editor_mepml_block_for_run(&doc, code, code_fence);
    const int fence = blk ? blk->code_line_start - 1 : -1;
    mepml_document_free(&doc);
    return fence;
}

int editor_mepml_present_running_at(const EditorState *editor, int fence) {
    const EditorMepmlPresent *p = editor_mepml_present(editor);
    if (!p->active) return -1;
    for (size_t i = 0; i < editor_mepml_gui_count(editor); i++) {
        const EditorMepmlGuiRun *g = editor_mepml_gui_at(editor, i);
        if (g->buffer_id == p->source_buffer && editor_mepml_present_source_fence(editor, g->id) == fence) return g->id;
    }
    for (size_t i = 0; i < editor_mepml_term_count(editor); i++) {
        const EditorMepmlTermRun *t = editor_mepml_term_at(editor, i);
        if (t->buffer_id == p->source_buffer && editor_mepml_present_source_fence(editor, t->id) == fence) return t->id;
    }
    return -1;
}

static void editor_mepml_present_start_fences(EditorState *editor, const MepmlInts *fences) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (fences->len == 0 || !editor_mepml_host_has_lua(editor) || !p) return;
    // mep_mepml_run_block reads the block and the file from the current
    // buffer and remembers which buffer to write back to, so the source is
    // current just while each run starts.
    EditorMepmlPaneInfo pane;
    editor_mepml_host_cur_pane(editor, &pane);
    editor_mepml_host_pane_set_buffer(editor, p->source_buffer);
    char code[64];
    for (size_t i = 0; i < fences->len; i++) {
        snprintf(code, sizeof code, "mep.mepml_run_block_at(%d)", fences->items[i] + 1);
        editor_mepml_host_lua_do(editor, code);
    }
    editor_mepml_host_pane_set_buffer(editor, pane.buffer_id);
    editor_mepml_host_pane_set_cursor(editor, pane.cursor_row, pane.cursor_col);
    editor_mepml_host_pane_set_scroll_row(editor, pane.scroll_row);
}

static void editor_mepml_present_auto_start(EditorState *editor) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p || p->pages.len == 0) return;
    // A web page, app or program on the slide is the slide's: it runs
    // (live, under the mouse) as soon as the slide is shown, rather than as
    // its last picture or output. It keeps running while other slides
    // show; the presentation's end stops it.
    MepmlInts start = {NULL, 0, 0};
    const MepmlPresentationPage *page = &p->pages.items[p->page];
    for (size_t i = 0; i < page->blocks.len; i++) {
        const MepmlShown *sh = &page->blocks.items[i];
        if (!sh->live || sh->source_fence < 0 || editor_mepml_present_running_at(editor, sh->source_fence) >= 0) continue;
        array_push(&start, sh->source_fence);
        editor_mepml_ints_insert(&p->auto_started, sh->source_fence);
    }
    editor_mepml_present_start_fences(editor, &start);
    array_free(&start);
}

bool editor_mepml_present_run_blocks(EditorState *editor, int view_row) {
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p || p->pages.len == 0) return false;
    // What can run from the slide: a block whose code it shows, or a live
    // one (a web page, an app, a window) whose output it shows. The view's
    // first row is the cursor's blank, so page line k is view row k + 1.
    MepmlInts fences = {NULL, 0, 0};
    const MepmlPresentationPage *page = &p->pages.items[p->page];
    for (size_t i = 0; i < page->blocks.len; i++) {
        const MepmlShown *sh = &page->blocks.items[i];
        if (!sh->code && !sh->live) continue;
        if (view_row >= 0 && (view_row < sh->first + 1 || view_row > sh->last + 1)) continue;
        array_push(&fences, sh->source_fence);
    }
    if (fences.len == 0) {
        editor_mepml_present_status(editor, view_row < 0 ? SV_LIT("Nothing on this slide to run") : SV_LIT("Not on a block the slide can run"));
        array_free(&fences);
        return false;
    }
    if (!editor_mepml_host_has_lua(editor)) {
        array_free(&fences);
        return false;
    }
    // A program already running from one of them (a web app, a window): this
    // stops it instead, so C-c C-c starts and stops a live block.
    int stopped = 0;
    MepmlInts start = {NULL, 0, 0};
    for (size_t i = 0; i < fences.len; i++) {
        const int running = editor_mepml_present_running_at(editor, fences.items[i]);
        if (running >= 0) {
            editor_mepml_run_stop(editor, running);
            editor_mepml_ints_erase(&p->auto_started, fences.items[i]);
            ++stopped;
        } else {
            array_push(&start, fences.items[i]);
        }
    }
    // Run in the document: its block has the options the slide leaves out,
    // and its results region is where they go (the slide follows).
    editor_mepml_present_start_fences(editor, &start);
    Str msg = STR_INIT;
    if (start.len) str_appendf(&msg, "Running %zu%s", start.len, start.len == 1 ? " block" : " blocks");
    if (stopped > 0) str_appendf(&msg, "%s%d", msg.len ? ", stopping " : "Stopping ", stopped);
    editor_mepml_present_status(editor, str_view(&msg));
    str_free(&msg);
    array_free(&start);
    array_free(&fences);
    return true;
}

void editor_mepml_present_take_warm(EditorState *editor, EditorMepmlWarmList *out) {
    editor_mepml_warm_list_free(out);
    EditorMepmlPresent *p = editor_mepml_present_live(editor);
    if (!p || !p->warm_pending || p->pages.len == 0) return;
    // Full screen renders at the size the screen gets, known once the
    // window has become full screen; ask again then.
    const bool fitted = p->fullscreen && p->autofit;
    if (fitted && p->fit_px <= 0.0f) return;
    p->warm_pending = false;
    const int n = (int)p->pages.len;
    // The slide shown, the ones after it in order, then those before.
    for (int k = 0; k < n; ++k) {
        const int page = (p->page + k) % n;
        float px = editor_mepml_host_font_px();
        if (fitted) {
            const float *known = editor_mepml_page_px_find(p, page);
            px = known ? *known : p->fit_px;
        }
        const StrList *lines = &p->pages.items[page].lines;
        StrView *v = editor_mepml_present_views(lines);
        MepmlDocument doc;
        mepml_document_init(&doc);
        mepml_parse(v, lines->len, false, &doc);
        free(v);
        OrgDocLatexFragments frags;
        memset(&frags, 0, sizeof frags);
        editor_mepml_latex_fragments_of(&doc, lines, &frags);
        for (size_t i = 0; i < frags.blocks.len + frags.inlines.len; i++) {
            const Str *body = i < frags.blocks.len ? &frags.blocks.items[i].body : &frags.inlines.items[i - frags.blocks.len].body;
            bool seen = false;
            for (size_t j = 0; j < out->len && !seen; j++)
                seen = out->items[j].px == px && sv_eq(str_view(&out->items[j].body), str_view(body));
            if (seen) continue;
            EditorMepmlWarm w;
            w.body = str_from(str_view(body));
            w.px = px;
            array_push(out, w);
        }
        org_latex_fragments_free(&frags);
        mepml_document_free(&doc);
    }
}

void editor_mepml_warm_list_free(EditorMepmlWarmList *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].body);
    array_free(l);
}

// The presented page, when the current buffer is the view.
static const MepmlPresentationPage *editor_mepml_present_current_page(const EditorState *editor) {
    const EditorMepmlPresent *p = editor_mepml_present(editor);
    if (!p->active || editor_mepml_host_current_buffer(editor) != p->view_buffer || p->pages.len == 0) return NULL;
    return &p->pages.items[editor_mepml_present_clampi(p->page, 0, (int)p->pages.len - 1)];
}

void editor_mepml_present_outputs(const EditorState *editor, MepmlInts *out) {
    const MepmlPresentationPage *page = editor_mepml_present_current_page(editor);
    if (!page) return;
    for (size_t i = 0; i < page->outputs.len; i++) array_push(out, page->outputs.items[i]);
}

bool editor_mepml_present_page_of(const EditorState *editor, EditorMepmlShownList *shown, MepmlLineTexts *alts) {
    shown->len = 0;
    mepml_line_texts_free(alts);
    const MepmlPresentationPage *page = editor_mepml_present_current_page(editor);
    if (!page) return false;
    for (size_t i = 0; i < page->blocks.len; i++) {
        EditorMepmlShown s;
        s.source_fence = page->blocks.items[i].source_fence;
        s.live_fence = page->blocks.items[i].live_fence;
        array_push(shown, s);
    }
    for (size_t i = 0; i < page->alts.len; i++) {
        MepmlLineText t;
        t.line = page->alts.items[i].line;
        t.text = str_from(str_view(&page->alts.items[i].text));
        array_push(alts, t);
    }
    return true;
}

// --- Fragments, spans, results ------------------------------------------------------------

static bool editor_mepml_blank_sv(StrView t) {
    for (size_t i = 0; i < t.len; i++)
        if (t.ptr[i] != ' ' && t.ptr[i] != '\t') return false;
    return true;
}

// Whether nothing but blanks shares the fragment's first line before it
// or its last line after it.
static bool editor_mepml_owns_rows(const StrList *lines, MepmlPos p, MepmlPos q) {
    if (p.line < 0 || q.line >= (int)lines->len) return false;
    const StrView first = str_view(&lines->items[p.line]), last = str_view(&lines->items[q.line]);
    // (A negative column was a huge size_t: the whole line before, nothing after.)
    const size_t pc = p.col < 0 ? SIZE_MAX : (size_t)p.col, qc = q.col < 0 ? SIZE_MAX : (size_t)q.col;
    return editor_mepml_blank_sv(sv_make(first.ptr, pc < first.len ? pc : first.len)) &&
           editor_mepml_blank_sv(qc < last.len ? sv_make(last.ptr + qc, last.len - qc) : sv_make(last.ptr, 0));
}

static void editor_mepml_latex_walk(const MepmlBlock *b, const MepmlInlines *ins, const StrList *lines, OrgDocLatexFragments *out) {
    for (size_t i = 0; i < ins->len; i++) {
        const MepmlInline *x = &ins->items[i];
        if (x->kind != MEPML_INLINE_MATH) {
            editor_mepml_latex_walk(b, &x->children, lines, out);
            continue;
        }
        const bool display = sv_eq(str_view(&x->arg), SV_LIT("display"));
        Str body = STR_INIT;
        str_append_cstr(&body, display ? "\\[" : "$");
        str_append(&body, str_view(&x->text));
        str_append_cstr(&body, display ? "\\]" : "$");
        const MepmlPos p = mepml_block_offset_to_pos(b, x->start), q = mepml_block_offset_to_pos(b, x->end);
        // A fragment that spans lines and has them to itself (a `\(` alone
        // on its line, the maths, then `\)`) is a display in all but name:
        // rendered inline it was squeezed to one text row, with the rows
        // under it left blank. Drawn as a block instead, like a `$$` one.
        if (p.line != q.line && editor_mepml_owns_rows(lines, p, q)) {
            OrgDocLatexBlock blk;
            blk.start_row = p.line + 1;
            blk.end_row = q.line + 1;
            blk.body = body;
            array_push(&out->blocks, blk);
            continue;
        }
        OrgDocLatexInline f;
        memset(&f, 0, sizeof f);
        f.body = body;
        for (int line = p.line; line <= q.line; ++line) {
            OrgLatexInlinePart part;
            part.row = line + 1;
            part.col_start = (line == p.line ? p.col : 0) + 1;
            part.col_end = (line == q.line ? q.col : line < (int)lines->len ? (int)lines->items[line].len : 0) + 1;
            array_push(&f.parts, part);
        }
        array_push(&out->inlines, f);
    }
}

void editor_mepml_latex_fragments_of(const MepmlDocument *doc, const StrList *lines, OrgDocLatexFragments *out) {
    for (size_t bi = 0; bi < doc->blocks.len; bi++) {
        const MepmlBlock *b = &doc->blocks.items[bi];
        if (b->kind == MEPML_BLOCK_MATH_BLOCK) {
            int end = b->line_end;
            if (b->caption_line >= 0 && b->caption_line - 1 < end) end = b->caption_line - 1;
            if (b->alt_line >= 0 && b->alt_line - 1 < end) end = b->alt_line - 1;
            OrgDocLatexBlock f;
            f.start_row = b->line_start + 1;
            f.end_row = end + 1;
            str_init(&f.body);
            str_append_cstr(&f.body, "\\[");
            str_append(&f.body, str_view(&b->code));
            str_append_cstr(&f.body, "\\]");
            array_push(&out->blocks, f);
            continue;
        }
        editor_mepml_latex_walk(b, &b->inlines, lines, out);
        editor_mepml_latex_walk(b, &b->caption_inlines, lines, out);
        for (size_t i = 0; i < b->items.len; i++) editor_mepml_latex_walk(b, &b->items.items[i].content, lines, out);
        for (size_t r = 0; r < b->rows.len; r++)
            for (size_t c = 0; c < b->rows.items[r].len; c++) editor_mepml_latex_walk(b, &b->rows.items[r].items[c].content, lines, out);
    }
}

void editor_mepml_latex_fragments(EditorState *editor, OrgDocLatexFragments *out) {
    const BufferCore *buf = editor_mepml_host_current_core(editor);
    if (buf->mepml_raw) return;  // a raw document's maths stays source
    const struct EditorMepmlParse *e =
        editor_mepml_parse_entry(editor, editor_mepml_host_current_buffer(editor), buf, false);
    editor_mepml_latex_fragments_of(&e->doc, &buf->lines, out);
}

void editor_mepml_literal_spans(EditorState *editor, OrgLiteralSpan **out, size_t *n) {
    const uint32_t literal = MEPML_STYLE_CODE | MEPML_STYLE_RESULT | MEPML_STYLE_VERBATIM | MEPML_STYLE_MATH |
                             MEPML_STYLE_META | MEPML_STYLE_DIRECTIVE | MEPML_STYLE_CITE | MEPML_STYLE_TABLE_RULE |
                             MEPML_STYLE_RULE;
    struct {
        OrgLiteralSpan *items;
        size_t len, cap;
    } spans = {NULL, 0, 0};
    // Markup covers a link's `|url]` and a command's `\color{red}{` too,
    // so a URL or a colour name is never checked as a word.
    const struct EditorMepmlParse *e = editor_mepml_current_spans(editor, false);
    for (size_t i = 0; i < e->spans.len; i++) {
        const MepmlSpan *s = &e->spans.items[i];
        if (!s->markup && !(s->style & literal)) continue;
        OrgLiteralSpan sp;
        sp.row = s->line + 1;
        sp.col_start = s->col_start + 1;
        sp.col_end = s->col_end + 1;
        array_push(&spans, sp);
    }
    *out = spans.items;
    *n = spans.len;
}

bool editor_mepml_splice_results(EditorState *editor, int buffer_id, int fence_row, StrView code, StrView output, StrView run_key) {
    const BufferCore *buf = editor_mepml_host_buffer_at(editor, buffer_id);
    if (!buf) return false;
    MepmlDocument doc;
    mepml_document_init(&doc);
    editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
    bool done = false;
    for (size_t bi = 0; bi < doc.blocks.len; bi++) {
        const MepmlBlock *b = &doc.blocks.items[bi];
        if (b->origin.len || b->kind != MEPML_BLOCK_CODE || b->code_line_start - 1 != fence_row) continue;
        if (!sv_eq(str_view(&b->code), code)) break;  // edited while it ran
        if (run_key.len) {
            MepmlCodeRunSource run;
            memset(&run, 0, sizeof run);
            mepml_resolve_code_run_source(&doc, b, &run);
            const bool same = run.error.len == 0 && sv_eq(str_view(&run.key), run_key);
            str_free(&run.code);
            str_free(&run.key);
            str_free(&run.error);
            if (!same) break;
        }
        int first = 0, last = 0;
        mepml_results_replace_range(b, &first, &last);
        // results=html (or svg, or output that is an SVG image): the output
        // is HTML, kept as such and rendered.
        Str format = STR_INIT;
        mepml_result_format_for_output(b, output, &format);
        StrList lines = STRLIST_INIT;
        mepml_format_results(output, str_view(&format), &lines);
        str_free(&format);
        if (first == last && first > (int)buf->lines.len) first = last = (int)buf->lines.len;
        bool same = false;
        if (run_key.len) {
            // (std::equal over both ranges: as long as each other, line for line the same.)
            same = first >= 0 && last >= first && (size_t)last <= buf->lines.len && (size_t)(last - first) == lines.len;
            for (size_t i = 0; same && i < lines.len; i++)
                same = sv_eq(str_view(&lines.items[i]), str_view(&buf->lines.items[(size_t)first + i]));
        }
        if (!same) editor_mepml_host_replace_lines(editor, buffer_id, first, last, &lines);
        strlist_free(&lines);
        done = true;
        break;
    }
    mepml_document_free(&doc);
    return done;
}

bool editor_mepml_present_context(const EditorState *editor, MepmlHighlightContext *out) {
    const MepmlPresentationPage *page = editor_mepml_present_current_page(editor);
    if (!page) return false;
    char number[16];
    snprintf(number, sizeof number, "%d", page->number);
    mepml_element_free(&out->container);
    mepml_element_make_attr(&out->container, SV_LIT("slide"), SV_LIT("number"), sv_from_cstr(number));
    out->title_page = page->number == 0;
    if (out->title_page) mepml_element_with(&out->container, SV_LIT("title"), SV_LIT(""));
    return true;
}

bool editor_mepml_present_sheet_sources(const EditorState *editor, StrList *paths, StrList *inline_texts) {
    const EditorMepmlPresent *p = editor_mepml_present(editor);
    if (!p->active || editor_mepml_host_current_buffer(editor) != p->view_buffer) return false;
    for (size_t i = 0; i < p->sheet_paths.len; i++) strlist_push(paths, str_view(&p->sheet_paths.items[i]));
    for (size_t i = 0; i < p->inline_sheets.len; i++) strlist_push(inline_texts, str_view(&p->inline_sheets.items[i]));
    return true;
}

bool editor_mepml_presenting(const EditorState *editor) {
    const EditorMepmlPresent *p = editor_mepml_present(editor);
    return p->active && editor_mepml_host_current_buffer(editor) == p->view_buffer;
}
