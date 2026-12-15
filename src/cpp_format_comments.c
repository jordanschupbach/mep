#include "cpp_format_comments.h"

#include "cpp_format_space.h"

typedef struct CommentSlot {
    StrView line;
    bool has_comment, code_before, standalone;
    size_t cut, code_bytes;
    int input_col;
    int padding;  // -1 when the line is emitted as written
} CommentSlot;

typedef ARRAY(CommentSlot) CommentSlots;

static CommentSlots split_lines(StrView text) {
    CommentSlots slots = {0};
    StrView line;
    while (text.len && sv_split_next(&text, '\n', &line)) {
        array_push(&slots, ((CommentSlot){.line = line, .padding = -1}));
    }
    return slots;
}

static size_t code_bytes(StrView line, size_t cut) {
    while (cut && (line.ptr[cut - 1] == ' ' || line.ptr[cut - 1] == '\t')) cut--;
    return cut;
}

static void mark_comments(CommentSlots *slots, const CppFmtLexTokens *rendered, const CppFmtLexTokens *original) {
    int line = 1;
    size_t line_begin = 0;
    for (size_t i = 0; i < rendered->len; i++) {
        const CppFmtLexToken *token = &rendered->items[i];
        while (line < token->line && (size_t)line <= slots->len) {
            line_begin += slots->items[line - 1].line.len + 1;
            line++;
        }
        if (token->pp || token->end_line != token->line) continue;
        if (token->kind != CPP_FMT_LINE_COMMENT && token->kind != CPP_FMT_BLOCK_COMMENT) continue;
        if (i + 1 < rendered->len && rendered->items[i + 1].line <= token->line) continue;
        const size_t index = (size_t)(token->line - 1);
        if (index >= slots->len) continue;
        CommentSlot *slot = &slots->items[index];
        const size_t cut = token->off - line_begin;
        if (cut > slot->line.len) continue;
        slot->has_comment = true;
        slot->cut = cut;
        slot->code_bytes = code_bytes(slot->line, cut);
        slot->input_col = original->items[i].col;
        slot->code_before = i > 0 && rendered->items[i - 1].line == token->line;
    }
}

static void align_run(CommentSlot *first, size_t count, int column_limit, int gap) {
    int64_t target = 0;
    for (size_t i = 0; i < count; i++) {
        const CommentSlot *slot = &first[i];
        if (!slot->code_before) continue;
        const int64_t width = cpp_fmt_width(sv_sub(slot->line, 0, slot->code_bytes));
        if (width + gap > target) target = width + gap;
    }
    for (size_t i = 0; i < count; i++) {
        const CommentSlot *slot = &first[i];
        if (target + cpp_fmt_width(sv_tail(slot->line, slot->cut)) > column_limit) return;
    }
    for (size_t i = 0; i < count; i++) {
        CommentSlot *slot = &first[i];
        slot->padding = (int)target - cpp_fmt_width(sv_sub(slot->line, 0, slot->code_bytes));
    }
}

static Str render_lines(const CommentSlots *slots, size_t reserve) {
    Str out = STR_INIT;
    str_reserve(&out, reserve);
    for (size_t i = 0; i < slots->len; i++) {
        const CommentSlot *slot = &slots->items[i];
        if (slot->padding < 0) {
            str_append(&out, slot->line);
        } else {
            str_append(&out, sv_sub(slot->line, 0, slot->code_bytes));
            for (int j = 0; j < slot->padding; j++) str_push(&out, ' ');
            str_append(&out, sv_tail(slot->line, slot->cut));
        }
        str_push(&out, '\n');
    }
    return out;
}

void cpp_fmt_align_comments(Str *text, const CppFmtLexTokens *original, const int *standalone_lines,
                            size_t standalone_count, int column_limit, int gap) {
    CppFmtLexResult rendered = cpp_fmt_lex(str_view(text));
    if (!rendered.ok || (original && rendered.tokens.len != original->len)) {
        array_free(&rendered.tokens);
        return;
    }
    if (!original) original = &rendered.tokens;
    CommentSlots slots = split_lines(str_view(text));
    mark_comments(&slots, &rendered.tokens, original);
    array_free(&rendered.tokens);
    for (size_t i = 0; i < standalone_count; i++) {
        const int line = standalone_lines[i];
        if (line > 0 && (size_t)line <= slots.len) slots.items[line - 1].standalone = true;
    }

    if (gap <= 0) gap = 1;
    for (size_t i = 0; i < slots.len;) {
        const CommentSlot *start = &slots.items[i];
        if (!start->has_comment || !start->code_before) {
            i++;
            continue;
        }
        // A comment-only line only joins if it was a standalone line at or
        // beyond the starting comment's original column. This keeps wrapped
        // comments in the run and leaves comments inside a block in place.
        size_t end = i + 1;
        while (end < slots.len) {
            const CommentSlot *next = &slots.items[end];
            if (!next->has_comment ||
                (!next->code_before && (!next->standalone || next->input_col < start->input_col))) break;
            end++;
        }
        if (end - i > 1) align_run(&slots.items[i], end - i, column_limit, gap);
        i = end;
    }
    Str out = render_lines(&slots, text->len);
    array_free(&slots);
    str_free(text);
    *text = out;
}
