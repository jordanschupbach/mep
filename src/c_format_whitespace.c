#include "c_format_whitespace.h"
#include "base/array.h"

#include <limits.h>
#include <string.h>
static void append_repeat(Str *text, unsigned count, char byte)
{
    if (count == 0) return;
    str_reserve(text, text->len + count);
    memset(text->ptr + text->len, byte, count);
    text->len += count;
    text->ptr[text->len] = '\0';
}

static void append_indent(Str *text, const CFmtWhitespace *change)
{
    unsigned spaces = change->spaces;
    unsigned width = change->tab_width;
    if (change->tab_style == CFMT_TAB_ALWAYS) {
        if (!width) {
            if (spaces == 1) str_push(text, ' ');
            return;
        }
        unsigned first_tab = width - change->start_column % width;
        if (spaces >= first_tab && spaces != 1) {
            spaces -= first_tab;
            append_repeat(text, 1 + spaces / width, '\t');
            spaces %= width;
        }
    } else if (change->tab_style != CFMT_TAB_NEVER && change->start_column == 0 && width) {
        unsigned indent = spaces;
        if (change->tab_style == CFMT_TAB_FOR_INDENTATION ||
            (change->tab_style == CFMT_TAB_ALIGN_WITH_SPACES && change->aligned)) {
            indent = change->indent_level * change->indent_width;
            if (indent > spaces) indent = spaces;
        }
        unsigned tabs = indent / width;
        append_repeat(text, tabs, '\t');
        spaces -= tabs * width;
    }
    append_repeat(text, spaces, ' ');
}

Str cfmt_whitespace_render(const CFmtWhitespace *change)
{
    Str text = str_from(change->postfix);
    const char *newline = change->crlf ? "\r\n" : "\n";
    // Column shifts can wrap a negative value into the unsigned change fields.
    int column = (int)change->escaped_column;
    int64_t first_padding = (int64_t)column - (int)change->previous_end_column - 1;
    unsigned padding = first_padding > 1 ? (unsigned)first_padding : 1;
    for (unsigned i = 0; i < change->newlines; ++i) {
        if (change->escaped) {
            append_repeat(&text, padding, ' ');
            str_push(&text, '\\');
            padding = column > 0 ? (unsigned)(column - 1) : 0;
        }
        str_append_cstr(&text, newline);
    }
    append_indent(&text, change);
    str_append(&text, change->prefix);
    return text;
}

CFmtReplacements cfmt_whitespace_edits(StrView source, const CFmtWhitespaceEdit *edits, size_t count)
{
    CFmtReplacements replacements = ARRAY_INIT;
    for (size_t i = 0; i < count; ++i) {
        const CFmtWhitespaceEdit *edit = &edits[i];
        if (i > 0 && edits[i - 1].start == edit->start &&
            (edits[i - 1].end != edit->start || edit->end == edit->start)) continue;
        if (!edit->replace) continue;
        Str rendered = cfmt_whitespace_render(&edit->layout);
        size_t length = edit->end - edit->start;
        if (sv_eq(sv_sub(source, edit->start, length), str_view(&rendered))) {
            str_free(&rendered);
            continue;
        }
        array_push(&replacements, ((CFmtReplacement){edit->start, length, rendered}));
    }
    return replacements;
}

void cfmt_whitespace_measure(StrView source, CFmtLineBreak *changes, size_t count)
{
    if (count == 0) return;
    changes[0].previous_end_column = 0;
    size_t last_outside = 0;
    for (size_t i = 1; i < count; ++i) {
        CFmtLineBreak *current = &changes[i];
        CFmtLineBreak *previous = &changes[i - 1];
        size_t length = current->start - previous->end;
        size_t remaining = source.len - previous->end;
        if (length > remaining) length = remaining;
        const char *begin = source.ptr ? source.ptr + previous->end : NULL;
        const char *newline = length ? memchr(begin, '\n', length) : NULL;
        unsigned token_length;
        if (newline) {
            token_length = (unsigned)((size_t)(newline - begin) + previous->prefix_length);
        } else {
            token_length = (unsigned)(current->start - previous->end +
                                      current->postfix_length + previous->prefix_length);
            if (!previous->inside_token && token_length > previous->token_width)
                token_length = previous->token_width;
        }
        previous->token_length = token_length;
        if (previous->inside_token && previous->newlines == 0)
            changes[last_outside].token_length += token_length + (unsigned)previous->spaces;
        else
            last_outside = i - 1;
        current->previous_end_column = previous->start_column + previous->token_length;
        previous->trailing_comment = (current->newlines || current->eof ||
                                      (current->inside_token && current->comment)) &&
                                     previous->comment && current->start != previous->end;
    }
    changes[count - 1].token_length = 0;
    changes[count - 1].trailing_comment = changes[count - 1].comment;
    size_t last_comment = SV_NPOS;
    for (size_t i = 0; i < count; ++i) {
        CFmtLineBreak *change = &changes[i];
        if (change->inside_token && change->newlines == 0) change->trailing_comment = false;
        change->block_comment_start = SV_NPOS;
        change->indentation_offset = 0;
        if (!change->comment) {
            last_comment = SV_NPOS;
        } else if (change->line_comment || !change->inside_token) {
            last_comment = i;
        } else if (last_comment != SV_NPOS) {
            change->block_comment_start = last_comment;
            change->indentation_offset =
                (int)change->start_column - (int)changes[last_comment].start_column;
        }
    }
}

static int spelling_column(StrView source, size_t offset)
{
    size_t line_start = offset;
    while (line_start != 0 && source.ptr[line_start - 1] != '\n') --line_start;
    return (int)(offset - line_start + 1);
}

static void shift_comments(CFmtLineBreak *changes, size_t count, size_t start, size_t end, int column)
{
    for (size_t i = start; i < end; ++i) {
        CFmtLineBreak *change = &changes[i];
        int shift = change->trailing_comment ? column - (int)change->start_column : 0;
        if (change->block_comment_start != SV_NPOS) {
            shift = change->indentation_offset + (int)changes[change->block_comment_start].start_column -
                    (int)change->start_column;
        }
        if (shift <= 0) continue;
        change->spaces += shift;
        if (i + 1 < count) changes[i + 1].previous_end_column += (unsigned)shift;
        change->start_column += (unsigned)shift;
    }
}

void cfmt_whitespace_align_comments(StrView source, CFmtLineBreak *changes, size_t count,
                                    unsigned column_limit, unsigned indent_width)
{
    size_t sequence_start = 0;
    bool break_before_next = false;
    int min_column = 0;
    int max_column = INT_MAX;
    unsigned newlines = 0;
    for (size_t i = 0; i < count; ++i) {
        const CFmtLineBreak *change = &changes[i];
        if (change->block_comment_start != SV_NPOS) continue;
        newlines += change->newlines;
        if (!change->trailing_comment) continue;
        int change_min = (int)change->start_column;
        int change_max = change_min;
        if (change->replace && column_limit >= change->token_length)
            change_max = (int)(column_limit - change->token_length);
        if (i + 1 < count && changes[i + 1].continues_directive && change_max >= 2)
            change_max -= 2;

        bool aligned_with_next = false;
        if (change->newlines > 0) {
            int comment_column = spelling_column(source, change->end);
            for (size_t j = i + 1; j < count; ++j) {
                if (changes[j].comment) continue;
                int next_column = spelling_column(source, changes[j].end);
                aligned_with_next = comment_column == next_column ||
                                    comment_column == next_column + (int)indent_width;
                break;
            }
        }
        if (change->skip_trailing_alignment) {
            shift_comments(changes, count, sequence_start, i, min_column);
            min_column = 0;
            max_column = INT_MAX;
            sequence_start = i + 1;
        } else if (break_before_next || newlines > 1 || change_min > max_column ||
                   change_max < min_column || aligned_with_next ||
                   (change->newlines == 1 && i > 0 && !changes[i - 1].trailing_comment)) {
            shift_comments(changes, count, sequence_start, i, min_column);
            min_column = change_min;
            max_column = change_max;
            sequence_start = i;
        } else {
            if (change_min > min_column) min_column = change_min;
            if (change_max < max_column) max_column = change_max;
        }
        break_before_next = i == 0 || change->newlines > 1 ||
                            (change->newlines == 1 && sequence_start == i);
        newlines = 0;
    }
    shift_comments(changes, count, sequence_start, count, min_column);
}

void cfmt_whitespace_align_macros(CFmtMacroLine *lines, size_t count, unsigned right_column)
{
    size_t start = 0;
    unsigned column = right_column;
    for (size_t i = 0; i < count; ++i) {
        if (lines[i].continues_directive) {
            unsigned backslash_column = lines[i].previous_end_column + 2;
            if (backslash_column > column) column = backslash_column;
            continue;
        }
        for (size_t j = start; j < i; ++j) {
            lines[j].escaped_column = lines[j].previous_end_column + 1 > column ? 0 : column;
        }
        start = i + 1;
        column = right_column;
    }
    for (size_t j = start; j < count; ++j) {
        lines[j].escaped_column = lines[j].previous_end_column + 1 > column ? 0 : column;
    }
}

typedef ARRAY(size_t) ScopeIndices;

typedef struct CFmtAlignment {
    CFmtAlignmentChange *changes;
    size_t count;
    unsigned column_limit;
    bool bin_pack_arguments, align_pointers_right;
    ScopeIndices scopes;
} CFmtAlignment;

static int compare_scope(const CFmtAlignmentChange *a, const CFmtAlignmentChange *b)
{
    if (a->indent != b->indent) return a->indent < b->indent ? -1 : 1;
    if (a->nesting != b->nesting) return a->nesting < b->nesting ? -1 : 1;
    return (a->conditional_level > b->conditional_level) - (a->conditional_level < b->conditional_level);
}

static bool shift_nested_line(const CFmtAlignment *alignment, size_t start, size_t i)
{
    const CFmtAlignmentChange *changes = alignment->changes;
    size_t scope = array_last(&alignment->scopes);
    unsigned opening = changes[scope - 1].flags;
    unsigned outer = scope - start > 1 ? changes[scope - 2].flags : 0;
    unsigned current = changes[i].flags;
    if (opening & CFMT_ALIGN_FUNCTION) return true;
    if (opening & CFMT_ALIGN_LAMBDA_BRACE) return false;
    if (outer & CFMT_ALIGN_FUNCTION) return true;
    if ((outer & (CFMT_ALIGN_IDENTIFIER | CFMT_ALIGN_TEMPLATE_CLOSE)) &&
        (opening & CFMT_ALIGN_LEFT_PAREN) && !(changes[scope].flags & CFMT_ALIGN_LAMBDA_SQUARE)) {
        if ((current & CFMT_ALIGN_MATCHING_LAMBDA_BRACE) || changes[scope].newlines) return false;
        return (current & CFMT_ALIGN_INITIALIZER_BRACE) || alignment->bin_pack_arguments;
    }
    if (current & (CFMT_ALIGN_CONDITIONAL | CFMT_ALIGN_DESIGNATOR | CFMT_ALIGN_FOLLOWS_CONDITIONAL))
        return true;
    if (scope - start > 1 && (opening & CFMT_ALIGN_LEFT_BRACE)) {
        if ((outer & CFMT_ALIGN_IDENTIFIER) && (current & CFMT_ALIGN_INITIALIZER_BRACE)) return true;
        if (!(outer & CFMT_ALIGN_IDENTIFIER) && !(current & CFMT_ALIGN_RIGHT_BRACE)) {
            for (size_t j = 0; j < alignment->scopes.len; ++j) {
                if (changes[alignment->scopes.items[j] - 1].flags & CFMT_ALIGN_LAMBDA_BRACE) return false;
            }
            return changes[scope].newlines == 0;
        }
    }
    return (opening & CFMT_ALIGN_TEMPLATE_OPEN) != 0;
}

static void align_token_sequence(CFmtAlignment *alignment, size_t start, size_t end, unsigned column)
{
    CFmtAlignmentChange *changes = alignment->changes;
    ScopeIndices *scopes = &alignment->scopes;
    array_clear(scopes);
    bool matched = false;
    int shift = 0;
    for (size_t i = start; i < end; ++i) {
        CFmtAlignmentChange *change = &changes[i];
        if (scopes->len && compare_scope(change, &changes[array_last(scopes)]) < 0) --scopes->len;
        if (i > start) {
            size_t previous = i - 1;
            while (previous > start && (changes[previous].flags & CFMT_ALIGN_COMMENT)) --previous;
            if (compare_scope(change, &changes[previous]) > 0) array_push(scopes, i);
        }
        bool continued_string = i > start && (change->flags & changes[i - 1].flags & CFMT_ALIGN_STRING);
        bool skip_match = scopes->len || continued_string;
        if (change->newlines && !skip_match) {
            shift = 0;
            matched = false;
        }
        if (!matched && !skip_match && (change->flags & CFMT_ALIGN_MATCH)) {
            matched = true;
            shift = (int)column - (int)change->column;
            change->spaces += shift;
            if (!change->newlines && change->spaces < (int)change->min_spaces)
                change->spaces = (int)change->min_spaces;
        }
        if (!shift) continue;
        if (scopes->len && change->newlines && shift_nested_line(alignment, start, i)) change->spaces += shift;
        if (continued_string) change->spaces += shift;
        change->column += (unsigned)shift;
        if (i + 1 < alignment->count) changes[i + 1].previous_end_column += (unsigned)shift;
        if (alignment->align_pointers_right && change->spaces &&
            !(change->flags & (CFMT_ALIGN_EQUAL | CFMT_ALIGN_RIGHT_PAREN | CFMT_ALIGN_TEMPLATE_CLOSE))) {
            for (size_t j = i; j > 0 && (changes[j - 1].flags & CFMT_ALIGN_POINTER); --j) {
                changes[j].spaces -= shift;
                changes[j - 1].spaces += shift;
                changes[j - 1].column += (unsigned)shift;
            }
        }
    }
}

typedef struct CFmtAlignmentSequence {
    size_t start, end;
    unsigned left_width, right_width;
} CFmtAlignmentSequence;

static void align_current_sequence(CFmtAlignment *alignment, CFmtAlignmentSequence *sequence)
{
    if (sequence->start && sequence->start < sequence->end)
        align_token_sequence(alignment, sequence->start, sequence->end, sequence->left_width);
    *sequence = (CFmtAlignmentSequence){0};
}

static size_t align_scope(CFmtAlignment *alignment, size_t start)
{
    CFmtAlignmentChange *changes = alignment->changes;
    CFmtAlignmentSequence sequence = {0};
    unsigned previous_commas = 0;
    unsigned commas = 0;
    bool matched = false;
    size_t i = start;
    while (i < alignment->count) {
        CFmtAlignmentChange *change = &changes[i];
        int scope = compare_scope(change, &changes[start]);
        if (scope < 0) break;
        if (change->newlines) {
            commas = 0;
            sequence.end = i;
            if (change->newlines > 1 || !matched) align_current_sequence(alignment, &sequence);
            if (i == 0 || !(change->flags & changes[i - 1].flags & CFMT_ALIGN_STRING))
                matched = false;
        }
        if (change->flags & CFMT_ALIGN_COMMA) {
            ++commas;
        } else if (scope > 0) {
            i = align_scope(alignment, i);
            continue;
        }
        if (change->flags & CFMT_ALIGN_MATCH) {
            if (matched || commas != previous_commas) align_current_sequence(alignment, &sequence);
            previous_commas = commas;
            matched = true;
            if (!sequence.start) sequence.start = i;
            unsigned right_width = change->token_length;
            for (size_t j = i + 1; j < alignment->count && changes[j].newlines == 0; ++j) {
                right_width += (unsigned)changes[j].spaces;
                if (!changes[j].inside_token) right_width += changes[j].token_length;
            }
            unsigned left = change->column > sequence.left_width ? change->column : sequence.left_width;
            unsigned right = right_width > sequence.right_width ? right_width : sequence.right_width;
            if (alignment->column_limit && alignment->column_limit < left + right) {
                align_current_sequence(alignment, &sequence);
                sequence.start = i;
                sequence.left_width = change->column;
                sequence.right_width = right_width;
            } else {
                sequence.left_width = left;
                sequence.right_width = right;
            }
        }
        ++i;
    }
    sequence.end = i;
    align_current_sequence(alignment, &sequence);
    return i;
}

int cfmt_whitespace_conditional_level(CFmtConditionalNesting *nesting, const bool *opens,
                                      size_t open_count, unsigned close_count)
{
    for (size_t i = 0; i < open_count; ++i) {
        cfmt_whitespace_conditional_push(nesting, opens[i]);
    }
    int level = nesting->level;
    while (close_count && nesting->open.len) {
        if (array_pop(&nesting->open)) --nesting->level;
        --close_count;
    }
    return level;
}

void cfmt_whitespace_conditional_push(CFmtConditionalNesting *nesting, bool conditional)
{
    if (conditional) ++nesting->level;
    array_push(&nesting->open, conditional);
}

void cfmt_whitespace_conditional_free(CFmtConditionalNesting *nesting)
{
    array_free(&nesting->open);
    nesting->level = 0;
}

void cfmt_whitespace_align_conditionals(CFmtAlignmentChange *changes, size_t count, unsigned column_limit,
                                        bool bin_pack_arguments, bool align_pointers_right)
{
    CFmtAlignment alignment = {changes, count, column_limit, bin_pack_arguments, align_pointers_right, ARRAY_INIT};
    align_scope(&alignment, 0);
    array_free(&alignment.scopes);
}

void cfmt_whitespace_record(CFmtWhitespaceChanges *changes, CFmtWhitespaceChange change,
                            StrView postfix, StrView prefix)
{
    change.order = changes->len;
    change.postfix = str_from(postfix);
    change.prefix = str_from(prefix);
    array_push(changes, change);
}

void cfmt_whitespace_changes_free(CFmtWhitespaceChanges *changes)
{
    for (size_t i = 0; i < changes->len; ++i) {
        str_free(&changes->items[i].postfix);
        str_free(&changes->items[i].prefix);
    }
    array_free(changes);
}

static int compare_changes(const void *left, const void *right)
{
    const CFmtWhitespaceChange *a = left;
    const CFmtWhitespaceChange *b = right;
    if (a->start != b->start) return a->start < b->start ? -1 : 1;
    if (a->end != b->end) return a->end < b->end ? -1 : 1;
    return (a->order > b->order) - (a->order < b->order);
}

CFmtReplacements cfmt_whitespace_generate(StrView source, CFmtWhitespaceChanges *changes,
                                          CFmtWhitespaceStyle style, CFmtWhitespaceDescribe describe)
{
    if (changes->len == 0) return (CFmtReplacements)ARRAY_INIT;
    qsort(changes->items, changes->len, sizeof(*changes->items), compare_changes);
    size_t count = changes->len;
    typedef ARRAY(CFmtLineBreak) Breaks;
    typedef ARRAY(CFmtAlignmentChange) Alignment;
    typedef ARRAY(CFmtMacroLine) MacroLines;
    typedef ARRAY(CFmtWhitespaceEdit) Edits;
    Breaks breaks = ARRAY_INIT;
    Alignment alignment = ARRAY_INIT;
    MacroLines macros = ARRAY_INIT;
    Edits edits = ARRAY_INIT;
    array_reserve(&breaks, count);
    if (style.align_conditionals) array_reserve(&alignment, count);
    CFmtConditionalNesting scopes = {0};
    for (size_t i = 0; i < count; ++i) {
        const CFmtWhitespaceChange *change = &changes->items[i];
        const void *previous_token =
            i > 0 && style.align_comments && change->newlines == 0 ? changes->items[i - 1].token : NULL;
        CFmtWhitespaceToken token = describe(change, previous_token, style.align_conditionals ? &scopes : NULL);
        array_push(&breaks, ((CFmtLineBreak){
            .start = change->start, .end = change->end,
            .postfix_length = change->postfix.len, .prefix_length = change->prefix.len,
            .token_width = token.width, .newlines = change->newlines, .start_column = change->column,
            .spaces = change->spaces, .inside_token = change->inside_token, .eof = token.eof,
            .comment = (token.flags & CFMT_ALIGN_COMMENT) != 0, .line_comment = token.line_comment,
            .replace = change->replace, .continues_directive = change->continued,
            .skip_trailing_alignment = token.skip_comment_alignment,
            .indent = token.indent,
        }));
        if (style.align_conditionals) {
            array_push(&alignment, ((CFmtAlignmentChange){
                .flags = token.flags, .indent = token.indent, .nesting = token.nesting,
                .conditional_level = token.conditional_level, .min_spaces = token.min_spaces,
                .newlines = change->newlines, .inside_token = change->inside_token,
                .column = change->column, .spaces = change->spaces,
            }));
        }
    }
    cfmt_whitespace_conditional_free(&scopes);
    cfmt_whitespace_measure(source, breaks.items, count);
    if (style.align_conditionals) {
        for (size_t i = 0; i < count; ++i) {
            alignment.items[i].token_length = breaks.items[i].token_length;
            alignment.items[i].previous_end_column = breaks.items[i].previous_end_column;
        }
        cfmt_whitespace_align_conditionals(alignment.items, count, style.column_limit,
                                           style.bin_pack_arguments, style.align_pointers_right);
        for (size_t i = 0; i < count; ++i) {
            breaks.items[i].start_column = alignment.items[i].column;
            breaks.items[i].previous_end_column = alignment.items[i].previous_end_column;
            breaks.items[i].spaces = alignment.items[i].spaces;
        }
        array_free(&alignment);
    }
    if (style.align_comments)
        cfmt_whitespace_align_comments(source, breaks.items, count, style.column_limit, style.indent_width);
    for (size_t i = 1; i < count; ++i) {
        const CFmtLineBreak *line = &breaks.items[i];
        if (line->newlines)
            array_push(&macros, ((CFmtMacroLine){line->previous_end_column, 0, line->continues_directive}));
    }
    cfmt_whitespace_align_macros(macros.items, macros.len, style.align_macros_right ? style.column_limit : 0);
    array_reserve(&edits, count);
    size_t macro_line = 0;
    for (size_t i = 0; i < count; ++i) {
        const CFmtWhitespaceChange *change = &changes->items[i];
        const CFmtLineBreak *line = &breaks.items[i];
        unsigned escaped_column = i > 0 && line->newlines ? macros.items[macro_line++].escaped_column : 0;
        int spaces = line->spaces > 0 ? line->spaces : 0;
        int column = (int)line->start_column;
        if (column < line->spaces) column = line->spaces;
        array_push(&edits, ((CFmtWhitespaceEdit){
            .start = line->start, .end = line->end, .replace = line->replace,
            .layout = {
                .postfix = str_view(&change->postfix), .prefix = str_view(&change->prefix),
                .tab_style = style.tab_style, .tab_width = style.tab_width, .indent_width = style.indent_width,
                .indent_level = line->indent,
                .spaces = (unsigned)spaces, .start_column = (unsigned)(column - spaces),
                .newlines = line->newlines, .previous_end_column = line->previous_end_column,
                .escaped_column = escaped_column, .aligned = change->aligned,
                .escaped = change->continued, .crlf = style.crlf,
            },
        }));
    }
    CFmtReplacements result = cfmt_whitespace_edits(source, edits.items, count);
    array_free(&edits);
    array_free(&macros);
    array_free(&breaks);
    return result;
}
