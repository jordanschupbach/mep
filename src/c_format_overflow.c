#include "c_format_overflow.h"

#include "c_format_block_comment.h"
#include "c_format_lex_support.h"

#include <limits.h>

typedef enum CFmtOverflowKind {
    CFMT_OVERFLOW_STRING,
    CFMT_OVERFLOW_BLOCK,
    CFMT_OVERFLOW_LINE,
} CFmtOverflowKind;

typedef struct CFmtStringLayout {
    StrView prefix, postfix, body;
    unsigned tail_length;
} CFmtStringLayout;

typedef struct CFmtOverflowLayout {
    const CFmtOverflow *options;
    CFmtOverflowKind kind;
    unsigned start_column;
    union {
        CFmtStringLayout string;
        CFmtBlockComment block;
        CFmtLineComment line;
    } data;
} CFmtOverflowLayout;

bool cfmt_switches_formatting(StrView text) {
    StrView content = sv_trim_left(sv_tail(text, 2));
    return sv_starts_with(content, (StrView){"clang-format on", 15}) ||
           sv_starts_with(content, (StrView){"clang-format off", 16});
}

static CFmtStringLayout string_layout(StrView text, unsigned tail_length) {
    static const StrView prefixes[] = {
        {"@\"", 2}, {"\"", 1}, {"u\"", 2}, {"U\"", 2}, {"u8\"", 3}, {"L\"", 2},
    };
    StrView quote = {"\"", 1};
    if (sv_ends_with(text, quote)) {
        for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; ++i) {
            StrView prefix = prefixes[i];
            if (sv_starts_with(text, prefix))
                return (CFmtStringLayout){prefix, quote, sv_sub(text, prefix.len, text.len - prefix.len - 1), tail_length};
        }
    }
    StrView prefix = {"_T(\"", 4}, postfix = {"\")", 2};
    if (sv_starts_with(text, prefix) && sv_ends_with(text, postfix))
        return (CFmtStringLayout){prefix, postfix, sv_sub(text, prefix.len, text.len - prefix.len - postfix.len),
                                  tail_length};
    return (CFmtStringLayout){0};
}

static bool regular_comment_section(const CFmtOverflow *options) {
    for (const void *at = options->token; at;) {
        CFmtIndentBreakToken token = options->describe(at);
        if (token.type != CFMT_TT_LineComment) break;
        if (!sv_starts_with(token.text, (StrView){"//", 2}) &&
            !sv_starts_with(token.text, (StrView){"#", 1})) return false;
        at = token.next;
    }
    return true;
}

static unsigned start_column(void *context, unsigned line, bool after_break) {
    const CFmtOverflowLayout *layout = context;
    switch (layout->kind) {
    case CFMT_OVERFLOW_STRING: return layout->start_column + (unsigned)layout->data.string.prefix.len;
    case CFMT_OVERFLOW_BLOCK: return cfmt_block_comment_start(&layout->data.block, line, after_break);
    case CFMT_OVERFLOW_LINE: return layout->data.line.lines.items[line].column;
    }
    return 0;
}

static unsigned range(void *context, unsigned line, unsigned offset, size_t length, unsigned column) {
    const CFmtOverflowLayout *layout = context;
    switch (layout->kind) {
    case CFMT_OVERFLOW_STRING: return 0;
    case CFMT_OVERFLOW_BLOCK: return cfmt_block_comment_range(&layout->data.block, line, offset, length, column);
    case CFMT_OVERFLOW_LINE: return cfmt_line_comment_range(&layout->data.line, line, offset, length, column);
    }
    return 0;
}

static unsigned remaining(void *context, unsigned line, unsigned offset, unsigned column) {
    const CFmtOverflowLayout *layout = context;
    switch (layout->kind) {
    case CFMT_OVERFLOW_STRING: {
        const CFmtStringLayout *string = &layout->data.string;
        return string->tail_length + (unsigned)string->postfix.len +
            cfmt_column_width_tabs(sv_tail(string->body, offset), column, layout->options->tab_width);
    }
    case CFMT_OVERFLOW_BLOCK: return cfmt_block_comment_remaining(&layout->data.block, line, offset, column);
    case CFMT_OVERFLOW_LINE: return cfmt_line_comment_range(&layout->data.line, line, offset, SV_NPOS, column);
    }
    return 0;
}

static CFmtTextSplit split(void *context, unsigned line, unsigned offset, unsigned limit, unsigned column) {
    const CFmtOverflowLayout *layout = context;
    switch (layout->kind) {
    case CFMT_OVERFLOW_STRING: {
        const CFmtStringLayout *string = &layout->data.string;
        return cfmt_string_split(sv_tail(string->body, offset), column, limit - (unsigned)string->postfix.len,
                                 layout->options->tab_width);
    }
    case CFMT_OVERFLOW_BLOCK: return cfmt_block_comment_split(&layout->data.block, line, offset, limit, column);
    case CFMT_OVERFLOW_LINE: return cfmt_line_comment_split(&layout->data.line, line, offset, limit, column);
    }
    return (CFmtTextSplit){SV_NPOS, 0};
}

static CFmtTextSplit reflow_split(void *context, unsigned line) {
    const CFmtOverflowLayout *layout = context;
    switch (layout->kind) {
    case CFMT_OVERFLOW_STRING: break;
    case CFMT_OVERFLOW_BLOCK: return cfmt_block_comment_reflow(&layout->data.block, line);
    case CFMT_OVERFLOW_LINE: return cfmt_line_comment_reflow(&layout->data.line, line);
    }
    return (CFmtTextSplit){SV_NPOS, 0};
}

static void emit(void *context, CFmtWrapEdit edit) {
    const CFmtOverflowLayout *layout = context;
    const CFmtOverflow *options = layout->options;
    switch (layout->kind) {
    case CFMT_OVERFLOW_STRING:
        if (edit.kind == CFMT_WRAP_INSERT_BREAK) {
            const CFmtStringLayout *string = &layout->data.string;
            options->edit(options->context, (CFmtTokenWhitespaceEdit){
                .token = options->token, .prefix = string->prefix, .postfix = string->postfix,
                .offset = (unsigned)(string->prefix.len + edit.tail + edit.split.offset),
                .length = edit.split.whitespace, .newlines = 1, .indent = (int)layout->start_column,
                .directive = options->directive,
            });
        }
        break;
    case CFMT_OVERFLOW_BLOCK: {
        CFmtBlockCommentEdit change = cfmt_block_comment_edit(&layout->data.block, edit);
        if (change.apply)
            options->edit(options->context, (CFmtTokenWhitespaceEdit){
                .token = options->token, .prefix = change.prefix, .offset = change.offset, .length = change.length,
                .prefix_spaces = change.prefix_spaces, .newlines = change.newlines, .indent = change.indent,
                .directive = change.directive,
            });
        break;
    }
    case CFMT_OVERFLOW_LINE: {
        CFmtLineCommentEdits edits = cfmt_line_comment_edits(&layout->data.line, edit);
        for (unsigned i = 0; i < edits.count; ++i) options->edit(options->context, edits.items[i]);
        break;
    }
    }
}

static unsigned zero_indent(void *context, unsigned line) {
    (void)context;
    (void)line;
    return 0;
}

static CFmtTextSplit no_trailing_split(void *context, unsigned offset) {
    (void)context;
    (void)offset;
    return (CFmtTextSplit){SV_NPOS, 0};
}

CFmtOverflowResult cfmt_wrap_overflow(const CFmtOverflow *options) {
    CFmtOverflowResult result = {0};
    CFmtIndentBreakToken token = options->describe(options->token);
    unsigned limit = token.type == CFMT_TT_LineComment ? options->column_limit : options->directive_limit;
    if (!limit) limit = UINT_MAX;
    if (options->tail_length >= limit) return result;
    unsigned start = options->column - token.width;
    CFmtOverflowLayout layout = {.options = options, .start_column = start};
    unsigned line_count, penalty;
    if (cfmt_token_is_string(token.kind)) {
        if (!options->break_strings || !options->allow_break || options->directive_line || options->unterminated)
            return result;
        unsigned tail = options->can_break_next(options->context) ? 0 : options->tail_length;
        layout.kind = CFMT_OVERFLOW_STRING;
        layout.data.string = string_layout(token.text, tail);
        if (!layout.data.string.prefix.len) return result;
        line_count = 1;
        penalty = options->string_penalty;
    } else if (token.type == CFMT_TT_BlockComment) {
        if (!options->reflow || cfmt_switches_formatting(token.text)) return result;
        layout.kind = CFMT_OVERFLOW_BLOCK;
        cfmt_block_comment_init(&layout.data.block, token.text, start, options->original_column,
                                options->tail_length, options->tab_width, !token.previous, options->directive,
                                options->crlf, options->reflow, options->describe_comment(options->token).finalized);
        line_count = (unsigned)layout.data.block.lines.len;
        penalty = options->comment_penalty;
    } else if (token.type == CFMT_TT_LineComment) {
        if ((token.previous && options->describe(token.previous).type == CFMT_TT_ImplicitStringLiteral) ||
            !options->reflow || cfmt_comment_pragma(sv_tail(token.text, 2)) || cfmt_switches_formatting(token.text) ||
            !regular_comment_section(options)) return result;
        layout.kind = CFMT_OVERFLOW_LINE;
        cfmt_line_comment_init(&layout.data.line, options->token, options->describe_comment, start,
                               options->tab_width, false, options->reflow);
        line_count = (unsigned)layout.data.line.lines.len;
        penalty = options->comment_penalty;
    } else {
        return result;
    }
    CFmtTokenWrap wrap = {
        .context = &layout, .line_count = line_count, .column_limit = limit, .tail_length = options->tail_length,
        .break_penalty = penalty, .excess_penalty = options->excess_penalty, .dry_run = options->dry_run,
        .strict = options->strict, .supports_reflow = layout.kind != CFMT_OVERFLOW_STRING,
        .start_column = start_column, .remaining = remaining, .range = range, .indent = zero_indent, .split = split,
        .reflow_split = reflow_split, .trailing_split = no_trailing_split, .edit = emit,
    };
    result.wrap = cfmt_wrap_token(&wrap);
    result.applied = true;
    result.start_column = start;
    if (layout.kind == CFMT_OVERFLOW_BLOCK) {
        cfmt_block_comment_free(&layout.data.block);
    } else if (layout.kind == CFMT_OVERFLOW_LINE) {
        result.consumed_section = layout.data.line.consumed_section;
        result.next = layout.data.line.next;
        cfmt_line_comment_free(&layout.data.line);
    }
    result.break_before_parameter = result.wrap.broke && token.type != CFMT_TT_LineComment;
    result.no_continuation = result.wrap.broke && token.type == CFMT_TT_BlockComment;
    return result;
}

unsigned cfmt_choose_overflow(const CFmtOverflowTrial *trial) {
    CFmtWrapResult selected = trial->simulate(trial->context, false);
    bool strict = false;
    if (selected.exceeded) {
        CFmtWrapResult alternative = trial->simulate(trial->context, true);
        if (alternative.penalty <= selected.penalty) {
            strict = true;
            selected = alternative;
            trial->accept_strict(trial->context);
        }
    }
    if (!trial->dry_run) trial->replay(trial->context, strict);
    return selected.penalty;
}

unsigned cfmt_excess_penalty(unsigned column, unsigned limit, unsigned penalty_per_column) {
    return column > limit ? penalty_per_column * (column - limit) : 0;
}
