#include "c_format_token_wrap.h"

static void edit(const CFmtTokenWrap *wrap, CFmtWrapEditKind kind, unsigned line,
                 unsigned tail, unsigned indent, CFmtTextSplit split) {
    if (!wrap->dry_run) wrap->edit(wrap->context, (CFmtWrapEdit){kind, line, tail, indent, split});
}

CFmtWrapResult cfmt_wrap_token(const CFmtTokenWrap *wrap) {
    void *context = wrap->context;
    unsigned limit = wrap->column_limit;
    CFmtWrapResult result = {.broke = wrap->initial_break};
    const CFmtTextSplit no_split = {SV_NPOS, 0};
    bool reflow = false;
    unsigned tail = 0, indent = 0;
    unsigned column = wrap->start_column(context, 0, false);
    unsigned remaining = wrap->remaining(context, 0, tail, column);
    edit(wrap, CFMT_WRAP_LINE_START, 0, 0, 0, no_split);

    for (unsigned line = 0; line < wrap->line_count; ++line) {
        bool broke_this_line = false;
        bool try_reflow = reflow;
        while (column + remaining > limit) {
            CFmtTextSplit split = wrap->split(context, line, tail, limit, column);
            if (split.offset == SV_NPOS) {
                if (line + 1 < wrap->line_count)
                    result.penalty += wrap->excess_penalty * (column + remaining - limit);
                break;
            }
            unsigned next_tail = (unsigned)(tail + split.offset + split.whitespace);
            if (wrap->supports_reflow) {
                unsigned to_split = wrap->range(context, line, tail, split.offset, column);
                CFmtTextSplit next = wrap->split(context, line, next_tail, limit, column + to_split + 1);
                unsigned compressed = next.offset == SV_NPOS
                    ? wrap->remaining(context, line, tail, column)
                    : wrap->range(context, line, tail, split.offset + split.whitespace + next.offset, column);
                compressed += 1 - split.whitespace;
                bool fits = column + compressed <= limit;
                unsigned excess = 0;
                if (!fits && !wrap->strict) {
                    excess = (column + compressed - limit) * wrap->excess_penalty;
                    if (excess < wrap->break_penalty) {
                        result.exceeded = true;
                        fits = true;
                    }
                }
                if (fits) {
                    try_reflow = true;
                    edit(wrap, CFMT_WRAP_COMPRESS, line, tail, 0, split);
                    column += to_split + 1;
                    result.penalty += excess;
                    tail = next_tail;
                    remaining = wrap->remaining(context, line, tail, column);
                    continue;
                }
            }
            if (!reflow) indent = wrap->indent(context, line);
            column = indent + wrap->start_column(context, line, true);
            unsigned new_remaining = wrap->remaining(context, line, next_tail, column);
            if (!new_remaining) {
                indent = 0;
                column = wrap->start_column(context, line, true);
                new_remaining = wrap->remaining(context, line, next_tail, column);
            }
            if (new_remaining >= remaining) break;
            edit(wrap, CFMT_WRAP_INSERT_BREAK, line, tail, indent, split);
            result.penalty += wrap->break_penalty;
            tail = next_tail;
            remaining = new_remaining;
            result.broke = true;
            broke_this_line = true;
        }
        unsigned next_line = line + 1;
        if (next_line == wrap->line_count) break;
        if (try_reflow || broke_this_line) {
            reflow = false;
            column += remaining + 1;
            CFmtTextSplit before_next = wrap->reflow_split(context, next_line);
            if (before_next.offset != SV_NPOS) {
                tail = (unsigned)(before_next.offset + before_next.whitespace);
                remaining = wrap->remaining(context, next_line, tail, column);
                reflow = true;
                if (column + remaining > limit) {
                    CFmtTextSplit split = wrap->split(context, next_line, tail, limit, column);
                    if (split.offset == SV_NPOS) {
                        reflow = false;
                    } else {
                        unsigned to_split = wrap->range(context, next_line, tail, split.offset, column);
                        if (column + to_split > limit &&
                            wrap->break_penalty < (column + to_split - limit) * wrap->excess_penalty)
                            reflow = false;
                    }
                }
            }
        }
        if (reflow) {
            if (broke_this_line) result.penalty -= wrap->break_penalty;
            edit(wrap, CFMT_WRAP_REFLOW, next_line, 0, 0, no_split);
        } else {
            tail = 0;
            column = wrap->start_column(context, next_line, false);
            remaining = wrap->remaining(context, next_line, tail, column);
            edit(wrap, CFMT_WRAP_LINE_START, next_line, 0, 0, no_split);
        }
    }
    CFmtTextSplit trailing = wrap->trailing_split(context, tail);
    if (trailing.offset != SV_NPOS) {
        result.penalty += wrap->excess_penalty * (column + remaining - limit);
        edit(wrap, CFMT_WRAP_TRAILING_BREAK, wrap->line_count - 1, tail, 0, trailing);
        column = wrap->start_column(context, wrap->line_count - 1, true);
        remaining = wrap->remaining(context, wrap->line_count - 1,
                                    (unsigned)(tail + trailing.offset + trailing.whitespace), column);
    }
    result.column = column + remaining - wrap->tail_length;
    return result;
}
