#include "cobol_format.h"

#include <ctype.h>

#include "cobol_format_lines.h"
#include "cobol_format_render.h"

static bool has_sequence_number(StrView text) {
    if (text.len < 7 || (text.ptr[6] != ' ' && text.ptr[6] != '*')) return false;
    for (size_t i = 0; i < 6; i++) {
        if (!isdigit((unsigned char)text.ptr[i])) return false;
    }
    return true;
}

// Moving code into columns 1-7 could break a file with fixed-format sequence
// numbers. A source directive overrides the heuristic.
static int ambiguous_format_line(const CobolFmtLines *lines) {
    bool guessed_free = false;
    int first_numbered = 0;
    int error_line = 0;
    for (size_t i = 0; i < lines->len; i++) {
        const CobolFmtLine *line = &lines->items[i];
        Str upper = cobol_upper(line->text);
        const StrView text = str_view(&upper);
        const bool directive = sv_find(text, SV_LIT(">>SOURCE"), 0) != SV_NPOS ||
                               sv_find(text, SV_LIT("SOURCEFORMAT"), 0) != SV_NPOS;
        str_free(&upper);
        if (directive) break;
        if (line->format == COBOL_FORMAT_FREE && line->kind != COBOL_FMT_BLANK) guessed_free = true;
        if (!first_numbered && has_sequence_number(line->text)) {
            first_numbered = (int)i + 1;
            if (guessed_free) error_line = first_numbered;
        }
    }
    if (guessed_free && first_numbered) return error_line ? error_line : 1;
    return 0;
}

static Str render(const CobolFmtLine *line, bool align) {
    return cobol_fmt_render_line(line->text, line->format, line->first, line->col,
                                 align ? line->tokens.items[1].end : -1,
                                 align ? line->tokens.items[2].start : -1);
}

CobolFormatResult cobol_format(StrView source, CobolFormatOptions options) {
    CobolFormatResult result = {0};
    if (options.indent < 1 || options.indent > 16) options.indent = 4;
    bool final_newline;
    CobolFmtLines lines = cobol_fmt_read_lines(source, &final_newline);
    result.error_line = ambiguous_format_line(&lines);
    if (result.error_line) {
        result.error = "the reference format is unclear (free-format code, but fixed-format sequence numbers)";
        goto finish;
    }

    cobol_fmt_place_lines(&lines, options.indent);
    str_reserve(&result.text, source.len);
    for (size_t row = 0; row < lines.len; row++) {
        const CobolFmtLine *line = &lines.items[row];
        if (line->kind == COBOL_FMT_CODE && !line->keep && line->col >= 0 && line->first >= 0) {
            const bool align = options.align_pic && line->pic;
            Str text = render(line, align);
            if (align && sv_eq(str_view(&text), line->text)) {
                str_free(&text);
                text = render(line, false);
            }
            const StrView rewritten = str_view(&text);
            const bool safe = sv_eq(rewritten, line->text) || cobol_fmt_same_meaning(line->text, rewritten, line->format);
            if (safe) str_append(&result.text, rewritten);
            str_free(&text);
            if (!safe) {
                result.error = "formatting would change the code";
                result.error_line = (int)row + 1;
                goto finish;
            }
        } else {
            str_append(&result.text, line->text);
        }
        if (line->cr) str_push(&result.text, '\r');
        if (row + 1 < lines.len || final_newline) str_push(&result.text, '\n');
    }
    result.ok = true;

finish:
    if (!result.ok) str_set(&result.text, source);
    cobol_fmt_lines_free(&lines);
    return result;
}
