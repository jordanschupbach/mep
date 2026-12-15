#include "cpp_parse_stmt.h"

#include "cpp_parse_decl.h"

static CppExprToken token_at(const CppExprParser *p, size_t index) {
    CppExprToken token;
    p->token_at(p->context, index, &token);
    return token;
}

static CppExprToken current(const CppExprParser *p) { return token_at(p, *p->index); }
static CppPos previous_end(const CppExprParser *p) { return token_at(p, *p->index ? *p->index - 1 : 0).end; }
static bool is_op(CppExprToken t, const char *s) { return t.token.kind == CPP_LEX_OP && sv_eq_cstr(t.token.text, s); }
static bool is_kw(CppExprToken t, const char *s) {
    return t.token.kind == CPP_LEX_KEYWORD && sv_eq_cstr(t.token.text, s);
}
static bool at_op(const CppExprParser *p, const char *s) { return is_op(current(p), s); }
static bool eat(const CppExprParser *p, CppLexKind kind, const char *s) {
    return cpp_scan_consume(p->index, current(p).token, kind, s);
}
static bool eat_op(const CppExprParser *p, const char *s) { return eat(p, CPP_LEX_OP, s); }
static bool at_end(const CppExprParser *p) { return current(p).token.kind == CPP_LEX_END; }
static void next(const CppExprParser *p) { cpp_scan_advance(p->index, current(p).token.kind); }

void cpp_parse_consume_macro(const CppExprParser *p) { *p->index = cpp_scan_macro_end(p->scan, *p->index); }

bool cpp_parse_skip_macro(const CppExprParser *p) {
    const CppExprToken token = current(p);
    if (token.token.kind != CPP_LEX_IDENT || !cpp_scan_macro_name(token.token.text)) return false;
    cpp_parse_consume_macro(p);
    return true;
}

static bool consume_standalone_macro(const CppExprParser *p) {
    if (!cpp_scan_standalone_macro(p->scan, *p->index)) return false;
    cpp_parse_consume_macro(p);
    return true;
}

static bool enter(const CppExprParser *p) {
    if (++*p->depth <= CPP_PARSE_MAX_DEPTH) return true;
    *p->truncated = true;
    --*p->depth;
    *p->index = cpp_scan_skip_declaration(p->scan, *p->index);
    return false;
}

static CppNodeFields *node_at(const CppExprParser *p, CppNodeKind kind, StrView name, CppPos start) {
    CppNodeFields *node = p->make_node(p->context, kind, name, (StrView){0}, NULL, 0);
    node->start = start;
    return node;
}

static CppNodeFields *node_here(const CppExprParser *p, CppNodeKind kind) {
    return node_at(p, kind, (StrView){0}, current(p).start);
}

static CppNodeFields *finish(const CppExprParser *p, CppNodeFields *node) {
    node->end = previous_end(p);
    return node;
}

static void kid(const CppExprParser *p, CppNodeFields *node, CppNodeFields *child) {
    p->insert_child(node, child, false);
}

static void kid_or_placeholder(const CppExprParser *p, CppNodeFields *node, CppNodeFields *child) {
    kid(p, node, child ? child : p->make_node(p->context, CPP_NODE_Placeholder, (StrView){0}, (StrView){0}, NULL, 0));
}

static void append(const CppStmtParser *s, CppNodeFields *node, CppNodeFields *child, CppStatementChild field) {
    if (child) s->append(node, child, field);
}

static bool declaration_ahead(const CppExprParser *p) {
    return cpp_scan_declaration_ahead(p->scan, p->template_names, *p->index);
}

static bool top_level(const CppExprParser *p, bool initializer) {
    int depth = 0;
    for (size_t i = *p->index; i < p->scan.count; i++) {
        const CppExprToken token = token_at(p, i);
        if (token.token.kind == CPP_LEX_END) break;
        if (!depth && initializer && (is_op(token, "=") || is_op(token, "{"))) return true;
        if (is_op(token, "(") || is_op(token, "[") || is_op(token, "{")) depth++;
        if (is_op(token, ")") || is_op(token, "]") || is_op(token, "}")) {
            if (!depth) return false;
            depth--;
        }
        if (!depth && is_op(token, ";")) return !initializer;
    }
    return false;
}

static CppNodeFields *tentative_simple(const CppStmtParser *s, bool in_class, StrView access,
                                       CppNodeFields *const *attributes, size_t count) {
    const CppExprParser *p = s->expr;
    const CppParseSnapshot save = cpp_parse_save(p);
    CppNodeFields *decl = cpp_parse_simple_declaration(s, in_class, access, attributes, count);
    if (decl && !cpp_parse_errors_since(p, save)) return decl;
    cpp_parse_restore(p, save);
    if (decl) s->discard(decl);
    return NULL;
}

static CppNodeFields *declaration_statement(const CppStmtParser *s) {
    const CppExprParser *p = s->expr;
    const CppParseSnapshot save = cpp_parse_save(p);
    CppNodeFields *decl = cpp_parse_declaration(s, false, (StrView){0});
    if (!decl || cpp_parse_errors_since(p, save)) {
        cpp_parse_restore(p, save);
        if (decl) s->discard(decl);
        return NULL;
    }
    if (decl->kind == CPP_NODE_DeclStmt) return decl;
    CppNodeFields *result = node_at(p, CPP_NODE_DeclStmt, (StrView){0}, decl->start);
    result->end = decl->end;
    kid(p, result, decl);
    return result;
}

static CppNodeFields *condition(const CppStmtParser *s) {
    const CppExprParser *p = s->expr;
    if (declaration_ahead(p) && top_level(p, true)) {
        CppNodeFields *decl = tentative_simple(s, false, (StrView){0}, NULL, 0);
        if (decl) return decl;
    }
    return cpp_parse_expression(p);
}

static void close_condition(const CppExprParser *p) {
    if (!eat_op(p, ")")) cpp_parse_error(p, "expected-paren", SV_LIT("Expected ')' to close this condition"));
}

static CppNodeFields *branch(const CppStmtParser *s, CppNodeKind kind) {
    const CppExprParser *p = s->expr;
    CppNodeFields *node = node_here(p, kind);
    next(p);
    if (kind == CPP_NODE_If) {
        node->is_constexpr = eat(p, CPP_LEX_KEYWORD, "constexpr") || eat(p, CPP_LEX_IDENT, "consteval") ||
                             eat(p, CPP_LEX_KEYWORD, "consteval");
        for (;;) {
            const CppExprToken token = current(p);
            if (token.token.kind != CPP_LEX_IDENT || !sv_eq_cstr(token_at(p, *p->index + 1).token.text, "(") ||
                !cpp_scan_macro_name(token.token.text))
                break;
            next(p);
        }
    }
    if (eat_op(p, "(")) {
        if (kind == CPP_NODE_If) {
            kid_or_placeholder(p, node, top_level(p, false) ? cpp_parse_statement(s) : NULL);
        } else if (kind == CPP_NODE_Switch && top_level(p, false)) {
            CppNodeFields *init = cpp_parse_statement(s);
            if (init) kid(p, node, init);
        }
        kid(p, node, condition(s));
        close_condition(p);
    }
    append(s, node, cpp_parse_statement(s), CPP_STMT_BODY);
    if (kind == CPP_NODE_If && eat(p, CPP_LEX_KEYWORD, "else")) {
        append(s, node, cpp_parse_statement(s), CPP_STMT_ELSE);
    }
    return finish(p, node);
}

static CppNodeFields *for_statement(const CppStmtParser *s) {
    const CppExprParser *p = s->expr;
    CppNodeFields *node = node_here(p, CPP_NODE_For);
    next(p);
    eat(p, CPP_LEX_KEYWORD, "constexpr");
    if (!eat_op(p, "(")) return finish(p, node);
    if (cpp_scan_range_for(p->scan, *p->index)) {
        node->kind = CPP_NODE_RangeFor;
        kid_or_placeholder(p, node, NULL);
        kid_or_placeholder(p, node, cpp_parse_binding_declaration(s, false));
        if (!eat_op(p, ":")) cpp_parse_error(p, "expected-colon", SV_LIT("Expected ':' in this range-based for"));
        kid(p, node, at_op(p, "{") ? cpp_parse_braced_init(p) : cpp_parse_expression(p));
    } else {
        if (eat_op(p, ";")) {
            kid_or_placeholder(p, node, NULL);
        } else if (declaration_ahead(p)) {
            kid_or_placeholder(p, node, cpp_parse_declaration(s, false, (StrView){0}));
        } else {
            CppNodeFields *init = node_here(p, CPP_NODE_ExprStmt);
            kid(p, init, cpp_parse_expression(p));
            kid(p, node, finish(p, init));
            eat_op(p, ";");
        }
        kid_or_placeholder(p, node, at_op(p, ";") ? NULL : cpp_parse_expression(p));
        eat_op(p, ";");
        kid_or_placeholder(p, node, at_op(p, ")") ? NULL : cpp_parse_expression(p));
    }
    if (!eat_op(p, ")")) cpp_parse_error(p, "expected-paren", SV_LIT("Expected ')' to close this for"));
    append(s, node, cpp_parse_statement(s), CPP_STMT_BODY);
    return finish(p, node);
}

void cpp_parse_block_into(const CppStmtParser *s, CppNodeFields *node) {
    const CppExprParser *p = s->expr;
    if (!eat_op(p, "{")) return;
    if (!enter(p)) {
        finish(p, node);
        return;
    }
    while (!at_end(p) && !at_op(p, "}")) {
        const size_t before = *p->index;
        append(s, node, cpp_parse_statement(s), CPP_STMT_BODY);
        if (*p->index == before) {
            Str message = str_from(SV_LIT("Unexpected '"));
            str_append(&message, current(p).token.text);
            str_append_cstr(&message, "' in this block");
            cpp_parse_error(p, "syntax-error", str_view(&message));
            str_free(&message);
            next(p);
            *p->index = cpp_scan_skip_declaration(p->scan, *p->index);
        }
    }
    if (!eat_op(p, "}")) cpp_parse_error(p, "expected-brace", SV_LIT("Expected '}' to close this block"));
    --*p->depth;
    finish(p, node);
}

CppNodeFields *cpp_parse_compound(const CppStmtParser *s) {
    CppNodeFields *node = node_here(s->expr, CPP_NODE_Compound);
    cpp_parse_block_into(s, node);
    return node;
}

static CppNodeFields *expression_statement(const CppStmtParser *s, CppPos start) {
    const CppExprParser *p = s->expr;
    CppNodeFields *node = node_at(p, CPP_NODE_ExprStmt, (StrView){0}, start);
    const size_t saved = *p->statement_start;
    *p->statement_start = *p->index;
    CppNodeFields *expression = cpp_parse_expression(p);
    *p->statement_start = saved;
    kid(p, node, expression);
    if (at_op(p, "{") && (expression->kind == CPP_NODE_Call || expression->kind == CPP_NODE_Id)) {
        // An unknown macro followed by a block, such as TEST_F(Fixture, name) { }.
        append(s, node, cpp_parse_compound(s), CPP_STMT_BODY);
    } else if (!at_op(p, ";") && !at_op(p, "}") && !at_end(p)) {
        cpp_parse_error(p, "expected-semicolon", SV_LIT("Expected ';' after this expression"));
        *p->index = cpp_scan_skip_declaration(p->scan, *p->index);
    } else {
        eat_op(p, ";");
    }
    return finish(p, node);
}

static CppNodeFields *label(const CppStmtParser *s, bool jump) {
    const CppExprParser *p = s->expr;
    const CppExprToken start = current(p);
    if (jump) next(p);
    const CppExprToken name = current(p);
    const bool named = name.token.kind == CPP_LEX_IDENT;
    CppNodeFields *node =
        node_at(p, jump ? CPP_NODE_Goto : CPP_NODE_Label, named ? name.token.text : (StrView){0}, start.start);
    if (named) {
        node->name_pos = name.start;
        node->name_end = name.end;
        next(p);
    }
    if (jump) {
        eat_op(p, ";");
    } else {
        next(p);
        if (!at_op(p, "}")) append(s, node, cpp_parse_statement(s), CPP_STMT_BODY);
    }
    return finish(p, node);
}

static CppNodeFields *keyword_statement(const CppStmtParser *s, CppNodeKind kind) {
    const CppExprParser *p = s->expr;
    CppNodeFields *node = node_here(p, kind);
    next(p);
    switch (kind) {
        case CPP_NODE_DoWhile:
            append(s, node, cpp_parse_statement(s), CPP_STMT_BODY);
            if (eat(p, CPP_LEX_KEYWORD, "while") && eat_op(p, "(")) {
                kid(p, node, cpp_parse_expression(p));
                close_condition(p);
            }
            eat_op(p, ";");
            break;
        case CPP_NODE_Case:
            kid(p, node, cpp_parse_assignment(p));
            if (eat_op(p, "...")) kid(p, node, cpp_parse_assignment(p));
            eat_op(p, ":");
            break;
        case CPP_NODE_Default:
            next(p);
            break;
        case CPP_NODE_Return:
        case CPP_NODE_CoReturn:
            if (!at_op(p, ";")) kid(p, node, at_op(p, "{") ? cpp_parse_braced_init(p) : cpp_parse_expression(p));
            if (!eat_op(p, ";")) cpp_parse_error(p, "expected-semicolon", SV_LIT("Expected ';' after this return"));
            break;
        case CPP_NODE_Break:
        case CPP_NODE_Continue:
            if (!eat_op(p, ";")) {
                cpp_parse_error(p, "expected-semicolon",
                                kind == CPP_NODE_Break ? SV_LIT("Expected ';' after this break")
                                                       : SV_LIT("Expected ';' after this continue"));
            }
            break;
        case CPP_NODE_Try:
            append(s, node, cpp_parse_compound(s), CPP_STMT_BODY);
            while (is_kw(current(p), "catch")) append(s, node, cpp_parse_catch(s), CPP_STMT_HANDLER);
            break;
        case CPP_NODE_AsmStmt:
            if (!eat(p, CPP_LEX_KEYWORD, "volatile")) eat(p, CPP_LEX_KEYWORD, "__volatile__");
            if (at_op(p, "(")) *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
            eat_op(p, ";");
            break;
        default:
            break;
    }
    return finish(p, node);
}

static CppNodeFields *statement(const CppStmtParser *s) {
    const CppExprParser *p = s->expr;
    if (at_op(p, "[") && is_op(token_at(p, *p->index + 1), "[")) {
        const CppParseSnapshot save = cpp_parse_save(p);
        cpp_parse_attributes(p, NULL, NULL);
        const bool declaration = declaration_ahead(p);
        cpp_parse_restore(p, save);
        if (declaration) return declaration_statement(s);
        cpp_parse_attributes(p, NULL, NULL);
    }
    const CppExprToken start = current(p);
    if (is_op(start, "{")) return cpp_parse_compound(s);
    if (is_op(start, ";")) {
        next(p);
        return finish(p, node_at(p, CPP_NODE_Empty, (StrView){0}, start.start));
    }
    if (is_kw(start, "static_assert")) return cpp_parse_static_assert(p);
    if (consume_standalone_macro(p)) return finish(p, node_at(p, CPP_NODE_Empty, (StrView){0}, start.start));
    if (is_kw(start, "if")) return branch(s, CPP_NODE_If);
    if (is_kw(start, "while")) return branch(s, CPP_NODE_While);
    if (is_kw(start, "switch")) return branch(s, CPP_NODE_Switch);
    if (is_kw(start, "for")) return for_statement(s);
    if (is_kw(start, "goto")) return label(s, true);
    if (is_kw(start, "default") && sv_eq_cstr(token_at(p, *p->index + 1).token.text, ":")) {
        return keyword_statement(s, CPP_NODE_Default);
    }
    if (start.token.kind == CPP_LEX_KEYWORD) {
        static const struct {
            const char *text;
            CppNodeKind kind;
        } keywords[] = {
            {"do", CPP_NODE_DoWhile},      {"case", CPP_NODE_Case},
            {"return", CPP_NODE_Return},   {"co_return", CPP_NODE_CoReturn},
            {"break", CPP_NODE_Break},     {"continue", CPP_NODE_Continue},
            {"try", CPP_NODE_Try},         {"asm", CPP_NODE_AsmStmt},
            {"__asm__", CPP_NODE_AsmStmt}, {"__asm", CPP_NODE_AsmStmt},
        };
        for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++) {
            if (sv_eq_cstr(start.token.text, keywords[i].text)) return keyword_statement(s, keywords[i].kind);
        }
    }
    if (start.token.kind == CPP_LEX_IDENT && is_op(token_at(p, *p->index + 1), ":")) return label(s, false);
    if (declaration_ahead(p)) {
        CppNodeFields *decl = declaration_statement(s);
        if (decl) return decl;
    }
    return expression_statement(s, start.start);
}

CppNodeFields *cpp_parse_statement(const CppStmtParser *s) {
    if (!enter(s->expr)) return NULL;
    CppNodeFields *node = statement(s);
    --*s->expr->depth;
    return node;
}

CppNodeFields *cpp_parse_static_assert(const CppExprParser *p) {
    CppNodeFields *node = node_here(p, CPP_NODE_StaticAssert);
    next(p);
    if (eat_op(p, "(")) {
        kid(p, node, cpp_parse_assignment(p));
        if (eat_op(p, ",")) kid(p, node, cpp_parse_assignment(p));
        if (!eat_op(p, ")")) cpp_parse_error(p, "expected-paren", SV_LIT("Expected ')' to close static_assert"));
    }
    eat_op(p, ";");
    return finish(p, node);
}

CppNodeFields *cpp_parse_catch(const CppStmtParser *s) {
    const CppExprParser *p = s->expr;
    CppNodeFields *node = node_here(p, CPP_NODE_Catch);
    next(p);
    if (eat_op(p, "(")) {
        if (!eat_op(p, "...")) kid(p, node, cpp_parse_binding_declaration(s, true));
        if (!eat_op(p, ")")) cpp_parse_error(p, "expected-paren", SV_LIT("Expected ')' to close this catch clause"));
    }
    append(s, node, cpp_parse_compound(s), CPP_STMT_BODY);
    return finish(p, node);
}

CppNodeFields *cpp_parse_module(const CppExprParser *p, const CppPos *start, StrView form) {
    next(p);
    const size_t name_start = *p->index;
    while (!at_end(p) && !at_op(p, ";")) next(p);
    Str name = cpp_scan_spell(p->scan, name_start, *p->index);
    eat_op(p, ";");
    CppNodeFields *node = p->make_node(p->context, CPP_NODE_ModuleDecl, str_view(&name), form, NULL, 0);
    str_free(&name);
    node->start = *start;
    return finish(p, node);
}

bool cpp_parse_attributes(const CppExprParser *p, void *context, CppAttributeSink sink) {
    bool any = false;
    for (;;) {
        const size_t start = *p->index;
        const CppExprToken token = current(p);
        if (is_op(token, "[") && is_op(token_at(p, start + 1), "[")) {
            next(p);
            *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
            eat_op(p, "]");
            if (sink) {
                Str spelling = cpp_scan_spell(p->scan, start, *p->index);
                CppNodeFields *attribute = node_at(p, CPP_NODE_Attribute, str_view(&spelling), token.start);
                str_free(&spelling);
                sink(context, finish(p, attribute));
            }
        } else if (is_kw(token, "__attribute__") || is_kw(token, "__attribute") || is_kw(token, "__declspec") ||
                   is_kw(token, "alignas")) {
            next(p);
            if (at_op(p, "(")) *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
        } else if (is_kw(token, "__extension__")) {
            next(p);
        } else {
            return any;
        }
        any = true;
    }
}

void cpp_parse_declaration_seq(const CppStmtParser *s, bool in_class, StrView default_access, void *context,
                               CppDeclarationSink sink) {
    const CppExprParser *p = s->expr;
    Str access = str_from(default_access);
    while (!at_end(p) && !at_op(p, "}")) {
        const size_t before = *p->index;
        CppNodeFields *decl = cpp_parse_declaration(s, in_class, str_view(&access));
        if (decl) {
            if (decl->kind == CPP_NODE_Access) {
                str_clear(&access);
                str_append(&access, p->name(decl));
            }
            sink(context, decl, decl->kind == CPP_NODE_DeclStmt);
        }
        if (*p->index == before) {
            Str message = str_from(SV_LIT("Unexpected '"));
            str_append(&message, current(p).token.text);
            str_append_cstr(&message, "' here");
            cpp_parse_error(p, "syntax-error", str_view(&message));
            str_free(&message);
            next(p);
            *p->index = cpp_scan_skip_declaration(p->scan, *p->index);
        }
    }
    str_free(&access);
}

typedef struct DeclarationBody {
    const CppStmtParser *parser;
    CppNodeFields *node;
} DeclarationBody;

static void append_declaration(void *context, CppNodeFields *decl, bool flatten) {
    DeclarationBody *body = context;
    body->parser->append_declaration(body->node, decl, flatten);
}

static void declaration_body(const CppStmtParser *s, CppNodeFields *node, bool in_class) {
    DeclarationBody body = {s, node};
    cpp_parse_declaration_seq(s, in_class, (StrView){0}, &body, append_declaration);
}

CppNodeFields *cpp_parse_namespace(const CppStmtParser *s, bool is_inline) {
    const CppExprParser *p = s->expr;
    const CppPos start = current(p).start;
    next(p);
    cpp_parse_attributes(p, NULL, NULL);
    const bool nested_inline = eat(p, CPP_LEX_KEYWORD, "inline");

    Str spelling = {0};
    CppPos name_start = {0}, name_end = {0};
    for (;;) {
        const CppExprToken name = current(p);
        if (name.token.kind != CPP_LEX_IDENT) break;
        if (spelling.len) str_append_cstr(&spelling, "::");
        str_append(&spelling, name.token.text);
        name_start = name.start;
        name_end = name.end;
        next(p);
        if (!eat_op(p, "::")) break;
    }
    while (cpp_parse_skip_macro(p) || cpp_parse_attributes(p, NULL, NULL)) {
    }
    const bool alias = eat_op(p, "=");
    CppParsedName target = {0};
    if (alias) cpp_parse_qualified_name(p, &target);
    // An initial inline specifier overrides the alias spelling, matching declaration dispatch.
    const StrView value = is_inline || (!alias && nested_inline) ? SV_LIT("inline") : str_view(&target.spelled);
    CppNodeFields *node = p->make_node(p->context, alias ? CPP_NODE_NamespaceAlias : CPP_NODE_Namespace,
                                       str_view(&spelling), value, NULL, 0);
    str_free(&spelling);
    cpp_parsed_name_free(&target);
    node->start = start;
    node->name_pos = name_start;
    node->name_end = name_end;
    if (alias) {
        eat_op(p, ";");
    } else if (eat_op(p, "{")) {
        declaration_body(s, node, false);
        if (!eat_op(p, "}")) cpp_parse_error(p, "expected-brace", SV_LIT("Expected '}' to close this namespace"));
    } else {
        cpp_parse_error(p, "expected-brace", SV_LIT("Expected '{' after a namespace name"));
    }
    return finish(p, node);
}

CppNodeFields *cpp_parse_using(const CppExprParser *p) {
    const CppPos start = current(p).start;
    next(p);
    const bool directive = eat(p, CPP_LEX_KEYWORD, "namespace");
    if (!directive) cpp_parse_attributes(p, NULL, NULL);
    CppParsedName name;
    cpp_parse_qualified_name(p, &name);
    const bool alias = !directive && eat_op(p, "=");
    const CppNodeKind kind = directive ? CPP_NODE_UsingDirective : alias ? CPP_NODE_UsingAlias : CPP_NODE_UsingDecl;
    CppNodeFields *node = p->make_node(p->context, kind, str_view(directive ? &name.spelled : &name.last),
                                       kind == CPP_NODE_UsingDecl ? str_view(&name.spelled) : (StrView){0}, NULL, 0);
    node->start = start;
    node->name_pos = name.name_pos;
    node->name_end = name.name_end;
    cpp_parsed_name_free(&name);
    if (alias) {
        kid(p, node, cpp_parse_type_id(p->statements, false));
    } else if (!directive) {
        while (!at_end(p) && !at_op(p, ";")) next(p);
    }
    eat_op(p, ";");
    return finish(p, node);
}

CppNodeFields *cpp_parse_linkage(const CppStmtParser *s, bool in_class) {
    const CppExprParser *p = s->expr;
    const CppPos start = current(p).start;
    next(p);
    StrView language = current(p).token.text;
    if (language.len >= 2) language = sv_make(language.ptr + 1, language.len - 2);
    CppNodeFields *node = node_at(p, CPP_NODE_LinkageSpec, language, start);
    next(p);
    if (eat_op(p, "{")) {
        declaration_body(s, node, in_class);
        if (!eat_op(p, "}")) cpp_parse_error(p, "expected-brace", SV_LIT("Expected '}' to close this extern block"));
    } else {
        append(s, node, cpp_parse_declaration(s, in_class, (StrView){0}), CPP_STMT_BODY);
    }
    return finish(p, node);
}

typedef ARRAY(CppNodeFields *) DeclarationAttributes;

static CppNodeFields *template_declaration(const CppStmtParser *s, bool in_class, StrView access);

static CppNodeFields *specifier_type(const CppStmtParser *s) {
    CppSpecifierFlags flags;
    CppNodeFields *type, *embedded;
    cpp_parse_specifiers(s, false, &flags, &type, &embedded, NULL, NULL);
    if (embedded) s->discard(embedded);
    return type;
}

static void collect_attribute(void *context, CppNodeFields *attribute) {
    DeclarationAttributes *attributes = context;
    array_push(attributes, attribute);
}

static bool module_start(const CppExprParser *p, CppExprToken start, CppExprToken following) {
    if (!start.bol || start.token.kind != CPP_LEX_IDENT ||
        (!sv_eq_cstr(start.token.text, "module") && !sv_eq_cstr(start.token.text, "import")))
        return false;
    if (following.token.kind == CPP_LEX_IDENT) {
        return !sv_eq_cstr(token_at(p, *p->index + 2).token.text, "(");
    }
    return following.token.kind == CPP_LEX_STRING || sv_eq_cstr(following.token.text, ";") ||
           sv_eq_cstr(following.token.text, "<");
}

static CppNodeFields *declaration(const CppStmtParser *s, bool in_class, StrView access,
                                  DeclarationAttributes *attributes) {
    const CppExprParser *p = s->expr;
    const CppExprToken start = current(p);
    const CppExprToken after = token_at(p, *p->index + 1);
    if (eat_op(p, ";")) {
        CppNodeFields *node = node_at(p, CPP_NODE_Empty, (StrView){0}, start.start);
        node->end = start.end;
        return node;
    }
    if ((is_kw(start, "public") || is_kw(start, "private") || is_kw(start, "protected")) &&
        sv_eq_cstr(after.token.text, ":")) {
        CppNodeFields *node = node_at(p, CPP_NODE_Access, start.token.text, start.start);
        node->end = after.end;
        next(p);
        next(p);
        return node;
    }
    if (is_kw(start, "namespace")) return cpp_parse_namespace(s, false);
    if (is_kw(start, "inline") && is_kw(after, "namespace")) {
        next(p);
        return cpp_parse_namespace(s, true);
    }
    if (is_kw(start, "using")) return cpp_parse_using(p);
    if (is_kw(start, "static_assert")) return cpp_parse_static_assert(p);
    if (is_kw(start, "template") || (is_kw(start, "export") && sv_eq_cstr(after.token.text, "template"))) {
        return template_declaration(s, in_class, access);
    }
    if (is_kw(start, "extern") && after.token.kind == CPP_LEX_STRING) return cpp_parse_linkage(s, in_class);
    if (is_kw(start, "asm") || is_kw(start, "__asm__") || is_kw(start, "__asm")) {
        return keyword_statement(s, CPP_NODE_AsmStmt);
    }
    if (is_kw(start, "export") && after.token.kind != CPP_LEX_END) {
        next(p);
        if (after.token.kind == CPP_LEX_IDENT && sv_eq_cstr(after.token.text, "module")) {
            return cpp_parse_module(p, &start.start, SV_LIT("export module"));
        }
        return cpp_parse_declaration(s, in_class, access);
    }
    if (module_start(p, start, after)) {
        const StrView form = sv_eq_cstr(start.token.text, "module") ? SV_LIT("module") : SV_LIT("import");
        return cpp_parse_module(p, &start.start, form);
    }
    if (consume_standalone_macro(p)) return finish(p, node_at(p, CPP_NODE_Empty, (StrView){0}, start.start));
    if (is_kw(start, "friend")) {
        next(p);
        CppNodeFields *inner = cpp_parse_declaration(s, in_class, access);
        CppNodeFields *node = node_at(p, CPP_NODE_Friend, (StrView){0}, start.start);
        node->end = inner ? inner->end : start.start;
        if (inner) kid(p, node, inner);
        return node;
    }
    // A macro invocation with non-C++ arguments may resemble a declaration until its arguments are parsed.
    const bool speculative =
        start.token.kind == CPP_LEX_IDENT && sv_eq_cstr(after.token.text, "(") && cpp_scan_macro_name(start.token.text);
    CppNodeFields *result = speculative
                                ? tentative_simple(s, in_class, access, attributes->items, attributes->len)
                                : cpp_parse_simple_declaration(s, in_class, access, attributes->items, attributes->len);
    if (result || !speculative) return result;
    CppNodeFields *node = node_here(p, CPP_NODE_Empty);
    cpp_parse_consume_macro(p);
    eat_op(p, ";");
    return finish(p, node);
}

CppNodeFields *cpp_parse_declaration(const CppStmtParser *s, bool in_class, StrView access) {
    if (!enter(s->expr)) return NULL;
    DeclarationAttributes attributes = {0};
    cpp_parse_attributes(s->expr, &attributes, collect_attribute);
    CppNodeFields *result = declaration(s, in_class, access, &attributes);
    for (size_t i = 0; i < attributes.len; i++) s->discard(attributes.items[i]);
    array_free(&attributes);
    --*s->expr->depth;
    return result;
}

static void skip_template_template_list(const CppExprParser *p) {
    if (!at_op(p, "<")) return;
    int angle = 0;
    do {
        const CppExprToken token = current(p);
        if (is_op(token, "<")) angle++;
        if (is_op(token, ">")) angle--;
        if (sv_eq_cstr(token.token.text, ">>")) angle -= 2;
        next(p);
    } while (!at_end(p) && angle > 0);
}

static CppNodeFields *template_parameter(const CppStmtParser *s) {
    const CppExprParser *p = s->expr;
    const CppPos start = current(p).start;
    const char *form;
    CppNodeFields *type = NULL;
    bool type_default = false;
    if (eat(p, CPP_LEX_KEYWORD, "template")) {
        skip_template_template_list(p);
        form = "template";
        if (!eat(p, CPP_LEX_KEYWORD, "class")) eat(p, CPP_LEX_KEYWORD, "typename");
    } else if (eat(p, CPP_LEX_KEYWORD, "class") || eat(p, CPP_LEX_KEYWORD, "typename")) {
        form = "type";
        type_default = true;
    } else {
        form = "non-type";
        type = specifier_type(s);
        if (!type) {
            // A constrained parameter may start with a concept name.
            const size_t after = cpp_scan_qualified_name(p->scan, p->template_names, *p->index);
            if (after > *p->index) *p->index = after;
        }
    }
    const bool variadic = eat_op(p, "...");
    const CppExprToken name = current(p);
    const bool named = name.token.kind == CPP_LEX_IDENT;
    if (named) next(p);
    CppNodeFields *param = p->make_node(p->context, CPP_NODE_TemplateParam, named ? name.token.text : (StrView){0},
                                        sv_from_cstr(form), NULL, 0);
    param->start = start;
    param->is_variadic = variadic;
    if (named) {
        param->name_pos = name.start;
        param->name_end = name.end;
    }
    if (type) kid(p, param, type);
    if (eat_op(p, "=")) {
        kid(p, param, type_default ? cpp_parse_type_id(p->statements, false) : cpp_parse_assignment(p));
    }
    return finish(p, param);
}

static CppNodeFields *template_declaration(const CppStmtParser *s, bool in_class, StrView access) {
    const CppExprParser *p = s->expr;
    const CppPos start = current(p).start;
    eat(p, CPP_LEX_KEYWORD, "export");
    next(p);  // template
    ARRAY(CppNodeFields *) params = {0};
    if (eat_op(p, "<")) {
        ++*p->no_greater;
        while (!at_end(p) && !at_op(p, ">")) {
            const CppExprToken token = current(p);
            if (token.token.kind == CPP_LEX_IDENT && sv_eq_cstr(token_at(p, *p->index + 1).token.text, "(") &&
                cpp_scan_macro_name(token.token.text)) {
                cpp_parse_consume_macro(p);
            } else {
                CppNodeFields *param = template_parameter(s);
                array_push(&params, param);
            }
            if (!eat_op(p, ",")) break;
        }
        if (!p->eat_template_close(p->context)) {
            cpp_parse_error(p, "expected-angle", SV_LIT("Expected '>' to close this template parameter list"));
        }
        --*p->no_greater;
    }
    cpp_parse_requires(p, false);

    CppNodeFields *node;
    bool wrapped = false;
    if (eat(p, CPP_LEX_KEYWORD, "concept")) {
        const CppExprToken name = current(p);
        const bool named = name.token.kind == CPP_LEX_IDENT;
        node = node_at(p, CPP_NODE_Concept, named ? name.token.text : (StrView){0}, start);
        if (named) {
            node->name_pos = name.start;
            node->name_end = name.end;
            next(p);
        }
        if (eat_op(p, "=")) kid(p, node, cpp_parse_assignment(p));
        eat_op(p, ";");
        finish(p, node);
    } else {
        node = cpp_parse_declaration(s, in_class, access);
        if (!node) {
            node = finish(p, node_at(p, CPP_NODE_TemplateDecl, (StrView){0}, start));
            wrapped = true;
        }
    }
    node->start = start;
    node->is_template = !wrapped;
    s->template_parameters(node, params.items, params.len, wrapped);
    array_free(&params);
    return node;
}

static CppNodeFields *tag_node(const CppStmtParser *s, CppNodeKind kind, StrView form, CppPos start,
                               const CppParsedName *name, StrView underlying_type) {
    const CppExprParser *p = s->expr;
    CppNodeFields *node = p->make_node(p->context, kind, str_view(&name->last), form, NULL, 0);
    node->start = start;
    node->name_pos = name->name_pos;
    node->name_end = name->name_end;
    s->tag_details(node, str_view(&name->spelled), underlying_type);
    return node;
}

static void class_bases(const CppStmtParser *s, CppNodeFields *node, StrView default_access) {
    const CppExprParser *p = s->expr;
    while (!at_end(p) && !at_op(p, "{")) {
        const CppPos start = current(p).start;
        StrView access = default_access;
        bool is_virtual = false;
        for (;;) {
            const CppExprToken modifier = current(p);
            if (is_kw(modifier, "public") || is_kw(modifier, "protected") || is_kw(modifier, "private")) {
                access = modifier.token.text;
            } else if (is_kw(modifier, "virtual")) {
                is_virtual = true;
            } else {
                break;
            }
            next(p);
        }
        CppParsedName name;
        cpp_parse_qualified_name(p, &name);
        const CppExprToken first = current(p);
        if (!name.valid && (is_kw(first, "decltype") || is_kw(first, "typename") || is_kw(first, "__typeof__"))) {
            const size_t type_start = *p->index;
            next(p);
            if (at_op(p, "(")) *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
            str_free(&name.spelled);
            name.spelled = cpp_scan_spell(p->scan, type_start, *p->index);
        }
        eat_op(p, "...");
        if (name.spelled.len) {
            CppNodeFields *base =
                p->make_node(p->context, CPP_NODE_BaseSpecifier, str_view(&name.spelled), access, NULL, 0);
            base->start = start;
            base->name_pos = name.name_pos;
            base->name_end = name.name_end;
            base->is_virtual = is_virtual;
            append(s, node, finish(p, base), CPP_STMT_BASE);
        } else {
            next(p);
        }
        cpp_parsed_name_free(&name);
        if (!eat_op(p, ",")) break;
    }
}

CppNodeFields *cpp_parse_class(const CppStmtParser *s) {
    const CppExprParser *p = s->expr;
    const CppExprToken start = current(p);
    const StrView form = start.token.text;
    const StrView access = sv_eq_cstr(form, "class") ? SV_LIT("private") : SV_LIT("public");
    next(p);
    cpp_parse_attributes(p, NULL, NULL);
    for (;;) {
        const CppExprToken name = current(p);
        if (name.token.kind != CPP_LEX_IDENT || !cpp_scan_macro_name(name.token.text)) break;
        const CppExprToken following = token_at(p, *p->index + 1);
        if (following.token.kind != CPP_LEX_IDENT && !sv_eq_cstr(following.token.text, "(")) break;
        cpp_parse_skip_macro(p);
    }
    CppParsedName name = {0};
    if (current(p).token.kind == CPP_LEX_IDENT) cpp_parse_qualified_name(p, &name);
    CppNodeFields *node = tag_node(s, CPP_NODE_Class, form, start.start, &name, (StrView){0});
    cpp_parsed_name_free(&name);
    eat(p, CPP_LEX_IDENT, "final");
    cpp_parse_attributes(p, NULL, NULL);
    if (eat_op(p, ":")) class_bases(s, node, access);
    if (eat_op(p, "{")) {
        node->is_definition = true;
        DeclarationBody body = {s, node};
        cpp_parse_declaration_seq(s, true, access, &body, append_declaration);
        if (!eat_op(p, "}")) {
            Str message = str_from(SV_LIT("Expected '}' to close this "));
            str_append(&message, form);
            cpp_parse_error(p, "expected-brace", str_view(&message));
            str_free(&message);
        }
    }
    return finish(p, node);
}

CppNodeFields *cpp_parse_enum(const CppStmtParser *s) {
    const CppExprParser *p = s->expr;
    const CppPos start = current(p).start;
    next(p);
    const bool scoped = eat(p, CPP_LEX_KEYWORD, "class") || eat(p, CPP_LEX_KEYWORD, "struct");
    cpp_parse_attributes(p, NULL, NULL);
    CppParsedName name = {0};
    if (current(p).token.kind == CPP_LEX_IDENT) cpp_parse_qualified_name(p, &name);
    Str underlying = {0};
    if (eat_op(p, ":")) {
        const size_t type_start = *p->index;
        CppNodeFields *type = specifier_type(s);
        if (type) s->discard(type);
        underlying = cpp_scan_spell(p->scan, type_start, *p->index);
    }
    CppNodeFields *node =
        tag_node(s, CPP_NODE_Enum, scoped ? SV_LIT("enum class") : SV_LIT("enum"), start, &name, str_view(&underlying));
    str_free(&underlying);
    cpp_parsed_name_free(&name);
    if (eat_op(p, "{")) {
        node->is_definition = true;
        while (!at_end(p) && !at_op(p, "}")) {
            cpp_parse_attributes(p, NULL, NULL);
            const CppExprToken item = current(p);
            next(p);
            if (item.token.kind != CPP_LEX_IDENT) continue;
            CppNodeFields *enumerator = node_at(p, CPP_NODE_Enumerator, item.token.text, item.start);
            enumerator->name_pos = item.start;
            enumerator->name_end = item.end;
            cpp_parse_attributes(p, NULL, NULL);
            if (eat_op(p, "=")) kid(p, enumerator, cpp_parse_assignment(p));
            append(s, node, finish(p, enumerator), CPP_STMT_BODY);
            if (!eat_op(p, ",")) break;
        }
        if (!eat_op(p, "}")) cpp_parse_error(p, "expected-brace", SV_LIT("Expected '}' to close this enum"));
    }
    return finish(p, node);
}

static bool specifier_modifier(const CppExprParser *p, StrView text, CppSpecifierFlags *f) {
    if (sv_eq_cstr(text, "typedef"))
        f->is_typedef = true;
    else if (sv_eq_cstr(text, "static"))
        f->is_static = true;
    else if (sv_eq_cstr(text, "extern"))
        f->is_extern = true;
    else if (sv_eq_cstr(text, "inline") || sv_eq_cstr(text, "__inline") || sv_eq_cstr(text, "__inline__"))
        f->is_inline = true;
    else if (sv_eq_cstr(text, "virtual"))
        f->is_virtual = true;
    else if (sv_eq_cstr(text, "explicit")) {
        f->is_explicit = true;
        next(p);
        if (at_op(p, "(")) *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
        return true;
    } else if (sv_eq_cstr(text, "constexpr") || sv_eq_cstr(text, "consteval") || sv_eq_cstr(text, "constinit")) {
        f->is_constexpr = true;
    } else if (sv_eq_cstr(text, "friend"))
        f->is_friend = true;
    else if (sv_eq_cstr(text, "mutable"))
        f->is_mutable = true;
    else if (sv_eq_cstr(text, "thread_local"))
        f->is_thread_local = true;
    else if (sv_eq_cstr(text, "const"))
        f->is_const = true;
    else if (!sv_eq_cstr(text, "volatile") && !sv_eq_cstr(text, "register") && !sv_eq_cstr(text, "__restrict") &&
             !sv_eq_cstr(text, "__restrict__") && !sv_eq_cstr(text, "__const") && !sv_eq_cstr(text, "__signed__") &&
             !sv_eq_cstr(text, "typename"))
        return false;
    next(p);
    return true;
}

// const and volatile can follow a complete type; these keywords cannot.
static bool post_type_impossible(StrView text) {
    static const char *const keywords[] = {
        "static",    "extern",  "inline",   "virtual",  "explicit",   "constexpr",    "consteval",
        "constinit", "mutable", "register", "typedef",  "friend",     "thread_local", "class",
        "struct",    "enum",    "union",    "__inline", "__inline__",
    };
    if (cpp_lex_fundamental_type(text)) return true;
    for (size_t i = 0; i < sizeof keywords / sizeof keywords[0]; i++) {
        if (sv_eq_cstr(text, keywords[i])) return true;
    }
    return false;
}

static bool declarator_follows(CppExprToken token) {
    const StrView text = token.token.text;
    return token.token.kind == CPP_LEX_IDENT || sv_eq_cstr(text, "*") || sv_eq_cstr(text, "&") ||
           sv_eq_cstr(text, "&&") || sv_eq_cstr(text, "::");
}

static bool macro_invocation_is_type(const CppExprParser *p) {
    size_t i = *p->index + 1;
    int nest = 0;
    for (; i < p->scan.count; i++) {
        const CppExprToken token = token_at(p, i);
        if (token.token.kind == CPP_LEX_END) break;
        if (sv_eq_cstr(token.token.text, "(")) nest++;
        if (sv_eq_cstr(token.token.text, ")") && --nest == 0) {
            i++;
            break;
        }
    }
    const CppExprToken after = token_at(p, i);
    return after.token.kind == CPP_LEX_KEYWORD || declarator_follows(after);
}

static bool scans_as_type(const CppExprParser *p, bool type_only) {
    const size_t start = *p->index;
    const size_t end = cpp_scan_qualified_name(p->scan, p->template_names, start);
    if (end == start) return false;
    for (size_t i = start; i < end; i++) {
        if (is_kw(token_at(p, i), "operator")) return false;
    }
    // A name followed by a parameter list may be a constructor or destructor.
    if (!type_only && sv_eq_cstr(token_at(p, end).token.text, "(")) {
        const StrView inside = token_at(p, end + 1).token.text;
        return sv_eq_cstr(inside, "*") || sv_eq_cstr(inside, "&") || sv_eq_cstr(inside, "(");
    }
    return true;
}

static void set_base(Str *base, StrView text) {
    str_clear(base);
    str_append(base, text);
}

void cpp_parse_specifiers(const CppStmtParser *s, bool type_only, CppSpecifierFlags *f, CppNodeFields **type,
                          CppNodeFields **embedded, void *context, CppAttributeSink sink) {
    const CppExprParser *p = s->expr;
    *f = (CppSpecifierFlags){.start = current(p).start};
    *type = NULL;
    *embedded = NULL;
    const size_t start = *p->index;
    size_t end = start;
    bool fundamental = false, macro_type = false;
    Str base = {0};
    StrList args = {0};
    for (;;) {
        cpp_parse_attributes(p, context, sink);
        const CppExprToken token = current(p);
        const StrView text = token.token.text;
        if (token.token.kind == CPP_LEX_KEYWORD) {
            if (specifier_modifier(p, text, f)) continue;
            const bool enumeration = sv_eq_cstr(text, "enum");
            if (enumeration || sv_eq_cstr(text, "class") || sv_eq_cstr(text, "struct") || sv_eq_cstr(text, "union")) {
                CppNodeFields *tag = enumeration ? cpp_parse_enum(s) : cpp_parse_class(s);
                set_base(&base, p->name(tag));
                end = *p->index;
                f->have_type = true;
                if (tag->is_definition) {
                    if (*embedded) s->discard(*embedded);
                    *embedded = tag;
                } else {
                    s->discard(tag);
                }
            } else if (sv_eq_cstr(text, "decltype") || sv_eq_cstr(text, "__typeof__") ||
                       sv_eq_cstr(text, "__decltype") || sv_eq_cstr(text, "__typeof")) {
                next(p);
                if (at_op(p, "(")) *p->index = cpp_scan_skip_balanced(p->scan, *p->index);
                set_base(&base, SV_LIT("decltype"));
                f->have_type = true;
                end = *p->index;
            } else if (cpp_lex_fundamental_type(text)) {
                if (f->have_type && !fundamental) str_clear(&base);
                fundamental = true;
                if (base.len) str_push(&base, ' ');
                str_append(&base, text);
                f->have_type = true;
                next(p);
                end = *p->index;
            } else {
                break;
            }
            continue;
        }
        const CppExprToken after = token_at(p, *p->index + 1);
        if (token.token.kind == CPP_LEX_IDENT && !f->have_type && sv_eq_cstr(after.token.text, "(") &&
            cpp_scan_macro_name(text) && macro_invocation_is_type(p)) {
            set_base(&base, text);
            cpp_parse_consume_macro(p);
            f->have_type = true;
            macro_type = true;
            end = *p->index;
            continue;
        }
        if (token.token.kind != CPP_LEX_IDENT && !is_op(token, "::") && !is_op(token, "~")) break;
        if (f->have_type &&
            (declarator_follows(after) || sv_eq_cstr(after.token.text, "~") || is_kw(after, "operator")) &&
            cpp_scan_macro_name(text)) {
            next(p);
            continue;
        }
        if (f->have_type) {
            if (!macro_type) break;
            const size_t next_name = cpp_scan_qualified_name(p->scan, p->template_names, *p->index);
            if (next_name == *p->index || !declarator_follows(token_at(p, next_name))) break;
            str_clear(&base);
            strlist_free(&args);
            f->have_type = false;
            macro_type = false;
        }
        if (!scans_as_type(p, type_only)) break;
        CppParsedName name;
        cpp_parse_qualified_name(p, &name);
        str_free(&base);
        base = name.spelled;
        name.spelled = (Str){0};
        strlist_free(&args);
        args = name.args;
        name.args = (StrList){0};
        f->have_type = true;
        macro_type = !name.qualifier.len && cpp_scan_macro_name(str_view(&name.last));
        cpp_parsed_name_free(&name);
        end = *p->index;
        const CppExprToken following = current(p);
        if (following.token.kind == CPP_LEX_KEYWORD && post_type_impossible(following.token.text)) {
            f->have_type = false;
            str_clear(&base);
            strlist_free(&args);
        }
    }
    if (end > start || f->have_type) {
        Str spelling = cpp_scan_spell(p->scan, start, end);
        *type = node_at(p, CPP_NODE_Type, str_view(&base), f->start);
        (*type)->end = token_at(p, end > start ? end - 1 : start).end;
        (*type)->is_const = f->is_const;
        s->type_details(*type, str_view(&spelling), str_view(&base), &args);
        str_free(&spelling);
    }
    str_free(&base);
    strlist_free(&args);
}

CppNodeFields *cpp_parse_unit(const CppStmtParser *s) {
    const CppExprParser *p = s->expr;
    CppNodeFields *unit = node_here(p, CPP_NODE_TranslationUnit);
    declaration_body(s, unit, false);
    // Consume an unmatched closer and resume, so later declarations still produce symbols.
    while (!at_end(p)) {
        Str message = str_from(SV_LIT("Unmatched '"));
        str_append(&message, current(p).token.text);
        str_push(&message, '\'');
        cpp_parse_error(p, "unbalanced-brace", str_view(&message));
        str_free(&message);
        next(p);
        declaration_body(s, unit, false);
    }
    unit->end = token_at(p, p->scan.count ? p->scan.count - 1 : 0).end;
    return unit;
}

void cpp_parse_brace_depth(const CppExprParser *p, int *lines, size_t count) {
    size_t line = 0;
    int depth = 0;
    for (size_t i = 0; i < p->scan.count && line < count; i++) {
        const CppExprToken token = token_at(p, i);
        if (token.token.kind == CPP_LEX_END) break;
        while (line < count && (int)line <= token.start.line) lines[line++] = depth;
        if (token.from_macro) continue;
        if (is_op(token, "{")) depth++;
        if (is_op(token, "}") && depth > 0) depth--;
    }
    while (line < count) lines[line++] = depth;
}
