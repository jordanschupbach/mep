// Pure-C core: src/editor_activity.cpp translated (plans/PURE_C_SPRINT_PLAN.md S3,
// plans/pure_c_translation_brief.md).

#include "editor.h"

#include "editor_activity.h"

static bool activity_lines_equal(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++)
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    return true;
}

bool ed_write_lines_for_path(EditorState *e, StrView path, const StrList *updated) {
    int buffer_id = ed_find_open_buffer_for_path(e, path);
    if (buffer_id >= 0) {
        BufferCore *buf = ed_buffer_at(e, (size_t)buffer_id);
        StrList next = STRLIST_INIT;
        ed_strlist_copy(&next, updated);
        if (next.len == 0) strlist_push(&next, SV_LIT(""));  // a buffer's "empty file" is one empty line
        if (activity_lines_equal(&next, &buf->lines)) {
            strlist_free(&next);
            return true;
        }
        const bool had_pending_edits = buf->modified;
        ed_replace_lines_at(e, buffer_id, 0, (int)buf->lines.len, &next);
        strlist_free(&next);
        if (ed_cur_pane(e)->buffer_id == buffer_id) ed_clamp_cursor(e);
        if (!had_pending_edits) {
            // (C++ passed buf.filename by reference; copy it, as SaveBuffer
            // may rename the buffer.)
            Str filename = str_from(str_view(&buf->filename));
            ed_save_buffer(e, buffer_id, str_view(&filename), false);
            str_free(&filename);
        }
        return true;
    }
    StrView *lines = updated->len ? (StrView *)malloc(updated->len * sizeof *lines) : NULL;
    for (size_t i = 0; i < updated->len; i++) lines[i] = str_view(&updated->items[i]);
    Str path_c = str_from(path);
    const bool ok = editor_activity_write_lines(str_cstr(&path_c), lines, updated->len);
    str_free(&path_c);
    free(lines);
    return ok;
}

bool editor_activity_read_path(const EditorState *editor, const char *path, StrList *out) {
    StrList lines = STRLIST_INIT;
    if (!ed_read_lines_for_path((EditorState *)editor, sv_from_cstr(path), 0, &lines)) {
        strlist_free(&lines);
        return false;
    }
    *out = lines;
    return true;
}

bool editor_activity_write_path(EditorState *editor, const char *path, const StrList *lines) {
    return ed_write_lines_for_path(editor, sv_from_cstr(path), lines);
}
