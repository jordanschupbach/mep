#include "nix_lsp_inspect.h"

#include <ctype.h>
#include <string.h>

#include "base/sort.h"

typedef struct StringSearch {
    int offset;
    bool found;
} StringSearch;

static bool search_strings(NixAstNode *node, void *context) {
    StringSearch *search = context;
    const int off = search->offset;
    if (node->end < off || node->start > off || search->found) return false;
    if ((node->kind == NIX_AST_STRING || node->kind == NIX_AST_IND_STRING) &&
        node->start < off && off < node->end) {
        for (size_t i = 0; i < node->kids.len; ++i) {
            const NixAstNode *child = node->kids.items[i];
            if (child->start <= off && off <= child->end) return true;
        }
        search->found = true;
        return false;
    }
    return true;
}

static bool in_comment_or_string(const NixParseResult *parse, int off) {
    for (size_t i = 0; i < parse->comment_count; ++i) {
        const NixParseComment *comment = &parse->comments[i];
        if (comment->start < off && off <= comment->end && (!comment->block || off < comment->end))
            return true;
    }
    StringSearch search = {.offset = off};
    nix_lsp_walk(parse->root, search_strings, &search);
    return search.found;
}

typedef struct SelectionSearch {
    int offset;
    bool static_only;
    NixAstNode *node;
    size_t element;
} SelectionSearch;

static bool search_selections(NixAstNode *node, void *context) {
    SelectionSearch *search = context;
    if (node->kind != NIX_AST_SELECT && node->kind != NIX_AST_HAS_ATTR) return true;
    for (size_t i = 0; i < node->path.len; ++i) {
        const NixAstAttrName *name = &node->path.items[i];
        if (search->static_only && name->dynamic) continue;
        if (name->start <= search->offset && search->offset <= name->end) {
            search->node = node;
            search->element = i;
        }
    }
    return true;
}

static Str preview(NixLspText text, const NixAstNode *value, size_t limit) {
    return nix_lsp_one_line(nix_lsp_slice(text, value->start, value->end), limit);
}

static void append_preview(Str *out, NixLspText text, const NixAstNode *value, size_t limit) {
    Str summary = preview(text, value, limit);
    str_append(out, str_view(&summary));
    str_free(&summary);
}

typedef struct CompletionOutput {
    NixCompletionVisitor visitor;
    void *context;
    StrMap seen;
    int start, end;
} CompletionOutput;

static void complete(CompletionOutput *out, StrView name, NixCompletionKind kind, StrView detail,
                     const NixLspBuiltin *builtin) {
    bool added;
    strmap_put(&out->seen, name, &added);
    if (added) out->visitor((NixCompletion){name, detail, kind, out->start, out->end, builtin}, out->context);
}

static void complete_builtins(CompletionOutput *out, bool members) {
    size_t count;
    const NixLspBuiltin *builtins = nix_lsp_builtin_table(&count);
    for (size_t i = 0; i < count; ++i) {
        const NixLspBuiltin *builtin = &builtins[i];
        if (members ? !builtin->member : (!builtin->bare || strcmp(builtin->name, "builtins") == 0)) continue;
        const NixCompletionKind kind = strcmp(builtin->kind, "function") == 0 ?
                                       NIX_COMPLETION_FUNCTION : NIX_COMPLETION_CONSTANT;
        Str signature = nix_lsp_builtin_signature(builtin);
        complete(out, sv_from_cstr(builtin->name), kind, str_view(&signature), builtin);
        str_free(&signature);
    }
}

static void complete_selection(CompletionOutput *out, NixLspText text, const NixParseResult *parse,
                               const NixLspIndex *index, int start) {
    SelectionSearch search = {.offset = start};
    nix_lsp_walk(parse->root, search_selections, &search);
    if (!search.node) return;

    const NixAstNode *base = search.node->e;
    if (search.element == 0 && base && base->kind == NIX_AST_VAR && sv_eq_cstr(base->name, "builtins")) {
        const NixUse *use = nix_lsp_use_of(index, base);
        if (use && use->def && use->def->kind == NIX_DEF_BUILTIN) {
            complete_builtins(out, true);
            return;
        }
    }
    const NixAstNode *attrs = nix_lsp_attrs_before(index, search.node, search.element, true);
    if (!attrs) return;
    for (size_t i = 0; i < attrs->attrs.len; ++i) {
        const NixAstAttrDef *attr = &attrs->attrs.items[i];
        NixCompletionKind kind = NIX_COMPLETION_FIELD;
        if (attr->value && attr->value->kind == NIX_AST_LAMBDA) kind = NIX_COMPLETION_FUNCTION;
        if (attr->value && attr->value->kind == NIX_AST_ATTRS) kind = NIX_COMPLETION_MODULE;
        if (attr->kind == NIX_AST_ATTR_DEF_PLAIN && attr->value) {
            Str summary = preview(text, attr->value, 60);
            complete(out, attr->name, kind, str_view(&summary), NULL);
            str_free(&summary);
        } else {
            complete(out, attr->name, kind, SV_LIT("inherited"), NULL);
        }
    }
}

static int scope_size(const void *a, const void *b, void *context) {
    (void)context;
    const NixScope *left = *(const NixScope *const *)a;
    const NixScope *right = *(const NixScope *const *)b;
    const int lhs = left->end - left->start, rhs = right->end - right->start;
    return (lhs > rhs) - (lhs < rhs);
}

static NixAstNode *with_expression(const NixScope *scope) {
    return scope->node->kids.len ? scope->node->kids.items[0] : NULL;
}

static void complete_scope(CompletionOutput *out, const NixLspIndex *index, const NixScope *scope) {
    if (scope->kind == NIX_SCOPE_WITH) {
        const NixAstNode *attrs = nix_lsp_static_attrs(index, with_expression(scope));
        if (attrs) {
            for (size_t i = 0; i < attrs->attrs.len; ++i)
                complete(out, attrs->attrs.items[i].name, NIX_COMPLETION_FIELD, SV_LIT("from `with`"), NULL);
        }
        return;
    }
    const size_t count = strmap_len(&scope->vars);
    size_t *order = strmap_sorted_order(&scope->vars);
    for (size_t i = 0; i < count; ++i) {
        const NixDef *def = *(NixDef *const *)strmap_value_at(&scope->vars, order[i]);
        const char *detail = def->kind == NIX_DEF_LET ? "let" :
                             def->kind == NIX_DEF_REC ? "rec attribute" : "argument";
        const NixCompletionKind kind = def->value && def->value->kind == NIX_AST_LAMBDA ?
                                       NIX_COMPLETION_FUNCTION : NIX_COMPLETION_VARIABLE;
        complete(out, def->name, kind, sv_from_cstr(detail), NULL);
    }
    free(order);
}

void nix_lsp_completions(NixLspText text, const NixParseResult *parse, const NixLspIndex *index,
                         int line, int col, NixCompletionVisitor visitor, void *context) {
    const int off = nix_lsp_offset(text, line, col);
    if (in_comment_or_string(parse, off)) return;

    int start = off;
    while (start > 0) {
        const unsigned char c = (unsigned char)text.source.ptr[start - 1];
        if (!(isalnum(c) || c == '_' || c == '\'' || c == '-')) break;
        --start;
    }
    const NixLspTextRange cursor = nix_lsp_range(text, start, start);
    CompletionOutput out = {.visitor = visitor, .context = context, .start = cursor.col, .end = col};
    strmap_init(&out.seen, sizeof(bool));
    if (start > 0 && text.source.ptr[start - 1] == '.') {
        complete_selection(&out, text, parse, index, start);
    } else {
        ARRAY(const NixScope *) scopes = {0};
        for (size_t i = 0; i < index->scopes.len; ++i) {
            const NixScope *scope = index->scopes.items[i];
            if (scope->kind != NIX_SCOPE_GLOBAL && scope->start <= off && off <= scope->end)
                array_push(&scopes, scope);
        }
        sort_like_std(scopes.items, scopes.len, sizeof(*scopes.items), scope_size, NULL);
        for (size_t i = 0; i < scopes.len; ++i) complete_scope(&out, index, scopes.items[i]);
        array_free(&scopes);

        complete(&out, SV_LIT("builtins"), NIX_COMPLETION_MODULE, SV_LIT("builtins"), NULL);
        complete_builtins(&out, false);
        static const char *const keywords[] = {"if", "then", "else", "let", "in", "with", "assert", "rec", "inherit", "or"};
        for (size_t i = 0; i < sizeof(keywords) / sizeof(*keywords); ++i)
            complete(&out, sv_from_cstr(keywords[i]), NIX_COMPLETION_KEYWORD, SV_LIT("keyword"), NULL);
    }
    strmap_free(&out.seen);
}

static void append_comment(Str *out, NixLspText text, const NixParseResult *parse, int start) {
    Str comment = nix_lsp_doc_comment(text, parse, start);
    if (comment.len) {
        str_push(out, '\n');
        str_append(out, str_view(&comment));
        str_push(out, '\n');
    }
    str_free(&comment);
}

static void builtin_hover(NixHover *hover, const NixLspBuiltin *builtin) {
    hover->builtin = builtin;
    Str signature = nix_lsp_builtin_signature(builtin);
    hover->markdown = str_printf("```nix\n%s\n```\n*builtin %s*", str_cstr(&signature), builtin->kind);
    str_free(&signature);
    if (builtin->bare || builtin->dunder)
        str_append_cstr(&hover->markdown, " — in scope everywhere as ");
    if (builtin->bare) str_appendf(&hover->markdown, "`%s`", builtin->name);
    if (builtin->dunder) str_appendf(&hover->markdown, "%s`__%s`", builtin->bare ? ", " : "", builtin->name);
    if (*builtin->experimental)
        str_appendf(&hover->markdown, " — needs experimental feature `%s`", builtin->experimental);
    str_push(&hover->markdown, '\n');
}

static void def_hover(NixHover *hover, NixLspText text, const NixParseResult *parse, const NixDef *def) {
    if (def->kind == NIX_DEF_BUILTIN) {
        builtin_hover(hover, def->builtin);
        return;
    }
    const int line = nix_lsp_line_at(text.line_starts, text.line_count, def->name_start) + 1;
    Str *out = &hover->markdown;
    str_append_cstr(out, "```nix\n");
    switch (def->kind) {
        case NIX_DEF_LET:
        case NIX_DEF_REC:
            if (def->attr_kind == NIX_AST_ATTR_DEF_PLAIN && def->value) {
                str_append(out, def->name);
                str_append_cstr(out, " = ");
                append_preview(out, text, def->value, 80);
                str_push(out, '\n');
            } else {
                str_append_cstr(out, "inherit ");
                str_append(out, def->name);
                str_append_cstr(out, ";\n");
            }
            str_appendf(out, "```\n%s, line %d\n", def->kind == NIX_DEF_LET ? "`let` binding" : "`rec` attribute", line);
            break;
        case NIX_DEF_FORMAL:
            str_append_cstr(out, "{ ");
            str_append(out, def->name);
            if (def->value) {
                str_append_cstr(out, " ? ");
                append_preview(out, text, def->value, 60);
            }
            str_appendf(out, ", ... }:\n```\nnamed argument of the function at line %d\n", line);
            break;
        case NIX_DEF_ARG:
            str_append(out, def->name);
            str_appendf(out, ":\n```\nargument of the function at line %d\n", line);
            break;
        case NIX_DEF_BUILTIN:
            break;
    }
    append_comment(out, text, parse, def->binding_start ? def->binding_start : def->name_start);
}

static void dynamic_hover(Str *out, NixLspText text, const NixLspIndex *index, const NixUse *use, StrView name) {
    str_append_cstr(out, "from ");
    bool first = true;
    for (const NixScope *scope = use->scope; scope; scope = scope->up) {
        if (scope->kind != NIX_SCOPE_WITH) continue;
        NixAstNode *expression = with_expression(scope);
        if (!first) str_append_cstr(out, ", else ");
        first = false;
        str_append_cstr(out, "`with ");
        if (expression) append_preview(out, text, expression, 50);
        str_append_cstr(out, ";`");
        const NixAstNode *attrs = nix_lsp_static_attrs(index, expression);
        if (!attrs) continue;
        for (size_t i = 0; i < attrs->attrs.len; ++i) {
            const NixAstAttrDef *attr = &attrs->attrs.items[i];
            if (!attr->value || !sv_eq(attr->name, name)) continue;
            str_append_cstr(out, " (= `");
            append_preview(out, text, attr->value, 60);
            str_append_cstr(out, "`)");
        }
    }
    str_push(out, '\n');
}

static void selection_hover(NixHover *hover, NixLspText text, const NixParseResult *parse,
                            const NixLspIndex *index, SelectionSearch search) {
    const NixAstAttrName *name = &search.node->path.items[search.element];
    hover->range = nix_lsp_range(text, name->start, name->end);
    const NixAstNode *base = search.node->e;
    if (search.element == 0 && base && base->kind == NIX_AST_VAR && sv_eq_cstr(base->name, "builtins")) {
        const NixLspBuiltin *builtin = nix_lsp_find_builtin(name->name);
        if (builtin) {
            hover->found = true;
            builtin_hover(hover, builtin);
            return;
        }
    }
    const NixAstNode *attrs = nix_lsp_attrs_before(index, search.node, search.element, false);
    if (!attrs) return;
    for (size_t i = 0; i < attrs->attrs.len; ++i) {
        const NixAstAttrDef *attr = &attrs->attrs.items[i];
        if (!sv_eq(attr->name, name->name)) continue;
        hover->found = true;
        str_append_cstr(&hover->markdown, "```nix\n");
        str_append(&hover->markdown, attr->name);
        str_append_cstr(&hover->markdown, " = ");
        if (attr->value) append_preview(&hover->markdown, text, attr->value, 80);
        else str_append_cstr(&hover->markdown, "…");
        str_append_cstr(&hover->markdown, "\n```\n");
        append_comment(&hover->markdown, text, parse, attr->pos);
        return;
    }
}

NixHover nix_lsp_hover(NixLspText text, const NixParseResult *parse, const NixLspIndex *index, int offset) {
    NixHover hover = {0};
    NixAstNode *var = nix_lsp_var_at(parse->root, offset);
    if (var) {
        const NixUse *use = nix_lsp_use_of(index, var);
        hover.range = nix_lsp_range(text, var->start, var->end);
        if (use) {
            hover.found = true;
            if (use->def) {
                def_hover(&hover, text, parse, use->def);
            } else {
                str_append_cstr(&hover.markdown, "```nix\n");
                str_append(&hover.markdown, var->name);
                str_append_cstr(&hover.markdown, "\n```\n");
                if (use->dynamic) dynamic_hover(&hover.markdown, text, index, use, var->name);
                else str_append_cstr(&hover.markdown, "undefined variable\n");
            }
            return hover;
        }
    }
    SelectionSearch search = {.offset = offset, .static_only = true};
    nix_lsp_walk(parse->root, search_selections, &search);
    if (search.node) selection_hover(&hover, text, parse, index, search);
    if (hover.found) return hover;
    const NixDef *def = nix_lsp_decl_at(index, offset);
    if (def) {
        hover.found = true;
        hover.range = nix_lsp_range(text, def->name_start, def->name_end);
        def_hover(&hover, text, parse, def);
    }
    return hover;
}
