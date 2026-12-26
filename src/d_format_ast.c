// dfmt's AST facts from tree-sitter-d's tree: see d_format_ast.h. Each
// case below names the libdparse node dfmt's FormatVisitor reads
// (dfmt/ast_info.d, Boost Software License 1.0, Copyright Brian Schott).
#include "d_format_ast.h"

#include <stdlib.h>
#include <string.h>

#include <tree_sitter/api.h>

const TSLanguage *tree_sitter_d(void);

typedef struct Walk {
    const char *src;
    DAstInfo *info;
} Walk;

static bool is(TSNode n, const char *type) { return !ts_node_is_null(n) && strcmp(ts_node_type(n), type) == 0; }

static size_t start_of(TSNode n) { return ts_node_start_byte(n); }

// The offset of a node's last byte: its closing brace or bracket.
static size_t last_byte(TSNode n) { return ts_node_end_byte(n) - 1; }

static TSNode child_token(TSNode n, const char *type) {
    const uint32_t count = ts_node_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        if (is(c, type)) return c;
    }
    return (TSNode){0};
}

static TSNode last_child_token(TSNode n, const char *type) {
    TSNode found = {0};
    const uint32_t count = ts_node_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        if (is(c, type)) found = c;
    }
    return found;
}

static void add(DSizeList *list, size_t at) { array_push(list, at); }

static void add_brace_info(DBraceIndentList *list, size_t start, size_t end) {
    DBraceIndentInfo info = {.start = start, .end = end};
    array_push(list, info);
}

// A function literal's or empty `{}` initializer's braces (libdparse's
// FunctionLiteralExpression with a SpecifiedFunctionBody).
static void add_fun_lit(Walk *w, TSNode block) {
    const size_t open = start_of(block), close = last_byte(block);
    add(&w->info->fun_lit_start, open);
    add(&w->info->fun_lit_end, close);
    add_brace_info(&w->info->indent_info, open, close);
    add(&w->info->double_newline, close);
}

// tree-sitter-d reads a statement `T* p;` or `T** p = e;` as a product;
// libdparse, like the D spec, reads a declaration there (isDeclaration
// comes first). The product's `mul_expression` when `stmt` is one.
static TSNode product_declaration(TSNode e, bool array_type);

static TSNode declaration_product(TSNode stmt) {
    if (!is(stmt, "expression_statement") || ts_node_named_child_count(stmt) != 1) return (TSNode){0};
    TSNode list = ts_node_named_child(stmt, 0);
    if (!is(list, "expression_list") || ts_node_named_child_count(list) != 1) return (TSNode){0};
    return product_declaration(ts_node_named_child(list, 0), false);
}

// `T* x`, `T** x = e` (or, with `array_type`, a type `T*[4]`) read as a
// product: its mul_expression.
static TSNode product_declaration(TSNode e, bool array_type) {
    if (is(e, "assignment_expression")) {
        TSNode op = ts_node_child(e, 1);
        if (!is(op, "=")) return (TSNode){0};
        e = ts_node_child(e, 0);
    }
    if (is(e, "binary_expression") && ts_node_named_child_count(e) == 1) e = ts_node_named_child(e, 0);
    if (!is(e, "mul_expression") || ts_node_child_count(e) != 3 || !is(ts_node_child(e, 1), "*")) return (TSNode){0};
    TSNode left = ts_node_child(e, 0), right = ts_node_child(e, 2);
    if (!is(left, "identifier") && !is(left, "template_instance") && !is(left, "property_expression") &&
        !is(left, "type") && !is(left, "typeof_expression"))
        return (TSNode){0};
    while (is(right, "unary_expression") && is(ts_node_child(right, 0), "*")) right = ts_node_child(right, 1);
    if (!is(right, array_type ? "array_literal" : "identifier")) return (TSNode){0};
    return e;
}

static void mark_product_stars(Walk *w, TSNode mul) {
    add(&w->info->space_after, start_of(ts_node_child(mul, 1)));
    for (TSNode r = ts_node_child(mul, 2); is(r, "unary_expression") && is(ts_node_child(r, 0), "*");
         r = ts_node_child(r, 1))
        add(&w->info->space_after, start_of(ts_node_child(r, 0)));
}

static void visit_declaration_product(Walk *w, TSNode stmt) {
    TSNode mul = declaration_product(stmt);
    if (!ts_node_is_null(mul)) mark_product_stars(w, mul);
}

// An if condition `(T* x = e)` (libdparse's IfCondition with a type) and a
// template argument `C*[4]` (libdparse tries a type first).
static void visit_product_holder(Walk *w, TSNode n, bool array_type) {
    if (ts_node_named_child_count(n) != 1) return;
    TSNode mul = product_declaration(ts_node_named_child(n, 0), array_type);
    if (!ts_node_is_null(mul)) mark_product_stars(w, mul);
}

// A statement branch libdparse's isDeclaration takes for a declaration.
static bool declaration_branch(TSNode n) {
    if (is(n, "scope_statement") && ts_node_named_child_count(n) == 1) n = ts_node_named_child(n, 0);
    return !ts_node_is_null(declaration_product(n));
}

// Whether an array literal or `{...}` sits where libdparse parses a
// NonVoidInitializer: a declarator's or auto declaration's initializer, an
// element of an array initializer, a member of a struct initializer.
static bool in_initializer(TSNode n);

static bool array_is_initializer(TSNode arr) {
    if (!in_initializer(arr)) return false;
    // libdparse's issue-156 check: `[[...]: v]` is an associative array.
    const uint32_t count = ts_node_named_child_count(arr);
    if (count > 0) {
        TSNode first = ts_node_named_child(arr, 0);
        const char *field = ts_node_field_name_for_named_child(arr, 0);
        if (field && strcmp(field, "key") == 0) {
            TSNode inner = is(first, "expression") && ts_node_named_child_count(first) == 1
                               ? ts_node_named_child(first, 0)
                               : first;
            if (is(inner, "array_literal")) return false;
        }
    }
    return true;
}

static bool in_initializer(TSNode n) {
    TSNode parent = ts_node_parent(n);
    if (ts_node_is_null(parent)) return false;
    if (is(parent, "declarator") || is(parent, "manifest_declarator") || is(parent, "member_initializer"))
        return true;
    if (is(parent, "assignment_expression") && ts_node_eq(ts_node_child(parent, 2), n)) {
        TSNode list = ts_node_parent(parent);
        return !ts_node_is_null(list) && !ts_node_is_null(declaration_product(ts_node_parent(list)));
    }
    if (is(parent, "auto_declaration")) {
        TSNode value = ts_node_child_by_field_name(parent, "value", 5);
        return !ts_node_is_null(value) && ts_node_eq(value, n);
    }
    if (is(parent, "array_literal")) {
        // An element value (not a key) of an array initializer.
        const uint32_t count = ts_node_named_child_count(parent);
        for (uint32_t i = 0; i < count; ++i) {
            TSNode c = ts_node_named_child(parent, i);
            if (!ts_node_eq(c, n)) continue;
            const char *field = ts_node_field_name_for_named_child(parent, i);
            if (field && strcmp(field, "key") == 0) return false;
            return array_is_initializer(parent);
        }
    }
    return false;
}

static void visit_array_literal(Walk *w, TSNode n) {
    const size_t open = start_of(n);
    add(&w->info->array_start, open);
    if (array_is_initializer(n)) return;  // an ArrayInitializer: never an AssocArrayLiteral
    TSNode key = ts_node_child_by_field_name(n, "key", 3);
    if (!ts_node_is_null(key)) add(&w->info->assoc_array_start, open);
}

static void visit_aggregate_initializer(Walk *w, TSNode n) {
    if (ts_node_named_child_count(n) == 0) {
        // `= {}` parses as an (empty) function literal in libdparse.
        add_fun_lit(w, n);
        return;
    }
    const size_t open = start_of(n), close = last_byte(n);
    add(&w->info->struct_init_start, open);
    add(&w->info->struct_init_end, close);
    add_brace_info(&w->info->indent_info, open, close);
    add_brace_info(&w->info->struct_info, open, close);
}

static TSNode last_named_child_of_type(TSNode n, const char *type) {
    TSNode found = {0};
    const uint32_t count = ts_node_named_child_count(n);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_named_child(n, i);
        if (is(c, type)) found = c;
    }
    return found;
}

static void visit_function_literal(Walk *w, TSNode n) {
    TSNode block = last_named_child_of_type(n, "block_statement");
    if (ts_node_is_null(block)) {
        TSNode body = last_named_child_of_type(n, "function_body");
        if (!ts_node_is_null(body)) block = last_named_child_of_type(body, "block_statement");
    }
    if (!ts_node_is_null(block)) add_fun_lit(w, block);
}

static void visit_function_body(Walk *w, TSNode n) {
    TSNode parent = ts_node_parent(n);
    if (is(parent, "function_literal")) return;
    TSNode block = last_named_child_of_type(n, "block_statement");
    if (!ts_node_is_null(block)) add(&w->info->double_newline, last_byte(block));
}

static void visit_case(Walk *w, TSNode n) {
    // The colon ending `case x:`, `default:`, or the second one of `case a: .. case b:`.
    const uint32_t count = ts_node_child_count(n);
    TSNode first = {0}, after_range = {0};
    bool range = false;
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(n, i);
        if (is(c, "..")) {
            range = true;
        } else if (is(c, ":")) {
            if (ts_node_is_null(first)) first = c;
            if (range && ts_node_is_null(after_range)) after_range = c;
        }
    }
    TSNode colon = range ? after_range : first;
    if (!ts_node_is_null(colon)) add(&w->info->case_end, start_of(colon));
}

// The `version`/`debug` token of a conditional's condition, if it is one.
static bool condition_token(TSNode n, size_t *at) {
    TSNode condition = last_named_child_of_type(n, "condition");
    if (ts_node_is_null(condition) || ts_node_named_child_count(condition) == 0) return false;
    TSNode c = ts_node_named_child(condition, 0);
    if (!is(c, "version_condition") && !is(c, "debug_condition")) return false;
    *at = start_of(c);
    return true;
}

static void visit_ctor_dtor(Walk *w, TSNode n, bool destructor) {
    TSNode shared = child_token(n, "shared"), stat = child_token(n, "static"), this_tok = child_token(n, "this");
    if (!ts_node_is_null(stat)) {
        if (!ts_node_is_null(shared))
            add(&w->info->shared_static_ctor_dtor, start_of(shared));
        else
            add(&w->info->static_ctor_dtor, start_of(stat));
    } else if (!ts_node_is_null(this_tok)) {
        (void)destructor;
        add(&w->info->ctor_dtor, start_of(this_tok));
    }
}

typedef ARRAY(size_t) Dots;

// A `type` node used as an expression (`a.b!c.d` before a call's
// parentheses): its dots, and how many of its parts after the first are
// template instances.
static void scan_type_chain(TSNode type, Dots *dots, int *templates) {
    const uint32_t count = ts_node_child_count(type);
    bool first = true;
    for (uint32_t i = 0; i < count; ++i) {
        TSNode c = ts_node_child(type, i);
        if (is(c, ".")) {
            array_push(dots, start_of(c));
        } else if (ts_node_is_named(c)) {
            if (!first && is(c, "template_instance")) ++*templates;
            first = false;
        }
    }
}

// libdparse records a dot on the expression left of it, and dfmt walks the
// chain from its outermost link down while a link has a left side: every
// dot but the first.
static void add_chain(Walk *w, const Dots *dots, int templates) {
    if (templates <= 1 || dots->len == 0) return;
    size_t first = dots->items[0];
    for (size_t i = 1; i < dots->len; ++i)
        if (dots->items[i] < first) first = dots->items[i];
    for (size_t i = 0; i < dots->len; ++i)
        if (dots->items[i] != first) add(&w->info->ufcs_hint, dots->items[i]);
}

// A maximal chain `x.a!(..).b!(..).c`: libdparse's UnaryExpression chain,
// whose dots are UFCS line-break hints when two or more links are template
// instances. A call or index ends the chain.
static void visit_property_chain(Walk *w, TSNode n) {
    TSNode parent = ts_node_parent(n);
    if (is(parent, "property_expression") && ts_node_eq(ts_node_child(parent, 0), n)) return;  // not maximal
    Dots dots = {0};
    int templates = 0;
    TSNode cur = n;
    while (is(cur, "property_expression")) {
        TSNode dot = child_token(cur, ".");
        if (!ts_node_is_null(dot)) array_push(&dots, start_of(dot));
        const uint32_t named = ts_node_named_child_count(cur);
        if (named >= 2 && is(ts_node_named_child(cur, named - 1), "template_instance")) ++templates;
        TSNode left = ts_node_child(cur, 0);
        if (is(left, "type")) {
            scan_type_chain(left, &dots, &templates);
            break;
        }
        cur = left;
    }
    add_chain(w, &dots, templates);
    array_free(&dots);
}

static void visit_type(Walk *w, TSNode n) {
    TSNode parent = ts_node_parent(n);
    const bool callee = is(parent, "call_expression") && ts_node_eq(ts_node_child(parent, 0), n);
    // `x * (y)` reads as a call of type `x*`; libdparse reads a product.
    const uint32_t count = ts_node_child_count(n);
    for (uint32_t i = 0; i < count && !callee; ++i) {
        TSNode c = ts_node_child(n, i);
        if (is(c, "*")) add(&w->info->space_after, start_of(c));
    }
    if (callee) {
        Dots dots = {0};
        int templates = 0;
        scan_type_chain(n, &dots, &templates);
        add_chain(w, &dots, templates);
        array_free(&dots);
    }
}

static void visit_call(Walk *w, TSNode n) {
    TSNode callee = ts_node_child(n, 0);
    if (is(callee, "new_expression")) return;  // a NewExpression's arguments, not a call's
    TSNode args = last_named_child_of_type(n, "named_arguments");
    if (ts_node_is_null(args)) return;
    const uint32_t count = ts_node_named_child_count(args);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode arg = ts_node_named_child(args, i);
        if (!is(arg, "named_argument")) continue;
        TSNode colon = child_token(arg, ":");
        if (!ts_node_is_null(colon)) add(&w->info->named_arg_colon, start_of(colon));
    }
}

static void visit(Walk *w, TSNode n) {
    const char *type = ts_node_type(n);
    DAstInfo *info = w->info;
    switch (type[0]) {
    case 'a':
        if (strcmp(type, "array_literal") == 0) {
            visit_array_literal(w, n);
        } else if (strcmp(type, "aggregate_initializer") == 0) {
            visit_aggregate_initializer(w, n);
        } else if (strcmp(type, "aggregate_body") == 0) {
            add(&info->double_newline, last_byte(n));
        } else if (strcmp(type, "attribute_declaration") == 0) {
            add(&info->attribute_lines, (size_t)ts_node_start_point(n).row + 1);
        } else if (strcmp(type, "at_attribute") == 0) {
            TSNode parent = ts_node_parent(n);
            if (!is(parent, "parameter") && !is(parent, "parameter_attribute") && !is(parent, "enum_member") &&
                !is(parent, "module_declaration"))
                add(&info->at_attribute_start, start_of(n));
        }
        break;
    case 'c':
        if (strcmp(type, "case_statement") == 0) {
            visit_case(w, n);
        } else if (strcmp(type, "conditional_declaration") == 0) {
            size_t at;
            if (!ts_node_is_null(child_token(n, "else")) && condition_token(n, &at))
                add(&info->conditional_with_else, at);
        } else if (strcmp(type, "conditional_statement") == 0) {
            size_t at;
            if (condition_token(n, &at)) {
                TSNode yes = ts_node_child_by_field_name(n, "consequence", 11);
                TSNode no = ts_node_child_by_field_name(n, "alternative", 11);
                TSNode condition = last_named_child_of_type(n, "condition");
                const bool has_parens = ts_node_named_child_count(condition) > 0 &&
                                        !ts_node_is_null(child_token(ts_node_named_child(condition, 0), "("));
                if (has_parens && declaration_branch(yes) && (ts_node_is_null(no) || declaration_branch(no))) {
                    if (!ts_node_is_null(no)) add(&info->conditional_with_else, at);
                } else {
                    add(&info->conditional_statement, at);
                }
            }
        } else if (strcmp(type, "constraint") == 0) {
            TSNode if_tok = child_token(n, "if");
            if (!ts_node_is_null(if_tok)) add(&info->constraint, start_of(if_tok));
        } else if (strcmp(type, "constructor") == 0) {
            visit_ctor_dtor(w, n, false);
        } else if (strcmp(type, "call_expression") == 0) {
            visit_call(w, n);
        }
        break;
    case 'd':
        if (strcmp(type, "destructor") == 0) visit_ctor_dtor(w, n, true);
        break;
    case 'e':
        if (strcmp(type, "expression_statement") == 0) {
            visit_declaration_product(w, n);
        } else if (strcmp(type, "enum_declaration") == 0) {
            TSNode close = last_child_token(n, "}");
            if (!ts_node_is_null(close)) add(&info->double_newline, start_of(close));
        }
        break;
    case 'f':
        if (strcmp(type, "function_literal") == 0)
            visit_function_literal(w, n);
        else if (strcmp(type, "function_body") == 0)
            visit_function_body(w, n);
        break;
    case 'i':
        if (strcmp(type, "if_condition") == 0) {
            visit_product_holder(w, n, false);
        } else if (strcmp(type, "in_statement") == 0 || strcmp(type, "in_contract_expression") == 0) {
            TSNode in = child_token(n, "in");
            if (!ts_node_is_null(in)) add(&info->contract, start_of(in));
        } else if (strcmp(type, "invariant_declaration") == 0) {
            TSNode block = last_named_child_of_type(n, "block_statement");
            if (!ts_node_is_null(block)) add(&info->double_newline, last_byte(block));
        }
        break;
    case 'o':
        if (strcmp(type, "out_statement") == 0 || strcmp(type, "out_contract_expression") == 0) {
            TSNode out = child_token(n, "out");
            if (!ts_node_is_null(out)) add(&info->contract, start_of(out));
        }
        break;
    case 'p':
        if (strcmp(type, "property_expression") == 0) visit_property_chain(w, n);
        break;
    case 't':
        if (strcmp(type, "type") == 0) {
            visit_type(w, n);
        } else if (strcmp(type, "ternary_expression") == 0) {
            TSNode colon = child_token(n, ":");
            if (!ts_node_is_null(colon)) add(&info->ternary_colon, start_of(colon));
        } else if (strcmp(type, "template_argument") == 0) {
            visit_product_holder(w, n, true);
        } else if (strcmp(type, "template_declaration") == 0) {
            TSNode close = last_child_token(n, "}");
            if (!ts_node_is_null(close)) add(&info->double_newline, start_of(close));
        }
        break;
    case 'u':
        if (strcmp(type, "unary_expression") == 0) {
            TSNode op = ts_node_child(n, 0);
            if (!ts_node_is_null(op) && !ts_node_is_named(op)) {
                const char *s = ts_node_type(op);
                if (strcmp(s, "~") == 0 || strcmp(s, "&") == 0 || strcmp(s, "*") == 0 || strcmp(s, "+") == 0 ||
                    strcmp(s, "-") == 0)
                    add(&info->unary, start_of(op));
            }
        } else if (strcmp(type, "unittest_declaration") == 0) {
            TSNode block = last_named_child_of_type(n, "block_statement");
            if (!ts_node_is_null(block)) add(&info->double_newline, last_byte(block));
        }
        break;
    default:
        break;
    }
}

static int cmp_size(const void *a, const void *b) {
    const size_t x = *(const size_t *)a, y = *(const size_t *)b;
    return x < y ? -1 : x > y;
}

static int cmp_brace_end(const void *a, const void *b) {
    const size_t x = ((const DBraceIndentInfo *)a)->end, y = ((const DBraceIndentInfo *)b)->end;
    return x < y ? -1 : x > y;
}

static void sort_unique(DSizeList *list) {
    if (list->len < 2) return;
    qsort(list->items, list->len, sizeof *list->items, cmp_size);
    size_t out = 1;
    for (size_t i = 1; i < list->len; ++i)
        if (list->items[i] != list->items[out - 1]) list->items[out++] = list->items[i];
    list->len = out;
}

static bool first_error_line(TSNode root, size_t *line) {
    if (!ts_node_has_error(root)) return false;
    TSTreeCursor cursor = ts_tree_cursor_new(root);
    for (;;) {
        TSNode n = ts_tree_cursor_current_node(&cursor);
        if (ts_node_is_error(n) || ts_node_is_missing(n)) {
            *line = (size_t)ts_node_start_point(n).row + 1;
            break;
        }
        if (ts_node_has_error(n) && ts_tree_cursor_goto_first_child(&cursor)) continue;
        bool moved = false;
        while (!moved) {
            if (ts_tree_cursor_goto_next_sibling(&cursor)) {
                moved = true;
            } else if (!ts_tree_cursor_goto_parent(&cursor)) {
                *line = 1;
                ts_tree_cursor_delete(&cursor);
                return true;
            }
        }
    }
    ts_tree_cursor_delete(&cursor);
    return true;
}

DAstInfo d_ast_info(const char *src, size_t len) {
    DAstInfo info = {.ok = true};
    if (len > UINT32_MAX) {
        info.ok = false;
        return info;
    }
    TSParser *parser = ts_parser_new();
    ts_parser_set_language(parser, tree_sitter_d());
    TSTree *tree = ts_parser_parse_string(parser, NULL, src, (uint32_t)len);
    TSNode root = ts_tree_root_node(tree);
    size_t line = 0;
    if (first_error_line(root, &line)) {
        info.ok = false;
        info.error_line = line;
    } else {
        Walk w = {.src = src, .info = &info};
        TSTreeCursor cursor = ts_tree_cursor_new(root);
        for (;;) {
            TSNode n = ts_tree_cursor_current_node(&cursor);
            if (ts_node_is_named(n)) visit(&w, n);
            if (ts_tree_cursor_goto_first_child(&cursor)) continue;
            bool done = false;
            while (!ts_tree_cursor_goto_next_sibling(&cursor)) {
                if (!ts_tree_cursor_goto_parent(&cursor)) {
                    done = true;
                    break;
                }
            }
            if (done) break;
        }
        ts_tree_cursor_delete(&cursor);
    }
    ts_tree_delete(tree);
    ts_parser_delete(parser);

    DSizeList *lists[] = {&info.double_newline, &info.space_after, &info.unary, &info.attribute_lines,
                          &info.at_attribute_start, &info.case_end, &info.struct_init_start, &info.struct_init_end,
                          &info.fun_lit_start, &info.fun_lit_end, &info.conditional_with_else,
                          &info.conditional_statement, &info.array_start, &info.assoc_array_start, &info.contract,
                          &info.constraint, &info.ctor_dtor, &info.static_ctor_dtor, &info.shared_static_ctor_dtor,
                          &info.ufcs_hint, &info.ternary_colon, &info.named_arg_colon};
    for (size_t i = 0; i < sizeof lists / sizeof *lists; ++i) sort_unique(lists[i]);
    if (info.indent_info.len > 1)
        qsort(info.indent_info.items, info.indent_info.len, sizeof *info.indent_info.items, cmp_brace_end);
    if (info.struct_info.len > 1)
        qsort(info.struct_info.items, info.struct_info.len, sizeof *info.struct_info.items, cmp_brace_end);
    return info;
}

void d_ast_info_free(DAstInfo *info) {
    DSizeList *lists[] = {&info->double_newline, &info->space_after, &info->unary, &info->attribute_lines,
                          &info->at_attribute_start, &info->case_end, &info->struct_init_start,
                          &info->struct_init_end, &info->fun_lit_start, &info->fun_lit_end,
                          &info->conditional_with_else, &info->conditional_statement, &info->array_start,
                          &info->assoc_array_start, &info->contract, &info->constraint, &info->ctor_dtor,
                          &info->static_ctor_dtor, &info->shared_static_ctor_dtor, &info->ufcs_hint,
                          &info->ternary_colon, &info->named_arg_colon};
    for (size_t i = 0; i < sizeof lists / sizeof *lists; ++i) array_free(lists[i]);
    array_free(&info->indent_info);
    array_free(&info->struct_info);
}

bool d_size_list_has(const DSizeList *list, size_t value) {
    size_t lo = 0, hi = list->len;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (list->items[mid] < value)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < list->len && list->items[lo] == value;
}
