#include "c_format_block_comment.h"

#include "c_format_lex_support.h"

static bool blank(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\v' || ch == '\f' || ch == '\r';
}

static size_t left_blanks(StrView text) {
    size_t end = 0;
    while (end < text.len && blank(text.ptr[end])) ++end;
    return end;
}

static int nonnegative(int column) {
    return column < 0 ? 0 : column;
}

void cfmt_block_comment_init(CFmtBlockComment *comment, StrView text, unsigned start_column,
                             unsigned original_column, unsigned tail_length, unsigned tab_width,
                             bool first, bool directive, bool crlf, bool reflow, bool preserve) {
    *comment = (CFmtBlockComment){
        .text = text, .tail_length = tail_length, .tab_width = tab_width,
        .directive = directive, .reflow = reflow, .preserve = preserve, .last_line_needs_decoration = true,
    };
    StrView body = sv_sub(text, 2, text.len - 4);
    StrView separator = crlf ? (StrView){"\r\n", 2} : (StrView){"\n", 1};
    size_t start = 0;
    for (;;) {
        size_t end = sv_find(body, separator, start);
        StrView line = sv_sub(body, start, end == SV_NPOS ? SV_NPOS : end - start);
        array_push(&comment->lines, ((CFmtBlockCommentLine){line, line, 0}));
        if (end == SV_NPOS) break;
        start = end + separator.len;
    }
    CFmtBlockCommentLine *lines = comment->lines.items;
    size_t count = comment->lines.len;
    int delta = (int)start_column - (int)original_column;
    lines[0].column = (int)start_column + 2;
    for (size_t i = 1; i < count; ++i) {
        StrView left = lines[i - 1].original;
        size_t end = left.len;
        if (directive && end && left.ptr[end - 1] == '\\') --end;
        while (end && blank(left.ptr[end - 1])) --end;
        size_t content_offset = (size_t)(lines[i - 1].content.ptr - left.ptr);
        lines[i - 1].content = sv_sub(left, content_offset, end - content_offset);
        StrView current = lines[i].original;
        size_t blanks = left_blanks(current);
        lines[i].content = sv_tail(current, blanks);
        lines[i].column = (int)cfmt_column_width_tabs(sv_sub(current, 0, blanks), 0, tab_width) + delta;
    }

    unsigned decoration_column = start_column + 1;
    if (count > 1 && sv_starts_with(lines[1].content, (StrView){"**", 2}) &&
        (unsigned)lines[1].column == start_column) decoration_column = start_column;
    StrView decoration = {"* ", count == 1 && !first ? 0 : 2};
    for (size_t i = 1; i < count && decoration.len; ++i) {
        StrView content = lines[i].content;
        if (i + 1 == count && !content.len) break;
        if (i + 1 < count && content.len && sv_starts_with(decoration, content)) continue;
        while (!sv_starts_with(content, decoration)) --decoration.len;
    }
    comment->decoration = decoration;
    int break_indent = lines[0].column + 1;
    for (size_t i = 1; i < count; ++i) {
        CFmtBlockCommentLine *line = &lines[i];
        if (!line->content.len) {
            if (i + 1 == count) {
                comment->last_line_needs_decoration = false;
                if (decoration.len) line->column = (int)decoration_column;
            } else if (!decoration.len) {
                line->column = 0;
            }
            continue;
        }
        size_t prefix = sv_starts_with(decoration, line->content) ? line->content.len : decoration.len;
        if (prefix) line->column = (int)(decoration_column + (unsigned)prefix);
        line->content = sv_tail(line->content, prefix);
        if (!sv_starts_with(decoration, line->content) && nonnegative(line->column) < break_indent)
            break_indent = nonnegative(line->column);
    }
    comment->break_indent = break_indent > (int)decoration.len ? break_indent : (int)decoration.len;
}

void cfmt_block_comment_free(CFmtBlockComment *comment) {
    array_free(&comment->lines);
}

unsigned cfmt_block_comment_range(const CFmtBlockComment *comment, unsigned line, unsigned offset,
                                  size_t length, unsigned column) {
    return cfmt_column_width_tabs(sv_sub(comment->lines.items[line].content, offset, length),
                                  column, comment->tab_width);
}

unsigned cfmt_block_comment_remaining(const CFmtBlockComment *comment, unsigned line, unsigned offset,
                                      unsigned column) {
    CFmtBlockCommentLine current = comment->lines.items[line];
    unsigned length = comment->tail_length + cfmt_block_comment_range(comment, line, offset, SV_NPOS, column);
    if (line + 1 == comment->lines.len) {
        length += 2;
        if (offset >= current.content.len && sv_starts_with(sv_trim_left(current.original), comment->decoration))
            length -= (unsigned)comment->decoration.len;
    }
    return length;
}

unsigned cfmt_block_comment_start(const CFmtBlockComment *comment, unsigned line, bool after_break) {
    return (unsigned)(after_break ? comment->break_indent : nonnegative(comment->lines.items[line].column));
}

CFmtTextSplit cfmt_block_comment_split(const CFmtBlockComment *comment, unsigned line, unsigned offset,
                                       unsigned limit, unsigned column) {
    StrView content = comment->lines.items[line].content;
    if (!comment->reflow || cfmt_comment_pragma(content)) return (CFmtTextSplit){SV_NPOS, 0};
    bool star = comment->decoration.len && comment->decoration.ptr[comment->decoration.len - 1] == '*';
    return cfmt_comment_split(sv_tail(content, offset), column, limit, comment->tab_width, star);
}

CFmtTextSplit cfmt_block_comment_reflow(const CFmtBlockComment *comment, unsigned line) {
    if (!line || !comment->reflow || comment->preserve) return (CFmtTextSplit){SV_NPOS, 0};
    CFmtBlockCommentLine current = comment->lines.items[line];
    StrView original = sv_tail(current.original, left_blanks(current.original));
    StrView pragma = original.len && original.ptr[0] == '*' ? sv_tail(original, 1) : current.content;
    if (cfmt_comment_pragma(pragma) || !cfmt_comment_may_reflow(current.content)) return (CFmtTextSplit){SV_NPOS, 0};
    size_t start = left_blanks(current.content);
    return (CFmtTextSplit){0, start == current.content.len ? 0 : (unsigned)start};
}

CFmtBlockCommentEdit cfmt_block_comment_edit(const CFmtBlockComment *comment, CFmtWrapEdit edit) {
    CFmtBlockCommentLine current = comment->lines.items[edit.line];
    CFmtBlockCommentEdit out = {.directive = comment->directive, .apply = true};
    switch (edit.kind) {
    case CFMT_WRAP_LINE_START:
    case CFMT_WRAP_REFLOW: {
        if (!edit.line) return (CFmtBlockCommentEdit){0};
        StrView previous = comment->lines.items[edit.line - 1].content;
        out.offset = (unsigned)(previous.ptr + previous.len - comment->text.ptr);
        if (edit.kind == CFMT_WRAP_REFLOW) {
            out.length = (unsigned)(current.content.ptr + left_blanks(current.content) - comment->text.ptr) - out.offset;
            out.prefix = (StrView){" ", 1};
        } else {
            out.length = (unsigned)(current.content.ptr - comment->text.ptr) - out.offset;
            out.prefix = comment->decoration;
            bool last = edit.line + 1 == comment->lines.len;
            if (!current.content.len && last && !comment->last_line_needs_decoration) out.prefix.len = 0;
            if ((!current.content.len && !last) || (current.content.len && current.column == 1)) {
                if (out.prefix.len > 1) out.prefix.len = 1;
            }
            out.indent = current.column - (int)out.prefix.len;
            out.newlines = 1;
        }
        return out;
    }
    case CFMT_WRAP_COMPRESS:
    case CFMT_WRAP_INSERT_BREAK: {
        StrView tail = sv_tail(current.content, edit.tail);
        out.offset = (unsigned)((size_t)(tail.ptr - comment->text.ptr) + edit.split.offset);
        out.length = edit.split.whitespace;
        if (edit.kind == CFMT_WRAP_COMPRESS) {
            out.directive = false;
            out.indent = 1;
        } else {
            out.prefix = comment->decoration;
            unsigned indent = (unsigned)comment->break_indent;
            if (edit.line + 1 == comment->lines.len && tail.len == edit.split.offset + edit.split.whitespace) {
                out.prefix.len = 0;
                if (indent >= 2) indent -= 2;
            }
            out.prefix_spaces = edit.indent;
            out.indent = (int)(indent - (unsigned)out.prefix.len);
            out.newlines = 1;
        }
        return out;
    }
    case CFMT_WRAP_TRAILING_BREAK:
        return (CFmtBlockCommentEdit){0};
    }
    return (CFmtBlockCommentEdit){0};
}
