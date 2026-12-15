#include "r_format_output.h"

#include "r_format_text.h"
#include <string.h>

void r_format_output_push(RFOutput *output) {
    str_append(&output->out, r_format_trim_right(str_view(&output->line)));
    str_push(&output->out, '\n');
    str_clear(&output->line);
}

static void indent_line(Str *line, int indent) {
    size_t count = (size_t)indent;
    str_reserve(line, count);
    memset(line->ptr, ' ', count);
    line->len = count;
    line->ptr[count] = '\0';
}

void r_format_output_newline(RFOutput *output, int indent) {
    if (output->probe) {
        output->broke = true;
        return;
    }
    r_format_output_push(output);
    indent_line(&output->line, indent);
}

void r_format_output_indent(RFOutput *output, int indent) {
    StrView line = str_view(&output->line);
    if (r_format_width(line) == 0 || !r_format_trim_right(line).len) {
        if (!output->probe) indent_line(&output->line, indent);
    } else {
        r_format_output_newline(output, indent);
    }
}

Str r_format_output_finish(RFOutput *output) {
    if (output->line.len) r_format_output_push(output);
    Str *text = &output->out;
    size_t end = text->len;
    for (;;) {
        end = r_format_trim_right(sv_sub(str_view(text), 0, end)).len;
        if (!end || text->ptr[end - 1] != '\n') break;
        --end;
    }
    str_truncate(text, end);
    if (end) str_push(text, '\n');
    Str result = *text;
    *text = (Str){0};
    return result;
}

void r_format_output_free(RFOutput *output) {
    str_free(&output->out);
    str_free(&output->line);
}
