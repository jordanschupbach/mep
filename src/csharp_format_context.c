#include "csharp_format_context.h"

#include <stdlib.h>

#include "base/map.h"

typedef struct CsFormatAnchorEntry {
    struct CsFormatAnchorEntry* next;
    CsFormatToken token;
    int original_column;
} CsFormatAnchorEntry;

struct CsFormatContext {
    CsFormatIndentation indentation;
    CsFormatIntervals wrapping;
    CsFormatIntervals spacing;
    CsFormatIntervals disabled;
    CsFormatIntervals anchors;
    CsFormatAnchorEntry* anchor_entries;
    IntMap anchor_tokens;
    IntMap previous_changes;
};

CsFormatContext* cs_format_context_create(void) {
    CsFormatContext* context = calloc(1, sizeof(*context));
    if (context) {
        intmap_init(&context->anchor_tokens, sizeof(bool));
        intmap_init(&context->previous_changes, sizeof(int));
    }
    return context;
}

void cs_format_context_destroy(CsFormatContext* context) {
    if (!context) return;
    cs_format_indentation_destroy(&context->indentation);
    cs_format_intervals_destroy(&context->wrapping);
    cs_format_intervals_destroy(&context->spacing);
    cs_format_intervals_destroy(&context->disabled);
    cs_format_intervals_destroy(&context->anchors);
    intmap_free(&context->anchor_tokens);
    intmap_free(&context->previous_changes);
    while (context->anchor_entries) {
        CsFormatAnchorEntry* next = context->anchor_entries->next;
        free(context->anchor_entries);
        context->anchor_entries = next;
    }
    free(context);
}

CsFormatIndentation* cs_format_context_indentation(CsFormatContext* context) {
    return &context->indentation;
}

static bool suppress_span(CsFormatIntervals* tree, CsTextSpan span) {
    return cs_format_interval_has_span(tree, span) || cs_format_interval_add(tree, span, tree);
}

bool cs_format_context_suppress(CsFormatContext* context, const CsFormatSuppress* operation, bool same_line) {
    const unsigned active = cs_format_active_suppression(operation, same_line);
    return (!(active & CS_FORMAT_NO_SPACE) || suppress_span(&context->spacing, operation->span)) &&
           (!(active & CS_FORMAT_DISABLE) || suppress_span(&context->disabled, operation->span)) &&
           (!(active & CS_FORMAT_NO_WRAP) || suppress_span(&context->wrapping, operation->span));
}

bool cs_format_context_disabled(const CsFormatContext* context, CsTextSpan span) {
    return cs_format_interval_intersects(&context->disabled, span.start, span.end - span.start);
}

bool cs_format_context_suppressed(const CsFormatContext* context, CsTextSpan span, bool wrapping) {
    const CsFormatIntervals* tree = wrapping ? &context->wrapping : &context->spacing;
    return cs_format_context_disabled(context, span) ||
           cs_format_interval_containing(tree, span.start, span.end - span.start, true) != NULL;
}

bool cs_format_context_anchor(CsFormatContext* state, const CsFormatAnchor* operation, const void* context,
                              CsFormatToken (*first_on_line)(const void*, CsFormatToken),
                              int (*original_column)(const void*, CsFormatToken)) {
    const uint64_t key = (uint64_t)(uintptr_t)operation->anchor_token;
    if (operation->span.start == operation->span.end || cs_format_interval_has_span(&state->anchors, operation->span) ||
        intmap_has(&state->anchor_tokens, key)) return true;

    const CsFormatToken token = first_on_line(context, operation->anchor_token);
    const int column = original_column(context, token);
    CsFormatAnchorEntry* entry = malloc(sizeof(*entry));
    if (!entry) return false;
    *entry = (CsFormatAnchorEntry){state->anchor_entries, token, column};
    if (!cs_format_interval_add(&state->anchors, operation->span, entry)) {
        free(entry);
        return false;
    }
    state->anchor_entries = entry;
    intmap_put(&state->anchor_tokens, key, NULL);
    return true;
}

int cs_format_context_anchor_delta(const CsFormatContext* state, int position, const void* context,
                                  int (*column)(const void*, CsFormatToken)) {
    const CsFormatAnchorEntry* entry = cs_format_interval_containing(&state->anchors, position, 0, false);
    return entry ? column(context, entry->token) - entry->original_column : 0;
}

static uint64_t token_key(CsFormatToken token) { return (uint64_t)(uintptr_t)token; }

typedef struct {
    IntMap* previous;
    int count;
    void* context;
    const CsFormatAnchorOps* ops;
} AnchorPass;

static void apply_relative_indent(void* data, const CsFormatIndent* operation) {
    AnchorPass* pass = data;
    const CsFormatAnchorOps* ops = pass->ops;
    void* context = pass->context;
    const CsFormatToken base = operation->option & CS_FORMAT_INDENT_FIRST_ON_LINE
        ? ops->first_on_line(context, operation->base_token) : operation->base_token;
    CsFormatTokenData token = ops->data(context, base);
    const CsFormatTokenData start = ops->previous(context, ops->data(context, operation->start_token));
    const CsFormatTokenData end = ops->data(context, operation->end_token);
    const int* previous = NULL;
    while (token.index >= 0) {
        previous = intmap_get(pass->previous, token_key(token.token));
        if (previous) break;
        const int pair = token.index - 1;
        if (pair < 0 || ops->trivia(context, pair)->line_breaks > 0) break;
        token = ops->previous(context, token);
    }
    if (!previous) return;
    const int delta = ops->column(context, token.token) - *previous;
    if (!delta) return;

    const int first = start.index < 0 ? 0 : start.index;
    const int last = end.index < 0 ? pass->count - 1 : end.index;
    for (int pair = first; pair < last; ++pair) {
        const CsFormatTriviaState* trivia = ops->trivia(context, pair);
        if (trivia->line_breaks <= 0 || ops->spacing_suppressed(context, pair)) continue;
        const uint64_t key = token_key(ops->token(context, pair + 1));
        if (intmap_has(pass->previous, key)) continue;
        const int indentation = trivia->spaces + delta;
        *(int*)intmap_put(pass->previous, key, NULL) = trivia->spaces;
        ops->indent(context, pair, indentation);
    }
}

void cs_format_context_apply_anchors(CsFormatContext* state, const CsFormatPairOps* pairs, int count,
                                     void* context, const CsFormatAnchorOps* ops) {
    AnchorPass pass = {.previous = &state->previous_changes, .count = count, .context = context, .ops = ops};
    intmap_clear(pass.previous);
    for (int pair = 0; pair + 1 < count; ++pair) {
        const CsFormatLines line = pairs[pair].line;
        if (line.valid && (line.option != CS_FORMAT_FORCE_LINES_IF_SINGLE ||
            ops->original_same_line(context, ops->token(context, pair), ops->token(context, pair + 1)))) continue;
        const CsFormatTriviaState* trivia = ops->trivia(context, pair);
        if (trivia->line_breaks <= 0 || ops->spacing_suppressed(context, pair)) continue;

        const CsFormatToken first = ops->token(context, pair + 1);
        const int indentation = trivia->spaces + ops->anchor_delta(context, first);
        if (indentation != trivia->spaces) {
            bool added;
            int* original = intmap_put(pass.previous, token_key(first), &added);
            if (added) *original = trivia->spaces;
            ops->indent(context, pair, indentation);
        }
    }
    cs_format_relative_indents(&state->indentation, &pass, apply_relative_indent);
    intmap_clear(pass.previous);
}
