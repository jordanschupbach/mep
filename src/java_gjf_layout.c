// Document layout from google-java-format 1.36.1.
// Copyright 2015 Google Inc. Licensed under the Apache License, Version 2.0.

#include "java_gjf_layout.h"

#include "java_gjf_comments.h"
#include "java_gjf_input.h"

enum { MAX_LINE_WIDTH = 1000 };
static const JavaGjfRange empty_range = {-1, -1};

int java_gjf_indent_value(const JavaGjfIndent *indent) {
    while (indent->cond) indent = indent->cond->taken ? indent->then_indent : indent->else_indent;
    return indent->n;
}

void java_gjf_record_break(JavaGjfBreakTag *tag, bool broken) {
    tag->recorded = true;
    tag->taken = broken;
}

void java_gjf_doc_free(JavaGjfDoc *doc) {
    array_free(&doc->children);
    str_free(&doc->flat);
    str_free(&doc->rewritten);
}

void java_gjf_doc_add(JavaGjfDoc *parent, JavaGjfDoc *child) {
    array_push(&parent->children, child);
}

static int width_of(JavaGjfDoc *const *children, size_t begin, size_t end) {
    int width = 0;
    for (size_t i = begin; i < end; ++i) {
        width += java_gjf_doc_width(children[i]);
        if (width >= MAX_LINE_WIDTH) return MAX_LINE_WIDTH;
    }
    return width;
}

static bool missing_comment_space(const JavaGjfDoc *doc) {
    return sv_starts_with(doc->value, SV_LIT("//")) && !sv_starts_with(doc->original, SV_LIT("// "));
}

static int trivia_width(const JavaGjfDoc *doc) {
    int newline = java_gjf_first_break(doc->original);
    if (!sv_starts_with(doc->value, SV_LIT("//")) && !sv_starts_with(doc->value, SV_LIT("/*")))
        return newline >= 0 ? MAX_LINE_WIDTH : doc->length16;
    if (newline > 0) return java_gjf_utf16_length(sv_sub(doc->original, 0, (size_t)newline));
    if (missing_comment_space(doc)) return doc->length16 + 1;
    Str parameter = java_gjf_parameter_comment(doc->value, doc->original);
    int width = parameter.len ? java_gjf_utf16_length(str_view(&parameter)) : doc->length16;
    str_free(&parameter);
    return width;
}

int java_gjf_doc_width(JavaGjfDoc *doc) {
    if (doc->width_ready) return doc->width;
    switch (doc->kind) {
    case JAVA_GJF_LEVEL:
        doc->width = width_of(doc->children.items, 0, doc->children.len);
        break;
    case JAVA_GJF_TOKEN:
        doc->width = java_gjf_contains_breaks(doc->original) ? MAX_LINE_WIDTH : doc->length16;
        break;
    case JAVA_GJF_SPACE:
        doc->width = 1;
        break;
    case JAVA_GJF_BREAK:
        doc->width = doc->mode == JAVA_GJF_FORCED ? MAX_LINE_WIDTH : java_gjf_utf16_length(doc->original);
        break;
    case JAVA_GJF_TRIVIA:
        doc->width = trivia_width(doc);
        break;
    }
    doc->width_ready = true;
    return doc->width;
}

StrView java_gjf_doc_flat(JavaGjfDoc *doc) {
    switch (doc->kind) {
    case JAVA_GJF_TOKEN:
    case JAVA_GJF_BREAK:
        return doc->original;
    case JAVA_GJF_SPACE:
        return SV_LIT(" ");
    case JAVA_GJF_LEVEL:
        if (!doc->flat_ready)
            for (size_t i = 0; i < doc->children.len; ++i)
                str_append(&doc->flat, java_gjf_doc_flat(doc->children.items[i]));
        break;
    case JAVA_GJF_TRIVIA:
        if (!doc->flat_ready) {
            if (missing_comment_space(doc)) {
                str_append_cstr(&doc->flat, "// ");
                str_append(&doc->flat, sv_tail(doc->original, 2));
            } else {
                doc->flat = java_gjf_parameter_comment(doc->value, doc->original);
                if (!doc->flat.len) str_set(&doc->flat, doc->original);
            }
        }
        break;
    }
    doc->flat_ready = true;
    return str_view(&doc->flat);
}

JavaGjfRange java_gjf_doc_range(JavaGjfDoc *doc) {
    if (doc->range_ready) return doc->range;
    JavaGjfRange range = empty_range;
    if (doc->kind == JAVA_GJF_TOKEN || doc->kind == JAVA_GJF_TRIVIA)
        range = (JavaGjfRange){doc->index, doc->index + 1};
    for (size_t i = 0; i < doc->children.len; ++i) {
        JavaGjfRange child = java_gjf_doc_range(doc->children.items[i]);
        if (child.lo >= child.hi) continue;
        if (range.lo >= range.hi) {
            range = child;
        } else {
            if (child.lo < range.lo) range.lo = child.lo;
            if (child.hi > range.hi) range.hi = child.hi;
        }
    }
    doc->range = range;
    doc->range_ready = true;
    return range;
}

JavaGjfLayoutState java_gjf_break_at(JavaGjfDoc *doc,
                                    JavaGjfLayoutState state, int last_indent, bool broken) {
    if (doc->tag) java_gjf_record_break(doc->tag, broken);
    doc->broken = broken;
    if (broken) {
        int indent = last_indent + java_gjf_indent_value(doc->indent);
        doc->new_indent = indent > 0 ? indent : 0;
        state.column = doc->new_indent;
    } else {
        doc->new_indent = -1;
        state.column += java_gjf_utf16_length(doc->original);
    }
    return state;
}

static int broken_column(JavaGjfDoc *doc, const JavaGjfLayout *layout, int max_width,
                         JavaGjfLayoutState state) {
    JavaGjfDoc *separator = NULL;
    size_t start = 0;
    for (;;) {
        size_t end = start;
        while (end < doc->children.len && doc->children.items[end]->kind != JAVA_GJF_BREAK) ++end;
        int width = width_of(doc->children.items, start, end);
        if (separator) {
            bool broken = separator->mode == JAVA_GJF_UNIFIED || state.must_break ||
                          state.column + java_gjf_doc_width(separator) + width > max_width;
            state = java_gjf_break_at(separator, state, state.last_indent, broken);
        }
        bool enough_room = state.column + width <= max_width;
        state.must_break = false;
        for (size_t i = start; i < end; ++i)
            state = java_gjf_doc_breaks(doc->children.items[i], layout, max_width, state);
        if (!enough_room) state.must_break = true;
        if (end == doc->children.len) return state.column;
        separator = doc->children.items[end];
        start = end + 1;
    }
}

JavaGjfLayoutState java_gjf_doc_breaks(JavaGjfDoc *doc, const JavaGjfLayout *layout,
                                      int max_width, JavaGjfLayoutState state) {
    switch (doc->kind) {
    case JAVA_GJF_LEVEL: {
        int width = java_gjf_doc_width(doc);
        if (state.column + width <= max_width) {
            doc->one_line = true;
            state.column += width;
        } else {
            int indent = state.indent + java_gjf_indent_value(doc->indent);
            JavaGjfLayoutState inner = {indent, indent, state.column, false};
            state.column = broken_column(doc, layout, max_width, inner);
        }
        break;
    }
    case JAVA_GJF_TOKEN:
        state.column += java_gjf_contains_breaks(doc->original) ? MAX_LINE_WIDTH : doc->length16;
        break;
    case JAVA_GJF_SPACE:
        ++state.column;
        break;
    case JAVA_GJF_TRIVIA: {
        str_free(&doc->rewritten);
        doc->rewritten = java_gjf_rewrite_comment(doc->value, doc->original, layout->separator,
                                                  state.column, layout->format_javadoc);
        StrView text = str_view(&doc->rewritten);
        int last = 0;
        for (size_t i = 0; i < text.len; ++i) {
            int newline = java_gjf_newline_at(text, i);
            if (newline > 0) {
                i += (size_t)newline - 1;
                last = (int)i + 1;
            }
        }
        state.column += java_gjf_utf16_length(sv_tail(text, (size_t)last));
        break;
    }
    case JAVA_GJF_BREAK:
        break;
    }
    return state;
}

void java_gjf_doc_write(JavaGjfDoc *doc, JavaGjfOutput *out, const JavaGjfInput *input) {
    if (doc->kind == JAVA_GJF_LEVEL && !doc->one_line) {
        for (size_t i = 0; i < doc->children.len; ++i)
            java_gjf_doc_write(doc->children.items[i], out, input);
        return;
    }
    if (doc->kind == JAVA_GJF_BREAK && doc->broken) {
        java_gjf_output_append(out, input, SV_LIT("\n"), empty_range);
        java_gjf_output_indent(out, (size_t)doc->new_indent);
        return;
    }
    StrView text = doc->kind == JAVA_GJF_TRIVIA ? str_view(&doc->rewritten) : java_gjf_doc_flat(doc);
    java_gjf_output_append(out, input, text, java_gjf_doc_range(doc));
}
