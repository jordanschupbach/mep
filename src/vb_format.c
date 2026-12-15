#include "vb_format.h"
#include "vb_format_rules.h"

typedef struct {
    VbLexTokens tokens;
    VbFormatLayout layout;
    VbFormatStack stack;
    VbFormatStatement statement;
    const VbLexToken *last;
    int indent_width;
    bool lambda_body;
} Formatter;

static bool op(const VbLexToken *token, const char *name) {
    return token->kind == VB_LEX_OPERATOR && sv_eq_cstr(token->text, name);
}

static bool keyword(const VbLexToken *token, const char *name) {
    return token->kind == VB_LEX_KEYWORD && token->canon && strcmp(token->canon, name) == 0;
}

static int body_indent(const Formatter *f) {
    const VbFormatFrame *top = vb_format_stack_top(&f->stack);
    return top ? top->body_indent : 0;
}

static const int *line_tokens(const Formatter *f, VbFormatLine row) {
    return row.count ? f->layout.indices.items + row.first : NULL;
}

static void spaces(Str *out, int count) {
    for (int i = 0; i < count; ++i) str_push(out, ' ');
}

static StrView trim_right(StrView text) {
    while (text.len && (text.ptr[text.len - 1] == ' ' || text.ptr[text.len - 1] == '\t')) --text.len;
    return text;
}

static void render(const Formatter *f, const int *indices, size_t count, const VbLexToken *before, Str *out) {
    const size_t start = out->len;
    const VbLexToken *prev = NULL, *prev2 = NULL;
    bool attribute = false;
    int parens = 0;
    for (size_t i = 0; i < count; ++i) {
        const VbLexToken *token = &f->tokens.items[indices[i]];
        const VbLexToken *next = i + 1 < count ? &f->tokens.items[indices[i + 1]] : NULL;
        StrView piece = vb_format_spelling(*token, prev, prev2, next);
        if (token->kind == VB_LEX_STRING && token->end_line > token->line) {
            piece = token->text;
            const size_t nl = sv_find_char(piece, '\n', 0);
            if (nl != SV_NPOS) piece.len = nl;
            if (piece.len && piece.ptr[piece.len - 1] == '\r') --piece.len;
        }
        if (prev)
            spaces(out, vb_format_space(*prev, *token, prev2, attribute, f->layout.commas_only.items[indices[i]]));
        if (!attribute && op(token, "<") && vb_format_attribute_start(prev, next)) {
            attribute = true;
            parens = 0;
        } else if (attribute) {
            if (op(token, "(")) ++parens;
            if (op(token, ")")) --parens;
            if (op(token, ">") && parens <= 0) attribute = false;
        }
        str_append(out, piece);
        prev2 = prev ? prev : before;
        prev = token;
    }
    while (out->len > start && (out->ptr[out->len - 1] == ' ' || out->ptr[out->len - 1] == '\t'))
        out->ptr[--out->len] = '\0';
}

static int statement_one(Formatter *f, int line, const int *sig, size_t count, size_t *rest) {
    int indent = body_indent(f);
    if (vb_format_block_transition(&f->stack, &f->statement, &f->tokens, sig, count,
                                   f->indent_width, &indent, rest)) return indent;
    vb_format_statement_clear(&f->statement);
    f->statement.active = true;
    f->statement.base = indent;
    const VbFormatBlock block = vb_format_block_open(&f->stack, &f->tokens, &f->layout, sig, count, line);
    if (block != VB_BLOCK_NONE) vb_format_stack_push(&f->stack, block, indent, f->indent_width, NULL);
    return indent;
}

static size_t statement_end(const Formatter *f, const int *sig, size_t start, size_t count) {
    int depth = 0;
    for (size_t i = start; i < count; ++i) {
        const VbLexToken *token = &f->tokens.items[sig[i]];
        if (op(token, "(") || op(token, "{")) ++depth;
        if (depth > 0 && (op(token, ")") || op(token, "}"))) --depth;
        if (!depth && i > start && op(token, ":")) return i;
    }
    return count;
}

static int statement_start(Formatter *f, int line, const VbTokenIndices *sig, size_t *rest) {
    size_t end = statement_end(f, sig->items, 0, sig->len);
    const int indent = statement_one(f, line, sig->items, end, rest);
    if (*rest || end == sig->len || keyword(&f->tokens.items[sig->items[0]], "If")) return indent;
    VbFormatStatement saved = {0};
    vb_format_statement_copy(&saved, &f->statement);
    while (end + 1 < sig->len) {
        const size_t start = end + 1;
        if (keyword(&f->tokens.items[sig->items[start]], "If")) break;
        end = statement_end(f, sig->items, start, sig->len);
        size_t ignored = 0;
        statement_one(f, line, sig->items + start, end - start, &ignored);
        vb_format_statement_copy(&f->statement, &saved);
    }
    vb_format_statement_clear(&saved);
    return indent;
}

static bool xml_literal(const Formatter *f, const VbTokenIndices *sig, StrView raw) {
    if (sv_find(raw, SV_LIT("</"), 0) == SV_NPOS && sv_find(raw, SV_LIT("/>"), 0) == SV_NPOS) return false;
    for (size_t i = 1; i + 1 < sig->len; ++i) {
        const VbLexToken *token = &f->tokens.items[sig->items[i]];
        const VbLexToken *prev = &f->tokens.items[sig->items[i - 1]];
        const VbLexToken *next = &f->tokens.items[sig->items[i + 1]];
        if (op(token, "<") && next->kind == VB_LEX_IDENTIFIER &&
            !vb_format_operand(prev) && !vb_format_attribute_start(prev, next)) return true;
    }
    return false;
}

static bool format_line(Formatter *f, int line, VbTokenIndices *sig, VbFormatResult *result) {
    const VbFormatLine row = f->layout.lines.items[line];
    const int *all = line_tokens(f, row);
    Str *out = &result->text;
    if (row.inside_token) {
        str_append(out, row.raw);
        for (size_t i = 0; i < row.count; ++i)
            vb_format_statement_track(&f->statement, f->tokens.items[all[i]], line);
        vb_format_statement_finish(&f->statement, &f->tokens, &f->layout, line);
        return true;
    }
    if (!row.count) return true;
    if (f->tokens.items[all[0]].kind == VB_LEX_DIRECTIVE) {
        str_append(out, trim_right(row.raw));
        return true;
    }

    array_clear(sig);
    for (size_t i = 0; i < row.count; ++i) {
        const VbLexKind kind = f->tokens.items[all[i]].kind;
        if (kind != VB_LEX_COMMENT && kind != VB_LEX_CONTINUATION && kind != VB_LEX_DIRECTIVE)
            array_push(sig, all[i]);
    }
    if (!sig->len) {
        const int indent = f->statement.active ?
            vb_format_statement_indent(&f->statement, &f->tokens, NULL, 0, line, f->indent_width) : body_indent(f);
        spaces(out, indent);
        render(f, all, row.count, NULL, out);
        return true;
    }
    size_t rest = 0;
    const bool continuation = f->statement.active && !f->lambda_body;
    int indent;
    if (continuation) {
        indent = vb_format_statement_indent(&f->statement, &f->tokens, sig->items, sig->len, line, f->indent_width);
    } else {
        f->lambda_body = false;
        indent = statement_start(f, line, sig, &rest);
    }
    if (xml_literal(f, sig, row.raw)) {
        str_set(&result->error, SV_LIT("XML literals are not supported by the formatter"));
        result->error_line = line + 1;
        return false;
    }
    for (size_t i = rest; i < sig->len; ++i)
        vb_format_statement_track(&f->statement, f->tokens.items[sig->items[i]], line);
    const VbFormatBlock lambda = f->statement.active ?
        vb_format_lambda(&f->tokens, sig->items, sig->len, !continuation && !rest) : VB_BLOCK_NONE;
    if (lambda != VB_BLOCK_NONE) {
        vb_format_stack_push(&f->stack, lambda, indent, f->indent_width, &f->statement);
        vb_format_statement_clear(&f->statement);
        f->lambda_body = true;
    } else {
        vb_format_statement_finish(&f->statement, &f->tokens, &f->layout, line);
    }
    spaces(out, indent);
    render(f, all, row.count, continuation ? f->last : NULL, out);
    f->last = &f->tokens.items[sig->items[sig->len - 1]];
    return true;
}

VbFormatResult vb_format_source(StrView source, const VbFormatOptions *opts) {
    Formatter f = {0};
    f.indent_width = opts && opts->indent > 0 && opts->indent <= 16 ? opts->indent : 4;
    vb_lex(source, &f.tokens);
    vb_format_index(source, &f.tokens, &f.layout);
    VbFormatResult result = {0};
    VbTokenIndices sig = ARRAY_INIT;
    bool ok = true;
    for (size_t i = 0; i < f.layout.lines.len; ++i) {
        if (!format_line(&f, (int)i, &sig, &result)) {
            ok = false;
            break;
        }
        if (i + 1 < f.layout.lines.len) str_append_cstr(&result.text, f.layout.crlf ? "\r\n" : "\n");
    }
    result.ok = ok && vb_format_verify(&f.tokens, str_view(&result.text), &result.error, &result.error_line);
    if (!result.ok) str_set(&result.text, source);
    array_free(&sig);
    vb_format_statement_clear(&f.statement);
    vb_format_stack_free(&f.stack);
    vb_format_layout_free(&f.layout);
    array_free(&f.tokens);
    return result;
}

void vb_format_result_free(VbFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    *result = (VbFormatResult){0};
}
