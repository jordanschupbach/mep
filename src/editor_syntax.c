#include "editor_syntax.h"
#include "editor_state.h"
#include "base/mem.h"
#include "treesitter_row_cache.h"

#include <ctype.h>
#include <stdlib.h>

static void highlight(BufferCore *buffer, int ns, int row, size_t start, size_t end, const char *group) {
    if (end <= start) return;
    Decoration decoration;
    editor_decoration_init(&decoration);
    decoration.row = row;
    decoration.col_start = (int)start;
    decoration.col_end = (int)end;
    str_set(&decoration.hl_group, sv_from_cstr(group));
    editor_buffer_add_decoration(buffer, ns, &decoration);
}

void editor_syntax_highlight_csv(BufferCore *buffer, int ns) {
    static const char *const colors[] = {"Blue", "Green", "Yellow", "Purple", "Cyan", "Orange"};
    const size_t color_count = sizeof(colors) / sizeof(*colors);
    const size_t count = buffer->lines.len < 50000 ? buffer->lines.len : 50000;
    size_t column = 0;
    bool quoted = false;
    for (size_t row = 0; row < count; ++row) {
        StrView line = str_view(&buffer->lines.items[row]);
        if (!quoted) column = 0;
        size_t start = 0;
        for (size_t i = 0; i < line.len; ++i) {
            const char c = line.ptr[i];
            if (quoted) {
                if (c != '"') continue;
                if (i + 1 < line.len && line.ptr[i + 1] == '"') ++i;
                else quoted = false;
            } else if (i == start && c == '"') {
                quoted = true;
            } else if (c == ',') {
                highlight(buffer, ns, (int)row, start, i, colors[column % color_count]);
                highlight(buffer, ns, (int)row, i, i + 1, "Comment");
                ++column;
                start = i + 1;
            }
        }
        highlight(buffer, ns, (int)row, start, line.len, colors[column % color_count]);
    }
}

void editor_syntax_highlight_fallback(BufferCore *buffer, int ns, const StrMap *keywords, StrView comment_prefix) {
    for (size_t row = 0; row < buffer->lines.len; ++row) {
        StrView line = str_view(&buffer->lines.items[row]);
        for (size_t i = 0; i < line.len;) {
            const unsigned char c = (unsigned char)line.ptr[i];
            if (comment_prefix.len && sv_starts_with(sv_tail(line, i), comment_prefix)) {
                highlight(buffer, ns, (int)row, i, line.len, "Comment");
                break;
            }
            size_t end = i + 1;
            if (c == '"' || c == '\'') {
                while (end < line.len && (unsigned char)line.ptr[end] != c) {
                    if (line.ptr[end] == '\\' && end + 1 < line.len) ++end;
                    ++end;
                }
                if (end < line.len) ++end;
                highlight(buffer, ns, (int)row, i, end, "Green");
            } else if (isdigit(c)) {
                while (end < line.len && (isdigit((unsigned char)line.ptr[end]) || line.ptr[end] == '.')) ++end;
                highlight(buffer, ns, (int)row, i, end, "Cyan");
            } else if (isalpha(c) || c == '_') {
                while (end < line.len && (isalnum((unsigned char)line.ptr[end]) || line.ptr[end] == '_')) ++end;
                if (strmap_has(keywords, sv_sub(line, i, end - i))) highlight(buffer, ns, (int)row, i, end, "Purple");
            }
            i = end;
        }
    }
}

void editor_syntax_todo_matches(const BufferCore *buffer, EditorTodoMatches *out) {
    static const char *const keywords[] = {"TODO", "FIXME", "HACK", "NOTE"};
    for (size_t row = 0; row < buffer->lines.len; ++row) {
        StrView line = str_view(&buffer->lines.items[row]);
        for (size_t i = 0; i < sizeof(keywords) / sizeof(*keywords); ++i) {
            StrView keyword = sv_from_cstr(keywords[i]);
            size_t col = sv_find(line, keyword, 0);
            if (col != SV_NPOS)
                array_push(out, ((EditorTodoMatch){(int)row, (int)col, (int)(col + keyword.len), keywords[i]}));
        }
    }
}

const Str *editor_syntax_capture_group(const StrMap *groups, StrView capture) {
    const Str *group = strmap_get(groups, capture);
    if (group) return group;
    size_t dot = sv_find_char(capture, '.', 0);
    return dot == SV_NPOS ? NULL : strmap_get(groups, sv_sub(capture, 0, dot));
}

void editor_syntax_add_capture(BufferCore *buffer, int ns, int row, int col_start, int col_end,
                               int priority, const Str *group) {
    if (!group) return;
    Decoration decoration;
    editor_decoration_init(&decoration);
    decoration.row = row;
    decoration.col_start = col_start;
    decoration.col_end = col_end;
    decoration.priority = priority;
    decoration.hl_group = str_from(str_view(group));
    editor_buffer_add_decoration(buffer, ns, &decoration);
}

void editor_syntax_highlight_text(BufferCore *buffer, int ns, StrView filetype, StrView text, StrView key,
                                  int row_offset, const StrMap *groups) {
    const MepTsHighlightRows *rows = mep_ts_highlight_rows(filetype, text, key);
    if (!rows) return;
    size_t total = 0;
    for (size_t row = 0; row < rows->len; ++row) total += rows->items[row].len;
    if (total) {
        DecorationList *decorations = editor_decorations_get(&buffer->decorations, ns);
        array_reserve(decorations, decorations->len + total);
    }
    StrMap resolved;
    strmap_init(&resolved, sizeof(const Str *));
    for (size_t row = 0; row < rows->len; ++row) {
        const MepTsHighlightSpans *line = &rows->items[row];
        for (size_t i = 0; i < line->len; ++i) {
            const MepTsHighlightSpan *span = &line->items[i];
            bool added;
            const Str **group = strmap_put(&resolved, span->capture, &added);
            if (added) *group = editor_syntax_capture_group(groups, span->capture);
            editor_syntax_add_capture(buffer, ns, span->row + row_offset, span->col_start, span->col_end, 0, *group);
        }
    }
    strmap_free(&resolved);
}

typedef struct SyntaxRowState {
    size_t seen;
    bool changed;
} SyntaxRowState;

int editor_syntax_reconcile(BufferCore *buffer, int ns, const EditorSyntaxSpan *spans,
                            const uint32_t *row_start, size_t rows) {
    DecorationList *have = editor_decorations_get(&buffer->decorations, ns);
    SyntaxRowState *state = rows ? xcalloc(rows, sizeof(*state)) : NULL;
    bool stray = false;
    for (size_t i = 0; i < have->len; ++i) {
        const Decoration *decoration = &have->items[i];
        if (decoration->row < 0 || (size_t)decoration->row >= rows) {
            stray = true;
            continue;
        }
        size_t row = (size_t)decoration->row;
        if (state[row].changed) continue;
        size_t at = row_start[row] + state[row].seen++;
        state[row].changed = at >= row_start[row + 1] || decoration->col_start != spans[at].col_start ||
            decoration->col_end != spans[at].col_end || decoration->whole_line ||
            !sv_eq(str_view(&decoration->hl_group), spans[at].group);
    }
    int changed = 0;
    for (size_t row = 0; row < rows; ++row) {
        if (state[row].seen != row_start[row + 1] - row_start[row]) state[row].changed = true;
        if (state[row].changed) ++changed;
    }
    if (changed || stray) {
        size_t kept = 0;
        for (size_t i = 0; i < have->len; ++i) {
            Decoration *decoration = &have->items[i];
            if (decoration->row < 0 || (size_t)decoration->row >= rows || state[decoration->row].changed)
                editor_decoration_free(decoration);
            else
                have->items[kept++] = *decoration;
        }
        have->len = kept;
        for (size_t row = 0; row < rows; ++row) {
            if (!state[row].changed) continue;
            for (uint32_t i = row_start[row]; i < row_start[row + 1]; ++i) {
                const EditorSyntaxSpan *span = &spans[i];
                Decoration decoration;
                editor_decoration_init(&decoration);
                decoration.row = (int)row;
                decoration.col_start = span->col_start;
                decoration.col_end = span->col_end;
                decoration.hl_group = str_from(span->group);
                editor_buffer_add_decoration(buffer, ns, &decoration);
            }
        }
    }
    free(state);
    return changed;
}

typedef struct SyntaxApplied {
    Str key;
    uint64_t generation;
    int buffer_id;
    size_t count;
    bool embedded;
    const Decoration *data;
} SyntaxApplied;

static bool already_applied(const SyntaxApplied *applied, const DecorationList *current, int buffer_id,
                            StrView key, uint64_t generation, bool embedded) {
    return applied && applied->buffer_id == buffer_id && applied->generation == generation &&
        applied->embedded == embedded && applied->count == (current ? current->len : 0) &&
        applied->data == (current ? current->items : NULL) && sv_eq(str_view(&applied->key), key);
}

static void remember_applied(EditorState *editor, const BufferCore *buffer, int ns, int buffer_id,
                             StrView key, uint64_t generation, bool embedded) {
    IntMap *cache = &editor->syntax_applied_;
    if (!cache->core.value_size) intmap_init(cache, sizeof(SyntaxApplied));
    SyntaxApplied *applied = intmap_put(cache, (uint64_t)ns, NULL);
    const DecorationList *current = editor_decorations_find(&buffer->decorations, ns);
    str_set(&applied->key, key);
    applied->generation = generation;
    applied->buffer_id = buffer_id;
    applied->embedded = embedded;
    applied->count = current ? current->len : 0;
    applied->data = current ? current->items : NULL;
}

typedef ARRAY(EditorSyntaxSpan) SyntaxSpans;

static bool resolved_span(StrMap *resolved, const StrMap *groups, const MepTsHighlightSpan *span,
                          EditorSyntaxSpan *out) {
    bool added;
    const Str **group = strmap_put(resolved, span->capture, &added);
    if (added) *group = editor_syntax_capture_group(groups, span->capture);
    if (!*group) return false;
    *out = (EditorSyntaxSpan){span->col_start, span->col_end, str_view(*group)};
    return true;
}

static uint32_t *collect_document_spans(const MepTsHighlightRows *rows, const StrMap *groups, SyntaxSpans *spans) {
    uint32_t *row_start = xcalloc(rows->len + 1, sizeof(*row_start));
    StrMap resolved;
    strmap_init(&resolved, sizeof(const Str *));
    for (size_t row = 0; row < rows->len; ++row) {
        const MepTsHighlightSpans *line = &rows->items[row];
        for (size_t i = 0; i < line->len; ++i) {
            EditorSyntaxSpan span;
            if (resolved_span(&resolved, groups, &line->items[i], &span)) array_push(spans, span);
        }
        row_start[row + 1] = (uint32_t)spans->len;
    }
    strmap_free(&resolved);
    return row_start;
}

void editor_syntax_highlight_buffer(EditorState *editor, BufferCore *buffer, int buffer_id,
                                    int ns, StrView filetype, StrView cache_key, const StrMap *groups) {
    Str text = strlist_join(&buffer->lines, SV_LIT("\n"));
    MepTsRowsAnswer answer = mep_ts_highlight_rows_maybe_async(filetype, str_view(&text), cache_key);
    str_free(&text);
    if (!answer.rows) {
        mep_ts_rows_answer_free(&answer);
        return;
    }
    StrView key = cache_key.len ? cache_key : filetype;
    const SyntaxApplied *applied = intmap_get(&editor->syntax_applied_, (uint64_t)ns);
    const DecorationList *current = editor_decorations_find(&buffer->decorations, ns);
    if (!already_applied(applied, current, buffer_id, key, answer.generation, false)) {
        SyntaxSpans spans = {0};
        uint32_t *row_start = collect_document_spans(answer.rows, groups, &spans);
        editor_syntax_reconcile(buffer, ns, spans.items, row_start, answer.rows->len);
        remember_applied(editor, buffer, ns, buffer_id, key, answer.generation, false);
        array_free(&spans);
        free(row_start);
    }
    mep_ts_rows_answer_free(&answer);
}

typedef struct SyntaxBlockSpan {
    size_t row;
    EditorSyntaxSpan span;
} SyntaxBlockSpan;

typedef ARRAY(SyntaxBlockSpan) SyntaxBlockSpans;

static void highlight_code_blocks(const BufferCore *buffer, int buffer_id, StrView text, StrView key,
                                  const StrMap *groups, EditorSyntaxResolveLanguage *resolve_language, void *context,
                                  SyntaxBlockSpans *out) {
    StrMap ordinals, resolved;
    strmap_init(&ordinals, sizeof(size_t));
    strmap_init(&resolved, sizeof(const Str *));
    MepTsCodeBlocks blocks = mep_ts_code_blocks_collect(text, key);
    for (size_t i = 0; i < blocks.len; ++i) {
        const MepTsCodeBlock *block = &blocks.items[i];
        Str filetype = str_from(block->language);
        for (size_t j = 0; j < filetype.len; ++j)
            filetype.ptr[j] = (char)tolower((unsigned char)filetype.ptr[j]);
        if (resolve_language) resolve_language(context, str_view(&filetype), &filetype);
        if (!filetype.len) {
            str_free(&filetype);
            continue;
        }
        size_t *ordinal = strmap_put(&ordinals, str_view(&filetype), NULL);
        ++*ordinal;
        if (!mep_ts_has_grammar(str_view(&filetype)) || block->first_row < 0 ||
            (size_t)block->last_row >= buffer->lines.len) {
            str_free(&filetype);
            continue;
        }
        Str body = {0};
        for (int row = block->first_row; row <= block->last_row; ++row) {
            if (row > block->first_row) str_push(&body, '\n');
            str_append(&body, str_view(&buffer->lines.items[row]));
        }
        Str block_key = str_printf("mepml-block:%d:", buffer_id);
        str_append(&block_key, str_view(&filetype));
        str_appendf(&block_key, ":%zu", *ordinal);
        const MepTsHighlightRows *rows = mep_ts_highlight_rows(str_view(&filetype), str_view(&body), str_view(&block_key));
        if (rows) {
            for (size_t row = 0; row < rows->len; ++row) {
                const MepTsHighlightSpans *line = &rows->items[row];
                for (size_t j = 0; j < line->len; ++j) {
                    const MepTsHighlightSpan *capture = &line->items[j];
                    EditorSyntaxSpan span;
                    if (resolved_span(&resolved, groups, capture, &span))
                        array_push(out, ((SyntaxBlockSpan){(size_t)capture->row + (size_t)block->first_row, span}));
                }
            }
        }
        str_free(&block_key);
        str_free(&body);
        str_free(&filetype);
    }
    mep_ts_code_blocks_free(&blocks);
    strmap_free(&resolved);
    strmap_free(&ordinals);
}

void editor_syntax_highlight_mepml(EditorState *editor, BufferCore *buffer, int buffer_id, int ns,
                                   const StrMap *document_groups, const StrMap *code_groups,
                                   EditorSyntaxResolveLanguage *resolve_language, void *context) {
    Str key = str_printf("buf:%d:mepml", buffer_id);
    Str text = strlist_join(&buffer->lines, SV_LIT("\n"));
    const MepTsHighlightRows *rows = mep_ts_highlight_rows(SV_LIT("mepml"), str_view(&text), str_view(&key));
    uint64_t generation = mep_ts_highlight_rows_generation(str_view(&key));
    const SyntaxApplied *applied = intmap_get(&editor->syntax_applied_, (uint64_t)ns);
    const DecorationList *current = editor_decorations_find(&buffer->decorations, ns);
    if (rows && !already_applied(applied, current, buffer_id, str_view(&key), generation, true)) {
        const size_t count = rows->len;
        SyntaxSpans document = {0}, combined = {0};
        SyntaxBlockSpans blocks = {0};
        uint32_t *document_start = collect_document_spans(rows, document_groups, &document);
        highlight_code_blocks(buffer, buffer_id, str_view(&text), str_view(&key), code_groups,
                              resolve_language, context, &blocks);

        // Apply embedded spans after the document's spans on each row.
        uint32_t *row_start = xcalloc(count + 1, sizeof(*row_start));
        array_reserve(&combined, document.len + blocks.len);
        size_t block = 0;
        for (size_t row = 0; row < count; ++row) {
            for (uint32_t i = document_start[row]; i < document_start[row + 1]; ++i)
                array_push(&combined, document.items[i]);
            while (block < blocks.len && blocks.items[block].row < row) ++block;
            while (block < blocks.len && blocks.items[block].row == row)
                array_push(&combined, blocks.items[block++].span);
            row_start[row + 1] = (uint32_t)combined.len;
        }
        editor_syntax_reconcile(buffer, ns, combined.items, row_start, count);
        remember_applied(editor, buffer, ns, buffer_id, str_view(&key), generation, true);
        free(row_start);
        free(document_start);
        array_free(&blocks);
        array_free(&combined);
        array_free(&document);
    }
    str_free(&text);
    str_free(&key);
}

void editor_syntax_cache_free(EditorState *editor) {
    IntMap *cache = &editor->syntax_applied_;
    for (size_t i = 0; i < intmap_len(cache); ++i) {
        SyntaxApplied *applied = intmap_value_at(cache, i);
        str_free(&applied->key);
    }
    intmap_free(cache);
}
