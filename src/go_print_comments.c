// Go printer comment selection and rendering. Copyright 2009 The Go Authors.
// BSD-style license; the full notice is in go_parse.c.

#include "go_print_comments.h"

#include "go_comment_text.h"
#include "go_doc_comment.h"
#include "go_lines.h"

typedef ARRAY(Str) CommentLines;

static StrView comment_text(const GoAstComment *comment) {
    return str_view(&comment->Text.value_);
}

static GoPrintPosition position_for(const GoPrintComments *comments, GoAstPos pos) {
    GoSourcePosition source = go_line_position_bounded(comments->lines, comments->line_count, comments->source_size, pos);
    return (GoPrintPosition){source.offset, source.line, source.column};
}

static bool all_stars(StrView text) {
    for (size_t i = 0; i < text.len; ++i) {
        if (text.ptr[i] != '\n') continue;
        size_t next = i + 1;
        while (next < text.len && (text.ptr[next] == ' ' || text.ptr[next] == '\t')) ++next;
        if (next < text.len && text.ptr[next] != '*') return false;
    }
    return true;
}

static bool blank(StrView text) {
    for (size_t i = 0; i < text.len; ++i) {
        if ((unsigned char)text.ptr[i] > ' ') return false;
    }
    return true;
}

static StrView common_prefix(StrView a, StrView b) {
    size_t len = 0;
    while (len < a.len && len < b.len && a.ptr[len] == b.ptr[len] &&
           ((unsigned char)a.ptr[len] <= ' ' || a.ptr[len] == '*')) ++len;
    return sv_sub(a, 0, len);
}

static StrView trim_right(StrView text) {
    while (text.len) {
        int width;
        uint32_t rune = go_unicode_decode_last(text, &width);
        if ((rune == UTF8_REPLACEMENT && width == 1) || !go_unicode_is_space(rune)) break;
        text.len -= (size_t)width;
    }
    return text;
}

static StrView block_prefix(CommentLines *lines) {
    StrView prefix = {0};
    bool have_prefix = false;
    for (size_t i = 1; i + 1 < lines->len; ++i) {
        Str *line = &lines->items[i];
        if (blank(str_view(line))) {
            str_clear(line);
        } else {
            if (!have_prefix) prefix = str_view(line);
            have_prefix = true;
            prefix = common_prefix(prefix, str_view(line));
        }
    }
    if (!have_prefix) {
        StrView last = str_view(&lines->items[lines->len - 1]);
        prefix = common_prefix(last, last);
    }
    return prefix;
}

static StrView trim_prefix_for_opening(StrView prefix, StrView first) {
    if (blank(sv_tail(first, 2))) {
        size_t end = prefix.len;
        for (int n = 0; n < 3 && end && prefix.ptr[end - 1] == ' '; ++n) --end;
        if (end == prefix.len && end && prefix.ptr[end - 1] == '\t') --end;
        return sv_sub(prefix, 0, end);
    }

    size_t end = 2;
    while (end < first.len && (unsigned char)first.ptr[end] <= ' ') ++end;
    Str suffix = {0};
    if (end > 2 && first.ptr[2] == '\t') {
        str_append(&suffix, sv_sub(first, 2, end - 2));
    } else {
        str_append(&suffix, SV_LIT("  "));
        str_append(&suffix, sv_sub(first, 2, end - 2));
    }
    if (sv_ends_with(prefix, str_view(&suffix))) prefix.len -= suffix.len;
    str_free(&suffix);
    return prefix;
}

static void strip_common_prefix(CommentLines *lines) {
    if (lines->len <= 1) return;
    StrView prefix = block_prefix(lines);
    size_t star = sv_find_char(prefix, '*', 0);
    bool stars = star != SV_NPOS;
    if (stars) {
        prefix.len = star;
        if (prefix.len && prefix.ptr[prefix.len - 1] == ' ') --prefix.len;
    } else {
        prefix = trim_prefix_for_opening(prefix, str_view(&lines->items[0]));
    }

    Str *last = &lines->items[lines->len - 1];
    StrView ending = str_view(last);
    if (blank(sv_sub(ending, 0, sv_find(ending, SV_LIT("*/"), 0)))) {
        Str replacement = str_from(prefix);
        str_append(&replacement, stars ? SV_LIT(" */") : SV_LIT("*/"));
        str_free(last);
        *last = replacement;
    } else {
        prefix = common_prefix(prefix, ending);
    }
    for (size_t i = 1; i < lines->len; ++i) {
        Str *line = &lines->items[i];
        if (line->len) str_set(line, sv_tail(str_view(line), prefix.len));
    }
}

static void write_comment(GoPrintComments *comments, GoPrintBuffer *buffer, const GoAstComment *comment) {
    StrView text = comment_text(comment);
    GoPrintPosition pos = position_for(comments, comment->Slash);
    if (text.len < 2) return;
    if (text.ptr[1] == '/') {
        int saved_indent = buffer->indent;
        if (sv_starts_with(text, SV_LIT("//line ")) && (pos.line <= 0 || pos.column == 1)) buffer->indent = 0;
        go_print_record_build_line(buffer, text);
        go_print_write_string(buffer, pos, trim_right(text), true);
        buffer->indent = saved_indent;
        return;
    }

    CommentLines lines = {0};
    bool extra_indent = pos.line > 0 && pos.column == 1 && buffer->indent > 0;
    size_t start = 0;
    for (;;) {
        size_t newline = sv_find_char(text, '\n', start);
        size_t end = newline == SV_NPOS ? text.len : newline;
        Str line = {0};
        if (start && extra_indent) str_append(&line, SV_LIT("   "));
        str_append(&line, sv_sub(text, start, end - start));
        array_push(&lines, line);
        if (newline == SV_NPOS) break;
        start = newline + 1;
    }
    strip_common_prefix(&lines);
    for (size_t i = 0; i < lines.len; ++i) {
        if (i) {
            go_print_write_byte(buffer, '\f', 1);
            pos = buffer->pos;
        }
        if (lines.items[i].len) go_print_write_string(buffer, pos, trim_right(str_view(&lines.items[i])), true);
        str_free(&lines.items[i]);
    }
    array_free(&lines);
}

static GoAstStorage *scratch(GoPrintComments *comments) {
    if (!comments->scratch) comments->scratch = go_ast_storage_new();
    return comments->scratch;
}

static void append_comment(GoPrintComments *comments, GoAstCommentArray *out, GoAstPos slash,
                           StrView prefix, StrView text, StrView suffix) {
    GoAstComment *comment = go_ast_new_node(scratch(comments), GO_AST_Comment);
    comment->Slash = slash;
    str_append(&comment->Text.value_, prefix);
    str_append(&comment->Text.value_, text);
    str_append(&comment->Text.value_, suffix);
    go_ast_list_push(&out->list_, &comment, sizeof(comment));
}

static bool collect_doc_text(const GoAstCommentArray *list, GoAstCommentArray *directives, Str *text, bool *block) {
    GoAstComment *const *items = list->list_.items;
    StrView first = comment_text(items[0]);
    *block = list->list_.len == 1 && sv_starts_with(first, SV_LIT("/*"));
    if (*block) {
        if (sv_find_char(first, '\n', 0) == SV_NPOS || all_stars(first)) return false;
        str_set(text, sv_sub(first, 2, first.len >= 4 ? first.len - 4 : first.len - 2));
        return text->len != 0;
    }
    for (size_t i = 0; i < list->list_.len; ++i) {
        GoAstComment *comment = items[i];
        StrView part = comment_text(comment);
        if (!sv_starts_with(part, SV_LIT("//"))) return false;
        part = sv_tail(part, 2);
        if (go_comment_is_directive(part)) {
            go_ast_list_push(&directives->list_, &comment, sizeof(comment));
        } else {
            if (part.len && part.ptr[0] == ' ') part = sv_tail(part, 1);
            str_append(text, part);
            str_push(text, '\n');
        }
    }
    return text->len != 0;
}

static bool format_doc(GoPrintComments *comments, const GoAstCommentArray *list, GoAstCommentArray *out) {
    GoAstCommentArray directives = {0};
    Str text = {0};
    bool block;
    bool formatted = collect_doc_text(list, &directives, &text, &block);
    if (formatted) {
        Str output = {0};
        const StrView empty = SV_LIT("");
        go_doc_reformat(str_view(&text), &output);
        GoAstPos slash = ((GoAstComment *const *)list->list_.items)[0]->Slash;
        if (block) {
            append_comment(comments, out, slash, SV_LIT("/*\n"), str_view(&output), SV_LIT("*/"));
        } else {
            StrView rest = str_view(&output);
            while (rest.len) {
                size_t newline = sv_find_char(rest, '\n', 0);
                StrView line = sv_sub(rest, 0, newline);
                StrView prefix = !line.len || line.ptr[0] == '\t' ? SV_LIT("//") : SV_LIT("// ");
                append_comment(comments, out, slash, prefix, line, empty);
                if (newline == SV_NPOS) break;
                rest = sv_tail(rest, newline + 1);
            }
            if (directives.list_.len) {
                append_comment(comments, out, slash, SV_LIT("//"), empty, empty);
                GoAstComment *const *items = directives.list_.items;
                for (size_t i = 0; i < directives.list_.len; ++i) {
                    append_comment(comments, out, slash, empty, comment_text(items[i]), empty);
                }
            }
        }
        str_free(&output);
    }
    str_free(&text);
    go_ast_list_free(&directives.list_);
    return formatted;
}

static bool group_newline(const GoPrintComments *comments, const GoAstCommentArray *list, int first_line) {
    GoAstComment *const *items = list->list_.items;
    for (size_t i = 0; i < list->list_.len; ++i) {
        if (i && position_for(comments, items[i]->Slash).line != first_line) return true;
        StrView text = comment_text(items[i]);
        if (text.len >= 2 && (text.ptr[1] == '/' || sv_find_char(text, '\n', 0) != SV_NPOS)) return true;
    }
    return false;
}

static void next_comment(GoPrintComments *comments) {
    while (comments->index < comments->count) {
        GoAstCommentGroup *group = comments->groups[comments->index++];
        if (!group->List.list_.len) continue;
        const GoAstComment *first = ((GoAstComment *const *)group->List.list_.items)[0];
        GoPrintPosition pos = position_for(comments, first->Slash);
        comments->current = group;
        comments->offset = pos.offset;
        comments->newline = group_newline(comments, &group->List, pos.line);
        return;
    }
    comments->offset = GO_PRINT_INFINITY;
}

void go_print_comments_init(GoPrintComments *comments, const GoAstCommentGroupArray *groups,
                            const int *lines, size_t line_count, int source_size) {
    go_print_comments_free(comments);
    *comments = (GoPrintComments){.lines = lines, .line_count = line_count, .source_size = source_size};
    if (groups) {
        comments->groups = groups->list_.items;
        comments->count = groups->list_.len;
    }
    comments->use_node_comments = !comments->count;
    next_comment(comments);
}

void go_print_comments_free(GoPrintComments *comments) {
    go_ast_storage_free(comments->scratch);
    comments->scratch = NULL;
}

bool go_print_comment_before(const GoPrintComments *comments, GoPrintPosition pos, bool implied_semi) {
    return comments->offset < pos.offset && (!implied_semi || !comments->newline);
}

int go_print_comment_size(const GoPrintComments *comments, GoPrintPosition pos, bool implied_semi) {
    GoPrintComments probe = *comments;
    int size = 0;
    while (go_print_comment_before(&probe, pos, implied_semi)) {
        const GoAstCommentArray *list = &probe.current->List;
        GoAstComment *const *items = list->list_.items;
        for (size_t i = 0; i < list->list_.len; ++i) size += (int)items[i]->Text.value_.len;
        next_comment(&probe);
    }
    return size;
}

static bool line_comment(const GoAstComment *comment) {
    StrView text = comment_text(comment);
    return text.len >= 2 && text.ptr[1] == '/';
}

static void prefix(GoPrintBuffer *buffer, GoPrintPosition pos, GoPrintPosition next,
                   const GoAstComment *previous, GoToken next_token) {
    go_print_comment_prefix(buffer, pos, next, previous != NULL, previous && line_comment(previous), next_token);
}

static bool needs_linebreak(GoPrintComments *comments, GoPrintBuffer *buffer, const GoAstComment *last,
                            GoPrintPosition next, GoToken token, GoPrintCommentStyle style) {
    StrView text = comment_text(last);
    if (!(style.mode & GO_PRINT_NO_EXTRA_BLANK) && text.len >= 2 && text.ptr[1] == '*' &&
        position_for(comments, last->Slash).line == next.line && token != GO_TOK_COMMA &&
        (token != GO_TOK_RPAREN || style.previous_open == GO_TOK_LPAREN) &&
        (token != GO_TOK_RBRACK || style.previous_open == GO_TOK_LBRACK)) {
        if (go_print_has_linebreak(buffer) && !(style.mode & GO_PRINT_NO_EXTRA_LINEBREAK) && style.level == 0) {
            return true;
        }
        go_print_write_byte(buffer, ' ', 1);
    }
    return line_comment(last) || token == GO_TOK_EOF_ ||
        (token == GO_TOK_RBRACE && !(style.mode & GO_PRINT_NO_EXTRA_LINEBREAK));
}

GoPrintBreaks go_print_comments_flush(GoPrintComments *comments, GoPrintBuffer *buffer, GoPrintPosition next,
                                       GoToken next_token, GoPrintCommentStyle style) {
    if (!go_print_comment_before(comments, next, style.implied_semi)) {
        go_print_flush_space(buffer);
        return (GoPrintBreaks){0};
    }

    const GoAstComment *last = NULL;
    while (go_print_comment_before(comments, next, style.implied_semi)) {
        const GoAstCommentArray *original = &comments->current->List;
        GoAstComment *const *items = original->list_.items;
        GoPrintPosition opening = position_for(comments, items[0]->Slash);
        GoPrintPosition end = position_for(comments, go_ast_node_end(comments->current) + 1);
        bool changed = style.last_token != GO_TOK_IMPORT && opening.column == 1 &&
            end.offset == next.offset && end.line == next.line && end.column == next.column;
        GoAstCommentArray rewritten = {0};
        const GoAstCommentArray *list = original;
        if (changed && format_doc(comments, original, &rewritten)) list = &rewritten;
        if (!list->list_.len) {
            prefix(buffer, opening, next, last, next_token);
            buffer->pos = next;
            buffer->last = next;
            next_comment(comments);
            go_ast_list_free(&rewritten.list_);
            return go_print_comment_suffix(buffer, false);
        }
        GoAstComment *const *visible = list->list_.items;
        for (size_t i = 0; i < list->list_.len; ++i) {
            GoAstComment *comment = visible[i];
            prefix(buffer, position_for(comments, comment->Slash), next, last, next_token);
            write_comment(comments, buffer, comment);
            last = comment;
        }
        if (changed) {
            last = items[original->list_.len - 1];
            buffer->pos = position_for(comments, go_ast_node_end(last));
            buffer->last = buffer->pos;
        }
        go_ast_list_free(&rewritten.list_);
        next_comment(comments);
    }
    if (!last) return (GoPrintBreaks){0};
    return go_print_comment_suffix(buffer, needs_linebreak(comments, buffer, last, next, next_token, style));
}

void go_print_set_comment(GoPrintComments *comments, GoPrintBuffer *buffer, GoAstCommentGroup *group,
                          GoPrintCommentStyle style) {
    if (!group || !comments->use_node_comments) return;
    if (comments->index < comments->count && group->List.list_.len) {
        const GoAstComment *first = ((GoAstComment *const *)group->List.list_.items)[0];
        go_print_comments_flush(comments, buffer, position_for(comments, first->Slash), GO_TOK_ILLEGAL, style);
    }
    comments->pending = group;
    comments->groups = &comments->pending;
    comments->count = 1;
    comments->index = 0;
    if (comments->offset == GO_PRINT_INFINITY) next_comment(comments);
}

void go_print_set_line_comment(GoPrintComments *comments, GoPrintBuffer *buffer, StrView text,
                               GoPrintCommentStyle style) {
    GoAstCommentGroup *group = go_ast_new_node(scratch(comments), GO_AST_CommentGroup);
    append_comment(comments, &group->List, 0, SV_LIT(""), text, SV_LIT(""));
    go_print_set_comment(comments, buffer, group, style);
}
