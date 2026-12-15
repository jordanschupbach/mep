#include "csharp_format_indentation.h"

#include <limits.h>
#include <stdlib.h>

typedef enum { SIMPLE, ADJUSTED, RELATIVE } IndentationKind;

struct CsFormatIndentationEntry {
    CsFormatIndentationEntry* next;
    CsTextSpan span;
    IndentationKind kind;
    int delta;
    union {
        const CsFormatIndentationEntry* base;
        struct {
            CsFormatIndent operation;
            int start;
        } relative;
    } info;
};

static bool add_entry(CsFormatIndentation* state, CsFormatIndentationEntry entry, bool index_relative) {
    CsFormatIndentationEntry* stored = malloc(sizeof(*stored));
    if (!stored) return false;
    *stored = entry;
    stored->next = state->allocations;
    state->allocations = stored;
    if (!cs_format_interval_add(&state->entries, stored->span, stored)) return false;
    if (index_relative) {
        const CsTextSpan inseparable = {stored->info.relative.start, stored->span.end};
        return cs_format_interval_add(&state->relative, inseparable, stored);
    }
    return true;
}

bool cs_format_indentation_init(CsFormatIndentation* state, CsTextSpan document) {
    return add_entry(state, (CsFormatIndentationEntry){.span = document, .kind = SIMPLE}, false);
}

void cs_format_indentation_destroy(CsFormatIndentation* state) {
    cs_format_intervals_destroy(&state->entries);
    cs_format_intervals_destroy(&state->relative);
    while (state->allocations) {
        CsFormatIndentationEntry* next = state->allocations->next;
        free(state->allocations);
        state->allocations = next;
    }
}

static CsFormatToken effective_token(const CsFormatIndent* op, const void* context, const CsFormatIndentationOps* ops) {
    return op->option & CS_FORMAT_INDENT_FIRST_ON_LINE ? ops->first_on_line(context, op->base_token) : op->base_token;
}

bool cs_format_indentation_add(CsFormatIndentation* state, const CsFormatIndent* op, int size,
                                 const void* context, const CsFormatIndentationOps* ops) {
    const CsTextSpan span = op->span;
    if (span.start == span.end || cs_format_interval_has_span(&state->entries, span)) return true;

    CsFormatIndentationEntry entry = {.span = span, .kind = SIMPLE};
    if (op->is_relative) {
        entry.kind = RELATIVE;
        entry.delta = INT_MIN;
        entry.info.relative.operation = *op;
        entry.info.relative.start = ops->full_start(effective_token(op, context, ops));
        return add_entry(state, entry, true);
    }
    if (op->option & CS_FORMAT_INDENT_ABSOLUTE) {
        entry.delta = op->delta;
        return add_entry(state, entry, false);
    }

    const CsFormatIndentationEntry* base = cs_format_interval_containing(&state->entries, span.start, 0, false);
    int adjustment = op->delta * size;
    if (base && base->kind == ADJUSTED) {
        adjustment += base->delta;
        base = base->info.base;
    }
    if (!base || base->kind == SIMPLE) {
        entry.delta = adjustment + (base ? base->delta : 0);
    } else if (!adjustment) {
        entry = *base;
        entry.span = span;
    } else {
        entry.kind = ADJUSTED;
        entry.delta = adjustment;
        entry.info.base = base;
    }
    return add_entry(state, entry, false);
}

int cs_format_indentation_at(const CsFormatIndentation* state, int position, int size, const void* context,
                              const CsFormatIndentationOps* ops) {
    CsFormatIndentationEntry* entry = (CsFormatIndentationEntry*)cs_format_interval_containing(&state->entries,
                                                                                              position, 0, false);
    int adjustment = 0;
    while (entry && entry->kind == ADJUSTED) {
        adjustment += entry->delta;
        entry = (CsFormatIndentationEntry*)entry->info.base;
    }
    if (!entry) return adjustment;
    if (entry->kind == SIMPLE) return adjustment + entry->delta;

    const CsFormatIndent* op = &entry->info.relative.operation;
    if (entry->delta == INT_MIN) {
        const CsFormatToken anchor = effective_token(op, context, ops);
        int delta = op->delta;
        if (!(op->option & CS_FORMAT_INDENT_ABSOLUTE) && (op->option & CS_FORMAT_INDENT_CONDITION) &&
            ops->condition_anchor(context, op->base_token, anchor))
            ++delta;
        entry->delta = delta * size;
    }
    return adjustment + entry->delta + ops->column(context, effective_token(op, context, ops));
}

typedef struct {
    void* context;
    void (*visit)(void*, const CsFormatIndent*);
} RelativeVisitor;

static void visit_relative(void* data, const void* value) {
    const RelativeVisitor* visitor = data;
    const CsFormatIndentationEntry* entry = value;
    visitor->visit(visitor->context, &entry->info.relative.operation);
}

void cs_format_relative_indents(const CsFormatIndentation* state, void* context,
                                 void (*visit)(void*, const CsFormatIndent*)) {
    RelativeVisitor visitor = {context, visit};
    cs_format_intervals_in_order(&state->relative, &visitor, visit_relative);
}

static void swap_indents(CsFormatIndent* first, CsFormatIndent* second) {
    CsFormatIndent saved = *first;
    *first = *second;
    *second = saved;
}

static void order_pair(CsFormatIndent* first, CsFormatIndent* second) {
    if (cs_format_compare_indents(first, second) > 0) swap_indents(first, second);
}

static void insertion_sort(CsFormatIndent* entries, size_t count) {
    for (size_t i = 1; i < count; ++i) {
        CsFormatIndent entry = entries[i];
        size_t j = i;
        while (j > 0 && cs_format_compare_indents(&entry, &entries[j - 1]) < 0) {
            entries[j] = entries[j - 1];
            --j;
        }
        entries[j] = entry;
    }
}

static void sift_indent(CsFormatIndent* entries, size_t i, size_t count) {
    CsFormatIndent entry = entries[i - 1];
    while (i <= count / 2) {
        size_t child = 2 * i;
        if (child < count && cs_format_compare_indents(&entries[child - 1], &entries[child]) < 0) ++child;
        if (cs_format_compare_indents(&entry, &entries[child - 1]) >= 0) break;
        entries[i - 1] = entries[child - 1];
        i = child;
    }
    entries[i - 1] = entry;
}

static void heap_sort(CsFormatIndent* entries, size_t count) {
    for (size_t i = count / 2; i > 0; --i) sift_indent(entries, i, count);
    for (size_t i = count - 1; i > 0; --i) {
        swap_indents(&entries[0], &entries[i]);
        sift_indent(entries, 1, i);
    }
}

static size_t partition_indents(CsFormatIndent* entries, size_t count) {
    size_t last = count - 1;
    size_t middle = last / 2;
    order_pair(&entries[0], &entries[middle]);
    order_pair(&entries[0], &entries[last]);
    order_pair(&entries[middle], &entries[last]);
    CsFormatIndent pivot = entries[middle];
    swap_indents(&entries[middle], &entries[last - 1]);
    size_t left = 0;
    size_t right = last - 1;
    while (left < right) {
        while (cs_format_compare_indents(&entries[++left], &pivot) < 0) {
        }
        while (cs_format_compare_indents(&pivot, &entries[--right]) < 0) {
        }
        if (left >= right) break;
        swap_indents(&entries[left], &entries[right]);
    }
    if (left != last - 1) swap_indents(&entries[left], &entries[last - 1]);
    return left;
}

/* Match .NET List<T>.Sort, including the order of equal indentation operations. */
static void intro_sort(CsFormatIndent* entries, size_t count, unsigned depth) {
    while (count > 1) {
        if (count <= 16) {
            if (count == 2) {
                order_pair(&entries[0], &entries[1]);
            } else if (count == 3) {
                order_pair(&entries[0], &entries[1]);
                order_pair(&entries[0], &entries[2]);
                order_pair(&entries[1], &entries[2]);
            } else {
                insertion_sort(entries, count);
            }
            return;
        }
        if (depth == 0) {
            heap_sort(entries, count);
            return;
        }
        --depth;
        size_t pivot = partition_indents(entries, count);
        intro_sort(entries + pivot + 1, count - pivot - 1, depth);
        count = pivot;
    }
}

void cs_format_sort_indents(CsFormatIndent* entries, size_t count) {
    unsigned depth = 2;
    for (size_t size = count; size > 1; size /= 2) depth += 2;
    intro_sort(entries, count, depth);
}
