#include "cpp_parse_tree.h"

#include "base/mem.h"

typedef struct Parser {
    CppExprToken *tokens;
    size_t count, index, statement_start;
    int depth, no_greater;
    StrMap names;
    CppParsedTree *result;
    CppParseDiagnostics diagnostics;
    CppExprParser expression;
    CppStmtParser statement;
} Parser;

// Grammar routines receive a pointer to the first member of an allocated tree node.
static CppAstTreeNode *tree_node(CppNodeFields *fields) { return (void *)fields; }
static const CppAstTreeNode *const_tree_node(const CppNodeFields *fields) { return (const void *)fields; }

static void replace_string(Str *out, StrView text) {
    str_clear(out);
    str_append(out, text);
}

static void move_nodes(CppParserNodes *out, CppParserNodes *in) {
    for (size_t i = 0; i < in->len; i++) array_push(out, in->items[i]);
    array_free(in);
}

static void release_node(CppAstTreeNode *node, CppParserNodes *pending) {
    if (!node) return;
    move_nodes(pending, &node->kids);
    move_nodes(pending, &node->params);
    move_nodes(pending, &node->template_params);
    move_nodes(pending, &node->body);
    move_nodes(pending, &node->orelse);
    move_nodes(pending, &node->handlers);
    move_nodes(pending, &node->bases);
    move_nodes(pending, &node->decorators);
    str_free(&node->name);
    str_free(&node->value);
    str_free(&node->qualified);
    str_free(&node->type_text);
    str_free(&node->type_base);
    str_free(&node->return_suffix);
    str_free(&node->trailing_qualifiers);
    strlist_free(&node->type_args);
    free(node);
}

static void delete_node(CppNodeFields *fields) {
    CppParserNodes pending = {0};
    release_node(tree_node(fields), &pending);
    while (pending.len) release_node(tree_node(pending.items[--pending.len]), &pending);
    array_free(&pending);
}

static CppNodeFields *make_node(void *context, CppNodeKind kind, StrView name, StrView value,
                                CppNodeFields *const *children, size_t count) {
    (void)context;
    CppAstTreeNode *node = xcalloc(1, sizeof *node);
    node->fields.kind = kind;
    str_append(&node->name, name);
    str_append(&node->value, value);
    if (count) array_reserve(&node->kids, count);
    for (size_t i = 0; i < count; i++) array_push(&node->kids, children[i]);
    return &node->fields;
}

static void type_details(CppNodeFields *fields, StrView spelling, StrView base, const StrList *args) {
    CppAstTreeNode *node = tree_node(fields);
    replace_string(&node->type_text, spelling);
    replace_string(&node->type_base, base);
    strlist_free(&node->type_args);
    for (size_t i = 0; i < args->len; i++) strlist_push(&node->type_args, str_view(&args->items[i]));
}

static void type_spelling(CppNodeFields *fields, StrView spelling) {
    replace_string(&tree_node(fields)->type_text, spelling);
}

static void array_type(CppNodeFields *fields) { str_append_cstr(&tree_node(fields)->type_text, "[]"); }
static void set_value(CppNodeFields *fields, StrView value) { replace_string(&tree_node(fields)->value, value); }

static void function_details(CppNodeFields *fields, StrView trailing, StrView suffix) {
    CppAstTreeNode *node = tree_node(fields);
    replace_string(&node->trailing_qualifiers, trailing);
    replace_string(&node->return_suffix, suffix);
}

static CppNodeFields *clone_type(const CppNodeFields *fields) {
    const CppAstTreeNode *source = const_tree_node(fields);
    CppNodeFields *copy = make_node(NULL, CPP_NODE_Type, str_view(&source->name), (StrView){0}, NULL, 0);
    copy->start = fields->start;
    copy->end = fields->end;
    copy->is_const = fields->is_const;
    type_details(copy, str_view(&source->type_text), str_view(&source->type_base), &source->type_args);
    return copy;
}

static void decorate(CppNodeFields *fields, const CppNodeFields *attribute) {
    const CppAstTreeNode *source = const_tree_node(attribute);
    CppNodeFields *copy = make_node(NULL, attribute->kind, str_view(&source->name), str_view(&source->value), NULL, 0);
    copy->start = attribute->start;
    copy->end = attribute->end;
    copy->name_pos = attribute->name_pos;
    copy->name_end = attribute->name_end;
    replace_string(&tree_node(copy)->type_text, str_view(&source->type_text));
    replace_string(&tree_node(copy)->type_base, str_view(&source->type_base));
    array_push(&tree_node(fields)->decorators, copy);
}

static void template_parameters(CppNodeFields *fields, CppNodeFields *const *params, size_t count, bool wrapped) {
    CppAstTreeNode *node = tree_node(fields);
    CppParserNodes *out = wrapped ? &node->params : &node->template_params;
    for (size_t i = 0; i < out->len; i++) delete_node(out->items[i]);
    out->len = 0;
    if (count) array_reserve(out, count);
    for (size_t i = 0; i < count; i++) array_push(out, params[i]);
}

static void append(CppNodeFields *fields, CppNodeFields *child, CppStatementChild field) {
    CppAstTreeNode *node = tree_node(fields);
    switch (field) {
        case CPP_STMT_BODY:
            array_push(&node->body, child);
            break;
        case CPP_STMT_ELSE:
            array_push(&node->orelse, child);
            break;
        case CPP_STMT_HANDLER:
            array_push(&node->handlers, child);
            break;
        case CPP_STMT_BASE:
            array_push(&node->bases, child);
            break;
    }
}

static void tag_details(CppNodeFields *fields, StrView qualified, StrView underlying_type) {
    CppAstTreeNode *node = tree_node(fields);
    replace_string(&node->qualified, qualified);
    replace_string(&node->type_text, underlying_type);
}

static void append_declaration(CppNodeFields *parent, CppNodeFields *decl, bool flatten) {
    CppParserNodes *body = &tree_node(parent)->body;
    if (flatten) {
        move_nodes(body, &tree_node(decl)->kids);
        delete_node(decl);
    } else {
        array_push(body, decl);
    }
}

static StrView node_name(const CppNodeFields *fields) { return str_view(&const_tree_node(fields)->name); }

static void append_name(CppNodeFields *fields, StrView suffix) { str_append(&tree_node(fields)->name, suffix); }

static void insert_child(CppNodeFields *parent, CppNodeFields *child, bool first) {
    CppParserNodes *kids = &tree_node(parent)->kids;
    if (first)
        array_insert(kids, 0, child);
    else
        array_push(kids, child);
}

static void move_children(CppNodeFields *parent, CppNodeFields *source) {
    move_nodes(&tree_node(parent)->kids, &tree_node(source)->kids);
    delete_node(source);
}

static CppScanToken scan_token(const void *context, size_t i) {
    const Parser *p = context;
    return p->tokens[i].token;
}

static void syntax_token(void *context, size_t i, CppExprToken *out) {
    const Parser *p = context;
    *out = p->tokens[i < p->count ? i : p->count - 1];
}

static bool eat_template_close(void *context) {
    Parser *p = context;
    CppExprToken *token = &p->tokens[p->index];
    const CppScanTemplateClose close = cpp_scan_template_close(&token->token, &token->start);
    if (close == CPP_SCAN_CONSUME_CLOSE) p->index++;
    return close != CPP_SCAN_NO_CLOSE;
}

static size_t diagnostic_size(void *context) {
    const Parser *p = context;
    return p->result->errors.len;
}

static void diagnostic_shrink(void *context, size_t size) {
    Parser *p = context;
    while (p->result->errors.len > size) str_free(&p->result->errors.items[--p->result->errors.len].message);
}

static void diagnostic_append(void *context, const CppPos *start, const CppPos *end, const char *code,
                              StrView message) {
    Parser *p = context;
    array_push(&p->result->errors, ((CppLexError){*start, *end, code, str_from(message)}));
}

static void parse_tokens(CppParsedTree *out, CppExprToken *tokens, size_t count, int *brace_depth, size_t line_count) {
    *out = (CppParsedTree){0};
    Parser p = {.tokens = tokens, .count = count, .statement_start = SIZE_MAX, .result = out};
    p.diagnostics = (CppParseDiagnostics){
        .last_error_line = -1,
        .size = diagnostic_size,
        .shrink = diagnostic_shrink,
        .append = diagnostic_append,
    };
    const CppScanSource scan = {&p, scan_token, p.count};
    cpp_scan_collect_templates(scan, &p.names);
    p.expression = (CppExprParser){
        .context = &p,
        .index = &p.index,
        .depth = &p.depth,
        .truncated = &out->truncated,
        .no_greater = &p.no_greater,
        .token_at = syntax_token,
        .scan = scan,
        .template_names = &p.names,
        .statement_start = &p.statement_start,
        .statements = &p.statement,
        .diagnostics = &p.diagnostics,
        .eat_template_close = eat_template_close,
        .name = node_name,
        .append_name = append_name,
        .insert_child = insert_child,
        .move_children = move_children,
        .make_node = make_node,
    };
    p.statement = (CppStmtParser){
        .expr = &p.expression,
        .type_details = type_details,
        .type_spelling = type_spelling,
        .array_type = array_type,
        .set_value = set_value,
        .function_details = function_details,
        .clone_type = clone_type,
        .decorate = decorate,
        .template_parameters = template_parameters,
        .discard = delete_node,
        .append = append,
        .tag_details = tag_details,
        .append_declaration = append_declaration,
    };
    out->unit = tree_node(cpp_parse_unit(&p.statement));
    cpp_parse_brace_depth(&p.expression, brace_depth, line_count);
    strmap_free(&p.names);
    free(p.tokens);
}

void cpp_parse_tree(CppParsedTree *out, const CppExprToken *tokens, size_t count, int *brace_depth, size_t line_count) {
    const bool needs_end = !count || tokens[count - 1].token.kind != CPP_LEX_END;
    const size_t total = count + (size_t)needs_end;
    CppExprToken *copy = xmalloc(xmul(total, sizeof *copy));
    if (count) memcpy(copy, tokens, count * sizeof *copy);
    if (needs_end) copy[count] = (CppExprToken){.token.kind = CPP_LEX_END};
    parse_tokens(out, copy, total, brace_depth, line_count);
}

void cpp_parse_tree_preprocessed(CppParsedTree *out, const CppPpExpandToken *tokens, size_t count, int *brace_depth,
                                 size_t line_count) {
    const bool needs_end = !count || tokens[count - 1].lex.kind != CPP_LEX_END;
    const size_t total = count + (size_t)needs_end;
    CppExprToken *copy = xmalloc(xmul(total, sizeof *copy));
    for (size_t i = 0; i < count; i++) {
        const CppLexToken *lex = &tokens[i].lex;
        copy[i] = (CppExprToken){
            {lex->kind, lex->text, lex->space_before}, lex->start, lex->end, lex->bol, tokens[i].from_macro};
    }
    if (needs_end) copy[count] = (CppExprToken){.token.kind = CPP_LEX_END};
    parse_tokens(out, copy, total, brace_depth, line_count);
}

void cpp_parse_tree_free(CppParsedTree *tree) {
    if (tree->unit) delete_node(&tree->unit->fields);
    for (size_t i = 0; i < tree->errors.len; i++) str_free(&tree->errors.items[i].message);
    array_free(&tree->errors);
    tree->unit = NULL;
}
