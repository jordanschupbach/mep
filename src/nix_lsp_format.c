#include "nix_lsp_format.h"

#include "base/array.h"
#include "nix_format.h"

typedef ARRAY(StrView) Lines;

static Lines split_lines(StrView source) {
    Lines lines = ARRAY_INIT;
    size_t start = 0;
    for (;;) {
        const size_t newline = sv_find_char(source, '\n', start);
        if (newline == SV_NPOS) {
            array_push(&lines, sv_tail(source, start));
            break;
        }
        array_push(&lines, sv_sub(source, start, newline - start));
        start = newline + 1;
    }
    return lines;
}

static void changed_lines(NixFormatEdit *out, const StrView *input, size_t count, StrView formatted) {
    Lines lines = split_lines(formatted);
    size_t prefix = 0;
    while (prefix < count && prefix < lines.len && sv_eq(input[prefix], lines.items[prefix])) ++prefix;
    size_t suffix = 0;
    while (suffix < count - prefix && suffix < lines.len - prefix &&
           sv_eq(input[count - 1 - suffix], lines.items[lines.len - 1 - suffix])) ++suffix;

    out->changed = true;
    out->range.line = (int)prefix;
    const size_t old_end = count - suffix;
    const size_t new_end = lines.len - suffix;
    if (old_end < count) {
        out->range.end_line = (int)old_end;
        for (size_t i = prefix; i < new_end; ++i) {
            str_append(&out->new_text, lines.items[i]);
            str_push(&out->new_text, '\n');
        }
    } else {
        if (count) {
            out->range.end_line = (int)(count - 1);
            out->range.end_col = (int)input[count - 1].len;
        }
        if (prefix && prefix == count && new_end > prefix) {
            out->range.line = (int)(prefix - 1);
            out->range.col = (int)input[prefix - 1].len;
            str_push(&out->new_text, '\n');
        }
        for (size_t i = prefix; i < new_end; ++i) {
            if (i > prefix) str_push(&out->new_text, '\n');
            str_append(&out->new_text, lines.items[i]);
        }
    }
    array_free(&lines);
}

NixFormatEdit nix_lsp_format_edit(const StrView *lines, size_t count, int width) {
    NixFormatEdit out = {0};
    Str text = nix_lsp_join_lines(lines, count);
    NixFmtOptions options = nixfmt_default_options();
    if (width > 0) options.width = width;
    NixFmtResult formatted = nixfmt_format(str_view(&text), options);
    if (!formatted.ok) {
        if (formatted.error_line > 0) str_appendf(&out.error, "line %d: ", formatted.error_line);
        str_append(&out.error, str_view(&formatted.error));
    } else if (!sv_eq(str_view(&formatted.text), str_view(&text))) {
        changed_lines(&out, lines, count, str_view(&formatted.text));
    }
    nixfmt_result_free(&formatted);
    str_free(&text);
    return out;
}

void nix_lsp_format_edit_free(NixFormatEdit *edit) {
    str_free(&edit->new_text);
    str_free(&edit->error);
}
