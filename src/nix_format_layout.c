// Greedy layout of nixfmt documents, including priority and transparent groups.
#include "nix_format_layout.h"

#include "base/array.h"

typedef struct Spacing {
    NixLayoutSpacing kind;
    int lines;
} Spacing;

typedef struct Segment {
    NixLayoutDoc doc;
    size_t index;
    const struct Segment *next;
} Segment;

typedef struct Stream {
    ARRAY(Segment) stack;
    const Segment *tail;
} Stream;

typedef struct Indent {
    int nest, offset;
} Indent;

typedef ARRAY(Indent) Indents;
typedef ARRAY(NixLayoutElem) Elements;

typedef struct Layout {
    int width, indent, column;
    Indents indents;  // offset stores the indentation column
    Str output;
} Layout;

int nix_layout_text_width(StrView text) {
    int width = 0;
    for (size_t i = 0; i < text.len; ++i) {
        if (((unsigned char)text.ptr[i] & 0xc0) != 0x80) ++width;
    }
    return width;
}

static Spacing merge_spacing(Spacing x, Spacing y) {
    if (y.kind < x.kind || (y.kind == x.kind && y.lines < x.lines)) {
        const Spacing tmp = x;
        x = y;
        y = tmp;
    }
    if (x.kind == NIX_BREAK && (y.kind == NIX_SOFTSPACE || y.kind == NIX_HARDSPACE)) return (Spacing){NIX_SPACE, 0};
    if (x.kind == NIX_SOFTBREAK && y.kind == NIX_HARDSPACE) return (Spacing){NIX_SOFTSPACE, 0};
    if (y.kind == NIX_NEWLINES) {
        if (x.kind == NIX_NEWLINES) y.lines += x.lines;
        else if (x.kind == NIX_EMPTYLINE) y.lines += 2;
        else if (x.kind != NIX_HARDSPACE) ++y.lines;
    }
    return y;
}

static const NixLayoutElem *stream_peek(Stream *stream) {
    for (;;) {
        if (stream->stack.len != 0) {
            Segment *top = &array_last(&stream->stack);
            if (top->index < top->doc.len) return &top->doc.items[top->index];
            --stream->stack.len;
        } else if (stream->tail) {
            const Segment *tail = stream->tail;
            array_push(&stream->stack, *tail);
            stream->tail = tail->next;
        } else {
            return NULL;
        }
    }
}

static void stream_next(Stream *stream) { ++array_last(&stream->stack).index; }

static void stream_enter(Stream *stream, const NixLayoutElem *group) {
    stream_next(stream);
    array_push(&stream->stack, ((Segment){.doc = group->kids}));
}

static Stream stream_copy(const Stream *source) {
    Stream copy = {.tail = source->tail};
    if (source->stack.len) {
        array_reserve(&copy.stack, source->stack.len);
        memcpy(copy.stack.items, source->stack.items, source->stack.len * sizeof(*copy.stack.items));
        copy.stack.len = source->stack.len;
    }
    return copy;
}

static Spacing read_spacing(Stream *stream, const NixLayoutElem *first) {
    Spacing sp = {first->sp, first->n};
    stream_next(stream);
    const NixLayoutElem *next;
    while ((next = stream_peek(stream)) && next->kind == NIX_LAYOUT_SPACING) {
        sp = merge_spacing(sp, (Spacing){next->sp, next->n});
        stream_next(stream);
    }
    return sp;
}

static bool fits(int indent, int columns, const Segment *segments, Str *text) {
    Stream stream = {.tail = segments};
    bool ok = false;
    while (columns >= 0) {
        const NixLayoutElem *e = stream_peek(&stream);
        if (!e) {
            ok = true;
            break;
        }
        if (e->kind == NIX_LAYOUT_GROUP) {
            stream_enter(&stream, e);
        } else if (e->kind == NIX_LAYOUT_TEXT) {
            stream_next(&stream);
            switch (e->tann) {
                case NIX_TEXT_REGULAR: {
                    const int width = nix_layout_text_width(e->text);
                    str_append(text, e->text);
                    indent -= width;
                    columns -= width;
                    break;
                }
                case NIX_TEXT_TRAILING_COMMENT:
                    if (indent == 0) str_push(text, ' ');
                    str_append(text, e->text);
                    break;
                case NIX_TEXT_COMMENT:
                    str_append(text, e->text);
                    break;
                case NIX_TEXT_TRAILING:
                    break;
            }
        } else {
            const Spacing sp = read_spacing(&stream, e);
            if (sp.kind >= NIX_HARDLINE) break;
            if (sp.kind != NIX_SOFTBREAK && sp.kind != NIX_BREAK) {
                str_push(text, ' ');
                --indent;
                --columns;
            }
        }
    }
    array_free(&stream.stack);
    return ok;
}

// Consumes a stream copy supplied by the caller.
static int first_line_width(Stream *stream) {
    int width = 0;
    const NixLayoutElem *e;
    while ((e = stream_peek(stream))) {
        if (e->kind == NIX_LAYOUT_GROUP) {
            stream_enter(stream, e);
        } else if (e->kind == NIX_LAYOUT_TEXT) {
            if (e->tann != NIX_TEXT_COMMENT && e->tann != NIX_TEXT_TRAILING_COMMENT)
                width += nix_layout_text_width(e->text);
            stream_next(stream);
        } else {
            if (read_spacing(stream, e).kind != NIX_HARDSPACE) break;
            ++width;
        }
    }
    array_free(&stream->stack);
    return width;
}

static int rest_width(const Segment *rest) {
    Stream stream = {.tail = rest};
    return first_line_width(&stream);
}

static bool first_line_fits(int target, int max_width, const Segment *rest) {
    Stream stream = {.tail = rest};
    int columns = max_width;
    Str text = STR_INIT;
    while (columns >= 0) {
        const NixLayoutElem *e = stream_peek(&stream);
        if (!e) break;
        if (e->kind == NIX_LAYOUT_TEXT) {
            if (e->tann == NIX_TEXT_REGULAR) columns -= nix_layout_text_width(e->text);
            stream_next(&stream);
        } else if (e->kind == NIX_LAYOUT_SPACING) {
            if (read_spacing(&stream, e).kind != NIX_HARDSPACE) break;
            --columns;
        } else {
            Stream after = stream_copy(&stream);
            stream_next(&after);
            const int tail_width = first_line_width(&after);
            const Segment group = {.doc = e->kids};
            str_clear(&text);
            if (fits(0, columns - tail_width, &group, &text)) {
                columns -= nix_layout_text_width(str_view(&text));
                stream_next(&stream);
            } else {
                stream_enter(&stream, e);
            }
        }
    }
    str_free(&text);
    array_free(&stream.stack);
    return columns >= 0 && max_width - columns <= target;
}

static Indent next_indent(const Segment *segments) {
    // The first group determines indentation, even if it contains no text.
    for (const Segment *segment = segments; segment; segment = segment->next) {
        for (size_t i = segment->index; i < segment->doc.len; ++i) {
            const NixLayoutElem *e = &segment->doc.items[i];
            if (e->kind == NIX_LAYOUT_TEXT) return (Indent){e->nest, e->offset};
            if (e->kind == NIX_LAYOUT_GROUP) {
                const Segment kids = {.doc = e->kids};
                return next_indent(&kids);
            }
        }
    }
    return (Indent){0};
}

static void repeat(Str *out, char c, int count) {
    if (count <= 0) return;
    const size_t n = (size_t)count;
    str_reserve(out, out->len + n);
    memset(out->ptr + out->len, c, n);
    out->len += n;
    out->ptr[out->len] = '\0';
}

static void put_text(Layout *layout, Indent indent, StrView text) {
    Indents *levels = &layout->indents;
    while (levels->len > 1 && indent.nest < array_last(levels).nest) --levels->len;
    const Indent last = array_last(levels);
    if (indent.nest > last.nest) {
        const int column = last.offset + (layout->column == 0 ? layout->indent : 0);
        array_push(levels, ((Indent){indent.nest, column}));
    }
    if (layout->column == 0) repeat(&layout->output, ' ', array_last(levels).offset + indent.offset);
    str_append(&layout->output, text);
    layout->column += nix_layout_text_width(text);
}

static void put_newline(Layout *layout, int count) {
    repeat(&layout->output, '\n', count);
    layout->column = 0;
}

static void render(Layout *layout, NixLayoutDoc doc, const Segment *rest);
static void render_one(Layout *layout, const NixLayoutElem *item, const Segment *rest);

static bool render_group(Layout *layout, NixLayoutDoc doc, const Segment *rest) {
    if (doc.len == 0) return true;
    const int available = layout->width - layout->column - rest_width(rest);
    const int last_nest = array_last(&layout->indents).nest;
    const int rest_nest = next_indent(rest).nest;

    Str text = STR_INIT;
    bool ok;
    if (layout->column == 0) {
        const NixLayoutElem *first = &doc.items[0];
        Segment head = {.doc = doc};
        Segment inner;
        const Segment *segments = &head;
        if (first->kind == NIX_LAYOUT_SPACING) {
            head.index = 1;
        } else if (first->kind == NIX_LAYOUT_GROUP && first->kids.len &&
                   first->kids.items[0].kind == NIX_LAYOUT_SPACING) {
            head.index = 1;
            inner = (Segment){first->kids, 1, &head};
            segments = &inner;
        }
        // When flattening the first child group, only its own content supplies indentation.
        const Segment indent_segment = {segments->doc, segments->index, NULL};
        const Indent indent = next_indent(&indent_segment);
        const int line_nest = last_nest + (indent.nest > last_nest ? layout->indent : 0);
        ok = fits(rest_nest > line_nest ? layout->indent : 0, available, segments, &text);
        if (ok) put_text(layout, indent, str_view(&text));
    } else {
        const Segment head = {.doc = doc};
        ok = fits((rest_nest > last_nest ? layout->indent : 0) - layout->column, available, &head, &text);
        if (ok) {
            str_append(&layout->output, str_view(&text));
            layout->column += nix_layout_text_width(str_view(&text));
        }
    }
    str_free(&text);
    return ok;
}

static void render(Layout *layout, NixLayoutDoc doc, const Segment *rest) {
    for (size_t i = 0; i < doc.len; ++i) {
        const Segment next = {doc, i + 1, rest};
        render_one(layout, &doc.items[i], &next);
    }
}

static NixLayoutDoc view_elements(const Elements *list) { return (NixLayoutDoc){list->items, list->len}; }

static Elements compact_shallow(NixLayoutDoc doc) {
    Elements result = ARRAY_INIT;
    for (size_t i = 0; i < doc.len; ++i) {
        NixLayoutElem e = doc.items[i];
        if (e.kind == NIX_LAYOUT_SPACING) {
            if (e.sp == NIX_SOFTBREAK || e.sp == NIX_BREAK) continue;
            if (e.sp == NIX_SPACE || e.sp == NIX_SOFTSPACE) e = (NixLayoutElem){.kind = NIX_LAYOUT_SPACING, .sp = NIX_HARDSPACE};
        }
        array_push(&result, e);
    }
    return result;
}

static bool render_priority(Layout *layout, NixLayoutDoc before, NixLayoutDoc priority,
                            NixLayoutDoc after, const Segment *rest) {
    const int saved_column = layout->column;
    const size_t saved_length = layout->output.len;
    Indents saved = ARRAY_INIT;
    array_reserve(&saved, layout->indents.len);
    memcpy(saved.items, layout->indents.items, layout->indents.len * sizeof(*saved.items));
    saved.len = layout->indents.len;

    const Segment after_segment = {after, 0, rest};
    const Segment priority_segment = {priority, 0, &after_segment};
    bool ok = render_group(layout, before, &priority_segment);
    if (ok) {
        Elements compact = compact_shallow(after);
        const Segment compact_segment = {view_elements(&compact), 0, rest};
        render(layout, priority, &compact_segment);
        array_free(&compact);
        ok = render_group(layout, after, rest);
    }
    if (!ok) {
        array_free(&layout->indents);
        layout->indents = saved;
        layout->column = saved_column;
        str_truncate(&layout->output, saved_length);
    } else {
        array_free(&saved);
    }
    return ok;
}

typedef struct PrioritySpan {
    size_t start, end;
} PrioritySpan;
typedef ARRAY(PrioritySpan) PrioritySpans;

static bool has_priority(NixLayoutDoc doc) {
    for (size_t i = 0; i < doc.len; ++i) {
        const NixLayoutElem *item = &doc.items[i];
        if (item->kind != NIX_LAYOUT_GROUP) continue;
        if (item->group == NIX_GROUP_PRIORITY ||
            (item->group == NIX_GROUP_TRANSPARENT && has_priority(item->kids))) return true;
    }
    return false;
}

static void priority_spans(NixLayoutDoc doc, Elements *flat, PrioritySpans *spans) {
    for (size_t i = 0; i < doc.len; ++i) {
        const NixLayoutElem *item = &doc.items[i];
        if (item->kind == NIX_LAYOUT_GROUP && item->group == NIX_GROUP_PRIORITY) {
            const size_t start = flat->len;
            for (size_t j = 0; j < item->kids.len; ++j) array_push(flat, item->kids.items[j]);
            array_push(spans, ((PrioritySpan){start, flat->len}));
        } else if (item->kind == NIX_LAYOUT_GROUP && item->group == NIX_GROUP_TRANSPARENT) {
            priority_spans(item->kids, flat, spans);
        } else {
            array_push(flat, *item);
        }
    }
}

static bool try_priorities(Layout *layout, NixLayoutDoc doc, const Segment *rest) {
    if (!has_priority(doc)) return false;
    Elements flat = ARRAY_INIT;
    PrioritySpans spans = ARRAY_INIT;
    priority_spans(doc, &flat, &spans);
    bool ok = false;
    for (size_t i = spans.len; i > 0; --i) {
        const PrioritySpan span = spans.items[i - 1];
        const NixLayoutElem *items = flat.items;
        const NixLayoutDoc before = {items, span.start};
        const NixLayoutDoc priority = {items ? items + span.start : NULL, span.end - span.start};
        const NixLayoutDoc after = {items ? items + span.end : NULL, flat.len - span.end};
        if (render_priority(layout, before, priority, after, rest)) {
            ok = true;
            break;
        }
    }
    array_free(&spans);
    array_free(&flat);
    return ok;
}

static void render_spacing(Layout *layout, Spacing spacing, const Segment *rest) {
    if (layout->column == 0) return;
    switch (spacing.kind) {
        case NIX_BREAK:
        case NIX_SPACE:
        case NIX_HARDLINE:
            put_newline(layout, 1);
            break;
        case NIX_EMPTYLINE:
            put_newline(layout, 2);
            break;
        case NIX_NEWLINES:
            put_newline(layout, spacing.lines);
            break;
        case NIX_SOFTBREAK:
            if (!first_line_fits(layout->width - layout->column, layout->width, rest)) put_newline(layout, 1);
            break;
        case NIX_SOFTSPACE:
        case NIX_HARDSPACE:
            if (spacing.kind == NIX_SOFTSPACE &&
                !first_line_fits(layout->width - layout->column - 1, layout->width, rest)) {
                put_newline(layout, 1);
            } else {
                str_push(&layout->output, ' ');
                ++layout->column;
            }
            break;
    }
}

static void render_one(Layout *layout, const NixLayoutElem *item, const Segment *rest) {
    switch (item->kind) {
        case NIX_LAYOUT_TEXT:
            if (item->tann == NIX_TEXT_TRAILING_COMMENT && layout->column == 2 &&
                next_indent(rest).nest > array_last(&layout->indents).nest) {
                str_push(&layout->output, ' ');
                str_append(&layout->output, item->text);
                layout->column += 1 + nix_layout_text_width(item->text);
            } else {
                put_text(layout, (Indent){item->nest, item->offset}, item->text);
            }
            break;
        case NIX_LAYOUT_SPACING:
            render_spacing(layout, (Spacing){item->sp, item->n}, rest);
            break;
        case NIX_LAYOUT_GROUP:
            if (render_group(layout, item->kids, rest)) break;
            if (item->group != NIX_GROUP_TRANSPARENT && try_priorities(layout, item->kids, rest)) break;
            render(layout, item->kids, rest);
            break;
    }
}

Str nix_layout_render(NixLayoutDoc doc, int width, int indent) {
    Layout layout = {.width = width, .indent = indent};
    array_push(&layout.indents, ((Indent){0}));
    const NixLayoutElem top = {.kind = NIX_LAYOUT_GROUP, .kids = doc};
    render_one(&layout, &top, NULL);
    array_free(&layout.indents);
    return layout.output;
}

static NixLayoutDoc arena_doc(Arena *arena, NixLayoutDoc doc);

bool nix_layout_compact(Arena *arena, NixLayoutDoc doc, const int *limit, NixLayoutDoc *out) {
    const Segment head = {.doc = doc};
    Stream stream = {.tail = &head};
    Elements flat = ARRAY_INIT;
    int remaining = limit ? *limit : 0;
    bool ok = false;
    while (!limit || remaining >= 0) {
        const NixLayoutElem *item = stream_peek(&stream);
        if (!item) {
            ok = true;
            break;
        }
        if (item->kind == NIX_LAYOUT_GROUP) {
            stream_enter(&stream, item);
            continue;
        }
        if (item->kind == NIX_LAYOUT_TEXT) {
            array_push(&flat, *item);
            if (limit) remaining -= nix_layout_text_width(item->text);
        } else {
            if (item->sp >= NIX_HARDLINE) break;
            if (item->sp != NIX_BREAK && item->sp != NIX_SOFTBREAK) {
                array_push(&flat, ((NixLayoutElem){.kind = NIX_LAYOUT_SPACING, .sp = NIX_HARDSPACE}));
                if (limit) --remaining;
            }
        }
        stream_next(&stream);
    }
    array_free(&stream.stack);
    *out = ok ? arena_doc(arena, view_elements(&flat)) : (NixLayoutDoc){0};
    array_free(&flat);
    return ok;
}

typedef struct GroupParts {
    NixLayoutDoc before, body, after;
} GroupParts;

static bool is_hard(const NixLayoutElem *item) {
    return item->kind == NIX_LAYOUT_SPACING && (item->sp == NIX_HARDSPACE || item->sp >= NIX_HARDLINE);
}

static bool is_comment(const NixLayoutElem *item) {
    if (item->kind == NIX_LAYOUT_TEXT)
        return item->tann == NIX_TEXT_COMMENT || item->tann == NIX_TEXT_TRAILING_COMMENT;
    if (item->kind != NIX_LAYOUT_GROUP) return false;
    for (size_t i = 0; i < item->kids.len; ++i) {
        const NixLayoutElem *child = &item->kids.items[i];
        if (!is_comment(child) && !is_hard(child)) return false;
    }
    return true;
}

static NixLayoutDoc arena_doc(Arena *arena, NixLayoutDoc doc) {
    if (doc.len == 0) return (NixLayoutDoc){0};
    NixLayoutElem *items = arena_calloc(arena, doc.len, sizeof(*items));
    memcpy(items, doc.items, doc.len * sizeof(*items));
    return (NixLayoutDoc){items, doc.len};
}

static NixLayoutDoc prepend(Arena *arena, NixLayoutElem item, NixLayoutDoc tail) {
    NixLayoutElem *items = arena_calloc(arena, tail.len + 1, sizeof(*items));
    items[0] = item;
    if (tail.len) memcpy(items + 1, tail.items, tail.len * sizeof(*items));
    return (NixLayoutDoc){items, tail.len + 1};
}

static GroupParts split_group(Arena *arena, NixLayoutGroup annotation, NixLayoutDoc doc) {
    const NixLayoutDoc fixed = nix_layout_fixup(arena, doc);
    if (fixed.len == 0) return (GroupParts){0};

    size_t first = 0;
    while (first < fixed.len && (is_hard(&fixed.items[first]) || is_comment(&fixed.items[first]))) ++first;
    size_t end = fixed.len;
    while (end > first && is_hard(&fixed.items[end - 1])) --end;

    GroupParts parts = {{fixed.items, first}, {fixed.items + first, end - first}, {fixed.items + end, fixed.len - end}};
    if (parts.body.len == 1 && parts.body.items[0].kind == NIX_LAYOUT_GROUP &&
        parts.body.items[0].group == annotation)
        parts.body = parts.body.items[0].kids;
    return parts;
}

// The pending document is reversed so prepending work is a push.
static void push_reverse(Elements *pending, NixLayoutDoc doc) {
    for (size_t i = doc.len; i > 0; --i) array_push(pending, doc.items[i - 1]);
}

static void fixup_into(Arena *arena, NixLayoutDoc doc, Elements *out) {
    Elements pending = ARRAY_INIT;
    push_reverse(&pending, doc);
    while (pending.len) {
        NixLayoutElem item = array_pop(&pending);
        NixLayoutElem *next = pending.len ? &array_last(&pending) : NULL;
        if (next && item.kind == NIX_LAYOUT_SPACING && next->kind == NIX_LAYOUT_SPACING) {
            const Spacing merged = merge_spacing((Spacing){item.sp, item.n}, (Spacing){next->sp, next->n});
            *next = (NixLayoutElem){.kind = NIX_LAYOUT_SPACING, .sp = merged.kind, .n = merged.lines};
            continue;
        }
        if (next && item.kind == NIX_LAYOUT_TEXT && next->kind == NIX_LAYOUT_TEXT && next->tann == item.tann) {
            const size_t end = pending.len;
            size_t len = item.text.len;
            while (pending.len) {
                const NixLayoutElem *part = &array_last(&pending);
                if (part->kind != NIX_LAYOUT_TEXT || part->tann != item.tann) break;
                len += part->text.len;
                --pending.len;
            }
            char *text = arena_alloc(arena, len);
            size_t used = item.text.len;
            if (used) memcpy(text, item.text.ptr, used);
            for (size_t i = end; i > pending.len; --i) {
                const StrView part = pending.items[i - 1].text;
                if (part.len) memcpy(text + used, part.ptr, part.len);
                used += part.len;
            }
            item.text = sv_make(text, len);
            array_push(&pending, item);
            continue;
        }
        if (next && item.kind == NIX_LAYOUT_SPACING && next->kind == NIX_LAYOUT_GROUP) {
            if (item.sp == NIX_HARDSPACE) {
                next->kids = prepend(arena, item, next->kids);
                continue;
            }
            NixLayoutElem group = array_pop(&pending);
            const GroupParts parts = split_group(arena, group.group, group.kids);
            if (!parts.body.len) {
                push_reverse(&pending, parts.after);
                push_reverse(&pending, parts.before);
                array_push(&pending, item);
                continue;
            }
            fixup_into(arena, prepend(arena, item, parts.before), out);
            group.kids = parts.body;
            array_push(out, group);
            push_reverse(&pending, parts.after);
            continue;
        }
        if (item.kind == NIX_LAYOUT_GROUP) {
            const GroupParts parts = split_group(arena, item.group, item.kids);
            if (!parts.body.len) {
                push_reverse(&pending, parts.after);
                push_reverse(&pending, parts.before);
                continue;
            }
            fixup_into(arena, parts.before, out);
            item.kids = parts.body;
            push_reverse(&pending, parts.after);
        }
        array_push(out, item);
    }
    array_free(&pending);
}

NixLayoutDoc nix_layout_fixup(Arena *arena, NixLayoutDoc doc) {
    Elements fixed = ARRAY_INIT;
    fixup_into(arena, doc, &fixed);
    const NixLayoutDoc result = arena_doc(arena, view_elements(&fixed));
    array_free(&fixed);
    return result;
}


void nix_layout_append(NixLayoutBuilder *builder, NixLayoutDoc suffix) {
    if (suffix.len == 0) return;
    const size_t need = builder->doc.len + suffix.len;
    NixLayoutElem *items;
    if (need > builder->capacity) {
        size_t capacity = builder->capacity * 2;
        if (capacity < need) capacity = need;
        items = arena_alloc(builder->arena, xmul(capacity, sizeof(*items)));
        if (builder->doc.len)
            memcpy(items, builder->doc.items, builder->doc.len * sizeof(*items));
        builder->capacity = capacity;
    } else {
        // An allocated builder only writes in its unoccupied tail.
        items = (NixLayoutElem *)builder->doc.items;
    }
    memmove(items + builder->doc.len, suffix.items, suffix.len * sizeof(*items));
    builder->doc = (NixLayoutDoc){items, need};
}

NixLayoutDoc nix_layout_nest(Arena *arena, NixLayoutDoc doc, int nest_delta, int offset_delta) {
    if (!doc.len) return (NixLayoutDoc){0};
    NixLayoutElem *items = arena_alloc(arena, xmul(doc.len, sizeof(*items)));
    for (size_t i = 0; i < doc.len; ++i) {
        items[i] = doc.items[i];
        if (items[i].kind == NIX_LAYOUT_GROUP) {
            items[i].kids = nix_layout_nest(arena, items[i].kids, nest_delta, offset_delta);
        } else if (items[i].kind == NIX_LAYOUT_TEXT) {
            items[i].nest += nest_delta;
            items[i].offset += offset_delta;
        }
    }
    return (NixLayoutDoc){items, doc.len};
}

static void dump_text(Str *out, StrView text) {
    str_push(out, '"');
    for (size_t i = 0; i < text.len; ++i) {
        const char c = text.ptr[i];
        if (c == '"' || c == '\\') str_push(out, '\\');
        if (c == '\n') str_append_cstr(out, "\\n");
        else str_push(out, c);
    }
    str_push(out, '"');
}

static void dump_doc(Str *out, NixLayoutDoc doc, int depth) {
    static const char *const text_names[] = {"RegularT", "Comment", "TrailingComment", "Trailing"};
    static const char *const spacing_names[] = {
        "Softbreak", "Break", "Hardspace", "Softspace", "Space", "Hardline", "Emptyline", "Newlines",
    };
    static const char *const group_names[] = {"RegularG", "Priority", "Transparent"};
    for (size_t i = 0; i < doc.len; ++i) {
        const NixLayoutElem *item = &doc.items[i];
        repeat(out, ' ', depth * 2);
        switch (item->kind) {
            case NIX_LAYOUT_TEXT:
                str_appendf(out, "Text %d %d %s ", item->nest, item->offset, text_names[item->tann]);
                dump_text(out, item->text);
                str_push(out, '\n');
                break;
            case NIX_LAYOUT_SPACING:
                str_appendf(out, "Spacing %s", spacing_names[item->sp]);
                if (item->sp == NIX_NEWLINES) str_appendf(out, " %d", item->n);
                str_push(out, '\n');
                break;
            case NIX_LAYOUT_GROUP:
                str_appendf(out, "Group %s\n", group_names[item->group]);
                dump_doc(out, item->kids, depth + 1);
                break;
        }
    }
}

Str nix_layout_dump(NixLayoutDoc doc) {
    Str out = STR_INIT;
    dump_doc(&out, doc, 0);
    return out;
}
