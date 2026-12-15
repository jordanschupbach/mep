#include "ocaml_lsp_bindings.h"

#include <string.h>

#include "base/map.h"

typedef struct Walk {
    StrView source;
    OcamlLocalAnalysis result;
} Walk;

static bool is(TSNode node, const char *kind) {
    return !ts_node_is_null(node) && !strcmp(ts_node_type(node), kind);
}

static void pattern_nodes(TSNode node, OcamlPatternNames *out) {
    if (ts_node_is_null(node)) return;
    if (is(node, "value_name") || is(node, "value_pattern")) {
        array_push(out, node);
        return;
    }
    const TSNode def = is(node, "parameter") ? ocaml_lsp_field(node, "default") : (TSNode){0};
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        const char *kind = ts_node_type(child);
        if (!strcmp(kind, "constructor_path") || !strcmp(kind, "field_path") || !strcmp(kind, "module_path") ||
            strstr(kind, "_type") || !strcmp(kind, "attribute") || !strcmp(kind, "item_attribute") ||
            (!ts_node_is_null(def) && ts_node_eq(def, child))) continue;
        pattern_nodes(child, out);
    }
}

static OcamlLocalBinding *add_binding(Walk *walk, TSNode node, uint32_t start, uint32_t end, const char *prefix,
                                      StrView suffix) {
    const StrView name = ocaml_lsp_node_text(node, walk->source);
    if (!name.len || sv_eq_cstr(name, "_")) return NULL;
    OcamlLocalBinding binding = {.node = node, .name = name, .start = start, .end = end,
                                 .display = str_from_cstr(prefix)};
    str_append(&binding.display, suffix);
    array_push(&walk->result.bindings, binding);
    return &array_last(&walk->result.bindings);
}

static void parameters(Walk *walk, TSNode owner, uint32_t end) {
    const uint32_t count = ts_node_named_child_count(owner);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode parameter = ts_node_named_child(owner, i);
        if (!is(parameter, "parameter")) continue;
        OcamlPatternNames names = {0};
        pattern_nodes(ocaml_lsp_field(parameter, "pattern"), &names);
        const TSNode label = ocaml_lsp_child_of_type(parameter, "label_name");
        if (!names.len && !ts_node_is_null(label)) array_push(&names, label);
        const bool labelled = ocaml_lsp_has_token(parameter, "~") || ocaml_lsp_has_token(parameter, "?");
        Str display = ocaml_lsp_collapse(ocaml_lsp_node_text(parameter, walk->source));
        for (size_t j = 0; j < names.len; ++j) {
            const TSNode name = names.items[j];
            OcamlLocalBinding *binding = add_binding(walk, name, ts_node_start_byte(parameter), end,
                                                     "(parameter) ", str_view(&display));
            if (binding) binding->label_pun = labelled && (ts_node_is_null(label) || ts_node_eq(label, name));
        }
        str_free(&display);
        array_free(&names);
    }
}

static void value_definition(Walk *walk, TSNode node, uint32_t start, uint32_t end, bool top, bool let_in) {
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode let = ts_node_named_child(node, i);
        if (!is(let, "let_binding")) continue;
        OcamlPatternNames names = {0};
        pattern_nodes(ocaml_lsp_field(let, "pattern"), &names);
        Str head = STR_INIT;
        if (names.len == 1) head = ocaml_lsp_binding_head(let, walk->source);
        for (size_t j = 0; j < names.len; ++j) {
            const TSNode name = names.items[j];
            const StrView suffix = names.len == 1 ? str_view(&head) : ocaml_lsp_node_text(name, walk->source);
            OcamlLocalBinding *binding = add_binding(walk, name, start, end, "let ", suffix);
            if (!binding) continue;
            binding->top_level = top;
            binding->let_in = let_in;
            if (names.len == 1) binding->parameters = ocaml_lsp_binding_parameters(let, walk->source);
        }
        str_free(&head);
        array_free(&names);
        parameters(walk, let, ts_node_end_byte(let));
    }
}

static void add_open(Walk *walk, TSNode path, uint32_t start, uint32_t end) {
    if (ts_node_is_null(path)) return;
    OcamlLocalOpen open = {ocaml_lsp_split_path(ocaml_lsp_node_text(path, walk->source)),
                           ts_node_start_byte(path), start, end};
    if (open.path.len) array_push(&walk->result.opens, open);
    else strlist_free(&open.path);
}

static void add_reference(Walk *walk, TSNode name, bool label_pun, bool field_pun) {
    const OcamlLocalReference ref = {name, ocaml_lsp_node_text(name, walk->source), -1, label_pun, field_pun};
    array_push(&walk->result.refs, ref);
}

static void walk_node(Walk *walk, TSNode node) {
    const uint32_t count = ts_node_named_child_count(node);
    const uint32_t end = ts_node_end_byte(node);
    const bool top = is(node, "compilation_unit");
    if (top || is(node, "structure") || is(node, "signature")) {
        for (uint32_t i = 0; i < count; ++i) {
            const TSNode child = ts_node_named_child(node, i);
            if (is(child, "value_definition")) {
                const bool rec = ocaml_lsp_has_token(child, "rec");
                value_definition(walk, child, rec ? ts_node_start_byte(child) : ts_node_end_byte(child),
                                 end, top, false);
            } else if (is(child, "open_module")) {
                add_open(walk, ocaml_lsp_field(child, "module"), ts_node_end_byte(child), end);
            }
            walk_node(walk, child);
        }
        return;
    }
    if (is(node, "let_expression")) {
        const TSNode body = ocaml_lsp_field(node, "body");
        for (uint32_t i = 0; i < count; ++i) {
            const TSNode child = ts_node_named_child(node, i);
            if (is(child, "value_definition")) {
                const bool rec = ocaml_lsp_has_token(child, "rec");
                const uint32_t start = rec ? ts_node_start_byte(child) :
                    ts_node_is_null(body) ? ts_node_end_byte(child) : ts_node_start_byte(body);
                value_definition(walk, child, start, end, false, true);
            } else if (is(child, "open_module")) {
                add_open(walk, ocaml_lsp_field(child, "module"), ts_node_end_byte(child), end);
            }
        }
    } else if (is(node, "local_open_expression")) {
        const TSNode path = ocaml_lsp_child_of_type(node, "module_path");
        if (!ts_node_is_null(path)) add_open(walk, path, ts_node_end_byte(path), end);
    } else if (is(node, "fun_expression") || is(node, "method_definition") ||
               is(node, "class_binding") || is(node, "class_function")) {
        parameters(walk, node, end);
    } else if (is(node, "match_case")) {
        const TSNode pattern = ocaml_lsp_field(node, "pattern");
        OcamlPatternNames names = {0};
        pattern_nodes(pattern, &names);
        for (size_t i = 0; i < names.len; ++i) {
            const TSNode name = names.items[i];
            add_binding(walk, name, ts_node_end_byte(pattern), end, "(pattern) ",
                        ocaml_lsp_node_text(name, walk->source));
        }
        array_free(&names);
    } else if (is(node, "for_expression")) {
        const TSNode name = ocaml_lsp_field(node, "name");
        if (!ts_node_is_null(name)) {
            OcamlLocalBinding *binding = add_binding(walk, name, ts_node_end_byte(name), end, "(for) ",
                                                     ocaml_lsp_node_text(name, walk->source));
            if (binding) str_append_cstr(&binding->display, " : int");
        }
    } else if (is(node, "value_path")) {
        const TSNode name = ocaml_lsp_child_of_type(node, "value_name");
        const TSNode path = ocaml_lsp_child_of_type(node, "module_path");
        if (!ts_node_is_null(name)) {
            if (ts_node_is_null(path)) add_reference(walk, name, false, false);
            else {
                const OcamlQualifiedReference ref = {
                    name, ocaml_lsp_node_text(name, walk->source),
                    ocaml_lsp_split_path(ocaml_lsp_node_text(path, walk->source)),
                };
                array_push(&walk->result.qualified_refs, ref);
            }
        }
        return;
    } else if (is(node, "field_expression") && count == 1) {
        const TSNode path = ts_node_named_child(node, 0);
        if (is(path, "field_path")) {
            const TSNode name = ocaml_lsp_child_of_type(path, "field_name");
            // Punned fields read their variables while keeping their field names on rename.
            if (!ts_node_is_null(name) && ts_node_is_null(ocaml_lsp_child_of_type(path, "module_path")))
                add_reference(walk, name, false, true);
        }
        return;
    } else if (is(node, "labeled_argument") && count == 1) {
        const TSNode label = ocaml_lsp_child_of_type(node, "label_name");
        if (!ts_node_is_null(label)) {
            add_reference(walk, label, true, false);
            return;
        }
    }
    for (uint32_t i = 0; i < count; ++i) walk_node(walk, ts_node_named_child(node, i));
}

static bool better_binding(const OcamlLocalBinding *binding, const OcamlLocalBinding *best, uint32_t byte) {
    return byte >= binding->start && byte < binding->end &&
           (!best || binding->start > best->start ||
            (binding->start == best->start && ts_node_start_byte(binding->node) > ts_node_start_byte(best->node)));
}

const OcamlLocalBinding *ocaml_lsp_binding_at(const OcamlLocalAnalysis *analysis, StrView name, uint32_t byte) {
    const OcamlLocalBinding *best = NULL;
    for (size_t i = 0; i < analysis->bindings.len; ++i) {
        const OcamlLocalBinding *binding = &analysis->bindings.items[i];
        if (sv_eq(binding->name, name) && better_binding(binding, best, byte)) best = binding;
    }
    return best;
}

typedef ARRAY(int) BindingIndices;

static void resolve_references(OcamlLocalAnalysis *analysis) {
    StrMap by_name;
    strmap_init(&by_name, sizeof(BindingIndices));
    for (size_t i = 0; i < analysis->bindings.len; ++i) {
        BindingIndices *indices = strmap_put(&by_name, analysis->bindings.items[i].name, NULL);
        array_push(indices, (int)i);
    }
    for (size_t i = 0; i < analysis->refs.len; ++i) {
        OcamlLocalReference *ref = &analysis->refs.items[i];
        const BindingIndices *indices = strmap_get(&by_name, ref->name);
        if (!indices) continue;
        const uint32_t byte = ts_node_start_byte(ref->node);
        for (size_t j = 0; j < indices->len; ++j) {
            const int index = indices->items[j];
            const OcamlLocalBinding *binding = &analysis->bindings.items[index];
            const OcamlLocalBinding *best = ref->binding < 0 ? NULL : &analysis->bindings.items[ref->binding];
            if (better_binding(binding, best, byte)) ref->binding = index;
        }
        if (ref->binding >= 0) ++analysis->bindings.items[ref->binding].references;
    }
    for (size_t i = 0; i < strmap_len(&by_name); ++i) {
        BindingIndices *indices = strmap_value_at(&by_name, i);
        array_free(indices);
    }
    strmap_free(&by_name);
}

OcamlLocalAnalysis ocaml_lsp_local_analysis(TSNode root, StrView source) {
    Walk walk = {.source = source};
    walk_node(&walk, root);
    resolve_references(&walk.result);
    return walk.result;
}

void ocaml_lsp_local_analysis_free(OcamlLocalAnalysis *analysis) {
    for (size_t i = 0; i < analysis->bindings.len; ++i) {
        str_free(&analysis->bindings.items[i].display);
        strlist_free(&analysis->bindings.items[i].parameters);
    }
    for (size_t i = 0; i < analysis->qualified_refs.len; ++i)
        strlist_free(&analysis->qualified_refs.items[i].path);
    for (size_t i = 0; i < analysis->opens.len; ++i) strlist_free(&analysis->opens.items[i].path);
    array_free(&analysis->bindings);
    array_free(&analysis->refs);
    array_free(&analysis->qualified_refs);
    array_free(&analysis->opens);
}
