#include "python_lsp_semantic.h"

#include "base/mem.h"
#include "base/sort.h"
#include "python_ast_native.h"
#include "python_lsp_analysis.h"

static PythonSemanticType binding_type(const PythonScopes *scopes, const PythonBinding *binding) {
    switch (binding->kind) {
    case PY_BIND_IMPORT: return PY_SEM_NAMESPACE;
    case PY_BIND_IMPORT_FROM:
        return sv_starts_with(str_view(&binding->type_name), SV_LIT("module:")) ? PY_SEM_NAMESPACE : PY_SEM_VARIABLE;
    case PY_BIND_FUNCTION:
        return scopes->items[binding->scope].kind == PY_SCOPE_CLASS ? PY_SEM_METHOD : PY_SEM_FUNCTION;
    case PY_BIND_CLASS: return PY_SEM_CLASS;
    case PY_BIND_PARAM: return PY_SEM_PARAMETER;
    case PY_BIND_TYPE_ALIAS: return PY_SEM_TYPE;
    default: return PY_SEM_VARIABLE;
    }
}

static void append(PythonSemanticTokens *tokens, const PythonScopes *scopes, const StrMap *parameters,
                   const PythonBinding *binding, PyPos pos, int end, bool declaration) {
    if (end <= pos.col) return;
    StrView name = str_view(&binding->name);
    PythonSemanticType type = binding_type(scopes, binding);
    if (type == PY_SEM_VARIABLE && strmap_has(&parameters[binding->scope], name)) type = PY_SEM_PARAMETER;
    unsigned modifiers = declaration ? PY_SEM_DECLARATION : 0;
    if (binding->kind == PY_BIND_PARAM && (sv_eq_cstr(name, "self") || sv_eq_cstr(name, "cls"))) {
        modifiers |= PY_SEM_IMPLICIT;
    }
    array_push(tokens, ((PythonSemanticToken){pos.line, pos.col, end, type, modifiers}));
}

static int compare_position(const void *left, const void *right, void *context) {
    (void)context;
    const PythonSemanticToken *a = left, *b = right;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    return (a->col_start > b->col_start) - (a->col_start < b->col_start);
}

static PythonSemanticTokens classify(const PythonLspAnalysis *analysis) {
    const PythonScopes *scopes = &analysis->scopes;
    const PythonBindingTable *table = &analysis->bindings;
    PythonSemanticTokens out = {0};
    StrMap *parameters = xcalloc(scopes->len, sizeof(*parameters));
    for (size_t i = 0; i < scopes->len; ++i) strmap_init(&parameters[i], sizeof(bool));
    // Reassignments of a parameter keep the parameter's colour.
    for (size_t i = 0; i < table->bound.len; ++i) {
        const PythonBinding *binding = &table->bound.items[i];
        if (binding->kind == PY_BIND_PARAM) {
            strmap_put(&parameters[binding->scope], str_view(&binding->name), NULL);
        }
    }

    for (size_t i = 0; i < table->bound.len; ++i) {
        const PythonBinding *binding = &table->bound.items[i];
        append(&out, scopes, parameters, binding, binding->pos, binding->end_col, true);
    }
    for (size_t i = 0; i < table->reads.len; ++i) {
        const PythonUse *use = &table->reads.items[i];
        // A string annotation is already coloured as one string literal.
        if (use->binding < 0 || use->soft) continue;
        append(&out, scopes, parameters, &table->bound.items[use->binding], use->pos, use->end_col, false);
    }
    for (size_t i = 0; i < scopes->len; ++i) strmap_free(&parameters[i]);
    free(parameters);

    sort_stable(out.items, out.len, sizeof(*out.items), compare_position, NULL);
    // Augmented assignments produce a read and a write at the same position.
    size_t keep = 0;
    for (size_t i = 0; i < out.len; ++i) {
        if (keep && !compare_position(&out.items[keep - 1], &out.items[i], NULL)) {
            out.items[keep - 1].modifiers |= out.items[i].modifiers;
        } else {
            out.items[keep++] = out.items[i];
        }
    }
    out.len = keep;
    return out;
}

PythonSemanticTokens python_semantic_tokens(const StrView *lines, size_t count) {
    PythonParseResult parse = python_parse(lines, count);
    PythonLspAnalysis analysis;
    python_lsp_analyze(&analysis, (PythonLspSource){lines, count}, parse.module);
    PythonSemanticTokens out = classify(&analysis);
    python_lsp_analysis_free(&analysis);
    python_parse_result_free(&parse);
    return out;
}

void python_semantic_tokens_free(PythonSemanticTokens *tokens) { array_free(tokens); }

PythonSemanticData python_semantic_encode(const PythonSemanticTokens *tokens) {
    PythonSemanticData data = {0};
    int previous_line = 0, previous_col = 0;
    for (size_t i = 0; i < tokens->len; ++i) {
        const PythonSemanticToken *token = &tokens->items[i];
        int delta_line = token->line - previous_line;
        array_push(&data, delta_line);
        array_push(&data, delta_line ? token->col_start : token->col_start - previous_col);
        array_push(&data, token->col_end - token->col_start);
        array_push(&data, (int)token->type);
        array_push(&data, (int)token->modifiers);
        previous_line = token->line;
        previous_col = token->col_start;
    }
    return data;
}

void python_semantic_data_free(PythonSemanticData *data) { array_free(data); }
