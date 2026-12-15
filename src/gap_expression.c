#include "gap_expression.h"

typedef struct GapExpression {
    GapCursor *cursor;
    GapTree *tree;
    int depth, loops, tilde_ok;
    bool tilde_seen;
} GapExpression;

static bool read_stats(GapExpression *expr, int parent);
static int gap_read_expression(GapExpression *expr, char mode, int *statement);

static int read_atom(GapExpression *expr, char mode, int *statement);
static int read_function(GapExpression *expr, bool atomic);
static int read_lambda_single(GapExpression *expr, int id);
static int read_lambda_multi(GapExpression *expr);
static int read_list(GapExpression *expr);
static int read_record(GapExpression *expr);
static int read_paren_or_perm(GapExpression *expr);

typedef enum GapPrecedence {
    GAP_PREC_OR, GAP_PREC_AND, GAP_PREC_RELATION, GAP_PREC_SUM, GAP_PREC_PRODUCT, GAP_PREC_POWER,
} GapPrecedence;

static bool gap_statement_starts(GapTokenKind kind) {
    switch (kind) {
    case GAP_TOKEN_Ident: case GAP_TOKEN_Unbind: case GAP_TOKEN_IsBound: case GAP_TOKEN_TryNextMethod:
    case GAP_TOKEN_Info: case GAP_TOKEN_Assert: case GAP_TOKEN_True: case GAP_TOKEN_False: case GAP_TOKEN_Tilde:
    case GAP_TOKEN_Char: case GAP_TOKEN_String: case GAP_TOKEN_If: case GAP_TOKEN_For: case GAP_TOKEN_While:
    case GAP_TOKEN_Repeat: case GAP_TOKEN_Break: case GAP_TOKEN_Continue: case GAP_TOKEN_Return: case GAP_TOKEN_Atomic:
    case GAP_TOKEN_Quit: case GAP_TOKEN_QQuit: case GAP_TOKEN_Help: case GAP_TOKEN_Semi: case GAP_TOKEN_DualSemi:
        return true;
    default:
        return false;
    }
}

static GapTokenKind kind(const GapExpression *expr) { return gap_cursor_token(expr->cursor)->kind; }

static bool advance(GapExpression *expr) {
    const char *error = gap_cursor_advance(expr->cursor);
    if (!error) return true;
    gap_cursor_error(expr->cursor, sv_from_cstr(error), true);
    return false;
}

static bool enter(GapExpression *expr) {
    if (expr->depth >= GAP_MAX_NESTING) {
        gap_cursor_error(expr->cursor, SV_LIT("nesting too deep"), false);
        return false;
    }
    ++expr->depth;
    return true;
}

static int close_node(GapExpression *expr, int node) {
    return gap_tree_close(expr->tree, node, expr->cursor->current);
}

static int new_node(GapExpression *expr, GapNodeKind kind_value, int operator_token) {
    return gap_tree_add(expr->tree, kind_value, operator_token, expr->cursor->current);
}

static int binary_start(GapExpression *expr, int left) {
    int node = new_node(expr, GAP_NODE_Binary, expr->cursor->current);
    expr->tree->nodes.items[node].first = expr->tree->nodes.items[left].first;
    gap_tree_append(expr->tree, node, left);
    return node;
}

static int unary(GapExpression *expr, GapNodeKind kind_value, int token, int operand) {
    int node = new_node(expr, kind_value, token);
    gap_tree_append(expr->tree, node, operand);
    return close_node(expr, node);
}

static bool is_sign(GapTokenKind token) { return token == GAP_TOKEN_Plus || token == GAP_TOKEN_Minus; }

static int read_power(GapExpression *expr, char mode, int *statement) {
    int sign = -1;
    if (is_sign(kind(expr))) {
        sign = expr->cursor->current;
        if (!advance(expr)) return -1;
        mode = 'r';
        statement = NULL;
    }
    int left = read_atom(expr, mode, statement);
    if (left < 0 || (statement && *statement >= 0)) return left;
    if (kind(expr) == GAP_TOKEN_Caret) {
        int node = binary_start(expr, left);
        if (!advance(expr)) return -1;
        int right_sign = -1;
        if (is_sign(kind(expr))) {
            right_sign = expr->cursor->current;
            if (!advance(expr)) return -1;
        }
        int right = read_atom(expr, 'r', NULL);
        if (right < 0) return -1;
        if (right_sign >= 0) right = unary(expr, GAP_NODE_Unary, right_sign, right);
        gap_tree_append(expr->tree, node, right);
        left = close_node(expr, node);
        if (kind(expr) == GAP_TOKEN_Caret) {
            gap_cursor_error(expr->cursor, SV_LIT("'^' is not associative"), false);
            return -1;
        }
    }
    return sign >= 0 ? unary(expr, GAP_NODE_Unary, sign, left) : left;
}

static bool operator_at(GapPrecedence level, GapTokenKind token) {
    switch (level) {
    case GAP_PREC_OR: return token == GAP_TOKEN_Or;
    case GAP_PREC_AND: return token == GAP_TOKEN_And;
    case GAP_PREC_RELATION:
        return (token >= GAP_TOKEN_Eq && token <= GAP_TOKEN_Ge) || token == GAP_TOKEN_In;
    case GAP_PREC_SUM: return is_sign(token);
    case GAP_PREC_PRODUCT: return token == GAP_TOKEN_Star || token == GAP_TOKEN_Slash || token == GAP_TOKEN_Mod;
    case GAP_PREC_POWER: return false;
    }
    return false;
}

static int read_level(GapExpression *expr, GapPrecedence level, char mode, int *statement);

static int read_binary_level(GapExpression *expr, GapPrecedence level, char mode, int *statement) {
    GapPrecedence tighter = (GapPrecedence)(level + 1);
    int left = read_level(expr, tighter, mode, statement);
    if (left < 0 || (statement && *statement >= 0)) return left;
    while (operator_at(level, kind(expr))) {
        int node = binary_start(expr, left);
        if (!advance(expr)) return -1;
        int right = read_level(expr, tighter, 'r', NULL);
        if (right < 0) return -1;
        gap_tree_append(expr->tree, node, right);
        left = close_node(expr, node);
        if (level == GAP_PREC_RELATION) break;
    }
    return left;
}

static int read_relation(GapExpression *expr, char mode, int *statement) {
    if (kind(expr) != GAP_TOKEN_Not) return read_binary_level(expr, GAP_PREC_RELATION, mode, statement);
    int first = expr->cursor->current;
    do {
        if (!advance(expr)) return -1;
    } while (kind(expr) == GAP_TOKEN_Not);
    int after = expr->cursor->current;
    int value = read_binary_level(expr, GAP_PREC_RELATION, 'r', NULL);
    if (value < 0) return -1;
    for (int token = after; token-- > first;) value = unary(expr, GAP_NODE_Not, token, value);
    return value;
}

static int read_level(GapExpression *expr, GapPrecedence level, char mode, int *statement) {
    if (level == GAP_PREC_POWER) {
        if (!enter(expr)) return -1;
        int node = read_power(expr, mode, statement);
        --expr->depth;
        return node;
    }
    if (level == GAP_PREC_RELATION) return read_relation(expr, mode, statement);
    return read_binary_level(expr, level, mode, statement);
}

static int gap_read_expression(GapExpression *expr, char mode, int *statement) {
    if (!enter(expr)) return -1;
    int node = read_level(expr, GAP_PREC_OR, mode, statement);
    --expr->depth;
    return node;
}

static int fail(GapExpression *expr, const char *message) {
    gap_cursor_error(expr->cursor, sv_from_cstr(message), false);
    return -1;
}

static bool match_named(GapExpression *expr, GapTokenKind expected, const char *name) {
    if (gap_cursor_matches(expr->cursor, expected)) return advance(expr);
    Str message = str_from(sv_from_cstr(name));
    str_append(&message, SV_LIT(" expected"));
    gap_cursor_error(expr->cursor, str_view(&message), false);
    str_free(&message);
    return false;
}

static bool match(GapExpression *expr, GapTokenKind expected) {
    return match_named(expr, expected, gap_token_name(expected));
}

static void add(GapExpression *expr, int node, int child) {
    gap_tree_append(expr->tree, node, child);
}

static int literal(GapExpression *expr, GapNodeKind node_kind) {
    int node = close_node(expr, new_node(expr, node_kind, expr->cursor->current));
    return advance(expr) ? node : -1;
}

static bool append_expr(GapExpression *expr, int parent) {
    int child = gap_read_expression(expr, 'r', NULL);
    if (child < 0) return false;
    add(expr, parent, child);
    return true;
}

static int parenthesized_name(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_Paren, expr->cursor->current);
    if (!advance(expr) || !append_expr(expr, node) || !match(expr, GAP_TOKEN_RParen)) return -1;
    return close_node(expr, node);
}

static int option(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_Option, expr->cursor->current);
    int name;
    if (kind(expr) == GAP_TOKEN_Ident) {
        name = literal(expr, GAP_NODE_Ident);
    } else if (kind(expr) == GAP_TOKEN_LParen) {
        name = parenthesized_name(expr);
    } else {
        return fail(expr, "Identifier expected");
    }
    if (name < 0) return -1;
    add(expr, node, name);
    if (kind(expr) == GAP_TOKEN_Assign && (!advance(expr) || !append_expr(expr, node))) return -1;
    return close_node(expr, node);
}

static GapNodeKind selector_kind(GapTokenKind token) {
    switch (token) {
    case GAP_TOKEN_LBracket: return GAP_NODE_Index;
    case GAP_TOKEN_LBrace: return GAP_NODE_SubList;
    case GAP_TOKEN_BangBracket: return GAP_NODE_PosIndex;
    case GAP_TOKEN_Dot: return GAP_NODE_Field;
    case GAP_TOKEN_BangDot: return GAP_NODE_CompField;
    case GAP_TOKEN_LParen: return GAP_NODE_Call;
    default: return GAP_NODE_File;
    }
}

static bool call_arguments(GapExpression *expr, int node) {
    if (kind(expr) != GAP_TOKEN_RParen && kind(expr) != GAP_TOKEN_Colon) {
        if (!append_expr(expr, node)) return false;
        while (kind(expr) == GAP_TOKEN_Comma) {
            if (!advance(expr) || !append_expr(expr, node)) return false;
        }
    }
    if (kind(expr) == GAP_TOKEN_Colon) {
        if (!advance(expr)) return false;
        if (kind(expr) != GAP_TOKEN_RParen) {
            for (;;) {
                int child = option(expr);
                if (child < 0) return false;
                add(expr, node, child);
                if (kind(expr) != GAP_TOKEN_Comma) break;
                if (!advance(expr)) return false;
            }
        }
    }
    return match(expr, GAP_TOKEN_RParen);
}

static bool select_field(GapExpression *expr, int node) {
    int name;
    switch (kind(expr)) {
    case GAP_TOKEN_Ident: name = literal(expr, GAP_NODE_Ident); break;
    case GAP_TOKEN_Int: name = literal(expr, GAP_NODE_Int); break;
    case GAP_TOKEN_LParen: name = parenthesized_name(expr); break;
    default:
        fail(expr, "Record component name expected");
        return false;
    }
    if (name < 0) return false;
    add(expr, node, name);
    return true;
}

static int read_selector(GapExpression *expr, int object, GapNodeKind node_kind) {
    int node = new_node(expr, node_kind, expr->cursor->current);
    expr->tree->nodes.items[node].first = expr->tree->nodes.items[object].first;
    add(expr, node, object);
    if (!advance(expr)) return -1;
    switch (node_kind) {
    case GAP_NODE_Call:
        if (!call_arguments(expr, node)) return -1;
        break;
    case GAP_NODE_Field:
    case GAP_NODE_CompField:
        if (!select_field(expr, node)) return -1;
        break;
    default:
        if (!append_expr(expr, node)) return -1;
        if (node_kind == GAP_NODE_Index) {
            int count = 1;
            while (kind(expr) == GAP_TOKEN_Comma) {
                if (!advance(expr) || !append_expr(expr, node)) return -1;
                count++;
            }
            if (count > 2) return fail(expr, "'[]' only supports 1 or 2 indices");
        }
        if (!match(expr, node_kind == GAP_NODE_SubList ? GAP_TOKEN_RBrace : GAP_TOKEN_RBracket)) return -1;
        break;
    }
    return close_node(expr, node);
}

static int read_selectors(GapExpression *expr, int object, bool *was_call) {
    *was_call = false;
    if (object < 0) return -1;
    for (;;) {
        GapNodeKind node_kind = selector_kind(kind(expr));
        if (node_kind == GAP_NODE_File) return object;
        if (!enter(expr)) return -1;
        object = read_selector(expr, object, node_kind);
        --expr->depth;
        if (object < 0) return -1;
        *was_call = node_kind == GAP_NODE_Call;
    }
}

static int assignment(GapExpression *expr, int target) {
    int node = new_node(expr, GAP_NODE_Assign, expr->cursor->current);
    expr->tree->nodes.items[node].first = expr->tree->nodes.items[target].first;
    add(expr, node, target);
    if (!advance(expr) || !append_expr(expr, node)) return -1;
    return close_node(expr, node);
}

/* s: statement, x: top-level command, r: expression, i: IsBound operand, u: Unbind operand. */
static int reference(GapExpression *expr, char mode, int *statement) {
    int id = literal(expr, GAP_NODE_Ident);
    if (id < 0) return -1;
    if (kind(expr) == GAP_TOKEN_Arrow) {
        if (mode == 's' || mode == 'i' || mode == 'u') return fail(expr, "Function literal in impossible context");
        return read_lambda_single(expr, id);
    }
    bool was_call;
    int ref = read_selectors(expr, id, &was_call);
    if (ref < 0) return -1;
    if (mode == 's') {
        if (kind(expr) == GAP_TOKEN_Assign && !was_call) return assignment(expr, ref);
        if (was_call) {
            int node = new_node(expr, GAP_NODE_CallStat, expr->tree->nodes.items[ref].first);
            add(expr, node, ref);
            return close_node(expr, node);
        }
        return fail(expr, "found an expression when a statement was expected");
    }
    if (mode == 'x' && kind(expr) == GAP_TOKEN_Assign && !was_call) {
        int node = assignment(expr, ref);
        if (statement) *statement = node;
        return node;
    }
    if (mode == 'i' && was_call) return fail(expr, "Illegal operand for 'IsBound'");
    if (mode == 'u') {
        if (kind(expr) != GAP_TOKEN_RParen) return fail(expr, "'Unbind': argument should be followed by ')'");
        if (was_call) return fail(expr, "Illegal operand for 'Unbind'");
    }
    return ref;
}

static int gap_read_reference(GapExpression *expr, char mode, int *statement) {
    if (!enter(expr)) return -1;
    int node = reference(expr, mode, statement);
    --expr->depth;
    return node;
}

static int is_bound(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_IsBound, expr->cursor->current);
    if (!advance(expr) || !match(expr, GAP_TOKEN_LParen)) return -1;
    if (kind(expr) != GAP_TOKEN_Ident) return fail(expr, "Identifier expected");
    int ref = gap_read_reference(expr, 'i', NULL);
    if (ref < 0) return -1;
    add(expr, node, ref);
    return match(expr, GAP_TOKEN_RParen) ? close_node(expr, node) : -1;
}

static int atomic_function(GapExpression *expr) {
    int first = expr->cursor->current;
    if (!advance(expr)) return -1;
    if (kind(expr) != GAP_TOKEN_Function) return fail(expr, "function expected");
    int node = read_function(expr, true);
    if (node >= 0) expr->tree->nodes.items[node].first = first;
    return node;
}

static int atom(GapExpression *expr, char mode, int *statement) {
    int node;
    switch (kind(expr)) {
    case GAP_TOKEN_Ident: return gap_read_reference(expr, mode == 'x' ? 'x' : 'r', statement);
    case GAP_TOKEN_IsBound: node = is_bound(expr); break;
    case GAP_TOKEN_Function: node = read_function(expr, false); break;
    case GAP_TOKEN_Atomic: node = atomic_function(expr); break;
    case GAP_TOKEN_Int: node = literal(expr, GAP_NODE_Int); break;
    case GAP_TOKEN_Float: node = literal(expr, GAP_NODE_Float); break;
    case GAP_TOKEN_String: node = literal(expr, GAP_NODE_String); break;
    case GAP_TOKEN_Char: node = literal(expr, GAP_NODE_Char); break;
    case GAP_TOKEN_True: node = literal(expr, GAP_NODE_True); break;
    case GAP_TOKEN_False: node = literal(expr, GAP_NODE_False); break;
    case GAP_TOKEN_Tilde:
        if (expr->tilde_ok == 0) return fail(expr, "'~' not allowed here");
        expr->tilde_seen = true;
        node = literal(expr, GAP_NODE_Tilde);
        break;
    case GAP_TOKEN_LBracket: node = read_list(expr); break;
    case GAP_TOKEN_Rec: node = read_record(expr); break;
    case GAP_TOKEN_LBrace: return read_lambda_multi(expr);
    case GAP_TOKEN_LParen: return read_paren_or_perm(expr);
    case GAP_TOKEN_Dot: {
        const char *error = gap_cursor_rescan_float(expr->cursor);
        if (error) {
            gap_cursor_error(expr->cursor, sv_from_cstr(error), true);
            return -1;
        }
        node = literal(expr, GAP_NODE_Float);
        break;
    }
    case GAP_TOKEN_Arrow: case GAP_TOKEN_BangDot: case GAP_TOKEN_BangBracket: case GAP_TOKEN_Help:
    case GAP_TOKEN_For: case GAP_TOKEN_If: case GAP_TOKEN_Repeat: case GAP_TOKEN_While:
        return fail(expr, "literal expected");
    default:
        return fail(expr, "expression expected");
    }
    bool was_call;
    return read_selectors(expr, node, &was_call);
}

static int read_atom(GapExpression *expr, char mode, int *statement) {
    if (!enter(expr)) return -1;
    int node = atom(expr, mode, statement);
    --expr->depth;
    return node;
}

static bool cycle_tail(GapExpression *expr, int cycle) {
    while (kind(expr) == GAP_TOKEN_Comma) {
        if (!advance(expr) || !append_expr(expr, cycle)) return false;
    }
    return match(expr, GAP_TOKEN_RParen);
}

static int read_paren_or_perm(GapExpression *expr) {
    int open = expr->cursor->current;
    if (!advance(expr)) return -1;
    if (kind(expr) == GAP_TOKEN_RParen) {
        int node = new_node(expr, GAP_NODE_IdPerm, open);
        return advance(expr) ? close_node(expr, node) : -1;
    }
    int value = gap_read_expression(expr, 'r', NULL);
    if (value < 0) return -1;
    if (kind(expr) == GAP_TOKEN_Comma) {
        int perm = new_node(expr, GAP_NODE_Perm, open);
        int cycle = new_node(expr, GAP_NODE_Cycle, open);
        add(expr, cycle, value);
        if (!cycle_tail(expr, cycle)) return -1;
        add(expr, perm, close_node(expr, cycle));
        while (kind(expr) == GAP_TOKEN_LParen) {
            cycle = new_node(expr, GAP_NODE_Cycle, expr->cursor->current);
            if (!advance(expr) || !append_expr(expr, cycle) || !cycle_tail(expr, cycle)) return -1;
            add(expr, perm, close_node(expr, cycle));
        }
        return close_node(expr, perm);
    }
    if (!match(expr, GAP_TOKEN_RParen)) return -1;
    int node = new_node(expr, GAP_NODE_Paren, open);
    add(expr, node, value);
    bool was_call;
    return read_selectors(expr, close_node(expr, node), &was_call);
}

static bool enter_literal(GapExpression *expr) {
    bool outermost = expr->tilde_ok == 0;
    if (outermost) expr->tilde_seen = false;
    ++expr->tilde_ok;
    return outermost;
}

static int read_list(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_List, expr->cursor->current);
    if (!advance(expr)) return -1;
    bool outermost = enter_literal(expr);
    int count = 0;
    bool holes = false;
    bool range = false;
    while (kind(expr) != GAP_TOKEN_RBracket) {
        if (kind(expr) == GAP_TOKEN_Comma) {
            add(expr, node, close_node(expr, new_node(expr, GAP_NODE_Hole, expr->cursor->current)));
            holes = true;
        } else if (!append_expr(expr, node)) {
            return -1;
        }
        count++;
        if (kind(expr) == GAP_TOKEN_Comma) {
            if (!advance(expr)) return -1;
            continue;
        }
        if (kind(expr) == GAP_TOKEN_DotDot) {
            if (holes) return fail(expr, "Must have no unbound entries in range");
            if (count > 2) return fail(expr, "Must have at most 2 entries before '..'");
            if (!advance(expr) || !append_expr(expr, node)) return -1;
            range = true;
            if (outermost && expr->tilde_seen) return fail(expr, "Sorry, '~' not allowed in range");
        }
        if (!range && kind(expr) == GAP_TOKEN_DotDotDot) return fail(expr, "Only two dots in a range");
        break;
    }
    if (!match(expr, GAP_TOKEN_RBracket)) return -1;
    --expr->tilde_ok;
    if (range) expr->tree->nodes.items[node].kind = GAP_NODE_Range;
    return close_node(expr, node);
}

static int read_record(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_Rec, expr->cursor->current);
    if (!advance(expr) || !match(expr, GAP_TOKEN_LParen)) return -1;
    enter_literal(expr);
    if (kind(expr) == GAP_TOKEN_Comma && !advance(expr)) return -1;
    while (kind(expr) != GAP_TOKEN_RParen) {
        int entry = new_node(expr, GAP_NODE_RecEntry, expr->cursor->current);
        int name;
        switch (kind(expr)) {
        case GAP_TOKEN_Ident: name = literal(expr, GAP_NODE_Ident); break;
        case GAP_TOKEN_Int: name = literal(expr, GAP_NODE_Int); break;
        case GAP_TOKEN_LParen: name = parenthesized_name(expr); break;
        default: return fail(expr, "Identifier expected");
        }
        if (name < 0) return -1;
        add(expr, entry, name);
        if (!match(expr, GAP_TOKEN_Assign) || !append_expr(expr, entry)) return -1;
        add(expr, node, close_node(expr, entry));
        if (kind(expr) != GAP_TOKEN_Comma) break;
        if (!advance(expr)) return -1;
    }
    if (!match(expr, GAP_TOKEN_RParen)) return -1;
    --expr->tilde_ok;
    return close_node(expr, node);
}

static bool has_name(const GapExpression *expr, int parent, StrView name) {
    if (parent < 0) return false;
    const GapNode *node = &expr->tree->nodes.items[parent];
    for (size_t i = 0; i < node->kids.len; i++) {
        int token = expr->tree->nodes.items[node->kids.items[i]].tok;
        if (sv_eq(str_view(&expr->cursor->tokens.items[token].name), name)) return true;
    }
    return false;
}

static bool read_params(GapExpression *expr, int params, GapTokenKind close, bool atomic) {
    if (kind(expr) == close) return true;
    for (;;) {
        int param = new_node(expr, GAP_NODE_Param, expr->cursor->current);
        GapTokenKind qualifier = kind(expr);
        if (qualifier == GAP_TOKEN_Readonly || qualifier == GAP_TOKEN_Readwrite) {
            if (!atomic) {
                fail(expr, qualifier == GAP_TOKEN_Readonly ? "'readonly' argument of non-atomic function"
                                                          : "'readwrite' argument of non-atomic function");
                return false;
            }
            expr->tree->nodes.items[param].qualifier = expr->cursor->current;
            if (!advance(expr)) return false;
        }
        if (kind(expr) != GAP_TOKEN_Ident) return match(expr, GAP_TOKEN_Ident);
        if (has_name(expr, params, str_view(&gap_cursor_token(expr->cursor)->name))) {
            fail(expr, "Name used for two arguments");
            return false;
        }
        expr->tree->nodes.items[param].tok = expr->cursor->current;
        if (!advance(expr)) return false;
        if (kind(expr) == GAP_TOKEN_DotDotDot) {
            expr->tree->nodes.items[param].variadic = true;
            expr->tree->nodes.items[params].variadic = true;
            if (!advance(expr)) return false;
            add(expr, params, close_node(expr, param));
            if (kind(expr) == GAP_TOKEN_Comma) {
                fail(expr, "Only final argument can be variadic");
                return false;
            }
            break;
        }
        if (kind(expr) == GAP_TOKEN_DotDot) {
            fail(expr, "Three dots required for variadic argument list");
            return false;
        }
        add(expr, params, close_node(expr, param));
        if (kind(expr) != GAP_TOKEN_Comma) break;
        if (!advance(expr)) return false;
    }
    GapNode *list = &expr->tree->nodes.items[params];
    if (list->kids.len == 1 && has_name(expr, params, SV_LIT("arg"))) {
        expr->tree->nodes.items[list->kids.items[0]].variadic = true;
        list->variadic = true;
    }
    return true;
}

static int gap_read_locals(GapExpression *expr, int params) {
    int node = new_node(expr, GAP_NODE_Locals, expr->cursor->current);
    if (!advance(expr)) return -1;
    for (;;) {
        if (kind(expr) != GAP_TOKEN_Ident) return fail(expr, "identifier expected");
        StrView name = str_view(&gap_cursor_token(expr->cursor)->name);
        if (has_name(expr, params, name)) return fail(expr, "Name used for argument and local");
        if (has_name(expr, node, name)) return fail(expr, "Name used for two locals");
        int local = literal(expr, GAP_NODE_Ident);
        if (local < 0) return -1;
        add(expr, node, local);
        if (kind(expr) != GAP_TOKEN_Comma) break;
        if (!advance(expr)) return -1;
    }
    return match(expr, GAP_TOKEN_Semi) ? close_node(expr, node) : -1;
}

static int function_body(GapExpression *expr, bool atomic) {
    int node = new_node(expr, GAP_NODE_Function, expr->cursor->current);
    expr->tree->nodes.items[node].atomic = atomic;
    if (!advance(expr) || !match(expr, GAP_TOKEN_LParen)) return -1;
    int params = new_node(expr, GAP_NODE_Params, expr->cursor->current - 1);
    if (!read_params(expr, params, GAP_TOKEN_RParen, atomic) || !match(expr, GAP_TOKEN_RParen)) return -1;
    add(expr, node, close_node(expr, params));
    if (kind(expr) == GAP_TOKEN_Local) {
        int locals = gap_read_locals(expr, params);
        if (locals < 0) return -1;
        add(expr, node, locals);
    }
    expr->tree->nodes.items[node].split = (int)expr->tree->nodes.items[node].kids.len;
    int saved_loops = expr->loops;
    expr->loops = 0;
    if (!read_stats(expr, node)) return -1;
    expr->loops = saved_loops;
    if (kind(expr) != GAP_TOKEN_End) return fail(expr, "while parsing a function: statement or 'end' expected");
    return advance(expr) ? close_node(expr, node) : -1;
}

static int read_function(GapExpression *expr, bool atomic) {
    if (!enter(expr)) return -1;
    int node = function_body(expr, atomic);
    --expr->depth;
    return node;
}

static int lambda_body(GapExpression *expr, int node) {
    int saved_loops = expr->loops;
    expr->loops = 0;
    if (!append_expr(expr, node)) return -1;
    expr->loops = saved_loops;
    return close_node(expr, node);
}

static int read_lambda_single(GapExpression *expr, int id) {
    int first = expr->tree->nodes.items[id].first;
    int tok = expr->tree->nodes.items[id].tok;
    int node = new_node(expr, GAP_NODE_Lambda, first);
    int params = new_node(expr, GAP_NODE_Params, first);
    int param = new_node(expr, GAP_NODE_Param, tok);
    expr->tree->nodes.items[param].last = tok;
    add(expr, params, param);
    expr->tree->nodes.items[params].last = tok;
    add(expr, node, params);
    return advance(expr) ? lambda_body(expr, node) : -1;
}

static int read_lambda_multi(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_Lambda, expr->cursor->current);
    int params = new_node(expr, GAP_NODE_Params, expr->cursor->current);
    if (!advance(expr) || !read_params(expr, params, GAP_TOKEN_RBrace, false) || !match(expr, GAP_TOKEN_RBrace)) return -1;
    add(expr, node, close_node(expr, params));
    return match(expr, GAP_TOKEN_Arrow) ? lambda_body(expr, node) : -1;
}

static int read_statement(GapExpression *expr);

static int terminated_statement(GapExpression *expr) {
    if (!enter(expr)) return -1;
    int node = read_statement(expr);
    --expr->depth;
    if (node < 0 || expr->tree->nodes.items[node].kind == GAP_NODE_Empty) return node;
    if (!match(expr, GAP_TOKEN_Semi)) return -1;
    expr->tree->nodes.items[node].last = expr->cursor->current - 1;
    return node;
}

static bool read_stats(GapExpression *expr, int parent) {
    while (gap_statement_starts(kind(expr))) {
        int node = terminated_statement(expr);
        if (node < 0) return false;
        add(expr, parent, node);
    }
    return true;
}

static int read_if(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_If, expr->cursor->current);
    if (!advance(expr) || !append_expr(expr, node) || !match(expr, GAP_TOKEN_Then) || !read_stats(expr, node))
        return -1;
    expr->tree->nodes.items[node].split = (int)expr->tree->nodes.items[node].kids.len;
    while (kind(expr) == GAP_TOKEN_Elif) {
        int branch = new_node(expr, GAP_NODE_Elif, expr->cursor->current);
        if (!advance(expr) || !append_expr(expr, branch) || !match(expr, GAP_TOKEN_Then) || !read_stats(expr, branch))
            return -1;
        add(expr, node, close_node(expr, branch));
    }
    if (kind(expr) == GAP_TOKEN_Else) {
        int branch = new_node(expr, GAP_NODE_Else, expr->cursor->current);
        if (!advance(expr) || !read_stats(expr, branch)) return -1;
        add(expr, node, close_node(expr, branch));
    }
    return match_named(expr, GAP_TOKEN_Fi, "while parsing an 'if' statement: statement or 'fi'")
               ? close_node(expr, node) : -1;
}

static bool loop_body(GapExpression *expr, int node) {
    expr->loops++;
    if (!read_stats(expr, node)) return false;
    expr->loops--;
    return true;
}

static int read_for(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_For, expr->cursor->current);
    if (!advance(expr)) return -1;
    if (kind(expr) != GAP_TOKEN_Ident) return fail(expr, "Identifier expected");
    int variable = literal(expr, GAP_NODE_Ident);
    if (variable < 0) return -1;
    add(expr, node, variable);
    if (!match(expr, GAP_TOKEN_In) || !append_expr(expr, node) || !match(expr, GAP_TOKEN_Do)) return -1;
    expr->tree->nodes.items[node].split = (int)expr->tree->nodes.items[node].kids.len;
    if (!loop_body(expr, node) || !match_named(expr, GAP_TOKEN_Od, "while parsing a 'for' loop: statement or 'od'"))
        return -1;
    return close_node(expr, node);
}

static int read_while(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_While, expr->cursor->current);
    if (!advance(expr) || !append_expr(expr, node) || !match(expr, GAP_TOKEN_Do) || !loop_body(expr, node) ||
        !match_named(expr, GAP_TOKEN_Od, "while parsing a 'while' loop: statement or 'od'")) return -1;
    return close_node(expr, node);
}

static int read_repeat(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_Repeat, expr->cursor->current);
    if (!advance(expr) || !loop_body(expr, node) ||
        !match_named(expr, GAP_TOKEN_Until, "while parsing a 'repeat' loop: statement or 'until'") ||
        !append_expr(expr, node)) return -1;
    return close_node(expr, node);
}

static int read_atomic(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_Atomic, expr->cursor->current);
    if (!advance(expr)) return -1;
    for (;;) {
        int item = new_node(expr, GAP_NODE_QualExpr, expr->cursor->current);
        if (kind(expr) == GAP_TOKEN_Readonly || kind(expr) == GAP_TOKEN_Readwrite) {
            expr->tree->nodes.items[item].tok = expr->cursor->current;
            if (!advance(expr)) return -1;
        }
        if (!append_expr(expr, item)) return -1;
        add(expr, node, close_node(expr, item));
        if (kind(expr) != GAP_TOKEN_Comma) break;
        if (!advance(expr)) return -1;
    }
    if (!match(expr, GAP_TOKEN_Do)) return -1;
    expr->tree->nodes.items[node].split = (int)expr->tree->nodes.items[node].kids.len;
    if (!read_stats(expr, node) || !match_named(expr, GAP_TOKEN_Od, "while parsing an atomic block: statement or 'od'"))
        return -1;
    return close_node(expr, node);
}

static int read_unbind(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_Unbind, expr->cursor->current);
    if (!advance(expr) || !match(expr, GAP_TOKEN_LParen)) return -1;
    if (kind(expr) != GAP_TOKEN_Ident) return fail(expr, "Identifier expected");
    int operand = gap_read_reference(expr, 'u', NULL);
    if (operand < 0) return -1;
    add(expr, node, operand);
    if (kind(expr) != GAP_TOKEN_RParen) return fail(expr, "'Unbind': argument should be followed by ')'");
    return advance(expr) ? close_node(expr, node) : -1;
}

static int read_info_or_assert(GapExpression *expr, GapNodeKind node_kind) {
    int node = new_node(expr, node_kind, expr->cursor->current);
    if (!advance(expr) || !match(expr, GAP_TOKEN_LParen) || !append_expr(expr, node) ||
        !match(expr, GAP_TOKEN_Comma) || !append_expr(expr, node)) return -1;
    while (kind(expr) == GAP_TOKEN_Comma) {
        if (!advance(expr) || !append_expr(expr, node)) return -1;
        if (node_kind == GAP_NODE_Assert) break;
    }
    return match(expr, GAP_TOKEN_RParen) ? close_node(expr, node) : -1;
}

static int read_try_next(GapExpression *expr) {
    int node = new_node(expr, GAP_NODE_TryNext, expr->cursor->current);
    if (!advance(expr) || !match(expr, GAP_TOKEN_LParen) || !match(expr, GAP_TOKEN_RParen)) return -1;
    return close_node(expr, node);
}

static bool atomic_is_function(const GapExpression *expr) {
    return gap_scan_function_after(expr->cursor->scanner.text, gap_cursor_token(expr->cursor)->end);
}

static int read_statement(GapExpression *expr) {
    switch (kind(expr)) {
    case GAP_TOKEN_Ident: return gap_read_reference(expr, 's', NULL);
    case GAP_TOKEN_Unbind: return read_unbind(expr);
    case GAP_TOKEN_Info: return read_info_or_assert(expr, GAP_NODE_Info);
    case GAP_TOKEN_Assert: return read_info_or_assert(expr, GAP_NODE_Assert);
    case GAP_TOKEN_TryNextMethod: return read_try_next(expr);
    case GAP_TOKEN_If: return read_if(expr);
    case GAP_TOKEN_For: return read_for(expr);
    case GAP_TOKEN_While: return read_while(expr);
    case GAP_TOKEN_Repeat: return read_repeat(expr);
    case GAP_TOKEN_Atomic: {
        if (!atomic_is_function(expr)) return read_atomic(expr);
        int node = new_node(expr, GAP_NODE_ExprStat, expr->cursor->current);
        return append_expr(expr, node) ? close_node(expr, node) : -1;
    }
    case GAP_TOKEN_Break:
    case GAP_TOKEN_Continue: {
        bool breaking = kind(expr) == GAP_TOKEN_Break;
        if (!expr->loops) return fail(expr, breaking ? "'break' statement not enclosed in a loop"
                                                     : "'continue' statement not enclosed in a loop");
        int node = new_node(expr, breaking ? GAP_NODE_Break : GAP_NODE_Continue, expr->cursor->current);
        return advance(expr) ? close_node(expr, node) : -1;
    }
    case GAP_TOKEN_Return: {
        int node = new_node(expr, GAP_NODE_Return, expr->cursor->current);
        if (!advance(expr)) return -1;
        if (!gap_cursor_matches(expr->cursor, GAP_TOKEN_Semi) && !append_expr(expr, node)) return -1;
        return close_node(expr, node);
    }
    case GAP_TOKEN_Semi: {
        int node = new_node(expr, GAP_NODE_Empty, expr->cursor->current);
        return advance(expr) ? close_node(expr, node) : -1;
    }
    case GAP_TOKEN_Quit: return fail(expr, "'quit;' cannot be used in this context");
    case GAP_TOKEN_QQuit: return fail(expr, "'QUIT;' cannot be used in this context");
    case GAP_TOKEN_Help: return fail(expr, "'?' cannot be used in this context");
    default: return fail(expr, "statement expected");
    }
}

static int read_command(GapExpression *expr, bool first) {
    switch (kind(expr)) {
    case GAP_TOKEN_Help: {
        int node = new_node(expr, GAP_NODE_Help, expr->cursor->current);
        return advance(expr) ? close_node(expr, node) : -1;
    }
    case GAP_TOKEN_Quit:
    case GAP_TOKEN_QQuit: {
        int node = new_node(expr, GAP_NODE_Quit, expr->cursor->current);
        return advance(expr) && match(expr, GAP_TOKEN_Semi) ? close_node(expr, node) : -1;
    }
    case GAP_TOKEN_Local:
        if (first) return gap_read_locals(expr, -1);
        break;
    case GAP_TOKEN_If: case GAP_TOKEN_For: case GAP_TOKEN_While: case GAP_TOKEN_Repeat:
    case GAP_TOKEN_Break: case GAP_TOKEN_Continue: case GAP_TOKEN_Return: case GAP_TOKEN_Unbind:
    case GAP_TOKEN_Info: case GAP_TOKEN_Assert: case GAP_TOKEN_TryNextMethod: case GAP_TOKEN_Semi:
        return terminated_statement(expr);
    case GAP_TOKEN_Atomic:
        if (!atomic_is_function(expr)) return terminated_statement(expr);
        break;
    default:
        break;
    }
    int start = expr->cursor->current;
    int node = -1;
    int value = gap_read_expression(expr, 'x', &node);
    if (value < 0) return -1;
    if (node < 0) {
        node = new_node(expr, GAP_NODE_ExprStat, start);
        add(expr, node, value);
        close_node(expr, node);
        if (expr->tree->nodes.items[value].kind == GAP_NODE_Call &&
            expr->cursor->tokens.items[start].kind == GAP_TOKEN_Ident) {
            expr->tree->nodes.items[node].kind = GAP_NODE_CallStat;
        } else {
            gap_tree_mark_expression(expr->tree, node);
        }
    }
    if (!match(expr, GAP_TOKEN_Semi)) return -1;
    expr->tree->nodes.items[node].last = expr->cursor->current - 1;
    return node;
}

static void read_function_file(GapExpression *expr) {
    if (kind(expr) == GAP_TOKEN_Local) {
        int node = gap_read_locals(expr, -1);
        if (node < 0) return;
        add(expr, 0, node);
    }
    expr->loops = 0;
    if (read_stats(expr, 0) && kind(expr) != GAP_TOKEN_Eof) fail(expr, "<end-of-file> expected");
}

static void read_file(GapExpression *expr) {
    bool first = true;
    while (kind(expr) != GAP_TOKEN_Eof) {
        int start = expr->cursor->current;
        size_t nodes_before = expr->tree->nodes.len;
        int node = -1;
        if (enter(expr)) {
            node = read_command(expr, first);
            --expr->depth;
        }
        if (node >= 0) {
            add(expr, 0, node);
        } else {
            gap_tree_truncate(expr->tree, nodes_before);
            gap_cursor_recover(expr->cursor, start);
        }
        first = false;
    }
}

void gap_parse_read(GapNativeParse *result, StrView input, bool as_function) {
    *result = (GapNativeParse){0};
    gap_cursor_init(&result->cursor, input);
    GapExpression expr = {.cursor = &result->cursor, .tree = &result->tree};
    new_node(&expr, GAP_NODE_File, -1);
    if (!advance(&expr)) {
        /* The first scanner error aborts parsing before entering either file mode. */
        while (kind(&expr) != GAP_TOKEN_Eof) gap_cursor_advance(&result->cursor);
        return;
    }
    if (as_function) read_function_file(&expr);
    else read_file(&expr);
    result->tree.nodes.items[0].first = 0;
    result->tree.nodes.items[0].last = result->cursor.current;
    gap_cursor_finish(&result->cursor);
}

void gap_parse_free(GapNativeParse *result) {
    gap_tree_free(&result->tree);
    gap_cursor_free(&result->cursor);
}

Str gap_parse_check(StrView input, bool as_function) {
    GapNativeParse parse;
    gap_parse_read(&parse, input, as_function);
    Str verdict;
    if (parse.cursor.errors.len) {
        const GapParseError *error = &parse.cursor.errors.items[0];
        verdict = str_printf("%d:%d: %s", error->line + 1, error->col + 1, str_cstr(&error->message));
    } else {
        verdict = str_from(SV_LIT("ok"));
    }
    gap_parse_free(&parse);
    return verdict;
}
