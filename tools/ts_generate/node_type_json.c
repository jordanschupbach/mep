#include "node_type_json.h"

#include "base/map.h"
#include "base/mem.h"
#include "base/sort.h"
#include "rust_sort_c.h"

typedef ARRAY(TsNodeAlias) Aliases;
typedef struct NodeType { StrView kind; bool named; } NodeType;
typedef ARRAY(NodeType) NodeTypes;

typedef struct Field {
    bool multiple, required;
    NodeTypes types;
} Field;

typedef struct Node {
    NodeType type;
    bool root, extra, has_fields, has_children, has_subtypes;
    StrMap fields;
    Field children;
    NodeTypes subtypes;
} Node;

typedef struct Supertype {
    NodeType type;
    NodeTypes subtypes;  // Owns the list for this declaration.
    size_t rank;
} Supertype;

typedef struct Status {
    const TsNodeTypesInput *input;
    Aliases *variables, *terminals, *externals;
    StrMap extras, nodes;
    ARRAY(Node) anonymous;
    ARRAY(Supertype) supertypes;
} Status;

static const TsNodeSymbol *symbol_data(const TsNodeTypesInput *input, TsRuleSymbol symbol) {
    switch (symbol.kind) {
        case TS_RULE_NONTERMINAL:
            return symbol.index < input->variable_count ? &input->variables[symbol.index].symbol : NULL;
        case TS_RULE_TERMINAL:
            return symbol.index < input->terminal_count ? &input->terminals[symbol.index] : NULL;
        case TS_RULE_EXTERNAL:
            return symbol.index < input->external_count ? &input->externals[symbol.index] : NULL;
        default:
            return NULL;
    }
}

static Aliases *aliases_for(Status *status, TsRuleSymbol symbol) {
    switch (symbol.kind) {
        case TS_RULE_NONTERMINAL:
            return symbol.index < status->input->variable_count ? &status->variables[symbol.index] : NULL;
        case TS_RULE_TERMINAL:
            return symbol.index < status->input->terminal_count ? &status->terminals[symbol.index] : NULL;
        case TS_RULE_EXTERNAL:
            return symbol.index < status->input->external_count ? &status->externals[symbol.index] : NULL;
        default:
            return NULL;
    }
}

static int compare_alias(const void *left, const void *right) {
    const TsNodeAlias *a = left, *b = right;
    if (a->present != b->present) return a->present ? 1 : -1;
    if (!a->present) return 0;
    const int cmp = sv_cmp(a->name, b->name);
    return cmp ? cmp : (int)a->named - (int)b->named;
}

static void add_alias(Aliases *aliases, TsNodeAlias alias) {
    for (size_t i = 0; i < aliases->len; ++i)
        if (!compare_alias(&aliases->items[i], &alias)) return;
    array_push(aliases, alias);
}

static void collect_aliases(Status *status) {
    const TsNodeTypesInput *input = status->input;
    for (size_t i = 0; i < input->variable_count; ++i)
        if (input->variables[i].symbol.default_alias.present)
            add_alias(&status->variables[i], input->variables[i].symbol.default_alias);
    for (size_t i = 0; i < input->terminal_count; ++i)
        if (input->terminals[i].default_alias.present) add_alias(&status->terminals[i], input->terminals[i].default_alias);
    for (size_t i = 0; i < input->external_count; ++i)
        if (input->externals[i].default_alias.present) add_alias(&status->externals[i], input->externals[i].default_alias);
    for (size_t i = 0; i < input->extra_count; ++i) {
        const TsRuleSymbol symbol = input->extras[i];
        const TsNodeSymbol *data = symbol_data(input, symbol);
        if (data && !data->default_alias.present) add_alias(aliases_for(status, symbol), (TsNodeAlias){0});
    }
    for (size_t i = 0; i < input->occurrence_count; ++i) {
        const TsNodeChild occurrence = input->occurrences[i];
        const TsNodeSymbol *data = symbol_data(input, occurrence.symbol);
        if (data) add_alias(aliases_for(status, occurrence.symbol),
                            occurrence.alias.present ? occurrence.alias : data->default_alias);
    }
    if (input->variable_count) {
        array_clear(&status->variables[0]);
        array_push(&status->variables[0], ((TsNodeAlias){0}));
    }
    for (size_t i = 0; i < input->extra_count; ++i) {
        const TsRuleSymbol symbol = input->extras[i];
        const TsNodeSymbol *data = symbol_data(input, symbol);
        if (!data) continue;
        const Aliases *aliases = aliases_for(status, symbol);
        for (size_t j = 0; j < aliases->len; ++j) {
            const TsNodeAlias alias = aliases->items[j];
            strmap_put(&status->extras, alias.present ? alias.name : data->name, NULL);
        }
    }
}

static int compare_type(const void *left, const void *right) {
    const NodeType *a = left, *b = right;
    const int cmp = sv_cmp(a->kind, b->kind);
    return cmp ? cmp : (int)a->named - (int)b->named;
}

static void sort_types(NodeTypes *types) {
    if (types->len < 2) return;
    qsort(types->items, types->len, sizeof(*types->items), compare_type);
    size_t write = 1;
    for (size_t i = 1; i < types->len; ++i)
        if (compare_type(&types->items[i], &types->items[write - 1])) types->items[write++] = types->items[i];
    types->len = write;
}

static bool append_types(Status *status, NodeTypes *out, TsNodeField field, Str *error) {
    for (size_t i = 0; i < field.count; ++i) {
        TsNodeChild child = field.types[i];
        if (!child.alias.present) {
            const TsNodeSymbol *data = symbol_data(status->input, child.symbol);
            if (!data) {
                str_set(error, SV_LIT("Unexpected symbol type"));
                return false;
            }
            child.alias = data->default_alias;
            if (!child.alias.present)
                child.alias = (TsNodeAlias){data->name, data->visibility != TS_NODE_ANONYMOUS, true};
        }
        array_push(out, ((NodeType){child.alias.name, child.alias.named}));
    }
    sort_types(out);
    return true;
}

static bool populate_field(Status *status, Field *out, TsNodeField field, Str *error) {
    if (!field.count) {
        out->required = false;
        return true;
    }
    out->multiple |= field.multiple;
    out->required &= field.required;
    return append_types(status, &out->types, field, error);
}

static Node *get_node(Status *status, NodeType type, bool *added) {
    Node *node = strmap_put(&status->nodes, type.kind, added);
    if (*added) {
        node->type = type;
        node->extra = strmap_has(&status->extras, type.kind);
    }
    return node;
}

static bool add_variable(Status *status, size_t index, Str *error) {
    const TsNodeVariable *variable = &status->input->variables[index];
    const TsNodeSymbol symbol = variable->symbol;
    if (variable->supertype) {
        const NodeType type = {symbol.name, true};
        bool added;
        Node *node = get_node(status, type, &added);
        NodeTypes subtypes = ARRAY_INIT;
        if (!append_types(status, &subtypes, variable->children, error)) {
            array_free(&subtypes);
            return false;
        }
        node->has_subtypes = true;
        node->subtypes = subtypes;
        array_push(&status->supertypes, ((Supertype){node->type, subtypes, SIZE_MAX}));
        return true;
    }
    if (variable->inlined) return true;
    Aliases *aliases = &status->variables[index];
    if (aliases->len > 1) qsort(aliases->items, aliases->len, sizeof(*aliases->items), compare_alias);
    for (size_t i = 0; i < aliases->len; ++i) {
        const TsNodeAlias alias = aliases->items[i];
        if (!alias.present && symbol.visibility == TS_NODE_HIDDEN) continue;
        const NodeType type = {alias.present ? alias.name : symbol.name,
                               alias.present ? alias.named : symbol.visibility == TS_NODE_NAMED};
        bool added;
        Node *node = get_node(status, type, &added);
        if (added) node->root = index == 0;
        if (!node->has_fields) {
            node->has_fields = true;
            strmap_init(&node->fields, sizeof(Field));
        }
        for (size_t j = 0; j < variable->field_count; ++j) {
            const TsNodeNamedField field = variable->fields[j];
            bool new_field;
            Field *out = strmap_put(&node->fields, field.name, &new_field);
            if (new_field) out->required = added;
            if (!populate_field(status, out, field.field, error)) return false;
        }
        for (size_t j = 0; j < strmap_len(&node->fields); ++j) {
            const StrView name = strmap_key_at(&node->fields, j);
            bool found = false;
            for (size_t k = 0; k < variable->field_count; ++k)
                if (sv_eq(name, variable->fields[k].name)) {
                    found = true;
                    break;
                }
            if (!found) ((Field *)strmap_value_at(&node->fields, j))->required = false;
        }
        if (!node->has_children) {
            node->has_children = true;
            node->children.required = true;
        }
        if (!populate_field(status, &node->children, variable->unfielded, error)) return false;
    }
    return true;
}

typedef struct Dependency {
    size_t id, predecessors, rank;
    ARRAY(size_t) successors;
} Dependency;

static size_t dependency_id(StrMap *graph, StrView name) {
    bool added;
    Dependency *node = strmap_put(graph, name, &added);
    if (added) {
        node->id = strmap_len(graph) - 1;
        node->rank = SIZE_MAX;
    }
    return node->id;
}

static void add_dependency(StrMap *graph, StrView child, StrView parent) {
    const size_t c = dependency_id(graph, child);
    const size_t p = dependency_id(graph, parent);
    Dependency *node = strmap_value_at(graph, c);
    for (size_t i = 0; i < node->successors.len; ++i)
        if (node->successors.items[i] == p) return;
    array_push(&node->successors, p);
    ++((Dependency *)strmap_value_at(graph, p))->predecessors;
}

static int compare_rank(const void *left, const void *right, void *context) {
    (void)context;
    const Supertype *a = left, *b = right;
    return (a->rank > b->rank) - (a->rank < b->rank);
}

static bool sort_supertypes(Status *status, Str *error) {
    StrMap graph;
    strmap_init(&graph, sizeof(Dependency));
    for (size_t i = 0; i < status->supertypes.len; ++i) {
        const Supertype *supertype = &status->supertypes.items[i];
        for (size_t j = 0; j < supertype->subtypes.len; ++j)
            add_dependency(&graph, supertype->subtypes.items[j].kind, supertype->type.kind);
    }
    const size_t count = strmap_len(&graph);
    size_t *sorted = strmap_sorted_order(&graph);
    ARRAY(size_t) batch = ARRAY_INIT;
    size_t assigned = 0;
    bool ok = true;
    while (assigned < count) {
        array_clear(&batch);
        for (size_t i = 0; i < count; ++i) {
            const Dependency *node = strmap_value_at(&graph, sorted[i]);
            if (node->rank == SIZE_MAX && !node->predecessors) array_push(&batch, sorted[i]);
        }
        if (!batch.len) {
            str_set(error, SV_LIT("Dependency cycle detected in node types:"));
            bool first = true;
            for (size_t i = 0; i < count; ++i) {
                const Dependency *node = strmap_value_at(&graph, sorted[i]);
                if (node->rank != SIZE_MAX) continue;
                str_append(error, first ? SV_LIT(" ") : SV_LIT(", "));
                str_append(error, strmap_key_at(&graph, sorted[i]));
                first = false;
            }
            ok = false;
            break;
        }
        for (size_t i = 0; i < batch.len; ++i) {
            Dependency *node = strmap_value_at(&graph, batch.items[i]);
            node->rank = assigned++;
            for (size_t j = 0; j < node->successors.len; ++j)
                --((Dependency *)strmap_value_at(&graph, node->successors.items[j]))->predecessors;
        }
    }
    for (size_t i = 0; i < status->supertypes.len; ++i) {
        Supertype *supertype = &status->supertypes.items[i];
        const Dependency *node = strmap_get(&graph, supertype->type.kind);
        if (node) supertype->rank = node->rank;
    }
    for (size_t i = 0; i < count; ++i)
        array_free(&((Dependency *)strmap_value_at(&graph, i))->successors);
    array_free(&batch);
    free(sorted);
    strmap_free(&graph);
    if (ok && status->supertypes.len > 1)
        sort_stable(status->supertypes.items, status->supertypes.len, sizeof(*status->supertypes.items), compare_rank, NULL);
    return ok;
}

static bool contains_type(const NodeTypes *types, NodeType type) {
    for (size_t i = 0; i < types->len; ++i)
        if (!compare_type(&types->items[i], &type)) return true;
    return false;
}

static void prune_subtypes(const Status *status, NodeTypes *types) {
    for (size_t i = 0; i < status->supertypes.len; ++i) {
        const Supertype *supertype = &status->supertypes.items[i];
        if (!contains_type(types, supertype->type)) continue;
        size_t write = 0;
        for (size_t j = 0; j < types->len; ++j)
            if (!contains_type(&supertype->subtypes, types->items[j])) types->items[write++] = types->items[j];
        types->len = write;
    }
}

static void add_tokens(Status *status, const TsNodeSymbol *data, Aliases *lists, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        Aliases *aliases = &lists[i];
        if (aliases->len > 1) qsort(aliases->items, aliases->len, sizeof(*aliases->items), compare_alias);
        for (size_t j = 0; j < aliases->len; ++j) {
            const TsNodeAlias alias = aliases->items[j];
            const StrView name = alias.present ? alias.name : data[i].name;
            const TsNodeVisibility kind = alias.present ? (alias.named ? TS_NODE_NAMED : TS_NODE_ANONYMOUS) : data[i].visibility;
            if (kind == TS_NODE_NAMED) {
                bool added;
                Node *node = get_node(status, (NodeType){name, true}, &added);
                node->children.required = false;
                for (size_t k = 0; k < strmap_len(&node->fields); ++k)
                    ((Field *)strmap_value_at(&node->fields, k))->required = false;
            } else if (kind == TS_NODE_ANONYMOUS) {
                array_push(&status->anonymous, ((Node){.type = {name, false}, .extra = strmap_has(&status->extras, name)}));
            }
        }
    }
}

static void put_bool(TsJson *json, StrView key, bool value) {
    *ts_json_object_append(json, key) = (TsJson){.kind = TS_JSON_BOOL, .boolean = value};
}

static void put_type(TsJson *json, NodeType type) {
    json->kind = TS_JSON_OBJECT;
    *ts_json_object_append(json, SV_LIT("type")) = (TsJson){.kind = TS_JSON_STRING, .string = str_from(type.kind)};
    put_bool(json, SV_LIT("named"), type.named);
}

static void put_types(TsJson *json, const NodeTypes *types) {
    json->kind = TS_JSON_ARRAY;
    for (size_t i = 0; i < types->len; ++i) put_type(ts_json_array_push(json), types->items[i]);
}

static void put_field(TsJson *json, const Field *field) {
    json->kind = TS_JSON_OBJECT;
    put_bool(json, SV_LIT("multiple"), field->multiple);
    put_bool(json, SV_LIT("required"), field->required);
    put_types(ts_json_object_append(json, SV_LIT("types")), &field->types);
}

static TsJson node_json(const Node *node) {
    TsJson json = TS_JSON_INIT;
    put_type(&json, node->type);
    if (node->root) put_bool(&json, SV_LIT("root"), true);
    if (node->extra) put_bool(&json, SV_LIT("extra"), true);
    if (node->has_fields) {
        TsJson *fields = ts_json_object_append(&json, SV_LIT("fields"));
        fields->kind = TS_JSON_OBJECT;
        size_t *order = strmap_sorted_order(&node->fields);
        for (size_t i = 0; i < strmap_len(&node->fields); ++i) {
            const size_t index = order[i];
            put_field(ts_json_object_append(fields, strmap_key_at(&node->fields, index)), strmap_value_at(&node->fields, index));
        }
        free(order);
    }
    if (node->has_children) put_field(ts_json_object_append(&json, SV_LIT("children")), &node->children);
    if (node->has_subtypes) put_types(ts_json_object_append(&json, SV_LIT("subtypes")), &node->subtypes);
    return json;
}

static bool json_equal(const TsJson *a, const TsJson *b) {
    if (a->kind != b->kind) return false;
    switch (a->kind) {
        case TS_JSON_BOOL: return a->boolean == b->boolean;
        case TS_JSON_STRING: return sv_eq(str_view(&a->string), str_view(&b->string));
        case TS_JSON_ARRAY:
            if (a->array.len != b->array.len) return false;
            for (size_t i = 0; i < a->array.len; ++i)
                if (!json_equal(&a->array.items[i], &b->array.items[i])) return false;
            return true;
        case TS_JSON_OBJECT:
            if (a->object.len != b->object.len) return false;
            for (size_t i = 0; i < a->object.len; ++i) {
                const TsJsonMember *x = &a->object.items[i], *y = &b->object.items[i];
                if (!sv_eq(str_view(&x->key), str_view(&y->key)) || !json_equal(&x->value, &y->value)) return false;
            }
            return true;
        default:
            return false;
    }
}

static bool less_node(void *context, size_t left, size_t right) {
    const Node *const *nodes = context;
    const Node *a = nodes[left], *b = nodes[right];
    if (a->has_subtypes != b->has_subtypes) return a->has_subtypes;
    const bool a_leaf = !a->has_children && !a->has_fields, b_leaf = !b->has_children && !b->has_fields;
    if (a_leaf != b_leaf) return !a_leaf;
    return sv_cmp(a->type.kind, b->type.kind) < 0;
}

static TsJson render_nodes(Status *status) {
    ARRAY(const Node *) nodes = ARRAY_INIT;
    size_t *sorted = strmap_sorted_order(&status->nodes);
    for (size_t i = 0; i < strmap_len(&status->nodes); ++i)
        array_push(&nodes, strmap_value_at(&status->nodes, sorted[i]));
    free(sorted);
    for (size_t i = 0; i < status->anonymous.len; ++i) array_push(&nodes, &status->anonymous.items[i]);
    ARRAY(size_t) order = ARRAY_INIT;
    for (size_t i = 0; i < nodes.len; ++i) array_push(&order, i);
    // Rust orders equal keys using the original NodeInfoJSON layout.
    ts_rust_sort(order.items, order.len, 112, false, less_node, nodes.items);
    TsJson out = {.kind = TS_JSON_ARRAY};
    for (size_t i = 0; i < order.len; ++i) {
        TsJson json = node_json(nodes.items[order.items[i]]);
        if (!out.array.len || !json_equal(&array_last(&out.array), &json)) array_push(&out.array, json);
        else ts_json_free(&json);
    }
    array_free(&nodes);
    array_free(&order);
    return out;
}

static void free_aliases(Aliases *aliases, size_t count) {
    for (size_t i = 0; i < count; ++i) array_free(&aliases[i]);
    free(aliases);
}

static void free_status(Status *status) {
    free_aliases(status->variables, status->input->variable_count);
    free_aliases(status->terminals, status->input->terminal_count);
    free_aliases(status->externals, status->input->external_count);
    for (size_t i = 0; i < strmap_len(&status->nodes); ++i) {
        Node *node = strmap_value_at(&status->nodes, i);
        for (size_t j = 0; j < strmap_len(&node->fields); ++j)
            array_free(&((Field *)strmap_value_at(&node->fields, j))->types);
        strmap_free(&node->fields);
        array_free(&node->children.types);
    }
    for (size_t i = 0; i < status->supertypes.len; ++i) array_free(&status->supertypes.items[i].subtypes);
    strmap_free(&status->nodes);
    strmap_free(&status->extras);
    array_free(&status->supertypes);
    array_free(&status->anonymous);
}

bool tsgen_node_types_json(const TsNodeTypesInput *input, TsJson *out, Str *error) {
    Status status = {
        .input = input,
        .variables = xcalloc(input->variable_count, sizeof(Aliases)),
        .terminals = xcalloc(input->terminal_count, sizeof(Aliases)),
        .externals = xcalloc(input->external_count, sizeof(Aliases)),
    };
    strmap_init(&status.extras, sizeof(bool));
    strmap_init(&status.nodes, sizeof(Node));
    collect_aliases(&status);
    bool ok = true;
    for (size_t i = 0; i < input->variable_count && ok; ++i) ok = add_variable(&status, i, error);
    if (ok) ok = sort_supertypes(&status, error);
    if (ok) {
        for (size_t i = 0; i < strmap_len(&status.nodes); ++i) {
            Node *node = strmap_value_at(&status.nodes, i);
            if (!node->children.types.len) node->has_children = false;
            if (node->has_children) prune_subtypes(&status, &node->children.types);
            for (size_t j = 0; j < strmap_len(&node->fields); ++j)
                prune_subtypes(&status, &((Field *)strmap_value_at(&node->fields, j))->types);
        }
        add_tokens(&status, input->terminals, status.terminals, input->terminal_count);
        add_tokens(&status, input->externals, status.externals, input->external_count);
        ts_json_free(out);
        *out = render_nodes(&status);
    }
    free_status(&status);
    return ok;
}
