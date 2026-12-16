// mep.pdf_* -- the PDF viewer (editor_pdf.c, pdf_doc.h) and mep.pdf_rasterize.

#include "lua_bind_pdf.h"

#include "base64.h"
#include "editor_bridge.h"
#include "editor_html.h"
#include "editor_notify.h"
#include "editor_pdf.h"
#include "editor_state.h"
#include "lua_env.h"
#include "pdf_doc.h"
#include "pdf_outline.h"
#include "pdf_raster.h"
#include "png_codec.h"
#include "text_quality.h"

#include "lauxlib.h"
#include "lua.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void pdf_notify(EditorState *ed, StrView message, EditorNotifyLevel level) {
    editor_notify_push(ed, message, level, sv_make("", 0), NULL, 0, 0, 0, false);
}

// mep.pdf_note_latex_done(key, png): async callback (from kBuiltinPdfAnnot's
// mep_pdf_note_latex) recording that a PDF sticky-note's LaTeX has finished
// rendering to `png`; the UI's margin-note draw (ui_pane_pdf.c) polls ed_pdf_note_latex_png.
int l_pdf_note_latex_done(lua_State *L) {
    const char *key = luaL_checkstring(L, 1);
    const char *png = luaL_checkstring(L, 2);
    editor_pdf_set_note_latex_png(lua_env_editor(L), key, png);
    return 0;
}

// mep.pdf_rasterize(pdf, png, dpi[, page]) -> true | nil, err: one page
// (1-based, default 1) of a PDF as a PNG, by mep's own renderer -- the
// in-house `pdftoppm -png -r dpi -singlefile` (tex_rasterizer = builtin).
/**
 * @brief Implements mep.pdf_rasterize(pdf, png, dpi[, page]): rasterizes one PDF page to a PNG in-process.
 * @param L Lua state.
 * @return Number of values pushed (true, or nil and the reason).
 */
int l_pdf_rasterize(lua_State *L) {
    const char *pdf = luaL_checkstring(L, 1);
    const char *png = luaL_checkstring(L, 2);
    const double dpi = luaL_checknumber(L, 3);
    const int page = (int)luaL_optinteger(L, 4, 1) - 1;
    Str err = STR_INIT;
    if (pdf_rasterize_to_png(pdf, png, dpi, page, &err)) {
        str_free(&err);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushnil(L);
    lua_pushstring(L, str_cstr(&err));
    str_free(&err);
    return 2;
}

// mep.pdf_reload(path): re-reads local file `path` and re-decodes it INTO
// the current pane's existing PdfSession in place (ed_reload_pdf_buffer)
// -- same "hard overwrite of whichever <type> pane is currently active,
// used to refresh an already-recompiled output file" role mep.html_reload
// plays for HTML (kBuiltinRunButton's org branch, builtin_lua.c, is the
// intended caller for both). A no-op (with a notification) if the current
// pane isn't a PDF pane, or if `path` can't be read.
int l_pdf_reload(lua_State *L) {
    const char *path = luaL_checkstring(L, 1);
    EditorState *ed = lua_env_editor(L);
#if !defined(__EMSCRIPTEN__)
    const int buffer_id = editor_current_buffer_id(ed);
    if (!editor_pdf_is_buffer(ed, buffer_id)) {
        pdf_notify(ed, SV_LIT("Not a PDF pane"), EDITOR_NOTIFY_WARN);
        return 0;
    }
    // Read as std::ifstream did: a path that opens reads whatever it yields.
    FILE *in = fopen(path, "rb");
    if (!in) {
        Str message = str_printf("Can't open \"%s\"", path);
        pdf_notify(ed, sv_make(message.ptr, message.len), EDITOR_NOTIFY_ERROR);
        str_free(&message);
        return 0;
    }
    Str bytes = STR_INIT;
    char chunk[65536];
    size_t got;
    while ((got = fread(chunk, 1, sizeof chunk, in)) > 0) str_append_n(&bytes, chunk, got);
    fclose(in);
    editor_pdf_reload_buffer(ed, buffer_id, (const unsigned char *)bytes.ptr, bytes.len, false);
    str_free(&bytes);
#else
    pdf_notify(ed, SV_LIT("mep.pdf_reload: not supported in the wasm build"), EDITOR_NOTIFY_ERROR);
#endif
    return 0;
}

// mep.is_pdf_buffer(buffer_id) -> bool: whether `buffer_id` is a PDF
// pane -- lets Lua-side dispatch (the Structure sidebar, kBuiltinStructure)
// distinguish a PDF buffer from a normal text one by something other
// than sniffing the ".pdf" file extension.
int l_is_pdf_buffer(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    lua_pushboolean(L, editor_pdf_is_buffer(lua_env_editor(L), buffer_id));
    return 1;
}

// mep.pdf_outline(buffer_id) -> array of {title, page, depth}, or nil if
// buffer_id isn't a PDF pane or its document has no /Outlines dict at
// all (most PDFs don't). `page` is 1-indexed (matching mep.get_line's/
// TSStructureNode's own row convention throughout this codebase) with 0
// used as the "unresolved" sentinel -- PdfDoc::Outline's own -1 (a named
// destination this engine doesn't resolve, pdf_outline.h) shifted by the
// same +1 every real page index gets, landing on 0, which (unlike -1)
// is never a legitimate 1-indexed page number, so Lua-side code can
// just check `item.page == 0` rather than needing a second "resolved"
// boolean field.
int l_pdf_outline(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    const PdfBufferState *bs = editor_pdf_buffer(lua_env_editor(L), buffer_id);
    if (!bs || !bs->doc) {
        lua_pushnil(L);
        return 1;
    }
    PdfOutlineList items = {NULL, 0, 0};
    pdf_file_outline(bs->doc->file, &items);
    if (items.len == 0) {
        pdf_outline_list_free(&items);
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    for (size_t i = 0; i < items.len; ++i) {
        lua_newtable(L);
        lua_pushstring(L, str_cstr(&items.items[i].title));
        lua_setfield(L, -2, "title");
        lua_pushinteger(L, items.items[i].page + 1);
        lua_setfield(L, -2, "page");
        lua_pushinteger(L, items.items[i].depth);
        lua_setfield(L, -2, "depth");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    pdf_outline_list_free(&items);
    return 1;
}

// mep.pdf_goto_page(buffer_id, page): jumps buffer_id's own PDF viewer
// to `page` (1-indexed, clamped to the valid range) -- a no-op if
// buffer_id isn't a PDF pane. Built for the Structure sidebar's PDF-
// outline click-to-jump (kBuiltinStructure, builtin_lua.c), which has no
// text row/col to hand mep.set_cursor the way every other filetype's
// structure entries do.
int l_pdf_goto_page(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    int page = (int)luaL_checkinteger(L, 2) - 1;
    editor_pdf_goto_page(lua_env_editor(L), buffer_id, page);
    return 0;
}

static int pdf_buffer_arg(lua_State *L, int idx) {
    return lua_isnoneornil(L, idx) ? editor_current_buffer_id(lua_env_editor(L)) : (int)luaL_checkinteger(L, idx);
}

// A 1-based match index argument as 0-based; -1 for nil.
static int pdf_match_index_arg(lua_State *L, int idx) {
    return lua_isnoneornil(L, idx) ? -1 : (int)luaL_checkinteger(L, idx) - 1;
}

// mep.pdf_find(buffer_id, query) -> occurrences of query in the PDF as {page=, context=, col_start=, col_end=}, and the total count
// -- in page order (the first 2000), case-insensitive; page is 1-based, context the text
// around the match and col_start/col_end its span in it (1-based, end
// exclusive). nil if buffer_id isn't a PDF. The document's text is read
// once, on the first search, so searching per keystroke is cheap.
int l_pdf_find(lua_State *L) {
    const int buffer_id = pdf_buffer_arg(L, 1);
    const char *query = luaL_checkstring(L, 2);
    const PdfTextHitList *matches = editor_pdf_find_matches(lua_env_editor(L), buffer_id, sv_from_cstr(query));
    if (!matches) {
        lua_pushnil(L);
        return 1;
    }
    const size_t shown = matches->len < EDITOR_HTML_FIND_RESULT_LIMIT ? matches->len : EDITOR_HTML_FIND_RESULT_LIMIT;
    lua_createtable(L, (int)shown, 0);
    for (size_t i = 0; i < shown; ++i) {
        const PdfTextHit *m = &matches->items[i];
        lua_createtable(L, 0, 4);
        lua_pushlstring(L, m->context.ptr ? m->context.ptr : "", m->context.len);
        lua_setfield(L, -2, "context");
        lua_pushinteger(L, m->context_hl_start + 1);
        lua_setfield(L, -2, "col_start");
        lua_pushinteger(L, m->context_hl_end + 1);
        lua_setfield(L, -2, "col_end");
        if (m->page + 1 > 0) {
            lua_pushinteger(L, m->page + 1);
            lua_setfield(L, -2, "page");
        }
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_pushinteger(L, (lua_Integer)matches->len);
    return 2;
}

// mep.pdf_preview_match(buffer_id, index): previews result `index` of the last mep.pdf_find, rendered, in the picker
// (on its page, the match marked); nil clears the preview.
int l_pdf_preview_match(lua_State *L) {
    const int buffer_id = pdf_buffer_arg(L, 1);
    const int index = pdf_match_index_arg(L, 2);
    editor_pdf_preview_match(lua_env_editor(L), buffer_id, index);
    return 0;
}

// mep.pdf_goto_match(buffer_id, index): jumps to result `index` of the last mep.pdf_find and highlights them all
// -- n/p in the pane then step through them, Esc clears them.
int l_pdf_goto_match(lua_State *L) {
    const int buffer_id = pdf_buffer_arg(L, 1);
    const int index = pdf_match_index_arg(L, 2);
    editor_pdf_goto_find_match(lua_env_editor(L), buffer_id, index);
    return 0;
}

// mep.pdf_fit_page([buffer_id]): fits the whole page in each pane showing
// the PDF (default: the current buffer), the `=` key's zoom -- at once, or
// for a pane not drawn yet, once it knows its size. The Run button uses it
// to show a freshly built slide deck a whole slide at a time.
/**
 * @brief Implements mep.pdf_fit_page([buffer_id]): fits the page to its pane(s) (ed_request_pdf_fit_page).
 * @param L Lua state; optional arg 1 is the buffer id.
 * @return 0.
 */
int l_pdf_fit_page(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    editor_pdf_request_fit_page(ed, lua_isnoneornil(L, 1) ? editor_current_buffer_id(ed) : (int)luaL_checkinteger(L, 1));
    return 0;
}

// mep.pdf_current_page(buffer_id) -> 1-indexed current page, or 0 if
// buffer_id isn't a PDF pane. Lets the Structure sidebar highlight the
// bookmark closest to the page currently on screen, the PDF-outline
// equivalent of mep_structure_current_index's cursor-row-based "current
// item" highlight for text buffers.
int l_pdf_current_page(lua_State *L) {
    int buffer_id = (int)luaL_checkinteger(L, 1);
    const PdfSession *sess = editor_pdf_any_session_for_buffer(lua_env_editor(L), buffer_id);
    lua_pushinteger(L, sess ? sess->page + 1 : 0);
    return 1;
}

// The focused pane's PDF session, or NULL.
static PdfSession *pdf_active_session(EditorState *ed) { return editor_pdf_find(ed, editor_active_pane_id(ed)); }

// mep.pdf_selection() -> {text=, page=, file=, source=} for the focused PDF
// pane's current selection (the keyboard `v` one, else a finished mouse
// drag), or nil when nothing is selected. `page` is 1-based, the number
// the pane's own page box counts by. The same text `y` copies and the
// same passage K/A quote to a model, so a user script can do its own
// thing with a selection without re-deriving any of it.
int l_pdf_selection(lua_State *L) {
    EditorState *ed = lua_env_editor(L);
    // Mutable because the highlight fallback below hit-tests annotations
    // (editor_pdf_active_annot_target).
    PdfSession *sess = pdf_active_session(ed);
    if (!sess) return luaL_error(L, "not a PDF pane");
    // Deliberately editor_pdf_ask_passage, not the selection text: the
    // `K`/`A`/`C` keys resolve their passage through it, and the
    // :MepPdfAsk/Discuss/Claude commands reach it through here -- the two
    // surfaces answering "which passage?" differently is exactly the
    // confusion this feature has already caused once.
    Str text = STR_INIT;
    Str source = STR_INIT;
    int page = -1;
    if (!editor_pdf_ask_passage(sess, &text, &page, &source)) {
        str_free(&text);
        str_free(&source);
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushlstring(L, text.ptr ? text.ptr : "", text.len);
    lua_setfield(L, -2, "text");
    lua_pushinteger(L, page + 1);
    lua_setfield(L, -2, "page");
    // Which of the three sources the passage came from ("selection", "the
    // highlight here", "the newest highlight on this page") -- so a script,
    // or a transcript, can say what was actually asked about.
    lua_pushlstring(L, source.ptr ? source.ptr : "", source.len);
    lua_setfield(L, -2, "source");
    str_free(&text);
    str_free(&source);
    Str file = STR_INIT;
    editor_buffer_filename_for_lua(ed, sess->buffer_id, &file);
    lua_pushstring(L, str_cstr(&file));
    str_free(&file);
    lua_setfield(L, -2, "file");
    return 1;
}

// mep.pdf_caret() -> {page=, row=, col=, rows=, left=, top=, right=,
// bottom=, screen_top=, screen_bottom=, viewport_h=, text=} for the
// focused PDF pane's annotate-mode caret, or nil when there is none.
// `page`, `row` and `col` are 1-based; left..bottom are the glyph's box
// in PDF points (y up); screen_top/screen_bottom are pixels below the
// viewport's top edge, so the caret is in view when both lie within
// [0, viewport_h].
int l_pdf_caret(lua_State *L) {
    PdfCaretReport r = PDF_CARET_REPORT_INIT;
    if (!editor_pdf_caret_state(lua_env_editor(L), &r)) {
        str_free(&r.text);
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    const struct {
        const char *k;
        int v;
    } ints[] = {{"page", r.page + 1}, {"row", r.row + 1}, {"col", r.col + 1}, {"rows", r.rows}};
    for (size_t i = 0; i < sizeof ints / sizeof ints[0]; ++i) {
        lua_pushinteger(L, ints[i].v);
        lua_setfield(L, -2, ints[i].k);
    }
    const struct {
        const char *k;
        double v;
    } nums[] = {{"left", r.left},           {"top", r.top},
                {"right", r.right},         {"bottom", r.bottom},
                {"screen_top", r.screen_top}, {"screen_bottom", r.screen_bottom}};
    for (size_t i = 0; i < sizeof nums / sizeof nums[0]; ++i) {
        lua_pushnumber(L, nums[i].v);
        lua_setfield(L, -2, nums[i].k);
    }
    lua_pushinteger(L, r.viewport_h);
    lua_setfield(L, -2, "viewport_h");
    lua_pushlstring(L, r.text.ptr ? r.text.ptr : "", r.text.len);
    lua_setfield(L, -2, "text");
    str_free(&r.text);
    return 1;
}

// mep.pdf_caret_keys(keys) -> n: types each character of `keys` as an
// annotate-mode caret key (h/l/j/k/w/b/e/0/$, g for gg, G, v) on the
// focused PDF pane, as the keyboard would; returns how many applied.
int l_pdf_caret_keys(lua_State *L) {
    size_t len = 0;
    const char *keys = luaL_checklstring(L, 1, &len);
    EditorState *ed = lua_env_editor(L);
    int applied = 0;
    for (size_t i = 0; i < len; ++i)
        if (editor_pdf_caret_key(ed, (unsigned char)keys[i])) ++applied;
    lua_pushinteger(L, applied);
    return 1;
}

// mep.pdf_yank(): copies the focused PDF pane's selection to the unnamed
// register and the system clipboard -- what `y` does in annotate mode.
int l_pdf_yank(lua_State *L) {
    if (!editor_pdf_yank_current_selection(lua_env_editor(L))) return luaL_error(L, "not a PDF pane");
    return 0;
}

// The focused pane's session with a document, or a Lua error.
static PdfSession *pdf_require_doc(lua_State *L) {
    PdfSession *sess = pdf_active_session(lua_env_editor(L));
    if (!sess || !sess->doc) luaL_error(L, "not a PDF pane");
    return sess;
}

// mep.pdf_page_text([n]) -> the text of page `n` (1-based; the focused
// pane's current page when omitted) in visual reading order. What a
// short quoted passage's surrounding context is taken from.
int l_pdf_page_text(lua_State *L) {
    PdfSession *sess = pdf_require_doc(L);
    const int page = lua_isnoneornil(L, 1) ? sess->page : (int)luaL_checkinteger(L, 1) - 1;
    Str text = STR_INIT;
    pdf_file_page_text(sess->doc->file, page, &text);
    lua_pushlstring(L, text.ptr ? text.ptr : "", text.len);
    str_free(&text);
    return 1;
}

// mep.pdf_page_text_quality([page]) -> degenerate, chars, distinct, digits
//
// Whether a page's extracted text is actually text, plus the numbers
// behind the verdict. See text_quality.h: some PDFs map their glyphs to
// arbitrary letters, so a page comes back as "D D C D DD D" with
// nothing technically missing -- and a prompt quoting that is worse
// than useless. The ask route uses this to decide whether to send the
// page's words or the page itself as a picture.
int l_pdf_page_text_quality(lua_State *L) {
    PdfSession *sess = pdf_require_doc(L);
    const int page = lua_isnoneornil(L, 1) ? sess->page : (int)luaL_checkinteger(L, 1) - 1;
    if (page < 0 || page >= pdf_file_page_count(sess->doc->file)) return luaL_error(L, "no such page");
    Str text = STR_INIT;
    pdf_file_page_text(sess->doc->file, page, &text);
    const TextQuality q = text_quality_measure(sv_make(text.ptr ? text.ptr : "", text.len));
    str_free(&text);
    lua_pushboolean(L, text_quality_degenerate(&q) ? 1 : 0);
    lua_pushinteger(L, (lua_Integer)q.chars);
    lua_pushinteger(L, (lua_Integer)q.distinct);
    lua_pushinteger(L, (lua_Integer)q.digits);
    return 4;
}

static double pdf_clampd(double v, double lo, double hi) { return v < lo ? lo : (hi < v ? hi : v); }
static int pdf_clampi(int v, int lo, int hi) { return v < lo ? lo : (hi < v ? hi : v); }

// mep.pdf_page_png([page], [scale], [x0, y0, x1, y1]) -> one page rendered to a base64 PNG, with its pixel width and height
//
// Ready to go into a model request as an image block.
//
// This is the answer for a page whose text cannot be extracted at all.
// A scanned book is a stencil image with no glyphs in it, so there is
// nothing to select and nothing for PageText to return -- and a PDF
// whose fonts are Type 3 bitmaps, or whose images are JPEG 2000 (which
// mep does not decode), is in the same position. Asking a model about
// such a page used to send it a prompt quoting an empty passage. Sending
// the picture instead is the only thing that can work.
//
// Returns nil plus a reason when the page rendered blank -- which is
// what an unsupported image format (JPEG 2000) produces, and sending a
// blank rectangle for a model to describe is worse than saying so.
//
// `page` is 1-based (as everywhere in the Lua API); default is the page
// on screen. `scale` is px per point, default 2.0 -- the viewer's own
// baseline, and enough for a model to read body text. The optional rect
// is in the page's own POINT space (y-up, origin bottom-left, the same
// space mep.pdf_selection's geometry uses), and crops the result; with
// no rect the whole page is sent.
int l_pdf_page_png(lua_State *L) {
    PdfSession *sess = pdf_require_doc(L);
    PdfFile *file = sess->doc->file;
    const int page = lua_isnoneornil(L, 1) ? sess->page : (int)luaL_checkinteger(L, 1) - 1;
    if (page < 0 || page >= pdf_file_page_count(file)) return luaL_error(L, "no such page");
    double scale = lua_isnoneornil(L, 2) ? 2.0 : luaL_checknumber(L, 2);
    // Clamped rather than rejected: a caller asking for an absurd scale
    // wants the biggest sensible image, not an error, and the renderer
    // reduces the scale itself past 8192px either way.
    scale = pdf_clampd(scale, 0.1, 8.0);

    int w = 0, h = 0;
    if (!pdf_file_render_size(file, page, (float)scale, &w, &h)) return luaL_error(L, "could not render page");
    const size_t bytes = (size_t)w * (size_t)h * 4;
    unsigned char *rgba = (unsigned char *)malloc(bytes ? bytes : 1);
    memset(rgba, 255, bytes);
    PdfCanvas canvas = {w, h, rgba};
    if (!pdf_file_render_page_into(file, page, (float)scale, &canvas, NULL) || w <= 0 || h <= 0) {
        free(rgba);
        return luaL_error(L, "could not render page");
    }

    // Optional crop, point space -> this raster's pixels. Rendering the
    // whole page and cropping (rather than rendering just the region)
    // keeps this on the renderer's one well-tested path, and the page is
    // being rendered for the viewer anyway.
    int cx0 = 0, cy0 = 0, cw = w, ch = h;
    if (!lua_isnoneornil(L, 3)) {
        // The pixels are C memory: a bad coordinate frees them before
        // luaL_checknumber raises its own error.
        for (int arg = 3; arg <= 6; ++arg) {
            if (!lua_isnumber(L, arg)) {
                free(rgba);
                (void)luaL_checknumber(L, arg);
            }
        }
        const double px0 = luaL_checknumber(L, 3), py0 = luaL_checknumber(L, 4);
        const double px1 = luaL_checknumber(L, 5), py1 = luaL_checknumber(L, 6);
        const double page_h = pdf_file_page_height_pt(file, page);
        // Point space is y-up; the raster is y-down.
        const double left = px0 < px1 ? px0 : px1, right = px0 < px1 ? px1 : px0;
        const double top_pt = py0 < py1 ? py1 : py0, bot_pt = py0 < py1 ? py0 : py1;
        cx0 = (int)floor(left * scale);
        cy0 = (int)floor((page_h - top_pt) * scale);
        int cx1 = (int)ceil(right * scale);
        int cy1 = (int)ceil((page_h - bot_pt) * scale);
        // A little margin, so a tight selection box does not clip the
        // glyphs' own ink, and so a model sees a word's context.
        const int pad = (int)(8.0 * scale);
        cx0 = pdf_clampi(cx0 - pad, 0, w - 1);
        cy0 = pdf_clampi(cy0 - pad, 0, h - 1);
        cx1 = pdf_clampi(cx1 + pad, cx0 + 1, w);
        cy1 = pdf_clampi(cy1 + pad, cy0 + 1, h);
        cw = cx1 - cx0;
        ch = cy1 - cy0;
    }

    const unsigned char *pixels = rgba;
    unsigned char *cropped = NULL;
    if (cx0 != 0 || cy0 != 0 || cw != w || ch != h) {
        cropped = (unsigned char *)malloc((size_t)cw * (size_t)ch * 4);
        for (int y = 0; y < ch; ++y)
            memcpy(&cropped[(size_t)y * (size_t)cw * 4], &rgba[((size_t)(y + cy0) * (size_t)w + (size_t)cx0) * 4],
                   (size_t)cw * 4);
        pixels = cropped;
    }

    // A page that rendered to nothing must not be sent. mep refuses some
    // image formats outright (JPEG 2000), and a scanned book in one of
    // them renders as blank white paper with no warning anywhere -- so
    // the picture would be a blank rectangle and the model would
    // faithfully describe an empty page. Better to say the page cannot
    // be read. A genuinely blank page lands here too, which is also the
    // right answer: there is nothing to ask about.
    bool uniform = true;
    if (cw > 0 && ch > 0) {
        const unsigned char *first = pixels;
        for (int y = 0; y < ch && uniform; ++y) {
            const unsigned char *row = pixels + (size_t)y * (size_t)cw * 4;
            for (int x = 0; x < cw; ++x) {
                const unsigned char *q = row + (size_t)x * 4;
                if (q[0] != first[0] || q[1] != first[1] || q[2] != first[2]) {
                    uniform = false;
                    break;
                }
            }
        }
    }
    if (uniform) {
        free(cropped);
        free(rgba);
        lua_pushnil(L);
        lua_pushstring(L, "the page rendered blank (an unsupported image format, or an empty page)");
        return 2;
    }

    Str png = STR_INIT;
    png_encode(cw, ch, 4, pixels, cw * 4, &png);
    free(cropped);
    free(rgba);
    if (png.len == 0) {
        str_free(&png);
        return luaL_error(L, "could not encode PNG");
    }
    Str b64 = STR_INIT;
    base64_encode(&b64, (const unsigned char *)png.ptr, png.len);
    str_free(&png);
    lua_pushlstring(L, b64.ptr ? b64.ptr : "", b64.len);
    str_free(&b64);
    lua_pushinteger(L, cw);
    lua_pushinteger(L, ch);
    return 3;
}
