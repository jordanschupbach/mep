// The embedded JS engine's recursive-descent/precedence-climbing parser
// and its AST (see js_engine_internal.h). Not the acorn port (js_parse.c):
// this one builds the tree the tree-walking interpreter runs.

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "base/mem.h"
#include "js_engine_internal.h"

_Thread_local const Str *g_js_parse_source = NULL;
_Thread_local int g_js_parse_pos = 0;
_Thread_local JsAstPool *g_js_ast_pool = NULL;

// ---------------------------------------------------------------------
// AST nodes
// ---------------------------------------------------------------------

static void pool_push_node(JsAstPool *pool, JsAst *n) {
    if (pool->nnodes == pool->nodes_cap) {
        pool->nodes_cap = pool->nodes_cap ? pool->nodes_cap * 2 : 256;
        pool->nodes = (JsAst **)xrealloc(pool->nodes, pool->nodes_cap * sizeof(JsAst *));
    }
    pool->nodes[pool->nnodes++] = n;
}

static void pool_push_pattern(JsAstPool *pool, JsPattern *p) {
    if (pool->npatterns == pool->patterns_cap) {
        pool->patterns_cap = pool->patterns_cap ? pool->patterns_cap * 2 : 32;
        pool->patterns = (JsPattern **)xrealloc(pool->patterns, pool->patterns_cap * sizeof(JsPattern *));
    }
    pool->patterns[pool->npatterns++] = p;
}

/**
 * @brief An AST node of the given kind, every other field at its default, stamped with where the parser is.
 */
static JsAst *node_new(JsAstKind kind) {
    JsAst *n = (JsAst *)xcalloc(1, sizeof(JsAst));
    n->kind = kind;
    n->source = g_js_parse_source;
    n->pos = g_js_parse_pos;
    pool_push_node(g_js_ast_pool, n);
    return n;
}

static JsPattern *pattern_new(void) {
    JsPattern *p = (JsPattern *)xcalloc(1, sizeof(JsPattern));
    p->kind = PAT_IDENT;
    pool_push_pattern(g_js_ast_pool, p);
    return p;
}

static void named_list_free(JsAstNamedList *l) {
    for (size_t i = 0; i < l->len; i++) str_free(&l->items[i].name);
    array_free(l);
}

static void node_free(JsAst *n) {
    for (size_t i = 0; i < n->module_imports.len; i++) {
        str_free(&n->module_imports.items[i].specifier);
        str_free(&n->module_imports.items[i].imported);
        str_free(&n->module_imports.items[i].local);
    }
    array_free(&n->module_imports);
    for (size_t i = 0; i < n->module_exports.len; i++) {
        str_free(&n->module_exports.items[i].exported);
        str_free(&n->module_exports.items[i].local);
        str_free(&n->module_exports.items[i].from_specifier);
        str_free(&n->module_exports.items[i].from_name);
    }
    array_free(&n->module_exports);
    array_free(&n->declarator_order);
    str_free(&n->str);
    array_free(&n->is_expr_part);
    strlist_free(&n->template_texts);
    array_free(&n->template_exprs);
    array_free(&n->elements);
    array_free(&n->element_spread);
    named_list_free(&n->obj_props);
    array_free(&n->obj_prop_key_exprs);
    array_free(&n->obj_prop_spread);
    array_free(&n->obj_prop_accessor);
    str_free(&n->name);
    str_free(&n->op);
    str_free(&n->prop_name);
    array_free(&n->args);
    array_free(&n->arg_spread);
    strlist_free(&n->params);
    array_free(&n->param_defaults);
    array_free(&n->param_patterns);
    str_free(&n->rest_param);
    array_free(&n->body);
    strlist_free(&n->hoisted_vars);
    named_list_free(&n->declarators);
    array_free(&n->pattern_declarators);
    for (size_t i = 0; i < n->switch_cases.len; i++) array_free(&n->switch_cases.items[i].body);
    array_free(&n->switch_cases);
    strlist_free(&n->class_method_names);
    array_free(&n->class_method_static);
    array_free(&n->class_method_accessor);
    strlist_free(&n->class_private_fields);
    array_free(&n->class_private_initializers);
    named_list_free(&n->class_static_fields);
    named_list_free(&n->class_instance_fields);
    free(n);
}

static void pattern_free(JsPattern *p) {
    str_free(&p->name);
    array_free(&p->elements);
    for (size_t i = 0; i < p->properties.len; i++) str_free(&p->properties.items[i].name);
    array_free(&p->properties);
    free(p);
}

void js_ast_pool_free(JsAstPool *pool) {
    for (size_t i = 0; i < pool->nnodes; i++) node_free(pool->nodes[i]);
    for (size_t i = 0; i < pool->npatterns; i++) pattern_free(pool->patterns[i]);
    free(pool->nodes);
    free(pool->patterns);
    memset(pool, 0, sizeof *pool);
}

static void named_push(JsAstNamedList *l, StrView name, JsAst *node) {
    JsAstNamed e;
    e.name = str_from(name);
    e.node = node;
    array_push(l, e);
}

// ---------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------

struct JsParser {
    JsLexer lex;
    JsToken cur;
    bool ok;
    Str error;
    JsAst *program;    // where import/export declarations are recorded
    bool strict_mode;  // inside "use strict" code or a module
    // Set while parsing a for-loop's init clause, where a bare `in` belongs
    // to the for-in header rather than being the relational operator.
    bool no_in;
    // Whether the function body being parsed mentioned `arguments`
    // (saved/restored around each non-arrow function by parse_params_and_body).
    bool saw_arguments;
};

/**
 * @brief A parser over the given source, primed with the first token.
 */
JsParser *js_parser_new(StrView src) {
    JsParser *p = (JsParser *)xcalloc(1, sizeof(JsParser));
    js_lex_init(&p->lex, src);
    p->ok = true;
    js_lex_next(&p->lex, &p->cur);
    return p;
}

void js_parser_free(JsParser *p) {
    if (!p) return;
    js_lex_free(&p->lex);
    js_token_free(&p->cur);
    str_free(&p->error);
    free(p);
}

bool js_parser_ok(const JsParser *p) { return p->ok; }
void js_parser_set_strict(JsParser *p) { p->strict_mode = true; }
const Str *js_parser_error(const JsParser *p) { return &p->error; }

/** @brief Consumes the current token and lexes the next one into `cur`. */
static void advance(JsParser *p) {
    js_lex_next(&p->lex, &p->cur);
    g_js_parse_pos = p->cur.pos;
}

static bool check(const JsParser *p, JsTok t) { return p->cur.type == t; }

static bool text_is(const JsParser *p, const char *word) { return sv_eq_cstr(str_view(&p->cur.text), word); }

/** @brief True at the contextual keyword `of` (for...of); everywhere else `of` is a plain identifier. */
static bool is_of(const JsParser *p) { return p->cur.type == TOK_IDENT && text_is(p, "of"); }

/**
 * @brief Records a parse failure, keeping only the first one encountered.
 */
static void fail_sv(JsParser *p, StrView msg) {
    if (p->ok) {
        p->ok = false;
        // Where, and what the source looks like there: minified bundles
        // are one long line, so the excerpt matters more than the numbers.
        const Str *src = &p->lex.src;
        size_t at = (size_t)(p->cur.pos > 0 ? p->cur.pos : 0);
        if (at > src->len) at = src->len;
        size_t line = 1, column = 1;
        for (size_t k = 0; k < at; ++k) {
            if (src->ptr[k] == '\n') {
                ++line;
                column = 1;
            } else
                ++column;
        }
        size_t from = at > 30 ? at - 30 : 0;
        size_t count = (at > 30 ? 30 : at) + 40;
        if (from + count > src->len) count = src->len - from;
        Str excerpt = str_from(sv_make(src->ptr ? src->ptr + from : "", count));
        for (size_t k = 0; k < excerpt.len; k++)
            if (excerpt.ptr[k] == '\n' || excerpt.ptr[k] == '\r' || excerpt.ptr[k] == '\t') excerpt.ptr[k] = ' ';
        str_clear(&p->error);
        str_append(&p->error, msg);
        str_appendf(&p->error, " at %zu:%zu near `", line, column);
        str_append(&p->error, str_view(&excerpt));
        str_push(&p->error, '`');
        str_free(&excerpt);
    }
}

static void fail(JsParser *p, const char *msg) { fail_sv(p, sv_from_cstr(msg)); }
static void fail_str(JsParser *p, const Str *msg) { fail_sv(p, str_view(msg)); }

/** @brief Consumes the current token if it matches the given type. */
static bool match(JsParser *p, JsTok t) {
    if (p->cur.type == t) {
        advance(p);
        return true;
    }
    return false;
}

/** @brief Consumes the current token if it matches, else records "expected <what>". */
static void expect(JsParser *p, JsTok t, const char *what) {
    if (!match(p, t)) {
        Str msg = STR_INIT;
        str_append_cstr(&msg, "expected ");
        str_append_cstr(&msg, what);
        fail_str(p, &msg);
        str_free(&msg);
    }
}

// A snapshot of the lexer position and current token, for speculative parses.
typedef struct Save {
    size_t i;
    JsToken cur;
} Save;

static Save save_state(const JsParser *p) {
    Save s;
    memset(&s, 0, sizeof s);
    s.i = p->lex.i;
    js_token_copy(&s.cur, &p->cur);
    return s;
}

// Rewinds to `s` (and frees it); like the C++, g_js_parse_pos is left alone.
static void restore_state(JsParser *p, Save *s) {
    p->lex.i = s->i;
    js_token_copy(&p->cur, &s->cur);
    js_lex_sync_after(&p->lex, &p->cur);
    js_token_free(&s->cur);
}

static JsAst *parse_statement(JsParser *p);
static JsAst *parse_expression(JsParser *p);
static JsAst *parse_assign_expr(JsParser *p);
static JsAst *parse_call_or_member(JsParser *p);
static JsAst *parse_primary(JsParser *p);
static JsAst *parse_template_literal(JsParser *p);
static JsAst *parse_method(JsParser *p, StrView name, bool is_async, bool is_generator);
static bool is_word(const JsParser *p);

/**
 * @brief Parses a whole program: a sequence of statements until end of input.
 */
JsAst *js_parser_parse_program(JsParser *p) {
    JsAst *prog = node_new(AST_PROGRAM);
    p->program = prog;
    if (check(p, TOK_STR) && text_is(p, "use strict")) p->strict_mode = true;
    while (p->ok && !check(p, TOK_END)) {
        JsAst *stmt = parse_statement(p);
        array_push(&prog->body, stmt);
        if (!p->ok) break;
    }
    p->program = NULL;
    return prog;
}

/** @brief At a `{`: whether the block opens with the "use strict" directive. */
static bool body_starts_strict(JsParser *p) {
    if (!check(p, TOK_LBRACE)) return false;
    Save s = save_state(p);
    advance(p);
    const bool directive = check(p, TOK_STR) && text_is(p, "use strict");
    restore_state(p, &s);
    g_js_parse_pos = p->cur.pos;
    return directive;
}

/** @brief Whether the token after the current one has the given type (nothing is consumed). */
static bool peek_is(JsParser *p, JsTok type) {
    Save s = save_state(p);
    advance(p);
    const bool matches = check(p, type);
    restore_state(p, &s);
    g_js_parse_pos = p->cur.pos;
    return matches;
}

static bool is_word_named(const JsParser *p, const char *word) { return p->cur.type == TOK_IDENT && text_is(p, word); }

// The type of the token after the current one, scanned straight off the
// lexer (no g_js_parse_pos update), then rewound.
static JsTok next_token_type(JsParser *p) {
    const size_t save_i = p->lex.i;
    JsToken next;
    memset(&next, 0, sizeof next);
    js_lex_next(&p->lex, &next);
    JsTok type = next.type;
    js_token_free(&next);
    p->lex.i = save_i;
    js_lex_sync_after(&p->lex, &p->cur);
    return type;
}

/** @brief A module-level name in an import/export list: any word, or (for `export { x as "y" }`) a string. */
static Str parse_module_name(JsParser *p) {
    if (!is_word(p) && !check(p, TOK_STR)) {
        fail(p, "expected a binding name");
        return str_from_cstr("");
    }
    Str name = str_from(str_view(&p->cur.text));
    advance(p);
    return name;
}

static Str parse_from_clause(JsParser *p) {
    if (!is_word_named(p, "from")) {
        fail(p, "expected 'from'");
        return str_from_cstr("");
    }
    advance(p);
    if (!check(p, TOK_STR)) {
        fail(p, "expected a module specifier string");
        return str_from_cstr("");
    }
    Str specifier = str_from(str_view(&p->cur.text));
    advance(p);
    // import attributes (`with { type: "json" }`) are accepted and ignored
    if (is_word_named(p, "with") || is_word_named(p, "assert")) {
        advance(p);
        if (check(p, TOK_LBRACE)) {
            int depth = 0;
            do {
                if (check(p, TOK_LBRACE)) depth++;
                if (check(p, TOK_RBRACE)) depth--;
                advance(p);
            } while (p->ok && depth > 0 && !check(p, TOK_END));
        }
    }
    return specifier;
}

static void import_push(JsModuleImportList *l, StrView specifier, StrView imported, Str local_taken) {
    JsModuleImport e;
    e.specifier = str_from(specifier);
    e.imported = str_from(imported);
    e.local = local_taken;
    array_push(l, e);
}

// import defaultName, { a, b as c } from 'm';  import * as ns from 'm';  import 'm';
static JsAst *parse_import_decl(JsParser *p) {
    advance(p);  // import
    JsAst *n = node_new(AST_IMPORT_DECL);
    JsModuleImportList found = ARRAY_INIT;
    if (check(p, TOK_STR)) {
        import_push(&found, str_view(&p->cur.text), SV_LIT(""), str_from_cstr(""));
        advance(p);
    } else {
        if (is_word(p) && !check(p, TOK_LBRACE) && !check(p, TOK_STAR)) {
            import_push(&found, SV_LIT(""), SV_LIT("default"), str_from(str_view(&p->cur.text)));
            advance(p);
            match(p, TOK_COMMA);
        }
        if (check(p, TOK_STAR)) {
            advance(p);
            if (!is_word_named(p, "as")) fail(p, "expected 'as' after import *");
            else advance(p);
            import_push(&found, SV_LIT(""), SV_LIT("*"), parse_module_name(p));
        } else if (check(p, TOK_LBRACE)) {
            advance(p);
            while (p->ok && !check(p, TOK_RBRACE) && !check(p, TOK_END)) {
                Str imported = parse_module_name(p);
                Str local = str_from(str_view(&imported));
                if (is_word_named(p, "as")) {
                    advance(p);
                    str_free(&local);
                    local = parse_module_name(p);
                }
                import_push(&found, SV_LIT(""), str_view(&imported), local);
                str_free(&imported);
                if (!match(p, TOK_COMMA)) break;
            }
            expect(p, TOK_RBRACE, "'}'");
        }
        Str specifier = parse_from_clause(p);
        for (size_t i = 0; i < found.len; i++) str_set(&found.items[i].specifier, str_view(&specifier));
        str_free(&specifier);
    }
    match(p, TOK_SEMICOLON);
    if (p->program) {
        for (size_t i = 0; i < found.len; i++) array_push(&p->program->module_imports, found.items[i]);
    } else {
        for (size_t i = 0; i < found.len; i++) {
            str_free(&found.items[i].specifier);
            str_free(&found.items[i].imported);
            str_free(&found.items[i].local);
        }
    }
    array_free(&found);
    return n;
}

static void record_export(JsParser *p, StrView exported, StrView local, StrView from_specifier, StrView from_name) {
    if (!p->program) return;
    JsModuleExport e;
    e.exported = str_from(exported);
    e.local = str_from(local);
    e.from_specifier = str_from(from_specifier);
    e.from_name = str_from(from_name);
    array_push(&p->program->module_exports, e);
}

static void collect_binding_names(const JsPattern *pattern, StrList *out) {
    if (pattern->kind == PAT_IDENT) {
        strlist_push(out, str_view(&pattern->name));
        return;
    }
    for (size_t i = 0; i < pattern->elements.len; i++)
        if (pattern->elements.items[i]) collect_binding_names(pattern->elements.items[i], out);
    for (size_t i = 0; i < pattern->properties.len; i++)
        if (pattern->properties.items[i].pattern) collect_binding_names(pattern->properties.items[i].pattern, out);
    if (pattern->rest) collect_binding_names(pattern->rest, out);
}

// export const/let/var/function/class ...;  export default ...;  export { a, b as c } [from 'm'];  export * [as ns] from 'm';
static JsAst *parse_export_decl(JsParser *p) {
    advance(p);  // export
    if (check(p, TOK_STAR)) {
        advance(p);
        Str as_name = STR_INIT;
        if (is_word_named(p, "as")) {
            advance(p);
            as_name = parse_module_name(p);
        }
        Str specifier = parse_from_clause(p);
        match(p, TOK_SEMICOLON);
        if (!as_name.len) record_export(p, SV_LIT("*"), SV_LIT(""), str_view(&specifier), SV_LIT(""));
        else record_export(p, str_view(&as_name), SV_LIT(""), str_view(&specifier), SV_LIT("*"));
        str_free(&as_name);
        str_free(&specifier);
        return node_new(AST_IMPORT_DECL);
    }
    if (check(p, TOK_LBRACE)) {
        advance(p);
        StrList locals = {0}, exporteds = {0};
        while (p->ok && !check(p, TOK_RBRACE) && !check(p, TOK_END)) {
            Str local = parse_module_name(p);
            Str exported = str_from(str_view(&local));
            if (is_word_named(p, "as")) {
                advance(p);
                str_free(&exported);
                exported = parse_module_name(p);
            }
            strlist_push(&locals, str_view(&local));
            strlist_push(&exporteds, str_view(&exported));
            str_free(&local);
            str_free(&exported);
            if (!match(p, TOK_COMMA)) break;
        }
        expect(p, TOK_RBRACE, "'}'");
        Str specifier = STR_INIT;
        if (is_word_named(p, "from")) specifier = parse_from_clause(p);
        match(p, TOK_SEMICOLON);
        for (size_t i = 0; i < locals.len; i++) {
            if (!specifier.len) record_export(p, str_view(&exporteds.items[i]), str_view(&locals.items[i]), SV_LIT(""), SV_LIT(""));
            else record_export(p, str_view(&exporteds.items[i]), SV_LIT(""), str_view(&specifier), str_view(&locals.items[i]));
        }
        strlist_free(&locals);
        strlist_free(&exporteds);
        str_free(&specifier);
        return node_new(AST_IMPORT_DECL);
    }
    if (check(p, TOK_KW_DEFAULT)) {
        advance(p);
        // A named function/class is a declaration that also becomes the default export.
        const bool async_function = check(p, TOK_KW_ASYNC) && peek_is(p, TOK_KW_FUNCTION);
        if ((check(p, TOK_KW_FUNCTION) && (peek_is(p, TOK_IDENT) || peek_is(p, TOK_STAR))) || (check(p, TOK_KW_CLASS) && peek_is(p, TOK_IDENT)) ||
            async_function) {
            JsAst *declaration = parse_statement(p);
            if (declaration->name.len) {
                record_export(p, SV_LIT("default"), str_view(&declaration->name), SV_LIT(""), SV_LIT(""));
                return declaration;
            }
            fail(p, "export default declaration needs a name here");
            return declaration;
        }
        JsAst *n = node_new(AST_EXPORT_DEFAULT);
        n->a = parse_assign_expr(p);
        match(p, TOK_SEMICOLON);
        record_export(p, SV_LIT("default"), SV_LIT("*default*"), SV_LIT(""), SV_LIT(""));
        return n;
    }
    JsAst *declaration = parse_statement(p);
    if (declaration->kind == AST_VAR_DECL) {
        for (size_t i = 0; i < declaration->declarators.len; i++) {
            StrView name = str_view(&declaration->declarators.items[i].name);
            record_export(p, name, name, SV_LIT(""), SV_LIT(""));
        }
        for (size_t i = 0; i < declaration->pattern_declarators.len; i++) {
            StrList names = {0};
            if (declaration->pattern_declarators.items[i].pattern) collect_binding_names(declaration->pattern_declarators.items[i].pattern, &names);
            for (size_t k = 0; k < names.len; k++) record_export(p, str_view(&names.items[k]), str_view(&names.items[k]), SV_LIT(""), SV_LIT(""));
            strlist_free(&names);
        }
    } else if (declaration->name.len) {
        record_export(p, str_view(&declaration->name), str_view(&declaration->name), SV_LIT(""), SV_LIT(""));
    } else {
        fail(p, "unsupported export declaration");
    }
    return declaration;
}

/**
 * @brief Parses a brace-delimited statement list: `{` stmt* `}`.
 */
static JsAst *parse_block(JsParser *p) {
    expect(p, TOK_LBRACE, "'{'");
    JsAst *blk = node_new(AST_BLOCK);
    while (p->ok && !check(p, TOK_RBRACE) && !check(p, TOK_END)) {
        JsAst *stmt = parse_statement(p);
        array_push(&blk->body, stmt);
    }
    expect(p, TOK_RBRACE, "'}'");
    return blk;
}

static JsAst *parse_var_decl(JsParser *p);
static JsAst *parse_function_decl(JsParser *p);
static JsAst *parse_class_decl(JsParser *p);
static JsAst *parse_if(JsParser *p);
static JsAst *parse_while(JsParser *p);
static JsAst *parse_for(JsParser *p);
static JsAst *parse_switch(JsParser *p);
static JsAst *parse_try(JsParser *p);

/**
 * @brief Parses a single statement, dispatching on the current token to the right statement-kind parser
 * (block, empty, var decl, function decl, if, while, for, return, break, continue, or an expression
 * statement as the fallback).
 */
static JsAst *parse_statement(JsParser *p) {
    if (!p->ok) return node_new(AST_BLOCK);
    if (check(p, TOK_LBRACE)) return parse_block(p);
    if (check(p, TOK_SEMICOLON)) {
        advance(p);
        return node_new(AST_BLOCK);  // empty statement, represented as an empty block
    }
    if (check(p, TOK_KW_VAR) || check(p, TOK_KW_LET) || check(p, TOK_KW_CONST)) return parse_var_decl(p);
    if (check(p, TOK_KW_FUNCTION)) return parse_function_decl(p);
    // `import`/`export` declarations; `import(...)` and `import.meta` are expressions.
    if (is_word_named(p, "import") && !peek_is(p, TOK_LPAREN) && !peek_is(p, TOK_DOT)) return parse_import_decl(p);
    if (is_word_named(p, "export") && (peek_is(p, TOK_LBRACE) || peek_is(p, TOK_STAR) || peek_is(p, TOK_KW_DEFAULT) || peek_is(p, TOK_KW_VAR) ||
                                       peek_is(p, TOK_KW_LET) || peek_is(p, TOK_KW_CONST) || peek_is(p, TOK_KW_FUNCTION) || peek_is(p, TOK_KW_CLASS) ||
                                       peek_is(p, TOK_KW_ASYNC)))
        return parse_export_decl(p);
    if (check(p, TOK_KW_ASYNC)) {
        Save s = save_state(p);
        advance(p);
        if (check(p, TOK_KW_FUNCTION)) {
            js_token_free(&s.cur);
            JsAst *function = parse_function_decl(p);
            function->is_async = true;
            return function;
        }
        restore_state(p, &s);
    }
    if (check(p, TOK_KW_CLASS)) return parse_class_decl(p);
    if (check(p, TOK_KW_IF)) return parse_if(p);
    if (check(p, TOK_KW_WHILE)) return parse_while(p);
    if (check(p, TOK_KW_DO)) {
        advance(p);
        JsAst *n = node_new(AST_DO_WHILE);
        n->then_branch = parse_statement(p);
        expect(p, TOK_KW_WHILE, "'while' after do body");
        expect(p, TOK_LPAREN, "'('");
        n->cond = parse_expression(p);
        expect(p, TOK_RPAREN, "')'");
        match(p, TOK_SEMICOLON);
        return n;
    }
    if (check(p, TOK_KW_DEBUGGER)) {
        advance(p);
        match(p, TOK_SEMICOLON);
        return node_new(AST_BLOCK);
    }
    if (check(p, TOK_KW_FOR)) return parse_for(p);
    if (check(p, TOK_KW_SWITCH)) return parse_switch(p);
    if (check(p, TOK_KW_TRY)) return parse_try(p);
    if (check(p, TOK_KW_THROW)) {
        advance(p);
        JsAst *n = node_new(AST_THROW);
        n->a = parse_expression(p);
        match(p, TOK_SEMICOLON);
        return n;
    }
    if (check(p, TOK_KW_RETURN)) {
        advance(p);
        JsAst *n = node_new(AST_RETURN);
        // `return` followed by a line break returns undefined (automatic semicolon insertion).
        if (!check(p, TOK_SEMICOLON) && !check(p, TOK_RBRACE) && !check(p, TOK_END) && !p->lex.newline_before) n->a = parse_expression(p);
        match(p, TOK_SEMICOLON);
        return n;
    }
    if (check(p, TOK_KW_BREAK) || check(p, TOK_KW_CONTINUE)) {
        const bool is_break = check(p, TOK_KW_BREAK);
        advance(p);
        Str label = STR_INIT;
        if (check(p, TOK_IDENT) && !p->lex.newline_before) {
            label = str_from(str_view(&p->cur.text));
            advance(p);
        }
        match(p, TOK_SEMICOLON);
        JsAst *n = node_new(is_break ? AST_BREAK : AST_CONTINUE);
        n->name = label;
        return n;
    }
    if (check(p, TOK_IDENT)) {
        if (next_token_type(p) == TOK_COLON) {
            Str label = str_from(str_view(&p->cur.text));
            advance(p);
            expect(p, TOK_COLON, "':'");
            JsAst *target = parse_statement(p);
            if (target->kind == AST_FOR || target->kind == AST_WHILE || target->kind == AST_DO_WHILE) {
                str_free(&target->name);
                target->name = label;
                return target;
            }
            JsAst *n = node_new(AST_LABEL);
            n->name = label;
            n->then_branch = target;
            return n;
        }
    }
    JsAst *n = node_new(AST_EXPR_STMT);
    n->a = parse_expression(p);
    match(p, TOK_SEMICOLON);
    return n;
}

static JsAst *parse_try(JsParser *p) {
    expect(p, TOK_KW_TRY, "'try'");
    JsAst *n = node_new(AST_TRY);
    n->then_branch = parse_block(p);
    if (match(p, TOK_KW_CATCH)) {
        if (match(p, TOK_LPAREN)) {
            if (!check(p, TOK_IDENT)) fail(p, "expected catch binding");
            else {
                str_set(&n->name, str_view(&p->cur.text));
                advance(p);
            }
            expect(p, TOK_RPAREN, "')' after catch binding");
        }
        n->else_branch = parse_block(p);
    }
    if (match(p, TOK_KW_FINALLY)) n->c = parse_block(p);
    if (!n->else_branch && !n->c) fail(p, "try requires catch or finally");
    return n;
}

static JsPattern *parse_binding_pattern(JsParser *p) {
    JsPattern *pattern = pattern_new();
    if (check(p, TOK_IDENT)) {
        pattern->kind = PAT_IDENT;
        str_set(&pattern->name, str_view(&p->cur.text));
        advance(p);
        return pattern;
    }
    if (match(p, TOK_LBRACKET)) {
        pattern->kind = PAT_ARRAY;
        while (p->ok && !check(p, TOK_RBRACKET)) {
            if (match(p, TOK_COMMA)) {
                JsPattern *hole = NULL;
                array_push(&pattern->elements, hole);
                continue;
            }
            if (match(p, TOK_ELLIPSIS)) {
                pattern->rest = parse_binding_pattern(p);
                break;
            }
            JsPattern *element = parse_binding_pattern(p);
            if (match(p, TOK_ASSIGN)) element->default_value = parse_assign_expr(p);
            array_push(&pattern->elements, element);
            if (!match(p, TOK_COMMA)) break;
        }
        expect(p, TOK_RBRACKET, "']'");
        return pattern;
    }
    if (match(p, TOK_LBRACE)) {
        pattern->kind = PAT_OBJECT;
        while (p->ok && !check(p, TOK_RBRACE)) {
            if (match(p, TOK_ELLIPSIS)) {
                pattern->rest = parse_binding_pattern(p);
                break;
            }
            if (!is_word(p) && !check(p, TOK_STR) && !check(p, TOK_NUM)) {
                fail(p, "expected property key in binding pattern");
                break;
            }
            Str key = STR_INIT;
            if (check(p, TOK_NUM)) js_number_append(&key, p->cur.num);
            else key = str_from(str_view(&p->cur.text));
            advance(p);
            JsPattern *value;
            if (match(p, TOK_COLON)) value = parse_binding_pattern(p);
            else {
                value = pattern_new();
                value->kind = PAT_IDENT;
                str_set(&value->name, str_view(&key));
            }
            if (match(p, TOK_ASSIGN)) value->default_value = parse_assign_expr(p);
            JsPatternNamed entry;
            entry.name = key;
            entry.pattern = value;
            array_push(&pattern->properties, entry);
            if (!match(p, TOK_COMMA)) break;
        }
        expect(p, TOK_RBRACE, "'}'");
        return pattern;
    }
    fail(p, "expected binding pattern");
    return pattern;
}

static void pattern_decl_push(JsAst *n, JsPattern *pattern, JsAst *init) {
    JsPatternInit e;
    e.pattern = pattern;
    e.init = init;
    array_push(&n->pattern_declarators, e);
}

/**
 * @brief Parses a var/let/const declaration statement, including identifiers and array/object binding patterns.
 */
static JsAst *parse_var_decl(JsParser *p) {
    const bool is_var = check(p, TOK_KW_VAR);
    advance(p);  // var/let/const
    JsAst *n = node_new(AST_VAR_DECL);
    n->boolean = is_var;  // true: function-scoped `var`; false: block-scoped let/const
    for (;;) {
        if (check(p, TOK_LBRACKET) || check(p, TOK_LBRACE)) {
            JsPattern *pattern = parse_binding_pattern(p);
            JsAst *init = NULL;
            if (match(p, TOK_ASSIGN)) init = parse_assign_expr(p);
            pattern_decl_push(n, pattern, init);
            array_push(&n->declarator_order, true);
        } else if (check(p, TOK_IDENT)) {
            Str name = str_from(str_view(&p->cur.text));
            advance(p);
            JsAst *init = NULL;
            if (match(p, TOK_ASSIGN)) init = parse_assign_expr(p);
            named_push(&n->declarators, str_view(&name), init);
            str_free(&name);
            array_push(&n->declarator_order, false);
        } else {
            fail(p, "expected identifier or binding pattern in declaration");
            break;
        }
        if (!match(p, TOK_COMMA)) break;
    }
    match(p, TOK_SEMICOLON);
    return n;
}

static void parse_params_and_body(JsParser *p, JsAst *n);

/**
 * @brief Parses a named function declaration: `function name(params) { body }`.
 */
static JsAst *parse_function_decl(JsParser *p) {
    advance(p);  // function
    JsAst *n = node_new(AST_FUNCTION_DECL);
    n->is_generator = match(p, TOK_STAR);
    if (check(p, TOK_IDENT)) {
        str_set(&n->name, str_view(&p->cur.text));
        advance(p);
    } else {
        fail(p, "expected function name");
    }
    parse_params_and_body(p, n);
    return n;
}

static bool next_starts_member(JsParser *p) {
    JsTok next = next_token_type(p);
    return next != TOK_LPAREN && next != TOK_ASSIGN && next != TOK_SEMICOLON && next != TOK_RBRACE;
}

static JsAst *parse_class_decl(JsParser *p) {
    advance(p);  // class
    JsAst *n = node_new(AST_CLASS);
    // The name is optional: `var A = class { ... }` / `class extends B {}`.
    if (check(p, TOK_IDENT)) {
        str_set(&n->name, str_view(&p->cur.text));
        advance(p);
    }
    if (match(p, TOK_KW_EXTENDS)) n->a = parse_call_or_member(p);
    expect(p, TOK_LBRACE, "'{'");
    while (p->ok && !check(p, TOK_RBRACE)) {
        if (match(p, TOK_SEMICOLON)) continue;
        if (check(p, TOK_PRIVATE_IDENT)) {
            Str private_name = str_from(str_view(&p->cur.text));
            advance(p);
            if (check(p, TOK_LPAREN)) {
                // A private method: stored like a private field holding the function.
                strlist_push(&n->class_private_fields, str_view(&private_name));
                JsAst *method = parse_method(p, str_view(&private_name), false, false);
                array_push(&n->class_private_initializers, method);
                str_free(&private_name);
                continue;
            }
            strlist_push(&n->class_private_fields, str_view(&private_name));
            str_free(&private_name);
            JsAst *init = NULL;
            if (match(p, TOK_ASSIGN)) init = parse_assign_expr(p);
            array_push(&n->class_private_initializers, init);
            match(p, TOK_SEMICOLON);
            continue;
        }
        bool is_static = false, is_async = false, is_generator = false;
        if (check(p, TOK_IDENT) && text_is(p, "static") && next_starts_member(p)) {
            is_static = true;
            advance(p);
        }
        if (check(p, TOK_KW_ASYNC) && next_starts_member(p)) {
            is_async = true;
            advance(p);
        }
        if (match(p, TOK_STAR)) is_generator = true;
        int accessor = 0;
        if (check(p, TOK_IDENT) && (text_is(p, "get") || text_is(p, "set")) && next_starts_member(p)) {
            accessor = text_is(p, "get") ? 1 : 2;
            advance(p);
        }
        Str member_name = STR_INIT;
        if (is_word(p) || check(p, TOK_STR)) member_name = str_from(str_view(&p->cur.text));
        else if (check(p, TOK_NUM)) js_number_append(&member_name, p->cur.num);
        else {
            fail(p, "expected class member name");
            break;
        }
        advance(p);
        if (!check(p, TOK_LPAREN)) {
            // A field: `x = 1;`, `x;`, `static y = 2;`.
            JsAst *init = NULL;
            if (match(p, TOK_ASSIGN)) init = parse_assign_expr(p);
            match(p, TOK_SEMICOLON);
            JsAstNamed field;
            field.name = member_name;
            field.node = init;
            if (is_static) array_push(&n->class_static_fields, field);
            else array_push(&n->class_instance_fields, field);
            continue;
        }
        JsAst *method = parse_method(p, str_view(&member_name), is_async, is_generator);
        array_push(&n->body, method);
        strlist_push(&n->class_method_names, str_view(&member_name));
        str_free(&member_name);
        array_push(&n->class_method_static, is_static);
        array_push(&n->class_method_accessor, accessor);
    }
    expect(p, TOK_RBRACE, "'}'");
    return n;
}

/**
 * @brief Parses a parenthesized parameter list followed by a brace-delimited body, filling them into an existing function node.
 */
static void parse_params_and_body(JsParser *p, JsAst *n) {
    expect(p, TOK_LPAREN, "'('");
    while (p->ok && !check(p, TOK_RPAREN)) {
        if (match(p, TOK_ELLIPSIS)) {
            if (!check(p, TOK_IDENT)) {
                fail(p, "expected rest parameter name");
                break;
            }
            str_set(&n->rest_param, str_view(&p->cur.text));
            advance(p);
            break;
        }
        if (check(p, TOK_LBRACKET) || check(p, TOK_LBRACE)) {
            JsPattern *pattern = parse_binding_pattern(p);
            if (match(p, TOK_ASSIGN)) pattern->default_value = parse_assign_expr(p);
            strlist_push(&n->params, SV_LIT(""));
            JsAst *no_default = NULL;
            array_push(&n->param_defaults, no_default);
            array_push(&n->param_patterns, pattern);
        } else if (check(p, TOK_IDENT)) {
            strlist_push(&n->params, str_view(&p->cur.text));
            advance(p);
            JsAst *def = NULL;
            if (match(p, TOK_ASSIGN)) def = parse_assign_expr(p);
            array_push(&n->param_defaults, def);
            JsPattern *no_pattern = NULL;
            array_push(&n->param_patterns, no_pattern);
        } else {
            fail(p, "expected parameter name or binding pattern");
            break;
        }
        if (!match(p, TOK_COMMA)) break;
    }
    expect(p, TOK_RPAREN, "')'");
    const bool outer_saw_arguments = p->saw_arguments;
    p->saw_arguments = false;
    const bool outer_strict = p->strict_mode;
    if (body_starts_strict(p)) p->strict_mode = true;
    n->is_strict = p->strict_mode;
    JsAst *blk = parse_block(p);
    p->strict_mode = outer_strict;
    n->body = blk->body;
    memset(&blk->body, 0, sizeof blk->body);
    n->uses_arguments = p->saw_arguments;
    p->saw_arguments = outer_saw_arguments;
}

/**
 * @brief Parses an if statement, including its condition, then-branch, and optional else-branch.
 */
static JsAst *parse_if(JsParser *p) {
    advance(p);
    expect(p, TOK_LPAREN, "'('");
    JsAst *n = node_new(AST_IF);
    n->cond = parse_expression(p);
    expect(p, TOK_RPAREN, "')'");
    n->then_branch = parse_statement(p);
    if (match(p, TOK_KW_ELSE)) n->else_branch = parse_statement(p);
    return n;
}

/**
 * @brief Parses a while statement, including its condition and loop body.
 */
static JsAst *parse_while(JsParser *p) {
    advance(p);
    expect(p, TOK_LPAREN, "'('");
    JsAst *n = node_new(AST_WHILE);
    n->cond = parse_expression(p);
    expect(p, TOK_RPAREN, "')'");
    n->then_branch = parse_statement(p);
    return n;
}

/**
 * @brief Parses a C-style for statement: `for (init; cond; update) body`, where init may be a var declaration or an
 * expression and cond/update are optional; also for...of / for...in.
 */
static JsAst *parse_for(JsParser *p) {
    advance(p);
    expect(p, TOK_LPAREN, "'('");
    JsAst *n = node_new(AST_FOR);
    // for (let value of iterable) / for (key in object).  Parse this
    // before the C-style initializer because `of`/`in` replace the
    // first semicolon entirely.
    if (check(p, TOK_KW_VAR) || check(p, TOK_KW_LET) || check(p, TOK_KW_CONST)) {
        const bool for_is_var = check(p, TOK_KW_VAR);
        advance(p);
        if (check(p, TOK_LBRACKET) || check(p, TOK_LBRACE)) {
            // for (const [k, v] of pairs) / for (var {a} of list)
            JsPattern *pattern = parse_binding_pattern(p);
            if (is_of(p) || check(p, TOK_KW_IN)) {
                n->boolean = true;
                str_set(&n->op, is_of(p) ? SV_LIT("of") : SV_LIT("in"));
                advance(p);
                pattern_decl_push(n, pattern, NULL);
                n->a = parse_expression(p);
                expect(p, TOK_RPAREN, "')'");
                n->then_branch = parse_statement(p);
                return n;
            }
            JsAst *decl = node_new(AST_VAR_DECL);
            decl->boolean = for_is_var;
            JsAst *pattern_init = NULL;
            p->no_in = true;
            if (match(p, TOK_ASSIGN)) pattern_init = parse_assign_expr(p);
            p->no_in = false;
            pattern_decl_push(decl, pattern, pattern_init);
            n->init = decl;
            expect(p, TOK_SEMICOLON, "';'");
            goto for_tail;
        }
        if (!check(p, TOK_IDENT)) {
            fail(p, "expected identifier in for declaration");
            return n;
        }
        Str first_name = str_from(str_view(&p->cur.text));
        advance(p);
        if (is_of(p) || check(p, TOK_KW_IN)) {
            str_free(&n->name);
            n->name = first_name;
            n->boolean = true;  // declaration form
            str_set(&n->op, is_of(p) ? SV_LIT("of") : SV_LIT("in"));
            advance(p);
            n->a = parse_expression(p);
            expect(p, TOK_RPAREN, "')'");
            n->then_branch = parse_statement(p);
            return n;
        }
        // Continue the ordinary C-style path after consuming the first
        // declaration name; parse_var_decl cannot be reused here because
        // it expects to see the var/let/const keyword still.
        JsAst *decl = node_new(AST_VAR_DECL);
        decl->boolean = for_is_var;
        JsAst *init = NULL;
        p->no_in = true;
        if (match(p, TOK_ASSIGN)) init = parse_assign_expr(p);
        named_push(&decl->declarators, str_view(&first_name), init);
        str_free(&first_name);
        while (match(p, TOK_COMMA)) {
            if (!check(p, TOK_IDENT)) {
                fail(p, "expected identifier in declaration");
                break;
            }
            Str name = str_from(str_view(&p->cur.text));
            advance(p);
            JsAst *value = NULL;
            if (match(p, TOK_ASSIGN)) value = parse_assign_expr(p);
            named_push(&decl->declarators, str_view(&name), value);
            str_free(&name);
        }
        p->no_in = false;
        n->init = decl;
        expect(p, TOK_SEMICOLON, "';'");
    } else if (check(p, TOK_IDENT)) {
        Save s = save_state(p);
        Str name = str_from(str_view(&p->cur.text));
        advance(p);
        if (is_of(p) || check(p, TOK_KW_IN)) {
            js_token_free(&s.cur);
            str_free(&n->name);
            n->name = name;
            n->boolean = false;  // assign to an existing binding
            str_set(&n->op, is_of(p) ? SV_LIT("of") : SV_LIT("in"));
            advance(p);
            n->a = parse_expression(p);
            expect(p, TOK_RPAREN, "')'");
            n->then_branch = parse_statement(p);
            return n;
        }
        str_free(&name);
        restore_state(p, &s);
        JsAst *es = node_new(AST_EXPR_STMT);
        p->no_in = true;
        es->a = parse_expression(p);
        p->no_in = false;
        n->init = es;
        expect(p, TOK_SEMICOLON, "';'");
    } else if (!check(p, TOK_SEMICOLON)) {
        JsAst *es = node_new(AST_EXPR_STMT);
        p->no_in = true;
        es->a = parse_expression(p);
        p->no_in = false;
        n->init = es;
        expect(p, TOK_SEMICOLON, "';'");
    } else {
        advance(p);
    }
for_tail:
    if (!check(p, TOK_SEMICOLON)) n->cond = parse_expression(p);
    expect(p, TOK_SEMICOLON, "';'");
    if (!check(p, TOK_RPAREN)) n->update = parse_expression(p);
    expect(p, TOK_RPAREN, "')'");
    n->then_branch = parse_statement(p);
    return n;
}

// Parses `switch (value) { case test: statements; default: statements }`.
// Statements are stored per label rather than manufactured into nested
// ifs, preserving JavaScript's fall-through behavior for evaluation.
static JsAst *parse_switch(JsParser *p) {
    advance(p);
    expect(p, TOK_LPAREN, "'('");
    JsAst *n = node_new(AST_SWITCH);
    n->cond = parse_expression(p);
    expect(p, TOK_RPAREN, "')'");
    expect(p, TOK_LBRACE, "'{'");
    while (p->ok && !check(p, TOK_RBRACE) && !check(p, TOK_END)) {
        JsAst *test = NULL;
        if (match(p, TOK_KW_CASE)) {
            test = parse_expression(p);
            expect(p, TOK_COLON, "':'");
        } else if (match(p, TOK_KW_DEFAULT)) {
            expect(p, TOK_COLON, "':'");
        } else {
            fail(p, "expected case or default in switch");
            break;
        }
        JsSwitchCase sc;
        sc.test = test;
        memset(&sc.body, 0, sizeof sc.body);
        while (p->ok && !check(p, TOK_KW_CASE) && !check(p, TOK_KW_DEFAULT) && !check(p, TOK_RBRACE)) {
            JsAst *stmt = parse_statement(p);
            array_push(&sc.body, stmt);
        }
        array_push(&n->switch_cases, sc);
    }
    expect(p, TOK_RBRACE, "'}'");
    return n;
}

// ---- Expressions, lowest to highest precedence ----

/**
 * @brief Parses a full expression (the lowest-precedence entry point): an assignment expression, or a comma sequence of them.
 */
static JsAst *parse_expression(JsParser *p) {
    JsAst *first = parse_assign_expr(p);
    if (!p->ok || !check(p, TOK_COMMA)) return first;
    // The comma operator: evaluate each, yield the last. Every list
    // context (arguments, array/object literals, declarators) parses
    // its items with parse_assign_expr, so a comma only reaches here
    // where a whole Expression is allowed.
    JsAst *seq = node_new(AST_SEQUENCE);
    array_push(&seq->body, first);
    while (p->ok && match(p, TOK_COMMA)) {
        JsAst *item = parse_assign_expr(p);
        array_push(&seq->body, item);
    }
    return seq;
}

/**
 * @brief Whether `cur` can serve as a property name: an identifier or any keyword (`obj.default`, `{class: 1}`).
 */
static bool is_word(const JsParser *p) {
    JsTok t = p->cur.type;
    if (t == TOK_STR || t == TOK_TEMPLATE_STR || t == TOK_REGEX || t == TOK_NUM || t == TOK_PRIVATE_IDENT) return false;
    if (!p->cur.text.len) return false;
    char c = p->cur.text.ptr[0];
    return isalpha((unsigned char)c) || c == '_' || c == '$';
}

/**
 * @brief Parses the params and body of a function-valued property/method whose name was already consumed.
 */
static JsAst *parse_method(JsParser *p, StrView name, bool is_async, bool is_generator) {
    JsAst *method = node_new(AST_FUNCTION_EXPR);
    str_set(&method->name, name);
    method->is_async = is_async;
    method->is_generator = is_generator;
    parse_params_and_body(p, method);
    return method;
}

/**
 * @brief Whether a token type is one of the supported assignment operators.
 */
static bool is_assign_op(JsTok t) {
    switch (t) {
        case TOK_ASSIGN:
        case TOK_PLUS_EQ:
        case TOK_MINUS_EQ:
        case TOK_STAR_EQ:
        case TOK_SLASH_EQ:
        case TOK_PERCENT_EQ:
        case TOK_STAR_STAR_EQ:
        case TOK_AMP_EQ:
        case TOK_PIPE_EQ:
        case TOK_CARET_EQ:
        case TOK_SHL_EQ:
        case TOK_SHR_EQ:
        case TOK_USHR_EQ:
        case TOK_AND_AND_EQ:
        case TOK_OR_OR_EQ:
        case TOK_NULLISH_EQ:
            return true;
        default:
            return false;
    }
}

static void parse_arrow_body(JsParser *p, JsAst *fn);
static JsAst *parse_conditional(JsParser *p);

/**
 * @brief Parses an assignment expression: first speculatively tries an arrow-function form (`ident =>` or
 * `(params) =>`, rewinding the lexer if it doesn't pan out), otherwise parses a conditional expression and, if an
 * assignment operator follows, wraps it as an Assign node.
 */
static JsAst *parse_assign_expr(JsParser *p) {
    if (check(p, TOK_KW_YIELD)) {
        // `yield`, `yield value`, `yield* iterable` -- an expression whose
        // own value is whatever the consumer passes to next().
        advance(p);
        JsAst *n = node_new(AST_YIELD);
        if (!p->lex.newline_before && check(p, TOK_STAR)) {
            advance(p);
            n->boolean = true;
        }
        const bool ends = check(p, TOK_SEMICOLON) || check(p, TOK_RBRACE) || check(p, TOK_RPAREN) || check(p, TOK_RBRACKET) || check(p, TOK_COMMA) ||
                          check(p, TOK_COLON) || check(p, TOK_END) || p->lex.newline_before;
        if (!ends || n->boolean) n->a = parse_assign_expr(p);
        return n;
    }
    // Arrow-function lookahead: `ident => ...` or `(params) => ...`.
    // A single bare identifier is easy to detect with one token of
    // lookahead; a parenthesized param list needs a full speculative
    // parse (cheap here -- scripts this engine targets are tiny), so
    // this snapshots the lexer position and rewinds if it turns out
    // not to be an arrow after all.
    if (check(p, TOK_IDENT)) {
        Str maybe_name = str_from(str_view(&p->cur.text));
        Save s = save_state(p);
        advance(p);
        if (check(p, TOK_ARROW)) {
            js_token_free(&s.cur);
            advance(p);
            JsAst *fn = node_new(AST_FUNCTION_EXPR);
            strlist_push(&fn->params, str_view(&maybe_name));
            str_free(&maybe_name);
            parse_arrow_body(p, fn);
            return fn;
        }
        str_free(&maybe_name);
        restore_state(p, &s);
    } else if (check(p, TOK_LPAREN)) {
        Save s = save_state(p);
        bool save_ok = p->ok;
        StrList params = {0};
        JsAstList defaults = ARRAY_INIT;
        JsPatternList patterns = ARRAY_INIT;
        Str rest_param = STR_INIT;
        bool looks_like_params = true;
        advance(p);
        while (p->ok && !check(p, TOK_RPAREN)) {
            if (match(p, TOK_ELLIPSIS)) {
                if (!check(p, TOK_IDENT)) {
                    looks_like_params = false;
                    break;
                }
                str_set(&rest_param, str_view(&p->cur.text));
                advance(p);
                break;
            }
            if (check(p, TOK_LBRACKET) || check(p, TOK_LBRACE)) {
                JsPattern *pattern = parse_binding_pattern(p);
                if (match(p, TOK_ASSIGN)) pattern->default_value = parse_assign_expr(p);
                strlist_push(&params, SV_LIT(""));
                JsAst *no_default = NULL;
                array_push(&defaults, no_default);
                array_push(&patterns, pattern);
            } else if (!check(p, TOK_IDENT)) {
                looks_like_params = false;
                break;
            } else {
                strlist_push(&params, str_view(&p->cur.text));
                advance(p);
                JsAst *def = NULL;
                if (match(p, TOK_ASSIGN)) def = parse_assign_expr(p);
                array_push(&defaults, def);
                JsPattern *no_pattern = NULL;
                array_push(&patterns, no_pattern);
            }
            if (!match(p, TOK_COMMA)) break;
        }
        if (looks_like_params && check(p, TOK_RPAREN)) {
            advance(p);
            if (check(p, TOK_ARROW)) {
                js_token_free(&s.cur);
                advance(p);
                JsAst *fn = node_new(AST_FUNCTION_EXPR);
                fn->params = params;
                fn->param_defaults = defaults;
                fn->param_patterns = patterns;
                fn->rest_param = rest_param;
                parse_arrow_body(p, fn);
                return fn;
            }
        }
        strlist_free(&params);
        array_free(&defaults);
        array_free(&patterns);
        str_free(&rest_param);
        restore_state(p, &s);
        p->ok = save_ok;
        str_clear(&p->error);
    }

    JsAst *left = parse_conditional(p);
    if (p->ok && is_assign_op(p->cur.type)) {
        const char *op;
        switch (p->cur.type) {
            case TOK_ASSIGN: op = "="; break;
            case TOK_PLUS_EQ: op = "+="; break;
            case TOK_MINUS_EQ: op = "-="; break;
            case TOK_STAR_EQ: op = "*="; break;
            case TOK_SLASH_EQ: op = "/="; break;
            case TOK_PERCENT_EQ: op = "%="; break;
            case TOK_STAR_STAR_EQ: op = "**="; break;
            case TOK_AMP_EQ: op = "&="; break;
            case TOK_PIPE_EQ: op = "|="; break;
            case TOK_CARET_EQ: op = "^="; break;
            case TOK_SHL_EQ: op = "<<="; break;
            case TOK_SHR_EQ: op = ">>="; break;
            case TOK_USHR_EQ: op = ">>>="; break;
            case TOK_AND_AND_EQ: op = "&&="; break;
            case TOK_OR_OR_EQ: op = "||="; break;
            default: op = "?\?="; break;
        }
        advance(p);
        JsAst *n = node_new(AST_ASSIGN);
        str_set(&n->op, sv_from_cstr(op));
        n->a = left;
        n->b = parse_assign_expr(p);
        return n;
    }
    return left;
}

/**
 * @brief Parses an arrow function's body: a brace-delimited block, or a single implicit-return expression (arrow_expr_body set).
 */
static void parse_arrow_body(JsParser *p, JsAst *fn) {
    fn->is_arrow = true;
    if (check(p, TOK_LBRACE)) {
        JsAst *blk = parse_block(p);
        array_free(&fn->body);
        fn->body = blk->body;
        memset(&blk->body, 0, sizeof blk->body);
    } else {
        fn->arrow_expr_body = true;
        JsAst *expr = parse_assign_expr(p);
        array_push(&fn->body, expr);
    }
}

static JsAst *parse_nullish(JsParser *p);

/**
 * @brief Parses a conditional (ternary) expression: a nullish expression optionally followed by `? then : else`.
 */
static JsAst *parse_conditional(JsParser *p) {
    JsAst *cond = parse_nullish(p);
    if (match(p, TOK_QUESTION)) {
        JsAst *n = node_new(AST_CONDITIONAL);
        n->a = cond;
        n->b = parse_assign_expr(p);
        expect(p, TOK_COLON, "':'");
        n->c = parse_assign_expr(p);
        return n;
    }
    return cond;
}

static JsAst *binary_node(JsAstKind kind, const char *op, JsAst *left) {
    JsAst *n = node_new(kind);
    str_set(&n->op, sv_from_cstr(op));
    n->a = left;
    return n;
}

static JsAst *parse_logical_and(JsParser *p);
static JsAst *parse_bitwise(JsParser *p, int tier);

/**
 * @brief Parses a left-associative chain of `||` logical-OR expressions.
 */
static JsAst *parse_logical_or(JsParser *p) {
    JsAst *left = parse_logical_and(p);
    while (check(p, TOK_OR_OR)) {
        advance(p);
        JsAst *n = binary_node(AST_LOGICAL, "||", left);
        n->b = parse_logical_and(p);
        left = n;
    }
    return left;
}

// Nullish coalescing short-circuits like || but only treats null and
// undefined as absent; false, zero, and empty strings are retained.
static JsAst *parse_nullish(JsParser *p) {
    JsAst *left = parse_logical_or(p);
    while (check(p, TOK_NULLISH)) {
        advance(p);
        JsAst *n = binary_node(AST_LOGICAL, "??", left);
        n->b = parse_logical_or(p);
        left = n;
    }
    return left;
}

/**
 * @brief Parses a left-associative chain of `&&` logical-AND expressions.
 */
static JsAst *parse_logical_and(JsParser *p) {
    JsAst *left = parse_bitwise(p, 0);
    while (check(p, TOK_AND_AND)) {
        advance(p);
        JsAst *n = binary_node(AST_LOGICAL, "&&", left);
        n->b = parse_bitwise(p, 0);
        left = n;
    }
    return left;
}

static JsAst *parse_equality(JsParser *p);

/**
 * @brief Parses the three bitwise tiers, loosest first: `|` (tier 0), `^` (1), `&` (2), over equality operands.
 */
static JsAst *parse_bitwise(JsParser *p, int tier) {
    if (tier > 2) return parse_equality(p);
    const JsTok tok = tier == 0 ? TOK_PIPE : tier == 1 ? TOK_CARET : TOK_AMP;
    const char *op = tier == 0 ? "|" : tier == 1 ? "^" : "&";
    JsAst *left = parse_bitwise(p, tier + 1);
    while (check(p, tok)) {
        advance(p);
        JsAst *n = binary_node(AST_BINARY, op, left);
        n->b = parse_bitwise(p, tier + 1);
        left = n;
    }
    return left;
}

static JsAst *parse_relational(JsParser *p);

/**
 * @brief Parses a left-associative chain of equality expressions (`===`, `!==`, `==`, `!=`).
 */
static JsAst *parse_equality(JsParser *p) {
    JsAst *left = parse_relational(p);
    for (;;) {
        const char *op;
        if (check(p, TOK_EQ_EQ_EQ)) op = "===";
        else if (check(p, TOK_NOT_EQ_EQ)) op = "!==";
        else if (check(p, TOK_EQ_EQ)) op = "==";
        else if (check(p, TOK_NOT_EQ)) op = "!=";
        else
            break;
        advance(p);
        JsAst *n = binary_node(AST_BINARY, op, left);
        n->b = parse_relational(p);
        left = n;
    }
    return left;
}

static JsAst *parse_shift(JsParser *p);

/**
 * @brief Parses a left-associative chain of relational expressions (`<`, `>`, `<=`, `>=`, `instanceof`, `in`).
 */
static JsAst *parse_relational(JsParser *p) {
    JsAst *left = parse_shift(p);
    for (;;) {
        const char *op;
        if (check(p, TOK_KW_INSTANCEOF)) op = "instanceof";
        else if (check(p, TOK_KW_IN) && !p->no_in) op = "in";
        else if (check(p, TOK_LT)) op = "<";
        else if (check(p, TOK_GT))
            op = ">";
        else if (check(p, TOK_LT_EQ))
            op = "<=";
        else if (check(p, TOK_GT_EQ))
            op = ">=";
        else
            break;
        advance(p);
        JsAst *n = binary_node(AST_BINARY, op, left);
        n->b = parse_shift(p);
        left = n;
    }
    return left;
}

static JsAst *parse_additive(JsParser *p);

/**
 * @brief Parses a left-associative chain of shift operators (<<, >>, >>>) over additive operands.
 */
static JsAst *parse_shift(JsParser *p) {
    JsAst *left = parse_additive(p);
    for (;;) {
        const char *op;
        if (check(p, TOK_SHL)) op = "<<";
        else if (check(p, TOK_SHR)) op = ">>";
        else if (check(p, TOK_USHR)) op = ">>>";
        else break;
        advance(p);
        JsAst *n = binary_node(AST_BINARY, op, left);
        n->b = parse_additive(p);
        left = n;
    }
    return left;
}

static JsAst *parse_multiplicative(JsParser *p);

/**
 * @brief Parses a left-associative chain of additive expressions (`+`, `-`).
 */
static JsAst *parse_additive(JsParser *p) {
    JsAst *left = parse_multiplicative(p);
    for (;;) {
        const char *op;
        if (check(p, TOK_PLUS)) op = "+";
        else if (check(p, TOK_MINUS))
            op = "-";
        else
            break;
        advance(p);
        JsAst *n = binary_node(AST_BINARY, op, left);
        n->b = parse_multiplicative(p);
        left = n;
    }
    return left;
}

static JsAst *parse_exponent(JsParser *p);

/**
 * @brief Parses a left-associative chain of multiplicative expressions (`*`, `/`, `%`).
 */
static JsAst *parse_multiplicative(JsParser *p) {
    JsAst *left = parse_exponent(p);
    for (;;) {
        const char *op;
        if (check(p, TOK_STAR)) op = "*";
        else if (check(p, TOK_SLASH))
            op = "/";
        else if (check(p, TOK_PERCENT))
            op = "%";
        else
            break;
        advance(p);
        JsAst *n = binary_node(AST_BINARY, op, left);
        n->b = parse_exponent(p);
        left = n;
    }
    return left;
}

static JsAst *parse_unary(JsParser *p);

/**
 * @brief Parses `**`, which is right-associative and binds tighter than the multiplicative operators.
 */
static JsAst *parse_exponent(JsParser *p) {
    JsAst *base = parse_unary(p);
    if (!check(p, TOK_STAR_STAR)) return base;
    advance(p);
    JsAst *n = binary_node(AST_BINARY, "**", base);
    n->b = parse_exponent(p);
    return n;
}

/**
 * @brief Parses a unary expression: a prefix operator, a prefix/postfix `++`/`--`, or (falling through) a call/member expression.
 */
static JsAst *parse_unary(JsParser *p) {
    if (check(p, TOK_KW_AWAIT)) {
        advance(p);
        JsAst *n = node_new(AST_AWAIT);
        n->a = parse_unary(p);
        return n;
    }
    if (check(p, TOK_MINUS) || check(p, TOK_PLUS) || check(p, TOK_BANG) || check(p, TOK_KW_TYPEOF) || check(p, TOK_TILDE) || check(p, TOK_KW_VOID) ||
        check(p, TOK_KW_DELETE)) {
        const char *op = check(p, TOK_MINUS)      ? "-"
                         : check(p, TOK_PLUS)     ? "+"
                         : check(p, TOK_BANG)     ? "!"
                         : check(p, TOK_TILDE)    ? "~"
                         : check(p, TOK_KW_VOID)   ? "void"
                         : check(p, TOK_KW_DELETE) ? "delete"
                                                   : "typeof";
        advance(p);
        JsAst *n = node_new(AST_UNARY);
        str_set(&n->op, sv_from_cstr(op));
        n->a = parse_unary(p);
        return n;
    }
    if (check(p, TOK_PLUS_PLUS) || check(p, TOK_MINUS_MINUS)) {
        const char *op = check(p, TOK_PLUS_PLUS) ? "++" : "--";
        advance(p);
        JsAst *n = node_new(AST_UPDATE);
        str_set(&n->op, sv_from_cstr(op));
        n->boolean = true;  // prefix
        n->a = parse_unary(p);
        return n;
    }
    JsAst *expr = parse_call_or_member(p);
    if ((check(p, TOK_PLUS_PLUS) || check(p, TOK_MINUS_MINUS)) && !p->lex.newline_before) {
        const char *op = check(p, TOK_PLUS_PLUS) ? "++" : "--";
        advance(p);
        JsAst *n = node_new(AST_UPDATE);
        str_set(&n->op, sv_from_cstr(op));
        n->boolean = false;  // postfix
        n->a = expr;
        return n;
    }
    return expr;
}

static void parse_call_args(JsParser *p, JsAst *n) {
    while (p->ok && !check(p, TOK_RPAREN)) {
        const bool spread = match(p, TOK_ELLIPSIS);
        JsAst *arg = parse_assign_expr(p);
        array_push(&n->args, arg);
        array_push(&n->arg_spread, spread);
        if (!match(p, TOK_COMMA)) break;
    }
    expect(p, TOK_RPAREN, "')'");
}

/**
 * @brief Parses a primary expression followed by any chain of member access (`.prop`, `[expr]`) and call (`(args)`)
 * postfix operators, wrapped left to right.
 */
static JsAst *parse_call_or_member(JsParser *p) {
    JsAst *expr;
    if (match(p, TOK_KW_NEW)) {
        JsAst *construct = node_new(AST_NEW);
        JsAst *callee = check(p, TOK_KW_NEW) ? parse_call_or_member(p) : parse_primary(p);
        while (p->ok && (check(p, TOK_DOT) || check(p, TOK_LBRACKET))) {
            JsAst *member = node_new(AST_MEMBER);
            member->a = callee;
            if (match(p, TOK_DOT)) {
                if (!is_word(p)) {
                    fail(p, "expected property name after '.'");
                    break;
                }
                str_set(&member->prop_name, str_view(&p->cur.text));
                advance(p);
            } else {
                advance(p);
                member->b = parse_expression(p);
                member->computed = true;
                expect(p, TOK_RBRACKET, "']'");
            }
            callee = member;
        }
        construct->a = callee;
        if (match(p, TOK_LPAREN)) parse_call_args(p, construct);
        expr = construct;
    } else {
        expr = parse_primary(p);
    }
    for (;;) {
        if (match(p, TOK_DOT)) {
            if (!is_word(p) && !check(p, TOK_PRIVATE_IDENT)) {
                fail(p, "expected property name after '.'");
                return expr;
            }
            JsAst *n = node_new(AST_MEMBER);
            n->a = expr;
            str_set(&n->prop_name, str_view(&p->cur.text));
            n->computed = false;
            advance(p);
            expr = n;
        } else if (match(p, TOK_QUESTION_DOT)) {
            if (match(p, TOK_LBRACKET)) {
                JsAst *n = node_new(AST_MEMBER);
                n->a = expr;
                n->b = parse_expression(p);
                n->computed = true;
                n->optional = true;
                expect(p, TOK_RBRACKET, "']'");
                expr = n;
            } else if (match(p, TOK_LPAREN)) {
                JsAst *n = node_new(AST_CALL);
                n->a = expr;
                n->optional = true;
                parse_call_args(p, n);
                expr = n;
            } else if (is_word(p)) {
                JsAst *n = node_new(AST_MEMBER);
                n->a = expr;
                str_set(&n->prop_name, str_view(&p->cur.text));
                n->optional = true;
                advance(p);
                expr = n;
            } else {
                fail(p, "expected property, '[' or '(' after '?.'");
                return expr;
            }
        } else if (match(p, TOK_LBRACKET)) {
            JsAst *n = node_new(AST_MEMBER);
            n->a = expr;
            n->b = parse_expression(p);
            n->computed = true;
            expect(p, TOK_RBRACKET, "']'");
            expr = n;
        } else if (match(p, TOK_LPAREN)) {
            JsAst *n = node_new(AST_CALL);
            n->a = expr;
            parse_call_args(p, n);
            expr = n;
        } else if (check(p, TOK_TEMPLATE_STR)) {
            JsAst *n = node_new(AST_TAGGED_CALL);
            n->a = expr;
            n->b = parse_template_literal(p);
            expr = n;
        } else {
            break;
        }
    }
    return expr;
}

static void obj_prop_push(JsAst *n, StrView key, JsAst *value, JsAst *key_expr, bool spread, int accessor) {
    named_push(&n->obj_props, key, value);
    array_push(&n->obj_prop_key_exprs, key_expr);
    array_push(&n->obj_prop_spread, spread);
    array_push(&n->obj_prop_accessor, accessor);
}

static bool next_starts_key(JsParser *p) {
    JsTok next = next_token_type(p);
    return next != TOK_COLON && next != TOK_LPAREN && next != TOK_COMMA && next != TOK_RBRACE && next != TOK_ASSIGN;
}

/**
 * @brief Parses a primary expression: a literal, identifier, function expression, parenthesized expression, array
 * literal, or object literal; on an unrecognized token, records a parse failure and returns an UndefinedLit placeholder.
 */
static JsAst *parse_primary(JsParser *p) {
    if (is_word_named(p, "import") && (peek_is(p, TOK_LPAREN) || peek_is(p, TOK_DOT))) {
        advance(p);
        if (match(p, TOK_DOT)) {
            if (!is_word_named(p, "meta")) fail(p, "expected import.meta");
            else advance(p);
            return node_new(AST_IMPORT_META);
        }
        expect(p, TOK_LPAREN, "'('");
        JsAst *n = node_new(AST_DYNAMIC_IMPORT);
        n->a = parse_assign_expr(p);
        if (match(p, TOK_COMMA) && !check(p, TOK_RPAREN)) (void)parse_assign_expr(p);  // import options: ignored
        expect(p, TOK_RPAREN, "')'");
        return n;
    }
    if (check(p, TOK_KW_SUPER)) {
        JsAst *n = node_new(AST_IDENT);
        str_set(&n->name, SV_LIT("super"));
        advance(p);
        return n;
    }
    if (check(p, TOK_NUM)) {
        JsAst *n = node_new(AST_NUMBER_LIT);
        n->num = p->cur.num;
        advance(p);
        return n;
    }
    if (check(p, TOK_STR)) {
        JsAst *n = node_new(AST_STRING_LIT);
        str_set(&n->str, str_view(&p->cur.text));
        advance(p);
        return n;
    }
    if (check(p, TOK_TEMPLATE_STR)) return parse_template_literal(p);
    if (check(p, TOK_KW_TRUE) || check(p, TOK_KW_FALSE)) {
        JsAst *n = node_new(AST_BOOL_LIT);
        n->boolean = check(p, TOK_KW_TRUE);
        advance(p);
        return n;
    }
    if (check(p, TOK_KW_NULL)) {
        advance(p);
        return node_new(AST_NULL_LIT);
    }
    if (check(p, TOK_KW_UNDEFINED)) {
        advance(p);
        return node_new(AST_UNDEFINED_LIT);
    }
    if (check(p, TOK_IDENT) || is_of(p)) {
        JsAst *n = node_new(AST_IDENT);
        str_set(&n->name, str_view(&p->cur.text));
        if (sv_eq_cstr(str_view(&n->name), "arguments")) p->saw_arguments = true;
        advance(p);
        return n;
    }
    if (check(p, TOK_REGEX)) {
        JsAst *n = node_new(AST_REGEX_LIT);
        str_set(&n->str, str_view(&p->cur.text));
        str_set(&n->op, str_view(&p->cur.flags));
        advance(p);
        return n;
    }
    if (check(p, TOK_KW_CLASS)) return parse_class_decl(p);
    if (check(p, TOK_KW_ASYNC)) {
        advance(p);
        if (check(p, TOK_KW_FUNCTION)) {
            JsAst *fn = parse_primary(p);
            fn->is_async = true;
            return fn;
        }
        // `async x => ...` / `async (a, b) => ...`: the arrow itself is
        // parsed by parse_assign_expr's own speculative path.
        JsAst *fn = parse_assign_expr(p);
        if (fn && fn->kind == AST_FUNCTION_EXPR) fn->is_async = true;
        else fail(p, "expected function after async");
        return fn;
    }
    if (check(p, TOK_KW_FUNCTION)) {
        advance(p);
        JsAst *n = node_new(AST_FUNCTION_EXPR);
        n->is_generator = match(p, TOK_STAR);
        if (check(p, TOK_IDENT)) {
            str_set(&n->name, str_view(&p->cur.text));
            advance(p);
        }
        parse_params_and_body(p, n);
        return n;
    }
    if (match(p, TOK_LPAREN)) {
        JsAst *n = parse_expression(p);
        expect(p, TOK_RPAREN, "')'");
        return n;
    }
    if (match(p, TOK_LBRACKET)) {
        JsAst *n = node_new(AST_ARRAY_LIT);
        while (p->ok && !check(p, TOK_RBRACKET)) {
            // Elision: `[,,x]` -- an empty slot between commas is an
            // undefined element (minified bundles lean on this; MathJax's
            // `[,,{smp:t}]` used to kill its whole script). A trailing
            // comma before `]` adds no element, per spec.
            if (check(p, TOK_COMMA)) {
                advance(p);
                JsAst *hole = node_new(AST_UNDEFINED_LIT);
                array_push(&n->elements, hole);
                array_push(&n->element_spread, false);
                continue;
            }
            const bool spread = match(p, TOK_ELLIPSIS);
            JsAst *element = parse_assign_expr(p);
            array_push(&n->elements, element);
            array_push(&n->element_spread, spread);
            if (!match(p, TOK_COMMA)) break;
        }
        expect(p, TOK_RBRACKET, "']'");
        return n;
    }
    if (match(p, TOK_LBRACE)) {
        JsAst *n = node_new(AST_OBJECT_LIT);
        while (p->ok && !check(p, TOK_RBRACE)) {
            if (match(p, TOK_ELLIPSIS)) {
                JsAst *spread = parse_assign_expr(p);
                obj_prop_push(n, SV_LIT(""), spread, NULL, true, 0);
                if (!match(p, TOK_COMMA)) break;
                continue;
            }
            // Modifiers: `async`, `*`, `get`/`set` -- each only when what
            // follows is another key rather than `:`, `(`, `,` or `}`
            // (so `{get: 1}`, `{async() {}}` and shorthand `{get}` still work).
            bool is_async = false, is_generator = false;
            int accessor = 0;
            if (check(p, TOK_KW_ASYNC) && next_starts_key(p)) {
                is_async = true;
                advance(p);
            }
            if (match(p, TOK_STAR)) is_generator = true;
            if (check(p, TOK_IDENT) && (text_is(p, "get") || text_is(p, "set")) && next_starts_key(p)) {
                accessor = text_is(p, "get") ? 1 : 2;
                advance(p);
            }
            Str key = STR_INIT;
            JsAst *key_expr = NULL;
            bool shorthand_ok = false;
            if (match(p, TOK_LBRACKET)) {
                key_expr = parse_assign_expr(p);
                expect(p, TOK_RBRACKET, "']'");
            } else if (is_word(p)) {
                shorthand_ok = check(p, TOK_IDENT) || is_of(p) || check(p, TOK_KW_ASYNC) || check(p, TOK_KW_UNDEFINED);
                key = str_from(str_view(&p->cur.text));
                advance(p);
            } else if (check(p, TOK_STR)) {
                key = str_from(str_view(&p->cur.text));
                advance(p);
            } else if (check(p, TOK_NUM)) {
                js_number_append(&key, p->cur.num);
                advance(p);
            } else {
                fail(p, "expected property key");
                break;
            }
            if (accessor != 0 || is_async || is_generator || check(p, TOK_LPAREN)) {
                JsAst *method = parse_method(p, str_view(&key), is_async, is_generator);
                obj_prop_push(n, str_view(&key), method, key_expr, false, accessor);
            } else if (match(p, TOK_COLON)) {
                JsAst *value = parse_assign_expr(p);
                obj_prop_push(n, str_view(&key), value, key_expr, false, 0);
            } else if (shorthand_ok && !key_expr) {
                JsAst *value = node_new(AST_IDENT);
                str_set(&value->name, str_view(&key));
                // `{a = 1}` only means something as a destructuring target; keep the default.
                if (match(p, TOK_ASSIGN)) {
                    JsAst *with_default = node_new(AST_ASSIGN);
                    str_set(&with_default->op, SV_LIT("="));
                    with_default->a = value;
                    with_default->b = parse_assign_expr(p);
                    obj_prop_push(n, str_view(&key), with_default, NULL, false, 0);
                } else {
                    obj_prop_push(n, str_view(&key), value, NULL, false, 0);
                }
            } else {
                str_free(&key);
                fail(p, "expected ':' after property key");
                break;
            }
            str_free(&key);
            if (!match(p, TOK_COMMA)) break;
        }
        expect(p, TOK_RBRACE, "'}'");
        return n;
    }
    fail(p, "unexpected token in expression");
    return node_new(AST_UNDEFINED_LIT);
}

/**
 * @brief Parses the raw body a TemplateStr token captured, splitting it into alternating literal-text and `${...}`
 * expression parts (each expression part re-parsed with a fresh sub-parser) and decoding \n/\t escapes in the
 * literal parts.
 */
static JsAst *parse_template_literal(JsParser *p) {
    // The lexer already isolated the raw `...${...}...` body (with
    // ${...} nesting balanced); re-scanning it here with its own
    // recursive parser instances is simpler than threading template
    // interpolation through the main token stream.
    Str raw = str_from(str_view(&p->cur.text));
    advance(p);
    JsAst *n = node_new(AST_TEMPLATE_LIT);
    Str lit = STR_INIT;
    size_t i = 0;
    while (i < raw.len) {
        if (raw.ptr[i] == '\\' && i + 1 < raw.len) {
            char c = raw.ptr[i + 1];
            if (c == 'n') str_push(&lit, '\n');
            else if (c == 't')
                str_push(&lit, '\t');
            else
                str_push(&lit, c);
            i += 2;
            continue;
        }
        if (raw.ptr[i] == '$' && i + 1 < raw.len && raw.ptr[i + 1] == '{') {
            array_push(&n->is_expr_part, false);
            strlist_push(&n->template_texts, str_view(&lit));
            str_clear(&lit);
            size_t start = i + 2;
            int depth = 1;
            size_t j = start;
            while (j < raw.len && depth > 0) {
                if (raw.ptr[j] == '{') depth++;
                else if (raw.ptr[j] == '}')
                    depth--;
                if (depth > 0) j++;
            }
            JsParser *sub = js_parser_new(sv_make(raw.ptr + start, j - start));
            JsAst *expr = parse_expression(sub);
            if (!sub->ok) {
                Str msg = STR_INIT;
                str_append_cstr(&msg, "template literal: ");
                str_append(&msg, str_view(&sub->error));
                fail_str(p, &msg);
                str_free(&msg);
            }
            js_parser_free(sub);
            array_push(&n->is_expr_part, true);
            array_push(&n->template_exprs, expr);
            strlist_push(&n->template_texts, SV_LIT(""));
            i = j + 1;
            continue;
        }
        str_push(&lit, raw.ptr[i++]);
    }
    array_push(&n->is_expr_part, false);
    strlist_push(&n->template_texts, str_view(&lit));
    str_free(&lit);
    str_free(&raw);
    return n;
}
