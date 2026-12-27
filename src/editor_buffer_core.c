#include "editor_buffer_core.h"
#include "editor_state.h"

void editor_buffer_lines_splice(StrList *lines, size_t first, size_t count, StrList *replacement) {
    const size_t tail = lines->len - first - count;
    const size_t total = first + replacement->len + tail;
    if (total) array_reserve(lines, total);
    for (size_t i = 0; i < count; ++i)
        str_free(&lines->items[first + i]);
    if (tail && count != replacement->len) {
        memmove(lines->items + first + replacement->len, lines->items + first + count,
                tail * sizeof *lines->items);
    }
    if (replacement->len)
        memcpy(lines->items + first, replacement->items, replacement->len * sizeof *lines->items);
    lines->len = total;
    free(replacement->items);
    *replacement = (StrList)STRLIST_INIT;
}

void editor_buffer_lines_load_file_text(StrList *lines, StrView text) {
    StrList replacement = STRLIST_INIT;
    while (text.len) {
        const size_t nl = sv_find_char(text, '\n', 0);
        StrView line = nl == SV_NPOS ? text : sv_sub(text, 0, nl);
        if (nl != SV_NPOS && line.len && line.ptr[line.len - 1] == '\r') --line.len;
        strlist_push(&replacement, line);
        if (nl == SV_NPOS) break;
        text = sv_tail(text, nl + 1);
    }
    if (!replacement.len) strlist_push(&replacement, (StrView){0});
    editor_buffer_lines_splice(lines, 0, lines->len, &replacement);
}

static void copy_lines(StrList *out, const StrList *source) {
    for (size_t i = 0; i < source->len; ++i)
        strlist_push(out, str_view(&source->items[i]));
}

static void copy_folds(FoldList *out, const FoldSpan *folds, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        const FoldSpan *fold = &folds[i];
        folds_list_push(out, fold->start_row, fold->end_row, fold->closed, str_view(&fold->provider));
    }
}

static void free_entry(BufferUndoEntry *entry) {
    strlist_free(&entry->lines);
    folds_list_free(&entry->folds);
}

static void clear_stack(BufferUndoStack *stack) {
    for (size_t i = 0; i < stack->len; ++i)
        free_entry(&stack->items[i]);
    array_clear(stack);
}

static void copy_stack(BufferUndoStack *stack, const BufferUndoStack *source) {
    for (size_t i = 0; i < source->len; ++i) {
        const BufferUndoEntry *entry = &source->items[i];
        BufferUndoEntry copy = {.start = entry->start, .count = entry->count};
        copy_lines(&copy.lines, &entry->lines);
        copy_folds(&copy.folds, entry->folds.items, entry->folds.len);
        array_push(stack, copy);
    }
}

static void trim_undo(BufferUndoStack *stack, size_t limit) {
    if (stack->len <= limit) return;
    const size_t excess = stack->len - limit;
    for (size_t i = 0; i < excess; ++i) free_entry(&stack->items[i]);
    array_remove_n(stack, 0, excess);
}

static bool line_equal(const Str *a, const Str *b) {
    return sv_eq(str_view(a), str_view(b));
}

// Preserve matching prefix and suffix rows, transferring any removed lines
// into the inverse delta before splicing in the changed rows.
static BufferLineDiff sync_lines(StrList *dst, const StrList *src, StrList *removed) {
    const size_t shorter = dst->len < src->len ? dst->len : src->len;
    size_t start = 0;
    while (start < shorter && line_equal(&dst->items[start], &src->items[start])) ++start;
    size_t suffix = 0;
    while (suffix < shorter - start &&
           line_equal(&dst->items[dst->len - 1 - suffix], &src->items[src->len - 1 - suffix])) ++suffix;

    const BufferLineDiff diff = {start, dst->len - start - suffix, src->len - start - suffix};
    StrList replacement = STRLIST_INIT;
    for (size_t i = 0; i < diff.inserted; ++i)
        strlist_push(&replacement, str_view(&src->items[start + i]));
    if (removed) {
        for (size_t i = 0; i < diff.removed; ++i) {
            Str *line = &dst->items[start + i];
            array_push(removed, *line);
            *line = (Str){0};
        }
    }
    editor_buffer_lines_splice(dst, start, diff.removed, &replacement);
    return diff;
}

static void capture_checkpoint(BufferCore *buffer, size_t limit) {
    BufferHistory *history = &buffer->history;
    if (!history->pending) return;

    BufferUndoEntry entry = {.folds = history->pending_folds};
    const BufferLineDiff diff = sync_lines(&history->base, &buffer->lines, &entry.lines);
    entry.start = diff.start;
    entry.count = diff.inserted;
    history->pending_folds = (FoldList){0};
    history->pending = false;
    array_push(&history->undo, entry);
    trim_undo(&history->undo, limit);
}

size_t editor_buffer_undo_depth(const BufferCore *buffer) {
    return buffer->history.undo.len + (buffer->history.pending ? 1u : 0u);
}

void editor_buffer_undo_reset(BufferCore *buffer, bool keep_current_text) {
    BufferHistory *history = &buffer->history;
    clear_stack(&history->undo);
    clear_stack(&history->redo);
    history->pending = false;
    folds_list_free(&history->pending_folds);
    strlist_free(&history->base);
    if (keep_current_text) copy_lines(&history->base, &buffer->lines);
}

void editor_buffer_undo_checkpoint(BufferCore *buffer, size_t limit) {
    BufferHistory *history = &buffer->history;
    // Edits made outside a checkpoint become the baseline for the next one.
    // (Capturing one leaves the baseline the same as the buffer already.)
    if (history->pending) capture_checkpoint(buffer, limit);
    else sync_lines(&history->base, &buffer->lines, NULL);
    history->pending = true;
    copy_folds(&history->pending_folds, buffer->folds.items, buffer->folds.len);
    clear_stack(&history->redo);
}

bool editor_buffer_history_step(BufferCore *buffer, bool redo, size_t limit, BufferLineDiff *diff) {
    BufferHistory *history = &buffer->history;
    capture_checkpoint(buffer, limit);
    BufferUndoStack *source = redo ? &history->redo : &history->undo;
    BufferUndoStack *target = redo ? &history->undo : &history->redo;
    if (!source->len) return false;

    BufferUndoEntry entry = array_pop(source);
    editor_buffer_lines_splice(&history->base, entry.start, entry.count, &entry.lines);
    BufferUndoEntry inverse = {0};
    *diff = sync_lines(&buffer->lines, &history->base, &inverse.lines);
    inverse.start = diff->start;
    inverse.count = diff->inserted;
    inverse.folds = buffer->folds;
    buffer->folds = entry.folds;
    array_push(target, inverse);
    if (redo) trim_undo(target, limit);
    buffer->modified = true;
    return true;
}

static BufferCore buffer_defaults(void) {
    return (BufferCore){
        .next_decoration_id = 1,
        .fold_level = -1,
        .fold_enabled = true,
        .folds_normalized_line_count = -1,
        .workspace_id = -1,
        .disk = {.size = -1},
        .org_latex_preview = {.first_row = -1, .last_row = -1},
        .mepml_page_bg = {.alpha = 1.0f},
    };
}

void editor_buffer_core_init(BufferCore *buffer) {
    *buffer = buffer_defaults();
    strlist_push(&buffer->lines, (StrView){0});
}

void editor_buffer_core_free(BufferCore *buffer) {
    editor_buffer_undo_reset(buffer, false);
    array_free(&buffer->history.undo);
    array_free(&buffer->history.redo);
    strlist_free(&buffer->lines);
    folds_list_free(&buffer->folds);
    editor_decorations_free(&buffer->decorations);
    array_free(&buffer->folds_closed_before_disable);
    for (size_t i = 0; i < strmap_len(&buffer->fold_closed_rows_by_provider); ++i)
        intmap_free(strmap_value_at(&buffer->fold_closed_rows_by_provider, i));
    strmap_free(&buffer->fold_closed_rows_by_provider);
    str_free(&buffer->filename);
    str_free(&buffer->base_dir);
    str_free(&buffer->footer_hint);
    str_free(&buffer->footer_hint_hl);
    editor_org_render_buffer_free(buffer);
    editor_mepml_render_buffer_free(buffer);
}

void editor_buffer_core_copy(BufferCore *buffer, const BufferCore *source) {
    if (buffer == source) return;
    BufferCore copy = *source;
    copy.lines = (StrList)STRLIST_INIT;
    copy_lines(&copy.lines, &source->lines);
    copy.decorations = (IntMap){0};
    editor_decorations_copy(&copy.decorations, &source->decorations);
    copy.folds = (FoldList){0};
    copy_folds(&copy.folds, source->folds.items, source->folds.len);
    copy.folds_closed_before_disable = (BufferFoldRows)ARRAY_INIT;
    for (size_t i = 0; i < source->folds_closed_before_disable.len; ++i)
        array_push(&copy.folds_closed_before_disable, source->folds_closed_before_disable.items[i]);
    const StrMap *providers = &source->fold_closed_rows_by_provider;
    copy.fold_closed_rows_by_provider = (StrMap){0};
    if (strmap_len(providers)) strmap_init(&copy.fold_closed_rows_by_provider, sizeof(IntMap));
    for (size_t i = 0; i < strmap_len(providers); ++i) {
        const IntMap *rows = strmap_value_at(providers, i);
        IntMap *dest = strmap_put(&copy.fold_closed_rows_by_provider, strmap_key_at(providers, i), NULL);
        intmap_init(dest, sizeof(bool));
        for (size_t j = 0; j < intmap_len(rows); ++j)
            *(bool *)intmap_put(dest, intmap_key_at(rows, j), NULL) = true;
    }
    copy.history = (BufferHistory){.pending = source->history.pending};
    copy_lines(&copy.history.base, &source->history.base);
    copy_folds(&copy.history.pending_folds, source->history.pending_folds.items, source->history.pending_folds.len);
    copy_stack(&copy.history.undo, &source->history.undo);
    copy_stack(&copy.history.redo, &source->history.redo);
    copy.filename = (Str){0};
    copy.base_dir = (Str){0};
    str_set(&copy.filename, str_view(&source->filename));
    str_set(&copy.base_dir, str_view(&source->base_dir));
    copy.footer_hint = str_from(str_view(&source->footer_hint));
    copy.footer_hint_hl = str_from(str_view(&source->footer_hint_hl));
    editor_org_render_buffer_copy(&copy, source);
    editor_mepml_render_buffer_copy(&copy, source);
    editor_buffer_core_free(buffer);
    *buffer = copy;
}

void editor_buffer_core_move(BufferCore *buffer, BufferCore *source) {
    if (buffer == source) return;
    editor_buffer_core_free(buffer);
    *buffer = *source;
    *source = buffer_defaults();
}

void editor_buffer_mark_set(BufferCore *buffer, char name, const CursorPos *position) {
    if (name < 'a' || name > 'z') return;
    const unsigned slot = (unsigned)(name - 'a');
    buffer->marks[slot] = *position;
    buffer->mark_mask |= UINT32_C(1) << slot;
}

bool editor_buffer_mark_get(const BufferCore *buffer, char name, CursorPos *position) {
    if (name < 'a' || name > 'z') return false;
    const unsigned slot = (unsigned)(name - 'a');
    if (!(buffer->mark_mask & (UINT32_C(1) << slot))) return false;
    *position = buffer->marks[slot];
    return true;
}

void editor_buffer_marks_shift(BufferCore *buffer, int at_row, int count) {
    if (!count) return;
    const int line_count = (int)buffer->lines.len;
    if (buffer->mark_mask) {
        for (unsigned slot = 0; slot < EDITOR_BUFFER_MARK_COUNT; ++slot) {
            if (!(buffer->mark_mask & (UINT32_C(1) << slot))) continue;
            CursorPos *mark = &buffer->marks[slot];
            mark->row = line_edit_shift_row(mark->row, at_row, count, line_count, false);
        }
    }
    if (buffer->has_last_jump) {
        CursorPos *jump = &buffer->last_jump_from;
        jump->row = line_edit_shift_row(jump->row, at_row, count, line_count, false);
    }
}

int editor_buffer_add_decoration(BufferCore *buffer, int ns, Decoration *decoration) {
    DecorationList *rows = editor_decorations_get(&buffer->decorations, ns);
    const int id = buffer->next_decoration_id++;
    decoration->id = id;
    array_push(rows, *decoration);
    editor_decoration_init(decoration);
    return id;
}

int editor_buffer_table_append(EditorState *editor, BufferCore *buffer) {
    const int id = (int)editor->buffers_.len;
    array_push(&editor->buffers_, buffer);
    return id;
}

void editor_buffer_table_free(EditorState *editor, void (*destroy)(BufferCore *)) {
    for (size_t i = 0; i < editor->buffers_.len; ++i)
        destroy(editor->buffers_.items[i]);
    array_free(&editor->buffers_);
}
