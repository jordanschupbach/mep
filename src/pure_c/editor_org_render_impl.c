#include "editor.h"
#include "editor_org_render.h"
#include "gfx/platform.h"

void ed_set_org_image_row(EditorState *e, int row, StrView path) {
    editor_org_set_image_row(ed_buf(e), row, path);
}

void ed_set_org_image_row_size(EditorState *e, int buffer_id, int row, int px_w, int px_h) {
    if (buffer_id < 0 || (size_t)buffer_id >= e->buffers_.len) return;
    editor_org_set_image_row_size(ed_buffer_at(e, (size_t)buffer_id), row, px_w, px_h);
}

void ed_clear_org_image_rows(EditorState *e) { editor_org_clear_image_rows(ed_buf(e)); }

InlineVideo *ed_inline_video_for(EditorState *e, StrView path) { return editor_inline_video_for(e, path); }

void ed_inline_video_toggle(EditorState *e, InlineVideo *v) {
    (void)e;
    editor_inline_video_toggle(v, gfx_get_time());
}

void ed_inline_video_seek(EditorState *e, InlineVideo *v, double sec) {
    (void)e;
    editor_inline_video_seek(v, sec, gfx_get_time());
}

void ed_inline_videos_tick(EditorState *e) { editor_inline_video_tick(e, gfx_get_time()); }

void ed_inline_video_invalidate(EditorState *e, StrView path) { editor_inline_video_remove(e, path); }

bool ed_mepml_video_toggle_at_cursor(EditorState *e) {
    return editor_org_video_toggle_at(e, ed_buf(e), ed_cur_pane(e)->cursor.row, gfx_get_time());
}

void ed_mepml_video_reveal_tick(EditorState *e) {
    const Pane *pane = ed_cur_pane(e);
    for (size_t i = 0; i < e->buffers_.len; ++i) {
        BufferCore *buf = ed_buffer_at(e, i);
        if (buf->deleted) continue;
        int cursor = (int)i == pane->buffer_id ? pane->cursor.row : -1;
        editor_org_video_reveal(e, buf, cursor, gfx_get_time());
    }
}

void ed_set_org_video_row(EditorState *e, int row, StrView path, int reveal_first, int reveal_last) {
    editor_org_set_video_row(e, ed_buf(e), row, path, reveal_first, reveal_last);
}

const OrgLatexRender *ed_org_latex_render_for_row(EditorState *e, const BufferCore *buf, int row, int cursor_row,
                                                  bool pane_plain) {
    return editor_org_latex_render_for_row(e, buf, buf->mepml_view, row, cursor_row, pane_plain);
}

int ed_latex_inline_draw_cols(EditorState *e, StrView path) {
    return editor_org_latex_inline_draw_cols(e, path);
}

void ed_add_org_latex_inline_span(EditorState *e, int row, int col_start, int col_end, StrView path, int first_row,
                                  int last_row, size_t identity) {
    editor_org_add_latex_inline_span(e, ed_buf(e), row, col_start, col_end, path, first_row, last_row, identity,
                                     e->org_table_wrap_math_rows_.items, e->org_table_wrap_math_rows_.len);
}

bool ed_org_latex_inline_revealed(EditorState *e, const BufferCore *buf, const OrgLatexInlineSpan *span, int row,
                                   int cursor_row) {
    return editor_org_latex_inline_revealed(e, buf->mepml_view, span, row, cursor_row);
}

void ed_clear_org_latex_inline_spans(EditorState *e) {
    BufferCore *buf = ed_buf(e);
    editor_org_clear_latex_inline_spans(e, buf, ed_cur_pane(e)->cursor.row, intmap_len(&buf->org_table_wrap_rows) != 0);
}
