#include "cobol_format_lines.h"

enum { FIXED_CODE_START = 7, FIXED_CODE_END = 72 };

static bool horizontal_space(char c) { return c == ' ' || c == '\t'; }

static size_t skip_space(StrView text, size_t start) {
    while (start < text.len && horizontal_space(text.ptr[start])) start++;
    return start;
}

static void classify(CobolFmtLine *line, CobolFmtScanState *state) {
    const StrView text = line->text;
    const size_t nonblank = skip_space(text, 0);
    if (nonblank == text.len) {
        line->kind = COBOL_FMT_BLANK;
        return;
    }

    const CobolLineInfo info = cobol_classify_line(text, line->format);
    if (info.directive) {
        line->kind = COBOL_FMT_DIRECTIVE;
    } else if (line->format == COBOL_FORMAT_FIXED) {
        size_t indicator = FIXED_CODE_START - 1;
        while (indicator < text.len && text.ptr[indicator] == ' ') indicator++;
        if (indicator >= text.len) {
            line->kind = COBOL_FMT_BLANK;  // sequence number with no code
        } else {
            const char c = text.ptr[FIXED_CODE_START - 1];
            if (c == '*' || c == '/') line->kind = COBOL_FMT_COMMENT;
            else if (c == 'D' || c == 'd') line->kind = COBOL_FMT_DEBUG;
            else if (c == '-') line->kind = COBOL_FMT_CONTINUATION;
            else if (c != ' ') line->keep = true;  // unknown indicator
        }
    } else if (info.comment_line) {
        line->kind = COBOL_FMT_COMMENT;
    } else if (state->quote && text.ptr[nonblank] == '-') {
        line->kind = COBOL_FMT_CONTINUATION;
    }

    if (line->kind != COBOL_FMT_CODE && line->kind != COBOL_FMT_CONTINUATION) {
        if (line->kind != COBOL_FMT_BLANK) *state = (CobolFmtScanState){0};
        return;
    }
    // A literal left open and not continued ends on the preceding line.
    if (line->kind == COBOL_FMT_CODE) state->quote = 0;
    const bool fixed = line->format == COBOL_FORMAT_FIXED;
    const size_t begin = fixed ? FIXED_CODE_START : line->kind == COBOL_FMT_CONTINUATION ? nonblank + 1 : 0;
    const size_t end = fixed && text.len > FIXED_CODE_END ? FIXED_CODE_END : text.len;
    const size_t first = skip_space(text, begin);
    if (first >= end) {
        if (line->kind == COBOL_FMT_CODE) line->kind = COBOL_FMT_BLANK;
        return;
    }
    line->first = (int)first;
    line->tokens = cobol_fmt_scan(text, (int)begin, (int)end, state);
    // Preserve lines with a tab before code, an open literal, or code running into the identification area.
    if (sv_find_char(text, '\t', 0) < first || state->quote ||
        (fixed && text.len > FIXED_CODE_END && !horizontal_space(text.ptr[FIXED_CODE_END - 1]) &&
         !horizontal_space(text.ptr[FIXED_CODE_END]))) {
        line->keep = true;
    }
}

CobolFmtLines cobol_fmt_read_lines(StrView source, bool *final_newline) {
    CobolFmtLines lines = {0};
    ARRAY(StrView) views = {0};
    size_t start = 0;
    while (start < source.len) {
        size_t end = sv_find_char(source, '\n', start);
        if (end == SV_NPOS) end = source.len;
        StrView text = sv_sub(source, start, end - start);
        const bool cr = text.len && text.ptr[text.len - 1] == '\r';
        if (cr) text.len--;
        array_push(&lines, ((CobolFmtLine){.text = text, .cr = cr, .kind = COBOL_FMT_CODE, .first = -1, .col = -1}));
        array_push(&views, text);
        start = end < source.len ? end + 1 : end;
    }
    *final_newline = source.len && source.ptr[source.len - 1] == '\n';

    ARRAY(CobolSourceFormat) formats = {0};
    array_reserve(&formats, lines.len);
    cobol_line_formats(views.items, views.len, formats.items);
    CobolFmtScanState state = {0};
    CobolFmtLine *previous = NULL;
    for (size_t i = 0; i < lines.len; i++) {
        CobolFmtLine *line = &lines.items[i];
        line->format = formats.items[i];
        classify(line, &state);
        // A continuation freezes the preceding code line across blanks and comments.
        if (line->kind == COBOL_FMT_CONTINUATION && previous) previous->keep = true;
        if (line->kind == COBOL_FMT_CODE || line->kind == COBOL_FMT_CONTINUATION) previous = line;
        else if (line->kind != COBOL_FMT_BLANK && line->kind != COBOL_FMT_COMMENT) previous = NULL;
    }
    array_free(&formats);
    array_free(&views);
    return lines;
}

void cobol_fmt_lines_free(CobolFmtLines *lines) {
    for (size_t i = 0; i < lines->len; i++) cobol_fmt_tokens_free(&lines->items[i].tokens);
    array_free(lines);
}
