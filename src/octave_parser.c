// Recursive-descent Octave parser. Lexical feedback is updated before each on-demand token request.
#include "octave_parser.h"
#include "octave_expr.h"
#include "octave_scope.h"

#include <stdarg.h>

typedef struct OctaveParser {
    OctaveParseResult *result;
    OctaveLexer lexer;
    StrView file_base;
    size_t cursor, command_argument_ok;
    int depth, function_depth;
    bool endfunction_found, parsing_subfunctions, parsing_local_functions, parsing_classdef, in_anon_body;
    OctaveScopes scopes;
    ARRAY(char) error_context;
    StrMap param_names;
    Str scratch, name_scratch, anon_error;
    int anon_error_line, anon_error_col;
} OctaveParser;

static const char *format(OctaveParser *p, const char *pattern, ...) MEP_PRINTF(2, 3);
static const char *format(OctaveParser *p, const char *pattern, ...) {
    str_clear(&p->scratch);
    va_list args;
    va_start(args, pattern);
    str_vappendf(&p->scratch, pattern, args);
    va_end(args);
    return str_cstr(&p->scratch);
}

static const OctaveLexToken *peek(OctaveParser *p);
static const OctaveLexToken *peek2(OctaveParser *p);
static int take(OctaveParser *p);
static bool peek_kw(OctaveParser *p, const char *s);
static bool peek_sep(OctaveParser *p);
static bool peek_end(OctaveParser *p);
static void error_at(OctaveParser *p, const char *msg, int line, int col, int tok);
static void syntax_error(OctaveParser *p);
static void error_at_token_start(OctaveParser *p, const char *msg, int tok);
static void error_after(OctaveParser *p, const char *msg, int tok);
static bool enter_depth(OctaveParser *p);
static int new_node(OctaveParser *p, OctaveNodeKind kind, int first);
static bool file(OctaveParser *p);
static bool statement_list(OctaveParser *p, int list);
static bool starts_statement(OctaveParser *p);
static void take_terminator(OctaveParser *p, int stmt);
static int statement_impl(OctaveParser *p);
static int expression_impl(OctaveParser *p);
static bool validate_assign_lhs(OctaveParser *p, int lhs);
static int make_assign(OctaveParser *p, int lhs, int op, int rhs);
static void anon_invalid(OctaveParser *p, int node, StrView op);
static bool validate_array_list(OctaveParser *p, int e);
static int anon_fcn(OctaveParser *p);
static int simple_expr_impl(OctaveParser *p, int min_prec);
static int colon_expr(OctaveParser *p);
static int oper_expr_impl(OctaveParser *p, int min_prec);
static int power_expr_impl(OctaveParser *p);
static int make_binary(OctaveParser *p, int left, int op, int right);
static int make_postfix(OctaveParser *p, int left);
static int index_expr(OctaveParser *p, int left);
static bool arg_list(OctaveParser *p, int node, const char *close);
static int argument(OctaveParser *p, const char *close);
static int field_expr(OctaveParser *p, int left);
static int primary_impl(OctaveParser *p);
static int matrix_or_cell(OctaveParser *p);
static bool arg_list_in_row(OctaveParser *p, int row, const char *close);
static int command(OctaveParser *p);
static bool check_end(OctaveParser *p, OctaveEndType expected);
static int declaration(OctaveParser *p);
static int condition(OctaveParser *p, bool opt_sep);
static int if_command(OctaveParser *p);
static int switch_command(OctaveParser *p);
static int while_command(OctaveParser *p);
static int do_command(OctaveParser *p);
static int for_command(OctaveParser *p);
static int try_command(OctaveParser *p);
static int param_list(OctaveParser *p, bool anon);
static bool validate_param_list(OctaveParser *p, int node, bool in, int at);
static int fcn_name(OctaveParser *p, int fn);
static bool name_function(OctaveParser *p, int fn, StrView name0, int id, bool check);
static int function_impl(OctaveParser *p);
static int arguments_block(OctaveParser *p);
static bool arg_validation(OctaveParser *p, int v);
static int classdef(OctaveParser *p);
static bool attr_list(OctaveParser *p, int node);
static int properties_block(OctaveParser *p);
static int methods_block(OctaveParser *p);
static bool external_method_decl(OctaveParser *p);
static int simple_block(OctaveParser *p, OctaveEndType et, bool enumeration);
static void check_commands_vs_variables(OctaveParser *p);
static int function(OctaveParser *p);
static int primary(OctaveParser *p);
static int power_expr(OctaveParser *p);
static int oper_expr(OctaveParser *p, int min_prec);
static int simple_expr(OctaveParser *p, int min_prec);
static int expression(OctaveParser *p);
static int statement(OctaveParser *p);

// --- tokens ---
static const OctaveLexToken *peek(OctaveParser *p) {
    while (p->cursor >= p->result->tokens.len) {
        OctaveLexToken *previous = p->result->tokens.len ? &p->result->tokens.items[p->result->tokens.len - 1] : NULL;
        if (previous && previous->kind == OCTAVE_TOKEN_Eof) {
            octave_tokens_repeat_last(&p->result->tokens);
        } else {
            octave_tokens_push(&p->result->tokens, octave_lexer_next(&p->lexer, previous));
        }
    }
    return &p->result->tokens.items[p->cursor];
}
static const OctaveLexToken *peek2(OctaveParser *p) {
    peek(p);
    const size_t save = p->cursor;
    p->cursor++;
    peek(p);
    p->cursor = save;
    return &p->result->tokens.items[p->cursor + 1];
}
static int take(OctaveParser *p) {
    peek(p);
    return (int)(p->cursor++);
}
static bool is_op(const OctaveLexToken *t, const char *s) { return t->kind == OCTAVE_TOKEN_Op && sv_eq_cstr(str_view(&t->text), s); }
static bool peek_op(OctaveParser *p, const char *s) { return is_op(peek(p), s); }
static bool peek_kw(OctaveParser *p, const char *s) {
    const OctaveLexToken *t = peek(p);
    return t->kind == OCTAVE_TOKEN_Keyword && sv_eq_cstr(str_view(&t->text), s);
}
static bool peek_sep(OctaveParser *p) {
    const OctaveTokenKind k = peek(p)->kind;
    return k == OCTAVE_TOKEN_Comma || k == OCTAVE_TOKEN_Semi || k == OCTAVE_TOKEN_Newline;
}
static bool peek_end(OctaveParser *p) {
    const OctaveLexToken *t = peek(p);
    return t->kind == OCTAVE_TOKEN_Keyword && octave_end_type(str_view(&t->text)) != OCTAVE_END_NONE;
}

// --- errors ---
static void error_at(OctaveParser *p, const char *msg, int line, int col, int tok) {
    if (!p->result->error.len) {
        str_set(&p->result->error, sv_from_cstr(msg));
        p->result->error_line = line;
        p->result->error_col = col;
        p->result->error_tok = tok;
    }
}
// A syntax error at the lookahead: where Octave's lexer stood after it.
static void syntax_error(OctaveParser *p) {
    const OctaveLexToken *t = peek(p);
    const char *msg = "syntax error";
    if (p->error_context.len)
        msg = p->error_context.items[p->error_context.len - 1] == 'A' ? "anonymous function bodies must be single expressions" : "invalid parameter list";
    error_at(p, msg, t->after_line, t->after_col - 1, (int)(p->cursor));
}
// bison_error (msg, tok->beg_pos ())
static void error_at_token_start(OctaveParser *p, const char *msg, int tok) {
    const OctaveLexToken *t = &p->result->tokens.items[(size_t)(tok)];
    // Octave's column carries the drift of the separators its lexer
    // unput on the line (`[-1 1]end`): measure back from after_col.
    int col = t->col;
    if (!t->synthetic && t->after_line == t->line + 1 && t->end > t->begin) col = t->after_col - 1 - (t->end - t->begin);
    error_at(p, msg, t->line + 1, col, tok);
}
// bison_error (msg): the lexer's position after token `tok`
static void error_after(OctaveParser *p, const char *msg, int tok) {
    const OctaveLexToken *t = &p->result->tokens.items[(size_t)(tok)];
    error_at(p, msg, t->after_line, t->after_col - 1, tok);
}

static bool enter_depth(OctaveParser *p) {
    if (p->depth == OCTAVE_MAX_DEPTH) {
        const OctaveLexToken *t = peek(p);
        error_at(p, "nesting too deep", t->after_line, t->after_col - 1, (int)(p->cursor));
        return false;
    }
    ++p->depth;
    return true;
}

static int new_node(OctaveParser *p, OctaveNodeKind kind, int first) {
    return octave_ast_add(&p->result->nodes, kind, first);
}
static OctaveAstNode *n(OctaveParser *p, int i) { return &p->result->nodes.items[(size_t)(i)]; }
static void finish(OctaveParser *p, int node) { n(p, node)->last = (int)(p->cursor) - 1; }
static void add(OctaveParser *p, int node, int kid) { octave_ast_add_child(&p->result->nodes, node, kid); }
// Keep a failed production out of the partially parsed tree.
static bool add_parsed(OctaveParser *p, int node, int child) {
    if (child < 0) return false;
    add(p, node, child);
    return true;
}
static int last(OctaveParser *p) { return (int)(p->cursor) - 1; }

static void mark_variable(OctaveParser *p, StrView name) { octave_scope_mark_variable(&p->scopes, name); }

// --- the file ---
static bool file(OctaveParser *p) {
    octave_scope_open(&p->scopes, false, false);
    const int root = new_node(p, OCTAVE_NODE_StatementList, 0);
    p->result->root = root;
    // `file : begin_file opt_sep classdef ...`
    size_t save = p->cursor;
    while (peek_sep(p)) take(p);
    if (peek_kw(p, "classdef")) {
        const int cd = classdef(p);
        if (cd < 0) return false;
        add(p, root, cd);
        // parsing_local_fcns: functions after the class
        p->parsing_local_functions = true;
        for (;;) {
            while (peek_sep(p)) take(p);
            if (peek_kw(p, "function")) {
                if (!add_parsed(p, root, function(p))) return false;
                continue;
            }
            break;
        }
        if (peek(p)->kind != OCTAVE_TOKEN_Eof) {
            syntax_error(p);
            return false;
        }
        finish(p, root);
        return true;
    }
    p->cursor = save;
    if (!statement_list(p, root)) return false;
    if (peek(p)->kind != OCTAVE_TOKEN_Eof) {
        syntax_error(p);
        return false;
    }
    finish(p, root);
    return true;
}

// statement_list : opt_sep opt_list; the caller checks the token after.
static bool statement_list(OctaveParser *p, int list) {
    while (peek_sep(p)) take(p);
    for (;;) {
        if (!starts_statement(p)) return true;
        if (!add_parsed(p, list, statement(p))) return false;
        if (!peek_sep(p)) return true;
        while (peek_sep(p)) take(p);
    }
}
static bool starts_statement(OctaveParser *p) {
    const OctaveLexToken *t = peek(p);
    switch (t->kind) {
    case OCTAVE_TOKEN_Name:
    case OCTAVE_TOKEN_Number:
    case OCTAVE_TOKEN_SqString:
    case OCTAVE_TOKEN_DqString:
    case OCTAVE_TOKEN_FcnHandle:
    case OCTAVE_TOKEN_MetaQuery:
    case OCTAVE_TOKEN_SuperclassRef:
        return true;
    case OCTAVE_TOKEN_Keyword: {
        StrView w = str_view(&t->text);
        return sv_eq_cstr(w, "global") || sv_eq_cstr(w, "persistent") || sv_eq_cstr(w, "if") || sv_eq_cstr(w, "switch") || sv_eq_cstr(w, "while") || sv_eq_cstr(w, "do") ||
               sv_eq_cstr(w, "for") || sv_eq_cstr(w, "parfor") || sv_eq_cstr(w, "break") || sv_eq_cstr(w, "continue") || sv_eq_cstr(w, "return") || sv_eq_cstr(w, "spmd") ||
               sv_eq_cstr(w, "unwind_protect") || sv_eq_cstr(w, "try") || sv_eq_cstr(w, "function") || sv_eq_cstr(w, "__FILE__") || sv_eq_cstr(w, "__LINE__");
    }
    case OCTAVE_TOKEN_Op: {
        StrView o = str_view(&t->text);
        return sv_eq_cstr(o, "(") || sv_eq_cstr(o, "[") || sv_eq_cstr(o, "{") || sv_eq_cstr(o, "@") || sv_eq_cstr(o, "+") || sv_eq_cstr(o, "-") || sv_eq_cstr(o, "~") || sv_eq_cstr(o, "!") ||
               sv_eq_cstr(o, "++") || sv_eq_cstr(o, "--");
    }
    default:
        return false;
    }
}
static void take_terminator(OctaveParser *p, int stmt) {
    const OctaveTokenKind k = peek(p)->kind;
    if (k == OCTAVE_TOKEN_Comma || k == OCTAVE_TOKEN_Semi) n(p, stmt)->sep = (int)(p->cursor);
}

static int statement_impl(OctaveParser *p) {
    const OctaveLexToken *t = peek(p);
    if (t->kind == OCTAVE_TOKEN_Keyword && !sv_eq_cstr(str_view(&t->text), "__FILE__") && !sv_eq_cstr(str_view(&t->text), "__LINE__")) return command(p);
    if (t->kind == OCTAVE_TOKEN_Name) {
        // word_list_cmd: identifier word_list. The words are the
        // command-syntax arguments the lexer made, but any string
        // token will do: `disp"hi"` is a command too.
        const OctaveLexToken *n2 = peek2(p);
        if (n2->kind == OCTAVE_TOKEN_SqString || n2->kind == OCTAVE_TOKEN_DqString) {
            const int node = new_node(p, OCTAVE_NODE_Command, (int)(p->cursor));
            n(p, node)->tok = take(p);
            while (peek(p)->kind == OCTAVE_TOKEN_SqString || peek(p)->kind == OCTAVE_TOKEN_DqString) take(p);
            finish(p, node);
            octave_scope_add_command(&p->scopes, node);
            take_terminator(p, node);
            return node;
        }
    }
    const int e = expression(p);
    if (e < 0) return -1;
    int node = e;
    if (n(p, e)->kind != OCTAVE_NODE_Assign) {
        node = new_node(p, OCTAVE_NODE_ExprStmt, n(p, e)->first);
        add(p, node, e);
        n(p, node)->last = n(p, e)->last;
    }
    take_terminator(p, node);
    return node;
}

// --- expressions ---
static int expression_impl(OctaveParser *p) {
    if (peek_op(p, "@")) return anon_fcn(p);
    const int lhs = simple_expr(p, 1);
    if (lhs < 0) return -1;
    const OctaveLexToken *lookahead = peek(p);
    if (octave_assignment_operator(lookahead->kind, (str_view(&lookahead->text)))) {
        if (!validate_assign_lhs(p, lhs)) return -1;
        const int op = take(p);
        const int rhs = expression(p);
        if (rhs < 0) return -1;
        return make_assign(p, lhs, op, rhs);
    }
    if ((n(p, lhs)->kind == OCTAVE_NODE_Matrix || n(p, lhs)->kind == OCTAVE_NODE_Cell) && !validate_array_list(p, lhs))
        return -1;
    return lhs;
}

static bool validate_assign_lhs(OctaveParser *p, int lhs) {
    const int eq = (int)(p->cursor);
    const OctaveExprView view = {.ast = &p->result->nodes, .tokens = &p->result->tokens};
    switch (octave_assignment_validate(&view, lhs)) {
    case OCTAVE_ASSIGNMENT_EMPTY:
        error_after(p, "invalid empty left hand side of assignment", eq);
        return false;
    case OCTAVE_ASSIGNMENT_CONSTANT:
        error_after(p, "invalid constant left hand side of assignment", eq);
        return false;
    case OCTAVE_ASSIGNMENT_INVALID:
        error_after(p, "invalid left hand side of assignment", eq);
        return false;
    case OCTAVE_ASSIGNMENT_OK:
        break;
    }
    const OctaveAssignmentTargets targets = octave_assignment_targets(&view, lhs);
    for (size_t i = 0; i < targets.count; ++i) {
        const int token = octave_assignment_name(&view, targets.single >= 0 ? targets.single : targets.items[i]);
        if (token >= 0) mark_variable(p, str_view(&p->result->tokens.items[(size_t)(token)].text));
    }
    return true;
}

static int make_assign(OctaveParser *p, int lhs, int op, int rhs) {
    const OctaveExprView view = {.ast = &p->result->nodes, .tokens = &p->result->tokens};
    const OctaveAssignmentTargets targets = octave_assignment_targets(&view, lhs);
    const OctaveLexToken *opt = &p->result->tokens.items[(size_t)(op)];
    if (targets.single < 0 && !sv_eq_cstr(str_view(&opt->text), "=")) {
        error_at_token_start(p, "computed multiple assignment not allowed", op);
        return -1;
    }
    for (size_t i = 0; i < targets.count; ++i) {
        const int token = octave_assignment_name(&view, targets.single >= 0 ? targets.single : targets.items[i]);
        if (token >= 0) {
            StrView name = str_view(&p->result->tokens.items[(size_t)(token)].text);
            if (octave_reserved_keyword(name)) {
                error_at_token_start(p, format(p, "invalid assignment to keyword \"%s\"", name.ptr), op);
                return -1;
            }
        }
    }
    const int node = new_node(p, OCTAVE_NODE_Assign, n(p, lhs)->first);
    n(p, node)->op = op;
    add(p, node, lhs);
    add(p, node, rhs);
    n(p, node)->last = n(p, rhs)->last;
    if (p->in_anon_body) anon_invalid(p, node, str_view(&opt->text));
    return node;
}
static void anon_invalid(OctaveParser *p, int node, StrView op) {
    const OctaveLexToken *t = &p->result->tokens.items[(size_t)(n(p, node)->first)];
    // Reported once the body is complete; remembered here.
    if (!p->anon_error.len) {
        str_append(&p->anon_error, SV_LIT("invalid use of operator "));
        str_append(&p->anon_error, op);
        str_append(&p->anon_error, SV_LIT(" in anonymous function"));
        p->anon_error_line = t->line + 1;
        p->anon_error_col = t->col;
    }
}

static bool validate_array_list(OctaveParser *p, int e) {
    const OctaveExprView view = {.ast = &p->result->nodes, .tokens = &p->result->tokens};
    if (!octave_array_contains_tilde(&view, e)) return true;
    const OctaveLexToken *t = peek(p);
    error_at(p, n(p, e)->kind == OCTAVE_NODE_Matrix ? "invalid use of tilde (~) in matrix expression"
                                      : "invalid use of tilde (~) in cell expression",
            t->after_line, t->after_col - 1, (int)(p->cursor));
    return false;
}

static int anon_fcn(OctaveParser *p) {
    const int at = take(p);  // '@' (the lexer counted a function handle)
    const int node = new_node(p, OCTAVE_NODE_AnonFcn, at);
    n(p, node)->op = at;
    if (!peek_op(p, "(")) {
        syntax_error(p);
        return -1;
    }
    const int params = param_list(p, true);
    if (params < 0) return -1;
    add(p, node, params);
    // anon_fcn_begin
    p->lexer.feedback.at_bos = true;
    p->lexer.feedback.parsing_anon_fcn_body = true;
    array_push(&p->error_context, 'A');
    const bool saved = p->in_anon_body;
    p->in_anon_body = true;
    const int body = expression(p);
    if (body < 0) return -1;
    p->in_anon_body = saved;
    --p->error_context.len;
    add(p, node, body);
    p->lexer.feedback.parsing_anon_fcn_body = false;
    octave_lex_pop_nest(&p->lexer.stacks);
    n(p, node)->last = n(p, body)->last;
    if (p->anon_error.len && !p->in_anon_body) {
        error_at(p, str_cstr(&p->anon_error), p->anon_error_line, p->anon_error_col, -1);
        return -1;
    }
    return node;
}

// simple_expr: binary operators over colon_expr / oper_expr.
static int simple_expr_impl(OctaveParser *p, int min_prec) {
    int left = colon_expr(p);
    if (left < 0) return -1;
    for (;;) {
        const OctaveLexToken *token = peek(p);
        const int precedence = octave_logical_precedence(token->kind, str_view(&token->text));
        if (precedence < min_prec) break;
        const int op = take(p);
        const int right = simple_expr(p, precedence + 1);
        if (right < 0) return -1;
        const int node = new_node(p, OCTAVE_NODE_Binary, n(p, left)->first);
        n(p, node)->op = op;
        add(p, node, left);
        add(p, node, right);
        n(p, node)->last = n(p, right)->last;
        left = node;
    }
    return left;
}
static int colon_expr(OctaveParser *p) {
    const int a = oper_expr(p, 1);
    if (a < 0) return -1;
    if (!peek_op(p, ":")) return a;
    const int node = new_node(p, OCTAVE_NODE_Range, n(p, a)->first);
    add(p, node, a);
    n(p, node)->op = take(p);
    if (!add_parsed(p, node, oper_expr(p, 1))) return -1;
    if (peek_op(p, ":")) {
        take(p);
        if (!add_parsed(p, node, oper_expr(p, 1))) return -1;
    }
    n(p, node)->last = n(p, n(p, node)->kids.items[n(p, node)->kids.len - 1])->last;
    return node;
}

// Precedence levels: + - (1), * / \ .* ./ .\ (2), unary (3), ^ .^ ' .' (4), ++ -- (5), ( . { (6).
static int oper_expr_impl(OctaveParser *p, int min_prec) {
    int left;
    const OctaveLexToken *prefix = peek(p);
    if (octave_prefix_operator(prefix->kind, (str_view(&prefix->text)))) {
        const int op = take(p);
        const int operand = oper_expr(p, 4);
        if (operand < 0) return -1;
        left = new_node(p, OCTAVE_NODE_Prefix, op);
        n(p, left)->op = op;
        add(p, left, operand);
        n(p, left)->last = n(p, operand)->last;
        StrView o = str_view(&p->result->tokens.items[(size_t)(op)].text);
        if (p->in_anon_body && (sv_eq_cstr(o, "++") || sv_eq_cstr(o, "--"))) anon_invalid(p, left, o);
    } else {
        left = primary(p);
        if (left < 0) return -1;
    }
    for (;;) {
        const OctaveLexToken *t = peek(p);
        const OctaveOperatorRole role = octave_operator_role(t->kind, (str_view(&t->text)), min_prec);
        if (role == OCTAVE_OP_NONE) break;
        if (role == OCTAVE_OP_INDEX) {
            left = index_expr(p, left);
            if (left < 0) return -1;
        } else if (role == OCTAVE_OP_FIELD) {
            left = field_expr(p, left);
            if (left < 0) return -1;
        } else if (role == OCTAVE_OP_INCREMENT || role == OCTAVE_OP_TRANSPOSE) {
            left = make_postfix(p, left);
            if (role == OCTAVE_OP_INCREMENT && p->in_anon_body)
                anon_invalid(p, left, str_view(&p->result->tokens.items[(size_t)(n(p, left)->op)].text));
        } else {
            const int op = take(p);
            const int right = role == OCTAVE_OP_POWER ? power_expr(p) : oper_expr(p, role == OCTAVE_OP_PRODUCT ? 3 : 2);
            if (right < 0) return -1;
            left = make_binary(p, left, op, right);
        }
    }
    return left;
}
static int power_expr_impl(OctaveParser *p) {
    int left;
    const OctaveLexToken *prefix = peek(p);
    if (octave_prefix_operator(prefix->kind, (str_view(&prefix->text)))) {
        const int op = take(p);
        const int operand = power_expr(p);
        if (operand < 0) return -1;
        left = new_node(p, OCTAVE_NODE_Prefix, op);
        n(p, left)->op = op;
        add(p, left, operand);
        n(p, left)->last = n(p, operand)->last;
        return left;
    }
    left = primary(p);
    if (left < 0) return -1;
    for (;;) {
        const OctaveLexToken *t = peek(p);
        const OctaveOperatorRole role = octave_operator_role(t->kind, (str_view(&t->text)), 5);
        if (role == OCTAVE_OP_INDEX) {
            left = index_expr(p, left);
            if (left < 0) return -1;
        } else if (role == OCTAVE_OP_FIELD) {
            left = field_expr(p, left);
            if (left < 0) return -1;
        } else if (role == OCTAVE_OP_INCREMENT) left = make_postfix(p, left);
        else break;
    }
    return left;
}
static int make_binary(OctaveParser *p, int left, int op, int right) {
    const int node = new_node(p, OCTAVE_NODE_Binary, n(p, left)->first);
    n(p, node)->op = op;
    add(p, node, left);
    add(p, node, right);
    n(p, node)->last = n(p, right)->last;
    return node;
}
static int make_postfix(OctaveParser *p, int left) {
    const int op = take(p);
    const int node = new_node(p, OCTAVE_NODE_Postfix, n(p, left)->first);
    n(p, node)->op = op;
    add(p, node, left);
    n(p, node)->last = op;
    return node;
}
static int index_expr(OctaveParser *p, int left) {
    const int open = take(p);
    const bool brace = sv_eq_cstr(str_view(&p->result->tokens.items[(size_t)(open)].text), "{");
    const int node = new_node(p, OCTAVE_NODE_Index, n(p, left)->first);
    n(p, node)->op = open;
    add(p, node, left);
    const char *close = brace ? "}" : ")";
    if (!peek_op(p, close) && !arg_list(p, node, close)) return -1;
    if (!peek_op(p, close)) {
        syntax_error(p);
        return -1;
    }
    take(p);
    finish(p, node);
    for (size_t k = 1; k < n(p, node)->kids.len; k++)
        if (n(p, n(p, node)->kids.items[k])->kind == OCTAVE_NODE_Tilde) {
            error_after(p, "invalid use of empty argument (~) in index expression", last(p));
            return -1;
        }
    return node;
}
// arg_list: (expression | ':' | '~') separated by ','.
static bool arg_list(OctaveParser *p, int node, const char *close) {
    for (;;) {
        if (!add_parsed(p, node, argument(p, close))) return false;
        if (peek(p)->kind == OCTAVE_TOKEN_Comma) {
            take(p);
            continue;
        }
        return true;
    }
}
static int argument(OctaveParser *p, const char *close) {
    const OctaveLexToken *t = peek(p);
    if (is_op(t, ":")) {  // magic_colon: an expression never starts with ':'
        (void)close;
        const int node = new_node(p, OCTAVE_NODE_Colon, take(p));
        finish(p, node);
        return node;
    }
    if (is_op(t, "~") || is_op(t, "!")) {
        if (is_op(t, "~")) {
            const OctaveLexToken *n = peek2(p);
            if (n->kind == OCTAVE_TOKEN_Comma || n->kind == OCTAVE_TOKEN_Semi || is_op(n, ")") || is_op(n, "]") || is_op(n, "}")) {
                const int node = new_node(p, OCTAVE_NODE_Tilde, take(p));
                finish(p, node);
                return node;
            }
        }
    }
    return expression(p);
}
static int field_expr(OctaveParser *p, int left) {
    const int dot = take(p);
    p->lexer.feedback.looking_at_indirect_ref = true;
    const OctaveLexToken *t = peek(p);
    if (t->kind == OCTAVE_TOKEN_StructElt) {
        const int node = new_node(p, OCTAVE_NODE_Field, n(p, left)->first);
        n(p, node)->op = dot;
        n(p, node)->tok = take(p);
        p->lexer.feedback.looking_at_indirect_ref = false;
        add(p, node, left);
        finish(p, node);
        return node;
    }
    if (is_op(t, "(")) {
        take(p);
        p->lexer.feedback.looking_at_indirect_ref = false;
        const int e = expression(p);
        if (e < 0) return -1;
        if (!peek_op(p, ")")) {
            syntax_error(p);
            return -1;
        }
        take(p);
        const int node = new_node(p, OCTAVE_NODE_DynField, n(p, left)->first);
        n(p, node)->op = dot;
        add(p, node, left);
        add(p, node, e);
        finish(p, node);
        return node;
    }
    syntax_error(p);
    return -1;
}

static int primary_impl(OctaveParser *p) {
    const OctaveLexToken *t = peek(p);
    switch (t->kind) {
    case OCTAVE_TOKEN_Name: {
        const int node = new_node(p, sv_eq_cstr(str_view(&t->text), "end") ? OCTAVE_NODE_End : OCTAVE_NODE_Identifier, (int)(p->cursor));
        n(p, node)->tok = take(p);
        finish(p, node);
        // A command-syntax word after a name outside statement position:
        // Octave's (LALR-merged) word_list_cmd state takes the first word
        // and only then fails, on the token after it.
        if (peek(p)->kind == OCTAVE_TOKEN_SqString && peek(p)->command_arg) {
            take(p);
            peek(p);
            syntax_error(p);
            return -1;
        }
        return node;
    }
    case OCTAVE_TOKEN_Number: {
        const int node = new_node(p, OCTAVE_NODE_Number, (int)(p->cursor));
        n(p, node)->tok = take(p);
        finish(p, node);
        return node;
    }
    case OCTAVE_TOKEN_SqString:
    case OCTAVE_TOKEN_DqString: {
        if (t->command_arg && p->cursor != p->command_argument_ok) {
            syntax_error(p);
            return -1;
        }
        const int node = new_node(p, OCTAVE_NODE_String, (int)(p->cursor));
        n(p, node)->tok = take(p);
        finish(p, node);
        return node;
    }
    case OCTAVE_TOKEN_FcnHandle:
    case OCTAVE_TOKEN_MetaQuery:
    case OCTAVE_TOKEN_SuperclassRef: {
        const OctaveNodeKind k = t->kind == OCTAVE_TOKEN_FcnHandle   ? OCTAVE_NODE_FcnHandle
                       : t->kind == OCTAVE_TOKEN_MetaQuery ? OCTAVE_NODE_MetaQuery
                                                  : OCTAVE_NODE_SuperclassRef;
        const int node = new_node(p, k, (int)(p->cursor));
        n(p, node)->tok = take(p);
        finish(p, node);
        return node;
    }
    case OCTAVE_TOKEN_Keyword:
        if (sv_eq_cstr(str_view(&t->text), "__FILE__") || sv_eq_cstr(str_view(&t->text), "__LINE__")) {
            const int node = new_node(p, sv_eq_cstr(str_view(&t->text), "__FILE__") ? OCTAVE_NODE_String : OCTAVE_NODE_Number, (int)(p->cursor));
            n(p, node)->tok = take(p);
            finish(p, node);
            return node;
        }
        syntax_error(p);
        return -1;
    case OCTAVE_TOKEN_Op:
        if (sv_eq_cstr(str_view(&t->text), "(")) {
            const int node = new_node(p, OCTAVE_NODE_Paren, (int)(p->cursor));
            n(p, node)->op = take(p);
            if (!add_parsed(p, node, expression(p))) return -1;
            if (!peek_op(p, ")")) {
                syntax_error(p);
                return -1;
            }
            take(p);
            finish(p, node);
            return node;
        }
        if (sv_eq_cstr(str_view(&t->text), "[") || sv_eq_cstr(str_view(&t->text), "{")) return matrix_or_cell(p);
        syntax_error(p);
        return -1;
    default:
        syntax_error(p);
        return -1;
    }
}

// matrix / cell: rows of cell_or_matrix_row separated by ';'.
static int matrix_or_cell(OctaveParser *p) {
    const int open = take(p);
    const bool cell = sv_eq_cstr(str_view(&p->result->tokens.items[(size_t)(open)].text), "{");
    const char *close = cell ? "}" : "]";
    const int node = new_node(p, cell ? OCTAVE_NODE_Cell : OCTAVE_NODE_Matrix, open);
    n(p, node)->op = open;
    for (;;) {
        // cell_or_matrix_row: [','] [arg_list [',']]
        const int row = new_node(p, OCTAVE_NODE_Row, (int)(p->cursor));
        if (peek(p)->kind == OCTAVE_TOKEN_Comma) take(p);
        if (!(peek(p)->kind == OCTAVE_TOKEN_Semi || peek_op(p, close))) {
            if (!arg_list_in_row(p, row, close)) return -1;
        }
        finish(p, row);
        add(p, node, row);
        if (peek(p)->kind == OCTAVE_TOKEN_Semi) {
            take(p);
            continue;
        }
        break;
    }
    if (!peek_op(p, close)) {
        syntax_error(p);
        return -1;
    }
    take(p);
    finish(p, node);
    return node;
}
static bool arg_list_in_row(OctaveParser *p, int row, const char *close) {
    for (;;) {
        if (!add_parsed(p, row, argument(p, close))) return false;
        if (peek(p)->kind == OCTAVE_TOKEN_Comma) {
            take(p);
            if (peek(p)->kind == OCTAVE_TOKEN_Semi || peek_op(p, close)) return true;  // trailing ','
            continue;
        }
        return true;
    }
}

// --- commands ---
static int command(OctaveParser *p) {
    const OctaveLexToken *t = peek(p);
    StrView w = str_view(&t->text);
    if (sv_eq_cstr(w, "global") || sv_eq_cstr(w, "persistent")) return declaration(p);
    if (sv_eq_cstr(w, "if")) return if_command(p);
    if (sv_eq_cstr(w, "switch")) return switch_command(p);
    if (sv_eq_cstr(w, "while")) return while_command(p);
    if (sv_eq_cstr(w, "do")) return do_command(p);
    if (sv_eq_cstr(w, "for") || sv_eq_cstr(w, "parfor")) return for_command(p);
    if (sv_eq_cstr(w, "break") || sv_eq_cstr(w, "continue") || sv_eq_cstr(w, "return")) {
        const int node = new_node(p, OCTAVE_NODE_Jump, (int)(p->cursor));
        n(p, node)->tok = take(p);
        finish(p, node);
        if (!sv_eq_cstr(w, "return") && p->lexer.feedback.looping == 0) {
            error_after(p, sv_eq_cstr(w, "break") ? "break must appear within a loop" : "continue must appear within a loop",
                       n(p, node)->tok);
            return -1;
        }
        take_terminator(p, node);
        return node;
    }
    if (sv_eq_cstr(w, "spmd")) {
        const int node = new_node(p, OCTAVE_NODE_Spmd, take(p));
        const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
        if (!statement_list(p, body)) return -1;
        finish(p, body);
        add(p, node, body);
        if (!check_end(p, OCTAVE_END_SPMD)) return -1;
        finish(p, node);
        return node;
    }
    if (sv_eq_cstr(w, "unwind_protect")) {
        const int node = new_node(p, OCTAVE_NODE_Unwind, take(p));
        const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
        if (!statement_list(p, body)) return -1;
        finish(p, body);
        add(p, node, body);
        if (!peek_kw(p, "unwind_protect_cleanup")) {
            syntax_error(p);
            return -1;
        }
        take(p);
        const int cleanup = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
        if (!statement_list(p, cleanup)) return -1;
        finish(p, cleanup);
        add(p, node, cleanup);
        if (!check_end(p, OCTAVE_END_UNWIND)) return -1;
        finish(p, node);
        return node;
    }
    if (sv_eq_cstr(w, "try")) return try_command(p);
    if (sv_eq_cstr(w, "function")) return function(p);
    syntax_error(p);
    return -1;
}

// END, checked against the construct it closes.
static bool check_end(OctaveParser *p, OctaveEndType expected) {
    if (!peek_end(p)) {
        syntax_error(p);
        return false;
    }
    const int tok = take(p);
    const OctaveEndType got = octave_end_type(str_view(&p->result->tokens.items[(size_t)(tok)].text));
    if (got != expected && got != OCTAVE_END_SIMPLE) {
        error_at_token_start(p, format(p, "'%s' command matched by '%s'", octave_end_type_name(expected),
                                 octave_end_type_name(got)), tok);
        return false;
    }
    return true;
}

static int declaration(OctaveParser *p) {
    const int node = new_node(p, OCTAVE_NODE_Decl, (int)(p->cursor));
    n(p, node)->tok = take(p);
    // decl_init_list: one or more decl_elt
    if (peek(p)->kind != OCTAVE_TOKEN_Name) {
        syntax_error(p);
        return -1;
    }
    while (peek(p)->kind == OCTAVE_TOKEN_Name) {
        const int elt = new_node(p, OCTAVE_NODE_DeclElt, (int)(p->cursor));
        const int id = new_node(p, OCTAVE_NODE_Identifier, (int)(p->cursor));
        n(p, id)->tok = take(p);
        finish(p, id);
        n(p, elt)->name = id;
        mark_variable(p, str_view(&p->result->tokens.items[(size_t)(n(p, id)->tok)].text));
        if (peek_op(p, "=")) {
            take(p);
            if (!add_parsed(p, elt, expression(p))) return -1;
        }
        finish(p, elt);
        add(p, node, elt);
    }
    p->lexer.feedback.looking_at_decl_list = false;
    finish(p, node);
    take_terminator(p, node);
    return node;
}

// `if`/`elseif`/`case` conditions: opt_sep expression stmt_begin
static int condition(OctaveParser *p, bool opt_sep) {
    if (opt_sep)
        while (peek_sep(p)) take(p);
    const int e = expression(p);
    if (e < 0) return -1;
    p->lexer.feedback.at_bos = true;  // stmt_begin
    return e;
}

static int if_command(OctaveParser *p) {
    const int node = new_node(p, OCTAVE_NODE_If, (int)(p->cursor));
    bool first = true;
    for (;;) {
        if (first ? peek_kw(p, "if") : peek_kw(p, "elseif")) {
            const int clause = new_node(p, OCTAVE_NODE_IfClause, (int)(p->cursor));
            n(p, clause)->tok = take(p);
            if (!add_parsed(p, clause, condition(p, true))) return -1;
            const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
            if (!statement_list(p, body)) return -1;
            finish(p, body);
            add(p, clause, body);
            finish(p, clause);
            add(p, node, clause);
            first = false;
            continue;
        }
        break;
    }
    if (peek_kw(p, "else")) {
        const int clause = new_node(p, OCTAVE_NODE_ElseClause, (int)(p->cursor));
        n(p, clause)->tok = take(p);
        const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
        if (!statement_list(p, body)) return -1;
        finish(p, body);
        add(p, clause, body);
        finish(p, clause);
        add(p, node, clause);
    }
    if (!check_end(p, OCTAVE_END_IF)) return -1;
    finish(p, node);
    return node;
}

static int switch_command(OctaveParser *p) {
    const int node = new_node(p, OCTAVE_NODE_Switch, (int)(p->cursor));
    n(p, node)->tok = take(p);
    if (!add_parsed(p, node, expression(p))) return -1;
    while (peek_sep(p)) take(p);
    while (peek_kw(p, "case")) {
        const int c = new_node(p, OCTAVE_NODE_Case, (int)(p->cursor));
        n(p, c)->tok = take(p);
        if (!add_parsed(p, c, condition(p, true))) return -1;
        const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
        if (!statement_list(p, body)) return -1;
        finish(p, body);
        add(p, c, body);
        finish(p, c);
        add(p, node, c);
    }
    if (peek_kw(p, "otherwise")) {
        const int c = new_node(p, OCTAVE_NODE_Otherwise, (int)(p->cursor));
        n(p, c)->tok = take(p);
        const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
        if (!statement_list(p, body)) return -1;
        finish(p, body);
        add(p, c, body);
        finish(p, c);
        add(p, node, c);
    }
    if (!check_end(p, OCTAVE_END_SWITCH)) return -1;
    finish(p, node);
    return node;
}

static int while_command(OctaveParser *p) {
    const int node = new_node(p, OCTAVE_NODE_While, (int)(p->cursor));
    n(p, node)->tok = take(p);
    if (!add_parsed(p, node, condition(p, false))) return -1;
    const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
    if (!statement_list(p, body)) return -1;
    finish(p, body);
    add(p, node, body);
    if (!check_end(p, OCTAVE_END_WHILE)) return -1;
    p->lexer.feedback.looping--;
    finish(p, node);
    return node;
}

static int do_command(OctaveParser *p) {
    const int node = new_node(p, OCTAVE_NODE_DoUntil, (int)(p->cursor));
    n(p, node)->tok = take(p);
    const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
    if (!statement_list(p, body)) return -1;
    finish(p, body);
    add(p, node, body);
    if (!peek_kw(p, "until")) {
        syntax_error(p);
        return -1;
    }
    take(p);
    if (!add_parsed(p, node, expression(p))) return -1;
    p->lexer.feedback.looping--;
    finish(p, node);
    return node;
}

static int for_command(OctaveParser *p) {
    const int node = new_node(p, OCTAVE_NODE_For, (int)(p->cursor));
    n(p, node)->tok = take(p);
    const bool parfor = sv_eq_cstr(str_view(&p->result->tokens.items[(size_t)(n(p, node)->tok)].text), "parfor");
    bool paren = false;
    int lhs;
    if (peek_op(p, "(")) {
        // FOR '(' assign_lhs '=' expression ')' -- or a parenthesized lhs.
        const int open = take(p);
        const int inner = simple_expr(p, 1);
        if (inner < 0) return -1;
        if (peek_op(p, "=")) {
            paren = true;
            lhs = inner;
        } else {
            if (!peek_op(p, ")")) {
                syntax_error(p);
                return -1;
            }
            take(p);
            lhs = new_node(p, OCTAVE_NODE_Paren, open);
            n(p, lhs)->op = open;
            add(p, lhs, inner);
            finish(p, lhs);
            if (!validate_assign_lhs(p, lhs)) return -1;
        }
    } else {
        // FOR assign_lhs: simple_expr reduces to assign_lhs (and is
        // validated) on whatever lookahead ends it, '=' or not.
        lhs = simple_expr(p, 1);
        if (lhs < 0) return -1;
        if (!validate_assign_lhs(p, lhs)) return -1;
    }
    if (!peek_op(p, "=")) {
        syntax_error(p);
        return -1;
    }
    if (paren && !validate_assign_lhs(p, lhs)) return -1;
    add(p, node, lhs);
    take(p);
    if (!add_parsed(p, node, expression(p))) return -1;
    if (paren) {
        if (parfor && peek(p)->kind == OCTAVE_TOKEN_Comma) {
            take(p);
            const int maxw = expression(p);
            if (maxw < 0) return -1;
            if (!peek_op(p, ")")) {
                syntax_error(p);
                return -1;
            }
            take(p);
            const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
            if (!statement_list(p, body)) return -1;
            finish(p, body);
            add(p, node, body);
            add(p, node, maxw);
        } else {
            if (!peek_op(p, ")")) {
                syntax_error(p);
                return -1;
            }
            take(p);
            const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
            if (!statement_list(p, body)) return -1;
            finish(p, body);
            add(p, node, body);
        }
    } else {
        p->lexer.feedback.at_bos = true;  // stmt_begin
        const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
        if (!statement_list(p, body)) return -1;
        finish(p, body);
        add(p, node, body);
    }
    if (!check_end(p, parfor ? OCTAVE_END_PARFOR : OCTAVE_END_FOR)) return -1;
    p->lexer.feedback.looping--;
    finish(p, node);
    return node;
}

static int try_command(OctaveParser *p) {
    const int node = new_node(p, OCTAVE_NODE_Try, (int)(p->cursor));
    n(p, node)->tok = take(p);
    const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
    if (!statement_list(p, body)) return -1;
    finish(p, body);
    add(p, node, body);
    if (peek_kw(p, "catch")) {
        const int c = new_node(p, OCTAVE_NODE_Catch, (int)(p->cursor));
        n(p, c)->tok = take(p);
        const int catch_line = p->result->tokens.items[(size_t)(n(p, c)->tok)].line;
        const int cbody = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
        if (!statement_list(p, cbody)) return -1;
        finish(p, cbody);
        // `catch err`: an identifier on the catch line is the error variable.
        if (n(p, cbody)->kids.len) {
            const int s0 = n(p, cbody)->kids.items[0];
            if (n(p, s0)->kind == OCTAVE_NODE_ExprStmt && n(p, n(p, s0)->kids.items[0])->kind == OCTAVE_NODE_Identifier &&
                p->result->tokens.items[(size_t)(n(p, s0)->first)].line == catch_line) {
                n(p, c)->name = n(p, s0)->kids.items[0];
                mark_variable(p, str_view(&p->result->tokens.items[(size_t)(n(p, n(p, s0)->kids.items[0])->tok)].text));
                octave_ast_remove_first_child(&p->result->nodes, cbody);
            }
        }
        add(p, c, cbody);
        finish(p, c);
        add(p, node, c);
    }
    if (!check_end(p, OCTAVE_END_TRYCATCH)) return -1;
    finish(p, node);
    return node;
}

// --- functions ---
static int param_list(OctaveParser *p, bool anon) {
    // param_list_beg
    const int open = take(p);
    const int node = new_node(p, OCTAVE_NODE_ParamList, open);
    n(p, node)->op = open;
    p->lexer.feedback.looking_at_parameter_list = true;
    p->lexer.feedback.arguments_is_keyword = false;
    if (p->lexer.feedback.looking_at_function_handle) {
        p->lexer.feedback.looking_at_function_handle--;
        p->lexer.feedback.looking_at_anon_fcn_args = true;
    }
    (void)anon;
    array_push(&p->error_context, 'P');
    if (!peek_op(p, ")")) {
        for (;;) {
            const OctaveLexToken *t = peek(p);
            if (is_op(t, "~")) {
                const int td = new_node(p, OCTAVE_NODE_Tilde, take(p));
                finish(p, td);
                add(p, node, td);
            } else if (t->kind == OCTAVE_TOKEN_Name) {
                const int id = new_node(p, OCTAVE_NODE_Identifier, (int)(p->cursor));
                n(p, id)->tok = take(p);
                finish(p, id);
                if (peek_op(p, "=")) {
                    const int elt = new_node(p, OCTAVE_NODE_DeclElt, n(p, id)->first);
                    n(p, elt)->name = id;
                    take(p);
                    if (!add_parsed(p, elt, expression(p))) return -1;
                    finish(p, elt);
                    add(p, node, elt);
                } else {
                    add(p, node, id);
                }
            } else {
                syntax_error(p);
                return -1;
            }
            if (peek(p)->kind == OCTAVE_TOKEN_Comma) {
                take(p);
                continue;
            }
            break;
        }
        // param_list2 reduces to param_list1 (and is validated) on any
        // lookahead but ',': a duplicate name is reported before the
        // stray token is.
        if (!peek_op(p, ")") && !validate_param_list(p, node, true, (int)(p->cursor))) return -1;
    }
    if (!peek_op(p, ")")) {
        syntax_error(p);
        return -1;
    }
    --p->error_context.len;
    // param_list_end
    take(p);
    p->lexer.feedback.looking_at_parameter_list = false;
    p->lexer.feedback.arguments_is_keyword = true;
    p->lexer.feedback.looking_for_object_index = false;
    finish(p, node);
    if (!validate_param_list(p, node, true, -1)) return -1;
    // An anonymous function's parameters live in its own scope.
    for (size_t i = 0; i < n(p, node)->kids.len; ++i) {
        const int k = n(p, node)->kids.items[i];
        if (anon) break;
        const int id = n(p, k)->kind == OCTAVE_NODE_DeclElt ? n(p, k)->name : k;
        if (n(p, id)->kind == OCTAVE_NODE_Identifier) mark_variable(p, str_view(&p->result->tokens.items[(size_t)(n(p, id)->tok)].text));
    }
    return node;
}
// `at`: the token Octave's lexer stood after (default: the last one taken).
static bool validate_param_list(OctaveParser *p, int node, bool in, int at) {
    if (at < 0) at = last(p);
    strmap_clear(&p->param_names);
    for (size_t i = 0; i < n(p, node)->kids.len; ++i) {
        const int k = n(p, node)->kids.items[i];
        const int id = n(p, k)->kind == OCTAVE_NODE_DeclElt ? n(p, k)->name : k;
        if (n(p, id)->kind == OCTAVE_NODE_Tilde) {
            if (!in) {
                error_after(p, "invalid use of ~ in output list", at);
                return false;
            }
            continue;
        }
        StrView nm = str_view(&p->result->tokens.items[(size_t)(n(p, id)->tok)].text);
        if (octave_reserved_keyword(nm)) {
            error_after(p, format(p, "invalid use of keyword '%s' in parameter list", nm.ptr), at);
            return false;
        }
        if (strmap_has(&p->param_names, nm)) {
            error_after(p, format(p, "'%s' appears more than once in parameter list", nm.ptr), at);
            return false;
        }
        strmap_put(&p->param_names, nm, NULL);
    }
    return true;
}

// fcn_name: identifier | GET '.' identifier | SET '.' identifier
static int fcn_name(OctaveParser *p, int fn) {
    const OctaveLexToken *t = peek(p);
    if (t->kind == OCTAVE_TOKEN_Keyword && (sv_eq_cstr(str_view(&t->text), "get") || sv_eq_cstr(str_view(&t->text), "set"))) {
        const int gs = take(p);
        if (!peek_op(p, ".")) {
            syntax_error(p);
            return -1;
        }
        take(p);
        if (peek(p)->kind != OCTAVE_TOKEN_Name) {
            syntax_error(p);
            return -1;
        }
        const int id = new_node(p, OCTAVE_NODE_Identifier, gs);
        n(p, id)->tok = take(p);
        finish(p, id);
        octave_lex_finish_function_name(&p->lexer.stacks);
        p->lexer.feedback.maybe_classdef_get_set_method = false;
        p->lexer.feedback.arguments_is_keyword = true;
        str_set(&p->name_scratch, str_view(&p->result->tokens.items[(size_t)(gs)].text));
        str_push(&p->name_scratch, '.');
        str_append(&p->name_scratch, str_view(&p->result->tokens.items[(size_t)(n(p, id)->tok)].text));
        if (!name_function(p, fn, str_view(&p->name_scratch), id, false)) return -1;
        return id;
    }
    if (t->kind != OCTAVE_TOKEN_Name) {
        syntax_error(p);
        return -1;
    }
    const int id = new_node(p, OCTAVE_NODE_Identifier, (int)(p->cursor));
    n(p, id)->tok = take(p);
    finish(p, id);
    // After `return_list '='`, fcn_name: identifier is a default
    // reduction -- no lookahead is read, so a following `end` is
    // lexed with the name already in (the function's end keyword).
    // Without a return list the caller has peeked past the name.
    if (!name_function(p, fn, str_view(&p->result->tokens.items[(size_t)(n(p, id)->tok)].text), id, true)) return -1;
    p->lexer.feedback.arguments_is_keyword = true;
    // A name lexed at the beginning of a statement (`for i = 1:n
    // function to integrate`) may have been a command word: its
    // argument is then an SQ_STRING that starts the function's body.
    p->command_argument_ok = p->cursor;
    return id;
}
// make_fcn_name: the duplicate check, then the lexer learns the name is in.
static bool name_function(OctaveParser *p, int fn, StrView name0, int id, bool check) {
    (void)fn;
    if (!octave_scope_name_function(&p->scopes, name0, p->file_base,
                                    p->parsing_local_functions && p->function_depth == 0, check,
                                    p->parsing_subfunctions || p->parsing_local_functions || p->function_depth > 0)) {
        const OctaveLexToken *t = &p->result->tokens.items[(size_t)(n(p, id)->tok)];
        error_at(p, "duplicate subfunction or nested function name", t->line + 1, t->col + 1, -1);
        return false;
    }
    octave_lex_finish_function_name(&p->lexer.stacks);
    p->lexer.feedback.maybe_classdef_get_set_method = false;
    return true;
}

static int function_impl(OctaveParser *p) {
    // push_fcn_symtab (reduced with FUNCTION as the lookahead)
    p->function_depth++;
    const int kw = (int)(p->cursor);
    if (p->lexer.feedback.reading_script_file && p->function_depth > 0) {
        error_after(p, "nested functions not implemented in this context", kw);
        return -1;
    }
    take(p);  // FUNCTION
    octave_scope_open(&p->scopes, true, p->function_depth > 0);
    if (p->lexer.feedback.reading_classdef_file || p->parsing_classdef) p->lexer.feedback.maybe_classdef_get_set_method = true;

    const int node = new_node(p, OCTAVE_NODE_Function, kw);
    n(p, node)->tok = kw;
    const int outs = new_node(p, OCTAVE_NODE_ParamList, -1);
    // return_list '=' fcn_name | fcn_name
    const OctaveLexToken *t = peek(p);
    if (is_op(t, "[")) {
        n(p, outs)->first = n(p, outs)->op = take(p);
        if (!peek_op(p, "]")) {
            for (;;) {
                if (peek(p)->kind != OCTAVE_TOKEN_Name) {
                    syntax_error(p);
                    return -1;
                }
                const int id = new_node(p, OCTAVE_NODE_Identifier, (int)(p->cursor));
                n(p, id)->tok = take(p);
                finish(p, id);
                add(p, outs, id);
                if (peek(p)->kind == OCTAVE_TOKEN_Comma) {
                    take(p);
                    continue;
                }
                break;
            }
        }
        if (!peek_op(p, "]")) {
            syntax_error(p);
            return -1;
        }
        take(p);
        finish(p, outs);
        p->lexer.feedback.looking_at_return_list = false;
        if (!validate_param_list(p, outs, false, -1)) return -1;
        if (!peek_op(p, "=")) {
            syntax_error(p);
            return -1;
        }
        take(p);
    } else if (t->kind == OCTAVE_TOKEN_Name) {
        // identifier: a return list if '=' follows, else the name.
        const int id_tok = (int)(p->cursor);
        if (is_op(peek2(p), "=")) {
            const int id = new_node(p, OCTAVE_NODE_Identifier, id_tok);
            n(p, id)->tok = take(p);
            finish(p, id);
            n(p, outs)->first = id_tok;
            add(p, outs, id);
            finish(p, outs);
            p->lexer.feedback.looking_at_return_list = false;
            if (!validate_param_list(p, outs, false, -1)) return -1;
            take(p);  // '='
        }
    } else if (t->kind != OCTAVE_TOKEN_Keyword ||
               (!sv_eq_cstr(str_view(&t->text), "get") && !sv_eq_cstr(str_view(&t->text), "set"))) {
        syntax_error(p);
        return -1;
    }
    const int name = fcn_name(p, node);
    if (name < 0) return -1;
    n(p, node)->name = name;
    // The output names are variables -- except a trailing varargout,
    // which Octave takes out of the list: `varargout x` stays a command.
    for (size_t k = 0; k < n(p, outs)->kids.len; ++k) {
        const int o = n(p, outs)->kids.items[k];
        if (n(p, o)->kind != OCTAVE_NODE_Identifier) continue;
        StrView nm = str_view(&p->result->tokens.items[(size_t)(n(p, o)->tok)].text);
        if (k + 1 == n(p, outs)->kids.len && sv_eq_cstr(nm, "varargout")) continue;
        mark_variable(p, nm);
    }
    const int ins = peek_op(p, "(") ? param_list(p, false) : new_node(p, OCTAVE_NODE_ParamList, -1);
    if (ins < 0) return -1;
    add(p, node, ins);
    add(p, node, outs);
    // function_body: statement_list | opt_sep arguments_block_list statement_list
    const int body = new_node(p, OCTAVE_NODE_StatementList, (int)(p->cursor));
    while (peek_sep(p)) take(p);
    while (peek_kw(p, "arguments")) {
        if (!add_parsed(p, body, arguments_block(p))) return -1;
        while (peek_sep(p)) take(p);
    }
    if (!statement_list(p, body)) return -1;
    finish(p, body);
    add(p, node, body);
    // function_end: END | END_OF_INPUT
    if (peek(p)->kind == OCTAVE_TOKEN_Eof) {
        if (p->endfunction_found) {
            error_after(p, "inconsistent function endings -- if one function is explicitly ended, so must all the "
                       "others",
                       (int)(p->cursor));
            return -1;
        }
        if (!(p->lexer.feedback.reading_fcn_file || p->lexer.feedback.reading_script_file)) {
            error_after(p, "function body open at end of input", (int)(p->cursor));
            return -1;
        }
        if (p->lexer.feedback.reading_classdef_file) {
            error_after(p, "classdef body open at end of input", (int)(p->cursor));
            return -1;
        }
    } else if (peek_end(p)) {
        p->endfunction_found = true;
        const int e = take(p);
        const OctaveEndType got = octave_end_type(str_view(&p->result->tokens.items[(size_t)(e)].text));
        if (got != OCTAVE_END_FUNCTION && got != OCTAVE_END_SIMPLE) {
            error_at_token_start(p, format(p, "'endfunction' command matched by '%s'", octave_end_type_name(got)), e);
            return -1;
        }
        n(p, node)->explicit_end = true;
    } else {
        syntax_error(p);
        return -1;
    }
    finish(p, node);
    // finish_function
    p->lexer.feedback.defining_fcn--;
    octave_lex_pop_function_name(&p->lexer.stacks);
    p->lexer.feedback.looking_at_return_list = false;
    p->lexer.feedback.looking_at_parameter_list = false;
    octave_scope_close_function(&p->scopes, n(p, node)->explicit_end);
    if (p->lexer.feedback.reading_fcn_file && p->function_depth == 0) p->parsing_subfunctions = true;
    p->function_depth--;
    return node;
}

static int arguments_block(OctaveParser *p) {
    const int node = new_node(p, OCTAVE_NODE_ArgumentsBlock, (int)(p->cursor));
    n(p, node)->tok = take(p);
    p->lexer.feedback.arguments_is_keyword = false;
    while (peek_sep(p)) take(p);
    if (peek_op(p, "(")) {  // args_attr_list
        take(p);
        if (peek(p)->kind != OCTAVE_TOKEN_Name) {
            syntax_error(p);
            return -1;
        }
        take(p);
        if (!peek_op(p, ")")) {
            syntax_error(p);
            return -1;
        }
        take(p);
    }
    for (;;) {
        if (peek(p)->kind != OCTAVE_TOKEN_Name) {
            syntax_error(p);
            return -1;
        }
        const int v = new_node(p, OCTAVE_NODE_ArgValidation, (int)(p->cursor));
        const int id = new_node(p, OCTAVE_NODE_Identifier, (int)(p->cursor));
        n(p, id)->tok = take(p);
        finish(p, id);
        add(p, v, id);
        if (!arg_validation(p, v)) return -1;
        finish(p, v);
        add(p, node, v);
        if (!peek_sep(p)) break;
        while (peek_sep(p)) take(p);
        if (peek_end(p)) break;
    }
    while (peek_sep(p)) take(p);
    if (!check_end(p, OCTAVE_END_ARGUMENTS)) return -1;
    p->lexer.feedback.arguments_is_keyword = true;
    finish(p, node);
    return node;
}
// size_spec class_name validation_fcns ['=' expression]
static bool arg_validation(OctaveParser *p, int v) {
    if (peek_op(p, "(")) {
        const int idx = new_node(p, OCTAVE_NODE_Row, (int)(p->cursor));
        take(p);
        if (!arg_list(p, idx, ")")) return false;
        if (!peek_op(p, ")")) {
            syntax_error(p);
            return false;
        }
        take(p);
        finish(p, idx);
        add(p, v, idx);
    }
    if (peek(p)->kind == OCTAVE_TOKEN_Name) {
        const int id = new_node(p, OCTAVE_NODE_Identifier, (int)(p->cursor));
        n(p, id)->tok = take(p);
        finish(p, id);
        add(p, v, id);
    }
    if (peek_op(p, "{")) {
        const int idx = new_node(p, OCTAVE_NODE_Row, (int)(p->cursor));
        take(p);
        if (!arg_list(p, idx, "}")) return false;
        if (!peek_op(p, "}")) {
            syntax_error(p);
            return false;
        }
        take(p);
        finish(p, idx);
        add(p, v, idx);
    }
    if (peek_op(p, "=")) {
        take(p);
        if (!add_parsed(p, v, expression(p))) return false;
    }
    return true;
}

// --- classdef ---

static int classdef(OctaveParser *p) {
    const int kw = take(p);
    if (!p->lexer.feedback.reading_classdef_file) {
        error_after(p, "classdef must appear inside a file containing only a class definition", kw);
        return -1;
    }
    p->parsing_classdef = true;
    p->lexer.feedback.parsing_classdef_decl = true;
    p->lexer.feedback.classdef_element_names_are_keywords = true;
    const int node = new_node(p, OCTAVE_NODE_Classdef, kw);
    n(p, node)->tok = kw;
    if (!attr_list(p, node)) return -1;
    if (peek(p)->kind != OCTAVE_TOKEN_Name) {
        syntax_error(p);
        return -1;
    }
    const int id = new_node(p, OCTAVE_NODE_Identifier, (int)(p->cursor));
    n(p, id)->tok = take(p);
    finish(p, id);
    n(p, node)->name = id;
    while (peek_sep(p)) take(p);
    // superclass_list
    if (peek_op(p, "<")) {
        take(p);
        for (;;) {
            if (peek(p)->kind != OCTAVE_TOKEN_FqIdent) {
                syntax_error(p);
                return -1;
            }
            const int sc = new_node(p, OCTAVE_NODE_Superclass, (int)(p->cursor));
            n(p, sc)->tok = take(p);
            finish(p, sc);
            add(p, node, sc);
            if (peek_op(p, "&")) {
                take(p);
                continue;
            }
            break;
        }
        while (peek_sep(p)) take(p);
    }
    p->lexer.feedback.parsing_classdef_decl = false;
    p->lexer.feedback.parsing_classdef_superclass = false;
    // class_body
    for (;;) {
        const OctaveLexToken *t = peek(p);
        if (t->kind != OCTAVE_TOKEN_Keyword) break;
        if (sv_eq_cstr(str_view(&t->text), "properties")) {
            if (!add_parsed(p, node, properties_block(p))) return -1;
        } else if (sv_eq_cstr(str_view(&t->text), "methods")) {
            if (!add_parsed(p, node, methods_block(p))) return -1;
        } else if (sv_eq_cstr(str_view(&t->text), "events")) {
            if (!add_parsed(p, node, simple_block(p, OCTAVE_END_EVENTS, false))) return -1;
        } else if (sv_eq_cstr(str_view(&t->text), "enumeration")) {
            if (!add_parsed(p, node, simple_block(p, OCTAVE_END_ENUMERATION, true))) return -1;
        } else {
            break;
        }
        while (peek_sep(p)) take(p);
    }
    p->lexer.feedback.classdef_element_names_are_keywords = false;
    if (!peek_end(p)) {
        syntax_error(p);
        return -1;
    }
    const int e = take(p);
    p->parsing_classdef = false;
    if (p->file_base.len && !sv_eq(str_view(&p->result->tokens.items[(size_t)(n(p, id)->tok)].text), p->file_base)) {
        const OctaveLexToken *t = &p->result->tokens.items[(size_t)(n(p, id)->tok)];
        error_at(p, "invalid classdef definition, the class name must match the filename", t->line + 1, t->col, -1);
        return -1;
    }
    // Octave names the expected end 'endswitch' here (make_classdef).
    const OctaveEndType got = octave_end_type(str_view(&p->result->tokens.items[(size_t)(e)].text));
    if (got != OCTAVE_END_CLASSDEF && got != OCTAVE_END_SIMPLE) {
        error_at_token_start(p, format(p, "'endswitch' command matched by '%s'", octave_end_type_name(got)), e);
        return -1;
    }
    finish(p, node);
    return node;
}
static bool attr_list(OctaveParser *p, int node) {
    if (!peek_op(p, "(")) return true;
    take(p);
    for (;;) {
        const int a = new_node(p, OCTAVE_NODE_Attr, (int)(p->cursor));
        if (peek_op(p, "~") || peek_op(p, "!")) take(p);
        if (peek(p)->kind != OCTAVE_TOKEN_Name) {
            syntax_error(p);
            return false;
        }
        const int id = new_node(p, OCTAVE_NODE_Identifier, (int)(p->cursor));
        n(p, id)->tok = take(p);
        finish(p, id);
        add(p, a, id);
        if (peek_op(p, "=")) {
            take(p);
            if (!add_parsed(p, a, expression(p))) return false;
        }
        finish(p, a);
        add(p, node, a);
        if (peek(p)->kind == OCTAVE_TOKEN_Comma) {
            take(p);
            continue;
        }
        break;
    }
    if (!peek_op(p, ")")) {
        syntax_error(p);
        return false;
    }
    take(p);
    while (peek_sep(p)) take(p);
    return true;
}
static int properties_block(OctaveParser *p) {
    const int node = new_node(p, OCTAVE_NODE_ClassBlock, (int)(p->cursor));
    n(p, node)->tok = take(p);
    p->lexer.feedback.classdef_element_names_are_keywords = false;
    while (peek_sep(p)) take(p);
    if (!attr_list(p, node)) return -1;
    // property_list: class_property (sep class_property)* opt_sep
    while (peek(p)->kind == OCTAVE_TOKEN_Name) {
        const int property = new_node(p, OCTAVE_NODE_Property, (int)(p->cursor));
        const int id = new_node(p, OCTAVE_NODE_Identifier, (int)(p->cursor));
        n(p, id)->tok = take(p);
        finish(p, id);
        add(p, property, id);
        if (!arg_validation(p, property)) return -1;
        finish(p, property);
        add(p, node, property);
        if (!peek_sep(p)) break;
        while (peek_sep(p)) take(p);
    }
    p->lexer.feedback.classdef_element_names_are_keywords = true;
    if (!check_end(p, OCTAVE_END_PROPERTIES)) return -1;
    finish(p, node);
    return node;
}
static int methods_block(OctaveParser *p) {
    const int node = new_node(p, OCTAVE_NODE_ClassBlock, (int)(p->cursor));
    n(p, node)->tok = take(p);
    p->lexer.feedback.classdef_element_names_are_keywords = false;
    while (peek_sep(p)) take(p);
    if (!attr_list(p, node)) return -1;
    for (;;) {
        const OctaveLexToken *t = peek(p);
        if (t->kind == OCTAVE_TOKEN_Keyword && sv_eq_cstr(str_view(&t->text), "function")) {
            if (!add_parsed(p, node, function(p))) return -1;
        } else if (t->kind == OCTAVE_TOKEN_Name || is_op(t, "[")) {
            if (!external_method_decl(p)) return -1;
        } else {
            break;
        }
        while (peek_sep(p)) take(p);
    }
    p->lexer.feedback.classdef_element_names_are_keywords = true;
    if (!check_end(p, OCTAVE_END_METHODS)) return -1;
    finish(p, node);
    return node;
}
// method_decl: [return_list '='] identifier [param_list] -- a signature
// for a method defined in its own file, which Octave accepts only in an
// @-folder, and says so once the declaration has been read.
static bool external_method_decl(OctaveParser *p) {
    if (peek_op(p, "[")) {
        take(p);
        while (peek(p)->kind == OCTAVE_TOKEN_Name || peek(p)->kind == OCTAVE_TOKEN_Comma) take(p);
        if (!peek_op(p, "]")) {
            syntax_error(p);
            return false;
        }
        take(p);
        if (!peek_op(p, "=")) {
            syntax_error(p);
            return false;
        }
        take(p);
    } else if (peek(p)->kind == OCTAVE_TOKEN_Name && is_op(peek2(p), "=")) {
        take(p);
        take(p);
    }
    if (peek(p)->kind != OCTAVE_TOKEN_Name) {
        syntax_error(p);
        return false;
    }
    take(p);
    if (peek_op(p, "(")) {
        // identifier param_list is reduced as soon as ')' is read.
        if (param_list(p, false) < 0) return false;
        error_after(p, "external methods are only allowed in @-folders", last(p));
        return false;
    }
    peek(p);
    error_after(p, "external methods are only allowed in @-folders", (int)(p->cursor));
    return false;
}

static int simple_block(OctaveParser *p, OctaveEndType et, bool enumeration) {
    const int node = new_node(p, OCTAVE_NODE_ClassBlock, (int)(p->cursor));
    n(p, node)->tok = take(p);
    p->lexer.feedback.classdef_element_names_are_keywords = false;
    while (peek_sep(p)) take(p);
    if (!attr_list(p, node)) return -1;
    while (peek(p)->kind == OCTAVE_TOKEN_Name) {
        const int item = new_node(p, OCTAVE_NODE_EnumItem, (int)(p->cursor));
        const int id = new_node(p, OCTAVE_NODE_Identifier, (int)(p->cursor));
        n(p, id)->tok = take(p);
        finish(p, id);
        add(p, item, id);
        if (enumeration) {
            if (!peek_op(p, "(")) {
                syntax_error(p);
                return -1;
            }
            take(p);
            if (!add_parsed(p, item, expression(p))) return -1;
            if (!peek_op(p, ")")) {
                syntax_error(p);
                return -1;
            }
            take(p);
        }
        finish(p, item);
        add(p, node, item);
        while (peek_sep(p)) take(p);
    }
    p->lexer.feedback.classdef_element_names_are_keywords = true;
    if (!check_end(p, et)) return -1;
    finish(p, node);
    return node;
}

// parse_tree_validator: a command-syntax call to a name the same scope assigns.
static void check_commands_vs_variables(OctaveParser *p) {
    const int conflict = octave_scope_command_conflict(&p->scopes, &p->result->nodes, &p->result->tokens);
    if (conflict < 0) return;
    const OctaveLexToken *token = &p->result->tokens.items[(size_t)(conflict)];
    str_set(&p->result->error, str_view(&token->text));
    str_append(&p->result->error, SV_LIT(": invalid use of symbol as both variable and command"));
    p->result->error_line = token->line + 1;
    // Include separator drift in the token's reported starting column.
    p->result->error_col = token->col;
    if (!token->synthetic && token->after_line == token->line + 1 && token->end > token->begin)
        p->result->error_col = token->after_col - 1 - (token->end - token->begin);
    p->result->error_tok = conflict;
}
static int function(OctaveParser *p) {
    if (!enter_depth(p)) return -1;
    int result = function_impl(p);
    --p->depth;
    return result;
}

static int primary(OctaveParser *p) {
    if (!enter_depth(p)) return -1;
    int result = primary_impl(p);
    --p->depth;
    return result;
}

static int power_expr(OctaveParser *p) {
    if (!enter_depth(p)) return -1;
    int result = power_expr_impl(p);
    --p->depth;
    return result;
}

static int oper_expr(OctaveParser *p, int min_prec) {
    if (!enter_depth(p)) return -1;
    int result = oper_expr_impl(p, min_prec);
    --p->depth;
    return result;
}

static int simple_expr(OctaveParser *p, int min_prec) {
    if (!enter_depth(p)) return -1;
    int result = simple_expr_impl(p, min_prec);
    --p->depth;
    return result;
}

static int expression(OctaveParser *p) {
    if (!enter_depth(p)) return -1;
    int result = expression_impl(p);
    --p->depth;
    return result;
}

static int statement(OctaveParser *p) {
    if (!enter_depth(p)) return -1;
    int result = statement_impl(p);
    --p->depth;
    return result;
}

static void push_comment(void *context, OctaveLexComment comment) {
    OctaveComments *comments = context;
    array_push(comments, comment);
}

void octave_parse(StrView source, StrView file_base, OctaveParseResult *result) {
    *result = (OctaveParseResult){.root = -1, .error_tok = -1};
    OctaveParser parser = {0};
    OctaveParser *p = &parser;
    p->result = result;
    p->file_base = file_base;
    p->function_depth = -1;
    p->command_argument_ok = SIZE_MAX;
    octave_scopes_init(&p->scopes);
    strmap_init(&p->param_names, sizeof(bool));
    octave_lexer_init(&p->lexer, source, push_comment, &result->comments);
    if (file(p)) check_commands_vs_variables(p);
    result->function_file = p->lexer.feedback.reading_fcn_file;
    result->classdef_file = p->lexer.feedback.reading_classdef_file;
    octave_lexer_free(&p->lexer);
    octave_scopes_free(&p->scopes);
    strmap_free(&p->param_names);
    array_free(&p->error_context);
    str_free(&p->scratch);
    str_free(&p->name_scratch);
    str_free(&p->anon_error);
}

void octave_parse_result_free(OctaveParseResult *result) {
    octave_tokens_free(&result->tokens);
    array_free(&result->comments);
    octave_ast_free(&result->nodes);
    str_free(&result->error);
}
