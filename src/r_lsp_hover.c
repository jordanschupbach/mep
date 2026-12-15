#include "r_lsp_hover.h"

#include "r_lsp_analyze.h"
#include "r_lsp_signature.h"

typedef const RLspVocabEntry *(*Vocab)(size_t *count);

static const RLspVocabEntry *find_vocab(Vocab entries, StrView name) {
    size_t count;
    const RLspVocabEntry *table = entries(&count);
    for (size_t i = 0; i < count; ++i) {
        if (sv_eq_cstr(name, table[i].name)) return &table[i];
    }
    return NULL;
}

static const RAstNode *node_at(const RAst *ast, int index) {
    static const RAstNode empty = {0};
    return index >= 0 && (size_t)index < ast->nodes.len ? &ast->nodes.items[index] : &empty;
}

static Str describe_binding(const RAst *ast, const StrView *lines, size_t count, const RBinding *binding) {
    const RAstNode *value = node_at(ast, binding->value_node);
    StrView name = str_view(&binding->name);
    int line = binding->range.line + 1;
    if (binding->kind == R_BIND_FUNCTION) {
        Str text = r_lsp_local_signature_label(ast, lines, count, name, value);
        str_appendf(&text, "\n\nDefined in this file, line %d.", line);
        Str title = r_lsp_roxygen_title(ast, binding->range.line);
        if (title.len) {
            str_append(&text, SV_LIT("\n\n"));
            str_append(&text, str_view(&title));
        }
        str_free(&title);
        return text;
    }
    Str text = str_from(name);
    if (binding->kind == R_BIND_PARAMETER) {
        str_append(&text, SV_LIT("\n\nAn argument of the enclosing function."));
    } else if (binding->kind == R_BIND_LOOP) {
        str_appendf(&text, "\n\nThe loop variable of the 'for' at line %d.", line);
        return text;
    } else {
        str_appendf(&text, "\n\nAssigned at line %d", line);
        if (binding->reassigned) str_append(&text, SV_LIT(" (and reassigned later)"));
        str_push(&text, '.');
    }
    if (binding->value_node >= 0) {
        Str preview = r_lsp_ellipsize(r_lsp_first_line(lines, count, value->range), 60);
        if (binding->kind == R_BIND_PARAMETER) {
            str_append(&text, SV_LIT("\nDefault: "));
            str_append(&text, str_view(&preview));
        } else if (preview.len) {
            str_append(&text, SV_LIT("\n\n"));
            str_append(&text, name);
            str_append(&text, SV_LIT(" <- "));
            str_append(&text, str_view(&preview));
        }
        str_free(&preview);
    }
    return text;
}

static StrView receiver_class(const RAst *ast, const RScopeTable *scopes, int receiver, int scope, int depth) {
    if (receiver < 0 || depth > 4) return (StrView){0};
    const RAstNode *node = node_at(ast, receiver);
    StrView name = str_view(&node->text);
    if (node->kind == R_AST_IDENT) {
        int index = r_lsp_lookup(scopes, name, scope);
        if (index < 0) return name;
        const RBinding *binding = &scopes->bindings.items[index];
        if (binding->kind != R_BIND_VARIABLE || binding->reassigned) return (StrView){0};
        return receiver_class(ast, scopes, binding->value_node, binding->scope, depth + 1);
    }
    // Recognize an R6 constructor such as Circle$new(...).
    if (node->kind != R_AST_CALL || !node->kids.len) return (StrView){0};
    const RAstNode *callee = node_at(ast, node->kids.items[0]);
    if (callee->kind != R_AST_BINARY || callee->kids.len != 2 ||
        !sv_eq_cstr(str_view(&callee->text), "$")) return (StrView){0};
    const RAstNode *cls = node_at(ast, callee->kids.items[0]);
    const RAstNode *method = node_at(ast, callee->kids.items[1]);
    StrView class_name = str_view(&cls->text);
    if (cls->kind != R_AST_IDENT || !sv_eq_cstr(str_view(&method->text), "new")) return (StrView){0};
    return r_lsp_lookup(scopes, class_name, scope) < 0 ? class_name : (StrView){0};
}

static void collect_packages(const RAst *ast, StrList *packages) {
    for (size_t i = 0; i < ast->nodes.len; ++i) {
        const RAstNode *node = &ast->nodes.items[i];
        if (node->kind != R_AST_CALL || !node->kids.len) continue;
        const RAstNode *callee = node_at(ast, node->kids.items[0]);
        if (callee->kind == R_AST_BINARY && callee->kids.len == 2 && sv_eq_cstr(str_view(&callee->text), "::") &&
            sv_eq_cstr(str_view(&node_at(ast, callee->kids.items[0])->text), "base")) {
            callee = node_at(ast, callee->kids.items[1]);
        }
        StrView name = str_view(&callee->text);
        if (callee->kind != R_AST_IDENT || !(sv_eq_cstr(name, "library") || sv_eq_cstr(name, "require"))) continue;
        const RAstArg *package = NULL;
        bool character_only = false;
        for (size_t j = 0; j < node->args.len; ++j) {
            const RAstArg *arg = &node->args.items[j];
            StrView key = str_view(&arg->name);
            if (sv_eq_cstr(key, "package") || (!package && !key.len)) package = arg;
            if (sv_eq_cstr(key, "character.only") &&
                sv_eq_cstr(str_view(&node_at(ast, arg->value)->text), "TRUE")) character_only = true;
        }
        if (!package) continue;
        const RAstNode *value = node_at(ast, package->value);
        if (value->kind != R_AST_STR && (value->kind != R_AST_IDENT || character_only)) continue;
        StrView pkg = str_view(&value->text);
        for (size_t j = 0; j < packages->len; ++j) {
            if (sv_eq(str_view(&packages->items[j]), pkg)) {
                str_free(&packages->items[j]);
                array_remove(packages, j);
                break;
            }
        }
        Str entry = str_from(pkg);
        array_insert(packages, 0, entry);
    }
}

static void identifier_hover(RHover *result, const StrView *lines, size_t count, StrView token, int line, int col) {
    RAst ast = r_lsp_parse(lines, count);
    RScopeTable scopes = {0};
    RAnalysisDiagnostics diagnostics = {0};
    r_lsp_analyze(&ast, lines, count, (StrView){0}, false, &scopes, &diagnostics);
    for (size_t i = 0; i < ast.nodes.len; ++i) {
        const RAstNode *node = &ast.nodes.items[i];
        if (node->kind != R_AST_BINARY || node->kids.len != 2) continue;
        const RAstNode *lhs = node_at(&ast, node->kids.items[0]);
        const RAstNode *rhs = node_at(&ast, node->kids.items[1]);
        StrView op = str_view(&node->text);
        if (sv_eq_cstr(op, "::") || sv_eq_cstr(op, ":::")) {
            if (r_lsp_range_contains(lhs->range, line, col)) goto done;
            if (r_lsp_range_contains(rhs->range, line, col)) str_set(&result->help_package, str_view(&lhs->text));
        } else if ((sv_eq_cstr(op, "$") || sv_eq_cstr(op, "@")) && r_lsp_range_contains(rhs->range, line, col)) {
            if (sv_eq_cstr(op, "@")) goto done;
            result->help_member = true;
            str_set(&result->help_fallback_topic,
                    receiver_class(&ast, &scopes, node->kids.items[0], r_lsp_scope_at(&scopes, line, col), 0));
        }
    }

    const RNameUse *use = result->help_member ? NULL : r_lsp_use_at(&scopes, line, col);
    if (use && use->binding >= 0 && !result->help_package.len) {
        result->text = describe_binding(&ast, lines, count, &scopes.bindings.items[use->binding]);
        result->found = true;
        goto done;
    }
    const RLspFunctionEntry *fn = result->help_member ? NULL : r_lsp_find_function(token);
    if (fn && (!result->help_package.len || sv_eq_cstr(str_view(&result->help_package), fn->package))) {
        result->text = r_lsp_builtin_signature(fn);
        str_appendf(&result->text, "\n\n%s\n\nPackage: %s", fn->doc, fn->package);
        result->found = true;
        goto done;
    }
    const RLspVocabEntry *constant = result->help_member ? NULL : find_vocab(r_lsp_constant_vocab, token);
    if (constant && !result->help_package.len) {
        result->text = str_printf("%s  (%s)\n\n%s", constant->name, constant->detail, constant->doc);
        result->found = true;
        goto done;
    }
    result->help_topic = str_from(token);
    collect_packages(&ast, &result->help_packages);
    if (result->help_member && !result->help_packages.len) {
        result->help_member = false;
        str_free(&result->help_topic);
        str_free(&result->help_fallback_topic);
    }

done:
    r_lsp_analysis_diagnostics_free(&diagnostics);
    r_lsp_scope_table_free(&scopes);
    r_lsp_parse_free(&ast);
}

static void comment_hover(RHover *result, const RLexComment *comment, int col) {
    if (!comment->roxygen) return;
    size_t at = 0;
    StrView tag = r_lsp_roxygen_tag(str_view(&comment->text), &at);
    if (!tag.len) return;
    int start = comment->range.col + (int)at, end = start + (int)tag.len + 1;
    if (col < start || col >= end) return;
    const RLspVocabEntry *entry = find_vocab(r_lsp_roxygen_vocab, tag);
    if (!entry) return;
    result->found = true;
    result->text = str_printf("%s\n\n%s", entry->detail, entry->doc);
    result->range = comment->range;
    result->range.col = start;
    result->range.end_col = end;
}

static void token_hover(RHover *result, const RLexToken *token, const StrView *lines, size_t count, int line, int col) {
    result->range = token->range;
    StrView name = str_view(&token->text);
    switch (token->kind) {
    case R_TOKEN_IDENT:
        identifier_hover(result, lines, count, name, line, col);
        break;
    case R_TOKEN_OP: {
        const RLspVocabEntry *entry = find_vocab(r_lsp_operator_vocab, name);
        if (entry) {
            result->text = str_printf("%s  (%s)\n\n%s", entry->name, entry->detail, entry->doc);
        } else if (name.len > 2 && name.ptr[0] == '%') {
            result->text = str_from(name);
            str_append(&result->text, SV_LIT("\n\nAn infix operator. In R any `%name%` is an ordinary function, called "
                                             "between its two arguments."));
        }
        result->found = result->text.len != 0;
        break;
    }
    case R_TOKEN_STR:
    case R_TOKEN_NUM: break;
    default: {
        const RLspVocabEntry *entry = find_vocab(r_lsp_keyword_vocab, name);
        if (!entry) entry = find_vocab(r_lsp_constant_vocab, name);
        if (entry) {
            result->found = true;
            result->text = str_printf("%s\n\n%s", entry->detail, entry->doc);
        }
        break;
    }
    }
}

RHover r_lsp_hover(const StrView *lines, size_t count, int line, int col) {
    RHover result = {0};
    RLexResult lex = r_lsp_tokenize(lines, count, true);
    for (size_t i = 0; i < lex.comments.len; ++i) {
        const RLexComment *comment = &lex.comments.items[i];
        if (r_lsp_range_contains(comment->range, line, col)) {
            comment_hover(&result, comment, col);
            r_lsp_lex_free(&lex);
            return result;
        }
    }
    for (size_t i = 0; i < lex.tokens.len; ++i) {
        const RLexToken *token = &lex.tokens.items[i];
        if (token->kind != R_TOKEN_NEWLINE && token->kind != R_TOKEN_END &&
            r_lsp_range_contains(token->range, line, col)) {
            token_hover(&result, token, lines, count, line, col);
            break;
        }
    }
    r_lsp_lex_free(&lex);
    return result;
}

void r_lsp_hover_free(RHover *hover) {
    str_free(&hover->text);
    str_free(&hover->help_topic);
    str_free(&hover->help_package);
    str_free(&hover->help_fallback_topic);
    strlist_free(&hover->help_packages);
}
