// Roslyn formatting engine. See csharp_format_internal.h for attribution.
#include "csharp_format_internal.h"

typedef struct {
    CsLayout layout;
    CsIndents indents;
    CsAnchors anchors;
    CsSuppressions suppressions;
    ARRAY(CsFormatToken) nested;
    ARRAY(CsFormatPairOps) pairs;
} LayoutRun;

CsGreenText fmt_between(const CsLayout *e, CsFormatToken a, CsFormatToken b) {
    int start = a ? cs_span(a).end : cs_full_span(b).start;
    int end = b ? cs_span(b).start : cs_full_span(a).end;
    return cs_source_slice(e->tree->syntax, (CsTextSpan){start, end});
}
int fmt_original_column(const void *data, CsFormatToken t) {
    const CsLayout *e = data;
    return cs_format_original_column(e->tree->syntax->source.text, fmt_span_start(t), e->options->tab_size);
}
static CsFormatTokenData token_data(const CsLayout *e, CsFormatToken token) {
    return (CsFormatTokenData){cs_format_index_token(e->index, token), token};
}
static CsFormatToken adjacent(const void *data, CsFormatToken t, int step) {
    return fmt_step(data, t, step, true);
}
static CsFormatTokenData previous(const void *data, CsFormatTokenData current) {
    const CsLayout *e = data;
    return cs_format_stream_step(e->tokens, e->count, current, -1, e->tree, adjacent);
}
static void *create_pair(const void *data, int index) {
    CsLayout *e = (CsLayout *)data;
    return fmt_create_trivia(e, e->tokens[index], e->tokens[index + 1]);
}
static CsTriviaData *pair_trivia(const CsLayout *e, int pair, bool original) {
    if (!original) {
        CsTriviaData *change = cs_format_pair_change(&e->cache, pair);
        if (change) return change;
    }
    if (pair == CS_FORMAT_BEGINNING) return fmt_create_trivia((CsLayout *)e, NULL, e->first);
    if (pair == CS_FORMAT_END) return fmt_create_trivia((CsLayout *)e, e->last, NULL);
    return cs_format_pair_original((CsFormatPairCache *)&e->cache, pair, e, create_pair);
}
static const CsFormatTriviaState *trivia_state(const void *data, CsFormatTokenData a, CsFormatTokenData b,
                                               bool original) {
    const CsLayout *e = data;
    int route = cs_format_trivia_route(a, b, e->first, e->last, original ? NULL : e->tokens[0],
                                       original ? NULL : e->tokens[e->count - 1], original);
    if (route == CS_FORMAT_LEADING_ORIGINAL) return &fmt_create_trivia((CsLayout *)e, NULL, b.token)->state;
    if (route == CS_FORMAT_TRAILING_ORIGINAL) return &fmt_create_trivia((CsLayout *)e, a.token, NULL)->state;
    if (route == CS_FORMAT_UNCACHED) return &fmt_create_trivia((CsLayout *)e, a.token, b.token)->state;
    return &pair_trivia(e, route, original)->state;
}
bool fmt_same_line(const CsLayout *e, CsFormatToken left, CsFormatToken right, bool original) {
    if (left == right) return true;
    if (cs_span(left).end > fmt_span_start(right)) return false;
    CsFormatTokenData a = token_data(e, left), b = token_data(e, right);
    if (a.index < 0 || b.index < 0) {
        CsGreenText between = fmt_between(e, left, right);
        return !cs_format_has_line_break(between.data, between.size);
    }
    return cs_format_stream_same_line(e, e->tokens, a, b, original, trivia_state);
}
static void token_length(const void *data, CsFormatToken t, int *length, bool *multiline) {
    const CsLayout *e = data;
    CsGreenText text = fmt_token_text(t);
    cs_format_token_length(text.data, text.size, e->options->tab_size, e, t, fmt_original_column, length, multiline);
}
static int column(const CsLayout *e, CsFormatToken t, bool original) {
    static const CsFormatColumnOps ops = {previous, trivia_state, token_length};
    return cs_format_token_column(e, &ops, token_data(e, t), original);
}
int fmt_current_column(const void *data, CsFormatToken t) {
    return column(data, t, false);
}
static int original_column(const void *data, CsFormatToken t) {
    return column(data, t, true);
}
static bool first(const void *data, CsFormatToken t) {
    CsFormatTokenData b = token_data(data, t), a = previous(data, b);
    return !a.token || trivia_state(data, a, b, false)->line_breaks > 0;
}
static CsFormatToken first_on_line(const void *data, CsFormatToken t) {
    return cs_format_first_token_on_line(data, token_data(data, t), first, previous);
}
static int full_start(CsFormatToken t) {
    return cs_full_span(t).start;
}
static bool condition(const void *data, CsFormatToken base, CsFormatToken effective) {
    const CsLayout *e = data;
    CsFormatToken n = fmt_condition_statement_for_header(e->tree, fmt_span_start(base));
    return n && fmt_first_token(n, false) == effective;
}
static const CsFormatIndentationOps indent_ops = {first_on_line, full_start, condition, fmt_current_column};
int fmt_base_indent(const CsLayout *e, int pos) {
    return cs_format_indentation_at(cs_format_context_indentation(e->context), pos, e->options->indentation_size, e,
                                    &indent_ops);
}
static CsTextSpan pair_span(const CsLayout *e, int i) {
    return (CsTextSpan){fmt_span_start(e->tokens[i]), cs_span(e->tokens[i + 1]).end};
}
static CsFormatToken token_at(void *data, int i) {
    return ((CsLayout *)data)->tokens[i];
}
static CsFormatTokenData anchor_token(void *data, CsFormatToken t) {
    return token_data(data, t);
}
static CsFormatTokenData anchor_previous(void *data, CsFormatTokenData t) {
    return previous(data, t);
}
static CsFormatToken anchor_first(void *data, CsFormatToken t) {
    return first_on_line(data, t);
}
static bool original_line(void *data, CsFormatToken a, CsFormatToken b) {
    return fmt_same_line(data, a, b, true);
}
static bool same_line(void *data, CsFormatToken a, CsFormatToken b) {
    return fmt_same_line(data, a, b, false);
}
static const CsFormatTriviaState *pair_state(void *data, int i) {
    return &pair_trivia(data, i, false)->state;
}
static bool suppressed(void *data, CsTextSpan span, bool wrapping) {
    return cs_format_context_suppressed(((CsLayout *)data)->context, span, wrapping);
}
static bool spacing_suppressed(void *data, int i) {
    return suppressed(data, pair_span(data, i), false);
}
static int anchor_delta(void *data, CsFormatToken t) {
    CsLayout *e = data;
    return cs_format_context_anchor_delta(e->context, fmt_span_start(t), e, fmt_current_column);
}
static int anchor_column(void *data, CsFormatToken t) {
    return fmt_current_column(data, t);
}
static void anchor_indent(void *data, int pair, int indent) {
    CsLayout *e = data;
    CsTriviaData *t = fmt_adjust(e, pair_trivia(e, pair, false), CS_FORMAT_CHANGE_INDENTATION, 0, indent);
    cs_format_pair_set_change(&e->cache, pair, t);
}
static void apply_anchors(void *data, const CsFormatPairOps *pairs) {
    static const CsFormatAnchorOps ops = {token_at,      anchor_token, anchor_previous,    anchor_first,
                                          original_line, pair_state,   spacing_suppressed, anchor_delta,
                                          anchor_column, anchor_indent};
    CsLayout *e = data;
    cs_format_context_apply_anchors(e->context, pairs, e->count, e, &ops);
}
static size_t child_count(CsFormatToken n) {
    return n->children.count;
}
static CsFormatToken child_at(CsFormatToken n, size_t i) {
    return n->children.items[i];
}
static size_t child_index(CsFormatToken n) {
    return (size_t)n->index;
}
static void collect_token(void *data, CsFormatToken t) {
    LayoutRun *r = data;
    array_push(&r->nested, t);
}
static void collect_rules(void *data, CsFormatToken n) {
    LayoutRun *r = data;
    fmt_add_indent_block_operations(r->layout.tree, &r->indents, n);
    fmt_add_suppress_operations(r->layout.tree, &r->suppressions, n);
    fmt_add_anchor_indentation_operations(&r->anchors, n);
}
static int prepare(void *data) {
    static const CsFormatWalkOps walk = {cs_is_token, child_count, child_at, fmt_parent, child_index};
    LayoutRun *r = data;
    CsLayout *e = &r->layout;
    cs_format_walk(e->root, &walk, e->structured, r, e->structured ? collect_token : collect_rules);
    e->tokens = e->structured ? r->nested.items : e->tree->tokens.items;
    e->count = (int)(e->structured ? r->nested.len : e->tree->tokens.count);
    e->index = e->structured ? cs_format_index_create(e->tokens, (size_t)e->count, NULL) : e->tree->index;
    if (!e->index || !cs_format_pair_cache_init(&e->cache, (size_t)e->count)) abort();
    return e->count;
}
static CsFormatPairOps *allocate_pairs(void *data, size_t count) {
    LayoutRun *r = data;
    array_resize(&r->pairs, count);
    return r->pairs.items;
}
static CsFormatSpaces space_rule(void *data, CsFormatToken a, CsFormatToken b) {
    (void)data;
    return fmt_get_adjust_spaces_operation(a, b);
}
static CsFormatLines line_rule(void *data, CsFormatToken a, CsFormatToken b) {
    return fmt_get_adjust_new_lines_operation(((CsLayout *)data)->tree, a, b);
}
static void install_context(void *data) {
    LayoutRun *r = data;
    CsLayout *e = &r->layout;
    e->context = cs_format_context_create();
    if (!e->context) abort();
    CsFormatIndentation *ind = cs_format_context_indentation(e->context);
    if (!e->structured && !cs_format_indentation_init(ind, cs_full_span(e->root))) abort();
    for (size_t i = 0; i < r->anchors.len; i++)
        if (!cs_format_context_anchor(e->context, &r->anchors.items[i], e, first_on_line, original_column)) abort();
    cs_format_sort_indents(r->indents.items, r->indents.len);
    for (size_t i = 0; i < r->indents.len; i++)
        if (!cs_format_indentation_add(ind, &r->indents.items[i], e->options->indentation_size, e, &indent_ops))
            abort();
    for (size_t i = 0; i < r->suppressions.len; i++) {
        CsFormatSuppress *op = &r->suppressions.items[i];
        if (!cs_format_context_suppress(e->context, op, original_line(e, op->start_token, op->end_token))) abort();
    }
}
static int indent_token(void *data, CsFormatToken t) {
    return fmt_base_indent(data, fmt_span_start(t));
}
static int end_column(void *data, CsFormatToken t) {
    int length = 0;
    bool multiline = false;
    token_length(data, t, &length, &multiline);
    return multiline ? length : fmt_current_column(data, t) + length;
}
static void apply(void *data, int pair, const CsFormatTriviaState *state, CsFormatTriviaDecision decision) {
    CsLayout *e = data;
    if (decision.action == CS_FORMAT_KEEP_TRIVIA) return;
    (void)state;
    CsTriviaData *t = fmt_adjust(e, pair_trivia(e, pair, false), decision.action, decision.lines, decision.spaces);
    cs_format_pair_set_change(&e->cache, pair, t);
}
static bool disabled(void *data, int i) {
    return cs_format_context_disabled(((CsLayout *)data)->context, pair_span(data, i));
}
static bool end_disabled(void *data) {
    CsLayout *e = data;
    int end = fmt_span_start(e->last);
    return cs_format_context_disabled(e->context, (CsTextSpan){end, end});
}
static void format_pair(void *data, int pair) {
    CsLayout *e = data;
    CsTriviaData *t = pair_trivia(e, pair, false);
    if (pair < 0) t = fmt_adjust(e, t, CS_FORMAT_CHANGE_INDENTATION, 0, 0);
    fmt_finish_trivia(e, t, pair);
}
static void begin(void *data) {
    format_pair(data, CS_FORMAT_BEGINNING);
}
static void finish(void *data) {
    static const CsFormatFinalPassOps ops = {disabled, end_disabled, format_pair};
    cs_format_final_trivia(data, &ops, ((CsLayout *)data)->count, true);
}
static bool changed(const void *data, int pair) {
    return pair_trivia(data, pair, false)->changed;
}
static CsTextSpan token_span(const void *data, int i) {
    return cs_span(((const CsLayout *)data)->tokens[i]);
}
static void append_source(void *out, const void *data, CsTextSpan span) {
    cs_buffer_append(out, cs_source_slice(((const CsLayout *)data)->tree->syntax, span));
}
static void append_change(void *out, const void *data, int pair) {
    cs_buffer_append(out, pair_trivia(data, pair, false)->text);
}
static CsGreenText format_root(const CsFormatTree *t, const CsLineOptions *opts, CsFormatToken root, bool structured,
                               int initial, bool *modified) {
    static const CsFormatEngineOps ops = {prepare,       allocate_pairs, token_at,        cs_is_missing, cs_span,
                                          space_rule,    line_rule,      install_context, begin,         pair_state,
                                          suppressed,    same_line,      indent_token,    end_column,    apply,
                                          apply_anchors, finish};
    static const CsFormatResultOps result = {changed, token_span, append_source, append_change};
    LayoutRun r = {0};
    CsLayout *e = &r.layout;
    e->tree = t;
    e->options = opts;
    e->root = root;
    e->structured = structured;
    e->initial_column = initial;
    e->first = fmt_first_token(root, true);
    e->last = fmt_last_token(root, true);
    cs_format_engine_run(&r, &ops);
    if (modified) *modified = cs_format_has_changes(e, &result, e->count, true, true);
    CsTextBuffer out = {0};
    cs_format_emit_result(&out, e, &result, cs_full_span(root), e->count, true, true);
    cs_format_context_destroy(e->context);
    cs_format_pair_cache_destroy(&e->cache);
    if (structured) cs_format_index_destroy(e->index);
    array_free(&r.nested);
    array_free(&r.indents);
    array_free(&r.suppressions);
    array_free(&r.anchors);
    array_free(&r.pairs);
    return cs_buffer_text(out);
}
CsGreenText fmt_format_tree(const CsFormatTree *t, const CsLineOptions *opts) {
    if (!fmt_full_width(t->syntax->root)) return (CsGreenText){0};
    return format_root(t, opts, t->syntax->root, false, 0, NULL);
}
CsGreenText fmt_structured(CsLayout *parent, const CsPositionedTrivia *trivia, int initial, bool *modified) {
    return format_root(parent->tree, parent->options, trivia->structure, true, initial, modified);
}
