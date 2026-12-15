#include "gap_lsp_bindings.h"

#include "gap_lsp_names.h"
#include "gap_lsp_source.h"

typedef struct Scope {
    StrMap locals;
    int function;
} Scope;

typedef struct GapWalk {
    GapBindings *bindings;
    const GapNativeParse *parse;
    ARRAY(Scope) scopes;
    StrList pending;
} GapWalk;

static const GapNode *node(const GapWalk *walk, int id) { return &walk->parse->tree.nodes.items[id]; }
static const GapScanToken *token(const GapWalk *walk, int id) { return &walk->parse->cursor.tokens.items[id]; }
static StrView name_of(const GapWalk *walk, int id) { return str_view(&token(walk, id)->name); }
static int function_of(const GapWalk *walk) { return array_last(&walk->scopes).function; }

static StrView spelling(const GapWalk *walk, int id) {
    const GapScanToken *item = token(walk, id);
    return sv_sub(walk->parse->cursor.scanner.text, item->begin, item->end - item->begin);
}

static void push_scope(GapWalk *walk, int function) {
    Scope scope = {.function = function};
    strmap_init(&scope.locals, sizeof(int));
    array_push(&walk->scopes, scope);
}

static void pop_scope(GapWalk *walk) {
    strmap_free(&array_last(&walk->scopes).locals);
    walk->scopes.len--;
}

static void declare(GapWalk *walk, int tok, char kind, int function) {
    if (tok < 0) return;
    StrView name = name_of(walk, tok);
    int binding = gap_binding_add(walk->bindings, name, kind, tok, function);
    int *slot = strmap_put(&array_last(&walk->scopes).locals, name, NULL);
    *slot = binding;
    gap_binding_occurrence(walk->bindings, tok, binding, 'd', function_of(walk));
}

static void define(GapBindings *bindings, StrView name, int token_id) {
    GapTokenList *definitions = strmap_put(&bindings->definitions, name, NULL);
    array_push(definitions, token_id);
}

const GapTokenList *gap_binding_definitions(const GapBindings *bindings, StrView name) {
    return strmap_get(&bindings->definitions, name);
}

static void reference(GapWalk *walk, int tok, char how) {
    StrView name = name_of(walk, tok);
    for (size_t i = walk->scopes.len; i-- > 0;) {
        const int *binding = strmap_get(&walk->scopes.items[i].locals, name);
        if (binding) {
            gap_binding_occurrence(walk->bindings, tok, *binding, how, function_of(walk));
            return;
        }
    }
    int binding = gap_binding_global(walk->bindings, name);
    gap_binding_occurrence(walk->bindings, tok, binding, how, function_of(walk));
    if (how == 'w' && function_of(walk) < 0) {
        gap_binding_mark_bound(walk->bindings, name, tok);
        define(walk->bindings, name, tok);
    }
}

static void string_name(GapWalk *walk, int tok, StrView name) {
    int binding = gap_binding_global(walk->bindings, name);
    gap_binding_occurrence(walk->bindings, tok, binding, 's', function_of(walk));
    define(walk->bindings, name, tok);
}

static void walk_node(GapWalk *walk, int id, bool isbound);

static void walk_children(GapWalk *walk, const GapNode *item, bool isbound, size_t start) {
    for (size_t i = start; i < item->kids.len; i++) walk_node(walk, item->kids.items[i], isbound);
}

static void component_name(GapWalk *walk, int id, bool isbound) {
    const GapNode *component = node(walk, id);
    if (component->kind == GAP_NODE_Ident) {
        strmap_put(&walk->bindings->fields, name_of(walk, component->tok), NULL);
    } else if (component->kind == GAP_NODE_Paren) {
        walk_node(walk, id, isbound);
    }
}

static void walk_autoreadable(GapWalk *walk, const GapNode *list) {
    for (size_t i = 0; i < list->kids.len; i++) {
        const GapNode *entry = node(walk, list->kids.items[i]);
        StrView name;
        if (entry->kind != GAP_NODE_String || !gap_lsp_plain_string(spelling(walk, entry->tok), &name) ||
            !gap_lsp_valid_identifier(name)) continue;
        string_name(walk, entry->tok, name);
        if (function_of(walk) < 0) strlist_push(&walk->pending, name);
    }
}

static bool walk_named_argument(GapWalk *walk, const GapNode *arg, StrView callee) {
    StrView name;
    if (!gap_lsp_plain_string(spelling(walk, arg->tok), &name) || !gap_lsp_valid_identifier(name)) return false;
    const GapBinder *binder = gap_lsp_find_binder(callee);
    if (!binder && !gap_lsp_installer(callee)) return false;
    string_name(walk, arg->tok, name);
    if (binder && function_of(walk) < 0) gap_lsp_bound_names(binder, name, &walk->pending);
    return true;
}

static void walk_call(GapWalk *walk, const GapNode *call, bool isbound) {
    if (!call->kids.len) return;
    int callee_id = call->kids.items[0];
    const GapNode *callee = node(walk, callee_id);
    StrView name = callee->kind == GAP_NODE_Ident ? name_of(walk, callee->tok) : (StrView){0};
    walk_node(walk, callee_id, isbound);
    for (size_t i = 1; i < call->kids.len; i++) {
        int id = call->kids.items[i];
        const GapNode *arg = node(walk, id);
        if (arg->kind == GAP_NODE_Option) {
            if (arg->kids.len) component_name(walk, arg->kids.items[0], isbound);
            walk_children(walk, arg, isbound, 1);
            continue;
        }
        if (i == 1 && name.len && arg->kind == GAP_NODE_String && walk_named_argument(walk, arg, name)) continue;
        if (i == 3 && sv_eq(name, SV_LIT("DeclareAutoreadableVariables")) && arg->kind == GAP_NODE_List) {
            walk_autoreadable(walk, arg);
            continue;
        }
        walk_node(walk, id, isbound);
        if (i == 1 && arg->kind == GAP_NODE_Ident && function_of(walk) < 0 && gap_lsp_installer(name))
            define(walk->bindings, name_of(walk, arg->tok), arg->tok);
    }
}

static void declare_children(GapWalk *walk, const GapNode *group, char kind, int function) {
    for (size_t i = 0; i < group->kids.len; i++) declare(walk, node(walk, group->kids.items[i])->tok, kind, function);
}

static void walk_function(GapWalk *walk, int id) {
    const GapNode *fn = node(walk, id);
    push_scope(walk, id);
    size_t first = 0;
    if (first < fn->kids.len && node(walk, fn->kids.items[first])->kind == GAP_NODE_Params) {
        declare_children(walk, node(walk, fn->kids.items[first++]), 'p', id);
    }
    if (fn->kind == GAP_NODE_Function && first < fn->kids.len && node(walk, fn->kids.items[first])->kind == GAP_NODE_Locals) {
        declare_children(walk, node(walk, fn->kids.items[first++]), 'l', id);
    }
    walk_children(walk, fn, false, first);
    pop_scope(walk);
}

static void walk_write(GapWalk *walk, const GapNode *item) {
    if (!item->kids.len) return;
    const GapNode *target = node(walk, item->kids.items[0]);
    if (target->kind == GAP_NODE_Ident) {
        reference(walk, target->tok, 'w');
        if (item->kind == GAP_NODE_For) gap_binding_loop_write(walk->bindings, target->tok);
    } else {
        walk_node(walk, item->kids.items[0], false);
    }
    walk_children(walk, item, false, 1);
}

static void walk_node(GapWalk *walk, int id, bool isbound) {
    if (id < 0) return;
    const GapNode *item = node(walk, id);
    switch (item->kind) {
    case GAP_NODE_Ident:
        reference(walk, item->tok, isbound ? 'b' : 'r');
        break;
    case GAP_NODE_Function: case GAP_NODE_Lambda:
        walk_function(walk, id);
        break;
    case GAP_NODE_Assign: case GAP_NODE_For:
        walk_write(walk, item);
        break;
    case GAP_NODE_IsBound:
        walk_children(walk, item, true, 0);
        break;
    case GAP_NODE_Unbind:
        if (item->kids.len && node(walk, item->kids.items[0])->kind == GAP_NODE_Ident)
            reference(walk, node(walk, item->kids.items[0])->tok, 'u');
        else
            walk_children(walk, item, false, 0);
        break;
    case GAP_NODE_Field: case GAP_NODE_CompField:
        if (item->kids.len) walk_node(walk, item->kids.items[0], isbound);
        if (item->kids.len > 1) component_name(walk, item->kids.items[1], isbound);
        break;
    case GAP_NODE_RecEntry:
        if (item->kids.len) component_name(walk, item->kids.items[0], isbound);
        walk_children(walk, item, isbound, 1);
        break;
    case GAP_NODE_Call:
        walk_call(walk, item, isbound);
        break;
    case GAP_NODE_Locals:
        break;
    default:
        walk_children(walk, item, isbound, 0);
        break;
    }
}

static bool is_function(const GapNode *item) {
    return item->kind == GAP_NODE_Function || item->kind == GAP_NODE_Lambda;
}

static void name_functions(const GapWalk *walk, void (*emit)(void *, int, StrView), void *ctx) {
    for (size_t i = 0; i < walk->parse->tree.nodes.len; i++) {
        const GapNode *item = &walk->parse->tree.nodes.items[i];
        if (item->kind == GAP_NODE_Assign && item->kids.len == 2 && is_function(node(walk, item->kids.items[1]))) {
            const GapNode *target = node(walk, item->kids.items[0]);
            if (target->first < 0 || target->last < target->first) continue;
            Str name = {0};
            for (int k = target->first; k <= target->last; k++) str_append(&name, spelling(walk, k));
            emit(ctx, item->kids.items[1], str_view(&name));
            str_free(&name);
        } else if (item->kind == GAP_NODE_Call && item->kids.len >= 3) {
            const GapNode *callee = node(walk, item->kids.items[0]);
            if (callee->kind != GAP_NODE_Ident || !gap_lsp_installer(name_of(walk, callee->tok))) continue;
            const GapNode *arg = node(walk, item->kids.items[1]);
            StrView name = {0};
            if (arg->kind == GAP_NODE_Ident) name = name_of(walk, arg->tok);
            else if (arg->kind == GAP_NODE_String) gap_lsp_plain_string(spelling(walk, arg->tok), &name);
            if (!name.len) continue;
            for (size_t k = 2; k < item->kids.len; k++) {
                int fn = item->kids.items[k];
                if (is_function(node(walk, fn))) emit(ctx, fn, name);
            }
        }
    }
}

static void sorted_names(const StrMap *map, StrList *names) {
    for (size_t i = 0; i < strmap_len(map); i++) strlist_push(names, strmap_key_at(map, i));
    strlist_sort(names);
}

void gap_bindings_walk(GapBindings *bindings, const GapNativeParse *parse,
                       void (*function_named)(void *ctx, int node, StrView name), void *ctx) {
    if (!parse->tree.nodes.len) return;
    GapWalk walk = {.bindings = bindings, .parse = parse};
    const GapNode *file = node(&walk, 0);
    size_t first = 0;
    push_scope(&walk, -1);
    if (file->kids.len && node(&walk, file->kids.items[0])->kind == GAP_NODE_Locals) {
        declare_children(&walk, node(&walk, file->kids.items[0]), 'l', 0);
        first = 1;
    }
    for (size_t i = first; i < file->kids.len; i++) {
        int id = file->kids.items[i];
        walk_node(&walk, id, false);
        for (size_t j = 0; j < walk.pending.len; j++) {
            gap_binding_mark_bound(bindings, str_view(&walk.pending.items[j]), node(&walk, id)->last + 1);
        }
        strlist_free(&walk.pending);
    }
    if (function_named) name_functions(&walk, function_named, ctx);
    pop_scope(&walk);
    array_free(&walk.scopes);
    sorted_names(&bindings->definitions, &bindings->definition_names);
    sorted_names(&bindings->fields, &bindings->field_names);
}
