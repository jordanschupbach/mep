#include "c_format_line_layout.h"
#include "c_format_token_kind.h"

void cfmt_level_indent_init(CFmtLevelIndent *tracker, unsigned width, unsigned continuation_width,
                            unsigned start_level, int additional_indent)
{
    *tracker = (CFmtLevelIndent){.width = width, .continuation_width = continuation_width};
    for (unsigned i = 0; i < start_level; ++i)
        array_push(&tracker->levels, (int)(width * i + (unsigned)additional_indent));
}

void cfmt_level_indent_next(CFmtLevelIndent *tracker, unsigned level, bool directive, bool continuation)
{
    size_t count = (size_t)level + 1;
    if (tracker->levels.len < count) {
        array_reserve(&tracker->levels, count);
        while (tracker->levels.len < count) tracker->levels.items[tracker->levels.len++] = -1;
    }
    if (!directive) tracker->levels.len = count;
    unsigned base = level;
    while (base && tracker->levels.items[base] == -1) --base;
    int known = tracker->levels.items[base];
    tracker->indent = (known == -1 ? 0 : (unsigned)known) + (level - base) * tracker->width;
    if (continuation) tracker->indent = level * tracker->width + tracker->continuation_width;
}

void cfmt_level_indent_unmodified(CFmtLevelIndent *tracker, unsigned level, unsigned original_column,
                                  bool directive, bool continuation, bool comment)
{
    if (directive || continuation || (comment && tracker->levels.items[level] != -1)) return;
    tracker->levels.items[level] = (int)original_column;
}

void cfmt_level_indent_free(CFmtLevelIndent *tracker)
{
    array_free(&tracker->levels);
}

CFmtFirstTokenEdit cfmt_line_first_token(const CFmtFirstTokenLayout *layout)
{
    CFmtFirstTokenEdit edit = {.cached_newlines = layout->cached_newlines};
    if (layout->eof) {
        edit.newlines = layout->original_newlines ? 1 : 0;
        edit.indent = edit.newlines ? layout->newline_indent : 0;
        return edit;
    }
    if (edit.cached_newlines < 0) {
        unsigned max_newlines = layout->max_empty_lines + 1;
        unsigned newlines = layout->original_newlines < max_newlines ? layout->original_newlines : max_newlines;
        if (layout->closing_brace_at_end || (!layout->has_previous_line && layout->level > 0)) {
            if (newlines > 1) newlines = 1;
        }
        if (newlines == 0 && !layout->first) newlines = 1;
        if (layout->first && !layout->unescaped_newline) newlines = 0;
        if (!layout->keep_empty_lines_at_start && layout->previous_opens_block) newlines = 1;
        edit.cached_newlines = (int)newlines;
    }
    edit.newlines = (unsigned)edit.cached_newlines;
    edit.indent = edit.cached_newlines > 0 ? layout->newline_indent : layout->indent;
    if (layout->directive_or_import) edit.indent = 0;
    edit.continues_directive = layout->directive && !layout->unescaped_newline;
    return edit;
}

unsigned cfmt_line_column_limit(unsigned limit, bool directive, bool has_next,
                                bool next_directive, bool next_unescaped_newline)
{
    bool continued = directive && (!has_next || (next_directive && !next_unescaped_newline));
    return limit - (continued ? 2u : 0u);
}

unsigned cfmt_line_merge_column_limit(unsigned limit, bool directive, bool has_next,
                                      bool next_unescaped_newline, bool next_eof)
{
    if (directive && has_next && !next_unescaped_newline && !next_eof)
        return limit < 2 ? 0 : limit - 2;
    return limit;
}

static bool conditional_directive(uint8_t directive) {
    switch (directive) {
    case CFMT_PP_if_:
    case CFMT_PP_ifdef:
    case CFMT_PP_ifndef:
    case CFMT_PP_elif:
    case CFMT_PP_elifdef:
    case CFMT_PP_elifndef:
    case CFMT_PP_else_:
    case CFMT_PP_endif:
        return true;
    default:
        return false;
    }
}

void cfmt_line_finalize(CFmtJoinToken (*describe)(const void *), void (*finalize)(void *), void *first) {
    CFmtJoinToken start = describe(first);
    if (start.kind == CFMT_TOK_hash && !start.previous && start.next &&
        conditional_directive(describe(start.next).directive)) first = start.next;
    for (void *token = first; token; token = describe(token).next) finalize(token);
}

static void edit_first(const CFmtLinePass *pass, CFmtJoinLine current, CFmtJoinLine previous,
                       unsigned indent, unsigned newline_indent) {
    const CFmtJoinRules *rules = pass->join;
    CFmtJoinToken root = rules->token(current.first);
    bool closing = false;
    if (root.kind == CFMT_TOK_r_brace) {
        CFmtJoinToken after = root.next ? rules->token(root.next) : (CFmtJoinToken){0};
        closing = !root.next || (after.kind == CFMT_TOK_semi && !after.next);
    }
    bool previous_opens = !pass->keep_empty_lines_at_start && previous.last &&
                          rules->token(previous.last).kind == CFMT_TOK_l_brace &&
                          !cfmt_line_starts_extern_block(rules, previous);
    CFmtFirstTokenLayout layout = {
        .original_newlines = root.original_newlines,
        .max_empty_lines = pass->max_empty_lines,
        .level = current.level,
        .indent = indent,
        .newline_indent = newline_indent,
        .cached_newlines = root.cached_newlines,
        .eof = root.kind == CFMT_TOK_eof,
        .closing_brace_at_end = closing,
        .has_previous_line = previous.first != NULL,
        .first = root.first,
        .unescaped_newline = root.unescaped_newline,
        .keep_empty_lines_at_start = pass->keep_empty_lines_at_start,
        .previous_opens_block = previous_opens,
        .directive_or_import = current.type == CFMT_LINE_DIRECTIVE || current.type == CFMT_LINE_IMPORT,
        .directive = current.directive,
    };
    pass->edit_first(pass->context, current.first, cfmt_line_first_token(&layout));
}

static size_t next_merged(const CFmtJoinRules *rules, CFmtLevelIndent *tracker, size_t *cursor, bool dry_run) {
    size_t index = *cursor;
    if (index == rules->count) return index;
    CFmtJoinLine current = rules->line(rules->lines, index);
    cfmt_level_indent_next(tracker, current.level, current.directive, current.continuation);
    unsigned count = cfmt_line_join_count(rules, index, tracker->indent);
    if (!dry_run) cfmt_line_join_apply(rules, index, count);
    *cursor += count + 1;
    return index;
}

unsigned cfmt_format_line_pass(const CFmtLinePass *pass, bool dry_run, int additional_indent) {
    const CFmtJoinRules *rules = pass->join;
    if (!rules->count) return 0;
    CFmtLevelIndent tracker;
    cfmt_level_indent_init(&tracker, pass->indent_width, pass->continuation_width,
                           rules->line(rules->lines, 0).level, additional_indent);
    unsigned penalty = 0;
    size_t cursor = 0;
    size_t previous_index = rules->count;
    size_t index = next_merged(rules, &tracker, &cursor, dry_run);
    while (index != rules->count) {
        CFmtJoinLine current = rules->line(rules->lines, index);
        CFmtJoinLine previous = previous_index != rules->count ? rules->line(rules->lines, previous_index)
                                                             : (CFmtJoinLine){0};
        CFmtJoinToken root = rules->token(current.first);
        unsigned indent = tracker.indent;
        size_t next;
        if (current.type != CFMT_LINE_INVALID) {
            if (!dry_run) edit_first(pass, current, previous, indent, root.kind == CFMT_TOK_eof ? 0 : indent);
            next = next_merged(rules, &tracker, &cursor, dry_run);
            bool has_next = next != rules->count;
            CFmtJoinLine lookahead = has_next ? rules->line(rules->lines, next) : (CFmtJoinLine){0};
            unsigned limit = cfmt_line_column_limit(rules->column_limit, current.directive, has_next,
                                                   lookahead.directive,
                                                   has_next && rules->token(lookahead.first).unescaped_newline);
            bool search = rules->token(current.last).total + indent > limit && current.type != CFMT_LINE_IMPORT;
            penalty += pass->format(pass->context, rules->lines, index, indent, search, dry_run);
        } else {
            bool starts_line = root.original_newlines > 0 || root.first;
            if (starts_line)
                cfmt_level_indent_unmodified(&tracker, current.level, root.original_column, current.directive,
                                             current.continuation, root.kind == CFMT_TOK_comment);
            if (!dry_run) {
                if (starts_line) edit_first(pass, current, previous, root.original_column, root.original_column);
                else pass->preserve(pass->context, current.first, current.directive);
                for (void *token = root.next; token; token = rules->token(token).next)
                    pass->preserve(pass->context, token, current.directive);
            }
            next = next_merged(rules, &tracker, &cursor, dry_run);
        }
        if (!dry_run) cfmt_line_finalize(rules->token, pass->finalize, current.first);
        previous_index = index;
        index = next;
    }
    cfmt_level_indent_free(&tracker);
    return penalty;
}

CFmtChildEdit cfmt_line_child_edit(CFmtChildLayout layout) {
    if (layout.newline) {
        return (CFmtChildEdit){
            .action = CFMT_CHILD_BLOCK,
            .additional_indent = (int)layout.indent - (int)(layout.level * layout.indent_width),
        };
    }
    if (layout.must_break || layout.previous_comment || layout.count > 1 || layout.trailing_comment ||
        (layout.column_limit && layout.length + layout.column + 2 > layout.column_limit))
        return (CFmtChildEdit){.action = CFMT_CHILD_REJECT};
    return (CFmtChildEdit){
        .action = CFMT_CHILD_INLINE,
        .inline_indent = layout.column + 1,
    };
}
