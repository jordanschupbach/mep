#include "ruby_lsp_infer.h"
#include "base/map.h"
#include "ruby_lsp_cursor.h"

#include <string.h>

static bool is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

static TSNode field(TSNode node, const char *name) {
    return ts_node_child_by_field_name(node, name, (uint32_t)strlen(name));
}

static StrView text(StrView source, TSNode node) {
    if (ts_node_is_null(node)) return (StrView){0};
    uint32_t start = ts_node_start_byte(node);
    return sv_sub(source, start, ts_node_end_byte(node) - start);
}

static RubyInferredType literal_type(const char *name, const char *element) {
    return (RubyInferredType){str_from(sv_from_cstr(name)), str_from(sv_from_cstr(element)), false};
}

void ruby_inferred_type_free(RubyInferredType *type) {
    str_free(&type->name);
    str_free(&type->element);
}

static RubyTypeName view(const RubyInferredType *type) {
    return (RubyTypeName){str_view(&type->name), str_view(&type->element), type->meta};
}

static RubyInferredType symbol_return(const RubyWorld *world, const RubyWorldSymbol *symbol, RubyTypeName receiver);

static StrView self_class(const RubyCursorContext *context) {
    return context->nesting.len ? str_view(&context->nesting.items[context->nesting.len - 1]) : SV_LIT("Object");
}

RubyInferredType ruby_infer_self(const RubyInferOps *ops, uint32_t offset) {
    RubyCursorContext context = ruby_lsp_cursor_context(ops->source, ops->root, offset);
    RubyInferredType type = {.name = str_from(self_class(&context)), .meta = context.self_meta};
    strlist_free(&context.nesting);
    return type;
}

static RubyInferredType infer_constant(const RubyInferOps *ops, StrView name, uint32_t at) {
    RubyCursorContext context = ruby_lsp_cursor_context(ops->source, ops->root, at);
    ARRAY(StrView) views = {0};
    for (size_t i = 0; i < context.nesting.len; ++i) array_push(&views, str_view(&context.nesting.items[i]));
    RubyInferredType result = ruby_infer_constant_type(ops->world, name, views.items, views.len);
    array_free(&views);
    strlist_free(&context.nesting);
    return result;
}

static RubyInferredType infer_identifier(const RubyInferOps *ops, StrView name, uint32_t offset, int depth);

static RubyInferredType call(const RubyInferOps *ops, StrView source, TSNode node, uint32_t at, int depth) {
    StrView name = text(source, field(node, "method"));
    if (!name.len) return (RubyInferredType){0};
    TSNode receiver = field(node, "receiver");
    bool implicit = ts_node_is_null(receiver);
    RubyInferredType type = implicit ? ruby_infer_self(ops, at) :
                                      ruby_infer_expression(ops, source, receiver, at, depth + 1);
    RubyInferredType result = {0};
    if (implicit || type.name.len) {
        bool found;
        result = ruby_infer_call_result(ops->world, view(&type), name, implicit, &found);
    }
    ruby_inferred_type_free(&type);
    return result;
}

static RubyInferredType subscript(const RubyInferOps *ops, StrView source, TSNode node, uint32_t at, int depth) {
    RubyInferredType type = ruby_infer_expression(ops, source, field(node, "object"), at, depth + 1);
    RubyInferredType result = {0};
    if (sv_eq_cstr(str_view(&type.name), "Array") && type.element.len) {
        result.name = type.element;
        type.element = (Str){0};
    } else if (type.name.len) {
        bool found;
        result = ruby_infer_call_result(ops->world, view(&type), SV_LIT("[]"), false, &found);
    }
    ruby_inferred_type_free(&type);
    return result;
}

static RubyInferredType binary(const RubyInferOps *ops, StrView source, TSNode node, uint32_t at, int depth) {
    StrView op = text(source, field(node, "operator"));
    if (sv_eq_cstr(op, "==") || sv_eq_cstr(op, "!=") || sv_eq_cstr(op, "<") || sv_eq_cstr(op, ">") ||
        sv_eq_cstr(op, "<=") || sv_eq_cstr(op, ">=")) return literal_type("TrueClass", "");
    if (sv_eq_cstr(op, "&&") || sv_eq_cstr(op, "and")) return (RubyInferredType){0};
    RubyInferredType left = ruby_infer_expression(ops, source, field(node, "left"), at, depth + 1);
    if (sv_eq_cstr(op, "||") || sv_eq_cstr(op, "or") || !left.name.len) return left;
    bool found;
    RubyInferredType result = ruby_infer_call_result(ops->world, view(&left), op, false, &found);
    StrView name = str_view(&left.name);
    if (!found && (sv_eq_cstr(name, "Integer") || sv_eq_cstr(name, "Float") ||
                   sv_eq_cstr(name, "String") || sv_eq_cstr(name, "Array"))) {
        ruby_inferred_type_free(&result);
        left.meta = false;
        return left;
    }
    ruby_inferred_type_free(&left);
    return result;
}

RubyInferredType ruby_infer_expression(const RubyInferOps *ops, StrView source, TSNode node, uint32_t at, int depth) {
    if (ts_node_is_null(node) || depth > 12) return (RubyInferredType){0};
    static const struct { const char *syntax, *type, *element; } literals[] = {
        {"string", "String", ""}, {"chained_string", "String", ""},
        {"heredoc_beginning", "String", ""}, {"subshell", "String", ""},
        {"integer", "Integer", ""}, {"float", "Float", ""},
        {"simple_symbol", "Symbol", ""}, {"delimited_symbol", "Symbol", ""},
        {"regex", "Regexp", ""}, {"nil", "NilClass", ""},
        {"true", "TrueClass", ""}, {"false", "FalseClass", ""},
        {"range", "Range", ""}, {"lambda", "Proc", ""}, {"hash", "Hash", ""},
        {"string_array", "Array", "String"}, {"symbol_array", "Array", "Symbol"},
    };
    const char *syntax = ts_node_type(node);
    for (size_t i = 0; i < sizeof(literals) / sizeof(literals[0]); ++i) {
        if (strcmp(syntax, literals[i].syntax) == 0) return literal_type(literals[i].type, literals[i].element);
    }
    if (is(node, "program") || is(node, "parenthesized_statements") || is(node, "body_statement") ||
        is(node, "then") || is(node, "begin")) {
        uint32_t count = ts_node_named_child_count(node);
        for (uint32_t i = count; i > 0; --i) {
            TSNode child = ts_node_named_child(node, i - 1);
            if (!is(child, "comment")) return ruby_infer_expression(ops, source, child, at, depth + 1);
        }
    } else if (is(node, "array")) {
        RubyInferredType array = literal_type("Array", "");
        if (ts_node_named_child_count(node)) {
            RubyInferredType first = ruby_infer_expression(ops, source, ts_node_named_child(node, 0), at, depth + 1);
            if (!first.meta) {
                str_free(&array.element);
                array.element = first.name;
                first.name = (Str){0};
            }
            ruby_inferred_type_free(&first);
        }
        return array;
    } else if (is(node, "self")) {
        return ruby_infer_self(ops, at);
    } else if (is(node, "constant") || is(node, "scope_resolution")) {
        return infer_constant(ops, text(source, node), at);
    } else if (is(node, "instance_variable")) {
        return ruby_infer_ivar(ops, text(source, node), at, depth);
    } else if (is(node, "identifier")) {
        return infer_identifier(ops, text(source, node), at, depth);
    } else if (is(node, "call")) {
        return call(ops, source, node, at, depth);
    } else if (is(node, "element_reference")) {
        return subscript(ops, source, node, at, depth);
    } else if (is(node, "binary")) {
        return binary(ops, source, node, at, depth);
    } else if (is(node, "conditional") || is(node, "assignment")) {
        TSNode child = field(node, is(node, "conditional") ? "consequence" : "right");
        return ruby_infer_expression(ops, source, child, at, depth + 1);
    }
    return (RubyInferredType){0};
}

static Str resolve_name(const RubyWorld *world, StrView name, const StrView *nesting, size_t count) {
    if (!name.len) return (Str){0};
    Str result = ruby_world_resolve(world, name, nesting, count);
    if (!result.len) {
        str_free(&result);
        return str_from(name);
    }
    return result;
}

RubyInferredType ruby_infer_yard_type(const RubyWorld *world, StrView types, RubyTypeName receiver,
                                     StrView owner, const StrView *nesting, size_t count) {
    Str first = ruby_yard_first_type(types);
    StrView annotation = str_view(&first);
    RubyInferredType result = {0};
    if (sv_eq_cstr(annotation, "self") || sv_eq_cstr(annotation, "$self")) {
        result = (RubyInferredType){str_from(receiver.name), str_from(receiver.element), receiver.meta};
    } else if (annotation.len) {
        RubyTypeName type = ruby_parse_type_name(annotation);
        if (sv_eq_cstr(type.name, "$instance")) {
            result = (RubyInferredType){str_from(receiver.name), str_from(receiver.element), false};
        } else if (sv_eq_cstr(type.name, "$elem")) {
            result.name = str_from(receiver.element);
        } else {
            ARRAY(StrView) scopes = {0};
            if (owner.len && (!count || !sv_eq(nesting[count - 1], owner))) {
                for (size_t i = 0; i < count; ++i) array_push(&scopes, nesting[i]);
                array_push(&scopes, owner);
                nesting = scopes.items;
                count = scopes.len;
            }
            result.name = resolve_name(world, type.name, nesting, count);
            if (sv_eq_cstr(type.element, "$elem")) type.element = receiver.element;
            if (type.element.len && type.element.ptr[0] != '$') {
                result.element = resolve_name(world, ruby_parse_type_name(type.element).name, nesting, count);
            } else {
                result.element = str_from(type.element);
            }
            result.meta = type.meta;
            array_free(&scopes);
        }
    }
    str_free(&first);
    return result;
}

StrView ruby_infer_return_annotation(const YardDoc *doc, StrView fallback) {
    if (!doc) return fallback;
    if (doc->returns.len) return str_view(&doc->returns.items[0].types);
    for (size_t i = 0; i < doc->overloads.len; ++i) {
        const YardDoc *overload = doc->overloads.items[i].doc;
        if (overload && overload->returns.len) return str_view(&overload->returns.items[0].types);
    }
    return fallback;
}

size_t ruby_infer_block_parameter(TSNode block, TSNode definition) {
    TSNode parameters = field(block, "parameters");
    if (ts_node_is_null(parameters)) return 0;
    uint32_t start = ts_node_start_byte(definition), end = ts_node_end_byte(definition);
    uint32_t count = ts_node_named_child_count(parameters);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode parameter = ts_node_named_child(parameters, i);
        if (ts_node_start_byte(parameter) <= start && end <= ts_node_end_byte(parameter)) return i;
    }
    return 0;
}

bool ruby_infer_iterator(StrView method) {
    static const char *const names[] = {
        "each", "map", "collect", "flat_map", "select", "filter", "filter_map", "reject", "find", "detect",
        "each_with_index", "each_with_object", "sort_by", "min_by", "max_by", "group_by", "partition", "sum",
        "count", "any?", "all?", "none?", "take_while", "drop_while", "find_index", "each_entry", "map!",
        "select!", "reject!", "delete_if", "keep_if", "uniq", "sort",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (sv_eq_cstr(method, names[i])) return true;
    }
    return false;
}

static TSNode class_scope(TSNode root, uint32_t offset) {
    if (!ts_node_is_null(root)) {
        TSNode node = ts_node_descendant_for_byte_range(root, offset, offset);
        for (; !ts_node_is_null(node); node = ts_node_parent(node)) {
            if (is(node, "class") || is(node, "module")) return node;
        }
    }
    return (TSNode){0};
}

typedef ARRAY(TSNode) RubyAssignmentValues;

static void ivar_values(RubyAssignmentValues *values, StrView source, TSNode node, StrView name) {
    if (is(node, "assignment")) {
        TSNode left = field(node, "left");
        if (is(left, "instance_variable") && sv_eq(text(source, left), name)) {
            TSNode right = field(node, "right");
            if (!ts_node_is_null(right)) array_push(values, right);
        }
    }
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) ivar_values(values, source, ts_node_named_child(node, i), name);
}

RubyInferredType ruby_infer_ivar(const RubyInferOps *ops, StrView name, uint32_t offset, int depth) {
    RubyInferredType result = {0};
    if (depth < 10) {
        RubyAssignmentValues values = {0};
        TSNode scope = class_scope(ops->root, offset);
        if (!ts_node_is_null(scope)) ivar_values(&values, ops->source, scope, name);
        for (size_t i = 0; i < values.len; ++i) {
            TSNode right = values.items[i];
            result = ruby_infer_expression(ops, ops->source, right, ts_node_start_byte(right), depth + 1);
            if (result.name.len) break;
            ruby_inferred_type_free(&result);
        }
        array_free(&values);
        if (result.name.len) return result;
    }
    RubyCursorContext context = ruby_lsp_cursor_context(ops->source, ops->root, offset);
    StrView owner = self_class(&context);
    StrView attr = name.len > 1 ? sv_tail(name, 1) : name;
    RubyWorldMatches matches = ruby_world_methods(ops->world, owner, false, &attr);
    for (size_t i = 0; i < matches.len; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(ops->world, matches.items[i]);
        if (symbol && symbol->kind == RUBY_DEF_ATTR) {
            result = symbol_return(ops->world, symbol, (RubyTypeName){.name = owner});
            break;
        }
    }
    ruby_world_matches_free(&matches);
    strlist_free(&context.nesting);
    return result;
}

static void ivar_names(StrMap *names, StrView source, TSNode node, StrView prefix) {
    if (is(node, "instance_variable") || is(node, "class_variable")) {
        StrView name = text(source, node);
        if (name.len > prefix.len && sv_starts_with(name, prefix)) strmap_put(names, name, NULL);
    }
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) ivar_names(names, source, ts_node_named_child(node, i), prefix);
}

StrList ruby_infer_ivar_candidates(StrView source, TSNode root, uint32_t offset, StrView prefix) {
    StrList result = {0};
    if (ts_node_is_null(root)) return result;
    TSNode scope = class_scope(root, offset);
    StrMap names;
    strmap_init(&names, sizeof(bool));
    ivar_names(&names, source, ts_node_is_null(scope) ? root : scope, prefix);
    for (size_t i = 0; i < strmap_len(&names); ++i) strlist_push(&result, strmap_key_at(&names, i));
    strlist_sort(&result);
    strmap_free(&names);
    return result;
}

static RubyInferredType symbol_return(const RubyWorld *world, const RubyWorldSymbol *symbol, RubyTypeName receiver) {
    return ruby_infer_yard_type(world, symbol->return_annotation, receiver, symbol->owner,
                               symbol->nesting, symbol->nesting_count);
}

RubyInferredType ruby_infer_call_result(const RubyWorld *world, RubyTypeName receiver, StrView name,
                                       bool implicit_receiver, bool *found) {
    *found = false;
    RubyInferredType result = {0};
    if (receiver.name.len) {
        RubyWorldMatches methods = ruby_world_methods(world, receiver.name, receiver.meta, &name);
        if (receiver.meta && sv_eq_cstr(name, "new")) {
            *found = true;
            for (size_t i = 0; i < methods.len; ++i) {
                const RubyWorldSymbol *symbol = ruby_world_symbol(world, methods.items[i]);
                if (!symbol || symbol->builtin) continue;
                result = symbol_return(world, symbol, receiver);
                if (result.name.len) break;
                ruby_inferred_type_free(&result);
            }
            if (!result.name.len) result.name = str_from(receiver.name);
        } else if (methods.len) {
            const RubyWorldSymbol *symbol = ruby_world_symbol(world, methods.items[0]);
            if (symbol) {
                *found = true;
                result = symbol_return(world, symbol, receiver);
            }
        }
        ruby_world_matches_free(&methods);
    }
    if (!*found && implicit_receiver) {
        RubyWorldMatches top = ruby_world_group(world, RUBY_WORLD_TOP_LEVEL, (StrView){0});
        for (size_t i = 0; i < top.len; ++i) {
            const RubyWorldSymbol *symbol = ruby_world_symbol(world, top.items[i]);
            if (symbol && sv_eq(symbol->name, name)) {
                *found = true;
                result = symbol_return(world, symbol, receiver);
                break;
            }
        }
        ruby_world_matches_free(&top);
    }
    return result;
}

RubyInferredType ruby_infer_constant_type(const RubyWorld *world, StrView name, const StrView *nesting, size_t count) {
    Str fqn = ruby_world_resolve(world, name, nesting, count);
    RubyInferredType result = {0};
    if (!fqn.len) {
        str_free(&fqn);
        return result;
    }
    if (ruby_world_has_namespace(world, str_view(&fqn))) return (RubyInferredType){.name = fqn, .meta = true};
    RubyWorldMatches constants = ruby_world_group(world, RUBY_WORLD_CONSTANTS, str_view(&fqn));
    for (size_t i = 0; i < constants.len; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(world, constants.items[i]);
        if (!symbol || !symbol->has_constant_annotation) continue;
        result = ruby_infer_yard_type(world, symbol->constant_annotation, (RubyTypeName){0}, symbol->owner,
                                     symbol->nesting, symbol->nesting_count);
        break;
    }
    ruby_world_matches_free(&constants);
    str_free(&fqn);
    return result;
}

/* For signature and block annotations, constructors fall back to initialize. */
RubyWorldMatches ruby_infer_lookup(const RubyWorld *world, RubyTypeName receiver, StrView name) {
    if (!receiver.name.len) return (RubyWorldMatches){0};
    RubyWorldMatches matches = ruby_world_methods(world, receiver.name, receiver.meta, &name);
    if (!receiver.meta || !sv_eq_cstr(name, "new")) return matches;
    for (size_t i = 0; i < matches.len; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(world, matches.items[i]);
        if (symbol && !symbol->builtin) return matches;
    }
    StrView initialize = SV_LIT("initialize");
    RubyWorldMatches candidates = ruby_world_methods(world, receiver.name, false, &initialize);
    if (candidates.len) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(world, candidates.items[0]);
        if (symbol && !symbol->builtin) {
            ruby_world_matches_free(&matches);
            return candidates;
        }
    }
    ruby_world_matches_free(&candidates);
    return matches;
}

static RubyInferredType parameter_type(const RubyInferOps *ops, const RubyLocal *local, uint32_t offset, int depth) {
    const RubyWorldSymbol *method = ruby_world_method_at(ops->world, ops->file, ts_node_start_point(local->owner));
    if (method && method->doc) {
        for (size_t i = 0; i < method->doc->params.len; ++i) {
            const YardParam *param = &method->doc->params.items[i];
            if (param->types.len && sv_eq(str_view(&param->name), local->name)) {
                RubyInferredType self = ruby_infer_self(ops, offset);
                RubyInferredType result = ruby_infer_yard_type(ops->world, str_view(&param->types), view(&self),
                    method->owner, method->nesting, method->nesting_count);
                ruby_inferred_type_free(&self);
                return result;
            }
        }
    }
    TSNode parent = ts_node_parent(local->definition);
    if (is(parent, "optional_parameter") || is(parent, "keyword_parameter")) {
        TSNode value = field(parent, "value");
        if (!ts_node_is_null(value)) {
            return ruby_infer_expression(ops, ops->source, value, ts_node_start_byte(value), depth + 1);
        }
    }
    return (RubyInferredType){0};
}

static RubyInferredType block_parameter_type(const RubyInferOps *ops, const RubyLocal *local, int depth) {
    TSNode call_node = ts_node_parent(local->owner);
    if (!is(call_node, "call")) return (RubyInferredType){0};
    size_t index = ruby_infer_block_parameter(local->owner, local->definition);
    TSNode receiver = field(call_node, "receiver");
    StrView name = text(ops->source, field(call_node, "method"));
    uint32_t offset = ts_node_start_byte(call_node);
    RubyInferredType recv = ts_node_is_null(receiver) ? ruby_infer_self(ops, offset) :
                            ruby_infer_expression(ops, ops->source, receiver, offset, depth + 1);
    RubyWorldMatches matches = ruby_infer_lookup(ops->world, view(&recv), name);
    RubyInferredType result = {0};
    bool annotated = false;
    for (size_t i = 0; i < matches.len; ++i) {
        const RubyWorldSymbol *method = ruby_world_symbol(ops->world, matches.items[i]);
        if (method && method->doc && index < method->doc->yieldparams.len) {
            StrView types = str_view(&method->doc->yieldparams.items[index].types);
            if (types.len) {
                result = ruby_infer_yard_type(ops->world, types, view(&recv), method->owner,
                                              method->nesting, method->nesting_count);
                annotated = true;
                break;
            }
        }
    }
    if (!annotated && !index && recv.element.len && ruby_infer_iterator(name)) {
        result.name = recv.element;
        recv.element = (Str){0};
    }
    ruby_world_matches_free(&matches);
    ruby_inferred_type_free(&recv);
    return result;
}

RubyInferredType ruby_infer_local_type(const RubyInferOps *ops, const RubyLocal *local, uint32_t offset, int depth) {
    switch (local->kind) {
    case RUBY_LOCAL_ASSIGNMENT:
        if (!ts_node_is_null(local->value)) {
            return ruby_infer_expression(ops, ops->source, local->value, ts_node_start_byte(local->value), depth + 1);
        }
        break;
    case RUBY_LOCAL_PARAM: return parameter_type(ops, local, offset, depth);
    case RUBY_LOCAL_BLOCK: return block_parameter_type(ops, local, depth);
    case RUBY_LOCAL_RESCUE: {
        TSNode exceptions = field(local->owner, "exceptions");
        if (!ts_node_is_null(exceptions) && ts_node_named_child_count(exceptions)) {
            RubyInferredType result = ruby_infer_expression(ops, ops->source, ts_node_named_child(exceptions, 0),
                                                           offset, depth + 1);
            result.meta = false;
            return result;
        }
        return literal_type("StandardError", "");
    }
    case RUBY_LOCAL_FOR: break;
    }
    return (RubyInferredType){0};
}

static RubyInferredType infer_identifier(const RubyInferOps *ops, StrView name, uint32_t offset, int depth) {
    RubyLocals locals = ruby_lsp_locals(ops->source, ops->root, offset);
    RubyInferredType result = {0};
    bool local = false;
    for (size_t i = locals.len; i > 0; --i) {
        const RubyLocal *entry = &locals.items[i - 1];
        if (!sv_eq(entry->name, name)) continue;
        local = true;
        result = ruby_infer_local_type(ops, entry, offset, depth);
        if (result.name.len) break;
        ruby_inferred_type_free(&result);
    }
    ruby_lsp_locals_free(&locals);
    if (local) return result;

    RubyInferredType self = ruby_infer_self(ops, offset);
    RubyWorldMatches matches = ruby_infer_lookup(ops->world, view(&self), name);
    if (matches.len) {
        const RubyWorldSymbol *method = ruby_world_symbol(ops->world, matches.items[0]);
        if (method) result = symbol_return(ops->world, method, view(&self));
    } else {
        RubyWorldMatches top = ruby_world_group(ops->world, RUBY_WORLD_TOP_LEVEL, (StrView){0});
        for (size_t i = 0; i < top.len; ++i) {
            const RubyWorldSymbol *method = ruby_world_symbol(ops->world, top.items[i]);
            if (method && sv_eq(method->name, name)) {
                result = symbol_return(ops->world, method, view(&self));
                break;
            }
        }
        ruby_world_matches_free(&top);
    }
    ruby_world_matches_free(&matches);
    ruby_inferred_type_free(&self);
    return result;
}
