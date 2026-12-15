// Include blocks and their files (editor_mepml.h, "Include blocks"): a
// code block with `include=path` holds the file's lines between its fences
// in the editor; they go back to the file when the document is saved, and
// the document's own file carries only the option.

#include "editor_mepml.h"

#include <stdlib.h>
#include <string.h>

#include "base/array.h"
#include "base/fs.h"
#include "base/mem.h"
#include "editor_buffer_core.h"
#include "editor_state.h"

// --- Small helpers -----------------------------------------------------------------

static StrView *editor_mepml_inc_views(const StrList *lines) {
    StrView *v = xmalloc(xmul(lines->len ? lines->len : 1, sizeof *v));
    for (size_t i = 0; i < lines->len; i++) v[i] = str_view(&lines->items[i]);
    return v;
}

static bool editor_mepml_inc_lines_equal(const StrList *a, const StrList *b) {
    if (a->len != b->len) return false;
    for (size_t i = 0; i < a->len; i++)
        if (!sv_eq(str_view(&a->items[i]), str_view(&b->items[i]))) return false;
    return true;
}

static void editor_mepml_inc_lines_assign(StrList *dst, const StrList *src) {
    StrList fresh = STRLIST_INIT;
    for (size_t i = 0; i < src->len; i++) strlist_push(&fresh, str_view(&src->items[i]));
    strlist_free(dst);
    *dst = fresh;
}

// `code` split at each '\n' (always at least one line: "" is one empty line).
static void editor_mepml_inc_split_code(StrView code, StrList *out) {
    size_t from = 0;
    for (;;) {
        const char *nl = from < code.len ? memchr(code.ptr + from, '\n', code.len - from) : NULL;
        if (!nl) {
            strlist_push(out, sv_make(code.ptr + from, code.len - from));
            break;
        }
        const size_t at = (size_t)(nl - code.ptr);
        strlist_push(out, sv_make(code.ptr + from, at - from));
        from = at + 1;
    }
}

// Whether every line holds nothing but spaces and tabs (none at all: true).
static bool editor_mepml_inc_blank(const StrList *lines) {
    for (size_t i = 0; i < lines->len; i++) {
        const StrView l = str_view(&lines->items[i]);
        for (size_t k = 0; k < l.len; k++)
            if (l.ptr[k] != ' ' && l.ptr[k] != '\t') return false;
    }
    return true;
}

static bool editor_mepml_inc_is_include(const MepmlBlock *b) {
    return b->kind == MEPML_BLOCK_CODE && b->origin.len == 0 && b->include.len != 0;
}

static int editor_mepml_inc_bytes_cmp(StrView a, StrView b) {
    const size_t n = a.len < b.len ? a.len : b.len;
    const int c = n ? memcmp(a.ptr, b.ptr, n) : 0;
    if (c) return c;
    return a.len < b.len ? -1 : a.len > b.len ? 1 : 0;
}

static size_t editor_mepml_inc_synced_find(const MepmlSynced *s, StrView key, bool *found) {
    size_t lo = 0, hi = s->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (editor_mepml_inc_bytes_cmp(str_view(&s->items[mid].key), key) < 0) lo = mid + 1;
        else hi = mid;
    }
    *found = lo < s->len && sv_eq(str_view(&s->items[lo].key), key);
    return lo;
}

const StrList *editor_mepml_synced_get(const MepmlSynced *s, StrView key) {
    bool found = false;
    const size_t at = editor_mepml_inc_synced_find(s, key, &found);
    return found ? &s->items[at].lines : NULL;
}

void editor_mepml_synced_set(MepmlSynced *s, StrView key, const StrList *lines) {
    bool found = false;
    const size_t at = editor_mepml_inc_synced_find(s, key, &found);
    if (found) {
        editor_mepml_inc_lines_assign(&s->items[at].lines, lines);
        return;
    }
    MepmlSyncedFile f;
    f.key = str_from(key);
    f.lines = (StrList)STRLIST_INIT;
    editor_mepml_inc_lines_assign(&f.lines, lines);
    array_insert(s, at, f);
}

void editor_mepml_synced_copy(MepmlSynced *dst, const MepmlSynced *src) {
    MepmlSynced fresh = {NULL, 0, 0};
    for (size_t i = 0; i < src->len; i++) {
        MepmlSyncedFile f;
        f.key = str_from(str_view(&src->items[i].key));
        f.lines = (StrList)STRLIST_INIT;
        editor_mepml_inc_lines_assign(&f.lines, &src->items[i].lines);
        array_push(&fresh, f);
    }
    mepml_synced_free(dst);
    *dst = fresh;
}

// --- Parsing a buffer ----------------------------------------------------------------

void editor_mepml_parse_lines(StrView filename, const StrList *lines, MepmlDocument *out) {
    StrView *v = editor_mepml_inc_views(lines);
    mepml_document_free(out);
    mepml_document_init(out);
    mepml_parse(v, lines->len, false, out);
    if (mepml_uses_files(out)) {
        Str file = STR_INIT;
        editor_mepml_absolute_file(filename, &file);
        const MepmlReader reader = {editor_mepml_read_file_lines, NULL};
        mepml_document_free(out);
        mepml_document_init(out);
        mepml_parse_with_imports(str_view(&file), v, lines->len, &reader, out);
        str_free(&file);
    }
    free(v);
}

// --- The pure steps (each mirrors one stage of the C++ it replaced) ------------------

void editor_mepml_apply_line_edits(StrList *lines, const MepmlLineEdits *edits) {
    for (size_t i = 0; i < edits->len; i++) {
        const MepmlLineEdit *e = &edits->items[i];
        const int n = (int)lines->len;
        const int row = e->row < 0 ? 0 : e->row > n ? n : e->row;
        int row_end = e->row_end > n ? n : e->row_end;
        if (row_end < row) row_end = row;
        StrList repl = STRLIST_INIT;
        for (size_t k = 0; k < e->lines.len; k++) strlist_push(&repl, str_view(&e->lines.items[k]));
        editor_buffer_lines_splice(lines, (size_t)row, (size_t)(row_end - row), &repl);
    }
}

void editor_mepml_lines_for_disk_of(const MepmlDocument *doc, const StrList *lines, EditorMepmlLineViews *out) {
    out->len = 0;
    StrView *v = editor_mepml_inc_views(lines);
    typedef struct {
        int row, row_end;
    } Skip;
    ARRAY(Skip) skip = ARRAY_INIT;
    for (size_t i = 0; i < doc->blocks.len; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (!editor_mepml_inc_is_include(b)) continue;
        StrList own = STRLIST_INIT, file = STRLIST_INIT;
        mepml_include_own_lines(b, v, lines->len, &own);
        editor_mepml_inc_split_code(str_view(&b->include_code), &file);
        if (own.len && editor_mepml_inc_lines_equal(&own, &file)) {
            // (A later block at the same row replaces the earlier: std::map's operator[].)
            bool replaced = false;
            for (size_t k = 0; k < skip.len && !replaced; k++)
                if (skip.items[k].row == b->code_line_start) {
                    skip.items[k].row_end = b->code_line_end + 1;
                    replaced = true;
                }
            if (!replaced) {
                const Skip s = {b->code_line_start, b->code_line_end + 1};
                array_push(&skip, s);
            }
        }
        strlist_free(&own);
        strlist_free(&file);
    }
    free(v);
    array_reserve(out, lines->len);
    for (int r = 0; r < (int)lines->len;) {
        int to = r;
        for (size_t k = 0; k < skip.len; k++)
            if (skip.items[k].row == r) to = skip.items[k].row_end;
        if (to > r) {
            r = to;
            continue;
        }
        array_push(out, str_view(&lines->items[r]));
        ++r;
    }
    array_free(&skip);
}

void editor_mepml_include_plan_free(EditorMepmlIncludePlan *p) {
    array_free(&p->refresh);
    for (size_t i = 0; i < p->files.len; i++) {
        EditorMepmlIncludeFile *f = &p->files.items[i];
        str_free(&f->path);
        for (size_t k = 0; k < f->puts.len; k++) strlist_free(&f->puts.items[k].code);
        array_free(&f->puts);
    }
    array_free(&p->files);
}

static void editor_mepml_inc_note(StrList *notes, StrView a, const char *b) {
    if (!notes) return;
    Str m = STR_INIT;
    str_append(&m, a);
    str_append_cstr(&m, b);
    strlist_push(notes, str_view(&m));
    str_free(&m);
}

void editor_mepml_include_plan(const MepmlDocument *doc, const StrList *lines, MepmlSynced *synced, StrList *notes,
                               EditorMepmlIncludePlan *out) {
    StrView *v = editor_mepml_inc_views(lines);
    for (size_t i = 0; i < doc->blocks.len; i++) {
        const MepmlBlock *b = &doc->blocks.items[i];
        if (!editor_mepml_inc_is_include(b)) continue;
        StrList own = STRLIST_INIT;
        mepml_include_own_lines(b, v, lines->len, &own);
        if (editor_mepml_inc_blank(&own)) {  // nothing between the fences yet: the file's lines fill them next
            strlist_free(&own);
            continue;
        }
        StrList file = STRLIST_INIT;
        editor_mepml_inc_split_code(str_view(&b->include_code), &file);
        Str key = STR_INIT;
        mepml_include_key_at(doc, i, &key);
        MepmlIncludeSpec spec = {STR_INIT, STR_INIT, STR_INIT, false};
        mepml_include_of(b, &spec);
        const StrView shown = str_view(&spec.path);
        if (editor_mepml_inc_lines_equal(&own, &file)) {
            editor_mepml_synced_set(synced, str_view(&key), &own);
        } else {
            const StrList *was = editor_mepml_synced_get(synced, str_view(&key));
            if (was && !editor_mepml_inc_lines_equal(was, &file)) {
                if (editor_mepml_inc_lines_equal(was, &own)) {
                    array_push(&out->refresh, i);
                    editor_mepml_inc_note(notes, sv_from_cstr("block updated from "), "");
                    if (notes) str_append(&notes->items[notes->len - 1], shown);
                } else {
                    editor_mepml_inc_note(notes, shown,
                                          " changed on disk since the block was edited: not written (the block keeps its "
                                          "lines; :e! takes the file's)");
                }
            } else {
                // Grouped by file, in path order (bytewise, as std::map).
                const StrView path = str_view(&b->include);
                size_t at = 0;
                while (at < out->files.len && editor_mepml_inc_bytes_cmp(str_view(&out->files.items[at].path), path) < 0) at++;
                if (at == out->files.len || !sv_eq(str_view(&out->files.items[at].path), path)) {
                    EditorMepmlIncludeFile f;
                    memset(&f, 0, sizeof f);
                    f.path = str_from(path);
                    array_insert(&out->files, at, f);
                }
                EditorMepmlIncludePut put = {i, STRLIST_INIT};
                put.code = own;
                own = (StrList)STRLIST_INIT;
                array_push(&out->files.items[at].puts, put);
            }
        }
        mepml_include_spec_free(&spec);
        str_free(&key);
        strlist_free(&file);
        strlist_free(&own);
    }
    free(v);
}

void editor_mepml_include_write_puts(const MepmlDocument *doc, EditorMepmlIncludeFile *f, StrList *file_lines,
                                     StrList *notes, EditorMepmlBlockIndices *written) {
    MepmlIncludeSpec spec = {STR_INIT, STR_INIT, STR_INIT, false};
    if (f->puts.len) mepml_include_of(&doc->blocks.items[f->puts.items[0].block], &spec);
    // From the bottom of the file up (a stable insertion sort: std::sort's
    // order for the short lists it sorts by insertion), so each block's
    // lines are still where the parse found them.
    for (size_t i = 1; i < f->puts.len; i++) {
        EditorMepmlIncludePut p = f->puts.items[i];
        const int key = doc->blocks.items[p.block].include_first;
        size_t j = i;
        while (j > 0 && doc->blocks.items[f->puts.items[j - 1].block].include_first < key) {
            f->puts.items[j] = f->puts.items[j - 1];
            j--;
        }
        f->puts.items[j] = p;
    }
    int limit = 0x7fffffff;
    for (size_t i = 0; i < f->puts.len; i++) {
        const EditorMepmlIncludePut *put = &f->puts.items[i];
        const MepmlBlock *b = &doc->blocks.items[put->block];
        if (b->include_last >= limit) {
            editor_mepml_inc_note(notes, sv_from_cstr("two blocks hold the same lines of "), "");
            if (notes) {
                str_append(&notes->items[notes->len - 1], str_view(&spec.path));
                str_append_cstr(&notes->items[notes->len - 1], "; only one was written");
            }
            continue;
        }
        StrView *code = editor_mepml_inc_views(&put->code);
        mepml_include_write_back(b, code, put->code.len, file_lines);
        free(code);
        limit = b->include_first;
        array_push(written, put->block);
    }
    mepml_include_spec_free(&spec);
}

// --- The editor's side --------------------------------------------------------------

bool editor_mepml_fill_includes(EditorState *editor, BufferCore *buf, StrView path) {
    (void)editor;
    if (!editor_mepml_host_filetype_is_mepml(path)) return false;
    StrView *v = editor_mepml_inc_views(&buf->lines);
    MepmlDocument doc;
    mepml_document_init(&doc);
    mepml_parse(v, buf->lines.len, false, &doc);
    if (!mepml_uses_files(&doc)) {
        mepml_document_free(&doc);
        free(v);
        return false;
    }
    Str file = STR_INIT;
    editor_mepml_absolute_file(path, &file);
    const MepmlReader reader = {editor_mepml_read_file_lines, NULL};
    mepml_document_free(&doc);
    mepml_document_init(&doc);
    mepml_parse_with_imports(str_view(&file), v, buf->lines.len, &reader, &doc);
    mepml_synced_free(&buf->mepml_include_synced);
    StrList notes = STRLIST_INIT;
    MepmlLineEdits edits = {NULL, 0, 0};
    mepml_include_sync_edits(&doc, v, buf->lines.len, &buf->mepml_include_synced, &notes, &edits);
    free(v);
    editor_mepml_apply_line_edits(&buf->lines, &edits);
    const bool changed = edits.len != 0;
    mepml_line_edits_free(&edits);
    strlist_free(&notes);
    str_free(&file);
    mepml_document_free(&doc);
    return changed;
}

static void editor_mepml_inc_shift_panes(SplitNode *node, int buffer_id, int row_end, int delta, const BufferCore *buf) {
    if (!node) return;
    if (node->dir != SPLIT_LEAF) {
        for (size_t i = 0; i < node->children.len; i++)
            editor_mepml_inc_shift_panes(node->children.items[i], buffer_id, row_end, delta, buf);
        return;
    }
    Pane *pane = &node->pane;
    if (pane->buffer_id != buffer_id) return;
    if (pane->cursor.row >= row_end) pane->cursor.row += delta;
    // ClampPositionInBuffer.
    const int n = (int)buf->lines.len;
    int row = pane->cursor.row < n - 1 ? pane->cursor.row : n - 1;
    if (row < 0) row = 0;
    const int len = n ? (int)buf->lines.items[row].len : 0;
    int col = pane->cursor.col < len ? pane->cursor.col : len;
    if (col < 0) col = 0;
    pane->cursor.row = row;
    pane->cursor.col = col;
}

void editor_mepml_replace_rows(EditorState *editor, int buffer_id, int row, int row_end, const StrList *lines) {
    editor_mepml_host_replace_lines(editor, buffer_id, row, row_end, lines);
    const int delta = (int)lines->len - (row_end - row);
    if (delta == 0) return;
    const BufferCore *buf = editor_mepml_host_buffer_at(editor, buffer_id);
    if (!buf) return;
    for (size_t p = 0; p < editor->projects_.len; p++) {
        Project *project = &editor->projects_.items[p];
        for (size_t w = 0; w < project->workspaces.len; w++) {
            Workspace *ws = &project->workspaces.items[w];
            for (size_t t = 0; t < ws->tabs.len; t++)
                editor_mepml_inc_shift_panes(ws->tabs.items[t].root, buffer_id, row_end, delta, buf);
        }
    }
    int cur_buffer = -1, cur_row = 0;
    editor_mepml_host_pane_cursor(editor, &cur_buffer, &cur_row);
    if (cur_buffer == buffer_id) editor_mepml_host_clamp_cursor(editor);
}

bool editor_mepml_sync_includes_in(EditorState *editor, int buffer_id) {
    BufferCore *buf = editor_mepml_host_buffer_at(editor, buffer_id);
    if (!buf || buf->deleted || buf->filename.len == 0 || buf->mepml_present_view ||
        !editor_mepml_host_filetype_is_mepml(str_view(&buf->filename)))
        return false;
    MepmlDocument doc;
    mepml_document_init(&doc);
    editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
    StrList notes = STRLIST_INIT;
    MepmlLineEdits edits = {NULL, 0, 0};
    StrView *v = editor_mepml_inc_views(&buf->lines);
    mepml_include_sync_edits(&doc, v, buf->lines.len, &buf->mepml_include_synced, &notes, &edits);
    free(v);
    const bool was_modified = buf->modified;
    for (size_t i = 0; i < edits.len; i++)
        editor_mepml_replace_rows(editor, buffer_id, edits.items[i].row, edits.items[i].row_end, &edits.items[i].lines);
    // The file's lines are not an edit of the document.
    if (edits.len) buf->modified = was_modified;
    for (size_t i = 0; i < notes.len; i++) {
        if (editor->status_message_.len) str_append_cstr(&editor->status_message_, "; ");
        str_append(&editor->status_message_, str_view(&notes.items[i]));
    }
    const bool changed = edits.len != 0;
    mepml_line_edits_free(&edits);
    strlist_free(&notes);
    mepml_document_free(&doc);
    return changed;
}

static void editor_mepml_inc_canonical(StrView path, Str *out) {
    Str p = STR_INIT;
    str_set(&p, path);
    str_clear(out);
    if (!fs_weakly_canonical(p.ptr, out)) str_set(out, path);
    str_free(&p);
}

bool editor_mepml_sync_includes_out(EditorState *editor, int buffer_id, StrList *notes) {
    BufferCore *buf = editor_mepml_host_buffer_at(editor, buffer_id);
    if (!buf || buf->filename.len == 0 || !editor_mepml_host_filetype_is_mepml(str_view(&buf->filename))) return false;
    MepmlDocument doc;
    mepml_document_init(&doc);
    editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
    EditorMepmlIncludePlan plan;
    memset(&plan, 0, sizeof plan);
    editor_mepml_include_plan(&doc, &buf->lines, &buf->mepml_include_synced, notes, &plan);
    for (size_t k = plan.refresh.len; k-- > 0;) {  // (last block first: the rows above stay valid)
        const MepmlBlock *b = &doc.blocks.items[plan.refresh.items[k]];
        StrList file = STRLIST_INIT;
        editor_mepml_inc_split_code(str_view(&b->include_code), &file);
        const int end = b->code_line_end + 1 > b->code_line_start ? b->code_line_end + 1 : b->code_line_start;
        editor_mepml_replace_rows(editor, buffer_id, b->code_line_start, end, &file);
        Str key = STR_INIT;
        mepml_include_key_at(&doc, plan.refresh.items[k], &key);
        editor_mepml_synced_set(&buf->mepml_include_synced, str_view(&key), &file);
        str_free(&key);
        strlist_free(&file);
    }
    bool wrote = false;
    for (size_t fi = 0; fi < plan.files.len; fi++) {
        EditorMepmlIncludeFile *f = &plan.files.items[fi];
        MepmlIncludeSpec spec = {STR_INIT, STR_INIT, STR_INIT, false};
        mepml_include_of(&doc.blocks.items[f->puts.items[0].block], &spec);
        const StrView shown = str_view(&spec.path);
        StrList file_lines = STRLIST_INIT;
        EditorMepmlBlockIndices written = ARRAY_INIT;
        if (!editor_mepml_read_file_lines(NULL, str_view(&f->path), &file_lines)) {
            Str m = STR_INIT;
            str_append_cstr(&m, "cannot read ");
            str_append(&m, shown);
            str_append_cstr(&m, ": the block keeps its lines");
            if (notes) strlist_push(notes, str_view(&m));
            str_free(&m);
            goto next_file;
        }
        editor_mepml_include_write_puts(&doc, f, &file_lines, notes, &written);
        if (!written.len) goto next_file;
#if defined(__EMSCRIPTEN__)
        editor_mepml_inc_note(notes, shown, " not written (the web build writes no other file); the block keeps its lines");
        goto next_file;
#else
        {
            Str text = STR_INIT;
            for (size_t i = 0; i < file_lines.len; i++) {
                str_append(&text, str_view(&file_lines.items[i]));
                str_push(&text, '\n');
            }
            const bool ok = fs_write_file(f->path.ptr, str_view(&text));
            str_free(&text);
            if (!ok) {
                Str m = STR_INIT;
                str_append_cstr(&m, "cannot write ");
                str_append(&m, shown);
                str_append_cstr(&m, ": the block keeps its lines");
                if (notes) strlist_push(notes, str_view(&m));
                str_free(&m);
                goto next_file;
            }
        }
#endif
        wrote = true;
        editor_mepml_inc_note(notes, shown, " written");
        for (size_t w = 0; w < written.len; w++) {
            const size_t idx = written.items[w];
            const MepmlBlock *b = &doc.blocks.items[idx];
            StrList own = STRLIST_INIT;
            StrView *v = editor_mepml_inc_views(&buf->lines);
            mepml_include_own_lines(b, v, buf->lines.len, &own);
            free(v);
            Str key = STR_INIT;
            mepml_include_key_at(&doc, idx, &key);
            editor_mepml_synced_set(&buf->mepml_include_synced, str_view(&key), &own);
            str_free(&key);
            // A `lines=` that the block outgrew (or no longer fills).
            MepmlIncludeSpec bs = {STR_INIT, STR_INIT, STR_INIT, false};
            mepml_include_of(b, &bs);
            Str opt = STR_INIT;
            mepml_include_lines_option(str_view(&bs.lines), (int)own.len, &opt);
            const int fence = b->code_line_start - 1;
            if (opt.len && fence >= 0 && fence < (int)buf->lines.len) {
                Str line = STR_INIT;
                mepml_fence_with_option(str_view(&buf->lines.items[fence]), sv_from_cstr("lines"), str_view(&opt), &line);
                editor_mepml_host_set_line(editor, buffer_id, fence, str_view(&line));
                str_free(&line);
            }
            str_free(&opt);
            mepml_include_spec_free(&bs);
            strlist_free(&own);
        }
        // The file's own buffer, when it is open, shows the new lines --
        // unless it holds edits of its own, which nothing here may lose.
        {
            Str canon = STR_INIT, other_path = STR_INIT, other_canon = STR_INIT;
            editor_mepml_inc_canonical(str_view(&f->path), &canon);
            for (int j = 0; j < (int)editor->buffers_.len; ++j) {
                const BufferCore *other = editor_mepml_host_buffer_at(editor, j);
                if (j == buffer_id || !other || other->deleted || other->filename.len == 0) continue;
                editor_mepml_host_buffer_path(editor, j, &other_path);
                editor_mepml_inc_canonical(str_view(&other_path), &other_canon);
                if (!sv_eq(str_view(&other_canon), str_view(&canon))) continue;
                if (other->modified)
                    editor_mepml_inc_note(notes, shown, " is open with unsaved changes; that buffer was not updated");
                else
                    editor_mepml_host_reload_buffer(editor, j);
            }
            str_free(&canon);
            str_free(&other_path);
            str_free(&other_canon);
        }
    next_file:
        array_free(&written);
        strlist_free(&file_lines);
        mepml_include_spec_free(&spec);
    }
    editor_mepml_include_plan_free(&plan);
    mepml_document_free(&doc);
    return wrote;
}

void editor_mepml_lines_for_disk(const BufferCore *buf, EditorMepmlLineViews *out) {
    MepmlDocument doc;
    mepml_document_init(&doc);
    editor_mepml_parse_lines(str_view(&buf->filename), &buf->lines, &doc);
    editor_mepml_lines_for_disk_of(&doc, &buf->lines, out);
    mepml_document_free(&doc);
}

void editor_mepml_resync_includers_of(EditorState *editor, int saved_buffer_id) {
    for (int i = 0; i < (int)editor->buffers_.len; ++i) {
        if (i == saved_buffer_id) continue;
        const BufferCore *buf = editor_mepml_host_buffer_at(editor, i);
        if (!buf || buf->deleted || buf->filename.len == 0 || buf->mepml_present_view ||
            !editor_mepml_host_filetype_is_mepml(str_view(&buf->filename)))
            continue;
        editor_mepml_sync_includes_in(editor, i);
    }
}
