#include "c_format_line_comment.h"

#include "c_format_lex_support.h"

#include <ctype.h>

static bool blank(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\v' || ch == '\f' || ch == '\r';
}

static size_t left_blanks(StrView text) {
    size_t i = 0;
    while (i < text.len && blank(text.ptr[i])) ++i;
    return i;
}

static size_t last_content(StrView text) {
    size_t end = text.len;
    while (end && blank(text.ptr[end - 1])) --end;
    return end;
}

static bool no_space_before_content(StrView content, StrView token_text) {
    unsigned char ch = (unsigned char)content.ptr[0];
    unsigned bytes = cfmt_code_point_bytes((char)ch);
    if (cfmt_column_width(sv_sub(content, 0, bytes)) != 1) return false;
    if (ch == '#' && token_text.ptr[0] != '#') return false;
    return ch == '\\' || (ch < 0x80 && ispunct(ch)) || ch == ' ' || ch == '\t';
}

void cfmt_line_comment_init(CFmtLineComment *section, const void *first,
                            CFmtCommentToken (*describe)(const void *token), unsigned column, unsigned tab_width,
                            bool directive, bool reflow) {
    *section = (CFmtLineComment){
        .start_column = column, .tab_width = tab_width, .directive = directive, .reflow = reflow,
    };
    unsigned carry_space = 0;
    for (const void *at = first; at;) {
        CFmtCommentToken token = describe(at);
        if (!token.line_comment) break;
        if (at == first) section->finalized = token.finalized;
        else section->consumed_section = true;
        section->next = token.next;
        size_t start = 0;
        for (;;) {
            size_t end = sv_find_char(token.text, '\n', start);
            StrView line = sv_sub(token.text, start, end == SV_NPOS ? SV_NPOS : end - start);
            line = sv_tail(line, left_blanks(line));
            StrView original_prefix = cfmt_comment_indent_prefix(line);
            if (!original_prefix.ptr) original_prefix.ptr = line.ptr;
            StrView content = sv_tail(line, original_prefix.len);
            size_t prefix_end = last_content(original_prefix);
            unsigned spaces = (unsigned)(original_prefix.len - prefix_end);
            bool no_space = content.len && no_space_before_content(content, token.text);
            size_t prior = section->lines.len;
            if (!prior ||
                !sv_eq(sv_sub(original_prefix, 0, prefix_end),
                       sv_sub(section->lines.items[prior - 1].original_prefix, 0,
                              last_content(section->lines.items[prior - 1].original_prefix))))
                carry_space = !spaces && content.len && !no_space;
            StrView prefix = original_prefix;
            unsigned requested = 0, added = 0;
            if (content.len) {
                requested = spaces + carry_space < 1 ? 1 - spaces : carry_space;
                bool requires_space = !no_space || (content.ptr[0] == '}' && carry_space);
                if (!(at != first && token.formatting) && (spaces || requires_space)) added = requested;
            } else {
                prefix.len -= spaces;
            }
            size_t content_end = last_content(content);
            if (content_end) content.len = content_end;
            CFmtLineCommentLine row = {
                .token = at, .text = token.text, .original = line, .content = content,
                .original_prefix = original_prefix, .prefix = prefix, .prefix_spaces = added,
                .requested_spaces = requested,
                .column = column + cfmt_column_width_tabs(prefix, column, tab_width) + added,
                .formatting = token.formatting,
            };
            array_push(&section->lines, row);
            if (end == SV_NPOS) break;
            start = end + 1;
        }
        at = token.next;
        if (at && !describe(at).continues) break;
    }
}

void cfmt_line_comment_free(CFmtLineComment *section) {
    array_free(&section->lines);
}

unsigned cfmt_line_comment_range(const CFmtLineComment *section, unsigned line, unsigned offset,
                                 size_t length, unsigned column) {
    return cfmt_column_width_tabs(sv_sub(section->lines.items[line].content, offset, length),
                                  column, section->tab_width);
}

CFmtTextSplit cfmt_line_comment_split(const CFmtLineComment *section, unsigned line, unsigned offset,
                                      unsigned limit, unsigned column) {
    StrView content = section->lines.items[line].content;
    if (!section->reflow || cfmt_comment_pragma(content)) return (CFmtTextSplit){SV_NPOS, 0};
    return cfmt_comment_split(sv_tail(content, offset), column, limit, section->tab_width, false);
}

CFmtTextSplit cfmt_line_comment_reflow(const CFmtLineComment *section, unsigned line) {
    if (!line || !section->reflow || section->finalized) return (CFmtTextSplit){SV_NPOS, 0};
    CFmtLineCommentLine row = section->lines.items[line];
    StrView pragma = sv_starts_with(row.original, (StrView){"//", 2}) ? sv_tail(row.original, 2) : row.content;
    if (row.formatting || cfmt_comment_pragma(pragma) || !cfmt_comment_may_reflow(row.content) ||
        !sv_eq(row.original_prefix, section->lines.items[line - 1].original_prefix))
        return (CFmtTextSplit){SV_NPOS, 0};
    size_t blanks = left_blanks(row.content);
    return (CFmtTextSplit){0, blanks == row.content.len ? 0 : (unsigned)blanks};
}

CFmtLineCommentEdits cfmt_line_comment_edits(const CFmtLineComment *section, CFmtWrapEdit edit) {
    CFmtLineCommentEdits result = {0};
    CFmtLineCommentLine row = section->lines.items[edit.line];
    bool new_token = edit.line && row.token != section->lines.items[edit.line - 1].token;
    CFmtTokenWhitespaceEdit out = {.token = row.token};
    unsigned prefix_size = (unsigned)row.prefix.len + row.prefix_spaces;
    switch (edit.kind) {
    case CFMT_WRAP_LINE_START:
        if (new_token) {
            unsigned column = row.column - (unsigned)(row.content.ptr - row.original.ptr) +
                              (unsigned)row.original_prefix.len - prefix_size;
            result.items[result.count++] = (CFmtTokenWhitespaceEdit){
                .token = row.token, .newlines = 1, .length = column, .indent = (int)column, .outside_token = true,
            };
        }
        if (prefix_size != row.original_prefix.len) {
            out.offset = (unsigned)row.original_prefix.len;
            out.indent = (int)row.requested_spaces;
            result.items[result.count++] = out;
        }
        break;
    case CFMT_WRAP_REFLOW:
        if (new_token) {
            result.items[result.count++] = (CFmtTokenWhitespaceEdit){
                .token = row.token, .indent = (int)section->start_column, .outside_token = true,
            };
        } else if (edit.line) {
            StrView previous = section->lines.items[edit.line - 1].original;
            const char *end = previous.ptr + previous.len;
            result.items[result.count++] = (CFmtTokenWhitespaceEdit){
                .token = row.token, .offset = (unsigned)(end - row.text.ptr),
                .length = (unsigned)(row.original.ptr - end),
            };
        }
        out.offset = (unsigned)(row.original.ptr - row.text.ptr);
        out.length = (unsigned)(row.content.ptr - row.original.ptr);
        out.prefix = (StrView){" ", 1};
        result.items[result.count++] = out;
        break;
    case CFMT_WRAP_COMPRESS:
    case CFMT_WRAP_INSERT_BREAK:
        out.offset = (unsigned)((size_t)(row.content.ptr - row.text.ptr) + edit.tail + edit.split.offset);
        out.length = edit.split.whitespace;
        if (edit.kind == CFMT_WRAP_COMPRESS) out.indent = 1;
        else {
            out.prefix = row.prefix;
            out.prefix_spaces = row.prefix_spaces;
            out.directive = section->directive;
            out.newlines = 1;
            out.indent = (int)row.column - (int)prefix_size;
        }
        result.items[result.count++] = out;
        break;
    case CFMT_WRAP_TRAILING_BREAK:
        break;
    }
    return result;
}
