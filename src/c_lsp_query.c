#include "c_lsp_query.h"

#include "c_ast_parse_unit.h"
#include "c_lsp_symbols.h"
#include "c_lsp_vocab.h"
#include "c_lsp_macros.h"

typedef struct HeaderContext {
    CLspQuery *query;
    StrView path;
    CLspDiags *diags;
} HeaderContext;

static void add_enum(void *context, const CNode *tag, const CNode *entry) {
    HeaderContext *ctx = context;
    CLspQuery *query = ctx->query;
    StrView name = str_view(&entry->name);
    if (c_lsp_scope_index(&query->scopes.globals, name) != SIZE_MAX) return;
    CLspBinding binding;
    c_lsp_binding_enumerator(&binding, tag, entry, ctx->path);
    if (query->scopes.stack.len) {
        c_lsp_binding_declare(&query->bindings, &query->scopes, binding);
    } else {
        size_t index = c_lsp_binding_append(&query->bindings, binding);
        c_lsp_scope_bind_global(&query->scopes, name, index);
    }
}

static void add_tags(void *context, const CNode *decl) {
    HeaderContext *ctx = context;
    c_lsp_register_tags(&ctx->query->types, decl, ctx, add_enum);
}

static void add_header_binding(void *context, const CNode *node, CLspBindingKind kind,
                               unsigned flags, bool definition) {
    (void)flags;
    (void)definition;
    HeaderContext *ctx = context;
    CLspQuery *query = ctx->query;
    if (kind == C_LSP_BIND_TYPEDEF) c_lsp_register_typedef(&query->types, node, false);
    StrView name = str_view(&node->name);
    if (c_lsp_scope_index(&query->scopes.globals, name) != SIZE_MAX) return;
    CLspBinding binding;
    c_lsp_binding_make(&binding, node, kind, node->flags, ctx->path);
    binding.used = true;
    size_t index = c_lsp_binding_append(&query->bindings, binding);
    c_lsp_scope_bind_global(&query->scopes, name, index);
}

static void add_header(void *context, StrView path, CAstFrontend *frontend) {
    CLspQuery *query = context;
    CNode *unit = c_ast_parse_unit(frontend, NULL);
    array_push(&query->headers, unit);
    c_lsp_macros_collect(&query->macros, frontend, false);
    HeaderContext ctx = {.query = query, .path = path};
    c_lsp_visit_file_bindings(unit, &ctx, add_header_binding, add_tags);
}

static void add_main_binding(void *context, const CNode *node, CLspBindingKind kind,
                             unsigned flags, bool definition) {
    HeaderContext *ctx = context;
    CLspQuery *query = ctx->query;
    if (kind == C_LSP_BIND_TYPEDEF) c_lsp_register_typedef(&query->types, node, true);
    const size_t index = c_lsp_scope_index(&query->scopes.globals, str_view(&node->name));
    if (index != SIZE_MAX && !query->bindings.items[index].path.len) {
        CLspBinding *previous = &query->bindings.items[index];
        if (definition && previous->is_definition && kind != C_LSP_BIND_TYPEDEF && ctx->diags)
            c_lsp_diag_take(ctx->diags, node->name_pos, node->name_end_col, C_LSP_DIAG_ERROR, "redefinition",
                str_printf("`%s` is already defined on line %d", str_cstr(&node->name), previous->pos.line + 1));
        if (definition) c_lsp_binding_define(previous, node, flags);
        return;
    }
    CLspBinding binding;
    c_lsp_binding_make(&binding, node, kind, flags, SV_LIT(""));
    binding.is_definition = definition;
    c_lsp_binding_declare(&query->bindings, &query->scopes, binding);
}

void c_lsp_query_init_with_diagnostics(CLspQuery *query, const StrView *lines, size_t count, StrView directory,
                                       CLspDiags *diags) {
    *query = (CLspQuery){0};
    c_ast_frontend_read(&query->frontend, lines, count);
    if (!diags) query->regions = c_lsp_cursor_regions(&query->frontend);
    query->unit = c_ast_parse_unit(&query->frontend, NULL);
    c_lsp_scopes_init(&query->scopes);
    c_lsp_types_init(&query->types);
    c_lsp_macros_init(&query->macros);
    c_lsp_macros_collect(&query->macros, &query->frontend, true);

    ARRAY(CLspIncludeDirective) includes = ARRAY_INIT;
    for (size_t i = 0; i < query->frontend.directives.len; ++i) {
        const CAstFrontendDirective *d = &query->frontend.directives.items[i];
        if (d->active && d->parsed.kind == C_AST_PP_INCLUDE)
            array_push(&includes, ((CLspIncludeDirective){d->parsed.header, d->parsed.angled}));
    }
    query->includes = c_lsp_collect_includes(includes.items, includes.len, directory, query, add_header);
    array_free(&includes);
    c_lsp_scope_push(&query->scopes);
    HeaderContext context = {.query = query, .diags = diags};
    c_lsp_visit_file_bindings(query->unit, &context, add_main_binding, add_tags);
}

void c_lsp_query_init(CLspQuery *query, const StrView *lines, size_t count, StrView directory) {
    c_lsp_query_init_with_diagnostics(query, lines, count, directory, NULL);
}

void c_lsp_query_register_local_tags(CLspQuery *query, const CNode *declaration) {
    HeaderContext context = {.query = query};
    add_tags(&context, declaration);
}

void c_lsp_query_free(CLspQuery *query) {
    c_lsp_cursor_regions_free(&query->regions);
    c_lsp_includes_free(&query->includes);
    c_lsp_macros_free(&query->macros);
    c_lsp_types_free(&query->types);
    c_lsp_scopes_free(&query->scopes);
    c_lsp_bindings_free(&query->bindings);
    for (size_t i = 0; i < query->headers.len; ++i) c_ast_node_free(query->headers.items[i]);
    array_free(&query->headers);
    c_ast_node_free(query->unit);
    c_ast_frontend_free(&query->frontend);
}

static void add_local(void *context, const CNode *decl, const CNode *entry) {
    HeaderContext *ctx = context;
    CLspQuery *query = ctx->query;
    CLspBindingKind kind = C_LSP_BIND_PARAMETER;
    unsigned flags = 0;
    if (decl) {
        kind = decl->flags & C_AST_FLAG_Typedef ? C_LSP_BIND_TYPEDEF : C_LSP_BIND_VARIABLE;
        flags = decl->flags | entry->flags;
    }
    CLspBinding binding;
    c_lsp_binding_make(&binding, entry, kind, flags, SV_LIT(""));
    binding.used = true;
    c_lsp_binding_declare(&query->bindings, &query->scopes, binding);
}

static void finish_local(void *context, const CNode *decl) {
    HeaderContext *ctx = context;
    add_tags(ctx, decl);
    if (!(decl->flags & C_AST_FLAG_Typedef)) return;
    for (size_t i = 0; i < decl->kids.len; ++i) {
        const CNode *entry = decl->kids.items[i];
        if (entry->kind == C_AST_NODE_Declarator && entry->name.len)
            c_lsp_register_typedef(&ctx->query->types, entry, true);
    }
}

void c_lsp_query_locals(CLspQuery *query, CPos position) {
    c_lsp_scope_push(&query->scopes);
    HeaderContext context = {.query = query};
    const CNode *fn = c_lsp_enclosing_function(query->unit, position.line);
    c_lsp_visit_locals(fn, position, &context, add_local, finish_local);
}

const CAstFrontendDirective *c_lsp_query_directive(const CLspQuery *query, int line) {
    for (size_t i = 0; i < query->frontend.directives.len; ++i) {
        const CAstFrontendDirective *d = &query->frontend.directives.items[i];
        if (d->span.start.line <= line && line <= d->span.end.line) return d;
    }
    return NULL;
}

const CLspBinding *c_lsp_query_lookup(const CLspQuery *query, StrView name) {
    size_t index = c_lsp_scope_lookup(&query->scopes, name);
    return index == SIZE_MAX ? NULL : &query->bindings.items[index];
}

static void definition(CLspQuery *query, StrView line, CPos cursor, CLspDefinitionResult *out) {
    const CAstFrontendDirective *d = c_lsp_query_directive(query, cursor.line);
    if (d && d->parsed.kind == C_AST_PP_INCLUDE && d->parsed.header.len &&
        cursor.col >= d->parsed.header_col && cursor.col < d->parsed.header_end_col) {
        StrView path = c_lsp_resolved_include(&query->includes, d->parsed.header);
        out->path = str_from(path);
        out->found = path.len != 0;
        return;
    }

    CLspCursorWord word = c_lsp_cursor_word(line, cursor.col, true);
    if (word.start == word.end || c_lsp_cursor_in_region(&query->regions, cursor)) return;
    StrView name = sv_sub(line, (size_t)word.start, (size_t)(word.end - word.start));
    bool member = c_lsp_cursor_after_member(line, word.start);
    if (member) {
        c_lsp_query_locals(query, cursor);
        const CNode *record = c_lsp_member_record(&query->types, &query->scopes, &query->bindings,
                                                  line, word.start, NULL);
        const CNode *field = c_lsp_find_field(record, name);
        if (field) {
            out->found = true;
            out->position = field->name_pos;
            return;
        }
    }
    const CLspMacro *macro = strmap_get(&query->macros, name);
    if (macro) {
        out->found = true;
        out->position = macro->position;
        return;
    }

    if (!member) c_lsp_query_locals(query, cursor);
    const CLspBinding *binding = c_lsp_query_lookup(query, name);
    if (binding) {
        out->found = true;
        out->position = binding->pos;
        out->path = str_from(str_view(&binding->path));
    }
}

void c_lsp_definition(const StrView *lines, size_t count, CPos cursor, StrView directory, CLspDefinitionResult *out) {
    *out = (CLspDefinitionResult){0};
    if (cursor.line < 0 || (size_t)cursor.line >= count) return;
    CLspQuery query;
    c_lsp_query_init(&query, lines, count, directory);
    definition(&query, lines[cursor.line], cursor, out);
    c_lsp_query_free(&query);
}

void c_lsp_definition_free(CLspDefinitionResult *result) {
    str_free(&result->path);
}

static Str header_hover(StrView header) {
    Str text = {0};
    if (c_lsp_knows_header(header)) {
        str_push(&text, '<');
        str_append(&text, header);
        str_appendf(&text, ">\n\nA standard header. This server knows %zu names from it.",
                    c_lsp_header_member_count(header));
    } else {
        str_append(&text, header);
        str_append_cstr(&text, "\n\nThis server has no declarations for this header, so it stops reporting "
                              "undeclared names in this file.");
    }
    return text;
}

static bool keyword_hover(StrView name, Str *text) {
    if (!c_ast_keyword(name) && !sv_eq_cstr(name, "bool") && !sv_eq_cstr(name, "true") &&
        !sv_eq_cstr(name, "false")) return false;
    const CLspVocab vocab = c_lsp_keyword_vocab();
    for (size_t i = 0; i < vocab.count; ++i) {
        const CLspVocabEntry *entry = &vocab.items[i];
        if (!sv_eq_cstr(name, entry->name)) continue;
        str_appendf(text, "%s -- %s\n\n%s", entry->name, entry->detail, entry->doc);
        return true;
    }
    return false;
}

static bool standard_hover(StrView name, Str *text) {
    CLspVocabEntry entry;
    if (!c_lsp_lookup_standard_name(name, &entry)) return false;
    *text = str_from_cstr(entry.detail);
    StrView header = c_lsp_header_of(name);
    if (header.len) {
        str_append_cstr(text, "\n\n<");
        str_append(text, header);
        str_push(text, '>');
    }
    if (entry.doc[0]) {
        str_append_cstr(text, "\n\n");
        str_append_cstr(text, entry.doc);
    }
    return true;
}

static bool member_hover(CLspQuery *query, StrView line, int start, StrView name, Str *text) {
    CType type = {0};
    const CNode *record = c_lsp_member_record(&query->types, &query->scopes, &query->bindings, line, start, &type);
    const CNode *field = c_lsp_find_field(record, name);
    if (field) {
        *text = c_lsp_describe_declaration(field);
        str_append_cstr(text, "\n\nA member of ");
        str_append(text, str_view(&type.base));
    }
    c_ast_type_clear(&type);
    return field != NULL;
}

static void hover(CLspQuery *query, StrView line, CPos cursor, CLspHoverResult *out) {
    const CAstFrontendDirective *record = c_lsp_query_directive(query, cursor.line);
    if (record) {
        const CAstDirective *d = &record->parsed;
        if ((d->kind == C_AST_PP_INCLUDE || d->kind == C_AST_PP_EMBED) && d->header.len &&
            cursor.col >= d->header_col && cursor.col < d->header_end_col) {
            *out = (CLspHoverResult){header_hover(d->header), cursor.line, d->header_col, d->header_end_col, true};
            return;
        }
    }

    CLspCursorWord word = c_lsp_cursor_word(line, cursor.col, true);
    if (word.start == word.end || c_lsp_cursor_in_region(&query->regions, cursor)) return;
    out->line = cursor.line;
    out->start = word.start;
    out->end = word.end;
    StrView name = sv_sub(line, (size_t)word.start, (size_t)(word.end - word.start));
    const bool member = c_lsp_cursor_after_member(line, word.start);
    if (member) {
        c_lsp_query_locals(query, cursor);
        if (member_hover(query, line, word.start, name, &out->text)) {
            out->found = true;
            return;
        }
    }

    if (keyword_hover(name, &out->text)) {
        out->found = true;
        return;
    }
    const CLspMacro *macro = strmap_get(&query->macros, name);
    if (macro) {
        out->found = true;
        out->text = c_lsp_render_macro(name, macro->function_like, &macro->parameters, str_view(&macro->body));
        return;
    }

    if (!member) c_lsp_query_locals(query, cursor);
    const CLspBinding *binding = c_lsp_query_lookup(query, name);
    if (binding) {
        out->found = true;
        out->text = str_from(str_view(&binding->detail));
        if (binding->pos.line != cursor.line)
            str_appendf(&out->text, "\n\nDeclared on line %d", binding->pos.line + 1);
        return;
    }
    out->found = standard_hover(name, &out->text);
}

void c_lsp_hover(const StrView *lines, size_t count, CPos cursor, CLspHoverResult *out) {
    *out = (CLspHoverResult){0};
    if (cursor.line < 0 || (size_t)cursor.line >= count) return;
    CLspQuery query;
    c_lsp_query_init(&query, lines, count, SV_LIT(""));
    hover(&query, lines[cursor.line], cursor, out);
    c_lsp_query_free(&query);
}

void c_lsp_hover_free(CLspHoverResult *hover) {
    str_free(&hover->text);
}
