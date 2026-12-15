#include "php_format.h"

#include "php_format_spacing.h"

typedef enum {
    FRAME_TOP, FRAME_BLOCK, FRAME_SWITCH, FRAME_NAMESPACE, FRAME_ALT, FRAME_ALT_SWITCH,
    FRAME_PAREN, FRAME_BRACKET, FRAME_ATTR, FRAME_MATCH, FRAME_TIGHT,
} FrameKind;

typedef struct {
    FrameKind kind;
    int indent, delta;
    int align_orig, align_new;
    size_t open_offset;
    bool delta_known;
    StrView keyword;
    bool stmt_open;
    StrView stmt_first;
    int stmt_tokens;
} Frame;

typedef struct {
    StrView source;
    int indent;
    PhpTokens tokens;
    unsigned *flags;
    ARRAY(Frame) frames;
    int pending_align, last_close, last_close_indent;
    StrView last_close_kw;
} Formatter;

static Frame new_frame(void) {
    return (Frame){.delta = 1, .align_orig = -1, .align_new = -1, .delta_known = true};
}

static Frame *top(Formatter *f) { return &array_last(&f->frames); }

static bool is_trivia(PhpToken token) {
    return token.kind == PHP_TOK_NEWLINE || token.kind == PHP_TOK_COMMENT || token.kind == PHP_TOK_DOC_COMMENT;
}

static bool is_op(PhpToken token, const char *op) {
    return token.kind == PHP_TOK_OPERATOR && sv_eq_cstr(token.text, op);
}

static bool is_keyword(PhpToken token, const char *word) {
    return token.kind == PHP_TOK_KEYWORD && sv_eq_ignore_ascii_case(token.text, sv_from_cstr(word));
}

static size_t line_start_offset(Formatter *f, size_t off);
static size_t leading_blank_bytes(Formatter *f, size_t start);
static int original_column(Formatter *f, size_t off);
static int original_indent(Formatter *f, size_t start);
static const char *newline_for(Formatter *f, size_t j);

static int previous_significant(Formatter *f, int i) {
    for (int j = i - 1; j >= 0; j--) {
        if (!is_trivia(f->tokens.items[(size_t)(j)])) return j;
    }
    return -1;
}
static int next_significant(Formatter *f, int i) {
    for (size_t j = (size_t)(i) + 1; j < f->tokens.len; j++) {
        if (!is_trivia(f->tokens.items[j])) return (int)(j);
    }
    return -1;
}

// --- Indentation ---

static bool statement_level(FrameKind k) {
    return k == FRAME_TOP || k == FRAME_BLOCK || k == FRAME_SWITCH || k == FRAME_NAMESPACE || k == FRAME_ALT ||
           k == FRAME_ALT_SWITCH;
}

static Frame *statement(Formatter *f) {
    return statement_level(top(f)->kind) ? top(f) : NULL;
}

static bool is_closer(const PhpToken t) {
    return t.kind == PHP_TOK_OPERATOR && (sv_eq_cstr(t.text, ")") || sv_eq_cstr(t.text, "]") || sv_eq_cstr(t.text, "}"));
}
static bool is_alt_end(StrView k) {
    return sv_eq_ignore_ascii_case(k, SV_LIT("endif")) || sv_eq_ignore_ascii_case(k, SV_LIT("endwhile")) || sv_eq_ignore_ascii_case(k, SV_LIT("endfor")) || sv_eq_ignore_ascii_case(k, SV_LIT("endforeach")) || sv_eq_ignore_ascii_case(k, SV_LIT("endswitch")) ||
           sv_eq_ignore_ascii_case(k, SV_LIT("enddeclare"));
}

// The indentation (columns) of a line whose first token is f->tokens.items[i], from the frames at its start.
static int line_indent_for(Formatter *f, size_t i) {
    const PhpToken t = f->tokens.items[i];
    const Frame *frame = top(f);
    const int u = f->indent;
    if (is_closer(t) && f->frames.len > 1) return frame->indent;
    if (frame->align_orig >= 0 && frame->align_new >= 0 && original_column(f, t.offset) == frame->align_orig) return frame->align_new;
    const bool alt = frame->kind == FRAME_ALT || frame->kind == FRAME_ALT_SWITCH;
    if (alt && t.kind == PHP_TOK_KEYWORD) {
        const StrView k = t.text;
        if (is_alt_end(k) || sv_eq_ignore_ascii_case(k, SV_LIT("else")) || sv_eq_ignore_ascii_case(k, SV_LIT("elseif"))) return frame->indent;
    }
    if (!statement_level(frame->kind)) return frame->indent + u;
    if (frame->kind == FRAME_SWITCH || frame->kind == FRAME_ALT_SWITCH) {
        const bool label = is_keyword(t, "case") || is_keyword(t, "default");
        return frame->indent + u * ((label ? 1 : 2) + (frame->stmt_open && !label && !is_op(t, "{") ? 1 : 0));
    }
    int base = frame->kind == FRAME_TOP ? 0 : frame->indent + u * frame->delta;
    if (frame->stmt_open && !is_op(t, "{")) base += u;
    return base;
}

// Updates the frames for token i (a significant token on a line indented `line_indent` columns).
static void feed(Formatter *f, size_t i, int line_indent) {
    const PhpToken t = f->tokens.items[i];
    const int ii = (int)(i);
    const int prev = previous_significant(f, ii);
    const bool after_close = prev >= 0 && prev == f->last_close;
    const StrView close_kw = after_close ? f->last_close_kw : SV_LIT("");
    Frame *st = statement(f);
    if (st && !st->stmt_open && !is_closer(t) && !is_op(t, ";")) {
        st->stmt_open = true;
        st->stmt_first = t.text;
        st->stmt_tokens = 0;
    }
    if (st && st->stmt_open) st->stmt_tokens++;

    if (t.kind == PHP_TOK_KEYWORD && st && (st->kind == FRAME_ALT || st->kind == FRAME_ALT_SWITCH) &&
        st->stmt_tokens == 1 && f->frames.len > 1) {
        const StrView k = t.text;
        if (is_alt_end(k) || sv_eq_ignore_ascii_case(k, SV_LIT("else")) || sv_eq_ignore_ascii_case(k, SV_LIT("elseif"))) {
            // endif; closes the block; else: / elseif (...): reopen it at their ':'.
            (void)array_pop(&f->frames);
            Frame *outer = top(f);
            outer->stmt_open = true;
            outer->stmt_first = k;
            outer->stmt_tokens = 1;
            return;
        }
    }

    if (t.kind != PHP_TOK_OPERATOR) return;
    const StrView op = t.text;
    if (sv_eq_cstr(op, "(") || sv_eq_cstr(op, "[") || sv_eq_cstr(op, "#[") || sv_eq_cstr(op, "{")) {
        Frame nf = new_frame();
        nf.indent = line_indent;
        nf.open_offset = t.offset;
        if (sv_eq_cstr(op, "(")) {
            nf.kind = FRAME_PAREN;
            if (prev >= 0 && f->tokens.items[(size_t)(prev)].kind == PHP_TOK_KEYWORD) {
                nf.keyword = f->tokens.items[(size_t)(prev)].text;
            }
        } else if (sv_eq_cstr(op, "[")) {
            nf.kind = FRAME_BRACKET;
        } else if (sv_eq_cstr(op, "#[")) {
            nf.kind = FRAME_ATTR;
        } else if (f->flags[i] & PHP_FMT_TIGHT_BRACE) {
            nf.kind = FRAME_TIGHT;
        } else if (sv_eq_ignore_ascii_case(close_kw, SV_LIT("match"))) {
            nf.kind = FRAME_MATCH;
        } else if (sv_eq_ignore_ascii_case(close_kw, SV_LIT("switch"))) {
            nf.kind = FRAME_SWITCH;
        } else if (st && sv_eq_ignore_ascii_case(st->stmt_first, SV_LIT("namespace"))) {
            nf.kind = FRAME_NAMESPACE;
            nf.delta_known = false;
        } else {
            nf.kind = FRAME_BLOCK;
        }
        // `if ($a &&\n    $b) {`: the block is indented from the line of its header's (.
        if (sv_eq_cstr(op, "{") && after_close && nf.kind != FRAME_TIGHT && nf.indent > f->last_close_indent) {
            nf.indent = f->last_close_indent;
        }
        if (sv_eq_cstr(op, "{") && st && nf.kind != FRAME_TIGHT && nf.kind != FRAME_MATCH) st->stmt_open = false;
        if (sv_eq_cstr(op, "(") || sv_eq_cstr(op, "[")) {
            const int n = next_significant(f, ii);
            if (n >= 0 && f->tokens.items[(size_t)(n)].line == t.end_line && n == ii + 1) {
                nf.align_orig = original_column(f, f->tokens.items[(size_t)(n)].offset);
                f->pending_align = n;
            }
        }
        array_push(&f->frames, nf);
        return;
    }
    if (sv_eq_cstr(op, ")") || sv_eq_cstr(op, "]") || sv_eq_cstr(op, "}")) {
        if (f->frames.len <= 1) return;
        const Frame closed = *top(f);
        (void)array_pop(&f->frames);
        if (closed.kind == FRAME_PAREN) {
            f->last_close = ii;
            f->last_close_kw = closed.keyword;
            f->last_close_indent = closed.indent;
        }
        Frame *outer = statement(f);
        if (!outer) return;
        if (closed.kind == FRAME_BLOCK || closed.kind == FRAME_SWITCH || closed.kind == FRAME_NAMESPACE) {
            outer->stmt_open = false;
        } else if (closed.kind == FRAME_ATTR && sv_eq_ignore_ascii_case(outer->stmt_first, SV_LIT("#["))) {
            const int n = next_significant(f, ii);
            if (n < 0 || f->tokens.items[(size_t)(n)].line != t.line) outer->stmt_open = false;
        }
        return;
    }
    if (!st) return;
    if (sv_eq_cstr(op, ";")) {
        st->stmt_open = false;
        return;
    }
    if (sv_eq_cstr(op, ":") && !(f->flags[i] & PHP_FMT_TERNARY_COLON)) {
        const StrView k = st->stmt_first;
        if (after_close && sv_eq_ignore_ascii_case(close_kw, k) &&
            (sv_eq_ignore_ascii_case(k, SV_LIT("if")) || sv_eq_ignore_ascii_case(k, SV_LIT("elseif")) || sv_eq_ignore_ascii_case(k, SV_LIT("while")) || sv_eq_ignore_ascii_case(k, SV_LIT("for")) || sv_eq_ignore_ascii_case(k, SV_LIT("foreach")) || sv_eq_ignore_ascii_case(k, SV_LIT("switch")) ||
             sv_eq_ignore_ascii_case(k, SV_LIT("declare")))) {
            st->stmt_open = false;
            Frame nf = new_frame();
            nf.kind = sv_eq_ignore_ascii_case(k, SV_LIT("switch")) ? FRAME_ALT_SWITCH : FRAME_ALT;
            nf.indent = line_indent;
            array_push(&f->frames, nf);
            return;
        }
        if (sv_eq_ignore_ascii_case(k, SV_LIT("else")) && st->stmt_tokens == 2) {
            st->stmt_open = false;
            Frame nf = new_frame();
            nf.kind = FRAME_ALT;
            nf.indent = line_indent;
            array_push(&f->frames, nf);
            return;
        }
        if (sv_eq_ignore_ascii_case(k, SV_LIT("case")) || sv_eq_ignore_ascii_case(k, SV_LIT("default"))) {
            st->stmt_open = false;
            return;
        }
        if (st->stmt_tokens == 2 && prev >= 0 && f->tokens.items[(size_t)(prev)].kind == PHP_TOK_NAME) {
            st->stmt_open = false;  // a goto label
            return;
        }
    }
}

// The visual column (tabs as one indent) of source offset `off`.
static int original_column(Formatter *f, size_t off) {
    const size_t ls = line_start_offset(f, off);
    const size_t lead = leading_blank_bytes(f, ls);
    if (off < ls + lead) return original_indent(f, ls);
    return original_indent(f, ls) + (int)(off - ls - lead);
}

// Leading whitespace width of the source line holding offset `off`.
static int original_indent(Formatter *f, size_t start) {
    int w = 0;
    for (size_t k = start; k < f->source.len; k++) {
        if (f->source.ptr[k] == ' ') w++;
        else if (f->source.ptr[k] == '\t') w += f->indent;
        else break;
    }
    return w;
}

static size_t line_start_offset(Formatter *f, size_t off) {
    while (off > 0 && f->source.ptr[off - 1] != '\n') off--;
    return off;
}

static void append_spaces(Str *out, int n) {
    while (n-- > 0) str_push(out, ' ');
}

// Reindent continuation lines of a block comment with its first line.
static void append_comment(Formatter *f, Str *out, StrView text, int delta) {
    if (!delta || sv_find_char(text, '\n', 0) == SV_NPOS) {
        str_append(out, text);
        return;
    }
    bool first = true;
    StrView line;
    while (sv_split_next(&text, '\n', &line)) {
        if (!first) {
            str_push(out, '\n');
            int width = 0;
            size_t start = 0;
            while (start < line.len && (line.ptr[start] == ' ' || line.ptr[start] == '\t')) {
                width += line.ptr[start++] == '\t' ? f->indent : 1;
            }
            line = sv_tail(line, start);
            if (line.len) append_spaces(out, width + delta);
        }
        str_append(out, line);
        first = false;
    }
}

static int output_column(const Str *out) {
    const size_t newline = sv_rfind_char(str_view(out), '\n');
    return (int)(out->len - (newline == SV_NPOS ? 0 : newline + 1));
}

static void emit(Formatter *f, Str *out) {
    array_push(&f->frames, new_frame());
    str_reserve(out, f->source.len + f->source.len / 8);
    const size_t n = f->tokens.len;
    size_t i = 0;
    // Leading inline HTML (before the first <?php) is verbatim.
    while (i < n) {
        // One output line per iteration: tokens up to and including the Newline.
        size_t j = i;
        while (j < n && f->tokens.items[j].kind != PHP_TOK_NEWLINE) j++;
        // [i, j) the line's tokens; f->tokens.items[j] the Newline (or j == n).
        if (i == j) {
            // blank line
            if (j < n) str_append_cstr(out, newline_for(f, j));
            i = j + 1;
            continue;
        }
        const PhpToken first = f->tokens.items[i];
        // A line that begins inside a multi-line token was emitted with it.
        int indent_cols = 0;
        const bool html_first = first.kind == PHP_TOK_INLINE_HTML || first.kind == PHP_TOK_OPEN_TAG ||
                                first.kind == PHP_TOK_CLOSE_TAG;
        int level = 0;
        if (!html_first) {
            level = line_indent_for(f, i);
            // A namespace body indented as the file does: decided at its first line.
            Frame *frame = top(f);
            if (frame->kind == FRAME_NAMESPACE && !frame->delta_known && !is_closer(first)) {
                const int orig = original_indent(f, line_start_offset(f, first.offset));
                frame->delta = orig > original_indent(f, line_start_offset(f, frame->open_offset)) ? 1 : 0;
                frame->delta_known = true;
                level = line_indent_for(f, i);
            }
            indent_cols = level;
            append_spaces(out, indent_cols);
        } else {
            // Keep the source's leading blanks (they belong to HTML).
            const size_t ls = line_start_offset(f, first.offset);
            str_append(out, sv_sub(f->source, ls, first.offset - ls));
        }
        bool verbatim_rest = false;
        for (size_t k = i; k < j; k++) {
            const PhpToken t = f->tokens.items[k];
            if (k > i && !verbatim_rest) {
                const PhpToken p = f->tokens.items[k - 1];
                const size_t gap_start = p.offset + p.text.len;
                const int orig = (int)(t.offset - gap_start);
                PhpFormatGap g = php_format_gap(&p, &t, f->flags[k - 1], f->flags[k]);
                if (t.kind == PHP_TOK_COMMENT || t.kind == PHP_TOK_DOC_COMMENT) g = PHP_GAP_KEEP;
                int want;
                if (g == PHP_GAP_NONE) {
                    want = 0;
                } else if (g == PHP_GAP_ONE) {
                    // Blanks padding a column (aligned `=` / `=>`, values after commas) stay.
                    want = orig > 1 && php_format_aligns_column(&p, &t) ? orig : 1;
                } else {
                    want = orig > 0 ? 1 : 0;
                    if (t.kind == PHP_TOK_COMMENT || t.kind == PHP_TOK_DOC_COMMENT) want = (orig > 1 ? orig : 1);
                }
                if (want == 0 && orig > 0 && php_format_would_merge(&p, &t)) want = 1;
                if (want == 1 && orig == 0 && php_format_would_split(&p, &t)) want = 0;
                append_spaces(out, want);
            }
            if ((int)(k) == f->pending_align) {
                f->pending_align = -1;
                top(f)->align_new = output_column(out);
            }
            if (verbatim_rest) {
                // Emitted below as the source slice.
            } else if (t.kind == PHP_TOK_COMMENT || t.kind == PHP_TOK_DOC_COMMENT) {
                const int orig_col = original_indent(f, line_start_offset(f, t.offset)) +
                                     (int)(t.offset - line_start_offset(f, t.offset)) -
                                     (int)(leading_blank_bytes(f, line_start_offset(f, t.offset)));
                append_comment(f, out, t.text, output_column(out) - orig_col);
            } else {
                str_append(out, t.text);
            }
            if (!is_trivia(t) && t.kind != PHP_TOK_INLINE_HTML && t.kind != PHP_TOK_OPEN_TAG &&
                t.kind != PHP_TOK_CLOSE_TAG) {
                feed(f, k, level);
            }
            if (t.end_line > t.line && !verbatim_rest &&
                (t.kind == PHP_TOK_STRING || t.kind == PHP_TOK_HEREDOC || t.kind == PHP_TOK_INLINE_HTML ||
                 t.kind == PHP_TOK_COMMENT || t.kind == PHP_TOK_DOC_COMMENT)) {
                // The rest of the token's last line is kept as written.
                verbatim_rest = true;
                const size_t from = t.offset + t.text.len;
                const size_t to = j < n ? f->tokens.items[j].offset : f->source.len;
                StrView rest = sv_sub(f->source, from, to - from);
                while (rest.len && (rest.ptr[rest.len - 1] == ' ' || rest.ptr[rest.len - 1] == '\t' || rest.ptr[rest.len - 1] == '\r')) {
                    --rest.len;
                }
                if (t.kind == PHP_TOK_INLINE_HTML) rest = sv_sub(f->source, from, to - from);
                str_append(out, rest);
            }
        }
        if (j < n) str_append_cstr(out, newline_for(f, j));  // trailing blanks were never emitted
        i = j + 1;
    }
    // The end: one newline after PHP code (never touching trailing inline HTML).
    if (f->tokens.len && array_last(&f->tokens).kind != PHP_TOK_INLINE_HTML) {
        while (out->len >= 2 && out->ptr[out->len - 1] == '\n' && out->ptr[out->len - 2] == '\n') {
            str_truncate(out, out->len - 1);
        }
        if (out->len && out->ptr[out->len - 1] != '\n') str_push(out, '\n');
    }
}

// "\r\n" for a newline token of a CRLF line, else "\n".
static const char *newline_for(Formatter *f, size_t j) {
    const PhpToken t = f->tokens.items[j];
    if (t.text.len == 2 || (t.offset > 0 && f->source.ptr[t.offset - 1] == '\r')) return "\r\n";
    return "\n";
}

static size_t leading_blank_bytes(Formatter *f, size_t line_start) {
    size_t k = line_start;
    while (k < f->source.len && (f->source.ptr[k] == ' ' || f->source.ptr[k] == '\t')) k++;
    return k - line_start;
}


static const PhpToken *template_tag(const PhpTokens *tokens) {
    bool closed = false;
    for (size_t i = 0; i < tokens->len; ++i) {
        const PhpToken *token = &tokens->items[i];
        if (token->kind == PHP_TOK_CLOSE_TAG) closed = true;
        if (token->kind == PHP_TOK_OPEN_TAG && closed) return token;
    }
    return NULL;
}

void php_format(StrView source, const PhpFormatOptions *options, PhpFormatResult *result) {
    *result = (PhpFormatResult){0};
    int indent = options ? options->indent : 4;
    if (indent <= 0 || indent > 16) indent = 4;
    Formatter format = {
        .source = source,
        .indent = indent,
        .tokens = php_lex(source, false),
        .pending_align = -1,
        .last_close = -1,
    };
    const PhpToken *tag = template_tag(&format.tokens);
    if (tag) {
        result->error = str_from_cstr("PHP mixed with inline HTML (a template) is not formatted");
        result->error_line = tag->line + 1;
    } else {
        const size_t count = format.tokens.len;
        format.flags = count ? calloc(count, sizeof(*format.flags)) : NULL;
        if (count && !format.flags) abort();
        php_format_classify(&format.tokens, format.flags);

        Str output = STR_INIT;
        emit(&format, &output);
        PhpTokens checked = php_lex(str_view(&output), false);
        Str why = STR_INIT;
        int line = 0;
        if (php_format_same_tokens(&format.tokens, &checked, &why, &line)) {
            result->ok = true;
            result->text = output;
        } else {
            str_free(&output);
            result->error = str_from_cstr("formatting would change the code (");
            str_append(&result->error, str_view(&why));
            str_append_cstr(&result->error, "); left unchanged");
            result->error_line = line + 1;
        }
        str_free(&why);
        php_tokens_free(&checked);
        array_free(&format.frames);
        free(format.flags);
    }
    if (!result->ok) result->text = str_from(source);
    php_tokens_free(&format.tokens);
}

void php_format_result_free(PhpFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
}
