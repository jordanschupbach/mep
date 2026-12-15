#include "ruby_lsp_markdown.h"

#include "base/fs.h"

static void append_field(Str *out, const char *prefix, StrView value) {
    if (!value.len) return;
    str_append_cstr(out, prefix);
    str_append(out, value);
}

static StrView owner_label(const RubyDocSymbol *symbol) {
    return symbol->owner.len ? symbol->owner : SV_LIT("Object");
}

static StrView return_types(const RubyDocSymbol *symbol) {
    StrView fallback = symbol->returns;
    if (sv_find_char(fallback, '$', 0) != SV_NPOS) fallback = (StrView){0};
    return ruby_infer_return_annotation(symbol->doc, fallback);
}

static void append_method_owner(Str *out, const RubyDocSymbol *symbol, StrView alias) {
    if (symbol->owner.len) {
        str_append(out, symbol->owner);
        str_push(out, symbol->singleton || alias.len ? '.' : '#');
    }
}

static void append_signature(Str *out, const RubyDocSymbol *symbol, StrView alias) {
    Str signature = ruby_lsp_signature(alias.len ? alias : symbol->name, symbol->params, symbol->count);
    str_append(out, str_view(&signature));
    str_free(&signature);
}

static void append_method(Str *out, const RubyDocSymbol *symbol, StrView alias) {
    if (symbol->doc && symbol->doc->overloads.len) {
        for (size_t i = 0; i < symbol->doc->overloads.len; ++i) {
            const YardOverload *overload = &symbol->doc->overloads.items[i];
            if (i) str_push(out, '\n');
            append_method_owner(out, symbol, alias);
            StrView signature = str_view(&overload->signature);
            if (alias.len && sv_starts_with(signature, symbol->name)) {
                str_append(out, alias);
                signature = sv_tail(signature, symbol->name.len);
            }
            str_append(out, signature);
            if (overload->doc && overload->doc->returns.len) {
                append_field(out, " -> ", str_view(&overload->doc->returns.items[0].types));
            }
        }
    } else {
        append_method_owner(out, symbol, alias);
        append_signature(out, symbol, alias);
        append_field(out, " -> ", return_types(symbol));
    }
}

static void append_namespace(Str *out, const RubyDocSymbol *symbol) {
    if (symbol->kind == RUBY_DEF_MODULE) str_append_cstr(out, "module ");
    if (symbol->kind == RUBY_DEF_CLASS) str_append_cstr(out, "class ");
    str_append(out, symbol->fqn);
    if (symbol->kind == RUBY_DEF_CLASS) append_field(out, " < ", symbol->superclass);
    if (symbol->kind == RUBY_DEF_CONSTANT) append_field(out, " = ", symbol->value);
}

static void append_attribute(Str *out, const RubyDocSymbol *symbol) {
    str_append(out, owner_label(symbol));
    str_push(out, '#');
    str_append(out, symbol->name);
    append_field(out, " -> ", return_types(symbol));
}

static const char *append_code(Str *out, const RubyDocSymbol *symbol, StrView alias) {
    switch (symbol->kind) {
    case RUBY_DEF_MODULE:
    case RUBY_DEF_CLASS:
    case RUBY_DEF_CONSTANT:
        append_namespace(out, symbol);
        return symbol->kind == RUBY_DEF_MODULE ? "module" : symbol->kind == RUBY_DEF_CLASS ? "class" : "constant";
    case RUBY_DEF_ATTR:
        append_attribute(out, symbol);
        return sv_eq_cstr(symbol->attr, "rw") ? "attribute (read/write)" :
               sv_eq_cstr(symbol->attr, "w") ? "attribute (write)" : "attribute (read)";
    case RUBY_DEF_ALIAS:
        append_method_owner(out, symbol, (StrView){0});
        append_signature(out, symbol, (StrView){0});
        str_append_cstr(out, "  # alias of ");
        str_append(out, symbol->alias_of);
        return "alias";
    case RUBY_DEF_METHOD:
        append_method(out, symbol, alias);
        return symbol->singleton || alias.len ? "class method" : symbol->owner.len ? "instance method" : "method";
    }
    return "";
}

static void append_yard(Str *out, const YardDoc *doc) {
    if (!doc) return;
    Str markdown = ruby_yard_markdown(doc, (StrView){0});
    append_field(out, "\n\n", str_view(&markdown));
    str_free(&markdown);
    for (size_t i = 0; i < doc->overloads.len; ++i) {
        const YardOverload *overload = &doc->overloads.items[i];
        if (!overload->doc) continue;
        Str body = ruby_yard_markdown(overload->doc, (StrView){0});
        if (body.len) {
            str_append_cstr(out, "\n\n---\n`");
            str_append(out, str_view(&overload->signature));
            str_append_cstr(out, "`\n\n");
            str_append(out, str_view(&body));
        }
        str_free(&body);
    }
}

Str ruby_lsp_definition_markdown(const RubyDocSymbol *symbol, StrView current_file, StrView alias) {
    Str result = str_from(SV_LIT("```ruby\n"));
    const char *kind = append_code(&result, symbol, alias);
    str_append_cstr(&result, "\n```\n*");
    if (symbol->kind == RUBY_DEF_METHOD && symbol->visibility.len && !alias.len) {
        str_append(&result, symbol->visibility);
        str_push(&result, ' ');
    }
    str_append_cstr(&result, kind);
    if (symbol->builtin) {
        str_append_cstr(&result, " — Ruby core");
    } else if (symbol->path.len && !sv_eq(current_file, symbol->path)) {
        str_append_cstr(&result, " — ");
        str_append(&result, path_basename(symbol->path));
        str_appendf(&result, ":%lld", (long long)symbol->line + 1);
    }
    str_push(&result, '*');
    append_yard(&result, symbol->doc);
    return result;
}

Str ruby_lsp_definition_detail(const RubyDocSymbol *symbol, StrView alias) {
    Str result = {0};
    switch (symbol->kind) {
    case RUBY_DEF_MODULE:
    case RUBY_DEF_CLASS:
    case RUBY_DEF_CONSTANT:
        append_namespace(&result, symbol);
        break;
    case RUBY_DEF_ATTR:
        append_attribute(&result, symbol);
        break;
    case RUBY_DEF_METHOD:
    case RUBY_DEF_ALIAS:
        append_signature(&result, symbol, alias);
        append_field(&result, " -> ", return_types(symbol));
        str_append_cstr(&result, "  (");
        str_append(&result, owner_label(symbol));
        str_push(&result, ')');
        break;
    }
    return result;
}

Str ruby_lsp_local_markdown(const RubyInferOps *doc, const RubyLocal *local, RubyTypeName type) {
    Str result = str_from(SV_LIT("```ruby\n"));
    str_append(&result, local->name);
    if (type.name.len) {
        Str label = ruby_type_label(type);
        append_field(&result, ": ", str_view(&label));
        str_free(&label);
    }
    str_append_cstr(&result, "\n```\n*");
    const char *kind = local->kind == RUBY_LOCAL_PARAM ? "parameter" :
                       local->kind == RUBY_LOCAL_BLOCK ? "block parameter" :
                       local->kind == RUBY_LOCAL_RESCUE ? "exception variable" : "local variable";
    str_append_cstr(&result, kind);
    str_push(&result, '*');
    if (local->kind == RUBY_LOCAL_PARAM && !ts_node_is_null(local->owner)) {
        const RubyWorldSymbol *method = ruby_world_method_at(doc->world, doc->file, ts_node_start_point(local->owner));
        if (method && method->doc) {
            for (size_t i = 0; i < method->doc->params.len; ++i) {
                const YardParam *param = &method->doc->params.items[i];
                if (sv_eq(str_view(&param->name), local->name)) append_field(&result, "\n\n", str_view(&param->text));
            }
        }
    }
    return result;
}

RubyDocSymbol ruby_lsp_doc_symbol(const RubyWorldSymbol *symbol) {
    return (RubyDocSymbol){
        .kind = symbol->kind, .name = symbol->name, .owner = symbol->owner, .fqn = symbol->fqn,
        .superclass = symbol->superclass, .value = symbol->value, .attr = symbol->attr, .alias_of = symbol->alias_of,
        .visibility = symbol->visibility, .returns = symbol->declared_return, .path = symbol->path,
        .params = symbol->params, .count = symbol->param_count, .doc = symbol->doc, .line = (int)symbol->line,
        .singleton = symbol->singleton, .builtin = symbol->builtin,
    };
}
