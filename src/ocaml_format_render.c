#include "ocaml_format_render.h"

static bool keyword(const OcamlToken *token, const char *text) {
    return token->kind == OCAML_TOKEN_KEYWORD && sv_eq_cstr(token->text, text);
}

static bool punctuation(const OcamlToken *token, const char *text) {
    return (token->kind == OCAML_TOKEN_PUNCT || token->kind == OCAML_TOKEN_OP) && sv_eq_cstr(token->text, text);
}

bool ocaml_format_block_open(const OcamlToken *token) {
    return keyword(token, "begin") || keyword(token, "struct") ||
           keyword(token, "sig") || keyword(token, "object");
}

static int display_width(StrView text) {
    int width = 0;
    for (size_t i = 0; i < text.len; ++i) {
        if (((unsigned char)text.ptr[i] & 0xc0) != 0x80) ++width;
    }
    return width;
}

int ocaml_format_end_column(const OcamlToken *token, int column) {
    if (token->end_line == token->line) return column + display_width(token->text);
    size_t newline = sv_rfind_char(token->text, '\n');
    StrView last = newline == SV_NPOS ? token->text : sv_tail(token->text, newline + 1);
    int width = display_width(last);
    if (token->kind == OCAML_TOKEN_COMMENT) width += column - token->col;
    return width < 0 ? 0 : width;
}

static bool is_blank(char byte) {
    return byte == ' ' || byte == '\t' || byte == '\r';
}

static bool all_blanks(StrView line) {
    for (size_t i = 0; i < line.len; ++i) {
        if (!is_blank(line.ptr[i])) return false;
    }
    return true;
}

static bool comment_can_shift(StrView comment, int delta) {
    if (delta >= 0) return true;
    StrView line;
    sv_split_next(&comment, '\n', &line);  // Check only continuation lines.
    while (sv_split_next(&comment, '\n', &line)) {
        if (all_blanks(line)) continue;
        size_t leading = 0;
        while (leading < line.len && line.ptr[leading] == ' ') ++leading;
        if (leading < (size_t)-delta) return false;
    }
    return true;
}

static void append_spaces(Str *out, int count) {
    for (int i = 0; i < count; ++i) str_push(out, ' ');
}

static void render_comment(Str *out, StrView comment, int delta) {
    StrView line;
    bool first = true;
    bool can_shift = comment_can_shift(comment, delta);
    while (sv_split_next(&comment, '\n', &line)) {
        bool last = !comment.ptr;
        if (!first) str_push(out, '\n');
        if (first || !last) {
            while (line.len && is_blank(line.ptr[line.len - 1])) --line.len;
        }
        if (!first) {
            if (!last && all_blanks(line)) continue;
            if (can_shift && delta > 0) append_spaces(out, delta);
            if (can_shift && delta < 0) line = sv_tail(line, (size_t)-delta);
        }
        str_append(out, line);
        first = false;
    }
}

Str ocaml_format_render(const OcamlSpacing *spacing, const OcamlToken *tokens, const int *columns) {
    Str out = STR_INIT;
    for (size_t i = 0; i < spacing->lines.len; ++i) {
        const OcamlFormatLine *line = &spacing->lines.items[i];
        if (i > 0) str_push(&out, '\n');
        for (int blank = 0; blank < line->blank_before; ++blank) str_push(&out, '\n');
        append_spaces(&out, line->indent);
        for (size_t k = line->start; k < line->end; ++k) {
            const OcamlToken *token = &tokens[k];
            if (k > line->start) str_append(&out, spacing->gaps[k]);
            if (token->kind == OCAML_TOKEN_COMMENT && token->end_line != token->line) {
                render_comment(&out, token->text, columns[k] - token->col);
            } else {
                str_append(&out, token->text);
            }
        }
    }
    if (out.len) str_push(&out, '\n');
    return out;
}

static bool close_bracket(const OcamlToken *token) {
    return ocaml_close_bracket(token->kind, token->text);
}

static bool open_bracket(const OcamlToken *token) {
    return token->kind == OCAML_TOKEN_PUNCT && ocaml_bracket_closer(token->text);
}

static bool has_multiline_token(const OcamlToken *tokens, size_t start, size_t end) {
    for (size_t k = start; k < end; ++k) {
        if (tokens[k].line != tokens[k].end_line) return true;
    }
    return false;
}

static void breaks_in_line(OcamlBreaks *breaks, const OcamlToken *tokens, size_t start, size_t end,
                           const int *depth, const unsigned char *binding_eq, const unsigned char *body_arrow) {
    // First, break after a binding's equals sign when the RHS can stand on its own line.
    for (size_t k = start; k + 1 < end; ++k) {
        if (!binding_eq[k] || depth[k - start] != 0) continue;
        const OcamlToken *next = &tokens[k + 1];
        if (ocaml_format_block_open(next) || keyword(next, "function") || keyword(next, "fun") ||
            next->kind == OCAML_TOKEN_COMMENT || (k + 2 == end && keyword(next, "in"))) continue;
        array_push(breaks, k + 1);
        return;
    }

    // Break at every top-level pipeline stage.
    const size_t initial = breaks->len;
    for (size_t k = start + 1; k < end; ++k) {
        if (punctuation(&tokens[k], "|>") && depth[k - start] == 0) array_push(breaks, k);
    }
    if (breaks->len != initial) return;

    // Put an arm or function body after its arrow on the next line.
    for (size_t k = start; k + 1 < end; ++k) {
        if (body_arrow[k] && depth[k - start] == 0 && tokens[k + 1].kind != OCAML_TOKEN_COMMENT) {
            array_push(breaks, k + 1);
            return;
        }
    }

    // Prefer a break before else, then a break after then.
    for (size_t k = start + 1; k < end; ++k) {
        if (keyword(&tokens[k], "else") && depth[k - start] == 0) {
            array_push(breaks, k);
            return;
        }
    }
    for (size_t k = start; k + 1 < end; ++k) {
        if (keyword(&tokens[k], "then") && depth[k - start] == 0 && tokens[k + 1].kind != OCAML_TOKEN_COMMENT) {
            array_push(breaks, k + 1);
            return;
        }
    }

    // Split sequences before trying lists and records one level in.
    for (int wanted = 0; wanted <= 1 && breaks->len == initial; ++wanted) {
        for (size_t k = start; k + 1 < end; ++k) {
            if (!punctuation(&tokens[k], ";") || depth[k - start] != wanted) continue;
            const OcamlToken *next = &tokens[k + 1];
            if (next->kind == OCAML_TOKEN_COMMENT || close_bracket(next) || keyword(next, "end")) continue;
            array_push(breaks, k + 1);
        }
    }
}

OcamlBreaks ocaml_format_breaks(const OcamlSpacing *spacing, const OcamlToken *tokens, const int *columns,
                                const unsigned char *binding_eq, const unsigned char *body_arrow, int width) {
    OcamlBreaks breaks = ARRAY_INIT;
    ARRAY(int) depth = ARRAY_INIT;
    for (size_t i = 0; i < spacing->lines.len; ++i) {
        const OcamlFormatLine *line = &spacing->lines.items[i];
        size_t start = line->start, end = line->end;
        if (line->keep_indent || end - start < 2 || has_multiline_token(tokens, start, end) ||
            ocaml_format_end_column(&tokens[end - 1], columns[end - 1]) <= width) continue;

        // Track depth relative to the start of each line.
        array_reserve(&depth, end - start);
        int nesting = 0;
        for (size_t k = start; k < end; ++k) {
            if (close_bracket(&tokens[k]) || keyword(&tokens[k], "end")) --nesting;
            depth.items[k - start] = nesting;
            if (open_bracket(&tokens[k]) || ocaml_format_block_open(&tokens[k])) ++nesting;
        }
        breaks_in_line(&breaks, tokens, start, end, depth.items, binding_eq, body_arrow);
    }
    array_free(&depth);
    return breaks;
}

void ocaml_format_breaks_free(OcamlBreaks *breaks) {
    array_free(breaks);
}
