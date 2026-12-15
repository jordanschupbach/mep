// Pure-C core: src/editor_git.cpp translated (plans/PURE_C_SPRINT_PLAN.md S3,
// plans/pure_c_translation_brief.md).

#include "editor.h"

#include "editor_git.h"

BufferCore *editor_git_buffer(EditorState *editor, int id) {
    if (id < 0 || id >= ed_buffer_count_for_lua(editor)) return NULL;
    return (BufferCore *)ed_get_buffer(editor, id);
}

bool editor_git_text_buffer(const EditorState *editor, int id) {
    return ed_buffer_has_file_text((EditorState *)editor, id);
}

int editor_git_current_buffer(const EditorState *editor) { return ed_current_buffer_id((EditorState *)editor); }

int editor_git_current_row(const EditorState *editor) {
    int row = 0, col = 0;
    ed_get_cursor_for_lua((EditorState *)editor, &row, &col);
    return row + 1;
}

int editor_git_namespace(EditorState *editor) { return ed_create_namespace(editor, SV_LIT("git")); }

void editor_git_replace_lines(EditorState *editor, int first, int end, const StrList *lines) {
    ed_replace_lines_for_lua(editor, first, end, lines);
}

void ed_git_gutter_refresh(EditorState *e, StrView base) { ed_git_gutter_refresh_buffer(e, ed_current_buffer_id(e), base); }

void ed_git_gutter_refresh_buffer(EditorState *e, int buffer_id, StrView base) {
    editor_git_gutter_refresh(e, buffer_id, editor_git_namespace(e), base);
}

void ed_git_gutter_tick(EditorState *e, StrView base, bool line_hl) {
    editor_git_gutter_tick(e, ed_current_buffer_id(e), base, line_hl);
}

void ed_git_gutter_invalidate(EditorState *e) { editor_git_gutter_invalidate(e, -1); }

void ed_git_gutter_clear(EditorState *e) { editor_git_gutter_clear(e, editor_git_namespace(e)); }

Str ed_git_gutter_summary(EditorState *e) { return editor_git_gutter_summary(e, ed_current_buffer_id(e)); }

int ed_git_next_hunk_row(EditorState *e) {
    return editor_git_gutter_jump(e, ed_current_buffer_id(e), editor_git_current_row(e), true);
}

int ed_git_prev_hunk_row(EditorState *e) {
    return editor_git_gutter_jump(e, ed_current_buffer_id(e), editor_git_current_row(e), false);
}

bool ed_git_preview_hunk_text(EditorState *e, Str *text) {
    Str preview = STR_INIT;
    bool found = editor_git_gutter_preview(e, ed_current_buffer_id(e), editor_git_current_row(e), &preview);
    str_clear(text);
    str_append(text, str_view(&preview));
    str_free(&preview);
    return found;
}

void ed_git_reset_hunk(EditorState *e, StrView base) {
    editor_git_gutter_reset(e, ed_current_buffer_id(e), editor_git_current_row(e), base);
}

void ed_git_stage_hunk(EditorState *e) { editor_git_stage_hunk(e, ed_current_buffer_id(e), editor_git_current_row(e)); }
