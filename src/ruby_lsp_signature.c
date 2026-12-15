#include "ruby_lsp_signature.h"

#include "ruby_lsp_cursor.h"

static RubyInferredType receiver_type(const RubyInferOps *doc, StrView receiver, uint32_t offset) {
    if (!receiver.len || sv_eq_cstr(receiver, "self")) return ruby_infer_self(doc, offset);
    RubyInferredType type = {0};
    TSTree *tree = ruby_lsp_parse_tree(receiver);
    if (!tree) return type;
    TSNode root = ts_tree_root_node(tree);
    if (ts_node_named_child_count(root) == 1) {
        TSNode expr = ts_node_named_child(root, 0);
        if (!ts_node_has_error(expr)) type = ruby_infer_expression(doc, receiver, expr, offset, 0);
    }
    ts_tree_delete(tree);
    return type;
}

static const RubyWorldSymbol *first_match(const RubyWorld *world, RubyWorldMatches matches) {
    const RubyWorldSymbol *symbol = matches.len ? ruby_world_symbol(world, matches.items[0]) : NULL;
    ruby_world_matches_free(&matches);
    return symbol;
}

static const RubyWorldSymbol *find_method(const RubyWorld *world, RubyCallSite call, RubyTypeName receiver) {
    const RubyWorldSymbol *symbol = first_match(world, ruby_infer_lookup(world, receiver, call.name));
    if (symbol) return symbol;
    if (!call.receiver.len) {
        RubyWorldMatches matches = ruby_world_group(world, RUBY_WORLD_TOP_LEVEL, (StrView){0});
        for (size_t i = 0; i < matches.len; ++i) {
            const RubyWorldSymbol *candidate = ruby_world_symbol(world, matches.items[i]);
            if (candidate && sv_eq(candidate->name, call.name)) {
                symbol = candidate;
                break;
            }
        }
        ruby_world_matches_free(&matches);
        return symbol;
    }
    return !receiver.name.len ? first_match(world, ruby_world_methods_named(world, call.name)) : NULL;
}

static void parameter_docs(Str *out, const YardDoc *doc, StrView name) {
    if (!doc) return;
    for (size_t i = 0; i < doc->params.len; ++i) {
        const YardParam *param = &doc->params.items[i];
        if (!sv_eq(str_view(&param->name), name)) continue;
        if (param->types.len) {
            str_clear(out);
            str_push(out, '`');
            str_append(out, str_view(&param->types));
            str_push(out, '`');
        }
        if (param->text.len) {
            if (out->len) str_append_cstr(out, " — ");
            str_append(out, str_view(&param->text));
        }
    }
    for (size_t i = 0; i < doc->options.len; ++i) {
        const YardOption *option = &doc->options.items[i];
        if (!sv_eq(str_view(&option->hash), name)) continue;
        if (out->len) str_push(out, '\n');
        str_append_cstr(out, "- `");
        str_append(out, str_view(&option->key));
        str_push(out, '`');
        if (option->types.len) {
            str_append_cstr(out, " (`");
            str_append(out, str_view(&option->types));
            str_append_cstr(out, "`)");
        }
        if (option->text.len) {
            str_append_cstr(out, " — ");
            str_append(out, str_view(&option->text));
        }
    }
}

static RubySignature signature(StrView name, const RubyParamView *params, size_t count,
                               const YardDoc *doc, StrView description) {
    RubySignature result = {.label = str_from(name), .documentation = str_from(description)};
    str_push(&result.label, '(');
    for (size_t i = 0; i < count; ++i) {
        if (i) str_append_cstr(&result.label, ", ");
        RubySignatureParameter parameter = {
            .label = ruby_lsp_param_label(params[i].kind, params[i].name, params[i].value),
        };
        parameter_docs(&parameter.documentation, doc, params[i].name);
        str_append(&result.label, str_view(&parameter.label));
        array_push(&result.parameters, parameter);
    }
    str_push(&result.label, ')');
    if (doc) {
        Str body = ruby_yard_markdown(doc, (StrView){0});
        if (body.len && result.documentation.len) str_append_cstr(&result.documentation, "\n\n");
        str_append(&result.documentation, str_view(&body));
        str_free(&body);
    }
    return result;
}

static bool accepts(const RubyParamView *params, size_t count, RubyCallSite call) {
    int positional = 0;
    for (size_t i = 0; i < count; ++i) {
        RubyParamKind kind = params[i].kind;
        if (call.keyword.len) {
            if (kind == RUBY_PARAM_KEY || kind == RUBY_PARAM_KEY_REQ || kind == RUBY_PARAM_KEY_REST) return true;
        } else {
            if (kind == RUBY_PARAM_REST) return true;
            if (kind == RUBY_PARAM_REQ || kind == RUBY_PARAM_OPT || kind == RUBY_PARAM_DESTRUCTURED) ++positional;
        }
    }
    return !call.keyword.len && call.commas < positional;
}

static void add_signature(RubySignatureHelp *help, StrView name, const RubyParamView *params, size_t count,
                          const YardDoc *doc, StrView description, RubyCallSite call, bool *selected) {
    size_t index = help->signatures.len;
    bool suitable = !*selected && accepts(params, count, call);
    if (!index || suitable) {
        help->active_signature = (int)index;
        help->active_parameter = ruby_lsp_active_parameter(params, count, call.commas, call.keyword);
    }
    if (suitable) *selected = true;
    RubySignature value = signature(name, params, count, doc, description);
    array_push(&help->signatures, value);
}

RubySignatureHelp ruby_lsp_signature_help(const RubyInferOps *doc, uint32_t start, uint32_t offset) {
    RubySignatureHelp help = {0};
    RubyCallSite call = ruby_lsp_find_call(doc->source, start, offset);
    if (!call.found) return help;
    RubyInferredType recv = receiver_type(doc, call.receiver, offset);
    const RubyWorldSymbol *method = find_method(doc->world, call,
        (RubyTypeName){str_view(&recv.name), str_view(&recv.element), recv.meta});
    if (!method) {
        ruby_inferred_type_free(&recv);
        return help;
    }
    StrView name = recv.meta && sv_eq_cstr(call.name, "new") && sv_eq_cstr(method->name, "initialize") ?
                   SV_LIT("new") : method->name;
    ruby_inferred_type_free(&recv);
    bool selected = false;
    if (method->doc && method->doc->overloads.len) {
        for (size_t i = 0; i < method->doc->overloads.len; ++i) {
            const YardOverload *overload = &method->doc->overloads.items[i];
            StrView label = str_view(&overload->signature);
            size_t paren = sv_find_char(label, '(', 0);
            RubyParams params = ruby_lsp_parse_params(paren == SV_NPOS ? (StrView){0} : sv_tail(label, paren));
            ARRAY(RubyParamView) views = {0};
            for (size_t j = 0; j < params.len; ++j) {
                const RubyParam *param = &params.items[j];
                RubyParamView view = {param->kind, str_view(&param->name), str_view(&param->def)};
                array_push(&views, view);
            }
            add_signature(&help, name, views.items, views.len, overload->doc,
                          str_view(&method->doc->text), call, &selected);
            array_free(&views);
            ruby_lsp_params_free(&params);
        }
    } else {
        add_signature(&help, name, method->params, method->param_count, method->doc, (StrView){0}, call, &selected);
    }
    return help;
}

void ruby_lsp_signature_help_free(RubySignatureHelp *help) {
    for (size_t i = 0; i < help->signatures.len; ++i) {
        RubySignature *value = &help->signatures.items[i];
        str_free(&value->label);
        str_free(&value->documentation);
        for (size_t j = 0; j < value->parameters.len; ++j) {
            str_free(&value->parameters.items[j].label);
            str_free(&value->parameters.items[j].documentation);
        }
        array_free(&value->parameters);
    }
    array_free(&help->signatures);
}
