#include "ocaml_lsp_completion.h"

#include "base/map.h"
#include "base/sort.h"
#include "ocaml_lsp_cache.h"
#include "ocaml_lsp_odoc.h"
#include "ocaml_lsp_vocab.h"

enum {
    COMPLETION_FUNCTION = 3,
    COMPLETION_VARIABLE = 6,
    COMPLETION_MODULE = 9,
    COMPLETION_KEYWORD = 14,
    COMPLETION_ENUM_MEMBER = 20,
    COMPLETION_CONSTANT = 21,
    MAX_COMPLETIONS = 600,
};

typedef struct CompletionState {
    OcamlCompletions out;
    StrMap seen;
    StrView prefix;
    const OcamlCompletionModel *model;
} CompletionState;

static bool accept(CompletionState *state, StrView label) {
    if (state->out.items.len >= MAX_COMPLETIONS || !ocaml_lsp_completion_matches(label, state->prefix)) return false;
    bool added;
    strmap_put(&state->seen, label, &added);
    return added;
}

static void push_simple(CompletionState *state, const char *label, int kind, StrView detail) {
    const StrView name = sv_from_cstr(label);
    if (!accept(state, name)) return;
    const OcamlCompletion item = {.label = str_from(name), .detail = str_from(detail), .kind = kind};
    array_push(&state->out.items, item);
}

static void push_item(CompletionState *state, OcamlOutlineItem item) {
    if (!accept(state, item.name)) return;
    const OcamlCompletion result = {
        str_from(item.name), ocaml_lsp_completion_detail(item), ocaml_odoc_markdown(item.documentation),
        ocaml_lsp_completion_kind(item),
    };
    array_push(&state->out.items, result);
}

static bool value_kind(unsigned kind) {
    return kind == OCAML_INDEX_VALUE || kind == OCAML_INDEX_EXTERNAL;
}

static bool capital_kind(unsigned kind) {
    return kind == OCAML_INDEX_MODULE || kind == OCAML_INDEX_CONSTRUCTOR || kind == OCAML_INDEX_EXCEPTION;
}

static int rank(unsigned kind) {
    if (value_kind(kind)) return 0;
    if (kind == OCAML_INDEX_MODULE) return 1;
    if (capital_kind(kind)) return 2;
    return 3;
}

static int compare_exports(const void *a, const void *b, void *context) {
    (void)context;
    const OcamlResolveItem *first = &((const OcamlFoundItem *)a)->item;
    const OcamlResolveItem *second = &((const OcamlFoundItem *)b)->item;
    const int first_rank = rank(first->kind), second_rank = rank(second->kind);
    return first_rank != second_rank ? first_rank - second_rank : sv_cmp(first->name, second->name);
}

static void qualified_items(CompletionState *state, const StrList *qualifier, uint32_t offset) {
    const OcamlResolveScope *scope = state->model->scope;
    ARRAY(StrView) path = {0};
    array_reserve(&path, qualifier->len);
    for (size_t i = 0; i < qualifier->len; ++i) array_push(&path, str_view(&qualifier->items[i]));
    const OcamlModuleRef module = ocaml_resolve_at(scope, path.items, path.len, offset);
    array_free(&path);
    if (!module) return;
    OcamlFoundItems exports = ocaml_resolve_items(scope, module, 0);
    sort_stable(exports.items, exports.len, sizeof *exports.items, compare_exports, NULL);
    for (size_t i = 0; i < exports.len; ++i) {
        const OcamlResolveItem *item = &exports.items[i].item;
        if (item->kind != OCAML_INDEX_METHOD) push_item(state, state->model->describe(item->item));
    }
    array_free(&exports);
}

static int compare_bindings(const void *a, const void *b, void *context) {
    (void)context;
    const OcamlLocalBinding *const *first = a;
    const OcamlLocalBinding *const *second = b;
    return ((*first)->start < (*second)->start) - ((*first)->start > (*second)->start);
}

static void push_binding(CompletionState *state, const OcamlLocalBinding *binding) {
    if (!accept(state, binding->name)) return;
    const OcamlCompletionModel *model = state->model;
    const OcamlResolveScope *scope = model->scope;
    StrView detail = str_view(&binding->display), documentation = {0};
    if (binding->top_level) {
        const TSPoint start = ts_node_start_point(binding->node);
        OcamlItemRef item = ocaml_lsp_item_at(model->outline, scope->local, (int)start.row, (int)start.column);
        if (item) {
            OcamlOutlineItem source = model->describe(item);
            if (model->twin) {
                const uint32_t kinds = value_kind(source.kind) ?
                    (UINT32_C(1) << OCAML_INDEX_VALUE) | (UINT32_C(1) << OCAML_INDEX_EXTERNAL) :
                    (UINT32_C(1) << source.kind);
                OcamlFoundItem twin = ocaml_resolve_find(scope, model->twin, source.name, kinds, 0);
                if (twin.item.item) source = model->describe(twin.item.item);
            }
            if (source.type.len) detail = source.type;
            documentation = source.documentation;
        }
    }
    const OcamlCompletion item = {
        str_from(binding->name), str_from(detail), ocaml_odoc_markdown(documentation),
        binding->parameters.len ? COMPLETION_FUNCTION : COMPLETION_VARIABLE,
    };
    array_push(&state->out.items, item);
}

static void local_bindings(CompletionState *state, const OcamlLocalAnalysis *locals,
                           uint32_t offset, int line, int column) {
    ARRAY(const OcamlLocalBinding *) live = {0};
    for (size_t i = 0; i < locals->bindings.len; ++i) {
        const OcamlLocalBinding *binding = &locals->bindings.items[i];
        const TSPoint start = ts_node_start_point(binding->node);
        if (offset >= binding->start && offset <= binding->end &&
            !((int)start.row == line && (int)start.column == column)) array_push(&live, binding);
    }
    sort_like_std(live.items, live.len, sizeof *live.items, compare_bindings, NULL);
    for (size_t i = 0; i < live.len; ++i) push_binding(state, live.items[i]);
    array_free(&live);
}

static void unqualified_items(CompletionState *state, const OcamlDocument *document, uint32_t offset,
                              int line, bool upper) {
    const OcamlResolveScope *scope = state->model->scope;
    if (!upper) local_bindings(state, &document->locals, offset, line, state->out.start);
    if (scope->local) {
        const size_t count = scope->module(scope->local).items;
        for (size_t i = 0; i < count; ++i) {
            const OcamlResolveItem item = scope->item(scope->local, i);
            if (upper ? (capital_kind(item.kind) || item.kind == OCAML_INDEX_MODULE_TYPE) : value_kind(item.kind))
                push_item(state, state->model->describe(item.item));
        }
    }
    OcamlOpenModules opened = ocaml_resolve_opens(scope, offset, true);
    for (size_t i = 0; i < opened.len; ++i) {
        OcamlFoundItems exports = ocaml_resolve_items(scope, opened.items[i], 0);
        for (size_t j = 0; j < exports.len; ++j) {
            const OcamlResolveItem *item = &exports.items[j].item;
            if (upper ? capital_kind(item->kind) : value_kind(item->kind))
                push_item(state, state->model->describe(item->item));
        }
        array_free(&exports);
    }
    array_free(&opened);

    if (upper) {
        if (state->model->env) {
            StrList modules = ocaml_module_cache_names(state->model->env);
            for (size_t i = 0; i < modules.len; ++i)
                push_simple(state, str_cstr(&modules.items[i]), COMPLETION_MODULE, SV_LIT("module"));
            strlist_free(&modules);
        }
        static const char *const names[] = {"None", "Some", "Ok", "Error", "Not_found", "Invalid_argument", "Failure"};
        for (size_t i = 0; i < sizeof names / sizeof *names; ++i)
            push_simple(state, names[i], COMPLETION_ENUM_MEMBER, SV_LIT(""));
    } else if (state->prefix.len) {
        size_t count;
        const char *const *keywords = ocaml_lsp_keywords(&count);
        for (size_t i = 0; i < count; ++i) push_simple(state, keywords[i], COMPLETION_KEYWORD, SV_LIT(""));
        push_simple(state, "true", COMPLETION_CONSTANT, SV_LIT("bool"));
        push_simple(state, "false", COMPLETION_CONSTANT, SV_LIT("bool"));
    }
}

OcamlCompletions ocaml_lsp_completions(const OcamlDocument *document, const OcamlCompletionModel *model,
                                      int line, int column) {
    OcamlCompletionPrefix prefix = ocaml_lsp_completion_prefix(document, line, column);
    CompletionState state = {.out = {.start = prefix.start, .end = prefix.end}, .prefix = prefix.text, .model = model};
    if (prefix.valid) {
        strmap_init(&state.seen, sizeof(bool));
        const uint32_t offset = ocaml_lsp_document_offset(document, line, prefix.end);
        if (prefix.qualifier.len) qualified_items(&state, &prefix.qualifier, offset);
        else unqualified_items(&state, document, offset, line, prefix.upper);
        strmap_free(&state.seen);
    }
    strlist_free(&prefix.qualifier);
    return state.out;
}

void ocaml_lsp_completions_free(OcamlCompletions *completions) {
    for (size_t i = 0; i < completions->items.len; ++i) {
        OcamlCompletion *item = &completions->items.items[i];
        str_free(&item->label);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(&completions->items);
}
