#include "c_format_indent_list.h"

#include "c_format_token_kind.h"

#include <limits.h>

typedef struct CFmtListItem {
    unsigned end_of_line_length;
    bool must_break;
} CFmtListItem;

typedef ARRAY(CFmtListItem) CFmtListItems;

static const void *noncomment(CFmtIndentDescribe describe, const void *at, bool forward) {
    while (at) {
        CFmtIndentBreakToken token = describe(at);
        if (token.kind != CFMT_TOK_comment) break;
        at = forward ? token.next : token.previous;
    }
    return at;
}

static bool trailing_comment(CFmtIndentDescribe describe, CFmtIndentBreakToken token) {
    return token.kind == CFMT_TOK_comment &&
           (token.type == CFMT_TT_LineComment || !token.next || describe(token.next).newlines > 0);
}

static unsigned width_between(CFmtIndentBreakToken first, CFmtIndentBreakToken last) {
    return last.total - first.total + first.width;
}

static bool list_opener(CFmtIndentBreakToken token) {
    return token.kind == CFMT_TOK_l_brace || token.type == CFMT_TT_ArrayInitializerLSquare;
}

void cfmt_indent_list_free(CFmtIndentList *list) {
    for (size_t i = 0; i < list->formats.len; ++i) array_free(&list->formats.items[i].sizes);
    array_free(&list->formats);
    array_free(&list->commas);
    array_free(&list->lengths);
    list->nested = false;
}

void cfmt_indent_list_comma(CFmtIndentList *list, const void *token) {
    array_push(&list->commas, token);
}

static bool measure_items(CFmtIndentList *list, CFmtIndentDescribe describe, CFmtIndentBreakToken opener,
                          CFmtListItems *items) {
    const void *begin = opener.next;
    while (begin) {
        CFmtIndentBreakToken token = describe(begin);
        if (!trailing_comment(describe, token)) break;
        begin = token.next;
    }
    bool separating_comment = false;
    for (size_t i = 0; begin && i <= list->commas.len; ++i) {
        CFmtIndentBreakToken item = describe(begin);
        while (item.unescaped_newline && trailing_comment(describe, item) && item.next) {
            item = describe(item.next);
            separating_comment = i > 0;
        }
        if (item.kind == CFMT_TOK_l_brace) list->nested = true;
        const void *end = i == list->commas.len ? opener.matching : list->commas.items[i];
        CFmtIndentBreakToken tail = describe(end);
        if (i == list->commas.len) {
            const void *content = noncomment(describe, tail.previous, false);
            if (!content) break;
            array_push(&list->lengths, width_between(item, describe(content)));
            if (trailing_comment(describe, describe(tail.previous))) {
                tail = describe(tail.previous);
            } else {
                while (tail.next) {
                    CFmtIndentBreakToken next = describe(tail.next);
                    if (next.can_break) break;
                    tail = next;
                }
            }
        } else {
            array_push(&list->lengths, width_between(item, tail));
            if (tail.next) {
                CFmtIndentBreakToken next = describe(tail.next);
                if (!next.unescaped_newline && trailing_comment(describe, next)) tail = next;
            }
        }
        array_push(items, ((CFmtListItem){width_between(item, tail), item.must_break}));
        if (noncomment(describe, tail.next, true) == opener.matching) break;
        begin = tail.next;
    }
    return separating_comment;
}

static void measure_formats(CFmtIndentList *list, const CFmtListItems *items, unsigned limit) {
    ARRAY(unsigned) minimum = ARRAY_INIT;
    size_t max_columns = limit / 3;
    if (max_columns > items->len) max_columns = items->len;
    for (unsigned columns = 1; columns <= max_columns; ++columns) {
        CFmtListColumns format = {.columns = columns, .rows = 1, .width = columns - 1};
        array_resize(&format.sizes, columns);
        array_resize(&minimum, columns);
        for (unsigned i = 0; i < columns; ++i) minimum.items[i] = UINT_MAX;
        bool full_row = false;
        unsigned column = 0;
        for (size_t i = 0; i < items->len; ++i) {
            CFmtListItem item = items->items[i];
            if (item.must_break || column == columns) {
                ++format.rows;
                column = 0;
            }
            bool last_column = column == columns - 1;
            full_row |= last_column;
            unsigned length = last_column ? item.end_of_line_length : list->lengths.items[i];
            if (length > format.sizes.items[column]) format.sizes.items[column] = length;
            if (length < minimum.items[column]) minimum.items[column] = length;
            ++column;
        }
        bool uneven = false;
        for (unsigned i = 0; i < columns; ++i) {
            format.width += format.sizes.items[i];
            if (i + 1 < columns && format.sizes.items[i] - minimum.items[i] > 10) uneven = true;
        }
        if (full_row && !uneven && (format.width <= limit || columns == 1))
            array_push(&list->formats, format);
        else
            array_free(&format.sizes);
        if (!full_row) break;
    }
    array_free(&minimum);
}

void cfmt_indent_list_measure(CFmtIndentList *list, CFmtIndentDescribe describe,
                              const void *opener, unsigned limit) {
    CFmtIndentBreakToken token = describe(opener);
    if (!token.matching || !list_opener(token)) return;
    if (token.type == CFMT_TT_ArrayInitializerLSquare && list->commas.len < 19) return;
    for (size_t i = 0; i < list->formats.len; ++i) array_free(&list->formats.items[i].sizes);
    array_clear(&list->formats);
    array_clear(&list->lengths);
    list->nested = false;
    CFmtListItems items = ARRAY_INIT;
    bool separating_comment = measure_items(list, describe, token, &items);
    if (list->commas.len >= 5 && !separating_comment &&
        (!token.level || token.kind != CFMT_TOK_l_brace || list->commas.len >= 19))
        measure_formats(list, &items, limit);
    array_free(&items);
}

void cfmt_indent_list_start(const CFmtIndentList *list, CFmtIndentFrame *frame) {
    if (list->formats.len == 1 || list->nested) frame->AvoidBinPacking = true;
}

static const CFmtListColumns *select_format(const CFmtIndentList *list, unsigned remaining) {
    const CFmtListColumns *best = NULL;
    for (size_t i = list->formats.len; i-- > 0;) {
        const CFmtListColumns *format = &list->formats.items[i];
        if (format->width <= remaining || format->columns == 1) {
            if (best && format->rows > best->rows) break;
            best = format;
        }
    }
    return best;
}

unsigned cfmt_indent_list_place(const CFmtIndentList *list, const CFmtListPlacement *placement) {
    if (list->formats.len <= 1) return 0;
    CFmtIndentDescribe describe = placement->describe;
    const void *at = placement->next(placement->context);
    if (!at) return 0;
    CFmtIndentBreakToken token = describe(at);
    if (!token.previous) return 0;
    CFmtIndentBreakToken previous = describe(token.previous);
    const void *start = noncomment(describe, previous.previous, false);
    if (!start) return 0;
    CFmtIndentBreakToken opener = describe(start);
    if (!list_opener(opener) || opener.brace == CFMT_BRACE_BLOCK || opener.type == CFMT_TT_DictLiteral ||
        (opener.next && describe(opener.next).type == CFMT_TT_DesignatedInitializerPeriod)) return 0;
    unsigned remaining = placement->column_limit - placement->column + previous.width;
    const CFmtListColumns *format = select_format(list, remaining);
    if (!format) return 10000;
    unsigned penalty = 0, column = 0;
    size_t item = 0;
    while (at && at != opener.matching) {
        unsigned spaces = 0;
        token = describe(at);
        if (item < list->commas.len && token.previous == list->commas.items[item]) {
            if (!trailing_comment(describe, token)) {
                spaces = format->sizes.items[column] - list->lengths.items[item];
                ++column;
            }
            ++item;
        }
        bool newline = column == format->columns || token.must_break;
        if (newline) column = 0;
        penalty += placement->advance(placement->context, newline, spaces);
        at = placement->next(placement->context);
    }
    return penalty;
}
