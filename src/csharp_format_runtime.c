#include "csharp_format_runtime.h"

#include <stdlib.h>

#include "csharp_syntax_kind_facts.h"

CsFormatLineDelta cs_format_combine_line_delta(CsFormatLineDelta before, CsFormatLineDelta after) {
    if (after.lines <= 0) {
        return (CsFormatLineDelta){before.lines, before.spaces + after.spaces,
                                   before.whitespace_only && after.whitespace_only,
                                   before.force_update || after.force_update};
    }
    return (CsFormatLineDelta){before.lines + after.lines, after.spaces, after.whitespace_only,
                               before.force_update || after.force_update || before.spaces > 0};
}

CsFormatLineColumn cs_format_apply_line_delta(CsFormatLineColumn column, CsFormatLineDelta delta) {
    if (delta.lines <= 0)
        return (CsFormatLineColumn){column.line, column.column + delta.spaces,
                                    column.whitespace_only && delta.whitespace_only};
    return (CsFormatLineColumn){column.line + delta.lines, delta.spaces, delta.whitespace_only};
}

struct CsFormatPairEntry {
    void* original;
    void* change;
};

bool cs_format_pair_cache_init(CsFormatPairCache* cache, size_t token_count) {
    *cache = (CsFormatPairCache){0};
    if (token_count < 2) return true;
    cache->entries = calloc(token_count - 1, sizeof(*cache->entries));
    return cache->entries != NULL;
}

void cs_format_pair_cache_destroy(CsFormatPairCache* cache) {
    free(cache->entries);
    *cache = (CsFormatPairCache){0};
}

void* cs_format_pair_original(CsFormatPairCache* cache, int index, const void* context,
                               void* (*create)(const void*, int)) {
    CsFormatPairEntry* entry = &cache->entries[index];
    if (!entry->original) entry->original = create(context, index);
    return entry->original;
}

void* cs_format_pair_change(const CsFormatPairCache* cache, int index) {
    if (index == CS_FORMAT_BEGINNING) return cache->beginning;
    if (index == CS_FORMAT_END) return cache->end;
    return cache->entries[index].change;
}

void cs_format_pair_set_change(CsFormatPairCache* cache, int index, void* change) {
    if (index == CS_FORMAT_BEGINNING) cache->beginning = change;
    else if (index == CS_FORMAT_END) cache->end = change;
    else {
        CsFormatPairEntry* entry = &cache->entries[index];
        entry->change = entry->original == change ? NULL : change;
    }
}

int cs_format_token_column(const void* context, const CsFormatColumnOps* ops, CsFormatTokenData token, bool original) {
    CsFormatTokenData previous = ops->previous(context, token);
    int spaces = 0;
    for (; previous.token; previous = ops->previous(context, previous)) {
        const CsFormatTriviaState* trivia = ops->trivia(context, previous, token, original);
        spaces += trivia->spaces;
        if (trivia->line_breaks > 0) return spaces;

        int length = 0;
        bool multiline = false;
        ops->length(context, previous.token, &length, &multiline);
        spaces += length;
        if (multiline) return spaces;
        token = previous;
    }
    return spaces + ops->trivia(context, previous, token, original)->spaces;
}

void cs_format_token_length(const char16_t* text, size_t size, int tab_size, const void* context, CsFormatToken token,
                             int (*original_column)(const void*, CsFormatToken), int* length, bool* multiline) {
    *multiline = cs_format_has_line_break(text, size);
    if (*multiline) {
        *length = cs_format_text_column(text, size, tab_size, 0);
        return;
    }
    for (size_t i = 0; i < size; ++i) {
        if (text[i] != u'\t') continue;
        const int column = original_column(context, token);
        *length = cs_format_expand_tabs(text, tab_size, column, (int)size);
        return;
    }
    *length = (int)size;
}

int cs_format_compare_indents(const CsFormatIndent* first, const CsFormatIndent* second) {
    if (first->span.start != second->span.start)
        return first->span.start < second->span.start ? -1 : 1;
    if (first->span.end != second->span.end)
        return first->span.end > second->span.end ? -1 : 1;
    if (first->is_relative && second->is_relative && first->delta != second->delta)
        return first->delta > second->delta ? -1 : 1;
    return 0;
}

unsigned cs_format_active_suppression(const CsFormatSuppress* operation, bool same_line) {
    if (operation->span.start == operation->span.end) return 0;
    const unsigned applicable = same_line ? CS_FORMAT_NO_WRAP_SINGLE | CS_FORMAT_NO_SPACE_SINGLE
                                          : CS_FORMAT_NO_WRAP_MULTIPLE | CS_FORMAT_NO_SPACE_MULTIPLE;
    return (unsigned)operation->option & (applicable | CS_FORMAT_DISABLE);
}

CsFormatTriviaDecision cs_format_line_decision(CsFormatLines operation, const CsFormatTriviaState* trivia,
                                                int indent, bool same_line) {
    switch (operation.option) {
    case CS_FORMAT_PRESERVE_LINES:
        if (operation.line > trivia->line_breaks)
            return (CsFormatTriviaDecision){CS_FORMAT_CHANGE_LINES, true, operation.line, indent};
        if (trivia->line_breaks > 0 && indent != trivia->spaces)
            return (CsFormatTriviaDecision){CS_FORMAT_CHANGE_INDENTATION, true, 0, indent};
        return (CsFormatTriviaDecision){.handled = operation.line > 0};
    case CS_FORMAT_FORCE_LINES_IF_SINGLE:
    case CS_FORMAT_FORCE_LINES:
        if (operation.option == CS_FORMAT_FORCE_LINES_IF_SINGLE && !same_line)
            return (CsFormatTriviaDecision){0};
        if (trivia->line_breaks == operation.line && trivia->spaces == indent)
            return (CsFormatTriviaDecision){.handled = true};
        return (CsFormatTriviaDecision){CS_FORMAT_CHANGE_LINES, true, operation.line, indent};
    default:
        return (CsFormatTriviaDecision){0};
    }
}

CsFormatTriviaDecision cs_format_space_decision(CsFormatSpaces operation, const CsFormatTriviaState* trivia,
                                                 int indent, int end_column) {
    int spaces = operation.space;
    bool change;
    switch (operation.option) {
    case CS_FORMAT_PRESERVE_SPACES:
        change = trivia->line_breaks <= 0 && spaces > trivia->spaces;
        break;
    case CS_FORMAT_FORCE_SPACES:
        change = trivia->line_breaks != 0 || spaces != trivia->spaces;
        break;
    case CS_FORMAT_DYNAMIC_SPACES_IF_SINGLE:
        if (trivia->line_breaks > 0) return (CsFormatTriviaDecision){0};
        if (end_column < indent)
            return (CsFormatTriviaDecision){CS_FORMAT_CHANGE_SPACES, true, 0, indent - end_column};
        change = spaces != trivia->spaces;
        break;
    default:
        change = trivia->line_breaks <= 0 && spaces != trivia->spaces;
        break;
    }
    return change ? (CsFormatTriviaDecision){CS_FORMAT_CHANGE_SPACES, true, 0, spaces} :
                    (CsFormatTriviaDecision){0};
}

void cs_format_final_trivia(void* context, const CsFormatFinalPassOps* ops, int token_count, bool format_end) {
    for (int pair = 0; pair + 1 < token_count; ++pair) {
        if (!ops->disabled(context, pair)) ops->format(context, pair);
    }
    if (format_end && !ops->end_disabled(context)) ops->format(context, CS_FORMAT_END);
}

bool cs_format_has_changes(const void* context, const CsFormatResultOps* ops, int count, bool beginning, bool end) {
    if (beginning && ops->changed(context, CS_FORMAT_BEGINNING)) return true;
    for (int pair = 0; pair + 1 < count; ++pair) {
        if (ops->changed(context, pair)) return true;
    }
    return end && ops->changed(context, CS_FORMAT_END);
}

static void emit_replacement(void* output, const void* context, const CsFormatResultOps* ops,
                             int* position, CsTextSpan span, int pair) {
    if (span.start < *position) return;
    ops->append_source(output, context, (CsTextSpan){*position, span.start});
    ops->append_replacement(output, context, pair);
    *position = span.end;
}

void cs_format_emit_result(void* output, const void* context, const CsFormatResultOps* ops, CsTextSpan document,
                            int count, bool beginning, bool end) {
    int position = document.start;
    if (beginning && ops->changed(context, CS_FORMAT_BEGINNING)) {
        const CsTextSpan span = {document.start, ops->token_span(context, 0).start};
        emit_replacement(output, context, ops, &position, span, CS_FORMAT_BEGINNING);
    }
    for (int pair = 0; pair + 1 < count; ++pair) {
        if (!ops->changed(context, pair)) continue;
        const CsTextSpan span = {ops->token_span(context, pair).end, ops->token_span(context, pair + 1).start};
        emit_replacement(output, context, ops, &position, span, pair);
    }
    if (end && ops->changed(context, CS_FORMAT_END)) {
        const CsTextSpan span = {ops->token_span(context, count - 1).end, document.end};
        emit_replacement(output, context, ops, &position, span, CS_FORMAT_END);
    }
    ops->append_source(output, context, (CsTextSpan){position, document.end});
}

static void apply_pair(void* context, const CsFormatEngineOps* ops, int pair, CsFormatPairOps operation) {
    const CsFormatToken left = ops->token(context, pair);
    const CsFormatToken right = ops->token(context, pair + 1);
    if (ops->missing(left) || ops->missing(right)) return;

    const CsFormatTriviaState* trivia = ops->trivia(context, pair);
    const CsTextSpan between = {ops->span(left).end, ops->span(right).start};
    if (operation.line.valid && !ops->suppressed(context, between, true)) {
        const int indentation = ops->indentation(context, right);
        const bool same_line = operation.line.option != CS_FORMAT_FORCE_LINES_IF_SINGLE ||
                               ops->same_line(context, left, right);
        const CsFormatTriviaDecision decision = cs_format_line_decision(operation.line, trivia, indentation, same_line);
        if (decision.action != CS_FORMAT_KEEP_TRIVIA) ops->apply(context, pair, trivia, decision);
        if (decision.handled) return;
    }
    if (!operation.space.valid || ops->suppressed(context, between, false)) return;

    trivia = ops->trivia(context, pair);
    int indentation = 0;
    int end_column = 0;
    if (operation.space.option == CS_FORMAT_DYNAMIC_SPACES_IF_SINGLE && trivia->line_breaks <= 0) {
        indentation = ops->indentation(context, right);
        end_column = ops->end_column(context, left);
    }
    const CsFormatTriviaDecision decision = cs_format_space_decision(operation.space, trivia, indentation, end_column);
    if (decision.action != CS_FORMAT_KEEP_TRIVIA) ops->apply(context, pair, trivia, decision);
}

void cs_format_engine_run(void* context, const CsFormatEngineOps* ops) {
    const int count = ops->prepare(context);
    CsFormatPairOps* pairs = ops->pairs(context, count > 0 ? (size_t)(count - 1) : 0);
    for (int pair = 0; pair + 1 < count; ++pair) {
        const CsFormatToken left = ops->token(context, pair);
        const CsFormatToken right = ops->token(context, pair + 1);
        pairs[pair].space = ops->space(context, left, right);
        pairs[pair].line = ops->line(context, left, right);
    }
    ops->install_context(context);
    ops->begin(context);
    for (int pair = 0; pair + 1 < count; ++pair)
        apply_pair(context, ops, pair, pairs[pair]);
    ops->anchors(context, pairs);
    ops->finish(context);
}

CsFormatTokenData cs_format_stream_step(const CsFormatToken* tokens, int count, CsFormatTokenData current,
                                         int direction, const void* context,
                                         CsFormatToken (*adjacent)(const void*, CsFormatToken, int)) {
    if (current.index >= 0 && current.index < count) {
        const int index = current.index + direction;
        if (index >= 0 && index < count) return (CsFormatTokenData){index, tokens[index]};
    }
    const CsFormatToken next = adjacent(context, current.token, direction);
    // An out-of-stream step can reenter only at the opposite boundary.
    const int boundary = direction < 0 ? count - 1 : 0;
    if (next && count && tokens[boundary] == next) return (CsFormatTokenData){boundary, next};
    return (CsFormatTokenData){-1, next};
}

CsFormatToken cs_format_first_token_on_line(const void* context, CsFormatTokenData current,
                                             bool (*first)(const void*, CsFormatToken),
                                             CsFormatTokenData (*previous)(const void*, CsFormatTokenData)) {
    while (!first(context, current.token)) {
        current = previous(context, current);
        if (!current.token) break;
    }
    return current.token;
}

bool cs_format_stream_same_line(const void* context, const CsFormatToken* tokens,
                                 CsFormatTokenData left, CsFormatTokenData right, bool original,
                                 const CsFormatTriviaState* (*trivia)(const void*, CsFormatTokenData,
                                                                       CsFormatTokenData, bool)) {
    for (int i = left.index + 1; i < right.index; ++i) {
        const CsFormatTokenData current = {i, tokens[i]};
        if (trivia(context, left, current, original)->line_breaks > 0) return false;
        left = current;
    }
    return trivia(context, left, right, original)->line_breaks <= 0;
}

int cs_format_original_column(const char16_t* text, int position, int tab_size) {
    int start = position;
    while (start > 0 && !cs_fact_is_new_line(text[start - 1])) --start;
    if (start == position) return 0;
    return cs_format_expand_tabs(text + start, tab_size, 0, position - start);
}

int cs_format_trivia_route(CsFormatTokenData left, CsFormatTokenData right,
                            CsFormatToken tree_first, CsFormatToken tree_last,
                            CsFormatToken stream_first, CsFormatToken stream_last,
                            bool original) {
    if (right.token == tree_first) {
        return !original && stream_first == tree_first ? CS_FORMAT_BEGINNING : CS_FORMAT_LEADING_ORIGINAL;
    }
    if (left.token == tree_last) {
        return !original && stream_last == tree_last ? CS_FORMAT_END : CS_FORMAT_TRAILING_ORIGINAL;
    }
    if (left.index < 0 || right.index < 0) return CS_FORMAT_UNCACHED;
    return left.index;
}
