// Output layout from google-java-format 1.36.1.
// Copyright 2015 Google Inc. Licensed under the Apache License, Version 2.0.

#include "java_gjf_output.h"

#include <string.h>

#include "base/map.h"
#include "base/sort.h"
#include "java_gjf_input.h"

static const JavaGjfRange empty_range = {-1, -1};

static bool range_empty(JavaGjfRange range) { return range.lo >= range.hi; }

typedef struct BlankLine {
    JavaGjfBlankKind kind;
    ARRAY(const JavaGjfBreakTag *) tags;
} BlankLine;

void java_gjf_output_init(JavaGjfOutput *out) {
    *out = (JavaGjfOutput){.last_token = -1};
    intmap_init(&out->blank_lines, sizeof(BlankLine));
}

void java_gjf_output_blank(JavaGjfOutput *out, int token, JavaGjfBlankKind kind,
                           const JavaGjfBreakTag *const *tags, size_t count) {
    bool added;
    BlankLine *line = intmap_put(&out->blank_lines, (uint64_t)token, &added);
    if (added) {
        *line = (BlankLine){.kind = kind};
    } else if (line->kind != JAVA_GJF_BLANK_CONDITIONAL) {
        return;
    } else if (kind != JAVA_GJF_BLANK_CONDITIONAL) {
        array_free(&line->tags);
        line->kind = kind;
    }
    if (kind == JAVA_GJF_BLANK_CONDITIONAL)
        for (size_t i = 0; i < count; ++i) array_push(&line->tags, tags[i]);
}

static bool want_blank(const JavaGjfOutput *out, bool saw_blank) {
    const BlankLine *line = intmap_get(&out->blank_lines, (uint64_t)out->last_token);
    if (!line || line->kind == JAVA_GJF_BLANK_NO) return false;
    if (line->kind == JAVA_GJF_BLANK_YES) return true;
    for (size_t i = 0; i < line->tags.len; ++i)
        if (line->tags.items[i]->taken) return true;
    return saw_blank;
}

static void save_range(JavaGjfOutput *out, JavaGjfRange range) {
    while (out->ranges.len <= out->lines.len) array_push(&out->ranges, empty_range);
    JavaGjfRange *slot = &out->ranges.items[out->lines.len];
    if (range_empty(*slot)) {
        *slot = range;
    } else {
        if (range.lo < slot->lo) slot->lo = range.lo;
        if (range.hi > slot->hi) slot->hi = range.hi;
    }
}

void java_gjf_output_append(JavaGjfOutput *out, const JavaGjfInput *input, StrView text, JavaGjfRange range) {
    if (!range_empty(range)) {
        bool saw_blank = false;
        while (out->input_line < input->line_count) {
            JavaGjfRange source_range = java_gjf_input_range(input, out->input_line);
            if (range_empty(source_range)) saw_blank = true;
            else if (source_range.hi > range.lo) break;
            ++out->input_line;
        }
        bool comment = sv_starts_with(text, SV_LIT("//")) || sv_starts_with(text, SV_LIT("/*"));
        if ((saw_blank && comment) || want_blank(out, saw_blank))
            ++out->pending_newlines;
        out->last_token = range.hi;
    }
    if (java_gjf_is_newline(text)) {
        if (out->pending_newlines == 0) ++out->pending_newlines;
        str_clear(&out->spaces);
        return;
    }

    bool ranges_set = false;
    for (size_t i = 0; i < text.len; ++i) {
        char c = text.ptr[i];
        if (c == ' ' || c == '\t') {
            str_push(&out->spaces, c);
        } else if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < text.len && text.ptr[i + 1] == '\n') ++i;
            str_clear(&out->spaces);
            ++out->pending_newlines;
        } else {
            while (out->pending_newlines > 0) {
                if (out->lines.len || out->line.len) {
                    array_push(&out->lines, out->line);
                    out->line = (Str){0};
                }
                ranges_set = false;
                --out->pending_newlines;
            }
            str_append(&out->line, str_view(&out->spaces));
            str_clear(&out->spaces);
            str_push(&out->line, c);
            if (!range_empty(range) && !ranges_set) {
                save_range(out, range);
                ranges_set = true;
            }
        }
    }
}

void java_gjf_output_indent(JavaGjfOutput *out, size_t indent) {
    if (!indent) return;
    Str *spaces = &out->spaces;
    str_reserve(spaces, spaces->len + indent);
    memset(spaces->ptr + spaces->len, ' ', indent);
    spaces->len += indent;
    spaces->ptr[spaces->len] = '\0';
}

void java_gjf_output_flush(JavaGjfOutput *out, int token_count) {
    if (java_gjf_first_nonwhitespace(str_view(&out->line)) >= 0)
        array_push(&out->lines, str_from(str_view(&out->line)));
    while (out->ranges.len < out->lines.len) array_push(&out->ranges, empty_range);
    JavaGjfRange eof = {token_count, token_count + 1};
    array_push(&out->ranges, eof);
}

JavaGjfRange java_gjf_output_range(const JavaGjfOutput *out, int line) {
    return line >= 0 && (size_t)line < out->ranges.len ? out->ranges.items[line] : empty_range;
}

void java_gjf_output_free(JavaGjfOutput *out) {
    for (size_t i = 0; i < out->lines.len; ++i) str_free(&out->lines.items[i]);
    array_free(&out->lines);
    array_free(&out->ranges);
    array_free(&out->partial_ranges);
    for (size_t i = 0; i < intmap_len(&out->blank_lines); ++i) {
        BlankLine *blank = intmap_value_at(&out->blank_lines, i);
        array_free(&blank->tags);
    }
    intmap_free(&out->blank_lines);
    str_free(&out->line);
    str_free(&out->spaces);
}

static int compare_ranges(const void *a, const void *b, void *context) {
    (void)context;
    int x = ((const JavaGjfRange *)a)->lo, y = ((const JavaGjfRange *)b)->lo;
    return (x > y) - (x < y);
}

void java_gjf_output_mark(JavaGjfOutput *out, int lo, int hi) {
    // Partial-format regions use closed token ranges.
    JavaGjfRange range = {lo, hi};
    size_t keep = 0;
    for (size_t i = 0; i < out->partial_ranges.len; ++i) {
        JavaGjfRange existing = out->partial_ranges.items[i];
        if (existing.hi < range.lo || range.hi < existing.lo) {
            out->partial_ranges.items[keep++] = existing;
        } else {
            if (existing.lo < range.lo) range.lo = existing.lo;
            if (existing.hi > range.hi) range.hi = existing.hi;
        }
    }
    out->partial_ranges.len = keep;
    array_push(&out->partial_ranges, range);
    sort_stable(out->partial_ranges.items, out->partial_ranges.len, sizeof(range), compare_ranges, NULL);
}

static JavaGjfRange expand_range(const JavaGjfOutput *out, JavaGjfRange request) {
    JavaGjfRange result = empty_range;
    for (size_t i = 0; i < out->partial_ranges.len; ++i) {
        JavaGjfRange range = out->partial_ranges.items[i];
        if (range.lo <= request.lo && request.lo <= range.hi) result.lo = range.lo;
        if (range.lo <= request.hi - 1 && request.hi - 1 <= range.hi) result.hi = range.hi + 1;
    }
    return result.lo < 0 || result.hi < 0 ? empty_range : result;
}

static void token_lines(const JavaGjfOutput *out, IntMap *map) {
    intmap_init(map, sizeof(JavaGjfRange));
    for (int line = 0; line <= (int)out->lines.len; ++line) {
        JavaGjfRange range = java_gjf_output_range(out, line);
        for (int token = range.lo; token < range.hi; ++token) {
            bool added;
            JavaGjfRange *lines = intmap_put(map, (uint64_t)token, &added);
            if (added) lines->lo = line;
            lines->hi = line + 1;
        }
    }
}

static JavaGjfEdit make_edit(const JavaGjfOutput *out, StrView input, StrView separator,
                             const JavaGjfInputToken *start, const JavaGjfInputToken *end,
                             int first_line, int last_line, int token_count) {
    JavaGjfEdit edit = {.lo = start->position, .hi = end->position + (int)end->original.len};
    while (edit.lo > 0) {
        size_t length = 1;
        if (!java_gjf_guava_whitespace(java_gjf_decode_before(input, (size_t)edit.lo, &length))) break;
        edit.lo -= (int)length;
    }

    int line = first_line;
    while (line > 0 && !out->lines.items[line - 1].len) --line;
    int line_count = (int)out->lines.len;
    for (; line < last_line && line < line_count; ++line) {
        if (line > 0) str_append(&edit.text, separator);
        str_append(&edit.text, str_view(&out->lines.items[line]));
    }
    if (end->index == token_count - 1 || edit.hi > (int)input.len) edit.hi = (int)input.len;
    int newline = -1;
    while (edit.hi < (int)input.len) {
        size_t length = 1;
        if (!java_gjf_guava_whitespace(java_gjf_decode(input, (size_t)edit.hi, &length))) break;
        int newline_length = java_gjf_newline_at(input, (size_t)edit.hi);
        if (newline_length > 0) {
            newline = edit.hi;
            length = (size_t)newline_length;
        }
        edit.hi += (int)length;
    }
    if (newline >= 0) edit.hi = newline;
    else str_append(&edit.text, separator);
    for (; line < line_count; ++line) {
        StrView after = str_view(&out->lines.items[line]);
        int first = java_gjf_first_nonwhitespace(after);
        if (first < 0) {
            str_append(&edit.text, separator);
        } else {
            if (newline < 0) str_append_n(&edit.text, after.ptr, (size_t)first);
            break;
        }
    }
    return edit;
}

bool java_gjf_output_edits(const JavaGjfOutput *out, const JavaGjfInput *input, StrView separator,
                           const JavaGjfRange *requests, size_t count, JavaGjfEdits *edits) {
    int token_count = input->token_count;
    ARRAY(JavaGjfRange) expanded = {0};
    for (size_t i = 0; i < count; ++i) {
        JavaGjfRange range = requests[i];
        if (range.lo < 0) range.lo = 0;
        if (range.hi > token_count + 1) range.hi = token_count + 1;
        if (range_empty(range)) continue;
        range = expand_range(out, range);
        if (!range_empty(range)) array_push(&expanded, range);
    }
    sort_stable(expanded.items, expanded.len, sizeof(JavaGjfRange), compare_ranges, NULL);

    IntMap lines;
    token_lines(out, &lines);
    bool valid = true;
    for (size_t i = 0; i < expanded.len;) {
        JavaGjfRange range = expanded.items[i++];
        while (i < expanded.len && expanded.items[i].lo <= range.hi) {
            if (expanded.items[i].hi > range.hi) range.hi = expanded.items[i].hi;
            ++i;
        }
        size_t start_group = java_gjf_input_group_for_token(input, range.lo);
        size_t end_group = java_gjf_input_group_for_token(input, range.hi - 1);
        if (start_group == SIZE_MAX || end_group == SIZE_MAX) {
            valid = false;
            break;
        }
        const JavaGjfInputToken *start = &input->tokens.items[input->groups.items[start_group].start];
        const JavaGjfInputToken *end = &input->tokens.items[input->groups.items[end_group].end];
        const JavaGjfRange *first = intmap_get(&lines, (uint64_t)start->index);
        const JavaGjfRange *last = intmap_get(&lines, (uint64_t)end->index);
        if (!first || !last) {
            valid = false;
            break;
        }
        JavaGjfEdit edit = make_edit(out, input->source, separator, start, end, first->lo, last->hi, token_count);
        array_push(edits, edit);
    }
    intmap_free(&lines);
    array_free(&expanded);
    return valid;
}

static int compare_edits(const void *a, const void *b, void *context) {
    (void)context;
    int x = ((const JavaGjfEditView *)a)->lo, y = ((const JavaGjfEditView *)b)->lo;
    return (y > x) - (y < x);
}

bool java_gjf_apply_edits(StrView input, JavaGjfEditView *edits, size_t count, Str *result) {
    sort_stable(edits, count, sizeof(*edits), compare_edits, NULL);
    str_set(result, input);
    for (size_t i = 0; i < count; ++i) {
        const JavaGjfEditView *edit = &edits[i];
        if ((size_t)edit->lo > result->len) return false;
        str_erase(result, (size_t)edit->lo, (size_t)edit->hi - (size_t)edit->lo);
        str_insert(result, (size_t)edit->lo, edit->text);
    }
    return true;
}

void java_gjf_edits_free(JavaGjfEdits *edits) {
    for (size_t i = 0; i < edits->len; ++i) str_free(&edits->items[i].text);
    array_free(edits);
}
