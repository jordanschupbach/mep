// Formatting whitespace, comments and directives. See csharp_format_internal.h.
#include "csharp_format_internal.h"
#include "csharp_format_trivia_analysis.h"

typedef struct {
    CsLayout *layout;
    CsTriviaData *source;
    CsPositionedTriviaRange left, right;
    size_t count;
} TriviaList;
typedef struct {
    CsSyntaxKind kind;
    CsGreenText text;
} OutputItem;
typedef ARRAY(OutputItem) OutputItems;
typedef ARRAY(CsTextSpan) Spans;
typedef struct {
    TriviaList list;
    CsFormatLineColumn initial;
    int spaces, indentation;
    bool succeeded;
    const CsPositionedTrivia *next;
    OutputItems changes;
} Rewrite;

static int nonnegative(int n) {
    return n > 0 ? n : 0;
}
static int start_of(const CsPositionedTrivia *t) {
    return t->position + (t->structure ? cs_green_trivia_width(t->green, false) : 0);
}
static TriviaList trivia_list(CsLayout *e, CsTriviaData *src) {
    TriviaList list = {.layout = e, .source = src};
    if (src->left) list.left = src->left->trailing;
    if (src->right) list.right = src->right->leading;
    list.count = list.left.count + list.right.count;
    return list;
}
static const CsPositionedTrivia *at(const TriviaList *list, size_t i) {
    return i < list->left.count ? list->left.items + i : list->right.items + (i - list->left.count);
}
static bool skipped(const TriviaList *list) {
    for (size_t i = 0; i < list->count; i++) {
        CsSyntaxKind k = at(list, i)->green->kind;
        if (k == CS_SYNTAX_KIND_SkippedTokensTrivia || k == CS_SYNTAX_KIND_PreprocessingMessageTrivia) return true;
    }
    return false;
}
static CsFormatTriviaView view(const void *data, size_t index) {
    const TriviaList *l = data;
    const CsPositionedTrivia *t = at(l, index);
    CsSyntaxKind k = t->green->kind;
    CsGreenText text = {0};
    if (k == CS_SYNTAX_KIND_WhitespaceTrivia || k == CS_SYNTAX_KIND_DisabledTextTrivia)
        text = fmt_trivia_text(l->layout->tree, t);
    return (CsFormatTriviaView){k, text.data, text.size, t};
}
static CsFormatTriviaView output_view(const void *data, size_t index) {
    const OutputItem *item = (const OutputItem *)data + index;
    return (CsFormatTriviaView){item->kind, item->text.data, item->text.size, NULL};
}
static CsFormatToken next_doc(CsFormatToken t) {
    return cs_tree_step_token_with_width(&cs_tree_node_reader, t, 1, true);
}
static int base_indent(const void *data, const void *t) {
    return fmt_base_indent(((const TriviaList *)data)->layout, start_of(t));
}
static bool doc_indent(const void *data, const void *trivia, int indentation) {
    CsLayout *e = ((const TriviaList *)data)->layout;
    const CsPositionedTrivia *t = trivia;
    bool saw_first = false;
    CsFormatToken last = fmt_last_token(t->structure, true);
    for (CsFormatToken tok = fmt_first_token(t->structure, true); tok; tok = next_doc(tok)) {
        for (size_t i = 0; i < tok->leading.count; i++) {
            const CsPositionedTrivia *x = tok->leading.items + i;
            if (x->green->kind != CS_SYNTAX_KIND_DocumentationCommentExteriorTrivia) continue;
            if (saw_first) {
                CsGreenText text = fmt_trivia_text(e->tree, x);
                if (!cs_format_doc_exterior_aligned(text.data, text.size, e->options->tab_size, indentation))
                    return true;
            }
            saw_first = true;
            break;
        }
        if (tok == last) break;
    }
    return false;
}
static bool needs_format(const TriviaList *l) {
    static const CsFormatShapeOps ops = {view, base_indent, doc_indent};
    const CsTriviaData *t = l->source;
    CsTextSpan span = {cs_span(t->left).end, t->right ? fmt_span_start(t->right) : cs_span(t->left).end};
    if (cs_format_context_suppressed(l->layout->context, span, false)) return false;
    bool multi = t->state.line_breaks > 0;
    const CsLineOptions *o = l->layout->options;
    return (multi && o->use_tabs) || cs_format_trivia_needs_format(l, &ops, l->count, multi, !t->left, o->tab_size);
}
static void append_comment(void *data, const char16_t *text, size_t n) {
    cs_buffer_append(data, (CsGreenText){text, n});
}
static void exteriors(Spans *spans, CsPositionedTriviaRange range) {
    for (size_t i = 0; i < range.count; i++) {
        const CsPositionedTrivia *v = range.items + i;
        if (v->green->kind == CS_SYNTAX_KIND_DocumentationCommentExteriorTrivia)
            array_push(spans, ((CsTextSpan){v->position, v->position + v->green->full_width}));
    }
}
static CsGreenText comment_text(Rewrite *r, const CsPositionedTrivia *t, int column) {
    CsLayout *e = r->list.layout;
    CsGreenText text = fmt_trivia_text(e->tree, t);
    const CsLineOptions *o = e->options;
    CsSyntaxKind k = t->green->kind;
    bool force = k == CS_SYNTAX_KIND_SingleLineDocumentationCommentTrivia;
    if (t->structure && !force && k != CS_SYNTAX_KIND_MultiLineDocumentationCommentTrivia) {
        if (k == CS_SYNTAX_KIND_SkippedTokensTrivia) {
            r->succeeded = false;
            return text;
        }
        return fmt_structured(e, t, r->initial.column, NULL);
    }
    if (!t->structure && k != CS_SYNTAX_KIND_MultiLineCommentTrivia) return text;
    int delta = 0;
    if (force) {
        if (!cs_format_doc_has_multiple_lines(text.data, text.size)) return text;
    } else {
        CsTriviaData *src = r->list.source;
        int start = src->left ? cs_span(src->left).end : cs_full_span(e->root).start;
        CsGreenText prefix = cs_text_slice(src->text, 0, (size_t)nonnegative(t->position - start));
        CsFormatLineDelta d = cs_format_trivia_delta(prefix.data, prefix.size, r->initial.column, o->tab_size);
        delta = column - cs_format_apply_line_delta(r->initial, d).column;
        if (!delta) return text;
    }
    CsTextBuffer out = {0};
    CsFormatCommentOptions options = {o->use_tabs, o->tab_size, o->new_line.data, o->new_line.size};
    if (t->structure) {
        Spans spans = {0};
        CsFormatToken last = fmt_last_token(t->structure, true);
        for (CsFormatToken tok = fmt_first_token(t->structure, true); tok; tok = next_doc(tok)) {
            exteriors(&spans, tok->leading);
            exteriors(&spans, tok->trailing);
            if (tok == last) break;
        }
        cs_format_rewrite_doc_exteriors(text.data, text.size, t->position, cs_span(t->structure), spans.items,
                                        spans.len, force, column, delta, &options, append_comment, &out);
        array_free(&spans);
    } else
        cs_format_reindent_comment(text.data, text.size, delta, &options, append_comment, &out);
    return cs_buffer_text(out);
}

static bool implicit_break(const void *data) {
    const CsPositionedTrivia *t = data;
    CsFormatToken last = fmt_last_token(t->structure, true);
    if (last)
        for (size_t i = 0; i < last->trailing.count; ++i)
            if (last->trailing.items[i].green->kind == CS_SYNTAX_KIND_EndOfLineTrivia) return true;
    return false;
}
static bool newline_rule(const void *data) {
    const Rewrite *r = data;
    CsTriviaData *t = r->list.source;
    return fmt_get_adjust_new_lines_operation(r->list.layout->tree, t->left, t->right).valid;
}
static bool directive_at(const void *data, int position, CsFormatDirectiveTrivia *result) {
    const Rewrite *r = data;
    const CsPositionedTrivia *t = fmt_find_trivia(r->list.layout->tree, position);
    if (!t) return false;
    bool branch = fmt_is(t->structure, kBranchingDirective);
    *result = (CsFormatDirectiveTrivia){t->green->kind, t->position, branch,
                                        branch && (t->structure->green->bool_fields & 1) != 0};
    return true;
}
static bool region_indent(const void *data, int *indent) {
    const Rewrite *r = data;
    if (!r->next || !r->next->structure) return false;
    CsLayout *e = r->list.layout;
    CsFormatToken region = cs_format_index_region(e->tree->index, r->next->structure);
    if (!region) return false;
    *indent = fmt_base_indent(e, fmt_span_start(region));
    return true;
}
static bool only_space(const CsTriviaData *src, int start, int end) {
    for (int i = start - cs_span(src->left).end; i < end - start; ++i) {
        if (i < 0 || (size_t)i >= src->text.size) break;
        if (!cs_format_dotnet_whitespace(src->text.data[i])) return false;
    }
    return true;
}
static CsFormatTriviaRule rule_between(Rewrite *r, const CsPositionedTrivia *a, const CsPositionedTrivia *b,
                                       CsFormatLineDelta existing, bool implicit) {
    static const CsFormatTriviaRuleOps ops = {newline_rule, directive_at, region_indent};
    CsLayout *e = r->list.layout;
    CsTriviaData *t = r->list.source;
    bool edge = ((!t->left || !t->right) && (!a || !b)) || (!b && cs_kind(t->right) == CS_SYNTAX_KIND_EndOfFileToken);
    r->next = b;
    CsFormatTriviaRule rule = cs_format_trivia_base_rule(
        a ? a->green->kind : CS_SYNTAX_KIND_None, b ? b->green->kind : CS_SYNTAX_KIND_None, edge, t->left != NULL,
        b ? b->position : 0, existing, implicit, r->spaces, &r->succeeded, &ops, r);
    CsFormatToken left = a ? fmt_last_token(a->structure, true) : t->left;
    CsFormatToken right = b ? fmt_first_token(b->structure, true) : t->right;
    if (!left || !right) return rule;
    if (a && !only_space(t, cs_span(left).end, cs_full_span(left).end)) return rule;
    if (b && !only_space(t, cs_full_span(right).start, fmt_span_start(right))) return rule;
    CsFormatLines lines = fmt_get_adjust_new_lines_operation(e->tree, left, right);
    bool same = lines.valid && lines.option == CS_FORMAT_FORCE_LINES_IF_SINGLE && fmt_same_line(e, left, right, false);
    if (cs_format_trivia_overlay_lines(&rule, &lines, existing.lines, same)) {
        CsFormatSpaces spaces = fmt_get_adjust_spaces_operation(left, right);
        cs_format_trivia_overlay_spaces(&rule, &spaces);
    }
    return rule;
}
static CsGreenText whitespace(int tabs, int spaces) {
    size_t count = (size_t)nonnegative(tabs) + (size_t)nonnegative(spaces);
    if (!count) return (CsGreenText){0};
    char16_t *text = cs_node_alloc(count * sizeof(*text), alignof(char16_t));
    for (size_t i = 0; i < count; i++)
        text[i] = i < (size_t)nonnegative(tabs) ? u'\t' : u' ';
    return (CsGreenText){text, count};
}
static void add_line(void *data) {
    Rewrite *r = data;
    array_push(&r->changes, ((OutputItem){CS_SYNTAX_KIND_EndOfLineTrivia, r->list.layout->options->new_line}));
}
static void add_indent(void *data, int tabs, int spaces) {
    Rewrite *r = data;
    array_push(&r->changes, ((OutputItem){CS_SYNTAX_KIND_WhitespaceTrivia, whitespace(tabs, spaces)}));
}
static int indentation(const void *data, int position) {
    return fmt_base_indent(data, position);
}
static CsFormatLineColumn rewrite_pair(void *data, CsFormatLineColumn before, const void *left,
                                       CsFormatLineDelta existing, const void *right, bool implicit) {
    Rewrite *r = data;
    CsLayout *e = r->list.layout;
    const CsLineOptions *o = e->options;
    const CsPositionedTrivia *a = left, *b = right;
    CsTriviaData *t = r->list.source;
    CsFormatLineColumn after = before;
    if (a) {
        CsGreenText text = comment_text(r, a, before.column);
        array_push(&r->changes, ((OutputItem){a->green->kind, text}));
        after = cs_format_apply_line_delta(before,
                                           cs_format_trivia_delta(text.data, text.size, before.column, o->tab_size));
    }
    CsFormatTriviaRule rule = rule_between(r, a, b, existing, implicit);
    int pos = b ? start_of(b) : t->right ? fmt_span_start(t->right) : cs_full_span(e->root).end;
    bool missing = (!a && cs_is_missing(t->left)) || (!b && cs_is_missing(t->right));
    CsFormatLineDelta delta = cs_format_apply_trivia_rule(
        before, after, existing, rule, missing, b ? nonnegative(r->indentation) : r->spaces, pos, indentation, e);
    cs_format_emit_trivia_whitespace(after.column, delta.lines, delta.spaces, o->use_tabs, o->tab_size, r, add_line,
                                     add_indent);
    return cs_format_apply_line_delta(after, delta);
}

static CsTriviaData *new_data(CsFormatTriviaKind type, int lines, int spaces, CsTriviaData *original) {
    CsTriviaData *t = cs_node_alloc(sizeof *t, alignof(CsTriviaData));
    t->state = (CsFormatTriviaState){type, lines, spaces};
    t->original = original;
    return t;
}
static CsTriviaData *rewrite(TriviaList list, int lines, int spaces) {
    static const CsFormatTriviaRewriteOps ops = {view, implicit_break, rewrite_pair};
    CsLayout *e = list.layout;
    CsTriviaData *src = list.source;
    const CsLineOptions *o = e->options;
    CsGreenText text = src->text, first = fmt_token_text(src->left);
    int initial = src->left ? fmt_current_column(e, src->left) : 0;
    CsFormatLineDelta delta = cs_format_trivia_delta(first.data, first.size, initial, o->tab_size);
    Rewrite r = {.list = list,
                 .initial = {0, initial + delta.spaces, delta.whitespace_only},
                 .spaces = nonnegative(spaces),
                 .indentation = -1,
                 .succeeded = true};
    lines = nonnegative(lines);
    if (lines > 0)
        r.indentation = cs_format_trivia_indentation(text.data, text.size, r.initial.column, o->tab_size, r.spaces);
    CsFormatLineColumn end = cs_format_rewrite_trivia(&r, &ops, list.count, r.initial, o->tab_size);
    CsTriviaData *result = new_data(CS_FORMAT_FORMATTED_COMPLEX, lines, r.spaces, NULL);
    result->changed = r.succeeded;
    if (r.succeeded) {
        size_t extra_at = 0;
        if (end.line < lines)
            extra_at = cs_format_extra_line_position(cs_format_trivia_first_line_blank(text.data, text.size),
                                                     r.changes.len, r.changes.items, output_view);
        CsTextBuffer out = {0};
        for (size_t i = 0; i <= r.changes.len; ++i) {
            if (i == extra_at)
                for (int j = end.line; j < lines; j++)
                    cs_buffer_append(&out, o->new_line);
            if (i < r.changes.len) cs_buffer_append(&out, r.changes.items[i].text);
        }
        result->text = cs_buffer_text(out);
    } else
        result->text = src->text;
    array_free(&r.changes);
    return result;
}
static void measure(CsLayout *e, CsGreenText text, CsFormatToken left, int *lines, int *spaces) {
    CsGreenText previous = fmt_token_text(left);
    int initial = left && !cs_format_has_line_break(text.data, text.size) ? fmt_original_column(e, left) : 0;
    cs_format_measure_trivia(text.data, text.size, previous.data, previous.size, initial, e->options->tab_size, lines,
                             spaces);
}
CsTriviaData *fmt_adjust(CsLayout *e, CsTriviaData *t, CsFormatTriviaAction action, int lines, int spaces) {
    if (t->state.type == CS_FORMAT_WHITESPACE || t->state.type == CS_FORMAT_MODIFIED_WHITESPACE) {
        int original_lines = action == CS_FORMAT_CHANGE_LINES ? lines : t->state.line_breaks;
        if (action == CS_FORMAT_CHANGE_INDENTATION) lines = t->state.line_breaks;
        if (action == CS_FORMAT_CHANGE_SPACES) lines = 0;
        switch (cs_format_whitespace_change(&t->state, t->original ? &t->original->state : NULL, lines, spaces,
                                            original_lines)) {
            case CS_FORMAT_TRIVIA_REUSE_ORIGINAL: return t->original;
            case CS_FORMAT_TRIVIA_REPLACE: return new_data(CS_FORMAT_MODIFIED_WHITESPACE, lines, spaces, t);
            default: return t;
        }
    }
    if (t->state.type == CS_FORMAT_MODIFIED_COMPLEX) t = t->original;
    if (t->state.type != CS_FORMAT_COMPLEX || action == CS_FORMAT_CHANGE_SPACES) return t;
    if (action == CS_FORMAT_CHANGE_LINES) {
        switch (cs_format_complex_line_change(&t->state, lines)) {
            case CS_FORMAT_TRIVIA_REPLACE: return new_data(CS_FORMAT_MODIFIED_COMPLEX, lines, spaces, t);
            case CS_FORMAT_TRIVIA_REINDENT: break;
            default: return t;
        }
    }
    if (!cs_format_complex_reindent(&t->state, spaces)) return t;
    TriviaList list = trivia_list(e, t);
    if (skipped(&list)) return t;
    CsTriviaData *formatted = rewrite(list, t->state.line_breaks, spaces);
    measure(e, formatted->text, t->left, &lines, &spaces);
    return new_data(CS_FORMAT_MODIFIED_COMPLEX, lines, spaces, t);
}
void fmt_finish_trivia(CsLayout *e, CsTriviaData *t, int pair) {
    CsTriviaData *result;
    int lines = nonnegative(t->state.line_breaks), spaces = nonnegative(t->state.spaces);
    if (t->state.type == CS_FORMAT_MODIFIED_WHITESPACE) {
        result = new_data(CS_FORMAT_FORMATTED_WHITESPACE, lines, spaces, NULL);
        result->changed = true;
        if (lines) {
            CsTextBuffer out = {0};
            for (int i = 0; i < lines; ++i)
                cs_buffer_append(&out, e->options->new_line);
            int tabs, rest;
            cs_format_indentation(spaces, e->options->use_tabs, e->options->tab_size, &tabs, &rest);
            cs_buffer_append(&out, whitespace(tabs, rest));
            result->text = cs_buffer_text(out);
        } else
            result->text = whitespace(0, spaces);
    } else if (t->state.type == CS_FORMAT_COMPLEX || t->state.type == CS_FORMAT_MODIFIED_COMPLEX) {
        TriviaList list = trivia_list(e, t->original ? t->original : t);
        if (skipped(&list) || (!t->original && !needs_format(&list))) return;
        result = rewrite(list, lines, spaces);
    } else
        return;
    cs_format_pair_set_change(&e->cache, pair, result);
}
static void analyze(const CsFormatTree *tree, CsPositionedTriviaRange range, CsFormatTriviaAnalysis *r) {
    for (size_t i = 0; i < range.count; ++i) {
        const CsPositionedTrivia *t = range.items + i;
        CsSyntaxKind k = t->green->kind;
        CsGreenText text = k == CS_SYNTAX_KIND_WhitespaceTrivia ? fmt_trivia_text(tree, t) : (CsGreenText){0};
        cs_format_analyze_trivia(r, k, text.data, text.size);
    }
}
static CsTriviaData *cached_space(CsLayout *e, int lines, int spaces) {
    CsTriviaData **entry = NULL;
    if (!lines && spaces >= 0 && spaces < 10) entry = &e->spaces[spaces];
    int size = e->options->indentation_size;
    if (lines > 0 && lines <= 5 && spaces >= 0 && spaces % size == 0 && spaces / size < 20)
        entry = &e->indents[lines - 1][spaces / size];
    if (entry && *entry) return *entry;
    CsTriviaData *t = new_data(CS_FORMAT_WHITESPACE, lines, spaces, NULL);
    if (entry) *entry = t;
    return t;
}
CsTriviaData *fmt_create_trivia(CsLayout *e, CsFormatToken a, CsFormatToken b) {
    if ((!a || !a->trailing.count) && (!b || !b->leading.count)) return cached_space(e, 0, 0);
    CsFormatTriviaAnalysis analysis = {0};
    if (a && b && cs_is_missing(a) && !fmt_full_width(a)) {
        for (CsFormatToken current = a; current;) {
            current = fmt_step(e->tree, current, -1, true);
            if (!fmt_full_width(current)) continue;
            if (current->trailing.count &&
                current->trailing.items[current->trailing.count - 1].green->kind == CS_SYNTAX_KIND_EndOfLineTrivia)
                analysis.line_breaks = 1;
            break;
        }
    } else if (a)
        analyze(e->tree, a->trailing, &analysis);
    if (b) analyze(e->tree, b->leading, &analysis);
    CsFormatWhitespacePlan plan = cs_format_whitespace_plan(&analysis, e->options->tab_size, e->options->use_tabs);
    switch (plan.kind) {
        case CS_FORMAT_TRIVIA_SPACES: return cached_space(e, 0, plan.columns);
        case CS_FORMAT_TRIVIA_EXPAND_TABS: {
            int initial = a ? fmt_original_column(e, a) + fmt_width(a) : 0;
            CsGreenText snippet = fmt_between(e, a, b);
            int spaces = cs_format_expand_tabs(snippet.data, e->options->tab_size, initial, (int)snippet.size);
            return new_data(CS_FORMAT_MODIFIED_WHITESPACE, analysis.line_breaks, spaces, NULL);
        }
        case CS_FORMAT_TRIVIA_INDENT:
            return plan.as_is ? cached_space(e, analysis.line_breaks, plan.columns)
                              : new_data(CS_FORMAT_MODIFIED_WHITESPACE, analysis.line_breaks, plan.columns, NULL);
        case CS_FORMAT_TRIVIA_COMPLEX: break;
    }
    CsTriviaData *t = new_data(CS_FORMAT_COMPLEX, 0, 0, NULL);
    t->left = a;
    t->right = b;
    t->text = fmt_between(e, a, b);
    measure(e, t->text, a, &t->state.line_breaks, &t->state.spaces);
    return t;
}
