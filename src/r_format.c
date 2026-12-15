#include "r_format.h"

#include "r_format_ast.h"
#include "r_format_lex.h"
#include "r_format_output.h"
#include "r_format_parse_state.h"
#include "r_format_text.h"

typedef struct {
    RFOutput output;
    RFFormatOptions opt;
} Printer;

static void emit_leading(Printer *pr, const RFNode *n, int indent);
static void render_node(Printer *pr, const RFNode *n, int indent);
static void render_kind(Printer *pr, const RFNode *n, int indent);
static void render_unary(Printer *pr, const RFNode *n, int indent);
static void render_paren(Printer *pr, const RFNode *n, int indent);
static void render_statements(Printer *pr, const RFChildren *stmts, const RFComments *tail, int indent);
static void render_block(Printer *pr, const RFNode *n, int indent);
static void render_arg_flat(Printer *pr, const RFArg *a);
static void render_arg_list(Printer *pr, const RFArgs *args, const RFComments *tail, int indent,
                   const char *open, const char *close);
static bool breakable(const RFNode *n);
static bool hug_head(Printer *pr, const RFNode *v, Str *s);
static bool try_hug(Printer *pr, const RFNode *n, int indent);
static void render_call(Printer *pr, const RFNode *n, int indent);
static void render_index(Printer *pr, const RFNode *n, int indent);
static void render_func(Printer *pr, const RFNode *n, int indent);
static void render_header(Printer *pr, const char *open, const RFNode *cond, int indent, int extra);
static void render_if(Printer *pr, const RFNode *n, int indent);
static void render_for(Printer *pr, const RFNode *n, int indent);
static void render_while(Printer *pr, const RFNode *n, int indent);
static void render_repeat(Printer *pr, const RFNode *n, int indent);
static void render_binary(Printer *pr, const RFNode *n, int indent);

static void push_line(Printer *pr) { r_format_output_push(&pr->output); }
static void new_line(Printer *pr, int indent) { r_format_output_newline(&pr->output, indent); }
static void set_indent(Printer *pr, int indent) { r_format_output_indent(&pr->output, indent); }
static int col(const Printer *pr) { return r_format_width(str_view(&pr->output.line)); }

static bool fits(const Printer *pr, StrView text) {
    return col(pr) + r_format_width(text) <= pr->opt.width;
}

static void append_comment(Printer *pr, const Str *text) {
    Str normalized = r_format_normalize_comment(str_view(text));
    str_append(&pr->output.line, str_view(&normalized));
    str_free(&normalized);
}

static void append_leaf(Printer *pr, const Str *text) {
    Str normalized = r_format_normalize_leaf(str_view(text));
    str_append(&pr->output.line, str_view(&normalized));
    str_free(&normalized);
}

static bool take_probe(Printer *probe, Str *result) {
    bool ok = !probe->output.broke;
    if (ok) {
        *result = probe->output.line;
        probe->output.line = (Str){0};
    }
    r_format_output_free(&probe->output);
    return ok;
}

static bool flat(const Printer *pr, const RFNode *node, Str *result) {
    Printer probe = {.opt = pr->opt, .output.probe = true};
    render_kind(&probe, node, 0);
    return take_probe(&probe, result);
}

static bool emit_flat(Printer *pr, const RFNode *node) {
    Str text = {0};
    bool accepted = flat(pr, node, &text) && fits(pr, str_view(&text));
    if (accepted) str_append(&pr->output.line, str_view(&text));
    str_free(&text);
    return accepted;
}

static bool flat_arg_list(const Printer *pr, const RFArgs *args, const RFComments *tail,
                        const char *open, const char *close, Str *result) {
    Printer probe = {.opt = pr->opt, .output.probe = true};
    render_arg_list(&probe, args, tail, 0, open, close);
    return take_probe(&probe, result);
}

static void emit_leading(Printer *pr, const RFNode *n, int indent) {
    for (size_t i = 0; i < n->leading.len; i++) {
        if (col(pr) > indent) new_line(pr, indent);
        // The current line is blank here, so pushing it *is* the
        // blank line the author had between the two comments.
        if (i > 0 && n->leading.items[i].blanks > 0) new_line(pr, indent);
        append_comment(pr, &n->leading.items[i].text);
        new_line(pr, indent);
    }
    if (n->leading.len && n->blanks > 0) new_line(pr, indent);
}

static void render_node(Printer *pr, const RFNode *n, int indent) {
    if (n->leading.len) {
        if (pr->output.probe) {
            pr->output.broke = true;
            return;
        }
        emit_leading(pr, n, indent);
    }
    render_kind(pr, n, indent);
}

static void render_kind(Printer *pr, const RFNode *n, int indent) {
    if (pr->output.broke) return;
    switch (n->kind) {
        case RF_LEAF: append_leaf(pr, &n->text); return;
        case RF_PAREN: render_paren(pr, n, indent); return;
        case RF_BLOCK: render_block(pr, n, indent); return;
        case RF_UNARY: render_unary(pr, n, indent); return;
        case RF_BINARY: render_binary(pr, n, indent); return;
        case RF_CALL: render_call(pr, n, indent); return;
        case RF_INDEX: render_index(pr, n, indent); return;
        case RF_FUNC: render_func(pr, n, indent); return;
        case RF_IF: render_if(pr, n, indent); return;
        case RF_FOR: render_for(pr, n, indent); return;
        case RF_WHILE: render_while(pr, n, indent); return;
        case RF_REPEAT: render_repeat(pr, n, indent); return;
    }
}

static void render_unary(Printer *pr, const RFNode *n, int indent) {
    str_append(&pr->output.line, str_view(&n->text));
    render_node(pr, n->kids.items[0], indent);
}

static void render_paren(Printer *pr, const RFNode *n, int indent) {
    if (!pr->output.probe) {
        if (emit_flat(pr, n)) return;
    }
    if (n->tail.len && pr->output.probe) {
        pr->output.broke = true;
        return;
    }
    str_append_cstr(&pr->output.line, "(");
    render_node(pr, n->kids.items[0], indent);
    if (n->tail.len) {
        for (size_t j = 0; j < n->tail.len; ++j) {
            const RFComment *c = &n->tail.items[j];
            new_line(pr, indent + pr->opt.indent);
            append_comment(pr, &c->text);
        }
        new_line(pr, indent);
    }
    str_append_cstr(&pr->output.line, ")");
}

// Statement list of a `{}` body or of the whole file. `indent` is the
// statements' own indentation.
static void render_statements(Printer *pr, const RFChildren *stmts, const RFComments *tail, int indent) {
    for (size_t i = 0; i < stmts->len; i++) {
        const RFNode *s = stmts->items[i];
        // Nothing to flush at the very top of the file, where `line`
        // is still empty -- only inside a block, where it holds the
        // `{` this body belongs to.
        if (pr->output.line.len) push_line(pr);
        // A blank line the author put between two statements is kept
        // (just the one, however many there were); one before the
        // first statement of a block is dropped.
        int pre = !s->leading.len ? s->stmt_blanks : s->leading.items[0].blanks;
        if (i > 0 && pre > 0) str_push(&pr->output.out, '\n');
        set_indent(pr, indent);
        render_node(pr, s, indent);
        if (s->trailing.len) {
            str_append_cstr(&pr->output.line, " ");
            append_comment(pr, &s->trailing);
        }
    }
    for (size_t i = 0; i < tail->len; i++) {
        if (pr->output.line.len) push_line(pr);
        if ((stmts->len || i > 0) && tail->items[i].blanks > 0) str_push(&pr->output.out, '\n');
        set_indent(pr, indent);
        append_comment(pr, &tail->items[i].text);
    }
}

static void render_block(Printer *pr, const RFNode *n, int indent) {
    // An empty block is the one that stays on its line: `function() {}`
    // reads better than a `{` with nothing but a `}` under it.
    if (!n->kids.len && !n->tail.len) {
        str_append_cstr(&pr->output.line, "{}");
        return;
    }
    // Otherwise a block is never written on one line: `{ x }` becomes
    // a real indented body, which is what every R style guide asks
    // for and what makes the `} else {` shape below work.
    if (pr->output.probe) {
        pr->output.broke = true;
        return;
    }
    str_append_cstr(&pr->output.line, "{");
    render_statements(pr, &n->kids, &n->tail, indent + pr->opt.indent);
    new_line(pr, indent);
    str_append_cstr(&pr->output.line, "}");
}

// --- argument lists (calls, indexing, function parameters) --------

static void render_arg_flat(Printer *pr, const RFArg *a) {
    if (a->leading.len || a->trailing.len) {
        pr->output.broke = true;
        return;
    }
    if (a->name) {
        append_leaf(pr, &a->name->text);
        str_append_cstr(&pr->output.line, " = ");
    }
    if (a->value) render_node(pr, a->value, 0);
}

static void render_arg_list(Printer *pr, const RFArgs *args, const RFComments *tail, int indent,
                   const char *open, const char *close) {
    if (pr->output.probe) {
        if (tail->len) {
            pr->output.broke = true;
            return;
        }
        str_append_cstr(&pr->output.line, open);
        for (size_t i = 0; i < args->len; i++) {
            if (i > 0) str_append_cstr(&pr->output.line, ", ");
            render_arg_flat(pr, &args->items[i]);
            if (pr->output.broke) return;
        }
        str_append_cstr(&pr->output.line, close);
        return;
    }
    // One argument per line, closing delimiter back at the caller's
    // own indentation. No trailing comma: R does not allow one.
    str_append_cstr(&pr->output.line, open);
    int inner = indent + pr->opt.indent;
    for (size_t i = 0; i < args->len; i++) {
        new_line(pr, inner);
        const RFArg *a = &args->items[i];
        for (size_t j = 0; j < a->leading.len; ++j) {
            const RFComment *c = &a->leading.items[j];
            append_comment(pr, &c->text);
            new_line(pr, inner);
        }
        if (a->name) {
            append_leaf(pr, &a->name->text);
            str_append_cstr(&pr->output.line, " = ");
        }
        if (a->value) render_node(pr, a->value, inner);
        if (i + 1 < args->len) str_append_cstr(&pr->output.line, ",");
        if (a->trailing.len) {
            str_append_cstr(&pr->output.line, " ");
            append_comment(pr, &a->trailing);
        }
    }
    for (size_t j = 0; j < tail->len; ++j) {
        const RFComment *c = &tail->items[j];
        new_line(pr, inner);
        append_comment(pr, &c->text);
    }
    set_indent(pr, indent);
    str_append_cstr(&pr->output.line, close);
}

// --- calls, indexing, definitions --------------------------------

// True for a node whose own layout can absorb the overflow, so an
// assignment keeps it on the `x <- ` line and lets it break inside
// itself rather than pushing the whole value down a line.
static bool breakable(const RFNode *n) {
    if (n->kind == RF_LEAF) return false;
    if (n->kind == RF_UNARY) return breakable(n->kids.items[0]);
    return true;
}

// The opening line of a value that can be "hugged": a brace block, or
// a function definition with one. Returns false for anything else.
static bool hug_head(Printer *pr, const RFNode *v, Str *s) {
    if (v->leading.len) return false;
    if (v->kind == RF_BLOCK) {
        str_append_cstr(s, "{");
        return true;
    }
    if (v->kind == RF_FUNC && v->kids.len && v->kids.items[0]->kind == RF_BLOCK) {
        if (!flat_arg_list(pr, &v->args, &v->tail, sv_eq_cstr(str_view(&v->text), "\\") ? "\\(" : "function(", ")", s))
            return false;
        str_append_cstr(s, " {");
        return true;
    }
    return false;
}

// `test_that("name", {` / `map(xs, function(x) {`: when the last
// argument is a block (or a function with one) it stays on the call's
// own line and only its body is indented, instead of the whole
// argument list exploding one-per-line.
static bool try_hug(Printer *pr, const RFNode *n, int indent) {
    if (!n->args.len || n->tail.len) return false;
    const RFArg *last = &n->args.items[n->args.len - 1];
    if (!last->value || last->leading.len || last->trailing.len) return false;
    Str hug = {0};
    if (!hug_head(pr, last->value, &hug)) return false;
    Printer head_probe = {.opt = pr->opt, .output.probe = true};
    render_kind(&head_probe, n->kids.items[0], 0);
    str_append_cstr(&head_probe.output.line, "(");
    for (size_t i = 0; i + 1 < n->args.len && !head_probe.output.broke; ++i) {
        render_arg_flat(&head_probe, &n->args.items[i]);
        str_append_cstr(&head_probe.output.line, ", ");
    }
    if (last->name && !head_probe.output.broke) {
        append_leaf(&head_probe, &last->name->text);
        str_append_cstr(&head_probe.output.line, " = ");
    }
    bool ok = !head_probe.output.broke &&
        col(pr) + r_format_width(str_view(&head_probe.output.line)) + r_format_width(str_view(&hug)) <= pr->opt.width;
    if (ok) str_append(&pr->output.line, str_view(&head_probe.output.line));
    r_format_output_free(&head_probe.output);
    str_free(&hug);
    if (!ok) return false;
    render_node(pr, last->value, indent);
    str_append_cstr(&pr->output.line, ")");
    return true;
}

static void render_call(Printer *pr, const RFNode *n, int indent) {
    if (!pr->output.probe) {
        if (emit_flat(pr, n)) return;
        if (try_hug(pr, n, indent)) return;
    }
    render_node(pr, n->kids.items[0], indent);
    render_arg_list(pr, &n->args, &n->tail, indent, "(", ")");
}

static void render_index(Printer *pr, const RFNode *n, int indent) {
    if (!pr->output.probe) {
        if (emit_flat(pr, n)) return;
    }
    render_node(pr, n->kids.items[0], indent);
    render_arg_list(pr, &n->args, &n->tail, indent, n->bracket2 ? "[[" : "[", n->bracket2 ? "]]" : "]");
}

static void render_func(Printer *pr, const RFNode *n, int indent) {
    const char *open = sv_eq_cstr(str_view(&n->text), "\\") ? "\\(" : "function(";
    if (pr->output.probe) {
        render_arg_list(pr, &n->args, &n->tail, 0, open, ")");
        if (pr->output.broke) return;
        str_append_cstr(&pr->output.line, " ");
        render_node(pr, n->kids.items[0], 0);
        return;
    }
    if (emit_flat(pr, n)) return;
    // A block body is the usual reason the flat form did not fit, and
    // the parameter list itself is generally still fine on one line.
    Str head = {0};
    if (flat_arg_list(pr, &n->args, &n->tail, open, ")", &head) && fits(pr, str_view(&head))) {
        str_append(&pr->output.line, str_view(&head));
        str_free(&head);
        str_append_cstr(&pr->output.line, " ");
        render_node(pr, n->kids.items[0], indent);
        return;
    }
    str_free(&head);
    render_arg_list(pr, &n->args, &n->tail, indent, open, ")");
    str_append_cstr(&pr->output.line, " ");
    render_node(pr, n->kids.items[0], indent);
}

// --- control flow -------------------------------------------------

// `if (`/`while (` plus a condition plus `) `, broken inside the
// parentheses when the condition is too wide to sit on the line.
// `extra` is what will follow on the same line (1 for a `{`).
static void render_header(Printer *pr, const char *open, const RFNode *cond, int indent, int extra) {
    Str c = {0};
    if (flat(pr, cond, &c) && col(pr) + r_format_width(sv_from_cstr(open)) + r_format_width(str_view(&c)) + 2 + extra <= pr->opt.width) {
        str_append_cstr(&pr->output.line, open);
        str_append(&pr->output.line, str_view(&c));
        str_free(&c);
        str_append_cstr(&pr->output.line, ") ");
        return;
    }
    str_free(&c);
    str_append_cstr(&pr->output.line, open);
    new_line(pr, indent + pr->opt.indent);
    render_node(pr, cond, indent + pr->opt.indent);
    new_line(pr, indent);
    str_append_cstr(&pr->output.line, ") ");
}

static void render_if(Printer *pr, const RFNode *n, int indent) {
    if (pr->output.probe) {
        str_append_cstr(&pr->output.line, "if (");
        render_node(pr, n->kids.items[0], 0);
        str_append_cstr(&pr->output.line, ") ");
        render_node(pr, n->kids.items[1], 0);
        if (n->kids.len > 2) {
            str_append_cstr(&pr->output.line, " else ");
            render_node(pr, n->kids.items[2], 0);
        }
        return;
    }
    if (emit_flat(pr, n)) return;
    render_header(pr, "if (", n->kids.items[0], indent, n->kids.items[1]->kind == RF_BLOCK ? 1 : 0);
    render_node(pr, n->kids.items[1], indent);
    if (n->kids.len > 2) {
        str_append_cstr(&pr->output.line, " else ");
        render_node(pr, n->kids.items[2], indent);
    }
}

static void render_for(Printer *pr, const RFNode *n, int indent) {
    if (pr->output.probe) {
        str_append_cstr(&pr->output.line, "for (");
        str_append(&pr->output.line, str_view(&n->kids.items[0]->text));
        str_append_cstr(&pr->output.line, " in ");
        render_node(pr, n->kids.items[1], 0);
        str_append_cstr(&pr->output.line, ") ");
        render_node(pr, n->kids.items[2], 0);
        return;
    }
    if (emit_flat(pr, n)) return;
    Str seq = {0};
    Str head = str_from(sv_from_cstr("for ("));
    str_append(&head, str_view(&n->kids.items[0]->text));
    str_append_cstr(&head, " in ");
    int extra = n->kids.items[2]->kind == RF_BLOCK ? 1 : 0;
    if (flat(pr, n->kids.items[1], &seq) && col(pr) + r_format_width(str_view(&head)) + r_format_width(str_view(&seq)) + 2 + extra <= pr->opt.width) {
        str_append(&pr->output.line, str_view(&head));
        str_append(&pr->output.line, str_view(&seq));
        str_append_cstr(&pr->output.line, ") ");
    } else {
        str_append(&pr->output.line, str_view(&head));
        new_line(pr, indent + pr->opt.indent);
        render_node(pr, n->kids.items[1], indent + pr->opt.indent);
        new_line(pr, indent);
        str_append_cstr(&pr->output.line, ") ");
    }
    str_free(&head);
    str_free(&seq);
    render_node(pr, n->kids.items[2], indent);
}

static void render_while(Printer *pr, const RFNode *n, int indent) {
    if (pr->output.probe) {
        str_append_cstr(&pr->output.line, "while (");
        render_node(pr, n->kids.items[0], 0);
        str_append_cstr(&pr->output.line, ") ");
        render_node(pr, n->kids.items[1], 0);
        return;
    }
    if (emit_flat(pr, n)) return;
    render_header(pr, "while (", n->kids.items[0], indent, n->kids.items[1]->kind == RF_BLOCK ? 1 : 0);
    render_node(pr, n->kids.items[1], indent);
}

static void render_repeat(Printer *pr, const RFNode *n, int indent) {
    str_append_cstr(&pr->output.line, "repeat ");
    render_node(pr, n->kids.items[0], pr->output.probe ? 0 : indent);
}

// --- operators ----------------------------------------------------

static void render_binary(Printer *pr, const RFNode *n, int indent) {
    StrView op = str_view(&n->text);
    if (pr->output.probe) {
        if (n->op_trailing.len) {
            pr->output.broke = true;
            return;
        }
        render_node(pr, n->kids.items[0], 0);
        if (pr->output.broke) return;
        if (r_format_tight_operator(op)) {
            str_append(&pr->output.line, op);
        } else {
            str_append_cstr(&pr->output.line, " ");
            str_append(&pr->output.line, op);
            str_append_cstr(&pr->output.line, " ");
        }
        render_node(pr, n->kids.items[1], 0);
        return;
    }
    if (emit_flat(pr, n)) return;
    // Assignment: the value keeps the `x <- ` line and breaks inside
    // itself (`x <- f(`...), which is what a call, a block or a
    // pipeline wants. Only a value with nowhere to break goes below.
    if (sv_eq_cstr(op, "<-") || sv_eq_cstr(op, "<<-") || sv_eq_cstr(op, "=")) {
        render_node(pr, n->kids.items[0], indent);
        str_append_cstr(&pr->output.line, " ");
        str_append(&pr->output.line, op);
        const RFNode *rhs = n->kids.items[1];
        if (n->op_trailing.len) {
            str_append_cstr(&pr->output.line, " ");
            append_comment(pr, &n->op_trailing);
            new_line(pr, indent + pr->opt.indent);
            render_node(pr, rhs, indent + pr->opt.indent);
            return;
        }
        str_append_cstr(&pr->output.line, " ");
        if (breakable(rhs)) {
            render_node(pr, rhs, indent);
        } else {
            new_line(pr, indent + pr->opt.indent);
            render_node(pr, rhs, indent + pr->opt.indent);
        }
        return;
    }
    // Everything else breaks as a chain: the whole run of same-
    // precedence operators is flattened so a pipeline or a ggplot `+`
    // stack lines its steps up at one indentation instead of nesting
    // them one level deeper each time.
    int prec = r_format_binary_precedence(op);
    ARRAY(const RFNode *) chain = {0};
    const RFNode *cur = n;
    const RFNode *first;
    for (;;) {
        array_push(&chain, cur);
        first = cur->kids.items[0];
        if (first->kind != RF_BINARY || r_format_binary_precedence(str_view(&first->text)) != prec ||
            r_format_right_associative(str_view(&first->text)) || first->leading.len) break;
        cur = first;
    }
    render_node(pr, first, indent);
    while (chain.len) {
        cur = chain.items[--chain.len];
        StrView step_op = str_view(&cur->text);
        if (!r_format_tight_operator(step_op)) str_append_cstr(&pr->output.line, " ");
        str_append(&pr->output.line, step_op);
        if (cur->op_trailing.len) {
            str_append_cstr(&pr->output.line, " ");
            append_comment(pr, &cur->op_trailing);
        }
        new_line(pr, indent + pr->opt.indent);
        render_node(pr, cur->kids.items[1], indent + pr->opt.indent);
    }
    array_free(&chain);
}


RFFormatResult r_format(StrView source, const RFFormatOptions *options) {
    RFFormatResult result = {0};
    RFLexResult lex = r_format_lex(source);
    if (lex.error.len) {
        result.error = lex.error;
        lex.error = (Str){0};
        result.error_line = lex.error_line;
    } else {
        RFNode *root = r_format_parse(&lex, &result.error, &result.error_line);
        if (root) {
            Printer printer = {.opt = options ? *options : (RFFormatOptions){80, 2}};
            if (printer.opt.width < 20) printer.opt.width = 20;
            if (printer.opt.indent < 1) printer.opt.indent = 1;
            render_statements(&printer, &root->kids, &root->tail, 0);
            result.text = r_format_output_finish(&printer.output);
            r_format_output_free(&printer.output);
            r_format_node_free(root);

            result.ok = r_format_tokens_equivalent(source, str_view(&result.text));
            if (!result.ok) {
                str_free(&result.text);
                result.error = str_from(sv_from_cstr("internal check failed (formatting would have changed the code)"));
            }
        }
    }
    r_format_lex_free(&lex);
    if (!result.ok) result.text = str_from(source);
    return result;
}
