// Pure-C core: src/editor_pdf.cpp translated (plans/PURE_C_SPRINT_PLAN.md
// S3, plans/pure_c_translation_brief.md). The PDF viewer's editor side: the
// Editor's PDF methods forward to editor_pdf.c (stores, rasters,
// scrolling, search, caret, annotations, auto-reload, keys), the host
// functions give that C the parts of the editor that were in C++, and
// buffer opening and the note-LaTeX cache stay here.

#include "editor.h"
#include "editor_internal.h"

#include <stdlib.h>
#include <string.h>

#include "base/umap.h"
#include "editor_pdf.h"
#include "editor_register.h"
#include "lua_env.h"

// `status_message_ = msg` (msg is taken over).
static void pdf_set_status(EditorState *e, Str msg) {
    str_free(&e->status_message_);
    e->status_message_ = msg;
}

// registers_[name] (std::unordered_map::operator[]: created empty when absent).
static Register *pdf_register_slot(EditorState *e, char name) {
    const uint64_t key = (uint64_t)(unsigned char)name;
    Register **slot = (Register **)intmap_get(&e->registers_, key);
    if (slot && *slot) return *slot;
    Register *reg = (Register *)malloc(sizeof *reg);
    editor_register_init(reg);
    *(Register **)intmap_put(&e->registers_, key, NULL) = reg;
    return reg;
}

int editor_pdf_host_current_pane(const EditorState *editor) {
    return ed_pdf_host_current_pane((EditorState *)editor);
}
int editor_pdf_host_current_buffer(const EditorState *editor) {
    return ed_pdf_host_current_buffer((EditorState *)editor);
}
int editor_pdf_host_active_pane(const EditorState *editor) { return ed_active_pane_id((EditorState *)editor); }
BufferCore *editor_pdf_host_buffer(EditorState *editor, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)editor->buffers_.len) return NULL;
    return (BufferCore *)ed_get_buffer(editor, buffer_id);
}
void editor_pdf_host_buffer_path(const EditorState *editor, int buffer_id, Str *out) {
    Str path = ed_pdf_host_buffer_path((EditorState *)editor, buffer_id);
    str_set(out, str_view(&path));
    str_free(&path);
}
void editor_pdf_host_stat(StrView path, DiskStamp *out) { *out = StatDiskStamp(path); }
void editor_pdf_host_enter_command(EditorState *editor) { ed_pdf_host_enter_command(editor); }
bool editor_pdf_host_leader(EditorState *editor) { return ed_pdf_host_leader(editor); }
void editor_pdf_host_yank(EditorState *editor, StrView text) { ed_pdf_host_yank(editor, text); }
bool editor_pdf_host_lua_has(const EditorState *editor, const char *fn) {
    return ed_pdf_host_lua_has((EditorState *)editor, fn);
}
void editor_pdf_host_lua_call(EditorState *editor, const char *fn, int nargs, StrView a, StrView b, StrView c) {
    ed_pdf_host_lua_call(editor, fn, nargs, a, b, c);
}

int ed_pdf_host_current_pane(EditorState *e) { return ed_cur_pane(e)->id; }
int ed_pdf_host_current_buffer(EditorState *e) { return ed_cur_pane(e)->buffer_id; }
Str ed_pdf_host_buffer_path(EditorState *e, int buffer_id) { return ed_pdf_buffer_path(e, buffer_id); }
void ed_pdf_host_enter_command(EditorState *e) { ed_enter_command(e); }
bool ed_pdf_host_leader(EditorState *e) {
    if (e->whichkey_bindings_.len == 0) return false;
    ed_trigger_which_key(e);
    return true;
}
// Same two steps every non-Buffer yank takes: write the registers, then
// push the unnamed one at the system clipboard.
void ed_pdf_host_yank(EditorState *e, StrView text) {
    Register *target = ed_register_for(e, 0);
    str_set(&target->text, text);
    target->linewise = false;
    target->blockwise = false;
    Register *zero = pdf_register_slot(e, '0');
    if (zero != target) editor_register_copy(zero, target);
    ed_sync_unnamed_to_system_clipboard(e);
}
bool ed_pdf_host_lua_has(EditorState *e, const char *fn) { return e->lua_ && lua_env_has_global_function(e->lua_, fn); }
void ed_pdf_host_lua_call(EditorState *e, const char *fn, int nargs, StrView a, StrView b, StrView c) {
    if (!e->lua_) return;
    if (nargs == 3) lua_env_call_global_3_strings(e->lua_, fn, a, b, c);
    else lua_env_call_global_2_strings(e->lua_, fn, a, b);
}

// --- The PDF viewer ------------------------------------------------------------------

bool ed_is_pdf_buffer(EditorState *e, int buffer_id) { return editor_pdf_is_buffer(e, buffer_id); }
const PdfSession *ed_get_pdf(EditorState *e, int pane_id) { return editor_pdf_find(e, pane_id); }
PdfSession *ed_get_pdf_mutable(EditorState *e, int pane_id) { return editor_pdf_find(e, pane_id); }
PdfBufferState *ed_pdf_buffer_for(EditorState *e, int buffer_id) { return editor_pdf_buffer(e, buffer_id); }
const PdfBufferState *ed_pdf_buffer_for_2(EditorState *e, int buffer_id) { return editor_pdf_buffer(e, buffer_id); }
PdfSession *ed_ensure_pdf_session(EditorState *e, int pane_id, int buffer_id) {
    return editor_pdf_ensure_session(e, pane_id, buffer_id);
}
PdfSession *ed_any_pdf_session_for_buffer(EditorState *e, int buffer_id) {
    return editor_pdf_any_session_for_buffer(e, buffer_id);
}
void ed_goto_pdf_page_pane(EditorState *e, int pane_id, int page) { editor_pdf_goto_page_pane(e, pane_id, page); }
void ed_goto_pdf_page(EditorState *e, int buffer_id, int page) { editor_pdf_goto_page(e, buffer_id, page); }
const PdfTextHitList *ed_pdf_find(EditorState *e, int buffer_id, StrView query) {
    return editor_pdf_find_matches(e, buffer_id, query);
}
void ed_pdf_goto_match(EditorState *e, int buffer_id, int index) { editor_pdf_goto_find_match(e, buffer_id, index); }
void ed_clear_pdf_search(EditorState *e, PdfSession *sess) { editor_pdf_clear_search(e, sess); }
void ed_pdf_page_size_pt(EditorState *e, PdfSession *sess, int page_index, double *w_pt, double *h_pt) {
    (void)e;
    double w = 0, h = 0;
    editor_pdf_page_size_pt(sess, page_index, &w, &h);
    *w_pt = w;
    *h_pt = h;
}
float ed_pdf_page_screen_height_px(EditorState *e, PdfSession *sess, int page_index) {
    (void)e;
    return editor_pdf_page_screen_height(sess, page_index);
}
void ed_fit_pdf_page(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_fit_page(sess);
}
void ed_request_pdf_fit_page(EditorState *e, int buffer_id) { editor_pdf_request_fit_page(e, buffer_id); }
void ed_resize_pdf_viewport(EditorState *e, int pane_id, int w, int h) { editor_pdf_resize_viewport(e, pane_id, w, h); }
void ed_ensure_pdf_pages_rastered(EditorState *e, int pane_id) { editor_pdf_ensure_rastered(e, pane_id); }
void ed_recompute_pdf_page_highlights(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_recompute_highlights(sess);
}
void ed_recompute_pdf_page_annots(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_recompute_annots(sess);
}

int ed_pdf_highlight_color_count(EditorState *e) {
    (void)e;
    return editor_pdf_highlight_color_count();
}
const char *ed_pdf_highlight_color_name(EditorState *e, int index) {
    (void)e;
    return editor_pdf_highlight_color_name(index);
}
void ed_set_pdf_highlight_color(EditorState *e, int index) { editor_pdf_set_highlight_color(e, index); }
bool ed_set_pdf_highlight_color_by_name(EditorState *e, StrView name) {
    return editor_pdf_set_highlight_color_by_name(e, name);
}
// C++ took the annotation by value and handed the C side a converted copy;
// the C side takes what it is given, so it gets a copy here too.
void ed_add_pending_pdf_annot(EditorState *e, PdfSession *sess, int buffer_id, const PdfMarkupAnnot *a) {
    PdfMarkupAnnot c;
    pdf_markup_annot_init(&c);
    pdf_markup_annot_copy(&c, a);
    editor_pdf_add_pending_annot(e, sess, buffer_id, &c);
    pdf_markup_annot_free(&c);
}

void ed_set_pdf_note_latex_png(EditorState *e, StrView key, StrView png) { umap_set(&e->pdf_note_latex_png_, key, png); }

bool ed_pdf_note_latex_requested(EditorState *e, StrView key) { return umap_has(&e->pdf_note_latex_png_, key); }

Str ed_pdf_note_latex_png(EditorState *e, StrView key) {
    const Str *v = umap_get(&e->pdf_note_latex_png_, key);
    return v == NULL ? str_from(SV_LIT("")) : str_from(str_view(v));
}

void ed_enter_pdf_annotate_mode(EditorState *e) { editor_pdf_enter_annotate_mode(e); }
void ed_pdf_note_prompt(EditorState *e) { editor_pdf_note_prompt(e); }
PdfAnnotTarget ed_active_annot_target(EditorState *e, PdfSession *sess) {
    (void)e;
    PdfAnnotTarget t;
    editor_pdf_annot_target_init(&t);
    editor_pdf_annot_target_free(&t);
    editor_pdf_active_annot_target(sess, &t);
    return t;
}
PdfAnnotTarget ed_resolve_annot_target_at_caret(EditorState *e, PdfSession *sess) {
    (void)e;
    PdfAnnotTarget t;
    editor_pdf_annot_target_init(&t);
    editor_pdf_annot_target_free(&t);
    editor_pdf_resolve_annot_target_at_caret(sess, &t);
    return t;
}
void ed_apply_pdf_note_to_target(EditorState *e, PdfSession *sess, const PdfAnnotTarget *t, StrView text) {
    editor_pdf_apply_note_to_target(e, sess, t, text);
}
void ed_pdf_delete_target(EditorState *e) { editor_pdf_delete_target(e); }
void ed_pdf_search_command(EditorState *e, StrView query) { editor_pdf_search_command(e, query); }
void ed_pdf_highlight_current_match(EditorState *e) { editor_pdf_highlight_current_match(e); }
void ed_pdf_add_note(EditorState *e, StrView text) { editor_pdf_add_note(e, text); }

void ed_load_caret_glyphs(EditorState *e, PdfSession *sess, int page) {
    (void)e;
    editor_pdf_load_caret_glyphs(sess, page);
}
void ed_sync_pdf_caret_glyph(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_sync_caret_glyph(sess);
}
void ed_pdf_caret_update_visual(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_caret_update_visual(sess);
}
Str ed_pdf_selection_text(EditorState *e, const PdfSession *sess) {
    (void)e;
    Str s = STR_INIT;
    editor_pdf_selection_text(sess, &s);
    return s;
}
int ed_pdf_selection_page(EditorState *e, const PdfSession *sess) {
    (void)e;
    return editor_pdf_selection_page(sess);
}
void ed_pdf_yank_selection(EditorState *e, PdfSession *sess) { editor_pdf_yank_selection(e, sess); }
bool ed_pdf_yank_current_selection(EditorState *e) { return editor_pdf_yank_current_selection(e); }
Str ed_pdf_text_under_annot(EditorState *e, PdfSession *sess, const PdfAnnotTarget *t) {
    (void)e;
    Str s = STR_INIT;
    editor_pdf_text_under_annot(sess, t, &s);
    return s;
}
PdfAnnotTarget ed_newest_pending_highlight_on_page(EditorState *e, PdfSession *sess, int page) {
    (void)e;
    PdfAnnotTarget t;
    editor_pdf_annot_target_init(&t);
    editor_pdf_annot_target_free(&t);
    editor_pdf_newest_pending_highlight(sess, page, &t);
    return t;
}
bool ed_pdf_ask_passage(EditorState *e, PdfSession *sess, Str *text, int *page, Str *source) {
    (void)e;
    if (text == NULL || page == NULL) return false;
    Str t = STR_INIT, src = STR_INIT;
    const bool ok = editor_pdf_ask_passage(sess, &t, page, source ? &src : NULL);
    str_free(text);
    *text = t;
    if (source) {
        str_free(source);
        *source = src;
    } else {
        str_free(&src);
    }
    return ok;
}
void ed_pdf_ask_about_selection(EditorState *e, PdfSession *sess, int how) { editor_pdf_ask_about_selection(e, sess, how); }
void ed_pdf_caret_ensure_visible(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_caret_ensure_visible(sess);
}
void ed_pdf_caret_move(EditorState *e, PdfSession *sess, int cp) {
    (void)e;
    editor_pdf_caret_move(sess, cp);
}
void ed_pdf_caret_place_at_device(EditorState *e, int pane_id, int page, double dx, double dy) {
    editor_pdf_caret_place_at_device(e, pane_id, page, dx, dy);
}
bool ed_pdf_caret_state(EditorState *e, PdfCaretReport *out) { return editor_pdf_caret_state(e, out); }
bool ed_pdf_caret_key(EditorState *e, int cp) { return editor_pdf_caret_key(e, cp); }
bool ed_pdf_caret_place_in_view(EditorState *e, PdfSession *sess) {
    (void)e;
    return editor_pdf_caret_place_in_view(sess);
}
bool ed_pdf_caret_on_screen(EditorState *e, PdfSession *sess) {
    (void)e;
    return editor_pdf_caret_on_screen(sess);
}
void ed_pdf_caret_toggle_visual(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_caret_toggle_visual(sess);
}
void ed_pdf_annot_leader_action(EditorState *e, PdfSession *sess, int cp) { editor_pdf_annot_leader_action(e, sess, cp); }
void ed_run_pdf_search(EditorState *e, PdfSession *sess, StrView query) {
    (void)e;
    editor_pdf_run_search(sess, query);
}
void ed_goto_pdf_match(EditorState *e, PdfSession *sess, int index) { editor_pdf_goto_match(e, sess, index); }

void ed_open_pdf_in_place(EditorState *e, StrView path, const unsigned char *bytes, size_t len) {
    int buffer_id = -1;
    for (size_t i = 0; i < e->buffers_.len; i++) {
        if (!ed_buffer_in_active_workspace(e, (int)i)) continue;
        const BufferCore *b = ed_buffer_at(e, i);
        if (!b->deleted && b->filename.len != 0 && sv_eq(str_view(&b->filename), path)) {
            buffer_id = (int)i;
            break;
        }
    }
    if (buffer_id < 0) {
        PdfDocCore *doc = pdf_doc_new();
        if (!pdf_doc_load(doc, bytes, len)) {
            Str msg = str_from(SV_LIT("E-\""));
            str_append(&msg, path);
            str_append(&msg, SV_LIT("\": "));
            str_append(&msg, str_view(&doc->error));
            pdf_set_status(e, msg);
            pdf_doc_unref(doc);
            return;
        }
        buffer_id = ed_create_empty_buffer(e);
        str_set(&ed_buffer_at(e, (size_t)buffer_id)->filename, path);
        // The shared per-buffer state (document + annotations), stamped
        // against the file; each pane's own view state is created lazily
        // (below and on every frame from the UI). No render here -- the
        // UI's per-frame editor_pdf_ensure_rastered handles it.
        editor_pdf_add_buffer(e, buffer_id, doc);
    }
    ed_cur_pane(e)->buffer_id = buffer_id;
    ed_cur_pane(e)->cursor = (CursorPos){0, 0};
    ed_cur_pane(e)->scroll_row = 0;
    // Give the focused pane its own view onto this PDF right away (a second
    // pane on an already-open file gets an independent page/scroll/zoom).
    ed_ensure_pdf_session(e, ed_cur_pane(e)->id, buffer_id);
    e->pending_g_ = false;  // avoid gg/G leakage from whatever mode preceded this
    str_clear(&e->status_message_);
}

void ed_reload_pdf_buffer(EditorState *e, int buffer_id, const unsigned char *bytes, size_t len, bool keep_view) {
    editor_pdf_reload_buffer(e, buffer_id, bytes, len, keep_view);
}

Str ed_pdf_buffer_path(EditorState *e, int buffer_id) {
    if (buffer_id < 0 || buffer_id >= (int)e->buffers_.len) return str_from(SV_LIT(""));
    const BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
    if (buf->deleted || buf->filename.len == 0) return str_from(SV_LIT(""));
    return ed_resolve_buffer_path(e, buf, str_view(&buf->filename));
}

void ed_stamp_pdf_buffer(EditorState *e, PdfBufferState *bs) { editor_pdf_stamp_buffer(e, bs); }
void ed_tick_pdf_auto_reload(EditorState *e, double now) { editor_pdf_tick_auto_reload(e, now); }
void ed_rebase_pdf_scroll(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_rebase_scroll(sess);
}
void ed_clamp_pdf_pan_x(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_clamp_pan_x(sess);
}
void ed_apply_pdf_rescale(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_apply_rescale(sess);
}
void ed_settle_pdf_zoom(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_settle_zoom(sess);
}
void ed_apply_pdf_zoom(EditorState *e, PdfSession *sess, float new_zoom) {
    (void)e;
    editor_pdf_apply_zoom(sess, new_zoom);
}
void ed_handle_pdf_input(EditorState *e) { editor_pdf_handle_input(e); }
void ed_handle_pdf_note_input(EditorState *e, PdfSession *sess) { editor_pdf_handle_note_input(e, sess); }
void ed_handle_pdf_search_input(EditorState *e, PdfSession *sess) { editor_pdf_handle_search_input(e, sess); }
void ed_handle_pdf_nav_goto_input(EditorState *e, PdfSession *sess) {
    (void)e;
    editor_pdf_handle_nav_goto_input(sess);
}
void ed_wheel_scroll_pdf(EditorState *e, float dx, float dy) { editor_pdf_wheel(e, dx, dy); }
