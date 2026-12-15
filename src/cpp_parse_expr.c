#include "cpp_parse_expr.h"

#include "cpp_parse_decl.h"

static CppExprToken at(const CppExprParser *p, size_t i) {
    CppExprToken token;
    p->token_at(p->context, i, &token);
    return token;
}

static CppExprToken current(const CppExprParser *p) { return at(p, *p->index); }

static CppPos previous_end(const CppExprParser *p) { return at(p, *p->index ? *p->index - 1 : 0).end; }

static bool op(CppExprToken token, const char *text) {
    return token.token.kind == CPP_LEX_OP && sv_eq_cstr(token.token.text, text);
}

static CppNodeFields *make_node(const CppExprParser *p, CppNodeKind kind, StrView name, CppNodeFields *const *children,
                                size_t count) {
    return p->make_node(p->context, kind, name, (StrView){0}, children, count);
}

static CppNodeFields *placeholder(const CppExprParser *p) {
    return make_node(p, CPP_NODE_Placeholder, (StrView){0}, NULL, 0);
}

static CppNodeFields *binary_node(const CppExprParser *p, CppExprToken operator_token, bool operator_span,
                                  CppNodeFields *left, CppNodeFields *right) {
    CppNodeFields *children[] = {left, right};
    CppNodeFields *node = make_node(p, CPP_NODE_Binary, operator_token.token.text, children, 2);
    node->start = left->start;
    node->end = right->end;
    if (operator_span) {
        node->name_pos = operator_token.start;
        node->name_end = operator_token.end;
    }
    return node;
}

static bool enter(const CppExprParser *p) {
    if (++*p->depth <= CPP_PARSE_MAX_DEPTH) return true;
    *p->truncated = true;
    --*p->depth;
    return false;
}

static CppNodeFields *unary(const CppExprParser *p);

static CppNodeFields *binary(const CppExprParser *p, int min_precedence) {
    if (!enter(p)) return placeholder(p);
    CppNodeFields *left = unary(p);
    for (;;) {
        const CppExprToken token = current(p);
        if (token.token.kind != CPP_LEX_OP) break;
        const StrView spelling = token.token.text;
        if (*p->no_greater > 0 && (sv_eq_cstr(spelling, ">") || sv_eq_cstr(spelling, ">>") ||
                                   sv_eq_cstr(spelling, ">=") || sv_eq_cstr(spelling, ">>=")))
            break;
        const int precedence = cpp_scan_binary_precedence(spelling);
        if (!precedence || precedence < min_precedence) break;
        ++*p->index;
        if (op(current(p), "...")) {
            ++*p->index;
            CppNodeFields *fold = make_node(p, CPP_NODE_Fold, spelling, &left, 1);
            fold->start = left->start;
            fold->end = previous_end(p);
            left = fold;
        } else {
            CppNodeFields *right = binary(p, precedence + 1);
            left = binary_node(p, token, true, left, right);
        }
    }
    --*p->depth;
    return left;
}

static CppNodeFields *conditional(const CppExprParser *p) {
    CppNodeFields *condition = binary(p, 4);
    if (!op(current(p), "?")) return condition;
    ++*p->index;
    CppNodeFields *yes = op(current(p), ":") ? placeholder(p) : cpp_parse_expression(p);
    if (!cpp_scan_consume(p->index, current(p).token, CPP_LEX_OP, ":")) {
        cpp_parse_error(p, "expected-colon", SV_LIT("Expected ':' in this conditional expression"));
    }
    CppNodeFields *no = cpp_parse_assignment(p);
    CppNodeFields *children[] = {condition, yes, no};
    CppNodeFields *node = make_node(p, CPP_NODE_Conditional, (StrView){0}, children, 3);
    node->start = condition->start;
    node->end = no->end;
    return node;
}

static CppNodeFields *throw_or_yield(const CppExprParser *p, CppExprToken start, bool is_throw) {
    ++*p->index;
    const CppExprToken next = current(p);
    CppNodeFields *child = NULL;
    if (!is_throw || (next.token.kind != CPP_LEX_END && !op(next, ")") && !op(next, ";") && !op(next, ","))) {
        child = cpp_parse_assignment(p);
    }
    CppNodeFields *node = p->make_node(p->context, is_throw ? CPP_NODE_Throw : CPP_NODE_Unary,
                                       is_throw ? (StrView){0} : SV_LIT("co_yield"),
                                       is_throw ? (StrView){0} : SV_LIT("prefix"), &child, child ? 1 : 0);
    node->start = start.start;
    node->end = previous_end(p);
    return node;
}

CppNodeFields *cpp_parse_assignment(const CppExprParser *p) {
    if (!enter(p)) return placeholder(p);
    const CppExprToken start = current(p);
    const bool is_throw = start.token.kind == CPP_LEX_KEYWORD && sv_eq_cstr(start.token.text, "throw");
    const bool is_yield = start.token.kind == CPP_LEX_KEYWORD && sv_eq_cstr(start.token.text, "co_yield");
    CppNodeFields *left;
    if (is_throw || is_yield) {
        left = throw_or_yield(p, start, is_throw);
    } else {
        left = conditional(p);
        const CppExprToken token = current(p);
        if (token.token.kind == CPP_LEX_OP && cpp_scan_assignment_op(token.token.text)) {
            ++*p->index;
            CppNodeFields *right = op(current(p), "{") ? cpp_parse_braced_init(p) : cpp_parse_assignment(p);
            left = binary_node(p, token, true, left, right);
        }
    }
    --*p->depth;
    return left;
}

CppNodeFields *cpp_parse_expression(const CppExprParser *p) {
    CppNodeFields *left = cpp_parse_assignment(p);
    for (;;) {
        const CppExprToken token = current(p);
        if (!op(token, ",")) break;
        ++*p->index;
        CppNodeFields *right = cpp_parse_assignment(p);
        left = binary_node(p, token, false, left, right);
    }
    return left;
}

static bool keyword(CppExprToken token, const char *text) {
    return token.token.kind == CPP_LEX_KEYWORD && sv_eq_cstr(token.token.text, text);
}

static bool eat_op(const CppExprParser *p, const char *text) {
    return cpp_scan_consume(p->index, current(p).token, CPP_LEX_OP, text);
}

static bool prefix_operator(CppExprToken token) {
    if (token.token.kind != CPP_LEX_OP) {
        return keyword(token, "__real__") || keyword(token, "__imag__") || keyword(token, "__extension__") ||
               keyword(token, "co_await");
    }
    const StrView text = token.token.text;
    return sv_eq_cstr(text, "++") || sv_eq_cstr(text, "--") || sv_eq_cstr(text, "+") || sv_eq_cstr(text, "-") ||
           sv_eq_cstr(text, "!") || sv_eq_cstr(text, "~") || sv_eq_cstr(text, "*") || sv_eq_cstr(text, "&") ||
           sv_eq_cstr(text, "...");
}

static CppNodeFields *prefix(const CppExprParser *p, CppExprToken start) {
    ++*p->index;
    const CppExprToken next = current(p);
    const bool omitted = op(start, "...") && (op(next, ")") || next.token.kind == CPP_LEX_END);
    CppNodeFields *child = omitted ? NULL : unary(p);
    CppNodeFields *node = p->make_node(p->context, omitted ? CPP_NODE_Placeholder : CPP_NODE_Unary, start.token.text,
                                       SV_LIT("prefix"), &child, child ? 1 : 0);
    node->start = start.start;
    node->end = child ? child->end : previous_end(p);
    return node;
}

static CppNodeFields *parenthesized_type(const CppExprParser *p, bool allocation) {
    const CppParseSnapshot save = cpp_parse_save(p);
    ++*p->index;
    CppNodeFields *type = cpp_parse_type_id(p->statements, allocation);
    const CppExprToken after = at(p, *p->index + 1);
    const StrView text = after.token.text;
    const bool placement = allocation && (after.token.kind == CPP_LEX_IDENT || sv_eq_cstr(text, "::") ||
                                          sv_eq_cstr(text, "(") || sv_eq_cstr(text, "[") ||
                                          (after.token.kind == CPP_LEX_KEYWORD && cpp_lex_fundamental_type(text)));
    if (type && op(current(p), ")") && !cpp_parse_errors_since(p, save) && !placement) {
        ++*p->index;
        return type;
    }
    cpp_parse_restore(p, save);
    if (type) p->statements->discard(type);
    return NULL;
}

static CppNodeFields *size_operator(const CppExprParser *p, CppExprToken start) {
    ++*p->index;
    eat_op(p, "...");  // sizeof...(pack)
    CppNodeFields *child = NULL;
    if (op(current(p), "(")) child = parenthesized_type(p, false);
    if (!child) child = unary(p);
    CppNodeFields *node = make_node(p, CPP_NODE_SizeOf, start.token.text, &child, 1);
    node->start = start.start;
    node->end = previous_end(p);
    return node;
}

static CppNodeFields *new_expression(const CppExprParser *p);
static CppNodeFields *postfix(const CppExprParser *p);

static CppNodeFields *allocation(const CppExprParser *p, CppExprToken start, bool global, bool is_new) {
    if (global) ++*p->index;
    if (is_new) return new_expression(p);
    ++*p->index;
    const bool array = eat_op(p, "[");
    if (array) eat_op(p, "]");
    CppNodeFields *child = unary(p);
    CppNodeFields *node =
        p->make_node(p->context, CPP_NODE_Delete, (StrView){0}, array ? SV_LIT("[]") : (StrView){0}, &child, 1);
    node->start = start.start;
    node->end = child->end;
    return node;
}

static CppNodeFields *unary(const CppExprParser *p) {
    if (!enter(p)) return placeholder(p);
    const CppExprToken start = current(p);
    CppNodeFields *node = NULL;
    if (prefix_operator(start)) {
        node = prefix(p, start);
    } else if (keyword(start, "sizeof") || keyword(start, "alignof") || keyword(start, "__alignof__")) {
        node = size_operator(p, start);
    } else {
        const bool global = op(start, "::");
        const CppExprToken first = global ? at(p, *p->index + 1) : start;
        const bool is_new = keyword(first, "new");
        if (is_new || keyword(first, "delete")) {
            node = allocation(p, start, global, is_new);
        } else if (op(start, "(") && cpp_scan_cast_ahead(p->scan, p->template_names, *p->index)) {
            CppNodeFields *type = parenthesized_type(p, false);
            if (type) {
                CppNodeFields *operand = unary(p);
                CppNodeFields *children[] = {type, operand};
                node = make_node(p, CPP_NODE_Cast, SV_LIT("c-style"), children, 2);
                node->start = start.start;
                node->end = operand->end;
            }
        }
    }
    if (!node) node = postfix(p);
    --*p->depth;
    return node;
}

static CppNodeFields *initializer_clause(const CppExprParser *p) {
    return op(current(p), "{") ? cpp_parse_braced_init(p) : cpp_parse_assignment(p);
}

static CppNodeFields *designator(const CppExprParser *p) {
    const CppExprToken dot = current(p);
    ++*p->index;
    const CppExprToken name = current(p);
    ++*p->index;
    CppNodeFields *child = NULL;
    if (eat_op(p, "=") || op(current(p), "{")) child = initializer_clause(p);
    CppNodeFields *node = make_node(p, CPP_NODE_Designator, name.token.text, &child, child ? 1 : 0);
    node->start = dot.start;
    node->end = previous_end(p);
    node->name_pos = name.start;
    node->name_end = name.end;
    return node;
}

CppNodeFields *cpp_parse_braced_init(const CppExprParser *p) {
    CppNodeFields *node = make_node(p, CPP_NODE_InitList, (StrView){0}, NULL, 0);
    node->start = current(p).start;
    if (!eat_op(p, "{")) return node;
    if (!enter(p)) {
        node->end = current(p).end;
        return node;
    }
    for (;;) {
        const CppExprToken token = current(p);
        if (token.token.kind == CPP_LEX_END || op(token, "}")) break;
        CppNodeFields *element =
            op(token, ".") && at(p, *p->index + 1).token.kind == CPP_LEX_IDENT ? designator(p) : initializer_clause(p);
        p->insert_child(node, element, false);
        eat_op(p, "...");  // pack expansion
        if (!eat_op(p, ",")) break;
    }
    if (!eat_op(p, "}")) cpp_parse_error(p, "expected-brace", SV_LIT("Expected '}' to close this initializer list"));
    node->end = previous_end(p);
    --*p->depth;
    return node;
}

void cpp_parse_call_arguments(const CppExprParser *p, CppNodeFields *parent) {
    for (;;) {
        const CppExprToken token = current(p);
        if (token.token.kind == CPP_LEX_END || op(token, ")")) break;
        p->insert_child(parent, initializer_clause(p), false);
        eat_op(p, "...");
        if (!eat_op(p, ",")) break;
    }
}

static CppNodeFields *new_expression(const CppExprParser *p) {
    CppNodeFields *node = make_node(p, CPP_NODE_New, (StrView){0}, NULL, 0);
    node->start = current(p).start;
    ++*p->index;
    if (op(current(p), "(")) {
        CppNodeFields *type = parenthesized_type(p, true);
        if (type) {
            p->insert_child(node, type, false);
            node->end = previous_end(p);
            return node;
        }
        ++*p->index;
        cpp_parse_call_arguments(p, node);
        eat_op(p, ")");
    }
    CppNodeFields *type = cpp_parse_type_id(p->statements, true);
    if (type) p->insert_child(node, type, true);
    while (op(current(p), "[")) *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
    if (eat_op(p, "(")) {
        cpp_parse_call_arguments(p, node);
        eat_op(p, ")");
    } else if (op(current(p), "{")) {
        p->insert_child(node, cpp_parse_braced_init(p), false);
    }
    node->end = previous_end(p);
    return node;
}

static CppNodeFields *call(const CppExprParser *p, CppNodeFields *callee, bool braced) {
    CppNodeFields *node = make_node(p, CPP_NODE_Call, p->name(callee), &callee, 1);
    node->start = callee->start;
    node->name_pos = callee->name_pos;
    node->name_end = callee->name_end;
    if (braced) {
        p->move_children(node, cpp_parse_braced_init(p));
    } else {
        ++*p->index;
        cpp_parse_call_arguments(p, node);
        if (!eat_op(p, ")")) cpp_parse_error(p, "expected-paren", SV_LIT("Expected ')' to close this call"));
    }
    node->end = previous_end(p);
    return node;
}

static CppNodeFields *subscript(const CppExprParser *p, CppNodeFields *base) {
    CppNodeFields *node = make_node(p, CPP_NODE_Subscript, (StrView){0}, &base, 1);
    node->start = base->start;
    ++*p->index;
    for (;;) {
        const CppExprToken token = current(p);
        if (token.token.kind == CPP_LEX_END || op(token, "]")) break;
        p->insert_child(node, cpp_parse_assignment(p), false);
        if (!eat_op(p, ",")) break;
    }
    if (!eat_op(p, "]")) cpp_parse_error(p, "expected-bracket", SV_LIT("Expected ']' to close this subscript"));
    node->end = previous_end(p);
    return node;
}

static CppNodeFields *member(const CppExprParser *p, CppExprToken operator_token, CppNodeFields *base) {
    ++*p->index;
    cpp_scan_consume(p->index, current(p).token, CPP_LEX_KEYWORD, "template");
    const bool destructor = eat_op(p, "~");
    CppExprToken name_token = current(p);
    Str spelling = {0};
    if (keyword(name_token, "operator")) {
        spelling = cpp_parse_operator_name(p);
        name_token = at(p, *p->index ? *p->index - 1 : 0);
    } else if (name_token.token.kind == CPP_LEX_IDENT) {
        if (destructor) str_push(&spelling, '~');
        str_append(&spelling, name_token.token.text);
        ++*p->index;
        if (op(current(p), "<")) {
            bool leftover;
            const size_t end = cpp_scan_template_arguments(p->scan, p->template_names, *p->index, &leftover);
            if (end) {
                *p->index = leftover ? end - 1 : end;
                if (leftover) p->eat_template_close(p->context);
            }
        }
    } else {
        name_token.start = (CppPos){0};
        name_token.end = (CppPos){0};
    }
    CppNodeFields *node =
        p->make_node(p->context, CPP_NODE_Member, str_view(&spelling), operator_token.token.text, &base, 1);
    str_free(&spelling);
    node->start = base->start;
    node->name_pos = name_token.start;
    node->name_end = name_token.end;
    node->end = previous_end(p);
    return node;
}

static CppNodeFields *primary(const CppExprParser *p);

static CppNodeFields *postfix(const CppExprParser *p) {
    const size_t start = *p->index;
    CppNodeFields *expr = primary(p);
    for (;;) {
        const CppExprToken token = current(p);
        if (op(token, "(")) {
            expr = call(p, expr, false);
        } else if (op(token, "[")) {
            expr = subscript(p, expr);
        } else if (op(token, ".") || op(token, "->")) {
            expr = member(p, token, expr);
        } else if (op(token, "++") || op(token, "--")) {
            CppNodeFields *node =
                p->make_node(p->context, CPP_NODE_Unary, token.token.text, SV_LIT("postfix"), &expr, 1);
            node->start = expr->start;
            node->end = token.end;
            ++*p->index;
            expr = node;
        } else if (op(token, "{") && (expr->kind == CPP_NODE_Id || expr->kind == CPP_NODE_TypeExpr) &&
                   start != *p->statement_start) {
            // A braced functional cast can follow a name. At statement start the brace opens a block.
            expr = call(p, expr, true);
        } else if (token.token.kind == CPP_LEX_STRING && expr->kind == CPP_NODE_Literal) {
            p->append_name(expr, token.token.text);
            expr->end = token.end;
            ++*p->index;
        } else {
            return expr;
        }
    }
}

static const char *literal_kind(CppExprToken token) {
    if (token.token.kind == CPP_LEX_NUMBER) return "number";
    if (token.token.kind == CPP_LEX_STRING) return "string";
    if (token.token.kind == CPP_LEX_CHAR) return "char";
    if (keyword(token, "nullptr")) return "nullptr";
    if (keyword(token, "true") || keyword(token, "false")) return "bool";
    return NULL;
}

static CppNodeFields *named_cast(const CppExprParser *p, CppExprToken start) {
    CppNodeFields *node = make_node(p, CPP_NODE_Cast, start.token.text, NULL, 0);
    ++*p->index;
    if (eat_op(p, "<")) {
        ++*p->no_greater;
        p->insert_child(node, cpp_parse_type_id(p->statements, false), false);
        --*p->no_greater;
        if (!p->eat_template_close(p->context))
            cpp_parse_error(p, "expected-angle", SV_LIT("Expected '>' after this cast's type"));
    }
    if (eat_op(p, "(")) {
        p->insert_child(node, cpp_parse_expression(p), false);
        if (!eat_op(p, ")")) cpp_parse_error(p, "expected-paren", SV_LIT("Expected ')' to close this cast"));
    }
    return node;
}

static CppNodeFields *type_query(const CppExprParser *p, CppExprToken start) {
    CppNodeFields *child = NULL;
    ++*p->index;
    if (op(current(p), "(")) {
        child = parenthesized_type(p, false);
        if (!child) {
            ++*p->index;
            child = cpp_parse_expression(p);
            eat_op(p, ")");
        }
    }
    return make_node(p, CPP_NODE_SizeOf, start.token.text, &child, child ? 1 : 0);
}

static CppNodeFields *grouped(const CppExprParser *p) {
    ++*p->index;
    const int saved = *p->no_greater;
    *p->no_greater = 0;
    const bool fold = eat_op(p, "...");
    StrView name = {0};
    const CppExprToken first = current(p);
    if (fold && first.token.kind == CPP_LEX_OP) {
        name = first.token.text;
        ++*p->index;
    }
    CppNodeFields *child = !fold && op(current(p), ")") ? placeholder(p) : cpp_parse_expression(p);
    *p->no_greater = saved;
    if (!eat_op(p, ")")) {
        cpp_parse_error(p, "expected-paren",
                        fold ? SV_LIT("Expected ')' to close this fold expression")
                             : SV_LIT("Expected ')' to close this expression"));
    }
    return make_node(p, fold ? CPP_NODE_Fold : CPP_NODE_Paren, name, &child, 1);
}

static CppNodeFields *primary_node(const CppExprParser *p, CppExprToken start) {
    const char *kind = literal_kind(start);
    if (kind) {
        ++*p->index;
        return p->make_node(p->context, CPP_NODE_Literal, start.token.text, sv_from_cstr(kind), NULL, 0);
    }
    if (keyword(start, "this")) {
        ++*p->index;
        return make_node(p, CPP_NODE_This, (StrView){0}, NULL, 0);
    }
    if (keyword(start, "static_cast") || keyword(start, "dynamic_cast") || keyword(start, "const_cast") ||
        keyword(start, "reinterpret_cast")) {
        return named_cast(p, start);
    }
    if (keyword(start, "typeid") || keyword(start, "noexcept")) return type_query(p, start);
    if (keyword(start, "decltype") || keyword(start, "__typeof__") || keyword(start, "__decltype")) {
        ++*p->index;
        if (op(current(p), "(")) *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
        return make_node(p, CPP_NODE_SizeOf, SV_LIT("decltype"), NULL, 0);
    }
    if (keyword(start, "requires")) {
        cpp_parse_requires(p, true);
        return make_node(p, CPP_NODE_SizeOf, SV_LIT("requires"), NULL, 0);
    }
    if (op(start, "(")) return grouped(p);
    if (keyword(start, "operator")) {
        Str spelling = cpp_parse_operator_name(p);
        CppNodeFields *node = p->make_node(p->context, CPP_NODE_Id, str_view(&spelling), str_view(&spelling), NULL, 0);
        str_free(&spelling);
        node->name_pos = start.start;
        node->name_end = previous_end(p);
        return node;
    }
    if (start.token.kind == CPP_LEX_IDENT || op(start, "::") || op(start, "~") || keyword(start, "typename")) {
        if (cpp_scan_qualified_name(p->scan, p->template_names, *p->index) > *p->index) {
            CppParsedName name;
            cpp_parse_qualified_name(p, &name);
            CppNodeFields *node =
                p->make_node(p->context, CPP_NODE_Id, str_view(&name.last), str_view(&name.spelled), NULL, 0);
            node->name_pos = name.name_pos;
            node->name_end = name.name_end;
            p->statements->type_details(node, (StrView){0}, (StrView){0}, &name.args);
            cpp_parsed_name_free(&name);
            return node;
        }
    }
    if (start.token.kind == CPP_LEX_KEYWORD && cpp_lex_fundamental_type(start.token.text)) {
        ++*p->index;
        return make_node(p, CPP_NODE_TypeExpr, start.token.text, NULL, 0);
    }
    return NULL;
}

static CppNodeFields *primary(const CppExprParser *p) {
    if (!enter(p)) return placeholder(p);
    const CppExprToken start = current(p);
    CppNodeFields *node;
    if (op(start, "[") && cpp_scan_lambda_ahead(p->scan, *p->index)) {
        node = cpp_parse_lambda(p->statements);
    } else if (op(start, "{")) {
        node = cpp_parse_braced_init(p);
    } else {
        node = primary_node(p, start);
        const CppPos end = node ? previous_end(p) : start.end;
        if (!node) node = placeholder(p);
        node->start = start.start;
        node->end = end;
    }
    --*p->depth;
    return node;
}

Str cpp_parse_operator_name(const CppExprParser *p) {
    Str spelled = str_from(SV_LIT("operator"));
    ++*p->index;
    CppExprToken token = current(p);
    if (token.token.kind == CPP_LEX_STRING && sv_starts_with(token.token.text, SV_LIT("\"\""))) {
        str_append(&spelled, token.token.text);
        ++*p->index;
        token = current(p);
        if (token.token.kind == CPP_LEX_IDENT) {
            str_append(&spelled, token.token.text);
            ++*p->index;
        }
    } else if (keyword(token, "new") || keyword(token, "delete")) {
        str_push(&spelled, ' ');
        str_append(&spelled, token.token.text);
        ++*p->index;
        if (eat_op(p, "[")) {
            eat_op(p, "]");
            str_append_cstr(&spelled, "[]");
        }
    } else if (token.token.kind == CPP_LEX_OP) {
        const StrView next = at(p, *p->index + 1).token.text;
        if (op(token, "(") && sv_eq_cstr(next, ")")) {
            *p->index += 2;
            str_append_cstr(&spelled, "()");
        } else if (op(token, "[") && sv_eq_cstr(next, "]")) {
            *p->index += 2;
            str_append_cstr(&spelled, "[]");
        } else {
            str_append(&spelled, token.token.text);
            ++*p->index;
        }
    } else {
        // The conversion type ends before the function declarator.
        const size_t start = *p->index;
        CppSpecifierFlags flags;
        CppNodeFields *type, *embedded;
        cpp_parse_specifiers(p->statements, true, &flags, &type, &embedded, NULL, NULL);
        if (type) p->statements->discard(type);
        if (embedded) p->statements->discard(embedded);
        for (;;) {
            token = current(p);
            if (!op(token, "*") && !op(token, "&") && !op(token, "&&") && !keyword(token, "const") &&
                !keyword(token, "volatile"))
                break;
            ++*p->index;
        }
        Str type_text = cpp_scan_spell(p->scan, start, *p->index);
        str_push(&spelled, ' ');
        str_append(&spelled, str_view(&type_text));
        str_free(&type_text);
    }
    return spelled;
}

static void append_template_argument(const CppExprParser *p, StrList *args, size_t from, size_t to) {
    Str text = cpp_scan_spell(p->scan, from, to);
    strlist_push(args, str_view(&text));
    str_free(&text);
}

static void parse_template_arguments(const CppExprParser *p, StrList *args) {
    bool leftover;
    const size_t close = cpp_scan_template_arguments(p->scan, p->template_names, *p->index, &leftover);
    if (!close) return;
    size_t from = *p->index + 1;
    int nest = 0, angle = 1;
    for (size_t i = from; i + 1 < close; i++) {
        const CppExprToken token = at(p, i);
        if (op(token, "(") || op(token, "[") || op(token, "{")) nest++;
        if (op(token, ")") || op(token, "]") || op(token, "}")) nest--;
        if (nest) continue;
        if (op(token, "<")) angle++;
        if (op(token, ">") || op(token, ">>")) angle--;
        if (angle == 1 && op(token, ",")) {
            append_template_argument(p, args, from, i);
            from = i + 1;
        }
    }
    if (from < close - 1) append_template_argument(p, args, from, close - 1);
    *p->index = leftover ? close - 1 : close;
    if (leftover) p->eat_template_close(p->context);
}

void cpp_parse_qualified_name(const CppExprParser *p, CppParsedName *name) {
    const size_t start = *p->index;
    *name = (CppParsedName){.start = current(p).start};
    if (cpp_scan_qualified_name(p->scan, p->template_names, start) == start) return;
    eat_op(p, "::");
    for (;;) {
        const CppExprToken first = current(p);
        if (keyword(first, "typename") || keyword(first, "template")) {
            ++*p->index;
            continue;
        }
        const bool destructor = eat_op(p, "~");
        const CppExprToken component = current(p);
        if (component.token.kind != CPP_LEX_IDENT) break;
        str_clear(&name->last);
        if (destructor) str_push(&name->last, '~');
        str_append(&name->last, component.token.text);
        name->name_pos = component.start;
        name->name_end = component.end;
        ++*p->index;
        if (op(current(p), "<")) parse_template_arguments(p, &name->args);
        if (!op(current(p), "::")) break;
        const CppExprToken next = at(p, *p->index + 1);
        if (keyword(next, "operator")) {
            ++*p->index;
            str_free(&name->last);
            name->last = cpp_parse_operator_name(p);
            const CppExprToken final = at(p, *p->index ? *p->index - 1 : 0);
            name->name_pos = final.start;
            name->name_end = final.end;
            break;
        }
        if (next.token.kind != CPP_LEX_IDENT && !sv_eq_cstr(next.token.text, "~") &&
            !sv_eq_cstr(next.token.text, "template"))
            break;
        ++*p->index;
    }
    name->spelled = cpp_scan_spell(p->scan, start, *p->index);
    for (size_t i = name->spelled.len; i > 1; i--) {
        if (name->spelled.ptr[i - 1] == ':' && name->spelled.ptr[i - 2] == ':') {
            name->qualifier = str_from(sv_make(name->spelled.ptr, i));
            break;
        }
    }
    name->valid = name->last.len != 0;
}

void cpp_parsed_name_free(CppParsedName *name) {
    str_free(&name->spelled);
    str_free(&name->last);
    str_free(&name->qualifier);
    strlist_free(&name->args);
}

void cpp_parse_requires(const CppExprParser *p, bool expression_context) {
    if (!cpp_scan_consume(p->index, current(p).token, CPP_LEX_KEYWORD, "requires")) return;
    for (;;) {
        eat_op(p, "!");
        const CppExprToken token = current(p);
        if (op(token, "(")) {
            *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
            // For a requires-clause the brace belongs to the enclosing declaration.
            if (expression_context && op(current(p), "{")) {
                *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
            }
        } else if (keyword(token, "requires")) {
            ++*p->index;
            if (op(current(p), "(")) *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
            if (op(current(p), "{")) *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
        } else if (op(token, "{")) {
            *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
        } else {
            const size_t after = cpp_scan_qualified_name(p->scan, p->template_names, *p->index);
            if (after == *p->index) return;
            *p->index = after;
        }
        if (!eat_op(p, "&&") && !eat_op(p, "||")) return;
    }
}

CppParseSnapshot cpp_parse_save(const CppExprParser *p) {
    const CppParseDiagnostics *errors = p->diagnostics;
    return (CppParseSnapshot){*p->index, errors->size(p->context), errors->last_error_line, errors->error_count};
}

bool cpp_parse_errors_since(const CppExprParser *p, CppParseSnapshot snapshot) {
    return p->diagnostics->size(p->context) > snapshot.error_size;
}

void cpp_parse_restore(const CppExprParser *p, CppParseSnapshot snapshot) {
    CppParseDiagnostics *errors = p->diagnostics;
    *p->index = snapshot.index;
    if (cpp_parse_errors_since(p, snapshot)) errors->shrink(p->context, snapshot.error_size);
    errors->last_error_line = snapshot.last_error_line;
    errors->error_count = snapshot.error_count;
}

void cpp_parse_error(const CppExprParser *p, const char *code, StrView message) {
    CppParseDiagnostics *errors = p->diagnostics;
    if (!errors->append || errors->error_count >= CPP_PARSE_MAX_ERRORS) return;
    CppExprToken token = current(p);
    if (token.start.line == errors->last_error_line) return;
    errors->last_error_line = token.start.line;
    errors->error_count++;
    if (token.end.line != token.start.line) token.end = token.start;
    errors->append(p->context, &token.start, &token.end, code, message);
}
