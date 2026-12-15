#include "apl_lsp_queries.h"

#include "apl_lsp_hover.h"
#include "apl_lsp_references.h"
#include "base/map.h"

static const AplTokens *tokens_at(const AplAnalysis *doc, int line) {
    return line >= 0 && (size_t)line < doc->lines.len ? &doc->tokens[line] : NULL;
}

static AplFunctionFields fields(const AplAnalysisDefinition *def) {
    return (AplFunctionFields){def->kind, str_view(&def->name), str_view(&def->header), str_view(&def->result),
        str_view(&def->left), str_view(&def->right), str_view(&def->left_operand), str_view(&def->right_operand),
        def->left_optional};
}

typedef ARRAY(StrView) LocalViews;

static LocalViews local_views(const StrList *locals) {
    LocalViews views = {0};
    array_reserve(&views, locals->len);
    for (size_t i = 0; i < locals->len; i++) array_push(&views, str_view(&locals->items[i]));
    return views;
}

typedef struct DefinitionSearch {
    const AplAnalysis *origin;
    AplQueryLocations *result;
} DefinitionSearch;

static void add_location(const AplResolveDocument *resolved, size_t index, void *context) {
    DefinitionSearch *search = context;
    const AplAnalysis *doc = resolved->owner;
    const StrView path = doc == search->origin ? (StrView){0} : resolved->path;
    array_push(search->result, ((AplQueryLocation){path, doc->definitions.items[index].selection}));
}

AplQueryLocations apl_lsp_definition_at(const AplAnalysis *doc, const AplResolveDocument *const *workspace,
                                        size_t count, int line, int col) {
    AplQueryLocations out = {0};
    const AplTokens *tokens = tokens_at(doc, line);
    AplNameSpan name;
    if (!tokens || !apl_lsp_name_at(tokens, col, &name)) return out;
    const int fn = apl_lsp_enclosing_function(&doc->resolve_view, line, col, true);
    if (fn >= 0 && sv_find_char(name.text, '.', 0) == SV_NPOS) {
        const AplAnalysisDefinition *function = &doc->definitions.items[fn];
        for (size_t i = 0; i < doc->definitions.len; i++) {
            const AplAnalysisDefinition *def = &doc->definitions.items[i];
            if (def->kind == APL_DEF_LABEL && def->owner == fn && sv_eq(str_view(&def->name), name.text)) {
                array_push(&out, ((AplQueryLocation){.range = def->selection}));
                return out;
            }
        }
        const AplFunctionFields info = fields(function);
        LocalViews locals = local_views(&function->locals);
        const bool local = *apl_lsp_local_role(&info, locals.items, locals.len, name.text) != '\0';
        array_free(&locals);
        if (local) {
            const int row = function->range.line;
            const AplTokens *header = &doc->tokens[row];
            for (size_t i = 0; i < header->len; i++) {
                const AplToken *token = &header->items[i];
                if ((token->kind == APL_TOK_NAME || token->kind == APL_TOK_SYS_NAME) && sv_eq(token->text, name.text)) {
                    array_push(&out, ((AplQueryLocation){.range = {row, token->col, row, token->end}}));
                    return out;
                }
            }
        }
    }
    DefinitionSearch search = {doc, &out};
    apl_lsp_resolve(&doc->resolve_view, workspace, count, name.text, line, col, add_location, &search);
    return out;
}

static uint64_t position_key(int line, int col) {
    return (uint64_t)(uint32_t)line << 32 | (uint32_t)col;
}

typedef struct ReferenceSearch {
    IntMap definitions;
    AplQueryReferences *result;
} ReferenceSearch;

static void add_reference(size_t line, int col, int end, bool qualified, void *context) {
    ReferenceSearch *search = context;
    const int row = (int)line;
    const bool definition = !qualified && intmap_has(&search->definitions, position_key(row, col));
    array_push(search->result, ((AplQueryReference){{row, col, row, end}, definition}));
}

AplQueryReferences apl_lsp_references_at(const AplAnalysis *doc, int line, int col) {
    AplQueryReferences out = {0};
    const AplTokens *tokens = tokens_at(doc, line);
    AplNameSpan name;
    if (!tokens || !apl_lsp_name_at(tokens, col, &name) || sv_find_char(name.text, '.', 0) != SV_NPOS) return out;
    ReferenceSearch search = {.result = &out};
    intmap_init(&search.definitions, sizeof(bool));
    for (size_t i = 0; i < doc->definitions.len; i++) {
        const AplAnalysisDefinition *def = &doc->definitions.items[i];
        if (sv_eq(str_view(&def->name), name.text))
            intmap_put(&search.definitions, position_key(def->selection.line, def->selection.col), NULL);
    }
    apl_lsp_visit_references(doc->tokens, doc->lines.len, name.text, add_reference, &search);
    intmap_free(&search.definitions);
    return out;
}

AplQueryRenameTarget apl_lsp_prepare_rename(const AplAnalysis *doc, int line, int col) {
    const AplTokens *tokens = tokens_at(doc, line);
    AplNameSpan name;
    if (!tokens || !apl_lsp_rename_target(tokens, col, &name)) return (AplQueryRenameTarget){0};
    return (AplQueryRenameTarget){true, {line, name.col, line, name.end}, name.text};
}

AplQueryRename apl_lsp_rename_at(const AplAnalysis *doc, int line, int col, StrView new_name) {
    AplQueryRename out = {0};
    const AplQueryRenameTarget target = apl_lsp_prepare_rename(doc, line, col);
    if (!target.found) out.error = str_from(SV_LIT("no name here"));
    else if (!apl_lsp_valid_rename(new_name)) {
        out.error = str_from(SV_LIT("'"));
        str_append(&out.error, new_name);
        str_append(&out.error, SV_LIT("' is not an APL name"));
    } else {
        AplQueryReferences refs = apl_lsp_references_at(doc, target.range.line, target.range.col);
        for (size_t i = 0; i < refs.len; i++) array_push(&out.ranges, refs.items[i].range);
        array_free(&refs);
    }
    return out;
}

typedef struct SignatureSearch {
    const AplAnalysis *doc;
    const AplResolveDocument *const *workspace;
    size_t count;
    int line;
    bool right_argument;
    AplQuerySignature result;
} SignatureSearch;

static void signature_definition(const AplResolveDocument *resolved, size_t index, void *context) {
    SignatureSearch *search = context;
    if (search->result.found) return;
    const AplAnalysis *doc = resolved->owner;
    const AplAnalysisDefinition *def = &doc->definitions.items[index];
    if (def->kind != APL_DEF_TRADFN && def->kind != APL_DEF_TRADOP &&
        def->kind != APL_DEF_DFN && def->kind != APL_DEF_DOP) return;
    const AplFunctionFields info = fields(def);
    search->result.found = true;
    search->result.signature = apl_lsp_function_signature(&info, search->right_argument);
    search->result.documentation = str_view(&def->doc);
}

static bool signature_name(const AplToken *token, bool right_argument, void *context) {
    SignatureSearch *search = context;
    search->right_argument = right_argument;
    apl_lsp_resolve(&search->doc->resolve_view, search->workspace, search->count, token->text, search->line,
                    token->col, signature_definition, search);
    return search->result.found;
}

AplQuerySignature apl_lsp_signature_at(const AplAnalysis *doc, const AplResolveDocument *const *workspace,
                                       size_t count, int line, int col) {
    SignatureSearch search = {.doc = doc, .workspace = workspace, .count = count, .line = line};
    const AplTokens *tokens = tokens_at(doc, line);
    if (tokens) apl_lsp_visit_signature_names(tokens, col, signature_name, &search);
    return search.result;
}

typedef struct CompletionSearch {
    AplBuiltinCompletions *items;
    StrMap seen;
} CompletionSearch;

static bool new_completion(CompletionSearch *search, StrView label, StrView insertion) {
    Str key = str_from(label);
    str_push(&key, '\1');
    str_append(&key, insertion);
    bool added;
    strmap_put(&search->seen, str_view(&key), &added);
    str_free(&key);
    return added;
}

static void add_definition_completion(const AplDefinitionCompletion *candidate, void *context) {
    CompletionSearch *search = context;
    if (!new_completion(search, candidate->insert_text, candidate->insert_text)) return;
    const AplAnalysis *owner = candidate->doc->owner;
    const AplAnalysisDefinition *def = &owner->definitions.items[candidate->definition];
    AplBuiltinCompletion item = {.kind = candidate->kind};
    item.label = str_from(candidate->insert_text);
    item.insert_text = str_from(candidate->insert_text);
    item.filter_text = str_from(candidate->filter_text);
    item.detail = str_from(str_view(&def->header));
    item.documentation = apl_lsp_analysis_definition_markdown(owner, candidate->definition);
    array_push(search->items, item);
}

static void add_local(CompletionSearch *search, const AplFunctionFields *function, const LocalViews *locals,
                      StrView prefix, StrView name) {
    if (!sv_starts_with(name, prefix) || sv_eq(name, prefix) || sv_starts_with(name, SV_LIT("⎕")) ||
        !new_completion(search, name, name)) return;
    AplBuiltinCompletion item = {.kind = APL_COMPLETE_KIND_VARIABLE};
    item.label = str_from(name);
    item.insert_text = str_from(name);
    const char *role = apl_lsp_local_role(function, locals->items, locals->len, name);
    item.detail = str_from_cstr(*role ? role : "label");
    if (*role) {
        str_append(&item.detail, SV_LIT(" of "));
        str_append(&item.detail, function->name);
    }
    array_push(search->items, item);
}

static void add_local_completions(CompletionSearch *search, const AplAnalysisDefinition *def, StrView prefix) {
    const AplFunctionFields info = fields(def);
    LocalViews locals = local_views(&def->locals);
    for (size_t i = 0; i < locals.len; i++) add_local(search, &info, &locals, prefix, locals.items[i]);
    const StrView formals[] = {info.result, info.left, info.right, info.left_operand, info.right_operand};
    for (size_t i = 0; i < sizeof(formals) / sizeof(*formals); i++) {
        if (formals[i].len && formals[i].ptr[0] != '(') add_local(search, &info, &locals, prefix, formals[i]);
    }
    for (size_t i = 0; i < def->labels.len; i++) add_local(search, &info, &locals, prefix, str_view(&def->labels.items[i]));
    array_free(&locals);
}

AplQueryCompletions apl_lsp_completions_at(const AplAnalysis *doc, const AplResolveDocument *const *workspace,
                                           size_t count, int line, int col) {
    AplQueryCompletions out = {0};
    const AplTokens *tokens = tokens_at(doc, line);
    if (!tokens) return out;
    const AplCompletionContext completion = apl_lsp_completion_context(str_view(&doc->lines.items[line]), tokens, col);
    if (completion.mode == APL_COMPLETE_NONE) return out;
    out.start = completion.start;
    out.end = completion.end;
    CompletionSearch search = {.items = &out.items};
    strmap_init(&search.seen, sizeof(bool));
    if (completion.mode == APL_COMPLETE_NAME) {
        const int fn = apl_lsp_enclosing_function(&doc->resolve_view, line, completion.end, true);
        if (fn >= 0) add_local_completions(&search, &doc->definitions.items[fn], completion.prefix);
    }
    apl_lsp_visit_definition_completions(&completion, &doc->resolve_view, workspace, count, add_definition_completion, &search);
    AplBuiltinCompletions builtins = apl_lsp_builtin_completions(&completion);
    for (size_t i = 0; i < builtins.len; i++) {
        AplBuiltinCompletion *item = &builtins.items[i];
        if (!new_completion(&search, str_view(&item->label), str_view(&item->insert_text))) continue;
        array_push(&out.items, *item);
        *item = (AplBuiltinCompletion){0};
    }
    apl_lsp_builtin_completions_free(&builtins);
    strmap_free(&search.seen);
    return out;
}
