#include "maxima_format_c.h"
#include "maxima_format_comments.h"

#include <string.h>

enum { max_depth = 200 };
typedef ARRAY(StrView) Spellings;
typedef ARRAY(int) NodeIds;

typedef struct Printer {
    MxFormatOptions opt;
    const MxDocument *doc;
    const MxFormatLines *source;
    const MxFormatCommentPlan *comments;
    Spellings spellings;
    Str out, line, slice;
    bool overflow;
    int depth;
} Printer;

static const MxAstNode *at(const Printer *p, int node) {
    static const MxAstNode empty = {0};
    return node >= 0 && (size_t)node < p->doc->nodes.len ? &p->doc->nodes.items[node] : &empty;
}

static size_t capped_column(int column, size_t len) { return (size_t)column < len ? (size_t)column : len; }

// Use the source spelling for leaves and loop clauses so escapes survive.
static StrView source_slice(Printer *p, MxLexRange range) {
    str_clear(&p->slice);
    if (range.line < 0 || (size_t)range.line >= p->source->len) return (StrView){0};
    if (range.line == range.end_line) {
        const StrView line = p->source->items[range.line];
        const size_t start = capped_column(range.col, line.len), end = capped_column(range.end_col, line.len);
        return end > start ? sv_make(line.ptr + start, end - start) : (StrView){0};
    }
    for (int i = range.line; i <= range.end_line && (size_t)i < p->source->len; ++i) {
        const StrView line = p->source->items[i];
        const size_t start = i == range.line ? capped_column(range.col, line.len) : 0;
        const size_t end = i == range.end_line ? capped_column(range.end_col, line.len) : line.len;
        if (i != range.line) str_push(&p->slice, '\n');
        if (end > start) str_append(&p->slice, sv_make(line.ptr + start, end - start));
    }
    return str_view(&p->slice);
}

static StrView rtrim(StrView text) {
    while (text.len &&
           (text.ptr[text.len - 1] == ' ' || text.ptr[text.len - 1] == '\t' || text.ptr[text.len - 1] == '\r'))
        --text.len;
    return text;
}

static int width(StrView text) {
    int count = 0;
    for (size_t i = 0; i < text.len; ++i)
        if (((unsigned char)text.ptr[i] & 0xc0) != 0x80) ++count;
    return count;
}

static bool spaced_operator(StrView op) {
    return !(sv_eq(op, SV_LIT("+")) || sv_eq(op, SV_LIT("-")) || sv_eq(op, SV_LIT("*")) || sv_eq(op, SV_LIT("/")) ||
             sv_eq(op, SV_LIT("^")) || sv_eq(op, SV_LIT("**")) || sv_eq(op, SV_LIT("^^")));
}

static bool is_assignment(StrView op) {
    return sv_eq(op, SV_LIT(":")) || sv_eq(op, SV_LIT("::")) || sv_eq(op, SV_LIT(":=")) || sv_eq(op, SV_LIT("::="));
}

static bool is_block_like(StrView name) {
    return sv_eq(name, SV_LIT("block")) || sv_eq(name, SV_LIT("lambda")) || sv_eq(name, SV_LIT("buildq")) ||
           sv_eq(name, SV_LIT("catch")) || sv_eq(name, SV_LIT("errcatch"));
}

static void build_spellings(Printer *p) {
    size_t count;
    const MxLexOperator *operators = mx_lex_operators(&count);
    for (size_t i = 0; i < count; ++i)
        array_push(&p->spellings, sv_from_cstr(operators[i].text));
    for (size_t i = 0; i < p->doc->operators.len; ++i)
        array_push(&p->spellings, p->doc->operators.items[i].text);
    array_push(&p->spellings, SV_LIT("''"));
    array_push(&p->spellings, SV_LIT("&&"));
    array_push(&p->spellings, SV_LIT("/*"));
    array_push(&p->spellings, SV_LIT("*/"));
}

static bool operator_char(const Printer *p, char c) {
    if (mx_lex_is_name_start(c)) return false;
    for (size_t i = 0; i < p->spellings.len; ++i)
        if (sv_find_char(p->spellings.items[i], c, 0) != SV_NPOS) return true;
    return false;
}

// A tight boundary can create a longer token, such as the operator /_
// from the coma package. Compare the existing suffix and the next byte.
static bool would_glue(const Printer *p, char next) {
    size_t start = p->line.len;
    while (start && operator_char(p, p->line.ptr[start - 1]))
        --start;
    for (size_t k = start; k < p->line.len; ++k) {
        const size_t length = p->line.len - k;
        for (size_t i = 0; i < p->spellings.len; ++i) {
            const StrView spelling = p->spellings.items[i];
            if (spelling.len > length && spelling.ptr[length] == next && !memcmp(spelling.ptr, p->line.ptr + k, length))
                return true;
        }
    }
    return false;
}

static void put(Printer *p, StrView text) {
    if (text.len && would_glue(p, text.ptr[0])) str_push(&p->line, ' ');
    str_append(&p->line, text);
}

static void push_line(Printer *p) {
    str_append(&p->out, rtrim(str_view(&p->line)));
    str_push(&p->out, '\n');
    str_clear(&p->line);
}

static void new_line(Printer *p, int indent) {
    push_line(p);
    for (int i = 0; i < indent; ++i)
        str_push(&p->line, ' ');
}

static int col(const Printer *p) { return width(str_view(&p->line)); }

static void render_flat(Printer *p, int node);
static void render(Printer *p, int node, int indent);
static void render_kind(Printer *p, int node, int indent);
static void flat_kind(Printer *p, int node);
static void render_binary(Printer *p, int node, int indent);
static void render_bracketed(Printer *p, int node, int indent, const char *open, const char *close);
static void render_paren(Printer *p, int node, int indent);
static void render_index(Printer *p, int node, int indent);
static void render_call(Printer *p, int node, int indent);
static void render_if(Printer *p, int node, int indent);
static void render_do(Printer *p, int node, int indent);
static void render_arguments(Printer *p, const MxAstNode *n, int body, bool one_per_line);

static Str flat(Printer *p, int node) {
    Printer local = {
        .opt = p->opt,
        .doc = p->doc,
        .source = p->source,
        .comments = p->comments,
        .spellings = p->spellings,
        .depth = p->depth,
    };
    render_flat(&local, node);
    if (local.overflow) p->overflow = true;
    str_free(&local.slice);
    return local.line;
}

static bool fits_inline(Printer *p, int node, int *item_width) {
    Str text = flat(p, node);
    const int measured = width(str_view(&text));
    str_free(&text);
    if (item_width) *item_width = measured;
    return !p->overflow && col(p) + measured <= p->opt.width;
}

static void render_flat(Printer *p, int node) {
    if (node < 0 || p->overflow) return;
    if (p->depth >= max_depth) {
        p->overflow = true;
        return;
    }
    ++p->depth;
    flat_kind(p, node);
    --p->depth;
}

static void render(Printer *p, int node, int indent) {
    if (node < 0 || p->overflow) return;
    if (p->depth >= max_depth) {
        p->overflow = true;
        return;
    }
    const MxFormatNodeComments *comments = &p->comments->nodes.items[node];
    for (size_t i = 0; i < comments->leading.len; ++i) {
        if (col(p) > indent) new_line(p, indent);
        str_append(&p->line, comments->leading.items[i].text);
        new_line(p, indent);
    }
    if (!comments->deep) {
        Str text = flat(p, node);
        const bool fit = !p->overflow && col(p) + width(str_view(&text)) <= p->opt.width;
        if (fit) put(p, str_view(&text));
        str_free(&text);
        if (fit) return;
    }
    if (p->overflow) return;
    ++p->depth;
    render_kind(p, node, indent);
    --p->depth;
}

static void flat_list(Printer *p, const int *items, size_t count, const char *open, const char *close) {
    str_append(&p->line, sv_from_cstr(open));
    for (size_t i = 0; i < count; ++i) {
        if (i) str_append(&p->line, SV_LIT(", "));
        render_flat(p, items[i]);
    }
    str_append(&p->line, sv_from_cstr(close));
}

static void flat_args(Printer *p, const MxAstNode *n, const char *open, const char *close) {
    str_append(&p->line, sv_from_cstr(open));
    for (size_t i = 0; i < n->args.len; i++) {
        if (i > 0) str_append(&p->line, SV_LIT(", "));
        render_flat(p, n->args.items[i].value);
    }
    str_append(&p->line, sv_from_cstr(close));
}

static void flat_kind(Printer *p, int node) {
    const MxAstNode *n = at(p, node);
    switch (n->kind) {
    case MX_READER_NUM:
    case MX_READER_STR:
    case MX_READER_IDENT:
    case MX_READER_LISP:
    case MX_READER_LISP_ESC:
    case MX_READER_ERROR:
        put(p, source_slice(p, n->range));
        return;
    case MX_READER_QUOTE:
        put(p, n->text);
        if (n->kids.len) render_flat(p, n->kids.items[0]);
        return;
    case MX_READER_UNARY:
        put(p, n->text);
        // `not` is a word, so it needs the space its spelling
        // implies; `-` does not.
        if (n->text.len && mx_lex_is_name_start(n->text.ptr[0])) str_push(&p->line, ' ');
        if (n->kids.len) render_flat(p, n->kids.items[0]);
        return;
    case MX_READER_POSTFIX:
        if (n->kids.len) render_flat(p, n->kids.items[0]);
        put(p, n->text);
        return;
    case MX_READER_BINARY: {
        if (n->kids.len != 2) return;
        render_flat(p, n->kids.items[0]);
        if (sv_eq(n->text, SV_LIT(","))) {
            str_append(&p->line, SV_LIT(", "));
        } else if (spaced_operator(n->text)) {
            str_push(&p->line, ' ');
            str_append(&p->line, n->text);
            str_push(&p->line, ' ');
        } else {
            put(p, n->text);
        }
        render_flat(p, n->kids.items[1]);
        return;
    }
    case MX_READER_CALL:
        if (n->kids.len) render_flat(p, n->kids.items[0]);
        flat_args(p, n, "(", ")");
        return;
    case MX_READER_INDEX:
        if (n->kids.len) render_flat(p, n->kids.items[0]);
        flat_args(p, n, "[", "]");
        return;
    case MX_READER_LIST:
        flat_list(p, n->kids.items, n->kids.len, "[", "]");
        return;
    case MX_READER_SET:
        flat_list(p, n->kids.items, n->kids.len, "{", "}");
        return;
    case MX_READER_PAREN:
        flat_list(p, n->kids.items, n->kids.len, "(", ")");
        return;
    case MX_READER_LABEL:
        if (n->kids.len == 2) {
            render_flat(p, n->kids.items[0]);
            str_append(&p->line, SV_LIT(" && "));
            render_flat(p, n->kids.items[1]);
        }
        return;
    case MX_READER_IF: {
        bool first = true;
        for (size_t i = 0; i < n->args.len; ++i) {
            const MxAstArg *arg = &n->args.items[i];
            if (sv_eq(arg->name, SV_LIT("cond"))) {
                str_append(&p->line, first ? SV_LIT("if ") : SV_LIT(" elseif "));
                first = false;
            } else if (sv_eq(arg->name, SV_LIT("then"))) {
                str_append(&p->line, SV_LIT(" then "));
            } else {
                str_append(&p->line, SV_LIT(" else "));
            }
            render_flat(p, arg->value);
        }
        return;
    }
    case MX_READER_DO: {
        for (size_t i = 0; i < n->args.len; i++) {
            const MxAstArg *arg = &n->args.items[i];
            if (i > 0) str_push(&p->line, ' ');
            // `for i : 1` and `for i from 1` are the same clause
            // to the reader, so the spelling the author used is
            // the one that is kept -- rewriting one into the
            // other would be a change to the token stream, not a
            // change to the layout.
            str_append(&p->line, source_slice(p, arg->range));
            str_push(&p->line, ' ');
            render_flat(p, arg->value);
        }
        return;
    }
    }
}

static void render_kind(Printer *p, int node, int indent) {
    const MxAstNode *n = at(p, node);
    switch (n->kind) {
    case MX_READER_BINARY:
        render_binary(p, node, indent);
        return;
    case MX_READER_CALL:
        render_call(p, node, indent);
        return;
    case MX_READER_INDEX:
        render_index(p, node, indent);
        return;
    case MX_READER_LIST:
        render_bracketed(p, node, indent, "[", "]");
        return;
    case MX_READER_SET:
        render_bracketed(p, node, indent, "{", "}");
        return;
    case MX_READER_PAREN:
        render_paren(p, node, indent);
        return;
    case MX_READER_IF:
        render_if(p, node, indent);
        return;
    case MX_READER_DO:
        render_do(p, node, indent);
        return;
    case MX_READER_QUOTE:
    case MX_READER_UNARY:
        // A prefix operator cannot break; its operand can.
        put(p, n->text);
        if (n->kind == MX_READER_UNARY && n->text.len && mx_lex_is_name_start(n->text.ptr[0])) str_push(&p->line, ' ');
        if (n->kids.len) render(p, n->kids.items[0], indent);
        return;
    case MX_READER_POSTFIX:
        if (n->kids.len) render(p, n->kids.items[0], indent);
        put(p, n->text);
        return;
    case MX_READER_LABEL:
        if (n->kids.len == 2) {
            render(p, n->kids.items[0], indent);
            str_append(&p->line, SV_LIT(" && "));
            render(p, n->kids.items[1], indent);
        }
        return;
    // A leaf that does not fit is a leaf that does not fit: a
    // long string or a long name has nowhere to break.
    default:
        put(p, source_slice(p, n->range));
        return;
    }
}

static void flatten_chain(Printer *p, int node, StrView op, NodeIds *operands) {
    const MxAstNode *n = at(p, node);
    if (n->kind == MX_READER_BINARY && sv_eq(n->text, op) && n->kids.len == 2) {
        flatten_chain(p, n->kids.items[0], op, operands);
        array_push(operands, n->kids.items[1]);
        return;
    }
    array_push(operands, node);
}

static void render_binary(Printer *p, int node, int indent) {
    const MxAstNode *n = at(p, node);
    if (n->kids.len != 2) return;
    const StrView op = n->text;
    const int body = indent + p->opt.indent;

    // An assignment or a definition keeps its left side at the
    // margin, where the name being defined can be found, and lets
    // the right side have the rest of the room.
    if (is_assignment(op)) {
        render(p, n->kids.items[0], indent);
        str_push(&p->line, ' ');
        str_append(&p->line, op);
        str_push(&p->line, ' ');
        // A call, a list or a block breaks inside itself, which is a
        // better place than after the `:` -- `f(x) := block(...)`
        // should not push `block` onto its own line.
        const MxReaderKind kind = at(p, n->kids.items[1])->kind;
        const bool breaks_itself = kind == MX_READER_CALL || kind == MX_READER_LIST || kind == MX_READER_SET ||
                                   kind == MX_READER_PAREN || kind == MX_READER_DO || kind == MX_READER_IF ||
                                   kind == MX_READER_INDEX;
        if (!breaks_itself && !fits_inline(p, n->kids.items[1], NULL)) {
            new_line(p, body);
            render(p, n->kids.items[1], body);
            return;
        }
        render(p, n->kids.items[1], indent);
        return;
    }

    NodeIds operands = {0};
    flatten_chain(p, node, op, &operands);
    for (size_t i = 0; i < operands.len; i++) {
        if (i > 0) {
            if (sv_eq(op, SV_LIT(","))) {
                str_append(&p->line, SV_LIT(","));
                new_line(p, body);
            } else if (spaced_operator(op)) {
                // Break *before* the operator, so a long condition
                // reads down the left edge.
                new_line(p, body);
                str_append(&p->line, op);
                str_push(&p->line, ' ');
            } else {
                put(p, op);
                if (!fits_inline(p, operands.items[i], NULL)) new_line(p, body);
            }
        }
        render(p, operands.items[i], body);
        if (p->overflow) break;
    }
    array_free(&operands);
}

static void render_bracketed(Printer *p, int node, int indent, const char *open, const char *close) {
    const MxAstNode *n = at(p, node);
    str_append(&p->line, sv_from_cstr(open));
    const int body = indent + p->opt.indent;
    for (size_t i = 0; i < n->kids.len; i++) {
        if (i > 0) str_append(&p->line, SV_LIT(","));
        int item_width;
        const bool fits = fits_inline(p, n->kids.items[i], &item_width);
        if (i == 0) {
            new_line(p, body);
        } else if (!fits || col(p) + 1 + item_width > p->opt.width) {
            new_line(p, body);
        } else {
            str_push(&p->line, ' ');
        }
        render(p, n->kids.items[i], body);
        if (p->overflow) return;
    }
    str_append(&p->line, sv_from_cstr(close));
}

static void render_paren(Printer *p, int node, int indent) {
    const MxAstNode *n = at(p, node);
    str_append(&p->line, SV_LIT("("));
    const int body = indent + p->opt.indent;
    for (size_t i = 0; i < n->kids.len; i++) {
        if (i > 0) str_append(&p->line, SV_LIT(","));
        new_line(p, body);
        render(p, n->kids.items[i], body);
        if (p->overflow) return;
    }
    str_append(&p->line, SV_LIT(")"));
}

static void render_index(Printer *p, int node, int indent) {
    const MxAstNode *n = at(p, node);
    if (n->kids.len) render(p, n->kids.items[0], indent);
    str_append(&p->line, SV_LIT("["));
    render_arguments(p, n, indent + p->opt.indent, /*one_per_line=*/false);
    str_append(&p->line, SV_LIT("]"));
}

static void render_call(Printer *p, int node, int indent) {
    const MxAstNode *n = at(p, node);
    const int callee = !n->kids.len ? -1 : n->kids.items[0];
    const MxAstNode *head = at(p, callee);
    const StrView name = head->kind == MX_READER_IDENT ? head->text : (StrView){0};
    render(p, callee, indent);
    if (p->overflow) return;
    str_append(&p->line, SV_LIT("("));
    // A `block` keeps its local list on the opening line and puts one
    // statement per line under it, which is the shape `grind` itself
    // produces and the shape every Maxima package is written in.
    render_arguments(p, n, indent + p->opt.indent, is_block_like(name));
    str_append(&p->line, SV_LIT(")"));
}

static void render_arguments(Printer *p, const MxAstNode *n, int body, bool one_per_line) {
    for (size_t i = 0; i < n->args.len; i++) {
        const int arg = n->args.items[i].value;
        if (i > 0) str_append(&p->line, SV_LIT(","));
        int item_width;
        const bool fits = fits_inline(p, arg, &item_width);
        if (i == 0) {
            // A block's local list rides the opening line when it
            // fits there; a plain call's arguments start a fresh one.
            if (!(one_per_line && fits)) new_line(p, body);
        } else if (one_per_line || !fits || col(p) + 1 + item_width > p->opt.width) {
            new_line(p, body);
        } else {
            str_push(&p->line, ' ');
        }
        render(p, arg, body);
        if (p->overflow) return;
    }
}

static void render_if(Printer *p, int node, int indent) {
    const MxAstNode *n = at(p, node);
    const int body = indent + p->opt.indent;
    bool first_branch = true;
    for (size_t i = 0; i < n->args.len; ++i) {
        const MxAstArg *arg = &n->args.items[i];
        if (sv_eq(arg->name, SV_LIT("cond"))) {
            if (first_branch) {
                str_append(&p->line, SV_LIT("if "));
            } else {
                new_line(p, indent);
                str_append(&p->line, SV_LIT("elseif "));
            }
            first_branch = false;
            render(p, arg->value, body);
        } else if (sv_eq(arg->name, SV_LIT("then"))) {
            new_line(p, body);
            str_append(&p->line, SV_LIT("then "));
            render(p, arg->value, body + p->opt.indent);
        } else {
            new_line(p, body);
            str_append(&p->line, SV_LIT("else "));
            render(p, arg->value, body + p->opt.indent);
        }
        if (p->overflow) return;
    }
}

static void render_do(Printer *p, int node, int indent) {
    const MxAstNode *n = at(p, node);
    const int body = indent + p->opt.indent;
    for (size_t i = 0; i < n->args.len; i++) {
        const MxAstArg *arg = &n->args.items[i];
        if (i > 0) str_push(&p->line, ' ');
        str_append(&p->line, source_slice(p, arg->range));
        str_push(&p->line, ' ');
        if (sv_eq(arg->name, SV_LIT("do"))) {
            const bool fits = fits_inline(p, arg->value, NULL);
            const MxReaderKind kind = at(p, arg->value)->kind;
            const bool breaks_itself =
                kind == MX_READER_PAREN || kind == MX_READER_CALL || kind == MX_READER_DO || kind == MX_READER_IF;
            if (!fits && !breaks_itself) {
                new_line(p, body);
                render(p, arg->value, body);
            } else {
                render(p, arg->value, indent);
            }
        } else {
            render(p, arg->value, body);
        }
        if (p->overflow) return;
    }
}

static void render_document(Printer *p, MxFormatResult *result) {
    for (size_t i = 0; i < p->comments->statements.len; ++i) {
        const MxFormatStatement *statement = &p->comments->statements.items[i];
        const MxAstStatement ast = statement->statement;
        if (i && statement->blanks_before > 0) str_push(&p->out, '\n');
        for (size_t j = 0; j < statement->leading.len; ++j) {
            const MxFormatComment comment = statement->leading.items[j];
            if (j && comment.blanks_before > 0) str_push(&p->out, '\n');
            str_set(&p->line, comment.text);
            push_line(p);
        }
        if (statement->leading.len && statement->blanks_after_leading > 0) str_push(&p->out, '\n');
        if (at(p, ast.node)->kind == MX_READER_LISP_ESC) {
            str_set(&p->line, rtrim(source_slice(p, at(p, ast.node)->range)));
            push_line(p);
            continue;
        }
        str_clear(&p->line);
        render(p, ast.node, 0);
        if (p->overflow) {
            str_set(&result->error, SV_LIT("expression nested too deeply to format"));
            result->error_line = ast.range.line + 1;
            return;
        }
        if (ast.terminated) str_push(&p->line, ast.terminator);
        if (statement->trailing.len) {
            str_push(&p->line, ' ');
            str_append(&p->line, statement->trailing);
        }
        push_line(p);
        for (size_t j = 0; j < statement->after.len; ++j) {
            str_set(&p->line, statement->after.items[j].text);
            push_line(p);
        }
    }
    for (size_t i = 0; i < p->comments->tail.len; ++i) {
        const MxFormatComment comment = p->comments->tail.items[i];
        if (comment.blanks_before > 0 && p->out.len) str_push(&p->out, '\n');
        str_set(&p->line, comment.text);
        push_line(p);
    }
    if (!p->out.len) str_push(&p->out, '\n');
    while (p->out.len > 1 && p->out.ptr[p->out.len - 1] == '\n' && p->out.ptr[p->out.len - 2] == '\n')
        --p->out.len;
    p->out.ptr[p->out.len] = '\0';

    if (!mx_format_preserves_tokens(p->doc, str_view(&p->out))) {
        str_set(&result->error,
                SV_LIT("internal formatter error: the output does not match the input token for token"));
        return;
    }
    result->ok = true;
    str_free(&result->text);
    result->text = p->out;
    p->out = (Str){0};
}

static bool parse_succeeded(const MxDocument *doc, MxFormatResult *result) {
    for (size_t i = 0; i < doc->errors.len; ++i) {
        const MxLexError error = doc->errors.items[i];
        if (sv_eq(error.code, SV_LIT("undeclared-operator"))) continue;
        str_set(&result->error, error.message);
        result->error_line = error.range.line + 1;
        return false;
    }
    return true;
}

void mx_format_result_free(MxFormatResult *result) {
    str_free(&result->text);
    str_free(&result->error);
    result->ok = false;
    result->error_line = 0;
}

void mx_format(StrView source, const MxFormatOptions *options, MxFormatResult *out) {
    MxFormatResult result = {0};
    str_set(&result.text, source);
    MxFormatLines lines = {0};
    mx_format_split_lines(source, &lines);
    MxDocument doc = {0};
    mx_parse_document(lines.items, lines.len, &doc);
    if (parse_succeeded(&doc, &result)) {
        MxFormatCommentPlan comments = {0};
        mx_format_plan_comments(&doc, &lines, &comments);
        Printer printer = {
            .opt = options ? *options : (MxFormatOptions){80, 2},
            .doc = &doc,
            .source = &lines,
            .comments = &comments,
        };
        build_spellings(&printer);
        render_document(&printer, &result);
        str_free(&printer.out);
        str_free(&printer.line);
        str_free(&printer.slice);
        array_free(&printer.spellings);
        mx_format_comment_plan_free(&comments);
    }
    mx_document_free(&doc);
    array_free(&lines);
    mx_format_result_free(out);
    *out = result;
}
