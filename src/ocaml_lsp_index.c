#include "ocaml_lsp_index.h"

#include <stdlib.h>
#include <string.h>

#include "base/mem.h"

static OcamlIndexedModule *new_module(void) {
    OcamlIndexedModule *module = xcalloc(1, sizeof *module);
    module->references = 1;
    return module;
}

static void free_item(OcamlIndexedItem *item) {
    str_free(&item->name);
    str_free(&item->signature);
    str_free(&item->type);
    str_free(&item->doc);
    str_free(&item->deprecated);
    str_free(&item->owner_type);
    str_free(&item->alias);
    str_free(&item->module_type);
    strlist_free(&item->param_names);
    ocaml_index_free(item->members);
}

static void set_path(OcamlIndexedModule *module, StrView path) {
    module->path = path;
    for (size_t i = 0; i < module->items.len; ++i)
        if (module->items.items[i].members) set_path(module->items.items[i].members, path);
}

void ocaml_index_set_file(OcamlIndexedModule *module, StrView path, StrView name) {
    str_set(&module->owned_path, path);
    str_set(&module->name, name);
    set_path(module, str_view(&module->owned_path));
}

void ocaml_index_retain(OcamlIndexedModule *module) {
    if (module) ++module->references;
}

void ocaml_index_free(OcamlIndexedModule *module) {
    if (!module || --module->references) return;
    for (size_t i = 0; i < module->items.len; ++i) free_item(&module->items.items[i]);
    array_free(&module->items);
    strlist_free(&module->includes);
    strlist_free(&module->include_types);
    str_free(&module->doc);
    str_free(&module->name);
    str_free(&module->owned_path);
    free(module);
}

static bool is(TSNode node, const char *kind) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), kind) == 0;
}

static Str collapsed(TSNode node, StrView source) {
    return ocaml_lsp_collapse(ocaml_lsp_node_text(node, source));
}

static void append_collapsed(Str *out, TSNode node, StrView source) {
    Str text = collapsed(node, source);
    str_append(out, str_view(&text));
    str_free(&text);
}

static OcamlIndexedItem item_base(OcamlIndexedKind kind, TSNode node, TSNode name, StrView source) {
    OcamlIndexedItem item = {.kind = kind, .name = str_from(ocaml_lsp_node_text(name, source)),
                             .start = ts_node_start_point(node), .end = ts_node_end_point(node),
                             .sel_start = ts_node_start_point(name), .sel_end = ts_node_end_point(name)};
    return item;
}

static void signature_name(OcamlIndexedItem *item, const char *prefix) {
    item->signature = str_from_cstr(prefix);
    str_append(&item->signature, str_view(&item->name));
}

static void append_type(Str *signature, const Str *type) {
    str_append_cstr(signature, " : ");
    str_append(signature, str_view(type));
}

static void mark_deprecated(OcamlIndexedItem *item, TSNode node, StrView source) {
    StrView message;
    if (ocaml_lsp_deprecated_attribute(node, source, &message)) {
        item->is_deprecated = true;
        str_set(&item->deprecated, message);
    }
}

static void module_type(TSNode node, OcamlIndexedItem *item, StrView source) {
    if (is(node, "signature")) {
        ocaml_index_free(item->members);
        item->members = ocaml_index_node(node, source, true);
        str_append_cstr(&item->signature, " : sig ... end");
    } else if (is(node, "module_type_path")) {
        str_free(&item->module_type);
        item->module_type = collapsed(node, source);
        append_type(&item->signature, &item->module_type);
    } else if (is(node, "module_type_of")) {
        TSNode module = ocaml_lsp_field(node, "module");
        if (ts_node_is_null(module)) module = ocaml_lsp_child_of_type(node, "module_path");
        str_free(&item->alias);
        item->alias = collapsed(module, source);
        str_append_cstr(&item->signature, " : module type of ");
        str_append(&item->signature, str_view(&item->alias));
    } else if (is(node, "module_type_constraint")) {
        module_type(ocaml_lsp_field(node, "module_type"), item, source);
    } else if (is(node, "functor_type")) {
        str_append_cstr(&item->signature, " : ");
        append_collapsed(&item->signature, node, source);
        TSNode body = ocaml_lsp_field(node, "body");
        if (ts_node_is_null(body)) body = ts_node_named_child(node, ts_node_named_child_count(node) - 1);
        OcamlIndexedItem temporary = {0};
        module_type(body, &temporary, source);
        ocaml_index_free(item->members);
        item->members = temporary.members;
        temporary.members = NULL;
        free_item(&temporary);
        if (item->members) item->members->opaque = true;
    } else if (is(node, "parenthesized_module_type")) {
        module_type(ts_node_named_child(node, 0), item, source);
    }
}

static void module_expression(TSNode node, OcamlIndexedItem *item, StrView source) {
    if (ts_node_is_null(node)) return;
    if (is(node, "structure")) {
        if (!item->members) item->members = ocaml_index_node(node, source, false);
    } else if (is(node, "module_path") || is(node, "extended_module_path")) {
        if (item->members || item->module_type.len) return;
        str_free(&item->alias);
        item->alias = collapsed(node, source);
        if (sv_find_char(str_view(&item->signature), ':', 0) == SV_NPOS) {
            str_append_cstr(&item->signature, " = ");
            str_append(&item->signature, str_view(&item->alias));
        }
    } else if (is(node, "typed_module_expression")) {
        module_type(ocaml_lsp_field(node, "module_type"), item, source);
        module_expression(ocaml_lsp_field(node, "module"), item, source);
    } else if (is(node, "functor")) {
        TSNode body = ocaml_lsp_field(node, "body");
        if (ts_node_is_null(body)) body = ts_node_named_child(node, ts_node_named_child_count(node) - 1);
        OcamlIndexedItem temporary = {0};
        module_expression(body, &temporary, source);
        if (!item->members) {
            item->members = temporary.members;
            temporary.members = NULL;
        }
        free_item(&temporary);
        if (item->members) item->members->opaque = true;
    } else if (is(node, "parenthesized_module_expression")) {
        module_expression(ts_node_named_child(node, 0), item, source);
    } else if (!item->members) {
        item->members = new_module();
        item->members->opaque = true;
    }
}

static void module_binding(TSNode def, TSNode binding, StrView source, OcamlIndexedModule *module) {
    const TSNode name = ocaml_lsp_child_of_type(binding, "module_name");
    if (ts_node_is_null(name)) return;
    OcamlIndexedItem item = item_base(OCAML_INDEX_MODULE, def, name, source);
    signature_name(&item, "module ");
    const bool functor = !ts_node_is_null(ocaml_lsp_child_of_type(binding, "module_parameter"));
    module_type(ocaml_lsp_field(binding, "module_type"), &item, source);
    module_expression(ocaml_lsp_field(binding, "body"), &item, source);
    if (functor) {
        if (!item.members) item.members = new_module();
        item.members->opaque = true;
        const size_t prefix = 7 + item.name.len;
        Str signature = str_from(sv_sub(str_view(&item.signature), 0, prefix));
        const uint32_t count = ts_node_named_child_count(binding);
        for (uint32_t i = 0; i < count; ++i) {
            const TSNode parameter = ts_node_named_child(binding, i);
            if (!is(parameter, "module_parameter")) continue;
            str_push(&signature, ' ');
            append_collapsed(&signature, parameter, source);
        }
        str_append(&signature, sv_tail(str_view(&item.signature), prefix));
        str_free(&item.signature);
        item.signature = signature;
    }
    mark_deprecated(&item, def, source);
    array_push(&module->items, item);
}

static void add_include(StrList *list, TSNode node, StrView source) {
    Str name = collapsed(node, source);
    strlist_push(list, str_view(&name));
    str_free(&name);
}

static void include_node(TSNode node, StrView source, OcamlIndexedModule *module) {
    if (ts_node_is_null(node)) return;
    if (is(node, "module_path") || is(node, "extended_module_path")) {
        add_include(&module->includes, node, source);
    } else if (is(node, "module_type_path")) {
        add_include(&module->include_types, node, source);
    } else if (is(node, "module_type_of")) {
        TSNode target = ocaml_lsp_field(node, "module");
        if (ts_node_is_null(target)) target = ocaml_lsp_child_of_type(node, "module_path");
        if (!ts_node_is_null(target)) add_include(&module->includes, target, source);
    } else if (is(node, "module_type_constraint") || is(node, "typed_module_expression")) {
        include_node(ocaml_lsp_field(node, is(node, "typed_module_expression") ? "module" : "module_type"),
                     source, module);
    } else if (is(node, "signature") || is(node, "structure")) {
        OcamlIndexedModule *inner = ocaml_index_node(node, source, is(node, "signature"));
        for (size_t i = 0; i < inner->items.len; ++i) array_push(&module->items, inner->items.items[i]);
        inner->items.len = 0;  // items moved into the parent
        for (size_t i = 0; i < inner->includes.len; ++i)
            strlist_push(&module->includes, str_view(&inner->includes.items[i]));
        for (size_t i = 0; i < inner->include_types.len; ++i)
            strlist_push(&module->include_types, str_view(&inner->include_types.items[i]));
        ocaml_index_free(inner);
    } else if (is(node, "parenthesized_module_expression") || is(node, "parenthesized_module_type")) {
        include_node(ts_node_named_child(node, 0), source, module);
    } else {
        module->opaque = true;
    }
}

static void methods(TSNode node, StrView source, OcamlIndexedModule *module) {
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(node, i);
        if (is(child, "method_definition") || is(child, "method_specification")) {
            const TSNode name = ocaml_lsp_child_of_type(child, "method_name");
            if (ts_node_is_null(name)) continue;
            OcamlIndexedItem item = item_base(OCAML_INDEX_METHOD, child, name, source);
            item.type = ocaml_lsp_type_text(ocaml_lsp_field(child, "type"), source);
            signature_name(&item, "method ");
            if (item.type.len) append_type(&item.signature, &item.type);
            array_push(&module->items, item);
        } else if (!is(child, "comment")) {
            methods(child, source, module);
        }
    }
}

static void values(TSNode node, StrView source, OcamlIndexedModule *module) {
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode binding = ts_node_named_child(node, i);
        if (!is(binding, "let_binding")) continue;
        OcamlPatternNames names = ocaml_lsp_pattern_names(ocaml_lsp_field(binding, "pattern"));
        for (size_t j = 0; j < names.len; ++j) {
            const TSNode name = names.items[j];
            OcamlIndexedItem item = item_base(OCAML_INDEX_VALUE, binding, name, source);
            if (is(name, "parenthesized_operator")) {
                str_free(&item.name);
                item.name = ocaml_lsp_declaration_name(name, source);
            }
            item.signature = str_from_cstr("let ");
            if (names.len == 1) {
                Str head = ocaml_lsp_binding_head(binding, source);
                str_append(&item.signature, str_view(&head));
                str_free(&head);
                item.param_names = ocaml_lsp_binding_parameters(binding, source);
                if (!item.param_names.len) item.type = ocaml_lsp_type_text(ocaml_lsp_field(binding, "type"), source);
            } else {
                str_append(&item.signature, str_view(&item.name));
            }
            mark_deprecated(&item, node, source);
            array_push(&module->items, item);
        }
        array_free(&names);
    }
}

static void types(TSNode node, StrView source, OcamlIndexedModule *module) {
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode binding = ts_node_named_child(node, i);
        if (!is(binding, "type_binding")) continue;
        const TSNode name = ocaml_lsp_field(binding, "name");
        if (ts_node_is_null(name)) continue;
        OcamlIndexedItem item = item_base(OCAML_INDEX_TYPE, node, name, source);
        Str raw = ocaml_lsp_raw_text(binding, source);
        Str text = ocaml_lsp_strip_comments(str_view(&raw));
        item.signature = str_from_cstr("type ");
        str_append(&item.signature, str_view(&text));
        str_free(&text);
        str_free(&raw);
        mark_deprecated(&item, node, source);
        const StrView owner = str_view(&item.name);
        array_push(&module->items, item);
        OcamlTypeMembers members = ocaml_lsp_type_members(binding, source);
        for (size_t j = 0; j < members.len; ++j) {
            OcamlTypeMember *member = &members.items[j];
            OcamlIndexedItem inner = item_base(member->is_field ? OCAML_INDEX_FIELD : OCAML_INDEX_CONSTRUCTOR,
                                               member->node, member->name, source);
            inner.owner_type = str_from(owner);
            inner.signature = member->signature;
            inner.type = member->type;
            inner.doc = member->doc;
            member->signature = member->type = member->doc = (Str){0};
            mark_deprecated(&inner, member->node, source);
            array_push(&module->items, inner);
        }
        ocaml_lsp_type_members_free(&members);
    }
}

static void classes(TSNode node, StrView source, OcamlIndexedModule *module) {
    const uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode binding = ts_node_named_child(node, i);
        if (!is(binding, "class_binding") && !is(binding, "class_type_binding")) continue;
        TSNode name = ocaml_lsp_child_of_type(binding, "class_name");
        if (ts_node_is_null(name)) name = ocaml_lsp_child_of_type(binding, "class_type_name");
        if (ts_node_is_null(name)) continue;
        OcamlIndexedItem item = item_base(OCAML_INDEX_CLASS, node, name, source);
        signature_name(&item, is(node, "class_definition") ? "class " : "class type ");
        item.members = new_module();
        methods(binding, source, item.members);
        array_push(&module->items, item);
    }
}

static void index_item(TSNode node, StrView source, OcamlIndexedModule *module) {
    if (is(node, "value_definition")) {
        values(node, source, module);
    } else if (is(node, "value_specification") || is(node, "external")) {
        TSNode name = ocaml_lsp_child_of_type(node, "value_name");
        if (ts_node_is_null(name)) name = ocaml_lsp_child_of_type(node, "parenthesized_operator");
        if (ts_node_is_null(name)) return;
        const bool external = is(node, "external");
        OcamlIndexedItem item = item_base(external ? OCAML_INDEX_EXTERNAL : OCAML_INDEX_VALUE, node, name, source);
        str_free(&item.name);
        item.name = ocaml_lsp_declaration_name(name, source);
        item.type = ocaml_lsp_type_text(ocaml_lsp_field(node, "type"), source);
        signature_name(&item, external ? "external " : "val ");
        append_type(&item.signature, &item.type);
        if (external) {
            const TSNode primitive = ocaml_lsp_child_of_type(node, "string");
            if (!ts_node_is_null(primitive)) {
                str_append_cstr(&item.signature, " = ");
                str_append(&item.signature, ocaml_lsp_node_text(primitive, source));
            }
        }
        mark_deprecated(&item, node, source);
        array_push(&module->items, item);
    } else if (is(node, "type_definition")) {
        types(node, source, module);
    } else if (is(node, "exception_definition")) {
        const TSNode declaration = ocaml_lsp_child_of_type(node, "constructor_declaration");
        const TSNode name = ocaml_lsp_child_of_type(declaration, "constructor_name");
        if (ts_node_is_null(name)) return;
        OcamlIndexedItem item = item_base(OCAML_INDEX_EXCEPTION, node, name, source);
        item.signature = collapsed(node, source);
        mark_deprecated(&item, node, source);
        array_push(&module->items, item);
    } else if (is(node, "module_definition")) {
        const uint32_t count = ts_node_named_child_count(node);
        for (uint32_t i = 0; i < count; ++i) {
            const TSNode binding = ts_node_named_child(node, i);
            if (is(binding, "module_binding")) module_binding(node, binding, source, module);
        }
    } else if (is(node, "module_type_definition")) {
        const TSNode name = ocaml_lsp_child_of_type(node, "module_type_name");
        if (ts_node_is_null(name)) return;
        OcamlIndexedItem item = item_base(OCAML_INDEX_MODULE_TYPE, node, name, source);
        signature_name(&item, "module type ");
        module_type(ocaml_lsp_field(node, "body"), &item, source);
        mark_deprecated(&item, node, source);
        array_push(&module->items, item);
    } else if (is(node, "include_module") || is(node, "include_module_type")) {
        TSNode target = ocaml_lsp_field(node, "module");
        if (ts_node_is_null(target)) target = ocaml_lsp_field(node, "module_type");
        if (ts_node_is_null(target)) target = ts_node_named_child(node, 0);
        include_node(target, source, module);
    } else if (is(node, "class_definition") || is(node, "class_type_definition")) {
        classes(node, source, module);
    }
}

OcamlIndexedModule *ocaml_index_node(TSNode container, StrView source, bool interface) {
    OcamlIndexedModule *module = new_module();
    module->interface = interface;
    const uint32_t count = ts_node_named_child_count(container);
    OcamlDocEntry *entries = xcalloc(count, sizeof *entries);
    for (uint32_t i = 0; i < count; ++i) {
        const TSNode child = ts_node_named_child(container, i);
        const bool comment = is(child, "comment");
        const size_t first = module->items.len;
        if (!comment) index_item(child, source, module);
        entries[i] = (OcamlDocEntry){child, first, module->items.len, comment};
    }
    OcamlDocItem *items = xcalloc(module->items.len, sizeof *items);
    for (size_t i = 0; i < module->items.len; ++i) {
        const OcamlIndexedItem *item = &module->items.items[i];
        items[i] = (OcamlDocItem){item->kind == OCAML_INDEX_FIELD || item->kind == OCAML_INDEX_CONSTRUCTOR,
                                 (int)item->end.row, str_view(&item->doc), item->is_deprecated};
    }
    OcamlAttachedDocs docs = ocaml_lsp_attach_docs(source, entries, count, items, module->items.len);
    module->doc = docs.preamble;
    docs.preamble = (Str){0};
    for (size_t i = 0; i < module->items.len; ++i) {
        OcamlIndexedItem *item = &module->items.items[i];
        OcamlItemDoc *doc = &docs.items.items[i];
        if (doc->deprecated) {
            item->is_deprecated = true;
            str_set(&item->deprecated, doc->deprecation);
        }
        str_free(&item->doc);
        item->doc = doc->text;
        doc->text = (Str){0};
    }
    ocaml_lsp_attached_docs_free(&docs);
    free(items);
    free(entries);
    return module;
}
